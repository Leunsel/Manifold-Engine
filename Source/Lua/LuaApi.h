#pragma once

#include "Core/Errors.h"
#include "Disasm/Disassembler.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

struct lua_State;

namespace Manifold
{
    class Engine;
}

namespace Manifold::Table
{
    struct MemoryRecord;
    struct StructDefinition;
}

namespace Manifold::Lua
{
    class LuaEngine;

    LuaEngine& EngineOf(lua_State* state);
    std::optional<std::int64_t> ExactInteger(lua_State* state, int index);
    Status OpenProcessArgument(Engine& engine, lua_State* state, int index);

    void RegisterApi(LuaEngine& engine, lua_State* state);
    void RegisterMonoApi(LuaEngine& engine, lua_State* state);
    void RegisterObjects(LuaEngine& engine, lua_State* state);
    void RegisterCompat(LuaEngine& engine, lua_State* state);
    void RegisterManifoldApi(LuaEngine& engine, lua_State* state);
    void RunCompatScripts(LuaEngine& engine);

    std::string ManifoldApiMarkdown(LuaEngine& engine);
    std::vector<std::string> ApiFunctionNames();
    void NoteFunction(const char* name);

    // ∑ A script's strict globals raise an error from the metatable of _G, and outside a protected call that ends the program:
    //   PushGlobal gives nil then, StoreGlobal goes past the metatable.
    void PushGlobal(lua_State* state, const char* name);
    void StoreGlobal(lua_State* state, const char* name);
    void PushTimer(lua_State* state, int id);
    void PushRecord(lua_State* state, const Table::MemoryRecord* record);
    void PushAddressList(lua_State* state);
    void PushStructureObject(lua_State* state, Table::StructDefinition* definition);
    Table::StructDefinition* StructureObject(lua_State* state, int index);
    bool PushExtra(lua_State* state, int id, std::string_view key);
    std::vector<int> RecordsWithFunction(lua_State* state, std::string_view key);
    void DropExtras(lua_State* state, int id);
    void ForgetRecords(lua_State* state);
    void PushBound(lua_State* state, int objectIndex);
    inline constexpr int kAddressListExtras = -1;
    void ResumeThreads(LuaEngine& engine, lua_State* state, double now);
    bool IsCooperativeThread(lua_State* thread);
    void PushRegisters(lua_State* state, const Disasm::RegisterValues& registers, bool is64Bit);
    bool PullRegisters(lua_State* state, Disasm::RegisterValues& registers, bool is64Bit);
}
