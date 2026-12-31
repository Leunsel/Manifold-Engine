#include "Game/Field.h"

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

        // Draws in the units of the game: x to the right, y upwards from the ground.
        struct Pen
        {
            ImDrawList* List;
            ImVec2 Zero;
            float Unit;
            float Font;

            ImVec2 At(float x, float y) const { return ImVec2(Zero.x + x * Unit, Zero.y - y * Unit); }

            void Box(float left, float bottom, float right, float top, const ImVec4& color, float round = 0.0f) const
            {
                List->AddRectFilled(At(std::min(left, right), top), At(std::max(left, right), bottom), ImGui::GetColorU32(color), round * Unit);
            }

            void Disc(float x, float y, float radius, const ImVec4& color) const
            {
                List->AddCircleFilled(At(x, y), radius * Unit, ImGui::GetColorU32(color));
            }

            void Ring(float x, float y, float radius, float thick, const ImVec4& color) const
            {
                List->AddCircle(At(x, y), radius * Unit, ImGui::GetColorU32(color), 0, thick * Unit);
            }

            // The text with its middle at x and its lower edge at y.
            void Text(float x, float y, const ImVec4& color, const char* text) const
            {
                const ImVec2 size = ImGui::GetFont()->CalcTextSizeA(Font, 1.0e6f, 0.0f, text);
                const ImVec2 at = At(x, y);
                List->AddText(ImGui::GetFont(), Font, ImVec2(at.x - size.x / 2.0f, at.y - size.y), ImGui::GetColorU32(color), text);
            }
        };

        bool Visible(float x, float y)
        {
            return x > -10.0f && x < 60.0f && y > -10.0f && y < 60.0f;
        }

        float Share(int health)
        {
            return static_cast<float>(std::clamp(health, 0, kFull)) / kFull;
        }

        void Bar(const Pen& pen, float x, float y, const char* name, int health, const ImVec4& color)
        {
            char text[48];
            std::snprintf(text, sizeof(text), "%s %d", name, health);
            pen.Text(x, y + 0.3f, ManifoldTheme::Text, text);
            pen.Box(x - 1.2f, y, x + 1.2f, y + 0.22f, ManifoldTheme::Frame, 0.1f);
            if (health > 0)
                pen.Box(x - 1.2f, y, x - 1.2f + 2.4f * Share(health), y + 0.22f, color, 0.1f);
        }

        void Robot(const Pen& pen, const Fighter& who, const ImVec4& paint, bool armed)
        {
            if (!Visible(who.X, who.Y))
                return;
            const float x = who.X;
            const float y = who.Y;
            const float facing = who.Facing < 0.0f ? -1.0f : 1.0f;
            const ImVec4 color = who.Flash > 0.0f ? Mix(paint, ManifoldTheme::Text, 0.7f) : paint;
            const ImVec4 dark = Mix(color, ManifoldTheme::Page, 0.45f);
            if (armed)
                pen.Box(x + facing * 0.4f, y + 0.88f, x + facing * 1.35f, y + 1.12f, dark, 0.06f);
            for (const float side : { -0.33f, 0.33f })
            {
                pen.Disc(x + side, y + 0.27f, 0.27f, dark);
                pen.Disc(x + side, y + 0.27f, 0.1f, ManifoldTheme::Card);
            }
            pen.Box(x - kBodyHalf, y + 0.32f, x + kBodyHalf, y + 1.14f, color, 0.16f);
            pen.Box(x - 0.38f, y + 1.08f, x + 0.38f, y + kBodyHeight, color, 0.16f);
            pen.Box(x + facing * 0.02f, y + 1.24f, x + facing * 0.3f, y + 1.42f, ManifoldTheme::Card, 0.06f);
        }

        void Target(const Pen& pen, const Fighter& target)
        {
            if (!Visible(target.X, target.Y))
                return;
            const float x = target.X;
            const float y = target.Y;
            const float middle = y + 1.0f;
            const bool hit = target.Flash > 0.0f;
            pen.Box(x - 0.12f, y, x + 0.12f, middle, ManifoldTheme::Muted);
            pen.Box(x - 0.7f, y, x + 0.7f, y + 0.18f, ManifoldTheme::Muted, 0.06f);
            pen.Disc(x, middle, 0.7f, ManifoldTheme::Error);
            pen.Disc(x, middle, 0.48f, ManifoldTheme::Text);
            pen.Disc(x, middle, 0.25f, ManifoldTheme::Error);
            const ImVec4 shield = hit ? ManifoldTheme::Text : ManifoldTheme::AddressText;
            pen.Disc(x, middle, 0.95f, WithAlpha(shield, 0.04f + 0.14f * Share(target.Health)));
            pen.Ring(x, middle, 0.95f, 0.03f + 0.12f * Share(target.Health), WithAlpha(shield, 0.9f));
            Bar(pen, x, y + 2.3f, "Shield", target.Health, ManifoldTheme::AddressText);
        }

        void Magazine(const Pen& pen, float top, const Fighter& you)
        {
            char text[48];
            const bool loading = you.Shells <= 0;
            std::snprintf(text, sizeof(text), loading ? "Loading..." : "Shells %d", you.Shells);
            const float line = pen.Font / pen.Unit;
            pen.List->AddText(ImGui::GetFont(), pen.Font, pen.At(0.6f, top - 0.5f), ImGui::GetColorU32(loading ? ManifoldTheme::Warning : ManifoldTheme::Text), text);
            const float y = top - 0.8f - line;
            for (int i = 0; i < kMagazine; ++i)
                pen.Box(0.6f + 0.4f * i, y - 0.8f, 0.85f + 0.4f * i, y, i < you.Shells ? ManifoldTheme::Accent : ManifoldTheme::Frame, 0.1f);
            if (loading)
                pen.Box(0.6f, y - 1.1f, 0.6f + 1.85f * std::clamp((kPause - you.Wait) / (kPause + kReload), 0.0f, 1.0f), y - 0.95f, ManifoldTheme::Warning);
        }

        void Shots(const Pen& pen, const World& world, bool angry)
        {
            for (const Shot& shot : world.Shots)
            {
                if (shot.Side == 0 || !Visible(shot.X, shot.Y))
                    continue;
                if (shot.Side == kYou)
                {
                    const float back = shot.Speed < 0.0f ? 0.7f : -0.7f;
                    pen.Box(shot.X + back, shot.Y - 0.05f, shot.X, shot.Y + 0.05f, WithAlpha(ManifoldTheme::Accent, 0.4f));
                    pen.Disc(shot.X, shot.Y, 0.16f, ManifoldTheme::Accent);
                    continue;
                }
                const ImVec4& color = angry ? ManifoldTheme::Error : ManifoldTheme::Warning;
                pen.Disc(shot.X, shot.Y, angry ? 0.6f : 0.26f, WithAlpha(color, 0.25f));
                pen.Disc(shot.X, shot.Y, angry ? 0.34f : 0.14f, color);
            }
        }

        void Opponent(const Pen& pen, const Fighter& other, bool fell, bool angry)
        {
            Robot(pen, other, fell ? ManifoldTheme::Muted : angry ? ManifoldTheme::Error : ManifoldTheme::Warning, !fell);
            if (!Visible(other.X, other.Y))
                return;
            if (fell)
                return pen.Text(other.X, other.Y + 1.9f, ManifoldTheme::Muted, "down");
            Bar(pen, other.X, other.Y + 2.0f, "Health", other.Health, ManifoldTheme::Warning);
            if (angry)
            {
                const float beat = 0.5f + 0.5f * std::sin(static_cast<float>(ImGui::GetTime()) * 12.0f);
                pen.Ring(other.X, other.Y + 0.8f, 1.0f + 0.1f * beat, 0.07f, WithAlpha(ManifoldTheme::Error, 0.35f + 0.4f * beat));
                pen.Text(other.X, other.Y + 3.2f, ManifoldTheme::Error, "angry!");
            }
        }

        void Platforms(const Pen& pen, unsigned lit)
        {
            for (int i = 1; i < kStoneCount; ++i)
            {
                const Stone& stone = kStones[i];
                const bool lamp = i <= kLamps;
                const bool on = lamp && (lit >> (i - 1) & 1) != 0;
                pen.Box(stone.Left, stone.Top - 0.55f, stone.Right, stone.Top, ManifoldTheme::Button, 0.15f);
                pen.Box(stone.Left + 0.1f, stone.Top - 0.12f, stone.Right - 0.1f, stone.Top, on ? ManifoldTheme::Accent : ManifoldTheme::Muted, 0.06f);
                if (!lamp)
                    continue;
                const float middle = (stone.Left + stone.Right) / 2.0f;
                const float y = stone.Top - 1.05f;
                if (on)
                    pen.Disc(middle, y, 0.85f, WithAlpha(ManifoldTheme::Accent, 0.18f));
                pen.Disc(middle, y, 0.5f, on ? ManifoldTheme::Accent : ManifoldTheme::Frame);
                pen.Ring(middle, y, 0.5f, 0.06f, on ? ManifoldTheme::Accent : ManifoldTheme::Muted);
                const char number[] = { static_cast<char>('0' + i), '\0' };
                pen.Text(middle, y - pen.Font / pen.Unit / 2.0f, on ? ManifoldTheme::Page : ManifoldTheme::Label, number);
            }
        }

        void Door(const Pen& pen, unsigned lit)
        {
            int count = 0;
            for (int i = 0; i < kLamps; ++i)
                count += lit >> i & 1;
            const bool open = count == kLamps;
            pen.Box(kDoor - kDoorHalf - 0.25f, 0.0f, kDoor + kDoorHalf + 0.25f, 3.3f, open ? ManifoldTheme::Accent : ManifoldTheme::Muted, 0.3f);
            pen.Box(kDoor - kDoorHalf, 0.0f, kDoor + kDoorHalf, 3.0f, open ? Mix(ManifoldTheme::Page, ManifoldTheme::Accent, 0.25f) : ManifoldTheme::Button, 0.2f);
            char text[16];
            std::snprintf(text, sizeof(text), "%d of %d", count, kLamps);
            pen.Text(kDoor, 3.5f, open ? ManifoldTheme::Accent : ManifoldTheme::Label, open ? "open" : text);
            if (!open)
                pen.Disc(kDoor + 0.65f, 1.4f, 0.14f, ManifoldTheme::Muted);
        }

        void Watchman(const Pen& pen, const Guard& guard, const Post& post)
        {
            if (!Visible(guard.X, post.Floor))
                return;
            const float left = guard.X - post.Half;
            const float right = guard.X + post.Half;
            const float top = post.Floor + post.Height;
            const int spikes = static_cast<int>(post.Half * 4.0f);
            for (int i = 0; i < spikes; ++i)
            {
                const float width = (right - left) / static_cast<float>(spikes);
                const float x = left + width * static_cast<float>(i);
                pen.List->AddTriangleFilled(pen.At(x, top - 0.4f), pen.At(x + width / 2.0f, top), pen.At(x + width, top - 0.4f), ImGui::GetColorU32(ManifoldTheme::Error));
            }
            pen.Box(left, post.Floor + 0.1f, right, top - 0.38f, ManifoldTheme::Error, 0.15f);
            const float look = guard.Speed < 0.0f ? -0.12f : 0.12f;
            for (const float side : { -0.3f, 0.3f })
            {
                pen.Disc(guard.X + side, post.Floor + 0.62f, 0.2f, ManifoldTheme::Text);
                pen.Disc(guard.X + side + look, post.Floor + 0.62f, 0.1f, ManifoldTheme::Page);
            }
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

        ImDrawList* list = ImGui::GetWindowDrawList();
        const float top = tall - kGroundHeight;
        const Pen pen{ list, ImVec2(corner.x, end.y - kGroundHeight * unit), unit, std::clamp(unit * 0.7f, ImGui::GetFontSize() * 0.6f, ImGui::GetFontSize()) };
        list->PushClipRect(corner, end, true);
        pen.Box(0.0f, -kGroundHeight, width, top, ManifoldTheme::Card);
        for (float y = 1.0f; y < top; y += 1.5f)
        {
            for (float x = 0.75f; x < width; x += 1.5f)
                pen.Disc(x, y, 0.035f, WithAlpha(ManifoldTheme::Text, 0.10f));
        }
        pen.Box(0.0f, -kGroundHeight, width, 0.0f, ManifoldTheme::Frame);
        pen.Box(0.0f, -0.08f, width, 0.0f, ManifoldTheme::Muted);
        if (scene.Level == 3)
        {
            Platforms(pen, scene.Done);
            Door(pen, scene.Done);
        }
        if (cast)
        {
            const World& world = *cast->Field;
            const Fighter& you = *cast->You;
            for (int i = 0; scene.Level == 3 && i < kGuards; ++i)
                Watchman(pen, world.Guards[i], kPosts[i]);
            if (scene.Level == 1)
                Target(pen, *cast->Others[0]);
            for (int i = 0; scene.Level == 2 && i < cast->Count; ++i)
                Opponent(pen, *cast->Others[i], (scene.Done >> i & 1) != 0, scene.Angry);
            Robot(pen, you, ManifoldTheme::Accent, scene.Level < 3);
            Shots(pen, world, scene.Angry);
            if (scene.Level < 3)
                Magazine(pen, top, you);
            if (scene.Level == 2 && Visible(you.X, you.Y))
                Bar(pen, you.X, you.Y + 2.0f, "Health", you.Health, ManifoldTheme::Accent);
            if (scene.Level == 3)
            {
                char text[160];
                std::snprintf(text, sizeof(text), "x %.2f    y %.2f    Health %d", you.X, you.Y, you.Health);
                list->AddText(ImGui::GetFont(), pen.Font, pen.At(0.6f, top - 0.5f), ImGui::GetColorU32(ManifoldTheme::Text), text);
            }
        }
        if (scene.Note)
            pen.Text(width / 2.0f, top - 0.5f - pen.Font / unit, ManifoldTheme::Warning, scene.Note);
        list->PopClipRect();
        list->AddRect(corner, end, ImGui::GetColorU32(ManifoldTheme::Border));
        return shoots;
    }
}
