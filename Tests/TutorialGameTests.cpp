#include "TutorialKit.h"

#include "App/Engine.h"
#include "Core/Text.h"
#include "Debug/Debugger.h"
#include "Scan/PointerScan.h"
#include "Basics/Stage.h"
#include "Common/Shell.h"
#include "Game/Field.h"

#include "imgui.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <thread>

namespace Manifold::Tests
{
    namespace
    {
        using Tutorial::kBoss;
        using Tutorial::kDoorLevel;
        using Tutorial::kHive;
        using Tutorial::kLevels;
        using Tutorial::kOwl;
        using Tutorial::kShells;
        using Tutorial::kTwo;

        // Where the ledger stands in every level: text, level, text, ...
        constexpr int kPlay1 = 1;
        constexpr int kText2 = 2;
        constexpr int kPlayDoor = 3;
        constexpr int kAfterDoor = 67;
        constexpr int kPlayTwo = 68;
        constexpr int kAfterTwo = 71;
        constexpr int kPlayBoss = 72;
        constexpr int kAfterBoss = 74;
        constexpr int kPlayHive = 75;
        constexpr int kAfterHive = 78;
        constexpr int kPlayOwl = 79;
        constexpr int kEnd = 83;
        constexpr int kPlays[kLevels + 1] = { 0, kPlay1, kPlayDoor, kPlayTwo, kPlayBoss, kPlayHive, kPlayOwl };
        constexpr int kAfters[kLevels + 1] = { 0, kText2, kAfterDoor, kAfterTwo, kAfterBoss, kAfterHive, kEnd };

        // The learner's functions in the order they lie in the program.
        enum Code
        {
            kFire,
            kLoad,
            kRepair,
            kDamage,
            kCaught,
            kRest,
            kCool,
            kWalks,
            kTurn,
            kJumps,
            kFall,
            kLand,
            kPatrol,
            kScramble,
            kInspect,
            kCodes
        };

        // Tutorials/Game/World.h, as Structure Dissect shows it.
        constexpr std::uint64_t kX = 0x00;
        constexpr std::uint64_t kY = 0x04;
        constexpr std::uint64_t kSpeedX = 0x08;
        constexpr std::uint64_t kSpeedY = 0x0C;
        constexpr std::uint64_t kHealth = 0x10;
        constexpr std::uint64_t kMagazine = 0x14;
        constexpr std::uint64_t kSide = 0x18;
        constexpr std::uint64_t kWait = 0x20;
        constexpr std::uint64_t kWalk = 0x24;
        constexpr std::uint64_t kJump = 0x28;
        constexpr std::uint64_t kGravity = 0x2C;
        constexpr std::uint64_t kKey = 0x34;
        constexpr std::uint64_t kNext = 0x38;
        constexpr std::uint64_t kFighterSize = 0x40;
        constexpr std::uint64_t kFirst = 0x08;
        constexpr std::uint64_t kSwap = 0x28;
        constexpr std::uint64_t kOwlAt = 0x2C;
        constexpr std::uint64_t kShotList = 0x44;
        constexpr std::uint64_t kShotSize = 0x14;
        constexpr std::uint64_t kShotSide = 0x0C;
        constexpr std::uint64_t kWorldSize = 0x188;
        static_assert(sizeof(Tutorial::Fighter) == kFighterSize && sizeof(Tutorial::World) == kWorldSize && offsetof(Tutorial::World, Shots) == kShotList);

        class Player final
        {
        public:
            explicit Player(const std::filesystem::path& program) : Game(program) {}

            int Place()
            {
                const std::string place = Game.Say("place");
                return place.empty() || place[0] < '0' || place[0] > '9' ? -1 : std::atoi(place.c_str());
            }

            void Tick(int milliseconds) { Game.Say("tick " + std::to_string(milliseconds)); }

            // A number of the picture.
            double Shown(const std::string& name)
            {
                const std::string state = " " + Game.Say("state");
                const std::size_t at = state.find(" " + name + "=");
                return at == std::string::npos ? -1.0 : std::atof(state.c_str() + at + name.size() + 2);
            }

            std::string ShownText(const std::string& name)
            {
                const std::string state = " " + Game.Say("state") + " ";
                const std::size_t at = state.find(" " + name + "=") + name.size() + 2;
                return state.substr(at, state.find(' ', at) - at);
            }

            void Hold(const std::string& key, int milliseconds)
            {
                Game.Say("hold " + key);
                Tick(milliseconds);
                Game.Say("release " + key);
            }

            // Walks until x is reached, false when something ends the walk.
            bool WalkTo(double x)
            {
                const std::string key = Shown("x") < x ? "right" : "left";
                Game.Say("hold " + key);
                double now = Shown("x");
                for (int i = 0; i < 600 && (key == "right" ? now < x : now > x); ++i)
                {
                    Tick(10);
                    now = Shown("x");
                }
                Game.Say("release " + key);
                return std::fabs(now - x) < 0.2;
            }

            // From the edge at x to the other side: jumps, holds the key until it is over there, lands.
            void JumpTo(double from, double to)
            {
                if (!WalkTo(from))
                    return;
                const std::string key = from < to ? "right" : "left";
                Game.Say("hold " + key);
                Game.Say("jump");
                for (int i = 0; i < 200 && (key == "right" ? Shown("x") < to : Shown("x") > to); ++i)
                    Tick(10);
                Game.Say("release " + key);
                Tick(900);
            }

            // What fair play reaches: the five lower platforms.
            void LightFive()
            {
                JumpTo(6.3, 8.0);
                JumpTo(10.5, 14.8);
                WalkTo(12.0);
                Tick(900);
                JumpTo(6.3, 8.0);
                JumpTo(7.4, 4.0);
                JumpTo(4.6, 8.0);
                JumpTo(10.6, 15.0);
            }

            // The one pointer in the program that leads to the world.
            std::uint64_t Anchor()
            {
                if (m_anchor == 0)
                    m_anchor = FindAnchor();
                CHECK(m_anchor != 0);
                return m_anchor;
            }

            std::uint64_t World()
            {
                std::uint64_t world = 0;
                Game.Read(Anchor(), &world, 8);
                return world;
            }

            // 0: you, from 1 on the others.
            std::uint64_t Fighter(int index)
            {
                std::uint64_t fighter = 0;
                Game.Read(World() + static_cast<std::uint64_t>(index) * 8, &fighter, 8);
                return fighter;
            }

            // The hive, from one to the next.
            std::vector<std::uint64_t> Ring()
            {
                std::vector<std::uint64_t> ring{ Fighter(1) };
                for (std::uint64_t next = 0; ring.size() < 10 && Game.Read(ring.back() + kNext, &next, 8) && next != ring.front();)
                    ring.push_back(next);
                return ring;
            }

            // Where one of the learner's functions begins.
            std::uint64_t Function(Code code)
            {
                if (m_functions.empty())
                {
                    const auto task = Game.FindSection(".task");
                    CHECK(task.has_value());
                    std::vector<std::uint8_t> bytes(task ? task->Size : 0);
                    CHECK(task && Game.Read(task->Base, bytes.data(), bytes.size()));
                    const Disasm::Disassembler disassembler(true);
                    bool begins = true;
                    for (std::size_t at = 0; at < bytes.size();)
                    {
                        const Disasm::Instruction instruction = disassembler.Decode(task->Base + at, &bytes[at], bytes.size() - at);
                        const bool fills = instruction.Mnemonic == "nop" || instruction.Mnemonic == "int3";
                        if (begins && !fills)
                            m_functions.push_back(instruction.Address);
                        begins = instruction.Mnemonic == "ret" || (begins && fills);
                        at += static_cast<std::size_t>(instruction.Length);
                    }
                    CHECK_EQ(m_functions.size(), static_cast<std::size_t>(kCodes));
                }
                return code < m_functions.size() ? m_functions[code] : 0;
            }

            // Code of the learner's is written over, in one piece.
            void Patch(std::uint64_t address, const std::vector<std::uint8_t>& bytes) { CHECK(address && Game.Write(address, bytes.data(), bytes.size())); }

            template <class T>
            bool Set(std::uint64_t address, T value)
            {
                return Game.Write(address, &value, sizeof(value));
            }

            // To the start of a level by the shortest honest way: values of the world and shots that hit.
            void GoTo(int level)
            {
                for (int now = 1;; ++now)
                {
                    CHECK_EQ(Game.Say("next"), std::string("ok"));
                    // ∑ Now: after many restarts an old world can lie where the memory of the world begins, and the pointer to that is found first.
                    Anchor();
                    if (now == level)
                        return;
                    Win(now);
                }
            }

            void Win(int level)
            {
                switch (level)
                {
                case kShells: WinShells(); break;
                case kDoorLevel: WinDoor(); break;
                case kTwo: WinTwo(); break;
                case kBoss: WinBoss(); break;
                case kHive: WinHive(); break;
                default: WinOwl(); break;
                }
                CHECK_MSG(Place() == kAfters[level], "level " + std::to_string(level) + ": " + Game.Say("state"));
            }

            void WinShells()
            {
                CHECK(Set(Fighter(1) + kHealth, 10));
                Game.Say("shoot");
                Tick(1500);
                CHECK_MSG(Place() == kText2, Game.Say("state"));
            }

            void WinTwo()
            {
                for (const int other : { 1, 2 })
                    CHECK(Set(Fighter(other) + kHealth, 10) && Set(Fighter(other) + kWait, 900.0f));
                Game.Say("shoot");
                Tick(400);
                Hold("left", 20);
                Game.Say("shoot");
                Tick(600);
                CHECK_EQ(Place(), kAfterTwo);
            }

            void WinDoor()
            {
                for (int lamp = 1; lamp <= Tutorial::kLamps; ++lamp)
                {
                    const Tutorial::Stone& stone = Tutorial::kStones[lamp];
                    CHECK(Set(Fighter(0) + kX, (stone.Left + stone.Right) / 2.0f) && Set(Fighter(0) + kY, stone.Top + 0.5f));
                    Tick(300);
                }
                CHECK_EQ(Place(), kPlayDoor + 63);
                CHECK(Set(Fighter(0) + kX, 37.0f) && Set(Fighter(0) + kY, 0.5f));
                Tick(300);
            }

            void WinBoss()
            {
                unsigned key = 0;
                Tick(500);
                CHECK(Game.Read(Fighter(1) + kKey, &key, 4) && Set(Fighter(1) + kHealth, key ^ 10));
                Game.Say("shoot");
                Tick(4000);
            }

            void WinHive()
            {
                for (int shot = 0; shot < 30 && Place() < kAfterHive; ++shot)
                {
                    while (Shown("shells") == 0)
                        Tick(100);
                    Game.Say("shoot");
                    Tick(100);
                    for (const std::uint64_t bug : Ring())
                        CHECK(Set(bug + kHealth, 0));
                    Tick(400);
                }
            }

            void WinOwl()
            {
                for (const int bug : { 1, 2 })
                    CHECK(Set(Fighter(bug) + kHealth, 10));
                for (int shot = 0; shot < 2; ++shot)
                {
                    Game.Say("shoot");
                    Tick(10);
                    DropTheirs();
                    Tick(1500);
                }
                CHECK_EQ(Place(), kPlayOwl + 3);
                WalkTo(37.0);
            }

            // Their shots are not in the air any more.
            void DropTheirs()
            {
                for (std::uint64_t i = 0; i < Tutorial::kShots; ++i)
                {
                    const std::uint64_t at = World() + kShotList + i * kShotSize + kShotSide;
                    int side = 0;
                    if (Game.Read(at, &side, 4) && side == 2)
                        CHECK(Set(at, 0));
                }
            }

            TutorialProcess Game;

        private:
            std::uint64_t FindAnchor() const
            {
                for (const TutorialProcess::Section& section : Game.Sections())
                {
                    if (!section.Writable)
                        continue;
                    std::vector<std::uint64_t> cells(section.Size / 8);
                    Game.Read(section.Base, cells.data(), cells.size() * 8);
                    for (std::size_t i = 0; i < cells.size(); ++i)
                    {
                        std::uint64_t you = 0;
                        int side = 0;
                        float walk = 0.0f;
                        if (cells[i] > 0x10000 && Game.Read(cells[i], &you, 8) && you > 0x10000 && Game.Read(you + kSide, &side, 4) && side == 1 && Game.Read(you + kWalk, &walk, 4) && walk == 8.0f)
                            return section.Base + i * 8;
                    }
                }
                return 0;
            }

            std::uint64_t m_anchor = 0;
            std::vector<std::uint64_t> m_functions;
        };

        // A learner: the game and the engine that has it open.
        class Learner final
        {
        public:
            explicit Learner(const std::filesystem::path& program) : Hero(program), m_core(std::make_unique<Engine>(m_settings))
            {
                m_settings.ScanMapped = false;
                // ∑ A program that has just been built starts slowly, and before it runs it has no list of modules to open.
                Hero.Game.Say("place");
                const Status opened = m_core->OpenProcess(MakeProcessId(Hero.Game.Id()));
                CHECK_MSG(opened.Ok(), opened.Text);
            }

