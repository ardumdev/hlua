-- helper for loop_cross (loaded through the resolver)
exports.spin = function() while true do end end
exports.spinco = coroutine.create(function() while true do end end) -- for esc_coroutine
log('loop_victim ready')
