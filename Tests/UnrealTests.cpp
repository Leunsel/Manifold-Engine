#include "TestKit.h"

#include "App/Engine.h"
#include "App/Settings.h"
#include "Core/BackgroundWork.h"
#include "Core/Text.h"
#include "Lua/LuaEngine.h"
#include "Table/UnrealStructures.h"
#include "Target/Process.h"
#include "Target/Unreal.h"

#include "Target/FakeUnreal.h"
#include "Target/FakeUnreal3.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <cstdio>
#include <string>
#include <vector>

namespace Manifold::Tests
{
    namespace
    {
        using Fake = FakeUnreal::ImageOf<std::uint64_t>;
        using FakeUnreal::kObjectCount;
        constexpr std::size_t kFakeSlots = sizeof(Fake) / sizeof(std::uint64_t);

        Fake Widen(const FakeUnreal::Image& image)
        {
            std::uintptr_t narrow[kFakeSlots] = {};
            std::uint64_t wide[kFakeSlots] = {};
            std::memcpy(narrow, &image, sizeof(narrow));
            std::copy(std::begin(narrow), std::end(narrow), std::begin(wide));
            Fake fake{};
            std::memcpy(&fake, wide, sizeof(fake));
            return fake;
        }

        Fake ReadFake(const Target::Process& process, std::uint64_t table)
        {
            std::uint64_t wide[kFakeSlots] = {};
            for (std::size_t i = 0; i < kFakeSlots; ++i)
                wide[i] = process.ReadPointer(table + i * static_cast<std::uint64_t>(process.PointerSize())).value_or(0);
            Fake fake{};
            std::memcpy(&fake, wide, sizeof(fake));
            return fake;
        }

        using Fake3 = FakeUnreal3::ImageOf<std::uint64_t>;
        constexpr std::size_t kFake3Slots = sizeof(Fake3) / sizeof(std::uint64_t);

        Fake3 Widen3(const FakeUnreal3::Image& image)
        {
            std::uintptr_t narrow[kFake3Slots] = {};
            std::uint64_t wide[kFake3Slots] = {};
            std::memcpy(narrow, &image, sizeof(narrow));
            std::copy(std::begin(narrow), std::end(narrow), std::begin(wide));
            Fake3 fake{};
            std::memcpy(&fake, wide, sizeof(fake));
            return fake;
        }

        Fake3 ReadFake3(const Target::Process& process, std::uint64_t table)
        {
            std::uint64_t wide[kFake3Slots] = {};
            for (std::size_t i = 0; i < kFake3Slots; ++i)
                wide[i] = process.ReadPointer(table + i * static_cast<std::uint64_t>(process.PointerSize())).value_or(0);
            Fake3 fake{};
            std::memcpy(&fake, wide, sizeof(fake));
            return fake;
        }

        const FakeUnreal3::Offsets& Ue3Offsets(int pointer, bool early)
        {
            if (pointer == 8)
                return early ? FakeUnreal3::kEarly64 : FakeUnreal3::kLate64;
            return early ? FakeUnreal3::kEarly32 : FakeUnreal3::kLate32;
        }

        void Ue3Layout(Engine& engine, const Fake3& fake, const FakeUnreal3::Offsets& o, const Target::UnrealConfig& config, const std::string& label)
        {
            using namespace FakeUnreal3;
            Target::UnrealRuntime runtime;
            const Status status = runtime.Resolve(engine.Process(), config, true, nullptr);
            const Target::UnrealLayout& got = runtime.Layout();
            CHECK_MSG(status.Ok(), label + ": " + status.Text + Format(" | item %X index %X class %X name %X outer %X super %X props %X fname %X next %X offset %X size %X",
                got.ItemSize, got.Index, got.Class, got.Name, got.Outer, got.Super, got.ChildProperties, got.FieldName, got.Next, got.Offset, got.Size));
            if (!status)
                return;
            const Target::UnrealSummary& s = runtime.Summary();
            CHECK_MSG(s.NamePool == fake.Names && s.LegacyNames && s.FlatNames, label + ": names at " + Hex(s.NamePool, 0) + ", expected " + Hex(fake.Names, 0));
            CHECK_MSG(s.Objects == fake.Objects && s.ObjectCount == kObjectCount, label + ": objects at " + Hex(s.Objects, 0));
            const Target::UnrealLayout& l = runtime.Layout();
            CHECK_MSG(l.Ue3 && !l.FField && !l.Chunked && l.ItemSize == o.Pointer && l.ItemOffset == 0, label);
            CHECK_MSG(l.Index == o.Index && l.Class == o.Class && l.Name == o.Name && l.Outer == o.Outer,
                Format("%s: index %X class %X name %X outer %X", label.c_str(), l.Index, l.Class, l.Name, l.Outer));
            CHECK_MSG(l.Super == o.Super && l.ChildProperties == o.Children && l.StructSize == o.PropertySize && l.FieldName == o.Name && l.Next == o.Next,
                Format("%s: super %X children %X size %X fname %X next %X", label.c_str(), l.Super, l.ChildProperties, l.StructSize, l.FieldName, l.Next));
            CHECK_MSG(l.Offset == o.Offset && l.Size == o.ArrayDim + 4 && l.Extra == o.Extra && l.Component == 4,
                Format("%s: offset %X size %X extra %X", label.c_str(), l.Offset, l.Size, l.Extra));
            CHECK_MSG(l.Children == o.Children && l.ChildNext == o.Next && l.FunctionFlags == o.FunctionFlags, Format("%s: function flags %X", label.c_str(), l.FunctionFlags));
            CHECK_MSG(l.StructSize16 == (o.Pointer == 4 && !fake.Early), label + ": 16-bit PropertySize");

            CHECK_MSG(runtime.Type("actor") == fake.Actor && runtime.Enum("EMyMode") == fake.Mode && runtime.Type("State") == fake.StateClass, label);
            CHECK_MSG(runtime.CppName(fake.Actor) == "AActor" && runtime.CppName(fake.Pawn) == "APawn" && runtime.CppName(fake.Vector) == "FVector" &&
                runtime.CppName(fake.LocalPlayer) == "ULocalPlayer", label);
            CHECK_MSG(runtime.StructSize(fake.Actor) == kActorSize && runtime.StructSize(fake.Vector) == 12, label);
            CHECK_MSG(runtime.FullName(fake.ActorInstance) == "Engine.MyActor" && runtime.FullName(fake.Vector) == "Core.Object.Vector", label + ": " + runtime.FullName(fake.Vector));
            CHECK_MSG(runtime.NameOf(fake.Engine) == "GameEngine_1" && runtime.NameOf(fake.PlayerInstance) == "LocalPlayer_0", label);
            CHECK_MSG(runtime.NameOf(fake.PawnInstance) == "MyPawn", label + ": wide name " + runtime.NameOf(fake.PawnInstance).value_or("-"));
            CHECK_MSG(runtime.NameText(FakeUnreal3::kNameCount + 100) == std::nullopt, label);
            CHECK_MSG(runtime.IsObject(fake.ActorInstance) && !runtime.IsObject(fake.ActorInstance + 8), label);

            const auto fields = runtime.Fields(fake.Actor);
            CHECK_MSG(fields.size() == 8, label + ": " + std::to_string(fields.size()) + " Actor fields");
            if (fields.size() == 8)
            {
                CHECK_MSG(fields[0].Name == "Outer" && fields[0].Offset == o.Outer && fields[0].Owner == "Object" && runtime.TypeText(fields[0]) == "UObject*", label);
                CHECK_MSG(fields[1].Name == "Owner" && runtime.TypeText(fields[1]) == "AActor*" && fields[1].Offset == kOwner && fields[1].Size == o.Pointer, label);
                CHECK_MSG(fields[2].Name == "Location" && runtime.TypeText(fields[2]) == "FVector" && fields[2].Inner == fake.Vector, label);
                CHECK_MSG(fields[3].Name == "bHidden" && fields[3].Bitfield && fields[3].Mask == 0x04 && fields[3].Start() == kBits, label);
                CHECK_MSG(fields[4].Name == "bCanTeleport" && fields[4].Bitfield && fields[4].Mask == 0x02 && fields[4].Start() == kBits + 1 && fields[4].MaskedBit(), label);
                CHECK_MSG(fields[5].Name == "Health" && runtime.TypeText(fields[5]) == "float" && fields[5].Flags == 1, label);
                CHECK_MSG(fields[6].Name == "Tags" && runtime.TypeText(fields[6]) == "TArray<FName>" && fields[6].Size == o.Pointer + 8, label + ": " + runtime.TypeText(fields[6]));
                CHECK_MSG(fields[7].Name == "WorldInfo" && runtime.TypeText(fields[7]) == "AWorldInfo*", label);
            }
            CHECK_MSG(runtime.Fields(fake.Vector).size() == 3 && runtime.Fields(fake.ObjectClass).size() == 1, label);
            const auto entries = runtime.EnumEntries(fake.Mode);
            CHECK_MSG(entries.size() == 3 && entries[1].Name == "MM_B" && entries[1].Value == 1 && entries.back().Name == "MM_MAX" && entries.back().Value == 2, label);
            const auto own = runtime.Functions(fake.PlayerController, false);
            CHECK_MSG(own.size() == 1 && own.front().Name == "FOV" && own.front().Flags == kFuncExec, label);
            CHECK_MSG(runtime.Functions(fake.Actor, false).size() == 2 && runtime.Functions(fake.Pawn, true).size() == 3, label);

            CHECK_MSG(runtime.Engine() == fake.Engine, label);
            CHECK_MSG(runtime.Controller() == fake.ControllerInstance, label);
            CHECK_MSG(runtime.Pawn() == fake.PawnInstance, label);
            CHECK_MSG(runtime.World() == fake.WorldInfo, label);
            const auto pawns = runtime.Instances(fake.Pawn, 0);
            CHECK_MSG(pawns.size() == 1 && pawns.front() == fake.PawnInstance, label);
            CHECK_MSG(runtime.Instances(fake.Actor, 0).size() == 4, label + ": Default__Actor must not count");

            const auto owner = runtime.Whois(fake.ActorInstance + kOwner);
            CHECK_MSG(owner && owner->find("Owner  AActor*") != std::string::npos, owner.value_or("-"));
            const auto bit = runtime.Whois(fake.ActorInstance + kBits + 1);
            CHECK_MSG(bit && bit->find("bCanTeleport") != std::string::npos, bit.value_or("-"));
            const auto outer = runtime.Whois(fake.ActorInstance + static_cast<std::uint64_t>(o.Outer));
            CHECK_MSG(outer && outer->find(": Outer") != std::string::npos, outer.value_or("-"));
            int inside = -1;
            CHECK_MSG(runtime.HeaderField(0, inside) == "VfTableObject" && runtime.HeaderField(o.Index, inside) == "ObjectInternalInteger", label);

            CHECK_MSG(runtime.ResolveSymbol("Actor_Health") == static_cast<std::uint64_t>(kHealth) && runtime.ResolveSymbol("PlayerController_Pawn") == static_cast<std::uint64_t>(kPawn), label);
            const auto walk = runtime.Walk(fake.ActorInstance, "A", { "Location" });
            CHECK_MSG(walk.Ok() && walk->Address == fake.ActorInstance + kLocation && walk->Expression == "A+Actor_Location", label);
            const auto chain = runtime.Walk(fake.Engine, "E", { "GamePlayers[0]", "Actor", "Pawn" });
            CHECK_MSG(chain.Ok() && chain->Address == fake.ControllerInstance + kPawn, label + ": " + (chain.Ok() ? chain->Expression : chain.Error().Text));
            CHECK_MSG(runtime.NameAt(fake.TagData + 8) == "Brave", label);

            const Table::UnrealFill fill = Table::FillUnrealObject(runtime, fake.ActorInstance, true);
            const auto named = [&](const std::string& prefix) { return std::find_if(fill.Fields.begin(), fill.Fields.end(), [&](const Table::StructField& f) { return f.Name.rfind(prefix, 0) == 0; }); };
            CHECK_MSG(named("VfTableObject") != fill.Fields.end() && named("VfTableObject")->Offset == 0, label);
            CHECK_MSG(named("Outer") != fill.Fields.end() && named("Outer")->Offset == o.Outer && named("Outer")->Size == o.Pointer, label);
            const auto outers = std::count_if(fill.Fields.begin(), fill.Fields.end(), [](const Table::StructField& f) { return f.Name.rfind("Outer", 0) == 0; });
            CHECK_MSG(outers == 1, label + ": Outer is reflected and must not be added again by the header (" + std::to_string(outers) + "x)");
            CHECK_MSG(named("Name") != fill.Fields.end() && named("Name")->CustomType == Target::kUnrealFNameType && named("Name")->Offset == o.Name, label);
            CHECK_MSG(named("ObjectFlags") == fill.Fields.end(), label);
            CHECK_MSG(named("Health") != fill.Fields.end() && named("Health")->Offset == kHealth && named("Health")->Type == Scan::ValueType::Float, label);
            CHECK_MSG(named("bCanTeleport") != fill.Fields.end() && named("bCanTeleport")->Type == Scan::ValueType::Binary && named("bCanTeleport")->Offset == kBits + 1 &&
                named("bCanTeleport")->BitStart == 1, label);
            CHECK_MSG(named("Tags.Num") != fill.Fields.end() && named("Tags.Num")->Offset == kTags + o.Pointer, label);
            // A struct member is one embedded field with its own structure, not Location.X/.Y/.Z.
            CHECK_MSG(named("Location") != fill.Fields.end() && named("Location")->ChildStructure == "FVector" && named("Location")->Offset == kLocation &&
                named("Location")->Size == 12 && named("Location")->Type == Scan::ValueType::ByteArray, label);
            CHECK_MSG(named("Location.X") == fill.Fields.end(), label + ": struct members must not be spread out");
            CHECK_MSG(!fill.Truncated, label);
            const Table::UnrealFill cut = Table::FillUnrealObject(runtime, fake.ActorInstance, true, 5);
            CHECK_MSG(cut.Truncated && cut.Fields.size() == 5, label + ": a fill stops at its limit and says so");
            const Table::UnrealFill fits = Table::FillUnrealObject(runtime, fake.ActorInstance, true, static_cast<int>(fill.Fields.size()));
            CHECK_MSG(!fits.Truncated && fits.Fields.size() == fill.Fields.size(), label + ": exactly enough room is no cut");
            const auto vector = std::find_if(fill.Structs.begin(), fill.Structs.end(), [](const auto& entry) { return entry.first == "FVector"; });
            CHECK_MSG(vector != fill.Structs.end() && vector->second.size() == 3 && vector->second[2].Name == "Z" && vector->second[2].Offset == 8 &&
                vector->second[2].Type == Scan::ValueType::Float, label);
            Table::StructureStore store;
            store.Add("MyActor");
            Table::AddUnrealStructures(store, fill, "MyActor");
            CHECK_MSG(store.Find("FVector") && store.Find("FVector")->Fields.size() == 3, label);
            store.Find("FVector")->Fields.resize(1);
            Table::AddUnrealStructures(store, fill, "MyActor");
            CHECK_MSG(store.Find("FVector")->Fields.size() == 1, label + ": a structure the user already has is kept");

            const Table::UnrealFill controller = Table::FillUnrealObject(runtime, fake.ControllerInstance, true);
            const auto row = [&](const std::string& prefix)
                { return std::find_if(controller.Fields.begin(), controller.Fields.end(), [&](const Table::StructField& f) { return f.Name.rfind(prefix, 0) == 0; }); };
            const auto object = row("OnTouch.Object");
            const auto function = row("OnTouch.FunctionName");
            CHECK_MSG(object != controller.Fields.end() && object->Offset == kOnTouch && object->Type == Scan::ValueType::Pointer && object->Size == o.Pointer &&
                object->CustomType.empty(), label + ": UE3 delegate Object is a UObject* at " + Hex(kOnTouch, 0) + ", got " +
                (object == controller.Fields.end() ? std::string("none") : Hex(object->Offset, 0) + " size " + std::to_string(object->Size) + " custom " + object->CustomType));
            CHECK_MSG(function != controller.Fields.end() && function->Offset == kOnTouch + o.Pointer && function->CustomType == Target::kUnrealFNameType,
                label + ": UE3 delegate FunctionName at " + Hex(kOnTouch + o.Pointer, 0) + ", got " + (function == controller.Fields.end() ? std::string("none") : Hex(function->Offset, 0)));
        }

