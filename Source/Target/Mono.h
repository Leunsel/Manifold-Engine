#pragma once

#include "Core/Errors.h"
#include "Target/ManagedRuntime.h"
#include "Target/MonoLayout.h"
#include "Target/RemoteCall.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

namespace Manifold
{
    class WorkProgress;
}

namespace Manifold::Target
{
    class Process;
    class UnityExplorer;
    struct UnityStatus;

    struct MonoMethod
    {
        std::string Name;
        std::uint64_t Handle = 0;   // MonoMethod* / MethodInfo* in the target
        std::uint64_t Address = 0;  // the code: JIT-compiled on first resolve (Mono), known up front (IL2CPP)
        int ParamCount = -1;        // read for IL2CPP; -1 when not read
        std::uint32_t Token = 0;    // .NET: the MethodDef token
        bool Static = false;        // .NET: a static method
    };

    struct MonoField
    {
        std::string Name;
        int Offset = 0;
        int TypeCode = 0;  // MONO_TYPE_* of the field (IL2CPP's Il2CppTypeEnum uses the same codes)
        std::uint64_t TypeHandle = 0;
        std::string TypeName;
        int ValueSize = 0;
        int EnumCode = 0;
        std::uint64_t Address = 0;  // .NET statics: where the value lives (0 when the runtime has not made it yet)
    };

    inline bool MayBeValueType(int typeCode)
    {
        return typeCode == 0x11 || typeCode == 0x15;
    }

    // A managed array object as Structure Dissect lays it out: the header
    // (class, monitor, bounds, max_length) and then Length elements of
    // ElementSize bytes each, starting at DataOffset. Element describes the
    // element type the way a field would: its type code, and for a struct its
    // class handle, size and name.
    struct MonoArrayLayout
    {
        std::string Name;
        MonoField Element;
        int ElementSize = 0;
        int DataOffset = 0;
        int Rank = 1;
        std::uint64_t Length = 0;
    };

    struct MonoInstance
    {
        std::uint64_t Base = 0;   // the object header (where the structure starts)
        std::string Name;         // its class
    };

    struct MonoClass
    {
        std::string Image;
        std::string Namespace;
        std::string Name;
        std::uint64_t Handle = 0;   // MonoClass* / Il2CppClass* in the target
        bool MembersLoaded = false; // methods and fields are read on demand
        std::vector<MonoMethod> Methods;
        std::vector<MonoField> Fields;
        std::string Parent;         // IL2CPP: the base class, read with the members
        bool Generic = false;       // IL2CPP: an open generic definition, which has no field offsets
        bool Discovered = false;    // IL2CPP: named from its shape in memory (a generic instance, an array)
        bool ValueTypesRead = false;
        std::vector<MonoField> Statics; // .NET: the static fields, read with the members
        std::uint32_t Token = 0;        // .NET: the TypeDef token (0 for a type found by its object)
        std::uint64_t Module = 0;       // .NET: the runtime's module the type belongs to

        std::string FullName() const { return Namespace.empty() ? Name : Namespace + "." + Name; }
    };

    // Reads the managed runtime of a Unity game, Mono or IL2CPP: resolves
    // Class:Method to code addresses and lists classes, methods and field
    // offsets. Everything runs through the RemoteCall worker, so no native
    // DLL is injected; the one worker thread is attached to the runtime's
    // domain once. On Mono it loads the small managed dumper into the root
    // domain to read every class in one pass, and falls back to the C API
    // when that fails. The Unity explorer on top serves both runtimes.
    class MonoBridge
    {
    public:
        MonoBridge();
        ~MonoBridge();
        MonoBridge(const MonoBridge&) = delete;
        MonoBridge& operator=(const MonoBridge&) = delete;

        Status Start(std::shared_ptr<Process> process, WorkProgress* progress = nullptr);
        // Ends everything in the game: the Unity explorer takes its callback
        // out, the worker thread ends, the class list is dropped.
        void Stop();
        bool Present() const { return m_present.load(); }

