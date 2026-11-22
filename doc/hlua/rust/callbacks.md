# Rust: callbacks, resolver, panics and ownership

This page explains how Rust closures become Lua functions. It covers registering them world-wide or per script, what they may return, how errors and panics reach each side, removing and replacing them, the resolver that loads `scripts.<name>`, and the ownership and threading rules. Every example is a complete program that was compiled and run, and the output shown is what it printed.

**See also:** [README.md](README.md) (World and Script), [values-and-tables.md](values-and-tables.md) (the types closures take and return), [../c/callbacks-and-refs.md](../c/callbacks-and-refs.md) (the C side), [../c/exports-and-resolver.md](../c/exports-and-resolver.md) (the C resolver), [../README.md](../README.md) (index).

## Rules at a glance

- A callback is a closure `Fn(&Script, A) -> R`. `A` is the argument tuple and `R` is the result.
- `World::register` makes a global visible to all current and future scripts. `Script::register` makes it visible to one script.
- Registering a name that already exists replaces the callback.
- `Err` results and failed argument conversions become Lua errors. Scripts can catch them with `pcall`.
- A panic is caught before it reaches C. The script sees `callback failed`, and the host gets the panic back when its outermost call returns.
- A `World` is not `Send`. Use it from one thread.

## Registering a callback

`World::register` and `Script::register` have the same signature:

```rust
pub fn register<A: FromLuaMulti, R: CallbackReturn>(&self, name: &str, f: impl Fn(&Script, A) -> R + 'static) -> Result<()>
```

`A` is the argument tuple: `()` for none, `(i64, i64)` for two, and so on. The first argument of `f` is the `&Script` that made the call. One closure can therefore serve many scripts, and `name()` tells it which one. `Err` is returned if `name` contains a NUL byte or hlua rejects the registration. The message is available from `message()`.

If a script passes arguments that `A` cannot take, the call raises a Lua error whose text starts with the conversion message (it contains `expected`). `f` is not run.

### World-wide

A callback registered on the world is a global in every script:

```rust
use hlua::{Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();

    // Every script in this world can call add(a, b).
    world.register("add", |_, (a, b): (i64, i64)| a + b)?;

    let script = world.load("calc.lua", "function exports.run() return add(2, 3) end", Policy::safe())?;
    println!("add(2, 3) = {}", script.call::<i64>("run", ())?);
    Ok(())
}
```

Output:

```text
add(2, 3) = 5
```


### Per script

`Script::register` adds the global to that script alone. Other scripts see `nil`.

```rust
use hlua::{Policy, Script, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    let player = world.load("player.lua", "function exports.run() return who() end", Policy::safe())?;
    let enemy = world.load("enemy.lua", "function exports.run() return who end", Policy::safe())?;

    // Only the player script gets who(). The closure learns which script called it.
    player.register("who", |caller: &Script, ()| caller.name().to_string())?;

    println!("player: {}", player.call::<String>("run", ())?);
    println!("enemy sees: {:?}", enemy.call::<Option<String>>("run", ())?);
    Ok(())
}
```

Output:

```text
player: player.lua
enemy sees: None
```


### Bad arguments

If the arguments do not convert, the script gets a Lua error and the closure does not run:

```rust
use hlua::{Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    world.register("heal", |_, amount: i64| amount * 2)?;

    let script = world.load("bad.lua", "function exports.run() return heal('lots') end", Policy::safe())?;

    // The closure never runs: the argument fails to convert.
    if let Err(e) = script.call::<i64>("run", ()) {
        println!("{}", e.message());
    }
    Ok(())
}
```

Output:

```text
hlua: expected i64, got string
```


## Return values: CallbackReturn

`CallbackReturn` is implemented for every `IntoLuaMulti` type. Examples are `i64`, `String`, `bool`, `Table`, `Vec<T>` (a Lua table) and tuples (several results). It is also implemented for `Result<T, E>` when `E: Display`:

- `Ok(v)` returns `v` as usual.
- `Err(e)` raises a Lua error whose text is `e.to_string()`.

### Returning a table

Build the table with the caller's world:

```rust
use hlua::{Policy, Script, Table, World};

fn main() -> hlua::Result<()> {
    let world = World::new();

    // Return a table built with the caller's world.
    world.register("make_item", |caller: &Script, count: i64| -> hlua::Result<Table> {
        let item = caller.world().create_table()?;
        item.set("count", count)?;
        Ok(item)
    })?;

    let script = world.load("loot.lua", "function exports.run() return make_item(7).count end", Policy::safe())?;
    println!("count: {}", script.call::<i64>("run", ())?);
    Ok(())
}
```

Output:

