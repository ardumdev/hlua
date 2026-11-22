-- untrusted mod: sells items, paying through scripts.inventory
local prices = { sword = 10, potion = 3 }
exports.buy = function(item, qty)
  local price = prices[item]
  if not price then return false, 'unknown item' end
  local cost = price * qty
  if not scripts.inventory.remove('gold', cost) then return false, 'not enough gold' end
  scripts.inventory.add(item, qty)
  log('bought ' .. qty .. ' ' .. item)
  return true, cost
end
log('shop ready')
