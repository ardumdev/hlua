-- hostile: a deeply nested table sent to another script
exports.run = function()
  local t = {}
  for i = 1, 1000 do t = { t } end
  return scripts.inventory.count(t)
end
