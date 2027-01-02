#include "TestKit.h"

#include "App/Engine.h"
#include "App/Settings.h"
#include "App/WriteHistory.h"
#include "Core/RuntimeLog.h"
#include "Core/Text.h"
#include "Debug/BreakAction.h"
#include "Debug/Trace.h"
#include "Lua/LuaEngine.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <map>
#include <initializer_list>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <windows.h>
#include <tlhelp32.h>

namespace Manifold::Tests
{
    namespace
    {
        void Wait(Engine& engine, int milliseconds)
        {
            const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
            while (std::chrono::steady_clock::now() < until)
            {
                engine.Tick();
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
        }

        bool WaitForBreak(Engine& engine, std::uint64_t afterSerial, int milliseconds)
        {
            const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
            while (std::chrono::steady_clock::now() < until)
            {
                const Debug::BreakInfo info = engine.Debugger().Break();
                if (info.Broken && info.Serial != afterSerial)
                    return true;
                engine.Tick();
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            return false;
        }

        std::uint64_t HitsAt(Engine& engine, std::uint64_t address)
        {
            for (const Debug::Breakpoint& breakpoint : engine.Debugger().Breakpoints())
            {
                if (breakpoint.Address == address)
                    return breakpoint.Hits;
            }
            return 0;
        }

        Debug::BreakAction Action(Engine& engine, const std::string& condition, const std::string& changes, bool stop)
        {
            Debug::BreakAction action;
            action.Condition = condition;
            action.Changes = changes;
            action.Break = stop;
            const Debug::SymbolResolver resolve = [&engine](std::string_view text) { return engine.Evaluate(std::string(text)); };
            const Status compiled = Debug::CompileAction(action, engine.Process()->Is64Bit(), resolve);
            CHECK_MSG(compiled.Ok(), compiled.Text);
            return action;
        }
    }

    void CheckBreakActions(Engine& engine, bool veh)
    {
        const Target::Process& process = *engine.Process();
        Debug::Debugger& debugger = engine.Debugger();
        const char* backend = veh ? "in-process" : "windows";
        const std::uint64_t shared = engine.Evaluate("TestTarget.g_shared").value_or(0);
        const std::uint64_t work = engine.Evaluate("TestTarget.Work").value_or(0);
        const std::uint64_t damage = engine.Evaluate("TestTarget.Damage").value_or(0);
        const std::uint64_t world = process.ReadPointer(engine.Evaluate("TestTarget.g_world").value_or(0)).value_or(0);
        const std::uint64_t hero = world ? process.ReadPointer(world + 8).value_or(0) : 0;
        CHECK_MSG(shared && work && damage && hero, backend);
        if (!shared || !work || !damage || !hero)
            return;

        {
            const Status set = debugger.SetBreakpoint(damage, Debug::BreakpointType::Execute, 1, false, Action(engine, "EDX == 2 or readInteger(RCX) < 0", {}, true));
            CHECK_MSG(set.Ok(), set.Text);
            Wait(engine, 2300);
            CHECK_MSG(!debugger.Broken(), std::string(backend) + ": stopped although the condition never holds");
            CHECK_EQ(HitsAt(engine, damage), 0ull);
            CHECK(debugger.RemoveBreakpoint(damage).Ok());
            if (debugger.Broken())
                debugger.Resume(Debug::ResumeMode::Continue);
        }

        {
            const Status set = debugger.SetBreakpoint(work, Debug::BreakpointType::Execute, 1, false, Action(engine, "readInteger(RCX) % 50 == 7", {}, true));
            CHECK_MSG(set.Ok(), set.Text);
            // ∑ Work runs once per 1 ms wait, which is 15.6 ms on most machines, and each hit of the Windows
            //   debugger costs debug events on top: up to 50 calls until the value is 7 modulo 50 came close
            //   to 4 s on the 2-core CI runner (failed once). The wait ends at the break, so it costs nothing
            //   when the machine is fast.
            const bool broke = set && WaitForBreak(engine, 0, 15000);
            CHECK_MSG(broke, std::string(backend) + ": the condition never held");
            if (broke)
            {
                const Debug::BreakInfo info = debugger.Break();
                std::int32_t value = -1;
                process.ReadExact(info.Registers.Rcx, &value, sizeof(value));
                CHECK_MSG(info.Address == work && info.Registers.Rcx == shared, std::string(backend) + " " + Hex(info.Address));
                const int drift = ((value % 50) - 7 + 50) % 50;
                CHECK_MSG(veh ? drift < 25 : drift == 0, std::string(backend) + ": stopped with g_shared = " + std::to_string(value) + ", hits " + std::to_string(HitsAt(engine, work)));
                CHECK_MSG(HitsAt(engine, work) >= 1 || veh, backend);
            }
            CHECK(debugger.RemoveBreakpoint(work).Ok());
            if (broke)
                debugger.Resume(Debug::ResumeMode::Continue);
            Wait(engine, 100);
        }

        {
            const Status set = debugger.SetBreakpoint(damage, Debug::BreakpointType::Execute, 1, false, Action(engine, {}, "EDX = 0", false));
            CHECK_MSG(set.Ok(), set.Text);
            const auto armed = std::chrono::steady_clock::now() + std::chrono::milliseconds(6000);
            while (set && HitsAt(engine, damage) == 0 && std::chrono::steady_clock::now() < armed)
                Wait(engine, 20);
            CHECK_MSG(HitsAt(engine, damage) >= 1, std::string(backend) + ": the register-changing breakpoint was never hit");
            std::int32_t before = 0;
            process.ReadExact(hero, &before, sizeof(before));
            Wait(engine, 2700);
            std::int32_t after = 0;
            process.ReadExact(hero, &after, sizeof(after));
            CHECK_MSG(after == before, std::string(backend) + ": health went from " + std::to_string(before) + " to " + std::to_string(after));
            CHECK_MSG(!debugger.Broken(), std::string(backend) + ": a breakpoint that only changes registers stopped the process");
            CHECK_MSG(HitsAt(engine, damage) >= 2, std::string(backend) + ": " + std::to_string(HitsAt(engine, damage)) + " hits");
            CHECK(debugger.RemoveBreakpoint(damage).Ok());
            if (debugger.Broken())
                debugger.Resume(Debug::ResumeMode::Continue);
            Wait(engine, 1200);
            std::int32_t later = 0;
            process.ReadExact(hero, &later, sizeof(later));
            CHECK_MSG(later < after, std::string(backend) + ": Damage still did nothing after the breakpoint was removed");
        }

        {
            const Status set = debugger.SetBreakpoint(shared, Debug::BreakpointType::Write, 4, true,
                Action(engine, "readInteger(0x" + Hex(shared) + ") % 100 == 0", {}, true));
            CHECK_MSG(set.Ok(), set.Text);
            const bool broke = set && WaitForBreak(engine, 0, 15000);  // up to 100 writes, see the condition above
            CHECK_MSG(broke, std::string(backend) + ": the data breakpoint did not stop");
            if (broke)
            {
                const Debug::BreakInfo info = debugger.Break();
                std::int32_t value = -1;
                process.ReadExact(shared, &value, sizeof(value));
                CHECK_MSG(info.Reason.find("Write") != std::string::npos, std::string(backend) + ": " + info.Reason);
                CHECK_MSG(info.Address > work && info.Address < work + 0x40, std::string(backend) + ": stopped at " + Hex(info.Address));
                CHECK_MSG(veh ? value % 100 < 50 : value % 100 == 0, std::string(backend) + ": g_shared = " + std::to_string(value) + ", hits " + std::to_string(HitsAt(engine, shared)));
            }
            CHECK(debugger.RemoveBreakpoint(shared).Ok());
            if (broke)
                debugger.Resume(Debug::ResumeMode::Continue);
            Wait(engine, 100);
        }
        CHECK_MSG(process.Alive(), std::string(backend) + ": the target died");
    }

    void CheckWatchesOnOneInstruction(Engine& engine, bool veh)
    {
        const Target::Process& process = *engine.Process();
        Debug::Debugger& debugger = engine.Debugger();
        const char* backend = veh ? "in-process" : "windows";
        const std::uint64_t damage = engine.Evaluate("TestTarget.Damage").value_or(0);
        const std::uint64_t world = process.ReadPointer(engine.Evaluate("TestTarget.g_world").value_or(0)).value_or(0);
        const std::uint64_t health = world ? process.ReadPointer(world + 8).value_or(0) : 0;
        CHECK_MSG(damage && health, backend);
        if (!damage || !health)
            return;
        const Disasm::Instruction first = engine.Disassembler().Read(process, damage, nullptr);
        CHECK_MSG(first.Memory.Written && first.Memory.Size == 4, std::string(backend) + ": Damage starts with " + first.Text());

        const auto hits = [&debugger](int id)
            {
                Debug::Watch copy;
                return debugger.CopyWatch(id, copy) ? copy.Hits : 0ull;
            };
        const auto countAt = [&debugger](int id, std::uint64_t instruction)
            {
                Debug::Watch copy;
                std::uint64_t count = 0;
                if (debugger.CopyWatch(id, copy))
                {
                    for (const Debug::WatchEntry& entry : copy.Entries)
                        count += entry.Instruction == instruction ? entry.Count : 0;
                }
                return count;
            };
        const auto callAfter = [&](int calls, std::uint64_t seen)
            {
                const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(6000);
                while (hits(calls) <= seen && std::chrono::steady_clock::now() < until)
                    Wait(engine, 20);
                Wait(engine, 150);
                return hits(calls) > seen;
            };

        struct Run
        {
            Debug::WatchKind Kind;
            bool LostBits;
        };
        std::vector<Run> runs = { { Debug::WatchKind::Writes, false } };
        if (!veh)
            runs.insert(runs.end(), { { Debug::WatchKind::Writes, true }, { Debug::WatchKind::Accesses, false }, { Debug::WatchKind::Accesses, true } });
        for (const Run& run : runs)
        {
            const std::string label = std::string(backend) + ", " + Debug::WatchKindName(run.Kind) + (run.LostBits ? ", step without data bits" : "");
            debugger.SimulateMissingStepBits(run.LostBits);
            int calls = 0;
            int data = 0;
            CHECK_MSG(debugger.StartWatch(Debug::WatchKind::Calls, damage, 1, calls).Ok(), label);
            CHECK_MSG(debugger.StartWatch(run.Kind, health, 4, data).Ok(), label);
            CHECK_MSG(callAfter(calls, 0), label + ": Damage was not called");
            const std::uint64_t dataBefore = countAt(data, damage);
            const std::uint64_t callsBefore = hits(calls);
            CHECK_MSG(callAfter(calls, callsBefore), label + ": Damage was not called again");
            const std::uint64_t dataAfter = countAt(data, damage);
            const std::uint64_t callsAfter = hits(calls);
            CHECK_MSG(callsAfter > callsBefore && dataAfter - dataBefore == callsAfter - callsBefore,
                label + ": " + std::to_string(dataAfter - dataBefore) + " hits at Damage for " + std::to_string(callsAfter - callsBefore) + " calls");
            if (run.Kind == Debug::WatchKind::Writes)
            {
                Debug::Watch watch;
                CHECK(debugger.CopyWatch(data, watch));
                CHECK_MSG(watch.Entries.size() == 1 && watch.Entries.front().Instruction == damage,
                    label + ": " + (watch.Entries.empty() ? std::string("no write recorded") : std::to_string(watch.Entries.size()) + " writers, first " + Hex(watch.Entries.front().Instruction)));
            }
            debugger.RemoveWatch(data);
            debugger.RemoveWatch(calls);
        }

        if (!veh)
        {
            debugger.SimulateMissingStepBits(true);
            int calls = 0;
            CHECK(debugger.StartWatch(Debug::WatchKind::Calls, damage, 1, calls).Ok());
            const std::uint64_t serial = debugger.Break().Serial;
            const Status set = debugger.SetBreakpoint(health, Debug::BreakpointType::Write, 4, true);
            CHECK_MSG(set.Ok(), set.Text);
            const bool broke = set && WaitForBreak(engine, serial, 4000);
            CHECK_MSG(broke, "windows, step without data bits: the write breakpoint did not stop");
            if (broke)
            {
                const Debug::BreakInfo info = debugger.Break();
                CHECK_MSG(info.Reason.find("Write") != std::string::npos && info.BreakpointAddress == health, info.Reason);
                CHECK_MSG(info.Address == first.Next(), "windows, step without data bits: stopped at " + Hex(info.Address));
            }
            CHECK(debugger.RemoveBreakpoint(health).Ok());
            if (broke)
                debugger.Resume(Debug::ResumeMode::Continue);
            debugger.RemoveWatch(calls);
        }
        debugger.SimulateMissingStepBits(false);
        Wait(engine, 100);
        CHECK_MSG(process.Alive(), std::string(backend) + ": the target died");
    }

    void CheckTraceOneThread(Engine& engine, bool veh)
    {
        Debug::Debugger& debugger = engine.Debugger();
        const char* backend = veh ? "in-process" : "windows";
        const std::uint64_t work = engine.Evaluate("TestTarget.Work").value_or(0);
        CHECK_MSG(work, backend);
        if (!work)
            return;
        Debug::TraceRequest request;
        request.Address = work;
        request.Count = 300;
        request.StepOver = veh;
        Debug::Tracer& tracer = engine.Tracer();
        const Status started = tracer.Start(engine.Process(), engine.Disassembler(), request);
        CHECK_MSG(started.Ok(), started.Text);
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(60000);
        while (started && tracer.Running() && std::chrono::steady_clock::now() < until)
            Wait(engine, 20);
        CHECK_MSG(!tracer.Running(), std::string(backend) + ": the trace did not end, " + tracer.StatusText());
        if (tracer.Running())
            tracer.Stop();
        const std::vector<Debug::TraceStep> steps = tracer.Steps();
        CHECK_MSG(!steps.empty() && steps.front().Address == work, std::string(backend) + ": " + std::to_string(steps.size()) + " steps, " + tracer.StatusText());
        std::vector<std::uint32_t> threads;
        for (const Debug::TraceStep& step : steps)
        {
            if (std::find(threads.begin(), threads.end(), step.ThreadId) == threads.end())
                threads.push_back(step.ThreadId);
        }
        std::string list;
        for (std::uint32_t thread : threads)
            list += " " + std::to_string(thread);
        CHECK_MSG(threads.size() == 1, std::string(backend) + ": a trace of " + std::to_string(steps.size()) + " steps went through " + std::to_string(threads.size()) +
            " threads:" + list);
        CHECK_MSG(!debugger.Broken() && !debugger.HasBreakpoint(work), std::string(backend) + ": the trace left the process stopped or the breakpoint set");
        if (debugger.Broken())
            debugger.Resume(Debug::ResumeMode::Continue);
        Wait(engine, 100);
        CHECK_MSG(engine.Process()->Alive(), std::string(backend) + ": the target died");

        // Work runs every millisecond: a first hit that comes while the trace is still setting its breakpoint is its first step
        int hung = 0;
        int short_ = 0;
        for (int round = 0; round < 40 && engine.Process()->Alive(); ++round)
        {
            Debug::TraceRequest quick;
            quick.Address = work;
            quick.Count = 3;
            quick.StepOver = veh;
            const Status again = tracer.Start(engine.Process(), engine.Disassembler(), quick);
            if (!again)
            {
                CHECK_MSG(false, std::string(backend) + ": trace " + std::to_string(round) + ": " + again.Text);
                break;
            }
            const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            while (tracer.Running() && std::chrono::steady_clock::now() < limit)
                Wait(engine, 20);
            if (tracer.Running())
            {
                ++hung;
                tracer.Stop();
                continue;
            }
            const std::vector<Debug::TraceStep> quickSteps = tracer.Steps();
            if (quickSteps.size() != 3 || quickSteps.front().Address != work || debugger.HasBreakpoint(work))
                ++short_;
        }
        CHECK_MSG(hung == 0, std::string(backend) + ": " + std::to_string(hung) + " of 40 traces missed the first hit of their own breakpoint and kept waiting");
        CHECK_MSG(short_ == 0, std::string(backend) + ": " + std::to_string(short_) + " of 40 traces ended without 3 steps from Work or left the breakpoint set");
        if (debugger.Broken())
            debugger.Resume(Debug::ResumeMode::Continue);
    }

    void CheckSlotReuse(Engine& engine)
    {
        Debug::Debugger& debugger = engine.Debugger();
        const std::uint64_t shared = engine.Evaluate("TestTarget.g_shared").value_or(0);
        const std::uint64_t work = engine.Evaluate("TestTarget.Work").value_or(0);
        const std::uint64_t quiet = engine.Evaluate("TestTarget.mfGapHigh").value_or(0);
        const std::uint64_t idle = engine.Evaluate("TestTarget.mfTwin").value_or(0);
        CHECK_MSG(shared && work && quiet && idle, "in-process, slot reuse");
        if (!shared || !work || !quiet || !idle)
            return;

        {
            int hot = 0;
            CHECK(debugger.StartWatch(Debug::WatchKind::Writes, shared, 4, hot).Ok());
            Wait(engine, 300);
            debugger.StopWatch(hot);
            int still = 0;
            CHECK(debugger.StartWatch(Debug::WatchKind::Writes, quiet, 1, still).Ok());
            Wait(engine, 300);
            Debug::Watch before;
            CHECK(debugger.CopyWatch(hot, before));
            CHECK_MSG(!before.Entries.empty(), "in-process, slot reuse: the watch on g_shared saw no write");
            Debug::Watch after;
            CHECK(debugger.CopyWatch(still, after));
            CHECK_MSG(after.Entries.empty(), "in-process, slot reuse: the watch on " + Hex(quiet) + ", which nothing writes, has " + std::to_string(after.Entries.size()) +
                " writers, first " + (after.Entries.empty() ? std::string("-") : Hex(after.Entries.front().Instruction)));
            debugger.RemoveWatch(still);
            debugger.RemoveWatch(hot);
        }

        {
            const std::uint64_t flag = engine.Evaluate("TestTarget.g_faultsOn").value_or(0);
            CHECK_MSG(flag, "in-process, slot reuse: no g_faultsOn");
            int read = 0;
            CHECK(debugger.StartWatch(Debug::WatchKind::Accesses, flag, 4, read).Ok());
            Wait(engine, 300);
            debugger.StopWatch(read);
            int written = 0;
            CHECK(debugger.StartWatch(Debug::WatchKind::Writes, flag, 4, written).Ok());
            Wait(engine, 300);
            Debug::Watch before;
            CHECK(debugger.CopyWatch(read, before));
            CHECK_MSG(!before.Entries.empty(), "in-process, slot reuse: the watch on g_faultsOn saw no access");
            Debug::Watch after;
            CHECK(debugger.CopyWatch(written, after));
            CHECK_MSG(after.Entries.empty(), "in-process, slot reuse: the writes watch on g_faultsOn, which only the workers read, has " + std::to_string(after.Entries.size()) +
                " writers, first " + (after.Entries.empty() ? std::string("-") : Hex(after.Entries.front().Instruction)));
            debugger.RemoveWatch(written);
            debugger.RemoveWatch(read);
        }

        {
            const std::uint64_t serial = debugger.Break().Serial;
            const Status hot = debugger.SetBreakpoint(work, Debug::BreakpointType::Execute, 1, false, Action(engine, "RCX == 1", {}, true));
            CHECK_MSG(hot.Ok(), hot.Text);
            Wait(engine, 300);
            CHECK(debugger.RemoveBreakpoint(work).Ok());
            const Status set = debugger.SetBreakpoint(idle, Debug::BreakpointType::Execute, 1, false);
            CHECK_MSG(set.Ok(), set.Text);
            const bool broke = set && WaitForBreak(engine, serial, 1000);
            const Debug::BreakInfo info = debugger.Break();
            CHECK_MSG(!broke, "in-process, slot reuse: the breakpoint at " + Hex(idle) + ", which nothing calls, stopped at " + Hex(info.Address) + " for " +
                Hex(info.BreakpointAddress));
            CHECK(debugger.RemoveBreakpoint(idle).Ok());
            if (broke)
                debugger.Resume(Debug::ResumeMode::Continue);
            Wait(engine, 100);
        }
        CHECK_MSG(engine.Process()->Alive(), "in-process, slot reuse: the target died");
    }

    std::vector<DWORD> TargetThreads(DWORD processId)
    {
        std::vector<DWORD> threads;
        HANDLE snapshot = ::CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (snapshot == INVALID_HANDLE_VALUE)
            return threads;
        THREADENTRY32 entry{ sizeof(entry) };
        if (::Thread32First(snapshot, &entry))
        {
            do
            {
                if (entry.th32OwnerProcessID == processId)
                    threads.push_back(entry.th32ThreadID);
            } while (::Thread32Next(snapshot, &entry));
        }
        ::CloseHandle(snapshot);
        return threads;
    }

    // Threads that hold `address` in one of their debug registers. Reads only
    // the given threads: a thread snapshot takes tens of milliseconds.
    std::vector<DWORD> ThreadsHolding(const std::vector<DWORD>& threads, std::uint64_t address)
    {
        std::vector<DWORD> holding;
        for (DWORD id : threads)
        {
            HANDLE thread = ::OpenThread(THREAD_GET_CONTEXT | THREAD_SUSPEND_RESUME, FALSE, id);
            if (!thread)
                continue;
            alignas(16) CONTEXT context{};
            context.ContextFlags = CONTEXT_DEBUG_REGISTERS;
            if (::SuspendThread(thread) != static_cast<DWORD>(-1))
            {
                if (::GetThreadContext(thread, &context) && (context.Dr0 == address || context.Dr1 == address || context.Dr2 == address || context.Dr3 == address))
                    holding.push_back(id);
                ::ResumeThread(thread);
            }
            ::CloseHandle(thread);
        }
        return holding;
    }

    // No thread touches `quiet`, so nothing traps on the first watch: the
    // second can reach the threads only through the agent's sweep.
    void CheckNewWatchReachesArmedThreads(Engine& engine, DWORD processId)
    {
        Debug::Debugger& debugger = engine.Debugger();
        const std::uint64_t quiet = engine.Evaluate("TestTarget.mfGapHigh").value_or(0);
        const std::uint64_t flag = engine.Evaluate("TestTarget.g_faultsOn").value_or(0);
        CHECK_MSG(quiet && flag, "in-process, new watch on armed threads");
        if (!quiet || !flag)
            return;
        Wait(engine, 300);
        const std::vector<DWORD> threads = TargetThreads(processId);
        int first = 0;
        CHECK(debugger.StartWatch(Debug::WatchKind::Writes, quiet, 1, first).Ok());
        std::vector<DWORD> armed;
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(2000);
        while (armed.size() < 6 && std::chrono::steady_clock::now() < until)
            armed = ThreadsHolding(threads, quiet);
        const auto armedAt = std::chrono::steady_clock::now();
        int second = 0;
        CHECK(debugger.StartWatch(Debug::WatchKind::Accesses, flag, 4, second).Ok());
        CHECK_MSG(armed.size() >= 6, "in-process, new watch on armed threads: the first watch reached " + std::to_string(armed.size()) + " threads");
        while (std::chrono::steady_clock::now() - armedAt < std::chrono::milliseconds(120))
            std::this_thread::yield();
        const std::vector<DWORD> reached = ThreadsHolding(armed, flag);
        CHECK_MSG(reached.size() == armed.size(), "in-process, new watch on armed threads: 120 ms after a second watch started, " + std::to_string(armed.size() - reached.size()) +
            " of " + std::to_string(armed.size()) + " threads that the sweep for the first watch had just armed still lack it");
        debugger.RemoveWatch(second);
        debugger.RemoveWatch(first);
    }

    void CheckHostSilence(Engine& engine)
    {
        Debug::Debugger& debugger = engine.Debugger();
        const Target::Process& process = *engine.Process();
        const std::uint64_t work = engine.Evaluate("TestTarget.Work").value_or(0);
        const std::uint64_t shared = engine.Evaluate("TestTarget.g_shared").value_or(0);
        CHECK(work && shared);
        if (!work || !shared)
            return;
        const Status set = debugger.SetBreakpoint(work, Debug::BreakpointType::Execute, 1, false);
        CHECK_MSG(set.Ok(), set.Text);
        const bool broke = set && WaitForBreak(engine, 0, 4000);
        CHECK_MSG(broke, "in-process: no break to test the heartbeat with");
        if (!broke)
        {
            debugger.RemoveBreakpoint(work);
            return;
        }
        std::int32_t first = 0;
        process.ReadExact(shared, &first, sizeof(first));
        debugger.PauseHeartbeat(true);
        Wait(engine, 2000);
        std::int32_t held = 0;
        process.ReadExact(shared, &held, sizeof(held));
        CHECK_MSG(held == first && debugger.Broken(), "in-process: the break ended before Manifold went silent long enough");
        Wait(engine, 3500);
        std::int32_t later = 0;
        process.ReadExact(shared, &later, sizeof(later));
        CHECK_MSG(later != first, "in-process: the target stayed stopped after Manifold went silent");
        CHECK_MSG(!debugger.Broken(), "in-process: still shown as stopped after the agent let go");
        debugger.PauseHeartbeat(false);
        CHECK(process.Alive());
    }

    namespace
    {
        bool ThreadWatches(HANDLE thread, std::uint64_t address)
        {
            alignas(16) CONTEXT context{};
            context.ContextFlags = CONTEXT_DEBUG_REGISTERS;
            if (!::GetThreadContext(thread, &context))
                return false;
            const DWORD64 slots[4] = { context.Dr0, context.Dr1, context.Dr2, context.Dr3 };
            for (int slot = 0; slot < 4; ++slot)
            {
                if (slots[slot] == address && (context.Dr7 & (1ull << (slot * 2))) != 0)
                    return true;
            }
            return false;
        }

        std::filesystem::path TargetBesideTests()
        {
            wchar_t self[MAX_PATH] = L"";
            ::GetModuleFileNameW(nullptr, self, MAX_PATH);
            return std::filesystem::path(self).parent_path() / L"TestTarget.exe";
        }

        bool StartTestTarget(PROCESS_INFORMATION& info, const std::filesystem::path& targetPath = TargetBesideTests(), const std::wstring& arguments = {})
        {
            std::wstring command = L"\"" + targetPath.wstring() + L"\"" + arguments;
            STARTUPINFOW startup{ sizeof(startup) };
            if (!::CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &info))
            {
                std::printf("could not start %ls\n", targetPath.c_str());
                return false;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(800));
            return true;
        }

        void EndTestTarget(PROCESS_INFORMATION& info, DWORD& code)
        {
            ::GetExitCodeProcess(info.hProcess, &code);
            ::TerminateProcess(info.hProcess, 0);
            ::CloseHandle(info.hThread);
            ::CloseHandle(info.hProcess);
        }
    }

