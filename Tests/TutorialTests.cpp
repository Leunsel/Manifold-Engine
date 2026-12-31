#include "TutorialKit.h"

#include "App/Engine.h"
#include "Core/Text.h"
#include "Lua/LuaEngine.h"
#include "Scan/PointerScan.h"
#include "Scan/StaticPointers.h"
#include "Templates/TemplateGenerator.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <thread>

namespace Manifold::Tests
{
    namespace
    {
        constexpr int kStages = 16;
        constexpr int kSteps = 8;

        // Changed code or constants outside the learner's section stop the progress, and nothing is lost once they are back.
        void CheckLedger(const std::filesystem::path& program)
        {
            TutorialProcess tutorial(program);
            CHECK_EQ(tutorial.Say("place"), std::string("0"));
            const unsigned char padding[] = { 0xCC, 0xCC, 0xCC, 0xCC };
            const unsigned char breakpoint = 0x90;
            const std::uint64_t code = tutorial.Find(".text", padding, sizeof(padding));
            const wchar_t message[] = L"Direct3D 11 could not be started.";
            const std::uint64_t constant = tutorial.Find(".rdata", message, sizeof(message));
            for (const std::uint64_t address : { code, constant })
            {
                CHECK(address != 0);
                unsigned char before = 0;
                CHECK(tutorial.Read(address, &before, 1));
                CHECK(tutorial.Write(address, &breakpoint, 1));
                CHECK_EQ(tutorial.Say("place"), std::string("changed"));
                CHECK_EQ(tutorial.Say("start"), std::string("refused"));
                CHECK(tutorial.Write(address, &before, 1));
                CHECK_EQ(tutorial.Say("place"), std::string("0"));
            }
            CHECK_EQ(tutorial.Say("start"), std::string("ok"));
            const std::string after = tutorial.Say("place");
            CHECK_MSG(after != "0" && after != "changed", after);
            CHECK_EQ(tutorial.Say("start"), std::string("refused"));
        }

        // Where the solution with the engine found things, as offsets into the program. The checks after it go straight to a step with them.
        struct Finds
        {
            std::uint64_t Health = 0;
            std::uint64_t Hidden = 0;
            std::uint64_t Energy = 0;
            std::uint64_t Ammunition = 0;
            std::uint64_t Number = 0;
            std::uint64_t SetNumber = 0;
            std::uint64_t Purse = 0;
            std::uint64_t Runner = 0;
            std::uint64_t TakeHit = 0;
            std::uint64_t Fleet = 0;
            std::uint64_t Fighters = 0;
            std::uint64_t Damage = 0;
        };

        std::string Start(int step)
        {
            return std::to_string(step * kStages);
        }

        std::string Solved(int step)
        {
            return std::to_string(step * kStages + kStages - 1);
        }

        // The number behind a name, as the screen shows it.
        std::string Shown(TutorialProcess& tutorial, const std::string& name)
        {
            const std::string state = tutorial.Say("state");
            const std::size_t at = state.find(name);
            if (at == std::string::npos)
                return state;
            const std::size_t from = at + name.size() + 1;
            return state.substr(from, state.find_first_of(" ;", from) - from);
        }

        bool Scan(Engine& engine, const Scan::ScanOptions& options, bool first)
        {
            const Status started = engine.Scanner().Start(engine.Process(), options, first);
            CHECK_MSG(started.Ok(), started.Text);
            while (started && !engine.Scanner().Poll())
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            return started && engine.Scanner().LastError().Ok();
        }

        std::vector<std::uint64_t> Results(Engine& engine)
        {
            std::vector<std::uint64_t> addresses;
            Scan::ScanRecord record;
            for (std::uint64_t i = 0; i < std::min<std::uint64_t>(engine.Scanner().Count(), 1000) && engine.Scanner().Record(i, record); ++i)
                addresses.push_back(record.Address);
            return addresses;
        }

