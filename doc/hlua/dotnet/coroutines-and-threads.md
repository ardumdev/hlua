# C#: coroutines and threads

This page covers script coroutines that reach C# code, delegates that make the calling script wait, and how hlua behaves with OS threads. A coroutine is a Lua thread (`coroutine.create`); an OS thread is what your engine schedules. They are unrelated except in the last section. Every example is a complete program that was compiled and run, and the output shown is what it printed.

**See also:** [README.md](README.md) (LuaWorld and LuaScript), [callbacks.md](callbacks.md), [exports.md](exports.md), [values-and-tables.md](values-and-tables.md), [../c/coroutines-and-threads.md](../c/coroutines-and-threads.md) (the C rules behind this page), [../rust/coroutines-and-threads.md](../rust/coroutines-and-threads.md), [../README.md](../README.md) (index).

## LuaCoroutine

A coroutine that reaches C# is a `LuaCoroutine`: as a call result, a callback argument, or a table value or key. A script has to create it, because C# cannot. Use `Call<LuaCoroutine>`, or `Call` and cast the result. It is `IDisposable`. Dispose it when you are done; a forgotten one is released on the owner thread after the garbage collector finds it (see `LuaWorld.LiveRefs` in [README.md](README.md#luaworld)). Passing a `LuaCoroutine` from another world to Lua throws `LuaException` (`hlua: value belongs to another world`).

- `Resume(params object?[] args)` returns a `LuaResult`. `Finished` is `true` when the coroutine returned (`Values` are its results) and `false` when it yielded (`Values` are the yielded values). The first resume's `args` are the function's arguments; later ones are the results of the `coroutine.yield` that suspended it. Dispose any table, function or coroutine in `Values`.
- `Resume<T>(params object?[] args)` returns a `LuaResult<T>` with `Finished` and `Value`. `Value` is the first result, converted like `Call<T>`; the other results are released. A failed conversion throws `InvalidCastException` and leaks nothing.
- `Status` is `LuaCoroutineStatus.Suspended`, `Running`, `Normal` or `Dead`. It runs no script code. `Running` is seen only inside a delegate that this coroutine is running.

One resume is one metered entry into the script that owns the coroutine, so that script's `StepsPerCall`, `StepsPerFrame` and memory limits apply. If a limit kills the resume, the coroutine is dead afterwards. A coroutine continues the step-count window of the code that resumed it, and the resumer continues where the coroutine stopped, so many short resumes cannot run past the budget unmetered. A `coroutine.close` that runs `__close` handlers re-arms the closer after a kill. A resume of a dead or running coroutine throws `LuaException` with Lua's own text (`cannot resume dead coroutine`, `cannot resume non-suspended coroutine`). If the owner was unloaded, `Resume` throws `LuaException` (`hlua: called function's script was unloaded`) and `Status` is `Dead`.

**Test:** `doc_example_csharp_coroutines_and_threads_coroutine`

```csharp
using System;
using Hlua;

using var world = new LuaWorld();
var script = world.Load("gen",
    "local g = coroutine.create(function(a)\n" +
    "  local b = coroutine.yield(a + 1)\n" +
    "  return a + b\n" +
    "end)\n" +
    "exports.gen = function() return g end", LuaPolicy.Safe);

using var co = script.Call<LuaCoroutine>("gen");
Console.WriteLine(co.Status);
var r = co.Resume<long>(10L);
Console.WriteLine($"{r.Finished} {r.Value}");
r = co.Resume<long>(5L);
Console.WriteLine($"{r.Finished} {r.Value}");
Console.WriteLine(co.Status);
try { co.Resume(); }
catch (LuaException e) { Console.WriteLine("error: " + e.Message); }
```

Output:

```text
Suspended
False 11
True 15
Dead
error: cannot resume dead coroutine
```

A coroutine can also be passed between scripts: the other script gets a proxy that `coroutine.resume`, `status` and `close` accept (see [exports.md](exports.md#what-crosses-between-scripts)). A script coroutine that calls another script's function can suspend even if the yield happens in the other script ([C page](../c/coroutines-and-threads.md#yields-across-scripts)).

## LuaYield: a delegate that makes the script wait

A registered delegate that returns `object?` may return `LuaYield.With(values)`. The calling script's coroutine suspends and whoever resumed it receives `values` in `LuaResult.Values`. When the coroutine is resumed again, the resume values become the delegate's results in the script. A delegate cannot both throw and yield, and a `void` delegate cannot yield.

Called outside a coroutine that can yield (a script's main chunk, or an export the host called directly), the script gets Lua's own error `attempt to yield from outside a coroutine`.

Together with `LuaCoroutine` this gives the usual game `wait(n)`. The script waits; C# decides when to resume it. The program below keeps the coroutine, remembers the frame to wake it at, and resumes it from the frame loop.

**Test:** `doc_example_csharp_coroutines_and_threads_yield`

```csharp
using System;
using Hlua;

using var world = new LuaWorld();
world.Register("wait", (Func<long, object?>)(n => LuaYield.With(n)));
var boss = world.Load("boss", @"
    exports.start = function()
      return coroutine.create(function(who)
        wait(2)
        wait(1)
        return who .. ' is done'
      end)
    end
    exports.now = function() return wait(1) end", LuaPolicy.Safe);

using var co = boss.Call<LuaCoroutine>("start");
long wake = 0;
bool first = true;
for (long frame = 0; frame < 6; frame++)
{
    if (co.Status == LuaCoroutineStatus.Suspended && frame >= wake)
    {
        var r = first ? co.Resume("boss") : co.Resume();
        first = false;
        if (r.Finished) Console.WriteLine($"frame {frame}: {r.Values[0]}");
        else
        {
            wake = frame + (long)r.Values[0]!;
            Console.WriteLine($"frame {frame}: waits {r.Values[0]} frames");
        }
    }
    world.Tick();
}

try { boss.Call("now"); }
catch (LuaException e) { Console.WriteLine("error: " + e.Message); }
```

Output:

```text
frame 0: waits 2 frames
frame 2: waits 1 frames
frame 3: boss is done
error: attempt to yield from outside a coroutine
```

## Threads

Different worlds may run on different OS threads at the same time. One world belongs to one thread: the thread that called `new LuaWorld()`. Using the world, its scripts, tables, functions or coroutines from another thread throws `InvalidOperationException` (`Dispose` of a table or coroutine included). Create the world on the thread that uses it, one `LuaWorld` per thread. Worlds share no mutable state, so threads need no lock. A forgotten table, function or coroutine is released on its owner thread, never by the finalizer thread.

**Test:** `doc_example_csharp_coroutines_and_threads_threads`

```csharp
using System;
using System.Threading;
using Hlua;

var results = new long[4];
var threads = new Thread[4];
for (int i = 0; i < threads.Length; i++)
{
    int n = i;
    threads[i] = new Thread(() =>
    {
        using var world = new LuaWorld(); // each thread makes its own world
        var s = world.Load("m", "exports.f = function(x) return x * 2 end", LuaPolicy.Safe);
        results[n] = s.Call<long>("f", (long)n);
    }, 1 << 20); // Lua needs at least 1 MB of stack
    threads[i].Start();
}
foreach (var t in threads) t.Join();
foreach (var r in results) Console.WriteLine(r);
```

Output:

```text
0
2
4
6
```

A delegate runs on the thread that made the call into the script. Keep a world's delegates free of data that other threads touch, or guard it yourself. For stack sizes see [README.md](README.md#luaworld). The C rules are in [../c/coroutines-and-threads.md](../c/coroutines-and-threads.md#os-threads).
