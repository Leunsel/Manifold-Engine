#include "Lua/LuaMonoArea.h"

#include "App/Engine.h"
#include "Core/Text.h"
#include "Lua/LuaArgs.h"
#include "Target/Mono.h"
#include "Target/Process.h"

#include "lua.hpp"

#include <algorithm>
#include <cstring>

namespace Manifold::Lua
{
    namespace
    {
        using Target::MonoBridge;
        using Target::MonoClassLayout;
        using Target::MonoMember;
        using Target::MonoMemberKind;
        using Target::MonoTypeInfo;

        constexpr std::size_t kMaxText = 1u << 20;

        bool IsReference(int code)
        {
            return code == 0x12 || code == 0x0E || code == 0x1C || code == 0x1D || code == 0x14 || code == 0x15;
        }

        // The bridge when a Mono or IL2CPP runtime is loaded in it, else the reason.
        MonoBridge* Bridge(lua_State* state, Status& error)
        {
            Engine& engine = Owner(state);
            if (!engine.HasProcess())
            {
                error = Status::Fail(ErrorCode::NoProcess);
                return nullptr;
            }
            MonoBridge& mono = engine.Mono();
            if (mono.Present() && mono.IsClr())
            {
                error = Status::Fail(ErrorCode::MonoWrongRuntime, ": this game runs .NET (use manifold.dotnet)");
                return nullptr;
            }
            if (!mono.Present())
            {
                error = Status::Fail(ErrorCode::MonoNotLoaded);
                return nullptr;
            }
            return &mono;
        }

        void SetInteger(lua_State* state, const char* key, std::uint64_t value)
        {
            lua_pushinteger(state, static_cast<lua_Integer>(value));
            lua_setfield(state, -2, key);
        }

        void SetString(lua_State* state, const char* key, std::string_view value)
        {
            lua_pushlstring(state, value.data(), value.size());
            lua_setfield(state, -2, key);
        }

        void SetBoolean(lua_State* state, const char* key, bool value)
        {
            lua_pushboolean(state, value ? 1 : 0);
            lua_setfield(state, -2, key);
        }

        // name, type, typeCode (an enum's underlying code), and for a value
        // type its size and class handle.
        void SetType(lua_State* state, const MonoTypeInfo& type)
        {
            SetString(state, "type", type.Name);
            SetInteger(state, "typeCode", static_cast<std::uint64_t>(type.Enum ? type.ValueCode : type.Code));
            if (type.ValueType)
            {
                SetInteger(state, "valueSize", static_cast<std::uint64_t>(type.Size));
                if (type.Class)
                    SetInteger(state, "typeHandle", type.Class);
            }
        }

        // "Ns.Class:Name" -> ("Ns.Class", "Name").
        bool SplitMember(std::string_view text, std::string& owner, std::string& member)
        {
            const std::size_t colon = text.rfind(':');
            if (colon == std::string_view::npos || colon == 0 || colon + 1 >= text.size())
                return false;
            owner = std::string(text.substr(0, colon));
            member = std::string(text.substr(colon + 1));
            return true;
        }

        // A field by name, an auto-property's compiler-made backing field also
        // by the property's name.
        const MonoMember* FindField(const MonoClassLayout& layout, const std::string& name, bool isStatic)
        {
            const std::string backing = "<" + name + ">k__BackingField";
            for (const std::string* wanted : { &name, &backing })
            {
                const auto found = std::find_if(layout.Members.begin(), layout.Members.end(), [&](const MonoMember& member)
                    { return member.Kind == MonoMemberKind::Field && member.Static == isStatic && member.Name == *wanted; });
                if (found != layout.Members.end())
                    return &*found;
            }
            return nullptr;
        }

        bool Own(const MonoClassLayout& layout, const MonoMember& member)
        {
            return member.Declaring == layout.Name;
        }

        struct NamedClass
        {
            Target::MonoClass Info;
            std::shared_ptr<const MonoClassLayout> Layout;
        };

