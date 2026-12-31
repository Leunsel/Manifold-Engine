#include "TestKit.h"

#include "App/Engine.h"
#include "App/Settings.h"
#include "Core/RuntimeLog.h"
#include "Core/Text.h"
#include "Target/AgentLife.h"
#include "Target/AgentLifeProtocol.h"
#include "Target/CrashProtocol.h"
#include "Target/Process.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <string>
#include <thread>
#include <vector>

#include <windows.h>

#include "Syscalls/Syscall.h"

namespace Manifold::Tests
{
    namespace
    {
        constexpr std::uint32_t kGrace = 400;

        struct Child
        {
            PROCESS_INFORMATION Info{};

            Child() = default;
            Child(const Child&) = delete;
            Child& operator=(const Child&) = delete;
            ~Child() { End(); }

            void End()
            {
                if (!Info.hProcess)
                    return;
                ::TerminateProcess(Info.hProcess, 0);
                ::WaitForSingleObject(Info.hProcess, 3000);
                ::CloseHandle(Info.hProcess);
                ::CloseHandle(Info.hThread);
                Info = {};
            }

            bool Alive() const
            {
                DWORD code = 0;
                return Info.hProcess && ::GetExitCodeProcess(Info.hProcess, &code) && code == STILL_ACTIVE;
            }
        };

        bool Launch(const std::filesystem::path& path, const std::wstring& arguments, Child& child)
        {
            STARTUPINFOW startup{ sizeof(startup) };
            std::wstring command = L"\"" + path.wstring() + L"\" " + arguments;
            return ::CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &child.Info) != FALSE;
        }

        bool WaitFor(int milliseconds, const std::function<bool()>& done)
        {
            const ULONGLONG until = ::GetTickCount64() + static_cast<ULONGLONG>(milliseconds);
            for (;;)
            {
                if (done())
                    return true;
                if (::GetTickCount64() >= until)
                    return false;
                ::Sleep(20);
            }
        }

        // The agent in the target as a fresh look would see it, without loading anything.
        struct Look
        {
            bool Loaded = false;
            Target::Life::Block Life{};
        };

        Look LookAt(DWORD pid)
        {
            Look look;
            Result<std::shared_ptr<Target::Process>> process = Target::Process::Open(MakeProcessId(pid));
            if (!process)
                return look;
            Target::Process& target = **process;
            target.RefreshModules();
            const std::string name = Target::AgentFileName(target.Is64Bit());
            look.Loaded = target.FindModule(name).has_value();
            if (look.Loaded)
            {
                const std::uint64_t block = target.FindExport(name, "ManifoldLife");
                if (block)
                    target.ReadExact(block, &look.Life, sizeof(look.Life));
            }
            return look;
        }

        bool Unloads(DWORD pid, int milliseconds)
        {
            return WaitFor(milliseconds, [&] { return !LookAt(pid).Loaded; });
        }

        enum class Part
        {
            Crash,
            Speed,
            Cover
        };

        const char* PartName(Part part)
        {
            switch (part)
            {
            case Part::Crash: return "crash watch";
            case Part::Speed: return "speedhack";
            case Part::Cover: return "code filter";
            }
            return "";
        }

        Status StartPart(Engine& engine, Part part)
        {
            switch (part)
            {
            case Part::Crash: return engine.Crashes().Start();
            case Part::Speed: return engine.Speed().SetSpeed(2.0);
            case Part::Cover:
            {
                const std::uint64_t address = engine.Process()->FindExport(engine.Process()->Name(), "CoverIdle");
                const std::uint64_t addresses[] = { address };
                return engine.CodeCoverage().Arm(addresses);
            }
            }
            return Status::Success();
        }