        // Exact scans for the number on the screen until one address is left.
        std::uint64_t FindShown(Engine& engine, TutorialProcess& tutorial, const std::string& name, Scan::ValueType type, const std::string& change)
        {
            Scan::ScanOptions options;
            options.Type = type;
            options.Value = Shown(tutorial, name);
            engine.Scanner().Reset();
            Scan(engine, options, true);
            for (int i = 0; i < 15 && engine.Scanner().Count() > 1; ++i)
            {
                CHECK_EQ(tutorial.Say(change), std::string("ok"));
                options.Value = Shown(tutorial, name);
                Scan(engine, options, false);
            }
            const std::vector<std::uint64_t> found = Results(engine);
            std::string places;
            for (const std::uint64_t address : found)
                places += " " + engine.Describe(address);
            CHECK_MSG(found.size() == 1, name + " " + std::to_string(found.size()) + " addresses are left:" + places);
            return found.size() == 1 ? found.front() : 0;
        }

        void Pause(Engine& engine, int milliseconds)
        {
            const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
            do
            {
                engine.Tick();
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            } while (std::chrono::steady_clock::now() < until);
        }

        // What a watch window lists while the learner presses the buttons.
        std::vector<Debug::WatchEntry> Watch(Engine& engine, TutorialProcess& tutorial, Debug::WatchKind kind, std::uint64_t address, int size, const std::vector<std::string>& commands)
        {
            int id = 0;
            const Status attached = engine.EnsureDebugger();
            const Status started = attached ? engine.Debugger().StartWatch(kind, address, size, id) : attached;
            CHECK_MSG(started.Ok(), started.Text);
            Debug::Watch watch;
            for (int i = 0; started && i < 50 && watch.Entries.size() < (kind == Debug::WatchKind::InstructionAccesses ? commands.size() : 1); ++i)
            {
                for (const std::string& command : commands)
                    tutorial.Say(command);
                Pause(engine, 20);
                engine.Debugger().CopyWatch(id, watch);
            }
            engine.Debugger().RemoveWatch(id);
            CHECK(!watch.Entries.empty());
            return watch.Entries;
        }

        std::string TextAt(Engine& engine, std::uint64_t address)
        {
            return engine.Disassembler().Read(*engine.Process(), address, nullptr).Text();
        }

        // The only instruction that writes to an address, and it is the one the lesson names.
        std::uint64_t Writer(Engine& engine, TutorialProcess& tutorial, std::uint64_t address, const std::string& command, const std::string& lesson)
        {
            const std::vector<Debug::WatchEntry> entries = Watch(engine, tutorial, Debug::WatchKind::Writes, address, 4, { command });
            CHECK_EQ(entries.size(), std::size_t(1));
            if (entries.empty())
                return 0;
            CHECK_MSG(TextAt(engine, entries.front().Instruction) == lesson, TextAt(engine, entries.front().Instruction) + " instead of " + lesson);
            return entries.front().Instruction;
        }

        // Create Script > Code injection at an instruction, with one text of it replaced, and Execute.
        void Inject(Engine& engine, std::uint64_t address, const std::string& what, const std::string& with)
        {
            Templates::Library library;
            library.Load(engine.Lua().State());
            const Templates::TemplateInfo* info = library.Find("manifold.builtin.code-injection");
            CHECK(info != nullptr);
            if (!info)
                return;
            Templates::GenerationRequest request;
            request.Address = address;
            request.Ask.Ask = [](const std::string&, const std::string&, const std::string& value) -> std::optional<std::string> { return value; };
            std::string script = Templates::Generate(engine, library, *info, request).Text.value_or("");
            const std::size_t at = script.find(what);
            CHECK_MSG(at != std::string::npos, "no \"" + what + "\" in\n" + script);
            if (at == std::string::npos)
                return;
            script.replace(at, what.size(), with);
            Asm::AaMemory memory;
            const Asm::AaResult result = engine.AutoAssemble(script, Asm::AaSection::Whole, memory, false, "tutorial");
            CHECK_MSG(result.Ok(), result.Error.Text + "\n" + script);
        }

