/* test_hlua_coroutines.c — yields across script-to-script calls (scripts.B.f() inside a coroutine of A) */
#include <string.h>
#include "minitest.h"
#include "hlua_int.h"
#include "lstate.h"
#include "ldo.h"  /* LUAI_MAXCCALLS */

static hlua_World *w;
static hlua_Script sa, sb, sc;

static hlua_Script load(const char *name, const char *code, const hlua_Policy *p) {
  hlua_Script s = hlua_load(w, name, code, strlen(code), p);
  if (!s) printf("  load %s: %s\n", name, hlua_lasterror(w));
  return s;
}

static void fresh(const char *ca, const char *cb, const hlua_Policy *pb) {
  if (w) hlua_world_free(w);
  w = hlua_world_new();
  sb = load("B", cb, pb);
  sa = load("A", ca, NULL);
  CHECK(sa && sb);
}

static int run(hlua_Script s, const char *fn) {
  int32_t n = 0;
  int st = hlua_call(w, s, fn, NULL, 0, NULL, 0, &n);
  if (st != HLUA_OK) printf("  %s: %s\n", fn, hlua_lasterror(w));
  return st;
}

static int64_t intof(hlua_Script s, const char *fn) {
  hlua_Value v;
  int32_t n = 0;
  if (hlua_call(w, s, fn, NULL, 0, &v, 1, &n) != HLUA_OK || n != 1 || v.type != HLUA_INTEGER) return -1;
  return v.integer;
}

/* threads anchored in s's registry besides its main thread: all (pooled too), or only suspended hops */
static int threads(hlua_Script s, int all) {
  lua_State *L = hlua_state(w, s);
  int n = 0;
  lua_pushnil(L);
  while (lua_next(L, LUA_REGISTRYINDEX)) {
    n += lua_type(L, -1) == LUA_TTHREAD && lua_tothread(L, -1) != L &&
         (all || lua_status(lua_tothread(L, -1)) == LUA_YIELD);
    lua_pop(L, 1);
  }
  return n;
}

static int hops(hlua_Script s) { return threads(s, 0); }

static const char gen[] =
  "exports.gen = function(n) local s = 0 for i = 1, n do s = s + coroutine.yield(i) end return n + 1, s end\n";

static const char driver[] =
  "local function drive(f)\n"
  "  local co = coroutine.create(function(n) return f(n) end)\n"
  "  local t, ok, v, s = {}\n"
  "  for i = 1, 4 do ok, v, s = coroutine.resume(co, i == 1 and 3 or (i - 1) * 10) assert(ok, v) t[i] = v end\n"
  "  assert(t[1] == 1 and t[2] == 2 and t[3] == 3 and t[4] == 4 and s == 60, table.concat(t, ','))\n"
  "  assert(coroutine.status(co) == 'dead')\n"
  "end\n"
  "exports.run = function() drive(scripts.B.gen) end\n"
  "exports.nested = function() drive(scripts.B.mid) end\n"
  "exports.direct = function() return scripts.B.gen(1) end\n";

/* A's coroutine suspends inside B (and inside B -> C); resume values come back from B's yield */
static void test_yield_across(void) {
  char cb[512];
  snprintf(cb, sizeof cb, "%sexports.mid = function(n) return scripts.C.gen(n) end\n", gen);
  fresh(driver, cb, NULL);
  sc = load("C", gen, NULL);
  CHECK(sc != 0);
  CHECK(run(sa, "run") == HLUA_OK);
  CHECK(hops(sb) == 0);  /* a finished hop releases its thread */
  CHECK(run(sa, "nested") == HLUA_OK);
  CHECK(hops(sb) == 0 && hops(sc) == 0);
}

/* outside a coroutine the callee's yield fails as before */
static void test_not_in_coroutine(void) {
  fresh(driver, gen, NULL);
  CHECK(run(sa, "direct") == HLUA_ERROR);
  CHECK_CONTAINS(hlua_lasterror(w), "attempt to yield from outside a coroutine");
}

/* pcall inside B around the yield, and pcall in A around the hop: as in plain Lua */
static void test_pcall(void) {
  static const char cb[] =
    "exports.gen = function(n) local s = 0 for i = 1, n do s = s + coroutine.yield(i) end return n + 1, s end\n"
    "exports.inpcall = function() return pcall(function() local r = coroutine.yield(1) error('e' .. r, 0) end) end\n"
    "exports.bad = function() coroutine.yield(1) error('bad', 0) end\n";
  static const char ca[] =
    "exports.pcalls = function()\n"
    "  local co = coroutine.wrap(function() return scripts.B.inpcall() end)\n"
    "  assert(co() == 1)\n"
    "  local ok, e = co('X') assert(ok == false and e == 'eX', tostring(e))\n"
    "  co = coroutine.wrap(function() return pcall(scripts.B.gen, 1) end)\n"
    "  assert(co() == 1)\n"
    "  local ok2, a, s = co(5) assert(ok2 == true and a == 2 and s == 5)\n"
    "  co = coroutine.wrap(function() return pcall(scripts.B.bad) end)\n"
    "  assert(co() == 1)\n"
    "  local ok3, e3 = co() assert(ok3 == false and e3 == 'bad', tostring(e3))\n"
    "end\n";
  fresh(ca, cb, NULL);
  CHECK(run(sa, "pcalls") == HLUA_OK);
  CHECK(hops(sb) == 0);
}

/* B's per-call limit applies per resume; a spin is killed in A's resume and B's pcall can't swallow it */
static void test_call_limit_per_resume(void) {
  static const hlua_Policy pb = {HLUA_LIBS_SAFE, 0, 0, 50000};
  static const char cb[] =
    "exports.slow = function()\n"
    "  for i = 1, 30000 do end coroutine.yield(1)\n"
    "  for i = 1, 30000 do end coroutine.yield(2)\n"
    "  pcall(function() while true do end end)\n"
    "  coroutine.yield('swallowed')\n"
    "end\n"
    "exports.ok = function() return 1 end\n";
  static const char ca[] =
    "exports.budget = function()\n"
    "  local co = coroutine.wrap(function() return scripts.B.slow() end)\n"
    "  assert(co() == 1)\n"
    "  assert(co() == 2)\n"
    "  local ok, e = pcall(co)\n"
    "  assert(not ok and e:find('hlua: call step limit exceeded', 1, true), tostring(e))\n"
    "  assert(scripts.B.ok() == 1)\n"
    "end\n";
  fresh(ca, cb, &pb);
  CHECK(run(sa, "budget") == HLUA_OK);
  CHECK(hops(sb) == 0);
}

