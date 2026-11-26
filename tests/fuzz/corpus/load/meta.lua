local t = setmetatable({}, {__index = function(_, k) return k end, __add = function() return 1 end})
function f(x) return t.foo, t + 1 end
