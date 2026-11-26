#include <stdlib.h>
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

/* each C loop must be charged: one call over big input exceeds the call limit */
static void test_stdlib_loops_charged(void) {
  static const char *const body[] = {
    "math.min(s2:byte(1, -1))",
    "math.max(s2:byte(1, -1))",
    "utf8.char(s2:byte(1, -1))",
    "utf8.char(num)",
    "utf8.len(s)",
  };
  size_t i;
  for (i = 0; i < sizeof body / sizeof *body; i++) {
    char code[512], err[256];
    hlua_World *w = hlua_world_new();
    hlua_Policy p = steps(0, 100000);
    hlua_Script s;
    HScript *hs;
    snprintf(code, sizeof code,
             "s2 = ('a'):rep(200000) "
             "num = ('0'):rep(1000000) .. '1' s = ('a'):rep(1000000) "
             "function run() for i = 1, 100 do %s end end", body[i]);
    s = hlua_load(w, "s", code, strlen(code), &p);
    hs = hw_script(w, s);
    CHECK(hs != NULL);
    if (hs) {
      CHECK(call(hs, "run", err, sizeof err) != LUA_OK);
      CHECK_CONTAINS(err, "hlua: call step limit exceeded");
    }
    hlua_world_free(w);
  }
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


/* F3: '<' on NUL-filled strings walks them segment by segment; distinct
   strings so a pointer shortcut can't skip the work. Unbounded, 100 rounds take seconds. */
static void test_string_lt_charged(void) {
  hlua_Policy p = {HLUA_LIBS_SAFE, 16u << 20, 0, 1000000};
  expect_load_fails("local a, b = ('\\0'):rep(3*2^20), ('\\0'):rep(3*2^20)"
                    " for i = 1, 100 do local _ = a < b end", p, "hlua: call step limit exceeded");
}

/* F15: '==' on two distinct equal long strings is a full memcmp. */
static void test_long_eq_charged(void) {
  hlua_Policy p = {HLUA_LIBS_SAFE, 16u << 20, 0, 1000000};
  expect_load_fails("local a, b = ('x'):rep(4*2^20), ('x'):rep(4*2^20)"
                    " for i = 1, 2000 do local _ = a == b end", p, "hlua: call step limit exceeded");
}

/* F3: equal-prefix NUL-free strings: one strcoll walks the whole prefix. */
static void test_string_lt_prefix_charged(void) {
  hlua_Policy p = {HLUA_LIBS_SAFE, 16u << 20, 0, 1000000};
  expect_load_fails("local a, b = ('a'):rep(3*2^20-1)..'b', ('a'):rep(3*2^20-1)..'c'"
                    " for i = 1, 100 do local _ = a < b end", p, "hlua: call step limit exceeded");
}

/* The '==' charge may fire the hook, which can move the stack; every depth so
   one frame sits next to stack_last. Before the fix this read freed memory. */
static void test_long_eq_deep_stack(void) {
  hlua_World *w = hlua_world_new();
  hlua_Policy p = {HLUA_LIBS_SAFE, 8u << 20, 0, 0};
  const char *code = "local a, b = ('x'):rep(65536), ('x'):rep(65536) "
                     "local function f(n) local _ = a == b if n < 45000 then return f(n + 1) + 0 end return 0 end "
                     "f(1)";
  CHECK(hlua_load(w, "x", code, strlen(code), &p) != 0);
  hlua_world_free(w);
}

static hlua_Policy trusted_steps(uint64_t call) {
  hlua_Policy p = {HLUA_LIBS_ALL, 0, 0, call};
  return p;
}

static int marks;
static int cb_mark(void *ud, hlua_World *w, hlua_Script caller, const hlua_Value *args, int32_t nargs,
                   hlua_Value *out, int32_t maxout, int32_t *nout) {
  (void)ud; (void)w; (void)caller; (void)args; (void)nargs; (void)out; (void)maxout;
  marks++;
  *nout = 0;
  return HLUA_OK;
}

static int callx(hlua_World *w, hlua_Script s, const char *fn) {
  int32_t n = 0;
  return hlua_call(w, s, fn, NULL, 0, NULL, 0, &n);
}

/* hlua_collect: a full GC so hlua_usage shows live memory */
static void test_collect_memory(void) {
  hlua_World *w = hlua_world_new();
  const char *code = "big = {} for i = 1, 100000 do big[i] = i end exports.drop = function() big = nil end";
  hlua_Script s = hlua_load(w, "a", code, strlen(code), NULL);
  uint64_t before = 0, after = 0;
  CHECK(s != 0);
  CHECK(callx(w, s, "drop") == HLUA_OK);
  hlua_usage(w, s, &before, NULL);
  CHECK(hlua_collect(w, s) == HLUA_OK);
  hlua_usage(w, s, &after, NULL);
  CHECK(after + 500000 < before);
  hlua_world_free(w);
}

static void test_collect_unknown(void) {
  hlua_World *w = hlua_world_new();
  hlua_Script s = hlua_load(w, "a", "", 0, NULL);
  CHECK(hlua_collect(NULL, s) == HLUA_ERROR);
  CHECK(hlua_collect(w, 0) == HLUA_ERROR);
  CHECK_STR(hlua_lasterror(w), "unknown script");
  CHECK(hlua_collect(w, 999) == HLUA_ERROR);
  CHECK_STR(hlua_lasterror(w), "unknown script");
  hlua_unload(w, s);
  hlua_seterror(w, "");
  CHECK(hlua_collect(w, s) == HLUA_ERROR);
  CHECK_STR(hlua_lasterror(w), "unknown script");
  hlua_world_free(w);
}

static int self_st = -1, other_st = -1;
static char self_err[64];
static hlua_Script other_id;
static int cb_collect(void *ud, hlua_World *w, hlua_Script caller, const hlua_Value *args, int32_t nargs,
                      hlua_Value *out, int32_t maxout, int32_t *nout) {
  (void)ud; (void)args; (void)nargs; (void)out; (void)maxout;
  self_st = hlua_collect(w, caller);
  snprintf(self_err, sizeof self_err, "%s", hlua_lasterror(w));
  other_st = hlua_collect(w, other_id);
  *nout = 0;
  return HLUA_OK;
}

static void test_collect_running(void) {
  hlua_World *w = hlua_world_new();
  hlua_Script a;
  other_id = hlua_load(w, "other", "", 0, NULL);
  CHECK(hlua_register(w, 0, "gc", cb_collect, NULL) == HLUA_OK);
  a = hlua_load(w, "a", "exports.f = function() gc() end", 31, NULL);
  CHECK(a != 0 && callx(w, a, "f") == HLUA_OK);
  CHECK(self_st == HLUA_ERROR);
  CHECK_STR(self_err, "script is running");
  CHECK(other_st == HLUA_OK);
  CHECK(hlua_collect(w, a) == HLUA_OK);  /* not running any more */
  hlua_world_free(w);
}

static void test_collect_finalizer(void) {
  hlua_World *w = hlua_world_new();
  hlua_Policy p = trusted_steps(0);
  const char *code = "keep = setmetatable({}, {__gc = function() mark() end}) "
                     "exports.drop = function() keep = nil end";
  hlua_Script s;
  marks = 0;
  CHECK(hlua_register(w, 0, "mark", cb_mark, NULL) == HLUA_OK);
  s = hlua_load(w, "a", code, strlen(code), &p);
  CHECK(s != 0 && callx(w, s, "drop") == HLUA_OK);
  CHECK(marks == 0);
  CHECK(hlua_collect(w, s) == HLUA_OK);
  CHECK(marks == 1);
  hlua_world_free(w);
}

static void test_collect_endless_finalizer(void) {
  hlua_World *w = hlua_world_new();
  hlua_Policy p = trusted_steps(100000);
  const char *code = "warn('@off') keep = setmetatable({}, {__gc = function() while true do end end}) "
                     "exports.drop = function() keep = nil end exports.ok = function() mark() end";
  hlua_Script s;
  marks = 0;
  CHECK(hlua_register(w, 0, "mark", cb_mark, NULL) == HLUA_OK);
  s = hlua_load(w, "a", code, strlen(code), &p);
  CHECK(s != 0 && callx(w, s, "drop") == HLUA_OK);
  CHECK(hlua_collect(w, s) == HLUA_OK);  /* the budget stops it; errors in __gc are only warnings */
  CHECK(callx(w, s, "ok") == HLUA_OK);
  hlua_world_tick(w);
  CHECK(callx(w, s, "ok") == HLUA_OK);
  CHECK(marks == 2);
  hlua_world_free(w);
}

/* a finalizer's frames are on the C stack: its callbacks must not free (unload) the script under them */
static hlua_Script unload_target;  /* 0: the caller */
static int unload_rc, unload_calls, unload_refused;
static char unload_err[64];
static int cb_unload(void *ud, hlua_World *w, hlua_Script caller, const hlua_Value *args, int32_t nargs,
                     hlua_Value *out, int32_t maxout, int32_t *nout) {
  (void)ud; (void)args; (void)nargs; (void)out; (void)maxout;
  unload_calls++;
  unload_rc = hlua_unload(w, unload_target ? unload_target : caller);
  snprintf(unload_err, sizeof unload_err, "%s", hlua_lasterror(w));
  unload_refused += unload_rc == HLUA_ERROR && strcmp(unload_err, "script is running") == 0;
  *nout = 0;
  return HLUA_OK;
}

static const char *fin_unload = "keep = setmetatable({}, {__gc = function() unload() end}) "
                                "exports.drop = function() keep = nil end exports.ok = function() end "
                                "exports.spin = function() while true do end end";

static void test_finalizer_unloads_caller(void) {
  hlua_Policy p = {HLUA_LIBS_ALL, 0, 100000, 0};
  int tick;
  for (tick = 0; tick < 2; tick++) {
    hlua_World *w = hlua_world_new();
    hlua_Script s;
    CHECK(hlua_register(w, 0, "unload", cb_unload, NULL) == HLUA_OK);
    s = hlua_load(w, "a", fin_unload, strlen(fin_unload), &p);
    unload_target = 0; unload_calls = 0; unload_rc = -1;
    CHECK(s != 0 && callx(w, s, "drop") == HLUA_OK);
    if (tick) {  /* out of frame budget: the finalizer waits for the tick */
      CHECK(callx(w, s, "spin") == HLUA_ERROR);
      CHECK(hlua_collect(w, s) == HLUA_OK && unload_calls == 0);
      hlua_world_tick(w);
    } else CHECK(hlua_collect(w, s) == HLUA_OK);
    CHECK(unload_calls == 1 && unload_rc == HLUA_ERROR);
    CHECK_STR(unload_err, "script is running");
    CHECK(callx(w, s, "ok") == HLUA_OK);  /* still loaded */
    hlua_world_free(w);
  }
}

static hlua_Script poke_target;
static int cb_poke(void *ud, hlua_World *w, hlua_Script caller, const hlua_Value *args, int32_t nargs,
                   hlua_Value *out, int32_t maxout, int32_t *nout) {
  (void)ud; (void)caller; (void)args; (void)nargs; (void)out; (void)maxout;
  hlua_collect(w, poke_target);
  *nout = 0;
  return HLUA_OK;
}

/* a finalizer's callback may unload an idle script, but not one whose own finalizer is on the stack */
static void test_finalizer_unloads_other(void) {
  hlua_Policy p = trusted_steps(0);
  const char *pokes = "keep = setmetatable({}, {__gc = function() poke() end}) exports.drop = function() keep = nil end";
  hlua_World *w = hlua_world_new();
  hlua_Script idle, a, b;
  CHECK(hlua_register(w, 0, "unload", cb_unload, NULL) == HLUA_OK);
  CHECK(hlua_register(w, 0, "poke", cb_poke, NULL) == HLUA_OK);
  idle = hlua_load(w, "idle", "", 0, NULL);
  a = hlua_load(w, "a", fin_unload, strlen(fin_unload), &p);
  unload_target = idle; unload_calls = 0; unload_rc = -1;
  CHECK(idle != 0 && a != 0 && callx(w, a, "drop") == HLUA_OK && hlua_collect(w, a) == HLUA_OK);
  CHECK(unload_calls == 1 && unload_rc == HLUA_OK && hlua_script(w, "idle") == 0);
  /* b's __gc collects a2, whose __gc unloads b */
  poke_target = hlua_load(w, "a2", fin_unload, strlen(fin_unload), &p);
  b = hlua_load(w, "b", pokes, strlen(pokes), &p);
  unload_target = b; unload_calls = 0; unload_rc = -1;
  CHECK(callx(w, poke_target, "drop") == HLUA_OK && callx(w, b, "drop") == HLUA_OK);
  CHECK(hlua_collect(w, b) == HLUA_OK);
  CHECK(unload_calls == 1 && unload_rc == HLUA_ERROR);
  CHECK_STR(unload_err, "script is running");
  CHECK(hlua_script(w, "b") == b);
  hlua_world_free(w);
}

static int gc_rc;
static char gc_err[64];
static int cb_gcself(void *ud, hlua_World *w, hlua_Script caller, const hlua_Value *args, int32_t nargs,
                     hlua_Value *out, int32_t maxout, int32_t *nout) {
  (void)ud; (void)args; (void)nargs; (void)out; (void)maxout;
  gc_rc = hlua_collect(w, caller);
  snprintf(gc_err, sizeof gc_err, "%s", hlua_lasterror(w));
  *nout = 0;
  return HLUA_OK;
}

/* a finalizer can't refresh its own call budget by collecting its script */
static void test_finalizer_collect_keeps_budget(void) {
  hlua_World *w = hlua_world_new();
  hlua_Policy p = trusted_steps(100000);
  const char *code = "warn('@off') keep = setmetatable({}, {__gc = function() "
                     "for j = 1, 1000 do for i = 1, 1000 do end gcself() end mark() end}) "
                     "exports.drop = function() keep = nil end";
  hlua_Script s;
  marks = 0; gc_rc = -1;
  CHECK(hlua_register(w, 0, "mark", cb_mark, NULL) == HLUA_OK);
  CHECK(hlua_register(w, 0, "gcself", cb_gcself, NULL) == HLUA_OK);
  s = hlua_load(w, "a", code, strlen(code), &p);
  CHECK(s != 0 && callx(w, s, "drop") == HLUA_OK);
  CHECK(hlua_collect(w, s) == HLUA_OK);
  CHECK(marks == 0);  /* killed by the call budget before the loop ended */
  CHECK(gc_rc == HLUA_ERROR);
  CHECK_STR(gc_err, "script is running");
  hlua_world_free(w);
}

/* a caller's finalizer must not free a script it is still copying from: B under a proxy call's result
   copy (kind 0) or a scripts.B.k read (kind 1); C, whose proxy B returns (kind 2), may go but must fail cleanly */
static const char *copy_a =
  "exports.run = function(kind) "
  "  local mt = {__gc = function() unload() end} "
  "  local v = scripts.B "
  "  local f = kind == 0 and v.get or kind == 1 and function() return v.big end or v.getfn "
  "  for i = 1, 2000 do "
  "    if i % 10 == 0 then setmetatable({}, mt) end "
  "    local ok, e = pcall(f) "
  "    if not ok then return e end "
  "  end "
  "end";
static const char *copy_b =
  "local big = {} for i = 1, 200 do big[i] = 'item' .. i end exports.big = big "
  "exports.get = function() return big end exports.getfn = function() return scripts.C.make() end";
static const char *copy_c = "exports.make = function() return function() end end";

static void test_finalizer_unloads_during_copy(void) {
  hlua_Policy p = trusted_steps(0);
  int kind;
  for (kind = 0; kind < 3; kind++) {
    hlua_World *w = hlua_world_new();
    hlua_Script a, b = 0, c = 0;
    hlua_Value arg, out[1];
    int round, hits = 0;
    int32_t n;
    memset(&arg, 0, sizeof arg);
    arg.type = HLUA_INTEGER;
    arg.integer = kind;
    CHECK(hlua_register(w, 0, "unload", cb_unload, NULL) == HLUA_OK);
    a = hlua_load(w, "A", copy_a, strlen(copy_a), &p);
    unload_refused = 0;
    /* a GC step lands inside the copy most of the time, not always: retry; kind 2 runs every round (more chances to hit) */
    for (round = 0; round < 100 && (kind == 2 || !hits); round++) {
      if (!hlua_script(w, "B")) b = hlua_load(w, "B", copy_b, strlen(copy_b), NULL);
      if (!hlua_script(w, "C")) c = hlua_load(w, "C", copy_c, strlen(copy_c), NULL);
      unload_target = kind == 2 ? c : b;
      n = 0;
      CHECK(hlua_call(w, a, "run", &arg, 1, out, 1, &n) == HLUA_OK);
      if (kind < 2) hits = unload_refused;  /* refused under the copy, as for a running script */
      else hits += n == 1 && out[0].type == HLUA_STRING && strstr(out[0].str, "script was unloaded") != NULL;
    }
    CHECK(a && b && c && hits > 0);
    hlua_world_free(w);
  }
}

static int cb_tick(void *ud, hlua_World *w, hlua_Script caller, const hlua_Value *args, int32_t nargs,
                   hlua_Value *out, int32_t maxout, int32_t *nout) {
  (void)ud; (void)caller; (void)args; (void)nargs; (void)out; (void)maxout;
  hlua_world_tick(w);
  *nout = 0;
  return HLUA_OK;
}

/* nor by ticking the world from its callback */
static void test_finalizer_tick_keeps_budget(void) {
  hlua_World *w = hlua_world_new();
  hlua_Policy p = trusted_steps(100000);
  const char *code = "warn('@off') keep = setmetatable({}, {__gc = function() "
                     "for j = 1, 1000 do for i = 1, 1000 do end yield() end mark() end}) "
                     "exports.drop = function() keep = nil end";
  hlua_Script s;
  marks = 0;
  CHECK(hlua_register(w, 0, "mark", cb_mark, NULL) == HLUA_OK);
  CHECK(hlua_register(w, 0, "yield", cb_tick, NULL) == HLUA_OK);
  s = hlua_load(w, "a", code, strlen(code), &p);
  CHECK(s != 0 && callx(w, s, "drop") == HLUA_OK);
  CHECK(hlua_collect(w, s) == HLUA_OK);
  CHECK(marks == 0);  /* killed by the call budget before the loop ended */
  hlua_world_free(w);
}

/* plan 73: luaL_Buffer growth (string.rep, table.concat, string.format, gsub) retries after an
   emergency GC, so garbage at the memory limit no longer blocks it */
static const char *hog_code =
  "local list = {}\n"
  "local p = string.rep('z', 64)\n"
  "local parts = {} for i = 1, 1024 do parts[i] = p end\n"
  "local h = string.rep('z', 32768)\n"
  "exports.fill = function() list = {} for i = 1, 100 do\n"
  "  local ok, s = pcall(string.rep, 'x', 65536) if not ok then break end list[i] = s end end\n"
  "exports.drop = function() list = {} end\n"
  "exports.rep = function() assert(#string.rep('x', 65536) == 65536) end\n"
  "exports.concat = function() assert(#table.concat(parts) == 65536) end\n"
  "exports.format = function() assert(#string.format('%s%s', h, h) == 65536) end\n"
  "exports.gsub = function() assert(#h:gsub('z', 'zz') == 65536) end\n";

static void test_buffer_after_garbage(void) {
  static const char *ops[] = {"rep", "concat", "format", "gsub"};
  hlua_World *w = hlua_world_new();
  hlua_Policy p = {HLUA_LIBS_SAFE, 1024 * 1024, 0, 0};
  hlua_Script s = hlua_load(w, "hog", hog_code, strlen(hog_code), &p);
  int i;
  CHECK(s != 0);
  for (i = 0; i < 4; i++) {
    CHECK(callx(w, s, "fill") == HLUA_OK);
    CHECK(callx(w, s, "drop") == HLUA_OK);
    if (callx(w, s, ops[i]) != HLUA_OK) {
      printf("  %s: %s\n", ops[i], hlua_lasterror(w));
      CHECK(0);
    }
  }
  hlua_world_free(w);
}

static void test_buffer_live_full(void) {
  hlua_World *w = hlua_world_new();
  hlua_Policy p = {HLUA_LIBS_SAFE, 1024 * 1024, 0, 0};
  hlua_Script s = hlua_load(w, "hog", hog_code, strlen(hog_code), &p);
  CHECK(s != 0);
  CHECK(callx(w, s, "fill") == HLUA_OK);
  CHECK(callx(w, s, "rep") == HLUA_ERROR);
  CHECK_CONTAINS(hlua_lasterror(w), "not enough memory");
  CHECK(callx(w, s, "drop") == HLUA_OK);
  CHECK(callx(w, s, "rep") == HLUA_OK);  /* state still sound */
  hlua_world_free(w);
}

/* a finalizer growing a buffer at the limit: no collection runs inside it, the error is clean */
static void test_buffer_in_finalizer(void) {
  hlua_World *w = hlua_world_new();
  hlua_Policy p = {HLUA_LIBS_ALL, 1024 * 1024, 0, 0};
  const char *code = "fin = 'not run' keep = setmetatable({}, {__gc = function() local ok, err "
                     "for i = 1, 100 do ok, err = pcall(string.rep, 'x', 65536) if not ok then break end end "
                     "fin = err end}) "
                     "exports.drop = function() keep = nil end "
                     "exports.check = function() assert(fin == 'not enough memory', tostring(fin):sub(1, 40)) end";
  hlua_Script s = hlua_load(w, "a", code, strlen(code), &p);
  CHECK(s != 0 && callx(w, s, "drop") == HLUA_OK);
  CHECK(hlua_collect(w, s) == HLUA_OK);
  if (callx(w, s, "check") != HLUA_OK) {
    printf("  check: %s\n", hlua_lasterror(w));
    CHECK(0);
  }
  CHECK(hlua_collect(w, s) == HLUA_OK);
  hlua_world_free(w);
}

/* a kill (call or frame budget) inside a coroutine stays a kill: neither the resumer, nor a later resume,
   nor a C function returning straight to hs_pcall can turn it into a successful call */
static void test_kill_not_swallowed(void) {
  hlua_Policy pol[2] = {steps(0, 50000), steps(100000, 0)};
  const char *msg[2] = {"hlua: call step limit exceeded", "hlua: step budget exhausted"};
  const char *code =
    "function spin() while true do end end "
    "function resume() return coroutine.resume(coroutine.create(spin)) end "
    "function wrap() return pcall(coroutine.wrap(spin)) end "
    "function nested() return coroutine.resume(coroutine.create(function() "
    "  return coroutine.resume(coroutine.create(spin)) end)) end "
    "function inpcall() return coroutine.resume(coroutine.create(function() pcall(spin) return 1 end)) end "
    "function inxpcall() return coroutine.resume(coroutine.create(function() "
    "  xpcall(spin, function(m) return m end) return 1 end)) end "
    "function close() local co = coroutine.create(function() local x <close> = setmetatable({}, "
    "  {__close = spin}) coroutine.yield() end) coroutine.resume(co) return coroutine.close(co) end "
    "n = 0 cos = {} for i = 1, 20 do cos[i] = coroutine.create(function() for j = 1, 200 do n = n + 1 end end) end "
    "function later() coroutine.resume(coroutine.create(spin)) for i = 1, #cos do coroutine.resume(cos[i]) end end "
    "function after() coroutine.resume(coroutine.create(function() coroutine.resume(coroutine.create(spin)) "
    "  for j = 1, 200 do n = n + 1 end end)) end "
    "function handler() xpcall(spin, coroutine.wrap(function(m) for j = 1, 200 do n = n + 1 end return m end)) end "
    "keep = coroutine.create(function() while true do coroutine.yield() end end) "
    "function step() coroutine.resume(keep) end "
    "function ok() end";
  const char *fns[] = {"resume", "wrap", "nested", "inpcall", "inxpcall", "close", "later", "after", "handler"};
  char err[256];
  int i, k;
  for (k = 0; k < 2; k++) {
    hlua_World *w = hlua_world_new();
    hlua_Script s = hlua_load(w, "k", code, strlen(code), &pol[k]);
    HScript *hs = hw_script(w, s);
    CHECK(hs != NULL);
    if (!hs) { hlua_world_free(w); return; }
    for (i = 0; i < (int)(sizeof fns / sizeof fns[0]); i++) {
      if (call(hs, fns[i], err, sizeof err) == LUA_OK) { printf("  %s: swallowed (policy %d)\n", fns[i], k); CHECK(0); }
      else CHECK_CONTAINS(err, msg[k]);
      hlua_world_tick(w);
      CHECK(call(hs, "ok", err, sizeof err) == LUA_OK);
    }
    lua_getglobal(hs->L, "n");  /* no thread ran on after the kill in 'later', 'after' or 'handler' */
    CHECK(lua_tointeger(hs->L, -1) == 0);
    lua_pop(hs->L, 1);
    /* pcall(spin) as the called function: the kill is caught in C and pcall returns to hs_pcall */
    lua_getglobal(hs->L, "pcall");
    lua_getglobal(hs->L, "spin");
    CHECK(hs_pcall(hs, hs->L, 1, 0) != LUA_OK);
    lua_settop(hs->L, 0);
    hlua_world_tick(w);
    /* a coroutine armed by a kill gets its normal hook step back once it runs unkilled */
    CHECK(call(hs, "step", err, sizeof err) == LUA_OK);
    lua_getglobal(hs->L, "keep");
    CHECK(lua_gethookcount(lua_tothread(hs->L, -1)) == HLUA_HOOKSTEP);
    lua_pop(hs->L, 1);
    hlua_world_free(w);
  }
}

/* a kill arms only the threads that run again (resume, close, a resumer getting control back), not every
   thread in the heap: a thread the killed call never touches keeps its normal hook step */
static void test_kill_arms_lazily(void) {
  hlua_Policy p = steps(0, 50000);
  const char *code = "idle = coroutine.create(function() end) "
    "function resume() return coroutine.resume(coroutine.create(function() while true do end end)) end";
  char err[256];
  hlua_World *w = hlua_world_new();
  hlua_Script s = hlua_load(w, "k", code, strlen(code), &p);
  HScript *hs = hw_script(w, s);
  CHECK(hs != NULL);
  if (!hs) { hlua_world_free(w); return; }
  CHECK(call(hs, "resume", err, sizeof err) != LUA_OK);
  CHECK_CONTAINS(err, "hlua: call step limit exceeded");
  lua_getglobal(hs->L, "idle");
  CHECK(lua_gethookcount(lua_tothread(hs->L, -1)) == HLUA_HOOKSTEP);
  lua_pop(hs->L, 1);
  hlua_world_free(w);
}

/* every VM instruction is charged, however many short-lived coroutines run them: each coroutine continues its
   resumer's hook window, so the steps charged stay within one window of the instructions run */
static void test_short_coroutines_charged(void) {
  hlua_Policy p = steps(0, 100000);
  const char *code = "n = 0 function run() for i = 1, 1e7 do "
    "coroutine.wrap(function() for j = 1, 900 do end end)() n = n + 1 end end";
  char err[256];
  hlua_World *w = hlua_world_new();
  hlua_Script s = hlua_load(w, "c", code, strlen(code), &p);
  HScript *hs = hw_script(w, s);
  lua_Integer n;
  CHECK(hs != NULL);
  if (!hs) { hlua_world_free(w); return; }
  CHECK(call(hs, "run", err, sizeof err) != LUA_OK);
  CHECK_CONTAINS(err, "hlua: call step limit exceeded");
  lua_getglobal(hs->L, "n");
  n = lua_tointeger(hs->L, -1);
  lua_pop(hs->L, 1);
  if (n * 900 > 100000 + HLUA_HOOKSTEP) printf("  %d coroutines of 900+ steps ran under a 100000 limit\n", (int)n);
  CHECK(n * 900 <= 100000 + HLUA_HOOKSTEP);
  hlua_world_free(w);
}

/* a kill inside a __close handler run by coroutine.close from a coroutine: the closer raises at its next
   instruction, so nothing after the close runs */
static void test_close_from_coroutine_rearms(void) {
  hlua_Policy pol[2] = {steps(0, 50000), steps(100000, 0)};
  const char *msg[2] = {"hlua: call step limit exceeded", "hlua: step budget exhausted"};
  const char *code =
    "n = 0 function spin() while true do end end "
    "function closer() coroutine.resume(coroutine.create(function() "
    "  local co = coroutine.create(function() local x <close> = setmetatable({}, {__close = spin}) "
    "    coroutine.yield() end) "
    "  coroutine.resume(co) coroutine.close(co) for j = 1, 200 do n = n + 1 end end)) end";
  char err[256];
  int k;
  for (k = 0; k < 2; k++) {
    hlua_World *w = hlua_world_new();
    hlua_Script s = hlua_load(w, "k", code, strlen(code), &pol[k]);
    HScript *hs = hw_script(w, s);
    CHECK(hs != NULL);
    if (!hs) { hlua_world_free(w); return; }
    CHECK(call(hs, "closer", err, sizeof err) != LUA_OK);
    CHECK_CONTAINS(err, msg[k]);
    lua_getglobal(hs->L, "n");
    CHECK(lua_tointeger(hs->L, -1) == 0);
    lua_pop(hs->L, 1);
    hlua_world_free(w);
  }
}

/* a thread left armed by a kill (hook step 1) and resumed unkilled gets at most its own window of the resumer's
   count: its hook fires at its first instruction and gives it the normal step back */
static int c_hookstep(lua_State *L) {
  lua_pushinteger(L, lua_gethookcount(L));
  return 1;
}

static void test_carry_clamped_to_armed_thread(void) {
  const char *code = "co = coroutine.create(function() return hookstep() end) "
    "function run() local ok, v = coroutine.resume(co) assert(ok, v) step = v end";
  char err[256];
  hlua_World *w = hlua_world_new();
  hlua_Policy p = steps(0, 50000);
  hlua_Script s = hlua_load(w, "c", code, strlen(code), &p);
  HScript *hs = hw_script(w, s);
  CHECK(hs != NULL);
  if (!hs) { hlua_world_free(w); return; }
  lua_register(hs->L, "hookstep", c_hookstep);
  lua_getglobal(hs->L, "co");
  lua_sethook(lua_tothread(hs->L, -1), hw_hook, LUA_MASKCOUNT, 1);  /* as hs_arm leaves it after a kill */
  lua_pop(hs->L, 1);
  CHECK(call(hs, "run", err, sizeof err) == LUA_OK);
  lua_getglobal(hs->L, "step");
  CHECK(lua_tointeger(hs->L, -1) == HLUA_HOOKSTEP);
  lua_pop(hs->L, 1);
  hlua_world_free(w);
}

/* plan 108: compiling is charged (input bytes and the compiler's superlinear loops) */
static void expect_call_fails(const char *code, hlua_Policy p, const char *msg) {
  hlua_World *w = hlua_world_new();
  char err[256];
  hlua_Script s = hlua_load(w, "c", code, strlen(code), &p);
  HScript *hs = hw_script(w, s);
  CHECK(hs != NULL);
  if (hs) {
    CHECK(call(hs, "run", err, sizeof err) != LUA_OK);
    CHECK_CONTAINS(err, msg);
  }
  hlua_world_free(w);
}

/* an endless reader feeding a never-ending comment; the reader stops after 200 MiB so the
   uncharged case ends (and loads) instead of hanging */
static void test_load_reader_charged(void) {
  expect_call_fails("s = string.rep('-', 1 << 20) "
                    "function run() local n = 0 "
                    "load(function() n = n + 1 if n > 200 then return nil end return s end) end",
                    steps(0, 1000000), "hlua: call step limit exceeded");
}

static void test_load_string_charged(void) {
  expect_call_fails("s = ('-'):rep(16 << 20) function run() for i = 1, 20 do load(s, '=x') end end",
                    steps(0, 1000000), "hlua: call step limit exceeded");
}

static char *repeat_fmt(const char *head, const char *fmt, int n, const char *tail) {
  size_t cap = strlen(head) + strlen(tail) + (size_t)n * (strlen(fmt) + 12) + 1, len;
  char *buf = (char *)malloc(cap);
  int i;
  if (!buf) return NULL;
  len = (size_t)sprintf(buf, "%s", head);
  for (i = 0; i < n; i++) len += (size_t)sprintf(buf + len, fmt, i, i);
  sprintf(buf + len, "%s", tail);
  return buf;
}

static void test_compile_quadratic_charged(void) {
  hlua_Policy p = steps(5000000, 0);
  char *globals = repeat_fmt("global a", ", g%d", 30000, "");  /* SHRT_MAX caps declarations */
  char *stmts = repeat_fmt("", "a = %d ", 20000, "");
  char *gotos = repeat_fmt("do ", "goto l%d ", 20000, "");
  char *labels = NULL, *gl = NULL;
  int i;
  char *code;
  if (globals && stmts) {
    gl = (char *)malloc(strlen(globals) + strlen(stmts) + 2);
    if (gl) sprintf(gl, "%s %s", globals, stmts);
  }
  if (gotos) {
    labels = (char *)malloc(strlen(gotos) + 20000 * 24 + 8);
    if (labels) {
      size_t len = (size_t)sprintf(labels, "%s", gotos);
      for (i = 19999; i >= 0; i--) len += (size_t)sprintf(labels + len, "::l%d:: do end ", i);
      sprintf(labels + len, "end");
    }
  }
  code = repeat_fmt("return a ", "and a ", 200000, "");
  CHECK(code && gl && labels);
  if (code && gl && labels) {
    expect_load_fails(code, p, "hlua: step budget exhausted");
    expect_load_fails(gl, p, "hlua: step budget exhausted");
    expect_load_fails(labels, p, "hlua: step budget exhausted");
  }
  free(code); free(globals); free(stmts); free(gl); free(gotos); free(labels);
}

static void test_host_load_charged(void) {
  size_t n = (size_t)64 << 20;
  char *code = (char *)malloc(n);
  hlua_World *w = hlua_world_new();
  hlua_Policy p = steps(1000000, 0);
  CHECK(code != NULL);
  if (code) {
    memset(code, '-', n);
    CHECK(hlua_load(w, "big", code, n, &p) == 0);
    CHECK_CONTAINS(hlua_lasterror(w), "hlua: step budget exhausted");
  }
  hlua_world_free(w);
  free(code);
}

int main(void) {
  MT_RUN(test_frame_loops);
  MT_RUN(test_handlers_metered);
  MT_RUN(test_finalizers_metered);
  MT_RUN(test_finalizers_deferred);
  MT_RUN(test_finalizer_kill_rearms);
  MT_RUN(test_exhausted_until_tick);
  MT_RUN(test_call_limit);
  MT_RUN(test_stdlib_loops_charged);
  MT_RUN(test_nested_entry);
  MT_RUN(test_tick_while_running);
  MT_RUN(test_alloc_charge);
  MT_RUN(test_trusted_unlimited);
  MT_RUN(test_pattern_charged);
  MT_RUN(test_string_lt_charged);
  MT_RUN(test_long_eq_charged);
  MT_RUN(test_string_lt_prefix_charged);
  MT_RUN(test_long_eq_deep_stack);
  MT_RUN(test_collect_memory);
  MT_RUN(test_collect_unknown);
  MT_RUN(test_collect_running);
  MT_RUN(test_collect_finalizer);
  MT_RUN(test_collect_endless_finalizer);
  MT_RUN(test_finalizer_unloads_caller);
  MT_RUN(test_finalizer_unloads_other);
  MT_RUN(test_finalizer_collect_keeps_budget);
  MT_RUN(test_finalizer_unloads_during_copy);
  MT_RUN(test_finalizer_tick_keeps_budget);
  MT_RUN(test_buffer_after_garbage);
  MT_RUN(test_buffer_live_full);
  MT_RUN(test_buffer_in_finalizer);
  MT_RUN(test_kill_not_swallowed);
  MT_RUN(test_kill_arms_lazily);
  MT_RUN(test_short_coroutines_charged);
  MT_RUN(test_close_from_coroutine_rearms);
  MT_RUN(test_carry_clamped_to_armed_thread);
  MT_RUN(test_load_reader_charged);
  MT_RUN(test_load_string_charged);
  MT_RUN(test_compile_quadratic_charged);
  MT_RUN(test_host_load_charged);
  return MT_DONE();
}
