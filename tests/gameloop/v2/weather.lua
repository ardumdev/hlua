-- weather v2: loaded by the host at frame 451 (not reachable through the resolver); restores v1's saved state
local kinds = { 'sun', 'rain', 'fog', 'storm', 'snow' }
local saved = loadState('weather')
local current, changes, days = saved.current, saved.changes, 0

function exports.current() return current end
function exports.version() return 2 end
function exports.update(f)
  if f % 25 == 0 then
    current = kinds[random(5)]
    changes = changes + 1
    saveState('weather', { current = current, changes = changes })
    scripts.core.emit('weather', current)
  end
end
function exports.stats() return changes, days end
scripts.core.subscribe('day', function() days = days + 1 end)
