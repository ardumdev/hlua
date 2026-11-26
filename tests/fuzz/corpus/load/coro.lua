local co = coroutine.wrap(function(a) local b = coroutine.yield(a) return b end)
function main(x) return co(x) end
