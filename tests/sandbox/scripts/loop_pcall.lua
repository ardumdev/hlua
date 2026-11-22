-- hostile: infinite loop inside pcall, hoping to swallow the limit and go on
exports.run = function()
  pcall(function() while true do end end)
  return 'escaped pcall'
end
