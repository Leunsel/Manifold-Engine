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

        // From 0 to 1, and 0 for a value that is no number.
        float LitPart(float value)
        {
            return value > 0.0f ? std::min(value, 1.0f) : 0.0f;
        }

        // The lanterns over the range are your magazine: each shot puts one out, and while you load they come back.
        float Lantern(const Fighter& you, int index)
        {
            if (index < you.Shells)
                return 1.0f;
            if (you.Wait > 0.0f)
                return index == std::max(you.Shells, 0) ? LitPart(you.Wait / kPause) : 0.0f;
            return you.Shells > 0 ? 0.0f : LitPart(kMagazine * LitPart(-you.Wait / kReload) - static_cast<float>(index));
        }

        // Light that gets weaker to all sides.
        void Lamplight(const Pen& pen, float x, float y, float wide, float tall, const ImVec4& color)
        {
            constexpr int kCorners = 24;
            const ImVec2 white = ImGui::GetFontTexUvWhitePixel();
            pen.List->PrimReserve(kCorners * 3, kCorners + 1);
            const unsigned middle = pen.List->_VtxCurrentIdx;
            for (int i = 0; i < kCorners; ++i)
            {
                pen.List->PrimWriteIdx(static_cast<ImDrawIdx>(middle));
                pen.List->PrimWriteIdx(static_cast<ImDrawIdx>(middle + 1 + i));
                pen.List->PrimWriteIdx(static_cast<ImDrawIdx>(middle + 1 + (i + 1) % kCorners));
            }
            pen.List->PrimWriteVtx(pen.At(x, y), white, ImGui::GetColorU32(color));
            for (int i = 0; i < kCorners; ++i)
            {
                const float angle = 6.2831853f * static_cast<float>(i) / kCorners;
                pen.List->PrimWriteVtx(pen.At(x + wide * std::cos(angle), y + tall * std::sin(angle)), white, ImGui::GetColorU32(WithAlpha(color, 0.0f)));
            }
        }

        // A soft line of hills right across the picture.
        void RangeHills(const Pen& pen, float width, float height, float swell, float shift, const ImVec4& color)
        {
            constexpr int kSteps = 32;
            for (int i = 0; i <= kSteps; ++i)
            {
                const float x = width * static_cast<float>(i) / kSteps;
                const float away = x - shift;
                pen.List->PathLineTo(pen.At(x, height + swell * (std::sin(away * 0.42f + height) + 0.5f * std::sin(away * 0.95f + 2.0f * height))));
            }
            pen.List->PathLineTo(pen.At(width, 0.0f));
            pen.List->PathLineTo(pen.At(0.0f, 0.0f));
            pen.List->PathFillConcave(ImGui::GetColorU32(color));
        }

        // One that has been through this before. It looks over the fence as long as there is light, then it sleeps.
        void Retired(const Pen& pen, float x, float lean, float size, float light, float look, const ImVec4& dark)
        {
            const auto worn = [&](const ImVec4& color, float share) { return Mix(dark, color, share * (0.6f + 0.4f * light)); };
            const float middle = 0.74f + size * 0.62f + 0.03f * Swing(light > 0.5f ? 0.35f : 0.15f, x * 0.13f);
            const Pen head = pen.From(x + lean, middle, size, size);
            pen.Line(x, 0.0f, x + lean, middle, 0.14f, worn(ManifoldTheme::Muted, 0.35f));
            head.Disc(0.0f, 0.0f, 0.66f, worn(ManifoldTheme::Error, 0.34f));
            head.Disc(0.0f, 0.0f, 0.55f, worn(ManifoldTheme::Text, 0.30f));
            head.Disc(0.0f, 0.0f, 0.45f, worn(ManifoldTheme::Error, 0.30f));
            for (const ImVec2& hole : { ImVec2(-0.34f, -0.2f), ImVec2(0.05f, 0.42f), ImVec2(0.5f, 0.14f) })
                head.Disc(hole.x, hole.y, 0.06f, dark);
            for (const float side : { -0.17f, 0.17f })
            {
                if (light < 0.5f)
                {
                    head.Bow(side - 0.1f, 0.08f, side, 0.0f, side + 0.1f, 0.08f, 0.05f, worn(ManifoldTheme::Text, 0.5f));
                    continue;
                }
                head.Disc(side, 0.07f, 0.12f, worn(ManifoldTheme::Text, 0.55f));
                head.Disc(side + 0.05f * look, 0.07f, 0.06f, dark);
            }
            // Patched more than once.
            head.Line(-0.5f, 0.28f, -0.22f, 0.5f, 0.15f, worn(ManifoldTheme::CodeLabel, 0.36f));
            head.Line(0.3f, -0.44f, 0.5f, -0.22f, 0.15f, worn(ManifoldTheme::CodeLabel, 0.30f));
        }

        // Level 1, the shooting range.
        void Range(const Pen& pen, const View& view)
        {
            constexpr ImVec4 kHigh(0.022f, 0.038f, 0.070f, 1.0f);
            constexpr ImVec4 kLow(0.090f, 0.205f, 0.215f, 1.0f);
            constexpr ImVec4 kWood(0.165f, 0.150f, 0.155f, 1.0f);
            constexpr ImVec4 kGlow(1.0f, 0.82f, 0.48f, 1.0f);
            constexpr float kPole = 0.55f;
            constexpr float kTall = 8.9f;
            constexpr float kSag = 1.7f;
            const float width = view.Width;
            const ImU32 high = ImGui::GetColorU32(kHigh);
            const ImU32 low = ImGui::GetColorU32(kLow);
            pen.List->AddRectFilledMultiColor(pen.At(0.0f, view.Top), pen.At(width, 0.0f), high, high, low, low);
            for (int i = 0; i < 26; ++i)
            {
                const float size = 0.025f + 0.03f * Scatter(i + 200);
                pen.Disc(width * Scatter(i), view.Top * (0.42f + 0.56f * Scatter(i + 100)), size, WithAlpha(ManifoldTheme::Text, 0.2f + 0.5f * Scatter(i + 300) * Swing(0.13f + 0.1f * Scatter(i), Scatter(i + 400))));
            }
            RangeHills(pen, width, 3.3f, 0.55f, view.Shift * 0.3f, Mix(kLow, kHigh, 0.50f));
            const ImVec4 near = Mix(kLow, kHigh, 0.72f);
            RangeHills(pen, width, 1.9f, 0.35f, view.Shift * 0.6f, near);

            const auto hook = [width](int i) { return kPole + (width - 2.0f * kPole) * (static_cast<float>(i) + 0.5f) / kMagazine; };
            float light[kMagazine];
            for (int i = 0; i < kMagazine; ++i)
                light[i] = Lantern(view.You, i);

            // Round bales behind the target catch what misses it.
            const ImVec4 straw = Mix(near, kGlow, 0.13f + 0.07f * light[kMagazine - 1]);
            for (const ImVec2& at : { ImVec2(24.9f, 1.1f), ImVec2(23.1f, 1.1f), ImVec2(24.0f, 2.72f) })
            {
                pen.Disc(at.x, at.y, 1.1f, straw);
                for (int i = 0; i < 30; ++i)
                {
                    const float angle = 0.55f * static_cast<float>(i) + at.y;
                    const float radius = 0.92f - 0.029f * static_cast<float>(i);
                    pen.List->PathLineTo(pen.At(at.x + radius * std::cos(angle), at.y + radius * std::sin(angle)));
                }
                pen.List->PathStroke(ImGui::GetColorU32(Mix(straw, kHigh, 0.4f)), std::max(0.06f * pen.Unit.x, 1.0f));
            }

            // They follow your shot with their eyes, and you when there is none.
            float watched = view.You.X;
            for (const Shot& shot : view.Field.Shots)
            {
                if (shot.Side == kYou)
                    watched = shot.X;
            }
            for (int i = 1; i < kMagazine - 1; ++i)
            {
                const float x = hook(i) + (i == 2 ? 0.8f : -0.4f);
                const float away = watched - x;
                Retired(pen, x, i == 2 ? 0.25f : -0.2f, i == 1 ? 1.0f : i == 2 ? 0.8f : 0.92f, light[i], away > 0.0f ? LitPart(away / 3.0f) : -LitPart(-away / 3.0f), near);
            }

            // A low fence.
            const ImVec4 rail = Mix(near, kWood, 0.6f);
            for (const float y : { 0.42f, 0.86f })
                pen.Box(0.0f, y, width, y + 0.13f, rail);
            for (float x = 0.9f; x < width; x += 1.85f)
                pen.Box(x - 0.09f, 0.0f, x + 0.09f, 1.15f, Mix(rail, kHigh, 0.25f), 0.06f);

            // Your shells come from a box.
            for (int i = 0; i < 4; ++i)
                pen.Box(1.02f + 0.25f * static_cast<float>(i), 0.5f, 1.2f + 0.25f * static_cast<float>(i), i % 2 == 0 ? 0.96f : 0.9f, Mix(near, ManifoldTheme::Accent, 0.4f), 0.09f);
            pen.Box(0.95f, 0.0f, 2.05f, 0.72f, Mix(near, kWood, 0.9f), 0.06f);
            pen.Box(0.95f, 0.32f, 2.05f, 0.4f, Mix(near, kHigh, 0.3f));

            // The lanterns hang on a cable between two poles.
            for (const float x : { kPole, width - kPole })
                pen.Box(x - 0.09f, 0.0f, x + 0.09f, kTall + 0.15f, kWood, 0.06f);
            pen.List->AddBezierQuadratic(pen.At(kPole, kTall), pen.At(width / 2.0f, kTall - 2.0f * kSag), pen.At(width - kPole, kTall), ImGui::GetColorU32(kWood), std::max(0.06f * pen.Unit.x, 1.0f), 24);
            for (int i = 0; i < kMagazine; ++i)
            {
                const float share = (static_cast<float>(i) + 0.5f) / kMagazine;
                const float y = kTall - 4.0f * kSag * share * (1.0f - share);
                const float x = hook(i) + 0.14f * (Swing(0.13f, static_cast<float>(i) * 0.17f) - 0.5f);
                const float glow = light[i];
                pen.List->AddQuadFilled(pen.At(x - 0.3f, y - 0.9f), pen.At(x + 0.3f, y - 0.9f), pen.At(hook(i) + 2.0f, 0.0f), pen.At(hook(i) - 2.0f, 0.0f), ImGui::GetColorU32(WithAlpha(kGlow, 0.035f * glow)));
                Lamplight(pen, x, y - 0.8f, 2.4f, 2.4f, WithAlpha(kGlow, 0.30f * glow));
                pen.Line(hook(i), y, x, y - 0.35f, 0.05f, kWood);
                pen.Box(x - 0.27f, y - 1.25f, x + 0.27f, y - 0.35f, Mix(Mix(kHigh, kGlow, 0.14f), kGlow, glow), 0.27f);
                pen.Box(x - 0.13f, y - 1.08f, x + 0.13f, y - 0.5f, WithAlpha(ManifoldTheme::Text, 0.5f * glow), 0.13f);
                pen.Box(x - 0.27f, y - 0.57f, x + 0.27f, y - 0.35f, Mix(kWood, kGlow, 0.12f + 0.2f * glow), 0.12f, ImDrawFlags_RoundCornersTop);
            }
            // A moth at every other one.
            for (const int i : { 1, 3 })
            {
                const float offset = static_cast<float>(i) * 0.2f;
                pen.Disc(hook(i) + 1.6f * Swing(0.13f, offset) - 0.8f, 6.3f + 0.8f * Swing(0.29f, offset), 0.06f, WithAlpha(ManifoldTheme::Text, 0.75f * light[i]), 0.045f);
            }
            Ground(pen, width, view.Depth);
            for (int i = 0; i < kMagazine; ++i)
                Lamplight(pen, hook(i), 0.0f, 2.4f, 0.55f, WithAlpha(kGlow, 0.22f * light[i]));
            // The lane is measured out in chalk.
            for (float x = 1.0f; x < width; x += 1.0f)
            {
                const float tall = std::fmod(x, 4.0f) == 3.0f ? 0.13f : 0.06f;
                pen.Box(x - 0.04f, -tall, x + 0.04f, 0.0f, WithAlpha(ManifoldTheme::Text, 0.3f));
            }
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
