#include "Target/Symbols.h"

#include "Core/Text.h"

#include <algorithm>
#include <cstdlib>

#include <windows.h>

// The CRT's undecorator (vcruntime undname.cxx), behind its own lock.
extern "C" char* __cdecl __unDName(char* buffer, const char* mangled, int length, void* (__cdecl* allocate)(std::size_t), void(__cdecl* release)(void*), unsigned short flags);

namespace Manifold::Target
{
    namespace
    {
        // ∑ Cheat Engine caps a symbol's size at 64 KB (symbolhandler.pas, ES);
        // an export's size is dbghelp's gap to the next export.
        constexpr std::uint64_t kExportReach = 0x10000;
        constexpr unsigned short kUndecorateNameOnly = 0x1000;
        constexpr int kMaxExpressionDepth = 64;

        std::string StemOf(const ModuleInfo& module)
        {
            std::string stem = module.Name;
            if (const std::size_t dot = stem.rfind('.'); dot != std::string::npos)
                stem.resize(dot);
            return stem;
        }

        std::string ShownName(const ModuleInfo& module, const ExportSymbol& symbol)
        {
            return StemOf(module) + "." + (symbol.Shown.empty() ? symbol.Name : symbol.Shown);
        }

        class Parser
        {
        public:
            Parser(std::string_view text, const Symbols& symbols, const ExtraResolver& extra, const std::shared_ptr<Process>& process)
                : m_text(text), m_symbols(symbols), m_extra(extra), m_process(process)
            {
            }

            Evaluation Run()
            {
                Evaluation result;
                SkipSpace();
                if (m_at >= m_text.size())
                {
                    result.Error = Status::Fail(ErrorCode::ExprSyntax, m_text);
                    return result;
                }
                const std::optional<std::uint64_t> value = Expression();
                SkipSpace();
                if (!m_error.Ok())
                {
                    result.Error = m_error;
                    return result;
                }
                if (!value || m_at != m_text.size())
                {
                    result.Error = Status::Fail(ErrorCode::ExprSyntax, m_text);
                    return result;
                }
                result.Value = *value;
                result.UsedPointer = m_usedPointer;
                return result;
            }

        private:
            struct Nesting
            {
                explicit Nesting(int& depth) : Depth(depth) { ++Depth; }
                ~Nesting() { --Depth; }
                Nesting(const Nesting&) = delete;
                Nesting& operator=(const Nesting&) = delete;
                int& Depth;
            };

            void SkipSpace()
            {
                while (m_at < m_text.size() && (m_text[m_at] == ' ' || m_text[m_at] == '\t'))
                    ++m_at;
            }

            bool Take(char c)
            {
                SkipSpace();
                if (m_at < m_text.size() && m_text[m_at] == c)
                {
                    ++m_at;
                    return true;
                }
                return false;
            }

            std::optional<std::uint64_t> Expression()
            {
                std::optional<std::uint64_t> value = Term();
                while (value)
                {
                    if (Take('+'))
                    {
                        const auto right = Term();
                        if (!right)
                            return std::nullopt;
                        *value += *right;
                    }
                    else if (Take('-'))
                    {
                        const auto right = Term();
                        if (!right)
                            return std::nullopt;
                        *value -= *right;
                    }
                    else
                    {
                        break;
                    }
                }
                return value;
            }

            std::optional<std::uint64_t> Term()
            {
                std::optional<std::uint64_t> value = Factor();
                while (value)
                {
                    if (Take('*'))
                    {
                        const auto right = Factor();
                        if (!right)
                            return std::nullopt;
                        *value *= *right;
                    }
                    else if (Take('/'))
                    {
                        const auto right = Factor();
                        if (!right)
                            return std::nullopt;
                        if (*right == 0)
                        {
                            Fail(Status::Fail(ErrorCode::ExprDivideByZero, m_text));
                            return std::nullopt;
                        }
                        *value /= *right;
                    }
                    else
                    {
                        break;
                    }
                }
                return value;
            }