    namespace
    {
        bool AgentLoaded(DWORD processId)
        {
            HANDLE snapshot = ::CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, processId);
            if (snapshot == INVALID_HANDLE_VALUE)
                return false;
            MODULEENTRY32W entry{};
            entry.dwSize = sizeof(entry);
            bool found = false;
            if (::Module32FirstW(snapshot, &entry))
            {
                do
                {
                    found = found || _wcsicmp(entry.szModule, L"ManifoldAgent.dll") == 0 || _wcsicmp(entry.szModule, L"ManifoldAgent32.dll") == 0;
                } while (::Module32NextW(snapshot, &entry));
            }
            ::CloseHandle(snapshot);
            return found;
        }

        std::int32_t ReadShared(Engine& engine)
        {
            std::int32_t value = 0;
            engine.Process()->ReadExact(engine.Evaluate("TestTarget.g_shared").value_or(0), &value, sizeof(value));
            return value;
        }

        bool SharedMoves(Engine& engine, int milliseconds)
        {
            const std::int32_t before = ReadShared(engine);
            Wait(engine, milliseconds);
            return ReadShared(engine) != before;
        }

        void SetFaults(Engine& engine, bool on)
        {
            const std::int32_t value = on ? 1 : 0;
            const std::uint64_t address = engine.Evaluate("TestTarget.g_faultsOn").value_or(0);
            const Status written = engine.Process()->Write(address, &value, sizeof(value));
            std::int32_t back = -1;
            engine.Process()->ReadExact(address, &back, sizeof(back));
            CHECK_MSG(written.Ok() && back == value, "g_faultsOn at " + Hex(address) + " reads " + std::to_string(back) + " " + written.Text);
        }
    }

    void CheckFpuAndExceptions(Engine& engine, bool veh)
    {
        Debug::Debugger& debugger = engine.Debugger();
        const Target::Process& process = *engine.Process();
        const char* backend = veh ? "in-process" : "windows";
        const std::uint64_t work = engine.Evaluate("TestTarget.Work").value_or(0);
        const std::uint64_t fault = engine.Evaluate("TestTarget.Fault").value_or(0);
        const std::uint64_t handled = engine.Evaluate("TestTarget.g_faultsHandled").value_or(0);
        CHECK_MSG(work && fault && handled, backend);
        if (!work || !fault || !handled)
            return;

        for (const double value : { 0.0, -0.0, 1.0, -2.5, 3.141592653589793, 1e-310, 6.02214076e23, -1e300 })
        {
            std::uint8_t ten[10] = {};
            Debug::DoubleToExtended(value, ten);
            const double back = Debug::ExtendedToDouble(ten);
            CHECK_MSG(back == value && std::signbit(back) == std::signbit(value), Format("%.17g came back as %.17g", value, back));
        }
        {
            const std::uint8_t one[10] = { 0, 0, 0, 0, 0, 0, 0, 0x80, 0xFF, 0x3F };
            CHECK_EQ(Debug::ExtendedToDouble(one), 1.0);
            const std::uint8_t infinity[10] = { 0, 0, 0, 0, 0, 0, 0, 0x80, 0xFF, 0xFF };
            CHECK_EQ(Debug::ExtendedText(infinity), std::string("-Inf"));
        }

        {
            const Status set = debugger.SetBreakpoint(work, Debug::BreakpointType::Execute, 1, false);
            CHECK_MSG(set.Ok(), set.Text);
            const bool broke = set && WaitForBreak(engine, 0, 4000);
            CHECK_MSG(broke, std::string(backend) + ": no break to read the FPU at");
            if (broke)
            {
                const Debug::BreakInfo info = debugger.Break();
                CHECK_MSG(info.Fpu.Valid, std::string(backend) + ": the break came without x87 registers");
                CHECK_MSG(info.Fpu.Control() == 0x027F, std::string(backend) + ": x87 control word " + Hex(info.Fpu.Control(), 4));
                CHECK_MSG(!info.Exception.Raised, backend);
            }
            CHECK(debugger.RemoveBreakpoint(work).Ok());
            if (broke)
                debugger.Resume(Debug::ResumeMode::Continue);
            Wait(engine, 100);
        }

        std::int32_t handledBefore = 0;
        process.ReadExact(handled, &handledBefore, sizeof(handledBefore));
        debugger.SetExceptionBreak(Debug::ExceptionBreak::InRegion, work, work + 1);
        SetFaults(engine, true);
        Wait(engine, 1500);
        std::int32_t handledOutside = 0;
        process.ReadExact(handled, &handledOutside, sizeof(handledOutside));
        CHECK_MSG(!debugger.Broken(), std::string(backend) + ": stopped on an exception outside the region");
        CHECK_MSG(handledOutside > handledBefore, std::string(backend) + ": the program did not handle its own exceptions (" + std::to_string(handledBefore) + " -> " + std::to_string(handledOutside) + ")");
        std::printf("  exception check %s: handled %d -> %d\n", backend, static_cast<int>(handledBefore), static_cast<int>(handledOutside));
        std::fflush(stdout);
        if (debugger.Broken())
            debugger.Resume(Debug::ResumeMode::Continue);

        debugger.SetExceptionBreak(Debug::ExceptionBreak::InRegion, fault, fault + 0x100);
        const std::uint64_t serial = debugger.Break().Serial;
        const bool broke = WaitForBreak(engine, serial, 4000);
        CHECK_MSG(broke, std::string(backend) + ": no stop on the access violation inside the region");
        if (broke)
        {
            const Debug::BreakInfo info = debugger.Break();
            CHECK_MSG(info.Exception.Raised && info.Exception.Code == 0xC0000005, std::string(backend) + ": stopped for " + info.Reason);
            CHECK_MSG(info.Exception.ParamCount == 2 && info.Exception.Params[0] == 1 && info.Exception.Params[1] == 0x10,
                std::string(backend) + ": " + Debug::DescribeException(info.Exception));
            CHECK_MSG(info.Address >= fault && info.Address < fault + 0x100, std::string(backend) + " " + Hex(info.Address));
            CHECK_MSG(info.Reason.find("writing 10") != std::string::npos, info.Reason);
            debugger.SetExceptionBreak(Debug::ExceptionBreak::Never, 0, 0);
            std::int32_t handledAtBreak = 0;
            process.ReadExact(handled, &handledAtBreak, sizeof(handledAtBreak));
            debugger.Resume(Debug::ResumeMode::Continue);
            Wait(engine, 600);
            std::int32_t handledAfter = 0;
            process.ReadExact(handled, &handledAfter, sizeof(handledAfter));
            CHECK_MSG(handledAfter > handledAtBreak, std::string(backend) + ": after Run the program did not get its exception");
        }

        debugger.SetExceptionBreak(Debug::ExceptionBreak::Always, 0, 0);
        const bool again = WaitForBreak(engine, debugger.Break().Serial, 4000);
        CHECK_MSG(again, std::string(backend) + ": no stop with Always");
        if (again)
        {
            Debug::BreakInfo info = debugger.Break();
            debugger.SetExceptionBreak(Debug::ExceptionBreak::Never, 0, 0);
            const Disasm::Instruction faulting = engine.Disassembler().Read(process, info.Registers.Rip, nullptr);
            CHECK(faulting.Valid);
            if (faulting.Valid && info.Exception.Code == 0xC0000005)
            {
                Disasm::RegisterValues skip = info.Registers;
                skip.Rip = faulting.Next();
                debugger.SetRegisters(skip);
            }
            debugger.Resume(Debug::ResumeMode::Continue);
        }
        SetFaults(engine, false);
        debugger.SetExceptionBreak(Debug::ExceptionBreak::Never, 0, 0);
        Wait(engine, 300);
        if (debugger.Broken())
            debugger.Resume(Debug::ResumeMode::Continue);
        CHECK_MSG(process.Alive(), std::string(backend) + ": the target died after the exception checks");
        CHECK_MSG(SharedMoves(engine, 300), std::string(backend) + ": the target stopped running after the exception checks");
    }

    // A memory-viewer edit over an inserted int3 keeps the breakpoint armed and records the real
    // bytes; removing the breakpoint afterwards leaves the edited bytes, not the old ones.
    void CheckWritesKeepBreakpoints(Engine& engine)
    {
        Debug::Debugger& debugger = engine.Debugger();
        const Target::Process& process = *engine.Process();
        const std::uint64_t work = engine.Evaluate("TestTarget.Work").value_or(0);
        CHECK(work != 0);
        if (!work)
            return;
        std::uint8_t clean[4]{};
        CHECK(process.ReadExact(work, clean, sizeof(clean)));
        const Status set = debugger.SetBreakpoint(work, Debug::BreakpointType::Execute, 1, false, Action(engine, "1 == 1", {}, false));
        CHECK_MSG(set.Ok(), set.Text);
        if (!set)
            return;
        const Status written = engine.Writes().Write(process, engine.ProcessGeneration(), work, clean, "test");
        CHECK_MSG(written.Ok(), written.Text);
        const MemoryWrite* entry = engine.Writes().Find(engine.Writes().LastId());
        CHECK(entry && entry->Original.size() == sizeof(clean) && std::equal(entry->Original.begin(), entry->Original.end(), clean));
        Wait(engine, 100);
        // ∑ The breakpoint keeps firing, and while a hit is stepped over the old byte is in
        //   place for a moment: one window (hit, action, continue, step, reinsert) can outlast
        //   any number of back-to-back reads, so the int3 is looked for over time.
        const auto armedWithin = [&](int milliseconds)
        {
            const ULONGLONG until = ::GetTickCount64() + static_cast<ULONGLONG>(milliseconds);
            do
            {
                std::uint8_t raw = 0;
                if (process.ReadRaw(work, &raw, 1) && raw == 0xCC)
                    return true;
                ::Sleep(1);
            } while (::GetTickCount64() < until);
            return false;
        };
        CHECK_MSG(armedWithin(500), "the int3 is gone after the write");
        CHECK_MSG(HitsAt(engine, work) > 0, "the breakpoint stopped counting after the write");
        // The registers of the thread cannot be read at the step after a hit: the int3 still goes back.
        {
            const std::uint64_t hitsBefore = HitsAt(engine, work);
            engine.Debugger().SimulateFailedStepReads(3);
            Wait(engine, 300);
            engine.Debugger().SimulateFailedStepReads(0);
            CHECK_MSG(armedWithin(500), "the int3 is gone after a step whose registers could not be read");
            Wait(engine, 200);
            CHECK_MSG(HitsAt(engine, work) > hitsBefore + 3, "the breakpoint stopped counting after a step whose registers could not be read");
            CHECK(process.Alive());
        }
        if (entry)
        {
            std::uint8_t seen[4]{};
            debugger.ReadAround(process, work, seen, sizeof(seen));
            const WriteState state = engine.Writes().StateOf(process, *entry);
            CHECK_MSG(state == WriteState::InMemory, "state " + std::to_string(static_cast<int>(state)) + ", memory without int3 " + HexBytes(seen) + ", written " + HexBytes(entry->Written));
        }
        CHECK(debugger.RemoveBreakpoint(work).Ok());
        Wait(engine, 50);
        std::uint8_t after[4]{};
        CHECK(process.ReadRaw(work, after, sizeof(after)) && std::equal(std::begin(after), std::end(after), clean));
        CHECK(process.Alive());
    }

