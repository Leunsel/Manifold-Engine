#include "Game/World.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <random>

#include <windows.h>

extern "C" const IMAGE_DOS_HEADER __ImageBase;

namespace Tutorial
{
    namespace
    {
        constexpr std::size_t kSlot = 1024;
        constexpr unsigned kSlots = 4096;
        constexpr float kFlash = 0.25f;
        constexpr float kFastestFall = 40.0f;

        static_assert(sizeof(World) <= kSlot);
    }

    bool Arena::Whole() const
    {
        MEMORY_BASIC_INFORMATION first{};
        MEMORY_BASIC_INFORMATION last{};
        return m_base && ::VirtualQuery(m_base, &first, sizeof(first)) != 0 && first.AllocationBase == m_base && first.State == MEM_COMMIT &&
            ::VirtualQuery(m_base + kSlot * kSlots - 1, &last, sizeof(last)) != 0 && last.AllocationBase == m_base && last.State == MEM_COMMIT;
    }

    bool Arena::Holds(const void* object, std::size_t size) const
    {
        const auto at = reinterpret_cast<std::uintptr_t>(object) - reinterpret_cast<std::uintptr_t>(m_base);
        return at <= kSlot * kSlots - size && at % alignof(World) == 0;
    }

    bool Arena::Open()
    {
        if (!Whole())
            m_base = static_cast<std::byte*>(::VirtualAlloc(nullptr, kSlot * kSlots, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        return m_base != nullptr;
    }

    void* Arena::Next()
    {
        // ∑ Steps of at most a sixteenth of the slots: the five objects of a level meet neither each other nor the five before them.
        m_slot = (m_slot + 1 + std::random_device()() % (kSlots / 16)) % kSlots;
        return m_base + m_slot * kSlot;
    }

    void Fire(Fighter& fighter)
    {
        fighter.Shells = static_cast<int>(static_cast<unsigned>(fighter.Shells) - 1);
        fighter.Wait = kPause;
    }

    void Load(Fighter& fighter)
    {
        fighter.Shells = kMagazine;
        fighter.Wait = 0.0f;
    }

    void Repair(Fighter& target)
    {
        target.Health = kFull;
        target.Flash = 0.0f;
    }

    void Damage(Fighter& victim, int amount)
    {
        victim.Health = static_cast<int>(static_cast<unsigned>(victim.Health) - static_cast<unsigned>(amount));
        victim.Flash = kFlash;
    }

    void Caught(Fighter& fighter)
    {
        fighter.Health = 0;
        fighter.Flash = kFlash;
    }

    void Rest(Fighter& fighter, float seconds)
    {
        fighter.Wait = seconds;
    }

    void Cool(Fighter& fighter)
    {
        fighter.Wait = std::max(fighter.Wait - kStep, -kReload);
        fighter.Flash = std::max(fighter.Flash - kStep, 0.0f);
    }

    void Walk(Fighter& fighter, float direction, float width)
    {
        fighter.SpeedX = direction * fighter.Walk;
        fighter.X = std::clamp(fighter.X + fighter.SpeedX * kStep, kBodyHalf, width - kBodyHalf);
    }

    void Turn(Fighter& fighter, float facing)
    {
        fighter.Facing = facing;
    }

    void Jump(Fighter& fighter)
    {
        fighter.SpeedY = fighter.Jump;
    }

    void Fall(Fighter& fighter)
    {
        fighter.SpeedY = std::max(fighter.SpeedY - fighter.Gravity * kStep, -kFastestFall);
        fighter.Y += fighter.SpeedY * kStep;
    }

    void Land(Fighter& fighter, float top)
    {
        fighter.SpeedY = 0.0f;
        fighter.Y = top;
    }

    void Patrol(Guard& guard, float left, float right)
    {
        if (!(guard.X > left))
            guard.Speed = std::fabs(guard.Speed);
        else if (!(guard.X < right))
            guard.Speed = -std::fabs(guard.Speed);
        guard.X += guard.Speed * kStep;
    }

    void Scramble(Fighter& boss, int shield, unsigned key)
    {
        boss.Key = key;
        boss.Health = static_cast<int>(static_cast<unsigned>(shield) ^ key);
    }

    void Inspect(Reader& owl, const std::byte* code, const std::byte* turned, int size)
    {
        const int at = static_cast<unsigned>(owl.At) < static_cast<unsigned>(size) ? owl.At : 0;
        if (code[at] != ~turned[at])
            owl.Found = 1;
        owl.At = at + 1;
    }

    const Original& Kept()
    {
        static const Original kept = [] {
            Original original{};
            auto* base = const_cast<std::byte*>(reinterpret_cast<const std::byte*>(&__ImageBase));
            const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + __ImageBase.e_lfanew);
            const IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(nt);
            for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section)
            {
                if (std::memcmp(section->Name, ".task", sizeof(".task")) != 0)
                    continue;
                original.Code = base + section->VirtualAddress;
                original.Size = static_cast<int>(std::min<std::size_t>(section->Misc.VirtualSize, sizeof(original.Turned)));
                std::transform(original.Code, original.Code + original.Size, original.Turned, [](std::byte byte) { return ~byte; });
            }
            return original;
        }();
        return kept;
    }

    void Restore()
    {
        const Original& kept = Kept();
        const auto size = static_cast<std::size_t>(kept.Size);
        DWORD before = 0;
        if (!::VirtualProtect(kept.Code, size, PAGE_EXECUTE_READWRITE, &before))
            return;
        std::transform(kept.Turned, kept.Turned + size, kept.Code, [](std::byte byte) { return ~byte; });
        ::VirtualProtect(kept.Code, size, before, &before);
        ::FlushInstructionCache(::GetCurrentProcess(), kept.Code, size);
    }
}
