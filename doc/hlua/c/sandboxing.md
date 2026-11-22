# Sandboxing: libraries, memory and step budgets

This page covers the policy a host sets on each script: which libraries it gets, how much memory it may hold, and how many VM steps it may run per frame and per call. It explains what safe mode removes, how steps are counted, what the script sees when it hits a limit, and how to read usage back. For the threat model and the overall design, see the [embedding guide](../../hlua.md).

See also: [Getting started](getting-started.md) · [API reference](api-reference.md) · [Exports and resolver](exports-and-resolver.md) · [Errors](errors.md)

## The policy

Each script has one `hlua_Policy`:

```c
typedef struct hlua_Policy {
  uint32_t libs;             /* HLUA_LIB_* bits; used only by hlua_load */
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
| `HLUA_LIB_BASE` | base | Opened. `dofile`, `loadfile` and `collectgarbage` are removed. `load` accepts text only. `setmetatable` refuses `__gc`. | Opened unmodified. |
| `HLUA_LIB_PACKAGE` | package, `require` | Never opened. | Opened unmodified. |
| `HLUA_LIB_COROUTINE` | coroutine | Opened. | Opened unmodified. |
| `HLUA_LIB_DEBUG` | debug | Never opened. | Opened unmodified. |
| `HLUA_LIB_IO` | io | Never opened. | Opened unmodified. |
| `HLUA_LIB_MATH` | math | Opened. | Opened unmodified. |
| `HLUA_LIB_OS` | os | Only `clock`, `date`, `difftime` and `time` remain. | Opened unmodified. |
| `HLUA_LIB_STRING` | string | Opened, without `string.dump`. | Opened unmodified. |
| `HLUA_LIB_TABLE` | table | Opened. | Opened unmodified. |
| `HLUA_LIB_UTF8` | utf8 | Opened. | Opened unmodified. |

The rules, from `hlua_load` and `hw_applysafe`:

- Without `HLUA_LIB_TRUSTED`, the `PACKAGE`, `DEBUG` and `IO` bits are dropped even if you set them.
- `HLUA_LIB_TRUSTED` opens the chosen libraries unmodified. It does not add any library by itself.
- The presets are `HLUA_LIBS_SAFE` (base, coroutine, math, os, string, table, utf8, with the safe wrappers) and `HLUA_LIBS_ALL` (every library, unmodified, plus `HLUA_LIB_TRUSTED`).
- `libs` is fixed at load. `hlua_policy` ignores it.

## Memory

`memory` is the most bytes the script's state may hold. An allocation that would go over the limit fails, and the script sees `not enough memory`. Freeing memory is always allowed, so a script over the limit can still shrink. `hlua_usage` reports the current byte count.

## Steps

A step is one unit of work. Steps come from three sources:

- **VM instructions.** A count hook fires every 1000 instructions (`HLUA_HOOKSTEP`) and charges 1000 steps each time. A limit is therefore enforced to within about one hook interval.
- **C library work.** Pattern matching, `table.concat`, `sort` and similar loops are charged too. See the Policy section of the [embedding guide](../../hlua.md) for the full list.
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

## Changing the policy at runtime

`hlua_policy(w, s, &p)` sets `memory`, `steps_per_frame` and `steps_per_call`. The `libs` field is ignored. A value of 0 removes that limit. Lowering `memory` below the current use does not fail at once; the next allocation that grows the state fails.

## Removing functions

`hlua_remove(w, s, "string.rep")` removes a field from one script's environment. The path can be one function (`"os.time"`) or a whole library (`"os"`). It only affects that script. A missing last key is fine. If an intermediate name is missing or not a table, the call fails with `not a table: <path so far>`, for example `not a table: math.sin` for `"math.sin.x"`.

## Monitoring usage

`hlua_usage(w, s, &mem, &steps)` reads two numbers. `mem` is the script's current byte count. `steps` is the steps used since the last tick, including allocation charges the hook has not yet seen. Either pointer may be `NULL`.

## Recipes

Each recipe is a short, complete idea. In every snippet `w` is a world from `hlua_world_new()`, and `load_script` and `call_text` are the two small helpers below. The snippets were compiled and run; the output shown is what they print.

```c
#include <stdio.h>
#include <string.h>
#include "hlua.h"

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