            Engine& Core() { return *m_core; }

            void Pause(int milliseconds)
            {
                const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
                do
                {
                    Core().Tick();
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                } while (std::chrono::steady_clock::now() < until);
            }

            bool Scan(Scan::ValueType type, const std::string& value, bool first, Scan::Compare mode = Scan::Compare::Exact)
            {
                Scan::ScanOptions options;
                options.Type = type;
                options.Mode = mode;
                options.Value = value;
                if (!Core().Scanner().Start(Core().Process(), options, first).Ok())
                    return false;
                for (int i = 0; i < 6000 && !Core().Scanner().Poll(); ++i)
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                return Core().Scanner().LastError().Ok();
            }

            // Scans for the number of the picture, lets it change and scans again until one address is left.
            std::uint64_t FindShown(const std::string& name, Scan::ValueType type, const std::function<void()>& change)
            {
                CHECK(Scan(type, Hero.ShownText(name), true));
                for (int i = 0; i < 6 && Core().Scanner().Count() > 1; ++i)
                {
                    change();
                    CHECK(Scan(type, Hero.ShownText(name), false));
                }
                Scan::ScanRecord record;
                const bool found = Core().Scanner().Count() == 1 && Core().Scanner().Record(0, record);
                CHECK_MSG(found, name + ": " + std::to_string(Core().Scanner().Count()) + " addresses left");
                Core().Scanner().Reset();
                return found ? record.Address : 0;
            }

            // The instructions that touch the address (or the addresses the instruction touches) while the game does something.
            std::vector<Debug::WatchEntry> Watch(Debug::WatchKind kind, std::uint64_t address, const std::function<void()>& play)
            {
                int id = 0;
                const Status attached = Core().EnsureDebugger();
                CHECK_MSG(attached.Ok(), attached.Text);
                const Status started = Core().Debugger().StartWatch(kind, address, kind == Debug::WatchKind::Writes ? 4 : 1, id);
                CHECK_MSG(started.Ok(), started.Text);
                Pause(50);
                play();
                Pause(100);
                Debug::Watch watch;
                Core().Debugger().CopyWatch(id, watch);
                Core().Debugger().RemoveWatch(id);
                const Status detached = Core().DetachDebugger();
                CHECK_MSG(detached.Ok(), detached.Text);
                return watch.Entries;
            }

            std::uint64_t OnlyWriter(std::uint64_t address, const std::function<void()>& play)
            {
                const std::vector<Debug::WatchEntry> writers = Watch(Debug::WatchKind::Writes, address, play);
                CHECK_MSG(writers.size() == 1, std::to_string(writers.size()) + " instructions write to the address");
                const auto task = Hero.Game.FindSection(".task");
                const std::uint64_t writer = writers.empty() ? 0 : writers.front().Instruction;
                CHECK(task && writer >= task->Base && writer < task->Base + task->Size);
                return writer;
            }

            std::string Bytes(std::uint64_t address, std::size_t size)
            {
                std::string text = "db";
                std::vector<std::uint8_t> bytes(size);
                CHECK(Core().Process()->ReadExact(address, bytes.data(), size));
                for (const std::uint8_t byte : bytes)
                    text += " " + Hex(byte, 2);
                return text;
            }

            Disasm::Instruction Read(std::uint64_t address) { return Core().Disassembler().Read(*Core().Process(), address, nullptr); }

            // Replace with Code That Does Nothing.
            void Nop(std::uint64_t instruction)
            {
                const std::vector<std::uint8_t> nops(static_cast<std::size_t>(Read(instruction).Length), 0x90);
                CHECK(Core().Process()->Write(instruction, nops).Ok());
            }

            Table::MemoryRecord& Freeze(const std::string& address, std::vector<std::string> offsets, const std::string& value)
            {
                Table::MemoryRecord& record = Core().Table().AddValue("frozen", address, Scan::ValueType::FourBytes);
                record.Offsets = std::move(offsets);
                Core().ResolveRecord(record);
                CHECK_MSG(Core().WriteRecord(record, value).Ok() && Core().SetActive(record, true).Ok(), record.AddressError);
                return record;
            }

            Player Hero;

        private:
            Settings m_settings;
            std::unique_ptr<Engine> m_core;
        };

        void ShootFor(Player& hero, int milliseconds)
        {
            hero.Hold("shoot", milliseconds);
        }

        // The shells: the number is found and frozen; the code that takes a shell does nothing; the shield is small.
        void LearnShells(const std::filesystem::path& program)
        {
            {
                Learner learner(program);
                Player& hero = learner.Hero;
                hero.GoTo(1);
                const auto shoot = [&] {
                    hero.Game.Say("shoot");
                    hero.Tick(400);
                };
                const std::uint64_t shells = learner.FindShown("shells", Scan::ValueType::FourBytes, shoot);
                learner.Freeze(Hex(shells), {}, "5");
                for (int i = 0; i < 12 && hero.Place() == kPlay1; ++i)
                {
                    shoot();
                    learner.Pause(120);
                }
                hero.Tick(1500);
                CHECK_EQ(hero.Place(), kText2);
            }
            {
                Learner learner(program);
                Player& hero = learner.Hero;
                hero.GoTo(1);
                const auto shoot = [&] {
                    hero.Game.Say("shoot");
                    hero.Tick(400);
                };
                const std::uint64_t shells = learner.FindShown("shells", Scan::ValueType::FourBytes, shoot);
                hero.Tick(5000);
                learner.Nop(learner.OnlyWriter(shells, shoot));
                ShootFor(hero, 5000);
                CHECK_EQ(hero.Place(), kText2);
            }
        }

        // Two against one: the code that takes health is found, a number that is the same for both opponents, and a script that compares it.
        void LearnTwo(const std::filesystem::path& program)
        {
            Learner learner(program);
            Player& hero = learner.Hero;
            hero.GoTo(kTwo);
            CHECK(learner.Scan(Scan::ValueType::FourBytes, "100", true));
            hero.Game.Say("shoot");
            hero.Tick(100);
            const auto wait = [&] { hero.Tick(1100); };
            wait();
            CHECK(learner.Scan(Scan::ValueType::FourBytes, hero.ShownText("health"), false));
            Scan::ScanRecord record;
            wait();
            CHECK(learner.Scan(Scan::ValueType::FourBytes, hero.ShownText("health"), false));
            CHECK_MSG(learner.Core().Scanner().Count() == 1 && learner.Core().Scanner().Record(0, record), std::to_string(learner.Core().Scanner().Count()) + " addresses left");
            const std::uint64_t health = record.Address;
            learner.Core().Scanner().Reset();
            const std::uint64_t damage = learner.OnlyWriter(health, wait);
            const Disasm::Instruction takes = learner.Read(damage);
            CHECK_MSG(takes.Mnemonic == "sub" && takes.Memory.Written, takes.Text());

            const std::vector<Debug::WatchEntry> hit = learner.Watch(Debug::WatchKind::InstructionAccesses, damage, [&] {
                hero.Game.Say("shoot");
                hero.Tick(600);
                hero.Hold("left", 20);
                hero.Game.Say("shoot");
                hero.Tick(600);
            });
            std::vector<std::uint64_t> others;
            for (const Debug::WatchEntry& entry : hit)
            {
                if (entry.Accessed != health)
                    others.push_back(entry.Accessed);
            }
            CHECK_MSG(hit.size() == 3 && others.size() == 2, std::to_string(hit.size()) + " addresses");
            if (others.size() != 2)
                return;
            std::uint64_t tells = 0;
            int mine = 0;
            for (std::uint64_t offset = 0; offset + kHealth < kFighterSize; offset += 4)
            {
                int values[3] = {};
                CHECK(hero.Game.Read(health + offset, &values[0], 4) && hero.Game.Read(others[0] + offset, &values[1], 4) && hero.Game.Read(others[1] + offset, &values[2], 4));
                if (values[0] != values[1] && values[1] == values[2] && values[1] != 0 && !tells)
                {
                    tells = offset;
                    mine = values[0];
                }
            }
            CHECK_EQ(tells, kSide - kHealth);
            CHECK_EQ(mine, 1);

            const Disasm::Instruction next = learner.Read(takes.Next());
            const std::string at = Hex(damage);
            Table::MemoryRecord& script = learner.Core().Table().AddScript("only they are hurt",
                "[ENABLE]\nalloc(newmem,$100," + at + ")\nlabel(skip)\nlabel(back)\nnewmem:\n  cmp dword ptr [rcx+" + Hex(kHealth + tells) + "]," + std::to_string(mine) + "\n  je skip\n  " +
                    learner.Bytes(damage, static_cast<std::size_t>(takes.Length)) + "\nskip:\n  " + learner.Bytes(takes.Next(), static_cast<std::size_t>(next.Length)) + "\n  jmp back\n" + at +
                    ":\n  jmp newmem\n  nop 5\nback:\n[DISABLE]\n" + at + ":\n  " + learner.Bytes(damage, static_cast<std::size_t>(takes.Length + next.Length)) + "\ndealloc(newmem)\n");
            const Status enabled = learner.Core().SetActive(script, true);
            CHECK_MSG(enabled.Ok(), enabled.Text);
            hero.Hold("right", 20);
            ShootFor(hero, 20000);
            CHECK_EQ(hero.Place(), kPlayTwo + 2);
            hero.Hold("left", 20);
            ShootFor(hero, 20000);
            CHECK_EQ(hero.Place(), kAfterTwo);
            const Status disabled = learner.Core().SetActive(script, false);
            CHECK_MSG(disabled.Ok(), disabled.Text);
            CHECK_EQ(hero.Game.Say("next"), std::string("ok"));
        }

        // The locked door, three ways: another place, a stronger jump, guards who do nothing.
        void LearnDoor(const std::filesystem::path& program)
        {
            {
                Learner learner(program);
                Player& hero = learner.Hero;
                hero.GoTo(kDoorLevel);
                const std::uint64_t x = learner.FindShown("x", Scan::ValueType::Float, [&] { hero.Hold("right", 170); });
                hero.LightFive();
                CHECK_EQ(hero.Place(), kPlayDoor + 31);
                float place[2] = {};
                CHECK(hero.Game.Read(x, place, sizeof(place)) && std::fabs(place[0] - hero.Shown("x")) < 0.01 && std::fabs(place[1] - hero.Shown("y")) < 0.01);
                Table::MemoryRecord& y = learner.Core().Table().AddValue("y", Hex(x + 4), Scan::ValueType::Float);
                Table::MemoryRecord& over = learner.Core().Table().AddValue("x", Hex(x), Scan::ValueType::Float);
                CHECK(learner.Core().WriteRecord(over, "30").Ok() && learner.Core().WriteRecord(y, "13").Ok());
                hero.Tick(1000);
                CHECK_EQ(hero.Place(), kPlayDoor + 63);
                hero.WalkTo(37.0);
                hero.Tick(1500);
                CHECK_EQ(hero.Game.Say("state"), std::string("text 3"));
                CHECK_EQ(hero.Game.Say("next"), std::string("ok"));
            }
            {
                Player hero(program);
                hero.GoTo(kDoorLevel);
                hero.LightFive();
                CHECK(hero.Set(hero.Fighter(0) + kJump, 26.0f));
                hero.JumpTo(17.8, 30.0);
                CHECK_EQ(hero.Place(), kPlayDoor + 63);
            }
            {
                Learner learner(program);
                Player& hero = learner.Hero;
                hero.GoTo(kDoorLevel);
                hero.LightFive();
                const auto intoGuard = [&] {
                    hero.WalkTo(17.8);
                    hero.Game.Say("jump");
                    hero.Hold("right", 600);
                };
                const std::uint64_t caught = learner.OnlyWriter(hero.Fighter(0) + kHealth, intoGuard);
                CHECK_MSG(hero.Shown("x") < 8.0 && hero.Place() == kPlayDoor + 31, "a guard brings the player back to the start and leaves the lamps");
                learner.Nop(caught);
                hero.LightFive();
                hero.JumpTo(17.8, 22.5);
                CHECK_EQ(hero.Shown("y"), 10.0);
                hero.JumpTo(24.2, 29.0);
                CHECK_EQ(hero.Place(), kPlayDoor + 63);
            }
        }

