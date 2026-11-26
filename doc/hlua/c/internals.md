# C internals: how hlua works inside

This page is for maintainers of the C code in `hlua/`. It maps each file to what it does, names the internal structs, and walks through the call path, step metering, value bridging, safe libraries, the `scripts` view, host callbacks, error text, the Lua core changes and the tests. The public API is in [api-reference.md](api-reference.md); this page covers the code behind it.

See also: [getting-started.md](getting-started.md), [api-reference.md](api-reference.md), [sandboxing.md](sandboxing.md), [exports-and-resolver.md](exports-and-resolver.md), [callbacks-and-refs.md](callbacks-and-refs.md), [errors.md](errors.md), [README](../README.md).

Paths are relative to the repository root. Code is located by file and function name. Line numbers are given only in the Lua core changes table and for `CMakeLists.txt`; check them against the source after editing those files.

## File map

| File | What it does |
|---|---|
| `hlua/hlua.h` | The only public C interface. |
| `hlua/hlua_int.h` | Internal structs, constants and internal function declarations, shared by the `.c` files and the white-box tests. |
| `hlua/hworld.c` | World lifecycle, the allocator (`hw_alloc`), script loading (`hlua_load`), unload, policy, `hlua_remove`, error text and the error cause. |
| `hlua/hbudget.c` | Step metering: the count hook (`hw_hook`, with `hs_arm`), the finalizer gate (`hs_finpause`), the metered entry (`hs_pcall`), the per-frame refill (`hlua_world_tick`). |
| `hlua/hsafe.c` | Safe library wrappers (`hw_applysafe`). |
| `hlua/hexports.c` | The read-only `scripts` global (`hx_install`), script lookup and the resolver call (`hx_find`), the load-cycle check (`hx_cycle`). |
| `hlua/hbridge.c` | Copying values between states (`hb_copy`, over `hb_copyn`), error copying, function proxies and the release queue (`hb_queue` and `hb_release`). |
| `hlua/hevents.c` | Built-in events: the globals `subscribe`, `unsubscribe`, `event_set`, `fire` (`he_install`, `HLUA_LIB_EVENTS`) and `hlua_fire`. Subscriptions live in each subscriber's own registry; handlers run as proxy calls through `hb_step`. |
| `hlua/hffi.c` | Value conversion for `hlua_Value` (`hf_push`, `hf_get`), the one place that charges the host C-call budget (`hf_run`), `hlua_call`, tables and refs, the callback trampoline and register/unregister. |

## Internal structs and constants

From `hlua/hlua_int.h`:

- `HScript` (hlua_int.h): one script. One `lua_State` (`L`), its `id` and `name`, its `policy`, `memused` (bytes held, kept by the allocator), `running` (nesting depth of entries through `hs_pcall`), `steps_frame` and `steps_call` (steps used), `pending` (allocation charge the hook has not seen yet), `exhausted` and `killed` (budget state), `deferred` (finalizers waiting for budget) and `loading` (the top-level chunk is running in `hlua_load`).
- `HRelease`: one queued registry ref, `ref`, to unref in its `owner`.
- `HCallback`: one host callback entry: `name`, `f`, `ud`, `global`, `owner` (0 = global) and `gen`. `f == NULL` means dead: the name is freed and the slot can be reused.
- `struct hlua_World` (hlua_int.h): `scripts` (indexed by id - 1, NULL once unloaded), `nscripts`, `nextid`, `H` (the private host state), `host` (the `HScript` that owns `H`, id 0, no limits), `pending`/`npending`/`nreleased` (the release queue), `lasterror`, `cause[256]` (host-only error cause), `resolver`/`resolver_ud`, `depth` (nesting level, used to anchor result strings), `ccalls` (the C-call count nested calls start from), `cbs`/`ncbs` (callback entries), `cbtext` (`lasterror` holds text set by `hlua_seterror`) and `tag` (process-unique, from an atomic counter in `hlua_world_new`). An `hlua_Ref` is `tag << 32 | serial`. `hf_mkref` (hffi.c) mints it: the per-world counter `serial` skips 0 and serials still live after a wrap, so a released serial is not reused, and stores the value in a refs table in `H`'s registry (key: the address of `hf_refskey`, serial -> value). `hf_ref` looks it up: another tag gives "value belongs to another world", a missing serial "invalid or released reference". `hlua_release` sets the serial to nil if present (no-op otherwise) and decrements `nrefs`, the live count `hlua_liverefs` returns.