```text
count: 7
```


### Returning an error

An `Err` is caught by `pcall` in the script. Without `pcall`, the error ends the host's `call` as an `Err`.

```rust
use hlua::{Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();

    // Err(e) raises a Lua error whose text is e.to_string().
    world.register("buy", |_, price: i64| -> Result<i64, String> {
        if price > 100 {
            Err(format!("cannot afford {price}"))
        } else {
            Ok(price)
        }
    })?;

    let script = world.load(
        "shop.lua",
        r#"
        function exports.safe() local ok, err = pcall(buy, 500) return tostring(err) end
        function exports.unsafe() return buy(500) end
        "#,
        Policy::safe(),
    )?;

    // With pcall the script keeps control.
    println!("caught in Lua: {}", script.call::<String>("safe", ())?);

    // Without pcall the error ends the host call.
    if let Err(e) = script.call::<i64>("unsafe", ()) {
        println!("host got: {}", e.message());
    }
    Ok(())
}
```

Output:

```text
caught in Lua: cannot afford 500
host got: cannot afford 500
```


## Panics

- Every step of a callback runs inside `catch_unwind`, so a panic never unwinds into C.
- The script sees the Lua error `callback failed`. `pcall` can catch it and the script keeps running.
- The first panic is kept. When the outermost host call (`call`, `load` or `tick`) returns, the panic is raised again in Rust. A nested host call returns normally; the panic waits for the outer call.
- A panic in a resolver follows the same path.

