#include "Basics/Lessons.h"
#include "Basics/Stage.h"
#include "Basics/Task.h"
#include "Common/Crew.h"
#include "Common/Ledger.h"
#include "Common/Look.h"
#include "Common/Shell.h"

#include "Generated/IconsFontAwesome5.h"
#include "Layout/Layout.h"
#include "UI/Theme.h"

#include "imgui.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <windows.h>

namespace Tutorial
{
    namespace
    {
        // A place of the ledger is page * kStages + stage: 0 at the start of a page, 1 to kMoves while the test of a
        // pointer step runs, kSolved for a step whose solution is something the learner's code did.
        constexpr std::uint32_t kStages = 16;
        constexpr std::uint32_t kSolved = kStages - 1;
        constexpr std::uint32_t kMoves = 5;
        constexpr double kMoveSeconds = 1.0;
        constexpr int kCalls = 8;
        constexpr int kFights = 5;
        constexpr int kMostBlows = 2000;
        constexpr int kFullBar = 500;
        constexpr int kHeld = 5000;
        constexpr std::size_t kPage = 0x1000;
        constexpr int kTries = 16;
        constexpr int kOthers = 7;
        constexpr const char* kNames[4] = { "Ada", "Ben", "Cora", "Dirk" };

        namespace Layout = Manifold::Layout;

        // The buttons of a step and what they do.
        struct Action
        {
            const char* Label;
            const char* What;
        };

        constexpr Action kActions[PageCount][3] = {
            {},
            { { "Take a hit", "hit" } },
            { { "Take a hit", "hit" } },
            { { "Take a hit", "hit" }, { "Shoot", "shoot" } },
            { { "Change value", "change" } },
            { { "Change value", "change" }, { "Move", "move" }, { "Start the test", "test" } },
            { { "Take a hit", "hit" } },
            { { "Change value", "change" }, { "Move", "move" }, { "Start the test", "test" } },
            { { "Fight", "fight" } },
            {},
        };

        constexpr const char* kIcons[PageCount] = { ICON_FA_GRADUATION_CAP, ICON_FA_SEARCH, ICON_FA_QUESTION_CIRCLE, ICON_FA_PERCENT, ICON_FA_CODE, ICON_FA_LOCATION_ARROW, ICON_FA_SYRINGE, ICON_FA_SITEMAP, ICON_FA_USERS,
            ICON_FA_TROPHY };

        // What the last click showed, as the line above Next.
        enum Note
        {
            NoNote,
            NumberChanged,
            NumberHeldOnly,
            CoinsWrong,
            PointerWrong,
            OthersChanged,
            HitWrong,
            HitNotCounted,
            FriendFell,
            NobodyFell,
            NoteCount
        };

        constexpr const char* kNotes[NoteCount] = {
            "",
            "The code still runs: it wrote a new number.",
            "Your number stayed, but the code still writes any other number it gets. Take the instruction itself out.",
            "When the next move came, the number was not 5000. Start the test again.",
            "The pointer does not lead to the block of the program. Press Move to set it again.",
            "A number that is not yours was changed. During the test, other numbers lie in memory too, and only the pointer shows which one is yours. Start the test again.",
            "The code did not add 2 at every hit.",
            "The health is right, but the hits are not counted any more. Leave that instruction in your code.",
            "Lost: one of your side fell.",
            "Not won: the other side is still standing.",
        };

        // ∑ No generator of our own: its state would lie in memory, and held there it would repeat the "new" numbers and addresses.
        int Random(int low, int high)
        {
            return low + static_cast<int>(std::random_device{}() % static_cast<unsigned>(high - low + 1));
        }

        // Four digits, and never the number that is there now.
        int Another(int now)
        {
            const int number = Random(1000, 9998);
            return number < now ? number : number + 1;
        }

