#include "UI/StructureWindow.h"
#include "UI/StructExchangeWindow.h"

#include "Core/Text.h"
#include "Generated/IconsFontAwesome5.h"
#include "Layout/Layout.h"
#include "Lua/LuaEngine.h"
#include "Table/CheatTable.h"
#include "Table/ManagedStructures.h"
#include "Table/RttiStructures.h"
#include "Table/Structures.h"
#include "Table/UnrealStructures.h"
#include "Target/Mono.h"
#include "UI/Fonts.h"
#include "UI/Shortcuts.h"
#include "UI/TypePicker.h"
#include "UI/UiScale.h"
#include "UI/Widgets.h"
#include "UI/Workspace.h"

#include "imgui_internal.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string_view>

namespace Manifold::UI
{
    namespace
    {
        Table::StructDefinition* LiveStructure(Engine& engine, const Table::StructDefinition* definition)
        {
            for (const auto& item : engine.Structures().Items)
            {
                if (item.get() == definition)
                    return item.get();
            }
            return nullptr;
        }

        bool Embedded(const Table::StructField& field)
        {
            return field.Type != Scan::ValueType::Pointer && !field.ChildStructure.empty();
        }

        WorkOptions ManagedLookup()
        {
            return { .Title = "Reading the managed class", .Group = "structure", .Cancellable = false, .Quiet = true, .Serial = true };
        }

        WorkOptions UnrealLookup()
        {
            return { .Title = "Reading the Unreal object", .Group = "structure", .Cancellable = false, .Quiet = true, .Serial = true };
        }

        WorkOptions RttiLookup()
        {
            return { .Title = "Reading the C++ class", .Group = "structure", .Cancellable = false, .Quiet = true, .Serial = true };
        }

        Table::UnrealArrayLookup UnrealArrays(Engine& engine, std::shared_ptr<const Target::UnrealRuntime> runtime)
        {
            return [&engine, runtime = std::move(runtime)](std::uint64_t data) -> std::optional<std::pair<Target::UnrealField, std::uint64_t>>
                {
                    const auto array = engine.Unreal().ArrayAt(data, runtime->ProcessHandle().get());
                    if (!array)
                        return std::nullopt;
                    return std::make_pair(array->Field, array->Header);
                };
        }

        bool NativeLookups(Engine& engine)
        {
            return engine.MonoPresent() || engine.Unreal().Names() || engine.Rtti().Dissects() || engine.Lua().HasStructureNameLookups();
        }
    }

    namespace
    {
        // ∑ A pointer lands ChildStructStart bytes into its child structure (Cheat Engine's "Offset into"): the child's
        //   offsets count from the pointer value - the start.
        std::uint64_t ChildBase(const Table::StructField& pointer, std::uint64_t target)
        {
            return target ? target - static_cast<std::uint64_t>(static_cast<std::int64_t>(pointer.ChildStructStart)) : 0;
        }

        std::string FieldKey(const std::string& path, int offset, int twin)
        {
            std::string key = path + "/" + std::to_string(offset);
            if (twin > 0)
                key += "." + std::to_string(twin);
            return key;
        }

        const Scan::ValueType kFieldTypes[] = { Scan::ValueType::Byte, Scan::ValueType::TwoBytes, Scan::ValueType::FourBytes, Scan::ValueType::EightBytes,
            Scan::ValueType::Binary, Scan::ValueType::Float, Scan::ValueType::Double, Scan::ValueType::Pointer, Scan::ValueType::String, Scan::ValueType::ByteArray };

        bool IsWholeNumber(Scan::ValueType type)
        {
            return type == Scan::ValueType::Byte || type == Scan::ValueType::TwoBytes || type == Scan::ValueType::FourBytes ||
                   type == Scan::ValueType::EightBytes || type == Scan::ValueType::Binary;
        }

        bool ShowsBits(const Table::StructField& field)
        {
            return field.CustomType.empty() && (field.Type == Scan::ValueType::Binary || (field.Display == Table::FieldDisplay::Binary && IsWholeNumber(field.Type)));
        }

        int BitCount(const Table::StructField& field)
        {
            return field.Type == Scan::ValueType::Binary ? std::clamp(field.BitLength, 1, 64) : std::clamp(field.Size, 1, 8) * 8;
        }

        std::uint64_t BitMask(int bits)
        {
            return bits >= 64 ? ~0ull : (1ull << bits) - 1;
        }

        std::uint64_t RawValue(std::span<const std::uint8_t> bytes)
        {
            std::uint64_t value = 0;
            std::memcpy(&value, bytes.data(), std::min<std::size_t>(8, bytes.size()));
            return value;
        }

        std::uint64_t FieldBits(const Table::StructField& field, std::span<const std::uint8_t> bytes)
        {
            const std::uint64_t raw = RawValue(bytes);
            if (field.Type == Scan::ValueType::Binary)
                return (raw >> std::clamp(field.BitStart, 0, 63)) & BitMask(BitCount(field));
            return raw & BitMask(BitCount(field));
        }

        std::string BitText(std::uint64_t value, int bits)
        {
            std::string text;
            for (int bit = bits - 1; bit >= 0; --bit)
            {
                text += ((value >> bit) & 1) ? '1' : '0';
                if (bit > 0 && bit % 4 == 0)
                    text += ' ';
            }
            return text;
        }

        std::string BitsValueText(const Table::StructField& field, std::uint64_t value)
        {
            const int bits = BitCount(field);
            switch (field.Display)
            {
            case Table::FieldDisplay::Binary: return BitText(value, bits);
            case Table::FieldDisplay::Hex: return Hex(value);
            case Table::FieldDisplay::Signed:
                if (bits < 64 && ((value >> (bits - 1)) & 1))
                    return std::to_string(static_cast<std::int64_t>(value | ~BitMask(bits)));
                return std::to_string(static_cast<std::int64_t>(value));
            default: return std::to_string(value);
            }
        }

        std::optional<std::uint64_t> ParseBitsValue(const Table::StructField& field, std::string_view text)
        {
            std::string clean;
            for (char c : text)
            {
                if (c != ' ' && c != '_' && c != '\'')
                    clean += c;
            }
            if (clean.empty())
                return std::nullopt;
            std::optional<std::uint64_t> value;
            if (field.Display == Table::FieldDisplay::Binary)
            {
                std::string_view digits = clean;
                if (digits.size() > 2 && digits[0] == '0' && (digits[1] == 'b' || digits[1] == 'B'))
                    digits.remove_prefix(2);
                if (digits.empty() || digits.size() > 64 || digits.find_first_not_of("01") != std::string_view::npos)
                    return std::nullopt;
                std::uint64_t bits = 0;
                for (char c : digits)
                    bits = (bits << 1) | static_cast<std::uint64_t>(c - '0');
                value = bits;
            }
            else if (field.Display == Table::FieldDisplay::Hex)
                value = ParseHex(clean);
            else if (const auto number = ParseDecimal(clean))
                value = static_cast<std::uint64_t>(*number);
            if (!value)
                return std::nullopt;
            return *value & BitMask(BitCount(field));
        }

        std::string TypeLabel(const Table::StructField& field)
        {
            if (!field.CustomType.empty())
                return field.CustomType;
            if (Embedded(field))
            {
                const std::size_t dot = field.ChildStructure.rfind('.');
                return dot == std::string::npos ? field.ChildStructure : field.ChildStructure.substr(dot + 1);
            }
            if (field.Type == Scan::ValueType::String)
                return "String[" + std::to_string(field.Size) + "]";
            if (field.Type == Scan::ValueType::ByteArray)
                return "AOB[" + std::to_string(field.Size) + "]";
            if (field.Type == Scan::ValueType::Binary)
                return field.BitLength <= 1 ? "Bit " + std::to_string(field.BitStart) : "Bits " + std::to_string(field.BitStart) + "-" + std::to_string(field.BitStart + field.BitLength - 1);
            if (field.Type == Scan::ValueType::Pointer && field.ChildStructStart != 0 && !field.ChildStructure.empty())
                return std::string(Scan::TypeName(field.Type)) + " to " + field.ChildStructure + "+" + Hex(static_cast<std::uint32_t>(field.ChildStructStart));
            return Scan::TypeName(field.Type);
        }

        constexpr std::int64_t kMaxSnapshotBytes = 0x10000;
        constexpr int kMaxArrayElements = 1024;
        constexpr int kMaxDepth = 12;

        int SizeOf(Scan::ValueType type, int pointerSize, int current)
        {
            switch (type)
            {
            case Scan::ValueType::Byte: return 1;
            case Scan::ValueType::TwoBytes: return 2;
            case Scan::ValueType::FourBytes:
            case Scan::ValueType::Float: return 4;
            case Scan::ValueType::EightBytes:
            case Scan::ValueType::Double: return 8;
            case Scan::ValueType::Pointer: return pointerSize;
            case Scan::ValueType::Binary: return 1;
            default: return std::max(1, current);
            }
        }

        // ∑ A pointer field is as wide as the target's pointers, whatever its stored size: .NET structures
        //   made before the fix had 8-byte pointers in 32-bit games (Terraria), and Cheat Engine tables
        //   can carry them too. Two neighbouring references showed as one value.
        int FieldWidth(const Table::StructField& field, int pointerSize)
        {
            return field.Type == Scan::ValueType::Pointer ? pointerSize : std::max(1, field.Size);
        }

        Scan::ValueFormat FieldFormat(const Table::StructField& field, int pointerSize)
        {
            Scan::ValueFormat format;
            format.Hex = field.Display == Table::FieldDisplay::Hex;
            format.Signed = field.Display == Table::FieldDisplay::Signed;
            format.Unicode = field.Unicode;
            format.Length = field.Size;
            format.BitStart = field.BitStart;
            format.BitLength = field.BitLength;
            format.PointerSize = pointerSize;
            return format;
        }

        // The field itself, not every one at its offset: bit fields of one byte share it.
        void EraseField(Table::StructDefinition& definition, const Table::StructField& field)
        {
            if (const auto at = std::find(definition.Fields.begin(), definition.Fields.end(), field); at != definition.Fields.end())
                definition.Fields.erase(at);
        }

        std::uint64_t FieldAddress(std::uint64_t base, int offset)
        {
            return base ? base + static_cast<std::uint64_t>(static_cast<std::int64_t>(offset)) : 0;
        }

        Table::MemoryRecord& AddFieldRecord(Engine& engine, const Table::StructField& field, std::string address, Table::MemoryRecord* parent, int depth, bool namedOnly = false)
        {
            return Table::AddFieldRecords(engine.Table(), engine.Structures(), field, std::move(address), parent, depth, kMaxDepth, namedOnly);
        }
    }

    StructureWindow::StructureWindow(Workspace& workspace, int number) : m_workspace(workspace), m_engine(workspace.Core()), m_number(number)
    {
        m_title = NextWindowTitle(ICON_FA_SITEMAP "  Structure Dissect", number);
        m_windowId = m_title.substr(m_title.find("###"));
        m_columns.push_back({});
    }

    template <typename Change>
    bool StructureWindow::EditFields(Table::StructDefinition& definition, const char* label, Change&& change, std::string merge, std::uint64_t group)
    {
        std::vector<Table::StructField> before = definition.Fields;
        change();
        if (definition.Fields == before)
            return false;
        m_history.Record(definition.Name, std::move(before), definition.Fields, label, std::move(merge), group);
        m_engine.Table().Touch();
        return true;
    }

    void StructureWindow::Show(std::uint64_t address, const std::string& structure)
    {
        m_open = true;
        RequestWindowRaise(m_title.c_str());
        if (!structure.empty() && m_engine.Structures().Find(structure))
        {
            m_structure = structure;
            m_expanded.clear();
        }
        if (address)
        {
            m_columns.front().Address.Text = m_engine.Symbols().ModuleOffset(address);
            if (!Current())
            {
                m_newOpen = true;
                PrepareNew(address);
            }
        }
    }

    void StructureWindow::LookupName(std::uint64_t address, bool containing, std::function<void(std::optional<Lua::StructureLookup>)> done)
    {
        const std::weak_ptr<int> alive = m_alive;
        Engine& engine = m_engine;
        auto scripts = [&engine, alive, address, done]()
            {
                if (alive.expired())
                    return;
                if (!engine.Lua().HasStructureNameLookups())
                {
                    done(std::nullopt);
                    return;
                }
                engine.Lua().LookupStructureNameLater(address, [alive, done](std::optional<Lua::StructureLookup> found)
                    {
                        if (!alive.expired())
                            done(std::move(found));
                    });
            };
        auto rtti = [&engine, alive, address, scripts, done]()
            {
                if (alive.expired())
                    return;
                const auto runtime = engine.Rtti().Dissects() ? engine.Rtti().Runtime() : nullptr;
                if (!runtime)
                {
                    scripts();
                    return;
                }
                engine.Work().Start(RttiLookup(), [&engine, runtime, alive, address, scripts, done](WorkProgress&) -> BackgroundWork::Finish
                    {
                        const auto name = Table::RttiStructureName(*runtime, address);
                        return [&engine, alive, address, name, scripts, done]()
                            {
                                if (alive.expired())
                                    return;
                                if (!name || (name->Object && engine.Rtti().OthersClaim(address)))
                                    scripts();
                                else
                                    done(Lua::StructureLookup{ name->Name, name->Start });
                            };
                    });
            };
        auto managed = [&engine, alive, address, containing, scripts = rtti, done]()
            {
                if (alive.expired())
                    return;
                if (!engine.MonoPresent())
                {
                    scripts();
                    return;
                }
                engine.Work().Start(ManagedLookup(), [&engine, alive, address, containing, scripts, done](WorkProgress&) -> BackgroundWork::Finish
                    {
                        std::optional<Lua::StructureLookup> found;
                        if (containing)
                        {
                            if (const auto instance = engine.Mono().ClassAt(address))
                            {
                                const auto array = engine.Mono().ArrayAt(instance->Base);
                                found = Lua::StructureLookup{ array ? Table::ManagedArrayName(*array) : instance->Name, instance->Base };
                            }
                        }
                        else if (const auto name = engine.Mono().ClassNameAt(address))
                        {
                            const auto array = engine.Mono().ArrayAt(address);
                            found = Lua::StructureLookup{ array ? Table::ManagedArrayName(*array) : *name, address };
                        }
                        return [alive, found, scripts, done]()
                            {
                                if (alive.expired())
                                    return;
                                if (found)
                                    done(found);
                                else
                                    scripts();
                            };
                        });
            };
        if (!engine.Unreal().Names())
        {
            managed();
            return;
        }
        const auto runtime = engine.Unreal().Runtime();
        engine.Work().Start(UnrealLookup(), [&engine, runtime, alive, address, containing, managed, done](WorkProgress&) -> BackgroundWork::Finish
            {
                std::optional<Lua::StructureLookup> found;
                if (const auto name = Table::UnrealStructureName(*runtime, address, containing, UnrealArrays(engine, runtime)))
                    found = Lua::StructureLookup{ name->first, name->second };
                return [alive, found, managed, done]()
                    {
                        if (alive.expired())
                            return;
                        if (found)
                            done(found);
                        else
                            managed();
                    };
            });
    }

    void StructureWindow::PrepareNew(std::uint64_t address)
    {
        m_newFrom = address;
        m_newStart = address;
        m_newName = address ? "Structure at " + Hex(address) : "Structure";
        m_suggestedName = m_newName;
        m_lookupRunning = false;
        const std::uint64_t serial = ++m_lookupSerial;
        if (!address || !m_engine.HasProcess() || !NativeLookups(m_engine))
            return;
        m_lookupRunning = true;
        LookupName(address, true, [this, serial](std::optional<Lua::StructureLookup> found)
            {
                if (serial != m_lookupSerial)
                    return;
                m_lookupRunning = false;
                if (!found || found->Name.empty())
                    return;
                if (m_newName == m_suggestedName)
                {
                    m_newName = found->Name;
                    m_suggestedName = m_newName;
                }
                m_newStart = found->Address ? found->Address : m_newFrom;
            });
    }