        std::optional<NamedClass> ClassNamed(MonoBridge& mono, const std::string& name)
        {
            auto info = mono.ClassDetails(name);
            if (!info || !info->Handle)
                return std::nullopt;
            auto layout = mono.LayoutOf(info->Handle);
            if (!layout || !layout->Klass)
                return std::nullopt;
            return NamedClass{ std::move(*info), std::move(layout) };
        }

        void PushStatic(lua_State* state, const MonoMember& member)
        {
            lua_createtable(state, 0, 6);
            SetString(state, "name", member.Name);
            SetType(state, member.Type);
            if (member.Literal)
                SetBoolean(state, "literal", true);
            else if (member.StaticData && member.Offset >= 0)
                SetInteger(state, "address", member.StaticData + static_cast<std::uint64_t>(member.Offset));
        }

        void PushStatics(lua_State* state, const MonoClassLayout& layout)
        {
            lua_createtable(state, 0, 0);
            lua_Integer row = 0;
            for (const MonoMember& member : layout.Members)
            {
                if (member.Kind != MonoMemberKind::Field || !member.Static || !Own(layout, member))
                    continue;
                PushStatic(state, member);
                lua_rawseti(state, -2, ++row);
            }
        }

        int Load(lua_State* state)
        {
            Engine& engine = Owner(state);
            if (!engine.HasProcess())
                return PushFailure(state, ErrorCode::NoProcess);
            MonoBridge& mono = engine.Mono();
            const auto wrong = [&] { return PushFailure(state, ErrorCode::MonoWrongRuntime, ": this game runs .NET (use manifold.dotnet)"); };
            if (!mono.Present())
            {
                if (MonoBridge::DetectRuntime(*engine.Process()) == Target::ManagedRuntime::Clr)
                    return wrong();
                const Status loaded = engine.Managed().Ensure();
                if (!loaded)
                    return PushFailure(state, loaded);
            }
            if (mono.IsClr())
                return wrong();
            lua_pushboolean(state, 1);
            return 1;
        }

        int Unload(lua_State* state)
        {
            Engine& engine = Owner(state);
            if (engine.Mono().Present() && !engine.Mono().IsClr())
                engine.Managed().Stop(true);
            lua_pushboolean(state, 1);
            return 1;
        }

        bool Loaded(Engine& engine)
        {
            return engine.HasProcess() && engine.Mono().Present() && !engine.Mono().IsClr();
        }

        int IsLoaded(lua_State* state)
        {
            lua_pushboolean(state, Loaded(Owner(state)) ? 1 : 0);
            return 1;
        }

        int StatusOf(lua_State* state)
        {
            Engine& engine = Owner(state);
            MonoBridge& mono = engine.Mono();
            const bool loaded = Loaded(engine);
            const Target::ManagedRuntime detected = engine.HasProcess() ? MonoBridge::DetectRuntime(*engine.Process()) : Target::ManagedRuntime::None;
            lua_createtable(state, 0, 9);
            SetBoolean(state, "loaded", loaded);
            SetBoolean(state, "detected", loaded || detected == Target::ManagedRuntime::Mono || detected == Target::ManagedRuntime::Il2Cpp);
            if (loaded)
            {
                SetString(state, "runtime", mono.IsIl2Cpp() ? "il2cpp" : "mono");
                SetString(state, "module", mono.Module());
                SetInteger(state, "classes", mono.ClassCount());
                SetInteger(state, "pointerSize", static_cast<std::uint64_t>(engine.Process()->PointerSize()));
                SetBoolean(state, "dumper", mono.ManagedDumperUsed());
                SetInteger(state, "processId", static_cast<std::uint64_t>(Raw(engine.Process()->Id())));
                SetInteger(state, "generation", mono.Generation());
            }
            return 1;
        }

