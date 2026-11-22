# Downloads Lua's official test suite (opt-in via HLUA_LUA_TESTS) and applies the
# skips documented in doc/hlua/c/internals.md ("Lua's official test suite").
set(LUA_TESTS_TGZ ${CMAKE_BINARY_DIR}/lua-5.5.1-tests.tar.gz)
file(DOWNLOAD https://www.lua.org/tests/lua-5.5.1-tests.tar.gz ${LUA_TESTS_TGZ}
  EXPECTED_HASH SHA256=da07b543872dc0bb2ff12aabd0c248578d78df3eb6b67efdc537a46d455c7f31)
file(ARCHIVE_EXTRACT INPUT ${LUA_TESTS_TGZ} DESTINATION ${CMAKE_BINARY_DIR}/lua-tests)
set(LUA_TESTS_DIR ${CMAKE_BINARY_DIR}/lua-tests/lua-5.5.1-tests)

# Replace text in a suite file; fails loudly if upstream text moved, so a skip never goes silent.
function(lua_tests_patch name old new)
  file(READ ${LUA_TESTS_DIR}/${name} text)
  string(FIND "${text}" "${old}" at)
  if(at EQUAL -1)
    message(FATAL_ERROR "lua-tests patch: '${old}' not found in ${name}")
  endif()
  string(REPLACE "${old}" "${new}" text "${text}")
  file(WRITE ${LUA_TESTS_DIR}/${name} "${text}")
endfunction()

# hlua runs __gc with hooks on (src/lgc.c), so tracegc's always-pending finalizer fires
# line events inside db.lua's GC-forcing line hook and breaks its line check (db.lua:371).
# Stop tracegc only around that hook block; same-line edits keep db.lua's line numbers.
lua_tests_patch(db.lua [[a = {}; local L = nil]] [[require"tracegc".stop(); a = {}; local L = nil]])
lua_tests_patch(db.lua [[debug.sethook(nil);]] [[debug.sethook(nil); require"tracegc".start()]])
# "testing flush" needs /dev/null and /dev/full (missing on Windows and macOS); stock Lua fails it too.
if(NOT EXISTS /dev/full)
  lua_tests_patch(files.lua [[do print("testing flush")]] [[if false then print("testing flush")]])
endif()
