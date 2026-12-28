#include "TestKit.h"

#include "Core/Text.h"
#include "Scan/Scanner.h"
#include "Scan/ValueType.h"
#include "Target/Process.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <windows.h>

// ∑ Scan workers read past each 2 MiB chunk by the value or pattern length - 1, so a match that crosses
//   the boundary is found. The buffers had a fixed margin (+256 in FindPattern, kGroupMaxBytes + 64 in
//   a first scan, kWindowBytes + kGroupMaxBytes + 64 in a next scan) and longer values wrote past them.
//   The workers now skip a read that would not fit, so an undersized buffer shows up here as a missed
//   match at the boundary rather than as a silent heap overwrite.
namespace Manifold::Tests
{
    namespace
    {
        using namespace Manifold::Scan;

        constexpr std::size_t kMb = 1024 * 1024;
        constexpr std::size_t kChunk = 2 * kMb;  // kChunkBytes in Scan/Scanner.cpp
        constexpr std::size_t kBlock = 6 * kMb;

        struct Block
        {
            std::uint8_t* Data = nullptr;

            Block() { Data = static_cast<std::uint8_t*>(::VirtualAlloc(nullptr, kBlock, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)); }
            ~Block()
            {
                if (Data)
                    ::VirtualFree(Data, 0, MEM_RELEASE);
            }
            Block(const Block&) = delete;
            Block& operator=(const Block&) = delete;

            std::uint64_t At(std::size_t offset) const { return reinterpret_cast<std::uint64_t>(Data) + offset; }
        };

        void Fill(Block& block, std::uint32_t seed, bool letters)
        {
            std::uint32_t state = seed;
            for (std::size_t i = 0; i < kBlock; ++i)
            {
                state = state * 1664525u + 1013904223u;
                const auto byte = static_cast<std::uint8_t>(state >> 24);
                block.Data[i] = letters ? static_cast<std::uint8_t>('a' + byte % 26) : byte;
            }
        }

        Pattern Exact(const Block& block, std::size_t offset, std::size_t length)
        {
            Pattern pattern;
            pattern.Bytes.assign(block.Data + offset, block.Data + offset + length);
            pattern.Mask.assign(length, 0xFF);
            return pattern;
        }

        std::string Hex(const Block& block, std::size_t offset, std::size_t length)
        {
            std::string text;
            text.reserve(length * 3);
            char digits[4];
            for (std::size_t i = 0; i < length; ++i)
            {
                std::snprintf(digits, sizeof(digits), i ? " %02X" : "%02X", block.Data[offset + i]);
                text += digits;
            }
            return text;
        }

