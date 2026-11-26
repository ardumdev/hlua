/* hbudget.c — step budgets per frame and per call */
#include "lauxlib.h"
#include "lstate.h"
#include "lgc.h"
#include "hlua_int.h"

#define MSG_FRAME "hlua: step budget exhausted"
#define MSG_CALL  "hlua: call step limit exceeded"

/* G(L)->arm: a thread runs again only through lua_resume or lua_closethread, and a resumer or closer only
   gets control back when one of them returns; arming it there makes every thread of a killed script raise at
   its next instruction, else coroutine.resume/wrap/close could catch the kill and run on. O(1) per switch */
void hs_arm(lua_State *L) {
  if (((HScript *)G(L)->ud)->killed) lua_sethook(L, hw_hook, LUA_MASKCOUNT, 1);
}

int hs_over(HScript *hs) {
  return (hs->policy.steps_per_frame && hs->steps_frame + hs->pending > hs->policy.steps_per_frame) ||
         (hs->policy.steps_per_call && hs->steps_call + hs->pending > hs->policy.steps_per_call);
}

void hw_hook(lua_State *L, lua_Debug *ar) {
  (void)ar;
  hs_settle(L, (uint64_t)lua_gethookcount(L));
}

void hs_settle(lua_State *L, uint64_t n) {
  void *ud;
  HScript *hs;
  lua_getallocf(L, &ud);
  hs = (HScript *)ud;
  n += hs->pending;
  hs->pending = 0;
  hs->steps_frame += n;
  hs->steps_call += n;
  if (hs->policy.steps_per_frame && hs->steps_frame > hs->policy.steps_per_frame)
    hs->exhausted = hs->killed = 1;
  if (hs->policy.steps_per_call && hs->steps_call > hs->policy.steps_per_call)
    hs->killed = 1;
  if (hs->killed) {
    /* sticky: every next instruction raises again, so pcall can't swallow it */
    lua_sethook(L, hw_hook, LUA_MASKCOUNT, 1);
    lua_sethook(mainthread(G(L)), hw_hook, LUA_MASKCOUNT, 1);  /* others are armed by hs_arm */
    luaL_error(L, hs->exhausted ? MSG_FRAME : MSG_CALL);
  }
  if (lua_gethookcount(L) != HLUA_HOOKSTEP)  /* a coroutine armed by an earlier kill */
    lua_sethook(L, hw_hook, LUA_MASKCOUNT, HLUA_HOOKSTEP);
}

/* its frames are on the C stack: a call into it, its load, or one of its finalizers (GCTM sets GCSTPGC
   while a __gc runs, whatever started the GC: collect, tick or an allocation in any hlua_* call);
   or a copy still reads its state while another script's finalizer may run */
int hs_busy(HScript *hs) {
  return hs->running > 0 || hs->loading || hs->pinned || (G(hs->L)->gcstp & GCSTPGC);
}

/* nCcalls for work run in L from a callback: continue the callback's count, never lower a busy L's own */
unsigned hs_ccalls(lua_State *L, hlua_World *w) {
  l_uint32 n = getCcalls(L);
  return (L->nCcalls & HB_NNYMASK) | (n > w->ccalls ? n : w->ccalls);
}

static void hs_unkill(HScript *hs) {
  hs->killed = 0;
  lua_sethook(hs->L, hw_hook, LUA_MASKCOUNT, HLUA_HOOKSTEP);
}

/* G(L)->finpause: a finalizer due while the script is out of budget would fail at once, so it
   waits in the queue for the next tick; at close nothing can wait, so each one gets a fresh budget */
int hs_finpause(lua_State *L) {
  HScript *hs = (HScript *)G(L)->ud;
  if (G(L)->gcstp & GCSTPCLS) {
    hs->steps_frame = hs->steps_call = 0;
    hs->exhausted = 0;
    hs_unkill(hs);
    return 0;
  }
  if (hs->killed || hs->exhausted ||
      (hs->policy.steps_per_call && hs->steps_call > hs->policy.steps_per_call))
    return hs->deferred = 1;
  return 0;
}

