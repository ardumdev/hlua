# Sandboxing: libraries, memory and step budgets

This page covers the policy a host sets on each script: which libraries it gets, how much memory it may hold, and how many VM steps it may run per frame and per call. It explains what safe mode removes, how steps are counted, what the script sees when it hits a limit, and how to read usage back. For the threat model and the overall design, see the [embedding guide](../../hlua.md).

See also: [Getting started](getting-started.md) · [API reference](api-reference.md) · [Exports and resolver](exports-and-resolver.md) · [Errors](errors.md) · [Plain Lua](plain-lua.md)

## The policy

Each script has one `hlua_Policy`:

```c
typedef struct hlua_Policy {
  uint32_t libs;             /* HLUA_LIB_*, HLUA_NOEXPORT, HLUA_NOIMPORT bits; used only by hlua_load */
  uint64_t memory;           /* max bytes the script's state may hold; 0 = unlimited */
  uint64_t steps_per_frame;  /* VM steps per frame (refilled by hlua_world_tick); 0 = unlimited */
  uint64_t steps_per_call;   /* VM steps per entry into the script; 0 = unlimited */
} hlua_Policy;
```

| Field | Set by | Changeable later | Notes |
|---|---|---|---|
| `libs` | `hlua_load` | no | Fixed at load. |
| `memory` | `hlua_load`, `hlua_policy` | yes | Bytes, exact per script state. |
| `steps_per_frame` | `hlua_load`, `hlua_policy` | yes | Refilled by `hlua_world_tick`. |
| `steps_per_call` | `hlua_load`, `hlua_policy` | yes | Applies to each entry into the script. |

Passing `NULL` as the policy to `hlua_load` gives safe libraries and no limits. A trusted script with no limits uses `HLUA_LIBS_ALL` with zeros.

## Libraries

`libs` is a bit set. `hlua_load` opens only the libraries whose bits are set. A library that is not opened is `nil` in the script.

