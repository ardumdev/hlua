# Rust: sandboxing, libraries, memory and step budgets

This page covers the policy a Rust host sets on each script: which libraries it gets, how much memory it may hold, and how many VM steps it may run per frame and per call. It lists every library flag, shows what the script and the host see when a limit is hit, and how to change limits and read usage at runtime. Every example is a complete program that was compiled and run, and the output shown is what it printed.

**See also:** [README.md](README.md) (World, Script, `Libs`, `Policy`) · [callbacks.md](callbacks.md) · [exports.md](exports.md) · [plain-lua.md](plain-lua.md) · [../c/sandboxing.md](../c/sandboxing.md) (the C guide: how steps are counted, finalizers, internals) · [../../hlua.md](../../hlua.md) (threat model) · [../README.md](../README.md) (index)

## Rules at a glance

- Every script is loaded with one `Policy`: `Policy::safe()` (safe libraries, no limits) or `Policy::trusted()` (all libraries, no limits). Build your own with struct update: `Policy { steps_per_call: 10_000, ..Policy::safe() }`.
- A limit of `0` means unlimited.
- `libs` is fixed at load. `memory`, `steps_per_frame` and `steps_per_call` can change at any time with `Script::set_limits`.
- `World::tick` refills the frame budget. Call it once per frame.
- Hitting a step limit fails the call with an `Err`; the world and the script stay usable. Hitting the memory limit fails the allocation with `not enough memory`.

## The policy

```rust
pub struct Policy {
    pub libs: Libs,
    pub memory: u64,
    pub steps_per_frame: u64,
    pub steps_per_call: u64,
}
```

| Field | Unit | 0 means | Changeable later | Notes |
|---|---|---|---|---|
| `libs` | bit set of `Libs` | no libraries at all | no | Fixed at load. `Script::set_limits` ignores it. |
| `memory` | bytes | unlimited | yes | Exact per script state. |
| `steps_per_frame` | VM steps | unlimited | yes | Shared by all calls since the last `World::tick`. |
| `steps_per_call` | VM steps | unlimited | yes | Applies to each entry into the script. |

The presets:

| Preset | `libs` | `memory` | `steps_per_frame` | `steps_per_call` |
|---|---|---|---|---|
| `Policy::safe()` | `Libs::SAFE` | 0 | 0 | 0 |
| `Policy::trusted()` | `Libs::ALL` | 0 | 0 | 0 |

There is no `Default` for `Policy`; start from one of the two presets. `Policy` is `Copy`.

## Libraries

`Libs` is a bit set. Combine flags with `|` and read the raw value with `bits()`. `World::load` opens only the libraries whose bits are set; a library that is not opened is `nil` in the script.

| Flag | Value | Safe mode (without Libs::TRUSTED) | With Libs::TRUSTED |
|---|---|---|---|
| `Libs::BASE` | `0x1` | Opened. `tostring` and `print` show an opaque per-state id instead of an address for tables, functions and userdata (also `string.format('%p')`). `dofile`, `loadfile` and `collectgarbage` are removed. `load` accepts text only. `setmetatable` refuses `__gc`. | Opened unmodified. |
| `Libs::PACKAGE` | `0x2` | Never opened (the bit is dropped). | Opened unmodified: `package` and `require`. |
| `Libs::COROUTINE` | `0x4` | Opened. `coroutine.resume`, `status` and `close` are wrapped so they also accept thread proxies from other scripts. | Opened, with the same wrappers. |
| `Libs::DEBUG` | `0x8` | Never opened (the bit is dropped). | Opened unmodified. |
| `Libs::IO` | `0x10` | Never opened (the bit is dropped). | Opened unmodified. |
| `Libs::MATH` | `0x20` | Opened. | Opened unmodified. |
| `Libs::OS` | `0x40` | Only `clock`, `date`, `difftime` and `time` remain. | Opened unmodified. |
| `Libs::STRING` | `0x80` | Opened, without `string.dump`. | Opened unmodified. |
| `Libs::TABLE` | `0x100` | Opened. | Opened unmodified. |
| `Libs::UTF8` | `0x200` | Opened. | Opened unmodified. |
| `Libs::EVENTS` | `0x400` | Opened: the globals `subscribe`, `unsubscribe`, `event_set` and `fire`. | Opened. |
| `Libs::TRUSTED` | `0x10000` | Not a library. Without it, the safe wrappers above apply and `PACKAGE`, `DEBUG` and `IO` are dropped. | Opens the chosen libraries unmodified (still only those you set). |
| `Libs::NOEXPORT` | `0x20000` | Not a library. Other scripts cannot read this script's exports; the host still can. | Same. |
| `Libs::NOIMPORT` | `0x40000` | Not a library. This script cannot read other scripts' exports. | Same. |
| `Libs::SAFE` | `0x7E5` | Composite: BASE, COROUTINE, MATH, OS, STRING, TABLE, UTF8, EVENTS. | |
| `Libs::ALL` | `0x107FF` | Composite: all eleven library bits (`0x7FF`) plus TRUSTED. | |

