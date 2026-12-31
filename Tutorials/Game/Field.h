#pragma once

#include "Game/World.h"

namespace Tutorial
{
    struct Scene
    {
        int Level;
        unsigned Done;  // level 2: who fell, level 3: which lamps are lit
        bool Angry;
        const char* Note;
    };

    // The game's picture, as wide as there is room and at most that high. True while the mouse shoots.
    bool DrawField(const Cast* cast, const Scene& scene, float height);
}