/* out of frame budget, resuming a hop into B fails fast without running B */
static void test_frame_budget_fails_fast(void) {
  static const hlua_Policy pb = {HLUA_LIBS_SAFE, 0, 100000, 0};
  static const char cb[] =
    "ran = 0\n"
    "exports.after = function() coroutine.yield(1) ran = 1 end\n"
    "exports.spin = function() while true do end end\n"
    "exports.ran = function() return ran end\n";
  static const char ca[] =
    "local co\n"
    "exports.start = function() co = coroutine.wrap(function() return scripts.B.after() end) assert(co() == 1) end\n"
    "exports.finish = function()\n"
    "  local ok, e = pcall(co)\n"
    "  assert(not ok and e:find('hlua: step budget exhausted', 1, true), tostring(e))\n"
    "end\n";
  fresh(ca, cb, &pb);
  CHECK(run(sa, "start") == HLUA_OK);
  CHECK(run(sb, "spin") == HLUA_ERROR);
  CHECK(run(sa, "finish") == HLUA_OK);
  hlua_world_tick(w);
  CHECK(intof(sb, "ran") == 0);
  CHECK(hops(sb) == 0);
}

/* B may be unloaded while A is suspended inside it; the resume then fails */
static void test_unload_while_suspended(void) {
  static const char ca[] =
    "local co\n"
    "exports.start = function()\n"
    "  co = coroutine.create(function() return scripts.B.gen(3) end)\n"
    "  local ok, v = coroutine.resume(co) assert(ok and v == 1)\n"
    "end\n"
    "exports.finish = function()\n"
    "  local ok, e = coroutine.resume(co, 1)\n"
    "  assert(not ok and e:find('unloaded', 1, true), tostring(e))\n"
    "end\n";
  fresh(ca, gen, NULL);
  CHECK(run(sa, "start") == HLUA_OK);
  CHECK(hops(sb) == 1);
  CHECK(hlua_unload(w, sb) == HLUA_OK);
  CHECK(run(sa, "finish") == HLUA_OK);
}

/* closing A's coroutine runs B's __close; collecting it releases B's thread */
static void test_close_and_collect(void) {
  static const char cb[] =
    "closed = 0\n"
    "exports.held = function()\n"
    "  local x <close> = setmetatable({}, {__close = function() closed = closed + 1 end})\n"
    "  coroutine.yield(1)\n"
    "end\n"
    "exports.closed = function() return closed end\n";
  static const char ca[] =
    "local co\n"
    "exports.start = function()\n"
    "  co = coroutine.create(function() return scripts.B.held() end)\n"
    "  local ok, v = coroutine.resume(co) assert(ok and v == 1)\n"
    "end\n"
    "exports.close = function() local ok, e = coroutine.close(co) assert(ok, e) co = nil end\n"
    "exports.drop = function() co = nil end\n";
  fresh(ca, cb, NULL);
  CHECK(run(sa, "start") == HLUA_OK);
  CHECK(hops(sb) == 1);
  CHECK(run(sa, "close") == HLUA_OK);
  CHECK(intof(sb, "closed") == 1);
  CHECK(hops(sb) == 0);
  CHECK(run(sa, "start") == HLUA_OK);
  CHECK(hops(sb) == 1);
  CHECK(run(sa, "drop") == HLUA_OK);
  CHECK(hlua_collect(w, sa) == HLUA_OK);
  hlua_world_tick(w);  /* releases queued by A's finalizers */
  CHECK(hops(sb) == 0);
  CHECK(intof(sb, "closed") == 1);  /* collected, not closed: as a collected Lua coroutine */
}

static const char closer[] =
  "closed = 0\n"
  "local function mark() return setmetatable({}, {__close = function() closed = closed + 1 end}) end\n"
  "exports.held = function() local x <close> = mark() coroutine.yield(1) coroutine.yield(2) end\n"
  "exports.killed = function() local x <close> = mark() coroutine.yield(1) while true do end end\n"
  "exports.spin = function() while true do end end\n"
  "exports.closed = function() return closed end\n";

/* a hop that fails without B erroring still closes B's thread: its __close runs in B, under B's budget */
static void test_close_on_failed_hop(void) {
  static const hlua_Policy frame = {HLUA_LIBS_SAFE, 0, 100000, 0}, call = {HLUA_LIBS_SAFE, 0, 0, 50000};
  static const char ca[] =
    "local co\n"
    "exports.start = function() co = coroutine.wrap(function() return scripts.B.held() end) assert(co() == 1) end\n"
    "exports.badresume = function()\n"
    "  local t = {} for i = 1, 200 do t = {t} end\n"
    "  local ok, e = pcall(co, t)\n"
    "  assert(not ok and e:find('hlua: table nesting too deep', 1, true), tostring(e))\n"
    "end\n"
    "exports.failfast = function()\n"
    "  local ok, e = pcall(co)\n"
    "  assert(not ok and e:find('hlua: step budget exhausted', 1, true), tostring(e))\n"
    "end\n"
    "exports.kill = function()\n"
    "  local k = coroutine.wrap(function() return scripts.B.killed() end)\n"
    "  assert(k() == 1)\n"
    "  local ok, e = pcall(k)\n"
    "  assert(not ok and e:find('hlua: call step limit exceeded', 1, true), tostring(e))\n"
    "end\n";
  /* uncopyable resume value: closed at once */
  fresh(ca, closer, NULL);
  CHECK(run(sa, "start") == HLUA_OK);
  CHECK(run(sa, "badresume") == HLUA_OK);
  CHECK(intof(sb, "closed") == 1);
  CHECK(hops(sb) == 0);
  /* frame budget fail-fast: the close waits for the tick's fresh budget */
  fresh(ca, closer, &frame);
  CHECK(run(sa, "start") == HLUA_OK);
  CHECK(run(sb, "spin") == HLUA_ERROR);
  CHECK(run(sa, "failfast") == HLUA_OK);
  CHECK(hops(sb) == 1);
  hlua_world_tick(w);
  CHECK(intof(sb, "closed") == 1);
  CHECK(hops(sb) == 0);
  /* a kill reaches A and B's __close can't run on past it (plan 75) */
  fresh(ca, closer, &call);
  CHECK(run(sa, "kill") == HLUA_OK);
  CHECK(intof(sb, "closed") == 0);
  CHECK(hops(sb) == 0);
}

/* tick from a callback: queued __close handlers that tick again continue the callback's C-call count */
static int tick_depth, tick_max;
static int tick_cb(void *ud, hlua_World *ww, hlua_Script caller, const hlua_Value *args, int32_t nargs,
                   hlua_Value *out, int32_t maxout, int32_t *nout) {
  (void)ud; (void)caller; (void)args; (void)nargs; (void)out; (void)maxout;
  if (++tick_depth > tick_max) tick_max = tick_depth;
  hlua_world_tick(ww);
  tick_depth--;
  *nout = 0;
  return HLUA_OK;
}

