#include "hlua.h"
#include "minitest.h"
#include "lua.h"
#include "hlua_int.h"  /* white-box: w->H, the host state, to measure leaks */

static hlua_Policy pol(uint32_t libs, uint64_t mem) {
  hlua_Policy p = {libs, mem, 0, 0};
  return p;
}

static void test_load_ok(void) {
  hlua_World *w = hlua_world_new();
  hlua_Script s = hlua_load(w, "a", "x = 40 + 2", 10, NULL);
  CHECK(s != 0);
  lua_State *L = hlua_state(w, s);
  CHECK(L != NULL);
  if (L) {
    lua_getglobal(L, "x"); CHECK(lua_tointeger(L, -1) == 42);
    lua_getglobal(L, "exports"); CHECK(lua_istable(L, -1));
    lua_pop(L, 2);
  }
  hlua_world_free(w);
}

static void test_errors(void) {
  hlua_World *w = hlua_world_new();
  const char *bin = "\x1bLua";
  CHECK(hlua_load(w, "syn", "x = = 1", 7, NULL) == 0);
  CHECK_CONTAINS(hlua_lasterror(w), "syn:1:");
  CHECK(hlua_load(w, "rt", "error('boom')", 13, NULL) == 0);
  CHECK_CONTAINS(hlua_lasterror(w), "rt:1:");
  CHECK_CONTAINS(hlua_lasterror(w), "boom");
  CHECK(hlua_load(w, "bin", bin, strlen(bin), NULL) == 0);
  CHECK_CONTAINS(hlua_lasterror(w), "binary");
  CHECK(hlua_load(w, "d", "", 0, NULL) != 0);
  CHECK(hlua_load(w, "d", "", 0, NULL) == 0);
  CHECK_CONTAINS(hlua_lasterror(w), "already loaded");
  CHECK(hlua_load(w, "", "", 0, NULL) == 0);
  CHECK(hlua_load(w, NULL, "", 0, NULL) == 0);
  hlua_world_free(w);
}

static void test_memory(void) {
  hlua_World *w = hlua_world_new();
  hlua_Policy p = pol(HLUA_LIBS_SAFE, 1000000);
  const char *big = "local t = {} for i = 1, 1e7 do t[i] = i end";
  const char *rep = "ok = pcall(string.rep, 'x', 1e8)";
  uint64_t mem = 0;
  CHECK(hlua_load(w, "big", big, strlen(big), &p) == 0);
  CHECK_CONTAINS(hlua_lasterror(w), "not enough memory");
  hlua_Script s = hlua_load(w, "rep", rep, strlen(rep), &p);
  CHECK(s != 0);
  lua_State *L = hlua_state(w, s);
  if (L) { lua_getglobal(L, "ok"); CHECK(lua_isboolean(L, -1) && !lua_toboolean(L, -1)); lua_pop(L, 1); }
  CHECK(hlua_usage(w, s, &mem, NULL) == HLUA_OK);
  CHECK(mem > 0 && mem <= 1000000);
  p.memory = 100;
  CHECK(hlua_load(w, "tiny", "", 0, &p) == 0);
  hlua_world_free(w);
}

static void test_policy_raise(void) {
  hlua_World *w = hlua_world_new();
  hlua_Policy p = pol(HLUA_LIBS_SAFE, 200000);
  hlua_Script s = hlua_load(w, "a", "", 0, &p);
  CHECK(s != 0);
  lua_State *L = hlua_state(w, s);
  CHECK(mt_dostring(L, "s = string.rep('x', 1e6)") != LUA_OK);
  lua_settop(L, 0);
  p.memory = 10000000;
  CHECK(hlua_policy(w, s, &p) == HLUA_OK);
  CHECK(mt_dostring(L, "s = string.rep('x', 1e6)") == LUA_OK);
  hlua_world_free(w);
}

static int isnil(lua_State *L, const char *g) {
  int r = lua_getglobal(L, g) == LUA_TNIL;
  lua_pop(L, 1);
  return r;
}

static void test_libs(void) {
  hlua_World *w = hlua_world_new();
  hlua_Policy all = pol(HLUA_LIBS_ALL, 0);
  lua_State *S = hlua_state(w, hlua_load(w, "safe", "", 0, NULL));
  lua_State *A = hlua_state(w, hlua_load(w, "all", "", 0, &all));
  CHECK(S && A);
  if (S && A) {
    CHECK(isnil(S, "io")); CHECK(isnil(S, "debug"));
    CHECK(isnil(S, "package")); CHECK(isnil(S, "require"));
    CHECK(!isnil(S, "string"));
    CHECK(!isnil(A, "io")); CHECK(!isnil(A, "debug"));
    CHECK(!isnil(A, "package")); CHECK(!isnil(A, "require"));
  }
  hlua_world_free(w);
}

