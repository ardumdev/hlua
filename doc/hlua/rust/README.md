# Rust: getting started, World and Script

This page adds the `hlua` crate to a project, builds and tests it, and runs a first script. It then documents the crate root API: `Error`, `Result`, `Libs`, `Policy`, `Usage`, `World` and `Script`. Values and tables, and host callbacks, have their own pages.

**See also:** [values-and-tables.md](values-and-tables.md), [callbacks.md](callbacks.md), [exports.md](exports.md), [sandboxing.md](sandboxing.md) (libraries, memory and step budgets), [../c/sandboxing.md](../c/sandboxing.md) (policy internals), [plain Lua](plain-lua.md) · [../README.md](../README.md) (index).

## Requirements and build

- Rust stable (edition 2021) and a C compiler. The crate has no runtime dependencies. `build.rs` compiles the C sources with the `cc` crate.
- On Linux the crate links `dl` and `m`. On macOS it defines `LUA_USE_MACOSX`.
- The crate must stay at `bindings/rust/hlua` in this repository. `build.rs` reads `../../../src` and `../../../hlua`.

Use a release tag as a git dependency (needs a C compiler; the crate compiles the C sources itself). The crate is not published to crates.io.

```toml
[dependencies]
hlua = { git = "https://github.com/ardumdev/hlua", tag = "vX.Y.Z" }
```

From a checkout (for contributors), use a path dependency:

```toml
[dependencies]
hlua = { path = "<repo>/bindings/rust/hlua" }
```

Build and test (from the repository root):

```
cargo test --manifest-path bindings/rust/hlua/Cargo.toml
```

This includes `tests/sandbox.rs`, which runs the shared sandbox attack scenario (`tests/sandbox/`) through the safe API.

## Quick start

This loads a one-line script and calls its `add` function. The type you ask for (`i64`) tells `call` how to convert the result.

**Test:** `doc_example_rust_readme_quick_start`
```rust
use hlua::{Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    let script = world.load(
        "math.lua",
        "function exports.add(a, b) return a + b end",
        Policy::safe(),
    )?;

    let sum: i64 = script.call("add", (2, 3))?;
    println!("2 + 3 = {sum}");
    Ok(())
}
```

Output:

```text
2 + 3 = 5
```


`script.call("add", ...)` runs `exports.add` in the script.

## Reference

### Error and Result

`Error` holds a message. `Error::new(msg)` builds one, and `message()` returns it as `&str`. `Display` and `std::error::Error` are implemented. Every fallible call returns `Result<T>`, which is `std::result::Result<T, Error>`.

Messages from Lua keep their Lua text, and load errors name the chunk. Errors raised by the crate itself start with `hlua:`, for example `hlua: string contains NUL` when a name or path has a NUL byte.

A load error names the chunk, and a bad name is refused by the crate:

**Test:** `doc_example_rust_readme_error_and_result`
```rust
use hlua::{Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();

    // A syntax error: the message names the chunk.
    if let Err(e) = world.load("bad.lua", "x = = 1", Policy::safe()) {
        println!("load failed: {}", e.message());
    }

    // A NUL byte in the name is refused by the crate itself.
    if let Err(e) = world.load("a\0b", "", Policy::safe()) {
        println!("bad name: {}", e.message());
    }
    Ok(())
}
```

Output:

```text
load failed: bad.lua:1: unexpected symbol near '='
bad name: hlua: string contains NUL
```


An error raised inside Lua, or a missing export, comes back from `call` as an `Err`:

**Test:** `doc_example_rust_readme_error_kinds`
```rust
use hlua::{Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    let enemy = world.load(
        "enemy.lua",
        "function exports.attack() error('out of mana') end",
        Policy::safe(),
    )?;

    // An error raised in Lua keeps its Lua text.
    if let Err(e) = enemy.call::<()>("attack", ()) {
        println!("lua error: {}", e.message());
    }

    // A missing export is an error too.
    if let Err(e) = enemy.call::<()>("flee", ()) {
        println!("missing export: {}", e.message());
    }
    Ok(())
}
```

Output:

```text
lua error: enemy.lua:1: out of mana
missing export: no export 'flee'
```


### Libs

`Libs` is a set of library flags. Combine them with `|`. `bits()` returns the raw `u32` (the same values as `HLUA_LIB_*` in `hlua/hlua.h`).

