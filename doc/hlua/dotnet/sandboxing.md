# C#: sandboxing, libraries, memory and step budgets

This page covers the policy a C# host sets on each script: which libraries it gets, how much memory it may hold, and how many VM steps it may run per frame and per call. It lists every library flag, shows what the script and the host see when a limit is hit, and how to change limits and read usage at runtime. It applies to Unity too, which uses the same binding. Every example is a complete program that was compiled and run against the native library, and the output shown is what it printed.

**See also:** [README.md](README.md) (LuaWorld, LuaScript, `LuaLibs`, `LuaPolicy`) · [callbacks.md](callbacks.md) · [exports.md](exports.md) · [plain-lua.md](plain-lua.md) · [../c/sandboxing.md](../c/sandboxing.md) (the C guide: how steps are counted, finalizers, internals) · [../../hlua.md](../../hlua.md) (threat model) · [../README.md](../README.md) (index)

Run the examples on a thread with at least 1 MB of stack, as described in the [C# overview](README.md).

## Rules at a glance

- Every script is loaded with one `LuaPolicy`: `LuaPolicy.Safe` (safe libraries, no limits) or `LuaPolicy.Trusted` (all libraries, no limits). Build your own with an object initializer: `new LuaPolicy { Libs = LuaLibs.Safe, StepsPerCall = 10_000 }`.
- A limit of `0` means unlimited.
- `Libs` is fixed at load. `Memory`, `StepsPerFrame` and `StepsPerCall` can change at any time with `LuaScript.SetLimits`.
- `LuaWorld.Tick` refills the frame budget. Call it once per frame.
- Hitting a step limit makes the call throw a `LuaException`; the world and the script stay usable. Hitting the memory limit fails the allocation with `not enough memory`.

## The policy

```csharp
public struct LuaPolicy
{
    public LuaLibs Libs { get; set; }
    public ulong Memory { get; set; }
    public ulong StepsPerFrame { get; set; }
    public ulong StepsPerCall { get; set; }
    public static LuaPolicy Safe { get; }
    public static LuaPolicy Trusted { get; }
}
```

| Field | Unit | 0 means | Changeable later | Notes |
|---|---|---|---|---|
| `Libs` | `LuaLibs` flags | no libraries at all | no | Fixed at load. `SetLimits` ignores it. |
| `Memory` | bytes | unlimited | yes | Exact per script state. |
| `StepsPerFrame` | VM steps | unlimited | yes | Shared by all calls since the last `Tick`. |
| `StepsPerCall` | VM steps | unlimited | yes | Applies to each entry into the script. |

The presets (each property returns a fresh copy, so you can change the copy):

| Preset | `Libs` | `Memory` | `StepsPerFrame` | `StepsPerCall` |
|---|---|---|---|---|
| `LuaPolicy.Safe` | `LuaLibs.Safe` | 0 | 0 | 0 |
| `LuaPolicy.Trusted` | `LuaLibs.All` | 0 | 0 | 0 |

A `default(LuaPolicy)` or a `new LuaPolicy { Memory = ... }` without `Libs` has `LuaLibs.None`: no library at all, not even `LuaLibs.Safe`. Set `Libs` yourself when you load. For `SetLimits` it does not matter, because `Libs` is ignored.

## Libraries

`LuaLibs` is a `[Flags]` enum (`uint`). Combine flags with `|`. `LuaWorld.Load` opens only the libraries whose flags are set; a library that is not opened is `nil` in the script.

| Flag | Value | Safe mode (without LuaLibs.Trusted) | With LuaLibs.Trusted |
|---|---|---|---|
| `LuaLibs.Base` | `0x1` | Opened. `tostring` and `print` show an opaque per-state id instead of an address for tables, functions and userdata (also `string.format('%p')`). `dofile`, `loadfile` and `collectgarbage` are removed. `load` accepts text only. `setmetatable` refuses `__gc`. | Opened unmodified. |
| `LuaLibs.Package` | `0x2` | Never opened (the bit is dropped). | Opened unmodified: `package` and `require`. |
| `LuaLibs.Coroutine` | `0x4` | Opened. `coroutine.resume`, `status` and `close` are wrapped so they also accept thread proxies from other scripts. | Opened, with the same wrappers. |
| `LuaLibs.Debug` | `0x8` | Never opened (the bit is dropped). | Opened unmodified. |
| `LuaLibs.Io` | `0x10` | Never opened (the bit is dropped). | Opened unmodified. |
| `LuaLibs.Math` | `0x20` | Opened. | Opened unmodified. |
| `LuaLibs.Os` | `0x40` | Only `clock`, `date`, `difftime` and `time` remain. | Opened unmodified. |
| `LuaLibs.String` | `0x80` | Opened, without `string.dump`. | Opened unmodified. |
| `LuaLibs.Table` | `0x100` | Opened. | Opened unmodified. |
| `LuaLibs.Utf8` | `0x200` | Opened. | Opened unmodified. |
| `LuaLibs.Events` | `0x400` | Opened: the globals `subscribe`, `unsubscribe`, `event_set` and `fire`. | Opened. |
| `LuaLibs.Trusted` | `0x10000` | Not a library. Without it, the safe wrappers above apply and `PACKAGE`, `DEBUG` and `IO` are dropped. | Opens the chosen libraries unmodified (still only those you set). |
| `LuaLibs.NoExport` | `0x20000` | Not a library. Other scripts cannot read this script's exports; the host still can. | Same. |
| `LuaLibs.NoImport` | `0x40000` | Not a library. This script cannot read other scripts' exports. | Same. |
| `LuaLibs.Safe` | `0x7E5` | Composite: BASE, COROUTINE, MATH, OS, STRING, TABLE, UTF8, EVENTS. | |
| `LuaLibs.All` | `0x107FF` | Composite: all eleven library bits (`0x7FF`) plus TRUSTED. | |

The rules:

- Without `LuaLibs.Trusted`, the `Package`, `Debug` and `Io` flags are dropped even if you set them. Those three libraries are only ever opened for a trusted script.
- `LuaLibs.Trusted` opens the chosen libraries unmodified. It adds no library by itself: `LuaLibs.Trusted | LuaLibs.Math` is a script with only `math`.
- Safe mode applies the wrappers from the table (`hw_applysafe` in `hlua/hsafe.c`): it removes `dofile`, `loadfile`, `collectgarbage`, `string.dump` and every `os` function except `clock`, `date`, `difftime` and `time`, hides addresses, and refuses `__gc`.
- `LuaLibs.None` is `0`. `LuaPolicy.Safe` is `LuaLibs.Safe`; `LuaPolicy.Trusted` is `LuaLibs.All`, which is every library plus `Trusted`.
- `NoExport` and `NoImport` control how scripts read each other's `exports`; see [Restricting exports](../c/exports-and-resolver.md#restricting-exports).

## Safe libraries and trusted libraries

The same script, loaded with each preset. It reports which dangerous functions it can see.

**Test:** `doc_example_csharp_sandboxing_safe_libs`

```csharp
using System;
using Hlua;

using var world = new LuaWorld();
var code = @"exports.check = function()
  return type(io) .. ' ' .. type(os.execute) .. ' ' .. type(string.dump) .. ' ' .. type(os.time)
end";

// A mod: safe libraries.
var safe = world.Load("mod", code, LuaPolicy.Safe);
Console.WriteLine("safe:    " + safe.Call<string>("check"));

// A core script you wrote yourself: every library, unmodified.
var core = world.Load("core", code, LuaPolicy.Trusted);
Console.WriteLine("trusted: " + core.Call<string>("check"));
```

Output:

```text
safe:    nil nil nil function
trusted: table function function function
```

### Choosing libraries

Pass your own `Libs` to load only some. A library without its flag is `nil`. `Io` needs `Trusted`.

**Test:** `doc_example_csharp_sandboxing_custom_libs`

```csharp
using System;
using Hlua;

using var world = new LuaWorld();
var code = @"exports.check = function()
  return type(math) .. ' ' .. type(string) .. ' ' .. type(os) .. ' ' .. type(io)
end";

// Only base, math and string. A library whose flag is missing is nil.
var few = new LuaPolicy { Libs = LuaLibs.Base | LuaLibs.Math | LuaLibs.String };
Console.WriteLine("few:          " + world.Load("few", code, few).Call<string>("check"));

// Io without Trusted is dropped. With Trusted the chosen libraries are opened unmodified.
var dropped = new LuaPolicy { Libs = LuaLibs.Safe | LuaLibs.Io };
Console.WriteLine("safe + Io:    " + world.Load("dropped", code, dropped).Call<string>("check"));
var kept = new LuaPolicy { Libs = LuaLibs.Safe | LuaLibs.Io | LuaLibs.Trusted };
Console.WriteLine("trusted + Io: " + world.Load("kept", code, kept).Call<string>("check"));

Console.WriteLine($"Safe = 0x{(uint)LuaLibs.Safe:x}, All = 0x{(uint)LuaLibs.All:x}");
```

Output:

```text
few:          table table nil nil
safe + Io:    table table table nil
trusted + Io: table table table table
Safe = 0x7e5, All = 0x107ff
```

## Memory

`Memory` is the most bytes the script's state may hold. An allocation that would go over the limit fails and the script sees `not enough memory`. A script can catch it with `pcall`, and the script stays usable. Freeing memory is always allowed, so a script over its limit can still shrink.

**Test:** `doc_example_csharp_sandboxing_memory_limit`

```csharp
using System;
using Hlua;

using var world = new LuaWorld();
var code = @"
  exports.grow = function() return #string.rep('x', 2 << 20) end
  exports.small = function() return 'fine' end";

var policy = new LuaPolicy { Libs = LuaLibs.Safe, Memory = 1 << 20 };
var script = world.Load("mod", code, policy);

Show(() => script.Call<string>("grow"));
Show(() => script.Call<string>("small"));

static void Show(Func<string> call)
{
    try { Console.WriteLine(call()); }
    catch (LuaException e) { Console.WriteLine("error: " + e.Message); }
}
```

Output:

```text
error: not enough memory
fine
```

The `grow` export asks for a 2 MB string against a 1 MB limit, so it fails before any steps are spent. The host sees the failure as a `LuaException` from `Call`, with the plain message `not enough memory`.

### Memory of values that cross

Values that cross between states are copied: callback arguments and results, export calls and their results, and reads of `scripts.<name>`. While one copy runs, the destination may grow by at most twice the source script's `Memory` limit. A bigger copy fails with `not enough memory`. A source without a limit has no per-copy cap. The details are in the [C guide](../c/sandboxing.md#what-copies-cost).

### The host state's cap

The host state holds every callback argument, every `Call` result and every ref you keep. `LuaWorld.SetHostMemoryLimit(ulong bytes)` caps it (0, the default, means no cap) and `LuaWorld.HostMemoryUsed` reads its current bytes. A good start is the refs your game keeps plus twice the largest script limit, with room to spare, for example 64 MB. When the host state hits its cap, the running call throws `LuaException: not enough memory`, and a script whose callback arguments did not fit sees the same error. Both throw `LuaException` if hlua rejects the call.

**Test:** `doc_example_csharp_sandboxing_host_memory`

```csharp
using System;
using Hlua;

using var world = new LuaWorld();
var code = "exports.big = function() return string.rep('x', 1 << 20) end";
var script = world.Load("mod", code, LuaPolicy.Safe);

// The 1 MB result is copied into the host state, which is capped at 64 KB.
world.SetHostMemoryLimit(64 * 1024);
try { Console.WriteLine("got " + script.Call<string>("big").Length + " bytes"); }
catch (LuaException e) { Console.WriteLine("error: " + e.Message); }
Console.WriteLine("host under its cap: " + (world.HostMemoryUsed <= 64 * 1024));

// 0 removes the cap.
world.SetHostMemoryLimit(0);
Console.WriteLine("got " + script.Call<string>("big").Length + " bytes");
```

Output:

```text
error: not enough memory
host under its cap: True
got 1048576 bytes
```

## Steps

A step is one unit of work. VM instructions are charged in blocks of 1000 (a count hook fires every 1000 instructions), library work such as pattern matching, `table.concat` and `sort` is charged too, and every 64 bytes allocated costs 1 step. A limit is therefore enforced to within about one hook interval. The full rules are in the [C guide](../c/sandboxing.md#steps).

There are two budgets:

- `StepsPerFrame` covers all calls into the script since the last `LuaWorld.Tick`. When it runs out, every call into the script fails at once until the next tick.
- `StepsPerCall` covers one entry into the script, counted from the outermost entry. When it runs out, that call fails. The next call works.

Both errors are not catchable by `pcall` inside the script: the error keeps being raised until the call ends, even through coroutines. Their text has no position prefix.

### What each side sees at each limit

| Limit reached | Script sees | Host sees (`LuaException.Message`) | `pcall` catches it? | Next call |
|---|---|---|---|---|
| `Memory` | `not enough memory` | `not enough memory` | Yes | Works |
| `StepsPerFrame` | `hlua: step budget exhausted` | `hlua: step budget exhausted` | No | Fails at once until `LuaWorld.Tick` |
| `StepsPerCall` | `hlua: call step limit exceeded` | `hlua: call step limit exceeded` | No | Works |
| host state cap | `not enough memory` (callback arguments that did not fit) | `not enough memory` | Yes, in the script | Works |

A call that was killed by a step limit never returns normally, even if the script swallowed the error and returned.

### Stop an endless loop (per-call limit)

`StepsPerCall` ends a call that runs too long. `trap` tries to survive with `pcall` and cannot. The next call works.

**Test:** `doc_example_csharp_sandboxing_call_limit`

```csharp
using System;
using Hlua;

using var world = new LuaWorld();
var code = @"
  exports.spin = function() while true do end end
  exports.trap = function()
    pcall(function() while true do end end)
    return 'survived'
  end
  exports.ok = function() return 'fine' end";

var policy = new LuaPolicy { Libs = LuaLibs.Safe, StepsPerCall = 10_000 };
var script = world.Load("mod", code, policy);

Show(() => script.Call<string>("spin"));
Show(() => script.Call<string>("trap"));
Show(() => script.Call<string>("ok"));

static void Show(Func<string> call)
{
    try { Console.WriteLine(call()); }
    catch (LuaException e) { Console.WriteLine("error: " + e.Message); }
}
```

Output:

```text
error: hlua: call step limit exceeded
error: hlua: call step limit exceeded
fine
```

### Share a frame budget

`StepsPerFrame` is shared by all calls into the script until the next `LuaWorld.Tick`. The first call fits, then the budget is gone. The exact call that runs out depends on how many steps each call uses.

**Test:** `doc_example_csharp_sandboxing_frame_budget`

```csharp
using System;
using Hlua;

using var world = new LuaWorld();
var code = @"
  exports.work = function()
    local n = 0
    for i = 1, 3000 do n = n + i end
    return 'done'
  end";

var policy = new LuaPolicy { Libs = LuaLibs.Safe, StepsPerFrame = 10_000 };
var script = world.Load("mod", code, policy);

for (int i = 1; i <= 3; i++)
{
    Console.Write($"call {i}: ");
    Show(() => script.Call<string>("work"));
}

// A new frame refills the budget.
world.Tick();
Console.Write("after tick: ");
Show(() => script.Call<string>("work"));

static void Show(Func<string> call)
{
    try { Console.WriteLine(call()); }
    catch (LuaException e) { Console.WriteLine("error: " + e.Message); }
}
```

Output:

```text
call 1: done
call 2: error: hlua: step budget exhausted
call 3: error: hlua: step budget exhausted
after tick: done
```

In a game loop, call `world.Tick()` once per frame, before you call into scripts.

## Changing limits at runtime

`LuaScript.SetLimits(LuaPolicy)` replaces `Memory`, `StepsPerFrame` and `StepsPerCall` of a loaded script. The `Libs` field is ignored. A value of 0 removes that limit, so pass every field you want to keep. Lowering `Memory` below the current use does not fail at once; the next allocation that grows the state fails.

**Test:** `doc_example_csharp_sandboxing_policy_runtime`

```csharp
using System;
using Hlua;

using var world = new LuaWorld();
var code = @"
  exports.work = function()
    for i = 1, 3000 do end
    return 'done ' .. type(io)
  end";

var script = world.Load("mod", code, LuaPolicy.Safe);
Show(() => script.Call<string>("work"));

// Tighten: 1000 steps per call is far too little for this loop.
script.SetLimits(new LuaPolicy { StepsPerCall = 1_000 });
Show(() => script.Call<string>("work"));

// Relax again. Libs is ignored: asking for All does not open io.
script.SetLimits(new LuaPolicy { Libs = LuaLibs.All, StepsPerCall = 100_000 });
Show(() => script.Call<string>("work"));

static void Show(Func<string> call)
{
    try { Console.WriteLine(call()); }
    catch (LuaException e) { Console.WriteLine("error: " + e.Message); }
}
```

Output:

```text
done nil
error: hlua: call step limit exceeded
done nil
```

## Reading usage

`LuaScript.Usage` is a property that returns a `LuaUsage`:

```csharp
public readonly struct LuaUsage
{
    public ulong Memory { get; }          // the script's current bytes
    public ulong StepsThisFrame { get; }  // steps used since the last tick, including allocation charges not yet seen by the hook
}
```

The exact numbers vary a little between runs, so the example prints comparisons.

**Test:** `doc_example_csharp_sandboxing_usage`

```csharp
using System;
using Hlua;

using var world = new LuaWorld();
var code = "exports.work = function() for i = 1, 3000 do end return 'done' end";
var script = world.Load("mod", code, LuaPolicy.Safe);

LuaUsage before = script.Usage;
script.Call<string>("work");
LuaUsage after = script.Usage;
Console.WriteLine("memory in use: " + (after.Memory > 0 ? "yes" : "no"));
Console.WriteLine("steps went up: " + (after.StepsThisFrame > before.StepsThisFrame ? "yes" : "no"));

// A tick starts a new frame: the step count goes back to zero.
world.Tick();
Console.WriteLine("steps after tick: " + script.Usage.StepsThisFrame);
```

Output:

```text
memory in use: yes
steps went up: yes
steps after tick: 0
```

## Removing a function or a library

`LuaScript.Remove(path)` removes a field from one script's environment. The path can be one function (`"os.time"`) or a whole library (`"os"`). Other scripts are not affected. A missing last key is fine; a missing or non-table intermediate name throws `LuaException` with `not a table: <path so far>`.

**Test:** `doc_example_csharp_sandboxing_remove`

```csharp
using System;
using Hlua;

using var world = new LuaWorld();
var code = @"exports.check = function()
  return type(string.rep) .. ' ' .. type(('x').rep) .. ' ' .. type(os.time) .. ' ' .. type(os.clock)
end";
var script = world.Load("mod", code, LuaPolicy.Safe);

script.Remove("string.rep"); // also gone as a method: ("x"):rep
script.Remove("os.time");    // one function of a library
Console.WriteLine(script.Call<string>("check"));

// A missing intermediate name is an error.
try { script.Remove("math.sin.x"); }
catch (LuaException e) { Console.WriteLine("error: " + e.Message); }
```

Output:

```text
nil nil nil function
error: not a table: math.sin
```

Removing a whole library only removes that global name. Strings keep their methods through the string metatable, so after `Remove("string")`, `("x"):rep(3)` still works; remove the function itself (`"string.rep"`) to take it from both places. A trusted script can also get a removed library back with `require`. To keep a library out from the start, leave its flag out of `Libs`.