    void CheckStepOut(Engine& engine, bool veh)
    {
        Debug::Debugger& debugger = engine.Debugger();
        const Target::Process& process = *engine.Process();
        const char* backend = veh ? "in-process" : "windows";
        const std::uint64_t work = engine.Evaluate("TestTarget.Work").value_or(0);
        CHECK(work != 0);
        if (!work)
            return;
        const Status set = debugger.SetBreakpoint(work, Debug::BreakpointType::Execute, 1, false);
        CHECK_MSG(set.Ok(), set.Text);
        const bool broke = set && WaitForBreak(engine, 0, 4000);
        CHECK_MSG(broke, std::string(backend) + ": no break to step from");
        if (!broke)
        {
            debugger.RemoveBreakpoint(work);
            return;
        }
        debugger.RemoveBreakpoint(work);
        const Debug::BreakInfo at = debugger.Break();
        const std::uint64_t returnAddress = process.ReadPointer(at.Registers.Rsp).value_or(0);

        const auto started = std::chrono::steady_clock::now();
        int steps = 0;
        std::uint64_t serial = at.Serial;
        for (; steps < 20; ++steps)
        {
            debugger.Resume(Debug::ResumeMode::StepInto);
            if (!WaitForBreak(engine, serial, 2000))
                break;
            serial = debugger.Break().Serial;
            if (debugger.Break().ThreadId != at.ThreadId)
                break;
            if (debugger.Break().Address == returnAddress)
                break;
        }
        const double perStep = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count() / std::max(1, steps + 1);
        std::printf("  %s: %.1f ms per single step\n", backend, perStep);
        CHECK_MSG(perStep < 25.0, std::string(backend) + ": a single step takes " + Format("%.1f", perStep) + " ms");
        CHECK_MSG(debugger.Break().ThreadId == at.ThreadId, std::string(backend) + ": stepping moved to another thread");
        CHECK_MSG(debugger.Break().Address == returnAddress, std::string(backend) + ": stepping out of Work by single steps ended at " + Hex(debugger.Break().Address));

        debugger.Resume(Debug::ResumeMode::Continue);
        const Status again = debugger.SetBreakpoint(work, Debug::BreakpointType::Execute, 1, false);
        CHECK_MSG(again.Ok(), again.Text);
        const bool second = again && WaitForBreak(engine, serial, 4000);
        debugger.RemoveBreakpoint(work);
        CHECK_MSG(second, std::string(backend) + ": no second break");
        if (second)
        {
            const Debug::BreakInfo inside = debugger.Break();
            const std::uint64_t expected = process.ReadPointer(inside.Registers.Rsp).value_or(0);
            debugger.Resume(Debug::ResumeMode::RunToReturn);
            const bool returned = WaitForBreak(engine, inside.Serial, 3000);
            CHECK_MSG(returned, std::string(backend) + ": step out never stopped");
            if (returned)
            {
                const Debug::BreakInfo out = debugger.Break();
                CHECK_MSG(out.Address == expected, std::string(backend) + ": step out stopped at " + Hex(out.Address) + ", not at the caller " + Hex(expected));
                CHECK_MSG(out.ThreadId == inside.ThreadId, std::string(backend) + ": step out stopped in another thread");
                CHECK_MSG(out.Registers.Rsp > inside.Registers.Rsp, std::string(backend) + ": step out stopped deeper in the stack");
                CHECK_MSG(out.Reason.find("Returned") != std::string::npos, out.Reason);
            }
        }
        if (debugger.Broken())
            debugger.Resume(Debug::ResumeMode::Continue);
        Wait(engine, 100);
        CHECK_MSG(process.Alive() && SharedMoves(engine, 300), std::string(backend) + ": the target does not run after stepping");
    }

    // Issue #17: Step Into on call rax and jmp rax stops where RAX points, Step Over
    // on call rax after the call. A thread of the target runs the code below in a loop.
    void CheckRegisterBranchSteps(Engine& engine)
    {
        Debug::Debugger& debugger = engine.Debugger();
        const Target::Process& process = *engine.Process();
        const auto page = process.Allocate(0x1000, PAGE_EXECUTE_READWRITE);
        CHECK_MSG(page.Ok(), page ? std::string() : page.Error().Text);
        if (!page)
            return;
        const std::uint64_t code = *page;
        const std::uint8_t bytes[] = {
            0x48, 0x8D, 0x05, 0x29, 0x00, 0x00, 0x00,                                           // 00 lea rax,[code+30]
            0xFF, 0xD0,                                                                         // 07 call rax
            0x48, 0x8D, 0x05, 0x10, 0x00, 0x00, 0x00,                                           // 09 lea rax,[code+20]
            0xFF, 0xE0,                                                                         // 10 jmp rax
            0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, // 12
            0xF3, 0x90,                                                                         // 20 pause
            0x8B, 0x05, 0xD8, 0x00, 0x00, 0x00,                                                 // 22 mov eax,[code+100]
            0x85, 0xC0,                                                                         // 28 test eax,eax
            0x75, 0x02,                                                                         // 2A jnz 2E
            0xEB, 0xD2,                                                                         // 2C jmp 00
            0xC3, 0x90,                                                                         // 2E ret (the thread ends)
            0xC3,                                                                               // 30 ret
        };
        const Status written = process.Write(code, bytes, sizeof(bytes));
        CHECK_MSG(written.Ok(), written.Text);
        const Status started = written ? process.CreateThread(code, 0, false) : written;
        CHECK_MSG(started.Ok(), started.Text);
        if (!started)
            return;
        const auto step = [&](std::uint64_t from, Debug::ResumeMode mode, std::uint64_t expected, const std::string& what)
            {
                const Status set = debugger.SetBreakpoint(from, Debug::BreakpointType::Execute, 1, false);
                CHECK_MSG(set.Ok(), set.Text);
                const bool broke = set && WaitForBreak(engine, debugger.Break().Serial, 4000);
                debugger.RemoveBreakpoint(from);
                CHECK_MSG(broke && debugger.Break().Address == from, what + ": no break at " + Hex(from));
                if (!broke)
                    return;
                const Debug::BreakInfo at = debugger.Break();
                debugger.Resume(mode);
                const bool stepped = WaitForBreak(engine, at.Serial, 2000);
                CHECK_MSG(stepped && debugger.Break().Address == expected,
                    what + (stepped ? " stopped at " + Hex(debugger.Break().Address) : std::string(" did not stop")) + ", expected " + Hex(expected));
                if (debugger.Broken())
                    debugger.Resume(Debug::ResumeMode::Continue);
            };
        step(code + 0x07, Debug::ResumeMode::StepOver, code + 0x09, "step over call rax");
        step(code + 0x07, Debug::ResumeMode::StepInto, code + 0x30, "step into call rax");
        step(code + 0x10, Debug::ResumeMode::StepInto, code + 0x20, "step into jmp rax");
        const std::uint32_t stop = 1;
        process.Write(code + 0x100, &stop, sizeof(stop));
        Wait(engine, 100);
    }

    void CheckDetachPaths(Engine& engine)
    {
        Debug::Debugger& debugger = engine.Debugger();
        const DWORD pid = Raw(engine.Process()->Id());
        const std::uint64_t work = engine.Evaluate("TestTarget.Work").value_or(0);
        const std::uint64_t shared = engine.Evaluate("TestTarget.g_shared").value_or(0);
        CHECK(work && shared);
        if (!work || !shared)
            return;

        for (int round = 1; round <= 3; ++round)
        {
            const std::string label = "detach round " + std::to_string(round);
            const Status attached = engine.EnsureDebugger();
            CHECK_MSG(attached.Ok(), label + ": " + attached.Text);
            if (!attached)
                return;
            if (round == 1)
            {
                const Status set = debugger.SetBreakpoint(work, Debug::BreakpointType::Execute, 1, false);
                CHECK_MSG(set.Ok(), set.Text);
                CHECK_MSG(set && WaitForBreak(engine, 0, 4000), label + ": no break before detaching");
            }
            else if (round == 2)
            {
                int writes = 0;
                const Status started = debugger.StartWatch(Debug::WatchKind::Writes, shared, 4, writes);
                CHECK_MSG(started.Ok(), started.Text);
                Wait(engine, 500);
            }
            else
            {
                const Status set = debugger.SetBreakpoint(work, Debug::BreakpointType::Execute, 1, false);
                CHECK_MSG(set.Ok(), set.Text);
                CHECK_MSG(set && WaitForBreak(engine, 0, 4000), label + ": no break before stepping");
                debugger.Resume(Debug::ResumeMode::StepInto);
            }
            const auto started = std::chrono::steady_clock::now();
            debugger.Detach();
            const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
            CHECK_MSG(took < 5000, label + ": detaching took " + std::to_string(took) + " ms");
            CHECK_MSG(!debugger.Attached(), label);
            CHECK_MSG(SharedMoves(engine, 400), label + ": the target does not run after detaching");
            Wait(engine, 1500);
            CHECK_MSG(engine.Process()->Alive(), label + ": the target died after detaching");
            CHECK_MSG(!AgentLoaded(pid), label + ": the agent is still loaded after detaching");
        }
    }

    void CheckSecondAttach(Engine& engine)
    {
        Debug::Debugger& debugger = engine.Debugger();
        const DWORD pid = Raw(engine.Process()->Id());
        const std::uint64_t work = engine.Evaluate("TestTarget.Work").value_or(0);
        const Status first = engine.EnsureDebugger();
        CHECK_MSG(first.Ok(), "second attach: " + first.Text);
        if (!first || !work)
            return;
        for (int attempt = 1; attempt <= 2; ++attempt)
        {
            const auto opened = Target::Process::Open(MakeProcessId(pid));
            CHECK_MSG(opened.Ok(), opened.Error().Text);
            if (!opened)
                return;
            (*opened)->RefreshModules();
            Debug::Debugger second;
            second.SetBackend(Debug::Backend::Veh);
            const Status attached = second.Attach(*opened);
            CHECK_MSG(!attached.Ok(), "a second in-process debugger attached to the same process");
            CHECK_MSG(attached.Text.find("another program") != std::string::npos, "second attach " + std::to_string(attempt) + ": " + attached.Text);
            CHECK(!second.Attached());
        }
        CHECK_MSG(AgentLoaded(pid), "second attach: the running agent was unloaded");
        const Status set = debugger.SetBreakpoint(work, Debug::BreakpointType::Execute, 1, false);
        CHECK_MSG(set.Ok(), set.Text);
        CHECK_MSG(set && WaitForBreak(engine, 0, 4000), "second attach: the first debugger no longer breaks");
        debugger.Detach();
        CHECK_MSG(SharedMoves(engine, 400), "second attach: the target does not run after detaching");
        Wait(engine, 1500);
        CHECK_MSG(engine.Process()->Alive(), "second attach: the target died after detaching");
        CHECK_MSG(!AgentLoaded(pid), "second attach: the agent is still loaded after the first debugger detached");
    }

    namespace
    {
        bool g_registers = false;   // the breakpoints of a loop go into the debug registers, not as int3s

        // The Windows debugger, or the in-process one, on a target of its own with a thread that runs this code round and round;
        // the bytes have to mean the same in 32 and 64 bit. The target has to outlive it.
        void WithLoop(const std::filesystem::path& targetPath, std::initializer_list<std::uint8_t> code, const std::function<void(Engine&, std::uint64_t)>& body, const std::wstring& arguments = {}, bool veh = false)
        {
            PROCESS_INFORMATION target{};
            if (!StartTestTarget(target, targetPath, arguments))
            {
                CHECK_MSG(false, "could not start the test target for a loop under a debugger");
                return;
            }
            {
                Settings settings;
                settings.UseInProcessDebugger = veh;
                settings.UseHardwareExecuteBreakpoints = g_registers;
                Engine engine(settings);
                const Status opened = engine.OpenProcess(MakeProcessId(target.dwProcessId));
                CHECK_MSG(opened.Ok(), opened.Text);
                const std::uint64_t page = opened ? engine.Process()->Allocate(0x1000, PAGE_EXECUTE_READWRITE).ValueOr(0) : 0;
                CHECK(page && engine.Process()->Write(page, code.begin(), code.size()).Ok() && engine.Process()->CreateThread(page, 0, false).Ok());
                const Status attached = page ? engine.EnsureDebugger() : opened;
                CHECK_MSG(attached.Ok() && engine.Debugger().UsingVeh() == veh, attached.Text);
                if (page && attached)
                    body(engine, page);
            }
            DWORD exit = 0;
            EndTestTarget(target, exit);
            CHECK_MSG(exit == STILL_ACTIVE, targetPath.filename().string() + " ended with " + Hex(exit, 8) + (veh ? " under the in-process debugger" : " under the Windows debugger"));
        }

        bool StopAt(Engine& engine, std::uint64_t address)
        {
            const std::uint64_t serial = engine.Debugger().Break().Serial;
            const bool stopped = engine.Debugger().SetBreakpoint(address, Debug::BreakpointType::Execute, 1, false).Ok() && WaitForBreak(engine, serial, 3000);
            CHECK_MSG(stopped, "no stop at " + Hex(address));
            return stopped;
        }

        Debug::BreakInfo Resumed(Engine& engine, Debug::ResumeMode mode)
        {
            const std::uint64_t serial = engine.Debugger().Break().Serial;
            engine.Debugger().Resume(mode);
            CHECK_MSG(WaitForBreak(engine, serial, 3000), "no stop after a step");
            return engine.Debugger().Break();
        }

        std::string Place(const Debug::BreakInfo& at, std::uint64_t code)
        {
            return (at.Address >= code ? "+" + Hex(at.Address - code) : Hex(at.Address)) + " \"" + at.Reason + "\"";
        }

        // Exports of the target, whose name depends on its bitness.
        std::uint64_t InTarget(Engine& engine, const std::string& name)
        {
            const std::uint64_t address = engine.Evaluate((engine.Process()->Is64Bit() ? "TestTarget." : "TestTarget32.") + name).value_or(0);
            CHECK_MSG(address, "no " + name + " in the target");
            return address;
        }
    }

    // Detaching at a breakpoint hands nothing to the process: not the step of the thread that is stopped at the int3, and not
    // the int3 the other threads ran into meanwhile. One that goes on behind the int3 runs into the hlt bytes of the push.
    void CheckDetachAtBreakpoint(const std::filesystem::path& targetPath)
    {
        WithLoop(targetPath, { 0x68, 0xF4, 0xF4, 0xF4, 0xF4, 0x58, 0xF3, 0x90, 0xEB, 0xF6 }, [](Engine& engine, std::uint64_t code) // push, pop, pause, jmp to the push
            {
                const std::shared_ptr<Target::Process> process = engine.Process(); // the engine closes one that ended
                for (int i = 0; i < 3; ++i)
                    CHECK(process->CreateThread(code, 0, false).Ok());
                for (int round = 1; round <= 6; ++round)
                {
                    // the last two in a process that lets no debugger break in, so the first break never comes
                    if (round == 5 && process->Is64Bit())
                    {
                        const std::uint8_t ret = 0xC3;
                        CHECK(process->Write(reinterpret_cast<std::uintptr_t>(::GetProcAddress(::GetModuleHandleW(L"ntdll.dll"), "DbgUiRemoteBreakin")), &ret, 1).Ok());
                    }
                    const Status attached = engine.EnsureDebugger();
                    CHECK_MSG(attached.Ok(), attached.Text);
                    if (attached && round % 2 == 0)
                    {
                        // one that never stops, so all threads run while it is taken out
                        CHECK(engine.Debugger().SetBreakpoint(code, Debug::BreakpointType::Execute, 1, false, Action(engine, "1 == 2", {}, true)).Ok());
                        Wait(engine, 50);
                    }
                    else if (attached)
                        StopAt(engine, code);
                    engine.Debugger().Detach();
                    Wait(engine, 200);
                    CHECK_MSG(process->Alive(), "the target ended after detach " + std::to_string(round) + " at a breakpoint");
                    if (!process->Alive())
                        return;
                }
            });
        // Run to Return steps through a long function, as a breakpoint is at the return address already.
        WithLoop(targetPath, { 0xE8, 0x04, 0, 0, 0, 0xF3, 0x90, 0xEB, 0xF7, 0xB9, 0xFF, 0xFF, 0xFF, 0x7F, 0xFF, 0xC9, 0x75, 0xFC, 0xC3 }, [](Engine& engine, std::uint64_t code) // call, pause, jmp to the call; mov ecx, dec ecx, jnz to the dec, ret
            {
                if (!StopAt(engine, code + 9) || !engine.Debugger().SetBreakpoint(code + 5, Debug::BreakpointType::Execute, 1, false).Ok())
                    return;
                engine.Debugger().Resume(Debug::ResumeMode::RunToReturn);
                Wait(engine, 100);
                CHECK(!engine.Debugger().Broken());
                engine.Debugger().Detach();
                Wait(engine, 200);
            });
        // An exception that arrives during the detach is not the reason of a stop in the next session.
        WithLoop(targetPath, { 0xF3, 0x90, 0xEB, 0xFC }, [](Engine& engine, std::uint64_t code) // pause, jmp to the pause
            {
                std::int32_t faults = 1;
                const std::uint64_t switched = InTarget(engine, "g_faultsOn");
                engine.Debugger().SetExceptionBreak(Debug::ExceptionBreak::Always, 0, 0);
                CHECK(engine.Process()->Write(switched, &faults, sizeof(faults)).Ok() && WaitForBreak(engine, 0, 3000));
                engine.Debugger().Detach();
                faults = 0;
                CHECK(engine.Process()->Write(switched, &faults, sizeof(faults)).Ok());
                Wait(engine, 200);
                engine.Debugger().SetExceptionBreak(Debug::ExceptionBreak::Never, 0, 0);
                CHECK(engine.EnsureDebugger().Ok());
                if (StopAt(engine, code))
                    CHECK_MSG(!engine.Debugger().Break().Exception.Raised, "a breakpoint after a new attach shows the exception " + Hex(engine.Debugger().Break().Exception.Code, 8) + " of the last session");
                engine.Debugger().Detach();
            });
        // Without a hardware breakpoint no single step of the program is taken for a late hit, also right after a detach.
        WithLoop(targetPath, { 0xF3, 0x90, 0xEB, 0xFC }, [](Engine& engine, std::uint64_t)
            {
                const std::uint64_t steps = InTarget(engine, "g_trapSteps");
                engine.Debugger().Detach();
                CHECK(engine.EnsureDebugger().Ok());
                Wait(engine, 100);
                const long before = engine.Process()->ReadValue<long>(steps).value_or(0);
                Wait(engine, 400);
                const long after = engine.Process()->ReadValue<long>(steps).value_or(0);
                CHECK_MSG(after > before, "the program's own single steps do not arrive after a new attach: " + std::to_string(before) + " -> " + std::to_string(after));
                engine.Debugger().Detach();
            }, L" --trap-flag");
    }