        void Ue3SessionAndLua(Engine& engine, const Fake3& fake)
        {
            UnrealSession& session = engine.Unreal();
            session.Config().NamePool = fake.Names;
            session.Config().LegacyNames = true;
            session.Config().Objects = fake.Objects;
            const Status status = session.ResolveNow();
            CHECK_MSG(status.Ok(), status.Text);
            CHECK_MSG(session.Ready() && session.StatusText().rfind("UE3 ", 0) == 0, session.StatusText());
            std::string result;
            const std::string code = Format(R"LUA(
                local unreal = manifold.unreal
                if not unreal.status().ue3 or not unreal.layout().ue3 then return "ue3 flag" end
                if unreal.field("Actor", "Health").typeText ~= "float" then return "health" end
                if unreal.cppName("PlayerController") ~= "APlayerController" then return "cpp" end
                if #unreal.enum("EMyMode") ~= 3 then return "enum" end
                if unreal.controller() ~= 0x%llX then return "controller " .. tostring(unreal.controller()) end
                if unreal.pawn() ~= 0x%llX then return "pawn" end
                local symbol, offset = unreal.offset("Actor", "Location")
                if symbol ~= "Actor_Location" or offset ~= 0x110 then return "offset " .. tostring(symbol) end
                return "ok")LUA",
                static_cast<unsigned long long>(fake.ControllerInstance), static_cast<unsigned long long>(fake.PawnInstance));
            const Status lua = engine.Lua().RunWithResult(code, "unreal 3 api", result);
            CHECK_MSG(lua.Ok() && result == "ok", lua.Ok() ? result : lua.Text);
            session.Stop();
            CHECK(session.Stopped() && !session.Ready());
            session.Config() = Target::UnrealConfig{};
        }

        void Ue3Checks(Engine& engine, const Fake3& fake, const FakeUnreal3::Offsets& o, const std::string& label)
        {
            Ue3Layout(engine, fake, o, Target::UnrealConfig{}, label + " (search)");
            Target::UnrealConfig configured;
            configured.NamePool = fake.Names;
            configured.LegacyNames = true;
            configured.Objects = fake.Objects;
            Ue3Layout(engine, fake, o, configured, label + " (configured)");
            Ue3SessionAndLua(engine, fake);
        }

