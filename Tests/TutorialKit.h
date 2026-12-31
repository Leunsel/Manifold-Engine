#pragma once

#include "TestKit.h"

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <windows.h>
#include <psapi.h>

namespace Manifold::Tests
{
    // One of the tutorials without a window (Tutorials/Common/Shell.h): a line in, a line out.
    class TutorialProcess final
    {
    public:
        struct Section
        {
            std::string Name;
            std::uint64_t Base = 0;
            std::uint32_t Size = 0;
            bool Writable = false;
        };

        explicit TutorialProcess(const std::filesystem::path& program)
        {
            SECURITY_ATTRIBUTES inherited{ sizeof(inherited), nullptr, TRUE };
            HANDLE childIn = nullptr;
            HANDLE childOut = nullptr;
            ::CreatePipe(&childIn, &m_in, &inherited, 0);
            ::CreatePipe(&m_out, &childOut, &inherited, 0);
            ::SetHandleInformation(m_in, HANDLE_FLAG_INHERIT, 0);
            ::SetHandleInformation(m_out, HANDLE_FLAG_INHERIT, 0);
            STARTUPINFOW startup{ sizeof(startup) };
            startup.dwFlags = STARTF_USESTDHANDLES;
            startup.hStdInput = childIn;
            startup.hStdOutput = childOut;
            startup.hStdError = childOut;
            std::wstring command = L"\"" + program.wstring() + L"\" --headless";
            const BOOL started = ::CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &m_info);
            ::CloseHandle(childIn);
            ::CloseHandle(childOut);
            CHECK_MSG(started, "could not start " + program.string());
        }

        ~TutorialProcess()
        {
            ::CloseHandle(m_in);
            if (m_info.hProcess && ::WaitForSingleObject(m_info.hProcess, 2000) != WAIT_OBJECT_0)
                ::TerminateProcess(m_info.hProcess, 1);
            ::CloseHandle(m_out);
            if (m_info.hThread)
                ::CloseHandle(m_info.hThread);
            if (m_info.hProcess)
                ::CloseHandle(m_info.hProcess);
        }

        TutorialProcess(const TutorialProcess&) = delete;
        TutorialProcess& operator=(const TutorialProcess&) = delete;

        DWORD Id() const { return m_info.dwProcessId; }
        HANDLE Handle() const { return m_info.hProcess; }
        bool Running() const { return m_info.hProcess && ::WaitForSingleObject(m_info.hProcess, 0) == WAIT_TIMEOUT; }

        // The answer, or "(ended)" when the program is gone.
        std::string Say(std::string_view line)
        {
            const std::string text = std::string(line) + "\n";
            DWORD moved = 0;
            if (!::WriteFile(m_in, text.data(), static_cast<DWORD>(text.size()), &moved, nullptr))
                return "(ended)";
            std::string answer;
            for (char c = 0; ::ReadFile(m_out, &c, 1, &moved, nullptr) && moved == 1;)
            {
                if (c == '\n')
                    return answer;
                if (c != '\r')
                    answer += c;
            }
            return "(ended)";
        }

        std::vector<Section> Sections() const
        {
            std::vector<Section> sections;
            HMODULE module = nullptr;
            DWORD needed = 0;
            std::vector<unsigned char> head(0x1000);
            if (!::EnumProcessModules(Handle(), &module, sizeof(module), &needed) || !Read(reinterpret_cast<std::uint64_t>(module), head.data(), head.size()))
                return sections;
            const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(head.data() + reinterpret_cast<const IMAGE_DOS_HEADER*>(head.data())->e_lfanew);
            const IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(nt);
            for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section)
            {
                const char* name = reinterpret_cast<const char*>(section->Name);
                sections.push_back({ std::string(name, ::strnlen(name, sizeof(section->Name))), reinterpret_cast<std::uint64_t>(module) + section->VirtualAddress,
                    section->Misc.VirtualSize, (section->Characteristics & IMAGE_SCN_MEM_WRITE) != 0 });
            }
            return sections;
        }

        std::optional<Section> FindSection(std::string_view name) const
        {
            for (const Section& section : Sections())
            {
                if (section.Name == name)
                    return section;
            }
            return std::nullopt;
        }

        bool Read(std::uint64_t address, void* data, std::size_t size) const
        {
            SIZE_T moved = 0;
            return ::ReadProcessMemory(Handle(), reinterpret_cast<const void*>(address), data, size, &moved) && moved == size;
        }

        // Also into code and constants.
        bool Write(std::uint64_t address, const void* data, std::size_t size) const
        {
            DWORD before = 0;
            SIZE_T moved = 0;
            void* place = reinterpret_cast<void*>(address);
            if (!::VirtualProtectEx(Handle(), place, size, PAGE_EXECUTE_READWRITE, &before))
                return false;
            const BOOL written = ::WriteProcessMemory(Handle(), place, data, size, &moved);
            ::VirtualProtectEx(Handle(), place, size, before, &before);
            return written && moved == size;
        }

        // Where the bytes are in a section, 0 for nowhere.
        std::uint64_t Find(std::string_view section, const void* bytes, std::size_t size) const
        {
            const auto found = FindSection(section);
            if (!found)
                return 0;
            std::string memory(found->Size, '\0');
            if (!Read(found->Base, memory.data(), memory.size()))
                return 0;
            const std::size_t at = memory.find(std::string_view(static_cast<const char*>(bytes), size));
            return at == std::string::npos ? 0 : found->Base + at;
        }

    private:
        PROCESS_INFORMATION m_info{};
        HANDLE m_in = nullptr;
        HANDLE m_out = nullptr;
    };
}
