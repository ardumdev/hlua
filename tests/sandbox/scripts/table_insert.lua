-- hostile: every insert at the front shifts 100k elements
exports.run = function()
  local t = {}
  for i = 1, 1e5 do t[i] = i end
  while true do table.insert(t, 1, 0) end
end