static int hs_failfast(lua_State *L) {
  lua_pushstring(L, ((HScript *)G(L)->ud)->exhausted ? MSG_FRAME : MSG_CALL);
  return lua_error(L);
}

int hs_pcall(HScript *hs, lua_State *L, int nargs, int nresults) {
  int status, base = lua_gettop(L) - nargs - 1;
  if (hs->exhausted) {
    lua_pop(L, nargs + 1);
    /* pushing the message may allocate: raise it protected so a full heap can't panic */
    lua_pushcfunction(L, hs_failfast);
    return lua_pcall(L, 0, 0, 0);
  }
  if (hs->running == 0) {
    hs->steps_call = 0;
    /* a kill raised outside hs_pcall (finalizer at tick, load or hb_release) left the count-1 hook armed */
    if (hs->killed) hs_unkill(hs);
  }
  hs->running++;
  status = lua_pcall(L, nargs, nresults, 0);
  /* killed but OK: a C function caught the kill (pcall, a tail-called coroutine.resume) and no instruction was left to raise it */
  if (status == LUA_OK && hs->killed) {
    lua_settop(L, base);
    lua_pushcfunction(L, hs_failfast);
    status = lua_pcall(L, 0, 0, 0);
  }
  hs->running--;
  if (hs->running == 0 && hs->killed && !hs->exhausted) hs_unkill(hs);
  return status;
}

int hlua_collect(hlua_World *w, hlua_Script s) {
  HScript *hs = hw_script(w, s);
  l_uint32 saved;
  if (!w) return HLUA_ERROR;
  hw_enter(w);
  if (hw_freeing(w, 0)) return HLUA_ERROR;
  if (!hs) { hw_seterrc(w, "unknown script"); return HLUA_ERROR; }
  /* never under s's own frames; checked before any budget state is reset (a finalizer must not refresh it) */
  if (hs_busy(hs)) { hw_seterrc(w, "script is running"); return HLUA_ERROR; }
  /* finalizers get a fresh call budget, as at tick; out of frame budget, hs_finpause defers them */
  hs->steps_call = 0;
  if (hs->killed) hs_unkill(hs);
  hs->deferred = 0;
  saved = hs->L->nCcalls;
  if (w->ccalls) hs->L->nCcalls = hs_ccalls(hs->L, w);
  w->depth++;  /* callbacks run by finalizers anchor above the caller's results */
  lua_gc(hs->L, LUA_GCCOLLECT);
  w->depth--;
  hs->L->nCcalls = saved;
  if (hs->killed && !hs->exhausted) hs_unkill(hs);
  return hw_freeing(w, 1) ? HLUA_ERROR : HLUA_OK;
}

void hlua_world_tick(hlua_World *w) {
  size_t i;
  if (!w || hw_freeing(w, 0)) return;
  w->depth++;  /* finalizer callbacks anchor above the host's last results */
  for (i = 0; i < w->nscripts; i++) {
    HScript *hs = w->scripts[i];
    if (!hs) continue;
    hs->steps_frame = 0;
    hs->exhausted = 0;
    if (!hs_busy(hs)) {  /* a finalizer (or a pinned copy) keeps its call budget and kill */
      hs->steps_call = 0;
      hs_unkill(hs);
      /* run the finalizers deferred while out of budget (before hb_release: proxies queue there) */
      if (hs->deferred) {
        l_uint32 saved = hs->L->nCcalls;
        hs->deferred = 0;
        if (w->ccalls) hs->L->nCcalls = hs_ccalls(hs->L, w);
        lua_gc(hs->L, LUA_GCCOLLECT);
        hs->L->nCcalls = saved;
      }
    }
  }
  hb_release(w);
  w->depth--;
  hw_freeing(w, 1);
}