    // The trap flag of a step over pushf stays out of the flags it pushes; popf would switch it on in the program.
    void CheckStepOverPushedFlags(const std::filesystem::path& targetPath)
    {
        const auto pushed = [](Engine& engine, const Debug::BreakInfo& at, std::uint64_t expected, const char* what)
            {
                const auto flags = engine.Process()->ReadValue<std::uint32_t>(at.Registers.Rsp);
                CHECK_MSG(at.Address == expected && flags && (*flags & 0x100) == 0, std::string(what) + " ended " + std::to_string(static_cast<std::int64_t>(at.Address - expected)) +
                    " bytes from where it should, pushed flags " + Hex(flags.value_or(0)));
            };
        WithLoop(targetPath, { 0x9C, 0x90, 0x9D, 0xF3, 0x90, 0xEB, 0xF9 }, [&](Engine& engine, std::uint64_t code) // pushf, nop, popf, pause, jmp to the pushf
            {
                const std::shared_ptr<Target::Process> process = engine.Process();
                Debug::Debugger& debugger = engine.Debugger();
                for (const bool fromBefore : { false, true })
                {
                    const std::uint64_t start = fromBefore ? code + 5 : code;
                    if (!StopAt(engine, start))
                        return;
                    CHECK(debugger.RemoveBreakpoint(start).Ok());
                    if (fromBefore)
                        CHECK_EQ(Resumed(engine, Debug::ResumeMode::StepInto).Address, code);
                    pushed(engine, Resumed(engine, Debug::ResumeMode::StepInto), code + 1, fromBefore ? "a second step, over pushf," : "a step over pushf");
                    debugger.Resume(Debug::ResumeMode::Continue);
                    Wait(engine, 200);
                    CHECK_MSG(process->Alive(), "the target ended after a step over pushf");
                    if (!process->Alive())
                        return;
                }
                // a breakpoint whose condition never holds steps over the pushf by itself
                CHECK(debugger.SetBreakpoint(code, Debug::BreakpointType::Execute, 1, false, Action(engine, "1 == 2", {}, true)).Ok());
                Wait(engine, 300);
                CHECK_MSG(process->Alive(), "the target ended with a breakpoint on pushf that never stops");
                debugger.RemoveBreakpoint(code);
                Wait(engine, 100);
            });
        // A trap flag the program set itself is its own, and stays in what it pushes.
        WithLoop(targetPath, { 0xF3, 0x90, 0xEB, 0xFC, 0x9C, 0x81, 0x0C, 0x24, 0x00, 0x01, 0x00, 0x00, 0x9D, 0x9C, 0xEB, 0xFE }, [](Engine& engine, std::uint64_t code) // pause, jmp to the pause; pushf, or dword [sp],100, popf, pushf, jmp to itself
            {
                const std::uint8_t nops[2] = { 0x90, 0x90 };
                CHECK(engine.Debugger().SetBreakpoint(code + 0xD, Debug::BreakpointType::Execute, 1, false).Ok() && engine.Process()->Write(code + 2, nops, sizeof(nops)).Ok());
                CHECK_MSG(WaitForBreak(engine, 0, 3000) && engine.Debugger().Break().Address == code + 0xD, "no stop at the second pushf");
                const Debug::BreakInfo after = Resumed(engine, Debug::ResumeMode::StepInto);
                const auto flags = engine.Process()->ReadValue<std::uint32_t>(after.Registers.Rsp);
                CHECK_MSG(after.Address == code + 0xE && flags && (*flags & 0x100), "the program's own trap flag is gone from what it pushed: " + Hex(flags.value_or(0)));
                Disasm::RegisterValues registers = after.Registers;
                registers.Flags &= ~0x100ull; // nobody in the target handles its step
                engine.Debugger().SetRegisters(registers);
                engine.Debugger().Resume(Debug::ResumeMode::Continue);
                Wait(engine, 200);
            });
        // Run to Return steps over the pushf of a function, as a breakpoint is at the return address already.
        WithLoop(targetPath, { 0xE8, 0x04, 0, 0, 0, 0xF3, 0x90, 0xEB, 0xF7, 0x90, 0x9C, 0xE8, 0x02, 0, 0, 0, 0x9D, 0xC3, 0xC3 }, [&](Engine& engine, std::uint64_t code) // call, pause, jmp to the call; nop, pushf, call, popf, ret; ret
            {
                Debug::Debugger& debugger = engine.Debugger();
                if (!StopAt(engine, code + 9) || !debugger.SetBreakpoint(code + 5, Debug::BreakpointType::Execute, 1, false).Ok())
                    return;
                pushed(engine, Resumed(engine, Debug::ResumeMode::RunToReturn), code + 0x10, "Run to Return over pushf");
                CHECK(debugger.RemoveBreakpoint(code + 5).Ok() && debugger.RemoveBreakpoint(code + 9).Ok());
                debugger.Resume(Debug::ResumeMode::Continue);
                Wait(engine, 200);
            });
    }

    // Going on runs the instruction the thread stands on, also when a breakpoint was put there meanwhile, and a stop ends the
    // steps that are under way.
    void CheckGoOnFromBreakpoint(const std::filesystem::path& targetPath)
    {
        constexpr auto kExecute = Debug::BreakpointType::Execute;
        WithLoop(targetPath, { 0x90, 0x90, 0x90, 0xF3, 0x90, 0xEB, 0xF9 }, [](Engine& engine, std::uint64_t code) // three nops, pause, jmp to the first
            {
                Debug::Debugger& debugger = engine.Debugger();
                const auto goes = [&](Debug::ResumeMode mode, std::uint64_t expected, const char* what)
                    {
                        const Debug::BreakInfo at = Resumed(engine, mode);
                        CHECK_MSG(at.Address == code + expected, std::string(what) + " stopped at " + Place(at, code) + ", not at +" + Hex(expected));
                    };
                if (!StopAt(engine, code) || !debugger.SetBreakpoint(code + 1, kExecute, 1, false).Ok())
                    return;
                goes(Debug::ResumeMode::StepInto, 1, "a step onto a breakpoint");
                goes(Debug::ResumeMode::StepInto, 2, "a step from a breakpoint that was stepped onto");
                goes(Debug::ResumeMode::Continue, 0, "Run after these steps");
                CHECK(debugger.RemoveBreakpoint(code + 1).Ok());
                goes(Debug::ResumeMode::StepInto, 1, "a step");
                CHECK(debugger.SetBreakpoint(code + 1, kExecute, 1, false).Ok());
                goes(Debug::ResumeMode::Continue, 0, "Run from an instruction that just got a breakpoint");
                CHECK(debugger.SetBreakpoint(code + 2, kExecute, 1, false).Ok());
                Disasm::RegisterValues registers = debugger.Break().Registers;
                registers.Rip = code + 1;
                debugger.SetRegisters(registers);
                goes(Debug::ResumeMode::Continue, 2, "Run from a breakpoint the thread was moved to");
                goes(Debug::ResumeMode::Continue, 0, "Run to the breakpoint it was moved away from");
                CHECK(debugger.RemoveBreakpoint(code + 1).Ok() && debugger.RemoveBreakpoint(code + 2).Ok());
                CHECK(debugger.SetBreakpoint(code + 1, kExecute, 1, false, Action(engine, {}, "ESI = 5", false)).Ok());
                goes(Debug::ResumeMode::StepInto, 1, "a step onto a breakpoint that changes a register");
                goes(Debug::ResumeMode::Continue, 0, "Run from a breakpoint that changes a register");
                CHECK_MSG(debugger.Break().Registers.Rsi == 5, "a breakpoint that changes a register did nothing after a step onto it");
                CHECK(debugger.RemoveBreakpoint(code).Ok() && debugger.RemoveBreakpoint(code + 1).Ok());
                debugger.Resume(Debug::ResumeMode::Continue);
                Wait(engine, 200);
                CHECK_MSG(!debugger.Broken(), "stopped at " + Place(debugger.Break(), code) + " without a breakpoint");
            });
        // Run to Return steps, as a breakpoint is at the return address already, and a breakpoint on the way stops the same thread or another one.
        for (const bool other : { false, true })
        {
            // call, pause, jmp to the call; nop, mov ecx, nop, dec ecx, jnz to the dec, ret; pause, jmp to the pause
            WithLoop(targetPath, { 0xE8, 0x04, 0, 0, 0, 0xF3, 0x90, 0xEB, 0xF7, 0x90, 0xB9, 0xFF, 0xFF, 0xFF, 0x7F, 0x90, 0xFF, 0xC9, 0x75, 0xFC, 0xC3, 0xF3, 0x90, 0xEB, 0xFC }, [other](Engine& engine, std::uint64_t code)
                {
                    Debug::Debugger& debugger = engine.Debugger();
                    const std::uint64_t onTheWay = code + (other ? 0x15 : 0xF);
                    if (!StopAt(engine, code + 9) || !debugger.SetBreakpoint(code + 5, kExecute, 1, false).Ok() || (!other && !debugger.SetBreakpoint(onTheWay, kExecute, 1, false).Ok()))
                        return;
                    std::uint64_t serial = debugger.Break().Serial;
                    debugger.Resume(Debug::ResumeMode::RunToReturn);
                    if (other)
                    {
                        Wait(engine, 100);
                        CHECK(engine.Process()->CreateThread(onTheWay, 0, false).Ok() && debugger.SetBreakpoint(onTheWay, kExecute, 1, false).Ok());
                    }
                    CHECK_MSG(WaitForBreak(engine, serial, 3000) && debugger.Break().Address == onTheWay, "no stop on the way to the return");
                    for (const std::uint64_t at : { code + 5, code + 9, onTheWay })
                        CHECK(debugger.RemoveBreakpoint(at).Ok());
                    const std::uint8_t nops[2] = { 0x90, 0x90 }; // over the jnz, so the function returns
                    CHECK(engine.Process()->Write(code + 0x12, nops, sizeof(nops)).Ok());
                    serial = debugger.Break().Serial;
                    debugger.Resume(Debug::ResumeMode::Continue);
                    const bool again = WaitForBreak(engine, serial, 700);
                    CHECK_MSG(!again, std::string(other ? "a stop in another thread" : "a stop") + " during Run to Return, then Run: stopped at " + Place(debugger.Break(), code) + " without a breakpoint");
                });
        }
        // An exception stops a step; the handler of the program goes on with the flags it was given, the trap flag of the step among them.
        WithLoop(targetPath, { 0xF3, 0x90, 0xEB, 0xFC }, [](Engine& engine, std::uint64_t) // pause, jmp to the pause
            {
                Debug::Debugger& debugger = engine.Debugger();
                const std::uint64_t fault = InTarget(engine, "Fault");
                const std::int32_t on = 1;
                CHECK(engine.Process()->Write(InTarget(engine, "g_faultsOn"), &on, sizeof(on)).Ok());
                if (!StopAt(engine, fault))
                    return;
                CHECK(debugger.RemoveBreakpoint(fault).Ok());
                debugger.SetExceptionBreak(Debug::ExceptionBreak::Always, 0, 0);
                for (int steps = 0; steps < 10 && !debugger.Break().Exception.Raised; ++steps)
                    Resumed(engine, Debug::ResumeMode::StepInto);
                CHECK_MSG(debugger.Break().Exception.Raised, "no exception after ten steps into Fault");
                debugger.SetExceptionBreak(Debug::ExceptionBreak::Never, 0, 0);
                const std::uint64_t serial = debugger.Break().Serial;
                debugger.Resume(Debug::ResumeMode::Continue);
                const bool again = WaitForBreak(engine, serial, 700);
                CHECK_MSG(!again, "an exception during a step, then Run: stopped at " + Place(debugger.Break(), fault) + " without a breakpoint");
            });
        // In 32 bit Break shows the main thread, here in a long Sleep. Another thread that comes out of its own Sleep stops at a breakpoint put there.
        WithLoop(targetPath, { 0xF3, 0x90, 0xEB, 0xFC }, [](Engine& engine, std::uint64_t code) // pause, jmp to the pause
            {
                if (engine.Process()->Is64Bit())
                    return;
                Debug::Debugger& debugger = engine.Debugger();
                const std::uint64_t sleep = engine.Evaluate("kernel32.Sleep").value_or(0);
                for (const auto& [at, milliseconds] : { std::pair{ code + 0x100, 5000 }, std::pair{ code + 0x120, 5 } })
                {
                    std::uint8_t loop[14] = { 0x68, 0, 0, 0, 0, 0xB8, 0, 0, 0, 0, 0xFF, 0xD0, 0xEB, 0xF2 }; // Sleep(milliseconds) round and round
                    std::memcpy(loop + 1, &milliseconds, 4);
                    std::memcpy(loop + 6, &sleep, 4);
                    CHECK(sleep && engine.Process()->Write(at, loop, sizeof(loop)).Ok());
                }
                CHECK(debugger.BreakNow().Ok() && WaitForBreak(engine, 0, 3000));
                Disasm::RegisterValues registers = debugger.Break().Registers;
                registers.Rip = code + 0x100;
                debugger.SetRegisters(registers);
                std::uint64_t serial = debugger.Break().Serial;
                debugger.Resume(Debug::ResumeMode::Continue);
                CHECK(engine.Process()->CreateThread(code + 0x120, 0, false).Ok());
                Wait(engine, 200);
                CHECK(debugger.BreakNow().Ok() && WaitForBreak(engine, serial, 3000));
                const std::uint64_t place = debugger.Break().Address;
                CHECK(debugger.SetBreakpoint(place, kExecute, 1, false).Ok());
                serial = debugger.Break().Serial;
                debugger.Resume(Debug::ResumeMode::Continue);
                CHECK_MSG(WaitForBreak(engine, serial, 1500) && debugger.Break().Address == place, "no stop at a breakpoint put where Break shows the main thread in a system call, though another thread passes it");
                CHECK(debugger.RemoveBreakpoint(place).Ok());
                debugger.Resume(Debug::ResumeMode::Continue);
            });
    }

    namespace
    {
        // Code whose instruction at "bad" faults round after round: a vectored handler of the process works for some milliseconds and goes on behind it, with the
        // flags it was given or without the trap flag, as __except does. With 1 at "hold" the rounds stand still; "passes" counts them. Gives the labels.
        std::map<std::string, std::uint64_t> FaultRounds(Engine& engine, int milliseconds, bool keepFlags)
        {
            const std::string add = Hex(engine.Evaluate("ntdll.RtlAddVectoredExceptionHandler").value_or(0));
            const std::string sleep = Hex(engine.Evaluate("kernel32.Sleep").value_or(0));
            const std::string work = std::to_string(milliseconds);
            const std::string code = engine.Process()->Is64Bit() ?
                "sub rsp,28\nmov ecx,1\nmov rdx,handler\nmov rax," + add + "\ncall rax\nagain:\nmov rcx,passes\ninc dword ptr [rcx]\nxor eax,eax\nover:\ncall empty\nbad:\nmov eax,[rax]\nstay:\npause\nmov rcx,hold\ncmp dword ptr [rcx],0\njne stay\njmp again\nempty:\nret\n"
                "handler:\nmov rax,[rcx]\ncmp dword ptr [rax],C0000005\njne other\nmov rax,[rcx+8]\nadd qword ptr [rax+F8],2\n" + (keepFlags ? "" : "and dword ptr [rax+44],FFFFFEFF\n") +
                "sub rsp,28\nmov ecx,#" + work + "\nmov rax," + sleep + "\ncall rax\nadd rsp,28\nmov eax,FFFFFFFF\nret\nother:\nxor eax,eax\nret\nhold:\ndd 0\npasses:\ndd 0\n" :
                "push handler\npush 1\nmov eax," + add + "\ncall eax\nagain:\ninc dword ptr [passes]\nxor eax,eax\nover:\ncall empty\nbad:\nmov eax,[eax]\nstay:\npause\ncmp dword ptr [hold],0\njne stay\njmp again\nempty:\nret\n"
                "handler:\nmov eax,[esp+4]\nmov ecx,[eax]\ncmp dword ptr [ecx],C0000005\njne other\nmov eax,[eax+4]\nadd dword ptr [eax+B8],2\n" + (keepFlags ? "" : "and dword ptr [eax+C0],FFFFFEFF\n") +
                "push #" + work + "\nmov eax," + sleep + "\ncall eax\nmov eax,FFFFFFFF\nret 4\nother:\nxor eax,eax\nret 4\nhold:\ndd 0\npasses:\ndd 0\n";
            std::string script = "alloc(rounds,$1000)\n";
            for (const char* label : { "again", "over", "bad", "stay", "empty", "handler", "other", "hold", "passes" })
                script += std::string("label(") + label + ")\n";
            Asm::AaMemory memory;
            const Asm::AaResult result = engine.AutoAssemble(script + "rounds:\n" + code, Asm::AaSection::Whole, memory, false, "fault rounds");
            CHECK_MSG(result.Ok() && !memory.Allocations.empty(), result.Error.Text + " in line " + std::to_string(result.Line));
            std::map<std::string, std::uint64_t> at(result.Labels.begin(), result.Labels.end());
            at["start"] = memory.Allocations.empty() ? 0 : memory.Allocations.front().Address;
            return at;
        }
    }

