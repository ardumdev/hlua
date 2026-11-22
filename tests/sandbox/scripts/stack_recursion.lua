-- hostile: unbounded Lua recursion
local function f() return 1 + f() end
exports.run = function() return f() end
