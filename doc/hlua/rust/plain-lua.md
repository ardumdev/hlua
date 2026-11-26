# Plain Lua in Rust

This page shows hlua as a plain Lua wrapper with no sandbox limits. `Policy::trusted()` opens every library unmodified, and `Policy::safe()` opens the safe libraries. Both presets have all limits set to 0 (unlimited). Each script still runs in its own Lua state and shares only exports with other scripts; see [What still differs](#what-still-differs-from-stock-lua).

**See also:** [README.md](README.md) (getting started), [../c/sandboxing.md](../c/sandboxing.md) (policy in depth), [exports.md](exports.md), [../README.md](../README.md) (index).

## Full Lua, no limits

`Policy::trusted()` sets `libs` to every library, unmodified, with `memory`, `steps_per_frame` and `steps_per_call` at 0.

**Test:** `doc_example_rust_plain_lua_full_lua`
```rust
use hlua::{Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    let tool = world.load(
        "tool",
        "function exports.has_debug() return debug ~= nil end",
        Policy::trusted(),
    )?;

    let has_debug: bool = tool.call("has_debug", ())?;
    println!("trusted has debug: {has_debug}");
    Ok(())
}
```

Output:

```text
trusted has debug: true
```

Trusted libraries can reach the file system and run processes (`io.open`, `os.execute`). Use `Policy::trusted()` only for code you trust.

## Safe libraries, no limits

`Policy::safe()` opens the safe libraries with no limits. `debug`, `io` and `package` are never opened in this mode.

**Test:** `doc_example_rust_plain_lua_safe_libs`
```rust
use hlua::{Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    let safe = world.load(
        "tool",
        "function exports.has_debug() return debug ~= nil end",
        Policy::safe(),
    )?;
    let has_debug: bool = safe.call("has_debug", ())?;
    println!("safe has debug: {has_debug}");
    Ok(())
}
```

Output:

```text
safe has debug: false
```

## Calling Lua functions

`Script::call` takes the export name and a tuple of arguments, and converts the result to the type you ask for. Use `call::<T>` or a typed `let`.

**Test:** `doc_example_rust_plain_lua_call`
```rust
use hlua::{Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    let tool = world.load(
        "tool",
        "function exports.double_it(x) return x * 2 end",
        Policy::safe(),
    )?;
    let doubled: i64 = tool.call("double_it", (5,))?;
    println!("doubled: {doubled}");
    Ok(())
}
```

Output:

```text
doubled: 10
```

## What still differs from stock Lua

- Each script has its own Lua state. Globals are not shared between scripts.
- Scripts share only `exports` and `scripts.<name>`. Values are copied, and functions become proxies.
- Errors come back as `hlua::Error`. Use `Error::message()` to read the text.
