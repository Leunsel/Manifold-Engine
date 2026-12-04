#include "Lua/LuaUnityArea.h"

#include "App/Engine.h"
#include "Core/MainThread.h"
#include "Lua/InputBox.h"
#include "Lua/LuaApi.h"
#include "Lua/LuaArgs.h"
#include "Lua/LuaEngine.h"
#include "Target/Mono.h"
#include "Target/UnityExplorer.h"

#include "lua.hpp"

#include <chrono>
#include <functional>
#include <memory>
#include <new>

namespace Manifold::Lua
{
    namespace
    {
        using Target::ScriptJob;
        using Target::UnityExplorer;

        constexpr const char* kPendingMeta = "manifold.unity.pending";
        // ∑ Only a backstop: every request in the job ends by the agent's own timeouts (15 s for a call, 30 s for a
        // scene list or a search), and a scene's objects take two of them.
        constexpr std::chrono::seconds kBlockingWait{ 120 };

        // The explorer when its Unity calls are allowed for the opened Mono or IL2CPP game, else the reason.
        UnityExplorer* Explorer(lua_State* state, Status& error)
        {
            Engine& engine = Owner(state);
            if (!engine.HasProcess())
            {
                error = Status::Fail(ErrorCode::NoProcess);
                return nullptr;
            }
            Target::MonoBridge& mono = engine.Mono();
            if (mono.Present() && mono.IsClr())
            {
                error = Status::Fail(ErrorCode::MonoWrongRuntime, ": this game runs .NET (use manifold.dotnet)");
                return nullptr;
            }
            if (!mono.Present())
            {
                error = Status::Fail(ErrorCode::MonoNotLoaded);
                return nullptr;
            }
            if (!mono.Unity().Enabled())
            {
                error = Status::Fail(ErrorCode::UnityNotAllowed);
                return nullptr;
            }
            return &mono.Unity();
        }

        bool Cooperative(lua_State* state)
        {
            return Owner(state).Async() && Manifold::OnMainThread() && lua_isyieldable(state) && EngineOf(state).IsCooperative(state);
        }

        struct Pending
        {
            std::shared_ptr<ScriptJob> Job;
            std::function<int(lua_State*)> Push;   // the job's results, once it ended well
        };

        int PendingGc(lua_State* state)
        {
            static_cast<Pending*>(luaL_checkudata(state, 1, kPendingMeta))->~Pending();
            return 0;
        }

        int Complete(lua_State* state, Pending& pending)
        {
            const Status status = pending.Job->Wait(std::chrono::milliseconds(0));
            if (!status)
                return PushFailure(state, status);
            return pending.Push(state);
        }

        int Resume(lua_State* state, int, lua_KContext context)
        {
            Pending& pending = *static_cast<Pending*>(lua_touserdata(state, static_cast<int>(context)));
            if (!pending.Job->Finished())
                return lua_yieldk(state, 0, context, &Resume);
            return Complete(state, pending);
        }

        // Runs the job on the explorer's job thread and returns what push gives once it ended: a cooperative
        // script yields meanwhile, other code waits.
        int Run(lua_State* state, UnityExplorer& unity, std::string task, std::function<Status()> job, std::function<int(lua_State*)> push)
        {
            void* memory = lua_newuserdatauv(state, sizeof(Pending), 0);
            Pending* pending = new (memory) Pending{ nullptr, std::move(push) };
            luaL_setmetatable(state, kPendingMeta);
            pending->Job = unity.RunForScript(std::move(task), std::move(job));
            if (Cooperative(state) && !pending->Job->Finished())
                return lua_yieldk(state, 0, lua_gettop(state), &Resume);
            pending->Job->Wait(kBlockingWait);
            return Complete(state, *pending);
        }

        void SetInteger(lua_State* state, const char* key, std::uint64_t value)
        {
            lua_pushinteger(state, static_cast<lua_Integer>(value));
            lua_setfield(state, -2, key);
        }

        void SetString(lua_State* state, const char* key, std::string_view value)
        {
            lua_pushlstring(state, value.data(), value.size());
            lua_setfield(state, -2, key);
        }

        void SetBoolean(lua_State* state, const char* key, bool value)
        {
            lua_pushboolean(state, value ? 1 : 0);
            lua_setfield(state, -2, key);
        }

        void SetVector(lua_State* state, const char* key, const float value[3])
        {
            lua_createtable(state, 0, 3);
            const char* names[] = { "x", "y", "z" };
            for (int i = 0; i < 3; ++i)
            {
                lua_pushnumber(state, static_cast<lua_Number>(value[i]));
                lua_setfield(state, -2, names[i]);
            }
            lua_setfield(state, -2, key);
        }

        int PushNodes(lua_State* state, const std::vector<Target::UnityNode>& nodes)
        {
            lua_createtable(state, static_cast<int>(nodes.size()), 0);
            lua_Integer row = 0;
            for (const Target::UnityNode& node : nodes)
            {
                lua_createtable(state, 0, 5);
                SetInteger(state, "object", node.Object);
                if (node.Transform)
                    SetInteger(state, "transform", node.Transform);
                SetString(state, "name", node.Name);
                SetBoolean(state, "active", node.Active);
                SetInteger(state, "childCount", static_cast<std::uint64_t>(node.ChildCount));
                lua_rawseti(state, -2, ++row);
            }
            return 1;
        }

