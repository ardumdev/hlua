# C internals: how hlua works inside

This page is for maintainers of the C code in `hlua/`. It maps each file to what it does, names the internal structs, and walks through the call path, step metering, value bridging, safe libraries, the `scripts` view, host callbacks, error text, the Lua core changes and the tests. The public API is in [api-reference.md](api-reference.md); this page covers the code behind it.

See also: [getting-started.md](getting-started.md), [api-reference.md](api-reference.md), [sandboxing.md](sandboxing.md), [exports-and-resolver.md](exports-and-resolver.md), [callbacks-and-refs.md](callbacks-and-refs.md), [errors.md](errors.md), [README](../README.md).

Paths are relative to the repository root. Line numbers were checked against the source when this page was written.

## File map

| File | What it does |
|---|---|
| `hlua/hlua.h` | The only public C interface. |
| `hlua/hlua_int.h` | Internal structs, constants and internal function declarations, shared by the `.c` files and the white-box tests. |
| `hlua/hworld.c` | World lifecycle, the allocator (`hw_alloc`, 57-75), script loading (`hlua_load`, 147-207), unload, policy, `hlua_remove`, error text and the error cause (16-42). |
| `hlua/hbudget.c` | Step metering: the count hook (`hw_hook`, 10-30), the finalizer gate (`hs_finpause`, 39-51), the metered entry (`hs_pcall`, 58-76), the per-frame refill (`hlua_world_tick`, 78-94). |
| `hlua/hsafe.c` | Safe library wrappers (`hw_applysafe`, 38-61). |
| `hlua/hexports.c` | The read-only `scripts` global (`hx_install`, 171-178), script lookup and the resolver call (`hx_find`, 46-75), the load-cycle check (`hx_cycle`, 29-43). |
| `hlua/hbridge.c` | Copying values between states (`hb_copy`, 61-79), error copying (81-97), function proxies (122-289) and the release queue (136-146). |
| `hlua/hffi.c` | Value conversion for `hlua_Value` (1-100), the one place that charges the host C-call budget (`hf_run`, 205-236), `hlua_call` (251), tables and refs (265-325), the callback trampoline (367-428) and register/unregister (515-556). |

## Internal structs and constants

From `hlua/hlua_int.h`:

- `HScript` (6-18): one script. One `lua_State` (`L`), its `id` and `name`, its `policy`, `memused` (bytes held, kept by the allocator), `running` (nesting depth of entries through `hs_pcall`), `steps_frame` and `steps_call` (steps used), `pending` (allocation charge the hook has not seen yet), `exhausted` and `killed` (budget state), `deferred` (finalizers waiting for budget) and `loading` (the top-level chunk is running in `hlua_load`).
- `HRelease` (27): one queued registry ref, `ref`, to unref in its `owner`.
- `HCallback` (28): one host callback entry: `name`, `f`, `ud`, `global`, `owner` (0 = global) and `gen`. `f == NULL` means dead: the name is freed and the slot can be reused.
- `struct hlua_World` (30-47): `scripts` (indexed by id - 1, NULL once unloaded), `nscripts`, `nextid`, `H` (the private host state), `host` (the `HScript` that owns `H`, id 0, no limits), `pending`/`npending`/`nreleased` (the release queue), `lasterror`, `cause[256]` (host-only error cause), `resolver`/`resolver_ud`, `depth` (nesting level, used to anchor result strings), `ccalls` (the C-call count nested calls start from), `cbs`/`ncbs` (callback entries) and `cbtext` (`lasterror` holds text set by `hlua_seterror`).

Constants: `HLUA_HOOKSTEP` 1000 (VM instructions per count-hook call), `HLUA_ALLOCSTEP` 64 (bytes per charged step), `HB_MAXNEST` 100 (table nesting limit when copying), `HX_MAXLOADS` 64 (nested resolver loads), `HB_HOPLEVELS` 3 (C levels one hop adds in the owner), `HW_NOLOAD` (the only text a script sees when a resolver fails). In `hffi.c`: `HLUA_MAXARGS` 32 and `HLUA_MAXOUT` 16.