            std::optional<std::uint64_t> Factor()
            {
                const Nesting nesting(m_depth);
                SkipSpace();
                if (m_at >= m_text.size() || m_depth > kMaxExpressionDepth)
                    return Fail(Status::Fail(ErrorCode::ExprSyntax, m_text));

                const char c = m_text[m_at];
                if (c == '[')
                {
                    ++m_at;
                    const auto inner = Expression();
                    if (!inner || !Take(']'))
                        return inner ? Fail(Status::Fail(ErrorCode::ExprSyntax, m_text)) : std::nullopt;
                    if (!m_process)
                        return Fail(Status::Fail(ErrorCode::NoProcess));
                    m_usedPointer = true;
                    const auto pointer = m_process->ReadPointer(*inner);
                    if (!pointer)
                        return Fail(Status::Fail(ErrorCode::ExprPointerUnreadable, Hex(*inner)));
                    return pointer;
                }
                if (c == '(')
                {
                    ++m_at;
                    const auto inner = Expression();
                    if (!inner || !Take(')'))
                        return inner ? Fail(Status::Fail(ErrorCode::ExprSyntax, m_text)) : std::nullopt;
                    return inner;
                }
                if (c == '-')
                {
                    ++m_at;
                    const auto inner = Factor();
                    if (!inner)
                        return std::nullopt;
                    return ~*inner + 1;
                }
                if (c == '+')
                {
                    ++m_at;
                    return Factor();
                }
                if (c == '#')
                {
                    ++m_at;
                    const std::size_t start = m_at;
                    while (m_at < m_text.size() && m_text[m_at] >= '0' && m_text[m_at] <= '9')
                        ++m_at;
                    const auto value = ParseDecimal(m_text.substr(start, m_at - start));
                    if (!value)
                        return Fail(Status::Fail(ErrorCode::ExprSyntax, m_text));
                    return static_cast<std::uint64_t>(*value);
                }
                if (c == '"' || c == '\'')
                {
                    const std::size_t close = m_text.find(c, m_at + 1);
                    if (close == std::string_view::npos)
                        return Fail(Status::Fail(ErrorCode::ExprSyntax, m_text));
                    const std::string_view name = m_text.substr(m_at + 1, close - m_at - 1);
                    m_at = close + 1;
                    return Name(name, false);
                }
                if (c == '$' && m_at + 1 < m_text.size() && Symbols::IsNameChar(m_text[m_at + 1]))
                {
                    std::size_t end = m_at + 1;
                    while (end < m_text.size() && Symbols::IsNameChar(m_text[end]))
                        ++end;
                    const std::string_view word = m_text.substr(m_at + 1, end - m_at - 1);
                    if (std::all_of(word.begin(), word.end(), [](char ch) { return IsHexDigit(ch); }))
                    {
                        ++m_at;
                        return Number();
                    }
                    const std::string_view name = m_text.substr(m_at, end - m_at);
                    m_at = end;
                    return Name(name, false);
                }
                if (Symbols::IsNameChar(c))
                {
                    if (const auto managed = ManagedName())
                        return managed;
                    std::string module;
                    if (const std::size_t length = SpecialModule(module))
                    {
                        m_at += length;
                        const std::size_t suffix = m_at;
                        while (m_at < m_text.size() && Symbols::IsNameChar(m_text[m_at]))
                            ++m_at;
                        module += m_text.substr(suffix, m_at - suffix);
                        return Name(module, false);
                    }
                    const std::size_t start = m_at;
                    while (m_at < m_text.size() && Symbols::IsNameChar(m_text[m_at]))
                        ++m_at;
                    const std::string_view word = m_text.substr(start, m_at - start);
                    if (word.size() > 2 && word[0] == '0' && (word[1] == 'x' || word[1] == 'X'))
                    {
                        const auto value = ParseHex(word);
                        if (!value)
                            return Fail(Status::Fail(ErrorCode::ExprSyntax, m_text));
                        return value;
                    }
                    return Name(word, true);
                }
                return Fail(Status::Fail(ErrorCode::ExprSyntax, m_text));
            }

            // A managed method named with its assembly, Assembly-CSharp:Player:TakeDamage:
            // the dash belongs to the assembly name when a ':' follows it in the
            // same word. Taken only when the whole word resolves, so a - b:c
            // still subtracts.
            std::optional<std::uint64_t> ManagedName()
            {
                std::size_t end = m_at;
                while (end < m_text.size() && (Symbols::IsNameChar(m_text[end]) || m_text[end] == '-'))
                    ++end;
                const std::string_view word = m_text.substr(m_at, end - m_at);
                const std::size_t dash = word.find('-');
                const std::size_t colon = word.find(':');
                if (dash == std::string_view::npos || colon == std::string_view::npos || dash > colon || word.back() == '-')
                    return std::nullopt;
                if (const auto value = m_symbols.Resolve(word))
                {
                    m_at = end;
                    return value;
                }
                return std::nullopt;
            }

            std::size_t SpecialModule(std::string& matched) const
            {
                if (!m_process)
                    return 0;
                const ModuleList modules = m_process->Modules();
                if (!modules)
                    return 0;
                const std::string_view rest = m_text.substr(m_at);
                std::size_t best = 0;
                for (const ModuleInfo& module : *modules)
                {
                    if (module.Name.find_first_of("- ") == std::string::npos)
                        continue;
                    const std::size_t dot = module.Name.rfind('.');
                    for (const std::string_view candidate : { std::string_view(module.Name), std::string_view(module.Name).substr(0, dot == std::string::npos ? module.Name.size() : dot) })
                    {
                        if (candidate.size() <= best || candidate.size() > rest.size() || !EqualsNoCase(rest.substr(0, candidate.size()), candidate))
                            continue;
                        const char next = candidate.size() < rest.size() ? rest[candidate.size()] : '\0';
                        if (next != '\0' && next != '!' && next != '.' && Symbols::IsNameChar(next))
                            continue;
                        best = candidate.size();
                        matched = module.Name;
                    }
                }
                return best;
            }

