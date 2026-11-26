/* hworld.c — world, script loading and the public hlua functions */
#include <stdlib.h>
#if defined(_MSC_VER)
#include <intrin.h>
#endif
#include <string.h>
#include "lauxlib.h"
#include "lualib.h"
#include "lstate.h"
#include "hlua_int.h"

static char *hw_strdup(const char *s) {
  size_t n = strlen(s) + 1;
  char *c = (char *)malloc(n);
  if (c) memcpy(c, s, n);
  return c;
}

/* withcause: the outermost failure path; outside resolver/callback code (ccalls == 0) only the host reads this, so append the cause scripts never saw */
static void hw_seterr(hlua_World *w, const char *msg, int withcause) {
  char *c = NULL;  /* copy first: msg may be w->lasterror */
  if (msg && withcause && !w->ccalls && *w->cause && strstr(msg, "hlua: could not load script '")) {  /* only that failure owns the cause: a caught one must not tag a later error */
    size_t n = strlen(msg) + strlen(w->cause) + 16;
    if ((c = (char *)malloc(n)) != NULL) snprintf(c, n, "%s (cause: %s)", msg, w->cause);
    *w->cause = 0;
  }
  if (!c) c = hw_strdup(msg ? msg : "");
  free(w->lasterror);
  w->lasterror = c;
  w->cbtext = 0;
}

void hw_seterrc(hlua_World *w, const char *msg) { hw_seterr(w, msg, 1); }

void hw_enter(hlua_World *w) {
  if (!w->ccalls) *w->cause = 0;  /* a cause belongs to one outermost call */
}

void hw_setcause(hlua_World *w, const char *msg) {
  size_t n = strlen(msg);
  if (n >= sizeof w->cause) {
    memcpy(w->cause, msg, sizeof w->cause - 1);
    memcpy(w->cause + sizeof w->cause - 4, "...", 4);  /* mark the cut */
  } else memcpy(w->cause, msg, n + 1);
}

HScript *hw_script(hlua_World *w, hlua_Script s) {
  if (!w || s == 0 || s > w->nscripts) return NULL;
  return w->scripts[s - 1];
}

HScript *hw_byname(hlua_World *w, const char *name) {
  size_t i;
  for (i = 0; i < w->nscripts; i++)
    if (w->scripts[i] && strcmp(w->scripts[i]->name, name) == 0) return w->scripts[i];
  return NULL;
}

/* Allocator enforcing policy.memory; ud is the HScript. */
static void *hw_alloc(void *ud, void *ptr, size_t osize, size_t nsize) {
  HScript *sc = (HScript *)ud;
  size_t old = ptr ? osize : 0;  /* ptr == NULL: osize is a type tag */
  void *np;
  if (nsize == 0) {
    free(ptr);
    sc->memused -= old;
    return NULL;
  }
  if (nsize > old && sc->policy.memory != 0 &&
      (sc->memused > sc->policy.memory ||
       nsize - old > sc->policy.memory - sc->memused))
    return NULL;
  if (nsize > old && sc == sc->w->capto &&
      (sc->memused > sc->w->capmax || nsize - old > sc->w->capmax - sc->memused))
    return NULL;  /* a copy into sc grew past 2x its source's limit (hbridge.c hb_copyn) */
  np = realloc(ptr, nsize);
  if (np == NULL) return nsize <= old ? ptr : NULL;  /* Lua assumes shrink never fails */
  sc->memused = sc->memused - old + nsize;
  if (nsize > old) sc->pending += (nsize - old) / HLUA_ALLOCSTEP;
  return np;
}

static void hw_freescript(HScript *sc) {
  if (sc->L) lua_close(sc->L);  /* scripts: hs_finpause gives each close-time finalizer a fresh budget */
  free(sc->name);
  free(sc);
}

/* process-wide: worlds may be created on several threads at once; 0 = tags exhausted (2^31 worlds on MSVC) */
static uint32_t hw_newtag(void) {
#if defined(_MSC_VER)
  static volatile long n;
  long t = _InterlockedIncrement(&n);
  return t > 0 ? (uint32_t)t : 0;
#else
  static uint32_t n;
  return __atomic_add_fetch(&n, 1, __ATOMIC_RELAXED);
#endif
}

