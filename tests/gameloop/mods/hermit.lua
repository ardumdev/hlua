-- hermit (host-loaded with HLUA_NOIMPORT): reads no other script, but others read its exports
function exports.wisdom() return 'patience' end
function exports.own() return scripts.hermit.wisdom() end
function exports.peek()
  local ok, err = pcall(function() return scripts.core.emit end)
  return err
end
function exports.peekMissing()  -- refused before the resolver could run
  local ok, err = pcall(function() return scripts.ghost_mod end)
  return err
end