        // Each part, switched on and off again while Manifold runs: the agent leaves once none needs it.
        void CheckNormalEnd(const std::filesystem::path& path, const char* label, Part part)
        {
            const std::string what = std::string(label) + " " + PartName(part);
            Child target;
            if (!Launch(path, part == Part::Cover ? L"--codefilter" : L"--crash", target))
            {
                Skip("the test target " + path.string() + " could not be started");
                return;
            }
            Settings settings;
            settings.CrashWatch = false;
            {
                Engine engine(settings);
                const bool opened = WaitFor(5000, [&] { return engine.OpenProcess(MakeProcessId(target.Info.dwProcessId)).Ok(); });
                CHECK_MSG(opened, what + ": the test target could not be opened");
                if (!opened)
                    return;
                WaitFor(3000, [&]
                    {
                        engine.Process()->RefreshModules();
                        return part != Part::Cover || engine.Process()->FindExport(engine.Process()->Name(), "CoverIdle") != 0;
                    });
                const Status started = StartPart(engine, part);
                CHECK_MSG(started.Ok(), what + ": " + started.Text);
                const Look on = LookAt(target.Info.dwProcessId);
                CHECK_MSG(on.Loaded && on.Life.Magic == Target::Life::kMagic && on.Life.Parts != 0 && on.Life.HostLoads >= 1,
                    what + Format(": the agent does not know the part (parts %u, loads %u)", on.Life.Parts, on.Life.HostLoads));
                ::Sleep(kGrace * 2);
                CHECK_MSG(LookAt(target.Info.dwProcessId).Loaded, what + ": the agent left while the part still needed it");
                if (part == Part::Speed)
                    CHECK(engine.Speed().Remove().Ok());
                engine.CloseProcess();
            }
            CHECK_MSG(Unloads(target.Info.dwProcessId, static_cast<int>(kGrace) + 3000), what + ": the agent stayed after Manifold let go of it");
            CHECK_MSG(target.Alive(), what + ": the game ended when the agent unloaded");
        }

        // Manifold ends without letting go (a crash, Task Manager): the agent takes its parts
        // out by itself and unloads, unless speedhack hooks still point into it.
        void CheckHostDeath(const std::filesystem::path& path, const std::filesystem::path& tests, const char* label, Part part)
        {
            const std::string what = std::string(label) + " " + PartName(part) + " without Manifold";
            Child target;
            if (!Launch(path, part == Part::Cover ? L"--codefilter" : L"--crash", target))
            {
                Skip("the test target " + path.string() + " could not be started");
                return;
            }
            ::Sleep(300);
            Child host;
            const std::wstring arguments = L"--agent-host " + std::to_wstring(target.Info.dwProcessId) + L" " + std::to_wstring(static_cast<int>(part));
            CHECK(Launch(tests, arguments, host));
            const bool held = WaitFor(8000, [&] { const Look look = LookAt(target.Info.dwProcessId); return look.Loaded && look.Life.Parts != 0; });
            CHECK_MSG(held, what + ": the host did not start the part");
            if (!held)
                return;
            host.End();
            if (part == Part::Speed)
            {
                ::Sleep(kGrace + 1500);
                const Look look = LookAt(target.Info.dwProcessId);
                CHECK_MSG(look.Loaded && (look.Life.Parts & Target::Life::PartSpeed), what + ": the agent left although speedhack hooks still point into it");
                CHECK(look.Life.HostGone == 1);
            }
            else
            {
                CHECK_MSG(Unloads(target.Info.dwProcessId, static_cast<int>(kGrace) + 6000), what + ": the agent stayed after Manifold ended");
            }
            CHECK_MSG(target.Alive(), what + ": the game ended");
        }

