/* hlua_int.h — internal structs shared by hlua sources and white-box tests */
#ifndef hlua_int_h
#define hlua_int_h
#include "hlua.h"

typedef struct HScript {
  hlua_World *w;
  hlua_Script id;
  char *name;
  lua_State *L;
  hlua_Policy policy;
  size_t memused;
  int running;          /* nested entries via hs_pcall */
  uint64_t steps_frame, steps_call, pending;  /* pending: alloc charge not yet seen by the hook */
  int exhausted, killed;
  int deferred;         /* finalizers waited for budget (hs_finpause); the next tick runs them */
  int loading;          /* top-level chunk is running in hlua_load */
} HScript;

#if !defined(HLUA_HOOKSTEP)
#define HLUA_HOOKSTEP 1000   /* VM instructions per count-hook call */
#endif
#if !defined(HLUA_ALLOCSTEP)
#define HLUA_ALLOCSTEP 64    /* allocated bytes charged as one step */
#endif

typedef struct HRelease { hlua_Script owner; int ref; } HRelease;
typedef struct HCallback { char *name; hlua_Callback f; void *ud; int global; hlua_Script owner; lua_Integer gen; } HCallback;  /* f == NULL: dead (unregistered/replaced/unloaded), name freed, slot reusable; owner 0 = global; gen counts reuses of the slot */

struct hlua_World {
  HScript **scripts;    /* indexed by id - 1; NULL once unloaded */
  size_t nscripts;
  hlua_Script nextid;
  lua_State *H;         /* private host state */
  HScript *host;        /* owner of H: id 0, name "host", no limits */
  HRelease *pending;    /* refs of collected proxies, released by hlua_world_tick */
  size_t npending, nreleased;
  char *lasterror;
  char cause[256];      /* host-only: hlua's own safety error behind a generic 'could not load script'; set only by hw_setcause, attached by hw_seterrc */
  hlua_Resolver resolver;
  void *resolver_ud;
  int depth;            /* hlua_* call nesting (callbacks); indexes result-string anchors */
  unsigned ccalls;      /* C-call count nested hlua_* calls start from (resolver, callbacks); 0 outside them */
  HCallback *cbs;       /* hlua_register entries; the index is the trampoline's upvalue; dead ones (f == NULL, name freed) are reused by hlua_register, gen tells old trampolines apart */
  size_t ncbs;
  int cbtext;           /* lasterror holds text the running callback set with hlua_seterror; any hlua error clears it */
};

HScript *hw_script(hlua_World *w, hlua_Script s);
HScript *hw_byname(hlua_World *w, const char *name);  /* NULL if not loaded */
void hw_seterrc(hlua_World *w, const char *msg);  /* hlua_seterror plus the host-only cause; outermost failure paths only */
void hw_enter(hlua_World *w);  /* every outermost entry point: drops a previous call's cause */
#define HW_NOLOAD "hlua: could not load script '%s'"  /* the only text a script sees when a resolver fails */
void hw_setcause(hlua_World *w, const char *msg);  /* hlua-authored text only; truncation ends in "..." */
void hx_install(lua_State *L);  /* hexports.c: global read-only 'scripts' */
void hw_applysafe(lua_State *L);  /* hsafe.c: strip/wrap unsafe library functions */
void hw_hook(lua_State *L, lua_Debug *ar);  /* hbudget.c: step metering count hook */
int hs_pcall(HScript *hs, lua_State *L, int nargs, int nresults);  /* metered entry */
int hs_finpause(lua_State *L);  /* G(L)->finpause gate: defer finalizers while out of budget */

/* hbridge.c: copy a value of 'from' onto 'to'. Runs in a protected call of 'to'
   (errors are raised there); never raises or runs metamethods in 'from', but a
   failed copy may leave items on 'from''s stack: the caller restores its top.
   Both states must be world-owned (allocator ud is an HScript): plain states crash. */
#define HB_MAXNEST 100
#define HB_NNYMASK 0xffff0000  /* non-yieldable count bits of nCcalls (lstate.h: yieldable, getCcalls) */
#define HX_MAXLOADS 64  /* nested resolver loads; the shared C-call budget, not this, bounds native stack */
#define HB_HOPLEVELS 3  /* C levels a hop adds in the owner: hs_pcall, hb_trampoline, lua_call */
void hb_copy(hlua_World *w, lua_State *from, int idx, lua_State *to);
void hb_copyn(hlua_World *w, lua_State *from, int idx, int n, lua_State *to);  /* n values, one dedup map */
void hb_copyerror(lua_State *from, int idx, lua_State *to);  /* always pushes a string */
int hb_copyfunction(hlua_World *w, lua_State *from, int idx, lua_State *to);
void hb_release(hlua_World *w);  /* unref pending proxy targets in their owners */
void hf_installall(lua_State *L, hlua_World *w);  /* hffi.c: s == 0 callbacks into a loading script (protected) */
void hf_unloaded(hlua_World *w, hlua_Script s);  /* hffi.c: kill script s's own callback entries */
#endif
