#include "TestKit.h"

#include "App/Engine.h"
#include "App/Settings.h"
#include "Core/Text.h"
#include "Lua/DocRegistry.h"
#include "Lua/InputBox.h"
#include "Lua/LuaApi.h"
#include "Lua/LuaCompatGaps.h"
#include "Lua/LuaDocs.h"
#include "Lua/LuaEngine.h"
#include "Text/Highlight.h"

#include "lua.hpp"

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <windows.h>
#include <dbghelp.h>

namespace Manifold::Tests
{
    namespace
    {
        void LuaCheck(Engine& engine, const char* name, const std::string& code)
        {
            std::string result;
            const Status status = engine.Lua().RunWithResult(code, name, result);
            CHECK_MSG(status.Ok() && result == "ok", std::string(name) + ": " + (status.Ok() ? result : status.Text));
        }

        void Extensions(Engine& engine)
        {
            LuaCheck(engine, "split", R"LUA(
                local a, b, c = ("x, y, z"):split(", ")
                if a ~= "x" or b ~= "y" or c ~= "z" then return "split gave " .. tostring(a) .. tostring(b) .. tostring(c) end
                if select("#", string.split("a b", " ")) ~= 2 then return "split count" end
                if not ("table.lua"):endsWith(".lua") or not ("table.lua"):startsWith("table") then return "starts or ends" end
                if ("  \t a b \r\n"):trim() ~= "a b" or string.trim("") ~= "" then return "trim" end
                return "ok")LUA");
            // ∑ Cheat Engine adds the Lua 5.1 names at startup (LuaHandler.pas, InitializeLua); a table that used
            //   assert(loadstring(code)) failed in Manifold (owner report).
            LuaCheck(engine, "lua 5.1 names", R"LUA(
                local make = function(code) return assert(loadstring(code)) end
                if make("return 1 + 2")() ~= 3 then return "loadstring" end
                local broken, problem = loadstring("return +")
                if broken ~= nil or type(problem) ~= "string" then return "loadstring error" end
                if select("#", unpack({ 1, 2, 3 })) ~= 3 or package.loaders ~= package.searchers then return "unpack or loaders" end
                if math.pow(2, 10) ~= 1024.0 or math.abs(math.log10(1000) - 3) > 1e-12 or math.ldexp(0.5, 4) ~= 8.0 then return "pow, log10, ldexp" end
                if math.abs(math.atan2(1, 1) - math.pi / 4) > 1e-12 or math.mod(7, 3) ~= 1 or string.gfind ~= string.gmatch then return "atan2, mod, gfind" end
                if math.cosh(0) ~= 1 or math.sinh(0) ~= 0 or math.tanh(0) ~= 0 or math.tanh(100) ~= 1 or math.abs(math.tanh(0.5) - 0.46211715726000974) > 1e-15 then return "hyperbolic" end
                for _, x in ipairs({ 8, -3, 0.1, 1e308, -1e-310, 5e-324, 1 }) do
                  local m, e = math.frexp(x)
                  -- Rebuilt in two steps: 2^1024 alone overflows, as in Cheat Engine's ldexp (x * 2.0^exp).
                  local back = m * 2.0 ^ (e // 2) * 2.0 ^ (e - e // 2)
                  if math.abs(m) < 0.5 or math.abs(m) >= 1 or math.type(e) ~= "integer" or back ~= x then return "frexp " .. tostring(x) .. " gave " .. tostring(m) .. ", " .. tostring(e) end
                end
                local m, e = math.frexp(8)
                if m ~= 0.5 or e ~= 4 or select(2, math.frexp(0)) ~= 0 then return "frexp values" end
                if bit32 ~= nil or table.getn ~= nil or setfenv ~= nil then return "a name Cheat Engine does not have either" end
                return "ok")LUA");
            LuaCheck(engine, "module", R"LUA(
                package.loaded["oldstyletest.mod"] = nil
                local chunk = assert(loadstring([[
                  module("oldstyletest.mod", package.seeall)
                  counter = 5
                  function bump() counter = counter + 1; return tostring(counter) end
                ]]))
                chunk()
                local mod = package.loaded["oldstyletest.mod"]
                if type(mod) ~= "table" or oldstyletest.mod ~= mod or mod.counter ~= 5 or mod.bump() ~= "6" then return "module table" end
                if mod._NAME ~= "oldstyletest.mod" or mod._PACKAGE ~= "oldstyletest." or mod._M ~= mod then return "module fields" end
                if rawget(_G, "counter") ~= nil or rawget(_G, "bump") ~= nil then return "module leaked into _G" end
                package.loaded["oldstyletest.mod"] = nil
                oldstyletest = nil
                return "ok")LUA");
            LuaCheck(engine, "signed byte tables", R"LUA(
                if byteTableToDword({ 255, 255, 255, 255 }, true) ~= -1 then return "signed dword " .. tostring(byteTableToDword({ 255, 255, 255, 255 }, true)) end
                if byteTableToWord({ 0, 128 }, true) ~= -32768 then return "signed word " .. tostring(byteTableToWord({ 0, 128 }, true)) end
                if byteTableToDword({ 255, 255, 255, 255 }) ~= 4294967295 or byteTableToWord({ 0, 128 }) ~= 32768 then return "unsigned default" end
                return "ok")LUA");
            LuaCheck(engine, "extended from something else", R"LUA(
                if byteTableToExtended(extendedToByteTable(1.5)) ~= 1.5 then return "round trip" end
                if pcall(byteTableToExtended, "abc") then return "took a string" end
                return "ok")LUA");
            LuaCheck(engine, "module with the loader's file name", R"LUA(
                package.loaded.oldstyle2 = nil
                local chunk = assert(loadstring("module(...)\nvalue = 7"))
                local ok, problem = pcall(chunk, "oldstyle2", [[C:\fake\oldstyle2.lua]])
                if not ok then return "module(...) with the file name: " .. tostring(problem) end
                if package.loaded.oldstyle2 == nil or package.loaded.oldstyle2.value ~= 7 then return "value" end
                package.loaded.oldstyle2 = nil
                oldstyle2 = nil
                return "ok")LUA");
            LuaCheck(engine, "defines", R"LUA(
                if vtDword ~= 2 or vtAutoAssembler ~= 11 or soExactValue ~= 1 or mrhToggleActivation ~= 0 or mrhDecreaseValue ~= 7 then return "constants" end
                if clDefault ~= 0x20000000 or rtTruncated ~= 2 or fsmAligned ~= 1 then return "more constants" end
                if bptExecute ~= 0 or bptAccess ~= 1 or bptWrite ~= 2 then return "breakpoint triggers " .. tostring(bptAccess) .. "/" .. tostring(bptWrite) end
                if mrOK ~= 1 or mrOk ~= 1 or mrYes ~= 6 or mbOK ~= 2 or co_runtill ~= 3 or VK_F1 ~= 0x70 or PAGE_EXECUTE_READWRITE ~= 0x40 then return "dialog and key constants" end
                return "ok")LUA");
            LuaCheck(engine, "no process", R"LUA(
                local modules = enumModules()
                if type(modules) ~= "table" or #modules ~= 0 then return "enumModules" end
                if readInteger(0x10000) ~= nil then return "readInteger" end
                if writeInteger(0x10000, 1) ~= false then return "writeInteger" end
                return "ok")LUA");
            LuaCheck(engine, "local", R"LUA(
                if getAddressSafe("kernel32.GetTickCount", true) == nil then return "local export" end
                if lfs.attributes(".", "mode") ~= "directory" then return "lfs" end
                if extractFileNameWithoutExt([[C:\a\b.CT]]) ~= "b" or extractFilePath([[C:\a\b.CT]]) ~= [[C:\a\]] then return "paths" end
                if stringToMD5String("abc") ~= "900150983cd24fb0d6963f7d28e17f72" then return "md5" end
                return "ok")LUA");
        }

        void Records(Engine& engine)
        {
            LuaCheck(engine, "records", R"LUA(
                local mr = getAddressList().createMemoryRecord()
                mr.description = "lower"
                if mr.Description ~= "lower" then return "case" end
                mr.setDescription("dot")
                if mr.Description ~= "dot" then return "dot call" end
                mr:setDescription("colon")
                if mr.DESCRIPTION ~= "colon" then return "colon call" end
                if not rawequal(AddressList.getMemoryRecordByID(mr.ID), mr) then return "identity" end
                mr.MyField = 5
                if mr.myfield ~= 5 then return "extra field" end
                mr.DropDownList.Text = "0:Off\n1:On"
                if mr.DropDownCount ~= 2 or mr.DropDownDescription[1] ~= "On" or mr.DropDownValue[0] ~= "0" then return "drop-down" end
                local hotkey = mr.createHotkey({ VK_F1 }, mrhSetValue, "5", "set five")
                if mr.HotkeyCount ~= 1 or hotkey.Description ~= "set five" or mr.Hotkey[0].ID ~= hotkey.ID or hotkey.Action ~= mrhSetValue then return "hotkey" end
                mr.Options = "[moHideChildren,moActivateChildrenAsWell]"
                if not mr.Options:find("moHideChildren") or not mr.Options:find("moActivateChildrenAsWell") then return "options" end
                if memoryrecord_getDescription(mr) ~= "colon" then return "legacy global" end
                mr.Type = vtSingle
                if mr.VarType ~= vtSingle then return "type" end
                registerCustomTypeLua("Records test", 2, function(a, b) return a * 256 + b end, function(v) return v // 256, v % 256 end)
                mr.CustomTypeName = "Records test"
                if mr.Type ~= vtCustom then return "custom type" end
                mr.Type = vtCustom
                if mr.CustomTypeName ~= "Records test" then return "vtCustom dropped the custom type" end
                mr.Type = vtDword
                if mr.Type ~= vtDword or mr.CustomTypeName ~= "" then return "Type = vtDword left " .. mr.Type .. " " .. mr.CustomTypeName end
                return "ok")LUA");
            LuaCheck(engine, "activation hook", R"LUA(
                local group = getAddressList().createMemoryRecord()
                group.IsGroupHeader = true
                local calls = 0
                group.OnActivate = function(record, before, current)
                    calls = calls + 1
                    return false
                end
                group.Active = true
                if group.Active then return "activation should have been cancelled" end
                if calls ~= 1 then return "OnActivate calls " .. calls end
                group.OnActivate = function(record, before, current) return true end
                group.Active = true
                if not group.Active then return "activation should have passed" end
                return "ok")LUA");
        }

        // ∑ "strict.lua", which many scripts carry: reading or setting a global nobody declared is an error.
        void StrictGlobals()
        {
            Settings settings;
            Engine engine(settings);
            engine.Lua().Run("__manifoldHeadless = true", "headless");
            LuaCheck(engine, "strict globals", R"LUA(
                local record = getAddressList().createMemoryRecord()
                record.Description = "strict"
                record.Script = "{$lua}\nif syntaxcheck then return end\nif memrec.Description ~= 'strict' then error('memrec') end\n{$asm}\n[ENABLE]\n[DISABLE]\n"
                setmetatable(_G, {
                  __newindex = function(_, name) error("assign to undeclared variable '" .. name .. "'", 2) end,
                  __index = function(_, name) error("variable '" .. name .. "' is not declared", 2) end })
                return "ok")LUA");
            const Status on = engine.SetActive(*engine.Table().FindByDescription("strict"), true);
            CHECK_MSG(on && engine.Table().FindByDescription("strict")->Active, "a script of a table with strict globals: " + on.Text);
            CHECK(engine.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok());
            LuaCheck(engine, "the process with strict globals", "return rawget(_G, 'process') and 'ok' or 'no process'");
            engine.CloseProcess();

            Settings other;
            Engine library(other);
            LuaCheck(library, "callbacks from the metatable of _G", R"LUA(
                called = ""
                local callbacks = {}
                for _, name in ipairs({ "onMemRecPreExecute", "onMemRecPostExecute", "onOpenProcess" }) do
                  callbacks[name] = function() called = called .. name .. " " end
                end
                setmetatable(_G, { __index = callbacks })
                local record = getAddressList().createMemoryRecord()
                record.Description, record.IsGroupHeader = "group", true
                return "ok")LUA");
            CHECK(library.SetActive(*library.Table().FindByDescription("group"), true).Ok() && library.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok());
            library.CloseProcess();
            LuaCheck(library, "the callbacks", "return called == 'onMemRecPreExecute onMemRecPostExecute onOpenProcess ' and 'ok' or 'callbacks from the metatable of _G that were called: ' .. called");
        }

        void StrictBreakpoint()
        {
            Settings settings;
            Engine engine(settings);
            LuaCheck(engine, "strict globals", R"LUA(
                setmetatable(_G, {
                  __newindex = function(_, name) error("assign to undeclared variable '" .. name .. "'", 2) end,
                  __index = function(_, name) error("variable '" .. name .. "' is not declared", 2) end })
                return "ok")LUA");
            Disasm::RegisterValues registers{};
            registers.Rax = 10;
            Lua::PushRegisters(engine.Lua().State(), registers, true);
            LuaCheck(engine, "a breakpoint with strict globals", "RAX = RAX + 1 return 'ok'");
            CHECK(Lua::PullRegisters(engine.Lua().State(), registers, true) && registers.Rax == 11);
        }

        // The engine's own global that tells a run without windows is not set in the program.
        void StrictInternet()
        {
            Settings settings;
            Engine engine(settings);
            LuaCheck(engine, "getURL and showModal with strict globals", R"LUA(
                setmetatable(_G, {
                  __newindex = function(_, name) error("assign to undeclared variable '" .. name .. "'", 2) end,
                  __index = function(_, name) error("variable '" .. name .. "' is not declared", 2) end })
                local ok, page = pcall(getInternet().getURL, "nowhere:")
                if not ok or page ~= nil then return "getURL: " .. tostring(page) end
                local shown, result = pcall(createForm(false).showModal)
                return shown and result == mrCancel and "ok" or "showModal: " .. tostring(result))LUA");
        }

        void HugeNumbers(Engine& engine)
        {
            LuaCheck(engine, "huge numbers", R"LUA(
                local record = getAddressList().createMemoryRecord()
                local far = 0x7FF612340000
                for name, try in pairs({
                  ["OffsetCount"] = function() record.OffsetCount = far end,
                  ["setOffset with its arguments swapped"] = function() record.setOffset(far, 0x10) end,
                  ["Offset[i]"] = function() record.Offset[far] = 0x10 end,
                  ["DropDownValue[i]"] = function() record.DropDownValue[far] = "x" end,
                  ["stream.Size"] = function() createMemoryStream().Size = far end }) do
                  if pcall(try) then return name .. " took " .. far end
                end
                if record.OffsetCount ~= 0 or record.DropDownList.Count ~= 0 then return "something was left behind" end
                record.setOffset(2, 0x10)
                record.DropDownValue[2] = "x"
                if record.OffsetCount ~= 3 or record.Offset[2] ~= 0x10 or record.DropDownList.Count ~= 3 then return "small numbers" end
                record.destroy()
                return "ok")LUA");
        }

        // Handlers that clear the table in the middle of a switch: what they put in its place is not touched.
        void ClearingHandlers()
        {
            Settings settings;
            Engine engine(settings);
            engine.Lua().Run("__manifoldHeadless = true", "headless");
            LuaCheck(engine, "handlers that clear the table", R"LUA(
                function refill()
                  AddressList.clear()
                  for i = 1, 500 do
                    getAddressList().createMemoryRecord().OnActivate = function() strayed = "OnActivate of another record" return true end
                  end
                end
                function first()
                  local record = getAddressList().createMemoryRecord()
                  record.Description, record.IsGroupHeader = "first", true
                  return record
                end
                strayed = "nothing"
                first()
                onMemRecPreExecute = function() refill() end
                return "ok")LUA");
            CHECK(!engine.SetActive(*engine.Table().FindByDescription("first"), true).Ok());
            LuaCheck(engine, "onMemRecPreExecute clears the table", "return strayed == 'nothing' and 'ok' or 'ran ' .. strayed");
            LuaCheck(engine, "OnActivate that clears the table", R"LUA(
                strayed = "nothing"
                onMemRecPreExecute = nil
                AddressList.clear()
                first().OnActivate = function(record, before)
                  if not before then refill() end
                  return true
                end
                onMemRecPostExecute = function(record) strayed = "onMemRecPostExecute for a record that is gone" end
                return "ok")LUA");
            engine.SetActive(*engine.Table().FindByDescription("first"), true);
            LuaCheck(engine, "OnActivate clears the table", "return strayed == 'nothing' and 'ok' or 'ran ' .. strayed");
        }

        void RegisterNumbers(Engine& engine)
        {
            for (const bool wide : { true, false })
            {
                Disasm::RegisterValues registers{};
                registers.Rax = 10;
                registers.Rbx = 7;
                Lua::PushRegisters(engine.Lua().State(), registers, wide);
                LuaCheck(engine, "registers", wide ? "RAX = RAX / 2 RBX = RBX / 2 return 'ok'" : "EAX = EAX / 2 EBX = EBX / 2 return 'ok'");
                const bool changed = Lua::PullRegisters(engine.Lua().State(), registers, wide);
                CHECK_MSG(changed && registers.Rax == 5, "10 / 2 in a register gives " + std::to_string(registers.Rax));
                CHECK_MSG(registers.Rbx == 7, "7 / 2 is no whole number, the register keeps its value");
            }
        }

        void Streams(Engine& engine)
        {
            LuaCheck(engine, "streams", R"LUA(
                local stream = createStringStream("abc")
                if stream.Size ~= 3 or readStringLocal(stream.Memory, stream.Size) ~= "abc" then return "string stream" end
                stream.Position = 0
                if stream.readByte() ~= 97 then return "readByte" end
                local file = createTableFile("compat-test.txt")
                file.Stream.writeString("hello")
                local found = findTableFile("compat-test.txt")
                if not found or found.Stream.Size ~= 5 then return "table file" end
                local half = ("ab"):rep(1 << 20)
                file.Stream.DataString = half
                local into, from = file.Stream, file.Stream
                into.Position = into.Size
                if into.copyFrom(from, 0) ~= #half or file.Stream.DataString ~= half .. half then return "one stream of a table file copied into another" end
                found.delete()
                if findTableFile("compat-test.txt") ~= nil then return "delete" end
                return "ok")LUA");
        }

        void Forms(Engine& engine)
        {
            LuaCheck(engine, "forms", R"LUA(
                local form = createForm(false)
                local label = createLabel(form)
                label.Caption = "Hi"
                if label.Parent ~= form or form.ControlCount ~= 1 or form.Control[0] ~= label then return "parent" end
                label.Name = "lblHello"
                if form.lblHello ~= label or form.findComponentByName("lblHello") ~= label then return "names" end
                local list = createStringlist()
                list.add("a")
                list.add("b")
                if list.Count ~= 2 or list[1] ~= "b" or list.Text ~= "a\r\nb\r\n" then return "strings" end
                local memo = createMemo(form)
                memo.Lines.add("x")
                if memo.Text ~= "x" then return "memo " .. memo.Text end
                if not MainForm.findComponentByName("miTable") then return "miTable" end
                if MainForm.Menu.Items.Count < 5 then return "menu" end
                local item = createMenuItem(MainForm.Menu)
                item.Caption = "Mine"
                MainForm.Menu.Items.add(item)
                if MainForm.Menu.Items.find("Mine") ~= item then return "menu find" end
                if getLuaEngine().mOutput == nil or getLuaEngine().mScript == nil then return "lua engine" end
                if type(form.Font.Size) ~= "number" or form.Canvas.getTextWidth("abc") <= 0 then return "font" end
                if component_getComponent(AddressList, 1) == nil then return "address list header" end
                form.destroy()
                return "ok")LUA");
        }

        void CustomTypes(Engine& engine)
        {
            LuaCheck(engine, "custom types", R"LUA(
                registerCustomTypeLua("Twice", 4,
                    function(a, b, c, d) return (a | (b << 8) | (c << 16) | (d << 24)) * 2 end,
                    function(value) value = value // 2 return value & 0xFF, (value >> 8) & 0xFF, (value >> 16) & 0xFF, (value >> 24) & 0xFF end,
                    false)
                local twice = getCustomType("twice")
                if not twice or twice.byteSize ~= 4 then return "lookup" end
                if twice.byteTableToValue({ 1, 0, 0, 0 }) ~= 2 then return "to value" end
                if twice.valueToByteTable(10)[1] ~= 5 then return "to bytes" end
                return "ok")LUA");
            LuaCheck(engine, "string custom type", R"LUA(
                registerCustomTypeLua("Letters", 2,
                    function(a, b) return string.char(a, b) end,
                    function(text) return text:byte(1), text:byte(2) end,
                    false, true)
                local letters = getCustomType("Letters")
                if letters.byteTableToValue({ 72, 105 }) ~= "Hi" then return "to text" end
                if letters.valueToByteTable("Yo")[2] ~= 111 then return "to bytes" end
                local s = createStructure("letters")
                local e = s.addElement()
                e.Vartype = vtCustom
                e.CustomType = letters
                if e.Vartype ~= vtCustom or e.CustomTypeName ~= "Letters" or e.Bytesize ~= 2 or e.CustomType.Name ~= "Letters" then return "element custom type" end
                e.Vartype = vtDword
                if e.CustomTypeName ~= "" or e.CustomType ~= nil then return "custom type kept" end
                local bits = s.addElement()
                bits.Offset = 0x14
                bits.BitStart = 6
                bits.BitLength = 4
                bits.Vartype = vtBinary
                bits.DisplayMethod = "dtBinary"
                if bits.Vartype ~= vtBinary or bits.Bytesize ~= 2 or bits.BitStart ~= 6 or bits.BitLength ~= 4 or bits.DisplayMethod ~= "dtBinary" then return "binary element" end
                bits.BitLength = 1
                if bits.Bytesize ~= 1 then return "binary size" end
                s.destroy()
                return "ok")LUA");
        }

        void StructureCallbacks(Engine& engine)
        {
            LuaCheck(engine, "structure callbacks", R"LUA(
                structureLookupId = registerStructureNameLookup(function(address)
                    if address == 0x1234 then return "Thing", 0x1200 end
                end)
                structureOverrideId = registerStructureDissectOverride(function(structure, base)
                    if base ~= 0x1200 then return nil end
                    local second = structure.addElement()
                    second.Offset, second.Name, second.Vartype = 8, "Second", vtDword
                    local first = structure.addElement()
                    first.Offset, first.Name, first.Vartype = 0, "First", vtPointer
                    return true
                end)
                return "ok")LUA");
            const auto lookup = engine.Lua().LookupStructureName(0x1234);
            CHECK_MSG(lookup && lookup->Name == "Thing" && lookup->Address == 0x1200, "structure name lookup");
            CHECK_MSG(!engine.Lua().LookupStructureName(0x5678), "structure name lookup without a name");
            Table::StructDefinition& filled = engine.Structures().Add("Callback test");
            CHECK_MSG(engine.Lua().DissectStructure(filled, 0x1200) && filled.Fields.size() == 2 && filled.Fields[0].Name == "First" && filled.Fields[1].Offset == 8,
                "dissect override fills and sorts");
            Table::StructDefinition& declined = engine.Structures().Add("Callback test 2");
            CHECK_MSG(!engine.Lua().DissectStructure(declined, 0x9999) && declined.Fields.empty(), "dissect override declines");
            engine.Structures().Remove(filled);
            engine.Structures().Remove(declined);
            LuaCheck(engine, "an override that destroys its structure", R"LUA(
                destroyOverrideId = registerStructureDissectOverride(function(structure, base)
                    if base ~= 0x7777 then return nil end
                    structure.destroy()
                    return true
                end)
                return "ok")LUA");
            CHECK_MSG(!engine.Lua().DissectStructure(engine.Structures().Add("Destroyed"), 0x7777), "a structure its dissect override destroyed was sorted afterwards");
            LuaCheck(engine, "unregister the destroying override", "return unregisterStructureDissectOverride(destroyOverrideId) and 'ok' or 'unregister'");
            LuaCheck(engine, "callbacks that remove the next one", R"LUA(
                strayCalls, strays = "", {}
                local function remover(register, unregister, kind)
                    local first, second
                    first = register(function()
                        if not second then return end
                        unregister(second)
                        second = nil
                        local later = register(function() strayCalls = strayCalls .. kind .. " " return kind end)
                        strays[#strays + 1] = function() return unregister(first) and unregister(later) end
                    end)
                    second = register(function() return "removed" end)
                end
                remover(registerStructureNameLookup, unregisterStructureNameLookup, "name")
                remover(registerStructureDissectOverride, unregisterStructureDissectOverride, "dissect")
                return "ok")LUA");
            CHECK_MSG(!engine.Lua().LookupStructureName(0x5678), "a structure name lookup removed during the lookup was called");
            Table::StructDefinition& unfilled = engine.Structures().Add("Callback test 3");
            CHECK_MSG(!engine.Lua().DissectStructure(unfilled, 0x9999), "a dissect override removed during the lookup was called");
            engine.Structures().Remove(unfilled);
            LuaCheck(engine, "the removed callbacks", R"LUA(
                if #strays ~= 2 or not strays[1]() or not strays[2]() then return "unregister" end
                return strayCalls == "" and "ok" or "a function registered during the lookup was called in the place of a removed one: " .. strayCalls)LUA");
            LuaCheck(engine, "unregister structure callbacks", R"LUA(
                if not unregisterStructureNameLookup(structureLookupId) or not unregisterStructureDissectOverride(structureOverrideId) then return "unregister" end
                if unregisterStructureNameLookup(structureLookupId) then return "unregistered twice" end
                return "ok")LUA");
            CHECK_MSG(!engine.Lua().LookupStructureName(0x1234), "structure name lookup after unregister");
        }

        void LaterCallbacks(Engine& engine)
        {
            LuaCheck(engine, "slow structure callbacks", R"LUA(
                local function busy(milliseconds)
                    local stop = getTickCount() + milliseconds
                    while getTickCount() < stop do end
                end
                laterLookupId = registerStructureNameLookup(function(address)
                    if address ~= 0x4321 then return nil end
                    busy(150)
                    return "Slow", 0x4300
                end)
                laterOverrideId = registerStructureDissectOverride(function(structure, base)
                    if base ~= 0x4300 then return nil end
                    busy(150)
                    local field = structure.addElement()
                    field.Offset, field.Name, field.Vartype = 4, "Late", vtDword
                    return true
                end)
                return "ok")LUA");
            engine.SetAsync(true);
            std::optional<Lua::StructureLookup> named;
            bool nameDone = false;
            engine.Lua().LookupStructureNameLater(0x4321, [&](std::optional<Lua::StructureLookup> found) { named = found; nameDone = true; });
            Table::StructDefinition& later = engine.Structures().Add("Later test");
            bool handled = false;
            bool dissectDone = false;
            engine.Lua().DissectStructureLater(&later, 0x4300, [&](bool result) { handled = result; dissectDone = true; });
            double longest = 0.0;
            const double started = engine.Now();
            while ((!nameDone || !dissectDone) && engine.Now() - started < 5.0)
            {
                const double before = engine.Now();
                engine.Tick();
                longest = std::max(longest, engine.Now() - before);
            }
            CHECK_MSG(nameDone && named && named->Name == "Slow" && named->Address == 0x4300, "a slow name lookup finishes in the background");
            CHECK_MSG(dissectDone && handled && later.Fields.size() == 1 && later.Fields[0].Name == "Late", "a slow dissect override finishes in the background");
            CHECK_MSG(longest < 0.1, "one frame took " + std::to_string(longest) + " s while the lookups ran");
            engine.Structures().Remove(later);
            engine.SetAsync(false);
            LuaCheck(engine, "unregister slow structure callbacks", R"LUA(
                unregisterStructureNameLookup(laterLookupId)
                unregisterStructureDissectOverride(laterOverrideId)
                return "ok")LUA");

            bool none = false;
            engine.Lua().LookupStructureNameLater(0x4321, [&](std::optional<Lua::StructureLookup> found) { none = !found; });
            CHECK_MSG(none, "without lookups the answer comes at once");
        }

        // A callback that removes the next one of a lookup in the background and registers another, which can get its number.
        void LaterCallbacksRemoved(Engine& engine)
        {
            LuaCheck(engine, "callbacks that remove the next one in the background", R"LUA(
                local undo = {}
                local function remover(register, unregister)
                    local first, second
                    first = register(function()
                        if not second then return end
                        unregister(second)
                        second = nil
                        local later = register(function() return "registered during the lookup" end)
                        undo[#undo + 1] = function() return unregister(first) and unregister(later) end
                    end)
                    second = register(function() return "removed" end)
                end
                remover(registerStructureNameLookup, unregisterStructureNameLookup)
                remover(registerStructureDissectOverride, unregisterStructureDissectOverride)
                removeLater = function() return #undo == 2 and undo[1]() and undo[2]() and "ok" or "unregister" end
                return "ok")LUA");
            engine.SetAsync(true);
            std::string named = "no answer";
            std::optional<bool> handled;
            engine.Lua().LookupStructureNameLater(0x5678, [&](std::optional<Lua::StructureLookup> found) { named = found ? found->Name : ""; });
            Table::StructDefinition& unfilled = engine.Structures().Add("Later test 2");
            engine.Lua().DissectStructureLater(&unfilled, 0x9999, [&](bool result) { handled = result; });
            for (const double started = engine.Now(); (named == "no answer" || !handled) && engine.Now() - started < 5.0;)
                engine.Tick();
            engine.SetAsync(false);
            CHECK_MSG(named.empty(), "the name after a structure name lookup was removed during the lookup: " + named);
            CHECK_MSG(handled && !*handled, "a dissect override registered during the lookup was called in the place of a removed one");
            engine.Structures().Remove(unfilled);
            LuaCheck(engine, "unregister the callbacks of the background", "return removeLater()");
        }

        void VisibleRefresh(Engine& engine)
        {
            Table::AddressList& list = engine.Table();
            Table::MemoryRecord& shown = list.AddValue("Shown", "1000", Scan::ValueType::FourBytes);
            Table::MemoryRecord& hidden = list.AddValue("Hidden", "2000", Scan::ValueType::FourBytes);
            const int shownId = shown.Id;
            const int hiddenId = hidden.Id;
            engine.SetVisibleRecords({ shownId });
            engine.RefreshValues(true);
            CHECK_MSG(shown.RefreshedAt > 0.0 && shown.ValueText == "??", "a visible record is refreshed");
            CHECK_MSG(hidden.RefreshedAt < 0.0, "a record that is not shown is left alone");
            CHECK(engine.NeedsValue(hidden) && !engine.NeedsValue(shown));
            engine.RefreshRecord(hiddenId);
            CHECK(!engine.NeedsValue(hidden) && hidden.ValueText == "??");
            list.Remove(*list.FindById(shownId));
            list.Remove(*list.FindById(hiddenId));
        }

        void SymbolIndex(Engine& engine)
        {
            Target::Symbols& symbols = engine.Symbols();
            CHECK(symbols.Register("Beta", 0x7000, "test").Ok());
            CHECK(symbols.Register("Alpha", 0x7000, "test").Ok());
            CHECK_EQ(symbols.Describe(0x7000), std::string("Alpha"));
            CHECK(symbols.ExactName(0x7000) == std::optional<std::string>("Alpha"));
            const auto inside = symbols.Containing(0x7010, 0x100);
            CHECK(inside && inside->first == 0x7000 && inside->second == "Alpha");
            CHECK(!symbols.Containing(0x7200, 0x100));
            CHECK(!symbols.Containing(0x6FF0, 0x100));
            CHECK(symbols.Unregister("alpha"));
            CHECK_EQ(symbols.Describe(0x7000), std::string("Beta"));
            CHECK(symbols.Register("Beta", 0x7100, "test", true).Ok());
            CHECK_EQ(symbols.Describe(0x7100), std::string("Beta"));
            CHECK(symbols.Describe(0x7000) != "Beta");
            CHECK(symbols.Register("Gamma", 0x7200, "other").Ok());
            symbols.UnregisterOwner("test");
            CHECK(symbols.Describe(0x7100) != "Beta");
            CHECK_EQ(symbols.Describe(0x7200), std::string("Gamma"));
            CHECK(symbols.Unregister("Gamma"));
            CHECK(!symbols.ExactName(0x7200));
        }

        // Cheat Engine's export names are dbghelp's (SYMOPT_UNDNAME); every pair
        // was read from dbghelp, the odd ones from a test DLL built for it.
        void ExportNames()
        {
            const std::pair<const char*, const char*> cases[] = {
                { "_wtoi", "wtoi" },
                { "_wstat64i32", "wstat64i32" },
                { "_time64", "time64" },
                { "__RTDynamicCast", "_RTDynamicCast" },
                { "___three", "__three" },
                { "_invalid_parameter_noinfo_noreturn", "invalid_parameter_noinfo_noreturn" },
                { "GetTickCount", "GetTickCount" },
                { "_StdFn@8", "StdFn" },
                { "@FastFn@8", "FastFn" },
                { "VecFn@@8", "VecFn" },
                { "plain@12", "plain" },
                { "_9num@4", "9num" },
                { "_x@abc", "xabc" },
                { "a@b@1", "ab" },
                { "a@1b", "a" },
                { "ab@@cd", "abcd" },
                { "q@", "q" },
                { "_@x", "x" },
                { "__@5", "_" },
                { "_", "" },
                { "@lead", "lead" },
                { "Ordinal145", "Ordinal145" },
                { "?_Xlength_error@std@@YAXPEBD@Z", "std::_Xlength_error" },
                { "??4?$_SpinWait@$00@details@Concurrency@@QEAAAEAV012@AEBV012@@Z", "Concurrency::details::_SpinWait<1>::operator=" },
                { "??0Foo@@QEAA@XZ", "Foo::Foo" },
                { "??_7Foo@@6B@", "Foo::`vftable'" },
                { "??$f@H@@YAXH@Z", "f<int>" },
                { "?x@@3HA", "x" },
                { "?notreally", "notreally" },
            };
            for (const auto& [raw, shown] : cases)
                CHECK_MSG(Target::CheatEngineExportName(raw) == shown, std::string(raw) + " -> " + Target::CheatEngineExportName(raw));
        }

        struct NamedRvas
        {
            std::map<DWORD, std::vector<std::string>> Names;
            DWORD DirectoryRva = 0;
            DWORD DirectorySize = 0;
        };

        BOOL CALLBACK CollectDbghelpName(PSYMBOL_INFO info, ULONG, PVOID context)
        {
            auto& found = *static_cast<NamedRvas*>(context);
            const DWORD rva = static_cast<DWORD>(info->Address - info->ModBase);
            if (info->NameLen && rva && rva - found.DirectoryRva >= found.DirectorySize)
                found.Names[rva].emplace_back(info->Name, info->NameLen);
            return TRUE;
        }

        // The names of every export, from the DLL's own export table run through
        // CheatEngineExportName and from dbghelp the way Cheat Engine asks it,
        // must be the same at every address.
        void ExportNamesMatchDbghelp()
        {
            wchar_t system[MAX_PATH] = {};
            ::GetSystemDirectoryW(system, MAX_PATH);
            const HANDLE fake = reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(0x4D45584E));
            const DWORD options = ::SymGetOptions();
            ::SymSetOptions(SYMOPT_UNDNAME | SYMOPT_CASE_INSENSITIVE | SYMOPT_INCLUDE_32BIT_MODULES | SYMOPT_FAIL_CRITICAL_ERRORS | SYMOPT_NO_PROMPTS);
            // A search path that does not exist: exports only, no PDB.
            const std::filesystem::path nowhere = std::filesystem::temp_directory_path() / "manifold-no-symbols-here";
            if (!::SymInitializeW(fake, nowhere.wstring().c_str(), FALSE))
            {
                ::SymSetOptions(options);
                Skip("dbghelp could not start");
                return;
            }
            int compared = 0;
            for (const wchar_t* dll : { L"ucrtbase.dll", L"vcruntime140.dll", L"msvcp140.dll", L"kernel32.dll" })
            {
                const std::filesystem::path path = std::filesystem::path(system) / dll;
                const HMODULE mapped = ::LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_AS_IMAGE_RESOURCE | LOAD_LIBRARY_AS_DATAFILE);
                if (!mapped)
                    continue;
                const auto* image = reinterpret_cast<const std::uint8_t*>(reinterpret_cast<std::uintptr_t>(mapped) & ~std::uintptr_t(3));
                const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(image + reinterpret_cast<const IMAGE_DOS_HEADER*>(image)->e_lfanew);
                const IMAGE_DATA_DIRECTORY entry = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
                const auto* directory = reinterpret_cast<const IMAGE_EXPORT_DIRECTORY*>(image + entry.VirtualAddress);
                const auto* functions = reinterpret_cast<const DWORD*>(image + directory->AddressOfFunctions);
                const auto* names = reinterpret_cast<const DWORD*>(image + directory->AddressOfNames);
                const auto* ordinals = reinterpret_cast<const WORD*>(image + directory->AddressOfNameOrdinals);
                NamedRvas ours{ {}, entry.VirtualAddress, entry.Size };
                std::vector<bool> named(directory->NumberOfFunctions, false);
                const auto keep = [&](DWORD rva, const std::string& raw)
                    {
                        const std::string shown = Target::CheatEngineExportName(raw);
                        if (rva && rva - entry.VirtualAddress >= entry.Size && !shown.empty())
                            ours.Names[rva].push_back(shown);
                    };
                for (DWORD i = 0; i < directory->NumberOfNames; ++i)
                {
                    named[ordinals[i]] = true;
                    keep(functions[ordinals[i]], reinterpret_cast<const char*>(image + names[i]));
                }
                for (DWORD i = 0; i < directory->NumberOfFunctions; ++i)
                {
                    if (!named[i])
                        keep(functions[i], "Ordinal" + std::to_string(directory->Base + i));
                }
                ::FreeLibrary(mapped);

                NamedRvas theirs{ {}, entry.VirtualAddress, entry.Size };
                const DWORD64 base = 0x10000000;
                if (::SymLoadModuleExW(fake, nullptr, path.c_str(), nullptr, base, 0, nullptr, 0))
                {
                    ::SymEnumSymbols(fake, base, nullptr, &CollectDbghelpName, &theirs);
                    ::SymUnloadModule64(fake, base);
                }
                int differences = 0;
                for (auto* list : { &ours, &theirs })
                    for (auto& [rva, shown] : list->Names)
                        std::sort(shown.begin(), shown.end());
                for (const auto& [rva, shown] : ours.Names)
                {
                    const auto other = theirs.Names.find(rva);
                    if (other == theirs.Names.end() || other->second != shown)
                    {
                        if (++differences <= 3)
                            CHECK_MSG(false, WideToUtf8(dll) + "+" + Hex(rva) + ": " + shown.front() + " vs " + (other == theirs.Names.end() ? std::string("nothing") : other->second.front()));
                    }
                }
                CHECK_MSG(ours.Names.size() == theirs.Names.size(), WideToUtf8(dll) + ": " + std::to_string(ours.Names.size()) + " addresses vs " + std::to_string(theirs.Names.size()));
                CHECK_MSG(differences == 0, WideToUtf8(dll) + ": " + std::to_string(differences) + " addresses named differently");
                compared += static_cast<int>(ours.Names.size());
            }
            ::SymCleanup(fake);
            ::SymSetOptions(options);
            CHECK_MSG(compared > 1000, "export addresses compared with dbghelp: " + std::to_string(compared));
        }

        void TimerArguments()
        {
            Settings settings;
            Engine engine(settings);
            LuaCheck(engine, "timer arguments", R"LUA(
                createTimer(1, function(...) given = table.pack(...) end, "first", nil, 7, nil)
                plain = createTimer(1, function(...) alone = table.pack(...) end)
                return "ok")LUA");
            engine.Lua().Tick(100.0);
            engine.Lua().Tick(101.0);
            LuaCheck(engine, "timer arguments given", R"LUA(
                if alone.n ~= 1 or alone[1] ~= plain then return "without arguments the function gets the timer" end
                if given.n ~= 4 or given[1] ~= "first" or given[2] ~= nil or given[3] ~= 7 then return "the function got " .. given.n .. " arguments, the first is " .. tostring(given[1]) end
                return "ok")LUA");
        }

        void TimerEnabled()
        {
            Settings settings;
            Engine engine(settings);
            LuaCheck(engine, "timer", R"LUA(
                fired = 0
                timer = createTimer(nil, false)
                timer.Interval = 200
                timer.OnTimer = function() fired = fired + 1 end
                timer.Enabled = true
                return "ok")LUA");
            const auto fired = [&](const char* before, double now)
            {
                std::string count;
                engine.Lua().Run(before, "timer");
                engine.Lua().Tick(now);
                engine.Lua().RunWithResult("return tostring(fired)", "timer", count);
                return count;
            };
            CHECK_EQ(fired("", 100.0), "0");
            CHECK_EQ(fired("timer.Enabled = true", 100.15), "0");
            CHECK_MSG(fired("timer.setEnabled(true)", 100.25) == "1", "switching a running timer on again starts its interval anew");
            CHECK_EQ(fired("timer.setEnabled(false)", 101.0), "1");
            CHECK_MSG(fired("timer.setEnabled(true)", 102.0) == "1", "a timer switched on again with setEnabled fires at once");
            CHECK_EQ(fired("", 102.25), "2");
            CHECK_EQ(fired("timer.Enabled = false", 103.0), "2");
            CHECK_EQ(fired("timer.Enabled = true", 104.0), "2");
            CHECK_EQ(fired("", 104.25), "3");
            CHECK_EQ(fired("timer.Interval = 200", 104.4), "3");
            CHECK_MSG(fired("timer.Interval = 200", 104.5) == "4", "setting Interval to the value it has starts the interval anew");
            CHECK_EQ(fired("timer.Interval = 100", 104.55), "4");
            CHECK_EQ(fired("", 104.6), "4");
            CHECK_EQ(fired("", 104.7), "5");
        }

        void CallbackLimit(Engine& engine)
        {
            const int saved = engine.Options().ScriptCallbackLimitMs;
            engine.Options().ScriptCallbackLimitMs = 250;
            LuaCheck(engine, "endless timer", R"LUA(
                endlessTimer = createTimer(nil, false)
                endlessTimer.Interval = 1
                endlessTimer.OnTimer = function()
                    while true do
                        pcall(function() while true do end end)
                    end
                end
                endlessTimer.Enabled = true
                return "ok")LUA");
            const double started = engine.Now();
            for (int i = 0; i < 6; ++i)
            {
                engine.Lua().Tick(engine.Now());
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            const double spent = engine.Now() - started;
            CHECK_MSG(spent < 2.0, "the endless timer held the frame for " + std::to_string(spent) + " s");
            LuaCheck(engine, "endless timer is off", R"LUA(
                if endlessTimer.Enabled then return "still enabled" end
                endlessTimer.destroy()
                local value = 0
                for i = 1, 1000000 do value = value + i end
                if value ~= 500000500000 then return "ordinary code after the limit" end
                return "ok")LUA");
            engine.Options().ScriptCallbackLimitMs = saved;
        }

        void DialogTime(Engine& engine)
        {
            const int saved = engine.Options().ScriptCallbackLimitMs;
            engine.Options().ScriptCallbackLimitMs = 250;
            int wait = 300;
            const auto answer = [&] { std::this_thread::sleep_for(std::chrono::milliseconds(wait)); };
            Lua::DialogProvider user;
            user.AskText = [&](const std::string&, const std::string&, const std::string&) { answer(); return std::optional<std::string>("typed"); };
            user.Message = [&](const std::string&, const std::string&, Lua::MessageKind, const std::vector<int>&) { answer(); return static_cast<int>(Lua::ResultYes); };
            user.Select = [&](const std::string&, const std::string&, const std::vector<std::string>&, bool) { answer(); return std::pair<int, std::string>(0, "a"); };
            Lua::SetDialogProvider(user);
            LuaCheck(engine, "dialogs in a timer", R"LUA(
                dialogDone, dialogLoops = "", 0
                for name, open in pairs({
                  inputQuery = function() return inputQuery("Search", "Name", "") == "typed" end,
                  showMessage = function() showMessage("Hello") return true end,
                  messageDialog = function() return messageDialog("Sure?", mtConfirmation, mbYes, mbNo) == mrYes end,
                  __manifoldShowSelectionList = function() return __manifoldShowSelectionList("Pick", "One", { "a" }, false) == 0 end }) do
                  createTimer(1, function()
                    local answered = open()
                    local sum = 0
                    for i = 1, 200000 do sum = sum + i end
                    dialogDone = dialogDone .. (answered and name or "no " .. name) .. " "
                  end)
                end
                createTimer(1, function() showMessage("Hello") while true do dialogLoops = dialogLoops + 1 end end)
                asking = getAddressList().createMemoryRecord()
                asking.Description, asking.IsGroupHeader = "asking", true
                asking.OnActivate = function(_, before)
                  if before then handlerAnswer = messageDialog("Sure?", mtConfirmation, mbYes, mbNo) end
                  return true
                end
                createTimer(1, function()
                  asking.Active = true
                  local sum = 0
                  for i = 1, 200000 do sum = sum + i end
                  handlerDone = true
                end)
                return "ok")LUA");
            const auto run = [&]
            {
                for (int i = 0; i < 3; ++i)
                {
                    engine.Lua().Tick(engine.Now());
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
            };
            run();
            wait = 1;
            LuaCheck(engine, "a loop of dialogs in a handler", R"LUA(
                handlerRounds = 0
                asking.OnDeactivate = function()
                  while handlerRounds < 5000 do
                    showMessage("again")
                    for i = 1, 200000 do end
                    handlerRounds = handlerRounds + 1
                  end
                  return true
                end
                createTimer(1, function() asking.Active = false end)
                return "ok")LUA");
            run();
            LuaCheck(engine, "the record that asks", "asking.destroy() return 'ok'");
            Lua::ClearDialogProvider();
            engine.Options().ScriptCallbackLimitMs = saved;
            LuaCheck(engine, "after the dialogs", R"LUA(
                for _, name in ipairs({ "inputQuery", "showMessage", "messageDialog", "__manifoldShowSelectionList" }) do
                  if not dialogDone:find(name .. " ", 1, true) or dialogDone:find("no " .. name, 1, true) then return "the callback did not go on after " .. name .. ": " .. dialogDone end
                end
                if dialogLoops == 0 then return "the endless loop did not start" end
                if handlerAnswer ~= mrYes then return "the handler did not ask" end
                if not handlerDone then return "the callback did not go on after a dialog in OnActivate" end
                if handlerRounds == 0 or handlerRounds >= 5000 then return "the loop of dialogs in a handler ran " .. handlerRounds .. " rounds" end
                return "ok")LUA");
        }

        void SymbolCallbacks(Engine& engine)
        {
            LuaCheck(engine, "symbol lookup callbacks", R"LUA(
                symbolFailureId = registerSymbolLookupCallback(function(name)
                    if name == "Game::Thing::vftable" then return 0x4000 end
                    if name == "Recursive" then return getAddressSafe("Recursive") end
                end, slFailure)
                symbolStartId = registerSymbolLookupCallback(function(name)
                    if name == "Early" then return 0x5000 end
                end, slStart)
                if getAddressSafe("Game::Thing::vftable") ~= 0x4000 then return "failure callback" end
                if getAddressSafe("Game::Thing::vftable+10") ~= 0x4010 then return "inside an expression" end
                if getAddressSafe("Early") ~= 0x5000 then return "start callback" end
                if getAddressSafe("Unknown::vftable") ~= nil then return "unknown name" end
                if getAddressSafe("Recursive") ~= nil then return "recursion" end
                registerSymbol("Early", 0x6000, true)
                if getAddressSafe("Early") ~= 0x5000 then return "start callback before registered symbols" end
                unregisterSymbol("Early")
                return "ok")LUA");
            CHECK_EQ(engine.Evaluate("Game::Thing::vftable+8").value_or(0), 0x4008u);
            std::optional<std::uint64_t> fromThread = 1;
            std::thread([&] { fromThread = engine.Symbols().Resolve("Game::Thing::vftable"); }).join();
            CHECK_MSG(!fromThread, "symbol callbacks only run on the Lua thread");
            LuaCheck(engine, "unregister symbol lookup callbacks", R"LUA(
                if not unregisterSymbolLookupCallback(symbolFailureId) or not unregisterSymbolLookupCallback(symbolStartId) then return "unregister" end
                if unregisterSymbolLookupCallback(symbolFailureId) then return "unregistered twice" end
                if getAddressSafe("Game::Thing::vftable") ~= nil then return "still resolved" end
                local second
                local first = registerSymbolLookupCallback(function(name)
                    if name ~= "Removed" or not second then return end
                    unregisterSymbolLookupCallback(second)
                    second = nil
                    later = registerSymbolLookupCallback(function() return 0x7000 end, slStart)
                end, slFailure)
                second = registerSymbolLookupCallback(function(name) if name == "Removed" then return 0x6000 end end, slFailure)
                local found = getAddressSafe("Removed")
                unregisterSymbolLookupCallback(first)
                unregisterSymbolLookupCallback(later)
                if found ~= nil then return ("a callback removed during the lookup was called: %X"):format(found) end
                return "ok")LUA");
        }

        void WithoutProcess(Engine& engine)
        {
            LuaCheck(engine, "lua script without a process", R"LUA(
                local mr = getAddressList().createMemoryRecord()
                mr.Script = "{$lua}\nif syntaxcheck then return end\nif memrec.Active then startedByScript = false else startedByScript = true end\n[ENABLE]\n[DISABLE]\n"
                mr.Active = true
                if not mr.Active then return "not active: " .. tostring(mr.LastError) end
                if startedByScript ~= true then return "the Lua part did not run" end
                mr.Active = false
                if mr.Active then return "still active" end
                local hook = getAddressList().createMemoryRecord()
                hook.Script = "[ENABLE]\nalloc(newmem,$100)\nnewmem:\n  ret\n[DISABLE]\ndealloc(newmem)\n"
                hook.Active = true
                if hook.Active then return "a script that allocates ran without a process" end
                if not tostring(hook.LastError):find("ME-1005", 1, true) then return "error was " .. tostring(hook.LastError) end
                return "ok")LUA");
            const Asm::AaResult result = engine.AutoAssemble("[ENABLE]\n[DISABLE]\n", false);
            CHECK_MSG(result.Ok(), result.Error.Text);
            CHECK(engine.ActiveScripts().empty());

            LuaCheck(engine, "turn everything off", R"LUA(
                local group = getAddressList().createMemoryRecord()
                group.IsGroupHeader = true
                group.Active = true
                local child = getAddressList().createMemoryRecord()
                child.IsGroupHeader = true
                child.appendToEntry(group)
                child.Active = true
                if not group.Active or not child.Active then return "setup" end
                return "ok")LUA");
            CHECK(engine.DeactivateAll().empty());
            bool anyActive = false;
            engine.Table().ForEach([&](Table::MemoryRecord& record) { anyActive = anyActive || record.Active; });
            CHECK(!anyActive);
        }

        void SettingsRoundTrip()
        {
            wchar_t temp[MAX_PATH] = L"";
            ::GetTempPathW(MAX_PATH, temp);
            const std::filesystem::path path = std::filesystem::path(temp) / L"manifold-settings-test.ini";
            Settings written;
            written.ActiveScriptsOnQuit = QuitPolicy::Disable;
            written.CompactMode = true;
            written.ReleaseMode = true;
            CHECK(written.Save(path).Ok());
            Settings read;
            CHECK(read.Load(path));
            CHECK(read.ActiveScriptsOnQuit == QuitPolicy::Disable);
            CHECK(read.CompactMode);
            CHECK(read.ReleaseMode);
            std::error_code ignored;
            std::filesystem::remove(path, ignored);
        }

        void ScriptMenus(Engine& engine)
        {
            LuaCheck(engine, "script menus", R"LUA(
                local view = getMemoryViewForm()
                local popup = view.debuggerpopup
                if popup == nil then return "no popup" end
                menuClicks, menuOpened = 0, 0
                popup.OnPopup = function(sender) menuOpened = menuOpened + 1 end
                local item = createMenuItem(popup)
                item.Caption = "&Copy signature"
                item.OnClick = function(sender) menuClicks = menuClicks + 10 end
                popup.Items.add(item)
                local hidden = createMenuItem(popup)
                hidden.Caption = "Hidden"
                hidden.Visible = false
                popup.Items.add(hidden)
                local root = createMenuItem(view.Menu)
                root.Caption = "Manifold"
                view.Menu.Items.add(root)
                local child = createMenuItem(view.Menu)
                child.Caption = "Find"
                child.Shortcut = "Ctrl+Shift+F"
                child.OnClick = function() menuClicks = menuClicks + 1 end
                root.add(child)
                menuItemId = 0
                return "ok")LUA");
            Lua::LuaEngine& lua = engine.Lua();
            const std::uint64_t generation = lua.MenuGeneration();
            const auto popup = lua.MenuItems(Lua::ScriptMenu::MemoryViewPopup);
            CHECK_MSG(popup.size() == 1 && popup[0].Caption == "Copy signature", std::to_string(popup.size()));
            const auto menu = lua.MenuItems(Lua::ScriptMenu::MemoryViewMenu);
            CHECK_MSG(menu.size() == 1 && menu[0].Caption == "Manifold" && menu[0].Children.size() == 1, std::to_string(menu.size()));
            if (menu.size() == 1 && menu[0].Children.size() == 1)
                CHECK_EQ(menu[0].Children[0].Shortcut, std::string("Ctrl+Shift+F"));
            lua.MenuOpening(Lua::ScriptMenu::MemoryViewPopup);
            if (!popup.empty())
                lua.ClickMenuItem(popup[0].Id);
            if (menu.size() == 1 && menu[0].Children.size() == 1)
                lua.ClickMenuItem(menu[0].Children[0].Id);
            LuaCheck(engine, "script menu clicks", R"LUA(
                if menuOpened ~= 1 then return "popup " .. menuOpened end
                if menuClicks ~= 11 then return "clicks " .. menuClicks end
                local view = getMemoryViewForm()
                view.Menu.Items[view.Menu.Items.Count - 1].Caption = "Renamed"
                return "ok")LUA");
            CHECK(lua.MenuGeneration() != generation);
            const auto renamed = lua.MenuItems(Lua::ScriptMenu::MemoryViewMenu);
            CHECK(renamed.size() == 1 && renamed[0].Caption == "Renamed");

            const std::size_t before = lua.MenuItems(Lua::ScriptMenu::MainMenu).size();
            LuaCheck(engine, "main menu", R"LUA(
                local menu = MainForm.Menu
                mainOpened, mainClicks = 0, 0
                local root = createMenuItem(menu)
                root.Caption = "Unreal &Engine"
                root.OnClick = function() mainOpened = mainOpened + 1 end
                menu.Items.add(root)
                local entry = createMenuItem(menu)
                entry.Caption = "Inspector..."
                entry.Shortcut = "Ctrl+Alt+U"
                entry.OnClick = function() mainClicks = mainClicks + 1 end
                root.add(entry)
                local extra = createMenuItem(menu)
                extra.Caption = "Script help"
                MainForm.miHelp.add(extra)
                return "ok")LUA");
            const auto main = lua.MenuItems(Lua::ScriptMenu::MainMenu);
            CHECK_MSG(main.size() == before + 2, std::to_string(main.size()));
            const auto help = std::find_if(main.begin(), main.end(), [](const Lua::ScriptMenuItem& item) { return item.Merge == "help"; });
            CHECK(help != main.end() && help->Children.size() == 1 && help->Children[0].Caption == "Script help");
            const auto unreal = std::find_if(main.begin(), main.end(), [](const Lua::ScriptMenuItem& item) { return item.Caption == "Unreal Engine"; });
            CHECK(unreal != main.end() && unreal->Merge.empty() && unreal->Children.size() == 1);
            CHECK(std::none_of(main.begin(), main.end(), [](const Lua::ScriptMenuItem& item) { return item.Caption == "File" || item.Caption == "Table"; }));
            if (unreal != main.end() && unreal->Children.size() == 1)
            {
                CHECK_EQ(unreal->Children[0].Shortcut, std::string("Ctrl+Alt+U"));
                lua.ClickMenuItem(unreal->Id);
                lua.ClickMenuItem(unreal->Children[0].Id);
            }
            LuaCheck(engine, "main menu clicks", R"LUA(
                if mainOpened ~= 1 then return "opened " .. mainOpened end
                if mainClicks ~= 1 then return "clicks " .. mainClicks end
                return "ok")LUA");

            LuaCheck(engine, "list view", R"LUA(
                local form = createForm(false)
                form.Caption = "List view test"
                listForm = form
                local view = createListView(form)
                view.Align, view.ViewStyle, view.RowSelect, view.Checkboxes = alClient, "vsReport", true, true
                for _, column in ipairs({ { "Offset", 70 }, { "Name", 200 }, { "Type", 120 } }) do
                    local c = view.Columns.add()
                    c.Caption, c.Width = column[1], column[2]
                end
                view.Columns[2].Alignment = taRightJustify or 1
                for i = 1, 3 do
                    local item = view.Items.add()
                    item.Caption = string.format("%04X", i * 8)
                    item.SubItems.add("field" .. i)
                    item.SubItems.add("int32")
                end
                listView = view
                listEvents = {}
                view.OnSelectItem = function(sender, item, selected) listEvents[#listEvents + 1] = item.Caption .. (selected and "+" or "-") end
                view.OnColumnClick = function(sender, column) listEvents[#listEvents + 1] = "column " .. column.Caption end
                view.OnItemChecked = function(sender, item) listEvents[#listEvents + 1] = "checked " .. item.Caption .. tostring(item.Checked) end
                form.show()
                return "ok")LUA");
            const auto forms = lua.ShownForms();
            const auto form = std::find_if(forms.begin(), forms.end(), [](const Lua::ScriptForm& item) { return item.Caption == "List view test"; });
            CHECK(form != forms.end());
            if (form != forms.end())
            {
                CHECK(form->Unsupported.empty());
                CHECK_EQ(form->Controls.size(), 1u);
                if (form->Controls.size() == 1)
                {
                    const Lua::ScriptControl& view = form->Controls[0];
                    CHECK_EQ(view.Kind, std::string("listview"));
                    CHECK(view.Unsupported.empty() && view.ViewStyle == 3 && view.CheckBoxes);
                    CHECK(view.Columns.size() == 3 && view.Columns[1].Caption == "Name" && view.Columns[1].Width == 200 && view.Columns[2].Alignment == 1);
                    CHECK(view.Rows.size() == 3 && view.Rows[1].Text == "0010" && view.Rows[1].Sub == std::vector<std::string>({ "field2", "int32" }));
                    CHECK_EQ(view.ItemIndex, -1);
                    if (view.Rows.size() == 3)
                    {
                        lua.SetFormValue(view.Id, "itemindex", "0");
                        lua.FireFormEvent(view.Id, "itemselect", { -1 });
                        lua.SetFormValue(view.Id, "itemindex", "2");
                        lua.FireFormEvent(view.Id, "itemselect", { 0 });
                        lua.FireFormEvent(view.Id, "columnclick", { 1 });
                        lua.SetFormValue(view.Rows[1].Id, "checked", "1");
                        lua.FireFormEvent(view.Id, "itemcheck", { view.Rows[1].Id });
                    }
                }
            }
            LuaCheck(engine, "list view events", R"LUA(
                local text = table.concat(listEvents, ",")
                if text ~= "0008+,0008-,0018+,column Name,checked 0010true" then return text end
                if listView.Selected == nil or listView.Selected.Caption ~= "0018" or listView.ItemIndex ~= 2 then return "selected" end
                listView.Items.clear()
                listForm.destroy()
                return "ok")LUA");

            engine.TakeRequests();
            LuaCheck(engine, "memory view bridge", R"LUA(
                local view = getMemoryViewForm()
                view.DisassemblerView.SelectedAddress = 0x140001000
                if view.DisassemblerView.SelectedAddress ~= 0x140001000 then return "selected" end
                local hex = view.HexadecimalView
                hex.Address = 0x140002000
                hex.SelectionStart = 0x140002000
                hex.SelectionStop = 0x140002007
                if hex.SelectionStart ~= 0x140002000 or hex.SelectionStop ~= 0x140002007 then return "hex selection" end
                if hex.Address ~= 0x140002000 then return "hex address " .. tostring(hex.Address) end
                view.show()
                return "ok")LUA");
            const std::vector<UiRequest> requests = engine.TakeRequests();
            const auto has = [&](UiRequestKind kind, std::uint64_t address, std::uint64_t start, std::uint64_t stop)
                {
                    return std::any_of(requests.begin(), requests.end(), [&](const UiRequest& request)
                        { return request.Kind == kind && request.Address == address && request.Start == start && request.Stop == stop; });
                };
            CHECK(has(UiRequestKind::MemoryViewerSelect, 0x140001000, 0, 0));
            CHECK(has(UiRequestKind::MemoryViewerHex, 0x140002000, 0, 0));
            CHECK(has(UiRequestKind::MemoryViewerHex, 0, 0x140002000, 0x140002007));
            CHECK(has(UiRequestKind::MemoryViewerRaise, 0, 0, 0));
            CHECK(engine.SelectedCodeAddress == 0x140001000);
        }

        void ScriptForms(Engine& engine)
        {
            LuaCheck(engine, "script form", R"LUA(
                formPicks, formClosed = {}, false
                local form = createForm(false)
                form.Caption = "Hits"
                form.ClientWidth, form.ClientHeight = 300, 120
                local list = createListBox(form)
                list.Align = "alClient"
                list.Items.add("first")
                list.Items.add("second")
                list.OnClick = function(sender) formPicks[#formPicks + 1] = sender.ItemIndex end
                form.OnClose = function() formClosed = true return caFree end
                form.show()
                scriptForm, scriptList = form, list
                local odd = createForm(true)
                createTrackBar(odd)
                odd.Caption = "Odd"
                oddForm = odd
                return "ok")LUA");
            Lua::LuaEngine& lua = engine.Lua();
            CHECK(lua.FormsShown());
            const auto forms = lua.ShownForms();
            CHECK_EQ(forms.size(), static_cast<std::size_t>(2));
            const auto hits = std::find_if(forms.begin(), forms.end(), [](const Lua::ScriptForm& form) { return form.Caption == "Hits"; });
            const auto odd = std::find_if(forms.begin(), forms.end(), [](const Lua::ScriptForm& form) { return form.Caption == "Odd"; });
            CHECK(odd != forms.end() && odd->Unsupported == "TTrackBar");
            CHECK(hits != forms.end());
            if (hits == forms.end())
                return;
            CHECK(hits->Unsupported.empty() && hits->ClientWidth == 300 && hits->ClientHeight == 120);
            CHECK(hits->Controls.size() == 1);
            if (hits->Controls.size() != 1)
                return;
            const Lua::ScriptControl& list = hits->Controls[0];
            CHECK(list.Kind == "listbox" && list.X == 0 && list.Y == 0 && list.W == 300 && list.H == 120 && list.Items.size() == 2 && list.ItemIndex == -1);
            lua.SetFormValue(list.Id, "itemindex", "1");
            lua.FireFormEvent(list.Id, "select");
            lua.SetFormBounds(hits->Id, 10, 20, 340, 180, 320, 140);
            const auto after = lua.ShownForms();
            const auto again = std::find_if(after.begin(), after.end(), [](const Lua::ScriptForm& form) { return form.Caption == "Hits"; });
            CHECK(again != after.end() && !again->Controls.empty() && again->Controls[0].ItemIndex == 1);
            if (again != after.end() && !again->Controls.empty())
                CHECK(again->Controls[0].W == 320 && again->Controls[0].H == 140);
            lua.CloseForm(hits->Id);
            LuaCheck(engine, "script form events", R"LUA(
                if #formPicks ~= 1 or formPicks[1] ~= 1 then return "picks " .. #formPicks end
                if not formClosed then return "closed" end
                if scriptList.ItemIndex ~= 1 then return "index" end
                oddForm.close()
                return "ok")LUA");
            CHECK(lua.ShownForms().empty());
            CHECK(!lua.FormsShown());
        }

        void BrokenFormAlone(Engine& engine)
        {
            Lua::LuaEngine& lua = engine.Lua();
            LuaCheck(engine, "a form with a wrong assignment", R"LUA(
                wellForm, brokenForm = createForm(true), createForm(true)
                wellForm.Caption, brokenForm.Caption = "Well", "Broken"
                createLabel(wellForm).Caption = "text"
                brokenMemo = createMemo(brokenForm)
                brokenMemo.Lines = 5
                return "ok")LUA");
            const auto shown = [&]
                {
                    std::string captions;
                    for (const Lua::ScriptForm& form : lua.ShownForms())
                        captions += form.Caption + " ";
                    return captions;
                };
            lua.ClearOutput();
            CHECK_MSG(shown() == "Well ", "shown beside a form with a wrong assignment: " + shown());
            shown();
            std::string told;
            lua.Console().Visit(0, lua.Console().Count(), [&](std::size_t, const Lua::ConsoleEntry& entry) { told += entry.PlainText() + "\n"; });
            CHECK_MSG(told.find("Broken") != std::string::npos && lua.Console().Count() == 1, "the script is not told once which form is not shown: " + told);
            LuaCheck(engine, "the form put right", R"LUA(
                brokenMemo.Lines = createStringlist()
                return "ok")LUA");
            CHECK_MSG(shown() == "Well Broken ", "shown after the assignment was put right: " + shown());
            LuaCheck(engine, "both forms closed", R"LUA(
                wellForm.destroy()
                brokenForm.destroy()
                return "ok")LUA");
        }

        void StringListEdits(Engine& engine)
        {
            LuaCheck(engine, "objects of a string list", R"LUA(
                local list = createStringlist()
                local function state()
                  local out = {}
                  for i = 0, list.Count - 1 do out[#out + 1] = list[i] .. "=" .. tostring(list.Objects[i]) end
                  return table.concat(out, " ")
                end
                for _, name in ipairs({ "a", "b", "c", "d" }) do list.add(name) end
                local ok, problem = pcall(list.delete, 2)
                if not ok then return "delete(2): " .. problem end
                if state() ~= "a=nil b=nil d=nil" then return "delete: " .. state() end
                list.clear()
                for i, name in ipairs({ "a", "b", "c", "d" }) do if i == 2 then list.add(name) else list.addObject(name, i) end end
                list.insert(1, "new")
                if state() ~= "a=1 new=nil b=nil c=3 d=4" then return "insert: " .. state() end
                list.remove("a")
                if state() ~= "new=nil b=nil c=3 d=4" then return "remove: " .. state() end
                list.delete(0)
                if state() ~= "b=nil c=3 d=4" then return "delete(0): " .. state() end
                list.delete(2)
                if state() ~= "b=nil c=3" then return "delete(last): " .. state() end
                list.add("e")
                if state() ~= "b=nil c=3 e=nil" then return "add: " .. state() end
                return "ok")LUA");
        }

        void StringListObjectsMove(Engine& engine)
        {
            LuaCheck(engine, "objects move with their lines", R"LUA(
                local function filled(...)
                  local list = createStringlist()
                  for i, name in ipairs({ ... }) do list.addObject(name, name .. "'s") end
                  return list
                end
                local problems = {}
                local function expect(what, list, expected)
                  local out = {}
                  for i = 0, list.Count - 1 do out[#out + 1] = list[i] .. "=" .. tostring(list.Objects[i]) end
                  if table.concat(out, " ") ~= expected then problems[#problems + 1] = what .. ": " .. table.concat(out, " ") end
                end
                local list = filled("a")
                list.addStrings(filled("b", "c"))
                expect("addStrings", list, "a=a's b=b's c=c's")
                list = filled("a", "b")
                list.assign(list)
                expect("assign to itself", list, "a=a's b=b's")
                list:assign(list)
                expect("assign to itself with a colon", list, "a=a's b=b's")
                list.assign(nil)
                expect("assign(nil)", list, "")
                list = filled("a", "b", "c")
                list.exchange(0, 2)
                expect("exchange", list, "c=c's b=b's a=a's")
                list = filled("c", "a", "b")
                list.sort()
                expect("sort", list, "a=a's b=b's c=c's")
                list.CommaText = "x,y"
                expect("CommaText", list, "x=nil y=nil")
                return #problems == 0 and "ok" or table.concat(problems, ", "))LUA");
        }

        void StringListsAssigned(Engine& engine)
        {
            LuaCheck(engine, "Items and Lines from one list", R"LUA(
                local form = createForm(false)
                local list = createStringlist()
                local first, second, combo, memo, group = createListBox(form), createListBox(form), createComboBox(form), createMemo(form), createRadioGroup(form)
                list.addObject("one", 11)
                first.Items = list
                combo.Items = list
                memo.Lines = list
                group.Items = list
                list.clear()
                list.add("two")
                list.add("three")
                second.Items = list
                list.destroy()
                if first.Items.Count ~= 1 or first.Items[0] ~= "one" then return "first list box: " .. first.Items.Text end
                if first.Items.Objects[0] ~= 11 then return "object " .. tostring(first.Items.Objects[0]) end
                if combo.Items.Count ~= 1 or combo.Items[0] ~= "one" then return "combo box: " .. combo.Items.Text end
                if memo.Lines.Count ~= 1 or memo.Text ~= "one" then return "memo: " .. memo.Text end
                if group.Items.Count ~= 1 or group.Items[0] ~= "one" then return "radio group: " .. group.Items.Text end
                if second.Items.Count ~= 2 or second.Items[1] ~= "three" then return "second list box: " .. second.Items.Text end
                memo.Lines = memo.Lines
                if memo.Text ~= "one" then return "assigned to itself: " .. memo.Text end
                local changes = 0
                memo.OnChange = function() changes = changes + 1 end
                memo.Lines = second.Items
                memo.Lines.add("four")
                if memo.Lines.Count ~= 3 or second.Items.Count ~= 2 or changes ~= 2 then return "memo after another box: " .. memo.Text .. " " .. changes end
                form.destroy()
                return "ok")LUA");
        }

        void BrokenFormTakesThePrint(Engine& engine)
        {
            LuaCheck(engine, "print goes into a memo that is then assigned wrongly", R"LUA(
                wellForm, brokenForm, printBefore = createForm(true), createForm(true), print
                wellForm.Caption, brokenForm.Caption = "Well", "Broken"
                logMemo = createMemo(brokenForm)
                print = function(text) logMemo.Lines.add(tostring(text)) end
                logMemo.Lines = "text"
                return "ok")LUA");
            engine.Lua().ClearOutput();
            std::string captions, told;
            for (const Lua::ScriptForm& form : engine.Lua().ShownForms())
                captions += form.Caption + " ";
            CHECK_MSG(captions == "Well ", "shown beside a broken form that holds the output of print: " + captions);
            engine.Lua().Console().Visit(0, engine.Lua().Console().Count(), [&](std::size_t, const Lua::ConsoleEntry& entry) { told += entry.PlainText() + "\n"; });
            CHECK_MSG(told.find("Broken") != std::string::npos, "with print taken by the script, the Lua output says of a form that is not shown: " + told);
            LuaCheck(engine, "print put back", "print = printBefore wellForm.destroy() brokenForm.destroy() return 'ok'");
        }

        void SubItemsAssigned(Engine& engine)
        {
            LuaCheck(engine, "SubItems from one list", R"LUA(
                local form, list = createForm(false), createStringlist()
                local view = createListView(form)
                local first, second = view.Items.add(), view.Items.add()
                list.add("one")
                first.SubItems = list
                list.clear()
                list.add("two")
                second.SubItems = list
                local text = first.SubItems[0]
                form.destroy()
                return text == "one" and "ok" or "the first row shows " .. tostring(text))LUA");
        }

        void ScriptLayout(Engine& engine)
        {
            LuaCheck(engine, "lazarus layout", R"LUA(
                local form = createForm(false)
                form.ClientWidth, form.ClientHeight = 200, 200
                local function panel(parent, align, size)
                  local p = createPanel(parent)
                  p.Align = align
                  if align == "alTop" or align == "alBottom" then p.Height = size else p.Width = size end
                  p.BevelOuter = "bvNone"
                  return p
                end
                local a, b, c = panel(form, "alTop", 10), panel(form, "alTop", 20), panel(form, "alTop", 30)
                if c.Top ~= 0 or b.Top ~= 30 or a.Top ~= 50 then return string.format("alTop order %d %d %d", c.Top, b.Top, a.Top) end
                if a.Width ~= 200 then return "alTop width " .. a.Width end
                local body = panel(form, "alClient", 0)
                if body.Top ~= 60 or body.Height ~= 140 then return string.format("alClient %d %d", body.Top, body.Height) end
                local editor = panel(body, "alClient", 0)
                local splitter = createSplitter(body)
                splitter.Align = "alLeft"
                splitter.Width = 6
                local tree = panel(body, "alLeft", 80)
                if tree.Left ~= 0 or splitter.Left ~= 80 or editor.Left ~= 86 or editor.Width ~= 114 then
                  return string.format("splitter %d %d %d %d", tree.Left, splitter.Left, editor.Left, editor.Width)
                end
                local spaced = createPanel(form)
                spaced.BevelOuter = "bvNone"
                spaced.Align = "alBottom"
                spaced.Height = 20
                spaced.BorderSpacing.Around = 6
                if spaced.Left ~= 6 or spaced.Width ~= 188 or spaced.Top ~= 174 then return string.format("spacing %d %d %d", spaced.Left, spaced.Width, spaced.Top) end
                local framed = createPanel(form)
                framed.Align = "alNone"
                framed.Width, framed.Height = 50, 50
                local inner = createPanel(framed)
                inner.Align = "alClient"
                if inner.Left ~= 1 or inner.Width ~= 48 then return string.format("bevel inset %d %d", inner.Left, inner.Width) end
                local label = createLabel(spaced)
                label.Align = "alLeft"
                label.Caption = "Status text"
                if label.Width <= 20 then return "autosize " .. label.Width end
                local view = createTreeView(form)
                local root = view.Items:add("Root")
                local child = root:add("Child")
                local other = view.Items.add("Other")
                if root.Text ~= "Root" or other.Text ~= "Other" or child.Text ~= "Child" then return "node text" end
                if root.Count ~= 1 or child.Parent ~= root or view.Items.Count ~= 3 then return "node tree" end
                local one, two = createPanel(form), createPanel(form)
                if tostring(one) == tostring(two) or not tostring(one):match("^TPanel: %x+$") then return "tostring " .. tostring(one) end
                form.destroy()
                return "ok")LUA");
        }

        void PaintBoxCanvas(Engine& engine)
        {
            LuaCheck(engine, "paint box canvas", R"LUA(
                local form = createForm(false)
                form.ClientWidth, form.ClientHeight = 200, 100
                local box = createPaintBox(form)
                box.Align = "alClient"
                local bitmap = createBitmap(300, 200)
                local c = bitmap.Canvas
                c.Brush.Color = 0x101010
                c.fillRect(0, 0, 200, 100)
                c.Pen.Color = 0xFFFFFF
                c.line(0, 0, 10, 10)
                c.textOut(5, 5, "hi")
                c.ellipse(1, 1, 9, 9)
                local painted = 0
                box.OnPaint = function(sender)
                  painted = painted + 1
                  sender.Canvas.draw(0, 0, bitmap)
                end
                local moves = {}
                box.OnMouseMove = function(sender, x, y) moves[#moves + 1] = x .. "," .. y end
                form.show()
                local function surface()
                  for _, f in ipairs(__manifoldFormSnapshot()) do
                    for _, control in ipairs(f.controls) do
                      if control.kind == "paintbox" then return control end
                    end
                  end
                end
                local entry = surface()
                if not entry or entry.w ~= 200 or entry.h ~= 100 or not entry.mouse then return "entry" end
                if painted ~= 1 then return "painted " .. painted end
                local count, draws = __manifoldCanvasCount(entry.canvas)
                if count ~= 1 or #draws ~= 1 then return "paint box list " .. count end
                local inner = __manifoldCanvasCount(draws[1])
                if inner ~= 4 then return "bitmap list " .. inner end
                c.fillRect(0, 0, 200, 100)
                if __manifoldCanvasCount(draws[1]) ~= 1 then return "frame reset " .. __manifoldCanvasCount(draws[1]) end
                surface()
                if painted ~= 1 then return "painted without a repaint" end
                box.repaint()
                surface()
                if painted ~= 2 then return "repaint " .. painted end
                __manifoldFormFire(entry.id, "mousemove", 12, 34)
                if moves[1] ~= "12,34" then return "mouse move " .. tostring(moves[1]) end
                form.destroy()
                bitmap.destroy()
                return "ok")LUA");
        }

        void ScriptSettings(Engine& engine)
        {
            const std::filesystem::path path = Paths::ScriptSettingsFile();
            CHECK_MSG(Paths::DataFolder() != Paths::ProgramFolder() && path.parent_path().parent_path() == Paths::DataFolder(),
                "the tests would write the real " + WideToUtf8(path.wstring()));
            LuaCheck(engine, "getSettings", R"LUA(
                local settings = getSettings("Manifold Tests\\Compat")
                if settings.Value["missing"] ~= "" then return "missing" end
                settings.Value["Scope"] = "process"
                settings.Value.Lines = "a\nb"
                local again = getSettings("manifold tests\\compat")
                if again.Value["scope"] ~= "process" then return "read " .. tostring(again.Value["scope"]) end
                if again.Value.Lines ~= "a\nb" then return "lines" end
                return "ok")LUA");
        }

        void Commands(Engine& engine)
        {
            LuaCheck(engine, "register command", R"LUA(
                registerAutoAssemblerCommand("CompatAlloc", function(parameters, syntaxcheck)
                    return "alloc(" .. parameters .. ",$10)"
                end)
                return "ok")LUA");
            const Asm::AaResult result = engine.AutoAssemble("CompatAlloc(block)\nblock:\n  nop\n", true);
            CHECK_MSG(result.Ok(), result.Error.Text);
            CHECK(Text::IsAaMacro("compatalloc"));
            LuaCheck(engine, "unregister command", R"LUA(
                unregisterAutoAssemblerCommand("CompatAlloc")
                return "ok")LUA");
            CHECK(!Text::IsAaMacro("compatalloc"));
            const Asm::AaResult missing = engine.AutoAssemble("CompatAlloc(block)\n", true);
            CHECK(!missing.Ok());
        }
    }

    namespace
    {
        void OutputBuffer(Engine& engine)
        {
            Lua::LuaEngine& lua = engine.Lua();
            lua.ClearOutput();
            CHECK(lua.Run("for i = 1, 20000 do print('entry ' .. i .. '\\nsecond line\\nthird line') end", "output").Ok());
            CHECK_EQ(lua.Console().Count(), static_cast<std::size_t>(20000));
            CHECK_EQ(lua.Console().Dropped(), static_cast<std::uint64_t>(0));
            std::string first;
            std::string last;
            lua.Console().Visit(0, 1, [&](std::size_t, const Lua::ConsoleEntry& entry) { first = entry.Text; });
            lua.Console().Visit(lua.Console().Count() - 1, lua.Console().Count(), [&](std::size_t, const Lua::ConsoleEntry& entry) { last = entry.Text; });
            CHECK_EQ(first, std::string("entry 1\nsecond line\nthird line"));
            CHECK_EQ(last, std::string("entry 20000\nsecond line\nthird line"));
            CHECK(lua.Run("for i = 1, 90000 do print('more ' .. i) end", "overflow").Ok());
            CHECK_EQ(lua.Console().Count(), static_cast<std::size_t>(100000));
            CHECK_EQ(lua.Console().Dropped(), static_cast<std::uint64_t>(10000));
            lua.Console().Visit(2, 3, [&](std::size_t, const Lua::ConsoleEntry& entry) { first = entry.Text; });
            CHECK_EQ(first, std::string("entry 10003\nsecond line\nthird line"));
            lua.ClearOutput();
            CHECK_EQ(lua.Console().Count(), static_cast<std::size_t>(0));
            CHECK_EQ(lua.Console().Dropped(), static_cast<std::uint64_t>(0));
        }

        bool IsMethodName(std::string_view name)
        {
            for (const char* method : Lua::CheatEngineMethodNames())
            {
                if (name == method)
                    return true;
            }
            return false;
        }

        std::size_t Warnings(Engine& engine, const std::string& text)
        {
            std::size_t count = 0;
            for (const Lua::ConsoleEntry& entry : engine.Lua().Console().Entries())
            {
                if (entry.Level == LogLevel::Warning && entry.Text.find(text) != std::string::npos)
                    ++count;
            }
            return count;
        }

        void CheatEngineCoverage(Engine& engine)
        {
            lua_State* state = engine.Lua().State();
            std::set<std::string> documented;
            std::string missing;
            for (const Lua::DocEntry& entry : Lua::DocEntries())
            {
                const std::string name = entry.Name;
                if (entry.Kind != Lua::DocKind::Function || entry.Owner[0] != '\0' || name.find_first_of("[]. ") != std::string::npos || IsMethodName(name))
                    continue;
                if (!documented.insert(name).second)
                    continue;
                if (lua_getglobal(state, name.c_str()) != LUA_TFUNCTION)
                    missing += (missing.empty() ? "" : ", ") + name;
                lua_pop(state, 1);
            }
            CHECK_MSG(missing.empty(), "documented Cheat Engine functions that are nil: " + missing);
            CHECK(documented.size() > 450);

            std::set<std::string> seen;
            for (const Lua::CompatGap& gap : Lua::CompatGaps())
            {
                const std::string name = gap.Name;
                CHECK_MSG(seen.insert(name).second, "listed twice: " + name);
                CHECK_MSG(documented.count(name) == 1, "not a documented Cheat Engine function: " + name);
                CHECK_MSG(gap.Reason && gap.Reason->Title && gap.Reason->Text, "no reason for " + name);
                lua_pushglobaltable(state);
                lua_pushstring(state, gap.Name);
                const int raw = lua_rawget(state, -2);
                lua_pop(state, 2);
                if (gap.Kind == Lua::GapKind::Unavailable)
                    CHECK_MSG(raw == LUA_TNIL, name + " is listed as not available but is a real global now: remove it from the gap table");
                else
                    CHECK_MSG(raw == LUA_TFUNCTION, name + " is listed as having no effect but is not defined");
                const Lua::DocPtr record = engine.Lua().Docs().Find(name);
                CHECK_MSG(record && record->Support == (gap.Kind == Lua::GapKind::Unavailable ? Lua::DocSupport::Missing : Lua::DocSupport::NoEffect), "documentation does not mark " + name);
            }
            const Lua::DocPtr implemented = engine.Lua().Docs().Find("setMousePos");
            CHECK(implemented && implemented->Support == Lua::DocSupport::Full);
            for (const char* method : Lua::CheatEngineMethodNames())
                CHECK_MSG(documented.count(method) == 0, std::string("method name filtered wrongly: ") + method);

            const std::size_t before = Warnings(engine, "dbk_initialize is not available");
            LuaCheck(engine, "unavailable functions", R"LUA(
                if rawget(_G, "dbk_initialize") ~= nil then return "stub stored as a global" end
                if dbk_initialize() ~= false or Dbk_initialize() ~= false then return "dbk_initialize result" end
                if dbk_getCR3() ~= nil then return "nil result" end
                if select("#", dbk_writeMSR(1, 2)) ~= 0 then return "no result" end
                local id = registerAddressLookupCallback(function() end)
                if math.type(id) ~= "integer" then return "register id" end
                unregisterAddressLookupCallback(id)
                if type(getHandleList()) ~= "table" then return "empty table result" end
                if debug.getinfo(dbk_initialize).what ~= "C" then return "stub is not a C function" end
                if not rawequal(dbk_initialize, dbk_initialize) then return "stub not cached" end
                if noSuchCheatEngineFunction ~= nil then return "unknown names resolve" end
                local kind, reason = __manifoldCompatGap("compile")
                if kind ~= "unavailable" or not reason:find("compiler") then return "gap info" end
                return "ok")LUA");
            CHECK_EQ(Warnings(engine, "dbk_initialize is not available") - before, std::size_t(1));
            CHECK_EQ(Warnings(engine, "unregisterAddressLookupCallback"), std::size_t(0));
            CHECK_EQ(Warnings(engine, "registerAddressLookupCallback is not available"), std::size_t(1));

            LuaCheck(engine, "functions without effect", R"LUA(
                if waitForExports() ~= true or waitforsymbols(true) ~= true then return "wait functions" end
                setProgressState(tbpsNormal)
                hideAllCEWindows()
                unhideMainCEwindow()
                if debug_isStepping() ~= false then return "stepping" end
                local form = getSettingsForm()
                if form ~= getSettingsForm() or form.ClassName ~= "TForm" then return "settings form" end
                local _ = form.SomeCheckBox.Checked
                if getFreezeTimer().Interval <= 0 or getUpdateTimer().Interval <= 0 then return "timers" end
                local owner = createForm(false)
                if createCalendar(owner).ClassName ~= "TCalendar" or createDiagram(owner).Parent ~= owner then return "placeholders" end
                createColorBox(owner)
                createVirtualStringTree(owner)
                createRegion()
                owner.destroy()
                return "ok")LUA");

            LuaCheck(engine, "cheat engine system functions", R"LUA(
                if signExtend(0xFF, 7) ~= -1 or signExtend(0x7F, 7) ~= 0x7F or signExtend(0x8000, 15) ~= -0x8000 then return "signExtend" end
                local one = extendedToByteTable(1.0)
                if #one ~= 10 or one[8] ~= 0x80 or one[9] ~= 0xFF or one[10] ~= 0x3F then return "extendedToByteTable 1.0" end
                for _, value in ipairs({ 0.0, -1234.5, 3.25e-12, 1e300, 0.1 }) do
                  if byteTableToExtended(extendedToByteTable(value)) ~= value then return "extended round trip " .. value end
                end
                if utf8ToAnsi("abc") ~= "abc" or ansiToUtf8("abc") ~= "abc" or ansiToUtf8(utf8ToAnsi("Gr\u{00FC}\u{00DF}e")) ~= "Gr\u{00FC}\u{00DF}e" then return "ansi" end
                if invertColor(0) ~= 0xFFFFFF or invertColor(0x00FF00) ~= 0xFF00FF then return "invertColor" end
                if getOperatingSystem() ~= 0 or not targetIsX86() or targetIsArm() or targetIsAndroid() then return "platform" end
                if getPointerSize() ~= 8 or getOpenedProcessHandle() ~= 0 then return "no process" end
                local raw, version = getCheatEngineFileVersion()
                if version.major ~= 7 or version.minor ~= 5 or raw >> 48 ~= 7 then return "file version" end
                if cpuid(0).EAX < 1 or cpuid(0).eax ~= cpuid(0).EAX then return "cpuid" end
                if getCPUCount() < 1 then return "cpu count" end
                if getSystemMetrics(0) ~= getScreenWidth() then return "system metrics" end
                if getUserRegistryEnvironmentVariable("ManifoldEngineNoSuchVariable") ~= nil then return "environment" end
                if isConnectedToCEServer() ~= false or speedhack_getSpeed() ~= 1 or debug_canBreak() ~= false or debug_getCurrentDebuggerInterface() ~= nil then return "fixed answers" end
                if debug_getMaxLastBranchRecord() ~= -1 then return "branch records" end
                if readShortInteger(0x10000) ~= nil or getRTTIClassName(0x10000) ~= nil then return "reads without process" end
                if translateID("id", "text") ~= "text" or translateID("id") ~= "id" then return "translateID" end

                local path = getTempFolder() .. "manifold-compat-" .. getCheatEngineProcessID() .. ".txt"
                local file = io.open(path, "wb")
                file:write("x")
                file:close()
                if not fileExists(path) then return "fileExists" end
                if deleteFile(path) ~= true or fileExists(path) or deleteFile(path) ~= false then return "deleteFile" end

                local ref = createRef("a", nil, 3)
                local a, b, c = getRef(ref)
                if a ~= "a" or b ~= nil or c ~= 3 then return "refs" end
                destroyRef(ref)
                if getRef(ref) ~= nil then return "destroyRef" end
                setGlobalVariable("ManifoldCompatGlobal", 5)
                if getGlobalVariable("ManifoldCompatGlobal") ~= 5 or ManifoldCompatGlobal ~= 5 then return "global variables" end
                ManifoldCompatGlobal = nil

                if getNextAllocNumber("alloc(newmem,2048)\nalloc(newmem2,$1000)") ~= 3 or getNextAllocNumber("") ~= 0 then return "alloc number" end
                local script = createStringlist()
                script.Text = "ALLOC(newmem5,8)"
                if getNextAllocNumber(script) ~= 6 then return "alloc number from strings" end

                if convertKeyComboToString(VK_CONTROL, VK_F1) ~= "Ctrl+F1" or convertKeyComboToString({ VK_SHIFT, VK_F2 }) ~= "Shift+F2" then return "key combo" end
                if textToShortCut("Ctrl+Shift+F5") ~= (0x4000 | 0x2000 | 0x74) or textToShortCut("alt+a") ~= (0x8000 | 0x41) then return "textToShortCut" end
                if shortCutToText(0x4000 | 0x41) ~= "Ctrl+A" or shortCutToText(textToShortCut("Shift+Del")) ~= "Shift+Del" then return "shortCutToText" end

                local nop = assemble("nop")
                if type(nop) ~= "table" or #nop ~= 1 or nop[1] ~= 0x90 then return "assemble nop" end
                if #assemble("mov eax,1") ~= 5 or assemble("not an instruction") ~= nil then return "assemble" end
                setAssemblerMode(0)
                local push = assemble("push ebp")
                setAssemblerMode(1)
                if #push ~= 1 or push[1] ~= 0x55 then return "32-bit assembler mode" end

                local source = allocateSharedMemoryLocal("ManifoldCompatShared" .. getCheatEngineProcessID(), 64)
                if not source then return "shared memory" end
                writeBytesLocal(source, 1, 2, 3, 4)
                local copy = copyMemory(source, 4, nil, 3)
                local bytes = readBytesLocal(copy, 4, true)
                if bytes[4] ~= 4 or compareMemory(source, copy, 4, 2) ~= true then return "copyMemory" end
                writeBytesLocal(copy + 2, 9)
                local same, index = compareMemory(source, copy, 4, 2)
                if same ~= false or index ~= 2 then return "compareMemory" end
                if copyMemory(source, 0x7FFFFFFF0000, nil, 3) ~= nil then return "copyMemory accepted more than 1 GB" end
                if compareMemory(source, source, 0x7FFFFFFFFFFF, 2) ~= nil then return "compareMemory past the mapping" end
                if compareMemory(source, copy, 0, 2) ~= true then return "compareMemory of nothing" end
                local block = executeCodeLocalEx("kernel32.LocalAlloc", 0x40, 0x300000)
                if not block or block == 0 then return "LocalAlloc for compareMemory" end
                if compareMemory(block, block + 0x180000, 0x180000, 2) ~= true then return "compareMemory over several blocks" end
                writeBytesLocal(block + 0x180000 + 0x123456, 7)
                local equal, where = compareMemory(block, block + 0x180000, 0x180000, 2)
                executeCodeLocalEx("kernel32.LocalFree", block)
                if equal ~= false or where ~= 0x123456 then return "compareMemory difference in a later block: " .. tostring(where) end

                setComment(0x1000, "comment")
                setHeader(0x1000, "header")
                if getComment(0x1000) ~= "comment" or getHeader(0x1000) ~= "header" then return "comments" end
                setComment(0x1000, "")
                setHeader(0x1000, "")
                if getComment(0x1000) ~= "" then return "clear comment" end

                if errorOnLookupFailure(false) ~= true or getAddress("no.such.symbol+1") ~= 0 then return "lookup without errors" end
                if errorOnLookupFailure(true) ~= false or pcall(getAddress, "no.such.symbol+1") then return "lookup errors" end
                local _, lookupError = pcall(getAddress, "no.such.symbol+1")
                if lookupError ~= "Failure determining what no.such.symbol+1 means" then return "lookup error text: " .. tostring(lookupError) end
                if getAddressSafe("no.such.symbol") ~= nil then return "getAddressSafe" end

                registerSymbol("ManifoldCompatSymbol", 0x1234)
                local found = false
                for _, symbol in ipairs(enumRegisteredSymbols()) do
                  found = found or (symbol.symbolname == "ManifoldCompatSymbol" and symbol.address == 0x1234)
                end
                local info = getSymbolInfo("ManifoldCompatSymbol")
                unregisterSymbol("ManifoldCompatSymbol")
                if not found or not info or info.address == nil or info.address ~= 0x1234 or info.searchkey ~= "ManifoldCompatSymbol" then return "symbols" end

                if #getThreadlist() ~= 0 then return "thread list without process" end
                if type(getWindowlist()) ~= "table" then return "window list" end
                local processes = createStringlist()
                getProcesslist(processes)
                if processes.Count < 1 or not processes[0]:match("^%x%x%x%x%x%x%x%x%-") then return "process list strings" end
                local output, code = runCommand("cmd.exe", { "/c", "echo", "manifold" })
                if code ~= 0 or not tostring(output):find("manifold") then return "runCommand" end
                local _, failed = runCommand("cmd.exe", { "/c", "exit", "7" })
                if failed ~= 7 then return "runCommand exit code " .. tostring(failed) end
                local started = os.clock()
                runCommand("cmd.exe", { "/c", "start", "/b", "ping", "-n", "6", "127.0.0.1" })
                if os.clock() - started > 3 then return "runCommand waited for a program its command left behind" end
                return "ok")LUA");

            LuaCheck(engine, "cheat engine objects", R"LUA(
                local section = createCriticalSection()
                section.enter()
                if not section.tryEnter() then return "reentrant critical section" end
                section.leave()
                section:leave()
                local event = createEvent(false, false)
                if event.waitFor(0) ~= wrTimeout then return "unsignalled event" end
                event.setEvent()
                if event.waitFor(0) ~= wrSignaled or event.waitFor(0) ~= wrTimeout then return "auto reset event" end
                local manual = createEvent(true, true)
                if manual.waitFor(0) ~= wrSignaled or manual.waitFor(0) ~= wrSignaled then return "manual reset event" end
                local semaphore = createSemaphore(1)
                semaphore.acquire()
                semaphore.release()
                local sync = createMultiReadExclusiveWriteSynchronizer()
                sync.beginRead()
                sync.endRead()
                if sync.beginWrite() ~= true then return "beginWrite" end
                sync.endWrite()
                local disassembler = createDisassembler()
                if type(disassembler.disassemble) ~= "function" or getVisibleDisassembler() ~= getVisibleDisassembler() then return "disassembler" end
                if type(disassembler.getLastDisassembleData()) ~= "table" then return "last disassemble data" end
                local list = createClass("TStringList")
                if list.ClassName ~= "TStringList" then return "createClass" end
                local form = createForm(false)
                local button = createComponentClass("TButton", form)
                if button.ClassName ~= "TButton" or button.Owner ~= form or button.Parent ~= form then return "createComponentClass" end
                form.destroy()
                if createClass("TNoSuchClass") ~= nil then return "unknown class" end
                local properties = getPropertyList("TLabel")
                if properties.Count < 5 or properties.IndexOf("caption") < 0 then return "property list" end
                local attach = getAutoAttachList()
                if attach ~= getAutoAttachList() then return "auto attach list" end
                attach.add("manifold-no-such-process.exe")
                attach.clear()

                local ran, args = false, nil
                local thread = createThreadSuspended(function(self, a, b) ran = true args = (a or 0) + (b or 0) end, 2, 3)
                local started = getTickCount()
                repeat processMessages() until getTickCount() - started > 60
                if ran then return "suspended thread ran before resume" end
                thread.resume()
                started = getTickCount()
                repeat processMessages() until ran or getTickCount() - started > 3000
                if not ran or args ~= 5 then return "suspended thread after resume" end
                local fresh = false
                ManifoldCompatFlag = nil
                createThreadNewState("ManifoldCompatFlag = 7")
                started = getTickCount()
                repeat processMessages() until ManifoldCompatFlag or getTickCount() - started > 3000
                if ManifoldCompatFlag ~= 7 then return "new state thread" end
                ManifoldCompatFlag = nil
                local event2 = createEvent(false, false)
                local waited
                createThread(function() waited = event2.waitFor(2000) end)
                createTimer(30, function() event2.setEvent() end)
                started = getTickCount()
                repeat processMessages() until waited ~= nil or getTickCount() - started > 3000
                if waited ~= wrSignaled then return "thread waits for an event: " .. tostring(waited) end
                return "ok")LUA");

            std::filesystem::path at = std::filesystem::current_path();
            for (int i = 0; i < 8 && !std::filesystem::exists(at / "Source" / "Lua" / "LuaCompatGaps.cpp"); ++i)
                at = at.parent_path();
            const std::filesystem::path docs = at / "Docs" / "CE-COMPAT.md";
            if (std::filesystem::exists(docs))
            {
                std::ifstream file(docs, std::ios::binary);
                std::stringstream content;
                content << file.rdbuf();
                std::string written = content.str();
                written.erase(std::remove(written.begin(), written.end(), '\r'), written.end());
                CHECK_MSG(written == Lua::CompatGapsMarkdown(), "Docs/CE-COMPAT.md is out of date: run the tests with --ce-compat-markdown");
            }
            else
                Skip("Docs/CE-COMPAT.md not found above " + std::filesystem::current_path().string());
        }

        void WaitingLoops(Engine& engine)
        {
            Lua::LuaEngine& lua = engine.Lua();
            std::string result;
            const Status pumped = lua.RunWithResult(
                "local done = false\n"
                "local t = createTimer(nil, false)\n"
                "t.Interval = 1\n"
                "t.OnTimer = function(sender) done = true sender.destroy() end\n"
                "t.Enabled = true\n"
                "local started = getTickCount()\n"
                "repeat processMessages() until done or getTickCount() - started > 3000\n"
                "local viaApplication = false\n"
                "local u = createTimer(nil, false)\n"
                "u.Interval = 1\n"
                "u.OnTimer = function(sender) viaApplication = true sender.destroy() end\n"
                "u.Enabled = true\n"
                "started = getTickCount()\n"
                "repeat getApplication().processMessages() until viaApplication or getTickCount() - started > 3000\n"
                "started = getTickCount()\n"
                "sleep(60)\n"
                "return tostring(done) .. ' ' .. tostring(viaApplication) .. ' ' .. tostring(getTickCount() - started >= 45)",
                "waiting", result);
            CHECK_MSG(pumped.Ok(), pumped.Text);
            CHECK_EQ(result, std::string("true true true"));
        }

        void ShellLaunch(Engine& engine)
        {
            LuaCheck(engine, "shellExecute outside a task", R"LUA(
                if shellExecute("cmd.exe", "/c exit 0", "", 0) ~= true then return "not started" end
                return "ok")LUA");
            engine.SetAsync(true);
            bool finished = false;
            Status result;
            std::string output;
            const int task = engine.Lua().StartTask("local started = getTickCount() local ok = shellExecute('cmd.exe', '/c exit 0', '', 0) return tostring(ok)", "shell task",
                [&](const Status& status, const std::string& value)
                {
                    result = status;
                    output = value;
                    finished = true;
                });
            CHECK(task > 0);
            double longest = 0.0;
            const double started = engine.Now();
            while (!finished && engine.Now() - started < 10.0)
            {
                const double before = engine.Now();
                engine.Tick();
                longest = std::max(longest, engine.Now() - before);
            }
            engine.SetAsync(false);
            CHECK_MSG(finished && result.Ok(), result.Text);
            CHECK_EQ(output, std::string("true"));
            CHECK_MSG(longest < 0.1, "one frame took " + std::to_string(longest) + " s while shellExecute ran");
        }

        bool HasCompletion(const std::vector<Lua::LuaCompletion>& list, const std::string& name, const std::string& signature = {})
        {
            return std::any_of(list.begin(), list.end(), [&](const Lua::LuaCompletion& item) { return item.Name == name && (signature.empty() || item.Signature == signature); });
        }

        void Assist(Engine& engine)
        {
            Lua::LuaEngine& lua = engine.Lua();
            CHECK(HasCompletion(lua.Complete("", "readInt", false), "readInteger", "(address)"));
            const auto capital = lua.Complete("", "AutoAss", false);
            CHECK(HasCompletion(capital, "AutoAssemble") && !HasCompletion(capital, "autoAssemble"));
            const auto lower = lua.Complete("", "autoAss", false);
            CHECK(HasCompletion(lower, "autoAssemble") && !HasCompletion(lower, "AutoAssemble"));
            CHECK(HasCompletion(lua.Complete("", "whi", false), "while"));
            CHECK(lua.Complete("", "__manifold", false).empty());
            CHECK(HasCompletion(lua.Complete("string", "for", false), "format", "(format, ...)"));
            CHECK(lua.Run("AssistProbe = { Count = 3, Nested = { Deep = true }, Run = function(self, first, second) end }", "assist").Ok());
            CHECK(HasCompletion(lua.Complete("AssistProbe", "", false), "Count"));
            CHECK(HasCompletion(lua.Complete("AssistProbe", "R", false), "Run", "(self, first, second)"));
            CHECK(HasCompletion(lua.Complete("AssistProbe", "", true), "Run", "(first, second)"));
            CHECK(!HasCompletion(lua.Complete("AssistProbe", "", true), "Count"));
            CHECK(HasCompletion(lua.Complete("AssistProbe.Nested", "", false), "Deep"));
            CHECK(HasCompletion(lua.Complete("AddressList", "getMemoryRecordBy", true), "getMemoryRecordByDescription"));
            CHECK(HasCompletion(lua.Complete("MainForm", "Capt", false), "Caption"));
            CHECK_EQ(lua.CallSignatures("messageDialog", false).size(), static_cast<std::size_t>(3));
            const auto run = lua.CallSignatures("AssistProbe.Run", true);
            CHECK(run.size() == 1 && run.front() == "Run(first, second)");
            const auto format = lua.CallSignatures("string.format", false);
            CHECK(format.size() == 1 && format.front() == "format(format, ...)");
            CHECK(lua.CallSignatures("NoSuchThing.Run", false).empty());
            CHECK(!Lua::LuaEngine::DocumentedSignatures("readInteger").empty());

            const auto create = lua.Describe("manifold.ui.window.create", false);
            CHECK(create && !create->Signatures.empty() && create->Signatures.front().Returns == "window");
            if (create && !create->Signatures.empty())
            {
                const std::string window = lua.ResolveDocType(create->Signatures.front().Returns, create->Owner.empty() ? create->Path : create->Owner);
                CHECK_EQ(window, "manifold.ui.window.Window");
                CHECK(HasCompletion(lua.CompleteClass(window, "", false), "add") && HasCompletion(lua.CompleteClass(window, "sh", false), "show"));
                const auto add = lua.ClassMember(window, "add");
                CHECK(add && add->Callable() && !add->Signatures.empty());
                if (add && !add->Signatures.empty())
                    CHECK_EQ(lua.ResolveDocType(add->Signatures.front().Returns, add->Owner), "manifold.ui.window.Widget");
                CHECK(!lua.ClassMember(window, "noSuchMember"));
            }
            CHECK(lua.ResolveDocType("string", "manifold.ui.window").empty());
            CHECK(lua.ResolveDocType("boolean?", "manifold.ui.window").empty());
            CHECK(lua.ResolveDocType("", "").empty());
        }

        void CeHabits(Engine& engine)
        {
            LuaCheck(engine, "capital aliases", R"LUA(
                local function native(f) return debug.getinfo(f).what == "C" end
                if AutoAssemble ~= autoAssemble or RegisterSymbol ~= registerSymbol or GetAddressSafe ~= getAddressSafe then return "same function" end
                if not native(AutoAssemble) or not native(RegisterAutoAssemblerCommand) then return "native" end
                if ShowMessage ~= showMessage or GetMainForm ~= getMainForm or CreatePanel ~= createPanel then return "compat functions" end
                if Pairs ~= nil or Type ~= nil or Tostring ~= nil then return "standard library aliased" end
                local ok = pcall(debug.getinfo, nil)
                if ok then return "getinfo(nil) must still fail" end
                return "ok")LUA");
            LuaCheck(engine, "custom type object", R"LUA(
                local ct = registerCustomTypeLua("CompatSized", 0, function(...) return "x" end, function(text, address) return { 0 } end)
                ct.scriptUsesString = true
                if not ct.scriptUsesString or ct.byteSize ~= 0 then return "flags or zero size" end
                local object = readQwordLocal(tostring(ct):match "0%x*")
                if not object or object == 0 then return "object pointer" end
                writeIntegerLocal(object + 0x54, 16)
                if ct.byteSize ~= 16 or getCustomType("CompatSized").byteSize ~= 16 then return "size through the object: " .. tostring(ct.byteSize) end
                local again = registerCustomTypeLua("CompatSized", 4, function(...) return "y" end, function(text, address) return { 0 } end)
                if readQwordLocal(tostring(again):match "0%x*") ~= object then return "object kept on re-register" end
                if ct.byteSize ~= 4 then return "size after re-register" end
                if pcall(function() ct.unknownProperty = 1 end) then return "unknown property accepted" end
                return "ok")LUA");
            LuaCheck(engine, "window and process helpers", R"LUA(
                if type(getCheatEngineProcessID()) ~= "number" or getCheatEngineProcessID() == 0 then return "own pid" end
                if findWindow("Manifold.NoSuchWindowClass") ~= 0 then return "findWindow" end
                if type(getForegroundWindow()) ~= "number" then return "foreground" end
                if getWindowCaption(0) ~= "" or getWindowProcessID(0) ~= 0 or getWindow(0, GW_OWNER) ~= 0 then return "null window" end
                if detachIfPossible() ~= false then return "detach without debugger" end
                local captured
                local original = print
                print = function(text) captured = text end
                printf("%d-%s", 5, "x")
                print = original
                if captured ~= "5-x" then return "printf gave " .. tostring(captured) end
                if type(MainForm.OnProcessOpened) ~= "function" then return "OnProcessOpened default" end
                return "ok")LUA");
            LuaCheck(engine, "local calls by name", R"LUA(
                if executeCodeLocalEx("kernel32.GetCurrentProcessId") ~= getCheatEngineProcessID() then return "module.export" end
                if executeCodeLocalEx("kernel32!GetCurrentProcessId") ~= getCheatEngineProcessID() then return "module!export" end
                if executeCodeLocalEx("kernel32.MultiByteToWideChar", 65001, 0, "Hallo", -1, 0, 0) ~= 6 then return "string argument" end
                if executeCodeLocalEx("kernel32.MultiByteToWideChar", 65001, 0, "", -1, 0, 0) ~= 1 then return "empty string is a pointer" end
                local buffer = executeCodeLocalEx("kernel32.LocalAlloc", 0, 16)
                if not buffer or buffer == 0 then return "LocalAlloc" end
                if executeCodeLocalEx("kernel32.LocalFree", buffer) ~= 0 then return "LocalFree" end
                if pcall(executeCodeLocalEx, "kernel32.NoSuchFunction") then return "unknown export accepted" end
                if getProcessIDFromProcessName("Manifold-Engine.Tests") == nil then return "process name prefix" end
                return "ok")LUA");
        }
    }

    void OutsideTraces(Engine& engine)
    {
        const std::optional<LogEntry> last = RuntimeLog::Last();
        const std::uint64_t mark = last ? last->Serial : 0;
        LuaCheck(engine, "outside traces", R"LUA(
            runCommand("cmd.exe", { "/c", "exit", "0" })
            os.execute("exit 0")
            local pipe = io.popen("echo traced")
            if not pipe then return "io.popen" end
            local text = pipe:read("a")
            pipe:close()
            if not tostring(text):find("traced") then return "io.popen output" end
            if os.execute() == nil then return "os.execute without a command" end
            if shellExecute("cmd.exe", "/c exit 0", "", 0) ~= true then return "shellExecute" end
            return "ok")LUA");
        const std::vector<LogEntry> entries = RuntimeLog::Entries();
        const auto traced = [&](std::string_view start)
            {
                return std::count_if(entries.begin(), entries.end(), [&](const LogEntry& entry)
                    {
                        return entry.Serial > mark && entry.Level == LogLevel::Warning && entry.Area == "Script" && entry.Message.rfind(start, 0) == 0 &&
                               entry.Message.find("(outside traces:") != std::string::npos;
                    });
            };
        CHECK_EQ(traced("runCommand: cmd.exe /c exit 0"), 1);
        CHECK_EQ(traced("os.execute: exit 0"), 1);
        CHECK_EQ(traced("os.execute"), 1);
        CHECK_EQ(traced("io.popen: echo traced"), 1);
        CHECK_EQ(traced("shellExecute: cmd.exe /c exit 0"), 1);
    }

    void StreamTables(Engine& engine)
    {
        const std::vector<std::string> recent = engine.Options().RecentTables;
        const std::string path = engine.Table().FilePath;
        LuaCheck(engine, "merging a table from a stream", R"LUA(
            local stream = createStringStream('<CheatTable><CheatEntries><CheatEntry><ID>9001</ID><Description>"From a stream"</Description><VariableType>4 Bytes</VariableType><Address>1000</Address></CheatEntry></CheatEntries></CheatTable>')
            if not __manifoldLoadTable(stream, true) then return "merge" end
            if not getAddressList().getMemoryRecordByDescription("From a stream") then return "record" end
            return "ok")LUA");
        CHECK(engine.Options().RecentTables == recent);
        CHECK_EQ(engine.Table().FilePath, path);
        LuaCheck(engine, "loading a table from a stream", R"LUA(
            local stream = createStringStream('<CheatTable><CheatEntries><CheatEntry><ID>9002</ID><Description>"Only this"</Description><VariableType>4 Bytes</VariableType><Address>1000</Address></CheatEntry></CheatEntries></CheatTable>')
            if not __manifoldLoadTable(stream, false) then return "load" end
            if getAddressList().Count ~= 1 then return "count " .. tostring(getAddressList().Count) end
            return "ok")LUA");
        CHECK(engine.Options().RecentTables == recent);
        CHECK(engine.Table().FilePath.empty());
        engine.NewTable();

        LuaCheck(engine, "loadTable says at once what it cannot load and keeps a stream's content", R"LUA(
            local loaded, why = loadTable([[Z:\no\such\folder\table.CT]])
            if loaded ~= nil or type(why) ~= "string" then return "a missing file gave " .. tostring(loaded) end
            local stream = createStringStream('<CheatTable><CheatEntries><CheatEntry><ID>9003</ID><Description>"Loaded later"</Description><VariableType>4 Bytes</VariableType><Address>1000</Address></CheatEntry></CheatEntries></CheatTable>')
            if loadTable(stream) ~= true then return "deferred" end
            pcall(function() stream.destroy() end)
            if getAddressList().Count ~= 0 then return "loaded too early" end
            return "ok")LUA");
        for (int i = 0; i < 200 && engine.Table().Count() == 0; ++i)
        {
            engine.Tick();
            ::Sleep(5);
        }
        CHECK(engine.Table().FindByDescription("Loaded later") != nullptr);
        CHECK(engine.Options().RecentTables == recent);
        CHECK(engine.Table().FilePath.empty());
        engine.NewTable();
    }

    // A script that loads a library and the start of the crash watch read the module list again on their own thread, here all the time for a second.
    void ModulesReadAgain()
    {
        Settings settings;
        Engine engine(settings);
        CHECK(engine.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok());
        std::atomic<bool> stop = false;
        std::thread other([&, process = engine.Process()]
            {
                while (!stop)
                    process->RefreshModules();
            });
        LuaCheck(engine, "enumModules while another thread reads the list again", R"LUA(
            local stop = getTickCount() + 1000
            while getTickCount() < stop do
                local modules = enumModules()
                if #modules == 0 or modules[1].Name == "" then return "module 1 of " .. #modules end
            end
            return "ok")LUA");
        stop = true;
        other.join();
        engine.CloseProcess();
    }

    // What a memscan cannot do is an error that names the argument, or a warning where the right address is found all the same.
    // What scripts only pass along is neither.
    void MemScanUnsupported()
    {
        alignas(16) static volatile float values[16] = {};
        for (int i = 0; i < 4; ++i)
            values[i] = 1000.0f;
        Settings settings;
        Engine engine(settings);
        CHECK(engine.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok());
        const std::string setup = "local at = " + std::to_string(reinterpret_cast<std::uintptr_t>(&values[0])) + R"LUA(
            local function first(kind, value, align, digits)
                local scan = createMemScan()
                scan.firstScan(soExactValue, kind, rtRounded, value, "", at, at + 64, "", align, digits, false, false, false, true)
                scan.waitTillDone()
                return scan
            end
            local function refused(name, argument, call, ...)
                local ok, problem = pcall(call, ...)
                if ok then return name .. " is accepted" end
                if not tostring(problem):find(argument, 1, true) then return name .. " raised " .. tostring(problem) end
            end
        )LUA";
        LuaCheck(engine, "a binary first scan", setup + "return refused('vtBinary', 'vartype', first, vtBinary, '101', fsmNotAligned, '1') or 'ok'");
        const auto warnings = []
            {
                const std::vector<LogEntry> entries = RuntimeLog::Entries();
                return std::count_if(entries.begin(), entries.end(), [](const LogEntry& entry) { return entry.Level == LogLevel::Warning && entry.Message.find("fsmLastDigits") != std::string::npos; });
            };
        const auto before = warnings();
        LuaCheck(engine, "a first scan for the last digits of the address", setup + R"LUA(
            writeFloat(at + 4, 777)
            local ok, once = pcall(first, vtSingle, "777", fsmLastDigits, "4")
            writeFloat(at + 4, 1000)
            if not ok then return "it raised " .. tostring(once) end
            local list = once.FoundList
            if list.Count ~= 1 or getAddress(list.Address[0]) ~= at + 4 then return "a value that is there once: found " .. list.Count end
            return "ok")LUA");
        const auto asked = warnings();
        CHECK_MSG(asked == before + 1, "warnings in the log about the digits that a scan with fsmLastDigits ignores: " + std::to_string(asked - before));
        LuaCheck(engine, "a next scan by percentage", setup + R"LUA(
            for _, compare in ipairs({ { "soIncreasedValueBy", soIncreasedValueBy }, { "soDecreasedValueBy", soDecreasedValueBy }, { "soValueBetween", soValueBetween } }) do
                local name, option = compare[1], compare[2]
                local scan = first(vtSingle, "1000", fsmAligned, "4")
                local wrong = refused(name .. " with ispercentagescan", "ispercentagescan", scan.nextScan, option, rtRounded, "10", "20", false, false, false, true, true)
                if wrong then return wrong end
                if scan.FoundList.Count ~= 4 then return name .. " left " .. scan.FoundList.Count .. " results" end
            end
            return "ok")LUA");
        LuaCheck(engine, "what scripts pass along to firstScan", setup + R"LUA(
            local passed = { { fsmNotAligned, "1" }, { fsmNotAligned, "" }, { fsmNotAligned, "4" }, { fsmNotAligned, nil }, { 0, 0 }, { fsmAligned, "1" }, { fsmAligned, "4" }, { nil, nil }, { fsmLastDigits, "" }, { fsmLastDigits, nil } }
            for i = 1, 10 do
                local ok, scan = pcall(first, vtSingle, "1000", passed[i][1], passed[i][2])
                if not ok then return "case " .. i .. " raised " .. tostring(scan) end
                if scan.FoundList.Count ~= 4 then return "case " .. i .. " found " .. scan.FoundList.Count end
            end
            return "ok")LUA");
        CHECK_MSG(warnings() == asked, "a warning about digits that no script asked for");
        LuaCheck(engine, "what scripts pass along to nextScan", setup + R"LUA(
            local function after(what, option, value, ...)
                writeFloat(at, 1000)
                local scan = first(vtSingle, "1000", fsmAligned, "4")
                writeFloat(at, 1010)
                local ok, problem = pcall(scan.nextScan, option, rtRounded, value, "", false, false, false, true, ...)
                if not ok then return what .. " raised " .. tostring(problem) end
                scan.waitTillDone()
                if scan.FoundList.Count ~= 1 then return what .. " found " .. scan.FoundList.Count end
            end
            return after("no percentage", soIncreasedValueBy, "10") or after("nil", soIncreasedValueBy, "10", nil) or after("false", soIncreasedValueBy, "10", false)
                or after("0", soIncreasedValueBy, "10", 0) or after("an empty text", soIncreasedValueBy, "10", "") or after("true for an exact value", soExactValue, "1010", true)
                or after("true for a changed value", soChanged, "", true) or "ok")LUA");
        engine.CloseProcess();
    }

    int RunCompatTests()
    {
        const int before = Totals().Failures;
        Settings settings;
        Engine engine(settings);
        engine.Lua().Run("__manifoldHeadless = true", "headless");
        OutputBuffer(engine);
        WaitingLoops(engine);
        ShellLaunch(engine);
        CeHabits(engine);
        Assist(engine);
        Extensions(engine);
        Records(engine);
        RegisterNumbers(engine);
        ClearingHandlers();
        StrictGlobals();
        StrictBreakpoint();
        StrictInternet();
        MemScanUnsupported();
        Streams(engine);
        HugeNumbers(engine);
        Forms(engine);
        CustomTypes(engine);
        StructureCallbacks(engine);
        LaterCallbacks(engine);
        LaterCallbacksRemoved(engine);
        TimerArguments();
        TimerEnabled();
        CallbackLimit(engine);
        DialogTime(engine);
        VisibleRefresh(engine);
        SymbolIndex(engine);
        ExportNames();
        ExportNamesMatchDbghelp();
        SymbolCallbacks(engine);
        Commands(engine);
        WithoutProcess(engine);
        SettingsRoundTrip();
        ScriptMenus(engine);
        ScriptForms(engine);
        BrokenFormAlone(engine);
        StringListEdits(engine);
        StringListObjectsMove(engine);
        StringListsAssigned(engine);
        BrokenFormTakesThePrint(engine);
        SubItemsAssigned(engine);
        ScriptLayout(engine);
        PaintBoxCanvas(engine);
        ScriptSettings(engine);
        CheatEngineCoverage(engine);
        OutsideTraces(engine);
        StreamTables(engine);
        ModulesReadAgain();
        return Totals().Failures - before;
    }
}

namespace Manifold::Tests
{
    MANIFOLD_SUITE("compat", "Compatibility", 80, [](const SuiteContext&) { return RunCompatTests(); });

    MANIFOLD_MODE("--ce-compat-markdown", [](const std::vector<std::string>&)
        {
            std::fputs(Lua::CompatGapsMarkdown().c_str(), stdout);
            return 0;
        });
}