        // Memory of its own at an address nobody can guess, also not from the block before, and never given back: a frozen record may write to it at any time.
        // Nothing when it does not lie where the program asked for it: then somebody else says where the blocks go.
        // shortcut: 4 KB for each block for as long as the program runs, reuse old ones when someone clicks a million times
        template <class T>
        T* NewBlock()
        {
            for (int i = 0; i < kTries; ++i)
            {
                char* const page = reinterpret_cast<char*>(static_cast<std::uintptr_t>(Random(0x100, 0x7EFF)) << 32 | static_cast<std::uintptr_t>(Random(0, 0xFFFF)) << 16);
                if (::VirtualAlloc(page, kPage, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) == page)
                    return reinterpret_cast<T*>(page + 8 * Random(0, static_cast<int>((kPage - sizeof(T)) / 8)));
            }
            return nullptr;
        }

        // ∑ A call leaves copies of the numbers on the stack. In the window the next frame writes over them; without one they would stay, and
        //   a scan would find them beside the real ones. So Command only calls the real work, which is never inlined, and wipes the stack it used.
        //   The constructor wipes it for the addresses of the first blocks, to which a pointer scan would find a hundred ways.
        __declspec(noinline) void WipeStack()
        {
            // SecureZeroMemory is not enough here: clang sees that nobody reads the array and drops the call.
            volatile std::uint64_t below[0x1000];
            for (volatile std::uint64_t& cell : below)
                cell = 0;
        }

        bool Stands(const Fighter* fighter)
        {
            return fighter->Health > 0.0f;
        }

        // One fight on its own, with new fighters: nothing, or why it is not won.
        Note Fight()
        {
            auto* const ring = NewBlock<Fighter[4]>();
            if (!ring)
                return NobodyFell;
            int spots[4] = { 0, 1, 2, 3 };
            for (int i = 3; i > 0; --i)
                std::swap(spots[i], spots[Random(0, i)]);
            // ∑ Who is on which side is known from here. What the fighters say of themselves belongs to the learner.
            Fighter* sides[2][2];
            for (int i = 0; i < 4; ++i)
            {
                Fighter& fighter = (*ring)[spots[i]];
                ::strcpy_s(fighter.Name, kNames[i]);
                fighter.Level = Random(1, 20);
                fighter.Health = static_cast<float>(Random(50, 150));
                fighter.Team = i / 2 + 1;
                sides[i / 2][i % 2] = &fighter;
            }
            // ∑ One blow in ten is yours, counted and not left to chance: whoever makes all numbers the same, or lets one blow be enough, still loses.
            int yours = 0;
            for (int blow = 0; blow < kMostBlows; ++blow)
            {
                if (blow % 10 == 0)
                    yours = Random(0, 9);
                Fighter* const* hit = sides[blow % 10 == yours];
                Task<Damage>::Call(Stands(hit[0]) && (!Stands(hit[1]) || Random(0, 1) == 0) ? hit[0] : hit[1], static_cast<float>(Random(10, 20)));
                if (!Stands(sides[0][0]) || !Stands(sides[0][1]))
                    return FriendFell;
                if (!Stands(sides[1][0]) && !Stands(sides[1][1]))
                    return NoNote;
            }
            return NobodyFell;
        }

        bool PointerPage(std::uint32_t place)
        {
            return place / kStages == OnePointer || place / kStages == FourPointers;
        }

        bool Testing(std::uint32_t place)
        {
            return PointerPage(place) && place % kStages >= 1 && place % kStages <= kMoves;
        }

        class Basics final : public Program
        {
        public:
            Basics()
            {
                for (int i = 0; i < 4; ++i)
                {
                    ::strcpy_s(m_fighters[i].Name, kNames[i]);
                    m_fighters[i].Level = i == 0 || i == 3 ? 7 : 4;
                    m_fighters[i].Health = 100.0f;
                    m_fighters[i].Team = i / 2 + 1;
                }
                MoveBlocks(OnePointer * kStages);
                MoveBlocks(FourPointers * kStages);
                WipeStack();
            }

