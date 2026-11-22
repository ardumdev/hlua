-- hostile: cyclic load, a needs b at load time and b needs a
local v = scripts.cyc_load_b.value
exports.run = function() return v end
exports.value = 1
