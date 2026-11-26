/* hffi.c — hlua_Value conversion and hlua_call (all Lua work protected in the host state H) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lauxlib.h"
#include "lstate.h"
#include "ldo.h"
#include "hlua_int.h"

/* one request for hf_run: sc/name = export call, else ref = callref or table op */
typedef struct HFfi {
  hlua_World *w;
  HScript *sc;
  const char *name;
  const hlua_Value *args;
  int32_t nargs, maxout, n;
  hlua_Value *out;
  hlua_Ref ref;
  const hlua_Value *key, *val;  /* table_get/set/next input */
  hlua_Value *kout;             /* table_next: key written back */
  int res;                      /* table_next: 1 pair, 0 end */
  lua_State *from;              /* callback: the calling script thread */
  uint64_t len;                 /* table_len result */
} HFfi;

#define HLUA_MAXARGS 32  /* callback arguments */
#define HLUA_MAXOUT 16   /* callback results */

/* protected in the script: raw exports[name], or nil */
static int hf_export(lua_State *L) {
  const char *name = (const char *)lua_touserdata(L, 1);
  lua_rawgeti(L, LUA_REGISTRYINDEX, LUA_RIDX_GLOBALS);
  lua_pushliteral(L, "exports");
  if (lua_rawget(L, -2) != LUA_TTABLE) { lua_pushnil(L); return 1; }
  lua_pushstring(L, name);
  lua_rawget(L, -2);
  return 1;
}

static const char hf_refskey = 0;  /* registry[&hf_refskey]: serial -> value of every live game ref */

/* the value on top (popped) becomes a new game ref: world tag, serial never reused until the counter wraps */
static hlua_Ref hf_mkref(lua_State *H, hlua_World *w) {
  luaL_checkstack(H, 2, "hlua: stack overflow");
  if (lua_rawgetp(H, LUA_REGISTRYINDEX, &hf_refskey) != LUA_TTABLE) {
    lua_pop(H, 1);
    lua_newtable(H);
    lua_pushvalue(H, -1);
    lua_rawsetp(H, LUA_REGISTRYINDEX, &hf_refskey);
  }
  for (;;) {  /* after a wrap, skip 0 and serials still live */
    if (!++w->serial) w->serial = 1;
    if (lua_rawgeti(H, -1, (lua_Integer)w->serial) == LUA_TNIL) break;
    lua_pop(H, 1);
  }
  lua_pop(H, 1);
  lua_insert(H, -2);
  lua_rawseti(H, -2, (lua_Integer)w->serial);
  lua_pop(H, 1);
  w->nrefs++;
  return (hlua_Ref)w->tag << 32 | w->serial;
}

/* pushes game ref r's value (nil for 0) and returns its type; another world's or a released ref is refused */
int hf_ref(lua_State *H, hlua_World *w, hlua_Ref r) {
  if (!r) { lua_pushnil(H); return LUA_TNIL; }
  if (!HF_OURS(w, r)) luaL_error(H, "hlua: value belongs to another world");
  if (lua_rawgetp(H, LUA_REGISTRYINDEX, &hf_refskey) != LUA_TTABLE || lua_rawgeti(H, -1, (lua_Integer)(uint32_t)r) == LUA_TNIL)
    luaL_error(H, "hlua: invalid or released reference");
  lua_remove(H, -2);
  return lua_type(H, -1);
}

static void hf_push(lua_State *H, hlua_World *w, const hlua_Value *v) {
  switch (v->type) {
    case HLUA_NIL: lua_pushnil(H); break;
    case HLUA_BOOLEAN: lua_pushboolean(H, v->boolean != 0); break;
    case HLUA_INTEGER: lua_pushinteger(H, (lua_Integer)v->integer); break;
    case HLUA_NUMBER: lua_pushnumber(H, (lua_Number)v->number); break;
    case HLUA_STRING:
      if (!v->str && v->len) luaL_error(H, "hlua: string value without data");
      lua_pushlstring(H, v->str ? v->str : "", v->len);
      break;
    case HLUA_TABLE: case HLUA_FUNCTION:
      if (hf_ref(H, w, v->ref) != (v->type == HLUA_TABLE ? LUA_TTABLE : LUA_TFUNCTION))
        luaL_error(H, "hlua: invalid %s reference", v->type == HLUA_TABLE ? "table" : "function");
      break;
    case HLUA_THREAD:
      hf_ref(H, w, v->ref);
      if (!hb_toco(H, lua_gettop(H))) luaL_error(H, "hlua: invalid thread reference");
      break;
    default: luaL_error(H, "hlua: unknown value type %d", (int)v->type);
  }
}

