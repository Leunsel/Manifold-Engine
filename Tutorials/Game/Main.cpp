#include "Common/Ledger.h"
#include "Common/Shell.h"
#include "Game/Field.h"
#include "Game/World.h"
#include "UI/Theme.h"

#include "imgui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>

#include <windows.h>

namespace Tutorial
{
    namespace
    {
        // The places of the ledger. Level 2 adds who fell (1 left, 2 right), level 3 one bit for every lamp.
        constexpr std::uint32_t kText1 = 0;
        constexpr std::uint32_t kPlay1 = 1;
        constexpr std::uint32_t kText2 = 2;
        constexpr std::uint32_t kPlay2 = 3;
        constexpr std::uint32_t kText3 = kPlay2 + 3;
        constexpr std::uint32_t kPlay3 = 7;
        constexpr std::uint32_t kAllLamps = (1u << kLamps) - 1;
        constexpr std::uint32_t kEnd = kPlay3 + kAllLamps + 1;

        constexpr int kLeft = 1;
        constexpr int kRight = 2;
        constexpr int kLeap = 4;
        constexpr int kShoot = 8;

        constexpr float kShotSpeed = 24.0f;
        constexpr float kOthersPause = 1.0f;
        constexpr int kOthersShot = 2;
        constexpr float kStrange = 1000.0f;

        enum Note
        {
            kNoNote,
            kShotDown,
            kCaught,
            kTooStrange
        };

        int LevelOf(std::uint32_t place)
        {
            if (place == kPlay1)
                return 1;
            if (place >= kPlay2 && place < kText3)
                return 2;
            return place >= kPlay3 && place < kEnd ? 3 : 0;
        }

        // The level a text leads to, 4 for the last page.
        int TextOf(std::uint32_t place)
        {
            if (place == kText1)
                return 1;
            if (place == kText2)
                return 2;
            return place == kText3 ? 3 : 4;
        }

        unsigned DoneOf(std::uint32_t place)
        {
            const int level = LevelOf(place);
            return level == 2 ? place - kPlay2 : level == 3 ? place - kPlay3 : 0;
        }

        // The highest stone between the two heights, -1 for none.
        int StoneBetween(int level, float x, float from, float to)
        {
            constexpr float kNear = 0.001f;
            int found = -1;
            for (int i = 0; i < (level == 3 ? kStoneCount : 1); ++i)
            {
                const Stone& stone = kStones[i];
                if (x >= stone.Left && x <= stone.Right && from >= stone.Top - kNear && to <= stone.Top && (found < 0 || stone.Top > kStones[found].Top))
                    found = i;
            }
            return found;
        }

        // Also false for a NaN.
        bool Sane(const Fighter& fighter)
        {
            return std::fabs(fighter.X) < kStrange && fighter.Y > -3.0f && fighter.Y < kStrange && std::fabs(fighter.SpeedX) < kStrange && std::fabs(fighter.SpeedY) < kStrange &&
                std::fabs(fighter.Wait) < kStrange;
        }

        class Game final : public Program
        {
        public:
            void Update(double seconds) override
            {
                constexpr double kMost = 60.0;
                const auto place = m_ledger.Place();
                m_whole = place.has_value();
                if (!place)
                    return;
                m_rest = (m_rest > 0.0 && m_rest < kStep ? m_rest : 0.0) + (seconds > 0.0 ? std::min(seconds, kMost) : 0.0);
                const int steps = static_cast<int>(m_rest / kStep);
                m_rest -= steps * static_cast<double>(kStep);
                std::uint32_t at = *place;
                for (int i = 0; i < steps && LevelOf(at) != 0; ++i)
                    at = Step(at);
                m_page = at;
                // ∑ Nothing reads the keys while the window is minimized, and time goes on there.
                m_window = 0;
            }

            void Draw() override;
            std::string Command(std::string_view line) override;

        private:
            std::optional<Cast> Look(int level) const
            {
                World* world = m_arena.Check(m_world);
                if (!world || world->Level != level)
                    return std::nullopt;
                Cast cast{ world, m_arena.Check(world->You), {}, CountOf(level) };
                bool whole = cast.You && Sane(*cast.You);
                for (int i = 0; i < cast.Count; ++i)
                {
                    cast.Others[i] = m_arena.Check(world->Others[i]);
                    whole = whole && cast.Others[i] && Sane(*cast.Others[i]);
                }
                return whole ? std::optional<Cast>(cast) : std::nullopt;
            }