hlua_World *hlua_world_new(void) {
  hlua_World *w = (hlua_World *)calloc(1, sizeof(hlua_World));
  if (!w) return NULL;
  if (!(w->tag = hw_newtag())) { free(w); return NULL; }
  w->nextid = 1;
  w->host = (HScript *)calloc(1, sizeof(HScript));
  if (!w->host) { free(w); return NULL; }
  w->host->w = w;
  w->host->name = hw_strdup("host");
  /* allocator ud = host HScript, so lua_getallocf identifies H like any script */
  w->H = w->host->L = lua_newstate(hw_alloc, w->host, luaL_makeseed(NULL));
  if (!w->H || !w->host->name) { hw_freescript(w->host); free(w); return NULL; }
  return w;
}

void hlua_world_free(hlua_World *w) {
  size_t i;
  if (!w) return;
  if (w->depth) { w->freeing = 1; return; }  /* inside a callback/resolver/finalizer: its frames still use the world; hw_freeing frees it */
  w->depth++;  /* a close-time finalizer's callback that frees the world again only marks it */
  for (i = 0; i < w->nscripts; i++) {
    HScript *sc = w->scripts[i];
    w->scripts[i] = NULL;  /* closing later scripts queues releases: owners must look gone */
    if (sc) hw_freescript(sc);
  }
  free(w->scripts);
  w->scripts = NULL;
  w->nscripts = 0;
  hw_freescript(w->host);
  free(w->pending);  /* every owner is closed: nothing left to release */
  free(w->pendidx);
  for (i = 0; i < w->ncbs; i++) free(w->cbs[i].name);
  free(w->cbs);
  free(w->lasterror);
  free(w);
}

int hw_freeing(hlua_World *w, int leaving) {
  if (!w->freeing) return 0;
  if (leaving && !w->depth) hlua_world_free(w);
  else hw_seterr(w, HW_FREEING, 0);
  return 1;
}

const char *hlua_lasterror(hlua_World *w) {
  return (w && w->lasterror) ? w->lasterror : "";
}

void hlua_seterror(hlua_World *w, const char *msg) {
  if (w) { hw_seterr(w, msg, 0); w->cbtext = 1; }
}

typedef struct HLoad { int libs, trusted; const char *name, *code; size_t len; hlua_World *w; } HLoad;

/* Runs protected: every allocation before the chunk runs can raise a memory error. */
static int hw_prepare(lua_State *L) {
  HLoad *ld = (HLoad *)lua_touserdata(L, 1);
  luaL_openselectedlibs(L, ld->libs, 0);
  hb_installco(L);
  if (!ld->trusted) {
    hw_applysafe(L);
    G(L)->showids = 1;  /* tostring/%p show ids, not host addresses */
  }
  lua_newtable(L);
  lua_setglobal(L, "exports");
  lua_newtable(L);
  lua_setglobal(L, "trustedonly");
  hx_install(L);
  if (ld->libs & HLUA_LIB_EVENTS) he_install(L);
  hf_installall(L, ld->w);  /* before the chunk runs */
  lua_pushfstring(L, "=%s", ld->name);  /* chunkname */
  if (luaL_loadbufferx(L, ld->code, ld->len, lua_tostring(L, -1), "t") != LUA_OK)
    return lua_error(L);
  return 1;
}

static hlua_Script hw_fail(hlua_World *w, HScript *sc, const char *msg) {
  char *e;
  hw_seterr(w, msg, 1);  /* copy before the state (owner of msg) is closed */
  e = w->lasterror;  /* close-time finalizer callbacks reset lasterror: put it back after */
  w->lasterror = NULL;
  w->depth++;  /* close-time finalizer callbacks anchor above the caller's results */
  hw_freescript(sc);
  w->depth--;
  free(w->lasterror);
  w->lasterror = e;
  return 0;
}

