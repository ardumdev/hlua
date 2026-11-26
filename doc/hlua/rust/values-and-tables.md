# Values, conversions, tables and functions

This page covers the types that cross between Rust and Lua: `Value`, `Bytes`, the four conversion traits, the conversion table, `Table`, `Function`, the collection conversions and the conversion limits. Every example is a complete program that was compiled and run, and the output shown is what it printed.

**See also:** [Rust overview](README.md) · [Callbacks](callbacks.md) · [C API reference](../c/api-reference.md) · [Embedding guide](../../hlua.md)

## Value

```rust
pub enum Value {
    Nil,
    Boolean(bool),
    Integer(i64),
    Number(f64),
    String(String),   // a Lua string that is valid UTF-8
    Bytes(Vec<u8>),   // any other Lua string
    Table(Table),
    Function(Function),
    Coroutine(Coroutine),
}
```

- A Lua integer becomes `Integer`, a Lua float becomes `Number`.
- A Lua string becomes `String` if it is valid UTF-8, otherwise `Bytes`.
- `Value` owns its data. String bytes are copied out of Lua when a value is received.
- A Lua thread becomes `Coroutine` ([coroutines-and-threads.md](coroutines-and-threads.md)).
- `Table`, `Function` and `Coroutine` hold a reference into the script's world. Dropping the last handle releases the reference.
- `Value` is `Debug` but not `Clone`.
- Converting a `Table`, `Function` or `Coroutine` from another world into Lua fails with `hlua: value belongs to another world`.

## Bytes

```rust
pub struct Bytes(pub Vec<u8>);
```

A Lua string as raw bytes, in both directions. It derives `Clone`, `Debug`, `PartialEq` and `Eq`. Use it when a string may hold bytes that are not UTF-8.

## The conversion traits

```rust
pub trait IntoLua {
    fn into_lua(self, world: &World) -> Result<Value>;
}
pub trait FromLua: Sized {
    fn from_lua(value: Value, world: &World) -> Result<Self>;
}
pub trait IntoLuaMulti {
    fn into_lua_multi(self, world: &World) -> Result<Vec<Value>>;
}
pub trait FromLuaMulti: Sized {
    fn from_lua_multi(values: Vec<Value>, world: &World) -> Result<Self>;
}
```

- `IntoLua` and `FromLua` convert one value.
- Every `IntoLua` type is also `IntoLuaMulti` (one value). Every `FromLua` type is also `FromLuaMulti`, which takes the first result, or nil if there is none.
- Tuples of 1 to 8 elements implement the multi traits, and each element must implement the single-value trait. The empty tuple `()` means no values.
- Missing results read as nil. Extra results are ignored.

## Conversion table

"Into Lua" is what a Rust value becomes when it is passed to Lua. "From Lua" is what Lua values are accepted when a result is read. `<kind>` is the Lua type name: `nil`, `boolean`, `number`, `string`, `table` or `function`.

