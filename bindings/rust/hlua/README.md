# hlua for Rust

Safe wrapper over the C interface `hlua/hlua.h`: sandboxed Lua scripts with memory and step limits, called from Rust.

## Install

From a release tag, as a git dependency (needs a C compiler and Rust stable; the crate compiles the C sources itself). Not published to crates.io.

```toml
[dependencies]
hlua = { git = "https://github.com/ardumdev/hlua", tag = "vX.Y.Z" }
```

From source (for contributors): clone the repository and use `hlua = { path = "<repo>/bindings/rust/hlua" }`. The crate must stay at `bindings/rust/hlua`. Build and test: `cargo test --manifest-path bindings/rust/hlua/Cargo.toml`.

## Usage

```rust
use hlua::{Policy, Script, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    let script = world.load(
        "m",
        "function exports.add(a, b) return a + b end\n\
         function exports.hello() return greet() end\n\
         function exports.boom() error('no ammo') end",
        Policy::safe(),
    )?;

    // Call an export; the type you ask for converts the result.
    let sum: i64 = script.call("add", (2, 3))?;
    println!("2 + 3 = {sum}");

    // A host callback; the first argument is the calling script.
    world.register("greet", |c: &Script, ()| format!("hello from {}", c.name()))?;
    let msg: String = script.call("hello", ())?;
    println!("{msg}");

    // A Lua error comes back as an Err with the Lua text.
    if let Err(e) = script.call::<()>("boom", ()) {
        println!("error: {}", e.message());
    }
    world.tick(); // once per frame
    Ok(())
}
```

Output:

```text
2 + 3 = 5
hello from m
error: m:3: no ammo
```

Built-in events (`subscribe`, `event_set`, `World::fire`): see [callbacks](../../../doc/hlua/rust/callbacks.md#events-subscribers-can-change-or-cancel).

Rules that matter:
- One thread per world. `World` is not `Send`; create one per thread ([threads](../../../doc/hlua/rust/coroutines-and-threads.md)).
- Run Lua on a thread with at least 1 MB of stack (macOS secondary threads default to 512 KB).
- A panic in a callback is rethrown to the host; the script only sees "callback failed". Return `Err(..)` to raise a Lua error with your text.

## More

Full documentation: [doc/hlua/rust/](../../../doc/hlua/rust/README.md), [values and tables](../../../doc/hlua/rust/values-and-tables.md), [callbacks](../../../doc/hlua/rust/callbacks.md), [exports](../../../doc/hlua/rust/exports.md), [coroutines and threads](../../../doc/hlua/rust/coroutines-and-threads.md), [embedding guide](../../../doc/hlua.md).