Constants: `HLUA_HOOKSTEP` 1000 (VM instructions per count-hook call), `HLUA_ALLOCSTEP` 64 (bytes per charged step), `HB_MAXNEST` 100 (table nesting limit when copying), `HX_MAXLOADS` 64 (nested resolver loads), `HB_HOPLEVELS` 3 (C levels one hop adds in the owner), `HW_NOLOAD` (the only text a script sees when a resolver fails). In `hffi.c`: `HLUA_MAXARGS` 32 and `HLUA_MAXOUT` 16.

Private structs in the `.c` files:

- `HFfi` (hffi.c): one request to `hf_run`. It carries either an export call (`sc`, `name`) or a ref (`ref`) for a table or callref operation, plus the arguments and output buffers.
- `HProxy` (hbridge.c): a function proxy: `w`, `owner` (script id) and `ref` (a registry ref in the owner).
- `HCall` (hbridge.c): one proxy call in flight: the proxy, the caller state `Lc`, the owner thread `T`, argument count, base and status.
- `HLoad` (hworld.c): the arguments passed through `lua_pcall` to `hw_prepare`.

The host state `H` is created in `hlua_world_new` (hworld.c). Its allocator `ud` is the `host` `HScript`, so `lua_getallocf` identifies it like any script. It has no policy and no count hook. Scripts get the hook at load time (hworld.c).

## The allocator and the policy

`hw_alloc` (hworld.c) enforces `policy.memory`. When a growth would take `memused` over the limit, it returns NULL. Shrinks never fail. Each growth adds `(nsize - old) / HLUA_ALLOCSTEP` to `pending`. That charge reaches the step counter only at the next hook fire.

## Call path

The host calls a script export through `hlua_call`. The export is copied into `H` as a proxy, and the proxy runs the Lua function in the script:

```text
host
  hlua_call                          hffi.c
    hf_exec                          hffi.c   checks the arguments
      hf_run                         hffi.c   C-call budget, depth++, protected pcall in H
        hf_call          [in H]      hffi.c
          hf_export      [script]    hffi.c    raw exports[name]
          hb_copy(fn)                hbridge.c script function -> proxy in H
          lua_call       [in H]      -> hb_proxycall        hbridge.c
            hs_pcall                 hbudget.c metered entry in the owner
              hb_trampoline [script] hbridge.c copies args, runs the Lua function
            hb_copier      [in H]    hbridge.c copies results (or the error) back
          hf_get                     hffi.c    results into out, anchored per level
  hf_exec: on failure, releases the refs written into out (hffi.c)
```

Each hop adds a few C levels. `hf_run` and `hb_proxycall` set `nCcalls` to the larger of the two sides' counts, plus one, so the whole chain shares one `LUAI_MAXCCALLS` budget (hffi.c, hbridge.c).

## Step metering

Steps are VM instruction counts. The count hook fires every `HLUA_HOOKSTEP` (1000) instructions. Two other sources add to the count:

- allocation growth, through `pending` (hworld.c);
- C library loops, through `lua_countsteps` (ldebug.c). It decrements the hook count, so the hook fires as if that many instructions had run.

```text
VM instruction --every 1000--> count hook: hw_hook (hbudget.c)  --+
allocation growth --pending += bytes/64 (hworld.c)-------------+--> steps_frame += n
C loop --lua_countsteps(n) (ldebug.c)--> luaD_hook ------------+    steps_call  += n
hw_hook:
  steps_frame > steps_per_frame  -> exhausted = killed = 1
  steps_call  > steps_per_call   -> killed = 1
  killed: this thread's and the main thread's hook fire on every instruction, and it raises (hbudget.c)
```

Rules that matter:

