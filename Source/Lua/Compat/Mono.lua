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