        int Classes(lua_State* state)
        {
            Status error;
            MonoBridge* mono = Bridge(state, error);
            if (!mono)
                return PushFailure(state, error);
            const std::string filter = luaL_optstring(state, 1, "");
            const std::vector<Target::MonoClass> classes = mono->Classes();
            lua_createtable(state, 0, 0);
            lua_Integer row = 0;
            for (const Target::MonoClass& info : classes)
            {
                const std::string full = info.FullName();
                if (!filter.empty() && !ContainsNoCase(full, filter))
                    continue;
                lua_createtable(state, 0, 5);
                SetString(state, "name", full);
                SetString(state, "namespace", info.Namespace);
                SetString(state, "image", info.Image);
                SetInteger(state, "handle", info.Handle);
                SetBoolean(state, "generic", info.Generic);
                lua_rawseti(state, -2, ++row);
            }
            return 1;
        }

        int ClassOf(lua_State* state)
        {
            Status error;
            MonoBridge* mono = Bridge(state, error);
            if (!mono)
                return PushFailure(state, error);
            const auto found = ClassNamed(*mono, luaL_checkstring(state, 1));
            if (!found)
            {
                lua_pushnil(state);
                return 1;
            }
            const Target::MonoClass& info = found->Info;
            const MonoClassLayout& layout = *found->Layout;
            lua_createtable(state, 0, 13);
            SetString(state, "name", info.FullName());
            SetString(state, "namespace", info.Namespace);
            SetString(state, "image", info.Image);
            if (layout.Chain.size() > 1)
                SetString(state, "parent", layout.Chain[1]);
            SetInteger(state, "handle", info.Handle);
            SetBoolean(state, "generic", info.Generic);
            SetBoolean(state, "valueType", layout.ValueType);
            SetBoolean(state, "enum", layout.Enum);

            lua_createtable(state, 0, 0);
            lua_Integer row = 0;
            for (const MonoMember& member : layout.Members)
            {
                if (member.Kind != MonoMemberKind::Field || member.Static || !Own(layout, member))
                    continue;
                lua_createtable(state, 0, 6);
                SetString(state, "name", member.Name);
                SetType(state, member.Type);
                SetInteger(state, "offset", static_cast<std::uint64_t>(member.Offset));
                lua_rawseti(state, -2, ++row);
            }
            lua_setfield(state, -2, "fields");

            PushStatics(state, layout);
            lua_setfield(state, -2, "statics");

            lua_createtable(state, 0, 0);
            row = 0;
            for (const MonoMember& member : layout.Members)
            {
                if (member.Kind != MonoMemberKind::Property || !Own(layout, member))
                    continue;
                lua_createtable(state, 0, 6);
                SetString(state, "name", member.Name);
                SetType(state, member.Type);
                SetBoolean(state, "static", member.Static);
                if (member.Getter)
                    SetInteger(state, "getter", member.Getter);
                if (member.Setter)
                    SetInteger(state, "setter", member.Setter);
                lua_rawseti(state, -2, ++row);
            }
            lua_setfield(state, -2, "properties");

            lua_createtable(state, 0, 0);
            row = 0;
            for (const MonoMember& member : layout.Members)
            {
                if (member.Kind != MonoMemberKind::Method || !Own(layout, member))
                    continue;
                lua_createtable(state, 0, 7);
                SetString(state, "name", member.Name);
                SetInteger(state, "handle", member.Handle);
                SetInteger(state, "token", member.Token);
                const auto compiled = std::find_if(info.Methods.begin(), info.Methods.end(), [&](const Target::MonoMethod& method) { return method.Handle == member.Handle; });
                if (compiled != info.Methods.end() && compiled->Address)
                    SetInteger(state, "address", compiled->Address);
                SetString(state, "returnType", member.Type.Name);
                SetBoolean(state, "static", member.Static);
                lua_createtable(state, static_cast<int>(member.Params.size()), 0);
                for (std::size_t p = 0; p < member.Params.size(); ++p)
                {
                    lua_createtable(state, 0, 2);
                    SetString(state, "name", p < member.ParamNames.size() ? member.ParamNames[p] : std::string());
                    SetString(state, "type", member.Params[p].Name);
                    lua_rawseti(state, -2, static_cast<lua_Integer>(p + 1));
                }
                lua_setfield(state, -2, "parameters");
                lua_rawseti(state, -2, ++row);
            }
            lua_setfield(state, -2, "methods");
            return 1;
        }