        Table::MemoryRecord& Freeze(Engine& engine, const std::string& address, const std::vector<std::string>& offsets, const std::string& value)
        {
            Table::MemoryRecord& record = engine.Table().AddValue("Frozen " + address, address, Scan::ValueType::FourBytes);
            record.Offsets = offsets;
            const Status written = engine.WriteRecord(record, value);
            CHECK_MSG(written.Ok(), written.Text);
            const Status active = engine.SetActive(record, true);
            CHECK_MSG(active.Ok(), active.Text);
            return record;
        }

        // The five moves of a pointer step while the engine freezes with the interval of a new installation.
        void RunTest(Engine& engine, TutorialProcess& tutorial, int step)
        {
            CHECK_EQ(tutorial.Say("test"), std::string("ok"));
            for (int move = 1; move <= 5; ++move)
            {
                CHECK_EQ(tutorial.Say("place"), std::to_string(step * kStages + move));
                CHECK_EQ(tutorial.Say("next"), std::string("refused"));
                Pause(engine, engine.Options().FreezeIntervalMs + 30);
                tutorial.Say("tick 1000");
            }
        }

        bool Finish(TutorialProcess& tutorial, int step)
        {
            const int failures = Totals().Failures;
            const std::string place = tutorial.Say("place");
            CHECK_MSG(place == (step <= 3 ? Start(step) : Solved(step)), "step " + std::to_string(step) + " is at " + place + ": " + tutorial.Say("state"));
            CHECK_MSG(tutorial.Say("state").find("next on") != std::string::npos, "step " + std::to_string(step) + ": " + tutorial.Say("state"));
            CHECK_EQ(tutorial.Say("next"), std::string("ok"));
            CHECK_EQ(tutorial.Say("place"), Start(step + 1));
            return Totals().Failures == failures;
        }