        // Which runtime Start attached to; None while nothing is attached.
        ManagedRuntime Runtime() const { return m_runtime.load(); }
        bool IsIl2Cpp() const { return m_runtime.load() == ManagedRuntime::Il2Cpp; }
        bool IsClr() const { return m_runtime.load() == ManagedRuntime::Clr; }
        // "Mono", "IL2CPP" or the .NET flavour with its version.
        std::string RuntimeDescription() const;
        static const char* RuntimeName(ManagedRuntime runtime);

        // The scene and object explorer and the inspector on top of this
        // bridge. Created on first use; it starts nothing in the
        // game until a scene or object request needs the game's main thread.
        UnityExplorer& Unity();
        std::optional<UnityStatus> UnityState();

        // Whether one of the known runtime DLLs (a Mono DLL or IL2CPP's
        // GameAssembly.dll) is in the target's module list, and which. Only
        // looks at the cached list, so it is cheap enough to ask every frame;
        // Start also finds a renamed or embedded runtime by its exports.
        static bool HasRuntime(const Process& process);
        static ManagedRuntime DetectRuntime(const Process& process);
        const std::string& Module() const { return m_module; }

        Status Refresh(WorkProgress* progress = nullptr);
        void SetManagedDumper(bool use) { m_useDumper = use; }
        std::uint64_t ManagedClass(std::string_view space, std::string_view name);
        bool ManagedDumperUsed() const { return m_readByDumper.load(); }
        std::uint64_t Generation() const { return m_generation.load(); }

        // The class list is shallow: Namespace/Name/Image/Handle are filled, but
        // Methods and Fields load only when asked for (a real game has far too
        // many members to walk up front).
        std::vector<MonoClass> Classes() const;
        std::size_t ClassCount() const;
        // Class names may be "Class", "Namespace.Class" or carry the image in
        // front, "Assembly-CSharp:Namespace.Class".
        std::vector<std::string> MethodsOf(std::string_view className);
        std::vector<MonoField> FieldsOf(std::string_view className);
        std::vector<MonoField> TypedFieldsOf(std::string_view className);
        std::vector<MonoField> TypedFieldsOf(std::uint64_t klass);
        std::vector<MonoField> InstanceFieldsOf(std::string_view className);
        // The instance fields of the object whose header is exactly at an
        // address, found by the object's own class pointer rather than a name.
        // A generic instance (List<Item>) shares its name with the open
        // definition (List`1), which has no field offsets, so a lookup by name
        // would miss them.
        std::vector<MonoField> InstanceFieldsAt(std::uint64_t address);
        // The array object whose header is exactly at an address, or nullopt
        // when the object there is no array.
        std::optional<MonoArrayLayout> ArrayAt(std::uint64_t address);
        // One class with its members loaded: methods with handles (and for
        // IL2CPP their code addresses and parameter counts), fields, parent.
        std::optional<MonoClass> ClassDetails(std::string_view className);

        // The class of the object whose header is exactly at an address, or
        // nullopt when it is not a known managed object (checked against the
        // enumerated classes, so a random address does not pass).
        std::optional<std::string> ClassNameAt(std::uint64_t address);

        // Like ClassNameAt but also finds the object when the address points
        // inside it, not at its header: it scans back a little for the enclosing
        // object and returns that header, so dissecting a field address still
        // lands on the right class the way Cheat Engine does.
        std::optional<MonoInstance> ClassAt(std::uint64_t address);

        // The managed method whose code contains an address, as
        // "Namespace.Class:Method" (or "Class:Method" without a namespace), or
        // nullopt when the address is not inside one. Safe for ANY address:
        // Mono asks mono_jit_info_table_find, which reports null off the JIT
        // code (unlike mono_object_get_class, which would dereference a wild
        // pointer); IL2CPP looks the address up in a sorted table of every
        // method's code that Start built. Resolved Mono ranges and a bounded
        // set of misses are cached so the disassembler can ask per line every
        // frame without a remote call each time. This is the reverse of
        // AddressOf and names managed code the memory viewer would otherwise
        // show as a raw address or a module offset.
        std::optional<std::string> MethodNameAt(std::uint64_t address);