static void test_unload(void) {
  hlua_World *w = hlua_world_new();
  hlua_Script s = hlua_load(w, "a", "", 0, NULL);
  hlua_load(w, "b", "y = {}", 6, NULL);
  CHECK(hlua_unload(w, s) == HLUA_OK);
  CHECK(hlua_state(w, s) == NULL);
  CHECK(hlua_unload(w, s) == HLUA_ERROR);
  CHECK(hlua_load(w, "a", "", 0, NULL) > s);  /* ids never reused, name free again */
  hlua_world_free(w);  /* with scripts still loaded */
  CHECK(hlua_load(NULL, "a", "", 0, NULL) == 0);
  CHECK(hlua_state(NULL, 1) == NULL);
}

/* Every limit must end in success or a clean 0 + lasterror, never a panic/abort. */
static void test_memory_sweep(void) {
  hlua_World *w = hlua_world_new();
  char name[256];
  const char *code = "x = 1";
  uint64_t lim;
  int ok = 0, fail = 0;
  memset(name, 'n', sizeof name - 1);
  name[sizeof name - 1] = '\0';  /* long name: chunkname alloc is a wide target */
  for (lim = 1024; lim <= 65536; lim += 8) {
    hlua_Policy p = pol(HLUA_LIBS_SAFE, lim);
    hlua_Script s = hlua_load(w, name, code, strlen(code), &p);
    if (s) { ok++; hlua_unload(w, s); }
    else { fail++; CHECK(hlua_lasterror(w)[0] != '\0'); }
  }
  CHECK(ok > 0 && fail > 0);  /* the sweep crosses the threshold */
  hlua_world_free(w);
}


/* hlua_script: id of a loaded script by name, 0 otherwise; never resolves */
static void test_script_lookup(void) {
  hlua_World *w = hlua_world_new();
  hlua_Script a = hlua_load(w, "a", "", 0, NULL), a2;
  CHECK(a != 0);
  CHECK(hlua_script(w, "a") == a);
  CHECK(hlua_script(w, "zz") == 0);
  CHECK(hlua_script(w, NULL) == 0);
  CHECK(hlua_script(NULL, "a") == 0);
  CHECK(hlua_unload(w, a) == HLUA_OK);
  CHECK(hlua_script(w, "a") == 0);
  a2 = hlua_load(w, "a", "", 0, NULL);
  CHECK(a2 != 0 && a2 != a);
  CHECK(hlua_script(w, "a") == a2);
  hlua_world_free(w);
}

static hlua_Script seen_loading = 99, seen_loaded = 0;
static int resolves = 0;

static int c_probe(void *ud, hlua_World *w, hlua_Script caller, const hlua_Value *args, int32_t nargs,
                   hlua_Value *out, int32_t maxout, int32_t *nout) {
  (void)ud; (void)caller; (void)args; (void)nargs; (void)out; (void)maxout;
  seen_loading = hlua_script(w, "b");  /* b's chunk is running */
  *nout = 0;
  return HLUA_OK;
}

static int resolve_b(void *ud, hlua_World *w, const char *name) {
  hlua_Script s;
  (void)ud;
  resolves++;
  if (strcmp(name, "b") != 0) return HLUA_ERROR;
  CHECK(hlua_script(w, "b") == 0);
  s = hlua_load(w, "b", "probe() exports.v = 1", 21, NULL);
  seen_loaded = hlua_script(w, "b");
  CHECK(s != 0 && seen_loaded == s);
  return s ? HLUA_OK : HLUA_ERROR;
}

static void test_script_in_resolver(void) {
  hlua_World *w = hlua_world_new();
  hlua_world_resolver(w, resolve_b, NULL);
  CHECK(hlua_register(w, 0, "probe", c_probe, NULL) == HLUA_OK);
  CHECK(hlua_script(w, "b") == 0);
  CHECK(resolves == 0);  /* lookup never asks the resolver */
  CHECK(hlua_load(w, "a", "assert(scripts.b.v == 1)", 24, NULL) != 0);
  CHECK(resolves == 1);
  CHECK(seen_loading == 0);  /* still loading: not callable yet */
  CHECK(seen_loaded != 0 && hlua_script(w, "b") == seen_loaded);
  hlua_world_free(w);
}

static int resolve_any(void *ud, hlua_World *w, const char *name) {
  (void)ud;
  return hlua_load(w, name, "", 0, NULL) ? HLUA_OK : HLUA_ERROR;
}

