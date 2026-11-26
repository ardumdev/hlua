-- weaver (host-loaded, untrusted): coroutines inside a sandboxed mod, and errors that are not plain strings
function exports.ping() return 'pong' end

-- the per-call kill hits inside the coroutine; resume catches it there, the caller's next instruction raises it again
function exports.spin()
  local co = coroutine.create(function() while true do end end)
  coroutine.resume(co)
  while true do end
end

-- same, but the caller returns straight after the resume
function exports.spinret()
  return coroutine.resume(coroutine.create(function() while true do end end))
end

-- 64 KB strings until the 1 MB limit refuses one; the strings are garbage once the coroutine is dead
function exports.memco()
  return coroutine.resume(coroutine.create(function()
    local t = {}
    for i = 1, 32 do t[i] = string.rep('x', 65536) end
  end))
end

function exports.pcallyield()
  local co = coroutine.wrap(function()
    local ok, v = pcall(function() return coroutine.yield('a') .. 'b' end)
    return tostring(ok) .. ':' .. v
  end)
  return co(), co('x')
end

-- each level resumes the next: the C-call limit stops it
local function nest() return coroutine.wrap(nest)() end
function exports.nest()
  local ok, e = pcall(nest)
  return ok, (e:gsub('^.*: ', ''))  -- each wrap level adds a 'weaver:N: ' prefix: keep the text after the last one
end

function exports.closeco()
  local closed = 'no'
  local co = coroutine.create(function()
    local x <close> = setmetatable({}, { __close = function() closed = 'yes' end })
    coroutine.yield()
  end)
  coroutine.resume(co)
  return coroutine.close(co), closed, coroutine.status(co)
end

exports.co = coroutine.create(function() end)  -- a thread in the exports table: other scripts get a proxy
function exports.thread() return exports.co end

local raisers = {
  table = function() error({}) end,
  ['nil'] = function() error(nil) end,
  tostring = function() error(setmetatable({}, { __tostring = function() return 'tostring was called' end })) end,
  number = function() error(42) end,
  big = function() error('BIG' .. string.rep('e', 400000), 0) end,  -- 400003 bytes: a 1 MB string does not fit the 1 MB limit
}
function exports.raise(kind) raisers[kind]() end
