<h1 align="center">Manifold Engine</h1>

<p align="center">
  <a href="https://github.com/Leunsel/Manifold-Engine/releases/latest"><img alt="Latest release" src="https://img.shields.io/github/v/release/Leunsel/Manifold-Engine?include_prereleases&label=release"></a>
  <img alt="Platform: Windows x64" src="https://img.shields.io/badge/platform-Windows%20x64-0078D6">
  <a href="LICENSE"><img alt="License: MIT" src="https://img.shields.io/github/license/Leunsel/Manifold-Engine"></a>
  <a href="https://github.com/Leunsel/Manifold-Engine/actions/workflows/build.yml"><img alt="Build and test" src="https://github.com/Leunsel/Manifold-Engine/actions/workflows/build.yml/badge.svg?branch=main"></a>
</p>

A memory scanner, debugger and scripting tool for Windows games and programs, in the spirit of Cheat Engine. It opens and saves Cheat Engine tables (`.CT`) and runs their Auto Assembler and Lua scripts.

<p align="center">
  <img alt="The main window: scan results, the scan options and a table in the address list" src="Docs/images/main-window.png" width="900">
</p>

## Features

- **Memory scanner** for all common value types, byte patterns and groups of values
- **Address list** with groups, pointers, freezing and hotkeys
- **Memory viewer** with a disassembler, hex view and flow graph
- **Debugger** with conditional breakpoints, tracing and "find out what accesses / writes"
- **Structure Dissect** with real class and field names where the game provides them
- **Pointer scan**, signature maker and speedhack
- **Game engines**: Unity (Mono and IL2CPP), .NET, Unreal Engine 3 to 5 and C++ RTTI
- **Scripting**: Auto Assembler, Lua 5.4 with the Cheat Engine API, and script windows with a Form Editor

It works with 64-bit and 32-bit games. [Docs/FEATURES.md](Docs/FEATURES.md) describes everything in detail.

<table>
  <tr>
    <td><img alt="Memory viewer with the disassembler and the hex view" src="Docs/images/memory-viewer.png"></td>
    <td><img alt="Structure Dissect showing a player structure" src="Docs/images/dissect.png"></td>
  </tr>
  <tr>
    <td><img alt="Snake, a small game drawn by a Lua script with manifold.ui" src="Docs/images/script-window.png"></td>
    <td><img alt="The Form Editor laying out a script window" src="Docs/images/form-editor.png"></td>
  </tr>
</table>

## Getting started

You need 64-bit Windows and a graphics card with Direct3D 11.

1. Download the [latest release](https://github.com/Leunsel/Manifold-Engine/releases/latest) and unpack it into a folder you can write to, not `Program Files`.
2. Start `Manifold-Engine.exe`.
3. Open a game with `Ctrl+P`.
4. Scan for a value, or open a table with `Ctrl+O`.

`F1` lists all keyboard shortcuts. New to this? Help → Tutorial explains the tools step by step, Help → Game Tutorial lets you use them on a small game.

> [!NOTE]
> If a game cannot be opened, try Help → Restart as Administrator. Protected processes and anti-cheat systems are not supported.

## Building

You need Visual Studio 2022 with the C++ desktop workload and clang-cl, Python 3 and the .NET SDK.

```powershell
msbuild Manifold-Engine.sln /p:Configuration=Release /p:Platform=x64 /m
```

The program lands in `Build\x64\Release`. [Docs/DEVELOPMENT.md](Docs/DEVELOPMENT.md) lists the Visual Studio components and covers tests and installing. Read [AGENTS.md](AGENTS.md) before you change anything.

## Documentation

- **Using it**: [Features](Docs/FEATURES.md) · [Shortcuts](Docs/SHORTCUTS.md) · [Error codes](Docs/ERRORS.md)
- **Scripting**: [Auto Assembler](Docs/AUTO-ASSEMBLER.md) · [Templates](Docs/TEMPLATES.md) · [Lua API](Docs/LUA-API.md) · [manifold API](Docs/MANIFOLD-API.md) · [Autorun modules](Docs/AUTORUN.md) · [Examples](Examples)
- **Coming from Cheat Engine**: [functions that are missing or do nothing](Docs/CE-COMPAT.md)
- **Development**: [Building and tests](Docs/DEVELOPMENT.md) · [Architecture](Docs/ARCHITECTURE.md) · [Tutorials](Docs/TUTORIALS.md) · [UI layout](Docs/UI-LAYOUT.md) · [Autorun design](Docs/AUTORUN-DESIGN.md) · [Reports](Reports) · [Milestones](Milestones)

## Credits

Made by Leunsel, with the help of cfemen (SysCalls), Veydr (bug hunts), [ocornut](https://github.com/ocornut) ([Dear ImGui](https://github.com/ocornut/imgui)) and [zyantific](https://github.com/zyantific) ([Zydis](https://github.com/zyantific/zydis)).

Manifold Engine is free. You can support its development on [Patreon](https://www.patreon.com/c/Leunsel).

## License

MIT, see [LICENSE](LICENSE). Third-party code keeps its own license, see [Licenses](Licenses).

Manifold Engine is an independent project. It is not affiliated with or endorsed by Cheat Engine or its author.
