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
                Glow(pen, x, y - 0.8f, 2.4f, 2.4f, WithAlpha(kGlow, 0.30f * glow));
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
                Glow(pen, hook(i), 0.0f, 2.4f, 0.55f, WithAlpha(kGlow, 0.22f * light[i]));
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

        // How one of the two camps of level 3 feels. Everything that belongs to it shows that.
        enum class CampMood
        {
            Calm,
            Awake,
            Angry,
            Asleep
        };

        constexpr float kCampPi = 3.14159265f;
        constexpr ImVec4 kCampDark(0.040f, 0.043f, 0.085f, 1.0f);
        constexpr ImVec4 kCampLight(1.0f, 0.82f, 0.48f, 1.0f);
        constexpr ImVec4 kCampCap(0.245f, 0.130f, 0.200f, 1.0f);
        constexpr ImVec4 kCampLeaf(0.265f, 0.150f, 0.115f, 1.0f);

        // The same for a beam with that rim.
        void CampShine(const Pen& pen, const ImVec2& middle, const ImVec2* rim, int count, const ImVec4& color)
        {
            const ImVec2 white = ImGui::GetFontTexUvWhitePixel();
            pen.List->PrimReserve((count - 1) * 3, count + 1);
            const unsigned first = pen.List->_VtxCurrentIdx;
            for (int i = 1; i < count; ++i)
            {
                for (const unsigned index : { first, first + i, first + i + 1 })
                    pen.List->PrimWriteIdx(static_cast<ImDrawIdx>(index));
            }
            pen.List->PrimWriteVtx(pen.At(middle.x, middle.y), white, ImGui::GetColorU32(color));
            for (int i = 0; i < count; ++i)
                pen.List->PrimWriteVtx(pen.At(rim[i].x, rim[i].y), white, ImGui::GetColorU32(WithAlpha(color, 0.0f)));
        }

        // Grass as high as trees on both sides, bent towards the middle.
        void CampGrass(const Pen& pen, const View& view, int count, float low, float high, const ImVec4& color, int seed, float move)
        {
            const float middle = view.Width / 2.0f;
            const float wind = view.Game.Angry ? 0.9f : 0.3f;
            const ImU32 fill = ImGui::GetColorU32(color);
            for (int i = 0; i < count; ++i)
            {
                const float x = view.Width * (static_cast<float>(i) + Scatter(seed + i)) / static_cast<float>(count) + move;
                const float away = (x - middle) / middle;
                const float height = (low + high * away * away) * (0.7f + 0.5f * Scatter(seed + i + 40));
                if (height < 1.0f)
                    continue;
                const float half = 0.2f + 0.04f * height;
                const float lean = (wind * (Swing(view.Game.Angry ? 0.6f : 0.14f, x * 0.06f) - 0.5f) - 0.5f * away) * height * 0.45f;
                pen.List->PathLineTo(pen.At(x - half, 0.0f));
                pen.List->PathBezierQuadraticCurveTo(pen.At(x - half * 1.2f, height * 0.6f), pen.At(x + lean, height), 6);
                pen.List->PathBezierQuadraticCurveTo(pen.At(x + half * 1.2f, height * 0.6f), pen.At(x + half, 0.0f), 6);
                pen.List->PathFillConcave(fill);
            }
        }

        // Two windows of a house, and they look like the one who lives in it.
        void CampWindows(const Pen& pen, float x, float y, CampMood mood, const ImVec4& wall)
        {
            constexpr float kRadius = 0.34f;
            for (const float side : { -1.0f, 1.0f })
            {
                const float at = x + side * 0.6f;
                if (mood == CampMood::Asleep)
                {
                    pen.Bow(at - 0.32f, y, at, y - 0.3f, at + 0.32f, y, 0.1f, kCampDark);
                    continue;
                }
                pen.Disc(at, y, kRadius * 1.25f, kCampDark);
                pen.Disc(at, y, kRadius, Mix(wall, kCampLight, mood == CampMood::Calm ? 0.55f : 0.8f));
                if (mood == CampMood::Angry)
                {
                    // The shutters hang like brows.
                    pen.Tip(at + side * 0.5f, y + 0.46f, at - side * 0.47f, y + 0.46f, at - side * 0.47f, y - 0.02f, wall);
                    pen.Line(at + side * 0.5f, y + 0.42f, at - side * 0.44f, y - 0.02f, 0.15f, kCampDark);
                }
                else
                {
                    pen.Line(at - kRadius, y, at + kRadius, y, 0.07f, kCampDark);
                    pen.Line(at, y - kRadius, at, y + kRadius, 0.07f, kCampDark);
                }
                Glow(pen, at, y, 1.1f, 1.1f, WithAlpha(kCampLight, mood == CampMood::Calm ? 0.12f : 0.2f));
            }
        }

        void CampToadstool(const Pen& pen, float x, CampMood mood)
        {
            constexpr ImVec4 kStem(0.115f, 0.113f, 0.185f, 1.0f);
            constexpr float kBrim = 4.35f;
            constexpr float kHalf = 3.5f;
            pen.Box(x - 1.3f, 0.0f, x + 1.3f, kBrim, kStem);
            pen.Disc(x, 0.0f, 1.75f, kStem, 0.7f);
            pen.Disc(x, kBrim, kHalf, Mix(kStem, kCampDark, 0.5f), 0.42f);
            pen.List->PathEllipticalArcTo(pen.At(x, kBrim), ImVec2(kHalf * pen.Unit.x, 2.7f * pen.Unit.y), 0.0f, kCampPi, 2.0f * kCampPi);
            pen.List->PathFillConvex(ImGui::GetColorU32(kCampCap));
            const ImVec4 spot = Mix(kCampCap, ManifoldTheme::Text, 0.14f);
            pen.Disc(x - 1.7f, kBrim + 0.9f, 0.4f, spot, 0.32f);
            pen.Disc(x - 0.5f, kBrim + 2.1f, 0.55f, spot, 0.28f);
            pen.Disc(x + 1.5f, kBrim + 1.75f, 0.3f, spot, 0.22f);
            pen.Disc(x + 2.6f, kBrim + 0.5f, 0.34f, spot, 0.28f);
            CampWindows(pen, x + 0.5f, kBrim + 0.95f, mood, kCampCap);
        }

        // A fallen leaf over a twig, with two holes that somebody bit into it.
        void CampTent(const Pen& pen, float x, CampMood mood)
        {
            constexpr ImVec4 kTwig(0.150f, 0.115f, 0.135f, 1.0f);
            constexpr float kPeak = 7.2f;
            pen.Bow(x + 0.1f, kPeak - 0.4f, x - 1.3f, kPeak + 1.0f, x - 3.0f, kPeak - 1.9f, 0.15f, kTwig);
            pen.Bow(x, kPeak - 0.3f, x + 0.1f, kPeak + 0.4f, x + 0.5f, kPeak + 0.6f, 0.13f, kCampLeaf);
            for (const float side : { 1.0f, -1.0f })
            {
                const ImVec4 half = side < 0.0f ? kCampLeaf : Mix(kCampLeaf, kCampDark, 0.3f);
                constexpr ImVec2 kEdge[] = { { 0.95f, 5.3f }, { 1.45f, 5.2f }, { 1.75f, 3.2f }, { 2.3f, 3.1f }, { 2.45f, 1.3f }, { 3.0f, 1.0f }, { 2.5f, 0.0f } };
                constexpr ImVec2 kBulge[] = { { 0.75f, 6.5f }, { 1.3f, 5.1f }, { 2.0f, 4.2f }, { 2.1f, 3.0f }, { 2.75f, 2.1f }, { 2.8f, 1.0f }, { 2.9f, 0.3f } };
                pen.List->PathLineTo(pen.At(x, kPeak));
                for (int i = 0; i < 7; ++i)
                    pen.List->PathBezierQuadraticCurveTo(pen.At(x + side * kBulge[i].x, kBulge[i].y), pen.At(x + side * kEdge[i].x, kEdge[i].y), 5);
                pen.List->PathLineTo(pen.At(x, 0.0f));
                pen.List->PathFillConcave(ImGui::GetColorU32(half));
                for (const float y : { 3.5f, 1.7f })
                    pen.Bow(x, y + 1.0f, x + side * 0.9f, y + 0.5f, x + side * (3.1f - y * 0.42f), y - 0.5f, 0.07f, Mix(half, kCampDark, 0.35f));
            }
            pen.Line(x, kPeak - 0.2f, x, 3.6f, 0.09f, Mix(kCampLeaf, kCampDark, 0.5f));
            pen.Tip(x - 1.35f, 0.0f, x, 3.9f, x + 1.35f, 0.0f, kCampDark);
            CampWindows(pen, x, kPeak - 2.4f, mood, kCampLeaf);
        }

        // A bell flower that shines on the grass below it, and at you when they know about you.
        void CampLamp(const Pen& pen, float x, float y, const ImVec2& you, CampMood mood)
        {
            constexpr ImVec4 kBell(0.330f, 0.310f, 0.520f, 1.0f);
            const bool looks = mood == CampMood::Awake || mood == CampMood::Angry;
            ImVec2 way = looks ? ImVec2(you.x - x, you.y - y) : ImVec2(0.5f * (Swing(0.17f, x * 0.1f) - 0.5f), -y);
            const float length = std::max(std::sqrt(way.x * way.x + way.y * way.y), 0.1f);
            way = ImVec2(way.x / length, way.y / length);
            // Along the flower and across it.
            const auto part = [&](float along, float across) { return ImVec2(x + way.x * along - way.y * across, y + way.y * along + way.x * across); };
            const auto tip = [&](const ImVec2& a, const ImVec2& b, const ImVec2& c) { pen.Tip(a.x, a.y, b.x, b.y, c.x, c.y, kBell); };
            pen.Line(x, y + 0.9f, x, y, 0.07f, kCampDark);
            pen.Disc(x, y, 0.24f, kBell);
            if (mood == CampMood::Asleep)
            {
                // A bud again.
                tip(part(0.05f, 0.23f), part(0.85f, 0.0f), part(0.05f, -0.23f));
                return;
            }
            const ImVec4 light = mood == CampMood::Angry ? Mix(kCampLight, ManifoldTheme::Error, 0.5f) : kCampLight;
            const float wide = length * (mood == CampMood::Angry ? 0.15f : 0.24f);
            const ImVec2 rim[] = { part(0.4f, 0.0f), part(length, wide), part(length * 1.2f, 0.0f), part(length, -wide), part(0.4f, 0.0f) };
            CampShine(pen, part(0.4f + length * 0.2f, 0.0f), rim, 5, WithAlpha(light, looks ? 0.29f : 0.24f));
            const ImVec2 mouth = part(0.52f, 0.0f);
            Glow(pen, mouth.x, mouth.y, 1.5f, 1.5f, WithAlpha(light, 0.3f));
            pen.Disc(mouth.x, mouth.y, 0.25f, kCampLight);
            const ImVec2 bell[] = { part(0.0f, -0.24f), part(0.0f, 0.24f), part(0.5f, 0.33f), part(0.5f, -0.33f) };
            pen.List->AddQuadFilled(pen.At(bell[0].x, bell[0].y), pen.At(bell[1].x, bell[1].y), pen.At(bell[2].x, bell[2].y), pen.At(bell[3].x, bell[3].y), ImGui::GetColorU32(kBell));
            for (const float across : { -0.22f, 0.0f, 0.22f })
                tip(part(0.48f, across - 0.13f), part(0.7f, across * 1.9f), part(0.48f, across + 0.13f));
        }

        // Level 3, where two wait for you: a clearing in the high grass with one of them at home on either side.
        void Clearing(const Pen& pen, const View& view)
        {
            constexpr Air kAir{ ImVec4(0.030f, 0.036f, 0.090f, 1.0f), ImVec4(0.100f, 0.125f, 0.255f, 1.0f) };
            constexpr ImVec4 kMoonlight(0.72f, 0.76f, 0.90f, 1.0f);
            const float middle = view.Width / 2.0f;
            const auto mood = [&view](int who) { return (view.Game.Done >> who & 1) != 0 ? CampMood::Asleep : view.Game.Angry ? CampMood::Angry : view.Field.Alarm != 0 ? CampMood::Awake : CampMood::Calm; };
            const bool seen = view.You.X > -2.0f && view.You.X < view.Width + 2.0f && view.You.Y > -2.0f && view.You.Y < view.Top;
            const ImVec2 you = seen ? ImVec2(view.You.X, view.You.Y + 0.8f) : ImVec2(middle, 0.8f);
            Sky(pen, view.Width, view.Top, kAir, view.Shift, ImVec2(0.5f, 0.68f), 0.105f);
            CampGrass(pen, view, 26, 1.2f, 6.0f, Mix(kAir.Low, ManifoldTheme::Text, 0.03f), 900, view.Shift * 0.3f);
            Glow(pen, middle, 0.0f, 8.5f, 4.5f, WithAlpha(kMoonlight, 0.22f));
            CampGrass(pen, view, 18, -0.6f, 6.5f, Mix(kAir.Low, kAir.High, 0.6f), 960, view.Shift * 0.6f);
            CampToadstool(pen, 2.1f, mood(0));
            CampTent(pen, 21.7f, mood(1));
            CampLamp(pen, 5.3f, 3.45f, you, mood(0));
            CampLamp(pen, 18.7f, 4.45f, you, mood(1));
            Ground(pen, view.Width, view.Depth);
            Glow(pen, middle, -0.07f, 5.0f, 0.1f, WithAlpha(kMoonlight, 0.5f));
            if (!view.Game.Angry)
            {
                Fireflies(pen, view.Width, view.Top);
                return;
            }
            // The wind has come up, and the fireflies are gone.
            for (int i = 0; i < 9; ++i)
            {
                const float along = Phase(0.16f + 0.08f * Scatter(i + 31), Scatter(i + 32));
                const Pen leaf = pen.From((view.Width + 2.0f) * along - 1.0f, view.Top * (0.54f + 0.32f * Scatter(i + 33)) + 0.5f * Swing(0.5f, Scatter(i + 34)), 1.0f, 2.0f * Swing(0.8f, Scatter(i + 35)) - 1.0f);
                const ImVec4 color = Mix(kCampLeaf, ManifoldTheme::Warning, 0.3f);
                leaf.Disc(0.0f, 0.0f, 0.26f, color, 0.17f);
                leaf.Tip(0.08f, 0.17f, 0.46f, 0.0f, 0.08f, -0.17f, color);
                leaf.Line(-0.48f, 0.1f, 0.2f, 0.0f, 0.05f, kCampLeaf);
            }
        }

        void ClearingFront(const Pen&, const View&)
        {
        }

        // Level 4, the court of King Mumble. He trusts nobody: every door is shut and watched, the moon may only look in through a
        // keyhole, and his throne is a padlock.
        constexpr float kThrone = 19.5f;
        constexpr ImVec4 kCourtDark(0.085f, 0.040f, 0.072f, 1.0f);
        constexpr ImVec4 kCourtWall(0.170f, 0.080f, 0.125f, 1.0f);
        constexpr ImVec4 kCourtBrass(0.420f, 0.290f, 0.190f, 1.0f);
        constexpr ImVec4 kCourtMoon(0.930f, 0.920f, 0.820f, 1.0f);

        void CourtKeyhole(const Pen& pen, float x, float y, float size, float tall, const ImVec4& color)
        {
            pen.Disc(x, y, size, color);
            pen.List->AddQuadFilled(pen.At(x - size * 0.45f, y), pen.At(x + size * 0.45f, y), pen.At(x + size * 0.75f, y - tall), pen.At(x - size * 0.75f, y - tall), ImGui::GetColorU32(color));
        }

        void CourtWindow(const Pen& pen, float shift)
        {
            constexpr float kX = 10.6f;
            constexpr float kY = 8.6f;
            constexpr ImVec4 kNight(0.060f, 0.110f, 0.170f, 1.0f);
            Glow(pen, kX, kY, 4.0f, 4.0f, WithAlpha(kCourtMoon, 0.14f));
            CourtKeyhole(pen, kX, kY, 2.36f, 4.0f, Mix(kCourtWall, kCourtMoon, 0.12f));
            CourtKeyhole(pen, kX, kY, 2.1f, 3.8f, kNight);
            for (int i = 0; i < 9; ++i)
            {
                const float y = kY + 1.5f - 4.6f * Scatter(i + 100);
                const float x = kX + (y > kY - 1.0f ? 2.6f : 1.5f) * (Scatter(i + 40) - 0.5f);
                pen.Disc(x, y, 0.045f, WithAlpha(ManifoldTheme::Text, 0.25f + 0.5f * Swing(0.15f, Scatter(i))));
            }
            const float x = kX + 0.35f + 0.25f * shift;
            pen.Disc(x, kY + 0.2f, 1.3f, WithAlpha(kCourtMoon, 0.06f));
            pen.Disc(x, kY + 0.2f, 1.0f, Mix(kCourtMoon, kNight, 0.08f));
            pen.Disc(x - 0.35f, kY + 0.45f, 0.2f, Mix(kCourtMoon, kNight, 0.18f));
            pen.Disc(x + 0.35f, kY, 0.28f, Mix(kCourtMoon, kNight, 0.18f));
            pen.Disc(x - 0.2f, kY - 0.35f, 0.14f, Mix(kCourtMoon, kNight, 0.18f));
        }

        // What the moon lets in through it.
        void CourtBeam(const Pen& pen)
        {
            for (int i = 0; i < 4; ++i)
            {
                const float wide = 0.35f * static_cast<float>(i);
                pen.List->AddQuadFilled(pen.At(9.6f - wide * 0.3f, 4.8f), pen.At(11.6f + wide * 0.3f, 4.8f), pen.At(10.0f + wide, 0.0f), pen.At(5.6f - wide, 0.0f), ImGui::GetColorU32(WithAlpha(kCourtMoon, 0.014f)));
            }
        }

        // Somebody looks out of the hatch. Afraid, he shuts his eyes.
        void CourtDoor(const Pen& pen, float x, float top, int locks, float look, bool afraid)
        {
            constexpr float kHalf = 1.1f;
            const ImVec4 frame = Mix(kCourtWall, ManifoldTheme::Text, 0.05f);
            const ImVec4 wood = Mix(kCourtDark, kCourtWall, 0.45f);
            const ImVec4 brass = Mix(kCourtWall, kCourtBrass, 0.6f);
            pen.Box(x - kHalf - 0.22f, 0.0f, x + kHalf + 0.22f, top - kHalf, frame);
            pen.Disc(x, top - kHalf, kHalf + 0.22f, frame);
            pen.Box(x - kHalf, 0.0f, x + kHalf, top - kHalf, wood);
            pen.Disc(x, top - kHalf, kHalf, wood);
            for (const float plank : { -0.37f, 0.37f })
                pen.Line(x + plank, 0.0f, x + plank, top - 0.2f, 0.05f, Mix(wood, kCourtDark, 0.6f));
            const float hatch = top - 1.15f;
            pen.Box(x - 0.56f, hatch - 0.26f, x + 0.56f, hatch + 0.26f, brass, 0.12f);
            pen.Box(x - 0.47f, hatch - 0.18f, x + 0.47f, hatch + 0.18f, Mix(kCourtDark, ImVec4(0.0f, 0.0f, 0.0f, 1.0f), 0.5f), 0.09f);
            const bool shut = afraid || Phase(0.17f, Scatter(locks + 60)) < 0.03f;
            for (const float side : { -0.2f, 0.2f })
            {
                if (shut)
                    pen.Line(x + side - 0.11f, hatch, x + side + 0.11f, hatch, 0.05f, WithAlpha(ManifoldTheme::CodeLabel, 0.5f));
                else
                {
                    pen.Disc(x + side, hatch, 0.13f, Mix(wood, ManifoldTheme::CodeLabel, 0.62f));
                    pen.Disc(x + side + 0.06f * look, hatch - 0.01f, 0.06f, kCourtDark);
                }
            }
            // One lock is never enough.
            for (int i = 0; i < locks; ++i)
            {
                const float y = hatch - 0.75f - 0.52f * static_cast<float>(i);
                const float at = x + 0.74f - 0.2f * static_cast<float>(i % 2);
                pen.Ring(at, y + 0.13f, 0.12f, 0.06f, brass);
                pen.Box(at - 0.17f, y - 0.2f, at + 0.17f, y + 0.12f, brass, 0.06f);
                pen.Disc(at, y - 0.04f, 0.05f, kCourtDark);
            }
        }

        void CourtBanner(const Pen& pen, float x, float top)
        {
            constexpr float kHalf = 0.8f;
            const ImVec4 cloth(0.300f, 0.105f, 0.155f, 1.0f);
            const float low = top - 3.7f;
            const float sway = 0.14f * (Swing(0.11f, x * 0.1f) - 0.5f);
            const auto tail = [&](float half, const ImVec4& color) {
                pen.List->AddQuadFilled(pen.At(x - half, top), pen.At(x + 0.04f, top), pen.At(x + 0.04f + sway, low + 0.55f), pen.At(x - half + sway, low), ImGui::GetColorU32(color));
                pen.List->AddQuadFilled(pen.At(x, top), pen.At(x + half, top), pen.At(x + half + sway, low), pen.At(x + sway, low + 0.55f), ImGui::GetColorU32(color));
            };
            tail(kHalf, Mix(cloth, kCourtBrass, 0.5f));
            tail(kHalf - 0.12f, cloth);
            CourtKeyhole(pen, x + sway * 0.4f, top - 1.35f, 0.3f, 0.85f, Mix(cloth, kCourtBrass, 0.8f));
            pen.Box(x - kHalf - 0.18f, top - 0.07f, x + kHalf + 0.18f, top + 0.09f, kCourtBrass, 0.08f);
        }

        // The shackle springs open when he is hit, and shuts when the shield is whole.
        void CourtThrone(const Pen& pen, bool open)
        {
            const ImVec4 brass = Mix(kCourtWall, kCourtBrass, 0.62f);
            const ImVec4 steel = Mix(kCourtWall, ManifoldTheme::Text, 0.22f);
            const float lift = open ? 0.5f : 0.0f;
            constexpr float kTop = 6.1f;
            constexpr float kBend = 1.5f;
            pen.List->PathArcTo(pen.At(kThrone, kTop + 0.7f + lift), kBend * pen.Unit.x, -3.14159265f, 0.0f);
            pen.List->PathStroke(ImGui::GetColorU32(steel), 0.52f * pen.Unit.x);
            pen.Box(kThrone - kBend - 0.26f, kTop + (open ? 0.25f : -0.3f), kThrone - kBend + 0.26f, kTop + 0.72f + lift, steel);
            pen.Box(kThrone + kBend - 0.26f, kTop - 0.3f, kThrone + kBend + 0.26f, kTop + 0.72f + lift, steel);
            pen.Box(kThrone - 3.8f, 0.0f, kThrone + 3.8f, 0.24f, Mix(kCourtWall, ManifoldTheme::Text, 0.08f), 0.08f);
            pen.Box(kThrone - 3.3f, 0.1f, kThrone + 3.3f, kTop, brass, 0.85f);
            pen.Box(kThrone - 2.96f, 0.1f, kThrone + 2.96f, kTop - 0.35f, kCourtDark, 0.6f);
            for (const float side : { -1.0f, 1.0f })
            {
                for (const float y : { 1.2f, kTop - 0.45f })
                    pen.Disc(kThrone + side * 3.13f, y, 0.08f, Mix(brass, kCourtMoon, 0.35f));
            }
        }

        // The edge of a key goes along the floor, and a spark along the key.
        void CourtFloor(const Pen& pen, float width, float depth)
        {
            const ImVec4 stone(0.090f, 0.075f, 0.100f, 1.0f);
            const ImVec4 line = Mix(stone, ManifoldTheme::Accent, 0.24f);
            pen.Box(0.0f, -depth, width, 0.0f, stone);
            constexpr float kLong = 1.5f;
            const float low = -depth * 0.84f;
            const float high = -depth * 0.36f;
            const float inner = -depth * 0.62f;
            for (float x = 0.0f; x < width; x += kLong)
            {
                const ImVec2 edge[] = { pen.At(x, low), pen.At(x + 0.3f, low), pen.At(x + 0.3f, high), pen.At(x + 1.2f, high), pen.At(x + 1.2f, inner), pen.At(x + 0.75f, inner) };
                pen.List->AddPolyline(edge, 6, ImGui::GetColorU32(line), 0.06f * pen.Unit.x);
                pen.Line(x + 0.3f, low, x + kLong, low, 0.06f, line);
            }
            pen.Disc(width * Phase(0.03f), low, 0.08f, ManifoldTheme::Accent);
            pen.Box(0.0f, -0.15f, width, 0.0f, Mix(stone, ManifoldTheme::Accent, 0.34f));
        }

        void Court(const Pen& pen, const View& view)
        {
            const ImU32 high = ImGui::GetColorU32(kCourtDark);
            const ImU32 low = ImGui::GetColorU32(kCourtWall);
            pen.List->AddRectFilledMultiColor(pen.At(0.0f, view.Top), pen.At(view.Width, 0.0f), high, high, low, low);
            for (int i = 0; i < 14; ++i)
            {
                const float row = std::floor(10.0f * Scatter(i + 60));
                const float x = 1.3f * std::floor(18.0f * Scatter(i + 20)) + (std::fmod(row, 2.0f) > 0.0f ? 0.65f : 0.0f);
                const float y = 4.9f + 0.64f * row;
                pen.Box(x, y, x + 1.18f, y + 0.52f, WithAlpha(ManifoldTheme::Text, 0.022f), 0.08f);
            }
            CourtWindow(pen, view.Shift);
            const bool hit = view.Game.Done != 0;
            // They follow your shot, or you.
            float watched = view.Width * (0.5f - view.Shift * 0.5f);
            for (const Shot& shot : view.Field.Shots)
            {
                if (shot.Side != 0 && shot.X > 0.0f && shot.X < view.Width)
                    watched = shot.X;
            }
            constexpr struct
            {
                float X;
                float Top;
                int Locks;
            } kDoors[] = { { 2.0f, 3.3f, 2 }, { 6.2f, 4.0f, 4 }, { 10.3f, 3.2f, 1 }, { 14.2f, 3.7f, 3 } };
            for (const auto& door : kDoors)
                CourtDoor(pen, door.X, door.Top, door.Locks, std::clamp((watched - door.X) * 0.5f, -1.0f, 1.0f), hit);
            CourtBeam(pen);
            CourtBanner(pen, kThrone - 3.4f, view.Top - 1.4f);
            CourtBanner(pen, kThrone + 3.4f, view.Top - 1.4f);
            CourtThrone(pen, hit);
            CourtFloor(pen, view.Width, view.Depth);
        }

        void CourtFront(const Pen&, const View&)
        {
        }

        // Level 5, the meadow of the hive. Everybody is small here: the flowers are the trees and the hive is the castle.
        constexpr ImVec4 kHiveAmber(0.95f, 0.66f, 0.22f, 1.0f);

        // A hive of straw rings around the middle of the pen, 15 wide and 10 high. Every round it loses lets it lean a little more.
        void Skep(const Pen& pen, float lean, const ImVec4& low, const ImVec4& high)
        {
            constexpr float kHalf[] = { 7.2f, 7.45f, 7.35f, 6.95f, 6.3f, 5.35f, 4.05f, 1.7f };
            constexpr float kRing = 1.2f;
            const int rings = static_cast<int>(std::size(kHalf));
            // ∑ A line of whole pixels takes half the vertices.
            const float thread = std::max(std::round(pen.Unit.x * 0.05f), 1.0f);
            for (int i = 0; i < rings; ++i)
            {
                const float y = kRing * static_cast<float>(i);
                const float x = lean * y * y;
                const ImVec4 straw = Mix(low, high, static_cast<float>(i) / static_cast<float>(rings - 1));
                pen.Box(x - kHalf[i], y, x + kHalf[i], y + kRing * 1.15f, Mix(straw, low, 0.6f), kRing * 0.57f);
                pen.Box(x - kHalf[i] + 0.05f, y + 0.16f, x + kHalf[i] - 0.05f, y + kRing * 1.15f, straw, kRing * 0.5f);
                // The stitches that hold the straw.
                const int stitches = static_cast<int>(kHalf[i] * 1.5f);
                for (int k = 1; k < stitches; ++k)
                {
                    const float at = x - kHalf[i] + 2.0f * kHalf[i] * (static_cast<float>(k) + 0.3f * static_cast<float>(i % 2)) / static_cast<float>(stitches);
                    pen.List->AddLine(pen.At(at - 0.12f, y + 0.4f), pen.At(at + 0.12f, y + 1.05f), ImGui::GetColorU32(Mix(straw, low, 0.55f)), thread);
                }
            }
        }

        // A stem that sways. Where its head is comes back.
        ImVec2 MeadowStem(const Pen& pen, float x, float tall, float lean, const ImVec4& color)
        {
            const float tip = x + lean + 0.3f * (Swing(0.09f, x * 0.13f) - 0.5f);
            pen.Bow(x, 0.0f, x - lean * 0.3f, tall * 0.6f, tip, tall, 0.14f, color);
            for (const float side : { -1.0f, 1.0f })
            {
                const float y = tall * (0.27f + 0.08f * side);
                pen.Tip(x, y - 0.1f, x + side * 0.45f, y + 0.45f, x + side * 0.7f, y + 0.15f, color);
                pen.Tip(x + side * 0.45f, y + 0.45f, x + side * 1.3f, y + 0.5f, x + side * 0.7f, y + 0.15f, color);
            }
            return ImVec2(tip, tall);
        }

        void MeadowDaisy(const Pen& pen, const ImVec2& at, float size, const ImVec4& petal, const ImVec4& heart)
        {
            for (int i = 0; i < 7; ++i)
            {
                const float angle = 0.8976f * static_cast<float>(i) + 0.2f;
                pen.Disc(at.x + size * 0.66f * std::cos(angle), at.y + size * 0.66f * std::sin(angle), size * 0.36f, petal);
            }
            pen.Disc(at.x, at.y, size * 0.42f, heart);
        }

        void Meadow(const Pen& pen, const View& view)
        {
            constexpr ImVec4 kHigh(0.030f, 0.038f, 0.070f, 1.0f);
            constexpr ImVec4 kLow(0.265f, 0.175f, 0.075f, 1.0f);
            constexpr ImVec4 kShade(0.078f, 0.060f, 0.050f, 1.0f);
            constexpr float kHive = 15.5f;
            const float top = view.Top;
            const ImU32 high = ImGui::GetColorU32(kHigh);
            const ImU32 low = ImGui::GetColorU32(kLow);
            pen.List->AddRectFilledMultiColor(pen.At(0.0f, top), pen.At(view.Width, 0.0f), high, high, low, low);
            for (int i = 0; i < 24; ++i)
            {
                const float x = view.Width * Scatter(i);
                const float y = top * (0.45f + 0.53f * Scatter(i + 100));
                const float size = 0.025f + 0.025f * Scatter(i + 200);
                pen.Box(x - size, y - size, x + size, y + size, WithAlpha(ManifoldTheme::Text, 0.15f + 0.45f * Scatter(i + 300) * Swing(0.13f + 0.1f * Scatter(i), Scatter(i + 400))));
            }

            // Far away live the others.
            const ImVec4 ridge = Mix(kLow, kHigh, 0.35f);
            pen.List->AddEllipseFilled(pen.At(11.0f + view.Shift * 0.25f, 0.0f), ImVec2(17.0f * pen.Unit.x, 2.5f * pen.Unit.y), ImGui::GetColorU32(ridge), 0.0f, 48);
            for (const ImVec2& far : { ImVec2(4.7f, 1.0f), ImVec2(2.9f, 0.7f) })
            {
                const Pen small = pen.From(far.x + view.Shift * 0.25f, 2.0f, far.y, far.y);
                constexpr float kHalf[] = { 1.05f, 1.0f, 0.8f, 0.48f };
                for (int i = 0; i < 4; ++i)
                    small.Box(-kHalf[i], 0.36f * static_cast<float>(i), kHalf[i], 0.36f * static_cast<float>(i) + 0.42f, Mix(ridge, kShade, 0.55f - 0.08f * static_cast<float>(i)), 0.19f);
                small.Disc(0.0f, 0.8f, 0.2f, WithAlpha(kHiveAmber, 0.6f), 0.24f);
            }

            // The hive is the only light. It breathes with the clock of their dance.
            const float lost = static_cast<float>(std::min(view.Game.Done, 3u));
            const float swap = view.Field.Swap;
            const float hum = swap > 0.0f && swap < kSwapTime ? std::sin(3.14159265f * swap / kSwapTime) : 0.0f;
            const float light = (1.0f - 0.27f * lost) * (0.88f + 0.12f * hum);
            const float lean = 0.008f * lost;
            const float middle = kHive + lean * 38.0f;
            Glow(pen, middle, 6.5f, 12.0f, 12.0f, WithAlpha(kHiveAmber, 0.34f * light));
            const Pen hive = pen.From(kHive, 0.0f);
            Skep(hive, lean, kShade, ImVec4(0.37f, 0.25f, 0.11f, 1.0f));
            Glow(pen, middle, 6.4f, 5.6f, 5.6f, WithAlpha(kHiveAmber, 0.42f * light));
            // Honey over its top, and the loop it was carried by.
            const ImVec4 honey = Mix(kShade, kHiveAmber, 0.55f);
            const Pen cap = hive.From(lean * 75.0f, 8.35f);
            cap.Ring(0.0f, 1.6f, 0.42f, 0.16f, Mix(kShade, kHiveAmber, 0.1f));
            cap.Disc(0.0f, 0.4f, 2.75f, honey, 1.2f);
            constexpr float kDrips[] = { 0.35f, 0.95f, 0.5f, 0.2f, 0.75f, 1.3f, 0.4f };
            for (int i = 0; i < 7; ++i)
            {
                const float x = 0.78f * static_cast<float>(i - 3);
                const float half = 0.24f + 0.07f * static_cast<float>(i % 3);
                cap.Box(x - half, -kDrips[i] - 0.15f * Swing(0.07f, 0.3f * static_cast<float>(i)), x + half, 0.6f, honey, half);
            }
            cap.Bow(-2.0f, 0.75f, -1.5f, 1.2f, -0.5f, 1.32f, 0.12f, WithAlpha(ManifoldTheme::Text, 0.3f));
            // The way in.
            hive.Disc(lean * 18.5f, 4.25f, 0.95f, Mix(kShade, kHiveAmber, 0.3f), 0.82f);
            hive.Disc(lean * 18.5f, 4.2f, 0.76f, kShade, 0.64f);

            // Flowers as high as trees.
            const ImVec4 green(0.095f, 0.115f, 0.075f, 1.0f);
            const ImVec4 dusk(0.34f, 0.25f, 0.18f, 1.0f);
            MeadowDaisy(pen, MeadowStem(pen, 0.9f, 5.6f, 0.4f, green), 0.95f, dusk, Mix(dusk, kHiveAmber, 0.45f));
            MeadowDaisy(pen, MeadowStem(pen, 23.3f, 6.3f, -0.5f, green), 1.0f, dusk, Mix(dusk, kHiveAmber, 0.45f));
            const ImVec2 clock = MeadowStem(pen, 6.6f, 7.3f, -0.3f, green);
            for (int i = 0; i < 14; ++i)
            {
                const float angle = 0.4488f * static_cast<float>(i);
                const float far = i % 2 == 0 ? 1.15f : 0.85f;
                const float x = clock.x + far * std::cos(angle);
                const float y = clock.y + far * std::sin(angle);
                pen.Line(clock.x, clock.y, x, y, 0.02f, WithAlpha(dusk, 0.9f));
                pen.Disc(x, y, 0.09f, Mix(dusk, ManifoldTheme::Text, 0.2f));
            }
            pen.Disc(clock.x, clock.y, 0.2f, dusk);

            Ground(pen, view.Width, view.Depth, Mix(ManifoldTheme::Accent, kHiveAmber, 0.3f));

            // Its seeds are on their way through the light.
            for (int i = 0; i < 10; ++i)
            {
                const float age = Phase(0.018f + 0.012f * Scatter(i + 900), Scatter(i + 910));
                const float x = clock.x + 17.5f * age;
                const float y = clock.y + (6.0f * Scatter(i + 920) - 3.2f) * age + 0.5f * Swing(0.11f, Scatter(i + 930));
                const float seen = std::min(age, 1.0f - age) * 4.0f;
                pen.Disc(x, y, 0.05f, WithAlpha(ManifoldTheme::CodeLabel, std::min(seen, 1.0f) * 0.7f));
            }
        }

        void MeadowFront(const Pen& pen, const View& view)
        {
            // High grass in both corners.
            constexpr ImVec4 kGrass(0.045f, 0.075f, 0.060f, 1.0f);
            for (int i = 0; i < 14; ++i)
            {
                const float in = 1.9f * Scatter(i + 940);
                const float x = i % 2 == 0 ? in : view.Width - in;
                const float tip = (0.25f - 0.35f * in) + 0.1f * Scatter(i + 950);
                pen.Tip(x - 0.12f, -view.Depth, x + 0.3f * (Swing(0.12f, x * 0.05f) - 0.5f), tip, x + 0.12f, -view.Depth, kGrass);
            }
        }

        // Level 6, the owl's forest.
        // A trunk or a bough: a bent line that gets thinner, and wide where it stands on the ground.
        void Limb(const Pen& pen, const ImVec2& from, const ImVec2& bend, const ImVec2& to, float thick, float thin, const ImVec4& color)
        {
            constexpr int kParts = 8;
            constexpr int kLanes = 4;  // both edges, each with a soft one next to it
            ImDrawList& list = *pen.List;
            const ImVec2 white = ImGui::GetFontTexUvWhitePixel();
            const ImU32 solid = ImGui::GetColorU32(color);
            const ImU32 none = ImGui::GetColorU32(WithAlpha(color, 0.0f));
            list.PrimReserve(kParts * (kLanes - 1) * 6, (kParts + 1) * kLanes);
            const unsigned first = list._VtxCurrentIdx;
            for (int i = 0; i <= kParts; ++i)
            {
                const float part = static_cast<float>(i) / kParts;
                const float t = from.y > 0.0f ? part : part * part;
                const float u = 1.0f - t;
                const float y = u * u * from.y + 2.0f * u * t * bend.y + t * t * to.y;
                const ImVec2 at = pen.At(u * u * from.x + 2.0f * u * t * bend.x + t * t * to.x, y);
                const ImVec2 way(u * (bend.x - from.x) + t * (to.x - bend.x), u * (bend.y - from.y) + t * (to.y - bend.y));
                const float far = std::max(std::sqrt(way.x * way.x + way.y * way.y), 0.01f);
                const float foot = std::max(1.0f - y / 2.6f, 0.0f);
                const float half = (thick * (1.0f + foot * foot) + (thin - thick) * t) / 2.0f * pen.Unit.x;
                const float inner = std::max(half - 0.5f, 0.0f);
                for (const float away : { -half - 0.5f, -inner, inner, half + 0.5f })
                    list.PrimWriteVtx(ImVec2(at.x - way.y / far * away, at.y - way.x / far * away), white, std::fabs(away) > half ? none : solid);
                for (int lane = 0; lane < kLanes - 1 && i > 0; ++lane)
                {
                    const int corner = i * kLanes + lane;
                    for (const int index : { corner - kLanes, corner, corner + 1, corner - kLanes, corner + 1, corner + 1 - kLanes })
                        list.PrimWriteIdx(static_cast<ImDrawIdx>(first + static_cast<unsigned>(index)));
                }
            }
        }

        // Light or mist without an edge.
        void Haze(const Pen& pen, float x, float y, float wide, float tall, const ImVec4& color)
        {
            constexpr int kRim = 20;
            ImDrawList& list = *pen.List;
            const ImVec2 white = ImGui::GetFontTexUvWhitePixel();
            const ImU32 none = ImGui::GetColorU32(WithAlpha(color, 0.0f));
            list.PrimReserve(kRim * 3, kRim + 1);
            const unsigned first = list._VtxCurrentIdx;
            list.PrimWriteVtx(pen.At(x, y), white, ImGui::GetColorU32(color));
            for (int i = 0; i < kRim; ++i)
            {
                const float angle = 2.0f * 3.14159265f * static_cast<float>(i) / kRim;
                list.PrimWriteVtx(pen.At(x + wide * std::cos(angle), y + tall * std::sin(angle)), white, none);
                for (const int corner : { 0, 1 + i, 1 + (i + 1) % kRim })
                    list.PrimWriteIdx(static_cast<ImDrawIdx>(first + static_cast<unsigned>(corner)));
            }
        }

        // Somebody lives in there. They watch from the dark and put a light on when it gets safer.
        void Hollow(const Pen& pen, float x, float y, int index, bool lit, const ImVec4& bark)
        {
            constexpr ImVec4 kLamp(1.0f, 0.80f, 0.42f, 1.0f);
            if (lit)
                Haze(pen, x, y, 2.2f, 2.4f, WithAlpha(kLamp, 0.45f));
            pen.Disc(x, y, 0.50f, Mix(bark, ManifoldTheme::Text, 0.10f), 0.64f);
            pen.Disc(x, y - 0.02f, 0.38f, lit ? kLamp : ImVec4(0.012f, 0.020f, 0.028f, 1.0f), 0.52f);
            const float offset = Scatter(index + 900);
            if (lit)
                pen.Disc(x, y - 0.32f, 0.24f, Mix(bark, kLamp, 0.15f), 0.30f + 0.04f * Swing(0.5f, offset));
            if (Phase(0.11f, offset) < 0.06f)
                return;
            const float glance = 0.05f * (Swing(0.07f, offset) - 0.5f);
            for (const float side : { -0.1f, 0.1f })
                pen.Disc(x + side + glance, y - (lit ? 0.16f : 0.02f), 0.055f, lit ? kLamp : Mix(kLamp, bark, 0.25f));
        }

        void Forest(const Pen& pen, const View& view)
        {
            constexpr Air kAir{ ImVec4(0.022f, 0.050f, 0.070f, 1.0f), ImVec4(0.085f, 0.195f, 0.225f, 1.0f) };
            constexpr ImVec4 kNear(0.016f, 0.030f, 0.040f, 1.0f);
            const float top = view.Top;
            constexpr ImVec4 kPale(0.90f, 0.91f, 0.82f, 1.0f);
            constexpr ImVec2 kMoon(13.9f, 13.6f);
            constexpr float kMoonSize = 2.9f;
            const ImU32 high = ImGui::GetColorU32(kAir.High);
            const ImU32 low = ImGui::GetColorU32(kAir.Low);
            pen.List->AddRectFilledMultiColor(pen.At(0.0f, top), pen.At(view.Width, 0.0f), high, high, low, low);
            for (int i = 0; i < 40; ++i)
            {
                const float x = view.Width * Scatter(i);
                const float y = top * (0.35f + 0.6f * Scatter(i + 100));
                const float size = 0.025f + 0.03f * Scatter(i + 200);
                pen.Box(x - size, y - size, x + size, y + size, WithAlpha(ManifoldTheme::Text, 0.1f + 0.5f * Scatter(i + 300) * Swing(0.13f + 0.1f * Scatter(i), Scatter(i + 400))));
            }
            const float moon = kMoon.x + 0.1f * view.Shift;
            Haze(pen, moon, kMoon.y, 9.0f, 9.0f, WithAlpha(Mix(kPale, kAir.Low, 0.4f), 0.45f));
            pen.Disc(moon, kMoon.y, kMoonSize, kPale);
            for (const ImVec2& spot : { ImVec2(-1.1f, 0.9f), ImVec2(1.0f, 1.3f), ImVec2(0.5f, -1.2f), ImVec2(-1.5f, -0.8f) })
                pen.Disc(moon + spot.x, kMoon.y + spot.y, 0.35f + 0.12f * std::fabs(spot.x + spot.y), Mix(kPale, kAir.Low, 0.16f));

            // The far trunks stand in the mist up to their knees.
            const ImU32 above = ImGui::GetColorU32(Mix(kAir.High, kNear, 0.3f));
            for (int i = 0; i < 15; ++i)
            {
                const float x = view.Width * (static_cast<float>(i) + 0.8f * Scatter(i + 910)) / 15.0f + 0.3f * view.Shift;
                const float half = 0.16f + 0.2f * Scatter(i + 920);
                if (std::fabs(x - moon) < kMoonSize + half)
                    continue;
                pen.List->AddRectFilledMultiColor(pen.At(x - half, top), pen.At(x + half, 0.0f), above, above, low, low);
            }

            struct Tree
            {
                float X;
                float Thick;
                float Lean;
                float Near;    // 0 to 1
                float Hollow;  // how high it is, 0 for none: there are five
            };
            constexpr Tree kTrees[] = { { 11.4f, 0.8f, -1.2f, 0.1f, 0.0f }, { 33.6f, 1.1f, 0.9f, 0.2f, 8.6f }, { 5.4f, 1.2f, 0.8f, 0.3f, 7.4f }, { 18.6f, 1.5f, -0.8f, 0.5f, 6.6f }, { 0.8f, 2.1f, 0.6f, 1.0f, 10.4f }, { 39.1f, 1.9f, -0.5f, 1.0f, 7.0f } };
            const int lights = view.Game.Won ? 5 : static_cast<int>((view.Game.Done & 1) + (view.Game.Done >> 1 & 1)) * 2;
            int home = 0;
            for (const Tree& tree : kTrees)
            {
                const ImVec4 bark = Mix(Mix(kAir.Low, kAir.High, 0.55f), kNear, tree.Near);
                const float x = tree.X + (0.7f - 0.4f * tree.Near) * view.Shift;
                const float side = tree.Lean < 0.0f ? -1.0f : 1.0f;
                Limb(pen, ImVec2(x, -0.1f), ImVec2(x - tree.Lean * 0.4f, top * 0.5f), ImVec2(x + tree.Lean, top + 0.5f), tree.Thick, tree.Thick * 0.6f, bark);
                Limb(pen, ImVec2(x + tree.Lean * 0.14f, top * 0.58f), ImVec2(x - side * 1.6f, top * 0.62f), ImVec2(x - side * 3.4f, top * 0.80f), tree.Thick * 0.36f, 0.08f, bark);
                Limb(pen, ImVec2(x - side * 1.5f, top * 0.645f), ImVec2(x - side * 2.6f, top * 0.63f), ImVec2(x - side * 3.3f, top * 0.68f), tree.Thick * 0.18f, 0.05f, bark);
                Limb(pen, ImVec2(x + tree.Lean * 0.33f, top * 0.70f), ImVec2(x + side * 1.6f, top * 0.74f), ImVec2(x + side * 2.9f, top * 0.92f), tree.Thick * 0.32f, 0.08f, bark);
                if (tree.Hollow > 0.0f)
                {
                    Hollow(pen, x - tree.Lean * 0.1f, tree.Hollow, home, home < lights, bark);
                    ++home;
                }
            }
            // The roof of leaves.
            for (int i = 0; i < 10; ++i)
                pen.Disc(view.Width * (static_cast<float>(i) + 0.5f * Scatter(i + 930)) / 9.0f + 0.15f * Swing(0.06f, Scatter(i)), top + 0.5f, 2.9f + 1.2f * Scatter(i + 940), kNear, 1.5f + 1.1f * Scatter(i + 950));

            // When it is over, the forest hangs out its lanterns.
            constexpr ImVec2 kHooks[] = { { 0.8f, 12.6f }, { 6.0f, 11.4f }, { 18.6f, 11.2f }, { 23.5f, 12.6f }, { 27.5f, 12.9f }, { 34.0f, 11.3f }, { 39.6f, 12.4f } };
            const ImVec4 glass[] = { ImVec4(1.0f, 0.74f, 0.36f, 1.0f), ManifoldTheme::Accent, ImVec4(1.0f, 0.60f, 0.45f, 1.0f), ManifoldTheme::AddressText };
            for (int i = 0; i < 6 && view.Game.Won; ++i)
            {
                const ImVec2& from = kHooks[i];
                const ImVec2& to = kHooks[i + 1];
                const ImVec2 deep((from.x + to.x) / 2.0f, std::min(from.y, to.y) - 0.28f * (to.x - from.x));
                pen.Bow(from.x, from.y, deep.x, deep.y, to.x, to.y, 0.06f, kNear);
                const int count = static_cast<int>((to.x - from.x) / 1.9f);
                for (int k = 1; k < count; ++k)
                {
                    const float t = static_cast<float>(k) / static_cast<float>(count);
                    const float u = 1.0f - t;
                    const float x = u * u * from.x + 2.0f * u * t * deep.x + t * t * to.x;
                    const float y = u * u * from.y + 2.0f * u * t * deep.y + t * t * to.y - 0.34f;
                    const ImVec4& color = glass[(i + k) % 4];
                    Haze(pen, x, y, 1.5f, 1.5f, WithAlpha(color, 0.30f + 0.12f * Swing(0.2f, x * 0.1f)));
                    pen.Disc(x, y, 0.25f, color, 0.3f);
                    pen.Box(x - 0.07f, y - 0.14f, x + 0.07f, y + 0.1f, Mix(color, ManifoldTheme::Text, 0.7f));
                }
            }

            // The owl's tree. Who sits in it and what hangs there is drawn with her.
            const ImVec4 wood = Mix(ImVec4(0.20f, 0.155f, 0.135f, 1.0f), kAir.High, 0.25f);
            Limb(pen, ImVec2(26.5f, -0.1f), ImVec2(25.9f, 5.0f), ImVec2(27.0f, 10.1f), 0.95f, 0.62f, wood);
            Limb(pen, ImVec2(26.97f, 9.9f), ImVec2(27.9f, 14.4f), ImVec2(23.5f, 12.6f), 0.62f, 0.14f, wood);
            Limb(pen, ImVec2(26.5f, 6.7f), ImVec2(24.6f, 6.4f), ImVec2(22.4f, 7.1f), 0.42f, 0.16f, wood);
            Limb(pen, ImVec2(26.5f, 6.7f), ImVec2(28.4f, 6.4f), ImVec2(30.6f, 7.1f), 0.42f, 0.16f, wood);

            // Mist that drifts between the trunks, with the light of the feast in it.
            const ImVec4 mist = WithAlpha(view.Game.Won ? ImVec4(0.55f, 0.42f, 0.30f, 1.0f) : Mix(kAir.Low, ManifoldTheme::Text, 0.25f), 0.30f);
            for (int i = 0; i < 6; ++i)
            {
                const float half = 4.5f + 3.0f * Scatter(i + 960);
                const float x = (view.Width + 2.0f * half) * Phase(0.005f + 0.003f * Scatter(i + 970), Scatter(i + 980)) - half;
                Haze(pen, x, 1.0f + 3.4f * Scatter(i + 990), half * 1.4f, 0.9f + 0.6f * Scatter(i + 995), mist);
            }
            Ground(pen, view.Width, view.Depth, ImVec4(0.16f, 0.62f, 0.52f, 1.0f));
            Fireflies(pen, view.Width, top);
        }

        void ForestFront(const Pen& pen, const View& view)
        {
            // Ferns at the edge of the picture.
            constexpr ImVec4 kLeaf(0.014f, 0.035f, 0.038f, 1.0f);
            for (const float stand : { 1.1f, 16.8f, 39.3f })
            {
                const float x = stand - 0.5f * view.Shift;
                for (int leaf = -2; leaf <= 2; ++leaf)
                {
                    const float lean = static_cast<float>(leaf) + 0.1f * Swing(0.15f, x * 0.07f);
                    const float tall = 0.06f - 0.13f * lean * lean;
                    Limb(pen, ImVec2(x + 0.06f * lean, -view.Depth), ImVec2(x + 0.25f * lean, tall), ImVec2(x + 0.7f * lean, tall), 0.12f, 0.02f, kLeaf);
                }
            }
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
