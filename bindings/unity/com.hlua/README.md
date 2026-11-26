# hlua for Unity

The hlua C# API (namespace `Hlua`) packaged for Unity 6 with an assembly definition (`allowUnsafeCode`): sandboxed Lua scripts with memory and step limits.

## Install

From a release: download `com.hlua-X.Y.Z.tgz` from [GitHub Releases](https://github.com/ardumdev/hlua/releases). In Unity choose Window > Package Manager > + > Add package from tarball, or add this to `Packages/manifest.json`:

```json
"com.hlua": "file:<path>/com.hlua-X.Y.Z.tgz"
```

The tarball contains the native libraries for Windows x64, Linux x64 and macOS with the right import settings.

From source: in a repository checkout run `cmake -S . -B build && cmake --build build --config Release --target unity_package` (copies the C# sources and this machine's native library into `Runtime/`), then add `"com.hlua": "file:<path>/bindings/unity/com.hlua"` to `Packages/manifest.json`. Other platforms need their library from the CI `natives-<rid>` artifacts (`natives-win-x64`, `natives-linux-x64`, `natives-osx`).

## Usage

```csharp
using System;
using Hlua;
using UnityEngine;

public class LuaDemo : MonoBehaviour
{
    LuaWorld _world;
    LuaScript _script;

    void Awake()
    {
        _world = new LuaWorld();
        _script = _world.Load("m",
            "exports.add = function(a, b) return a + b end\n" +
            "exports.hello = function() return greet() end\n" +
            "exports.boom = function() error('no ammo') end",
            LuaPolicy.Safe);

        // A host callback; the LuaScript first parameter (the caller) is optional.
        _world.Register("greet", (Func<LuaScript, string>)(caller => "hello from " + caller.Name));

        Debug.Log("2 + 3 = " + _script.Call<int>("add", 2, 3));
        Debug.Log(_script.Call<string>("hello"));

        // A Lua error is thrown as LuaException.
        try { _script.Call("boom"); }
        catch (LuaException e) { Debug.Log("error: " + e.Message); }
    }

    void Update() => _world.Tick(); // once per frame

    void OnDestroy() => _world?.Dispose();
}
```

The Console shows `2 + 3 = 5`, `hello from m` and `error: m:3: no ammo`.

Rules that matter:
- One thread per world: use it from the main thread. Do not hand a world to Unity Jobs or `Task.Run`.
- Create the world in `Awake`, dispose it in `OnDestroy`, call `Tick()` once per frame.
- An exception in a callback reaches your code as `LuaException`; the script only sees "callback failed".

## Events

Scripts loaded with `LuaLibs.Safe` can `subscribe("name", function(e, source) ... end)`; the host fires the event with `LuaWorld.Fire`. Handlers can change the fields you mark writable (`event_set`) or cancel the event (`return false`). Untested sketch; the tested C# examples are in [callbacks](https://github.com/ardumdev/hlua/blob/main/doc/hlua/dotnet/callbacks.md#events-subscribers-can-change-or-cancel).

```csharp
// in a MonoBehaviour that owns the LuaWorld `world`
void Hit(string target, long amount)
{
    using var e = world.CreateTable();
    e["target"] = target;
    e["amount"] = amount;
    var fired = world.Fire("damage", e, "amount"); // handlers may change "amount"
    if (!fired.Cancelled) health -= e.Get<long>("amount");
}
```

## More

Full documentation: [Unity guide](https://github.com/ardumdev/hlua/blob/main/doc/hlua/unity/README.md), [.NET API](https://github.com/ardumdev/hlua/blob/main/doc/hlua/dotnet/README.md), [values and tables](https://github.com/ardumdev/hlua/blob/main/doc/hlua/dotnet/values-and-tables.md), [callbacks](https://github.com/ardumdev/hlua/blob/main/doc/hlua/dotnet/callbacks.md), [coroutines and threads](https://github.com/ardumdev/hlua/blob/main/doc/hlua/dotnet/coroutines-and-threads.md).