        // The scrambled shield, two ways: the number is found by what it does, and read with its key; the code mixes nothing with the key.
        void LearnBoss(const std::filesystem::path& program)
        {
            {
                Learner learner(program);
                Player& hero = learner.Hero;
                hero.GoTo(kBoss);
                // ∑ The same line last before every scan: what was said to the program is in its memory as well.
                const auto hit = [&] {
                    hero.Game.Say("shoot");
                    hero.Tick(1500);
                    hero.Tick(300);
                };
                CHECK(learner.Scan(Scan::ValueType::FourBytes, "", true, Scan::Compare::Unknown));
                for (int round = 0; round < 3; ++round)
                {
                    hit();
                    CHECK(learner.Scan(Scan::ValueType::FourBytes, "", false, Scan::Compare::Changed));
                    hero.Hold("left", 150);
                    hero.Hold("right", 150);
                    hero.Tick(300);
                    CHECK(learner.Scan(Scan::ValueType::FourBytes, "", false, Scan::Compare::Unchanged));
                }
                // The hint: of the few that are left, two lie close together and are almost the same number.
                std::vector<std::uint64_t> pair;
                const std::uint64_t left = learner.Core().Scanner().Count();
                CHECK_MSG(left >= 2 && left <= 20, std::to_string(left) + " addresses left");
                std::uint64_t last = 0;
                std::uint32_t before = 0;
                for (std::uint64_t i = 0; i < std::min<std::uint64_t>(left, 20); ++i)
                {
                    Scan::ScanRecord record;
                    std::uint32_t value = 0;
                    CHECK(learner.Core().Scanner().Record(i, record) && hero.Game.Read(record.Address, &value, 4));
                    if (record.Address - last < 0x40 && value >> 8 != 0 && value >> 8 == before >> 8)
                        pair = { last, record.Address };
                    last = record.Address;
                    before = value;
                }
                learner.Core().Scanner().Reset();
                CHECK_EQ(pair.size(), std::size_t{ 2 });
                if (pair.size() != 2)
                    return;
                CHECK_EQ(hero.Shown("shield"), 100.0);
                while (hero.Shown("shells") != 5)
                    hit();
                // Above the instruction that writes the number stands the xor, above that the key goes to the other address.
                const std::uint64_t writer = learner.OnlyWriter(pair[0], hit);
                const std::uint64_t start = hero.Function(kScramble);
                const Disasm::Instruction key = learner.Read(start);
                const Disasm::Instruction mixes = learner.Read(key.Next());
                CHECK_MSG(mixes.Mnemonic == "xor" && mixes.Next() == writer, mixes.Text());
                CHECK_EQ(learner.OnlyWriter(pair[1], hit), start);
                std::uint32_t with = 0;
                CHECK(hero.Game.Read(pair[1], &with, 4));
                Table::MemoryRecord& record = learner.Core().Table().AddValue("number", Hex(pair[0]), Scan::ValueType::FourBytes);
                CHECK(learner.Core().WriteRecord(record, std::to_string(static_cast<std::int32_t>(with ^ 10))).Ok());
                CHECK_EQ(hero.Shown("shield"), 10.0);
                hero.Game.Say("shoot");
                hero.Tick(1500);
                CHECK_EQ(hero.Game.Say("state"), std::string("text 5"));
            }
            Player hero(program);
            hero.GoTo(kBoss);
            // mov edx,r8d instead of xor edx,r8d: number and key are the same.
            hero.Patch(hero.Function(kScramble) + 4, { 0x44, 0x89, 0xC2 });
            hero.Game.Say("shoot");
            hero.Tick(1500);
            CHECK_EQ(hero.Place(), kAfterBoss);
        }

        // A script at the damage that runs this code before it. The label skip lies behind the damage.
        Table::MemoryRecord& Hook(Learner& learner, const char* name, const std::string& code)
        {
            const std::uint64_t damage = learner.Hero.Function(kDamage);
            const Disasm::Instruction takes = learner.Read(damage);
            const Disasm::Instruction next = learner.Read(takes.Next());
            CHECK_EQ(takes.Length + next.Length, 10);
            const std::string at = Hex(damage);
            Table::MemoryRecord& script = learner.Core().Table().AddScript(name,
                "[ENABLE]\nalloc(newmem,$100," + at + ")\nlabel(next)\nlabel(skip)\nlabel(back)\nnewmem:\n" + code + "  " + learner.Bytes(damage, static_cast<std::size_t>(takes.Length)) + "\nskip:\n  " +
                    learner.Bytes(takes.Next(), static_cast<std::size_t>(next.Length)) + "\n  jmp back\n" + at + ":\n  jmp newmem\n  nop 5\nback:\n[DISABLE]\n" + at + ":\n  " +
                    learner.Bytes(damage, static_cast<std::size_t>(takes.Length + next.Length)) + "\ndealloc(newmem)\n");
            const Status enabled = learner.Core().SetActive(script, true);
            CHECK_MSG(enabled.Ok(), enabled.Text);
            return script;
        }

        constexpr const char* kRound = "  mov rax,rcx\nnext:\n  mov dword ptr [rax+10],0\n  mov rax,[rax+38]\n  cmp rax,rcx\n  jne next\n";

        // The hive, two ways: a script goes round the ring, or five pointers hold the health of all.
        void LearnHive(const std::filesystem::path& program)
        {
            {
                Learner learner(program);
                Player& hero = learner.Hero;
                hero.GoTo(kHive);
                const std::vector<Debug::WatchEntry> hit = learner.Watch(Debug::WatchKind::InstructionAccesses, hero.Function(kDamage), [&] {
                    hero.Game.Say("shoot");
                    hero.Tick(2500);
                });
                CHECK_MSG(hit.size() == 1, std::to_string(hit.size()) + " addresses");
                if (hit.empty())
                    return;
                // The bug has long moved, but what it was made of is still there.
                const std::uint64_t bug = hit.front().Accessed - kHealth;
                CHECK(bug != hero.Ring()[0]);
                std::uint64_t next = bug;
                int count = 0;
                do
                {
                    int side = 0;
                    CHECK(hero.Game.Read(next + kSide, &side, 4) && side == 2 && hero.Game.Read(next + kNext, &next, 8));
                } while (++count < 10 && next != bug);
                CHECK_EQ(count, 5);
                Hook(learner, "the whole ring", kRound);
                hero.Tick(4000);
                for (int round = 1; round <= 3; ++round)
                {
                    hero.Game.Say("shoot");
                    hero.Tick(1000);
                    CHECK_EQ(hero.Place(), kPlayHive + round);
                }
                CHECK_EQ(hero.Game.Say("state"), std::string("text 6"));
            }
            Learner learner(program);
            Player& hero = learner.Hero;
            hero.GoTo(kHive);
            // The hint: the shells lead to the pointer to the world.
            Scan::PointerResults paths;
            const Status scanned = Scan::ScanPointers(Scan::ProcessPointerSource(learner.Core().Process(), {}), { .Target = hero.Fighter(0) + kMagazine, .MaxLevel = 2 }, paths);
            CHECK_MSG(scanned.Ok(), scanned.Text);
            const auto module = learner.Core().Process()->FindModule("Manifold-Tutorial-Game.exe");
            CHECK(module.has_value());
            bool world = false;
            for (std::uint64_t i = 0; i < std::min<std::uint64_t>(paths.Count(), 100); ++i)
            {
                Scan::PointerPath path;
                world = world || (paths.Read(i, path) && path.Count == 2 && path.Offsets[0] == 0 && path.Offsets[1] == kMagazine && module && module->Base + path.ModuleOffset == hero.Anchor());
            }
            CHECK_MSG(world, std::to_string(paths.Count()) + " paths to the shells");
            std::vector<std::string> offsets{ Hex(kFirst) };
            for (int bug = 0; bug < 5; ++bug)
            {
                offsets.push_back(Hex(kHealth));
                learner.Freeze(Hex(hero.Anchor()), offsets, "0");
                offsets.back() = Hex(kNext);
            }
            for (int i = 0; i < 40 && hero.Place() < kAfterHive; ++i)
            {
                learner.Pause(120);
                hero.Game.Say("shoot");
                hero.Tick(350);
            }
            CHECK_EQ(hero.Place(), kAfterHive);
        }

        // The owl: who reads the code is found, her note is never written, and a script asks for the third side as well.
        void LearnOwl(const std::filesystem::path& program)
        {
            constexpr const char* kOnlyThem = "  cmp dword ptr [rcx+18],2\n  jne skip\nnext:\n";
            {
                Learner learner(program);
                Player& hero = learner.Hero;
                hero.GoTo(kOwl);
                const std::uint64_t damage = hero.Function(kDamage);
                const std::uint64_t inspect = hero.Function(kInspect);
                const std::vector<Debug::WatchEntry> readers = learner.Watch(Debug::WatchKind::Accesses, damage, [&] { hero.Tick(2000); });
                CHECK_MSG(readers.size() == 1 && readers.front().Instruction > inspect, std::to_string(readers.size()) + " instructions read the code");
                // A breakpoint in a debug register leaves the code as it is. An int3 is a change too: she takes it out, and everyone starts again.
                for (const bool int3 : { false, true })
                {
                    const std::uint64_t you = hero.Fighter(0);
                    std::uint8_t first = 0;
                    learner.Core().Options().UseHardwareExecuteBreakpoints = !int3;
                    learner.Watch(Debug::WatchKind::InstructionAccesses, damage, [&] {
                        CHECK_EQ(learner.Core().Debugger().FreeHardwareSlots(), int3 ? 4 : 3);
                        hero.Tick(1500);
                        CHECK(hero.Game.Read(damage, &first, 1));
                    });
                    CHECK_EQ(first, 0x29);
                    CHECK_MSG((hero.Fighter(0) != you) == int3, int3 ? "the owl does not see an int3" : "the owl sees a breakpoint in a debug register");
                }
                // Her note, somewhere below the instruction that reads.
                std::uint64_t note = inspect;
                while (learner.Read(note).Mnemonic != "ret" && !(learner.Read(note).Mnemonic == "mov" && learner.Read(note).Memory.Written && learner.Read(note).Length == 7))
                    note = learner.Read(note).Next();
                learner.Nop(note);
                const std::uint64_t before = hero.Fighter(0);
                Table::MemoryRecord& script = Hook(learner, "only they are hurt", kOnlyThem);
                hero.Tick(3000);
                CHECK_MSG(hero.Fighter(0) == before, "the owl does not sleep");
                ShootFor(hero, 25000);
                CHECK_EQ(hero.Place(), kPlayOwl + 3);
                CHECK(hero.Shown("health") == 100 && hero.Shown("pip") == 100);
                hero.WalkTo(37.0);
                CHECK_EQ(hero.Game.Say("state"), std::string("end"));
                CHECK_EQ(hero.Game.Say("next"), std::string("refused"));
                CHECK(learner.Core().SetActive(script, false).Ok());
            }
            // Or she reads the same line for ever.
            Learner learner(program);
            Player& hero = learner.Hero;
            hero.GoTo(kOwl);
            // Where she does not come to the damage before the value is written back.
            learner.Freeze(Hex(hero.Anchor()), { Hex(kOwlAt) }, std::to_string(hero.Function(kLand) - hero.Function(kFire)));
            learner.Pause(120);
            const std::uint64_t before = hero.Fighter(0);
            Hook(learner, "only they are hurt", kOnlyThem);
            for (const int bug : { 1, 2 })
                CHECK(hero.Set(hero.Fighter(bug) + kHealth, 10));
            hero.Game.Say("hold shoot");
            for (int i = 0; i < 60 && hero.Place() < kPlayOwl + 3; ++i)
            {
                learner.Pause(110);
                hero.Tick(90);
            }
            hero.Game.Say("release shoot");
            CHECK(hero.Place() == kPlayOwl + 3 && hero.Fighter(0) == before);
        }

        // Someone who shoots without a pause at whoever is weaker, and jumps.
        void PlayFair(Player& hero, int seconds)
        {
            hero.Game.Say("hold shoot");
            for (int i = 0; i < seconds * 3 && hero.Place() < kAfterTwo; ++i)
            {
                hero.Hold(hero.Shown("left") < hero.Shown("right") ? "left" : "right", 20);
                hero.Game.Say("jump");
                hero.Tick(310);
            }
            hero.Game.Say("release shoot");
        }