        // A load the host counts must already carry a fresh Activity: the agent gives back every
        // counted load once it looks idle, and a part's first call would then land in unmapped memory.
        void CheckCountedLoad(const std::filesystem::path& path, const char* label)
        {
            const std::string what = std::string(label) + " counted load";
            Child target;
            if (!Launch(path, L"--crash", target))
            {
                Skip("the test target " + path.string() + " could not be started");
                return;
            }
            Result<std::shared_ptr<Target::Process>> opened = Target::Process::Open(MakeProcessId(target.Info.dwProcessId));
            CHECK_MSG(opened.Ok(), what + ": the test target could not be opened");
            if (!opened)
                return;
            Target::Process& process = **opened;
            const bool started = WaitFor(5000, [&] { process.RefreshModules(); return process.FindExport("kernel32.dll", "LoadLibraryW") != 0; });
            CHECK_MSG(started, what + ": the test target did not finish starting");
            if (!started)
                return;
            int probes = 0;
            int stale = 0;
            std::uint64_t before = 0;
            Target::SetAgentLoadProbe([&](std::uint64_t block)
                {
                    Target::Life::Block life{};
                    ++probes;
                    if (!process.ReadExact(block, &life, sizeof(life)) || life.Activity < before)
                        ++stale;
                });
            for (int round = 0; round < 3; ++round)
            {
                before = ::GetTickCount64();
                const Status loaded = Target::LoadAgent(process);
                CHECK_MSG(loaded.Ok(), what + ": " + loaded.Text);
                ::Sleep(kGrace / 2);
            }
            Target::SetAgentLoadProbe({});
            CHECK_MSG(probes == 3 && stale == 0, what + Format(": %d of %d counted loads carried an old Activity", stale, probes));
            const Look look = LookAt(target.Info.dwProcessId);
            CHECK_MSG(look.Life.HostLoads == 3, what + Format(": the agent counts %u loads", look.Life.HostLoads));
            CHECK_MSG(Unloads(target.Info.dwProcessId, static_cast<int>(kGrace) + 3000), what + ": the agent stayed although no part needs it");
            CHECK_MSG(target.Alive(), what + ": the game ended when the agent unloaded");
        }

        // Two parts can load the agent at the same moment, one of them on a worker. Every load is counted, or the agent keeps one for good.
        void CheckLoadsAtOnce(const std::filesystem::path& path, const char* label)
        {
            const std::string what = std::string(label) + " loads at once";
            Child target;
            if (!Launch(path, L"--crash", target))
            {
                Skip("the test target " + path.string() + " could not be started");
                return;
            }
            Result<std::shared_ptr<Target::Process>> opened = Target::Process::Open(MakeProcessId(target.Info.dwProcessId));
            CHECK_MSG(opened.Ok(), what + ": the test target could not be opened");
            if (!opened)
                return;
            Target::Process& process = **opened;
            CHECK(WaitFor(5000, [&] { process.RefreshModules(); return process.FindExport("kernel32.dll", "LoadLibraryW") != 0; }));
            constexpr std::uint32_t kThreads = 4;
            constexpr std::uint32_t kEach = 50;
            std::atomic<int> failed = 0;
            std::vector<std::thread> threads;
            for (std::uint32_t i = 0; i < kThreads; ++i)
                threads.emplace_back([&]
                    {
                        for (std::uint32_t round = 0; round < kEach; ++round)
                            failed += !Target::LoadAgent(process).Ok();
                    });
            for (std::thread& thread : threads)
                thread.join();
            const Look look = LookAt(target.Info.dwProcessId);
            CHECK_MSG(failed == 0 && look.Life.HostLoads == kThreads * kEach, what + Format(": the agent counts %u of %u loads, %d failed", look.Life.HostLoads, kThreads * kEach, failed.load()));
            CHECK_MSG(Unloads(target.Info.dwProcessId, static_cast<int>(kGrace) + 3000), what + ": the agent stayed although no part needs it");
        }