        // The method name only when the address is exactly its first instruction,
        // so the disassembler can draw a header at each method start without
        // labelling every line inside it.
        std::optional<std::string> MethodStartNameAt(std::uint64_t address);

        // The [start, end) code range of the method containing an address, so a
        // listing can show offsets from the method start and stop at its end.
        std::optional<std::pair<std::uint64_t, std::uint64_t>> MethodRange(std::uint64_t address);

        // How many methods share code with the method at an address (IL2CPP
        // folds identical method bodies into one); 1 for a method of its own,
        // 0 when the address is no IL2CPP method start.
        std::size_t MethodsSharingCode(std::uint64_t address);

        // While this answers true (the debugger holds the target at a break, so
        // the worker thread is frozen too), address lookups answer from the cache
        // only instead of waiting for a remote call that cannot finish.
        void SetPauseCheck(std::function<bool()> paused) { m_paused = std::move(paused); }
        // ∑ The user's pause stops the threads the game has at that moment. A worker started later runs and answers.
        void SetWorkerPaused(bool paused) { m_workerPaused = paused; }
        bool WorkerPaused() const { return m_workerPaused; }
        // Whether that is so now and the runtime cannot answer. The .NET helper reads from outside the game and still can.
        bool Held() const { return m_runtime.load() != ManagedRuntime::Clr && m_paused && m_paused(); }

        // "Class:Method", "Namespace.Class:Method" or "Image:Class:Method";
        // compiles the method on the first call (Mono) and caches the address.
        // Returns nullopt when no runtime is attached or the method is unknown,
        // and while the game is Held when it would have to be asked.
        std::optional<std::uint64_t> AddressOf(std::string_view name);

        // .NET: the GC heap counted per type, the objects of one class and
        // what the runtime says about one object. The heap calls walk the
        // whole heap in the helper and take a while; they do not hold the
        // bridge while they run.
        Result<ManagedHeap> ReadHeap();
        // .NET: the loaded assemblies' modules.
        std::vector<ManagedModule> Modules();
        Result<ManagedInstances> Instances(std::uint64_t klass, std::uint32_t limit);
        std::optional<ManagedObject> ObjectAt(std::uint64_t address);
        std::optional<int> FieldOffset(std::string_view className, std::string_view fieldName);

        // Mono and IL2CPP: calls a runtime function by its mono_ name (on
        // IL2CPP the il2cpp_ one), and a function that returns a C string.
        std::optional<std::uint64_t> Call(const char* function, std::uint64_t a0 = 0, std::uint64_t a1 = 0, std::uint64_t a2 = 0, std::uint64_t a3 = 0);
        std::string CallText(const char* function, std::uint64_t handle);
        // A MonoType* / Il2CppType* as the explorer and Lua show it.
        MonoTypeInfo TypeInfo(std::uint64_t type);
        // The name of any class handle, also of one that was not enumerated
        // (a generic instance, an array).
        std::string ClassName(std::uint64_t klass);
        // The class handle of the object whose header is exactly at an
        // address, or 0 when no known object is there.
        std::uint64_t ObjectClass(std::uint64_t address);

        // How a layout read reaches the game: Exec runs the calls that build a
        // class's runtime data (its vtable), Args hands out argument memory in
        // the game. Without them the worker runs every call and the bridge
        // lends an argument page of its own.
        struct LayoutAccess
        {
            std::function<std::optional<std::uint64_t>(const char*, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t)> Exec;
            std::function<std::uint64_t(std::size_t)> Args;
        };
        // One class with all its members, its parents' included: fields with
        // their types and static storage, properties, methods with their
        // signatures, enum values. Reads the runtime's metadata only; no
        // managed code runs.
        std::shared_ptr<const MonoClassLayout> ReadLayout(std::uint64_t klass, const LayoutAccess* access = nullptr);
        // ReadLayout through the bridge's own access, kept until the classes
        // are read again; `fresh` reads it anew (a class's static storage
        // appears once the game has used the class).
        std::shared_ptr<const MonoClassLayout> LayoutOf(std::uint64_t klass, bool fresh = false);