Private structs in the `.c` files:

- `HFfi` (hffi.c:11-24): one request to `hf_run`. It carries either an export call (`sc`, `name`) or a ref (`ref`) for a table or callref operation, plus the arguments and output buffers.
- `HProxy` (hbridge.c:103): a function proxy: `w`, `owner` (script id) and `ref` (a registry ref in the owner).
- `HCall` (hbridge.c:104): one proxy call in flight: the proxy, the caller state `Lc`, the owner thread `T`, argument count, base and status.
- `HLoad` (hworld.c:124): the arguments passed through `lua_pcall` to `hw_prepare`.

The host state `H` is created in `hlua_world_new` (hworld.c:83-95). Its allocator `ud` is the `host` `HScript`, so `lua_getallocf` identifies it like any script. It has no policy and no count hook. Scripts get the hook at load time (hworld.c:175).

## The allocator and the policy

`hw_alloc` (hworld.c:57-75) enforces `policy.memory`. When a growth would take `memused` over the limit, it returns NULL. Shrinks never fail (line 71). Each growth adds `(nsize - old) / HLUA_ALLOCSTEP` to `pending` (line 73). That charge reaches the step counter only at the next hook fire.

## Call path

The host calls a script export through `hlua_call`. The export is copied into `H` as a proxy, and the proxy runs the Lua function in the script:

```text
host
  hlua_call                          hffi.c:251
    hf_exec                          hffi.c:239   checks the arguments
      hf_run                         hffi.c:205   C-call budget, depth++, protected pcall in H
        hf_call          [in H]      hffi.c:102
          hf_export      [script]    hffi.c:30    raw exports[name]
          hb_copy(fn)                hbridge.c:61 script function -> proxy in H
          lua_call       [in H]      -> hb_proxycall        hbridge.c:179
            hs_pcall                 hbudget.c:58 metered entry in the owner
              hb_trampoline [script] hbridge.c:149 copies args, runs the Lua function
            hb_copier      [in H]    hbridge.c:163 copies results (or the error) back
          hf_get                     hffi.c:59    results into out, anchored per level
  hf_exec: on failure, releases the refs written into out (hffi.c:246)
```

Each hop adds a few C levels. `hf_run` and `hb_proxycall` set `nCcalls` to the larger of the two sides' counts, plus one, so the whole chain shares one `LUAI_MAXCCALLS` budget (hffi.c:214-223, hbridge.c:192-200).

## Step metering

Steps are VM instruction counts. The count hook fires every `HLUA_HOOKSTEP` (1000) instructions. Two other sources add to the count:

- allocation growth, through `pending` (hworld.c:73);
- C library loops, through `lua_countsteps` (ldebug.c:155). It decrements the hook count, so the hook fires as if that many instructions had run.

```text
VM instruction --every 1000--> count hook: hw_hook (hbudget.c:10)  --+
allocation growth --pending += bytes/64 (hworld.c:73)-------------+--> steps_frame += n
C loop --lua_countsteps(n) (ldebug.c:155)--> luaD_hook ------------+    steps_call  += n
hw_hook:
  steps_frame > steps_per_frame  -> exhausted = killed = 1
  steps_call  > steps_per_call   -> killed = 1
  killed: hook is set to fire on every instruction and raises (hbudget.c:25-29)
```

Rules that matter:

