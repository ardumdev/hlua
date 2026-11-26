# hlua for C#: exports and `scripts`

Scripts share code through their `exports` table. A script fills its own `exports`; another script reads it as `scripts.<name>.<export>`, and the host calls an export with `script.Call<T>("name")`. `scripts` is a read-only global in every script, and `scripts.<name>` is a read-only view of that script's exports. This page shows the rules with complete programs. Every example was compiled and run, and the output shown is what it printed. Error texts from a script carry a `name:line:` prefix, as in Lua; the line counts from the first line of the Lua string, so a string that starts with a newline puts line 1 on the blank line.

**See also:** [README.md](README.md) (LuaWorld and LuaScript), [callbacks.md](callbacks.md) (the resolver), [../c/exports-and-resolver.md](../c/exports-and-resolver.md) (the full rules), [../README.md](../README.md) (index).

## What crosses between scripts

Values are copied between scripts, because each script has its own Lua state:

- nil, booleans, numbers and strings are copied.
- A table is deep-copied with no metatable.
- A function becomes a proxy. Calling it runs the original in its owner. A proxy whose owner was unloaded fails with `hlua: called function's script was unloaded`.
- A coroutine becomes a proxy that `coroutine.resume`, `status` and `close` accept; it runs in its owner. Userdata cannot cross. A coroutine the host receives (a call result, a callback argument, a table key or value) is a `LuaCoroutine` (see [coroutines-and-threads.md](coroutines-and-threads.md)); one from another world is rejected with `hlua: value belongs to another world`.