        void SyntheticLayout(Engine& engine, const Fake& fake, const FakeUnreal::Offsets& o, const Target::UnrealConfig& config, const char* label)
        {
            using namespace FakeUnreal;
            Target::UnrealRuntime runtime;
            const Status status = runtime.Resolve(engine.Process(), config, true, nullptr);
            CHECK_MSG(status.Ok(), std::string(label) + ": " + status.Text);
            if (!status)
                return;
            const Target::UnrealSummary& summary = runtime.Summary();
            CHECK_MSG(runtime.PointerSize() == o.Pointer, label);
            CHECK_MSG(summary.NamePool == fake.Pool, std::string(label) + ": found " + Hex(summary.NamePool, 0) + ", expected " + Hex(fake.Pool, 0));
            CHECK_MSG(summary.Objects == fake.Objects, label);
            CHECK(summary.ObjectCount == kObjectCount);
            CHECK(!summary.LegacyNames);
            const Target::UnrealLayout& l = runtime.Layout();
            CHECK_MSG(l.Index == o.Index && l.Class == o.Class && l.Name == o.Name && l.Outer == o.Outer, label);
            CHECK_MSG(l.Super == o.Super && l.ChildProperties == o.ChildProperties && l.StructSize == o.StructSize, label);
            CHECK_MSG(l.FField && l.FieldClass == o.FieldClass && l.FieldName == o.FieldName && l.Next == o.FieldNext && l.Offset == o.FieldOffset && l.Size == o.FieldSize &&
                l.Extra == o.Extra && l.Component == 4, label);
            CHECK_MSG(l.ItemSize == o.ItemSize && l.ItemOffset == 0, label);

            CHECK(runtime.Type("actor") == fake.Actor);
            CHECK(runtime.Enum("EMyMode") == fake.Mode);
            CHECK(runtime.CppName(fake.Actor) == "AActor");
            CHECK(runtime.CppName(fake.SceneComponent) == "USceneComponent");
            CHECK(runtime.CppName(fake.Vector) == "FVector");
            CHECK(runtime.StructSize(fake.Actor) == kActorSize);
            CHECK(runtime.FullName(fake.ActorInstance) == "/Script/CoreUObject.MyActor");
            CHECK(runtime.NameOf(fake.Engine) == "GameEngine_1");
            CHECK(runtime.IsObject(fake.ActorInstance));
            CHECK(!runtime.IsObject(fake.ActorInstance + 8));

            const auto fields = runtime.Fields(fake.Actor);
            CHECK(fields.size() == 4);
            if (fields.size() == 4)
            {
                CHECK(fields[0].Name == "bHidden" && fields[0].Bitfield && fields[0].Mask == 0x02 && fields[0].Start() == kHidden);
                CHECK(fields[1].Name == "RootComponent" && runtime.TypeText(fields[1]) == "USceneComponent*" && fields[1].Size == o.Pointer);
                CHECK(fields[2].Name == "Health" && runtime.TypeText(fields[2]) == "float");
                CHECK(fields[3].Name == "Tags" && runtime.TypeText(fields[3]) == "TArray<FName>" && fields[3].Size == o.Pointer + 8);
            }
            CHECK(runtime.FindField(fake.Actor, "health").has_value());
            CHECK(!runtime.FindField(fake.Actor, "Nope").has_value());
            const auto location = runtime.FindField(fake.SceneComponent, "RelativeLocation");
            CHECK(location && runtime.TypeText(*location) == "FVector" && location->Inner == fake.Vector);

            const auto entries = runtime.EnumEntries(fake.Mode);
            CHECK_MSG(entries.size() == 3 && entries.back().Name == "EMyMode_MAX" && entries.back().Value == 2, label);

            CHECK(runtime.Engine() == fake.Engine);
            const auto owner = runtime.OwnerOf(fake.ActorInstance + 0x204);
            CHECK_MSG(owner && owner->first == fake.ActorInstance && owner->second == fake.Actor, label);
            const auto odd = runtime.OwnerOf(fake.ActorInstance + 0x207);
            CHECK_MSG(odd && odd->first == fake.ActorInstance, label);
            CHECK(!runtime.OwnerOf(fake.ActorInstance + 0x2F0).has_value());
            const auto whois = runtime.Whois(fake.ActorInstance + kRoot);
            CHECK_MSG(whois && whois->find("RootComponent  USceneComponent*") != std::string::npos, whois.value_or("-"));
            const auto header = runtime.Whois(fake.ActorInstance + static_cast<std::uint64_t>(o.Outer));
            CHECK_MSG(header && header->find("OuterPrivate") != std::string::npos && header->find("+") != std::string::npos, header.value_or("-"));
            int inside = -1;
            CHECK(runtime.HeaderField(o.Pointer, inside) == "ObjectFlags" && inside == 0);
            CHECK(runtime.HeaderField(o.Class + o.Pointer - 1, inside) == "ClassPrivate" && inside == o.Pointer - 1);
            const auto hit = runtime.Locate(fake.SceneInstance + kLocation + 4);
            CHECK(hit && hit->Field && hit->Field->Name == "Y" && hit->Struct == 0);
            const auto start = runtime.Locate(fake.SceneInstance + kLocation);
            CHECK(start && start->Struct == fake.Vector);

            CHECK(runtime.ResolveSymbol("Actor_RootComponent") == static_cast<std::uint64_t>(kRoot));
            CHECK(runtime.ResolveSymbol("SceneComponent_RelativeLocation") == static_cast<std::uint64_t>(kLocation));
            CHECK(runtime.ResolveSymbol("GObjects") == fake.Objects);
            CHECK(runtime.ResolveSymbol("FNamePool") == fake.Pool);
            CHECK(!runtime.ResolveSymbol("Actor_Nope").has_value());

            const auto walk = runtime.Walk(fake.ActorInstance, "A", { "RootComponent", "RelativeLocation" });
            CHECK_MSG(walk.Ok() && walk->Address == fake.SceneInstance + kLocation && walk->Expression == "[A+Actor_RootComponent]+SceneComponent_RelativeLocation", label);
            CHECK(!runtime.Walk(fake.ActorInstance, "A", { "Nope" }).Ok());
            CHECK_MSG(runtime.Follow(fake.ActorInstance, { "RootComponent" }) == fake.SceneInstance, label);

            const auto firstMember = runtime.ResolveSymbol("Vector_X");
            CHECK(firstMember.has_value() && *firstMember == 0);
            const auto firstMemberAgain = runtime.ResolveSymbol("Vector_X");
            CHECK(firstMemberAgain.has_value() && *firstMemberAgain == 0);
            CHECK(!runtime.ResolveSymbol("Vector_W").has_value() && !runtime.ResolveSymbol("Vector_W").has_value());

            CHECK(engine.Process()->ReadPointer(fake.ActorInstance + kTags) == fake.TagData);
            const auto element = runtime.Walk(fake.ActorInstance, "A", { "Tags[1]" });
            CHECK_MSG(element.Ok() && element->Address == fake.TagData + 8 && element->Expression == "[A+Actor_Tags]+8", label);
            CHECK(runtime.NameAt(fake.TagData + 8) == "Brave");
            CHECK(!runtime.Walk(fake.ActorInstance, "A", { "Tags[2]" }).Ok());
            CHECK(!runtime.Walk(fake.ActorInstance, "A", { "Tags[99999999999]" }).Ok());
            CHECK(!runtime.Walk(fake.ActorInstance, "A", { "Tags[1]", "Health" }).Ok());
            CHECK(!runtime.Walk(fake.ActorInstance, "A", { "Health", "RootComponent" }).Ok());

            const auto actorName = runtime.FindName("Actor");
            const auto numbered = runtime.FindName("Actor_5");
            CHECK(actorName.has_value() && numbered.has_value() && *numbered == (*actorName | (6ull << 32)));
            CHECK(!runtime.FindName("Actor_4294967296").has_value());
            CHECK(actorName && runtime.FindName("Actor_0") == (*actorName | (1ull << 32)));
            const auto padded = runtime.FindName("Actor_05");
            CHECK_MSG(!padded, "the name Actor_05 is taken for " + runtime.NameFromParts(static_cast<std::uint32_t>(padded.value_or(0)), static_cast<std::uint32_t>(padded.value_or(0) >> 32)).value_or("?"));
            CHECK(!runtime.FindName("Actor_99999999999999999999").has_value());
            CHECK(!runtime.FindName("NoSuchNameAnywhere_3").has_value());

            CHECK(runtime.ObjectAt(0).has_value());
            CHECK(!runtime.ObjectAt(kObjectCount).has_value() && !runtime.ObjectAt(0x7FFFFFFF).has_value() && !runtime.ObjectAt(-1).has_value());

            WorkProgress stopped;
            stopped.Cancel();
            Target::UnrealRuntime abandoned;
            const Status search = abandoned.Resolve(engine.Process(), Target::UnrealConfig{}, true, &stopped);
            CHECK_MSG(!search.Ok() && search.Text.find("cancelled") != std::string::npos, search.Text);

            const auto instances = runtime.Instances(fake.Actor, 0);
            CHECK(instances.size() == 1 && instances.front() == fake.ActorInstance);

            const Table::UnrealFill fill = Table::FillUnrealObject(runtime, fake.ActorInstance, true);
            const auto named = [&](const std::string& prefix) { return std::find_if(fill.Fields.begin(), fill.Fields.end(), [&](const Table::StructField& f) { return f.Name.rfind(prefix, 0) == 0; }); };
            CHECK(named("Health") != fill.Fields.end() && named("Health")->Offset == kHealth && named("Health")->Type == Scan::ValueType::Float);
            CHECK(named("VTable") != fill.Fields.end() && named("VTable")->Offset == 0 && named("VTable")->Size == o.Pointer);
            CHECK(named("ObjectFlags") != fill.Fields.end() && named("ObjectFlags")->Offset == o.Pointer);
            CHECK(named("ClassPrivate") != fill.Fields.end() && named("ClassPrivate")->Offset == o.Class && named("ClassPrivate")->Type == Scan::ValueType::Pointer);
            CHECK(named("NamePrivate") != fill.Fields.end() && named("NamePrivate")->CustomType == Target::kUnrealFNameType && named("NamePrivate")->Offset == o.Name);
            CHECK(named("OuterPrivate") != fill.Fields.end() && named("OuterPrivate")->Offset == o.Outer && named("OuterPrivate")->Size == o.Pointer);
            CHECK(named("bHidden") != fill.Fields.end() && named("bHidden")->Type == Scan::ValueType::Binary && named("bHidden")->BitStart == 1);
            CHECK(named("RootComponent") != fill.Fields.end() && named("RootComponent")->Type == Scan::ValueType::Pointer && named("RootComponent")->Size == o.Pointer);
            CHECK(named("Tags.Num") != fill.Fields.end() && named("Tags.Num")->Offset == kTags + o.Pointer);
            CHECK(named("Tags.Max") != fill.Fields.end() && named("Tags.Max")->Offset == kTags + o.Pointer + 4);
            CHECK(named("(not reflected)") != fill.Fields.end() && named("(not reflected)")->Offset == o.Outer + o.Pointer);
            bool overlap = false;
            for (std::size_t i = 1; i < fill.Fields.size(); ++i)
                overlap = overlap || (fill.Fields[i].Type != Scan::ValueType::Binary && fill.Fields[i - 1].Type != Scan::ValueType::Binary &&
                    fill.Fields[i].Offset < fill.Fields[i - 1].Offset + fill.Fields[i - 1].Size);
            CHECK_MSG(!overlap, label);
            CHECK(fill.Arrays.size() == 1);
            const Table::UnrealFill vector = Table::FillFromUnreal(runtime, fake.SceneInstance + kLocation, {}, true);
            CHECK(vector.Handled && vector.Fields.size() == 3 && vector.Fields[2].Name == "Z" && vector.Fields[2].Offset == 8);
            if (!fill.Arrays.empty())
            {
                const Table::UnrealArrayRef array = fill.Arrays.front();
                CHECK(array.Data == fake.TagData && array.Header == fake.ActorInstance + kTags);
                const auto lookup = [&](std::uint64_t data) -> std::optional<std::pair<Target::UnrealField, std::uint64_t>>
                    {
                        if (data != array.Data)
                            return std::nullopt;
                        return std::make_pair(array.Field, array.Header);
                    };
                const Table::UnrealFill items = Table::FillFromUnreal(runtime, array.Data, lookup, true);
                CHECK(items.Handled && items.Fields.size() == 2 && items.Fields[1].Name == "[1]" && items.Fields[1].CustomType == Target::kUnrealFNameType);
                const auto name = Table::UnrealStructureName(runtime, array.Data, false, lookup);
                CHECK_MSG(name && name->first == "TArray<FName>[2]", label);
            }
            const auto name = Table::UnrealStructureName(runtime, fake.ActorInstance + 0x10, true, {});
            CHECK(name && name->first == "Actor" && name->second == fake.ActorInstance);
        }

        const std::vector<Table::StructField>* StructNamed(const Table::UnrealFill& fill, const std::string& name)
        {
            const auto it = std::find_if(fill.Structs.begin(), fill.Structs.end(), [&](const auto& entry) { return entry.first == name; });
            return it == fill.Structs.end() ? nullptr : &it->second;
        }

