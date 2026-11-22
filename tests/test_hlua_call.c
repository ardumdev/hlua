/* test_hlua_call.c — hlua_call through the public header only */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "minitest.h"
#include "hlua.h"
#include "hlua_int.h"  /* white-box: w->H for forced GCs */
#include "lua.h"

static hlua_World *w;

static hlua_Script load(const char *name, const char *code, const hlua_Policy *p) {
  hlua_Script s = hlua_load(w, name, code, strlen(code), p);
  if (!s) printf("load error: %s\n", hlua_lasterror(w));
  return s;
}

static hlua_Value I(int64_t i) { hlua_Value v; memset(&v, 0, sizeof v); v.type = HLUA_INTEGER; v.integer = i; return v; }
static hlua_Value N(double d) { hlua_Value v; memset(&v, 0, sizeof v); v.type = HLUA_NUMBER; v.number = d; return v; }

static void test_numbers(void) {
  hlua_Script s = load("m", "exports.add = function(a, b) return a + b end\n"
                            "exports.mt = function(x) return math.type(x) end", NULL);
  hlua_Value a[2], out[1];
  int32_t n = -1;
  a[0] = I(2); a[1] = I(40);
  CHECK(hlua_call(w, s, "add", a, 2, out, 1, &n) == HLUA_OK);
  CHECK(n == 1 && out[0].type == HLUA_INTEGER && out[0].integer == 42);
  a[0] = N(1.5); a[1] = N(2.0);
  CHECK(hlua_call(w, s, "add", a, 2, out, 1, &n) == HLUA_OK);
  CHECK(n == 1 && out[0].type == HLUA_NUMBER && out[0].number == 3.5);
  a[0] = N(3.0);
  CHECK(hlua_call(w, s, "mt", a, 1, out, 1, &n) == HLUA_OK);
  CHECK(out[0].type == HLUA_STRING && out[0].len == 5 && memcmp(out[0].str, "float", 5) == 0);
  a[0] = I(3);
  CHECK(hlua_call(w, s, "mt", a, 1, out, 1, &n) == HLUA_OK);
  CHECK(out[0].type == HLUA_STRING && out[0].len == 7 && memcmp(out[0].str, "integer", 7) == 0);
}

static void test_strings_bools_nil(void) {
  hlua_Script s = load("s", "exports.echo = function(...) return ... end\n"
                            "exports.info = function(s, b, n) return #s, b == true, n == nil, select('#', s, b, n) end", NULL);
  hlua_Value a[3], out[4];
  int32_t n;
  memset(a, 0, sizeof a);
  a[0].type = HLUA_STRING; a[0].str = "a\0b"; a[0].len = 3;
  a[1].type = HLUA_BOOLEAN; a[1].boolean = 7;
  a[2].type = HLUA_NIL;
  CHECK(hlua_call(w, s, "echo", a, 3, out, 4, &n) == HLUA_OK);
  CHECK(n == 3);
  CHECK(out[0].type == HLUA_STRING && out[0].len == 3 && memcmp(out[0].str, "a\0b", 3) == 0);
  CHECK(out[1].type == HLUA_BOOLEAN && out[1].boolean == 1);
  CHECK(out[2].type == HLUA_NIL);
  CHECK(hlua_call(w, s, "info", a, 3, out, 4, &n) == HLUA_OK);
  CHECK(n == 4 && out[0].integer == 3 && out[1].boolean == 1 && out[2].boolean == 1 && out[3].integer == 3);
  a[1].boolean = 0;
  CHECK(hlua_call(w, s, "echo", a + 1, 1, out, 1, &n) == HLUA_OK);
  CHECK(out[0].type == HLUA_BOOLEAN && out[0].boolean == 0);
}

static void test_multiple_results(void) {
  hlua_Script s = load("r", "exports.three = function() return 1, 2, 3 end", NULL);
  hlua_Value out[3];
  int32_t n = -1;
  CHECK(hlua_call(w, s, "three", NULL, 0, out, 3, &n) == HLUA_OK);
  CHECK(n == 3 && out[0].integer == 1 && out[1].integer == 2 && out[2].integer == 3);
  CHECK(hlua_call(w, s, "three", NULL, 0, out, 2, &n) == HLUA_OK);
  CHECK(n == 2 && out[1].integer == 2);
  CHECK(hlua_call(w, s, "three", NULL, 0, NULL, 0, &n) == HLUA_OK);
  CHECK(n == 0);
  CHECK(hlua_call(w, s, "three", NULL, 0, NULL, 0, NULL) == HLUA_OK);
}

static void test_errors(void) {
  hlua_Script s = load("e", "exports.x = 5\nexports.boom = function() error('boom') end", NULL);
  int32_t n = -1;
  CHECK(hlua_call(w, s, "nope", NULL, 0, NULL, 0, &n) == HLUA_ERROR);
  CHECK_CONTAINS(hlua_lasterror(w), "no export 'nope'");
  CHECK(n == 0);
  CHECK(hlua_call(w, s, "x", NULL, 0, NULL, 0, NULL) == HLUA_ERROR);
  CHECK_CONTAINS(hlua_lasterror(w), "export 'x' is not a function");
  CHECK(hlua_call(w, s, "boom", NULL, 0, NULL, 0, NULL) == HLUA_ERROR);
  CHECK_CONTAINS(hlua_lasterror(w), "e:2: boom");
  CHECK(hlua_call(w, 999, "boom", NULL, 0, NULL, 0, NULL) == HLUA_ERROR);
  CHECK_CONTAINS(hlua_lasterror(w), "unknown script");
}