The script below catches the panic with `pcall`, yet the host call still panics when it returns. (Rust's default panic hook also prints the panic message to stderr, which is not shown here.)

```rust
use hlua::{Policy, World};
use std::panic::{catch_unwind, AssertUnwindSafe};

fn main() -> hlua::Result<()> {
    let world = World::new();
    world.register("boom", |_, ()| -> i64 { panic!("kaboom") })?;

    let script = world.load(
        "trap.lua",
        r#"
        function exports.run()
            local ok, err = pcall(boom)
            return tostring(err)
        end
        "#,
        Policy::safe(),
    )?;

    // The script catches the failure and keeps running, but the host call still panics.
    let outcome = catch_unwind(AssertUnwindSafe(|| script.call::<String>("run", ())));
    println!("host call panicked: {}", outcome.is_err());
    Ok(())
}
```

Output:

```text
host call panicked: true
```


What the script itself saw:

```rust
use hlua::{Policy, World};
use std::panic::{catch_unwind, AssertUnwindSafe};

fn main() -> hlua::Result<()> {
    let world = World::new();
    world.register("boom", |_, ()| -> i64 { panic!("kaboom") })?;

    let script = world.load(
        "trap.lua",
        r#"
        message = nil
        function exports.run() local ok, err = pcall(boom) message = err end
        function exports.message() return message end
        "#,
        Policy::safe(),
    )?;

    let _ = catch_unwind(AssertUnwindSafe(|| script.call::<()>("run", ())));

    // The script saw the Lua error "callback failed".
    println!("script saw: {}", script.call::<String>("message", ())?);
    Ok(())
}
```

Output:

```text
script saw: callback failed
```


## Unregistering and replacing

- `World::unregister(name)` and `Script::unregister(name)` remove the callback. They return `Err` if there is none.
- A script that kept a copy of the function gets the Lua error `hlua: callback '<name>' was unregistered` when it calls the copy. The same happens to copies of a callback that was replaced by a new `register` with the same name.
- A removed or replaced closure is dropped when the outermost host call returns, or at once if no call is running. A closure that owns a resource releases it then.
- A callback may unregister or replace itself while it runs. Its closure is dropped only after the outermost call returns.

```rust
use hlua::{Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    world.register("roll", |_, ()| 4i64)?;

    let script = world.load(
        "dice.lua",
        r#"
        function exports.keep() saved = roll end
        function exports.old() local ok, err = pcall(saved) return tostring(err) end
        function exports.now() return roll() end
        "#,
        Policy::safe(),
    )?;

    // The script keeps a copy of the function, then the host removes it.
    script.call::<()>("keep", ())?;
    world.unregister("roll")?;

    println!("old copy: {}", script.call::<String>("old", ())?);
    println!("global: {}", script.call::<i64>("now", ()).unwrap_err().message());

    // Nothing is left to remove.
    println!("second unregister fails: {}", world.unregister("roll").is_err());
    Ok(())
}
```

Output:

```text
old copy: hlua: callback 'roll' was unregistered
global: dice.lua:4: attempt to call a nil value (global 'roll')
second unregister fails: true
```


## The resolver: World::set_resolver

`World::set_resolver(f)` takes `impl Fn(&str) -> Option<(String, Policy)>`. The first time a script reads `scripts.<name>`, hlua calls `f(name)`:

- `Some((source, policy))`: `source` is loaded as the script `<name>` with `policy`. The loaded script is separate from the caller and has its own policy.
- `None`: the script gets the Lua error `hlua: could not load script '<name>'`.

The resolver decides which names may load. Check the name before you serve anything, as the worked example does. Calling `set_resolver` again replaces the old resolver. A panic in the resolver follows the panic rules above.

This resolver serves one library, `util`, and refuses every other name:

```rust
use hlua::{Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();

    world.set_resolver(|name| match name {
        "util" => Some((
            "function exports.clamp(v) if v > 10 then return 10 end return v end".to_string(),
            Policy::safe(),
        )),
        _ => None,
    });

    let script = world.load(
        "game.lua",
        r#"
        function exports.capped(v) return scripts.util.clamp(v) end
        function exports.missing() return scripts.nope.clamp(1) end
        "#,
        Policy::safe(),
    )?;

    println!("capped: {}", script.call::<i64>("capped", 25)?);

    if let Err(e) = script.call::<i64>("missing", ()) {
        println!("{}", e.message());
    }
    Ok(())
}
```

Output:

```text
capped: 10
game.lua:3: hlua: could not load script 'nope'
```


### Example: load mods from a mods/ folder

Each mod is a folder under `mods/`. Its main script has the same name as the folder, and any other script in the folder is reached as `<mod>.<file>`:

```text
mods/
  shop/
    shop.lua      scripts.shop
    util.lua      scripts["shop.util"]
  weather/
    weather.lua   scripts.weather
```

```lua
-- mods/shop/shop.lua
function exports.label(item)
  return item .. ': ' .. scripts["shop.util"].gold(10)
end

-- mods/shop/util.lua
function exports.gold(n)
  return n .. ' gold'
end

-- mods/weather/weather.lua
function exports.today()
  return 'rain'
end
```

The resolver maps `<mod>` to `mods/<mod>/<mod>.lua` and `<mod>.<file>` to `mods/<mod>/<file>.lua`. It checks the name first and accepts one or two segments made only of `A-Z a-z 0-9 _`; names come from untrusted mod scripts, so this blocks path traversal out of `mods/`. A bad name or a missing file gives no script, and the script sees `could not load script`. Mods load with the safe policy. Run the program from the folder that contains `mods/`.

```rust
use hlua::{Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();

    // "shop" -> mods/shop/shop.lua, "shop.util" -> mods/shop/util.lua
    world.set_resolver(|name| {
        let parts: Vec<&str> = name.split('.').collect();
        // Names come from untrusted scripts: allow only 1 or 2 plain segments so no path can escape mods/.
        let plain = |s: &&str| !s.is_empty() && s.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'_');
        if parts.len() > 2 || !parts.iter().all(plain) {
            return None;
        }
        let file = parts.last().unwrap();
        let source = std::fs::read_to_string(format!("mods/{}/{}.lua", parts[0], file)).ok()?;
        Some((source, Policy::safe()))
    });

    let game = world.load(
        "game",
        r#"
        function exports.run()
          return scripts.shop.label('sword') .. ', weather: ' .. scripts.weather.today()
        end
        function exports.bad()
          local ok, err = pcall(function() return scripts['../secret'] end)
          return err
        end
        function exports.bad2()
          local ok, err = pcall(function() return scripts['shop.a.b'] end)
          return err
        end
        "#,
        Policy::safe(),
    )?;

    println!("run -> {}", game.call::<String>("run", ())?);
    println!("bad -> {}", game.call::<String>("bad", ())?);
    println!("bad2 -> {}", game.call::<String>("bad2", ())?);
    Ok(())
}
```

Output:

```text
run -> sword: 10 gold, weather: rain
bad -> game:6: hlua: no script named '../secret'
bad2 -> game:10: hlua: could not load script 'shop.a.b'
```

`game` is the host's own entry script. `../secret` is refused by hlua before the resolver runs. `shop.a.b` has too many segments, so the resolver returns no script.

## Ownership and reference cycles

- A world owns each callback until it is replaced or unregistered. The callback owns whatever it captured.
- A closure that captures a `Script` or a `World` creates a cycle: world, then closure, then `Script`, then world. The world never drops, and the closure is never freed, unless the callback is unregistered.
- Inside a callback, use the `&Script` argument and `c.world()` rather than capturing a `Script` or `World`.
- To call another script from a callback, keep the `Script` in a slot the closure can empty, and empty it before the world is dropped. This breaks the cycle.
- `Script::unload` on a script whose callback is running is refused with an error that contains `running`. Its callbacks are freed when the outermost call returns.

A callback that calls another script, with the `Script` kept in a slot:

```rust
use hlua::{Policy, Script, World};
use std::cell::RefCell;
use std::rc::Rc;

fn main() -> hlua::Result<()> {
    let world = World::new();
    let helper = world.load("helper.lua", "function exports.twice(x) return x * 2 end", Policy::safe())?;

    // The closure holds the slot, not the Script, so it can be emptied later.
    let slot: Rc<RefCell<Option<Script>>> = Rc::new(RefCell::new(Some(helper)));
    let in_closure = slot.clone();
    world.register("twice", move |_: &Script, x: i64| -> hlua::Result<i64> {
        let guard = in_closure.borrow();
        guard.as_ref().expect("helper is loaded").call("twice", x)
    })?;

    let game = world.load("game.lua", "function exports.run() return twice(21) end", Policy::safe())?;
    println!("twice(21) = {}", game.call::<i64>("run", ())?);

    // Empty the slot before the world is dropped. This breaks the cycle.
    slot.borrow_mut().take();
    Ok(())
}
```

Output:

```text
twice(21) = 42
```


## Threading

`World`, `Script`, `Table` and `Function` all hold an `Rc`, so none of them is `Send`. Create a world, load scripts and make every call from one thread. Callbacks run on the thread that made the call into the script. Do not move a world to another thread.

## Worked example: a safe host API

This program puts the rules together. A world-wide `spawn` checks its inputs and returns an error value for bad ones. The untrusted script calls it with `pcall`, so a bad call cannot crash the host. A resolver serves one named library and refuses every other name. The callback captures only `Rc<RefCell<...>>` host state, not a `Script`, so there is no cycle.

```rust
use hlua::{Policy, Script, World};
use std::cell::RefCell;
use std::collections::HashMap;
use std::rc::Rc;

struct Entity {
    kind: String,
    x: f64,
    y: f64,
}

fn main() -> hlua::Result<()> {
    // Host state shared with the callbacks.
    let entities: Rc<RefCell<Vec<Entity>>> = Rc::new(RefCell::new(Vec::new()));

    // The only library scripts may load.
    let mut sources: HashMap<String, String> = HashMap::new();
    sources.insert(
        "util".to_string(),
        "function exports.clamp(v) if v > 10 then return 10 end return v end".to_string(),
    );

    let world = World::new();

    // spawn(kind, x, y) checks its inputs and returns an error for bad ones.
    let state = entities.clone();
    world.register("spawn", move |_: &Script, (kind, x, y): (String, f64, f64)| -> Result<i64, String> {
        if !matches!(kind.as_str(), "tree" | "rock") {
            return Err(format!("unknown kind '{kind}'"));
        }
        if !(x.is_finite() && y.is_finite() && x.abs() <= 1000.0 && y.abs() <= 1000.0) {
            return Err("position out of range".to_string());
        }
        let mut list = state.borrow_mut();
        list.push(Entity { kind, x, y });
        Ok(list.len() as i64 - 1)
    })?;

    world.set_resolver(move |name| {
        // Plain identifiers only; anything else is refused.
        if !name.chars().all(|c| c.is_ascii_alphanumeric() || c == '_') {
            return None;
        }
        sources.get(name).map(|code| (code.clone(), Policy::safe()))
    });

    // The untrusted script. Errors come back as values, not as host panics.
    let game = world.load(
        "game.lua",
        r#"
        function exports.place(kind, x)
            local ok, result = pcall(spawn, kind, x, 1)
            return ok, tostring(result)
        end
        function exports.capped(v) return scripts.util.clamp(v) end
        function exports.missing() return scripts.nope.x end
        "#,
        Policy::safe(),
    )?;

    let (ok, result): (bool, String) = game.call("place", ("tree", 3.0))?;
    println!("tree: ok={ok} result={result}");

    let (ok, result): (bool, String) = game.call("place", ("dragon", 3.0))?;
    println!("dragon: ok={ok} result={result}");

    let list = entities.borrow();
    println!("entities: {} ({} at {}, {})", list.len(), list[0].kind, list[0].x, list[0].y);

    println!("capped: {}", game.call::<i64>("capped", 25)?);

    let e = game.call::<i64>("missing", ()).unwrap_err();
    println!("missing: {}", e.message());
    Ok(())
}
```

Output:

```text
tree: ok=true result=0
dragon: ok=false result=unknown kind 'dragon'
entities: 1 (tree at 3, 1)
capped: 10
missing: game.lua:7: hlua: could not load script 'nope'
```

