#include "Target/Mono.h"

#include "Target/Process.h"

#include <algorithm>
#include <cstring>

#include <windows.h>

namespace Manifold::Target
{
    namespace
    {
        constexpr std::size_t kArgsSize = 0x10000;
        constexpr int kMaxMembers = 4096;
        constexpr std::uint32_t kFieldStatic = 0x10;
        constexpr std::uint32_t kFieldLiteral = 0x40;
        constexpr std::uint32_t kMethodStatic = 0x10;

        std::uint64_t LoadPointer(const std::uint8_t* bytes, std::size_t pointer)
        {
            std::uint64_t value = 0;
            std::memcpy(&value, bytes, std::min<std::size_t>(pointer, sizeof(value)));
            return value;
        }

        void AddEnumValue(MonoClassLayout& layout, const MonoMember& member)
        {
            std::int64_t value = 0;
            std::memcpy(&value, member.LiteralBytes.data(), std::min<std::size_t>(8, member.LiteralBytes.size()));
            const int size = static_cast<int>(member.LiteralBytes.size());
            if (size < 8 && (member.Type.ValueCode == MonoTypeCode::I1 || member.Type.ValueCode == MonoTypeCode::I2 || member.Type.ValueCode == MonoTypeCode::I4))
                value = (value << (64 - size * 8)) >> (64 - size * 8);
            layout.EnumValues.push_back({ value, member.Name });
        }
    }

    std::shared_ptr<Process> MonoBridge::Proc() const
    {
        std::lock_guard lock(m_lock);
        return m_process;
    }

    std::optional<std::uint64_t> MonoBridge::Call(const char* function, std::uint64_t a0, std::uint64_t a1, std::uint64_t a2, std::uint64_t a3)
    {
        std::string translated;
        if (const std::string_view name(function); name.starts_with("mono_") && IsIl2Cpp())
        {
            translated = name == "mono_class_from_mono_type" ? "il2cpp_class_from_type"
                       : name == "mono_array_element_size" ? "il2cpp_class_array_element_size"
                       : "il2cpp_" + std::string(name.substr(5));
            function = translated.c_str();
        }
        std::lock_guard lock(m_lock);
        if (!m_present)
            return std::nullopt;
        return CallFn(function, a0, a1, a2, a3);
    }

    std::string MonoBridge::CallText(const char* function, std::uint64_t handle)
    {
        const auto pointer = Call(function, handle);
        if (!pointer || !*pointer)
            return {};
        return m_call.ReadCString(*pointer);
    }

    std::string MonoBridge::TypeName(std::uint64_t type)
    {
        const auto text = Call("mono_type_get_name", type);
        if (!text || !*text)
            return {};
        std::string name = m_call.ReadCString(*text);
        Call("mono_free", *text);
        return name;
    }

    bool MonoBridge::TypeCacheCurrent()
    {
        const std::uint64_t generation = m_generation.load();
        if (m_typesGeneration == generation)
            return true;
        m_types.clear();
        m_typeClassNames.clear();
        m_layouts.clear();
        m_typesGeneration = generation;
        return false;
    }

    std::uint64_t MonoBridge::FailedCalls()
    {
        std::lock_guard lock(m_lock);
        return m_failedCalls;
    }