        // Issue #4 follow-up: whether a property chain was read to its end is kept (cache and fill), and a cut in an
        // embedded structure is the fill's cut.
        void BigChains(Engine& engine)
        {
            const auto resolve = [&](FakeUnreal::Builder& builder, const FakeUnreal::Variant& variant, Target::UnrealRuntime& runtime, const char* label) -> std::optional<Fake>
                {
                    CHECK_MSG(builder.Build(variant), label);
                    const Status status = runtime.Resolve(engine.Process(), Target::UnrealConfig{}, true, nullptr);
                    CHECK_MSG(status.Ok(), std::string(label) + ": " + status.Text);
                    if (!status)
                        return std::nullopt;
                    return Widen(builder.Fake);
                };
            const auto has = [](const std::vector<Table::StructField>& fields, const std::string& name)
                { return std::any_of(fields.begin(), fields.end(), [&](const Table::StructField& f) { return f.Name == name; }); };

            {
                // More properties than one read takes (kMaxFields): the cut is cached as a cut, and a read with a
                // higher limit goes on from it.
                constexpr int kCount = Target::UnrealRuntime::kMaxFields + 808;
                FakeUnreal::Builder builder;
                Target::UnrealRuntime runtime;
                if (const auto fake = resolve(builder, { .BigClass = true, .BigFields = kCount }, runtime, "long chain"))
                {
                    const Target::UnrealFieldList cut = runtime.FieldList(fake->BigClass);
                    CHECK_MSG(cut.Fields.size() == static_cast<std::size_t>(Target::UnrealRuntime::kMaxFields) && !cut.Complete && cut.CanContinue,
                        "long chain: " + std::to_string(cut.Fields.size()) + " fields, complete " + std::to_string(cut.Complete));
                    const Target::UnrealFieldList again = runtime.FieldList(fake->BigClass);
                    CHECK_MSG(!again.Complete && again.CanContinue, "long chain: the cached cut still says so");
                    const Target::UnrealFieldList whole = runtime.FieldList(fake->BigClass, false, 2 * kCount);
                    CHECK_MSG(whole.Fields.size() == static_cast<std::size_t>(kCount) && whole.Complete, "long chain: " + std::to_string(whole.Fields.size()) + " fields with a higher limit");
                    CHECK(runtime.FieldList(fake->BigClass).Complete);  // read to the end once, complete for every caller

                    const Table::UnrealFill first = Table::FillUnrealObject(runtime, fake->BigInstance, true);
                    CHECK(first.Truncated && !first.Incomplete && first.CutStructs.empty());
                    const Table::UnrealFill more = Table::FillUnrealObject(runtime, fake->BigInstance, true, 2 * Table::kUnrealFieldLimit);
                    CHECK_MSG(!more.Truncated && !more.Incomplete && has(more.Fields, "Value_" + std::to_string(kCount - 1)),
                        "long chain: " + std::to_string(more.Fields.size()) + " rows after Load More");
                }
            }
            {
                // A small class embedding one large struct: the struct gets the fill's limit, its cut is the fill's
                // cut, and Load More's longer definition replaces the cut one in the store.
                FakeUnreal::Builder builder;
                Target::UnrealRuntime runtime;
                if (const auto fake = resolve(builder, { .BigClass = true, .BigFields = 7000, .BigStruct = true }, runtime, "big struct"))
                {
                    const std::string child = runtime.CppName(fake->BigStruct);
                    const Table::UnrealFill first = Table::FillUnrealObject(runtime, fake->BigInstance, true);
                    const auto* cut = StructNamed(first, child);
                    CHECK_MSG(first.Fields.size() < 64 && first.Truncated && !first.Incomplete, "big struct: " + std::to_string(first.Fields.size()) + " class rows");
                    // #9: the Payload row is capped at kMaxFieldBytes, but no gap row lies inside the 28,000 bytes it covers.
                    const int payloadEnd = FakeUnreal::kBigFirst + 4 * 7000;
                    const auto inside = std::find_if(first.Fields.begin(), first.Fields.end(), [&](const Table::StructField& f)
                        { return f.Name == "(not reflected)" && f.Offset >= FakeUnreal::kBigFirst && f.Offset < payloadEnd; });
                    CHECK_MSG(inside == first.Fields.end(), "big struct: a \"(not reflected)\" row at " + std::to_string(inside == first.Fields.end() ? -1 : inside->Offset) + " inside Payload");
                    CHECK_MSG(first.CutStructs == std::vector<std::string>{ child }, "big struct: " + std::to_string(first.CutStructs.size()) + " cut structures");
                    CHECK_MSG(cut && cut->size() == static_cast<std::size_t>(Table::kUnrealFieldLimit), "big struct: " + std::to_string(cut ? cut->size() : 0) + " struct rows");

                    Table::StructureStore store;
                    Table::AddUnrealStructures(store, first, "BigActor");
                    const Table::UnrealFill more = Table::FillUnrealObject(runtime, fake->BigInstance, true, 2 * Table::kUnrealFieldLimit);
                    const auto* whole = StructNamed(more, child);
                    CHECK(!more.Truncated && !more.Incomplete && more.CutStructs.empty());
                    CHECK_MSG(whole && whole->size() == 7000 && has(*whole, "Value_6999"), "big struct: " + std::to_string(whole ? whole->size() : 0) + " struct rows after Load More");
                    Table::AddUnrealStructures(store, more, "BigActor");
                    CHECK_MSG(store.Find(child)->Fields.size() == static_cast<std::size_t>(Table::kUnrealFieldLimit), "big struct: not known as cut, kept");
                    Table::AddUnrealStructures(store, more, "BigActor", first.CutStructs);
                    const Table::StructDefinition* stored = store.Find(child);
                    CHECK_MSG(stored && stored->Fields.size() == 7000, "big struct: the stored definition grows with Load More");

                    Table::StructureStore edited;
                    Table::AddUnrealStructures(edited, first, "BigActor");
                    edited.Find(child)->Fields[0].Name = "Renamed";
                    Table::AddUnrealStructures(edited, more, "BigActor", first.CutStructs);
                    CHECK_MSG(edited.Find(child)->Fields.size() == static_cast<std::size_t>(Table::kUnrealFieldLimit) && edited.Find(child)->Fields[0].Name == "Renamed",
                        "big struct: a definition the user changed is kept");
                }
            }
            for (const int count : { Target::UnrealRuntime::kMaxFields, Target::UnrealRuntime::kMaxFields + 1 })
            {
                // The reporter's boundary: a chain of exactly kMaxFields properties is complete, one more is cut and a higher
                // limit reads the last one.
                const std::string label = "chain of " + std::to_string(count);
                FakeUnreal::Builder builder;
                Target::UnrealRuntime runtime;
                if (const auto fake = resolve(builder, { .BigClass = true, .BigFields = count }, runtime, label.c_str()))
                {
                    const bool over = count > Target::UnrealRuntime::kMaxFields;
                    const Target::UnrealFieldList list = runtime.FieldList(fake->BigClass);
                    CHECK_MSG(list.Complete == !over && list.CanContinue == over && list.Fields.size() == static_cast<std::size_t>(Target::UnrealRuntime::kMaxFields),
                        label + ": " + std::to_string(list.Fields.size()) + " fields, complete " + std::to_string(list.Complete));
                    const Target::UnrealFieldList more = runtime.FieldList(fake->BigClass, false, count);
                    CHECK_MSG(more.Complete && more.Fields.size() == static_cast<std::size_t>(count) &&
                        std::any_of(more.Fields.begin(), more.Fields.end(), [&](const Target::UnrealField& f) { return f.Name == "Value_" + std::to_string(count - 1); }),
                        label + ": the last property with a higher limit");
                }
            }
            for (const int count : { Table::kUnrealFieldLimit, Table::kUnrealFieldLimit + 1 })
            {
                // An embedded struct of exactly the fill's limit is no cut; one field more is, and Load More shows it.
                const std::string label = "struct of " + std::to_string(count);
                FakeUnreal::Builder builder;
                Target::UnrealRuntime runtime;
                if (const auto fake = resolve(builder, { .BigClass = true, .BigFields = count, .BigStruct = true }, runtime, label.c_str()))
                {
                    const bool over = count > Table::kUnrealFieldLimit;
                    const std::string child = runtime.CppName(fake->BigStruct);
                    const Table::UnrealFill fill = Table::FillUnrealObject(runtime, fake->BigInstance, true);
                    const auto* rows = StructNamed(fill, child);
                    CHECK_MSG(fill.Truncated == over && fill.CutStructs.empty() == !over && rows && rows->size() == static_cast<std::size_t>(Table::kUnrealFieldLimit),
                        label + ": " + std::to_string(rows ? rows->size() : 0) + " struct rows, cut " + std::to_string(fill.Truncated));
                    if (over)
                    {
                        const Table::UnrealFill more = Table::FillUnrealObject(runtime, fake->BigInstance, true, 2 * Table::kUnrealFieldLimit);
                        const auto* all = StructNamed(more, child);
                        CHECK_MSG(!more.Truncated && all && all->size() == static_cast<std::size_t>(count) && has(*all, "Value_" + std::to_string(count - 1)),
                            label + ": Load More shows the last field");
                    }
                }
            }
            for (const bool inStruct : { false, true })
            {
                // A link that is not a pointer: the definition is incomplete, and a higher limit cannot help.
                const char* label = inStruct ? "broken struct chain" : "broken class chain";
                FakeUnreal::Builder builder;
                Target::UnrealRuntime runtime;
                if (const auto fake = resolve(builder, { .BigClass = true, .BigFields = 100, .BigStruct = inStruct, .BrokenChain = true }, runtime, label))
                {
                    const std::uint64_t owner = inStruct ? fake->BigStruct : fake->BigClass;
                    const Target::UnrealFieldList list = runtime.FieldList(owner, false, 1000);
                    CHECK_MSG(list.Fields.size() == 51 && !list.Complete && !list.CanContinue, std::string(label) + ": " + std::to_string(list.Fields.size()) + " fields");
                    const Table::UnrealFill fill = Table::FillUnrealObject(runtime, fake->BigInstance, true);
                    CHECK_MSG(fill.Incomplete && !fill.Truncated, label);
                    CHECK_MSG(inStruct ? fill.CutStructs == std::vector<std::string>{ runtime.CppName(fake->BigStruct) } : fill.CutStructs.empty(), label);
                }
            }
        }