/* 250 hops of A's coroutines suspended in B, whose closes all failed fast: 250 queued close entries */
static void queue_closes(const hlua_Policy *pb) {
  static const char cb[] =
    "closed = 0\n"
    "local function nest(k) if k == 0 then tick() return end pcall(nest, k - 1) end\n"
    "exports.f = function()\n"
    "  local x <close> = setmetatable({}, {__close = function() closed = closed + 1 nest(60) end})\n"
    "  coroutine.yield(1)\n"
    "end\n"
    "exports.spin = function() while true do end end\n"
    "exports.closed = function() return closed end\n";
  static const char ca[] =
    "local cos = {}\n"
    "exports.start = function() for i = 1, 250 do\n"
    "  cos[i] = coroutine.wrap(function() return scripts.B.f() end) assert(cos[i]() == 1) end end\n"
    "exports.fail = function() for i = 1, 250 do assert(not pcall(cos[i])) end end\n"
    "exports.go = function() tick() end\n";
  fresh(ca, cb, pb);
  CHECK(hlua_register(w, 0, "tick", tick_cb, NULL) == HLUA_OK);
  CHECK(run(sa, "start") == HLUA_OK);
  CHECK(run(sb, "spin") == HLUA_ERROR);
  CHECK(run(sa, "fail") == HLUA_OK);  /* each close fails fast */
  CHECK(hops(sb) == 250);
}

static void test_tick_from_close_bounded(void) {
  static const hlua_Policy frame = {HLUA_LIBS_SAFE, 0, 1000000, 0};  /* 250 closes x ~540 steps fit one tick */
  queue_closes(&frame);
  tick_max = 0;
  CHECK(run(sa, "go") == HLUA_OK);
  CHECK(tick_max < 200);  /* LUAI_MAXCCALLS; without the shared count: one native recursion per queued entry */
  hlua_world_tick(w);  /* entries left at the depth limit run from the game loop */
  CHECK(hops(sb) == 0);
  CHECK(intof(sb, "closed") == 250);
}

/* a queued close that meets an exhausted frame budget waits for a later tick: no __close is lost, no hop leaks */
static void test_queued_closes_wait_for_budget(void) {
  static const hlua_Policy frame = {HLUA_LIBS_SAFE, 0, 100000, 0};  /* 250 closes x ~540 steps need a few ticks */
  int i;
  queue_closes(&frame);
  CHECK(run(sa, "go") == HLUA_OK);
  for (i = 0; i < 10 && hops(sb); i++) hlua_world_tick(w);
  CHECK(hops(sb) == 0);
  CHECK(intof(sb, "closed") == 250);
}

/* queued release entries of script s: closes or plain unrefs */
static int pending(hlua_Script s, int close) {
  size_t i;
  int n = 0;
  for (i = 0; i < w->npending; i++) n += w->pending[i].owner == s && w->pending[i].close == close;
  return n;
}

/* queue C's unref (a collected proxy in A) under two of B's closes that failed fast; each __close exhausts B */
static void queue_mixed(void) {
  static const hlua_Policy frame = {HLUA_LIBS_SAFE, 0, 100000, 0};
  static const char cb[] =
    "closed = 0\n"
    "exports.f = function()\n"
    "  local x <close> = setmetatable({}, {__close = function() closed = closed + 1 while true do end end})\n"
    "  coroutine.yield(1)\n"
    "end\n"
    "exports.spin = function() while true do end end\n"
    "exports.closed = function() return closed end\n";
  static const char ca[] =
    "local cos = {}\n"
    "exports.start = function() for i = 1, 2 do\n"
    "  cos[i] = coroutine.wrap(function() return scripts.B.f() end) assert(cos[i]() == 1) end end\n"
    "exports.touch = function() local g = scripts.C.g end\n"
    "exports.fail = function() for i = 1, 2 do assert(not pcall(cos[i])) end end\n";
  fresh(ca, cb, &frame);
  sc = load("C", "exports.g = function() end\n", NULL);
  CHECK(run(sa, "start") == HLUA_OK);
  CHECK(run(sa, "touch") == HLUA_OK);
  lua_gc(hlua_state(w, sa), LUA_GCCOLLECT, 0);  /* the dropped proxy queues C's unref */
  CHECK(run(sb, "spin") == HLUA_ERROR);
  CHECK(run(sa, "fail") == HLUA_OK);  /* both closes fail fast: queued above C's unref */
  CHECK(pending(sc, 0) == 1 && pending(sb, 1) == 2);
}

/* a close waiting for its exhausted owner doesn't hold up other scripts' releases */
static void test_exhausted_close_blocks_no_one(void) {
  queue_mixed();
  hlua_world_tick(w);  /* B's first close exhausts B again: the second waits */
  CHECK(pending(sc, 0) == 0);
  CHECK(pending(sb, 1) == 1);
  hlua_world_tick(w);
  CHECK(pending(sb, 1) == 0);
  hlua_world_tick(w);  /* fresh budget to read 'closed' */
  CHECK(intof(sb, "closed") == 2);
  CHECK(hops(sb) == 0);
}

/* the same at the C-call depth limit (a tick from a deep callback; set directly, white-box) */
static void test_deep_close_blocks_no_one(void) {
  queue_mixed();
  w->ccalls = LUAI_MAXCCALLS - HB_HOPLEVELS;
  hlua_world_tick(w);
  w->ccalls = 0;
  CHECK(pending(sc, 0) == 0);
  CHECK(pending(sb, 1) == 2);
  hlua_world_tick(w);
  hlua_world_tick(w);
  hlua_world_tick(w);
  CHECK(pending(sb, 1) == 0);
  CHECK(intof(sb, "closed") == 2);
  CHECK(hops(sb) == 0);
}

/* sequential calls from coroutines reuse a few finished threads of B instead of creating one each */
static void test_thread_pool(void) {
  static const char cb[] =
    "exports.tick = function(n) return n + coroutine.yield(n) end\n";  /* no coroutine.running: it unpools */
  static const char ca[] =
    "local tick = scripts.B.tick  -- one proxy: a re-made proxy re-refs in B until the tick\n"
    "local function many(k)\n"
    "  for i = 1, k do\n"
    "    local co = coroutine.wrap(function() return tick(i) end)\n"
    "    assert(co() == i) assert(co(1) == i + 1)\n"
    "  end\n"
    "end\n"
    "exports.few = function() many(50) end\n"
    "exports.lots = function() many(1000) end\n";
  uint64_t m1, m2, steps;
  fresh(ca, cb, NULL);
  CHECK(run(sa, "few") == HLUA_OK);
  CHECK(threads(sb, 1) == 1);  /* one thread, popped and pooled again by each call (no reuse fills the pool) */
  CHECK(hlua_collect(w, sa) == HLUA_OK && hlua_collect(w, sb) == HLUA_OK);
  hlua_world_tick(w);
  CHECK(hlua_usage(w, sb, &m1, &steps) == HLUA_OK);
  CHECK(run(sa, "lots") == HLUA_OK);
  CHECK(threads(sb, 1) == 1);
  CHECK(hlua_collect(w, sa) == HLUA_OK && hlua_collect(w, sb) == HLUA_OK);
  hlua_world_tick(w);
  CHECK(hlua_usage(w, sb, &m2, &steps) == HLUA_OK);
  CHECK(m2 <= m1 + 1024);
}

