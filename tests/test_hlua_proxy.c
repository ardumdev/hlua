/* test_hlua_proxy.c — white-box tests for function proxies between scripts */
#include <string.h>
#include "minitest.h"
#include "hlua_int.h"

static hlua_World *w;
static hlua_Script sa, sb;
static lua_State *A, *B;

static int copy_f(lua_State *to) {
  hb_copy(w, (lua_State *)lua_touserdata(to, 1), (int)lua_tointeger(to, 2), to);
  lua_setglobal(to, lua_tostring(to, 3));
  return 0;
}

/* copies global 'name' of 'from' into global 'as' of 'to' in a protected call on 'to' */
static int share(lua_State *from, const char *name, lua_State *to, const char *as) {
  int top = lua_gettop(from), st;
  lua_getglobal(from, name);
  lua_pushcfunction(to, copy_f);
  lua_pushlightuserdata(to, from);
  lua_pushinteger(to, lua_gettop(from));
  lua_pushstring(to, as);
  st = lua_pcall(to, 3, 0, 0);
  if (st != LUA_OK) { printf("copy error: %s\n", lua_tostring(to, -1)); lua_pop(to, 1); }
  lua_settop(from, top);
  return st;
}

static int run(lua_State *L, const char *code) {
  int st = mt_dostring(L, code);
  if (st != LUA_OK) { printf("lua error: %s\n", lua_tostring(L, -1)); lua_pop(L, 1); }
  return st;
}

static void fresh(const char *ca, const char *cb, const hlua_Policy *pa) {
  if (w) hlua_world_free(w);
  w = hlua_world_new();
  sa = hlua_load(w, "A", ca, strlen(ca), pa);
  sb = hlua_load(w, "B", cb, strlen(cb), NULL);
  A = hlua_state(w, sa);
  B = hlua_state(w, sb);
  CHECK(A && B);
}

static void test_call(void) {
  fresh("n = 0; function f(x) n = n + 1; return x * 2, 'y' end", "", NULL);
  CHECK(share(A, "f", B, "f") == LUA_OK);
  CHECK(run(B, "local a, b = f(21); assert(a == 42 and b == 'y')") == LUA_OK);
  CHECK(run(A, "assert(n == 1)") == LUA_OK);
}

static void test_host_function(void) {
  fresh("", "", NULL);
  CHECK(mt_dostring(w->H, "function h(x) return x + 1 end") == LUA_OK);
  CHECK(share(w->H, "h", B, "h") == LUA_OK);
  CHECK(run(B, "assert(h(1) == 2)") == LUA_OK);
}

static void test_errors(void) {
  fresh("function boom() error('boom') end\nfunction tab() error({}) end", "", NULL);
  CHECK(share(A, "boom", B, "boom") == LUA_OK);
  CHECK(share(A, "tab", B, "tab") == LUA_OK);
  CHECK(run(B, "local ok, e = pcall(boom); assert(not ok and e == 'A:1: boom', e)\n"
               "ok, e = pcall(tab); assert(not ok and e == '(error object is a table value)', e)") == LUA_OK);
}

static void test_round_trip(void) {
  fresh("function id(x) return x end", "", NULL);
  CHECK(share(A, "id", B, "id") == LUA_OK);
  CHECK(run(B, "local function g() end; assert(rawequal(id(g), g))") == LUA_OK);
}

static void test_same_proxy(void) {
  fresh("function f() end", "", NULL);
  CHECK(share(A, "f", B, "f1") == LUA_OK);
  CHECK(share(A, "f", B, "f2") == LUA_OK);
  CHECK(run(B, "assert(rawequal(f1, f2))") == LUA_OK);
}

static void test_depth(void) {
  fresh("function f(n) if n == 0 then return 0 end return g(n - 1) end",
        "function g(n) if n == 0 then return 0 end return f(n - 1) end", NULL);
  CHECK(share(A, "f", B, "f") == LUA_OK);
  CHECK(share(B, "g", A, "g") == LUA_OK);
  CHECK(run(B, "local ok, e = pcall(f, 10000); assert(not ok and e:find('call depth exceeded'), e)\n"
               "assert(f(10) == 0)") == LUA_OK);
}

/* a coroutine inside each hop must not reset the C-call count: the whole A<->B chain shares one
   LUAI_MAXCCALLS budget and the hop guard, not Lua's own limit, stops it. No nesting inside a hop:
   deep nesting there ends with Lua's "C stack overflow" in A whenever a hop lands just under the guard */
