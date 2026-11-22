/* test_hlua_refs.c — tables, function refs and hlua_callref through the public header only */
#include <stdio.h>
#include <string.h>
#include "minitest.h"
#include "hlua.h"
#include "hlua_int.h"  /* white-box: w->H to force aggressive GC */
#include "lua.h"
#include "lauxlib.h"

static hlua_World *w;

static hlua_Script load(const char *name, const char *code, const hlua_Policy *p) {
  hlua_Script s = hlua_load(w, name, code, strlen(code), p);
  if (!s) printf("load error: %s\n", hlua_lasterror(w));
  return s;
}

static hlua_Value I(int64_t i) { hlua_Value v; memset(&v, 0, sizeof v); v.type = HLUA_INTEGER; v.integer = i; return v; }
static hlua_Value S(const char *s) { hlua_Value v; memset(&v, 0, sizeof v); v.type = HLUA_STRING; v.str = s; v.len = strlen(s); return v; }
static hlua_Value R(int type, hlua_Ref r) { hlua_Value v; memset(&v, 0, sizeof v); v.type = type; v.ref = r; return v; }
static int is_str(const hlua_Value *v, const char *s) {
  return v->type == HLUA_STRING && v->len == strlen(s) && memcmp(v->str, s, v->len) == 0;
}

static void test_host_table_to_script(void) {
  hlua_Script s = load("t", "exports.bump = function(item) return item.stats.atk + 1, item.name end", NULL);
  hlua_Ref item = hlua_table_new(w), stats = hlua_table_new(w);
  hlua_Value k, v, out[2];
  int32_t n = -1;
  CHECK(item && stats && item != stats);
  k = S("atk"); v = I(5);
  CHECK(hlua_table_set(w, stats, &k, &v) == HLUA_OK);
  k = S("name"); v = S("sword");
  CHECK(hlua_table_set(w, item, &k, &v) == HLUA_OK);
  k = S("stats"); v = R(HLUA_TABLE, stats);
  CHECK(hlua_table_set(w, item, &k, &v) == HLUA_OK);
  v = R(HLUA_TABLE, item);
  CHECK(hlua_call(w, s, "bump", &v, 1, out, 2, &n) == HLUA_OK);
  CHECK(n == 2 && out[0].type == HLUA_INTEGER && out[0].integer == 6 && is_str(&out[1], "sword"));
  hlua_release(w, stats);
  hlua_release(w, item);
}

static void test_script_table_to_host(void) {
  hlua_Script s = load("r", "exports.mk = function() return {name='axe', list={10,20,30}, nested={a=1}} end", NULL);
  hlua_Value out[1], k, v, list, key, val;
  int32_t n;
  hlua_Ref root, lr;
  int count = 0, sum = 0;
  CHECK(hlua_call(w, s, "mk", NULL, 0, out, 1, &n) == HLUA_OK);
  CHECK(n == 1 && out[0].type == HLUA_TABLE && out[0].ref != 0);
  root = out[0].ref;
  k = S("name");
  CHECK(hlua_table_get(w, root, &k, &v) == HLUA_OK && is_str(&v, "axe"));
  k = S("missing");
  CHECK(hlua_table_get(w, root, &k, &v) == HLUA_OK && v.type == HLUA_NIL);
  k = S("list");
  CHECK(hlua_table_get(w, root, &k, &list) == HLUA_OK && list.type == HLUA_TABLE);
  lr = list.ref;
  memset(&key, 0, sizeof key);
  while (count < 10 && hlua_table_next(w, lr, &key, &val) == 1) {
    count++;
    CHECK(key.type == HLUA_INTEGER && val.type == HLUA_INTEGER && val.integer == key.integer * 10);
    sum += (int)val.integer;
  }
  CHECK(count == 3 && sum == 60);
  count = 0;  /* root: 3 pairs, two of them tables whose refs we must release */
  memset(&key, 0, sizeof key);
  while (count < 10 && hlua_table_next(w, root, &key, &val) == 1) {
    count++;
    if (val.type == HLUA_TABLE) hlua_release(w, val.ref);
  }
  CHECK(count == 3);
  hlua_release(w, lr);
  hlua_release(w, root);
}

