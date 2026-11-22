#include "hlua_int.h"
#include "minitest.h"

static hlua_Policy steps(uint64_t frame, uint64_t call) {
  hlua_Policy p = {HLUA_LIBS_SAFE, 0, frame, call};
  return p;
}

static void expect_load_fails(const char *code, hlua_Policy p, const char *msg) {
  hlua_World *w = hlua_world_new();
  CHECK(hlua_load(w, "x", code, strlen(code), &p) == 0);
  CHECK_CONTAINS(hlua_lasterror(w), msg);
  hlua_world_free(w);
}

static void test_frame_loops(void) {
  hlua_Policy p = steps(100000, 0);
  expect_load_fails("while true do end", p, "hlua: step budget exhausted");
  expect_load_fails("while true do pcall(function() while true do end end) end", p,
                    "hlua: step budget exhausted");
  expect_load_fails("coroutine.wrap(function() while true do end end)()", p,
                    "hlua: step budget exhausted");
  expect_load_fails("while true do pcall(coroutine.wrap(function() while true do end end)) end", p,
                    "hlua: step budget exhausted");
}

/* script code that runs while the core has hooks off (message handler, __close of a dead coroutine) */
static void test_handlers_metered(void) {
  hlua_Policy p = steps(100000, 0);
  expect_load_fails("xpcall(function() while true do end end, function() while true do end end)", p,
                    "hlua: step budget exhausted");
  expect_load_fails("coroutine.wrap(function() local x <close> = setmetatable({}, "
                    "{__close = function() while true do end end}) while true do end end)()", p,
                    "hlua: step budget exhausted");
  expect_load_fails("local co = coroutine.create(function() local x <close> = setmetatable({}, "
                    "{__close = function() while true do end end}) while true do end end) "
                    "coroutine.resume(co) coroutine.close(co) while true do end", p,
                    "hlua: step budget exhausted");
}

/* calls global fn of the script through hs_pcall; returns status, error message in *err */
static int call(HScript *hs, const char *fn, char *err, size_t errlen) {
  int st;
  err[0] = 0;
  lua_getglobal(hs->L, fn);
  st = hs_pcall(hs, hs->L, 0, 0);
  if (st != LUA_OK) {
    const char *m = lua_tostring(hs->L, -1);
    snprintf(err, errlen, "%s", m ? m : "(nil)");
    lua_pop(hs->L, 1);
  }
  return st;
}

static int fin_marked;

static int c_mark(lua_State *L) {
  (void)L;
  fin_marked = 1;
  return 0;
}

/* __gc of a trusted script with step limits is metered like other script code */
static void test_finalizers_metered(void) {
  hlua_Policy t = {HLUA_LIBS_ALL, 0, 100000, 0}, safe = steps(100000, 0);
  const char *keep = "keep = setmetatable({}, {__gc = function() mark() while true do end end}) "
                     "function spin() while true do end end";
  const char *ca = "exports.f = function() end";
  const char *cb = "function spin() local f = scripts.A.f while true do end end";
  char err[256];
  hlua_World *w;
  hlua_Script s;
  HScript *hs;
  size_t n0;
  int i;
  /* collected while the chunk runs */
  expect_load_fails("setmetatable({}, {__gc = function() while true do end end}) collectgarbage()",
                    t, "hlua: step budget exhausted");
  /* collected at close (hlua_unload, then hlua_world_free): an exhausted script still runs it, cut off */
  for (i = 0; i < 2; i++) {
    w = hlua_world_new();
    s = hlua_load(w, "k", keep, strlen(keep), &t);
    hs = hw_script(w, s);
    CHECK(hs != NULL);
    if (!hs) { hlua_world_free(w); return; }
    lua_register(hs->L, "mark", c_mark);
    CHECK(call(hs, "spin", err, sizeof err) != LUA_OK);
    fin_marked = 0;
    if (i == 0) CHECK(hlua_unload(w, s) == HLUA_OK);
    hlua_world_free(w);
    CHECK(fin_marked);
  }
  /* a killed script's proxies (C __gc) are still queued and released */
  w = hlua_world_new();
  CHECK(hlua_load(w, "A", ca, strlen(ca), NULL) != 0);
  s = hlua_load(w, "B", cb, strlen(cb), &safe);
  hs = hw_script(w, s);
  CHECK(hs != NULL);
  if (!hs) { hlua_world_free(w); return; }
  CHECK(call(hs, "spin", err, sizeof err) != LUA_OK);
  CHECK(hs->killed && hs->exhausted);
  lua_gc(hs->L, LUA_GCCOLLECT);  /* proxy finalizers wait for the budget too */
  n0 = w->nreleased;
  hlua_world_tick(w);
  CHECK(w->npending == 0 && w->nreleased > n0);
  hlua_world_free(w);
}

