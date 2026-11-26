-- loom (loaded by the timeline as loom, loom_b and loom_c, SPEC 13): coroutines across scripts and the host
function exports.ping() return 'pong' end

-- wait is a host callback that yields: the yield leaves this script for whoever resumes the calling coroutine
function exports.nap(n) return 'woke@' .. wait(n) end

-- the host holds this coroutine and resumes it with the frame number when its wait is over
function exports.quest(b, c)
  return coroutine.create(function()
    local t = { 'start@' .. wait(1) }
    t[2] = scripts[b].nap(2)  -- b's wait yields across the script call
    local gen = coroutine.create(function(x) return x + coroutine.yield(x * 2) end)
    t[3] = scripts[c].drive(gen, 5)  -- c gets a proxy; its resumes run here
    return table.concat(t, ',')
  end)
end

-- resumes a coroutine twice, feeding the first yield back
function exports.drive(co, x)
  local ok1, a = coroutine.resume(co, x)
  local ok2, b = coroutine.resume(co, a)
  return tostring(ok1 and ok2) .. ':' .. tostring(a) .. ':' .. tostring(b) .. ':' .. coroutine.status(co)
end