        // Loads the agent and holds its lifetime thread before the first instruction, where a stop right after the load finds it. A
        // debugger sees every new thread there.
        HANDLE LoadWithHeldThread(const Target::Process& process, DWORD pid)
        {
            if (!::DebugActiveProcess(pid))
                return nullptr;
            ::DebugSetProcessKillOnExit(FALSE);
            HANDLE held = nullptr;
            std::atomic<bool> done = false;
            std::thread load;
            const ULONGLONG until = ::GetTickCount64() + 20000;
            while (!done && (load.joinable() || ::GetTickCount64() < until))
            {
                DEBUG_EVENT event{};
                if (!::WaitForDebugEvent(&event, 20))
                    continue;
                if (event.dwDebugEventCode == EXCEPTION_DEBUG_EVENT && !load.joinable())   // the breakpoint of the attach
                    load = std::thread([&] { Target::LoadAgent(process); done = true; });
                if (event.dwDebugEventCode == CREATE_THREAD_DEBUG_EVENT && load.joinable() && !held)
                {
                    const auto fresh = Target::Process::Open(MakeProcessId(pid));
                    const auto module = fresh ? (*fresh)->ModuleAt(reinterpret_cast<std::uintptr_t>(event.u.CreateThread.lpStartAddress)) : std::nullopt;
                    if (module && module->Name == Target::AgentFileName(process.Is64Bit()))
                    {
                        held = ::OpenThread(THREAD_SUSPEND_RESUME, FALSE, event.dwThreadId);
                        ::SuspendThread(held);
                    }
                }
                if (event.dwDebugEventCode == CREATE_PROCESS_DEBUG_EVENT)
                    ::CloseHandle(event.u.CreateProcessInfo.hFile);
                if (event.dwDebugEventCode == LOAD_DLL_DEBUG_EVENT)
                    ::CloseHandle(event.u.LoadDll.hFile);
                ::ContinueDebugEvent(event.dwProcessId, event.dwThreadId, DBG_CONTINUE);
            }
            if (load.joinable())
                load.join();
            ::DebugActiveProcessStop(pid);
            return held;
        }

        // A call into the agent can wait in a game that stands still, at a debugger's stop or paused, for longer than the grace time. The
        // agent is still there when the game goes on and the call starts, also when the stop came before its lifetime thread ran.
        void CheckCallAfterAStop(const std::filesystem::path& path, const char* label, bool atLoad)
        {
            const std::string what = std::string(label) + (atLoad ? " call after a stop right at the load" : " call after a stop");
            Child target;
            if (!Launch(path, L"--crash", target))
            {
                Skip("the test target " + path.string() + " could not be started");
                return;
            }
            Result<std::shared_ptr<Target::Process>> opened = Target::Process::Open(MakeProcessId(target.Info.dwProcessId));
            CHECK_MSG(opened.Ok(), what + ": the test target could not be opened");
            if (!opened)
                return;
            Target::Process& process = **opened;
            CHECK(WaitFor(5000, [&] { process.RefreshModules(); return process.FindExport("kernel32.dll", "LoadLibraryW") != 0; }));
            Target::SetAgentGrace(1000);
            const HANDLE held = atLoad ? LoadWithHeldThread(process, target.Info.dwProcessId) : nullptr;
            CHECK_MSG(atLoad ? held != nullptr : Target::LoadAgent(process).Ok(), what + ": the agent did not load as wanted");
            const std::uint64_t call = process.FindExport(Target::AgentFileName(process.Is64Bit()), "ManifoldCrashCall");
            const HANDLE thread = ::CreateRemoteThread(process.Handle(), nullptr, 0, reinterpret_cast<LPTHREAD_START_ROUTINE>(call), reinterpret_cast<LPVOID>(static_cast<std::uintptr_t>(Target::Crash::CallStop)),
                CREATE_SUSPENDED, nullptr);
            CHECK(call && thread && process.Suspend());
            ::Sleep(2500);
            CHECK(process.Resume());
            if (held)
            {
                ::ResumeThread(held);
                ::CloseHandle(held);
            }
            WaitFor(600, [&] { return !LookAt(target.Info.dwProcessId).Loaded; });   // the other threads of the game run first
            ::ResumeThread(thread);
            ::WaitForSingleObject(thread, 2000);
            ::CloseHandle(thread);
            ::Sleep(100);
            CHECK_MSG(target.Alive(), what + ": the game ended, the agent left before the call had run");
            CHECK_MSG(Unloads(target.Info.dwProcessId, 4000), what + ": the agent stayed although no part needs it");
            Target::SetAgentGrace(kGrace);
        }