static int warned;

static void c_warn(void *ud, const char *msg, int tocont) {
  (void)ud; (void)msg; (void)tocont;
  warned = 1;
}

/* a finalizer due while its script is out of budget (frame or call limit) is not dropped:
   it waits in the queue and runs at the next tick */
static void test_finalizers_deferred(void) {
  hlua_Policy pol[2] = {{HLUA_LIBS_ALL, 0, 100000, 0}, {HLUA_LIBS_ALL, 0, 0, 50000}};
  const char *code = "function drop() setmetatable({}, {__gc = function() for i = 1, 5000 do end mark() end}) end "
                     "function spin() while true do end end";
  /* at close the looping finalizer runs first (reverse order) and must not starve the second */
  const char *two = "keep = {setmetatable({}, {__gc = function() mark() end}), "
                    "setmetatable({}, {__gc = function() while true do end end})} "
                    "function spin() while true do end end";
  char err[256];
  hlua_World *w;
  hlua_Script s;
  HScript *hs;
  int i;
  for (i = 0; i < 2; i++) {
    w = hlua_world_new();
    s = hlua_load(w, "d", code, strlen(code), &pol[i]);
    hs = hw_script(w, s);
    CHECK(hs != NULL);
    if (!hs) { hlua_world_free(w); return; }
    lua_register(hs->L, "mark", c_mark);
    lua_setwarnf(hs->L, c_warn, NULL);
    CHECK(call(hs, "drop", err, sizeof err) == LUA_OK);
    CHECK(call(hs, "spin", err, sizeof err) != LUA_OK);
    fin_marked = warned = 0;
    lua_gc(hs->L, LUA_GCCOLLECT);
    CHECK(!fin_marked && !warned);
    hlua_world_tick(w);
    CHECK(fin_marked && !warned);
    hlua_world_free(w);
  }
  w = hlua_world_new();
  s = hlua_load(w, "c", two, strlen(two), &pol[0]);
  hs = hw_script(w, s);
  CHECK(hs != NULL);
  if (!hs) { hlua_world_free(w); return; }
  lua_register(hs->L, "mark", c_mark);
  CHECK(call(hs, "spin", err, sizeof err) != LUA_OK);
  fin_marked = 0;
  CHECK(hlua_unload(w, s) == HLUA_OK);
  CHECK(fin_marked);
  hlua_world_free(w);
}

/* a finalizer killed outside hs_pcall (here at tick) must not leave the count-1 hook armed */
static void test_finalizer_kill_rearms(void) {
  hlua_Policy p = {HLUA_LIBS_ALL, 0, 0, 50000};
  const char *code = "function drop() setmetatable({}, {__gc = function() while true do end end}) end "
                     "function spin() while true do end end function ok() end";
  char err[256];
  hlua_World *w = hlua_world_new();
  hlua_Script s = hlua_load(w, "r", code, strlen(code), &p);
  HScript *hs = hw_script(w, s);
  CHECK(hs != NULL);
  if (!hs) { hlua_world_free(w); return; }
  CHECK(call(hs, "drop", err, sizeof err) == LUA_OK);
  CHECK(call(hs, "spin", err, sizeof err) != LUA_OK);
  lua_gc(hs->L, LUA_GCCOLLECT);  /* deferred: out of call budget */
  hlua_world_tick(w);            /* runs it; the loop is killed by the call limit */
  CHECK(call(hs, "ok", err, sizeof err) == LUA_OK);
  CHECK(lua_gethookcount(hs->L) == HLUA_HOOKSTEP);
  hlua_world_free(w);
}

static void test_exhausted_until_tick(void) {
  hlua_World *w = hlua_world_new();
  hlua_Policy p = steps(100000, 0);
  const char *code = "function spin() while true do end end function ok() return 1 end";
  char err[256];
  hlua_Script s = hlua_load(w, "s", code, strlen(code), &p);
  HScript *hs = hw_script(w, s);
  CHECK(hs != NULL);
  if (!hs) { hlua_world_free(w); return; }
  CHECK(call(hs, "spin", err, sizeof err) != LUA_OK);
  CHECK_CONTAINS(err, "hlua: step budget exhausted");
  CHECK(call(hs, "ok", err, sizeof err) != LUA_OK);
  CHECK_CONTAINS(err, "hlua: step budget exhausted");
  hlua_world_tick(w);
  CHECK(call(hs, "ok", err, sizeof err) == LUA_OK);
  CHECK(lua_gettop(hs->L) == 0);
  hlua_world_free(w);
}

