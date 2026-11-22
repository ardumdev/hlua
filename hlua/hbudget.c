/* hbudget.c — step budgets per frame and per call */
#include "lauxlib.h"
#include "lstate.h"
#include "lgc.h"
#include "hlua_int.h"

#define MSG_FRAME "hlua: step budget exhausted"
#define MSG_CALL  "hlua: call step limit exceeded"

void hw_hook(lua_State *L, lua_Debug *ar) {
  void *ud;
  HScript *hs;
  uint64_t n;
  (void)ar;
  lua_getallocf(L, &ud);
  hs = (HScript *)ud;
  n = (uint64_t)lua_gethookcount(L) + hs->pending;
  hs->pending = 0;
  hs->steps_frame += n;
  hs->steps_call += n;
  if (hs->policy.steps_per_frame && hs->steps_frame > hs->policy.steps_per_frame)
    hs->exhausted = hs->killed = 1;
  if (hs->policy.steps_per_call && hs->steps_call > hs->policy.steps_per_call)
    hs->killed = 1;
  if (hs->killed) {
    /* sticky: every next instruction of this thread raises again, so pcall can't swallow it */
    lua_sethook(L, hw_hook, LUA_MASKCOUNT, 1);
    luaL_error(L, hs->exhausted ? MSG_FRAME : MSG_CALL);
  }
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
  lua_pushliteral(L, MSG_FRAME);
  return lua_error(L);
}

int hs_pcall(HScript *hs, lua_State *L, int nargs, int nresults) {
  int status;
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
  hs->running--;
  if (hs->running == 0 && hs->killed && !hs->exhausted) hs_unkill(hs);
  return status;
}

void hlua_world_tick(hlua_World *w) {
  size_t i;
  if (!w) return;
  for (i = 0; i < w->nscripts; i++) {
    HScript *hs = w->scripts[i];
    if (!hs) continue;
    hs->steps_frame = 0;
    hs->exhausted = 0;
    if (hs->running == 0) {
      hs->steps_call = 0;
      hs_unkill(hs);
      /* run the finalizers deferred while out of budget (before hb_release: proxies queue there) */
      if (hs->deferred) { hs->deferred = 0; lua_gc(hs->L, LUA_GCCOLLECT); }
    }
  }
  hb_release(w);
}
