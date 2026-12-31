#include "Basics/Task.h"

namespace Tutorial
{
    TASK_CODE void SetNumber(Counter* counter, int value)
    {
        counter->Value = value;
        ++counter->Clicks;
    }

    TASK_CODE void SetCoins(Purse* purse, int value)
    {
        purse->Coins = value;
    }

    TASK_CODE void TakeHit(Counter* counter)
    {
        --counter->Value;
        ++counter->Clicks;
    }

    TASK_CODE void SetCharge(Cell* cell, int value)
    {
        cell->Charge = value;
    }

    TASK_CODE void Damage(Fighter* fighter, float amount)
    {
        fighter->Health -= amount;
    }
}
