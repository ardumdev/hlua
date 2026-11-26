-- spool (loaded by the timeline, frame 654): reads and calls weaver's exports from another script
-- weaver's thread crosses as a proxy: resumed here, it runs in weaver
function exports.co() local co = scripts.weaver.co return type(co), coroutine.resume(co), coroutine.status(co) end
function exports.thread() local ok, co = pcall(scripts.weaver.thread) return ok, rawequal(co, scripts.weaver.co) end
function exports.raise(kind)
  local ok, e = pcall(scripts.weaver.raise, kind)
  return ok, type(e), #e > 64 and #e or e
end