        bool Wait(Scanner& scanner)
        {
            for (int i = 0; i < 3000; ++i)
            {
                if (scanner.Poll())
                    return scanner.LastError().Ok();
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            return false;
        }

        // One hit, at the planted offset, for a pattern taken from the block itself.
        void FindOnce(const Target::Process& process, const Block& block, std::size_t offset, std::size_t length, const char* where)
        {
            const std::vector<std::uint64_t> hits = FindPattern(process, Exact(block, offset, length), block.At(0), block.At(kBlock), PatternFilter{}, 4);
            CHECK_MSG(hits.size() == 1 && hits.front() == block.At(offset),
                Format("%zu-byte pattern %s at +0x%zX: %zu hits", length, where, offset, hits.size()));
        }

        void PatternReads(const Target::Process& process)
        {
            Block block;
            CHECK(block.Data != nullptr);
            if (!block.Data)
                return;
            Fill(block, 7, false);

            // The reported case: a full first chunk with more than 2 MiB + 256 left in the region, pattern
            // over 257 bytes. The match is well inside the chunk; the overlong read came before matching.
            for (const std::size_t length : { std::size_t(258), std::size_t(300), std::size_t(5000) })
                FindOnce(process, block, 4096, length, "inside the first chunk");

            // A match that crosses a chunk boundary, short and long. The long ones need the chunk's read to
            // run length - 1 bytes into the next chunk, which only fits a buffer sized for it.
            for (const std::size_t length : { std::size_t(8), std::size_t(256), std::size_t(257), std::size_t(300), std::size_t(70000), 3 * kMb })
                FindOnce(process, block, kChunk - 100, length, "across the first boundary");
            FindOnce(process, block, 2 * kChunk - 1, 300, "one byte before the second boundary");

            // At the very end of the region the read is clamped to the region, not past it.
            FindOnce(process, block, kBlock - 300, 300, "ending at the region end");
            FindOnce(process, block, kBlock - 8, 8, "ending at the region end");
        }

        ScanOptions Over(const Block& block)
        {
            ScanOptions options;
            options.Mode = Compare::Exact;
            options.Start = block.At(0);
            options.Stop = block.At(kBlock);
            options.Alignment = 1;
            options.Threads = 4;
            return options;
        }

        // First scan for one long value across the first boundary, then next scans that re-read it.
        void ValueScan(const std::shared_ptr<Target::Process>& process, Block& block, ScanOptions options, std::size_t offset, std::size_t length, const char* what)
        {
            Scanner scanner;
            const bool first = scanner.Start(process, options, true) && Wait(scanner);
            CHECK_MSG(first, Format("%s of %zu bytes: first scan failed", what, length));
            if (!first)
                return;
            ScanRecord record;
            CHECK_MSG(scanner.Count() == 1 && scanner.Record(0, record) && record.Address == block.At(offset),
                Format("%s of %zu bytes across the boundary: %llu results", what, length, static_cast<unsigned long long>(scanner.Count())));

            // The next scan reads each result into a window that must hold the whole value (over 64 KiB here).
            const bool same = scanner.Start(process, options, false) && Wait(scanner);
            CHECK_MSG(same && scanner.Count() == 1, Format("%s of %zu bytes: next scan kept %llu", what, length, static_cast<unsigned long long>(scanner.Count())));

            const std::size_t last = offset + length - 1;
            const std::uint8_t keep = block.Data[last];
            block.Data[last] = static_cast<std::uint8_t>(keep ^ 0x01);
            const bool changed = scanner.Start(process, options, false) && Wait(scanner);
            CHECK_MSG(changed && scanner.Count() == 0, Format("%s of %zu bytes: last byte changed, %llu left", what, length, static_cast<unsigned long long>(scanner.Count())));
            block.Data[last] = keep;
        }

        void ValueReads(const std::shared_ptr<Target::Process>& process)
        {
            Block block;
            CHECK(block.Data != nullptr);
            if (!block.Data)
                return;
            const std::size_t offset = kChunk - 100;

            Fill(block, 11, false);
            for (const std::size_t length : { std::size_t(300), std::size_t(5000), std::size_t(70000) })
            {
                ScanOptions options = Over(block);
                options.Type = ValueType::ByteArray;
                options.Value = Hex(block, offset, length);
                ValueScan(process, block, options, offset, length, "byte array");
            }

            Fill(block, 13, true);
            for (const std::size_t length : { std::size_t(5000), std::size_t(70000) })
            {
                ScanOptions options = Over(block);
                options.Type = ValueType::String;
                options.Value.assign(reinterpret_cast<const char*>(block.Data + offset), length);
                ValueScan(process, block, options, offset, length, "string");
            }
        }

        struct Pages
        {
            static constexpr std::size_t kPage = 4096;
            std::uint8_t* Data = nullptr;

            Pages() { Data = static_cast<std::uint8_t*>(::VirtualAlloc(nullptr, 3 * kPage, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)); }
            ~Pages()
            {
                if (Data)
                    ::VirtualFree(Data, 0, MEM_RELEASE);
            }
            Pages(const Pages&) = delete;
            Pages& operator=(const Pages&) = delete;

            std::uint64_t At(std::size_t offset) const { return reinterpret_cast<std::uint64_t>(Data) + offset; }
            bool Middle(DWORD protect)
            {
                DWORD old = 0;
                return ::VirtualProtect(Data + kPage, kPage, protect, &old) != FALSE;
            }
        };

        std::uint64_t NextCount(const std::shared_ptr<Target::Process>& process, Scanner& scanner, ScanOptions options, Compare mode)
        {
            options.Mode = mode;
            return scanner.Start(process, options, false) && Wait(scanner) ? scanner.Count() : ~0ull;
        }

        void UnreadablePages(const std::shared_ptr<Target::Process>& process)
        {
            Pages pages;
            CHECK(pages.Data != nullptr);
            if (!pages.Data)
                return;
            const std::int32_t value = 1234;
            for (std::size_t page = 0; page < 3; ++page)
                std::memcpy(pages.Data + page * Pages::kPage + 0x100, &value, sizeof(value));
            ScanOptions options;
            options.Type = ValueType::FourBytes;
            options.Value = "1234";
            options.Start = pages.At(0);
            options.Stop = pages.At(3 * Pages::kPage);
            options.Alignment = 4;
            Scanner changed;
            Scanner unchanged;
            const bool first = changed.Start(process, options, true) && Wait(changed) && unchanged.Start(process, options, true) && Wait(unchanged);
            CHECK_MSG(first && changed.Count() == 3 && unchanged.Count() == 3, Format("exact 1234 over three pages: %llu results", static_cast<unsigned long long>(changed.Count())));
            CHECK(pages.Middle(PAGE_NOACCESS));
            const std::uint64_t kept = NextCount(process, changed, options, Compare::Changed);
            ScanRecord record;
            const bool middle = kept == 1 && changed.Record(0, record) && record.Address == pages.At(Pages::kPage + 0x100);
            CHECK_MSG(kept == 0, Format("next scan Changed with the middle page unreadable: %llu kept%s", static_cast<unsigned long long>(kept), middle ? ", the one on the middle page" : ""));
            const std::uint64_t same = NextCount(process, unchanged, options, Compare::Unchanged);
            CHECK_MSG(same == 2, Format("next scan Unchanged with the middle page unreadable: %llu kept", static_cast<unsigned long long>(same)));
            CHECK(pages.Middle(PAGE_READWRITE));

            std::memset(pages.Data, 0x11, 3 * Pages::kPage);
            options.Mode = Compare::Unknown;
            options.Value.clear();
            const bool snapshot = changed.Start(process, options, true) && Wait(changed) && unchanged.Start(process, options, true) && Wait(unchanged);
            CHECK_MSG(snapshot && changed.IsSnapshot() && unchanged.IsSnapshot(), "unknown initial value over three pages");
            CHECK(pages.Middle(PAGE_NOACCESS));
            const std::uint64_t snapshotKept = NextCount(process, changed, options, Compare::Changed);
            CHECK_MSG(snapshotKept == 0, Format("next scan Changed from a snapshot with the middle page unreadable: %llu kept", static_cast<unsigned long long>(snapshotKept)));
            const std::uint64_t snapshotSame = NextCount(process, unchanged, options, Compare::Unchanged);
            CHECK_MSG(snapshotSame == 2 * Pages::kPage / 4, Format("next scan Unchanged from a snapshot with the middle page unreadable: %llu kept", static_cast<unsigned long long>(snapshotSame)));
            CHECK(pages.Middle(PAGE_READWRITE));
        }

        // #13 (O3): an All scan finds a value that starts in the last bytes of a region, as a scan of its single type does, in the
        // first scan, the next scan, and after an unknown initial value.
        void AllTypesAtRegionEnd(const std::shared_ptr<Target::Process>& process)
        {
            Pages pages;
            CHECK(pages.Data != nullptr);
            if (!pages.Data)
                return;
            struct Case
            {
                const char* What;
                std::size_t Offset;
                ValueType Single;
                const char* Value;
                std::size_t Alignment;
            };
            const Case cases[] = { { "4 bytes in the last dword", 3 * Pages::kPage - 4, ValueType::FourBytes, "1515852340", 4 },
                { "a byte in the last byte", 3 * Pages::kPage - 1, ValueType::Byte, "119", 1 } };
            for (const Case& test : cases)
            {
                std::memset(pages.Data, 0, 3 * Pages::kPage);
                if (test.Single == ValueType::FourBytes)
                {
                    const std::uint32_t value = 0x5A5A1234;
                    std::memcpy(pages.Data + test.Offset, &value, sizeof(value));
                }
                else
                    pages.Data[test.Offset] = 0x77;
                ScanOptions options;
                options.Value = test.Value;
                options.Start = pages.At(0);
                options.Stop = pages.At(3 * Pages::kPage);
                options.Alignment = test.Alignment;
                options.Type = test.Single;
                Scanner single;
                const bool control = single.Start(process, options, true) && Wait(single) && single.Count() == 1;
                CHECK_MSG(control, Format("%s of a region, the type alone: %llu results", test.What, static_cast<unsigned long long>(single.Count())));
                options.Kind = ScanKind::All;
                Scanner all;
                const bool first = all.Start(process, options, true) && Wait(all);
                ScanRecord record;
                CHECK_MSG(first && all.Count() == 1 && all.Record(0, record) && record.Address == pages.At(test.Offset),
                    Format("%s of a region, all types: %llu results", test.What, static_cast<unsigned long long>(all.Count())));
                CHECK_MSG(NextCount(process, all, options, Compare::Exact) == 1,
                    Format("%s of a region, all types, next scan: %llu results", test.What, static_cast<unsigned long long>(all.Count())));
                options.Mode = Compare::Unknown;
                const std::string value = options.Value;
                options.Value.clear();
                Scanner unknown;
                const bool snapshot = unknown.Start(process, options, true) && Wait(unknown);
                // every position counts once for each type that fits in the region, and every entry can be read
                std::uint64_t expected = 0;
                for (std::size_t offset = 0; offset < 3 * Pages::kPage; offset += test.Alignment)
                {
                    for (std::size_t size : { 1, 2, 4, 8, 4, 8 })
                        expected += offset + size <= 3 * Pages::kPage ? 1 : 0;
                }
                CHECK_MSG(snapshot && unknown.Count() == expected, Format("%s of a region, all types, unknown initial value: %llu entries, %llu fit", test.What,
                    static_cast<unsigned long long>(unknown.Count()), static_cast<unsigned long long>(expected)));
                std::uint64_t unreadable = 0;
                std::uint64_t misplaced = 0;
                std::uint64_t previousAddress = 0;
                for (std::uint64_t i = 0; snapshot && i < unknown.Count(); ++i)
                {
                    ScanRecord entry;
                    if (!unknown.Record(i, entry))
                    {
                        ++unreadable;
                        continue;
                    }
                    if (entry.Address < previousAddress || entry.Address + entry.Previous.size() > pages.At(3 * Pages::kPage))
                        ++misplaced;
                    previousAddress = entry.Address;
                }
                CHECK_MSG(unreadable == 0 && misplaced == 0, Format("%s of a region, all types, unknown initial value: %llu entries cannot be read, %llu out of order or past the region",
                    test.What, static_cast<unsigned long long>(unreadable), static_cast<unsigned long long>(misplaced)));
                ScanRecord last;
                const bool lastRead = unknown.Count() > 0 && unknown.Record(unknown.Count() - 1, last);
                CHECK_MSG(lastRead && last.Address + last.Previous.size() == pages.At(3 * Pages::kPage) && last.Address >= pages.At(test.Offset),
                    Format("%s of a region, all types, unknown initial value: the last entry %s", test.What, lastRead ? "is not the last value that fits" : "cannot be read"));
                Scanner compared;
                CHECK(compared.Start(process, options, true) && Wait(compared) && compared.SaveResults("tail"));
                pages.Data[test.Offset] ^= 0x01;
                options.Mode = Compare::Changed;
                options.Against = CompareTo::Saved;
                options.SavedName = "tail";
                const bool changed = compared.Start(process, options, false) && Wait(compared);
                bool tailFound = false;
                for (std::uint64_t i = 0; changed && i < compared.Count(); ++i)
                {
                    ScanRecord record;
                    if (compared.Record(i, record) && record.Address == pages.At(test.Offset) && record.Type == test.Single)
                        tailFound = true;
                }
                CHECK_MSG(tailFound, Format("%s of a region, all types, changed compared to a saved unknown initial value: not found", test.What));
                pages.Data[test.Offset] ^= 0x01;
                options.Against = CompareTo::Previous;
                options.SavedName.clear();
                options.Mode = Compare::Unknown;
                options.Value = value;
                CHECK_MSG(snapshot && NextCount(process, unknown, options, Compare::Exact) == 1,
                    Format("%s of a region, all types, unknown initial value then exact: %llu results", test.What, static_cast<unsigned long long>(unknown.Count())));
            }
        }

        // Changed, Unchanged and Same as first after an eight-byte array scan compare all eight bytes, not four.
        void ByteArrayNextScanWidth(const std::shared_ptr<Target::Process>& process)
        {
            Pages pages;
            CHECK(pages.Data != nullptr);
            if (!pages.Data)
                return;
            const std::uint8_t bytes[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
            ScanOptions options;
            options.Type = ValueType::ByteArray;
            options.Value = "01 02 03 04 05 06 07 08";
            options.Start = pages.At(0);
            options.Stop = pages.At(3 * Pages::kPage);
            const std::pair<Compare, std::uint64_t> cases[] = { { Compare::Unchanged, 0 }, { Compare::Changed, 1 }, { Compare::SameAsFirst, 0 } };
            for (const auto& [mode, expected] : cases)
            {
                std::memcpy(pages.Data + 0x100, bytes, sizeof(bytes));
                Scanner scanner;
                options.Mode = Compare::Exact;
                const bool first = scanner.Start(process, options, true) && Wait(scanner);
                CHECK_MSG(first && scanner.Count() == 1, Format("exact eight-byte array: %llu results", static_cast<unsigned long long>(scanner.Count())));
                pages.Data[0x107] = 9;
                const std::uint64_t kept = NextCount(process, scanner, options, mode);
                CHECK_MSG(kept == expected, Format("next scan %s after byte eight changed: %llu kept, %llu expected", CompareName(mode), static_cast<unsigned long long>(kept),
                                                   static_cast<unsigned long long>(expected)));
            }
        }

        // A range that starts between alignment steps: Unknown initial value, then Exact, finds what a direct Exact finds.
        void UnalignedSnapshotStart(const std::shared_ptr<Target::Process>& process)
        {
            Pages pages;
            CHECK(pages.Data != nullptr);
            if (!pages.Data)
                return;
            std::memset(pages.Data, 0x57, 16);
            const std::int32_t value = 123456;
            std::memcpy(pages.Data + 4, &value, sizeof(value));
            ScanOptions options;
            options.Type = ValueType::FourBytes;
            options.Value = "123456";
            options.Start = pages.At(1);
            options.Stop = pages.At(16);
            options.Alignment = 4;
            Scanner direct;
            ScanRecord record;
            const bool exact = direct.Start(process, options, true) && Wait(direct);
            CHECK_MSG(exact && direct.Count() == 1 && direct.Record(0, record) && record.Address == pages.At(4),
                Format("direct exact from base + 1: %llu results", static_cast<unsigned long long>(direct.Count())));

            Scanner refined;
            options.Mode = Compare::Unknown;
            options.Value.clear();
            const bool unknown = refined.Start(process, options, true) && Wait(refined);
            const bool firstAligned = refined.Count() > 0 && refined.Record(0, record) && record.Address == pages.At(4);
            CHECK_MSG(unknown && refined.Count() == 3 && firstAligned,
                Format("unknown initial value from base + 1: %llu candidates, the first at base + %lld", static_cast<unsigned long long>(refined.Count()),
                       refined.Count() > 0 ? static_cast<long long>(record.Address - pages.At(0)) : -1ll));
            options.Value = "123456";
            const std::uint64_t found = NextCount(process, refined, options, Compare::Exact);
            CHECK_MSG(found == 1 && refined.Record(0, record) && record.Address == pages.At(4),
                Format("exact after unknown initial value from base + 1: %llu results", static_cast<unsigned long long>(found)));
        }

        // ∑ A page that is readable when the scan lists the regions and unreadable when the worker reads it. The
        //   shadow runs on the worker's read of the first page (its own region), after the listing and before
        //   the read of the other two pages.
        struct ProtectOnRead : Target::ByteShadow
        {
            std::uint64_t Trigger = 0;
            std::uint8_t* Page = nullptr;
            void Show(std::uint64_t address, std::uint8_t*, std::size_t) const override
            {
                DWORD old = 0;
                if (address == Trigger)
                    ::VirtualProtect(Page, Pages::kPage, PAGE_NOACCESS, &old);
            }
            void BeforeWrite(std::uint64_t, std::size_t) const override {}
        };

        void PageFailsAfterListing(const std::shared_ptr<Target::Process>& process)
        {
            Pages pages;
            CHECK(pages.Data != nullptr);
            if (!pages.Data)
                return;
            std::memset(pages.Data, 0x57, 3 * Pages::kPage);
            const std::int32_t zero = 0;
            std::memcpy(pages.Data + Pages::kPage + 0x100, &zero, sizeof(zero));
            DWORD old = 0;
            CHECK(::VirtualProtect(pages.Data, Pages::kPage, PAGE_READONLY, &old));
            ScanOptions options;
            options.Type = ValueType::FourBytes;
            options.Value = "0";
            options.Start = pages.At(0);
            options.Stop = pages.At(3 * Pages::kPage);
            options.Alignment = 4;
            options.Writable = Tristate::Any;
            options.Threads = 1;
            const auto scan = [&]() -> std::uint64_t
                {
                    Scanner scanner;
                    return scanner.Start(process, options, true) && Wait(scanner) ? scanner.Count() : ~0ull;
                };
            const std::uint64_t readable = scan();
            CHECK_MSG(readable == 1, Format("exact 0 with every page readable: %llu results", static_cast<unsigned long long>(readable)));
            auto shadow = std::make_shared<ProtectOnRead>();
            shadow->Trigger = pages.At(0);
            shadow->Page = pages.Data + 2 * Pages::kPage;
            process->SetShadow(shadow);
            const std::uint64_t failed = scan();
            process->SetShadow(nullptr);
            CHECK_MSG(failed == 1, Format("exact 0 with the last page unreadable after the listing: %llu results", static_cast<unsigned long long>(failed)));
            CHECK(::VirtualProtect(pages.Data + 2 * Pages::kPage, Pages::kPage, PAGE_READWRITE, &old));
        }

        struct ProtectSteps : Target::ByteShadow
        {
            struct Step
            {
                std::uint64_t Trigger = 0;
                std::uint8_t* Page = nullptr;
                DWORD Protect = 0;
            };
            std::vector<Step> Steps;
            void Show(std::uint64_t address, std::uint8_t*, std::size_t) const override
            {
                DWORD old = 0;
                for (const Step& step : Steps)
                {
                    if (address == step.Trigger)
                        ::VirtualProtect(step.Page, Pages::kPage, step.Protect, &old);
                }
            }
            void BeforeWrite(std::uint64_t, std::size_t) const override {}
        };

        // ∑ Page 0 is its own region; pages 1-5 are one region when the scan lists them. Reading page 0 splits
        //   them into page 1, pages 2-4 and an unreadable page 5, so the chunk falls back to its spans. Reading
        //   page 1 then fails page 3, which the second listing still counts as part of the readable pages 2-4.
        void MiddlePageFailsAfterListing(const std::shared_ptr<Target::Process>& process)
        {
            constexpr std::size_t kPage = Pages::kPage;
            auto* data = static_cast<std::uint8_t*>(::VirtualAlloc(nullptr, 6 * kPage, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
            CHECK(data != nullptr);
            if (!data)
                return;
            std::memset(data, 0x57, 6 * kPage);
            const std::int32_t zero = 0;
            std::memcpy(data + 4 * kPage + 0x100, &zero, sizeof(zero));
            DWORD old = 0;
            CHECK(::VirtualProtect(data, kPage, PAGE_READONLY, &old));
            const auto at = [&](std::size_t page) { return reinterpret_cast<std::uint64_t>(data + page * kPage); };
            auto shadow = std::make_shared<ProtectSteps>();
            shadow->Steps = { { at(0), data + kPage, PAGE_READONLY }, { at(0), data + 5 * kPage, PAGE_NOACCESS }, { at(1), data + 3 * kPage, PAGE_NOACCESS } };
            ScanOptions options;
            options.Type = ValueType::FourBytes;
            options.Value = "0";
            options.Start = at(0);
            options.Stop = at(6);
            options.Alignment = 4;
            options.Writable = Tristate::Any;
            options.Threads = 1;
            process->SetShadow(shadow);
            Scanner scanner;
            const std::uint64_t found = scanner.Start(process, options, true) && Wait(scanner) ? scanner.Count() : ~0ull;
            process->SetShadow(nullptr);
            CHECK_MSG(found == 1, Format("exact 0 with a middle page unreadable after the listing: %llu results", static_cast<unsigned long long>(found)));
            ::VirtualFree(data, 0, MEM_RELEASE);
        }

        // A next scan for a longer text or byte array than the first one finds every match, wherever the window of the read ends. Changed
        // and Unchanged compare the length the results have, whatever text the value box still holds.
        void NextScanOfOtherLength(const std::shared_ptr<Target::Process>& process)
        {
            Block block;
            CHECK(block.Data != nullptr);
            if (!block.Data)
                return;
            const std::uint8_t player[12] = { 'P', 0, 'l', 0, 'a', 0, 'y', 0, 'e', 0, 'r', 0 };
            for (const int kind : { 0, 1, 2 })
            {
                const char* what = kind == 0 ? "text" : kind == 1 ? "UTF-16 text" : "byte array";
                const std::size_t size = kind == 1 ? 12 : 6;
                ScanOptions options = Over(block);
                options.Type = kind == 2 ? ValueType::ByteArray : ValueType::String;
                options.Unicode = kind == 1;
                for (const std::size_t gap : { std::size_t(1000), 64 * 1024 - 2 * size, 64 * 1024 - size / 2, 64 * 1024 - size / 3, std::size_t(64 * 1024) })
                {
                    std::memset(block.Data, 0, kBlock);
                    for (const std::size_t at : { std::size_t(4096), 4096 + gap })
                    {
                        for (std::size_t i = 0; i < size; ++i)
                            block.Data[at + i] = kind == 1 ? player[i] : player[2 * i];
                    }
                    Scanner scanner;
                    options.Value = kind == 2 ? "50 6C" : "P";
                    const bool first = scanner.Start(process, options, true) && Wait(scanner) && scanner.Count() == 2;
                    options.Value = kind == 2 ? "50 6C 61 79 65 72" : "Player";
                    const std::uint64_t found = NextCount(process, scanner, options, Compare::Exact);
                    CHECK_MSG(first && found == 2, Format("%s, a longer one next, the second match %zu bytes behind the first: %llu of 2", what, gap, static_cast<unsigned long long>(found)));
                }
                if (kind == 2)
                    continue;
                for (const char* box : { "Player", "Pl", "Player One", "" })
                {
                    Scanner scanner;
                    options.Value = "Play";
                    const bool first = scanner.Start(process, options, true) && Wait(scanner) && scanner.Count() == 2;
                    options.Value = box;
                    const std::uint64_t same = NextCount(process, scanner, options, Compare::Unchanged);
                    const std::uint64_t changed = NextCount(process, scanner, options, Compare::Changed);
                    CHECK_MSG(first && same == 2 && changed == 0, Format("%s \"Play\", then Unchanged and Changed with \"%s\" in the box and nothing changed: %lld and %lld, wanted 2 and 0",
                        what, box, static_cast<long long>(same), static_cast<long long>(changed)));
                }
            }
        }

        // The Truncated mode finds every float the target added the typed amount to, and the float nearest to a typed number, although the
        // target's rounding can put them just below the number itself. From an unknown value whole blocks are compared at once, from stored
        // results one by one.
        void TruncatedFindsRoundedFloats(const std::shared_ptr<Target::Process>& process)
        {
            Block block;
            CHECK(block.Data != nullptr);
            if (!block.Data)
                return;
            constexpr std::uint64_t kCount = 1000;
            std::vector<float> values(kCount);
            const auto put = [&] { std::memcpy(block.Data, values.data(), values.size() * sizeof(float)); };
            const auto found = [&](Compare start, const char* text, Compare compare, FloatMode mode, float add)
                {
                    ScanOptions options = Over(block);
                    options.Type = ValueType::Float;
                    options.Alignment = 4;
                    options.Stop = block.At(values.size() * sizeof(float));
                    options.Floats = mode;
                    options.Mode = start;
                    options.Value = "-1000";
                    put();
                    Scanner scanner;
                    if (!scanner.Start(process, options, true) || !Wait(scanner) || scanner.Count() != values.size())
                        return ~0ull;
                    for (float& value : values)
                        value += add;
                    put();
                    options.Value = text;
                    return static_cast<unsigned long long>(NextCount(process, scanner, options, compare));
                };
            std::vector<unsigned long long> blocks;
            std::size_t at = 0;
            for (const Compare start : { Compare::Unknown, Compare::Bigger })
            {
                const char* from = start == Compare::Unknown ? "after an unknown value" : "from stored results";
                for (const FloatMode mode : { FloatMode::Rounded, FloatMode::Truncated })
                {
                    const char* name = mode == FloatMode::Rounded ? "Rounded" : "Truncated";
                    for (const char* amount : { "10", "2.5", "0.7", "123.456" })
                    {
                        for (const Compare compare : { Compare::IncreasedBy, Compare::DecreasedBy })
                        {
                            std::uint32_t state = 5;
                            for (float& value : values)
                            {
                                state = state * 1664525u + 1013904223u;
                                value = (static_cast<float>(state >> 8) - 8388608.0f) / 10000.0f;
                            }
                            const float by = std::strtof(amount, nullptr);
                            const unsigned long long count = found(start, amount, compare, mode, compare == Compare::IncreasedBy ? by : -by);
                            CHECK_MSG(count == kCount, Format("%s %s, %s, %s: %llu of %llu", CompareName(compare), amount, name, from, count, static_cast<unsigned long long>(kCount)));
                        }
                    }
                    std::fill(values.begin(), values.end(), 0.7f);
                    unsigned long long count = found(start, "0.7", Compare::Exact, mode, 0.0f);
                    CHECK_MSG(count == kCount, Format("Exact 0.7, %s, %s: %llu of %llu", name, from, count, static_cast<unsigned long long>(kCount)));
                    std::fill(values.begin(), values.end(), 0.64f);
                    CHECK(found(start, "0.7", Compare::Exact, mode, 0.0f) == 0);
                    // numbers around the typed one, with and without a sign: the two ways to compare agree
                    for (const char* text : { "0", "-0", "0.7", "-0.7", "-3", "250" })
                    {
                        const double typed = std::strtod(text, nullptr);
                        for (std::size_t i = 0; i < values.size(); ++i)
                            values[i] = static_cast<float>(typed + (static_cast<double>(i) - 500.0) / 250.0);
                        values[500] = 0.0f;
                        values[501] = -0.0f;
                        count = found(start, text, Compare::Exact, mode, 0.0f);
                        if (start == Compare::Unknown)
                            blocks.push_back(count);
                        else
                        {
                            CHECK_MSG(count == blocks[at] && count > 0, Format("Exact %s, %s: %llu in blocks, %llu from stored results", text, name, blocks[at], count));
                            ++at;
                        }
                    }
                    // a number so large that adding the amount leaves it as it is has not increased
                    std::fill(values.begin(), values.end(), 1.0e9f);
                    count = found(start, "1", Compare::IncreasedBy, mode, 1.0f);
                    CHECK_MSG(count == 0, Format("1e9 unchanged, Increased by 1, %s, %s: %llu", name, from, count));
                }
            }
        }

        // A value or pattern that runs from one region into the next is found, also when the two differ in protection.
        void AcrossRegions(const std::shared_ptr<Target::Process>& process)
        {
            Pages pages;
            CHECK(pages.Data != nullptr);
            if (!pages.Data)
                return;
            const std::size_t at = Pages::kPage - 4;
            for (std::size_t i = 0; i < Pages::kPage + 8; ++i)
                pages.Data[at + i] = static_cast<std::uint8_t>(i < 8 ? i + 1 : 20 + i % 200);
            const std::string wide(reinterpret_cast<const char*>(pages.Data + at), Pages::kPage + 8);
            Pattern pattern;
            pattern.Bytes.assign(pages.Data + at, pages.Data + at + 8);
            pattern.Mask.assign(8, 0xFF);
            for (const DWORD protect : { DWORD(PAGE_READWRITE), DWORD(PAGE_EXECUTE_READWRITE), DWORD(PAGE_READONLY) })
            {
                CHECK(pages.Middle(protect));
                const std::vector<std::uint64_t> hits = FindPattern(*process, pattern, pages.At(0), pages.At(3 * Pages::kPage), PatternFilter{}, 0);
                CHECK_MSG(hits.size() == 1 && hits.front() == pages.At(at), Format("pattern into a page of protection %02lX: %zu hits", protect, hits.size()));
                ScanOptions options;
                options.Writable = Tristate::Any;
                options.Start = pages.At(0);
                options.Stop = pages.At(3 * Pages::kPage);
                options.Type = ValueType::EightBytes;
                options.Hex = true;
                options.Value = "0807060504030201";
                Scanner scanner;
                ScanRecord record;
                const bool first = scanner.Start(process, options, true) && Wait(scanner);
                CHECK_MSG(first && scanner.Count() == 1 && scanner.Record(0, record) && record.Address == pages.At(at),
                    Format("8 bytes into a page of protection %02lX: %llu results", protect, static_cast<unsigned long long>(scanner.Count())));
                CHECK_MSG(first && NextCount(process, scanner, options, Compare::Unchanged) == 1, Format("8 bytes into a page of protection %02lX: lost by the next scan", protect));
                options.Mode = Compare::Unknown;
                Scanner unknown;
                const bool snapshot = unknown.Start(process, options, true) && Wait(unknown);
                CHECK_MSG(snapshot && NextCount(process, unknown, options, Compare::Exact) == 1, Format("8 bytes into a page of protection %02lX: not found after an unknown value", protect));
                // over three regions
                options.Mode = Compare::Exact;
                options.Type = ValueType::String;
                options.Hex = false;
                options.Value = wide;
                CHECK_MSG(scanner.Start(process, options, true) && Wait(scanner) && scanner.Count() == 1,
                    Format("%zu bytes over a page of protection %02lX: %llu results", wide.size(), protect, static_cast<unsigned long long>(scanner.Count())));
            }
            // a page the filter leaves out ends the read
            CHECK(pages.Middle(PAGE_READONLY));
            ScanOptions options;
            options.Start = pages.At(0);
            options.Stop = pages.At(3 * Pages::kPage);
            options.Type = ValueType::EightBytes;
            options.Hex = true;
            options.Value = "0807060504030201";
            Scanner scanner;
            CHECK_MSG(scanner.Start(process, options, true) && Wait(scanner) && scanner.Count() == 0, Format("8 bytes into a page that is not scanned: %llu results", static_cast<unsigned long long>(scanner.Count())));
            CHECK(pages.Middle(PAGE_READWRITE));
        }

        int RunScanBufferTests()
        {
            const int before = Totals().Failures;
            auto opened = Target::Process::Open(MakeProcessId(::GetCurrentProcessId()));
            CHECK_MSG(opened.Ok(), opened.Error().Text);
            if (!opened.Ok())
                return Totals().Failures - before;
            const std::shared_ptr<Target::Process> process = *opened;
            PatternReads(*process);
            ValueReads(process);
            UnreadablePages(process);
            ByteArrayNextScanWidth(process);
            AllTypesAtRegionEnd(process);
            UnalignedSnapshotStart(process);
            PageFailsAfterListing(process);
            MiddlePageFailsAfterListing(process);
            NextScanOfOtherLength(process);
            TruncatedFindsRoundedFloats(process);
            AcrossRegions(process);
            return Totals().Failures - before;
        }
    }

    MANIFOLD_SUITE("scanbuffers", "Scan read buffers fit long patterns", 135, [](const SuiteContext&) { return RunScanBufferTests(); });
}
