# Rust: coroutines and threads

This page covers script coroutines that reach Rust code, closures that make the calling script wait, and how hlua behaves with OS threads. A coroutine is a Lua thread (`coroutine.create`); an OS thread is what your engine schedules. They are unrelated except in the last section. Every example is a complete program that was compiled and run, and the output shown is what it printed.

**See also:** [README.md](README.md) (World and Script), [callbacks.md](callbacks.md), [exports.md](exports.md), [../c/coroutines-and-threads.md](../c/coroutines-and-threads.md) (the C rules behind this page), [../README.md](../README.md) (index).

## Coroutine

A coroutine that reaches Rust is a `Coroutine`: as a call result, a callback argument, or a table value or key (`Value::Coroutine`). A script has to create it, because Rust cannot. A `Coroutine` is not `Clone`. Dropping the last handle releases its reference (see `World::live_refs` in [README.md](README.md#world)). Converting a `Coroutine` from another world into Lua fails with `hlua: value belongs to another world`.

- `resume<A: IntoLuaMulti, R: FromLuaMulti>(&self, args: A) -> Result<Resumed<R>>` resumes it. `Resumed::Yielded(r)` means it yielded `r`; `Resumed::Finished(r)` means it returned `r` and is dead. At most 16 values come back.
- `status(&self) -> Result<CoStatus>` is `Suspended`, `Running`, `Normal` or `Dead`. It runs no script code. `Running` is seen only inside a callback that this coroutine is running.

One resume is one metered entry into the script that owns the coroutine, so that script's `steps_per_call`, `steps_per_frame` and `memory` limits apply. If a limit kills the resume, the coroutine is dead afterwards. A coroutine continues the step-count window of the code that resumed it, and the resumer continues where the coroutine stopped, so many short resumes cannot run past the budget unmetered. A `coroutine.close` that runs `__close` handlers re-arms the closer after a kill. A resume of a dead or running coroutine returns `Err` with Lua's own text (`cannot resume dead coroutine`, `cannot resume non-suspended coroutine`). If the owner was unloaded, `resume` fails with `hlua: called function's script was unloaded` and `status` says `Dead`.

**Test:** `doc_example_rust_coroutines_and_threads_coroutine`
```rust
use hlua::{CoStatus, Coroutine, Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    let script = world.load(
        "gen",
        "local g = coroutine.create(function(a)\n\
         \x20 local b = coroutine.yield(a + 1)\n\
         \x20 return a + b\n\
         end)\n\
         function exports.gen() return g end",
        Policy::safe(),
    )?;

    let co: Coroutine = script.call("gen", ())?;
    println!("{:?}", co.status()?);
    println!("{:?}", co.resume::<_, i64>(10)?);
    println!("{:?}", co.resume::<_, i64>(5)?);
    println!("{:?}", co.status()? == CoStatus::Dead);
    if let Err(e) = co.resume::<_, i64>(()) {
        println!("error: {}", e.message());
    }
    match co.status()? {
        CoStatus::Dead => println!("dead"),
        _ => println!("alive"),
    }
    Ok(())
}
```

Output:

```text
Suspended
Yielded(11)
Finished(15)
true
error: cannot resume dead coroutine
dead
```

A coroutine can also be passed between scripts: the other script gets a proxy that `coroutine.resume`, `status` and `close` accept (see [exports.md](exports.md#what-crosses-between-scripts)). A script coroutine that calls another script's function can suspend even if the yield happens in the other script ([C page](../c/coroutines-and-threads.md#yields-across-scripts)).

## Yield: a callback that makes the script wait

A closure may return `Yield(values)` instead of plain values. The calling script's coroutine suspends and whoever resumed it receives `values` as `Resumed::Yielded`. When the coroutine is resumed again, the resume values become the closure's results in the script. A closure may also return `Result<Yield<T>, E>`: `Ok` yields, `Err` raises a Lua error as usual.

Called outside a coroutine that can yield (a script's main chunk, or an export the host called directly), the script gets Lua's own error `attempt to yield from outside a coroutine`.

Together with `Coroutine` this gives the usual game `wait(n)`. The script waits; Rust decides when to resume it. The program below keeps the coroutine, remembers the frame to wake it at, and resumes it from the frame loop.

**Test:** `doc_example_rust_coroutines_and_threads_yield`
```rust
use hlua::{CoStatus, Coroutine, Policy, Resumed, Script, Value, World, Yield};

fn main() -> hlua::Result<()> {
    let world = World::new();
    world.register("wait", |_: &Script, n: i64| Yield(n))?;
    let boss = world.load(
        "boss",
        "function exports.start()\n\
         \x20 return coroutine.create(function(who)\n\
         \x20   wait(2)\n\
         \x20   wait(1)\n\
         \x20   return who .. ' is done'\n\
         \x20 end)\n\
         end\n\
         function exports.now() return wait(1) end",
        Policy::safe(),
    )?;

    let co: Coroutine = boss.call("start", ())?;
    let mut wake = 0;
    let mut first = true;
    for frame in 0..6 {
        if co.status()? == CoStatus::Suspended && frame >= wake {
            let r: Resumed<Value> = if first {
                first = false;
                co.resume("boss")?
            } else {
                co.resume(())?
            };
            match r {
                Resumed::Yielded(Value::Integer(n)) => {
                    wake = frame + n;
                    println!("frame {frame}: waits {n} frames");
                }
                Resumed::Finished(Value::String(s)) => println!("frame {frame}: {s}"),
                other => println!("unexpected: {other:?}"),
            }
        }
        world.tick();
    }

    if let Err(e) = boss.call::<()>("now", ()) {
        println!("error: {}", e.message());
    }
    Ok(())
}
```

Output:

```text
frame 0: waits 2 frames
frame 2: waits 1 frames
frame 3: boss is done
error: attempt to yield from outside a coroutine
```

## Threads

Different worlds may run on different OS threads at the same time. One world is used from one thread at a time. `World`, `Script`, `Table`, `Function` and `Coroutine` hold an `Rc`, so none of them is `Send`. The compiler stops you from moving them to another thread. Create the world on the thread that uses it. Worlds share no mutable state, so threads need no lock.

**Test:** `doc_example_rust_coroutines_and_threads_threads`
```rust
use hlua::{Policy, World};

fn main() {
    let handles: Vec<_> = (0..4)
        .map(|i| {
            std::thread::Builder::new()
                .stack_size(1 << 20) // Lua needs at least 1 MB of stack
                .spawn(move || {
                    let world = World::new(); // each thread makes its own world
                    let s = world
                        .load("m", "function exports.f(x) return x * 2 end", Policy::safe())
                        .unwrap();
                    s.call::<i64>("f", i).unwrap()
                })
                .unwrap()
        })
        .collect();
    for h in handles {
        println!("{}", h.join().unwrap());
    }
}
```

Output:

```text
0
2
4
6
```

A callback runs on the thread that made the call into the script. Keep a world's callbacks free of data that other threads touch, or guard it yourself. For stack sizes see [README.md](README.md#threads-and-stack). The C rules are in [../c/coroutines-and-threads.md](../c/coroutines-and-threads.md#os-threads).
