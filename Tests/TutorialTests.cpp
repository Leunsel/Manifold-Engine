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
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <thread>

namespace Manifold::Tests
{
    using namespace std::string_view_literals;

    namespace
    {
        constexpr int kStages = 16;
        constexpr int kSteps = 8;
        constexpr int kHitButton = 328;  // where Take a hit is in the first step, in pixels at 100 %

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

        // What a watch window lists while the learner presses the buttons. It stays open, as it does for a learner, until the next one is needed.
        std::vector<Debug::WatchEntry> Watch(Engine& engine, TutorialProcess& tutorial, Debug::WatchKind kind, std::uint64_t address, int size, const std::vector<std::string>& commands)
        {
            for (const int open : engine.Debugger().WatchIds())
                engine.Debugger().RemoveWatch(open);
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
            CHECK_EQ(tutorial.Say("start"), std::string("ok"));  // the first answer: from here on the program is loaded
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
            CHECK_MSG(paths.Count() == 1, std::to_string(paths.Count()) + " paths to the charge");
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
            for (const int id : engine.Debugger().WatchIds()) // as the hint says: the script would be made from the breakpoint of this watch
                engine.Debugger().StopWatch(id);
            std::sort(hit.begin(), hit.end());
            CHECK_MSG(hit.size() == 4 && hit.front() == ada, std::to_string(hit.size()) + " addresses");
            CHECK_EQ(engine.Evaluate(engine.Describe(ada) + "-14").value_or(0), ada - 0x14); // as it is typed into Structure Dissect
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

            // Where a pointer on the way to the number of a pointer step is now: 0 is the one in the program, and the last one is the number itself.
            std::uint64_t On(int step, std::size_t level) const
            {
                std::uint64_t at = At(step == 5 ? m_finds.Purse : m_finds.Fleet);
                for (std::size_t i = 0; i < level; ++i)
                    at = Get<std::uint64_t>(at) + (step == 5 ? 0x18 : std::array{ 0x8, 0x30, 0x10, 0x28 }[i]);
                return at;
            }

            static std::size_t Levels(int step) { return step == 5 ? 1 : 4; }
            std::uint64_t Held(int step) const { return On(step, Levels(step)); }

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
            // An answer is here before the program is done with writing it. Until then its output is locked and half reset, which no step changes.
            ::Sleep(30);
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

        // Ends a program that does not answer for two seconds.
        class Guard final
        {
        public:
            Guard()
                : m_thread([this]
                      {
                          for (; !m_stop; ::Sleep(20))
                          {
                              const HANDLE process = m_process;
                              if (process && ::GetTickCount64() > m_since + 2000 && m_process.exchange(nullptr))  // m_since may be newer than the time read before it
                                  ::TerminateProcess(process, 1);
                          }
                      })
            {
            }

            ~Guard()
            {
                m_stop = true;
                m_thread.join();
            }

            void Watch(HANDLE process)
            {
                m_since = ::GetTickCount64();
                m_process = process;
            }

        private:
            std::atomic<HANDLE> m_process{ nullptr };
            std::atomic<ULONGLONG> m_since{ 0 };
            std::atomic<bool> m_stop{ false };
            std::thread m_thread;
        };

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
            Guard guard;
            std::string ended;
            std::string forward;
            const auto attempt = [&](const std::vector<Flip>& flip, bool testing)
                {
                    guard.Watch(walk->Handle());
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
                    guard.Watch(nullptr);
                    if (back == "(ended)")
                    {
                        ended += " " + Hex(flip.front().Offset);
                        walk.Restart(step);
                        return;
                    }
                    const std::string running = testing ? std::to_string(step * kStages + 1) : Start(step);
                    const bool stays = (place == Start(step) || place == running || place == "changed") && next == "refused" && (back == Start(step) || back == running || back == "changed");
                    if (back == "changed")  // the program wrote a new seal meanwhile, and the old bytes came back over it
                        walk.Restart(step);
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
            std::printf("  step %d: %zu changed cells and %zu small numbers written%s%s\n", step, changes, flips.size() - changes - 1, ended.empty() ? "" : ", the program ended at", ended.c_str());
            walk.Solve(step);
            CHECK_EQ(walk->Say("next"), std::string("ok"));
        }

        // The place did not go forward: before the step, or in the test of a pointer step that is lost.
        bool Before(Walk& walk, int step)
        {
            const std::string place = walk->Say("place");
            return place == Start(step) && walk->Say("next") == "refused";
        }

        // Only the buttons, without the engine: no step can be passed.
        void CheckFairPlay(const std::filesystem::path& program, const Finds& finds)
        {
            Walk walk(program, finds, 1);
            for (int step = 1; step <= kSteps; ++step)
            {
                bool passed = false;
                for (int i = 0; i < 60; ++i)
                {
                    for (const char* line : { "hit", "shoot", "change", "move", "hit 1", "hit 2", "hit 3", "hit 4", "tick 20" })
                        walk->Say(line);
                    if (step == 8 && i % 3 == 0)
                        walk->Say("fight");
                    passed = passed || !Before(walk, step);
                }
                for (int i = 0; i < 5; ++i)
                {
                    walk->Say("test");
                    for (int move = 0; move < 6; ++move)
                        walk->Say("tick 1000");
                    passed = passed || !Before(walk, step);
                }
                CHECK_MSG(!passed, "step " + std::to_string(step) + " was passed with the buttons alone: " + walk->Say("state"));
                walk.Solve(step);
                CHECK_EQ(walk->Say("next"), std::string("ok"));
            }
        }

        // Holds a number from outside and from inside the program, without a pause, while the action runs: faster than any freeze.
        void Hold(Walk& walk, std::uint64_t address, std::int32_t number, const std::function<void()>& action)
        {
            std::vector<std::uint8_t> loop = { 0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xC7, 0x00, 0, 0, 0, 0, 0xEB, 0xF8 }; // mov rax,address / mov dword ptr [rax],number / jmp to the write
            std::memcpy(loop.data() + 2, &address, sizeof(address));
            std::memcpy(loop.data() + 12, &number, sizeof(number));
            void* page = ::VirtualAllocEx(walk->Handle(), nullptr, loop.size(), MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
            CHECK(page && ::WriteProcessMemory(walk->Handle(), page, loop.data(), loop.size(), nullptr));
            const HANDLE inside = ::CreateRemoteThread(walk->Handle(), nullptr, 0, reinterpret_cast<LPTHREAD_START_ROUTINE>(page), nullptr, 0, nullptr);
            CHECK(inside != nullptr);
            std::atomic<bool> stop{ false };
            std::thread outside([&]
                {
                    while (!stop)
                        ::WriteProcessMemory(walk->Handle(), reinterpret_cast<void*>(address), &number, sizeof(number), nullptr);
                });
            action();
            stop = true;
            outside.join();
            if (inside)
            {
                ::TerminateThread(inside, 0);
                ::CloseHandle(inside);
            }
        }

        // The shortcut each step invites to.
        void CheckShortcuts(const std::filesystem::path& program, const Finds& finds)
        {
            {
                Walk walk(program, finds, 3);
                for (const float value : { 4999.5f, -5000.0f, std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN() })
                {
                    walk.Set<float>(walk.At(finds.Energy), value);
                    walk.Set<double>(walk.At(finds.Ammunition), 6000.0);
                    CHECK_MSG(Before(walk, 3), walk->Say("state"));
                    walk.Set<float>(walk.At(finds.Energy), 6000.0f);
                    walk.Set<double>(walk.At(finds.Ammunition), value);
                    CHECK_MSG(Before(walk, 3), walk->Say("state"));
                }
            }

            for (const int step : { 4, 6 })
            {
                Walk walk(program, finds, step);
                const std::uint64_t number = walk.At(step == 4 ? finds.Number : finds.Runner);
                bool passed = false;
                Hold(walk, number, 4321, [&]
                    {
                        for (int i = 0; i < 150; ++i)
                        {
                            walk->Say(step == 4 ? "change" : "hit");
                            passed = passed || !Before(walk, step);
                        }
                    });
                CHECK_MSG(!passed, "step " + std::to_string(step) + " was passed with a frozen number");
                if (step == 6)
                {
                    for (int i = 0; i < 100; ++i)
                    {
                        const std::int32_t health = walk.Get<std::int32_t>(number);
                        walk->Say("hit");
                        walk.Set<std::int32_t>(number, health + 2);
                        passed = passed || !Before(walk, step);
                    }
                    CHECK_MSG(!passed, "step 6 was passed by writing the health after every hit");
                    walk.With(walk.At(finds.TakeHit), { 0x83, 0x41, 0x10, 0x02, 0x90, 0x90 }, "hit");
                    const std::string state = walk->Say("state");
                    CHECK_MSG(state.find("not counted") != std::string::npos, state);
                    CHECK_MSG(Before(walk, step), "step 6 was passed although the hits are not counted");
                }
                // Right for one number in eight: test dl,7 / jne to the old code / ret, and test byte ptr [rcx+10],7 / jne to the old code / add 2, count, ret.
                const std::vector<std::uint8_t> seldom = step == 4 ? std::vector<std::uint8_t>{ 0xF6, 0xC2, 0x07, 0x75, 0x01, 0xC3, 0x89, 0x51, 0x10, 0xFF, 0x41, 0x18, 0xC3 } :
                                                                     std::vector<std::uint8_t>{ 0xF6, 0x41, 0x10, 0x07, 0x75, 0x08, 0x83, 0x41, 0x10, 0x02, 0xFF, 0x41, 0x18, 0xC3, 0xFF, 0x49, 0x10, 0xFF, 0x41, 0x18, 0xC3 };
                for (int i = 0; i < 60; ++i)
                {
                    walk.With(walk.At(step == 4 ? finds.SetNumber : finds.TakeHit), seldom, step == 4 ? "change" : "hit");
                    passed = passed || !Before(walk, step);
                }
                CHECK_MSG(!passed, "step " + std::to_string(step) + " was passed with code that is right for one number in eight");
                walk.Solve(step);
                CHECK_EQ(walk->Say("next"), std::string("ok"));
            }

            for (const int step : { 5, 7 })
            {
                Walk walk(program, finds, step);
                const std::uint64_t pointer = walk.At(step == 5 ? finds.Purse : finds.Fleet);
                const std::size_t record = step == 5 ? 16 : 40; // the pointer and what the program notes about it
                std::vector<std::uint64_t> places;
                std::vector<std::uint8_t> kept(record);
                // What is written again and again while the test runs: the address of the first block, the address of every block that was seen before the
                // last move, the first pointer and the first block, and these with the notes of the program.
                for (int kind = 0; kind < 4; ++kind)
                {
                    std::uint64_t last = walk.Held(step);
                    places = { last };
                    CHECK(walk->Read(pointer, kept.data(), kept.size()));
                    CHECK_EQ(walk->Say("test"), std::string("ok"));
                    walk.Set<std::int32_t>(walk.Held(step), 5000);
                    if (kind == 3)
                    {
                        places = { walk.Held(step) };
                        CHECK(walk->Read(pointer, kept.data(), kept.size()));
                    }
                    std::string reached;
                    for (int tick = 0; tick < 60; ++tick)
                    {
                        for (const std::uint64_t place : places)
                            walk.Set<std::int32_t>(place, 5000);
                        if (kind >= 2)
                            CHECK(walk->Write(pointer, kept.data(), kind == 2 ? 8 : kept.size()));
                        walk->Say("tick 100");
                        if (kind == 1 && tick % 10 == 9)
                            places.push_back(std::exchange(last, walk.Held(step)));
                        reached = std::max(reached, walk->Say("place"));
                    }
                    CHECK_MSG(reached <= std::to_string(step * kStages + 2), "step " + std::to_string(step) + " got to " + reached + " without the pointer, way " + std::to_string(kind));
                    CHECK_MSG(Before(walk, step), walk->Say("state"));
                    CHECK_EQ(walk->Say("move"), std::string("ok"));
                }
                // A pointer in the middle is held at its first block, with the old number behind it: fewer pointers than there are.
                for (std::size_t level = 1; level < Walk::Levels(step); ++level)
                {
                    const auto block = walk.Get<std::uint64_t>(walk.On(step, level));
                    const std::uint64_t number = walk.Held(step);
                    CHECK_EQ(walk->Say("test"), std::string("ok"));
                    for (int tick = 0; tick < 60; ++tick)
                    {
                        walk.Set<std::uint64_t>(walk.On(step, level), block);
                        walk.Set<std::int32_t>(number, 5000);
                        walk->Say("tick 100");
                    }
                    CHECK_MSG(Before(walk, step), "step " + std::to_string(step) + " was passed with pointer " + std::to_string(level + 1) + " held at an old block");
                    CHECK_EQ(walk->Say("move"), std::string("ok"));
                }
                // The next blocks are as far away as the last two were from each other, and they are full of 5000 before anybody looks where the number is.
                if (step == 5)
                {
                    const std::uint64_t first = walk.Held(step) & ~0xFFFull;
                    CHECK_EQ(walk->Say("move"), std::string("ok"));
                    const std::uint64_t second = walk.Held(step) & ~0xFFFull;
                    const std::vector<std::int32_t> full(0x400, 5000);
                    CHECK_EQ(walk->Say("test"), std::string("ok"));
                    for (int tick = 0; tick < 60; ++tick)
                    {
                        for (std::uint64_t i = 1; i <= 20; ++i)
                            walk->Write(second + i * (second - first), full.data(), 0x1000);
                        walk->Say("tick 100");
                    }
                    CHECK_MSG(Before(walk, step), "step 5 was passed with the addresses of the next blocks worked out before");
                    CHECK_EQ(walk->Say("move"), std::string("ok"));
                }
                // The number is not on the screen while the test runs, so it can not be searched for with the program paused.
                CHECK_EQ(walk->Say("test"), std::string("ok"));
                const std::string shown = walk->Say("state");
                CHECK_MSG(shown.find(std::to_string(walk.Get<std::int32_t>(walk.Held(step)))) == std::string::npos, shown);
                CHECK_EQ(walk->Say("move"), std::string("refused"));
                walk.Solve(step);
                CHECK_EQ(walk->Say("next"), std::string("ok"));
            }

            Walk walk(program, finds, 8);
            const std::uint64_t damage = walk.At(finds.Damage);
            struct Code
            {
                const char* Name;
                std::vector<std::uint8_t> Bytes;
                int Clicks = 20;
            };
            const Code codes[] = {
                { "no damage for anybody", { 0xC3 } },
                { "everybody falls at once", { 0xC7, 0x41, 0x14, 0, 0, 0, 0, 0xC3 } },
                { "everybody has 9999", { 0xC7, 0x41, 0x14, 0x00, 0x3C, 0x1C, 0x46, 0xC3 } },
                { "everybody has NaN", { 0xC7, 0x41, 0x14, 0x00, 0x00, 0xC0, 0x7F, 0xC3 } },
                { "everybody is healed", { 0xF3, 0x0F, 0x58, 0x49, 0x14, 0xF3, 0x0F, 0x11, 0x49, 0x14, 0xC3 } },
                { "everybody is put on the other side", { 0xC7, 0x41, 0x18, 2, 0, 0, 0, 0xF3, 0x0F, 0x10, 0x41, 0x14, 0xF3, 0x0F, 0x5C, 0xC1, 0xF3, 0x0F, 0x11, 0x41, 0x14, 0xC3 } },
                // test byte ptr [rcx+10],1 / jne to the old code / ret: right in one fight of sixteen
                { "an even level is spared, by luck", { 0xF6, 0x41, 0x10, 0x01, 0x75, 0x01, 0xC3, 0xF3, 0x0F, 0x10, 0x41, 0x14, 0xF3, 0x0F, 0x5C, 0xC1, 0xF3, 0x0F, 0x11, 0x41, 0x14, 0xC3 }, 200 },
                // mov eax,ecx / and eax,FFF / cmp eax,38 / jb to the ret / cmp dword ptr [rcx-38],0 / jne to the old code / ret: right in one fight of six, so only a few clicks
                { "the first two in memory are spared", { 0x89, 0xC8, 0x25, 0xFF, 0x0F, 0, 0, 0x83, 0xF8, 0x38, 0x72, 0x06, 0x83, 0x79, 0xC8, 0x00, 0x75, 0x01, 0xC3, 0xF3, 0x0F, 0x10, 0x41, 0x14, 0xF3, 0x0F, 0x5C, 0xC1, 0xF3, 0x0F, 0x11, 0x41, 0x14, 0xC3 }, 2 },
            };
            for (const auto& [name, code, clicks] : codes)
            {
                bool passed = false;
                for (int i = 0; i < clicks; ++i)
                {
                    walk.With(damage, code, "fight");
                    passed = passed || !Before(walk, 8);
                }
                CHECK_MSG(!passed, std::string("step 8 was passed with: ") + name);
            }
            // Only one blow of each ten hurts, always the same one, counted anew for every fight (its fighters lie in another page).
            const auto page = reinterpret_cast<std::uint64_t>(::VirtualAllocEx(walk->Handle(), nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
            std::vector<std::uint8_t> counts = { 0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0x48, 0x89, 0xCA, 0x48, 0xC1, 0xEA, 0x0C, // mov rax,page+100 / mov rdx,rcx / shr rdx,C
                0x48, 0x39, 0x10, 0x74, 0x07, 0x48, 0x89, 0x10, 0x83, 0x60, 0x08, 0x00,                                         // cmp [rax],rdx / je over / mov [rax],rdx / and dword ptr [rax+8],0
                0xFF, 0x40, 0x08, 0x83, 0x78, 0x08, 0x0A, 0x75, 0x04, 0x83, 0x60, 0x08, 0x00,                                   // inc dword ptr [rax+8] / cmp dword ptr [rax+8],A / jne over / and dword ptr [rax+8],0
                0x83, 0x78, 0x08, 0, 0x74, 0x01, 0xC3,                                                                         // cmp dword ptr [rax+8],the one / je to the old code / ret
                0xF3, 0x0F, 0x10, 0x41, 0x14, 0xF3, 0x0F, 0x5C, 0xC1, 0xF3, 0x0F, 0x11, 0x41, 0x14, 0xC3 };
            const std::uint64_t data = page + 0x100;
            std::memcpy(counts.data() + 2, &data, sizeof(data));
            std::vector<std::uint8_t> there = { 0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xE0 }; // mov rax,page / jmp rax
            std::memcpy(there.data() + 2, &page, sizeof(page));
            for (std::uint8_t one = 0; one < 10; ++one)
            {
                counts[45] = one;
                CHECK(walk->Write(page, counts.data(), counts.size()));
                for (int i = 0; i < 3; ++i)
                    walk.With(damage, there, "fight");
                CHECK_MSG(Before(walk, 8), "step 8 was passed by counting the blows, number " + std::to_string(one));
            }
            for (int i = 0; i < 4; ++i)
                walk.Set<float>(walk.At(finds.Fighters) + 0x1C * static_cast<std::uint64_t>(i) + 0x14, i < 2 ? 1e9f : 0.5f);
            CHECK_EQ(walk->Say("fight"), std::string("ok"));
            CHECK_MSG(Before(walk, 8), "step 8 was passed with the healths of the four on the screen");
            // The random numbers of Windows switched off inside the tutorial: every number is the lowest one.
            const auto random = reinterpret_cast<std::uint64_t>(::GetProcAddress(::LoadLibraryW(L"cryptbase.dll"), "SystemFunction036"));
            const std::vector<std::uint8_t> zeros = { 0x49, 0x89, 0xF8, 0x48, 0x89, 0xCF, 0x89, 0xD1, 0x31, 0xC0, 0xF3, 0xAA, 0x4C, 0x89, 0xC7, 0xB0, 0x01, 0xC3 };
            for (int i = 0; i < 5; ++i)
                walk.With(random, zeros, "fight");
            CHECK_MSG(Before(walk, 8), "step 8 was passed without random numbers");
            walk.Solve(8);
            CHECK_EQ(walk->Say("next"), std::string("ok"));
        }

        // The program stands still between two moves, and the number is looked for in its blocks without the pointer: where it was in a block before, or
        // as the number of four digits that it is on the screen.
        void CheckPaused(const std::filesystem::path& program, const Finds& finds)
        {
            for (const int step : { 5, 7 })
            {
                for (const bool byPlace : { true, false })
                {
                    Walk walk(program, finds, step);
                    const std::uint64_t before = walk.Held(step) & 0xFFF;
                    CHECK_EQ(walk->Say("test"), std::string("ok"));
                    for (int round = 0; round < 5; ++round)
                    {
                        MEMORY_BASIC_INFORMATION region{};
                        for (std::uint64_t at = 0; ::VirtualQueryEx(walk->Handle(), reinterpret_cast<const void*>(at), &region, sizeof(region)); at += region.RegionSize)
                        {
                            at = reinterpret_cast<std::uint64_t>(region.BaseAddress);
                            if (region.State != MEM_COMMIT || region.Type != MEM_PRIVATE || region.Protect != PAGE_READWRITE || region.RegionSize != 0x1000 || region.AllocationBase != region.BaseAddress)
                                continue;
                            const auto numbers = walk.Get<std::array<std::int32_t, 0x400>>(at);
                            for (std::size_t i = 1; i < numbers.size(); ++i)
                            {
                                if (byPlace ? i * 4 == before : numbers[i] >= 1000 && numbers[i] < 5000 && numbers[i - 1] == 0) // not the upper half of a pointer
                                    walk.Set<std::int32_t>(at + i * 4, 5000);
                            }
                        }
                        walk->Say("tick 1000");
                    }
                    CHECK_MSG(Before(walk, step), "step " + std::to_string(step) + " was passed without the pointer, the number found by its " + (byPlace ? "place in the block: " : "four digits: ") + walk->Say("state"));
                }
            }
        }

        // The program stands still after every move, and one scan between two addresses finds the new numbers without the pointer: nothing but the blocks of the
        // program lies there, as the addresses of a few moves show, and as 8 Bytes the pointers in them are too big. Then all of them become 5000, or one
        // after the other does until the screen says 5000, and the wrong ones get their old number back, with or without time that goes by.
        void CheckScanned(const std::filesystem::path& program, const Finds& finds)
        {
            for (const int step : { 5, 7 })
            {
                for (const char* const way : { "all numbers changed", "one number tried after the other", "one number tried after the other without a tick" })
                {
                    const bool all = way == "all numbers changed"sv;
                    Walk walk(program, finds, step);
                    Settings settings;
                    Engine engine(settings);
                    CHECK(engine.OpenProcess(MakeProcessId(walk->Id())).Ok());
                    Scan::ScanOptions options;
                    options.Type = Scan::ValueType::EightBytes;
                    options.Mode = Scan::Compare::Between;
                    options.Value = "1";
                    options.Value2 = "2147483647";
                    options.Start = 0x30000000000;
                    options.Stop = 0x7F0000000000;
                    options.Alignment = 8;
                    std::set<std::uint64_t> old;
                    bool there = false;
                    for (int round = 0; round < 25 && walk->Say("place") != Solved(step); ++round) // one block in sixty lies below the first address: then the test starts again
                    {
                        if (walk->Say("place") == Start(step))
                            CHECK_EQ(walk->Say("test"), std::string("ok"));
                        engine.Scanner().Reset();
                        Scan(engine, options, true);
                        std::vector<std::uint64_t> found = Results(engine);
                        std::erase_if(found, [&](std::uint64_t address) { return !old.insert(address).second; });
                        // Bad luck: the right one is the last that is tried.
                        there = std::partition(found.begin(), found.end(), [real = walk.Held(step)](std::uint64_t address) { return address != real; }) != found.end() || there;
                        for (const std::uint64_t address : found)
                        {
                            const auto number = walk.Get<std::int32_t>(address);
                            walk.Set<std::int32_t>(address, 5000);
                            if (all)
                                continue;
                            if (!std::string_view(way).ends_with("tick"))
                                walk->Say("tick 10");
                            if (walk->Say("state").find(": 5000") != std::string::npos)
                                break;
                            walk.Set<std::int32_t>(address, number);
                        }
                        walk->Say("tick 1000");
                    }
                    CHECK(there);
                    CHECK_MSG(walk->Say("state").find("not yours") != std::string::npos, walk->Say("state"));
                    CHECK_MSG(Before(walk, step), "step " + std::to_string(step) + " was passed without the pointer, one scan for every move and " + way + ": " + walk->Say("state"));
                    walk.Solve(step);
                    CHECK_EQ(walk->Say("next"), std::string("ok"));
                }
            }
        }

        // One import with another function in it: every new block would be the command line, and one plain address right through all moves.
        void CheckImports(const std::filesystem::path& program, const Finds& finds)
        {
            const auto import = [](Walk& walk, std::string_view name) -> std::uint64_t
                {
                    const auto head = walk.Get<std::array<std::uint8_t, 0x1000>>(walk.At(0));
                    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(head.data() + reinterpret_cast<const IMAGE_DOS_HEADER*>(head.data())->e_lfanew);
                    std::uint64_t at = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
                    for (auto module = walk.Get<IMAGE_IMPORT_DESCRIPTOR>(walk.At(at)); module.Name; module = walk.Get<IMAGE_IMPORT_DESCRIPTOR>(walk.At(at += sizeof(module))))
                    {
                        std::uint64_t i = 0;
                        for (std::uint64_t text = 0; (text = walk.Get<std::uint64_t>(walk.At(module.OriginalFirstThunk + i))) != 0; i += 8)
                        {
                            char found[32]{};
                            if (!(text >> 63) && walk->Read(walk.At(text + 2), found, sizeof(found) - 1) && name == found)
                                return walk.At(module.FirstThunk + i);
                        }
                    }
                    CHECK_MSG(false, "no import " + std::string(name));
                    return 0;
                };
            for (const int step : { 5, 7 })
            {
                Walk walk(program, finds, step);
                const std::uint64_t place = import(walk, "VirtualAlloc");
                const auto real = walk.Get<std::uint64_t>(place);
                walk.Set(place, walk.Get<std::uint64_t>(import(walk, "GetCommandLineW")));
                walk->Say("move");
                const std::uint64_t address = walk.Held(step);
                walk->Say("test");
                for (int tick = 0; tick < 60; ++tick)
                {
                    walk->Write(address, Number(5000).data(), 4);
                    walk->Say("tick 100");
                }
                CHECK_MSG(Before(walk, step), "step " + std::to_string(step) + " was passed with one import changed and a plain address: " + walk->Say("state"));
                // While the program gets no block, a running test does not go on, and it does so again with the next one.
                walk.Set(place, real);
                CHECK_EQ(walk->Say("test"), std::string("ok"));
                walk.Set(place, walk.Get<std::uint64_t>(import(walk, "GetCommandLineW")));
                walk.Set<std::int32_t>(walk.Held(step), 5000);
                for (int tick = 0; tick < 5; ++tick)
                    walk->Say("tick 1000");
                CHECK_EQ(walk->Say("place"), std::to_string(step * kStages + 1));
                walk.Set(place, real);
                walk.Solve(step);
                CHECK_EQ(walk->Say("next"), std::string("ok"));
            }
            Walk walk(program, finds, 8);
            walk.Set(import(walk, "VirtualAlloc"), walk.Get<std::uint64_t>(import(walk, "GetCommandLineW")));
            CHECK_EQ(walk->Say("fight"), std::string("ok"));
            CHECK_MSG(Before(walk, 8), walk->Say("state"));
        }

        // The learner's code comes back with other numbers in the registers a function has to keep, as a script or a breakpoint can leave them. The code
        // itself does what it always did. No step is passed by that, and the program goes on.
        void CheckRegisters(const std::filesystem::path& program, const Finds& finds)
        {
            const std::vector<std::uint8_t> loads[] = { { 0x48, 0xC7, 0xC3 }, { 0x48, 0xC7, 0xC5 }, { 0x48, 0xC7, 0xC6 }, { 0x48, 0xC7, 0xC7 }, { 0x49, 0xC7, 0xC4 }, { 0x49, 0xC7, 0xC5 }, { 0x49, 0xC7, 0xC6 }, { 0x49, 0xC7, 0xC7 } };
            const std::vector<std::uint8_t> zeros = { 0x0F, 0x57, 0xF6, 0x0F, 0x57, 0xFF, 0x45, 0x0F, 0x57, 0xC0, 0x45, 0x0F, 0x57, 0xC9, 0x45, 0x0F, 0x57, 0xD2, 0x45, 0x0F, 0x57, 0xDB, 0x45, 0x0F, 0x57, 0xE4, 0x45, 0x0F, 0x57, 0xED,
                0x45, 0x0F, 0x57, 0xF6, 0x45, 0x0F, 0x57, 0xFF }; // xorps for xmm6 to xmm15
            struct Case
            {
                int Step;
                std::vector<std::uint8_t> Code;
                const char* Action;
                std::uint64_t Shown;
            };
            for (const Case& one : { Case{ 4, { 0x89, 0x51, 0x10 }, "change", finds.Number - 0x10 }, Case{ 5, { 0x89, 0x51, 0x18 }, "change", 0 }, Case{ 6, { 0xFF, 0x49, 0x10 }, "hit", finds.Runner - 0x10 },
                     Case{ 7, { 0x89, 0x51, 0x28 }, "change", 0 }, Case{ 8, { 0xF3, 0x0F, 0x10, 0x41, 0x14 }, "fight", 0 }, Case{ 8, { 0xF3, 0x0F, 0x10, 0x41, 0x14 }, "hit 1", 0 } })
            {
                Walk walk(program, finds, one.Step);
                const std::uint64_t found = walk->Find(".task", one.Code.data(), one.Code.size()) - walk.At(0);
                const std::uint64_t space = walk->FindSection(".task")->Base + 0x100 - walk.At(0);
                std::vector<std::uint8_t> old(24);
                CHECK(walk->Read(walk.At(found), old.data(), old.size()));
                Guard guard;
                std::string through;
                int ended = 0;
                int runs = 0;
                for (int which = 1; which < (one.Shown ? 512 : 256); ++which)  // a bit for each register, and one for: only in the call for the number on the screen
                {
                    for (const std::int32_t number : { 0, 1, 5, 2000, -1 })
                    {
                        if (ended == 100 || through.size() > 100)
                            break;
                        std::vector<std::uint8_t> code = number ? std::vector<std::uint8_t>{} : zeros;
                        for (int i = 0; i < 8; ++i)
                        {
                            if (!(which >> i & 1))
                                continue;
                            code.insert(code.end(), loads[i].begin(), loads[i].end());
                            const std::vector<std::uint8_t> bytes = Number(number);
                            code.insert(code.end(), bytes.begin(), bytes.end());
                        }
                        if (which >= 256)
                        {
                            const std::uint64_t shown = walk.At(one.Shown);
                            std::vector<std::uint8_t> only = { 0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0x48, 0x39, 0xC1, 0x75, static_cast<std::uint8_t>(code.size()) }; // mov rax,shown / cmp rcx,rax / jne over
                            std::memcpy(only.data() + 2, &shown, sizeof(shown));
                            code.insert(code.begin(), only.begin(), only.end());
                        }
                        code.insert(code.end(), old.begin(), old.end());
                        CHECK(walk->Write(walk.At(space), code.data(), code.size()));
                        const std::uint64_t at = walk.At(found);
                        std::vector<std::uint8_t> jump = { 0xE9, 0, 0, 0, 0 };
                        const auto distance = static_cast<std::int32_t>(space - found - jump.size());
                        std::memcpy(jump.data() + 1, &distance, sizeof(distance));
                        guard.Watch(walk->Handle());
                        walk->Write(at, jump.data(), jump.size());
                        walk->Say(one.Action);
                        walk->Write(at, old.data(), jump.size());
                        const std::string place = walk->Say("place");
                        guard.Watch(nullptr);
                        ++runs;
                        if (place == "(ended)")
                            ++ended;
                        else if (place != Start(one.Step))
                            through += " " + std::to_string(number) + " in " + Hex(static_cast<std::uint64_t>(which)) + " (" + place + ")";
                        else
                            continue;
                        walk.Restart(one.Step);
                    }
                }
                CHECK_MSG(through.empty(), "step " + std::to_string(one.Step) + " was passed with other registers:" + through);
                CHECK_MSG(ended == 0, "step " + std::to_string(one.Step) + ", " + one.Action + ": the program ended " + std::to_string(ended) + " times in " + std::to_string(runs) + " runs with other registers");
                walk.Solve(one.Step);
                CHECK_EQ(walk->Say("next"), std::string("ok"));
            }
        }

        // The conditional jumps of the functions that hold the checks, each turned around for one action and put back.
        void CheckPatches(const std::filesystem::path& program, const Finds& finds)
        {
            for (int step = 1; step <= kSteps; ++step)
            {
                Walk walk(program, finds, step);
                Settings settings;
                Engine engine(settings);
                CHECK(engine.OpenProcess(MakeProcessId(walk->Id())).Ok());
                const TutorialProcess::Section text = walk->FindSection(".text").value_or(TutorialProcess::Section{});
                std::string code(text.Size, '\0');
                CHECK(walk->Read(text.Base, code.data(), code.size()));
                // The checks hold 1000 or 5000 as a number in an instruction, or call the learner's code, or call the function that does (it saves the registers).
                const std::uint64_t task = walk->FindSection(".task").value_or(TutorialProcess::Section{}).Base;
                std::set<std::uint64_t> learners;
                const auto called = [&](std::size_t at)
                    {
                        std::int32_t distance = 0;
                        std::memcpy(&distance, code.data() + at + 1, sizeof(distance));
                        return code[at] == '\xE8' ? text.Base + at + 5 + static_cast<std::uint64_t>(static_cast<std::int64_t>(distance)) : 0;
                    };
                for (std::size_t at = 0; at + 5 <= code.size(); ++at)
                {
                    if (called(at) - task < 0x100)
                    {
                        if (const auto span = engine.FunctionAround(text.Base + at))
                            learners.insert(span->Start);
                    }
                }
                std::set<std::uint64_t> functions;
                std::vector<std::uint64_t> jumps;
                for (std::size_t at = 0; at + 5 <= code.size(); ++at)
                {
                    std::int32_t number = 0;
                    std::memcpy(&number, code.data() + at + 1, sizeof(number));
                    const bool calls = called(at) - task < 0x100 || learners.contains(called(at));
                    if (!calls && number != 1000 && number != 5000)
                        continue;
                    const auto span = engine.FunctionAround(text.Base + at);
                    if (!span || functions.contains(span->Start))
                        continue;
                    bool checks = false;
                    std::vector<std::uint64_t> found;
                    for (std::uint64_t place = span->Start; place < span->End;)
                    {
                        const Disasm::Instruction instruction = engine.Disassembler().Read(*engine.Process(), place, nullptr);
                        if (instruction.Kind == Disasm::Flow::ConditionalJump)
                            found.push_back(place + (instruction.Bytes[0] == 0x0F ? 1 : 0));
                        checks = checks || (instruction.Target && (*instruction.Target - task < 0x100 || learners.contains(*instruction.Target))) || (instruction.Mnemonic == "cmp" && (instruction.Text().ends_with(",3E8") || instruction.Text().ends_with(",1388")));
                        place = instruction.Next();
                    }
                    if (!checks)
                        continue;
                    functions.insert(span->Start);
                    jumps.insert(jumps.end(), found.begin(), found.end());
                }
                std::vector<std::string> actions = { "next" };
                if (step == 4)
                    actions = { "change", "next" };
                else if (step == 6)
                    actions = { "hit", "next" };
                else if (step == 8)
                    actions = { "fight", "next" };
                else if (step == 5 || step == 7)
                    actions = { "test", "tick 1000", "next" };
                std::string through;
                int ended = 0;
                Guard guard;
                const auto turned = [&](std::uint64_t jump, const std::function<void(std::uint8_t)>& turn)
                    {
                        guard.Watch(walk->Handle());
                        const std::uint8_t before = walk.Get<std::uint8_t>(jump);
                        turn(before ^ 1);
                        const std::string during = walk->Say("place");
                        walk->Write(jump, &before, 1);
                        const std::string place = walk->Say("place");
                        guard.Watch(nullptr);
                        if (place == "(ended)")
                            ++ended;
                        else if (during == Solved(step) || during == Start(step + 1) || !Before(walk, step))
                            through += " " + Hex(jump - walk.At(0)) + " (" + during + ", " + place + ")";
                        else
                            return;
                        walk.Restart(step);
                    };
                for (const std::uint64_t jump : jumps)
                {
                    turned(jump, [&](std::uint8_t other)
                        {
                            walk.Set<std::uint8_t>(jump, other);
                            for (const std::string& action : actions)
                                walk->Say(action);
                        });
                }
                // The jump is whole when the check begins, and the learner's code turns it around: mov rax,jump / mov byte ptr [rax],other / the old code.
                if (const std::uint64_t called = step == 4 ? finds.SetNumber : step == 6 ? finds.TakeHit : step == 8 ? finds.Damage : 0)
                {
                    for (const std::uint64_t jump : jumps)
                    {
                        turned(jump, [&](std::uint8_t other)
                            {
                                DWORD protection = 0;
                                ::VirtualProtectEx(walk->Handle(), reinterpret_cast<void*>(jump), 1, PAGE_EXECUTE_READWRITE, &protection);
                                const auto page = reinterpret_cast<std::uint64_t>(::VirtualAllocEx(walk->Handle(), nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
                                std::vector<std::uint8_t> code = { 0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xC6, 0x00, other };
                                std::memcpy(code.data() + 2, &jump, sizeof(jump));
                                const auto old = walk.Get<std::array<std::uint8_t, 16>>(walk.At(called));
                                code.insert(code.end(), old.begin(), old.end());
                                CHECK(walk->Write(page, code.data(), code.size()));
                                std::vector<std::uint8_t> there = { 0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xE0 }; // mov rax,page / jmp rax
                                std::memcpy(there.data() + 2, &page, sizeof(page));
                                walk->Write(walk.At(called), there.data(), there.size());
                                walk->Say(actions.front());
                                walk->Write(walk.At(called), old.data(), there.size());
                            });
                    }
                }
                CHECK_MSG(functions.size() >= 6 && jumps.size() >= 100, std::to_string(functions.size()) + " functions, " + std::to_string(jumps.size()) + " jumps");
                CHECK_MSG(through.empty(), "step " + std::to_string(step) + " went on with a jump turned around at" + through);
                std::printf("  step %d: %zu jumps in %zu functions turned around, the program ended %d times\n", step, jumps.size(), functions.size(), ended);
                walk.Solve(step);
                CHECK_EQ(walk->Say("next"), std::string("ok"));
            }
        }

        // Whatever is in the numbers and pointers a learner can reach, the program goes on answering and the step can still be done.
        void CheckOddValues(const std::filesystem::path& program, const Finds& finds)
        {
            // In the pointer steps every line moves the blocks, so what is written goes to the blocks of now.
            const auto pointers = [](Walk& walk, int step, const std::vector<std::uint8_t>& pattern)
                {
                    for (std::size_t level = 0; level <= Walk::Levels(step); ++level)
                    {
                        for (const std::uint64_t half : { 0, 4 })
                        {
                            for (const char* line : { "state", "change", "test", "tick 1000", "tick -5", "tick nan", "tick 1e308" })
                            {
                                for (const bool testing : { false, true })
                                {
                                    walk->Say("tick 2000"); // a test that runs is lost
                                    CHECK_EQ(walk->Say("move"), std::string("ok"));
                                    const std::uint64_t old = walk.Held(step);
                                    if (testing)
                                        CHECK_EQ(walk->Say("test"), std::string("ok"));
                                    CHECK(walk->Write(walk.On(step, level) + half, pattern.data(), pattern.size()));
                                    walk.Set<std::int32_t>(old, 5000);
                                    const std::string answer = walk->Say(line);
                                    CHECK_MSG(answer != "(ended)", "step " + std::to_string(step) + " ended at \"" + line + "\" with an odd value in pointer " + std::to_string(level + 1));
                                    if (answer == "(ended)")
                                        return;
                                }
                            }
                        }
                    }
                };
            const std::vector<std::uint8_t> patterns[] = { Number(0), Number(-1), Number(std::numeric_limits<std::int32_t>::min()), Number(std::numeric_limits<std::int32_t>::max()), Number(0x7FC00000), Number(0x7F800000),
                Number(static_cast<std::int32_t>(0xFF800000)), Number(0x7F7FFFFF), Number(1) };
            const std::vector<std::vector<std::uint64_t>> reached = { {}, { finds.Health }, { finds.Hidden }, { finds.Energy, finds.Ammunition, finds.Ammunition + 4 }, { finds.Number, finds.Number + 8 },
                {}, { finds.Runner, finds.Runner + 8 }, {},
                { finds.Fighters + 0x14, finds.Fighters + 0x18, finds.Fighters + 0x30, finds.Fighters + 0x4C, finds.Fighters + 0x68 } };
            for (int step = 1; step <= kSteps; ++step)
            {
                Walk walk(program, finds, step);
                std::vector<std::uint64_t> addresses;
                for (const std::uint64_t offset : reached[static_cast<std::size_t>(step)])
                    addresses.push_back(walk.At(offset));
                for (const std::vector<std::uint8_t>& pattern : patterns)
                {
                    if (step == 5 || step == 7)
                        pointers(walk, step, pattern);
                    for (const std::uint64_t address : addresses)
                    {
                        for (const char* line : { "state", "hit", "shoot", "change", "hit 1", "hit 2", "hit 3", "hit 4", "fight", "test", "tick 1000", "state", "move" })
                        {
                            CHECK(walk->Write(address, pattern.data(), pattern.size()));
                            CHECK(walk->Say(line) != "(ended)");
                        }
                        for (const char* line : { "", "hit 5", "hit  ", "next next", "tick nan", "tick 1e308", "tick -1e308" })
                            CHECK(walk->Say(line) != "(ended)");
                    }
                    walk->Say("tick 2000");
                    walk->Say("move");
                    CHECK_MSG(walk->Running(), "step " + std::to_string(step) + " ended with an odd value");
                    CHECK_EQ(walk->Say("place"), Start(step));
                }
                walk.Solve(step);
                CHECK_EQ(walk->Say("next"), std::string("ok"));
            }
        }

        // The program in its window: the buttons are where the picture shows them, and a scan finds the health and no copies of it that drawing leaves behind.
        void CheckWindow(const std::filesystem::path& program, const Finds& finds, wchar_t* desktop)
        {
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
            {
                Settings settings;
                Engine engine(settings);
                CHECK(engine.OpenProcess(MakeProcessId(info.dwProcessId)).Ok());
                const auto module = engine.HasProcess() ? engine.Process()->MainModule() : std::nullopt;
                const std::uint64_t health = module ? module->Base + finds.Health : 0;
                const auto click = [&](int x, int y)
                    {
                        const int scale = static_cast<int>(::GetDpiForWindow(window));
                        RECT client{};
                        ::GetClientRect(window, &client);
                        const LPARAM at = MAKELPARAM(x * scale / 96, y < 0 ? client.bottom + y * scale / 96 : y * scale / 96);
                        ::PostMessageW(window, WM_MOUSEMOVE, 0, at);
                        ::PostMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, at);
                        ::PostMessageW(window, WM_LBUTTONUP, 0, at);
                        ::Sleep(200);
                    };
                ::Sleep(300);
                click(60, -20);
                Scan::ScanOptions options;
                std::int32_t last = engine.HasProcess() ? engine.Process()->ReadValue<std::int32_t>(health).value_or(0) : 0;
                options.Value = std::to_string(last);
                Scan(engine, options, true);
                int hits = 0;
                for (int i = 0; i < 6 && engine.HasProcess(); ++i)
                {
                    click(60, kHitButton);
                    const std::int32_t now = engine.Process()->ReadValue<std::int32_t>(health).value_or(0);
                    hits += now < last;
                    last = now;
                    options.Value = std::to_string(now);
                    Scan(engine, options, false);
                }
                CHECK_MSG(hits == 6, std::to_string(hits) + " of 6 clicks on Take a hit took health");
                std::string places;
                for (const std::uint64_t address : Results(engine))
                    places += " " + engine.Describe(address);
                CHECK_MSG(engine.Scanner().Count() == 1, "the scan leaves" + places);
            }
            if (window)
                ::PostMessageW(window, WM_CLOSE, 0, 0);
            CHECK_MSG(::WaitForSingleObject(info.hProcess, 3000) == WAIT_OBJECT_0, "the tutorial does not close");
            ::TerminateProcess(info.hProcess, 1);
            ::CloseHandle(info.hThread);
            ::CloseHandle(info.hProcess);
        }

        // Anything in the array of the others while the test runs: the test ends, the program does not.
        void CheckOddOthers(const std::filesystem::path& program, const Finds& finds)
        {
            for (const int step : { 5, 7 })
            {
                Walk walk(program, finds, step);
                const std::uint64_t others = walk.At(finds.Fleet) + 0x28;
                int ended = 0;
                for (int entry = 0; entry < 7; ++entry)
                {
                    for (int field = 0; field < 3; ++field)
                    {
                        for (const std::uint64_t value : { 0ull, 1ull, ~0ull, 0x8000000000000000ull, 0x7FFFFFFFFFF8ull, 0x10000000001ull })
                        {
                            CHECK_EQ(walk->Say("test"), std::string("ok"));
                            const auto number = walk.Get<std::uint64_t>(others + static_cast<std::uint64_t>(entry) * 24);
                            CHECK(walk.Get<std::int32_t>(number) != 0);
                            walk.Set(others + static_cast<std::uint64_t>(entry) * 24 + static_cast<std::uint64_t>(field) * 8, value);
                            walk->Say("tick 10");
                            ended += walk->Say("place") == Start(step) && walk->Say("state").find("not yours") != std::string::npos;
                            CHECK(walk->Running());
                        }
                    }
                }
                CHECK_EQ(ended, 7 * 3 * 6);
            }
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
            const auto timed = [](const char* name, const std::function<void()>& check)
                {
                    const auto start = std::chrono::steady_clock::now();
                    check();
                    std::printf("  %s: %.1f s\n", name, std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
                };
            timed("records", [&]
                {
                    for (int step = 1; step <= kSteps; ++step)
                        CheckFlips(program, finds, step);
                });
            timed("fair play", [&] { CheckFairPlay(program, finds); });
            timed("shortcuts", [&] { CheckShortcuts(program, finds); });
            timed("paused", [&] { CheckPaused(program, finds); });
            timed("scanned", [&] { CheckScanned(program, finds); });
            timed("odd others", [&] { CheckOddOthers(program, finds); });
            timed("imports", [&] { CheckImports(program, finds); });
            timed("registers", [&] { CheckRegisters(program, finds); });
            timed("patches", [&] { CheckPatches(program, finds); });
            timed("odd values", [&] { CheckOddValues(program, finds); });
            // On a desktop of its own, so that no window appears on the one somebody works on.
            wchar_t name[] = L"Manifold tutorial tests";
            const HDESK desktop = ::CreateDesktopW(name, nullptr, nullptr, 0, GENERIC_ALL, nullptr);
            CHECK(desktop != nullptr);
            timed("window", [&]
                {
                    std::thread([&]
                        {
                            CHECK(::SetThreadDesktop(desktop));
                            CheckWindow(program, finds, name);
                        }).join();
                });
            ::CloseDesktop(desktop);
            return Totals().Failures - before;
        }
    }

    MANIFOLD_SUITE("tutorial-basics", "Tutorial", 136, [](const SuiteContext& context) { return RunTutorialTests(context.Target); });
}