static void test_cstack_coroutine(void) {
  fresh("function f(n) return coroutine.wrap(function() return g(n) end)() end",
        "function g(n) if n == 0 then return 0 end return f(n - 1) end", NULL);
  CHECK(share(A, "f", B, "f") == LUA_OK);
  CHECK(share(B, "g", A, "g") == LUA_OK);
  CHECK(run(B, "local ok, e = pcall(f, 50)\n"
               "assert(not ok and e:find('call depth exceeded'), e)\n"
               "assert(f(0) == 0)") == LUA_OK);
}

/* each hop nests ~150 pcall levels inside a coroutine of A; the chain must share one C-call
   budget (LUAI_MAXCCALLS) instead of starting fresh per hop, or the native stack overflows.
   Which limit fires depends on where a hop lands, so either error is fine: only no crash matters */
static void test_cstack_nested(void) {
  fresh("local function nest(k, n)\n"
        "  if k == 0 then return g(n) end\n"
        "  local ok, r = pcall(nest, k - 1, n)\n"
        "  if not ok then error(r, 0) end\n"
        "  return r\n"
        "end\n"
        "function f(n) return coroutine.wrap(function() return nest(150, n) end)() end",
        "function g(n) if n == 0 then return 0 end return f(n - 1) end", NULL);
  CHECK(share(A, "f", B, "f") == LUA_OK);
  CHECK(share(B, "g", A, "g") == LUA_OK);
  CHECK(run(B, "local ok, e = pcall(f, 50)\n"
               "assert(not ok and (e:find('call depth exceeded') or e:find('stack overflow')), e)\n"
               "assert(f(0) == 0)") == LUA_OK);
}

static void test_callee_pays(void) {
  static const hlua_Policy pa = {HLUA_LIBS_SAFE, 0, 100000, 0};
  uint64_t a0, a1, b0, b1;
  fresh("function loop() while true do end end", "", &pa);
  CHECK(share(A, "loop", B, "loop") == LUA_OK);
  hlua_usage(w, sa, NULL, &a0);
  hlua_usage(w, sb, NULL, &b0);
  CHECK(run(B, "local ok, e = pcall(loop); assert(not ok and e:find('step budget exhausted'), e)") == LUA_OK);
  hlua_usage(w, sa, NULL, &a1);
  hlua_usage(w, sb, NULL, &b1);
  CHECK(a1 - a0 >= 100000);
  CHECK(b1 - b0 < 1000);
}

/* the cost of copying arguments into the callee is charged to the caller */
static void test_caller_pays_args(void) {
  uint64_t a0, a1, b0, b1;
  fresh("t = {} for i = 1, 65536 do t[i] = i end", "function f() end", NULL);
  CHECK(share(B, "f", A, "f") == LUA_OK);
  hlua_usage(w, sa, NULL, &a0);
  hlua_usage(w, sb, NULL, &b0);
  CHECK(run(A, "f(t)") == LUA_OK);
  hlua_usage(w, sa, NULL, &a1);
  hlua_usage(w, sb, NULL, &b1);
  CHECK(a1 - a0 >= 8000);  /* ~1 MB copied / 64 per step, with slack */
  CHECK(b1 - b0 < 1000);
}

/* a copy that fails partway (nesting past HB_MAXNEST) is still the caller's cost */
static void test_caller_pays_failed_copy(void) {
  uint64_t a0, a1, b0, b1;
  fresh("t = {} for i = 1, 65536 do t[i] = i end deep = {} for i = 1, 110 do deep = {deep} end", "function f() end", NULL);
  CHECK(share(B, "f", A, "f") == LUA_OK);
  hlua_usage(w, sa, NULL, &a0);
  hlua_usage(w, sb, NULL, &b0);
  CHECK(run(A, "local ok = pcall(f, t, deep); assert(not ok)") == LUA_OK);
  hlua_usage(w, sa, NULL, &a1);
  hlua_usage(w, sb, NULL, &b1);
  CHECK(a1 - a0 >= 8000);
  CHECK(b1 - b0 < 1000);
}

static void test_unloaded(void) {
  fresh("function f() end", "", NULL);
  CHECK(share(A, "f", B, "f") == LUA_OK);
  CHECK(hlua_unload(w, sa) == HLUA_OK);
  CHECK(run(B, "local ok, e = pcall(f); assert(not ok and e:find('unloaded'), e)") == LUA_OK);
}

