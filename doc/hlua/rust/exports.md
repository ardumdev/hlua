# Rust: exports and `scripts`

Scripts share code through their `exports` table. A script fills its own `exports`; another script reads it as `scripts.<name>.<export>`, and the host calls an export with `script.call::<T>("name", args)`. `scripts` is a read-only global in every script, and `scripts.<name>` is a read-only view of that script's exports. This page shows the rules with complete programs. Every example was compiled and run, and the output shown is what it printed. Error texts from a script carry a `name:line:` prefix, as in Lua.

**See also:** [README.md](README.md) (World and Script), [callbacks.md](callbacks.md) (the resolver), [../c/exports-and-resolver.md](../c/exports-and-resolver.md) (the full rules), [../README.md](../README.md) (index).

## What crosses between scripts

Values are copied between scripts, because each script has its own Lua state:

- nil, booleans, numbers and strings are copied.
- A table is deep-copied with no metatable.
- A function becomes a proxy. Calling it runs the original in its owner. A proxy whose owner was unloaded fails with `hlua: called function's script was unloaded`.
- A coroutine becomes a proxy that `coroutine.resume`, `status` and `close` accept; it runs in its owner. Userdata cannot cross. A coroutine the host receives (a call result, a callback argument, a table key or value) is a `Coroutine`; see [coroutines-and-threads.md](coroutines-and-threads.md). If script A's coroutine calls `scripts.B.f()` and `f` yields, A's coroutine suspends, and resuming it resumes `f`.
- A value copied between scripts or into the host counts against memory: while it is copied, the destination may grow by at most twice the source script's `memory` limit, otherwise the copy fails with `not enough memory`. `World::set_host_memory_limit` caps the host side ([README.md](README.md#world)).

