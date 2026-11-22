-- hostile: doubling string concatenation
exports.run = function() local s = 'x' while true do s = s .. s end end