        template <class Body>
        int AddressQuery(lua_State* state, Body body)
        {
            Status error;
            MonoBridge* mono = Bridge(state, error);
            if (!mono)
                return PushFailure(state, error);
            const auto address = ResolveAddress(state, 1, error);
            if (!address)
                return PushFailure(state, error);
            return body(*mono, *address);
        }

        int ClassAt(lua_State* state)
        {
            return AddressQuery(state, [&](MonoBridge& mono, std::uint64_t address)
                {
                    const auto found = mono.ClassAt(address);
                    if (!found)
                    {
                        lua_pushnil(state);
                        return 1;
                    }
                    lua_createtable(state, 0, 3);
                    SetString(state, "class", found->Name);
                    SetInteger(state, "address", found->Base);
                    SetInteger(state, "offset", address - found->Base);
                    return 1;
                });
        }

        int Fields(lua_State* state)
        {
            return AddressQuery(state, [&](MonoBridge& mono, std::uint64_t address)
                {
                    const std::uint64_t klass = mono.ObjectClass(address);
                    const auto layout = klass ? mono.LayoutOf(klass) : nullptr;
                    if (!layout || !layout->Klass)
                        return PushFailure(state, ErrorCode::ClrNoMember, ": no Mono or IL2CPP object at " + Hex(address));
                    std::vector<const MonoMember*> fields;
                    for (const MonoMember& member : layout->Members)
                    {
                        if (member.Kind == MonoMemberKind::Field && !member.Static)
                            fields.push_back(&member);
                    }
                    std::stable_sort(fields.begin(), fields.end(), [](const MonoMember* a, const MonoMember* b) { return a->Offset < b->Offset; });
                    lua_createtable(state, static_cast<int>(fields.size()), 0);
                    for (std::size_t i = 0; i < fields.size(); ++i)
                    {
                        lua_createtable(state, 0, 7);
                        SetString(state, "name", fields[i]->Name);
                        SetType(state, fields[i]->Type);
                        SetInteger(state, "offset", static_cast<std::uint64_t>(fields[i]->Offset));
                        SetString(state, "declaring", fields[i]->Declaring);
                        lua_rawseti(state, -2, static_cast<lua_Integer>(i + 1));
                    }
                    return 1;
                });
        }

        int MethodAt(lua_State* state)
        {
            return AddressQuery(state, [&](MonoBridge& mono, std::uint64_t address)
                {
                    const auto name = mono.MethodNameAt(address);
                    const auto range = name ? mono.MethodRange(address) : std::nullopt;
                    if (!name || !range)
                    {
                        lua_pushnil(state);
                        return 1;
                    }
                    lua_createtable(state, 0, 3);
                    SetString(state, "name", *name);
                    SetInteger(state, "start", range->first);
                    SetInteger(state, "size", range->second - range->first);
                    return 1;
                });
        }

        int ArrayOf(lua_State* state)
        {
            return AddressQuery(state, [&](MonoBridge& mono, std::uint64_t address)
                {
                    const auto array = mono.ArrayAt(address);
                    if (!array)
                    {
                        lua_pushnil(state);
                        return 1;
                    }
                    std::string element = array->Element.TypeName;
                    if (element.empty())
                        element = array->Name.substr(0, array->Name.rfind('['));
                    lua_createtable(state, 0, 6);
                    SetInteger(state, "length", array->Length);
                    SetString(state, "elementClass", element);
                    SetInteger(state, "elementType", static_cast<std::uint64_t>(array->Element.EnumCode ? array->Element.EnumCode : array->Element.TypeCode));
                    SetInteger(state, "elementSize", static_cast<std::uint64_t>(array->ElementSize));
                    SetInteger(state, "data", address + static_cast<std::uint64_t>(array->DataOffset));
                    SetInteger(state, "rank", static_cast<std::uint64_t>(array->Rank));
                    return 1;
                });
        }