/* 'anchors' (absolute) keeps result strings alive until the next call at this level */
static void hf_get(lua_State *H, hlua_World *w, int idx, int anchors, hlua_Value *v) {
  memset(v, 0, sizeof *v);
  switch (lua_type(H, idx)) {
    case LUA_TNIL: v->type = HLUA_NIL; break;
    case LUA_TBOOLEAN: v->type = HLUA_BOOLEAN; v->boolean = lua_toboolean(H, idx); break;
    case LUA_TNUMBER:
      if (lua_isinteger(H, idx)) { v->type = HLUA_INTEGER; v->integer = (int64_t)lua_tointeger(H, idx); }
      else { v->type = HLUA_NUMBER; v->number = (double)lua_tonumber(H, idx); }
      break;
    case LUA_TSTRING:
      v->type = HLUA_STRING;
      v->str = lua_tolstring(H, idx, &v->len);
      lua_pushvalue(H, idx);
      lua_rawseti(H, anchors, (lua_Integer)lua_rawlen(H, anchors) + 1);
      break;
    case LUA_TTABLE: case LUA_TFUNCTION:  /* a new ref owned by the game */
      lua_pushvalue(H, idx);
      v->ref = hf_mkref(H, w);
      v->type = lua_type(H, idx) == LUA_TTABLE ? HLUA_TABLE : HLUA_FUNCTION;
      break;
    case LUA_TUSERDATA:  /* H holds threads as thread proxies */
      if (!hb_toco(H, idx)) luaL_error(H, "hlua: cannot pass a userdata value");
      lua_pushvalue(H, idx);
      v->ref = hf_mkref(H, w);
      v->type = HLUA_THREAD;
      break;
    default: luaL_error(H, "hlua: cannot pass a %s value", luaL_typename(H, idx));
  }
}

/* fresh anchor table for nesting level w->depth, left on the stack */
static int hf_anchors(lua_State *H, hlua_World *w) {
  if (lua_getfield(H, LUA_REGISTRYINDEX, "hlua.anchors") != LUA_TTABLE) {
    lua_pop(H, 1);
    lua_newtable(H);
    lua_pushvalue(H, -1);
    lua_setfield(H, LUA_REGISTRYINDEX, "hlua.anchors");
  }
  lua_newtable(H);
  /* keep the previous table alive (in [0]) for this call: args may point into its strings */
  lua_rawgeti(H, -2, (lua_Integer)w->depth + 1);
  if (lua_istable(H, -1)) { lua_pushnil(H); lua_rawseti(H, -2, 0); }  /* don't chain older tables */
  lua_rawseti(H, -2, 0);
  lua_pushvalue(H, -1);
  lua_rawseti(H, -3, (lua_Integer)w->depth + 1);
  lua_remove(H, -2);
  return lua_gettop(H);
}

static int hf_call(lua_State *H) {
  HFfi *c = (HFfi *)lua_touserdata(H, 1);
  lua_State *L = c->sc ? c->sc->L : NULL;
  int anchors, base, i, n, st, t;
  lua_settop(H, 0);
  anchors = hf_anchors(H, c->w);
  if (!L) {  /* callref */
    if (hf_ref(H, c->w, c->ref) != LUA_TFUNCTION) return luaL_error(H, "hlua: not a function");
  } else {
  if (!lua_checkstack(L, 3)) return luaL_error(H, "hlua: stack overflow");
  base = lua_gettop(L);
  lua_pushcfunction(L, hf_export);
  lua_pushlightuserdata(L, (void *)c->name);
  st = lua_pcall(L, 1, 1, 0);
  if (st != LUA_OK) {
    hb_copyerror(L, -1, H);
    lua_settop(L, base);
    return lua_error(H);
  }
  t = lua_type(L, -1);
  if (t != LUA_TFUNCTION) {
    lua_settop(L, base);
    if (t == LUA_TNIL) return luaL_error(H, "no export '%s'", c->name);
    return luaL_error(H, "export '%s' is not a function", c->name);
  }
  hb_copy(c->w, L, -1, H);
  lua_settop(L, base);
  }
  luaL_checkstack(H, c->nargs + 2, "hlua: too many arguments");
  for (i = 0; i < c->nargs; i++) hf_push(H, c->w, &c->args[i]);
  lua_call(H, c->nargs, LUA_MULTRET);
  n = lua_gettop(H) - anchors;
  if (n > c->maxout) n = c->maxout;
  luaL_checkstack(H, 2, "hlua: stack overflow");
  for (i = 0; i < n; i++) { hf_get(H, c->w, anchors + 1 + i, anchors, &c->out[i]); c->n = i + 1; }
  return 0;
}

