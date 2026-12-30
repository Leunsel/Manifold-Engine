#include "TestKit.h"

#include "App/Engine.h"
#include "App/Settings.h"
#include "Asm/Assembler.h"
#include "Core/Text.h"
#include "Lua/InputBox.h"
#include "Lua/LuaEngine.h"
#include "Table/ManagedStructures.h"
#include "Target/FrameCalls.h"
#include "Target/Mono.h"
#include "Target/Process.h"
#include "Target/RemoteCall.h"
#include "Target/UnityExplorer.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <malloc.h>
#include <windows.h>

namespace
{
    std::atomic<bool> g_overwriteFreed = false;

    struct OverwriteFreed
    {
        OverwriteFreed() { g_overwriteFreed = true; }
        ~OverwriteFreed() { g_overwriteFreed = false; }
    };
}

#if !__has_feature(address_sanitizer) // it brings a delete of its own, and finds such a use by itself
// ∑ The delete of the whole test program: what is used after it was freed is the same every time while g_overwriteFreed is set.
void operator delete(void* block) noexcept
{
    if (block && g_overwriteFreed)
    {
        volatile std::uint8_t* bytes = static_cast<std::uint8_t*>(block);
        for (std::size_t i = _msize(block); i > 0; --i)
            bytes[i - 1] = 0xDD;
    }
    std::free(block);
}
#endif

namespace Manifold::Tests
{
    void SettleMono(Engine& engine, int milliseconds);
    void CheckFrozenWorker(Engine& engine, const std::string& className, std::size_t methods, std::size_t fields);

    namespace
    {
        // TestTarget.exe --il2cpp: its il2cpp_* exports answer and its fake
        // Mono has no root domain, so the bridge has to pick IL2CPP by itself.
        struct Il2CppTarget
        {
            PROCESS_INFORMATION Info{};

            ~Il2CppTarget()
            {
                if (Info.hProcess)
                {
                    ::TerminateProcess(Info.hProcess, 0);
                    ::WaitForSingleObject(Info.hProcess, 3000);
                    ::CloseHandle(Info.hProcess);
                    ::CloseHandle(Info.hThread);
                }
            }

            bool Start(const std::filesystem::path& path, const std::wstring& extra = L"")
            {
                SECURITY_ATTRIBUTES security{ sizeof(security), nullptr, TRUE };
                HANDLE read = nullptr;
                HANDLE write = nullptr;
                if (!::CreatePipe(&read, &write, &security, 0))
                    return false;
                ::SetHandleInformation(read, HANDLE_FLAG_INHERIT, 0);
                STARTUPINFOW startup{ sizeof(startup) };
                startup.dwFlags = STARTF_USESTDHANDLES;
                startup.hStdOutput = write;
                startup.hStdError = write;
                std::wstring command = L"\"" + path.wstring() + L"\" --il2cpp" + extra;
                const BOOL started = ::CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &Info);
                ::CloseHandle(write);
                std::string text;
                char buffer[512];
                DWORD got = 0;
                while (started && text.find("shoot at") == std::string::npos)
                {
                    if (!::ReadFile(read, buffer, sizeof(buffer), &got, nullptr) || got == 0)
                        break;
                    text.append(buffer, got);
                }
                ::CloseHandle(read);
                return started && text.find("shoot at") != std::string::npos;
            }
        };

        // ∑ An explicit instantiation may name private members: the job of the window's request, run once more than it asks for.
        template <typename Tag, auto Member> struct Reach
        {
            friend constexpr auto Private(Tag) { return Member; }
        };
        struct ExpandNodeTag {};
        struct ExpandSceneTag {};
        struct ControlTag {};
        struct DrainBlockTag {};
        struct ScratchTag {};
        struct CallTag {};
        struct StateLockTag {};
        struct LayoutsTag {};
        constexpr auto Private(ExpandNodeTag);
        constexpr auto Private(ExpandSceneTag);
        constexpr auto Private(ControlTag);
        constexpr auto Private(DrainBlockTag);
        constexpr auto Private(ScratchTag);
        constexpr auto Private(CallTag);
        constexpr auto Private(StateLockTag);
        constexpr auto Private(LayoutsTag);
        template struct Reach<ExpandNodeTag, &Target::UnityExplorer::DoExpandNode>;
        template struct Reach<ExpandSceneTag, &Target::UnityExplorer::DoExpandScene>;
        template struct Reach<ControlTag, &Target::RemoteCall::m_control>;
        template struct Reach<DrainBlockTag, &Target::RemoteCall::m_drainBlock>;
        template struct Reach<ScratchTag, &Target::RemoteCall::m_data>;
        template struct Reach<CallTag, &Target::MonoBridge::m_call>;
        template struct Reach<StateLockTag, &Target::UnityExplorer::m_stateLock>;
        template struct Reach<LayoutsTag, &Target::UnityExplorer::m_layouts>;

        std::uint64_t ReadValue(const Target::Process& process, std::uint64_t address)
        {
            return process.ReadPointer(address).value_or(0);
        }

        std::int32_t ReadInt(const Target::Process& process, std::uint64_t address)
        {
            std::int32_t value = 0;
            process.ReadExact(address, &value, sizeof(value));
            return value;
        }

        const Target::MonoMethod* Method(const Target::MonoClass& info, const std::string& name, int params)
        {
            for (const Target::MonoMethod& method : info.Methods)
            {
                if (method.Name == name && (params < 0 || method.ParamCount == params))
                    return &method;
            }
            return nullptr;
        }

        void CheckFieldStall(Engine& engine)
        {
            const Target::Process& process = *engine.Process();
            const std::string stem = std::filesystem::path(process.Name()).stem().string();
            const std::uint64_t flag = engine.Evaluate(stem + ".g_il2cppFieldStall").value_or(0);
            const std::int32_t stall = 1;
            CHECK(flag && process.Write(flag, &stall, sizeof(stall)).Ok());
            engine.Mono().ClassDetails("Game.Player");
            std::this_thread::sleep_for(std::chrono::milliseconds(1500));
            CHECK_EQ(ReadInt(process, flag), 0);
            const std::optional<Target::MonoClass> after = engine.Mono().ClassDetails("Game.Player");
            std::string names;
            if (after)
            {
                for (const Target::MonoField& field : after->Fields)
                    names += (names.empty() ? "" : ",") + field.Name + Format("@%X", field.Offset);
            }
            CHECK_MSG(after && names == "health@18,ammo@1C,speed@20", "Game.Player after a field read that stalled: " + names);
        }

