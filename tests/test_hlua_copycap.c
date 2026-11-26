/* test_hlua_copycap.c — a copy between states grows the destination by at most 2x the source's memory limit; the host state has its own cap */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "minitest.h"
#include "hlua.h"
#include "hlua_int.h"  /* white-box: w->H for a full collection of the host state */

#define LIMIT (256 * 1024)

static int sunk;

static int sink(void *ud, hlua_World *w, hlua_Script caller, const hlua_Value *args, int32_t nargs,
                hlua_Value *out, int32_t maxout, int32_t *nout) {
  int i;
  (void)ud; (void)caller; (void)out; (void)maxout; (void)nout;
  for (i = 0; i < nargs; i++) hlua_release(w, args[i].ref);
  sunk++;
  return HLUA_OK;
}

static uint64_t mem(hlua_World *w, hlua_Script s) {
  uint64_t m = 0;
  CHECK(hlua_usage(w, s, &m, NULL) == HLUA_OK);
  return m;
}

/* A (untrusted, 256 KB) holds 'v' built by 'build'; B (no memory limit) reads scripts.A.v */
static hlua_World *world(const char *build, hlua_Script *a, hlua_Script *b) {
  static const char tail[] =
    "\nexports.v = v\n"
    "exports.send = function() sink(v) end\n"
    "exports.get = function() return v end\n";
  static const char reader[] = "exports.read = function() return scripts.A.v ~= nil end";
  hlua_Policy p = {HLUA_LIBS_SAFE, LIMIT, 0, 0};
  hlua_World *w = hlua_world_new();
  char code[1024];
  snprintf(code, sizeof code, "%s%s", build, tail);
  CHECK(hlua_register(w, 0, "sink", sink, NULL) == HLUA_OK);
  *a = hlua_load(w, "A", code, strlen(code), &p);
  if (!*a) printf("load A: %s\n", hlua_lasterror(w));
  *b = hlua_load(w, "B", reader, strlen(reader), NULL);
  CHECK(*a && *b);
  return w;
}

/* the three ways a value leaves A: callback args, export result to the host, another script's read */
static int run(hlua_World *w, hlua_Script a, hlua_Script b, int path) {
  hlua_Value out[1];
  int32_t n = 0;
  int st = path == 0 ? hlua_call(w, a, "send", NULL, 0, out, 1, &n)
         : path == 1 ? hlua_call(w, a, "get", NULL, 0, out, 1, &n)
                     : hlua_call(w, b, "read", NULL, 0, out, 1, &n);
  if (st == HLUA_OK && n == 1) hlua_release(w, out[0].ref);
  return st;
}

/* ~200 KB of distinct strings: every copy fits in 2x the limit */
static void test_within_twice_the_limit(void) {
  hlua_Script a, b;
  hlua_World *w = world("v = {} for i = 1, 1300 do v[i] = string.rep('x', 120) .. i end", &a, &b);
  int path;
  printf("A holds %llu bytes\n", (unsigned long long)mem(w, a));
  for (path = 0; path < 3; path++) {
    int st = run(w, a, b, path);
    if (st != HLUA_OK) printf("path %d: %s\n", path, hlua_lasterror(w));
    CHECK(st == HLUA_OK);
  }
  hlua_world_free(w);
}

/* proxies: one cycle runs their __gc, the next frees them; the tick releases A's refs */
static void collect(hlua_World *w, hlua_Script b) {
  lua_gc(w->H, LUA_GCCOLLECT);
  lua_gc(w->H, LUA_GCCOLLECT);
  CHECK(hlua_collect(w, b) == HLUA_OK);
  CHECK(hlua_collect(w, b) == HLUA_OK);
  hlua_world_tick(w);
}

/* distinct closures, proxied out of A. Since plan 112 each shared object costs its owner an anchor (~56 B),
   so a proxy costs the destination < 2x what its closure costs A: A's own limit ("hlua: not enough memory")
   or the destination's cap may fire first. The cap in hb_copyn is a backstop no closure payload can reach;
   what is asserted is the bound: the destination grows by at most 2 x LIMIT. */
static void test_over_twice_the_limit_fails(void) {
  hlua_Script a, b;
  hlua_World *w = world("v = {} for i = 1, 3400 do v[i] = function() end end", &a, &b);
  uint64_t h0, a0 = mem(w, a);
  int path;
  printf("A holds %llu bytes\n", (unsigned long long)a0);
  for (path = 0; path < 3; path++) {
    uint64_t d0;
    long long grew;
    int st;
    collect(w, b);
    h0 = mem(w, 0);
    d0 = path == 2 ? mem(w, b) : h0;
    st = run(w, a, b, path);
    grew = (long long)((path == 2 ? mem(w, b) : mem(w, 0)) - d0);
    printf("path %d: st %d, dest grew %lld (%s)\n", path, st, grew, st ? hlua_lasterror(w) : "");
    CHECK(st == HLUA_ERROR);
    CHECK_CONTAINS(hlua_lasterror(w), "not enough memory");
    CHECK(grew <= 2 * LIMIT);  /* from either side's limit, the destination never grows past the cap */
    collect(w, b);
    /* the failed copy's garbage is gone; the weak proxy cache keeps its grown hash part (~100 KB) until it rehashes */
    CHECK(mem(w, 0) <= h0 + LIMIT / 2);
  }
  hlua_world_free(w);
}

/* white-box: copies A's global v into a value on B's stack with hb_copy, in a protected call on B */
static int copy_v(lua_State *to) {
  lua_State *from = (lua_State *)lua_touserdata(to, 2);
  lua_getglobal(from, "v");
  hb_copy((hlua_World *)lua_touserdata(to, 1), from, -1, to);
  return 1;
}

