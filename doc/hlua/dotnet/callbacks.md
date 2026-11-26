# hlua for C#: callbacks, resolver and exceptions

This page covers how to register .NET delegates as Lua globals, which delegate shapes hlua accepts, how each kind of failure reaches Lua and the host, how to remove a callback, and how the resolver loads scripts on demand. It ends with a complete host API: a trusted `core` script, an untrusted `shop` mod loaded by the resolver, validated host functions and a frame loop. Every example on this page was run against the native library, and the output shown is what it printed.

**See also:** [C# overview](README.md) · [values and tables](values-and-tables.md) · [C callbacks and refs](../c/callbacks-and-refs.md) · [sandboxing](../c/sandboxing.md) · [embedding guide](../../hlua.md)

The examples assume these usings. Each example makes its own world, so you can run any of them alone. Run them on a thread with at least 1 MB of stack, as described in the [C# overview](README.md).

```csharp
using System;
using System.Collections.Generic;
using System.IO;
using Hlua;
```

## Registering a delegate

```csharp
void LuaWorld.Register(string name, Delegate fn)
void LuaScript.Register(string name, Delegate fn)
void LuaWorld.Unregister(string name)
void LuaScript.Unregister(string name)
```

- `LuaWorld.Register` makes `fn` a global in every script, both scripts already loaded and scripts loaded later. `LuaScript.Register` makes it a global of that script only.
- A null `fn` throws `ArgumentNullException`.
- Registering a name again replaces the delegate. The next call uses the new one.
- The world keeps the delegate alive until it is unregistered or the world is disposed.
- `Unregister` removes the global. An unknown name throws `LuaException`. Later calls to the removed global fail with a Lua error. A copy the script saved before the removal also fails: the test suite checks for the text `was unregistered`.

### Register a world-wide function

A function registered on the world is visible to every script. If its first parameter is a `LuaScript`, hlua passes the script that made the call. That parameter is optional.

**Test:** `doc_example_csharp_callbacks_world_wide`

```csharp
using System;
using Hlua;

using var world = new LuaWorld();
var script = world.Load("player_ai", "exports.hello = function() return whoami() end", LuaPolicy.Safe);

world.Register("whoami", (Func<LuaScript, string>)(caller => caller.Name));

Console.WriteLine(script.Call<string>("hello"));
```

Output:

```text
player_ai
```

### Register for one script only

`LuaScript.Register` adds the global to that script alone. Another script in the same world does not see it.

**Test:** `doc_example_csharp_callbacks_per_script`

```csharp
using System;
using Hlua;

using var world = new LuaWorld();
var boss = world.Load("boss", "exports.level = function() return bossLevel() end", LuaPolicy.Safe);
var enemy = world.Load("enemy", "exports.level = function() return bossLevel() end", LuaPolicy.Safe);

boss.Register("bossLevel", (Func<int>)(() => 10));

Console.WriteLine(boss.Call<int>("level"));

try { enemy.Call("level"); }
catch (LuaException e) { Console.WriteLine(e.Message); }
```

Output:

```text
10
enemy:1: attempt to call a nil value (global 'bossLevel')
```

### Unregister

After `Unregister`, the global is gone and a call to it is an ordinary Lua error.

**Test:** `doc_example_csharp_callbacks_unregister`

```csharp
using System;
using Hlua;

using var world = new LuaWorld();
var script = world.Load("m", "exports.hello = function() return whoami() end", LuaPolicy.Safe);

world.Register("whoami", (Func<LuaScript, string>)(caller => caller.Name));
Console.WriteLine(script.Call<string>("hello"));

world.Unregister("whoami");

try { script.Call("hello"); }
catch (LuaException e) { Console.WriteLine(e.Message); }
```

Output:

```text
m
m:1: attempt to call a nil value (global 'whoami')
```

## Delegate shapes

A `LuaScript` first parameter receives the calling script. A final `object?[]` parameter receives all raw arguments. The examples after the table exercise each shape.

| Delegate | Lua call | Result |
| --- | --- | --- |
| `Func<int, int, int>` | `add(2, 3)` | 5. Each argument converts to the parameter type. |
| `Action<string>` | `say('hi')` | No results. A `void` return gives no results. |
| `Func<(int, string)>` | `local a, b = pair()` | Two results. A `ValueTuple` return gives one result per item. |
| `Func<int[]>` | `nums()` | A table. An array return becomes a Lua table. |
| `Func<LuaScript, string>` | `who()` | The calling script's name. |
| `Func<LuaScript, object?[], int>` | `count(1, 'x', nil, true)` | 4. Raw arguments, after the optional caller. |

Rules that apply to every shape:

- A missing argument takes the default value: 0 for value types, null otherwise. `add(9)` gives 9.
- Extra arguments are ignored. `add(1, 2, 3)` gives 3.
- A null return becomes nil.
- At most 16 results are returned. hlua drops the rest (`MaxOut = 16` in `LuaValues.cs`).
- Tables, functions and coroutines the delegate receives, typed or raw, are `LuaTable`, `LuaFunction` and `LuaCoroutine` objects that the delegate must dispose. hlua releases the ones it does not pass on.
- Each call goes through `Delegate.DynamicInvoke`, which is reflection. A callback costs more than a plain C# call.
- A lambda with explicitly typed parameters can be passed without a cast. Otherwise cast it to a delegate type.

A failed argument conversion is a Lua error, not a host exception. The [exceptions section](#exceptions) shows the message: `hlua: expected Int32, got string`.

### Arguments: typed, missing and extra

Each argument converts to the parameter type. A missing one is 0, and an extra one is ignored.

**Test:** `doc_example_csharp_callbacks_arguments`

```csharp
using System;
using Hlua;

using var world = new LuaWorld();
world.Register("add", (Func<int, int, int>)((a, b) => a + b));
var script = world.Load("shapes",
    "exports.full = function() return add(2, 3) end " +
    "exports.missing = function() return add(9) end " +
    "exports.extra = function() return add(1, 2, 3) end",
    LuaPolicy.Safe);

Console.WriteLine(script.Call<int>("full"));
Console.WriteLine(script.Call<int>("missing"));
Console.WriteLine(script.Call<int>("extra"));
```

Output:

```text
5
9
3
```

### Results: nothing, several, or a table

A `void` callback gives the script no result. A tuple gives one result per item. An array becomes a table.

**Test:** `doc_example_csharp_callbacks_results`

```csharp
using System;
using System.Collections.Generic;
using Hlua;

using var world = new LuaWorld();
var chat = new List<string>();
world.Register("say", (Action<string>)chat.Add);
world.Register("pair", (Func<(int, string)>)(() => (7, "seven")));
world.Register("levels", (Func<int[]>)(() => new[] { 1, 2, 3 }));
var script = world.Load("shapes", @"
    exports.talk = function() say('hi') end
    exports.pair = function() return pair() end
    exports.sum = function()
        local total = 0
        for _, v in ipairs(levels()) do total = total + v end
        return total
    end", LuaPolicy.Safe);

script.Call("talk");
Console.WriteLine(chat[0]);

object?[] r = script.Call("pair");
Console.WriteLine($"{r[0]} {r[1]}");

Console.WriteLine(script.Call<int>("sum"));
```

Output:

```text
hi
7 seven
6
```

### The caller and the raw arguments

`LuaScript` as the first parameter gives the caller. `object?[]` as the last parameter gives every argument as it arrived, including `nil`.

**Test:** `doc_example_csharp_callbacks_caller_raw_args`

```csharp
using System;
using Hlua;

using var world = new LuaWorld();
world.Register("who", (Func<LuaScript, string>)(caller => caller.Name));
world.Register("count", (Func<LuaScript, object?[], int>)((caller, args) => args.Length));
var script = world.Load("shapes",
    "exports.who = function() return who() end " +
    "exports.count = function(...) return count(...) end",
    LuaPolicy.Safe);

Console.WriteLine(script.Call<string>("who"));
Console.WriteLine(script.Call<int>("count", 1L, "x", null, true));
```

Output:

```text
shapes
4
```

## Exceptions

A callback can fail in three ways. Each row shows what the script sees and what the host sees.

| Failure in the callback | Script sees | Host sees |
| --- | --- | --- |
| Argument conversion (`InvalidCastException`, `OverflowException`) | A Lua error with the conversion message, for example `hlua: expected Int32, got string` | If the script does not catch it, the host's `Call` throws a `LuaException` with the conversion message. |
| `LuaException` | A Lua error with the same message | If the script does not catch it, the host's `Call` throws a `LuaException` with that message. |
| Any other exception | A Lua error `callback failed`. The original message and type are hidden. | The outermost host call throws `LuaException("callback failed")`, with the original as `InnerException`. |

The third row holds even if the script caught the error with `pcall`. The stored failure is raised when the outermost host call returns: `Call`, `Load`, `Tick` or `Unload`. The next outermost call starts clean, so a stored failure does not leak into later calls.

Calling `LuaWorld.Dispose` from inside a callback throws `InvalidOperationException`. That is an ordinary exception, so if the callback lets it escape, it falls under the third row.

### A bad argument

The script passes a string where the callback wants an `int`. The script can catch the error with `pcall` and read the message.

**Test:** `doc_example_csharp_callbacks_bad_argument`

```csharp
using System;
using Hlua;

using var world = new LuaWorld();
world.Register("add", (Func<int, int, int>)((a, b) => a + b));
var script = world.Load("errs",
    "exports.badArg = function() local ok, err = pcall(add, 'x', 1) return tostring(err) end",
    LuaPolicy.Safe);

Console.WriteLine(script.Call<string>("badArg"));
```

Output:

```text
hlua: expected Int32, got string
```

### A LuaException with your own text

Throw `LuaException` to raise a Lua error with a message you choose. If the script does not catch it, the host gets the same text.

**Test:** `doc_example_csharp_callbacks_lua_exception`

```csharp
using System;
using Hlua;

using var world = new LuaWorld();
world.Register("useItem", (Action)(() => throw new LuaException("useItem: inventory is empty")));
var script = world.Load("errs", @"
    exports.caught = function() local ok, err = pcall(useItem) return tostring(err) end
    exports.direct = function() useItem() end", LuaPolicy.Safe);

Console.WriteLine(script.Call<string>("caught"));

try { script.Call("direct"); }
catch (LuaException e) { Console.WriteLine("host: " + e.Message); }
```

Output:

```text
useItem: inventory is empty
host: useItem: inventory is empty
```

### Any other exception is hidden

An exception that is not a `LuaException` may carry secrets such as file paths. The script only sees `callback failed`. The host gets the original as `InnerException`, even when the script used `pcall`.

**Test:** `doc_example_csharp_callbacks_hidden_exception`

```csharp
using System;
using System.IO;
using Hlua;

using var world = new LuaWorld();
world.Register("loadSave", (Action)(() => throw new IOException("C:/secret/save.dat")));
var script = world.Load("errs",
    "exports.load = function() local ok, err = pcall(loadSave) return tostring(err) end",
    LuaPolicy.Safe);

try { script.Call("load"); }
catch (LuaException e)
{
    Console.WriteLine(e.Message);
    Console.WriteLine(e.InnerException?.GetType().Name);
}
```

Output:

```text
callback failed
IOException
```

## Resolver

```csharp
Func<string, (string Code, LuaPolicy Policy)?>? LuaWorld.Resolver { get; set; }
```

- The resolver is called when a script reads `scripts.<name>` and `<name>` is not loaded yet. It returns the code and the policy to load it with, or null.
- The loaded script is named `<name>` and reached as `scripts.<name>`. The resolver is not called again for a name that is loaded.
- hlua only calls the resolver for names of 1 to 64 characters from `A-Z a-z 0-9 _ . -` and without `..`. For any other name the read fails with `no script named '<name>'`.
- A null result makes the script's read fail with `hlua: could not load script '<name>'`.
- Setting `Resolver = null` stops loading. The same read then fails with `no script named '<name>'`.
- A resolver that throws behaves like the third row above: the script sees `callback failed`, and the host gets a `LuaException` whose `InnerException` is the resolver's exception.

### Load a script on first use

The resolver is called the first time a script reads `scripts.lib`. After that the loaded script is reused.

**Test:** `doc_example_csharp_callbacks_resolver_first_use`

```csharp
using System;
using System.Collections.Generic;
using Hlua;

using var world = new LuaWorld();
var requested = new List<string>();
world.Resolver = name =>
{
    requested.Add(name);
    return name == "lib" ? ("exports.bonus = function() return 42 end", LuaPolicy.Safe) : null;
};
var script = world.Load("main",
    "exports.twice = function() return scripts.lib.bonus() + scripts.lib.bonus() end",
    LuaPolicy.Safe);

Console.WriteLine(script.Call<int>("twice"));
Console.WriteLine("resolver calls: " + requested.Count);
```

Output:

```text
84
resolver calls: 1
```

### A name the resolver does not know

Returning null fails the read in the script. Setting the resolver to null gives a different message. The prefix `main:1:` is the line of the script that made the failing read.

**Test:** `doc_example_csharp_callbacks_resolver_unknown_name`

```csharp
using System;
using Hlua;

using var world = new LuaWorld();
world.Resolver = name => null;
var script = world.Load("main",
    "exports.find = function() local ok, err = pcall(function() return scripts.nope.f() end) return tostring(err) end",
    LuaPolicy.Safe);

Console.WriteLine(script.Call<string>("find"));

world.Resolver = null;
Console.WriteLine(script.Call<string>("find"));
```

Output:

```text
main:1: hlua: could not load script 'nope'
main:1: hlua: no script named 'nope'
```

### A resolver that throws

The script sees `callback failed`. The host gets a `LuaException` with the resolver's exception as `InnerException`.

**Test:** `doc_example_csharp_callbacks_resolver_throws`

```csharp
using System;
using System.IO;
using Hlua;

using var world = new LuaWorld();
world.Resolver = name => throw new IOException("mod folder missing");
var script = world.Load("main", "exports.go = function() return scripts.other.f() end", LuaPolicy.Safe);

try { script.Call("go"); }
catch (LuaException e)
{
    Console.WriteLine(e.Message);
    Console.WriteLine(e.InnerException?.Message);
}
```

Output:

```text
callback failed
mod folder missing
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

**Test:** `doc_example_csharp_callbacks_mods_folder`

```csharp
using System;
using System.IO;
using System.Text.RegularExpressions;
using Hlua;

using var world = new LuaWorld();

// "shop" -> mods/shop/shop.lua, "shop.util" -> mods/shop/util.lua
world.Resolver = name =>
{
    // Names come from untrusted scripts: allow only 1 or 2 plain segments so no path can escape mods/.
    if (!Regex.IsMatch(name, @"^[A-Za-z0-9_]+(\.[A-Za-z0-9_]+)?\z")) return null;
    var parts = name.Split('.');
    var path = $"mods/{parts[0]}/{parts[^1]}.lua";
    return File.Exists(path) ? (File.ReadAllText(path), LuaPolicy.Safe) : null;
};

var game = world.Load("game", @"
    exports.run = function()
      return scripts.shop.label('sword') .. ', weather: ' .. scripts.weather.today()
    end
    exports.bad = function()
      local ok, err = pcall(function() return scripts['../secret'] end)
      return err
    end
    exports.bad2 = function()
      local ok, err = pcall(function() return scripts['shop.a.b'] end)
      return err
    end", LuaPolicy.Safe);

Console.WriteLine("run -> " + game.Call<string>("run"));
Console.WriteLine("bad -> " + game.Call<string>("bad"));
Console.WriteLine("bad2 -> " + game.Call<string>("bad2"));
```

Output:

```text
run -> sword: 10 gold, weather: rain
bad -> game:6: hlua: no script named '../secret'
bad2 -> game:10: hlua: could not load script 'shop.a.b'
```

`game` is the host's own entry script. `../secret` is refused by hlua before the resolver runs. `shop.a.b` has too many segments, so the resolver returns no script.

## Events subscribers can change or cancel

Scripts with `LuaLibs.Events` (part of `LuaLibs.Safe`) have the globals `subscribe(event, handler)`, `unsubscribe(event, handler)`, `event_set(key, value)` and `fire(event, fields, writable)`. The host fires an event with `LuaWorld.Fire(event, table, writable)`: it builds a table with the fields and lists the ones handlers may change. Each handler is called as `handler(e, source)`: `e` is a copy of the fields, `source` is `"host"` for events the host fired or the name of the script that fired it. Handlers run in script load order, then in subscription order. `Fire` returns a `LuaFireResult` with `Cancelled` and `Failed`.

First, the host creates an event and Lua handles it. Nothing is writable and nothing cancels; each script prints what it got.

```lua
-- greeter.lua
subscribe("player_joined", function(e, source)
  print("greeter: welcome " .. e.name .. " (level " .. e.level .. "), source " .. source)
end)

-- logger.lua
subscribe("player_joined", function(e, source)
  print("logger: " .. e.name .. " joined, source " .. source)
end)
```

**Test:** `doc_example_csharp_callbacks_host_event`

```csharp
using System;
using Hlua;

const string Greeter = @"
subscribe('player_joined', function(e, source)
  print('greeter: welcome ' .. e.name .. ' (level ' .. e.level .. '), source ' .. source)
end)
";

const string Logger = @"
subscribe('player_joined', function(e, source)
  print('logger: ' .. e.name .. ' joined, source ' .. source)
end)
";

using var world = new LuaWorld();
world.Load("greeter", Greeter, LuaPolicy.Safe);
world.Load("logger", Logger, LuaPolicy.Safe);

// The event: { name = "ann", level = 3 }
using var e = world.CreateTable();
e["name"] = "ann";
e["level"] = 3;

var fired = world.Fire("player_joined", e);
Console.WriteLine($"cancelled {(fired.Cancelled ? 1 : 0)}, failed {fired.Failed}");
```

Output:

```text
greeter: welcome ann (level 3), source host
logger: ann joined, source host
cancelled 0, failed 0
```

Handlers can also change or cancel the event. Here the host lists `amount` and `bonus` as writable:

```lua
-- shield.lua
subscribe("damage", function(e, source)
  if source ~= "host" then return end  -- ignore events another script faked
  if e.target == "player" then
    e.amount = event_set("amount", e.amount // 2)
  end
end)

-- god.lua
subscribe("damage", function(e)
  if e.target == "king" then return false end
end)

-- prankster.lua
local seen, errs = {}, {}
subscribe("damage", function(e)
  seen[#seen + 1] = e.target
  errs = {
    select(2, pcall(event_set, "target", "nobody")),  -- read-only
    select(2, pcall(event_set, "amount", "lots")),    -- wrong type
    select(2, pcall(event_set, "bonus", 1)),          -- writable, but not in the event
  }
end)
exports.report = function()
  return "saw " .. table.concat(seen, ",") .. "; " .. table.concat(errs, "; ")
end
exports.poke = function()
  return select(2, pcall(event_set, "amount", 1))
end
```

**Test:** `doc_example_csharp_callbacks_events`

```csharp
using System;
using Hlua;

const string Shield = @"
subscribe('damage', function(e, source)
  if source ~= 'host' then return end  -- ignore events another script faked
  if e.target == 'player' then
    e.amount = event_set('amount', e.amount // 2)
  end
end)
";

const string God = @"
subscribe('damage', function(e)
  if e.target == 'king' then return false end
end)
";

const string Prankster = @"
local seen, errs = {}, {}
subscribe('damage', function(e)
  seen[#seen + 1] = e.target
  errs = {
    select(2, pcall(event_set, 'target', 'nobody')),  -- read-only
    select(2, pcall(event_set, 'amount', 'lots')),    -- wrong type
    select(2, pcall(event_set, 'bonus', 1)),          -- writable, but not in the event
  }
end)
exports.report = function()
  return 'saw ' .. table.concat(seen, ',') .. '; ' .. table.concat(errs, '; ')
end
exports.poke = function()
  return select(2, pcall(event_set, 'amount', 1))
end
";

using var world = new LuaWorld();
// Handlers run in load order.
world.Load("shield", Shield, LuaPolicy.Safe);
world.Load("god", God, LuaPolicy.Safe);
var prankster = world.Load("prankster", Prankster, LuaPolicy.Safe);

// No event is being handled yet.
Console.WriteLine("poke: " + prankster.Call<string>("poke"));

void Damage(string target, long amount)
{
    using var e = world.CreateTable();
    e["target"] = target;
    e["amount"] = amount;
    var fired = world.Fire("damage", e, "amount", "bonus");
    Console.WriteLine($"damage on {target}: amount {e.Get<long>("amount")}" + (fired.Cancelled ? " (cancelled)" : ""));
}

Damage("player", 10);
Damage("king", 10);
Damage("orc", 7);

Console.WriteLine("prankster: " + prankster.Call<string>("report"));
```

Output:

```text
poke: hlua: event_set called outside an event
damage on player: amount 5
damage on king: amount 10 (cancelled)
damage on orc: amount 7
prankster: saw player,orc; hlua: event field 'target' is read-only; hlua: event field 'amount' must be a number; hlua: event has no field 'bonus'
```

The rules:

- Each handler gets a copy `e` of the fields, so editing `e` in place never reaches the host; changes go through `event_set`. After `Fire` the table holds the final values.
- `event_set(key, value)` changes the event for later handlers and for the host, and returns the new value. It only works inside a handler: outside one it raises `hlua: event_set called outside an event` (the `poke` line).
- Any field not listed as writable raises `hlua: event field '<key>' is read-only`. A value of another Lua type raises `hlua: event field '<key>' must be a <type>`, and a writable key the event does not have raises `hlua: event has no field '<key>'`. These are normal script errors that `pcall` can catch.
- A handler that returns `false` cancels the event: later handlers do not run (`prankster` never sees the king) and `LuaFireResult.Cancelled` is true.
- A handler that raises an error is isolated: it counts in `LuaFireResult.Failed` and the next handler still runs. Handlers run under their own script's budget.
- A script that fires an event itself is the `source` (`"host"` is not allowed as a script name), so a handler that only trusts the host starts with `if source ~= "host" then return end`. Events nest at most 8 deep (`hlua: events nested too deeply`). For script-to-script events see [exports](exports.md#example-events-between-scripts).

## Complete example: a host API with a sandboxed mod

This example puts the pieces together. The host registers two validated functions, `log` and `spawn`. It sets a resolver that serves a trusted `core` script and an untrusted `shop` mod. The untrusted `game` script is loaded by the host. The host calls the mod once per frame and then calls `Tick`. The code below is one program, shown with a comment for each part.

The mod has no `io` library (`hasIo` is false). A bad argument to `spawn` is a Lua error the script can catch with `pcall`, as `badSpawn` shows. Limits are set in the policy: 4 MB of memory and a step budget per frame and per call.

**Test:** `doc_example_csharp_callbacks_complete_example`

```csharp
using System;
using System.Collections.Generic;
using Hlua;

// Part 1: the host functions. Every value from a script is checked: bad input raises LuaException,
// which the script sees as an error.
var entities = new List<(string Kind, double X, double Y)>();
var logLines = new List<string>();
var kinds = new HashSet<string> { "goblin", "chest", "tree" };

using var w = new LuaWorld();

w.Register("log", (LuaScript caller, object?[] a) =>
{
    if (a.Length != 1 || a[0] is not string msg || msg.Length > 200)
        throw new LuaException("log: one string of at most 200 characters");
    if (logLines.Count >= 1000)
        throw new LuaException("log: buffer full");

    logLines.Add(caller.Name + ": " + msg);
});

w.Register("spawn", (LuaScript caller, object?[] a) =>
{
    if (a.Length != 3 || a[0] is not string kind || !kinds.Contains(kind))
        throw new LuaException("spawn: unknown kind");

    double x = Coord(a[1]), y = Coord(a[2]);
    if (entities.Count >= 50)
        throw new LuaException("spawn: entity limit reached");

    entities.Add((kind, x, y));
    return (long)entities.Count;
});

double Coord(object? v)
{
    // Anything that is not a number becomes NaN, which fails the range test too.
    double d = v switch { long l => l, double f => f, _ => double.NaN };
    return d >= -1000 && d <= 1000
        ? d
        : throw new LuaException("spawn: coordinates must be numbers in [-1000, 1000]");
}

// Part 2: the resolver and the mods. "core" is trusted and only holds prices;
// "shop" is untrusted, so it gets the limited policy.
var untrusted = new LuaPolicy
{
    Libs = LuaLibs.Safe,
    Memory = 4 << 20,
    StepsPerFrame = 2_000_000,
    StepsPerCall = 1_000_000,
};

w.Resolver = name => name switch
{
    "core" => (@"
        local prices = { sword = 10, potion = 3 }
        exports.price = function(item) return prices[item] end", LuaPolicy.Trusted),

    "shop" => (@"
        local frames = 0

        exports.frame = function(n)
          frames = frames + 1
          if n % 30 == 0 then spawn('goblin', n % 10, 5) end
          if n % 60 == 0 then log('frame ' .. n) end
          return frames
        end

        exports.buy = function(item, qty)
          local price = scripts.core.price(item)
          if not price then return false, 'unknown item' end
          log('bought ' .. qty .. ' ' .. item)
          return true, price * qty
        end

        exports.hasIo = function() return io ~= nil end
        exports.badSpawn = function()
          local ok, err = pcall(spawn, 'dragon', 0, 0)
          return tostring(err)
        end

        log('shop ready')", untrusted),

    _ => null,
};

// Part 3: the "game" script forwards each call to the mod; the host runs 120 frames, then asks the mod a few questions.
var game = w.Load("game", @"
    exports.frame = function(n) return scripts.shop.frame(n) end
    exports.buy = function(item, qty) return scripts.shop.buy(item, qty) end
    exports.hasIo = function() return scripts.shop.hasIo() end
    exports.badSpawn = function() return scripts.shop.badSpawn() end", untrusted);

long frames = 0;
for (long n = 1; n <= 120; n++)
{
    // The mod runs once per host frame.
    frames = game.Call<long>("frame", n);
    w.Tick();
}
Console.WriteLine($"frames: {frames}, entities: {entities.Count}");

var sword = game.Call("buy", "sword", 2L);
Console.WriteLine($"buy sword: {sword[0]} {sword[1]}");

var axe = game.Call("buy", "axe", 1L);
Console.WriteLine($"buy axe: {axe[1]}");

Console.WriteLine("io: " + game.Call<bool>("hasIo"));
Console.WriteLine("badSpawn: " + game.Call<string>("badSpawn"));
Console.WriteLine(string.Join(" | ", logLines));
```

Output:

```text
frames: 120, entities: 4
buy sword: True 20
buy axe: unknown item
io: False
badSpawn: spawn: unknown kind
shop: shop ready | shop: frame 60 | shop: frame 120 | shop: bought 2 sword
```