    void StructureWindow::ExpandPointer(Table::StructDefinition& parent, Table::StructField& field, std::uint64_t target, const std::string& path)
    {
        const bool lookups = target && m_engine.HasProcess() && NativeLookups(m_engine);
        if (!lookups)
        {
            field.ChildStructure = Guess(parent.Name + "." + field.Name, ChildBase(field, target), 256).Name;
            return;
        }
        m_childLookups.insert(path);
        const std::string parentName = parent.Name;
        const std::string fieldName = field.Name;
        const int offset = field.Offset;
        const std::uint64_t base = ChildBase(field, target);
        LookupName(target, false, [this, parentName, fieldName, offset, target, base, path, table = m_engine.Table().Identity()](std::optional<Lua::StructureLookup> found)
            {
                m_childLookups.erase(path);
                if (m_engine.Table().Identity() != table)
                    return;
                Table::StructureStore& store = m_engine.Structures();
                Table::StructDefinition* owner = store.Find(parentName);
                if (!owner)
                    return;
                const auto slot = std::find_if(owner->Fields.begin(), owner->Fields.end(), [&](const Table::StructField& item) { return item.Offset == offset && item.Name == fieldName; });
                if (slot == owner->Fields.end() || (!slot->ChildStructure.empty() && store.Find(slot->ChildStructure)))
                    return;
                const std::size_t index = static_cast<std::size_t>(slot - owner->Fields.begin());
                std::string child;
                if (found && !found->Name.empty() && found->Address == target)
                {
                    // ∑ The class starts at the pointer value, so the pointer lands at its start: Cheat Engine sets
                    //   ChildStructStart to the address - the class's start for a class it finds.
                    owner->Fields[index].ChildStructStart = 0;
                    if (const Table::StructDefinition* existing = store.Find(found->Name))
                        child = existing->Name;
                    else
                        child = Guess(found->Name, target, 256).Name;
                }
                else
                {
                    child = Guess(parentName + "." + fieldName, base, 256).Name;
                }
                owner->Fields[index].ChildStructure = child;
                ++store.Generation;
                m_engine.Table().Touch();
            });
    }

    std::string StructureWindow::FieldText(const Table::StructField& field, std::span<const std::uint8_t> bytes, std::uint64_t address, int pointerSize)
    {
        if (!field.CustomType.empty())
        {
            std::string text;
            const Lua::CustomType* custom = m_engine.Lua().FindCustomType(field.CustomType);
            if (custom && m_engine.Lua().CustomToText(*custom, bytes, address, text))
                return text;
            return "??";
        }
        if (ShowsBits(field))
            return BitsValueText(field, FieldBits(field, bytes));
        return Scan::FormatValue(field.Type, bytes, FieldFormat(field, pointerSize));
    }

    Status StructureWindow::WriteBits(const Table::StructField& field, std::uint64_t address, const std::string& text)
    {
        const auto value = ParseBitsValue(field, text);
        if (!value)
            return Status::Fail(ErrorCode::ScanBadValue, text);
        std::vector<std::uint8_t> bytes(static_cast<std::size_t>(std::clamp(field.Size, 1, 8)));
        if (!m_engine.Process()->ReadExact(address, bytes.data(), bytes.size()))
            return Status::Fail(ErrorCode::ReadFailed, Hex(address));
        std::uint64_t whole = RawValue(bytes);
        if (field.Type == Scan::ValueType::Binary)
        {
            const int start = std::clamp(field.BitStart, 0, 63);
            const std::uint64_t mask = BitMask(BitCount(field)) << start;
            whole = (whole & ~mask) | ((*value << start) & mask);
        }
        else
        {
            whole = *value;
        }
        std::memcpy(bytes.data(), &whole, bytes.size());
        m_workspace.WriteMemory({ { address, bytes } });
        return Status::Success();
    }

    void StructureWindow::WritePointer(std::uint64_t address, const std::vector<std::uint8_t>& bytes)
    {
        std::uint64_t target = 0;
        std::memcpy(&target, bytes.data(), std::min(bytes.size(), sizeof(target)));
        std::uint8_t probe = 0;
        if (m_engine.Process()->ReadExact(target, &probe, sizeof(probe)))
        {
            m_workspace.WriteMemory({ { address, bytes } });
            return;
        }
        m_workspace.Confirm("Write Pointer", "There is no memory that can be read at " + Hex(target) + ". The game may crash when it uses this pointer.\n\nWrite it anyway?",
            [&workspace = m_workspace, address, bytes, generation = m_engine.ProcessGeneration()]()
            {
                if (workspace.Core().HasProcess() && workspace.Core().ProcessGeneration() == generation)
                    workspace.WriteMemory({ { address, bytes } });
            }, "Write");
    }

    Table::StructDefinition* StructureWindow::Current()
    {
        return m_structure.empty() ? nullptr : m_engine.Structures().Find(m_structure);
    }

    Table::StructDefinition& StructureWindow::Guess(const std::string& name, std::uint64_t address, int size)
    {
        Table::StructureStore& store = m_engine.Structures();
        std::string unique = name;
        for (int suffix = 2; store.Find(unique); ++suffix)
            unique = name + " " + std::to_string(suffix);
        Table::StructDefinition& definition = store.Add(unique);
        m_engine.Table().Touch();
        if (!m_engine.HasProcess())
            return definition;
        const bool mono = address && m_engine.MonoPresent();
        if (mono || (address && (m_engine.Unreal().Dissects() || m_engine.Rtti().Dissects() || m_engine.Lua().HasDissectOverrides())))
        {
            Fill(&definition, address, size, mono);
            return definition;
        }
        definition.Fields.clear();
        Table::GuessFields(*m_engine.Process(), definition, address, 0, size);
        ++store.Generation;
        return definition;
    }

    void StructureWindow::Fill(Table::StructDefinition* definition, std::uint64_t address, int size, bool mono)
    {
        m_filling.insert(definition);
        const std::weak_ptr<int> alive = m_alive;
        Engine& engine = m_engine;
        auto finish = [this, &engine, alive, definition, address, size, mono](bool handled, bool native)
            {
                if (!alive.expired())
                    m_filling.erase(definition);
                Table::StructDefinition* live = LiveStructure(engine, definition);
                if (!live)
                    return;
                if (handled)
                {
                    live->Sort();
                    if (!mono && !native && engine.HasProcess() && live->Size() < size)
                        Table::GuessFields(*engine.Process(), *live, address, live->Size(), size - live->Size());
                }
                else if (engine.HasProcess())
                {
                    live->Fields.clear();
                    Table::GuessFields(*engine.Process(), *live, address, 0, size);
                }
                ++engine.Structures().Generation;
                engine.Table().Touch();
            };
        auto scripts = [&engine, definition, address, finish]()
            {
                if (!LiveStructure(engine, definition) || !engine.Lua().HasDissectOverrides())
                {
                    finish(false, false);
                    return;
                }
                engine.Lua().DissectStructureLater(definition, address, [finish](bool handled) { finish(handled, false); });
            };
        auto rtti = [this, &engine, alive, definition, address, size, scripts, finish]()
            {
                const auto runtime = engine.Rtti().Dissects() ? engine.Rtti().Runtime() : nullptr;
                if (!runtime || !LiveStructure(engine, definition))
                {
                    scripts();
                    return;
                }
                const std::uint64_t generation = engine.ProcessGeneration();
                std::set<std::string> existing = Table::StructureNames(engine.Structures());
                engine.Work().Start(RttiLookup(), [this, &engine, runtime, alive, generation, definition, address, size, existing = std::move(existing), scripts, finish](WorkProgress&) -> BackgroundWork::Finish
                    {
                        auto fill = std::make_shared<Table::RttiFill>(Table::FillFromRtti(*runtime, address, size, existing));
                        return [this, &engine, alive, generation, definition, address, fill, scripts, finish]()
                            {
                                if (generation != engine.ProcessGeneration())
                                {
                                    if (!alive.expired())
                                        m_filling.erase(definition);
                                    return;
                                }
                                if (!fill->Handled || (fill->Object && engine.Rtti().OthersClaim(address)))
                                {
                                    scripts();
                                    return;
                                }
                                Table::StructDefinition* live = LiveStructure(engine, definition);
                                if (!live)
                                {
                                    finish(false, true);
                                    return;
                                }
                                Table::ApplyRttiFill(engine.Structures(), *live, std::move(*fill));
                                finish(true, true);
                            };
                    });
            };
        if (!mono && engine.Unreal().Dissects())
        {
            const auto runtime = engine.Unreal().Runtime();
            const bool customTypes = engine.Unreal().Config().Types;
            const std::uint64_t generation = engine.ProcessGeneration();
            // Load More asks for the same address again with a higher limit; any other fill starts at the default.
            int limit = Table::kUnrealFieldLimit;
            if (const auto more = m_moreFields.find(definition); more != m_moreFields.end() && more->second.Address == address)
                limit = std::max(limit, more->second.Limit);
            engine.Work().Start(UnrealLookup(), [this, &engine, runtime, alive, generation, definition, address, customTypes, limit, scripts = rtti, finish](WorkProgress&) -> BackgroundWork::Finish
                {
                    Table::UnrealFill fill = Table::FillFromUnreal(*runtime, address, UnrealArrays(engine, runtime), customTypes, limit);
                    return [this, &engine, alive, generation, definition, address, limit, fill = std::move(fill), scripts, finish]()
                        {
                            if (generation != engine.ProcessGeneration())
                            {
                                if (!alive.expired())
                                    m_filling.erase(definition);
                                return;
                            }
                            if (!fill.Handled)
                            {
                                scripts();
                                return;
                            }
                            Table::StructDefinition* live = LiveStructure(engine, definition);
                            if (!live)
                            {
                                finish(false, true);
                                return;
                            }
                            live->Fields = fill.Fields;
                            std::vector<std::string> cut;
                            if (!alive.expired())
                            {
                                if (const auto before = m_moreFields.find(definition); before != m_moreFields.end() && before->second.Address == address)
                                    cut = before->second.CutStructs;
                            }
                            Table::AddUnrealStructures(engine.Structures(), fill, live->Name, cut);
                            if (!alive.expired())
                                m_moreFields[definition] = { address, limit, fill.Truncated, fill.Incomplete, fill.Fields.size(), fill.CutStructs };
                            std::vector<std::pair<std::uint64_t, UnrealArray>> arrays;
                            for (const Table::UnrealArrayRef& array : fill.Arrays)
                                arrays.push_back({ array.Data, UnrealArray{ array.Field, array.Header } });
                            engine.Unreal().RememberArrays(arrays);
                            finish(true, true);
                        };
                });
            return;
        }
        m_moreFields.erase(definition);
        if (!mono)
        {
            rtti();
            return;
        }
        const int pointerSize = engine.HasProcess() ? engine.Process()->PointerSize() : 8;
        engine.Work().Start(ManagedLookup(), [&engine, definition, address, pointerSize, scripts = rtti, finish](WorkProgress&) -> BackgroundWork::Finish
            {
                // By the object's own class, not by its name: a generic
                // instance shares its name with the open definition, which
                // has no field offsets.
                std::vector<Target::MonoField> fields;
                Table::ManagedLayouts nested;
                if (const auto array = engine.Mono().ArrayAt(address))
                    fields = Table::ManagedArrayFields(*array, pointerSize, kMaxArrayElements);
                else
                    fields = engine.Mono().InstanceFieldsAt(address);
                Table::CollectManagedLayouts(engine.Mono(), fields, nested);
                return [&engine, definition, fields, nested, pointerSize, scripts, finish]()
                    {
                        if (fields.empty())
                        {
                            scripts();
                            return;
                        }
                        Table::StructDefinition* live = LiveStructure(engine, definition);
                        if (!live)
                        {
                            finish(false, false);
                            return;
                        }
                        Table::FillFromManaged(*live, fields, 0, nested, pointerSize);
                        Table::AddManagedLayouts(engine.Structures(), nested, 2 * pointerSize, live->Name, pointerSize);
                        finish(true, false);
                    };
            });
    }

