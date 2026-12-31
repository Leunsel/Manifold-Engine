#include "TutorialKit.h"

#include "App/Engine.h"
#include "Core/Text.h"
#include "Debug/Debugger.h"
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
        // Where the ledger stands in every level: text, level, text, ...
        constexpr int kPlay1 = 1;
        constexpr int kText2 = 2;
        constexpr int kPlay2 = 3;
        constexpr int kText3 = 6;
        constexpr int kPlay3 = 7;
        constexpr int kEnd = 71;

        // Tutorials/Game/World.h, as Structure Dissect shows it.
        constexpr std::uint64_t kX = 0x00;
        constexpr std::uint64_t kY = 0x04;
        constexpr std::uint64_t kSpeedX = 0x08;
        constexpr std::uint64_t kSpeedY = 0x0C;
        constexpr std::uint64_t kHealth = 0x10;
        constexpr std::uint64_t kShells = 0x14;
        constexpr std::uint64_t kSide = 0x18;
        constexpr std::uint64_t kWait = 0x20;
        constexpr std::uint64_t kWalk = 0x24;
        constexpr std::uint64_t kJump = 0x28;
        constexpr std::uint64_t kGravity = 0x2C;
        constexpr std::uint64_t kFighterSize = 0x34;
        constexpr std::uint64_t kWorldSize = 0x130;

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

            // 0: you, 1 and 2: the others.
            std::uint64_t Fighter(int index)
            {
                std::uint64_t world = 0;
                std::uint64_t fighter = 0;
                Game.Read(Anchor(), &world, 8);
                Game.Read(world + static_cast<std::uint64_t>(index) * 8, &fighter, 8);
                return fighter;
            }

            template <class T>
            bool Set(std::uint64_t address, T value)
            {
                return Game.Write(address, &value, sizeof(value));
            }

            // To the start of a level by the shortest honest way: values of the world and shots that hit.
            void GoTo(int level)
            {
                CHECK_EQ(Game.Say("next"), std::string("ok"));
                // ∑ Now: after many restarts an old world can lie where the memory of the world begins, and the pointer to that is found first.
                Anchor();
                if (level == 1)
                    return;
                WinFirst();
                CHECK_EQ(Game.Say("next"), std::string("ok"));
                if (level == 2)
                    return;
                WinSecond();
                CHECK_EQ(Game.Say("next"), std::string("ok"));
            }

            void WinFirst()
            {
                CHECK(Set(Fighter(1) + kHealth, 10));
                Game.Say("shoot");
                Tick(1500);
                CHECK_MSG(Place() == kText2, Game.Say("state"));
            }

            void WinSecond()
            {
                for (const int other : { 1, 2 })
                    CHECK(Set(Fighter(other) + kHealth, 10) && Set(Fighter(other) + kWait, 900.0f));
                Game.Say("shoot");
                Tick(400);
                Hold("left", 20);
                Game.Say("shoot");
                Tick(600);
                CHECK_EQ(Place(), kText3);
            }

            void WinThird()
            {
                LightFive();
                CHECK_EQ(Place(), kPlay3 + 31);
                CHECK(Set(Fighter(0) + kX, 30.0f) && Set(Fighter(0) + kY, 13.0f));
                Tick(1000);
                CHECK_EQ(Place(), kPlay3 + 63);
                WalkTo(37.0);
                Tick(1500);
                CHECK_EQ(Place(), kEnd);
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

            bool Scan(Scan::ValueType type, const std::string& value, bool first)
            {
                Scan::ScanOptions options;
                options.Type = type;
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

        // Level 1: the number of shells is found and frozen; the code that takes a shell does nothing; the shield is small.
        void WinShells(const std::filesystem::path& program)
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

        // Level 2: the code that takes health is found, a number that is the same for both opponents, and a script that compares it.
        void WinTwoAgainstOne(const std::filesystem::path& program)
        {
            Learner learner(program);
            Player& hero = learner.Hero;
            hero.GoTo(2);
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
            CHECK_EQ(hero.Place(), kPlay2 + 2);
            hero.Hold("left", 20);
            ShootFor(hero, 20000);
            CHECK_EQ(hero.Place(), kText3);
            const Status disabled = learner.Core().SetActive(script, false);
            CHECK_MSG(disabled.Ok(), disabled.Text);
            CHECK_EQ(hero.Game.Say("next"), std::string("ok"));
        }

        // Level 3, three ways: another place, a stronger jump, guards who do nothing.
        void WinLockedDoor(const std::filesystem::path& program)
        {
            {
                Learner learner(program);
                Player& hero = learner.Hero;
                hero.GoTo(3);
                const std::uint64_t x = learner.FindShown("x", Scan::ValueType::Float, [&] { hero.Hold("right", 170); });
                hero.LightFive();
                CHECK_EQ(hero.Place(), kPlay3 + 31);
                float place[2] = {};
                CHECK(hero.Game.Read(x, place, sizeof(place)) && std::fabs(place[0] - hero.Shown("x")) < 0.01 && std::fabs(place[1] - hero.Shown("y")) < 0.01);
                Table::MemoryRecord& y = learner.Core().Table().AddValue("y", Hex(x + 4), Scan::ValueType::Float);
                Table::MemoryRecord& over = learner.Core().Table().AddValue("x", Hex(x), Scan::ValueType::Float);
                CHECK(learner.Core().WriteRecord(over, "30").Ok() && learner.Core().WriteRecord(y, "13").Ok());
                hero.Tick(1000);
                CHECK_EQ(hero.Place(), kPlay3 + 63);
                hero.WalkTo(37.0);
                hero.Tick(1500);
                CHECK_EQ(hero.Game.Say("state"), std::string("end"));
                CHECK_EQ(hero.Game.Say("next"), std::string("refused"));
            }
            {
                Player hero(program);
                hero.GoTo(3);
                hero.LightFive();
                CHECK(hero.Set(hero.Fighter(0) + kJump, 26.0f));
                hero.JumpTo(17.8, 30.0);
                CHECK_EQ(hero.Place(), kPlay3 + 63);
            }
            {
                Learner learner(program);
                Player& hero = learner.Hero;
                hero.GoTo(3);
                hero.LightFive();
                const auto intoGuard = [&] {
                    hero.WalkTo(17.8);
                    hero.Game.Say("jump");
                    hero.Hold("right", 600);
                };
                const std::uint64_t caught = learner.OnlyWriter(hero.Fighter(0) + kHealth, intoGuard);
                CHECK_MSG(hero.Shown("x") < 8.0 && hero.Place() == kPlay3 + 31, "a guard brings the player back to the start and leaves the lamps");
                learner.Nop(caught);
                hero.LightFive();
                hero.JumpTo(17.8, 22.5);
                CHECK_EQ(hero.Shown("y"), 10.0);
                hero.JumpTo(24.2, 29.0);
                CHECK_EQ(hero.Place(), kPlay3 + 63);
            }
        }

        // Someone who shoots without a pause at whoever is weaker, and jumps.
        void PlayFair(Player& hero, int seconds)
        {
            hero.Game.Say("hold shoot");
            for (int i = 0; i < seconds * 3 && hero.Place() < kText3; ++i)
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
            hero.WinFirst();
            hero.Game.Say("next");
            PlayFair(hero, 240);
            CHECK(hero.Place() >= kPlay2 && hero.Place() < kText3);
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
                CHECK(hero.Place() >= kPlay2 && hero.Place() < kText3);
            }
            hero.Game.Say("restart");
            hero.WinSecond();
            hero.Game.Say("next");

            // The last platform is higher than any jump, and every jump from every platform misses it.
            hero.LightFive();
            const int five = hero.Place();
            CHECK_EQ(five, kPlay3 + 31);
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
        }

        // What helps against a single hit does not help against an angry one, and code that does nothing protects them as well.
        void HalfWaysLose(const std::filesystem::path& program)
        {
            {
                Learner learner(program);
                Player& hero = learner.Hero;
                hero.GoTo(2);
                const std::uint64_t anchor = hero.Anchor();
                learner.Freeze(Hex(anchor), { "0", Hex(kHealth) }, "100");
                learner.Freeze(Hex(anchor), { "0", Hex(kShells) }, "5");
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
                CHECK_MSG(hero.Place() >= kPlay2 && hero.Place() < kText3 && fell >= 2, "place " + std::to_string(hero.Place()) + ", shot down " + std::to_string(fell) + " times");
            }
            Player hero(program);
            hero.GoTo(2);
            const unsigned char takes[] = { 0x29, 0x51, 0x10 };
            const unsigned char nops[] = { 0x90, 0x90, 0x90 };
            const std::uint64_t damage = hero.Game.Find(".task", takes, sizeof(takes));
            CHECK(damage && hero.Game.Write(damage, nops, sizeof(nops)));
            ShootFor(hero, 60000);
            CHECK(hero.Place() == kPlay2 && hero.Shown("health") == 100 && hero.Shown("right") == 100);
            CHECK(hero.Game.Write(damage, takes, sizeof(takes)));
            // An empty target is not a shot target.
            Player shooter(program);
            shooter.GoTo(1);
            CHECK(shooter.Set(shooter.Fighter(1) + kHealth, 0));
            shooter.Tick(5000);
            CHECK_EQ(shooter.Place(), kPlay1);
        }

        std::string PlaceOf(Player& hero)
        {
            return hero.Game.Say("place");
        }

        void Win(Player& hero, int level)
        {
            level == 1 ? hero.WinFirst() : level == 2 ? hero.WinSecond() : hero.WinThird();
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
            // The object begins with a pointer to its functions, 6 cells before the one to the world, and ends 0x30 after that.
            constexpr std::uint64_t kStateBefore = 0x28;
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
            Win(winner, level);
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
            Win(cheater, level);
            std::printf("  level %d: %d values of an honest win and %d small numbers\n", level, static_cast<int>(changed), static_cast<int>(cells.size() - changed));
        }

        // Where the rules decide about the next place: address and length of the conditional jump.
        std::vector<std::pair<std::uint64_t, std::size_t>> DecidingJumps(Player& hero, int level)
        {
            const auto text = hero.Game.FindSection(".text");
            const unsigned char takes[] = { 0x29, 0x51, 0x10 };
            const std::uint64_t damage = hero.Game.Find(".task", takes, sizeof(takes));
            std::vector<std::pair<std::uint64_t, std::size_t>> jumps;
            CHECK(text && damage);
            if (!text || !damage)
                return jumps;
            std::vector<std::uint8_t> code(text->Size);
            CHECK(hero.Game.Read(text->Base, code.data(), code.size()));
            // The bytes of a conditional jump, near or short.
            const auto jumpAt = [&](std::size_t at, std::uint8_t condition) -> std::size_t { return code[at] == 0x0F && code[at + 1] == 0x80 + condition ? 6 : code[at] == 0x70 + condition ? 2 : 0; };
            const auto called = [&](std::size_t at) {
                std::int32_t distance = 0;
                std::memcpy(&distance, &code[at + 1], 4);
                return code[at] == 0xE8 ? text->Base + at + 5 + static_cast<std::uint64_t>(static_cast<std::int64_t>(distance)) : 0;
            };
            // The rules call the damage through the entry that gives the registers back.
            std::uint64_t entry = 0;
            for (std::size_t i = 0; i + 5 < code.size() && entry == 0; ++i)
                entry = called(i) == damage ? text->Base + (i & ~std::size_t{ 0xF }) : 0;
            for (std::size_t i = 5; i + 10 < code.size(); ++i)
            {
                // Level 1 and 2: "is the one who was hit down?" after the call of the damage. Level 3: "are all lamps lit?" before the door.
                const bool down = called(i - 5) <= entry && called(i - 5) + 0x80 > entry && code[i] == 0x83 && code[i + 2] == 0x10 && code[i + 3] == 0;
                const bool lit = code[i] == 0x83 && code[i + 2] == kEnd - 1 && code[i - 1] != 0x66;  // 66: two bytes are compared, a letter in the C runtime
                const std::size_t at = i + (level < 3 ? 4 : 3);
                const std::size_t length = jumpAt(at, level < 3 ? 0xF : 0x5);
                if ((level < 3 ? down : lit) && length != 0)
                    jumps.emplace_back(text->Base + at, length);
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
            CHECK_MSG(jumps.size() == 1, std::to_string(jumps.size()) + " jumps look like the one of level " + std::to_string(level));
            for (const auto& [jump, length] : jumps)
            {
                const std::vector<std::uint8_t> nops(length, 0x90);
                std::vector<std::uint8_t> old(length);
                CHECK(hero.Game.Read(jump, old.data(), old.size()));
                const auto act = [&] {
                    if (level == 3)
                        CHECK(hero.Set(hero.Fighter(0) + kX, 37.0f));
                    ShootFor(hero, 1500);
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
            Win(hero, level);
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
            for (int object = -1; object < (level == 3 ? 1 : level + 1); ++object)
            {
                for (std::uint64_t offset = 0; offset < (object < 0 ? kWorldSize : kFighterSize); offset += 4)
                {
                    for (const std::int32_t value : values)
                    {
                        std::uint64_t at = 0;
                        if (object < 0)
                            CHECK(hero.Game.Read(hero.Anchor(), &at, 8));
                        else
                            at = hero.Fighter(object);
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
            CHECK(hero.Shown("health") == 100 && hero.Shown("x") == (level == 2 ? 12 : 3));
            Win(hero, level);
        }

        // Values frozen where the world was do not hurt the program.
        void OldAddressesStayFrozen(const std::filesystem::path& program)
        {
            Learner learner(program);
            Player& hero = learner.Hero;
            hero.GoTo(1);
            for (int i = 0; i < 40; ++i)
            {
                for (const std::uint64_t offset : { kX, kHealth, kShells })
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
                CHECK_MSG(cave != 0 && ends.size() == 13, std::to_string(ends.size()) + " functions");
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
            for (int level = 1; level <= 3; ++level)
            {
                const int start = level == 1 ? kPlay1 : level == 2 ? kPlay2 : kPlay3;
                std::string won;
                int ended = 0;
                open(level);
                for (const std::vector<std::uint8_t>& load : registers)
                {
                    for (const std::int32_t number : { 0, 1, 2, 3, 4, 5, 6, 7, 8, 70, 71, -1 })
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
                    Win(learner->Hero, level);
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
            hero.GoTo(3);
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
            CHECK_EQ(hero.Place(), kPlay3 + 32);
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
            for (int level = 1; level <= 3; ++level)
            {
                struct
                {
                    Tutorial::Fighter People[3];
                    Tutorial::World Field;
                } memory{};
                Tutorial::World& world = memory.Field;
                for (int i = 0; i < 3; ++i)
                    memory.People[i] = { 4.0f + 8.0f * static_cast<float>(i), 0.0f, 0.0f, 0.0f, 100, 5, i ? 2 : 1, 1.0f, 0.0f, 8.0f, 13.0f, 32.0f, 0.0f };
                world = { &memory.People[0], { &memory.People[1], &memory.People[2] }, level, 0, { { 20.0f, 1.0f }, { 23.0f, 1.0f } }, { { 6.0f, 1.0f, 20.0f, 1 }, { 9.0f, 1.0f, 20.0f, 2 } } };
                const Tutorial::Cast cast{ &world, world.You, { world.Others[0], world.Others[1] }, level < 3 ? level : 0 };
                const auto picture = [&] { return corners([&] { Tutorial::DrawField(&cast, { level, 0x7F, true, "note", 0.2f, true }, 600.0f); }); };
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

        // Level 2 by many shots in a moment instead of code that looks at who is hit. Both are brought to the last hit before they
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
                hero->GoTo(2);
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
                            for (int i = 0; i * slice < 2500 && hero->Place() >= kPlay2 && hero->Place() < kText3 && hero->Shown("health") < 100; ++i)
                            {
                                hero->Hold(i % 2 == 0 ? first : second, 10);
                                hero->Tick(slice);
                            }
                            hero->Game.Say("release shoot");
                            ++tries;
                            if (hero->Place() == kText3)
                            {
                                ++wins;
                                open();
                            }
                            hero->Game.Say("restart");
                        }
                    }
                }
            }
            CHECK_MSG(wins == 0, std::to_string(wins) + " of " + std::to_string(tries) + " bursts win level 2");
        }

        // The same with frozen values: a full magazine and no pause.
        void FrozenPauseDoesNotWin(const std::filesystem::path& program)
        {
            Learner learner(program);
            Player& hero = learner.Hero;
            hero.GoTo(2);
            learner.Freeze(Hex(hero.Anchor()), { "0", Hex(kShells) }, "5");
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
                for (int i = 0; i < 30 && hero.Place() < kText3 && hero.Shown("health") < 100; ++i)
                {
                    learner.Pause(110);
                    hero.Hold(i / 4 % 2 == 0 ? "right" : "left", 10);
                    hero.Tick(90);
                }
                hero.Game.Say("release shoot");
                wins += hero.Place() == kText3;
                hero.Game.Say("restart");
            }
            CHECK_MSG(wins == 0, "a frozen pause wins level 2");
        }

        // Who fell in level 2 stands again after a defeat.
        void DefeatBringsBothBack(const std::filesystem::path& program)
        {
            Player hero(program);
            hero.GoTo(2);
            CHECK(hero.Set(hero.Fighter(2) + kHealth, 10) && hero.Set(hero.Fighter(2) + kWait, 900.0f) && hero.Set(hero.Fighter(1) + kWait, 0.5f));
            hero.Game.Say("shoot");
            hero.Tick(400);
            CHECK_EQ(hero.Place(), kPlay2 + 2);
            hero.Tick(2000);
            CHECK_EQ(hero.Place(), kPlay2);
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
            timed("level 1", [&] { WinShells(program); });
            timed("level 2", [&] { WinTwoAgainstOne(program); });
            timed("level 3", [&] { WinLockedDoor(program); });
            timed("fair play", [&] { FairPlayLoses(program); });
            timed("half ways", [&] { HalfWaysLose(program); });
            for (int level = 1; level <= 3; ++level)
            {
                timed("flips", [&] { FlipsDoNotWin(program, level); });
                timed("patches", [&] { PatchesDoNotWin(program, level); });
                timed("strange values", [&] { StrangeValues(program, level); });
            }
            timed("hint of level 3", [&] { HintOfTheLastPlatformWorks(program); });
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
