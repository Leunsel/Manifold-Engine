#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace Manifold::Target
{
    // MONO_TYPE_* codes the explorer reads and formats.
    namespace MonoTypeCode
    {
        constexpr int Void = 0x01, Boolean = 0x02, Char = 0x03, I1 = 0x04, U1 = 0x05, I2 = 0x06, U2 = 0x07, I4 = 0x08, U4 = 0x09,
                      I8 = 0x0A, U8 = 0x0B, R4 = 0x0C, R8 = 0x0D, String = 0x0E, Ptr = 0x0F, ByRef = 0x10, ValueType = 0x11,
                      Class = 0x12, Array = 0x14, GenericInst = 0x15, I = 0x18, U = 0x19, FnPtr = 0x1B, Object = 0x1C, SzArray = 0x1D;
    }

    // The bytes a value of a primitive type code takes, 0 for any other code.
    inline int MonoPrimitiveSize(int code, int pointer)
    {
        switch (code)
        {
        case MonoTypeCode::Boolean: case MonoTypeCode::I1: case MonoTypeCode::U1: return 1;
        case MonoTypeCode::Char: case MonoTypeCode::I2: case MonoTypeCode::U2: return 2;
        case MonoTypeCode::I4: case MonoTypeCode::U4: case MonoTypeCode::R4: return 4;
        case MonoTypeCode::I8: case MonoTypeCode::U8: case MonoTypeCode::R8: return 8;
        case MonoTypeCode::I: case MonoTypeCode::U: case MonoTypeCode::Ptr: case MonoTypeCode::FnPtr: return pointer;
        default: return 0;
        }
    }

    struct MonoTypeInfo
    {
        int Code = 0;               // MONO_TYPE_*; an enum keeps its own code and sets Enum
        int ValueCode = 0;          // what the bytes are: the underlying code of an enum, else Code
        std::uint64_t Class = 0;    // MonoClass* of the type
        std::string Name;           // as the runtime prints it, e.g. UnityEngine.Vector3
        bool ValueType = false;     // stored inline (primitive, struct, enum)
        bool Enum = false;
        int Size = 8;               // bytes the value takes where it is stored
    };

    enum class MonoMemberKind { Field, Property, Method };

    struct MonoMember
    {
        MonoMemberKind Kind = MonoMemberKind::Field;
        std::string Name;
        std::string Declaring;          // the class that declares it
        MonoTypeInfo Type;              // field type, property type, method return type
        std::uint64_t Handle = 0;       // MonoClassField*, MonoProperty* or MonoMethod*
        std::uint64_t Getter = 0;       // property get method
        std::uint64_t Setter = 0;       // property set method
        int Offset = 0;                 // field offset from the object, or from StaticData
        bool Static = false;
        bool Literal = false;           // a const field, shown from LiteralBytes
        std::uint64_t StaticData = 0;   // static storage of the declaring class
        std::uint64_t VTable = 0;       // MonoVTable* of the declaring class (static writes)
        std::vector<std::uint8_t> LiteralBytes;
        std::vector<MonoTypeInfo> Params;
        std::vector<std::string> ParamNames;
        std::string Image;
        std::uint32_t Token = 0;
        std::uint32_t GetterToken = 0;
        std::uint32_t SetterToken = 0;
    };

    struct MonoEnumValue
    {
        std::int64_t Value = 0;
        std::string Name;
    };

    struct MonoClassLayout
    {
        std::uint64_t Klass = 0;
        std::string Name;                   // full name
        std::string Image;
        std::uint32_t TypeToken = 0;
        std::vector<std::string> Chain;     // this class, then its parents
        std::vector<MonoMember> Members;    // own members first, then inherited ones
        bool ValueType = false;
        bool Enum = false;
        bool UnityObject = false;
        bool GameObject = false;
        bool Component = false;
        bool Transform = false;
        bool Behaviour = false;
        int Rank = 0;                       // arrays: the rank, else 0
        MonoTypeInfo Element;               // arrays: the element type
        int ElementSize = 0;
        std::vector<MonoEnumValue> EnumValues;
    };
}