/* a reused thread behaves as a new one: results, errors and the per-call limit */
static void test_reused_threads(void) {
  static const hlua_Policy pb = {HLUA_LIBS_SAFE, 0, 0, 50000};
  static const char cb[] =
    "exports.gen = function(n) local s = 0 for i = 1, n do s = s + coroutine.yield(i) end return n + 1, s end\n"
    "exports.bad = function() coroutine.yield(1) error('bad', 0) end\n"
    "exports.spin = function() coroutine.yield(1) while true do end end\n";
  static const char ca[] =
    "local function gen()\n"
    "  local co = coroutine.wrap(function() return scripts.B.gen(2) end)\n"
    "  assert(co() == 1) assert(co(10) == 2) local a, s = co(20) assert(a == 3 and s == 30)\n"
    "end\n"
    "local function fails(f, msg)\n"
    "  local co = coroutine.wrap(function() return f() end)\n"
    "  assert(co() == 1) local ok, e = pcall(co) assert(not ok and e:find(msg, 1, true), tostring(e))\n"
    "end\n"
    "exports.mix = function()\n"
    "  for i = 1, 3 do\n"
    "    gen() fails(scripts.B.bad, 'bad') gen() fails(scripts.B.spin, 'hlua: call step limit exceeded') gen()\n"
    "  end\n"
    "end\n";
  fresh(ca, cb, &pb);
  CHECK(run(sa, "mix") == HLUA_OK);
  CHECK(hops(sb) == 0);
  CHECK(threads(sb, 1) <= HB_HOPPOOL);
}


/* ---- threads passed between scripts (plan 91): a proxy that coroutine.resume/status/close accept ---- */

/* B's coroutine resumed from A; reading it twice gives one proxy, and it goes back to B as the original */
static void test_thread_proxy(void) {
  static const char cb[] =
    "exports.co = coroutine.create(function(a) local b = coroutine.yield(a + 1) local c = coroutine.yield(b * 2) return 'done', c end)\n"
    "exports.same = function(c) return rawequal(c, exports.co) end\n";
  static const char ca[] =
    "exports.run = function()\n"
    "  local co = scripts.B.co\n"
    "  assert(type(co) == 'userdata', type(co))\n"
    "  assert(rawequal(co, scripts.B.co))\n"
    "  assert(coroutine.status(co) == 'suspended')\n"
    "  local ok, v = coroutine.resume(co, 1) assert(ok and v == 2, tostring(v))\n"
    "  ok, v = coroutine.resume(co, 5) assert(ok and v == 10, tostring(v))\n"
    "  local ok2, d, c = coroutine.resume(co, 'x') assert(ok2 and d == 'done' and c == 'x', tostring(d))\n"
    "  assert(coroutine.status(co) == 'dead')\n"
    "  local ok3, e = coroutine.resume(co) assert(not ok3 and e == 'cannot resume dead coroutine', tostring(e))\n"
    "  assert(scripts.B.same(co))\n"
    "end\n"
    "exports.give = function() return scripts.B.co end\n";
  fresh(ca, cb, NULL);
  CHECK(run(sa, "run") == HLUA_OK);
}

/* a spinning coroutine of B is killed by B's per-call limit and charged to B, not to A */
static void test_thread_proxy_budget(void) {
  static const hlua_Policy pb = {HLUA_LIBS_SAFE, 0, 0, 50000};
  static const char cb[] =
    "exports.spin = coroutine.create(function() while true do end end)\n"
    "exports.ok = function() return 1 end\n";
  static const char ca[] =
    "exports.run = function()\n"
    "  local ok, e = coroutine.resume(scripts.B.spin)\n"
    "  assert(not ok and e:find('hlua: call step limit exceeded', 1, true), tostring(e))\n"
    "  assert(scripts.B.ok() == 1)\n"
    "end\n";
  uint64_t mem, stepa, stepb;
  fresh(ca, cb, &pb);
  hlua_world_tick(w);
  CHECK(run(sa, "run") == HLUA_OK);
  CHECK(hlua_usage(w, sa, &mem, &stepa) == HLUA_OK && hlua_usage(w, sb, &mem, &stepb) == HLUA_OK);
  CHECK(stepb >= 50000);
  CHECK(stepa < 5000);
}

/* B unloaded: resuming its coroutine fails; a collected proxy releases B's ref at the tick */
static void test_thread_proxy_unload_and_collect(void) {
  static const char cb[] =
    "exports.gen = coroutine.create(function() coroutine.yield(1) coroutine.yield(2) end)\n"
    "exports.make = function() return coroutine.create(function() coroutine.yield(1) end) end\n";
  static const char ca[] =
    "local co, p\n"
    "exports.start = function() co = scripts.B.gen local ok, v = coroutine.resume(co) assert(ok and v == 1) end\n"
    "exports.finish = function()\n"
    "  local ok, e = coroutine.resume(co)\n"
    "  assert(not ok and e:find('unloaded', 1, true), tostring(e))\n"
    "end\n"
    "exports.hold = function() p = scripts.B.make() end\n"
    "exports.drop = function() p = nil end\n";
  fresh(ca, cb, NULL);
  CHECK(run(sa, "hold") == HLUA_OK);
  CHECK(threads(sb, 1) == 1);  /* the proxy's ref anchors B's thread */
  CHECK(run(sa, "drop") == HLUA_OK);
  CHECK(hlua_collect(w, sa) == HLUA_OK);
  hlua_world_tick(w);
  CHECK(threads(sb, 1) == 0);
  CHECK(run(sa, "start") == HLUA_OK);
  CHECK(hlua_unload(w, sb) == HLUA_OK);
  CHECK(run(sa, "finish") == HLUA_OK);
  CHECK(hlua_collect(w, sa) == HLUA_OK);
  hlua_world_tick(w);
}

/* coroutine.close of a proxy closes B's thread in B: its __close runs there */
static void test_thread_proxy_close(void) {
  static const char cb[] =
    "closed = 0\n"
    "exports.held = coroutine.create(function()\n"
    "  local x <close> = setmetatable({}, {__close = function() closed = closed + 1 end})\n"
    "  coroutine.yield(1)\n"
    "end)\n"
    "exports.closed = function() return closed end\n";
  static const char ca[] =
    "exports.run = function()\n"
    "  local co = scripts.B.held\n"
    "  assert(coroutine.resume(co))\n"
    "  assert(coroutine.close(co) == true)\n"
    "  assert(coroutine.status(co) == 'dead')\n"
    "end\n";
  fresh(ca, cb, NULL);
  CHECK(run(sa, "run") == HLUA_OK);
  CHECK(intof(sb, "closed") == 1);
}

