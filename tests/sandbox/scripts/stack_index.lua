-- hostile: __index that calls table.concat on itself (C recursion via table.concat)
local t
t = setmetatable({}, { __index = function() return table.concat(t, ',', 1, 1) end })
exports.run = function() return t[1] end
