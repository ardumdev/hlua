local s = string.rep("ab", 1000)
function update(x) return #s + (x or 0) end
