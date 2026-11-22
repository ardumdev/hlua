-- hostile: __tostring that formats itself again (C recursion via string.format)
local t = setmetatable({}, { __tostring = function(self) return string.format('%s', self) end })
exports.run = function() return string.format('%s', t) end