static void test_event_callref(void) {
  hlua_Policy p = {HLUA_LIBS_SAFE, 0, 100000, 0};
  hlua_Script s = load("ev", "exports.make = function() return function(n) local s = 0 for i = 1, n do s = s + i end return s end end\n"
                             "exports.register = function(fn) return fn end", &p);
  hlua_Value out[1], a[1];
  int32_t n;
  hlua_Ref f0, f1;
  CHECK(hlua_call(w, s, "make", NULL, 0, out, 1, &n) == HLUA_OK && out[0].type == HLUA_FUNCTION);
  f0 = out[0].ref;
  a[0] = R(HLUA_FUNCTION, f0);
  CHECK(hlua_call(w, s, "register", a, 1, out, 1, &n) == HLUA_OK && out[0].type == HLUA_FUNCTION);
  f1 = out[0].ref;
  a[0] = I(10);
  CHECK(hlua_callref(w, f1, a, 1, out, 1, &n) == HLUA_OK);
  CHECK(n == 1 && out[0].type == HLUA_INTEGER && out[0].integer == 55);
  a[0] = I(1000000000);  /* metered in the owner script */
  CHECK(hlua_callref(w, f1, a, 1, out, 1, &n) == HLUA_ERROR);
  CHECK_CONTAINS(hlua_lasterror(w), "step budget exhausted");
  CHECK(n == 0);
  hlua_release(w, f0);
  hlua_release(w, f1);
  hlua_world_tick(w);
}

static void test_function_ref_roundtrip(void) {
  hlua_Script s = load("rt", "local saved\n"
                             "exports.make = function() saved = function() end return saved end\n"
                             "exports.same = function(f) return rawequal(f, saved) end", NULL);
  hlua_Value out[1], a[1];
  int32_t n;
  hlua_Ref f;
  CHECK(hlua_call(w, s, "make", NULL, 0, out, 1, &n) == HLUA_OK && out[0].type == HLUA_FUNCTION);
  f = out[0].ref;
  a[0] = R(HLUA_FUNCTION, f);
  CHECK(hlua_call(w, s, "same", a, 1, out, 1, &n) == HLUA_OK);
  CHECK(n == 1 && out[0].type == HLUA_BOOLEAN && out[0].boolean == 1);
  hlua_release(w, f);
}

static void test_ref_errors(void) {
  hlua_Script s = load("er", "exports.fn = function() return function() end end\n"
                             "exports.tb = function() return {} end", NULL);
  hlua_Value out[1], k = S("x"), v;
  int32_t n = -1;
  hlua_Ref f, t;
  CHECK(hlua_call(w, s, "fn", NULL, 0, out, 1, &n) == HLUA_OK);
  f = out[0].ref;
  CHECK(hlua_call(w, s, "tb", NULL, 0, out, 1, &n) == HLUA_OK);
  t = out[0].ref;
  CHECK(hlua_table_get(w, f, &k, &v) == HLUA_ERROR);
  CHECK_CONTAINS(hlua_lasterror(w), "not a table");
  CHECK(hlua_callref(w, t, NULL, 0, NULL, 0, &n) == HLUA_ERROR);
  CHECK_CONTAINS(hlua_lasterror(w), "not a function");
  CHECK(hlua_callref(w, 0, NULL, 0, NULL, 0, &n) == HLUA_ERROR);
  hlua_release(w, 0);  /* no-op */
  hlua_release(w, f);
  hlua_release(w, t);
}

static lua_Alloc inner_f;
static void *inner_ud;
static void *poison_alloc(void *ud, void *p, size_t o, size_t n) {  /* freed blocks are overwritten, so a stale read shows */
  (void)ud;
  if (p && n == 0) memset(p, 0xDD, o);
  return inner_f(inner_ud, p, o, n);
}