The rules:

- Without `Libs::TRUSTED`, the `PACKAGE`, `DEBUG` and `IO` bits are dropped even if you set them. Those three libraries are only ever opened for a trusted script.
- `Libs::TRUSTED` opens the chosen libraries unmodified. It adds no library by itself: `Libs::TRUSTED | Libs::MATH` is a script with only `math`.
- Safe mode applies the wrappers from the table (`hw_applysafe` in `hlua/hsafe.c`): it removes `dofile`, `loadfile`, `collectgarbage`, `string.dump` and every `os` function except `clock`, `date`, `difftime` and `time`, hides addresses, and refuses `__gc`.
- `Policy::safe()` is `SAFE`; `Policy::trusted()` is `ALL`, which is every library plus `TRUSTED`.
- `NOEXPORT` and `NOIMPORT` control how scripts read each other's `exports`; see [Restricting exports](../c/exports-and-resolver.md#restricting-exports).

## Safe libraries and trusted libraries

The same script, loaded with each preset. It reports which dangerous functions it can see.

**Test:** `doc_example_rust_sandboxing_safe_libs`
```rust
use hlua::{Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    let code = "exports.check = function()
      return type(io) .. ' ' .. type(os.execute) .. ' ' .. type(string.dump) .. ' ' .. type(os.time)
    end";

    // A mod: safe libraries.
    let safe = world.load("mod", code, Policy::safe())?;
    println!("safe:    {}", safe.call::<String>("check", ())?);

    // A core script you wrote yourself: every library, unmodified.
    let core = world.load("core", code, Policy::trusted())?;
    println!("trusted: {}", core.call::<String>("check", ())?);
    Ok(())
}
```

Output:

```text
safe:    nil nil nil function
trusted: table function function function
```

### Choosing libraries

Pass your own `libs` to load only some. A library without its bit is `nil`. `IO` needs `TRUSTED`.

**Test:** `doc_example_rust_sandboxing_custom_libs`

```rust
use hlua::{Libs, Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    let code = "exports.check = function()
      return type(math) .. ' ' .. type(string) .. ' ' .. type(os) .. ' ' .. type(io)
    end";

    // Only base, math and string. A library whose bit is missing is nil.
    let few = Policy { libs: Libs::BASE | Libs::MATH | Libs::STRING, ..Policy::safe() };
    println!("few:  {}", world.load("few", code, few)?.call::<String>("check", ())?);

    // IO without TRUSTED is dropped. With TRUSTED the chosen libraries are opened unmodified.
    let dropped = Policy { libs: Libs::SAFE | Libs::IO, ..Policy::safe() };
    println!("safe + IO:    {}", world.load("dropped", code, dropped)?.call::<String>("check", ())?);
    let kept = Policy { libs: Libs::SAFE | Libs::IO | Libs::TRUSTED, ..Policy::safe() };
    println!("trusted + IO: {}", world.load("kept", code, kept)?.call::<String>("check", ())?);

    println!("SAFE = {:#x}, ALL = {:#x}", Libs::SAFE.bits(), Libs::ALL.bits());
    Ok(())
}
```

Output:

```text
few:  table table nil nil
safe + IO:    table table table nil
trusted + IO: table table table table
SAFE = 0x7e5, ALL = 0x107ff
```

## Memory

`memory` is the most bytes the script's state may hold. An allocation that would go over the limit fails and the script sees `not enough memory`. A script can catch it with `pcall`, and the script stays usable. Freeing memory is always allowed, so a script over its limit can still shrink.

**Test:** `doc_example_rust_sandboxing_memory_limit`

```rust
use hlua::{Policy, World};

fn show(r: hlua::Result<String>) {
    match r {
        Ok(s) => println!("{s}"),
        Err(e) => println!("error: {}", e.message()),
    }
}

fn main() -> hlua::Result<()> {
    let world = World::new();
    let code = "
      exports.grow = function() return #string.rep('x', 2 << 20) end
      exports.small = function() return 'fine' end";

    let policy = Policy { memory: 1 << 20, ..Policy::safe() };
    let script = world.load("mod", code, policy)?;

    show(script.call::<String>("grow", ()));
    show(script.call::<String>("small", ()));
    Ok(())
}
```

Output:

```text
error: not enough memory
fine
```

The `grow` export asks for a 2 MB string against a 1 MB limit, so it fails before any steps are spent. The host sees the failure as the `Err` of `call`, with the plain message `not enough memory`.

### Memory of values that cross

