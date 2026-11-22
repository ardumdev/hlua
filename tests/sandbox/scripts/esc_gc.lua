exports.run = function() return setmetatable({}, { __gc = function() end }) end