/* C's coroutine passed C -> B -> A: A's proxy points at C directly, and goes home to C as the original */
static void test_thread_proxy_third_script(void) {
  static const char cc[] =
    "exports.co = coroutine.create(function() coroutine.yield('c1') end)\n"
    "exports.same = function(c) return rawequal(c, exports.co) end\n";
  static const char cb[] = "exports.get = function() return scripts.C.co end\n";
  static const char ca[] =
    "exports.run = function()\n"
    "  local co = scripts.B.get()\n"
    "  assert(rawequal(co, scripts.C.co))\n"
    "  local ok, v = coroutine.resume(co) assert(ok and v == 'c1', tostring(v))\n"
    "  assert(scripts.C.same(co))\n"
    "end\n";
  fresh(ca, cb, NULL);
  sc = load("C", cc, NULL);
  CHECK(sc != 0);
  CHECK(run(sa, "run") == HLUA_OK);
}

/* a hop thread of B that escaped as a proxy is never pooled: S's stale proxy can't reach E's later call */
static void test_escaped_hop_not_reused(void) {
  static const char cb[] =
    "exports.wait = function() scripts.S.add(coroutine.running()) return coroutine.yield('waiting') end\n"
    "exports.ask = function(q) return 'E got ' .. tostring(coroutine.yield(q)) end\n";
  static const char cs[] =
    "local held\n"
    "exports.add = function(co) held = co end\n"
    "exports.wake = function(v) return coroutine.resume(held, v) end\n"
    "exports.kill = function() return coroutine.close(held) end\n";
  static const char ca[] =
    "exports.d = function()\n"
    "  local co = coroutine.wrap(function() return scripts.B.wait() end)\n"
    "  assert(co() == 'waiting') assert(co('done') == 'done')\n"
    "end\n"
    "exports.e = function()\n"
    "  local co = coroutine.create(function() return scripts.B.ask('q?') end)\n"
    "  local ok, q = coroutine.resume(co) assert(ok and q == 'q?', tostring(q))\n"
    "  local hok, hv = scripts.S.wake('injected')\n"
    "  assert(not hok and hv == 'cannot resume dead coroutine', tostring(hv))\n"
    "  scripts.S.kill()\n"
    "  local ok2, r = coroutine.resume(co, 'answer') assert(ok2 and r == 'E got answer', tostring(r))\n"
    "end\n"
    "exports.pooled = function()\n"
    "  for i = 1, 3 do local co = coroutine.wrap(function() return scripts.B.ask(i) end) assert(co() == i) co(i) end\n"
    "end\n";
  hlua_Script ss;
  fresh(ca, cb, NULL);
  ss = load("S", cs, NULL);
  CHECK(ss != 0);
  CHECK(run(sa, "d") == HLUA_OK);
  CHECK(run(sa, "e") == HLUA_OK);
  CHECK(run(sa, "pooled") == HLUA_OK);  /* threads that never escaped are still pooled */
  CHECK(threads(sb, 1) >= 1 && threads(sb, 1) <= HB_HOPPOOL + 1);
}

/* a hop thread proxied only after it was pooled is dropped at the next pop: S's proxy can't reach E's call */
static void test_escaped_after_pooling_not_reused(void) {
  static const char cb[] =
    "exports.wait = function() exports.waiter = coroutine.running() return coroutine.yield('waiting') end\n"
    "exports.ask = function(q) return 'E got ' .. tostring(coroutine.yield(q)) end\n";
  static const char cs[] =
    "local held\n"
    "exports.grab = function() held = scripts.B.waiter end\n"
    "exports.status = function() return coroutine.status(held) end\n"
    "exports.wake = function(v) return coroutine.resume(held, v) end\n";
  static const char ca[] =
    "exports.d = function()\n"
    "  local co = coroutine.wrap(function() return scripts.B.wait() end)\n"
    "  assert(co() == 'waiting') assert(co('done') == 'done')\n"
    "end\n"
    "exports.e = function()\n"
    "  local co = coroutine.create(function() return scripts.B.ask('q?') end)\n"
    "  local ok, q = coroutine.resume(co) assert(ok and q == 'q?', tostring(q))\n"
    "  local st = scripts.S.status() assert(st == 'dead', st)\n"
    "  local hok, hv = scripts.S.wake('forged') assert(not hok, tostring(hv))\n"
    "  local ok2, r = coroutine.resume(co, 'answer') assert(ok2 and r == 'E got answer', tostring(r))\n"
    "end\n";
  fresh(ca, cb, NULL);
  CHECK(load("S", cs, NULL) != 0);
  CHECK(run(sa, "d") == HLUA_OK);     /* B's hop thread is pooled, not yet escaped */
  CHECK(run(hlua_script(w, "S"), "grab") == HLUA_OK);  /* now the pooled thread escapes */
  CHECK(run(sa, "e") == HLUA_OK);
}

/* the reviewer's variant: S grabs B's stored thread only after E's hop has popped it from the pool */
static void test_escaped_after_pop_not_reused(void) {
  static const char cb[] =
    "exports.wait = function() exports.waiter = coroutine.running() return coroutine.yield('waiting') end\n"
    "exports.ask = function(q) return 'E got ' .. tostring(coroutine.yield(q)) end\n";
  static const char cs[] =
    "local held\n"
    "exports.grab = function() held = scripts.B.waiter end\n"
    "exports.status = function() return coroutine.status(held) end\n"
    "exports.wake = function(v) return coroutine.resume(held, v) end\n";
  static const char ca[] =
    "exports.d = function()\n"
    "  local co = coroutine.wrap(function() return scripts.B.wait() end)\n"
    "  assert(co() == 'waiting') assert(co('done') == 'done')\n"
    "end\n"
    "exports.e = function()\n"
    "  local co = coroutine.create(function() return scripts.B.ask('q?') end)\n"
    "  local ok, q = coroutine.resume(co) assert(ok and q == 'q?', tostring(q))\n"
    "  scripts.S.grab()\n"
    "  local st = scripts.S.status() assert(st == 'dead', st)\n"
    "  local hok, hv = scripts.S.wake('forged') assert(not hok, tostring(hv))\n"
    "  local ok2, r = coroutine.resume(co, 'answer') assert(ok2 and r == 'E got answer', tostring(r))\n"
    "end\n";
  fresh(ca, cb, NULL);
  CHECK(load("S", cs, NULL) != 0);
  CHECK(run(sa, "d") == HLUA_OK);
  CHECK(run(sa, "e") == HLUA_OK);
}

