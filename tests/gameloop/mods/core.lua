-- core (trusted, loaded by the host): event bus + services for every mod
secret = 'core-secret'  -- a global: no other script may see it
local subs, emitted, delivered, failed, dropped, lastError = {}, 0, 0, 0, 0, 'none'

function exports.subscribe(event, fn)
  assert(type(event) == 'string' and type(fn) == 'function', 'subscribe(event, fn)')
  local list = subs[event] or {}
  subs[event] = list
  for _, h in ipairs(list) do if h == fn then return #list end end  -- same function = same proxy
  list[#list + 1] = fn
  return #list
end

function exports.unsubscribe(event, fn)
  for i, h in ipairs(subs[event] or {}) do
    if h == fn then table.remove(subs[event], i) return true end
  end
  return false
end

-- calls every handler in subscription order; a failing handler never stops the others
function exports.emit(event, ...)
  emitted = emitted + 1
  local snap = table.move(subs[event] or {}, 1, #(subs[event] or {}), 1, {})  -- handlers may (un)subscribe or emit
  for _, h in ipairs(snap) do
    local ok, err = pcall(h, ...)
    if ok then delivered = delivered + 1
    elseif tostring(err):find("script was unloaded", 1, true) then dropped = dropped + 1; exports.unsubscribe(event, h)
    else failed = failed + 1; lastError = tostring(err) end
  end
  return #snap
end

function exports.count(event) return #(subs[event] or {}) end
function exports.stats() return emitted, delivered, failed, dropped end
function exports.lastError() return lastError end
function exports.call(fn, ...) return fn(...) end  -- service: run a callback for a mod
function exports.trusted() return io ~= nil and debug ~= nil and require ~= nil end
-- reads inventory's trustedonly export (allowed: core is trusted)
function exports.audit() return scripts.inventory.setCount('audited', 1) end
log('core ready')