/* hlua_resume: like hf_call; the first value hb_resume leaves says whether the thread yielded */
static int hf_resume(lua_State *H) {
  HFfi *c = (HFfi *)lua_touserdata(H, 1);
  int anchors, i, n;
  lua_settop(H, 0);
  anchors = hf_anchors(H, c->w);
  hf_ref(H, c->w, c->ref);
  if (!hb_toco(H, anchors + 1)) return luaL_error(H, "hlua: not a thread");
  luaL_checkstack(H, c->nargs + 2, "hlua: too many arguments");
  for (i = 0; i < c->nargs; i++) hf_push(H, c->w, &c->args[i]);
  n = hb_resume(H, anchors + 1) - 1;
  c->res = lua_toboolean(H, anchors + 2);
  if (n > c->maxout) n = c->maxout;
  luaL_checkstack(H, 2, "hlua: stack overflow");
  for (i = 0; i < n; i++) { hf_get(H, c->w, anchors + 3 + i, anchors, &c->out[i]); c->n = i + 1; }
  return 0;
}

static int hf_costatus(lua_State *H) {
  HFfi *c = (HFfi *)lua_touserdata(H, 1);
  hf_ref(H, c->w, c->ref);
  if ((c->res = hb_costate(H, lua_gettop(H), c->w->cbthread)) < 0) return luaL_error(H, "hlua: not a thread");
  return 0;
}

/* host table at stack index 1, or a "not a table" error */
static void hf_table(lua_State *H, hlua_World *w, hlua_Ref r) {
  if (hf_ref(H, w, r) != LUA_TTABLE) luaL_error(H, "hlua: not a table");
}

static int hf_tnew(lua_State *H) {
  HFfi *c = (HFfi *)lua_touserdata(H, 1);
  lua_newtable(H);
  c->ref = hf_mkref(H, c->w);
  return 0;
}

static int hf_tget(lua_State *H) {
  HFfi *c = (HFfi *)lua_touserdata(H, 1);
  int anchors;
  lua_settop(H, 0);
  anchors = hf_anchors(H, c->w);
  hf_table(H, c->w, c->ref);
  hf_push(H, c->w, c->key);
  lua_rawget(H, -2);
  hf_get(H, c->w, lua_gettop(H), anchors, c->out);
  c->n = 1;
  return 0;
}

static int hf_tset(lua_State *H) {
  HFfi *c = (HFfi *)lua_touserdata(H, 1);
  lua_settop(H, 0);
  luaL_checkstack(H, 4, "hlua: stack overflow");
  hf_table(H, c->w, c->ref);
  hf_push(H, c->w, c->key);
  hf_push(H, c->w, c->val);
  lua_rawset(H, 1);
  return 0;
}

static int hf_tnext(lua_State *H) {
  HFfi *c = (HFfi *)lua_touserdata(H, 1);
  int top;
  lua_settop(H, 0);
  luaL_checkstack(H, 6, "hlua: stack overflow");
  hf_table(H, c->w, c->ref);
  hf_push(H, c->w, c->key);  /* before the anchors are replaced: the key may point into the old ones */
  hf_anchors(H, c->w);
  lua_insert(H, 2);    /* table, anchors, key */
  if ((c->res = lua_next(H, 1)) != 0) {
    top = lua_gettop(H);
    hf_get(H, c->w, top, 2, c->out);  /* value first: if it fails, the caller's key is untouched */
    hf_get(H, c->w, top - 1, 2, c->kout);
  }
  return 0;
}

static int hf_tlen(lua_State *H) {
  HFfi *c = (HFfi *)lua_touserdata(H, 1);
  hf_table(H, c->w, c->ref);
  c->len = (uint64_t)lua_rawlen(H, -1);
  return 0;
}

static int hf_fail(hlua_World *w, const char *msg) {
  hw_seterrc(w, msg);
  return HLUA_ERROR;
}

