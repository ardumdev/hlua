/* test_hlua_worlds.c — two worlds in one process never affect each other (public API only) */
#include <stdio.h>
#include <string.h>
#include "minitest.h"
#include "hlua.h"

static hlua_Value S(const char *s) { hlua_Value v; memset(&v, 0, sizeof v); v.type = HLUA_STRING; v.str = s; v.len = strlen(s); return v; }
static int is_str(const hlua_Value *v, const char *s) {
  return v->type == HLUA_STRING && v->len == strlen(s) && memcmp(v->str, s, v->len) == 0;
}

/* ud is the world's tag: the same callback name answers differently per world */
static int tag(void *ud, hlua_World *w, hlua_Script caller, const hlua_Value *args, int32_t nargs,
               hlua_Value *out, int32_t maxout, int32_t *nout) {
  (void)caller; (void)maxout;
  if (nargs == 1 && args[0].type == HLUA_BOOLEAN && args[0].boolean) { hlua_seterror(w, (const char *)ud); return HLUA_ERROR; }
  out[0] = S((const char *)ud);
  *nout = 1;
  return HLUA_OK;
}

static int nresolved[2];
static int resolver(void *ud, hlua_World *w, const char *name) {
  const char *t = (const char *)ud;
  char code[64];
  nresolved[t[0] == 'B']++;
  if (strcmp(name, "lib") != 0) return HLUA_OK;
  snprintf(code, sizeof code, "exports.who = function() return '%s-lib' end", t);
  return hlua_load(w, name, code, strlen(code), NULL) ? HLUA_OK : HLUA_ERROR;
}

static const char *MAIN = "local n = 0\n"
  "exports.run = function() n = n + 1; return tag() .. ':' .. scripts.lib.who() .. ':' .. n end\n"
  "exports.fail = function() return tag(true) end\n"
  "exports.spin = function() for i = 1, 1e9 do end end";

static hlua_Script setup(hlua_World *w, const char *t) {
  hlua_Policy p = { HLUA_LIBS_SAFE, 0, 100000, 0 };  /* steps_per_frame budget */
  hlua_Script s;
  hlua_world_resolver(w, resolver, (void *)t);
  CHECK(hlua_register(w, 0, "tag", tag, (void *)t) == HLUA_OK);
  s = hlua_load(w, "main", MAIN, strlen(MAIN), &p);
  CHECK(s != 0);
  return s;
}

static int run_is(hlua_World *w, hlua_Script s, const char *want) {
  hlua_Value out[1];
  int32_t n = 0;
  return hlua_call(w, s, "run", NULL, 0, out, 1, &n) == HLUA_OK && n == 1 && is_str(&out[0], want);
}

static void test_two_worlds(void) {
  hlua_World *a = hlua_world_new(), *b = hlua_world_new();
  hlua_Script sa = setup(a, "A"), sb = setup(b, "B");
  hlua_Value out[1], k = S("k"), v;
  hlua_Ref ta, tb;
  int32_t n;
  /* same names, same callback name, own resolver, interleaved calls */
  CHECK(run_is(a, sa, "A:A-lib:1"));
  CHECK(run_is(b, sb, "B:B-lib:1"));
  hlua_world_tick(a);
  CHECK(run_is(a, sa, "A:A-lib:2"));
  hlua_world_tick(b);
  CHECK(run_is(b, sb, "B:B-lib:2"));
  CHECK(nresolved[0] == 1 && nresolved[1] == 1);
  /* a failing callback in A leaves B untouched */
  CHECK(hlua_call(a, sa, "fail", NULL, 0, out, 1, &n) == HLUA_ERROR);
  CHECK_CONTAINS(hlua_lasterror(a), "A");
  CHECK(run_is(b, sb, "B:B-lib:3"));
  /* A spends its frame budget; B still runs; A recovers on its own tick */
  CHECK(hlua_call(a, sa, "spin", NULL, 0, out, 1, &n) == HLUA_ERROR);
  CHECK(run_is(b, sb, "B:B-lib:4"));
  CHECK(!run_is(a, sa, "A:A-lib:3"));
  hlua_world_tick(b);
  CHECK(!run_is(a, sa, "A:A-lib:3"));
  hlua_world_tick(a);
  CHECK(run_is(a, sa, "A:A-lib:3"));
  /* refs are per-world integers: the same number names different tables */
  ta = hlua_table_new(a);
  tb = hlua_table_new(b);
  v = S("in-A");
  CHECK(hlua_table_set(a, ta, &k, &v) == HLUA_OK);
  v = S("in-B");
  CHECK(hlua_table_set(b, tb, &k, &v) == HLUA_OK);
  CHECK(hlua_table_get(a, ta, &k, &v) == HLUA_OK && is_str(&v, "in-A"));
  CHECK(hlua_table_get(b, tb, &k, &v) == HLUA_OK && is_str(&v, "in-B"));
  hlua_release(a, ta);
  /* freeing A leaves B running */
  hlua_world_free(a);
  CHECK(run_is(b, sb, "B:B-lib:5"));
  hlua_world_tick(b);
  CHECK(hlua_table_get(b, tb, &k, &v) == HLUA_OK && is_str(&v, "in-B"));
  hlua_release(b, tb);
  hlua_world_free(b);
}

