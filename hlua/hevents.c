/* hevents.c — built-in events: globals subscribe/unsubscribe (HLUA_LIB_EVENTS) and hlua_fire */
#include <string.h>
#include "lauxlib.h"
#include "lstate.h"
#include "ldo.h"
#include "hlua_int.h"

#define HE_KEY "hlua.events"  /* each subscriber's registry: event -> {handler, ...} in subscription order */
#define HE_MAXNAME 64
#define HE_MAXWRITABLE 32  /* writable names a script may pass to fire */
#define HE_BADNAME "hlua: event name must be 1-64 bytes"
#define HE_NESTED "hlua: events nested too deeply"

/* pushes the handler list of the event name at idx; a missing one is created if create, else nil */
static void he_list(lua_State *L, int idx, int create) {
  idx = lua_absindex(L, idx);
  if (lua_getfield(L, LUA_REGISTRYINDEX, HE_KEY) != LUA_TTABLE) {
    lua_pop(L, 1);
    if (!create) { lua_pushnil(L); return; }
    lua_newtable(L);
    lua_pushvalue(L, -1);
    lua_setfield(L, LUA_REGISTRYINDEX, HE_KEY);
  }
  lua_pushvalue(L, idx);
  if (lua_rawget(L, -2) != LUA_TTABLE && create) {
    lua_pop(L, 1);
    lua_newtable(L);
    lua_pushvalue(L, idx);
    lua_pushvalue(L, -2);
    lua_rawset(L, -4);
  }
  lua_remove(L, -2);
}

/* position of the handler (index 2) in the list on top, 0 if absent */
static lua_Integer he_find(lua_State *L) {
  lua_Integer i, n = (lua_Integer)lua_rawlen(L, -1);
  int eq;
  for (i = 1; i <= n; i++) {
    lua_rawgeti(L, -1, i);
    eq = lua_rawequal(L, -1, 2);
    lua_pop(L, 1);
    if (eq) return i;
  }
  return 0;
}

static void he_args(lua_State *L, const char *fn) {
  size_t len;
  if (lua_type(L, 1) != LUA_TSTRING || lua_type(L, 2) != LUA_TFUNCTION)
    luaL_error(L, "hlua: %s(event, handler) expects a string and a function", fn);
  lua_tolstring(L, 1, &len);
  if (len < 1 || len > HE_MAXNAME) luaL_error(L, HE_BADNAME);
  lua_settop(L, 2);
}

static int he_subscribe(lua_State *L) {
  he_args(L, "subscribe");
  if (lua_iscfunction(L, 2))  /* proxies of other scripts' functions and host callbacks are C closures */
    return luaL_error(L, "hlua: subscribe(event, handler) expects a function of this script");
  he_list(L, 1, 1);
  if (!he_find(L)) {
    if (lua_rawlen(L, 3) >= HE_MAXSUBS) return luaL_error(L, "hlua: too many subscriptions");
    lua_pushvalue(L, 2);
    lua_rawseti(L, 3, (lua_Integer)lua_rawlen(L, 3) + 1);
  }
  return 0;
}

static int he_unsubscribe(lua_State *L) {
  lua_Integer i, n;
  he_args(L, "unsubscribe");
  he_list(L, 1, 0);
  i = lua_istable(L, 3) ? he_find(L) : 0;
  if (i) {
    for (n = (lua_Integer)lua_rawlen(L, 3); i < n; i++) { lua_rawgeti(L, 3, i + 1); lua_rawseti(L, 3, i); }
    lua_pushnil(L);
    lua_rawseti(L, 3, n);
    i = 1;
  }
  lua_pushboolean(L, i != 0);
  return 1;
}

static HScript *he_self(lua_State *L) {
  void *ud;
  lua_getallocf(L, &ud);
  return (HScript *)ud;
}

/* from: the firing script's state (fields at its index 2), NULL when the host fires (fields = a game ref);
   payer: the firing script, billed from mark as the fire goes (NULL: host-paid); stopped: payer ran out of budget */
typedef struct HFire { hlua_World *w; HEvent *ev; hlua_Ref fields; const char *source; int cancelled, failed;
                       lua_State *from; int status; HScript *payer; uint64_t mark; int stopped; } HFire;

/* missing: the field is nil; else want, if set, is the type name the value must have */
typedef struct HSet { HEvent *ev; lua_State *L; int missing; const char *want; } HSet;

/* protected in H: store the handler's key (L 1) and value (L 2) in the event's fields if the field exists
   and the type matches; reads L without allocating there */
