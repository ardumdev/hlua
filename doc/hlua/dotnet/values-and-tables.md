# hlua for C#: values and tables

This page covers how .NET values become Lua values and back, which .NET types `Call<T>`, `Get<T>` and the collection targets accept, and how `LuaTable` and `LuaFunction` work, including who owns them. Every example was run against the native library, and the output shown is what it printed.

**See also:** [C# overview](README.md) · [callbacks](callbacks.md) · [C interface](../c/api-reference.md) · [embedding guide](../../hlua.md)

Every example on this page assumes these usings. Each one makes its own world, so you can run any of them alone.

```csharp
using System;
using System.Collections.Generic;
using Hlua;
```

## Arguments: host to Lua

Arguments are converted when you call `LuaScript.Call` or `LuaFunction.Call`. Keys and values you set on a `LuaTable` are converted the same way.

| .NET value | Lua value |
|---|---|
| `null` | nil |
| `bool` | boolean |
| `sbyte`, `byte`, `short`, `ushort`, `int`, `uint`, `long` | integer |
| `ulong` | integer, up to `long.MaxValue`; above that, `OverflowException` |
| `float`, `double` | number |
| `string` | string, UTF-8, may contain NUL |
| `byte[]` | string of raw bytes; the bytes are not checked as UTF-8 |
| `LuaTable`, `LuaFunction`, `LuaCoroutine` | the same table, function or coroutine; a disposed one throws `ObjectDisposedException`, and one from another `LuaWorld` throws `LuaException` (`hlua: value belongs to another world`) |
| `IDictionary`, or any `IEnumerable<KeyValuePair<K, V>>` (for example `Dictionary<K, V>`) | table with those keys and values |
| any other `IEnumerable` (arrays, `List<T>`, `HashSet<T>`) | table with keys 1 to n |

Any other type throws `ArgumentException`, for example `hlua: cannot pass System.DateTime to Lua`. That includes `char` and `decimal`. Collections nested deeper than 100 levels also throw `ArgumentException`, which stops a list that contains itself.

- A `string` is an `IEnumerable`, but it is matched as a string first.
- Tables made from collections are temporary. They are released when the call returns.

### Plain values

This script returns its arguments unchanged, so you can see which .NET type each Lua value comes back as.

**Test:** `doc_example_csharp_values_and_tables_plain_values`

```csharp
using System;
using Hlua;

using var w = new LuaWorld();
var script = w.Load("args", "exports.echo = function(...) return ... end", LuaPolicy.Safe);

object?[] r = script.Call("echo", 42, 1.5f, "hello", new byte[] { 0, 255 }, null);

foreach (object? value in r)
    Console.WriteLine(value?.GetType().Name ?? "null");
```

Output:

```text
Int64
Double
String
Byte[]
null
```

The `byte[]` went in as a Lua string of raw bytes. It is not valid UTF-8, so it comes back as `byte[]` again.

### Lists and dictionaries

A list becomes a table with keys 1 to n. A dictionary becomes a table with its keys. A string is never treated as a list.

**Test:** `doc_example_csharp_values_and_tables_lists_and_dictionaries`

```csharp
using System;
using System.Collections.Generic;
using Hlua;

using var w = new LuaWorld();
var script = w.Load("args",
    "exports.kind = function(v) return type(v) end " +
    "exports.total = function(t) local n = 0 for _, v in pairs(t) do n = n + v end return n end",
    LuaPolicy.Safe);

Console.WriteLine(script.Call<string>("kind", new List<int> { 7 }));
Console.WriteLine(script.Call<string>("kind", "text"));

var prices = new Dictionary<string, int> { ["sword"] = 10, ["potion"] = 3 };
Console.WriteLine(script.Call<long>("total", prices));
Console.WriteLine(script.Call<long>("total", new[] { 4, 5, 6 }));
```

Output:

```text
table
string
13
15
```

### Arguments that are rejected

A `ulong` above `long.MaxValue` and a type with no Lua equivalent both fail before the script runs.

**Test:** `doc_example_csharp_values_and_tables_rejected_arguments`

```csharp
using System;
using Hlua;

using var w = new LuaWorld();
var script = w.Load("args", "exports.echo = function(...) return ... end", LuaPolicy.Safe);

Console.WriteLine(script.Call("echo", (ulong)long.MaxValue)[0]);

try { script.Call("echo", ulong.MaxValue); }
catch (OverflowException) { Console.WriteLine("OverflowException"); }

try { script.Call("echo", DateTime.Now); }
catch (ArgumentException e) { Console.WriteLine(e.Message); }
```

Output:

```text
9223372036854775807
OverflowException
hlua: cannot pass System.DateTime to Lua
```

## Results: Lua to host

| Lua value | .NET value |
|---|---|
| nil | `null` |
| boolean | `bool` |
| integer | `long` |
| number (float) | `double` |
| string, valid UTF-8 | `string`; NUL bytes are kept |
| string, not valid UTF-8 | `byte[]` |
| table | new `LuaTable`; you must dispose it |
| function | new `LuaFunction`; you must dispose it |
| coroutine | new `LuaCoroutine`; you must dispose it |

`Call` returns at most 16 results. Extra results are dropped. A coroutine result is a new `LuaCoroutine` that you must dispose (see [coroutines-and-threads.md](coroutines-and-threads.md)).

### Integers and floats

Lua keeps integers and floats apart, and so does the result. Here `2^53` and `10 / 2` are floats, and `10 // 3` is an integer.

**Test:** `doc_example_csharp_values_and_tables_integers_and_floats`

```csharp
using System;
using Hlua;

using var w = new LuaWorld();
var script = w.Load("results",
    "exports.mixed = function() return 'a\\0b', 2^53, 10 // 3, 10 / 2 end",
    LuaPolicy.Safe);

object?[] r = script.Call("mixed");

Console.WriteLine($"string, length {((string)r[0]!).Length}");
Console.WriteLine($"{r[1]!.GetType().Name} {r[1]:F0}");
Console.WriteLine($"{r[2]!.GetType().Name} {r[2]}");
Console.WriteLine($"{r[3]!.GetType().Name} {r[3]}");
```

Output:

```text
string, length 3
Double 9007199254740992
Int64 3
Double 5
```

## Typed targets: `Call<T>` and `Get<T>`

`Call<T>` converts the first result to `T`. It returns `default(T)` when the call has no results, and it disposes the other results. `Get<T>` converts the value of one key the same way.

| Target `T` | Accepts | Errors |
|---|---|---|
| `sbyte` to `ulong`, `float`, `double` | integer, or a number with an integral value (`5.0` gives 5) | `InvalidCastException` for `2.5` or a string; `OverflowException` when out of range |
| `bool` | boolean | `InvalidCastException` |
| `string` | string | `InvalidCastException` for `byte[]` (not valid UTF-8) and for numbers |
| `byte[]` | string, as its UTF-8 bytes | `InvalidCastException` for other types |
| `object` | any value, as in the results table | none |
| `T?` | nil gives `null` | as for `T` |
| `T[]`, `List<T>`, `IList<T>`, `IReadOnlyList<T>`, `IEnumerable<T>` | table, read as keys 1 to `Length` | `InvalidCastException` at a hole |
| `Dictionary<K, V>`, `IDictionary<K, V>`, `IReadOnlyDictionary<K, V>` | table, all pairs | `InvalidCastException` for a key or value of the wrong type |
| `LuaTable`, `LuaFunction` | the same | `InvalidCastException` otherwise |

Other targets, such as `decimal` or `HashSet<T>`, throw `InvalidCastException`. A nil result for a non-nullable value type throws `InvalidCastException` too (`expected Int32, got nil`). That is why `Call<int>` of a function that returns nothing gives 0, but a function that returns nil throws.

**Limits.** One call into the world may convert at most 1,000,000 elements and 64 MiB of string data. Past that, `Call<T>` and `Get<T>` throw `InvalidCastException` (`hlua: value too large to convert`). Plain `Call` results are not counted. Each call into the world starts a new count. Enumerating a `LuaTable` (`foreach`) shares one count for the whole walk, so aliased big strings cannot slip past the cap; each indexer read or `Get<T>` starts a fresh count. A typed callback gets a separate count per calling script, so one script exhausting its count does not break another script's callback.

### Numbers, strings and booleans

A number converts to the target type you ask for. An integral float such as `5.0` counts as an integer.

**Test:** `doc_example_csharp_values_and_tables_numbers_strings_booleans`

```csharp
using System;
using Hlua;

using var w = new LuaWorld();
var script = w.Load("typed", "exports.echo = function(v) return v end", LuaPolicy.Safe);

int score = script.Call<int>("echo", 5);
double ratio = script.Call<double>("echo", 5);
bool alive = script.Call<bool>("echo", true);
string name = script.Call<string>("echo", "player");

Console.WriteLine($"{score} {ratio} {alive} {name}");
```

Output:

```text
5 5 True player
```

### Numbers and strings that do not fit

Each of these results does not fit the target type, so the call throws instead of rounding or cutting the value.

**Test:** `doc_example_csharp_values_and_tables_do_not_fit`

```csharp
using System;
using Hlua;

using var w = new LuaWorld();
var script = w.Load("typed",
    "exports.half = function() return 2.5 end " +
    "exports.big = function() return 300 end " +
    "exports.echo = function(v) return v end",
    LuaPolicy.Safe);

// 2.5 is not an integer.
try { script.Call<int>("half"); }
catch (InvalidCastException) { Console.WriteLine("half: InvalidCastException"); }

// 300 does not fit in a byte.
try { script.Call<byte>("big"); }
catch (OverflowException) { Console.WriteLine("big: OverflowException"); }

// The bytes are not valid UTF-8, so they are not a string.
try { script.Call<string>("echo", new byte[] { 255 }); }
catch (InvalidCastException) { Console.WriteLine("bytes: InvalidCastException"); }
```

Output:

```text
half: InvalidCastException
big: OverflowException
bytes: InvalidCastException
```

### Nil and nullable targets

A call with no results gives `default(T)`. A nil result needs a nullable target.

**Test:** `doc_example_csharp_values_and_tables_nil_and_nullable`

```csharp
using System;
using Hlua;

using var w = new LuaWorld();
var script = w.Load("typed",
    "exports.none = function() end " +
    "exports.nothing = function() return nil end",
    LuaPolicy.Safe);

Console.WriteLine(script.Call<int>("none"));
Console.WriteLine(script.Call<int?>("none") is null);
Console.WriteLine(script.Call<int?>("nothing") is null);

try { script.Call<int>("nothing"); }
catch (InvalidCastException e) { Console.WriteLine(e.Message); }
```

Output:

```text
0
True
True
hlua: expected Int32, got nil
```

### Tables as lists and dictionaries

A table can be read as a list, an array or a dictionary in one call. You own the result and there is nothing to dispose.

**Test:** `doc_example_csharp_values_and_tables_tables_as_lists`

```csharp
using System;
using System.Collections.Generic;
using Hlua;

using var w = new LuaWorld();
var script = w.Load("typed",
    "exports.names = function() return {'ann', 'bob'} end " +
    "exports.scores = function() return {ann = 1, bob = 2} end " +
    "exports.levels = function() return {1, 2, 3} end",
    LuaPolicy.Safe);

List<string> names = script.Call<List<string>>("names");
Dictionary<string, int> scores = script.Call<Dictionary<string, int>>("scores");
int[] levels = script.Call<int[]>("levels");

Console.WriteLine(string.Join(",", names));
Console.WriteLine(scores["bob"]);
Console.WriteLine(levels.Length);
```

Output:

```text
ann,bob
2
3
```

### Tables that do not convert

A list target stops at a hole, and an unsupported target type is rejected even when the table would fit.

**Test:** `doc_example_csharp_values_and_tables_tables_do_not_convert`

```csharp
using System;
using System.Collections.Generic;
using Hlua;

using var w = new LuaWorld();
var script = w.Load("typed",
    "exports.holes = function() local t = {} for i = 1, 10 do t[i] = i end t[5] = nil return t end " +
    "exports.nums = function() return {1, 2, 3} end",
    LuaPolicy.Safe);

// The table has no value at index 5.
try { script.Call<List<int>>("holes"); }
catch (InvalidCastException) { Console.WriteLine("holes: InvalidCastException"); }

// HashSet<T> is not a supported target.
try { script.Call<HashSet<int>>("nums"); }
catch (InvalidCastException) { Console.WriteLine("set: InvalidCastException"); }
```

Output:

```text
holes: InvalidCastException
set: InvalidCastException
```

### Size limits

A typed call refuses a table of more than 1,000,000 elements and a string of more than 64 MiB. A plain `Call` is not capped, so you can still get such a string as an `object`.

**Test:** `doc_example_csharp_values_and_tables_size_limits`

```csharp
using System;
using System.Collections.Generic;
using Hlua;

using var w = new LuaWorld();
var script = w.Load("limits",
    "exports.bigTable = function() local t = {} for i = 1, 1000001 do t[i] = i end return t end " +
    "exports.hugeString = function() return string.rep('x', 70 << 20) end",
    LuaPolicy.Safe);

try { script.Call<List<int>>("bigTable"); }
catch (InvalidCastException) { Console.WriteLine("table: InvalidCastException"); }

try { script.Call<string>("hugeString"); }
catch (InvalidCastException) { Console.WriteLine("string: InvalidCastException"); }

string huge = (string)script.Call("hugeString")[0]!;
Console.WriteLine(huge.Length);
```

Output:

```text
table: InvalidCastException
string: InvalidCastException
73400320
```

## LuaTable

`public sealed class LuaTable : IDisposable, IEnumerable<KeyValuePair<object, object?>>`

A Lua table held by the host. You get one from `LuaWorld.CreateTable()`, from a `Call` result, or from a conversion. It holds a reference in the world until you dispose it.

### Dispose()

Releases the reference. A second `Dispose` does nothing. Any other use after `Dispose` throws `ObjectDisposedException`.

### this[object key]

Raw get and set. The metatable's `__index` and `__newindex` are not used. A missing key reads as `null`. Setting `null` removes the key. A float key with an integer value is the same key as the integer: `2.0` is `2`. A `null` or NaN key throws `LuaException`.

Set and read a few keys on a table you create yourself. Integers you store come back as `long`.

**Test:** `doc_example_csharp_values_and_tables_table_set_get`

```csharp
using System;
using Hlua;

using var w = new LuaWorld();
using var player = w.CreateTable();

player["name"] = "Ayla";
player["hp"] = 10;

Console.WriteLine(player["hp"]!.GetType().Name);
Console.WriteLine(player["missing"] is null);
```

Output:

```text
Int64
True
```

Setting `null` removes a key, and `2.0` is the same key as `2`.

**Test:** `doc_example_csharp_values_and_tables_table_null_and_float_keys`

```csharp
using System;
using Hlua;

using var w = new LuaWorld();
using var slots = w.CreateTable();

slots[1L] = "sword";
slots[2L] = "shield";
slots[2.0] = "bow";
Console.WriteLine(slots[2L]);

slots[1L] = null;
Console.WriteLine(slots[1L] is null);
```

Output:

```text
bow
True
```

### `Get<T>(object key)`

Reads `this[key]` and converts it as in the typed-targets table. A missing key gives `null` for a reference type or `T?`. For a non-nullable value type it throws `InvalidCastException`.

**Test:** `doc_example_csharp_values_and_tables_table_get_generic`

```csharp
using System;
using Hlua;

using var w = new LuaWorld();
using var player = w.CreateTable();
player["hp"] = 10;

long hp = player.Get<long>("hp");
int? mana = player.Get<int?>("mana");
Console.WriteLine($"hp={hp} mana is null: {mana is null}");

try { player.Get<int>("mana"); }
catch (InvalidCastException e) { Console.WriteLine(e.Message); }
```

Output:

```text
hp=10 mana is null: True
hlua: expected Int32, got nil
```

### Length

The raw length. It is a border, not a count: with holes it can return any border. A table with a nil at 5 inside 10 elements still has `Length` 10 here.

**Test:** `doc_example_csharp_values_and_tables_table_length`

```csharp
using System;
using Hlua;

using var w = new LuaWorld();
var script = w.Load("tables",
    "exports.holes = function() local t = {} for i = 1, 10 do t[i] = i end t[5] = nil return t end",
    LuaPolicy.Safe);

using var holes = script.Call<LuaTable>("holes");

Console.WriteLine(holes.Length);
```

Output:

```text
10
```

### GetEnumerator (foreach)

Visits every pair. The order is not defined. Each key or value that is a table, function or coroutine is a new object you own. Dispose it, even inside the loop. Here the values are plain numbers, so there is nothing to dispose; the two `Dispose` lines show the pattern for the general case.

**Test:** `doc_example_csharp_values_and_tables_table_foreach`

```csharp
using System;
using Hlua;

using var w = new LuaWorld();
var script = w.Load("tables",
    "exports.inventory = function() return {apples = 3, pears = 5} end",
    LuaPolicy.Safe);

using var inventory = script.Call<LuaTable>("inventory");
long total = 0;

foreach (var item in inventory)
{
    total += (long)item.Value!;

    // A table, function or coroutine key or value is yours to dispose.
    (item.Key as IDisposable)?.Dispose();
    (item.Value as IDisposable)?.Dispose();
}

Console.WriteLine(total);
```

Output:

```text
8
```

### Raw access and metatables

Indexing a `LuaTable` from C# skips the metatable, so a key that only `__index` would supply reads as `null`.

**Test:** `doc_example_csharp_values_and_tables_table_raw_metatables`

```csharp
using System;
using Hlua;

using var w = new LuaWorld();
var script = w.Load("tables",
    "exports.makeDefaults = function() return setmetatable({}, {__index = function() return 'fallback' end}) end",
    LuaPolicy.Safe);

using var table = script.Call<LuaTable>("makeDefaults");

Console.WriteLine(table["x"] is null);
```

Output:

```text
True
```

## LuaFunction

`public sealed class LuaFunction : IDisposable`

A Lua function held by the host. It holds a reference in the world until you dispose it. `Dispose` and the errors work as for `LuaTable`.

### Call(params object?[] args)

Calls the function with the converted arguments and returns up to 16 results as `object?[]`. A Lua error throws `LuaException` with the Lua message. Calling after `Dispose` throws `ObjectDisposedException`.

### `Call<T>(params object?[] args)`

Calls the function and converts the first result to `T`, as above. It disposes the other results.

Get a function out of a script, call it both ways, and dispose it.

**Test:** `doc_example_csharp_values_and_tables_function_call`

```csharp
using System;
using Hlua;

using var w = new LuaWorld();
var script = w.Load("funcs",
    "exports.adder = function() return function(a, b) return a + b end end",
    LuaPolicy.Safe);

using var add = script.Call<LuaFunction>("adder");

long three = add.Call<long>(1, 2);
object?[] r = add.Call(2, 3);

Console.WriteLine(three);
Console.WriteLine(r[0]);
```

Output:

```text
3
5
```

## Ownership and lifetime

- A `LuaTable` or `LuaFunction` you get from Lua is yours. Dispose it when you are done.
- Passing one as an argument does not hand it over. It is still yours afterwards, and a disposed one is rejected.
- A table, function or coroutine you forget to dispose is a leak until its finalizer runs. The finalizer only queues the reference. The world releases queued references at its next call into native code or at `Tick()`. That is a safety net, not a plan. The finalizer never calls native code.
- A world and its tables belong to one thread. Using a table on another thread, `Dispose` included, throws `InvalidOperationException`. See [coroutines-and-threads.md](coroutines-and-threads.md#threads).
- After `LuaWorld.Dispose()`, using one of its tables throws `ObjectDisposedException`. Calling `Dispose` on the table is still safe.

### Dispose twice, then use

A second `Dispose` is harmless. Any other use of a disposed table throws.

**Test:** `doc_example_csharp_values_and_tables_dispose_twice`

```csharp
using System;
using Hlua;

using var w = new LuaWorld();
var table = w.CreateTable();

table.Dispose();
table.Dispose();

try { Console.WriteLine(table["hp"]); }
catch (ObjectDisposedException) { Console.WriteLine("ObjectDisposedException"); }
```

Output:

```text
ObjectDisposedException
```

### Passing a table as an argument

The call borrows the table. You still own it afterwards, and you dispose it once.

**Test:** `doc_example_csharp_values_and_tables_table_as_argument`

```csharp
using System;
using Hlua;

using var w = new LuaWorld();
var script = w.Load("own",
    "exports.count = function(t) local n = 0 for _ in pairs(t) do n = n + 1 end return n end",
    LuaPolicy.Safe);

var bag = w.CreateTable();
bag["apple"] = 1;
bag["pear"] = 2;

Console.WriteLine(script.Call<long>("count", bag));
bag.Dispose();

try { script.Call("count", bag); }
catch (ObjectDisposedException) { Console.WriteLine("ObjectDisposedException"); }
```

Output:

```text
2
ObjectDisposedException
```

## Worked example

This program converts both ways, reads a table, keeps a function value, and disposes everything it owns. It has its own world.

**Test:** `doc_example_csharp_values_and_tables_worked_example`

```csharp
using System;
using System.Collections.Generic;
using Hlua;

using var world = new LuaWorld();
var shop = world.Load("shop", @"
    exports.total = function(prices)
        local sum = 0
        for _, price in ipairs(prices) do sum = sum + price end
        return sum
    end
    exports.stock = function() return {apples = 3, pears = 5} end
    exports.makeCounter = function()
        local n = 0
        return function() n = n + 1 return n end
    end", LuaPolicy.Safe);

// Host to Lua: a list becomes a table with keys 1 to n.
long total = shop.Call<long>("total", new List<int> { 2, 3, 4 });
Console.WriteLine($"total: {total}");

// Lua to host: read a table as a dictionary.
Dictionary<string, int> stock = shop.Call<Dictionary<string, int>>("stock");
Console.WriteLine($"apples: {stock["apples"]}");

// Lua to host: read the same table as a LuaTable. You own it, so dispose it.
using (var stockTable = shop.Call<LuaTable>("stock"))
{
    Console.WriteLine($"pears: {stockTable["pears"]}");
}

// A function value: keep it, call it twice, dispose it.
using (var counter = shop.Call<LuaFunction>("makeCounter"))
{
    Console.WriteLine($"counter: {counter.Call<long>()}");
    Console.WriteLine($"counter: {counter.Call<long>()}");
}
```

Output:

```text
total: 9
apples: 3
pears: 5
counter: 1
counter: 2
```
