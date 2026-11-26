/* hbridge.c — copying values between states (see hlua_int.h for the error rules) */
#include <stdint.h>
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
    case LUA_TFUNCTION: hb_copyproxy(w, from, idx, to); break;
    case LUA_TTHREAD: case LUA_TUSERDATA:  /* a thread or a thread proxy crosses as a proxy (the host too) */
      if (t == LUA_TUSERDATA && !hb_toco(from, idx)) luaL_error(to, "hlua: cannot pass a userdata value");
      if (!w) luaL_error(to, "hlua: cannot pass a thread value");
      hb_copyproxy(w, from, idx, to);
      break;
    default: luaL_error(to, "hlua: cannot pass a %s value", lua_typename(from, t));
  }
}

typedef struct HCopy { hlua_World *w; lua_State *from; int idx, n; } HCopy;

static void hb_copyall(lua_State *to, void *ud) {
  HCopy *c = (HCopy *)ud;
  int map, i;
  luaL_checkstack(to, c->n + 3, "hlua: stack overflow");
  lua_newtable(to);
  map = lua_gettop(to);
  for (i = 0; i < c->n; i++) copyvalue(c->w, c->from, c->idx + i, to, map, 0);
  lua_remove(to, map);
}

/* the copy (and its dedup map) may grow 'to' by at most 2x the source's memory limit (hw_alloc) */
void hb_copyn(hlua_World *w, lua_State *from, int idx, int n, lua_State *to) {
  HCopy c;
  HScript *src, *dst, *capto;
  size_t capmax;
  TStatus st;
  void *ud;
  c.w = w; c.from = from; c.idx = lua_absindex(from, idx); c.n = n;
  if (!w) { hb_copyall(to, &c); return; }  /* bare states (bridge unit test): no HScript, no cap */
  capto = w->capto;
  capmax = w->capmax;
  lua_getallocf(from, &ud);
  src = (HScript *)ud;
  lua_getallocf(to, &ud);
  dst = (HScript *)ud;
  if (src->policy.memory && src->policy.memory <= (SIZE_MAX - dst->memused) / 2) {
    w->capto = dst;
    w->capmax = dst->memused + 2 * (size_t)src->policy.memory;
  }
  /* own protected boundary, no C level: every exit, error or not, puts the outer cap back */
  st = luaD_rawrunprotected(to, hb_copyall, &c);
  w->capto = capto;
  w->capmax = capmax;
  if (st != LUA_OK) luaD_throw(to, st);
}

