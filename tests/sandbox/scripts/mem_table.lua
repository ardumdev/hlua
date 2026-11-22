-- hostile: grows a table until something stops it
local hoard = {}
exports.run = function() for i = 1, 1e7 do hoard[#hoard + 1] = { i } end end
