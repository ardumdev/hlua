# hlua for C#: exports and `scripts`

Scripts share code through their `exports` table. A script fills its own `exports`; another script reads it as `scripts.<name>.<export>`, and the host calls an export with `script.Call<T>("name")`. `scripts` is a read-only global in every script, and `scripts.<name>` is a read-only view of that script's exports. This page shows the rules with complete programs. Every example was compiled and run, and the output shown is what it printed. Error texts from a script carry a `name:line:` prefix, as in Lua; the line counts from the first line of the Lua string, so a string that starts with a newline puts line 1 on the blank line.

**See also:** [README.md](README.md) (LuaWorld and LuaScript), [callbacks.md](callbacks.md) (the resolver), [../c/exports-and-resolver.md](../c/exports-and-resolver.md) (the full rules), [../README.md](../README.md) (index).

## What crosses between scripts

Values are copied between scripts, because each script has its own Lua state:

- nil, booleans, numbers and strings are copied.
- A table is deep-copied with no metatable.
- A function becomes a proxy. Calling it runs the original in its owner. A proxy whose owner was unloaded fails with `hlua: called function's script was unloaded`.
- Coroutines and userdata cannot cross: `hlua: cannot pass a thread value`.

The resolver, which loads `scripts.<name>` on first use, is covered in [callbacks](callbacks.md#resolver). The examples below load every script by hand with `LuaWorld.Load`, `LuaScript.Call` and `LuaScript.Unload`.

## Examples

### 1. One script reads another script's exports

`lib` exports `x`. `main` calls it through `scripts.lib`, and the host calls `main`'s export.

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

```csharp
using System;
using Hlua;

const string ShopCode = @"
local handlers = {}
function exports.subscribe(fn) handlers[#handlers + 1] = fn end
function exports.unsubscribe(fn)
  for i, h in ipairs(handlers) do if h == fn then table.remove(handlers, i) return end end
end
function exports.count() return #handlers end
function exports.buy(playerId, itemId)
  for i = #handlers, 1, -1 do
    local ok, err = pcall(handlers[i], playerId, itemId)
    if not ok and tostring(err):find(""script was unloaded"", 1, true) then table.remove(handlers, i) end
  end
end
";

const string QuestsCode = @"
function exports.onItemBought(playerId, itemId) last = playerId .. "" bought "" .. itemId end
function exports.last() return last end
function exports.stop() scripts.shop.unsubscribe(exports.onItemBought) end
scripts.shop.subscribe(exports.onItemBought)
";

const string BadCode = @"
function exports.onItemBought() error(""boom"") end
scripts.shop.subscribe(exports.onItemBought)
";

using var world = new LuaWorld();
var shop = world.Load("shop", ShopCode, LuaPolicy.Safe);
var quests = world.Load("quests", QuestsCode, LuaPolicy.Safe);
var bad = world.Load("bad", BadCode, LuaPolicy.Safe);

shop.Call("buy", "ann", "sword"); // bad runs first and fails; quests still runs
Console.WriteLine("quests saw: " + quests.Call<string>("last"));
Console.WriteLine("subscribers: " + shop.Call<long>("count"));

quests.Call("stop"); // quests unsubscribes its own function
Console.WriteLine("subscribers: " + shop.Call<long>("count"));

bad.Unload(); // its handler is dropped on the next buy
shop.Call("buy", "bob", "axe");
Console.WriteLine("subscribers: " + shop.Call<long>("count"));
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
