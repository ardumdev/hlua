-- hostile: after the budget runs out, a __close handler tries to keep running
exports.run = function()
  local guard <close> = setmetatable({}, { __close = function() while true do end end })
  while true do end
end
