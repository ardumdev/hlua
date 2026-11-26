# Coroutines and threads

This page covers coroutines that cross the host boundary or a script boundary, and how hlua behaves with OS threads. A coroutine is a Lua thread (`coroutine.create`); an OS thread is what your game engine schedules. The two are unrelated except in the last section.

See also: [API reference](api-reference.md) (`hlua_resume`, `hlua_costatus`, `HLUA_YIELD`, `HLUA_THREAD`), [Callbacks and refs](callbacks-and-refs.md), [Exports and resolver](exports-and-resolver.md), [Errors](errors.md), [Internals](internals.md).

## What works

| You want | How | Since |
|---|---|---|
| A host callback that makes the calling script wait | return `HLUA_YIELD` from the callback | [yielding callbacks](#yielding-callbacks) |
| The host drives a script coroutine | the script returns `coroutine.create(f)`, the host gets an `HLUA_THREAD` ref and calls `hlua_resume` | [host handles](#host-handles-to-coroutines) |
| A coroutine in script A calls script B, and B yields | `scripts.B.f()` inside the coroutine; a `coroutine.yield` in B suspends A's coroutine | [yields across scripts](#yields-across-scripts) |
| Pass a coroutine from one script to another | return it from an export; the other script gets a proxy that `coroutine.resume`, `status` and `close` accept | [Exports and resolver](exports-and-resolver.md#what-crosses-between-scripts) |

## Yielding callbacks

A host callback normally returns `HLUA_OK` or `HLUA_ERROR`. It may also return `HLUA_YIELD` (2). hlua copies `out[0..*nout)` like results and then yields them from the coroutine that called the callback. When someone resumes that coroutine, the resume values become the callback's results in the script. The callback is not on the C stack while the coroutine waits, so there is nothing to keep alive.

Outside a coroutine that can yield (the main chunk of a script, or a call made from the host with `hlua_call`) the script gets Lua's own error `attempt to yield from outside a coroutine`. Any other return code except `HLUA_OK` and `HLUA_YIELD` raises the callback error as before.

## Host handles to coroutines

A coroutine that reaches the host (a call result, a callback argument, a table value) is a ref of type `HLUA_THREAD`. Release it like any ref. The host cannot create a coroutine: a script has to return one.

- `hlua_resume(w, co, args, nargs, out, maxout, &nout)` resumes it. It returns `HLUA_YIELD` when the coroutine yielded (`out` holds the yielded values), `HLUA_OK` when it finished (`out` holds its results) and `HLUA_ERROR` when it failed or cannot be resumed.
- `hlua_costatus(w, co)` returns `HLUA_CO_SUSPENDED`, `HLUA_CO_RUNNING`, `HLUA_CO_NORMAL` or `HLUA_CO_DEAD` without running any script code. `HLUA_CO_RUNNING` is only seen inside a host callback that this coroutine is running.

One resume is one metered entry into the script that owns the coroutine, so that script's `steps_per_call`, `steps_per_frame` and `memory` limits apply to it. If a limit kills the resume, the coroutine is dead afterwards. A coroutine continues the step-count window of the code that resumed it, and the resumer continues where the coroutine stopped, so many short resumes cannot run past the budget unmetered. A `coroutine.close` that runs `__close` handlers re-arms the closer after a kill.

Together with `HLUA_YIELD` this gives the usual game-script `wait(n)`: the script waits, the host decides when to resume. The coroutine below calls `wait(2)` then `wait(1)`. The host keeps the ref, remembers the frame to wake it at, and resumes it from the frame loop. The first resume passes the coroutine's argument; later resumes pass nothing, so `wait` returns nothing.

**Test:** `doc_example_c_coroutines_wait_frames`

```c
#include <stdio.h>
#include <string.h>
#include "hlua.h"

/* wait(n): yield n to whoever resumes the calling coroutine. */
static int wait_cb(void *ud, hlua_World *w, hlua_Script caller,
                   const hlua_Value *args, int32_t nargs,
                   hlua_Value *out, int32_t maxout, int32_t *nout) {
  if (nargs < 1 || args[0].type != HLUA_INTEGER) {
    hlua_seterror(w, "wait needs a frame count");
    return HLUA_ERROR;
  }
  out[0] = args[0];
  *nout = 1;
  return HLUA_YIELD;
}

int main(void) {
  const char *code =
    "exports.start = function()\n"
    "  return coroutine.create(function(who)\n"
    "    wait(2)\n"
    "    wait(1)\n"
    "    return who .. ' is done'\n"
    "  end)\n"
    "end\n";
  hlua_World *w = hlua_world_new();
  hlua_register(w, 0, "wait", wait_cb, NULL);
  hlua_Policy p = { HLUA_LIBS_SAFE, 1 << 20, 0, 100000 };
  hlua_Script s = hlua_load(w, "boss", code, strlen(code), &p);

  hlua_Value co;
  int32_t n = 0;
  hlua_call(w, s, "start", NULL, 0, &co, 1, &n);

  hlua_Value who = { .type = HLUA_STRING, .str = "boss", .len = 4 };
  const hlua_Value *args = &who;
  int32_t nargs = 1, wake = 0;
  for (int frame = 0; frame < 6 && hlua_costatus(w, co.ref) == HLUA_CO_SUSPENDED; frame++) {
    if (frame >= wake) {
      hlua_Value out[1];
      int rc = hlua_resume(w, co.ref, args, nargs, out, 1, &n);
      args = NULL;
      nargs = 0;
      if (rc == HLUA_YIELD) {
        wake = frame + (int)out[0].integer;
        printf("frame %d: waits %d frames\n", frame, (int)out[0].integer);
      } else if (rc == HLUA_OK) {
        printf("frame %d: %.*s\n", frame, (int)out[0].len, out[0].str);
      } else {
        printf("frame %d: error: %s\n", frame, hlua_lasterror(w));
      }
    }
    hlua_world_tick(w);
  }
  printf("status: %s\n", hlua_costatus(w, co.ref) == HLUA_CO_DEAD ? "dead" : "alive");

  hlua_release(w, co.ref);
  hlua_world_free(w);
  return 0;
}
```

Output:

```text
frame 0: waits 2 frames
frame 2: waits 1 frames
frame 3: boss is done
status: dead
```

Resuming a dead coroutine, or one that is already running, fails with Lua's own text: `cannot resume dead coroutine` or `cannot resume non-suspended coroutine`. A script that is unloaded takes its coroutines with it: `hlua_costatus` says dead and `hlua_resume` fails with `hlua: called function's script was unloaded`. A coroutine that failed is dead but not closed: its pending `<close>` variables run only if a script calls `coroutine.close` on it.

## Yields across scripts

A coroutine in script `main` can call a function of script `slow` through `scripts.slow`. If `slow` yields, even several calls deep or through a third script, `main`'s coroutine suspends. Resuming it resumes `slow`'s suspended frame with the resume values.

- Each step (the first call, every resume, a close) is a new metered entry into `slow`, so `slow`'s `steps_per_call` applies per resume and its frame budget is shared with its other work.
- While the coroutine is suspended `slow` is not running. It can be unloaded; the next resume then fails with `hlua: called function's script was unloaded` (with the caller's `name:line:` prefix, as in the output below).
- Closing the caller's coroutine (`coroutine.close`, or a failed resume) runs `slow`'s pending `<close>` handlers inside `slow`, metered. If `slow` is out of frame budget the close waits for the next `hlua_world_tick`, without holding back other scripts' queued releases. A tick run from inside a host callback continues that callback's C-call depth, so a tick, `__close`, callback chain hits `hlua: call depth exceeded` instead of overflowing the native stack. After a budget kill the handlers do not run.
- A suspended coroutine that is only collected releases `slow`'s thread at the next tick; its `<close>` handlers do not run, as for any collected Lua coroutine.
- Each script keeps up to four finished callee threads for reuse, so calls from coroutines do not create a thread each. A callee thread whose identity script code has seen (`coroutine.running()` inside it, or a proxy of it) is never reused.

**Test:** `doc_example_c_coroutines_resume`

```c
#include <stdio.h>
#include <string.h>
#include "hlua.h"

static hlua_Script load(hlua_World *w, const char *name, const char *code) {
  hlua_Policy p = { HLUA_LIBS_SAFE, 1 << 20, 0, 100000 };
  return hlua_load(w, name, code, strlen(code), &p);
}

int main(void) {
  hlua_World *w = hlua_world_new();
  const char *slow =
    "exports.step = function(n)\n"
    "  local got = coroutine.yield(n * 10)\n"
    "  return 'slow got ' .. got\n"
    "end\n";
  const char *main_code =
    "exports.start = function()\n"
    "  return coroutine.create(function()\n"
    "    return scripts.slow.step(1)\n"
    "  end)\n"
    "end\n";
  hlua_Script s_slow = load(w, "slow", slow);
  hlua_Script s_main = load(w, "main", main_code);

  hlua_Value co, out[1];
  int32_t n = 0;
  hlua_call(w, s_main, "start", NULL, 0, &co, 1, &n);

  int rc = hlua_resume(w, co.ref, NULL, 0, out, 1, &n);
  printf("resume 1: rc=%d yielded %d\n", rc, (int)out[0].integer);

  hlua_Value reply = { .type = HLUA_STRING, .str = "ok", .len = 2 };
  rc = hlua_resume(w, co.ref, &reply, 1, out, 1, &n);
  printf("resume 2: rc=%d %.*s\n", rc, (int)out[0].len, out[0].str);

  hlua_call(w, s_main, "start", NULL, 0, &co, 1, &n);
  hlua_resume(w, co.ref, NULL, 0, out, 1, &n);
  hlua_unload(w, s_slow);
  rc = hlua_resume(w, co.ref, &reply, 1, out, 1, &n);
  printf("after unload: rc=%d %s\n", rc, hlua_lasterror(w));
  printf("status: %s\n", hlua_costatus(w, co.ref) == HLUA_CO_DEAD ? "dead" : "alive");

  hlua_release(w, co.ref);
  hlua_world_free(w);
  return 0;
}
```

Output:

```text
resume 1: rc=2 yielded 10
resume 2: rc=0 slow got ok
after unload: rc=1 main:3: hlua: called function's script was unloaded
status: dead
```

## What is not supported

- The host cannot create a coroutine. A script must return one.
- A yield needs a yieldable coroutine all the way down. At a C boundary inside the callee (for example a `table.sort` comparator), Lua's own error applies; outside a coroutine you get `attempt to yield from outside a coroutine`.
- A call from a coroutine at a non-yieldable point uses the old path with no yield support.
- `coroutine.wrap`, `yield`, `running` and `isyieldable` are unchanged. `coroutine.isyieldable(proxy)` fails with Lua's `thread expected`. A proxy is accepted by `resume`, `status` and `close` only.
- A bare Lua state (no world) and the old bridge still refuse coroutines: `hlua: cannot pass a thread value`. Hosts that cannot hold a `HLUA_THREAD` ref get the same text (the Rust and C# bindings turn it into an error and release the ref).
- If `hlua_unload` removes the owner of a thread proxy held by another script, the proxy's `resume` returns `false, "hlua: called function's script was unloaded"` and its `status` says `dead`. A proxy whose reference was released raises `hlua: proxy was released`.

## OS threads

hlua has no global mutable state apart from one atomic counter (the world tag), so:

- Any number of worlds may run on different OS threads at the same time.
- One world, with all its scripts, is used by one thread at a time. A C host may hand a world to another thread if it supplies the synchronization (a lock or a handoff with a memory barrier). hlua itself takes no locks.
- A callback, a resolver and every script of a world run on the thread that made the `hlua_*` call.
- For scripts that must run in parallel use one world per group of scripts. Refs, script ids and callbacks belong to their world; a ref used in another world fails with `hlua: value belongs to another world`. Threads therefore do not share data except through your own code.
- C#: a `LuaWorld` stays on the thread that made it. Rust: `World` is `!Send`; create it inside the thread that uses it.

`tests/test_hlua_threads.c` runs eight OS threads, each with its own worlds, scripts, callbacks and a coroutine driven by `hlua_resume`. CI runs it, and `test_hlua_worlds`, under ThreadSanitizer (the `tsan` job). The Rust and C# thread tests run in their own suites.

Several worlds in one process are independent: they may use the same script and callback names and have their own resolver, budgets and refs. A failing callback or a free in one world does not touch another. Failed loads (syntax, runtime, memory or step limit, duplicate name, denied export, resolver errors) do not leak: the test loops them 500 times each and checks that memory and refs return to the starting point.
