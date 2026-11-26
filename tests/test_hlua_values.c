/* test_hlua_values.c — odd values across the host boundary and between scripts, public header only */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "minitest.h"
#include "hlua.h"

static hlua_World *w;

static hlua_Script load(const char *name, const char *code) {
  hlua_Script s = hlua_load(w, name, code, strlen(code), NULL);
  if (!s) printf("load error: %s\n", hlua_lasterror(w));
  return s;
}
static hlua_Value I(int64_t i) { hlua_Value v; memset(&v, 0, sizeof v); v.type = HLUA_INTEGER; v.integer = i; return v; }
static hlua_Value N(double d) { hlua_Value v; memset(&v, 0, sizeof v); v.type = HLUA_NUMBER; v.number = d; return v; }
static hlua_Value B(const char *s, size_t n) {
  hlua_Value v; memset(&v, 0, sizeof v); v.type = HLUA_STRING; v.str = s; v.len = n; return v;
}
static hlua_Value S(const char *s) { return B(s, strlen(s)); }

/* one call: echo(x) -> x */
static hlua_Value echo1(hlua_Script s, hlua_Value x) {
  hlua_Value out[1]; int32_t n = -1;
  memset(out, 0, sizeof out);
  CHECK(hlua_call(w, s, "echo", &x, 1, out, 1, &n) == HLUA_OK && n == 1);
  return out[0];
}

static void test_floats_round_trip(void) {
  hlua_Script s;
  hlua_Value r;
  w = hlua_world_new();
  s = load("f", "exports.echo = function(...) return ... end");
  r = echo1(s, N(NAN));  CHECK(r.type == HLUA_NUMBER && r.number != r.number);
  r = echo1(s, N(INFINITY));  CHECK(r.type == HLUA_NUMBER && r.number == INFINITY);
  r = echo1(s, N(-INFINITY)); CHECK(r.type == HLUA_NUMBER && r.number == -INFINITY);
  r = echo1(s, N(-0.0));      CHECK(r.type == HLUA_NUMBER && r.number == 0.0 && signbit(r.number));
  r = echo1(s, N(1.5));       CHECK(r.type == HLUA_NUMBER && r.number == 1.5);
  r = echo1(s, N(3.0));       CHECK(r.type == HLUA_NUMBER && r.number == 3.0);   /* stays float */
  r = echo1(s, I(3));         CHECK(r.type == HLUA_INTEGER && r.integer == 3);
  r = echo1(s, I(INT64_MAX)); CHECK(r.type == HLUA_INTEGER && r.integer == INT64_MAX);
  r = echo1(s, I(INT64_MIN)); CHECK(r.type == HLUA_INTEGER && r.integer == INT64_MIN);
  r = echo1(s, N(9223372036854775808.0)); /* 2^63 stays a float */
  CHECK(r.type == HLUA_NUMBER && r.number == 9223372036854775808.0);
  hlua_world_free(w);
}

static void test_script_made_floats(void) {
  hlua_Script s;
  hlua_Value out[8];
  int32_t n = -1;
  w = hlua_world_new();
  s = load("g", "exports.f = function() return 0/0, math.huge, -math.huge, -0.0, 3.0, 3, math.maxinteger, math.mininteger end\n"
                "exports.big = function() return 2^63 end");
  CHECK(hlua_call(w, s, "f", NULL, 0, out, 8, &n) == HLUA_OK && n == 8);
  CHECK(out[0].type == HLUA_NUMBER && out[0].number != out[0].number);
  CHECK(out[1].type == HLUA_NUMBER && out[1].number == INFINITY);
  CHECK(out[2].type == HLUA_NUMBER && out[2].number == -INFINITY);
  CHECK(out[3].type == HLUA_NUMBER && signbit(out[3].number));
  CHECK(out[4].type == HLUA_NUMBER && out[4].number == 3.0);
  CHECK(out[5].type == HLUA_INTEGER && out[5].integer == 3);
  CHECK(out[6].type == HLUA_INTEGER && out[6].integer == INT64_MAX);
  CHECK(out[7].type == HLUA_INTEGER && out[7].integer == INT64_MIN);
  CHECK(hlua_call(w, s, "big", NULL, 0, out, 1, &n) == HLUA_OK);
  CHECK(out[0].type == HLUA_NUMBER && out[0].number == 9223372036854775808.0);
  hlua_world_free(w);
}