| Constant | Bits | Library |
|---|---|---|
| `BASE` | `0x001` | base functions |
| `PACKAGE` | `0x002` | `package` (needs `TRUSTED`) |
| `COROUTINE` | `0x004` | coroutines |
| `DEBUG` | `0x008` | `debug` (needs `TRUSTED`) |
| `IO` | `0x010` | `io` (needs `TRUSTED`) |
| `MATH` | `0x020` | math |
| `OS` | `0x040` | `os` |
| `STRING` | `0x080` | string |
| `TABLE` | `0x100` | table |
| `UTF8` | `0x200` | utf8 |
| `EVENTS` | `0x400` | `subscribe`, `unsubscribe`, `event_set`, `fire`; see [callbacks](callbacks.md#events-subscribers-can-change-or-cancel) |
| `TRUSTED` | `0x10000` | open the libraries unmodified |
| `NOEXPORT` | `0x20000` | other scripts cannot read this script's exports; see [exports](exports.md#restricting-exports) |
| `NOIMPORT` | `0x40000` | this script cannot read other scripts' exports; see [exports](exports.md#restricting-exports) |
| `SAFE` | `0x7E5` | BASE, COROUTINE, MATH, OS, STRING, TABLE, UTF8, EVENTS |
| `ALL` | `0x107FF` | every library, plus TRUSTED |

Without `TRUSTED`, the `PACKAGE`, `DEBUG` and `IO` bits are ignored: those libraries are never opened. `World::load` reads `libs` once. `Script::set_limits` ignores it.

Asking for `DEBUG` without `TRUSTED` does nothing, so only the trusted script has `debug`:

**Test:** `doc_example_rust_readme_libs`
```rust
use hlua::{Libs, Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    let code = "function exports.has_debug() return debug ~= nil end";

    // DEBUG is ignored without TRUSTED, so the library is never opened.
    let policy = Policy { libs: Libs::SAFE | Libs::DEBUG, ..Policy::safe() };
    let safe = world.load("safe.lua", code, policy)?;
    println!("safe has debug: {}", safe.call::<bool>("has_debug", ())?);

    let trusted = world.load("trusted.lua", code, Policy::trusted())?;
    println!("trusted has debug: {}", trusted.call::<bool>("has_debug", ())?);
    Ok(())
}
```

Output:

```text
safe has debug: false
trusted has debug: true
```


### Policy

`Policy` holds the host's limits for one script:

| Field | Meaning |
|---|---|
| `libs: Libs` | libraries to open. Used only by `World::load`. |
| `memory: u64` | most bytes the script's state may hold. |
| `steps_per_frame: u64` | VM steps per frame. `World::tick` refills it. |
| `steps_per_call: u64` | VM steps per entry into the script. |

A limit of `0` means unlimited. `Policy::safe()` is `Libs::SAFE` with all limits `0`. `Policy::trusted()` is `Libs::ALL` with all limits `0`. Build a custom policy with struct update syntax, as in the examples on this page. For every library flag, the budgets, the errors each limit gives and runnable examples, see [sandboxing.md](sandboxing.md); for internals, see [../c/sandboxing.md](../c/sandboxing.md).

Stop a script that never returns with `steps_per_call`:

**Test:** `doc_example_rust_readme_policy`
```rust
use hlua::{Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    let policy = Policy { steps_per_call: 1000, ..Policy::safe() };
    let ai = world.load("ai.lua", "function exports.think() while true do end end", policy)?;

    // The endless loop is stopped after 1000 VM steps.
    match ai.call::<()>("think", ()) {
        Ok(()) => println!("finished"),
        Err(e) => println!("stopped: {}", e.message()),
    }
    Ok(())
}
```

Output:

```text
stopped: hlua: call step limit exceeded
```


Cap the memory a script may hold with `memory`:

**Test:** `doc_example_rust_readme_policy_limits`
```rust
use hlua::{Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    let policy = Policy { memory: 1 << 20, ..Policy::safe() };
    let modder = world.load(
        "mod.lua",
        "function exports.hog() return string.rep('x', 10000000) end",
        policy,
    )?;

    // A 10 MB string does not fit in a 1 MiB state.
    match modder.call::<String>("hog", ()) {
        Ok(s) => println!("got {} bytes", s.len()),
        Err(e) => println!("stopped: {}", e.message()),
    }
    Ok(())
}
```

Output:

```text
stopped: not enough memory
```


### Usage

`Usage` is returned by `Script::usage`:

- `memory`: bytes the script's state holds now.
- `steps_this_frame`: VM steps the script has run since the last `tick`.

### World

`World` owns one Lua world, which holds any number of scripts.

- `World::new()` creates an empty world. It panics only if the C world cannot be allocated. `World::default()` is the same.
- `Clone` is cheap and shares the same world. Every clone sees the same scripts.
- `World` is not `Send`. Use one world from one thread.
- `load(&self, name, code, policy) -> Result<Script>` compiles `code` as a script called `name` under `policy`. It errors on a NUL byte in `name`, on a duplicate `name` in this world, and on a syntax error.
- `script(&self, name) -> Option<Script>` returns the script loaded under `name`, or `None` if there is none, or it is still loading, or `name` has a NUL byte. It never calls the resolver, so it does not load anything. A handle from `script` works like one from `load`.
- `tick(&self)` refills every script's `steps_per_frame`. Call it once per frame.
- `set_host_memory_limit(&self, bytes: u64) -> Result<()>` caps the host state's memory (0 = unlimited, the default). Data copied into the host (callback arguments and results) fails with `not enough memory` once it would pass the cap. `host_memory_used(&self) -> Result<u64>` reports the bytes the host state holds now.
- `live_refs(&self) -> u64` counts the references (tables, functions, coroutines) the host holds in this world that were not yet dropped. Use it to check that a loop does not leak: the number is the same before and after.
- `fire(&self, event, fields: &Table, writable: &[&str]) -> Result<Fired>` runs the handlers scripts subscribed with `subscribe`; `Fired` has `cancelled: bool` and `failed: u32`. See [callbacks](callbacks.md#events-subscribers-can-change-or-cancel).
- Also on `World`: `create_table`, `register`, `unregister` and `set_resolver`. They are documented in [values-and-tables.md](values-and-tables.md) and [callbacks.md](callbacks.md).

Drop: the last `World` handle frees the C world and closes every script in it. A `Script`, `Table` or `Function` keeps the world alive.

A clone shares the world, so a script name can be used only once across all clones:

**Test:** `doc_example_rust_readme_world`
```rust
use hlua::{Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    let same_world = world.clone();

    world.load("player.lua", "", Policy::safe())?;

    // A clone shares the world, so the name "player.lua" is taken.
    if let Err(e) = same_world.load("player.lua", "", Policy::safe()) {
        println!("duplicate: {}", e.message());
    }

    // Call this once per frame to refill steps_per_frame.
    world.tick();
    Ok(())
}
```

Output:

```text
duplicate: script 'player.lua' already loaded
```


### Script

`Script` is one loaded script. It is `Clone`; clones refer to the same script.

- `name(&self) -> &str`: the name given to `load`.
- `world(&self) -> World`: the world the script lives in.
- `call::<R>(&self, export, args) -> Result<R>` calls the global function `exports.<export>`. `args` is any tuple of values that convert to Lua. `R` is the result type. Up to 16 results are returned. A Lua error becomes an `Err` with the Lua text. A missing export is an `Err`.
- `set_limits(&self, policy) -> Result<()>` replaces the memory and step limits. `policy.libs` is ignored.
- `remove(&self, path) -> Result<()>` removes the value at `path` from the script: one function such as `"os.time"`, or a whole library such as `"os"`.
- `usage(&self) -> Result<Usage>` reports memory and steps.
- `collect_garbage(&self) -> Result<()>` runs a full garbage collection in this script's Lua state, so `usage().memory` drops after the script lets go of big data. It errors with `unknown script` for an unloaded script and with `script is running` while the script is running, for example when called from one of its own callbacks.
- `unload(self) -> Result<()>` unloads the script. It is refused while the script is running. Other clones of the same script then return errors.

Read the name and the usage of a script:

**Test:** `doc_example_rust_readme_script_load`
```rust
use hlua::{Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    let script = world.load("score.lua", "function exports.points() return 10 end", Policy::safe())?;

    println!("name: {}", script.name());

    let usage = script.usage()?;
    println!("uses memory: {}", usage.memory > 0);
    println!("has run steps: {}", usage.steps_this_frame > 0);
    Ok(())
}
```

Output:

```text
name: score.lua
uses memory: true
has run steps: true
```


Change the limits of a script that is already loaded:

**Test:** `doc_example_rust_readme_script_call`
```rust
use hlua::{Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    let script = world.load("ai.lua", "function exports.think() while true do end end", Policy::safe())?;

    // Replace the limits after loading. The libs field is ignored here.
    script.set_limits(Policy { steps_per_call: 1000, ..Policy::safe() })?;

    if let Err(e) = script.call::<()>("think", ()) {
        println!("stopped: {}", e.message());
    }
    Ok(())
}
```

Output:

```text
stopped: hlua: call step limit exceeded
```


Remove one library function from one script:

**Test:** `doc_example_rust_readme_script_globals`
```rust
use hlua::{Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    let script = world.load(
        "text.lua",
        "function exports.line() return string.rep('-', 5) end",
        Policy::safe(),
    )?;
    println!("before: {}", script.call::<String>("line", ())?);

    // Take string.rep away from this script.
    script.remove("string.rep")?;

    if let Err(e) = script.call::<String>("line", ()) {
        println!("after: {}", e.message());
    }
    Ok(())
}
```

Output:

```text
before: -----
after: text.lua:1: attempt to call a nil value (field 'rep')
```


Remove one function or a whole library:

**Test:** `doc_example_rust_readme_script_exports`
```rust
use hlua::{Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    let code = "function exports.check() return type(os) .. ' ' .. type(os and os.time) end";

    // One function: os.time goes, the rest of os stays.
    let one = world.load("one.lua", code, Policy::safe())?;
    one.remove("os.time")?;
    println!("os.time removed: {}", one.call::<String>("check", ())?);

    // The whole library: the global os is gone.
    let all = world.load("all.lua", code, Policy::safe())?;
    all.remove("os")?;
    println!("os removed: {}", all.call::<String>("check", ())?);
    Ok(())
}
```

Output:

```text
os.time removed: table nil
os removed: nil nil
```

Removing `string` only removes the global name: string methods such as `("x"):rep(3)` still work through the string metatable, so remove `string.rep` itself to stop those. A trusted script can also get a removed library back with `require`. To keep a whole library out from the start, leave it out of `Policy::libs`.


Look a script up by name and collect its garbage:

**Test:** `doc_example_rust_readme_script_errors`
```rust
use hlua::{Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    world.load(
        "cache.lua",
        "function exports.fill() t = {} for i = 1, 100000 do t[i] = {i} end end \
         function exports.drop() t = nil end",
        Policy::safe(),
    )?;

    // Find the script again by name. Unknown names give None.
    let script = world.script("cache.lua").expect("loaded");
    println!("missing: {}", world.script("other.lua").is_none());

    script.call::<()>("fill", ())?;
    let full = script.usage()?.memory;
    script.call::<()>("drop", ())?;
    script.collect_garbage()?;
    println!("memory dropped: {}", script.usage()?.memory < full / 2);
    Ok(())
}
```

Output:

```text
missing: true
memory dropped: true
```


After `unload`, other clones of the script return errors:

**Test:** `doc_example_rust_readme_script_misc`
```rust
use hlua::{Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    let script = world.load("level.lua", "", Policy::safe())?;
    let other_handle = script.clone();

    script.unload()?;

    // Other clones of the same script now return errors.
    if let Err(e) = other_handle.usage() {
        println!("after unload: {}", e.message());
    }
    Ok(())
}
```

Output:

```text
after unload: unknown script
```


## Frame loop

A host usually loads several scripts with different limits, calls them each frame, and ticks the world once per frame:

**Test:** `doc_example_rust_readme_frame_loop`
```rust
use hlua::{Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    let game = world.load(
        "game.lua",
        "function exports.update(dt) return dt * 2 end",
        Policy { steps_per_frame: 100_000, ..Policy::safe() },
    )?;
    let modder = world.load(
        "mod.lua",
        "local t = {} function exports.fill(n) for i = 1, n do t[i] = i end return #t end",
        Policy { memory: 1 << 20, steps_per_call: 10_000, ..Policy::safe() },
    )?;

    for frame in 1..=3 {
        world.tick();

        let moved: f64 = game.call("update", 0.5)?;
        let filled: i64 = modder.call("fill", 10)?;
        let steps = game.usage()?.steps_this_frame;

        println!("frame {frame}: moved={moved} filled={filled} game steps>0: {}", steps > 0);
    }
    Ok(())
}
```

Output:

```text
frame 1: moved=1 filled=10 game steps>0: true
frame 2: moved=1 filled=10 game steps>0: true
frame 3: moved=1 filled=10 game steps>0: true
```


## Threads and stack

- One thread per world. A world is never used from two threads at once. `World` is `!Send`, so create it on the thread that uses it; different worlds run on different threads in parallel. See [coroutines-and-threads.md](coroutines-and-threads.md#threads).
- Run Lua on a thread with at least 1 MB of stack. macOS secondary threads default to 512 KB, so spawn them with `std::thread::Builder::new().stack_size(1 << 20)`.
- The crate builds the C sources with the profile's optimization level. In an unoptimized (debug) build the C code needs more stack: about 1.5 MB. See the stack note in [../../hlua.md](../../hlua.md). The default 2 MB of a Rust test thread is enough.
- A callback that panics is rethrown to the host when the outermost call returns. The script sees only "callback failed".