    MonoTypeInfo MonoBridge::TypeInfo(std::uint64_t type)
    {
        if (!type)
            return {};
        const std::uint64_t generation = m_generation.load();
        {
            std::lock_guard lock(m_typeLock);
            TypeCacheCurrent();
            if (const auto found = m_types.find(type); found != m_types.end())
                return found->second;
        }
        const std::uint64_t failures = FailedCalls();
        const auto process = Proc();
        const int pointer = process ? process->PointerSize() : 8;
        MonoTypeInfo info;
        info.Code = static_cast<int>(Call("mono_type_get_type", type).value_or(0) & 0xFF);
        info.ValueCode = info.Code;
        info.Class = Call("mono_class_from_mono_type", type).value_or(0);
        info.Name = TypeName(type);
        if (MonoPrimitiveSize(info.Code, 8) > 0)
        {
            info.ValueType = true;
            info.Size = MonoPrimitiveSize(info.Code, pointer);
        }
        else if ((info.Code == MonoTypeCode::ValueType || info.Code == MonoTypeCode::GenericInst) && info.Class &&
                 (Call("mono_class_is_valuetype", info.Class).value_or(0) & 0xFF))
        {
            info.ValueType = true;
            if (Call("mono_class_is_enum", info.Class).value_or(0) & 0xFF)
            {
                info.Enum = true;
                if (const auto base = Call("mono_class_enum_basetype", info.Class); base && *base)
                    info.ValueCode = static_cast<int>(Call("mono_type_get_type", *base).value_or(MonoTypeCode::I4) & 0xFF);
                else
                    info.ValueCode = MonoTypeCode::I4;
                info.Size = std::max(1, MonoPrimitiveSize(info.ValueCode, pointer));
            }
            else
            {
                const std::int64_t size = static_cast<std::int32_t>(Call("mono_class_value_size", info.Class, 0).value_or(0) & 0xFFFFFFFFu);
                info.Size = static_cast<int>(std::clamp<std::int64_t>(size, 1, 4096));
            }
        }
        else if (info.Code == MonoTypeCode::Void)
            info.Size = 0;
        const bool complete = FailedCalls() == failures;
        std::lock_guard lock(m_typeLock);
        if (complete && TypeCacheCurrent() && m_generation.load() == generation)
            m_types[type] = info;
        return info;
    }

    std::string MonoBridge::ClassName(std::uint64_t klass)
    {
        if (!klass)
            return {};
        {
            std::lock_guard lock(m_lock);
            if (const auto found = m_handleIndex.find(klass); found != m_handleIndex.end())
                return m_classes[static_cast<std::size_t>(found->second)].FullName();
        }
        const std::uint64_t generation = m_generation.load();
        {
            std::lock_guard lock(m_typeLock);
            TypeCacheCurrent();
            if (const auto found = m_typeClassNames.find(klass); found != m_typeClassNames.end())
                return found->second;
        }
        const std::uint64_t failures = FailedCalls();
        std::string name;
        if (const auto type = Call("mono_class_get_type", klass); type && *type)
            name = TypeName(*type);
        if (name.empty())
        {
            const std::string space = CallText("mono_class_get_namespace", klass);
            name = CallText("mono_class_get_name", klass);
            if (!space.empty())
                name = space + "." + name;
        }
        const bool complete = FailedCalls() == failures;
        std::lock_guard lock(m_typeLock);
        if (complete && TypeCacheCurrent() && m_generation.load() == generation)
            m_typeClassNames[klass] = name;
        return name;
    }

    std::uint64_t MonoBridge::ObjectClass(std::uint64_t address)
    {
        std::lock_guard lock(m_lock);
        if (!m_present || !m_process || !address || !ResolveHead(address, true))
            return 0;
        return ClassHandleAt(address);
    }

    std::vector<std::string> MonoBridge::LayoutChain(std::uint64_t klass)
    {
        std::vector<std::string> chain;
        std::uint64_t current = klass;
        for (int depth = 0; current && depth < 48; ++depth)
        {
            chain.push_back(ClassName(current));
            current = Call("mono_class_get_parent", current).value_or(0);
        }
        return chain;
    }

    std::vector<std::uint64_t> MonoBridge::DrainList(const char* function, std::uint64_t object)
    {
        std::vector<std::uint64_t> out;
        std::vector<RemoteCall::DrainItem> items;
        {
            std::lock_guard lock(m_lock);
            const std::uint64_t address = m_present ? Fn(function) : 0;
            if (!address)
                return out;
            if (!m_call.Drain(address, object, items, RemoteCall::kNoPeek, 0, static_cast<std::size_t>(kMaxMembers)))
            {
                ++m_failedCalls;
                return out;
            }
        }
        out.reserve(items.size());
        for (const RemoteCall::DrainItem& item : items)
            out.push_back(item.Item);
        return out;
    }

