-- hostile: makes another script loop; the callee must pay
exports.run = function() return scripts.loop_victim.spin() end