static int copy_from(hlua_World *w, lua_State *from, lua_State *to) {
  int top = lua_gettop(from), st;
  lua_pushcfunction(to, copy_v);
  lua_pushlightuserdata(to, w);
  lua_pushlightuserdata(to, from);
  st = lua_pcall(to, 2, 1, 0);
  lua_settop(from, top);
  return st;
}

/* the 2x cap itself (hw_alloc): A's limit is lowered after it built ~800 KB, so the copy needs more than
   2 x 64 KB in B while A allocates nothing; no proxies, so no anchor in A can fail first */
static void test_cap_refuses_copy(void) {
  static const char code[] = "v = {} for i = 1, 200 do v[i] = string.rep('x', 4000) .. i end";
  hlua_Policy small = {HLUA_LIBS_SAFE, 64 * 1024, 0, 0};
  hlua_World *w = hlua_world_new();
  hlua_Script a = hlua_load(w, "A", code, strlen(code), NULL);
  hlua_Script b = hlua_load(w, "B", "", 0, NULL);
  lua_State *A = hlua_state(w, a), *B = hlua_state(w, b);
  uint64_t b0;
  CHECK(A && B);
  CHECK(hlua_policy(w, a, &small) == HLUA_OK);
  b0 = mem(w, b);
  CHECK(copy_from(w, A, B) != LUA_OK);
  CHECK(lua_type(B, -1) == LUA_TSTRING && strcmp(lua_tostring(B, -1), "not enough memory") == 0);  /* the cap's refusal, not "hlua: not enough memory" */
  CHECK(mem(w, b) - b0 <= 2 * 64 * 1024);
  lua_pop(B, 1);
  small.memory = 0;
  CHECK(hlua_policy(w, a, &small) == HLUA_OK);
  CHECK(copy_from(w, A, B) == LUA_OK);  /* the same copy with no source limit: the cap was what refused it */
  lua_pop(B, 1);
  hlua_world_free(w);
}

/* the host state's own cap: hlua_policy/hlua_usage with id 0 */
static void test_host_cap(void) {
  static const char code[] =
    "v = {} for i = 1, 1300 do v[i] = string.rep('x', 120) .. i end\n"
    "exports.send = function() return pcall(sink, v) end\n"
    "exports.sendraw = function() sink(v) end\n";
  hlua_Policy cap = {0, 0, 0, 0};
  hlua_World *w = hlua_world_new();
  hlua_Script s;
  hlua_Value out[2];
  int32_t n = 0;
  uint64_t h, steps = 1;
  CHECK(hlua_register(w, 0, "sink", sink, NULL) == HLUA_OK);
  s = hlua_load(w, "S", code, strlen(code), NULL);  /* no script limit: only the host cap applies */
  CHECK(s != 0);
  CHECK(hlua_usage(w, 0, &h, &steps) == HLUA_OK);
  CHECK(h > 0 && steps == 0);
  cap.memory = h + 64 * 1024;
  CHECK(hlua_policy(w, 0, &cap) == HLUA_OK);
  CHECK(hlua_call(w, s, "send", NULL, 0, out, 2, &n) == HLUA_OK);
  CHECK(n == 2 && out[0].type == HLUA_BOOLEAN && out[0].boolean == 0);
  CHECK(n == 2 && out[1].type == HLUA_STRING && out[1].str && strstr(out[1].str, "not enough memory"));
  CHECK(hlua_call(w, s, "sendraw", NULL, 0, out, 2, &n) == HLUA_ERROR);
  CHECK_CONTAINS(hlua_lasterror(w), "not enough memory");
  /* with no room at all, host-side errors still come back as errors, never a panic */
  CHECK(hlua_usage(w, 0, &h, NULL) == HLUA_OK);
  cap.memory = h;
  CHECK(hlua_policy(w, 0, &cap) == HLUA_OK);
  CHECK(hlua_load(w, "S", "x = 1", 5, NULL) == 0);
  CHECK_CONTAINS(hlua_lasterror(w), "already loaded");
  cap.memory = 0;
  CHECK(hlua_policy(w, 0, &cap) == HLUA_OK);
  CHECK(hlua_call(w, s, "sendraw", NULL, 0, out, 2, &n) == HLUA_OK);
  hlua_world_free(w);
}

/* a copy that fails half way (nesting too deep after many strings) leaves no cap on the destination */
static void test_failed_copy_leaves_no_cap(void) {
  hlua_Script a, b;
  hlua_World *w = world("local s = {} for i = 1, 1000 do s[i] = string.rep('y', 100) .. i end\n"
                        "local d = {} local x = d for i = 1, 150 do x.n = {} x = x.n end\n"
                        "v = {s, d}", &a, &b);
  hlua_Value key, val;
  hlua_Ref t;
  char *big = (char *)malloc(1024 * 1024);
  CHECK(run(w, a, b, 0) == HLUA_ERROR);
  CHECK_CONTAINS(hlua_lasterror(w), "table nesting too deep");
  memset(big, 'z', 1024 * 1024);
  memset(&key, 0, sizeof key);
  memset(&val, 0, sizeof val);
  key.type = HLUA_INTEGER; key.integer = 1;
  val.type = HLUA_STRING; val.str = big; val.len = 1024 * 1024;
  t = hlua_table_new(w);
  CHECK(t != 0);
  CHECK(hlua_table_set(w, t, &key, &val) == HLUA_OK);
  hlua_release(w, t);
  free(big);
  hlua_world_free(w);
}

int main(void) {
  MT_RUN(test_within_twice_the_limit);
  MT_RUN(test_over_twice_the_limit_fails);
  MT_RUN(test_failed_copy_leaves_no_cap);
  MT_RUN(test_cap_refuses_copy);
  MT_RUN(test_host_cap);
  return MT_DONE();
}
