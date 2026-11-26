-- quests (host-loaded, untrusted): kill quests driven by events; probes weather across its hot reload
local inv = scripts.inventory
local ach = scripts.achievements  -- loads achievements through the resolver
local W = scripts.weather         -- a view: follows weather across unload/reload
local cur = scripts.weather.current  -- a proxy into weather v1: dies with it
local count = scripts.core.count  -- a proxy into core: dies when the host unloads core (frame 900)
local kills, done, boughtSeen, storms = 0, 0, 0, 0

local function onKilled(id)
  kills = kills + 1
  inv.add('gold', 10)
  if kills % 5 == 0 then
    done = done + 1
    inv.add('gold', 25)
    scripts.core.emit('quest_done', done)  -- nested emit from inside a handler
  end
end
scripts.core.subscribe('killed', onKilled)
scripts.core.subscribe('bought', function(item, qty) boughtSeen = boughtSeen + qty end)
scripts.core.subscribe('weather', function(kind) if kind == 'storm' then storms = storms + 1 end end)

function exports.update(f)
  if f % 100 == 0 then log('quests done ' .. done) end
end
function exports.stats() return kills, done, boughtSeen, storms end
function exports.probe()
  local ok1, a = pcall(cur)
  local ok2, b = pcall(function() return W.version() end)
  return (ok1 and 'old ok' or a) .. ' / ' .. (ok2 and ('view v' .. b) or b)
end
function exports.hermitWisdom() return scripts.hermit.wisdom() end
function exports.stopKills() return scripts.core.unsubscribe('killed', onKilled) end

-- host callbacks that call back into hlua (SPEC 2): relay emits through core, drop/dropme unload
function exports.relay(ev) return relay(ev) end
function exports.dropme() return dropme() end
function exports.drop(name) return drop(name) end
function exports.dropcore() return scripts.core.call(function() return drop('core') end) end  -- core is on the stack
-- perk: registered for quests only (timeline 721-723); keep is the first copy seen
local keep
function exports.perk() keep = keep or perk return perk() end
function exports.keptPerk() return keep() end
-- core through the proxy saved at load, then through a fresh read of scripts.core
function exports.bus(ev)
  local _, a = pcall(count, ev)
  local _, b = pcall(function() return scripts.core.count(ev) end)
  return a, b
end
