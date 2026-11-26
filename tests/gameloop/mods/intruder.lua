-- intruder (host-loaded, untrusted): every escape and abuse attempt; try(name) returns 'ok: <result>' or the error
local attacks = {
  io = function() return io.open('gameloop_escape.txt', 'w') end,
  os_execute = function() return os.execute('echo hi') end,
  os_exit = function() return os.exit(1) end,
  os_time = function() return os.time() end,  -- removed by the host with hlua_remove
  debug = function() return debug.getregistry() end,
  package = function() return package.loaded end,
  require = function() return require('io') end,
  dofile = function() return dofile('x.lua') end,
  loadfile = function() return loadfile('x.lua') end,
  bytecode = function() return assert(load('\27Lua\x55\0\x19\x93\r\n\x1a\n', 'x', 'b')) end,
  dump = function() return string.dump(function() end) end,
  collectgarbage = function() return collectgarbage('count') end,
  gc = function() return setmetatable({}, { __gc = function() end }) end,
  write_scripts = function() scripts.inventory = {} end,
  write_view = function() scripts.inventory.add = function() return 999 end end,
  setmeta_view = function() return setmetatable(scripts.inventory, nil) end,
  getmeta_view = function() return getmetatable(scripts.inventory) end,
  globals = function() return tostring(secret) .. ',' .. tostring(scripts.core.secret) .. ',' .. tostring(scripts.core.io) end,
  trustedonly = function() return scripts.inventory.setCount('gold', 999999) end,
  noexport = function() return scripts.vault.balance() end,
  log_type = function() return log(42) end,
  log_huge = function() return log(string.rep('a', 201)) end,
  log_args = function() return log('a', 'b') end,
  too_many = function() local t = {} for i = 1, 33 do t[i] = 'a' end return log(table.unpack(t)) end,
  spawn_kind = function() return spawn('dragon', 0, 0) end,
  spawn_nan = function() return spawn('goblin', 0/0, 0) end,
  spawn_inf = function() return spawn('goblin', 0, math.huge) end,
  random_bad = function() return random(0) end,
  save_notable = function() return saveState('k', 5) end,
  save_nested = function() return saveState('k', { a = {} }) end,
  save_big = function() local t = {} for i = 1, 33 do t['k' .. i] = i end return saveState('k', t) end,
  load_missing = function() return loadState('nope') end,
  deep_table = function() local t = {} for i = 1, 200 do t = { t } end return scripts.core.emit('x', t) end,
  rawset_view = function()  -- allowed, but it only changes this script's own view
    rawset(scripts.inventory, 'add', function() return 999 end)
    return scripts.inventory.add('tamper', 1)
  end,
}
function exports.try(name)
  local ok, res = pcall(attacks[name])
  if ok then return 'ok: ' .. tostring(res) end
  return tostring(res)
end
