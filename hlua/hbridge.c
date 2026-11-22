/* hbridge.c — copying values between states (see hlua_int.h for the error rules) */
#include <stdlib.h>
#include "lauxlib.h"
#include "lstate.h"
#include "ldo.h"
#include "hlua_int.h"

static void copyvalue(hlua_World *w, lua_State *from, int idx, lua_State *to,
                      int map, int depth);

/* 'idx' absolute in 'from'; 'map' (absolute in 'to') maps source tables to copies */
static void copytable(hlua_World *w, lua_State *from, int idx, lua_State *to,
                      int map, int depth) {
  const void *p = lua_topointer(from, idx);
  if (lua_rawgetp(to, map, p) != LUA_TNIL) return;  /* already copied: cycle/shared */
  lua_pop(to, 1);
  if (depth >= HB_MAXNEST) luaL_error(to, "hlua: table nesting too deep");
  if (!lua_checkstack(from, 4)) luaL_error(to, "hlua: stack overflow");
  luaL_checkstack(to, 4, "hlua: stack overflow");
  lua_newtable(to);
  lua_pushvalue(to, -1);
  lua_rawsetp(to, map, p);
  lua_pushnil(from);
  while (lua_next(from, idx)) {
    int top = lua_gettop(from);
    copyvalue(w, from, top - 1, to, map, depth + 1);  /* key */
    copyvalue(w, from, top, to, map, depth + 1);      /* value */
    lua_rawset(to, -3);
    lua_pop(from, 1);
  }
}

static void copyvalue(hlua_World *w, lua_State *from, int idx, lua_State *to,
                      int map, int depth) {
  int t = lua_type(from, idx);
  switch (t) {
    case LUA_TNIL: lua_pushnil(to); break;
    case LUA_TBOOLEAN: lua_pushboolean(to, lua_toboolean(from, idx)); break;
    case LUA_TNUMBER:
      if (lua_isinteger(from, idx)) lua_pushinteger(to, lua_tointegerx(from, idx, NULL));
      else lua_pushnumber(to, lua_tonumberx(from, idx, NULL));
      break;
    case LUA_TSTRING: {  /* mapped like tables: N references to one long string copy it once */
      size_t l;
      const char *s;
      const void *p = lua_topointer(from, idx);  /* the TString: no allocation in 'from' */
      if (lua_rawgetp(to, map, p) != LUA_TNIL) break;
      lua_pop(to, 1);
      s = lua_tolstring(from, idx, &l);
      lua_pushlstring(to, s, l);
      lua_pushvalue(to, -1);
      lua_rawsetp(to, map, p);
      break;
    }
    case LUA_TTABLE: copytable(w, from, idx, to, map, depth); break;
    case LUA_TFUNCTION: hb_copyfunction(w, from, idx, to); break;
    default: luaL_error(to, "hlua: cannot pass a %s value", lua_typename(from, t));
  }
}

void hb_copy(hlua_World *w, lua_State *from, int idx, lua_State *to) {
  int map;
  idx = lua_absindex(from, idx);
  luaL_checkstack(to, 3, "hlua: stack overflow");
  lua_newtable(to);
  map = lua_gettop(to);
  copyvalue(w, from, idx, to, map, 0);
  lua_remove(to, map);
}

void hb_copyn(hlua_World *w, lua_State *from, int idx, int n, lua_State *to) {
  int map, i;
  idx = lua_absindex(from, idx);
  luaL_checkstack(to, n + 3, "hlua: stack overflow");
  lua_newtable(to);
  map = lua_gettop(to);
  for (i = 0; i < n; i++) copyvalue(w, from, idx + i, to, map, 0);
  lua_remove(to, map);
}

void hb_copyerror(lua_State *from, int idx, lua_State *to) {
  switch (lua_type(from, idx)) {
    case LUA_TSTRING: {
      size_t l;
      const char *s = lua_tolstring(from, idx, &l);
      lua_pushlstring(to, s, l);
      break;
    }
    case LUA_TNUMBER:  /* format in 'to': lua_tolstring converts in place */
      if (lua_isinteger(from, idx)) lua_pushinteger(to, lua_tointegerx(from, idx, NULL));
      else lua_pushnumber(to, lua_tonumberx(from, idx, NULL));
      lua_tolstring(to, -1, NULL);
      break;
    default:
      lua_pushfstring(to, "(error object is a %s value)", luaL_typename(from, idx));
  }
}

/* ---- function proxies ---- */

#define MSG_UNLOADED "hlua: called function's script was unloaded"

