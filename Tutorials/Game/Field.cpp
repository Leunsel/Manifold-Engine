#include "Game/Field.h"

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

        constexpr float kGroundHeight = 0.9f;
        constexpr float kPi = 3.14159265f;
        constexpr float kFlashes = 0.25f;  // how long Flash runs after a hit
        constexpr ImVec4 kInk(0.05f, 0.06f, 0.09f, 1.0f);
        constexpr ImVec4 kStoneColor(0.20f, 0.22f, 0.28f, 1.0f);
        constexpr ImVec4 kLight(1.0f, 0.90f, 0.55f, 1.0f);

        bool Visible(float x, float y)
        {
            return x > -10.0f && x < 60.0f && y > -10.0f && y < 60.0f;
        }

        float Share(int health)
        {
            return static_cast<float>(std::clamp(health, 0, kFull)) / kFull;
        }

        float TextHeight(const Pen& pen)
        {
            return std::clamp(pen.Unit.y * 0.7f, ImGui::GetFontSize() * 0.75f, ImGui::GetFontSize());
        }

        // Words on a dark plate, so that they can be read over everything.
        void Plate(const Pen& pen, float left, float top, const ImVec4& color, const char* text)
        {
            const float height = TextHeight(pen);
            const ImVec2 size = ImGui::GetFont()->CalcTextSizeA(height, 1.0e6f, 0.0f, text);
            const ImVec2 at = pen.At(left, top);
            const float edge = height * 0.45f;
            pen.List->AddRectFilled(at, ImVec2(at.x + size.x + edge * 2.0f, at.y + size.y + edge), ImGui::GetColorU32(WithAlpha(kInk, 0.72f)), edge);
            pen.List->AddText(ImGui::GetFont(), height, ImVec2(at.x + edge, at.y + edge / 2.0f), ImGui::GetColorU32(color), text);
        }

        void Bar(const Pen& pen, float x, float y, const char* name, int health, const ImVec4& color)
        {
            char text[48];
            std::snprintf(text, sizeof(text), "%s %d", name, health);
            const float height = TextHeight(pen);
            const ImVec4 shadow = WithAlpha(kInk, 0.8f);
            const float dot = 1.0f / pen.Unit.y;
            pen.Text(x + dot, y + 0.34f - dot, height, shadow, text);
            pen.Text(x, y + 0.34f, height, ManifoldTheme::Text, text);
            Gauge(pen, x - 1.2f, x + 1.2f, y, Share(health), color);
        }

        // How far the sparks of a hit have flown, 1 when there are none.
        float HitAge(const Fighter& who)
        {
            return who.Flash > 0.0f ? 1.0f - std::min(who.Flash / kFlashes, 1.0f) : 1.0f;
        }

        // The pen for someone who runs, jumps and falls: long on the way, flat after a hit.
        Pen Stretched(const Pen& pen, const Fighter& who)
        {
            const float speed = std::min(std::fabs(who.SpeedY) / kJump, 1.0f);
            const float tall = (1.0f + 0.12f * speed) * (who.Flash > 0.0f ? 0.88f + 0.12f * HitAge(who) : 1.0f);
            return pen.From(who.X, who.Y, (who.Facing < 0.0f ? -1.0f : 1.0f) / tall, tall);
        }

        float Step(const Fighter& who)
        {
            return who.SpeedX != 0.0f && who.SpeedY == 0.0f ? who.X * 4.0f + 0.01f : 0.0f;
        }

        void You(const Pen& pen, const Fighter& you, const Scene& scene)
        {
            if (!Visible(you.X, you.Y))
                return;
            const bool hit = you.Flash > 0.0f;
            const bool armed = scene.Level < 3;
            const bool loading = armed && you.Shells <= 0;
            const Face face = hit ? Face::Hurt : scene.Won ? Face::Happy : scene.Angry || loading || you.SpeedY < -4.0f ? Face::Afraid : you.SpeedY > 4.0f ? Face::Happy : Face::Calm;
            pen.Disc(you.X, std::min(you.Y, 0.0f), 0.6f, WithAlpha(kInk, 0.35f), 0.08f);
            const Pen body = Stretched(pen, you);
            const float fired = armed && !loading ? std::clamp(you.Wait / kPause, 0.0f, 1.0f) : 0.0f;
            if (armed)
                Cannon(body, fired);
            Chip(body, face, Step(you), hit);
            if (fired > 0.75f)
            {
                body.Star(1.55f, 1.0f, 0.45f, ManifoldTheme::CodeLabel);
                body.Disc(1.55f, 1.0f, 0.14f, ManifoldTheme::Text);
            }
            if (hit)
                Sparks(pen, you.X, you.Y + 0.8f, HitAge(you), ManifoldTheme::Text);
        }

        // A smug practice target in a bubble. It mends the bubble while you load.
        void Target(const Pen& pen, const Fighter& target, bool mends)
        {
            if (!Visible(target.X, target.Y))
                return;
            const float middle = target.Y + 1.0f;
            const bool hit = target.Flash > 0.0f;
            const float shield = Share(target.Health);
            const Pen body = Stretched(pen, target);
            pen.Disc(target.X, target.Y, 0.8f, WithAlpha(kInk, 0.35f), 0.08f);
            body.Box(-0.1f, 0.1f, 0.1f, 0.5f, ManifoldTheme::Muted);
            body.Box(-0.5f, 0.0f, 0.5f, 0.16f, ManifoldTheme::Muted, 0.08f);
            body.Disc(0.0f, 1.0f, 0.72f, ManifoldTheme::Error);
            body.Disc(0.0f, 1.0f, 0.56f, ManifoldTheme::Text);
            body.Disc(0.0f, 1.0f, 0.42f, ManifoldTheme::Error);
            // The face, a little to the side you come from. Facing turns the pen, so that is to the right.
            for (const float x : { -0.12f, 0.22f })
            {
                if (hit)
                {
                    body.Line(x - 0.08f, 1.14f, x + 0.08f, 1.02f, 0.06f, kInk);
                    body.Line(x - 0.08f, 1.02f, x + 0.08f, 1.14f, 0.06f, kInk);
                    continue;
                }
                const bool worried = shield < 0.5f && !mends;
                body.Disc(x, 1.08f, 0.12f, ManifoldTheme::Text);
                body.Disc(x + 0.03f, 1.07f, 0.06f, kInk);
                if (!worried)
                    body.Box(x - 0.13f, 1.1f, x + 0.13f, 1.22f, Mix(ManifoldTheme::Error, kInk, 0.2f), 0.03f);
            }
            if (hit || (shield < 0.5f && !mends))
                body.Disc(0.05f, 0.84f, 0.07f, kInk);
            else
                body.Bow(-0.08f, 0.86f, 0.06f, 0.76f, 0.24f, 0.9f, 0.05f, kInk);
            if (target.Health > 0)
            {
                const ImVec4 glass = hit ? ManifoldTheme::Text : ManifoldTheme::AddressText;
                pen.Disc(target.X, middle, 0.98f, WithAlpha(glass, 0.04f + 0.09f * shield));
                pen.Ring(target.X, middle, 0.98f, 0.03f + 0.1f * shield, WithAlpha(glass, 0.9f));
                pen.Bow(target.X - 0.72f, middle + 0.2f, target.X - 0.62f, middle + 0.62f, target.X - 0.2f, middle + 0.74f, 0.07f, WithAlpha(ManifoldTheme::Text, 0.6f));
            }
            if (hit)
                Sparks(pen, target.X - 0.6f, middle, HitAge(target), ManifoldTheme::AddressText);
            Bar(pen, target.X, target.Y + 2.2f, "Shield", target.Health, ManifoldTheme::AddressText);
            if (mends)
                pen.Text(target.X + 1.35f, target.Y + 1.2f + 0.25f * Swing(1.5f), TextHeight(pen), ManifoldTheme::AddressText, ICON_FA_WRENCH);
        }

        void Opponent(const Pen& pen, const Fighter& other, bool fell, bool angry)
        {
            if (!Visible(other.X, other.Y))
                return;
            const bool hit = other.Flash > 0.0f;
            pen.Disc(other.X, other.Y, 0.8f, WithAlpha(kInk, 0.35f), 0.08f);
            Pen body = Stretched(pen, other);
            if (fell)
                body = pen.From(other.X, other.Y + 1.25f + (hit ? 0.6f * std::sin(HitAge(other) * kPi) : 0.0f), other.Facing < 0.0f ? -1.0f : 1.0f, -1.0f);
            Bug(body, fell ? Face::Down : angry ? Face::Angry : hit ? Face::Hurt : Face::Calm, Step(other), hit);
            if (hit)
                Sparks(pen, other.X, other.Y + 0.8f, HitAge(other), ManifoldTheme::Text);
            if (fell)
            {
                Dizzy(pen, other.X, other.Y + 1.7f);
                pen.Text(other.X, other.Y + 2.0f, TextHeight(pen), ManifoldTheme::Label, "down");
                return;
            }
            Bar(pen, other.X, other.Y + 2.0f, "Health", other.Health, angry ? ManifoldTheme::Error : ManifoldTheme::Warning);
            if (!angry)
                return;
            // It steams.
            for (int i = 0; i < 4; ++i)
            {
                const float age = Phase(0.9f, static_cast<float>(i) / 4.0f);
                const float side = i % 2 == 0 ? -1.0f : 1.0f;
                pen.Disc(other.X + side * (0.65f + 0.45f * age), other.Y + 1.2f + 0.75f * age, 0.1f + 0.12f * age, WithAlpha(ManifoldTheme::Text, 0.5f * (1.0f - age)));
            }
            pen.Text(other.X, other.Y + 3.1f + 0.1f * Swing(1.5f), TextHeight(pen) * 1.1f, ManifoldTheme::Error, "angry!");
        }

        void Shots(const Pen& pen, const World& world, const Fighter& you, bool angry)
        {
            for (const Shot& shot : world.Shots)
            {
                if (shot.Side == 0 || !Visible(shot.X, shot.Y))
                    continue;
                if (shot.Side == kYou)
                {
                    const float back = shot.Speed < 0.0f ? 1.0f : -1.0f;
                    for (int i = 4; i > 0; --i)
                        pen.Disc(shot.X + back * 0.22f * static_cast<float>(i), shot.Y, 0.17f - 0.03f * static_cast<float>(i), WithAlpha(ManifoldTheme::Accent, 0.6f - 0.12f * static_cast<float>(i)));
                    pen.Disc(shot.X, shot.Y, 0.2f, ManifoldTheme::Accent);
                    pen.Disc(shot.X - back * 0.05f, shot.Y + 0.06f, 0.07f, ManifoldTheme::Text);
                    continue;
                }
                // Theirs follow you, so the tail points away from you.
                float x = shot.X - you.X;
                float y = shot.Y - you.Y - kBodyHeight / 2.0f;
                const float away = std::max(std::sqrt(x * x + y * y), 0.1f);
                x /= away;
                y /= away;
                const ImVec4& color = angry ? ManifoldTheme::Error : ManifoldTheme::Warning;
                const float size = angry ? 0.34f : 0.17f;
                for (int i = 4; i > 0; --i)
                    pen.Disc(shot.X + x * size * 0.9f * static_cast<float>(i), shot.Y + y * size * 0.9f * static_cast<float>(i), size * (1.0f - 0.18f * static_cast<float>(i)), WithAlpha(color, 0.5f - 0.1f * static_cast<float>(i)));
                if (angry)
                {
                    pen.Star(shot.X, shot.Y, 0.62f, color);
                    pen.Disc(shot.X, shot.Y, size, color);
                    pen.Disc(shot.X, shot.Y, 0.17f, ManifoldTheme::CodeLabel);
                }
                else
                {
                    pen.Disc(shot.X, shot.Y, size, color);
                    pen.Disc(shot.X, shot.Y, 0.08f, ManifoldTheme::Text);
                }
            }
        }

        void Magazine(const Pen& pen, float top, const Fighter& you)
        {
            char text[48];
            const bool loading = you.Shells <= 0;
            std::snprintf(text, sizeof(text), loading ? "Loading..." : "Shells %d", you.Shells);
            Plate(pen, 0.4f, top - 0.4f, loading ? ManifoldTheme::Warning : ManifoldTheme::Text, text);
            const float y = top - 0.4f - TextHeight(pen) * 1.45f / pen.Unit.y - 0.25f;
            // While it loads, one shell after the other comes in.
            const float loaded = loading ? kMagazine * std::clamp((kPause - you.Wait) / (kPause + kReload), 0.0f, 1.0f) : 0.0f;
            for (int i = 0; i < kMagazine; ++i)
            {
                const float x = 0.6f + 0.5f * static_cast<float>(i);
                const float whole = std::clamp(loaded - static_cast<float>(i), 0.0f, 1.0f);
                const bool full = i < you.Shells;
                pen.Box(x - 0.17f, y - 0.8f, x + 0.17f, y, WithAlpha(kInk, 0.72f), 0.17f);
                if (full || whole > 0.0f)
                    pen.Box(x - 0.12f, y - 0.75f, x + 0.12f, y - 0.75f + 0.7f * (full ? 1.0f : std::max(whole, 0.34f)), full ? ManifoldTheme::Accent : ManifoldTheme::Warning, 0.12f);
                if (full)
                    pen.Box(x - 0.12f, y - 0.75f, x + 0.12f, y - 0.55f, Mix(ManifoldTheme::Accent, kInk, 0.4f), 0.08f, ImDrawFlags_RoundCornersBottom);
            }
        }

        void Platforms(const Pen& pen, unsigned lit)
        {
            const ImVec4 earth(0.16f, 0.17f, 0.22f, 1.0f);
            for (int i = 1; i < kStoneCount; ++i)
            {
                const Stone& stone = kStones[i];
                const bool lamp = i <= kLamps;
                const bool on = lamp && (lit >> (i - 1) & 1) != 0;
                const float middle = (stone.Left + stone.Right) / 2.0f;
                // An island with grass on it, and the guard's step of bare stone.
                pen.Box(stone.Left + 0.5f, stone.Top - 0.72f, stone.Right - 0.5f, stone.Top - 0.2f, Mix(earth, kInk, 0.35f), 0.26f);
                pen.Box(stone.Left, stone.Top - 0.46f, stone.Right, stone.Top, lamp ? earth : kStoneColor, 0.2f);
                pen.Box(stone.Left, stone.Top - 0.18f, stone.Right, stone.Top, !lamp ? Mix(kStoneColor, ManifoldTheme::Text, 0.25f) : Mix(earth, ManifoldTheme::Accent, on ? 0.75f : 0.4f), 0.09f);
                if (!lamp)
                    continue;
                for (int blade = 0; blade < 5; ++blade)
                {
                    const float x = stone.Left + 0.3f + 3.3f * Scatter(i * 7 + blade);
                    pen.Tip(x - 0.07f, stone.Top - 0.02f, x + 0.03f, stone.Top + 0.16f, x + 0.07f, stone.Top - 0.02f, Mix(earth, ManifoldTheme::Accent, on ? 0.75f : 0.4f));
                }
                const float y = stone.Top - 1.3f;
                pen.Line(middle, stone.Top - 0.6f, middle, y + 0.5f, 0.06f, ManifoldTheme::Muted);
                pen.Box(middle - 0.24f, y + 0.4f, middle + 0.24f, y + 0.6f, ManifoldTheme::Muted, 0.08f);
                if (on)
                {
                    pen.Disc(middle, y, 1.5f, WithAlpha(kLight, 0.07f));
                    pen.Disc(middle, y, 1.0f, WithAlpha(kLight, 0.12f));
                    for (int ray = 0; ray < 8; ++ray)
                    {
                        const float angle = (static_cast<float>(ray) + 0.5f) * kPi / 4.0f;
                        const float far = 0.8f + 0.12f * Swing(0.5f, static_cast<float>(ray) * 0.5f);
                        pen.Line(middle + 0.62f * std::cos(angle), y + 0.62f * std::sin(angle), middle + far * std::cos(angle), y + far * std::sin(angle), 0.07f, kLight);
                    }
                }
                pen.Disc(middle, y, 0.48f, on ? kLight : ManifoldTheme::Muted);
                if (!on)
                    pen.Disc(middle, y, 0.4f, kInk);
                const char number[] = { static_cast<char>('0' + i), '\0' };
                pen.Text(middle, y - TextHeight(pen) / pen.Unit.y / 2.0f, TextHeight(pen), on ? kInk : ManifoldTheme::Label, number);
            }
        }

        void Door(const Pen& pen, unsigned lit)
        {
            int count = 0;
            for (int i = 0; i < kLamps; ++i)
                count += lit >> i & 1;
            const bool open = count == kLamps;
            const auto arch = [&pen](float half, float top, const ImVec4& color) {
                pen.Box(kDoor - half, 0.0f, kDoor + half, top - half, color);
                pen.Disc(kDoor, top - half, half, color);
            };
            if (open)
                pen.Disc(kDoor, 1.6f, 2.6f, WithAlpha(kLight, 0.10f));
            arch(kDoorHalf + 0.34f, 3.5f, kStoneColor);
            arch(kDoorHalf, 3.0f, open ? kLight : kInk);
            if (open)
            {
                arch(kDoorHalf * 0.7f, 2.6f, Mix(kLight, ManifoldTheme::Text, 0.6f));
                pen.List->AddQuadFilled(pen.At(kDoor - kDoorHalf, 0.0f), pen.At(kDoor + kDoorHalf, 0.0f), pen.At(kDoor + kDoorHalf - 0.7f, -0.7f), pen.At(kDoor - kDoorHalf - 1.1f, -0.7f), ImGui::GetColorU32(WithAlpha(kLight, 0.25f)));
                // The leaf stands open at the side.
                pen.Box(kDoor + kDoorHalf - 0.12f, 0.0f, kDoor + kDoorHalf + 0.22f, 2.3f, ImVec4(0.45f, 0.30f, 0.20f, 1.0f), 0.08f);
            }
            else
            {
                arch(kDoorHalf - 0.08f, 2.92f, ImVec4(0.36f, 0.24f, 0.17f, 1.0f));
                for (const float x : { -0.35f, 0.3f })
                    pen.Line(kDoor + x, 0.0f, kDoor + x, 2.55f, 0.05f, ImVec4(0.27f, 0.18f, 0.13f, 1.0f));
                pen.Text(kDoor, 1.0f, pen.Unit.y * 0.85f, kLight, ICON_FA_LOCK);
            }
            // One light in the arch for every lamp.
            for (int i = 0; i < kLamps; ++i)
            {
                const float angle = kPi * (0.94f - 0.88f * static_cast<float>(i) / (kLamps - 1));
                const bool on = (lit >> i & 1) != 0;
                pen.Disc(kDoor + 1.17f * std::cos(angle), 2.16f + 1.17f * std::sin(angle), 0.11f, on ? kLight : kInk);
            }
            char text[16];
            std::snprintf(text, sizeof(text), "%d of %d", count, kLamps);
            pen.Text(kDoor, 3.65f, TextHeight(pen), open ? kLight : ManifoldTheme::Text, open ? "open" : text);
        }

        // Prickly all around and in a bad mood: it fills the place that must not be touched.
        void Watchman(const Pen& pen, const Guard& guard, const Post& post)
        {
            if (!Visible(guard.X, post.Floor))
                return;
            const float half = post.Half;
            const float step = std::sin(guard.X * 5.0f);
            const Pen body = pen.From(guard.X, post.Floor, guard.Speed < 0.0f ? -1.0f : 1.0f);
            const ImVec4 coat = ManifoldTheme::Breakpoint;
            const ImVec4 prickle = Mix(coat, kInk, 0.35f);
            const float top = post.Height;
            const int spikes = static_cast<int>(half * 6.0f);
            const float wide = 2.0f * half / static_cast<float>(spikes);
            for (int i = 0; i < spikes; ++i)
            {
                const float x = -half + wide * static_cast<float>(i);
                const float lean = 0.12f * Swing(0.7f, static_cast<float>(i) * 0.13f) - 0.06f;
                body.Tip(x - 0.04f, top - 0.6f, x + wide / 2.0f + lean, top, x + wide + 0.04f, top - 0.6f, i % 2 == 0 ? prickle : Mix(prickle, coat, 0.5f));
            }
            for (const float side : { -1.0f, 1.0f })
            {
                for (const float y : { 0.35f, 0.65f, 0.95f })
                    body.Tip(side * (half - 0.35f), y - 0.17f, side * half, y, side * (half - 0.35f), y + 0.17f, prickle);
                body.Box(side * half * 0.45f - 0.2f, 0.06f * std::max(side * step, 0.0f), side * half * 0.45f + 0.26f, 0.06f * std::max(side * step, 0.0f) + 0.2f, prickle, 0.1f);
            }
            body.Box(-half + 0.16f, 0.1f, half - 0.16f, top - 0.26f, coat, 0.42f);
            body.Box(-half + 0.5f, top - 0.42f, half - 0.7f, top - 0.36f, WithAlpha(ManifoldTheme::Text, 0.3f), 0.03f);
            for (const float x : { -0.16f, 0.36f })
            {
                body.Disc(x, 0.68f, 0.21f, ManifoldTheme::Text);
                body.Disc(x + 0.07f, 0.65f, 0.1f, kInk);
            }
            // The brows make the bad mood.
            body.Line(-0.42f, 0.96f, 0.04f, 0.8f, 0.12f, kInk);
            body.Line(0.62f, 0.96f, 0.16f, 0.8f, 0.12f, kInk);
            body.Bow(-0.04f, 0.32f, 0.1f, 0.44f, 0.26f, 0.32f, 0.07f, kInk);
        }

        // The dark that opens around you when everyone starts again. You are always in the light, and it never gets quite black: an angry shot brings it every second.
        void Curtain(const Pen& pen, float width, float x, float y, float age)
        {
            constexpr float kOpens = 0.7f;
            if (!(age >= 0.0f && age < kOpens))
                return;
            const float share = age / kOpens;
            const float radius = 2.5f + width * 1.1f * share * share;
            const float thick = width * 1.3f;
            pen.List->AddCircle(pen.At(x, y), (radius + thick / 2.0f) * pen.Unit.x, ImGui::GetColorU32(WithAlpha(kInk, 0.7f * (1.0f - share))), 64, thick * pen.Unit.x);
        }

        void Notice(const Pen& pen, float width, float top, const char* text, float age)
        {
            const float height = ImGui::GetFontSize();
            const float most = width * pen.Unit.x * 0.86f - height * 2.4f;
            const ImVec2 size = ImGui::GetFont()->CalcTextSizeA(height, 1.0e6f, most, text);
            // It slides in from above.
            const float in = std::clamp(age / 0.25f, 0.0f, 1.0f);
            const ImVec2 at = pen.At(width / 2.0f, top + 2.0f * (1.0f - in));
            const float left = std::round(at.x - (size.x + height * 1.6f) / 2.0f);
            const float upper = std::round(at.y + height * 0.8f);
            const ImVec2 corner(left - height * 0.7f, upper - height * 0.45f);
            const ImVec2 end(left + height * 1.6f + size.x + height * 0.7f, upper + size.y + height * 0.45f);
            pen.List->AddRectFilled(corner, end, ImGui::GetColorU32(ManifoldTheme::Popup), height * 0.5f);
            pen.List->AddRect(corner, end, ImGui::GetColorU32(ManifoldTheme::Warning), height * 0.5f, 0, std::max(height * 0.08f, 1.0f));
            pen.List->AddText(ImGui::GetFont(), height, ImVec2(left, upper), ImGui::GetColorU32(ManifoldTheme::Warning), ICON_FA_REDO);
            pen.List->AddText(ImGui::GetFont(), height, ImVec2(left + height * 1.6f, upper), ImGui::GetColorU32(ManifoldTheme::Text), text, nullptr, most);
        }
    }

    bool DrawField(const Cast* cast, const Scene& scene, float height)
    {
        const float width = FieldWidth(scene.Level);
        const float tall = width * 0.52f;
        const float room = std::max(ImGui::GetContentRegionAvail().x, 1.0f);
        const float unit = std::min(room / width, std::max(height, 1.0f) / tall);
        const ImVec2 size(width * unit, tall * unit);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (room - size.x) / 2.0f);
        const ImVec2 corner = ImGui::GetCursorScreenPos();
        const ImVec2 end(corner.x + size.x, corner.y + size.y);
        ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
        ImGui::InvisibleButton("##field", size);
        ImGui::PopItemFlag();
        const bool shoots = ImGui::IsItemActive();

        ImDrawList* const list = ImGui::GetWindowDrawList();
        const float top = tall - kGroundHeight;
        const Pen pen{ list, ImVec2(corner.x, end.y - kGroundHeight * unit), ImVec2(unit, unit) };
        // ∑ Copies: a number the learner writes while the picture is drawn must not pass the test for one thing and then be another.
        const World world = cast ? *cast->Field : World{};
        const Fighter you = cast ? *cast->You : Fighter{};
        list->PushClipRect(corner, end, true);
        const bool seen = cast && Visible(you.X, you.Y);
        Night(pen, width, top, kGroundHeight, scene.Level - 1, seen ? (0.5f - you.X / width) * 2.0f : 0.0f);
        if (scene.Level == 3)
        {
            Platforms(pen, scene.Done);
            Door(pen, scene.Done);
        }
        if (cast)
        {
            for (int i = 0; scene.Level == 3 && i < kGuards; ++i)
                Watchman(pen, world.Guards[i], kPosts[i]);
            for (int i = 0; i < cast->Count; ++i)
            {
                const Fighter other = *cast->Others[i];
                if (scene.Level == 1)
                    Target(pen, other, you.Shells <= 0);
                else
                    Opponent(pen, other, (scene.Done >> i & 1) != 0, scene.Angry);
            }
            You(pen, you, scene);
            Shots(pen, world, you, scene.Angry);
            if (scene.Level < 3)
                Magazine(pen, top, you);
            if (scene.Level == 2 && seen)
                Bar(pen, you.X, you.Y + 2.0f, "Health", you.Health, ManifoldTheme::Accent);
            if (scene.Level == 3)
            {
                char text[160];
                std::snprintf(text, sizeof(text), "x %.2f    y %.2f    Health %d", you.X, you.Y, you.Health);
                Plate(pen, 0.4f, top - 0.4f, ManifoldTheme::Text, text);
            }
        }
        if (scene.Won)
            Confetti(pen, width, top);
        if (scene.Note)
        {
            if (seen)
                Curtain(pen, width, you.X, you.Y + 0.8f, scene.NoteAge);
            Notice(pen, width, top, scene.Note, scene.NoteAge);
        }
        list->PopClipRect();
        RoundCorners(list, corner, end, ImGui::GetStyleColorVec4(ImGuiCol_WindowBg));
        return shoots;
    }
}