void hb_copy(hlua_World *w, lua_State *from, int idx, lua_State *to) {
  hb_copyn(w, from, idx, 1, to);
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
#define MSG_RELEASED "hlua: proxy was released"

/* co: a thread proxy's thread in the owner, kept alive by ref; NULL once the proxy's __gc ran (the ref goes at tick) */
typedef struct HProxy { hlua_World *w; hlua_Script owner; int ref; lua_State *co; } HProxy;
/* hop: a call from a yieldable caller runs in a thread of the owner (its registry ref is hop->ref while it
   exists), so a yield in the callee suspends the caller too; hop == NULL: plain call on the owner's main state */
typedef struct HCall { hlua_World *w; HProxy *p, *hop; lua_State *Lc, *T; int first, nargs, base, status, yielded, closing; lua_CFunction op; uint64_t argcharge, pend0; int copying; } HCall;
/* op: a plain call runs op(target, args...) in the owner instead of target(args...) (thread proxies) */

static HScript *hb_owner(hlua_World *w, hlua_Script id) {
  return id == 0 ? w->host : hw_script(w, id);
}

static const char hb_escapedkey = 0;  /* registry key: weak-keyed set of the owner's threads ever proxied */

/* adds the thread at absolute idx to the escaped set, so hb_endhop never pools it (a stale proxy or a stored
   coroutine.running() would reach a later caller's hop); may raise (memory) */
static void hb_markescaped(lua_State *L, int idx) {
  luaL_checkstack(L, 4, "hlua: stack overflow");
  if (lua_rawgetp(L, LUA_REGISTRYINDEX, &hb_escapedkey) == LUA_TNIL) {
    lua_pop(L, 1);
    lua_newtable(L);
    lua_createtable(L, 0, 1);
    lua_pushliteral(L, "k");
    lua_setfield(L, -2, "__mode");
    lua_setmetatable(L, -2);
    lua_pushvalue(L, -1);
    lua_rawsetp(L, LUA_REGISTRYINDEX, &hb_escapedkey);
  }
  lua_pushvalue(L, idx);
  lua_pushboolean(L, 1);
  lua_rawset(L, -3);
  lua_pop(L, 1);
}

static const char hb_anchorkey = 0;  /* registry key: object -> its one ref, ref -> how many proxies hold it */

/* runs in the owner, protected: the argument function or thread's ref, one per object and counted per proxy
   (churned proxies must not grow the owner); a thread is marked as escaped */
static int hb_mkref(lua_State *L) {
  int ref;
  if (lua_type(L, 1) == LUA_TTHREAD) hb_markescaped(L, 1);
  luaL_checkstack(L, 4, "hlua: stack overflow");
  if (lua_rawgetp(L, LUA_REGISTRYINDEX, &hb_anchorkey) != LUA_TTABLE) {
    lua_pop(L, 1);
    lua_newtable(L);
    lua_pushvalue(L, -1);
    lua_rawsetp(L, LUA_REGISTRYINDEX, &hb_anchorkey);
  }
  lua_pushvalue(L, 1);
  if (lua_rawget(L, 2) == LUA_TNUMBER) ref = (int)lua_tointeger(L, -1);
  else {  /* the object's slot first: an error between luaL_ref and it would leak the ref */
    lua_pushvalue(L, 1);
    lua_pushboolean(L, 1);
    lua_rawset(L, 2);
    lua_pushvalue(L, 1);
    ref = luaL_ref(L, LUA_REGISTRYINDEX);
    lua_pushvalue(L, 1);
    lua_pushinteger(L, ref);
    lua_rawset(L, 2);
  }
  lua_rawgeti(L, 2, ref);
  lua_pushinteger(L, lua_tointeger(L, -1) + 1);
  lua_rawseti(L, 2, ref);  /* a new key: on OOM obj -> ref stays uncounted, the next proxy of obj counts from 0 */
  lua_pushinteger(L, ref);
  return 1;
}

/* runs in the owner: (ref, n) n proxies of ref were collected; the last one frees the anchor */
static int hb_unanchor(lua_State *L) {
  int ref = (int)lua_tointeger(L, 1);
  lua_Integer n;
  if (lua_rawgetp(L, LUA_REGISTRYINDEX, &hb_anchorkey) != LUA_TTABLE) return 0;
  lua_rawgeti(L, 3, ref);
  n = lua_tointeger(L, -1) - lua_tointeger(L, 2);
  lua_pop(L, 1);
  if (n > 0) {
    lua_pushinteger(L, n);
    lua_rawseti(L, 3, ref);  /* an existing key: no allocation */
    return 0;
  }
  lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
  lua_pushnil(L);
  lua_rawset(L, 3);
  lua_pushnil(L);
  lua_rawseti(L, 3, ref);
  luaL_unref(L, LUA_REGISTRYINDEX, ref);
  return 0;
}

static int hb_unref(lua_State *L) {
  luaL_unref(L, LUA_REGISTRYINDEX, (int)lua_tointeger(L, 1));
  return 0;
}

/* runs in the owner, metered (hb_release): close a hop's thread whose close waited for budget */
static int hb_closeunref(lua_State *L) {
  lua_State *co;
  lua_rawgeti(L, LUA_REGISTRYINDEX, (int)lua_tointeger(L, 1));
  co = lua_tothread(L, -1);  /* anchored on L's stack from here */
  luaL_unref(L, LUA_REGISTRYINDEX, (int)lua_tointeger(L, 1));
  if (co && lua_status(co) == LUA_YIELD && lua_closethread(co, L) != LUA_OK) {
    lua_xmove(co, L, 1);
    return lua_error(L);
  }
  return 0;
}

static size_t hb_slot(hlua_Script owner, int ref, size_t cap) {
  uint32_t x = (uint32_t)ref ^ ((uint32_t)owner << 16);
  x *= 0x45d9f3bu;
  return (x ^ (x >> 16)) & (cap - 1);
}

/* indexes entry i in its first free slot; the index stays at most half full, so probes end */
static void hb_index(hlua_World *w, size_t i) {
  size_t h;
  if ((w->pendused + 1) * 2 > w->pendcap) return;  /* no room (rebuild failed): i just isn't coalesced */
  for (h = hb_slot(w->pending[i].owner, w->pending[i].ref, w->pendcap); w->pendidx[h]; h = (h + 1) & (w->pendcap - 1)) {}
  w->pendidx[h] = i + 1;
  w->pendused++;
}

/* a fresh index at 4x the queue, without stale slots; on OOM the old one stays */
static void hb_reindex(hlua_World *w) {
  size_t cap = 64, i, *idx;
  while (cap < 4 * (w->npending + 1)) cap *= 2;
  if (!(idx = (size_t *)calloc(cap, sizeof(size_t)))) return;
  free(w->pendidx);
  w->pendidx = idx;
  w->pendcap = cap;
  w->pendused = 0;
  for (i = 0; i < w->npending; i++) if (w->pending[i].count) hb_index(w, i);
}

/* count > 0 (proxies) merges with a queued entry of the same (owner, ref), found through w->pendidx: the queue
   holds hop entries plus one per distinct proxied object (each anchored, so metered, in its owner), plus a
   duplicate per entry hb_release moved or the index had no memory for */
static void hb_queue(hlua_World *w, hlua_Script owner, int ref, int close, lua_Integer count) {
  HRelease *np;
  if (count) {
    size_t h, i;
    if ((w->pendused + 1) * 2 > w->pendcap) hb_reindex(w);
    for (h = w->pendcap ? hb_slot(owner, ref, w->pendcap) : 0; w->pendcap && (i = w->pendidx[h]); h = (h + 1) & (w->pendcap - 1)) {
      np = &w->pending[i - 1];  /* stale slots (popped or moved entries) fail this check */
      if (i <= w->npending && np->count && np->owner == owner && np->ref == ref) {
        np->count += count;
        return;
      }
    }
  }
  /* shortcut: grows by one per entry and drops the release on OOM (owner keeps the ref until unload); batch if profiling shows it */
  np = (HRelease *)realloc(w->pending, (w->npending + 1) * sizeof(HRelease));
  if (!np) return;
  w->pending = np;
  w->pending[w->npending].owner = owner;
  w->pending[w->npending].close = close;
  w->pending[w->npending].count = count;
  w->pending[w->npending++].ref = ref;
  if (count && w->pendcap) hb_index(w, w->npending - 1);
}

/* __gc: never touch another state here, only queue the release (count: see HRelease) */
static int hb_gc(lua_State *L, lua_Integer count) {
  HProxy *p = (HProxy *)lua_touserdata(L, 1);
  p->co = NULL;  /* a resurrected proxy must not read the thread its released ref frees */
  if (p->ref != LUA_NOREF) hb_queue(p->w, p->owner, p->ref, 0, count);
  p->ref = LUA_NOREF;  /* a resurrected proxy (or hop) must not reach the slot, nor release it again */
  return 0;
}

static int hb_proxygc(lua_State *L) { return hb_gc(L, 1); }
static int hb_hopgc(lua_State *L) { return hb_gc(L, 0); }

void hb_release(hlua_World *w) {
  size_t kept = 0;  /* entries that can't run now, at the bottom of the queue */
  while (w->npending > kept) {  /* an unref can run finalizers that append: pop from the end */
    HRelease r = w->pending[--w->npending];
    HScript *o = hb_owner(w, r.owner);
    l_uint32 saved, n;
    if (!o || !lua_checkstack(o->L, 3)) continue;
    saved = o->L->nCcalls;
    n = w->ccalls ? hs_ccalls(o->L, w) : saved;  /* tick from a callback: continue its C-call count, as hb_step does */
    /* a close out of budget (hs_pcall would fail fast and drop the ref) or at the depth limit waits for
       an outer level or the next tick; only it waits: other owners' entries still drain */
    if (r.close && (o->exhausted || (n & ~HB_NNYMASK) >= LUAI_MAXCCALLS - HB_HOPLEVELS)) {
      w->pending[w->npending++] = w->pending[kept];  /* r's slot is free */
      w->pending[kept++] = r;
      continue;
    }
    o->L->nCcalls = n;
    lua_pushcfunction(o->L, r.close ? hb_closeunref : r.count ? hb_unanchor : hb_unref);
    lua_pushinteger(o->L, r.ref);
    lua_pushinteger(o->L, r.count);
    if ((r.close ? hs_pcall(o, o->L, 2, 0) : lua_pcall(o->L, 2, 0, 0)) != LUA_OK) lua_pop(o->L, 1);
    else w->nreleased++;
    o->L->nCcalls = saved;
  }
}

/* protected in the owner T: fetch the target, copy args from Lc, call; a hop starts or resumes its thread
   instead (its results or yielded values move to T) or, closing, closes it */
static int hb_trampoline(lua_State *T) {
  HCall *c = (HCall *)lua_touserdata(T, 1);
  HProxy *h = c->hop;
  HScript *o = (HScript *)G(T)->ud;
  lua_State *co = NULL;
  int st, n, start = h && h->ref == LUA_NOREF;  /* starting: the function goes too */
  lua_pop(T, 1);
  luaL_checkstack(T, c->nargs + 5, "hlua: stack overflow");
  if (start) {  /* a pooled thread, else a new one; anchored at once, so hb_step can always end the hop */
    while (o->nhops && h->ref == LUA_NOREF) {  /* skip threads proxied after pooling: a stale proxy would reach this hop */
      int ref = o->hops[--o->nhops], escaped;
      lua_rawgetp(T, LUA_REGISTRYINDEX, &hb_escapedkey);
      lua_rawgeti(T, LUA_REGISTRYINDEX, ref);
      escaped = lua_istable(T, -2) && lua_rawget(T, -2) != LUA_TNIL;
      lua_pop(T, 2);
      if (escaped) luaL_unref(T, LUA_REGISTRYINDEX, ref);
      else h->ref = ref;
    }
    if (h->ref == LUA_NOREF) {
      lua_newthread(T);
      h->ref = luaL_ref(T, LUA_REGISTRYINDEX);
    }
  }
  if (h) {
    lua_rawgeti(T, LUA_REGISTRYINDEX, h->ref);
    co = lua_tothread(T, -1);
    /* only a suspended thread may be touched: the callee could have resumed it itself */
    if (c->closing) {
      if (lua_status(co) != LUA_YIELD || lua_closethread(co, T) == LUA_OK) return 0;
      lua_xmove(co, T, 1);
      return lua_error(T);
    }
    if (!start && lua_status(co) != LUA_YIELD) return luaL_error(T, "hlua: cannot resume non-suspended coroutine");
  }
  if (c->op) lua_pushcfunction(T, c->op);
  if (!h || start) lua_rawgeti(T, LUA_REGISTRYINDEX, c->p->ref);
  {  /* hlua: the argument copy is charged to the caller (hb_step), not the callee; if it raises, hb_step moves it */
    c->pend0 = o->pending;
    c->copying = 1;
    hb_copyn(c->w, c->Lc, c->first, c->nargs, T);  /* one dedup map for all arguments: K refs to one object copy it once */
    c->copying = 0;
    c->argcharge = o->pending - c->pend0;
    o->pending = c->pend0;
  }
  if (!h) {
    lua_call(T, c->nargs + (c->op != NULL), LUA_MULTRET);
    return lua_gettop(T);
  }
  if (!lua_checkstack(co, c->nargs + start)) return luaL_error(T, "hlua: stack overflow");
  lua_xmove(T, co, c->nargs + start);
  st = lua_resume(co, T, c->nargs, &n);
  if (st == LUA_OK || st == LUA_YIELD) {
    c->yielded = st == LUA_YIELD;
    luaL_checkstack(T, n, "hlua: stack overflow");
    lua_xmove(co, T, n);  /* off co at once: nothing is left there for the callee to disturb */
    return n;
  }
  if (lua_status(co) != LUA_OK) lua_closethread(co, T);  /* died: run its __close handlers, as a pcall would */
  lua_xmove(co, T, 1);
  return lua_error(T);
}

/* protected in the caller Lc: copy results (or the error) from T */
static int hb_copier(lua_State *Lc) {
  HCall *c = (HCall *)lua_touserdata(Lc, 1);
  int n = lua_gettop(c->T) - c->base;
  lua_pop(Lc, 1);
  luaL_checkstack(Lc, n + 3, "hlua: stack overflow");
  if (c->status != LUA_OK) {
    hb_copyerror(c->T, -1, Lc);
    return 1;
  }
  hb_copyn(c->w, c->T, c->base + 1, n, Lc);  /* one dedup map for all results, as in hb_trampoline */
  return n;
}

static int hb_hopk(lua_State *Lc, int status, lua_KContext ctx);

/* the hop is over (finished, failed or closed); in the owner T, pinned. A thread still suspended (the hop
   failed outside the callee: fail-fast, kill, an uncopyable value) is closed by one more metered entry
   with the step's C-call count; out of budget its close waits for the tick. Then pool it or release it */
static void hb_endhop(HCall *c, HScript *o, l_uint32 ccalls) {
  lua_State *T = c->T, *co;
  lua_Debug ar;
  l_uint32 saved = T->nCcalls;
  int escaped = 1;  /* unknown (no stack to look it up): don't pool */
  lua_rawgeti(T, LUA_REGISTRYINDEX, c->hop->ref);
  co = lua_tothread(T, -1);
  lua_pop(T, 1);  /* the registry still anchors co */
  if (lua_status(co) == LUA_YIELD) {
    c->closing = 1;
    lua_pushcfunction(T, hb_trampoline);
    lua_pushlightuserdata(T, c);
    T->nCcalls = ccalls;
    hs_pcall(o, T, 1, 0);  /* a __close error loses to the hop's own outcome */
    T->nCcalls = saved;
    lua_settop(T, c->base);
    if (lua_status(co) == LUA_YIELD) {  /* failed fast */
      hb_queue(c->w, o->id, c->hop->ref, 1, 0);
      c->hop->ref = LUA_NOREF;
      return;
    }
  }
  if (lua_checkstack(T, 3)) {  /* only now: the close above ran B's __close handlers, which may proxy co */
    lua_rawgeti(T, LUA_REGISTRYINDEX, c->hop->ref);
    lua_rawgetp(T, LUA_REGISTRYINDEX, &hb_escapedkey);
    lua_pushvalue(T, -2);
    escaped = lua_istable(T, -2) && lua_rawget(T, -2) != LUA_TNIL;
    lua_pop(T, 3);
  }
  if (!escaped && o->nhops < HB_HOPPOOL && lua_status(co) == LUA_OK && !lua_getstack(co, 0, &ar) && lua_gettop(co) == 0) {
    lua_closethread(co, T);  /* dead and empty: reset (stack shrunk) for reuse */
    o->hops[o->nhops++] = c->hop->ref;
  }
  else {
    lua_pushcfunction(T, hb_unref);
    lua_pushinteger(T, c->hop->ref);
    if (lua_pcall(T, 1, 0, 0) != LUA_OK) lua_pop(T, 1);
  }
  c->hop->ref = LUA_NOREF;
}

/* one entry into the owner, metered by hs_pcall: a plain call (hop NULL), or a hop's start, resume or close;
   Lc's values from 'first' up are the arguments. A hop that yields yields Lc with the copied values */
static int hb_step(lua_State *Lc, HProxy *p, HProxy *hop, int first, int closing, lua_CFunction op) {
  HCall c;
  HScript *o;
  HProxy *id = hop ? hop : p;
  int st;
  l_uint32 saved, n, cc;
  c.w = id->w;
  c.p = p;
  c.hop = hop;
  c.yielded = 0;
  c.closing = closing;
  c.op = op;
  c.Lc = Lc;
  c.first = first;
  c.argcharge = 0;
  c.copying = 0;
  c.nargs = lua_gettop(Lc) - first + 1;
  if ((p ? p : hop)->ref == LUA_NOREF) return luaL_error(Lc, MSG_RELEASED);  /* a new hop has no ref yet: check p */
  o = hb_owner(c.w, id->owner);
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
  c.T->nCcalls = cc = (saved & HB_NNYMASK) | n;
  o->pinned++;  /* until T is restored: a finalizer run by the result copy (in Lc) must not unload o */
  c.status = hs_pcall(o, c.T, 1, LUA_MULTRET);
  c.T->nCcalls = saved;
  if (c.copying) {  /* the copy raised partway: only its steps move, never the callee's own */
    c.argcharge = o->pending - c.pend0;
    o->pending = c.pend0;
  }
  ((HScript *)G(Lc)->ud)->pending += c.argcharge;  /* hlua: the caller pays for copying its arguments */
  lua_settop(Lc, first - 1);  /* the arguments are copied (a failed copy may leave items on Lc) */
  lua_pushcfunction(Lc, hb_copier);
  lua_pushlightuserdata(Lc, &c);
  st = lua_pcall(Lc, 1, LUA_MULTRET, 0);
  lua_settop(c.T, c.base);  /* restore T before any error is raised in Lc */
  if (hop && hop->ref != LUA_NOREF && !(c.yielded && c.status == LUA_OK && st == LUA_OK))
    hb_endhop(&c, o, cc);
  o->pinned--;
  if (c.status != LUA_OK || st != LUA_OK) return lua_error(Lc);
  if (hop && hop->ref != LUA_NOREF) return lua_yieldk(Lc, lua_gettop(Lc) - first + 1, 0, hb_hopk);
  return lua_gettop(Lc) - first + 1;
}

/* Lc resumed: resume the hop's thread with Lc's resume values (stack: hop, values) */
static int hb_hopk(lua_State *Lc, int status, lua_KContext ctx) {
  (void)status; (void)ctx;
  return hb_step(Lc, NULL, (HProxy *)lua_touserdata(Lc, 1), 2, 0, NULL);
}

/* __close of a hop: Lc is closed (or unwound by an error) while the hop's thread is suspended: close it
   in the owner, metered, so its __close handlers run. __gc (hb_proxygc) releases it if Lc is just collected */
static int hb_hopclose(lua_State *Lc) {
  HProxy *h = (HProxy *)lua_touserdata(Lc, 1);
  if (h->ref == LUA_NOREF || !hb_owner(h->w, h->owner)) return 0;
  return hb_step(Lc, NULL, h, lua_gettop(Lc) + 1, 1, NULL);
}

static int hb_proxycall(lua_State *Lc) {
  HProxy *p = (HProxy *)lua_touserdata(Lc, lua_upvalueindex(1)), *h;
  if (!lua_isyieldable(Lc)) return hb_step(Lc, p, NULL, 1, 0, NULL);
  /* shortcut: one handle per call from a coroutine (B's threads are pooled, HB_HOPPOOL); pool handles if profiling shows it */
  h = (HProxy *)lua_newuserdatauv(Lc, sizeof(HProxy), 0);
  h->w = p->w;
  h->owner = p->owner;
  h->ref = LUA_NOREF;
  if (luaL_newmetatable(Lc, "hlua.hop")) {
    lua_pushcfunction(Lc, hb_hopgc);
    lua_setfield(Lc, -2, "__gc");
    lua_pushcfunction(Lc, hb_hopclose);
    lua_setfield(Lc, -2, "__close");
  }
  lua_setmetatable(Lc, -2);
  lua_insert(Lc, 1);
  lua_toclose(Lc, 1);
  return hb_step(Lc, p, h, 2, 0, NULL);
}

/* ---- thread proxies: full userdata HProxy with a metatable private to hlua ---- */

static const char hb_cokey = 0;  /* registry key of the thread proxies' metatable */

/* the HProxy of a thread proxy at absolute 'idx', else NULL; never raises or allocates (bar the stack check) */
HProxy *hb_toco(lua_State *L, int idx) {
  HProxy *p = NULL;
  if (lua_type(L, idx) != LUA_TUSERDATA || !lua_checkstack(L, 2) || !lua_getmetatable(L, idx)) return NULL;
  lua_rawgetp(L, LUA_REGISTRYINDEX, &hb_cokey);
  if (lua_rawequal(L, -1, -2)) p = (HProxy *)lua_touserdata(L, idx);
  lua_pop(L, 2);
  return p;
}

/* the thread proxy's status, read in the owner's thread without entering or touching the owner's state (no
   script code, no budget, no allocation, never raises); as lcorolib's auxstatus seen from another coroutine,
   except that 'running' (the thread whose host callback runs) is running; an unloaded owner's thread is dead */
int hb_costate(lua_State *L, int idx, lua_State *running) {
  HProxy *p = hb_toco(L, idx);
  lua_State *co;
  lua_Debug ar;
  if (!p) return -1;
  co = hb_owner(p->w, p->owner) ? p->co : NULL;  /* ids are never reused: a gone owner took co with it */
  if (!co || (lua_status(co) != LUA_OK && lua_status(co) != LUA_YIELD)) return HLUA_CO_DEAD;
  if (lua_status(co) == LUA_YIELD) return HLUA_CO_SUSPENDED;
  if (co == running) return HLUA_CO_RUNNING;
  if (lua_getstack(co, 0, &ar)) return HLUA_CO_NORMAL;
  return lua_gettop(co) == 0 ? HLUA_CO_DEAD : HLUA_CO_SUSPENDED;
}

/* coroutine.status (upvalue: the original); Lc is never a proxy's thread */
static int hb_costatus(lua_State *Lc) {
  static const char *const names[] = {"suspended", "running", "normal", "dead"};
  int st = hb_costate(Lc, 1, NULL);
  if (st < 0) return lua_tocfunction(Lc, lua_upvalueindex(1))(Lc);
  lua_pushstring(Lc, names[st]);
  return 1;
}

/* op of a host resume, in the owner (thread, args): lua_resume with Lua's own texts; returns yielded, values */
static int hb_resumeop(lua_State *L) {
  lua_State *co = lua_tothread(L, 1);
  int n = lua_gettop(L) - 1, nres, st;
  if (!lua_checkstack(co, n)) return luaL_error(L, "too many arguments to resume");
  lua_xmove(L, co, n);
  st = lua_resume(co, L, n, &nres);
  if (st != LUA_OK && st != LUA_YIELD) {
    lua_xmove(co, L, 1);
    return lua_error(L);
  }
  if (!lua_checkstack(L, nres + 1)) {
    lua_pop(co, nres);
    return luaL_error(L, "too many results to resume");
  }
  lua_pushboolean(L, st == LUA_YIELD);
  lua_xmove(co, L, nres);
  return nres + 1;
}

int hb_resume(lua_State *L, int idx) {
  return hb_step(L, hb_toco(L, idx), NULL, idx + 1, 0, hb_resumeop);
}

/* call the function proxy at idx with the values above it; op runs first in the owner, given the function and values */
int hb_callop(lua_State *L, int idx, lua_CFunction op) {
  HProxy *p;
  if (lua_tocfunction(L, idx) != hb_proxycall) return luaL_error(L, "hlua: not a function proxy");
  lua_getupvalue(L, idx, 1);
  p = (HProxy *)lua_touserdata(L, -1);
  lua_pop(L, 1);
  return hb_step(L, p, NULL, idx + 1, 0, op);
}

/* protected: the original resume, the proxy, the arguments */
static int hb_coresumep(lua_State *Lc) {
  return hb_step(Lc, hb_toco(Lc, 2), NULL, 3, 0, lua_tocfunction(Lc, 1));
}

/* coroutine.resume/close: on a proxy, anything that fails the hop (owner unloaded, a kill) is 'false, err' as in Lua */
static int hb_coresume(lua_State *Lc) {
  if (!hb_toco(Lc, 1)) return lua_tocfunction(Lc, lua_upvalueindex(1))(Lc);
  luaL_checkstack(Lc, 2, "hlua: stack overflow");
  lua_pushcfunction(Lc, hb_coresumep);
  lua_pushvalue(Lc, lua_upvalueindex(1));
  lua_rotate(Lc, 1, 2);
  if (lua_pcall(Lc, lua_gettop(Lc) - 1, LUA_MULTRET, 0) == LUA_OK) return lua_gettop(Lc);
  lua_pushboolean(Lc, 0);
  lua_insert(Lc, -2);
  return 2;
}

/* coroutine.running (upvalue: the original): script code now holds the thread's identity, so it is never
   pooled; the only way a non-trusted script gets one of its hop threads (debug is trusted-only) */
static int hb_corunning(lua_State *L) {
  int n = lua_tocfunction(L, lua_upvalueindex(1))(L);
  hb_markescaped(L, lua_gettop(L) - n + 1);
  return n;
}

void hb_installco(lua_State *L) {
  static const char *const names[] = {"resume", "status", "close", "running"};
  static const lua_CFunction fns[] = {hb_coresume, hb_costatus, hb_coresume, hb_corunning};
  int i;
  if (lua_getglobal(L, "coroutine") == LUA_TTABLE)
    for (i = 0; i < 4; i++) {
      lua_getfield(L, -1, names[i]);
      lua_pushcclosure(L, fns[i], 1);
      lua_setfield(L, -2, names[i]);
    }
  lua_pop(L, 1);
}

/* Pushes onto 'to' the original function or thread (round trip) or a proxy of it.
   Only non-raising, non-allocating operations on 'from' and on the owner, except
   the ref, which is made inside a lua_pcall on the owner. */
int hb_copyproxy(hlua_World *w, lua_State *from, int idx, lua_State *to) {
  void *ud;
  HScript *src, *dst;
  HProxy *p, *fp = NULL;
  lua_State *F = from;  /* a thread of the owner where the function can be pushed */
  hlua_Script sid;
  const void *ptr;
  int fn = lua_type(from, idx) == LUA_TFUNCTION;
  lua_getallocf(to, &ud);
  dst = (HScript *)ud;
  lua_getallocf(from, &ud);
  src = (HScript *)ud;
  if (src != w->host && src->id == 0) luaL_error(to, "hlua: script is still loading");  /* id 0 means the host */
  if (!lua_checkstack(from, 2)) luaL_error(to, "hlua: stack overflow");
  luaL_checkstack(to, 6, "hlua: stack overflow");
  ptr = lua_topointer(from, idx);
  if (fn && lua_tocfunction(from, idx) == hb_proxycall) {
    lua_getupvalue(from, idx, 1);
    fp = (HProxy *)lua_touserdata(from, -1);
    lua_pop(from, 1);
  }
  else if (!fn) fp = hb_toco(from, idx);
  if (fp) {
    if (fp->ref == LUA_NOREF) return luaL_error(to, MSG_RELEASED);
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
  sid = src->id;  /* a third script may be unloaded by a finalizer the allocations in 'to' run: look it up again below */
  lua_pushfstring(to, "%d:%p", (int)sid, ptr);  /* cache key */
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
  p->owner = sid;
  p->ref = LUA_NOREF;
  p->co = NULL;
  if (fn) {
    if (luaL_newmetatable(to, "hlua.proxy")) {
      lua_pushcfunction(to, hb_proxygc);
      lua_setfield(to, -2, "__gc");
    }
  }
  else if (lua_rawgetp(to, LUA_REGISTRYINDEX, &hb_cokey) == LUA_TNIL) {  /* the thread proxy itself: scripts can't reach its metatable */
    lua_pop(to, 1);
    lua_createtable(to, 0, 2);
    lua_pushcfunction(to, hb_proxygc);
    lua_setfield(to, -2, "__gc");
    lua_pushboolean(to, 0);
    lua_setfield(to, -2, "__metatable");
    lua_pushvalue(to, -1);
    lua_rawsetp(to, LUA_REGISTRYINDEX, &hb_cokey);
  }
  lua_setmetatable(to, -2);
  if (fp) {  /* from here to the ref nothing allocates in 'to' */
    if (!(src = hb_owner(w, sid))) return luaL_error(to, MSG_UNLOADED);
    F = src->L;
    if (!lua_checkstack(F, 2)) return luaL_error(to, "hlua: stack overflow");
  }
  lua_pushcfunction(F, hb_mkref);
  if (fp) lua_rawgeti(F, LUA_REGISTRYINDEX, fp->ref);
  else lua_pushvalue(F, idx);
  if (lua_pcall(F, 1, 1, 0) != LUA_OK) {
    lua_pop(F, 1);
    return luaL_error(to, "hlua: not enough memory");
  }
  p->ref = (int)lua_tointeger(F, -1);
  lua_pop(F, 1);
  if (!fn) p->co = fp ? fp->co : lua_tothread(from, idx);
  if (fn) lua_pushcclosure(to, hb_proxycall, 1);
  lua_pushvalue(to, -3);  /* key */
  lua_pushvalue(to, -2);
  lua_rawset(to, -4);     /* cache[key] = proxy */
  lua_replace(to, -3);
  lua_pop(to, 1);
  return 1;
}