            void Update(double seconds) override
            {
                const auto place = m_ledger.Place();
                m_whole = place.has_value();
                if (!place)
                    return;
                m_shown = *place;
                if (!Testing(*place))
                    return;
                const std::uint32_t start = *place - *place % kStages;
                if (!OthersKept(*place))
                {
                    m_note = OthersChanged;
                    StartMove(*place, start);
                    return;
                }
                m_left -= seconds;
                if (m_left > 0.0)
                    return;
                const int* number = Number(*place);
                const bool held = number && *number == kHeld;
                m_note = held ? NoNote : number ? CoinsWrong : PointerWrong;
                StartMove(*place, !held ? start : *place == start + kMoves ? start + kSolved : *place + 1);
            }

            void Draw() override
            {
                ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
                const std::uint32_t page = std::min<std::uint32_t>(m_shown / kStages, Finished);
                const bool step = page != Welcome && page != Finished;
                const Lesson& lesson = kLessons[page];
                const bool solved = m_whole && Solved(m_shown);
                Footer footer{ page == Finished ? nullptr : page == Welcome ? ICON_FA_PLAY "  Start" : "Next  " ICON_FA_ARROW_RIGHT, Layout::ButtonKind::Accent, solved, ICON_FA_CHECK_CIRCLE, "", ManifoldTheme::Success };
                if (!m_whole)
                {
                    footer.Icon = ICON_FA_EXCLAMATION_CIRCLE;
                    footer.Status = "The tutorial's own code or records were changed (a breakpoint in its code counts too). Undo your change to go on, or start the tutorial again.";
                    footer.Color = ManifoldTheme::Error;
                }
                else if (m_note > NoNote && m_note < NoteCount)
                {
                    footer.Icon = ICON_FA_EXCLAMATION_TRIANGLE;
                    footer.Status = kNotes[m_note];
                    footer.Color = ManifoldTheme::Warning;
                }
                else if (solved && step)
                    footer.Status = "Done. Go on with Next.";

                BeginPage(56.0f);
                Header(kIcons[page], lesson.Title, step ? "Step" : nullptr, static_cast<int>(page), Finished - 1);
                ImGui::PushID(static_cast<int>(page));
                BeginBody(footer);
                if (!step)
                    Banner(nullptr, page == Finished);
                Paragraphs(lesson.Text, ManifoldTheme::Label);
                if (page == Welcome)
                    ImGui::TextColored(ManifoldTheme::Accent, ICON_FA_MICROCHIP "  Manifold-Tutorial.exe, process ID %lu", ::GetCurrentProcessId());
                Layout::Spacing(Layout::Space::Xs);
                if (step)
                {
                    Goal(lesson.Goal);
                    DrawTask(page, solved);
                }
                else
                    Paragraphs(lesson.Goal, ManifoldTheme::Label);
                if (lesson.Hint && HintHeader())
                {
                    ImGui::Indent();
                    Paragraphs(lesson.Hint, ManifoldTheme::Label);
                    ImGui::Unindent();
                }
                EndBody();
                ImGui::PopID();
                if (EndPage(footer))
                    Do(page == Welcome ? "start" : "next");
            }

            std::string Command(std::string_view line) override
            {
                std::string answer = Answer(line);
                WipeStack();
                return answer;
            }

        private:
            __declspec(noinline) std::string Answer(std::string_view line)
            {
                // ∑ A command is a frame too, or its answer would tell of numbers that nobody looked at.
                Update(0.0);
                const auto place = m_ledger.Place();
                if (line == "place")
                    return place ? std::to_string(*place) : "changed";
                if (line == "state")
                    return !place ? "changed" : Shown(*place) + (Solved(*place) ? "; next on; " : "; next off; ") + kNotes[std::clamp<int>(m_note, 0, NoteCount - 1)];
                return Do(line) ? "ok" : "refused";
            }