/* "host" is the source of host-fired events: no script may take the name, also not through the resolver */
static void test_host_name_reserved(void) {
  hlua_World *w = hlua_world_new();
  const char *c = "assert(not pcall(function() return scripts.host.x end))";
  CHECK(hlua_load(w, "host", "", 0, NULL) == 0);
  CHECK_STR(hlua_lasterror(w), "script name 'host' is reserved");
  CHECK(hlua_script(w, "host") == 0);
  CHECK(hlua_load(w, "hosts", "", 0, NULL) != 0);
  hlua_world_resolver(w, resolve_any, NULL);
  CHECK(hlua_load(w, "a", c, strlen(c), NULL) != 0);
  CHECK(hlua_script(w, "host") == 0);
  hlua_world_free(w);
}

static int resolve_fail(void *ud, hlua_World *w, const char *name) {
  (void)ud; (void)name;
  hlua_seterror(w, "no such script");
  return HLUA_ERROR;
}

static int resolve_bad_code(void *ud, hlua_World *w, const char *name) {
  const char *c = "error('bad dep')";
  (void)ud;
  return hlua_load(w, name, c, strlen(c), NULL) ? HLUA_OK : HLUA_ERROR;
}

static long hbytes(hlua_World *w) {
  lua_gc(w->H, LUA_GCCOLLECT);
  return lua_gc(w->H, LUA_GCCOUNT) * 1024L + lua_gc(w->H, LUA_GCCOUNTB);
}

/* A failed load frees its half-built state at once: looping every failure kind must not grow the host state or the ref table. */
static void test_failed_loads_do_not_leak(void) {
  hlua_World *w = hlua_world_new();
  hlua_Policy mem = pol(HLUA_LIBS_SAFE, 1000000), steps = pol(HLUA_LIBS_SAFE, 0), noimp = pol(HLUA_LIBS_SAFE, 0);
  const char *big = "local t = {} for i = 1, 1e7 do t[i] = i end";  /* wants ~160 MB: far over the 1 MB limit, so it trips fast */
  const char *spin = "while true do end";  /* only the 10000-step budget stops it */
  const char *tr = "x = scripts.sec.k";  /* export 'k' is trusted-only */
  const char *sec = "exports.k = 1 trustedonly.k = true";
  const char *imp = "x = scripts.dep";
  const char *dup = "";
  long before, after;
  uint64_t live;
  int i;
  steps.steps_per_call = 10000;
  noimp.libs |= HLUA_NOIMPORT;
  CHECK(hlua_load(w, "dup", dup, 0, NULL) != 0);
  CHECK(hlua_load(w, "sec", sec, strlen(sec), NULL) != 0);
  for (i = 0; i < 20; i++) hlua_load(w, "warm", "x = = 1", 7, NULL);  /* warm-up: first failures may size buffers once */
  live = hlua_liverefs(w);
  before = hbytes(w);
  for (i = 0; i < 500; i++) {  /* 500 rounds: a 1 KB leak per load shows as 500 KB, and the loop still runs well under a second */
    char n[32];
    snprintf(n, sizeof n, "f%d", i);
    CHECK(hlua_load(w, n, "x = = 1", 7, NULL) == 0);
    CHECK(hlua_load(w, n, "error('boom')", 13, NULL) == 0);
    CHECK(hlua_load(w, n, big, strlen(big), &mem) == 0);
    CHECK(hlua_load(w, n, spin, strlen(spin), &steps) == 0);
    CHECK(hlua_load(w, "dup", dup, 0, NULL) == 0);
    CHECK(hlua_load(w, n, imp, strlen(imp), &noimp) == 0);
    CHECK(hlua_load(w, n, tr, strlen(tr), NULL) == 0);
    hlua_world_resolver(w, resolve_fail, NULL);
    CHECK(hlua_load(w, n, imp, strlen(imp), NULL) == 0);
    hlua_world_resolver(w, resolve_bad_code, NULL);
    CHECK(hlua_load(w, n, imp, strlen(imp), NULL) == 0);
    hlua_world_resolver(w, NULL, NULL);
  }
  after = hbytes(w);
  CHECK(after <= before);  /* measured delta is 0 bytes (Lua's own accounting is deterministic): any leaked object fails */
  CHECK(hlua_liverefs(w) == live);  /* a failed load must not leave a ref behind */
  hlua_world_free(w);
}

int main(void) {
  MT_RUN(test_load_ok);
  MT_RUN(test_errors);
  MT_RUN(test_memory);
  MT_RUN(test_policy_raise);
  MT_RUN(test_libs);
  MT_RUN(test_unload);
  MT_RUN(test_memory_sweep);
  MT_RUN(test_script_lookup);
  MT_RUN(test_script_in_resolver);
  MT_RUN(test_host_name_reserved);
  MT_RUN(test_failed_loads_do_not_leak);
  return MT_DONE();
}