- `hs_pcall` (hbudget.c) is the metered entry. If `exhausted` is set, it does not run the code and raises `hlua: step budget exhausted` through a protected call (hs_failfast). At the outermost entry (`running == 0`) it resets `steps_call` and clears a leftover kill. A call that returns LUA_OK while `killed` is set fails with the kill's message. It clears the kill again on exit unless the script is exhausted.
- The kill is sticky. A raise sets the count hook to 1 on the raising thread and the main thread (hbudget.c). Every other thread is armed the same way when it runs again while `killed` is set: `G(L)->arm` (`hs_arm`, hbudget.c) is called by `lua_resume` on the resumed thread and, when it returns, on the resumer, and by `lua_closethread` before `__close` handlers run. So the next instruction of any thread raises: `pcall` cannot swallow it, and neither can `coroutine.resume`, `wrap` or `close` (the resumer raises at its next instruction). Each arming is O(1); the kill never walks the heap. A thread armed this way gets its normal hook step back at its next hook after the kill is cleared.
- `hlua_world_tick` (hbudget.c) resets `steps_frame` and `exhausted` for every script. For a script that is not running, it also resets `steps_call`, clears the kill, and runs finalizers deferred for budget (`deferred`). Then it calls `hb_release`.
- Finalizers: `hworld.c` sets `G(L)->finpause = hs_finpause`. While the script is killed, exhausted or over its per-call limit, `hs_finpause` returns 1 and the finalizer stays queued (hbudget.c). At close (`GCSTPCLS`), each finalizer gets a fresh budget.
- `hlua_usage` reports `steps_frame + pending` (hworld.c).

## Bridge and proxies

`hbridge.c` copies values between states. Its rules are in the comment at `hlua_int.h` before `hb_copy`: it never raises or runs metamethods in the source state, and both states must be world-owned.

- `copyvalue` (hbridge.c) handles nil, booleans, numbers, strings, tables, functions and threads. Functions and threads become proxies (`hb_copyproxy`); a thread proxy is a userdata whose metatable sits in the registry under `hb_cokey`, and `hb_installco` wraps `coroutine.resume/close` so on a proxy they run the original library function in the owner (`hb_step` with `op`; failures become `false, err`), and `coroutine.status` so on a proxy it reads the owner's thread through the pointer the proxy keeps (`HProxy.co`, anchored by the proxy's ref, cleared by its `__gc`) without touching the owner's state (`hb_costatus`; `dead` if the owner is gone). `hb_mkref` marks every proxied thread, and `hb_installco`'s `coroutine.running` wrapper (`hb_corunning`) every thread it returns, in a weak-keyed registry set (`hb_escapedkey`, `hb_markescaped`); `hb_endhop` never pools a marked hop thread, and `hb_trampoline` skips a marked one when it pops the pool (backstop); it checks the mark after its own close of a suspended hop, whose `__close` handlers may proxy the thread. A thread given to the host (`w` set) becomes an `HLUA_THREAD` ref (`hlua_resume` runs `hb_resume`/`hb_resumeop` through `hb_step`; `hlua_costatus` is `hb_costate`); only a bare state (no world) and other types raise `hlua: cannot pass a %s value`.
- Yields across scripts: a proxy call from a yieldable coroutine takes the hop path. `hb_step` runs the callee entry (`start`, `resume` or `close`) through `hs_pcall` on a thread of the callee; if it yields, `hb_hopk` (a `lua_yieldk` continuation) suspends the caller, and the to-be-closed handle (metatable `hlua.hop`, `__close` = `hb_hopclose`) closes the callee thread if the caller's coroutine is closed. `hb_endhop` ends a hop: it closes a still-suspended thread (metered; queued as `HRelease.close` for the next tick if the callee is out of budget) and keeps up to `HB_HOPPOOL` (4) clean threads per script in its registry for the next hop.
- Strings are mapped by their `TString` pointer, so N references to one long string copy it once.
- `copytable` copies raw key/value pairs with `lua_next`. Shared and cyclic tables reuse their copy through a map table, and nesting past `HB_MAXNEST` raises. Metatables are not copied.
- `hb_copy` and `hb_copyn` create one map per call. `hb_copyn` shares the map across N values.
- `hb_copyerror` always pushes a string. A non-string error becomes `(error object is a %s value)`.

Function proxies (hbridge.c, `hb_copyproxy`): when a function crosses to another state, hlua pushes a C closure, `hb_proxycall`, with an `HProxy` userdata as upvalue 1. The userdata has the `hlua.proxy` metatable with `__gc`. The original function is anchored in its owner with a registry ref (`hb_mkref`).

