#include "Common/Crew.h"
#include "Common/Ledger.h"
#include "Common/Look.h"
#include "Common/Shell.h"
#include "Game/Field.h"
#include "Game/World.h"
#include "Generated/IconsFontAwesome5.h"
#include "Layout/Layout.h"
#include "UI/Theme.h"

#include "imgui.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include <windows.h>

namespace Tutorial
{
    namespace
    {
        constexpr std::uint32_t kAllLamps = (1u << kLamps) - 1;
        constexpr std::uint32_t kBothFell = 3;

        // How many places a level has in the ledger. What is done of it is how far its place lies behind the first: one bit for every
        // lamp, one for each of two who fell (1 the first, 2 the second), 1 while the boss mends his shield, the rounds the hive lost.
        constexpr std::uint32_t kPlaces[kLevels] = { 1, kAllLamps + 1, kBothFell, 2, kRounds, kBothFell + 1 };
        // Every level's text lies before its places, the page of the end behind the last.
        constexpr auto kText = [] {
            std::array<std::uint32_t, kLevels + 1> texts{};
            for (int i = 0; i < kLevels; ++i)
                texts[i + 1] = texts[i] + 1 + kPlaces[i];
            return texts;
        }();
        constexpr std::uint32_t kEnd = kText[kLevels];

        constexpr int kLeft = 1;
        constexpr int kRight = 2;
        constexpr int kLeap = 4;
        constexpr int kShoot = 8;

        constexpr float kShotSpeed = 24.0f;
        constexpr float kOthersPause = 1.0f;
        constexpr int kOthersShot = 2;
        // ∑ Shorter than your pause: nobody shoots again before the shield is whole.
        constexpr float kMend = 0.3f;
        static_assert(kMend < kPause);
        constexpr float kBehind = 3.4f;
        // The owl reads the whole code in about half a second.
        constexpr int kReads = 4;
        constexpr float kStrange = 1000.0f;
        constexpr float kNoteTime = 4.0f;

        enum Note
        {
            kNoNote,
            kShotDown,
            kCaught,
            kTooStrange,
            kNoShield,
            kFriendHit,
            kFound
        };

        // 0 for a text.
        int LevelOf(std::uint32_t place)
        {
            for (int level = 1; level <= kLevels; ++level)
            {
                if (place > kText[level - 1] && place < kText[level])
                    return level;
            }
            return 0;
        }

        // The level a text leads to, one more than there are for the last page.
        int TextOf(std::uint32_t place)
        {
            return static_cast<int>(std::find(std::begin(kText), std::end(kText), place) - std::begin(kText)) + 1;
        }

        constexpr std::uint32_t PlayOf(int level)
        {
            return kText[level - 1] + 1;
        }

        unsigned DoneOf(std::uint32_t place)
        {
            const int level = LevelOf(place);
            return level ? place - PlayOf(level) : 0;
        }

        bool Fell(std::uint32_t place, int who)
        {
            const int level = LevelOf(place);
            return (level == kTwo || level == kOwl) && (DoneOf(place) >> who & 1) != 0;
        }