/* a hop thread that escapes only from a __close run by hb_endhop's own close is not pooled either */
static void test_escaped_on_close_not_reused(void) {
  static const char cb[] =
    "exports.work = function()\n"
    "  local _ <close> = setmetatable({}, {__close = function() scripts.S.add(coroutine.running()) end})\n"
    "  return coroutine.yield('working')\n"
    "end\n"
    "exports.ask = function(q) return 'E got ' .. tostring(coroutine.yield(q)) end\n";
  static const char cs[] =
    "local held\n"
    "exports.add = function(co) held = co end\n"
    "exports.wake = function(v) return coroutine.resume(held, v) end\n";
  static const char ca[] =
    "exports.d = function()\n"
    "  local co = coroutine.wrap(function() return scripts.B.work() end)\n"
    "  assert(co() == 'working')\n"
    "  local t = {} for i = 1, 300 do t = {t} end\n"
    "  local ok, e = pcall(co, t)\n"
    "  assert(not ok and e:find('hlua: table nesting too deep', 1, true), tostring(e))\n"
    "end\n"
    "exports.e = function()\n"
    "  local co = coroutine.create(function() return scripts.B.ask('q?') end)\n"
    "  local ok, q = coroutine.resume(co) assert(ok and q == 'q?', tostring(q))\n"
    "  local hok, hv = scripts.S.wake('injected')\n"
    "  assert(not hok and hv == 'cannot resume dead coroutine', tostring(hv))\n"
    "  local ok2, r = coroutine.resume(co, 'answer') assert(ok2 and r == 'E got answer', tostring(r))\n"
    "end\n";
  fresh(ca, cb, NULL);
  CHECK(load("S", cs, NULL) != 0);
  CHECK(run(sa, "d") == HLUA_OK);
  CHECK(run(sa, "e") == HLUA_OK);
}

/* status of a proxy never raises or runs B; close fails with 'false, err' (budget spent, B unloaded) */
static void test_thread_proxy_status_close_fail(void) {
  static const hlua_Policy pb = {HLUA_LIBS_SAFE, 0, 100000, 0};
  static const char cb[] =
    "exports.co = coroutine.create(function() coroutine.yield(1) end)\n"
    "exports.spin = function() while true do end end\n";
  static const char ca[] =
    "local co\n"
    "exports.start = function() co = scripts.B.co assert(coroutine.resume(co)) end\n"
    "exports.status = function() return coroutine.status(co) end\n"
    "exports.close = function(msg)\n"
    "  local ok, e = coroutine.close(co)\n"
    "  assert(not ok and e:find(msg, 1, true), tostring(e))\n"
    "end\n"
    "exports.spent = function() return exports.close('hlua: step budget exhausted') end\n"
    "exports.gone = function() assert(coroutine.status(co) == 'dead') return exports.close('unloaded') end\n";
  uint64_t mem, s1, s2;
  hlua_Value v;
  int32_t n = 0;
  fresh(ca, cb, &pb);
  CHECK(run(sa, "start") == HLUA_OK);
  CHECK(run(sb, "spin") == HLUA_ERROR);  /* B's frame budget is spent */
  CHECK(hlua_usage(w, sb, &mem, &s1) == HLUA_OK);
  CHECK(hlua_call(w, sa, "status", NULL, 0, &v, 1, &n) == HLUA_OK && n == 1 && v.type == HLUA_STRING);
  if (n == 1 && v.type == HLUA_STRING) CHECK_STR(v.str, "suspended");
  CHECK(hlua_usage(w, sb, &mem, &s2) == HLUA_OK);
  CHECK(s2 == s1);
  CHECK(run(sa, "spent") == HLUA_OK);
  CHECK(hlua_unload(w, sb) == HLUA_OK);
  CHECK(run(sa, "gone") == HLUA_OK);
}

/* status of a proxy reads B's thread without B's stack: B at its memory limit with a full stack */
static void test_thread_proxy_status_at_memlimit(void) {
  static const char cb[] = "exports.co = coroutine.create(function() coroutine.yield(1) end)\n";
  static const char ca[] =
    "local co\n"
    "exports.start = function() co = scripts.B.co assert(coroutine.resume(co)) end\n"
    "exports.status = function() return coroutine.status(co) end\n";
  HScript *hs;
  lua_State *L;
  hlua_Value v;
  int32_t n = 0;
  int top;
  fresh(ca, cb, NULL);
  CHECK(run(sa, "start") == HLUA_OK);
  hs = hw_script(w, sb);
  L = hs->L;
  top = lua_gettop(L);
  hs->policy.memory = hs->memused;  /* white-box: no room left in B */
  while (lua_checkstack(L, 1)) lua_pushnil(L);  /* B's stack is full and can't grow */
  CHECK(!lua_checkstack(L, 1));
  CHECK(hlua_call(w, sa, "status", NULL, 0, &v, 1, &n) == HLUA_OK && n == 1 && v.type == HLUA_STRING);
  if (n == 1 && v.type == HLUA_STRING) CHECK_STR(v.str, "suspended");
  lua_settop(L, top);
  hs->policy.memory = 0;
}

/* A is trusted (it may set __gc): its finalizer can resurrect proxies after their own __gc queued the release */
static void fresh_trusted(const char *ca, const char *cb) {
  static const hlua_Policy trusted = {HLUA_LIBS_ALL, 0, 0, 0};
  if (w) hlua_world_free(w);
  w = hlua_world_new();
  sb = load("B", cb, NULL);
  sa = load("A", ca, &trusted);
  CHECK(sa && sb);
}

/* a resurrected function or thread proxy can't call, resume or copy what B later anchors in the released slot */
static void test_resurrected_proxy_released(void) {
  static const char cb[] =
    "exports.f = function() return 'f' end\n"
    "exports.co = coroutine.create(function() while true do coroutine.yield('co') end end)\n"
    "exports.echo = function(v) return v end\n"
    "exports.mint = function()\n"
    "  for i = 1, 8 do\n"
    "    local co = coroutine.create(function() while true do coroutine.yield('leak') end end)\n"
    "    coroutine.resume(co)\n"
    "    scripts.C.take(function() return 'leak' end, co)\n"
    "  end\n"
    "end\n";
  static const char cc[] = "local held = {}\nexports.take = function(f, co) held[#held + 1] = {f, co} end\n";
  static const char ca[] =
    "local function released(ok, e) assert(not ok and tostring(e):find('hlua: proxy was released', 1, true), tostring(e)) end\n"
    "exports.grab = function()\n"
    "  local f, co = scripts.B.f, scripts.B.co\n"
    "  setmetatable({}, {__gc = function() rf, rco = f, co end})\n"
    "end\n"
    "exports.use = function()\n"
    "  assert(rf and rco, 'not resurrected')\n"
    "  released(pcall(rf))\n"
    "  released(pcall(scripts.B.echo, rf))\n"
    "  released(pcall(scripts.C.take, rf))\n"
    "  released(coroutine.resume(rco))\n"
    "  released(pcall(scripts.B.echo, rco))\n"
    "  released(pcall(scripts.C.take, nil, rco))\n"
    "  assert(coroutine.status(rco) == 'dead')\n"
    "end\n";
  fresh_trusted(ca, cb);
  CHECK(load("C", cc, NULL) != 0);
  CHECK(run(sa, "grab") == HLUA_OK);
  CHECK(hlua_collect(w, sa) == HLUA_OK);  /* both proxies' __gc queue B's refs; the finalizer resurrects them */
  hlua_world_tick(w);                      /* B unrefs the slots */
  CHECK(run(sb, "mint") == HLUA_OK);       /* B's next refs take those slots (LIFO freelist) */
  CHECK(run(sa, "use") == HLUA_OK);
}