typedef struct HProxy { hlua_World *w; hlua_Script owner; int ref; } HProxy;
typedef struct HCall { HProxy *p; lua_State *Lc, *T; int nargs, base, status; } HCall;

static HScript *hb_owner(hlua_World *w, hlua_Script id) {
  return id == 0 ? w->host : hw_script(w, id);
}

/* runs in the owner, protected: anchors the argument function */
static int hb_mkref(lua_State *L) {
  lua_pushinteger(L, luaL_ref(L, LUA_REGISTRYINDEX));
  return 1;
}

static int hb_unref(lua_State *L) {
  luaL_unref(L, LUA_REGISTRYINDEX, (int)lua_tointeger(L, 1));
  return 0;
}

/* __gc: never touch another state here, only queue the release */
static int hb_proxygc(lua_State *L) {
  HProxy *p = (HProxy *)lua_touserdata(L, 1);
  hlua_World *w = p->w;
  HRelease *np;
  if (p->ref == LUA_NOREF) return 0;
  /* shortcut: grows by one per entry and drops the release on OOM (owner keeps the ref until unload); batch if profiling shows it */
  np = (HRelease *)realloc(w->pending, (w->npending + 1) * sizeof(HRelease));
  if (!np) return 0;
  w->pending = np;
  w->pending[w->npending].owner = p->owner;
  w->pending[w->npending++].ref = p->ref;
  return 0;
}

void hb_release(hlua_World *w) {
  while (w->npending) {  /* an unref can run finalizers that append: pop from the end */
    HRelease r = w->pending[--w->npending];
    HScript *o = hb_owner(w, r.owner);
    if (!o || !lua_checkstack(o->L, 2)) continue;
    lua_pushcfunction(o->L, hb_unref);
    lua_pushinteger(o->L, r.ref);
    if (lua_pcall(o->L, 1, 0, 0) != LUA_OK) lua_pop(o->L, 1);
    else w->nreleased++;
  }
}

/* protected in the owner T: fetch the target, copy args from Lc, call */
static int hb_trampoline(lua_State *T) {
  HCall *c = (HCall *)lua_touserdata(T, 1);
  int i;
  lua_pop(T, 1);
  luaL_checkstack(T, c->nargs + 4, "hlua: stack overflow");
  lua_newtable(T);  /* one dedup map for all arguments: K refs to one object copy it once */
  lua_rawgeti(T, LUA_REGISTRYINDEX, c->p->ref);
  for (i = 1; i <= c->nargs; i++) copyvalue(c->p->w, c->Lc, i, T, 1, 0);
  lua_remove(T, 1);
  lua_call(T, c->nargs, LUA_MULTRET);
  return lua_gettop(T);
}

/* protected in the caller Lc: copy results (or the error) from T */
static int hb_copier(lua_State *Lc) {
  HCall *c = (HCall *)lua_touserdata(Lc, 1);
  int i, n = lua_gettop(c->T) - c->base;
  lua_pop(Lc, 1);
  luaL_checkstack(Lc, n + 3, "hlua: stack overflow");
  if (c->status != LUA_OK) {
    hb_copyerror(c->T, -1, Lc);
    return 1;
  }
  lua_newtable(Lc);  /* one dedup map for all results, as in hb_trampoline */
  for (i = 1; i <= n; i++) copyvalue(c->p->w, c->T, c->base + i, Lc, 1, 0);
  lua_remove(Lc, 1);
  return n;
}


static int hb_proxycall(lua_State *Lc) {
  HCall c;
  HScript *o;
  int st;
  l_uint32 saved, n;
  c.p = (HProxy *)lua_touserdata(Lc, lua_upvalueindex(1));
  c.Lc = Lc;
  c.nargs = lua_gettop(Lc);
  o = hb_owner(c.p->w, c.p->owner);
  if (!o) return luaL_error(Lc, MSG_UNLOADED);
  luaL_checkstack(Lc, 2, "hlua: stack overflow");
  c.T = o->L;
  if (!lua_checkstack(c.T, 2)) return luaL_error(Lc, "hlua: stack overflow");
  /* inherit the caller's C-call count, as lua_resume does: one LUAI_MAXCCALLS budget for the whole chain */
  saved = c.T->nCcalls;
  n = (getCcalls(c.T) > getCcalls(Lc) ? getCcalls(c.T) : getCcalls(Lc)) + 1;
  if (n >= LUAI_MAXCCALLS - HB_HOPLEVELS)  /* keep the hop's own levels under Lua's limit */
    return luaL_error(Lc, "hlua: call depth exceeded");
  c.base = lua_gettop(c.T);
  lua_pushcfunction(c.T, hb_trampoline);
  lua_pushlightuserdata(c.T, &c);
  c.T->nCcalls = (saved & HB_NNYMASK) | n;
  c.status = hs_pcall(o, c.T, 1, LUA_MULTRET);
  c.T->nCcalls = saved;
  lua_settop(Lc, c.nargs);  /* a failed argument copy may leave items on Lc */
  lua_pushcfunction(Lc, hb_copier);
  lua_pushlightuserdata(Lc, &c);
  st = lua_pcall(Lc, 1, LUA_MULTRET, 0);
  lua_settop(c.T, c.base);  /* restore T before any error is raised in Lc */
  if (c.status != LUA_OK || st != LUA_OK) return lua_error(Lc);
  return lua_gettop(Lc) - c.nargs;
}