        // The highest stone between the two heights, -1 for none.
        int StoneBetween(int level, float x, float from, float to)
        {
            constexpr float kNear = 0.001f;
            int found = -1;
            for (int i = 0; i < (level == kDoorLevel ? kStoneCount : 1); ++i)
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
            bool Plays() const override { return LevelOf(m_page) != 0; }
            std::string Command(std::string_view line) override;

        private:
            std::optional<Cast> Look(int level) const
            {
                World* world = m_arena.Check(m_world);
                if (!world || world->Level != level)
                    return std::nullopt;
                Cast cast{ world, m_arena.Check(world->You), {}, CountOf(level) };
                bool whole = cast.You && Sane(*cast.You);
                Fighter* next = world->Others[0];
                for (int i = 0; i < cast.Count && whole; ++i)
                {
                    Fighter* const other = level == kHive ? m_hive.Check(next) : m_arena.Check(world->Others[i]);
                    whole = other && other != cast.You && Sane(*other) && (level != kHive || std::find(cast.Others, cast.Others + i, other) == cast.Others + i);
                    cast.Others[i] = other;
                    next = whole ? other->Next : nullptr;
                }
                // ∑ A ring that was cut shorter would be a hive with fewer bugs.
                whole = whole && (level != kHive || next == cast.Others[0]);
                return whole ? std::optional<Cast>(cast) : std::nullopt;
            }

            static void Place(Fighter& fighter, int side, float x, float facing)
            {
                // ∑ Alone in a ring: the script of the hive may still run when somebody else is hit.
                fighter = { .X = x, .Health = kFull, .Shells = side == kYou ? kMagazine : 0, .Side = side, .Facing = facing, .Walk = 8.0f, .Jump = kJump, .Gravity = kGravity, .Next = &fighter };
            }

            // Who stands where and how healthy they are is new every time.
            static void Settle(const Cast& cast)
            {
                constexpr int kLeast = 60;
                std::random_device random;
                int places[kSwarm];
                for (int i = 0; i < kSwarm; ++i)
                    places[i] = i;
                std::shuffle(std::begin(places), std::end(places), random);
                for (int i = 0; i < kSwarm; ++i)
                {
                    Place(*cast.Others[i], kThem, 9.5f + 3.0f * static_cast<float>(places[i]), -1.0f);
                    cast.Others[i]->Health = kLeast + static_cast<int>(random() % (kMostInHive - kLeast + 1));
                    cast.Others[i]->Next = cast.Others[(i + 1) % kSwarm];
                }
                cast.Field->Others[0] = cast.Others[0];
                cast.Field->Swap = kSwapTime;
            }

            static void Arrange(const Cast& cast, int level)
            {
                *cast.Field = { .Level = level };
                Place(*cast.You, kYou, level == kTwo ? 12.0f : level == kOwl ? 6.0f : 3.0f, 1.0f);
                for (int i = 0; i < kGuards; ++i)
                    cast.Field->Guards[i] = { kPosts[i].Right, i == 0 ? 4.0f : 0.8f };
                switch (level)
                {
                case kShells:
                    Place(*cast.Others[0], kThem, 21.5f, -1.0f);
                    break;
                case kTwo:
                    Place(*cast.Others[0], kThem, 2.5f, 1.0f);
                    Place(*cast.Others[1], kThem, 21.5f, -1.0f);
                    break;
                case kBoss:
                    Place(*cast.Others[0], kThem, 19.5f, -1.0f);
                    cast.Others[0]->Key = std::random_device()();
                    cast.Others[0]->Health = static_cast<int>(kFull ^ cast.Others[0]->Key);
                    break;
                case kHive:
                    Settle(cast);
                    break;
                case kOwl:
                    Place(*cast.Others[0], kThem, 23.0f, -1.0f);
                    Place(*cast.Others[1], kThem, 30.0f, -1.0f);
                    Place(*cast.Others[kPip], kFriend, 2.5f, 1.0f);
                    break;
                default:
                    break;
                }
            }

            // Everyone at the start again and at new addresses.
            // ∑ Whoever fell stands again. Only the lamps stay lit: walking the easy way once more teaches nothing.
            std::uint32_t Restart(std::uint32_t at, Note note)
            {
                const int level = LevelOf(at);
                if (!m_arena.Open() || (level == kHive && !m_hive.Open()))
                    return at;
                Cast cast{ m_arena.Place<World>(), m_arena.Place<Fighter>(), {}, CountOf(level) };
                for (int i = 0; i < cast.Count; ++i)
                    cast.Others[i] = (level == kHive ? m_hive : m_arena).Place<Fighter>();
                Arrange(cast, level);
                cast.Field->You = cast.You;
                for (int i = 0; i < cast.Count && level != kHive; ++i)
                    cast.Field->Others[i] = cast.Others[i];
                m_world = cast.Field;
                m_note = note;
                m_noteTime = kNoteTime;
                return level != kDoorLevel && at != PlayOf(level) && m_ledger.Move(at, PlayOf(level)) ? PlayOf(level) : at;
            }

            // The hive at new addresses.
            void Swarm(Cast cast)
            {
                for (Fighter*& bug : cast.Others)
                {
                    // ∑ Whoever freezes the way to the old addresses finds nobody there who is still hurt.
                    bug->Health = kMostInHive;
                    bug = m_hive.Place<Fighter>();
                }
                Settle(cast);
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
                    return Restart(at, level == kDoorLevel ? kCaught : kShotDown);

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
                return level == kDoorLevel ? Climb(at, *cast, stone) : Fight(at, *cast, keys);
            }

            bool Angry(std::uint32_t at, const Cast& cast) const
            {
                return LevelOf(at) == kTwo && (DoneOf(at) != 0 || cast.Others[0]->Health < kFull / 2 || cast.Others[1]->Health < kFull / 2);
            }

            static void Shoot(World& world, const Fighter& fighter, int side, int target = 0)
            {
                for (Shot& shot : world.Shots)
                {
                    if (shot.Side == 0)
                    {
                        const float facing = fighter.Facing < 0.0f ? -1.0f : 1.0f;
                        shot = { fighter.X + facing * 1.4f, fighter.Y + 1.0f, facing * kShotSpeed, side, target };
                        return;
                    }
                }
            }

            std::uint32_t Fight(std::uint32_t at, const Cast& cast, int keys)
            {
                World& world = *cast.Field;
                Fighter& you = *cast.You;
                const int level = LevelOf(at);
                if (level == kBoss)
                    at = Mend(at, *cast.Others[0]);
                else if (level == kOwl)
                {
                    const std::uint32_t now = Escort(at, cast);
                    if (now != at || &world != m_world)
                        return now;
                }
                // ∑ A shot flies nearly as long as your pause lasts. So a magazine without end and no pause alone do not bring both
                //   opponents down in the second between two of their shots. Who changes one thing more, for example puts both at one place, does.
                const bool flies = level == kTwo && std::any_of(std::begin(world.Shots), std::end(world.Shots), [](const Shot& shot) { return shot.Side == kYou; });
                Task<Cool>::Call(you);
                if (you.Shells <= 0)
                {
                    if (you.Wait <= -kReload)
                    {
                        Task<Load>::Call(you);
                        if (level == kShells)
                            Task<Repair>::Call(*cast.Others[0]);
                    }
                }
                else if (you.Wait <= 0.0f && !flies && (keys & kShoot))
                {
                    Task<Fire>::Call(you);
                    Shoot(world, you, kYou);
                    world.Alarm = 1;
                    // ∑ No pause of theirs that could be frozen: your own shot is what brings the answer.
                    for (int i = 0; i < kPip && level == kOwl; ++i)
                    {
                        for (int target = 0; target < 2 && !Fell(at, i); ++target)
                            Shoot(world, *cast.Others[i], kThem, target);
                    }
                }
                for (int i = 0; i < cast.Count; ++i)
                {
                    Fighter& other = *cast.Others[i];
                    Task<Cool>::Call(other);
                    if (level == kTwo && !Fell(at, i) && world.Alarm != 0 && other.Wait <= 0.0f)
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
                    // ∑ A hive that was hit has moved: these addresses are the old ones.
                    if (LevelOf(at) == 0 || (level == kHive && world.Others[0] != cast.Others[0]))
                        return at;
                    if (you.Health <= 0)
                        return Restart(at, kShotDown);
                }
                if (level == kHive)
                {
                    world.Swap -= kStep;
                    if (!(world.Swap > 0.0f))
                        Swarm(cast);
                }
                return at;
            }

            // The boss makes his shield whole again a moment after a hit.
            // ∑ That he does is a place of the ledger: a pause frozen at nothing ends it at once, and one that never ends lets no shot through.
            std::uint32_t Mend(std::uint32_t at, Fighter& boss)
            {
                const bool mends = DoneOf(at) != 0;
                const bool broken = !mends && ShieldOf(boss) > kFull;
                if (broken)
                {
                    m_note = kNoShield;
                    m_noteTime = kNoteTime - kNoteOpens;
                }
                if (!broken && !(mends && !(boss.Wait > 0.0f)))
                    return at;
                Task<Scramble>::Call(boss, kFull, std::random_device()());
                return mends && m_ledger.Move(at, at - 1) ? at - 1 : at;
            }

            // Your friend follows you, and the owl reads the code.
            std::uint32_t Escort(std::uint32_t at, const Cast& cast)
            {
                Fighter& pip = *cast.Others[kPip];
                if (pip.Health <= 0)
                    return Restart(at, kFriendHit);
                const Original& kept = Kept();
                for (int i = 0; i < kReads; ++i)
                    Task<Inspect>::Call(cast.Field->Owl, kept.Code, kept.Turned, kept.Size);
                if (cast.Field->Owl.Found != 0)
                {
                    Restore();
                    return Restart(at, kFound);
                }
                const float away = cast.You->X - pip.X;
                const float direction = std::fabs(away) > (pip.SpeedX != 0.0f ? kBehind * 0.75f : kBehind) ? std::copysign(1.0f, away) : 0.0f;
                Task<Walk>::Call(pip, direction, FieldWidth(kOwl));
                if (direction != 0.0f)
                    Task<Turn>::Call(pip, direction);
                const bool there = std::fabs(cast.You->X - kDoor) < kDoorHalf && std::fabs(pip.X - kDoor) < kDoorHalf + kBehind && cast.You->Y < kBodyHeight && pip.Y < kBodyHeight;
                return DoneOf(at) == kBothFell && there && m_ledger.Move(at, kEnd) ? kEnd : at;
            }

            std::uint32_t FlyYours(std::uint32_t at, const Cast& cast, Shot& shot)
            {
                shot.X += shot.Speed * kStep;
                if (!(shot.X > 0.0f && shot.X < FieldWidth(cast.Field->Level)))
                    shot.Side = 0;
                const int level = LevelOf(at);
                for (int i = 0; i < (level == kOwl ? kPip : cast.Count) && shot.Side != 0; ++i)
                {
                    Fighter& other = *cast.Others[i];
                    if (Fell(at, i) || !(std::fabs(shot.X - other.X) < (level == kBoss ? kBossHalf : 1.0f) && shot.Y >= other.Y && shot.Y <= other.Y + kBodyHeight))
                        continue;
                    shot.Side = 0;
                    if (level == kBoss)
                        return HitBoss(at, other);
                    const int before = other.Health;
                    Task<Damage>::Call(other, kShot);
                    if (level == kHive)
                        return HitHive(at, cast);
                    // ∑ Code that does nothing to them wins nothing either, also when their health was typed in.
                    if (other.Health < before && other.Health <= 0 && m_ledger.Move(at, at + (1u << i)))
                        at += 1u << i;
                }
                return at;
            }

            std::uint32_t HitBoss(std::uint32_t at, Fighter& boss)
            {
                const unsigned shield = ShieldOf(boss);
                if (DoneOf(at) != 0 || shield > kFull)
                    return at;
                const int left = std::max(static_cast<int>(shield) - kShot, 0);
                Task<Scramble>::Call(boss, left, std::random_device()());
                Task<Rest>::Call(boss, kMend);
                // ∑ Code that makes the shield small before it is mixed does so with what is left as well.
                const std::uint32_t to = left == 0 || ShieldOf(boss) == 0 ? kText[kBoss] : at + 1;
                return m_ledger.Move(at, to) ? to : at;
            }

            // ∑ All of them at the moment of one hit: whoever lies there while another is awake would be up again before the next shot.
            std::uint32_t HitHive(std::uint32_t at, const Cast& cast)
            {
                const bool all = std::all_of(std::begin(cast.Others), std::end(cast.Others), [](const Fighter* bug) { return bug->Health <= 0; });
                if (all && m_ledger.Move(at, at + 1))
                    ++at;
                if (LevelOf(at) == kHive)
                    Swarm(cast);
                return at;
            }

            // Their shots follow you or your friend.
            void FlyTheirs(std::uint32_t at, const Cast& cast, Shot& shot) const
            {
                Fighter& victim = LevelOf(at) == kOwl && shot.Target != 0 ? *cast.Others[kPip] : *cast.You;
                const float x = victim.X - shot.X;
                const float y = victim.Y + kBodyHeight / 2.0f - shot.Y;
                const float away = std::sqrt(x * x + y * y);
                // ∑ Nobody is out of their reach: from farther away than a field is wide a shot gets as fast as it takes.
                const float reach = (away > FieldWidth(kOwl) ? away * 3.0f : kShotSpeed) * kStep;
                if (away > reach + kBodyHalf)
                {
                    shot.X += x / away * reach;
                    shot.Y += y / away * reach;
                    return;
                }
                shot.Side = 0;
                // ∑ All of the health at once, however much that is: a value that is written back ten times a second comes too late.
                Task<Damage>::Call(victim, LevelOf(at) == kOwl || Angry(at, cast) ? victim.Health : kOthersShot);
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
                const std::uint32_t lit = stone >= 1 && stone <= kLamps ? PlayOf(kDoorLevel) + (DoneOf(at) | 1u << (stone - 1)) : at;
                if (lit != at && m_ledger.Move(at, lit))
                    at = lit;
                if (stone == 0 && DoneOf(at) == kAllLamps && std::fabs(you.X - kDoor) < kDoorHalf && m_ledger.Move(at, kText[kDoorLevel]))
                    at = kText[kDoorLevel];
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
            // ∑ The hive moves all the time. In a place of its own it never comes to where you and the world are.
            Arena m_hive;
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
            float m_noteTime = 0.0f;  // what is left of kNoteTime
        };

        // Keys as on a keyboard, and what they do.
        struct Key
        {
            const char* Caps[2];
            const char* Does;
        };

        struct LevelText
        {
            const char* Title;
            const char* Story;
            const char* Goal;
            Key Keys[3];
            const char* Hint[5];  // from the boss on, one after the other
        };

        constexpr LevelText kTexts[] = {
            { "Level 1: Out of Shells",
                "You are Nibble, a small chip with a cannon. Its magazine has 5 shells. Every hit takes 15 from the shield of the target, and the shield starts at 100. While you load new shells, the target repairs its shield and smiles.",
                "Shoot until nothing is left of the shield.",
                { { { "Space" }, "or a click into the picture shoots" }, { { "A", "D" }, "or the arrow keys walk" }, { { "W" }, "or Up jumps" } },
                { "The number of your shells is a value of 4 bytes. Type it into the value field of Manifold Engine and press First Scan. Shoot once, type the new number and press Next Scan. Go on until one address is left.",
                    "Double-click the address to put it into the address list. The box in front of it freezes the value, and the magazine does not get empty any more.",
                    "The code is another way: right-click the address, choose Find Out What Writes to This Address and shoot. Right-click the instruction in the new window, choose Show in the Disassembler, right-click it there and choose Replace with Code That Does Nothing.",
                    "The shield is a value too." } },
            { "Level 2: The Locked Door",
                "The door opens when all six lamps are lit. A lamp lights up when you stand on its platform, and it stays lit. The guards are prickly and end your try when they touch you. Platform 6 is too high for a jump, and on the only step below it stands a guard who leaves no room for you.",
                "Light all six lamps and walk to the open door.",
                { { { "A", "D" }, "or the arrow keys walk" }, { { "Space", "W" }, "or Up jumps" } },
                { "The picture shows your place: x to the right and y upwards. Both are values of the type Float. Scan for x, walk a little and scan for the new number. y comes 4 bytes after x.",
                    "Write another place into them: x 32 and y 13 are in the air above platform 6.",
                    "Tools > Structure Dissect at the address of x shows what else belongs to you. Some of these numbers never change: how fast you walk, how strong you jump and how heavy you are.",
                    "Or look at the guards: find out what writes to your health when one of them touches you.",
                    "The speedhack, below the scan options, makes the guard on the ground slow. It does not make you jump higher." } },
            { "Level 3: Two Against One",
                "You stand between two bugs, and their shots always find you. A hit takes 2 from your health. As soon as one of them has less than half of its health left, both get angry: from then on a single hit takes all the health you have. They do not shoot before you do. Only one of your shots can be in the air.",
                "Shoot both of them down while you live.",
                { { { "Space" }, "or a click into the picture shoots to the side you look at" }, { { "A", "D" }, "or the arrow keys turn you and walk" }, { { "W" }, "or Up jumps" } },
                { "To freeze your health is not enough here. An angry hit takes all of it at once, and you are down before the old value is written back.",
                    "Scan for your health before you shoot, and scan again after every hit; Process > Pause Process gives you time for that. Then right-click the address and choose Find Out What Writes to This Address. One instruction takes the health away, and it is the same one for you and for them. When it does nothing, your shots do no harm either.",
                    "So the code has to look at who is hit. Everyone has the same structure in memory, and one number in it says who is who: 1 for you, 2 for them. Find Out What Addresses This Instruction Accesses lists everyone who was hit; Tools > Structure Dissect shows two of these addresses side by side.",
                    "Right-click the instruction in the disassembler and choose Create Script > Code injection. In the script, compare that number and jump over the instruction when it is you.",
                    "After a defeat everyone lies at a new address. The code stays where it is." } },
            { "Level 4: The Scrambled Shield",
                "King Mumble is the fattest bug of them all, and he trusts nobody. He never writes down how much of his shield is left: he mixes the number with a key, and after every hit he takes a new one. A hit takes 15 from the shield. Before you can shoot again it is whole, and while he mends it your shots bounce off.",
                "Hit the king so that nothing is left of his shield.",
                { { { "Space" }, "or a click into the picture shoots" }, { { "A", "D" }, "or the arrow keys walk" }, { { "W" }, "or Up jumps" } },
                { "The number in the picture is nowhere in memory, so you can not scan for it. But what stands there instead changes with every hit and rests in between, and a scan does not have to know a number for that.",
                    "Value type 4 bytes, scan type Unknown initial value. Hit the king once, wait a moment and scan for Changed value. Then come back, walk around without a shot (a click into the picture is one as well) and scan for Unchanged value: that sorts out what only changes because you come to this window, such as the place of the mouse. After six rounds or so only a few addresses are left. Two of them lie close together and, shown as hexadecimal, are almost the same number: you have found them.",
                    "Find Out What Writes to This Address shows the instruction that writes the number. Look at what happens to it just above: xor mixes it with the key, and the key goes to the other address.",
                    "The same xor takes the key away again: number xor key is the shield. So key xor 10 is a shield of 10, and the next hit takes it all. What fits no key at all he notices, and mends.",
                    "Or stay with the code: above the xor the shield is still a plain number in a register. There it can become a number up to 15 before he mixes it, and the next hit takes it all." } },
            { "Level 5: The Hive",
                "Five bugs live in one hive and look after each other: whoever falls is up again at once as long as one of them is awake. After every hit, and every second anyway, they swap their places and are healthy again. How healthy that is, is their secret.",
                "Bring all five down with a single shot, and do it three times.",
                { { { "Space" }, "or a click into the picture shoots" }, { { "A", "D" }, "or the arrow keys walk" }, { { "W" }, "or Up jumps" } },
                { "They swap their places in memory too. An address you have found is worth nothing a second later, but the code that takes health away is still the same as in level 3, and it always knows who was hit.",
                    "Find Out What Addresses This Instruction Accesses at that code shows where a bug lay when you hit it. Nobody cleans up there: Tools > Structure Dissect still shows what it was made of. One of the numbers looks like an address.",
                    "That number is the address of the next bug. Follow it from bug to bug, and after the fifth you are back at the first.",
                    "So one bug leads to all of them. A script at the instruction can go round the ring: set the health of a bug to 0, load the address of the next one, and go on until it is the one you started with.",
                    "It works without a script as well. Pointer Scan for the address of your shells with 2 levels finds the world of the game: a pointer that begins with Manifold-Tutorial-Game.exe leads there, and 8 bytes after the pointer to you stands the one to the first bug. Add five addresses with Pointer Offsets, each with one step more along the ring, and freeze the health of all five at 0." } },
            { "Level 6: The Watchful Owl",
                "Your friend Pip comes along. The two bugs before the door answer each of your shots with one at you and one at Pip, and a single hit takes all the health there is. Above them sits an owl. She does not look at you: she reads the code of the game, round after round. What is not as it was, she puts back, and everyone starts again.",
                "Shoot both bugs down and bring Pip to the open door.",
                { { { "Space" }, "or a click into the picture shoots" }, { { "A", "D" }, "or the arrow keys walk, Pip follows" }, { { "W" }, "or Up jumps" } },
                { "Your script from level 3 does not survive here, and would not be enough. Before you change any code, the owl has to stop.",
                    "She can only find a change by reading. Code has an address like every value, and somebody who reads there can be found like somebody who reads your health.",
                    "Add the address of an instruction of the game to the address list, for example the one that takes health away, and choose Find Out What Accesses This Address. Running an instruction is not reading it, so only the owl is left. By default a breakpoint sits in a debug register and leaves the code as it is. One that is written into the code (int3) is a change as well, and she takes it out.",
                    "Look at her code in the disassembler: she compares a byte with what it was and makes a note when they differ. One change is enough to keep her from ever noting anything, this one included.",
                    "Then the health: there are three sides now, 1 for you, 2 for them and 3 for Pip. A script that only looks for you lets Pip down." } }
        };

        const char* NoteText(int note)
        {
            switch (note)
            {
            case kShotDown: return "Ouch! You were shot down. Everyone starts again, at new addresses.";
            case kCaught: return "Prickly! A guard caught you. You start again, the lamps stay lit.";
            case kTooStrange: return "Nobody can play with these values. You start again.";
            case kNoShield: return "This number does not fit his key. The king shakes his head and mends his shield.";
            case kFriendHit: return "Pip was hit! Everyone starts again, at new addresses.";
            case kFound: return "Hoo! The owl found a change in the code and put it back. Everyone starts again.";
            default: return nullptr;
            }
        }

        namespace Layout = Manifold::Layout;

        void ShowKeys(const LevelText& text)
        {
            Layout::Row row("##keys", std::vector<Layout::Size>(text.Keys[2].Does ? 3 : 2, Layout::Size::Fit()), { .Gap = Layout::Space::Xl, .Wrap = true });
            for (const Key& key : text.Keys)
            {
                if (!key.Does)
                    break;
                row.Cell([&] {
                    for (const char* cap : key.Caps)
                    {
                        if (!cap)
                            break;
                        Layout::KeyCap(cap);
                        ImGui::SameLine(0.0f, Layout::Pt(4.0f));
                    }
                    Layout::Label(key.Does);
                });
            }
        }

        void ShowHint(int level)
        {
            ImGui::PushID(level);
            if (HintHeader())
            {
                ImGui::Indent();
                // The first levels tell it all. Later one hint leads to the next, and the last one tells the way.
                static int opened[kLevels + 1];
                const auto& hints = kTexts[level - 1].Hint;
                const int count = static_cast<int>(std::count_if(std::begin(hints), std::end(hints), [](const char* line) { return line != nullptr; }));
                const int shown = level < kBoss ? count : std::min(opened[level] + 1, count);
                for (int i = 0; i < shown; ++i)
                    Paragraphs(hints[i], ManifoldTheme::Label);
                if (shown < count)
                {
                    const std::string more = "Another Hint (" + std::to_string(shown) + " of " + std::to_string(count) + ")";
                    if (Layout::Button(more, Layout::ButtonKind::Normal))
                        ++opened[level];
                }
                ImGui::Unindent();
            }
            ImGui::PopID();
        }

        void Game::ShowPreview(int level, bool won)
        {
            const float room = ImGui::GetWindowPos().y + ImGui::GetWindowHeight() - ImGui::GetCursorScreenPos().y - ImGui::GetFontSize() * 0.5f;
            if (room < ImGui::GetFontSize() * 9.0f)
                return;
            // ∑ The hive settles anew in every picture, so it is arranged once for each page.
            static World world{};
            static Fighter crew[kSwarm + 1]{};
            static int shown = 0;
            Cast cast{ &world, &crew[0], {}, CountOf(level) };
            for (int i = 0; i < cast.Count; ++i)
                cast.Others[i] = &crew[i + 1];
            if (const int page = won ? -level : level; page != shown)
            {
                shown = page;
                Arrange(cast, level);
                world.Swap = kSwapTime / 2.0f;
                if (won)
                {
                    crew[0].X = kDoor + 0.4f;
                    crew[kPip + 1].X = kDoor - 1.0f;
                }
            }
            // As fast as in the game, and at leisure when it is over.
            world.Owl.At = static_cast<int>(Phase(won ? 0.3f : 2.0f) * static_cast<float>(Kept().Size));
            DrawField(&cast, { .Level = level, .Done = won ? kBothFell : 0, .Won = won, .Code = Kept().Size }, room);
        }

        void ShowChanged(Footer& footer)
        {
            footer.Icon = ICON_FA_EXCLAMATION_TRIANGLE;
            footer.Status = "The tutorial's own code or records were changed. Undo your change to go on, or start the tutorial again.";
            footer.Color = ManifoldTheme::Warning;
        }

        void Game::ShowText()
        {
            const int level = TextOf(m_page);
            const bool end = level > kLevels;
            Footer footer{ !end ? ICON_FA_PLAY "  Play" : nullptr, Layout::ButtonKind::Accent, m_whole, "", "", {} };
            if (!m_whole)
                ShowChanged(footer);
            BeginPage(62.0f);
            Header(end ? ICON_FA_TROPHY : ICON_FA_GAMEPAD, end ? "All Six Levels Are Won" : level == 1 ? "A Game to Cheat In" : kTexts[level - 1].Title, nullptr, level, kLevels);
            BeginBody(footer);
            if (level > 1 && !end)
                Banner(("Level " + std::to_string(level - 1) + " is won!").c_str(), true);
            if (end)
            {
                Paragraphs("You froze values and moved yourself through a world that was built to stop you. You told friend from foe, read a number nobody writes down, went round a ring of pointers and sent a guard of the code to sleep. Other programs are bigger, but the work is the same.\n\n"
                    "Every level has more than one way through. Start the tutorial again and try another one: win level 2 without writing your place, level 4 without any code, or level 5 without a script.\n\n"
                    "A script in the address list keeps a change you want to use again. File > Save writes it to a table.", ManifoldTheme::Label);
            }
            else
            {
                const LevelText& text = kTexts[level - 1];
                if (level == 1)
                {
                    Paragraphs("Six small levels, each one harder than the last, and playing well wins none of them. Open this program in Manifold Engine (Process > Open Process) and change the game until you can win.\n\n"
                        "The whole game world is yours: every value, every pointer and the code that works with them. The tutorial only looks at what happens in the game. A level is won when you really do there what the goal says.\n\n", ManifoldTheme::Label);
                    Layout::Heading(text.Title);
                }
                Paragraphs(text.Story, ManifoldTheme::Label);
                Layout::Spacing(Layout::Space::Xs);
                Goal(text.Goal);
                ShowKeys(text);
                ShowHint(level);
            }
            ShowPreview(std::min(level, static_cast<int>(kLevels)), end);
            EndBody();
            if (EndPage(footer))
                Next();
        }

        void Game::ShowLevel()
        {
            const int level = LevelOf(m_page);
            const LevelText& text = kTexts[level - 1];
            Footer footer{ ICON_FA_REDO "  Start Again (R)", Layout::ButtonKind::Normal, true, "", "", {} };
            if (!m_whole)
                ShowChanged(footer);
            BeginPage(1000.0f);
            Header(ICON_FA_GAMEPAD, text.Title, nullptr, level, kLevels);
            BeginBody(footer);
            const auto cast = Look(level);
            const Scene scene{ level, DoneOf(m_page), cast && Angry(m_page, *cast), m_noteTime > 0.0f ? NoteText(m_note) : nullptr, kNoteTime - m_noteTime, false, Kept().Size };
            // An open hint takes its room from the picture. How much it needs is known from the last frame.
            static float hint = 0.0f;
            const float line = ImGui::GetFrameHeightWithSpacing();
            const float height = std::max(ImGui::GetContentRegionAvail().y - line * 3.2f - hint, line * 6.0f);
            const bool click = DrawField(cast ? &*cast : nullptr, scene, height);
            Goal(text.Goal);
            ShowKeys(text);
            const float before = ImGui::GetCursorPosY();
            ShowHint(level);
            hint = std::max(ImGui::GetCursorPosY() - before - line, 0.0f);
            EndBody();
            if (EndPage(footer) || ImGui::IsKeyPressed(ImGuiKey_R, false))
                Again();

            const auto down = [](ImGuiKey a, ImGuiKey b) { return ImGui::IsKeyDown(a) || ImGui::IsKeyDown(b); };
            const int keys = (down(ImGuiKey_A, ImGuiKey_LeftArrow) ? kLeft : 0) | (down(ImGuiKey_D, ImGuiKey_RightArrow) ? kRight : 0) | (down(ImGuiKey_W, ImGuiKey_UpArrow) ? kLeap : 0) |
                (click ? kShoot : 0) | (ImGui::IsKeyDown(ImGuiKey_Space) ? (level == kDoorLevel ? kLeap : kShoot) : 0);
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
            if (plays)
                ShowLevel();
            else
            {
                m_released = false;
                ShowText();
            }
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
            if (level != kDoorLevel)
                length += std::snprintf(text + length, sizeof(text) - length, " shells=%d", you.Shells);
            char* const more = text + length;
            const std::size_t left = sizeof(text) - length;
            switch (level)
            {
            case kShells: std::snprintf(more, left, " shield=%d", cast->Others[0]->Health); break;
            case kDoorLevel: std::snprintf(more, left, " lamps=%u guard=%.2f", DoneOf(*place), cast->Field->Guards[0].X); break;
            case kTwo: std::snprintf(more, left, " left=%d right=%d angry=%d", cast->Others[0]->Health, cast->Others[1]->Health, Angry(*place, *cast)); break;
            case kBoss: std::snprintf(more, left, " shield=%u mends=%u", ShieldOf(*cast->Others[0]), DoneOf(*place)); break;
            case kHive: std::snprintf(more, left, " rounds=%u", DoneOf(*place)); break;
            default:
                std::snprintf(more, left, " first=%d second=%d pip=%d pipx=%.2f", cast->Others[0]->Health, cast->Others[1]->Health, cast->Others[kPip]->Health, cast->Others[kPip]->X);
                break;
            }
            return text;
        }

        std::string Game::Command(std::string_view line)
        {
            struct Press
            {
                std::string_view Name;
                int Bit;
            };
            constexpr Press kKeys[] = { { "left", kLeft }, { "right", kRight }, { "jump", kLeap }, { "shoot", kShoot } };
            constexpr std::string_view kHold = "hold ";
            constexpr std::string_view kRelease = "release ";
            for (const Press& key : kKeys)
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
    // Before anyone can change it.
    Tutorial::Kept();
    return Tutorial::Run(instance, L"Manifold Engine Game Tutorial", 1000, 720, Tutorial::g_program);
}
