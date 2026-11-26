/* hexports.c — the read-only 'scripts' table: views of other scripts' exports */
#include <string.h>
#include "lauxlib.h"
#include "lstate.h"
#include "ldo.h"
#include "hlua_int.h"

static HScript *hx_self(lua_State *L) {
  void *ud;
  lua_getallocf(L, &ud);
  return (HScript *)ud;
}

static int hx_readonly(lua_State *L) {
  return luaL_error(L, "%s", lua_tostring(L, lua_upvalueindex(1)));
}

/* pushes a metatable whose __newindex raises 'msg' and that getmetatable hides */
static void hx_meta(lua_State *L, const char *msg) {
  lua_newtable(L);
  lua_pushstring(L, msg);
  lua_pushcclosure(L, hx_readonly, 1);
  lua_setfield(L, -2, "__newindex");
  lua_pushboolean(L, 0);
  lua_setfield(L, -2, "__metatable");
}

/* loads nest, so the loading scripts in id order are the chain */
static void hx_cycle(lua_State *L, hlua_World *w, const char *name) {
  luaL_Buffer b;
  size_t i;
  luaL_buffinit(L, &b);
  luaL_addstring(&b, "hlua: cyclic load: ");
  for (i = 0; i < w->nscripts; i++)
    if (w->scripts[i] && w->scripts[i]->loading) {
      luaL_addstring(&b, w->scripts[i]->name);
      luaL_addstring(&b, " -> ");
    }
  luaL_addstring(&b, name);
  luaL_pushresult(&b);
  hw_setcause(w, lua_tostring(L, -1));
  lua_error(L);
}

/* a loaded script by name; 'resolve': ask the host resolver for a missing one */
static HScript *hx_find(lua_State *L, const char *name, int resolve) {
  hlua_World *w = hx_self(L)->w;
  HScript *sc = hw_byname(w, name);
  if (!sc && resolve && w->resolver) {
    size_t i, depth = 0;
    unsigned saved = w->ccalls;
    uint64_t mark = hb_charge_begin(w);
    int st;
    if (w->freeing) luaL_error(L, HW_FREEING);  /* never call the resolver of a world being freed */
    for (i = 0; i < w->nscripts; i++) depth += w->scripts[i] && w->scripts[i]->loading;
    if (depth >= HX_MAXLOADS) {
      hw_setcause(w, "hlua: load nesting too deep");
      luaL_error(L, "hlua: load nesting too deep");
    }  /* each nested load uses native C stack */
    /* the load inherits our C-call count, as a proxy hop does: one LUAI_MAXCCALLS budget */
    if (getCcalls(L) >= LUAI_MAXCCALLS - HB_HOPLEVELS) {
      hw_setcause(w, "hlua: call depth exceeded");
      luaL_error(L, "hlua: call depth exceeded");
    }
    if (lua_getfield(L, LUA_REGISTRYINDEX, "hlua.unresolved") == LUA_TTABLE) {  /* name -> generation it failed in */
      lua_getfield(L, -1, name);
      if (lua_isinteger(L, -1) && lua_tointeger(L, -1) == (lua_Integer)w->scriptsgen) luaL_error(L, HW_NOLOAD, name);
      lua_pop(L, 1);
    }
    lua_pop(L, 1);
    lua_countsteps(L, HX_RESOLVESTEP);
    w->ccalls = getCcalls(L) + 1;
    hw_seterrc(w, "");  /* a stale error must not pass as the resolver's */
    *w->cause = 0;  /* only a cause set during this call (a nested hlua site) may survive it */
    w->depth++;  /* the resolver is host code nested in this script: its results anchor above the caller's */
    st = w->resolver(w->resolver_ud, w, name);
    hb_charge_end(w, mark, NULL);  /* the resolver is host code: its work stays host-paid, also inside a script fire */
    w->depth--;
    w->ccalls = saved;
    hw_seterrc(w, "");  /* the resolver's text must not reach a script via a callback's default error */
    if (st != HLUA_OK) {
      if (lua_getfield(L, LUA_REGISTRYINDEX, "hlua.unresolved") != LUA_TTABLE) {
        lua_pop(L, 1);
        lua_newtable(L);
        lua_pushvalue(L, -1);
        lua_setfield(L, LUA_REGISTRYINDEX, "hlua.unresolved");
      }
      lua_pushinteger(L, (lua_Integer)w->scriptsgen);
      lua_setfield(L, -2, name);
      lua_pop(L, 1);
      luaL_error(L, HW_NOLOAD, name);  /* resolver text stays with the host */
    }
    sc = hw_byname(w, name);
  }
  if (sc && sc->loading) hx_cycle(L, w, name);
  if (!sc) luaL_error(L, "hlua: no script named '%s'", name);
  return sc;
}

