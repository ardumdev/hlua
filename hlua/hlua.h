/* hlua/hlua.h — the only public interface of the hlua module (C ABI for C#, Rust, C) */
#ifndef hlua_h
#define hlua_h
#include <stddef.h>
#include <stdint.h>
#include "lua.h"   /* only for lua_State in hlua_state() */

#if defined(_WIN32) && defined(HLUA_BUILD_DLL)
#define HLUA_API __declspec(dllexport)
#elif defined(_WIN32) && defined(HLUA_USE_DLL)
#define HLUA_API __declspec(dllimport)
#else
#define HLUA_API extern
#endif

#define HLUA_OK     0
#define HLUA_ERROR  1

/* library bits (same values as LUA_*LIBK in lualib.h) */
#define HLUA_LIB_BASE      0x001
#define HLUA_LIB_PACKAGE   0x002
#define HLUA_LIB_COROUTINE 0x004
#define HLUA_LIB_DEBUG     0x008
#define HLUA_LIB_IO        0x010
#define HLUA_LIB_MATH      0x020
#define HLUA_LIB_OS        0x040
#define HLUA_LIB_STRING    0x080
#define HLUA_LIB_TABLE     0x100
#define HLUA_LIB_UTF8      0x200
#define HLUA_LIB_TRUSTED   0x10000  /* open libraries unmodified; without it the
                                       safe wrappers apply and PACKAGE/DEBUG/IO are never opened */
#define HLUA_LIBS_SAFE  (HLUA_LIB_BASE|HLUA_LIB_COROUTINE|HLUA_LIB_MATH|HLUA_LIB_OS| \
                         HLUA_LIB_STRING|HLUA_LIB_TABLE|HLUA_LIB_UTF8)
#define HLUA_LIBS_ALL   (0x3FF|HLUA_LIB_TRUSTED)

/* value types */
#define HLUA_NIL      0
#define HLUA_BOOLEAN  1
#define HLUA_INTEGER  2
#define HLUA_NUMBER   3
#define HLUA_STRING   4
#define HLUA_TABLE    5
#define HLUA_FUNCTION 6

typedef struct hlua_World hlua_World;   /* opaque */
typedef uint32_t hlua_Script;           /* 0 = invalid; ids are never reused */
typedef uint32_t hlua_Ref;              /* handle to a table/function held by the world; 0 = none */

typedef struct hlua_Policy {
  uint32_t libs;             /* HLUA_LIB_* bits; used only by hlua_load */
  uint64_t memory;           /* max bytes the script's state may hold; 0 = unlimited */
  uint64_t steps_per_frame;  /* VM steps per frame (refilled by hlua_world_tick); 0 = unlimited */
  uint64_t steps_per_call;   /* VM steps per entry into the script; 0 = unlimited */
} hlua_Policy;

/* String lifetime: a result 'str' points into a Lua string held by the world. It stays
   valid until the next hlua_call/hlua_callref/hlua_table_get/hlua_table_next at the same
   nesting level; callback arguments stay valid until the callback returns. Copy to keep. */
typedef struct hlua_Value {  /* #[repr(C)] / [StructLayout(LayoutKind.Sequential)] */
  int32_t type;              /* HLUA_NIL .. HLUA_FUNCTION */
  int32_t boolean;
  int64_t integer;
  double number;
  const char *str;           /* HLUA_STRING: borrowed, see lifetime rules */
  size_t len;
  hlua_Ref ref;              /* HLUA_TABLE / HLUA_FUNCTION */
} hlua_Value;

/* Host callback (hlua_register). args: at most 32; strings valid until the callback returns; every
   TABLE/FUNCTION arg is a new ref the game must hlua_release. Write at most maxout (16) results to out and
   set *nout; result strings are copied right after the callback returns, before any script code or other
   callback runs (the game may free them when its next callback starts); result refs stay the game's. Return
   HLUA_ERROR to raise an error in the calling script: the text this callback itself last set with
   hlua_seterror, else "callback failed". Errors left by failing hlua_* calls inside the callback (and
   text set by nested callbacks) never reach the script; to forward one, pass it to hlua_seterror.
   A callback may call any hlua_* function. It must never let an exception/panic escape (C#: catch
   everything; Rust: catch_unwind): unwinding through hlua is undefined behaviour. A world is
   single-threaded: use it from one thread at a time. */