| Rust type | Into Lua | From Lua accepts | Failure message (from Lua) |
|---|---|---|---|
| `bool` | boolean | boolean | `hlua: expected boolean, got <kind>` |
| `i8`, `i16`, `i32`, `i64`, `isize` | integer | integer, or a float with no fraction, then range-checked | `hlua: expected i64, got <kind>`; `hlua: 300 is out of range for i8` |
| `u8`, `u16`, `u32`, `u64`, `usize` | integer; fails if the value is above `i64::MAX` | same as the signed types | as above; `hlua: <n> does not fit a Lua integer` when converting into Lua |
| `f32`, `f64` | float (cast to `f64`) | integer or float (cast) | `hlua: expected f64, got <kind>` |
| `String` | string | string that is valid UTF-8 | `hlua: string is not valid UTF-8` for a non-UTF-8 string; `hlua: expected string, got <kind>` otherwise |
| `&str` | string (copied) | not supported (into only) | not applicable |
| `Bytes` | string (raw bytes) | any string | `hlua: expected string, got <kind>` |
| `Value` | the value itself | any | refuses a table, function or coroutine from another world: `hlua: value belongs to another world` |
| `Option<T>` | `None` becomes nil; `Some(x)` converts `x` | nil becomes `None`; anything else is read as `T` | errors of `T` |
| `Table`, `&Table` | table (same reference) | table | `hlua: expected table, got <kind>` |
| `Function`, `&Function` | function (same reference) | function | `hlua: expected function, got <kind>` |
| `Vec<T>`, `&[T]` (`T: Clone`) | new table with keys `1..n` | table, read by raw length; see [Collections](#collections-and-the-conversion-limits) | `hlua: sequence has a hole at index N` |
| `HashMap<K, V>` | new table with the pairs | any table, read with `pairs` | errors of `K` or `V` |
| tuples `(A, B, …)` up to 8 | several values | several values; missing ones read as nil | errors of each element |

### Numbers

Integers and floats convert both ways. A float with no fraction is accepted as an integer, and an integer is accepted as a float.

**Test:** `doc_example_rust_values_and_tables_numbers`
```rust
use hlua::{Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    let script = world.load("conv.lua", "function exports.echo(...) return ... end", Policy::safe())?;

    // Rust integer in, Lua integer out.
    let score: i64 = script.call("echo", 42)?;

    // A float with no fraction is accepted as an integer.
    let whole: i64 = script.call("echo", 3.0)?;

    // An integer is accepted as a float.
    let health: f64 = script.call("echo", 2)?;

    println!("{score} {whole} {health:?}");
    Ok(())
}
```

Output:

```text
42 3 2.0
```


### Strings and bytes

Use `String` for text. Use `Bytes` when a string may not be UTF-8. Read as `Value`, a string that is not UTF-8 arrives as `Value::Bytes`.

**Test:** `doc_example_rust_values_and_tables_strings_and_bytes`
```rust
use hlua::{Bytes, Policy, Value, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    let script = world.load(
        "conv.lua",
        r#"
        function exports.echo(...) return ... end
        function exports.raw() return string.char(255) end
        "#,
        Policy::safe(),
    )?;

    let name: String = script.call("echo", "héllo")?;
    println!("string: {name}");

    // Bytes carries any string, valid UTF-8 or not.
    let packet: Bytes = script.call("echo", Bytes(vec![0, 255]))?;
    println!("bytes: {:?}", packet.0);

    // Read as Value, a non-UTF-8 string becomes Value::Bytes.
    let value: Value = script.call("raw", ())?;
    println!("is bytes: {}", matches!(value, Value::Bytes(_)));
    Ok(())
}
```

Output:

```text
string: héllo
bytes: [0, 255]
is bytes: true
```


### Option

`Option<T>` maps `None` to nil and nil to `None`.

**Test:** `doc_example_rust_values_and_tables_option`
```rust
use hlua::{Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    let script = world.load("conv.lua", "function exports.echo(...) return ... end", Policy::safe())?;

    // None becomes nil, and nil reads back as None.
    let nothing: Option<i64> = script.call("echo", None::<i64>)?;
    println!("{nothing:?}");

    let something: Option<i64> = script.call("echo", Some(7))?;
    println!("{something:?}");
    Ok(())
}
```

Output:

```text
None
Some(7)
```


### Several results

A tuple reads several results. Missing results read as nil, so use `Option` for results that may be absent.

**Test:** `doc_example_rust_values_and_tables_several_results`
```rust
use hlua::{Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    let script = world.load(
        "conv.lua",
        r#"
        function exports.find() return "sword", true end
        function exports.nothing() end
        "#,
        Policy::safe(),
    )?;

    // Several Lua results read into a tuple.
    let (item, equipped): (String, bool) = script.call("find", ())?;
    println!("{item} {equipped}");

    // Missing results read as nil, so use Option.
    let (a, b): (Option<i64>, Option<String>) = script.call("nothing", ())?;
    println!("{a:?} {b:?}");
    Ok(())
}
```

Output:

```text
sword true
None None
```


### Conversion failures

Each failure is an `Err` with the message from the table. The first four fail while reading the result. The last one fails while converting the argument into Lua.

**Test:** `doc_example_rust_values_and_tables_conversion_failures`
```rust
use hlua::{Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    let script = world.load(
        "conv.lua",
        r#"
        function exports.echo(...) return ... end
        function exports.bad() return string.char(255) end
        "#,
        Policy::safe(),
    )?;

    let e = script.call::<i8>("echo", 300).unwrap_err();
    println!("{}", e.message());

    let e = script.call::<i64>("echo", 2.5).unwrap_err();
    println!("{}", e.message());

    let e = script.call::<i64>("echo", "x").unwrap_err();
    println!("{}", e.message());

    let e = script.call::<String>("bad", ()).unwrap_err();
    println!("{}", e.message());

    // This one fails on the way into Lua.
    let e = script.call::<u64>("echo", u64::MAX).unwrap_err();
    println!("{}", e.message());
    Ok(())
}
```

Output:

```text
hlua: 300 is out of range for i8
hlua: expected i64, got number
hlua: expected i64, got string
hlua: string is not valid UTF-8
hlua: 18446744073709551615 does not fit a Lua integer
```


## Table

```rust
impl World {
    pub fn create_table(&self) -> Result<Table>;
}
impl Table {
    pub fn get<K: IntoLua, V: FromLua>(&self, key: K) -> Result<V>;
    pub fn set<K: IntoLua, V: IntoLua>(&self, key: K, value: V) -> Result<()>;
    pub fn len(&self) -> Result<u64>;
    pub fn pairs<K: FromLua, V: FromLua>(&self) -> impl Iterator<Item = Result<(K, V)>>;
}
```

- `create_table` makes a new empty table in the world.
- `get` reads a key with a raw read, so `__index` is not used. A missing key reads as nil, so read it as `Option<V>`. A value of the wrong type is an `Err`.
- `set` writes a key with a raw write, so `__newindex` is not used. Setting nil removes the key.
- `len` is the raw length, so `__len` is not used.
- `pairs` iterates over all keys. The order is the one Lua's `next` gives, so do not rely on it. The iterator keeps its own handle to the table and its own copy of the last key, so the loop body can call scripts. A key or value that fails to convert gives an `Err` item, and the iteration goes on. An error from the C layer ends the iteration with one `Err` item and then `None`.
- `Table` is not `Clone` and not `Send`. Passing `&Table` to Lua shares the same reference.

### Create, read and write

Make a table, fill it, read it back and pass it to a script:

**Test:** `doc_example_rust_values_and_tables_table_create`
```rust
use hlua::{Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();

    let inventory = world.create_table()?;
    inventory.set(1, "sword")?;
    inventory.set("gold", 50)?;

    let first: String = inventory.get(1)?;
    let gold: i64 = inventory.get("gold")?;
    println!("{first} {gold}");

    // A missing key reads as nil, so ask for an Option.
    let shield: Option<String> = inventory.get("shield")?;
    println!("shield: {shield:?}");

    // A value of the wrong type is an Err.
    println!("wrong type: {}", inventory.get::<_, i64>(1).is_err());

    // Setting nil removes the key.
    inventory.set("gold", None::<i64>)?;
    println!("gold after: {:?}", inventory.get::<_, Option<i64>>("gold")?);
    println!("len: {}", inventory.len()?);

    // The table can also go to a script.
    let script = world.load("shop.lua", "function exports.count(t) return #t end", Policy::safe())?;
    println!("script sees {} item", script.call::<i64>("count", &inventory)?);
    Ok(())
}
```

Output:

```text
sword 50
shield: None
wrong type: true
gold after: None
len: 1
script sees 1 item
```


### Raw access

`get` and `len` ignore metatables. This table answers 99 for every key inside Lua, but the host sees the raw table:

**Test:** `doc_example_rust_values_and_tables_table_raw`
```rust
use hlua::{Policy, Table, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    let script = world.load(
        "meta.lua",
        r#"
        function exports.stats()
            return setmetatable({}, {
                __index = function() return 99 end,
                __len = function() return 100 end,
            })
        end
        "#,
        Policy::safe(),
    )?;

    let stats: Table = script.call("stats", ())?;

    // Inside Lua, stats.strength would be 99. get is raw, so it is nil here.
    let strength: Option<i64> = stats.get("strength")?;
    println!("strength: {strength:?}");
    println!("len: {}", stats.len()?);
    Ok(())
}
```

Output:

```text
strength: None
len: 0
```


### Iterate with pairs

A value that cannot convert gives one `Err` item, and the other pairs still arrive:

**Test:** `doc_example_rust_values_and_tables_table_pairs`
```rust
use hlua::{Policy, Table, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    let script = world.load(
        "loot.lua",
        r#"function exports.loot() return {gold = 5, gems = 2, note = "rare"} end"#,
        Policy::safe(),
    )?;
    let loot: Table = script.call("loot", ())?;

    let (mut total, mut skipped) = (0, 0);
    for item in loot.pairs::<String, i64>() {
        match item {
            Ok((_name, count)) => total += count,
            // "note" is a string, so it does not convert to i64.
            Err(e) => {
                skipped += 1;
                println!("skipped: {}", e.message());
            }
        }
    }
    println!("total={total} skipped={skipped}");
    Ok(())
}
```

Output:

```text
skipped: hlua: expected i64, got string
total=7 skipped=1
```


## Function

```rust
impl Function {
    pub fn call<R: FromLuaMulti>(&self, args: impl IntoLuaMulti) -> Result<R>;
}
```

- `call` converts `args` to Lua values, calls the function, and converts the results to `R`.
- An error raised in Lua comes back as `Err`. Its message contains the Lua error text.
- A conversion failure on the arguments or results comes back as `Err` too.

A script can hand a function to the host, which calls it later:

**Test:** `doc_example_rust_values_and_tables_function`
```rust
use hlua::{Function, Policy, Value, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    let script = world.load(
        "hooks.lua",
        r#"function exports.make_hook() return function(n) return n * 2 end end"#,
        Policy::safe(),
    )?;

    let hook: Function = script.call("make_hook", ())?;
    let doubled: i64 = hook.call(21)?;
    println!("doubled: {doubled}");

    // Function is also a Value variant.
    let again: Value = script.call("make_hook", ())?;
    println!("is function: {}", matches!(again, Value::Function(_)));
    Ok(())
}
```

Output:

```text
doubled: 42
is function: true
```


## Collections and the conversion limits

- `Vec<T>` and `&[T]` become a new table with keys `1..n`. `&[T]` only converts into Lua.
- `Vec<T>` from Lua reads the raw length. A nil inside `1..len` is refused with `hlua: sequence has a hole at index N`, even when `T` is `Option`.
- `HashMap<K, V>` converts both ways. From Lua it reads every pair.
- Each element that a `Vec` or `HashMap` reads from Lua counts against a budget, and so do the bytes of its strings. The budget is 1,000,000 elements and 64 MiB of string bytes per outermost host call. The budget is reset each time the host enters the world. Table conversions done inside callbacks triggered by that call share it, except that each calling script gets its own count in a callback. `Table::pairs` shares one budget for the whole iteration, and each `Table::get` starts a fresh one.
- Going over the budget gives `hlua: value too large to convert`.
- Up to 16 results come back from one call. Results beyond that are dropped by hlua (from `src/value.rs`; not tested).

### Vec and slices

**Test:** `doc_example_rust_values_and_tables_vec_slices`
```rust
use hlua::{Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    let script = world.load(
        "bag.lua",
        r#"
        function exports.sum(t) local n = 0 for _, v in ipairs(t) do n = n + v end return n end
        function exports.scores() return {10, 20, 30} end
        "#,
        Policy::safe(),
    )?;

    // A Vec goes in as a table with keys 1..n.
    println!("sum of vec: {}", script.call::<i64>("sum", vec![1i64, 2, 3])?);

    // A slice also converts into Lua.
    let extra = [4i64, 5];
    println!("sum of slice: {}", script.call::<i64>("sum", &extra[..])?);

    let scores: Vec<i64> = script.call("scores", ())?;
    println!("scores: {scores:?}");
    Ok(())
}
```

Output:

```text
sum of vec: 6
sum of slice: 9
scores: [10, 20, 30]
```


### HashMap

**Test:** `doc_example_rust_values_and_tables_hashmap`
```rust
use std::collections::HashMap;
use hlua::{Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    let script = world.load(
        "stats.lua",
        "function exports.stats() return {attack = 7, defense = 3} end",
        Policy::safe(),
    )?;

    let stats: HashMap<String, i64> = script.call("stats", ())?;

    println!("attack: {}", stats["attack"]);
    println!("defense: {}", stats["defense"]);
    Ok(())
}
```

Output:

```text
attack: 7
defense: 3
```


### A hole in a sequence

**Test:** `doc_example_rust_values_and_tables_sequence_hole`
```rust
use hlua::{Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    let script = world.load(
        "slots.lua",
        r#"
        function exports.slots()
            local t = {}
            for i = 1, 10 do t[i] = "item" end
            t[5] = nil
            return t
        end
        "#,
        Policy::safe(),
    )?;

    // The raw length is 10 and index 5 is nil, so even Option<String> is refused.
    let e = script.call::<Vec<Option<String>>>("slots", ()).unwrap_err();
    println!("{}", e.message());
    Ok(())
}
```

Output:

```text
hlua: sequence has a hole at index 5
```


### The element limit

**Test:** `doc_example_rust_values_and_tables_element_limit`
```rust
use hlua::{Policy, World};

fn main() -> hlua::Result<()> {
    let world = World::new();
    let script = world.load(
        "big.lua",
        "function exports.big() local t = {} for i = 1, 1000001 do t[i] = i end return t end",
        Policy::safe(),
    )?;

    // One element more than the budget of 1,000,000.
    let e = script.call::<Vec<i64>>("big", ()).unwrap_err();
    println!("{}", e.message());
    Ok(())
}
```

Output:

```text
hlua: value too large to convert
```


## Worked example: a struct as a Lua table

Implement `IntoLua` and `FromLua` for your own type to pass it to scripts and read it back. This example maps `Vec2` to a table with `x` and `y` fields and round-trips it through a script.

**Test:** `doc_example_rust_values_and_tables_struct_as_table`
```rust
use hlua::{FromLua, IntoLua, Policy, Table, Value, World};

struct Vec2 {
    x: f64,
    y: f64,
}

impl IntoLua for Vec2 {
    fn into_lua(self, world: &World) -> hlua::Result<Value> {
        let t = world.create_table()?;
        t.set("x", self.x)?;
        t.set("y", self.y)?;
        Ok(Value::Table(t))
    }
}

impl FromLua for Vec2 {
    fn from_lua(value: Value, world: &World) -> hlua::Result<Self> {
        let t = Table::from_lua(value, world)?;
        Ok(Vec2 { x: t.get("x")?, y: t.get("y")? })
    }
}

fn main() -> hlua::Result<()> {
    let world = World::new();
    let script = world.load(
        "vec2.lua",
        r#"
        function exports.scale(v, k) return {x = v.x * k, y = v.y * k} end
        function exports.len2(v) return v.x * v.x + v.y * v.y end
        "#,
        Policy::safe(),
    )?;

    let moved: Vec2 = script.call("scale", (Vec2 { x: 1.0, y: 2.0 }, 3.0))?;
    println!("scaled: ({}, {})", moved.x, moved.y);

    let len2: f64 = script.call("len2", Vec2 { x: 3.0, y: 4.0 })?;
    println!("length squared: {len2}");
    Ok(())
}
```

Output:

```text
scaled: (3, 6)
length squared: 25
```

