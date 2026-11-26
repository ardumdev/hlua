-- hostile: resumes another script's endless coroutine; it runs in its owner, under the owner's limits
exports.run = function() return coroutine.resume(scripts.loop_victim.spinco) end