| Bit | Library | Safe mode (no `HLUA_LIB_TRUSTED`) | With `HLUA_LIB_TRUSTED` |
|---|---|---|---|
| `HLUA_LIB_BASE` | base | Opened. `tostring` and `print` show an opaque per-state id instead of an address for tables, functions and userdata (also `string.format('%p')`). `dofile`, `loadfile` and `collectgarbage` are removed. `load` accepts text only. `setmetatable` refuses `__gc`. | Opened unmodified. |
| `HLUA_LIB_PACKAGE` | package, `require` | Never opened. | Opened unmodified. |
| `HLUA_LIB_COROUTINE` | coroutine | Opened. `coroutine.resume`, `coroutine.status` and `coroutine.close` are wrapped so they also accept thread proxies from other scripts (see [What crosses between scripts](exports-and-resolver.md#what-crosses-between-scripts)). | Opened. `coroutine.resume`, `coroutine.status` and `coroutine.close` are wrapped so they also accept thread proxies from other scripts (see [What crosses between scripts](exports-and-resolver.md#what-crosses-between-scripts)). |
| `HLUA_LIB_DEBUG` | debug | Never opened. | Opened unmodified. |
| `HLUA_LIB_IO` | io | Never opened. | Opened unmodified. |
| `HLUA_LIB_MATH` | math | Opened. | Opened unmodified. |
| `HLUA_LIB_OS` | os | Only `clock`, `date`, `difftime` and `time` remain. On Windows `os.date` raises `time out-of-bounds` for times outside the supported range. | Opened unmodified. |
| `HLUA_LIB_STRING` | string | Opened, without `string.dump`. | Opened unmodified. |
| `HLUA_LIB_TABLE` | table | Opened. | Opened unmodified. |
| `HLUA_LIB_UTF8` | utf8 | Opened. | Opened unmodified. |
| `HLUA_LIB_EVENTS` | `subscribe`, `unsubscribe`, `event_set`, `fire` | Opened. | Opened. |

The rules, from `hlua_load` and `hw_applysafe`:

- Without `HLUA_LIB_TRUSTED`, the `PACKAGE`, `DEBUG` and `IO` bits are dropped even if you set them.
- `HLUA_LIB_TRUSTED` opens the chosen libraries unmodified. It does not add any library by itself.
- The presets are `HLUA_LIBS_SAFE` (base, coroutine, math, os, string, table, utf8, events, with the safe wrappers) and `HLUA_LIBS_ALL` (every library, unmodified, plus `HLUA_LIB_TRUSTED`).
- `libs` is fixed at load. `hlua_policy` ignores it.
- `libs` also carries `HLUA_NOEXPORT` and `HLUA_NOIMPORT`, which limit how scripts read each other; see [Granular export control](#granular-export-control).

## Memory

`memory` is the most bytes the script's state may hold. An allocation that would go over the limit fails, and the script sees `not enough memory`. Freeing memory is always allowed, so a script over the limit can still shrink. `hlua_usage` reports the current byte count.

### What copies cost

Values that cross between states are copied: callback arguments and results, export calls and their results, and reads of `scripts.<name>`. The copy is built in the destination: the host state for callbacks and `hlua_call` results, the reading script for `scripts.<name>`. While one copy runs, the destination may grow by at most twice the source script's `memory` limit (the copy plus its bookkeeping; anything the source can hold fits). A bigger copy fails with `not enough memory`, which reaches the copying script or the host as the usual error of that call. A source without a memory limit (a trusted script with `memory = 0`, or the host) has no per-copy cap.

### The host state's cap

The host state holds every callback argument, every `hlua_call` result and every ref you keep. Cap it with `hlua_policy(w, 0, &p)`: only `p.memory` is used, the other fields are ignored. `hlua_usage(w, 0, &mem, &steps)` reports its bytes (`steps` is always 0). The default is 0, no cap. A good start is the refs your game keeps plus twice the largest script limit, with room to spare, for example 64 MB. When the host state hits its cap, the running `hlua_*` call fails with `not enough memory`; a script whose callback arguments did not fit sees the same error. `hlua_collect(w, 0)` is refused: the host state is collected as it allocates.

### Garbage and buffers

A script at its memory limit may hold garbage. When an allocation fails, Lua collects once and retries (an emergency collection, no finalizers). This also covers the buffers behind `string.rep`, `table.concat`, `string.format` and `gsub`, so such a script can use them again after dropping references. It is skipped while a finalizer runs or the state closes; there a buffer that does not fit fails with `not enough memory`.

## Steps

A step is one unit of work. Steps come from three sources:

- **VM instructions.** A count hook fires every 1000 instructions (`HLUA_HOOKSTEP`) and charges 1000 steps each time. A limit is therefore enforced to within about one hook interval.
- **C library work.** Pattern matching, `table.concat`, `sort` and similar loops are charged too, as are string ordering and long-string `==` (1 step per 64 bytes), `math.min`/`max`, `utf8.char`/`len`, and compilation (1 step per 8 source bytes of `load`/`hlua_load`, plus the compiler's quadratic loops). A coroutine continues its resumer's count window, so short coroutines are not free. See the Policy section of the [embedding guide](../../hlua.md) for the full list.
- **Allocations.** Every 64 bytes allocated costs 1 step (`HLUA_ALLOCSTEP`). The charge is added to the next count hook, so a single large allocation followed by no Lua instructions does not stop the script in that call. The next instructions the script runs do.

There are two budgets:

- `steps_per_frame` covers all calls since the last `hlua_world_tick`. When it runs out, every call into the script fails at once with `hlua: step budget exhausted`, until the host ticks again. Call `hlua_world_tick` once per frame.
- `steps_per_call` covers one entry into the script, counted from the outermost entry. When it runs out, the call fails with `hlua: call step limit exceeded`. Cross-script calls count against the callee, as described in the [embedding guide](../../hlua.md).

Both errors behave the same way:

- `pcall` cannot catch them. The error keeps being raised on every instruction until the call ends, so the script cannot continue inside the same call.
- Message handlers (`xpcall`) and `__close` handlers are metered too.
- The error text has no position prefix. Ordinary script errors do, for example `mod:1: __gc metamethods are not allowed`.

### What the script sees at each limit

| Limit reached | Error text | Caught by `pcall`? | Next call |
|---|---|---|---|
| `memory` | `not enough memory` | Yes. | Works. |
| `steps_per_frame` | `hlua: step budget exhausted` | No. | Fails at once until `hlua_world_tick`. |
| `steps_per_call` | `hlua: call step limit exceeded` | No. | Works. |

### Finalizers

Safe scripts cannot set `__gc`: `setmetatable` refuses it. Trusted scripts can. Their finalizers are metered like any other code. A finalizer that comes due while the script is out of budget is kept in the queue and runs at the next `hlua_world_tick`. Finalizers that run when a script is unloaded, or the world is freed, get a fresh budget each.

### A kill cannot be swallowed by a coroutine

After a step limit is hit, every thread of the script raises again on its next instruction. A script cannot hide the error by running the loop in a coroutine and returning: `coroutine.resume`, `coroutine.wrap`, `coroutine.close`, nested coroutines and `pcall` or `xpcall` inside a coroutine all see the error again. A call that was killed never returns `HLUA_OK` to the host: `hlua_call` returns `HLUA_ERROR` with the step-limit text, even when the script returned normally. Coroutines the script did not touch keep their normal hook until they run again.

## What a script can reach

The set of globals, library fields and metatables a script can reach is pinned by an allowlist, not by a blacklist of known-bad names. With `HLUA_LIB_EVENTS` that set includes the four event globals `subscribe`, `unsubscribe`, `event_set` and `fire`: they only reach other scripts' handlers through the event rules (copies of the fields, the firer's writable list, each handler under its own budget; see [callbacks and refs, section 6](callbacks-and-refs.md#6-events-subscribers-can-change-or-cancel)). The game-loop test loads a script that walks everything reachable from `_G` (every library field, the string metatable, the metatable of every table it meets, and `scripts.core`) under each of the four policies (mod, private, isolated, trusted) and compares the list with `tests/gameloop/surface.txt`. A new global, or a library field that appears or goes missing, fails the test in the C, Rust and C# hosts. Rewiring `_ENV`, or `load` with an env table of `_G`, reaches none of the removed names, and a binary chunk is still refused.

## Changing the policy at runtime

`hlua_policy(w, s, &p)` sets `memory`, `steps_per_frame` and `steps_per_call`. The `libs` field is ignored. With `s == 0` it sets only the host state's `memory` (see [The host state's cap](#the-host-states-cap)). A value of 0 removes that limit. Lowering `memory` below the current use does not fail at once; the next allocation that grows the state fails.

## Removing functions

`hlua_remove(w, s, "string.rep")` removes a field from one script's environment. The path can be one function (`"os.time"`) or a whole library (`"os"`). It only affects that script. A missing last key is fine. If an intermediate name is missing or not a table, the call fails with `not a table: <path so far>`, for example `not a table: math.sin` for `"math.sin.x"`.

## Monitoring usage

`hlua_usage(w, s, &mem, &steps)` reads two numbers. `mem` is the script's current byte count. `steps` is the steps used since the last tick, including allocation charges the hook has not yet seen. Either pointer may be `NULL`.

## Recipes

Each recipe is a short, complete idea. In every snippet `w` is a world from `hlua_world_new()`, and `load_script` and `call_text` are the two small helpers in the setup block below. Every snippet marked **Test:** is compiled and run by the test suite (each runs as the body of a function after that setup block); the output shown is what it prints.

**Setup:** used by every C example on this page

```c
#include <stdio.h>
#include <string.h>
#include "hlua.h"

static hlua_World *w;
static void docex_begin(void) { w = hlua_world_new(); }
static void docex_end(void) { hlua_world_free(w); }

/* Loads a script and returns its id, or 0 on failure. */
static hlua_Script load_script(hlua_World *w, const char *name, const char *code,
                               const hlua_Policy *policy) {
  return hlua_load(w, name, code, strlen(code), policy);
}

/* Calls an export with no arguments and prints the string it returns, or the error. */
static void call_text(hlua_World *w, hlua_Script s, const char *name) {
  hlua_Value out[1];
  int32_t n = 0;

  if (hlua_call(w, s, name, NULL, 0, out, 1, &n) != HLUA_OK)
    printf("%s -> error: %s\n", name, hlua_lasterror(w));
  else if (n == 1 && out[0].type == HLUA_STRING)
    printf("%s -> %.*s\n", name, (int)out[0].len, out[0].str);
  else
    printf("%s -> ok\n", name);
}
```

### Safe libraries and trusted libraries

Passing `NULL` as the policy gives safe libraries and no limits. This script reports which dangerous functions it can see.

**Test:** `doc_example_c_sandboxing_safe_libs`

```c
const char *code =
  "exports.check = function()\n"
  "  return type(io) .. ' ' .. type(os.execute) .. ' ' .. type(string.dump) .. ' ' .. type(os.time)\n"
  "end\n";

hlua_Script s = load_script(w, "mod", code, NULL);
call_text(w, s, "check");
```

Output:

```text
check -> nil nil nil function
```

A trusted core script that you wrote yourself can ask for every library, unmodified, with no limits:

**Test:** `doc_example_c_sandboxing_trusted_libs`

```c
const char *code =
  "exports.check = function()\n"
  "  return type(io) .. ' ' .. type(os.execute) .. ' ' .. type(string.dump) .. ' ' .. type(os.time)\n"
  "end\n";

hlua_Policy core = {HLUA_LIBS_ALL, 0, 0, 0};
hlua_Script s = load_script(w, "core", code, &core);
call_text(w, s, "check");
```

Output:

```text
check -> table function function function
```

### Stop an endless loop (per-call limit)

`steps_per_call` ends a call that runs too long. The error is not catchable with `pcall`, and the next call works.

**Test:** `doc_example_c_sandboxing_call_limit`

```c
const char *code =
  "exports.spin = function() while true do end end\n"
  "exports.trap = function()\n"
  "  pcall(function() while true do end end)\n"
  "  return 'survived'\n"
  "end\n"
  "exports.ok = function() return 'fine' end\n";

hlua_Policy mod = {HLUA_LIBS_SAFE, 0, 0, 10000};
hlua_Script s = load_script(w, "mod", code, &mod);

call_text(w, s, "spin");
call_text(w, s, "trap");
call_text(w, s, "ok");
```

Output:

```text
spin -> error: hlua: call step limit exceeded
trap -> error: hlua: call step limit exceeded
ok -> fine
```

### Stop a script that eats memory

An allocation over the `memory` limit fails with `not enough memory`. The script state is still usable afterwards.

**Test:** `doc_example_c_sandboxing_memory_limit`

```c
const char *code =
  "exports.grow = function() return #string.rep('x', 2 << 20) end\n"
  "exports.small = function() return 'fine' end\n";

hlua_Policy mod = {HLUA_LIBS_SAFE, 1u << 20, 0, 0};
hlua_Script s = load_script(w, "mod", code, &mod);

call_text(w, s, "grow");
call_text(w, s, "small");
```

Output:

```text
grow -> error: not enough memory
small -> fine
```

The `grow` export asks for a 2 MB string against a 1 MB limit, so it fails before any steps are spent. A loop that grows a table would use up the per-call limit first.

### Share a frame budget

`steps_per_frame` is shared by all calls into the script until the next `hlua_world_tick`. Here the first call fits, then the budget is gone.

**Test:** `doc_example_c_sandboxing_frame_budget`

```c
const char *code =
  "exports.work = function()\n"
  "  local n = 0\n"
  "  for i = 1, 3000 do n = n + i end\n"
  "  return 'done'\n"
  "end\n";

hlua_Policy mod = {HLUA_LIBS_SAFE, 0, 10000, 0};
hlua_Script s = load_script(w, "mod", code, &mod);

for (int i = 1; i <= 3; i++) {
  printf("call %d: ", i);
  call_text(w, s, "work");
}

/* A new frame refills the budget. */
hlua_world_tick(w);
printf("after tick: ");
call_text(w, s, "work");
```

Output:

```text
call 1: work -> done
call 2: work -> error: hlua: step budget exhausted
call 3: work -> error: hlua: step budget exhausted
after tick: work -> done
```

The exact call that runs out depends on how many steps each call uses.

### Read usage back

`hlua_usage` reports the current bytes and the steps used since the last tick. The exact numbers vary a little between runs, so this example prints only comparisons.

**Test:** `doc_example_c_sandboxing_usage`

```c
const char *code =
  "exports.work = function()\n"
  "  for i = 1, 3000 do end\n"
  "  return 'done'\n"
  "end\n";

hlua_Script s = load_script(w, "mod", code, NULL);
uint64_t mem = 0, before = 0, after = 0;

hlua_usage(w, s, &mem, &before);
call_text(w, s, "work");
hlua_usage(w, s, &mem, &after);

printf("memory in use: %s\n", mem > 0 ? "yes" : "no");
printf("steps went up: %s\n", after > before ? "yes" : "no");
```

Output:

```text
work -> done
memory in use: yes
steps went up: yes
```

### Tighten the policy at runtime

`hlua_policy` replaces `memory`, `steps_per_frame` and `steps_per_call` on a loaded script. It ignores `libs`.

**Test:** `doc_example_c_sandboxing_policy_runtime`

```c
const char *code = "exports.ok = function() return 'fine' end\n";

hlua_Policy loose = {HLUA_LIBS_SAFE, 4u << 20, 100000, 10000};
hlua_Script s = load_script(w, "mod", code, &loose);

/* Keep the memory and per-call limits, lower the frame budget to 5000 steps. */
hlua_Policy tight = {HLUA_LIBS_SAFE, 4u << 20, 5000, 10000};
int st = hlua_policy(w, s, &tight);

printf("hlua_policy: %s\n", st == HLUA_OK ? "ok" : "error");
call_text(w, s, "ok");
```

Output:

```text
hlua_policy: ok
ok -> fine
```

### Remove one function or a whole library

`hlua_remove` removes a field from one script's environment. Both `string.rep` and `("x"):rep` are gone afterwards, and other scripts are not affected.

**Test:** `doc_example_c_sandboxing_remove_function`

```c
const char *code =
  "exports.check = function()\n"
  "  return type(string.rep) .. ' ' .. type(('x').rep) .. ' ' .. type(string.upper)\n"
  "end\n";

hlua_Script s = load_script(w, "mod", code, NULL);
hlua_remove(w, s, "string.rep");
call_text(w, s, "check");
```

Output:

```text
check -> nil nil function
```

An intermediate name that is missing or not a table fails the call:

**Test:** `doc_example_c_sandboxing_remove_bad_path`

```c
hlua_Script s = load_script(w, "mod", "exports.x = 1", NULL);

if (hlua_remove(w, s, "math.sin.x") != HLUA_OK)
  printf("error: %s\n", hlua_lasterror(w));
```

Output:

```text
error: not a table: math.sin
```

The path can name a single function, like `os.time`, or a whole library, like `os`:

**Test:** `doc_example_c_sandboxing_remove_library`

```c
const char *code =
  "exports.check = function()\n"
  "  return 'os: ' .. type(os) .. ', os.time: ' .. type(os and os.time)\n"
  "    .. ', os.clock: ' .. type(os and os.clock)\n"
  "end\n";

/* One function: only os.time goes, the rest of os stays. */
hlua_Script one = load_script(w, "one", code, NULL);
hlua_remove(w, one, "os.time");
call_text(w, one, "check");

/* The whole library: the global os is gone. */
hlua_Script all = load_script(w, "all", code, NULL);
hlua_remove(w, all, "os");
call_text(w, all, "check");
```

Output:

```text
check -> os: table, os.time: nil, os.clock: function
check -> os: nil, os.time: nil, os.clock: nil
```

Removing a whole table only removes that global name. Two things can still reach the library:

- **String methods.** Strings keep their methods through the string metatable, so after removing `string`, `("x"):rep(3)` still works. To take a string function away, remove the function itself (for example `string.rep`), which removes it from both places.
- **`require` in trusted scripts.** A trusted script (all libraries) can get a removed library back with `require("os")`. Safe scripts have no `require`.

To keep a whole library out from the start, leave its bit out of `libs` when you load the script.

**Test:** `doc_example_c_sandboxing_remove_string`

```c
const char *code =
  "exports.check = function()\n"
  "  return 'string: ' .. type(string) .. ', (\"x\"):rep: ' .. type(('x').rep)\n"
  "end\n";

hlua_Script s = load_script(w, "mod", code, NULL);
hlua_remove(w, s, "string");
call_text(w, s, "check");
```

Output:

```text
check -> string: nil, ("x"):rep: function
```

### Granular export control

Two opt-in bits in `libs` limit how scripts read each other's `exports` (see [Restricting exports](exports-and-resolver.md#restricting-exports) for the full rules and the per-key `trustedonly` table). They are fixed at load.

- `HLUA_NOEXPORT`: other scripts cannot read this script's exports. The host's `hlua_call` still works.
- `HLUA_NOIMPORT`: this script cannot read other scripts' exports. Its own still work, and it can still export.

A mod is usually loaded with both: it can neither be read by other mods nor read them.

**Test:** `doc_example_c_sandboxing_noexport`

```c
const char *inv = "exports.add = function() return 'added' end\n";
const char *peek =
  "exports.peek = function()\n"
  "  local ok, err = pcall(function() return scripts.inventory.add end)\n"
  "  return err\n"
  "end\n";

hlua_Policy locked = { HLUA_LIBS_SAFE | HLUA_NOEXPORT, 0, 0, 0 };
hlua_Script inventory = load_script(w, "inventory", inv, &locked);
hlua_Script player = load_script(w, "player", peek, NULL);

call_text(w, player, "peek");
call_text(w, inventory, "add");
```

Output:

```text
peek -> player:2: hlua: script 'inventory' does not export to other scripts
add -> added
```

With `HLUA_NOIMPORT` the reader is the restricted one. The script below can still read its own exports:

**Test:** `doc_example_c_sandboxing_noimport`

```c
const char *inv = "exports.add = function() return 'added' end\n";
const char *code =
  "exports.n = 1\n"
  "exports.peek = function()\n"
  "  local ok, err = pcall(function() return scripts.inventory.add end)\n"
  "  return err\n"
  "end\n"
  "exports.own = function() return tostring(scripts.mod.n) end\n";

load_script(w, "inventory", inv, NULL);
hlua_Policy blind = { HLUA_LIBS_SAFE | HLUA_NOIMPORT, 0, 0, 0 };
hlua_Script mod = load_script(w, "mod", code, &blind);

call_text(w, mod, "peek");
call_text(w, mod, "own");
```

Output:

```text
peek -> mod:3: hlua: script 'mod' may not use other scripts' exports
own -> 1
```
