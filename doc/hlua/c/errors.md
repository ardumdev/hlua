# Error messages

This page lists the error texts hlua produces: the C core (`hlua/*.c`), the Rust binding and the C# binding (the Unity package has the same C# sources). For each text it says who sees it, why it happens and what to do. The last section covers troubleshooting by symptom. The worked examples at the end trigger four of the texts.

See also: [Getting started](getting-started.md), [API reference](api-reference.md), [Sandboxing](sandboxing.md), [Callbacks and refs](callbacks-and-refs.md), [Exports and resolver](exports-and-resolver.md).

## How an error reaches you

- **Script side.** The error is a Lua error raised in the script. `pcall` can catch it, except the two step-budget errors: they stay raised on every instruction, so a script cannot swallow them.
- **Host side.** An `hlua_*` call returns `HLUA_ERROR` (or `hlua_load` returns `0`), and the text is in `hlua_lasterror(w)`. The text stays until the next error on that world. A call that runs a host callback or the resolver resets it to an empty string, so read it right after the failing call. Rust returns `hlua::Error` with that text; C# throws an exception.
- **Host callbacks.** When a callback returns `HLUA_ERROR`, the script gets a Lua error. Its text is what the callback set with `hlua_seterror`, or `callback failed` if it set none.
- **Resolver errors.** The resolver's own text never reaches the script. It stays with the host.
- **The `(cause: ...)` suffix.** When hlua's own safety check makes a resolver load fail, the host text ends with `(cause: <hlua text>)`. Scripts never see the suffix.

In the tables, *seen by* means: `script` = raised inside a script; `host` = returned by an `hlua_*` call or by the binding. Texts marked as read from source were not run; the four in the worked examples were run.

## C core (`hlua/*.c`)