static int he_store(lua_State *H) {
  HSet *s = (HSet *)lua_touserdata(H, 1);
  lua_State *L = s->L;
  size_t len;
  const char *str;
  lua_rawgeti(H, LUA_REGISTRYINDEX, s->ev->fields);
  str = lua_tolstring(L, 1, &len);
  lua_pushlstring(H, str, len);
  if (lua_rawget(H, 2) == LUA_TNIL) { s->missing = 1; return 0; }
  if (lua_type(L, 2) != lua_type(H, 3) || !(lua_isboolean(L, 2) || lua_type(L, 2) == LUA_TNUMBER || lua_type(L, 2) == LUA_TSTRING)) {
    s->want = luaL_typename(H, 3);
    return 0;
  }
  lua_pop(H, 1);
  lua_pushlstring(H, str, len);
  if (lua_isinteger(L, 2)) lua_pushinteger(H, lua_tointeger(L, 2));
  else if (lua_type(L, 2) == LUA_TNUMBER) lua_pushnumber(H, lua_tonumber(L, 2));
  else if (lua_isboolean(L, 2)) lua_pushboolean(H, lua_toboolean(L, 2));
  else { str = lua_tolstring(L, 2, &len); lua_pushlstring(H, str, len); }
  lua_rawset(H, 2);
  return 0;
}

/* event_set(key, value): only the script whose handler runs, for the innermost event, on its writable fields */
static int he_set(lua_State *L) {
  HScript *self = he_self(L);
  hlua_World *w = self->w;
  lua_State *H = w->H;
  HSet s;
  const char *key;
  size_t len = 0;
  int32_t i;
  int base, st;
  uint64_t mark = hb_charge_begin(w);
  lua_settop(L, 2);
  s.ev = w->nevents ? &w->events[w->nevents - 1] : NULL;
  s.L = L;
  s.missing = 0;
  s.want = NULL;
  if (!s.ev || s.ev->owner != self->id) return luaL_error(L, "hlua: event_set called outside an event");
  key = lua_type(L, 1) == LUA_TSTRING ? lua_tolstring(L, 1, &len) : NULL;
  for (i = 0; key && i < s.ev->nwritable; i++)
    if (strlen(s.ev->writable[i]) == len && !memcmp(s.ev->writable[i], key, len)) break;
  if (!key || i == s.ev->nwritable) return luaL_error(L, "hlua: event field '%s' is read-only", luaL_tolstring(L, 1, NULL));
  if (!lua_checkstack(H, 4)) return luaL_error(L, "hlua: stack overflow");
  base = lua_gettop(H);
  lua_pushcfunction(H, he_store);
  lua_pushlightuserdata(H, &s);
  st = lua_pcall(H, 1, 0, 0);
  hb_charge_end(w, mark, self);  /* the handler pays for copying its value into H */
  lua_settop(H, base);
  if (st != LUA_OK) return luaL_error(L, "hlua: not enough memory");
  if (s.missing) return luaL_error(L, "hlua: event has no field '%s'", key);
  if (s.want) return luaL_error(L, "hlua: event field '%s' must be a %s", key, s.want);
  return 1;
}

/* protected in a subscriber: its handler list for the event (name as light userdata), or nil */
static int he_fetch(lua_State *L) {
  lua_pushstring(L, (const char *)lua_touserdata(L, 1));
  he_list(L, -1, 0);
  return 1;
}

/* protected in H: pushes script sc's handlers for the event as proxies, or nil; may leave items on sc's stack */
static int he_snap(lua_State *H) {
  HFire *f = (HFire *)lua_touserdata(H, 1);
  lua_State *L = ((HScript *)lua_touserdata(H, 2))->L;
  if (!lua_checkstack(L, 2)) return luaL_error(H, "hlua: stack overflow");
  lua_pushcfunction(L, he_fetch);
  lua_pushlightuserdata(L, (void *)f->ev->name);
  if (lua_pcall(L, 1, 1, 0) != LUA_OK) return luaL_error(H, "hlua: could not read subscriptions");
  if (lua_istable(L, -1)) hb_copy(f->w, L, -1, H);  /* a snapshot: (un)subscribing during the fire counts from the next one */
  else lua_pushnil(H);
  return 1;
}

/* op in the subscriber (handler, e, source): only "returned exactly false" crosses back, so a handler's results
   are never copied into H at the firer's cost */
static int he_handler(lua_State *L) {
  lua_call(L, 2, 1);
  lua_pushboolean(L, lua_isboolean(L, -1) && !lua_toboolean(L, -1));
  return 1;
}

/* protected in H: the handler proxy at 1, e, source */
static int he_call(lua_State *H) { return hb_callop(H, 1, he_handler); }

/* a script fire bills its firer as it goes, so the hook-free fire loop can't overshoot the firer's budget;
   sets and returns stopped once the firer is past it */
static int he_bill(HFire *f) {
  if (!f->payer) return 0;
  hb_charge_end(f->w, f->mark, f->payer);
  return f->stopped = hs_over(f->payer);
}

