#include "Game/Field.h"

#include "Common/Crew.h"
#include "Game/Places.h"
#include "Generated/IconsFontAwesome5.h"
#include "UI/Theme.h"

#include "imgui.h"

#include <algorithm>
#include <bit>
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
            const bool armed = scene.Level != kDoorLevel;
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

        // The bubble of the target: a crack for every hit, and while it is mended a plaster on each of them.
        void TargetBubble(const Pen& pen, float shield, float age, bool mends)
        {
            constexpr int kCorners = 40;
            constexpr float kRadius = 0.98f;
            constexpr float kCracks[] = { 0.42f, -0.55f, 1.35f, -1.5f, 2.45f };
            const ImVec4 glass = Mix(ManifoldTheme::Text, ManifoldTheme::AddressText, age);
            // The thinner it is the softer it gets, and a hit leaves a dent for a moment.
            const float soft = 0.01f + 0.025f * (1.0f - shield) + 0.03f * (1.0f - age);
            const float turn = Phase(0.4f) * 2.0f * kPi;
            pen.Disc(0.0f, 0.0f, kRadius - 2.0f * soft, WithAlpha(glass, 0.05f + 0.10f * shield));
            for (int i = 0; i < kCorners; ++i)
            {
                const float angle = 2.0f * kPi * static_cast<float>(i) / kCorners;
                const float dent = 0.16f * (1.0f - age) * std::pow(std::max(std::cos(angle), 0.0f), 6.0f);
                const float radius = kRadius - soft * (1.0f + std::sin(3.0f * angle + turn)) - dent;
                pen.List->PathLineTo(pen.At(radius * std::cos(angle), radius * std::sin(angle)));
            }
            pen.List->PathStroke(ImGui::GetColorU32(WithAlpha(glass, 0.9f)), std::max((0.04f + 0.08f * shield) * std::fabs(pen.Unit.x), 1.0f), ImDrawFlags_Closed);
            pen.Bow(-0.74f, 0.2f, -0.64f, 0.62f, -0.22f, 0.76f, 0.07f, WithAlpha(ManifoldTheme::Text, 0.55f));
            const int cracks = std::min(static_cast<int>((1.0f - shield) * kFull / kShot + 0.5f), static_cast<int>(std::size(kCracks)));
            for (int i = 0; i < cracks; ++i)
            {
                const auto at = [&pen, angle = kCracks[i]](float radius, float side) { return pen.At(radius * std::cos(angle + side), radius * std::sin(angle + side)); };
                const ImVec2 line[] = { at(0.97f, 0.0f), at(0.84f, 0.1f), at(0.77f, -0.06f), at(0.62f, 0.05f) };
                const ImVec2 branch[] = { line[1], at(0.78f, 0.3f) };
                const ImU32 color = ImGui::GetColorU32(WithAlpha(ManifoldTheme::Text, 0.85f));
                const float thick = std::max(0.045f * std::fabs(pen.Unit.x), 1.0f);
                pen.List->AddPolyline(line, 4, color, thick);
                pen.List->AddPolyline(branch, 2, color, thick);
                if (mends)
                    pen.List->AddLine(at(0.88f, -0.22f), at(0.88f, 0.24f), ImGui::GetColorU32(ImVec4(0.93f, 0.78f, 0.60f, 1.0f)), 0.17f * std::fabs(pen.Unit.x));
            }
        }

        // A smug practice target in a bubble. It mends the bubble while you load.
        void Target(const Pen& pen, const Fighter& target, bool mends)
        {
            if (!Visible(target.X, target.Y))
                return;
            const float middle = target.Y + 1.0f;
            const bool hit = target.Flash > 0.0f;
            const float age = HitAge(target);
            const float shield = Share(target.Health);
            const bool worried = shield < 0.5f && !mends;
            const float side = target.Facing < 0.0f ? -1.0f : 1.0f;
            const ImVec4 shade = Mix(ManifoldTheme::Error, kInk, 0.45f);
            pen.Disc(target.X, target.Y, 0.8f, WithAlpha(kInk, 0.35f), 0.08f);
            const Pen foot = Stretched(pen, target);
            foot.Box(-0.08f, 0.1f, 0.08f, 0.5f, ManifoldTheme::Muted);
            foot.Box(-0.5f, 0.0f, 0.5f, 0.16f, ManifoldTheme::Muted, 0.08f);
            // Facing turns the pen: you come from the right of it.
            const Pen body = foot.From((worried && shield < 0.3f ? 0.02f * std::sin(Phase(2.5f) * 2.0f * kPi) : 0.0f) - 0.06f * (1.0f - age), hit ? 0.0f : 0.02f * Swing(0.5f));
            body.Disc(0.0f, 0.97f, 0.72f, shade);
            body.Disc(0.0f, 1.0f, 0.71f, ManifoldTheme::Error);
            body.Disc(0.0f, 1.0f, 0.60f, ManifoldTheme::Text);
            body.Disc(0.0f, 1.0f, 0.50f, ManifoldTheme::Error);

            // Hands on the hips, up in the air, or at the cheeks.
            for (const float arm : { -1.0f, 1.0f })
            {
                const bool works = mends && !hit && arm > 0.0f;
                const ImVec2 hand = hit ? ImVec2(0.68f, 1.5f) : works ? ImVec2(0.84f, 0.8f + 0.2f * Swing(1.1f)) : worried ? ImVec2(0.46f, 0.84f) : ImVec2(0.52f, 0.5f);
                body.Bow(arm * 0.66f, 0.92f, arm * (works ? 0.7f : 0.95f), hit ? 1.1f : 0.66f, arm * hand.x, hand.y, 0.08f, shade);
                body.Disc(arm * hand.x, hand.y, 0.11f, ManifoldTheme::Text);
            }
            const float glance = 0.045f * (2.0f * Swing(0.12f) - 1.0f);
            const bool blinks = Phase(0.23f) < 0.03f;
            for (const float eye : { -0.15f, 0.21f })
            {
                if (hit)
                {
                    body.Disc(eye, 1.11f, 0.16f, ManifoldTheme::Text);
                    body.Disc(eye, 1.11f, 0.05f, kInk);
                }
                else if (mends || blinks)
                    body.Bow(eye - 0.11f, 1.06f, eye, mends ? 1.22f : 1.02f, eye + 0.11f, 1.06f, 0.06f, kInk);
                else if (worried)
                {
                    body.Disc(eye, 1.1f, 0.14f, ManifoldTheme::Text);
                    body.Disc(eye + 0.05f, 1.09f, 0.065f, kInk);
                    body.Line(eye - 0.12f, eye < 0.0f ? 1.27f : 1.35f, eye + 0.12f, eye < 0.0f ? 1.35f : 1.27f, 0.06f, kInk);
                }
                else
                {
                    // Half closed, with one brow up.
                    body.Disc(eye, 1.08f, 0.14f, ManifoldTheme::Text);
                    body.Disc(eye + 0.03f + glance, 1.05f, 0.065f, kInk);
                    body.Box(eye - 0.15f, 1.1f, eye + 0.15f, 1.23f, ManifoldTheme::Error);
                    body.Line(eye - 0.15f, 1.1f, eye + 0.15f, 1.1f, 0.05f, kInk);
                    if (eye > 0.0f)
                        body.Bow(eye - 0.15f, 1.24f, eye, 1.42f, eye + 0.15f, 1.28f, 0.06f, kInk);
                }
            }
            if (hit)
                body.Disc(0.04f, 0.8f, 0.09f, kInk, 0.12f);
            else if (mends)
                body.Bow(-0.16f, 0.88f, 0.06f, 0.62f, 0.3f, 0.9f, 0.07f, kInk);
            else if (worried)
                body.Bow(-0.08f, 0.76f, 0.04f, 0.88f, 0.16f, 0.76f, 0.06f, kInk);
            else
                body.Bow(-0.14f, 0.84f, 0.1f, 0.72f, 0.28f, 0.94f, 0.06f, kInk);
            if (worried && !hit)
            {
                const float drop = Phase(0.45f);
                body.Disc(-0.42f, 1.34f - 0.4f * drop, 0.06f, WithAlpha(ManifoldTheme::AddressText, 1.0f - drop * drop), 0.09f);
            }
            if (target.Health > 0)
                TargetBubble(pen.From(target.X, middle, side), shield, age, mends);
            if (hit)
                Sparks(pen, target.X + side * 1.25f, middle, age, ManifoldTheme::AddressText);
            Bar(pen, target.X, target.Y + 2.2f, "Shield", target.Health, ManifoldTheme::AddressText);
            if (mends)
                pen.Text(target.X + side * 1.0f, target.Y + 0.7f + 0.2f * Swing(1.1f), std::max(TextHeight(pen), pen.Unit.y * 0.5f), ManifoldTheme::Text, ICON_FA_WRENCH);
        }

        // ∑ Only 16 bits of the mixed number go on: the signs are new when the number is, but nobody can read it back from them.
        unsigned Scrambled(unsigned number, unsigned index)
        {
            unsigned mixed = (((number * 0x9E3779B1u) >> 16) + index * 0x6C078965u) * 0x85EBCA6Bu;
            mixed = (mixed ^ mixed >> 13) * 0xC2B2AE35u;
            return mixed ^ mixed >> 16;
        }

        // A sign of the king's own script. Its head points to where `upright` does.
        void CipherSign(const Pen& pen, float x, float y, float size, float upright, unsigned which, const ImVec4& color)
        {
            const float up = size * std::cos(upright);
            const float over = size * std::sin(upright);
            const auto line = [&](float out1, float along1, float out2, float along2) {
                pen.Line(x + out1 * up - along1 * over, y + out1 * over + along1 * up, x + out2 * up - along2 * over, y + out2 * over + along2 * up, 0.2f * size, color);
            };
            const float way = which == 2 ? 1.0f : -1.0f;
            switch (which)
            {
            case 0: pen.Disc(x, y, 0.4f * size, color); break;
            case 1: pen.Ring(x, y, 0.36f * size, 0.18f * size, color); break;
            case 2:
            case 3:
                pen.Tip(x + 0.5f * way * up, y + 0.5f * way * over, x - 0.4f * way * up - 0.48f * over, y - 0.4f * way * over + 0.48f * up, x - 0.4f * way * up + 0.48f * over, y - 0.4f * way * over - 0.48f * up, color);
                break;
            case 4: pen.Star(x, y, 0.62f * size, color); break;
            case 5:
                line(-0.45f, 0.0f, 0.45f, 0.0f);
                line(0.0f, -0.45f, 0.0f, 0.45f);
                break;
            case 6:
                line(0.25f, -0.42f, 0.25f, 0.42f);
                line(-0.25f, -0.42f, -0.25f, 0.42f);
                break;
            default:
                pen.Disc(x + 0.3f * up, y + 0.3f * over, 0.2f * size, color);
                pen.Disc(x - 0.3f * up, y - 0.3f * over, 0.2f * size, color);
                break;
            }
        }

        // Two rings of signs around the shield turn against each other like the discs of a cipher, a good piece at once for a new key.
        void Cipher(const Pen& pen, float x, float y, unsigned number, float turn, const ImVec4& color)
        {
            constexpr int kCounts[] = { 20, 24 };
            constexpr int kTurns = 3;
            for (int ring = 0; ring < 2; ++ring)
            {
                const float radius = ring == 0 ? 2.25f : 2.64f;
                pen.List->PathArcTo(pen.At(x, y), (radius + 0.195f) * pen.Unit.x, -1.05f * kPi, 0.05f * kPi);
                pen.List->PathStroke(ImGui::GetColorU32(WithAlpha(color, 0.2f)), std::max(0.03f * pen.Unit.x, 1.0f));
                for (int i = 0; i < kCounts[ring]; ++i)
                {
                    const float way = Phase(0.006f) + (static_cast<float>(i) + kTurns * turn) / static_cast<float>(kCounts[ring]);
                    const float angle = (ring == 0 ? 2.0f : -2.0f) * kPi * way;
                    // They come up at one side and go down at the other.
                    const float seen = std::clamp(0.6f + 3.0f * std::sin(angle), 0.0f, 1.0f);
                    if (seen > 0.0f)
                        CipherSign(pen, x + radius * std::cos(angle), y + radius * std::sin(angle), 0.26f, angle, Scrambled(number, static_cast<unsigned>(i + ring * 32)) % 8, WithAlpha(color, (ring == 0 ? 0.9f : 0.5f) * seen));
                }
            }
        }

        // Fat, with a crown, and wound up with a key. The signs around the shield change when the number in memory does, but do not tell it.
        void King(const Pen& pen, const Fighter& boss, bool mends)
        {
            if (!Visible(boss.X, boss.Y))
                return;
            const unsigned shield = ShieldOf(boss);
            const float share = Share(static_cast<int>(std::min(shield, static_cast<unsigned>(kFull))));
            const float age = mends && boss.Wait > 0.0f ? 1.0f - std::min(boss.Wait / 0.3f, 1.0f) : 1.0f;
            const float turn = age * age * (3.0f - 2.0f * age);
            const bool hit = mends && age < 0.4f;
            const float middle = boss.Y + 1.55f;
            const float side = boss.Facing < 0.0f ? -1.0f : 1.0f;
            pen.Disc(boss.X, boss.Y, 1.5f, WithAlpha(kInk, 0.35f), 0.12f);
            const ImVec4 glass = hit ? ManifoldTheme::Text : ManifoldTheme::CodeLabel;
            pen.Disc(boss.X, middle, 1.95f, WithAlpha(glass, 0.05f + 0.06f * share));

            const Pen body = pen.From(boss.X, boss.Y, side * 1.75f, mends ? 1.6f + 0.15f * age : 1.75f);
            // The key in his back.
            const float wing = 0.05f + 0.2f * std::fabs(std::cos(2.0f * kPi * (Phase(0.05f) + turn)));
            body.Box(-1.0f, 0.77f, -0.8f, 0.85f, Mix(kLight, kInk, 0.4f));
            for (const float way : { -1.0f, 1.0f })
                body.Disc(-0.99f, 0.81f + way * wing * 0.8f, 0.07f, Mix(kLight, kInk, 0.25f), wing);
            Bug(body, hit ? Face::Hurt : Face::Calm, 0.0f, hit);
            // The crown jumps when he is hit.
            const Pen crown = body.From(0.0f, mends ? 0.3f * std::sin(kPi * std::min(age * 1.4f, 1.0f)) : 0.0f);
            for (int i = 0; i < 3; ++i)
            {
                const float x = 0.18f + 0.2f * static_cast<float>(i);
                const float y = 1.5f - 0.04f * static_cast<float>(i);
                crown.Tip(x - 0.13f, 1.1f, x, y, x + 0.13f, 1.1f, kLight);
                crown.Disc(x, y, 0.055f, ManifoldTheme::Error);
            }
            crown.Box(0.05f, 1.02f, 0.71f, 1.16f, kLight, 0.03f);
            crown.Box(0.05f, 1.02f, 0.71f, 1.06f, Mix(kLight, kInk, 0.3f), 0.03f);
            const float mumbles = Swing(1.7f) * Swing(0.13f);
            // He looks from one side to the other under heavy lids. While he mends he shuts his eyes and counts.
            const float look = std::clamp(3.0f * (Swing(0.09f) - 0.5f), -1.0f, 1.0f);
            const ImVec4 skin = Mix(hit ? Mix(ManifoldTheme::Warning, ManifoldTheme::Text, 0.7f) : ManifoldTheme::Warning, kInk, 0.55f);
            for (const float x : { 0.42f, 0.7f })
            {
                if (!hit)
                    body.Disc(x, 0.76f, 0.15f, mends ? skin : ManifoldTheme::Text, 0.16f);
                if (mends && !hit)
                    body.Bow(x - 0.11f, 0.78f, x, 0.66f, x + 0.11f, 0.78f, 0.05f, ManifoldTheme::Text);
                if (mends)
                    continue;
                body.Disc(x + 0.06f * look, 0.73f, 0.07f, kInk);
                body.Box(x - 0.15f, 0.8f, x + 0.15f, 0.93f, skin);
                body.Line(x - 0.14f, 0.8f, x + 0.14f, 0.8f, 0.035f, Mix(skin, kInk, 0.6f));
            }
            // A moustache, and under it the mouth that mumbles.
            body.Disc(0.59f, 0.5f, 0.15f, skin, 0.07f);
            body.Disc(0.58f, 0.41f, 0.06f, kInk, 0.02f + 0.04f * mumbles);
            for (const float way : { -1.0f, 1.0f })
                body.Bow(0.58f, 0.56f - 0.04f * mumbles, 0.58f + way * 0.16f, 0.4f - 0.05f * mumbles, 0.58f + way * 0.3f, 0.6f, 0.1f, kLight);

            // Whole it is a ring. A hit breaks it into pieces, and they turn until they are one again.
            if (!mends)
                pen.Ring(boss.X, middle, 1.95f, 0.05f + 0.08f * share, WithAlpha(glass, 0.9f));
            constexpr int kPieces = 6;
            const float away = 0.1f * (1.0f - age);
            for (int i = 0; mends && i < kPieces; ++i)
            {
                const float start = 2.0f * kPi * (static_cast<float>(i) + 0.3f * (1.0f - age) + turn) / kPieces;
                const float half = (0.2f + 0.3f * age) * 2.0f * kPi / kPieces;
                pen.List->PathArcTo(pen.At(boss.X, middle), (1.95f + away) * pen.Unit.x, start - half, start + half);
                pen.List->PathStroke(ImGui::GetColorU32(glass), 0.13f * pen.Unit.x);
            }
            for (int i = 0; i < 6; ++i)
            {
                const float up = 2.0f * Phase(0.1f, static_cast<float>(i) / 6.0f);
                if (up < 1.0f)
                    CipherSign(pen, boss.X + side * (2.05f + 1.3f * up), boss.Y + 0.95f + 0.75f * up * up + 0.1f * std::sin(up * 9.0f), 0.14f + 0.16f * up, kPi / 2.0f, static_cast<unsigned>(i * 3 + 2) % 8, WithAlpha(glass, 0.7f * std::sin(kPi * up)));
            }
            Cipher(pen, boss.X, middle, static_cast<unsigned>(boss.Health), turn, glass);
            if (mends)
                Sparks(pen, boss.X + side * 1.7f, boss.Y + 1.0f, age, ManifoldTheme::CodeLabel);
            Bar(pen, boss.X, boss.Y + 4.5f, "Shield", static_cast<int>(std::min(shield, 999u)), ManifoldTheme::CodeLabel);
        }

        void Friend(const Pen& pen, const Fighter& pip, bool won)
        {
            if (!Visible(pip.X, pip.Y))
                return;
            const bool hit = pip.Flash > 0.0f;
            pen.Disc(pip.X, std::min(pip.Y, 0.0f), 0.5f, WithAlpha(kInk, 0.35f), 0.07f);
            const Pen body = Stretched(pen, pip).From(0.0f, won ? 0.35f * std::fabs(std::sin(Phase(0.6f) * 2.0f * kPi)) : 0.0f, 0.78f, 0.78f);
            const float step = Step(pip);
            // A scarf in your colour. Its end flies when he runs after you.
            const float wave = step == 0.0f ? 0.06f * Swing(0.3f) : 0.35f + 0.12f * std::sin(step);
            const ImVec4 wool = hit ? ManifoldTheme::Text : Mix(ManifoldTheme::Accent, kInk, 0.12f);
            body.Tip(-0.42f, 0.5f, -0.95f - 0.2f * wave, 0.02f + wave, -0.62f - 0.3f * wave, 0.0f + 0.7f * wave, Mix(wool, kInk, 0.3f));
            Chip(body, hit ? Face::Hurt : won ? Face::Happy : Face::Calm, step, hit, ManifoldTheme::AddressText);
            body.Box(-0.57f, 0.27f, 0.57f, 0.47f, wool, 0.1f);
            if (won)
                return;
            // Without the number: in a small window it would lie over yours.
            Gauge(pen, pip.X - 1.2f, pip.X + 1.2f, pip.Y + 1.7f, Share(pip.Health), ManifoldTheme::AddressText);
            pen.Text(pip.X, pip.Y + 2.04f, TextHeight(pen), ManifoldTheme::Text, "Pip");
        }

        constexpr ImVec4 kHoney(0.95f, 0.68f, 0.20f, 1.0f);

        // How far they are with changing places: 0 in the middle of it, 1 when they stand. A clock that is not one lets them stand.
        float Settled(float swap)
        {
            constexpr float kLeaves = 0.18f;
            constexpr float kLands = 0.28f;
            if (!(swap > 0.0f && swap <= kSwapTime))
                return 1.0f;
            const float way = std::min(std::min(swap / kLeaves, (kSwapTime - swap) / kLands), 1.0f);
            return way * way * (3.0f - 2.0f * way);
        }

        // One of the hive: how healthy it is, is its secret. Each holds a thread of honey from the same door, until it falls.
        void Hider(const Pen& pen, const Fighter& bug, float swap)
        {
            if (!Visible(bug.X, bug.Y))
                return;
            const float stands = Settled(swap);
            const float flies = 1.0f - stands;
            const bool down = bug.Health <= 0;
            const float side = bug.Facing < 0.0f ? -1.0f : 1.0f;
            // It turns round once on the spot, and nobody knows who comes out.
            const float wide = side * (0.4f + 0.6f * stands);
            const float high = bug.Y + 0.4f * flies;
            const float slack = 1.8f + 0.3f * Swing(0.2f, bug.X * 0.1f);
            if (!down)
                pen.List->AddBezierQuadratic(pen.At(bug.X - wide * 0.8f, high + 0.95f), pen.At(bug.X - side * slack, bug.Y + 3.3f), pen.At(15.6f, 4.15f), ImGui::GetColorU32(WithAlpha(kHoney, 0.5f)), std::max(std::round(pen.Unit.x * 0.05f), 1.0f), 16);
            pen.Disc(bug.X, bug.Y, 0.8f - 0.25f * flies, WithAlpha(kInk, 0.35f), 0.08f);
            // Each sends a little honey dust halfway to both sides, where it meets that of the next one.
            for (int i = 0; i < 4 && flies > 0.0f; ++i)
            {
                const float way = std::max(flies - 0.2f * static_cast<float>(i / 2), 0.0f);
                const float away = (i % 2 == 0 ? 1.5f : -1.5f) * way;
                pen.Disc(bug.X + away, bug.Y + 0.75f + 0.95f * std::sin(way * kPi / 2.0f), 0.2f - 0.07f * static_cast<float>(i / 2), WithAlpha(kHoney, 0.45f * flies));
            }
            const float tall = 1.0f + 0.08f * flies;
            Bug(down ? pen.From(bug.X, high + 1.25f, wide, -1.0f) : pen.From(bug.X, high, wide, tall), down ? Face::Down : Face::Calm, Step(bug), bug.Flash > 0.0f);
            const float share = std::clamp(static_cast<float>(bug.Health) / kMostInHive, 0.0f, 1.0f);
            Gauge(pen, bug.X - 0.9f, bug.X + 0.9f, bug.Y + 2.0f, share, ManifoldTheme::Warning);
            pen.Text(bug.X, bug.Y + 2.3f, TextHeight(pen), ManifoldTheme::Label, down ? "down" : "?");
        }

        // One comb for every round, the windows of the hive. A lost one is dark, leaks and gets a plaster.
        void Combs(const Pen& pen, float middle, float top, unsigned lost)
        {
            constexpr ImVec4 kPlaster(0.86f, 0.70f, 0.56f, 1.0f);
            constexpr float kRadius = 1.1f;
            for (int i = 0; i < kRounds; ++i)
            {
                // On the hive in Places.cpp, which leans with every round.
                const float y = top - (i == 1 ? 4.45f : 5.5f);
                const float x = middle + 3.5f + 1.85f * static_cast<float>(i - 1) + 0.008f * static_cast<float>(std::min(lost, 3u)) * y * y;
                const bool whole = static_cast<unsigned>(i) >= lost;
                const ImVec2 at = pen.At(x, y);
                const auto comb = [&](float size, const ImVec4& color) { pen.List->AddNgonFilled(at, size * pen.Unit.x, ImGui::GetColorU32(color), 6); };
                comb(kRadius, kInk);
                comb(kRadius * 0.88f, whole ? kHoney : Mix(kInk, kHoney, 0.28f));
                if (whole)
                {
                    comb(kRadius * 0.6f, Mix(kHoney, kLight, 0.35f + 0.25f * Swing(0.2f, static_cast<float>(i) * 0.3f)));
                    pen.Disc(x - 0.32f, y + 0.38f, 0.2f, WithAlpha(ManifoldTheme::Text, 0.65f), 0.1f);
                    continue;
                }
                comb(kRadius * 0.72f, kInk);
                // The honey runs down the straw.
                const float end = y - 1.6f - 0.25f * Swing(0.1f, static_cast<float>(i) * 0.4f);
                pen.Box(x - 0.42f, end, x - 0.18f, y - 0.5f, kHoney, 0.12f);
                pen.Box(x - 0.1f, y - 1.25f, x + 0.1f, y - 0.5f, kHoney, 0.1f);
                pen.Disc(x - 0.05f, y - 0.62f, 0.56f, kHoney, 0.22f);
                pen.Line(x - 0.52f, y + 0.44f, x + 0.52f, y - 0.16f, 0.36f, kPlaster);
                pen.Disc(x - 0.52f, y + 0.44f, 0.18f, kPlaster);
                pen.Disc(x + 0.52f, y - 0.16f, 0.18f, kPlaster);
                pen.Line(x - 0.17f, y + 0.24f, x + 0.17f, y + 0.04f, 0.36f, Mix(kPlaster, kInk, 0.18f));
            }
        }

        // A warm light without an edge.
        void Lamplight(const Pen& pen, float x, float y, float wide, float tall, const ImVec4& color)
        {
            constexpr int kRim = 28;
            ImDrawList& list = *pen.List;
            const ImVec2 white = ImGui::GetFontTexUvWhitePixel();
            list.PrimReserve(kRim * 3, kRim + 1);
            const ImU32 none = ImGui::GetColorU32(WithAlpha(color, 0.0f));
            const unsigned first = list._VtxCurrentIdx;
            list.PrimWriteVtx(pen.At(x, y), white, ImGui::GetColorU32(color));
            for (int i = 0; i < kRim; ++i)
            {
                const float angle = 2.0f * kPi * static_cast<float>(i) / kRim;
                list.PrimWriteVtx(pen.At(x + wide * std::cos(angle), y + tall * std::sin(angle)), white, none);
                for (const int corner : { 0, 1 + i, 1 + (i + 1) % kRim })
                    list.PrimWriteIdx(static_cast<ImDrawIdx>(first + static_cast<unsigned>(corner)));
            }
        }

        // In her tree, with the code on an endless scroll in front of her. She sleeps when she does not get on with it.
        void Reading(const Pen& pen, const Reader& owl, int size)
        {
            constexpr float kX = 26.5f;
            constexpr float kPerch = 6.8f;
            static int last = 0;
            static double moved = 0.0;
            // ∑ Zero is a new start and not a byte she has read: who was asleep sleeps on.
            if ((owl.At != last && owl.At != 0) || ImGui::GetTime() < moved)
            {
                last = owl.At;
                moved = ImGui::GetTime();
            }
            const double rest = ImGui::GetTime() - moved - 0.4;
            const bool asleep = rest > 0.0;
            // Her eyes close at once, then the scroll slips off its hook and the lamp burns down.
            const float slack = static_cast<float>(std::clamp(rest, 0.0, 1.0));
            const float fallen = slack * slack * (3.0f - 2.0f * slack);
            const float lamp = 1.0f - 0.85f * fallen;
            const float at = std::clamp(static_cast<float>(owl.At) / static_cast<float>(std::max(size, 1)), 0.0f, 1.0f);

            // Over the sheet to the right, and along the band below it back to the start.
            constexpr float kTurn = 0.68f;
            constexpr float kHalf = 3.3f;
            constexpr float kTall = 0.92f;
            constexpr float kMiddle = 5.6f;
            const float over = std::min(at / kTurn, 1.0f);
            const float back = std::max((at - kTurn) / (1.0f - kTurn), 0.0f);
            const float look = at < kTurn ? over * 2.0f - 1.0f : 1.0f - 2.0f * back;

            constexpr ImVec4 kGlow(1.0f, 0.66f, 0.30f, 1.0f);
            Lamplight(pen, kX - 1.4f, 8.2f, 10.0f, 8.4f, WithAlpha(kGlow, 0.34f * lamp));
            Lamplight(pen, kX, 8.2f, 6.0f, 5.0f, WithAlpha(ImVec4(0.50f, 0.68f, 0.74f, 1.0f), 0.24f * fallen));
            Lamplight(pen, kX, 0.1f, 7.0f, 0.9f, WithAlpha(kGlow, 0.12f * lamp));

            // The scroll hangs down from one end when it has slipped.
            const float angle = kPi * 0.5f * fallen;
            const float length = 2.0f * kHalf - 3.1f * fallen;
            const float half = kTall - 0.27f * fallen;
            const auto place = [&](float along, float across) {
                const float curl = fallen * along * 0.07f * std::sin(along * 1.1f - Phase(0.15f) * 2.0f * kPi);
                return pen.At(kX - kHalf + 1.7f * fallen + along * std::cos(angle) + (across + curl) * std::sin(angle), kMiddle + 0.9f * fallen - along * std::sin(angle) + across * std::cos(angle));
            };
            const auto sheet = [&](float from, float to, float low, float high, const ImVec4& color) { pen.List->AddQuadFilled(place(from, high), place(to, high), place(to, low), place(from, low), ImGui::GetColorU32(color)); };
            const ImVec4 paper = Mix(ImVec4(0.26f, 0.31f, 0.34f, 1.0f), ImVec4(0.78f, 0.62f, 0.40f, 1.0f), lamp);
            const ImVec4 wood = Mix(ImVec4(0.42f, 0.27f, 0.17f, 1.0f), kInk, 0.5f * fallen);
            // The band below the sheet makes it endless.
            constexpr float kDeep = 2.6f;
            constexpr float kLow = kMiddle - kTall;
            if (!asleep)
                pen.List->AddBezierQuadratic(pen.At(kX + kHalf, kLow), pen.At(kX, kDeep), pen.At(kX - kHalf, kLow), ImGui::GetColorU32(Mix(paper, kInk, 0.4f)), 0.34f * pen.Unit.x);
            constexpr int kParts = 6;
            for (int i = 0; i < kParts; ++i)
                sheet(length * static_cast<float>(i) / kParts, length * static_cast<float>(i + 1) / kParts + 0.03f, -half, half, paper);
            if (!asleep && at < kTurn)
            {
                const float x = kX - kHalf + 2.0f * kHalf * over;
                const ImU32 bright = ImGui::GetColorU32(ImVec4(1.0f, 0.95f, 0.78f, 0.95f));
                const ImU32 none = ImGui::GetColorU32(ImVec4(1.0f, 0.95f, 0.78f, 0.0f));
                pen.List->AddRectFilledMultiColor(pen.At(std::max(x - 2.6f, kX - kHalf), kMiddle + kTall), pen.At(x, kLow), none, bright, bright, none);
                pen.List->AddRectFilledMultiColor(pen.At(x, kMiddle + kTall), pen.At(std::min(x + 0.5f, kX + kHalf), kLow), bright, none, none, bright);
            }
            // Lines of code, each with its indent.
            const ImVec4 inks[] = { ManifoldTheme::CodeKeyword, ManifoldTheme::AddressText, ManifoldTheme::Accent, kInk };
            constexpr float kIndents[] = { 0.5f, 0.95f, 1.4f, 0.95f };
            for (int row = 0; row < 4; ++row)
            {
                const float y = half * (0.66f - 0.44f * static_cast<float>(row));
                float from = kIndents[row];
                for (int i = 0; i < 5; ++i)
                {
                    const float to = from + 0.3f + 0.85f * Scatter(row * 9 + i + 40);
                    if (to > length - 0.4f)
                        break;
                    sheet(from, to, y - 0.07f, y + 0.07f, Mix(Mix(inks[(row * 2 + i) % 4], kInk, 0.62f), paper, 0.12f + 0.3f * fallen));
                    from = to + 0.2f;
                }
            }
            for (const float along : { 0.0f, length })
            {
                const float fat = along > 0.0f ? 0.2f + 0.08f * fallen : 0.2f - 0.1f * fallen;
                sheet(along - 0.07f, along + 0.07f, -half - 0.26f, half + 0.26f, wood);
                sheet(along - fat, along + fat, -half - 0.04f, half + 0.04f, Mix(paper, kInk, 0.18f));
            }
            if (!asleep && at >= kTurn)
            {
                const float x = kX + kHalf * look;
                const float y = kLow - 2.0f * (1.0f - back) * back * (kLow - kDeep);
                Lamplight(pen, x, y, 1.2f, 0.9f, WithAlpha(kLight, 0.9f));
                pen.Disc(x, y, 0.17f, ManifoldTheme::Text);
            }

            Owl(pen.From(kX, kPerch, 1.45f, 1.45f), look, asleep);

            // Her lamp.
            constexpr float kLampX = 23.6f;
            const float sway = 0.12f * (Swing(0.12f) - 0.5f);
            const Pen hung = pen.From(kLampX + sway, 10.3f);
            const ImVec4 iron = Mix(ManifoldTheme::Muted, kInk, 0.5f);
            pen.Line(kLampX, 12.55f, kLampX + sway, 11.2f, 0.06f, iron);
            Lamplight(hung, 0.0f, 0.0f, 2.8f, 2.8f, WithAlpha(kGlow, 0.75f * lamp));
            hung.Box(-0.42f, -0.5f, 0.42f, 0.5f, Mix(ImVec4(0.30f, 0.17f, 0.10f, 1.0f), kLight, lamp), 0.25f);
            hung.Disc(0.0f, -0.05f, 0.17f, Mix(ImVec4(0.85f, 0.40f, 0.18f, 1.0f), ManifoldTheme::Text, lamp), 0.1f + 0.2f * lamp);
            hung.Box(-0.5f, 0.42f, 0.5f, 0.62f, iron, 0.08f);
            hung.Box(-0.2f, 0.58f, 0.2f, 0.84f, iron, 0.08f);
            hung.Box(-0.46f, -0.64f, 0.46f, -0.46f, iron, 0.08f);
            for (int i = 0; i < 3 && asleep; ++i)
            {
                const float age = Phase(0.3f, static_cast<float>(i) / 3.0f);
                pen.Text(kX + 1.5f + 1.5f * age + 0.2f * std::sin(age * 9.0f), kPerch + 2.9f + 2.4f * age, TextHeight(pen) * (0.9f + 1.1f * age), WithAlpha(ManifoldTheme::Text, (1.0f - age * age) * slack), "z");
            }
        }

        // The bugs wear what their homes are made of: a toadstool or a leaf. The zero of the pen is under the middle of the hat.
        void BugHat(const Pen& pen, bool leaf)
        {
            constexpr ImVec4 kPale(0.93f, 0.90f, 0.80f, 1.0f);
            constexpr ImVec4 kCap(0.66f, 0.30f, 0.42f, 1.0f);
            constexpr ImVec4 kLeaf(0.72f, 0.33f, 0.20f, 1.0f);
            if (leaf)
            {
                const ImVec4 vein = Mix(kLeaf, kInk, 0.45f);
                pen.Bow(-0.36f, 0.06f, -0.54f, 0.16f, -0.52f, 0.36f, 0.07f, vein);
                pen.Box(-0.42f, -0.06f, 0.36f, 0.3f, kLeaf, 0.26f, ImDrawFlags_RoundCornersTop);
                pen.Tip(0.12f, 0.29f, 0.66f, -0.1f, 0.12f, -0.06f, kLeaf);
                for (const float x : { -0.28f, -0.04f, 0.2f })
                    pen.Tip(x - 0.14f, -0.05f, x + 0.02f, -0.17f, x + 0.12f, -0.05f, kLeaf);
                pen.Bow(-0.38f, 0.04f, 0.06f, 0.16f, 0.5f, -0.03f, 0.05f, vein);
                pen.Line(-0.06f, 0.1f, 0.06f, 0.25f, 0.04f, vein);
                pen.Line(0.14f, 0.09f, 0.26f, 0.18f, 0.04f, vein);
                return;
            }
            pen.Box(-0.42f, -0.06f, 0.42f, 0.34f, kCap, 0.34f, ImDrawFlags_RoundCornersTop);
            pen.Box(-0.42f, -0.08f, 0.42f, 0.0f, Mix(kPale, kInk, 0.2f), 0.04f);
            pen.Disc(-0.2f, 0.12f, 0.08f, kPale, 0.06f);
            pen.Disc(0.06f, 0.24f, 0.1f, kPale, 0.06f);
            pen.Disc(0.26f, 0.1f, 0.06f, kPale, 0.06f);
        }

        // A word in a burst: its points say as much as the word does.
        void Burst(const Pen& pen, float x, float y, const char* text)
        {
            constexpr int kPoints = 11;
            const float height = TextHeight(pen) * 1.1f;
            const ImVec2 size = ImGui::GetFont()->CalcTextSizeA(height, 1.0e6f, 0.0f, text);
            const float wide = size.x / pen.Unit.x * 0.62f;
            const float tall = size.y / pen.Unit.y * 0.62f;
            const ImVec4 color = Mix(ManifoldTheme::Error, kInk, 0.55f);
            pen.Disc(x, y + tall, wide, color, tall);
            for (int i = 0; i < kPoints; ++i)
            {
                const float angle = 2.0f * kPi * static_cast<float>(i) / kPoints;
                const float far = 1.42f + 0.12f * Swing(2.0f, static_cast<float>(i) * 0.37f);
                pen.Tip(x + wide * std::cos(angle - 0.3f), y + tall + tall * std::sin(angle - 0.3f), x + wide * far * std::cos(angle), y + tall + tall * far * std::sin(angle), x + wide * std::cos(angle + 0.3f), y + tall + tall * std::sin(angle + 0.3f), color);
            }
            pen.Text(x, y + tall - size.y / pen.Unit.y / 2.0f, height, ManifoldTheme::Text, text);
        }

        void Opponent(const Pen& pen, const Fighter& other, bool fell, bool angry, bool leaf)
        {
            if (!Visible(other.X, other.Y))
                return;
            const bool hit = other.Flash > 0.0f;
            const float age = HitAge(other);
            const float side = other.Facing < 0.0f ? -1.0f : 1.0f;
            // Between two shots it breathes in, and the shot pushes it back.
            const float breath = !fell && other.Wait > 0.0f && other.Wait < 0.3f ? 1.0f - other.Wait / 0.3f : 0.0f;
            const float kick = !fell && other.Wait > 0.85f && other.Wait < 1.0f ? (other.Wait - 0.85f) / 0.15f : 0.0f;
            const float stamp = angry && !fell ? std::fabs(std::sin(Phase(1.1f, other.X * 0.1f) * 2.0f * kPi)) : 0.0f;
            const float back = 0.14f * kick + (hit ? 0.2f * std::sin(age * kPi) : 0.0f);
            pen.Disc(other.X, other.Y, 0.8f, WithAlpha(kInk, 0.35f), 0.08f);
            Pen body = Stretched(pen, other).From(-back, 0.05f * stamp, 1.0f + 0.03f * breath, 1.0f + 0.07f * breath - 0.06f * kick);
            if (fell)
            {
                // Once over its own head, and it lies on its back.
                const float over = 1.0f - 2.0f * age;
                body = pen.From(other.X, other.Y + 0.63f - 0.62f * over + 0.7f * std::sin(age * kPi), side, over);
            }
            else if (angry)
            {
                // Its bristles stand up.
                for (int i = 0; i < 6; ++i)
                {
                    const float angle = kPi * (0.5f + 0.1f * static_cast<float>(i));
                    const float far = 1.36f + 0.1f * Swing(1.9f, static_cast<float>(i) * 0.3f);
                    body.Tip(-0.12f + 0.7f * std::cos(angle - 0.14f), 0.78f + 0.5f * std::sin(angle - 0.14f), -0.12f + 0.74f * far * std::cos(angle), 0.78f + 0.56f * far * std::sin(angle), -0.12f + 0.7f * std::cos(angle + 0.14f), 0.78f + 0.5f * std::sin(angle + 0.14f), Mix(ManifoldTheme::Error, kInk, 0.45f));
                }
            }
            Bug(body, fell ? Face::Down : angry ? Face::Angry : hit ? Face::Hurt : Face::Calm, Step(other), hit);
            if (kick > 0.0f)
                body.Disc(0.66f, 0.5f, 0.1f, kInk);
            if (hit)
            {
                Sparks(pen, other.X, other.Y + 0.8f, age, ManifoldTheme::Text);
                pen.Star(other.X + side * 0.95f, other.Y + 0.95f, 0.65f * (1.0f - age), ManifoldTheme::CodeLabel);
            }
            if (fell)
            {
                // The hat comes down on a foot.
                BugHat(pen.From(other.X + side * (0.32f - 0.72f * age), other.Y + 1.32f + 0.05f * Swing(1.5f) + 0.25f * std::sin(age * kPi), side), leaf);
                if (!hit)
                    Dizzy(pen, other.X + side * 0.6f, other.Y + 1.3f);
                pen.Text(other.X, other.Y + 2.0f, TextHeight(pen), ManifoldTheme::Label, "down");
                return;
            }
            // It steams, and the hat dances on it like a lid.
            const float lid = angry ? 0.14f + 0.16f * std::fabs(std::sin(Phase(1.7f, other.X * 0.1f) * 2.0f * kPi)) : 0.0f;
            for (int i = 0; i < 5 && angry; ++i)
            {
                const float rise = Phase(0.9f, static_cast<float>(i) / 5.0f);
                const float away = i % 2 == 0 ? -1.0f : 1.0f;
                body.Disc(0.34f + away * (0.3f + 0.5f * rise), 1.12f + 0.5f * rise, 0.09f + 0.1f * rise, WithAlpha(ManifoldTheme::Text, 0.55f * (1.0f - rise)));
            }
            BugHat(body.From(0.32f, 1.1f + lid + (hit ? 0.45f * std::sin(age * kPi) : 0.0f)), leaf);
            Bar(pen, other.X, other.Y + 2.0f, "Health", other.Health, angry ? ManifoldTheme::Error : ManifoldTheme::Warning);
            if (angry)
                Burst(pen, other.X, other.Y + 2.42f + 1.25f * TextHeight(pen) / pen.Unit.y, "angry!");
        }

        void Shots(const Pen& pen, const World& world, const Fighter& you, const Fighter& pip, bool angry)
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
                // Theirs follow somebody, so the tail points away from there.
                const Fighter& victim = shot.Target != 0 && pip.Side != 0 ? pip : you;
                float x = shot.X - victim.X;
                float y = shot.Y - victim.Y - kBodyHeight / 2.0f;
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

        // The wire that leads from lamp to lamp and into the door. A lamp feeds the piece that leaves it.
        void LampWire(const Pen& pen, unsigned lit)
        {
            const auto hook = [](int lamp) {
                return lamp > kLamps ? ImVec2(kDoor - 1.2f, 2.8f) : ImVec2((kStones[lamp].Left + kStones[lamp].Right) / 2.0f, kStones[lamp].Top - 0.75f);
            };
            for (int i = 1; i <= kLamps; ++i)
            {
                const bool on = (lit >> (i - 1) & 1) != 0;
                const ImVec2 from = hook(i);
                const ImVec2 to = hook(i + 1);
                // One lamp above the other: the wire hangs to the side.
                const bool above = from.x == to.x;
                const ImVec2 sag((from.x + to.x) / 2.0f + (above ? 3.0f : 0.0f), std::min(from.y, to.y) + (above ? 1.0f : -1.1f));
                pen.Bow(from.x, from.y, sag.x, sag.y, to.x, to.y, 0.05f, on ? Mix(kInk, kLight, 0.45f) : kStoneColor);
                const int bulbs = static_cast<int>((std::fabs(to.x - from.x) + std::fabs(to.y - from.y)) / 1.9f);
                for (int bulb = 1; bulb < bulbs; ++bulb)
                {
                    const float way = static_cast<float>(bulb) / static_cast<float>(bulbs);
                    const float rest = 1.0f - way;
                    const float x = rest * rest * from.x + 2.0f * rest * way * sag.x + way * way * to.x;
                    const float y = rest * rest * from.y + 2.0f * rest * way * sag.y + way * way * to.y - 0.08f;
                    pen.Disc(x, y, on ? 0.1f + 0.05f * Swing(0.35f, 1.0f - way) : 0.08f, on ? kLight : Mix(kStoneColor, ManifoldTheme::Muted, 0.4f));
                }
            }
        }

        void Platforms(const Pen& pen, unsigned lit)
        {
            constexpr ImVec4 kSlab(0.235f, 0.225f, 0.315f, 1.0f);
            const ImVec4 under = Mix(kSlab, kInk, 0.5f);
            LampWire(pen, lit);
            for (int i = 1; i < kStoneCount; ++i)
            {
                const Stone& stone = kStones[i];
                const bool lamp = i <= kLamps;
                const bool on = lamp && (lit >> (i - 1) & 1) != 0;
                const float middle = (stone.Left + stone.Right) / 2.0f;
                // A floor of the ruin with grass on it, and the guard's step of bare stone.
                for (const float side : { -1.0f, 1.0f })
                {
                    const float end = middle + side * (stone.Right - middle - 0.35f);
                    pen.Tip(end, stone.Top - 0.4f, end - side * 0.9f, stone.Top - 0.4f, end - side * 0.9f, stone.Top - 1.1f, under);
                }
                pen.Box(stone.Left + 0.3f, stone.Top - 0.62f, stone.Right - 0.3f, stone.Top - 0.3f, under, 0.1f);
                pen.Box(stone.Left, stone.Top - 0.46f, stone.Right, stone.Top, kSlab, 0.12f);
                for (float x = stone.Left + 1.0f; x < stone.Right - 0.5f; x += 1.0f)
                    pen.Box(x - 0.03f, stone.Top - 0.46f, x + 0.03f, stone.Top - 0.16f, under);
                const ImVec4 grass = Mix(kSlab, ManifoldTheme::Accent, on ? 0.9f : 0.5f);
                pen.Box(stone.Left, stone.Top - 0.18f, stone.Right, stone.Top, lamp ? grass : Mix(kSlab, ManifoldTheme::Text, 0.45f), 0.09f);
                if (!lamp)
                    continue;
                for (int blade = 0; blade < 7; ++blade)
                {
                    const float x = stone.Left + 0.3f + (stone.Right - stone.Left - 0.6f) * Scatter(i * 7 + blade);
                    const bool hangs = blade > 3;
                    pen.Tip(x - 0.09f, stone.Top - 0.1f, x + 0.03f, hangs ? stone.Top - 0.3f - 0.2f * Scatter(blade) : stone.Top + 0.16f, x + 0.09f, stone.Top - 0.1f, grass);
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

        void Door(const Pen& pen, unsigned lit, int lamps)
        {
            constexpr ImVec4 kWood(0.40f, 0.26f, 0.18f, 1.0f);
            constexpr ImVec4 kGrain(0.27f, 0.17f, 0.13f, 1.0f);
            constexpr ImVec4 kFrame(0.29f, 0.30f, 0.38f, 1.0f);
            const int count = std::popcount(lit & ((1u << lamps) - 1));
            const bool open = count == lamps;
            const auto arch = [&pen](float half, float top, const ImVec4& color) { pen.Box(kDoor - half, 0.0f, kDoor + half, top, color, half, ImDrawFlags_RoundCornersTop); };
            if (open)
            {
                Glow(pen, kDoor, 1.6f, 4.4f, 4.4f, WithAlpha(kLight, 0.34f));
                // The light falls out on the ground.
                pen.List->AddQuadFilled(pen.At(kDoor - kDoorHalf, 0.0f), pen.At(kDoor + kDoorHalf, 0.0f), pen.At(kDoor + kDoorHalf + 0.9f, -0.9f), pen.At(kDoor - kDoorHalf - 1.9f, -0.9f), ImGui::GetColorU32(WithAlpha(kLight, 0.3f)));
            }
            arch(kDoorHalf + 0.34f, 3.5f, kFrame);
            // The joints between the stones, and the one in the middle that holds them all.
            for (int i = 0; i < 6; ++i)
            {
                const float angle = kPi * (0.94f - 0.88f * (static_cast<float>(i) + 0.5f) / 5.0f);
                if (i < 5)
                    pen.Line(kDoor + 1.02f * std::cos(angle), 2.16f + 1.02f * std::sin(angle), kDoor + 1.33f * std::cos(angle), 2.16f + 1.33f * std::sin(angle), 0.05f, kInk);
                const float side = i % 2 == 0 ? -1.0f : 1.0f;
                const float y = 0.5f + 0.6f * static_cast<float>(i / 2);
                pen.Line(kDoor + side * 1.02f, y, kDoor + side * 1.33f, y, 0.05f, kInk);
            }
            pen.Tip(kDoor - 0.26f, 3.55f, kDoor + 0.26f, 3.55f, kDoor, 2.86f, Mix(kFrame, open ? ManifoldTheme::Accent : ManifoldTheme::Text, open ? 0.9f : 0.2f));
            arch(kDoorHalf, 3.0f, open ? kLight : kInk);
            if (open)
            {
                arch(kDoorHalf * 0.72f, 2.7f, Mix(kLight, ManifoldTheme::Text, 0.7f));
                // Stairs go on up inside.
                for (int i = 0; i < 4; ++i)
                {
                    const float half = 0.92f - 0.16f * static_cast<float>(i);
                    const float y = 0.24f * static_cast<float>(i);
                    pen.Box(kDoor - half, y, kDoor + half, y + 0.1f, WithAlpha(kWood, 0.55f - 0.12f * static_cast<float>(i)));
                }
                for (const float side : { -1.0f, 1.0f })
                {
                    pen.Box(kDoor + side * 1.1f - 0.24f, 0.0f, kDoor + side * 1.1f + 0.24f, 2.5f, kWood, 0.06f);
                    for (const float y : { 0.5f, 1.8f })
                        pen.Line(kDoor + side * 0.86f, y, kDoor + side * 1.34f, y, 0.1f, kGrain);
                }
                for (int i = 0; i < 7; ++i)
                {
                    const float age = Phase(0.16f, Scatter(i + 60));
                    pen.Star(kDoor + 2.6f * (Scatter(i + 70) - 0.5f) * (0.5f + age), 0.3f + 3.0f * age, 0.16f, WithAlpha(kLight, 0.9f * std::sin(age * kPi)));
                }
            }
            else
            {
                arch(kDoorHalf - 0.08f, 2.92f, kWood);
                for (const float x : { -0.46f, 0.0f, 0.46f })
                    pen.Line(kDoor + x, 0.0f, kDoor + x, 2.5f, 0.05f, kGrain);
                for (const float y : { 0.42f, 2.0f })
                    pen.Box(kDoor - 0.92f, y, kDoor + 0.92f, y + 0.2f, kGrain, 0.05f);
                pen.Text(kDoor, 0.86f, pen.Unit.y * 0.95f, kLight, ICON_FA_LOCK);
            }
            // One light in the arch for every lamp.
            for (int i = 0; i < lamps; ++i)
            {
                const float angle = kPi * (0.94f - 0.88f * static_cast<float>(i) / static_cast<float>(lamps - 1));
                const float x = kDoor + 1.17f * std::cos(angle);
                const float y = 2.16f + 1.17f * std::sin(angle);
                const bool on = (lit >> i & 1) != 0;
                if (on)
                    pen.Disc(x, y, 0.28f, WithAlpha(kLight, 0.25f));
                pen.Disc(x, y, on ? 0.15f : 0.11f, on ? kLight : kInk);
            }
            char text[16];
            std::snprintf(text, sizeof(text), "%d of %d", count, lamps);
            pen.Text(kDoor, 3.65f, TextHeight(pen), open ? kLight : ManifoldTheme::Text, open ? "open" : text);
        }

        // Prickles from one foot over the back to the other. At 1 they reach the edge of the place that must not be touched.
        void Prickles(const Pen& pen, float half, float top, float reach, int count, const ImVec4& color)
        {
            const float around = 2.0f * (half + top);
            const float heart = top * 0.45f;
            const auto at = [&](float along, float share) {
                const float way = std::clamp(along / static_cast<float>(count), 0.0f, 1.0f) * around;
                const ImVec2 edge = way < top ? ImVec2(-half, way) : way < top + 2.0f * half ? ImVec2(way - top - half, top) : ImVec2(half, around - way);
                return ImVec2(edge.x * share, heart + (edge.y - heart) * share);
            };
            for (int i = 0; i < count; ++i)
            {
                const float along = static_cast<float>(i);
                const ImVec2 foot = at(along - 0.1f, 0.6f);
                const ImVec2 tip = at(along + 0.3f + 0.4f * Swing(0.5f, along * 0.21f), reach);
                const ImVec2 other = at(along + 1.1f, 0.6f);
                pen.Tip(foot.x, foot.y, tip.x, tip.y, other.x, other.y, color);
            }
        }

        // In a bad mood, and prickly all around: it fills the place that must not be touched. One marches, the other sits on all of his step.
        void Watchman(const Pen& pen, const Guard& guard, const Post& post)
        {
            if (!Visible(guard.X, post.Floor))
                return;
            const bool sits = post.Half > 1.2f;
            const float half = post.Half;
            const float top = post.Height;
            const float step = std::sin(guard.X * 5.0f);
            const Pen body = pen.From(guard.X, post.Floor, guard.Speed < 0.0f ? -1.0f : 1.0f);
            const ImVec4 coat = sits ? Mix(ManifoldTheme::Breakpoint, ImVec4(0.55f, 0.15f, 0.50f, 1.0f), 0.3f) : ManifoldTheme::Breakpoint;
            const ImVec4 dark = Mix(coat, kInk, 0.5f);
            Prickles(body, half, top, 1.0f, sits ? 21 : 15, dark);
            Prickles(body, half, top, 0.86f, sits ? 16 : 11, Mix(coat, kInk, 0.22f));
            for (const float side : { -1.0f, 1.0f })
            {
                if (sits)
                {
                    // His feet hang over the edge.
                    const float swing = 0.1f * (Swing(0.45f, side * 0.2f) - 0.5f);
                    body.Box(side * 0.55f - 0.2f + swing, -0.32f, side * 0.55f + 0.24f + swing, 0.16f, dark, 0.16f);
                    continue;
                }
                const float lift = 0.14f * std::max(side * step, 0.0f);
                body.Box(side * 0.36f - 0.2f, lift, side * 0.36f + 0.28f, lift + 0.26f, Mix(coat, kInk, 0.3f), 0.12f);
            }
            const float breath = sits ? 0.05f * Swing(0.22f) : 0.05f * std::fabs(step);
            body.Box(-half + 0.26f, sits ? 0.1f : 0.18f, half - 0.26f, top - 0.3f + breath, coat, sits ? 0.6f : 0.52f);
            const ImVec4 pale = Mix(coat, ManifoldTheme::Text, 0.25f);
            body.Disc(sits ? 0.0f : 0.12f, 0.42f, half * 0.55f, pale, 0.27f);
            // The eyes: wide open on the march, half shut up there. He has seen it all.
            const float apart = sits ? 0.36f : 0.25f;
            const float middle = sits ? 0.0f : 0.14f;
            const float y = top * 0.58f;
            const float look = sits ? 0.16f * (Swing(0.09f) - 0.5f) : 0.07f;
            for (const float side : { -1.0f, 1.0f })
            {
                const float x = middle + side * apart;
                body.Disc(x, y, 0.23f, ManifoldTheme::Text);
                body.Disc(x + look, y - 0.04f, 0.11f, kInk);
                if (sits)
                    body.Box(x - 0.26f, y - 0.01f, x + 0.26f, y + 0.27f, coat, 0.06f);
                const float brow = sits ? 0.06f : 0.16f + 0.03f * Swing(1.1f);
                body.Line(x + side * 0.26f, y + brow + 0.14f, x - side * 0.2f, y + brow - 0.04f, 0.12f, kInk);
            }
            body.Bow(middle - 0.2f, 0.34f, middle, 0.5f, middle + 0.2f, 0.34f, 0.08f, kInk);
            body.Tip(middle + 0.04f, 0.4f, middle + 0.18f, 0.37f, middle + 0.13f, 0.54f, ManifoldTheme::Text);
        }

        // The dark that opens around you when everyone starts again. You are always in the light, and it never gets quite black: an angry shot brings it every second.
        void Curtain(const Pen& pen, float width, float x, float y, float age)
        {
            if (!(age >= 0.0f && age < kNoteOpens))
                return;
            const float share = age / kNoteOpens;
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
        const Fighter pip = cast && scene.Level == kOwl ? *cast->Others[kPip] : Fighter{};
        const bool lethal = scene.Angry || scene.Level == kOwl;
        list->PushClipRect(corner, end, true);
        const bool seen = cast && Visible(you.X, you.Y);
        const View view{ width, top, kGroundHeight, seen ? (0.5f - you.X / width) * 2.0f : 0.0f, scene, world, you };
        DrawBehind(pen, view);
        if (scene.Level == kDoorLevel)
        {
            Platforms(pen, scene.Done);
            Door(pen, scene.Done, kLamps);
        }
        else if (scene.Level == kOwl)
            Door(pen, scene.Done, kPip);
        else if (scene.Level == kHive)
            Combs(pen, width / 2.0f, top, scene.Done);
        if (cast)
        {
            for (int i = 0; scene.Level == kDoorLevel && i < kGuards; ++i)
                Watchman(pen, world.Guards[i], kPosts[i]);
            if (scene.Level == kOwl)
                Reading(pen, world.Owl, scene.Code);
            for (int i = 0; i < cast->Count; ++i)
            {
                const Fighter other = *cast->Others[i];
                if (scene.Level == kShells)
                    Target(pen, other, you.Shells <= 0);
                else if (scene.Level == kBoss)
                    King(pen, other, scene.Done != 0);
                else if (scene.Level == kHive)
                    Hider(pen, other, world.Swap);
                else if (scene.Level == kOwl && i == kPip)
                    Friend(pen, other, scene.Won);
                else
                    Opponent(pen, other, (scene.Done >> i & 1) != 0, scene.Angry, i == (scene.Level == kTwo ? 1 : 0));
            }
            You(pen, you, scene);
            DrawFront(pen, view);
            Shots(pen, world, you, pip, lethal);
            if (scene.Level != kDoorLevel && !scene.Won)
                Magazine(pen, top, you);
            if ((scene.Level == kTwo || (scene.Level == kOwl && !scene.Won)) && seen)
                Bar(pen, you.X, you.Y + 2.0f, scene.Level == kOwl ? "You" : "Health", you.Health, ManifoldTheme::Accent);
            if (scene.Level == kDoorLevel)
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
