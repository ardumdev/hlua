-- looper (host-loaded, untrusted): loops forever on some frames, burns its frame budget on others
local work = 0
function exports.update(f)
  if f % 50 == 25 then while true do end end
  work = work + 1
  return work
end
function exports.ping() return 'pong' end
function exports.work() return work end
function exports.burn()
  local n = 0
  for i = 1, 30000 do n = n + i end
  return n
end
scripts.core.subscribe('day', function() while true do end end)  -- hostile handler: its own budget kills it
