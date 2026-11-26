-- weather v1 (host-loaded, untrusted): hot-reloaded at frame 450 by v2/weather.lua
local kinds = { 'sun', 'rain', 'fog', 'storm' }
local current, changes, days = 'sun', 0, 0

function exports.current() return current end
function exports.version() return 1 end
function exports.update(f)
  if f % 25 == 0 then
    current = kinds[random(4)]
    changes = changes + 1
    saveState('weather', { current = current, changes = changes })
    scripts.core.emit('weather', current)
  end
end
function exports.stats() return changes, days end
scripts.core.subscribe('day', function() days = days + 1 end)