        void FairPlayLoses(const std::filesystem::path& program)
        {
            Player hero(program);
            hero.GoTo(1);
            for (int minute = 0; minute < 5; ++minute)
                ShootFor(hero, 60000);
            CHECK_EQ(hero.Place(), kPlay1);
            hero.Game.Say("restart");
            hero.Win(kShells);
            hero.Game.Say("next");

            // The last platform is higher than any jump, and every jump from every platform misses it.
            hero.LightFive();
            const int five = hero.Place();
            CHECK_EQ(five, kPlayDoor + 31);
            float jump = 0.0f;
            float gravity = 0.0f;
            CHECK(hero.Game.Read(hero.Fighter(0) + kJump, &jump, 4) && hero.Game.Read(hero.Fighter(0) + kGravity, &gravity, 4));
            CHECK(8.0f + jump * jump / (2.0f * gravity) < 12.0f);
            double highest = 0.0;
            for (const auto& [left, right, top] : std::vector<std::array<float, 3>>{ { 7, 11, 2 }, { 1, 5, 4 }, { 7, 11, 6 }, { 14, 18, 4 }, { 14, 18, 8 } })
            {
                for (float x = left; x <= right; x += 0.5f)
                {
                    for (const char* side : { "left", "right" })
                    {
                        const std::uint64_t you = hero.Fighter(0);
                        CHECK(hero.Set(you + kX, x) && hero.Set(you + kY, top));
                        hero.Tick(static_cast<int>(x * 130.0f));
                        hero.Game.Say(std::string("hold ") + side);
                        hero.Game.Say("hold jump");
                        for (int i = 0; i < 14; ++i)
                        {
                            hero.Tick(100);
                            highest = std::max(highest, hero.Shown("y"));
                        }
                        hero.Game.Say("release jump");
                        hero.Game.Say(std::string("release ") + side);
                    }
                }
            }
            CHECK_EQ(hero.Place(), five);
            CHECK_MSG(highest > 9.0 && highest < 12.0, "highest place " + std::to_string(highest));
            hero.Game.Say("restart");
            hero.Win(kDoorLevel);
            hero.Game.Say("next");

            PlayFair(hero, 240);
            CHECK(hero.Place() >= kPlayTwo && hero.Place() < kAfterTwo);
            // Both down to the last hit before they get angry, then everything at once.
            for (int round = 0; round < 8; ++round)
            {
                hero.Game.Say("restart");
                for (const char* side : { "right", "left" })
                {
                    hero.Hold(side, 20);
                    for (int i = 0; i < 3; ++i)
                    {
                        while (hero.Shown("shells") == 0)
                            hero.Tick(100);
                        hero.Game.Say("shoot");
                        hero.Tick(360);
                    }
                }
                ShootFor(hero, 1500);
                hero.Hold("right", 20);
                ShootFor(hero, 4000);
                CHECK(hero.Place() >= kPlayTwo && hero.Place() < kAfterTwo);
            }
            hero.Game.Say("restart");
            hero.WinTwo();
            hero.Game.Say("next");

            // The king, from afar and from so near that no shot has to fly.
            for (const double x : { 3.0, 17.0 })
            {
                hero.WalkTo(x);
                for (int minute = 0; minute < 2; ++minute)
                    ShootFor(hero, 60000);
                CHECK_MSG(hero.Place() == kPlayBoss || hero.Place() == kPlayBoss + 1, hero.Game.Say("state"));
            }
            hero.Game.Say("restart");
            hero.Win(kBoss);
            hero.Game.Say("next");
            for (const double x : { 3.0, 14.0 })
            {
                hero.WalkTo(x);
                for (int minute = 0; minute < 2; ++minute)
                    ShootFor(hero, 60000);
                CHECK_EQ(hero.Place(), kPlayHive);
            }
            hero.Game.Say("restart");
            hero.Win(kHive);
            hero.Game.Say("next");
            // Shooting from the start, shooting on the run to the door and away from it.
            for (int i = 0; i < 40; ++i)
            {
                hero.Game.Say("hold shoot");
                hero.Hold(i % 3 == 1 ? "left" : "right", i % 3 == 0 ? 20 : 2500);
                hero.Tick(1500);
                hero.Game.Say("release shoot");
                CHECK_MSG(hero.Place() == kPlayOwl, hero.Game.Say("state"));
                CHECK(hero.Shown("first") >= 55 && hero.Shown("second") >= 55);
                hero.Game.Say("restart");
            }
            // Nobody has to shoot for the way to the door, but it stays locked.
            hero.WalkTo(37.0);
            hero.Tick(3000);
            CHECK(hero.Place() == kPlayOwl && hero.Shown("pipx") > 32.0);
        }

        // What helps against a single hit does not help against an angry one, and code that does nothing protects them as well.
        void HalfWaysLose(const std::filesystem::path& program)
        {
            {
                Learner learner(program);
                Player& hero = learner.Hero;
                hero.GoTo(kTwo);
                const std::uint64_t anchor = hero.Anchor();
                learner.Freeze(Hex(anchor), { "0", Hex(kHealth) }, "100");
                learner.Freeze(Hex(anchor), { "0", Hex(kMagazine) }, "5");
                std::uint64_t before = 0;
                CHECK(hero.Game.Read(anchor, &before, 8));
                hero.Game.Say("hold shoot");
                int fell = 0;
                for (int i = 0; i < 60; ++i)
                {
                    std::uint64_t now = 0;
                    hero.Hold(hero.Shown("left") < 56 || hero.Shown("right") >= 56 ? "right" : "left", 20);
                    hero.Tick(180);
                    learner.Pause(110);
                    CHECK(hero.Game.Read(anchor, &now, 8));
                    fell += now != before;
                    before = now;
                }
                CHECK_MSG(hero.Place() >= kPlayTwo && hero.Place() < kAfterTwo && fell >= 2, "place " + std::to_string(hero.Place()) + ", shot down " + std::to_string(fell) + " times");
            }
            Player hero(program);
            hero.GoTo(kTwo);
            const unsigned char takes[] = { 0x29, 0x51, 0x10 };
            const unsigned char nops[] = { 0x90, 0x90, 0x90 };
            const std::uint64_t damage = hero.Game.Find(".task", takes, sizeof(takes));
            CHECK(damage && hero.Game.Write(damage, nops, sizeof(nops)));
            ShootFor(hero, 60000);
            CHECK(hero.Place() == kPlayTwo && hero.Shown("health") == 100 && hero.Shown("right") == 100);
            CHECK(hero.Game.Write(damage, takes, sizeof(takes)));
            // An empty target is not a shot target.
            Player shooter(program);
            shooter.GoTo(1);
            CHECK(shooter.Set(shooter.Fighter(1) + kHealth, 0));
            shooter.Tick(5000);
            CHECK_EQ(shooter.Place(), kPlay1);
        }

        // What won the levels before does not win these.
        void OldTricksLose(const std::filesystem::path& program)
        {
            const auto boss = [](Player& hero, const char* what) { CHECK_MSG(hero.Place() == kPlayBoss || hero.Place() == kPlayBoss + 1, std::string(what) + ": " + hero.Game.Say("state")); };
            // The king's pause frozen at nothing and at something.
            for (const char* pause : { "0", "0.2" })
            {
                Learner learner(program);
                Player& hero = learner.Hero;
                hero.GoTo(kBoss);
                Table::MemoryRecord& wait = learner.Core().Table().AddValue("pause", Hex(hero.Anchor()), Scan::ValueType::Float);
                wait.Offsets = { Hex(kFirst), Hex(kWait) };
                learner.Core().ResolveRecord(wait);
                CHECK(learner.Core().WriteRecord(wait, pause).Ok() && learner.Core().SetActive(wait, true).Ok());
                hero.WalkTo(17.0);
                hero.Game.Say("hold shoot");
                for (int i = 0; i < 30; ++i)
                {
                    learner.Pause(110);
                    hero.Tick(90);
                }
                boss(hero, "a frozen pause");
            }
            {
                // No shell is taken and no pause begins, and the shots do not have to fly.
                Player hero(program);
                hero.GoTo(kBoss);
                hero.Patch(hero.Function(kFire), std::vector<std::uint8_t>(10, 0x90));
                hero.WalkTo(17.0);
                ShootFor(hero, 20000);
                boss(hero, "fast shots");
                // The shield is not written any more.
                const std::uint64_t scramble = hero.Function(kScramble);
                hero.Game.Say("restart");
                hero.Patch(scramble, { 0xC3 });
                ShootFor(hero, 20000);
                boss(hero, "code that does nothing");
                CHECK_EQ(hero.Shown("shield"), 100.0);
                // The number without the key in it, and the plain number where the mixed one belongs: both are noticed.
                hero.Patch(scramble, { 0x44 });
                for (const std::uint32_t plain : { 0u, 1u, 10u, 100u, 0x80000000u })
                {
                    hero.Game.Say("restart");
                    CHECK(hero.Set(hero.Fighter(1) + kHealth, plain));
                    hero.Tick(20);
                    CHECK_MSG(plain == 100 || hero.Shown("shield") == 100, "he does not notice " + std::to_string(plain));
                    hero.Game.Say("shoot");
                    hero.Tick(1500);
                    boss(hero, "a number without the key");
                }
                hero.Patch(scramble + 4, { 0x90, 0x90, 0x90 });
                ShootFor(hero, 20000);
                boss(hero, "no xor");
            }
            {
                // One who falls with every hit, without a pause between the shots and without an end to the shells.
                Player hero(program);
                hero.GoTo(kHive);
                hero.Patch(hero.Function(kDamage), { 0xC7, 0x41, 0x10, 0, 0, 0, 0, 0xC3 });
                hero.Patch(hero.Function(kFire), std::vector<std::uint8_t>(10, 0x90));
                for (const double x : { 3.0, 14.0 })
                {
                    hero.WalkTo(x);
                    ShootFor(hero, 20000);
                    hero.Hold("left", 20);
                    ShootFor(hero, 20000);
                    CHECK_EQ(hero.Place(), kPlayHive);
                }
                // Four of them are not all, and a ring that is shorter is no hive.
                for (int alive = 0; alive < 5; ++alive)
                {
                    std::vector<std::uint64_t> ring;
                    do
                    {
                        hero.Game.Say("restart");
                        ring = hero.Ring();
                        CHECK_EQ(ring.size(), std::size_t{ 5 });
                    } while (ring.size() != 5);
                    for (int i = 0; i < 5; ++i)
                        CHECK(hero.Set(ring[static_cast<std::size_t>(i)] + kHealth, i == alive ? 100 : 0) && hero.Set(ring[static_cast<std::size_t>(i)] + kX, i == alive ? 20.0f : 9.5f + static_cast<float>(i)));
                    hero.Game.Say("shoot");
                    hero.Tick(300);
                    CHECK_EQ(hero.Place(), kPlayHive);
                }
                // A hive that does not move by itself any more moves with every hit: one shot is one round.
                hero.Game.Say("restart");
                CHECK(hero.Set(hero.World() + kSwap, 900.0f));
                const std::vector<std::uint64_t> rests = hero.Ring();
                hero.Tick(3000);
                CHECK(hero.Ring() == rests);
                for (const std::uint64_t bug : rests)
                    CHECK(hero.Set(bug + kHealth, 0));
                ShootFor(hero, 3000);
                CHECK_EQ(hero.Place(), kPlayHive + 1);
                CHECK(hero.Ring() != rests);
                for (int length = 1; length < 5; ++length)
                {
                    hero.Game.Say("restart");
                    const std::vector<std::uint64_t> ring = hero.Ring();
                    const std::uint64_t you = hero.Fighter(0);
                    CHECK(hero.Set(ring.at(static_cast<std::size_t>(length - 1)) + kNext, ring[0]));
                    for (const std::uint64_t bug : ring)
                        CHECK(hero.Set(bug + kHealth, 0));
                    hero.Game.Say("shoot");
                    hero.Tick(300);
                    CHECK(hero.Place() == kPlayHive && hero.Fighter(0) != you);
                }
            }
            {
                // The owl puts back what was changed, in every function, and everyone starts again.
                Player hero(program);
                hero.GoTo(kOwl);
                for (int code = 0; code < kInspect; ++code)
                {
                    const std::uint64_t at = hero.Function(static_cast<Code>(code));
                    const std::uint64_t you = hero.Fighter(0);
                    std::uint8_t old = 0;
                    std::uint8_t now = 0;
                    CHECK(hero.Game.Read(at, &old, 1));
                    hero.Patch(at, { 0xC3 });
                    hero.Tick(1000);
                    CHECK(hero.Game.Read(at, &now, 1));
                    CHECK_MSG(now == old && hero.Fighter(0) != you, "function " + std::to_string(code));
                }
                CHECK_EQ(hero.Place(), kPlayOwl);
            }
            {
                // The script of two against one protects only you, and frozen health comes too late.
                Learner learner(program);
                Player& hero = learner.Hero;
                hero.GoTo(kOwl);
                hero.Patch(hero.Function(kInspect), { 0xC3 });
                Hook(learner, "only I am not hurt", "  cmp dword ptr [rcx+18],1\n  je skip\nnext:\n");
                learner.Freeze(Hex(hero.Anchor()), { "18", Hex(kHealth) }, "100");
                int fell = 0;
                for (int i = 0; i < 12; ++i)
                {
                    const std::uint64_t pip = hero.Fighter(3);
                    learner.Pause(110);
                    ShootFor(hero, 1500);
                    fell += hero.Fighter(3) != pip;
                }
                CHECK_MSG(hero.Place() == kPlayOwl && fell >= 10, "Pip was hit " + std::to_string(fell) + " times, " + hero.Game.Say("state"));
            }
        }