/* runs fn(H, req) protected on the host state; the one place that charges the shared C-call budget */
int hf_protect(hlua_World *w, lua_CFunction fn, void *c) {
  lua_State *H = w->H;
  int st;
  l_uint32 saved, n;
  unsigned savedw;
  hw_enter(w);
  if (hw_freeing(w, 0)) return HLUA_ERROR;  /* also keeps callbacks from running again (hf_cbtramp) */
  if (!lua_checkstack(H, 2)) return hf_fail(w, "hlua: stack overflow");
  /* continue the caller's C-call count (resolver, callbacks), as a proxy hop does: one LUAI_MAXCCALLS budget */
  saved = H->nCcalls;
  savedw = w->ccalls;
  n = (getCcalls(H) > w->ccalls ? getCcalls(H) : w->ccalls) + 1;
  if (n >= LUAI_MAXCCALLS - HB_HOPLEVELS) {
    hw_setcause(w, "hlua: call depth exceeded");
    return hf_fail(w, "hlua: call depth exceeded");
  }
  lua_pushcfunction(H, fn);
  lua_pushlightuserdata(H, c);
  H->nCcalls = (saved & HB_NNYMASK) | n;
  w->ccalls = n;  /* a nested hlua_load/hlua_call inherits it */
  w->depth++;  /* nested calls (callbacks) anchor at their own level */
  st = lua_pcall(H, 1, 0, 0);
  w->depth--;
  w->ccalls = savedw;
  H->nCcalls = saved;
  if (st != LUA_OK) {
    hw_seterrc(w, lua_type(H, -1) == LUA_TSTRING ? lua_tostring(H, -1) : "(error object is not a string)");
    lua_pop(H, 1);
    return HLUA_ERROR;
  }
  return hw_freeing(w, 0) ? HLUA_ERROR : HLUA_OK;  /* results would point into a world about to go */
}

static int hf_run(hlua_World *w, lua_CFunction fn, HFfi *c) {
  c->w = w;
  return hf_protect(w, fn, c);
}

/* c has sc/name or ref set; runs fn (hf_call, hf_resume) and fills out */
static int hf_exec(hlua_World *w, HFfi *c, lua_CFunction fn, const hlua_Value *args, int32_t nargs,
                   hlua_Value *out, int32_t maxout, int32_t *nout) {
  int st, i;
  if (nargs < 0 || (nargs > 0 && !args) || maxout < 0 || (maxout > 0 && !out))
    return hf_fail(w, "invalid arguments");
  c->args = args; c->nargs = nargs; c->out = out; c->maxout = maxout;
  st = hf_run(w, fn, c);
  if (st != HLUA_OK) for (i = 0; i < c->n; i++) hlua_release(w, out[i].ref);  /* refs the game never sees */
  else if (nout) *nout = c->n;
  return hw_freeing(w, 1) ? HLUA_ERROR : st;
}

int hlua_call(hlua_World *w, hlua_Script s, const char *exportname,
              const hlua_Value *args, int32_t nargs,
              hlua_Value *out, int32_t maxout, int32_t *nout) {
  HFfi c;
  if (nout) *nout = 0;
  if (!w) return HLUA_ERROR;
  memset(&c, 0, sizeof c);
  c.sc = hw_script(w, s);
  if (!c.sc) return hf_fail(w, "unknown script");
  if (!exportname) return hf_fail(w, "no export name");
  c.name = exportname;
  return hf_exec(w, &c, hf_call, args, nargs, out, maxout, nout);
}

int hlua_callref(hlua_World *w, hlua_Ref fn, const hlua_Value *args, int32_t nargs,
                 hlua_Value *out, int32_t maxout, int32_t *nout) {
  HFfi c;
  if (nout) *nout = 0;
  if (!w) return HLUA_ERROR;
  memset(&c, 0, sizeof c);
  c.ref = fn;
  return hf_exec(w, &c, hf_call, args, nargs, out, maxout, nout);
}

int hlua_resume(hlua_World *w, hlua_Ref co, const hlua_Value *args, int32_t nargs,
                hlua_Value *out, int32_t maxout, int32_t *nout) {
  HFfi c;
  int st;
  if (nout) *nout = 0;
  if (!w) return HLUA_ERROR;
  memset(&c, 0, sizeof c);
  c.ref = co;
  st = hf_exec(w, &c, hf_resume, args, nargs, out, maxout, nout);
  return st == HLUA_OK && c.res ? HLUA_YIELD : st;
}

