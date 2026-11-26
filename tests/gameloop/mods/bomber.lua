-- bomber (host-loaded, untrusted): stack and nesting bombs on frames 350-353
local function deep() return 1 + deep() end
local function gsubBomb(s) return (string.gsub(s, '.', gsubBomb)) end
local function viaCore() return scripts.core.call(viaCore) end
function exports.update(f)
  if f == 350 then return deep() end
  if f == 351 then return gsubBomb('x') end
  if f == 352 then return viaCore() end
  if f == 353 then local t = {} for i = 1, 200 do t = { t } end return t end
  return 0
end