        // #8 follow-up: manifold.unreal.fields says whether the property chains were read to their end, and a higher
        // node limit reads the property past kMaxFields.
        void LuaFieldChains(Engine& engine)
        {
            UnrealSession& session = engine.Unreal();
            const auto run = [&](const FakeUnreal::Variant& variant, const std::string& label, const std::string& code)
                {
                    FakeUnreal::Builder builder;
                    CHECK_MSG(builder.Build(variant), label);
                    const Fake fake = Widen(builder.Fake);
                    session.Config().NamePool = fake.Pool;
                    session.Config().Objects = fake.Objects;
                    const Status status = session.ResolveNow();
                    CHECK_MSG(status.Ok(), label + ": " + status.Text);
                    std::string result;
                    const Status lua = engine.Lua().RunWithResult(code, "unreal fields", result);
                    CHECK_MSG(lua.Ok() && result == "ok", label + ": " + (lua.Ok() ? result : lua.Text));
                };
            for (const int count : { Target::UnrealRuntime::kMaxFields, Target::UnrealRuntime::kMaxFields + 1 })
            {
                run({ .BigClass = true, .BigFields = count }, "lua chain of " + std::to_string(count), Format(R"LUA(
                    local unreal = manifold.unreal
                    local count, limit = %d, %d
                    local last = "Value_" .. (count - 1)
                    local field, problem = unreal.field("BigActor", last)
                    if count > limit then
                      if field ~= nil or problem == nil or problem.code ~= "ME-4205" then return "field past the limit: " .. tostring(problem and problem.code) end
                    elseif field == nil or field.name ~= last then return "field: " .. tostring(problem and problem.code) end
                    local list, complete = unreal.fields("BigActor")
                    if #list ~= limit or complete ~= (count <= limit) then return "fields: " .. #list .. ", complete " .. tostring(complete) end
                    local more, done = unreal.fields("BigActor", false, count)
                    if #more ~= count or done ~= true or more[#more].name ~= last then return "fields with a higher limit: " .. #more .. ", complete " .. tostring(done) end
                    return "ok")LUA", count, Target::UnrealRuntime::kMaxFields));
            }
            run({ .BigClass = true, .BigFields = 3, .LoopChain = true }, "lua chain that links back", R"LUA(
                local unreal = manifold.unreal
                local list, complete = unreal.fields("BigActor", false, 65536)
                if #list ~= 3 or complete ~= false then return "fields: " .. #list .. ", complete " .. tostring(complete) end
                local field, problem = unreal.field("BigActor", "Missing")
                if field ~= nil or problem == nil or problem.code ~= "ME-4205" then return "field: " .. tostring(problem and problem.code) end
                return "ok")LUA");
            run({ .BigClass = true, .BigFields = Target::UnrealRuntime::kMaxFields + 1, .LoopChain = true }, "lua chain that links back past the first read", Format(R"LUA(
                local unreal = manifold.unreal
                local first, cut = unreal.fields("BigActor")
                if #first ~= %d or cut ~= false then return "first read: " .. #first .. ", complete " .. tostring(cut) end
                local list, complete = unreal.fields("BigActor", false, %d)
                if #list ~= %d or complete ~= false then return "read on: " .. #list .. ", complete " .. tostring(complete) end
                return "ok")LUA", Target::UnrealRuntime::kMaxFields, 2 * Target::UnrealRuntime::kMaxFields, Target::UnrealRuntime::kMaxFields + 1));
            const int ceiling = 16 * Target::UnrealRuntime::kMaxFields;
            run({ .BigClass = true, .BigFields = ceiling + 1 }, "lua chain longer than the highest limit", Format(R"LUA(
                local list, complete = manifold.unreal.fields("BigActor", false, math.maxinteger)
                if #list ~= %d or complete ~= false then return "fields: " .. #list .. ", complete " .. tostring(complete) end
                return "ok")LUA", ceiling));
            session.Stop();
            session.Config() = Target::UnrealConfig{};
        }

        // #8: Functions() walks each class's child chain under the same node limit. A chain of exactly kMaxFields nodes is
        // complete and its last function is found; one node more is cut (CanContinue) and a higher limit finds it; a link
        // that is no pointer breaks the chain.
        void FunctionChains(Engine& engine)
        {
            constexpr int kLimit = Target::UnrealRuntime::kMaxFields;
            for (const int nodes : { kLimit, kLimit + 1 })
            {
                for (const bool broken : { false, true })
                {
                    if (broken && nodes != kLimit)
                        continue;
                    const std::string label = "UE3 function chain of " + std::to_string(nodes) + (broken ? ", broken" : "");
                    FakeUnreal3::Builder builder;
                    CHECK_MSG(builder.Build(false), label);
                    std::uintptr_t last = 0;
                    const std::uintptr_t holder = builder.LongChain(nodes, &last, broken);
                    CHECK_MSG(holder && last, label);
                    Target::UnrealRuntime runtime;
                    const Status status = runtime.Resolve(engine.Process(), Target::UnrealConfig{}, true, nullptr);
                    CHECK_MSG(status.Ok(), label + ": " + status.Text);
                    if (!status || !holder)
                        continue;
                    const Target::UnrealFunctionList list = runtime.FunctionList(holder, false);
                    const bool found = std::any_of(list.Functions.begin(), list.Functions.end(), [&](const Target::UnrealFunction& f) { return f.Address == last; });
                    if (broken)
                    {
                        CHECK_MSG(!list.Complete && !list.CanContinue && !found, label + ": complete " + std::to_string(list.Complete));
                        continue;
                    }
                    const bool over = nodes > kLimit;
                    CHECK_MSG(list.Complete == !over && list.CanContinue == over && found == !over,
                        label + ": complete " + std::to_string(list.Complete) + ", last function " + (found ? "found" : "missing"));
                    if (over)
                    {
                        const Target::UnrealFunctionList more = runtime.FunctionList(holder, false, nodes);
                        CHECK_MSG(more.Complete && more.Functions.size() == 1 && more.Functions.front().Address == last, label + ": a higher limit finds the last function");
                    }
                }
            }
        }

        void VariantLayout(Engine& engine, const FakeUnreal::Variant& variant, const char* label)
        {
            using namespace FakeUnreal;
            Builder builder;
            CHECK_MSG(builder.Build(variant), label);
            const Fake fake = Widen(builder.Fake);
            Target::UnrealRuntime runtime;
            const Status status = runtime.Resolve(engine.Process(), Target::UnrealConfig{}, true, nullptr);
            CHECK_MSG(status.Ok(), std::string(label) + ": " + status.Text);
            if (!status)
                return;
            const int component = variant.Doubles ? 8 : 4;
            const int locationAt = variant.Doubles ? kLocationDouble : kLocation;
            const Target::UnrealLayout& l = runtime.Layout();
            CHECK_MSG(l.Component == component && l.Offset == kNative.FieldOffset && l.Size == kNative.FieldSize && l.Next == kNative.FieldNext, label);
            CHECK_MSG(runtime.Type("Field") == fake.FieldClass, label);
            if (variant.ShadowField)
                CHECK_MSG(builder.ShadowField < fake.FieldClass && runtime.Index()->List.size() > 0, label);
            CHECK_MSG(runtime.StructSize(fake.Vector) == 3 * component, label);
            const auto location = runtime.FindField(fake.SceneComponent, "RelativeLocation");
            CHECK_MSG(location && location->Size == 3 * component && location->Start() == locationAt && location->Inner == fake.Vector, label);
            const Table::UnrealFill vector = Table::FillFromUnreal(runtime, fake.SceneInstance + static_cast<std::uint64_t>(locationAt), {}, true);
            CHECK_MSG(vector.Handled && vector.Fields.size() == 3, label);
            if (vector.Fields.size() == 3)
            {
                const auto z = std::find_if(vector.Fields.begin(), vector.Fields.end(), [](const Table::StructField& f) { return f.Name.rfind("Z", 0) == 0; });
                CHECK_MSG(z != vector.Fields.end() && z->Offset == 2 * component && z->Type == (variant.Doubles ? Scan::ValueType::Double : Scan::ValueType::Float), label);
            }
            const Table::UnrealFill scene = Table::FillUnrealObject(runtime, fake.SceneInstance, true);
            const auto relative = std::find_if(scene.Fields.begin(), scene.Fields.end(), [](const Table::StructField& f) { return f.Name == "RelativeLocation"; });
            CHECK_MSG(relative != scene.Fields.end() && relative->ChildStructure == "FVector" && relative->Offset == locationAt && relative->Size == 3 * component, label);
            CHECK_MSG(scene.Structs.size() == 1 && scene.Structs.front().first == "FVector" && scene.Structs.front().second.size() == 3 &&
                scene.Structs.front().second[1].Offset == component, label);
            const auto entries = runtime.EnumEntries(fake.Mode);
            const std::int64_t last = variant.NarrowEnum || variant.SplitEnum ? 6 : 2;
            CHECK_MSG(entries.size() == 3 && entries.back().Name == (variant.NoMaxEnum ? "EMyMode::C" : "EMyMode_MAX") && entries.back().Value == last && entries[1].Name == "EMyMode::B", label);
            CHECK_MSG(runtime.Engine() == fake.Engine, label);
        }

        void SessionAndLua(Engine& engine, const Fake& fake, const FakeUnreal::Offsets& o)
        {
            using namespace FakeUnreal;
            UnrealSession& session = engine.Unreal();
            session.Config().NamePool = fake.Pool;
            session.Config().Objects = fake.Objects;
            const Status status = session.ResolveNow();
            CHECK_MSG(status.Ok(), status.Text);
            CHECK(session.Ready());
            const Lua::CustomType* fname = engine.Lua().FindCustomType(Target::kUnrealFNameType);
            CHECK(fname != nullptr);
            if (fname)
            {
                std::uint8_t bytes[8] = {};
                CHECK(engine.Process()->ReadExact(fake.ActorInstance + static_cast<std::uint64_t>(o.Name), bytes, 8));
                std::string text;
                CHECK(engine.Lua().CustomToText(*fname, bytes, 0, text) && text == "MyActor");
                std::vector<std::uint8_t> back;
                CHECK(engine.Lua().CustomFromText(*fname, "MyActor", 0, back) && back.size() == 8 && std::memcmp(back.data(), bytes, 8) == 0);
            }
            const Lua::CustomType* fstring = engine.Lua().FindCustomType(Target::kUnrealFStringType);
            CHECK(fstring != nullptr);
            if (fstring)
            {
                std::uint8_t bytes[16] = {};
                const std::int32_t count = 6;
                std::memcpy(bytes, &fake.Text, static_cast<std::size_t>(o.Pointer));
                std::memcpy(bytes + o.Pointer, &count, 4);
                std::memcpy(bytes + o.Pointer + 4, &count, 4);
                std::string text;
                CHECK_MSG(engine.Lua().CustomToText(*fstring, bytes, 0, text) && text == "Hello", text);
                CHECK(fstring->ByteCount() == o.Pointer + 8);
                std::string narrow;
                CHECK_MSG(engine.Lua().CustomToText(*fstring, std::span<const std::uint8_t>(bytes, static_cast<std::size_t>(o.Pointer) + 8), 0, narrow) && narrow == "Hello", narrow);
            }
            const Lua::CustomType* index = engine.Lua().FindCustomType(Target::kUnrealObjectIndexType);
            CHECK(index != nullptr);
            if (index)
            {
                const std::uint8_t bytes[8] = { 16, 0, 0, 0, 0, 0, 0, 0 };
                std::string text;
                CHECK_MSG(engine.Lua().CustomToText(*index, bytes, 0, text) && text == "MyActor (Actor)", text);
            }
            const auto symbol = engine.Evaluate("[" + Hex(fake.ActorInstance) + "+Actor_RootComponent]+SceneComponent_RelativeLocation");
            CHECK(symbol == fake.SceneInstance + kLocation);
            std::string result;
            const std::string code = Format(R"LUA(
                local unreal = manifold.unreal
                local actor = 0x%llX
                local extra = %d
                if unreal.status().state ~= "ready" then return "state " .. unreal.status().state end
                local symbol, offset = unreal.offset("Actor", "RootComponent")
                if symbol ~= "Actor_RootComponent" or offset ~= 0x130 then return "offset " .. tostring(symbol) end
                if unreal.field("Actor", "Health").typeText ~= "float" then return "health" end
                if unreal.cppName("Actor") ~= "AActor" then return "cpp" end
                local vector = unreal.fields("Vector")
                if #vector ~= 3 or vector[2].name ~= "Y" then return "vector" end
                if #unreal.enum("EMyMode") ~= 3 then return "enum" end
                if unreal.engine() == nil then return "engine" end
                local address, expression = unreal.walk(actor, { "RootComponent", "RelativeLocation" }, "A")
                if expression ~= "[A+Actor_RootComponent]+SceneComponent_RelativeLocation" then return "walk " .. tostring(expression) end
                if not unreal.isObject(actor) or unreal.isObject(actor + 8) then return "isObject" end
                if not unreal.claims(actor + 0x200) then return "claims" end
                local object, class = unreal.owner(actor + 0x204)
                if object ~= actor or class ~= unreal.type("Actor") then return "owner" end
                local none, problem = unreal.field("Actor", "Nope")
                if none ~= nil or problem.code ~= "ME-4203" then return "no property" end
                local missing, typeProblem = unreal.fields("AActor")
                if missing ~= nil or typeProblem.code ~= "ME-4202" then return "unknown type" end
                if #unreal.dump("Actor") ~= 5 then return "dump" end
                unreal.configure({ symbols = false })
                if manifold.process.address("Actor_RootComponent") ~= nil then return "symbols still on" end
                unreal.configure({ symbols = true, layout = { extra = extra } })
                if unreal.config().layout.extra ~= extra then return "config layout" end
                unreal.configure({ layout = false })
                if next(unreal.config().layout) ~= nil then return "layout not cleared" end
                return "ok")LUA",
                static_cast<unsigned long long>(fake.ActorInstance), o.Extra);
            const Status lua = engine.Lua().RunWithResult(code, "unreal api", result);
            CHECK_MSG(lua.Ok() && result == "ok", lua.Ok() ? result : lua.Text);
            session.Stop();
            CHECK(session.Stopped() && !session.Ready());
            CHECK(!engine.Evaluate("Actor_RootComponent").has_value());
            session.Config() = Target::UnrealConfig{};
        }

        void AutorunSkip(Engine& engine)
        {
            const std::filesystem::path folder = std::filesystem::temp_directory_path() / ("manifold-ue-skip-" + std::to_string(::GetCurrentProcessId()));
            std::error_code ignored;
            std::filesystem::create_directories(folder, ignored);
            const std::filesystem::path old = folder / "Manifold-UE.lua";
            const std::filesystem::path other = folder / "Other.lua";
            {
                std::ofstream(old) << "local RUNTIME_STATE_KEY = \"__MANIFOLD_UE_RUNTIME__\"\nOLD_UE_RAN = true\n";
                std::ofstream(other) << "OTHER_RAN = true\n";
            }
            CHECK(engine.Lua().RunAutorun(folder).Ok());
            std::string result;
            CHECK(engine.Lua().RunWithResult("return tostring(OLD_UE_RAN) .. ' ' .. tostring(OTHER_RAN)", "autorun skip", result).Ok() && result == "nil true");
            std::filesystem::remove(old, ignored);
            std::filesystem::remove(other, ignored);
            std::filesystem::remove(folder, ignored);
        }

        int RunUnrealLive(const std::vector<std::string>& arguments)
        {
            std::string name;
            for (const std::string& argument : arguments)
            {
                if (argument.rfind("--process=", 0) == 0)
                    name = argument.substr(10);
            }
            Settings settings;
            Engine engine(settings);
            engine.Lua().Run("__manifoldHeadless = true", "headless");
            engine.Unreal().Config().AutoStart = false;
            const Status opened = engine.OpenProcessByName(name);
            if (!opened)
            {
                std::printf("%s\n", opened.Text.c_str());
                return 1;
            }
            Target::UnrealRuntime runtime;
            const auto started = std::chrono::steady_clock::now();
            const Status status = runtime.Resolve(engine.Process(), Target::UnrealConfig{}, false, nullptr);
            std::printf("resolve: %s (%.2f s)\n", status.Ok() ? "ok" : status.Text.c_str(), std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count());
            if (!status)
            {
                // What the probes got that far, and the first object headers as pointer-sized words with the name.
                const Target::UnrealLayout& l = runtime.Layout();
                std::printf("so far: item %X+%X index %X class %X name %X outer %X super %X props %X fname %X next %X offset %X size %X, %d objects\n", l.ItemSize, l.ItemOffset,
                    l.Index, l.Class, l.Name, l.Outer, l.Super, l.ChildProperties, l.FieldName, l.Next, l.Offset, l.Size, runtime.Count());
                const int width = engine.Process()->PointerSize();
                for (int i = 0; i < 24 && i < runtime.Count(); ++i)
                {
                    const std::uint64_t object = runtime.ObjectAt(i).value_or(0);
                    std::printf("  [%2d] %llX %-28s", i, static_cast<unsigned long long>(object), runtime.NameOf(object).value_or("-").c_str());
                    for (int at = 0; object && at < 0x70; at += width)
                        std::printf(" %0*llX", width * 2, static_cast<unsigned long long>(engine.Process()->ReadPointer(object + static_cast<std::uint64_t>(at)).value_or(0)));
                    std::printf("\n");
                }
                engine.CloseProcess();
                return 1;
            }
            const Target::UnrealSummary& s = runtime.Summary();
            const Target::UnrealLayout& l = runtime.Layout();
            std::printf("names %s at %llX, objects at %llX (%s), %d objects, %zu types, %s\n", s.LegacyNames ? "GNames" : "FNamePool", static_cast<unsigned long long>(s.NamePool),
                static_cast<unsigned long long>(s.Objects), s.ObjectsSource.c_str(), s.ObjectCount, s.TypeCount, s.Timings.c_str());
            std::printf("layout: item %X+%X index %X class %X name %X outer %X super %X props %X fname %X next %X offset %X size %X extra %X structsize %X children %X/%X flags %X fclass %X %s %d\n",
                l.ItemSize, l.ItemOffset, l.Index, l.Class, l.Name, l.Outer, l.Super, l.ChildProperties, l.FieldName, l.Next, l.Offset, l.Size, l.Extra, l.StructSize,
                l.Children, l.ChildNext, l.FunctionFlags, l.FieldClass, l.FField ? "FField" : "UProperty", l.Component);
            const std::uint64_t actor = runtime.Type("Actor");
            const auto fields = runtime.Fields(actor);
            std::printf("Actor %llX: %zu fields, size %d, cpp %s\n", static_cast<unsigned long long>(actor), fields.size(), runtime.StructSize(actor).value_or(-1), runtime.CppName(actor).c_str());
            for (std::size_t i = 0; i < fields.size() && i < 8; ++i)
                std::printf("  +%04X %-40s %s (%s)\n", fields[i].Start(), runtime.TypeText(fields[i]).c_str(), fields[i].Name.c_str(), fields[i].Owner.c_str());
            const std::uint64_t world = runtime.World();
            const std::uint64_t controller = runtime.Controller();
            const std::uint64_t pawn = runtime.Pawn();
            std::printf("engine %llX %s | world %llX %s | controller %llX %s | pawn %llX %s\n", static_cast<unsigned long long>(runtime.Engine()),
                runtime.FullName(runtime.Engine()).c_str(), static_cast<unsigned long long>(world), runtime.NameOf(world).value_or("-").c_str(),
                static_cast<unsigned long long>(controller), runtime.NameOf(runtime.ClassOf(controller)).value_or("-").c_str(), static_cast<unsigned long long>(pawn),
                runtime.NameOf(runtime.ClassOf(pawn)).value_or("-").c_str());
            if (pawn)
            {
                for (const std::uint64_t offset : { 0x10ull, 0x130ull, 0x200ull })
                    std::printf("whois pawn+%llX: %s\n", static_cast<unsigned long long>(offset), runtime.Whois(pawn + offset).value_or("-").c_str());
                const auto started2 = std::chrono::steady_clock::now();
                const Table::UnrealFill fill = Table::FillUnrealObject(runtime, pawn, true);
                std::printf("pawn dissect: %zu fields, %zu arrays (%.3f s)\n", fill.Fields.size(), fill.Arrays.size(),
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - started2).count());
                for (std::size_t i = 0; i < fill.Fields.size() && i < 12; ++i)
                    std::printf("  +%04X %s%s\n", fill.Fields[i].Offset, fill.Fields[i].Name.c_str(), fill.Fields[i].CustomType.empty() ? "" : ("  [" + fill.Fields[i].CustomType + "]").c_str());
            }
            const auto functions = runtime.Functions(runtime.Type("PlayerController"), false);
            std::printf("PlayerController: %zu own functions", functions.size());
            if (!functions.empty())
                std::printf(", first %s flags %X with %zu parameters", functions.front().Name.c_str(), functions.front().Flags, functions.front().Parameters.size());
            std::printf("\n");
            const std::shared_ptr<const Target::UnrealTypeIndex> index = runtime.Index();
            std::size_t enums = 0;
            std::size_t read = 0;
            std::string sample;
            std::vector<std::string> unread;
            for (const auto& type : index->List)
            {
                if (type.Kind != Target::UnrealKind::Enum)
                    continue;
                ++enums;
                const auto entries = runtime.EnumEntries(type.Object);
                if (entries.empty())
                {
                    if (unread.size() < 8)
                        unread.push_back(type.Name);
                    continue;
                }
                ++read;
                if (sample.empty() && entries.size() >= 3)
                    sample = type.Name + ": " + std::to_string(entries.size()) + " entries, first " + entries.front().Name + " = " + std::to_string(entries.front().Value) +
                             ", last " + entries.back().Name + " = " + std::to_string(entries.back().Value);
            }
            std::printf("enums: %zu of %zu read%s%s\n", read, enums, sample.empty() ? "" : ", e.g. ", sample.c_str());
            if (!unread.empty())
                std::printf("enums not read: %s\n", Join(unread, ", ").c_str());
            const auto realUnread = std::find_if(unread.begin(), unread.end(), [](const std::string& name) { return name.rfind("Default__", 0) != 0; });
            if (read == 0 || realUnread != unread.end())
            {
                const std::uint64_t probe = read == 0 ? (runtime.Enum("ETickingGroup") ? runtime.Enum("ETickingGroup") : runtime.Enum("ECollisionChannel")) : runtime.Enum(*realUnread);
                std::printf("enum probe %llX:\n", static_cast<unsigned long long>(probe));
                for (std::uint64_t offset = 0; probe && offset < 0x90; offset += 8)
                {
                    const std::uint64_t value = engine.Process()->ReadPointer(probe + offset).value_or(0);
                    const std::string name = runtime.NameAt(probe + offset).value_or("");
                    std::printf("  +%02llX %016llX  %s\n", static_cast<unsigned long long>(offset), static_cast<unsigned long long>(value), name.size() < 60 ? name.c_str() : "");
                }
                for (std::uint64_t offset = 0x30; probe && offset <= 0x60; offset += 8)
                {
                    const std::uint64_t value = engine.Process()->ReadPointer(probe + offset).value_or(0) & ~std::uint64_t(7);
                    if (value < 0x10000 || value > 0x7FFFFFFFFFFFull)
                        continue;
                    std::printf("  [+%02llX] -> %llX:\n", static_cast<unsigned long long>(offset), static_cast<unsigned long long>(value));
                    for (std::uint64_t at = 0; at < 0x60; at += 8)
                    {
                        const std::uint64_t word = engine.Process()->ReadPointer(value + at).value_or(0);
                        const std::string name = runtime.NameAt(value + at).value_or("");
                        std::printf("      +%02llX %016llX  %s\n", static_cast<unsigned long long>(at), static_cast<unsigned long long>(word), name.size() < 60 ? name.c_str() : "");
                    }
                }
            }
            std::printf("symbol Actor_RootComponent = %s, SceneComponent_RelativeLocation = %s, offline %s\n",
                runtime.ResolveSymbol("Actor_RootComponent") ? Hex(*runtime.ResolveSymbol("Actor_RootComponent")).c_str() : "-",
                runtime.ResolveSymbol("SceneComponent_RelativeLocation") ? Hex(*runtime.ResolveSymbol("SceneComponent_RelativeLocation")).c_str() : "-",
                runtime.IsOffline() ? (*runtime.IsOffline() ? "yes" : "no") : "?");
            engine.CloseProcess();
            return 0;
        }
    }
}

