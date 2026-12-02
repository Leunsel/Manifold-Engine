#pragma once

#include "Core/Errors.h"
#include "Scan/Obscured.h"

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace Manifold::Lua
{
    class LuaEngine;
}

namespace Manifold::Target
{
    class Process;
}

namespace Manifold
{
    // The ACTk value types (Scan/Obscured.h) as custom types: the address list, Structure Dissect and the
    // results show the plain value, and a write puts a new one under the key already in memory.
    void RegisterObscuredTypes(Lua::LuaEngine& lua, int pointerSize);
    // The plain copy (the honeypot) of an ACTk number of 4 or 8 bytes that the game's detector watches. Ordinary numbers can look
    // like one, so nothing writes the hidden value without the user's answer.
    struct ObscuredCopy
    {
        const Scan::ObscuredType* Type = nullptr;
        Scan::ObscuredLayout Layout;
        std::uint64_t Start = 0;
        std::vector<std::uint8_t> Block;
    };
    std::optional<ObscuredCopy> FindObscuredCopy(const Target::Process& process, std::uint64_t address, std::size_t size);
    // Writes the copy and the hidden value. Writes nothing when the address does not look like a copy at this moment.
    Status WriteWithHidden(const Target::Process& process, std::uint64_t address, std::span<const std::uint8_t> bytes);
    // Says once per address that such a copy is written alone. Call it before the write.
    void WarnObscuredWrite(const Target::Process& process, std::uint64_t address, std::size_t size);
}
