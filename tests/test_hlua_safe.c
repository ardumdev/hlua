#include "hlua.h"
#include "minitest.h"

static hlua_Policy all = {HLUA_LIBS_ALL, 0, 0, 0};

/* Runs code in L; on error prints it and returns 0. */
static int run(lua_State *L, const char *code) {
  int ok = mt_dostring(L, code) == LUA_OK;
  if (!ok) printf("lua error: %s\n", lua_tostring(L, -1));
  lua_settop(L, 0);
  return ok;
}

static void test_safe_globals(void) {
  hlua_World *w = hlua_world_new();
  lua_State *L = hlua_state(w, hlua_load(w, "s", "", 0, NULL));
  CHECK(L != NULL);
  if (L) {
    CHECK(run(L, "assert(dofile == nil and loadfile == nil and collectgarbage == nil)"));
    CHECK(run(L, "assert(string.dump == nil and (\"\").dump == nil)"));
    CHECK(run(L, "assert(os.execute == nil and os.exit == nil and os.getenv == nil and os.remove == nil)"));
    CHECK(run(L, "assert(os.rename == nil and os.tmpname == nil and os.setlocale == nil)"));
    CHECK(run(L, "assert(type(os.time()) == 'number' and os.clock and os.date and os.difftime)"));
  }
  hlua_world_free(w);
}

/* out-of-range times must raise, not reach the Windows CRT invalid-parameter handler */
static void test_safe_date_range(void) {
  hlua_World *w = hlua_world_new();
  lua_State *L = hlua_state(w, hlua_load(w, "s", "", 0, NULL));
  CHECK(L != NULL);
  if (L) {
#if defined(_WIN32)
    CHECK(run(L, "local ok, e = pcall(os.date, '%c', 32535216000*4) assert(not ok and e:find('time out%-of%-bounds'))"));
    CHECK(run(L, "local ok, e = pcall(os.date, '!%c', -1) assert(not ok and e:find('time out%-of%-bounds'))"));
    CHECK(run(L, "local ok, e = pcall(os.date, '*t', 2^40) assert(not ok and e:find('time out%-of%-bounds'))"));
    CHECK(run(L, "pcall(os.time, {year = 100000, month = 1, day = 1})"));
#else
    CHECK(run(L, "pcall(os.date, '%c', 32535216000*4) pcall(os.date, '!%c', -1) pcall(os.date, '*t', 2^40)"));
#endif
  }
  hlua_world_free(w);
}

static void test_safe_load(void) {
  hlua_World *w = hlua_world_new();
  lua_State *L = hlua_state(w, hlua_load(w, "s", "x = 7", 5, NULL));
  CHECK(L != NULL);
  if (L) {
    CHECK(run(L, "assert(load('return 1')() == 1)"));
    CHECK(run(L, "local f, m = load('\\27Lua') assert(f == nil and m:find('binary'))"));
    CHECK(run(L, "assert(load('return 1', 'n', 'b')() == 1)"));
    CHECK(run(L, "assert(load('return x', 'n', 't', {x = 5})() == 5)"));
    CHECK(run(L, "assert(load('return x')() == 7)"));
    CHECK(run(L, "assert(not pcall(load('return x', 'n', 't', nil)))"));  /* explicit nil env kept */
  }
  hlua_world_free(w);
}

static void test_safe_setmetatable(void) {
  hlua_World *w = hlua_world_new();
  lua_State *L = hlua_state(w, hlua_load(w, "s", "", 0, NULL));
  CHECK(L != NULL);
  if (L) {
    CHECK(mt_dostring(L, "setmetatable({}, {__gc = function() end})") != LUA_OK);
    CHECK_CONTAINS(lua_tostring(L, -1), "__gc metamethods are not allowed");
    lua_settop(L, 0);
    CHECK(run(L, "assert(getmetatable(setmetatable({}, {})))"));
    CHECK(run(L, "local mt = setmetatable({}, {__index = {__gc = function() end}}) setmetatable({}, mt)"));
    CHECK(mt_dostring(L, "setmetatable(setmetatable({}, {__metatable = 1}), {})") != LUA_OK);
    CHECK_CONTAINS(lua_tostring(L, -1), "cannot change a protected metatable");
    lua_settop(L, 0);
  }
  hlua_world_free(w);
}