        // Every step as its hint says, with nothing the engine does not find out by itself.
        Finds SolveWithEngine(const std::filesystem::path& program)
        {
            TutorialProcess tutorial(program);
            Settings settings;
            Engine engine(settings);
            const Status opened = engine.OpenProcess(MakeProcessId(tutorial.Id()));
            CHECK_MSG(opened.Ok(), opened.Text);
            Finds finds;
            if (!opened)
                return finds;
            const auto module = engine.Process()->MainModule();
            CHECK(module.has_value());
            const std::uint64_t base = module ? module->Base : 0;
            const auto write = [&](std::uint64_t address, Scan::ValueType type, const std::string& value)
                {
                    Table::MemoryRecord& record = engine.Table().AddValue("Value", Hex(address), type);
                    const Status written = engine.WriteRecord(record, value);
                    CHECK_MSG(written.Ok(), written.Text);
                };
            CHECK_EQ(tutorial.Say("start"), std::string("ok"));

            const std::uint64_t health = FindShown(engine, tutorial, "Health:", Scan::ValueType::FourBytes, "hit");
            write(health, Scan::ValueType::FourBytes, "1000");
            if (!Finish(tutorial, 1))
                return finds;

            Scan::ScanOptions unknown;
            unknown.Mode = Scan::Compare::Unknown;
            engine.Scanner().Reset();
            Scan(engine, unknown, true);
            unknown.Mode = Scan::Compare::DecreasedBy;
            for (int i = 0; i < 12 && (i == 0 || engine.Scanner().Count() > 1); ++i)
            {
                CHECK_EQ(tutorial.Say("hit"), std::string("ok"));
                unknown.Value = Shown(tutorial, "The last hit took");
                unknown.Value.pop_back();
                Scan(engine, unknown, false);
            }
            const std::vector<std::uint64_t> hidden = Results(engine);
            CHECK_MSG(hidden.size() == 1, std::to_string(hidden.size()) + " addresses are left of the unknown health");
            if (!hidden.empty())
                write(hidden.front(), Scan::ValueType::FourBytes, "5000");
            if (!Finish(tutorial, 2))
                return finds;

            const std::uint64_t energy = FindShown(engine, tutorial, "Health:", Scan::ValueType::Float, "hit");
            const std::uint64_t ammunition = FindShown(engine, tutorial, "Ammunition:", Scan::ValueType::Double, "shoot");
            write(energy, Scan::ValueType::Float, "5000");
            CHECK_EQ(tutorial.Say("next"), std::string("refused"));
            write(ammunition, Scan::ValueType::Double, "5000");
            if (!Finish(tutorial, 3))
                return finds;

            const std::uint64_t number = FindShown(engine, tutorial, "Number:", Scan::ValueType::FourBytes, "change");
            const std::uint64_t setNumber = Writer(engine, tutorial, number, "change", "mov [rcx+10],edx");
            const std::uint8_t nothing[] = { 0x90, 0x90, 0x90 };
            CHECK(engine.Process()->Write(setNumber, nothing, sizeof(nothing)).Ok());
            const std::string kept = Shown(tutorial, "Number:");
            const std::string clicks = Shown(tutorial, "Clicks:");
            CHECK_EQ(tutorial.Say("change"), std::string("ok"));
            CHECK_EQ(Shown(tutorial, "Number:"), kept);
            CHECK(Shown(tutorial, "Clicks:") != clicks);
            if (!Finish(tutorial, 4))
                return finds;

            const std::uint64_t coins = FindShown(engine, tutorial, "Coins:", Scan::ValueType::FourBytes, "change");
            const std::vector<Scan::StaticPointer> pointers = Scan::FindStaticPointers(*engine.Process(), { .Target = coins });
            CHECK_MSG(pointers.size() == 1 && pointers.front().Offset(coins) == 0x18, std::to_string(pointers.size()) + " static pointers to the coins");
            // by hand: the offset of the writing instruction, and a scan for the start of the block
            Writer(engine, tutorial, coins, "change", "mov [rcx+18],edx");
            const auto holders = [&](std::uint64_t block)
                {
                    Scan::ScanOptions options;
                    options.Type = Scan::ValueType::EightBytes;
                    options.Hex = true;
                    options.Value = Hex(block);
                    engine.Scanner().Reset();
                    Scan(engine, options, true);
                    return Results(engine);
                };
            const std::vector<std::uint64_t> byHand = holders(coins - 0x18);
            if (!pointers.empty())
            {
                CHECK_MSG(std::count(byHand.begin(), byHand.end(), pointers.front().Address) == 1, std::to_string(byHand.size()) + " places hold the start of the block");
                std::printf("  the start of the block of step 5 is at %zu places\n", byHand.size());
                CHECK_EQ(tutorial.Say("move"), std::string("ok"));
                Freeze(engine, engine.Symbols().ModuleOffset(pointers.front().Address), { "18" }, "5000");
                RunTest(engine, tutorial, 5);
            }
            if (!Finish(tutorial, 5))
                return finds;

            const std::uint64_t runner = FindShown(engine, tutorial, "Health:", Scan::ValueType::FourBytes, "hit");
            const std::uint64_t takeHit = Writer(engine, tutorial, runner, "hit", "dec dword ptr [rcx+10]");
            Inject(engine, takeHit, "dec dword ptr [rcx+10]", "add dword ptr [rcx+10],2");
            const int before = std::atoi(Shown(tutorial, "Health:").c_str());
            CHECK_EQ(tutorial.Say("hit"), std::string("ok"));
            CHECK_EQ(Shown(tutorial, "Health:"), std::to_string(before + 2));
            if (!Finish(tutorial, 6))
                return finds;

            const std::uint64_t charge = FindShown(engine, tutorial, "Charge:", Scan::ValueType::FourBytes, "change");
            const Scan::ProcessPointerSource source(engine.Process(), {});
            Scan::PointerResults paths;
            const Status scanned = Scan::ScanPointers(source, { .Target = charge, .MaxLevel = 4 }, paths);
            CHECK_MSG(scanned.Ok(), scanned.Text);
            CHECK_EQ(tutorial.Say("move"), std::string("ok"));
            const std::uint64_t moved = FindShown(engine, tutorial, "Charge:", Scan::ValueType::FourBytes, "change");
            Scan::PointerResults rescanned;
            CHECK(Scan::RescanPointers(Scan::ProcessPointerSource(engine.Process(), {}), paths, { .Address = moved, .Value = {} }, rescanned).Ok());
            std::printf("  step 7: %llu paths, %llu after the rescan\n", static_cast<unsigned long long>(paths.Count()), static_cast<unsigned long long>(rescanned.Count()));
            Scan::PointerPath path;
            CHECK(rescanned.Read(0, path) && path.Count == 4);
            std::vector<std::string> offsets;
            for (int i = 0; i < path.Count; ++i)
                offsets.push_back(Hex(path.Offsets[i]));
            CHECK_MSG(offsets == std::vector<std::string>({ "8", "30", "10", "28" }), rescanned.PathText(path));
            // by hand: from the charge back to the program, one block after the other
            std::uint64_t at = moved;
            for (int level = 0; level < 4; ++level)
            {
                const std::vector<Debug::WatchEntry> entries = Watch(engine, tutorial, level == 0 ? Debug::WatchKind::Writes : Debug::WatchKind::Accesses, at, level == 0 ? 4 : 8, { "change" });
                if (entries.empty())
                    break;
                const std::string text = TextAt(engine, entries.front().Instruction);
                const std::int64_t offset = engine.Disassembler().Read(*engine.Process(), entries.front().Instruction, nullptr).Memory.Displacement;
                const std::vector<std::uint64_t> found = holders(at - static_cast<std::uint64_t>(offset));
                std::printf("  step 7 by hand: %s, then %zu places\n", text.c_str(), found.size());
                CHECK(!found.empty());
                at = found.empty() ? 0 : found.front();
            }
            CHECK_EQ(at, base + path.ModuleOffset);
            Freeze(engine, engine.Symbols().ModuleOffset(base + path.ModuleOffset), offsets, "5000");
            RunTest(engine, tutorial, 7);
            if (!Finish(tutorial, 7))
                return finds;

            const std::uint64_t ada = FindShown(engine, tutorial, "Ada:", Scan::ValueType::Float, "hit 1");
            const std::uint64_t damage = Writer(engine, tutorial, ada, "hit 1", "movss [rcx+14],xmm0");
            std::vector<std::uint64_t> hit;
            for (const Debug::WatchEntry& entry : Watch(engine, tutorial, Debug::WatchKind::InstructionAccesses, damage, 1, { "hit 1", "hit 2", "hit 3", "hit 4" }))
                hit.push_back(entry.Accessed);
            std::sort(hit.begin(), hit.end());
            CHECK_MSG(hit.size() == 4 && hit.front() == ada, std::to_string(hit.size()) + " addresses");
            std::vector<int> telling;
            for (int offset = 0; hit.size() == 4 && offset < 0x1C; offset += 4)
            {
                std::array<std::uint32_t, 4> field{};
                for (std::size_t i = 0; i < 4; ++i)
                    CHECK(engine.Process()->ReadExact(hit[i] - 0x14 + static_cast<std::uint64_t>(offset), &field[i], 4));
                if (field[0] == field[1] && field[2] == field[3] && field[0] != field[2] && offset != 0x14)
                    telling.push_back(offset);
            }
            CHECK_MSG(telling == std::vector<int>({ 0x18 }), std::to_string(telling.size()) + " fields tell the sides apart");
            Inject(engine, damage, "// your code here", "cmp dword ptr [rcx+18],1\n  je exit");
            CHECK_EQ(tutorial.Say("fight"), std::string("ok"));
            if (!Finish(tutorial, 8))
                return finds;
            CHECK_EQ(tutorial.Say("next"), std::string("refused"));

            finds = { health - base, hidden.empty() ? 0 : hidden.front() - base, energy - base, ammunition - base, number - base, setNumber - base, pointers.empty() ? 0 : pointers.front().Address - base,
                runner - base, takeHit - base, path.ModuleOffset, ada - 0x14 - base, damage - 9 - base };
            engine.CloseProcess();
            CHECK(tutorial.Running());
            return finds;
        }

