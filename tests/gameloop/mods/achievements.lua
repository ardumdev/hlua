-- achievements (lazy, loaded by quests): unlocks on quest_done, announces through a host callback
local say = announce  -- a saved copy: it keeps failing after the host unregisters announce
local unlocked, failedSay, lastSay = 0, 0, 'none'

scripts.core.subscribe('quest_done', function(n)
  if n % 3 == 0 then
    unlocked = unlocked + 1
    local ok, err = pcall(say, 'achievement ' .. unlocked)
    if not ok then failedSay = failedSay + 1; lastSay = err end
  end
end)

function exports.stats() return unlocked, failedSay, lastSay end
function exports.announceType() return type(announce) end
function exports.perkType() return type(perk) end  -- perk is registered for quests only