    // Step Over stops behind the call, also when a breakpoint is there already.
    void CheckStepOverToBreakpoint(const std::filesystem::path& targetPath)
    {
        WithLoop(targetPath, { 0xE8, 0x04, 0, 0, 0, 0xF3, 0x90, 0xEB, 0xF7, 0x90, 0xC3 }, [](Engine& engine, std::uint64_t code) // call, pause, jmp to the call; nop, ret
            {
                Debug::Debugger& debugger = engine.Debugger();
                if (!StopAt(engine, code) || !debugger.SetBreakpoint(code + 5, Debug::BreakpointType::Execute, 1, false).Ok())
                    return;
                Debug::BreakInfo at = Resumed(engine, Debug::ResumeMode::StepOver);
                CHECK_MSG(at.Address == code + 5, "Step Over a call with a breakpoint behind it stopped at " + Place(at, code) + ", not at +5");
                // one that never stops does not end the step
                CHECK(debugger.SetBreakpointAction(code + 5, Action(engine, "1 == 2", {}, true)).Ok());
                CHECK_EQ(Resumed(engine, Debug::ResumeMode::Continue).Address, code);
                at = Resumed(engine, Debug::ResumeMode::StepOver);
                CHECK_MSG(at.Address == code + 5 || at.Address == code + 9, "Step Over a call with a breakpoint behind it that never stops ended at " + Place(at, code));
                CHECK(debugger.RemoveBreakpoint(code).Ok() && debugger.RemoveBreakpoint(code + 5).Ok());
                debugger.Resume(Debug::ResumeMode::Continue);
                Wait(engine, 200);
                CHECK_MSG(!debugger.Broken(), "stopped at " + Place(debugger.Break(), code) + " without a breakpoint");
            });
        // a fault there may have left its int3 out
        WithLoop(targetPath, { 0xF3, 0x90, 0xEB, 0xFC }, [](Engine& engine, std::uint64_t) // pause, jmp to the pause
            {
                Debug::Debugger& debugger = engine.Debugger();
                auto at = FaultRounds(engine, 0, false);
                CHECK(debugger.SetBreakpoint(at["bad"], Debug::BreakpointType::Execute, 1, false).Ok() && engine.Process()->CreateThread(at["start"], 0, false).Ok());
                CHECK(WaitForBreak(engine, 0, 3000));
                debugger.Resume(Debug::ResumeMode::Continue);
                Wait(engine, 100);
                if (debugger.Broken() || !StopAt(engine, at["over"]))
                    return;
                const Debug::BreakInfo to = Resumed(engine, Debug::ResumeMode::StepOver);
                CHECK_MSG(to.Address == at["bad"], "Step Over a call to a breakpoint on an instruction that faulted before stopped at " + Place(to, at["over"]) + ", not at +5");
            });
    }

    // In-process: the thread that Break stopped goes no further than the first step asks for.
    void CheckStepAfterBreak(const std::filesystem::path& targetPath)
    {
        WithLoop(targetPath, { 0xF3, 0x90, 0xEB, 0xFC, 0xFF, 0x03, 0xEB, 0xFC }, [](Engine& engine, std::uint64_t code) // pause, jmp to the pause; inc dword [bx], jmp to the inc
            {
                Debug::Debugger& debugger = engine.Debugger();
                const auto broken = [&]()
                    {
                        const std::uint64_t serial = debugger.Break().Serial;
                        const bool stopped = debugger.BreakNow().Ok() && WaitForBreak(engine, serial, 3000);
                        CHECK_MSG(stopped, "in-process: Break did not stop the process");
                        return stopped;
                    };
                const std::uint64_t counter = code + 0x100;
                const auto rounds = [&]() { return engine.Process()->ReadValue<std::uint32_t>(counter).value_or(0); };
                if (!broken())
                    return;
                Disasm::RegisterValues registers = debugger.Break().Registers; // the main thread, which Break always takes
                registers.Rip = code + 4;
                registers.Rbx = counter;
                debugger.SetRegisters(registers);
                debugger.Resume(Debug::ResumeMode::Continue);
                Wait(engine, 200);
                CHECK(rounds() > 0);
                for (int round = 1; round <= 5; ++round)
                {
                    if (!broken())
                        return;
                    const std::uint64_t from = debugger.Break().Address;
                    const std::uint32_t before = rounds();
                    CHECK_MSG(from == code + 4 || from == code + 6, "in-process: Break stopped at " + Place(debugger.Break(), code));
                    // one put where the thread stands does not stop it there again
                    if (round > 3)
                        CHECK(debugger.SetBreakpoint(from, Debug::BreakpointType::Execute, 1, false).Ok());
                    const Debug::BreakInfo at = Resumed(engine, Debug::ResumeMode::StepInto);
                    CHECK_MSG(at.Address == (from == code + 4 ? code + 6 : code + 4) && rounds() - before <= 1, "in-process: the first step after Break went from +" + Hex(from - code) + " to " + Place(at, code) +
                        " and " + std::to_string(rounds() - before) + " rounds on");
                    CHECK(debugger.RemoveBreakpoint(from).Ok());
                    debugger.Resume(Debug::ResumeMode::Continue);
                    Wait(engine, 50);
                }
            }, {}, true);
    }

    // In-process: a step needs a debug register; without a free one the thread runs on, and the log says so.
    void CheckStepWithoutRegister(const std::filesystem::path& targetPath)
    {
        WithLoop(targetPath, { 0x90, 0x90, 0xF3, 0x90, 0xEB, 0xFA }, [](Engine& engine, std::uint64_t code) // nop, nop, pause, jmp to the first nop
            {
                Debug::Debugger& debugger = engine.Debugger();
                if (!StopAt(engine, code))
                    return;
                const auto warnings = [last = RuntimeLog::Last()]()
                    {
                        const std::vector<LogEntry> entries = RuntimeLog::Entries();
                        return std::count_if(entries.begin(), entries.end(), [&](const LogEntry& entry) { return entry.Serial > (last ? last->Serial : 0) && entry.Level == LogLevel::Warning && entry.Area == "Debugger"; });
                    };
                for (int i = 1; i <= 2; ++i)
                    CHECK(debugger.SetBreakpoint(code + 0x800 + static_cast<std::uint64_t>(i), Debug::BreakpointType::Execute, 1, false).Ok());
                CHECK_EQ(Resumed(engine, Debug::ResumeMode::StepInto).Address, code + 1);
                CHECK_EQ(warnings(), 0);
                CHECK(debugger.SetBreakpoint(code + 0x803, Debug::BreakpointType::Execute, 1, false).Ok());
                debugger.Resume(Debug::ResumeMode::StepInto);
                CHECK_MSG(warnings() == 1, "in-process: a step with all four debug registers in use let the process run on without a word, " + std::to_string(warnings()) + " warnings");
            }, {}, true);
        // A trace whose step has no register ends, as nothing stops the process for it again.
        WithLoop(targetPath, { 0xF3, 0x90, 0xEB, 0xFC, 0x90, 0x90, 0xF3, 0x90, 0xEB, 0xFC }, [](Engine& engine, std::uint64_t code) // pause, jmp to the pause; nop, nop, pause, jmp to the pause
            {
                for (int i = 1; i <= 3; ++i)
                    CHECK(engine.Debugger().SetBreakpoint(code + 0x800 + static_cast<std::uint64_t>(i), Debug::BreakpointType::Execute, 1, false).Ok());
                Debug::Tracer& tracer = engine.Tracer();
                Debug::TraceRequest request;
                request.Address = code + 4;
                request.Count = 5;
                CHECK(tracer.Start(engine.Process(), engine.Disassembler(), request).Ok());
                Wait(engine, 500);
                const std::uint8_t onward = 0; // the first jmp goes to the traced code
                CHECK(engine.Process()->Write(code + 3, &onward, 1).Ok());
                for (int i = 0; i < 30 && tracer.Running(); ++i)
                    Wait(engine, 100);
                CHECK_MSG(!tracer.Running() && tracer.StatusText().find("no debug register") != std::string::npos && !engine.Debugger().Stepping(), "in-process: a trace whose step had no free register " +
                    std::string(tracer.Running() ? "still waits" : "ended") + " with \"" + tracer.StatusText() + "\"" + (engine.Debugger().Stepping() ? ", the debugger still steps" : ""));
                tracer.Stop();
            }, {}, true);
        // With one register left it goes to where a conditional jump leads.
        WithLoop(targetPath, { 0x31, 0xC0, 0x74, 0x02, 0x90, 0x90, 0xF3, 0x90, 0xEB, 0xF6 }, [](Engine& engine, std::uint64_t code) // xor eax eax, jz over the nops, nop, nop, pause, jmp to the xor
            {
                Debug::Debugger& debugger = engine.Debugger();
                if (!StopAt(engine, code))
                    return;
                for (int i = 1; i <= 2; ++i)
                    CHECK(debugger.SetBreakpoint(code + 0x800 + static_cast<std::uint64_t>(i), Debug::BreakpointType::Execute, 1, false).Ok());
                for (const std::uint8_t jump : { 0x74, 0x75 }) // jz, jnz
                {
                    CHECK(engine.Process()->Write(code + 2, &jump, 1).Ok());
                    CHECK_EQ(Resumed(engine, Debug::ResumeMode::StepInto).Address, code + 2);
                    const std::uint64_t expected = jump == 0x74 ? 6 : 4;
                    const Debug::BreakInfo at = Resumed(engine, Debug::ResumeMode::StepInto);
                    CHECK_MSG(at.Address == code + expected, "in-process: a step at a conditional jump with one free register stopped at " + Place(at, code) + ", not at +" + Hex(expected));
                    if (at.Address != code)
                        CHECK_EQ(Resumed(engine, Debug::ResumeMode::Continue).Address, code);
                }
            }, {}, true);
    }

    // Step Over a function that calls itself stops in the frame of the call, not when a deeper one comes back to the same place.
    void CheckStepOverRecursion(const std::filesystem::path& targetPath)
    {
        for (const bool veh : { false, true })
        {
            // mov ecx 3, call, pause, jmp to the mov; dec ecx, jle to the ret, call itself, ret; for 32 bit: pop eax, sub esp 10, push eax, ret
            WithLoop(targetPath, { 0xB9, 0x03, 0, 0, 0, 0xE8, 0x04, 0, 0, 0, 0xF3, 0x90, 0xEB, 0xF2, 0xFF, 0xC9, 0x7E, 0x05, 0xE8, 0xF7, 0xFF, 0xFF, 0xFF, 0xC3, 0x58, 0x83, 0xEC, 0x10, 0x50, 0xC3 }, [veh](Engine& engine, std::uint64_t code)
                {
                    Debug::Debugger& debugger = engine.Debugger();
                    const char* backend = veh ? "in-process" : "windows";
                    const std::uint64_t call = code + 0x12;
                    CHECK(debugger.SetBreakpoint(call, Debug::BreakpointType::Execute, 1, false, Action(engine, "ECX == 2", {}, true)).Ok() && WaitForBreak(engine, 0, 3000));
                    const Debug::BreakInfo from = debugger.Break();
                    CHECK(debugger.RemoveBreakpoint(call).Ok());
                    if (engine.Process()->Is64Bit())
                    {
                        const Debug::BreakInfo at = Resumed(engine, Debug::ResumeMode::StepOver);
                        CHECK_MSG(at.Address == call + 5 && at.Registers.Rsp == from.Registers.Rsp, std::string(backend) + ": Step Over a call of itself at stack " + Hex(from.Registers.Rsp) + " stopped at " + Place(at, code) +
                            ", stack " + Hex(at.Registers.Rsp));
                    }
                    else
                    {
                        // a helper that makes room on the stack for its caller, as compilers have them, comes back with less of it
                        const std::int32_t helper = 0x18 - 0x17;
                        CHECK(engine.Process()->Write(call + 1, &helper, sizeof(helper)).Ok());
                        const Debug::BreakInfo at = Resumed(engine, Debug::ResumeMode::StepOver);
                        CHECK_MSG(at.Address == call + 5 && at.Registers.Rsp == from.Registers.Rsp - 0x10, std::string(backend) + ": Step Over a call that lowers the stack stopped at " + Place(at, code));
                        Disasm::RegisterValues registers = at.Registers;
                        registers.Rsp = from.Registers.Rsp;
                        debugger.SetRegisters(registers);
                        const std::int32_t itself = 0xE - 0x17;
                        CHECK(engine.Process()->Write(call + 1, &itself, sizeof(itself)).Ok());
                    }
                    debugger.Resume(Debug::ResumeMode::Continue);
                    Wait(engine, 100);
                }, {}, veh);
            // a call of the next instruction, how code finds out where it is, never comes back to its own frame
            WithLoop(targetPath, { 0xE8, 0, 0, 0, 0, 0x58, 0xF3, 0x90, 0xEB, 0xF6 }, [veh](Engine& engine, std::uint64_t code) // call the pop, pop eax, pause, jmp to the call
                {
                    if (!StopAt(engine, code))
                        return;
                    const Debug::BreakInfo at = Resumed(engine, Debug::ResumeMode::StepOver);
                    CHECK_MSG(at.Address == code + 5, std::string(veh ? "in-process" : "windows") + ": Step Over a call of the next instruction stopped at " + Place(at, code) + ", not at +5");
                }, {}, veh);
        }
    }

    // Step Over a repeated instruction stops behind it, also from a breakpoint on it.
    void CheckStepOverRepeat(const std::filesystem::path& targetPath)
    {
        WithLoop(targetPath, { 0xF3, 0x90, 0xEB, 0xFC, 0x90, 0xF3, 0xA4, 0x90, 0xEB, 0xF6 }, [](Engine& engine, std::uint64_t code) // pause, jmp to the pause; nop, rep movsb, nop, jmp to the pause
            {
                Debug::Debugger& debugger = engine.Debugger();
                for (const bool marked : { false, true })
                {
                    if (!StopAt(engine, code))
                        return;
                    CHECK(debugger.RemoveBreakpoint(code).Ok());
                    Disasm::RegisterValues registers = debugger.Break().Registers;
                    registers.Rip = code + 4;
                    registers.Rcx = 0x20;
                    registers.Rsi = code + 0x800;
                    registers.Rdi = code + 0x900;
                    debugger.SetRegisters(registers);
                    if (marked)
                        CHECK(debugger.SetBreakpoint(code + 5, Debug::BreakpointType::Execute, 1, false).Ok());
                    CHECK_EQ(Resumed(engine, marked ? Debug::ResumeMode::Continue : Debug::ResumeMode::StepInto).Address, code + 5);
                    const Debug::BreakInfo at = Resumed(engine, Debug::ResumeMode::StepOver);
                    CHECK_MSG(at.Address == code + 7 && at.Registers.Rcx == 0, std::string("Step Over rep movsb") + (marked ? " from a breakpoint on it" : "") + " stopped at " + Place(at, code) + " with " +
                        std::to_string(at.Registers.Rcx) + " rounds left");
                    std::uint8_t raw = 0;
                    CHECK(engine.Process()->ReadRaw(code + 5, &raw, 1));
                    CHECK_EQ(raw, marked ? 0xCC : 0xF3);
                    CHECK(debugger.RemoveBreakpoint(code + 5).Ok());
                    debugger.Resume(Debug::ResumeMode::Continue);
                }
                Wait(engine, 100);
            });
    }

    // Two watches on one address, what accesses it and what writes to it, each with its own hits and its own end.
    void CheckTwoWatchesOnAddress(const std::filesystem::path& targetPath)
    {
        for (const bool veh : { false, true })
        {
            WithLoop(targetPath, { 0xF3, 0x90, 0xEB, 0xFC }, [veh](Engine& engine, std::uint64_t) // pause, jmp to the pause
                {
                    Debug::Debugger& debugger = engine.Debugger();
                    const std::string backend = veh ? "in-process" : "windows";
                    const std::uint64_t shared = InTarget(engine, "g_shared");
                    const auto hits = [&](int id)
                        {
                            Debug::Watch watch;
                            return debugger.CopyWatch(id, watch) ? watch.Hits : 0ull;
                        };
                    int writes = 0;
                    int accesses = 0;
                    const Status first = debugger.StartWatch(Debug::WatchKind::Writes, shared, 4, writes);
                    const Status second = debugger.StartWatch(Debug::WatchKind::Accesses, shared, 4, accesses);
                    CHECK_MSG(first.Ok() && second.Ok(), backend + ": a second watch on one address: " + first.Text + second.Text);
                    if (!first || !second)
                        return;
                    CHECK_MSG(debugger.FreeHardwareSlots() == 2, backend + ": two watches leave " + std::to_string(debugger.FreeHardwareSlots()) + " of 4 debug registers free");
                    Wait(engine, 500);
                    CHECK_MSG(hits(writes) > 0 && hits(accesses) > 0, backend + ": two watches on one address recorded " + std::to_string(hits(writes)) + " writes and " + std::to_string(hits(accesses)) + " accesses");
                    debugger.StopWatch(writes);
                    Wait(engine, 100);
                    const std::uint64_t stopped = hits(writes);
                    const std::uint64_t before = hits(accesses);
                    Wait(engine, 500);
                    CHECK_MSG(hits(writes) == stopped && hits(accesses) > before, backend + ": the end of one watch on an address did not leave the other one alone");
                    int later = 0; // in the debug register of the stopped one, whose window is still open
                    CHECK(debugger.StartWatch(Debug::WatchKind::Accesses, shared, 4, later).Ok());
                    Wait(engine, 500);
                    const std::uint64_t recorded = hits(later);
                    debugger.ClearWatch(writes);
                    Wait(engine, 100);
                    const std::uint64_t cleared = hits(later);
                    CHECK_MSG(recorded > 0 && cleared >= recorded, backend + ": clearing a stopped watch took a later one from " + std::to_string(recorded) + " to " + std::to_string(cleared) + " hits");
                    debugger.RemoveWatch(writes);
                    Wait(engine, 100);
                    const std::uint64_t removed = hits(later);
                    Wait(engine, 500);
                    CHECK_MSG(hits(later) > removed, backend + ": removing a stopped watch ended a later one at " + std::to_string(removed) + " hits");
                    debugger.RemoveWatch(later);
                    debugger.RemoveWatch(accesses);
                    CHECK_EQ(debugger.FreeHardwareSlots(), 4);
                }, {}, veh);
        }
    }

