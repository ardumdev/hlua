-- player (host-loaded, untrusted): the "AI" that shops and spawns goblins using the host random()
local shop = scripts.shop        -- loads shop, which loads inventory
local inv = scripts.inventory
local failedBuys = 0
inv.add('gold', 100)

function exports.update(f)
  if f % 3 == 0 then
    local r = random(10)
    local item = r <= 5 and 'potion' or r <= 7 and 'shield' or r == 8 and 'sword' or nil
    if item and not shop.buy(item, 1) then failedBuys = failedBuys + 1 end
  end
  if f % 7 == 0 then spawn('goblin', random(201) - 101, random(201) - 101) end
  if f % 100 == 0 then
    log('player at ' .. f)
    saveState('player', { frame = f, gold = inv.count('gold'), failedBuys = failedBuys })
  end
end
function exports.failedBuys() return failedBuys end
function exports.probeMissing()
  local ok, err = pcall(function() return scripts.dlc_pack.run end)
  return err
end
function exports.probeBadName()
  local ok, err = pcall(function() return scripts['../core'] end)
  return err
end
function exports.restore() local t = loadState('player') return t.frame, t.gold, t.failedBuys end