        template <class Body>
        int MemberQuery(lua_State* state, Body body)
        {
            Status error;
            MonoBridge* mono = Bridge(state, error);
            if (!mono)
                return PushFailure(state, error);
            return body(*mono, std::string(luaL_checkstring(state, 1)), std::string(luaL_checkstring(state, 2)));
        }

        int MethodAddress(lua_State* state)
        {
            return MemberQuery(state, [&](MonoBridge& mono, const std::string& klass, const std::string& method)
                {
                    if (const auto address = mono.AddressOf(klass + ":" + method); address && *address)
                        lua_pushinteger(state, static_cast<lua_Integer>(*address));
                    else
                        lua_pushnil(state);
                    return 1;
                });
        }

        int FieldOffset(lua_State* state)
        {
            return MemberQuery(state, [&](MonoBridge& mono, const std::string& klass, const std::string& field)
                {
                    const auto found = ClassNamed(mono, klass);
                    const MonoMember* member = found ? FindField(*found->Layout, field, false) : nullptr;
                    if (member)
                        lua_pushinteger(state, member->Offset);
                    else
                        lua_pushnil(state);
                    return 1;
                });
        }

        // A static field with its storage. Static storage appears once the
        // game has used the class, so a field without it is read again.
        const MonoMember* StaticField(MonoBridge& mono, NamedClass& found, const std::string& name)
        {
            const MonoMember* member = FindField(*found.Layout, name, true);
            if (member && !member->Literal && !member->StaticData)
            {
                found.Layout = mono.LayoutOf(found.Info.Handle, true);
                member = FindField(*found.Layout, name, true);
            }
            return member;
        }

        int Statics(lua_State* state)
        {
            Status error;
            MonoBridge* mono = Bridge(state, error);
            if (!mono)
                return PushFailure(state, error);
            const std::string name = luaL_checkstring(state, 1);
            auto found = ClassNamed(*mono, name);
            if (!found)
                return PushFailure(state, ErrorCode::ClrNoMember, ": no class " + name);
            const bool waiting = std::any_of(found->Layout->Members.begin(), found->Layout->Members.end(), [&](const MonoMember& member)
                { return member.Kind == MonoMemberKind::Field && member.Static && !member.Literal && !member.StaticData; });
            if (waiting)
                found->Layout = mono->LayoutOf(found->Info.Handle, true);
            PushStatics(state, *found->Layout);
            return 1;
        }

        int StaticAddress(lua_State* state)
        {
            return MemberQuery(state, [&](MonoBridge& mono, const std::string& klass, const std::string& field)
                {
                    auto found = ClassNamed(mono, klass);
                    const MonoMember* member = found ? StaticField(mono, *found, field) : nullptr;
                    if (member && !member->Literal && member->StaticData && member->Offset >= 0)
                        lua_pushinteger(state, static_cast<lua_Integer>(member->StaticData + static_cast<std::uint64_t>(member->Offset)));
                    else
                        lua_pushnil(state);
                    return 1;
                });
        }

        int EnumOf(lua_State* state)
        {
            Status error;
            MonoBridge* mono = Bridge(state, error);
            if (!mono)
                return PushFailure(state, error);
            const std::string name = luaL_checkstring(state, 1);
            const auto found = ClassNamed(*mono, name);
            if (!found)
                return PushFailure(state, ErrorCode::ClrNoMember, ": no class " + name);
            if (!found->Layout->Enum)
                return PushFailure(state, ErrorCode::ClrNoMember, ": " + found->Info.FullName() + " is no enum");
            const auto& values = found->Layout->EnumValues;
            lua_createtable(state, static_cast<int>(values.size()), 0);
            for (std::size_t i = 0; i < values.size(); ++i)
            {
                lua_createtable(state, 0, 2);
                SetString(state, "name", values[i].Name);
                SetInteger(state, "value", static_cast<std::uint64_t>(values[i].Value));
                lua_rawseti(state, -2, static_cast<lua_Integer>(i + 1));
            }
            return 1;
        }