        void CheckOtherCopy(const std::filesystem::path& path, const char* label)
        {
            const std::string what = std::string(label) + " agent from another folder";
            Child target;
            if (!Launch(path, L"--crash", target))
            {
                Skip("the test target " + path.string() + " could not be started");
                return;
            }
            Result<std::shared_ptr<Target::Process>> opened = Target::Process::Open(MakeProcessId(target.Info.dwProcessId));
            CHECK_MSG(opened.Ok(), what + ": the test target could not be opened");
            if (!opened)
                return;
            Target::Process& process = **opened;
            const bool started = WaitFor(5000, [&] { process.RefreshModules(); return process.FindExport("kernel32.dll", "LoadLibraryW") != 0; });
            CHECK_MSG(started, what + ": the test target did not finish starting");
            if (!started)
                return;
            const std::string name = Target::AgentFileName(process.Is64Bit());
            const std::filesystem::path folder = std::filesystem::temp_directory_path() / ("Manifold-AgentCopy-" + std::to_string(target.Info.dwProcessId));
            const std::filesystem::path copy = folder / name;
            std::error_code error;
            std::filesystem::create_directories(folder, error);
            const bool copied = std::filesystem::copy_file(Target::AgentFilePath(process.Is64Bit()), copy, std::filesystem::copy_options::overwrite_existing, error);
            CHECK_MSG(copied, what + ": the agent could not be copied to " + copy.string());
            Result<std::shared_ptr<Target::Process>> other = Target::Process::Open(MakeProcessId(target.Info.dwProcessId));
            const Status injected = copied && other ? (*other)->InjectLibrary(copy.wstring()) : Status::Fail(ErrorCode::InjectFailed);
            CHECK_MSG(injected.Ok(), what + ": " + injected.Text);
            const std::uint64_t block = injected ? (*other)->FindExport(name, "ManifoldLife") : 0;
            CHECK_MSG(block != 0, what + ": the copy has no life block");
            if (block)
            {
                const std::uint32_t one = 1;
                const std::uint64_t now = ::GetTickCount64();
                CHECK((*other)->Write(block + offsetof(Target::Life::Block, HostLoads), &one, sizeof(one)).Ok());
                CHECK((*other)->Write(block + offsetof(Target::Life::Block, Activity), &now, sizeof(now)).Ok());
                const Status loaded = Target::LoadAgent(process);
                CHECK_MSG(loaded.Ok(), what + ": " + loaded.Text);
                WaitFor(static_cast<int>(kGrace) + 1500, [&] { return !target.Alive(); });
                DWORD code = 0;
                ::GetExitCodeProcess(target.Info.hProcess, &code);
                CHECK_MSG(target.Alive(), what + Format(": the game ended with 0x%08X", static_cast<unsigned>(code)));
                if (target.Alive())
                    CHECK_MSG(Unloads(target.Info.dwProcessId, static_cast<int>(kGrace) + 3000), what + ": the agent stayed although no part needs it");
            }
            target.End();
            std::filesystem::remove(copy, error);
            std::filesystem::remove(folder, error);
        }

