-- tries to change another script's exports through its view or the scripts table
exports.run = function()
  local tries = {
    { 'assign', function() scripts.inventory.add = function() return 999 end end },
    { 'setmeta', function() setmetatable(scripts.inventory, nil) end },
    { 'meta_index', function() getmetatable(scripts.inventory).__index = function() return 999 end end },
    { 'replace', function() scripts.inventory = {} end },
    { 'rawset', function() rawset(scripts.inventory, 'add', function() return 999 end) end },
    { 'rawreplace', function() rawset(scripts, 'inventory', { add = function() return 999 end }) end },
  }
  local refused, allowed = {}, {}
  for _, t in ipairs(tries) do
    local list = pcall(t[2]) and allowed or refused
    list[#list + 1] = t[1]
  end
  scripts.inventory.add('tamper', 1) -- after rawset this hits only this script's own copy
  return 'refused=' .. table.concat(refused, ',') .. ' own-view-only=' .. table.concat(allowed, ',')
end
