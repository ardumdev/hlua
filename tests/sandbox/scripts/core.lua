-- trusted game rules (HluaLibs.All, no limits); untrusted mods call its exports
local handlers = {}
exports.damage = function(atk, def) return math.max(1, atk - def) end
exports.registerHandler = function(event, fn)
  assert(type(event) == 'string' and type(fn) == 'function', 'registerHandler(event, fn)')
  handlers[event] = fn
  return true
end
exports.fire = function(event, ...)
  local h = handlers[event]
  if h then return h(...) end
end
exports.trusted = function() return io ~= nil and debug ~= nil end
log('core ready')
