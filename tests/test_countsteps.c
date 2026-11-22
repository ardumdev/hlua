#include "minitest.h"

static int hook_calls = 0;

static void count_hook(lua_State *L, lua_Debug *ar) {
  (void)L; (void)ar;
  hook_calls++;
}

static void error_hook(lua_State *L, lua_Debug *ar) {
  (void)ar;
  luaL_error(L, "budget");
}

static void yield_hook(lua_State *L, lua_Debug *ar) {
  (void)ar;
  lua_yield(L, 0);
}

/* charges its integer argument; runs no Lua instructions */
static int charge(lua_State *L) {
  lua_countsteps(L, (int)luaL_checkinteger(L, 1));
  return 0;
}

static int call_charge(lua_State *L, int n) {
  lua_pushcfunction(L, charge);
  lua_pushinteger(L, n);
  return lua_pcall(L, 1, 0, 0);
}

static void test_fires_once_per_count(void) {
  lua_State *L = luaL_newstate();
  hook_calls = 0;
  lua_sethook(L, count_hook, LUA_MASKCOUNT, 10);
  CHECK(call_charge(L, 25) == LUA_OK);
  CHECK(hook_calls == 2);
  CHECK(call_charge(L, 5) == LUA_OK);
  CHECK(hook_calls == 3);
  lua_close(L);
}

static void test_no_hook_is_noop(void) {
  lua_State *L = luaL_newstate();
  CHECK(call_charge(L, 1000000) == LUA_OK);
  lua_close(L);
}

static void test_nonpositive_n_no_call(void) {
  lua_State *L = luaL_newstate();
  hook_calls = 0;
  lua_sethook(L, count_hook, LUA_MASKCOUNT, 1);
  CHECK(call_charge(L, 0) == LUA_OK);
  CHECK(call_charge(L, -5) == LUA_OK);
  CHECK(hook_calls == 0);
  lua_close(L);
}

static void test_hook_error_restores_yieldable(void) {
  lua_State *L = luaL_newstate();
  lua_State *co;
  int nres;
  luaL_openlibs(L);
  co = lua_newthread(L);
  lua_sethook(co, error_hook, LUA_MASKCOUNT, 1);
  CHECK(call_charge(co, 1) == LUA_ERRRUN);
  CHECK_CONTAINS(lua_tostring(co, -1), "budget");
  lua_pop(co, 1);
  lua_sethook(co, NULL, 0, 0);
  CHECK(lua_isyieldable(co));
  CHECK(luaL_loadstring(co, "coroutine.yield(1)") == LUA_OK);
  CHECK(lua_resume(co, L, 0, &nres) == LUA_YIELD);
  CHECK(nres == 1 && lua_tointeger(co, -1) == 1);
  lua_close(L);
}

static void test_hook_yield_is_error(void) {
  lua_State *L = luaL_newstate();
  lua_State *co;
  int nres;
  co = lua_newthread(L);
  lua_sethook(co, yield_hook, LUA_MASKCOUNT, 1);
  lua_pushcfunction(co, charge);
  lua_pushinteger(co, 1);
  CHECK(lua_resume(co, L, 1, &nres) == LUA_ERRRUN);
  CHECK_CONTAINS(lua_tostring(co, -1), "yield");
  lua_close(L);
}

int main(void) {
  MT_RUN(test_fires_once_per_count);
  MT_RUN(test_no_hook_is_noop);
  MT_RUN(test_nonpositive_n_no_call);
  MT_RUN(test_hook_error_restores_yieldable);
  MT_RUN(test_hook_yield_is_error);
  return MT_DONE();
}
