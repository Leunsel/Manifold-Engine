#include "Basics/Stage.h"

#include "Common/Crew.h"
#include "Generated/IconsFontAwesome5.h"
#include "UI/Theme.h"

#include "imgui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace Tutorial
{
    namespace
    {
        using ManifoldTheme::Mix;
        using ManifoldTheme::WithAlpha;

        constexpr float kFlight = 0.3f;  // seconds a thrown thing is in the air
        constexpr float kHurts = 0.35f;
        constexpr ImVec4 kInk(0.05f, 0.06f, 0.09f, 1.0f);
        constexpr ImVec4 kSteel(0.42f, 0.47f, 0.58f, 1.0f);
        constexpr ImVec4 kWood(0.50f, 0.34f, 0.22f, 1.0f);
        constexpr ImVec4 kGold(1.0f, 0.80f, 0.36f, 1.0f);

        // False for a NaN as well.
        float Share(float value, float full)
        {
            return value > 0.0f ? std::min(value / full, 1.0f) : 0.0f;
        }

        float Leap(bool happy, float offset)
        {
            return happy ? 0.35f * std::fabs(std::sin(Phase(0.7f, offset) * 6.2831853f)) : 0.0f;
        }

        // An arrow of small lights that run from here to there.
        void Lead(const Pen& pen, const ImVec2& from, const ImVec2& to, const ImVec4& color)
        {
            const float high = std::max(from.y, to.y) + 0.6f;
            const auto along = [&](float t) {
                const float u = 1.0f - t;
                return ImVec2(u * u * from.x + 2.0f * u * t * (from.x + to.x) / 2.0f + t * t * to.x, u * u * from.y + 2.0f * u * t * high + t * t * to.y);
            };
            pen.Bow(from.x, from.y, (from.x + to.x) / 2.0f, high, to.x, to.y, 0.05f, WithAlpha(color, 0.35f));
            for (int i = 0; i < 4; ++i)
            {
                const ImVec2 at = along(Phase(0.5f, static_cast<float>(i) / 4.0f));
                pen.Disc(at.x, at.y, 0.08f, color);
            }
            const ImVec2 near = along(0.9f);
            const float length = std::max(std::hypot(to.x - near.x, to.y - near.y), 0.01f);
            const float x = 0.32f * (to.x - near.x) / length;
            const float y = 0.32f * (to.y - near.y) / length;
            pen.Tip(to.x, to.y, to.x - x - y * 0.6f, to.y - y + x * 0.6f, to.x - x + y * 0.6f, to.y - y - x * 0.6f, color);
        }

        void Chest(const Pen& pen, bool full)
        {
            for (int i = 0; i < (full ? 7 : 3); ++i)
            {
                const float x = -0.42f + 0.14f * static_cast<float>(i) + (full ? 0.0f : 0.28f);
                pen.Disc(x, 0.86f + (full ? 0.2f - 0.9f * x * x : 0.0f), 0.2f, i % 2 == 0 ? kGold : Mix(kGold, kInk, 0.2f));
            }
            pen.Box(-0.65f, 0.0f, 0.65f, 0.9f, kWood, 0.12f);
            pen.Box(-0.65f, 0.7f, 0.65f, 0.9f, Mix(kWood, kInk, 0.35f), 0.08f);
            pen.Box(-0.65f, 0.0f, 0.65f, 0.12f, Mix(kWood, kInk, 0.35f), 0.08f);
            pen.Disc(-0.2f, 0.45f, 0.07f, kInk);
            pen.Disc(0.2f, 0.45f, 0.07f, kInk);
            pen.Bow(-0.12f, 0.32f, 0.0f, full ? 0.18f : 0.32f, 0.12f, 0.32f, 0.05f, kInk);
        }

        void Battery(const Pen& pen, bool full)
        {
            pen.Box(-0.18f, 1.1f, 0.18f, 1.28f, kSteel, 0.05f);
            pen.Box(-0.5f, 0.0f, 0.5f, 1.15f, kSteel, 0.14f);
            pen.Box(-0.4f, 0.1f, 0.4f, 1.05f, kInk, 0.1f);
            pen.Box(-0.34f, 0.16f, 0.34f, full ? 0.99f : 0.42f, full ? ManifoldTheme::Accent : ManifoldTheme::Warning, 0.07f);
            pen.Text(0.0f, 0.32f, pen.Unit.x * 0.5f, ManifoldTheme::Text, ICON_FA_BOLT);
        }

        void Crate(const Pen& pen)
        {
            pen.Box(-0.42f, 0.0f, 0.42f, 0.74f, kSteel, 0.1f);
            pen.Box(-0.32f, 0.1f, 0.32f, 0.64f, Mix(kSteel, kInk, 0.45f), 0.06f);
            pen.Disc(0.0f, 0.37f, 0.12f, ManifoldTheme::AddressText);
        }
    }

    void DrawThrower(float health, float ammunition, bool solved, const Pressed& pressed)
    {
        const Strip strip(0, ManifoldTheme::Card);
        const Pen& pen = strip.Ground;
        const float you = strip.Width * 0.27f;
        const float bug = strip.Width * 0.8f;
        const bool thrown = pressed.What == 'h';
        const bool shot = pressed.What == 's';
        const float landed = (pressed.Ago - kFlight) / kHurts;
        const bool lands = landed >= 0.0f && landed < 1.0f;
        const bool heals = solved && ammunition < 0.0f && health > 0.0f && thrown;
        const bool hurt = thrown && lands && !solved;
        const Pen body = pen.From(you, Leap(solved, 0.0f), 1.0f, hurt ? 0.88f : 1.0f);
        if (ammunition >= 0.0f)
            Cannon(body, shot ? std::max(1.0f - pressed.Ago / kFlight, 0.0f) : 0.0f);
        Chip(body, hurt ? Face::Hurt : !(health > 0.0f) ? Face::Down : solved ? Face::Happy : Face::Calm, 0.0f, hurt);
        const bool stung = shot && lands;
        Bug(pen.From(bug, 0.0f, -1.0f, stung ? 0.88f : 1.0f), stung ? Face::Hurt : Face::Calm, 0.0f, stung);
        if (lands && (thrown || shot))
            Sparks(pen, thrown ? you : bug, 0.8f, landed, ManifoldTheme::Text);
        if (pressed.Ago < kFlight && (thrown || shot))
        {
            const float t = pressed.Ago / kFlight;
            const float x = thrown ? bug - 0.9f + (you + 1.5f - bug) * t : you + 1.4f + (bug - 2.2f - you) * t;
            const float y = 1.0f + (thrown ? 2.4f * t * (1.0f - t) : 0.0f);
            if (heals)
                pen.Text(x, y - 0.25f, pen.Unit.x * 0.6f, ManifoldTheme::Accent, ICON_FA_HEART);
            else
                pen.Disc(x, y, 0.2f, thrown ? ManifoldTheme::Warning : ManifoldTheme::Accent);
        }
        const auto gauge = [&](float y, float share, const ImVec4& color, const char* icon) {
            Gauge(pen, 1.0f, strip.Width * 0.72f, y, share, color);
            pen.Text(0.6f, y - 0.1f, pen.Unit.x * 0.42f, color, icon);
        };
        gauge(2.3f, health, ManifoldTheme::Accent, ICON_FA_HEART);
        if (ammunition >= 0.0f)
            gauge(1.88f, ammunition, ManifoldTheme::Warning, ICON_FA_CIRCLE);
    }

    void DrawMachine(int number, bool solved, const Pressed& pressed)
    {
        const Strip strip(0, ManifoldTheme::Card);
        const Pen& pen = strip.Ground;
        const float middle = strip.Width * 0.55f;
        const float shake = pressed.Ago < 0.4f ? 1.0f - pressed.Ago / 0.4f : 0.0f;
        Chip(pen.From(strip.Width * 0.2f, Leap(solved, 0.0f)), solved ? Face::Happy : Face::Calm, 0.0f, false);
        const Pen body = pen.From(middle, 0.0f, 1.0f + 0.05f * shake, 1.0f - 0.08f * shake);
        // The crank turns once for every press.
        const float angle = 6.2831853f * shake * shake;
        body.Line(2.75f, 1.0f, 2.75f + 0.75f * std::sin(angle), 1.0f + 0.75f * std::cos(angle), 0.12f, Mix(kSteel, kInk, 0.3f));
        body.Disc(2.75f + 0.75f * std::sin(angle), 1.0f + 0.75f * std::cos(angle), 0.17f, ManifoldTheme::Error);
        for (const float x : { -2.1f, 1.7f })
            body.Box(x, 0.0f, x + 0.4f, 0.4f, Mix(kSteel, kInk, 0.5f), 0.08f);
        body.Box(-2.7f, 0.2f, 2.7f, 2.0f, Mix(kSteel, kInk, 0.35f), 0.25f);
        body.Box(-2.7f, 0.3f, 2.7f, 2.0f, kSteel, 0.25f);
        body.Box(-2.3f, 0.6f, 2.3f, 1.5f, kInk, 0.12f);
        for (int i = 0; i < 5; ++i)
            body.Disc(-0.6f + 0.3f * static_cast<float>(i), 0.45f, 0.05f, Mix(kSteel, kInk, 0.5f));
        // Its eyes: closed when nobody writes any more.
        for (const float x : { -0.5f, 0.5f })
        {
            if (solved)
            {
                body.Bow(x - 0.14f, 1.76f, x, 1.66f, x + 0.14f, 1.76f, 0.06f, kInk);
                continue;
            }
            body.Disc(x, 1.75f, 0.14f, ManifoldTheme::Text);
            body.Disc(x + 0.03f, 1.73f, 0.07f, kInk);
        }
        char text[16];
        std::snprintf(text, sizeof(text), "%d", number);
        body.Text(0.0f, 0.68f, pen.Unit.x * 0.75f, solved ? ManifoldTheme::Muted : ManifoldTheme::Accent, text);
        for (int i = 0; solved && i < 3; ++i)
        {
            const float age = Phase(0.35f, static_cast<float>(i) / 3.0f);
            pen.Text(middle + 1.6f + 0.7f * age, 2.0f + 0.7f * age, pen.Unit.x * (0.3f + 0.25f * age), WithAlpha(ManifoldTheme::Text, 1.0f - age), "z");
        }
    }

    void DrawBlocks(const Blocks& blocks)
    {
        const Strip strip(2, ManifoldTheme::Card);
        const Pen& pen = strip.Ground;
        // The post that never moves.
        const float post = strip.Width * 0.09f;
        pen.Box(post - 0.07f, 0.0f, post + 0.07f, 1.0f, kWood);
        pen.Box(post - 1.0f, 0.75f, post + 1.0f, 1.45f, Mix(kWood, ManifoldTheme::Text, 0.12f), 0.1f);
        pen.Text(post, 0.88f, pen.Unit.x * 0.46f, ManifoldTheme::Text, "pointer");

        const float fallen = std::clamp(blocks.Since / 0.3f, 0.0f, 1.0f);
        const float squeeze = blocks.Since >= 0.3f && blocks.Since < 0.5f ? 0.85f : 1.0f;
        ImVec2 from(post + 1.05f, 1.1f);
        const float first = strip.Width * 0.24f;
        const float each = (strip.Width * 0.97f - first) / static_cast<float>(blocks.Count);
        for (int i = 0; i < blocks.Count; ++i)
        {
            const std::uint32_t place = blocks.Places >> 7 * i;
            const float side = static_cast<float>(place & 0x1F) / 31.0f;
            const float up = blocks.Count > 1 ? static_cast<float>(place >> 5 & 3) * 0.3f : 0.0f;
            const bool last = i == blocks.Count - 1;
            const float x = first + each * (static_cast<float>(i) + 0.5f) + (each - 1.8f) * (side - 0.5f) * (blocks.Count > 1 ? 0.5f : 1.0f);
            if (!blocks.Linked && last)
                pen.Text(x, 0.8f + 0.1f * Swing(0.5f), pen.Unit.x * 0.9f, ManifoldTheme::Warning, "?");
            if (!blocks.Linked)
                continue;
            if (up > 0.0f)
                pen.Box(x - 0.6f, up - 0.16f, x + 0.6f, up, Mix(kSteel, kInk, 0.6f), 0.08f);
            const Pen body = pen.From(x, up + 2.4f * (1.0f - fallen) * (1.0f - fallen), 2.0f - squeeze, squeeze);
            if (!last)
                Crate(body);
            else if (blocks.Count > 1)
                Battery(body, blocks.Held);
            else
                Chest(body, blocks.Held);
            const ImVec2 to(x - (last ? 0.72f : 0.5f), up + 0.5f);
            if (fallen >= 1.0f)
                Lead(pen, from, to, ManifoldTheme::AddressText);
            from = ImVec2(x + 0.46f, up + 0.45f);
            if (last && blocks.Moves > 0)
                Gauge(pen, x - 0.7f, x + 0.7f, up + 1.5f, 1.0f - blocks.Since, blocks.Held ? ManifoldTheme::Accent : ManifoldTheme::Warning);
        }
        // One light for each move of the test.
        for (int i = 0; blocks.Moves > 0 && i < 5; ++i)
            pen.Disc(strip.Width - 2.6f + 0.45f * static_cast<float>(i), 2.45f, 0.14f, i < blocks.Moves - 1 ? ManifoldTheme::Accent : i == blocks.Moves - 1 ? ManifoldTheme::Warning : WithAlpha(ManifoldTheme::Muted, 0.5f));
    }

    void DrawFour(const float (&health)[4], bool won, bool lost, const Pressed& pressed)
    {
        const Strip strip(1, ManifoldTheme::Card);
        const Pen& pen = strip.Ground;
        const bool brawl = pressed.What == 'f' && pressed.Ago < 0.9f;
        for (int i = 0; i < 4; ++i)
        {
            const bool yours = i < 2;
            const float x = strip.Width * (static_cast<float>(i) + 0.5f) / 4.0f;
            const float ago = (pressed.What == static_cast<char>('1' + i) ? pressed.Ago : 1.0f) / kHurts;
            const bool hurt = ago < 1.0f;
            const bool falls = !(health[i] > 0.0f);
            const bool beaten = won && !yours;
            const bool happy = won && yours;
            const Face face = falls ? Face::Down : hurt || beaten ? Face::Hurt : happy ? Face::Happy : lost && yours ? Face::Afraid : Face::Calm;
            const float tall = hurt ? 0.88f : 1.0f;
            if (yours)
                Chip(pen.From(x, Leap(happy, 0.3f * static_cast<float>(i)), 1.0f, tall), face, 0.0f, hurt);
            else if (falls)
                Bug(pen.From(x, 1.25f, -1.0f, -1.0f), face, 0.0f, hurt);
            else
                Bug(pen.From(x, 0.0f, -1.0f, tall), face, 0.0f, hurt);
            if (hurt)
                Sparks(pen, x, 0.8f, ago, ManifoldTheme::Text);
            if (falls || beaten)
                Dizzy(pen, x, 1.7f);
            if (!falls)
                Gauge(pen, x - 1.2f, x + 1.2f, 2.1f, Share(health[i], 100.0f), yours ? ManifoldTheme::Accent : ManifoldTheme::Warning);
        }
        if (!brawl)
            return;
        // The five fights are over at once. The dust takes a little longer to settle.
        const float fades = std::clamp((0.9f - pressed.Ago) / 0.3f, 0.0f, 1.0f);
        for (int i = 0; i < 20; ++i)
        {
            const float x = strip.Width / 2.0f + strip.Width * 0.42f * (Scatter(i) - 0.5f) * 2.0f;
            const float y = 0.3f + 1.1f * Scatter(i + 20);
            pen.Disc(x, y, 0.35f + 0.45f * Swing(1.5f, Scatter(i + 40)), WithAlpha(Mix(ManifoldTheme::Muted, ManifoldTheme::Text, 0.4f * Scatter(i + 60)), 0.5f * fades));
            if (i % 3 == 0)
                pen.Star(x + 0.3f, y + 0.5f, 0.2f + 0.15f * Swing(3.0f, Scatter(i)), WithAlpha(ManifoldTheme::CodeLabel, fades));
        }
    }
}