            // What a click does. Where the learner stands comes from the ledger, whatever page was drawn.
            bool Do(std::string_view what)
            {
                const auto place = m_ledger.Place();
                if (!place)
                    return false;
                m_note = NoNote;
                const std::uint32_t page = *place / kStages;
                if (what == (page == Welcome ? "start" : "next"))
                    return Solved(*place) && m_ledger.Move(*place, (page + 1) * kStages);
                switch (page)
                {
                case ExactValue:
                    return what == "hit" && TakeFrom(m_health, Random(1, 5), 100);
                case UnknownStart:
                    if (what != "hit")
                        return false;
                    m_lastHit = Random(1, 20);
                    return TakeFrom(m_hidden, m_lastHit, Random(300, kFullBar));
                case Fractions:
                    if (what == "shoot")
                        return TakeFrom(m_ammunition, Random(3, 40) / 10.0, 100.0);
                    return what == "hit" && TakeFrom(m_energy, static_cast<float>(Random(3, 40)) / 10.0f, 100.0f);
                case FindCode:
                    return what == "change" && ChangeNumber(*place);
                case Injection:
                    return what == "hit" && HitRunner(*place);
                case SharedCode:
                    if (what == "fight")
                        return RunFights(*place);
                    return what.size() == 5 && what.starts_with("hit ") && what[4] >= '1' && what[4] <= '4' && HitFighter(m_fighters[what[4] - '1']);
                case OnePointer:
                case FourPointers:
                    if (what == "test")
                        return *place % kStages != kSolved && StartMove(*place, *place - *place % kStages + 1);
                    return !Testing(*place) && (what == "move" ? StartMove(*place, *place) : what == "change" && ChangeHeld(*place));
                default:
                    return false;
                }
            }

            bool Solved(std::uint32_t place) const
            {
                switch (place / kStages)
                {
                case Welcome:
                    return true;
                case ExactValue:
                    return m_health == 1000;
                case UnknownStart:
                    return m_hidden == 5000;
                case Fractions:
                    return std::isfinite(m_energy) && m_energy >= 5000.0f && std::isfinite(m_ammunition) && m_ammunition >= 5000.0;
                case Finished:
                    return false;
                default:
                    return place % kStages == kSolved;
                }
            }

            template <class T>
            static bool TakeFrom(T& number, T amount, T fresh)
            {
                number = number > amount ? number - amount : fresh;
                return true;
            }

            bool ChangeNumber(std::uint32_t place)
            {
                bool quiet = true;
                for (int i = 0; i < kCalls; ++i)
                {
                    Counter other{};
                    const int before = other.Value = Random(1000, 9999);
                    Task<SetNumber>::Call(&other, Another(before));
                    quiet = quiet && other.Value == before;
                }
                const int before = m_number.Value;
                Task<SetNumber>::Call(&m_number, Another(before));
                m_note = quiet ? NoNote : m_number.Value == before ? NumberHeldOnly : NumberChanged;
                if (quiet)
                    m_ledger.Move(place, FindCode * kStages + kSolved);
                return true;
            }

            bool HitRunner(std::uint32_t place)
            {
                bool healed = true;
                bool counted = true;
                for (int i = 0; i < kCalls; ++i)
                {
                    Counter other{};
                    const int before = other.Value = Random(1000, 9999);
                    const int clicks = other.Clicks = Random(1000, 9999);
                    Task<TakeHit>::Call(&other);
                    healed = healed && other.Value == before + 2;
                    counted = counted && other.Clicks == clicks + 1;
                }
                if (m_runner.Value <= 0)
                    m_runner.Value = 100;
                Task<TakeHit>::Call(&m_runner);
                m_note = !healed ? HitWrong : !counted ? HitNotCounted : NoNote;
                if (healed && counted)
                    m_ledger.Move(place, Injection * kStages + kSolved);
                return true;
            }

            static bool HitFighter(Fighter& fighter)
            {
                if (!Stands(&fighter))
                    fighter.Health = 100.0f;
                Task<Damage>::Call(&fighter, static_cast<float>(Random(5, 12)));
                return true;
            }

            bool RunFights(std::uint32_t place)
            {
                Note lost = NoNote;
                for (int i = 0; i < kFights && lost == NoNote; ++i)
                    lost = Fight();
                m_note = lost;
                if (lost == NoNote)
                    m_ledger.Move(place, SharedCode * kStages + kSolved);
                return true;
            }