- Proxies are cached in the registry table `hlua.proxycache`, with weak values, under the key `"<owner id>:<pointer>"`. Copying the same function twice gives the same proxy.
- A proxy that comes back to its owner is replaced by the original. A proxy of a third script points straight at that script.
- `hb_proxygc` only appends an `HRelease` to `w->pending`. It never touches another state. It then clears the proxy's ref, so a proxy or hop resurrected by a trusted script's finalizer fails with `hlua: proxy was released` instead of reaching the released slot, and is never released twice.
- `hb_release` unrefs the queued refs in their owners, popping from the end. It runs from `hlua_world_tick`.
- `hb_proxycall` (over `hb_step`) finds the owner. If the owner has been unloaded, it raises `hlua: called function's script was unloaded`. It then runs the call through `hs_pcall` in the owner, copies the results back with `hb_copier`, and copies the error with `hb_copyerror`.

Worked trace of one proxy call, for a script function `f` that a script copied out to the host: the host calls the proxy, `hb_proxycall` checks the owner, `hs_pcall` meters the call in the owner, `hb_trampoline` runs `f` there, and `hb_copier` copies the results (or the error) back to the caller.

## Safe libraries

Untrusted scripts get the safe set. `hw_prepare` (hworld.c) opens the libraries and then calls `hw_applysafe` unless the policy has `HLUA_LIB_TRUSTED`:

- `hlua_load` removes `HLUA_LIB_PACKAGE`, `HLUA_LIB_DEBUG` and `HLUA_LIB_IO` unless the policy is trusted (hworld.c). Trusted scripts run unmodified libraries.
- `hw_applysafe` (hsafe.c) sets `dofile`, `loadfile` and `collectgarbage` to nil, sets `string.dump` to nil, and clears every `os` function except `clock`, `date`, `difftime` and `time`. Missing globals are skipped (hs_wrap).
- `load` is wrapped (hs_load) so the mode is always `"t"`, which forbids binary chunks.
- `setmetatable` is wrapped (hs_setmetatable) so a metatable with `__gc` raises `__gc metamethods are not allowed`. Finalizers run at unpredictable points, so untrusted code stays out of them.

## The `scripts` view

`hx_install` (hexports.c) sets a global, `scripts`, that is a table with a metatable. Its `__newindex` raises `scripts is read-only`, and `getmetatable` returns `false`. Each script's load also creates an empty `exports` global (hworld.c).

- `hx_scripts` is `scripts.__index`. It rejects names with an embedded NUL. For its own name, it returns the script's own `exports` table. For any other name, it calls `hx_find` and caches one read-only view per name in the registry table `hlua.views`.
- `hx_plainname` allows only `[A-Za-z0-9_.-]`, at most 64 characters, with no `..`. Only names that pass are sent to the resolver. This is a check at a trust boundary, so keep it.
- `hx_find` returns a loaded script. If it is missing and a resolver is set, the resolver runs inside the caller's C-call budget. Its error is replaced by `HW_NOLOAD`, so the resolver's text stays with the host. Nested loads are limited by `HX_MAXLOADS` and by the C-call count.
- `hx_cycle` raises `hlua: cyclic load: a -> b -> ...` when a script asks for a script that is still loading. It also sets the cause.
- `hx_index` reads `exports[key]` from the target state with raw gets (`hx_get` runs in the target; `hx_put` copies the result back, or `hx_err` the error). Only string, number and boolean keys are accepted; other key types return nil. The key is copied from the caller, and the caller pays for that copy. It raises `hlua: script '<name>' does not export to other scripts` when the target's policy has `HLUA_NOEXPORT`; this is checked on every read, because a cached view may now name a different script.

## Host callbacks

Entries live in `w->cbs`. The index is the trampoline's upvalue, and `gen` tells old trampolines apart from a reused slot. Relevant code: `hffi.c`.

