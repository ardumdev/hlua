-- inventory (lazy, untrusted): item counts; setCount is an admin export only trusted scripts may read
local counts = {}
trustedonly.setCount = true

function exports.add(item, n)
  assert(type(item) == 'string' and math.type(n) == 'integer' and n > 0, 'add(item, n)')
  counts[item] = (counts[item] or 0) + n
  return counts[item]
end
function exports.take(item, n)
  if (counts[item] or 0) < n then return false end
  counts[item] = counts[item] - n
  return true
end
function exports.count(item) return counts[item] or 0 end
function exports.list()  -- crosses as a copy
  local t = {}
  for k, v in pairs(counts) do t[k] = v end
  return t
end
function exports.setCount(item, n) counts[item] = n return n end