int hlua_costatus(hlua_World *w, hlua_Ref co) {
  HFfi c;
  if (!w) return -1;
  memset(&c, 0, sizeof c);
  c.ref = co;
  return hf_run(w, hf_costatus, &c) == HLUA_OK ? c.res : -1;
}

hlua_Ref hlua_table_new(hlua_World *w) {
  HFfi c;
  if (!w) return 0;
  memset(&c, 0, sizeof c);
  if (hf_run(w, hf_tnew, &c) == HLUA_OK) return c.ref;
  hlua_release(w, c.ref);  /* minted, then the world started freeing: the game never sees it */
  return 0;
}

int hlua_table_get(hlua_World *w, hlua_Ref t, const hlua_Value *key, hlua_Value *out) {
  HFfi c;
  if (!w) return HLUA_ERROR;
  if (!key || !out) return hf_fail(w, "invalid arguments");
  memset(&c, 0, sizeof c);
  c.ref = t; c.key = key; c.out = out;
  if (hf_run(w, hf_tget, &c) == HLUA_OK) return HLUA_OK;
  if (c.n && (out->type == HLUA_TABLE || out->type == HLUA_FUNCTION || out->type == HLUA_THREAD)) hlua_release(w, out->ref);  /* late failure */
  return HLUA_ERROR;
}

int hlua_table_set(hlua_World *w, hlua_Ref t, const hlua_Value *key, const hlua_Value *val) {
  HFfi c;
  if (!w) return HLUA_ERROR;
  if (!key || !val) return hf_fail(w, "invalid arguments");
  memset(&c, 0, sizeof c);
  c.ref = t; c.key = key; c.val = val;
  return hf_run(w, hf_tset, &c);
}

int hlua_table_next(hlua_World *w, hlua_Ref t, hlua_Value *key, hlua_Value *val) {
  HFfi c;
  if (!w) return -1;
  if (!key || !val) return hf_fail(w, "invalid arguments"), -1;
  memset(&c, 0, sizeof c);
  c.ref = t; c.key = key; c.kout = key; c.out = val;
  val->type = HLUA_NIL;
  if (hf_run(w, hf_tnext, &c) == HLUA_OK) return c.res;
  if (val->type == HLUA_TABLE || val->type == HLUA_FUNCTION || val->type == HLUA_THREAD) hlua_release(w, val->ref);  /* key failed after value */
  return -1;
}

int hlua_table_len(hlua_World *w, hlua_Ref t, uint64_t *len) {
  HFfi c;
  if (!w) return HLUA_ERROR;
  if (!len) return hf_fail(w, "invalid arguments");
  memset(&c, 0, sizeof c);
  c.ref = t;
  if (hf_run(w, hf_tlen, &c) != HLUA_OK) return HLUA_ERROR;
  *len = c.len;
  return HLUA_OK;
}

void hlua_release(hlua_World *w, hlua_Ref r) {
  /* shortcut: a stale ref kept across 2^32 newer refs of the same world can alias a reused serial, upgrade to 64-bit serials if that ever matters */
  if (!w || !r || !HF_OURS(w, r)) return;  /* never another world's value */
  if (lua_rawgetp(w->H, LUA_REGISTRYINDEX, &hf_refskey) == LUA_TTABLE) {
    if (lua_rawgeti(w->H, -1, (lua_Integer)(uint32_t)r) != LUA_TNIL) {  /* only a live ref counts: double or unknown release changes nothing */
      lua_pushnil(w->H);
      lua_rawseti(w->H, -3, (lua_Integer)(uint32_t)r);  /* nil never inserts a key, nothing allocates */
      w->nrefs--;
    }
    lua_pop(w->H, 1);
  }
  lua_pop(w->H, 1);
}

uint64_t hlua_liverefs(hlua_World *w) { return w && !w->freeing ? w->nrefs : 0; }

/* ---- host callbacks (hlua_register) ---- */

/* protected in H: copy the script's args (one dedup map) and convert them; strings anchor at this level */
static int hf_cbargs(lua_State *H) {
  HFfi *c = (HFfi *)lua_touserdata(H, 1);
  int anchors, i;
  lua_settop(H, 0);
  anchors = hf_anchors(H, c->w);
  hb_copyn(c->w, c->from, 1, c->nargs, H);
  luaL_checkstack(H, 2, "hlua: stack overflow");
  for (i = 0; i < c->nargs; i++) { hf_get(H, c->w, anchors + 1 + i, anchors, &c->out[i]); c->n = i + 1; }
  return 0;
}