/* protected in the target T: exports[key] with raw gets, the key copied from the caller */
static int hx_get(lua_State *T) {
  lua_State *L = (lua_State *)lua_touserdata(T, 1);
  lua_rawgeti(T, LUA_REGISTRYINDEX, LUA_RIDX_GLOBALS);
  lua_pushliteral(T, "exports");
  if (lua_rawget(T, -2) != LUA_TTABLE) {
    lua_pushnil(T);
    return 1;
  }
  hb_copy(hx_self(T)->w, L, 2, T);  /* stack: ud, _G, exports, key */
  if (!(hx_self(L)->policy.libs & HLUA_LIB_TRUSTED)) {
    lua_pushliteral(T, "trustedonly");  /* raw gets: the target's metamethods must not run */
    if (lua_rawget(T, 2) == LUA_TTABLE) {
      lua_pushvalue(T, 4);
      if (lua_rawget(T, -2) != LUA_TNIL && lua_toboolean(T, -1)) {
        const char *k;
        lua_pushvalue(T, 4);
        k = lua_type(T, 4) == LUA_TBOOLEAN ? (lua_toboolean(T, 4) ? "true" : "false") : lua_tostring(T, -1);
        return luaL_error(T, "hlua: export '%s' of '%s' is for trusted scripts only", k, hx_self(T)->name);
      }
    }
    lua_settop(T, 4);
  }
  lua_rawget(T, 3);
  return 1;
}

/* protected in the caller: copy T's result, or its error */
static int hx_put(lua_State *L) {
  lua_State *T = (lua_State *)lua_touserdata(L, 1);
  hb_copy(hx_self(L)->w, T, -1, L);
  return 1;
}

static int hx_err(lua_State *L) {
  hb_copyerror((lua_State *)lua_touserdata(L, 1), -1, L);
  return lua_error(L);
}

/* view __index(view, key); upvalue 1 = script name */
static int hx_index(lua_State *L) {
  HScript *ts = hx_find(L, lua_tostring(L, lua_upvalueindex(1)), 0), *me = hx_self(L);
  lua_State *T = ts->L;
  int base, st, st2, kt = lua_type(L, 2);
  uint64_t pending = ts->pending;
  if (ts->policy.libs & HLUA_NOEXPORT)  /* per read: a cached view may now name a different script */
    return luaL_error(L, "hlua: script '%s' does not export to other scripts", ts->name);
  if (kt != LUA_TSTRING && kt != LUA_TNUMBER && kt != LUA_TBOOLEAN) {
    lua_pushnil(L);  /* tables/functions would be copied and never match */
    return 1;
  }
  lua_settop(L, 2);
  if (!lua_checkstack(T, 3)) return luaL_error(L, "hlua: stack overflow");
  base = lua_gettop(T);
  lua_pushcfunction(T, hx_get);
  lua_pushlightuserdata(T, L);
  ts->pinned++;  /* until T is restored: a finalizer run by the copy into L must not unload ts */
  st = lua_pcall(T, 1, 1, 0);
  me->pending += ts->pending - pending;  /* the caller pays for copying its key */
  ts->pending = pending;
  lua_pushcfunction(L, st == LUA_OK ? hx_put : hx_err);
  lua_pushlightuserdata(L, T);
  st2 = lua_pcall(L, 1, 1, 0);
  lua_settop(T, base);  /* restore T before any error is raised in L */
  ts->pinned--;
  if (st2 != LUA_OK) return lua_error(L);
  return 1;
}

/* names reach the host resolver: only [A-Za-z0-9_.-], no "..", at most 64 chars */
static int hx_plainname(const char *s, size_t len) {
  size_t i;
  if (len == 0 || len > 64 || strstr(s, "..")) return 0;
  for (i = 0; i < len; i++)
    if (!s[i] || !strchr("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-", s[i])) return 0;
  return 1;
}

/* scripts __index(scripts, name): the cached view of that script's exports */
static int hx_scripts(lua_State *L) {
  size_t len;
  const char *name = luaL_checklstring(L, 2, &len);
  if (strlen(name) != len) return luaL_error(L, "hlua: no script named '%s'", name);  /* embedded NUL */
  if (hw_byname(hx_self(L)->w, name) == hx_self(L)) {  /* own name: own exports (copying a state into itself breaks) */
    lua_rawgeti(L, LUA_REGISTRYINDEX, LUA_RIDX_GLOBALS);
    lua_pushliteral(L, "exports");
    lua_rawget(L, -2);
    return 1;
  }
  if (hx_self(L)->policy.libs & HLUA_NOIMPORT)  /* before hx_find: a denied script never runs the resolver */
    return luaL_error(L, "hlua: script '%s' may not use other scripts' exports", hx_self(L)->name);
  hx_find(L, name, hx_plainname(name, len));
  if (lua_getfield(L, LUA_REGISTRYINDEX, "hlua.views") != LUA_TTABLE) {
    lua_pop(L, 1);
    lua_newtable(L);
    lua_pushvalue(L, -1);
    lua_setfield(L, LUA_REGISTRYINDEX, "hlua.views");
  }
  if (lua_getfield(L, -1, name) == LUA_TTABLE) return 1;
  lua_pop(L, 1);
  lua_newtable(L);
  lua_pushfstring(L, "exports of '%s' are read-only", name);
  hx_meta(L, lua_tostring(L, -1));
  lua_pushstring(L, name);
  lua_pushcclosure(L, hx_index, 1);
  lua_setfield(L, -2, "__index");
  lua_setmetatable(L, -3);
  lua_pop(L, 1);  /* message */
  lua_pushvalue(L, -1);
  lua_setfield(L, -3, name);
  return 1;
}

void hx_install(lua_State *L) {
  lua_newtable(L);
  hx_meta(L, "scripts is read-only");
  lua_pushcfunction(L, hx_scripts);
  lua_setfield(L, -2, "__index");
  lua_setmetatable(L, -2);
  lua_setglobal(L, "scripts");
}
