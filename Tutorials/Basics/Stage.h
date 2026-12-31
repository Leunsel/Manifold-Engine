#pragma once

#include <cstdint>

namespace Tutorial
{
    // The pictures over the buttons of a step. They show what the numbers beside them say, and nothing reads them back.
    // What was pressed last, as the first letter of its command (a digit for one of the four), and how many seconds ago.
    struct Pressed
    {
        char What;
        float Ago;
    };

    // Steps 1, 2, 3 and 6: somebody throws, you take it. Below 0 there is no second bar.
    void DrawThrower(float health, float ammunition, bool solved, const Pressed& pressed);
    // Step 4
    void DrawMachine(int number, bool solved, const Pressed& pressed);
    // Steps 5 and 7: the pointer at its place and `count` blocks.
    // ∑ Where they lie in the picture is a number of its own. Taken from their addresses, it would tell which of the numbers a scan finds is the learner's.
    struct Blocks
    {
        std::uint32_t Places;  // new after every move
        int Count;
        bool Linked;     // the pointers lead to the last one
        bool Held;       // 5000 is in it
        float Since;     // seconds since the blocks were moved
        int Moves;       // of the test, 0 when it does not run
    };
    void DrawBlocks(const Blocks& blocks);
    // Step 8
    void DrawFour(const float (&health)[4], bool won, bool lost, const Pressed& pressed);
}