typedef int (*hlua_Callback)(void *ud, hlua_World *w, hlua_Script caller,
                             const hlua_Value *args, int32_t nargs,
                             hlua_Value *out, int32_t maxout, int32_t *nout);
/* Resolver 'name' is untrusted script input (scripts.<name> from any script). hlua only
   passes names of 1-64 chars from [A-Za-z0-9_.-] without "..", but treat it as untrusted.
   Error text you set is not shown to scripts. */
typedef int (*hlua_Resolver)(void *ud, hlua_World *w, const char *name);

HLUA_API hlua_World *hlua_world_new(void);
HLUA_API void hlua_world_free(hlua_World *w);
HLUA_API void hlua_world_tick(hlua_World *w);
HLUA_API void hlua_world_resolver(hlua_World *w, hlua_Resolver f, void *ud);
HLUA_API const char *hlua_lasterror(hlua_World *w);
HLUA_API void hlua_seterror(hlua_World *w, const char *msg);

HLUA_API hlua_Script hlua_load(hlua_World *w, const char *name, const char *code,
                               size_t len, const hlua_Policy *p);
HLUA_API int hlua_unload(hlua_World *w, hlua_Script s);
/* name of a loaded (or still loading) script, NULL for 0/unknown/unloaded/failed ids; valid until it is unloaded or the world freed */
HLUA_API const char *hlua_scriptname(hlua_World *w, hlua_Script s);
HLUA_API int hlua_policy(hlua_World *w, hlua_Script s, const hlua_Policy *p);
HLUA_API int hlua_remove(hlua_World *w, hlua_Script s, const char *path);
/* name: a plain global (no dots), replaces an existing one; s == 0: every loaded script and every later load.
   All-or-nothing: on HLUA_ERROR hlua never calls the new f/ud, and an old callback of (s, name) is killed too
   (unless s, name or f was invalid), so the host may free both. */
HLUA_API int hlua_register(hlua_World *w, hlua_Script s, const char *name,
                           hlua_Callback f, void *ud);
/* Kills the callback 'name' of scope s (0 = the global one, else script s's own); HLUA_ERROR if none is live.
   The global is removed from scripts whose value is still that callback (a script's own callback that hid a
   live global one gives the global back); copies a script kept raise
   "hlua: callback '<name>' was unregistered". Lifetime: after hlua_unregister, a replacing hlua_register,
   or hlua_unload of the owning script returns, hlua never starts a new call of the old f/ud. A call already
   running finishes: free ud only when you are not inside that callback. */
HLUA_API int hlua_unregister(hlua_World *w, hlua_Script s, const char *name);
HLUA_API int hlua_call(hlua_World *w, hlua_Script s, const char *exportname,
                       const hlua_Value *args, int32_t nargs,
                       hlua_Value *out, int32_t maxout, int32_t *nout);
HLUA_API int hlua_callref(hlua_World *w, hlua_Ref fn,
                          const hlua_Value *args, int32_t nargs,
                          hlua_Value *out, int32_t maxout, int32_t *nout);
HLUA_API int hlua_usage(hlua_World *w, hlua_Script s, uint64_t *memory,
                        uint64_t *steps_this_frame);

HLUA_API hlua_Ref hlua_table_new(hlua_World *w);
HLUA_API int hlua_table_get(hlua_World *w, hlua_Ref t, const hlua_Value *key, hlua_Value *out);
HLUA_API int hlua_table_set(hlua_World *w, hlua_Ref t, const hlua_Value *key, const hlua_Value *val);
/* table_next: 1 = wrote a pair, 0 = iteration ended, -1 = error. Start with key->type == HLUA_NIL, then pass the
   previous key back. Every TABLE/FUNCTION value received (out, get, next) is a new ref the game must hlua_release;
   refs passed in stay the game's. Releasing a ref twice is undefined; hlua_release(w, 0) is a no-op. */
HLUA_API int hlua_table_next(hlua_World *w, hlua_Ref t, hlua_Value *key, hlua_Value *val);
HLUA_API int hlua_table_len(hlua_World *w, hlua_Ref t, uint64_t *len);  /* raw length (no __len) */
HLUA_API void hlua_release(hlua_World *w, hlua_Ref r);

HLUA_API lua_State *hlua_state(hlua_World *w, hlua_Script s);  /* escape hatch, game code only */
#endif
