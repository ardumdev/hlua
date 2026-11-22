#include "minitest.h"

static void test_runs_code(void) {
  lua_State *L = luaL_newstate();
  luaL_openlibs(L);
  CHECK(mt_dostring(L, "x = 1 + 2") == LUA_OK);
  lua_getglobal(L, "x");
  CHECK(lua_tointeger(L, -1) == 3);
  lua_close(L);
}

static void test_syntax_error(void) {
  lua_State *L = luaL_newstate();
  luaL_openlibs(L);
  CHECK(mt_dostring(L, "x = = 1") != LUA_OK);
  CHECK_CONTAINS(lua_tostring(L, -1), "near");
  lua_close(L);
}

int main(void) {
  MT_RUN(test_runs_code);
  MT_RUN(test_syntax_error);
  return MT_DONE();
}
