-- hostile: infinite loop in an xpcall message handler
exports.run = function()
  xpcall(error, function() while true do end end)
  return 'escaped xpcall'
end