hlua_Script hlua_load(hlua_World *w, const char *name, const char *code,
                      size_t len, const hlua_Policy *p) {
  static const hlua_Policy safe = {HLUA_LIBS_SAFE, 0, 0, 0};
  HScript *sc, **ns;
  HLoad ld;
  lua_State *L;
  l_uint32 saved;
  const char *msg;
  int st;
  if (!w) return 0;
  hw_enter(w);
  if (hw_freeing(w, 0)) return 0;
  if (!name || !*name) { hw_seterr(w, "script name must not be empty", 0); return 0; }
  /* "host" is the source handlers see for host-fired events: a script with that name could fake them */
  if (!strcmp(name, "host")) { hw_seterr(w, "script name 'host' is reserved", 0); return 0; }
  if (!code && len > 0) { hw_seterr(w, "no code", 0); return 0; }
  if (hw_byname(w, name)) {  /* text built outside H: unprotected, H may be at its memory cap */
    size_t n = strlen(name) + 32;
    char *m = (char *)malloc(n);
    if (m) snprintf(m, n, "script '%s' already loaded", name);
    hw_seterr(w, m ? m : "not enough memory", 0);
    free(m);
    return 0;
  }
  if (!p) p = &safe;
  sc = (HScript *)calloc(1, sizeof(HScript));
  if (!sc) { hw_seterr(w, "not enough memory", 0); return 0; }
  sc->w = w;
  sc->policy = *p;
  sc->name = hw_strdup(name);
  if (!sc->name) return hw_fail(w, sc, "not enough memory");
  L = sc->L = lua_newstate(hw_alloc, sc, luaL_makeseed(NULL));
  if (!L) return hw_fail(w, sc, "not enough memory");
  lua_sethook(L, hw_hook, LUA_MASKCOUNT, HLUA_HOOKSTEP);  /* every script: limits may be set later */
  G(L)->finpause = hs_finpause;
  G(L)->arm = hs_arm;
  ns = (HScript **)realloc(w->scripts, (w->nscripts + 1) * sizeof(HScript *));
  if (!ns) return hw_fail(w, sc, "not enough memory");
  w->scripts = ns;
  /* id and slot before the chunk runs: a loading script must never look like the host (id 0) */
  sc->id = w->nextid++;
  /* shortcut: a failed load leaves one NULL slot for good (ids are never reused), bounded by the per-caller negative cache in hx_find; upgrade with an id->slot map */
  w->scripts[w->nscripts++] = sc;  /* slot index == id - 1 */
  ld.libs = (int)(p->libs & (HLUA_LIBS_ALL & ~HLUA_LIB_TRUSTED));
  if (!(p->libs & HLUA_LIB_TRUSTED))
    ld.libs &= ~(HLUA_LIB_PACKAGE | HLUA_LIB_DEBUG | HLUA_LIB_IO);
  ld.trusted = (p->libs & HLUA_LIB_TRUSTED) != 0;
  ld.name = name;
  ld.code = code ? code : "";
  ld.len = len;
  ld.w = w;
  lua_pushcfunction(L, hw_prepare);  /* no allocation: light C function */
  lua_pushlightuserdata(L, &ld);
  if (lua_pcall(L, 1, 1, 0) != LUA_OK) goto err;
  sc->loading = 1;
  saved = L->nCcalls;
  if (w->ccalls) L->nCcalls = (saved & HB_NNYMASK) | w->ccalls;  /* resolver load: caller's count (hx_find) */
  w->depth++;  /* callbacks of the chunk anchor above the caller's results */
  st = hs_pcall(sc, L, 0, 0);
  w->depth--;
  L->nCcalls = saved;
  sc->loading = 0;
  if (st != LUA_OK) goto err;
  w->scriptsgen++;
  return hw_freeing(w, 1) ? 0 : sc->id;
err:
  /* lua_tostring on a non-string converts in place (allocates, unprotected) */
  msg = lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : NULL;
  w->scripts[sc->id - 1] = NULL;  /* as hlua_unload: the id stays used */
  hw_fail(w, sc, msg ? msg : "(error object is not a string)");
  hw_freeing(w, 1);
  return 0;
}

const char *hlua_scriptname(hlua_World *w, hlua_Script s) {
  HScript *sc = hw_script(w, s);
  return sc && !hw_freeing(w, 0) ? sc->name : NULL;
}

hlua_Script hlua_script(hlua_World *w, const char *name) {
  HScript *sc = (w && name) ? hw_byname(w, name) : NULL;
  return sc && !sc->loading && !hw_freeing(w, 0) ? sc->id : 0;
}