        std::optional<std::string> StringText(const Target::Process& process, std::uint64_t object)
        {
            const Target::MonoObjectLayout layout = Target::MonoLayoutFor(process.PointerSize());
            std::int32_t length = 0;
            if (!process.ReadExact(object + layout.StringLength, &length, sizeof(length)) || length < 0)
                return std::nullopt;
            const std::size_t count = std::min<std::size_t>(static_cast<std::size_t>(length), kMaxText);
            std::wstring text(count, L'\0');
            if (count && !process.ReadExact(object + layout.StringChars, text.data(), count * sizeof(wchar_t)))
                return std::nullopt;
            return WideToUtf8(text);
        }

        int Text(lua_State* state)
        {
            return AddressQuery(state, [&](MonoBridge& mono, std::uint64_t address)
                {
                    if (mono.ClassNameAt(address).value_or("") != "System.String")
                    {
                        lua_pushnil(state);
                        return 1;
                    }
                    const auto text = StringText(*Owner(state).Process(), address);
                    if (!text)
                        return PushFailure(state, ErrorCode::ReadFailed, Hex(address));
                    lua_pushlstring(state, text->data(), text->size());
                    return 1;
                });
        }

        // Where a path ends: the storage of a value, and what kind of value.
        struct Location
        {
            std::uint64_t Address = 0;   // the storage (0 at the start for an object base)
            std::uint64_t Object = 0;    // for an object base without a step yet
            int TypeCode = 0x12;         // an enum's underlying code
            std::uint64_t Struct = 0;    // the class of a struct stored inline here
            std::string Name;            // for messages
        };

        void Take(Location& at, const MonoTypeInfo& type)
        {
            at.TypeCode = type.Enum ? type.ValueCode : type.Code;
            at.Struct = type.ValueType && !type.Enum && Target::MonoPrimitiveSize(type.Code, 8) == 0 ? type.Class : 0;
        }