namespace Manifold::Tests
{
    namespace
    {
        struct UnrealTarget
        {
            PROCESS_INFORMATION Info{};

            UnrealTarget() = default;
            UnrealTarget(const UnrealTarget&) = delete;
            UnrealTarget& operator=(const UnrealTarget&) = delete;

            ~UnrealTarget()
            {
                if (Info.hProcess)
                {
                    ::TerminateProcess(Info.hProcess, 0);
                    ::WaitForSingleObject(Info.hProcess, 3000);
                    ::CloseHandle(Info.hProcess);
                    ::CloseHandle(Info.hThread);
                }
            }

            bool Start(const std::filesystem::path& path, const wchar_t* argument = L"--unreal")
            {
                SECURITY_ATTRIBUTES security{ sizeof(security), nullptr, TRUE };
                HANDLE read = nullptr;
                HANDLE write = nullptr;
                if (!::CreatePipe(&read, &write, &security, 0))
                    return false;
                ::SetHandleInformation(read, HANDLE_FLAG_INHERIT, 0);
                STARTUPINFOW startup{ sizeof(startup) };
                startup.dwFlags = STARTF_USESTDHANDLES;
                startup.hStdOutput = write;
                startup.hStdError = write;
                std::wstring command = L"\"" + path.wstring() + L"\" " + argument;
                const BOOL started = ::CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &Info);
                ::CloseHandle(write);
                std::string text;
                char buffer[512];
                DWORD got = 0;
                while (started && text.find("shoot at") == std::string::npos)
                {
                    if (!::ReadFile(read, buffer, sizeof(buffer), &got, nullptr) || got == 0)
                        break;
                    text.append(buffer, got);
                }
                ::CloseHandle(read);
                return started && text.find("shoot at") != std::string::npos;
            }
        };