        // A tutorial that is brought to any step without the engine, with what the solution before found. The shortcuts are tried on it.
        class Walk final
        {
        public:
            Walk(const std::filesystem::path& program, const Finds& finds, int step)
                : m_program(program), m_finds(finds)
            {
                Restart(step);
            }

            TutorialProcess& Tutorial() { return *m_tutorial; }
            TutorialProcess* operator->() { return m_tutorial.get(); }
            std::uint64_t At(std::uint64_t offset) const { return m_base + offset; }

            template <class T>
            T Get(std::uint64_t address) const
            {
                T value{};
                CHECK(m_tutorial->Read(address, &value, sizeof(value)));
                return value;
            }

            template <class T>
            void Set(std::uint64_t address, const T& value) const
            {
                CHECK(m_tutorial->Write(address, &value, sizeof(value)));
            }

            void Restart(int step)
            {
                m_tutorial = std::make_unique<TutorialProcess>(m_program);
                CHECK_EQ(m_tutorial->Say("start"), std::string("ok"));  // the first answer: from here on the program is loaded
                m_base = m_tutorial->FindSection(".text")->Base - 0x1000;
                for (int i = 1; i < step; ++i)
                {
                    Solve(i);
                    CHECK_EQ(m_tutorial->Say("next"), std::string("ok"));
                }
                CHECK_EQ(m_tutorial->Say("place"), Start(step));
            }

