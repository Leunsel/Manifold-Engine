#include "App/ObscuredTypes.h"

#include "Core/RuntimeLog.h"
#include "Core/Text.h"
#include "Lua/LuaEngine.h"
#include "Scan/Obscured.h"
#include "Target/Process.h"

#include <mutex>
#include <random>
#include <set>
#include <utility>

namespace Manifold
{
    void RegisterObscuredTypes(Lua::LuaEngine& lua, int pointerSize)
    {
        for (const Scan::ObscuredType& obscured : Scan::ObscuredTypes())
        {
            const Scan::ObscuredType* type = &obscured;
            const Scan::ObscuredLayout layout = Scan::ObscuredLayoutOf(type->Kind, pointerSize);
            Lua::CustomType custom;
            custom.Name = type->Name;
            custom.Float = Scan::IsFloating(type->Plain) && Scan::ObscuredScalar(*type);
            custom.String = !Scan::ObscuredScalar(*type);
            custom.SetByteCount(layout.Size);
            custom.NativeText = [type, layout](std::span<const std::uint8_t> bytes) -> std::optional<std::string>
                {
                    if (static_cast<int>(bytes.size()) < layout.Size)
                        return std::nullopt;
                    std::uint8_t plain[16]{};
                    if (Scan::ObscuredDecode(*type, layout, bytes.data(), plain, false) == Scan::ObscuredState::Invalid)
                        return std::nullopt;
                    return Scan::ObscuredText(*type, std::span<const std::uint8_t>(plain, static_cast<std::size_t>(Scan::ObscuredPlainSize(*type))));
                };
            custom.NativeUpdate = [type, layout](std::string_view text, std::span<const std::uint8_t> current) -> std::optional<std::vector<std::uint8_t>>
                {
                    const auto plain = Scan::ObscuredParse(*type, text);
                    if (!plain)
                        return std::nullopt;
                    std::uint8_t decoded[16]{};
                    if (static_cast<int>(current.size()) >= layout.Size && Scan::ObscuredDecode(*type, layout, current.data(), decoded, false) == Scan::ObscuredState::Invalid)
                        return std::nullopt;
                    static thread_local std::mt19937_64 random{ std::random_device{}() };
                    return Scan::ObscuredEncode(*type, layout, current, *plain, random());
                };
            lua.RegisterCustomType(std::move(custom));
        }
    }

    std::optional<ObscuredCopy> FindObscuredCopy(const Target::Process& process, std::uint64_t address, std::size_t size)
    {
        if (size != 4 && size != 8)
            return std::nullopt;
        for (const Scan::ObscuredType& type : Scan::ObscuredTypes())
        {
            if (!Scan::ObscuredScalar(type) || type.Kind == Scan::ObscuredKind::Bool || Scan::ObscuredPlainSize(type) != static_cast<int>(size))
                continue;
            ObscuredCopy found{ &type, Scan::ObscuredLayoutOf(type.Kind, process.PointerSize()), 0, {} };
            found.Start = address - static_cast<std::uint64_t>(found.Layout.Fake);
            if (found.Start % size != 0)
                continue;
            found.Block.resize(static_cast<std::size_t>(found.Layout.Size));
            std::uint8_t plain[16]{};
            if (process.ReadExact(found.Start, found.Block.data(), found.Block.size()) && found.Block[static_cast<std::size_t>(found.Layout.FakeActive)] == 1 &&
                Scan::ObscuredDecode(type, found.Layout, found.Block.data(), plain, true) == Scan::ObscuredState::Plain)
                return found;
        }
        return std::nullopt;
    }

    Status WriteWithHidden(const Target::Process& process, std::uint64_t address, std::span<const std::uint8_t> bytes)
    {
        const std::optional<ObscuredCopy> found = FindObscuredCopy(process, address, bytes.size());
        if (!found)
            return Status::Fail(ErrorCode::WriteFailed, Hex(address) + " (the Anti-Cheat Toolkit value there changed or is gone)");
        return process.Write(found->Start, Scan::ObscuredEncode(*found->Type, found->Layout, found->Block, bytes, 0));
    }

    void WarnObscuredWrite(const Target::Process& process, std::uint64_t address, std::size_t size)
    {
        const std::optional<ObscuredCopy> found = FindObscuredCopy(process, address, size);
        if (!found)
            return;
        static std::mutex lock;
        static std::set<std::pair<ProcessId, std::uint64_t>> warned;
        std::lock_guard guard(lock);
        if (warned.emplace(process.Id(), address).second)
            LOG_WARN("Memory", "A write may change only the plain copy of an Anti-Cheat Toolkit value at " + Hex(address) + "; the game can notice. The " + found->Type->Name + " is at " +
                                   Hex(found->Start) + ".");
    }
}
