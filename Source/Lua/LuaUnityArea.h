#pragma once

struct lua_State;

namespace Manifold::Lua
{
    // The natives behind manifold.unity (Manifold.lua defines the schema).
    void RegisterUnityAreaNatives(lua_State* state, int natives);
}
