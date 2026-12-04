# Mono and Unity in the `manifold` API: design proposal

Status: approved by the maintainer on 2026-12-04 as recommended, see "Decisions" at the end. Checked against the code by a second reader; the file:line references are from that check.

## Today

- Lua knows ten global Cheat Engine style functions for Mono and IL2CPP (`mono_initialize`, `mono_isPresent`, `mono_isIl2Cpp`, `mono_refresh`, `mono_enumClasses`, `mono_class_getMethods`, `mono_class_getFieldOffset`, `mono_getAddress`, `mono_showDissector`, `mono_shutdown`; `Source/Lua/LuaMono.cpp`). They list classes and method names and give field offsets and method addresses. The cooperative wait they use (`WithMono`, `AfterMonoWork`) can be reused.
- The `manifold` API has no Mono area. `manifold.dotnet` goes through the same `MonoBridge` that serves Mono and IL2CPP and refuses both on purpose (`ME-4104`, LuaDotNet.cpp:30-44).
- What `MonoBridge` has for Mono and IL2CPP: the class list, instance fields with offsets (a field's type only for value types, Mono.cpp:565-590), `ClassAt`, `ArrayAt`, `InstanceFieldsAt`, method names, method addresses (always compiled on Mono, Mono.cpp:708), the method at an address.
- What it does not have for them: static fields (skipped, MonoRuntime.cpp:747, Il2CppRuntime.cpp:489), whether a method is static (only .NET), parameter and return types, enum values, per-class `valueType`/`enum`/`size`, the child domain as data (only a log line, MonoRuntime.cpp:90). These exist only in the scene explorer's class layouts (`MonoMember.Params`, `EnumValues`; UnityExplorer.h:51-99, UnityExplorer.cpp:845-970), and those load only while the explorer is turned on.
- The scene explorer lists scenes, roots and children, finds Unity objects by class, finds instances of other classes by a heap scan (UnityExplorer.cpp:2077), reads and writes fields and properties, and calls methods: through the managed agent on Mono, through `FrameCalls` on IL2CPP. It works asynchronously: a job thread that publishes snapshots. Its calls stay off until the user agrees for the session (`Allowed`, UnityExplorer.cpp:214; MonoWindow.cpp:523; the AutoExplorer setting).
- Cheat Engine's own Mono Lua API (`LaunchMonoDataCollector`, `mono_findClass`, `mono_class_enumFields`, `mono_invoke_method`, …) is not there, not even as stubs: a table that calls it fails on a missing function.

## Two areas

**Recommendation.** Two new areas, both for Mono and IL2CPP alike, as the `mono_*` functions already are:

| Area | Reaches | What runs in the game |
| --- | --- | --- |
| `manifold.mono` | the runtime: classes, fields, statics, methods, values by path, strings, arrays | runtime calls only (class and field lookups, compiling a method). Reading a static field runs no static constructor (see stage 1) |
| `manifold.unity` | Unity objects: scenes, game objects, components, transforms, finding objects, later calls | the game's own code, on its main thread, through the explorer's agent |

The split follows the risk. `manifold.mono` works while the game is paused or minimised and cannot run arbitrary game code. `manifold.unity` needs a rendering game, runs the game's own code, and can end the game when that code fails (see N52).

`manifold.mono` uses the names of `manifold.dotnet` where the meaning is the same, so a script for a .NET game and one for a Unity game read alike. It does not reuse `LuaDotNet.cpp`'s code for strings, boxed statics and arrays: those assume the .NET object header of one pointer, while Mono and IL2CPP objects start with two (LuaDotNet.cpp:493, 556; ManagedRuntime.h:44).

**Rejected.**
- Widening `manifold.dotnet` to Mono and IL2CPP. Its promise is "nothing runs inside the game"; on Mono every lookup runs in the game. Six of its functions would work if the check were lifted (`classes`, `classAt`, `fields`, `fieldOffset`, `methodAt`, `methodAddress`); five are .NET only (`object`, `heap`, `instances`, `modules`, `staticAddress`); `text` and boxed statics would read wrong memory.
- One `manifold.managed` area for all three runtimes: the same problem, and the Unity part has no meaning for a .NET game.
- Only Cheat Engine's names: no fixed schema. They come later as a layer over `manifold.mono` (stage 4).

## Stage 1: `manifold.mono`, read only

| Function | Returns | Backing |
| --- | --- | --- |
| `load()`, `unload()`, `isLoaded()` | as `manifold.dotnet` | exists |
| `status()` | `{ loaded, detected, runtime, module, classes, pointerSize, dumper, processId, generation }` | exists; `runtime` is `"mono"` or `"il2cpp"` |
| `classes(filter?)` | list of `{ name, namespace, image, handle, generic }` | exists |
| `classAt(address)` | `{ class, address, offset }` or nil | exists |
| `fields(address)`, `fieldOffset(class, field)` | as `manifold.dotnet` | exists; field types beyond value types are new |
| `methodAt(address)` | `{ name, start, size }` or nil | exists |
| `methodAddress(class, method)` | address or nil | exists; on Mono it compiles the method, as today |
| `array(address)` | `{ length, elementClass, elementSize, data, rank }` or nil | `ArrayAt` |
| `text(address)` | string or nil | new: the two-pointer header |
| `class(name)` | `{ name, namespace, image, parent, handle, generic, valueType, enum, fields, statics, properties, methods }`, the members the class declares; constructors left out | exists without statics and signatures |
| `class(name).methods[i]` | `{ name, address, parameters, returnType, static }` | **new native work**: parameters, return type and `static` for Mono and IL2CPP |
| `statics(class)` | list of `{ name, type, typeCode, valueSize, typeHandle, address, literal }` | **new native work** in the bridge |
| `staticAddress(class, field)` | address or nil | **new** |
| `value(base, path?)`, `address(base, path?)` | as `manifold.dotnet` | **new** walker for Mono and IL2CPP objects, statics and arrays |
| `enum(class)` | list of `{ name, value }` | **new native work** (today only in the explorer's layouts) |

Errors: `ME-4101` no runtime, `ME-4102` a call failed, `ME-4105` no such field or element (shared), new `ME-4106` "The Mono or IL2CPP runtime is not loaded" and `ME-4107` "`manifold.mono` needs Mono or IL2CPP" (a .NET game, which `manifold.dotnet` reads).

**Static constructors.** The first draft had an `options.initialize` for statics, on the reading that `mono_class_vtable` runs a class's static constructor. A probe showed otherwise: on Unity 6000.4's MonoBleedingEdge and on an old Unity `mono.dll` (64-bit, a .NET 2.0 assembly), neither `mono_class_vtable` nor `mono_field_static_get_value` ran it; the values the constructor sets appeared only after `mono_runtime_class_init`. `mono_class_try_get_vtable` is not exported. So the option is dropped: reading never runs the constructor, and a static field reads zero until the game first uses its class (on IL2CPP the class has no static storage until then, and `address` is missing).

Cost: not small. The binding of what exists is small (first seven rows). Statics, signatures, enum values and the path walker are native work in `MonoBridge` for both runtimes, best done by moving the explorer's layout code into the bridge so the explorer and Lua share one source, instead of a second copy. That move is a design change and needs the maintainer's word on its own.

## Stage 2: `manifold.unity`, reading Unity objects

| Function | Returns |
| --- | --- |
| `isReady()` | boolean: the agent answers from the game's frame callback |
| `version()` | `Application.unityVersion` |
| `requestAccess()` | asks the user, as the explorer's switch does |
| `scenes()` | list of `{ handle, name, buildIndex, rootCount, loaded, active, dontDestroy }`, DontDestroyOnLoad last |
| `roots(scene)`, `children(object)` | lists of game objects `{ object, transform, name, active, childCount }` |
| `find(class, options?)` | list of `{ object, name, class }`; `options.name`, `options.hidden`, `options.limit` (1000). Unity classes through `FindObjectsOfType`, other classes through the existing heap scan |
| `gameObject(object)` | `{ object, name, active, activeSelf, layer, tag, scene, parent, childCount, transform, children, components }`; a component gives its GameObject |
| `transform(object)` | `{ object, position, localPosition, rotation, scale, parent, childCount }`, vectors as `{ x, y, z }`, `rotation` as local Euler angles (the Mono agent reads no quaternion) |
| `component(object, class)` | object or nil: the exact class, from `gameObject`'s list, no new agent call |
| `release()` | lets go of every object scripts got |

`object` is an address, so `manifold.mono.fields(object)` and Structure Dissect work on it.

**Consent.** `manifold.unity` follows the explorer's gate: until the user has allowed Unity calls for the session, it returns `ME-4110` "Unity calls are not allowed yet", and a script cannot allow them itself. A script can ask with `manifold.unity.requestAccess()`, which shows the same question as the window.

**Which objects may be passed back.** Only objects that `manifold.unity` handed out. An address from a scan or a pointer can be read with `manifold.mono`, but `manifold.unity` refuses it (`ME-4108`). The explorer does the same (UnityExplorer.cpp:2182, 2289; `kUnheldText`): objects are named only by the agent's slots, so no raw pointer reaches the runtime, and a call on stale memory cannot end the game.

**How they are held.** On Mono as strong references in the agent's managed table of 65,536 slots with generation-tagged ids (Agent.cs:41, 381-475); on IL2CPP as GC handles with a slot table in Manifold (UnityExplorerIl2Cpp.cpp:282, 760). A script's objects stay held until `manifold.unity.release()` (all of them; single objects are not released), the process closes, `mono_shutdown`, or the agent drops all after 30 s without Manifold's heartbeat (Agent.cs:221-230). The slots are shared with the explorer window, so scripts get their own groups (6 for what they got, 7 as scratch for scene lists) and a share: a new request is refused with `ME-4108` once scripts hold 20,000 objects, and a search is capped at the room left. A window search or Stop clears the explorer's queue; a script waiting on it then gets `ME-4109`, it never hangs. On IL2CPP, handles of a game whose frame callback no longer runs are only forgotten, not freed (UnityExplorerIl2Cpp.cpp:840).

**Waiting.** Mono's agent works through requests in batches with a 4 ms budget per frame (Agent.cs:43, 251). A call waits as long as the explorer does: 15 s for calls, 30 s for scene lists and searches (UnityExplorer.cpp:1820, 2040; UnityExplorerIl2Cpp.cpp:24); after that the agent's `ME-4102` ("the game is not running frames" or "did not answer in time"); `ME-4109` "The game did not answer the Unity request" when the request was dropped from the queue or not done within 120 s. The explorer works asynchronously, so a waiting Lua call needs a new path into its job thread.
- In a cooperative script the call yields and the program stays responsive.
- Outside a cooperative script and outside a callback (the console, a plain script) the call blocks until the answer.
- In a callback (timer, hotkey, event, Structure Dissect and symbol hooks) `manifold.unity` raises `ME-7007`: the callback limit (`ScriptCallbackLimitMs`, 2 s by default, 250 ms to 60 s, LuaEngine.cpp:365) is checked by an instruction hook and cannot stop a native call that blocks for 15 s, so the program would freeze.

## Stage 3: writes and calls

| Function | |
| --- | --- |
| `manifold.unity.setActive(object, on)`, `setEnabled(component, on)`, `setName(object, name)`, `setPosition(object, vector, options?)` | as the explorer's buttons |
| `manifold.mono.setValue(base, path, value)` | a field or static by path, through the runtime, so value types and strings are written correctly |
| `manifold.mono.call(target, method, ...)` | `target` is a held object, or a class name for a static method; arguments and result as Lua values or held objects |

**Not before N52 is fixed.** On Unity's Mono these end the game today: a method or property that returns a function pointer, `null` for a function pointer argument, `SetValue(null)` on such a field (observed in a probe). Stage 3 needs that guard in the agent first, with a test on a real Mono, and a refusal for pointer and by-ref parameters (`ME-4110`).

- Overloads are chosen by argument count, then by the Lua types; an ambiguous call is refused, naming the candidates. `options.signature` (`"Heal(int)"`) picks one by hand.
- An exception in the game's method returns `nil, error` with its type and message (`ME-4102`), and the game goes on.
- Nothing in the code can tell an online Unity session today. A `manifold.unity.offline()` like `manifold.unreal.offline` would need a check per network library (Unity Netcode, Mirror, FishNet, Photon); left out unless the maintainer wants it.

## Stage 4: Cheat Engine names

The most used functions of Cheat Engine's `monoscript.lua`, written over `manifold.mono` and `manifold.unity`, with Cheat Engine's arguments and results: `LaunchMonoDataCollector`, `mono_findClass`, `mono_class_findMethod`, `mono_class_enumFields`, `mono_class_getStaticFieldAddress`, `mono_class_getStaticFieldValue`, `mono_findMethod`, `mono_compile_method`, `mono_invoke_method`, `mono_object_getClass`. The rest become warn-once stubs in `CE-COMPAT.md` (none exist today). Which ones count is measured on real tables with the `--compat --dry-run` harness, not guessed.

## Tests

- Each stage: the schema lint in `ManifoldApiTests`, the generated `MANIFOLD-API.md`, and a test per function against `TestTarget --mono`, `--il2cpp` and their 32-bit twins.
- Stage 2 and 3 add cases to the fake Unity (`Managed/FakeUnity`): held and released objects, a stale address, the consent gate, a method that throws, an overload, a function pointer member.
- The .NET Framework hides some Mono failures (function pointers arrive there as IntPtr). The own-process probe that hosts a real `mono-2.0-bdwgc.dll` checks stages 2 and 3 on real Mono before a merge.

## Decisions (2026-12-04)

1. Two areas, `manifold.mono` and `manifold.unity`.
2. `manifold.mono` covers IL2CPP too, as Cheat Engine and the `mono_*` functions do.
3. The explorer's layout code (statics, signatures, enum values) moves into `MonoBridge`; the explorer and Lua use that one source.
4. Objects handed out by `manifold.unity` stay held until `release` or the process closes.
5. Stage 1 first, on its own. Stage 3 only after N52 is fixed.
6. Stage 4 only for the Cheat Engine names that real tables are measured to need.

The questions as they were asked:

1. Two areas (`manifold.mono` and `manifold.unity`) as recommended, or one?
2. The name `manifold.mono` for IL2CPP too, as Cheat Engine does, or a neutral name?
3. For stage 1's statics, signatures and enums: move the explorer's layout code into `MonoBridge` (one source, a design change), or have Lua use the explorer's layouts behind its consent gate (no move, but stage 1 then needs the user's consent and a turned-on explorer)?
4. Held objects: until `release` or the process closes, as proposed, or released when the script that got them ends?
5. Order: stage 1 alone first, and stage 3 only after N52?
6. Stage 4 at all, or plain stubs for Cheat Engine's Mono names?
