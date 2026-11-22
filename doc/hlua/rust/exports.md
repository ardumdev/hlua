# Rust: exports and `scripts`

Scripts share code through their `exports` table. A script fills its own `exports`; another script reads it as `scripts.<name>.<export>`, and the host calls an export with `script.call::<T>("name", args)`. `scripts` is a read-only global in every script, and `scripts.<name>` is a read-only view of that script's exports. This page shows the rules with complete programs. Every example was compiled and run, and the output shown is what it printed. Error texts from a script carry a `name:line:` prefix, as in Lua.

**See also:** [README.md](README.md) (World and Script), [callbacks.md](callbacks.md) (the resolver), [../c/exports-and-resolver.md](../c/exports-and-resolver.md) (the full rules), [../README.md](../README.md) (index).

## What crosses between scripts

Values are copied between scripts, because each script has its own Lua state:

- nil, booleans, numbers and strings are copied.
- A table is deep-copied with no metatable.
- A function becomes a proxy. Calling it runs the original in its owner. A proxy whose owner was unloaded fails with `hlua: called function's script was unloaded`.
- Coroutines and userdata cannot cross: `hlua: cannot pass a thread value`.

The resolver, which loads `scripts.<name>` on first use, is covered in [callbacks](callbacks.md#the-resolver-worldset_resolver). The examples below load every script by hand with `World::load`, `Script::call` and `Script::unload`.

## Examples

### 1. One script reads another script's exports

`lib` exports `x`. `main` calls it through `scripts.lib`, and the host calls `main`'s export.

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

### Example: events (subscribe through exports)

A script can offer an event by exporting `subscribe` and `unsubscribe`. A subscriber passes one of its own functions. The function arrives as a proxy, so the publisher calls it and it runs in the subscriber. No new API is needed.

```lua
-- shop (publisher)
local handlers = {}
function exports.subscribe(fn) handlers[#handlers + 1] = fn end
function exports.unsubscribe(fn)
  for i, h in ipairs(handlers) do if h == fn then table.remove(handlers, i) return end end
end
function exports.count() return #handlers end
function exports.buy(playerId, itemId)
  for i = #handlers, 1, -1 do
    local ok, err = pcall(handlers[i], playerId, itemId)
    if not ok and tostring(err):find("script was unloaded", 1, true) then table.remove(handlers, i) end
  end
end

-- quests (subscriber)
function exports.onItemBought(playerId, itemId) last = playerId .. " bought " .. itemId end
function exports.last() return last end
function exports.stop() scripts.shop.unsubscribe(exports.onItemBought) end
scripts.shop.subscribe(exports.onItemBought)
```

`bad` is a second subscriber whose handler always errors. The host publishes with `shop.buy`, then unsubscribes `quests` and unloads `bad`:

```rust
use hlua::{Policy, World};

const SHOP: &str = r#"
local handlers = {}
function exports.subscribe(fn) handlers[#handlers + 1] = fn end
function exports.unsubscribe(fn)
  for i, h in ipairs(handlers) do if h == fn then table.remove(handlers, i) return end end
end
function exports.count() return #handlers end
function exports.buy(playerId, itemId)
  for i = #handlers, 1, -1 do
    local ok, err = pcall(handlers[i], playerId, itemId)
    if not ok and tostring(err):find("script was unloaded", 1, true) then table.remove(handlers, i) end
  end
end
"#;

const QUESTS: &str = r#"
function exports.onItemBought(playerId, itemId) last = playerId .. " bought " .. itemId end
function exports.last() return last end
function exports.stop() scripts.shop.unsubscribe(exports.onItemBought) end
scripts.shop.subscribe(exports.onItemBought)
"#;

const BAD: &str = r#"
function exports.onItemBought() error("boom") end
scripts.shop.subscribe(exports.onItemBought)
"#;

fn main() -> hlua::Result<()> {
    let world = World::new();
    let shop = world.load("shop", SHOP, Policy::safe())?;
    let quests = world.load("quests", QUESTS, Policy::safe())?;
    let bad = world.load("bad", BAD, Policy::safe())?;

    shop.call::<()>("buy", ("ann", "sword"))?; // bad runs first and fails; quests still runs
    println!("quests saw: {}", quests.call::<String>("last", ())?);
    println!("subscribers: {}", shop.call::<i64>("count", ())?);

    quests.call::<()>("stop", ())?; // quests unsubscribes its own function
    println!("subscribers: {}", shop.call::<i64>("count", ())?);

    bad.unload()?; // its handler is dropped on the next buy
    shop.call::<()>("buy", ("bob", "axe"))?;
    println!("subscribers: {}", shop.call::<i64>("count", ())?);
    Ok(())
}
```

Output:

```text
quests saw: ann bought sword
subscribers: 2
subscribers: 1
subscribers: 0
```

What to rely on:

- **Identity.** The same function always gives the same proxy, so `unsubscribe(exports.onItemBought)` matches what `subscribe` stored.
- **Copied arguments.** Strings, numbers and booleans are copied into the subscriber; tables are deep copies, so a handler cannot change the publisher's data.
- **The subscriber pays.** A handler runs in the subscriber's state, so its memory and step budget are the subscriber's. A looping handler fails in its own script and the publisher goes on. It sets its own globals; the publisher cannot see them (`last` above exists only in `quests`).
- **pcall isolation.** A handler that errors does not stop the other handlers or the `buy` call. It stays subscribed.
- **Unloaded subscribers.** Calling a proxy whose script was unloaded fails with `script was unloaded`; the publisher above drops it on that error.
- **Depth limit.** Handlers that publish again nest through cross-script calls, which share one call-depth budget (`hlua: call depth exceeded`).
