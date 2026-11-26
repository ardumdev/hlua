/* hlua_int.h — internal structs shared by hlua sources and white-box tests */
#ifndef hlua_int_h
#define hlua_int_h
#include "hlua.h"

#define HB_HOPPOOL 4  /* finished hop threads kept per script for reuse (hbridge.c) */

typedef struct HScript {
  hlua_World *w;
  hlua_Script id;
  char *name;
  lua_State *L;
  hlua_Policy policy;
  size_t memused;
  int running;          /* nested entries via hs_pcall */
  /* pending: alloc charge not yet seen by the hook. Work done in H is paid by the script that caused it; host
     callbacks, host fires and the resolver are host-paid: bracket each with hb_charge_begin/hb_charge_end */
  uint64_t steps_frame, steps_call, pending;
  int exhausted, killed;
  int deferred;         /* finalizers waited for budget (hs_finpause); the next tick runs them */
  int loading;          /* top-level chunk is running in hlua_load */
  int pinned;           /* cross-script copies still reading L (hb_proxycall, hx_index, hlua_call's export) */
  int hops[HB_HOPPOOL], nhops;  /* registry refs of finished, reset hop threads; gone with L on unload */
} HScript;

#if !defined(HLUA_HOOKSTEP)
#define HLUA_HOOKSTEP 1000   /* VM instructions per count-hook call */
#endif
#if !defined(HLUA_ALLOCSTEP)
#define HLUA_ALLOCSTEP 64    /* allocated bytes charged as one step */
#endif

/* close: a hop's thread whose __close waits for budget; count: collected proxies of ref (hbridge.c hb_unanchor),
   0 for a hop's own thread ref (plain unref) */
typedef struct HRelease { hlua_Script owner; int ref, close; lua_Integer count; } HRelease;
#define HE_MAXNEST 8  /* hlua_fire nesting (hevents.c) */
#define HE_MAXSUBS 64  /* handlers per script per event (hevents.c): bounds the host work one script adds to a fire */
/* an event being fired: fields = H registry ref of its table; owner = script whose handler runs (0: none yet) */
typedef struct HEvent { const char *name; int fields; const char *const *writable; int32_t nwritable; hlua_Script owner; } HEvent;
typedef struct HCallback { char *name; hlua_Callback f; void *ud; int global; hlua_Script owner; lua_Integer gen; } HCallback;  /* f == NULL: dead (unregistered/replaced/unloaded), name freed, slot reusable; owner 0 = global; gen counts reuses of the slot */

struct hlua_World {
  HScript **scripts;    /* indexed by id - 1; NULL once unloaded */
  size_t nscripts;
  hlua_Script nextid;
  lua_State *H;         /* private host state */
  HScript *host;        /* owner of H: id 0, name "host"; only policy.memory applies (hlua_policy(w, 0, p)) */
  HRelease *pending;    /* refs of collected proxies, released by hlua_world_tick */
  size_t npending, nreleased;
  size_t *pendidx, pendcap, pendused;  /* hbridge.c: open-addressing index of proxy entries (entry + 1, 0 empty; stale ones fail the check) */
  char *lasterror;
  char cause[256];      /* host-only: hlua's own safety error behind a generic 'could not load script'; set only by hw_setcause, attached by hw_seterrc */
  hlua_Resolver resolver;
  void *resolver_ud;
  int depth;            /* hlua_* call nesting (callbacks); indexes result-string anchors */
  unsigned ccalls;      /* C-call count nested hlua_* calls start from (resolver, callbacks); 0 outside them */
  HCallback *cbs;       /* hlua_register entries; the index is the trampoline's upvalue; dead ones (f == NULL, name freed) are reused by hlua_register, gen tells old trampolines apart */
  size_t ncbs;
  int cbtext;           /* lasterror holds text the running callback set with hlua_seterror; any hlua error clears it */
  uint32_t scriptsgen;  /* bumped when a script loads or unloads: a failed resolve is remembered for one generation (hx_find) */
  uint32_t tag;         /* process-unique, high 32 bits of every hlua_Ref this world hands out */
  uint32_t serial;      /* last ref serial handed out (low 32 bits of a hlua_Ref; hffi.c hf_mkref) */
  uint32_t nrefs;       /* live game refs: hf_mkref up, hlua_release down */
  int freeing;          /* hlua_world_free ran while in use: calls are refused, the outermost entry frees it on its way out */
  HScript *capto;       /* hbridge.c: while a copy runs, this destination's memused may not pass capmax */
  size_t capmax;        /* memused at the copy's start + 2x the source's memory limit */
  lua_State *cbthread;  /* the script thread whose host callback is running (hlua_costatus: HLUA_CO_RUNNING) */
  HEvent events[HE_MAXNEST];  /* hevents.c: events being fired, innermost last */
  int nevents;
};