        // Follows a path from a base (an object address, or "Class:StaticField")
        // over fields by name and array elements by index. Mono and IL2CPP
        // objects, a struct's boxed fields included, count their field offsets
        // from a header of two pointers; static fields from the class's static
        // storage, where a struct is stored inline.
        Result<Location> Walk(lua_State* state, MonoBridge& mono)
        {
            const Target::Process& process = *Owner(state).Process();
            const std::uint64_t pointer = static_cast<std::uint64_t>(process.PointerSize());
            Location at;
            std::string owner, member;
            if (lua_type(state, 1) == LUA_TSTRING && SplitMember(lua_tostring(state, 1), owner, member))
            {
                auto found = ClassNamed(mono, owner);
                if (!found)
                    return Status::Fail(ErrorCode::ClrNoMember, ": no class " + owner);
                const MonoMember* field = StaticField(mono, *found, member);
                const std::string full = found->Info.FullName();
                if (!field)
                    return Status::Fail(ErrorCode::ClrNoMember, ": no static field " + member + " in " + full);
                if (field->Literal)
                    return Status::Fail(ErrorCode::ClrNoMember, ": " + full + ":" + member + " is a constant and has no storage");
                if (field->Offset < 0)
                    return Status::Fail(ErrorCode::ClrNoMember, ": " + full + ":" + member + " is a thread static, which has a value per thread and no address here");
                if (!field->StaticData)
                    return Status::Fail(ErrorCode::ClrNoMember, ": " + full + ":" + member + " has no storage yet (the game has not used the class)");
                at.Address = field->StaticData + static_cast<std::uint64_t>(field->Offset);
                Take(at, field->Type);
                at.Name = found->Info.Name + "." + member;
            }
            else
            {
                Status error;
                const auto object = ResolveAddress(state, 1, error);
                if (!object)
                    return error;
                at.Object = *object;
                at.Name = Hex(*object);
            }
            const std::string path = luaL_optstring(state, 2, "");
            std::size_t i = 0;
            while (i < path.size())
            {
                if (path[i] == '.')
                {
                    ++i;
                    continue;
                }
                std::string step;
                bool index = false;
                if (path[i] == '[')
                {
                    const std::size_t close = path.find(']', i);
                    if (close == std::string::npos)
                        return Status::Fail(ErrorCode::ClrNoMember, ": unclosed [ in " + path);
                    step = path.substr(i + 1, close - i - 1);
                    index = true;
                    i = close + 1;
                }
                else
                {
                    const std::size_t end = path.find_first_of(".[", i);
                    step = path.substr(i, end == std::string::npos ? std::string::npos : end - i);
                    i = end == std::string::npos ? path.size() : end;
                }
                if (step.empty())
                    return Status::Fail(ErrorCode::ClrNoMember, ": an empty step in " + path);
                const std::string here = at.Name;
                if (at.Address && at.Struct && !index)
                {
                    const auto inner = mono.LayoutOf(at.Struct);
                    const MonoMember* field = inner ? FindField(*inner, step, false) : nullptr;
                    if (!field)
                        return Status::Fail(ErrorCode::ClrNoMember, " " + step + " in the struct " + here);
                    at.Address = at.Address + static_cast<std::uint64_t>(field->Offset) - 2 * pointer;
                    Take(at, field->Type);
                    at.Name = here + "." + step;
                    continue;
                }
                std::uint64_t object = at.Object;
                if (at.Address)
                {
                    if (at.Struct || !IsReference(at.TypeCode))
                        return Status::Fail(ErrorCode::ClrNoMember, " " + step + ": " + here + " is no object");
                    object = process.ReadPointer(at.Address).value_or(0);
                }
                if (!object)
                    return Status::Fail(ErrorCode::ClrNoMember, " " + step + ": " + here + " is null");
                at.Object = 0;
                if (index)
                {
                    const auto array = mono.ArrayAt(object);
                    if (!array)
                        return Status::Fail(ErrorCode::ClrNoMember, " [" + step + "]: " + here + " is no array");
                    char* stop = nullptr;
                    const unsigned long long element = std::strtoull(step.c_str(), &stop, 0);
                    if (!stop || *stop)
                        return Status::Fail(ErrorCode::ClrNoMember, " [" + step + "]: not a number");
                    if (element >= array->Length)
                        return Status::Fail(ErrorCode::ClrNoMember, Format(" [%llu]: %s has %llu elements", element, here.c_str(), static_cast<unsigned long long>(array->Length)));
                    at.Address = object + static_cast<std::uint64_t>(array->DataOffset) + element * static_cast<std::uint64_t>(array->ElementSize);
                    const Target::MonoField& type = array->Element;
                    at.TypeCode = type.EnumCode ? type.EnumCode : type.TypeCode;
                    at.Struct = Target::MayBeValueType(type.TypeCode) && type.EnumCode == 0 ? type.TypeHandle : 0;
                    at.Name = here + "[" + step + "]";
                    continue;
                }
                const std::uint64_t klass = mono.ObjectClass(object);
                const auto layout = klass ? mono.LayoutOf(klass) : nullptr;
                if (!layout || !layout->Klass)
                    return Status::Fail(ErrorCode::ClrNoMember, " " + step + ": no Mono or IL2CPP object at " + Hex(object));
                const MonoMember* field = FindField(*layout, step, false);
                if (!field)
                    return Status::Fail(ErrorCode::ClrNoMember, " " + step + " in " + layout->Name);
                at.Address = object + static_cast<std::uint64_t>(field->Offset);
                Take(at, field->Type);
                at.Name = here + "." + step;
            }
            return at;
        }

        int AddressOf(lua_State* state)
        {
            Status error;
            MonoBridge* mono = Bridge(state, error);
            if (!mono)
                return PushFailure(state, error);
            const Result<Location> at = Walk(state, *mono);
            if (!at)
                return PushFailure(state, at.Error());
            lua_pushinteger(state, static_cast<lua_Integer>(at->Address ? at->Address : at->Object));
            return 1;
        }