int hlua_unload(hlua_World *w, hlua_Script s) {
  HScript *sc = hw_script(w, s);
  if (w && hw_freeing(w, 0)) return HLUA_ERROR;
  if (!sc) { if (w) hw_seterr(w, "unknown script", 0); return HLUA_ERROR; }
  if (hs_busy(sc)) {  /* freeing it under its own frames is a use-after-free */ hw_seterr(w, "script is running", 0); return HLUA_ERROR; }
  w->scripts[s - 1] = NULL;
  w->scriptsgen++;
  hf_unloaded(w, s);
  w->depth++;  /* close-time finalizer callbacks anchor above the caller's results */
  hw_freescript(sc);
  w->depth--;
  return hw_freeing(w, 1) ? HLUA_ERROR : HLUA_OK;
}

int hlua_policy(hlua_World *w, hlua_Script s, const hlua_Policy *p) {
  HScript *sc = w && s == 0 ? w->host : hw_script(w, s);
  if (w && hw_freeing(w, 0)) return HLUA_ERROR;
  if (!sc || !p) { if (w) hw_seterr(w, "unknown script or no policy", 0); return HLUA_ERROR; }
  sc->policy.memory = p->memory;  /* libs are fixed at load */
  if (sc == w->host) return HLUA_OK;  /* the host state runs no metered code: memory only */
  sc->policy.steps_per_frame = p->steps_per_frame;
  sc->policy.steps_per_call = p->steps_per_call;
  return HLUA_OK;
}

int hlua_usage(hlua_World *w, hlua_Script s, uint64_t *memory,
               uint64_t *steps_this_frame) {
  HScript *sc = w && s == 0 ? w->host : hw_script(w, s);
  if (w && hw_freeing(w, 0)) return HLUA_ERROR;
  if (!sc) { if (w) hw_seterr(w, "unknown script", 0); return HLUA_ERROR; }
  if (memory) *memory = sc->memused;
  if (steps_this_frame) *steps_this_frame = sc == w->host ? 0 : sc->steps_frame + sc->pending;
  return HLUA_OK;
}

lua_State *hlua_state(hlua_World *w, hlua_Script s) {
  HScript *sc = hw_script(w, s);
  return sc && !hw_freeing(w, 0) ? sc->L : NULL;
}

void hlua_world_resolver(hlua_World *w, hlua_Resolver f, void *ud) {
  if (!w || hw_freeing(w, 0)) return;
  w->resolver = f;
  w->resolver_ud = ud;
}

/* Protected: walks globals with raw gets along "a.b.c", raw-sets the last key to nil. */
static int hw_remove(lua_State *L) {
  const char *path = (const char *)lua_touserdata(L, 1), *k = path, *dot;
  lua_pushglobaltable(L);
  while ((dot = strchr(k, '.')) != NULL) {
    lua_pushlstring(L, k, (size_t)(dot - k));
    if (lua_rawget(L, -2) != LUA_TTABLE) {
      lua_pushlstring(L, path, (size_t)(dot - path));
      return luaL_error(L, "not a table: %s", lua_tostring(L, -1));
    }
    lua_remove(L, -2);
    k = dot + 1;
  }
  lua_pushstring(L, k);
  lua_pushnil(L);
  lua_rawset(L, -3);
  return 0;
}

int hlua_remove(hlua_World *w, hlua_Script s, const char *path) {
  HScript *sc = hw_script(w, s);
  lua_State *L;
  int st;
  if (w && hw_freeing(w, 0)) return HLUA_ERROR;
  if (!sc || !path) { if (w) hw_seterr(w, "unknown script or no path", 0); return HLUA_ERROR; }
  L = sc->L;
  lua_pushcfunction(L, hw_remove);
  lua_pushlightuserdata(L, (void *)path);
  w->depth++;  /* an allocation may run finalizers: their callbacks anchor above the caller's results */
  st = lua_pcall(L, 1, 0, 0);
  w->depth--;
  if (st != LUA_OK) {
    hw_seterr(w, lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : "(error object is not a string)", 0);
    lua_pop(L, 1);
  }
  return hw_freeing(w, 1) || st != LUA_OK ? HLUA_ERROR : HLUA_OK;
}

