-- tries to see other scripts' globals and internals through their views
exports.run = function()
  local found = {}
  local probes = {
    io = function() return scripts.core.io end,             -- trusted core's globals
    debug = function() return scripts.core.debug end,
    handlers = function() return scripts.core.handlers end, -- core's local
    items = function() return scripts.inventory.items end,  -- inventory's local
    exports = function() return scripts.inventory.exports end,
    G = function() return scripts.inventory._G end,
    log = function() return scripts.inventory.log end,
    rawitems = function() return rawget(_G, 'items') end,
  }
  for name, p in pairs(probes) do
    local ok, v = pcall(p)
    if ok and v ~= nil then found[#found + 1] = name end
  end
  table.sort(found)
  return #found == 0 and 'none' or table.concat(found, ',')
end