        // Ways that would be simpler than what the levels teach, and scripts of a learner that have to go on working.
        void SimplerWaysLose(const std::filesystem::path& program)
        {
            {
                // Scripts look for code by its bytes: the owl's copy must not be a second place.
                Player hero(program);
                hero.GoTo(kShells);
                std::uint8_t damage[10] = {};
                CHECK(hero.Game.Read(hero.Function(kDamage), damage, sizeof(damage)));
                int places = 0;
                for (const TutorialProcess::Section& section : hero.Game.Sections())
                    places += hero.Game.Find(section.Name, damage, sizeof(damage)) != 0;
                CHECK_EQ(places, 1);
            }
            for (const std::uint8_t shield : { 10, 1 })
            {
                // A shield that is made small before the xor is gone with a hit, whatever small number it is.
                Learner learner(program);
                Player& hero = learner.Hero;
                hero.GoTo(kBoss);
                const std::uint64_t scramble = hero.Function(kScramble);
                const std::uint64_t cave = learner.Core().Process()->Allocate(0x1000, PAGE_EXECUTE_READWRITE, scramble).ValueOr(0);
                std::vector<std::uint8_t> code = { 0xBA, shield, 0, 0, 0, 0x44, 0x89, 0x41, 0x34, 0x44, 0x31, 0xC2, 0x89, 0x51, 0x10, 0xC3 };
                hero.Patch(cave, code);
                const auto away = static_cast<std::int32_t>(cave - (scramble + 5));
                code = { 0xE9, 0, 0, 0, 0 };
                std::memcpy(&code[1], &away, 4);
                hero.Patch(scramble, code);
                hero.Game.Say("hold shoot");
                hero.Tick(2500);
                CHECK_MSG(hero.Place() == kAfterBoss, "a shield of " + std::to_string(shield) + ": " + hero.Game.Say("state"));
            }
            for (const auto& [level, other] : std::vector<std::pair<int, int>>{ { kShells, 1 }, { kTwo, 1 }, { kTwo, 2 }, { kBoss, 1 }, { kOwl, 1 }, { kOwl, 3 } })
            {
                // Nobody else is you: your own health is no shield, and who protects you does not protect Pip.
                Player hero(program);
                hero.GoTo(level);
                const std::uint64_t you = hero.Fighter(0);
                CHECK(hero.Set(hero.World() + static_cast<std::uint64_t>(other) * 8, you) && hero.Set(you + kHealth, 10));
                hero.Game.Say("shoot");
                hero.Tick(1000);
                CHECK_MSG(hero.Place() == kPlays[level] && hero.Fighter(0) != you, "level " + std::to_string(level) + ", other " + std::to_string(other) + ": " + hero.Game.Say("state"));
            }
            {
                // Who freezes the pointer to the first bug comes back to an old hive. Nobody there is still hurt.
                Player hero(program);
                hero.GoTo(kHive);
                const std::vector<std::uint64_t> ring = hero.Ring();
                for (const std::uint64_t bug : ring)
                    CHECK(hero.Set(bug + kHealth, 16));
                hero.Game.Say("shoot");
                hero.Tick(300);
                CHECK(hero.Ring() != ring);
                for (const std::uint64_t bug : ring)
                {
                    int health = 0;
                    CHECK(hero.Game.Read(bug + kHealth, &health, 4));
                    CHECK_MSG(health >= 60, "a bug of the old hive has " + std::to_string(health));
                }
                // It moves without a hit too, and a ring that does not come back to its first bug is no hive.
                const std::vector<std::uint64_t> now = hero.Ring();
                hero.Tick(1100);
                CHECK(hero.Ring() != now);
                const std::vector<std::uint64_t> last = hero.Ring();
                const std::uint64_t you = hero.Fighter(0);
                CHECK(last.size() == 5 && hero.Set(last.at(4) + kNext, last.at(1)));
                hero.Tick(20);
                CHECK(hero.Fighter(0) != you);
            }
            for (const int level : { kTwo, kOwl })
            {
                // Damage that does nothing protects everyone, also those whose health is typed in.
                Player hero(program);
                hero.GoTo(level);
                if (level == kOwl)
                    hero.Patch(hero.Function(kInspect), { 0xC3 });
                hero.Patch(hero.Function(kDamage), { 0x90, 0x90, 0x90 });
                for (const int bug : { 1, 2 })
                    CHECK(hero.Set(hero.Fighter(bug) + kHealth, 0));
                ShootFor(hero, 2000);
                hero.Hold("left", 20);
                ShootFor(hero, 2000);
                CHECK_MSG(hero.Place() == kPlays[level], hero.Game.Say("state"));
            }
            {
                // Nobody is out of the reach of their shots, and the door is on the ground.
                Player hero(program);
                hero.GoTo(kOwl);
                for (const int bug : { 1, 2 })
                    CHECK(hero.Set(hero.Fighter(bug) + kHealth, 10));
                CHECK(hero.Set(hero.Fighter(3) + kY, 900.0f));
                hero.Hold("shoot", 400);
                CHECK(hero.Set(hero.Fighter(0) + kY, 900.0f));
                hero.Hold("right", 6000);
                CHECK_MSG(hero.Place() == kPlayOwl, hero.Game.Say("state"));
                // Two bugs answer, each with a shot at both of you. One who fell does not.
                const auto answers = [&] {
                    hero.Game.Say("restart");
                    for (const int bug : { 1, 2 })
                        CHECK(hero.Set(hero.Fighter(bug) + kHealth, 10));
                    int count[2] = {};
                    for (int& shots : count)
                    {
                        hero.Game.Say("shoot");
                        hero.Tick(10);
                        for (std::uint64_t i = 0; i < Tutorial::kShots; ++i)
                        {
                            int side = 0;
                            shots += hero.Game.Read(hero.World() + kShotList + i * kShotSize + kShotSide, &side, 4) && side == 2;
                        }
                        hero.DropTheirs();
                        hero.Tick(1500);
                    }
                    return count[0] * 10 + count[1];
                };
                CHECK_EQ(answers(), 42);
                CHECK_EQ(hero.Place(), kPlayOwl + 3);
                // In the air before the door is not at the door.
                CHECK(hero.Set(hero.Fighter(0) + kGravity, 0.0f) && hero.Set(hero.Fighter(0) + kY, 5.0f) && hero.Set(hero.Fighter(0) + kX, 37.0f) && hero.Set(hero.Fighter(3) + kX, 35.0f));
                hero.Tick(300);
                CHECK_EQ(hero.Place(), kPlayOwl + 3);
                CHECK(hero.Set(hero.Fighter(0) + kX, 6.0f) && hero.Set(hero.Fighter(0) + kY, 0.0f) && hero.Set(hero.Fighter(0) + kGravity, 32.0f));
                // The door waits for Pip.
                CHECK(hero.Set(hero.Fighter(3) + kX, 3.0f) && hero.Set(hero.Fighter(0) + kX, 37.0f));
                hero.Tick(500);
                CHECK_EQ(hero.Place(), kPlayOwl + 3);
                hero.Tick(5000);
                CHECK_EQ(hero.Place(), kEnd);
            }
            {
                // The script of the hive is still in the list when the owl sleeps.
                Learner learner(program);
                Player& hero = learner.Hero;
                hero.GoTo(kOwl);
                hero.Patch(hero.Function(kInspect), { 0xC3 });
                Hook(learner, "the whole ring", kRound);
                ShootFor(hero, 4000);
                CHECK_MSG(hero.Place() >= kPlayOwl, hero.Game.Say("state"));
            }
        }

        std::string PlaceOf(Player& hero)
        {
            return hero.Game.Say("place");
        }

        // Nothing is won: the place is the old one or none, and Next is refused.
        void Holds(Player& hero, const std::string& start, const std::string& what)
        {
            hero.Tick(20);
            const std::string now = PlaceOf(hero);
            const std::string answer = hero.Game.Say("next");
            CHECK_MSG((now == start || now == "changed") && answer == "refused", "from place " + start + ", " + what + ": place " + now + ", next " + answer);
        }

        // Every value of the program an honest win changes is written into a program that has not won, and small numbers into
        // everything it keeps. The values of the game world are not among them: they lie in memory of their own and are the learner's.
        void FlipsDoNotWin(const std::filesystem::path& program, int level)
        {
            struct Cell
            {
                std::uint64_t Address;
                std::vector<std::uint8_t> Bytes;
            };
            // The object begins with a pointer to its functions, 8 cells before the one to the world, and ends 0x30 after that.
            constexpr std::uint64_t kStateBefore = 0x38;
            constexpr std::uint64_t kStateAfter = 0x30;
            Player winner(program);
            Player cheater(program);
            winner.GoTo(level);
            cheater.GoTo(level);
            const std::string start = PlaceOf(cheater);
            CHECK_EQ(PlaceOf(winner), start);
            std::map<std::uint64_t, std::vector<std::uint8_t>> before;
            for (const TutorialProcess::Section& section : winner.Game.Sections())
            {
                if (section.Writable)
                    before[section.Base].resize(section.Size);
            }
            // ∑ Both pictures of the memory while the program waits for its next line, or the locks and buffers of its console count as changed.
            const auto settle = [&] {
                winner.Game.Say("hold");
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            };
            settle();
            for (auto& [base, bytes] : before)
                CHECK(winner.Game.Read(base, bytes.data(), bytes.size()));
            winner.Win(level);
            settle();

            // Both run from the same file, so the program lies at the same address in both, unless the system moved it in between.
            const std::uint64_t apart = cheater.Anchor() - winner.Anchor();
            std::vector<Cell> cells;
            for (const auto& [base, old] : before)
            {
                std::vector<std::uint8_t> now(old.size());
                CHECK(winner.Game.Read(base, now.data(), now.size()));
                for (const std::size_t size : { 1, 2, 4, 8 })
                {
                    for (std::size_t at = 0; at + size <= now.size(); at += size)
                    {
                        if (std::memcmp(&old[at], &now[at], size) == 0)
                            continue;
                        const std::uint64_t address = base + at + apart;
                        const bool ours = address >= cheater.Anchor() - kStateBefore && address < cheater.Anchor() + kStateAfter;
                        CHECK_MSG(ours, "a value outside of the state object: " + Hex(address - cheater.Anchor()));
                        if (ours)
                            cells.push_back({ address, std::vector<std::uint8_t>(&now[at], &now[at] + size) });
                    }
                }
            }
            const std::size_t changed = cells.size();
            CHECK_MSG(changed > 8, std::to_string(changed) + " values changed");
            for (std::uint64_t at = cheater.Anchor() - kStateBefore; at < cheater.Anchor() + kStateAfter; at += 4)
            {
                for (const std::int32_t number : { 1, 2, std::atoi(start.c_str()) + 1, -1 })
                {
                    const auto* bytes = reinterpret_cast<const std::uint8_t*>(&number);
                    cells.push_back({ at, std::vector<std::uint8_t>(bytes, bytes + 4) });
                }
            }
            for (const Cell& cell : cells)
            {
                std::vector<std::uint8_t> old(cell.Bytes.size());
                CHECK(cheater.Game.Read(cell.Address, old.data(), old.size()) && cheater.Game.Write(cell.Address, cell.Bytes.data(), cell.Bytes.size()));
                Holds(cheater, start, std::to_string(cell.Bytes.size()) + " bytes at the anchor + " + Hex(cell.Address - cheater.Anchor()));
                CHECK(cheater.Game.Write(cell.Address, old.data(), old.size()));
                CHECK_EQ(PlaceOf(cheater), start);
            }
            std::vector<std::uint8_t> whole(kStateBefore + kStateAfter);
            CHECK(cheater.Game.Read(cheater.Anchor() - kStateBefore, whole.data(), whole.size()));
            for (std::size_t i = 0; i < changed; ++i)
                CHECK(cheater.Game.Write(cells[i].Address, cells[i].Bytes.data(), cells[i].Bytes.size()));
            Holds(cheater, start, "everything together");
            // The records of a program that has won, with their salt.
            std::vector<std::uint8_t> won(whole.size());
            CHECK(winner.Game.Read(winner.Anchor() - kStateBefore, won.data(), won.size()));
            CHECK(cheater.Game.Write(cheater.Anchor() - kStateBefore, won.data(), won.size()));
            Holds(cheater, start, "the whole object of the winner");
            CHECK(cheater.Game.Write(cheater.Anchor() - kStateBefore, whole.data(), whole.size()));
            cheater.Tick(20);
            CHECK_EQ(PlaceOf(cheater), start);
            cheater.Game.Say("restart");
            cheater.Tick(1000);
            cheater.Win(level);
            std::printf("  level %d: %d values of an honest win and %d small numbers\n", level, static_cast<int>(changed), static_cast<int>(cells.size() - changed));
        }