            std::optional<std::uint64_t> Number()
            {
                const std::size_t start = m_at;
                while (m_at < m_text.size() && IsHexDigit(m_text[m_at]))
                    ++m_at;
                const auto value = ParseHex(m_text.substr(start, m_at - start));
                if (!value)
                    return Fail(Status::Fail(ErrorCode::ExprSyntax, m_text));
                return value;
            }

            std::optional<std::uint64_t> Name(std::string_view word, bool mayBeNumber)
            {
                const bool hexLooking = mayBeNumber && !word.empty() && word.size() <= 16 &&
                                        std::all_of(word.begin(), word.end(), [](char ch) { return IsHexDigit(ch); });
                if (hexLooking)
                {
                    if (const auto registered = m_symbols.FindRegistered(word))
                        return registered;
                    if (m_extra)
                    {
                        if (const auto value = m_extra(word))
                            return value;
                    }
                    return ParseHex(word);
                }
                if (m_extra)
                {
                    if (const auto value = m_extra(word))
                        return value;
                }
                if (const auto value = m_symbols.Resolve("\"" + std::string(word) + "\""))
                    return value;
                return Fail(Status::Fail(ErrorCode::ExprUnknownSymbol, word));
            }

            std::optional<std::uint64_t> Fail(Status status)
            {
                if (m_error.Ok())
                    m_error = std::move(status);
                return std::nullopt;
            }

            std::string_view m_text;
            const Symbols& m_symbols;
            const ExtraResolver& m_extra;
            const std::shared_ptr<Process>& m_process;
            std::size_t m_at = 0;
            int m_depth = 0;
            Status m_error;
            bool m_usedPointer = false;
        };
    }

    std::string CheatEngineExportName(std::string_view raw)
    {
        if (!raw.empty() && raw[0] == '?')
        {
            // ∑ dbghelp undecorates with UNDNAME_NAME_ONLY. The CRT's undecorator
            // gives the same text (3,356 C++ exports of system DLLs compared) and,
            // unlike dbghelp, may run while the PDB thread uses dbghelp.
            const std::string text(raw);
            char buffer[4096];
            if (__unDName(buffer, text.c_str(), static_cast<int>(sizeof(buffer)), &std::malloc, &std::free, kUndecorateNameOnly))
                return buffer;
        }
        // ∑ What dbghelp does with any other name, measured on a test DLL: one
        // leading _, @ or ? goes, every other @ goes, and an @ before a digit
        // ends the name (_Sleep@4, @Fast@8 and Vector@@16 lose their decoration;
        // __RTDynamicCast keeps one underscore).
        std::string_view rest = raw;
        if (!rest.empty() && (rest[0] == '_' || rest[0] == '@' || rest[0] == '?'))
            rest.remove_prefix(1);
        std::string name;
        name.reserve(rest.size());
        for (std::size_t at = 0; at < rest.size(); ++at)
        {
            if (rest[at] != '@')
            {
                name += rest[at];
                continue;
            }
            if (at + 1 < rest.size() && rest[at + 1] >= '0' && rest[at + 1] <= '9')
                break;
        }
        return name;
    }

    bool Symbols::IsNameChar(char c)
    {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '!' || c == '@' || c == '?' ||
               c == ':' || c == '~' || static_cast<unsigned char>(c) >= 0x80;
    }

    void Symbols::Attach(std::shared_ptr<Process> process)
    {
        m_process = std::move(process);
        m_rebases.Forget();
        std::lock_guard lock(m_exportLock);
        m_exports.clear();
        ++m_generation;
    }

    void Symbols::Detach()
    {
        m_process.reset();
        m_rebases.Forget();
        {
            std::lock_guard registered(m_registeredLock);
            m_registered.clear();
            m_registeredByAddress.clear();
        }
        std::lock_guard lock(m_exportLock);
        m_exports.clear();
        ++m_generation;
    }

    Status Symbols::Register(std::string_view name, std::uint64_t address, std::string_view owner, bool replace)
    {
        const std::string key = Lower(Trim(name));
        if (key.empty())
            return Status::Fail(ErrorCode::ExprSyntax, name);
        std::lock_guard lock(m_registeredLock);
        auto found = m_registered.find(key);
        if (found != m_registered.end() && !replace && found->second.Address != address)
            return Status::Fail(ErrorCode::AaSymbolTaken, name);
        if (found != m_registered.end())
            ForgetAddress(found->second.Address, key);
        m_registered[key] = UserSymbol{ Trim(name), address, std::string(owner) };
        m_registeredByAddress.emplace(address, key);
        ++m_generation;
        return Status::Success();
    }