/* protected in H: stack 1 = fields, 2 = source, 3 = the current script's handlers (proxies) */
static int he_fire(lua_State *H) {
  HFire *f = (HFire *)lua_touserdata(H, 1);
  hlua_World *w = f->w;
  HScript *sc;
  hlua_Script id;
  lua_State *L;
  lua_Integer j, n;
  size_t i;
  int base, st;
  lua_settop(H, 0);
  luaL_checkstack(H, 7, "hlua: stack overflow");
  if (f->from && lua_istable(f->from, 2)) hb_copy(w, f->from, 2, H);
  else if (f->from) lua_newtable(H);
  else if (hf_ref(H, w, f->fields) == LUA_TNIL) { lua_pop(H, 1); lua_newtable(H); }
  else if (!lua_istable(H, 1)) return luaL_error(H, "hlua: not a table");
  lua_pushvalue(H, 1);
  f->ev->fields = luaL_ref(H, LUA_REGISTRYINDEX);
  lua_pushstring(H, f->source);
  for (i = 0; i < w->nscripts && !f->cancelled && !f->stopped && !w->freeing; i++) {  /* re-read: handlers may load or unload scripts */
    sc = w->scripts[i];
    if (!sc || sc->loading || !(sc->policy.libs & HLUA_LIB_EVENTS)) continue;  /* a half-loaded script is never called into */
    if (sc->exhausted || sc->killed) continue;
    if (he_bill(f)) break;
    L = sc->L;
    base = lua_gettop(L);
    lua_pushcfunction(H, he_snap);
    lua_pushlightuserdata(H, f);
    lua_pushlightuserdata(H, sc);
    st = lua_pcall(H, 2, 1, 0);  /* the subscriber's own state (e.g. its memory cap) fails only its part of the fire */
    lua_settop(L, base);
    if (st != LUA_OK || lua_isnil(H, 3)) { f->failed += st != LUA_OK; lua_pop(H, 1); continue; }
    n = (lua_Integer)lua_rawlen(H, 3);
    id = sc->id;
    for (j = 1; j <= n && !f->cancelled; j++) {
      sc = hw_script(w, id);  /* a handler may unload it, or use its budget up: stop its list then */
      if (!sc || sc->exhausted || sc->killed || he_bill(f)) break;
      lua_pushcfunction(H, he_call);
      lua_rawgeti(H, 3, j);
      lua_pushvalue(H, 1);
      lua_pushvalue(H, 2);
      f->ev->owner = id;
      if (lua_pcall(H, 3, 1, 0) != LUA_OK) f->failed++;  /* the proxy call (hb_step) copies e, meters the owner */
      else f->cancelled = lua_toboolean(H, -1);
      lua_pop(H, 1);
    }
    lua_pop(H, 1);
  }
  lua_settop(H, 1);
  return 1;  /* the final fields, for a script's fire */
}

/* pushes an event frame; NULL when nested too deeply */
static HEvent *he_push(hlua_World *w, const char *name, const char *const *writable, int32_t nwritable) {
  HEvent *ev;
  if (w->nevents >= HE_MAXNEST) return NULL;
  ev = &w->events[w->nevents++];
  ev->name = name;
  ev->fields = LUA_NOREF;
  ev->writable = writable;
  ev->nwritable = nwritable;
  ev->owner = 0;
  return ev;
}

static void he_pop(hlua_World *w, HEvent *ev) {
  luaL_unref(w->H, LUA_REGISTRYINDEX, ev->fields);  /* rewrites existing keys only: cannot raise */
  w->nevents--;
}

int hlua_fire(hlua_World *w, const char *event, hlua_Ref fields, const char *const *writable,
              int32_t nwritable, int32_t *cancelled, int32_t *failed) {
  HFire f;
  HEvent *ev;
  size_t len;
  int st;
  uint64_t mark;
  if (cancelled) *cancelled = 0;
  if (failed) *failed = 0;
  if (!w) return HLUA_ERROR;
  len = event ? strlen(event) : 0;
  if (len < 1 || len > HE_MAXNAME) { hw_seterrc(w, HE_BADNAME); return HLUA_ERROR; }
  if (nwritable < 0 || (nwritable > 0 && !writable)) { hw_seterrc(w, "invalid arguments"); return HLUA_ERROR; }
  if (!(ev = he_push(w, event, writable, nwritable))) { hw_seterrc(w, HE_NESTED); return HLUA_ERROR; }
  memset(&f, 0, sizeof f);
  f.w = w;
  f.ev = ev;
  f.fields = fields;
  f.source = "host";
  mark = hb_charge_begin(w);
  st = hf_protect(w, he_fire, &f);
  hb_charge_end(w, mark, NULL);  /* a host fire stays host-paid, also nested in a script fire: its firer pays only its own fire's copies */
  he_pop(w, ev);
  if (cancelled) *cancelled = f.cancelled;
  if (failed) *failed = f.failed;
  return hw_freeing(w, 1) ? HLUA_ERROR : st;
}