| Message | Seen by | Cause | Fix |
|---|---|---|---|
| `hlua: step budget exhausted` | script (`pcall` cannot catch it); host via `hlua_lasterror` | the script used more than `steps_per_frame` in this frame (`hlua/hbudget.c`) | raise the budget, make the loop finite, or call `hlua_world_tick` once per frame |
| `hlua: call step limit exceeded` | script (`pcall` cannot catch it); host | one entry into the script used more than `steps_per_call` (`hlua/hbudget.c`) | raise `steps_per_call`, or split the work into several calls |
| `hlua: call depth exceeded` | script or host | nested hops (script to host callback to script, resolver loads, proxy calls) used up the shared C-call budget (`hlua/hbridge.c`, `hlua/hexports.c`, `hlua/hffi.c`) | flatten the chain; see the threat model in `doc/hlua.md` |
| `hlua: load nesting too deep` | script; host sees the could-not-load text with `(cause: ...)` appended | scripts are loading inside each other more deeply than the resolver allows (`hlua/hexports.c`) | load fewer scripts from inside scripts |
| `hlua: cyclic load: <a> -> <b> -> <name>` | script; host sees it as a `(cause: ...)` suffix | a script loads a script that is still loading; the text lists the chain (`hlua/hexports.c`) | remove the cycle; load shared code once |
| `hlua: script is still loading` | script | a script called into another script whose top-level code has not returned yet (`hlua/hbridge.c`) | call it after `hlua_load` returns |
| `hlua: callback results` | script | a callback's results could not be copied and the error raised was not a string (`hlua/hffi.c`) | return only plain values: numbers, strings, booleans, nil, or table and function refs |
| `hlua: stack overflow` | script or host | a value copy or call needed more Lua or C stack than was available (`hlua/hbridge.c`, `hlua/hffi.c`) | pass fewer or smaller values per call |
| `hlua: too many arguments` | host | `hlua_call` or `hlua_callref` got more arguments than the stack can take (`hlua/hffi.c`) | pass fewer arguments |
| `hlua: too many callback arguments` | script | a host callback was called with more than 32 arguments, the `HLUA_MAXARGS` limit (`hlua/hffi.c`) | pass at most 32 arguments |
| `hlua: callback returned <n> results` | script | the host callback set `*nout` above 16 (`HLUA_MAXOUT`) or below 0 (`hlua/hffi.c`) | write at most 16 results and a count of 0 or more |
| `hlua: callback result <i>: invalid reference` | script | result number `<i>` of a callback is a ref whose value is not of the declared type (`HLUA_TABLE` on a function ref, or the other way) (`hlua/hffi.c`) | set `type` to match the ref |
| `hlua: callback '<name>' was unregistered` | script | the callback was removed with `hlua_unregister` or replaced, but a script still holds a copy (`hlua/hffi.c`) | register it again, or stop the script from calling it |
| `callback failed` | script | the host callback returned `HLUA_ERROR` and set no text with `hlua_seterror` (`hlua/hffi.c`) | call `hlua_seterror` before returning `HLUA_ERROR` |
| `hlua: cannot pass a <type> value` | script (bridge) or host (arguments, `hlua/hffi.c`) | a value that cannot cross the boundary, such as userdata (`hlua/hbridge.c`) | return or pass only nil, booleans, numbers, strings, tables, functions and coroutines. A bare Lua state (no world) refuses coroutines with `hlua: cannot pass a thread value` |
| `hlua: table nesting too deep` | script or host | a table copied across the boundary is nested deeper than `HB_MAXNEST` (`hlua/hbridge.c`) | flatten the data |
| `hlua: called function's script was unloaded` | script | a function value from an unloaded script was called (`hlua/hbridge.c`) | drop function values before you unload their script |
| `hlua: string value without data` | host | an `hlua_Value` of string type has `str` NULL and `len` above 0 (`hlua/hffi.c`) | set `str`, or set `len` to 0 |
| `hlua: invalid or released reference` | host or script | a ref passed in (or returned from a callback) was released or never handed out (`hlua/hffi.c`) | keep each ref until you are done with it |
| `hlua: unknown value type <n>` | host | an `hlua_Value` has a `type` that is not a `HLUA_*` constant (`hlua/hffi.c`) | use the `HLUA_*` constants |
| `hlua: not a table` | host | a table function got a ref that is not a table (`hlua/hffi.c`) | pass a table ref |
| `hlua: value belongs to another world` | host | a ref made by another `hlua_World` was passed to `hlua_call`, `hlua_callref`, a `hlua_table_*` function or returned from a callback (`hlua/hffi.c`) | use refs only in the world that made them |
| `hlua: not a thread` | host | `hlua_resume` or `hlua_costatus` got a ref that is not a coroutine (`hlua/hffi.c`) | pass a ref from an `HLUA_THREAD` value |
| `cannot resume dead coroutine`, `cannot resume non-suspended coroutine` | host (`hlua_resume`); script (`coroutine.resume` of a thread proxy returns `false, <text>`) | Lua's own texts: the coroutine finished or failed, or it is running the callback that resumes it, or it resumed another coroutine (`src/lcorolib.c`) | check `hlua_costatus` first |
| `hlua: cannot resume non-suspended coroutine` | script | a callee resumed or finished its own thread that is the hop thread of a coroutine call across scripts (`hlua/hbridge.c`) | do not resume `coroutine.running()` of a function that another script calls from a coroutine |
| `hlua: proxy was released` | script | a function or coroutine proxy was used after its owner's reference was released (a finalizer resurrected it) (`hlua/hbridge.c`) | do not keep proxies in trusted finalizers |
| `attempt to yield from outside a coroutine` | script | a host callback returned `HLUA_YIELD`, or a function called across scripts yielded, where the caller is not a yieldable coroutine (Lua's own text) | call it from inside a coroutine |
| `hlua: not a function` | host | `hlua_callref` got 0 or a ref that is not a function (`hlua/hffi.c`) | pass a ref from a `HLUA_FUNCTION` value |
| `invalid arguments` | host | a NULL or negative argument, such as a negative `nargs` or `maxout`, NULL `args` with `nargs` above 0, or NULL `out` with `maxout` above 0 (`hlua/hffi.c`) | pass valid arguments |
| `unknown script`, `unknown script or no callback`, `unknown script or no policy`, `unknown script or no path` | host | the script id is 0, unknown, or unloaded (`hlua/hffi.c`, `hlua/hworld.c`, `hlua/hbudget.c`) | keep the id that `hlua_load` returned, and do not use it after `hlua_unload` |
| `script is running` | host | `hlua_unload` or `hlua_collect` was called while the script is running, still loading, running one of its `__gc` finalizers, or while another script is still copying values out of it (`hlua/hworld.c`, `hlua/hbudget.c`) | unload or collect from outside the script's own calls and finalizers |
| `hlua: world is being freed` | host; script (a callback or resolver it calls) | `hlua_world_free` was called inside a callback or the resolver: the free waits for the outermost `hlua_*` call, and every call until then is refused (`hlua/hworld.c`) | return from the callback; the world is freed when the outermost call returns, and `w` must then not be passed to anything, including `hlua_lasterror`: set your own flag in the callback and check it before reading the error |
| `no export name`, `no export '<name>'`, `export '<name>' is not a function` | host | `hlua_call` got a NULL export name, or the script's `exports` table has no such name (an empty name too: `no export ''`), or it is not a function (`hlua/hffi.c`) | define `exports.<name>` as a function |
| `not a table: <prefix>` | host | `hlua_remove` walked a path where a middle part is not a table (`hlua/hworld.c`) | fix the path |
| `callback name must be a plain global name` | host | `hlua_register` got an empty name or a name with a dot (`hlua/hffi.c`) | use a plain name such as `log` |
| `no callback named '<name>'`, `no callback name` | host | `hlua_unregister` found no live callback of that name in that scope, or got a NULL name (`hlua/hffi.c`) | check the scope: script id, or 0 for the global one |
| `not enough memory`, `hlua: not enough memory` | script (Lua's memory error, catchable by `pcall`) and host | the script hit its `memory` limit, a copy grew its destination past twice the source script's `memory` limit, the host state hit its cap (`hlua_policy(w, 0, p)`), or the host ran out of memory (`hlua/hbridge.c`, `hlua/hworld.c`, `hlua/hffi.c`) | raise the memory limit, or make the script free data |
| `script name must not be empty` | host | `hlua_load` got a NULL or empty name (`hlua/hworld.c`) | pass a name |
| `script name 'host' is reserved` | host | `hlua_load` got the name `host`, the event source of host fires (`hlua/hworld.c`) | use another name |
| `no code` | host | `hlua_load` got NULL code with a length above 0 (`hlua/hworld.c`) | pass the code |
| `script '<name>' already loaded` | host | a script with that name is already loaded (`hlua/hworld.c`) | unload it first, or use another name |
| `<name>:<line>: <message>` | host (from `hlua_load`), or the Lua error text of a `hlua_call` | a syntax error or a runtime error in the script, with its position | fix the script at that line |
| `hlua: script '<me>' may not use other scripts' exports` | script | the script was loaded with `HLUA_NOIMPORT` and read `scripts.<other>` (`hlua/hexports.c`) | load it without `HLUA_NOIMPORT`, or give it what it needs through the host |
| `hlua: script '<target>' does not export to other scripts` | script | the target was loaded with `HLUA_NOEXPORT` and another script read `scripts.<target>` (`hlua/hexports.c`) | load the target without `HLUA_NOEXPORT`; the host can still call it with `hlua_call` |
| `hlua: export '<key>' of '<name>' is for trusted scripts only` | script | an untrusted script read a key that `<name>` marked with `trustedonly.<key> = true` (`hlua/hexports.c`) | read it from a trusted script (`HLUA_LIB_TRUSTED`), or clear the key in `trustedonly` |
| `hlua: could not load script '<name>'` | script; host sees the same text, with `(cause: ...)` added when hlua set a cause | the host resolver returned anything other than `HLUA_OK` (`hlua/hexports.c`, `hlua/hlua_int.h`) | return `HLUA_OK` for a name you can load; log the resolver's own reason on the host side |
| `hlua: no script named '<name>'` | script; host | `scripts.<name>` is not loaded and there is no resolver, or the resolver returned OK but did not load it, or the name has an embedded NUL (`hlua/hexports.c`) | install a resolver, or load the script first |
| `hlua: event name must be 1-64 bytes` | script (`subscribe`, `unsubscribe`, `fire`); host (`hlua_fire`) | the event name is empty or longer than 64 bytes (`hlua/hevents.c`) | use a name of 1 to 64 bytes |
| `hlua: subscribe(event, handler) expects a string and a function`, `hlua: unsubscribe(event, handler) expects a string and a function` | script | the arguments are not an event name and a function (`hlua/hevents.c`) | pass `(string, function)` |
| `hlua: subscribe(event, handler) expects a function of this script` | script | the handler is a function of another script or a host callback (`hlua/hevents.c`) | subscribe a Lua function defined in the subscribing script |
| `hlua: too many subscriptions` | script | the script already holds 64 subscriptions (`hlua/hevents.c`) | `unsubscribe` handlers it no longer needs |
| `hlua: events nested too deeply` | script (`fire`); host (`hlua_fire`) | events fired from handlers nested more than 8 deep (`hlua/hevents.c`) | do not fire events from handlers in a chain |
| `hlua: event_set called outside an event` | script | `event_set` ran outside a handler, or in a script that is not the one handling the current event (`hlua/hevents.c`) | call it from the handler of the event |
| `hlua: event field '<key>' is read-only` | script (catchable by `pcall`) | `<key>` is not in the writable list given to `hlua_fire` or `fire` (`hlua/hevents.c`) | list the field as writable, or do not change it |
| `hlua: event has no field '<key>'` | script (catchable by `pcall`) | `<key>` is writable but the event has no such field (`hlua/hevents.c`) | put the field in the event, or do not set it |
| `hlua: event field '<key>' must be a <type>` | script (catchable by `pcall`) | the new value has another Lua type than the field's (boolean, number or string; integer and float both count as number) (`hlua/hevents.c`) | set a value of the same type |
| `hlua: fire(event, fields, writable) expects a string, a table or nil and a table or nil`, `hlua: fire(event, fields, writable): bad writable list` | script | `fire` got other argument types, or a `writable` list that is not at most 32 strings (`hlua/hevents.c`) | pass a string, a table or nil, and a list of field names or nil |
| `__gc metamethods are not allowed` | script | a script set a `__gc` metamethod (`hlua/hsafe.c`) | remove `__gc` |

## Rust binding (`bindings/rust/hlua/src`)

| Message | Seen by | Cause | Fix |
|---|---|---|---|
| `hlua: string contains NUL` | host (`Err`) | a string argument has a NUL byte, so it cannot be a C string (`bindings/rust/hlua/src/lib.rs`) | remove the NUL, or pass bytes |
| `hlua: expected <what>, got <type>` | host (`Err`) | a `Value` is not the Rust type you asked for (`bindings/rust/hlua/src/value.rs`) | match the type, or convert in Rust |
| `hlua: string is not valid UTF-8` | host (`Err`) | a string value has bytes that are not UTF-8 (`value.rs`) | read it as `Value::Bytes` |
| `hlua: <n> does not fit a Lua integer` | host (`Err`) | an unsigned value above `i64::MAX` (`value.rs`) | keep it in the `i64` range |
| `hlua: <i> is out of range for <type>` | host (`Err`) | an integer does not fit the requested Rust type (`value.rs`) | request a wider type |
| `hlua: sequence has a hole at index <i>` | host (`Err`) | a Lua table read as a sequence has nil at index `<i>` (`bindings/rust/hlua/src/table.rs`) | fill the hole, or read the table as a map |
| `hlua: value too large to convert` | host (`Err`) | a conversion went past the element or byte limit (`value.rs`) | convert smaller pieces |
| `hlua: value belongs to another world` | host (`Err`) | a `Value` or table from one `World` was used with another (`value.rs`) | use values from the same world |
| `hlua: world is gone` | script (the callback's error text) | a callback ran after its `World` was dropped (`bindings/rust/hlua/src/callback.rs`) | keep the `World` alive while scripts run |
| `callback failed` | script | a Rust callback panicked; the panic is re-raised in Rust when the outermost call returns (`callback.rs`) | fix the panic; the script sees only the generic text |
| `hlua: unknown error` | host (`Err`) | a fallback used when `hlua_lasterror` returns NULL (`lib.rs`); hlua itself returns an empty string, so this is not normally seen | none needed |

## C# binding (`bindings/dotnet/Hlua`, and `bindings/unity/com.hlua/Runtime`)

| Message | Seen by | Cause | Fix |
|---|---|---|---|
| `hlua: cannot pass <type> to Lua` | host (`ArgumentException`) | an argument of a type that cannot be converted (`bindings/dotnet/Hlua/LuaValues.cs`) | pass supported types |
| `hlua: collection nested deeper than <n>` | host (`ArgumentException`) | an argument nested deeper than `MaxDepth` (`LuaValues.cs`) | flatten the data |
| `hlua: table nested deeper than <n>` | host (`InvalidCastException`) | a table read back is nested deeper than `MaxDepth` (`LuaValues.cs`) | flatten the data, or read the rest by hand |
| `hlua: value too large to convert` | host (`InvalidCastException`) | a conversion went past `MaxElems` or `MaxBytes` (`LuaValues.cs`) | convert smaller pieces |
| `hlua: sequence has a hole at index <i>` | host (`InvalidCastException`) | a nil inside a sequence (`LuaValues.cs`) | fill the hole |
| `hlua: expected <Type>, got <LuaType>` | host (`InvalidCastException`) | the value is not the requested C# type (`LuaValues.cs`) | match the type |
| `callback failed` | host (`LuaException`, original exception in `InnerException`); script sees the same text | a C# callback threw; hlua returned 1 (`bindings/dotnet/Hlua/LuaWorld.cs`, `LuaCallbacks.cs`) | read `InnerException`; catch everything in callbacks |
| `hlua_world_new failed` | host (`LuaException`) | native world allocation failed (`LuaWorld.cs`) | out of memory; reduce usage |
| `LuaWorld used from another thread` | host (`InvalidOperationException`) | the world was used from a thread other than its owner (`LuaWorld.cs`) | use each world from one thread only |
| `LuaWorld.Dispose inside a callback` | host (`InvalidOperationException`) | `Dispose` was called from inside a callback (`LuaWorld.cs`) | dispose after the call returns |
| `LuaWorld` | host (`ObjectDisposedException`) | the world was used after `Dispose` (`LuaWorld.cs`) | do not use a disposed world |
| `LuaTable/LuaFunction` | host (`ObjectDisposedException`) | a table or function was used after its ref was released (`LuaValues.cs`) | keep it alive until you are done |
| `<what> must not contain NUL` | host (`ArgumentException`) | a string argument has a NUL (`bindings/dotnet/Hlua/Native.cs`) | remove the NUL |

## Troubleshooting

### Crash on deep recursion

Call hlua from a thread with at least 1 MB of stack. Windows' default thread stack is 1 MB. Release builds crashed at 512 KB and passed from 544 KB in the measured worst case; Debug builds need more (see the threat model in `doc/hlua.md`).

### Every call fails after a while

You will see `hlua: step budget exhausted`. The frame budget is not refilled. Call `hlua_world_tick` once per frame. The first worked example shows a call working again after a tick.

### `hlua_load` returns 0

Read `hlua_lasterror(w)`. It is one of: a syntax or runtime error with a `name:line:` position, `script '<name>' already loaded`, `not enough memory`, `hlua: could not load script '<name>'` (a resolver refused it), or `script name must not be empty` / `no code`.

### The script cannot find `io`, `require`, `package` or `debug`

`HLUA_LIBS_SAFE` does not include these. `HLUA_LIB_PACKAGE`, `HLUA_LIB_DEBUG` and `HLUA_LIB_IO` are never opened without `HLUA_LIB_TRUSTED` (`hlua/hlua.h`). Add the bit only for code you trust.

### The script sees `callback failed`, not your message

Call `hlua_seterror` inside the same callback, before it returns `HLUA_ERROR`. An error text set in an earlier callback, or by a nested `hlua_*` call, does not count.

### The resolver's error is missing on the script side

This is by design: the script sees `hlua: could not load script '<name>'`. Log the resolver's own reason on the host side.

### C# `DllNotFoundException` on start

The native library must be next to the application. The C# binding imports the library named `hlua` (`bindings/dotnet/Hlua/Native.cs`). In Unity, the native plugin must be in the package's plugin folder for your platform.

### Rust build fails to compile or link

`bindings/rust/hlua/build.rs` compiles the C sources with the `cc` crate, so a C compiler must be on the `PATH` (MSVC on Windows, or `cc` on Linux and macOS). On Linux the build also links `dl` and `m`.

## Worked examples

These examples trigger four of the texts above and print them. They show the body of a function such as `main`, with `<stdio.h>`, `<string.h>` and `"hlua.h"` included. Link `hlua_static`, as `tests/test_smoke.c` does. Every example marked **Test:** is compiled and run by the test suite, as the body of a function after this setup block.

**Setup:** used by every C example on this page

```c
#include <stdio.h>
#include <string.h>
#include "hlua.h"

/* Each example makes its own world. */
static void docex_begin(void) {}
static void docex_end(void) {}
```

The first example uses a frame budget. The script loops forever, so the call fails. After `hlua_world_tick` a short export works again.

**Test:** `doc_example_c_errors_frame_budget`

```c
hlua_World *w = hlua_world_new();
hlua_Policy p = { HLUA_LIBS_SAFE, 0, 100000, 0 };
const char *code = "exports.run = function() while true do end end\n"
                   "exports.ok = function() return 1 end";
hlua_Script s = hlua_load(w, "loop", code, strlen(code), &p);

hlua_Value out[1];
int32_t nout = 0;
if (hlua_call(w, s, "run", NULL, 0, out, 1, &nout) == HLUA_ERROR)
  printf("run: %s\n", hlua_lasterror(w));

// The frame budget is gone, so even a short call fails.
if (hlua_call(w, s, "ok", NULL, 0, out, 1, &nout) == HLUA_ERROR)
  printf("ok before tick: %s\n", hlua_lasterror(w));

hlua_world_tick(w);
if (hlua_call(w, s, "ok", NULL, 0, out, 1, &nout) == HLUA_OK)
  printf("ok after tick: %lld\n", (long long)out[0].integer);

hlua_world_free(w);
```

Output:

```text
run: hlua: step budget exhausted
ok before tick: hlua: step budget exhausted
ok after tick: 1
```

The second example uses a per-call limit instead of a frame budget.

**Test:** `doc_example_c_errors_call_limit`

```c
hlua_World *w = hlua_world_new();
hlua_Policy p = { HLUA_LIBS_SAFE, 0, 0, 100000 };
const char *code = "exports.run = function() while true do end end";
hlua_Script s = hlua_load(w, "loop", code, strlen(code), &p);

if (hlua_call(w, s, "run", NULL, 0, NULL, 0, NULL) == HLUA_ERROR)
  printf("%s\n", hlua_lasterror(w));

hlua_world_free(w);
```

Output:

```text
hlua: call step limit exceeded
```

The third example is a host callback that returns `HLUA_ERROR` without calling `hlua_seterror`. The script sees `callback failed`.

```c
static int boom(void *ud, hlua_World *w, hlua_Script caller,
                const hlua_Value *args, int32_t nargs,
                hlua_Value *out, int32_t maxout, int32_t *nout) {
  (void)ud; (void)w; (void)caller; (void)args; (void)nargs; (void)out; (void)maxout;
  *nout = 0;
  return HLUA_ERROR;
}
```

**Test:** `doc_example_c_errors_callback_failed`

```c
hlua_World *w = hlua_world_new();
hlua_Policy p = { HLUA_LIBS_SAFE, 0, 0, 0 };
hlua_register(w, 0, "boom", boom, NULL);

const char *code = "exports.run = function() boom() end";
hlua_Script s = hlua_load(w, "cb", code, strlen(code), &p);

if (hlua_call(w, s, "run", NULL, 0, NULL, 0, NULL) == HLUA_ERROR)
  printf("%s\n", hlua_lasterror(w));

hlua_world_free(w);
```

Output:

```text
callback failed
```

The fourth example loads a script that reads `scripts.missing`. First there is no resolver. Then a resolver refuses the name, and the script sees `could not load script`.

```c
static int deny(void *ud, hlua_World *w, const char *name) {
  (void)ud; (void)w; (void)name;
  return HLUA_ERROR;
}
```

**Test:** `doc_example_c_errors_no_resolver`

```c
hlua_World *w = hlua_world_new();
hlua_Policy p = { HLUA_LIBS_SAFE, 0, 0, 0 };
const char *code = "x = scripts.missing.value";

if (hlua_load(w, "a", code, strlen(code), &p) == 0)
  printf("no resolver: %s\n", hlua_lasterror(w));

hlua_world_resolver(w, deny, NULL);
if (hlua_load(w, "b", code, strlen(code), &p) == 0)
  printf("resolver refuses: %s\n", hlua_lasterror(w));

hlua_world_free(w);
```

Output:

```text
no resolver: a:1: hlua: no script named 'missing'
resolver refuses: b:1: hlua: could not load script 'missing'
```
