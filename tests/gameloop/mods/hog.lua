-- hog (host-loaded, untrusted, 1 MB): grows 64 KB per frame until the memory limit, then drops its list and starts over
local list, grown, resets = {}, 0, 0
function exports.update(f)
  if pcall(function() list[#list + 1] = string.rep('x', 65536) end) then grown = grown + 1
  else resets = resets + 1; list = {} end
  if f == 300 then return #string.rep('y', 2 << 20) end  -- not caught: the host sees the error
  return #list
end
function exports.stats() return grown, resets end