            // ∑ The program's own word on where it put a block. A record that holds a pointer at an old block, or holds this note
            //   as well, does not get through the next round: the note belongs to one place of the ledger.
            static std::uint64_t Seal(const void* block, std::uint32_t place)
            {
                return ~reinterpret_cast<std::uint64_t>(block) - place;
            }

            Purse* FindPurse(std::uint32_t place) const
            {
                Purse* const purse = m_purse;
                return m_purseSeal == Seal(purse, place) ? purse : nullptr;
            }

            Cell* FindCell(std::uint32_t place) const
            {
                const Fleet* const fleet = m_fleet;
                if (m_fleetSeals[0] != Seal(fleet, place))
                    return nullptr;
                const Ship* const ship = fleet->Lead;
                if (m_fleetSeals[1] != Seal(ship, place))
                    return nullptr;
                const Engine* const engine = ship->Drive;
                if (m_fleetSeals[2] != Seal(engine, place))
                    return nullptr;
                Cell* const cell = engine->Battery;
                return m_fleetSeals[3] == Seal(cell, place) ? cell : nullptr;
            }

            // Coins or charge at the end of the pointers, nothing when these are not as the program set them.
            const int* Number(std::uint32_t place) const
            {
                if (place / kStages == OnePointer)
                {
                    const Purse* const purse = FindPurse(place);
                    return purse ? &purse->Coins : nullptr;
                }
                const Cell* const cell = FindCell(place);
                return cell ? &cell->Charge : nullptr;
            }

            bool StartMove(std::uint32_t from, std::uint32_t to)
            {
                if (!MoveBlocks(to) || !m_ledger.Move(from, to))
                    return false;
                m_left = kMoveSeconds;
                return true;
            }

            static int WrongNumber(std::uint32_t place)
            {
                // ∑ Any number while the test runs: with the program paused, a scan for four digits would find it without the pointer.
                const int wrong = Testing(place) ? Random(1, INT_MAX - 1) : Random(1000, kHeld - 1);
                return wrong + (wrong >= kHeld);
            }

            // ∑ With the program paused, a scan finds the few numbers of the new blocks without the pointer. So while the test runs, others lie among them that look
            //   the same and have to stay as they are. They are looked at in every frame, not only at the end of a move, or one after the other could be tried and put back.
            struct Other
            {
                const int* Number;
                std::uint64_t Where;
                int Kept;
            };

            template <class T>
            bool AddOthers(int T::* number, std::uint32_t place)
            {
                Other others[kOthers]{};
                for (int i = 0; i < kOthers && Testing(place); ++i)
                {
                    T* const block = NewBlock<T>();
                    if (!block)
                        return false;
                    int& other = block->*number = WrongNumber(place);
                    others[i] = { &other, Seal(&other, place), ~other };
                }
                std::ranges::copy(others, m_others);
                return true;
            }

            bool OthersKept(std::uint32_t place) const
            {
                return std::ranges::all_of(m_others, [place](Other other) { return other.Where == Seal(other.Number, place) && other.Kept == ~*other.Number; });
            }

            // Without new blocks everything stays as it was.
            bool MoveBlocks(std::uint32_t place)
            {
                m_places = static_cast<std::uint32_t>(Random(0, INT_MAX - 1));
                if (place / kStages == OnePointer)
                {
                    Purse* const purse = NewBlock<Purse>();
                    if (!purse || !AddOthers(&Purse::Coins, place))
                        return false;
                    purse->Coins = WrongNumber(place);
                    m_purseSeal = Seal(purse, place);
                    m_purse = purse;
                    return true;
                }
                Fleet* const fleet = NewBlock<Fleet>();
                Ship* const ship = NewBlock<Ship>();
                Engine* const engine = NewBlock<Engine>();
                Cell* const cell = NewBlock<Cell>();
                if (!fleet || !ship || !engine || !cell || !AddOthers(&Cell::Charge, place))
                    return false;
                fleet->Lead = ship;
                ship->Drive = engine;
                engine->Battery = cell;
                cell->Charge = WrongNumber(place);
                m_fleetSeals[0] = Seal(fleet, place);
                m_fleetSeals[1] = Seal(ship, place);
                m_fleetSeals[2] = Seal(engine, place);
                m_fleetSeals[3] = Seal(cell, place);
                m_fleet = fleet;
                return true;
            }