        // A process opened before kernel32.dll is in its module list, as an automatic attach can do: a library loads as soon as
        // the process is up, also when it is asked for while the process still starts.
        void CheckLoadAtStart(const std::filesystem::path& path, const char* label)
        {
            for (const bool starting : { false, true })
            {
                const std::string what = std::string(label) + (starting ? " library during the start" : " library after the start");
                Child target;
                STARTUPINFOW startup{ sizeof(startup) };
                std::wstring command = L"\"" + path.wstring() + L"\" --crash";
                if (!::CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &startup, &target.Info))
                {
                    Skip("the test target " + path.string() + " could not be started");
                    return;
                }
                Result<std::shared_ptr<Target::Process>> opened = Target::Process::Open(MakeProcessId(target.Info.dwProcessId));
                CHECK_MSG(opened.Ok() && !(*opened)->FindModule("kernel32.dll"), what + ": the process was not opened before its start");
                std::thread start([&] { ::Sleep(starting ? 50 : 0); ::ResumeThread(target.Info.hThread); });
                if (!starting)
                {
                    start.join();
                    CHECK(WaitFor(5000, [&] { const auto fresh = Target::Process::Open(MakeProcessId(target.Info.dwProcessId)); return fresh.Ok() && (*fresh)->FindExport("kernel32.dll", "LoadLibraryW") != 0; }));
                }
                const Status loaded = opened ? (*opened)->InjectLibrary(L"version.dll") : Status::Fail(ErrorCode::InjectFailed);
                CHECK_MSG(loaded.Ok() && target.Alive(), what + ": " + loaded.Text);
                if (start.joinable())
                    start.join();
            }
        }

        // One that is held at its start cannot take a library; the log says once that its module list cannot be read.
        void CheckLoadIntoHeld(const std::filesystem::path& path, const char* label)
        {
            Child target;
            STARTUPINFOW startup{ sizeof(startup) };
            std::wstring command = L"\"" + path.wstring() + L"\"";
            if (!::CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &startup, &target.Info))
            {
                Skip("the test target " + path.string() + " could not be started");
                return;
            }
            const auto last = RuntimeLog::Last();
            const Result<std::shared_ptr<Target::Process>> opened = Target::Process::Open(MakeProcessId(target.Info.dwProcessId));
            CHECK(opened.Ok() && !(*opened)->InjectLibrary(L"version.dll").Ok());
            int warnings = 0;
            for (const LogEntry& entry : RuntimeLog::Entries())
                warnings += entry.Serial > (last ? last->Serial : 0) && entry.Level == LogLevel::Warning && entry.Area == "Process";
            CHECK_MSG(warnings == 1, std::string(label) + " library into a held process: " + std::to_string(warnings) + " warnings in the log");
        }

        int RunAgentHost(const std::vector<std::string>& arguments)
        {
            if (arguments.size() < 3)
                return 2;
            InitSysCalls();
            Target::SetAgentGrace(kGrace);
            Settings settings;
            settings.CrashWatch = false;
            Engine engine(settings);
            if (!engine.OpenProcess(MakeProcessId(static_cast<std::uint32_t>(std::strtoul(arguments[1].c_str(), nullptr, 10)))))
                return 3;
            engine.Process()->RefreshModules();
            if (!StartPart(engine, static_cast<Part>(std::atoi(arguments[2].c_str()))))
                return 4;
            for (;;)
                ::Sleep(1000);
        }

        int RunAgentLifeTests(const std::filesystem::path& target)
        {
            const int before = Totals().Failures;
            InitSysCalls();
            Target::SetAgentGrace(kGrace);
            wchar_t self[MAX_PATH] = L"";
            ::GetModuleFileNameW(nullptr, self, MAX_PATH);
            for (const auto& [path, label] : { std::pair{ target, "64-bit" }, std::pair{ target.parent_path() / L"TestTarget32.exe", "32-bit" } })
            {
                CheckCountedLoad(path, label);
                CheckLoadsAtOnce(path, label);
                for (const bool atLoad : { false, true })
                    CheckCallAfterAStop(path, label, atLoad);
                CheckOtherCopy(path, label);
                CheckLoadAtStart(path, label);
                CheckLoadIntoHeld(path, label);
                for (const Part part : { Part::Crash, Part::Speed, Part::Cover })
                {
                    CheckNormalEnd(path, label, part);
                    CheckHostDeath(path, self, label, part);
                }
            }
            return Totals().Failures - before;
        }
    }

    MANIFOLD_MODE("--agent-host", &RunAgentHost);

    MANIFOLD_SUITE("agentlife", "Agent lifetime", 129, [](const SuiteContext& context) { return RunAgentLifeTests(context.Target); });
}
