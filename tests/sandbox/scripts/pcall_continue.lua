-- hostile: catch the step limit with pcall over and over and keep working
local after = 0
exports.run = function()
  for i = 1, 10 do
    pcall(function() while true do end end)
    after = after + 1
  end
  return after
end
exports.after = function() return after end
