#include "Templates/BuiltinTemplates.h"

#include <array>

namespace Manifold::Templates
{
    namespace
    {
        constexpr std::array<std::string_view, 1> kFile0 = {
            std::string_view(R"MTPL({ Game   : << Process >>
  Date   : << Date >>
  Author :

  Describe what this script changes.
}

[ENABLE]

aobscanmodule(<< HookName >>,<< Module >>,<< AoBStr >>) // should be unique
alloc(newmem,<< AllocationSize >>,<< HookName >>)

label(code)
label(return)

newmem:

code:
<< OriginalOpcodes >>
  jmp return

<< HookName >><< AoBOffset >>:
  << JumpType >> newmem
<% if NopPadding ~= "" then %>
  << trim(NopPadding) >>
<% end %>
return:
registersymbol(<< HookName >>)

[DISABLE]

<< HookName >><< AoBOffset >>:
  db << OriginalBytes >>

unregistersymbol(<< HookName >>)
dealloc(newmem)
<% if not isEmpty(CodeContext) then %>

{
// ORIGINAL CODE - INJECTION POINT: << Address >>

<< CodeContext >>
}
<% end %>
)MTPL"),
        };
        constexpr std::array<std::string_view, 1> kFile1 = {
            std::string_view(R"MTPL(return {
    SchemaVersion = 2,
    Id = "manifold.builtin.aob-injection",
    Caption = "AOB injection",
    Description = "Finds the code by a unique byte pattern, so the script survives updates that move it.",
    Category = "Manifold Engine",
    InSubMenu = false,
    Shortcut = "Ctrl+Shift+A",
    Order = 1,
    Tags = { "injection", "aob" },
    Requires = { "Process", "Module", "HookName", "AoBStr", "OriginalBytes", "OriginalOpcodes", "JumpType" },
    Optional = { "CodeContext" },
    Memory = {
        AskForInjectionAddress = true,
        AskForHookName = true,
        DefaultHookName = "INJECT",
        AppendToHookName = "",
    },
}
)MTPL"),
        };
        constexpr std::array<std::string_view, 1> kFile2 = {
            std::string_view(R"MTPL(<%
-- "B8 01 C3", "B801C3" and "B8,1,C3" are the same bytes; NOPs fill up to the end of the instruction.
local patch = {}
for token in Bytes:gmatch("[^%s,]+") do
    for pair in (#token % 2 == 1 and "0" .. token or token):gmatch("..") do patch[#patch + 1] = pair:upper() end
end
while #patch < SelectionSize do patch[#patch + 1] = "90" end
%>
<< Header >>

[ENABLE]

<< ScanModule >>
assert(<< HookNameParsed >><< AoBOffset >>,<< bytesPrefix(OriginalBytes, #patch) >>)
alloc(z_<< HookName >>,<< #patch >>)

z_<< HookName >>:
  readMem(<< HookNameParsed >><< AoBOffset >>,<< #patch >>)

<< HookNameParsed >><< AoBOffset >>:
  db << table.concat(patch, " ") >>

registersymbol(<< HookNameParsed >> z_<< HookName >>)

[DISABLE]

<< HookNameParsed >><< AoBOffset >>:
  readMem(z_<< HookName >>,<< #patch >>)

unregisterSymbol(<< HookNameParsed >> z_<< HookName >>)
dealloc(z_<< HookName >>)
)MTPL"),
        };
        constexpr std::array<std::string_view, 1> kFile3 = {
            std::string_view(R"MTPL(return {
    SchemaVersion = 2,
    Id = "manifold.builtin.byte-patch",
    Caption = "Byte patch",
    Description = "Writes bytes over the instruction and puts the old ones back. Leave the bytes empty to replace the instruction with NOPs.",
    Category = "Manifold Engine",
    InSubMenu = false,
    Order = 8,
    Tags = { "patch", "bytes", "nop" },
    Requires = { "Module", "HookName", "AoBStr", "OriginalBytes", "SelectionSize" },
    Inputs = {
        { Name = "Bytes", Type = "string", Caption = "Bytes (empty: NOPs)", Default = "" },
    },
    Memory = {
        AskForInjectionAddress = true,
        AskForHookName = true,
        AppendToHookName = "Patch",
    },
}
)MTPL"),
        };
        constexpr std::array<std::string_view, 1> kFile4 = {
            std::string_view(R"MTPL([ENABLE]
{$lua}
if syntaxcheck then return end
print("enabled")
{$asm}

[DISABLE]
{$lua}
if syntaxcheck then return end
print("disabled")
{$asm}
)MTPL"),
        };
        constexpr std::array<std::string_view, 1> kFile5 = {
            std::string_view(R"MTPL(return {
    SchemaVersion = 2,
    Id = "manifold.builtin.call-lua",
    Caption = "Call Lua",
    Description = "Runs Lua code when the script is switched on and off.",
    Category = "Manifold Engine",
    InSubMenu = false,
    Shortcut = "Ctrl+L",
    Order = 5,
    Tags = { "lua" },
}
)MTPL"),
        };
        constexpr std::array<std::string_view, 1> kFile6 = {
            std::string_view(R"MTPL([ENABLE]
// code from here to [DISABLE] runs when the script is switched on

[DISABLE]
// code from here to the end runs when the script is switched off
)MTPL"),
        };
        constexpr std::array<std::string_view, 1> kFile7 = {
            std::string_view(R"MTPL(return {
    SchemaVersion = 2,
    Id = "manifold.builtin.cheat-table-framework",
    Caption = "Cheat table framework",
    Description = "An empty script with an [ENABLE] and a [DISABLE] section.",
    Category = "Manifold Engine",
    InSubMenu = false,
    Shortcut = "Ctrl+Alt+T",
    Order = 4,
    Tags = { "framework" },
}
)MTPL"),
        };
        constexpr std::array<std::string_view, 1> kFile8 = {
            std::string_view(R"MTPL(alloc(newmem,<< AllocationSize >>,<< Address >>)
label(returnhere)
label(originalcode)
label(exit)

newmem:
  // your code here

originalcode:
<< OriginalOpcodes >>

exit:
  jmp returnhere

<< Address >>:
  << JumpType >> newmem
<% if NopPadding ~= "" then %>
  << trim(NopPadding) >>
<% end %>
returnhere:
)MTPL"),
        };
        constexpr std::array<std::string_view, 1> kFile9 = {
            std::string_view(R"MTPL(return {
    SchemaVersion = 2,
    Id = "manifold.builtin.code-injection",
    Caption = "Code injection",
    Description = "Jumps from the address into allocated memory and runs the original code there.",
    Category = "Manifold Engine",
    InSubMenu = false,
    Shortcut = "Ctrl+I",
    Order = 2,
    Tags = { "injection" },
    Requires = { "Address", "OriginalOpcodes", "JumpType" },
    Memory = {
        AskForInjectionAddress = true,
        AskForHookName = false,
        AppendToHookName = "",
    },
}
)MTPL"),
        };
        constexpr std::array<std::string_view, 1> kFile10 = {
            std::string_view(R"MTPL(<< Header >>

[ENABLE]

<< ScanModule >>
<< AssertBytes >>
<< Alloc >>

label(o_<< HookName >> r_<< HookName >>)
label(<< HookName >>Ptr << HookName >>Flag)

n_<< HookName >>:
  mov [<< HookName >>Ptr],<< BaseAddressRegister >>
  << IsTarget64Bit and "pushfq" or "pushfd" >>    // o_<< HookName >> takes the flags back: always leave through it
  cmp byte ptr [<< HookName >>Flag],0    // Disabled
  je o_<< HookName >>

<% for case = 1, Cases do %>
  cmp byte ptr [<< HookName >>Flag],<< hex(case) >>    // Case << case >>
  jne @f
    // your code here
    jmp o_<< HookName >>

  @@:
<% end %>
  mov byte ptr [<< HookName >>Flag],0    // Unhandled Case

o_<< HookName >>:
  << IsTarget64Bit and "popfq" or "popfd" >>
<< OriginalOpcodes >>
  jmp r_<< HookName >>

<< HookName >>Ptr:
  << PointerType >> 0
<< HookName >>Flag:
  db 0

<< HookNameParsed >><< AoBOffset >>:
  << JumpType >> n_<< HookName >>
<% if NopPadding ~= "" then %>
  << trim(NopPadding) >>
<% end %>
r_<< HookName >>:
registersymbol(<< HookNameParsed >> << HookName >>Ptr << HookName >>Flag)

[DISABLE]

<< HookNameParsed >><< AoBOffset >>:
  db << OriginalBytes >>

unregisterSymbol(<< HookNameParsed >> << HookName >>Ptr << HookName >>Flag)
dealloc(n_<< HookName >>)
)MTPL"),
        };
        constexpr std::array<std::string_view, 1> kFile11 = {
            std::string_view(R"MTPL(return {
    SchemaVersion = 2,
    Id = "manifold.builtin.conditional-hook",
    Caption = "Conditional hook",
    Description = "Runs the case that the byte <Name>Flag picks: 0 is off, a number without a case switches back to 0.",
    Category = "Manifold Engine",
    InSubMenu = false,
    Order = 7,
    Tags = { "injection", "aob", "pointer", "flag" },
    Requires = { "Module", "HookName", "AoBStr", "OriginalBytes", "OriginalOpcodes", "JumpType", "BaseAddressRegister" },
    Inputs = {
        { Name = "Cases", Type = "integer", Caption = "Cases", Default = 2, Min = 1, Max = 16 },
    },
    Memory = {
        AskForInjectionAddress = true,
        AskForHookName = true,
        AppendToHookName = "Hook",
    },
}
)MTPL"),
        };
        constexpr std::array<std::string_view, 1> kFile12 = {
            std::string_view(R"MTPL(define(<< HookName >>,<< Address >>)

[ENABLE]
assert(<< HookName >>,<< OriginalBytes >>)
alloc(newmem,<< AllocationSize >>,<< HookName >>)

label(code)
label(return)

newmem:
  // your code here

code:
<< OriginalOpcodes >>
  jmp return

<< HookName >>:
  << JumpType >> newmem
<% if NopPadding ~= "" then %>
  << trim(NopPadding) >>
<% end %>
return:

[DISABLE]
<< HookName >>:
  db << OriginalBytes >>

dealloc(newmem)
)MTPL"),
        };
        constexpr std::array<std::string_view, 1> kFile13 = {
            std::string_view(R"MTPL(return {
    SchemaVersion = 2,
    Id = "manifold.builtin.full-injection",
    Caption = "Full injection",
    Description = "A code injection with [ENABLE] and [DISABLE] that checks the original bytes before patching.",
    Category = "Manifold Engine",
    InSubMenu = false,
    Shortcut = "Ctrl+Shift+F",
    Order = 3,
    Tags = { "injection" },
    Requires = { "Address", "HookName", "OriginalBytes", "OriginalOpcodes", "JumpType" },
    Memory = {
        AskForInjectionAddress = true,
        AskForHookName = true,
        DefaultHookName = "INJECT",
        AppendToHookName = "",
    },
}
)MTPL"),
        };
        constexpr std::array<std::string_view, 1> kFile14 = {
            std::string_view(R"MTPL({
   Process : << Process >>
   Module  : << Module >>
   Address : << Address >>
   Bytes   : << OriginalBytes >>
   Date    : << Date >>
   Author  :
}
)MTPL"),
        };
        constexpr std::array<std::string_view, 1> kFile15 = {
            std::string_view(R"MTPL(<< Header >>

[ENABLE]

<< ScanModule >>
<< AssertBytes >>
<< Alloc >>

label(o_<< HookName >> r_<< HookName >>)
label(<< HookName >>Ptr)

n_<< HookName >>:
  mov [<< HookName >>Ptr],<< BaseAddressRegister >>

o_<< HookName >>:
<< OriginalOpcodes >>
  jmp r_<< HookName >>

<< HookName >>Ptr:
  << PointerType >> 0

<< HookNameParsed >><< AoBOffset >>:
  << JumpType >> n_<< HookName >>
<% if NopPadding ~= "" then %>
  << trim(NopPadding) >>
<% end %>
r_<< HookName >>:
registersymbol(<< HookNameParsed >> << HookName >>Ptr)

[DISABLE]

<< HookNameParsed >><< AoBOffset >>:
  db << OriginalBytes >>

unregisterSymbol(<< HookNameParsed >> << HookName >>Ptr)
dealloc(n_<< HookName >>)
)MTPL"),
        };
        constexpr std::array<std::string_view, 1> kFile16 = {
            std::string_view(R"MTPL(return {
    SchemaVersion = 2,
    Id = "manifold.builtin.pointer-hook",
    Caption = "Pointer hook",
    Description = "Keeps the base address of the instruction in <Name>Ptr, for records such as [PlayerPtr]+108.",
    Category = "Manifold Engine",
    InSubMenu = false,
    Order = 6,
    Tags = { "injection", "aob", "pointer" },
    Requires = { "Module", "HookName", "AoBStr", "OriginalBytes", "OriginalOpcodes", "JumpType", "BaseAddressRegister" },
    Memory = {
        AskForInjectionAddress = true,
        AskForHookName = true,
        AppendToHookName = "Hook",
    },
}
)MTPL"),
        };

        const std::array<BuiltinFile, 17> kFiles = {
            BuiltinFile{ "AOB Injection.CEA", std::span<const std::string_view>(kFile0) },
            BuiltinFile{ "AOB Injection.Settings.lua", std::span<const std::string_view>(kFile1) },
            BuiltinFile{ "Byte Patch.CEA", std::span<const std::string_view>(kFile2) },
            BuiltinFile{ "Byte Patch.Settings.lua", std::span<const std::string_view>(kFile3) },
            BuiltinFile{ "Call Lua.CEA", std::span<const std::string_view>(kFile4) },
            BuiltinFile{ "Call Lua.Settings.lua", std::span<const std::string_view>(kFile5) },
            BuiltinFile{ "Cheat Table Framework.CEA", std::span<const std::string_view>(kFile6) },
            BuiltinFile{ "Cheat Table Framework.Settings.lua", std::span<const std::string_view>(kFile7) },
            BuiltinFile{ "Code Injection.CEA", std::span<const std::string_view>(kFile8) },
            BuiltinFile{ "Code Injection.Settings.lua", std::span<const std::string_view>(kFile9) },
            BuiltinFile{ "Conditional Hook.CEA", std::span<const std::string_view>(kFile10) },
            BuiltinFile{ "Conditional Hook.Settings.lua", std::span<const std::string_view>(kFile11) },
            BuiltinFile{ "Full Injection.CEA", std::span<const std::string_view>(kFile12) },
            BuiltinFile{ "Full Injection.Settings.lua", std::span<const std::string_view>(kFile13) },
            BuiltinFile{ "Header.CEA", std::span<const std::string_view>(kFile14) },
            BuiltinFile{ "Pointer Hook.CEA", std::span<const std::string_view>(kFile15) },
            BuiltinFile{ "Pointer Hook.Settings.lua", std::span<const std::string_view>(kFile16) },
        };
    }

    std::string BuiltinFile::Text() const
    {
        std::string text;
        for (const std::string_view chunk : Chunks)
            text.append(chunk);
        return text;
    }

    std::span<const BuiltinFile> BuiltinFiles()
    {
        return kFiles;
    }
}