    // What one instruction accesses lists every address once, whatever the registers hold that the address is not made of.
    void CheckInstructionAccesses(const std::filesystem::path& targetPath)
    {
        for (const bool veh : { false, true })
        {
            // call the pop, pop ecx; mov edx eax, and edx 3, mov cl al, and cl 10, mov [ecx+edx*4+400] eax, add eax 8000001, pause, jmp to the first mov
            WithLoop(targetPath, { 0xE8, 0, 0, 0, 0, 0x59, 0x89, 0xC2, 0x81, 0xE2, 0x03, 0, 0, 0, 0x88, 0xC1, 0x80, 0xE1, 0x10, 0x89, 0x84, 0x91, 0, 0x04, 0, 0, 0x05, 0x01, 0, 0, 0x08, 0xF3, 0x90, 0xEB, 0xE3 }, [veh](Engine& engine, std::uint64_t code)
                {
                    std::vector<std::uint64_t> places;
                    std::string list;
                    std::uint64_t listed = 0;
                    const auto record = [&](std::uint64_t hits)
                        {
                            int accesses = 0;
                            const Status started = engine.Debugger().StartWatch(Debug::WatchKind::InstructionAccesses, code + 0x13, 1, accesses);
                            CHECK_MSG(started.Ok(), started.Text);
                            Debug::Watch watch;
                            for (int i = 0; i < 100 && watch.Hits < hits; ++i)
                            {
                                Wait(engine, 50);
                                engine.Debugger().CopyWatch(accesses, watch);
                            }
                            CHECK_MSG(watch.Hits >= hits, std::string(veh ? "in-process" : "windows") + ": only " + std::to_string(watch.Hits) + " accesses of an instruction in a loop");
                            engine.Debugger().RemoveWatch(accesses);
                            places.clear();
                            listed = 0;
                            for (const Debug::WatchEntry& entry : watch.Entries)
                            {
                                places.push_back(entry.Accessed - code);
                                list += " +" + Hex(entry.Accessed - code);
                                listed += entry.Count;
                            }
                            std::sort(places.begin(), places.end());
                            return watch.Hits;
                        };
                    const std::uint8_t high = 0x40; // and edx 40000003: in 32 bits an index that is 40000000 higher is the same address
                    if (!engine.Process()->Is64Bit())
                        CHECK(engine.Process()->Write(code + 0xD, &high, 1).Ok());
                    record(400);
                    CHECK_MSG(places == std::vector<std::uint64_t>({ 0x400, 0x404, 0x408, 0x40C, 0x410, 0x414, 0x418, 0x41C }),
                        std::string(veh ? "in-process" : "windows") + ": an instruction that writes to 8 addresses, +400 to +41C, is listed with " + std::to_string(places.size()) + ":" + list);
                    if (!veh)
                        return;
                    const std::uint16_t more = 0x1FF; // over 500 addresses, twice what the agent has room for
                    CHECK(engine.Process()->Write(code + 0xA, &more, sizeof(more)).Ok());
                    const std::uint64_t hits = record(4000);
                    CHECK_MSG(places.size() == 256 && hits > listed, "in-process: an instruction that writes to over 500 addresses has " + std::to_string(places.size()) + " of them listed with " + std::to_string(listed) +
                        " hits, of " + std::to_string(hits));
                }, {}, veh);
        }
    }

    namespace
    {
        // The thread that runs in the few bytes from here on gets its stack pointer lowered, as a call would do it.
        bool DeeperStack(Engine& engine, std::uint64_t from)
        {
            bool found = false;
            const HANDLE list = ::CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
            THREADENTRY32 entry{ sizeof(entry) };
            for (BOOL more = ::Thread32First(list, &entry); more && !found; more = ::Thread32Next(list, &entry))
            {
                const HANDLE thread = entry.th32OwnerProcessID == Raw(engine.Process()->Id()) ? ::OpenThread(THREAD_ALL_ACCESS, FALSE, entry.th32ThreadID) : nullptr;
                if (!thread)
                    continue;
                ::SuspendThread(thread);
                CONTEXT native{};
                WOW64_CONTEXT wow{};
                native.ContextFlags = CONTEXT_CONTROL;
                wow.ContextFlags = WOW64_CONTEXT_CONTROL;
                const auto here = [&](std::uint64_t ip) { return ip >= from && ip < from + 0x20; };
                if (engine.Process()->Is64Bit() && ::GetThreadContext(thread, &native) && here(native.Rip))
                {
                    native.Rsp -= 0x100;
                    found = ::SetThreadContext(thread, &native) != FALSE;
                }
                else if (!engine.Process()->Is64Bit() && ::Wow64GetThreadContext(thread, &wow) && here(wow.Eip))
                {
                    wow.Esp -= 0x100;
                    found = ::Wow64SetThreadContext(thread, &wow) != FALSE;
                }
                ::ResumeThread(thread);
                ::CloseHandle(thread);
            }
            ::CloseHandle(list);
            return found;
        }