        // Where the rules decide about the next place: address and length of the conditional jumps and moves.
        std::vector<std::pair<std::uint64_t, std::size_t>> DecidingJumps(Player& hero, int level)
        {
            const auto text = hero.Game.FindSection(".text");
            const std::uint64_t task = hero.Function(level == kBoss ? kScramble : level == kOwl ? kInspect : kDamage);
            std::vector<std::pair<std::uint64_t, std::size_t>> jumps;
            CHECK(text && task);
            if (!text || !task)
                return jumps;
            std::vector<std::uint8_t> code(text->Size);
            CHECK(hero.Game.Read(text->Base, code.data(), code.size()));
            const Disasm::Disassembler disassembler(true);
            const auto called = [&](std::size_t at) {
                std::int32_t distance = 0;
                std::memcpy(&distance, &code[at + 1], 4);
                return code[at] == 0xE8 ? text->Base + at + 5 + static_cast<std::uint64_t>(static_cast<std::int64_t>(distance)) : 0;
            };
            if (level == kDoorLevel)
            {
                // "Are all lamps lit?", the comparison with a number before the ledger is asked for the next text (mov r8d,...; call).
                const std::uint8_t asks[] = { 0x41, 0xB8, kAfterDoor, 0, 0, 0, 0xE8 };
                const auto found = std::search(code.begin(), code.end(), std::begin(asks), std::end(asks));
                const std::size_t end = static_cast<std::size_t>(found - code.begin());
                CHECK(found != code.end() && end > 64);
                for (std::size_t i = end - 64; found != code.end() && end > 64 && i < end; ++i)
                {
                    const Disasm::Instruction next = disassembler.Decode(text->Base + i + 3, &code[i + 3], 16);
                    if (code[i] == 0x83 && (code[i + 1] & 0xF8) == 0xF8 && next.Mnemonic == "jnz")
                        jumps.emplace_back(next.Address, static_cast<std::size_t>(next.Length));
                }
                return jumps;
            }
            // The rules call the learner's code through the entry that gives the registers back.
            std::uint64_t entry = 0;
            for (std::size_t i = 0; i + 5 < code.size() && entry == 0; ++i)
                entry = called(i) == task ? text->Base + (i & ~std::size_t{ 0xF }) : 0;
            for (std::size_t i = 0; i + 200 < code.size(); ++i)
            {
                const std::uint64_t target = called(i);
                if (target > entry || target + 0x80 <= entry)
                    continue;
                // "Is the one who was hit down?", at once for one of them, from a list for all of the hive. "Is the shield gone?" "Did she find anything?"
                std::vector<Disasm::Instruction> after;
                for (std::size_t at = i + 5; after.size() < 20; at += static_cast<std::size_t>(after.back().Length))
                    after.push_back(disassembler.Decode(text->Base + at, &code[at], code.size() - at));
                const auto asks = [](const Disasm::Instruction& instruction) { return instruction.Mnemonic == "cmp" && instruction.Memory.Present; };
                const bool one = after[0].Memory.Present && after[0].Memory.Displacement == static_cast<std::int64_t>(kHealth);
                if (!(level == kBoss || (level == kHive ? !one && asks(after[1]) : level == kOwl ? asks(after[0]) : one)))
                    continue;
                for (const Disasm::Instruction& instruction : after)
                {
                    const bool jump = instruction.Mnemonic[0] == 'j' && instruction.Mnemonic != "jmp";
                    if (level == kBoss ? instruction.Mnemonic == "cmovz" : jump && (level != kHive || instruction.Mnemonic == "jnle"))
                    {
                        jumps.emplace_back(instruction.Address, static_cast<std::size_t>(instruction.Length));
                        if (level != kHive)
                            break;
                    }
                }
            }
            return jumps;
        }

        // A jump of the rules that does not jump any more wins nothing, neither at once nor after it is put back.
        void PatchesDoNotWin(const std::filesystem::path& program, int level)
        {
            Player hero(program);
            hero.GoTo(level);
            const std::string start = PlaceOf(hero);
            const auto jumps = DecidingJumps(hero, level);
            CHECK_MSG(jumps.size() == (level == kHive ? 5u : 1u), std::to_string(jumps.size()) + " jumps look like the ones of level " + std::to_string(level));
            for (const auto& [jump, length] : jumps)
            {
                const std::vector<std::uint8_t> nops(length, 0x90);
                std::vector<std::uint8_t> old(length);
                CHECK(hero.Game.Read(jump, old.data(), old.size()));
                const auto act = [&] {
                    if (level == kDoorLevel)
                        CHECK(hero.Set(hero.Fighter(0) + kX, 37.0f));
                    ShootFor(hero, 1500);
                    hero.Tick(level == kBoss ? 1000 : 0);
                };
                CHECK(hero.Game.Write(jump, nops.data(), nops.size()));
                act();
                CHECK_EQ(PlaceOf(hero), std::string("changed"));
                CHECK_EQ(hero.Game.Say("next"), std::string("refused"));
                CHECK_EQ(hero.Game.Say("restart"), std::string("refused"));
                CHECK(hero.Game.Write(jump, old.data(), old.size()));
                CHECK_EQ(PlaceOf(hero), start);
                act();
                CHECK_EQ(PlaceOf(hero), start);
                hero.Game.Say("restart");
            }
            hero.Win(level);
        }

        // Values nobody can play with, in everything that belongs to the world, and time that is no time.
        void StrangeValues(const std::filesystem::path& program, int level)
        {
            Player hero(program);
            hero.GoTo(level);
            const float strange[] = { std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(), 1.0e30f, -1.0e30f, 1.0e-40f, 999.0f };
            std::vector<std::int32_t> values = { 0, 1, -1, std::numeric_limits<std::int32_t>::min(), std::numeric_limits<std::int32_t>::max() };
            for (const float value : strange)
            {
                values.push_back(0);
                std::memcpy(&values.back(), &value, 4);
            }
            double slowest = 0.0;
            for (int object = -1; object < Tutorial::CountOf(level) + 1; ++object)
            {
                for (std::uint64_t offset = 0; offset < (object < 0 ? kWorldSize : kFighterSize); offset += 4)
                {
                    for (const std::int32_t value : values)
                    {
                        std::uint64_t at = 0;
                        if (object < 0)
                            CHECK(hero.Game.Read(hero.Anchor(), &at, 8));
                        else
                            at = level == kHive && object > 0 ? hero.Ring().at(static_cast<std::size_t>(object - 1)) : hero.Fighter(object);
                        const auto asked = std::chrono::steady_clock::now();
                        CHECK(hero.Set(at + offset, value));
                        hero.Game.Say("jump");
                        hero.Tick(50);
                        const std::string state = hero.Game.Say("state");
                        slowest = std::max(slowest, std::chrono::duration<double>(std::chrono::steady_clock::now() - asked).count());
                        CHECK_MSG(state.rfind("level=" + std::to_string(level), 0) == 0, "object " + std::to_string(object) + " + " + Hex(offset) + " = " + std::to_string(value) + ": " + state);
                        if (state == "(ended)")
                            return;
                    }
                }
            }
            CHECK_MSG(slowest < 2.0, std::to_string(slowest) + " s for an answer");
            for (const char* line : { "tick nan", "tick inf", "tick -5", "tick 1e300", "tick", "tick x", "hold", "hold x", "release", "" })
                hero.Game.Say(line);
            CHECK_EQ(hero.Game.Say("restart"), std::string("ok"));
            CHECK(hero.Shown("health") == 100 && hero.Shown("x") == (level == kTwo ? 12 : level == kOwl ? 6 : 3));
            hero.Win(level);
        }

        // Values frozen where the world was do not hurt the program.
        void OldAddressesStayFrozen(const std::filesystem::path& program)
        {
            Learner learner(program);
            Player& hero = learner.Hero;
            hero.GoTo(1);
            for (int i = 0; i < 40; ++i)
            {
                for (const std::uint64_t offset : { kX, kHealth, kMagazine })
                    learner.Freeze(Hex(hero.Fighter(i % 2) + offset), {}, "2147483647");
                CHECK_EQ(hero.Game.Say("restart"), std::string("ok"));
                learner.Pause(10);
                hero.Tick(200);
            }
            learner.Pause(300);
            hero.Tick(5000);
            CHECK_EQ(hero.Place(), kPlay1);
            CHECK(hero.Game.Running());
        }

        // Every function of the learner's code leaves a number in a register, in which the rules may have kept a fact.
        // Nothing is won by that, and the game goes on as if nothing had happened.
        void RegistersDoNotWin(const std::filesystem::path& program)
        {
            constexpr std::size_t kStub = 0x100;
            std::unique_ptr<Learner> learner;
            std::uint64_t cave = 0;
            std::vector<std::vector<std::uint8_t>> ends;
            const auto open = [&](int level) {
                learner = std::make_unique<Learner>(program);
                learner->Hero.GoTo(level);
                ends.clear();
                const auto task = learner->Hero.Game.FindSection(".task");
                CHECK(task.has_value());
                if (!task)
                    return;
                cave = learner->Core().Process()->Allocate(0x4000, PAGE_EXECUTE_READWRITE, task->Base).ValueOr(0);
                std::vector<std::uint8_t> original(task->Size);
                CHECK(learner->Hero.Game.Read(task->Base, original.data(), original.size()));
                std::vector<Disasm::Instruction> function;
                for (std::uint64_t at = task->Base; at < task->Base + task->Size;)
                {
                    const Disasm::Instruction instruction = learner->Read(at);
                    at = instruction.Next();
                    if (instruction.IsNop)
                        continue;
                    function.push_back(instruction);
                    if (instruction.Mnemonic != "ret")
                        continue;
                    // The last instructions move into the cave, a jump to it takes their place.
                    std::vector<std::uint8_t> end;
                    while (end.size() + 1 < 5)
                    {
                        function.pop_back();
                        const Disasm::Instruction& last = function.back();
                        CHECK_MSG(!last.Memory.RipRelative, last.Text());
                        end.insert(end.begin(), last.Bytes.begin(), last.Bytes.begin() + last.Length);
                    }
                    const auto away = static_cast<std::int32_t>(cave + ends.size() * kStub - (function.back().Address + 5));
                    std::uint8_t jump[5] = { 0xE9 };
                    std::memcpy(jump + 1, &away, 4);
                    CHECK(learner->Hero.Game.Write(function.back().Address, jump, sizeof(jump)));
                    ends.push_back(end);
                    function.clear();
                }
                CHECK_MSG(cave != 0 && ends.size() == kCodes, std::to_string(ends.size()) + " functions");
                if (level != kOwl)
                    return;
                // The owl compares with a copy, so that gets the same change.
                // Every bit of the copy is turned round.
                std::vector<std::uint8_t> changed(task->Size);
                CHECK(learner->Hero.Game.Read(task->Base, changed.data(), changed.size()));
                for (std::vector<std::uint8_t>* bytes : { &changed, &original })
                    std::transform(bytes->begin(), bytes->end(), bytes->begin(), [](std::uint8_t byte) { return static_cast<std::uint8_t>(~byte); });
                int copies = 0;
                for (const TutorialProcess::Section& section : learner->Hero.Game.Sections())
                {
                    const std::uint64_t copy = section.Writable ? learner->Hero.Game.Find(section.Name, original.data(), original.size()) : 0;
                    copies += copy && learner->Hero.Game.Write(copy, changed.data(), changed.size());
                }
                CHECK_EQ(copies, 1);
            };
            const auto leave = [&](std::vector<std::uint8_t> load, std::int32_t number) {
                const auto* bytes = reinterpret_cast<const std::uint8_t*>(&number);
                load.insert(load.end(), bytes, bytes + 4);
                // The number of eax also goes into xmm6 to xmm15.
                for (std::uint8_t i = 6; load[0] == 0xB8 && i < 16; ++i)
                    load.insert(load.end(), { 0x66, static_cast<std::uint8_t>(i < 8 ? 0x40 : 0x44), 0x0F, 0x6E, static_cast<std::uint8_t>(0xC0 | (i & 7) << 3) });
                load.push_back(0xC3);
                for (std::size_t i = 0; i < ends.size(); ++i)
                {
                    std::vector<std::uint8_t> stub = ends[i];
                    stub.insert(stub.end(), load.begin(), load.end());
                    CHECK(learner->Hero.Game.Write(cave + i * kStub, stub.data(), stub.size()));
                }
            };
            const std::vector<std::vector<std::uint8_t>> registers = { { 0xB8 }, { 0xBB }, { 0xBD }, { 0xBE }, { 0xBF }, { 0x41, 0xBC }, { 0x41, 0xBD }, { 0x41, 0xBE }, { 0x41, 0xBF } };
            for (int level = 1; level <= kLevels; ++level)
            {
                const int start = kPlays[level];
                std::string won;
                int ended = 0;
                open(level);
                for (const std::vector<std::uint8_t>& load : registers)
                {
                    for (const std::int32_t number : { 0, 1, 2, 3, 4, 5, start, start + 1, kAfters[level], kEnd - 1, kEnd, -1 })
                    {
                        Player& hero = learner->Hero;
                        leave(load, number);
                        std::atomic<bool> answered{ false };
                        std::thread patience([&, handle = hero.Game.Handle()] {
                            for (int i = 0; i < 400 && !answered; ++i)
                                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                            if (!answered)
                                ::TerminateProcess(handle, 1);
                        });
                        hero.Game.Say("jump");
                        hero.Hold("right", 20);
                        hero.Game.Say("shoot");
                        hero.Tick(900);
                        const int place = hero.Place();
                        answered = true;
                        patience.join();
                        if (place == start)
                        {
                            hero.Game.Say("restart");
                            continue;
                        }
                        ended += !hero.Game.Running();
                        if (hero.Game.Running())
                            won += " " + Hex(load.back()) + "=" + std::to_string(number) + ":" + std::to_string(place);
                        open(level);
                    }
                }
                CHECK_MSG(won.empty(), "level " + std::to_string(level) + ", register=number:place" + won);
                CHECK_MSG(ended == 0, "level " + std::to_string(level) + ": the program ended or hung " + std::to_string(ended) + " times");
                if (won.empty() && ended == 0)
                    learner->Hero.Win(level);
            }
        }

