exports.run = function()
  local t = {}
  for i = 1, 40 do t[i] = i end
  return spawn(table.unpack(t, 1, 40))
end