            bool ChangeHeld(std::uint32_t place)
            {
                const int number = Random(1000, kHeld - 1);
                if (Purse* const purse = place / kStages == OnePointer ? FindPurse(place) : nullptr)
                    Task<SetCoins>::Call(purse, number);
                else if (Cell* const cell = place / kStages == FourPointers ? FindCell(place) : nullptr)
                    Task<SetCharge>::Call(cell, number);
                else
                    m_note = PointerWrong;
                return true;
            }

            // The numbers of a page as the learner sees them.
            std::string Shown(std::uint32_t place) const
            {
                switch (place / kStages)
                {
                case ExactValue:
                    return std::format("Health: {}", m_health);
                case UnknownStart:
                    return m_lastHit > 0 ? std::format("The last hit took {}.", m_lastHit) : "Not hit yet.";
                case Fractions:
                    return std::format("Health: {:.6g}    Ammunition: {:.6g}", m_energy, m_ammunition);
                case FindCode:
                    return std::format("Number: {}    Clicks: {}", m_number.Value, m_number.Clicks);
                case Injection:
                    return std::format("Health: {}    Hits: {}", m_runner.Value, m_runner.Clicks);
                case OnePointer:
                case FourPointers:
                {
                    const char* const name = place / kStages == OnePointer ? "Coins" : "Charge";
                    const int* const number = Number(place);
                    // ∑ Not the wrong number itself while the test runs: with the program paused, it could be searched for.
                    if (Testing(place))
                        return std::format("{}: {}    Move {} of {}", name, m_whole && number && *number == kHeld ? "5000" : "not 5000", place % kStages, kMoves);
                    return number ? std::format("{}: {}", name, *number) : std::format("{}: ?", name);
                }
                case SharedCode:
                {
                    std::string all;
                    for (int i = 0; i < 4; ++i)
                        all += std::format("{}{}: {:.6g}", i ? "    " : "", kNames[i], m_fighters[i].Health);
                    return all;
                }
                default:
                    return "";
                }
            }

            // What a button does, and when it was pressed, for the picture over it.
            void Press(const char* what)
            {
                m_pressed = what[0] == 'h' && what[3] != '\0' ? what[4] : what[0];
                m_pressedAt = ImGui::GetTime();
                Do(what);
            }

            void DrawTask(std::uint32_t page, bool solved)
            {
                const Layout::Card card("##task", { .Child = ImGuiChildFlags_NavFlattened });
                ImGui::BeginDisabled(!m_whole);
                const Pressed pressed{ m_pressed, static_cast<float>(std::min(ImGui::GetTime() - m_pressedAt, 1000.0)) };
                switch (page)
                {
                case ExactValue:
                    DrawThrower(static_cast<float>(m_health) / 100.0f, -1.0f, solved, pressed);
                    break;
                case UnknownStart:
                    DrawThrower(static_cast<float>(m_hidden) / kFullBar, -1.0f, solved, pressed);
                    break;
                case Fractions:
                    DrawThrower(m_energy / 100.0f, std::max(static_cast<float>(m_ammunition) / 100.0f, 0.0f), solved, pressed);
                    break;
                case Injection:
                    DrawThrower(static_cast<float>(m_runner.Value) / 100.0f, -1.0f, solved, pressed);
                    break;
                case FindCode:
                    DrawMachine(m_number.Value, solved, pressed);
                    break;
                case SharedCode:
                    DrawFighters(solved, pressed);
                    break;
                default:
                {
                    const int* const number = Number(m_shown);
                    const bool testing = Testing(m_shown);
                    const float since = testing ? static_cast<float>(kMoveSeconds - m_left) : pressed.What == 'm' ? pressed.Ago : 1.0f;
                    DrawBlocks({ .Places = m_places, .Count = page == OnePointer ? 1 : 4, .Linked = number != nullptr, .Held = m_whole && number && *number == kHeld,
                        .Since = since >= 0.0f && since <= 1.0f ? since : 1.0f, .Moves = testing ? static_cast<int>(m_shown % kStages) : 0 });
                    break;
                }
                }
                std::vector<Layout::Size> cells;
                for (const Action& action : kActions[page])
                {
                    if (action.Label)
                        cells.push_back(Layout::Size::Fit());
                }
                const std::size_t buttons = cells.size();
                cells.push_back(Layout::Size::Fit());
                Layout::Row row("##do", std::move(cells), { .Wrap = true, .Justify = page == SharedCode ? Layout::Align::Center : Layout::Align::Start });
                for (std::size_t i = 0; i < buttons; ++i)
                {
                    const Action& action = kActions[page][i];
                    ImGui::BeginDisabled(std::string_view(action.What) == "test" ? m_shown % kStages == kSolved : Testing(m_shown));
                    row.Cell([&] {
                        if (Layout::Button(action.Label))
                            Press(action.What);
                    });
                    ImGui::EndDisabled();
                }
                row.Cell([&] {
                    if (page != SharedCode)
                        Layout::Text(Shown(m_shown), { .Color = ManifoldTheme::Text, .Font = Layout::Current().Bold });
                });
                row.End();
                ImGui::EndDisabled();
            }