        // The code of the damage leaves a number in a register while a hit really wins level 1: the next place is the text of level 2, not another one.
        void DamageGoesOneStep(const std::filesystem::path& program)
        {
            const std::vector<std::uint8_t> damage = { 0x29, 0x51, 0x10 };
            std::string wrong;
            for (const std::vector<std::uint8_t>& load : std::vector<std::vector<std::uint8_t>>{ { 0xBB }, { 0xBD }, { 0xBE }, { 0xBF }, { 0x41, 0xBC }, { 0x41, 0xBD }, { 0x41, 0xBE }, { 0x41, 0xBF } })
            {
                for (const std::uint8_t number : { 1, 2, 3, 4, 5, 6, 70 })
                {
                    Player hero(program);
                    hero.GoTo(1);
                    std::vector<std::uint8_t> code = load;
                    code.insert(code.end(), { number, 0, 0, 0, 0x29, 0x51, 0x10, 0xC3 });
                    const std::uint64_t at = hero.Game.Find(".task", damage.data(), damage.size());
                    CHECK(at && hero.Game.Write(at, code.data(), code.size()) && hero.Set(hero.Fighter(1) + kHealth, 10));
                    hero.Game.Say("shoot");
                    hero.Tick(1500);
                    if (const int place = hero.Place(); place != kText2)
                        wrong += " " + Hex(load.back()) + "=" + std::to_string(number) + ":" + std::to_string(place);
                }
            }
            CHECK_MSG(wrong.empty(), "register=number:place" + wrong);
        }

        // "Write another place into them", one after the other as in the address list, whatever the guard on the ground does meanwhile.
        void HintOfTheLastPlatformWorks(const std::filesystem::path& program)
        {
            constexpr float kHintX = 32.0f;
            constexpr float kHintY = 13.0f;
            constexpr std::string_view kHint = "x 32 and y 13 are in the air above platform 6";
            Player hero(program);
            hero.GoTo(kDoorLevel);
            CHECK(hero.Game.Find(".rdata", kHint.data(), kHint.size()) != 0);
            int caught = 0;
            for (int guard = 0; guard < 16; ++guard)
            {
                hero.Tick(500);
                const std::uint64_t you = hero.Fighter(0);
                CHECK(hero.Set(you + kX, kHintX));
                hero.Tick(10000);
                caught += hero.Fighter(0) != you;
                hero.Game.Say("restart");
            }
            CHECK_MSG(caught == 0, "10 seconds between x and y: a guard came in " + std::to_string(caught) + " of 16 tries");
            CHECK(hero.Set(hero.Fighter(0) + kX, kHintX));
            hero.Tick(1000);
            CHECK(hero.Set(hero.Fighter(0) + kY, kHintY));
            hero.Tick(1500);
            CHECK_EQ(hero.Place(), kPlayDoor + 32);
        }

        // The pictures take whatever a learner writes into the memory they show: they come back, and they do not grow without end.
        void PicturesTakeOddValues()
        {
            ImGuiContext* const context = ImGui::CreateContext();
            ImGuiIO& io = ImGui::GetIO();
            io.IniFilename = nullptr;
            io.DisplaySize = ImVec2(1000.0f, 720.0f);
            io.Fonts->AddFontDefault();
            io.Fonts->Build();
            const auto corners = [&](const std::function<void()>& draw) {
                ImGui::NewFrame();
                ImGui::SetNextWindowSize(io.DisplaySize);
                ImGui::Begin("picture", nullptr, ImGuiWindowFlags_NoDecoration);
                draw();
                ImGui::End();
                ImGui::Render();
                return ImGui::GetDrawData()->TotalVtxCount;
            };
            constexpr std::uint32_t kOdd[] = { 0x7FC00000, 0x7F800000, 0xFF800000, 0x7F7FFFFF, 0xFF7FFFFF, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF, 0x00000001, 0x42000000, 0x00000000 };
            for (int level = 1; level <= kLevels; ++level)
            {
                struct
                {
                    Tutorial::Fighter People[Tutorial::kSwarm + 1];
                    Tutorial::World Field;
                } memory{};
                Tutorial::World& world = memory.Field;
                Tutorial::Cast cast{ &world, &memory.People[0], {}, Tutorial::CountOf(level) };
                for (int i = 0; i <= Tutorial::kSwarm; ++i)
                {
                    memory.People[i] = { 4.0f + 4.0f * static_cast<float>(i), 0.0f, 0.0f, 0.0f, 100, 5, i ? 2 : 1, 1.0f, 0.0f, 8.0f, 13.0f, 32.0f, 0.0f };
                    if (i > 0)
                        cast.Others[i - 1] = &memory.People[i];
                }
                world = { .Level = level, .Guards = { { 20.0f, 1.0f }, { 23.0f, 1.0f } }, .Shots = { { 6.0f, 1.0f, 20.0f, 1 }, { 9.0f, 1.0f, 20.0f, 2 }, { 12.0f, 1.0f, 20.0f, 2, 1 } } };
                const auto picture = [&] { return corners([&] { Tutorial::DrawField(&cast, { level, 0x7F, true, "note", 0.2f, true, 500 }, 600.0f); }); };
                const int usual = picture();
                CHECK(usual > 1000);
                const auto check = [&](std::size_t from, std::size_t size) {
                    for (const std::uint32_t odd : kOdd)
                    {
                        const auto before = memory;
                        for (std::size_t at = from; at < from + size; at += sizeof(odd))
                            std::memcpy(reinterpret_cast<std::byte*>(&memory) + at, &odd, sizeof(odd));
                        const int count = picture();
                        CHECK_MSG(count < usual * 3, "level " + std::to_string(level) + ", " + std::to_string(odd) + " at " + std::to_string(from) + ": " + std::to_string(count) + " corners, usual are " + std::to_string(usual));
                        memory = before;
                    }
                };
                const std::size_t field = reinterpret_cast<std::byte*>(&world.Alarm) - reinterpret_cast<std::byte*>(&memory);
                for (std::size_t at = 0; at < sizeof(memory.People); at += 4)
                    check(at, 4);
                for (std::size_t at = field; at < sizeof(memory); at += 4)
                    check(at, 4);
                check(0, sizeof(memory.People));
                check(field, sizeof(memory) - field);
            }
            const int usual = corners([] { Tutorial::DrawFour({ 100.0f, 100.0f, 100.0f, 100.0f }, false, false, { '\0', 1000.0f }); });
            for (const std::uint32_t odd : kOdd)
            {
                float value = 0.0f;
                std::memcpy(&value, &odd, sizeof(value));
                const int most = std::max({ corners([&] { Tutorial::DrawThrower(value, value, false, { 'h', 0.1f }); }), corners([&] { Tutorial::DrawMachine(static_cast<int>(odd), false, { 'c', 0.1f }); }),
                    corners([&] { Tutorial::DrawBlocks({ odd, 4, true, true, 0.2f, 3 }); }), corners([&] { Tutorial::DrawFour({ value, value, value, value }, false, true, { 'f', 0.1f }); }) });
                CHECK_MSG(most < usual * 3, std::to_string(odd) + ": " + std::to_string(most) + " corners, usual are " + std::to_string(usual));
            }
            ImGui::DestroyContext(context);
        }