            // Where the number of a pointer step is now.
            std::uint64_t Held(int step) const
            {
                if (step == 5)
                    return Get<std::uint64_t>(At(m_finds.Purse)) + 0x18;
                std::uint64_t block = Get<std::uint64_t>(At(m_finds.Fleet));
                for (const std::uint64_t offset : { 0x8, 0x30, 0x10 })
                    block = Get<std::uint64_t>(block + offset);
                return block + 0x28;
            }

            // Runs an action with other code at an address and puts the old code back.
            void With(std::uint64_t address, const std::vector<std::uint8_t>& code, const std::string& action)
            {
                std::vector<std::uint8_t> before(code.size());
                CHECK(m_tutorial->Read(address, before.data(), before.size()));
                CHECK(m_tutorial->Write(address, code.data(), code.size()));
                CHECK_EQ(m_tutorial->Say(action), std::string("ok"));
                CHECK(m_tutorial->Write(address, before.data(), before.size()));
            }

            void Solve(int step)
            {
                switch (step)
                {
                case 1:
                    Set<std::int32_t>(At(m_finds.Health), 1000);
                    break;
                case 2:
                    Set<std::int32_t>(At(m_finds.Hidden), 5000);
                    break;
                case 3:
                    Set<float>(At(m_finds.Energy), 5000.0f);
                    Set<double>(At(m_finds.Ammunition), 5000.0);
                    break;
                case 4:
                    With(At(m_finds.SetNumber), { 0x90, 0x90, 0x90 }, "change");
                    break;
                case 6:  // add dword ptr [rcx+10],2 / inc dword ptr [rcx+18] / ret, over the gap behind the function
                    With(At(m_finds.TakeHit), { 0x83, 0x41, 0x10, 0x02, 0xFF, 0x41, 0x18, 0xC3 }, "hit");
                    break;
                case 8:  // cmp dword ptr [rcx+18],1 / je to the ret, and the code as it was
                    With(At(m_finds.Damage), { 0x83, 0x79, 0x18, 0x01, 0x74, 0x0E, 0xF3, 0x0F, 0x10, 0x41, 0x14, 0xF3, 0x0F, 0x5C, 0xC1, 0xF3, 0x0F, 0x11, 0x41, 0x14, 0xC3 }, "fight");
                    break;
                default:
                    CHECK_EQ(m_tutorial->Say("test"), std::string("ok"));
                    for (int move = 0; move < 5; ++move)
                    {
                        Set<std::int32_t>(Held(step), 5000);
                        m_tutorial->Say("tick 1000");
                    }
                    break;
                }
                CHECK_EQ(m_tutorial->Say("place"), step <= 3 ? Start(step) : Solved(step));
            }

