/* hsafe.c — safe library wrappers for untrusted scripts */
#include <string.h>
#include "lauxlib.h"
#include "hlua_int.h"

/* load forced to text mode; arg 4 (env) is passed only if the caller gave it */
static int hs_load(lua_State *L) {
  if (lua_gettop(L) < 3) lua_settop(L, 3);
  lua_pushliteral(L, "t");
  lua_replace(L, 3);
  lua_pushvalue(L, lua_upvalueindex(1));
  lua_insert(L, 1);
  lua_call(L, lua_gettop(L) - 1, LUA_MULTRET);
  return lua_gettop(L);
}

/* __gc finalizers run at unpredictable points (any allocation, tick, unload): untrusted code stays out of them */
static int hs_setmetatable(lua_State *L) {
  if (lua_istable(L, 2)) {
    lua_pushliteral(L, "__gc");
    if (lua_rawget(L, 2) != LUA_TNIL)
      return luaL_error(L, "__gc metamethods are not allowed");
    lua_pop(L, 1);
  }
  lua_pushvalue(L, lua_upvalueindex(1));
  lua_insert(L, 1);
  lua_call(L, lua_gettop(L) - 1, LUA_MULTRET);
  return lua_gettop(L);
}

static void hs_wrap(lua_State *L, const char *name, lua_CFunction f) {
  lua_getglobal(L, name);
  if (lua_isnil(L, -1)) { lua_pop(L, 1); return; }
  lua_pushcclosure(L, f, 1);
  lua_setglobal(L, name);
}

void hw_applysafe(lua_State *L) {
  static const char *const keep[] = {"clock", "date", "difftime", "time", NULL};
  lua_pushnil(L); lua_setglobal(L, "dofile");
  lua_pushnil(L); lua_setglobal(L, "loadfile");
  lua_pushnil(L); lua_setglobal(L, "collectgarbage");
  if (lua_getglobal(L, "string") == LUA_TTABLE) {
    lua_pushnil(L);
    lua_setfield(L, -2, "dump");
  }
  lua_pop(L, 1);
  if (lua_getglobal(L, "os") == LUA_TTABLE) {
    lua_pushnil(L);
    while (lua_next(L, -2)) {  /* clearing existing fields during traversal is allowed */
      int i, ok = 0;
      lua_pop(L, 1);
      for (i = 0; keep[i]; i++)
        if (lua_type(L, -1) == LUA_TSTRING && strcmp(lua_tostring(L, -1), keep[i]) == 0) ok = 1;
      if (!ok) { lua_pushvalue(L, -1); lua_pushnil(L); lua_rawset(L, -4); }
    }
  }
  lua_pop(L, 1);
  hs_wrap(L, "load", hs_load);
  hs_wrap(L, "setmetatable", hs_setmetatable);
}