/* same load/call sequence in both worlds, so the registry indexes of their refs collide */
static hlua_Script refworld(hlua_World *w, const char *secret, hlua_Ref *t, hlua_Ref *f) {
  char code[160];
  hlua_Value k = S("k"), v = S(secret), out[1];
  int32_t n = 0;
  hlua_Script s;
  snprintf(code, sizeof code, "exports.id = function(x) return x end\n"
                              "exports.mk = function() return function() return '%s' end end", secret);
  s = hlua_load(w, "refs", code, strlen(code), NULL);
  CHECK(s != 0);
  *t = hlua_table_new(w);
  CHECK(hlua_table_set(w, *t, &k, &v) == HLUA_OK);
  CHECK(hlua_call(w, s, "mk", NULL, 0, out, 1, &n) == HLUA_OK && n == 1 && out[0].type == HLUA_FUNCTION);
  *f = out[0].ref;
  return s;
}

/* a host callback that hands the script a stored ref (possibly another world's) */
static hlua_Ref given;
static int give(void *ud, hlua_World *w, hlua_Script caller, const hlua_Value *args, int32_t nargs,
                hlua_Value *out, int32_t maxout, int32_t *nout) {
  (void)ud; (void)w; (void)caller; (void)args; (void)nargs; (void)maxout;
  memset(&out[0], 0, sizeof out[0]);
  out[0].type = HLUA_TABLE; out[0].ref = given;
  *nout = 1;
  return HLUA_OK;
}

#define FOREIGN(call, w) do { CHECK((call) != HLUA_OK); CHECK_CONTAINS(hlua_lasterror(w), "hlua: value belongs to another world"); } while (0)

static void test_foreign_refs_refused(void) {
  hlua_World *a = hlua_world_new(), *b = hlua_world_new();
  hlua_Ref ta, fa, tb, fb;
  hlua_Script sa = refworld(a, "A-secret", &ta, &fa);
  hlua_Value bt, bf, k = S("k"), v, out[1];
  int32_t n = 0;
  uint64_t len;
  refworld(b, "B", &tb, &fb);
  memset(&bt, 0, sizeof bt); bt.type = HLUA_TABLE; bt.ref = tb;
  memset(&bf, 0, sizeof bf); bf.type = HLUA_FUNCTION; bf.ref = fb;
  /* B's refs as the target */
  FOREIGN(hlua_callref(a, fb, NULL, 0, out, 1, &n), a);
  CHECK(n == 0);
  FOREIGN(hlua_table_get(a, tb, &k, &v), a);
  FOREIGN(hlua_table_set(a, tb, &k, &k), a);
  v = k;
  CHECK(hlua_table_next(a, tb, &v, out) == -1);
  CHECK_CONTAINS(hlua_lasterror(a), "hlua: value belongs to another world");
  FOREIGN(hlua_table_len(a, tb, &len), a);
  /* B's refs as arguments, keys and values */
  FOREIGN(hlua_call(a, sa, "id", &bt, 1, out, 1, &n), a);
  FOREIGN(hlua_call(a, sa, "id", &bf, 1, out, 1, &n), a);
  FOREIGN(hlua_table_get(a, ta, &bt, &v), a);
  FOREIGN(hlua_table_set(a, ta, &bt, &k), a);
  FOREIGN(hlua_table_set(a, ta, &k, &bf), a);
  v = bt;
  CHECK(hlua_table_next(a, ta, &v, out) == -1);
  CHECK_CONTAINS(hlua_lasterror(a), "hlua: value belongs to another world");
  /* B's table returned from A's callback */
  {
    static const char *GIVE = "exports.peek = function() return give().k end";
    hlua_Script sg = hlua_load(a, "give", GIVE, strlen(GIVE), NULL);
    CHECK(sg != 0);
    CHECK(hlua_register(a, sg, "give", give, NULL) == HLUA_OK);
    given = ta;
    CHECK(hlua_call(a, sg, "peek", NULL, 0, out, 1, &n) == HLUA_OK && n == 1 && is_str(&out[0], "A-secret"));
    given = tb;
    FOREIGN(hlua_call(a, sg, "peek", NULL, 0, out, 1, &n), a);
  }
  /* releasing B's refs in A frees nothing of A's */
  hlua_release(a, tb);
  hlua_release(a, fb);
  CHECK(hlua_table_get(a, ta, &k, &v) == HLUA_OK && is_str(&v, "A-secret"));
  CHECK(hlua_callref(a, fa, NULL, 0, out, 1, &n) == HLUA_OK && n == 1 && is_str(&out[0], "A-secret"));
  /* B's own refs still work in B */
  CHECK(hlua_callref(b, fb, NULL, 0, out, 1, &n) == HLUA_OK && n == 1 && is_str(&out[0], "B"));
  hlua_release(a, ta); hlua_release(a, fa); hlua_release(b, tb); hlua_release(b, fb);
  hlua_world_free(a);
  hlua_world_free(b);
}

int main(void) {
  MT_RUN(test_two_worlds);
  MT_RUN(test_foreign_refs_refused);
  return MT_DONE();
}