    std::shared_ptr<const MonoClassLayout> MonoBridge::LayoutOf(std::uint64_t klass, bool fresh)
    {
        if (!klass)
            return nullptr;
        const std::uint64_t generation = m_generation.load();
        if (!fresh)
        {
            std::lock_guard lock(m_typeLock);
            TypeCacheCurrent();
            if (const auto found = m_layouts.find(klass); found != m_layouts.end())
                return found->second;
        }
        const std::uint64_t failures = FailedCalls();
        std::shared_ptr<const MonoClassLayout> layout = ReadLayout(klass);
        const bool complete = FailedCalls() == failures;
        std::lock_guard lock(m_typeLock);
        if (layout->Klass && complete && TypeCacheCurrent() && m_generation.load() == generation)
            m_layouts[klass] = layout;
        return layout;
    }

    std::shared_ptr<const MonoClassLayout> MonoBridge::ReadLayout(std::uint64_t klass, const LayoutAccess* access)
    {
        auto layout = std::make_shared<MonoClassLayout>();
        const auto process = Proc();
        if (!klass || !process)
            return layout;
        std::unique_lock<std::mutex> own;
        LayoutAccess fallback;
        if (!access)
        {
            own = std::unique_lock(m_layoutLock);
            fallback.Args = [this, process](std::size_t bytes) -> std::uint64_t
                {
                    if (!m_layoutArgs)
                        m_layoutArgs = process->Allocate(kArgsSize, PAGE_READWRITE).ValueOr(0);
                    const std::size_t aligned = (bytes + 15) & ~std::size_t(15);
                    if (!m_layoutArgs || m_layoutArgsUsed + aligned > kArgsSize)
                        return 0;
                    const std::uint64_t at = m_layoutArgs + m_layoutArgsUsed;
                    m_layoutArgsUsed += aligned;
                    return at;
                };
            access = &fallback;
        }
        const std::uint64_t failures = FailedCalls();
        layout->Klass = klass;
        layout->Name = ClassName(klass);
        if (const auto image = Call("mono_class_get_image", klass); image && *image)
            layout->Image = CallText("mono_image_get_name", *image);
        layout->TypeToken = static_cast<std::uint32_t>(Call("mono_class_get_type_token", klass).value_or(0) & 0xFFFFFFFFu);
        layout->Chain = LayoutChain(klass);
        const auto has = [&](const char* name) { return std::find(layout->Chain.begin(), layout->Chain.end(), name) != layout->Chain.end(); };
        layout->UnityObject = has("UnityEngine.Object");
        layout->GameObject = has("UnityEngine.GameObject");
        layout->Component = has("UnityEngine.Component");
        layout->Transform = has("UnityEngine.Transform");
        layout->Behaviour = has("UnityEngine.Behaviour");
        layout->ValueType = (Call("mono_class_is_valuetype", klass).value_or(0) & 0xFF) != 0;
        layout->Enum = layout->ValueType && (Call("mono_class_is_enum", klass).value_or(0) & 0xFF) != 0;
        layout->Rank = static_cast<int>(Call("mono_class_get_rank", klass).value_or(0) & 0xFF);
        if (layout->Rank > 0)
        {
            if (const auto element = Call("mono_class_get_element_class", klass); element && *element)
                if (const auto type = Call("mono_class_get_type", *element); type && *type)
                    layout->Element = TypeInfo(*type);
            layout->ElementSize = static_cast<int>(Call("mono_array_element_size", klass).value_or(static_cast<std::uint64_t>(process->PointerSize())) & 0xFFFF);
        }
        if (FailedCalls() != failures)
            return layout;
        if (IsIl2Cpp())
            ReadIl2CppMembers(*layout, klass, *access);
        else
            ReadMonoMembers(*layout, klass, *access);
        if (own.owns_lock())
        {
            // ∑ A call that ran into the time limit still uses the page and keeps it.
            std::lock_guard lock(m_lock);
            if (m_call.Pending())
                m_layoutArgs = 0;
            m_layoutArgsUsed = 0;
        }
        return layout;
    }