/* protected in the firing script: its result fields (or the error), copied from H's top */
static int he_back(lua_State *L) {
  HFire *f = (HFire *)lua_touserdata(L, 1);
  if (f->status != LUA_OK) {
    hb_copyerror(f->w->H, -1, L);
    return lua_error(L);
  }
  hb_copy(f->w, f->w->H, -1, L);
  return 1;
}

/* fire(event, fields, writable) -> ok, fields, failed */
static int he_scriptfire(lua_State *L) {
  HScript *self = he_self(L);
  hlua_World *w = self->w;
  lua_State *H = w->H;
  const char *wr[HE_MAXWRITABLE];
  HFire f;
  HEvent *ev;
  size_t len;
  lua_Integer i, n = 0;
  int base, st;
  l_uint32 saved, cc;
  lua_settop(L, 3);
  if (lua_type(L, 1) != LUA_TSTRING || !(lua_isnil(L, 2) || lua_istable(L, 2)))
    return luaL_error(L, "hlua: fire(event, fields, writable) expects a string, a table or nil and a table or nil");
  lua_tolstring(L, 1, &len);
  if (len < 1 || len > HE_MAXNAME) return luaL_error(L, HE_BADNAME);
  if (!lua_isnil(L, 3)) {
    if (!lua_istable(L, 3) || (n = (lua_Integer)lua_rawlen(L, 3)) > HE_MAXWRITABLE) n = -1;
    luaL_checkstack(L, HE_MAXWRITABLE + 2, "hlua: stack overflow");
    for (i = 1; i <= n; i++) {  /* each name stays on the stack: a handler can't free it through the table */
      lua_rawgeti(L, 3, i);
      if (lua_type(L, -1) != LUA_TSTRING) { n = -1; break; }
      wr[i - 1] = lua_tolstring(L, -1, &len);
      if (len < 1 || len > HE_MAXNAME) { n = -1; break; }
    }
    if (n < 0) return luaL_error(L, "hlua: fire(event, fields, writable): bad writable list");
  }
  if (w->freeing) return luaL_error(L, HW_FREEING);
  if (w->nevents >= HE_MAXNEST) return luaL_error(L, HE_NESTED);
  if (!lua_checkstack(H, 3)) return luaL_error(L, "hlua: stack overflow");
  /* continue L's C-call count in H, as a proxy hop does: one LUAI_MAXCCALLS budget for the chain */
  saved = H->nCcalls;
  cc = (getCcalls(H) > getCcalls(L) ? getCcalls(H) : getCcalls(L)) + 1;
  if (cc >= LUAI_MAXCCALLS - HB_HOPLEVELS) return luaL_error(L, "hlua: call depth exceeded");
  ev = he_push(w, lua_tostring(L, 1), (const char *const *)wr, (int32_t)n);  /* depth checked above */
  memset(&f, 0, sizeof f);
  f.w = w;
  f.ev = ev;
  f.source = self->name;
  f.from = L;
  f.payer = self;
  base = lua_gettop(H);
  lua_pushcfunction(H, he_fire);
  lua_pushlightuserdata(H, &f);
  H->nCcalls = (saved & HB_NNYMASK) | cc;
  f.mark = hb_charge_begin(w);
  f.status = lua_pcall(H, 1, 1, 0);
  H->nCcalls = saved;
  hb_charge_end(w, f.mark, self);  /* the firer pays its own fire's copies: fields, snapshots, handler copies; nested host work restores itself */
  he_pop(w, ev);
  if (hs_over(self)) {  /* the fire stopped (or its last step went) past the firer's budget: the hook's error */
    lua_settop(H, base);
    hs_settle(L, 0);
  }
  lua_pushcfunction(L, he_back);
  lua_pushlightuserdata(L, &f);
  st = lua_pcall(L, 1, 1, 0);
  lua_settop(H, base);  /* before any error is raised in L */
  if (st != LUA_OK) return lua_error(L);
  lua_pushboolean(L, !f.cancelled);
  lua_insert(L, -2);
  lua_pushinteger(L, f.failed);
  return 3;
}

/* fire is open to every script with the bit, also for names the host fires: handlers trust only source "host" */
void he_install(lua_State *L) {
  lua_register(L, "subscribe", he_subscribe);
  lua_register(L, "unsubscribe", he_unsubscribe);
  lua_register(L, "event_set", he_set);
  lua_register(L, "fire", he_scriptfire);
}
