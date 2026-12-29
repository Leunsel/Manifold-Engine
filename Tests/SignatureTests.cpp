#include "TestKit.h"

#include "App/Engine.h"
#include "App/Settings.h"
#include "Core/Text.h"
#include "Disasm/Disassembler.h"
#include "Disasm/Signature.h"
#include "Disasm/UniqueAob.h"
#include "Lua/LuaEngine.h"
#include "Scan/Scanner.h"
#include "Target/Process.h"

#include <windows.h>
#include <process.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace Manifold::Tests
{
    namespace
    {
        struct Block
        {
            std::uint8_t* Data = nullptr;
            std::size_t Size = 0;

            Block(std::size_t size, DWORD protect) : Size(size)
            {
                Data = static_cast<std::uint8_t*>(::VirtualAlloc(nullptr, size, MEM_RESERVE | MEM_COMMIT, protect));
            }
            ~Block()
            {
                if (Data)
                    ::VirtualFree(Data, 0, MEM_RELEASE);
            }
            Block(const Block&) = delete;
            Block& operator=(const Block&) = delete;

            std::uint64_t At(std::size_t offset) const { return reinterpret_cast<std::uint64_t>(Data) + offset; }
            void Put(std::size_t offset, const std::vector<std::uint8_t>& bytes) { std::memcpy(Data + offset, bytes.data(), bytes.size()); }
        };

        std::size_t Oracle(const Block& block, const Scan::Pattern& pattern, std::uint64_t self)
        {
            std::size_t need = 1;
            const std::uint64_t base = block.At(0);
            for (std::size_t p = 0; p < block.Size; ++p)
            {
                if (base + p == self)
                    continue;
                std::size_t i = 0;
                while (i < pattern.Bytes.size() && p + i < block.Size && ((block.Data[p + i] ^ pattern.Bytes[i]) & pattern.Mask[i]) == 0)
                    ++i;
                need = std::max(need, i + 1);
            }
            return need;
        }

        Disasm::SignatureOptions InBlock(const Block& block)
        {
            Disasm::SignatureOptions options;
            options.Range = std::make_pair(block.At(0), block.At(block.Size));
            return options;
        }

        std::string Text(const Disasm::Signature& signature)
        {
            return Disasm::SignatureText(signature.Bytes, {});
        }

        void Layouts(const Disasm::Disassembler& disassembler)
        {
            const auto layout = [&](std::vector<std::uint8_t> bytes)
                {
                    const Disasm::Instruction line = disassembler.Decode(0x140001000, bytes.data(), bytes.size());
                    return disassembler.Layout(line);
                };
            {
                const auto rip = layout({ 0x48, 0x8B, 0x05, 0x10, 0x20, 0x30, 0x40 });
                CHECK(rip && rip->PrefixEnd == 1 && rip->ModRm == 2 && rip->Fields.size() == 1);
                CHECK(rip && rip->Fields[0].Offset == 3 && rip->Fields[0].Size == 4 && rip->Fields[0].RipRelative && rip->Fields[0].Kind == Disasm::FieldKind::Displacement);
            }
            {
                const auto call = layout({ 0xE8, 0x00, 0x01, 0x00, 0x00 });
                CHECK(call && call->PrefixEnd == 0 && call->Fields.size() == 1 && call->Fields[0].Kind == Disasm::FieldKind::Relative && call->Fields[0].Size == 4);
            }
            {
                const auto store = layout({ 0xC7, 0x45, 0xF8, 0x01, 0x00, 0x00, 0x00 });
                CHECK(store && store->Fields.size() == 2);
                CHECK(store && store->Fields[0].Kind == Disasm::FieldKind::Displacement && store->Fields[0].Size == 1 && store->Fields[0].Value == -8 && !store->Fields[0].RipRelative);
                CHECK(store && store->Fields[1].Kind == Disasm::FieldKind::Immediate && store->Fields[1].Offset == 3 && store->Fields[1].Value == 1);
            }
            {
                const auto vex = layout({ 0xC4, 0xE2, 0x79, 0x18, 0x05, 0x00, 0x10, 0x00, 0x00 });
                CHECK(vex && vex->PrefixEnd == 3 && vex->Fields.size() == 1 && vex->Fields[0].RipRelative);
            }
            {
                const auto sib = layout({ 0x8B, 0x04, 0x85, 0x00, 0x10, 0x40, 0x00 });
                CHECK(sib && sib->Sib == 2 && sib->Fields.size() == 1 && sib->Fields[0].Absolute);
            }
        }

        void AgainstOracle(const Target::Process& process)
        {
            Block block(5 * 1024 * 1024 + 4096, PAGE_READWRITE);
            CHECK(block.Data != nullptr);
            if (!block.Data)
                return;
            std::mt19937 random(1234);
            for (std::size_t i = 0; i < block.Size; ++i)
            {
                const std::uint32_t pick = random() % 100;
                block.Data[i] = static_cast<std::uint8_t>(pick < 30 ? 0x48 : pick < 45 ? 0x8B : pick < 55 ? 0x00 : random() & 0xFF);
            }
            const auto plant = [&](std::size_t from, std::size_t to, std::size_t length, std::size_t differ)
                {
                    std::memcpy(block.Data + to, block.Data + from, length);
                    block.Data[to + differ] ^= 0x5A;
                };
            const std::size_t straddle = 2 * 1024 * 1024 - 7;
            plant(1000, straddle, 48, 40);
            plant(1000, 3 * 1024 * 1024, 48, 21);
            plant(9000, block.Size - 30, 30, 29);
            plant(9000, 4 * 1024 * 1024, 64, 63);

            int checked = 0;
            int matched = 0;
            const auto compare = [&](std::size_t at, std::size_t length, bool wild)
                {
                    Scan::Pattern pattern;
                    pattern.Bytes.assign(block.Data + at, block.Data + at + length);
                    pattern.Mask.assign(length, 0xFF);
                    if (wild)
                    {
                        for (std::size_t i = 1; i < length; i += 5)
                            pattern.Mask[i] = 0;
                        pattern.Mask[3] = 0xF0;
                    }
                    const std::size_t engine = Disasm::UniqueLength(process, pattern, block.At(at), block.At(0), block.At(block.Size), false);
                    const std::size_t oracle = Oracle(block, pattern, block.At(at));
                    ++checked;
                    matched += engine == oracle ? 1 : 0;
                    if (engine != oracle)
                        std::printf("    pattern at +%zX (%zu bytes%s): engine %zu, oracle %zu\n", at, length, wild ? ", wildcards" : "", engine, oracle);
                };
            compare(1000, 48, false);
            compare(1000, 48, true);
            compare(9000, 64, false);
            compare(9000, 30, false);
            compare(straddle, 48, false);
            for (int round = 0; round < 12; ++round)
                compare(static_cast<std::size_t>(random() % (block.Size - 80)), 24 + static_cast<std::size_t>(random() % 40), round % 2 == 1);
            CHECK_MSG(matched == checked, std::to_string(matched) + " of " + std::to_string(checked) + " lengths agree with the brute-force search");
        }

        void Masking(const Target::Process& process, const Disasm::Disassembler& disassembler)
        {
            Block block(64 * 1024, PAGE_EXECUTE_READWRITE);
            CHECK(block.Data != nullptr);
            if (!block.Data)
                return;
            std::memset(block.Data, 0xCC, block.Size);
            const std::vector<std::uint8_t> code = {
                0x48, 0x89, 0x5C, 0x24, 0x08,
                0x48, 0x83, 0xEC, 0x20,
                0x48, 0x8B, 0x05, 0x11, 0x22, 0x33, 0x04,
                0x8B, 0x88, 0xA8, 0x01, 0x00, 0x00,
                0xE8, 0x55, 0x66, 0x77, 0x08,
                0xC3 };
            block.Put(0x100, code);
            std::vector<std::uint8_t> similar = code;
            similar[12] = 0x99;
            similar[17] = 0x89;
            block.Put(0x400, similar);

            std::string error;
            Disasm::SignatureOptions options = InBlock(block);
            const auto made = Disasm::MakeSignature(process, disassembler, block.At(0x100), options, error);
            CHECK_MSG(made.has_value(), error);
            if (made)
            {
                CHECK_EQ(Text(*made), std::string("48 89 5C ?? ?? 48 83 EC 20 48 8B 05 ?? ?? ?? ?? 8B 88"));
                CHECK(made->Verified && made->Offset == 0 && made->Start == block.At(0x100));
                CHECK(made->Bytes[0].Role == Disasm::ByteRole::Prefix && made->Bytes[1].Role == Disasm::ByteRole::Opcode && made->Bytes[2].Role == Disasm::ByteRole::ModRm);
                CHECK(made->Bytes[4].Role == Disasm::ByteRole::Offset && made->Bytes[8].Role == Disasm::ByteRole::Immediate && made->Bytes[12].Role == Disasm::ByteRole::Address);
                CHECK_EQ(made->Lines.size(), std::size_t(4));
                CHECK(!made->FunctionEnd);
            }
            options.MaskAddresses = false;
            const auto kept = Disasm::MakeSignature(process, disassembler, block.At(0x100), options, error);
            CHECK(kept && Text(*kept) == "48 89 5C ?? ?? 48 83 EC 20 48 8B 05 11");

            options = InBlock(block);
            options.MinBytes = 26;
            const auto longer = Disasm::MakeSignature(process, disassembler, block.At(0x100), options, error);
            CHECK(longer && Text(*longer) == "48 89 5C ?? ?? 48 83 EC 20 48 8B 05 ?? ?? ?? ?? 8B 88 ?? ?? ?? ?? E8");
            options.Offsets = Disasm::MaskMode::Keep;
            options.Branches = Disasm::MaskMode::Keep;
            options.Registers = Disasm::MaskMode::Keep;
            options.MinBytes = 28;
            const auto literal = Disasm::MakeSignature(process, disassembler, block.At(0x100), options, error);
            CHECK(literal && Text(*literal) == "48 89 5C 24 08 48 83 EC 20 48 8B 05 ?? ?? ?? ?? 8B 88 A8 01 00 00 E8 55 66 77 08 C3");

            block.Put(0x800, code);
            options = InBlock(block);
            options.MaxBytes = 28;
            CHECK(!Disasm::MakeSignature(process, disassembler, block.At(0x100), options, error));
            CHECK_MSG(error.find("No unique signature within 28 bytes") != std::string::npos, error);

            options.MaxBytes = 128;
            options.StopAtFunctionEnd = true;
            CHECK(!Disasm::MakeSignature(process, disassembler, block.At(0x100), options, error));
            block.Data[0x100 + code.size()] = 0x90;
            options.StopAtFunctionEnd = false;
            const auto past = Disasm::MakeSignature(process, disassembler, block.At(0x100), options, error);
            CHECK_MSG(past && past->Bytes.size() == code.size() + 1 && past->FunctionEnd == block.At(0x100 + code.size() - 1), error);
        }

        void Offsets(const Target::Process& process, const Disasm::Disassembler& disassembler)
        {
            Block block(64 * 1024, PAGE_EXECUTE_READWRITE);
            CHECK(block.Data != nullptr);
            if (!block.Data)
                return;
            std::memset(block.Data, 0xCC, block.Size);
            const std::vector<std::uint8_t> body = { 0x89, 0x41, 0x10, 0x89, 0x51, 0x14, 0xC3 };
            for (std::size_t copy = 0; copy < 8; ++copy)
                block.Put(0x1000 + copy * 0x40, body);
            block.Put(0x2000, { 0xB9, 0x37, 0x13, 0x00, 0x00 });
            block.Put(0x2005, body);
            const std::uint64_t target = block.At(0x2005);

            std::string error;
            Disasm::SignatureOptions options = InBlock(block);
            options.MaxBytes = 32;
            CHECK(!Disasm::MakeSignature(process, disassembler, target, options, error));

            options.AllowOffset = true;
            options.MinBytes = 6;
            const auto shifted = Disasm::MakeSignature(process, disassembler, target, options, error);
            CHECK_MSG(shifted.has_value(), error);
            if (shifted)
            {
                CHECK_EQ(shifted->Offset, std::int64_t(5));
                CHECK_EQ(Text(*shifted), std::string("B9 37 13 00 00 89"));
                CHECK(shifted->Verified && shifted->Start == block.At(0x2000));
                CHECK(std::any_of(shifted->Candidates.begin(), shifted->Candidates.end(), [&](const Disasm::SignatureCandidate& c) { return c.Start == target && !c.Unique; }));
                Disasm::SignatureFormatting formatting;
                formatting.Label = "player";
                CHECK_EQ(Disasm::FormatSignature(*shifted, Disasm::SignatureFormat::AutoAssembler, formatting), std::string("aobscan(player,B9 37 13 00 00 89) // player+05"));
            }

            block.Data[0x2005 + body.size()] = 0x90;
            options.MinSaving = 4;
            const auto direct = Disasm::MakeSignature(process, disassembler, target, options, error);
            CHECK(direct && direct->Offset == 0 && direct->Bytes.size() == 8);
            options.MinSaving = 2;
            const auto saved = Disasm::MakeSignature(process, disassembler, target, options, error);
            CHECK(saved && saved->Offset == 5 && saved->Bytes.size() == 6);
        }

        // The owner's Isaac case: lea ecx,[ebx+edi] / test ecx,ecx / cmovg eax,ecx has
        // no number at all, so only register wildcards keep it apart from a rebuild.
        void Registers(const Target::Process& process, const Disasm::Disassembler& disassembler)
        {
            Block block(64 * 1024, PAGE_EXECUTE_READWRITE);
            CHECK(block.Data != nullptr);
            if (!block.Data)
                return;
            std::memset(block.Data, 0xCC, block.Size);
            block.Put(0x100, { 0x8D, 0x0C, 0x3B, 0x85, 0xC9, 0x0F, 0x4F, 0xC1, 0x83, 0xEC, 0x20 });
            std::string error;
            Disasm::SignatureOptions options = InBlock(block);
            const auto text = [&](Disasm::MaskMode mode)
                {
                    options.Registers = mode;
                    const auto made = Disasm::MakeSignature(process, disassembler, block.At(0x100), options, error);
                    return made ? Text(*made) : "error: " + error;
                };
            CHECK_EQ(text(Disasm::MaskMode::Keep), std::string("8D 0C 3B 85 C9 0F 4F C1"));
            CHECK_EQ(text(Disasm::MaskMode::Partial), std::string("8D 0C ?? 85 C9 0F 4F C1"));
            CHECK_EQ(text(Disasm::MaskMode::All), std::string("8D ?? ?? 85 ?? 0F 4F"));
            options.MinBytes = 11;
            CHECK_EQ(text(Disasm::MaskMode::All), std::string("8D ?? ?? 85 ?? 0F 4F ?? 83 EC 20"));
            const std::uint8_t sub[] = { 0x83, 0xEC, 0x20 };
            const Disasm::Instruction line = disassembler.Decode(0x1000, sub, sizeof(sub));
            const auto layout = disassembler.Layout(line);
            CHECK(layout && !layout->RegisterInReg);
        }

        // Three neighbouring regions (different protections, so separate regions).
        // A scan never matches across a region end, so neither may a signature.
        void RegionBoundaries(const Target::Process& process, const Disasm::Disassembler& disassembler)
        {
            constexpr std::size_t kPage = 0x1000;
            auto* reserve = static_cast<std::uint8_t*>(::VirtualAlloc(nullptr, kPage * 3, MEM_RESERVE, PAGE_NOACCESS));
            CHECK(reserve != nullptr);
            if (!reserve)
                return;
            ::VirtualAlloc(reserve, kPage, MEM_COMMIT, PAGE_READWRITE);
            ::VirtualAlloc(reserve + kPage, kPage, MEM_COMMIT, PAGE_EXECUTE_READWRITE);
            ::VirtualAlloc(reserve + kPage * 2, kPage, MEM_COMMIT, PAGE_READWRITE);
            std::memset(reserve, 0xCC, kPage * 3);
            const std::uint8_t body[] = { 0x89, 0x41, 0x10, 0x89, 0x51, 0x14, 0xC3 };
            const std::uint8_t unique[] = { 0xB9, 0x37, 0x13, 0x00, 0x00 };
            std::uint8_t* code = reserve + kPage;
            for (std::size_t copy = 1; copy < 8; ++copy)
                std::memcpy(code + copy * 0x100, body, sizeof(body));
            std::memcpy(code - sizeof(unique), unique, sizeof(unique));
            std::memcpy(code, body, sizeof(body));
            code[sizeof(body)] = 0x90;
            const std::uint64_t base = reinterpret_cast<std::uint64_t>(reserve);
            Disasm::SignatureOptions options;
            options.Range = std::make_pair(base, base + kPage * 3);
            options.AllowOffset = true;
            options.MinBytes = 0;
            options.MinSaving = 0;
            std::string error;
            const auto start = Disasm::MakeSignature(process, disassembler, base + kPage, options, error);
            CHECK_MSG(start && start->Start >= base + kPage && start->Verified, start ? Text(*start) : error);

            std::uint8_t* last = code + kPage - sizeof(body);
            std::memcpy(last, body, sizeof(body));
            std::memcpy(reserve + kPage * 2, unique, sizeof(unique));
            const auto end = Disasm::MakeSignature(process, disassembler, base + kPage * 2 - sizeof(body), options, error);
            CHECK_MSG(!end || (end->Verified && end->Start + end->Bytes.size() <= base + kPage * 2), end ? Text(*end) : error);
            CHECK_MSG(end || error.find("within 7 bytes") != std::string::npos, error);
            // getUniqueAOB: twelve bytes at the region end that occur once more elsewhere, there
            // followed by a nop, here by the next region's first byte; only a pattern that runs
            // past the end tells them apart, and no scan would match that one.
            const std::uint8_t twelve[] = { 0x89, 0x41, 0x10, 0x89, 0x51, 0x14, 0x89, 0x59, 0x18, 0x89, 0x71, 0x1C };
            std::memcpy(code + 0x700, twelve, sizeof(twelve));
            code[0x700 + sizeof(twelve)] = 0x90;
            std::memcpy(code + kPage - sizeof(twelve), twelve, sizeof(twelve));
            Disasm::UniqueAobOptions aobOptions;
            aobOptions.BackSteps = 0;
            const auto aob = Disasm::FindUniqueAob(process, disassembler, base + kPage * 2 - sizeof(twelve), aobOptions);
            CHECK_MSG(!aob || aob->Start + aob->Bytes.size() <= base + kPage * 2, aob ? "getUniqueAOB ran past the region end: " + aob->Text : std::string());
            ::VirtualFree(reserve, 0, MEM_RELEASE);
        }

        // A copy of the code that begins in one region and ends in the next counts, although the two differ in protection.
        void CopyAcrossRegions(const Target::Process& process, const Disasm::Disassembler& disassembler)
        {
            constexpr std::size_t kPage = 0x1000;
            const std::uint8_t body[] = { 0x89, 0x41, 0x10, 0x89, 0x51, 0x14, 0x89, 0x59, 0x18, 0x89, 0x71, 0x1C, 0xC3 };
            Block block(kPage * 3, PAGE_EXECUTE_READWRITE);
            CHECK(block.Data != nullptr);
            if (!block.Data)
                return;
            std::memset(block.Data, 0xCC, block.Size);
            std::memcpy(block.Data + 0x100, body, sizeof(body));
            std::memcpy(block.Data + kPage - 5, body, sizeof(body) - 1);
            Scan::Pattern pattern;
            pattern.Bytes.assign(body, body + sizeof(body));
            pattern.Mask.assign(sizeof(body), 0xFF);
            for (const DWORD protect : { DWORD(PAGE_EXECUTE_READWRITE), DWORD(PAGE_READWRITE) })
            {
                DWORD old = 0;
                CHECK(::VirtualProtect(block.Data + kPage, kPage, protect, &old));
                const std::size_t need = Disasm::UniqueLength(process, pattern, block.At(0x100), block.At(0), block.At(block.Size), false);
                CHECK_MSG(need == sizeof(body), Format("12 of 13 bytes occur again across a page of protection %02lX: %zu bytes tell them apart", protect, need));
                Disasm::SignatureOptions options = InBlock(block);
                options.CodeOnly = false;
                options.MinBytes = 0;
                std::string error;
                const auto made = Disasm::MakeSignature(process, disassembler, block.At(0x100), options, error);
                CHECK_MSG(made && made->Verified && made->Bytes.size() == sizeof(body), Format("protection %02lX: ", protect) + (made ? Text(*made) + (made->Verified ? "" : ", not unique") : error));
            }
        }

        // "Code only" makes a pattern unique among code; aobscan searches all memory and takes the
        // first hit, so a copy of the bytes in data must show in the result and in the AA line.
        void CodeOnlyCopies(const Target::Process& process, const Disasm::Disassembler& disassembler)
        {
            constexpr std::size_t kPage = 0x1000;
            auto* reserve = static_cast<std::uint8_t*>(::VirtualAlloc(nullptr, kPage * 2, MEM_RESERVE, PAGE_NOACCESS));
            CHECK(reserve != nullptr);
            if (!reserve)
                return;
            ::VirtualAlloc(reserve, kPage, MEM_COMMIT, PAGE_READWRITE);
            ::VirtualAlloc(reserve + kPage, kPage, MEM_COMMIT, PAGE_EXECUTE_READWRITE);
            std::memset(reserve, 0xCC, kPage * 2);
            const std::uint8_t body[] = { 0x89, 0x41, 0x10, 0x89, 0x51, 0x14, 0x89, 0x59, 0x18, 0x89, 0x71, 0x1C, 0xC3 };
            std::uint8_t* code = reserve + kPage + 0x100;
            std::memcpy(code, body, sizeof(body));
            const std::uint64_t base = reinterpret_cast<std::uint64_t>(reserve);
            Disasm::SignatureOptions options;
            options.Range = std::make_pair(base, base + kPage * 2);
            options.CodeOnly = true;
            options.MinBytes = 0;
            std::string error;
            const auto alone = Disasm::MakeSignature(process, disassembler, reinterpret_cast<std::uint64_t>(code), options, error);
            CHECK_MSG(alone && alone->Verified && !alone->UniqueOnlyInCode, alone ? Text(*alone) : error);
            std::memcpy(reserve + 0x200, body, sizeof(body));
            const auto copied = Disasm::MakeSignature(process, disassembler, reinterpret_cast<std::uint64_t>(code), options, error);
            CHECK_MSG(copied && copied->Verified && copied->UniqueOnlyInCode, copied ? Text(*copied) : error);
            if (copied)
            {
                const std::string line = Disasm::FormatSignature(*copied, Disasm::SignatureFormat::AutoAssembler, {});
                CHECK_MSG(line.find("unique in code only") != std::string::npos, line);
            }
            ::VirtualFree(reserve, 0, MEM_RELEASE);
        }

        // ∑ L1 (Isaac): getUniqueAOB gave nil where the signature maker found a pattern. Here 70 functions
        //   share their first 120 bytes (more than getUniqueAOB's 96, as MSVC's SEH prologue and stack setup
        //   do across thousands of functions) and differ only after that. The old search stopped at 64 hits
        //   and only stepped backwards; the pattern has to start after the address, with an offset.
        void SharedPrologue(const Target::Process& process, const Disasm::Disassembler& disassembler)
        {
            constexpr std::size_t kCopies = 70;
            constexpr std::size_t kStride = 0x100;
            Block block(kCopies * kStride, PAGE_EXECUTE_READWRITE);
            if (!block.Data)
                return;
            std::memset(block.Data, 0xCC, block.Size);
            std::vector<std::uint8_t> shared;
            shared.push_back(0x55);
            shared.insert(shared.end(), { 0x48, 0x89, 0xE5 });
            while (shared.size() < 120)
                shared.insert(shared.end(), { 0x48, 0x89, 0xC8, 0x48, 0x01, 0xD0 });
            for (std::size_t copy = 0; copy < kCopies; ++copy)
            {
                std::vector<std::uint8_t> code = shared;
                const std::uint32_t tag = 0x1000 + static_cast<std::uint32_t>(copy) * 7;
                code.insert(code.end(), { 0xB8, static_cast<std::uint8_t>(tag), static_cast<std::uint8_t>(tag >> 8), 0x00, 0x00, 0x5D, 0xC3 });
                block.Put(copy * kStride, code);
            }
            Disasm::UniqueAobOptions options;
            options.CodeOnly = true;
            for (const std::size_t copy : { std::size_t(0), std::size_t(33), kCopies - 1 })
            {
                const std::uint64_t address = block.At(copy * kStride);
                const auto aob = Disasm::FindUniqueAob(process, disassembler, address, options);
                CHECK_MSG(aob.has_value(), "no unique AOB for copy " + std::to_string(copy));
                if (!aob)
                    continue;
                Scan::PatternFilter code;
                code.Executable = Scan::Tristate::Yes;
                const auto parsed = Scan::ParsePattern(aob->Text);
                CHECK_MSG(parsed.has_value(), aob->Text);
                if (!parsed)
                    continue;
                const std::vector<std::uint64_t> hits = Scan::FindPattern(process, *parsed, process.LowestAddress(), process.HighestAddress(), code, 4);
                CHECK_MSG(hits.size() == 1 && hits.front() + static_cast<std::int64_t>(aob->Offset) == address, aob->Text + " offset " + std::to_string(aob->Offset));
                CHECK(aob->Offset < 0);
                CHECK(aob->Bytes.size() == aob->Mask.size() && aob->Bytes.size() <= 96);
            }
        }

        void Formats()
        {
            Disasm::Signature signature;
            signature.Module = "game.exe";
            signature.Bytes = { { 0x48, false }, { 0x8B, false }, { 0x05, false }, { 0x00, true }, { 0x00, true }, { 0xC3, false } };
            Disasm::SignatureFormatting formatting;
            CHECK_EQ(Disasm::FormatSignature(signature, Disasm::SignatureFormat::Aob, formatting), std::string("48 8B 05 ?? ?? C3"));
            formatting.Wildcard = Disasm::SignatureWildcard::Single;
            CHECK_EQ(Disasm::FormatSignature(signature, Disasm::SignatureFormat::Aob, formatting), std::string("48 8B 05 ? ? C3"));
            formatting.Spaces = false;
            CHECK_EQ(Disasm::FormatSignature(signature, Disasm::SignatureFormat::Aob, formatting), std::string("488B05????C3"));
            formatting.Spaces = true;
            formatting.Wildcard = Disasm::SignatureWildcard::Star;
            CHECK_EQ(Disasm::FormatSignature(signature, Disasm::SignatureFormat::Aob, formatting), std::string("48 8B 05 * * C3"));
            formatting.Wildcard = Disasm::SignatureWildcard::DoubleStar;
            CHECK_EQ(Disasm::FormatSignature(signature, Disasm::SignatureFormat::AutoAssembler, formatting), std::string("aobscanmodule(INJECT,game.exe,48 8B 05 ** ** C3)"));
            CHECK_EQ(Disasm::FormatSignature(signature, Disasm::SignatureFormat::CodeMask, formatting), std::string("\"\\x48\\x8B\\x05\\x00\\x00\\xC3\", \"xxx??x\""));
            CHECK_EQ(Disasm::FormatSignature(signature, Disasm::SignatureFormat::ByteArray, formatting), std::string("{ 0x48, 0x8B, 0x05, 0x00, 0x00, 0xC3 }, \"xxx??x\""));
            signature.Offset = -8;
            CHECK_EQ(Disasm::FormatSignature(signature, Disasm::SignatureFormat::AutoAssembler, {}), std::string("aobscanmodule(INJECT,game.exe,48 8B 05 ?? ?? C3) // INJECT-08"));
            for (const Disasm::SignatureWildcard wildcard : { Disasm::SignatureWildcard::Double, Disasm::SignatureWildcard::Single, Disasm::SignatureWildcard::DoubleStar, Disasm::SignatureWildcard::Star })
            {
                for (const bool spaces : { true, false })
                {
                    Disasm::SignatureFormatting each;
                    each.Wildcard = wildcard;
                    each.Spaces = spaces;
                    const auto parsed = Scan::ParsePattern(Disasm::SignatureText(signature.Bytes, each));
                    CHECK_MSG(parsed && parsed->Bytes.size() == 6 && parsed->Mask[3] == 0 && parsed->Mask[5] == 0xFF, Disasm::SignatureText(signature.Bytes, each));
                }
            }
        }

        void Parsing()
        {
            const auto text = [](const std::string& input) -> std::string
                {
                    std::string error;
                    const auto parsed = Disasm::ParseSignature(input, error);
                    return parsed ? parsed->Text : "error: " + error;
                };
            CHECK_EQ(text("48 8B ? ? 66"), std::string("48 8B ?? ?? 66"));
            CHECK_EQ(text("48 8B ** * 66"), std::string("48 8B ?? ?? 66"));
            CHECK_EQ(text("488B????66"), std::string("48 8B ?? ?? 66"));
            CHECK_EQ(text("\"48 8B ?? ?? 66\""), std::string("48 8B ?? ?? 66"));
            CHECK_EQ(text("\"\\x48\\x8B\\x00\\x00\\x66\", \"xx??x\""), std::string("48 8B ?? ?? 66"));
            CHECK_EQ(text("{ 0x48, 0x8B, 0x05 }"), std::string("48 8B 05"));
            CHECK_EQ(text("4? 8B ?5"), std::string("4? 8B ?5"));
            CHECK_EQ(text("Address of signature = game.exe + 0x00001234\n\"\\x48\\x8B\", \"xx\"\n\"48 8B\""), std::string("48 8B"));
            CHECK_EQ(text("// player hook\n48 8B 05 ?? ?? ?? ??"), std::string("48 8B 05 ?? ?? ?? ??"));
            std::string error;
            const auto aa = Disasm::ParseSignature("aobscanmodule(INJECT,game.exe,48 8B 05 ** ** ** **) // INJECT+0C", error);
            CHECK(aa && aa->Module == "game.exe" && aa->Text == "48 8B 05 ?? ?? ?? ??" && aa->Source == "aobscanmodule");
            const auto bare = Disasm::ParseSignature("\\x48\\x00\\x8B", error);
            CHECK(bare && bare->Text == "48 00 8B" && bare->Notes.size() == 1);
            CHECK(text("zz 48").starts_with("error"));
            CHECK(text("?? ??").starts_with("error"));
            CHECK(text("").starts_with("error"));
            CHECK(text("\"\\x48\\x8B\", \"x\"").starts_with("error"));
            const auto lead = Disasm::ParseSignature("?? 48 8B", error);
            CHECK(lead && lead->Wildcards == 1 && lead->Fixed == 2 && !lead->Notes.empty());
        }

        void LuaApi()
        {
            Settings settings;
            Engine engine(settings);
            Lua::LuaEngine& lua = engine.Lua();
            // In this very process the scan buffers hold copies of what they read, so all memory is never unique here.
            engine.Options().SignatureCodeOnly = true;
            CHECK(engine.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok());
            Block block(64 * 1024, PAGE_EXECUTE_READWRITE);
            if (!block.Data)
                return;
            std::memset(block.Data, 0xCC, block.Size);
            block.Put(0x100, { 0x48, 0x8B, 0x05, 0x11, 0x22, 0x33, 0x04, 0x89, 0x41, 0x10, 0xC3 });
            const std::string at = std::to_string(block.At(0x100));
            const std::string script =
                "local made = assert(manifold.signature.make(" + at + ", { scope = 'process', codeOnly = true, wildcard = '?' }))\n"
                "assert(made.pattern:sub(1, 8) == '48 8B 05', made.pattern)\n"
                "assert(made.address == " + at + " and made.start == made.address and made.offset == 0)\n"
                "assert(made.scope == 'process' and made.verified and #made.bytes == made.length)\n"
                "assert(made.bytes[4].wild and made.bytes[4].role == 'address' and made.bytes[1].role == 'prefix')\n"
                "assert(made.mask:sub(1, 7) == 'xxx' .. string.rep('?', 4))\n"
                "local parsed = assert(manifold.signature.parse('aobscanmodule(INJECT,game.exe,48 8B ** **)'))\n"
                "assert(parsed.pattern == '48 8B ' .. string.rep('?', 2) .. ' ' .. string.rep('?', 2) and parsed.module == 'game.exe' and parsed.fixed == 2 and parsed.wildcards == 2)\n"
                "local hits = assert(manifold.signature.find(made.pattern, { executable = true }))\n"
                "assert(#hits == 1 and hits[1] == made.address, #hits)\n"
                "local none, problem = manifold.signature.parse('zz')\n"
                "assert(none == nil and problem.code == 'ME-2003', tostring(problem and problem.code))\n"
                "local facade, why = ManifoldSigMaker:Pattern(" + at + ")\n"
                "assert(facade, why)\n"
                "assert(facade == manifold.signature.make(" + at + ").pattern)\n"
                "assert(manifold.has('signature.make') and manifold.apiVersion >= 1)\n";
            const Status status = lua.Run(script, "signature api");
            CHECK_MSG(status.Ok(), status.Text);

            Block many(64 * 1024, PAGE_EXECUTE_READWRITE);
            if (!many.Data)
                return;
            std::random_device random;
            std::vector<std::uint8_t> marker(8);
            for (std::size_t i = 0; i < marker.size(); ++i)
                marker[i] = static_cast<std::uint8_t>(((i + 1) << 4) | (random() & 0x0F));
            const std::string pattern = HexBytes(marker);
            for (std::size_t copy = 0; copy < 5000; ++copy)
                many.Put(copy * marker.size(), marker);
            std::string counts;
            const Status limits = lua.RunWithResult("local pattern = '" + pattern + "'\n"
                "local large = #assert(manifold.signature.find(pattern, { executable = true, limit = 10000 }))\n"
                "local float = #assert(manifold.signature.find(pattern, { executable = true, limit = 300.0 }))\n"
                "return large .. ' ' .. float", "signature limits", counts);
            CHECK_MSG(limits.Ok() && counts == "5000 300", limits.Ok() ? counts : limits.Text);
        }

        void Speed(const Target::Process& process, const Disasm::Disassembler& disassembler)
        {
            const auto self = process.ModuleAt(reinterpret_cast<std::uint64_t>(&Oracle));
            CHECK(self.has_value());
            if (!self)
                return;
            std::string error;
            Disasm::SignatureOptions options;
            const auto started = std::chrono::steady_clock::now();
            const auto made = Disasm::MakeSignature(process, disassembler, reinterpret_cast<std::uint64_t>(&Oracle), options, error);
            const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
            CHECK_MSG(made && made->Verified, error);
            if (made)
                std::printf("  signature for Oracle in %s: %s (%zu bytes, %s searched, %.1f ms)\n", self->Name.c_str(), Text(*made).c_str(), made->Bytes.size(),
                    Grouped(made->SearchedBytes).c_str(), seconds * 1000.0);
            options.AllowOffset = true;
            const auto shifted = Disasm::MakeSignature(process, disassembler, reinterpret_cast<std::uint64_t>(&Oracle), options, error);
            CHECK_MSG(shifted && shifted->Verified, error);
            if (shifted)
                std::printf("  with an AoB offset: %s (offset %lld, %zu candidates, %.1f ms)\n", Text(*shifted).c_str(), static_cast<long long>(shifted->Offset),
                    shifted->Candidates.size(), shifted->Seconds * 1000.0);
        }
    }

    int RunSignatureTests()
    {
        const int before = Totals().Failures;
        auto opened = Target::Process::Open(MakeProcessId(static_cast<std::uint32_t>(_getpid())));
        CHECK(opened.Ok());
        if (!opened.Ok())
            return Totals().Failures - before;
        const std::shared_ptr<Target::Process> process = *opened;
        Disasm::Disassembler disassembler(true);
        Layouts(disassembler);
        AgainstOracle(*process);
        Masking(*process, disassembler);
        Offsets(*process, disassembler);
        RegionBoundaries(*process, disassembler);
        CopyAcrossRegions(*process, disassembler);
        CodeOnlyCopies(*process, disassembler);
        SharedPrologue(*process, disassembler);
        Registers(*process, disassembler);
        Formats();
        Parsing();
        Speed(*process, disassembler);
        LuaApi();
        return Totals().Failures - before;
    }
}

namespace Manifold::Tests
{
    MANIFOLD_SUITE("signatures", "Signature maker", 32, [](const SuiteContext&) { return RunSignatureTests(); });
}
