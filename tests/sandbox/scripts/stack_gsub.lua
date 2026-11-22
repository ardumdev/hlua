-- hostile: recursion through string.gsub with a function replacement (C frames each level)
local function f(s) return (string.gsub(s, '.', f)) end
exports.run = function() return f('x') end