        private:
            std::filesystem::path m_program;
            Finds m_finds;
            std::unique_ptr<TutorialProcess> m_tutorial;
            std::uint64_t m_base = 0;
        };

        using Memory = std::map<std::uint64_t, std::uint8_t>;

        Memory Writable(Walk& walk)
        {
            Memory memory;
            for (const TutorialProcess::Section& section : walk->Sections())
            {
                std::vector<std::uint8_t> bytes(section.Writable ? section.Size : 0);
                CHECK(bytes.empty() || walk->Read(section.Base, bytes.data(), bytes.size()));
                for (std::size_t i = 0; i < bytes.size(); ++i)
                    memory.emplace_hint(memory.end(), section.Base - walk.At(0) + i, bytes[i]);
            }
            return memory;
        }

        struct Flip
        {
            std::uint64_t Offset = 0;
            std::vector<std::uint8_t> Bytes;
        };

        // The cells of 1, 2, 4 and 8 bytes that are not the same any more, with what is in them later, and all of them together as the last one.
        std::vector<std::vector<Flip>> Changed(const Memory& before, const Memory& after, const std::function<bool(std::uint64_t)>& leaveOut)
        {
            std::vector<std::vector<Flip>> flips;
            std::vector<Flip> all;
            for (std::uint64_t width = 1; width <= 8; width *= 2)
            {
                std::uint64_t last = ~0ull;
                for (const auto& [offset, byte] : after)
                {
                    const std::uint64_t cell = offset / width * width;
                    if (before.at(offset) == byte || leaveOut(offset))
                        continue;
                    if (width == 1)
                        all.push_back({ offset, { byte } });
                    if (cell == last)
                        continue;
                    last = cell;
                    Flip flip{ cell, {} };
                    for (std::uint64_t i = 0; i < width; ++i)
                        flip.Bytes.push_back(after.contains(cell + i) ? after.at(cell + i) : 0);
                    flips.push_back({ flip });
                }
            }
            flips.push_back(all);
            return flips;
        }

        std::vector<std::uint8_t> Number(std::int32_t value)
        {
            std::vector<std::uint8_t> bytes(sizeof(value));
            std::memcpy(bytes.data(), &value, sizeof(value));
            return bytes;
        }