static void test_odd_strings(void) {
  static const char odd[] = "a\0b\xff\xfe\xc3\x28z";  /* NUL, invalid UTF-8 */
  const size_t len = sizeof odd - 1;
  hlua_Script a, b, s;
  hlua_Value r;
  int32_t n = -1;
  w = hlua_world_new();
  s = load("s", "exports.echo = function(...) return ... end");
  r = echo1(s, B(odd, len));  /* host -> script -> host */
  CHECK(r.type == HLUA_STRING && r.len == len && memcmp(r.str, odd, len) == 0);
  r = echo1(s, B("", 0));
  CHECK(r.type == HLUA_STRING && r.len == 0);
  a = load("a", "exports.mk = function() return 'a\\0b\\xff\\xfe\\xc3\\x28z' end");
  b = load("b", "exports.run = function()\n"  /* script -> script */
                "  local s = scripts.a.mk()\n"
                "  return #s, s == 'a\\0b\\xff\\xfe\\xc3\\x28z', scripts.a.mk() end");
  CHECK(a && b);
  {
    hlua_Value o3[3];
    CHECK(hlua_call(w, b, "run", NULL, 0, o3, 3, &n) == HLUA_OK && n == 3);
    CHECK(o3[0].type == HLUA_INTEGER && o3[0].integer == (int64_t)len);
    CHECK(o3[1].type == HLUA_BOOLEAN && o3[1].boolean == 1);
    CHECK(o3[2].type == HLUA_STRING && o3[2].len == len && memcmp(o3[2].str, odd, len) == 0);
  }
  /* host string through a script into another script's export */
  b = load("c", "exports.run = function(x) return scripts.s.echo(x) end");
  {
    hlua_Value arg = B(odd, len), o[1];
    CHECK(hlua_call(w, b, "run", &arg, 1, o, 1, &n) == HLUA_OK && n == 1);
    CHECK(o[0].type == HLUA_STRING && o[0].len == len && memcmp(o[0].str, odd, len) == 0);
  }
  hlua_world_free(w);
}

static void test_big_table_to_host(void) {
  hlua_Policy p = {HLUA_LIBS_SAFE, 0, 0, 0};
  const char *code = "exports.mk = function() local t = {} for i = 1, 100000 do t[i] = i end return t end";
  hlua_Script s;
  hlua_Value out[1], v, k;
  int32_t n;
  uint64_t before, after, len = 0;
  w = hlua_world_new();
  s = hlua_load(w, "big", code, strlen(code), &p);
  CHECK(s);
  CHECK(hlua_usage(w, s, NULL, &before) == HLUA_OK);
  CHECK(hlua_call(w, s, "mk", NULL, 0, out, 1, &n) == HLUA_OK && n == 1 && out[0].type == HLUA_TABLE);
  CHECK(hlua_usage(w, s, NULL, &after) == HLUA_OK);
  CHECK(after > before);  /* building the table is the script's cost */
  CHECK(hlua_table_len(w, out[0].ref, &len) == HLUA_OK && len == 100000);
  k = I(100000);
  CHECK(hlua_table_get(w, out[0].ref, &k, &v) == HLUA_OK && v.type == HLUA_INTEGER && v.integer == 100000);
  hlua_release(w, out[0].ref);
  hlua_world_free(w);
}

/* script b pulls a 100k table out of a: the copy is charged to b (the caller) */
static void test_big_table_between_scripts(void) {
  hlua_Policy p = {HLUA_LIBS_SAFE, 0, 0, 0};
  const char *ca = "exports.mk = function() local t = {} for i = 1, 100000 do t[i] = i end return t end";
  const char *cb = "exports.pull = function() return #scripts.a.mk() end";
  hlua_Script a, b;
  hlua_Value out[1];
  int32_t n;
  uint64_t a0, a1, b0, b1;
  w = hlua_world_new();
  a = hlua_load(w, "a", ca, strlen(ca), &p);
  b = hlua_load(w, "b", cb, strlen(cb), &p);
  CHECK(a && b);
  hlua_usage(w, a, NULL, &a0); hlua_usage(w, b, NULL, &b0);
  CHECK(hlua_call(w, b, "pull", NULL, 0, out, 1, &n) == HLUA_OK && n == 1 && out[0].integer == 100000);
  hlua_usage(w, a, NULL, &a1); hlua_usage(w, b, NULL, &b1);
  CHECK(a1 - a0 > 100000);  /* a pays to build the table */
  CHECK(b1 - b0 > 10000);   /* b pays for the copy it asked for */
  hlua_world_free(w);
}