/* protected in H, right after the callback returned: its results onto H (refs raw, so hf_cbput can name a bad one) */
static int hf_cbget(lua_State *H) {
  HFfi *c = (HFfi *)lua_touserdata(H, 1);
  int i;
  lua_settop(H, 0);
  for (i = 0; i < c->nargs; i++)
    if (c->args[i].type == HLUA_TABLE || c->args[i].type == HLUA_FUNCTION) hf_ref(H, c->w, c->args[i].ref);
    else hf_push(H, c->w, &c->args[i]);
  return c->nargs;
}

/* protected in the script: the callback's results, already on H */
static int hf_cbput(lua_State *L) {
  HFfi *c = (HFfi *)lua_touserdata(L, 1);
  lua_State *H = c->w->H;
  int i, n = c->nargs, base = lua_gettop(H) - n;
  lua_pop(L, 1);
  for (i = 0; i < n; i++)
    if ((c->args[i].type == HLUA_TABLE || c->args[i].type == HLUA_FUNCTION) &&
        lua_type(H, base + 1 + i) != (c->args[i].type == HLUA_TABLE ? LUA_TTABLE : LUA_TFUNCTION))
      return luaL_error(L, "hlua: callback result %d: invalid reference", i + 1);
  hb_copyn(c->w, H, base + 1, n, L);
  return n;
}

/* the closure a script calls; upvalues: world, index into w->cbs, the entry's gen, its name */
static int hf_cbtramp(lua_State *L) {
  hlua_World *w = (hlua_World *)lua_touserdata(L, lua_upvalueindex(1));
  HCallback cb = w->cbs[lua_tointeger(L, lua_upvalueindex(2))];  /* copy: hlua_register may realloc */
  hlua_Value args[HLUA_MAXARGS], out[HLUA_MAXOUT];
  HFfi c;
  HScript *me;
  void *ud;
  int32_t nout = 0;
  int nargs = lua_gettop(L), st, i, base, cbtext = w->cbtext, yield;
  lua_State *cbthread = w->cbthread;
  unsigned savedw = w->ccalls;
  uint64_t mark = hb_charge_begin(w);
  lua_getallocf(L, &ud);
  me = (HScript *)ud;
  if (!cb.f || cb.gen != lua_tointeger(L, lua_upvalueindex(3)))  /* dead, or the slot now holds a newer callback */
    return luaL_error(L, "hlua: callback '%s' was unregistered", lua_tostring(L, lua_upvalueindex(4)));
  if (nargs > HLUA_MAXARGS) return luaL_error(L, "hlua: too many callback arguments");
  if (getCcalls(L) + 1 >= LUAI_MAXCCALLS - HB_HOPLEVELS) return luaL_error(L, "hlua: call depth exceeded");
  memset(&c, 0, sizeof c);
  c.from = L; c.nargs = nargs; c.out = args;
  w->ccalls = getCcalls(L) + 1;  /* the callback's hlua_* calls continue our C-call count */
  st = hf_run(w, hf_cbargs, &c);
  hb_charge_end(w, mark, me);  /* the caller pays for copying its args */
  lua_settop(L, nargs);  /* a failed copy may leave items on L */
  if (st != HLUA_OK) {
    for (i = 0; i < c.n; i++) hlua_release(w, args[i].ref);
    w->ccalls = savedw;
    lua_pushstring(L, hlua_lasterror(w));
    return lua_error(L);
  }
  hw_seterrc(w, "");  /* a stale error must not pass as the callback's; also clears cbtext */
  w->depth++;  /* its own hlua_* calls anchor above its args */
  w->cbthread = L;
  st = cb.f(cb.ud, w, me->id, args, nargs, out, HLUA_MAXOUT, &nout);
  w->cbthread = cbthread;
  w->depth--;
  w->ccalls = savedw;
  i = w->cbtext;  /* only this call's own hlua_seterror counts: errors of nested hlua_* calls must not reach the script */
  w->cbtext = cbtext;
  hb_charge_end(w, mark, NULL);  /* host work (the callback's own hlua_* calls, its results in H) stays host-paid, also inside a script fire */
  if (w->freeing) return luaL_error(L, HW_FREEING);  /* the callback freed the world: unwind the script */
  /* no Lua error was possible since cb.f started; from here on errors are raised in L only */
  yield = st == HLUA_YIELD;
  if (st != HLUA_OK && !yield) {
    lua_pushstring(L, i && *hlua_lasterror(w) ? hlua_lasterror(w) : "callback failed");
    return lua_error(L);
  }
  if (nout < 0 || nout > HLUA_MAXOUT) return luaL_error(L, "hlua: callback returned %d results", (int)nout);
  if (!lua_checkstack(w->H, nout + 2)) return luaL_error(L, "hlua: stack overflow");
  base = lua_gettop(w->H);
  c.args = out; c.nargs = nout;
  /* copy result strings into H before L can allocate: a __gc there may run the next callback, which may free them */
  lua_pushcfunction(w->H, hf_cbget);
  lua_pushlightuserdata(w->H, &c);
  st = lua_pcall(w->H, 1, LUA_MULTRET, 0);
  hb_charge_end(w, mark, NULL);
  if (st != LUA_OK) {
    char msg[128];
    snprintf(msg, sizeof msg, "%s", lua_type(w->H, -1) == LUA_TSTRING ? lua_tostring(w->H, -1) : "hlua: callback results");
    lua_settop(w->H, base);  /* restore H before any error is raised in L */
    return luaL_error(L, "%s", msg);
  }
  lua_pushcfunction(L, hf_cbput);
  lua_pushlightuserdata(L, &c);
  st = lua_pcall(L, 1, LUA_MULTRET, 0);
  lua_settop(w->H, base);  /* restore H before any error is raised in L */
  if (st != LUA_OK) return lua_error(L);
  /* all host-side work is done: the resume values become the results */
  return yield ? lua_yield(L, lua_gettop(L) - nargs) : lua_gettop(L) - nargs;
}