        void CheckMethodStall(Engine& engine)
        {
            const Target::Process& process = *engine.Process();
            const std::string stem = std::filesystem::path(process.Name()).stem().string();
            const std::uint64_t flag = engine.Evaluate(stem + ".g_il2cppMethodStall").value_or(0);
            const std::int32_t stall = 1;
            CHECK(flag && process.Write(flag, &stall, sizeof(stall)).Ok());
            engine.Mono().ClassDetails("System.Collections.Generic.List`1");
            std::this_thread::sleep_for(std::chrono::milliseconds(1500));
            CHECK_EQ(ReadInt(process, flag), 0);
            const std::optional<Target::MonoClass> after = engine.Mono().ClassDetails("System.Collections.Generic.List`1");
            CHECK_MSG(after && after->Generic && after->Methods.size() == 1 && after->Methods[0].Name == "Add" && after->Methods[0].ParamCount == 1,
                Format("List`1 after a method read that stalled: %zu methods, %d parameters", after ? after->Methods.size() : 0,
                    after && !after->Methods.empty() ? after->Methods[0].ParamCount : -1));
        }
    }

    namespace
    {
        bool Until(const std::function<bool()>& done, int milliseconds = 10000)
        {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
            while (std::chrono::steady_clock::now() < deadline)
            {
                if (done())
                    return true;
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            return done();
        }

        bool Act(Target::UnityExplorer& unity, const std::function<void()>& action, int milliseconds = 15000)
        {
            const std::uint64_t before = unity.Generation();
            action();
            if (!Until([&] { return unity.Generation() != before; }, milliseconds))
                return false;
            return Until([&] { return !unity.State().Busy; }, milliseconds);
        }

        // A script's job always ends: it runs after the jobs before it, and the
        // explorer being off, Cancel and a slow game each give ME-4109.
        void CheckScriptJobs(Target::UnityExplorer& unity)
        {
            using namespace std::chrono_literals;
            std::atomic<bool> ran = false;
            auto job = unity.RunForScript("A script's job", [&] { ran = true; return Status::Success(); });
            const Status done = job->Wait(15s);
            CHECK_MSG(done.Ok() && ran, "a script's job: " + done.Text);

            unity.SetEnabled(false);
            job = unity.RunForScript("A script's job while off", [] { return Status::Success(); });
            CHECK(job->Finished());
            CHECK(job->Wait(0ms).Code == ErrorCode::UnityNoFrame);
            unity.SetEnabled(true);

            std::atomic<bool> release = false;
            auto blocker = unity.RunForScript("A slow job", [&]
                {
                    Until([&] { return release.load(); }, 5000);
                    return Status::Success();
                });
            auto queued = unity.RunForScript("A queued job", [] { return Status::Success(); });
            CHECK(blocker->Wait(100ms).Code == ErrorCode::UnityNoFrame);
            unity.Cancel();
            CHECK(queued->Finished());
            CHECK(queued->Wait(0ms).Code == ErrorCode::UnityNoFrame);
            release = true;
            CHECK(blocker->Wait(15s).Ok());

            // Stop behind a job that has seen another one waiting: the lock holds the job thread there while Stop empties the queue.
            release = false;
            std::atomic<bool> running = false;
            blocker = unity.RunForScript("A slow job", [&]
                {
                    running = true;
                    Until([&] { return release.load(); }, 5000);
                    return Status::Success();
                });
            queued = unity.RunForScript("A queued job", [] { return Status::Success(); });
            CHECK(Until([&] { return running.load(); }, 5000));
            std::thread stop;
            {
                std::lock_guard held(unity.*Private(StateLockTag{}));
                release = true;
                CHECK(blocker->Wait(15s).Ok());
                std::this_thread::sleep_for(50ms);
                stop = std::thread([&] { unity.Cancel(); });
                CHECK(queued->Wait(15s).Code == ErrorCode::UnityNoFrame);
            }
            stop.join();
            CHECK_MSG(Until([&] { return !unity.State().Busy; }, 2000), "the explorer stays busy without a job after Stop: " + unity.State().Task);
        }

        int NodeNamed(const Target::UnityTree& tree, const std::string& name)
        {
            for (std::size_t i = 0; i < tree.Nodes.size(); ++i)
            {
                if (tree.Nodes[i].Name == name)
                    return static_cast<int>(i);
            }
            return -1;
        }

        // manifold.mono over the same runtime: the class layout the explorer
        // shows, read for a script without the explorer, its consent or its
        // frame calls.
        void CheckMonoApi(Engine& engine, std::uint64_t health)
        {
            const std::string code = Format("local H, P = 0x%llX, %d\n", static_cast<unsigned long long>(health), engine.Process()->PointerSize()) + R"LUA(
                local m = manifold.mono
                local function eq(got, want, what) if got ~= want then error(what .. ": " .. tostring(got), 0) end end
                local s = m.status()
                eq(s.loaded, true, "loaded"); eq(s.detected, true, "detected"); eq(s.runtime, "il2cpp", "runtime"); eq(s.pointerSize, P, "pointer size")
                eq(m.isLoaded(), true, "isLoaded")
                local c = assert(m.class("Game.Health"))
                eq(c.name, "Game.Health", "name"); eq(c.parent, "UnityEngine.MonoBehaviour", "parent"); eq(c.enum, false, "enum")
                local fields = {}
                for _, f in ipairs(c.fields) do fields[f.name] = f end
                eq(fields.hp.type, "System.Int32", "hp type"); eq(fields.hp.typeCode, 8, "hp code")
                eq(fields.label.type, "System.String", "label type"); eq(fields.label.valueSize, nil, "a reference has no value size")
                eq(fields.spawn.type, "UnityEngine.Vector3", "spawn type"); eq(fields.spawn.valueSize, 12, "spawn size")
                eq(fields.mode.typeCode, 8, "an enum's underlying code")
                eq(fields.s_count, nil, "a static among the instance fields")
                local statics = {}
                for _, f in ipairs(c.statics) do statics[f.name] = f end
                eq(statics.MaxHp.literal, true, "constant"); eq(statics.MaxHp.address, nil, "a constant's address")
                eq(type(statics.s_count.address), "number", "static address")
                local heal
                for _, f in ipairs(c.methods) do if f.name == "Heal" then heal = f end end
                eq(heal.returnType, "System.Int32", "return type"); eq(heal.static, false, "static")
                eq(#heal.parameters, 1, "parameter count"); eq(heal.parameters[1].name, "amount", "parameter name"); eq(heal.parameters[1].type, "System.Int32", "parameter type")
                eq(type(heal.address), "number", "code address")
                for _, f in ipairs(c.methods) do eq(f.name == "get_Hp", false, "an accessor among the methods") end
                local properties = {}
                for _, p in ipairs(c.properties) do properties[p.name] = p end
                eq(properties.Hp.type, "System.Int32", "property type"); eq(type(properties.Hp.setter), "number", "setter")
                eq(properties.Broken.setter, nil, "a getter-only property's setter")
                eq(m.value(H, "hp"), 100, "hp"); eq(m.value(H, "regen"), 1.5, "regen"); eq(m.value(H, "label"), "hero", "label")
                eq(m.value(H, "spawn.y"), 5.0, "a struct's field"); eq(m.value(H, "mode"), 1, "enum value")
                eq(m.value("Game.Health:s_count"), 7, "static value")
                eq(m.value("Game.Health:s_count"), readInteger(m.staticAddress("Game.Health", "s_count")), "static address")
                eq(m.address(H, "hp"), H + m.fieldOffset("Game.Health", "hp"), "address")
                eq(m.address(H), H, "address of a base")
                eq(m.text(readPointer(m.address(H, "label"))), "hero", "text")
                eq(m.text(H), nil, "text of no string")
                local at = m.classAt(H + 8); eq(at.class, "Game.Health", "classAt"); eq(at.offset, 8, "classAt offset")
                local e = m.enum("Game.Mode")
                eq(#e, 3, "enum count"); eq(e[2].name, "Fight", "enum name"); eq(e[2].value, 1, "enum value")
                local declared
                for _, f in ipairs(m.fields(H)) do if f.name == "hp" then declared = f.declaring end end
                eq(declared, "Game.Health", "fields of an object")
                local v, err = m.value(H, "nope"); eq(err and err.code, "ME-4105", "a missing field")
                v, err = m.value("Game.Health:MaxHp"); eq(err and err.code, "ME-4105", "a constant has no storage")
                v, err = m.enum("Game.Health"); eq(err and err.code, "ME-4105", "no enum")
                eq(m.class("Game.Nope"), nil, "a missing class")
                v, err = manifold.dotnet.classes(); eq(err and err.code, "ME-4104", "manifold.dotnet still refuses IL2CPP")
                return "ok"
            )LUA";
            std::string result;
            const Status status = engine.Lua().RunWithResult(code, "manifold.mono on IL2CPP", result);
            CHECK_MSG(status.Ok() && result == "ok", "manifold.mono on IL2CPP: " + (status.Ok() ? result : status.Text));
        }

        // manifold.unity over the explorer's job thread: what it hands out can be
        // passed back until release(); nothing else can, and nothing runs
        // without the user's consent or inside a time-limited callback.
        void CheckUnityApi(Engine& engine, Target::UnityExplorer& unity, std::uint64_t player, std::uint64_t health, const std::function<std::int32_t(const char*)>& counter)
        {
            const std::string code = Format("local PLAYER, HEALTH = 0x%llX, 0x%llX\n", static_cast<unsigned long long>(player), static_cast<unsigned long long>(health)) + R"LUA(
                local u = manifold.unity
                local function eq(got, want, what) if got ~= want then error(what .. ": " .. tostring(got), 0) end end
                local function refused(got, err, code, what) eq(got, nil, what); eq(err and err.code, code, what) end
                local v, err = u.gameObject(PLAYER)
                refused(v, err, "ME-4108", "an object the explorer window holds but no script got")
                eq(u.isReady(), true, "ready")
                eq(u.version(), "2021.3.99f1", "version")
                local scenes = assert(u.scenes())
                eq(#scenes, 3, "scene count")
                eq(scenes[1].name, "Main", "scene name"); eq(scenes[1].handle, 0x10, "handle"); eq(scenes[1].buildIndex, 0, "build index")
                eq(scenes[1].rootCount, 3, "root count"); eq(scenes[1].active, true, "active"); eq(scenes[2].active, false, "inactive")
                eq(scenes[3].dontDestroy, true, "DontDestroyOnLoad last")
                local roots = assert(u.roots(scenes[1]))
                eq(#roots, 3, "roots")
                local player
                local names = {}
                for _, r in ipairs(roots) do names[#names + 1] = tostring(r.name); if r.object == PLAYER then player = r end end
                if not player then error("the window's player is not among the roots: " .. table.concat(names, ", "), 0) end
                eq(player.name, "Hero", "the name the window gave it"); eq(player.childCount, 2, "child count"); eq(player.active, true, "active")
                eq(#assert(u.roots(0x10)), 3, "roots by handle")
                v, err = u.roots(0x77); refused(v, err, "ME-4102", "a scene that is not loaded")
                local services = assert(u.roots(scenes[3])); eq(services[1].name, "Services", "DontDestroyOnLoad roots")
                local kids = assert(u.children(player.object)); eq(#kids, 2, "children"); eq(kids[1].name, "Weapon", "child name")
                eq(#assert(u.children(player.transform)), 2, "children of a transform")
                local go = assert(u.gameObject(player.object))
                eq(go.name, "Hero", "name"); eq(go.tag, "Player", "tag"); eq(go.layer, 3, "layer"); eq(go.scene, "Main", "scene")
                eq(go.active, true, "active"); eq(go.activeSelf, true, "active self"); eq(go.parent, nil, "a root's parent"); eq(go.childCount, 2, "child count")
                eq(go.transform.object, player.transform, "transform"); eq(go.transform.position.y, 8.0, "the position the window set"); eq(go.transform.localPosition.z, 9.0, "local position"); eq(go.transform.scale.x, 1.0, "scale")
                eq(#go.children, 2, "children"); eq(go.children[2].name, "Camera", "child")
                eq(#go.components, 2, "components"); eq(go.components[2].class, "Game.Health", "component class"); eq(go.components[2].enabled, false, "switched off by the window")
                eq(go.components[1].enabled, nil, "a Transform cannot be switched off")
                eq(u.component(player.object, "Health"), HEALTH, "component by short name")
                eq(u.component(player.object, "Game.Health"), HEALTH, "component by full name")
                eq(u.component(player.object, "UnityEngine.Camera"), nil, "no such component")
                eq(assert(u.gameObject(HEALTH)).object, PLAYER, "a component's GameObject")
                local weapon = assert(u.transform(kids[1].object))
                eq(weapon.position.x, 7.5, "world position"); eq(weapon.localPosition.x, 0.5, "local position"); eq(weapon.parent, PLAYER, "parent"); eq(weapon.childCount, 1, "child count")
                eq(#assert(u.find("UnityEngine.Transform", { limit = 10 })), 10, "limit")
                local enemies = assert(u.find("UnityEngine.Transform", { name = "enemy", hidden = true })); eq(#enemies, 2, "name filter")
                eq(assert(u.gameObject(enemies[1].object)).name:lower():find("enemy") ~= nil, true, "a found object can be passed back")
                local found = assert(u.find("Game.Health")); eq(#found, 1, "a game class"); eq(found[1].object, HEALTH, "the component")
                local types = assert(u.find("System.Type")); eq(#types > 0, true, "a heap scan")
                v, err = u.gameObject(types[1].object); refused(v, err, "ME-4108", "an object found by scanning memory")
                v, err = u.gameObject(PLAYER + 16); refused(v, err, "ME-4108", "an address inside an object")
                local ok, problem = pcall(u.scenes, 1); eq(ok, false, "an argument too many")
                return "ok"
            )LUA";
            std::string result;
            const std::int32_t handlesBefore = counter("g_il2cppHandlesLive");
            Status status = engine.Lua().RunWithResult(code, "manifold.unity on IL2CPP", result);
            CHECK_MSG(status.Ok() && result == "ok", "manifold.unity on IL2CPP: " + (status.Ok() ? result : status.Text));

            // release() gives the script's handles back to the game, and only those;
            // they are freed with the next batch, here the scene list.
            const std::int32_t handlesHeld = counter("g_il2cppHandlesLive");
            status = engine.Lua().RunWithResult(Format("local PLAYER = 0x%llX\n", static_cast<unsigned long long>(player)) + R"LUA(
                if manifold.unity.release() ~= true then return "release" end
                local v, err = manifold.unity.gameObject(PLAYER)
                if v ~= nil or err.code ~= "ME-4108" then return "a released object: " .. tostring(err and err.code) end
                if #assert(manifold.unity.scenes()) ~= 3 then return "scenes" end
                return "ok")LUA", "manifold.unity release", result);
            CHECK_MSG(status.Ok() && result == "ok", status.Ok() ? result : status.Text);
            const std::int32_t handlesAfter = counter("g_il2cppHandlesLive");
            CHECK_MSG(handlesHeld > handlesBefore && handlesAfter == handlesBefore,
                "GC handles before the script " + std::to_string(handlesBefore) + ", with its objects " + std::to_string(handlesHeld) + ", after release " + std::to_string(handlesAfter));

            {
                Lua::LuaEngine::TimeLimit limit(engine.Lua(), 30000, "a test callback");
                status = engine.Lua().RunWithResult("manifold.unity.scenes() return 'ran'", "manifold.unity in a callback", result);
                CHECK_MSG(!status.Ok() && status.Text.find("ME-7007") != std::string::npos, status.Ok() ? result : status.Text);
            }

            // A cooperative script yields while the game answers.
            engine.SetAsync(true);
            bool finished = false;
            int ticks = 0;
            const int task = engine.Lua().StartTask("local s = assert(manifold.unity.scenes()) manifold.unity.release() return tostring(#s)", "manifold.unity in a task",
                [&](const Status& done, const std::string& value)
                {
                    status = done;
                    result = value;
                    finished = true;
                });
            CHECK(task > 0);
            const double started = engine.Now();
            while (!finished && engine.Now() - started < 30.0)
            {
                engine.Tick();
                ++ticks;
            }
            engine.SetAsync(false);
            CHECK_MSG(finished && status.Ok() && result == "3", status.Text + " " + result);
            CHECK_MSG(ticks >= 2, "the task ended in " + std::to_string(ticks) + " tick(s), so it did not yield");

            // Consent: refused while the explorer is off, given by the user only.
            unity.SetEnabled(false);
            int asked = 0;
            int answer = Lua::ResultNo;
            Lua::SetDialogProvider({ [] { return true; }, {}, [&](const std::string&, const std::string&, Lua::MessageKind, const std::vector<int>&) { ++asked; return answer; }, {} });
            status = engine.Lua().RunWithResult(R"LUA(
                local v, err = manifold.unity.scenes()
                if v ~= nil or err.code ~= "ME-4110" then return "scenes: " .. tostring(err and err.code) end
                v, err = manifold.unity.requestAccess()
                if v ~= nil or err.code ~= "ME-4110" then return "refused: " .. tostring(err and err.code) end
                return "ok")LUA", "manifold.unity consent", result);
            CHECK_MSG(status.Ok() && result == "ok", status.Ok() ? result : status.Text);
            CHECK(!unity.Enabled() && asked == 1);
            answer = Lua::ResultYes;
            status = engine.Lua().RunWithResult("return tostring(manifold.unity.requestAccess()) .. tostring(manifold.unity.requestAccess())", "manifold.unity consent", result);
            CHECK_MSG(status.Ok() && result == "truetrue", status.Ok() ? result : status.Text);
            CHECK(unity.Enabled() && asked == 2);
            Lua::ClearDialogProvider();
        }

        int MemberNamed(const Target::MonoClassLayout& layout, Target::MonoMemberKind kind, const std::string& name)
        {
            for (std::size_t i = 0; i < layout.Members.size(); ++i)
            {
                if (layout.Members[i].Kind == kind && layout.Members[i].Name == name)
                    return static_cast<int>(i);
            }
            return -1;
        }

        Target::MonoShown FieldShown(Target::UnityExplorer& unity, const Target::MonoClassLayout& layout, const std::string& name, std::uint64_t object)
        {
            const int index = MemberNamed(layout, Target::MonoMemberKind::Field, name);
            if (index < 0)
                return { "no field " + name };
            Target::MonoShown shown;
            Until([&]
                {
                    shown = unity.ReadField(layout.Members[static_cast<std::size_t>(index)], object);
                    return !shown.Pending;
                }, 5000);
            return shown;
        }

        Target::MonoShown ValueShown(Target::UnityExplorer& unity, const Target::UnityInspection& inspection, Target::MonoMemberKind kind, const std::string& name)
        {
            const int index = inspection.Layout ? MemberNamed(*inspection.Layout, kind, name) : -1;
            if (index < 0)
                return { "no member " + name };
            const auto found = inspection.Values.find(index);
            if (found == inspection.Values.end())
                return { "no value for " + name };
            Target::MonoShown shown;
            Until([&]
                {
                    shown = unity.Shown(inspection.Layout->Members[static_cast<std::size_t>(index)], found->second);
                    return !shown.Pending;
                }, 5000);
            return shown;
        }

        std::optional<Target::UnityInspection> Inspected(Target::UnityExplorer& unity, std::uint64_t object)
        {
            int id = 0;
            Act(unity, [&] { id = unity.Inspect(object); });
            Until([&] { const auto got = unity.Inspection(id); return got && !got->Loading; });
            return unity.Inspection(id);
        }

        // An int? property: the runtime hands out the number alone, or null.
        void CheckNullable(Target::UnityExplorer& unity, std::uint64_t health, bool valueFirst)
        {
            for (const std::string text : { valueFirst ? "(7, true)" : "(true, 7)", valueFirst ? "(0, false)" : "(false, 0)", valueFirst ? "(0, true)" : "(true, 0)" })
            {
                std::optional<Target::UnityInspection> inspection = Inspected(unity, health);
                const int lives = inspection && inspection->Layout ? MemberNamed(*inspection->Layout, Target::MonoMemberKind::Property, "Lives") : -1;
                CHECK(lives >= 0);
                if (lives < 0)
                    return;
                Act(unity, [&] { unity.SetMember(inspection->Id, lives, text); });
                CHECK_MSG(unity.State().Error.empty(), unity.State().Error);
                inspection = Inspected(unity, health);
                const std::string field = FieldShown(unity, *inspection->Layout, "lives", health).Text;
                const std::string property = ValueShown(unity, *inspection, Target::MonoMemberKind::Property, "Lives").Text;
                CHECK_MSG(field == text && property == text, "an int? set to " + text + ": the field shows " + field + ", the property " + property);
            }
        }

        // A class that could not be read to its end is not kept: only the caller has it, and what was read of it still counts.
        void CheckNullableNotKept(Target::UnityExplorer& unity, const Target::Process& process, std::uint64_t hold, std::uint64_t health)
        {
            const auto set = [&](std::int32_t value) { CHECK(process.Write(hold, &value, sizeof(value)).Ok()); };
            std::optional<Target::UnityInspection> inspection = Inspected(unity, health);
            Act(unity, [&] { unity.SetMember(inspection->Id, MemberNamed(*inspection->Layout, Target::MonoMemberKind::Property, "Lives"), "(true, 7)"); });
            {
                std::lock_guard state(unity.*Private(StateLockTag{}));
                (unity.*Private(LayoutsTag{})).clear();
            }
            set(1);
            {
                const OverwriteFreed overwrite;
                inspection = Inspected(unity, health);
            }
            set(0);
            CHECK_MSG(inspection && inspection->Error.empty(), inspection ? inspection->Error : "no inspection");
            const std::string shown = ValueShown(unity, *inspection, Target::MonoMemberKind::Property, "Lives").Text;
            CHECK_MSG(shown == "(true, 7)", "the property int? (true, 7), whose class was not read to its end, shows " + shown);
        }

        bool Near(const float* actual, float x, float y, float z)
        {
            return std::fabs(actual[0] - x) < 0.001f && std::fabs(actual[1] - y) < 0.001f && std::fabs(actual[2] - z) < 0.001f;
        }
    }

    // The scene explorer on IL2CPP, against the fake scene of
    // TestTarget.exe --il2cpp --il2cpp-scene: the frame stub on a per-frame
    // method, scenes, the hierarchy, the inspector, edits, the search and
    // taking everything out again. The target counts calls that arrive off
    // its main thread and GC handles that are wrong or left over.
    void CheckIl2CppScene(Engine& engine, std::uint32_t mainThread, bool alt)
    {
        const Target::Process& process = *engine.Process();
        const std::string stem = std::filesystem::path(process.Name()).stem().string();
        const auto counter = [&](const char* name) { return ReadInt(process, engine.Evaluate(stem + "." + name).value_or(0)); };
        const auto pause = [&](std::int32_t paused)
            {
                CHECK(process.Write(engine.Evaluate(stem + ".g_il2cppPaused").value_or(0), &paused, sizeof(paused)).Ok());
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            };
        const Status loaded = engine.Managed().Ensure();
        CHECK_MSG(loaded.Ok(), loaded.Text);
        if (!loaded)
            return;
        Target::MonoBridge& bridge = engine.Mono();
        CHECK(bridge.IsIl2Cpp());
        Target::UnityExplorer& unity = bridge.Unity();
        const char* const hookClass = alt ? "UnityEngine.BeforeRenderHelper" : "UnityEngine.UnitySynchronizationContext";
        const char* const hookMethod = alt ? "Invoke" : "ExecuteTasks";
        const char* const frameCounter = alt ? "g_il2cppRenders" : "g_il2cppFrames";
        std::uint64_t hookSlot = 0;
        std::uint64_t hookCode = 0;
        if (const auto details = bridge.ClassDetails(hookClass))
        {
            if (const Target::MonoMethod* method = Method(*details, hookMethod, 0))
            {
                hookSlot = method->Handle;
                hookCode = method->Address;
            }
        }
        CHECK(hookSlot != 0 && hookCode != 0);
        CHECK_EQ(ReadValue(process, hookSlot), hookCode);

        unity.SetEnabled(true);
        CHECK(Act(unity, [&] { unity.ReadScenes(); }));
        Target::UnityStatus status = unity.State();
        CHECK_MSG(status.Error.empty(), status.Error);
        CHECK(status.Hooked);
        CHECK_EQ(status.Hook, std::string(alt ? "BeforeRenderHelper.Invoke" : "UnitySynchronizationContext.ExecuteTasks"));
        CHECK_EQ(status.UnityVersion, std::string("2021.3.99f1"));
        CHECK_EQ(status.MainThread, mainThread);
        CHECK(status.CallbackRuns > 0);
        CHECK(status.RunInBackground.has_value() && !*status.RunInBackground);
        CHECK(status.Missing.empty());
        CHECK(ReadValue(process, hookSlot) != hookCode);
        const std::int32_t framesBefore = counter(frameCounter);
        CHECK(Until([&] { return counter(frameCounter) > framesBefore + 3; }, 3000));

        CheckScriptJobs(unity);

        Target::UnityTree tree = unity.Tree();
        CHECK(tree.Read);
        CHECK_EQ(tree.Scenes.size(), 3u);
        if (tree.Scenes.size() != 3)
            return;
        // The alternative fake has Unity 6000.6's stripped scene API (no
        // SceneManager.GetSceneAt, no Scene.GetRootGameObjects): the scenes
        // come from the walk over all Transforms, without build indices.
        CHECK(tree.Scenes[0].Name == "Main" && tree.Scenes[0].Handle == 0x10 && tree.Scenes[0].Active && tree.Scenes[0].BuildIndex == (alt ? -1 : 0) &&
              tree.Scenes[0].RootCount == 3 && tree.Scenes[0].Loaded);
        CHECK(tree.Scenes[1].Name == "Additive" && tree.Scenes[1].Handle == 0x20 && !tree.Scenes[1].Active && tree.Scenes[1].BuildIndex == (alt ? -1 : 1) &&
              tree.Scenes[1].RootCount == 2);
        CHECK(tree.Scenes[2].DontDestroy);

        CHECK(Act(unity, [&] { unity.ExpandScene(0); }));
        tree = unity.Tree();
        CHECK_MSG(unity.State().Error.empty(), unity.State().Error);
        CHECK(tree.Scenes[0].RootsLoaded);
        CHECK_EQ(tree.Scenes[0].Roots.size(), 3u);
        const int player = NodeNamed(tree, "Player");
        const int enemies = NodeNamed(tree, "Enemies");
        const int ui = NodeNamed(tree, "UI");
        CHECK(player >= 0 && enemies >= 0 && ui >= 0);
        if (player < 0 || enemies < 0 || ui < 0)
            return;
        const Target::UnityNode playerNode = tree.Nodes[static_cast<std::size_t>(player)];
        const Target::UnityNode enemiesNode = tree.Nodes[static_cast<std::size_t>(enemies)];
        CHECK(playerNode.Active && playerNode.ChildCount == 2 && playerNode.Object != 0 && playerNode.Transform != 0 && playerNode.Scene == 0 && playerNode.Parent == -1);
        CHECK(!enemiesNode.Active && enemiesNode.ChildCount == 2);
        CHECK_EQ(unity.ClassNameOf(playerNode.Object), std::string("UnityEngine.GameObject"));
        CHECK_EQ(unity.ClassNameOf(playerNode.Transform), std::string("UnityEngine.Transform"));
        if (alt)
        {
            // This target has no GameObject.GetComponents(Type), like a
            // stripped build; GetComponentsInternal lists the components.
            if (const auto inspection = Inspected(unity, playerNode.Object))
            {
                CHECK_MSG(inspection->Error.empty(), inspection->Error);
                CHECK(inspection->GameObject && inspection->GameObject->Components.size() == 2 && inspection->GameObject->Components[1].Class == "Game.Health");
                if (inspection->GameObject && inspection->GameObject->Components.size() == 2)
                    CheckNullable(unity, inspection->GameObject->Components[1].Object, true);
            }
            // The walk serves the other scenes too, DontDestroyOnLoad by the
            // handle of its probe object.
            CHECK(Act(unity, [&] { unity.ExpandScene(1); }));
            CHECK(Act(unity, [&] { unity.ExpandScene(2); }));
            tree = unity.Tree();
            CHECK_MSG(unity.State().Error.empty(), unity.State().Error);
            CHECK(tree.Scenes[1].RootsLoaded && tree.Scenes[1].Roots.size() == 2u && NodeNamed(tree, "Crowd") >= 0);
            CHECK(tree.Scenes[2].RootsLoaded && tree.Scenes[2].Handle == 0x30 && tree.Scenes[2].Roots.size() == 1u && NodeNamed(tree, "Services") >= 0);
            CHECK_EQ(counter("g_il2cppProbesLive"), 0);
            // The search through FindObjectsByType(Type, FindObjectsInactive):
            // Exclude leaves the 3 inactive Transforms out, Include (no
            // Resources.FindObjectsOfTypeAll here) has them.
            for (const bool hidden : { false, true })
            {
                unity.Search({ "UnityEngine.Transform", "", hidden });
                Until([&] { return unity.SearchResult().Done; }, 15000);
                const Target::UnitySearchResult found = unity.SearchResult();
                CHECK_MSG(found.Error.empty(), found.Error);
                CHECK_EQ(found.Hits.size(), hidden ? 3012u : 3009u);
                CHECK_EQ(counter("g_il2cppFinder"), hidden ? 13 : 3);
            }
            // Shut down while the game's main thread does not come by: the
            // helper thread gives the GC handles back instead.
            CHECK_EQ(counter("g_il2cppOffThread"), 0);
            CHECK_EQ(counter("g_il2cppHandleErrors"), 0);
            CHECK(counter("g_il2cppHandlesLive") >= 8);
            pause(1);
            engine.Managed().Stop();
            CHECK_EQ(counter("g_il2cppHandlesLive"), 0);
            CHECK_EQ(counter("g_il2cppHandleErrors"), 0);
            CHECK_EQ(ReadValue(process, hookSlot), hookCode);
            pause(0);
            return;
        }

        CHECK(Act(unity, [&] { unity.ExpandNode(player); }));
        CHECK(Act(unity, [&] { unity.ExpandNode(enemies); }));
        CHECK(Act(unity, [&] { unity.ExpandNode(ui); }));
        tree = unity.Tree();
        const int weapon = NodeNamed(tree, "Weapon");
        const int camera = NodeNamed(tree, "Camera");
        const int enemyA = NodeNamed(tree, "Enemy A");
        CHECK(weapon >= 0 && camera >= 0 && enemyA >= 0 && NodeNamed(tree, "Enemy B") >= 0);
        CHECK(NodeNamed(tree, "Gr\xC3\xB6\xC3\x9F" "e") >= 0);
        if (weapon < 0 || camera < 0 || enemyA < 0)
            return;
        CHECK(tree.Nodes[static_cast<std::size_t>(player)].ChildrenLoaded);
        CHECK_EQ(tree.Nodes[static_cast<std::size_t>(player)].Children.size(), 2u);
        CHECK(tree.Nodes[static_cast<std::size_t>(weapon)].Parent == player && tree.Nodes[static_cast<std::size_t>(weapon)].ChildCount == 1);
        CHECK_EQ(tree.Nodes[static_cast<std::size_t>(camera)].ChildCount, 0);
        const Target::UnityNode weaponNode = tree.Nodes[static_cast<std::size_t>(weapon)];
        const Target::UnityNode enemyNode = tree.Nodes[static_cast<std::size_t>(enemyA)];
        CHECK(Act(unity, [&] { unity.ExpandNode(weapon); }));
        tree = unity.Tree();
        const int muzzle = NodeNamed(tree, "Muzzle");
        CHECK(muzzle >= 0 && tree.Nodes[static_cast<std::size_t>(muzzle)].Parent == weapon);

        // The DontDestroyOnLoad scene is found through a probe object, once.
        CHECK(Act(unity, [&] { unity.ExpandScene(2); }));
        tree = unity.Tree();
        CHECK_MSG(unity.State().Error.empty(), unity.State().Error);
        CHECK(tree.Scenes[2].RootsLoaded && tree.Scenes[2].Handle == 0x30);
        CHECK(NodeNamed(tree, "Services") >= 0);
        CHECK_EQ(counter("g_il2cppProbesMade"), 1);
        CHECK_EQ(counter("g_il2cppProbesLive"), 0);

        // A long list takes several batches and many frames.
        CHECK(Act(unity, [&] { unity.ExpandScene(1); }));
        tree = unity.Tree();
        const int crowd = NodeNamed(tree, "Crowd");
        CHECK(crowd >= 0 && tree.Nodes[static_cast<std::size_t>(std::max(0, crowd))].ChildCount == 3000);
        if (crowd >= 0)
        {
            const std::uint64_t framesAtStart = unity.State().CallbackRuns;
            CHECK(Act(unity, [&] { unity.ExpandNode(crowd); }, 30000));
            tree = unity.Tree();
            const Target::UnityNode& crowdNode = tree.Nodes[static_cast<std::size_t>(crowd)];
            CHECK_MSG(unity.State().Error.empty(), unity.State().Error);
            CHECK(crowdNode.ChildrenLoaded);
            CHECK_EQ(crowdNode.Children.size(), 3000u);
            if (crowdNode.Children.size() == 3000)
            {
                CHECK_EQ(tree.Nodes[static_cast<std::size_t>(crowdNode.Children.front())].Name, std::string("Unit 0"));
                CHECK_EQ(tree.Nodes[static_cast<std::size_t>(crowdNode.Children.back())].Name, std::string("Unit 2999"));
                CHECK(tree.Nodes[static_cast<std::size_t>(crowdNode.Children[1234])].Object != 0);
            }
            CHECK(unity.State().CallbackRuns >= framesAtStart + 20);
        }

        // A GameObject in the inspector.
        std::uint64_t health = 0;
        if (const auto inspection = Inspected(unity, playerNode.Object))
        {
            CHECK_MSG(inspection->Error.empty(), inspection->Error);
            CHECK(!inspection->Unheld && !inspection->FromScan);
            CHECK(inspection->Layout && inspection->Layout->Name == "UnityEngine.GameObject" && inspection->Layout->GameObject && inspection->Layout->UnityObject);
            CHECK(inspection->GameObject.has_value());
            if (inspection->GameObject)
            {
                const Target::UnityGameObject& info = *inspection->GameObject;
                CHECK(info.Name == "Player" && info.Tag == "Player" && info.Layer == 3 && info.ActiveSelf && info.ActiveInHierarchy && info.Scene == "Main");
                CHECK(info.Parent == 0 && info.ParentName.empty());
                CHECK(info.Transform.Read && info.Transform.Object == playerNode.Transform);
                CHECK(Near(info.Transform.LocalPosition, 1.0f, 2.0f, 3.0f) && Near(info.Transform.LocalScale, 1.0f, 1.0f, 1.0f) && Near(info.Transform.Position, 1.0f, 2.0f, 3.0f));
                CHECK_EQ(info.ChildCount, 2);
                CHECK(info.Children.size() == 2 && info.Children[0].Name == "Weapon" && info.Children[0].Object == weaponNode.Object && info.Children[1].Name == "Camera");
                CHECK_EQ(info.Components.size(), 2u);
                if (info.Components.size() == 2)
                {
                    CHECK(info.Components[0].Class == "UnityEngine.Transform" && info.Components[0].Object == playerNode.Transform && !info.Components[0].HasEnabled);
                    CHECK(info.Components[1].Class == "Game.Health" && info.Components[1].HasEnabled && info.Components[1].Enabled);
                    health = info.Components[1].Object;
                }
            }
            CHECK_EQ(ValueShown(unity, *inspection, Target::MonoMemberKind::Property, "tag").Text, std::string("\"Player\""));
            CHECK_EQ(ValueShown(unity, *inspection, Target::MonoMemberKind::Property, "layer").Text, std::string("3"));
            CHECK(inspection->RoundTrips >= 2 && inspection->Calls > 10);
        }
        else
        {
            CHECK_MSG(false, "the player was not inspected");
        }
        if (const auto inspection = Inspected(unity, weaponNode.Object))
        {
            CHECK(inspection->GameObject && inspection->GameObject->Parent == playerNode.Object && inspection->GameObject->ParentName == "Player");
            CHECK(inspection->GameObject && Near(inspection->GameObject->Transform.Position, 1.5f, 2.0f, 3.0f));
        }
        CHECK(health != 0);
        if (!health)
            return;
        CheckMonoApi(engine, health);

        // A component: fields from memory, properties and methods through the
        // frame stub, reference values held so they can be opened.
        int id = 0;
        Act(unity, [&] { id = unity.Inspect(health); });
        Until([&] { const auto got = unity.Inspection(id); return got && !got->Loading; });
        std::optional<Target::UnityInspection> inspection = unity.Inspection(id);
        CHECK(inspection.has_value() && inspection->Layout != nullptr);
        if (!inspection || !inspection->Layout)
            return;
        const std::shared_ptr<const Target::MonoClassLayout> layout = inspection->Layout;
        CHECK_MSG(inspection->Error.empty(), inspection->Error);
        CHECK(layout->Name == "Game.Health" && layout->Behaviour && layout->Component && layout->UnityObject && !layout->GameObject);
        CHECK(layout->Chain.size() >= 5 && layout->Chain[1] == "UnityEngine.MonoBehaviour");
        CHECK(inspection->ObjectName == "Player" && inspection->Owner == playerNode.Object && inspection->OwnerName == "Player");
        CHECK(inspection->Enabled.has_value() && *inspection->Enabled);
        CHECK_EQ(FieldShown(unity, *layout, "hp", health).Text, std::string("100"));
        CHECK_EQ(FieldShown(unity, *layout, "regen", health).Text, std::string("1.5"));
        CHECK_EQ(FieldShown(unity, *layout, "label", health).Text, std::string("\"hero\""));
        CHECK_EQ(FieldShown(unity, *layout, "spawn", health).Text, std::string("(4.0, 5.0, 6.0)"));
        CHECK_EQ(FieldShown(unity, *layout, "mode", health).Text, std::string("Fight (1)"));
        CHECK_EQ(FieldShown(unity, *layout, "s_count", health).Text, std::string("7"));
        CHECK_EQ(FieldShown(unity, *layout, "MaxHp", health).Text, std::string("const"));
        const Target::MonoShown target = FieldShown(unity, *layout, "target", health);
        CHECK(target.Reference == enemyNode.Object && target.Text == "GameObject");
        CHECK_EQ(ValueShown(unity, *inspection, Target::MonoMemberKind::Property, "Hp").Text, std::string("100"));
        CHECK_EQ(ValueShown(unity, *inspection, Target::MonoMemberKind::Property, "Label").Text, std::string("\"hero\""));
        CHECK_EQ(ValueShown(unity, *inspection, Target::MonoMemberKind::Property, "Target").Reference, enemyNode.Object);
        CHECK_EQ(ValueShown(unity, *inspection, Target::MonoMemberKind::Property, "enabled").Text, std::string("true"));
        CHECK_EQ(ValueShown(unity, *inspection, Target::MonoMemberKind::Property, "name").Text, std::string("\"Player\""));
        CHECK_EQ(ValueShown(unity, *inspection, Target::MonoMemberKind::Property, "gameObject").Reference, playerNode.Object);
        const std::string broken = ValueShown(unity, *inspection, Target::MonoMemberKind::Property, "Broken").Text;
        CHECK_MSG(broken.find("System.InvalidOperationException") != std::string::npos, broken);
        const int tryRead = MemberNamed(*layout, Target::MonoMemberKind::Method, "TryRead");
        CHECK(tryRead >= 0 && layout->Members[static_cast<std::size_t>(tryRead)].Params.size() == 1 &&
              layout->Members[static_cast<std::size_t>(tryRead)].Params[0].Code == Target::MonoTypeCode::ByRef);
        const int heal = MemberNamed(*layout, Target::MonoMemberKind::Method, "Heal");
        CHECK(heal >= 0 && Target::UnityExplorer::Signature(layout->Members[static_cast<std::size_t>(std::max(0, heal))]) == "(int amount)");
        CHECK(MemberNamed(*layout, Target::MonoMemberKind::Method, "get_Hp") < 0);

        const auto refreshed = [&]
            {
                Until([&] { const auto got = unity.Inspection(id); return got && !got->Loading; });
                inspection = unity.Inspection(id);
                return inspection.has_value();
            };
        const auto setMember = [&](Target::MonoMemberKind kind, const char* name, const std::string& text)
            {
                const int index = MemberNamed(*layout, kind, name);
                CHECK_MSG(index >= 0, name);
                Act(unity, [&] { unity.SetMember(id, index, text); });
                refreshed();
            };
        const auto invoke = [&](const char* name, std::vector<std::string> arguments)
            {
                const int index = MemberNamed(*layout, Target::MonoMemberKind::Method, name);
                CHECK_MSG(index >= 0, name);
                Act(unity, [&] { unity.InvokeMethod(id, index, std::move(arguments)); });
                refreshed();
                Target::MonoReadValue value;
                if (inspection)
                {
                    if (const auto found = inspection->Values.find(index); found != inspection->Values.end())
                        value = found->second;
                }
                return index >= 0 ? std::make_pair(unity.Shown(layout->Members[static_cast<std::size_t>(index)], value), value) : std::make_pair(Target::MonoShown{}, value);
            };
        CheckNullable(unity, health, false);
        CheckNullableNotKept(unity, process, engine.Evaluate(stem + ".g_il2cppNullableHold").value_or(0), health);
        setMember(Target::MonoMemberKind::Field, "hp", "250");
        CHECK_EQ(FieldShown(unity, *layout, "hp", health).Text, std::string("250"));
        setMember(Target::MonoMemberKind::Property, "Hp", "300");
        CHECK_MSG(unity.State().Error.empty(), unity.State().Error);
        CHECK_EQ(FieldShown(unity, *layout, "hp", health).Text, std::string("300"));
        setMember(Target::MonoMemberKind::Field, "label", "\"boss\"");
        CHECK_MSG(unity.State().Error.empty(), unity.State().Error);
        CHECK_EQ(FieldShown(unity, *layout, "label", health).Text, std::string("\"boss\""));
        setMember(Target::MonoMemberKind::Property, "Label", "\"chief\"");
        CHECK_EQ(FieldShown(unity, *layout, "label", health).Text, std::string("\"chief\""));
        setMember(Target::MonoMemberKind::Field, "target", Hex(playerNode.Object));
        CHECK_MSG(unity.State().Error.empty(), unity.State().Error);
        CHECK_EQ(FieldShown(unity, *layout, "target", health).Reference, playerNode.Object);
        setMember(Target::MonoMemberKind::Field, "target", Hex(health));
        CHECK_MSG(unity.State().Error.find("not a UnityEngine.GameObject") != std::string::npos, unity.State().Error);
        CHECK_EQ(FieldShown(unity, *layout, "target", health).Reference, playerNode.Object);
        setMember(Target::MonoMemberKind::Property, "Target", Hex(enemyNode.Object));
        CHECK_EQ(FieldShown(unity, *layout, "target", health).Reference, enemyNode.Object);
        setMember(Target::MonoMemberKind::Field, "target", "null");
        CHECK(FieldShown(unity, *layout, "target", health).Null);
        CHECK_MSG(unity.State().Error.empty(), "the message of an edit that failed is still shown after two that did not: " + unity.State().Error);

        CHECK_EQ(invoke("Heal", { "5" }).first.Text, std::string("305"));
        CHECK_EQ(FieldShown(unity, *layout, "hp", health).Text, std::string("305"));
        CHECK_EQ(invoke("Describe", { "x" }).first.Text, std::string("\"x:chief\""));
        CHECK_EQ(invoke("Count", {}).first.Text, std::string("7"));
        const std::string exploded = invoke("Explode", {}).second.Error;
        CHECK_MSG(exploded.find("System.InvalidOperationException") != std::string::npos, exploded);
        const std::string byRef = invoke("TryRead", { "1" }).second.Error;
        CHECK_MSG(byRef.find("ref or out") != std::string::npos, byRef);

        // Edits through Unity's own methods.
        Act(unity, [&] { unity.SetEnabled(health, false, id); });
        refreshed();
        CHECK(inspection && inspection->Enabled.has_value() && !*inspection->Enabled);
        Act(unity, [&] { unity.SetActive(enemiesNode.Object, true, 0); });
        CHECK(unity.Tree().Nodes[static_cast<std::size_t>(enemies)].Active);
        if (const auto enemy = Inspected(unity, enemyNode.Object))
        {
            CHECK(!enemy->Unheld);
            CHECK(enemy->GameObject && enemy->GameObject->Name == "Enemy A" && enemy->GameObject->ActiveInHierarchy);
        }
        Act(unity, [&] { unity.SetActive(enemiesNode.Object, false, 0); });
        Act(unity, [&] { unity.SetName(playerNode.Object, "Hero", 0); });
        CHECK_EQ(unity.Tree().Nodes[static_cast<std::size_t>(player)].Name, std::string("Hero"));
        const float moved[3] = { 7.0f, 8.0f, 9.0f };
        Act(unity, [&] { unity.SetVector(playerNode.Transform, 0, moved, 0); });
        if (const auto again = Inspected(unity, playerNode.Object))
            CHECK(again->GameObject && again->GameObject->Name == "Hero" && Near(again->GameObject->Transform.LocalPosition, 7.0f, 8.0f, 9.0f));
        Act(unity, [&] { unity.SetRunInBackground(true); });
        status = unity.State();
        CHECK(status.RunInBackground.has_value() && *status.RunInBackground && status.ChangedRunInBackground);
        CHECK_EQ(counter("g_il2cppRunInBackground"), 1);

        // The search: Unity objects through Unity, other classes by their
        // class pointer in memory.
        const auto search = [&](const std::string& klass, const std::string& filter, bool hidden)
            {
                unity.Search({ klass, filter, hidden });
                Until([&] { return unity.SearchResult().Done; }, 15000);
                return unity.SearchResult();
            };
        Target::UnitySearchResult found = search("UnityEngine.Transform", "", false);
        CHECK_MSG(found.Error.empty(), found.Error);
        CHECK(found.Total == 3009 && found.Hits.size() == 3009 && !found.HeapScan);
        CHECK(std::all_of(found.Hits.begin(), found.Hits.end(), [](const Target::UnityHit& hit) { return hit.Class == "UnityEngine.Transform" && hit.Object != 0; }));
        CHECK_EQ(counter("g_il2cppFinder"), 1);
        found = search("Transform", "", true);
        CHECK_EQ(found.Hits.size(), 3012u);
        CHECK_EQ(counter("g_il2cppFinder"), 12);
        found = search("UnityEngine.Transform", "enemy", true);
        CHECK(found.Total == 3012 && found.Hits.size() == 2);
        found = search("Game.Health", "", false);
        CHECK(found.Hits.size() == 1 && found.Hits[0].Object == health && found.Hits[0].Name == "Hero");
        found = search("System.Type", "", false);
        CHECK_MSG(found.Error.empty(), found.Error);
        CHECK(found.HeapScan && found.Total >= 2 && !found.Hits.empty());

        // Nothing ran off the game's main thread, every GC handle was a real
        // one, and Shutdown gives all of them back, sets runInBackground
        // back and takes the stub off the method again.
        CHECK_EQ(counter("g_il2cppOffThread"), 0);
        CHECK_EQ(counter("g_il2cppHandleErrors"), 0);
        CHECK(counter("g_il2cppHandlesLive") > 10);
        CHECK(counter("g_il2cppInvokes") > 100);

        // A game whose main thread stops coming by: the request can be
        // stopped, nothing of it runs later, and the next one works again.
        pause(1);
        const std::int32_t invokesPaused = counter("g_il2cppInvokes");
        unity.ExpandNode(camera);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        CHECK(unity.State().Busy);
        unity.Cancel();
        CHECK(Until([&] { return !unity.State().Busy; }, 5000));
        CHECK_MSG(unity.State().Error.find("cancelled") != std::string::npos, unity.State().Error);
        CHECK(!unity.Tree().Nodes[static_cast<std::size_t>(camera)].ChildrenLoaded);
        pause(0);
        CHECK_EQ(counter("g_il2cppInvokes"), invokesPaused);
        CHECK(Act(unity, [&] { unity.ExpandNode(camera); }));
        CHECK(unity.Tree().Nodes[static_cast<std::size_t>(camera)].ChildrenLoaded);
        CHECK(counter("g_il2cppInvokes") > invokesPaused);

        // The window asks again for what Stop ended while the old request is still on its way out: the new one waits, and the old one may not say otherwise.
        CHECK(Act(unity, [&] { unity.ReadScenes(); }));
        CHECK(Act(unity, [&] { unity.ExpandScene(0); }));
        {
            const int node = std::max(0, NodeNamed(unity.Tree(), "Enemies"));
            bool scene = false;
            bool object = false;
            const auto ended = unity.RunForScript("A request that Stop ended", [&]
                {
                    unity.Cancel();
                    unity.ExpandScene(1);
                    (unity.*Private(ExpandSceneTag{}))(1);
                    scene = unity.Tree().Scenes[1].Loading;
                    unity.ExpandNode(node);
                    (unity.*Private(ExpandNodeTag{}))(node);
                    object = unity.Tree().Nodes[static_cast<std::size_t>(node)].Loading;
                    return Status::Success();
                });
            CHECK(ended->Wait(std::chrono::seconds(15)).Ok());
            CHECK_MSG(scene && object, std::string("a request that Stop ended says that nothing reads the ") + (scene ? "" : "scene ") + (object ? "" : "GameObject ") + "that was asked for again");
            CHECK(Until([&] { const Target::UnityTree now = unity.Tree(); return now.Scenes[1].RootsLoaded && now.Nodes[static_cast<std::size_t>(node)].ChildrenLoaded; }, 5000));
        }

        // A long list that Stop ends half way is read from its start the next time, and nothing of it is listed twice.
        CHECK(Act(unity, [&] { unity.ReadScenes(); }));
        CHECK(Act(unity, [&] { unity.ExpandScene(1); }));
        {
            const std::size_t list = static_cast<std::size_t>(std::max(0, NodeNamed(unity.Tree(), "Crowd")));
            const std::int32_t invokes = counter("g_il2cppInvokes");
            unity.ExpandNode(static_cast<int>(list));
            CHECK(Until([&] { return counter("g_il2cppInvokes") > invokes + 6000; }, 10000));
            unity.Cancel();
            CHECK(Until([&] { return !unity.State().Busy; }, 5000));
            CHECK_MSG(!unity.Tree().Nodes[list].ChildrenLoaded, "the list was complete before Stop, so this shows nothing");
            CHECK(Act(unity, [&] { unity.ExpandNode(static_cast<int>(list)); }));
            const Target::UnityTree now = unity.Tree();
            std::set<std::uint64_t> objects;
            for (const int child : now.Nodes[list].Children)
                objects.insert(now.Nodes[static_cast<std::size_t>(child)].Object);
            CHECK_MSG(objects.size() == 3000 && now.Nodes[list].Children.size() == objects.size(),
                std::to_string(now.Nodes[list].Children.size()) + " children listed after Stop, " + std::to_string(objects.size()) + " different objects");
        }

        // Stop and a new search drop what waits in the queue. Nothing of it may stay "loading": it is read when it is asked for again.
        CHECK(Act(unity, [&] { unity.ReadScenes(); }));
        CHECK(Act(unity, [&] { unity.ExpandScene(0); }));
        {
            const std::size_t node = static_cast<std::size_t>(std::max(0, NodeNamed(unity.Tree(), "Hero")));
            const auto details = bridge.ClassDetails("UnityEngine.FindObjectsInactive");
            const std::uint64_t unread = details ? details->Handle : 0;
            const std::uint64_t unnamed = ReadValue(process, engine.Evaluate(stem + ".g_il2cppVecs").value_or(0));
            CHECK(unread && unnamed && unity.Tree().Scenes.size() == 3);
            std::atomic<bool> running = false;
            std::atomic<bool> release = false;
            auto blocker = unity.RunForScript("A slow job", [&]
                {
                    running = true;
                    Until([&] { return release.load(); }, 5000);
                    return Status::Success();
                });
            CHECK(Until([&] { return running.load(); }, 5000));
            const auto ask = [&]
                {
                    unity.Refresh(id, true);
                    unity.ExpandNode(static_cast<int>(node));
                    unity.ExpandScene(1);
                };
            const bool layoutWaits = unity.CachedLayout(unread) == nullptr;
            const bool nameWaits = unity.ClassName(unnamed).empty();
            CHECK_MSG(layoutWaits && nameWaits, "the class was read before, so this shows nothing");
            ask();
            const int other = NodeNamed(unity.Tree(), "UI");
            CHECK(other >= 0);
            const int opened = unity.Inspect(unity.Tree().Nodes[static_cast<std::size_t>(std::max(0, other))].Object);
            unity.Search({ "Game.Health", "", false });
            unity.Cancel();
            CHECK_MSG(!unity.SearchResult().Running, "a search that Stop took out of the queue runs for good");
            const std::uint64_t before = unity.Inspection(id)->Generation;
            release = true;
            CHECK(blocker->Wait(std::chrono::seconds(15)).Ok());
            ask();
            unity.Refresh(opened, true);
            CHECK_MSG(Until([&] { const auto got = unity.Inspection(id); return !got->Loading && got->Generation > before; }, 5000), "an inspector never refreshes again after Stop");
            CHECK_MSG(Until([&] { return unity.Tree().Nodes[node].ChildrenLoaded; }, 3000), "a GameObject never opens again after Stop");
            CHECK_MSG(Until([&] { return unity.Tree().Scenes[1].RootsLoaded; }, 3000), "a scene never opens again after Stop");
            CHECK_MSG(Until([&] { return unity.CachedLayout(unread) != nullptr; }, 3000), "a class is never read again after Stop");
            CHECK_MSG(Until([&] { return !unity.ClassName(unnamed).empty(); }, 3000), "a class name is never read again after Stop");

            // A read that Stop did not end in time is still there when the window asks for the same one again.
            const std::size_t nodes = unity.Tree().Nodes.size();
            const auto twice = unity.RunForScript("Reading twice", [&]
                {
                    (unity.*Private(ExpandNodeTag{}))(static_cast<int>(node));
                    (unity.*Private(ExpandSceneTag{}))(1);
                    return Status::Success();
                });
            CHECK(twice->Wait(std::chrono::seconds(15)).Ok());
            CHECK_MSG(unity.Tree().Nodes.size() == nodes, "a scene and a GameObject that were read already list " + std::to_string(unity.Tree().Nodes.size() - nodes) + " objects twice");

            // An inspector whose first read Stop dropped holds its object like any other, also once the tree lets go of it.
            CHECK(Until([&] { return !unity.Inspection(opened)->Loading; }, 5000) && unity.Inspection(opened)->RoundTrips > 0);
            CHECK(Act(unity, [&] { unity.ReadScenes(); }));
            unity.Refresh(opened, true);
            CHECK_MSG(Until([&] { return !unity.Inspection(opened)->Loading; }, 5000) && unity.Inspection(opened)->RoundTrips > 0,
                "an inspector opened before Stop no longer reads its object once the scenes are read again");
        }

        // manifold.unity, after the window let go of its tree and search, so
        // that the script holds objects of its own.
        CHECK(Act(unity, [&] { unity.ReadScenes(); }));
        unity.Search({ "Game.Health", "", false });
        Until([&] { return unity.SearchResult().Done; }, 15000);
        CheckUnityApi(engine, unity, playerNode.Object, health, counter);
        if (const auto kept = Inspected(unity, health))
            CHECK_MSG(!kept->Unheld && kept->Error.empty(), "the window's component after a script's release: " + kept->Error);
        CHECK_EQ(counter("g_il2cppOffThread"), 0);
        engine.Managed().Stop();
        CHECK_EQ(counter("g_il2cppHandlesLive"), 0);
        CHECK_EQ(counter("g_il2cppHandleErrors"), 0);
        CHECK_EQ(counter("g_il2cppRunInBackground"), 0);
        CHECK_EQ(ReadValue(process, hookSlot), hookCode);
        const std::int32_t framesAfter = counter(frameCounter);
        CHECK(Until([&] { return counter(frameCounter) > framesAfter + 3; }, 3000));

        // A second session in the same game works like the first.
        const Status again = engine.Managed().Ensure();
        CHECK_MSG(again.Ok(), again.Text);
        if (!again)
            return;
        Target::UnityExplorer& second = engine.Mono().Unity();
        second.SetEnabled(true);
        CHECK(Act(second, [&] { second.ReadScenes(); }));
        CHECK_MSG(second.State().Error.empty(), second.State().Error);
        CHECK(second.State().Hooked && second.Tree().Scenes.size() == 3);
        CHECK(Act(second, [&] { second.ExpandScene(0); }));
        CHECK(NodeNamed(second.Tree(), "Hero") >= 0);
        engine.Managed().Stop();
        CHECK_EQ(counter("g_il2cppHandlesLive"), 0);
        CHECK_EQ(counter("g_il2cppOffThread"), 0);
        CHECK_EQ(ReadValue(process, hookSlot), hookCode);
    }

    void CheckIl2Cpp(Engine& engine)
    {
        const Target::Process& process = *engine.Process();
        const std::string module = process.Name();
        const std::string stem = std::filesystem::path(module).stem().string();
        const auto main = process.MainModule();
        CHECK(main.has_value());
        if (!main)
            return;
        const auto inModule = [&](std::uint64_t address) { return address >= main->Base && address < main->Base + main->Size; };
        const std::uint64_t player = engine.Evaluate(stem + ".g_il2cppPlayer").value_or(0);
        CHECK(player != 0);

        // The drain stub on its own: one call walks a whole iterator, with the
        // 8 bytes at an offset of each item or a peek function next to it.
        {
            Target::RemoteCall call;
            const Status started = call.Start(engine.Process());
            CHECK_MSG(started.Ok(), started.Text);
            const std::uint64_t methods = process.FindExport(module, "il2cpp_class_get_methods");
            const std::uint64_t fields = process.FindExport(module, "il2cpp_class_get_fields");
            const std::uint64_t pointer = process.FindExport(module, "fake_method_pointer");
            const std::uint64_t klass = ReadValue(process, player);
            std::vector<Target::RemoteCall::DrainItem> byOffset;
            std::vector<Target::RemoteCall::DrainItem> byFunction;
            std::vector<Target::RemoteCall::DrainItem> plain;
            CHECK(started && call.Drain(methods, klass, byOffset, 0).Ok());
            CHECK(started && call.Drain(methods, klass, byFunction, Target::RemoteCall::kNoPeek, pointer).Ok());
            CHECK(started && call.Drain(fields, klass, plain).Ok());
            CHECK_EQ(byOffset.size(), 4u);
            CHECK_EQ(byFunction.size(), 4u);
            for (std::size_t i = 0; i < std::min(byOffset.size(), byFunction.size()); ++i)
            {
                CHECK(byOffset[i].Item == byFunction[i].Item);
                CHECK(byOffset[i].Peek != 0 && byOffset[i].Peek == byFunction[i].Peek && inModule(byOffset[i].Peek));
                CHECK_EQ(ReadValue(process, byOffset[i].Item), byOffset[i].Peek);
            }
            CHECK_EQ(plain.size(), 4u);
            CHECK(std::all_of(plain.begin(), plain.end(), [](const Target::RemoteCall::DrainItem& item) { return item.Item != 0 && item.Peek == 0; }));
            std::vector<Target::RemoteCall::DrainItem> limited;
            CHECK(started && call.Drain(methods, klass, limited, 0, 0, 2).Ok());
            CHECK_EQ(limited.size(), 2u);

            // Windows stores the request for a call twice, see the control block: here the second store comes after the call has run.
            const std::uint64_t iterator = call.Scratch(8);
            const std::uint64_t control = call.*Private(ControlTag{});
            const std::uint64_t again = 1;
            std::uint64_t first = 0;
            std::uint64_t second = 0;
            CHECK(started && iterator && call.Call(methods, klass, iterator, first).Ok());
            CHECK(process.Write(control, &again, sizeof(again)).Ok());
            CHECK(Until([&] { return ReadValue(process, control) == 0; }, 3000));
            CHECK_MSG(ReadValue(process, control + 0x30) == first, "the result of a call asked for twice changed");
            CHECK(call.Call(methods, klass, iterator, second).Ok());
            CHECK_MSG(byOffset.size() == 4 && first == byOffset[0].Item && second == byOffset[1].Item, "a call asked for twice ran twice: the next step of the iterator skipped a method");

            // A call that runs only after its caller gave up still finds the memory it was given: the steps after it use other memory.
            call.SetTimeout(std::chrono::milliseconds(100));
            const std::uint64_t block = call.*Private(DrainBlockTag{});
            CHECK(process.Suspend());
            CHECK(!call.Drain(methods, klass, limited, 0).Ok());
            CHECK(!call.Drain(fields, klass, plain).Ok());
            CHECK(process.Resume());
            CHECK(Until([&] { return ReadValue(process, control) == 0; }, 3000));
            CHECK_MSG(byOffset.size() == 4 && ReadValue(process, block) == 4 && ReadValue(process, block + 0x38) == byOffset[0].Peek,
                "a walk that ran late used the peek offset of the walk asked for after it");
            call.ResetScratch();
            const std::uint64_t given = call.Scratch(8);
            CHECK(process.Suspend());
            CHECK(!call.Call(methods, klass, given, first).Ok());
            call.ResetScratch();
            const std::uint64_t next = call.Scratch(8);
            CHECK(process.Resume());
            CHECK(Until([&] { return ReadValue(process, control) == 0; }, 3000));
            CHECK(given && ReadValue(process, given) != 0);
            CHECK_MSG(next && ReadValue(process, next) == 0, "a call that ran late wrote into scratch memory handed out after it");
            call.SetTimeout(std::chrono::milliseconds(5000));
            CHECK(call.Drain(fields, klass, plain).Ok());
            CHECK_EQ(plain.size(), 4u);
            // The target had no memory left for a new scratch arena.
            call.*Private(ScratchTag{}) = 0;
            CHECK_MSG(!call.Call(methods, klass, call.Scratch(8), first).Ok(), "a call without a scratch arena went out with address 0");
            call.Stop();
        }

        const std::int32_t detachedBefore = ReadInt(process, engine.Evaluate(stem + ".g_il2cppDetached").value_or(0));
        const Status loaded = engine.Managed().Ensure();
        CHECK_MSG(loaded.Ok(), loaded.Text);
        if (!loaded)
            return;
        Target::MonoBridge& bridge = engine.Mono();
        CHECK(bridge.IsIl2Cpp());
        CHECK(bridge.Runtime() == Target::ManagedRuntime::Il2Cpp);
        CHECK_EQ(bridge.Module(), module);
        CHECK(ReadInt(process, engine.Evaluate(stem + ".g_il2cppAttached").value_or(0)) >= 1);

        // Classes: "<Module>" is left out, image names lose their ".dll".
        const std::vector<Target::MonoClass> classes = bridge.Classes();
        CHECK_EQ(classes.size(), 5u);
        const auto found = std::find_if(classes.begin(), classes.end(), [](const Target::MonoClass& c) { return c.FullName() == "Game.Player"; });
        CHECK(found != classes.end());
        if (found != classes.end())
            CHECK_EQ(found->Image, std::string("Assembly-CSharp"));
        CHECK(std::none_of(classes.begin(), classes.end(), [](const Target::MonoClass& c) { return c.Name == "<Module>"; }));

        // Members: parents, parameter counts, overloads, code addresses
        // (MethodInfo::methodPointer at offset 0), instance fields only.
        std::uint64_t take = 0;
        std::uint64_t getter = 0;
        if (const auto details = bridge.ClassDetails("Game.Player"))
        {
            CHECK_EQ(details->Parent, std::string("Game.Actor"));
            CHECK(!details->Generic);
            CHECK_EQ(details->Methods.size(), 4u);
            const Target::MonoMethod* takeDamage = Method(*details, "TakeDamage", 1);
            const Target::MonoMethod* heal = Method(*details, "Heal", 1);
            const Target::MonoMethod* healMore = Method(*details, "Heal", 2);
            const Target::MonoMethod* health = Method(*details, "get_Health", 0);
            CHECK(takeDamage && heal && healMore && health);
            if (takeDamage && heal && healMore && health)
            {
                take = takeDamage->Address;
                getter = health->Address;
                CHECK(inModule(take) && inModule(heal->Address) && inModule(healMore->Address) && inModule(getter));
                CHECK(heal->Address != healMore->Address);
                CHECK_EQ(ReadValue(process, takeDamage->Handle), take);
            }
            CHECK_EQ(details->Fields.size(), 3u);
            if (details->Fields.size() == 3)
            {
                CHECK(details->Fields[0].Name == "health" && details->Fields[0].Offset == 0x18 && details->Fields[0].TypeCode == 0x08);
                CHECK(details->Fields[1].Name == "ammo" && details->Fields[1].Offset == 0x1C && details->Fields[1].TypeCode == 0x08);
                CHECK(details->Fields[2].Name == "speed" && details->Fields[2].Offset == 0x20 && details->Fields[2].TypeCode == 0x0C);
            }
        }
        else
        {
            CHECK_MSG(false, "Game.Player has no details");
        }
        if (const auto list = bridge.ClassDetails("List`1"))
        {
            CHECK(list->Generic);
            CHECK(list->Fields.empty());
            CHECK_EQ(list->Parent, std::string("System.Object"));
            const Target::MonoMethod* add = Method(*list, "Add", 1);
            CHECK(add && add->Address == 0);
        }
        else
        {
            CHECK_MSG(false, "List`1 has no details");
        }
        if (const auto manager = bridge.ClassDetails("GameManager"))
        {
            const Target::MonoMethod* level = Method(*manager, "get_Level", 0);
            CHECK(level && level->Address == getter && getter != 0);
            const Target::MonoMethod* onEvent = Method(*manager, "OnEvent", 1);
            CHECK(onEvent && onEvent->Address == 0);
        }
        const std::vector<std::string> names = bridge.MethodsOf("Player");
        CHECK(names.size() == 4 && names[0] == "TakeDamage" && names[1] == "Heal" && names[3] == "get_Health");
        const std::vector<Target::MonoField> inherited = bridge.InstanceFieldsOf("Game.Player");
        CHECK_EQ(inherited.size(), 4u);
        CHECK(inherited.size() == 4 && inherited[0].Name == "health" && inherited[3].Name == "id" && inherited[3].Offset == 0x10);
        CHECK_EQ(bridge.InstanceFieldsOf("Game.Actor").size(), 1u);
        CHECK(bridge.InstanceFieldsOf("Nope").empty());
        CHECK(bridge.FieldOffset("Player", "ammo") == 0x1C);
        CHECK(bridge.FieldOffset("Game.Player", "speed") == 0x20);
        CHECK(!bridge.FieldOffset("Player", "s_count").has_value());

        // A class whose lists could not be read is read again, not kept without members. Here the target had no memory
        // left for a new block after a list that ran late, so only the lists fail.
        {
            const std::uint64_t klass = ReadValue(process, player);
            std::uint64_t& block = (bridge.*Private(CallTag{})).*Private(DrainBlockTag{});
            const std::uint64_t kept = std::exchange(block, 0);
            CHECK(bridge.LayoutOf(klass)->Members.empty());
            block = kept;
            const auto layout = bridge.LayoutOf(klass);
            CHECK_MSG(MemberNamed(*layout, Target::MonoMemberKind::Field, "health") >= 0,
                "a class whose lists could not be read is kept with " + std::to_string(layout->Members.size()) + " members");
        }

        // Name -> address, also with the image in front, and in expressions
        // where the dash of Assembly-CSharp is part of the name.
        CHECK(take != 0 && bridge.AddressOf("Player:TakeDamage") == take);
        CHECK(take != 0 && bridge.AddressOf("Assembly-CSharp:Player:TakeDamage") == take);
        CHECK(take != 0 && bridge.AddressOf("Assembly-CSharp.dll:Game.Player:TakeDamage") == take);
        CHECK(!bridge.AddressOf("mscorlib:Player:TakeDamage").has_value());
        CHECK(!bridge.AddressOf("GameManager:OnEvent").has_value());
        CHECK(!bridge.AddressOf("Nope:Missing").has_value());
        Status error;
        CHECK_MSG(engine.Evaluate("Player:TakeDamage", &error) == take, error.Text);
        CHECK_MSG(engine.Evaluate("Assembly-CSharp:Player:TakeDamage", &error) == take, error.Text);
        CHECK_MSG(engine.Evaluate("Assembly-CSharp:Game.Player:TakeDamage+4", &error) == take + 4, error.Text);
        CHECK_MSG(engine.Evaluate("\"Assembly-CSharp:Player:TakeDamage\"+4", &error) == take + 4, error.Text);
        CHECK(engine.Evaluate(stem + ".exe+10-4") == main->Base + 0xC);

        // Address -> name, from the sorted table of method code, both in the
        // bridge and through the symbol provider (it beats a nearby export).
        if (take)
        {
            const auto atStart = bridge.MethodNameAt(take);
            CHECK_MSG(atStart && *atStart == "Game.Player:TakeDamage", atStart ? *atStart : "nil");
            const auto inside = bridge.MethodNameAt(take + 1);
            CHECK_MSG(inside && *inside == "Game.Player:TakeDamage", inside ? *inside : "nil");
            CHECK(bridge.MethodStartNameAt(take) == std::optional<std::string>("Game.Player:TakeDamage"));
            CHECK(!bridge.MethodStartNameAt(take + 1).has_value());
            const auto range = bridge.MethodRange(take + 1);
            CHECK(range && range->first == take && range->second > take + 1);
            CHECK_EQ(engine.Describe(take), std::string("Game.Player:TakeDamage"));
            CHECK_EQ(engine.Describe(take + 1), std::string("Game.Player:TakeDamage+1"));
            CHECK_EQ(bridge.MethodsSharingCode(take), 1u);
        }
        if (getter)
        {
            CHECK_EQ(bridge.MethodsSharingCode(getter), 2u);
            const auto shared = bridge.MethodNameAt(getter);
            CHECK_MSG(shared && *shared == "Game.Player:get_Health", shared ? *shared : "nil");
        }
        CHECK(!bridge.MethodNameAt(0).has_value());
        CHECK(!bridge.MethodNameAt(main->Base).has_value());
        CHECK(!bridge.MethodNameAt(main->Base + main->Size + 0x1000).has_value());
        const std::uint64_t domainGet = process.FindExport(module, "il2cpp_domain_get");
        CHECK_EQ(engine.Describe(domainGet), stem + ".il2cpp_domain_get");

        // Structure Dissect's lookups: the object points straight at its
        // class; a generic instance no image lists is named by its shape;
        // anything else is left alone.
        if (player)
        {
            CHECK(bridge.ClassNameAt(player) == std::optional<std::string>("Game.Player"));
            const auto inside = bridge.ClassAt(player + 0x18);
            CHECK_MSG(inside && inside->Base == player && inside->Name == "Game.Player", inside ? inside->Name + " at " + Hex(inside->Base) : "nil");
            CHECK(!bridge.ClassAt(player + 0x100000).has_value());
            CHECK(!bridge.ClassNameAt(player + 8).has_value());
        }
        const std::size_t before = bridge.ClassCount();
        const std::uint64_t list = engine.Evaluate(stem + ".g_il2cppList").value_or(0);
        const auto listName = bridge.ClassNameAt(list);
        CHECK_MSG(listName && *listName == "System.Collections.Generic.List<System.Int32>", listName ? *listName : "nil");
        CHECK_EQ(bridge.ClassCount(), before + 1);
        // The open definition keeps its name and has no offsets; the object's
        // own class (found by its pointer, not its name) has them.
        CHECK(bridge.FieldsOf("System.Collections.Generic.List`1").empty());
        const std::vector<Target::MonoField> listFields = bridge.InstanceFieldsAt(list);
        CHECK_EQ(listFields.size(), 3u);
        if (listFields.size() == 3)
        {
            CHECK(listFields[0].Name == "_items" && listFields[0].Offset == 0x10);
            CHECK(listFields[1].Name == "_size" && listFields[1].Offset == 0x18 && listFields[1].TypeCode == 0x08);
        }
        CHECK(!bridge.ArrayAt(list).has_value());
        if (player)
        {
            CHECK(!bridge.ArrayAt(player).has_value());
            CHECK_EQ(bridge.InstanceFieldsAt(player).size(), 4u);  // health, ammo, speed + Actor.id
        }

        // Arrays, as Structure Dissect lays them out: header, then [0], [1], ...
        const int pointerSize = process.PointerSize();
        const auto ints = bridge.ArrayAt(engine.Evaluate(stem + ".g_il2cppInts").value_or(0));
        CHECK(ints.has_value());
        if (ints)
        {
            CHECK_EQ(ints->Length, 3u);
            CHECK_EQ(ints->ElementSize, 4);
            CHECK_EQ(ints->DataOffset, 4 * pointerSize);
            CHECK_EQ(ints->Element.TypeCode, 0x08);
            CHECK_MSG(Table::ManagedArrayName(*ints) == "System.Int32[3]", Table::ManagedArrayName(*ints));
            Table::StructDefinition layout;
            Table::FillFromManaged(layout, Table::ManagedArrayFields(*ints, pointerSize, 1024), 0, {}, pointerSize);
            CHECK_EQ(layout.Fields.size(), 5u);
            if (layout.Fields.size() == 5)
            {
                CHECK(layout.Fields[0].Name == "bounds" && layout.Fields[0].Type == Scan::ValueType::Pointer && layout.Fields[0].Size == pointerSize);
                CHECK(layout.Fields[1].Name == "max_length" && layout.Fields[1].Offset == 3 * pointerSize);
                CHECK(layout.Fields[3].Name == "[1]" && layout.Fields[3].Offset == 4 * pointerSize + 4 && layout.Fields[3].Type == Scan::ValueType::FourBytes);
            }
            CHECK_EQ(Table::ManagedArrayFields(*ints, pointerSize, 2).size(), 4u);
        }
        const auto players = bridge.ArrayAt(engine.Evaluate(stem + ".g_il2cppPlayers").value_or(0));
        CHECK(players && players->Length == 2 && players->ElementSize == pointerSize && players->Element.TypeCode == 0x12);
        const auto vecs = bridge.ArrayAt(engine.Evaluate(stem + ".g_il2cppVecs").value_or(0));
        CHECK(vecs.has_value());
        if (vecs)
        {
            CHECK_EQ(vecs->ElementSize, 8);
            CHECK_MSG(vecs->Element.TypeName == "Game.Vec2" && vecs->Element.ValueSize == 8, vecs->Element.TypeName);
            const std::vector<Target::MonoField> elements = Table::ManagedArrayFields(*vecs, pointerSize, 1024);
            Table::ManagedLayouts nested;
            Table::CollectManagedLayouts(bridge, elements, nested);
            const auto vec = nested.find("Game.Vec2");
            CHECK(vec != nested.end() && vec->second.size() == 2);
            Table::StructDefinition layout;
            Table::FillFromManaged(layout, elements, 0, nested, pointerSize);
            CHECK(layout.Fields.size() == 4 && layout.Fields[3].Name == "[1]" && layout.Fields[3].ChildStructure == "Game.Vec2" && layout.Fields[3].Size == 8);
        }
        // IntPtr holds a native pointer (UnityEngine.Object.m_CachedPtr).
        {
            int size = 0;
            Table::FieldDisplay display = Table::FieldDisplay::Unsigned;
            // ∑ Pointer sized in a 32-bit game too: Terraria's dissect read two neighbouring references as one 8-byte value.
            CHECK(Table::ManagedFieldType(0x18, pointerSize, size, display) == Scan::ValueType::Pointer && size == pointerSize);
            CHECK(Table::ManagedFieldType(0x12, 4, size, display) == Scan::ValueType::Pointer && size == 4);
            CHECK(Table::ManagedFieldType(0x12, 8, size, display) == Scan::ValueType::Pointer && size == 8);
        }
        CHECK(!bridge.ClassNameAt(engine.Evaluate(stem + ".g_il2cppWild").value_or(0)).has_value());
        CHECK(!bridge.ClassNameAt(engine.Evaluate(stem + ".g_il2cppNotClass").value_or(0)).has_value());
        CHECK(!bridge.ClassNameAt(engine.Evaluate(stem + ".g_il2cppStray").value_or(0)).has_value());

        // This target has no Unity classes, so the explorer finds no
        // per-frame method to sit on and says so; nothing stays in the game.
        Target::UnityExplorer& unity = bridge.Unity();
        unity.SetEnabled(true);
        Act(unity, [&] { unity.ReadScenes(); });
        CHECK_MSG(unity.State().Error.find("per-frame Unity methods") != std::string::npos, unity.State().Error);
        CHECK(!unity.State().Hooked);
        CHECK(!unity.Tree().Read);
        unity.SetEnabled(false);

        // The mono_* Lua functions serve IL2CPP too, as in Cheat Engine.
        std::string luaResult;
        const Status lua = engine.Lua().RunWithResult(
            "local methods = mono_class_getMethods('Actor') "
            "return tostring(mono_isPresent()) .. ',' .. tostring(mono_isIl2Cpp()) .. ',' .. tostring(#mono_enumClasses()) .. ',' .. "
            "tostring(#mono_class_getMethods('Game.Player')) .. ',' .. tostring(methods and #methods) .. ',' .. "
            "string.format('%X', mono_getAddress('Player', 'TakeDamage') or 0) .. ',' .. tostring(mono_class_getFieldOffset('Game.Player', 'speed')) .. ',' .. "
            "string.format('%X', getAddress('Assembly-CSharp:Player:TakeDamage'))",
            "il2cpp lua", luaResult);
        CHECK_MSG(lua.Ok(), lua.Text);
        if (lua && take)
            CHECK_EQ(luaResult, "true,true," + std::to_string(bridge.ClassCount()) + ",4,0," + Hex(take) + ",32," + Hex(take));

        // Loading in the background, a reload (which drops classes found only
        // by their shape) and Shutdown, which takes the worker off IL2CPP's
        // thread list.
        engine.Managed().Stop();
        CHECK(!engine.MonoPresent());
        CHECK(!bridge.IsIl2Cpp());
        CHECK_EQ(ReadInt(process, engine.Evaluate(stem + ".g_il2cppDetached").value_or(0)), detachedBefore + 1);
        CHECK(!engine.Evaluate("Player:TakeDamage").has_value());
        engine.Managed().Load(true);
        CHECK(engine.Managed().Loading());
        SettleMono(engine, 5000);
        CHECK(!engine.Managed().Loading());
        CHECK(engine.MonoPresent() && bridge.IsIl2Cpp());
        CHECK_EQ(bridge.ClassCount(), 5u);
        CHECK(take != 0 && engine.Evaluate("Player:TakeDamage") == take);
        bridge.ClassNameAt(list);
        const std::uint64_t generation = bridge.Generation();
        engine.Managed().Reload(true);
        SettleMono(engine, 5000);
        CHECK(bridge.Generation() != generation);
        CHECK_EQ(bridge.ClassCount(), 5u);
        CHECK(take != 0 && bridge.MethodNameAt(take) == std::optional<std::string>("Game.Player:TakeDamage"));
        engine.Managed().Reload(true);
        SettleMono(engine, 5000);
        CheckFrozenWorker(engine, "Game.Player", 4, 3);
        engine.Managed().Reload(true);
        SettleMono(engine, 5000);
        CheckFieldStall(engine);
        CheckMethodStall(engine);
        engine.Managed().Stop();
    }

    namespace
    {
        void CheckFrameStub()
        {
            for (const bool is64 : { true, false })
            {
                std::vector<std::uint64_t> labels;
                const Result<std::vector<std::uint8_t>> code = Target::FrameCalls::Code(is64, 0x20000000, 0x30000000, &labels);
                CHECK_MSG(code.Ok(), code ? std::string() : code.Error().Text);
                if (!code)
                    continue;
                CHECK(code->size() > 100 && code->size() < 0x1000);
                CHECK_EQ(labels.size(), static_cast<std::size_t>(Target::FrameCalls::kHookSlots) + 5);
                CHECK(std::all_of(labels.begin(), labels.end(), [&](std::uint64_t label) { return label >= 0x20000000 && label < 0x20000000 + code->size(); }));
                CHECK(labels.size() > 1 && labels[0] == 0x20000000 && labels[1] > labels[0]);
            }
        }

        void CheckIl2CppSceneTarget(const std::filesystem::path& targetPath, bool alt)
        {
            Il2CppTarget target;
            const bool started = target.Start(targetPath, alt ? L" --il2cpp-scene --il2cpp-alt" : L" --il2cpp-scene");
            CHECK_MSG(started, "could not start " + WideToUtf8(targetPath.wstring()) + " --il2cpp --il2cpp-scene");
            if (!started)
                return;
            {
                Settings settings;
                Engine engine(settings);
                const Status opened = engine.OpenProcess(MakeProcessId(target.Info.dwProcessId));
                CHECK_MSG(opened.Ok(), opened.Text);
                if (opened)
                    CheckIl2CppScene(engine, target.Info.dwThreadId, alt);
                engine.CloseProcess();
            }
            DWORD code = 0;
            ::GetExitCodeProcess(target.Info.hProcess, &code);
            CHECK_MSG(code == STILL_ACTIVE, "the IL2CPP scene target ended with " + Hex(static_cast<std::uint32_t>(code), 8));
        }
    }

    // The text that is assembled again (the Assemble box, a template) for code that names a managed method: the assembler reads it and means
    // the same address.
    void CheckManagedReadBack(const std::filesystem::path& targetPath)
    {
        Il2CppTarget target;
        CHECK(target.Start(targetPath));
        Settings settings;
        Engine engine(settings);
        CHECK(engine.OpenProcess(MakeProcessId(target.Info.dwProcessId)).Ok() && engine.Managed().Ensure().Ok());
        const std::uint64_t take = engine.Evaluate("Player:TakeDamage").value_or(0);
        const auto main = engine.Process()->MainModule();
        CHECK(take && main);
        if (!take || !main)
            return;
        CHECK_EQ(engine.Describe(take), std::string("Game.Player:TakeDamage"));
        const bool wide = engine.Disassembler().Is64Bit();
        const std::uint64_t at = main->Base + 0x1000;
        const auto line = [&](std::vector<std::uint8_t> bytes, bool relative)
            {
                const std::uint32_t value = static_cast<std::uint32_t>(relative ? take - (at + bytes.size() + 4) : take);
                bytes.insert(bytes.end(), reinterpret_cast<const std::uint8_t*>(&value), reinterpret_cast<const std::uint8_t*>(&value) + 4);
                return bytes;
            };
        Asm::AssembleOptions options;
        options.Is64Bit = wide;
        options.Address = at;
        options.DefaultToDword = true;
        options.Resolve = [&](std::string_view name) -> Asm::SymbolValue
            {
                const auto value = engine.Symbols().Resolve(name);
                return value ? Asm::SymbolValue{ Asm::SymbolState::Known, *value } : Asm::SymbolValue{};
            };
        std::vector<std::vector<std::uint8_t>> codes = { line({ 0xE8 }, true), line(wide ? std::vector<std::uint8_t>{ 0x48, 0x8D, 0x0D } : std::vector<std::uint8_t>{ 0x8D, 0x0D }, wide) };
        if (!wide)
            codes.push_back(line({ 0xB8 }, false));
        for (const std::vector<std::uint8_t>& code : codes)
        {
            const std::string plain = engine.Disassembler().Decode(at, code.data(), code.size()).Text();
            const std::string text = engine.Disassembler().Decode(at, code.data(), code.size(), &engine.Symbols(), true).Text();
            const Asm::AssembleResult again = Asm::Assemble(text, options);
            const std::string back = again.Ok ? engine.Disassembler().Decode(at, again.Bytes.data(), again.Bytes.size()).Text() : again.Message;
            CHECK_MSG(back == plain, "\"" + text + "\" for \"" + plain + "\", assembled again: " + back);
        }
        engine.CloseProcess();
    }

    // An object looked at first while the user has paused the game: what the game was not asked then is asked once it runs.
    void CheckInspectedWhilePaused(const std::filesystem::path& targetPath)
    {
        Il2CppTarget target;
        CHECK(target.Start(targetPath, L" --il2cpp-scene"));
        Settings settings;
        Engine engine(settings);
        CHECK(engine.OpenProcess(MakeProcessId(target.Info.dwProcessId)).Ok() && engine.Managed().Ensure().Ok());
        Target::UnityExplorer& unity = engine.Mono().Unity();
        unity.SetEnabled(true);
        CHECK(Act(unity, [&] { unity.ReadScenes(); }));
        CHECK(Act(unity, [&] { unity.ExpandScene(0); }));
        const Target::UnityTree tree = unity.Tree();
        const int player = NodeNamed(tree, "Player");
        CHECK(player >= 0);
        if (player < 0)
            return;
        const std::uint64_t object = tree.Nodes[static_cast<std::size_t>(player)].Object;
        CHECK(engine.SetPaused(true).Ok());
        const int id = unity.Inspect(object);
        Until([&] { const auto got = unity.Inspection(id); return got && !got->Loading && !unity.State().Busy; }, 120000);
        CHECK(engine.SetPaused(false).Ok());
        ::Sleep(200);
        const auto inspection = Inspected(unity, object);
        CHECK(inspection && inspection->GameObject && inspection->GameObject->Components.size() > 1);
        if (inspection && inspection->GameObject && inspection->GameObject->Components.size() > 1)
            CHECK_MSG(inspection->GameObject->Components[1].Enabled, "a component that is on is shown as off after the game runs again, when it was looked at first while the user had paused the game");
        engine.CloseProcess();
    }

    void CheckIl2CppTarget(const std::filesystem::path& targetPath)
    {
        CheckInspectedWhilePaused(targetPath);
        CheckManagedReadBack(targetPath);
        CheckFrameStub();
        CheckIl2CppSceneTarget(targetPath, false);
        CheckIl2CppSceneTarget(targetPath, true);
        Il2CppTarget target;
        const bool started = target.Start(targetPath);
        CHECK_MSG(started, "could not start " + WideToUtf8(targetPath.wstring()) + " --il2cpp");
        if (!started)
            return;
        Settings settings;
        Engine engine(settings);
        const Status opened = engine.OpenProcess(MakeProcessId(target.Info.dwProcessId));
        CHECK_MSG(opened.Ok(), opened.Text);
        if (opened)
            CheckIl2Cpp(engine);
        engine.CloseProcess();
    }

    int RunIl2CppCheck(const std::vector<std::string>& arguments)
    {
        std::setvbuf(stdout, nullptr, _IONBF, 0);
        wchar_t self[MAX_PATH] = L"";
        ::GetModuleFileNameW(nullptr, self, MAX_PATH);
        const int before = Totals().Failures;
        const bool target32 = std::find(arguments.begin(), arguments.end(), "--target32") != arguments.end();
        CheckIl2CppTarget(std::filesystem::path(self).parent_path() / (target32 ? L"TestTarget32.exe" : L"TestTarget.exe"));
        const int failures = Totals().Failures - before;
        std::printf("il2cpp check: %d checks, %d failed\n", Totals().Checks, failures);
        return failures == 0 ? 0 : 1;
    }
}

namespace Manifold::Tests
{
    MANIFOLD_MODE("--il2cpp-check", &RunIl2CppCheck);
}