/* Pushes onto 'to' the original function (round trip) or a proxy of it.
   Only non-raising, non-allocating operations on 'from' and on the owner, except
   the ref, which is made inside a lua_pcall on the owner. */
int hb_copyfunction(hlua_World *w, lua_State *from, int idx, lua_State *to) {
  void *ud;
  HScript *src, *dst;
  HProxy *p, *fp = NULL;
  lua_State *F = from;  /* a thread of the owner where the function can be pushed */
  const void *ptr;
  lua_getallocf(to, &ud);
  dst = (HScript *)ud;
  lua_getallocf(from, &ud);
  src = (HScript *)ud;
  if (src != w->host && src->id == 0) luaL_error(to, "hlua: script is still loading");  /* id 0 means the host */
  if (!lua_checkstack(from, 2)) luaL_error(to, "hlua: stack overflow");
  luaL_checkstack(to, 6, "hlua: stack overflow");
  ptr = lua_topointer(from, idx);
  if (lua_tocfunction(from, idx) == hb_proxycall) {
    lua_getupvalue(from, idx, 1);
    fp = (HProxy *)lua_touserdata(from, -1);
    lua_pop(from, 1);
    if (hb_owner(w, fp->owner) == dst) {  /* coming home: the original */
      lua_rawgeti(to, LUA_REGISTRYINDEX, fp->ref);
      return 1;
    }
    src = hb_owner(w, fp->owner);  /* proxy of a third script: proxy that script directly */
    if (!src) return luaL_error(to, MSG_UNLOADED);
    F = src->L;
    if (!lua_checkstack(F, 2)) luaL_error(to, "hlua: stack overflow");
    lua_rawgeti(F, LUA_REGISTRYINDEX, fp->ref);
    ptr = lua_topointer(F, -1);
    lua_pop(F, 1);
  }
  lua_pushfstring(to, "%d:%p", (int)src->id, ptr);  /* cache key */
  if (lua_getfield(to, LUA_REGISTRYINDEX, "hlua.proxycache") != LUA_TTABLE) {
    lua_pop(to, 1);
    lua_newtable(to);
    lua_newtable(to);
    lua_pushliteral(to, "v");
    lua_setfield(to, -2, "__mode");
    lua_setmetatable(to, -2);
    lua_pushvalue(to, -1);
    lua_setfield(to, LUA_REGISTRYINDEX, "hlua.proxycache");
  }
  lua_pushvalue(to, -2);
  if (lua_rawget(to, -2) != LUA_TNIL) {  /* same function copied before: same proxy */
    lua_replace(to, -3);
    lua_pop(to, 1);
    return 1;
  }
  lua_pop(to, 1);
  /* userdata first: if anything below raises in 'to', its __gc releases the ref */
  p = (HProxy *)lua_newuserdatauv(to, sizeof(HProxy), 0);
  p->w = w;
  p->owner = src->id;
  p->ref = LUA_NOREF;
  if (luaL_newmetatable(to, "hlua.proxy")) {
    lua_pushcfunction(to, hb_proxygc);
    lua_setfield(to, -2, "__gc");
  }
  lua_setmetatable(to, -2);
  lua_pushcfunction(F, hb_mkref);
  if (fp) lua_rawgeti(F, LUA_REGISTRYINDEX, fp->ref);
  else lua_pushvalue(F, idx);
  if (lua_pcall(F, 1, 1, 0) != LUA_OK) {
    lua_pop(F, 1);
    return luaL_error(to, "hlua: not enough memory");
  }
  p->ref = (int)lua_tointeger(F, -1);
  lua_pop(F, 1);
  lua_pushcclosure(to, hb_proxycall, 1);
  lua_pushvalue(to, -3);  /* key */
  lua_pushvalue(to, -2);
  lua_rawset(to, -4);     /* cache[key] = proxy */
  lua_replace(to, -3);
  lua_pop(to, 1);
  return 1;
}
