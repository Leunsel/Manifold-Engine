#include "Common/Ledger.h"

#include <windows.h>

#include <cstddef>
#include <cstring>
#include <random>

extern "C" const IMAGE_DOS_HEADER __ImageBase;

namespace Tutorial
{
    namespace
    {
        std::uint64_t Mix(std::uint64_t sum, std::uint64_t word)
        {
            sum = (sum ^ word) * 0x9E3779B97F4A7C15ull;
            return sum ^ (sum >> 29);
        }

        // The sections nobody writes to in a normal run, without the learner's code.
        std::uint64_t Measure()
        {
            // ∑ Not asked of Windows: the answer would come through the import table, which is not measured.
            const auto* base = reinterpret_cast<const std::byte*>(&__ImageBase);
            const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
            // ∑ Overlays and recorders put their hooks into the import table, which lies among the constants.
            const IMAGE_DATA_DIRECTORY& imports = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IAT];
            // ∑ Until the next restart of Windows the program is loaded at the same address, so seal and salt of one that is further would fit here too.
            std::uint64_t sum = ::GetCurrentProcessId();
            const IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(nt);
            for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section)
            {
                // The linker adds a section nobody may read (.retplne).
                if ((section->Characteristics & (IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_WRITE | IMAGE_SCN_MEM_DISCARDABLE)) != IMAGE_SCN_MEM_READ ||
                    std::memcmp(section->Name, ".task", sizeof(".task")) == 0)
                    continue;
                // ∑ The header is not measured itself: changed, it could name a copy of the program as the place to look at.
                sum = Mix(sum, section->VirtualAddress);
                for (DWORD at = section->VirtualAddress; at < section->VirtualAddress + section->Misc.VirtualSize; at += sizeof(std::uint64_t))
                {
                    if (at - imports.VirtualAddress < imports.Size)
                        continue;
                    std::uint64_t word = 0;
                    std::memcpy(&word, base + at, sizeof(word));
                    sum = Mix(sum, word);
                }
            }
            return sum;
        }

        std::uint64_t Seal(std::uint64_t key, std::uint32_t place)
        {
            return Mix(Mix(key, place), key);
        }
    }

    Ledger::Ledger(std::uint32_t places)
        : m_places(places)
    {
        std::random_device random;
        m_salt = (static_cast<std::uint64_t>(random()) << 32) | random();
        m_seal = Seal(Measure() ^ m_salt, 0);
    }

    std::optional<std::uint32_t> Ledger::Place() const
    {
        const std::uint64_t key = Measure() ^ m_salt;
        for (std::uint32_t place = 0; place < m_places; ++place)
        {
            if (Seal(key, place) == m_seal)
                return place;
        }
        return std::nullopt;
    }

    bool Ledger::Move(std::uint32_t from, std::uint32_t to)
    {
        const std::uint64_t key = Measure() ^ m_salt;
        if (to >= m_places || Seal(key, from) != m_seal)
            return false;
        m_seal = Seal(key, to);
        return true;
    }
}
