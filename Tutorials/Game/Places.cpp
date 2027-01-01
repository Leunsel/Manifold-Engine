#include "Game/Places.h"

#include "Common/Crew.h"
#include "UI/Theme.h"

#include "imgui.h"

#include <algorithm>
#include <cmath>

namespace Tutorial
{
    namespace
    {
        using ManifoldTheme::Mix;
        using ManifoldTheme::WithAlpha;

        // Level 1, the shooting range.
        void Range(const Pen& pen, const View& view)
        {
            constexpr Air kAir{ ImVec4(0.035f, 0.055f, 0.090f, 1.0f), ImVec4(0.080f, 0.170f, 0.190f, 1.0f) };
            Sky(pen, view.Width, view.Top, kAir, view.Shift);
            Hills(pen, view.Width, view.Top, kAir, view.Shift);
            Ground(pen, view.Width, view.Depth);
            Fireflies(pen, view.Width, view.Top);
        }

        void RangeFront(const Pen&, const View&)
        {
        }

        // Level 2, the way up to the locked door.
        void Ruins(const Pen& pen, const View& view)
        {
            constexpr Air kAir{ ImVec4(0.060f, 0.045f, 0.105f, 1.0f), ImVec4(0.215f, 0.125f, 0.205f, 1.0f) };
            Sky(pen, view.Width, view.Top, kAir, view.Shift);
            Hills(pen, view.Width, view.Top, kAir, view.Shift);
            Ground(pen, view.Width, view.Depth);
            Fireflies(pen, view.Width, view.Top);
        }

        void RuinsFront(const Pen&, const View&)
        {
        }

        // Level 3, where two wait for you.
        void Clearing(const Pen& pen, const View& view)
        {
            constexpr Air kAir{ ImVec4(0.035f, 0.045f, 0.100f, 1.0f), ImVec4(0.105f, 0.140f, 0.270f, 1.0f) };
            Sky(pen, view.Width, view.Top, kAir, view.Shift);
            Hills(pen, view.Width, view.Top, kAir, view.Shift);
            Ground(pen, view.Width, view.Depth);
            Fireflies(pen, view.Width, view.Top);
        }

        void ClearingFront(const Pen&, const View&)
        {
        }

        // Level 4, the court of King Mumble.
        void Court(const Pen& pen, const View& view)
        {
            constexpr Air kAir{ ImVec4(0.075f, 0.035f, 0.070f, 1.0f), ImVec4(0.245f, 0.110f, 0.130f, 1.0f) };
            Sky(pen, view.Width, view.Top, kAir, view.Shift);
            Hills(pen, view.Width, view.Top, kAir, view.Shift);
            Ground(pen, view.Width, view.Depth);
            Fireflies(pen, view.Width, view.Top);
        }

        void CourtFront(const Pen&, const View&)
        {
        }

        // Level 5, the meadow of the hive.
        void Meadow(const Pen& pen, const View& view)
        {
            constexpr Air kAir{ ImVec4(0.060f, 0.050f, 0.040f, 1.0f), ImVec4(0.235f, 0.165f, 0.075f, 1.0f) };
            Sky(pen, view.Width, view.Top, kAir, view.Shift);
            Hills(pen, view.Width, view.Top, kAir, view.Shift);
            Ground(pen, view.Width, view.Depth);
            Fireflies(pen, view.Width, view.Top);
        }

        void MeadowFront(const Pen&, const View&)
        {
        }

        // Level 6, the owl's forest.
        void Forest(const Pen& pen, const View& view)
        {
            constexpr Air kAir{ ImVec4(0.020f, 0.045f, 0.060f, 1.0f), ImVec4(0.060f, 0.155f, 0.215f, 1.0f) };
            Sky(pen, view.Width, view.Top, kAir, view.Shift);
            Hills(pen, view.Width, view.Top, kAir, view.Shift);
            Ground(pen, view.Width, view.Depth);
            Fireflies(pen, view.Width, view.Top);
        }

        void ForestFront(const Pen&, const View&)
        {
        }

        struct Place
        {
            void (*Behind)(const Pen& pen, const View& view);
            void (*Front)(const Pen& pen, const View& view);
        };

        constexpr Place kPlaces[kLevels] = { { Range, RangeFront }, { Ruins, RuinsFront }, { Clearing, ClearingFront }, { Court, CourtFront }, { Meadow, MeadowFront }, { Forest, ForestFront } };
    }

    void DrawBehind(const Pen& pen, const View& view)
    {
        kPlaces[view.Game.Level - 1].Behind(pen, view);
    }

    void DrawFront(const Pen& pen, const View& view)
    {
        kPlaces[view.Game.Level - 1].Front(pen, view);
    }
}