Values that cross between states are copied: callback arguments and results, export calls and their results, and reads of `scripts.<name>`. While one copy runs, the destination may grow by at most twice the source script's `memory` limit. A bigger copy fails with `not enough memory`. A source without a limit has no per-copy cap. The details are in the [C guide](../c/sandboxing.md#what-copies-cost).

### The host state's cap

The host state holds every callback argument, every `call` result and every ref you keep. `World::set_host_memory_limit(bytes)` caps it (0, the default, means no cap) and `World::host_memory_used()` reads its current bytes. A good start is the refs your game keeps plus twice the largest script limit, with room to spare, for example 64 MB. When the host state hits its cap, the running call fails with `not enough memory`, and a script whose callback arguments did not fit sees the same error. Both functions return `Result<_>`.

**Test:** `doc_example_rust_sandboxing_host_memory`

```rust
use hlua::{Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    let code = "exports.big = function() return string.rep('x', 1 << 20) end";
    let script = world.load("mod", code, Policy::safe())?;

    // The 1 MB result is copied into the host state, which is capped at 64 KB.
    world.set_host_memory_limit(64 * 1024)?;
    match script.call::<String>("big", ()) {
        Ok(s) => println!("got {} bytes", s.len()),
        Err(e) => println!("error: {}", e.message()),
    }
    println!("host under its cap: {}", world.host_memory_used()? <= 64 * 1024);

    // 0 removes the cap.
    world.set_host_memory_limit(0)?;
    println!("got {} bytes", script.call::<String>("big", ())?.len());
    Ok(())
}
```

Output:

```text
error: not enough memory
host under its cap: true
got 1048576 bytes
```

## Steps

