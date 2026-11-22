-- hostile: endless mutual recursion between two scripts
exports.run = function() return scripts.rec_b.run() end