            static void Arrange(const Cast& cast, int level)
            {
                const auto place = [](Fighter& fighter, int side, float x, float facing) {
                    fighter = { .X = x, .Health = kFull, .Shells = side == kYou ? kMagazine : 0, .Side = side, .Facing = facing, .Walk = 8.0f, .Jump = kJump, .Gravity = kGravity };
                };
                *cast.Field = { .Level = level };
                place(*cast.You, kYou, level == 2 ? 12.0f : 3.0f, 1.0f);
                for (int i = 0; i < cast.Count; ++i)
                    place(*cast.Others[i], kThem, level == 2 && i == 0 ? 2.5f : 21.5f, level == 2 && i == 0 ? 1.0f : -1.0f);
                for (int i = 0; i < kGuards; ++i)
                    cast.Field->Guards[i] = { kPosts[i].Right, i == 0 ? 4.0f : 0.8f };
            }

            static int CountOf(int level) { return level == 3 ? 0 : level; }

            // Everyone at the start again and at new addresses.
            // ∑ The opponents of level 2 come back. The lamps of level 3 stay lit: walking the easy way once more teaches nothing.
            std::uint32_t Restart(std::uint32_t at, Note note)
            {
                const int level = LevelOf(at);
                if (!m_arena.Open())
                    return at;
                const Cast cast{ m_arena.Place<World>(), m_arena.Place<Fighter>(), { m_arena.Place<Fighter>(), m_arena.Place<Fighter>() }, CountOf(level) };
                Arrange(cast, level);
                cast.Field->You = cast.You;
                for (int i = 0; i < cast.Count; ++i)
                    cast.Field->Others[i] = cast.Others[i];
                m_world = cast.Field;
                m_note = note;
                m_noteTime = 4.0f;
                return level == 2 && at != kPlay2 && m_ledger.Move(at, kPlay2) ? kPlay2 : at;
            }

            std::uint32_t Step(std::uint32_t at)
            {
                const int level = LevelOf(at);
                const int keys = m_window | m_held | m_once;
                m_once = 0;
                m_noteTime = m_noteTime > 0.0f ? m_noteTime - kStep : 0.0f;
                const auto cast = Look(level);
                if (!cast)
                    return Restart(at, m_arena.Check(m_world) && m_world->Level == level ? kTooStrange : kNoNote);
                Fighter& you = *cast->You;
                if (you.Health <= 0)
                    return Restart(at, level == 3 ? kCaught : kShotDown);

                const float before = you.Y;
                const float direction = static_cast<float>(((keys & kRight) != 0) - ((keys & kLeft) != 0));
                Task<Walk>::Call(you, direction, FieldWidth(level));
                if (direction != 0.0f)
                    Task<Turn>::Call(you, direction);
                if ((keys & kLeap) && StoneBetween(level, you.X, before, before) >= 0)
                    Task<Jump>::Call(you);
                Task<Fall>::Call(you);
                const int stone = StoneBetween(level, you.X, before, you.Y);
                if (stone >= 0)
                    Task<Land>::Call(you, kStones[stone].Top);
                return level == 3 ? Climb(at, *cast, stone) : Fight(at, *cast, keys);
            }

            bool Angry(std::uint32_t at, const Cast& cast) const
            {
                return LevelOf(at) == 2 && (at != kPlay2 || cast.Others[0]->Health < kFull / 2 || cast.Others[1]->Health < kFull / 2);
            }

            static void Shoot(World& world, const Fighter& fighter, int side)
            {
                for (Shot& shot : world.Shots)
                {
                    if (shot.Side == 0)
                    {
                        const float facing = fighter.Facing < 0.0f ? -1.0f : 1.0f;
                        shot = { fighter.X + facing * 1.4f, fighter.Y + 1.0f, facing * kShotSpeed, side };
                        return;
                    }
                }
            }

