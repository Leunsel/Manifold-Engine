local native = ...

local SOURCE = debug.getinfo(1, "S").source
-- ∑ Restarted at 1 for the first release (it had counted to 33 during development).
local API_VERSION = 4
local EMPTY = setmetatable({}, { __newindex = function() error("read-only", 2) end })
local RUNTIME_CODE = "ME-7002"

local LEVELS = { "debug", "info", "success", "warning", "error" }
local RANK = {}
for index, name in ipairs(LEVELS) do
  RANK[name] = index
end

local MEMORY_TYPES = { "i8", "u8", "i16", "u16", "i32", "u32", "i64", "u64", "float", "double", "pointer", "bytes", "raw", "string" }
local SIMPLE_READS = { i8 = true, u8 = true, i16 = true, u16 = true, i32 = true, u32 = true, i64 = true, u64 = true, float = true, double = true, pointer = true, string = true }
local INTEGER_RANGES = {
  i8 = { -0x80, 0x7F },
  u8 = { 0, 0xFF },
  i16 = { -0x8000, 0x7FFF },
  u16 = { 0, 0xFFFF },
  i32 = { -0x80000000, 0x7FFFFFFF },
  u32 = { 0, 0xFFFFFFFF },
}
local MAX_BYTES = 0x1000000
local MAX_STRING = 0x100000

local ErrorMeta = { __name = "manifold.error" }

local function errorText(object)
  local text = tostring(rawget(object, "message")) .. " (" .. tostring(rawget(object, "code")) .. ")"
  local where = rawget(object, "where")
  if type(where) == "string" and where ~= "" then
    text = where .. ": " .. text
  end
  return text
end
ErrorMeta.__tostring = errorText

local function isError(value)
  return type(value) == "table" and getmetatable(value) == ErrorMeta
end

local function callerFrame()
  for level = 2, 64 do
    local info = debug.getinfo(level, "Sln")
    if not info then
      return nil
    end
    if info.source ~= SOURCE and info.what ~= "C" then
      return info
    end
  end
  return nil
end

local function chunkName(info)
  local source = info.source or ""
  local first = source:sub(1, 1)
  if first == "@" then
    return source:match("([^\\/]+)$") or source:sub(2)
  end
  if first == "=" then
    return source:sub(2)
  end
  return info.short_src
end

local function whereOf(info)
  if not info then
    return ""
  end
  if info.currentline and info.currentline > 0 then
    return chunkName(info) .. ":" .. info.currentline
  end
  return chunkName(info)
end

local function makeError(code, message, where, traceback)
  return setmetatable({
    code = code,
    message = message,
    where = where or whereOf(callerFrame()),
    traceback = traceback,
  }, ErrorMeta)
end

local function result(value, code, message)
  if value == nil and code ~= nil then
    return nil, makeError(code, message)
  end
  return value
end

local function misuse(text)
  local code, message = native.fail("LuaApiMisuse", text)
  error(makeError(code, message), 0)
end

local function isInteger(value)
  return math.type(value) == "integer" or (math.type(value) == "float" and math.tointeger(value) ~= nil)
end

local CHECKS = {
  any = function() return true end,
  string = function(value) return type(value) == "string" end,
  number = function(value) return type(value) == "number" end,
  integer = isInteger,
  boolean = function(value) return type(value) == "boolean" end,
  table = function(value) return type(value) == "table" end,
  ["function"] = function(value) return type(value) == "function" end,
  address = function(value) return type(value) == "string" or isInteger(value) end,
  choice = function(value) return isInteger(value) or type(value) == "table" end,
}

local NOUNS = {
  any = "a value",
  string = "a string",
  number = "a number",
  integer = "an integer",
  boolean = "a boolean",
  table = "a table",
  ["function"] = "a function",
  address = "an address (an integer or an address expression)",
  choice = "an item number (a list of them for a combo with multi = true)",
}

local function kindOf(value)
  if value == nil then
    return "nil"
  end
  if isError(value) then
    return "an error object"
  end
  if math.type(value) == "float" then
    return "the number " .. tostring(value)
  end
  return type(value)
end

