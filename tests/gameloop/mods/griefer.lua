-- griefer (host-loaded, untrusted): a broken event handler and a spawn flood
scripts.core.subscribe('bought', function() error('griefer handler broke') end)
local flood = 'none'
function exports.update(f)
  if f == 150 then
    for i = 1, 100 do
      local ok, err = pcall(spawn, 'chest', i, -i)
      if not ok then flood = (i - 1) .. ' then ' .. err break end
    end
  end
end
function exports.flood() return flood end