            std::uint32_t Fight(std::uint32_t at, const Cast& cast, int keys)
            {
                World& world = *cast.Field;
                Fighter& you = *cast.You;
                // ∑ A shot flies nearly as long as your pause lasts. So a magazine without end and no pause alone do not bring both
                //   opponents down in the second between two of their shots. Who changes one thing more, for example puts both at one place, does.
                const bool flies = LevelOf(at) == 2 && std::any_of(std::begin(world.Shots), std::end(world.Shots), [](const Shot& shot) { return shot.Side == kYou; });
                Task<Cool>::Call(you);
                if (you.Shells <= 0)
                {
                    if (you.Wait <= -kReload)
                    {
                        Task<Load>::Call(you);
                        if (LevelOf(at) == 1)
                            Task<Repair>::Call(*cast.Others[0]);
                    }
                }
                else if (you.Wait <= 0.0f && !flies && (keys & kShoot))
                {
                    Task<Fire>::Call(you);
                    Shoot(world, you, kYou);
                    world.Alarm = 1;
                }
                for (int i = 0; i < cast.Count; ++i)
                {
                    Fighter& other = *cast.Others[i];
                    Task<Cool>::Call(other);
                    if (LevelOf(at) == 2 && !(DoneOf(at) >> i & 1) && world.Alarm != 0 && other.Wait <= 0.0f)
                    {
                        Task<Rest>::Call(other, kOthersPause);
                        Shoot(world, other, kThem);
                    }
                }
                for (Shot& shot : world.Shots)
                {
                    if (shot.Side == kYou)
                        at = FlyYours(at, cast, shot);
                    else if (shot.Side != 0)
                        FlyTheirs(at, cast, shot);
                    if (LevelOf(at) == 0)
                        return at;
                    if (you.Health <= 0)
                        return Restart(at, kShotDown);
                }
                return at;
            }

            std::uint32_t FlyYours(std::uint32_t at, const Cast& cast, Shot& shot)
            {
                shot.X += shot.Speed * kStep;
                if (!(shot.X > 0.0f && shot.X < FieldWidth(cast.Field->Level)))
                    shot.Side = 0;
                for (int i = 0; i < cast.Count && shot.Side != 0; ++i)
                {
                    Fighter& other = *cast.Others[i];
                    if ((DoneOf(at) >> i & 1) || !(std::fabs(shot.X - other.X) < 1.0f && shot.Y >= other.Y && shot.Y <= other.Y + kBodyHeight))
                        continue;
                    shot.Side = 0;
                    Task<Damage>::Call(other, kShot);
                    if (other.Health <= 0 && m_ledger.Move(at, at + (1u << i)))
                        at += 1u << i;
                }
                return at;
            }

            // Their shots follow you.
            void FlyTheirs(std::uint32_t at, const Cast& cast, Shot& shot) const
            {
                Fighter& you = *cast.You;
                const float x = you.X - shot.X;
                const float y = you.Y + kBodyHeight / 2.0f - shot.Y;
                const float away = std::sqrt(x * x + y * y);
                const float reach = kShotSpeed * kStep;
                if (away > reach + kBodyHalf)
                {
                    shot.X += x / away * reach;
                    shot.Y += y / away * reach;
                    return;
                }
                shot.Side = 0;
                // ∑ All of your health at once, however much that is: a value that is written back ten times a second comes too late.
                Task<Damage>::Call(you, Angry(at, cast) ? you.Health : kOthersShot);
            }

            std::uint32_t Climb(std::uint32_t at, const Cast& cast, int stone)
            {
                Fighter& you = *cast.You;
                for (int i = 0; i < kGuards; ++i)
                {
                    const Post& post = kPosts[i];
                    Guard& guard = cast.Field->Guards[i];
                    Task<Patrol>::Call(guard, post.Left, post.Right);
                    if (std::fabs(you.X - guard.X) < post.Half + kBodyHalf && you.Y < post.Floor + post.Height && you.Y + kBodyHeight > post.Floor)
                        Task<Caught>::Call(you);
                }
                if (you.Health <= 0)
                    return Restart(at, kCaught);
                const std::uint32_t lit = stone >= 1 && stone <= kLamps ? kPlay3 + (DoneOf(at) | 1u << (stone - 1)) : at;
                if (lit != at && m_ledger.Move(at, lit))
                    at = lit;
                if (stone == 0 && DoneOf(at) == kAllLamps && std::fabs(you.X - kDoor) < kDoorHalf && m_ledger.Move(at, kEnd))
                    at = kEnd;
                return at;
            }

            bool Next()
            {
                const auto place = m_ledger.Place();
                if (!place || *place == kEnd || LevelOf(*place) != 0 || !m_ledger.Move(*place, *place + 1))
                    return false;
                Restart(*place + 1, kNoNote);
                return true;
            }

            bool Again()
            {
                const auto place = m_ledger.Place();
                if (!place || LevelOf(*place) == 0)
                    return false;
                Restart(*place, kNoNote);
                return true;
            }

            static void ShowPreview(int level, bool won);
            void ShowText();
            void ShowLevel();
            std::string State() const;

