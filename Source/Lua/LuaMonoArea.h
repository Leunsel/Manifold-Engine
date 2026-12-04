#pragma once

struct lua_State;

namespace Manifold::Lua
{
    // The natives behind manifold.mono (Manifold.lua defines the schema).
    void RegisterMonoAreaNatives(lua_State* state, int natives);
}