            void DrawFighters(bool solved, const Pressed& pressed)
            {
                DrawFour({ m_fighters[0].Health, m_fighters[1].Health, m_fighters[2].Health, m_fighters[3].Health }, solved, m_note == FriendFell, pressed);
                Layout::Row row("##four", std::vector<Layout::Size>(4, Layout::Size::Fill()));
                for (int i = 0; i < 4; ++i)
                {
                    row.Cell([&] {
                        // Under the middle of the figure above.
                        const std::vector<Layout::Size> pair(2, Layout::Size::Fit());
                        Layout::Row who("##who", pair, { .Justify = Layout::Align::Center, .FrameLine = false });
                        who.Cell([&] { Layout::Heading(kNames[i]); });
                        who.Cell([&] { Layout::Colored(i < 2 ? "your side" : "other side", i < 2 ? ManifoldTheme::Success : ManifoldTheme::Warning); });
                        who.End();
                        const char command[] = { 'h', 'i', 't', ' ', static_cast<char>('1' + i), '\0' };
                        Layout::Row how("##how", pair, { .Justify = Layout::Align::Center });
                        how.Cell([&] {
                            if (Layout::Button("Hit"))
                                Press(command);
                        });
                        how.Cell([&] { Layout::Text(std::format("Health: {:.6g}", m_fighters[i].Health)); });
                    });
                }
            }

            Ledger m_ledger{ PageCount * kStages };
            // For drawing only, taken from the ledger once a frame: they decide nothing.
            std::uint32_t m_shown = 0;
            bool m_whole = true;
            int m_note = NoNote;
            char m_pressed = '\0';
            double m_pressedAt = -1000.0;
            std::uint32_t m_places = 0;

            int m_health = 100;
            int m_hidden = Random(300, kFullBar);
            int m_lastHit = 0;
            float m_energy = 100.0f;
            double m_ammunition = 100.0;
            Counter m_number{ {}, Random(1000, 9999), 0, 0 };
            Counter m_runner{ {}, 100, 0, 0 };
            Purse* m_purse = nullptr;
            std::uint64_t m_purseSeal = 0;
            Fleet* m_fleet = nullptr;
            std::uint64_t m_fleetSeals[4]{};
            Other m_others[kOthers]{};
            double m_left = 0.0;
            Fighter m_fighters[4]{};
        };

        Basics g_program;
    }
}

int APIENTRY wWinMain(_In_ HINSTANCE instance, _In_opt_ HINSTANCE, _In_ LPWSTR, _In_ int)
{
    return Tutorial::Run(instance, L"Manifold Engine Tutorial", 760, 700, Tutorial::g_program);
}