/* raw set of global name = trampoline: a script's _G metatable never sees it */
static void hf_setcb(lua_State *L, hlua_World *w, size_t i) {
  luaL_checkstack(L, 6, "hlua: stack overflow");
  lua_rawgeti(L, LUA_REGISTRYINDEX, LUA_RIDX_GLOBALS);
  lua_pushstring(L, w->cbs[i].name);
  lua_pushlightuserdata(L, w);
  lua_pushinteger(L, (lua_Integer)i);
  lua_pushinteger(L, w->cbs[i].gen);
  lua_pushstring(L, w->cbs[i].name);
  lua_pushcclosure(L, hf_cbtramp, 4);
  lua_rawset(L, -3);
  lua_pop(L, 1);
}

void hf_installall(lua_State *L, hlua_World *w) {
  size_t i;
  for (i = 0; i < w->ncbs; i++) if (w->cbs[i].global) hf_setcb(L, w, i);
}

static int hf_install(lua_State *L) {
  hf_setcb(L, (hlua_World *)lua_touserdata(L, 1), (size_t)lua_tointeger(L, 2));
  return 0;
}

/* raw global name = nil, only if it is still entry i's trampoline: globals the script set itself stay;
   a live global entry of that name is reinstalled in its place */
static int hf_uninstall(lua_State *L) {
  hlua_World *w = (hlua_World *)lua_touserdata(L, 1);
  lua_Integer i = lua_tointeger(L, 2);
  size_t j;
  lua_rawgeti(L, LUA_REGISTRYINDEX, LUA_RIDX_GLOBALS);
  lua_pushstring(L, w->cbs[i].name);
  lua_rawget(L, -2);
  if (lua_tocfunction(L, -1) != hf_cbtramp || !lua_getupvalue(L, -1, 2) || lua_tointeger(L, -1) != i) return 0;
  lua_pushstring(L, w->cbs[i].name);
  lua_pushnil(L);
  lua_rawset(L, 3);
  if (w->cbs[i].owner)  /* a per-script entry hid the still-live global of the same name: put it back */
    for (j = 0; j < w->ncbs; j++)
      if (w->cbs[j].f && w->cbs[j].global && strcmp(w->cbs[j].name, w->cbs[i].name) == 0) { hf_setcb(L, w, j); break; }
  return 0;
}

/* protected install (fn = hf_install) or uninstall of entry i in one script */
static int hf_installin(hlua_World *w, lua_State *L, size_t i, lua_CFunction fn) {
  int st;
  if (!lua_checkstack(L, 3)) return hf_fail(w, "hlua: stack overflow");
  lua_pushcfunction(L, fn);
  lua_pushlightuserdata(L, w);
  lua_pushinteger(L, (lua_Integer)i);
  w->depth++;  /* an allocation may run finalizers: their callbacks anchor above the caller's results */
  st = lua_pcall(L, 2, 0, 0);
  w->depth--;
  if (st != LUA_OK) {
    hf_fail(w, lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : "(error object is not a string)");
    lua_pop(L, 1);
    return HLUA_ERROR;
  }
  return HLUA_OK;
}

