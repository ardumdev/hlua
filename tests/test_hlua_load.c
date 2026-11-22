#include "hlua.h"
#include "minitest.h"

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

int main(void) {
  MT_RUN(test_load_ok);
  MT_RUN(test_errors);
  MT_RUN(test_memory);
  MT_RUN(test_policy_raise);
  MT_RUN(test_libs);
  MT_RUN(test_unload);
  MT_RUN(test_memory_sweep);
  return MT_DONE();
}