        long long DetachTime(Engine& engine)
        {
            const auto from = std::chrono::steady_clock::now();
            engine.Debugger().Detach();
            return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - from).count();
        }
    }

    // Detaching around the fault of an instruction the debugger steps over: no step of the debugger comes after it.
    void CheckDetachAtFault(const std::filesystem::path& targetPath)
    {
        const char* const kInHandler = "while its handler worked on the fault of an instruction with a breakpoint";
        const char* const kAtBreakpoint = "at a breakpoint on an instruction that faults";
        const char* const kAtException = "at the exception of an instruction with a breakpoint";
        const char* const kAtStepped = "at the exception of a stepped instruction";
        const char* const kLater = "while its handler worked, when the thread came to the instruction again later";
        for (const char* const place : { kInHandler, kAtBreakpoint, kAtException, kAtStepped, kLater })
        {
            WithLoop(targetPath, { 0xF3, 0x90, 0xEB, 0xFC }, [&](Engine& engine, std::uint64_t) // pause, jmp to the pause
                {
                    const std::shared_ptr<Target::Process> process = engine.Process();
                    Debug::Debugger& debugger = engine.Debugger();
                    auto at = FaultRounds(engine, 200, true);
                    CHECK(debugger.SetBreakpoint(at["bad"], Debug::BreakpointType::Execute, 1, false).Ok() && process->CreateThread(at["start"], 0, false).Ok());
                    CHECK(WaitForBreak(engine, 0, 3000));
                    if (place == kAtStepped)
                        CHECK(debugger.RemoveBreakpoint(at["bad"]).Ok());
                    if (place == kAtStepped || place == kAtException)
                    {
                        const std::uint64_t serial = debugger.Break().Serial;
                        debugger.SetExceptionBreak(Debug::ExceptionBreak::Always, 0, 0);
                        debugger.Resume(place == kAtStepped ? Debug::ResumeMode::StepInto : Debug::ResumeMode::Continue);
                        CHECK(WaitForBreak(engine, serial, 3000) && debugger.Break().Exception.Raised);
                    }
                    else if (place == kInHandler || place == kLater)
                    {
                        debugger.Resume(Debug::ResumeMode::Continue);
                        Wait(engine, 100);
                    }
                    std::uint32_t hold = place == kLater;
                    CHECK(process->Write(at["hold"], &hold, sizeof(hold)).Ok());
                    const long long took = DetachTime(engine);
                    if (place == kLater)
                        Wait(engine, 200);
                    hold = 0;
                    process->Write(at["hold"], &hold, sizeof(hold));
                    // ∑ With registers it waits for the handler, which goes on with those of the fault, half a second at most.
                    CHECK_MSG(place != kAtBreakpoint || took < (g_registers ? 800 : 300), "a detach at a breakpoint on an instruction that faults took " + std::to_string(took) + " ms");
                    const auto passes = [&]()
                        {
                            std::uint32_t count = 0;
                            process->ReadExact(at["passes"], &count, sizeof(count));
                            return count;
                        };
                    const std::uint32_t before = passes();
                    for (int i = 0; i < 40 && passes() < before + 2; ++i)
                        Wait(engine, 50);
                    CHECK_MSG(process->Alive() && passes() >= before + 2, std::string("the target ended after a detach ") + place);
                });
        }
        // A fault that went on without the trap flag keeps no later detach waiting.
        WithLoop(targetPath, { 0xF3, 0x90, 0xEB, 0xFC }, [](Engine& engine, std::uint64_t) // pause, jmp to the pause
            {
                auto at = FaultRounds(engine, 0, false);
                const std::uint32_t hold = 1;
                CHECK(engine.Debugger().SetBreakpoint(at["bad"], Debug::BreakpointType::Execute, 1, false).Ok() && engine.Process()->CreateThread(at["start"], 0, false).Ok());
                CHECK(WaitForBreak(engine, 0, 3000) && engine.Process()->Write(at["hold"], &hold, sizeof(hold)).Ok());
                engine.Debugger().Resume(Debug::ResumeMode::Continue);
                Wait(engine, 200);
                const long long took = DetachTime(engine);
                CHECK_MSG(took < 300, "a detach after a fault that went on without the trap flag took " + std::to_string(took) + " ms");
            });
        if (!g_registers)
            return;
        // Nor does a fault of some time ago, when the thread works deeper in its stack by now.
        WithLoop(targetPath, { 0xF3, 0x90, 0xEB, 0xFC }, [](Engine& engine, std::uint64_t code) // pause, jmp to the pause
            {
                auto at = FaultRounds(engine, 0, false);
                const std::uint32_t hold = 1;
                CHECK(engine.Debugger().SetBreakpoint(code + 0x800, Debug::BreakpointType::Execute, 1, false).Ok()); // nothing runs there
                const auto started = engine.Process()->Write(at["hold"], &hold, sizeof(hold)).Ok() ? engine.Process()->CreateThread(at["start"], 0, false) : Status::Fail(ErrorCode::NoProcess);
                CHECK(started.Ok());
                Wait(engine, 200);
                CHECK_MSG(DeeperStack(engine, at["stay"]), "no thread stays where it should");
                Wait(engine, 2200);
                const long long took = DetachTime(engine);
                CHECK_MSG(took < 300, "a detach took " + std::to_string(took) + " ms for a fault of 2 s ago");
            });
        // The handler of a second fault, deeper in the stack, is waited for also when the first one is 2 s old by then.
        WithLoop(targetPath, { 0xF3, 0x90, 0xEB, 0xFC }, [](Engine& engine, std::uint64_t) // pause, jmp to the pause
            {
                const std::shared_ptr<Target::Process> process = engine.Process();
                Debug::Debugger& debugger = engine.Debugger();
                auto at = FaultRounds(engine, 600, true);
                std::uint32_t hold = 1;
                CHECK(debugger.SetBreakpoint(at["bad"], Debug::BreakpointType::Execute, 1, false).Ok() && process->Write(at["hold"], &hold, sizeof(hold)).Ok());
                CHECK(process->CreateThread(at["start"], 0, false).Ok() && WaitForBreak(engine, 0, 3000));
                const std::uint64_t serial = debugger.Break().Serial;
                debugger.Resume(Debug::ResumeMode::Continue);
                const auto first = std::chrono::steady_clock::now();
                const auto sinceFirst = [&] { return static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - first).count()); };
                Wait(engine, 1000);
                CHECK_MSG(DeeperStack(engine, at["stay"]), "no thread stays where it should");
                Wait(engine, 1700 - sinceFirst());
                hold = 0;
                CHECK(process->Write(at["hold"], &hold, sizeof(hold)).Ok() && WaitForBreak(engine, serial, 3000));
                debugger.Resume(Debug::ResumeMode::Continue);
                CHECK_MSG(sinceFirst() < 1950, "the second fault came late, after " + std::to_string(sinceFirst()) + " ms");
                Wait(engine, 2060 - sinceFirst());
                debugger.Detach();
                const auto passes = [&] { return process->ReadValue<std::uint32_t>(at["passes"]).value_or(0); };
                const std::uint32_t before = passes();
                for (int i = 0; i < 60 && passes() < before + 2; ++i)
                    Wait(engine, 50);
                CHECK_MSG(process->Alive() && passes() >= before + 2, "the target ended after a detach while the handler of a second fault worked");
            });
    }

    // A breakpoint set while a thread works in a handler stops it later on: it comes back with the debug registers of its fault, where the breakpoint is missing.
    void CheckSetInHandler(const std::filesystem::path& targetPath)
    {
        WithLoop(targetPath, { 0xF3, 0x90, 0xEB, 0xFC }, [](Engine& engine, std::uint64_t) // pause, jmp to the pause
            {
                auto at = FaultRounds(engine, 200, true);
                const std::uint32_t hold = 1;
                CHECK(engine.Process()->Write(at["hold"], &hold, sizeof(hold)).Ok() && engine.Process()->CreateThread(at["start"], 0, false).Ok());
                Wait(engine, 100);
                StopAt(engine, at["stay"]);
            });
    }

    // A breakpoint that is removed while a thread works in a handler does not hold the thread afterwards, which goes on with the debug registers of its
    // fault; nor does it stop it for the breakpoint that got the register since, or end it once the debugger is gone.
    void CheckRemovedInHandler(const std::filesystem::path& targetPath)
    {
        const std::string kRemoved = "removed", kReplaced = "replaced by another", kByData = "replaced by one on data", kDetached = "removed and the debugger detached";
        for (const std::string& what : { kRemoved, kReplaced, kByData, kDetached })
        {
            WithLoop(targetPath, { 0xF3, 0x90, 0xEB, 0xFC }, [&](Engine& engine, std::uint64_t code) // pause, jmp to the pause
                {
                    const std::shared_ptr<Target::Process> process = engine.Process(); // the engine closes one that ended
                    Debug::Debugger& debugger = engine.Debugger();
                    auto at = FaultRounds(engine, 200, true);
                    CHECK(debugger.SetBreakpoint(at["bad"], Debug::BreakpointType::Execute, 1, false).Ok() && process->CreateThread(at["start"], 0, false).Ok());
                    CHECK(WaitForBreak(engine, 0, 3000));
                    debugger.Resume(Debug::ResumeMode::Continue);
                    Wait(engine, 50);
                    CHECK(debugger.RemoveBreakpoint(at["bad"]).Ok());
                    if (what == kReplaced || what == kByData) // nothing runs there or writes to it
                        CHECK(debugger.SetBreakpoint(code + 0x800, what == kByData ? Debug::BreakpointType::Write : Debug::BreakpointType::Execute, 1, false).Ok());
                    if (what == kDetached)
                        debugger.Detach();
                    const auto passes = [&] { return process->ReadValue<std::uint32_t>(at["passes"]).value_or(0); };
                    const std::uint32_t before = passes();
                    for (int i = 0; i < 40 && passes() < before + 3; ++i)
                        Wait(engine, 50);
                    CHECK_MSG(!debugger.Broken(), "a breakpoint " + what + " while a thread worked in a handler stops it at " + Place(debugger.Break(), at["bad"]));
                    CHECK_MSG(process->Alive() && passes() >= before + 3, "a thread came round " + std::to_string(passes() - before) + " times in 2 s after a breakpoint was " + what + " while it worked in a handler");
                });
        }
    }

    // A detach at an exception leaves the thread, which works in its handler by then, where it is: the handler counts in memory. 64 bit.
    void CheckDetachKeepsPlace(const std::filesystem::path& targetPath)
    {
        WithLoop(targetPath, { 0xF3, 0x90, 0xEB, 0xFC }, [](Engine& engine, std::uint64_t) // pause, jmp to the pause
            {
                Debug::Debugger& debugger = engine.Debugger();
                std::string script = "alloc(counting,$1000)\nalloc(counted,$1000)\nlabel(again)\nlabel(bad)\nlabel(handler)\nlabel(more)\nlabel(right)\nlabel(other)\nlabel(count)\nlabel(wrong)\ncounting:\n"
                    "sub rsp,28\nmov ecx,1\nmov rdx,handler\nmov rax," + Hex(engine.Evaluate("ntdll.RtlAddVectoredExceptionHandler").value_or(0)) + "\ncall rax\nagain:\nxor eax,eax\nbad:\nmov eax,[rax]\npause\njmp again\n"
                    "handler:\nmov rax,[rcx]\ncmp dword ptr [rax],C0000005\njne other\nmov rax,[rcx+8]\nadd qword ptr [rax+F8],2\nmov rdx,count\nmov dword ptr [rdx],0\nmov eax,#1000000\nmore:\n";
                for (int i = 0; i < 64; ++i)
                    script += "inc dword ptr [rdx]\n";
                script += "dec eax\njg more\ncmp dword ptr [rdx],#64000000\nje right\nmov rdx,wrong\ninc dword ptr [rdx]\nright:\nmov eax,FFFFFFFF\nret\nother:\nxor eax,eax\nret\ncounted:\ncount:\ndd 0\nwrong:\ndd 0\n"; // on a page without code: beside it an efficiency core takes 1.9 s
                Asm::AaMemory memory;
                const Asm::AaResult result = engine.AutoAssemble(script, Asm::AaSection::Whole, memory, false, "counting");
                CHECK_MSG(result.Ok() && !memory.Allocations.empty(), result.Error.Text + " in line " + std::to_string(result.Line));
                if (!result.Ok() || memory.Allocations.empty())
                    return;
                const std::map<std::string, std::uint64_t> at(result.Labels.begin(), result.Labels.end());
                CHECK(engine.Process()->CreateThread(memory.Allocations.front().Address, 0, false).Ok());
                for (int i = 0; i < 5; ++i)
                {
                    CHECK(engine.EnsureDebugger().Ok());
                    if (!StopAt(engine, at.at("bad")))
                        return;
                    debugger.SetExceptionBreak(Debug::ExceptionBreak::Always, 0, 0);
                    CHECK(Resumed(engine, Debug::ResumeMode::Continue).Exception.Raised);
                    debugger.Detach();
                    debugger.SetExceptionBreak(Debug::ExceptionBreak::Never, 0, 0);
                }
                Wait(engine, 200);
                std::uint32_t wrong = 0;
                CHECK(engine.Process()->ReadExact(at.at("wrong"), &wrong, sizeof(wrong)));
                CHECK_MSG(wrong == 0, "a handler counted wrong in " + std::to_string(wrong) + " of 5 detaches at its exception");
            });
    }

    // A detach at an exception in a step also waits for a thread that has not come to its handler yet: here it gets no processor for 100 ms. 64 bit.
    void CheckDetachBeforeHandler(const std::filesystem::path& targetPath)
    {
        WithLoop(targetPath, { 0xF3, 0x90, 0xEB, 0xFC }, [](Engine& engine, std::uint64_t) // pause, jmp to the pause
            {
                Debug::Debugger& debugger = engine.Debugger();
                const std::string script = "alloc(faulting,$1000)\nlabel(again)\nlabel(bad)\nlabel(handler)\nlabel(more)\nlabel(right)\nlabel(other)\nlabel(count)\nlabel(wrong)\nfaulting:\n"
                    "sub rsp,28\nmov ecx,1\nmov rdx,handler\nmov rax," + Hex(engine.Evaluate("ntdll.RtlAddVectoredExceptionHandler").value_or(0)) + "\ncall rax\n"
                    "again:\nmov ecx,64\nmov rax," + Hex(engine.Evaluate("kernel32.Sleep").value_or(0)) + "\ncall rax\nxor eax,eax\nbad:\nmov eax,[rax]\npause\njmp again\n"
                    "handler:\nmov rax,[rcx]\ncmp dword ptr [rax],C0000005\njne other\nmov rax,[rcx+8]\nadd qword ptr [rax+F8],2\nmov rdx,count\nmov dword ptr [rdx],0\nmov eax,#100000\nmore:\n"
                    "inc dword ptr [rdx]\ndec eax\njg more\ncmp dword ptr [rdx],#100000\nje right\nmov rdx,wrong\ninc dword ptr [rdx]\nright:\nmov eax,FFFFFFFF\nret\nother:\nxor eax,eax\nret\ncount:\ndd 0\nwrong:\ndd 0\n";
                Asm::AaMemory memory;
                const Asm::AaResult result = engine.AutoAssemble(script, Asm::AaSection::Whole, memory, false, "faulting");
                CHECK_MSG(result.Ok() && !memory.Allocations.empty(), result.Error.Text + " in line " + std::to_string(result.Line));
                if (!result.Ok() || memory.Allocations.empty())
                    return;
                const std::map<std::string, std::uint64_t> at(result.Labels.begin(), result.Labels.end());
                CHECK(engine.Process()->CreateThread(memory.Allocations.front().Address, 0, false).Ok());
                for (int round = 1; round <= 3; ++round)
                {
                    CHECK(engine.EnsureDebugger().Ok());
                    if (!StopAt(engine, at.at("bad")))
                        return;
                    debugger.SetExceptionBreak(Debug::ExceptionBreak::Always, 0, 0);
                    const Debug::BreakInfo exception = Resumed(engine, Debug::ResumeMode::Continue);
                    const HANDLE thread = ::OpenThread(THREAD_SUSPEND_RESUME, FALSE, exception.ThreadId);
                    CHECK(exception.Exception.Raised && thread && ::SuspendThread(thread) == 0);
                    std::thread letGo([thread] { ::Sleep(100); ::ResumeThread(thread); });
                    debugger.Detach();
                    letGo.join();
                    ::CloseHandle(thread);
                    debugger.SetExceptionBreak(Debug::ExceptionBreak::Never, 0, 0);
                    std::this_thread::sleep_for(std::chrono::milliseconds(200));
                    std::uint32_t wrong = 1;
                    const bool lives = engine.Process()->Alive() && engine.Process()->ReadExact(at.at("wrong"), &wrong, sizeof(wrong));
                    CHECK_MSG(lives && wrong == 0, "round " + std::to_string(round) + ": " + (lives ? "the handler counted wrong" : "the target ended") + " after a detach before the thread came to its handler");
                    if (!lives)
                        return;
                }
            });
    }

    // A script pauses the process, detaches the debugger and lets the process go on, while threads run into a breakpoint or one is stopped at it.
    void CheckDetachWhilePaused(const std::filesystem::path& targetPath)
    {
        for (const bool veh : { false, true })
        {
            WithLoop(targetPath, { 0xF3, 0x90, 0xEB, 0xFC }, [veh](Engine& engine, std::uint64_t code) // pause, jmp to the pause
                {
                    const std::string label = veh ? "in-process: " : "windows: ";
                    const std::uint64_t count = engine.Process()->Allocate(0x1000, PAGE_READWRITE).ValueOr(0);
                    const std::size_t pointer = engine.Process()->Is64Bit() ? 8 : 4;
                    std::vector<std::uint8_t> bytes = { 0x48, 0xB8 }; // mov rax, count
                    if (pointer == 4)
                        bytes = { 0xB8 }; // mov eax, count
                    bytes.insert(bytes.end(), reinterpret_cast<const std::uint8_t*>(&count), reinterpret_cast<const std::uint8_t*>(&count) + pointer);
                    const std::uint64_t at = code + 0x100 + bytes.size();
                    bytes.insert(bytes.end(), { 0xFF, 0x00, 0xF3, 0x90, 0xEB, 0xFA }); // inc dword [rax], pause, jmp to the inc
                    CHECK(count && engine.Process()->Write(code + 0x100, bytes.data(), bytes.size()).Ok());
                    for (int i = 0; i < 6; ++i)
                        CHECK(engine.Process()->CreateThread(code + 0x100, 0, false).Ok());
                    const auto lua = [&](const char* text)
                        {
                            std::string result;
                            const Status status = engine.Lua().RunWithResult(text, "detach", result);
                            CHECK_MSG(status.Ok(), label + text + ": " + status.Text);
                        };
                    const auto runs = [&](int milliseconds)
                        {
                            std::uint32_t before = 0;
                            std::uint32_t after = 0;
                            const bool read = engine.HasProcess() && engine.Process()->ReadExact(count, &before, sizeof(before));
                            Wait(engine, milliseconds);
                            return read && engine.HasProcess() && engine.Process()->ReadExact(count, &after, sizeof(after)) && after != before;
                        };
                    // a round under the Windows debugger can go well by chance
                    for (int round = 1; round <= (veh ? 4 : 12); ++round)
                    {
                        const bool stops = round % 4 == 0;
                        const std::string what = label + "round " + std::to_string(round) + (stops ? ", stopped at a breakpoint" : "") + ": ";
                        CHECK(engine.EnsureDebugger().Ok());
                        const std::uint64_t serial = engine.Debugger().Break().Serial;
                        CHECK(engine.Debugger().SetBreakpoint(at, Debug::BreakpointType::Execute, 1, false, stops ? Debug::BreakAction{} : Action(engine, "1 == 2", {}, true)).Ok());
                        if (stops)
                            CHECK(WaitForBreak(engine, serial, 3000));
                        else
                            Wait(engine, 60);
                        const auto from = std::chrono::steady_clock::now();
                        lua("pause() assert(detachIfPossible())");
                        const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - from).count();
                        CHECK_MSG(took < 3000, what + "the detach of a paused process took " + std::to_string(took) + " ms");
                        CHECK_MSG(engine.Paused() && !engine.Debugger().Attached() && !runs(60), what + "the process is not paused any more after the detach");
                        lua("unpause()");
                        if (!runs(200))
                        {
                            CHECK_MSG(false, what + (engine.HasProcess() && engine.Process()->Alive() ? "the target stands still" : "the target ended") + " after pause, detach, resume");
                            return;
                        }
                    }
                }, {}, veh);
        }
    }

    // A scan can pause the process, too: the debugger does not detach then, and closing stops the scan first. What the Windows debugger
    // leaves in the process ends it only now and then; the in-process debugger waits until the process runs, every time.
    void CheckDetachWhileScanPauses(const std::filesystem::path& targetPath)
    {
        const std::string kDetach = "a detach", kPaused = "a detach while a pause holds it as well", kClose = "closing the process", kQuit = "the end of the program";
        const std::pair<std::string, bool> cases[] = { { kDetach, false }, { kPaused, false }, { kClose, false }, { kQuit, false }, { kClose, true }, { kQuit, true } };
        for (const auto& [way, veh] : cases)
        {
            PROCESS_INFORMATION target{};
            if (!StartTestTarget(target, targetPath))
            {
                CHECK_MSG(false, "could not start the test target for a scan that pauses it");
                return;
            }
            {
                Settings settings;
                settings.UseInProcessDebugger = veh;
                settings.UseHardwareExecuteBreakpoints = false;   // it is an int3 that is left in the process
                auto engine = std::make_unique<Engine>(settings);
                CHECK(engine->OpenProcess(MakeProcessId(target.dwProcessId)).Ok());
                const std::uint8_t loop[] = { 0x90, 0x90, 0xF3, 0x90, 0xEB, 0xFA }; // nop, nop, pause, jmp to the first
                const std::uint64_t code = engine->Process()->Allocate(0x1000, PAGE_EXECUTE_READWRITE).ValueOr(0);
                CHECK(code && engine->Process()->Write(code, loop, sizeof(loop)).Ok() && engine->Process()->Allocate(0x2000000, PAGE_READWRITE).Ok());
                for (int i = 0; i < 6 && !veh; ++i)
                    CHECK(engine->Process()->CreateThread(code, 0, false).Ok());
                CHECK(engine->EnsureDebugger().Ok());
                CHECK(veh || engine->Debugger().SetBreakpoint(code, Debug::BreakpointType::Execute, 1, false, Action(*engine, "1 == 2", {}, true)).Ok());
                Wait(*engine, 60);
                Scan::ScanOptions options;
                options.Kind = Scan::ScanKind::Grouped;
                options.Value = "4:0 4:305419896 within:512"; // slow, several seconds for the memory above
                options.Threads = 1;
                options.PauseProcess = true;
                CHECK(engine->Scanner().Start(engine->Process(), options, true).Ok());
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
                CHECK_MSG(!engine->Scanner().Poll(), "the scan was over before " + way);
                if (way == kPaused)
                    CHECK(engine->SetPaused(true).Ok());
                const auto start = std::chrono::steady_clock::now();
                if (way == kDetach || way == kPaused)
                {
                    const Status detached = engine->DetachDebugger();
                    CHECK_MSG(detached.Code == ErrorCode::ScanBusy && engine->Debugger().Attached() && engine->Paused() == (way == kPaused), way + " during a scan that pauses: \"" + detached.Text + "\"");
                    engine->Scanner().Reset();
                    CHECK(engine->DetachDebugger().Ok() && !engine->Debugger().Attached() && engine->SetPaused(false).Ok());
                }
                else if (way == kClose)
                    engine->CloseProcess();
                else
                    engine.reset();
                const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
                CHECK_MSG(seconds < 3.0, Format("%s: %s waited %.1f s for a scan that pauses the process", veh ? "in-process" : "windows", way.c_str(), seconds));
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
            }
            DWORD exit = 0;
            EndTestTarget(target, exit);
            CHECK_MSG(exit == STILL_ACTIVE, std::string(veh ? "in-process" : "windows") + ": the target ended with " + Hex(exit, 8) + " after " + way + " during a scan that pauses it");
        }
    }

    // The same with the breakpoints in the debug registers, as they are unless the user switches that off.
    void CheckLoopsInRegisters(const std::filesystem::path& targetPath)
    {
        g_registers = true;
        CheckDetachAtBreakpoint(targetPath);
        CheckDetachWhilePaused(targetPath);
        CheckDetachAtFault(targetPath);
        CheckSetInHandler(targetPath);
        CheckRemovedInHandler(targetPath);
        CheckGoOnFromBreakpoint(targetPath);
        CheckStepOverToBreakpoint(targetPath);
        CheckStepOverRecursion(targetPath);
        g_registers = false;
    }

    // A hardware breakpoint where the thread stands already does not stop it before the instruction ran.
    void CheckStepFromHardware(const std::filesystem::path& targetPath)
    {
        WithLoop(targetPath, { 0x90, 0x90, 0x90, 0xF3, 0x90, 0xEB, 0xF9 }, [](Engine& engine, std::uint64_t code) // three nops, pause, jmp to the first
            {
                Debug::Debugger& debugger = engine.Debugger();
                const auto goes = [&](Debug::ResumeMode mode, std::uint64_t expected, const char* what)
                    {
                        const Debug::BreakInfo at = Resumed(engine, mode);
                        CHECK_MSG(at.Address == code + expected, std::string(what) + " stopped at " + Place(at, code) + ", not at +" + Hex(expected));
                    };
                if (!StopAt(engine, code))
                    return;
                CHECK(debugger.RemoveBreakpoint(code).Ok() && debugger.SetBreakpoint(code, Debug::BreakpointType::Execute, 1, true).Ok());
                goes(Debug::ResumeMode::StepInto, 1, "a step from where a hardware breakpoint was just put");
                goes(Debug::ResumeMode::Continue, 0, "Run to that breakpoint");
                CHECK(debugger.RemoveBreakpoint(code).Ok() && debugger.SetBreakpoint(code + 1, Debug::BreakpointType::Execute, 1, true).Ok());
                goes(Debug::ResumeMode::StepInto, 1, "a step onto a hardware breakpoint");
                goes(Debug::ResumeMode::StepInto, 2, "a step from a hardware breakpoint that was stepped onto");
                CHECK(debugger.RemoveBreakpoint(code + 1).Ok());
                debugger.Resume(Debug::ResumeMode::Continue);
                Wait(engine, 100);
            });
    }

    int RunVehHost(const std::vector<std::string>& arguments)
    {
        DWORD pid = 0;
        std::string how = "normal";
        for (const std::string& argument : arguments)
        {
            if (argument.rfind("--pid=", 0) == 0)
                pid = static_cast<DWORD>(std::strtoul(argument.c_str() + 6, nullptr, 10));
            if (argument.rfind("--exit=", 0) == 0)
                how = argument.substr(7);
        }
        Settings settings;
        settings.UseInProcessDebugger = true;
        Engine engine(settings);
        if (!engine.OpenProcess(MakeProcessId(pid)) || !engine.EnsureDebugger())
            return 3;
        const std::uint64_t work = engine.Evaluate("TestTarget.Work").value_or(0);
        if (!work || !engine.Debugger().SetBreakpoint(work, Debug::BreakpointType::Execute, 1, false) || !WaitForBreak(engine, 0, 4000))
            return 4;
        if (how == "kill")
            ::TerminateProcess(::GetCurrentProcess(), 9);
        return 0;
    }

    void CheckHostExits(const std::filesystem::path& targetPath)
    {
        wchar_t self[MAX_PATH] = L"";
        ::GetModuleFileNameW(nullptr, self, MAX_PATH);
        for (const char* how : { "normal", "kill" })
        {
            PROCESS_INFORMATION target{};
            if (!StartTestTarget(target, targetPath))
            {
                CHECK_MSG(false, "could not start the test target for the host exit check");
                return;
            }
            std::wstring command = L"\"" + std::wstring(self) + L"\" --veh-host --pid=" + std::to_wstring(target.dwProcessId) + L" --exit=" + Utf8ToWide(how);
            STARTUPINFOW startup{ sizeof(startup) };
            PROCESS_INFORMATION host{};
            const bool started = ::CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &host) != FALSE;
            CHECK_MSG(started, std::string("could not start the host for ") + how);
            DWORD hostCode = 0;
            if (started)
            {
                ::WaitForSingleObject(host.hProcess, 30000);
                ::GetExitCodeProcess(host.hProcess, &hostCode);
                ::CloseHandle(host.hThread);
                ::CloseHandle(host.hProcess);
            }
            CHECK_MSG(hostCode == 0 || (std::string(how) == "kill" && hostCode == 9), std::string(how) + ": the host ended with " + std::to_string(hostCode));
            const std::uint64_t until = ::GetTickCount64() + (std::string(how) == "kill" ? 8000 : 2000);
            Settings settings;
            Engine engine(settings);
            const Status opened = engine.OpenProcess(MakeProcessId(target.dwProcessId));
            CHECK_MSG(opened.Ok(), opened.Text);
            bool moving = false;
            while (opened && !moving && ::GetTickCount64() < until)
                moving = SharedMoves(engine, 200);
            CHECK_MSG(moving, std::string(how) + " host exit: the target did not run again");
            const auto released = std::chrono::steady_clock::now();
            bool loaded = true;
            for (int tries = 0; tries < 50 && loaded; ++tries)
            {
                Wait(engine, 100);
                loaded = AgentLoaded(target.dwProcessId);
            }
            std::printf("  %s host exit: agent %s %lld ms after the target ran again\n", how, loaded ? "still loaded" : "unloaded",
                static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - released).count()));
            DWORD code = 0;
            ::GetExitCodeProcess(target.hProcess, &code);
            CHECK_MSG(code == STILL_ACTIVE, std::string(how) + " host exit: the target ended with " + Hex(code, 8));
            CHECK_MSG(!loaded, std::string(how) + " host exit: the agent is still loaded 5 s after the target ran again");
            EndTestTarget(target, code);
        }
    }

    void CheckForeignSingleStep(const std::filesystem::path& targetPath)
    {
        PROCESS_INFORMATION target{};
        if (!StartTestTarget(target, targetPath, L" --trap-flag"))
        {
            CHECK_MSG(false, "could not start the test target for the foreign single step check");
            return;
        }
        {
            Settings settings;
            settings.UseInProcessDebugger = true;
            Engine engine(settings);
            const Status opened = engine.OpenProcess(MakeProcessId(target.dwProcessId));
            CHECK_MSG(opened.Ok(), opened.Text);
            const std::uint64_t steps = opened ? engine.Evaluate("TestTarget.g_trapSteps").value_or(0) : 0;
            const std::uint64_t dr6 = opened ? engine.Evaluate("TestTarget.g_trapDr6").value_or(0) : 0;
            CHECK_MSG(steps && dr6, "foreign single step: no g_trapSteps in the target");
            const auto count = [&]()
                {
                    long value = -1;
                    engine.Process()->ReadExact(steps, &value, sizeof(value));
                    return value;
                };
            const auto lastDr6 = [&]()
                {
                    long long value = -1;
                    engine.Process()->ReadExact(dr6, &value, sizeof(value));
                    return Hex(static_cast<std::uint64_t>(value));
                };
            const long first = steps ? count() : 0;
            Wait(engine, 300);
            const long alone = steps ? count() : 0;
            CHECK_MSG(alone > first, "foreign single step: the target's own single steps did not arrive without a debugger (" + std::to_string(first) + " -> " +
                std::to_string(alone) + ")");
            const Status attached = steps ? engine.EnsureDebugger() : opened;
            CHECK_MSG(attached.Ok(), attached.Text);
            if (steps && attached)
            {
                CHECK(engine.Debugger().UsingVeh());
                Wait(engine, 200);
                const long before = count();
                const std::string seen = lastDr6();
                Wait(engine, 500);
                const long after = count();
                CHECK_MSG(after > before, "foreign single step: the target's own single steps stopped arriving while the in-process debugger was attached (" +
                    std::to_string(before) + " -> " + std::to_string(after) + ", dr6 without a debugger " + seen + ")");
                const std::uint64_t quiet = engine.Evaluate("TestTarget.mfGapHigh").value_or(0);
                int watch = 0;
                CHECK(quiet && engine.Debugger().StartWatch(Debug::WatchKind::Writes, quiet, 1, watch).Ok());
                Wait(engine, 400);
                const long armed = count();
                Wait(engine, 500);
                const long later = count();
                CHECK_MSG(later > armed, "foreign single step: the target's own single steps stopped arriving while a watch ran (" + std::to_string(armed) + " -> " +
                    std::to_string(later) + ", last dr6 " + lastDr6() + ")");
                engine.Debugger().RemoveWatch(watch);
                engine.Debugger().Detach();
                Wait(engine, 400);
            }
        }
        DWORD code = 0;
        ::GetExitCodeProcess(target.hProcess, &code);
        CHECK_MSG(code == STILL_ACTIVE, "foreign single step: the target ended with " + Hex(code, 8));
        EndTestTarget(target, code);
    }

    void CheckSlotKindChange(const std::filesystem::path& targetPath)
    {
        PROCESS_INFORMATION target{};
        if (!StartTestTarget(target, targetPath, L" --write-probe"))
        {
            CHECK_MSG(false, "could not start the test target for the slot kind change check");
            return;
        }
        {
            Settings settings;
            settings.UseInProcessDebugger = true;
            Engine engine(settings);
            const Status opened = engine.OpenProcess(MakeProcessId(target.dwProcessId));
            CHECK_MSG(opened.Ok(), opened.Text);
            const std::uint64_t probe = opened ? engine.Evaluate("TestTarget.g_writeProbe").value_or(0) : 0;
            const std::uint64_t ask = opened ? engine.Evaluate("TestTarget.g_writeAsk").value_or(0) : 0;
            const std::uint64_t done = opened ? engine.Evaluate("TestTarget.g_writeDone").value_or(0) : 0;
            const std::uint64_t threadAt = opened ? engine.Evaluate("TestTarget.g_writeThread").value_or(0) : 0;
            const bool found = probe && ask && done && threadAt;
            CHECK_MSG(found, "slot kind change: no write probe in the target");
            const Status attached = found ? engine.EnsureDebugger() : Status::Fail(ErrorCode::DebugNotAttached);
            CHECK_MSG(attached.Ok(), attached.Text);
            DWORD threadId = 0;
            if (attached)
                engine.Process()->ReadExact(threadAt, &threadId, sizeof(threadId));
            HANDLE thread = threadId ? ::OpenThread(THREAD_GET_CONTEXT | THREAD_SUSPEND_RESUME, FALSE, threadId) : nullptr;
            CHECK_MSG(!attached || thread, "slot kind change: could not open the probe thread");
            Debug::Debugger& debugger = engine.Debugger();
            long serial = 0;
            const auto write = [&]()
                {
                    ++serial;
                    engine.Process()->Write(ask, &serial, sizeof(serial));
                    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(2000);
                    while (std::chrono::steady_clock::now() < until)
                    {
                        long seen = 0;
                        engine.Process()->ReadExact(done, &seen, sizeof(seen));
                        if (seen == serial)
                            return true;
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    }
                    return false;
                };
            const auto held = [&]() -> std::uint64_t
                {
                    alignas(16) CONTEXT context{};
                    context.ContextFlags = CONTEXT_DEBUG_REGISTERS;
                    bool read = false;
                    if (::SuspendThread(thread) != static_cast<DWORD>(-1))
                    {
                        read = ::GetThreadContext(thread, &context) != FALSE;
                        ::ResumeThread(thread);
                    }
                    const DWORD64 slots[4] = { context.Dr0, context.Dr1, context.Dr2, context.Dr3 };
                    for (int slot = 0; read && slot < 4; ++slot)
                    {
                        if (slots[slot] == probe && (context.Dr7 & (1ull << (slot * 2))) != 0)
                            return (context.Dr7 >> (16 + slot * 4)) & 0xF;
                    }
                    return 0xFF;
                };
            const auto count = [&](int id)
                {
                    Debug::Watch copy;
                    std::uint64_t total = 0;
                    if (debugger.CopyWatch(id, copy))
                    {
                        for (const Debug::WatchEntry& entry : copy.Entries)
                            total += entry.Count;
                    }
                    return total;
                };
            struct Change
            {
                Debug::WatchKind Kind;
                int Size;
                const char* Name;
            };
            const Change changes[] = { { Debug::WatchKind::Accesses, 4, "writes to accesses" }, { Debug::WatchKind::Writes, 8, "size 4 to size 8" } };
            for (const Change& change : changes)
            {
                bool stale = false;
                for (int attempt = 0; thread && attempt < 5 && !stale; ++attempt)
                {
                    int before = 0;
                    CHECK(debugger.StartWatch(Debug::WatchKind::Writes, probe, 4, before).Ok());
                    Wait(engine, 300);
                    const bool first = write();
                    debugger.StopWatch(before);
                    int after = 0;
                    CHECK(debugger.StartWatch(change.Kind, probe, change.Size, after).Ok());
                    const std::uint64_t nibble = held();
                    const bool second = write();
                    Wait(engine, 300);
                    const std::uint64_t now = count(after);
                    debugger.RemoveWatch(after);
                    debugger.RemoveWatch(before);
                    CHECK_MSG(first && second, std::string("slot kind change, ") + change.Name + ": the probe thread did not write");
                    stale = nibble == 0xD;
                    if (stale)
                        CHECK_MSG(now == 1, std::string("slot kind change, ") + change.Name + ": the new watch counted " + std::to_string(now) +
                            " hits for the one write of a thread that still held the old registers");
                }
                CHECK_MSG(!thread || stale, std::string("slot kind change, ") + change.Name + ": the probe thread never still held the old registers when the watch changed");
            }
            if (thread)
                ::CloseHandle(thread);
            if (attached)
            {
                debugger.Detach();
                Wait(engine, 400);
            }
        }
        DWORD code = 0;
        ::GetExitCodeProcess(target.hProcess, &code);
        CHECK_MSG(code == STILL_ACTIVE, "slot kind change: the target ended with " + Hex(code, 8));
        EndTestTarget(target, code);
    }

    void CheckTraceUnderLoad(const std::filesystem::path& targetPath)
    {
        ::SetEnvironmentVariableW(L"MANIFOLD_STRESS_THREADS", L"64");
        ::SetEnvironmentVariableW(L"MANIFOLD_NO_CHURN", L"1");
        ::SetEnvironmentVariableW(L"MANIFOLD_STRESS_SLEEP", L"1");
        PROCESS_INFORMATION target{};
        const bool started = StartTestTarget(target, targetPath, L" --stress");
        ::SetEnvironmentVariableW(L"MANIFOLD_STRESS_THREADS", nullptr);
        ::SetEnvironmentVariableW(L"MANIFOLD_NO_CHURN", nullptr);
        ::SetEnvironmentVariableW(L"MANIFOLD_STRESS_SLEEP", nullptr);
        if (!started)
        {
            CHECK_MSG(false, "could not start the test target for the trace under load");
            return;
        }
        {
            Settings settings;
            settings.UseInProcessDebugger = true;
            Engine engine(settings);
            const Status opened = engine.OpenProcess(MakeProcessId(target.dwProcessId));
            CHECK_MSG(opened.Ok(), opened.Text);
            const std::uint64_t touch = opened ? engine.Evaluate("TestTarget.Touch").value_or(0) : 0;
            const Status attached = touch ? engine.EnsureDebugger() : Status::Fail(ErrorCode::DebugTraceFailed, "no TestTarget.Touch");
            CHECK_MSG(attached.Ok(), attached.Text);
            Debug::Tracer& tracer = engine.Tracer();
            for (int round = 0; attached && round < 25; ++round)
            {
                Debug::TraceRequest request;
                request.Address = touch;
                request.Count = 40;
                request.StepOver = true;
                const Status traced = tracer.Start(engine.Process(), engine.Disassembler(), request);
                CHECK_MSG(traced.Ok(), traced.Text);
                const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(20000);
                while (traced && tracer.Running() && std::chrono::steady_clock::now() < until)
                    Wait(engine, 20);
                if (tracer.Running())
                    tracer.Stop();
                std::vector<std::uint32_t> threads;
                std::string list;
                int index = 0;
                for (const Debug::TraceStep& step : tracer.Steps())
                {
                    if (std::find(threads.begin(), threads.end(), step.ThreadId) == threads.end())
                    {
                        threads.push_back(step.ThreadId);
                        list += " " + std::to_string(step.ThreadId) + " from step " + std::to_string(index) + " at " + (step.Address == touch ? std::string("Touch") : Hex(step.Address));
                    }
                    ++index;
                }
                CHECK_MSG(threads.size() == 1, "trace under load: trace " + std::to_string(round + 1) + " of " + std::to_string(tracer.Steps().size()) + " steps went through " +
                    std::to_string(threads.size()) + " threads:" + list + ", " + tracer.StatusText());
                if (threads.size() != 1)
                    break;
            }
            if (attached)
            {
                if (engine.Debugger().Broken())
                    engine.Debugger().Resume(Debug::ResumeMode::Continue);
                engine.Debugger().Detach();
                Wait(engine, 400);
            }
        }
        DWORD code = 0;
        ::GetExitCodeProcess(target.hProcess, &code);
        CHECK_MSG(code == STILL_ACTIVE, "trace under load: the target ended with " + Hex(code, 8));
        EndTestTarget(target, code);
    }

    int RunVehDetachStress(const std::vector<std::string>& arguments)
    {
        int rounds = 20;
        bool breakFirst = false;
        std::string module = "TestTarget";
        for (const std::string& argument : arguments)
        {
            if (argument.rfind("--rounds=", 0) == 0)
                rounds = std::max(1, std::atoi(argument.c_str() + 9));
            breakFirst = breakFirst || argument == "--break";
            if (argument == "--32")
                module = "TestTarget32";
        }
        wchar_t self[MAX_PATH] = L"";
        ::GetModuleFileNameW(nullptr, self, MAX_PATH);
        const std::filesystem::path targetPath = std::filesystem::path(self).parent_path() / Utf8ToWide(module + ".exe");
        int died = 0;
        int stuck = 0;
        int loaded = 0;
        for (int round = 1; round <= rounds; ++round)
        {
            std::wstring command = L"\"" + targetPath.wstring() + L"\" --stress";
            STARTUPINFOW startup{ sizeof(startup) };
            PROCESS_INFORMATION info{};
            if (!::CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &info))
                return 2;
            std::this_thread::sleep_for(std::chrono::milliseconds(800));
            {
                Settings settings;
                settings.UseInProcessDebugger = true;
                Engine engine(settings);
                if (!engine.OpenProcess(MakeProcessId(info.dwProcessId)) || !engine.EnsureDebugger())
                    return 3;
                const std::uint64_t stress = engine.Evaluate(module + ".g_stress").value_or(0);
                int watch = 0;
                engine.Debugger().StartWatch(Debug::WatchKind::Writes, stress, 8, watch);
                if (breakFirst)
                {
                    const std::uint64_t touch = engine.Evaluate(module + ".Touch").value_or(0);
                    engine.Debugger().SetBreakpoint(touch, Debug::BreakpointType::Execute, 1, false);
                    WaitForBreak(engine, 0, 3000);
                }
                Wait(engine, 300);
                engine.Debugger().Detach();
                Wait(engine, 1500);
            }
            DWORD code = 0;
            ::GetExitCodeProcess(info.hProcess, &code);
            const bool alive = code == STILL_ACTIVE;
            const bool agent = alive && AgentLoaded(info.dwProcessId);
            died += alive ? 0 : 1;
            loaded += agent ? 1 : 0;
            if (!alive || agent)
                std::printf("  round %d: %s%s\n", round, alive ? "alive" : ("ended " + Hex(code, 8)).c_str(), agent ? ", agent still loaded" : "");
            ::TerminateProcess(info.hProcess, 0);
            ::CloseHandle(info.hThread);
            ::CloseHandle(info.hProcess);
            std::fflush(stdout);
        }
        std::printf("detach under load: %d rounds, target died %d, agent left loaded %d, stuck %d\n", rounds, died, loaded, stuck);
        return died == 0 ? 0 : 1;
    }

    void CheckAttachArmsMainThread(Engine& engine, HANDLE mainThread, std::uint64_t address)
    {
        DWORD_PTR processMask = 0;
        DWORD_PTR systemMask = 0;
        const bool pinned = ::GetProcessAffinityMask(::GetCurrentProcess(), &processMask, &systemMask) &&
                            ::SetProcessAffinityMask(::GetCurrentProcess(), processMask & (0 - processMask));
        CHECK_MSG(pinned, "could not run the attach check on one processor");
        for (int round = 1; round <= 3; ++round)
        {
            const Status attached = engine.EnsureDebugger();
            CHECK_MSG(attached.Ok(), attached.Text);
            if (!attached)
                break;
            int writes = 0;
            const Status started = engine.Debugger().StartWatch(Debug::WatchKind::Writes, address, 4, writes);
            CHECK_MSG(started.Ok(), started.Text);
            CHECK_MSG(ThreadWatches(mainThread, address), "attach round " + std::to_string(round) + ": a watch started right after attaching left the main thread out");
            engine.Debugger().RemoveWatch(writes);
            engine.Debugger().Detach();
        }
        if (pinned)
            ::SetProcessAffinityMask(::GetCurrentProcess(), processMask);
    }

    int RunWatchArmCheck(const std::vector<std::string>& arguments)
    {
        int rounds = 20;
        for (const std::string& argument : arguments)
        {
            if (argument.rfind("--rounds=", 0) == 0)
                rounds = std::max(1, std::atoi(argument.c_str() + 9));
            if (argument == "--one-cpu")
                ::SetProcessAffinityMask(::GetCurrentProcess(), 1);
        }
        PROCESS_INFORMATION info{};
        if (!StartTestTarget(info))
            return 2;
        int unarmed = 0;
        int stillUnarmed = 0;
        int unrecorded = 0;
        {
            Settings settings;
            Engine engine(settings);
            const Status opened = engine.OpenProcess(MakeProcessId(info.dwProcessId));
            CHECK_MSG(opened.Ok(), opened.Text);
            const Target::Process& process = *engine.Process();
            const std::uint64_t world = process.ReadPointer(engine.Evaluate("TestTarget.g_world").value_or(0)).value_or(0);
            const std::uint64_t health = world ? process.ReadPointer(world + 8).value_or(0) : 0;
            CHECK(health != 0);
            for (int round = 0; round < rounds && opened && health; ++round)
            {
                const Status attached = engine.EnsureDebugger();
                int writes = 0;
                const Status started = attached ? engine.Debugger().StartWatch(Debug::WatchKind::Writes, health, 4, writes) : attached;
                CHECK_MSG(started.Ok(), started.Text);
                const bool armed = ThreadWatches(info.hThread, health);
                const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(2500);
                Debug::Watch watch;
                while (std::chrono::steady_clock::now() < until && !(engine.Debugger().CopyWatch(writes, watch) && !watch.Entries.empty()))
                    Wait(engine, 20);
                const bool recorded = engine.Debugger().CopyWatch(writes, watch) && !watch.Entries.empty();
                const bool armedLater = ThreadWatches(info.hThread, health);
                unarmed += armed ? 0 : 1;
                stillUnarmed += armedLater ? 0 : 1;
                unrecorded += recorded ? 0 : 1;
                if (!armed || !armedLater || !recorded)
                    std::printf("  round %d: main thread %s right after the watch started, %s after the wait, %s\n", round + 1, armed ? "armed" : "NOT armed",
                        armedLater ? "armed" : "NOT armed", recorded ? "write recorded" : "NO write recorded");
                engine.Debugger().RemoveWatch(writes);
                engine.Debugger().Detach();
                Wait(engine, 50);
            }
            CHECK(engine.Process()->Alive());
        }
        DWORD code = 0;
        EndTestTarget(info, code);
        std::printf("watch arming: %d rounds, main thread not armed right after StartWatch in %d, still not armed 2.5 s later in %d, no write recorded in %d\n", rounds,
            unarmed, stillUnarmed, unrecorded);
        return unarmed == 0 && stillUnarmed == 0 && unrecorded == 0 && Totals().Failures == 0 ? 0 : 1;
    }

    int RunDebuggerCheck(const std::vector<std::string>& arguments)
    {
        bool veh = false;
        for (const std::string& argument : arguments)
            veh = veh || argument == "--veh";
        PROCESS_INFORMATION info{};
        if (!StartTestTarget(info))
            return 2;
        const int before = Totals().Failures;
        {
            Settings settings;
            settings.UseInProcessDebugger = veh;
            settings.UseHardwareExecuteBreakpoints = false;   // CheckWritesKeepBreakpoints is about the int3
            Engine engine(settings);
            const Status opened = engine.OpenProcess(MakeProcessId(info.dwProcessId));
            CHECK_MSG(opened.Ok(), opened.Text);
            const Status attached = opened ? engine.EnsureDebugger() : opened;
            CHECK_MSG(attached.Ok(), attached.Text);
            if (attached)
            {
                CheckBreakActions(engine, veh);
                CheckWatchesOnOneInstruction(engine, veh);
                CheckFpuAndExceptions(engine, veh);
                CheckStepOut(engine, veh);
                if (veh)
                    CheckHostSilence(engine);
                else
                    CheckWritesKeepBreakpoints(engine);
                engine.Debugger().Detach();
                Wait(engine, 400);
                CHECK(engine.Process()->Alive());
            }
        }
        DWORD code = 0;
        EndTestTarget(info, code);
        const int failures = Totals().Failures - before;
        std::printf("debugger check (%s): %d checks, %d failed, target %s\n", veh ? "in-process" : "windows", Totals().Checks, failures,
            code == STILL_ACTIVE ? "was alive" : ("had ended " + Hex(code, 8)).c_str());
        return failures == 0 ? 0 : 1;
    }

    int RunInProcessTests(const std::filesystem::path& targetPath)
    {
        const int before = Totals().Failures;
        PROCESS_INFORMATION info{};
        if (!StartTestTarget(info, targetPath))
        {
            Skip("the test target " + targetPath.string() + " could not be started");
            return 0;
        }
        {
            Settings settings;
            settings.UseInProcessDebugger = true;
            Engine engine(settings);
            const Status opened = engine.OpenProcess(MakeProcessId(info.dwProcessId));
            CHECK_MSG(opened.Ok(), opened.Text);
            const Status attached = opened ? engine.EnsureDebugger() : opened;
            CHECK_MSG(attached.Ok(), attached.Text);
            if (attached)
            {
                CHECK(engine.Debugger().UsingVeh());
                CheckBreakActions(engine, true);
                CheckWatchesOnOneInstruction(engine, true);
                CheckSlotReuse(engine);
                CheckNewWatchReachesArmedThreads(engine, info.dwProcessId);
                CheckFpuAndExceptions(engine, true);
                CheckStepOut(engine, true);
                CheckTraceOneThread(engine, true);
                CheckRegisterBranchSteps(engine);
                CheckHostSilence(engine);
                engine.Debugger().Detach();
                Wait(engine, 400);
                CHECK(engine.Process()->Alive());
                CheckDetachPaths(engine);
                CheckSecondAttach(engine);
            }
        }
        DWORD code = 0;
        EndTestTarget(info, code);
        CHECK_MSG(code == STILL_ACTIVE, "the target of the in-process debugger ended with " + Hex(code, 8));
        CheckHostExits(targetPath);
        CheckForeignSingleStep(targetPath);
        CheckSlotKindChange(targetPath);
        CheckTraceUnderLoad(targetPath);
        CheckStepAfterBreak(targetPath);
        CheckStepWithoutRegister(targetPath);
        CheckInstructionAccesses(targetPath);
        return Totals().Failures - before;
    }
}

namespace Manifold::Tests
{
    MANIFOLD_SUITE("inprocess", "In-process debugger (64-bit)", 122, [](const SuiteContext& context)
        {
            std::printf("  target %ls\n", context.Target.c_str());
            return RunInProcessTests(context.Target);
        });

    MANIFOLD_MODE("--debugger-check", &RunDebuggerCheck);
    MANIFOLD_MODE("--watch-arm-check", &RunWatchArmCheck);
    MANIFOLD_MODE("--veh-host", &RunVehHost);
    MANIFOLD_MODE("--veh-detach-stress", &RunVehDetachStress);
}
