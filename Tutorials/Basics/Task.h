#pragma once

#include "Common/Ledger.h"

#include <cstdint>

// The code the learner looks for, and the objects it works on.
// ∑ It is a file of its own so that the compiler never sees a caller together with a function: it would put a known
//   pointer or number into the code, and the instruction would no longer be the one the text shows.
namespace Tutorial
{
    // Steps 4 and 6
    struct Counter
    {
        std::uint64_t Before[2];
        int Value;
        int Limit;  // ∑ Keeps the two numbers apart: side by side the compiler adds to both in one vector instruction.
        int Clicks;
    };

    // Step 5
    struct Purse
    {
        std::uint64_t Before[3];
        int Coins;
    };

    // Step 7: Fleet, Ship, Engine, Cell
    struct Cell
    {
        std::uint64_t Before[5];
        int Charge;
    };

    struct Engine
    {
        std::uint64_t Before[2];
        Cell* Battery;
    };

    struct Ship
    {
        std::uint64_t Before[6];
        Engine* Drive;
    };

    struct Fleet
    {
        std::uint64_t Before[1];
        Ship* Lead;
    };

    // Step 8
    struct Fighter
    {
        char Name[16];
        int Level;
        float Health;
        int Team;
    };

    TASK_CODE void SetNumber(Counter* counter, int value);
    TASK_CODE void SetCoins(Purse* purse, int value);
    TASK_CODE void TakeHit(Counter* counter);
    TASK_CODE void SetCharge(Cell* cell, int value);
    TASK_CODE void Damage(Fighter* fighter, float amount);
}