/* strings from table_next live only in the previous anchors; forwarding them must not read freed memory */
static void test_forward_next_strings_under_gc(void) {
  hlua_Script s = load("gc", "exports.mk = function() return {[('K'):rep(60)] = ('V'):rep(80)} end\n"
                             "exports.handler = function() return function(k, ...) return k == ('K'):rep(60) and select(-1, ...) == ('V'):rep(80) end end", NULL);
  hlua_Value out[1], key, val, a[42];
  int32_t n;
  hlua_Ref root, fn;
  int i;
  CHECK(hlua_call(w, s, "handler", NULL, 0, out, 1, &n) == HLUA_OK);
  fn = out[0].ref;
  inner_f = lua_getallocf(w->H, &inner_ud);
  lua_setallocf(w->H, poison_alloc, NULL);
  lua_gc(w->H, LUA_GCINC);
  lua_gc(w->H, LUA_GCPARAM, LUA_GCPPAUSE, 0);
  lua_gc(w->H, LUA_GCPARAM, LUA_GCPSTEPSIZE, 0);
  lua_gc(w->H, LUA_GCPARAM, LUA_GCPSTEPMUL, 1000);
  for (i = 0; i < 200; i++) {
    CHECK(hlua_call(w, s, "mk", NULL, 0, out, 1, &n) == HLUA_OK);
    root = out[0].ref;
    memset(&key, 0, sizeof key);
    CHECK(hlua_table_next(w, root, &key, &val) == 1);
    hlua_release(w, root);  /* now the anchors are the only owner of key and val */
    a[0] = key;  /* filler args allocate between the key and the value */
    for (n = 1; n < 41; n++) a[n] = S("filler filler filler filler filler filler filler filler");
    a[41] = val;
    CHECK(hlua_callref(w, fn, a, 42, out, 1, &n) == HLUA_OK);
    CHECK(n == 1 && out[0].type == HLUA_BOOLEAN && out[0].boolean == 1);
  }
  lua_setallocf(w->H, inner_f, inner_ud);
  hlua_release(w, fn);
}

static int registry_size(void) {
  lua_State *H = w->H;
  int n = 0;
  lua_pushnil(H);
  while (lua_next(H, LUA_REGISTRYINDEX)) { n++; lua_pop(H, 1); }
  return n;
}

/* a failed call must release refs already written to out[] */
static void test_partial_results_release_refs(void) {
  hlua_Script s = load("pr", "exports.mk = function() return {}, coroutine.create(print) end", NULL);
  hlua_Value out[2];
  int32_t n;
  int i, before = 0;
  for (i = 0; i < 20; i++) {
    CHECK(hlua_call(w, s, "mk", NULL, 0, out, 2, &n) == HLUA_ERROR);
    if (i == 4) before = registry_size();
  }
  CHECK_CONTAINS(hlua_lasterror(w), "cannot pass");
  CHECK(registry_size() == before);
}

/* an unconvertible value must leave the caller's key untouched and leak no ref */
static void test_table_next_unconvertible_value(void) {
  hlua_Value key, val;
  hlua_Ref t, inner = hlua_table_new(w);
  int before;
  lua_State *H = w->H;
  lua_newtable(H);  /* white-box: the bridge never lets a thread into H, so plant one */
  lua_pushinteger(H, 1);
  lua_newthread(H);
  lua_rawset(H, -3);
  t = (hlua_Ref)luaL_ref(H, LUA_REGISTRYINDEX);
  memset(&key, 0, sizeof key);
  before = registry_size();
  CHECK(hlua_table_next(w, t, &key, &val) == -1);
  CHECK_CONTAINS(hlua_lasterror(w), "cannot pass");
  CHECK(key.type == HLUA_NIL);
  CHECK(registry_size() == before);
  hlua_release(w, t);
  hlua_release(w, inner);
}

static void test_table_len(void) {
  hlua_Script s = load("len", "exports.mk = function() return {1, 2, 3} end", NULL);
  hlua_Value out[1];
  int32_t n;
  uint64_t len = 99;
  hlua_Ref t = hlua_table_new(w);
  CHECK(hlua_table_len(w, t, &len) == HLUA_OK && len == 0);
  CHECK(hlua_call(w, s, "mk", NULL, 0, out, 1, &n) == HLUA_OK && out[0].type == HLUA_TABLE);
  CHECK(hlua_table_len(w, out[0].ref, &len) == HLUA_OK && len == 3);
  hlua_release(w, out[0].ref);
  hlua_release(w, t);
  CHECK(hlua_table_len(w, 0, &len) == HLUA_ERROR);
  CHECK_CONTAINS(hlua_lasterror(w), "not a table");
}

int main(void) {
  w = hlua_world_new();
  MT_RUN(test_host_table_to_script);
  MT_RUN(test_script_table_to_host);
  MT_RUN(test_event_callref);
  MT_RUN(test_function_ref_roundtrip);
  MT_RUN(test_ref_errors);
  MT_RUN(test_forward_next_strings_under_gc);
  MT_RUN(test_partial_results_release_refs);
  MT_RUN(test_table_next_unconvertible_value);
  MT_RUN(test_table_len);
  hlua_world_free(w);
  return MT_DONE();
}
