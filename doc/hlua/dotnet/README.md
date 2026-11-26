# hlua for C#

The C# binding wraps the C interface in `hlua/hlua.h` in the `Hlua` namespace (`netstandard2.1`). This page covers how to reference, build and test it, a quick start, the reference for `LuaWorld`, `LuaScript`, `LuaPolicy`, `LuaLibs`, `LuaUsage` and `LuaException`, and a frame-loop example. Values and tables, and callbacks, have their own pages.

**See also:** [Overview](../README.md) · [C interface](../c/getting-started.md) · [Rust](../rust/README.md) · [Unity](../unity/README.md) · [values and tables](values-and-tables.md) · [callbacks](callbacks.md) · [exports](exports.md) · [coroutines and threads](coroutines-and-threads.md) · [embedding guide](../../hlua.md) · [plain Lua](plain-lua.md) · [sandboxing](sandboxing.md)

## Install and build

### From a release

Download `Hlua.X.Y.Z.nupkg` from [GitHub Releases](https://github.com/ardumdev/hlua/releases) and put it in a local folder. The package id `Hlua` is not on nuget.org, so first add a `nuget.config` next to your project (commit it). It maps `Hlua` to the local folder only, so a package named `Hlua` from nuget.org is never picked:

```xml
<configuration>
  <packageSources>
    <clear/>
    <add key="hlua-local" value="<folder>"/>
    <add key="nuget.org" value="https://api.nuget.org/v3/index.json"/>
  </packageSources>
  <packageSourceMapping>
    <packageSource key="hlua-local"><package pattern="Hlua"/></packageSource>
    <packageSource key="nuget.org"><package pattern="*"/></packageSource>
  </packageSourceMapping>
</configuration>
```

Then install:

```sh
dotnet add package Hlua --version X.Y.Z
```

The package carries the native library for win-x64, linux-x64 and osx under `runtimes/`. On .NET 8 and later it is picked automatically, so there is nothing to copy.

### From source

The library is `bindings/dotnet/Hlua/Hlua.csproj`. Reference it from your project:

```xml
<ProjectReference Include="<path>/bindings/dotnet/Hlua/Hlua.csproj" />
```

The C code is loaded through `[DllImport("hlua")]`, so the native library must sit next to your app: `hlua.dll` on Windows, `libhlua.so` on Linux, `libhlua.dylib` on macOS. Build it from the repository root:

```sh
cmake -S . -B build
cmake --build build --config Release
```

On Windows the library is `build/Release/hlua.dll`. Copy it next to your executable, or pass its path to the tests with `-p:HluaNative=<absolute path>`.

Run the C# tests:

```sh
ctest --test-dir build -C Release -R dotnet
```

The tests run `tests/dotnet_hlua` on net8.0 and net10.0, and `tests/dotnet_sandbox`.

## Quick start

Each step below builds on a world and a script. Every block makes its own, so you can run any of them alone.

### Load a script and call it

A script is Lua code that puts functions in `exports`. `Call<T>` runs one export and converts the result.

**Test:** `doc_example_csharp_readme_quick_start_load`

```csharp
using System;
using Hlua;

using var world = new LuaWorld();
var script = world.Load("m", "exports.add = function(a, b) return a + b end", LuaPolicy.Safe);

int sum = script.Call<int>("add", 2, 3);

Console.WriteLine(sum);
```

Output:

```text
5
```

### Give Lua a host function

`Register` makes a .NET delegate a global in every script of the world. The `LuaScript` parameter is optional and receives the calling script. `Unregister` removes the function again, and a Lua call to it then fails.

**Test:** `doc_example_csharp_readme_quick_start_host_function`

```csharp
using System;
using Hlua;

using var world = new LuaWorld();
var script = world.Load("m", "exports.hello = function() return whoami() end", LuaPolicy.Safe);

world.Register("whoami", (Func<LuaScript, string>)(caller => caller.Name));
Console.WriteLine(script.Call<string>("hello"));

world.Unregister("whoami");

try { script.Call("hello"); }
catch (LuaException e) { Console.WriteLine(e.Message); }
```

Output:

```text
m
m:1: attempt to call a nil value (global 'whoami')
```

### Create a table from the host

A `LuaTable` is yours to dispose. `using` does that at the end of the block.

**Test:** `doc_example_csharp_readme_quick_start_table`

```csharp
using System;
using Hlua;

using var world = new LuaWorld();
using var player = world.CreateTable();

player["hp"] = 10;

Console.WriteLine(player.Get<long>("hp"));
```

Output:

```text
10
```

### Load scripts on demand

When a script reads `scripts.lib` and `lib` is not loaded, the resolver supplies its code and policy.

**Test:** `doc_example_csharp_readme_quick_start_resolver`

```csharp
using System;
using Hlua;

using var world = new LuaWorld();
world.Resolver = name =>
    name == "lib" ? ("exports.answer = function() return 7 end", LuaPolicy.Safe) : null;

var script = world.Load("main", "exports.run = function() return scripts.lib.answer() end", LuaPolicy.Safe);

Console.WriteLine(script.Call<int>("run"));
```

Output:

```text
7
```

Rules that matter:

- One thread per world: the thread that created it owns it, and another thread gets `InvalidOperationException`. Use one `LuaWorld` per thread; worlds run in parallel ([threads](coroutines-and-threads.md#threads)).
- Run Lua on a thread with at least 1 MB of stack. macOS secondary threads default to 512 KB: `new Thread(work, 1 << 20)`.
- Dispose the `LuaWorld`. It has no finalizer, so an undisposed world leaks.
- An exception thrown by a callback is rethrown to the host when the outermost call returns. The script only sees `callback failed`. Throw `LuaException("text")` to raise a Lua error with your own text.
- Strings that are not valid UTF-8 come back as `byte[]`. `Call<string>` on them throws `InvalidCastException`.

## LuaWorld

`public sealed class LuaWorld : IDisposable`

One Lua world. A world holds scripts. It is single-threaded: use it only from the thread that created it.

### Constructor: `new LuaWorld()`

Creates a world on the calling thread. Throws `LuaException` if the native world cannot be created. The owner thread is fixed here.

### `Load(string name, string code, LuaPolicy policy)` returns `LuaScript`

Compiles `code` as a script named `name` with the given policy and returns it.

- Throws `LuaException` on a syntax error. The message names the chunk, for example `syn:1: unexpected symbol near '='`.
- Throws `LuaException` if a script with that name is already loaded (`script 'x' already loaded`).
- Throws `ArgumentNullException` if `code` is null. Empty code is allowed.
- Throws `ArgumentException` if `name` contains a NUL character.

**Test:** `doc_example_csharp_readme_world_load`

```csharp
using System;
using Hlua;

using var w = new LuaWorld();
var s = w.Load("calc", "exports.double = function(x) return x * 2 end", LuaPolicy.Safe);

Console.WriteLine(s.Call<int>("double", 21));
```

Output:

```text
42
```

### `GetScript(string name)` returns `LuaScript?`

Returns the loaded script with that name, or `null` if there is none or it is still loading. It never calls the resolver and never loads. The handle is the same object that `Load` returned (or that an earlier `GetScript` returned) for that script, so `Call`, `Usage` and `Unload` work on it.

**Test:** `doc_example_csharp_readme_world_get_script`

```csharp
using System;
using Hlua;

using var world = new LuaWorld();
var loaded = world.Load("calc", "exports.one = function() return 1 end", LuaPolicy.Safe);

var calc = world.GetScript("calc");

Console.WriteLine(ReferenceEquals(calc, loaded));
Console.WriteLine(world.GetScript("missing") is null);
```

Output:

```text
True
True
```

### `Register(string name, Delegate fn)`

Makes `fn` a global in every script of this world, now and later. If the first parameter of `fn` has type `LuaScript`, it receives the calling script. Registering a name again replaces the callback. Throws `ArgumentNullException` if `fn` is null. The full callback rules are in [callbacks](callbacks.md).

**Test:** `doc_example_csharp_readme_world_register`

```csharp
using System;
using Hlua;

using var w = new LuaWorld();
var s = w.Load("m", "exports.run = function() log('hello from Lua') end", LuaPolicy.Safe);

w.Register("log", (Action<string>)Console.WriteLine);

s.Call("run");
```

Output:

```text
hello from Lua
```

### `Unregister(string name)`

Removes a world-wide callback. Throws `LuaException` for an unknown name. A saved copy of the function that Lua still holds fails with `was unregistered` when it is called.

**Test:** `doc_example_csharp_readme_world_unregister`

```csharp
using System;
using Hlua;

using var w = new LuaWorld();
var s = w.Load("m", "exports.run = function() log('hello from Lua') end", LuaPolicy.Safe);
w.Register("log", (Action<string>)Console.WriteLine);

w.Unregister("log");

try { s.Call("run"); }
catch (LuaException e) { Console.WriteLine(e.Message); }
```

Output:

```text
m:1: attempt to call a nil value (global 'log')
```

### `Resolver` property

`public Func<string, (string Code, LuaPolicy Policy)?>? Resolver { get; set; }`

Called when a script reads `scripts.<name>` for a script that is not loaded. Return `(code, policy)` to load it, or `null` to fail with `could not load script`. Set it to `null` to stop loading. An exception thrown by the resolver is rethrown to the host as `LuaException` with the original as `InnerException`.

**Test:** `doc_example_csharp_readme_world_resolver`

```csharp
using System;
using Hlua;

using var w = new LuaWorld();

w.Resolver = name => name == "lib" ? ("exports.f = function() return 42 end", LuaPolicy.Safe) : null;

var s = w.Load("main", "exports.run = function() return scripts.lib.f() end", LuaPolicy.Safe);
Console.WriteLine(s.Call<int>("run"));
```

Output:

```text
42
```

### `CreateTable()` returns `LuaTable`

Creates an empty table in this world. Dispose it when you are done. See [values and tables](values-and-tables.md).

**Test:** `doc_example_csharp_readme_world_create_table`

```csharp
using System;
using Hlua;

using var w = new LuaWorld();

using (var t = w.CreateTable()) { t["hp"] = 10; Console.WriteLine(t.Get<long>("hp")); }

Console.WriteLine(w.LiveRefs);
```

Output:

```text
10
0
```

### `Fire(string eventName, LuaTable? fields, params string[] writable)` returns `LuaFireResult`

Runs the handlers that scripts loaded with `LuaLibs.Events` subscribed to `eventName`, as `handler(e, "host")`. `fields` (null for none) is updated in place with the values handlers change through `event_set`, limited to the names in `writable`. `LuaFireResult` has `Cancelled` (a handler returned `false`) and `Failed` (handlers that raised an error). See [callbacks, events](callbacks.md#events-subscribers-can-change-or-cancel).

### `Tick()`

Call this once per host frame. It releases table and function references that the garbage collector freed, and it runs deferred `__gc` finalizers. It also resets each script's frame counters (`StepsPerFrame` budget). If a callback failed during those finalizers, `Tick` rethrows it as `LuaException`.

**Test:** `doc_example_csharp_readme_world_tick`

```csharp
using System;
using Hlua;

using var w = new LuaWorld();
var s = w.Load("m", "exports.work = function() local t = 0 for i = 1, 20000 do t = t + i end return t end", new LuaPolicy { Libs = LuaLibs.Safe, StepsPerFrame = 100000 });

for (int i = 0; i < 3; i++)
{
    try { Console.WriteLine(s.Call<long>("work")); }
    catch (LuaException e) { Console.WriteLine(e.Message); }
}

w.Tick();

Console.WriteLine(s.Call<long>("work"));
```

Output:

```text
200010000
200010000
hlua: step budget exhausted
200010000
```

### `SetHostMemoryLimit(ulong bytes)` and `HostMemoryUsed`

`SetHostMemoryLimit` caps the host state's memory (0 = unlimited, the default). Data copied into the host (callback arguments and results) fails with a `LuaException` containing `not enough memory` once it would pass the cap. `HostMemoryUsed` is the bytes the host state holds now.

### `LiveRefs`

`public ulong LiveRefs { get; }`. The number of table, function and coroutine references the world holds for the host right now. It rises when you get one and falls when you dispose it (or the garbage collector frees it and `Tick` releases it), so a loop that leaves it higher each round leaks.

### `Dispose()`

Frees the world and every script in it. Calling `Dispose` again does nothing. Calling `Tick` or the other members after `Dispose` throws `ObjectDisposedException`. Calling `Dispose` inside a callback throws `InvalidOperationException`. A callback failure raised while freeing (for example from a `__gc` finalizer) is dropped, not rethrown.

## Guarantees you can rely on

What you can observe from C#. The rules behind them are on the C pages: [sandboxing](../c/sandboxing.md), [internals](../c/internals.md), [errors](../c/errors.md).

- **Handles from another world are refused.** Passing a `LuaTable`, `LuaFunction` or `LuaCoroutine` made by one `LuaWorld` to another throws `LuaException` with the message `hlua: value belongs to another world`, before any native call.
- **Check leaks with `LuaWorld.LiveRefs`.** It rises when you get a table, function or coroutine and falls when you dispose it ([`LiveRefs`](#liverefs)).
- **Host memory.** `SetHostMemoryLimit` caps the host state; going over throws `LuaException` containing `not enough memory` ([`HostMemoryUsed`](#sethostmemorylimitulong-bytes-and-hostmemoryused)).
- **Memory limit.** A script that passes its `Memory` limit gets the error `not enough memory`, which reaches the host as a `LuaException`.
- **Step limits.** A script that passes a step limit makes the host call throw `LuaException` (`hlua: call step limit exceeded` for `StepsPerCall`). `pcall` and `coroutine.resume` inside the script cannot swallow it.
- **Coroutines.** See [coroutines and threads](coroutines-and-threads.md).

## LuaScript

`public sealed class LuaScript`

A script loaded into a world. You get one from `LuaWorld.Load`, or from the resolver.

### `Name` and `World`

`Name` is the name the script was loaded with. `World` is the `LuaWorld` it belongs to.

### `Call(string export, params object?[] args)` returns `object?[]`

Calls `exports.<export>` with `args` and returns the results. A call returns at most 16 results: extra results are dropped. Arguments and results are converted as described in [values and tables](values-and-tables.md).

Throws `LuaException` if the script has been unloaded, if the export does not exist, or if the Lua code raises an error. The Lua error message is in the exception message.

**Test:** `doc_example_csharp_readme_script_call`

```csharp
using System;
using Hlua;

using var world = new LuaWorld();
var s = world.Load("m", "exports.add = function(a, b) return a + b end", LuaPolicy.Safe);

object?[] r = s.Call("add", 2, 3);

Console.WriteLine(r[0]);
```

Output:

```text
5
```

### `Call<T>(string export, params object?[] args)` returns `T`

Calls like `Call`, converts the first result to `T`, and disposes the other results that hold references. An export that returns no value gives `default(T)`. A conversion failure throws `InvalidCastException`, and a number out of range for `T` throws `OverflowException`.

**Test:** `doc_example_csharp_readme_script_call_generic`

```csharp
using System;
using Hlua;

using var world = new LuaWorld();
var s = world.Load("m", "exports.add = function(a, b) return a + b end", LuaPolicy.Safe);

int n = s.Call<int>("add", 2, 3);

Console.WriteLine(n);
```

Output:

```text
5
```

### `Register(string name, Delegate fn)` and `Unregister(string name)`

The same as the world members, but the callback is a global of this script only. `Unregister` throws `LuaException` for an unknown name.

**Test:** `doc_example_csharp_readme_script_register`

```csharp
using System;
using Hlua;

using var world = new LuaWorld();
var s = world.Load("m", "exports.hello = function() return who() end", LuaPolicy.Safe);

s.Register("who", (Func<LuaScript, string>)(caller => caller.Name));
Console.WriteLine(s.Call<string>("hello"));

s.Unregister("who");
try { s.Call("hello"); }
catch (LuaException e) { Console.WriteLine(e.Message); }
```

Output:

```text
m
m:1: attempt to call a nil value (global 'who')
```

### `Usage` property

`public LuaUsage Usage { get; }`

Returns a `LuaUsage` with the script's memory in bytes (`Memory`) and `StepsThisFrame`, the VM steps it has used since the last `Tick`. Throws `LuaException` after `Unload`.

**Test:** `doc_example_csharp_readme_script_usage`

```csharp
using System;
using Hlua;

using var world = new LuaWorld();
var s = world.Load("m", "exports.f = function() return 1 end", LuaPolicy.Safe);
s.Call("f");

var usage = s.Usage;

Console.WriteLine(usage.Memory > 0);
Console.WriteLine(usage.StepsThisFrame > 0);
```

Output:

```text
True
True
```

### `SetLimits(LuaPolicy policy)`

Changes the memory and step limits of a loaded script. Its `Libs` value is ignored: libraries are fixed at load time.

**Test:** `doc_example_csharp_readme_script_set_limits`

```csharp
using System;
using Hlua;

using var world = new LuaWorld();
var s = world.Load("m", "exports.spin = function() while true do end end", LuaPolicy.Safe);

s.SetLimits(new LuaPolicy { Libs = LuaLibs.Safe, Memory = 1 << 20, StepsPerCall = 100_000 });

try { s.Call("spin"); }
catch (LuaException e) { Console.WriteLine(e.Message); }
```

Output:

```text
hlua: call step limit exceeded
```

### `Remove(string path)`

Removes a global from the script's environment: one function such as `"os.time"`, or a whole library such as `"os"`. Throws `LuaException` if a part before the last one is not a table, for example `not a table: hi` for `"hi.x"` when `hi` is a string, or `not a table: zz` when `zz` does not exist. A missing last part is not an error.

**Test:** `doc_example_csharp_readme_script_remove`

```csharp
using System;
using Hlua;

using var world = new LuaWorld();
const string code = "exports.check = function() return type(os) .. ' ' .. type(os and os.time) end";

// One function: os.time goes, the rest of os stays.
var one = world.Load("one", code, LuaPolicy.Safe);
one.Remove("os.time");
Console.WriteLine("os.time removed: " + one.Call<string>("check"));

// The whole library: the global os is gone.
var all = world.Load("all", code, LuaPolicy.Safe);
all.Remove("os");
Console.WriteLine("os removed: " + all.Call<string>("check"));
```

Output:

```text
os.time removed: table nil
os removed: nil nil
```

Removing `string` only removes the global name: string methods such as `("x"):rep(3)` still work through the string metatable, so remove `string.rep` itself to stop those. A trusted script can also get a removed library back with `require`. To keep a whole library out from the start, leave its flag out of `LuaPolicy.Libs`.

### `CollectGarbage()`

Runs a full garbage collection in this script's Lua state, so memory of dropped tables shows in `Usage` at once. Throws `LuaException` (`unknown script`) after `Unload`, and `LuaException` (`script is running`) if the script is running, for example when a callback tries to collect the script that called it. A callback failure raised by a `__gc` finalizer is rethrown.

**Test:** `doc_example_csharp_readme_script_collect_garbage`

```csharp
using System;
using Hlua;

using var world = new LuaWorld();
var s = world.Load("m", "exports.fill = function() local t = {} for i = 1, 20000 do t[i] = {i} end end", LuaPolicy.Safe);
s.Call("fill");
ulong before = s.Usage.Memory;

s.CollectGarbage();

Console.WriteLine(s.Usage.Memory < before);
```

Output:

```text
True
```

### `Unload()`

Unloads the script and runs its `__gc` finalizers (only trusted scripts can have them). A callback failure raised by a finalizer is rethrown after the unload. After a successful `Unload`, the script is gone: `Call`, `Usage` and a second `Unload` all throw `LuaException` (`unknown script`). A callback cannot unload the script that is calling it: that throws `LuaException` (`script is running`).

**Test:** `doc_example_csharp_readme_script_unload`

```csharp
using System;
using Hlua;

using var world = new LuaWorld();
var s = world.Load("m", "exports.f = function() return 1 end", LuaPolicy.Safe);

s.Unload();

try { s.Call("f"); }
catch (LuaException e) { Console.WriteLine(e.Message); }
```

Output:

```text
unknown script
```

## LuaPolicy

`public struct LuaPolicy`

Limits and libraries for one script. A value of `0` means unlimited. A guide with every flag, the budgets, error texts and runnable examples is in [sandboxing](sandboxing.md).

| Member | Meaning |
|---|---|
| `Libs` (`LuaLibs`) | Standard libraries the script gets. Fixed at load time. |
| `Memory` (`ulong`) | Memory limit in bytes. A script that goes over it fails with a `LuaException` (`not enough memory`). |
| `StepsPerFrame` (`ulong`) | VM steps allowed between two `Tick` calls. |
| `StepsPerCall` (`ulong`) | VM steps allowed in one `Call`. |

`LuaPolicy.Safe` is `Libs = LuaLibs.Safe` with no limits. `LuaPolicy.Trusted` is `Libs = LuaLibs.All` with no limits.

**Test:** `doc_example_csharp_readme_policy_limits`

```csharp
using System;
using Hlua;

using var world = new LuaWorld();

var p = new LuaPolicy { Libs = LuaLibs.Safe, StepsPerFrame = 100_000, StepsPerCall = 10_000 };

var s = world.Load("m", "exports.spin = function() while true do end end", p);
try { s.Call("spin"); }
catch (LuaException e) { Console.WriteLine(e.Message); }
```

Output:

```text
hlua: call step limit exceeded
```

A script that exceeds `StepsPerFrame` fails its call with a `LuaException` (`hlua: step budget exhausted`). One that exceeds `StepsPerCall` fails with `hlua: call step limit exceeded`.

## LuaLibs

`[Flags] public enum LuaLibs : uint`

| Value | Meaning |
|---|---|
| `None` | no libraries |
| `Base` | base functions |
| `Package` | `package` |
| `Coroutine` | `coroutine` |
| `Debug` | `debug` |
| `Io` | `io` |
| `Math` | `math` |
| `Os` | `os` |
| `String` | `string` |
| `Table` | `table` |
| `Utf8` | `utf8` |
| `Events` | `subscribe`, `unsubscribe`, `event_set`, `fire`; see [callbacks](callbacks.md#events-subscribers-can-change-or-cancel) |
| `Trusted` | open the libraries unmodified. Without it, `package`, `debug` and `io` are never opened (`hlua/hlua.h`) |
| `NoExport` | other scripts cannot read this script's exports; see [exports](exports.md#restricting-exports) |
| `NoImport` | this script cannot read other scripts' exports; see [exports](exports.md#restricting-exports) |
| `Safe` | `Base`, `Coroutine`, `Math`, `Os`, `String`, `Table`, `Utf8`, `Events` |
| `All` | every library, with `Trusted` |

With `LuaLibs.Safe`, `io`, `debug` and `package` are `nil` in the script, and so is `os.execute`. With `LuaLibs.Trusted` or `All` they are present.

## LuaUsage

`public readonly struct LuaUsage`

| Member | Type | Meaning |
|---|---|---|
| `Memory` | `ulong` | Bytes in use by the script. |
| `StepsThisFrame` | `ulong` | VM steps the script has used since the last `Tick`, across all its calls. `Tick` resets it to 0. |

## LuaException

`public sealed class LuaException : Exception`

Raised for each error the native layer reports: a syntax error, an unknown script or export, a Lua runtime error, a limit hit, or a failed native call. It has two constructors, `(string message)` and `(string message, Exception inner)`. The inner exception is set when a callback or resolver threw a non-`LuaException`.

## Frame-loop example

Two scripts with different policies run in one world. Each frame the host calls both, ticks the world, and reads the usage.

**Test:** `doc_example_csharp_readme_frame_loop`

```csharp
using System;
using Hlua;

var world = new LuaWorld();
var game = world.Load("game",
    "exports.frame = function() local t = 0 for i = 1, 100 do t = t + i end return t end",
    new LuaPolicy { Libs = LuaLibs.Safe, StepsPerFrame = 100_000, StepsPerCall = 10_000 });
var mod = world.Load("mod",
    "exports.frame = function() return 1 end",
    new LuaPolicy { Libs = LuaLibs.Safe, StepsPerFrame = 1000, StepsPerCall = 500 });

// Each frame: call both scripts, print the usage, then Tick to reset the frame counters.
for (int frame = 0; frame < 3; frame++)
{
    long g = game.Call<long>("frame");
    long m = mod.Call<long>("frame");
    Console.WriteLine($"frame {frame}: game={g} mod={m} steps={game.Usage.StepsThisFrame}");
    world.Tick();
}
world.Dispose();
```

Output:

```text
frame 0: game=5050 mod=1 steps=181
frame 1: game=5050 mod=1 steps=181
frame 2: game=5050 mod=1 steps=181
```
