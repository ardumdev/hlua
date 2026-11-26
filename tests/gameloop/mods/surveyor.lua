-- surveyor (loaded by the timeline under each policy, SPEC 12): every global, library field and metatable entry
-- the script can reach, as sorted "path type" lines; the host compares them with surface.txt
local function child(path, k)
  if type(k) ~= 'string' then return path .. '[' .. tostring(k) .. ']' end
  return path == '' and k or path .. '.' .. k
end

function exports.survey()
  local out, seen, queue = {}, { [_G] = true }, { { '', _G } }
  local function add(path, v)
    out[#out + 1] = path .. ' ' .. type(v)
    if type(v) == 'table' and not seen[v] then seen[v] = true; queue[#queue + 1] = { path, v } end
  end
  local function meta(label, v)  -- getmetatable is the only way into a metatable from untrusted code
    local mt = getmetatable(v)
    if mt ~= nil then add('getmetatable(' .. label .. ')', mt) end
  end
  meta("''", '')
  local ok, view = pcall(function() return scripts.core end)
  if ok then meta('scripts.core', view) else out[#out + 1] = 'scripts.core error' end
  local i = 1
  while queue[i] do  -- breadth first: a table shared by two paths is walked under the shorter one
    local path, t = queue[i][1], queue[i][2]
    i = i + 1
    local keys = {}
    for k in next, t do keys[#keys + 1] = k end  -- raw: no __index/__pairs runs
    table.sort(keys, function(a, b) return child('', a) < child('', b) end)
    for _, k in ipairs(keys) do add(child(path, k), rawget(t, k)) end
    meta(path == '' and '_G' or path, t)
  end
  table.sort(out)
  return table.concat(out, '\n')
end

-- removed functions stay unreachable through a rewired _ENV or load's env argument: counts of non-nil values
local probe = 'return dofile, loadfile, collectgarbage, require, io, debug, package, string.dump, os.execute, os.exit, os.getenv, os.remove'
local function count(...)
  local n = 0
  for i = 1, select('#', ...) do if select(i, ...) ~= nil then n = n + 1 end end
  return n
end
function exports.rewire()
  local viaG = count(load(probe, '=probe', 't', _G)())
  local viaIndex = count(load(probe, '=probe', 't', setmetatable({}, { __index = _G }))())
  local _ENV = setmetatable({}, { __index = _G })
  return viaG, viaIndex, count(dofile, loadfile, collectgarbage, require, io, debug, package, string.dump, os.execute, os.exit, os.getenv, os.remove)
end

-- load's env argument does not bring binary chunks back (mode is forced to text)
function exports.binenv() return select(2, load('\27Lua', 'x', 'b', {})) end

-- a 2 GiB request ends in the memory error, not a crash
function exports.bigrep() return #string.rep('x', 2^31) end