- `hs_pcall` (hbudget.c:58-76) is the metered entry. If `exhausted` is set, it does not run the code and raises `hlua: step budget exhausted` through a protected call (hs_failfast, 53-56). At the outermost entry (`running == 0`) it resets `steps_call` and clears a leftover kill (66-70). It clears the kill again on exit unless the script is exhausted (74).
- The kill is sticky. The count hook is set to 1 (hbudget.c:27), so every next instruction raises, and `pcall` cannot swallow it.
- `hlua_world_tick` (hbudget.c:78-94) resets `steps_frame` and `exhausted` for every script. For a script that is not running, it also resets `steps_call`, clears the kill, and runs finalizers deferred for budget (`deferred`, line 90). Then it calls `hb_release`.
- Finalizers: `hworld.c:176` sets `G(L)->finpause = hs_finpause`. While the script is killed, exhausted or over its per-call limit, `hs_finpause` returns 1 and the finalizer stays queued (hbudget.c:47-49). At close (`GCSTPCLS`), each finalizer gets a fresh budget (41-46).
- `hlua_usage` reports `steps_frame + pending` (hworld.c:239).

## Bridge and proxies

`hbridge.c` copies values between states. Its rules are in the comment at `hlua_int.h` before `hb_copy`: it never raises or runs metamethods in the source state, and both states must be world-owned.

- `copyvalue` (hbridge.c:33-59) handles nil, booleans, numbers, strings, tables and functions. Other types raise `hlua: cannot pass a %s value`.
- Strings are mapped by their `TString` pointer, so N references to one long string copy it once (43-54).
- `copytable` (12-31) copies raw key/value pairs with `lua_next`. Shared and cyclic tables reuse their copy through a map table, and nesting past `HB_MAXNEST` raises. Metatables are not copied.
- `hb_copy` and `hb_copyn` (61-79) create one map per call. `hb_copyn` shares the map across N values.
- `hb_copyerror` (81-97) always pushes a string. A non-string error becomes `(error object is a %s value)`.

Function proxies (hbridge.c:215-289): when a function crosses to another state, hlua pushes a C closure, `hb_proxycall`, with an `HProxy` userdata as upvalue 1. The userdata has the `hlua.proxy` metatable with `__gc`. The original function is anchored in its owner with a registry ref (`hb_mkref`, 111-114).

- Proxies are cached in the registry table `hlua.proxycache`, with weak values, under the key `"<owner id>:<pointer>"` (245-262). Copying the same function twice gives the same proxy.
- A proxy that comes back to its owner is replaced by the original (233-236). A proxy of a third script points straight at that script (237-243).
- `hb_proxygc` (122-134) only appends an `HRelease` to `w->pending`. It never touches another state.
- `hb_release` (136-146) unrefs the queued refs in their owners, popping from the end. It runs from `hlua_world_tick`.
- `hb_proxycall` (179-210) finds the owner. If the owner has been unloaded, it raises `hlua: called function's script was unloaded`. It then runs the call through `hs_pcall` in the owner, copies the results back with `hb_copier`, and copies the error with `hb_copyerror`.

Worked trace of one proxy call, for a script function `f` that a script copied out to the host: the host calls the proxy, `hb_proxycall` checks the owner, `hs_pcall` meters the call in the owner, `hb_trampoline` runs `f` there, and `hb_copier` copies the results (or the error) back to the caller.

## Safe libraries

Untrusted scripts get the safe set. `hw_prepare` (hworld.c:127-139) opens the libraries and then calls `hw_applysafe` unless the policy has `HLUA_LIB_TRUSTED`:

- `hlua_load` removes `HLUA_LIB_PACKAGE`, `HLUA_LIB_DEBUG` and `HLUA_LIB_IO` unless the policy is trusted (hworld.c:183-186). Trusted scripts run unmodified libraries.
- `hw_applysafe` (hsafe.c:38-61) sets `dofile`, `loadfile` and `collectgarbage` to nil, sets `string.dump` to nil, and clears every `os` function except `clock`, `date`, `difftime` and `time`. Missing globals are skipped (hs_wrap, 31-36).
- `load` is wrapped (hs_load, 7-15) so the mode is always `"t"`, which forbids binary chunks.
- `setmetatable` is wrapped (hs_setmetatable, 18-29) so a metatable with `__gc` raises `__gc metamethods are not allowed`. Finalizers run at unpredictable points, so untrusted code stays out of them.