The resolver, which loads `scripts.<name>` on first use, is covered in [callbacks](callbacks.md#the-resolver-worldset_resolver). The examples below load every script by hand with `World::load`, `Script::call` and `Script::unload`.

## Examples

### 1. One script reads another script's exports

`lib` exports `x`. `main` calls it through `scripts.lib`, and the host calls `main`'s export.

**Test:** `doc_example_rust_exports_read_exports`
```rust
use hlua::{Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    world.load("lib", "function exports.x() return 42 end", Policy::safe())?;
    let main = world.load(
        "main",
        "function exports.double() return scripts.lib.x() * 2 end",
        Policy::safe(),
    )?;

    println!("double: {}", main.call::<i64>("double", ())?);
    Ok(())
}
```

Output:

```text
double: 84
```

### 2. Exports are read-only

A script cannot write to another script's exports. Reading your own name gives your own `exports` table.

**Test:** `doc_example_rust_exports_read_only`
```rust
use hlua::{Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    world.load("lib", "exports.x = 1", Policy::safe())?;
    let player = world.load(
        "player",
        r#"
        function exports.write()
            local ok, err = pcall(function() scripts.lib.x = 2 end)
            return err
        end
        function exports.own() return tostring(scripts.player == exports) end
        "#,
        Policy::safe(),
    )?;

    println!("write: {}", player.call::<String>("write", ())?);
    println!("own: {}", player.call::<String>("own", ())?);
    Ok(())
}
```

Output:

```text
write: player:3: exports of 'lib' are read-only
own: true
```

### 3. A missing script

With no resolver installed, a name that is not loaded fails with `hlua: no script named '<name>'`. The script catches it with `pcall`.

**Test:** `doc_example_rust_exports_missing_script`
```rust
use hlua::{Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    let player = world.load(
        "player",
        r#"
        function exports.try()
            local ok, err = pcall(function() return scripts.boss.hp end)
            return err
        end
        "#,
        Policy::safe(),
    )?;

    println!("try: {}", player.call::<String>("try", ())?);
    Ok(())
}
```

Output:

```text
try: player:3: hlua: no script named 'boss'
```

### 4. Values that cross

A table arrives as a deep copy with no metatable. A function arrives as a proxy: calling it runs the original in `lib`, so the counter keeps its state there.

**Test:** `doc_example_rust_exports_values_cross`
```rust
use hlua::{Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    world.load(
        "lib",
        r#"
        function exports.stats()
            return setmetatable({ hp = 10 }, { __index = function() return 9 end })
        end
        function exports.counter()
            local n = 0
            return function() n = n + 1; return n end
        end
        "#,
        Policy::safe(),
    )?;
    let main = world.load(
        "main",
        r#"
        function exports.table()
            local t = scripts.lib.stats()
            return "hp=" .. t.hp .. " other=" .. tostring(t.other) .. " meta=" .. tostring(getmetatable(t))
        end
        function exports.function_()
            local c = scripts.lib.counter()
            c()
            return "counter: " .. c()
        end
        "#,
        Policy::safe(),
    )?;

    println!("{}", main.call::<String>("table", ())?);
    println!("{}", main.call::<String>("function_", ())?);
    Ok(())
}
```

Output:

```text
hp=10 other=nil meta=nil
counter: 2
```

### 5. Unload and reload

A view taken before the unload fails until a script of that name is loaded again. The same view then reads the new exports.

**Test:** `doc_example_rust_exports_unload_reload`
```rust
use hlua::{Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    let lib = world.load("lib", "function exports.level() return 1 end", Policy::safe())?;
    let main = world.load(
        "main",
        r#"
        local view = scripts.lib
        function exports.level() return "level " .. view.level() end
        "#,
        Policy::safe(),
    )?;
    println!("{}", main.call::<String>("level", ())?);

    lib.unload()?;
    if let Err(e) = main.call::<String>("level", ()) {
        println!("after unload: {}", e.message());
    }

    world.load("lib", "function exports.level() return 2 end", Policy::safe())?;
    println!("{}", main.call::<String>("level", ())?);
    Ok(())
}
```

Output:

```text
level 1
after unload: main:3: hlua: no script named 'lib'
level 2
```

### Example: events between scripts

Scripts with `Libs::EVENTS` (part of `Libs::SAFE`) can fire events at each other with the built-in globals, with no exports and no host callbacks. Subscribers use `subscribe(event, handler)`; a handler is `function(e, source)`, may change the event with `event_set(key, value)` (only fields the firer lists as writable; here `price`) and cancels it with `return false`. The details are in [callbacks, events](callbacks.md#events-subscribers-can-change-or-cancel).

```lua
-- shop.lua
exports.buy = function(player, item, price)
  local ok, e, failed = fire("bought", { player = player, item = item, price = price }, { "price" })
  return (ok and "price " .. e.price or "cancelled") .. ", failed " .. failed
end

-- bad.lua
subscribe("bought", function() error("boom") end)

-- discount.lua
subscribe("bought", function(e)
  if e.item == "sword" then e.price = event_set("price", e.price // 2) end
end)

-- guard.lua
subscribe("bought", function(e)
  if e.player == "mallory" then return false end
end)

-- quests.lua
local last
local function on_bought(e) last = e.player .. " bought " .. e.item end
subscribe("bought", on_bought)
exports.last = function() return last end
exports.stop = function() return unsubscribe("bought", on_bought) end
```

Handlers run in load order: `bad`, `discount` (halves the price of a sword), `guard` (cancels `mallory`'s purchases), `quests`. The host buys, then unsubscribes `quests` and unloads `bad`:

**Test:** `doc_example_rust_exports_events`
```rust
use hlua::{Policy, Script, World};

const SHOP: &str = r#"
exports.buy = function(player, item, price)
  local ok, e, failed = fire("bought", { player = player, item = item, price = price }, { "price" })
  return (ok and "price " .. e.price or "cancelled") .. ", failed " .. failed
end
"#;

const BAD: &str = r#"
subscribe("bought", function() error("boom") end)
"#;

const DISCOUNT: &str = r#"
subscribe("bought", function(e)
  if e.item == "sword" then e.price = event_set("price", e.price // 2) end
end)
"#;

const GUARD: &str = r#"
subscribe("bought", function(e)
  if e.player == "mallory" then return false end
end)
"#;

const QUESTS: &str = r#"
local last
local function on_bought(e) last = e.player .. " bought " .. e.item end
subscribe("bought", on_bought)
exports.last = function() return last end
exports.stop = function() return unsubscribe("bought", on_bought) end
"#;

fn buy(shop: &Script, player: &str, item: &str, price: i64) -> hlua::Result<()> {
    println!("{player} buys {item}: {}", shop.call::<String>("buy", (player, item, price))?);
    Ok(())
}

fn main() -> hlua::Result<()> {
    let world = World::new();
    let shop = world.load("shop", SHOP, Policy::safe())?;
    let bad = world.load("bad", BAD, Policy::safe())?;
    world.load("discount", DISCOUNT, Policy::safe())?;
    world.load("guard", GUARD, Policy::safe())?;
    let quests = world.load("quests", QUESTS, Policy::safe())?;

    buy(&shop, "ann", "sword", 10)?; // bad fails, discount halves the price
    buy(&shop, "mallory", "axe", 8)?; // guard cancels: quests never runs
    println!("quests saw: {}", quests.call::<String>("last", ())?);

    println!("quests stops: {}", quests.call::<bool>("stop", ())?);
    buy(&shop, "bob", "axe", 8)?; // quests no longer receives the event
    println!("quests saw: {}", quests.call::<String>("last", ())?);

    bad.unload()?; // an unloaded script's handlers are gone
    buy(&shop, "carol", "axe", 8)?;
    Ok(())
}
```

Output:

```text
ann buys sword: price 5, failed 1
mallory buys axe: cancelled, failed 1
quests saw: ann bought sword
quests stops: true
bob buys axe: price 8, failed 1
quests saw: ann bought sword
carol buys axe: price 8, failed 0
```

What to rely on:

- **Copied fields.** The fields table is copied into each handler: strings, numbers and booleans by value, tables as deep copies, so assigning to `e` in a handler never reaches the firer. Changes go through `event_set`, limited to the fields the firer lists as writable (`price`), with the same Lua type.
- **Modify and cancel.** `event_set` changes the event for later handlers and for the firer (`discount` makes the sword cost 5; `fire` returns the final fields). A handler that returns `false` stops the later handlers (`quests` never sees `mallory`) and `fire` returns `false` as its first result.
- **Isolation.** A handler that errors does not stop the others or the `buy` call; `fire`'s third result counts the failures (`bad`: 1).
- **Who pays.** A handler runs in the subscriber's state, so its memory and step budget are the subscriber's. A looping handler fails in its own script and the firer goes on. The firer pays for copying the fields.
- **Unloading.** An unloaded script's handlers are gone, and `unsubscribe(event, handler)` removes one handler of the script that calls it (`true` if it was subscribed).
- **Source.** `source` is the name of the firing script (`"host"` for `World::fire`). Events nest at most 8 deep (`hlua: events nested too deeply`).

## Restricting exports

Two opt-in bits in `Policy.libs` limit how scripts read each other's exports, and a script-side `trustedonly` table guards single keys. The full rules are in [../c/exports-and-resolver.md](../c/exports-and-resolver.md#restricting-exports); this section shows the Rust side.

**Test:** `doc_example_rust_exports_restricting`
```rust
use hlua::{Libs, Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    world.load(
        "bank",
        r#"
        trustedonly.balance = true
        function exports.balance() return 100 end
        "#,
        Policy::safe(),
    )?;

    // Safe reader: the trusted-only key is refused.
    let mods = world.load("mods", "function exports.balance() return scripts.bank.balance() end", Policy::safe())?;
    if let Err(e) = mods.call::<i64>("balance", ()) {
        println!("mods: {}", e.message());
    }

    // NOIMPORT: this script cannot read other scripts' exports at all.
    let blind = Policy { libs: Libs::SAFE | Libs::NOIMPORT, ..Policy::safe() };
    let blind = world.load("blind", "function exports.balance() return scripts.bank.balance() end", blind)?;
    if let Err(e) = blind.call::<i64>("balance", ()) {
        println!("blind: {}", e.message());
    }
    Ok(())
}
```

Output:

```text
mods: hlua: export 'balance' of 'bank' is for trusted scripts only
blind: blind:1: hlua: script 'blind' may not use other scripts' exports
```

- `Libs::NOEXPORT` (`0x20000`): other scripts cannot read this script's exports. The host's `call` still works.
- `Libs::NOIMPORT` (`0x40000`): this script cannot read `scripts.<other>`. It can still read its own exports and export.
- `trustedonly.<key> = true` hides one top-level export from safe scripts. Trusted scripts and the host are not affected.

Both bits are fixed at load and are not in `Libs::SAFE` or `Libs::ALL`, so existing code behaves as before.
