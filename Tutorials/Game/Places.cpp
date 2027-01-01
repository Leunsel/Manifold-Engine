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

        // A tower that broke off at the top. It has no light edge anywhere: only what you can stand on has one.
        void RuinWall(const Pen& pen, float left, float right, float top, const ImVec4& stone, int seed)
        {
            const int parts = static_cast<int>((right - left) / 0.75f);
            const float wide = (right - left) / static_cast<float>(parts);
            pen.Box(left, 0.0f, right, top - 1.8f, stone);
            for (int i = 0; i < parts; ++i)
                pen.Box(left + wide * static_cast<float>(i), top - 1.9f, left + wide * static_cast<float>(i + 1), top - 0.45f * std::floor(4.0f * Scatter(seed + i)), stone);
            const ImVec4 worn = Mix(stone, ManifoldTheme::Text, 0.05f);
            for (int i = 0; i < 9; ++i)
            {
                const float x = left + 0.3f + (right - left - 1.3f) * Scatter(seed + i + 20);
                const float y = 3.2f + 0.45f * std::floor((top - 5.6f) * Scatter(seed + i + 40) / 0.45f);
                pen.Box(x, y, x + 0.7f, y + 0.3f, worn);
            }
        }

        void RuinIvy(const Pen& pen, float x, float y, float length, const ImVec4& color)
        {
            const float sway = 0.35f * (Swing(0.11f, x * 0.07f) - 0.5f);
            const int leaves = static_cast<int>(length / 0.33f);
            for (int i = 0; i < leaves; ++i)
            {
                const float along = static_cast<float>(i) / static_cast<float>(leaves);
                const float side = i % 2 == 0 ? 1.0f : -1.0f;
                const float stem = x + sway * along * along * length * 0.4f;
                const float size = (0.34f - 0.13f * along) * pen.Unit.y;
                pen.List->AddEllipseFilled(pen.At(stem + side * 0.17f, y - length * along), ImVec2(size, size * 0.55f), ImGui::GetColorU32(color), side * 0.9f, 6);
            }
        }

        // A window of someone who lives here. With the light on he looks where you go.
        void RuinRoom(const Pen& pen, float x, float y, bool light, bool cheers, float you, const ImVec4& stone)
        {
            constexpr float kHalf = 0.62f;
            constexpr float kTall = 1.9f;
            constexpr ImVec4 kWarm(1.0f, 0.74f, 0.38f, 1.0f);
            pen.Box(x - kHalf - 0.16f, y - 0.16f, x + kHalf + 0.16f, y + kTall + 0.16f, Mix(stone, ManifoldTheme::Text, 0.09f), kHalf + 0.16f, ImDrawFlags_RoundCornersTop);
            const ImVec4 dark = Mix(stone, ImVec4(0.0f, 0.0f, 0.0f, 1.0f), 0.55f);
            pen.Box(x - kHalf, y, x + kHalf, y + kTall, light ? Mix(stone, kWarm, 0.85f) : dark, kHalf, ImDrawFlags_RoundCornersTop);
            if (!light)
                return;
            const float look = std::clamp((you - x) * 0.15f, -1.0f, 1.0f);
            const float up = y + (cheers ? 0.35f * Swing(0.9f, x * 0.13f) : 0.06f * Swing(0.3f, x * 0.1f));
            pen.Box(x - 0.36f, y, x + 0.36f, up + 0.75f, dark, 0.34f, ImDrawFlags_RoundCornersTop);
            for (const float side : { -1.0f, 1.0f })
            {
                pen.Line(x + side * 0.14f, up + 0.7f, x + side * 0.3f + 0.08f * look, up + 1.08f, 0.07f, dark);
                pen.Disc(x + side * 0.15f + 0.1f * look, up + 0.44f, 0.09f, ManifoldTheme::Text);
            }
        }

        // Level 2, the way up to the locked door.
        void Ruins(const Pen& pen, const View& view)
        {
            constexpr Air kAir{ ImVec4(0.065f, 0.050f, 0.125f, 1.0f), ImVec4(0.245f, 0.140f, 0.235f, 1.0f) };
            constexpr ImVec4 kStone(0.085f, 0.068f, 0.130f, 1.0f);
            constexpr float kMoonSide = 23.0f;
            // ∑ The moon stands where the bridge to the last platform is missing, behind the one who sits on what is left of it.
            Sky(pen, view.Width, view.Top, kAir, view.Shift, ImVec2(kMoonSide / view.Width, 0.60f), 0.17f);
            // Far away: hills, and the arches the bridge goes on with.
            const ImVec4 far = Mix(kAir.Low, ManifoldTheme::Text, 0.03f);
            const float drift = view.Shift * 0.35f;
            for (const float x : { 3.0f, 26.0f, 39.0f })
                pen.Disc(x + drift, 0.0f, 9.0f, far, 3.0f + 0.05f * x);
            for (int i = 0; i < 5; ++i)
            {
                const float x = 20.6f + 3.4f * static_cast<float>(i) + drift;
                pen.Box(x - 0.3f, 0.0f, x + 0.3f, 6.2f, far);
                pen.Bow(x + 0.1f, 4.0f, x + 1.7f, 7.8f, x + 3.3f, 4.0f, 0.5f, far);
            }
            pen.Box(20.0f + drift, 6.0f, view.Width, 6.6f, far);

            // What is left of the castle: three broken towers, a pier of the bridge, the last tower and the gatehouse.
            RuinWall(pen, 11.0f, 14.0f, 8.6f, kStone, 9);
            RuinWall(pen, -0.2f, 5.6f, 11.2f, kStone, 3);
            RuinWall(pen, 6.7f, 11.8f, 13.4f, kStone, 14);
            RuinWall(pen, 13.6f, 20.4f, 15.2f, kStone, 25);
            pen.Box(22.3f, 0.0f, 23.7f, 9.6f, kStone);
            for (const float side : { -1.0f, 1.0f })
                pen.Tip(kMoonSide + side * 0.6f, 7.4f, kMoonSide + side * 0.6f, 9.6f, kMoonSide + side * 1.4f, 9.6f, kStone);
            pen.Box(32.0f, 0.0f, 35.0f, 4.6f, kStone);
            pen.Box(28.7f, 0.0f, 32.3f, 16.9f, kStone);
            constexpr ImVec4 kSlate(0.150f, 0.135f, 0.235f, 1.0f);
            const float wave = 0.16f * (Swing(0.3f) - 0.5f);
            pen.Line(30.5f, 18.4f, 30.5f, 19.7f, 0.07f, kSlate);
            pen.Tip(30.5f, 19.65f, 30.5f, 19.0f, 31.9f, 19.3f + wave, Mix(kStone, ManifoldTheme::Accent, 0.6f));
            pen.Tip(28.1f, 16.7f, 32.9f, 16.7f, 30.5f, 18.9f, kSlate);
            pen.Tip(28.1f, 16.7f, 29.6f, 16.7f, 30.5f, 18.9f, Mix(kSlate, ManifoldTheme::Text, 0.12f));
            pen.Box(34.4f, 0.0f, view.Width, 6.2f, kStone);
            for (int i = 0; i < 4; ++i)
                pen.Box(34.4f + 1.6f * static_cast<float>(i), 6.1f, 35.3f + 1.6f * static_cast<float>(i), 7.0f, kStone);

            constexpr struct
            {
                float X;
                float Y;
            } kRooms[kLamps] = { { 12.7f, 4.9f }, { 2.9f, 7.0f }, { 9.1f, 8.8f }, { 19.3f, 4.4f }, { 16.2f, 10.7f }, { 30.5f, 14.4f } };
            const float you = view.Width * (0.5f - view.Shift / 2.0f);
            constexpr unsigned kAll = (1u << kLamps) - 1;
            for (int i = 0; i < kLamps; ++i)
                RuinRoom(pen, kRooms[i].X, kRooms[i].Y, (view.Game.Done >> i & 1) != 0, (view.Game.Done & kAll) == kAll, you, kStone);

            const ImVec4 leaf = Mix(kStone, ManifoldTheme::Accent, 0.22f);
            for (const ImVec2& at : { ImVec2(0.6f, 9.8f), ImVec2(5.3f, 9.2f), ImVec2(7.2f, 11.8f), ImVec2(13.9f, 13.0f), ImVec2(20.0f, 12.6f), ImVec2(22.5f, 6.9f), ImVec2(29.1f, 8.7f), ImVec2(35.0f, 6.0f) })
                RuinIvy(pen, at.x, at.y, 1.6f + 1.8f * Scatter(static_cast<int>(at.x)), leaf);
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
