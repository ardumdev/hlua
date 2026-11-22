local helper = scripts.helper
exports.test_double = function() assert(helper.double(21) == 42) end
exports.test_plain = function() assert(#string.rep("x", 10) == 10) end
exports.not_a_test = function() error("must not run") end