    bool Symbols::Unregister(std::string_view name)
    {
        std::lock_guard lock(m_registeredLock);
        const auto found = m_registered.find(Lower(Trim(name)));
        if (found == m_registered.end())
            return false;
        ForgetAddress(found->second.Address, found->first);
        m_registered.erase(found);
        ++m_generation;
        return true;
    }

    bool Symbols::SetSize(std::string_view name, std::uint64_t size)
    {
        std::lock_guard lock(m_registeredLock);
        const auto found = m_registered.find(Lower(Trim(name)));
        if (found == m_registered.end())
            return false;
        found->second.Size = size;
        ++m_generation;
        return true;
    }

    const UserSymbol* Symbols::SizedAt(std::uint64_t address) const
    {
        auto below = m_registeredByAddress.upper_bound(address);
        if (below == m_registeredByAddress.begin())
            return nullptr;
        --below;
        const auto [first, last] = m_registeredByAddress.equal_range(below->first);
        const UserSymbol* best = nullptr;
        for (auto it = first; it != last; ++it)
        {
            const auto found = m_registered.find(it->second);
            if (found == m_registered.end())
                continue;
            const UserSymbol& symbol = found->second;
            if (symbol.Size && address - symbol.Address < symbol.Size && (!best || it->second < Lower(best->Name)))
                best = &symbol;
        }
        return best;
    }

    std::optional<std::string> Symbols::RegisteredName(std::uint64_t address) const
    {
        std::lock_guard lock(m_registeredLock);
        if (const UserSymbol* symbol = RegisteredAt(address))
            return symbol->Name;
        if (const UserSymbol* symbol = SizedAt(address))
            return symbol->Name + "+" + Hex(address - symbol->Address);
        return std::nullopt;
    }

    std::uint64_t Symbols::RegisteredSize(std::uint64_t address) const
    {
        std::lock_guard lock(m_registeredLock);
        std::uint64_t size = 0;
        const auto [first, last] = m_registeredByAddress.equal_range(address);
        for (auto it = first; it != last; ++it)
        {
            if (const auto found = m_registered.find(it->second); found != m_registered.end())
                size = std::max(size, found->second.Size);
        }
        return size;
    }

    void Symbols::UnregisterOwner(std::string_view owner)
    {
        std::lock_guard lock(m_registeredLock);
        for (auto it = m_registered.begin(); it != m_registered.end();)
        {
            if (it->second.Owner == owner)
            {
                ForgetAddress(it->second.Address, it->first);
                it = m_registered.erase(it);
            }
            else
            {
                ++it;
            }
        }
        ++m_generation;
    }

    void Symbols::ForgetAddress(std::uint64_t address, const std::string& key)
    {
        const auto [first, last] = m_registeredByAddress.equal_range(address);
        for (auto it = first; it != last; ++it)
        {
            if (it->second == key)
            {
                m_registeredByAddress.erase(it);
                return;
            }
        }
    }

    const UserSymbol* Symbols::RegisteredAt(std::uint64_t address) const
    {
        const auto [first, last] = m_registeredByAddress.equal_range(address);
        const std::string* best = nullptr;
        for (auto it = first; it != last; ++it)
        {
            if (!best || it->second < *best)
                best = &it->second;
        }
        if (!best)
            return nullptr;
        const auto found = m_registered.find(*best);
        return found == m_registered.end() ? nullptr : &found->second;
    }

    std::optional<std::uint64_t> Symbols::FindRegistered(std::string_view name) const
    {
        std::lock_guard lock(m_registeredLock);
        const auto found = m_registered.find(Lower(name));
        if (found == m_registered.end())
            return std::nullopt;
        return found->second.Address;
    }

    std::vector<UserSymbol> Symbols::Registered() const
    {
        std::lock_guard lock(m_registeredLock);
        std::vector<UserSymbol> list;
        list.reserve(m_registered.size());
        for (const auto& [key, symbol] : m_registered)
            list.push_back(symbol);
        return list;
    }