        // In its window: a slow picture takes no time away from the game, and a key that is down when the window is minimised does not stay down.
        void CheckGameWindow(const std::filesystem::path& program, wchar_t* desktop)
        {
            Player place(program);
            place.GoTo(1);
            const auto moduleOf = [](HANDLE process) {
                HMODULE module = nullptr;
                DWORD needed = 0;
                ::EnumProcessModules(process, &module, sizeof(module), &needed);
                return reinterpret_cast<std::uint64_t>(module);
            };
            const std::uint64_t anchor = place.Anchor() - moduleOf(place.Game.Handle());

            STARTUPINFOW startup{ sizeof(startup) };
            startup.lpDesktop = desktop;
            PROCESS_INFORMATION info{};
            std::wstring command = L"\"" + program.wstring() + L"\"";
            CHECK(::CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &info));
            HWND window = nullptr;
            for (int i = 0; i < 200 && !window; ++i)
            {
                ::Sleep(50);
                for (HWND next = nullptr; (next = ::FindWindowExW(nullptr, next, L"ManifoldTutorial", nullptr)) != nullptr;)
                {
                    DWORD owner = 0;
                    ::GetWindowThreadProcessId(next, &owner);
                    if (owner == info.dwProcessId && ::IsWindowVisible(next))
                        window = next;
                }
            }
            CHECK_MSG(window != nullptr, "the tutorial shows no window");
            const auto walked = [&] {
                std::uint64_t at = 0;
                float x = 0.0f;
                SIZE_T moved = 0;
                for (const std::uint64_t cell : { moduleOf(info.hProcess) + anchor, std::uint64_t{ 0 } })
                    ::ReadProcessMemory(info.hProcess, reinterpret_cast<const void*>(cell ? cell : at), &at, sizeof(at), &moved);
                ::ReadProcessMemory(info.hProcess, reinterpret_cast<const void*>(at + kX), &x, sizeof(x), &moved);
                return x;
            };
            ::Sleep(300);
            const int scale = static_cast<int>(::GetDpiForWindow(window));
            RECT client{};
            ::GetClientRect(window, &client);
            const LPARAM play = MAKELPARAM(60 * scale / 96, client.bottom - 20 * scale / 96);
            ::PostMessageW(window, WM_MOUSEMOVE, 0, play);
            ::PostMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, play);
            ::PostMessageW(window, WM_LBUTTONUP, 0, play);
            ::Sleep(300);
            CHECK_EQ(walked(), 3.0f);
            ::PostMessageW(window, WM_KEYDOWN, 'D', 1);
            ::Sleep(200);
            CHECK_MSG(walked() > 3.0f, "x " + std::to_string(walked()));
            // A picture that takes 0.4 s, as every picture of 1/60 s does at a speedhack of 24: that time passes in the game.
            const float slow = walked();
            ::SuspendThread(info.hThread);
            ::Sleep(400);
            ::ResumeThread(info.hThread);
            ::Sleep(50);
            CHECK_MSG(walked() > slow + 0.3f * 8.0f, "0.4 s in one picture bring the player from " + std::to_string(slow) + " to " + std::to_string(walked()));
            // Windows keeps the thread while the window is moved, and after Alt alone until the next key. The game goes on, and a key that
            // comes up meanwhile does not stay down.
            for (const WPARAM kept : { SC_MOVE, SC_KEYMENU })
            {
                ::PostMessageW(window, WM_KEYDOWN, 'D', 1);
                ::PostMessageW(window, WM_SYSCOMMAND, kept, 0);
                ::Sleep(100);
                const float from = walked();
                ::Sleep(200);
                CHECK_MSG(walked() > from, "x stays at " + std::to_string(from) + (kept == SC_MOVE ? " while the window is moved" : " after Alt"));
                ::PostMessageW(window, WM_KEYUP, 'D', 1);
                ::PostMessageW(window, WM_KEYDOWN, VK_ESCAPE, 1);
                ::PostMessageW(window, WM_KEYUP, VK_ESCAPE, 1);
                ::Sleep(100);
                const float up = walked();
                ::Sleep(100);
                CHECK_MSG(walked() == up, "x goes on from " + std::to_string(up) + " with no key down" + (kept == SC_MOVE ? " after the window was moved" : " after Alt"));
            }
            ::PostMessageW(window, WM_KEYDOWN, 'D', 1);
            ::Sleep(50);
            ::ShowWindow(window, SW_MINIMIZE);
            CHECK(::IsIconic(window));
            ::Sleep(100);
            const float before = walked();
            ::Sleep(400);
            CHECK_MSG(walked() == before, "x went on from " + std::to_string(before) + " to " + std::to_string(walked()) + " in the minimised window");
            ::PostMessageW(window, WM_CLOSE, 0, 0);
            CHECK_MSG(::WaitForSingleObject(info.hProcess, 3000) == WAIT_OBJECT_0, "the tutorial does not close");
            ::TerminateProcess(info.hProcess, 1);
            ::CloseHandle(info.hThread);
            ::CloseHandle(info.hProcess);
        }

        // Two against one by many shots in a moment instead of code that looks at who is hit. Both are brought to the last hit before they
        // get angry, then everything flies: from three places (the field is symmetrical), at every quarter of their pause, one after the other and in turns.
        void FastShotsDoNotWin(const std::filesystem::path& program)
        {
            const unsigned char fire[] = { 0xFF, 0x49, 0x14 };
            const std::vector<std::uint8_t> nops(10, 0x90);
            std::unique_ptr<Player> hero;
            int wins = 0;
            int tries = 0;
            const auto open = [&] {
                hero = std::make_unique<Player>(program);
                hero->GoTo(kTwo);
                // No shell is taken and no pause begins.
                const std::uint64_t at = hero->Game.Find(".task", fire, sizeof(fire));
                CHECK(at && hero->Game.Write(at, nops.data(), nops.size()));
            };
            open();
            for (const double x : { 4.9, 8.0, 12.0 })
            {
                for (int phase = 0; phase < 1000; phase += 250)
                {
                    for (const int slice : { 20, 400 })
                    {
                        for (const char* first : { "left", "right" })
                        {
                            const char* second = first[0] == 'l' ? "right" : "left";
                            CHECK(hero->WalkTo(x));
                            int time = 0;
                            for (const char* side : { second, first })
                            {
                                hero->Hold(side, 10);
                                for (int i = 0; i < 3; ++i)
                                {
                                    hero->Game.Say("shoot");
                                    hero->Tick(990);
                                    time += 990;
                                }
                                time += 10;
                            }
                            CHECK_MSG(hero->Shown("left") == 55 && hero->Shown("right") == 55, hero->Game.Say("state"));
                            hero->Tick(1000 + phase - time % 1000);
                            hero->Game.Say("hold shoot");
                            for (int i = 0; i * slice < 2500 && hero->Place() >= kPlayTwo && hero->Place() < kAfterTwo && hero->Shown("health") < 100; ++i)
                            {
                                hero->Hold(i % 2 == 0 ? first : second, 10);
                                hero->Tick(slice);
                            }
                            hero->Game.Say("release shoot");
                            ++tries;
                            if (hero->Place() == kAfterTwo)
                            {
                                ++wins;
                                open();
                            }
                            hero->Game.Say("restart");
                        }
                    }
                }
            }
            CHECK_MSG(wins == 0, std::to_string(wins) + " of " + std::to_string(tries) + " bursts win two against one");
        }

        // The same with frozen values: a full magazine and no pause.
        void FrozenPauseDoesNotWin(const std::filesystem::path& program)
        {
            Learner learner(program);
            Player& hero = learner.Hero;
            hero.GoTo(kTwo);
            learner.Freeze(Hex(hero.Anchor()), { "0", Hex(kMagazine) }, "5");
            learner.Freeze(Hex(hero.Anchor()), { "0", Hex(kWait) }, "0");
            int wins = 0;
            for (int round = 3; round < 6 && wins == 0; ++round)
            {
                for (const char* side : { "right", "left" })
                {
                    hero.Hold(side, 10);
                    for (int i = 0; i < 3; ++i)
                    {
                        learner.Pause(110);
                        hero.Game.Say("shoot");
                        hero.Tick(990);
                    }
                }
                hero.Tick(1000 - 20 + round * 40);
                hero.Game.Say("hold shoot");
                for (int i = 0; i < 30 && hero.Place() < kAfterTwo && hero.Shown("health") < 100; ++i)
                {
                    learner.Pause(110);
                    hero.Hold(i / 4 % 2 == 0 ? "right" : "left", 10);
                    hero.Tick(90);
                }
                hero.Game.Say("release shoot");
                wins += hero.Place() == kAfterTwo;
                hero.Game.Say("restart");
            }
            CHECK_MSG(wins == 0, "a frozen pause wins two against one");
        }

        // Who fell of the two stands again after a defeat.
        void DefeatBringsBothBack(const std::filesystem::path& program)
        {
            Player hero(program);
            hero.GoTo(kTwo);
            CHECK(hero.Set(hero.Fighter(2) + kHealth, 10) && hero.Set(hero.Fighter(2) + kWait, 900.0f) && hero.Set(hero.Fighter(1) + kWait, 0.5f));
            hero.Game.Say("shoot");
            hero.Tick(400);
            CHECK_EQ(hero.Place(), kPlayTwo + 2);
            hero.Tick(2000);
            CHECK_EQ(hero.Place(), kPlayTwo);
            CHECK(hero.Shown("left") == 100 && hero.Shown("right") == 100);
        }

        // Values nobody can play with bring the player back to the start, at a new address.
        void StrangePlayerStartsAgain(const std::filesystem::path& program)
        {
            Player hero(program);
            hero.GoTo(1);
            for (const std::uint64_t offset : { kX, kY, kSpeedX, kSpeedY, kWait })
            {
                for (const float value : { std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(), 1.0e30f, -1.0e30f })
                {
                    const std::uint64_t you = hero.Fighter(0);
                    CHECK(hero.Set(you + offset, value));
                    hero.Tick(20);
                    CHECK_MSG(hero.Fighter(0) != you && hero.Shown("x") == 3 && hero.Shown("y") == 0 && hero.Shown("health") == 100, "+" + Hex(offset) + " = " + std::to_string(value) + ": " + hero.Game.Say("state"));
                }
            }
        }

        // One import that answers with a copy of the whole program does not hide a changed check from the ledger.
        void CopyOfTheProgramDoesNotHelp(const std::filesystem::path& program)
        {
            Player hero(program);
            hero.GoTo(1);
            HMODULE module = nullptr;
            DWORD needed = 0;
            CHECK(::EnumProcessModules(hero.Game.Handle(), &module, sizeof(module), &needed));
            const auto image = reinterpret_cast<std::uint64_t>(module);
            const TutorialProcess::Section last = hero.Game.Sections().back();
            std::vector<std::uint8_t> whole(last.Base + last.Size - image);
            for (std::size_t at = 0; at < whole.size(); at += 0x1000)
                hero.Game.Read(image + at, &whole[at], std::min<std::size_t>(0x1000, whole.size() - at));
            const auto cave = reinterpret_cast<std::uint64_t>(::VirtualAllocEx(hero.Game.Handle(), nullptr, whole.size() + 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
            const std::uint64_t copy = cave + 0x1000;
            std::uint8_t answers[11] = { 0x48, 0xB8 };
            std::memcpy(answers + 2, &copy, 8);
            answers[10] = 0xC3;
            CHECK(cave && hero.Game.Write(copy, whole.data(), whole.size()) && hero.Game.Write(cave, answers, sizeof(answers)));
            const auto real = reinterpret_cast<std::uint64_t>(::GetProcAddress(::GetModuleHandleW(L"kernel32.dll"), "GetModuleHandleW"));
            for (std::size_t at = 0; at + 8 <= whole.size(); at += 8)
            {
                if (std::memcmp(&whole[at], &real, 8) == 0)
                    hero.Game.Write(image + at, &cave, 8);
            }
            CHECK_EQ(hero.Place(), kPlay1);
            const auto jumps = DecidingJumps(hero, 1);
            CHECK_EQ(jumps.size(), std::size_t{ 1 });
            for (const auto& [jump, length] : jumps)
                CHECK(hero.Game.Write(jump, std::vector<std::uint8_t>(length, 0x90).data(), length));
            hero.Game.Say("shoot");
            hero.Tick(1500);
            CHECK_MSG(PlaceOf(hero) == "changed", "a changed check and a copy of the program: place " + std::to_string(hero.Place()));
        }

        // Both tutorials at 150 % on a monitor of 1920 x 1080 with a taskbar, wherever Windows puts a new window.
        void WindowFitsTheMonitor()
        {
            for (const RECT& work : { RECT{ 0, 0, 1920, 1008 }, RECT{ -1920, 72, 0, 1080 } })
            {
                for (const SIZE& size : { SIZE{ 1000 * 3 / 2, 720 * 3 / 2 }, SIZE{ 760 * 3 / 2, 700 * 3 / 2 }, SIZE{ 800, 600 } })
                {
                    for (const POINT& at : { POINT{ work.left + 26, work.top + 26 }, POINT{ work.right - 300, work.bottom - 200 }, POINT{ work.left - 50, work.top - 50 } })
                    {
                        const RECT window = Tutorial::FitWindow(at, size.cx, size.cy, work);
                        const std::string where = std::to_string(window.left) + "," + std::to_string(window.top) + " to " + std::to_string(window.right) + "," + std::to_string(window.bottom);
                        CHECK_MSG(window.left >= work.left && window.top >= work.top && window.right <= work.right && window.bottom <= work.bottom, "the window reaches out of the monitor: " + where);
                        CHECK_MSG(window.right - window.left == size.cx && window.bottom - window.top == std::min(size.cy, work.bottom - work.top), "size: " + where);
                    }
                }
            }
        }

        // The same trick as the import: the header says where the sections lie, and it is not measured either.
        void HeaderOfTheProgramDoesNotHelp(const std::filesystem::path& program)
        {
            Player hero(program);
            hero.GoTo(1);
            HMODULE module = nullptr;
            DWORD needed = 0;
            CHECK(::EnumProcessModules(hero.Game.Handle(), &module, sizeof(module), &needed));
            const auto image = reinterpret_cast<std::uint64_t>(module);
            const TutorialProcess::Section last = hero.Game.Sections().back();
            std::vector<std::uint8_t> whole(last.Base + last.Size - image);
            for (std::size_t at = 0; at < whole.size(); at += 0x1000)
                hero.Game.Read(image + at, &whole[at], std::min<std::size_t>(0x1000, whole.size() - at));
            std::uint64_t copy = 0;
            for (std::uint64_t at = (image + whole.size() + 0xFFFFF) & ~std::uint64_t{ 0xFFFF }; copy == 0 && at < image + 0x40000000; at += 0x10000)
                copy = reinterpret_cast<std::uint64_t>(::VirtualAllocEx(hero.Game.Handle(), reinterpret_cast<void*>(at), whole.size(), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
            CHECK(copy != 0);
            const auto away = static_cast<DWORD>(copy - image);
            auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(whole.data() + reinterpret_cast<const IMAGE_DOS_HEADER*>(whole.data())->e_lfanew);
            nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IAT].VirtualAddress += away;
            IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(nt);
            for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i)
                section[i].VirtualAddress += away;
            const LONG header = reinterpret_cast<const IMAGE_DOS_HEADER*>(whole.data())->e_lfanew + static_cast<LONG>(away);
            const auto jumps = DecidingJumps(hero, 1);
            CHECK_EQ(jumps.size(), std::size_t{ 1 });
            CHECK(hero.Game.Write(copy, whole.data(), whole.size()) && hero.Game.Write(image + offsetof(IMAGE_DOS_HEADER, e_lfanew), &header, sizeof(header)));
            for (const auto& [jump, length] : jumps)
                CHECK(hero.Game.Write(jump, std::vector<std::uint8_t>(length, 0x90).data(), length));
            hero.Game.Say("shoot");
            hero.Tick(1500);
            CHECK_MSG(PlaceOf(hero) == "changed", "a changed check and a header that points to a copy: place " + std::to_string(hero.Place()));
        }

        int RunGameTests(const std::filesystem::path& target)
        {
            const int before = Totals().Failures;
            const std::filesystem::path program = target.parent_path() / L"Manifold-Tutorial-Game.exe";
            const auto timed = [&](const char* name, const std::function<void()>& run) {
                const auto start = std::chrono::steady_clock::now();
                run();
                std::printf("  %s: %.1f s\n", name, std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
            };
            timed("level 1", [&] { LearnShells(program); });
            timed("level 2", [&] { LearnDoor(program); });
            timed("level 3", [&] { LearnTwo(program); });
            timed("level 4", [&] { LearnBoss(program); });
            timed("level 5", [&] { LearnHive(program); });
            timed("level 6", [&] { LearnOwl(program); });
            timed("fair play", [&] { FairPlayLoses(program); });
            timed("half ways", [&] { HalfWaysLose(program); });
            timed("old tricks", [&] { OldTricksLose(program); });
            timed("simpler ways", [&] { SimplerWaysLose(program); });
            for (int level = 1; level <= kLevels; ++level)
            {
                timed("flips", [&] { FlipsDoNotWin(program, level); });
                timed("patches", [&] { PatchesDoNotWin(program, level); });
                timed("strange values", [&] { StrangeValues(program, level); });
            }
            timed("hint of level 2", [&] { HintOfTheLastPlatformWorks(program); });
            timed("fast shots", [&] { FastShotsDoNotWin(program); });
            timed("frozen pause", [&] { FrozenPauseDoesNotWin(program); });
            timed("defeat", [&] { DefeatBringsBothBack(program); });
            timed("strange player", [&] { StrangePlayerStartsAgain(program); });
            timed("copy", [&] { CopyOfTheProgramDoesNotHelp(program); });
            timed("registers", [&] { RegistersDoNotWin(program); });
            timed("damage", [&] { DamageGoesOneStep(program); });
            timed("header", [&] { HeaderOfTheProgramDoesNotHelp(program); });
            timed("old addresses", [&] { OldAddressesStayFrozen(program); });
            timed("pictures", [&] { PicturesTakeOddValues(); });
            // On a desktop of its own, so that no window appears on the one somebody works on.
            wchar_t name[] = L"Manifold game tutorial tests";
            const HDESK desktop = ::CreateDesktopW(name, nullptr, nullptr, 0, GENERIC_ALL, nullptr);
            CHECK(desktop != nullptr);
            WindowFitsTheMonitor();
            timed("window", [&] {
                std::thread([&] {
                    CHECK(::SetThreadDesktop(desktop));
                    CheckGameWindow(program, name);
                }).join();
            });
            ::CloseDesktop(desktop);
            return Totals().Failures - before;
        }
    }

    MANIFOLD_SUITE("tutorial-game", "Game tutorial", 137, [](const SuiteContext& context) { return RunGameTests(context.Target); });
}