- `hlua_register`: it validates the name (plain global, no dot), frees the old entry for the same scope and name, and reuses a dead slot if there is one. Reusing a slot bumps its `gen`. The new entry is then installed in the target scripts with `hf_installin`. If any install fails, `hf_kill` removes the entry, so the host never sees a half-installed callback.
- Installation: `hf_setcb` does a raw set of the global to a closure with four upvalues: the world, the index, the `gen` and the name. `hf_installall` installs global entries into each new script. `hw_prepare` calls it before the chunk runs (hworld.c), so a loading script sees them.
- The trampoline `hf_cbtramp` copies its `HCallback` entry first, since `hlua_register` may move the array. If the entry is dead or the `gen` does not match, it raises `hlua: callback '<name>' was unregistered`.
- Arguments are copied into `H` with `hb_copyn` (one dedup map) and converted with `hf_get` at the current level (hf_cbargs). The caller pays for that copy.
- The host function runs with `w->depth` incremented. Its results are copied out before any script code runs: `hf_cbget` reads them onto `H`, and `hf_cbput` copies them into the script.
- Error text: `hw_seterrc(w, "")` clears a stale error first. Only text set by this callback's own `hlua_seterror` reaches the script, through `cbtext`. Otherwise the script sees `callback failed`.
- `hlua_unregister` calls `hf_killname`, which calls `hf_kill` for each live match. `hf_kill` sets `f = NULL`, removes the trampoline from each script that holds it with `hf_uninstall`, and frees the name. `hf_uninstall` removes a global only if it is still that entry's trampoline. It also restores a live global of the same name that a per-script entry had hidden.
- `hf_unloaded` kills the entries owned by a script being unloaded. Its state is freed right after, so nothing needs uninstalling.

## Error text and the cause

The script only ever sees the message the host returned or a fixed string. The cause of a hidden failure (for example, a call-depth limit that makes a resolver load fail) is kept for the host.

- `hw_seterr` (hworld.c) sets `lasterror` and clears `cbtext`. If the message is the `HW_NOLOAD` text and the call is outermost (`ccalls == 0`), it appends `(cause: ...)` from `w->cause`, then clears the cause. A caught failure never tags a later error.
- `hw_setcause` stores hlua's own text. Anything over 255 characters is cut and ends in `...`.
- `hw_enter` clears the cause at the start of each outermost call.
- Causes are set in `hx_cycle` (hexports.c), in the load-depth check and in the C-call check, and in `hf_run` (hffi.c).
- `hw_seterrc` (hworld.c) is the host-only variant. `hlua_seterror` (hworld.c) sets the text and `cbtext`, so a callback's own text can reach its script.

## Lua core changes

The Lua 5.5.1 core under `src/` is changed in these places. Each change is marked `hlua:` in its comment.

| File | Lines | Change and why |
|---|---|---|
| `src/lua.h` | 486 | Declares `lua_countsteps`. |
| `src/ldebug.c` | 147-169 | Implements `lua_countsteps(L, n)`. It charges `n` to the count hook without running code, so C library loops are metered. Skipped inside a non-hookable context, but the count is still refilled. |
| `src/ldebug.c` | 872-878 | The error handler runs with `allowhook = 1`, even when the error came from a hook, so it is metered. `allowhook` is restored after the call. |
| `src/lgc.c` | 977-988 | Finalizers run with hooks on, so limits meter them. A budget kill inside a finalizer becomes a `__gc` warning. `allowhook` is restored after the call. |
| `src/lgc.c` | 998-1002 | The `finpaused(L)` macro calls the host gate `G(L)->finpause`. |
| `src/lgc.c` | 1010 | `callallpendingfinalizers` stops while the gate is closed, except when closing (`GCSTPCLS`). |
| `src/lgc.c` | 1678-1679 | `singlestep`, in `GCScallfin`, does not start a finalizer while the gate is closed. |
| `src/lstate.h` | 371-372 | Adds `finpause` and `arm` to `global_State`. |
| `src/ldo.c` | 985-987, 1002-1003 | `lua_resume` calls the host hook `G(L)->arm` on the resumed thread before it runs and on `from` when it returns (sticky kill, `hs_arm`). |
| `src/lstate.c` | 317 | `luaE_resetthread` sets `allowhook = 1`, so a thread killed from a hook still runs its `__close` metered. |
| `src/lstate.c` | 347 | `lua_closethread` calls `G(L)->arm` before the thread's `__close` handlers run. |
| `src/lstate.c`, `src/ldo.c` | `luaE_carrycount` | `lua_resume` and `lua_closethread` carry the count-hook window between a thread and its resumer (only when `G(L)->arm` is set). `lua_closethread` also re-arms `from` after the `__close` handlers. |
| `src/lvm.c` | `l_strcmp`, `luaV_equalobj` | String ordering and long-string `==` charge `LUAI_CMPSTEP` (64) bytes per step. |
| `src/lzio.c`, `src/lcode.c`, `src/lparser.c` | `luaZ_fill` and the compiler loops | Compilation charges `LUAI_LOADSTEP` (8) input bytes per step and the quadratic goto/label/variable loops. |
| `src/ltable.c`, `src/lobject.h` | `hashnum`, `hashflt`, `Table.seed` | Integer and float keys hash through a seeded splitmix64 finalizer; the seed is per table (`G(L)->seed ^ table address`). |
| `src/lapi.c`, `src/lstate.h`, `src/lauxlib.c`, `src/lstrlib.c` | `lua_toshownpointer`, `global_State.showids` | With `showids` set (untrusted scripts), `tostring`/`%p` show a per-state sequence id from a weak registry table. `lua_topointer` is unchanged. |
| `src/lmathlib.c`, `src/lutf8lib.c`, `src/loslib.c` | | `math.min`/`max`, `utf8.char`/`len` charge steps; Windows `os.date` range check. |
| `src/lauxlib.c`, `src/lmem.c` | `resizebox`, `luaM_retryalloc_` | A `luaL_Buffer` allocation that fails retries once after an emergency collection, as `luaM_realloc_` does. Skipped while a finalizer runs or the state closes. |
| `src/lstate.c` | 381-382 | `lua_newstate` sets `g->finpause` and `g->arm` to `NULL`. hlua sets them per script (hworld.c:221-222). |
| `src/lstrlib.c` | 473, 478-906 | `CLAMPSTEPS` (473) clamps a size to `INT_MAX`. The string library charges its scans and loops with `lua_countsteps`: `singlematch` (478), `matchbalance` (507, 513), `max_expand` (524), `match_capture` (578), `match` (590, 625), `lmemfind` (696, 702), `str_find_aux` (811), `add_s` (906). |
| `src/ltablib.c` | 90-281 | The table library charges one step per operation or comparison: `tinsert` (90), `tremove` (114), `tmove` (146, 153), `tconcat` (182), `tunpack` (223), `sort_comp` (281). |