/* a hop handle resurrected after its __gc can't resume B's hop thread, and B's ref is released once */
static void test_resurrected_hop_released(void) {
  static const char ca[] =
    "exports.start = function()\n"
    "  local co = coroutine.create(function(n) return scripts.B.gen(n) end)\n"
    "  local ok, v = coroutine.resume(co, 3) assert(ok and v == 1)\n"
    "  setmetatable({}, {__gc = function() rco = co end})\n"
    "end\n"
    "exports.use = function()\n"
    "  assert(rco, 'not resurrected')\n"
    "  local ok, e = coroutine.resume(rco, 10)\n"
    "  assert(not ok and tostring(e):find('hlua: proxy was released', 1, true), tostring(e))\n"
    "  assert(coroutine.status(rco) == 'dead')\n"
    "end\n";
  lua_State *L;
  int r1, r2;
  fresh_trusted(ca, gen);
  CHECK(run(sa, "start") == HLUA_OK);
  CHECK(hops(sb) == 1);
  CHECK(hlua_collect(w, sa) == HLUA_OK);  /* the hop's __gc queues its thread's ref; co is resurrected */
  CHECK(run(sa, "use") == HLUA_OK);       /* before the tick: the slot still holds B's hop thread */
  hlua_world_tick(w);
  CHECK(hops(sb) == 0);
  L = hlua_state(w, sb);                  /* a double unref would hand out one slot twice */
  lua_newtable(L);
  r1 = luaL_ref(L, LUA_REGISTRYINDEX);
  lua_newtable(L);
  r2 = luaL_ref(L, LUA_REGISTRYINDEX);
  CHECK(r1 != r2);
  luaL_unref(L, LUA_REGISTRYINDEX, r2);
  luaL_unref(L, LUA_REGISTRYINDEX, r1);
}

/* ---- host coroutine handles (plan 92) ---- */

static const char hgen[] =
  "exports.co = coroutine.create(function(n) for i = 1, 3 do n = n + coroutine.yield(i * 10) end return 'done', n end)\n"
  "exports.get = function() return exports.co end\n"
  "exports.tab = function() return {co = exports.co} end\n"
  "exports.same = function(c) return rawequal(c, exports.co) end\n";

static hlua_Value hint(int64_t i) { hlua_Value v; memset(&v, 0, sizeof v); v.type = HLUA_INTEGER; v.integer = i; return v; }

/* B's generator reaches the host as a THREAD ref; the host drives it to the end */
static void test_host_resume(void) {
  hlua_Value out[4], a, key;
  int32_t n = -1;
  hlua_Ref co;
  uint64_t live;
  fresh("exports.status = function(c) return type(c) == 'userdata' and coroutine.status(c) end\n", hgen, NULL);
  live = hlua_liverefs(w);
  CHECK(hlua_call(w, sb, "get", NULL, 0, out, 1, &n) == HLUA_OK && n == 1 && out[0].type == HLUA_THREAD);
  co = out[0].ref;
  CHECK(hlua_costatus(w, co) == HLUA_CO_SUSPENDED);
  a = hint(1);
  CHECK(hlua_resume(w, co, &a, 1, out, 4, &n) == HLUA_YIELD && n == 1 && out[0].integer == 10);
  CHECK(hlua_costatus(w, co) == HLUA_CO_SUSPENDED);
  a = hint(2);
  CHECK(hlua_resume(w, co, &a, 1, out, 4, &n) == HLUA_YIELD && n == 1 && out[0].integer == 20);
  CHECK(hlua_resume(w, co, &a, 1, out, 4, &n) == HLUA_YIELD && n == 1 && out[0].integer == 30);
  a = hint(100);
  CHECK(hlua_resume(w, co, &a, 1, out, 4, &n) == HLUA_OK && n == 2 && out[0].type == HLUA_STRING &&
        !strcmp(out[0].str, "done") && out[1].type == HLUA_INTEGER && out[1].integer == 105);
  CHECK(hlua_costatus(w, co) == HLUA_CO_DEAD);
  CHECK(hlua_resume(w, co, NULL, 0, out, 4, &n) == HLUA_ERROR && n == 0);
  CHECK_CONTAINS(hlua_lasterror(w), "cannot resume dead coroutine");
  /* back into scripts: the owner gets the original, another script a proxy */
  a.type = HLUA_THREAD; a.ref = co;
  CHECK(hlua_call(w, sb, "same", &a, 1, out, 1, &n) == HLUA_OK && out[0].type == HLUA_BOOLEAN && out[0].boolean);
  CHECK(hlua_call(w, sa, "status", &a, 1, out, 1, &n) == HLUA_OK && out[0].type == HLUA_STRING && !strcmp(out[0].str, "dead"));
  /* table_get: a thread field is a THREAD ref too */
  CHECK(hlua_call(w, sb, "tab", NULL, 0, out, 1, &n) == HLUA_OK && out[0].type == HLUA_TABLE);
  memset(&key, 0, sizeof key); key.type = HLUA_STRING; key.str = "co"; key.len = 2;
  CHECK(hlua_table_get(w, out[0].ref, &key, &out[1]) == HLUA_OK && out[1].type == HLUA_THREAD);
  CHECK(hlua_costatus(w, out[1].ref) == HLUA_CO_DEAD);
  hlua_release(w, out[0].ref);
  hlua_release(w, out[1].ref);
  hlua_release(w, co);
  CHECK(hlua_liverefs(w) == live);
}

static hlua_Ref waitco;
static int waitst, waitres;
static char waiterr[128];

/* yields its argument to the host; inside, the coroutine is running and can't be resumed */
static int wait_cb(void *ud, hlua_World *ww, hlua_Script caller, const hlua_Value *args, int32_t nargs,
                   hlua_Value *out, int32_t maxout, int32_t *nout) {
  hlua_Value r;
  int32_t n;
  (void)ud; (void)caller; (void)maxout;
  waitst = hlua_costatus(ww, waitco);
  waitres = hlua_resume(ww, waitco, NULL, 0, &r, 1, &n);
  snprintf(waiterr, sizeof waiterr, "%s", hlua_lasterror(ww));
  if (nargs != 1) return HLUA_ERROR;
  out[0] = args[0];
  *nout = 1;
  return HLUA_YIELD;
}