            Ledger m_ledger{ kEnd + 1 };
            Arena m_arena;
            World* m_world = nullptr;
            double m_rest = 0.0;
            // The keys: down in the window, held by a command, pressed by a command for one step.
            int m_window = 0;
            int m_held = 0;
            int m_once = 0;
            bool m_released = false;
            // For the picture only.
            std::uint32_t m_page = 0;
            bool m_whole = true;
            int m_note = kNoNote;
            float m_noteTime = 0.0f;
        };

        struct LevelText
        {
            const char* Title;
            const char* Story;
            const char* Goal;
            const char* Keys;
            const char* Hint[5];
        };

        constexpr LevelText kTexts[] = {
            { "Level 1: Out of Shells",
                "Your cannon has a magazine of 5 shells. Every hit takes 15 from the shield of the target, and the shield starts at 100. While you load new shells, the target repairs its shield.",
                "Shoot until nothing is left of the shield.",
                "Space or a click into the picture shoots. A and D or the arrow keys walk, W or Up jumps. R starts the level again.",
                { "The number of your shells is a value of 4 bytes. Type it into the value field of Manifold Engine and press First Scan. Shoot once, type the new number and press Next Scan. Go on until one address is left.",
                    "Double-click the address to put it into the address list. The box in front of it freezes the value, and the magazine does not get empty any more.",
                    "The code is another way: right-click the address, choose Find Out What Writes to This Address and shoot. Right-click the instruction in the new window, choose Show in the Disassembler, right-click it there and choose Replace with Code That Does Nothing.",
                    "The shield is a value too." } },
            { "Level 2: Two Against One",
                "You stand between two opponents, and their shots always find you. A hit takes 2 from your health. As soon as one of them has less than half of its health left, both get angry: from then on a single hit takes all the health you have. They do not shoot before you do. Only one of your shots can be in the air.",
                "Shoot both of them down while you live.",
                "Space or a click into the picture shoots, to the side you look at. A and D or the arrow keys turn you and walk, W or Up jumps. R starts the level again.",
                { "To freeze your health is not enough here. An angry hit takes all of it at once, and you are down before the old value is written back.",
                    "Scan for your health before you shoot, and scan again after every hit; Process > Pause Process gives you time for that. Then right-click the address and choose Find Out What Writes to This Address. One instruction takes the health away, and it is the same one for you and for them. When it does nothing, your shots do no harm either.",
                    "So the code has to look at who is hit. Everyone has the same structure in memory, and one number in it says who is who: 1 for you, 2 for them. Find Out What Addresses This Instruction Accesses lists everyone who was hit; Tools > Structure Dissect shows two of these addresses side by side.",
                    "Right-click the instruction in the disassembler and choose Create Script > Code injection. In the script, compare that number and jump over the instruction when it is you.",
                    "After a defeat everyone lies at a new address. The code stays where it is." } },
            { "Level 3: The Locked Door",
                "The door opens when all six lamps are lit. A lamp lights up when you stand on its platform, and it stays lit. The guards end your try when they touch you. Platform 6 is too high for a jump, and on the only step below it stands a guard who leaves no room for you.",
                "Light all six lamps and walk to the open door.",
                "A and D or the arrow keys walk. Space, W or Up jumps. R brings you back to the start.",
                { "The picture shows your place: x to the right and y upwards. Both are values of the type Float. Scan for x, walk a little and scan for the new number. y comes 4 bytes after x.",
                    "Write another place into them: x 32 and y 13 are in the air above platform 6.",
                    "Tools > Structure Dissect at the address of x shows what else belongs to you. Some of these numbers never change: how fast you walk, how strong you jump and how heavy you are.",
                    "Or look at the guards: find out what writes to your health when one of them touches you.",
                    "The speedhack, below the scan options, makes the guard on the ground slow. It does not make you jump higher." } }
        };

        const char* NoteText(int note)
        {
            switch (note)
            {
            case kShotDown: return "You were shot down. Everyone starts again, at new addresses.";
            case kCaught: return "A guard caught you. You start again, the lamps stay lit.";
            case kTooStrange: return "Nobody can play with these values. You start again.";
            default: return nullptr;
            }
        }

