#include "Common/Crew.h"

#include "UI/Theme.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace Tutorial
{
    namespace
    {
        using ManifoldTheme::Mix;
        using ManifoldTheme::WithAlpha;

        constexpr float kPi = 3.14159265f;
        constexpr ImVec4 kInk(0.05f, 0.06f, 0.09f, 1.0f);
        constexpr ImVec4 kPin(0.80f, 0.78f, 0.66f, 1.0f);

        // Closed for a moment every few seconds.
        bool Blinks(float offset)
        {
            return Phase(0.27f, offset + 0.5f) < 0.035f;
        }

        // An eye of the chip, a light on its dark screen. Side is -1 for the back one.
        void ScreenEye(const Pen& pen, float x, float y, float side, Face face)
        {
            const ImVec4& light = ManifoldTheme::Text;
            constexpr float kThick = 0.07f;
            switch (face)
            {
            case Face::Happy:
                pen.Line(x - 0.11f, y - 0.06f, x, y + 0.08f, kThick, light);
                pen.Line(x, y + 0.08f, x + 0.11f, y - 0.06f, kThick, light);
                break;
            case Face::Hurt:
                pen.Line(x + 0.09f * side, y + 0.11f, x - 0.08f * side, y, kThick, light);
                pen.Line(x - 0.08f * side, y, x + 0.09f * side, y - 0.11f, kThick, light);
                break;
            case Face::Down:
                pen.Line(x - 0.09f, y - 0.09f, x + 0.09f, y + 0.09f, kThick, light);
                pen.Line(x - 0.09f, y + 0.09f, x + 0.09f, y - 0.09f, kThick, light);
                break;
            case Face::Afraid:
                pen.Disc(x, y, 0.12f, light);
                pen.Disc(x + 0.02f, y, 0.05f, kInk);
                break;
            default:
                if (Blinks(0.0f))
                    pen.Box(x - 0.08f, y - 0.03f, x + 0.08f, y + 0.02f, light, 0.02f);
                else
                    pen.Box(x - 0.07f, y - 0.13f, x + 0.07f, y + 0.13f, light, 0.07f);
                break;
            }
        }

        // Two rows of hills, the near ones with trees.
        void Hills(const Pen& pen, float width, float top, const Air& air, float shift)
        {
            for (int row = 0; row < 2; ++row)
            {
                const ImVec4 hill = row == 0 ? Mix(air.Low, ManifoldTheme::Text, 0.05f) : Mix(air.Low, air.High, 0.55f);
                const int count = 4 + row;
                for (int i = 0; i <= count; ++i)
                {
                    const float x = width * (static_cast<float>(i) + 0.4f * Scatter(i + 10 * row)) / static_cast<float>(count) + shift * (row == 0 ? 0.3f : 0.6f);
                    const float height = top * ((row == 0 ? 0.26f : 0.13f) + 0.12f * Scatter(i + 20 + 10 * row));
                    const float half = width * 0.2f;
                    pen.Disc(x, 0.0f, half, hill, height);
                    if (row == 0)
                        continue;
                    for (int tree = 0; tree < 2; ++tree)
                    {
                        const float away = half * (0.7f * Scatter(i * 2 + tree) - 0.25f);
                        const float foot = height * std::sqrt(1.0f - away * away / (half * half)) - 0.05f;
                        const float size = 0.3f + 0.25f * Scatter(i * 2 + tree + 50);
                        pen.Box(x + away - 0.05f, foot, x + away + 0.05f, foot + size, Mix(hill, air.High, 0.6f));
                        pen.Disc(x + away, foot + size * 1.5f, size * 0.8f, Mix(hill, air.High, 0.45f), size);
                    }
                }
            }
        }
    }

    void Pen::Box(float left, float bottom, float right, float top, const ImVec4& color, float round, ImDrawFlags corners) const
    {
        const ImVec2 a = At(left, top);
        const ImVec2 b = At(right, bottom);
        List->AddRectFilled(ImVec2(std::min(a.x, b.x), std::min(a.y, b.y)), ImVec2(std::max(a.x, b.x), std::max(a.y, b.y)), ImGui::GetColorU32(color), round * std::fabs(Unit.y), corners);
    }

    void Pen::Disc(float x, float y, float radius, const ImVec4& color, float tall) const
    {
        List->AddEllipseFilled(At(x, y), ImVec2(radius * std::fabs(Unit.x), (tall > 0.0f ? tall : radius) * std::fabs(Unit.y)), ImGui::GetColorU32(color));
    }

    void Pen::Ring(float x, float y, float radius, float thick, const ImVec4& color) const
    {
        List->AddCircle(At(x, y), radius * std::fabs(Unit.x), ImGui::GetColorU32(color), 0, thick * std::fabs(Unit.x));
    }

    void Pen::Line(float x1, float y1, float x2, float y2, float thick, const ImVec4& color) const
    {
        List->AddLine(At(x1, y1), At(x2, y2), ImGui::GetColorU32(color), std::max(thick * std::fabs(Unit.x), 1.0f));
    }

    void Pen::Bow(float x1, float y1, float x2, float y2, float x3, float y3, float thick, const ImVec4& color) const
    {
        List->AddBezierQuadratic(At(x1, y1), At(x2, y2), At(x3, y3), ImGui::GetColorU32(color), std::max(thick * std::fabs(Unit.x), 1.0f), 8);
    }

    void Pen::Tip(float x1, float y1, float x2, float y2, float x3, float y3, const ImVec4& color) const
    {
        const ImVec2 a = At(x1, y1);
        ImVec2 b = At(x2, y2);
        ImVec2 c = At(x3, y3);
        // ∑ The soft edge of a shape lies outside only when its corners go clockwise, and a turned pen turns that round.
        if ((b.x - a.x) * (c.y - a.y) < (c.x - a.x) * (b.y - a.y))
            std::swap(b, c);
        List->AddTriangleFilled(a, b, c, ImGui::GetColorU32(color));
    }

    void Pen::Star(float x, float y, float radius, const ImVec4& color) const
    {
        const ImVec2 middle = At(x, y);
        const float large = radius * std::fabs(Unit.y);
        const float thin = large * 0.28f;
        for (const ImVec2& half : { ImVec2(thin, large), ImVec2(large, thin) })
            List->AddQuadFilled(ImVec2(middle.x - half.x, middle.y), ImVec2(middle.x, middle.y - half.y), ImVec2(middle.x + half.x, middle.y), ImVec2(middle.x, middle.y + half.y), ImGui::GetColorU32(color));
    }

    void Pen::Text(float x, float y, float height, const ImVec4& color, const char* text) const
    {
        const ImVec2 size = ImGui::GetFont()->CalcTextSizeA(height, 1.0e6f, 0.0f, text);
        const ImVec2 at = At(x, y);
        List->AddText(ImGui::GetFont(), height, ImVec2(std::round(at.x - size.x / 2.0f), std::round(at.y - size.y)), ImGui::GetColorU32(color), text);
    }

    float Phase(float rate, float offset)
    {
        return static_cast<float>(std::fmod(ImGui::GetTime() * rate + offset, 1.0));
    }

    float Swing(float rate, float offset)
    {
        return 0.5f + 0.5f * std::sin(Phase(rate, offset) * 2.0f * kPi);
    }

    float Scatter(int index)
    {
        const float wild = std::sin(static_cast<float>(index) * 12.9898f + 4.1f) * 43758.547f;
        return wild - std::floor(wild);
    }

    void Chip(const Pen& pen, Face face, float step, bool hit, const ImVec4& color)
    {
        const ImVec4 body = hit ? Mix(color, ManifoldTheme::Text, 0.7f) : color;
        const ImVec4 dark = Mix(body, kInk, 0.45f);
        const float bob = step == 0.0f ? 0.02f * Swing(0.5f) : 0.05f * std::fabs(std::sin(step));
        for (const float side : { -1.0f, 1.0f })
        {
            const float lift = step == 0.0f ? 0.0f : 0.14f * std::max(side * std::sin(step), 0.0f);
            const float reach = step == 0.0f ? 0.0f : 0.12f * side * std::cos(step);
            pen.Box(side * 0.26f + reach - 0.11f, lift + 0.08f, side * 0.26f + reach + 0.09f, 0.4f, Mix(kPin, kInk, 0.3f), 0.05f);
            pen.Box(side * 0.26f + reach - 0.14f, lift, side * 0.26f + reach + 0.2f, lift + 0.15f, kPin, 0.07f);
        }
        const Pen top = pen.From(0.0f, bob);
        for (const float y : { 0.5f, 0.76f, 1.02f })
            top.Box(-0.6f, y, 0.6f, y + 0.12f, kPin, 0.03f);
        top.Box(-0.5f, 0.28f, 0.5f, 1.32f, dark, 0.2f);
        top.Box(-0.5f, 0.36f, 0.5f, 1.32f, body, 0.2f);
        top.Box(-0.36f, 1.22f, 0.1f, 1.27f, WithAlpha(ManifoldTheme::Text, 0.45f), 0.02f);
        top.Line(-0.2f, 1.3f, -0.24f, 1.46f, 0.05f, dark);
        top.Disc(-0.24f, 1.49f, 0.09f, face == Face::Hurt || face == Face::Afraid ? ManifoldTheme::Warning : Mix(body, ManifoldTheme::Text, 0.3f + 0.4f * Swing(0.4f)));
        top.Box(-0.4f, 0.5f, 0.44f, 1.12f, kInk, 0.15f);
        ScreenEye(top, -0.11f, 0.87f, -1.0f, face);
        ScreenEye(top, 0.24f, 0.87f, 1.0f, face);
        const ImVec4& light = ManifoldTheme::Text;
        if (face == Face::Happy)
            top.Disc(0.065f, 0.64f, 0.09f, light, 0.06f);
        else if (face == Face::Hurt || face == Face::Afraid)
            top.Disc(0.065f, 0.63f, 0.05f, light, 0.055f);
        else if (face == Face::Down)
            top.Line(-0.01f, 0.63f, 0.14f, 0.63f, 0.05f, light);
        else
            top.Bow(-0.02f, 0.66f, 0.065f, 0.58f, 0.15f, 0.66f, 0.05f, light);
    }

    void Cannon(const Pen& pen, float recoil)
    {
        const float back = 0.18f * recoil;
        const ImVec4 steel = Mix(kPin, kInk, 0.35f);
        pen.Box(0.36f - back, 0.88f, 1.2f - back, 1.12f, steel, 0.06f);
        pen.Box(0.36f - back, 1.05f, 1.2f - back, 1.09f, WithAlpha(ManifoldTheme::Text, 0.35f));
        pen.Box(1.14f - back, 0.83f, 1.34f - back, 1.17f, kPin, 0.06f);
        pen.Disc(0.46f, 0.94f, 0.16f, Mix(steel, kInk, 0.4f));
    }

    void Bug(const Pen& pen, Face face, float step, bool hit)
    {
        const bool angry = face == Face::Angry;
        const bool down = face == Face::Down;
        const ImVec4 plain = down ? ManifoldTheme::Muted : angry ? ManifoldTheme::Error : ManifoldTheme::Warning;
        const ImVec4 body = hit ? Mix(plain, ManifoldTheme::Text, 0.7f) : plain;
        const ImVec4 dark = Mix(body, kInk, 0.55f);
        const float bob = down ? 0.0f : 0.03f * Swing(angry ? 3.0f : 0.6f);
        for (int i = 0; i < 3; ++i)
        {
            const float x = -0.45f + 0.36f * static_cast<float>(i);
            const float lift = 0.1f * std::max(std::sin(step + static_cast<float>(i) * 2.1f), 0.0f) + (down ? 0.05f * Swing(1.5f, static_cast<float>(i) * 0.3f) : 0.0f);
            pen.Line(x, 0.4f, x + 0.05f, 0.08f + lift, 0.1f, dark);
            pen.Box(x - 0.05f, lift, x + 0.18f, 0.11f + lift, dark, 0.05f);
        }
        const Pen top = pen.From(0.0f, bob);
        // An angry one lifts its wings.
        if (angry)
        {
            const float beat = 0.12f * Swing(9.0f);
            top.Tip(-0.1f, 1.05f, -0.95f, 1.45f + beat, -0.55f, 0.95f, WithAlpha(ManifoldTheme::Text, 0.55f));
            top.Tip(0.15f, 1.1f, -0.45f, 1.6f - beat, -0.35f, 1.0f, WithAlpha(ManifoldTheme::Text, 0.55f));
        }
        top.Disc(-0.12f, 0.72f, 0.74f, dark, 0.52f);
        top.Disc(-0.12f, 0.78f, 0.74f, body, 0.52f);
        top.Bow(-0.02f, 1.29f, -0.22f, 0.8f, -0.1f, 0.27f, 0.05f, dark);
        top.Disc(-0.5f, 0.86f, 0.13f, dark);
        top.Disc(-0.26f, 0.54f, 0.1f, dark);
        top.Disc(0.12f, 1.05f, 0.1f, dark);
        top.Disc(-0.4f, 1.1f, 0.1f, WithAlpha(ManifoldTheme::Text, 0.35f), 0.05f);
        top.Disc(0.48f, 0.7f, 0.4f, dark, 0.38f);
        // Feelers: round and curious, or straight back and sharp.
        const float sway = 0.05f * Swing(0.4f);
        const ImVec2 tips[] = { angry ? ImVec2(0.0f, 1.5f) : down ? ImVec2(1.12f, 1.15f) : ImVec2(0.72f + sway, 1.42f), angry ? ImVec2(0.24f, 1.55f) : down ? ImVec2(1.2f, 0.98f) : ImVec2(0.96f + sway, 1.28f) };
        for (int i = 0; i < 2; ++i)
        {
            const float root = 0.42f + 0.16f * static_cast<float>(i);
            top.Bow(root, 1.0f, angry ? root - 0.1f : root + 0.1f, 1.25f, tips[i].x, tips[i].y, 0.05f, dark);
            if (!angry)
                top.Disc(tips[i].x, tips[i].y, 0.08f, body);
        }
        for (const float x : { 0.42f, 0.7f })
        {
            const float y = 0.76f;
            if (down || face == Face::Hurt)
            {
                top.Line(x - 0.09f, y - 0.09f, x + 0.09f, y + 0.09f, 0.06f, ManifoldTheme::Text);
                top.Line(x - 0.09f, y + 0.09f, x + 0.09f, y - 0.09f, 0.06f, ManifoldTheme::Text);
                continue;
            }
            top.Disc(x, y, 0.14f, ManifoldTheme::Text, Blinks(x * 3.0f) && !angry ? 0.03f : 0.15f);
            if (!Blinks(x * 3.0f) || angry)
                top.Disc(x + 0.04f, y, 0.07f, kInk);
        }
        if (angry)
        {
            top.Line(0.26f, 0.98f, 0.53f, 0.86f, 0.09f, kInk);
            top.Line(0.86f, 0.98f, 0.62f, 0.86f, 0.09f, kInk);
            top.Tip(0.46f, 0.56f, 0.6f, 0.56f, 0.53f, 0.44f, ManifoldTheme::Text);
            top.Tip(0.64f, 0.56f, 0.78f, 0.56f, 0.71f, 0.44f, ManifoldTheme::Text);
        }
        else if (!down)
            top.Bow(0.48f, 0.54f, 0.58f, face == Face::Happy ? 0.42f : 0.5f, 0.7f, 0.54f, 0.05f, kInk);
    }

    void Owl(const Pen& pen, float look, bool asleep, float lamp)
    {
        // By the light of her lamp, and by the moon when she sleeps.
        const float dim = 0.5f * (1.0f - lamp);
        constexpr ImVec4 kMoonlit(0.11f, 0.16f, 0.21f, 1.0f);
        const ImVec4 feathers = Mix(ImVec4(0.52f, 0.37f, 0.26f, 1.0f), kMoonlit, dim);
        const ImVec4 down = Mix(ImVec4(0.86f, 0.72f, 0.50f, 1.0f), kMoonlit, dim);
        const ImVec4 dark = Mix(feathers, kInk, 0.4f);
        const ImVec4 horn = Mix(ManifoldTheme::Warning, kMoonlit, dim);
        const float breath = 0.05f * Swing(asleep ? 0.22f : 0.5f);
        pen.Disc(0.0f, 0.85f, 0.88f, feathers, 0.85f + breath);
        pen.Disc(0.0f, 0.66f, 0.58f, down, 0.6f + breath);
        for (int i = 0; i < 5; ++i)
        {
            const float x = -0.3f + 0.3f * static_cast<float>(i % 3) + (i > 2 ? 0.15f : 0.0f);
            const float y = i > 2 ? 0.28f : 0.54f;
            pen.Bow(x - 0.1f, y + 0.05f, x, y - 0.08f, x + 0.1f, y + 0.05f, 0.05f, feathers);
        }
        for (const float side : { -1.0f, 1.0f })
        {
            pen.Disc(side * 0.84f, 0.84f + breath, 0.22f, dark, 0.6f);
            pen.Box(side * 0.3f - 0.15f, -0.1f, side * 0.3f + 0.15f, 0.1f, horn, 0.08f);
        }

        // She bends over what she reads: the face sits low on the head.
        const Pen head = pen.From(asleep ? -0.1f : 0.07f * look, asleep ? -0.2f + breath : 0.0f);
        for (const float side : { -1.0f, 1.0f })
            head.Tip(side * 0.36f, 2.1f, side * (asleep ? 1.06f : 0.8f), asleep ? 1.98f : 2.45f, side * 0.84f, 1.6f, dark);
        head.Disc(0.0f, 1.62f, 0.86f, feathers, 0.62f);
        for (const float side : { -1.0f, 1.0f })
        {
            const float x = side * 0.36f + 0.05f * look;
            head.Disc(x, 1.43f, 0.40f, down, 0.38f);
            if (asleep)
                head.Bow(x - 0.2f, 1.46f, x, 1.30f, x + 0.2f, 1.46f, 0.07f, kInk);
            else
            {
                head.Disc(x, 1.42f, 0.27f, ManifoldTheme::CodeLabel);
                head.Disc(x + 0.13f * look, 1.31f, 0.14f, kInk);
                // The lid, half closed: her eyes are down on the page.
                head.Disc(x, 1.66f, 0.33f, Mix(feathers, down, 0.35f), Blinks(0.5f) ? 0.42f : 0.24f);
            }
        }
        // Reading glasses, which slip when nobody holds the head up.
        const float slip = asleep ? 0.2f : 0.0f;
        for (const float side : { -1.0f, 1.0f })
            head.Ring(side * 0.36f + 0.05f * look, 1.38f - slip * (1.0f + 0.5f * side), 0.33f, 0.05f, Mix(kPin, kMoonlit, dim));
        head.Tip(-0.1f + 0.05f * look, 1.3f, 0.1f + 0.05f * look, 1.3f, 0.05f * look, 1.04f, horn);
    }

    void Sky(const Pen& pen, float width, float top, const Air& air, float shift, const ImVec2& moonAt, float moonSize)
    {
        const ImU32 high = ImGui::GetColorU32(air.High);
        const ImU32 low = ImGui::GetColorU32(air.Low);
        pen.List->AddRectFilledMultiColor(pen.At(0.0f, top), pen.At(width, 0.0f), high, high, low, low);
        const int stars = static_cast<int>(width * 1.6f);
        for (int i = 0; i < stars; ++i)
        {
            const float x = width * Scatter(i);
            const float y = top * (0.3f + 0.68f * Scatter(i + 100));
            const float size = 0.025f + 0.03f * Scatter(i + 200);
            pen.Box(x - size, y - size, x + size, y + size, WithAlpha(ManifoldTheme::Text, 0.15f + 0.55f * Scatter(i + 300) * Swing(0.13f + 0.1f * Scatter(i), Scatter(i + 400))));
        }
        const float moon = top * moonSize;
        const ImVec4 pale(0.93f, 0.92f, 0.82f, 1.0f);
        const float moonX = width * moonAt.x + shift * 0.1f;
        const float moonY = top * moonAt.y;
        Glow(pen, moonX, moonY, moon * 2.4f, moon * 2.4f, WithAlpha(pale, 0.22f));
        pen.Disc(moonX, moonY, moon, pale);
        pen.Disc(moonX - moon * 0.3f, moonY + moon * 0.25f, moon * 0.2f, Mix(pale, air.High, 0.18f));
        pen.Disc(moonX + moon * 0.35f, moonY - moon * 0.2f, moon * 0.28f, Mix(pale, air.High, 0.18f));
        pen.Disc(moonX - moon * 0.15f, moonY - moon * 0.5f, moon * 0.13f, Mix(pale, air.High, 0.18f));

        // Clouds on their way over.
        for (int i = 0; i < 3; ++i)
        {
            const float size = top * (0.05f + 0.025f * Scatter(i + 800));
            const float x = (width + size * 10.0f) * Phase(0.004f + 0.002f * Scatter(i + 810), Scatter(i + 820)) - size * 5.0f;
            const float y = top * (0.52f + 0.13f * static_cast<float>(i));
            const ImVec4 cloud = Mix(Mix(air.High, air.Low, 0.75f), ManifoldTheme::Text, 0.05f);
            pen.Box(x - size * 3.0f, y - size * 0.5f, x + size * 3.0f, y + size * 0.5f, cloud, size * 0.5f);
            pen.Disc(x - size, y + size * 0.4f, size, cloud);
            pen.Disc(x + size * 0.7f, y + size * 0.6f, size * 1.4f, cloud, size * 1.2f);
        }
    }

    void Ground(const Pen& pen, float width, float depth, const ImVec4& color)
    {
        // Grass on top, tracks with a spark that runs along below.
        const ImVec4 earth(0.085f, 0.095f, 0.115f, 1.0f);
        const ImVec4 grass = Mix(earth, color, 0.34f);
        pen.Box(0.0f, -depth, width, 0.0f, earth);
        const ImVec4 track = Mix(earth, ManifoldTheme::Accent, 0.22f);
        const float upper = -depth * 0.45f;
        const float lower = -depth * 0.78f;
        for (float x = 0.6f; x < width; x += 4.2f)
        {
            pen.Line(x, upper, x + 1.4f, upper, 0.05f, track);
            pen.Line(x + 1.4f, upper, x + 1.7f, lower, 0.05f, track);
            pen.Line(x + 1.7f, lower, x + 3.1f, lower, 0.05f, track);
            pen.Disc(x, upper, 0.09f, track);
            pen.Disc(x + 3.1f, lower, 0.09f, track);
            const float along = 9.0f * Phase(0.1f, x * 0.13f);
            if (along < 3.1f)
                pen.Disc(x + along, along < 1.4f ? upper : along < 1.7f ? upper + (lower - upper) * (along - 1.4f) / 0.3f : lower, 0.07f, ManifoldTheme::Accent);
        }
        pen.Box(0.0f, -0.14f, width, 0.0f, grass);
        const int blades = static_cast<int>(width * 1.3f);
        for (int i = 0; i < blades; ++i)
        {
            const float x = width * Scatter(i + 500);
            pen.Tip(x - 0.06f, -0.02f, x + 0.02f + 0.05f * Swing(0.2f, x * 0.1f), 0.1f + 0.12f * Scatter(i + 600), x + 0.06f, -0.02f, grass);
        }
    }

    void Fireflies(const Pen& pen, float width, float top)
    {
        for (int i = 0; i < 5; ++i)
        {
            const float x = width * (0.1f + 0.8f * Scatter(i + 700)) + 0.8f * (Swing(0.05f, Scatter(i)) - 0.5f);
            const float y = top * (0.1f + 0.22f * Scatter(i + 710)) + 0.5f * Swing(0.08f, Scatter(i + 720));
            const float glow = Swing(0.25f, Scatter(i + 730));
            pen.Disc(x, y, 0.16f, WithAlpha(ManifoldTheme::CodeLabel, 0.12f * glow));
            pen.Disc(x, y, 0.045f, WithAlpha(ManifoldTheme::CodeLabel, 0.2f + 0.7f * glow));
        }
    }

    void Night(const Pen& pen, float width, float top, float depth, int mood, float shift)
    {
        constexpr Air kMoods[] = {
            { ImVec4(0.035f, 0.055f, 0.090f, 1.0f), ImVec4(0.080f, 0.170f, 0.190f, 1.0f) },
            { ImVec4(0.060f, 0.045f, 0.105f, 1.0f), ImVec4(0.215f, 0.125f, 0.205f, 1.0f) },
            { ImVec4(0.035f, 0.045f, 0.100f, 1.0f), ImVec4(0.105f, 0.140f, 0.270f, 1.0f) },
        };
        const Air& air = kMoods[std::clamp(mood, 0, static_cast<int>(std::size(kMoods)) - 1)];
        Sky(pen, width, top, air, shift);
        Hills(pen, width, top, air, shift);
        Ground(pen, width, depth);
        Fireflies(pen, width, top);
    }

    void Sparks(const Pen& pen, float x, float y, float age, const ImVec4& color)
    {
        const ImVec4 fading = WithAlpha(color, 1.0f - age);
        for (int i = 0; i < 7; ++i)
        {
            const float angle = (static_cast<float>(i) + 0.4f * Scatter(i)) * 2.0f * kPi / 7.0f;
            const float near = 0.5f + 0.7f * age;
            const float far = near + 0.28f * (1.0f - age);
            pen.Line(x + near * std::cos(angle), y + near * std::sin(angle), x + far * std::cos(angle), y + far * std::sin(angle), 0.09f, fading);
        }
    }

    void Glow(const Pen& pen, float x, float y, float wide, float tall, const ImVec4& color)
    {
        constexpr int kCorners = 28;
        const ImVec2 white = ImGui::GetFontTexUvWhitePixel();
        const ImU32 edge = ImGui::GetColorU32(WithAlpha(color, 0.0f));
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
            const float angle = 2.0f * kPi * static_cast<float>(i) / kCorners;
            pen.List->PrimWriteVtx(pen.At(x + wide * std::cos(angle), y + tall * std::sin(angle)), white, edge);
        }
    }

    void Dizzy(const Pen& pen, float x, float y)
    {
        for (int i = 0; i < 3; ++i)
        {
            const float angle = Phase(0.6f, static_cast<float>(i) / 3.0f) * 2.0f * kPi;
            pen.Star(x + 0.55f * std::cos(angle), y + 0.14f * std::sin(angle), 0.15f, ManifoldTheme::CodeLabel);
        }
    }

    void Confetti(const Pen& pen, float width, float top)
    {
        const ImVec4 colors[] = { ManifoldTheme::Accent, ManifoldTheme::Warning, ManifoldTheme::AddressText, ManifoldTheme::CodeKeyword };
        const int count = static_cast<int>(width * 1.5f);
        for (int i = 0; i < count; ++i)
        {
            const float fall = Phase(0.08f + 0.07f * Scatter(i), Scatter(i + 40));
            const float x = width * Scatter(i + 80) + 0.3f * Swing(0.4f, Scatter(i));
            const float turn = 0.02f + 0.08f * Swing(0.9f, Scatter(i + 20));
            pen.Box(x - turn, top * (1.0f - fall) - 0.06f, x + turn, top * (1.0f - fall) + 0.06f, colors[i % 4]);
        }
    }

    void Gauge(const Pen& pen, float left, float right, float y, float share, const ImVec4& color)
    {
        constexpr float kHeight = 0.24f;
        pen.Box(left - 0.05f, y - 0.05f, right + 0.05f, y + kHeight + 0.05f, WithAlpha(kInk, 0.85f), kHeight / 2.0f + 0.05f);
        if (!(share > 0.0f))
            return;
        const float end = left + std::max((right - left) * std::min(share, 1.0f), kHeight);
        pen.Box(left, y, end, y + kHeight, color, kHeight / 2.0f);
        pen.Box(left + kHeight / 2.0f, y + kHeight * 0.6f, end - kHeight / 2.0f, y + kHeight * 0.8f, WithAlpha(ManifoldTheme::Text, 0.35f));
    }

    void RoundCorners(ImDrawList* list, const ImVec2& from, const ImVec2& to, const ImVec4& behind)
    {
        const float thick = ImGui::GetFontSize() * 0.8f;
        const float half = thick / 2.0f;
        list->PushClipRect(from, to, true);
        list->AddRect(ImVec2(from.x - half, from.y - half), ImVec2(to.x + half, to.y + half), ImGui::GetColorU32(behind), thick, 0, thick);
        list->PopClipRect();
    }

    Strip::Strip(int mood, const ImVec4& behind)
        : Behind(behind)
    {
        // Lower in a low window, where the text needs the room.
        const float height = std::clamp(ImGui::GetMainViewport()->Size.y * 0.18f, ImGui::GetFontSize() * 4.5f, ImGui::GetFontSize() * 9.0f);
        constexpr float kTall = 3.3f;
        constexpr float kDepth = 0.5f;
        const float unit = height / kTall;
        From = ImGui::GetCursorScreenPos();
        To = ImVec2(From.x + std::max(ImGui::GetContentRegionAvail().x, 1.0f), From.y + height);
        ImGui::Dummy(ImVec2(To.x - From.x, height));
        Width = (To.x - From.x) / unit;
        Ground = { ImGui::GetWindowDrawList(), ImVec2(From.x, To.y - kDepth * unit), ImVec2(unit, unit) };
        Ground.List->PushClipRect(From, To, true);
        Night(Ground, Width, kTall - kDepth, kDepth, mood, 0.0f);
    }

    Strip::~Strip()
    {
        Ground.List->PopClipRect();
        RoundCorners(Ground.List, From, To, Behind);
    }

    void Banner(const char* words, bool party)
    {
        const Strip strip(party ? 1 : 0, ImGui::GetStyleColorVec4(ImGuiCol_WindowBg));
        const auto place = [&](float share, float turned, float offset) { return strip.Ground.From(strip.Width * share, party ? 0.5f * std::fabs(std::sin(Phase(0.8f, offset) * 2.0f * kPi)) : 0.0f, turned); };
        if (party)
            Confetti(strip.Ground, strip.Width, 3.0f);
        Chip(place(0.12f, 1.0f, 0.0f), party ? Face::Happy : Face::Calm, 0.0f, false);
        Bug(place(0.88f, -1.0f, 0.2f), party ? Face::Happy : Face::Calm, 0.0f, false);
        if (words)
            strip.Ground.Text(strip.Width / 2.0f, 1.0f, ImGui::GetFontSize() * 1.6f, ManifoldTheme::Text, words);
    }
}