## Tests

Each `tests/test_*.c` file is a separate executable run by ctest with a 60-second timeout (`CMakeLists.txt:58-65`). The shared helpers are in `tests/minitest.h`.

| Test file | What it covers |
|---|---|
| `test_hlua_bridge.c` | `hb_copy` and `hb_copyerror`: scalars, tables, metamethods not called, unsupported types, nesting, long strings not amplified. |
| `test_hlua_budget.c` | Step metering: frame loops, handlers and finalizers metered, deferred finalizers, kill re-arming, exhaustion until the tick, call limits, nested entry, tick while running, allocation charge, trusted scripts, pattern cost. |
| `test_hlua_call.c` | `hlua_call`: value types, multiple results, errors, budget, string lifetime, anchors, call-chain depth. |
| `test_hlua_callbacks.c` | `hlua_register`: global and per-script callbacks, table and function args, reentrant args, result types, errors through proxies, depth, unload during a callback, argument cost, error text, unregister, dead-slot reuse, re-register, unload. |
| `test_hlua_eventlib.c` | Built-in events: the four globals by policy, order and `source`, cancel, handler errors, `event_set` rules, script-side `fire`, budgets, unload during a fire, nesting, bad arguments. |
| `test_hlua_exports.c` | `scripts.<name>.<export>`: load-time calls, trusted and untrusted scripts, events, resolver and its names, missing scripts, read-only views, unload while running, error causes, load nesting. |
| `test_hlua_load.c` | `hlua_load`: success, errors, memory limits, policy, libraries, unload, memory sweep. |
| `test_hlua_proxy.c` | Function proxies: calls, host functions, errors, round trips, same-proxy caching, depth, C stack in coroutines, callee pays, unloaded owner, release, third-script proxies, shared argument map, loading script is not the host, failed load. |
| `test_hlua_refs.c` | Tables and function refs: transfers both ways, events, `hlua_callref`, ref errors, strings kept alive under GC, partial results, `table_next`, `table_len`. |
| `test_hlua_sandbox.c` | The shared sandbox suite (`tests/sandbox`) through the C API on a 1 MB thread: cooperating scripts, safe host API, every attack in `attacks.txt` plus 4 custom ones, health checks after each. |
| `test_hlua_safe.c` | Safe globals, safe `load`, safe `setmetatable`, trusted scripts, `hlua_remove`. |
| `test_hlua_stack.c` | Worst-case nesting chains on a small fixed native stack (`on_small_stack`). Each must end in a Lua error, not a crash. |
| `test_smoke.c` | Runs code and a syntax error. |
| `test_cloops.c` | The charged C library loops: pattern blow-ups, `insert`/`move`/`remove`/`sort` with a lying `__len`, plain find, frontier and backreference classes, `gsub` replacements. Normal results do not run the hook. |
| `test_countsteps.c` | `lua_countsteps`: fires once per count, no-op without a hook, no call for `n <= 0`, a hook error restores yieldability, a yield from a hook is an error. |