/* how many values in L's registry are rawequal to global 'name' (refs anchor proxied functions) */
static int registry_refs(lua_State *L, const char *name) {
  int n = 0;
  lua_getglobal(L, name);
  lua_pushnil(L);
  while (lua_next(L, LUA_REGISTRYINDEX)) {
    n += lua_rawequal(L, -1, -3);
    lua_pop(L, 1);
  }
  lua_pop(L, 1);
  return n;
}

static void test_release(void) {
  size_t n0;
  fresh("function f() end\nfunction g() return 7 end", "", NULL);
  CHECK(share(A, "f", B, "f") == LUA_OK);
  CHECK(share(A, "g", B, "g") == LUA_OK);
  CHECK(registry_refs(A, "f") == 1 && registry_refs(A, "g") == 1);
  CHECK(run(B, "f = nil") == LUA_OK);
  lua_gc(B, LUA_GCCOLLECT);
  n0 = w->nreleased;
  hlua_world_tick(w);
  CHECK(w->nreleased == n0 + 1);
  CHECK(registry_refs(A, "f") == 0);  /* f's ref freed in the owner */
  CHECK(registry_refs(A, "g") == 1);  /* g is still proxied: kept */
  CHECK(run(B, "assert(g() == 7)") == LUA_OK);
}

/* a proxy of C's function passed on by A becomes a direct proxy of C in B */
static void test_third_script(void) {
  static const char cc[] = "n = 0; function h() n = n + 1; return n end";
  hlua_Script sc;
  lua_State *C;
  fresh("", "", NULL);
  sc = hlua_load(w, "C", cc, strlen(cc), NULL);
  C = hlua_state(w, sc);
  CHECK(C != NULL);
  CHECK(share(C, "h", A, "h") == LUA_OK);
  CHECK(share(A, "h", B, "h1") == LUA_OK);
  CHECK(share(C, "h", B, "h2") == LUA_OK);
  CHECK(run(B, "assert(rawequal(h1, h2))") == LUA_OK);
  CHECK(hlua_unload(w, sa) == HLUA_OK);  /* A gone: a proxy routed through A would fail */
  CHECK(run(B, "assert(h1() == 1)") == LUA_OK);
  CHECK(run(C, "assert(n == 1)") == LUA_OK);
  CHECK(share(B, "h1", C, "back") == LUA_OK);  /* coming home: the original */
  CHECK(run(C, "assert(rawequal(back, h))") == LUA_OK);
}

/* one dedup map per call direction: 1000 references to one 1 MB string copy it once */
static void test_shared_arg_map(void) {
  static const hlua_Policy lim = {HLUA_LIBS_SAFE, 16u << 20, 0, 0};
  static const char ca[] = "function echo(...) return select('#', ...), ... end";
  if (w) hlua_world_free(w);
  w = hlua_world_new();
  sa = hlua_load(w, "A", ca, strlen(ca), &lim);
  sb = hlua_load(w, "B", "", 0, &lim);
  A = hlua_state(w, sa);
  B = hlua_state(w, sb);
  CHECK(A && B);
  CHECK(share(A, "echo", B, "echo") == LUA_OK);
  CHECK(run(B, "local s = string.rep('x', 1000000); local t = {}\n"
               "for i = 1, 1000 do t[i] = s end\n"
               "local r = table.pack(echo(table.unpack(t)))\n"
               "assert(r.n == 1001 and r[1] == 1000 and r[1001] == s)") == LUA_OK);
}

/* a loading script once had id 0, the host's id: its functions became proxies of H and
   host proxies looked "home" in it. Simulated by zeroing a loaded script's id. */
static void test_loading_not_host(void) {
  fresh("function f() return 'A' end", "", NULL);
  CHECK(mt_dostring(w->H, "function h() return 'H' end") == LUA_OK);
  CHECK(share(w->H, "h", B, "h") == LUA_OK);
  w->scripts[sa - 1]->id = 0;
  CHECK(share(A, "f", B, "f") != LUA_OK);  /* refused: would be a proxy of H */
  CHECK(share(B, "h", A, "h") == LUA_OK);  /* H's proxy is not "home" in A */
  w->scripts[sa - 1]->id = sa;
  CHECK(run(A, "assert(h() == 'H')") == LUA_OK);
}