        int Value(lua_State* state)
        {
            Status error;
            MonoBridge* mono = Bridge(state, error);
            if (!mono)
                return PushFailure(state, error);
            const Result<Location> at = Walk(state, *mono);
            if (!at)
                return PushFailure(state, at.Error());
            const Target::Process& process = *Owner(state).Process();
            const bool reference = !at->Struct && IsReference(at->TypeCode);
            std::uint64_t object = at->Object;
            if (at->Address && reference)
                object = process.ReadPointer(at->Address).value_or(0);
            if (!at->Address || reference)
            {
                // A reference: a string's text, or the object's address;
                // nil for null.
                if (!object)
                {
                    lua_pushnil(state);
                    return 1;
                }
                if (mono->ClassNameAt(object).value_or("") == "System.String")
                {
                    if (const auto text = StringText(process, object))
                    {
                        lua_pushlstring(state, text->data(), text->size());
                        return 1;
                    }
                }
                lua_pushinteger(state, static_cast<lua_Integer>(object));
                return 1;
            }
            if (at->Struct)
            {
                lua_pushinteger(state, static_cast<lua_Integer>(at->Address));
                return 1;
            }
            const int size = Target::MonoPrimitiveSize(at->TypeCode, process.PointerSize());
            if (!size)
                return PushFailure(state, ErrorCode::ClrNoMember, Format(": %s has an element type 0x%X that is not read", at->Name.c_str(), at->TypeCode));
            std::uint8_t bytes[8] = {};
            if (!process.ReadExact(at->Address, bytes, static_cast<std::size_t>(size)))
                return PushFailure(state, ErrorCode::ReadFailed, Hex(at->Address));
            std::uint64_t raw = 0;
            std::memcpy(&raw, bytes, sizeof(raw));
            switch (at->TypeCode)
            {
                case 0x02: lua_pushboolean(state, bytes[0] != 0); break;
                case 0x04: lua_pushinteger(state, static_cast<std::int8_t>(bytes[0])); break;
                case 0x06: { std::int16_t v = 0; std::memcpy(&v, bytes, 2); lua_pushinteger(state, v); break; }
                case 0x08: { std::int32_t v = 0; std::memcpy(&v, bytes, 4); lua_pushinteger(state, v); break; }
                case 0x0A: { std::int64_t v = 0; std::memcpy(&v, bytes, 8); lua_pushinteger(state, static_cast<lua_Integer>(v)); break; }
                case 0x0C: { float v = 0; std::memcpy(&v, bytes, 4); lua_pushnumber(state, v); break; }
                case 0x0D: { double v = 0; std::memcpy(&v, bytes, 8); lua_pushnumber(state, v); break; }
                case 0x18:
                    if (size == 4) { std::int32_t v = 0; std::memcpy(&v, bytes, 4); lua_pushinteger(state, v); }
                    else lua_pushinteger(state, static_cast<lua_Integer>(raw));
                    break;
                default:
                    if (size < 8)
                        raw &= (1ull << (size * 8)) - 1;
                    lua_pushinteger(state, static_cast<lua_Integer>(raw));
                    break;
            }
            return 1;
        }
    }

    void RegisterMonoAreaNatives(lua_State* state, int natives)
    {
        const int table = lua_absindex(state, natives);
        const luaL_Reg functions[] = {
            { "monoLoad", &Load },
            { "monoUnload", &Unload },
            { "monoIsLoaded", &IsLoaded },
            { "monoStatus", &StatusOf },
            { "monoClasses", &Classes },
            { "monoClass", &ClassOf },
            { "monoClassAt", &ClassAt },
            { "monoFields", &Fields },
            { "monoMethodAt", &MethodAt },
            { "monoMethodAddress", &MethodAddress },
            { "monoFieldOffset", &FieldOffset },
            { "monoArray", &ArrayOf },
            { "monoText", &Text },
            { "monoStatics", &Statics },
            { "monoStaticAddress", &StaticAddress },
            { "monoValue", &Value },
            { "monoAddress", &AddressOf },
            { "monoEnum", &EnumOf },
            { nullptr, nullptr },
        };
        lua_pushvalue(state, table);
        luaL_setfuncs(state, functions, 0);
        lua_pop(state, 1);
    }
}
