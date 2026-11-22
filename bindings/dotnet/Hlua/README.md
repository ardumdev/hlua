# hlua for .NET

C# wrapper (`netstandard2.1`, namespace `Hlua`) over the C interface `hlua/hlua.h`: sandboxed Lua scripts with memory and step limits. Runs on .NET 8+ and Unity.

## Install

From a release: download `Hlua.X.Y.Z.nupkg` from [GitHub Releases](https://github.com/ardumdev/hlua/releases) into a local folder. The id `Hlua` is not on nuget.org, so first add a `nuget.config` next to your project (commit it). It maps `Hlua` to the local folder only, so a nuget.org package named `Hlua` is never picked:

```xml
<configuration>
  <packageSources>
    <clear/>
    <add key="hlua-local" value="<folder>"/>
    <add key="nuget.org" value="https://api.nuget.org/v3/index.json"/>
  </packageSources>
  <packageSourceMapping>
    <packageSource key="hlua-local"><package pattern="Hlua"/></packageSource>
    <packageSource key="nuget.org"><package pattern="*"/></packageSource>
  </packageSourceMapping>
</configuration>
```

Then install:

```sh
dotnet add package Hlua --version X.Y.Z
```

The package carries the natives for win-x64, linux-x64 and osx; on .NET 8+ the right one is picked automatically.

From source: build the native library (`cmake -S . -B build && cmake --build build --config Release`), then reference `<ProjectReference Include="<path>/bindings/dotnet/Hlua/Hlua.csproj" />` and put `hlua.dll` / `libhlua.so` / `libhlua.dylib` next to your app. Tests: `ctest --test-dir build -C Release -R dotnet`.

## Usage

```csharp
using System;
using Hlua;

using var world = new LuaWorld();
var script = world.Load("m",
    "exports.add = function(a, b) return a + b end\n" +
    "exports.hello = function() return greet() end\n" +
    "exports.boom = function() error('no ammo') end",
    LuaPolicy.Safe);

// Call an export; Call<T> converts the result.
int sum = script.Call<int>("add", 2, 3);
Console.WriteLine($"2 + 3 = {sum}");

// A host callback; the LuaScript first parameter (the caller) is optional.
world.Register("greet", (Func<LuaScript, string>)(caller => "hello from " + caller.Name));
Console.WriteLine(script.Call<string>("hello"));

// A Lua error is thrown as LuaException.
try { script.Call("boom"); }
catch (LuaException e) { Console.WriteLine("error: " + e.Message); }

world.Tick(); // once per frame
```

Output:

```text
2 + 3 = 5
hello from m
error: m:3: no ammo
```

Rules that matter:
- One thread per world; another thread gets `InvalidOperationException`.
- Run Lua on a thread with at least 1 MB of stack (macOS secondary threads default to 512 KB).
- Dispose the `LuaWorld`; it has no finalizer.
- An exception in a callback is rethrown to the host; the script only sees "callback failed". Throw `LuaException("text")` to raise a Lua error with your text.

## More

Full documentation: [doc/hlua/dotnet/](../../../doc/hlua/dotnet/README.md), [values and tables](../../../doc/hlua/dotnet/values-and-tables.md), [callbacks](../../../doc/hlua/dotnet/callbacks.md), [exports](../../../doc/hlua/dotnet/exports.md), [embedding guide](../../../doc/hlua.md).