/* the id and slot are taken before the chunk runs; a failed load must clear its slot */
static void test_failed_load(void) {
  size_t i;
  if (w) hlua_world_free(w);
  w = hlua_world_new();
  CHECK(hlua_load(w, "A", "error('x')", 10, NULL) == 0);
  for (i = 0; i < w->nscripts; i++) CHECK(w->scripts[i] == NULL);
  sa = hlua_load(w, "A", "", 0, NULL);
  CHECK(sa != 0 && hlua_state(w, sa) != NULL);
}

/* F17: a reader that keeps making and dropping proxies of B's functions between ticks; allocation drives
   its GC (the safe policy has no collectgarbage) */
static const char churn_b[] = "function fn() end function gn() end exports.fn = fn exports.gn = gn";
static const char churn_a[] = "for i = 1, 100000 do local f, g = scripts.B.fn, scripts.B.gn; f, g = nil, nil; local junk = {} end";

/* B keeps one anchor per proxied object, however many proxies were made and dropped */
static void test_proxy_churn_one_anchor(void) {
  uint64_t m0, m1;
  fresh("", churn_b, NULL);
  hlua_world_tick(w);
  CHECK(hlua_collect(w, sb) == HLUA_OK);
  hlua_usage(w, sb, &m0, NULL);
  CHECK(run(A, churn_a) == LUA_OK);
  CHECK(hlua_collect(w, sb) == HLUA_OK);  /* live bytes: B's own garbage aside */
  hlua_usage(w, sb, &m1, NULL);
  CHECK(registry_refs(B, "fn") <= 1 && registry_refs(B, "gn") <= 1);
  CHECK(m1 < m0 + 1024);
  lua_gc(A, LUA_GCCOLLECT);
  hlua_world_tick(w);
  CHECK(registry_refs(B, "fn") == 0 && registry_refs(B, "gn") == 0);
  CHECK(run(A, "assert(scripts.B.fn ~= nil)") == LUA_OK);  /* still proxied after the release */
}

/* the same churn queues one release entry per object, not one per dropped proxy */
static void test_release_queue_bounded(void) {
  fresh("", churn_b, NULL);
  hlua_world_tick(w);
  CHECK(run(A, churn_a) == LUA_OK);
  lua_gc(A, LUA_GCCOLLECT);
  CHECK(w->npending <= 2);
  hlua_world_tick(w);
  CHECK(w->npending == 0);
}

/* more distinct objects than the queue index's first capacity (64): it rehashes, and after each tick its
   slots point at released entries; churn coalesces into at most one entry per object */
static int registry_fns(lua_State *L) {
  int n = 0;
  lua_pushnil(L);
  while (lua_next(L, LUA_REGISTRYINDEX)) {
    n += lua_type(L, -1) == LUA_TFUNCTION;
    lua_pop(L, 1);
  }
  return n;
}

static void test_release_queue_many_objects(void) {
  static const char cb[] = "local t = {} for i = 1, 200 do t[i] = function() return i end end exports.t = t";
  static const char ca[] = "for i = 1, 20 do local t = scripts.B.t; t = nil; local junk = {} end";
  int r, base;
  fresh("", cb, NULL);
  hlua_world_tick(w);
  base = registry_fns(B);
  for (r = 0; r < 5; r++) {
    CHECK(run(A, ca) == LUA_OK);
    lua_gc(A, LUA_GCCOLLECT);
    CHECK(w->npending <= 200);
    CHECK(registry_fns(B) == base + 200);  /* one anchor per object, held until the tick */
    hlua_world_tick(w);
    CHECK(w->npending == 0);
  }
  CHECK(registry_fns(B) == base);
}

int main(void) {
  MT_RUN(test_call);
  MT_RUN(test_host_function);
  MT_RUN(test_errors);
  MT_RUN(test_round_trip);
  MT_RUN(test_same_proxy);
  MT_RUN(test_depth);
  MT_RUN(test_cstack_coroutine);
  MT_RUN(test_cstack_nested);
  MT_RUN(test_callee_pays);
  MT_RUN(test_caller_pays_args);
  MT_RUN(test_caller_pays_failed_copy);
  MT_RUN(test_unloaded);
  MT_RUN(test_release);
  MT_RUN(test_third_script);
  MT_RUN(test_shared_arg_map);
  MT_RUN(test_loading_not_host);
  MT_RUN(test_failed_load);
  MT_RUN(test_proxy_churn_one_anchor);
  MT_RUN(test_release_queue_bounded);
  MT_RUN(test_release_queue_many_objects);
  hlua_world_free(w);
  return MT_DONE();
}