local function distance(left, right)
  if left == right then
    return 0
  end
  local previous = {}
  for j = 0, #right do
    previous[j] = j
  end
  for i = 1, #left do
    local current = { [0] = i }
    local a = left:byte(i)
    for j = 1, #right do
      local cost = a == right:byte(j) and 0 or 1
      current[j] = math.min(previous[j] + 1, current[j - 1] + 1, previous[j - 1] + cost)
    end
    previous = current
  end
  return previous[#right]
end

local function suggestion(members, key)
  if type(key) ~= "string" then
    return nil
  end
  local wanted = key:lower()
  local best, bestScore
  for name in pairs(members) do
    if type(name) == "string" then
      local candidate = name:lower()
      local score = distance(wanted, candidate)
      if candidate:sub(1, #wanted) == wanted or wanted:sub(1, #candidate) == candidate then
        score = math.min(score, 1)
      end
      if not bestScore or score < bestScore or (score == bestScore and name < best) then
        best, bestScore = name, score
      end
    end
  end
  if best and bestScore <= math.max(2, #key // 3) then
    return best
  end
  return nil
end

local function sortedNames(members)
  local names = {}
  for name in pairs(members) do
    if type(name) == "string" then
      names[#names + 1] = name
    end
  end
  table.sort(names)
  return names
end

local function strict(path)
  local members = setmetatable({}, {
    __index = function(owned, key)
      local text = path .. "." .. tostring(key) .. " does not exist"
      local near = suggestion(owned, key)
      if near then
        text = text .. " (did you mean " .. path .. "." .. near .. "?)"
      else
        text = text .. " (" .. path .. " has " .. table.concat(sortedNames(owned), ", ") .. ")"
      end
      misuse(text)
    end,
  })
  local proxy = setmetatable({}, {
    __index = members,
    __newindex = function(_, key)
      misuse(path .. " is read-only, so " .. path .. "." .. tostring(key) .. " cannot be set")
    end,
    __pairs = function()
      return next, members, nil
    end,
    __tostring = function()
      return path
    end,
    __metatable = false,
  })
  return proxy, members
end

local function prepare(params)
  local prepared = {}
  for index, param in ipairs(params) do
    local types = {}
    for part in param.type:gmatch("[^|]+") do
      types[#types + 1] = part
    end
    local nouns = {}
    for _, kind in ipairs(types) do
      nouns[#nouns + 1] = NOUNS[kind]
    end
    local entry = {
      name = param.name,
      types = types,
      noun = table.concat(nouns, " or "),
      optional = param.optional,
      oneOf = param.oneOf,
      keys = param.keys,
    }
    if param.oneOf then
      entry.oneOfSet = {}
      for _, value in ipairs(param.oneOf) do
        entry.oneOfSet[value] = true
      end
    end
    if param.keys then
      entry.keyList = table.concat(sortedNames(param.keys), ", ")
    end
    prepared[index] = entry
  end
  return prepared
end

local function paramText(params, varargs)
  local names = {}
  for _, param in ipairs(params) do
    names[#names + 1] = param.name .. (param.optional and "?" or "")
  end
  if varargs then
    names[#names + 1] = "..."
  end
  return table.concat(names, ", ")
end

local function checkValue(path, index, param, value)
  local matched = false
  for _, kind in ipairs(param.types) do
    if CHECKS[kind](value) then
      matched = true
      break
    end
  end
  if not matched then
    misuse(("%s: argument %d (%s) must be %s, got %s"):format(path, index, param.name, param.noun, kindOf(value)))
  end
  if param.oneOfSet and not param.oneOfSet[value] then
    local quoted = {}
    for _, choice in ipairs(param.oneOf) do
      quoted[#quoted + 1] = '"' .. choice .. '"'
    end
    misuse(("%s: argument %d (%s) must be one of %s, got %q"):format(path, index, param.name, table.concat(quoted, ", "), tostring(value)))
  end
  if param.keys then
    for key, option in pairs(value) do
      local kind = type(key) == "string" and param.keys[key]
      if not kind then
        misuse(("%s: %s.%s is not an option (known options: %s)"):format(path, param.name, tostring(key), param.keyList))
      end
      if not CHECKS[kind](option) then
        misuse(("%s: %s.%s must be %s, got %s"):format(path, param.name, key, NOUNS[kind], kindOf(option)))
      end
    end
  end
end

local function guard(path, owner, params, varargs, body)
  local count = #params
  return function(...)
    local given = select("#", ...)
    if given > 0 and rawequal((...), owner) then
      misuse(path .. " is called with a dot, not a colon: " .. path .. "(" .. paramText(params, varargs) .. ")")
    end
    if not varargs and given > count then
      misuse(("%s takes %d argument%s, got %d"):format(path, count, count == 1 and "" or "s", given))
    end
    for index = 1, count do
      local param = params[index]
      local value = (select(index, ...))
      if value == nil then
        if not param.optional then
          misuse(("%s: argument %d (%s) is missing"):format(path, index, param.name))
        end
      else
        checkValue(path, index, param, value)
      end
    end
    return body(...)
  end
end

local entries = {}
local areas = {}
local manifold, rootMembers = strict("manifold")

native.docDefine(nil, "manifold", { kind = "table" })

local function area(name, summary)
  local proxy, members = strict("manifold." .. name)
  local section = { path = "manifold." .. name, name = name, proxy = proxy, members = members }
  areas[#areas + 1] = section
  rawset(rootMembers, name, proxy)
  native.docDefine(nil, section.path, { kind = "table", doc = summary })
  return section
end

local function bind(owner, path, members, name, spec, body, docPath)
  local params = prepare(spec.params or {})
  local wrapper = guard(path, owner, params, spec.varargs, body)
  rawset(members, name, wrapper)
  if docPath then
    native.docBind(wrapper, docPath)
  else
    native.docDefine(wrapper, path, spec)
  end
  return wrapper, params
end

local function define(section, name, spec, body)
  local path = section.path .. "." .. name
  bind(section.proxy, path, section.members, name, spec, body)
  entries[path:sub(#"manifold." + 1)] = true
end

local function constant(name, value, doc, shown)
  rawset(rootMembers, name, value)
  native.docDefine(nil, "manifold." .. name, { kind = "constant", value = shown or tostring(value), doc = doc })
  entries[name] = true
end

local function quote(text)
  return '"' .. (text:gsub('[\\"\n\r\t\0]', { ["\\"] = "\\\\", ['"'] = '\\"', ["\n"] = "\\n", ["\r"] = "\\r", ["\t"] = "\\t", ["\0"] = "\\0" })) .. '"'
end

local function keyText(key, render)
  if type(key) == "string" and key:match("^[%a_][%w_]*$") then
    return key
  end
  return "[" .. render(key) .. "]"
end

local function keyOrder(a, b)
  local ta, tb = type(a), type(b)
  if ta ~= tb then
    return ta < tb
  end
  if ta == "number" or ta == "string" then
    return a < b
  end
  return tostring(a) < tostring(b)
end

local MAX_ITEMS = 50

local function inspect(value, options)
  local maxDepth = options and options.depth or 3
  local hex = options and options.hex or false
  local seen = {}
  local function render(item, depth)
    local kind = type(item)
    if kind == "string" then
      return quote(item)
    end
    if kind == "number" then
      if hex and math.type(item) == "integer" then
        return ("0x%X"):format(item)
      end
      return tostring(item)
    end
    if kind == "nil" or kind == "boolean" then
      return tostring(item)
    end
    if kind == "function" then
      return "<function>"
    end
    if kind ~= "table" then
      return tostring(item)
    end
    local meta = getmetatable(item)
    if isError(item) or meta == false or (type(meta) == "table" and meta.__tostring) then
      return tostring(item)
    end
    if seen[item] then
      return "<cycle>"
    end
    if depth >= maxDepth then
      return "{...}"
    end
    seen[item] = true
    local parts = {}
    local length = rawlen(item)
    local skipped = 0
    for index = 1, length do
      if #parts >= MAX_ITEMS then
        skipped = skipped + 1
      else
        parts[#parts + 1] = render(rawget(item, index), depth + 1)
      end
    end
    local keys = {}
    for key in next, item do
      if not (math.type(key) == "integer" and key >= 1 and key <= length) then
        keys[#keys + 1] = key
      end
    end
    table.sort(keys, keyOrder)
    for _, key in ipairs(keys) do
      if #parts >= MAX_ITEMS then
        skipped = skipped + 1
      else
        parts[#parts + 1] = keyText(key, function(k) return render(k, depth + 1) end) .. " = " .. render(rawget(item, key), depth + 1)
      end
    end
    if skipped > 0 then
      parts[#parts + 1] = "... +" .. skipped
    end
    seen[item] = nil
    return "{" .. table.concat(parts, ", ") .. "}"
  end
  return render(value, 0)
end

local currentLevel = "info"

local function emit(level, channel, message, fields)
  if RANK[level] < RANK[currentLevel] then
    return
  end
  local text, traceback, code, where
  if isError(message) then
    text = tostring(rawget(message, "message"))
    traceback = rawget(message, "traceback")
    code = rawget(message, "code")
    where = rawget(message, "where")
  elseif type(message) == "string" then
    text = message
  else
    text = inspect(message)
  end
  local info = callerFrame()
  native.logRecord(RANK[level] - 1, text, channel or "", fields ~= nil and inspect(fields) or "", type(fields) == "table" and fields or nil,
    type(traceback) == "string" and traceback or "", code ~= nil and tostring(code) or "", type(where) == "string" and where or "",
    info and chunkName(info) or "", info and info.name or "", info and info.currentline or 0)
end

local LEVEL_DOCS = {
  debug = "Writes a debug line: details that only matter while working on a script. Hidden unless the level is `debug`.",
  info = "Writes an info line.",
  success = "Writes a success line, in the accent colour.",
  warning = "Writes a warning line, in the warning colour. It also goes to the program log.",
  error = "Writes an error line, in the error colour. It also goes to the program log. An error object as `message` adds its traceback.",
}

local MESSAGE_PARAMS = {
  { name = "message", type = "any" },
  { name = "fields", type = "table", optional = true },
}

local channels = {}

local function channelObject(name)
  local existing = channels[name]
  if existing then
    return existing
  end
  local prefix = ("channel(%q)"):format(name)
  local proxy, members = strict(prefix)
  for _, level in ipairs(LEVELS) do
    bind(proxy, prefix .. "." .. level, members, level, {
      params = MESSAGE_PARAMS,
    }, function(message, fields)
      emit(level, name, message, fields)
    end, "manifold.log.Channel." .. level)
  end
  bind(proxy, prefix .. ".channel", members, "channel", {
    params = { { name = "name", type = "string" } },
  }, function(sub)
    return channelObject(name .. "/" .. sub)
  end, "manifold.log.Channel.channel")
  rawset(members, "name", name)
  channels[name] = proxy
  return proxy
end

local log = area("log", "Coloured, levelled lines in the Lua engine output. Each line shows the time, the level and the channel; `fields` are appended as `{key = value}`. Warnings and errors also go to the program log (Log window and the log file in `logs\\`), with the script line that wrote them.")

for _, level in ipairs(LEVELS) do
  define(log, level, {
    params = MESSAGE_PARAMS,
    returns = "nothing",
    doc = LEVEL_DOCS[level],
  }, function(message, fields)
    emit(level, nil, message, fields)
  end)
end

define(log, "channel", {
  params = { { name = "name", type = "string" } },
  returns = "channel",
  doc = "A channel: an object with the same five level functions that tags every line with `[name]`. The same name gives the same object.",
}, function(name)
  if name == "" then
    misuse("manifold.log.channel: argument 1 (name) must not be empty")
  end
  return channelObject(name)
end)

define(log, "setLevel", {
  params = { { name = "level", type = "string", oneOf = LEVELS } },
  returns = "nothing",
  doc = "Drops lines below `level` for every script until the program closes. The default is `\"info\"`.",
}, function(level)
  currentLevel = level
end)

define(log, "getLevel", {
  returns = "level name",
  doc = "The current level.",
}, function()
  return currentLevel
end)

define(log, "inspect", {
  params = {
    { name = "value", type = "any", optional = true },
    { name = "options", type = "table", optional = true, keys = { depth = "integer", hex = "boolean" } },
  },
  returns = "string",
  doc = "One line of text for any value, the way log lines show `fields`: sorted keys, cycles marked, 50 items per table. `options.depth` (default 3) limits nesting; `options.hex` writes integers in hex.",
}, function(value, options)
  if options and options.depth and options.depth < 1 then
    misuse("manifold.log.inspect: options.depth must be 1 or more")
  end
  return inspect(value, options)
end)

native.docDefine(nil, "manifold.log.Channel", {
  kind = "class",
  title = "Channel objects",
  doc = "`manifold.log.channel(name)` returns an object that follows the same rules: dot calls only, read-only, unknown names raise.",
})
for _, level in ipairs(LEVELS) do
  native.docDefine(nil, "manifold.log.Channel." .. level, {
    params = MESSAGE_PARAMS,
    returns = "nothing",
    doc = "Like `manifold.log." .. level .. "`, tagged with `[name]`.",
  })
end
native.docDefine(nil, "manifold.log.Channel.channel", {
  params = { { name = "name", type = "string" } },
  returns = "channel",
  doc = "A sub-channel named `parent/name`.",
})
native.docDefine(nil, "manifold.log.Channel.name", { kind = "field", type = "string", doc = "The channel's name." })

local output = area("output", "The Lua engine window and its output. With *Show on print* on (the default), every printed or logged line opens the window when it is closed. Set in the window's View menu, it is saved with the settings; a script can change it for the running session only.")

define(output, "show", {
  returns = "nothing",
  doc = "Opens the Lua engine window.",
}, function()
  native.showOutput()
end)

define(output, "clear", {
  returns = "nothing",
  doc = "Clears the output.",
}, function()
  native.clearOutput()
end)

define(output, "getShowOnPrint", {
  returns = "boolean",
  doc = "Whether printing opens the Lua engine window.",
}, function()
  return native.showOnPrint()
end)

define(output, "setShowOnPrint", {
  params = { { name = "enabled", type = "boolean" } },
  returns = "nothing",
  doc = "Turns *Show on print* on or off until the program closes. The saved setting stays as the user set it.",
}, function(enabled)
  native.setShowOnPrint(enabled)
end)

local process = area("process", "The opened process. Without one, every function that needs it returns `nil` and an `ME-1005` error.")

define(process, "isOpen", {
  returns = "boolean",
  doc = "Whether a process is open and still running.",
}, function()
  return native.processIsOpen()
end)

define(process, "info", {
  returns = "`{ id, name, path, is64Bit }`, or nil, error",
  doc = "The opened process.",
}, function()
  return result(native.processInfo())
end)

define(process, "open", {
  params = { { name = "target", type = "string|integer" } },
  returns = "`{ id, name, path, is64Bit }`, or nil, error",
  doc = "Opens a process by id or by executable name (`\"game.exe\"`, or the start of the name).",
}, function(target)
  return result(native.processOpen(target))
end)

define(process, "name", {
  returns = "string, or nil, error",
  doc = "The file name of the process's executable module, such as `\"game.exe\"`: the same name the Cheat Engine global `process` holds, read when it is asked for. Addresses name that module's base as `mainmodule` or, as in Cheat Engine, `$process`, so `\"mainmodule+1A2B30\"` works in memory records, pointers, Auto Assembler scripts and here.",
}, function()
  return result(native.processName())
end)

define(process, "find", {
  params = { { name = "name", type = "string", optional = true } },
  returns = "list of `{ id, name, path, windowTitle, is64Bit }`",
  doc = "Running processes whose executable name contains `name` (any case); all of them without `name`.",
}, function(name)
  return native.processFind(name)
end)

define(process, "mainModule", {
  returns = "`{ name, base, size, path }`, or nil, error",
  doc = "The process's executable module. Its base is what `mainmodule` and `$process` stand for in addresses.",
}, function()
  return result(native.mainModule())
end)

define(process, "module", {
  params = { { name = "name", type = "string" } },
  returns = "`{ name, base, size, path }`, or nil, error",
  doc = "A loaded module by file name, any case. `ME-1016` when it is not loaded.",
}, function(name)
  return result(native.module(name))
end)

define(process, "moduleAt", {
  params = { { name = "address", type = "address" } },
  returns = "`{ name, base, size, path }`, or nil, error",
  doc = "The module that contains the address. `ME-1017` for addresses outside every module: the heap, stacks and code the game allocated itself.",
}, function(address)
  return result(native.moduleAt(address))
end)

define(process, "modules", {
  returns = "list of `{ name, base, size, path }`, or nil, error",
  doc = "All loaded modules.",
}, function()
  return result(native.modules())
end)

define(process, "address", {
  params = { { name = "expression", type = "address" } },
  returns = "integer, or nil, error",
  doc = "Resolves an address expression such as `\"game.exe+10\"` or `\"[[base]+8]+4\"`. The error says which part failed.",
}, function(expression)
  return result(native.address(expression))
end)

define(process, "describe", {
  params = { { name = "address", type = "address" } },
  returns = "string, or nil, error",
  doc = "The address as `module.export+offset`, `module+offset` or hex.",
}, function(address)
  return result(native.describe(address))
end)

local memory = area("memory", "Typed reads and writes in the opened process. Types: `i8` `u8` `i16` `u16` `i32` `u32` `i64` `u64` (integers; `u64` above 2^63 comes back negative, as Lua integers are signed), `float`, `double`, `pointer` (8 or 4 bytes by the process), `bytes` (a list of byte values), `raw` (the bytes as one Lua string, made for `string.unpack`) and `string` (UTF-8 in Lua, UTF-16 in memory with `wide`). A write checks that the value fits the type before it touches memory. Reads of the plain types and of `raw` take a fast path, so they suit loops over many objects.")

local function readOptions(kind, options)
  options = options or EMPTY
  if kind == "bytes" or kind == "raw" then
    if options.count == nil then
      misuse(("manifold.memory.read: type %q needs options.count"):format(kind))
    end
    if options.count < 1 or options.count > MAX_BYTES then
      misuse("manifold.memory.read: options.count must be 1 to " .. MAX_BYTES)
    end
  elseif options.count ~= nil then
    misuse("manifold.memory.read: options.count is for types \"bytes\" and \"raw\"")
  end
  if kind == "string" then
    if options.length ~= nil and (options.length < 1 or options.length > MAX_STRING) then
      misuse("manifold.memory.read: options.length must be 1 to " .. MAX_STRING)
    end
  elseif options.length ~= nil or options.wide ~= nil then
    misuse("manifold.memory.read: options.length and options.wide are for type \"string\"")
  end
  return options
end

define(memory, "read", {
  params = {
    { name = "address", type = "address" },
    { name = "type", type = "string", oneOf = MEMORY_TYPES },
    { name = "options", type = "table", optional = true, keys = { count = "integer", length = "integer", wide = "boolean" } },
  },
  returns = "value, or nil, error",
  doc = "Reads one value. `bytes` and `raw` need `options.count`; `string` reads up to `options.length` characters (default 256) and stops at the first zero.",
}, function(address, kind, options)
  options = readOptions(kind, options)
  return result(native.read(address, kind, options.count or 0, options.length or 256, options.wide or false))
end)

do
  local slow = rawget(memory.members, "read")
  local nativeRead = native.read
  local function fast(address, kind, options, extra)
    if extra == nil and math.type(address) == "integer" then
      if options == nil and SIMPLE_READS[kind] then
        local value, code, message = nativeRead(address, kind, 0, 256, false)
        if value == nil and code ~= nil then
          return nil, makeError(code, message)
        end
        return value
      end
      if kind == "raw" and type(options) == "table" and next(options, next(options)) == nil then
        local count = rawget(options, "count")
        if math.type(count) == "integer" and count >= 1 and count <= MAX_BYTES then
          local value, code, message = nativeRead(address, "raw", count, 0, false)
          if value == nil and code ~= nil then
            return nil, makeError(code, message)
          end
          return value
        end
      end
    end
    if extra == nil then
      return slow(address, kind, options)
    end
    return slow(address, kind, options, extra)
  end
  rawset(memory.members, "read", fast)
  native.docBind(fast, "manifold.memory.read")
end

local function checkWrite(kind, value, options)
  options = options or EMPTY
  local range = INTEGER_RANGES[kind]
  if range then
    if not isInteger(value) then
      misuse(("manifold.memory.write: argument 3 (value) must be an integer for %s, got %s"):format(kind, kindOf(value)))
    end
    if value < range[1] or value > range[2] then
      misuse(("manifold.memory.write: %s does not fit %s (%d to %d)"):format(tostring(value), kind, range[1], range[2]))
    end
  elseif kind == "i64" or kind == "u64" or kind == "pointer" then
    if not isInteger(value) then
      misuse(("manifold.memory.write: argument 3 (value) must be an integer for %s, got %s"):format(kind, kindOf(value)))
    end
    if kind == "pointer" and native.is64Bit() == false and (value < 0 or value > 0xFFFFFFFF) then
      misuse("manifold.memory.write: " .. tostring(value) .. " does not fit a pointer of a 32-bit process")
    end
  elseif kind == "float" or kind == "double" then
    if type(value) ~= "number" then
      misuse(("manifold.memory.write: argument 3 (value) must be a number for %s, got %s"):format(kind, kindOf(value)))
    end
  elseif kind == "bytes" then
    if type(value) == "table" then
      local count = rawlen(value)
      if count > MAX_BYTES then
        misuse("manifold.memory.write: more than " .. MAX_BYTES .. " bytes")
      end
      for index = 1, count do
        local byte = rawget(value, index)
        if not isInteger(byte) or byte < 0 or byte > 255 then
          misuse(("manifold.memory.write: byte %d is %s, not 0 to 255"):format(index, kindOf(byte) == "number" and tostring(byte) or kindOf(byte)))
        end
      end
    elseif type(value) ~= "string" then
      misuse("manifold.memory.write: argument 3 (value) must be a list of byte values or a string for bytes, got " .. kindOf(value))
    end
  elseif kind == "raw" then
    if type(value) ~= "string" then
      misuse("manifold.memory.write: argument 3 (value) must be a string for raw, got " .. kindOf(value))
    end
  elseif kind == "string" then
    if type(value) ~= "string" then
      misuse("manifold.memory.write: argument 3 (value) must be a string for string, got " .. kindOf(value))
    end
  end
  if kind ~= "string" and (options.wide ~= nil or options.terminate ~= nil) then
    misuse("manifold.memory.write: options.wide and options.terminate are for type \"string\"")
  end
  return options
end

define(memory, "write", {
  params = {
    { name = "address", type = "address" },
    { name = "type", type = "string", oneOf = MEMORY_TYPES },
    { name = "value", type = "any" },
    { name = "options", type = "table", optional = true, keys = { wide = "boolean", terminate = "boolean" } },
  },
  returns = "true, or nil, error",
  doc = "Writes one value. A `string` ends with a zero unless `options.terminate` is false.",
}, function(address, kind, value, options)
  options = checkWrite(kind, value, options)
  return result(native.writeMemory(address, kind, value, options.wide or false, options.terminate ~= false))
end)

define(memory, "scan", {
  params = {
    { name = "pattern", type = "string" },
    { name = "options", type = "table", optional = true, keys = { module = "string", executable = "boolean", writable = "boolean", alignment = "integer", limit = "integer" } },
  },
  returns = "list of integers, or nil, error",
  doc = "Finds a byte pattern such as `\"48 8B 05 ?? ?? ?? ??\"` (`??` is any byte) in the whole process, or only in `options.module`. `options.executable` and `options.writable` set to true keep only such memory, set to false only memory without it, and left out take both. `options.alignment` keeps addresses divisible by it; `options.limit` (1 to 1000000, default 100000) stops after that many hits. The list is in address order, so with a limit it holds the lowest hits. No hit is an empty list, not an error.",
}, function(pattern, options)
  options = options or EMPTY
  if options.alignment ~= nil and options.alignment < 1 then
    misuse("manifold.memory.scan: options.alignment must be 1 or more")
  end
  if options.limit ~= nil and (options.limit < 1 or options.limit > 1000000) then
    misuse("manifold.memory.scan: options.limit must be 1 to 1000000")
  end
  return result(native.scan(pattern, options.module, options.executable, options.writable, options.alignment or 0, options.limit or 100000))
end)

define(memory, "resolveStatic", {
  params = {
    { name = "address", type = "address" },
    { name = "options", type = "table", optional = true, keys = { kind = "string", encoding = "string", pointer = "boolean", offset = "integer", length = "integer" } },
  },
  returns = "`{ address, pointer, instruction, length, text, kind, encoding, indexed, fieldOffset, fieldSize, fieldValue, operandSize, notes }`, or nil, error",
  doc = "The fixed address the instruction at `address` names, decoded for the opened process (32-bit code in a 32-bit game): a memory operand (`mov rax,[rip+x]`, `lea rcx,[rip+x]`, `mov eax,[x]`, `call [rip+x]`), the target of a relative `call`, `jmp` or `jcc`, or a number that is an address (`mov rax,x`, `push x`). Without options a memory operand comes first, then a branch target, and a number only when it points into a module. `options.kind` is `\"auto\"`, `\"memory\"`, `\"branch\"` or `\"immediate\"`; `encoding` `\"relative\"` or `\"absolute\"` insists on one; `offset` and `length` (byte offset of the number in the instruction, instruction length) pick and check a field like the older table-file command. `address` is the static, `pointer` the pointer stored there (nil when unreadable; with `options.pointer` that is `ME-2025`). Errors: `ME-2019` nothing decodes, `ME-2020` no fixed address (no operand, `[rax+8]`, `fs:`/`gs:`), `ME-2021` several, `ME-2022` options that do not fit, `ME-2023` the address is not mapped, `ME-2024` the place is hooked (a `jmp` out of every module). Auto Assembler scripts have the same as `resolvestatic(name, address)`.",
}, function(address, options)
  options = options or EMPTY
  for _, key in ipairs({ "kind", "encoding" }) do
    local allowed = key == "kind" and { auto = true, memory = true, branch = true, immediate = true } or { auto = true, relative = true, absolute = true }
    if options[key] ~= nil and not allowed[options[key]] then
      misuse("manifold.memory.resolveStatic: options." .. key .. " \"" .. tostring(options[key]) .. "\" is not one of the allowed words")
    end
  end
  if options.offset ~= nil and (options.offset < 0 or options.offset > 14) then
    misuse("manifold.memory.resolveStatic: options.offset must be 0 to 14")
  end
  if options.length ~= nil and (options.length < 1 or options.length > 15) then
    misuse("manifold.memory.resolveStatic: options.length must be 1 to 15")
  end
  return result(native.resolveStatic(address, options))
end)

define(memory, "isReadable", {
  params = { { name = "address", type = "address" } },
  returns = "boolean",
  doc = "Whether the page at the address can be read. False without a process or for an address that does not resolve.",
}, function(address)
  return native.isReadable(address)
end)

-- ∑ manifold.record lives in its own function: Manifold.lua's main chunk is
-- close to Lua's limit of 200 locals, and these locals end with it.
do
  local function recordArea()
    local record = area("record", "The memory records of the open cheat table: the address list. A record is found by its id or its description and comes back as a record object; scripts and groups are switched on and off, value records also read and write their value as the address list does (its type, hex display and drop-down list apply). A record object stays bound to its record: when the record is deleted or the table is replaced (new, opened, restored), its functions return `nil` and an `ME-6009` error.")
    local RECORD_DOC = "manifold.record.Record."
    local cache = setmetatable({}, { __mode = "v" })
    local identities = setmetatable({}, { __mode = "k" })
    local KINDS = { value = true, script = true, group = true }

    native.docDefine(nil, "manifold.record.Record", {
      kind = "class",
      title = "Record objects",
      doc = "`find`, `all`, `selected` and `create` return record objects: dot calls only, read-only, unknown names raise. Two objects of the same record are the same object.",
    })
    local METHODS = {
      info = { returns = "table", doc = "What the record is: `{ id, description, kind, active, children, hotkeys, parent, comment }`, `kind` being `value`, `script` or `group`; a value record adds `type` (`byte`, `2bytes`, `4bytes`, `8bytes`, `float`, `double`, `string`, `bytes`, `binary`, `pointer` or its custom type's name), `address` (the expression as written), `offsets` (how many pointer offsets), `resolved` (the address it points to now, when it resolves) and `hex`." },
      getDescription = { returns = "string", doc = "The record's description, as the address list shows it." },
      setDescription = { params = { { name = "description", type = "string" } }, returns = "boolean", doc = "Changes the record's description." },
      getValue = { returns = "value", doc = "Reads the record's value: a number for the number types (an integer for the integer types, also when the address list shows it as hex or as a drop-down entry), otherwise the text as the address list shows it (a string, bytes). The text as the address list shows it comes second, and third the description of the drop-down entry the value matches, when the record has a drop-down list. `nil` and an error when the address does not resolve or cannot be read; `ME-6010` for scripts and groups." },
      setValue = { params = { { name = "value", type = "number|string" } }, returns = "boolean", doc = "Writes the record's value, as typing it into the address list does: a number, or a text in the record's own form (hex digits for a hex record, a drop-down entry's value or description, a string). A frozen record keeps the new value. `nil` and an error when it cannot be written." },
      isActive = { returns = "boolean", doc = "Whether the record is switched on: an enabled script, a frozen value, an active group." },
      setActive = { params = { { name = "active", type = "boolean" } }, returns = "boolean", doc = "Switches the record on or off, as its box in the address list does: a script runs its `[ENABLE]` or `[DISABLE]` part, a value freezes or thaws, a group follows its options for its children. `true` once the record is in that state. Inside a script's coroutine with asynchronous activation on, it waits for the activation without blocking the program. Asked from inside the record's own switch (from its script or one of its handlers), the new switch runs after the current one and counts as done. `nil` and an error when the record did not end in that state: the script's error, the reason when `onMemRecPreExecute` or the record's `OnActivate` or `OnDeactivate` handler refuses the switch, `ME-6009` when Lua of the switch deleted the record." },
      toggle = { returns = "boolean", doc = "Switches the record to the other state and returns the new one; `nil` and an error when that fails, as for `setActive`." },
      getAddress = { returns = "integer", doc = "The address the record's value is at now (pointers followed). `nil` and an error when it does not resolve; `ME-6010` for scripts and groups." },
      children = { returns = "table", doc = "The records directly below this one, in the address list's order." },
      parent = { returns = "record", doc = "The record this one is below, or nil at the top level." },
      find = { params = { { name = "record", type = "string|table" } }, returns = "record", doc = "A record below this one: by its description at any depth (`script.find(\"Multiplier:\")`), or by a path that starts at this record's children (`script.find({ \"Type:\", \"Multiplier:\" })`). Tables repeat names below every script, so this finds a script's own child however often the name occurs elsewhere. Exactly one record must match: `nil` and `ME-6011` with the count when several do, `ME-6008` when none does." },
      path = { returns = "table", doc = "The descriptions from the top level down to this record, its own last: the path `manifold.record.find` takes. It stays the same when the record's id changes, as long as the groups above it keep their names." },
      remove = { returns = "boolean", doc = "Deletes the record and the records below it from the table. Every record of it that is on is switched off first, the deepest first, so scripts take out their hooks and allocations; each removed record's `OnDestroy` handler runs. `nil` and an error, the record staying in the table, while a record of it is being switched, when one of its scripts fails to switch off or stays on, or when Lua of a switch turned one of its scripts on again; `ME-6009` when that Lua deleted it or replaced the table." },
    }
    for _, name in ipairs({ "info", "getDescription", "setDescription", "getValue", "setValue", "isActive", "setActive", "toggle", "getAddress", "children", "parent", "find", "path", "remove" }) do
      native.docDefine(nil, RECORD_DOC .. name, METHODS[name])
    end
    native.docDefine(nil, RECORD_DOC .. "id", { kind = "field", type = "integer", doc = "The record's id, the number Cheat Engine tables store with it." })

    local recordObject
    local function failure(value, code, message)
      if value == nil then
        return result(nil, code, message)
      end
      return value
    end

    recordObject = function(id)
      local identity = native.recordIdentity()
      local key = identity .. ":" .. id
      if cache[key] then
        return cache[key]
      end
      local prefix = ("record(%d)"):format(id)
      local proxy, members = strict(prefix)
      local function method(name, body)
        bind(proxy, prefix .. "." .. name, members, name, METHODS[name], body, RECORD_DOC .. name)
      end
      method("info", function()
        return failure(native.recordInfo(id, identity))
      end)
      method("getDescription", function()
        local info, code, message = native.recordInfo(id, identity)
        if not info then
          return result(nil, code, message)
        end
        return info.description
      end)
      method("setDescription", function(description)
        return failure(native.recordSetDescription(id, identity, description))
      end)
      method("getValue", function()
        local value, text, entry = native.recordGet(id, identity)
        if value == nil then
          return result(nil, text, entry) -- on failure: nil, code, message
        end
        return value, text, entry
      end)
      method("setValue", function(value)
        return failure(native.recordSet(id, identity, value))
      end)
      method("isActive", function()
        return failure(native.recordIsActive(id, identity))
      end)
      method("setActive", function(active)
        return failure(native.recordSetActive(id, identity, active))
      end)
      method("toggle", function()
        local active, code, message = native.recordIsActive(id, identity)
        if active == nil then
          return result(nil, code, message)
        end
        local done, failed, why = native.recordSetActive(id, identity, not active)
        if not done then
          return result(nil, failed, why)
        end
        return (native.recordIsActive(id, identity))
      end)
      method("getAddress", function()
        return failure(native.recordAddress(id, identity))
      end)
      method("children", function()
        local ids, code, message = native.recordChildren(id, identity)
        if not ids then
          return result(nil, code, message)
        end
        local list = {}
        for index, child in ipairs(ids) do
          list[index] = recordObject(child)
        end
        return list
      end)
      method("parent", function()
        local info, code, message = native.recordInfo(id, identity)
        if not info then
          return result(nil, code, message)
        end
        return info.parent and recordObject(info.parent) or nil
      end)
      method("find", function(key)
        local found, code, message
        if type(key) == "table" then
          local ok, value, failedCode, failedMessage = pcall(native.recordFindPath, key, id, identity)
          if not ok then
            misuse(prefix .. ".find: " .. tostring(value))
          end
          found, code, message = value, failedCode, failedMessage
        else
          found, code, message = native.recordFindBelow(id, identity, key)
        end
        if not found then
          return result(nil, code, message)
        end
        return recordObject(found)
      end)
      method("path", function()
        return failure(native.recordPath(id, identity))
      end)
      method("remove", function()
        return failure(native.recordRemove(id, identity))
      end)
      rawset(members, "id", id)
      cache[key] = proxy
      identities[proxy] = identity
      return proxy
    end

    local function objects(ids)
      local list = {}
      for index, id in ipairs(ids) do
        list[index] = recordObject(id)
      end
      return list
    end

    define(record, "find", {
      params = { { name = "record", type = "integer|string|table" } },
      returns = "record",
      doc = "The record with this id, the one record with this description (as written in the address list), or the one at this path: the descriptions from the top level down, `{ \"Player\", \"Stats\", \"Health\" }`, as `record.path()` gives them. Ids change when records are copied between tables and names repeat in many tables, but a path stays as long as the groups keep their names. A description or a path has to lead to exactly one record: `nil` and `ME-6011` with the count when several match (`findAll` lists the records with a description). `nil` and an `ME-6008` error when there is none.",
    }, function(key)
      local id, code, message
      if type(key) == "table" then
        local ok, value, failedCode, failedMessage = pcall(native.recordFindPath, key)
        if not ok then
          misuse("manifold.record.find: " .. tostring(value))
        end
        id, code, message = value, failedCode, failedMessage
      else
        id, code, message = native.recordFind(key)
      end
      if not id then
        return result(nil, code, message)
      end
      return recordObject(id)
    end)

    define(record, "findAll", {
      params = { { name = "description", type = "string" } },
      returns = "table",
      doc = "Every record with this description, in the address list's order; an empty list when there is none.",
    }, function(description)
      return objects(native.recordFindAll(description))
    end)

    define(record, "all", {
      returns = "table",
      doc = "Every record of the table, groups and their children included, in the address list's order from top to bottom.",
    }, function()
      return objects(native.recordAll())
    end)

    define(record, "selected", {
      returns = "table",
      doc = "The records selected in the address list, in the order they were selected.",
    }, function()
      return objects(native.recordSelected())
    end)

    define(record, "create", {
      params = { { name = "options", type = "table", keys = { kind = "string", description = "string", address = "string", type = "string", script = "string", parent = "any" } } },
      returns = "record",
      doc = "Adds a record at the end of the table, or below `options.parent` (a record object or id). `kind` is `value` (the default), `script` or `group`; a value record takes `address` (an address expression, like in the address list) and `type` (as `info` names them; `4bytes` by default), a script record takes `script` (Auto Assembler text with `[ENABLE]` and `[DISABLE]`).",
    }, function(options)
      local kind = options.kind or "value"
      if not KINDS[kind] then
        misuse(('manifold.record.create: options.kind must be "value", "script" or "group", got %q'):format(tostring(kind)))
      end
      if options.type ~= nil and kind ~= "value" then
        misuse("manifold.record.create: options.type is for value records")
      end
      if options.script ~= nil and kind ~= "script" then
        misuse("manifold.record.create: options.script is for script records")
      end
      local parentId, parentIdentity
      if options.parent ~= nil then
        if math.type(options.parent) == "integer" then
          parentId, parentIdentity = options.parent, native.recordIdentity()
        elseif identities[options.parent] then
          parentId, parentIdentity = options.parent.id, identities[options.parent]
        else
          misuse("manifold.record.create: options.parent must be a record object or a record id, got " .. kindOf(options.parent))
        end
      end
      local ok, id, code, message = pcall(native.recordCreate, kind, options.description or "", kind == "script" and options.script or options.address, options.type, parentId, parentIdentity)
      if not ok then
        misuse("manifold.record.create: " .. tostring(id))
      end
      if not id then
        return result(nil, code, message)
      end
      return recordObject(id)
    end)
  end
  recordArea()
end

local errors = area("error","Error objects and protected calls. An error object is `{ code, message, where, traceback }`; `tostring` gives `where: message (code)`.")

local function fromRaised(problem, traceback)
  if isError(problem) then
    if rawget(problem, "traceback") == nil then
      problem.traceback = traceback
    end
    return problem
  end
  local text = type(problem) == "string" and problem or inspect(problem)
  local where, message = text:match("^([^\n]-:%d+): (.*)$")
  if where then
    where = where:match("([^\\/]+)$") or where
  end
  return makeError(RUNTIME_CODE, message or text, where or "", traceback)
end

local function tracebackOf(level)
  local kept = {}
  for line in debug.traceback("", level):gmatch("[^\n]+") do
    local frame = line:gsub("^%s+", "")
    if not (frame:find("^manifold:%d+:") or frame == "[C]: in function 'xpcall'" or frame == "(...tail calls...)") then
      kept[#kept + 1] = line
    end
  end
  return table.concat(kept, "\n")
end

define(errors, "create", {
  params = {
    { name = "message", type = "string" },
    { name = "options", type = "table", optional = true, keys = { code = "string" } },
  },
  returns = "error object",
  doc = "A new error object for the calling line. `options.code` sets the script's own code; the default is `ME-7002`.",
}, function(message, options)
  return makeError(options and options.code or RUNTIME_CODE, message)
end)

define(errors, "is", {
  params = { { name = "value", type = "any", optional = true } },
  returns = "boolean",
  doc = "Whether `value` is an error object.",
}, function(value)
  return isError(value)
end)

define(errors, "raise", {
  params = {
    { name = "problem", type = "string|table" },
    { name = "options", type = "table", optional = true, keys = { code = "string" } },
  },
  returns = "never returns",
  doc = "Raises an error object: `problem` itself when it is one, else a new one from the text.",
}, function(problem, options)
  if isError(problem) then
    error(problem, 0)
  end
  if type(problem) ~= "string" then
    misuse("manifold.error.raise: argument 1 (problem) must be a string or an error object, got table")
  end
  error(makeError(options and options.code or RUNTIME_CODE, problem), 0)
end)

define(errors, "try", {
  params = { { name = "fn", type = "function" } },
  varargs = true,
  returns = "true, results..., or false, error",
  doc = "Calls `fn(...)`. On an error it returns false and an error object with the line that raised it and the traceback, instead of stopping the script.",
}, function(fn, ...)
  return xpcall(fn, function(problem)
    return fromRaised(problem, tracebackOf(3))
  end, ...)
end)

define(errors, "check", {
  params = {
    { name = "value", type = "any", optional = true },
    { name = "problem", type = "any", optional = true },
  },
  varargs = true,
  returns = "its arguments",
  doc = "Passes its arguments through when `value` is neither nil nor false, else raises `problem`. Made for `nil, error` results: `local health = manifold.error.check(manifold.memory.read(address, \"i32\"))`.",
}, function(value, problem, ...)
  if value then
    return value, problem, ...
  end
  if isError(problem) then
    error(problem, 0)
  end
  if type(problem) == "string" then
    error(makeError(RUNTIME_CODE, problem), 0)
  end
  error(makeError(RUNTIME_CODE, "manifold.error.check got " .. tostring(value)), 0)
end)

local function raisedHandler(problem)
  return fromRaised(problem, tracebackOf(3))
end

local function protect(kind, fn)
  local reported = false
  local function finish(ok, first, ...)
    if ok then
      return first, ...
    end
    if not reported then
      reported = true
      emit("error", "manifold." .. kind, first)
    end
    return nil
  end
  return function(...)
    return finish(xpcall(fn, raisedHandler, ...))
  end
end

local moduleOwned = {}

local function callerModule()
  local info = callerFrame()
  return info and native.moduleOfSource(info.source) or nil
end

local function own(owner, remove)
  local list = moduleOwned[owner]
  if not list then
    list = {}
    moduleOwned[owner] = list
  end
  local token = {}
  list[token] = remove
  return token
end

local function disown(owner, token)
  local list = moduleOwned[owner]
  if list then
    list[token] = nil
  end
end

local function keyedRegistry(add, remove)
  local byKey = {}
  local keyOf = {}
  local ownerOf = {}
  local function drop(id)
    local removed = remove(id) and true or false
    local key = keyOf[id]
    if key ~= nil then
      byKey[key] = nil
      keyOf[id] = nil
    end
    local owned = ownerOf[id]
    if owned then
      ownerOf[id] = nil
      disown(owned[1], owned[2])
    end
    return removed
  end
  local function register(fn, options)
    local key = options and options.key
    if key ~= nil and byKey[key] ~= nil then
      drop(byKey[key])
    end
    local id = add(fn)
    if key ~= nil then
      byKey[key] = id
      keyOf[id] = key
    end
    local owner = callerModule()
    if owner then
      ownerOf[id] = { owner, own(owner, function() drop(id) end) }
    end
    return id
  end
  return register, drop
end

local KEY_OPTION = { name = "options", type = "table", optional = true, keys = { key = "string" } }
local KEY_TEXT = " `options.key` replaces an earlier registration with the same key, so a module that runs again does not register twice."

local ceSymbolLookup = rawget(_G, "registerSymbolLookupCallback")
local ceSymbolUnlookup = rawget(_G, "unregisterSymbolLookupCallback")
local ceNameLookup = rawget(_G, "registerStructureNameLookup")
local ceNameUnlookup = rawget(_G, "unregisterStructureNameLookup")
local ceDissector = rawget(_G, "registerStructureDissectOverride")
local ceUndissector = rawget(_G, "unregisterStructureDissectOverride")

local symbol = area("symbol", "Symbols that address expressions, the disassembler and Auto Assembler scripts know. A registered symbol belongs to the opened process: closing it or opening another one removes it, so a module registers its symbols again from a `processOpened` handler or when it resolves.")

define(symbol, "register", {
  params = {
    { name = "name", type = "string" },
    { name = "address", type = "address" },
  },
  returns = "true, or nil, error",
  doc = "Registers `name` for `address`, replacing an earlier symbol of that name.",
}, function(name, address)
  if name == "" then
    misuse("manifold.symbol.register: argument 1 (name) must not be empty")
  end
  return result(native.registerSymbol(name, address))
end)

define(symbol, "unregister", {
  params = { { name = "name", type = "string" } },
  returns = "true, or nil, error",
  doc = "Removes a registered symbol. `ME-8002` when there is none of that name.",
}, function(name)
  return result(native.unregisterSymbol(name))
end)

local addSymbolResolver, removeSymbolResolver = keyedRegistry(function(resolver)
  local guarded = protect("symbol", resolver)
  return ceSymbolLookup(function(name)
    local value = guarded(name)
    if math.type(value) == "integer" then
      return value
    end
    return nil
  end, 5)
end, ceSymbolUnlookup)

define(symbol, "addResolver", {
  params = { { name = "resolver", type = "function" }, KEY_OPTION },
  returns = "id",
  doc = "Calls `resolver(name)` for a name that is neither a module, an export nor a registered symbol; it returns an address or nil. Resolvers are asked in the order they were added, and the first address wins. An error in a resolver is logged once." .. KEY_TEXT,
}, function(resolver, options)
  return addSymbolResolver(resolver, options)
end)

define(symbol, "removeResolver", {
  params = { { name = "id", type = "integer" } },
  returns = "boolean",
  doc = "Removes a resolver; false when the id is unknown.",
}, function(id)
  return removeSymbolResolver(id)
end)

local EVENTS = { "processOpened", "processClosed", "unrealReady", "themeChanged" }
local subscribers = { processOpened = {}, processClosed = {}, unrealReady = {}, themeChanged = {} }
local subscriberNames = {}
local nextSubscriber = 1

local subscribe, unsubscribe = keyedRegistry(function(entry)
  local id = nextSubscriber
  nextSubscriber = nextSubscriber + 1
  entry.id = id
  local list = subscribers[entry.name]
  list[#list + 1] = entry
  subscriberNames[id] = entry.name
  return id
end, function(id)
  local name = subscriberNames[id]
  if not name then
    return false
  end
  subscriberNames[id] = nil
  local list = subscribers[name]
  for index, entry in ipairs(list) do
    if entry.id == id then
      table.remove(list, index)
      return true
    end
  end
  return false
end)

local event = area("event", "Notifications from the program. Handlers run in the order they subscribed; an error in one is logged with its traceback and does not stop the others. Handlers run while the program waits, so they should only reset state: long work belongs in a thread or happens on first use.")

define(event, "subscribe", {
  params = {
    { name = "name", type = "string", oneOf = EVENTS },
    { name = "handler", type = "function" },
    KEY_OPTION,
  },
  returns = "id",
  doc = "Calls `handler` on an event. `processOpened` passes the process as `manifold.process.info()` gives it, also when the same process is opened again; `processClosed` passes nothing and comes before the next `processOpened`; `unrealReady` passes nothing and follows when the Unreal tool has resolved the game; `themeChanged` passes the look as `manifold.ui.theme.current()` gives it, after the user, Windows (System mode) or a script changed it, at most once a frame." .. KEY_TEXT,
}, function(name, handler, options)
  return subscribe({ name = name, handler = handler }, options)
end)

define(event, "unsubscribe", {
  params = { { name = "id", type = "integer" } },
  returns = "boolean",
  doc = "Removes a handler; false when the id is unknown.",
}, function(id)
  return unsubscribe(id)
end)

debug.getregistry()["Manifold.Dispatch"] = function(name)
  local list = subscribers[name]
  if not list or #list == 0 then
    return
  end
  local argument = nil
  if name == "processOpened" then
    argument = native.processInfo()
  elseif name == "themeChanged" then
    argument = native.uiThemeCurrent()
  end
  local snapshot = table.move(list, 1, #list, 1, {})
  for _, entry in ipairs(snapshot) do
    local ok, problem = xpcall(entry.handler, raisedHandler, argument)
    if not ok then
      emit("error", "manifold.event", problem)
    end
  end
end

local structure = area("structure", "Hooks into Structure Dissect. Hooks are asked in the order they were added, and the first answer wins. An error in a hook is logged once and counts as no answer.")

local addNameResolver, removeNameResolver = keyedRegistry(function(resolver)
  return ceNameLookup(protect("structure", resolver))
end, ceNameUnlookup)

local addDissector, removeDissector = keyedRegistry(function(dissector)
  local guarded = protect("structure", dissector)
  return ceDissector(function(target, address)
    return guarded(target, address) == true
  end)
end, ceUndissector)

define(structure, "addNameResolver", {
  params = { { name = "resolver", type = "function" }, KEY_OPTION },
  returns = "id",
  doc = "Calls `resolver(address)` when Structure Dissect needs a name for a new structure or for a pointer it expands. It returns a name and, optionally, the address where the object starts, or nil." .. KEY_TEXT,
}, function(resolver, options)
  return addNameResolver(resolver, options)
end)

define(structure, "removeNameResolver", {
  params = { { name = "id", type = "integer" } },
  returns = "boolean",
  doc = "Removes a name resolver; false when the id is unknown.",
}, function(id)
  return removeNameResolver(id)
end)

define(structure, "addDissector", {
  params = { { name = "dissector", type = "function" }, KEY_OPTION },
  returns = "id",
  doc = "Calls `dissector(structure, address)` before Structure Dissect guesses fields. It fills the structure (the Cheat Engine structure object: `addElement`, `autoGuess`, …) and returns true, or returns false to leave it to the next dissector and the guess." .. KEY_TEXT,
}, function(dissector, options)
  return addDissector(dissector, options)
end)

define(structure, "removeDissector", {
  params = { { name = "id", type = "integer" } },
  returns = "boolean",
  doc = "Removes a dissector; false when the id is unknown.",
}, function(id)
  return removeDissector(id)
end)

define(structure, "resolveName", {
  params = { { name = "address", type = "address" } },
  returns = "name and start, nil when no resolver answers, or nil, error",
  doc = "Asks the name resolvers in order, as Structure Dissect does, and returns the first answer: the name and the address where the object starts (the given address when the resolver names none). Resolvers that Cheat Engine scripts registered are asked too; the program's own Mono lookup is not.",
}, function(address)
  local at, problem = result(native.address(address))
  if at == nil then
    return nil, problem
  end
  for _, hook in ipairs(native.structureHooks(0)) do
    local ok, name, start = pcall(hook, at)
    if ok and type(name) == "string" and name ~= "" then
      return name, math.type(start) == "integer" and start or at
    end
  end
  return nil
end)

define(structure, "dissect", {
  params = {
    { name = "structure", type = "any" },
    { name = "address", type = "address" },
  },
  returns = "boolean, or nil, error",
  doc = "Asks the dissectors in order, as Structure Dissect does before it guesses, to fill `structure` (a Cheat Engine structure object, e.g. from `createStructure`) for the object at `address`. True when one of them filled it.",
}, function(target, address)
  local at, problem = result(native.address(address))
  if at == nil then
    return nil, problem
  end
  for _, hook in ipairs(native.structureHooks(1)) do
    local ok, handled = pcall(hook, target, at)
    if ok and handled == true then
      return true
    end
  end
  return false
end)

local MISUSE_CODE = native.fail("LuaApiMisuse")

local function docResult(value, code, message)
  if value == nil and code == MISUSE_CODE then
    misuse(message)
  end
  return result(value, code, message)
end

local DOC_SPEC = {
  path = "string",
  kind = "string",
  summary = "string",
  doc = "string",
  title = "string",
  type = "string",
  value = "any",
  params = "table",
  varargs = "boolean",
  returns = "string",
  returnsDoc = "string",
  overloads = "table",
  deprecated = "any",
  hidden = "boolean",
  see = "table",
}

local unreal = area("unreal", "Unreal Engine 4 and 5 reflection for 64-bit and 32-bit games, built into the program: it finds the game's name table, object array and reflection layout itself, without an SDK or game offsets, and only reads. Structure Dissect then knows Unreal objects (real property names, nested structs, bitfield bools, the native gaps), the custom types `UE FName`, `UE FString` and `UE Object Index` show names, strings and weak references, and `<Type>_<Property>` symbols such as `Actor_RootComponent` resolve to offsets in every session. It starts by itself when an Unreal game is opened, unless `configure{ autoStart = false }` says otherwise, and the window is in Extensions > Unreal Engine. The queries need it resolved and return `nil` and an `ME-4201` error before that. Types are given by name (`\"Actor\"`, without the U, A or F prefix) or by address.")

local function many(first, ...)
  if first == nil and select("#", ...) > 0 and (...) ~= nil then
    return result(first, ...)
  end
  return first, ...
end

local PATTERN_TEXT = "A pattern is an AOB string, or `{ pattern, offset, length, relative, add, module }`: the hit plus `offset` holds a 32-bit displacement relative to the end of the instruction (`length` bytes long, `offset + 4` by default), or with `relative = false` an absolute pointer of the game's pointer size, which is what 32-bit code holds; `add` is added to the result, and `module` (the executable by default) is where the pattern is searched."

define(unreal, "status", {
  returns = "`{ state, text, failure, objects, types, namePool, objectArray, objectArraySource, legacyNames, doubleVectors, ue3, seconds }`",
  doc = "Where the Unreal tool stands. `state` is `idle`, `notUnreal` (the opened game is no Unreal game), `resolving`, `ready`, `failed` (with `failure`) or `stopped`; `text` is the line the menu shows. The counts and addresses are there once it is ready; `ue3` is true for an Unreal Engine 3 game.",
}, function()
  return native.unrealStatus()
end)

define(unreal, "start", {
  params = { { name = "options", type = "table", optional = true, keys = { wait = "boolean" } } },
  returns = "true, or nil, error",
  doc = "Resolves the opened process again, in any process, not only one that looks like Unreal. It runs in the background and the `unrealReady` event follows; with `options.wait` it resolves before it returns and gives the error when it fails. After `stop` this is what turns the tool on again.",
}, function(options)
  return result(native.unrealStart((options or EMPTY).wait == true))
end)

define(unreal, "stop", {
  returns = "true",
  doc = "Shuts the Unreal tool down: it drops what was resolved, its symbols and dissects stop, and nothing starts by itself again until `start`, also in the next game.",
}, function()
  return native.unrealStop()
end)

define(unreal, "configure", {
  params = {
    { name = "options", type = "table", keys = {
      autoStart = "boolean", dissect = "boolean", names = "boolean", symbols = "boolean", types = "boolean",
      namePool = "any", objectArray = "any", legacyNames = "boolean", layout = "any", patterns = "any",
    } },
  },
  returns = "true, or nil, error",
  doc = "Changes how the tool works; keys that are left out keep their value, and the settings last until the program closes, so an autorun script sets them once. `autoStart` (true): resolve when an Unreal game is opened. `dissect`, `names`, `symbols`, `types` (all true): Structure Dissect fields, structure names, the `<Type>_<Property>` and `GObjects` symbols, the custom types. For a game the search does not find: `namePool` (the FNamePool, or with `legacyNames = true` the TNameEntryArray of UE 4.22 and older) and `objectArray` (FUObjectArray or its ObjObjects) as addresses or expressions, `layout` as a table of offsets that replace what the probes find (`index`, `class`, `name`, `outer`, `super`, `childProperties`, `structSize`, `children`, `childNext`, `functionFlags`, `fField`, `fieldClass`, `fieldName`, `next`, `offset`, `size`, `extra`, `itemSize`, `itemOffset`), and `patterns = { names = {...}, objects = {...} }` searched before the built-in search. " .. PATTERN_TEXT .. " `false` clears an address, the layout or the patterns. A change to the addresses, layout or patterns applies at the next `start`.",
}, function(options)
  return result(native.unrealConfigure(options))
end)

define(unreal, "config", {
  returns = "`{ autoStart, dissect, names, symbols, types, namePool, objectArray, legacyNames, layout, patterns }`",
  doc = "The settings `configure` changes, as it would take them.",
}, function()
  return native.unrealConfig()
end)

define(unreal, "layout", {
  returns = "table of offsets, or nil, error",
  doc = "The layout the tool found: the object array items (`itemSize`, `itemOffset`, `chunked`), UObject (`index`, `class`, `name`, `outer`), UStruct (`super`, `childProperties`, `structSize`, `structSize16` when only its low 16 bits hold the size, `children`, `childNext`, `functionFlags`) and the properties (`fField`, `fieldClass`, `fieldName`, `next`, `offset`, `size`, `extra`, `component` 4 or 8 for float or double vectors) and `ue3` (Unreal Engine 3 rules: the Core package, a 32-bit bool mask, enums as name lists). The keys are the ones `configure{ layout = ... }` takes.",
}, function()
  return result(native.unrealLayout())
end)

define(unreal, "count", {
  returns = "integer, or nil, error",
  doc = "How many slots the object array has in use.",
}, function()
  return result(native.unrealCount())
end)

define(unreal, "objectAt", {
  params = { { name = "index", type = "integer" } },
  returns = "address or nil, or nil, error",
  doc = "The object in a slot of the object array; nil for an empty slot.",
}, function(index)
  return many(native.unrealObjectAt(index))
end)

define(unreal, "isObject", {
  params = { { name = "address", type = "address" } },
  returns = "boolean",
  doc = "Whether a live UObject starts at the address: its index points back at it in the object array. False before the tool is ready.",
}, function(address)
  return native.unrealIsObject(address) == true
end)

define(unreal, "name", {
  params = { { name = "address", type = "address" } },
  returns = "string or nil, or nil, error",
  doc = "The FName stored at an address, with its number as `Name_1`.",
}, function(address)
  return many(native.unrealName(address))
end)

define(unreal, "nameOf", {
  params = { { name = "object", type = "address" } },
  returns = "string or nil, or nil, error",
  doc = "An object's name.",
}, function(object)
  return many(native.unrealNameOf(object))
end)

define(unreal, "fullName", {
  params = { { name = "object", type = "address" } },
  returns = "string, or nil, error",
  doc = "An object's path through its outers, such as `/Game/Maps/Level.Level.PersistentLevel.Pawn_1`.",
}, function(object)
  return result(native.unrealFullName(object))
end)

define(unreal, "classOf", {
  params = { { name = "object", type = "address" } },
  returns = "address or nil, or nil, error",
  doc = "An object's class.",
}, function(object)
  return many(native.unrealClassOf(object))
end)

define(unreal, "type", {
  params = { { name = "name", type = "string" } },
  returns = "address or nil, or nil, error",
  doc = "A class or struct by name, any case, without the U, A or F prefix.",
}, function(name)
  return many(native.unrealType(name))
end)

define(unreal, "types", {
  params = { { name = "filter", type = "string", optional = true } },
  returns = "list of `{ name, kind, address }`, or nil, error",
  doc = "Every class, struct and enum, sorted by name; with `filter`, the ones whose name contains it. `kind` is `class`, `struct` or `enum`.",
}, function(filter)
  return result(native.unrealTypes(filter))
end)

define(unreal, "super", {
  params = { { name = "type", type = "string|integer" } },
  returns = "address or nil, or nil, error",
  doc = "The parent of a class or struct.",
}, function(type)
  return many(native.unrealSuper(type))
end)

define(unreal, "size", {
  params = { { name = "type", type = "string|integer" } },
  returns = "integer or nil, or nil, error",
  doc = "The size of a class or struct in bytes.",
}, function(type)
  return many(native.unrealSize(type))
end)

define(unreal, "cppName", {
  params = { { name = "type", type = "string|integer" } },
  returns = "string, or nil, error",
  doc = "A type's C++ spelling: `F` for structs, `A` for actors, `U` for other classes.",
}, function(type)
  return result(native.unrealCppName(type))
end)

local FIELD_TEXT = "A field is `{ name, type, typeText, owner, offset, start, size, dim, flags, address, inner, metaClass, byteOffset, bitMask }`: `type` is the property class (`FloatProperty`), `typeText` the C++ type (`TArray<AActor*>`), `start` the offset of the first byte (a bitfield bool adds `byteOffset` and has `bitMask`), `inner` the struct, class or enum it refers to."

define(unreal, "fields", {
  params = {
    { name = "type", type = "string|integer" },
    { name = "ownOnly", type = "boolean", optional = true },
    { name = "limit", type = "integer", optional = true },
  },
  returns = "list of fields, complete; or nil, error",
  doc = "The reflected properties of a class or struct, its parents' included unless `ownOnly`, sorted by offset. `limit` caps the entries read of each class's property chain: 8,192 by default, never fewer and at most 131,072. `complete` is false when a chain was not read to its end (more entries than `limit`, a broken link, or a link back to an earlier entry): the list then misses properties, and a higher `limit` reads more of a long chain. " .. FIELD_TEXT,
}, function(type, ownOnly, limit)
  return many(native.unrealFields(type, ownOnly == true, limit))
end)

define(unreal, "field", {
  params = {
    { name = "type", type = "string|integer" },
    { name = "name", type = "string" },
  },
  returns = "field, or nil, error",
  doc = "One property by name, any case, searched in the parents too; `ME-4203` when there is none, `ME-4205` when it is not among the properties read so far because a chain was not read to its end. " .. FIELD_TEXT,
}, function(type, name)
  return result(native.unrealField(type, name))
end)

define(unreal, "offset", {
  params = {
    { name = "type", type = "string|integer" },
    { name = "name", type = "string" },
  },
  returns = "symbol, offset, or nil, error",
  doc = "The offset symbol of a property (`Actor_RootComponent`) and its value. The symbol works in address expressions in every session, so records written with it keep working after a game update. An error when the symbol does not lead back to the property, because another one is written alike: `Max_Health` and `Max Health` are both `Actor_Max_Health`.",
}, function(type, name)
  return many(native.unrealSymbol(type, name))
end)

define(unreal, "functions", {
  params = {
    { name = "type", type = "string|integer" },
    { name = "inherited", type = "boolean", optional = true },
  },
  returns = "list of `{ name, owner, address, flags, parameters }`, complete; or nil, error",
  doc = "The UFunctions a class declares, and with `inherited` its parents' too. `parameters` are fields; the return value is the one with the return flag (`0x400` in `flags`). `complete` is false when a class's child list was not read to its end (more entries than the reader takes, or a broken link): the list then misses functions.",
}, function(type, inherited)
  return many(native.unrealFunctions(type, inherited == true))
end)

define(unreal, "enum", {
  params = { { name = "enum", type = "string|integer" } },
  returns = "list of `{ name, value }`, or nil, error",
  doc = "The entries of an enum, by name or address.",
}, function(enum)
  return result(native.unrealEnum(enum))
end)

define(unreal, "instances", {
  params = {
    { name = "type", type = "string|integer" },
    { name = "limit", type = "integer", optional = true },
  },
  returns = "list of addresses, or nil, error",
  doc = "The live objects of a class and its subclasses, without the class default objects. One pass over the object array; `limit` stops early.",
}, function(type, limit)
  return result(native.unrealInstances(type, limit))
end)

define(unreal, "find", {
  params = { { name = "name", type = "string" } },
  returns = "address or nil, or nil, error",
  doc = "The first object with that name, or with that full name when `name` has a dot in it.",
}, function(name)
  return many(native.unrealFind(name))
end)

define(unreal, "owner", {
  params = { { name = "address", type = "address" } },
  returns = "object, class, or nil, error",
  doc = "The object an address belongs to and its class; `ME-4204` when no live object holds it.",
}, function(address)
  return many(native.unrealOwner(address))
end)

define(unreal, "whois", {
  params = { { name = "address", type = "address" } },
  returns = "string, or nil, error",
  doc = "One line about an address: the object, its class, the offset, the property path down to the innermost field and that field's type, such as `BP_Pawn_C_1 (ABP_Pawn_C) +130: RootComponent  USceneComponent*`.",
}, function(address)
  return result(native.unrealWhois(address))
end)

define(unreal, "locate", {
  params = { { name = "address", type = "address" } },
  returns = "`{ object, class, offset, path, field, within, struct }`, or nil, error",
  doc = "What `whois` says, as a table: `path` is the property path as text, `field` the innermost field, `within` the offset inside it, and `struct` the outermost struct property that starts exactly at the address.",
}, function(address)
  return result(native.unrealLocate(address))
end)

define(unreal, "engine", {
  returns = "address or nil, or nil, error",
  doc = "The GameEngine object (or the Engine of an editor build).",
}, function()
  return many(native.unrealEngine())
end)

define(unreal, "world", {
  returns = "address or nil, or nil, error",
  doc = "The world the engine's game viewport shows; nil while no level is loaded.",
}, function()
  return many(native.unrealWorld())
end)

define(unreal, "controller", {
  returns = "address or nil, or nil, error",
  doc = "The first local player's PlayerController.",
}, function()
  return many(native.unrealController())
end)

define(unreal, "pawn", {
  returns = "address or nil, or nil, error",
  doc = "The pawn the local PlayerController possesses.",
}, function()
  return many(native.unrealPawn())
end)

define(unreal, "offline", {
  returns = "boolean or nil, or nil, error",
  doc = "true when the world has no net driver or one without connections, false when it is connected or hosts remote players, nil when it cannot tell. Writes in an online session can get the account banned.",
}, function()
  return many(native.unrealIsOffline())
end)

define(unreal, "walk", {
  params = {
    { name = "object", type = "address" },
    { name = "steps", type = "table" },
    { name = "root", type = "string", optional = true },
  },
  returns = "address, expression, field, or nil, error",
  doc = "Follows properties by name from an object: `walk(manifold.unreal.pawn(), { \"RootComponent\", \"RelativeLocation\" })`. Object properties are followed, structs entered, and `Name[i]` picks a TArray element. Gives the address of the last step, an address expression from `root` (the object's address by default) with offset symbols, such as `[GameEngine+GameEngine_GameViewport]+...`, and the last field.",
}, function(object, steps, root)
  return many(native.unrealWalk(object, steps, root))
end)

define(unreal, "dump", {
  params = { { name = "type", type = "string|integer" } },
  returns = "list of lines, or nil, error",
  doc = "A class or struct as C++-like lines: its name, parent and size, then one line per property with offset, type, name and the class that declares it.",
}, function(type)
  return result(native.unrealDump(type))
end)

define(unreal, "claims", {
  params = { { name = "address", type = "any" } },
  returns = "boolean",
  doc = "Whether the tool names the address itself (a live object or a remembered array), for other dissect scripts that step aside for Unreal objects. Never raises, false before it is ready.",
}, function(address)
  return native.unrealClaims(address) == true
end)

local rtti = area("rtti", "C++ class names from the run-time type information of the opened process, built into the program. Every object of a C++ class with virtual functions starts with a pointer to its class's virtual function table, and in programs built with MSVC or clang-cl with RTTI on (the compiler's default) the slot in front of that table leads to the class's name and base classes. This area reads that in 64-bit and 32-bit processes; nothing is injected or called. Structure Dissect uses it to name structures and pointer fields and to embed member objects (Extensions > C++ RTTI turns that off), and `<Class>::vftable` and `<Class>::vftable@<Base>` symbols resolve in every session. Unreal Engine builds switch RTTI off and GCC builds use another format; there the lookups find nothing. Classes are given by name with their namespaces (`\"Game::Player\"`) or by decorated name (`\".?AVPlayer@Game@@\"`).")

define(rtti, "className", {
  params = { { name = "address", type = "address" } },
  returns = "string or nil, or nil, error",
  doc = "The class of the object whose virtual function table pointer is stored at the address; nil when there is none.",
}, function(address)
  return many(native.rttiClassName(address))
end)

define(rtti, "object", {
  params = { { name = "address", type = "address" } },
  returns = "`{ address, start, offset, class, decorated, vtable, module, viaVirtualBase }` or nil, or nil, error",
  doc = "The object whose virtual function table pointer is stored at the address. `start` is where the complete object starts, which is below the address when it holds a base class's table pointer; `viaVirtualBase` says the object starts with a virtual base table and was found through it.",
}, function(address)
  return many(native.rttiObject(address))
end)

define(rtti, "owner", {
  params = {
    { name = "address", type = "address" },
    { name = "window", type = "integer", optional = true },
  },
  returns = "the table `object` gives or nil, or nil, error",
  doc = "The nearest object at or before the address, searched back over `window` bytes (0x4000 by default); `offset` is the address's offset in it. A member object with virtual functions of its own counts as an object, because RTTI does not say how large a class is.",
}, function(address, window)
  return many(native.rttiOwner(address, window))
end)

define(rtti, "whois", {
  params = { { name = "address", type = "address" } },
  returns = "string, or nil, error",
  doc = "Several lines about the object at or before an address: the class, the object's start, the decorated name, the virtual function table, the module and the base classes with their offsets. `ME-4301` when no object is found.",
}, function(address)
  return result(native.rttiWhois(address))
end)

define(rtti, "bases", {
  params = { { name = "what", type = "string|integer" } },
  returns = "list of `{ name, decorated, depth, offset, virtual }`, or nil, error",
  doc = "A class and its base classes in the order of the hierarchy, the class itself first; `depth` is the level below it. `what` is a class name (a string is always a name, since names such as `Face` would also read as hex) or the address of an object. The offset of a virtual base is known only for an object and missing for a name.",
}, function(what)
  return result(native.rttiBases(what))
end)

define(rtti, "vtable", {
  params = {
    { name = "name", type = "string" },
    { name = "base", type = "string", optional = true },
  },
  returns = "address or nil, or nil, error",
  doc = "A class's virtual function table: the primary one, or the one for a base class part, given by the base's name or its offset in hex. The class is searched in the process's modules by name, without an index of the whole game; nil when it is not found.",
}, function(name, base)
  return many(native.rttiVTable(name, base))
end)

define(rtti, "vtables", {
  params = { { name = "name", type = "string" } },
  returns = "list of `{ address, offset, symbol, module }`, or nil, error",
  doc = "Every virtual function table of a class, ordered by the offset of the part it belongs to, with the symbol it is registered under.",
}, function(name)
  return result(native.rttiVTables(name))
end)

define(rtti, "instances", {
  params = {
    { name = "name", type = "string" },
    { name = "limit", type = "integer", optional = true },
  },
  returns = "list of addresses, or nil, error",
  doc = "The objects of exactly that class: one search of the process's writable memory for the class's primary table pointer, at most `limit` hits (100000 by default, 1000000 at most). Objects of derived classes have another table and are not found.",
}, function(name, limit)
  return result(native.rttiInstances(name, limit))
end)

define(rtti, "classes", {
  returns = "list of names, or nil, error",
  doc = "The classes met so far in this process, sorted. It is what the lookups have seen, not an index of the game.",
}, function()
  return result(native.rttiClasses())
end)

define(rtti, "demangle", {
  params = { { name = "decorated", type = "string" } },
  returns = "string",
  doc = "The readable name of a decorated type name: `.?AVPlayer@Game@@` gives `Game::Player`. Templates, nested and anonymous namespaces, local classes and lambdas are read; a name it cannot read comes back unchanged. Needs no process.",
}, function(decorated)
  return native.rttiDemangle(decorated)
end)

define(rtti, "mangle", {
  params = { { name = "name", type = "string" } },
  returns = "list of decorated names, or nil",
  doc = "The decorated names a plain class name can have, as a class and as a struct: `Game::Player` gives `.?AVPlayer@Game@@` and `.?AUPlayer@Game@@`. nil for a name with template arguments or other characters. Needs no process.",
}, function(name)
  return native.rttiMangle(name)
end)

define(rtti, "dissect", {
  params = { { name = "address", type = "address" } },
  returns = "true, or nil, error",
  doc = "Opens Structure Dissect on the object at or before the address, with a structure named after its class; the structure is made, labelled and given its embedded members when none of that name exists.",
}, function(address)
  return result(native.rttiDissect(address))
end)

define(rtti, "label", {
  params = {
    { name = "structure", type = "any" },
    { name = "address", type = "address" },
  },
  returns = "number of labelled fields, or nil, error",
  doc = "What Structure Dissect does after its guess, for a structure that already exists (a Cheat Engine structure object): pointer fields without a name of their own are named `vftable`, `vftable (Base)`, `<Class> vftable`, `<Class>*` or `vbtable`, member objects with a table of another class become embedded structures named after that class, and a structure laid over a virtual function table gets `virtual N`. 0 when the address is neither an object's start nor a table.",
}, function(structure, address)
  return result(native.rttiLabel(structure, address))
end)

define(rtti, "status", {
  returns = "`{ text, dissect, process, is64Bit, modules, classes, vtables }`",
  doc = "What is known about the opened process: `text` is the line the menu shows, `dissect` whether Structure Dissect uses RTTI, and the counts are what the lookups have seen. Without a process only `text` and `dissect` are there.",
}, function()
  return native.rttiStatus()
end)

define(rtti, "reset", {
  returns = "true",
  doc = "Forgets what was learned about the process and takes back the `::vftable` symbols it registered. The next lookup starts fresh.",
}, function()
  return native.rttiReset()
end)

define(rtti, "claims", {
  params = { { name = "address", type = "any" } },
  returns = "boolean",
  doc = "Whether Structure Dissect's RTTI stage names the address itself: an object or a virtual function table that neither the Unreal tool nor a Godot script claims. Never raises, false without a process or with the stage turned off.",
}, function(address)
  return native.rttiClaims(address) == true
end)

local speed = area("speed", "The speedhack: the opened process's clocks run faster or slower by a factor. Setting a speed loads a small library into the process and redirects its time functions (`QueryPerformanceCounter`, `GetTickCount`, `GetTickCount64`, `timeGetTime`) through it; sleeps and the wall clock stay as they are. A speed change never makes a clock jump or run backwards. `disable` goes back to normal speed and takes the hooks out when the clocks were never shifted; after a shift the hooks stay at normal speed so the game's time does not jump, and `remove` takes them out regardless, unless another program has put a hook of its own over one of them: then all stay, at normal speed. Works in 64-bit and 32-bit processes. If Manifold Engine ends while a speed is set, the process goes back to normal speed by itself.")

define(speed, "get", {
  returns = "number",
  doc = "The speed factor in use: 1 while the speedhack is off, 2 for double speed, 0.5 for half speed.",
}, function()
  return native.speedGet()
end)

define(speed, "set", {
  params = { { name = "speed", type = "number" } },
  returns = "true, or nil, error",
  doc = "Turns the speedhack on if needed and sets the factor, from 0 (time stands still) to 1000. `ME-1005` without a process, `ME-1019` when the time functions cannot be redirected.",
}, function(factor)
  return result(native.speedSet(factor))
end)

define(speed, "isEnabled", {
  returns = "boolean",
  doc = "Whether a speed is set.",
}, function()
  return native.speedIsEnabled() == true
end)

define(speed, "disable", {
  returns = "true, or nil, error",
  doc = "Goes back to normal speed. The hooks are taken out when the process's clocks still equal the real ones; otherwise they stay and pass time on at normal speed.",
}, function()
  return result(native.speedDisable())
end)

define(speed, "remove", {
  returns = "true, or nil, error",
  doc = "Takes the hooks out and restores the time functions byte for byte. After a speed other than 1 the process's clocks jump to the real time at that moment, backwards if the game ran faster. While another program has a hook of its own over one of them, all of them stay, at normal speed: the result is `true` as well, `status().installed` stays `true` and the log has a warning.",
}, function()
  return result(native.speedRemove())
end)

define(speed, "status", {
  returns = "`{ enabled, speed, installed, clockShifted, hooks }`",
  doc = "The state of the speedhack: `installed` says whether the hooks are in the process, `clockShifted` whether its clocks differ from the real ones, and `hooks` lists `{ name, address }` for every redirected time function.",
}, function()
  return native.speedStatus()
end)

-- ∑ In a do block like manifold.record: the main chunk is close to Lua's limit of 200 locals.
do
  local signature = area("signature", "Byte signatures: a pattern for an address that matches nowhere else, so a script or an `aobscanmodule` finds the place again after the game is updated. `make` grows the pattern from the address one byte at a time, with the numbers that move between builds (addresses, jump distances, structure offsets, large constants) as wildcards, until no other place in the module (or the process) matches it. The defaults are the ones under Settings > Signatures; the options of a call override them for that call. `parse` reads signatures in the shapes other tools write, and `find` searches for one. Copy Signature and the Signature Maker in the memory viewer use the same functions.")

  local makeKeys = {
    scope = "string", codeOnly = "boolean", maskAddresses = "boolean", branches = "string", offsets = "string", immediates = "string",
    immediateThreshold = "integer", registers = "string", maxBytes = "integer", minBytes = "integer", stopAtFunctionEnd = "boolean", offset = "boolean",
    maxOffset = "integer", minSaving = "integer", wildcard = "string", spaces = "boolean", label = "string",
  }

  define(signature, "make", {
    params = {
      { name = "address", type = "address" },
      { name = "options", type = "table", optional = true, keys = makeKeys },
    },
    returns = "`{ pattern, mask, code, array, autoAssembler, address, start, offset, length, wildcards, instructions, module, scope, uniqueIn, verified, functionEnd, seconds, bytes }`, or nil, error",
    doc = "Makes the shortest pattern from the address that matches only there. `pattern` is it as an AoB (`\"48 8B 05 ?? ?? ?? ?? 8B 88\"`), `mask` the matching `x`/`?` string, `code`, `array` and `autoAssembler` the other ways to write it; `bytes` lists `{ value, wild, role }` per byte. With `options.offset` the pattern may start at an instruction up to `maxOffset` bytes before or after the address when that saves `minSaving` bytes: `start` is where it begins and `offset` is `address - start`, so the address is a scan hit plus `offset`. `options.scope` is `\"module\"` (unique in the address's module, like `aobscanmodule`) or `\"process\"`; `codeOnly` counts executable memory only. `branches` and `offsets` take `\"keep\"`, `\"long\"` (32-bit ones only) or `\"all\"`; `immediates` takes `\"keep\"`, `\"large\"` (from `immediateThreshold` up) or `\"all\"`; `maskAddresses` false keeps RIP-relative and absolute addresses. `registers` takes `\"keep\"`, `\"sib\"` (the base and index registers of memory operands, the default) or `\"all\"` (also ModRM bytes whose reg field is a register, never an opcode extension). `maxBytes` (up to 1024) and `minBytes` bound the length, `stopAtFunctionEnd` never goes past a ret, jmp or int3. `wildcard` (`\"??\"`, `\"?\"`, `\"**\"`, `\"*\"`), `spaces` and `label` shape the text. `functionEnd` is set when the pattern reaches past the end of the function. `ME-2018` when no pattern within `maxBytes` is unique; a module-wide search takes milliseconds, a process-wide one reads all memory.",
  }, function(address, options)
    options = options or EMPTY
    for _, key in ipairs({ "maxBytes", "minBytes", "maxOffset", "minSaving", "immediateThreshold" }) do
      if options[key] ~= nil and options[key] < 0 then
        misuse("manifold.signature.make: options." .. key .. " must not be negative")
      end
    end
    return result(native.signatureMake(address, options))
  end)

  define(signature, "parse", {
    params = { { name = "text", type = "string" } },
    returns = "`{ pattern, length, fixed, wildcards, partial, source, module, notes }`, or nil, error",
    doc = "Reads a signature as other tools write it: `\"48 8B ?? ??\"`, `\"48 8B ? ?\"`, `\"48 8B ** *\"`, `\"488B????\"`, the C string with its mask (`\"\\x48\\x8B\\x00\", \"xx?\"`), a C array (`{ 0x48, 0x8B }`), nibble wildcards (`\"4?\"`) or a whole `aobscanmodule(name,module,bytes)` line, with comment and header lines around it. `pattern` is it written as `manifold.memory.scan` takes it, `partial` counts the half-known bytes, `source` says which shape it was, `module` is the module of an `aobscanmodule` line, and `notes` lists what was read in a way that may surprise (a C string without a mask keeps its zeros). `ME-2003` when it does not read as a pattern.",
  }, function(text)
    return result(native.signatureParse(text))
  end)

  define(signature, "find", {
    params = {
      { name = "text", type = "string" },
      { name = "options", type = "table", optional = true, keys = { module = "string", executable = "boolean", limit = "integer" } },
    },
    returns = "list of integers, or nil, error",
    doc = "Reads a signature like `parse` and returns where it matches, in address order: in `options.module`, else in the module of an `aobscanmodule` line, else in the whole process. `options.executable` true searches code only; `options.limit` (1 to 100000, default 100) stops after that many hits. No hit is an empty list.",
  }, function(text, options)
    options = options or EMPTY
    if options.limit ~= nil and (options.limit < 1 or options.limit > 100000) then
      misuse("manifold.signature.find: options.limit must be 1 to 100000")
    end
    return result(native.signatureFind(text, options))
  end)
end

-- ∑ In a do block like manifold.signature: the main chunk is close to Lua's limit of 200 locals.
do
  local rebase = area("rebase", "Rebasing shows a module at another base, the way IDA's Rebase Program does: at the image base its PE header asks for (the addresses IDA and Ghidra show for the file, whatever ASLR picked this time), at 0 for RVAs, or at a base of your own. Only the addresses on screen change (the disassembler, the hex view, Copy and Go to Address); the process, the instructions and everything written stay at the real addresses, and symbol expressions keep reading real addresses. Rules are kept by module name in the settings, so they hold for the next start of the game. The memory viewer and Symbols and Modules > Modules use the same rules.")

  local function entryDoc(text)
    return text .. " An entry is `{ module, rule, base }`: `rule` is `\"image\"` or the chosen base, `base` the base the module is shown at now (nil while it is not loaded)."
  end

  define(rebase, "set", {
    params = {
      { name = "module", type = "string" },
      { name = "base", type = "integer|string" },
    },
    returns = "true",
    doc = "Shows the module at `base`: `\"image\"` for the image base in its PE header, or a number (0 shows RVAs). The module need not be loaded yet; the rule holds whenever a module of that name is. `clear` takes it back.",
  }, function(module, base)
    if module == "" then
      misuse("manifold.rebase.set: module must not be empty")
    end
    if type(base) == "string" and base ~= "image" then
      misuse(("manifold.rebase.set: base must be \"image\" or a number, got %q"):format(base))
    end
    if type(base) == "number" and base < 0 then
      misuse("manifold.rebase.set: base must not be negative")
    end
    return native.rebaseSet(module, base)
  end)

  define(rebase, "get", {
    params = { { name = "module", type = "string" } },
    returns = "entry, or nil",
    doc = entryDoc("The rebase of the module, or nil when it is shown where it is loaded."),
  }, function(module)
    return native.rebaseGet(module)
  end)

  define(rebase, "clear", {
    params = { { name = "module", type = "string" } },
    returns = "true",
    doc = "Shows the module at its real addresses again.",
  }, function(module)
    return native.rebaseSet(module, nil)
  end)

  define(rebase, "list", {
    returns = "list of entries",
    doc = entryDoc("Every rebased module, by name."),
  }, function()
    return native.rebaseList()
  end)

  define(rebase, "shown", {
    params = { { name = "address", type = "address" } },
    returns = "integer, or nil, error",
    doc = "The address as it is shown: rebased when it lies in a rebased module, else the address itself.",
  }, function(address)
    return result(native.rebaseShown(address))
  end)

  define(rebase, "real", {
    params = { { name = "shown", type = "integer" } },
    returns = "integer, or nil, error",
    doc = "Where a shown address really is, such as an address copied from IDA: the real address when it lies in a rebased module as shown, else the number itself. With rebased modules shown over each other the first in the module list wins.",
  }, function(shown)
    return result(native.rebaseReal(shown))
  end)

  define(rebase, "imageBase", {
    params = { { name = "module", type = "string" } },
    returns = "integer, or nil, error",
    doc = "The image base in the PE header of a loaded module: where it asks to be loaded, and where `\"image\"` shows it. `ME-1016` when no module has the name.",
  }, function(module)
    return result(native.rebaseImageBase(module))
  end)
end

-- ∑ In a do block like manifold.signature: the main chunk is close to Lua's limit of 200 locals.
do
  local codefilter = area("codefilter", "The code filter: finds code by what it does instead of by a value. `prepare` collects the function starts of the game's modules (the unwind table of 64-bit modules, the exports and checked call targets), and every round puts a one-time int3 on each one that is left, inside the process through the agent library: the first thread that runs into one puts the byte back and runs on. A `\"filterOut\"` round drops what ran during it (let the game run without doing the thing), a `\"keepOnly\"` round keeps only what ran (do the thing once), so a few rounds leave the code behind an action. While a round runs every read through Manifold shows the original bytes, and a write over an armed byte takes its int3 back first. Tools > Code Filter is the same filter: the window and these functions share one state. Games that check their own code or run an anti-cheat notice the int3s.")

  define(codefilter, "prepare", {
    params = {
      { name = "options", type = "table", optional = true, keys = { modules = "table", unwind = "boolean", exports = "boolean", pointers = "boolean", calls = "boolean" } },
    },
    returns = "`{ total, seconds, modules }`, or nil, error",
    doc = "Collects the candidates and starts a new filter (the rounds and the undo steps before are gone). `options.modules` lists module names, by default every module that is not part of Windows or Manifold's own library; `unwind`, `exports` and `pointers` (all on by default) and `calls` (on by default for 32-bit, from Settings for 64-bit) choose the sources; `pointers` takes the functions that are only reached through a pointer (virtual methods from their vtables, callbacks, function tables), from the module's relocations and, with `calls`, the code's own address references. `modules` in the result lists `{ name, functions, unwind, exports, calls, pointers, imported, rejected }` per module. Call targets take a code dissect of each module, which takes a while in a large game. `ME-1016` for a module that is not loaded, `ME-1020` when nothing can be collected.",
  }, function(options)
    return result(native.codefilterPrepare(options or EMPTY))
  end)

  define(codefilter, "start", {
    params = { { name = "kind", type = "string" } },
    returns = "true, or nil, error",
    doc = "Starts a round on what is left: `\"filterOut\"` or `\"keepOnly\"`. Addresses the agent cannot arm (system code, an int3 already there, a page that cannot be written) are dropped from the list. `ME-1020` when `prepare` was not called, a round already runs or nothing is left.",
  }, function(kind)
    if kind ~= "filterOut" and kind ~= "keepOnly" then
      misuse("manifold.codefilter.start: kind must be \"filterOut\" or \"keepOnly\"")
    end
    return result(native.codefilterStart(kind))
  end)

  define(codefilter, "stop", {
    returns = "`{ kind, before, after, hits, skipped, seconds }`, or nil, error",
    doc = "Ends the round and applies it: `filterOut` drops every candidate that ran, `keepOnly` keeps only those. Returns the round's record. `ME-1020` when no round runs.",
  }, function()
    return result(native.codefilterStop())
  end)

  define(codefilter, "cancel", {
    returns = "true, or nil, error",
    doc = "Ends the round without changing the list. Nothing happens when no round runs.",
  }, function()
    return result(native.codefilterCancel())
  end)

  define(codefilter, "undo", {
    returns = "boolean",
    doc = "Goes back one step (a round or a refine), up to 32 steps. False when there is nothing to undo or a round runs.",
  }, function()
    return native.codefilterUndo() == true
  end)

  define(codefilter, "reset", {
    returns = "true",
    doc = "Ends a running round and forgets the candidates, the rounds and the undo steps.",
  }, function()
    return native.codefilterReset()
  end)

  define(codefilter, "refine", {
    params = { { name = "maxFunctions", type = "integer", optional = true } },
    returns = "integer, or nil, error",
    doc = "Splits every function that is left into its basic blocks, from its flow graph, so the next rounds show which part of it ran; blocks have the source `\"block\"` and their `function`. Returns how many candidates there are now. `ME-1020` when more than `maxFunctions` (default 256) functions are left or every candidate is a block already.",
  }, function(maxFunctions)
    if maxFunctions ~= nil and (maxFunctions < 1 or maxFunctions > 4096) then
      misuse("manifold.codefilter.refine: maxFunctions must be 1 to 4096")
    end
    return result(native.codefilterRefine(maxFunctions))
  end)

  define(codefilter, "import", {
    params = {
      { name = "addresses", type = "string|table" },
      { name = "options", type = "table", optional = true, keys = { add = "boolean" } },
    },
    returns = "`{ imported, lines, duplicates, rejected, total, problems, seconds }`, or nil, error",
    doc = "Takes the candidates from a list of addresses instead of collecting them, like Filter > Import Addresses: a text with one address per line (hex, `module+offset`, a symbol or any address expression; empty lines and lines starting with `#`, `;` or `//` are skipped; a line with more words uses its first), or a table of addresses and texts. An address must be executable code where an instruction starts; code outside a module (JIT code) is fine. By default the list replaces the candidates and starts a new filter; `options.add` adds it to the collected list instead, which only works before the first round. `problems` holds the first 20 rejected lines with the reason. `ME-1020` when no line is an address in code, or `add` after a round.",
  }, function(addresses, options)
    local text = addresses
    if type(addresses) == "table" then
      local lines = {}
      for i, value in ipairs(addresses) do
        if math.type(value) == "integer" then
          lines[i] = string.format("%X", value)
        elseif type(value) == "string" then
          lines[i] = value
        else
          misuse("manifold.codefilter.import: addresses[" .. i .. "] must be an integer or a string")
        end
      end
      text = table.concat(lines, "\n")
    end
    return result(native.codefilterImport(text, options ~= nil and options.add == true))
  end)

  define(codefilter, "export", {
    returns = "string",
    doc = "What is left as text for `import` or Filter > Import Addresses: a comment header, then one `module+offset` per line, which still points at the same code after the game restarted.",
  }, function()
    return native.codefilterExport()
  end)

  define(codefilter, "candidates", {
    params = { { name = "limit", type = "integer", optional = true } },
    returns = "list of `{ address, name, function, sources }`",
    doc = "What is left, in address order, at most `limit` (default 1000, up to 1000000). `name` is the address as the disassembler names it, `sources` lists where it came from (`\"unwind\"`, `\"export\"`, `\"call\"`, `\"pointer\"`, `\"import\"`, `\"block\"`), `function` is set for blocks.",
  }, function(limit)
    if limit ~= nil and (limit < 1 or limit > 1000000) then
      misuse("manifold.codefilter.candidates: limit must be 1 to 1000000")
    end
    return native.codefilterCandidates(limit)
  end)

  define(codefilter, "status", {
    returns = "`{ prepared, running, kind, remaining, total, liveHits, seconds }`",
    doc = "The filter's state: whether candidates are collected, whether a round runs and which, how many are left of how many collected, and for a running round how many candidates ran so far and for how long.",
  }, function()
    return native.codefilterStatus()
  end)

  define(codefilter, "history", {
    returns = "list of `{ kind, before, after, hits, skipped, seconds }`",
    doc = "The steps since `prepare`, oldest first: rounds (`\"filterOut\"`, `\"keepOnly\"`) and refines (`\"refine\"`).",
  }, function()
    return native.codefilterHistory()
  end)
end

-- ∑ In a do block like manifold.codefilter: the main chunk is close to Lua's limit of 200 locals.
do
  local crash = area("crash", "The crash watch: finds the script behind a crash of the game. Every Auto Assembler run that changes the game notes what it put there (its allocations and the bytes it patched), and once a script has written code the agent library notes every exception that ends a process, in memory Manifold Engine owns. When the game ends with a crash, the last exception is matched against the scripts: in a script's code, in or right behind its patch, in its memory after it was switched off, or with its code on the stack. The result goes into the log and a notification, and `last` returns it. Settings: [Crashes] Watch.")

  define(crash, "last", {
    returns = "`{ process, headline, details, exitCode, exact, watched, code, address, accessed, thread, secondsBeforeEnd, scripts, switchedOn, lastSwitched, lastSwitchedSeconds }`, or nil",
    doc = "The report of the last crash in this session, or `nil` when none crashed. `scripts` lists the scripts involved, most likely first, as `{ script, recordId, link, where, address }`; `link` is `\"code\"` (the failing instruction is in its code), `\"patch\"` (in bytes it patched), `\"behindPatch\"` (right behind its patch), `\"freed\"` (in its memory after it was switched off), `\"unbalanced\"` (its hook leaves the stack unbalanced, from the Auto Assembler's stack check), `\"nearPatch\"` (the game failed shortly behind its patch),`\"accessed\"` (the failing access reached its memory), `\"stack\"` (its code is on the stack) or `\"earlier\"` (an exception in its code shortly before). `exact` is true when the exit code is the noted exception's code. `code`, `address` (the instruction) and `accessed` (an access violation's address) are missing when no exception was noted.",
  }, function()
    return native.crashLast()
  end)

  define(crash, "watching", {
    returns = "boolean",
    doc = "Whether the agent watches the open process for crashes.",
  }, function()
    return native.crashWatching() == true
  end)

  define(crash, "start", {
    returns = "true, or nil, error",
    doc = "Starts the crash watch in the open process now, without waiting for a script to write code. Loads the agent library into the game. `ME-1021` when it cannot.",
  }, function()
    return result(native.crashStart())
  end)

  define(crash, "scripts", {
    returns = "list of `{ script, recordId, on, ranges, warnings }`",
    doc = "What the scripts put into the open process, as the crash watch matches it: per run that changed the game its label (the record's description, or for a script run from Lua the record whose Lua ran it), record id, whether it is still on, `ranges` of `{ address, size, kind, name }` with `kind` `\"alloc\"` or `\"patch\"`, and `warnings` of `{ line, text }`: what the Auto Assembler's stack check found, such as a push without its pop before the jump back.",
  }, function()
    return native.crashScripts()
  end)
end

local dotnet = area("dotnet", "The .NET runtime of a .NET game (.NET Framework or .NET 5 and later, 64-bit and 32-bit), read from outside the game by Manifold's .NET helper through the runtime's own data access library: nothing runs inside the game. `load` reads the classes, as Extensions > .NET does; the other functions need that and return `nil` and an `ME-4104` error before it. A class is named `\"Namespace.Class\"`, a nested one `\"Namespace.Outer+Inner\"`, and `\"Class\"` alone works when it is unique. A field or method of a class is written `\"Class:Name\"`, which also resolves as an address everywhere. Objects move when the garbage collector runs, so an object address is good for the moment; a path from a static field (`value`, `address`) finds the object again each time. Only classes the runtime has loaded are listed, and only methods it has compiled have an address.")

define(dotnet, "load", {
  returns = "true, or nil, error",
  doc = "Starts the .NET helper and reads the classes of the opened process's .NET runtime, unless that is done already. Takes a moment for a large game. `ME-4101` when the process has no .NET runtime, `ME-4104` when a Mono or IL2CPP runtime is loaded instead, `ME-4103` when the helper fails.",
}, function()
  return result(native.dotnetLoad())
end)

define(dotnet, "unload", {
  returns = "true",
  doc = "Ends the .NET helper and forgets the classes. Nothing happens when no .NET runtime is loaded.",
}, function()
  return native.dotnetUnload()
end)

define(dotnet, "isLoaded", {
  returns = "boolean",
  doc = "Whether a .NET runtime is loaded for the opened process.",
}, function()
  return native.dotnetIsLoaded() == true
end)

define(dotnet, "status", {
  returns = "`{ loaded, detected, runtime, module, classes, pointerSize, processId, generation }`",
  doc = "Where the .NET reader stands: `detected` says the opened process has a .NET runtime at all, `loaded` that its classes are read. `runtime` (such as `\".NET Framework 4.8.9363.0\"`), `module`, `classes`, `pointerSize`, `processId` and `generation` are there once it is loaded. `processId` is the game's process id; `generation` grows each time the classes are read again or forgotten. Together they tell a restarted game, which has the same module and often the same class count, from the one before: a cache of class handles keyed on them is never used for the wrong game.",
}, function()
  return native.dotnetStatus()
end)

define(dotnet, "modules", {
  returns = "list of `{ handle, name, path, base, size, dynamic }`, or nil, error",
  doc = "The loaded assemblies' modules: the runtime's handle for each, its name without the extension, its file, and where its image is. `dynamic` marks a module made at run time.",
}, function()
  return result(native.dotnetModules())
end)

define(dotnet, "classes", {
  params = { { name = "filter", type = "string", optional = true } },
  returns = "list of `{ name, namespace, image, handle, module, token, generic }`, or nil, error",
  doc = "The loaded classes, or those whose full name contains `filter` (ignoring case). `handle` is the class's method table, the pointer every object of it starts with; `module` and `token` say where it is defined.",
}, function(filter)
  return result(native.dotnetClasses(filter))
end)

define(dotnet, "class", {
  params = { { name = "name", type = "string" } },
  returns = "`{ name, namespace, image, parent, handle, module, token, generic, fields, statics, methods }` or nil, or nil, error",
  doc = "A class with its members. `fields` lists the instance fields declared by the class (not its parents') as `{ name, type, typeCode, offset, valueSize, typeHandle }`, the offset counted from the object's start; `statics` lists the static fields as `{ name, type, typeCode, address }`, without `address` while the runtime has made no storage for it; `methods` lists `{ name, address, handle, token, params, static }`, `address` only for a method the runtime has compiled. nil when no class has the name.",
}, function(name)
  return many(native.dotnetClass(name))
end)

define(dotnet, "classAt", {
  params = { { name = "address", type = "address" } },
  returns = "`{ class, address, offset }` or nil, or nil, error",
  doc = "The object an address is in: its class, where it starts and the address's offset in it. An address within a few KB after an object's start finds it, the way Structure Dissect does. nil when no object is there.",
}, function(address)
  return many(native.dotnetClassAt(address))
end)

define(dotnet, "object", {
  params = { { name = "address", type = "address" } },
  returns = "`{ address, class, handle, kind, size, length, elementClass, elementType, elementSize, data, rank }` or nil, or nil, error",
  doc = "What the runtime says about the object that starts at the address. `kind` is `object`, `string`, `array` or `free` (unused heap space); `length` is there for a string (its characters) and an array (its elements), and an array also has its element class, element type code, element size, `data` (the first element) and `rank`. nil when no object starts there.",
}, function(address)
  return many(native.dotnetObject(address))
end)

define(dotnet, "fields", {
  params = { { name = "address", type = "address" } },
  returns = "list of `{ name, type, typeCode, offset, valueSize, typeHandle }`, or nil, error",
  doc = "The instance fields of the object at the address, its parents' included, sorted by offset. `ME-4105` when no .NET object is there.",
}, function(address)
  return result(native.dotnetFields(address))
end)

define(dotnet, "methodAt", {
  params = { { name = "address", type = "address" } },
  returns = "`{ name, start, size }` or nil, or nil, error",
  doc = "The compiled method whose code holds the address, as `\"Namespace.Class:Method\"`, with its code's start and size. nil for an address in no managed code.",
}, function(address)
  return many(native.dotnetMethodAt(address))
end)

define(dotnet, "methodAddress", {
  params = {
    { name = "class", type = "string" },
    { name = "method", type = "string" },
  },
  returns = "address or nil, or nil, error",
  doc = "The code of a method once the runtime has compiled it, the same address `\"Class:Method\"` resolves to; with overloads, the first one that has code. nil when no such method has run yet.",
}, function(class, method)
  return many(native.dotnetMethodAddress(class, method))
end)

define(dotnet, "staticAddress", {
  params = {
    { name = "class", type = "string" },
    { name = "field", type = "string" },
  },
  returns = "address or nil, or nil, error",
  doc = "Where a static field's value is, the same address `\"Class:Field\"` resolves to. A static field of a reference type holds a reference there, a static struct a reference to a boxed copy. nil when the class has no such field or no storage for it yet.",
}, function(class, field)
  return many(native.dotnetStaticAddress(class, field))
end)

define(dotnet, "fieldOffset", {
  params = {
    { name = "class", type = "string" },
    { name = "field", type = "string" },
  },
  returns = "integer or nil, or nil, error",
  doc = "The offset of an instance field from the start of an object of the class, inherited fields included. An auto-property's backing field is also found by the property's name. nil when there is no such field.",
}, function(class, field)
  return many(native.dotnetFieldOffset(class, field))
end)

define(dotnet, "value", {
  params = {
    { name = "base", type = "any" },
    { name = "path", type = "string", optional = true },
  },
  returns = "number, boolean, string, address or nil, or nil, error",
  doc = "Reads a value by following a path. `base` is an object address or a static field as `\"Class:Field\"`; `path` names fields by name and array elements by index, as in `\"Players[0].statLife\"` or `\".Inventory[2].Name\"`. A number, a bool, a char's code and a string's text come back as Lua values, another object as its address, null as nil, an inline struct as its address. A step that does not exist, or a null on the way, gives `ME-4105`. The path is followed again on every call, so it keeps working while the garbage collector moves objects.",
}, function(base, path)
  return many(native.dotnetValue(base, path))
end)

define(dotnet, "address", {
  params = {
    { name = "base", type = "any" },
    { name = "path", type = "string", optional = true },
  },
  returns = "address, or nil, error",
  doc = "Where the value a path reaches is stored, for `manifold.memory.read` and `write` or the address list; the path works as for `value`. Without a path it is the base itself (the object, or the static field's storage). Good until the garbage collector moves the object; follow the path again for the next use.",
}, function(base, path)
  return result(native.dotnetAddress(base, path))
end)

define(dotnet, "text", {
  params = { { name = "address", type = "address" } },
  returns = "string or nil, or nil, error",
  doc = "The text of the `System.String` object at the address, at most a million characters; nil when no string is there.",
}, function(address)
  return many(native.dotnetText(address))
end)

define(dotnet, "heap", {
  returns = "`{ objects, bytes, segments, seconds, types }`, or nil, error",
  doc = "Walks the whole GC heap and counts the objects per type: `types` lists `{ name, handle, count, bytes }`, most bytes first. The game keeps running and the walk takes a few seconds for a large heap, during which the script waits.",
}, function()
  return result(native.dotnetHeap())
end)

define(dotnet, "instances", {
  params = {
    { name = "class", type = "string|integer" },
    { name = "limit", type = "integer", optional = true },
  },
  returns = "list of addresses, or nil, error",
  doc = "The objects of exactly one class on the GC heap (objects of derived classes have another class), at most `limit` (100000 by default, 1000000 at most). The class is given by name or by its handle. Walks the whole heap like `heap`; an object found here may already be dead and not collected yet.",
}, function(class, limit)
  return result(native.dotnetInstances(class, limit))
end)

do
  local mono = area("mono", "The Mono or IL2CPP runtime of a Unity game, 64-bit and 32-bit, the same runtime Extensions > Mono / .NET Dissector reads. Manifold reads it through a small helper thread in the game that calls the runtime's own functions; these functions read the runtime's metadata and the game's memory and run none of the game's code. On Mono the one exception is `methodAddress`, which compiles a method that has not run yet. `load` reads the classes; the other functions need that and return `nil` and an `ME-4106` error before it, and `ME-4107` in a .NET game, which `manifold.dotnet` reads. A class is named `\"Namespace.Class\"`, a nested one as `classes` lists it, `\"Class\"` alone works when it is unique, and `\"Image:Namespace.Class\"` picks the assembly. A field or method is written `\"Class:Name\"`. Objects move when the garbage collector runs, so an object address is good for the moment; a path from a static field (`value`, `address`) finds the object again each time.")

  define(mono, "load", {
    returns = "true, or nil, error",
    doc = "Reads the classes of the opened process's Mono or IL2CPP runtime, unless that is done already, as Extensions > Mono / .NET Dissector does. Takes a moment for a large game. `ME-4101` when the process has no runtime, `ME-4107` when it runs .NET, `ME-4102` when a call into the game fails.",
  }, function()
    return result(native.monoLoad())
  end)

  define(mono, "unload", {
    returns = "true",
    doc = "Ends the helper in the game and forgets the classes, as `mono_shutdown` does. Nothing happens when no Mono or IL2CPP runtime is loaded.",
  }, function()
    return native.monoUnload()
  end)

  define(mono, "isLoaded", {
    returns = "boolean",
    doc = "Whether a Mono or IL2CPP runtime is loaded for the opened process.",
  }, function()
    return native.monoIsLoaded() == true
  end)

  define(mono, "status", {
    returns = "`{ loaded, detected, runtime, module, classes, pointerSize, dumper, processId, generation }`",
    doc = "Where the reader stands: `detected` says the opened process has a Mono or IL2CPP runtime (by its module name, or because it is loaded; a renamed runtime is found only by `load`), `loaded` that its classes are read. Once loaded: `runtime` is `\"mono\"` or `\"il2cpp\"`, `module` the runtime's module, `classes` how many there are, `pointerSize` 4 or 8, `dumper` whether Manifold's managed reader listed the classes (Mono) rather than the runtime's C functions, `processId` the game's process id, and `generation` grows each time the classes are read again or forgotten. A cache of class handles keyed on `processId` and `generation` is never used for the wrong game.",
  }, function()
    return native.monoStatus()
  end)

  define(mono, "classes", {
    params = { { name = "filter", type = "string", optional = true } },
    returns = "list of `{ name, namespace, image, handle, generic }`, or nil, error",
    doc = "The classes, or those whose full name contains `filter` (ignoring case). `handle` is the runtime's class pointer, `image` the assembly, `generic` marks an open generic definition (IL2CPP), which has no field offsets.",
  }, function(filter)
    return result(native.monoClasses(filter))
  end)

  define(mono, "class", {
    params = { { name = "name", type = "string" } },
    returns = "`{ name, namespace, image, parent, handle, generic, valueType, enum, fields, statics, properties, methods }` or nil, or nil, error",
    doc = "A class with the members it declares (not its parents'). `fields` lists the instance fields as `{ name, type, typeCode, offset, valueSize, typeHandle }`, the offset counted from the object's start (Mono and IL2CPP objects start with two pointers); `valueSize` and `typeHandle` are there for a value type. `statics` lists the static fields as in `statics`. `properties` lists `{ name, type, typeCode, static, getter, setter }`, `getter` and `setter` being method handles. `methods` lists `{ name, handle, token, address, returnType, static, parameters }` with `parameters` as `{ name, type }`; a property's accessors are under `properties` and constructors are left out, but `methodAddress` finds them all. `address` is there for a method that has code: on IL2CPP every method with a body, on Mono one that `methodAddress` or the game compiled before. `typeCode` is the type's MONO_TYPE code, for an enum its underlying type's. nil when no class has the name.",
  }, function(name)
    return many(native.monoClass(name))
  end)

  define(mono, "classAt", {
    params = { { name = "address", type = "address" } },
    returns = "`{ class, address, offset }` or nil, or nil, error",
    doc = "The object an address is in: its class, where it starts and the address's offset in it. An address within a few KB after an object's start finds it, the way Structure Dissect does. nil when no object is there.",
  }, function(address)
    return many(native.monoClassAt(address))
  end)

  define(mono, "fields", {
    params = { { name = "address", type = "address" } },
    returns = "list of `{ name, type, typeCode, offset, valueSize, typeHandle, declaring }`, or nil, error",
    doc = "The instance fields of the object at the address, its parents' included, sorted by offset; `declaring` is the class that declares the field. `ME-4105` when no Mono or IL2CPP object starts there.",
  }, function(address)
    return result(native.monoFields(address))
  end)

  define(mono, "fieldOffset", {
    params = {
      { name = "class", type = "string" },
      { name = "field", type = "string" },
    },
    returns = "integer or nil, or nil, error",
    doc = "The offset of an instance field from the start of an object of the class, inherited fields included. An auto-property's backing field is also found by the property's name. nil when there is no such field.",
  }, function(class, field)
    return many(native.monoFieldOffset(class, field))
  end)

  define(mono, "statics", {
    params = { { name = "class", type = "string" } },
    returns = "list of `{ name, type, typeCode, valueSize, typeHandle, address, literal }`, or nil, error",
    doc = "The static fields the class declares. `address` is where the value is stored: a reference for a reference type, the value itself for a number or a struct. A field has no `address` while its class has no static storage yet, which on IL2CPP is the case until the game first uses the class; on Mono such storage reads zero until then. Reading does not run the class's static constructor. A constant has `literal = true` and no storage. `ME-4105` when there is no such class.",
  }, function(class)
    return result(native.monoStatics(class))
  end)

  define(mono, "staticAddress", {
    params = {
      { name = "class", type = "string" },
      { name = "field", type = "string" },
    },
    returns = "address or nil, or nil, error",
    doc = "Where a static field's value is stored, as in `statics`. nil when the class has no such field, the field is a constant, or the class has no static storage yet.",
  }, function(class, field)
    return many(native.monoStaticAddress(class, field))
  end)

  define(mono, "methodAt", {
    params = { { name = "address", type = "address" } },
    returns = "`{ name, start, size }` or nil, or nil, error",
    doc = "The managed method whose code holds the address, as `\"Namespace.Class:Method\"`, with its code's start and size. nil for an address in no managed code.",
  }, function(address)
    return many(native.monoMethodAt(address))
  end)

  define(mono, "methodAddress", {
    params = {
      { name = "class", type = "string" },
      { name = "method", type = "string" },
    },
    returns = "address or nil, or nil, error",
    doc = "The code of a method, the same address `\"Class:Method\"` resolves to; with overloads, the first one. On Mono this compiles the method when it has not run yet, as `mono_getAddress` does; on IL2CPP the code is there from the start. nil when there is no such method or it has no code (an abstract method).",
  }, function(class, method)
    return many(native.monoMethodAddress(class, method))
  end)

  define(mono, "array", {
    params = { { name = "address", type = "address" } },
    returns = "`{ length, elementClass, elementType, elementSize, data, rank }` or nil, or nil, error",
    doc = "The array object that starts at the address: its element count, the elements' class and type code, the size of one element, `data` (the first element) and `rank`. nil when no array starts there.",
  }, function(address)
    return many(native.monoArray(address))
  end)

  define(mono, "text", {
    params = { { name = "address", type = "address" } },
    returns = "string or nil, or nil, error",
    doc = "The text of the `System.String` object at the address, at most a million characters; nil when no string is there.",
  }, function(address)
    return many(native.monoText(address))
  end)

  define(mono, "value", {
    params = {
      { name = "base", type = "any" },
      { name = "path", type = "string", optional = true },
    },
    returns = "number, boolean, string, address or nil, or nil, error",
    doc = "Reads a value by following a path. `base` is an object address or a static field as `\"Class:Field\"`; `path` names fields by name and array elements by index, as in `\"players[0].health\"` or `\".inventory.items[2].name\"`. A number, a bool, a char's code and a string's text come back as Lua values, another object as its address, null as nil, a struct as the address of its storage. A step that does not exist, or a null on the way, gives `ME-4105`. The path is followed again on every call, so it keeps working while the garbage collector moves objects.",
  }, function(base, path)
    return many(native.monoValue(base, path))
  end)

  define(mono, "address", {
    params = {
      { name = "base", type = "any" },
      { name = "path", type = "string", optional = true },
    },
    returns = "address, or nil, error",
    doc = "Where the value a path reaches is stored, for `manifold.memory.read` and `write` or the address list; the path works as for `value`. Without a path it is the base itself (the object, or the static field's storage). Good until the garbage collector moves the object; follow the path again for the next use.",
  }, function(base, path)
    return result(native.monoAddress(base, path))
  end)

  define(mono, "enum", {
    params = { { name = "class", type = "string" } },
    returns = "list of `{ name, value }`, or nil, error",
    doc = "The named values of an enum class, in declaration order. `ME-4105` when there is no such class or it is no enum.",
  }, function(class)
    return result(native.monoEnum(class))
  end)
end

do
  local unity = area("unity", "Unity objects of a Mono or IL2CPP game, 64-bit and 32-bit: scenes, game objects, their components and transforms, the same ones Extensions > Mono / .NET Dissector's scene explorer shows. Unlike `manifold.mono` these functions run the game's own code on its main thread, through Manifold's agent (Mono) or a small stub on a per-frame Unity method (IL2CPP), so they need `manifold.mono.load()`, a game that renders frames, and the user's consent: until the user turns the scene explorer on or says yes to `requestAccess`, they return `nil` and an `ME-4110` error. An answer takes a few frames. In a thread from `createThread` a call waits without blocking the program; outside one it blocks until the game answers or 120 s have passed, and in a timer, hotkey or event handler it raises `ME-7007`, as the handler's time limit cannot stop it. `ME-4109` means the game did not answer the request, `ME-4102` that a call into the game failed. Objects are addresses, so `manifold.mono.fields` and Structure Dissect read them. Only objects these functions handed out can be passed back to them (`ME-4108` otherwise, also for an address from a scan); they stay held, so the game does not free them, until `release`, until Runtime > Shut Down, or until the process closes. Once scripts hold 20,000 objects, further requests are refused with `ME-4108` until `release`.")

  local function waiting(path)
    local problem = native.unityCanWait()
    if problem then
      misuse(path .. ": " .. problem)
    end
  end

  define(unity, "requestAccess", {
    returns = "true, or nil, error",
    doc = "Asks the user whether Manifold may call into the game, as the scene explorer's switch does, unless that is allowed already. `ME-4110` when the user says no.",
  }, function()
    waiting("manifold.unity.requestAccess")
    return result(native.unityRequestAccess())
  end)

  define(unity, "isReady", {
    returns = "boolean",
    doc = "Whether the game answers: puts the agent or stub in place when it is not yet, and waits for the game's frame callback to run. When it is `false`, the other functions return the reason.",
  }, function()
    waiting("manifold.unity.isReady")
    return native.unityReady() == true
  end)

  define(unity, "version", {
    returns = "string or nil, or nil, error",
    doc = "The game's Unity version, `Application.unityVersion`. nil when the game's build leaves it out.",
  }, function()
    waiting("manifold.unity.version")
    return many(native.unityVersion())
  end)

  define(unity, "scenes", {
    returns = "list of `{ handle, name, buildIndex, rootCount, loaded, active, dontDestroy }`, or nil, error",
    doc = "The loaded scenes, and last the DontDestroyOnLoad scene (`dontDestroy = true`), which holds the objects that live across scene loads. `rootCount` is missing while it is not known; `roots` gives it.",
  }, function()
    waiting("manifold.unity.scenes")
    return result(native.unityScenes())
  end)

  define(unity, "roots", {
    params = { { name = "scene", type = "integer|table" } },
    returns = "list of `{ object, transform, name, active, childCount }`, or nil, error",
    doc = "The top-level game objects of a scene, given by its handle or as an entry of `scenes` (the DontDestroyOnLoad scene only that way). `object` is the GameObject, `transform` its Transform, `active` whether it is active in the hierarchy. At most 20,000 of them.",
  }, function(scene)
    waiting("manifold.unity.roots")
    if type(scene) == "table" then
      if scene.dontDestroy then
        return result(native.unityRoots(0, true))
      end
      if not isInteger(scene.handle) then
        misuse("manifold.unity.roots: scene.handle must be an integer, got " .. kindOf(scene.handle))
      end
      return result(native.unityRoots(math.tointeger(scene.handle), false))
    end
    return result(native.unityRoots(math.tointeger(scene), false))
  end)

  define(unity, "children", {
    params = { { name = "object", type = "integer" } },
    returns = "list of `{ object, transform, name, active, childCount }`, or nil, error",
    doc = "The child game objects of a GameObject or a Transform, as `roots` lists them.",
  }, function(object)
    waiting("manifold.unity.children")
    return result(native.unityChildren(math.tointeger(object)))
  end)

  define(unity, "find", {
    params = {
      { name = "class", type = "string" },
      { name = "options", type = "table", optional = true, keys = { name = "string", hidden = "boolean", limit = "integer" } },
    },
    returns = "list of `{ object, name, class }`, or nil, error",
    doc = "The objects of a class, as the scene explorer's Objects tab finds them: Unity classes (`\"UnityEngine.Camera\"`, a game's `MonoBehaviour`) through `FindObjectsOfType`, other classes by scanning the game's memory for them. `options.name` keeps the objects whose name contains it (ignoring case), `options.hidden` also finds inactive objects and assets, and `options.limit` (1000 by default, at most 5000) caps the list. Objects found by scanning memory are not held, so the other functions here refuse them; `manifold.mono` reads them.",
  }, function(class, options)
    waiting("manifold.unity.find")
    options = options or {}
    local limit = options.limit and math.tointeger(options.limit) or 1000
    if limit < 1 or limit > 5000 then
      misuse("manifold.unity.find: options.limit must be between 1 and 5000, got " .. tostring(limit))
    end
    return result(native.unityFind(class, options.name, options.hidden == true, limit))
  end)

  define(unity, "gameObject", {
    params = { { name = "object", type = "integer" } },
    returns = "`{ object, name, active, activeSelf, layer, tag, scene, parent, childCount, transform, children, components }`, or nil, error",
    doc = "A GameObject, or the GameObject of a component (a Transform or a script). `active` is whether it is active in the hierarchy, `activeSelf` its own switch, `parent` the parent GameObject (missing at the top). `transform` is `{ object, position, localPosition, rotation, scale }` with vectors as `{ x, y, z }`: `position` in the world, the rest local, `rotation` as Euler angles in degrees. `children` lists `{ object, name }` (the first 500), `components` lists `{ object, class, enabled }`, `enabled` only for a component that can be switched off.",
  }, function(object)
    waiting("manifold.unity.gameObject")
    return result(native.unityGameObject(math.tointeger(object)))
  end)

  define(unity, "transform", {
    params = { { name = "object", type = "integer" } },
    returns = "`{ object, position, localPosition, rotation, scale, parent, childCount }`, or nil, error",
    doc = "The Transform of a GameObject or a component, as in `gameObject`, with the parent GameObject and the child count.",
  }, function(object)
    waiting("manifold.unity.transform")
    local info, code, message = native.unityGameObject(math.tointeger(object))
    if info == nil then
      return result(nil, code, message)
    end
    local transform = info.transform
    transform.parent = info.parent
    transform.childCount = info.childCount
    return transform
  end)

  define(unity, "component", {
    params = {
      { name = "object", type = "integer" },
      { name = "class", type = "string" },
    },
    returns = "object or nil, or nil, error",
    doc = "The first component of a GameObject (or of a component's GameObject) whose class is `class`, given with or without its namespace. Only the exact class matches, not a class it derives from. nil when there is none.",
  }, function(object, class)
    waiting("manifold.unity.component")
    local info, code, message = native.unityGameObject(math.tointeger(object))
    if info == nil then
      return result(nil, code, message)
    end
    for _, component in ipairs(info.components) do
      local name = component.class
      if name == class or name:match("([^%.]+)$") == class then
        return component.object
      end
    end
    return nil
  end)

  define(unity, "release", {
    returns = "true, or nil, error",
    doc = "Lets go of every object these functions handed out, so the game may free them again; afterwards they cannot be passed back. The scene explorer's own objects stay.",
  }, function()
    waiting("manifold.unity.release")
    return result(native.unityRelease())
  end)
end

local doc = area("doc", "The documentation behind completion, signature help, hover tooltips and the docs panel. Manifold, Cheat Engine and Lua functions are documented already. A module documents its own functions with `register`, or writes LuaLS annotations (`---@param name type`) above them and calls `registerModule`. A script never replaces Manifold's own documentation.")

define(doc, "register", {
  params = {
    { name = "target", type = "function|string" },
    { name = "spec", type = "table", keys = DOC_SPEC },
  },
  returns = "true, or nil, error",
  doc = "Documents a function, or a name such as `\"MyModule.run\"`. `spec.doc` is the text, `spec.params` a list of `{ name, type, optional, doc, oneOf }`, `spec.returns` what comes back and `spec.overloads` more `{ params, returns }`. A function without `spec.path` is documented wherever the help reaches it.",
}, function(target, spec)
  return docResult(native.docRegister(target, spec))
end)

define(doc, "registerModule", {
  params = {
    { name = "path", type = "string" },
    { name = "module", type = "table" },
    { name = "options", type = "table", optional = true, keys = { doc = "string" } },
  },
  returns = "number of registered functions, or nil, error",
  doc = "Documents every function of a module table under `path` (such as `\"ManifoldGodot\"`), from the LuaLS annotations above each function, or its parameter names when it has none. `options.doc` describes the module. Call it again after adding functions.",
}, function(path, module, options)
  return docResult(native.docRegisterModule(path, module, options))
end)

define(doc, "inherit", {
  params = {
    { name = "target", type = "function" },
    { name = "source", type = "function|string" },
  },
  returns = "true, or nil, error",
  doc = "Gives a wrapper the documentation of what it wraps, so a `function(...)` wrapper keeps the parameters and text of the original in the help.",
}, function(target, source)
  return docResult(native.docInherit(target, source))
end)

define(doc, "unregister", {
  params = { { name = "target", type = "function|string" } },
  returns = "true, or nil, error",
  doc = "Removes documentation that a script registered. Manifold's, Cheat Engine's and Lua's own documentation stays.",
}, function(target)
  return docResult(native.docUnregister(target))
end)

define(doc, "entry", {
  params = { { name = "target", type = "function|string" } },
  returns = "`{ path, name, kind, origin, summary, text, signatures, … }`, or nil, error",
  doc = "The documentation of a function or name, as the help shows it. `signatures` is a list of `{ text, params, returns }`; each param is `{ name, type, text, optional, variadic, choices }`. Without documentation the error is `ME-7008`.",
}, function(target)
  return docResult(native.docEntry(target))
end)

define(doc, "find", {
  params = {
    { name = "query", type = "string" },
    { name = "options", type = "table", optional = true, keys = { limit = "integer", kind = "string" } },
  },
  returns = "list of `{ path, kind, summary }`",
  doc = "Searches names and texts, best matches first. `options.limit` (default 50) caps the list; `options.kind` keeps one kind, such as `\"function\"` or `\"table\"`.",
}, function(query, options)
  options = options or EMPTY
  if options.limit ~= nil and options.limit < 0 then
    misuse("manifold.doc.find: options.limit must be 0 or more")
  end
  return docResult(native.docFind(query, options.limit or 50, options.kind or ""))
end)

define(doc, "annotations", {
  params = { { name = "fn", type = "function" } },
  returns = "`{ … }` like `entry`, or nil, error",
  doc = "Reads the LuaLS annotations above a function's definition without registering anything.",
}, function(fn)
  return docResult(native.docAnnotations(fn))
end)

define(doc, "markdown", {
  params = { { name = "prefix", type = "string" } },
  returns = "string, or nil, error",
  doc = "Markdown tables of everything documented under `prefix`, the way Docs/MANIFOLD-API.md is written.",
}, function(prefix)
  return docResult(native.docMarkdown(prefix))
end)

constant("apiVersion", API_VERSION, "The API version, an integer. It grows when functions are added; names keep their meaning.")
constant("version", native.version(), "The program version, such as `\"1.0.0\"`.", "string")

do
  local path = "manifold.has"
  local spec = {
    params = { { name = "name", type = "string" } },
    returns = "boolean",
    doc = "Whether the API has a name, such as `\"log.channel\"`, `\"memory\"` or `\"apiVersion\"`. Use it instead of reading a name that may not exist, which raises.",
  }
  bind(manifold, path, rootMembers, "has", spec, function(name)
    local short = name:gsub("^manifold%.", "")
    if entries[short] or short == "has" then
      return true
    end
    for _, section in ipairs(areas) do
      if section.name == short then
        return true
      end
    end
    return false
  end)
end

local ui = area("ui", "Windows, dialogs, notices, menu entries, toolbar buttons and status entries that Manifold draws itself, in its own look. A script describes what it wants (a window with a row of buttons, a table, a canvas) and keeps the handles it gets back; Manifold draws them every frame and calls the script's handlers when something happens. Colours are theme names (`accent`, `warning`, `muted`, ...), icons are Font Awesome names (`map-marker-alt`, `play`, ...). Everything a script made belongs to that script: when the same script runs again, its old windows, entries, notices and dialogs go away first.")

local function subarea(parent, name, summary)
  local path = parent.path .. "." .. name
  local proxy, members = strict(path)
  local section = { path = path, name = name, proxy = proxy, members = members }
  rawset(parent.members, name, proxy)
  native.docDefine(nil, path, { kind = "table", doc = summary })
  return section
end

local UI_COLORS = {
  "accent", "accentHovered", "success", "warning", "error", "text", "label", "muted", "changed",
  "page", "card", "cardBorder", "surface", "border", "rowSeparator", "frame", "button", "popup", "sidebar", "titleBar",
  "addressText", "bytesText", "codeKeyword", "codeRegister", "codeNumber", "codeString", "codeComment", "codeUserComment", "codeSection", "codeLabel",
  "flowJump", "flowCall", "flowReturn", "breakpoint", "currentLine", "shadow",
}
local UI_COLOR_SET = {}
for _, name in ipairs(UI_COLORS) do
  UI_COLOR_SET[name:lower()] = true
end

local UI_HANDLER_BITS = { onClick = 1, onChange = 2, onSelect = 4, onActivate = 8, onMenu = 16, onHover = 32, onSubmit = 64, onClose = 128, onView = 256, onKey = 512 }
local UI_EVENTS = { click = "onClick", change = "onChange", select = "onSelect", activate = "onActivate", menu = "onMenu", hover = "onHover", submit = "onSubmit", close = "onClose", view = "onView", key = "onKey", reload = "onFormReload" }

local COMMON_KEYS = { visible = "boolean", enabled = "boolean", tooltip = "string", width = "number", height = "number", minWidth = "number", maxWidth = "number" }

local function withCommon(keys)
  local all = {}
  for key, kind in pairs(COMMON_KEYS) do
    all[key] = kind
  end
  for key, kind in pairs(keys) do
    all[key] = kind
  end
  return all
end

local WIDGET_KEYS = {
  row = withCommon({ align = "string", gap = "number", wrap = "boolean" }),
  column = withCommon({ gap = "number", scroll = "boolean", labelPosition = "string" }),
  grid = withCommon({ columns = "integer" }),
  section = withCommon({ title = "string", icon = "string", badge = "string", collapsible = "boolean", open = "boolean", gap = "number", labelPosition = "string" }),
  tabs = withCommon({}),
  tab = withCommon({ title = "string", icon = "string", gap = "number", scroll = "boolean", labelPosition = "string" }),
  split = withCommon({ vertical = "boolean", ratio = "number", labelPosition = "string" }),
  text = withCommon({ text = "string", color = "string", wrap = "boolean", mono = "boolean", align = "string", size = "number", bold = "boolean", overflow = "string" }),
  heading = withCommon({ text = "string", icon = "string", color = "string", align = "string", size = "number", overflow = "string" }),
  separator = withCommon({ text = "string" }),
  spacer = withCommon({}),
  button = withCommon({ text = "string", icon = "string", style = "string", shortcut = "string", hotkey = "string", confirm = "string", onClick = "function" }),
  checkbox = withCommon({ label = "string", value = "boolean", style = "string", hotkey = "string", onChange = "function" }),
  input = withCommon({ label = "string", value = "string", hint = "string", multiline = "boolean", password = "boolean", readOnly = "boolean", maxLength = "integer", focus = "boolean", labelPosition = "string", onChange = "function", onSubmit = "function" }),
  number = withCommon({ label = "string", value = "number", min = "number", max = "number", step = "number", integer = "boolean", hex = "boolean", format = "string", focus = "boolean", labelPosition = "string", hotkeyIncrease = "string", hotkeyDecrease = "string", hotkeyStep = "number", onChange = "function" }),
  slider = withCommon({ label = "string", value = "number", min = "number", max = "number", step = "number", integer = "boolean", format = "string", labelPosition = "string", hotkeyIncrease = "string", hotkeyDecrease = "string", hotkeyStep = "number", onChange = "function" }),
  combo = withCommon({ label = "string", items = "table", value = "choice", multi = "boolean", hint = "string", labelPosition = "string", hotkeyNext = "string", hotkeyPrevious = "string", onChange = "function" }),
  radio = withCommon({ label = "string", items = "table", value = "integer", horizontal = "boolean", labelPosition = "string", hotkeyNext = "string", hotkeyPrevious = "string", onChange = "function" }),
  color = withCommon({ label = "string", value = "string", alpha = "boolean", labelPosition = "string", onChange = "function" }),
  table = withCommon({ columns = "table", rows = "table", value = "integer", menu = "table", onSelect = "function", onActivate = "function", onMenu = "function" }),
  tree = withCommon({ items = "table", value = "string", menu = "table", onSelect = "function", onActivate = "function", onMenu = "function" }),
  progress = withCommon({ value = "number", text = "string" }),
  image = withCommon({ image = "table" }),
  canvas = withCommon({ background = "string", zoom = "boolean", menu = "table", onClick = "function", onHover = "function", onMenu = "function", onView = "function", onKey = "function" }),
}
local WIDGET_KINDS = {}
for kind in pairs(WIDGET_KEYS) do
  WIDGET_KINDS[#WIDGET_KINDS + 1] = kind
end
table.sort(WIDGET_KINDS)
local CONTAINERS = { row = true, column = true, grid = true, section = true, tabs = true, tab = true, split = true }
local BUTTON_STYLES = { default = true, accent = true, danger = true }
local ROW_ALIGNS = { left = true, center = true, right = true }

local DRAW_KEYS = {
  line = { kind = true, x = true, y = true, x2 = true, y2 = true, color = true, thickness = true },
  rect = { kind = true, x = true, y = true, width = true, height = true, x2 = true, y2 = true, color = true, filled = true, rounding = true, thickness = true },
  circle = { kind = true, x = true, y = true, radius = true, color = true, filled = true, thickness = true },
  polygon = { kind = true, points = true, color = true, filled = true, thickness = true },
  text = { kind = true, x = true, y = true, text = true, color = true, size = true },
  image = { kind = true, image = true, x = true, y = true, width = true, height = true, x2 = true, y2 = true },
}

local uiEntries = {}
local uiOwned = {}
local imageIds = setmetatable({}, { __mode = "k" })

-- ∑ a live reload runs from the program, not from the script: what it makes
-- (modal windows, pictures) belongs to the form's script all the same, so
-- running the script again removes it. ownerSource(true, source) makes
-- `source` the owner until ownerSource(true, nil) (see reloadForm). The
-- override lives in a block: the main chunk is at Lua's 200 locals.
local ownerSource
do
  local override
  ownerSource = function(set, owner)
    if set then
      override = owner
      return
    end
    if override then
      return override
    end
    local info = callerFrame()
    return info and info.source or ""
  end
end

local function remember(owner, key, remove)
  local list = uiOwned[owner]
  if not list then
    list = {}
    uiOwned[owner] = list
  end
  list[key] = remove
end

local function forget(owner, key)
  local list = uiOwned[owner]
  if list then
    list[key] = nil
  end
end

local function gone(what)
  return nil, makeError("ME-7010", "The " .. what .. " is gone")
end

local function checkColor(path, name, value)
  if value == nil then
    return
  end
  if not UI_COLOR_SET[value:lower()] and not value:match("^#%x%x%x%x%x%x$") and not value:match("^#%x%x%x%x%x%x%x%x$") then
    misuse(("%s: %s %q is no theme colour (%s) and no #RRGGBB or #RRGGBBAA"):format(path, name, value, table.concat(UI_COLORS, ", ")))
  end
end

local function checkIcon(path, value)
  if value ~= nil and value ~= "" and not native.uiIsIcon(value) then
    local near = native.uiIcons(value:sub(1, math.min(#value, 4)))
    local hint = #near > 0 and (" (similar: " .. table.concat(near, ", ", 1, math.min(#near, 6)) .. ")") or ""
    misuse(("%s: icon %q is no Font Awesome icon%s; manifold.ui.theme.icons lists them"):format(path, value, hint))
  end
end

local function checkOptions(path, keys, options)
  if options == nil then
    return {}
  end
  if type(options) ~= "table" then
    misuse(("%s: options must be a table, got %s"):format(path, kindOf(options)))
  end
  local names = nil
  for key, value in pairs(options) do
    local kind = type(key) == "string" and keys[key]
    if not kind then
      names = names or table.concat(sortedNames(keys), ", ")
      misuse(("%s: options.%s is not an option (known options: %s)"):format(path, tostring(key), names))
    end
    if not CHECKS[kind](value) then
      misuse(("%s: options.%s must be %s, got %s"):format(path, key, NOUNS[kind], kindOf(value)))
    end
  end
  checkColor(path, "options.color", options.color)
  checkColor(path, "options.background", options.background)
  checkIcon(path, options.icon)
  if options.style ~= nil and keys == WIDGET_KEYS.checkbox then
    if options.style ~= "checkbox" and options.style ~= "switch" then
      misuse(('%s: options.style must be "checkbox" or "switch", got %q'):format(path, options.style))
    end
  elseif options.style ~= nil and not BUTTON_STYLES[options.style] then
    misuse(('%s: options.style must be one of "default", "accent", "danger", got %q'):format(path, options.style))
  end
  for _, key in ipairs({ "hotkey", "hotkeyIncrease", "hotkeyDecrease", "hotkeyNext", "hotkeyPrevious" }) do
    local text = options[key]
    if text ~= nil and text ~= "" and not native.uiHotkeyText(text) then
      misuse(('%s: options.%s %q names no key; write it like "F1", "Ctrl+F2" or "Shift+Num 1"'):format(path, key, text))
    end
  end
  if options.hotkeyStep ~= nil and options.hotkeyStep <= 0 then
    misuse(("%s: options.hotkeyStep must be above 0, got %s"):format(path, tostring(options.hotkeyStep)))
  end
  if options.labelPosition ~= nil and options.labelPosition ~= "left" and options.labelPosition ~= "above" and options.labelPosition ~= "right" then
    misuse(('%s: options.labelPosition must be "left", "above" or "right", got %q'):format(path, options.labelPosition))
  end
  if options.align ~= nil and not ROW_ALIGNS[options.align] then
    misuse(('%s: options.align must be one of "left", "center", "right", got %q'):format(path, options.align))
  end
  if options.columns ~= nil and keys.columns == "integer" and (options.columns < 1 or options.columns > 16) then
    misuse(("%s: options.columns must be 1 to 16, got %d"):format(path, options.columns))
  end
  if keys.alpha and options.value ~= nil then
    checkColor(path, "options.value", options.value)
  end
  return options
end

local function handlerBits(options)
  local bits = 0
  for name, bit in pairs(UI_HANDLER_BITS) do
    if options[name] ~= nil then
      bits = bits | bit
    end
  end
  return bits
end

local function props(options)
  local copy = {}
  for key, value in pairs(options) do
    if type(value) ~= "function" then
      copy[key] = value
    end
  end
  if options.image ~= nil then
    copy.image = imageIds[options.image]
    if not copy.image then
      misuse("options.image must be an image from manifold.ui.image.load")
    end
  end
  copy.handlers = handlerBits(options)
  return copy
end

local function keepHandlers(entry, options)
  for name in pairs(UI_HANDLER_BITS) do
    if options[name] ~= nil then
      entry[name] = options[name]
    end
  end
end

local function dropEntry(id)
  local entry = uiEntries[id]
  if not entry then
    return
  end
  uiEntries[id] = nil
  for child in pairs(entry.children) do
    dropEntry(child)
  end
  local parent = entry.parent and uiEntries[entry.parent]
  if parent then
    parent.children[id] = nil
  end
end

local widgetObject

local function addTo(path, parentEntry, kind, options)
  if not WIDGET_KEYS[kind] then
    misuse(('%s: argument 1 (kind) must be one of "%s", got %q'):format(path, table.concat(WIDGET_KINDS, '", "'), kind))
  end
  if parentEntry.kind ~= "window" and not CONTAINERS[parentEntry.kind] then
    misuse(("%s: a %s holds no widgets; add to a window, row, column, grid, section, tab or split"):format(path, parentEntry.kind))
  end
  if parentEntry.kind == "tabs" and kind ~= "tab" then
    misuse(path .. ": tabs hold tab widgets only")
  end
  if kind == "tab" and parentEntry.kind ~= "tabs" then
    misuse(path .. ": a tab goes into a tabs widget")
  end
  options = checkOptions(path .. "(" .. kind .. ")", WIDGET_KEYS[kind], options)
  if not native.uiExists(parentEntry.id) then
    return gone(parentEntry.kind)
  end
  local id, code, message = native.uiCreate(kind, parentEntry.id, parentEntry.owner, props(options))
  if not id then
    return result(nil, code, message)
  end
  local entry = { id = id, kind = kind, owner = parentEntry.owner, parent = parentEntry.id, children = {} }
  keepHandlers(entry, options)
  uiEntries[id] = entry
  parentEntry.children[id] = true
  entry.handle = widgetObject(entry)
  return entry.handle
end

local function liveEntry(entry)
  return uiEntries[entry.id] == entry and native.uiExists(entry.id)
end

local function updateEntry(path, entry, keys, options)
  options = checkOptions(path, keys, options)
  if not liveEntry(entry) then
    return gone(entry.kind)
  end
  keepHandlers(entry, options)
  local copy = props(options)
  local bits = 0
  for name, bit in pairs(UI_HANDLER_BITS) do
    if entry[name] ~= nil then
      bits = bits | bit
    end
  end
  copy.handlers = bits
  return result(native.uiUpdate(entry.id, copy))
end

local WIDGET_DOC = "manifold.ui.window.Widget."

widgetObject = function(entry)
  local prefix = ("widget(%s %d)"):format(entry.kind, entry.id)
  local proxy, members = strict(prefix)
  local function method(name, spec, body)
    bind(proxy, prefix .. "." .. name, members, name, spec, body, WIDGET_DOC .. name)
  end
  method("add", { params = { { name = "kind", type = "string" }, { name = "options", type = "table", optional = true } } }, function(kind, options)
    return addTo(prefix .. ".add", entry, kind, options)
  end)
  method("clear", {}, function()
    if not liveEntry(entry) then
      return gone(entry.kind)
    end
    for child in pairs(entry.children) do
      dropEntry(child)
    end
    entry.children = {}
    return result(native.uiClear(entry.id))
  end)
  method("remove", {}, function()
    if uiEntries[entry.id] ~= entry then
      return false
    end
    dropEntry(entry.id)
    return native.uiRemove(entry.id)
  end)
  method("update", { params = { { name = "options", type = "table" } } }, function(options)
    return updateEntry(prefix .. ".update", entry, WIDGET_KEYS[entry.kind], options)
  end)
  method("get", {}, function()
    if not liveEntry(entry) then
      return gone(entry.kind)
    end
    return native.uiGet(entry.id)
  end)
  method("set", { params = { { name = "value", type = "any", optional = true } } }, function(value)
    if not liveEntry(entry) then
      return gone(entry.kind)
    end
    return result(native.uiSet(entry.id, value))
  end)
  method("draw", { params = { { name = "drawings", type = "table" }, { name = "options", type = "table", optional = true, keys = { append = "boolean" } } } }, function(drawings, options)
    if entry.kind ~= "canvas" then
      misuse(prefix .. ".draw: only a canvas draws")
    end
    if not liveEntry(entry) then
      return gone("canvas")
    end
    local prepared = {}
    for index, drawing in ipairs(drawings) do
      if type(drawing) ~= "table" then
        misuse(("%s.draw: drawing %d must be a table, got %s"):format(prefix, index, kindOf(drawing)))
      end
      local allowed = DRAW_KEYS[drawing.kind]
      if not allowed then
        misuse(('%s.draw: drawing %d: kind must be one of "circle", "image", "line", "polygon", "rect", "text", got %s'):format(prefix, index, tostring(drawing.kind)))
      end
      for key in pairs(drawing) do
        if not allowed[key] then
          misuse(("%s.draw: drawing %d (%s) has no %s"):format(prefix, index, drawing.kind, tostring(key)))
        end
      end
      if drawing.color ~= nil then
        checkColor(prefix .. ".draw", "drawing " .. index .. " color", drawing.color)
      end
      if drawing.kind == "image" then
        local copy = {}
        for key, value in pairs(drawing) do
          copy[key] = value
        end
        copy.image = imageIds[drawing.image]
        if not copy.image then
          misuse(("%s.draw: drawing %d needs an image from manifold.ui.image.load"):format(prefix, index))
        end
        drawing = copy
      end
      prepared[index] = drawing
    end
    return result(native.uiDraw(entry.id, prepared, options and options.append))
  end)
  -- ∑ a table's rows and a combo's, radio's or tree's items, to read and to change one at a time
  local function rowsOf(name)
    if entry.kind ~= "table" then
      misuse(("%s.%s: only a table has rows"):format(prefix, name))
    end
    if not liveEntry(entry) then
      return nil
    end
    return (native.uiRows(entry.id))
  end
  local function rowIndex(name, rows, row, past)
    if math.type(row) ~= "integer" or row < 1 or row > #rows + (past and 1 or 0) then
      misuse(("%s.%s: row must be 1 to %d, got %s"):format(prefix, name, #rows + (past and 1 or 0), tostring(row)))
    end
  end
  local function cellsOf(name, cells)
    local copy = {}
    for index, cell in ipairs(cells) do
      if type(cell) ~= "string" and type(cell) ~= "number" and type(cell) ~= "boolean" then
        misuse(("%s.%s: cell %d must be a string, number or boolean, got %s"):format(prefix, name, index, kindOf(cell)))
      end
      copy[index] = tostring(cell)
    end
    return copy
  end
  method("getRows", {}, function()
    local rows = rowsOf("getRows")
    if not rows then
      return gone("table")
    end
    local _, columns = native.uiRows(entry.id)
    return rows, columns
  end)
  method("getRow", { params = { { name = "row", type = "integer", optional = true } } }, function(row)
    local rows = rowsOf("getRow")
    if not rows then
      return gone("table")
    end
    row = row or native.uiGet(entry.id)
    if row == nil then
      return nil
    end
    return rows[row]
  end)
  method("addRow", { params = { { name = "cells", type = "table" }, { name = "row", type = "integer", optional = true } } }, function(cells, row)
    local rows = rowsOf("addRow")
    if not rows then
      return gone("table")
    end
    row = row or #rows + 1
    rowIndex("addRow", rows, row, true)
    if #rows >= 100000 then
      -- full: the native side keeps the first 100000 rows (kMaxItems), one more would drop the last one unseen
      return false
    end
    table.insert(rows, row, cellsOf("addRow", cells))
    -- the selected row stays selected: a row inserted above it moves it down
    local selected = native.uiGet(entry.id)
    local update = { rows = rows }
    if selected ~= nil and row <= selected then
      update.value = selected + 1
    end
    return updateEntry(prefix .. ".addRow", entry, WIDGET_KEYS.table, update)
  end)
  method("setRow", { params = { { name = "row", type = "integer" }, { name = "cells", type = "table" } } }, function(row, cells)
    local rows = rowsOf("setRow")
    if not rows then
      return gone("table")
    end
    rowIndex("setRow", rows, row)
    rows[row] = cellsOf("setRow", cells)
    return updateEntry(prefix .. ".setRow", entry, WIDGET_KEYS.table, { rows = rows })
  end)
  method("removeRow", { params = { { name = "row", type = "integer" } } }, function(row)
    local rows = rowsOf("removeRow")
    if not rows then
      return gone("table")
    end
    rowIndex("removeRow", rows, row)
    table.remove(rows, row)
    -- the selection stays on its row: one above it moves it up, and removing the selected row clears it
    local selected = native.uiGet(entry.id)
    local update = { rows = rows }
    if selected ~= nil and row == selected then
      update.value = 0
    elseif selected ~= nil and row < selected then
      update.value = selected - 1
    end
    return updateEntry(prefix .. ".removeRow", entry, WIDGET_KEYS.table, update)
  end)
  method("getItems", {}, function()
    if entry.kind ~= "combo" and entry.kind ~= "radio" and entry.kind ~= "tree" then
      misuse(prefix .. ".getItems: only a combo, radio or tree has items")
    end
    if not liveEntry(entry) then
      return gone(entry.kind)
    end
    return native.uiItems(entry.id)
  end)
  method("getView", {}, function()
    if entry.kind ~= "canvas" then
      misuse(prefix .. ".getView: only a canvas has a view")
    end
    if not liveEntry(entry) then
      return gone("canvas")
    end
    return native.uiView(entry.id)
  end)
  method("setView", { params = { { name = "view", type = "table", keys = { x = "number", y = "number", scale = "number" } } } }, function(view)
    if entry.kind ~= "canvas" then
      misuse(prefix .. ".setView: only a canvas has a view")
    end
    if not liveEntry(entry) then
      return gone("canvas")
    end
    return result(native.uiSetView(entry.id, view))
  end)
  rawset(members, "id", entry.id)
  rawset(members, "kind", entry.kind)
  return proxy
end

local WINDOW_KEYS = { icon = "string", width = "number", height = "number", open = "boolean", dock = "boolean", interval = "number", key = "string", opacity = "number", inactiveOpacity = "number", labelPosition = "string",
  minWidth = "number", minHeight = "number", maxWidth = "number", maxHeight = "number", resizable = "boolean", autoSize = "boolean", scrollbar = "boolean", topmost = "boolean", modal = "boolean",
  position = "string", x = "number", y = "number", onClose = "function", onUpdate = "function" }
local WINDOW_UPDATE_KEYS = { title = "string", icon = "string", interval = "number", opacity = "number", inactiveOpacity = "number", labelPosition = "string",
  minWidth = "number", minHeight = "number", maxWidth = "number", maxHeight = "number", resizable = "boolean", autoSize = "boolean", scrollbar = "boolean", topmost = "boolean", modal = "boolean",
  onClose = "function", onUpdate = "function" }
local WINDOW_FLAG_KEYS = { "minWidth", "minHeight", "maxWidth", "maxHeight", "resizable", "autoSize", "scrollbar", "topmost", "modal" }
local WINDOW_POSITIONS = { center = true, mouse = true }
local WINDOW_DOC = "manifold.ui.window.Window."
local windowKeys = {}

local function windowObject(entry)
  local prefix = ("window(%q)"):format(entry.title)
  local proxy, members = strict(prefix)
  local function method(name, spec, body)
    bind(proxy, prefix .. "." .. name, members, name, spec, body, WINDOW_DOC .. name)
  end
  method("add", { params = { { name = "kind", type = "string" }, { name = "options", type = "table", optional = true } } }, function(kind, options)
    return addTo(prefix .. ".add", entry, kind, options)
  end)
  method("clear", {}, function()
    if not liveEntry(entry) then
      return gone("window")
    end
    for child in pairs(entry.children) do
      dropEntry(child)
    end
    entry.children = {}
    return result(native.uiClear(entry.id))
  end)
  method("remove", {}, function()
    if uiEntries[entry.id] ~= entry then
      return false
    end
    dropEntry(entry.id)
    forget(entry.owner, entry.id)
    if entry.key and windowKeys[entry.key] == entry then
      windowKeys[entry.key] = nil
    end
    return native.uiRemove(entry.id)
  end)
  method("update", { params = { { name = "options", type = "table" } } }, function(options)
    options = checkOptions(prefix .. ".update", WINDOW_UPDATE_KEYS, options)
    if not liveEntry(entry) then
      return gone("window")
    end
    if options.onClose ~= nil then
      entry.onClose = options.onClose
    end
    if options.onUpdate ~= nil then
      entry.onUpdate = options.onUpdate
    end
    local copy = { title = options.title, icon = options.icon, interval = options.interval, opacity = options.opacity, inactiveOpacity = options.inactiveOpacity, labelPosition = options.labelPosition, handlers = entry.onClose and UI_HANDLER_BITS.onClose or 0 }
    for _, key in ipairs(WINDOW_FLAG_KEYS) do
      copy[key] = options[key]
    end
    if options.onUpdate ~= nil then
      copy.updates = true
    end
    return result(native.uiUpdate(entry.id, copy))
  end)
  method("show", {}, function()
    if not liveEntry(entry) then
      return gone("window")
    end
    return result(native.uiShow(entry.id, true, false))
  end)
  method("hide", {}, function()
    if not liveEntry(entry) then
      return gone("window")
    end
    return result(native.uiShow(entry.id, false, false))
  end)
  method("focus", {}, function()
    if not liveEntry(entry) then
      return gone("window")
    end
    return result(native.uiShow(entry.id, true, true))
  end)
  method("isOpen", {}, function()
    return liveEntry(entry) and native.uiIsOpen(entry.id)
  end)
  rawset(members, "id", entry.id)
  rawset(members, "kind", "window")
  return proxy
end

local window = subarea(ui, "window", "Tool windows that dock into the workspace like Manifold's own. A window holds widgets; containers (`row`, `column`, `grid`, `section`, `tabs` with `tab`, `split`) hold more widgets.")

define(window, "create", {
  params = {
    { name = "title", type = "string" },
    { name = "options", type = "table", optional = true, keys = WINDOW_KEYS },
  },
  returns = "window",
  doc = "Opens a window and returns its handle. Options: `icon` (Font Awesome name), `width` and `height` (the first size, in points), `open` (false creates it hidden), `dock` (false keeps it out of the dock space), `opacity` (0.1 to 1, while the window has the focus) and `inactiveOpacity` (while another window has it; default `opacity`): without them the user's window opacity settings apply, and only a floating window can be see-through, a docked one stays opaque; `onClose(window)` when the user closes it (it is hidden, not removed; `show` brings it back), `onUpdate(window)` every `interval` seconds while it is open (default every frame), and `key`: a window created with the same key replaces the earlier one, and it keeps its place, size and dock spot from one run to the next. Size and behaviour: `minWidth`, `minHeight`, `maxWidth`, `maxHeight` (points) limit what the user can drag it to, `resizable = false` fixes the size, `autoSize = true` fits the window to its widgets, `scrollbar = false` hides the scroll bar, `topmost = true` keeps a floating window above other windows (it does not dock). `modal = true` shows the window as a dialog in front of the program: the rest of the program waits until it is closed (its close button, Escape or `hide`), a modal opened from a modal stacks on top of it, and closing one closes the ones opened from it; with `open = false` it waits for `show`. `position` places it the first time: `\"center\"` (of the main window) or `\"mouse\"`; `x` and `y` (points from the main window's corner) place it exactly.",
}, function(title, options)
  options = options or {}
  checkIcon("manifold.ui.window.create", options.icon)
  local owner = ownerSource()
  if options.key and windowKeys[options.key] then
    local earlier = windowKeys[options.key]
    if uiEntries[earlier.id] == earlier then
      earlier.handle.remove()
    end
  end
  if options.position ~= nil and not WINDOW_POSITIONS[options.position] then
    misuse(('manifold.ui.window.create: options.position must be "center" or "mouse", got %q'):format(options.position))
  end
  local props = {
    title = title,
    icon = options.icon,
    width = options.width,
    height = options.height,
    dock = options.dock,
    interval = options.interval,
    opacity = options.opacity,
    inactiveOpacity = options.inactiveOpacity,
    labelPosition = options.labelPosition,
    updates = options.onUpdate ~= nil,
    handlers = options.onClose and UI_HANDLER_BITS.onClose or 0,
    key = options.key,
    position = options.position,
    x = options.x,
    y = options.y,
  }
  for _, key in ipairs(WINDOW_FLAG_KEYS) do
    props[key] = options[key]
  end
  local id = native.uiCreate("window", 0, owner, props)
  if options.open == false then
    native.uiShow(id, false, false)
  end
  local entry = { id = id, kind = "window", owner = owner, children = {}, title = title, key = options.key, onClose = options.onClose, onUpdate = options.onUpdate }
  uiEntries[id] = entry
  entry.handle = windowObject(entry)
  if options.key then
    windowKeys[options.key] = entry
  end
  remember(owner, id, entry.handle.remove)
  return entry.handle
end)

native.docDefine(nil, "manifold.ui.window.Window", {
  kind = "class",
  title = "Window objects",
  doc = "`manifold.ui.window.create` returns a window object: dot calls only, read-only, unknown names raise. A call on a window that is gone (removed, or its script ran again) returns `nil, error` with code `ME-7010`.",
})
local WINDOW_METHOD_DOCS = {
  add = { params = { { name = "kind", type = "string" }, { name = "options", type = "table", optional = true } }, returns = "widget", doc = "Adds a widget at the end of the window and returns its handle. `kind` is one of `row`, `column`, `grid`, `section`, `tabs`, `split`, `text`, `heading`, `separator`, `spacer`, `button`, `checkbox`, `input`, `number`, `slider`, `combo`, `radio`, `color`, `table`, `tree`, `progress`, `image`, `canvas`; the options depend on it (see the widget object)." },
  clear = { returns = "boolean", doc = "Removes every widget of the window." },
  remove = { returns = "boolean", doc = "Removes the window and its widgets for good." },
  update = { params = { { name = "options", type = "table", keys = WINDOW_UPDATE_KEYS } }, returns = "boolean", doc = "Changes the title, icon, opacity (`opacity`, `inactiveOpacity`), size limits and behaviour (`minWidth`, `minHeight`, `maxWidth`, `maxHeight`, `resizable`, `autoSize`, `scrollbar`, `topmost`, `modal`), update interval or handlers." },
  show = { returns = "boolean", doc = "Shows the window again after the user or `hide` closed it." },
  hide = { returns = "boolean", doc = "Hides the window; `show` brings it back with its widgets." },
  focus = { returns = "boolean", doc = "Shows the window and brings it to the front." },
  isOpen = { returns = "boolean", doc = "Whether the window exists and is shown." },
}
for _, name in ipairs({ "add", "clear", "remove", "update", "show", "hide", "focus", "isOpen" }) do
  native.docDefine(nil, WINDOW_DOC .. name, WINDOW_METHOD_DOCS[name])
end
native.docDefine(nil, WINDOW_DOC .. "id", { kind = "field", type = "integer", doc = "The window's number." })
native.docDefine(nil, WINDOW_DOC .. "kind", { kind = "field", type = "string", doc = "Always `window`." })

native.docDefine(nil, "manifold.ui.window.Widget", {
  kind = "class",
  title = "Widget objects",
  doc = table.concat({
    "`add` returns a widget object, with the same rules as a window object. Every widget takes `visible`, `enabled`, `tooltip`, `width` and `height` (points; 0 or missing means automatic; a negative `width` fills the rest of the line); `minWidth` and `maxWidth` keep fields, buttons and lists within that range, and a text wraps at `maxWidth`. Nothing is drawn outside its place: a text, heading or button wider than its place ends in `...` and shows all of it as a tooltip; a text or heading with `overflow = \"wrap\"` breaks into lines instead (text only), `\"clip\"` is cut at the edge, `\"visible\"` keeps its own width. A window cannot be made narrower than its widgets need (their smallest sizes: a field 80 points, a button its padding and a few characters). Handlers get the widget as their last argument.",
    "- Labels of fields (`input`, `number`, `slider`, `combo`, `radio`, `color`): `labelPosition` is `left` (the default: the labels of one column, section or window share a column and the fields line up after it, and a checkbox among them lines up with the fields), `above` or `right` (after the field). Set on a window, column, section, tab or split it is the default for the fields inside. When none is set and a column is too narrow for the labels beside the fields, the labels go above them instead. A field fills the rest of its line unless it has a `width`, so no label is cut off; a negative `height` makes a table, tree, canvas, scrolling column or tab, multi-line input or section fill the height that is left.",
    "- `row`, `column`: lay out their widgets side by side or one below the other; a row's `align` (`left`, `center`, `right`) moves its widgets to that side of the line. In a row, fields, bars, cards, lists and columns without a `width` share the free width equally (a negative `width` asks for a share too), the others get what their content needs, every widget stays inside its share, a `spacer` without a width takes a share too (so what follows it goes to the right), and `wrap = true` moves a widget that does not fit to the next line instead of narrowing the widgets. `gap` (points) sets the space between the widgets of a row, column, section or tab; a column or tab with `scroll = true` scrolls inside its `height` (200).",
    "- `grid`: places its widgets in `columns` (2) cells per row, row by row. The first column fits its content and the others share the rest, so `text` then a field per row lines labels up; a field without a `label` fills its cell.",
    "- `section`: a card with `title`, `icon`, `badge`; `collapsible` lets the user fold it, `open = false` starts it folded.",
    "- `tabs` holds `tab` widgets (`title`, `icon`); `split` shows its first two widgets side by side (`vertical` stacks them) at `ratio` (0.5).",
    "- `text` (`text`, `color`, `wrap`, `mono`, `bold`, `size` in points, `align` = `left`, `center` or `right` for text that does not wrap), `heading` (`text`, `icon`, `color`, `size`, `align`), `separator` (`text` puts a caption into the line), `spacer`.",
    "- `button`: `text`, `icon` (an icon without text makes an icon button), `style` (`default`, `accent`, `danger`), `onClick(widget)`; `shortcut` (like `Ctrl+S` or `F5`) clicks it while its window has the focus, `confirm` asks that text before the click goes through; `hotkey` (like `F5` or `Ctrl+F2`) clicks it from anywhere, also while the game has the focus, as long as its window is open (not a button with `confirm`).",
    "- `checkbox` (`label`, boolean `value`; `style = \"switch\"` draws it as a switch; `hotkey` like `F1` or `Ctrl+F2` switches it from anywhere, also while the game has the focus, as long as its window is open and the box is enabled, and shows the key beside it), `input` (`label`, string `value`, `hint`, `multiline`, `password`, `readOnly`, `maxLength` in characters, `onSubmit(text, widget)` on Enter; `focus = true` puts the cursor there when the window opens, also on a `number`), `number` (`label`, `value`, `min`, `max`, `step`, `integer`, `hex`, `format` like `%.2f`; a typed value is reported when Enter is pressed or the field is left, a click on its +/- buttons at once), `slider` (`label`, `value`, `min`, `max`, `step`, `integer`, `format`; the value stays within `min` and `max`, also when typed with Ctrl+click; a `number` or `slider` takes `hotkeyIncrease` and `hotkeyDecrease`, keys that move it by `hotkeyStep` (else its `step`, else 1) from anywhere while its window is open, within `min` and `max`), `combo` (`label`, `items`, `hint` shown while nothing is chosen, `value` = the chosen item's number; with `multi = true` several items can be ticked and `value` is a list of their numbers, like `{ 1, 3 }`), `radio` (the same as `combo`, drawn as one button per item; `horizontal` puts them in one line; a `combo` or `radio` takes `hotkeyNext` and `hotkeyPrevious`, keys that choose the next or previous item, round the end), `color` (`label`, `value` = `#RRGGBB`, `alpha` for `#RRGGBBAA` with an alpha channel): all call `onChange(value, widget)`.",
    "- `table`: `columns` (titles, or `{ title, width, align }`), `rows` (lists of cells), `value` = the selected row's number, `onSelect(row, widget)`, `onActivate(row, widget)` on a double click, and `menu` (a list of entries; `-` is a separator) with `onMenu(choice, text, row, widget)`.",
    "- `tree`: `items` (`{ text, icon, id, open, children }`, or plain strings), `value` = the selected item's `id`, `onSelect(id, widget)`, `onActivate(id, widget)`, `menu` with `onMenu(choice, text, id, widget)`.",
    "- `progress` (`value` 0..1, `text`), `image` (`image` from `manifold.ui.image.load`).",
    "- `canvas`: draws what `draw` gave it on the GPU. `background` is a colour, `zoom = true` lets the user zoom with the wheel and pan by dragging; `onClick(x, y, button, widget)`, `onHover(x, y, widget)`, `onView(x, y, scale, widget)` and `menu` with `onMenu(choice, text, x, y, widget)` get canvas coordinates; `onKey(key, widget)` gets every key pressed (and repeated while held) while the canvas's window has the focus, by name: `LeftArrow`, `W`, `Space`, `Enter`, `F1`… (Escape also closes the window).",
  }, "\n"),
})
local WIDGET_METHOD_DOCS = {
  add = { params = { { name = "kind", type = "string" }, { name = "options", type = "table", optional = true } }, returns = "widget", doc = "Adds a widget to a container (`row`, `column`, `section`, `tab`, `split`; `tabs` take `tab` widgets only)." },
  clear = { returns = "boolean", doc = "Removes a container's widgets, or a canvas's drawings." },
  remove = { returns = "boolean", doc = "Removes the widget and everything in it." },
  update = { params = { { name = "options", type = "table", text = "Only the keys to change; the others keep their values." } }, returns = "boolean", doc = table.concat({
    "Changes options of the widget: the same keys `add` takes for its kind, handlers included, and nothing else (an unknown key raises and names the known ones). Keys that every widget takes: `visible`, `enabled` (false draws it dimmed and takes no input), `tooltip`, `width`, `height`, `minWidth`, `maxWidth`.",
    "By kind: a `text` or `heading` takes `text`; a `button` `text`, `icon`, `style`; a `checkbox` `label`, `value`, `style`; an `input` `label`, `value`, `hint`, `readOnly`; a `number` or `slider` `label`, `value`, `min`, `max`, `format`; a `combo` or `radio` `items` and `value` (new items keep the chosen number while it exists); a `progress` `value` (0..1) and `text`; a `table` `columns`, `rows`, `value`; a `tree` `items`, `value`; a `section` or `tab` `title`, `icon`, `badge`. A new `value` does not call `onChange`.",
    "Example: `w.speed.update({ value = 2, enabled = god.get() })`, `w.status.update({ text = \"Attached\", color = \"success\" })`.",
  }, " ") },
  get = { returns = "value", doc = "The widget's value: a checkbox's boolean, an input's text, a colour's `#RRGGBB`, a number, the chosen combo, radio or table row's number (a combo with `multi` returns the list of chosen numbers), the selected tree item's id, a progress fraction, otherwise the text. Returns nil when nothing is selected." },
  set = { params = { { name = "value", type = "any", optional = true } }, returns = "boolean", doc = "Sets the widget's value (see `get`); nil clears a selection. It does not call `onChange`." },
  draw = { params = { { name = "drawings", type = "table" }, { name = "options", type = "table", optional = true, keys = { append = "boolean" } } }, returns = "boolean", doc = "Replaces a canvas's drawings (`options.append` adds them instead). A drawing is a table with `kind`: `line` (`x`, `y`, `x2`, `y2`, `thickness`), `rect` (`x`, `y`, `width`, `height`, `filled`, `rounding`, `thickness`), `circle` (`x`, `y`, `radius`, `filled`, `thickness`), `polygon` (`points` = `{ x1, y1, x2, y2, ... }`, `filled`), `text` (`x`, `y`, `text`, `size`) or `image` (`image`, `x`, `y`, `width`, `height`); all but images take `color` (a theme name or `#RRGGBB`/`#RRGGBBAA`)." },
  getView = { returns = "table", doc = "A canvas's view `{ x, y, scale }`: the canvas point at its top left corner and the zoom." },
  setView = { params = { { name = "view", type = "table", keys = { x = "number", y = "number", scale = "number" } } }, returns = "boolean", doc = "Moves or zooms a canvas's view." },
  getRows = { returns = "table", doc = "A table's rows, each a list of its cells' texts, and as a second value the column titles. Example: `local rows, columns = w.list.getRows()`, `rows[2][1]` is the first cell of the second row." },
  getRow = { params = { { name = "row", type = "integer", optional = true, text = "The row's number; the selected row when left out." } }, returns = "table", doc = "One row of a table as a list of its cells' texts, or nil when there is no such row or nothing is selected. `w.list.getRow()` reads the selected row." },
  addRow = { params = { { name = "cells", type = "table", text = "The cells' texts; numbers and booleans are written as text." }, { name = "row", type = "integer", optional = true, text = "Where it goes; the end when left out." } }, returns = "boolean", doc = "Adds a row to a table, at the end or before `row`." },
  setRow = { params = { { name = "row", type = "integer" }, { name = "cells", type = "table" } }, returns = "boolean", doc = "Replaces a row of a table." },
  removeRow = { params = { { name = "row", type = "integer" } }, returns = "boolean", doc = "Removes a row of a table; the rows after it move up." },
  getItems = { returns = "table", doc = "A combo's or radio's items as a list of texts (`get` gives the chosen one's number), or a tree's items as tables with `id`, `text`, `icon`, `open` and `children`." },
}
for _, name in ipairs({ "add", "clear", "remove", "update", "get", "set", "draw", "getView", "setView", "getRows", "getRow", "addRow", "setRow", "removeRow", "getItems" }) do
  native.docDefine(nil, WIDGET_DOC .. name, WIDGET_METHOD_DOCS[name])
end
native.docDefine(nil, WIDGET_DOC .. "id", { kind = "field", type = "integer", doc = "The widget's number." })
native.docDefine(nil, WIDGET_DOC .. "kind", { kind = "field", type = "string", doc = "The kind it was added as." })

local form = subarea(ui, "form", "Windows described by a table, as the Form Editor (Tools > Form Editor) saves them in a `.form.lua` file. The table holds the layout and the names of the handlers; the script keeps the code and passes its handler functions in.")
-- ∑ Manifold.lua's main chunk is close to Lua's limit of 200 locals: new
-- form helpers live in tables or inside the functions that use them.
local FORM_SKIP = {
  file = { form = true, title = true, children = true, script = true, fragment = true, editor = true, modals = true },
  modal = { name = true, title = true, children = true },
  node = { kind = true, name = true, children = true, opens = true, closes = true, enabledWhen = true, record = true },
  -- the kinds a memory record can be bound to (record = "description" or id)
  bindable = { checkbox = true, button = true, number = true, slider = true, input = true, text = true, combo = true, radio = true },
}

-- ∑ enabledWhen: a widget of a form is enabled while another one says so,
-- without code. "god" (a checkbox or switch is on, a combo or radio has a
-- choice), "not god", or "mode = Multiplier, Double" (one of these items is
-- chosen). Returns the parsed rule, or nil and why not.
local function formWhen(text)
  if type(text) ~= "string" then
    return nil, "must be a string"
  end
  local negate, source, rest = text:match("^%s*(not%s+)([%a_][%w_]*)%s*(.-)%s*$")
  if not source then
    source, rest = text:match("^%s*([%a_][%w_]*)%s*(.-)%s*$")
  end
  if not source then
    return nil, 'must name a widget, like "god", "not god" or "mode = Multiplier"'
  end
  local rule = { source = source, negate = negate ~= nil }
  if rest ~= "" then
    local list = rest:match("^=%s*(.+)$")
    if not list or negate then
      return nil, 'must look like "god", "not god" or "mode = Multiplier, Double"'
    end
    rule.values = {}
    for item in list:gmatch("[^,]+") do
      rule.values[item:match("^%s*(.-)%s*$")] = true
    end
  end
  return rule
end
local formImageLoad
local callFormHandler

local FORM_VALUE_KINDS = { checkbox = true, input = true, number = true, slider = true, combo = true, radio = true, color = true, table = true, tree = true, progress = true }

local function formResolver(path, handlers)
  return function(where, key, value)
    if type(value) ~= "string" then
      misuse(("%s: %s.%s must be the name of a handler, got %s"):format(path, where, key, kindOf(value)))
    end
    if handlers == nil then
      return nil
    end
    local handler = handlers[value]
    if type(handler) ~= "function" then
      misuse(("%s: %s.%s names %q, but handlers.%s is %s"):format(path, where, key, value, value, handler == nil and "missing" or kindOf(handler)))
    end
    return handler
  end
end

local function formWindowOptions(path, spec, where, resolve, skip)
  local options = {}
  for key, value in pairs(spec) do
    if not skip[key] then
      if not WINDOW_KEYS[key] or key == "modal" then
        misuse(("%s: %s.%s is not a window option (known options: %s)"):format(path, where, tostring(key), table.concat(sortedNames(WINDOW_KEYS), ", ")))
      end
      if WINDOW_KEYS[key] == "function" then
        options[key] = resolve(where, key, value)
      else
        options[key] = value
      end
    end
  end
  if options.position ~= nil and not WINDOW_POSITIONS[options.position] then
    misuse(('%s: %s.position must be "center" or "mouse", got %s'):format(path, where, tostring(options.position)))
  end
  return options
end

local function formHeader(path, spec, handlers)
  if math.type(spec.form) ~= "integer" then
    misuse(path .. ": the table has no form = 1, so it is no form")
  end
  if spec.form > 1 then
    misuse(("%s: the form is from a newer Manifold (form = %d)"):format(path, spec.form))
  end
  if type(spec.title) ~= "string" then
    misuse(("%s: form.title must be a string, got %s"):format(path, kindOf(spec.title)))
  end
  local resolve = formResolver(path, handlers)
  return formWindowOptions(path, spec, "form", resolve, FORM_SKIP.file), resolve
end

local function formWidget(path, child, at, resolve)
  if type(child) ~= "table" then
    misuse(("%s: %s must be a table, got %s"):format(path, at, kindOf(child)))
  end
  if type(child.kind) ~= "string" then
    misuse(("%s: %s has no kind"):format(path, at))
  end
  if child.name ~= nil and (type(child.name) ~= "string" or not child.name:match("^[%a_][%w_]*$")) then
    misuse(("%s: %s.name must be a Lua name, got %s"):format(path, at, tostring(child.name)))
  end
  local label = child.name and ("%s %q"):format(child.kind, child.name) or at
  local keys = WIDGET_KEYS[child.kind]
  local copy = {}
  for key, value in pairs(child) do
    if not FORM_SKIP.node[key] then
      if keys and UI_HANDLER_BITS[key] and keys[key] then
        copy[key] = resolve(label, key, value)
      else
        copy[key] = value
      end
    end
  end
  return copy, label
end

-- ∑ The whole form is checked before a window is made or emptied, so a wrong
-- form raises without leaving half a window behind, and a live reload of a
-- wrong file keeps the window as it was.
local function checkForm(path, spec, handlers)
  local options, resolve = formHeader(path, spec, handlers)
  -- ∑ The modal forms of a form file: a list of window tables with a `name`.
  -- Each becomes a modal window that waits hidden for `show` (or a button's
  -- `opens`); `name` keys them in the third table that load and build return.
  local function formModals()
    local list = {}
    if spec.modals == nil then
      return list
    end
    if type(spec.modals) ~= "table" then
      misuse(("%s: form.modals must be a list of modal forms, got %s"):format(path, kindOf(spec.modals)))
    end
    local seen = {}
    for index, modal in ipairs(spec.modals) do
      local where = ("form.modals[%d]"):format(index)
      if type(modal) ~= "table" then
        misuse(("%s: %s must be a table, got %s"):format(path, where, kindOf(modal)))
      end
      if type(modal.name) ~= "string" or not modal.name:match("^[%a_][%w_]*$") then
        misuse(("%s: %s.name must be a Lua name, got %s"):format(path, where, tostring(modal.name)))
      end
      if seen[modal.name] then
        misuse(("%s: two modal forms are named %q"):format(path, modal.name))
      end
      seen[modal.name] = true
      if type(modal.title) ~= "string" then
        misuse(("%s: %s.title must be a string, got %s"):format(path, where, kindOf(modal.title)))
      end
      local options = formWindowOptions(path, modal, ("modal %q"):format(modal.name), resolve, FORM_SKIP.modal)
      options.modal = true
      options.open = false
      options.dock = nil
      list[#list + 1] = { name = modal.name, spec = modal, options = options, where = where }
    end
    return list
  end
  local modals = formModals()
  local modalNames = {}
  for _, modal in ipairs(modals) do
    modalNames[modal.name] = true
  end
  local names = {}
  local whens = {}
  local function walk(parentKind, list, where, depth)
    if list == nil then
      return
    end
    if type(list) ~= "table" then
      misuse(("%s: %s.children must be a list, got %s"):format(path, where, kindOf(list)))
    end
    if depth > 32 then
      misuse(path .. ": the form nests deeper than 32 levels")
    end
    for index, child in ipairs(list) do
      local copy, label = formWidget(path, child, ("%s.children[%d]"):format(where, index), resolve)
      local keys = WIDGET_KEYS[child.kind]
      if not keys then
        misuse(('%s: %s: kind must be one of "%s", got %q'):format(path, label, table.concat(WIDGET_KINDS, '", "'), child.kind))
      end
      if parentKind ~= "window" and not CONTAINERS[parentKind] then
        misuse(("%s: %s: a %s holds no widgets"):format(path, label, parentKind))
      end
      if parentKind == "tabs" and child.kind ~= "tab" then
        misuse(("%s: %s: tabs hold tab widgets only"):format(path, label))
      end
      if child.kind == "tab" and parentKind ~= "tabs" then
        misuse(("%s: %s: a tab goes into a tabs widget"):format(path, label))
      end
      if child.name then
        if names[child.name] then
          misuse(("%s: two widgets are named %q"):format(path, child.name))
        end
        names[child.name] = child
      end
      if child.enabledWhen ~= nil then
        local rule, problem = formWhen(child.enabledWhen)
        if not rule then
          misuse(("%s: %s.enabledWhen %s"):format(path, label, problem))
        end
        rule.label = label
        whens[#whens + 1] = rule
      end
      if child.record ~= nil then
        if (type(child.record) ~= "string" or child.record == "") and math.type(child.record) ~= "integer" then
          misuse(("%s: %s.record must be a memory record's description or id, got %s"):format(path, label, kindOf(child.record)))
        end
        if not FORM_SKIP.bindable[child.kind] then
          misuse(("%s: %s: a %s cannot show a memory record (a checkbox, button, number, slider, input, text, combo or radio can)"):format(path, label, child.kind))
        end
        if child.kind == "combo" and child.multi then
          misuse(("%s: %s: a combo with multi = true cannot show a memory record"):format(path, label))
        end
      end
      if child.opens ~= nil or child.closes ~= nil then
        if child.kind ~= "button" then
          misuse(("%s: %s: only a button opens or closes a window"):format(path, label))
        end
        if child.opens ~= nil and (type(child.opens) ~= "string" or not modalNames[child.opens]) then
          misuse(("%s: %s.opens must name one of the form's modals, got %s"):format(path, label, tostring(child.opens)))
        end
        if child.closes ~= nil and type(child.closes) ~= "boolean" then
          misuse(("%s: %s.closes must be a boolean, got %s"):format(path, label, kindOf(child.closes)))
        end
      end
      if child.kind == "image" and type(copy.image) == "string" then
        copy.image = nil
      end
      checkOptions(path .. "(" .. child.kind .. ")", keys, copy)
      walk(child.kind, child.children, label, depth + 1)
    end
  end
  walk("window", spec.children, "form", 1)
  for _, modal in ipairs(modals) do
    walk("window", modal.spec.children, modal.where, 1)
  end
  for _, rule in ipairs(whens) do
    local source = names[rule.source]
    if not source then
      misuse(("%s: %s.enabledWhen names %q, but no widget of the form has that name"):format(path, rule.label, rule.source))
    end
    if source.kind ~= "checkbox" and source.kind ~= "combo" and source.kind ~= "radio" then
      misuse(("%s: %s.enabledWhen names the %s %q; it must be a checkbox, combo or radio"):format(path, rule.label, source.kind, rule.source))
    end
    if rule.values and source.kind == "checkbox" then
      misuse(("%s: %s.enabledWhen: %q is a checkbox, which is on or off; leave out the \"= ...\""):format(path, rule.label, rule.source))
    end
  end
  return options, modals
end

-- `links.window` is the window the widgets go into (a button's `closes`
-- hides it), `links.modals` the form's modals by name (`opens` shows one).
local function fillForm(path, made, members, children, resolve, folder, links)
  -- `links.wiring` (shared by the form's windows) holds the enabledWhen rules
  -- by the name of the widget they listen to; `refresh(name)` applies them
  local wiring = links.wiring
  if wiring and not wiring.refresh then
    wiring.refresh = function(name)
      local list = wiring.rules[name]
      local source = rawget(members, name)
      if not list or not source then
        return
      end
      local ok, value = pcall(source.get)
      if not ok then
        return
      end
      -- the items the widget has now: the script may have changed them since the form was built
      local items = native.uiItems(source.id) or wiring.items[name] or {}
      local chosen = type(value) == "table" and value or { value }
      for _, rule in ipairs(list) do
        local on
        if rule.values then
          on = false
          for _, number in ipairs(chosen) do
            if rule.values[tostring(items[number])] or rule.values[tostring(number)] then
              on = true
            end
          end
        else
          on = value == true or (math.type(value) == "integer" and value > 0) or (type(value) == "table" and #value > 0)
        end
        if rule.negate then
          on = not on
        end
        if wiring.missing[rule.handle] then
          on = false
        end
        pcall(rule.handle.update, { enabled = on })
      end
    end

    -- ∑ record = "God Mode": the widget shows the memory record and changes
    -- it, without code. A checkbox follows whether the record is on, a
    -- button switches it, the other kinds show and write its value. The
    -- window refreshes them ten times a second while it is open; a widget
    -- whose record is not in the table is disabled until it is.
    wiring.binds = wiring.binds or {}
    wiring.missing = wiring.missing or {}
    -- a combo's or radio's items as they are now (the script may update them), else the form's
    local function itemsOf(bind)
      return bind.handle and native.uiItems(bind.handle.id) or bind.items or {}
    end
    local function shownValue(bind, value, text, entry)
      if bind.kind == "number" or bind.kind == "slider" then
        local number = type(value) == "number" and value or tonumber(text)
        -- an integer widget shows 1.5 as 2: compared unrounded, it never matched and was set again and again
        if bind.integer and math.type(number) == "float" and number == number and number > -2 ^ 63 and number < 2 ^ 63 then
          number = math.floor(number + 0.5)
        end
        return number
      end
      if bind.kind == "combo" or bind.kind == "radio" then
        -- an item names a drop-down entry by its description, or the value as shown
        for index, item in ipairs(itemsOf(bind)) do
          local named = tostring(item)
          if (entry ~= nil and named == entry) or named == text or named == tostring(value) then
            return index
          end
        end
        return nil
      end
      return text
    end
    -- a source of enabledWhen rules that a record just set: its rules follow
    local function followRules(bind)
      if bind.name and wiring.rules[bind.name] then
        wiring.refresh(bind.name)
      end
    end
    wiring.bindRefresh = function(windowHandle)
      for _, bind in ipairs(wiring.binds) do
        if bind.window == windowHandle then
          -- ∑ find takes a description only when exactly one record has it;
          -- with several, the widget stays disabled and the log says why once
          local record, missing = manifold.record.find(bind.record)
          local found = record ~= nil
          local problem = missing and missing.code or nil
          if problem ~= bind.problem then
            bind.problem = problem
            if problem == "ME-6011" then
              emit("warning", "manifold.ui", ("%s stays disabled: %s"):format(bind.label, missing.message))
            end
          end
          if found ~= bind.found then
            bind.found = found
            wiring.missing[bind.handle] = not found or nil
            if bind.rule then
              wiring.refresh(bind.rule)
            else
              pcall(bind.handle.update, { enabled = found and bind.enabled })
            end
            bind.last = nil
          end
          if record and bind.kind == "checkbox" then
            -- while its own switch is still being carried out, the record is not asked
            if not native.recordPending(record.id, native.recordIdentity()) then
              local active = record.isActive()
              if active ~= nil and active ~= bind.last then
                bind.last = active
                pcall(bind.handle.set, active)
                followRules(bind)
              end
            end
          elseif record and bind.kind ~= "button" then
            local value, text, entry = record.getValue()
            if value ~= nil then
              local shown = shownValue(bind, value, text, entry)
              local ok, current = pcall(bind.handle.get)
              -- a field the user is typing into keeps the keyboard: leave it until it is left
              local typing = (bind.kind == "input" or bind.kind == "number") and native.uiIsActive(bind.handle.id)
              if not typing and shown ~= nil and (shown ~= bind.last or not ok or current ~= shown) then
                bind.last = shown
                pcall(bind.handle.set, shown)
                followRules(bind)
              end
            end
          end
        end
      end
    end
    wiring.bindWrite = function(bind, value)
      local record, missing = manifold.record.find(bind.record)
      local ok, problem
      if not record then
        ok, problem = nil, missing
      elseif bind.kind == "checkbox" or bind.kind == "button" then
        -- like a click on the record's box: queued, so a long script does not freeze the program
        local wanted = value
        if bind.kind == "button" then
          wanted = not record.isActive()
        end
        ok, problem = native.recordRequestActive(record.id, native.recordIdentity(), wanted)
        if ok ~= nil and bind.kind == "checkbox" then
          bind.last = value
        end
      elseif bind.kind == "combo" or bind.kind == "radio" then
        local item = itemsOf(bind)[value]
        if item ~= nil then
          ok, problem = record.setValue(tostring(item))
          bind.last = value
        else
          ok = true
        end
      else
        ok, problem = record.setValue(value)
        -- what the field shows now is what was written: it follows the record again
        bind.last = value
      end
      if ok == nil then
        emit("warning", "manifold.ui", ("%s could not change the record %s: %s"):format(bind.label, tostring(bind.record), tostring(problem)))
        bind.last = nil
      end
    end
    -- after the form's windows are filled: each window with bound widgets refreshes them
    wiring.start = function()
      local windows = {}
      for _, bind in ipairs(wiring.binds) do
        windows[bind.window] = true
      end
      for windowHandle in pairs(windows) do
        local entry = uiEntries[windowHandle.id]
        if entry then
          entry.onBind = function()
            wiring.bindRefresh(windowHandle)
          end
          native.uiUpdate(windowHandle.id, { binds = true })
          wiring.bindRefresh(windowHandle)
        end
      end
    end
  end
  local function add(parent, list, where)
    for index, child in ipairs(list or {}) do
      local copy, label = formWidget(path, child, ("%s.children[%d]"):format(where, index), resolve)
      if child.kind == "image" and type(child.image) == "string" then
        local file = child.image
        if folder and not file:match("^%a:[\\/]") and not file:match("^[\\/]") then
          file = folder .. file
        end
        copy.image = formImageLoad(file)
        if copy.image and links.images then
          -- the form's pictures, freed when a reload replaces them
          links.images[#links.images + 1] = copy.image
        end
      end
      if child.kind == "button" and (child.opens or child.closes) then
        local original = copy.onClick
        local opens, closes = child.opens, child.closes
        copy.onClick = function(widget)
          if closes then
            links.window.hide()
          end
          if opens then
            local modal = rawget(links.modals, opens)
            if modal then
              modal.show()
            end
          end
          if original then
            return original(widget)
          end
        end
      end
      local bind
      if wiring and child.record ~= nil then
        bind = { record = child.record, kind = child.kind, items = child.items, integer = child.integer == true, window = links.window, label = label, name = child.name, enabled = child.enabled ~= false }
        if child.enabledWhen ~= nil then
          bind.rule = formWhen(child.enabledWhen).source
        end
        -- a text only shows the value: nothing to write back
        local handlerKey = child.kind ~= "text" and (child.kind == "button" and "onClick" or child.kind == "input" and "onSubmit" or "onChange") or nil
        local original = handlerKey and copy[handlerKey]
        if handlerKey then copy[handlerKey] = function(...)
          -- the record first, then the script's own handler with the same arguments
          local first = ...
          if child.kind == "button" then
            wiring.bindWrite(bind)
          else
            wiring.bindWrite(bind, first)
          end
          if original then
            return original(...)
          end
        end end
      end
      if wiring and child.name and (child.kind == "checkbox" or child.kind == "combo" or child.kind == "radio") then
        -- a widget others may listen to: its changes reach their rules first
        local original = copy.onChange
        local name = child.name
        wiring.items[name] = child.items
        copy.onChange = function(value, widget)
          wiring.refresh(name)
          if original then
            return original(value, widget)
          end
        end
      end
      local handle = parent.add(child.kind, copy)
      if child.name then
        rawset(members, child.name, handle)
      end
      if wiring and child.enabledWhen ~= nil then
        local rule = formWhen(child.enabledWhen)
        rule.handle = handle
        wiring.rules[rule.source] = wiring.rules[rule.source] or {}
        table.insert(wiring.rules[rule.source], rule)
      end
      if bind then
        bind.handle = handle
        wiring.binds[#wiring.binds + 1] = bind
      end
      add(handle, child.children, label)
    end
  end
  add(made, children, "form")
end

local function buildForm(path, spec, handlers, folder)
  local options, modals = checkForm(path, spec, handlers)
  local resolve = formResolver(path, handlers)
  local made = rawget(window.members, "create")(spec.title, options)
  local widgets, members = strict(("form(%q).widgets"):format(spec.title))
  local modalTable, modalMembers = strict(("form(%q).modals"):format(spec.title))
  local windows = { made }
  local wiring = { rules = {}, items = {} }
  local images = {}
  local ok, problem = pcall(function()
    for _, modal in ipairs(modals) do
      local handle = rawget(window.members, "create")(modal.spec.title, modal.options)
      windows[#windows + 1] = handle
      rawset(modalMembers, modal.name, handle)
    end
    fillForm(path, made, members, spec.children, resolve, folder, { window = made, modals = modalMembers, wiring = wiring, images = images })
    for _, modal in ipairs(modals) do
      local handle = rawget(modalMembers, modal.name)
      fillForm(path, handle, members, modal.spec.children, resolve, folder, { window = handle, modals = modalMembers, wiring = wiring, images = images })
    end
    for name in pairs(wiring.rules) do
      wiring.refresh(name)
    end
    if wiring.start then
      wiring.start()
    end
  end)
  if not ok then
    for _, made in ipairs(windows) do
      made.remove()
    end
    for _, picture in ipairs(images) do
      picture.remove()
    end
    error(problem, 0)
  end
  return made, widgets, members, modalTable, modalMembers, images
end

local function readFormFile(file, folder, block)
  local text, shown, message = native.uiFormRead(file, folder)
  if not text then
    return nil, shown, message
  end
  text = text:gsub("^\239\187\191", "") -- a UTF-8 BOM is no Lua
  if block then
    -- ∑ a script that holds its form: only the "local form = { ... }" table counts
    text = native.uiFormBlock(text)
    if not text then
      return nil, "ME-7014", shown .. " holds no form table (local form = { form = 1, ... })"
    end
  end
  local chunk, problem = load(text, "@" .. shown, "t", {})
  if not chunk then
    return nil, "ME-7014", problem
  end
  local ok, spec = pcall(chunk)
  if not ok or type(spec) ~= "table" then
    return nil, "ME-7014", ok and (shown .. " does not return a table") or tostring(spec)
  end
  return spec, shown
end

local function reloadForm(watch, start)
  if start then
    watch.entry = uiEntries[watch.window.id]
    watch.entry.onFormReload = function()
      reloadForm(watch)
    end
    native.uiWatch(watch.window.id, watch.file)
    return
  end
  if uiEntries[watch.window.id] ~= watch.entry then
    return
  end
  local function windowUpdate(title, options)
    -- ∑ an option the file no longer sets goes back to its default: only
    -- sending the keys that are there kept the old value until the next run
    local update = { title = title, icon = "", interval = 0, minWidth = 0, minHeight = 0, maxWidth = 0, maxHeight = 0,
      resizable = true, autoSize = false, scrollbar = true, topmost = false }
    for key in pairs(WINDOW_UPDATE_KEYS) do
      if key ~= "title" and options[key] ~= nil then
        update[key] = options[key]
      end
    end
    return update
  end
  -- ∑ update only sets the handlers it is given: one the file no longer
  -- names would keep running (onUpdate) or keep being called (onClose)
  local function windowHandlers(handle, options)
    local entry = uiEntries[handle.id]
    if entry then
      entry.onUpdate = options.onUpdate
      entry.onClose = options.onClose
      native.uiUpdate(handle.id, { updates = options.onUpdate ~= nil, handlers = options.onClose and UI_HANDLER_BITS.onClose or 0 })
    end
  end

  local spec, shown, message = readFormFile(watch.file, nil, watch.block)
  local options, modals
  if spec then
    local ok, checked, list = pcall(checkForm, "manifold.ui.form.load", spec, watch.handlers)
    if ok then
      options, modals = checked, list
    else
      message = isError(checked) and rawget(checked, "message") or tostring(checked)
    end
  else
    message = message or shown
  end
  if not options then
    emit("warning", "manifold.ui", ("%s changed, but the window keeps its layout: %s"):format(watch.file, tostring(message)))
    return
  end
  local values = {}
  for name, handle in pairs(watch.members) do
    if FORM_VALUE_KINDS[handle.kind] then
      local ok, value = pcall(handle.get)
      if ok and value ~= nil then
        values[name] = { kind = handle.kind, value = value }
      end
    end
  end
  local names = {}
  for name in pairs(watch.members) do
    names[#names + 1] = name
  end
  for _, name in ipairs(names) do
    rawset(watch.members, name, nil)
  end
  watch.window.clear()
  watch.window.update(windowUpdate(spec.title, options))
  windowHandlers(watch.window, options)
  -- modals: kept by name (cleared and refilled), new ones made, dropped ones removed
  local wanted = {}
  for _, modal in ipairs(modals) do
    wanted[modal.name] = modal
  end
  local existing = {}
  for name in pairs(watch.modals) do
    existing[#existing + 1] = name
  end
  for _, name in ipairs(existing) do
    if not wanted[name] then
      local handle = rawget(watch.modals, name)
      rawset(watch.modals, name, nil)
      handle.remove()
    end
  end
  local resolve = formResolver("manifold.ui.form.load", watch.handlers)
  local images = {}
  -- new modals and pictures belong to the form's script, as when it built the form
  ownerSource(true, watch.entry.owner)
  local ok, failure = pcall(function()
    for _, modal in ipairs(modals) do
      local handle = rawget(watch.modals, modal.name)
      if handle and uiEntries[handle.id] then
        handle.clear()
        local update = windowUpdate(modal.spec.title, modal.options)
        update.modal = true
        handle.update(update)
        windowHandlers(handle, modal.options)
      else
        handle = rawget(window.members, "create")(modal.spec.title, modal.options)
        rawset(watch.modals, modal.name, handle)
      end
    end
    local wiring = { rules = {}, items = {} }
    fillForm("manifold.ui.form.load", watch.window, watch.members, spec.children, resolve, watch.folder, { window = watch.window, modals = watch.modals, wiring = wiring, images = images })
    for _, modal in ipairs(modals) do
      local handle = rawget(watch.modals, modal.name)
      fillForm("manifold.ui.form.load", handle, watch.members, modal.spec.children, resolve, watch.folder, { window = handle, modals = watch.modals, wiring = wiring, images = images })
    end
    watch.wiring = wiring
  end)
  ownerSource(true, nil)
  -- the old widgets are gone, and with them the last use of the old pictures
  for _, picture in ipairs(watch.images or {}) do
    pcall(picture.remove)
  end
  watch.images = images
  for name, saved in pairs(values) do
    local handle = rawget(watch.members, name)
    if handle and handle.kind == saved.kind then
      pcall(handle.set, saved.value)
    end
  end
  if ok and watch.wiring and watch.wiring.refresh then
    for name in pairs(watch.wiring.rules) do
      watch.wiring.refresh(name)
    end
    -- the old bindings went with the old widgets
    local entry = uiEntries[watch.window.id]
    if entry then
      entry.onBind = nil
    end
    for _, handle in pairs(watch.modals) do
      entry = uiEntries[handle.id]
      if entry then
        entry.onBind = nil
      end
    end
    watch.wiring.start()
  end
  if not ok then
    emit("error", "manifold.ui", failure)
    return
  end
  emit("info", "manifold.ui", "Reloaded " .. watch.file)
  if watch.onReload then
    callFormHandler(watch.onReload, watch.window, watch.widgets, watch.modalTable)
  end
end

local FORM_RETURNS = "`window, widgets, modals`: the window object, a read-only table of the widgets that have a `name`, by name (the modals' widgets included; an unknown name raises), and a read-only table of the modal windows by name."

define(form, "build", {
  params = {
    { name = "form", type = "table" },
    { name = "handlers", type = "table", optional = true },
    { name = "options", type = "table", optional = true, keys = { reload = "boolean", onReload = "function" } },
  },
  returns = "window",
  doc = "Builds a window from a form table and returns " .. FORM_RETURNS .. " The table has `form = 1`, `title`, the window options (`icon`, `width`, `key`, `onClose`, ...) and `children`, a list of widget tables: `kind`, an optional `name`, the options of that kind and their own `children`. Handler options hold a name, like `onClick = \"save\"`, and are looked up in `handlers` (`handlers.save`); a missing one raises. Without `handlers` the handlers are left out, which shows what the form looks like." .. " `modals` lists modal forms: window tables like the form itself with a `name`, each made as a modal window (`modal = true`) that waits hidden; `modals.<name>.show()` opens it. A button's `opens = \"<name>\"` opens that modal when clicked and `closes = true` hides the window it is in; both run before the button's `onClick`." .. " Any widget can take `enabledWhen`, which enables it only while another widget of the form says so, without code: `\"god\"` (that checkbox or switch is on, or that combo or radio has a choice), `\"not god\"`, or `\"mode = Multiplier, Double\"` (one of these items of that combo or radio is chosen). It follows the user's changes; a script's `set` does not update it." .. " A checkbox, button, number, slider, input, text, combo or radio can take `record`: a memory record's description or id (see `manifold.record`), which binds the widget to it without code. A checkbox shows and switches whether the record is on, a button switches it, a number or slider shows and writes its value, an input writes when Enter is pressed, a text shows the value as the address list does, a combo or radio writes the chosen item's text (a drop-down entry of the record). The window refreshes them ten times a second while it is open, the script's own handlers still run after the write, and a widget whose record is not in the table is disabled until it is. A description binds only when exactly one record has it: with several, the widget stays disabled and a warning names them, until the descriptions differ or the form names the record by id." .. " The whole form is checked first, so a wrong one raises without making a window. An `image` widget takes a file name as `image`, relative to the calling script's folder; a picture that cannot be read leaves the widget empty." .. " A script file that holds its form as `local form = { form = 1, ... }` (as the Form Editor writes it) gets a live reload like `load`: saving the script rebuilds the window's widgets from the table in the file, with the same handlers; the handlers' own code changes only when the script runs again. `options.reload = false` switches that off, `options.onReload(window, widgets, modals)` runs after each rebuild.",
}, function(spec, handlers, options)
  options = options or {}
  local info = callerFrame()
  local source = info and info.source or ""
  local file = source:sub(1, 1) == "@" and source:sub(2) or nil
  local folder = file and file:match("^(.*[\\/])") or nil
  local made, widgets, members, modalTable, modalMembers, images = buildForm("manifold.ui.form.build", spec, handlers, folder)
  if file and options.reload ~= false then
    -- ∑ only when the file's form table is this form (a script may build others)
    local text = native.uiFormRead(file)
    local chunk = text and native.uiFormBlock(text)
    chunk = chunk and load(chunk, "=form", "t", {})
    local ok, found = pcall(chunk or error)
    if ok and type(found) == "table" and found.title == spec.title then
      reloadForm({ window = made, widgets = widgets, members = members, modals = modalMembers, modalTable = modalTable, file = file, block = true, handlers = handlers, folder = folder, onReload = options.onReload, images = images }, true)
    end
  end
  return made, widgets, modalTable
end)

define(form, "load", {
  params = {
    { name = "path", type = "string" },
    { name = "handlers", type = "table", optional = true },
    { name = "options", type = "table", optional = true, keys = { reload = "boolean", onReload = "function" } },
  },
  returns = "window",
  doc = "Reads a `.form.lua` file and builds its window like `build`; returns " .. FORM_RETURNS .. " A relative path starts at the folder of the calling script (at the program folder for code without a file). Returns nil and an `ME-7014` error when the file cannot be read or does not return a table; a wrong form raises like `build`. Picture files of `image` widgets are relative to the form file's folder. Live reload: while the window is open, saving the file (in the Form Editor or elsewhere) rebuilds its widgets in the same window, with the same handlers; the window, the `widgets` and `modals` tables stay the same objects (a modal keeps its window by name), widgets that keep their name and kind keep their value, and a wrong file only logs a warning. `options.reload = false` switches that off; `options.onReload(window, widgets, modals)` runs after each rebuild, to fill what the script put in (table rows, tree items, drawings).",
}, function(path, handlers, options)
  options = options or {}
  local info = callerFrame()
  local source = info and info.source or ""
  local folder = source:sub(1, 1) == "@" and source:sub(2):match("^(.*[\\/])") or nil
  local spec, shown, message = readFormFile(path, folder)
  if not spec then
    return result(nil, shown, message)
  end
  local formFolder = shown:match("^(.*[\\/])")
  local made, widgets, members, modalTable, modalMembers, images = buildForm("manifold.ui.form.load", spec, handlers, formFolder)
  if options.reload ~= false then
    reloadForm({ window = made, widgets = widgets, members = members, modals = modalMembers, modalTable = modalTable, file = shown, handlers = handlers, folder = formFolder, onReload = options.onReload, images = images }, true)
  end
  return made, widgets, modalTable
end)

local function plainObject(entry, prefix, docPrefix, methods, fields)
  local proxy, members = strict(prefix)
  for name, spec in pairs(methods) do
    bind(proxy, prefix .. "." .. name, members, name, spec, spec.body, docPrefix .. name)
  end
  rawset(members, "id", entry.id)
  for key, value in pairs(fields or {}) do
    rawset(members, key, value)
  end
  return proxy
end

local function dialogObject(entry)
  return plainObject(entry, ("dialog(%d)"):format(entry.id), "manifold.ui.dialog.Dialog.", {
    close = {
      body = function()
        if uiEntries[entry.id] ~= entry then
          return false
        end
        uiEntries[entry.id] = nil
        forget(entry.owner, entry.id)
        return native.uiDialogClose(entry.id)
      end,
    },
  })
end

native.docDefine(nil, "manifold.ui.dialog.Dialog", {
  kind = "class",
  title = "Dialog objects",
  doc = "The dialog functions return at once; the dialog shows on top of the program and calls `onClose` with the answer when the user is done.",
})
native.docDefine(nil, "manifold.ui.dialog.Dialog.close", { returns = "boolean", doc = "Closes the dialog without an answer; `onClose` is not called." })
native.docDefine(nil, "manifold.ui.dialog.Dialog.id", { kind = "field", type = "integer", doc = "The dialog's number." })

local dialog = subarea(ui, "dialog", "Dialogs on top of the program. They do not block the script: each takes `onClose`, which gets the answer, or nil when the user cancelled.")

local function openDialog(kind, props, onClose)
  local owner = ownerSource()
  local id = native.uiDialog(kind, owner, props)
  local entry = { id = id, kind = "dialog", owner = owner, children = {}, onDialog = onClose }
  uiEntries[id] = entry
  entry.handle = dialogObject(entry)
  remember(owner, id, entry.handle.close)
  return entry.handle
end

local DIALOG_KEYS = { title = "string", onClose = "function" }

define(dialog, "confirm", {
  params = {
    { name = "text", type = "string" },
    { name = "options", type = "table", optional = true, keys = { title = "string", danger = "boolean", onClose = "function" } },
  },
  returns = "dialog",
  doc = "Asks a yes/no question. `onClose(answer)` gets true or false; `danger = true` shows the yes button in the warning colour.",
}, function(text, options)
  options = options or {}
  return openDialog("confirm", { text = text, title = options.title, danger = options.danger }, options.onClose)
end)

define(dialog, "input", {
  params = {
    { name = "text", type = "string" },
    { name = "options", type = "table", optional = true, keys = { title = "string", value = "string", onClose = "function" } },
  },
  returns = "dialog",
  doc = "Asks for a line of text, starting from `value`. `onClose(text)` gets the text, or nil.",
}, function(text, options)
  options = options or {}
  return openDialog("input", { text = text, title = options.title, value = options.value }, options.onClose)
end)

define(dialog, "choose", {
  params = {
    { name = "text", type = "string" },
    { name = "items", type = "table" },
    { name = "options", type = "table", optional = true, keys = DIALOG_KEYS },
  },
  returns = "dialog",
  doc = "Lets the user pick one of `items`. `onClose(number, text)` gets the chosen item's number and text, or nil.",
}, function(text, items, options)
  options = options or {}
  local names = {}
  for index, item in ipairs(items) do
    names[index] = tostring(item)
  end
  return openDialog("choose", { text = text, title = options.title, items = names }, options.onClose)
end)

local FILE_KEYS = { title = "string", filters = "table", name = "string", onClose = "function" }
local FILE_TEXT = " `filters` is a list of `{ \"Lua scripts\", \"*.lua\" }` pairs; `onClose(path)` gets the full path, or nil."

local function flatFilters(path, filters)
  if filters == nil then
    return nil
  end
  local flat = {}
  for index, pair in ipairs(filters) do
    if type(pair) ~= "table" or type(pair[1]) ~= "string" or type(pair[2]) ~= "string" then
      misuse(("%s: filter %d must be { description, pattern }"):format(path, index))
    end
    flat[#flat + 1] = pair[1]
    flat[#flat + 1] = pair[2]
  end
  return flat
end

define(dialog, "openFile", {
  params = { { name = "options", type = "table", optional = true, keys = FILE_KEYS } },
  returns = "dialog",
  doc = "The Windows file dialog for opening a file." .. FILE_TEXT,
}, function(options)
  options = options or {}
  return openDialog("openFile", { title = options.title, value = options.name, filters = flatFilters("manifold.ui.dialog.openFile", options.filters) }, options.onClose)
end)

define(dialog, "saveFile", {
  params = { { name = "options", type = "table", optional = true, keys = FILE_KEYS } },
  returns = "dialog",
  doc = "The Windows file dialog for saving, starting with `name`." .. FILE_TEXT,
}, function(options)
  options = options or {}
  return openDialog("saveFile", { title = options.title, value = options.name, filters = flatFilters("manifold.ui.dialog.saveFile", options.filters) }, options.onClose)
end)

local NOTICE_LEVELS = { "info", "success", "warning", "error" }
local NOTICE_KEYS = { level = "string", progress = "number", sticky = "boolean" }

local notice = subarea(ui, "notice", "Short notices in the lower right corner, the same ones Manifold shows. A notice fades after a few seconds unless it is `sticky` or has a `progress`; a right click dismisses it.")

local function checkLevel(path, level)
  if level ~= nil then
    local known = false
    for _, name in ipairs(NOTICE_LEVELS) do
      known = known or name == level
    end
    if not known then
      misuse(('%s: options.level must be one of "info", "success", "warning", "error", got %q'):format(path, level))
    end
  end
end

local function noticeObject(entry)
  local state = entry.state
  return plainObject(entry, ("notice(%d)"):format(entry.id), "manifold.ui.notice.Notice.", {
    update = {
      params = { { name = "options", type = "table", keys = { text = "string", level = "string", progress = "number", sticky = "boolean" } } },
      body = function(options)
        checkLevel("notice.update", options.level)
        state.text = options.text or state.text
        state.level = options.level or state.level
        if options.progress ~= nil then
          state.progress = options.progress
        end
        if options.sticky ~= nil then
          state.sticky = options.sticky
        end
        local sticky = state.sticky or (state.progress >= 0 and state.progress < 1)
        if not native.uiNoticeUpdate(entry.id, state.text, state.level, state.progress, sticky) then
          return gone("notice")
        end
        return true
      end,
    },
    remove = {
      body = function()
        forget(entry.owner, "notice" .. entry.id)
        return native.uiNoticeRemove(entry.id)
      end,
    },
    isShown = {
      body = function()
        return native.uiNoticeExists(entry.id)
      end,
    },
  })
end

define(notice, "show", {
  params = {
    { name = "text", type = "string" },
    { name = "options", type = "table", optional = true, keys = NOTICE_KEYS },
  },
  returns = "notice",
  doc = "Shows a notice. `level` is `info` (default), `success`, `warning` or `error`; `progress` (0..1) adds a bar and keeps the notice up until it reaches 1; `sticky` keeps it until it is removed or dismissed.",
}, function(text, options)
  options = options or {}
  checkLevel("manifold.ui.notice.show", options.level)
  local progress = options.progress or -1
  local sticky = options.sticky or (progress >= 0 and progress < 1)
  local owner = ownerSource()
  local id = native.uiNotice(text, options.level or "info", progress, sticky)
  local entry = { id = id, owner = owner, state = { text = text, level = options.level or "info", progress = progress, sticky = options.sticky or false } }
  local handle = noticeObject(entry)
  remember(owner, "notice" .. id, handle.remove)
  return handle
end)

native.docDefine(nil, "manifold.ui.notice.Notice", { kind = "class", title = "Notice objects", doc = "`manifold.ui.notice.show` returns a notice object." })
native.docDefine(nil, "manifold.ui.notice.Notice.update", { params = { { name = "options", type = "table", keys = { text = "string", level = "string", progress = "number", sticky = "boolean" } } }, returns = "boolean", doc = "Changes the text, level, progress or stickiness, and shows the notice for its full time again." })
native.docDefine(nil, "manifold.ui.notice.Notice.remove", { returns = "boolean", doc = "Takes the notice down." })
native.docDefine(nil, "manifold.ui.notice.Notice.isShown", { returns = "boolean", doc = "Whether the notice is still up." })
native.docDefine(nil, "manifold.ui.notice.Notice.id", { kind = "field", type = "integer", doc = "The notice's number." })

local ENTRY_DOC = "manifold.ui.Entry."

local function entryObject(entry, keys)
  return plainObject(entry, ("%s(%d)"):format(entry.kind, entry.id), ENTRY_DOC, {
    update = {
      params = { { name = "options", type = "table" } },
      body = function(options)
        options = checkOptions(entry.kind .. ".update", keys, options)
        if uiEntries[entry.id] ~= entry then
          return gone("entry")
        end
        if options.onClick ~= nil then
          entry.onClick = options.onClick
        end
        local copy = {}
        for key, value in pairs(options) do
          if type(value) ~= "function" then
            copy[key] = value
          end
        end
        return result(native.uiSlotUpdate(entry.id, copy))
      end,
    },
    remove = {
      body = function()
        if uiEntries[entry.id] ~= entry then
          return false
        end
        uiEntries[entry.id] = nil
        forget(entry.owner, entry.id)
        return native.uiSlotRemove(entry.id)
      end,
    },
  })
end

local function addEntry(kind, keys, values, options)
  options = checkOptions("manifold.ui." .. kind .. ".add", keys, options)
  local owner = ownerSource()
  local copy = {}
  for key, value in pairs(values) do
    copy[key] = value
  end
  for key, value in pairs(options) do
    if type(value) ~= "function" then
      copy[key] = value
    end
  end
  local id = native.uiSlotAdd(kind, owner, copy)
  local entry = { id = id, kind = kind, owner = owner, children = {}, onClick = options.onClick }
  uiEntries[id] = entry
  entry.handle = entryObject(entry, keys)
  remember(owner, id, entry.handle.remove)
  return entry.handle
end

native.docDefine(nil, "manifold.ui.Entry", { kind = "class", title = "Menu, toolbar and status entries", doc = "`menu.add`, `toolbar.add` and `status.add` return an entry object; it takes the options its `add` took." })
native.docDefine(nil, ENTRY_DOC .. "update", { params = { { name = "options", type = "table" } }, returns = "boolean", doc = "Changes the entry: the options its `add` took." })
native.docDefine(nil, ENTRY_DOC .. "remove", { returns = "boolean", doc = "Takes the entry out." })
native.docDefine(nil, ENTRY_DOC .. "id", { kind = "field", type = "integer", doc = "The entry's number." })

local MENU_KEYS = { icon = "string", enabled = "boolean", checked = "boolean", onClick = "function" }
local menu = subarea(ui, "menu", "Entries in the main window's Extensions menu, beside the menus of Cheat Engine scripts. The menu shows as soon as a script adds one.")

define(menu, "add", {
  params = {
    { name = "path", type = "string" },
    { name = "options", type = "table", optional = true, keys = MENU_KEYS },
  },
  returns = "entry",
  doc = "Adds an entry. `path` may name submenus with slashes (`Teleporter/Save position`); `-` as the last part is a separator. Options: `icon`, `enabled`, `checked` (shows a check mark), `onClick(entry)`.",
}, function(path, options)
  local text = path:match("([^/]+)$") or path
  return addEntry("menu", MENU_KEYS, { path = path, text = text }, options)
end)

local TOOLBAR_KEYS = { text = "string", tooltip = "string", enabled = "boolean", onClick = "function", icon = "string" }
local toolbar = subarea(ui, "toolbar", "Buttons in the main window's title bar, between the process and the Memory view button.")

define(toolbar, "add", {
  params = {
    { name = "icon", type = "string" },
    { name = "options", type = "table", optional = true, keys = TOOLBAR_KEYS },
  },
  returns = "entry",
  doc = "Adds an icon button. Options: `text` beside the icon, `tooltip`, `enabled`, `onClick(entry)`.",
}, function(icon, options)
  checkIcon("manifold.ui.toolbar.add", icon)
  return addEntry("toolbar", TOOLBAR_KEYS, { icon = icon }, options)
end)

local STATUS_KEYS = { icon = "string", tooltip = "string", color = "string", onClick = "function", text = "string" }
local status = subarea(ui, "status", "Entries in the main window's status bar, after the administrator note.")

define(status, "add", {
  params = {
    { name = "text", type = "string" },
    { name = "options", type = "table", optional = true, keys = STATUS_KEYS },
  },
  returns = "entry",
  doc = "Adds a status entry. Options: `icon`, `tooltip`, `color` (a theme name), `onClick(entry)`.",
}, function(text, options)
  return addEntry("status", STATUS_KEYS, { text = text }, options)
end)

local image = subarea(ui, "image", "Pictures for `image` widgets and canvas drawings.")

define(image, "load", {
  params = { { name = "path", type = "string" } },
  returns = "image",
  doc = "Loads a PNG, JPEG, BMP, TGA or GIF file (a relative path starts at the program folder) and returns an image object with `width`, `height` and `remove()`, or nil and an `ME-7009` error.",
}, function(path)
  local owner = ownerSource()
  local id, width, height = native.uiImageLoad(path, owner)
  if not id then
    return result(nil, width, height)
  end
  local entry = { id = id, owner = owner }
  local handle = plainObject(entry, ("image(%d)"):format(id), "manifold.ui.image.Image.", {
    remove = {
      body = function()
        forget(owner, "image" .. id)
        return native.uiImageRemove(id)
      end,
    },
  }, { width = width, height = height })
  imageIds[handle] = id
  remember(owner, "image" .. id, handle.remove)
  return handle
end)

formImageLoad = function(file)
  return (rawget(image.members, "load")(file))
end

native.docDefine(nil, "manifold.ui.image.Image", { kind = "class", title = "Image objects", doc = "`manifold.ui.image.load` returns an image object." })
native.docDefine(nil, "manifold.ui.image.Image.remove", { returns = "boolean", doc = "Frees the picture; widgets and drawings that show it go blank." })
native.docDefine(nil, "manifold.ui.image.Image.id", { kind = "field", type = "integer", doc = "The image's number." })
native.docDefine(nil, "manifold.ui.image.Image.width", { kind = "field", type = "integer", doc = "Width in pixels." })
native.docDefine(nil, "manifold.ui.image.Image.height", { kind = "field", type = "integer", doc = "Height in pixels." })

define(ui, "getMode", {
  returns = "table",
  doc = "How the main window looks: `{ release = boolean, compact = boolean }`. *Release* shows three columns, hides the Edit, Tools and Debug menus and toggles records with a double click; *compact* hides the scanner and shows only the address list. View > Compact Mode and View > Release Mode (Ctrl+Shift+C, Ctrl+Shift+R) switch the same.",
}, function()
  return native.uiMode()
end)

define(ui, "setMode", {
  params = { { name = "mode", type = "table", keys = { release = "boolean", compact = "boolean" } } },
  returns = "nothing",
  doc = "Switches release and/or compact mode, like View > Release Mode and View > Compact Mode, and saves it with the settings. A key left out keeps its state, so `setMode{ compact = true }` changes only compact mode.",
}, function(mode)
  native.setUiMode(mode.release, mode.compact)
end)

local theme = subarea(ui, "theme", "The theme: the names `manifold.ui` takes for colours and icons, the look shown now, and custom themes. The presets are Standard, Red, Green and Blue; a custom theme is an .ini file in the themes folder that builds on one of them. `apply`, `override` and `restore` change the look for this session only, and it comes back when the script runs again or stops; `save` writes a theme file.")

define(theme, "colors", {
  returns = "table",
  doc = "The theme colour names, which follow the theme and light or dark mode.",
}, function()
  return table.move(UI_COLORS, 1, #UI_COLORS, 1, {})
end)

define(theme, "icons", {
  params = { { name = "filter", type = "string", optional = true } },
  returns = "table",
  doc = "The Font Awesome icon names, all of them or those that contain `filter`.",
}, function(filter)
  return native.uiIcons(filter)
end)

define(theme, "isIcon", {
  params = { { name = "name", type = "string" } },
  returns = "boolean",
  doc = "Whether `name` is a Font Awesome icon name.",
}, function(name)
  return native.uiIsIcon(name)
end)

-- ∑ in a do block: the main chunk is at Lua's 200 locals
do
  local THEME_MODES = { dark = true, light = true, system = true }

  define(theme, "sizes", {
    returns = "table",
    doc = "The size names a theme can set, such as `FrameRounding` or `ItemSpacing.x`, as Settings > Appearance lists them.",
  }, function()
    return native.uiThemeSizes()
  end)

  define(theme, "current", {
    returns = "table",
    doc = "The look shown now: `{ name, custom, base, mode, light, scripted }`. `name` is the preset's or the custom theme's name, `custom` whether it is a custom theme, `base` the preset it builds on (`standard`, `red`, `green` or `blue`), `mode` `dark`, `light` or `system`, `light` whether light colours show, `scripted` whether a script changed the look for this session.",
  }, function()
    return native.uiThemeCurrent()
  end)

  define(theme, "list", {
    returns = "table",
    doc = "The themes to pick from: the presets first, then the custom themes by name, each `{ name, custom, base }`.",
  }, function()
    return native.uiThemeList()
  end)

  define(theme, "color", {
    params = { { name = "name", type = "string" } },
    returns = "table, or nil, error",
    doc = "A colour of the look shown now as `{ r, g, b, a }` from 0 to 1. `name` is one of `colors()` or an ImGui colour as `imgui.WindowBg`; an unknown name gives `ThemeInvalid`.",
  }, function(name)
    return result(native.uiThemeColor(name))
  end)

  define(theme, "definition", {
    params = { { name = "name", type = "string" } },
    returns = "table, or nil, error",
    doc = "What a theme changes from its preset: `{ base, dark = { name = colour }, light = { ... }, sizes = { name = number } }`, to copy, change and `save`. A preset changes nothing, so its tables are empty; colours are `{ r, g, b, a }`. An unknown name gives `ThemeNotFound`.",
  }, function(name)
    return result(native.uiThemeDefinition(name))
  end)

  local function claimLook(owner)
    -- the look goes back when the script runs again or stops, or when its module unloads
    remember(owner, "theme", function() native.uiThemeRestore(owner) end)
    local module = callerModule()
    if module then
      own(module, function() native.uiThemeRestore(owner) end)
    end
  end

  define(theme, "apply", {
    params = {
      { name = "name", type = "string" },
      { name = "options", type = "table", optional = true, keys = { mode = "string" } },
    },
    returns = "true, or nil, error",
    doc = "Shows a preset or a custom theme for this session; the user's choice in the settings stays. `options.mode` is `dark`, `light` or `system` (default: the user's mode). An unknown name gives `ThemeNotFound`.",
  }, function(name, options)
    local mode = options and options.mode
    if mode ~= nil and not THEME_MODES[mode] then
      misuse("manifold.ui.theme.apply: options.mode must be one of \"dark\", \"light\", \"system\", got \"" .. tostring(mode) .. "\"")
    end
    local owner = ownerSource()
    local ok, code, message = native.uiThemeApply(name, mode, owner)
    if ok then
      claimLook(owner)
    end
    return result(ok, code, message)
  end)

  define(theme, "override", {
    params = { { name = "changes", type = "table", keys = { colors = "table", dark = "table", light = "table", sizes = "table" } } },
    returns = "true, or nil, error",
    doc = "Changes single colours or sizes of the look shown, for this session. `colors` applies to dark and light, `dark` and `light` to one mode; a colour is `\"#rrggbb\"`, `\"#rrggbbaa\"` or `{ r, g, b, a }` from 0 to 1. `sizes` takes the names of `sizes()`. A bad name or value gives `ThemeInvalid` and changes nothing.",
  }, function(changes)
    local owner = ownerSource()
    local ok, code, message = native.uiThemeOverride(changes, owner)
    if ok then
      claimLook(owner)
    end
    return result(ok, code, message)
  end)

  define(theme, "restore", {
    returns = "boolean",
    doc = "Undoes this script's `apply` and `override`, so the user's theme shows again; false when the look was not this script's.",
  }, function()
    return native.uiThemeRestore(ownerSource())
  end)

  define(theme, "save", {
    params = {
      { name = "name", type = "string" },
      { name = "definition", type = "table", keys = { base = "string", dark = "table", light = "table", sizes = "table" } },
      { name = "options", type = "table", optional = true, keys = { overwrite = "boolean" } },
    },
    returns = "true, or nil, error",
    doc = "Writes a custom theme file in the themes folder, as `definition()` describes one; `base` defaults to `standard`. It does not select the theme. A name that is taken gives `ThemeExists` unless `options.overwrite` replaces your own theme of that name; preset names are always taken.",
  }, function(name, definition, options)
    return result(native.uiThemeSave(name, definition, options and options.overwrite or false))
  end)
end

local function forgetSource(source)
  local list = uiOwned[source]
  if list then
    uiOwned[source] = nil
    for _, remove in pairs(list) do
      pcall(remove)
    end
  end
  native.uiForgetOwner(source)
  for key, entry in pairs(windowKeys) do
    if entry.owner == source then
      windowKeys[key] = nil
    end
  end
end

debug.getregistry()["Manifold.ChunkStarting"] = forgetSource

local moduleValues = {}
local modulePrivate = {}
local moduleUnloaders = {}
local moduleWarned = {}
local MODULE_LOADING = {}
local baseRequire = require

local function unloadModule(key)
  local handlers = moduleUnloaders[key]
  moduleUnloaders[key] = nil
  local handled = handlers ~= nil and #handlers > 0
  if handlers then
    for index = #handlers, 1, -1 do
      local ok, problem = xpcall(handlers[index], raisedHandler)
      if not ok then
        emit("error", "manifold.module", problem)
      end
    end
  end
  local owned = moduleOwned[key]
  moduleOwned[key] = nil
  if owned then
    for _, remove in pairs(owned) do
      pcall(remove)
    end
  end
  local sources = {}
  for source in pairs(uiOwned) do
    if native.moduleOfSource(source) == key then
      sources[#sources + 1] = source
    end
  end
  for _, source in ipairs(sources) do
    forgetSource(source)
  end
  moduleValues[key] = nil
  modulePrivate[key] = nil
  return handled
end

debug.getregistry()["Manifold.ModuleUnload"] = unloadModule

debug.getregistry()["Manifold.ModuleLoaded"] = function(key, value)
  if value == nil then
    value = true
  end
  moduleValues[key] = value
end

local function moduleRequire(name, ...)
  if type(name) ~= "string" then
    return baseRequire(name, ...)
  end
  local info = callerFrame()
  local key = info and native.moduleOfSource(info.source) or nil
  if key then
    local cache = modulePrivate[key]
    local cached = cache and cache[name]
    if cached == MODULE_LOADING then
      error("loop or previous error loading module '" .. name .. "'", 2)
    end
    if cached ~= nil then
      return cached
    end
    local path = native.moduleResolve(key, name)
    if path then
      local chunk, problem = native.moduleLoadFile(path)
      if not chunk then
        error("error loading module '" .. name .. "' from file '" .. path .. "':\n\t" .. tostring(problem), 2)
      end
      if not cache then
        cache = {}
        modulePrivate[key] = cache
      end
      cache[name] = MODULE_LOADING
      local ok, value = pcall(chunk, name, path)
      if not ok then
        cache[name] = nil
        error(value, 0)
      end
      if value == nil then
        value = true
      end
      if modulePrivate[key] == cache then
        cache[name] = value
      end
      return value, path
    end
  end
  if package.loaded[name] == nil then
    local other, loaded, declared, state = native.moduleLookup(name, key)
    if other then
      if not loaded then
        error("module '" .. name .. "' is an autorun module that is not loaded (" .. state .. ")", 2)
      end
      if key and not declared and not moduleWarned[key .. "\0" .. other] then
        moduleWarned[key .. "\0" .. other] = true
        emit("warning", "manifold.module", key .. " loads " .. name .. " with require, but does not name it in REQUIRES, so the load order is not guaranteed")
      end
      return moduleValues[other]
    end
  end
  return baseRequire(name, ...)
end

rawset(_G, "require", moduleRequire)
pcall(native.docBind, moduleRequire, "require")

local moduleArea = area("module", "The autorun modules: the scripts in the `autorun` folder and the modules in `autorun\\modules`. A module is named by the `NAME` line of its header, or by its file or folder name. Extensions > Modules shows the same list. [AUTORUN.md](AUTORUN.md) describes the folder layout, the header and what `require` finds.")

local MODULE_INFO = "a table with `name`, `version`, `author`, `description`, `category`, `kind` (`loose`, `file` or `folder`), `origin` (`shipped` or `user`), `state` (`loaded`, `disabled`, `failed`, `blocked`, `held`, `superseded`, `builtIn` or `pending`), `reason`, `enabled`, `changed`, `path` (the module's folder), `entry` (its entry file), `dataPath` (its folder under `autorun\\data`), `loadTime` in milliseconds and `requires` (a list of `{ name, version }`)"

define(moduleArea, "current", {
  returns = "table, or nil, error",
  doc = "The module the calling script belongs to, as " .. MODULE_INFO .. ". `ME-7011` when the caller is not an autorun module, such as a table script or the console.",
}, function()
  local key = callerModule()
  if not key then
    return result(nil, native.fail("LuaModuleUnknown", "(the calling script)"))
  end
  return result(native.moduleInfo(key))
end)

define(moduleArea, "ensureData", {
  returns = "string, or nil, error",
  doc = "Creates the calling module's data folder, `autorun\\data\\<name>\\`, when it is not there yet, and returns its path with a trailing backslash. A module keeps its settings and other files there: writing them does not count as a change to its code, and the module's own folder can be replaced as a whole. `ME-7011` when the caller is not an autorun module.",
}, function()
  local key = callerModule()
  if not key then
    return result(nil, native.fail("LuaModuleUnknown", "(the calling script)"))
  end
  return native.moduleEnsureData(key)
end)

define(moduleArea, "list", {
  returns = "table",
  doc = "Every script and module the autorun folder holds, in the order of the list in Extensions > Modules, each as the table `current` returns.",
}, function()
  return native.moduleList()
end)

define(moduleArea, "info", {
  params = { { name = "name", type = "string" } },
  returns = "table, or nil, error",
  doc = "One module by name, as the table `current` returns. `ME-7011` when there is none of that name.",
}, function(name)
  return result(native.moduleInfo(name))
end)

define(moduleArea, "reload", {
  params = { { name = "name", type = "string" } },
  returns = "true, or nil, error",
  doc = "Unloads a module and runs it again from disk, and after it the loaded modules that require it. The error is the reason the module did not load: `ME-7003` with the script error, `ME-7012` when it is blocked or disabled, `ME-7013` when it is held.",
}, function(name)
  return result(native.moduleReload(name))
end)

define(moduleArea, "enable", {
  params = { { name = "name", type = "string" } },
  returns = "true, or nil, error",
  doc = "Switches a module on, loads it now and remembers it for the next start. The error is the reason it did not load, as for `reload`.",
}, function(name)
  return result(native.moduleSetEnabled(name, true))
end)

define(moduleArea, "disable", {
  params = { { name = "name", type = "string" } },
  returns = "true, or nil, error",
  doc = "Switches a module off and remembers it for the next start. The module is unloaded, and so are the modules that require it. `info(name).enabled` tells which way the switch is.",
}, function(name)
  return result(native.moduleSetEnabled(name, false))
end)

define(moduleArea, "onUnload", {
  params = { { name = "handler", type = "function" } },
  returns = "true, or nil, error",
  doc = "Calls `handler()` when the calling module is unloaded: before it is reloaded, when it is switched off, and before all modules run again. The program removes what the module registered through `manifold` on its own; the handler takes down the rest, such as Cheat Engine menu items, forms and timers. Handlers run in reverse order. `ME-7011` when the caller is not an autorun module.",
}, function(handler)
  local key = callerModule()
  if not key then
    return result(nil, native.fail("LuaModuleUnknown", "(the calling script)"))
  end
  local handlers = moduleUnloaders[key]
  if not handlers then
    handlers = {}
    moduleUnloaders[key] = handlers
  end
  handlers[#handlers + 1] = handler
  return true
end)

local function callHandler(handler, ...)
  local ok, problem = xpcall(handler, raisedHandler, ...)
  if not ok then
    emit("error", "manifold.ui", problem)
  end
  return ok
end

callFormHandler = callHandler

debug.getregistry()["Manifold.UiTick"] = function(now)
  for _, id in ipairs(native.uiDue(now)) do
    local entry = uiEntries[id]
    if entry and entry.onUpdate and not callHandler(entry.onUpdate, entry.handle) then
      native.uiUpdate(id, { updates = false })
    end
  end
  for _, event in ipairs(native.uiTakeEvents()) do
    local entry = uiEntries[event.target]
    if entry then
      if event.name == "dialog" then
        uiEntries[event.target] = nil
        forget(entry.owner, entry.id)
        if entry.onDialog then
          callHandler(entry.onDialog, table.unpack(event, 1, event.n))
        end
      else
        local handler = entry[UI_EVENTS[event.name] or ""]
        if handler then
          local values = table.move(event, 1, event.n, 1, {})
          if event.name == "change" and entry.kind == "combo" and type(values[1]) == "string" then
            -- a combo with multi = true sends its chosen item numbers as "1,3"
            local list = {}
            for number in values[1]:gmatch("%d+") do
              list[#list + 1] = tonumber(number)
            end
            values[1] = list
          end
          values[event.n + 1] = entry.handle
          callHandler(handler, table.unpack(values, 1, event.n + 1))
        end
      end
    end
  end
  -- widgets bound to memory records (record = ... in a form), after the
  -- events: what the user just typed is written before the record is read
  for _, id in ipairs(native.uiBindsDue(now)) do
    local entry = uiEntries[id]
    if entry and entry.onBind and not callHandler(entry.onBind) then
      entry.onBind = nil
    end
  end
end

rawset(_G, "manifold", manifold)

local INTRO = [[
# Manifold Lua API

`manifold` is Manifold Engine's own Lua API. It lives beside the Cheat Engine functions in [LUA-API.md](LUA-API.md). Those keep Cheat Engine's names and habits for compatibility; `manifold` follows one fixed schema instead, and every call is checked against it.

This file is generated from the API itself (`Manifold-Engine.Tests.exe --manifold-markdown`), and the tests fail when it is out of date.
]]

local RULES = [[
## Schema

1. **One namespace.** Everything lives in the global table `manifold`. Its fields are areas (`manifold.log`, `manifold.process`, …), constants (`manifold.apiVersion`, `manifold.version`) and `manifold.has`. An area may group its functions into sub-areas one level down (`manifold.ui.window`, `manifold.ui.dialog`).
2. **Names.** Areas are lower-case nouns. Functions are lowerCamelCase: a lookup without side effects is named after what it returns (`process.module`, `log.channel`), everything else starts with a verb (`open`, `read`, `create`). Predicates start with `is` or `has` and return a boolean. Settings come in `get…`/`set…` pairs. The five log functions are named after their level. Constants are lowerCamelCase fields. There are no aliases and no capitalised duplicates.
3. **Calls use a dot.** `manifold.log.info("ready")`, never `manifold.log:info("ready")`. No function takes `self`, and the objects the API returns (channels) work the same way. A colon call raises an error that says so.
4. **Arguments.** Required arguments come first, optional ones after them, and settings go into one `options` table at the end. A `?` after a name marks it optional. A missing, extra or wrongly typed argument and an unknown option key raise `ME-7007`, naming the function and the argument. Addresses are integers or address expressions such as `"game.exe+10"`.
5. **Results.** A function that can fail while the script runs (no process, unreadable memory, unknown symbol) returns its value on success, or `true` when it has none, and `nil, error` on failure. It does not raise for those. Predicates never fail.
6. **Errors.** An error is a table `{ code, message, where, traceback }`: `code` is the `ME-` code from [ERRORS.md](ERRORS.md) or a script's own code, `message` the text, `where` the script line that made the call (`chunk:line`), `traceback` the stack when `manifold.error.try` caught it. `tostring(error)` gives `where: message (code)`. Using the API the wrong way (rules 3 and 4, unknown names) raises such an error instead of returning it.
7. **Strict tables.** Reading a name that does not exist raises `ME-7007` with the nearest name (`manifold.log.warn` → `manifold.log.warning`), and every table is read-only. `manifold.has("log.channel")` tests for a name without raising.
8. **Versions.** `manifold.apiVersion` grows when functions are added. Existing names keep their meaning.

```lua
local log = manifold.log.channel("Teleporter")
local game, problem = manifold.process.info()
if not game then
  log.warning("no game open", { reason = problem.message })
  return
end
local ok, failure = manifold.error.try(function()
  local base = manifold.error.check(manifold.process.address("game.exe+1A2B30"))
  local health = manifold.error.check(manifold.memory.read(base + 0x10, "i32"))
  log.info("player found", { base = base, health = health })
end)
if not ok then
  log.error(failure)
end
```
]]

local function markdown()
  return table.concat({ INTRO, RULES, native.docMarkdown("manifold") }, "\n")
end

return markdown
