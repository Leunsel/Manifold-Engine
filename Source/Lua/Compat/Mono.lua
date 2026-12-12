-- Cheat Engine's Mono commands for the Auto Assembler, registered from Lua as its monoscript.lua does:
-- USEMONO() starts the Mono reader, FINDMONOMETHOD(name, Namespace:Class:Method) defines name as the method's code.
registerAutoAssemblerCommand("USEMONO", function(parameters, syntaxcheck)
  if not syntaxcheck and not mono_initialize() then
    return nil, "The mono handler failed to initialize"
  end
  return ""
end)

registerAutoAssemblerCommand("FINDMONOMETHOD", function(parameters, syntaxcheck)
  local trim = function(text) return (string.match(text, "^%s*(.-)%s*$")) end
  local name, full = string.match(parameters, "^([^,]*),(.*)$")
  if name == nil then
    return nil, "Invalid parameters (name could not be determined), expected FINDMONOMETHOD(name, Namespace:Class:Method)"
  end
  local namespace, class, method = string.match(full, "^([^:]*):([^:]*):(.*)$")
  if namespace == nil then
    return nil, "Invalid parameters (Class or method could not be determined), expected FINDMONOMETHOD(name, Namespace:Class:Method)"
  end
  name, full, namespace, class, method = trim(name), trim(full), trim(namespace), trim(class), trim(method)
  if syntaxcheck then
    return "define(" .. name .. ",00000000)"
  end
  if not mono_initialize() then
    return nil, "The mono handler failed to initialize"
  end
  class = namespace == "" and class or namespace .. "." .. class
  local isMethod = false
  for _, known in ipairs(mono_class_getMethods(class) or {}) do
    isMethod = isMethod or known == method
  end
  -- ∑ mono_getAddress also names a static field's data when no method matches, and code must not go there.
  local address = isMethod and mono_getAddress(class, method)
  if not address or address == 0 then
    return nil, full .. " could not be found"
  end
  return string.format("define(%s,%X)", name, address)
end)

-- GETMONOSTRUCT(Class) or GETMONOSTRUCT(name, Namespace:Class) is replaced by a struct block that names the class's
-- own instance fields by their offsets, the text Cheat Engine's monoAA_GETMONOSTRUCT writes.
registerAutoAssemblerCommand("GETMONOSTRUCT", function(parameters)
  local trim = function(text) return (string.match(text, "^%s*(.-)%s*$")) end
  local name, namespace, class = parameters, "", parameters
  local comma = string.find(parameters, ",", 1, true)
  if comma then
    name, class = string.sub(parameters, 1, comma - 1), string.sub(parameters, comma + 1)
    local colon = string.find(class, ":", 1, true)
    if colon then
      namespace, class = string.sub(class, 1, colon - 1), string.sub(class, colon + 1)
    end
  end
  name, namespace, class = trim(name), trim(namespace), trim(class)
  -- ∑ Also while a script is only checked, as in CE, and without loading Mono: CE asks only a running data collector.
  --   A class not found in its namespace is looked up by its short name, as CE's mono_image_findClassSlow does.
  local found, failure
  if namespace ~= "" then
    found, failure = manifold.mono.class(namespace .. "." .. class)
  end
  if not found then
    found, failure = manifold.mono.class(class)
  end
  if not found then
    return nil, "The class " .. namespace .. ":" .. class .. " could not be found" .. (failure and " (" .. tostring(failure.message) .. ")" or "")
  end
  if #found.fields == 0 and #found.statics == 0 then
    return nil, namespace .. ":" .. class .. " has no fields"
  end
  local names, offsets = {}, {}
  for _, field in ipairs(found.fields) do
    if field.offset ~= 0 then
      if names[field.offset] == nil then
        offsets[#offsets + 1] = field.offset
      end
      names[field.offset] = field.name
    end
  end
  table.sort(offsets)
  local text = "struct " .. name .. "\n"
  if #offsets > 0 then
    text = text .. string.format("vtable: resb %d", offsets[1])
  end
  text = text .. "\n"
  for i, offset in ipairs(offsets) do
    text = text .. string.format("%s:  resb %d\n", names[offset], (offsets[i + 1] or offset + 1) - offset)
  end
  return text .. "ends\n"
end)