        int CanWait(lua_State* state)
        {
            if (Cooperative(state) || !EngineOf(state).CallLimited())
                return 0;
            lua_pushliteral(state, "a callback has to return quickly, and Unity calls wait for the game's next frames; call it from createThread");
            return 1;
        }

        int RequestAccess(lua_State* state)
        {
            Status error;
            if (Explorer(state, error))
            {
                lua_pushboolean(state, 1);
                return 1;
            }
            if (error.Code != ErrorCode::UnityNotAllowed)
                return PushFailure(state, error);
            Target::MonoBridge& mono = Owner(state).Mono();
            const std::string text = std::string("A script asks to call into the game: Manifold then reads scenes and objects ")
                + (mono.IsIl2Cpp() ? "through a small stub on a per-frame Unity method inside the game"
                                   : "through its managed agent inside the game")
                + ", as the scene explorer does, and Runtime > Shut Down takes it out again.\n\nAllow Unity calls for this session?";
            if (AskMessage("Unity calls", text, MessageKind::Confirmation, { ButtonYes, ButtonNo }) != ResultYes)
                return PushFailure(state, ErrorCode::UnityNotAllowed, ": the user said no");
            mono.Unity().SetEnabled(true);
            lua_pushboolean(state, 1);
            return 1;
        }

        int Ready(lua_State* state)
        {
            Status error;
            UnityExplorer* unity = Explorer(state, error);
            if (!unity)
                return PushFailure(state, error);
            return Run(state, *unity, "Script: is the game ready", [unity] { return unity->ScriptReady(); },
                [](lua_State* s) { lua_pushboolean(s, 1); return 1; });
        }

        int Version(lua_State* state)
        {
            Status error;
            UnityExplorer* unity = Explorer(state, error);
            if (!unity)
                return PushFailure(state, error);
            auto version = std::make_shared<std::string>();
            return Run(state, *unity, "Script: Unity version",
                [unity, version]
                {
                    const Status ready = unity->ScriptReady();
                    if (ready)
                        *version = unity->State().UnityVersion;
                    return ready;
                },
                [version](lua_State* s)
                {
                    if (version->empty())
                        lua_pushnil(s);
                    else
                        lua_pushlstring(s, version->data(), version->size());
                    return 1;
                });
        }

        int Scenes(lua_State* state)
        {
            Status error;
            UnityExplorer* unity = Explorer(state, error);
            if (!unity)
                return PushFailure(state, error);
            auto scenes = std::make_shared<std::vector<Target::UnityScene>>();
            return Run(state, *unity, "Script: scenes", [unity, scenes] { return unity->ScriptScenes(*scenes); },
                [scenes](lua_State* s)
                {
                    lua_createtable(s, static_cast<int>(scenes->size()), 0);
                    lua_Integer row = 0;
                    for (const Target::UnityScene& scene : *scenes)
                    {
                        lua_createtable(s, 0, 7);
                        SetInteger(s, "handle", static_cast<std::uint64_t>(static_cast<std::int64_t>(scene.Handle)));
                        SetString(s, "name", scene.Name);
                        SetInteger(s, "buildIndex", static_cast<std::uint64_t>(static_cast<std::int64_t>(scene.BuildIndex)));
                        if (scene.RootCount >= 0)
                            SetInteger(s, "rootCount", static_cast<std::uint64_t>(scene.RootCount));
                        SetBoolean(s, "loaded", scene.Loaded);
                        SetBoolean(s, "active", scene.Active);
                        SetBoolean(s, "dontDestroy", scene.DontDestroy);
                        lua_rawseti(s, -2, ++row);
                    }
                    return 1;
                });
        }

        int Roots(lua_State* state)
        {
            Status error;
            UnityExplorer* unity = Explorer(state, error);
            if (!unity)
                return PushFailure(state, error);
            const int handle = static_cast<int>(luaL_checkinteger(state, 1));
            const bool dontDestroy = lua_toboolean(state, 2) != 0;
            auto nodes = std::make_shared<std::vector<Target::UnityNode>>();
            return Run(state, *unity, "Script: a scene's objects", [unity, nodes, handle, dontDestroy] { return unity->ScriptRoots(handle, dontDestroy, *nodes); },
                [nodes](lua_State* s) { return PushNodes(s, *nodes); });
        }

        int Children(lua_State* state)
        {
            Status error;
            UnityExplorer* unity = Explorer(state, error);
            if (!unity)
                return PushFailure(state, error);
            const auto object = static_cast<std::uint64_t>(luaL_checkinteger(state, 1));
            auto nodes = std::make_shared<std::vector<Target::UnityNode>>();
            return Run(state, *unity, "Script: an object's children", [unity, nodes, object] { return unity->ScriptChildren(object, *nodes); },
                [nodes](lua_State* s) { return PushNodes(s, *nodes); });
        }