    void StructureWindow::Draw()
    {
        if (!m_open)
            return;
        if (!m_placed)
        {
            const std::uint32_t dock = m_engine.Options().StructureTabs ? m_workspace.StructureDock(*this) : 0;
            if (dock)
                ImGui::SetNextWindowDockID(dock, ImGuiCond_Always);
            else
                m_placed = true;
        }
        const bool visible = BeginToolWindow(m_title.c_str(), &m_open, ImVec2(820.0f, 640.0f), ImGuiWindowFlags_MenuBar, ImVec2(680.0f, 320.0f));
        if (!m_placed)
        {
            const ImGuiWindow* self = ImGui::FindWindowByName(m_windowId.c_str());
            m_placed = (self && self->DockId != 0) || ++m_dockTries >= 30;
        }
        if (!visible)
        {
            EndToolWindow();
            return;
        }
        if (const std::uint64_t table = m_engine.Table().Identity(); m_historyTable != table)
        {
            m_history.Clear();
            m_historyTable = table;
        }
        MenuBar();
        if (!m_deferred.empty())
        {
            std::vector<std::function<void()>> deferred;
            deferred.swap(m_deferred);
            for (const auto& edit : deferred)
                edit();
        }
        if (!m_pendingStructure.empty())
        {
            if (Table::StructDefinition* target = m_engine.Structures().Find(m_pendingStructure))
            {
                if (m_pendingInsert)
                {
                    EditFields(*target, "Insert Field", [&]()
                        {
                            Table::StructField added;
                            added.Offset = m_pendingOffset;
                            added.Name = "Field " + Hex(static_cast<std::uint64_t>(added.Offset), 4);
                            target->Fields.push_back(added);
                            target->Sort();
                        });
                }
                else
                {
                    EditFields(*target, "Delete Field", [&]() { EraseField(*target, m_pendingField); });
                }
            }
            m_pendingStructure.clear();
        }
        if (!m_pendingDeletes.empty())
        {
            const std::uint64_t group = ++m_editGroup;
            for (const PendingDelete& pending : m_pendingDeletes)
            {
                if (Table::StructDefinition* target = m_engine.Structures().Find(pending.Structure))
                {
                    EditFields(*target, "Delete Fields", [&]() { EraseField(*target, pending.Field); }, {}, group);
                }
            }
            m_pendingDeletes.clear();
        }
        Toolbar();
        ImGui::SetNextItemWidth(-FLT_MIN);
        InputTextWithHint("##fieldfilter", ICON_FA_FILTER "  Filter the fields: name, offset (+1A0), type, value or an address inside a field", m_filter);
        Table::StructDefinition* definition = Current();
        if (m_structure != m_selectionStructure)
        {
            m_selected.clear();
            m_selectAnchor.clear();
            m_selectionStructure = m_structure;
        }
        std::vector<std::uint64_t> bases;
        for (Column& column : m_columns)
        {
            const std::optional<std::uint64_t>& value = Resolve(m_engine, column.Address);
            column.Valid = value.has_value();
            column.Value = value.value_or(0);
        }
        for (const Column& column : m_columns)
            bases.push_back(column.Valid ? column.Value : 0);

        m_rows.clear();
        m_blocks.clear();
        m_snapshots.clear();
        if (!definition)
        {
            Muted("Pick a structure above, or let one be guessed from the memory at the address.");
        }
        else
        {
            BuildRows(*definition, std::move(bases), "", 0);
            const int pointerSize = m_engine.HasProcess() ? m_engine.Process()->PointerSize() : 8;
            const std::size_t total = m_rows.size();
            if (m_gotoTarget)
            {
                const std::uint64_t target = *m_gotoTarget;
                m_gotoTarget.reset();
                const int found = RowAt(target);
                if (found >= 0)
                {
                    m_filter.clear();
                    const std::string key = RowKey(m_rows[static_cast<std::size_t>(found)]);
                    m_selected = { key };
                    m_selectAnchor = key;
                    m_rangeAnchor = key;
                    m_scrollToRow = found;
                    m_gotoClose = true;
                }
                else
                {
                    m_gotoError = Hex(target) + " is in none of the shown fields. Expand the pointers that lead there first.";
                }
            }
            std::string addressNote;
            if (const std::string needle = Lower(Trim(m_filter)); !needle.empty())
            {
                // An address keeps the field that holds it, beside the fields
                // whose value shows it, and selects that field once.
                std::string holder;
                if (const std::optional<std::uint64_t> address = Table::FilterAddress(needle))
                {
                    const int found = RowAt(*address);
                    if (found >= 0)
                    {
                        holder = RowKey(m_rows[static_cast<std::size_t>(found)]);
                        addressNote = FieldPlace(found, *address);
                        if (m_selectedFilter != m_filter)
                        {
                            m_selected = { holder };
                            m_selectAnchor = holder;
                            m_rangeAnchor = holder;
                        }
                    }
                    else
                    {
                        addressNote = Hex(*address) + " is in none of the shown fields";
                    }
                }
                std::string offsetNeedle = needle;
                if (!offsetNeedle.empty() && offsetNeedle.front() == '+')
                    offsetNeedle.erase(0, 1);
                if (offsetNeedle.rfind("0x", 0) == 0)
                    offsetNeedle.erase(0, 2);
                const bool hexNeedle = !offsetNeedle.empty() && std::all_of(offsetNeedle.begin(), offsetNeedle.end(), [](char c) { return std::isxdigit(static_cast<unsigned char>(c)) != 0; });
                std::erase_if(m_rows, [&](const Row& row)
                    {
                        const Table::StructField& field = row.Definition->Fields[static_cast<std::size_t>(row.Field)];
                        if (!holder.empty() && RowKey(row) == holder)
                            return false;
                        if (Lower(field.Name).find(needle) != std::string::npos || Lower(TypeLabel(field)).find(needle) != std::string::npos)
                            return false;
                        if (hexNeedle && Lower(Hex(static_cast<std::uint64_t>(field.Offset))).find(offsetNeedle) != std::string::npos)
                            return false;
                        const Block& block = m_blocks[static_cast<std::size_t>(row.Block)];
                        const std::uint64_t base = block.Bases.empty() ? 0 : block.Bases.front();
                        if (!base || !m_engine.HasProcess() || Embedded(field))
                            return true;
                        std::vector<std::uint8_t> bytes(static_cast<std::size_t>(std::clamp(field.Size, 1, 256)));
                        const std::uint64_t address = FieldAddress(base, field.Offset);
                        if (!m_engine.Process()->ReadExact(address, bytes.data(), bytes.size()))
                            return true;
                        return Lower(FieldText(field, bytes, address, pointerSize)).find(needle) == std::string::npos;
                    });
            }
            m_selectedFilter = m_filter;
            if (!m_scrollToKey.empty())
            {
                for (std::size_t i = 0; i < m_rows.size(); ++i)
                {
                    if (RowKey(m_rows[i]) == m_scrollToKey)
                    {
                        m_scrollToRow = static_cast<int>(i);
                        break;
                    }
                }
                m_scrollToKey.clear();
            }
            if (m_rowCommand)
            {
                const Command command = *m_rowCommand;
                m_rowCommand.reset();
                RowCommand(command);
            }
            if (!m_filter.empty())
                Muted(std::to_string(m_rows.size()) + " of " + std::to_string(total) + " fields match" + (addressNote.empty() ? std::string() : "  \xC2\xB7  " + addressNote));
            const int columns = 4 + static_cast<int>(m_columns.size());
            const ImGuiTableFlags flags = ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingStretchProp;
            const float footer = ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.y;
            if (ImGui::BeginTable("##fields", columns, flags, ImVec2(0.0f, -footer)))
            {
                ImGui::TableSetupScrollFreeze(0, 1);
                ImGui::TableSetupColumn("Offset", ImGuiTableColumnFlags_WidthStretch, 0.9f);
                // Always set up, so the column numbers stay the same while it is hidden.
                ImGui::TableSetupColumn("Address", ImGuiTableColumnFlags_WidthStretch | (m_showAddress ? 0 : ImGuiTableColumnFlags_Disabled), 1.1f);
                ImGui::TableSetupColumn("Description", ImGuiTableColumnFlags_WidthStretch, 1.6f);
                ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthStretch, 0.8f);
                for (std::size_t i = 0; i < m_columns.size(); ++i)
                    ImGui::TableSetupColumn(("Value " + std::to_string(i + 1)).c_str(), ImGuiTableColumnFlags_WidthStretch, 1.4f);
                ImGui::TableHeadersRow();
                KeyboardNavigation();
                ImGuiListClipper clipper;
                clipper.Begin(static_cast<int>(m_rows.size()));
                if (const int editRow = FindEditRow(); editRow >= 0)
                    clipper.IncludeItemByIndex(editRow);
                if (m_scrollToRow >= static_cast<int>(m_rows.size()))
                    m_scrollToRow = -1;
                if (m_scrollToRow >= 0)
                    clipper.IncludeItemByIndex(m_scrollToRow);
                while (clipper.Step())
                {
                    ReadVisible(clipper.DisplayStart, clipper.DisplayEnd);
                    for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
                        DrawRow(i, pointerSize);
                }
                if (m_filter.empty())
                    LoadMoreRow(*definition);
                FieldShortcuts(pointerSize);
                ImGui::EndTable();
            }
            Footer();
        }
        // Ctrl+V and Ctrl+Z in a text field are the text field's.
        const bool typing = ImGui::GetIO().WantTextInput || !m_editPath.empty();
        for (const CommandInfo& info : AllCommands())
        {
            const bool edit = info.Id == Command::PasteFields || info.Id == Command::PasteFieldsInPlace || info.Id == Command::UndoStructureEdit || info.Id == Command::RedoStructureEdit;
            if (info.Scope == CommandScope::Structure && IsWindowCommand(info.Id) && Pressed(info.Id) && !(edit && typing))
                RunCommand(info.Id);
        }