        void SyntheticTarget(const std::filesystem::path& targetPath, const FakeUnreal::Offsets& o, const char* label)
        {
            std::error_code missing;
            if (!std::filesystem::exists(targetPath, missing))
            {
                Skip("the test target " + targetPath.string() + " was not built");
                return;
            }
            UnrealTarget target;
            const bool started = target.Start(targetPath);
            CHECK_MSG(started, "could not start " + WideToUtf8(targetPath.wstring()) + " --unreal");
            if (!started)
                return;
            Settings settings;
            Engine engine(settings);
            engine.Lua().Run("__manifoldHeadless = true", "headless");
            engine.Unreal().Config().AutoStart = false;
            const Status opened = engine.OpenProcess(MakeProcessId(target.Info.dwProcessId));
            CHECK_MSG(opened.Ok(), opened.Text);
            if (!opened)
                return;
            const Target::Process& process = *engine.Process();
            CHECK_MSG(process.PointerSize() == o.Pointer, label);
            const std::string stem = std::filesystem::path(process.Name()).stem().string();
            const std::uint64_t table = engine.Evaluate(stem + ".g_unrealFake").value_or(0);
            CHECK_MSG(table != 0, label);
            const Fake fake = ReadFake(process, table);
            CHECK_MSG(fake.Pool != 0 && fake.Objects != 0 && fake.ActorInstance != 0, label);
            if (fake.Pool && fake.Objects && fake.ActorInstance)
            {
                CHECK_MSG(fake.ActorInstance % 8 == static_cast<std::uint64_t>(o.ObjectBias), label);
                SyntheticLayout(engine, fake, o, Target::UnrealConfig{}, label);
                Target::UnrealConfig configured;
                configured.NamePool = fake.Pool;
                configured.Objects = fake.Objects;
                configured.Layout["extra"] = o.Extra;
                SyntheticLayout(engine, fake, o, configured, label);
                Target::UnrealConfig pattern;
                pattern.NamePatterns.push_back({ .Bytes = "4D 46 55 45 50 4F 4F 4C", .Offset = 8, .Relative = false });
                pattern.ObjectPatterns.push_back({ .Bytes = "4D 46 55 45 4F 42 4A 53", .Offset = 8, .Relative = false });
                Target::UnrealRuntime byPattern;
                const Status found = byPattern.Resolve(engine.Process(), pattern, true, nullptr);
                CHECK_MSG(found.Ok() && byPattern.Summary().ObjectsSource == "pattern" && byPattern.Summary().NamePool == fake.Pool && byPattern.Summary().Objects == fake.Objects,
                    std::string(label) + ": " + (found.Ok() ? byPattern.Summary().ObjectsSource : found.Text));
                SessionAndLua(engine, fake, o);
            }
            engine.CloseProcess();
            DWORD code = 0;
            ::GetExitCodeProcess(target.Info.hProcess, &code);
            CHECK_MSG(code == STILL_ACTIVE, std::string(label) + ": the target ended with " + Hex(code, 8));
        }
    }

    namespace
    {
        void SyntheticTarget3(const std::filesystem::path& targetPath, bool early, const std::string& label)
        {
            std::error_code missing;
            if (!std::filesystem::exists(targetPath, missing))
            {
                Skip("the test target " + targetPath.string() + " was not built");
                return;
            }
            UnrealTarget target;
            const bool started = target.Start(targetPath, early ? L"--unreal3-early" : L"--unreal3");
            CHECK_MSG(started, "could not start " + WideToUtf8(targetPath.wstring()) + " for " + label);
            if (!started)
                return;
            Settings settings;
            Engine engine(settings);
            engine.Lua().Run("__manifoldHeadless = true", "headless");
            engine.Unreal().Config().AutoStart = false;
            const Status opened = engine.OpenProcess(MakeProcessId(target.Info.dwProcessId));
            CHECK_MSG(opened.Ok(), opened.Text);
            if (!opened)
                return;
            const Target::Process& process = *engine.Process();
            const std::string stem = std::filesystem::path(process.Name()).stem().string();
            const std::uint64_t table = engine.Evaluate(stem + ".g_unreal3Fake").value_or(0);
            CHECK_MSG(table != 0, label);
            const Fake3 fake = table ? ReadFake3(process, table) : Fake3{};
            CHECK_MSG(fake.Names != 0 && fake.Objects != 0 && fake.ActorInstance != 0 && (fake.Early != 0) == early, label);
            if (fake.Names && fake.Objects && fake.ActorInstance)
                Ue3Checks(engine, fake, Ue3Offsets(process.PointerSize(), early), label);
            engine.CloseProcess();
            DWORD code = 0;
            ::GetExitCodeProcess(target.Info.hProcess, &code);
            CHECK_MSG(code == STILL_ACTIVE, label + ": the target ended with " + Hex(code, 8));
        }
    }

    int RunUnrealTests(const std::filesystem::path& target)
    {
        const int before = Totals().Failures;
        Settings settings;
        Engine engine(settings);
        engine.Lua().Run("__manifoldHeadless = true", "headless");
        engine.Unreal().Config().AutoStart = false;
        AutorunSkip(engine);
        const Status opened = engine.OpenProcess(MakeProcessId(::GetCurrentProcessId()));
        CHECK_MSG(opened.Ok(), opened.Text);
        if (!opened)
            return Totals().Failures - before;
        {
            FakeUnreal::Builder builder;
            CHECK(builder.Build());
            const Fake fake = Widen(builder.Fake);
            const FakeUnreal::Offsets& o = FakeUnreal::kNative;
            SyntheticLayout(engine, fake, o, Target::UnrealConfig{}, "search");
            Target::UnrealConfig configured;
            configured.NamePool = fake.Pool;
            configured.Objects = fake.Objects;
            configured.Layout["extra"] = o.Extra;
            SyntheticLayout(engine, fake, o, configured, "configured");
            {
                Target::UnrealRuntime late;
                CHECK(late.Resolve(engine.Process(), configured, true, nullptr).Ok());
                const std::shared_ptr<const Target::UnrealTypeIndex> first = late.Index();
                CHECK(!late.RefreshTypes());
                CHECK(late.Index() == first);
                CHECK(late.Type("LateBlueprint_C") == 0);
                CHECK(!late.ResolveSymbol("LateBlueprint_C"));
                const std::uint64_t loaded = builder.LoadClass(1500, "LateBlueprint_C");
                CHECK(late.Type("LateBlueprint_C") == 0);
                CHECK(late.RefreshTypes());
                CHECK(late.Type("lateblueprint_c") == loaded);
                CHECK(late.Index() != first && late.Index()->List.size() == first->List.size() + 1);
                CHECK(first->Types.count("lateblueprint_c") == 0);
                CHECK(late.Type("Actor") == fake.Actor && late.Enum("EMyMode") == fake.Mode);
                CHECK(!late.RefreshTypes());
            }
            Target::UnrealConfig wrong;
            wrong.NamePool = fake.Objects;
            Target::UnrealRuntime runtime;
            const Status refused = runtime.Resolve(engine.Process(), wrong, true, nullptr);
            CHECK(!refused.Ok() && refused.Code == ErrorCode::UnrealNotResolved && refused.Text.find("configured name table") != std::string::npos);
            Target::UnrealRuntime gated;
            const Status rejected = gated.Resolve(engine.Process(), Target::UnrealConfig{}, false, nullptr);
            CHECK(!rejected.Ok() && gated.Rejected());
            SessionAndLua(engine, fake, o);
        }
        for (const bool reverse : { false, true })
            VariantLayout(engine, { .Doubles = true, .ReverseChain = reverse, .ShadowField = true, .NarrowEnum = true }, reverse ? "UE5 variant, reversed chain" : "UE5 variant");
        VariantLayout(engine, { .ReverseChain = true }, "float vectors, reversed chain");
        VariantLayout(engine, { .Doubles = true, .SplitEnum = true }, "UE 5.7 split enum arrays");
        VariantLayout(engine, { .Doubles = true, .SplitEnum = true, .NoMaxEnum = true }, "UE 5.7 enum without _MAX");
        VariantLayout(engine, { .NoMaxEnum = true }, "enum without _MAX");
        VariantLayout(engine, { .Doubles = true, .SplitEnum = true, .CountsFirst = true }, "UE 5.8 object array with the counts first");
        VariantLayout(engine, { .Doubles = true, .SplitEnum = true, .VirtualFieldClass = true }, "UE 5.8 field class with a virtual table");
        {
            // Issue #4: a class with more rows than one fill writes is cut at the limit and says so; a fill with room for
            // more starts with the same rows (so expanded rows and the selection stay) and is complete.
            FakeUnreal::Builder builder;
            CHECK(builder.Build({ .BigClass = true }));
            const Fake fake = Widen(builder.Fake);
            Target::UnrealRuntime runtime;
            const Status status = runtime.Resolve(engine.Process(), Target::UnrealConfig{}, true, nullptr);
            CHECK_MSG(status.Ok(), "big class: " + status.Text);
            if (status)
            {
                CHECK(runtime.IsObject(fake.BigInstance) && runtime.ClassOf(fake.BigInstance) == fake.BigClass);
                CHECK(runtime.Fields(fake.BigClass).size() == static_cast<std::size_t>(FakeUnreal::kBigFields));
                const Table::UnrealFill first = Table::FillUnrealObject(runtime, fake.BigInstance, true);
                CHECK_MSG(first.Truncated && first.Fields.size() == static_cast<std::size_t>(Table::kUnrealFieldLimit), "big class: " + std::to_string(first.Fields.size()) + " rows");
                const Table::UnrealFill more = Table::FillUnrealObject(runtime, fake.BigInstance, true, 2 * Table::kUnrealFieldLimit);
                CHECK_MSG(!more.Truncated && more.Fields.size() > static_cast<std::size_t>(FakeUnreal::kBigFields), "big class: " + std::to_string(more.Fields.size()) + " rows after Load More");
                bool same = more.Fields.size() >= first.Fields.size();
                for (std::size_t i = 0; same && i < first.Fields.size(); ++i)
                    same = first.Fields[i].Name == more.Fields[i].Name && first.Fields[i].Offset == more.Fields[i].Offset;
                CHECK_MSG(same, "big class: Load More keeps the rows that were there");
                const auto last = std::find_if(more.Fields.begin(), more.Fields.end(), [](const Table::StructField& f) { return f.Name == "Value_6999"; });
                CHECK(last != more.Fields.end() && last->Offset == FakeUnreal::kBigFirst + 4 * (FakeUnreal::kBigFields - 1));
                CHECK(runtime.StructSize(fake.BigClass) == FakeUnreal::kBigSize);
            }
        }
        // Two properties can be written alike as a symbol: a name that is one stands for itself, others stand for none.
        for (const auto& [first, second, stands] : { std::tuple("Is Dead?", "Is Dead!", false), std::tuple("Max_Health", "Max Health", true) })
        {
            FakeUnreal::Builder builder;
            CHECK(builder.Build());
            const Fake fake = Widen(builder.Fake);
            Target::UnrealRuntime plain;
            CHECK(plain.Resolve(engine.Process(), Target::UnrealConfig{}, true, nullptr).Ok());
            const auto rename = [&](const char* from, const std::string& to)
                {
                    const auto field = plain.FindField(fake.Actor, from);
                    CHECK(field);
                    if (!field)
                        return;
                    const std::uint32_t name = builder.Name(to);
                    std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(field->Address) + FakeUnreal::kNative.FieldName), &name, sizeof(name));
                };
            rename("RootComponent", first);
            rename("Health", second);
            rename("Tags", "Big bHidden");
            builder.LoadClass(1500, "Actor_Big"); // its symbols start like those of Actor
            Target::UnrealRuntime runtime;
            CHECK(runtime.Resolve(engine.Process(), Target::UnrealConfig{}, true, nullptr).Ok());
            const auto symbol = runtime.ResolveSymbol(Target::UnrealRuntime::OffsetSymbol("Actor", second));
            CHECK_MSG(symbol == (stands ? std::optional<std::uint64_t>(FakeUnreal::kRoot) : std::nullopt),
                "the symbol of two properties, " + Target::UnrealRuntime::OffsetSymbol("Actor", second) + ", is the offset " + (symbol ? Hex(*symbol, 0) : "of none"));
            for (const auto& [name, offset] : { std::pair(second, FakeUnreal::kHealth), std::pair("Big bHidden", FakeUnreal::kTags) })
            {
                const auto walk = runtime.Walk(fake.ActorInstance, "A", { name });
                CHECK_MSG(walk.Ok() && walk->Address == fake.ActorInstance + offset && walk->Expression == Format("A+%X", offset),
                    std::string("the walk to ") + name + " at " + Hex(offset, 0) + " gives " + (walk.Ok() ? walk->Expression : walk.Error().Text) + ", a symbol that is not only its own");
            }
            UnrealSession& session = engine.Unreal();
            CHECK(session.ResolveNow().Ok());
            const auto handedOut = [&](const std::string& name)
                {
                    std::string result;
                    CHECK(engine.Lua().RunWithResult("local symbol, offset = manifold.unreal.offset('Actor', '" + name + "') return tostring(symbol) .. ' ' .. tostring(offset)", "offset", result).Ok());
                    return result;
                };
            const std::string own = stands ? Format("%s %d", Target::UnrealRuntime::OffsetSymbol("Actor", first).c_str(), FakeUnreal::kRoot) : "nil";
            CHECK_MSG(handedOut(first).starts_with(own), std::string("manifold.unreal.offset of ") + first + " gives " + handedOut(first) + ", not " + own);
            CHECK_MSG(handedOut(second).starts_with("nil ") && handedOut(second).find("stands for another property or for none") != std::string::npos,
                std::string("manifold.unreal.offset of ") + second + " gives " + handedOut(second) + ", a symbol that is not only its own");
            CHECK_MSG(handedOut("bHidden") == Format("Actor_bHidden %d", FakeUnreal::kHidden), handedOut("bHidden"));
            session.Stop();
            const auto hidden = runtime.ResolveSymbol("Actor_Big_bHidden");
            CHECK_MSG(hidden == static_cast<std::uint64_t>(FakeUnreal::kHidden), "Actor_Big_bHidden, bHidden of Actor_Big, is the offset " + Hex(hidden.value_or(0), 0) + " of \"Big bHidden\" of Actor");
        }
        {
            // The variable of a Blueprint keeps the blanks its author typed, a symbol has '_' in their place.
            FakeUnreal::Builder builder;
            CHECK(builder.Build());
            const Fake fake = Widen(builder.Fake);
            Target::UnrealRuntime plain;
            CHECK(plain.Resolve(engine.Process(), Target::UnrealConfig{}, true, nullptr).Ok());
            const auto health = plain.FindField(fake.Actor, "Health");
            CHECK(health);
            if (health)
            {
                const std::uint32_t renamed = builder.Name("Current Health");
                std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(health->Address) + FakeUnreal::kNative.FieldName), &renamed, sizeof(renamed));
                builder.LoadClass(1500, "LateBlueprint_C"); // lets the game know of the new names
                Target::UnrealRuntime runtime;
                CHECK(runtime.Resolve(engine.Process(), Target::UnrealConfig{}, true, nullptr).Ok());
                const auto walk = runtime.Walk(fake.ActorInstance, "A", { "Current Health" });
                CHECK_MSG(walk.Ok() && walk->Expression == "A+Actor_Current_Health", walk.Ok() ? walk->Expression : walk.Error().Text);
                CHECK_MSG(runtime.ResolveSymbol("Actor_Current_Health") == static_cast<std::uint64_t>(FakeUnreal::kHealth), "the symbol of a property with a blank in its name does not resolve");
                CHECK(!runtime.ResolveSymbol("Actor_Current_Nope"));
            }
        }
        // The entries of an enum are 12 or 16 bytes wide. With 5 or 9 of 12 bytes, every fourth place of 16 bytes meets an
        // entry, the last one among them. The array of the next enum lies behind it. The wide one ends with aliases behind its _MAX.
        for (const int width : { 12, 16 })
        {
            for (const int count : { 5, 9 })
            {
                FakeUnreal::Builder builder;
                CHECK(builder.Build());
                const Fake fake = Widen(builder.Fake);
                alignas(16) std::uint8_t arrays[2 * 16 * 9] = {};
                const std::size_t block = static_cast<std::size_t>((count * width + 15) & ~15);
                for (int i = 0; i < 2 * count; ++i)
                {
                    const int at = i % count;
                    const std::string name = std::string(i < count ? "ETeam" : "EOther") + (at == (width == 12 ? count - 1 : 3) ? "_MAX" : "::V" + std::to_string(at));
                    const std::uint32_t entry[3] = { builder.Name(name), 0, static_cast<std::uint32_t>(at) };
                    std::memcpy(arrays + (i < count ? 0 : block) + static_cast<std::size_t>(at * width), entry, sizeof(entry));
                }
                const std::uintptr_t data = reinterpret_cast<std::uintptr_t>(arrays);
                const std::int32_t counts[2] = { count, count };
                const std::uintptr_t slot = static_cast<std::uintptr_t>(fake.Mode) + FakeUnreal::kNative.EnumNames;
                std::memcpy(reinterpret_cast<void*>(slot), &data, sizeof(data));
                std::memcpy(reinterpret_cast<void*>(slot + sizeof(data)), counts, sizeof(counts));
                builder.LoadClass(1500, "LateBlueprint_C"); // lets the game know of the new names
                Target::UnrealRuntime runtime;
                CHECK(runtime.Resolve(engine.Process(), Target::UnrealConfig{}, true, nullptr).Ok());
                const auto entries = runtime.EnumEntries(fake.Mode);
                std::string wrong = entries.size() == static_cast<std::size_t>(count) ? "" : std::to_string(entries.size()) + " entries";
                for (std::size_t i = 0; i < entries.size(); ++i)
                {
                    if (!entries[i].Name.starts_with("ETeam") || entries[i].Value != static_cast<std::int64_t>(i))
                        wrong += " [" + std::to_string(i) + "] = " + std::to_string(entries[i].Value);
                }
                CHECK_MSG(wrong.empty(), "an enum with " + std::to_string(count) + " entries of " + std::to_string(width) + " bytes: " + wrong);
            }
        }
        {
            // The names of an enum need not share a prefix; these are 12 bytes wide.
            FakeUnreal::Builder builder;
            CHECK(builder.Build());
            const Fake fake = Widen(builder.Fake);
            alignas(16) std::uint8_t array[0x100] = {};
            const char* names[] = { "Idle", "Walk", "Run", "Jump", "Moves_MAX" };
            for (std::uint32_t i = 0; i < 5; ++i)
            {
                const std::uint32_t entry[3] = { builder.Name(names[i]), 0, i };
                std::memcpy(array + i * 12, entry, sizeof(entry));
            }
            const std::uintptr_t data = reinterpret_cast<std::uintptr_t>(array);
            const std::int32_t counts[2] = { 5, 5 };
            const std::uintptr_t slot = static_cast<std::uintptr_t>(fake.Mode) + FakeUnreal::kNative.EnumNames;
            std::memcpy(reinterpret_cast<void*>(slot), &data, sizeof(data));
            std::memcpy(reinterpret_cast<void*>(slot + sizeof(data)), counts, sizeof(counts));
            builder.LoadClass(1500, "LateBlueprint_C"); // lets the game know of the new names
            Target::UnrealRuntime runtime;
            CHECK(runtime.Resolve(engine.Process(), Target::UnrealConfig{}, true, nullptr).Ok());
            std::string read;
            for (const auto& entry : runtime.EnumEntries(fake.Mode))
                read += " " + entry.Name + "=" + std::to_string(entry.Value);
            CHECK_MSG(read == " Idle=0 Walk=1 Run=2 Jump=3 Moves_MAX=4", "5 entries of 12 bytes without a common prefix:" + read);
        }
        BigChains(engine);
        LuaFieldChains(engine);
        {
            FakeUnreal::Builder builder;
            CHECK(builder.Build({ .Containers = true }));
            const Fake fake = Widen(builder.Fake);
            Target::UnrealRuntime runtime;
            const Status status = runtime.Resolve(engine.Process(), Target::UnrealConfig{}, true, nullptr);
            CHECK_MSG(status.Ok(), "containers: " + status.Text);
            if (status)
            {
                for (const bool custom : { true, false })
                {
                    const std::string label = custom ? "containers, custom types" : "containers, no custom types";
                    const Table::UnrealFill fill = Table::FillUnrealObject(runtime, fake.SceneInstance, custom);
                    const auto at = [&](const std::string& name, int offset)
                        { return std::any_of(fill.Fields.begin(), fill.Fields.end(), [&](const Table::StructField& f) { return f.Name.rfind(name, 0) == 0 && f.Offset == offset; }); };
                    CHECK_MSG(at("Lookup.Elements", FakeUnreal::kLookup) && at("Title", 0x80) && at("Mesh", 0x98) && at("Partner", 0xC0) && at("Label", 0xD0) &&
                        at("OnHit.Object", 0xE0) && at("Target", 0xF0), label);
                    std::string inside;
                    for (const Table::StructField& f : fill.Fields)
                    {
                        if (f.Name == "(not reflected)" && f.Offset >= FakeUnreal::kLookup && f.Offset < FakeUnreal::kContainersEnd)
                            inside += " " + Hex(f.Offset, 0);
                    }
                    CHECK_MSG(inside.empty(), label + ": \"(not reflected)\" rows inside properties at" + inside);
                    CHECK_MSG(at("(not reflected)", FakeUnreal::kContainersEnd), label + ": the gap after the last property is still shown");
                    const int bufferEnd = FakeUnreal::kBuffer + FakeUnreal::kBufferDim;
                    std::string elements;
                    for (const Table::StructField& f : fill.Fields)
                    {
                        if (f.Name == "(not reflected)" && f.Offset >= FakeUnreal::kBuffer && f.Offset < bufferEnd)
                            elements += " " + Hex(f.Offset, 0);
                    }
                    CHECK_MSG(at("Buffer[63]", FakeUnreal::kBuffer + 63) && elements.empty(), label + ": \"(not reflected)\" rows inside Buffer[100] at" + elements);
                    CHECK_MSG(at("(not reflected)", bufferEnd), label + ": the gap after Buffer is still shown");
                }
            }
        }
        for (const bool early : { false, true })
        {
            FakeUnreal3::Builder builder;
            CHECK(builder.Build(early));
            Ue3Checks(engine, Widen3(builder.Fake), FakeUnreal3::Native(early), early ? "UE3 early" : "UE3 late");
        }
        FunctionChains(engine);
        {
            // No Actor.Location, and an owner pointer ahead of the class/struct/inner slot.
            FakeUnreal3::Builder builder;
            CHECK(builder.Build(false, true));
            const Fake3 fake = Widen3(builder.Fake);
            const FakeUnreal3::Offsets& o = FakeUnreal3::Native(false);
            Target::UnrealRuntime runtime;
            const Status status = runtime.Resolve(engine.Process(), Target::UnrealConfig{}, true, nullptr);
            CHECK_MSG(status.Ok(), "UE3 without Location: " + status.Text);
            if (status)
            {
                CHECK_MSG(runtime.Layout().Extra == o.Extra, Format("UE3 without Location: extra %X, expected %X", runtime.Layout().Extra, o.Extra));
                const auto location = runtime.FindField(fake.Actor, "WorldLocation");
                CHECK_MSG(location && location->Inner == fake.Vector && runtime.TypeText(*location) == "FVector", "UE3 without Location: WorldLocation");
                const auto tags = runtime.FindField(fake.Actor, "Tags");
                CHECK_MSG(tags && runtime.TypeText(*tags) == "TArray<FName>", "UE3 without Location: Tags");
                const auto owner = runtime.FindField(fake.Actor, "Owner");
                CHECK_MSG(owner && runtime.TypeText(*owner) == "AActor*", "UE3 without Location: Owner");
            }
        }
        {
            FakeUnreal3::Builder builder;
            CHECK(builder.Build(false));
            const Fake3 fake = Widen3(builder.Fake);
            const std::uint64_t amount = builder.FunctionLocal(builder.Fake.Destroy);
            Target::UnrealRuntime runtime;
            const Status status = runtime.Resolve(engine.Process(), Target::UnrealConfig{}, true, nullptr);
            CHECK_MSG(status.Ok(), "UE3 function locals: " + status.Text);
            if (status)
            {
                const auto functions = runtime.Functions(fake.Actor, false);
                const auto destroy = std::find_if(functions.begin(), functions.end(), [&](const Target::UnrealFunction& f) { return f.Address == fake.Destroy; });
                CHECK_MSG(destroy != functions.end() && destroy->Parameters.size() == 1 && destroy->Parameters.front().Address == amount,
                    "UE3 function locals: " + (destroy != functions.end() ? std::to_string(destroy->Parameters.size()) + " parameters" : std::string("no Destroy")));
            }
        }
        {
            FakeUnreal3::Builder builder;
            CHECK(builder.Build(false));
            const Fake3 fake = Widen3(builder.Fake);
            const FakeUnreal3::Offsets& o = FakeUnreal3::Native(false);
            std::optional<Target::UnrealField> owner;
            {
                Target::UnrealRuntime first;
                if (first.Resolve(engine.Process(), Target::UnrealConfig{}, true, nullptr).Ok())
                    owner = first.FindField(fake.Actor, "Owner");
            }
            CHECK_MSG(owner.has_value(), "UE3 static array: Owner");
            if (owner)
            {
                const std::int32_t dim = 2;
                std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(owner->Address) + o.ArrayDim), &dim, sizeof(dim));
                const std::uintptr_t second = static_cast<std::uintptr_t>(fake.PawnInstance);
                std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(fake.ActorInstance) + FakeUnreal3::kOwner + o.Pointer), &second, sizeof(second));
                Target::UnrealRuntime runtime;
                const Status status = runtime.Resolve(engine.Process(), Target::UnrealConfig{}, true, nullptr);
                CHECK_MSG(status.Ok(), "UE3 static array: " + status.Text);
                if (status)
                {
                    const auto walk = runtime.Walk(fake.ActorInstance, "A", { "Owner[1]", "Health" });
                    CHECK_MSG(walk.Ok() && walk->Address == fake.PawnInstance + FakeUnreal3::kHealth && walk->Expression == Format("[A+Actor_Owner+%X]+Actor_Health", o.Pointer),
                        "UE3 static array: " + (walk.Ok() ? walk->Expression + " at " + Hex(walk->Address, 0) + ", expected " + Hex(fake.PawnInstance + FakeUnreal3::kHealth, 0) : walk.Error().Text));
                    const auto first = runtime.Walk(fake.ActorInstance, "A", { "Owner[0]", "Health" });
                    CHECK_MSG(first.Ok() && first->Address == fake.ControllerInstance + FakeUnreal3::kHealth, "UE3 static array: Owner[0]");
                    CHECK_MSG(!runtime.Walk(fake.ActorInstance, "A", { "Owner[2]" }).Ok(), "UE3 static array: Owner[2] is past the end");
                    CHECK_MSG(!runtime.Walk(fake.ActorInstance, "A", { "Health[1]" }).Ok(), "UE3 static array: Health has one element");
                }
            }
        }
        {
            FakeUnreal3::Builder builder;
            CHECK(builder.Build(false));
            const Fake3 fake = Widen3(builder.Fake);
            const FakeUnreal3::Offsets& o = FakeUnreal3::Native(false);
            const std::int32_t none = 0;
            std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(fake.Engine) + FakeUnreal3::kGamePlayers + o.Pointer), &none, sizeof(none));
            Target::UnrealRuntime runtime;
            const Status status = runtime.Resolve(engine.Process(), Target::UnrealConfig{}, true, nullptr);
            CHECK_MSG(status.Ok(), "UE3 no local player: " + status.Text);
            if (status)
            {
                CHECK_MSG(runtime.Engine() == fake.Engine, "UE3 no local player: engine");
                CHECK_MSG(runtime.Controller() == 0 && runtime.Pawn() == 0 && runtime.World() == 0,
                    "UE3 no local player: controller " + Hex(runtime.Controller(), 0) + ", pawn " + Hex(runtime.Pawn(), 0) + ", world " + Hex(runtime.World(), 0));
            }
        }
        engine.CloseProcess();
        SyntheticTarget(target.parent_path() / L"TestTarget32.exe", FakeUnreal::kOffsets32, "32-bit target");
        SyntheticTarget(target.parent_path() / L"TestTarget.exe", FakeUnreal::kOffsets64, "64-bit target");
        for (const bool early : { false, true })
        {
            SyntheticTarget3(target.parent_path() / L"TestTarget32.exe", early, early ? "UE3 early, 32-bit target" : "UE3 late, 32-bit target");
            SyntheticTarget3(target.parent_path() / L"TestTarget.exe", early, early ? "UE3 early, 64-bit target" : "UE3 late, 64-bit target");
        }
        return Totals().Failures - before;
    }

    MANIFOLD_SUITE("unreal", "Unreal Engine", 36, [](const SuiteContext& context) { return RunUnrealTests(context.Target); });
    MANIFOLD_MODE("--unreal-check", [](const std::vector<std::string>& arguments) { return RunUnrealLive(arguments); });
}
