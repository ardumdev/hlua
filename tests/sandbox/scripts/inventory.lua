-- untrusted mod: owns the item counts
local items = {}
exports.add = function(item, n)
  assert(type(item) == 'string' and #item <= 32, 'bad item')
  assert(math.type(n) == 'integer' and n > 0, 'bad count')
  items[item] = (items[item] or 0) + n
  return items[item]
end
exports.remove = function(item, n)
  local have = items[item] or 0
  if have < n then return false end
  items[item] = have - n
  return true
end
exports.count = function(item) return items[item] or 0 end
exports.list = function() return items end -- crosses as a copy
log('inventory ready')