        // Every record that is different after a step was solved gets its later value in a tutorial that still stands before the step, one after the
        // other and all together, and the state object gets small numbers. The place must not go forward and Next must be refused.
        void CheckFlips(const std::filesystem::path& program, const Finds& finds, int step)
        {
            const bool pointers = step == 5 || step == 7;
            Walk solved(program, finds, step);
            const Memory first = Writable(solved);
            for (const char* line : { "place", "state", "tick 1", "next" })
                solved->Say(line);
            const Memory before = Writable(solved);
            solved.Solve(step);
            const Memory after = Writable(solved);
            CHECK_EQ(solved->Say("next"), std::string("ok"));
            const Memory later = Writable(solved);

            const auto within = [](std::uint64_t offset, std::uint64_t start, std::uint64_t size)
                {
                    return offset >= start && offset < start + size;
                };
            const auto leaveOut = [&](std::uint64_t offset)
                {
                    // Talking alone changes these: the reader of the commands, no part of the tutorial.
                    if (first.at(offset) != before.at(offset))
                        return true;
                    // The value of the step itself. Writing it is the task.
                    return (step == 1 && within(offset, finds.Health, 4)) || (step == 2 && within(offset, finds.Hidden, 4)) || (step == 3 && within(offset, finds.Energy, 4));
                };
            std::vector<std::vector<Flip>> flips = Changed(before, after, leaveOut);
            for (std::vector<Flip>& flip : Changed(before, later, leaveOut))
                flips.push_back(std::move(flip));
            const std::size_t changes = flips.size();
            // The state object from the ledger, which lies 24 hex before the first health, to the last fighter. Before it lies only the pointer to its virtual functions.
            for (std::uint64_t offset = finds.Health - 0x24; offset < finds.Fighters + 4 * 0x1C; offset += 4)
            {
                for (const std::int32_t number : { 1, 2, step + 1, -1 })
                    flips.push_back({ { offset, Number(number) } });
            }

            // The whole object of a program that is one step further, with its seal and its salt.
            Flip object{ finds.Health - 0x24, {} };
            for (std::uint64_t offset = object.Offset; offset < finds.Fighters + 4 * 0x1C; ++offset)
                object.Bytes.push_back(later.at(offset));
            flips.push_back({ object });

            Walk walk(program, finds, step);
            int ended = 0;
            std::string forward;
            const auto attempt = [&](const std::vector<Flip>& flip, bool testing)
                {
                    if (testing)
                        walk->Say("test");
                    std::vector<std::vector<std::uint8_t>> now;
                    for (const Flip& cell : flip)
                    {
                        now.emplace_back(cell.Bytes.size());
                        walk->Read(walk.At(cell.Offset), now.back().data(), now.back().size());
                        walk->Write(walk.At(cell.Offset), cell.Bytes.data(), cell.Bytes.size());
                    }
                    walk->Say(testing ? "tick 1000" : "tick 1");
                    const std::string place = walk->Say("place");
                    const std::string next = walk->Say("next");
                    for (std::size_t i = 0; i < flip.size(); ++i)
                        walk->Write(walk.At(flip[i].Offset), now[i].data(), now[i].size());
                    const std::string back = walk->Say("place");
                    if (back == "(ended)")
                    {
                        ++ended;
                        walk.Restart(step);
                        return;
                    }
                    const std::string running = testing ? std::to_string(step * kStages + 1) : Start(step);
                    const bool stays = (place == Start(step) || place == running || place == "changed") && next == "refused" && (back == Start(step) || back == running);
                    if (!stays)
                    {
                        forward += " " + Hex(flip.front().Offset) + (flip.size() > 1 ? "..." : "") + " (" + std::to_string(flip.front().Bytes.size()) + " bytes): " + place + ", " + next + ", " + back + ";";
                        walk.Restart(step);
                    }
                };
            for (const std::vector<Flip>& flip : flips)
                attempt(flip, false);
            for (std::size_t i = pointers ? 0 : flips.size(); i < flips.size(); ++i)
                attempt(flips[i], true);
            CHECK_MSG(forward.empty(), "step " + std::to_string(step) + " went on after writing" + forward);
            std::printf("  step %d: %zu changed cells and %zu small numbers written, the program ended %d times\n", step, changes, flips.size() - changes - 1, ended);
            walk.Solve(step);
            CHECK_EQ(walk->Say("next"), std::string("ok"));
        }

        int RunTutorialTests(const std::filesystem::path& target)
        {
            const int before = Totals().Failures;
            for (const wchar_t* program : { L"Manifold-Tutorial.exe", L"Manifold-Tutorial-Game.exe" })
                CheckLedger(target.parent_path() / program);
            const std::filesystem::path program = target.parent_path() / L"Manifold-Tutorial.exe";
            const Finds finds = SolveWithEngine(program);
            if (Totals().Failures != before)
                return Totals().Failures - before;
            for (int step = 1; step <= kSteps; ++step)
                CheckFlips(program, finds, step);
            return Totals().Failures - before;
        }
    }

    MANIFOLD_SUITE("tutorial-basics", "Tutorial", 136, [](const SuiteContext& context) { return RunTutorialTests(context.Target); });
}