static void test_trusted(void) {
  hlua_World *w = hlua_world_new();
  lua_State *L = hlua_state(w, hlua_load(w, "t", "", 0, &all));
  CHECK(L != NULL);
  if (L) CHECK(run(L, "assert(string.dump and dofile and io and collectgarbage and os.getenv)"));
  hlua_world_free(w);
}

/* 1 when tostring(X) and string.format('%p', X) show X's raw address */
static int shows_raw(lua_State *L, const char *x) {
  char code[160], raw[64];
  int r = -1;
  snprintf(code, sizeof(code), "local o = %s return o, tostring(o), string.format('%%p', o)", x);
  if (luaL_loadstring(L, code) == LUA_OK && lua_pcall(L, 0, 3, 0) == LUA_OK) {
    snprintf(raw, sizeof(raw), "%p", lua_topointer(L, 1));
    r = strstr(lua_tostring(L, 2), raw) != NULL && strcmp(lua_tostring(L, 3), raw) == 0;
  }
  lua_settop(L, 0);
  return r;
}

static void test_tostring_opaque(void) {
  hlua_World *w = hlua_world_new();
  lua_State *L = hlua_state(w, hlua_load(w, "s", "", 0, NULL));
  lua_State *T = hlua_state(w, hlua_load(w, "t", "", 0, &all));
  CHECK(L != NULL && T != NULL);
  if (L && T) {
    CHECK(shows_raw(L, "{}") == 0);
    CHECK(shows_raw(L, "print") == 0);
    CHECK(shows_raw(L, "function() end") == 0);
    CHECK(run(L, "local t = {} assert(tostring(t) == tostring(t) and tostring(t) ~= tostring({}))"));
    CHECK(run(L, "local t = {} assert(string.format('%p', t) == string.format('%p', t))"));
    CHECK(run(L, "assert(string.format('%p', 1) == '(null)')"));
    /* shown values are per-state sequence ids: small, in order, never reused */
    CHECK(run(L, "function ID(o) return tonumber((string.format('%p', o):gsub('^0[xX]', '')), 16) end "
                 "A, B = {}, {} IA, IB = ID(A), ID(B) SEEN = {[IA] = true, [IB] = true} "
                 "assert(IA >= 1 and IA < 100 and IB == IA + 1, IA) "
                 "assert(tostring(A) == 'table: ' .. string.format('%p', A)) "
                 "assert(ID(string.len) == IB + 1 and coroutine.wrap(function() return ID({}) end)() == IB + 2) "
                 "for i = 1, 200 do local x = ID({}) assert(not SEEN[x]) SEEN[x] = true end"));
    lua_gc(L, LUA_GCCOLLECT);
    CHECK(run(L, "assert(ID(A) == IA and ID(B) == IB and ID(string.len) == IB + 1) "
                 "for i = 1, 200 do local x = ID({}) assert(not SEEN[x] and x < 1000) SEEN[x] = true end"));
    CHECK(shows_raw(T, "{}") == 1);
    CHECK(shows_raw(T, "print") == 1);
  }
  hlua_world_free(w);
}

static void test_remove(void) {
  hlua_World *w = hlua_world_new();
  hlua_Script s = hlua_load(w, "s", "", 0, NULL);
  hlua_Script t = hlua_load(w, "t", "", 0, &all);
  lua_State *L = hlua_state(w, s);
  CHECK(L != NULL);
  CHECK(hlua_remove(w, s, "string.rep") == HLUA_OK);
  CHECK(hlua_remove(w, s, "print") == HLUA_OK);
  CHECK(hlua_remove(w, s, "print") == HLUA_OK);  /* missing key is fine */
  if (L) CHECK(run(L, "assert(string.rep == nil and (\"x\").rep == nil and print == nil)"));
  CHECK(hlua_remove(w, s, "nope.x") == HLUA_ERROR);
  CHECK_CONTAINS(hlua_lasterror(w), "not a table: nope");
  CHECK(hlua_remove(w, t, "io.open") == HLUA_OK);
  if (hlua_state(w, t)) CHECK(run(hlua_state(w, t), "assert(io.open == nil and io.write)"));
  CHECK(hlua_remove(w, 999, "print") == HLUA_ERROR);
  hlua_world_free(w);
}

int main(void) {
  MT_RUN(test_safe_globals);
  MT_RUN(test_safe_date_range);
  MT_RUN(test_safe_load);
  MT_RUN(test_safe_setmetatable);
  MT_RUN(test_trusted);
  MT_RUN(test_remove);
  MT_RUN(test_tostring_opaque);
  return MT_DONE();
}