    void MonoBridge::ReadMonoMembers(MonoClassLayout& layout, std::uint64_t klass, const LayoutAccess& access)
    {
        const auto process = Proc();
        if (!process)
            return;
        const auto exec = [&](const char* function, std::uint64_t a0 = 0, std::uint64_t a1 = 0, std::uint64_t a2 = 0, std::uint64_t a3 = 0)
            {
                return access.Exec ? access.Exec(function, a0, a1, a2, a3) : Call(function, a0, a1, a2, a3);
            };
        const auto args = [&](std::size_t bytes) { return access.Args ? access.Args(bytes) : 0; };
        std::uint64_t domain = 0;
        {
            std::lock_guard lock(m_lock);
            domain = m_domain;
        }
        const std::uint64_t iter = args(8);
        const std::uint64_t paramIter = args(8);
        const std::size_t pointer = static_cast<std::size_t>(process->PointerSize());
        const std::uint64_t names = args(8 * 64);
        const std::uint64_t literal = args(64);
        const std::uint64_t zero = 0;
        // ∑ No walk starts behind a failed call: a step that ran into the time limit still writes its place into the iterator.
        const std::uint64_t failures = FailedCalls();
        const auto reset = [&](std::uint64_t at) { return FailedCalls() == failures && process->Write(at, &zero, sizeof(zero)).Ok(); };
        std::uint64_t current = klass;
        for (int depth = 0; current && depth < 48 && iter; ++depth, current = Call("mono_class_get_parent", current).value_or(0))
        {
            const std::string declaring = ClassName(current);
            if (declaring == "System.Object" || declaring == "System.ValueType" || declaring == "System.Enum")
                break;
            std::string image;
            if (const auto owner = Call("mono_class_get_image", current); owner && *owner)
                image = CallText("mono_image_get_name", *owner);
            const auto token = [&](const char* function, std::uint64_t handle)
                {
                    return handle ? static_cast<std::uint32_t>(Call(function, handle).value_or(0) & 0xFFFFFFFFu) : 0u;
                };
            std::uint64_t vtable = 0;
            std::uint64_t staticData = 0;
            bool vtableRead = false;
            // ∑ mono_class_vtable and mono_field_static_get_value do not run a
            //   static constructor: observed on the Mono of Unity 6000.4 and on
            //   an old Unity mono.dll, where mono_runtime_class_init did. A
            //   class the game has not used yet reads zero.
            const auto statics = [&]
                {
                    if (!vtableRead)
                    {
                        vtableRead = true;
                        vtable = exec("mono_class_vtable", domain, current).value_or(0);
                        if (vtable)
                            staticData = exec("mono_vtable_get_static_field_data", vtable).value_or(0);
                    }
                };

            if (!reset(iter))
                return;
            for (int n = 0; n < kMaxMembers; ++n)
            {
                const auto field = Call("mono_class_get_fields", current, iter);
                if (!field || !*field)
                    break;
                MonoMember member;
                member.Kind = MonoMemberKind::Field;
                member.Handle = *field;
                member.Declaring = declaring;
                member.Image = image;
                member.Token = token("mono_class_get_field_token", *field);
                member.Name = CallText("mono_field_get_name", *field);
                const std::uint32_t flags = static_cast<std::uint32_t>(Call("mono_field_get_flags", *field).value_or(0) & 0xFFFFFFFFu);
                member.Static = (flags & kFieldStatic) != 0;
                member.Literal = (flags & kFieldLiteral) != 0;
                // ∑ Only making the vtable marks a thread static, by setting its offset to -1.
                if (member.Static)
                    statics();
                member.Offset = static_cast<int>(Call("mono_field_get_offset", *field).value_or(0) & 0xFFFFFFFFu);
                if (const auto type = Call("mono_field_get_type", *field); type && *type)
                    member.Type = TypeInfo(*type);
                if (member.Static)
                {
                    member.VTable = vtable;
                    member.StaticData = staticData;
                    if (member.Literal && vtable && literal && member.Type.Size <= 64)
                    {
                        std::uint8_t clear[64] = {};
                        process->Write(literal, clear, sizeof(clear));
                        if (exec("mono_field_static_get_value", vtable, *field, literal))
                        {
                            member.LiteralBytes.resize(member.Type.ValueType ? static_cast<std::size_t>(member.Type.Size) : pointer);
                            process->ReadExact(literal, member.LiteralBytes.data(), member.LiteralBytes.size());
                        }
                    }
                }
                if (layout.Enum && depth == 0)
                {
                    if (member.Literal && !member.LiteralBytes.empty())
                        AddEnumValue(layout, member);
                    if (!member.Static && member.Name == "value__")
                        continue;
                }
                layout.Members.push_back(std::move(member));
            }

            std::vector<std::string> propertyNames;
            if (!reset(iter))
                return;
            for (int n = 0; n < kMaxMembers; ++n)
            {
                const auto property = Call("mono_class_get_properties", current, iter);
                if (!property || !*property)
                    break;
                MonoMember member;
                member.Kind = MonoMemberKind::Property;
                member.Handle = *property;
                member.Declaring = declaring;
                member.Name = CallText("mono_property_get_name", *property);
                member.Getter = Call("mono_property_get_get_method", *property).value_or(0);
                member.Setter = Call("mono_property_get_set_method", *property).value_or(0);
                member.Image = image;
                member.GetterToken = token("mono_method_get_token", member.Getter);
                member.SetterToken = token("mono_method_get_token", member.Setter);
                propertyNames.push_back(member.Name);
                const std::uint64_t accessor = member.Getter ? member.Getter : member.Setter;
                if (!accessor)
                    continue;
                const auto signature = Call("mono_method_signature", accessor);
                if (!signature || !*signature)
                    continue;
                const int count = static_cast<int>(Call("mono_signature_get_param_count", *signature).value_or(0) & 0xFFFFFFFFu);
                if (member.Getter)
                {
                    if (count != 0)
                        continue;  // an indexer
                    if (const auto type = Call("mono_signature_get_return_type", *signature); type && *type)
                        member.Type = TypeInfo(*type);
                }
                else
                {
                    if (count != 1)
                        continue;
                    if (!reset(paramIter))
                        return;
                    if (const auto type = Call("mono_signature_get_params", *signature, paramIter); type && *type)
                        member.Type = TypeInfo(*type);
                }
                const std::uint32_t flags = static_cast<std::uint32_t>(Call("mono_method_get_flags", accessor, 0).value_or(0) & 0xFFFFFFFFu);
                member.Static = (flags & kMethodStatic) != 0;
                layout.Members.push_back(std::move(member));
            }

            if (!reset(iter))
                return;
            for (int n = 0; n < kMaxMembers; ++n)
            {
                const auto method = Call("mono_class_get_methods", current, iter);
                if (!method || !*method)
                    break;
                MonoMember member;
                member.Kind = MonoMemberKind::Method;
                member.Handle = *method;
                member.Declaring = declaring;
                member.Image = image;
                member.Token = token("mono_method_get_token", *method);
                member.Name = CallText("mono_method_get_name", *method);
                if (member.Name == ".ctor" || member.Name == ".cctor")
                    continue;
                // Property accessors show as the property, not as methods.
                if (member.Name.size() > 4 && (member.Name.rfind("get_", 0) == 0 || member.Name.rfind("set_", 0) == 0) &&
                    std::find(propertyNames.begin(), propertyNames.end(), member.Name.substr(4)) != propertyNames.end())
                    continue;
                const std::uint32_t flags = static_cast<std::uint32_t>(Call("mono_method_get_flags", *method, 0).value_or(0) & 0xFFFFFFFFu);
                member.Static = (flags & kMethodStatic) != 0;
                const auto signature = Call("mono_method_signature", *method);
                if (signature && *signature)
                {
                    if (const auto type = Call("mono_signature_get_return_type", *signature); type && *type)
                        member.Type = TypeInfo(*type);
                    const int count = static_cast<int>(Call("mono_signature_get_param_count", *signature).value_or(0) & 0xFFFFFFFFu);
                    if (!reset(paramIter))
                        return;
                    for (int p = 0; p < count && p < 64; ++p)
                    {
                        const auto type = Call("mono_signature_get_params", *signature, paramIter);
                        if (!type || !*type)
                            break;
                        member.Params.push_back(TypeInfo(*type));
                    }
                    if (names && count > 0 && count <= 64)
                    {
                        std::vector<std::uint8_t> raw(static_cast<std::size_t>(count) * pointer, 0);
                        process->Write(names, raw.data(), raw.size());
                        Call("mono_method_get_param_names", *method, names);
                        process->ReadExact(names, raw.data(), raw.size());
                        for (std::size_t p = 0; p < static_cast<std::size_t>(count); ++p)
                        {
                            const std::uint64_t text = LoadPointer(raw.data() + p * pointer, pointer);
                            member.ParamNames.push_back(text ? m_call.ReadCString(text, 128) : std::string());
                        }
                    }
                }
                layout.Members.push_back(std::move(member));
            }
        }
    }