## The `scripts` view

`hx_install` (hexports.c:171-178) sets a global, `scripts`, that is a table with a metatable. Its `__newindex` raises `scripts is read-only`, and `getmetatable` returns `false`. Each script's load also creates an empty `exports` global (hworld.c:131-132).

- `hx_scripts` (139-169) is `scripts.__index`. It rejects names with an embedded NUL. For its own name, it returns the script's own `exports` table (143-148). For any other name, it calls `hx_find` and caches one read-only view per name in the registry table `hlua.views`.
- `hx_plainname` (130-136) allows only `[A-Za-z0-9_.-]`, at most 64 characters, with no `..`. Only names that pass are sent to the resolver. This is a check at a trust boundary, so keep it.
- `hx_find` (46-75) returns a loaded script. If it is missing and a resolver is set, the resolver runs inside the caller's C-call budget. Its error is replaced by `HW_NOLOAD`, so the resolver's text stays with the host (line 69). Nested loads are limited by `HX_MAXLOADS` and by the C-call count.
- `hx_cycle` (29-43) raises `hlua: cyclic load: a -> b -> ...` when a script asks for a script that is still loading. It also sets the cause.
- `hx_index` (104-127) reads `exports[key]` from the target state with raw gets. Only string, number and boolean keys are accepted; other key types return nil (109-112). The key is copied from the caller, and the caller pays for that copy (119-120).

## Host callbacks

Entries live in `w->cbs`. The index is the trampoline's upvalue, and `gen` tells old trampolines apart from a reused slot. Relevant code: `hffi.c:327-556`.

- `hlua_register` (525-556): it validates the name (plain global, no dot), frees the old entry for the same scope and name, and reuses a dead slot if there is one. Reusing a slot bumps its `gen` (542-544). The new entry is then installed in the target scripts with `hf_installin`. If any install fails, `hf_kill` removes the entry, so the host never sees a half-installed callback.
- Installation: `hf_setcb` (431-442) does a raw set of the global to a closure with four upvalues: the world, the index, the `gen` and the name. `hf_installall` (444-447) installs global entries into each new script. `hw_prepare` calls it before the chunk runs (hworld.c:134), so a loading script sees them.
- The trampoline `hf_cbtramp` (367-428) copies its `HCallback` entry first, since `hlua_register` may move the array. If the entry is dead or the `gen` does not match, it raises `hlua: callback '<name>' was unregistered` (380-381).
- Arguments are copied into `H` with `hb_copyn` (one dedup map) and converted with `hf_get` at the current level (hf_cbargs, 330-339). The caller pays for that copy (388).
- The host function runs with `w->depth` incremented (398-400). Its results are copied out before any script code runs: `hf_cbget` (342-350) reads them onto `H`, and `hf_cbput` (353-364) copies them into the script (414-424).
- Error text: `hw_seterrc(w, "")` clears a stale error first (397). Only text set by this callback's own `hlua_seterror` reaches the script, through `cbtext` (402-403). Otherwise the script sees `callback failed` (406).
- `hlua_unregister` (515-523) calls `hf_killname`, which calls `hf_kill` (488-498) for each live match. `hf_kill` sets `f = NULL`, removes the trampoline from each script that holds it with `hf_uninstall` (456-471), and frees the name. `hf_uninstall` removes a global only if it is still that entry's trampoline. It also restores a live global of the same name that a per-script entry had hidden (467-469).
- `hf_unloaded` (509-513) kills the entries owned by a script being unloaded. Its state is freed right after, so nothing needs uninstalling.

## Error text and the cause

The script only ever sees the message the host returned or a fixed string. The cause of a hidden failure (for example, a call-depth limit that makes a resolver load fail) is kept for the host.

