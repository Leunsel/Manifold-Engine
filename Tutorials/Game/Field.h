#pragma once

#include "Game/World.h"

namespace Tutorial
{
    // How long the dark of a new start takes to open.
    constexpr float kNoteOpens = 0.7f;

    struct Scene
    {
        int Level;
        unsigned Done;  // which lamps are lit, who fell, whether the boss mends, the rounds of the hive
        bool Angry;
        const char* Note;
        float NoteAge;  // seconds since everyone started again
        bool Won;
        int Code;  // how many bytes the owl has to read
    };

    // The game's picture, as wide as there is room and at most that high. True while the mouse shoots.
    bool DrawField(const Cast* cast, const Scene& scene, float height);
}
