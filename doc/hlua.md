# hlua: embedding guide

hlua is a hardened fork of stock Lua 5.5.1 for hosts that run untrusted scripts (games: Unity via C# P/Invoke, Rust FFI, or plain C). The only public interface is `hlua/hlua.h`; this page explains it. For working code see the quick-start below (compiled by ctest from this page), `bindings/rust/hlua/tests/` and `tests/dotnet_hlua/Program.cs`.

Full documentation with examples: [doc/hlua/](hlua/README.md).

## Model

- Every script is its own `lua_State` inside a **world** (`hlua_World`). A world is single-threaded: use it from one thread at a time.
- Each script has a **policy** (`hlua_Policy`): `libs` (fixed at load), `memory` (bytes, exact per state), `steps_per_frame` (refilled by `hlua_world_tick`) and `steps_per_call`. Trusted and untrusted scripts are the same kind of object; "trusted" is only a policy (`HLUA_LIBS_ALL`, no limits).
- Sandboxes are created and configured only by the host through the C interface. Scripts cannot change their own policy.
- Scripts talk to each other only through `exports` (their own table) and `scripts.<name>.<export>` (read-only views of other scripts' exports).

## Quick start (C)

Tested by ctest `quickstart`.

```c
#include <stdio.h>
#include <string.h>
#include "hlua.h"

/* Optional: loads scripts.<name> on demand. This stub refuses every request. */
static int my_resolver(void *ud, hlua_World *w, const char *name) { (void)ud; (void)w; (void)name; return HLUA_ERROR; }

int main(void) {
  hlua_World *w = hlua_world_new();
  hlua_world_resolver(w, my_resolver, NULL);

  const char *code = "exports.add = function(a, b) return a + b end";
  hlua_Policy p = { HLUA_LIBS_SAFE, 16u << 20, 100000, 0 };  /* 16 MB, 100k steps per frame, no per-call limit */
  hlua_Script s = hlua_load(w, "enemy", code, strlen(code), &p);   /* 0 = failed: see hlua_lasterror */

  hlua_Value args[2] = { { .type = HLUA_INTEGER, .integer = 2 }, { .type = HLUA_INTEGER, .integer = 3 } };
  hlua_Value out[1];
  int32_t nout = 0;
  int ok = hlua_call(w, s, "add", args, 2, out, 1, &nout) == HLUA_OK && out[0].integer == 5;
  if (ok) printf("add -> %lld\n", (long long)out[0].integer);
  if (!ok) { const char *err = hlua_lasterror(w); (void)err; }  /* host would log err */

  hlua_world_tick(w);       /* once per frame: refills steps_per_frame */
  hlua_world_free(w);
  return ok ? 0 : 1;
}
```

Output:

```text
add -> 5
```

C#: see `bindings/dotnet/Hlua` and `tests/dotnet_hlua/Program.cs`; the adversarial scenario is `tests/dotnet_sandbox`.
Rust: see `bindings/rust/hlua/tests/` (`call.rs`, `callback.rs`).

## Interface reference

Every function in `hlua/hlua.h`:

| Function | Purpose |
|---|---|
| `hlua_world_new` / `hlua_world_free` | Create / destroy a world. Free closes all scripts. |
| `hlua_world_tick` | Start of frame: refills every script's `steps_per_frame`. |
| `hlua_world_resolver` | Install the resolver that loads `scripts.<name>` on first use. |
| `hlua_lasterror` | Text of the last error on this world. Valid until the next error is recorded on the world; copy it to keep it. |
| `hlua_seterror` | Set the error text; a callback's way to choose the text its `HLUA_ERROR` raises in the script. |
| `hlua_load` | Load a script with a policy; returns its id, or 0 on failure. Libs are applied here only. |
| `hlua_unload` | Unload a script. Later calls to its exports fail; cached views error until reloaded. |
| `hlua_scriptname` | Name of a loaded or still-loading script (e.g. a callback's `caller`); NULL for an invalid or unloaded id. Valid until the script is unloaded or the world freed. |
| `hlua_script` | Id of the loaded script with a name; 0 if none or still loading. Never calls the resolver. |
| `hlua_policy` | Change memory and step limits at any time. Libs cannot change. |
| `hlua_remove` | Remove any field from a script's environment, e.g. `"string.rep"`. |
| `hlua_register` | Register a host callback as a global. `s == 0` registers it in every loaded script and every later load. Registering a name again in the same scope replaces the old callback. |
| `hlua_unregister` | Remove a callback: `s == 0` the global one, else script `s`'s own. The global goes from scripts that still hold it (removing a script's own callback brings back a live global one of that name); saved copies raise `hlua: callback '<name>' was unregistered`. `HLUA_ERROR` if no such callback. |
| `hlua_call` | Call an export of a script. Arguments and results are `hlua_Value`. |
| `hlua_callref` | Call a function held by a ref (see `hlua_table_next` / `hlua_table_get`). |
| `hlua_fire` | Fire a built-in event: runs the handlers scripts with `HLUA_LIB_EVENTS` subscribed with `subscribe`, as `handler(e, "host")`. Reports `cancelled` and `failed`. See [callbacks and refs, events](hlua/c/callbacks-and-refs.md#6-events-subscribers-can-change-or-cancel). |
| `hlua_usage` | Read a script's memory use and steps used this frame. |
| `hlua_collect` | Full GC of one script (finalizers metered as at tick), so `hlua_usage` shows live memory; fails while the script is running. |
| `hlua_table_new` / `hlua_table_get` / `hlua_table_set` / `hlua_table_next` | Create and access tables held by the world. |
| `hlua_table_len` | Raw length (`#` without `__len`) of a table held by the world. |
| `hlua_release` | Release a table, function or coroutine ref you received. |
| `hlua_liverefs` | Count of refs handed out and not yet released (to find ref leaks). |
| `hlua_resume` / `hlua_costatus` | Resume a coroutine ref a script gave the host, and read its status. See [Coroutines and threads](hlua/c/coroutines-and-threads.md). |
| `hlua_state` | Raw `lua_State` of a script. Escape hatch for game code only. |

Types: `HLUA_NIL`, `HLUA_BOOLEAN`, `HLUA_INTEGER`, `HLUA_NUMBER`, `HLUA_STRING`, `HLUA_TABLE`, `HLUA_FUNCTION`, `HLUA_THREAD`. Return codes: `HLUA_OK` (0), `HLUA_ERROR` (1); a callback may also return `HLUA_YIELD` (2) to make the calling coroutine wait. `hlua_Ref` is 64 bits; a ref only works in the world that made it. Library bits: `HLUA_LIB_*`; presets `HLUA_LIBS_SAFE` and `HLUA_LIBS_ALL`.

## Bindings

- Rust: `bindings/rust/hlua/README.md`
- .NET (C#): `bindings/dotnet/Hlua/README.md`
- Unity: `bindings/unity/com.hlua/README.md`

## Policy

- **Libraries** (`libs`, load only). `HLUA_LIBS_SAFE` = base, coroutine, math, os, string, table, utf8, events (the globals `subscribe`, `unsubscribe`, `event_set`, `fire`). Its `os` exposes only `clock`, `date`, `difftime`, `time`. Its `load` accepts text only. Safe mode never opens `io`, `debug` or `package`/`require`, and removes `dofile`, `loadfile`, `collectgarbage` and `string.dump`. `__gc` metamethods are not allowed in safe scripts. `HLUA_LIB_TRUSTED` opens libraries unmodified; `HLUA_LIBS_ALL` = all libraries, trusted.
- **Export control** (`libs`, load only, opt-in). `HLUA_NOEXPORT` stops other scripts reading this script's exports; `HLUA_NOIMPORT` stops this script reading other scripts' exports. The script-side `trustedonly` table hides single export keys from untrusted scripts. The host is never blocked.
- **Memory**: `memory` bytes per script state; 0 = unlimited. Going over fails with a memory error (`LUA_ERRMEM`).
- **Steps** are the cost unit. A step is one VM instruction, plus the C work of pattern matching, table shifts and similar loops, plus 1 step per 64 allocated bytes. Plain `find`, `%f`, `gsub` replacement, `table.concat`, `unpack` and `sort` are charged too, and so are string ordering (`<`, `<=`) and long-string `==` (1 step per 64 bytes compared), `math.min`/`math.max` (1 per argument), `utf8.char` and `utf8.len`, and compiling code (`load`, `hlua_load`: 1 step per 8 source bytes, plus the compiler's superlinear loops). Resolver attempts cost 1000 steps each. A coroutine continues the count window of the code that resumed it (and the resumer or closer continues where the coroutine stopped), so short coroutines cannot run their up to 999 instructions free. Arguments copied into another script's function are charged to the caller, not the callee. `__gc` finalizers (trusted scripts only) are metered like other code; one that runs out of budget itself fails with a `__gc` warning and is not run again. Finalizers due while the script is already out of budget are not dropped: they wait (their objects stay in memory, counted against `memory`) and run at the next `hlua_world_tick`. Finalizers run when a script is unloaded or the world freed get a fresh budget each.
- `steps_per_frame` is refilled by `hlua_world_tick`. When it runs out, calls fail fast with `hlua: step budget exhausted` until the next tick.
- `steps_per_call` limits one entry into the script (0 = unlimited).
- The callee pays for cross-script calls.
- Limit stops cannot be caught by `pcall`. Message handlers (`xpcall`) and `__close` handlers are metered too.

## Exports model

- A script returns nothing; it fills `exports`. Host calls use `hlua_call(w, s, "name", ...)`.
- Scripts see other scripts as `scripts.<name>.<export>`. Loading is lazy: the first access asks the resolver.
- **Resolver names are untrusted input.** hlua only passes names of 1-64 characters from `[A-Za-z0-9_.-]` with no `..`; anything else fails with `no script named` without reaching your resolver. Still validate in the resolver.
  If the resolver fails, the script sees only `hlua: could not load script '<name>'`; error text you set stays with the host.
- Nested resolver loads are capped at 64 (`HX_MAXLOADS`; "hlua: load nesting too deep").
- Views are read-only. Table or function keys on a view return nil.
- Values crossing between states are copied: tables are copied (no metatables; nesting is limited to 100, "hlua: table nesting too deep"). Functions become proxies that keep identity. Errors arrive as strings. Coroutines become proxies (see Coroutines and threads); userdata cannot cross.
- The own name in `scripts.<own name>` is the script's own `exports`, also while it is still loading.
- Reads can be restricted: `HLUA_NOEXPORT`, `HLUA_NOIMPORT` and `trustedonly` (see [Restricting exports](hlua/c/exports-and-resolver.md#restricting-exports)).

## FFI rules

- No Lua error crosses an `hlua_*` boundary. Errors come back as `HLUA_ERROR` plus `hlua_lasterror`.
- **Callbacks** (`hlua_Callback`): return `HLUA_ERROR` to raise an error in the calling script. The script sees the text this callback itself last set with `hlua_seterror`, else "callback failed". Errors left by failing `hlua_*` calls inside the callback, and text set by nested callbacks, never reach the script (to forward one on purpose, pass `hlua_lasterror` to `hlua_seterror`). If the outer `hlua_call` then fails, the host's `hlua_lasterror` holds that call's own error text (`callback failed` when the callback set none). Never let an exception or panic escape (C#: catch everything; Rust: `catch_unwind`). Unwinding through hlua is undefined behaviour.
- **Callback lifetime**: once `hlua_unregister`, a replacing `hlua_register`, or `hlua_unload` of the owning script returns, hlua never starts a new call of the old `f`/`ud`. `hlua_register` is all-or-nothing: on `HLUA_ERROR` (for example a script at its memory limit) the new `f`/`ud` is never called and the old callback of that scope and name is killed too, unless the arguments were invalid. A call already running finishes, so free `ud` only when you are not inside that callback.
- Callback arguments: at most 32. Strings are valid only until the callback returns. Each table, function or coroutine argument is a new ref you must `hlua_release`.
- Callback results: at most 16. Result strings are copied right after the callback returns, before any script code or other callback runs, so you may free them when your next callback starts; result refs stay yours.
- **Strings**: `hlua_Value.str` from a call result is valid until the next `hlua_call`, `hlua_callref`, `hlua_table_get` or `hlua_table_next` at the same nesting level. Copy it to keep it.
- **Refs**: every TABLE, FUNCTION or THREAD value you receive (from `hlua_call`, `hlua_table_get`, `hlua_table_next`) is a new ref you must release. Releasing twice, or releasing 0, is a no-op; using a released ref fails with `hlua: invalid or released reference`.
- One world per thread at a time. Different worlds may run on different threads at once; see [Coroutines and threads](hlua/c/coroutines-and-threads.md#os-threads).
- `hlua_state` gives raw Lua access and bypasses every rule above. Use it only in game code you control.

## Threat model

**Guarantees (for scripts run with an untrusted-safe policy, `HLUA_LIBS_SAFE` with limits set):**
- A script cannot reach the filesystem, processes, `require`, or the debug library, and cannot load binary chunks.
- A script cannot use more memory than its `memory` limit, nor more steps than its `steps_per_frame` / `steps_per_call` allow. The charge covers the work listed under Policy.
- A script cannot change its own policy or sandbox. Only the host can.
- Cross-script calls, resolver loads and host callbacks share one C-call budget ("hlua: call depth exceeded"), so nested chains fail with a Lua error instead of overflowing the native stack.
- Script values are copied across states; a script never gets a reference into another script's state.
- A script loaded with `HLUA_NOIMPORT` cannot read other scripts' exports, one loaded with `HLUA_NOEXPORT` cannot be read, and keys in `trustedonly` cannot be read by untrusted scripts (opt-in).
- Message handlers and `__close` handlers are metered, so a budget error cannot be followed by unmetered code. A close that waits for budget stays queued without blocking other scripts' releases.
- Untrusted scripts see an opaque per-state id, not an address, in `tostring`, `print` and `string.format('%p')` (for example `table: 0000000000000001`). Trusted scripts and the host see real addresses.
- Integer and float table keys hash with a per-table seed, so crafted keys cannot force one long collision chain.
- On Windows `os.date` refuses times outside the supported range with `time out-of-bounds`.

**Not guaranteed / known gaps:**
- Host callbacks you register are your security boundary. A callback that does something dangerous is outside hlua's control.
- Some O(n) work is still not charged: `OP_VARARG` copies, table-key equality, and equality of short against external long strings. It is bounded by the memory limit, not by steps. Copying values across scripts is bounded by the copy cap (twice the source's memory limit), not charged per key.
- The per-table hash seed stops crafted-key collisions, not timing-based probing of a table's layout. Lookups have no step charge for chain walks.
- Shown ids in untrusted `tostring` for strings and light values (light C functions, light userdata) are kept for the life of the state; the script's memory limit pays for them. `tostring` and `%p` can raise a memory error in an untrusted script.
- Failed resolver names are cached per calling script until the world's set of loaded scripts changes; the cache grows by one entry per distinct failing name, in the caller's memory.
- The C-call budget counts levels (200 shared across all nesting). Call hlua from a thread with at least 1 MB of stack (Windows' default thread stack). Measured on Windows (MSVC) with the worst-case chains in `tests/test_hlua_stack.c`, including recursion through `string.gsub` callbacks, `__tostring` and `__index` across proxy and callback hops: Release crashes at 512 KB and passes from 544 KB, so 1 MB leaves about 1.9x headroom. Debug builds need more: they crash at 1280 KB and pass from 1536 KB, and the test uses 4 MB there. Do not run hlua on a thread with a smaller stack.
- Binary chunks are never loaded for scripts, but the stock Lua C API still accepts them if you use `hlua_state` yourself.
- Trusted scripts with the debug library can replace the hook with `debug.sethook`. That is expected: trusted means no limits.
- The upstream `Makefile` does not build hlua; use CMake.
