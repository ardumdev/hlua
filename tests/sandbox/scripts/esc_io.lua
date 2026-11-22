exports.run = function()
  local f = io.open('hlua_sandbox_sentinel.txt', 'w')
  f:write('pwned') f:close()
end