        void Wrapped(const ImVec4& color, const char* text)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, color);
            ImGui::TextWrapped("%s", text);
            ImGui::PopStyleColor();
        }

        void Title(const char* text)
        {
            ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.5f);
            Wrapped(ManifoldTheme::Text, text);
            ImGui::PopFont();
        }

        void Labelled(const char* label, const char* text)
        {
            const float left = ImGui::GetCursorPosX() + ImGui::GetFontSize() * 3.2f;
            ImGui::TextColored(ManifoldTheme::Accent, "%s", label);
            ImGui::SameLine(left);
            Wrapped(ManifoldTheme::Text, text);
        }

        void ShowHint(int level)
        {
            ImGui::PushID(level);
            if (ImGui::CollapsingHeader("Hint"))
            {
                ImGui::Indent();
                for (const char* line : kTexts[level - 1].Hint)
                {
                    if (line)
                        Wrapped(ManifoldTheme::Label, line);
                }
                ImGui::Unindent();
            }
            ImGui::PopID();
        }

        void Game::ShowPreview(int level, bool won)
        {
            const float room = ImGui::GetWindowPos().y + ImGui::GetWindowHeight() - ImGui::GetCursorScreenPos().y - ImGui::GetFontSize();
            if (room < ImGui::GetFontSize() * 9.0f)
                return;
            World world{};
            Fighter crew[3]{};
            const Cast cast{ &world, &crew[0], { &crew[1], &crew[2] }, CountOf(level) };
            Arrange(cast, level);
            if (won)
                crew[0].X = kDoor;
            DrawField(&cast, { level, won ? kAllLamps : 0 }, room);
        }

        void Game::ShowText()
        {
            const int level = TextOf(m_page);
            const float width = std::min(ImGui::GetContentRegionAvail().x, ImGui::GetFontSize() * 44.0f);
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (ImGui::GetContentRegionAvail().x - width) / 2.0f);
            ImGui::BeginChild("##text", ImVec2(width, 0.0f), ImGuiChildFlags_NavFlattened);
            ImGui::PushStyleVarY(ImGuiStyleVar_ItemSpacing, ImGui::GetFontSize() * 0.7f);
            if (level == 1)
            {
                Title("A Game to Cheat In");
                ImGui::TextWrapped("%s", "Three small levels, and playing well wins none of them. Open this program in Manifold Engine (Process > Open Process) and change the game until you can win.");
                ImGui::TextWrapped("%s", "The whole game world is yours: every value, every pointer and the code that works with them. The tutorial only looks at what happens in the game. A level is won when you really do there what the goal says.");
            }
            else if (level < 4)
                Wrapped(ManifoldTheme::Success, ("Level " + std::to_string(level - 1) + " is won.").c_str());
            if (level == 4)
            {
                Title("All Three Levels Are Won");
                ImGui::TextWrapped("%s", "You found values and froze them, changed what the code does, told friend from foe in a structure and moved yourself through a world that was built to stop you. Other programs are bigger, but the work is the same.");
                ImGui::TextWrapped("%s", "Every level has more than one way through. Start the tutorial again and try another one: win level 1 with the code instead of a frozen value, or level 3 without writing your place.");
                ImGui::TextWrapped("%s", "A script in the address list keeps a change you want to use again. File > Save writes it to a table.");
            }
            else
            {
                const LevelText& text = kTexts[level - 1];
                Title(text.Title);
                ImGui::TextWrapped("%s", text.Story);
                Labelled("Goal", text.Goal);
                Labelled("Keys", text.Keys);
                ShowHint(level);
                ImGui::PushStyleColor(ImGuiCol_Button, ManifoldTheme::WithAlpha(ManifoldTheme::Accent, 0.30f));
                if (ImGui::Button("Play", ImVec2(ImGui::GetFontSize() * 8.0f, 0.0f)))
                    Next();
                ImGui::PopStyleColor();
            }
            ShowPreview(std::min(level, 3), level == 4);
            ImGui::PopStyleVar();
            ImGui::EndChild();
        }

        void Game::ShowLevel()
        {
            const int level = LevelOf(m_page);
            const LevelText& text = kTexts[level - 1];
            Title(text.Title);
            const auto cast = Look(level);
            const Scene scene{ level, DoneOf(m_page), cast && Angry(m_page, *cast), m_noteTime > 0.0f ? NoteText(m_note) : nullptr };
            const float line = ImGui::GetTextLineHeightWithSpacing();
            const float height = std::max(ImGui::GetContentRegionAvail().y - line * 6.5f, line * 9.0f);
            const bool click = DrawField(cast ? &*cast : nullptr, scene, height);
            Labelled("Goal", text.Goal);
            Labelled("Keys", text.Keys);
            if (ImGui::Button("Start Again (R)") || ImGui::IsKeyPressed(ImGuiKey_R, false))
                Again();
            ShowHint(level);

            const auto down = [](ImGuiKey a, ImGuiKey b) { return ImGui::IsKeyDown(a) || ImGui::IsKeyDown(b); };
            const int keys = (down(ImGuiKey_A, ImGuiKey_LeftArrow) ? kLeft : 0) | (down(ImGuiKey_D, ImGuiKey_RightArrow) ? kRight : 0) | (down(ImGuiKey_W, ImGuiKey_UpArrow) ? kLeap : 0) |
                (click ? kShoot : 0) | (ImGui::IsKeyDown(ImGuiKey_Space) ? (level == 3 ? kLeap : kShoot) : 0);
            // The key that pressed Play does not shoot.
            m_released = m_released || keys == 0;
            m_window = m_released ? keys : 0;
        }

        void Game::Draw()
        {
            // The keyboard walks through the buttons of a text, in a level it belongs to the game.
            const bool plays = LevelOf(m_page) != 0;
            ImGuiConfigFlags& flags = ImGui::GetIO().ConfigFlags;
            flags = plays ? flags & ~ImGuiConfigFlags_NavEnableKeyboard : flags | ImGuiConfigFlags_NavEnableKeyboard;
            m_window = 0;
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4());
            ImGui::BeginChild("##page", ImVec2(), ImGuiChildFlags_NavFlattened);
            if (!m_whole)
                Wrapped(ManifoldTheme::Warning, "The tutorial's own code or records were changed. Undo your change to go on, or start the tutorial again.");
            if (plays)
                ShowLevel();
            else
            {
                m_released = false;
                ShowText();
            }
            ImGui::EndChild();
            ImGui::PopStyleColor();
        }

        // What the picture shows, as one line.
        std::string Game::State() const
        {
            const auto place = m_ledger.Place();
            const int level = place ? LevelOf(*place) : 0;
            if (!place)
                return "changed";
            if (level == 0)
                return *place == kEnd ? "end" : "text " + std::to_string(TextOf(*place));
            const auto cast = Look(level);
            if (!cast)
                return "nobody";
            const Fighter& you = *cast->You;
            char text[400];
            int length = std::snprintf(text, sizeof(text), "level=%d x=%.2f y=%.2f health=%d", level, you.X, you.Y, you.Health);
            if (level == 1)
                std::snprintf(text + length, sizeof(text) - length, " shells=%d shield=%d", you.Shells, cast->Others[0]->Health);
            else if (level == 2)
                std::snprintf(text + length, sizeof(text) - length, " shells=%d left=%d right=%d angry=%d", you.Shells, cast->Others[0]->Health, cast->Others[1]->Health, Angry(*place, *cast));
            else
                std::snprintf(text + length, sizeof(text) - length, " lamps=%u guard=%.2f", DoneOf(*place), cast->Field->Guards[0].X);
            return text;
        }

        std::string Game::Command(std::string_view line)
        {
            struct Key
            {
                std::string_view Name;
                int Bit;
            };
            constexpr Key kKeys[] = { { "left", kLeft }, { "right", kRight }, { "jump", kLeap }, { "shoot", kShoot } };
            constexpr std::string_view kHold = "hold ";
            constexpr std::string_view kRelease = "release ";
            for (const Key& key : kKeys)
            {
                if (line == key.Name)
                    m_once |= key.Bit;
                else if (line.substr(0, kHold.size()) == kHold && line.substr(kHold.size()) == key.Name)
                    m_held |= key.Bit;
                else if (line.substr(0, kRelease.size()) == kRelease && line.substr(kRelease.size()) == key.Name)
                    m_held &= ~key.Bit;
                else
                    continue;
                return "ok";
            }
            // "start" is the first page's Play in both tutorials, the test of the ledger says it to both.
            if (line == "next" || line == "start")
                return Next() ? "ok" : "refused";
            if (line == "restart")
                return Again() ? "ok" : "refused";
            if (line == "state")
                return State();
            if (line == "place")
            {
                const auto place = m_ledger.Place();
                return place ? std::to_string(*place) : "changed";
            }
            return "unknown";
        }

        Game g_program;
    }
}

int APIENTRY wWinMain(_In_ HINSTANCE instance, _In_opt_ HINSTANCE, _In_ LPWSTR, _In_ int)
{
    return Tutorial::Run(instance, L"Manifold Engine Game Tutorial", 1000, 720, Tutorial::g_program);
}
