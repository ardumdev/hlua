-- shop (lazy, untrusted): sells items for inventory gold, announces sales on the event bus
local prices = { potion = 5, shield = 20, sword = 30 }
local inv = scripts.inventory  -- a view: each read sees inventory's current exports
local sold = 0

function exports.buy(item, qty)
  local price = prices[item]
  if not price then return false, 'no such item' end
  if not inv.take('gold', price * qty) then return false, 'not enough gold' end
  inv.add(item, qty)
  sold = sold + qty
  scripts.core.emit('bought', item, qty)
  return true, price * qty
end
function exports.sold() return sold end
-- tries inventory's trustedonly export
function exports.cheat() return scripts.inventory.setCount('gold', 999999) end