/* host-driven wait: the coroutine waits in a C callback, the host resumes it on later frames */
static void test_host_resume_wait(void) {
  static const char cb[] =
    "exports.co = coroutine.create(function() local a = wait(1) local b = wait(2) return a + b end)\n"
    "exports.get = function() return exports.co end\n";
  hlua_Value out[2], a;
  int32_t n = 0;
  fresh("", cb, NULL);
  CHECK(hlua_register(w, 0, "wait", wait_cb, NULL) == HLUA_OK);
  CHECK(hlua_call(w, sb, "get", NULL, 0, out, 1, &n) == HLUA_OK && out[0].type == HLUA_THREAD);
  waitco = out[0].ref;
  hlua_world_tick(w);
  CHECK(hlua_resume(w, waitco, NULL, 0, out, 2, &n) == HLUA_YIELD && n == 1 && out[0].integer == 1);
  CHECK(waitst == HLUA_CO_RUNNING && waitres == HLUA_ERROR);
  CHECK_CONTAINS(waiterr, "cannot resume non-suspended coroutine");
  hlua_world_tick(w);
  a = hint(10);
  CHECK(hlua_resume(w, waitco, &a, 1, out, 2, &n) == HLUA_YIELD && n == 1 && out[0].integer == 2);
  hlua_world_tick(w);
  a = hint(20);
  CHECK(hlua_resume(w, waitco, &a, 1, out, 2, &n) == HLUA_OK && n == 1 && out[0].integer == 30);
  CHECK(hlua_costatus(w, waitco) == HLUA_CO_DEAD);
  hlua_release(w, waitco);
}

/* each resume is one metered entry into the owner; bad refs, unload, release */
static void test_host_resume_limits(void) {
  static const hlua_Policy pb = {HLUA_LIBS_SAFE, 0, 0, 50000};
  static const char cb[] =
    "exports.slow = coroutine.create(function()\n"
    "  for i = 1, 30000 do end coroutine.yield(1)\n"
    "  for i = 1, 30000 do end coroutine.yield(2)\n"
    "  while true do end\n"
    "end)\n"
    "exports.get = function() return exports.slow end\n"
    "exports.make = function() return coroutine.create(function() coroutine.yield(1) end) end\n";
  hlua_Value out[2];
  int32_t n = 0;
  uint64_t mem, sbsteps = 0, sasteps = 1, live;
  hlua_Ref co, co2, t;
  hlua_World *w2;
  fresh("", cb, &pb);
  live = hlua_liverefs(w);
  CHECK(hlua_call(w, sb, "get", NULL, 0, out, 1, &n) == HLUA_OK && out[0].type == HLUA_THREAD);
  co = out[0].ref;
  hlua_world_tick(w);
  /* 30000 steps per resume fit B's per-call limit of 50000; the spin is killed and charged to B */
  CHECK(hlua_resume(w, co, NULL, 0, out, 2, &n) == HLUA_YIELD && out[0].integer == 1);
  CHECK(hlua_resume(w, co, NULL, 0, out, 2, &n) == HLUA_YIELD && out[0].integer == 2);
  CHECK(hlua_resume(w, co, NULL, 0, out, 2, &n) == HLUA_ERROR);
  CHECK_CONTAINS(hlua_lasterror(w), "hlua: call step limit exceeded");
  hlua_usage(w, sb, &mem, &sbsteps);
  hlua_usage(w, sa, &mem, &sasteps);
  CHECK(sbsteps >= 100000 && sasteps < 5000);
  CHECK(hlua_costatus(w, co) == HLUA_CO_DEAD);
  /* release + tick frees B's anchors */
  CHECK(hlua_call(w, sb, "make", NULL, 0, out, 1, &n) == HLUA_OK && out[0].type == HLUA_THREAD);
  co2 = out[0].ref;
  CHECK(hlua_resume(w, co2, NULL, 0, out, 2, &n) == HLUA_YIELD);
  CHECK(threads(sb, 1) == 2);
  hlua_release(w, co);
  hlua_release(w, co2);
  CHECK(hlua_liverefs(w) == live);
  lua_gc(w->H, LUA_GCCOLLECT);
  hlua_world_tick(w);
  CHECK(threads(sb, 1) == 0);
  /* released, foreign and non-thread refs */
  CHECK(hlua_resume(w, co2, NULL, 0, out, 2, &n) == HLUA_ERROR);
  CHECK_CONTAINS(hlua_lasterror(w), "hlua: invalid or released reference");
  CHECK(hlua_costatus(w, co2) == -1);
  CHECK(hlua_call(w, sb, "make", NULL, 0, out, 1, &n) == HLUA_OK && out[0].type == HLUA_THREAD);
  co2 = out[0].ref;
  w2 = hlua_world_new();
  CHECK(hlua_resume(w2, co2, NULL, 0, out, 2, &n) == HLUA_ERROR);
  CHECK_CONTAINS(hlua_lasterror(w2), "hlua: value belongs to another world");
  CHECK(hlua_costatus(w2, co2) == -1);
  hlua_world_free(w2);
  t = hlua_table_new(w);
  CHECK(hlua_resume(w, t, NULL, 0, out, 2, &n) == HLUA_ERROR);
  CHECK_CONTAINS(hlua_lasterror(w), "hlua: not a thread");
  CHECK(hlua_costatus(w, t) == -1);
  hlua_release(w, t);
  /* owner unloaded: resume fails, status is dead */
  CHECK(hlua_resume(w, co2, NULL, 0, out, 2, &n) == HLUA_YIELD);
  CHECK(hlua_unload(w, sb) == HLUA_OK);
  CHECK(hlua_resume(w, co2, NULL, 0, out, 2, &n) == HLUA_ERROR);
  CHECK_CONTAINS(hlua_lasterror(w), "unloaded");
  CHECK(hlua_costatus(w, co2) == HLUA_CO_DEAD);
  hlua_release(w, co2);
  lua_gc(w->H, LUA_GCCOLLECT);
  hlua_world_tick(w);
  CHECK(hlua_liverefs(w) == live);
}

int main(void) {
  MT_RUN(test_yield_across);
  MT_RUN(test_not_in_coroutine);
  MT_RUN(test_pcall);
  MT_RUN(test_call_limit_per_resume);
  MT_RUN(test_frame_budget_fails_fast);
  MT_RUN(test_unload_while_suspended);
  MT_RUN(test_close_and_collect);
  MT_RUN(test_close_on_failed_hop);
  MT_RUN(test_tick_from_close_bounded);
  MT_RUN(test_queued_closes_wait_for_budget);
  MT_RUN(test_exhausted_close_blocks_no_one);
  MT_RUN(test_deep_close_blocks_no_one);
  MT_RUN(test_thread_pool);
  MT_RUN(test_reused_threads);
  MT_RUN(test_thread_proxy);
  MT_RUN(test_thread_proxy_budget);
  MT_RUN(test_thread_proxy_unload_and_collect);
  MT_RUN(test_thread_proxy_close);
  MT_RUN(test_thread_proxy_third_script);
  MT_RUN(test_escaped_hop_not_reused);
  MT_RUN(test_escaped_on_close_not_reused);
  MT_RUN(test_escaped_after_pooling_not_reused);
  MT_RUN(test_escaped_after_pop_not_reused);
  MT_RUN(test_thread_proxy_status_close_fail);
  MT_RUN(test_thread_proxy_status_at_memlimit);
  MT_RUN(test_resurrected_proxy_released);
  MT_RUN(test_resurrected_hop_released);
  MT_RUN(test_host_resume);
  MT_RUN(test_host_resume_wait);
  MT_RUN(test_host_resume_limits);
  hlua_world_free(w);
  return MT_DONE();
}
