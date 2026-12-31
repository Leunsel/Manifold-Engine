#pragma once

#include "Common/Ledger.h"

#include <cstddef>
#include <cstdint>

namespace Tutorial
{
    constexpr float kStep = 1.0f / 240.0f;

    constexpr int kFull = 100;
    constexpr int kMagazine = 5;
    constexpr int kShot = 15;
    constexpr float kPause = 0.35f;
    constexpr float kReload = 3.0f;
    // ∑ A magazine can never empty the target, however well someone shoots.
    static_assert(kMagazine * kShot < kFull);

    constexpr float kBodyHalf = 0.6f;
    constexpr float kBodyHeight = 1.6f;
    constexpr float kJump = 13.0f;
    constexpr float kGravity = 32.0f;

    // You, the target and the opponents: everyone is one of these.
    struct Fighter
    {
        float X;
        float Y;
        float SpeedX;
        float SpeedY;
        int Health;
        int Shells;
        int Side;
        float Facing;
        float Wait;
        float Walk;
        float Jump;
        float Gravity;
        float Flash;
    };

    constexpr int kYou = 1;
    constexpr int kThem = 2;

    struct Shot
    {
        float X;
        float Y;
        float Speed;
        int Side;  // 0: not in the air
    };

    struct Guard
    {
        float X;
        float Speed;
    };

    constexpr int kShots = 16;
    constexpr int kGuards = 2;

    struct World
    {
        Fighter* You;
        Fighter* Others[2];
        int Level;
        int Alarm;
        Guard Guards[kGuards];
        Shot Shots[kShots];
    };

    struct Stone
    {
        float Left;
        float Right;
        float Top;
    };

    // The ground, the platforms with a lamp and the step a guard stands on.
    constexpr Stone kStones[] = { { 0.0f, 40.0f, 0.0f }, { 7.0f, 11.0f, 2.0f }, { 1.0f, 5.0f, 4.0f }, { 7.0f, 11.0f, 6.0f }, { 14.0f, 18.0f, 4.0f }, { 14.0f, 18.0f, 8.0f }, { 28.0f, 33.0f, 12.0f },
        { 21.5f, 24.5f, 10.0f } };
    constexpr int kStoneCount = static_cast<int>(sizeof(kStones) / sizeof(kStones[0]));
    constexpr int kLamps = 6;
    constexpr float kDoor = 37.0f;
    constexpr float kDoorHalf = 1.0f;

    struct Post
    {
        float Left;
        float Right;
        float Floor;
        float Half;
        float Height;
    };

    constexpr Post kPosts[kGuards] = { { 14.0f, 30.0f, 0.0f, 0.9f, 1.4f }, { 22.6f, 23.4f, 10.0f, 1.6f, 1.6f } };
    // ∑ Fair play ends here: the last platform is higher above the fifth than anyone jumps, and the step between them is narrower
    //   than its guard, wherever the guard stands on it.
    static_assert(kStones[6].Top - kStones[5].Top > kJump * kJump / (2.0f * kGravity));
    static_assert(kPosts[1].Right - kPosts[1].Half - kBodyHalf < kStones[7].Left && kPosts[1].Left + kPosts[1].Half + kBodyHalf > kStones[7].Right);

    constexpr float FieldWidth(int level)
    {
        return level == 3 ? 40.0f : 24.0f;
    }

    // The world lives here and moves to other addresses when a level starts again.
    // ∑ The memory is never given back: a value someone still freezes lands in the game world and not in the heap.
    class Arena
    {
    public:
        // Empties everything; false without memory.
        bool Clear();
        template <class T>
        T* Place()
        {
            return static_cast<T*>(Next());
        }
        // The object when it lies in here, else nothing.
        template <class T>
        T* Check(T* object) const
        {
            return Whole() && Holds(object, sizeof(T)) ? object : nullptr;
        }

    private:
        bool Whole() const;
        bool Holds(const void* object, std::size_t size) const;
        void* Next();

        std::byte* m_base = nullptr;
        unsigned m_slot = 0;
    };

    // The objects of a level, after a look at every pointer.
    struct Cast
    {
        World* Field;
        Fighter* You;
        Fighter* Others[2];
        int Count;
    };

    // The learner's code: everything that writes into the game world.
    TASK_CODE void Fire(Fighter& fighter);
    TASK_CODE void Load(Fighter& fighter);
    TASK_CODE void Repair(Fighter& target);
    TASK_CODE void Damage(Fighter& victim, int amount);
    TASK_CODE void Caught(Fighter& fighter);
    TASK_CODE void Rest(Fighter& fighter, float seconds);
    TASK_CODE void Cool(Fighter& fighter);
    TASK_CODE void Walk(Fighter& fighter, float direction, float width);
    TASK_CODE void Turn(Fighter& fighter, float facing);
    TASK_CODE void Jump(Fighter& fighter);
    TASK_CODE void Fall(Fighter& fighter);
    TASK_CODE void Land(Fighter& fighter, float top);
    TASK_CODE void Patrol(Guard& guard, float left, float right);
}