/* kill entry i: the trampoline never calls it again; its global goes from the scripts that still hold it */
static void hf_kill(hlua_World *w, size_t i) {
  HScript *sc = hw_script(w, w->cbs[i].owner);
  size_t s;
  w->cbs[i].f = NULL;
  if (sc) hf_installin(w, sc->L, i, hf_uninstall);  /* a failed removal is safe: the entry is dead */
  else if (w->cbs[i].global)
    for (s = 0; s < w->nscripts; s++) if (w->scripts[s]) hf_installin(w, w->scripts[s]->L, i, hf_uninstall);
  w->cbs[i].global = 0;
  free(w->cbs[i].name);  /* the slot is reused by hlua_register */
  w->cbs[i].name = NULL;
}

/* kills the live entries of scope s (0 = global) named name; returns how many */
static int hf_killname(hlua_World *w, hlua_Script s, const char *name) {
  size_t i;
  int n = 0;
  for (i = 0; i < w->ncbs; i++)
    if (w->cbs[i].f && w->cbs[i].owner == s && strcmp(w->cbs[i].name, name) == 0) { hf_kill(w, i); n++; }
  return n;
}

void hf_unloaded(hlua_World *w, hlua_Script s) {
  size_t i;
  for (i = 0; i < w->ncbs; i++)
    if (w->cbs[i].f && w->cbs[i].owner == s) { w->cbs[i].f = NULL; free(w->cbs[i].name); w->cbs[i].name = NULL; }
}

int hlua_unregister(hlua_World *w, hlua_Script s, const char *name) {
  char msg[128];
  if (!w || hw_freeing(w, 0)) return HLUA_ERROR;
  if (s && !hw_script(w, s)) return hf_fail(w, "unknown script");
  if (!name) return hf_fail(w, "no callback name");
  if (hf_killname(w, s, name)) return hw_freeing(w, 1) ? HLUA_ERROR : HLUA_OK;
  snprintf(msg, sizeof msg, "no callback named '%s'", name);
  return hf_fail(w, msg);
}

int hlua_register(hlua_World *w, hlua_Script s, const char *name, hlua_Callback f, void *ud) {
  HScript *sc = hw_script(w, s);
  HCallback *ncb;
  char *nm;
  size_t i, len;
  int st = HLUA_OK;
  if (!w || hw_freeing(w, 0)) return HLUA_ERROR;
  if ((s && !sc) || !f) return hf_fail(w, "unknown script or no callback");
  if (!name || !*name || strchr(name, '.')) return hf_fail(w, "callback name must be a plain global name");
  /* any failure from here on kills the old entry too: after HLUA_ERROR the host frees both f/ud */
  len = strlen(name) + 1;
  if (!(nm = (char *)malloc(len))) { hf_killname(w, s, name); return hf_fail(w, "not enough memory"); }
  memcpy(nm, name, len);
  ncb = (HCallback *)realloc(w->cbs, (w->ncbs + 1) * sizeof(HCallback));
  if (!ncb) { free(nm); hf_killname(w, s, name); return hf_fail(w, "not enough memory"); }
  w->cbs = ncb;
  hf_killname(w, s, name);  /* the new entry replaces it */
  for (i = 0; i < w->ncbs && w->cbs[i].f; i++) {}  /* reuse a dead slot; its old trampolines fail the gen check */
  if (i == w->ncbs) { w->ncbs++; w->cbs[i].gen = 0; }
  else w->cbs[i].gen++;
  w->cbs[i].name = nm;
  w->cbs[i].f = f;
  w->cbs[i].ud = ud;
  w->cbs[i].owner = s;
  w->cbs[i].global = s == 0;  /* remembered: every later hlua_load installs it */
  if (sc) st = hf_installin(w, sc->L, i, hf_install);
  else
    for (s = 0; s < w->nscripts && st == HLUA_OK; s++)
      if (w->scripts[s]) st = hf_installin(w, w->scripts[s]->L, i, hf_install);
  if (st != HLUA_OK) hf_kill(w, i);  /* all-or-nothing: on HLUA_ERROR the host may free ud */
  return hw_freeing(w, 1) ? HLUA_ERROR : st;
}