- `hw_seterr` (hworld.c:17-28) sets `lasterror` and clears `cbtext`. If the message is the `HW_NOLOAD` text and the call is outermost (`ccalls == 0`), it appends `(cause: ...)` from `w->cause`, then clears the cause. A caught failure never tags a later error.
- `hw_setcause` (36-42) stores hlua's own text. Anything over 255 characters is cut and ends in `...`.
- `hw_enter` (32-34) clears the cause at the start of each outermost call.
- Causes are set in `hx_cycle` (hexports.c:41), in the load-depth check (55) and in the C-call check (60), and in `hf_run` (hffi.c:218).
- `hw_seterrc` (hworld.c:30) is the host-only variant. `hlua_seterror` (hworld.c:120-122) sets the text and `cbtext`, so a callback's own text can reach its script.

## Lua core changes

The Lua 5.5.1 core under `src/` is changed in these places. Each change is marked `hlua:` in its comment.

| File | Lines | Change and why |
|---|---|---|
| `src/lua.h` | 485 | Declares `lua_countsteps`. |
| `src/ldebug.c` | 147-169 | Implements `lua_countsteps(L, n)`. It charges `n` to the count hook without running code, so C library loops are metered. Skipped inside a non-hookable context, but the count is still refilled. |
| `src/ldebug.c` | 872-878 | The error handler runs with `allowhook = 1`, even when the error came from a hook, so it is metered. `allowhook` is restored after the call. |
| `src/lgc.c` | 979-989 | Finalizers run with hooks on, so limits meter them. A budget kill inside a finalizer becomes a `__gc` warning. `allowhook` is restored after the call. |
| `src/lgc.c` | 998-1002 | The `finpaused(L)` macro calls the host gate `G(L)->finpause`. |
| `src/lgc.c` | 1010 | `callallpendingfinalizers` stops while the gate is closed, except when closing (`GCSTPCLS`). |
| `src/lgc.c` | 1679 | `singlestep`, in `GCScallfin`, does not start a finalizer while the gate is closed. |
| `src/lstate.h` | 371 | Adds `finpause` to `global_State`. |
| `src/lstate.c` | 317 | `luaE_resetthread` sets `allowhook = 1`, so a thread killed from a hook still runs its `__close` metered. |
| `src/lstate.c` | 360 | `lua_newstate` sets `g->finpause = NULL`. hlua sets it per script (hworld.c:176). |
| `src/lstrlib.c` | 473, 478-906 | `CLAMPSTEPS` (473) clamps a size to `INT_MAX`. The string library charges its scans and loops with `lua_countsteps`: `singlematch` (478), `matchbalance` (507, 513), `max_expand` (524), `match_capture` (578), `match` (590, 625), `lmemfind` (696, 702), `str_find_aux` (811), `add_s` (906). |
| `src/ltablib.c` | 90-281 | The table library charges one step per operation or comparison: `tinsert` (90), `tremove` (114), `tmove` (146, 153), `tconcat` (182), `tunpack` (223), `sort_comp` (281). |

## Tests

Each `tests/test_*.c` file is a separate executable run by ctest with a 60-second timeout (`CMakeLists.txt:51-59`). The shared helpers are in `tests/minitest.h`.

| Test file | What it covers |
|---|---|
| `test_hlua_bridge.c` | `hb_copy` and `hb_copyerror`: scalars, tables, metamethods not called, unsupported types, nesting, long strings not amplified. |
| `test_hlua_budget.c` | Step metering: frame loops, handlers and finalizers metered, deferred finalizers, kill re-arming, exhaustion until the tick, call limits, nested entry, tick while running, allocation charge, trusted scripts, pattern cost. |
| `test_hlua_call.c` | `hlua_call`: value types, multiple results, errors, budget, string lifetime, anchors, call-chain depth. |
| `test_hlua_callbacks.c` | `hlua_register`: global and per-script callbacks, table and function args, reentrant args, result types, errors through proxies, depth, unload during a callback, argument cost, error text, unregister, dead-slot reuse, re-register, unload. |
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