static void test_call_limit(void) {
  hlua_World *w = hlua_world_new();
  hlua_Policy p = steps(0, 50000);
  const char *code = "function spin() for i = 1, 1e9 do end end function ok() return 1 end";
  char err[256];
  hlua_Script s = hlua_load(w, "s", code, strlen(code), &p);
  HScript *hs = hw_script(w, s);
  CHECK(hs != NULL);
  if (!hs) { hlua_world_free(w); return; }
  CHECK(call(hs, "spin", err, sizeof err) != LUA_OK);
  CHECK_CONTAINS(err, "hlua: call step limit exceeded");
  CHECK(call(hs, "ok", err, sizeof err) == LUA_OK);
  hlua_world_free(w);
}

static int tick_in_inner = 0, inner_status = -1;

/* white-box re-entry: runs global spin through a nested hs_pcall from inside an entry */
static int c_inner(lua_State *L) {
  void *ud;
  HScript *hs;
  lua_getallocf(L, &ud);
  hs = (HScript *)ud;
  lua_getglobal(L, "spin");
  inner_status = hs_pcall(hs, L, 0, 0);
  lua_settop(L, 0);
  if (tick_in_inner) hlua_world_tick(hs->w);
  return 0;
}

/* outer enters, inner (nested) gets killed; the kill must outlive the inner return */
static void check_nested(hlua_Policy p, int tick) {
  hlua_World *w = hlua_world_new();
  const char *code = "function spin() for i = 1, 1e9 do end end function ok() return 1 end "
                     "function outer() inner() done = true end";
  char err[256];
  hlua_Script s = hlua_load(w, "n", code, strlen(code), &p);
  HScript *hs = hw_script(w, s);
  CHECK(hs != NULL);
  if (!hs) { hlua_world_free(w); return; }
  lua_register(hs->L, "inner", c_inner);
  tick_in_inner = tick;
  inner_status = -1;
  CHECK(call(hs, "outer", err, sizeof err) != LUA_OK);
  CHECK(inner_status != LUA_OK && inner_status != -1);
  CHECK_CONTAINS(err, "hlua: call step limit exceeded");
  lua_getglobal(hs->L, "done");
  CHECK(lua_isnil(hs->L, -1));
  lua_pop(hs->L, 1);
  CHECK(call(hs, "ok", err, sizeof err) == LUA_OK);  /* kill cleared by the outermost return */
  tick_in_inner = 0;
  hlua_world_free(w);
}

static void test_nested_entry(void) {
  check_nested(steps(0, 50000), 0);
}

/* tick during an entry clears 'exhausted' but keeps the kill, so the rest of the entry
   fails as a per-call kill and the next call runs without another tick */
static void test_tick_while_running(void) {
  check_nested(steps(100000, 0), 1);
}

static void test_alloc_charge(void) {
  hlua_World *w = hlua_world_new();
  const char *code = "local s = string.rep('x', 64000000)";
  uint64_t st = 0;
  hlua_Script s = hlua_load(w, "a", code, strlen(code), NULL);
  CHECK(s != 0);
  CHECK(hlua_usage(w, s, NULL, &st) == HLUA_OK);
  CHECK(st >= 1000000);
  hlua_world_free(w);
}

static void test_trusted_unlimited(void) {
  hlua_World *w = hlua_world_new();
  hlua_Policy p = {HLUA_LIBS_ALL, 0, 0, 0};
  const char *code = "local n = 0 for i = 1, 10000000 do n = n + 1 end";
  uint64_t st = 0;
  hlua_Script s = hlua_load(w, "t", code, strlen(code), &p);
  CHECK(s != 0);
  CHECK(hlua_usage(w, s, NULL, &st) == HLUA_OK);
  CHECK(st > 0);
  hlua_world_free(w);
}

static void test_pattern_charged(void) {
  expect_load_fails("local r = ('a'):rep(30):find(('a*'):rep(30)..'b')", steps(1000000, 0),
                    "hlua: step budget exhausted");
}

int main(void) {
  MT_RUN(test_frame_loops);
  MT_RUN(test_handlers_metered);
  MT_RUN(test_finalizers_metered);
  MT_RUN(test_finalizers_deferred);
  MT_RUN(test_finalizer_kill_rearms);
  MT_RUN(test_exhausted_until_tick);
  MT_RUN(test_call_limit);
  MT_RUN(test_nested_entry);
  MT_RUN(test_tick_while_running);
  MT_RUN(test_alloc_charge);
  MT_RUN(test_trusted_unlimited);
  MT_RUN(test_pattern_charged);
  return MT_DONE();
}
