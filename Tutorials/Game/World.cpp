#include "Game/World.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <random>

#include <windows.h>

namespace Tutorial
{
    namespace
    {
        constexpr std::size_t kSlot = 1024;
        constexpr unsigned kSlots = 256;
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

    bool Arena::Clear()
    {
        if (!Whole())
            m_base = static_cast<std::byte*>(::VirtualAlloc(nullptr, kSlot * kSlots, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        if (!m_base)
            return false;
        std::memset(m_base, 0, kSlot * kSlots);
        return true;
    }

    void* Arena::Next()
    {
        // ∑ Steps of at most 32 of 256 slots: the four objects of a level meet neither each other nor the four before them.
        m_slot = (m_slot + 1 + std::random_device()() % 32) % kSlots;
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
}