A step is one unit of work. VM instructions are charged in blocks of 1000 (a count hook fires every 1000 instructions), library work such as pattern matching, `table.concat` and `sort` is charged too, and every 64 bytes allocated costs 1 step. A limit is therefore enforced to within about one hook interval. The full rules are in the [C guide](../c/sandboxing.md#steps).

There are two budgets:

- `steps_per_frame` covers all calls into the script since the last `World::tick`. When it runs out, every call into the script fails at once until the next tick.
- `steps_per_call` covers one entry into the script, counted from the outermost entry. When it runs out, that call fails. The next call works.

Both errors are not catchable by `pcall` inside the script: the error keeps being raised until the call ends, even through coroutines. Their text has no position prefix.

### What each side sees at each limit

| Limit reached | Script sees | Host sees (`Err(e)`, `e.message()`) | `pcall` catches it? | Next call |
|---|---|---|---|---|
| `memory` | `not enough memory` | `not enough memory` | Yes | Works |
| `steps_per_frame` | `hlua: step budget exhausted` | `hlua: step budget exhausted` | No | Fails at once until `World::tick` |
| `steps_per_call` | `hlua: call step limit exceeded` | `hlua: call step limit exceeded` | No | Works |
| host state cap | `not enough memory` (callback arguments that did not fit) | `not enough memory` | Yes, in the script | Works |

A call that was killed by a step limit never returns `Ok`, even if the script swallowed the error and returned normally.

### Stop an endless loop (per-call limit)

`steps_per_call` ends a call that runs too long. `trap` tries to survive with `pcall` and cannot. The next call works.

**Test:** `doc_example_rust_sandboxing_call_limit`

```rust
use hlua::{Policy, World};

fn show(r: hlua::Result<String>) {
    match r {
        Ok(s) => println!("{s}"),
        Err(e) => println!("error: {}", e.message()),
    }
}

fn main() -> hlua::Result<()> {
    let world = World::new();
    let code = "
      exports.spin = function() while true do end end
      exports.trap = function()
        pcall(function() while true do end end)
        return 'survived'
      end
      exports.ok = function() return 'fine' end";

    let policy = Policy { steps_per_call: 10_000, ..Policy::safe() };
    let script = world.load("mod", code, policy)?;

    show(script.call::<String>("spin", ()));
    show(script.call::<String>("trap", ()));
    show(script.call::<String>("ok", ()));
    Ok(())
}
```

Output:

```text
error: hlua: call step limit exceeded
error: hlua: call step limit exceeded
fine
```

### Share a frame budget

`steps_per_frame` is shared by all calls into the script until the next `World::tick`. The first call fits, then the budget is gone. The exact call that runs out depends on how many steps each call uses.

**Test:** `doc_example_rust_sandboxing_frame_budget`

```rust
use hlua::{Policy, World};

fn show(r: hlua::Result<String>) {
    match r {
        Ok(s) => println!("{s}"),
        Err(e) => println!("error: {}", e.message()),
    }
}

fn main() -> hlua::Result<()> {
    let world = World::new();
    let code = "
      exports.work = function()
        local n = 0
        for i = 1, 3000 do n = n + i end
        return 'done'
      end";

    let policy = Policy { steps_per_frame: 10_000, ..Policy::safe() };
    let script = world.load("mod", code, policy)?;

    for i in 1..=3 {
        print!("call {i}: ");
        show(script.call::<String>("work", ()));
    }

    // A new frame refills the budget.
    world.tick();
    print!("after tick: ");
    show(script.call::<String>("work", ()));
    Ok(())
}
```

Output:

```text
call 1: done
call 2: error: hlua: step budget exhausted
call 3: error: hlua: step budget exhausted
after tick: done
```

In a game loop, call `world.tick()` once per frame, before you call into scripts.

## Changing limits at runtime

`Script::set_limits(policy)` replaces `memory`, `steps_per_frame` and `steps_per_call` of a loaded script. The `libs` field is ignored. A value of 0 removes that limit, so pass every field you want to keep. Lowering `memory` below the current use does not fail at once; the next allocation that grows the state fails.

**Test:** `doc_example_rust_sandboxing_policy_runtime`

```rust
use hlua::{Libs, Policy, World};

fn show(r: hlua::Result<String>) {
    match r {
        Ok(s) => println!("{s}"),
        Err(e) => println!("error: {}", e.message()),
    }
}

fn main() -> hlua::Result<()> {
    let world = World::new();
    let code = "
      exports.work = function()
        for i = 1, 3000 do end
        return 'done ' .. type(io)
      end";

    let script = world.load("mod", code, Policy::safe())?;
    show(script.call::<String>("work", ()));

    // Tighten: 1000 steps per call is far too little for this loop.
    script.set_limits(Policy { steps_per_call: 1_000, ..Policy::safe() })?;
    show(script.call::<String>("work", ()));

    // Relax again. The libs field is ignored: asking for ALL does not open io.
    script.set_limits(Policy { libs: Libs::ALL, steps_per_call: 100_000, ..Policy::safe() })?;
    show(script.call::<String>("work", ()));
    Ok(())
}
```

Output:

```text
done nil
error: hlua: call step limit exceeded
done nil
```

## Reading usage

`Script::usage()` returns `Result<Usage>`:

```rust
pub struct Usage {
    pub memory: u64,           // the script's current bytes
    pub steps_this_frame: u64, // steps used since the last tick, including allocation charges not yet seen by the hook
}
```

The exact numbers vary a little between runs, so the example prints comparisons.

**Test:** `doc_example_rust_sandboxing_usage`

```rust
use hlua::{Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    let code = "exports.work = function() for i = 1, 3000 do end return 'done' end";
    let script = world.load("mod", code, Policy::safe())?;

    let before = script.usage()?;
    script.call::<String>("work", ())?;
    let after = script.usage()?;
    println!("memory in use: {}", if after.memory > 0 { "yes" } else { "no" });
    println!("steps went up: {}", if after.steps_this_frame > before.steps_this_frame { "yes" } else { "no" });

    // A tick starts a new frame: the step count goes back to zero.
    world.tick();
    println!("steps after tick: {}", script.usage()?.steps_this_frame);
    Ok(())
}
```

Output:

```text
memory in use: yes
steps went up: yes
steps after tick: 0
```

## Removing a function or a library

`Script::remove(path)` removes a field from one script's environment. The path can be one function (`"os.time"`) or a whole library (`"os"`). Other scripts are not affected. A missing last key is fine; a missing or non-table intermediate name fails with `not a table: <path so far>`.

**Test:** `doc_example_rust_sandboxing_remove`

```rust
use hlua::{Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    let code = "exports.check = function()
      return type(string.rep) .. ' ' .. type(('x').rep) .. ' ' .. type(os.time) .. ' ' .. type(os.clock)
    end";
    let script = world.load("mod", code, Policy::safe())?;

    script.remove("string.rep")?; // also gone as a method: ("x"):rep
    script.remove("os.time")?;    // one function of a library
    println!("{}", script.call::<String>("check", ())?);

    // A missing intermediate name is an error.
    if let Err(e) = script.remove("math.sin.x") {
        println!("error: {}", e.message());
    }
    Ok(())
}
```

Output:

```text
nil nil nil function
error: not a table: math.sin
```

Removing a whole library only removes that global name. Strings keep their methods through the string metatable, so after `remove("string")`, `("x"):rep(3)` still works; remove the function itself (`"string.rep"`) to take it from both places. A trusted script can also get a removed library back with `require`. To keep a library out from the start, leave its bit out of `libs`.

## Errors from the API itself

`load`, `set_limits`, `remove`, `usage`, `set_host_memory_limit` and `host_memory_used` return `Err` with the message from hlua. `remove` and `load` also fail with `hlua: string contains NUL` if a name has a NUL byte.