    private:
        friend class UnityExplorer;
        friend class AgentLink;
        friend class MonoRuntime;
        friend class Il2CppRuntime;
        friend class ClrRuntime;
        struct Candidate
        {
            std::string Module;
            ManagedRuntime Runtime = ManagedRuntime::None;
        };

        std::uint64_t Fn(const char* name) const;
        std::optional<std::uint64_t> CallFn(const char* name, std::uint64_t a0 = 0, std::uint64_t a1 = 0, std::uint64_t a2 = 0, std::uint64_t a3 = 0);
        std::string CallString(const char* name, std::uint64_t handle);
        int FindClass(std::string_view name) const;
        static std::vector<Candidate> FindRuntimes(const Process& process, WorkProgress* progress);
        Status AttachRuntime(const Candidate& candidate);
        Status Enumerate(WorkProgress* progress, bool starting);
        void EnsureMembers(int classIndex);
        std::vector<MonoField> TypedFields(int classIndex);
        int ParentIndex(int classIndex);
        std::vector<MonoField> InstanceFields(int classIndex);
        std::uint64_t ClassHandleAt(std::uint64_t header) const;
        int AdoptClass(std::uint64_t klass);
        std::string GenericInstanceName(std::uint64_t klass, const std::string& space, const std::string& name);
        void DescribeValueType(const std::string& prefix, std::uint64_t klass, MonoField& field);
        std::optional<std::string> ResolveHead(std::uint64_t header, bool allowRuntimeFallback);
        std::shared_ptr<Process> Proc() const;
        std::string TypeName(std::uint64_t type);
        std::vector<std::string> LayoutChain(std::uint64_t klass);
        std::vector<std::uint64_t> DrainList(const char* function, std::uint64_t object);
        void ReadMonoMembers(MonoClassLayout& layout, std::uint64_t klass, const LayoutAccess& access);
        void ReadIl2CppMembers(MonoClassLayout& layout, std::uint64_t klass, const LayoutAccess& access);
        bool TypeCacheCurrent();
        std::uint64_t FailedCalls();

        std::shared_ptr<Process> m_process;
        std::function<bool()> m_paused;
        std::atomic<bool> m_workerPaused{ false };
        mutable CheckedMutex m_lock;
        RemoteCall m_call;
        std::uint64_t m_failedCalls = 0;
        std::unique_ptr<RuntimeBackend> m_backend;
        std::atomic<bool> m_present{ false };
        std::atomic<ManagedRuntime> m_runtime{ ManagedRuntime::None };
        std::string m_module;
        std::uint64_t m_moduleBase = 0;  // the runtime module's range: IL2CPP's code lives in it
        std::uint64_t m_moduleEnd = 0;
        std::uint64_t m_domain = 0;
        std::map<std::string, std::uint64_t> m_functions;
        std::vector<MonoClass> m_classes;
        std::map<std::string, int> m_classIndex;  // name and full name -> class
        std::map<std::uint64_t, int> m_handleIndex;  // MonoClass* -> class
        std::uint64_t m_handleMin = 0;  // span of known MonoClass* pointers, to
        std::uint64_t m_handleMax = 0;  // vet a klass before asking the runtime
        std::unordered_set<std::uint64_t> m_images;  // MonoImage* of every loaded assembly
        std::atomic<std::uint64_t> m_generation{ 0 };
        std::atomic<bool> m_useDumper{ true };
        std::atomic<bool> m_readByDumper{ false };

        // The layout reader's caches, under m_typeLock and dropped when the
        // classes are read again; m_layoutLock guards the bridge's own
        // argument page. Neither is held while m_lock is.
        std::mutex m_typeLock;
        std::uint64_t m_typesGeneration = 0;
        std::map<std::uint64_t, MonoTypeInfo> m_types;
        std::map<std::uint64_t, std::string> m_typeClassNames;
        std::map<std::uint64_t, std::shared_ptr<const MonoClassLayout>> m_layouts;
        std::mutex m_layoutLock;
        std::uint64_t m_layoutArgs = 0;
        std::size_t m_layoutArgsUsed = 0;

        std::mutex m_unityLock;
        std::unique_ptr<UnityExplorer> m_unity;
    };
}