    std::shared_ptr<const Symbols::ExportTable> Symbols::Exports(const ModuleInfo& module) const
    {
        {
            std::lock_guard lock(m_exportLock);
            if (const auto found = m_exports.find(module.Base); found != m_exports.end() && (!module.Mark || found->second->Mark == module.Mark))
                return found->second;
        }
        auto table = std::make_shared<ExportTable>();
        table->Mark = module.Mark;
        if (m_process)
        {
            const Process& process = *m_process;
            IMAGE_DOS_HEADER dos{};
            DWORD exportRva = 0;
            DWORD exportSize = 0;
            if (process.ReadExact(module.Base, &dos, sizeof(dos)) && dos.e_magic == IMAGE_DOS_SIGNATURE)
            {
                if (process.Is64Bit())
                {
                    IMAGE_NT_HEADERS64 nt{};
                    if (process.ReadExact(module.Base + dos.e_lfanew, &nt, sizeof(nt)) && nt.Signature == IMAGE_NT_SIGNATURE)
                    {
                        exportRva = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT].VirtualAddress;
                        exportSize = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT].Size;
                    }
                }
                else
                {
                    IMAGE_NT_HEADERS32 nt{};
                    if (process.ReadExact(module.Base + dos.e_lfanew, &nt, sizeof(nt)) && nt.Signature == IMAGE_NT_SIGNATURE)
                    {
                        exportRva = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT].VirtualAddress;
                        exportSize = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT].Size;
                    }
                }
            }
            if (exportRva != 0 && exportSize >= sizeof(IMAGE_EXPORT_DIRECTORY) && exportSize < 64 * 1024 * 1024)
            {
                std::vector<std::uint8_t> block(exportSize);
                if (process.Read(module.Base + exportRva, block.data(), block.size()) == block.size())
                {
                    const auto* directory = reinterpret_cast<const IMAGE_EXPORT_DIRECTORY*>(block.data());
                    const auto inBlock = [&](DWORD rva, std::size_t bytes) { return rva >= exportRva && rva - exportRva + bytes <= block.size(); };
                    const bool sane = directory->NumberOfFunctions <= kMaxModuleExports && directory->NumberOfNames <= kMaxModuleExports;
                    std::vector<DWORD> functions(sane ? directory->NumberOfFunctions : 0);
                    std::vector<DWORD> names(sane ? directory->NumberOfNames : 0);
                    std::vector<WORD> ordinals(sane ? directory->NumberOfNames : 0);
                    const bool functionsRead = !functions.empty() && process.ReadExact(module.Base + directory->AddressOfFunctions, functions.data(), functions.size() * 4);
                    const bool namesRead = names.empty() || (process.ReadExact(module.Base + directory->AddressOfNames, names.data(), names.size() * 4) &&
                                                             process.ReadExact(module.Base + directory->AddressOfNameOrdinals, ordinals.data(), ordinals.size() * 2));
                    if (functionsRead && namesRead)
                    {
                        // Every address dbghelp lists for the module, forwarder
                        // strings included: the reach of an export ends at the next.
                        std::vector<std::uint64_t> bounds;
                        std::vector<bool> named(functions.size(), false);
                        const auto add = [&](std::uint64_t address, std::string name)
                            {
                                std::string shown = CheatEngineExportName(name);
                                table->ByAddress.push_back({ address, std::move(name), std::move(shown), 0 });
                            };
                        for (std::size_t i = 0; i < names.size(); ++i)
                        {
                            if (ordinals[i] >= functions.size() || !inBlock(names[i], 1))
                                continue;
                            named[ordinals[i]] = true;
                            const DWORD function = functions[ordinals[i]];
                            if (function == 0)
                                continue;
                            bounds.push_back(module.Base + function);
                            if (inBlock(function, 1))
                                continue;
                            const char* text = reinterpret_cast<const char*>(block.data() + (names[i] - exportRva));
                            const std::size_t limit = block.size() - (names[i] - exportRva);
                            add(module.Base + function, std::string(text, strnlen(text, limit)));
                        }
                        // ∑ An export with only an ordinal is OrdinalN to Cheat
                        // Engine (dbghelp's name, N decimal). Empty slots (RVA 0)
                        // dbghelp puts at the module base; they are no exports.
                        for (std::size_t i = 0; i < functions.size(); ++i)
                        {
                            if (named[i] || functions[i] == 0)
                                continue;
                            bounds.push_back(module.Base + functions[i]);
                            if (!inBlock(functions[i], 1))
                                add(module.Base + functions[i], "Ordinal" + std::to_string(directory->Base + i));
                        }
                        // Stable: names at one address stay in name table order,
                        // so the first is the alphabetically first (_wtoi before _wtol).
                        std::stable_sort(table->ByAddress.begin(), table->ByAddress.end(), [](const ExportSymbol& a, const ExportSymbol& b) { return a.Address < b.Address; });
                        std::sort(bounds.begin(), bounds.end());
                        for (ExportSymbol& symbol : table->ByAddress)
                        {
                            const auto next = std::upper_bound(bounds.begin(), bounds.end(), symbol.Address);
                            symbol.Reach = next == bounds.end() ? 0 : std::min(*next - symbol.Address, kExportReach);
                            table->ByName.emplace(Lower(symbol.Name), symbol.Address);
                        }
                        for (const ExportSymbol& symbol : table->ByAddress)
                        {
                            if (symbol.Shown.empty() || symbol.Shown == symbol.Name)
                                continue;
                            std::string key = Lower(symbol.Shown);
                            if (!table->ByName.contains(key))
                                table->ByShown.emplace(std::move(key), symbol.Address);
                        }
                    }
                }
            }
        }
        std::lock_guard lock(m_exportLock);
        m_exports[module.Base] = table;
        return table;
    }

    std::vector<ExportSymbol> Symbols::ExportsOf(const ModuleInfo& module) const
    {
        return Exports(module)->ByAddress;
    }

    std::uint64_t Symbols::ResolveExport(std::string_view moduleName, std::string_view name) const
    {
        if (!m_process)
            return 0;
        const auto module = m_process->FindModule(moduleName);
        if (!module)
            return 0;
        const auto table = Exports(*module);
        const std::string key = Lower(name);
        if (const auto found = table->ByName.find(key); found != table->ByName.end())
            return found->second;
        // The name Cheat Engine shows (MSVCR100.wtoi) resolves as well.
        const auto shown = table->ByShown.find(key);
        return shown == table->ByShown.end() ? 0 : shown->second;
    }

    const ExportSymbol* Symbols::ExportAtOrBelow(const ExportTable& table, std::uint64_t address)
    {
        auto found = std::upper_bound(table.ByAddress.begin(), table.ByAddress.end(), address,
            [](std::uint64_t value, const ExportSymbol& symbol) { return value < symbol.Address; });
        if (found == table.ByAddress.begin())
            return nullptr;
        --found;
        // Several names at one address: the first one names it (Cheat Engine
        // showed wtoi for _wtoi and _wtol).
        while (found != table.ByAddress.begin() && std::prev(found)->Address == found->Address)
            --found;
        return &*found;
    }

    std::optional<std::uint64_t> Symbols::Resolve(std::string_view name) const
    {
        if (name.size() > 2 && name.front() == '"' && name.back() == '"')
            return ResolveName(name.substr(1, name.size() - 2), {});
        // ∑ A word of hexadecimal digits is a number unless it is registered, as the expression reader has it. In quotes it is a name.
        if (name.size() <= 16 && std::all_of(name.begin(), name.end(), [](char c) { return IsHexDigit(c); }))
            return FindRegistered(name);
        return ResolveName(name, {});
    }

    void Symbols::SetSymbolProvider(SymbolForward forward, SymbolReverse reverse)
    {
        std::lock_guard lock(m_providerLock);
        m_forward = std::move(forward);
        m_reverse = std::move(reverse);
        m_hasProvider = static_cast<bool>(m_forward) || static_cast<bool>(m_reverse);
    }

    std::optional<std::uint64_t> Symbols::ResolveName(std::string_view name, const ExtraResolver& extra) const
    {
        if (name.empty())
            return std::nullopt;
        if (m_lookup)
        {
            if (const auto value = m_lookup(name, true))
                return value;
        }
        if (const auto value = ResolveBuiltin(name, extra))
            return value;
        if (m_hasProvider.load())
        {
            SymbolForward forward;
            {
                std::lock_guard lock(m_providerLock);
                forward = m_forward;
            }
            if (forward)
            {
                if (const auto value = forward(name))
                    return value;
            }
        }
        if (m_lookup)
            return m_lookup(name, false);
        return std::nullopt;
    }

    std::optional<std::uint64_t> Symbols::ResolveBuiltin(std::string_view name, const ExtraResolver& extra) const
    {
        if (const auto registered = FindRegistered(name))
            return registered;
        if (extra)
        {
            if (const auto value = extra(name))
                return value;
        }
        if (!m_process)
            return std::nullopt;
        if (const auto module = m_process->FindModule(name))
            return module->Base;

        for (const char separator : { '!', '.' })
        {
            const std::size_t at = name.rfind(separator);
            if (at == std::string_view::npos || at == 0 || at + 1 >= name.size())
                continue;
            if (const std::uint64_t address = ResolveExport(name.substr(0, at), name.substr(at + 1)))
                return address;
        }

        if (name.find('.') == std::string_view::npos && name.find('!') == std::string_view::npos)
        {
            const std::string key = Lower(name);
            const ModuleList modules = m_process->Modules();
            // Export table names of every module first, so a shown name never
            // takes a word that resolved before.
            for (const bool shown : { false, true })
            {
                for (const ModuleInfo& module : *modules)
                {
                    const auto table = Exports(module);
                    const auto& map = shown ? table->ByShown : table->ByName;
                    if (const auto found = map.find(key); found != map.end())
                        return found->second;
                }
            }
        }
        return std::nullopt;
    }

    std::optional<std::string> Symbols::ExactName(std::uint64_t address) const
    {
        {
            std::lock_guard lock(m_registeredLock);
            if (const UserSymbol* symbol = RegisteredAt(address))
                return symbol->Name;
        }
        if (!m_process)
            return std::nullopt;
        const auto module = m_process->ModuleAt(address);
        if (!module)
            return std::nullopt;
        if (address == module->Base)
            return module->Name;
        const auto table = Exports(*module);
        if (const ExportSymbol* found = ExportAtOrBelow(*table, address); found && found->Address == address)
            return ShownName(*module, *found);
        return std::nullopt;
    }

    std::optional<std::pair<std::uint64_t, std::string>> Symbols::Containing(std::uint64_t address, std::uint64_t reach) const
    {
        std::optional<std::pair<std::uint64_t, std::string>> best;
        const auto consider = [&](std::uint64_t start, const std::string& name)
            {
                // A registered symbol is considered first, so it keeps the name
                // when an export sits at the same address (as in ExactName).
                if (start <= address && address - start < reach && (!best || start > best->first))
                    best = std::make_pair(start, name);
            };
        std::optional<std::pair<std::uint64_t, std::string>> registered;
        {
            std::lock_guard lock(m_registeredLock);
            if (auto below = m_registeredByAddress.upper_bound(address); below != m_registeredByAddress.begin())
            {
                --below;
                if (const UserSymbol* symbol = RegisteredAt(below->first))
                    registered = std::make_pair(symbol->Address, symbol->Name);
            }
        }
        if (registered && !(m_process && m_process->ModuleAt(registered->first)))
            consider(registered->first, registered->second);
        if (!m_process)
            return best;
        const auto module = m_process->ModuleAt(address);
        if (!module)
            return best;
        consider(module->Base, module->Name);
        const auto table = Exports(*module);
        if (const ExportSymbol* found = ExportAtOrBelow(*table, address))
            consider(found->Address, ShownName(*module, *found));
        return best;
    }

    std::optional<std::uint64_t> Symbols::RegisteredIn(std::uint64_t from, std::uint64_t to) const
    {
        std::lock_guard lock(m_registeredLock);
        if (const auto above = m_registeredByAddress.upper_bound(from); above != m_registeredByAddress.end() && above->first < to)
            return above->first;
        return std::nullopt;
    }

    std::optional<std::uint64_t> Symbols::RegisteredBelow(std::uint64_t address, std::uint64_t floor) const
    {
        std::lock_guard lock(m_registeredLock);
        if (auto below = m_registeredByAddress.lower_bound(address); below != m_registeredByAddress.begin())
        {
            --below;
            if (below->first >= floor)
                return below->first;
        }
        return std::nullopt;
    }

    std::optional<std::uint64_t> Symbols::ExportIn(std::uint64_t from, std::uint64_t to) const
    {
        if (!m_process)
            return std::nullopt;
        const auto module = m_process->ModuleAt(from);
        if (!module)
            return std::nullopt;
        const auto table = Exports(*module);
        const auto found = std::upper_bound(table->ByAddress.begin(), table->ByAddress.end(), from,
            [](std::uint64_t value, const ExportSymbol& symbol)
            {
                return value < symbol.Address;
            });
        if (found != table->ByAddress.end() && found->Address < to)
            return found->Address;
        return std::nullopt;
    }

    std::optional<std::uint64_t> Symbols::ExportBelow(std::uint64_t address, std::uint64_t floor) const
    {
        if (!m_process || address == 0)
            return std::nullopt;
        const auto module = m_process->ModuleAt(address - 1);
        if (!module)
            return std::nullopt;
        const auto table = Exports(*module);
        auto found = std::lower_bound(table->ByAddress.begin(), table->ByAddress.end(), address,
            [](const ExportSymbol& symbol, std::uint64_t value)
            {
                return symbol.Address < value;
            });
        if (found == table->ByAddress.begin())
            return std::nullopt;
        --found;
        if (found->Address < floor)
            return std::nullopt;
        return found->Address;
    }

    bool Symbols::LabelOnly(std::uint64_t address) const
    {
        {
            std::lock_guard lock(m_registeredLock);
            if (!RegisteredAt(address))
                return false;
        }
        if (!m_process)
            return true;
        const auto module = m_process->ModuleAt(address);
        if (!module)
            return true;
        const auto table = Exports(*module);
        const auto found = std::lower_bound(table->ByAddress.begin(), table->ByAddress.end(), address,
            [](const ExportSymbol& symbol, std::uint64_t value)
            {
                return symbol.Address < value;
            });
        return found == table->ByAddress.end() || found->Address != address;
    }

    std::string Symbols::ModuleOffset(std::uint64_t address) const
    {
        if (m_process)
        {
            if (const auto module = m_process->ModuleAt(address))
                return "\"" + module->Name + "\"+" + Hex(address - module->Base);
        }
        return Hex(address);
    }

    std::string Symbols::AddressText(std::uint64_t address, AddressStyle style) const
    {
        switch (style)
        {
        case AddressStyle::Name: return Describe(address);
        case AddressStyle::ModuleOffset: return ModuleOffset(address);
        case AddressStyle::Rebased:
            if (const auto shown = Rebased(address))
                return Hex(*shown);
            return Hex(address);
        default: return Hex(address);
        }
    }

    std::optional<std::uint64_t> Symbols::Rebased(std::uint64_t address) const
    {
        if (!m_process || !m_rebases.Any())
            return std::nullopt;
        return m_rebases.Shown(*m_process, address);
    }

    std::optional<RebaseHit> Symbols::FromRebased(std::uint64_t shown) const
    {
        if (!m_process || !m_rebases.Any())
            return std::nullopt;
        return m_rebases.Runtime(*m_process, shown);
    }

    std::string Symbols::Describe(std::uint64_t address) const
    {
        if (auto name = RegisteredName(address))
            return std::move(*name);
        if (!m_process)
            return Hex(address);
        const auto module = m_process->ModuleAt(address);
        std::string nearExport;
        if (module)
        {
            if (address == module->Base)
                return module->Name;
            const auto table = Exports(*module);
            if (const ExportSymbol* found = ExportAtOrBelow(*table, address))
            {
                if (address == found->Address)
                    return ShownName(*module, *found);
                // ∑ Cheat Engine's FindAddress: a symbol names start..start+size,
                // both ends included, and an export's size is the gap to the next
                // one (at most 64 KB; the last export has none).
                // Only the nearest export below: the provider may know the
                // function itself (a PDB name, or an IL2CPP method in
                // GameAssembly.dll next to the il2cpp_* exports).
                if (address - found->Address <= found->Reach)
                    nearExport = ShownName(*module, *found) + "+" + Hex(address - found->Address);
            }
        }
        // No export at the address. Ask the symbol provider: for an in-module
        // address that is the PDB describe or an IL2CPP method; for an address
        // in no module at all it is where JIT-compiled Mono methods get their
        // Namespace.Class:Method name (such code lives outside every module).
        if (m_hasProvider.load())
        {
            SymbolReverse reverse;
            {
                std::lock_guard lock(m_providerLock);
                reverse = m_reverse;
            }
            if (reverse)
            {
                if (const auto name = reverse(address))
                    return *name;
            }
        }
        if (!nearExport.empty())
            return nearExport;
        return module ? module->Name + "+" + Hex(address - module->Base) : Hex(address);
    }

    std::string Symbols::DescribeForAssembly(std::uint64_t address) const
    {
        std::string name = Describe(address);
        const auto module = m_process ? m_process->ModuleAt(address) : std::nullopt;
        if (!module || address == module->Base)
            return name;
        const auto table = Exports(*module);
        const ExportSymbol* found = ExportAtOrBelow(*table, address);
        if (!found || found->Shown.empty() || found->Shown == found->Name)
            return name;
        const std::string offset = address == found->Address ? std::string() : "+" + Hex(address - found->Address);
        const std::string shown = ShownName(*module, *found);
        if (name != shown + offset || ResolveBuiltin(shown, {}) == found->Address)
            return name;
        return StemOf(*module) + "." + found->Name + offset;
    }

    std::string Symbols::DescribeReadBack(std::uint64_t address) const
    {
        const auto leadsBack = [&](std::string_view name)
            {
                const std::size_t plus = name.rfind('+');
                const auto start = Resolve(name.substr(0, plus));
                const auto offset = plus == std::string_view::npos ? std::optional<std::uint64_t>(0) : ParseHex(name.substr(plus + 1));
                return start && offset && *start + *offset == address;
            };
        // ∑ A name of a PDB with no class or module in it, such as exit, can be a label of the script as well.
        const std::string name = DescribeForAssembly(address);
        const bool known = (name.find_first_of(".:!") != std::string::npos || RegisteredName(address)) && leadsBack(name);
        // ∑ The assembler reads neither a name with a < or a space as one word nor a managed one, with its single colon.
        const std::size_t end = std::min(name.size(), name.rfind('+'));
        if (known && std::ranges::all_of(name.substr(0, end), IsNameChar) && ReplaceAll(name, "::", "").find(':') == std::string::npos)
            return name;
        if (const std::string place = ModuleOffset(address); leadsBack(place))
            return place;
        // ∑ Outside every module the address is another one on the next start; in quotes any name is read as one.
        return known ? "\"" + name.substr(0, end) + "\"" + name.substr(end) : Hex(address);
    }

    Evaluation Symbols::Evaluate(std::string_view expression, const ExtraResolver& extra) const
    {
        Parser parser(TrimView(expression), *this, extra, m_process);
        return parser.Run();
    }
}