static void test_cycles_and_sharing_host_side(void) {
  hlua_Script s;
  hlua_Value out[1], k, v, v2, v3;
  hlua_Ref t;
  int32_t n;
  w = hlua_world_new();
  s = load("c", "exports.mk = function() local sub = {1, 2}\n"
                "  local t = {p = sub, q = sub}; t.self = t; return t end");
  CHECK(hlua_call(w, s, "mk", NULL, 0, out, 1, &n) == HLUA_OK && out[0].type == HLUA_TABLE);
  t = out[0].ref;
  k = S("self");
  CHECK(hlua_table_get(w, t, &k, &v) == HLUA_OK && v.type == HLUA_TABLE);
  /* the cycle is intact: t.self.self.p exists, and p/q are the same table (an edit through one shows in the other) */
  k = S("self");
  CHECK(hlua_table_get(w, v.ref, &k, &v2) == HLUA_OK && v2.type == HLUA_TABLE);
  k = S("p"); CHECK(hlua_table_get(w, v2.ref, &k, &v3) == HLUA_OK && v3.type == HLUA_TABLE);
  {
    hlua_Value q, key = I(1), nv = I(99), got;
    k = S("q");
    CHECK(hlua_table_get(w, t, &k, &q) == HLUA_OK && q.type == HLUA_TABLE);
    CHECK(hlua_table_set(w, v3.ref, &key, &nv) == HLUA_OK);  /* write via p */
    CHECK(hlua_table_get(w, q.ref, &key, &got) == HLUA_OK && got.type == HLUA_INTEGER && got.integer == 99);
    hlua_release(w, q.ref);
  }
  /* each get is a NEW ref, but both name the same table: length changes show through both */
  CHECK(v.ref != v2.ref);
  {
    hlua_Value key = S("extra"), nv = I(1);
    CHECK(hlua_table_set(w, v.ref, &key, &nv) == HLUA_OK);
    k = S("extra");
    CHECK(hlua_table_get(w, t, &k, &v) == HLUA_OK && v.type == HLUA_INTEGER && v.integer == 1);
  }
  /* walk it: three keys, then end */
  {
    int pairs = 0, rc;
    hlua_Value ck, cv;
    memset(&ck, 0, sizeof ck);
    while ((rc = hlua_table_next(w, t, &ck, &cv)) == 1) {
      pairs++;
      if (cv.type == HLUA_TABLE) hlua_release(w, cv.ref);
    }
    CHECK(rc == 0 && pairs == 4);  /* p, q, self, extra */
  }
  hlua_release(w, v3.ref); hlua_release(w, v2.ref); hlua_release(w, t);
  hlua_world_free(w);
}

static void test_17_results_truncated(void) {
  hlua_Script s;
  hlua_Value out[16];
  int32_t n = -1;
  w = hlua_world_new();
  s = load("m", "exports.many = function() return 1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17 end");
  CHECK(hlua_call(w, s, "many", NULL, 0, out, 16, &n) == HLUA_OK);
  CHECK(n == 16 && out[0].integer == 1 && out[15].integer == 16);
  hlua_world_free(w);
}

static int cb17(void *ud, hlua_World *cw, hlua_Script caller, const hlua_Value *args, int32_t nargs,
                hlua_Value *out, int32_t maxout, int32_t *nout) {
  int i;
  (void)ud; (void)cw; (void)caller; (void)args; (void)nargs;
  for (i = 0; i < maxout; i++) out[i] = I(i);
  *nout = 17;
  return HLUA_OK;
}

static void test_callback_17_results(void) {
  hlua_Script s;
  hlua_Value out[2];
  int32_t n = -1;
  w = hlua_world_new();
  s = load("cb", "exports.run = function() local ok, e = pcall(many); return ok, e end");
  CHECK(hlua_register(w, 0, "many", cb17, NULL) == HLUA_OK);
  CHECK(hlua_call(w, s, "run", NULL, 0, out, 2, &n) == HLUA_OK && n == 2);
  CHECK(out[0].type == HLUA_BOOLEAN && out[0].boolean == 0);
  CHECK(out[1].type == HLUA_STRING);
  CHECK_CONTAINS(out[1].str, "callback returned 17 results");
  hlua_world_free(w);
}

int main(void) {
  MT_RUN(test_floats_round_trip);
  MT_RUN(test_script_made_floats);
  MT_RUN(test_odd_strings);
  MT_RUN(test_big_table_to_host);
  MT_RUN(test_big_table_between_scripts);
  MT_RUN(test_cycles_and_sharing_host_side);
  MT_RUN(test_17_results_truncated);
  MT_RUN(test_callback_17_results);
  return MT_DONE();
}