The quick-start in `doc/hlua.md` is compiled and run by `CMakeLists.txt:61-75`. Do not change its first C block without reading that file.

## Adding a test

Add `tests/test_<name>.c`. Include `"minitest.h"`, write the test functions, and register each with `MT_RUN`. The glob at `CMakeLists.txt:51-59` uses `CONFIGURE_DEPENDS`, so the next configure builds it. Nothing else needs to change.

## Lua's official test suite

An opt-in ctest, `lua_testsuite`, runs upstream's own tests (`lua-5.5.1-tests.tar.gz` from https://www.lua.org/tests/, SHA256-pinned) with the `lua` executable built from the modified core. It checks the core changes above against stock behaviour. It does not test the hlua sandbox layer; the hlua tests cover that.

```
cmake -S . -B build -DHLUA_LUA_TESTS=ON
cmake --build build --config Release
ctest --test-dir build -C Release -R lua_testsuite --output-on-failure
```

With the option OFF (the default) nothing is downloaded and the test does not exist. With it ON, `tests/lua-tests/fetch.cmake` downloads and unpacks the suite into `build/lua-tests/` at configure time. The test runs the suite's basic mode (`lua -e_U=true all.lua`, which turns on `_soft`, `_port` and `_nomsg`) and passes when it prints `final OK`. The internal `T`/ltests mode needs a special build and is not run.

`fetch.cmake` patches two spots. A patch fails the configure if its upstream text has moved:

- `db.lua`: the tracer (`tracegc`, an always-pending finalizer that `all.lua` starts for the whole suite) is stopped before the `"crl"` hook block that forces a GC in every hook call, and restarted after `debug.sethook(nil)`. hlua keeps hooks on while `__gc` runs (`src/lgc.c`, see "Lua core changes"), so inside that block the finalizer fires line events within the line hook and breaks its line check (`db.lua:371`). This is an intended change, not a bug. Every other file, and the rest of `db.lua`, runs with the tracer on.
- `files.lua`: the "testing flush" block is skipped when `/dev/full` does not exist (Windows, macOS). It opens `/dev/null` and `/dev/full`, so stock Lua fails it there too.

## Known shortcuts

Grep for `shortcut:` in `hlua/` finds one:

- `hlua/hbridge.c:127`: `hb_proxygc` grows the release queue by one entry each time. On out-of-memory it drops the release, and the owner keeps the ref until unload. The comment says to batch if profiling shows it matters.

## Worked example: one call from the host

A script `shop` exports `buy`. The host calls it with `hlua_call(w, shop, "buy", args, n, out, maxout, &nout)`:

1. `hlua_call` (hffi.c:251) finds the script and checks the name. `hf_exec` (239) checks the argument array.
2. `hf_run` (205) takes the host state `H`, adds one to the C-call count, and increments `depth`. It runs `hf_call` protected in `H`.
3. `hf_call` (102) runs `hf_export` in `shop` (30) to read `exports["buy"]`. It must be a function, or the call fails with `export 'buy' is not a function`.
4. `hb_copy` (hbridge.c:61) copies that function into `H`. The copy is a proxy with `owner = shop`.
5. The host arguments are pushed with `hf_push` (40) and `lua_call` runs the proxy. `hb_proxycall` (179) finds `shop`, checks the C-call depth, and calls `hs_pcall` (58) in `shop`.
6. `hs_pcall` refuses to run if `shop` is exhausted. Otherwise it runs `hb_trampoline` (149), which copies the arguments into `shop` and calls the Lua function. Steps are counted by the hook (`hw_hook`) as the code runs.
7. `hb_copier` (163) copies the results back into `H`, or copies the error with `hb_copyerror`.
8. `hf_call` takes at most `maxout` results and writes each one with `hf_get` (59). Strings are anchored at this level. Tables and functions get new refs that the host must release.
9. `hf_run` restores `ccalls`, `depth` and `nCcalls`. On failure, `hf_exec` releases the refs it wrote (246).