The quick-start in `doc/hlua.md` is compiled and run by `CMakeLists.txt:86-100`. Do not change its first C block without reading that file.

## Adding a test

Add `tests/test_<name>.c`. Include `"minitest.h"`, write the test functions, and register each with `MT_RUN`. The glob at `CMakeLists.txt:58-65` uses `CONFIGURE_DEPENDS`, so the next configure builds it. Nothing else needs to change.

## Lua's official test suite

An opt-in ctest, `lua_testsuite`, runs upstream's own tests (`lua-5.5.1-tests.tar.gz` from https://www.lua.org/tests/, SHA256-pinned) with the `lua` executable built from the modified core. It checks the core changes above against stock behaviour. It does not test the hlua sandbox layer; the hlua tests cover that.

```
cmake -S . -B build -DHLUA_LUA_TESTS=ON
cmake --build build --config Release
ctest --test-dir build -C Release -R lua_testsuite --output-on-failure
```

With the option OFF (the default) nothing is downloaded and the test does not exist. With it ON, `tests/lua-tests/fetch.cmake` downloads and unpacks the suite into `build/lua-tests/` at configure time. The test runs the suite's basic mode (`lua -e_U=true all.lua`, which turns on `_soft`, `_port` and `_nomsg`) and passes when it prints `final OK`. The internal `T`/ltests mode needs a special build and is not run.

`fetch.cmake` patches two spots. A patch fails the configure if its upstream text has moved:

- `db.lua`: the tracer (`tracegc`, an always-pending finalizer that `all.lua` starts for the whole suite) is stopped before the `"crl"` hook block that forces a GC in every hook call, and restarted after `debug.sethook(nil)`. hlua keeps hooks on while `__gc` runs (`src/lgc.c`, see "Lua core changes"), so inside that block the finalizer fires line events within the line hook and breaks its line check (`db.lua`). This is an intended change, not a bug. Every other file, and the rest of `db.lua`, runs with the tracer on.
- `files.lua`: the "testing flush" block is skipped when `/dev/full` does not exist (Windows, macOS). It opens `/dev/null` and `/dev/full`, so stock Lua fails it there too.

## Known shortcuts

Grep for `shortcut:` in `hlua/` finds one:

- `hlua/hbridge.c`: `hb_queue` (reached from `hb_proxygc`) grows the release queue by one entry each time. On out-of-memory it drops the release, and the owner keeps the ref until unload. The comment says to batch if profiling shows it matters.

## Worked example: one call from the host

A script `shop` exports `buy`. The host calls it with `hlua_call(w, shop, "buy", args, n, out, maxout, &nout)`:

1. `hlua_call` (hffi.c) finds the script and checks the name. `hf_exec` checks the argument array.
2. `hf_run` takes the host state `H`, adds one to the C-call count, and increments `depth`. It runs `hf_call` protected in `H`.
3. `hf_call` runs `hf_export` in `shop` to read `exports["buy"]`. It must be a function, or the call fails with `export 'buy' is not a function`.
4. `hb_copy` (hbridge.c) copies that function into `H`. The copy is a proxy with `owner = shop`.
5. The host arguments are pushed with `hf_push` and `lua_call` runs the proxy. `hb_proxycall` finds `shop`, checks the C-call depth, and calls `hs_pcall` (hbudget.c) in `shop`.
6. `hs_pcall` refuses to run if `shop` is exhausted. Otherwise it runs `hb_trampoline`, which copies the arguments into `shop` and calls the Lua function. Steps are counted by the hook (`hw_hook`) as the code runs.
7. `hb_copier` copies the results back into `H`, or copies the error with `hb_copyerror`.
8. `hf_call` takes at most `maxout` results and writes each one with `hf_get`. Strings are anchored at this level. Tables, functions and threads get new refs that the host must release.
9. `hf_run` restores `ccalls`, `depth` and `nCcalls`. On failure, `hf_exec` releases the refs it wrote.