/* a mark of H's unbilled work; hb_charge_end moves the work since the mark to payer (NULL: host-paid, dropped) */
static inline uint64_t hb_charge_begin(hlua_World *w) { return w->host->pending; }
static inline void hb_charge_end(hlua_World *w, uint64_t mark, HScript *payer) {
  if (payer) payer->pending += w->host->pending - mark;
  w->host->pending = mark;
}

HScript *hw_script(hlua_World *w, hlua_Script s);
HScript *hw_byname(hlua_World *w, const char *name);  /* NULL if not loaded */
void hw_seterrc(hlua_World *w, const char *msg);  /* hlua_seterror plus the host-only cause; outermost failure paths only */
void hw_enter(hlua_World *w);  /* every outermost entry point: drops a previous call's cause */
#define HW_NOLOAD "hlua: could not load script '%s'"  /* the only text a script sees when a resolver fails */
void hw_setcause(hlua_World *w, const char *msg);  /* hlua-authored text only; truncation ends in "..." */
#define HW_FREEING "hlua: world is being freed"
int hw_freeing(hlua_World *w, int leaving);  /* 1: refused (error set); leaving the outermost entry it frees w: don't touch it then */
void hx_install(lua_State *L);  /* hexports.c: global read-only 'scripts' */
void he_install(lua_State *L);  /* hevents.c: globals subscribe/unsubscribe */
void hw_applysafe(lua_State *L);  /* hsafe.c: strip/wrap unsafe library functions */
void hw_hook(lua_State *L, lua_Debug *ar);  /* hbudget.c: step metering count hook */
void hs_settle(lua_State *L, uint64_t n);  /* counts n steps plus pending; past a budget raises the hook's error */
int hs_over(HScript *hs);  /* steps counted plus pending are past a budget */
int hs_pcall(HScript *hs, lua_State *L, int nargs, int nresults);  /* metered entry */
int hs_busy(HScript *hs);  /* "script is running": unload/collect would free or reset it under its own frames */
unsigned hs_ccalls(lua_State *L, hlua_World *w);  /* nCcalls to apply for work run from a callback: max(L's count, w->ccalls) */
int hs_finpause(lua_State *L);  /* G(L)->finpause gate: defer finalizers while out of budget */
void hs_arm(lua_State *L);  /* G(L)->arm: a thread of a killed script runs again, raise at its next instruction */

/* hbridge.c: copy a value of 'from' onto 'to'. Runs in a protected call of 'to'
   (errors are raised there); never raises or runs metamethods in 'from', but a
   failed copy may leave items on 'from''s stack: the caller restores its top.
   Both states must be world-owned (allocator ud is an HScript): plain states crash. */
#define HB_MAXNEST 100
#define HB_NNYMASK 0xffff0000  /* non-yieldable count bits of nCcalls (lstate.h: yieldable, getCcalls) */
#if !defined(HX_RESOLVESTEP)
#define HX_RESOLVESTEP 1000  /* steps a script pays per resolver attempt */
#endif
#define HX_MAXLOADS 64  /* nested resolver loads; the shared C-call budget, not this, bounds native stack */
#define HB_HOPLEVELS 3  /* C levels a hop adds in the owner: hs_pcall, hb_trampoline, lua_call */
void hb_copy(hlua_World *w, lua_State *from, int idx, lua_State *to);
void hb_copyn(hlua_World *w, lua_State *from, int idx, int n, lua_State *to);  /* n values, one dedup map */
void hb_copyerror(lua_State *from, int idx, lua_State *to);  /* always pushes a string */
int hb_copyproxy(hlua_World *w, lua_State *from, int idx, lua_State *to);  /* a function or thread: the original or a proxy */
struct HProxy *hb_toco(lua_State *L, int idx);  /* a thread proxy (H holds threads as these), else NULL */
int hb_costate(lua_State *L, int idx, lua_State *running);  /* HLUA_CO_* of the thread proxy at idx, -1 if none */
int hb_callop(lua_State *L, int idx, lua_CFunction op);  /* call the function proxy at idx through op in its owner */
int hb_resume(lua_State *L, int idx);  /* resume the thread proxy at idx with the values above it; leaves yielded, results */
void hb_installco(lua_State *L);  /* coroutine.resume/status/close also take thread proxies (any script with the coroutine lib) */
void hb_release(hlua_World *w);  /* unref pending proxy targets in their owners */
void hf_installall(lua_State *L, hlua_World *w);  /* hffi.c: s == 0 callbacks into a loading script (protected) */
void hf_unloaded(hlua_World *w, hlua_Script s);  /* hffi.c: kill script s's own callback entries */
int hf_protect(hlua_World *w, lua_CFunction fn, void *ud);  /* hffi.c: an outermost-entry protected call in H (see hf_run) */
int hf_ref(lua_State *H, hlua_World *w, hlua_Ref r);  /* hffi.c: push game ref r's value (nil for 0), refuse foreign/stale ones */
#define HF_OURS(w, r) ((uint32_t)((r) >> 32) == (w)->tag)
#endif