        int Find(lua_State* state)
        {
            Status error;
            UnityExplorer* unity = Explorer(state, error);
            if (!unity)
                return PushFailure(state, error);
            Target::UnitySearch request;
            request.ClassName = TextArgument(state, 1);
            if (lua_isstring(state, 2))
                request.NameFilter = lua_tostring(state, 2);
            request.IncludeHidden = lua_toboolean(state, 3) != 0;
            const auto limit = static_cast<std::size_t>(luaL_checkinteger(state, 4));
            auto result = std::make_shared<Target::UnitySearchResult>();
            return Run(state, *unity, "Script: find " + request.ClassName, [unity, result, request, limit] { return unity->ScriptFind(request, limit, *result); },
                [result](lua_State* s)
                {
                    lua_createtable(s, static_cast<int>(result->Hits.size()), 0);
                    lua_Integer row = 0;
                    for (const Target::UnityHit& hit : result->Hits)
                    {
                        lua_createtable(s, 0, 3);
                        SetInteger(s, "object", hit.Object);
                        SetString(s, "name", hit.Name);
                        SetString(s, "class", hit.Class);
                        lua_rawseti(s, -2, ++row);
                    }
                    return 1;
                });
        }

        int GameObject(lua_State* state)
        {
            Status error;
            UnityExplorer* unity = Explorer(state, error);
            if (!unity)
                return PushFailure(state, error);
            const auto object = static_cast<std::uint64_t>(luaL_checkinteger(state, 1));
            auto info = std::make_shared<Target::UnityGameObject>();
            return Run(state, *unity, "Script: a GameObject", [unity, info, object] { return unity->ScriptGameObject(object, *info); },
                [info](lua_State* s)
                {
                    const Target::UnityGameObject& go = *info;
                    lua_createtable(s, 0, 12);
                    SetInteger(s, "object", go.Object);
                    SetString(s, "name", go.Name);
                    SetBoolean(s, "active", go.ActiveInHierarchy);
                    SetBoolean(s, "activeSelf", go.ActiveSelf);
                    SetInteger(s, "layer", static_cast<std::uint64_t>(static_cast<std::int64_t>(go.Layer)));
                    SetString(s, "tag", go.Tag);
                    SetString(s, "scene", go.Scene);
                    if (go.Parent)
                        SetInteger(s, "parent", go.Parent);
                    SetInteger(s, "childCount", static_cast<std::uint64_t>(go.ChildCount));
                    lua_createtable(s, 0, 5);
                    if (go.Transform.Object)
                        SetInteger(s, "object", go.Transform.Object);
                    if (go.Transform.Read)
                    {
                        SetVector(s, "position", go.Transform.Position);
                        SetVector(s, "localPosition", go.Transform.LocalPosition);
                        SetVector(s, "rotation", go.Transform.LocalEuler);
                        SetVector(s, "scale", go.Transform.LocalScale);
                    }
                    lua_setfield(s, -2, "transform");
                    lua_createtable(s, static_cast<int>(go.Children.size()), 0);
                    lua_Integer row = 0;
                    for (const Target::UnityHit& child : go.Children)
                    {
                        lua_createtable(s, 0, 2);
                        SetInteger(s, "object", child.Object);
                        SetString(s, "name", child.Name);
                        lua_rawseti(s, -2, ++row);
                    }
                    lua_setfield(s, -2, "children");
                    lua_createtable(s, static_cast<int>(go.Components.size()), 0);
                    row = 0;
                    for (const Target::UnityComponent& component : go.Components)
                    {
                        lua_createtable(s, 0, 3);
                        SetInteger(s, "object", component.Object);
                        SetString(s, "class", component.Class);
                        if (component.HasEnabled)
                            SetBoolean(s, "enabled", component.Enabled);
                        lua_rawseti(s, -2, ++row);
                    }
                    lua_setfield(s, -2, "components");
                    return 1;
                });
        }

        int Release(lua_State* state)
        {
            Status error;
            UnityExplorer* unity = Explorer(state, error);
            if (!unity)
            {
                lua_pushboolean(state, 1);
                return 1;
            }
            return Run(state, *unity, "Script: release", [unity] { unity->ScriptRelease(); return Status::Success(); },
                [](lua_State* s) { lua_pushboolean(s, 1); return 1; });
        }
    }

    void RegisterUnityAreaNatives(lua_State* state, int natives)
    {
        const int table = lua_absindex(state, natives);
        if (luaL_newmetatable(state, kPendingMeta))
        {
            lua_pushcfunction(state, &PendingGc);
            lua_setfield(state, -2, "__gc");
        }
        lua_pop(state, 1);
        const luaL_Reg functions[] = {
            { "unityCanWait", &CanWait },
            { "unityRequestAccess", &RequestAccess },
            { "unityReady", &Ready },
            { "unityVersion", &Version },
            { "unityScenes", &Scenes },
            { "unityRoots", &Roots },
            { "unityChildren", &Children },
            { "unityFind", &Find },
            { "unityGameObject", &GameObject },
            { "unityRelease", &Release },
            { nullptr, nullptr },
        };
        lua_pushvalue(state, table);
        luaL_setfuncs(state, functions, 0);
        lua_pop(state, 1);
    }
}
