# Plain Lua in C#

This page shows hlua as a plain Lua wrapper with no sandbox limits. `LuaPolicy.Trusted` opens every library unmodified, and `LuaPolicy.Safe` opens the safe libraries. Both have all limits set to 0 (unlimited). Each script still runs in its own Lua state and shares only exports with other scripts; see [What still differs](#what-still-differs-from-stock-lua).

**See also:** [README.md](README.md) (getting started), [../c/sandboxing.md](../c/sandboxing.md) (policy in depth), [exports.md](exports.md), [../README.md](../README.md) (index).

## Full Lua, no limits

`LuaPolicy.Trusted` sets `Libs` to `LuaLibs.All`, with `Memory`, `StepsPerFrame` and `StepsPerCall` at 0.

**Test:** `doc_example_csharp_plain_lua_full_lua`

```csharp
using System;
using Hlua;

using var world = new LuaWorld();
var tool = world.Load("tool", "exports.has_debug = function() return debug ~= nil and 1 or 0 end", LuaPolicy.Trusted);

Console.WriteLine(tool.Call<int>("has_debug"));
```

Output:

```text
1
```

Trusted libraries can reach the file system and run processes (`io.open`, `os.execute`). Use `LuaPolicy.Trusted` only for code you trust.

## Safe libraries, no limits

`LuaPolicy.Safe` opens the safe libraries with no limits. `Debug`, `Io` and `Package` are never opened in this mode.

**Test:** `doc_example_csharp_plain_lua_safe_libs`

```csharp
using System;
using Hlua;

using var world = new LuaWorld();
var safe = world.Load("safe", "exports.has_io = function() return io == nil and 1 or 0 end", LuaPolicy.Safe);

Console.WriteLine(safe.Call<int>("has_io"));
```

Output:

```text
1
```

## Calling Lua functions

`LuaScript.Call<T>` calls an export with the arguments you pass and converts the result to `T`. Use `Call` with no type when the export returns nothing.

**Test:** `doc_example_csharp_plain_lua_call`

```csharp
using System;
using Hlua;

using var world = new LuaWorld();
var tool = world.Load("tool", "exports.double_it = function(x) return x * 2 end", LuaPolicy.Trusted);

int doubled = tool.Call<int>("double_it", 5);

Console.WriteLine(doubled);
```

Output:

```text
10
```

## What still differs from stock Lua

- Each script has its own Lua state. Globals are not shared between scripts.
- Scripts share only `exports` and `scripts.<name>`. Values are copied, and functions become proxies.
- A script error is thrown as `LuaException`, with the text in `Message`.