        if (m_newOpen)
        {
            ImGui::OpenPopup("##newstructure");
            m_newOpen = false;
        }
        if (ImGui::BeginPopup("##newstructure"))
        {
            ImGui::TextUnformatted("Guess a new structure from the first address");
            const bool moved = m_newStart && m_newStart != m_newFrom && !m_columns.empty() && m_columns.front().Valid && m_columns.front().Value == m_newFrom;
            if (moved)
                Muted("Starts at " + Hex(m_newStart) + ", where the structure that contains " + Hex(m_newFrom) + " begins");
            ImGui::SetNextItemWidth(Px(280.0f));
            InputText("##name", m_newName);
            if (m_lookupRunning)
            {
                ImGui::SameLine(0.0f, Px(8.0f));
                Spinner(ImGui::GetTextLineHeight(), ManifoldTheme::Accent);
                ImGui::SameLine(0.0f, Px(6.0f));
                Muted("Looking up the name");
            }
            ImGui::SetNextItemWidth(Px(120.0f));
            ImGui::InputInt("Size (bytes)", &m_guessSize, 64, 1024);
            m_guessSize = std::clamp(m_guessSize, 8, 0x100000);
            if (AccentButton("Create", Px(100.0f, 0.0f)))
            {
                if (moved)
                {
                    m_columns.front().Address.Text = m_engine.Symbols().ModuleOffset(m_newStart);
                    m_columns.front().Value = m_newStart;
                }
                if (!m_columns.empty() && m_columns.front().Valid)
                {
                    Table::StructDefinition& created = Guess(m_newName.empty() ? "Structure" : m_newName, m_columns.front().Value, m_guessSize);
                    m_structure = created.Name;
                    m_expanded.clear();
                }
                else
                {
                    m_workspace.Report(Status::Fail(ErrorCode::ExprSyntax, m_columns.empty() ? "" : m_columns.front().Address.Text));
                }
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
        GotoPopup();
        OffsetPopup();
        if (m_renameOpen)
        {
            ImGui::OpenPopup("##renamestructure");
            m_renameOpen = false;
            m_renameTable = m_engine.Table().Identity();
        }
        if (ImGui::BeginPopup("##renamestructure"))
        {
            ImGui::SetNextItemWidth(Px(260.0f));
            if (ImGui::IsWindowAppearing())
                ImGui::SetKeyboardFocusHere();
            if (InputText("##rename", m_renameText, ImGuiInputTextFlags_EnterReturnsTrue))
            {
                if (Table::StructDefinition* current = Current(); current && m_engine.Table().Identity() == m_renameTable && !m_renameText.empty() && !m_engine.Structures().Find(m_renameText))
                {
                    for (const auto& item : m_engine.Structures().Items)
                    {
                        for (Table::StructField& field : item->Fields)
                        {
                            if (field.ChildStructure == current->Name)
                                field.ChildStructure = m_renameText;
                        }
                    }
                    m_history.Renamed(current->Name, m_renameText);
                    current->Name = m_renameText;
                    m_structure = m_renameText;
                    m_engine.Table().Touch();
                }
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
        EndToolWindow();
    }

    bool StructureWindow::IsWindowCommand(Command command)
    {
        return command == Command::DefineStructure || command == Command::AddStructureColumn || command == Command::CollapseStructure || command == Command::StructureGotoAddress ||
               command == Command::ImportStructures || command == Command::ExportStructures || command == Command::PasteFields || command == Command::PasteFieldsInPlace ||
               command == Command::UndoStructureEdit || command == Command::RedoStructureEdit;
    }

    void StructureWindow::RunCommand(Command command)
    {
        switch (command)
        {
        case Command::DefineStructure:
            m_newOpen = true;
            PrepareNew(!m_columns.empty() && m_columns.front().Valid ? m_columns.front().Value : 0);
            break;
        case Command::AddStructureColumn: m_columns.push_back({}); break;
        case Command::CollapseStructure: m_expanded.clear(); break;
        case Command::StructureGotoAddress: m_gotoOpen = true; break;
        case Command::ImportStructures: m_workspace.OpenStructImport(false); break;
        case Command::ExportStructures:
            if (const Table::StructDefinition* current = Current())
                ExportStructuresToFile(m_workspace, { current->Name }, StructFormat::Cpp, true);
            break;
        case Command::PasteFields: QueuePaste(false); break;
        case Command::PasteFieldsInPlace: QueuePaste(true); break;
        case Command::UndoStructureEdit: m_deferred.push_back([this]() { StepHistory(true); }); break;
        case Command::RedoStructureEdit: m_deferred.push_back([this]() { StepHistory(false); }); break;
        default: break;
        }
    }

    int StructureWindow::RowAt(std::uint64_t address, std::uint64_t* into) const
    {
        std::vector<Table::FieldSpan> spans;
        std::vector<int> owners;
        // ∑ Pointer fields can be stored 8 bytes wide; in a 32-bit game they cover 4, as drawn.
        const int pointerSize = m_engine.HasProcess() ? m_engine.Process()->PointerSize() : 8;
        for (std::size_t i = 0; i < m_rows.size(); ++i)
        {
            const Row& row = m_rows[i];
            const Table::StructField& field = row.Definition->Fields[static_cast<std::size_t>(row.Field)];
            for (std::uint64_t base : m_blocks[static_cast<std::size_t>(row.Block)].Bases)
            {
                const std::uint64_t at = FieldAddress(base, field.Offset);
                if (!at)
                    continue;
                spans.push_back({ at, static_cast<std::uint64_t>(std::max(1, SizeOf(field.Type, pointerSize, field.Size))), row.Depth });
                owners.push_back(static_cast<int>(i));
            }
        }
        const int found = Table::ContainingField(spans, address);
        if (found < 0)
            return -1;
        if (into)
            *into = address - spans[static_cast<std::size_t>(found)].Address;
        return owners[static_cast<std::size_t>(found)];
    }

    std::string StructureWindow::FieldPlace(int row, std::uint64_t address) const
    {
        std::uint64_t into = 0;
        RowAt(address, &into);
        const Row& found = m_rows[static_cast<std::size_t>(row)];
        const Table::StructField& field = found.Definition->Fields[static_cast<std::size_t>(found.Field)];
        std::string text = Hex(address) + " is in +" + Hex(static_cast<std::uint64_t>(field.Offset), 4) + " " + field.Name;
        if (into)
            text += ", " + std::to_string(into) + (into == 1 ? " byte" : " bytes") + " into it";
        return text;
    }

    void StructureWindow::GotoPopup()
    {
        if (m_gotoOpen)
        {
            ImGui::OpenPopup("##gotoaddress");
            m_gotoOpen = false;
            m_gotoError.clear();
            m_gotoClose = false;
        }
        if (!ImGui::BeginPopup("##gotoaddress"))
            return;
        if (m_gotoClose)
        {
            m_gotoClose = false;
            ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
            return;
        }
        ImGui::TextUnformatted("Go to the field at an address");
        Muted("Selects the shown field that holds it, in any address column.");
        if (ImGui::IsWindowAppearing())
            ImGui::SetKeyboardFocusHere();
        if (AddressInput("##gotoinput", m_engine, m_gotoAddress, Px(300.0f), "address or expression"))
            m_gotoError.clear();
        const bool enter = ImGui::IsItemFocused() && (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false));
        const std::optional<std::uint64_t>& value = Resolve(m_engine, m_gotoAddress);
        if (!m_gotoError.empty())
            TextWithError(m_gotoError, ManifoldTheme::Error);
        else if (!m_gotoAddress.Error.empty() && !m_gotoAddress.Text.empty())
            TextWithError(m_gotoAddress.Error, ManifoldTheme::Error);
        ImGui::BeginDisabled(!value);
        const bool go = AccentButton("Go", Px(100.0f, 0.0f));
        ImGui::EndDisabled();
        if ((go || enter) && value)
            m_gotoTarget = *value;
        ImGui::EndPopup();
    }

    void StructureWindow::MenuBar()
    {
        if (!ImGui::BeginMenuBar())
            return;
        const auto item = [&](const char* label, Command command, bool enabled = true)
            {
                if (CommandItem(label, command, false, enabled))
                    RunCommand(command);
            };
        Table::StructDefinition* current = Current();
        if (ImGui::BeginMenu("File"))
        {
            if (ImGui::MenuItem(ICON_FA_CLONE "  New Window"))
                m_workspace.OpenStructure(!m_columns.empty() && m_columns.front().Valid ? m_columns.front().Value : 0, m_structure, true);
            if (ImGui::MenuItem(ICON_FA_SEARCH_LOCATION "  Find Static Pointers to the Address", nullptr, false, !m_columns.empty() && m_columns.front().Valid && m_engine.HasProcess()))
                m_workspace.FindStaticPointers(m_columns.front().Value);
            if (ImGui::MenuItem(ICON_FA_ROUTE "  Pointer Scan for the Address", nullptr, false, !m_columns.empty() && m_columns.front().Valid && m_engine.HasProcess()))
                m_workspace.OpenPointerScan(m_columns.front().Value);
            ImGui::Separator();
            item(ICON_FA_PLUS "  Add an Address to Compare", Command::AddStructureColumn);
            ImGui::BeginDisabled(m_columns.size() < 2);
            if (ImGui::MenuItem(ICON_FA_TIMES "  Remove the Last Address"))
                m_columns.pop_back();
            ImGui::EndDisabled();
            ImGui::Separator();
            if (ImGui::MenuItem(ICON_FA_TIMES "  Close"))
                m_open = false;
            ImGui::EndMenu();
        }
        EditMenu();
        if (ImGui::BeginMenu("Structures"))
        {
            item(ICON_FA_MAGIC "  Define a New Structure...", Command::DefineStructure);
            if (!m_engine.Structures().Items.empty())
            {
                ImGui::Separator();
                for (const auto& structure : m_engine.Structures().Items)
                {
                    if (ImGui::MenuItem(structure->Name.c_str(), nullptr, structure->Name == m_structure))
                    {
                        m_structure = structure->Name;
                        m_expanded.clear();
                    }
                }
            }
            ImGui::Separator();
            if (ImGui::MenuItem(ICON_FA_I_CURSOR "  Rename the Structure...", nullptr, false, current != nullptr))
            {
                m_renameOpen = true;
                m_renameText = current->Name;
            }
            if (ImGui::MenuItem(ICON_FA_LIST "  Add to the Address List", nullptr, false, current != nullptr && !current->Fields.empty()))
                WholeToAddressList(*current);
            UnnamedFieldsItem();
            ImGui::Separator();
            ExchangeMenu(current);
            ImGui::Separator();
            if (DangerMenuItem(ICON_FA_TRASH "  Delete the Structure", nullptr, current != nullptr))
            {
                const std::string name = current->Name;
                m_workspace.Confirm("Delete Structure", "Delete the structure \"" + name + "\"?", [this, name, table = m_engine.Table().Identity()]()
                    {
                        if (m_engine.Table().Identity() != table)
                            return;
                        if (Table::StructDefinition* target = m_engine.Structures().Find(name))
                            m_engine.Structures().Remove(*target);
                        if (m_structure == name)
                            m_structure.clear();
                        m_engine.Table().Touch();
                    }, "Delete");
            }
            if (DangerMenuItem(ICON_FA_BROOM "  Delete All Structures", nullptr, !m_engine.Structures().Items.empty()))
            {
                const std::size_t count = m_engine.Structures().Items.size();
                m_workspace.Confirm("Delete All Structures", "Delete all " + std::to_string(count) + (count == 1 ? " structure?" : " structures?"), [this, table = m_engine.Table().Identity()]()
                    {
                        if (m_engine.Table().Identity() != table)
                            return;
                        m_engine.Structures().Clear();
                        m_structure.clear();
                        m_expanded.clear();
                        m_engine.Table().Touch();
                    }, "Delete all");
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("View"))
        {
            item(ICON_FA_COMPRESS_ALT "  Collapse All Pointers", Command::CollapseStructure, !m_expanded.empty());
            item(ICON_FA_CROSSHAIRS "  Go to Address...", Command::StructureGotoAddress, current != nullptr);
            ImGui::Separator();
            ImGui::MenuItem(ICON_FA_MAP_MARKER_ALT "  Address Column", nullptr, &m_showAddress);
            ItemTooltip("Shows where each field lies: the first address plus the offset, through the pointers above it.");
            ImGui::EndMenu();
        }
        ImGui::EndMenuBar();
    }

    void StructureWindow::ExchangeMenu(const Table::StructDefinition* current)
    {
        const bool any = !m_engine.Structures().Items.empty();
        if (ImGui::BeginMenu(ICON_FA_FILE_EXPORT "  Export", any))
        {
            ImGui::MenuItem("All Structures", nullptr, &m_exportAll);
            ItemTooltip("Off: the structure shown here and every one it points to or embeds. On: all structures of the table.");
            ImGui::Separator();
            std::vector<std::string> roots;
            if (m_exportAll || !current)
            {
                for (const auto& structure : m_engine.Structures().Items)
                    roots.push_back(structure->Name);
            }
            else
                roots.push_back(current->Name);
            const bool children = !m_exportAll && current;
            if (ImGui::MenuItem(ICON_FA_FILE_CODE "  C/C++ Header...", ShortcutText(Command::ExportStructures)))
                ExportStructuresToFile(m_workspace, roots, StructFormat::Cpp, children);
            ItemTooltip("Packed to 1 byte with the gaps as padding, static_assert on the size and every offset: the layout is exactly the dissect's.");
            if (ImGui::MenuItem(ICON_FA_FILE_CODE "  C# File..."))
                ExportStructuresToFile(m_workspace, roots, StructFormat::CSharp, children);
            ItemTooltip("Unsafe structs with an explicit layout ([StructLayout(LayoutKind.Explicit)] and [FieldOffset]).");
            if (ImGui::MenuItem(ICON_FA_PROJECT_DIAGRAM "  ReClass.NET Project..."))
                ExportStructuresToFile(m_workspace, roots, StructFormat::ReClass, children);
            ItemTooltip("An .rcnet file ReClass.NET 1.2 and newer open; gaps become Hex nodes.");
            ImGui::Separator();
            if (ImGui::MenuItem(ICON_FA_COPY "  Copy as C/C++"))
                CopyStructures(m_workspace, roots, StructFormat::Cpp, children);
            if (ImGui::MenuItem(ICON_FA_COPY "  Copy as C#"))
                CopyStructures(m_workspace, roots, StructFormat::CSharp, children);
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu(ICON_FA_FILE_IMPORT "  Import"))
        {
            if (ImGui::MenuItem(ICON_FA_FOLDER_OPEN "  From File...", ShortcutText(Command::ImportStructures)))
                m_workspace.OpenStructImport(false);
            ItemTooltip("A C/C++ header, a C# file or a ReClass.NET project (.rcnet). You see what it holds before anything is added.");
            if (ImGui::MenuItem(ICON_FA_PASTE "  From Clipboard"))
                m_workspace.OpenStructImport(true);
            ItemTooltip("struct and class definitions as text, C/C++ or C#.");
            ImGui::EndMenu();
        }
    }

    void StructureWindow::FieldShortcuts(int pointerSize)
    {
        if (!m_editPath.empty() || ImGui::GetIO().WantTextInput)
            return;
        Table::StructDefinition* definition = nullptr;
        Table::StructField* field = nullptr;
        std::uint64_t address = 0;
        for (const Row& row : m_rows)
        {
            Table::StructField& candidate = row.Definition->Fields[static_cast<std::size_t>(row.Field)];
            const Block& block = m_blocks[static_cast<std::size_t>(row.Block)];
            if (FieldKey(block.Path, candidate.Offset, row.Twin) != m_selectAnchor)
                continue;
            definition = row.Definition;
            field = &candidate;
            address = block.Bases.empty() ? 0 : FieldAddress(block.Bases.front(), candidate.Offset);
            break;
        }
        for (const CommandInfo& info : AllCommands())
        {
            if (info.Scope == CommandScope::Structure && !IsWindowCommand(info.Id) && Pressed(info.Id) && field)
                RunFieldCommand(info.Id, *definition, *field, address, m_selectAnchor, pointerSize);
        }
    }

    void StructureWindow::RunFieldCommand(Command command, Table::StructDefinition& definition, Table::StructField& field, std::uint64_t address, const std::string& path, int pointerSize, std::optional<std::size_t> column)
    {
        const bool readable = address != 0 && m_engine.HasProcess();
        const int watchSize = std::min(8, FieldWidth(field, pointerSize));
        switch (command)
        {
        case Command::ChangeFieldValue:
            if (readable)
            {
                m_editPath = path;
                m_editCell = EditCell::Value;
                m_editColumn = column.value_or(0);
                m_editText.clear();
                std::vector<std::uint8_t> bytes(static_cast<std::size_t>(FieldWidth(field, pointerSize)));
                if (m_engine.Process()->ReadExact(address, bytes.data(), bytes.size()))
                    m_editText = FieldText(field, bytes, address, pointerSize);
                m_editBefore = m_editText;
            }
            break;
        case Command::RenameField:
            m_editPath = path;
            m_editCell = EditCell::Name;
            m_editText = field.Name;
            break;
        case Command::ChangeFieldOffset: StartOffsetEdit(path, field); break;
        case Command::CopyFields: CopySelection(); break;
        case Command::InsertField:
            m_pendingStructure = definition.Name;
            m_pendingOffset = field.Offset + FieldWidth(field, pointerSize);
            m_pendingInsert = true;
            break;
        case Command::DeleteField:
            if (m_selected.size() > 1 && m_selected.count(path))
            {
                DeleteSelection();
            }
            else
            {
                m_pendingStructure = definition.Name;
                m_pendingField = field;
                m_pendingInsert = false;
                m_selected.clear();
                m_selectAnchor.clear();
            }
            break;
        case Command::FieldToAddressList:
            AddToAddressList(path, column);
            break;
        case Command::BrowseField:
            if (readable)
                m_workspace.OpenMemoryViewer(address, true);
            break;
        case Command::BrowseFieldPointer:
            if (readable && field.Type == Scan::ValueType::Pointer)
            {
                if (const auto target = m_engine.Process()->ReadPointer(address); target && *target)
                    m_workspace.OpenMemoryViewer(*target, true);
            }
            break;
        case Command::FieldAccesses:
            if (readable)
                m_workspace.StartWatch(Debug::WatchKind::Accesses, address, watchSize);
            break;
        case Command::FieldWrites:
            if (readable)
                m_workspace.StartWatch(Debug::WatchKind::Writes, address, watchSize);
            break;
        default:
            break;
        }
    }

    void StructureWindow::WholeToAddressList(const Table::StructDefinition& definition)
    {
        const bool namedOnly = m_engine.Options().StructureNamedOnly;
        const auto left = [&](const Table::StructField& field) { return namedOnly && Table::Unnamed(field); };
        if (std::ranges::all_of(definition.Fields, left))
        {
            m_engine.Notify(LogLevel::Info, "Nothing was added: no field of " + definition.Name + " has a name yet, and unnamed fields are left out.");
            return;
        }
        Table::MemoryRecord& group = m_engine.Table().AddGroup(definition.Name.empty() ? "Structure" : definition.Name);
        group.AddressGroupHeader = true;
        if (!m_columns.empty() && m_columns.front().Valid && m_columns.front().Value)
            group.Address = m_engine.Symbols().ModuleOffset(m_columns.front().Value);
        for (const Table::StructField& field : definition.Fields)
        {
            if (!left(field))
                AddFieldRecord(m_engine, field, Table::RelativeFieldAddress(field.Offset), &group, 0, namedOnly);
        }
        m_engine.RefreshValues(true);
    }

    void StructureWindow::UnnamedFieldsItem()
    {
        if (ImGui::MenuItem("Leave Out Unnamed Fields", nullptr, &m_engine.Options().StructureNamedOnly))
            m_engine.SaveOptionsSoon();
        ItemTooltip("For adding the whole structure: only the fields that somebody named, not the ones called Value 0010 or the like after their offset. Saved with the settings.");
    }

    void StructureWindow::AddToAddressList(const std::string& path, std::optional<std::size_t> column)
    {
        if (!m_engine.HasProcess())
            return;
        const bool several = m_selected.size() > 1 && m_selected.count(path);
        bool any = false;
        for (const Row& row : m_rows)
        {
            const Table::StructField& field = row.Definition->Fields[static_cast<std::size_t>(row.Field)];
            const Block& block = m_blocks[static_cast<std::size_t>(row.Block)];
            const std::string key = FieldKey(block.Path, field.Offset, row.Twin);
            if (several ? !m_selected.count(key) : key != path)
                continue;
            std::vector<std::pair<std::size_t, std::uint64_t>> places;
            for (std::size_t i = 0; i < block.Bases.size(); ++i)
            {
                const std::uint64_t address = !column || i == *column ? FieldAddress(block.Bases[i], field.Offset) : 0;
                if (address)
                    places.emplace_back(i, address);
            }
            Table::MemoryRecord* const header = places.size() > 1 ? &m_engine.Table().AddGroup(field.Name) : nullptr;
            for (const auto& [value, address] : places)
            {
                Table::MemoryRecord& record = AddFieldRecord(m_engine, field, m_engine.Symbols().ModuleOffset(address), header, several ? row.Depth : 0);
                if (header)
                    record.Description = "Value " + std::to_string(value + 1);
                any = true;
            }
        }
        if (any)
            m_engine.RefreshValues(true);
    }

    void StructureWindow::DeleteSelection()
    {
        for (const Row& row : m_rows)
        {
            const Table::StructField& field = row.Definition->Fields[static_cast<std::size_t>(row.Field)];
            const Block& block = m_blocks[static_cast<std::size_t>(row.Block)];
            if (!m_selected.count(FieldKey(block.Path, field.Offset, row.Twin)))
                continue;
            m_pendingDeletes.push_back({ row.Definition->Name, field });
        }
        m_selected.clear();
        m_selectAnchor.clear();
    }

    void StructureWindow::Toolbar()
    {
        // ∑ The addresses share one line, so that comparing five objects takes no more height than looking at one. A field
        //   keeps the room of a 12-digit address; another line starts only where even that does not fit.
        const float button = ImGui::GetFrameHeight();
        const float beside = (m_columns.size() > 1 ? Px(2.0f) + button : 0.0f) + ImGui::GetStyle().ItemSpacing.x;
        const float space = ImGui::GetContentRegionAvail().x - button;
        const float slot = std::clamp(std::floor(space / static_cast<float>(m_columns.size())), Px(90.0f) + beside, Px(200.0f) + beside);
        const std::size_t perLine = static_cast<std::size_t>(std::max(1.0f, space / slot));
        for (std::size_t i = 0; i < m_columns.size(); ++i)
        {
            ImGui::PushID(static_cast<int>(i));
            const float warning = m_columns[i].Address.Error.empty() ? 0.0f : button;
            AddressInput("##address", m_engine, m_columns[i].Address, slot - beside - warning, "address of the structure");
            if (m_columns.size() > 1)
            {
                ImGui::SameLine(0.0f, Px(2.0f));
                if (IconButton(ICON_FA_TIMES, "Remove This Column"))
                {
                    m_columns.erase(m_columns.begin() + static_cast<std::ptrdiff_t>(i));
                    ImGui::PopID();
                    break;
                }
            }
            if ((i + 1) % perLine != 0 || i + 1 == m_columns.size())
                ImGui::SameLine();
            ImGui::PopID();
        }
        if (IconButton(ICON_FA_PLUS "##addcolumn", WithKeys("Add an Address to Compare", Command::AddStructureColumn).c_str()))
            m_columns.push_back({});

        ImGui::SetNextItemWidth(Px(240.0f));
        if (ImGui::BeginCombo("##structure", m_structure.empty() ? "No structure" : m_structure.c_str()))
        {
            for (const auto& item : m_engine.Structures().Items)
            {
                if (ImGui::Selectable(item->Name.c_str(), item->Name == m_structure))
                {
                    m_structure = item->Name;
                    m_expanded.clear();
                }
            }
            ImGui::EndCombo();
        }
        Table::StructDefinition* current = Current();

        ImGui::SameLine(0.0f, Px(14.0f));
        if (IconButton(ICON_FA_MAGIC, WithKeys("Guess a new structure from the memory at the first address", Command::DefineStructure).c_str()))
        {
            m_newOpen = true;
            PrepareNew(m_columns.front().Valid ? m_columns.front().Value : 0);
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(!current);
        if (IconButton(ICON_FA_I_CURSOR, "Rename the Structure") && current)
        {
            m_renameOpen = true;
            m_renameText = current->Name;
        }
        ImGui::EndDisabled();

        ImGui::SameLine(0.0f, Px(14.0f));
        ImGui::SetNextItemWidth(Px(72.0f));
        InputTextWithHint("##addoffset", "offset", m_addOffset, ImGuiInputTextFlags_CharsHexadecimal);
        ImGui::SameLine(0.0f, Px(4.0f));
        ImGui::BeginDisabled(!current);
        if (IconButton(ICON_FA_PLUS "##addfield", "Add a field at that offset, or at the end of the structure when it is blank") && current)
        {
            Table::StructField field;
            field.Offset = Table::ParseFieldOffset(m_addOffset).value_or(current->Size());
            field.Name = "Field " + Hex(static_cast<std::uint64_t>(field.Offset), 4);
            // Like Insert Field: a field added this frame waits for the next one, the rows point into the list.
            m_deferred.push_back([this, name = current->Name, field]()
                {
                    if (Table::StructDefinition* target = m_engine.Structures().Find(name))
                        EditFields(*target, "Add Field", [&]() { target->Fields.push_back(field); target->Sort(); });
                });
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!current || current->Fields.empty());
        if (IconButton(ICON_FA_LIST, "Add the whole structure to the address list: a group header at the base, one entry per field at its offset. Right-click to leave out unnamed fields") && current && !current->Fields.empty())
            WholeToAddressList(*current);
        ImGui::EndDisabled();
        if (ImGui::BeginPopupContextItem("##unnamedfields"))
        {
            UnnamedFieldsItem();
            ImGui::EndPopup();
        }

        ImGui::SameLine(0.0f, Px(14.0f));
        ImGui::BeginDisabled(m_expanded.empty());
        if (IconButton(ICON_FA_COMPRESS_ALT, WithKeys("Collapse All Pointers", Command::CollapseStructure).c_str()))
            m_expanded.clear();
        ImGui::EndDisabled();

        ImGui::SameLine(0.0f, Px(14.0f));
        ImGui::BeginDisabled(!current);
        if (IconButton(ICON_FA_TRASH, "Delete the Structure", true) && current)
        {
            const std::string name = current->Name;
            m_workspace.Confirm("Delete Structure", "Delete the structure \"" + name + "\"?", [this, name, table = m_engine.Table().Identity()]()
                {
                    if (m_engine.Table().Identity() != table)
                        return;
                    if (Table::StructDefinition* target = m_engine.Structures().Find(name))
                        m_engine.Structures().Remove(*target);
                    if (m_structure == name)
                        m_structure.clear();
                    m_engine.Table().Touch();
                }, "Delete");
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(m_engine.Structures().Items.empty());
        if (IconButton(ICON_FA_BROOM, "Delete All Structures", true))
        {
            const std::size_t count = m_engine.Structures().Items.size();
            m_workspace.Confirm("Delete All Structures", "Delete all " + std::to_string(count) + (count == 1 ? " structure?" : " structures?"), [this, table = m_engine.Table().Identity()]()
                {
                    if (m_engine.Table().Identity() != table)
                        return;
                    m_engine.Structures().Clear();
                    m_structure.clear();
                    m_expanded.clear();
                    m_engine.Table().Touch();
                }, "Delete all");
        }
        ImGui::EndDisabled();

        if (!m_filling.empty())
        {
            ImGui::SameLine(0.0f, Px(14.0f));
            Spinner(ImGui::GetTextLineHeight(), ManifoldTheme::Accent);
            ImGui::SameLine(0.0f, Px(6.0f));
            ImGui::AlignTextToFramePadding();
            Muted(m_filling.size() == 1 ? std::string("Filling in the fields") : "Filling in " + std::to_string(m_filling.size()) + " structures");
        }
    }

    void StructureWindow::LoadMoreRow(Table::StructDefinition& definition)
    {
        // ∑ An Unreal fill stops at kUnrealFieldLimit fields; instead of cutting the class off quietly, the table ends
        //   with a row that reads the same object again with room for the next batch.
        // ∑ The fill may be cut in an embedded structure while the class's own rows are few, so the row depends on
        //   the fill's flags, not on the row count reaching the limit. It goes once the definition no longer holds
        //   what the fill wrote (the user removed rows).
        const auto more = m_moreFields.find(&definition);
        if (more == m_moreFields.end() || (!more->second.Truncated && !more->second.Incomplete) || definition.Fields.size() < more->second.Rows)
            return;
        const MoreFields& state = more->second;
        // ∑ The row sits in the Description column, so the line is short with the cut structure's name first; the
        //   tooltip says the rest. A long line was cut off right before the name.
        const std::string limit = Grouped(static_cast<std::uint64_t>(state.Limit));
        std::string who = "The class";
        std::string names;
        if (!state.CutStructs.empty())
        {
            who = state.CutStructs.size() == 1 ? state.CutStructs.front() : Grouped(static_cast<std::uint64_t>(state.CutStructs.size())) + " structures";
            for (const std::string& name : state.CutStructs)
                names += (names.empty() ? "" : ", ") + name;
        }
        const std::string subject = state.CutStructs.empty() ? std::string("the class") : names;
        const std::string broken = "A property chain of " + subject + " could not be read to its end, so its definition is incomplete; reading again does not change that.";
        Layout::TextStyle muted;
        muted.Color = ManifoldTheme::Muted;
        muted.Tooltip = false;
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(2);
        if (!state.Truncated)
        {
            Layout::Text(who + " could not be read to the end", muted);
            ItemTooltip(broken.c_str());
            return;
        }
        if (m_filling.count(&definition))
        {
            Muted("Loading more fields...");
            return;
        }
        const std::string tooltip = limit + " fields are shown per structure, and " + subject + (state.CutStructs.size() > 1 ? " have" : " has") +
            " more. Load More reads the object again with room for " + Grouped(static_cast<std::uint64_t>(Table::kUnrealFieldLimit)) + " more." +
            (state.Incomplete ? "\n\n" + broken : std::string());
        const std::string text = who + (state.CutStructs.size() > 1 ? " have" : " has") + " more fields";
        bool load = false;
        {
            Layout::Row line("##unrealMoreFields", { Layout::Size::Fit(), Layout::Size::Fill() });
            line.Cell([&]()
                {
                    load = Layout::Button("Load More##loadMore");
                    ItemTooltip(tooltip.c_str());
                });
            line.Cell([&]()
                {
                    Layout::Text(text, muted);
                    ItemTooltip(tooltip.c_str());
                });
        }
        if (load)
        {
            const std::uint64_t address = more->second.Address;
            more->second.Limit += Table::kUnrealFieldLimit;
            Fill(&definition, address, definition.Size(), false);
        }
    }

    void StructureWindow::BuildRows(Table::StructDefinition& definition, std::vector<std::uint64_t> bases, const std::string& path, int depth, int parentBlock, int parentField,
        const Table::StructDefinition* parentDefinition)
    {
        if (depth > kMaxDepth)
            return;
        const int block = static_cast<int>(m_blocks.size());
        m_blocks.push_back({ std::move(bases), path, parentBlock, parentDefinition, parentField });
        const bool anyExpanded = !m_expanded.empty();
        const bool ordered = std::is_sorted(definition.Fields.begin(), definition.Fields.end(), [](const Table::StructField& a, const Table::StructField& b) { return a.Offset < b.Offset; });
        std::map<int, int> seen;
        int twin = 0;
        // ∑ Cheat Engine lists a child structure from the first field at or after the parent's ChildStructStart. Only a
        //   pointer's start counts, as Cheat Engine's element dialog offers it only for pointers; Add to Address List
        //   puts an embedded structure's fields at their plain offsets.
        const Table::StructField* parent = parentDefinition && parentField >= 0 && parentField < static_cast<int>(parentDefinition->Fields.size()) ?
            &parentDefinition->Fields[static_cast<std::size_t>(parentField)] : nullptr;
        const int start = parent && parent->Type == Scan::ValueType::Pointer ? parent->ChildStructStart : 0;
        for (std::size_t index = 0; index < definition.Fields.size(); ++index)
        {
            const Table::StructField& field = definition.Fields[index];
            if (ordered)
                twin = index > 0 && definition.Fields[index - 1].Offset == field.Offset ? twin + 1 : 0;
            else
                twin = seen[field.Offset]++;
            if (start != 0 && field.Offset < start)
                continue;
            Row row{ &definition, static_cast<int>(index), depth, block, false, twin };
            const bool embedded = Embedded(field);
            if (!anyExpanded || (field.Type != Scan::ValueType::Pointer && !embedded))
            {
                m_rows.push_back(row);
                continue;
            }
            const std::string fieldPath = FieldKey(path, field.Offset, twin);
            row.Expanded = m_expanded.count(fieldPath) > 0;
            m_rows.push_back(row);
            if (!row.Expanded || field.ChildStructure.empty())
                continue;
            Table::StructDefinition* child = m_engine.Structures().Find(field.ChildStructure);
            if (!child || (embedded && child == &definition))
                continue;
            std::vector<std::uint64_t> childBases;
            childBases.reserve(m_blocks[static_cast<std::size_t>(block)].Bases.size());
            for (std::uint64_t base : m_blocks[static_cast<std::size_t>(block)].Bases)
            {
                const std::uint64_t address = FieldAddress(base, field.Offset);
                if (embedded)
                {
                    childBases.push_back(address);
                    continue;
                }
                const std::uint64_t target = address && m_engine.HasProcess() ? m_engine.Process()->ReadPointer(address).value_or(0) : 0;
                childBases.push_back(ChildBase(field, target));
            }
            BuildRows(*child, std::move(childBases), fieldPath, depth + 1, block, static_cast<int>(index), &definition);
        }
    }

    std::string StructureWindow::RowKey(const Row& row) const
    {
        return FieldKey(m_blocks[static_cast<std::size_t>(row.Block)].Path, row.Definition->Fields[static_cast<std::size_t>(row.Field)].Offset, row.Twin);
    }

    int StructureWindow::AnchorRow() const
    {
        if (m_selectAnchor.empty())
            return -1;
        for (std::size_t i = 0; i < m_rows.size(); ++i)
        {
            if (RowKey(m_rows[i]) == m_selectAnchor)
                return static_cast<int>(i);
        }
        return -1;
    }

    void StructureWindow::SetExpanded(const Row& row, bool expand)
    {
        Table::StructField& field = row.Definition->Fields[static_cast<std::size_t>(row.Field)];
        const Block& block = m_blocks[static_cast<std::size_t>(row.Block)];
        const std::string fieldPath = FieldKey(block.Path, field.Offset, row.Twin);
        if (!expand)
        {
            m_expanded.erase(fieldPath);
            return;
        }
        m_expanded.insert(fieldPath);
        if (field.Type != Scan::ValueType::Pointer || (!field.ChildStructure.empty() && m_engine.Structures().Find(field.ChildStructure)) || m_childLookups.count(fieldPath))
            return;
        std::uint64_t target = 0;
        const std::uint64_t address = block.Bases.empty() ? 0 : FieldAddress(block.Bases.front(), field.Offset);
        if (address && m_engine.HasProcess())
            target = m_engine.Process()->ReadPointer(address).value_or(0);
        ExpandPointer(*row.Definition, field, target, fieldPath);
    }

    void StructureWindow::KeyboardNavigation()
    {
        // Tree-view keys on the field list: Up/Down (Shift extends the
        // selection), Page Up/Down, Home/End; Right opens a pointer or an
        // embedded structure and then steps into it, Left closes it and then
        // steps out to the field it hangs under.
        if (!m_editPath.empty() || m_rows.empty() || ImGui::GetIO().WantTextInput || ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId))
            return;
        const auto pressed = [](ImGuiKeyChord chord) { return ImGui::Shortcut(chord, ImGuiInputFlags_RouteFocused | ImGuiInputFlags_Repeat); };
        const int count = static_cast<int>(m_rows.size());
        const int page = std::max(1, static_cast<int>(ImGui::GetWindowHeight() / std::max(1.0f, ImGui::GetTextLineHeightWithSpacing())) - 2);
        // Every chord is asked each frame (that keeps its route); the selected
        // row is looked up only once one of them was pressed.
        struct Step
        {
            ImGuiKey Key;
            int Delta;
            int Edge;
        };
        const Step steps[] = { { ImGuiKey_DownArrow, 1, -1 }, { ImGuiKey_UpArrow, -1, -1 }, { ImGuiKey_PageDown, page, -1 }, { ImGuiKey_PageUp, -page, -1 },
            { ImGuiKey_Home, -1, 0 }, { ImGuiKey_End, 1, count - 1 } };
        const Step* moved = nullptr;
        bool extend = false;
        for (const Step& candidate : steps)
        {
            for (const bool shift : { false, true })
            {
                if (pressed(shift ? (ImGuiMod_Shift | candidate.Key) : static_cast<ImGuiKeyChord>(candidate.Key)))
                {
                    moved = &candidate;
                    extend = shift;
                }
            }
        }
        const bool right = pressed(ImGuiKey_RightArrow);
        const bool left = pressed(ImGuiKey_LeftArrow);
        if (!moved && !right && !left)
            return;
        const int current = AnchorRow();
        int target = -1;
        if (moved)
            target = moved->Edge >= 0 ? moved->Edge : current < 0 ? (moved->Delta > 0 ? 0 : count - 1) : std::clamp(current + moved->Delta, 0, count - 1);
        if (current >= 0 && target < 0)
        {
            const Row row = m_rows[static_cast<std::size_t>(current)];
            const Table::StructField& field = row.Definition->Fields[static_cast<std::size_t>(row.Field)];
            const bool opens = field.Type == Scan::ValueType::Pointer || Embedded(field);
            if (right)
            {
                if (opens && !row.Expanded)
                    SetExpanded(row, true);
                else if (opens && current + 1 < count && m_rows[static_cast<std::size_t>(current + 1)].Depth > row.Depth)
                    target = current + 1;
            }
            else if (left)
            {
                if (opens && row.Expanded)
                {
                    SetExpanded(row, false);
                }
                else
                {
                    for (int i = current - 1; i >= 0; --i)
                    {
                        if (m_rows[static_cast<std::size_t>(i)].Depth < row.Depth)
                        {
                            target = i;
                            break;
                        }
                    }
                }
            }
        }
        if (target < 0 || target == current)
            return;
        const std::string key = RowKey(m_rows[static_cast<std::size_t>(target)]);
        int from = -1;
        if (extend && !m_rangeAnchor.empty())
        {
            for (int i = 0; i < count && from < 0; ++i)
            {
                if (RowKey(m_rows[static_cast<std::size_t>(i)]) == m_rangeAnchor)
                    from = i;
            }
        }
        if (extend && from < 0)
        {
            from = current >= 0 ? current : target;
            m_rangeAnchor = RowKey(m_rows[static_cast<std::size_t>(from)]);
        }
        m_selected.clear();
        if (extend)
        {
            for (int i = std::min(from, target); i <= std::max(from, target); ++i)
                m_selected.insert(RowKey(m_rows[static_cast<std::size_t>(i)]));
        }
        else
        {
            m_selected.insert(key);
            m_rangeAnchor = key;
        }
        m_selectAnchor = key;
        m_scrollToRow = target;
    }

    StructureWindow::PointerPath StructureWindow::PathOf(const Row& row) const
    {
        // One offset per dereference, from the base outwards; an embedded
        // structure adds its offset to the level it sits in.
        PointerPath path;
        const Table::StructField& field = row.Definition->Fields[static_cast<std::size_t>(row.Field)];
        const Block& own = m_blocks[static_cast<std::size_t>(row.Block)];
        path.Address = own.Bases.empty() ? 0 : FieldAddress(own.Bases.front(), field.Offset);
        std::vector<std::int64_t> levels = { field.Offset };
        std::vector<std::string> names = { field.Name };
        for (int block = row.Block, guard = 0; guard <= kMaxDepth + 1; ++guard)
        {
            const Block& current = m_blocks[static_cast<std::size_t>(block)];
            if (current.ParentBlock < 0 || !current.ParentDefinition || current.ParentField < 0 ||
                current.ParentField >= static_cast<int>(current.ParentDefinition->Fields.size()))
                break;
            const Table::StructField& parent = current.ParentDefinition->Fields[static_cast<std::size_t>(current.ParentField)];
            names.push_back(parent.Name);
            if (parent.Type == Scan::ValueType::Pointer)
                levels.back() -= parent.ChildStructStart;
            if (Embedded(parent))
                levels.back() += parent.Offset;
            else
                levels.push_back(parent.Offset);
            block = current.ParentBlock;
        }
        std::reverse(levels.begin(), levels.end());
        std::reverse(names.begin(), names.end());
        const auto offsetText = [](std::int64_t offset)
            {
                return offset < 0 ? "-" + Hex(static_cast<std::uint64_t>(-offset)) : "+" + Hex(static_cast<std::uint64_t>(offset));
            };
        std::string expression = m_columns.empty() ? std::string() : Trim(m_columns.front().Address.Text);
        if (expression.empty())
        {
            const Block& top = m_blocks.front();
            expression = Hex(top.Bases.empty() ? 0 : top.Bases.front());
        }
        for (std::size_t i = 0; i + 1 < levels.size(); ++i)
            expression = "[" + expression + offsetText(levels[i]) + "]";
        path.Expression = expression + offsetText(levels.back());
        path.Names = names;
        return path;
    }

    void StructureWindow::Footer()
    {
        // The pointer path of the selected field, written the way the address
        // list and Cheat Engine read it; a click copies it.
        const int anchor = AnchorRow();
        if (anchor < 0)
        {
            ImGui::AlignTextToFramePadding();
            Muted(ICON_FA_LINK "  Select a field to see its pointer path");
            return;
        }
        const PointerPath path = PathOf(m_rows[static_cast<std::size_t>(anchor)]);
        const bool copied = ImGui::GetTime() - m_copiedAt < 1.5;
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(copied ? ManifoldTheme::Success : ManifoldTheme::Label, "%s", copied ? ICON_FA_CHECK : ICON_FA_LINK);
        ImGui::SameLine();
        PushMono();
        ImGui::PushStyleColor(ImGuiCol_Text, ManifoldTheme::AddressText);
        const ImVec2 size = ImGui::CalcTextSize(path.Expression.c_str());
        const bool clicked = ImGui::Selectable(path.Expression.c_str(), false, 0, ImVec2(size.x, 0.0f));
        ImGui::PopStyleColor();
        PopMono();
        if (clicked)
        {
            ImGui::SetClipboardText(path.Expression.c_str());
            m_copiedAt = ImGui::GetTime();
        }
        ItemTooltip(copied ? "Copied" : "Click to copy the pointer path; right-click for more");
        std::string dotted;
        std::string arrows;
        for (std::size_t i = 0; i < path.Names.size(); ++i)
        {
            dotted += (i ? "." : "") + path.Names[i];
            arrows += (i ? "  " ICON_FA_ANGLE_RIGHT "  " : "") + path.Names[i];
        }
        if (ImGui::BeginPopupContextItem("##pathmenu"))
        {
            if (ImGui::MenuItem(ICON_FA_COPY "  Copy the Pointer Path"))
                ImGui::SetClipboardText(path.Expression.c_str());
            if (ImGui::MenuItem(ICON_FA_COPY "  Copy the Field Names"))
                ImGui::SetClipboardText(dotted.c_str());
            if (path.Address && ImGui::MenuItem(ICON_FA_COPY "  Copy the Address"))
                ImGui::SetClipboardText(Hex(path.Address).c_str());
            ImGui::EndPopup();
        }
        ImGui::SameLine(0.0f, Px(12.0f));
        if (path.Address)
            arrows += "   =  " + Hex(path.Address);
        TextFitted(arrows, ImGui::GetContentRegionAvail().x, ManifoldTheme::Muted);
    }


    int StructureWindow::FindEditRow() const
    {
        const std::size_t slash = m_editPath.rfind('/');
        if (m_editPath.empty() || slash == std::string::npos)
            return -1;
        const std::string_view prefix = std::string_view(m_editPath).substr(0, slash);
        for (std::size_t i = 0; i < m_rows.size(); ++i)
        {
            const Row& row = m_rows[i];
            const std::string& path = m_blocks[static_cast<std::size_t>(row.Block)].Path;
            if (path != prefix)
                continue;
            if (FieldKey(path, row.Definition->Fields[static_cast<std::size_t>(row.Field)].Offset, row.Twin) == m_editPath)
                return static_cast<int>(i);
        }
        return -1;
    }

    void StructureWindow::ReadVisible(int first, int last)
    {
        m_snapshots.clear();
        if (!m_engine.HasProcess() || first >= last)
            return;
        const Target::Process& process = *m_engine.Process();
        struct Span
        {
            int Block = 0;
            std::int64_t Begin = 0;
            std::int64_t End = 0;
        };
        std::vector<Span> spans;
        for (int i = first; i < last; ++i)
        {
            const Row& row = m_rows[static_cast<std::size_t>(i)];
            const Table::StructField& field = row.Definition->Fields[static_cast<std::size_t>(row.Field)];
            const std::int64_t begin = field.Offset;
            const std::int64_t end = begin + FieldWidth(field, process.PointerSize());
            const auto span = std::find_if(spans.begin(), spans.end(), [&](const Span& item) { return item.Block == row.Block; });
            if (span == spans.end())
            {
                spans.push_back({ row.Block, begin, end });
            }
            else
            {
                span->Begin = std::min(span->Begin, begin);
                span->End = std::max(span->End, end);
            }
        }
        for (const Span& span : spans)
        {
            if (span.End - span.Begin > kMaxSnapshotBytes)
                continue;
            const std::vector<std::uint64_t>& bases = m_blocks[static_cast<std::size_t>(span.Block)].Bases;
            for (std::size_t column = 0; column < bases.size(); ++column)
            {
                if (!bases[column])
                    continue;
                Snapshot snapshot;
                snapshot.Block = span.Block;
                snapshot.Column = column;
                snapshot.Start = bases[column] + static_cast<std::uint64_t>(span.Begin);
                snapshot.Bytes.resize(static_cast<std::size_t>(span.End - span.Begin));
                snapshot.Whole = process.ReadExact(snapshot.Start, snapshot.Bytes.data(), snapshot.Bytes.size());
                if (!snapshot.Whole)
                {
                    snapshot.Valid.assign(snapshot.Bytes.size(), 0);
                    // ∑ Counted in bytes left, not by page ends: the end of the last page of the address space is 0.
                    const std::size_t total = snapshot.Bytes.size();
                    for (std::size_t offset = 0; offset < total;)
                    {
                        const std::uint64_t at = snapshot.Start + offset;
                        const std::size_t chunk = static_cast<std::size_t>(std::min<std::uint64_t>(0x1000 - (at & 0xFFF), total - offset));
                        if (process.ReadExact(at, snapshot.Bytes.data() + offset, chunk))
                            std::fill_n(snapshot.Valid.begin() + static_cast<std::ptrdiff_t>(offset), chunk, std::uint8_t(1));
                        offset += chunk;
                    }
                }
                m_snapshots.push_back(std::move(snapshot));
            }
        }
    }

    bool StructureWindow::ReadField(int block, std::size_t column, std::uint64_t address, std::uint8_t* out, std::size_t size) const
    {
        for (const Snapshot& snapshot : m_snapshots)
        {
            if (snapshot.Block != block || snapshot.Column != column || address < snapshot.Start || address - snapshot.Start + size > snapshot.Bytes.size())
                continue;
            const std::size_t at = static_cast<std::size_t>(address - snapshot.Start);
            if (!snapshot.Whole)
            {
                const auto begin = snapshot.Valid.begin() + static_cast<std::ptrdiff_t>(at);
                if (std::find(begin, begin + static_cast<std::ptrdiff_t>(size), std::uint8_t(0)) != begin + static_cast<std::ptrdiff_t>(size))
                    return false;
            }
            std::memcpy(out, snapshot.Bytes.data() + at, size);
            return true;
        }
        return m_engine.HasProcess() && m_engine.Process()->ReadExact(address, out, size);
    }

    void StructureWindow::DrawRow(int index, int pointerSize)
    {
        const Row row = m_rows[static_cast<std::size_t>(index)];
        Table::StructDefinition& definition = *row.Definition;
        Table::StructField& field = definition.Fields[static_cast<std::size_t>(row.Field)];
        const Block& block = m_blocks[static_cast<std::size_t>(row.Block)];
        const std::string fieldPath = FieldKey(block.Path, field.Offset, row.Twin);
        std::vector<std::uint64_t> addresses;
        addresses.reserve(block.Bases.size());
        for (std::uint64_t base : block.Bases)
            addresses.push_back(FieldAddress(base, field.Offset));

        ImGui::TableNextRow();
        ImGui::PushID(fieldPath.c_str());
        ImGui::TableNextColumn();
        const float indent = Px(14.0f) * static_cast<float>(row.Depth);
        if (indent > 0.0f)
            ImGui::Indent(indent);
        const bool pointer = field.Type == Scan::ValueType::Pointer;
        const bool embedded = Embedded(field);
        const bool expanded = (pointer || embedded) && row.Expanded;
        if (pointer || embedded)
        {
            if (m_childLookups.count(fieldPath))
                Spinner(ImGui::GetTextLineHeight(), ManifoldTheme::Accent);
            else
                ImGui::TextColored(ManifoldTheme::Label, "%s", expanded ? ICON_FA_CARET_DOWN : ICON_FA_CARET_RIGHT);
            if (ImGui::IsItemClicked())
                SetExpanded(row, !expanded);
            ImGui::SameLine(0.0f, Px(4.0f));
        }
        PushMono();
        // A negative offset (counting back from the address) shows as -0008, not as FFFFFFFFFFFFFFF8.
        const std::string offsetText = (field.Offset < 0 ? Table::FieldOffsetText(field.Offset) : Hex(static_cast<std::uint64_t>(field.Offset), 4)) +
            (field.Type == Scan::ValueType::Binary && field.CustomType.empty() ? ":" + std::to_string(field.BitStart) : std::string());
        const bool selected = m_selected.count(fieldPath) > 0;
        bool clicked = false;
        // The editor in a cell: as wide as the cell and as high as its text, with the keyboard in it.
        const auto cellEditor = [this](const char* id)
            {
                ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, 0.0f));
                ImGui::SetNextItemWidth(-FLT_MIN);
                ImGui::SetKeyboardFocusHere();
                const bool entered = InputText(id, m_editText, ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
                ImGui::PopStyleVar();
                return entered;
            };
        if (m_editPath == fieldPath && m_editCell == EditCell::Offset)
        {
            if (cellEditor("##offset"))
                CommitOffset(definition, row.Field, block.Path, fieldPath, pointerSize);
            ItemTooltip("The new offset in hex, + or - in front allowed. Enter moves the field, Escape keeps it.");
            if (ImGui::IsKeyPressed(ImGuiKey_Escape))
                m_editPath.clear();
        }
        else
        {
            clicked = ImGui::Selectable(offsetText.c_str(), selected, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowDoubleClick | ImGuiSelectableFlags_AllowOverlap);
        }
        const ImGuiIO& io = ImGui::GetIO();
        if (clicked)
        {
            bool ranged = false;
            if (io.KeyShift && !m_selectAnchor.empty())
            {
                const auto rowPath = [&](const Row& r) { return FieldKey(m_blocks[static_cast<std::size_t>(r.Block)].Path, r.Definition->Fields[static_cast<std::size_t>(r.Field)].Offset, r.Twin); };
                int from = -1;
                int to = -1;
                for (int i = 0; i < static_cast<int>(m_rows.size()); ++i)
                {
                    const std::string candidate = rowPath(m_rows[static_cast<std::size_t>(i)]);
                    if (candidate == m_selectAnchor)
                        from = i;
                    if (candidate == fieldPath)
                        to = i;
                }
                if (from >= 0 && to >= 0)
                {
                    if (!io.KeyCtrl)
                        m_selected.clear();
                    for (int i = std::min(from, to); i <= std::max(from, to); ++i)
                        m_selected.insert(rowPath(m_rows[static_cast<std::size_t>(i)]));
                    ranged = true;
                }
            }
            if (!ranged)
            {
                if (io.KeyCtrl)
                {
                    if (selected)
                        m_selected.erase(fieldPath);
                    else
                        m_selected.insert(fieldPath);
                }
                else
                {
                    m_selected.clear();
                    m_selected.insert(fieldPath);
                }
                m_selectAnchor = fieldPath;
                m_rangeAnchor = fieldPath;
            }
        }
        else if (ImGui::IsItemClicked(ImGuiMouseButton_Right) && !selected)
        {
            m_selected.clear();
            m_selected.insert(fieldPath);
            m_selectAnchor = fieldPath;
            m_rangeAnchor = fieldPath;
        }
        if (index == m_scrollToRow)
        {
            // Into view below the frozen header row, not under it.
            ImRect rect = ImGui::GetCurrentContext()->LastItemData.Rect;
            rect.Min.y -= ImGui::TableGetHeaderRowHeight();
            ImGui::ScrollToRect(ImGui::GetCurrentWindow(), rect, ImGuiScrollFlags_KeepVisibleEdgeY);
            m_scrollToRow = -1;
        }
        const int column = ImGui::TableGetHoveredColumn();
        const std::size_t value = column > 3 ? static_cast<std::size_t>(column - 4) : 0;
        if (clicked && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
        {
            if (column == 3)
            {
                ImGui::OpenPopup("##fieldmenu");
            }
            else if (column == 1)
            {
                if (!addresses.empty() && addresses.front())
                    m_workspace.OpenMemoryViewer(addresses.front(), true);
            }
            else if (column == 0)
            {
                StartOffsetEdit(fieldPath, field);
            }
            else if (column == 2 || (value < addresses.size() && addresses[value] && m_engine.HasProcess()))
            {
                m_editPath = fieldPath;
                m_editCell = column == 2 ? EditCell::Name : EditCell::Value;
                m_editColumn = value;
                m_editText = m_editCell == EditCell::Name ? field.Name : "";
                if (m_editCell == EditCell::Value)
                {
                    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(FieldWidth(field, pointerSize)));
                    if (m_engine.Process()->ReadExact(addresses[value], bytes.data(), bytes.size()))
                        m_editText = FieldText(field, bytes, addresses[value], pointerSize);
                    m_editBefore = m_editText;
                }
            }
        }
        PopMono();
        if (ImGui::BeginPopupContextItem("##fieldmenu"))
        {
            if (ImGui::IsWindowAppearing())
                m_menuColumn = value;
            FieldMenu(definition, field, addresses, fieldPath);
            ImGui::EndPopup();
        }
        if (indent > 0.0f)
            ImGui::Unindent(indent);

        ImGui::TableNextColumn();
        if (!addresses.empty() && addresses.front())
        {
            PushMono();
            ImGui::TextColored(ManifoldTheme::AddressText, "%s", Hex(addresses.front()).c_str());
            PopMono();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
            {
                ShowTooltip([&]()
                    {
                        for (std::size_t column = 0; column < addresses.size(); ++column)
                        {
                            const std::uint64_t at = addresses[column];
                            const std::string described = at ? m_engine.Describe(at) : std::string();
                            const std::string extra = at && described != Hex(at) ? "  " + described : std::string();
                            ImGui::Text("Address %zu: %s%s", column + 1, at ? Hex(at).c_str() : "??", extra.c_str());
                        }
                        Muted("Double-click to browse the memory there.");
                    });
            }
        }
        else
        {
            Muted("??");
        }

        ImGui::TableNextColumn();
        if (m_editPath == fieldPath && m_editCell == EditCell::Name)
        {
            if (cellEditor("##name"))
            {
                EditFields(definition, "Rename Field", [&]() { field.Name = m_editText; });
                m_editPath.clear();
            }
            if (ImGui::IsKeyPressed(ImGuiKey_Escape))
                m_editPath.clear();
        }
        else
        {
            ImGui::TextUnformatted(field.Name.c_str());
        }
        ImGui::TableNextColumn();
        Muted(TypeLabel(field));

        std::vector<std::uint8_t> bytes;
        std::string first = "??";
        for (std::size_t column = 0; column < addresses.size(); ++column)
        {
            ImGui::TableNextColumn();
            const std::uint64_t address = addresses[column];
            const bool editing = column == m_editColumn && m_editPath == fieldPath && m_editCell == EditCell::Value;
            if (!address || !m_engine.HasProcess())
            {
                // ∑ An edit without its address would go on, with the old text, at whatever address comes next in this column.
                if (editing)
                    m_editPath.clear();
                Muted("??");
                continue;
            }
            if (editing)
            {
                PushMono();
                const bool entered = cellEditor("##value");
                PopMono();
                if (entered && ShowsBits(field))
                {
                    m_workspace.Report(WriteBits(field, address, m_editText));
                    m_editPath.clear();
                }
                else if (entered && pointer && m_editText == m_editBefore)
                {
                    // ∑ Writing the shown pointer back would undo a change the game made meanwhile, to an object it may have let go of.
                    m_editPath.clear();
                }
                else if (entered)
                {
                    Scan::ValueFormat format;
                    format.Hex = field.Display == Table::FieldDisplay::Hex;
                    format.Unicode = field.Unicode;
                    format.PointerSize = pointerSize;
                    std::vector<std::uint8_t> converted;
                    const Lua::CustomType* custom = field.CustomType.empty() ? nullptr : m_engine.Lua().FindCustomType(field.CustomType);
                    if (custom && m_engine.Lua().CustomFromText(*custom, m_editText, address, converted))
                        m_workspace.Report(m_engine.Process()->Write(address, converted));
                    else if (const auto parsed = field.CustomType.empty() ? Scan::ParseValue(field.Type, m_editText, format) : std::nullopt)
                        pointer ? WritePointer(address, *parsed) : m_workspace.WriteMemory({ { address, *parsed } });
                    else
                        m_workspace.Report(Status::Fail(ErrorCode::ScanBadValue, m_editText));
                    m_editPath.clear();
                }
                if (ImGui::IsKeyPressed(ImGuiKey_Escape))
                    m_editPath.clear();
                // ∑ Value 1 is read while it is edited too: the other columns are compared with it.
                if (addresses.size() == 1)
                    continue;
            }
            bytes.assign(static_cast<std::size_t>(FieldWidth(field, pointerSize)), 0);
            if (!ReadField(row.Block, column, address, bytes.data(), bytes.size()))
            {
                if (!editing)
                    Muted("??");
                continue;
            }
            std::string text = FieldText(field, bytes, address, pointerSize);
            if (pointer)
            {
                std::uint64_t value = 0;
                std::memcpy(&value, bytes.data(), std::min<std::size_t>(static_cast<std::size_t>(pointerSize), bytes.size()));
                const std::string described = m_engine.Describe(value);
                text = "P->" + Hex(value) + (described != Hex(value) ? "  " + described : "");
            }
            if (column == 0)
                first = text;
            if (editing)
                continue;
            const bool differs = text != first && text != "??" && first != "??";
            PushMono();
            ImGui::PushStyleColor(ImGuiCol_Text, differs ? ManifoldTheme::Changed : pointer ? ManifoldTheme::AddressText : ManifoldTheme::Text);
            ImGui::TextUnformatted(text.c_str());
            ImGui::PopStyleColor();
            PopMono();
        }
        ImGui::PopID();
    }

    namespace
    {
        std::string FieldCount(std::size_t count)
        {
            return std::to_string(count) + (count == 1 ? " field" : " fields");
        }

        bool ClipboardHasFields()
        {
            const char* clipboard = ImGui::GetClipboardText();
            return clipboard && std::string_view(clipboard).find("<Element") != std::string_view::npos;
        }
    }

    void StructureWindow::EditMenu()
    {
        if (!ImGui::BeginMenu("Edit"))
            return;
        const std::string undo = m_history.CanUndo() ? ICON_FA_UNDO "  Undo " + m_history.UndoLabel() : std::string(ICON_FA_UNDO "  Undo");
        if (CommandItem(undo.c_str(), Command::UndoStructureEdit, false, m_history.CanUndo()))
            RunCommand(Command::UndoStructureEdit);
        const std::string redo = m_history.CanRedo() ? ICON_FA_REDO "  Redo " + m_history.RedoLabel() : std::string(ICON_FA_REDO "  Redo");
        if (CommandItem(redo.c_str(), Command::RedoStructureEdit, false, m_history.CanRedo()))
            RunCommand(Command::RedoStructureEdit);
        ItemTooltip("Field edits in this window: offsets, names, types, pasted, inserted and deleted fields.");
        ImGui::Separator();
        // ∑ The menu bar is drawn before this frame's rows are built, and last frame's may point into a field list a
        //   finished fill has replaced since; what needs the rows runs once they are built (RowCommand).
        const bool selected = !m_selectAnchor.empty() && Current() != nullptr;
        if (CommandItem(ICON_FA_COPY "  Copy Fields", Command::CopyFields, false, selected))
            m_rowCommand = Command::CopyFields;
        ItemTooltip("The selected fields, as text Cheat Engine's structure dissect pastes too.");
        const bool pasteable = ClipboardHasFields() && Current() != nullptr;
        if (CommandItem(ICON_FA_PASTE "  Paste Fields", Command::PasteFields, false, pasteable))
            m_rowCommand = Command::PasteFields;
        ItemTooltip("The first copied field lands at the selected one, the others keep their distances to it; fields in the way are replaced.");
        if (CommandItem(ICON_FA_PASTE "  Paste Fields at Their Offsets", Command::PasteFieldsInPlace, false, pasteable))
            m_rowCommand = Command::PasteFieldsInPlace;
        ItemTooltip("Every field at the offset it had where it was copied.");
        ImGui::Separator();
        if (CommandItem(ICON_FA_ARROWS_ALT_V "  Change the Offset", Command::ChangeFieldOffset, false, selected))
            m_rowCommand = Command::ChangeFieldOffset;
        ImGui::EndMenu();
    }

    void StructureWindow::RowCommand(Command command)
    {
        switch (command)
        {
        case Command::CopyFields: CopySelection(); break;
        case Command::PasteFields: QueuePaste(false); break;
        case Command::PasteFieldsInPlace: QueuePaste(true); break;
        case Command::ChangeFieldOffset:
            if (const int anchor = AnchorRow(); anchor >= 0)
            {
                const Row& row = m_rows[static_cast<std::size_t>(anchor)];
                StartOffsetEdit(m_selectAnchor, row.Definition->Fields[static_cast<std::size_t>(row.Field)]);
                m_scrollToRow = anchor;
            }
            break;
        default: break;
        }
    }

    void StructureWindow::CopySelection()
    {
        const int anchor = AnchorRow();
        if (anchor < 0)
            return;
        const Row& anchorRow = m_rows[static_cast<std::size_t>(anchor)];
        std::vector<Table::StructField> fields;
        bool elsewhere = false;
        for (const Row& row : m_rows)
        {
            if (!m_selected.count(RowKey(row)))
                continue;
            if (row.Block != anchorRow.Block)
            {
                elsewhere = true;
                continue;
            }
            fields.push_back(row.Definition->Fields[static_cast<std::size_t>(row.Field)]);
        }
        if (fields.empty())
            fields.push_back(anchorRow.Definition->Fields[static_cast<std::size_t>(anchorRow.Field)]);
        ImGui::SetClipboardText(Table::FieldsToXml(m_engine.Structures(), fields).c_str());
        // ∑ Distances only mean something inside one structure: fields selected in another one (under an opened
        //   pointer) stay behind, and the message says so instead of pasting a mix.
        if (elsewhere)
            m_engine.Notify(LogLevel::Info, "Copied " + FieldCount(fields.size()) + " of " + anchorRow.Definition->Name + "; the fields selected in other structures were left out.");
    }

    void StructureWindow::QueuePaste(bool inPlace)
    {
        const char* clipboard = ImGui::GetClipboardText();
        std::string text = clipboard ? clipboard : "";
        std::string structure;
        std::optional<int> at;
        std::string blockPath;
        if (const int anchor = AnchorRow(); anchor >= 0)
        {
            const Row& row = m_rows[static_cast<std::size_t>(anchor)];
            structure = row.Definition->Name;
            at = row.Definition->Fields[static_cast<std::size_t>(row.Field)].Offset;
            blockPath = m_blocks[static_cast<std::size_t>(row.Block)].Path;
        }
        else if (const Table::StructDefinition* current = Current())
        {
            structure = current->Name;
            at = current->Size();
        }
        if (inPlace)
            at.reset();
        m_deferred.push_back([this, text = std::move(text), structure = std::move(structure), at, blockPath = std::move(blockPath)]() { Paste(text, structure, at, blockPath); });
    }

    void StructureWindow::Paste(const std::string& text, const std::string& structure, std::optional<int> at, const std::string& blockPath)
    {
        std::optional<Table::PastedFields> pasted = Table::FieldsFromXml(text);
        if (!pasted)
        {
            m_engine.Notify(LogLevel::Warning, "The clipboard holds no structure fields. Copy some in a Structure Dissect first, here or in Cheat Engine.");
            return;
        }
        Table::StructureStore& store = m_engine.Structures();
        Table::StructDefinition* definition = structure.empty() ? nullptr : store.Find(structure);
        if (!definition)
        {
            m_engine.Notify(LogLevel::Warning, "Pick or define a structure to paste the fields into.");
            return;
        }
        const int pointerSize = m_engine.HasProcess() ? m_engine.Process()->PointerSize() : 8;
        std::optional<Table::FieldPaste> result;
        EditFields(*definition, "Paste Fields", [&]() { result = Table::PasteFields(*definition, pasted->Fields, at, pointerSize); });
        if (!result)
        {
            m_engine.Notify(LogLevel::Warning, "Pasted there, fields would lie beyond " + Table::FieldOffsetText(Table::kMaxFieldOffset) + "; nothing was pasted.");
            return;
        }
        // Child structures that came along and are not in this table yet, so the pasted fields still point somewhere.
        int created = 0;
        for (auto& child : pasted->Structures)
        {
            if (store.Find(child->Name))
                continue;
            store.Add(child->Name).Fields = std::move(child->Fields);
            ++created;
        }

        std::set<int> offsets;
        int first = std::numeric_limits<int>::max();
        for (const Table::StructField& field : pasted->Fields)
            first = std::min(first, field.Offset);
        for (const Table::StructField& field : pasted->Fields)
            offsets.insert(at ? *at + (field.Offset - first) : field.Offset);
        m_selected.clear();
        std::string firstKey;
        int twin = 0;
        for (std::size_t i = 0; i < definition->Fields.size(); ++i)
        {
            const Table::StructField& field = definition->Fields[i];
            twin = i > 0 && definition->Fields[i - 1].Offset == field.Offset ? twin + 1 : 0;
            if (!offsets.count(field.Offset))
                continue;
            const std::string key = FieldKey(blockPath, field.Offset, twin);
            if (firstKey.empty())
                firstKey = key;
            m_selected.insert(key);
        }
        m_selectAnchor = firstKey;
        m_rangeAnchor = firstKey;
        m_scrollToKey = firstKey;
        if (result->Replaced || created)
        {
            std::string message = "Pasted " + FieldCount(static_cast<std::size_t>(result->Added)) + " at " + Table::FieldOffsetText(result->First) + " into " + definition->Name;
            if (result->Replaced)
                message += ", in place of " + FieldCount(static_cast<std::size_t>(result->Replaced));
            if (created)
                message += ", with " + std::to_string(created) + (created == 1 ? " child structure" : " child structures");
            m_engine.Notify(LogLevel::Info, message + ". " + ShortcutLabel(Command::UndoStructureEdit) + " undoes it.");
        }
    }

    void StructureWindow::StepHistory(bool undo)
    {
        const std::optional<Table::StructureHistory::Result> result = undo ? m_history.Undo(m_engine.Structures()) : m_history.Redo(m_engine.Structures());
        if (!result)
            return;
        m_editPath.clear();
        m_engine.Table().Touch();
        if (result->Missing)
            m_engine.Notify(LogLevel::Warning, "The structure \"" + result->Structure + "\" is gone, so \"" + result->Label + "\" could not be " + (undo ? "undone." : "redone."));
    }

    void StructureWindow::StartOffsetEdit(const std::string& path, const Table::StructField& field)
    {
        m_editPath = path;
        m_editCell = EditCell::Offset;
        m_editText = field.Offset < 0 ? "-" + Hex(static_cast<std::uint64_t>(-static_cast<std::int64_t>(field.Offset))) : Hex(static_cast<std::uint64_t>(field.Offset));
    }

    void StructureWindow::CommitOffset(Table::StructDefinition& definition, int index, const std::string& blockPath, const std::string& key, int pointerSize)
    {
        const std::optional<int> offset = Table::ParseFieldOffset(m_editText);
        if (!offset)
        {
            // The field stays open for another try.
            m_engine.Notify(LogLevel::Warning, "\"" + Trim(m_editText) + "\" is no offset: hex digits, up to " + Hex(static_cast<std::uint64_t>(Table::kMaxFieldOffset)) +
                ", with + or - in front if you like.");
            return;
        }
        m_editPath.clear();
        const Table::StructField& field = definition.Fields[static_cast<std::size_t>(index)];
        if (*offset == field.Offset)
            return;
        OffsetMove move{ definition.Name, static_cast<std::size_t>(index), field, *offset, blockPath, key, {} };
        Table::StructField probe = field;
        probe.Offset = *offset;
        const std::vector<std::size_t> overlapped = definition.Overlapping(probe, pointerSize, move.Index);
        if (overlapped.empty())
        {
            m_deferred.push_back([this, move]() { ApplyOffsetMove(move, Table::FieldOverlap::Keep); });
            return;
        }
        for (const std::size_t other : overlapped)
            move.Overlapped.push_back(Table::FieldOffsetText(definition.Fields[other].Offset) + "  " + definition.Fields[other].Name + "  (" + TypeLabel(definition.Fields[other]) + ")");
        m_offsetMove = std::move(move);
        m_offsetMoveOpen = true;
    }

    void StructureWindow::ApplyOffsetMove(const OffsetMove& move, Table::FieldOverlap overlap)
    {
        Table::StructDefinition* definition = m_engine.Structures().Find(move.Structure);
        if (!definition || move.Index >= definition->Fields.size() || definition->Fields[move.Index] != move.Field)
        {
            m_engine.Notify(LogLevel::Warning, "The field " + move.Field.Name + " changed in the meantime; its offset stays as it is.");
            return;
        }
        const int pointerSize = m_engine.HasProcess() ? m_engine.Process()->PointerSize() : 8;
        Table::FieldMove moved;
        EditFields(*definition, "Change Offset", [&]() { moved = Table::MoveField(*definition, move.Index, move.Offset, overlap, pointerSize); });
        const std::string key = FieldKey(move.BlockPath, move.Offset, moved.Twin);
        RemapKey(move.OldKey, key);
        m_selected = { key };
        m_selectAnchor = key;
        m_rangeAnchor = key;
        m_scrollToKey = key;
        if (moved.Replaced > 0)
            m_engine.Notify(LogLevel::Info, move.Field.Name + " is at " + Table::FieldOffsetText(move.Offset) + " now, in place of " + FieldCount(static_cast<std::size_t>(moved.Replaced)) +
                ". " + ShortcutLabel(Command::UndoStructureEdit) + " puts them back.");
    }

    void StructureWindow::RemapKey(const std::string& from, const std::string& to)
    {
        // An opened pointer stays open when it moves, and so do the ones opened below it.
        std::set<std::string> expanded;
        for (const std::string& key : m_expanded)
        {
            if (key == from)
                expanded.insert(to);
            else if (key.size() > from.size() && key.compare(0, from.size(), from) == 0 && key[from.size()] == '/')
                expanded.insert(to + key.substr(from.size()));
            else
                expanded.insert(key);
        }
        m_expanded.swap(expanded);
    }

    void StructureWindow::OffsetPopup()
    {
        if (m_offsetMoveOpen)
        {
            ImGui::OpenPopup("##offsetoverlap");
            m_offsetMoveOpen = false;
        }
        if (!ImGui::BeginPopup("##offsetoverlap"))
        {
            m_offsetMove.reset();
            return;
        }
        if (!m_offsetMove)
        {
            ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
            return;
        }
        const OffsetMove move = *m_offsetMove;
        Layout::Colored(ICON_FA_EXCLAMATION_TRIANGLE "  At " + Table::FieldOffsetText(move.Offset) + ", " + move.Field.Name + " overlaps " + FieldCount(move.Overlapped.size()) + ":",
            ManifoldTheme::Warning, Layout::Overflow::Visible);
        constexpr std::size_t kShown = 8;
        for (std::size_t i = 0; i < move.Overlapped.size() && i < kShown; ++i)
            Layout::Text("    \xE2\x80\xA2  " + move.Overlapped[i], { .Mode = Layout::Overflow::Visible });
        if (move.Overlapped.size() > kShown)
            Layout::Muted("    and " + std::to_string(move.Overlapped.size() - kShown) + " more", Layout::Overflow::Visible);
        Layout::Muted("Replace removes them; Keep Both lets the fields overlap like a union. " + ShortcutLabel(Command::UndoStructureEdit) + " undoes either.",
            Layout::Overflow::Visible);
        std::optional<std::optional<Table::FieldOverlap>> chosen;
        {
            Layout::Row buttons("##offsetchoice", { Layout::Size::Fit(), Layout::Size::Fit(), Layout::Size::Fit() });
            buttons.Cell([&]() { if (Layout::Button("Replace", Layout::ButtonKind::Accent)) chosen = Table::FieldOverlap::Replace; });
            buttons.Cell([&]() { if (Layout::Button("Keep Both")) chosen = Table::FieldOverlap::Keep; });
            buttons.Cell([&]() { if (Layout::Button("Cancel")) chosen = std::optional<Table::FieldOverlap>(); });
        }
        if (!chosen && ImGui::IsKeyPressed(ImGuiKey_Escape, false))
            chosen = std::optional<Table::FieldOverlap>();
        if (chosen)
        {
            if (*chosen)
                m_deferred.push_back([this, move, choice = **chosen]() { ApplyOffsetMove(move, choice); });
            m_offsetMove.reset();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    void StructureWindow::FieldMenu(Table::StructDefinition& definition, Table::StructField& field, const std::vector<std::uint64_t>& addresses, const std::string& path)
    {
        const int pointerSize = m_engine.HasProcess() ? m_engine.Process()->PointerSize() : 8;
        const std::uint64_t address = m_menuColumn < addresses.size() ? addresses[m_menuColumn] : 0;
        const bool multi = m_selected.size() > 1 && m_selected.count(path) > 0;
        const auto item = [&](const char* label, Command command, bool enabled = true)
            {
                if (CommandItem(label, command, false, enabled))
                    RunFieldCommand(command, definition, field, address, path, pointerSize, m_menuColumn);
            };
        if (multi)
            ImGui::TextDisabled("%zu fields selected", m_selected.size());
        else
            ImGui::TextDisabled("%s", field.Name.c_str());
        ImGui::Separator();
        item(ICON_FA_EDIT "  Change the Value", Command::ChangeFieldValue, address != 0 && m_engine.HasProcess());
        item(ICON_FA_I_CURSOR "  Rename", Command::RenameField);
        item(ICON_FA_ARROWS_ALT_V "  Change the Offset", Command::ChangeFieldOffset, !multi);
        if (ImGui::MenuItem(ICON_FA_COPY "  Copy the Address", nullptr, false, address != 0))
            ImGui::SetClipboardText(Hex(address).c_str());
        ImGui::Separator();
        const std::string copyLabel = multi ? ICON_FA_COPY "  Copy " + std::to_string(m_selected.size()) + " Fields" : std::string(ICON_FA_COPY "  Copy Field");
        item(copyLabel.c_str(), Command::CopyFields);
        const char* clipboard = ImGui::GetClipboardText();
        const bool pasteable = clipboard && std::string_view(clipboard).find("<Element") != std::string_view::npos;
        // The field under the menu is where the paste goes, also when another one was selected last.
        if (CommandItem(ICON_FA_PASTE "  Paste Fields Here", Command::PasteFields, false, pasteable))
        {
            m_selectAnchor = path;
            QueuePaste(false);
        }
        if (CommandItem(ICON_FA_PASTE "  Paste Fields at Their Offsets", Command::PasteFieldsInPlace, false, pasteable))
        {
            m_selectAnchor = path;
            QueuePaste(true);
        }
        ImGui::Separator();
        if (ImGui::BeginMenu(ICON_FA_EXCHANGE_ALT "  Type"))
        {
            std::vector<std::uint8_t> sample(64);
            const bool sampled = address != 0 && m_engine.HasProcess() && m_engine.Process()->Read(address, sample.data(), sample.size()) >= 8;
            const auto preview = [&](const Table::StructField& probe) -> std::string
                {
                    if (!sampled)
                        return {};
                    const std::size_t size = static_cast<std::size_t>(std::clamp(probe.Size, 1, static_cast<int>(sample.size())));
                    std::string text;
                    if (probe.Type == Scan::ValueType::Pointer)
                    {
                        std::uint64_t value = 0;
                        std::memcpy(&value, sample.data(), static_cast<std::size_t>(pointerSize));
                        const std::string described = m_engine.Describe(value);
                        text = "-> " + (described != Hex(value) ? described : Hex(value));
                        if (!(value >= 0x10000 && m_engine.Process()->RegionAt(value).value_or(Target::RegionInfo{}).Committed()))
                            text = Hex(value) + " (not mapped)";
                    }
                    else
                    {
                        text = FieldText(probe, std::span<const std::uint8_t>(sample.data(), size), address, pointerSize);
                    }
                    if (text.size() > 28)
                        text = text.substr(0, 27) + "\xE2\x80\xA6";
                    return text;
                };
            const Scan::TypeChoice current = field.CustomType.empty() ? Scan::TypeChoice{ Scan::ScanKind::Single, field.Type, {} }
                                                                      : Scan::TypeChoice{ Scan::ScanKind::Custom, field.Type, field.CustomType };
            const std::vector<Scan::TypeSection> sections = Scan::TypeCatalog({ .Types = kFieldTypes, .PointerSize = pointerSize, .Customs = CustomTypes(m_engine.Lua()) });
            const auto shownFor = [&](const Scan::TypeEntry& entry) -> std::string
                {
                    const Scan::ValueType type = entry.Choice.Type;
                    if (entry.Choice.Kind != Scan::ScanKind::Single)
                        return entry.Detail;
                    if (type == Scan::ValueType::Binary)
                        return {};
                    Table::StructField probe = field;
                    probe.CustomType.clear();
                    probe.ChildStructure.clear();
                    probe.Type = type;
                    probe.Size = SizeOf(type, pointerSize, type == Scan::ValueType::String || type == Scan::ValueType::ByteArray ? std::max(field.Size, 16) : field.Size);
                    if (type == Scan::ValueType::Pointer)
                        probe.Display = Table::FieldDisplay::Hex;
                    else if ((probe.Display == Table::FieldDisplay::Binary && type != Scan::ValueType::Binary) || field.Type == Scan::ValueType::Pointer)
                        probe.Display = Table::FieldDisplay::Signed;
                    return preview(probe);
                };
            const Scan::TypeEntry* picked = TypeMenuItems(sections, Embedded(field) ? nullptr : &current, shownFor, m_engine.Options().TypeSubmenus);
            if (picked && picked->Choice.Kind == Scan::ScanKind::Custom)
            {
                if (const Lua::CustomType* custom = m_engine.Lua().FindCustomType(picked->Choice.Custom))
                {
                    EditFields(definition, "Change Type", [&]()
                        {
                            if (Embedded(field))
                                field.ChildStructure.clear();
                            field.CustomType = custom->Name;
                            field.Type = Scan::ValueType::ByteArray;
                            field.Size = custom->ByteCount();
                        });
                }
            }
            else if (picked)
            {
                const Scan::ValueType type = picked->Choice.Type;
                std::vector<Table::StructField> before = definition.Fields;
                if (Embedded(field))
                    field.ChildStructure.clear();
                field.CustomType.clear();
                field.Type = type;
                field.Size = SizeOf(type, pointerSize, field.Size);
                if (type == Scan::ValueType::Pointer)
                    field.Display = Table::FieldDisplay::Hex;
                if (type == Scan::ValueType::Binary)
                {
                    field.BitStart = std::clamp(field.BitStart, 0, 63);
                    field.BitLength = std::clamp(field.BitLength, 1, 64 - field.BitStart);
                    field.Size = Table::BitFieldSize(field.BitStart, field.BitLength);
                    field.Display = Table::FieldDisplay::Binary;
                }
                else if (field.Display == Table::FieldDisplay::Binary && !IsWholeNumber(type))
                {
                    field.Display = Table::FieldDisplay::Unsigned;
                }
                if (definition.Fields != before)
                {
                    m_history.Record(definition.Name, std::move(before), definition.Fields, "Change Type");
                    m_engine.Table().Touch();
                }
            }
            if (field.CustomType.empty() && (field.Type == Scan::ValueType::String || field.Type == Scan::ValueType::ByteArray))
            {
                ImGui::Separator();
                ImGui::SetNextItemWidth(Px(80.0f));
                int length = field.Size;
                // Typed digit by digit, the length is one undo step per field.
                if (ImGui::InputInt("Length", &length))
                    EditFields(definition, "Change Length", [&]() { field.Size = std::clamp(length, 1, Table::kMaxFieldBytes); }, "length " + path);
                bool unicode = field.Unicode;
                if (field.Type == Scan::ValueType::String && ImGui::MenuItem("UTF-16", nullptr, &unicode))
                    EditFields(definition, "Change Type", [&]() { field.Unicode = unicode; });
            }
            if (field.CustomType.empty() && field.Type == Scan::ValueType::Binary)
            {
                ImGui::Separator();
                int start = field.BitStart;
                int length = field.BitLength;
                ImGui::SetNextItemWidth(Px(80.0f));
                const bool startChanged = ImGui::InputInt("Start bit", &start);
                ImGui::SetNextItemWidth(Px(80.0f));
                const bool lengthChanged = ImGui::InputInt("Bit count", &length);
                if (startChanged || lengthChanged)
                {
                    EditFields(definition, "Change Bits", [&]()
                        {
                            field.BitStart = std::clamp(start, 0, 63);
                            field.BitLength = std::clamp(length, 1, 64 - field.BitStart);
                            field.Size = Table::BitFieldSize(field.BitStart, field.BitLength);
                        }, "bits " + path);
                }
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu(ICON_FA_HASHTAG "  Show As"))
        {
            const auto show = [&](const char* label, Table::FieldDisplay display)
                {
                    if (ImGui::MenuItem(label, nullptr, field.Display == display) && field.Display != display)
                        EditFields(definition, "Show As", [&]() { field.Display = display; });
                };
            show("Unsigned", Table::FieldDisplay::Unsigned);
            show("Signed", Table::FieldDisplay::Signed);
            show("Hexadecimal", Table::FieldDisplay::Hex);
            if (field.CustomType.empty() && IsWholeNumber(field.Type))
                show("Binary", Table::FieldDisplay::Binary);
            ImGui::EndMenu();
        }
        if (field.Type == Scan::ValueType::Pointer && ImGui::BeginMenu(ICON_FA_LINK "  Points to Structure"))
        {
            for (const auto& item : m_engine.Structures().Items)
            {
                if (ImGui::MenuItem(item->Name.c_str(), nullptr, item->Name == field.ChildStructure))
                    EditFields(definition, "Points to Structure", [&]() { field.ChildStructure = item->Name; });
            }
            if (!field.ChildStructure.empty())
            {
                ImGui::Separator();
                int into = field.ChildStructStart;
                ImGui::SetNextItemWidth(Px(100.0f));
                if (ImGui::InputScalar("Offset Into", ImGuiDataType_S32, &into, nullptr, nullptr, "%X", ImGuiInputTextFlags_CharsHexadecimal))
                    EditFields(definition, "Change Offset Into", [&]() { field.ChildStructStart = std::clamp(into, -Table::kMaxFieldOffset, Table::kMaxFieldOffset); }, "into " + path);
                ItemTooltip("How many bytes into the structure the pointer lands (Cheat Engine's ChildStructStart), in hex.");
            }
            ImGui::EndMenu();
        }
        ImGui::Separator();
        const bool compared = addresses.size() > 1;
        if (compared)
        {
            const std::string everyLabel = multi ? ICON_FA_PLUS "  Add all values of " + std::to_string(m_selected.size()) + " fields to the address list" : std::string(ICON_FA_PLUS "  Add All Values to the Address List");
            if (CommandItem(everyLabel.c_str(), Command::FieldToAddressList))
                AddToAddressList(path, {});
            ItemTooltip("The value at each of the compared addresses, under a header with the name of the field.");
        }
        ImGui::BeginDisabled(address == 0);
        const std::string addLabel = multi ? ICON_FA_PLUS "  Add " + std::to_string(m_selected.size()) + " fields to the address list" : std::string(ICON_FA_PLUS "  Add to the Address List");
        if (!compared)
            item(addLabel.c_str(), Command::FieldToAddressList);
        else if (ImGui::MenuItem(addLabel.c_str()))
            AddToAddressList(path, m_menuColumn);
        item(ICON_FA_MEMORY "  Browse This Memory", Command::BrowseField);
        if (field.Type == Scan::ValueType::Pointer)
            item(ICON_FA_ARROW_RIGHT "  Browse the Memory It Points To", Command::BrowseFieldPointer);
        item(ICON_FA_EYE "  Find Out What Accesses This Field", Command::FieldAccesses);
        item(ICON_FA_PEN "  Find Out What Writes to This Field", Command::FieldWrites);
        ImGui::EndDisabled();
        ImGui::Separator();
        item(ICON_FA_PLUS "  Insert 4 Bytes After", Command::InsertField);
        const std::string deleteLabel = multi ? ICON_FA_TRASH "  Delete " + std::to_string(m_selected.size()) + " fields" : std::string(ICON_FA_TRASH "  Delete Field");
        if (DangerCommandItem(deleteLabel.c_str(), Command::DeleteField))
            RunFieldCommand(Command::DeleteField, definition, field, address, path, pointerSize);
    }
}
