#pragma once

#include "Common/Crew.h"
#include "Game/Field.h"

namespace Tutorial
{
    // What a place may look at. Everything in it can be any number the learner writes.
    struct View
    {
        float Width;
        float Top;
        float Depth;  // of the ground
        float Shift;  // against the way you walked, -1 to 1 within the field
        const Scene& Game;
        const World& Field;
        const Fighter& You;
    };

    // Every level is somewhere else: what is behind everybody, and what is in front of them.
    void DrawBehind(const Pen& pen, const View& view);
    void DrawFront(const Pen& pen, const View& view);
}