static void test_budget(void) {
  hlua_Policy p = {HLUA_LIBS_SAFE, 0, 100000, 0};
  hlua_Script s = load("b", "exports.loop = function() while true do end end\n"
                            "exports.cheap = function() return 1 end", &p);
  hlua_Value out[1];
  int32_t n;
  CHECK(hlua_call(w, s, "loop", NULL, 0, NULL, 0, NULL) == HLUA_ERROR);
  CHECK_CONTAINS(hlua_lasterror(w), "step budget exhausted");
  hlua_seterror(w, "");
  CHECK(hlua_call(w, s, "cheap", NULL, 0, out, 1, &n) == HLUA_ERROR);
  CHECK_CONTAINS(hlua_lasterror(w), "step budget exhausted");
  hlua_world_tick(w);
  CHECK(hlua_call(w, s, "cheap", NULL, 0, out, 1, &n) == HLUA_OK);
  CHECK(n == 1 && out[0].integer == 1);
}

static void test_string_lifetime(void) {
  hlua_Script s = load("l", "exports.big = function() return string.rep('ab', 100) end", NULL);
  hlua_Value out[1];
  int32_t n;
  uint64_t mem;
  int i;
  CHECK(hlua_call(w, s, "big", NULL, 0, out, 1, &n) == HLUA_OK);
  CHECK(hlua_usage(w, s, &mem, NULL) == HLUA_OK);
  lua_gc(w->H, LUA_GCCOLLECT);
  for (i = 0; i < 64; i++) {  /* reuse any freed block of the same size */
    lua_pushfstring(w->H, "%s%d", "zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz", 100 + i);
    lua_pop(w->H, 1);
  }
  CHECK(out[0].type == HLUA_STRING && out[0].len == 200 && memcmp(out[0].str, "abab", 4) == 0 &&
        out[0].str[199] == 'b');
}

/* a call at the same level drops the anchor of the call before the previous one (the previous is kept during the call) */
static void test_anchor_replaced(void) {
  hlua_Script s = load("l2", "exports.big = function() return string.rep('x', 1 << 20) end\n"
                             "exports.small = function() return 'y' end", NULL);
  hlua_Value out[1];
  int32_t n;
  int before, after;
  CHECK(hlua_call(w, s, "big", NULL, 0, out, 1, &n) == HLUA_OK);
  CHECK(out[0].len == 1 << 20);
  lua_gc(w->H, LUA_GCCOLLECT);
  before = lua_gc(w->H, LUA_GCCOUNT);
  CHECK(hlua_call(w, s, "small", NULL, 0, out, 1, &n) == HLUA_OK);
  CHECK(hlua_call(w, s, "small", NULL, 0, out, 1, &n) == HLUA_OK);
  lua_gc(w->H, LUA_GCCOLLECT);
  after = lua_gc(w->H, LUA_GCCOUNT);
  CHECK(before - after >= 1000);  /* KB: the 1 MB string was freed */
  CHECK(out[0].len == 1 && out[0].str[0] == 'y');
}

/* resolver loads a script and runs its init: each init recurses with pcall, then pulls the next */
static int chain_reached;
static int chain_resolver(void *ud, hlua_World *rw, const char *name) {
  char src[512];
  int k = atoi(name + 1);
  hlua_Script cs;
  (void)ud;
  snprintf(src, sizeof src,
    "exports.init = function()\n"
    "  local function deep(k) if k == 0 then local _ = scripts['c%d'] return end\n"
    "    local ok, e = pcall(deep, k - 1) if not ok then error(e, 0) end end\n"
    "  deep(10)\n"
    "end\n", k + 1);
  cs = hlua_load(rw, name, src, strlen(src), NULL);
  if (!cs) return HLUA_ERROR;
  chain_reached = k;
  return hlua_call(rw, cs, "init", NULL, 0, NULL, 0, NULL);
}

static void test_call_chain_depth(void) {
  hlua_Script s;
  hlua_world_resolver(w, chain_resolver, NULL);
  s = load("c0", "exports.init = function() local _ = scripts.c1 end", NULL);
  CHECK(hlua_call(w, s, "init", NULL, 0, NULL, 0, NULL) == HLUA_ERROR);
  /* either limit is a clean Lua error; without the shared budget this crashed the process */
  CHECK(strstr(hlua_lasterror(w), "depth exceeded") || strstr(hlua_lasterror(w), "C stack overflow") ||
        strstr(hlua_lasterror(w), "load nesting too deep") || strstr(hlua_lasterror(w), "could not load script"));  /* a Lua C-stack overflow gives only the generic text */
  CHECK(chain_reached > 1 && chain_reached < 64);
  hlua_world_resolver(w, NULL, NULL);
}

int main(void) {
  w = hlua_world_new();
  MT_RUN(test_numbers);
  MT_RUN(test_strings_bools_nil);
  MT_RUN(test_multiple_results);
  MT_RUN(test_errors);
  MT_RUN(test_budget);
  MT_RUN(test_string_lifetime);
  MT_RUN(test_anchor_replaced);
  MT_RUN(test_call_chain_depth);
  hlua_world_free(w);
  return MT_DONE();
}