The resolver, which loads `scripts.<name>` on first use, is covered in [callbacks](callbacks.md#resolver). The examples below load every script by hand with `LuaWorld.Load`, `LuaScript.Call` and `LuaScript.Unload`.

## Examples

### 1. One script reads another script's exports

`lib` exports `x`. `main` calls it through `scripts.lib`, and the host calls `main`'s export.

**Test:** `doc_example_csharp_exports_read_exports`

```csharp
using System;
using Hlua;

using var world = new LuaWorld();
world.Load("lib", "exports.x = function() return 42 end", LuaPolicy.Safe);
var main = world.Load("main",
    "exports.double = function() return scripts.lib.x() * 2 end",
    LuaPolicy.Safe);

Console.WriteLine("double: " + main.Call<long>("double"));
```

Output:

```text
double: 84
```

### 2. Exports are read-only

A script cannot write to another script's exports. Reading your own name gives your own `exports` table.

**Test:** `doc_example_csharp_exports_read_only`

```csharp
using System;
using Hlua;

using var world = new LuaWorld();
world.Load("lib", "exports.x = 1", LuaPolicy.Safe);
var player = world.Load("player", @"
exports.write = function()
  local ok, err = pcall(function() scripts.lib.x = 2 end)
  return err
end
exports.own = function() return tostring(scripts.player == exports) end
", LuaPolicy.Safe);

Console.WriteLine("write: " + player.Call<string>("write"));
Console.WriteLine("own: " + player.Call<string>("own"));
```

Output:

```text
write: player:3: exports of 'lib' are read-only
own: true
```

### 3. A missing script

With no resolver installed, a name that is not loaded fails with `hlua: no script named '<name>'`. The script catches it with `pcall`.

**Test:** `doc_example_csharp_exports_missing_script`

```csharp
using System;
using Hlua;

using var world = new LuaWorld();
var player = world.Load("player", @"
exports.try_ = function()
  local ok, err = pcall(function() return scripts.boss.hp end)
  return err
end
", LuaPolicy.Safe);

Console.WriteLine("try: " + player.Call<string>("try_"));
```

Output:

```text
try: player:3: hlua: no script named 'boss'
```

### 4. Values that cross

A table arrives as a deep copy with no metatable. A function arrives as a proxy: calling it runs the original in `lib`, so the counter keeps its state there.

**Test:** `doc_example_csharp_exports_values_cross`

```csharp
using System;
using Hlua;

using var world = new LuaWorld();
world.Load("lib", @"
exports.stats = function()
  return setmetatable({ hp = 10 }, { __index = function() return 9 end })
end
exports.counter = function()
  local n = 0
  return function() n = n + 1; return n end
end
", LuaPolicy.Safe);
var main = world.Load("main", @"
exports.table = function()
  local t = scripts.lib.stats()
  return 'hp=' .. t.hp .. ' other=' .. tostring(t.other) .. ' meta=' .. tostring(getmetatable(t))
end
exports.func = function()
  local c = scripts.lib.counter()
  c()
  return 'counter: ' .. c()
end
", LuaPolicy.Safe);

Console.WriteLine(main.Call<string>("table"));
Console.WriteLine(main.Call<string>("func"));
```

Output:

```text
hp=10 other=nil meta=nil
counter: 2
```

### 5. Unload and reload

A view taken before the unload fails until a script of that name is loaded again. The same view then reads the new exports.

**Test:** `doc_example_csharp_exports_unload_reload`

```csharp
using System;
using Hlua;

using var world = new LuaWorld();
var lib = world.Load("lib", "exports.level = function() return 1 end", LuaPolicy.Safe);
var main = world.Load("main", @"
local view = scripts.lib
exports.level = function() return 'level ' .. view.level() end
", LuaPolicy.Safe);
Console.WriteLine(main.Call<string>("level"));

lib.Unload();
try { main.Call<string>("level"); }
catch (LuaException e) { Console.WriteLine("after unload: " + e.Message); }

world.Load("lib", "exports.level = function() return 2 end", LuaPolicy.Safe);
Console.WriteLine(main.Call<string>("level"));
```

Output:

```text
level 1
after unload: main:3: hlua: no script named 'lib'
level 2
```

### Example: events between scripts

Scripts with `LuaLibs.Events` (part of `LuaLibs.Safe`) can fire events at each other with the built-in globals, with no exports and no host callbacks. Subscribers use `subscribe(event, handler)`; a handler is `function(e, source)`, may change the event with `event_set(key, value)` (only fields the firer lists as writable; here `price`) and cancels it with `return false`. The details are in [callbacks, events](callbacks.md#events-subscribers-can-change-or-cancel).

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

**Test:** `doc_example_csharp_exports_events`

```csharp
using System;
using Hlua;

const string ShopCode = @"
exports.buy = function(player, item, price)
  local ok, e, failed = fire('bought', { player = player, item = item, price = price }, { 'price' })
  return (ok and 'price ' .. e.price or 'cancelled') .. ', failed ' .. failed
end
";

const string BadCode = @"
subscribe('bought', function() error('boom') end)
";

const string DiscountCode = @"
subscribe('bought', function(e)
  if e.item == 'sword' then e.price = event_set('price', e.price // 2) end
end)
";

const string GuardCode = @"
subscribe('bought', function(e)
  if e.player == 'mallory' then return false end
end)
";

const string QuestsCode = @"
local last
local function on_bought(e) last = e.player .. ' bought ' .. e.item end
subscribe('bought', on_bought)
exports.last = function() return last end
exports.stop = function() return unsubscribe('bought', on_bought) end
";

using var world = new LuaWorld();
var shop = world.Load("shop", ShopCode, LuaPolicy.Safe);
var bad = world.Load("bad", BadCode, LuaPolicy.Safe);
world.Load("discount", DiscountCode, LuaPolicy.Safe);
world.Load("guard", GuardCode, LuaPolicy.Safe);
var quests = world.Load("quests", QuestsCode, LuaPolicy.Safe);

void Buy(string player, string item, long price) =>
    Console.WriteLine($"{player} buys {item}: " + shop.Call<string>("buy", player, item, price));

Buy("ann", "sword", 10); // bad fails, discount halves the price
Buy("mallory", "axe", 8); // guard cancels: quests never runs
Console.WriteLine("quests saw: " + quests.Call<string>("last"));

Console.WriteLine("quests stops: " + quests.Call<bool>("stop"));
Buy("bob", "axe", 8); // quests no longer receives the event
Console.WriteLine("quests saw: " + quests.Call<string>("last"));

bad.Unload(); // an unloaded script's handlers are gone
Buy("carol", "axe", 8);
```

Output:

```text
ann buys sword: price 5, failed 1
mallory buys axe: cancelled, failed 1
quests saw: ann bought sword
quests stops: True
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
- **Source.** `source` is the name of the firing script (`"host"` for `LuaWorld.Fire`). Events nest at most 8 deep (`hlua: events nested too deeply`).

## Restricting exports

Two opt-in flags in `LuaPolicy.Libs` limit how scripts read each other's exports, and a script-side `trustedonly` table guards single keys. The full rules are in [../c/exports-and-resolver.md](../c/exports-and-resolver.md#restricting-exports); this section shows the C# side.

**Test:** `doc_example_csharp_exports_restricting`

```csharp
using System;
using Hlua;

using var world = new LuaWorld();
world.Load("bank", @"
trustedonly.balance = true
exports.balance = function() return 100 end
", LuaPolicy.Safe);

// NoImport: this mod cannot read other scripts' exports at all.
var blind = world.Load("blind", @"
exports.balance = function() return scripts.bank.balance() end
", new LuaPolicy { Libs = LuaLibs.Safe | LuaLibs.NoImport });

try { blind.Call("balance"); }
catch (LuaException e) { Console.WriteLine("blind: " + e.Message); }
```

Output:

```text
blind: blind:2: hlua: script 'blind' may not use other scripts' exports
```

- `LuaLibs.NoExport` (`0x20000`): other scripts cannot read this script's exports. The host's `Call` still works.
- `LuaLibs.NoImport` (`0x40000`): this script cannot read `scripts.<other>`. It can still read its own exports and export.
- `trustedonly.<key> = true` hides one top-level export from safe scripts. Trusted scripts and the host are not affected.

Both flags are fixed at load and are not in `LuaLibs.Safe` or `LuaLibs.All`, so existing code behaves as before.