    void MonoBridge::ReadIl2CppMembers(MonoClassLayout& layout, std::uint64_t klass, const LayoutAccess& access)
    {
        const auto process = Proc();
        if (!process)
            return;
        const std::size_t pointer = static_cast<std::size_t>(process->PointerSize());
        const std::uint64_t literal = access.Args ? access.Args(64) : 0;
        bool staticGetValue = false;
        {
            std::lock_guard lock(m_lock);
            staticGetValue = Fn("il2cpp_field_static_get_value") != 0;
        }
        const auto flagsOf = [&](std::uint64_t method)
            {
                return static_cast<std::uint32_t>(Call("il2cpp_method_get_flags", method, 0).value_or(0) & 0xFFFFFFFFu);
            };
        const auto parameter = [&](std::uint64_t method, int index)
            {
                MonoTypeInfo info;
                if (const auto type = Call("il2cpp_method_get_param", method, static_cast<std::uint64_t>(index)); type && *type)
                    info = TypeInfo(*type);
                if (!info.Name.empty() && info.Name.back() == '&')
                {
                    info.Code = MonoTypeCode::ByRef;
                    info.ValueCode = MonoTypeCode::ByRef;
                    info.ValueType = false;
                    info.Enum = false;
                    info.Size = static_cast<int>(pointer);
                }
                return info;
            };
        std::uint64_t current = klass;
        for (int depth = 0; current && depth < 48; ++depth, current = Call("mono_class_get_parent", current).value_or(0))
        {
            const std::string declaring = ClassName(current);
            if (declaring == "System.Object" || declaring == "System.ValueType" || declaring == "System.Enum")
                break;
            const std::uint64_t staticData = Call("il2cpp_class_get_static_field_data", current).value_or(0);

            for (const std::uint64_t field : DrainList("il2cpp_class_get_fields", current))
            {
                MonoMember member;
                member.Kind = MonoMemberKind::Field;
                member.Handle = field;
                member.Declaring = declaring;
                member.Name = CallText("il2cpp_field_get_name", field);
                const std::uint32_t flags = static_cast<std::uint32_t>(Call("il2cpp_field_get_flags", field).value_or(0) & 0xFFFFFFFFu);
                member.Static = (flags & kFieldStatic) != 0;
                member.Literal = (flags & kFieldLiteral) != 0;
                member.Offset = static_cast<std::int32_t>(Call("il2cpp_field_get_offset", field).value_or(0) & 0xFFFFFFFFu);
                if (const auto type = Call("il2cpp_field_get_type", field); type && *type)
                    member.Type = TypeInfo(*type);
                if (member.Static)
                {
                    member.StaticData = staticData;
                    member.VTable = current;
                }
                if (layout.Enum && depth == 0)
                {
                    if (member.Literal && literal && member.Type.Size <= 8 && staticGetValue)
                    {
                        const std::uint8_t clear[8] = {};
                        process->Write(literal, clear, sizeof(clear));
                        if (Call("il2cpp_field_static_get_value", field, literal))
                        {
                            member.LiteralBytes.resize(static_cast<std::size_t>(std::max(1, member.Type.Size)));
                            process->ReadExact(literal, member.LiteralBytes.data(), member.LiteralBytes.size());
                            AddEnumValue(layout, member);
                        }
                    }
                    if (!member.Static && member.Name == "value__")
                        continue;
                }
                layout.Members.push_back(std::move(member));
            }

            std::vector<std::string> propertyNames;
            for (const std::uint64_t property : DrainList("il2cpp_class_get_properties", current))
            {
                MonoMember member;
                member.Kind = MonoMemberKind::Property;
                member.Handle = property;
                member.Declaring = declaring;
                member.Name = CallText("il2cpp_property_get_name", property);
                member.Getter = Call("il2cpp_property_get_get_method", property).value_or(0);
                member.Setter = Call("il2cpp_property_get_set_method", property).value_or(0);
                propertyNames.push_back(member.Name);
                const std::uint64_t accessor = member.Getter ? member.Getter : member.Setter;
                if (!accessor)
                    continue;
                const int count = static_cast<int>(Call("il2cpp_method_get_param_count", accessor).value_or(0) & 0xFFFFu);
                if (member.Getter)
                {
                    if (count != 0)
                        continue;
                    if (const auto type = Call("il2cpp_method_get_return_type", accessor); type && *type)
                        member.Type = TypeInfo(*type);
                }
                else
                {
                    if (count != 1)
                        continue;
                    member.Type = parameter(accessor, 0);
                }
                member.Static = (flagsOf(accessor) & kMethodStatic) != 0;
                layout.Members.push_back(std::move(member));
            }

            for (const std::uint64_t method : DrainList("il2cpp_class_get_methods", current))
            {
                MonoMember member;
                member.Kind = MonoMemberKind::Method;
                member.Handle = method;
                member.Declaring = declaring;
                member.Name = CallText("il2cpp_method_get_name", method);
                if (member.Name == ".ctor" || member.Name == ".cctor")
                    continue;
                if (member.Name.size() > 4 && (member.Name.rfind("get_", 0) == 0 || member.Name.rfind("set_", 0) == 0) &&
                    std::find(propertyNames.begin(), propertyNames.end(), member.Name.substr(4)) != propertyNames.end())
                    continue;
                member.Static = (flagsOf(method) & kMethodStatic) != 0;
                if (const auto type = Call("il2cpp_method_get_return_type", method); type && *type)
                    member.Type = TypeInfo(*type);
                const int count = static_cast<int>(Call("il2cpp_method_get_param_count", method).value_or(0) & 0xFFFFu);
                for (int p = 0; p < count && p < 64; ++p)
                {
                    member.Params.push_back(parameter(method, p));
                    const auto name = Call("il2cpp_method_get_param_name", method, static_cast<std::uint64_t>(p));
                    member.ParamNames.push_back(name && *name ? m_call.ReadCString(*name, 128) : std::string());
                }
                layout.Members.push_back(std::move(member));
            }
        }
    }
}
