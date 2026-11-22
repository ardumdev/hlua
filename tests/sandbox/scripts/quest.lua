-- untrusted mod: uses inventory, shop, core and the safe API
local goblin, done = nil, false
exports.start = function()
  scripts.inventory.add('gold', 50)
  local ok, cost = scripts.shop.buy('sword', 2)
  goblin = spawn('goblin', 5, 5)
  -- this function crosses into core as a proxy; core calls back into quest later
  scripts.core.registerHandler('kill', function(id)
    if id == goblin and not done then done = true; scripts.inventory.add('gold', 7) end
    return done
  end)
  return ok, cost, goblin
end
exports.isDone = function() return done end
exports.copyIsolated = function()
  local t = scripts.inventory.list() -- a copy: changing it must not change inventory
  t.gold = 1000000
  return scripts.inventory.count('gold'), t.sword
end
exports.sameProxy = function() return scripts.inventory.count == scripts.inventory.count end
exports.hitFor = function(atk, def) return scripts.core.damage(atk, def) end
exports.goblinKind = function() return (getEntity(goblin)) end
log('quest ready')
