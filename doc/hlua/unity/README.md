# hlua for Unity

The `com.hlua` package is the hlua C# API packaged for Unity 6: the same sources as `bindings/dotnet/Hlua`, an assembly definition (`Hlua.Runtime`, unsafe code allowed) and the native library for each platform. This page covers installing the package, where the native library goes, IL2CPP, threading and lifetime rules, script coroutines across frames, memory limits, the EditMode tests, troubleshooting, and a complete MonoBehaviour example that runs untrusted mods.

See also: [.NET binding](../dotnet/README.md) for the API, [values and tables](../dotnet/values-and-tables.md), [callbacks](../dotnet/callbacks.md), [coroutines and threads](../dotnet/coroutines-and-threads.md), [sandboxing in C#](../dotnet/sandboxing.md) for policy and limits (and the [C version](../c/sandboxing.md) for internals), and [the embedding model](../../hlua.md). For plain Lua with no limits in C#, see [plain Lua in C#](../dotnet/plain-lua.md).

## What the package contains

- `Runtime/` holds the C# files (copies of `bindings/dotnet/Hlua/*.cs`) and `Hlua.Runtime.asmdef`.
- `Runtime/Plugins/` holds the native library. It is generated and git-ignored, like the copied C# files.
- `Plugins~/` holds the import settings (`.meta` files) for each native library. Unity ignores folders whose names end in `~`, so the build copies these metas next to the libraries.
- `package.json` names the package `com.hlua` 0.1.0 and declares `"unity": "6000.0"`. See [Versions](#versions-mono-and-il2cpp) for what is tested.

## Install

### From a release

Download `com.hlua-X.Y.Z.tgz` from [GitHub Releases](https://github.com/ardumdev/hlua/releases). In Unity open Window > Package Manager, click +, choose Add package from tarball, and pick the file. Or add it to `Packages/manifest.json`:

```json
"com.hlua": "file:<path>/com.hlua-X.Y.Z.tgz"
```

The tarball holds the C# sources and the native libraries for Windows x64, Linux x64 and macOS, with the import settings already set.

### From source

1. Configure the build and copy the C# sources and this machine's native library into the package:

   ```
   cmake -S . -B build
   cmake --build build --config Release --target unity_package
   ```

   The target copies `bindings/dotnet/Hlua/*.cs` into `bindings/unity/com.hlua/Runtime/`, copies the library into `Runtime/Plugins/x86_64` (Windows and Linux) or `Runtime/Plugins/macOS`, and copies its `.meta` from `Plugins~/`. Run it again after you change hlua or the C# sources.

2. Add the package to `Packages/manifest.json` of your project. The path is relative to the `Packages` folder or absolute:

   ```json
   "com.hlua": "file:../../../bindings/unity/com.hlua"
   ```

   The test project uses this line. Your project will have its own relative path to the repository.

## Native libraries per platform

| Platform | Library | Folder in `Runtime/Plugins/` | Import settings |
|---|---|---|---|
| Windows x64 (Editor and Standalone) | `hlua.dll` | `x86_64` | `Plugins~/x86_64/hlua.dll.meta` |
| Linux x64 | `libhlua.so` | `x86_64` | `Plugins~/x86_64/libhlua.so.meta` |
| macOS | `libhlua.dylib` | `macOS` | `Plugins~/macOS/libhlua.dylib.meta` |

`unity_package` copies only the library of the machine it runs on. The release tarball contains all three. When building from source, for the other platforms take the CI artifacts `natives-<rid>` (`natives-win-x64`, `natives-linux-x64`, `natives-osx`; one per OS, uploaded by `.github/workflows/ci.yml`). Copy the library into the folder from the table, and copy its `.meta` from `Plugins~/` next to it. The metas live in `Plugins~/` because Unity deletes a `.meta` whose file is missing.

## Versions, Mono and IL2CPP

- Tested with Unity 6000.3.28f1 (`tests/unity_hlua/ProjectSettings/ProjectVersion.txt`). The package declares 6000.0, but 6000.0 is not tested.
- The tests cover the Editor (EditMode tests) and an IL2CPP player for Windows x64. Linux and macOS players are not tested. CI does not run Unity, because Unity needs a license.
- IL2CPP: hlua's native callbacks are static methods marked with `MonoPInvokeCallback` (`bindings/dotnet/Hlua/Native.cs`, lines 19-21, and `LuaCallbacks.cs`). Your own callbacks are ordinary delegates that hlua calls from managed code, so they need no attribute.

## Threading and lifecycle

- One `LuaWorld` belongs to the thread that created it, and so do its scripts, tables, functions and coroutines. Use them from the main thread. Any other thread gets `InvalidOperationException`, `Dispose` included.
- Do not share a world with Unity Jobs, `Task.Run` or other thread-pool work. The rule is one `LuaWorld` per thread: if you need Lua on a worker, start your own `Thread` (at least 1 MB of stack), create a second world inside it and keep that world there. Worlds share no state, so they need no lock, but data cannot move between them (a table or coroutine from another world fails with `hlua: value belongs to another world`). See [threads](../dotnet/coroutines-and-threads.md#threads).
- A table, function or coroutine you forget to dispose is released on the main thread at the next `Tick()` after the garbage collector finds it, never from the finalizer thread. Calling `Tick()` every frame is what keeps that prompt.
- Create the world in `Awake` and dispose it in `OnDestroy`. A disposed world is not reusable.
- Call `Tick()` once per frame, before your scripts run. It refills every script's `steps_per_frame` (see [the policy](../c/sandboxing.md)) and runs deferred finalizers.
- An exception thrown by one of your callbacks reaches your code as `LuaException` with the message `callback failed`. The original exception is `InnerException`. Inside the script the error is only "callback failed".
- `Dispose` inside a callback throws `InvalidOperationException`.

## Events

Scripts loaded with `LuaLibs.Safe` can `subscribe("name", function(e, source) ... end)`; the host fires the event with `LuaWorld.Fire`. Handlers can change the fields you mark writable (`event_set`) or cancel the event (`return false`). Untested sketch; the tested C# examples are in [callbacks](../dotnet/callbacks.md#events-subscribers-can-change-or-cancel).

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

## Script coroutines across frames

A script can wait for the host. The script calls a function you registered, for example `wait(60)`. The delegate returns `LuaYield.With(60)`, which suspends the calling script coroutine, and your code decides when to resume it. Resume from `Update()`, on the main thread, one `Resume` per frame at most. The full API (`LuaCoroutine`, `Resume<T>`, `Status`, `LuaYield`) is on the [C# coroutines page](../dotnet/coroutines-and-threads.md).

The script returns the coroutine from an export, and the host holds it:

```lua
exports.start = function()
  return coroutine.create(function()
    log("hello")
    wait(60)
    log("one second later")
    wait(30)
    return "done"
  end)
end
```

```csharp
using System;
using Hlua;
using UnityEngine;

public class SceneHost : MonoBehaviour
{
    [SerializeField] TextAsset sceneScript;
    LuaWorld _world;
    LuaCoroutine _scene;
    int _wake;

    void Awake()
    {
        _world = new LuaWorld();
        _world.Register("log", (Action<string>)(msg => Debug.Log(msg)));

        // wait(n) suspends the calling coroutine and hands n to whoever resumed it.
        _world.Register("wait", (Func<long, object>)(n => LuaYield.With(n)));

        var script = _world.Load("scene", sceneScript.text, LuaPolicy.Safe);
        _scene = script.Call<LuaCoroutine>("start");
    }

    void Update()
    {
        _world.Tick();
        if (_scene == null || Time.frameCount < _wake) return;
        try
        {
            var r = _scene.Resume();
            if (r.Finished)
            {
                Debug.Log("scene done: " + r.Values[0]);
                _scene.Dispose();
                _scene = null;
            }
            else _wake = Time.frameCount + (int)(long)r.Values[0]!;
        }
        catch (LuaException e)
        {
            Debug.LogException(e);
            _scene.Dispose();
            _scene = null;
        }
    }

    void OnDestroy()
    {
        _scene?.Dispose();
        _world?.Dispose();
    }
}
```

The Console shows `hello` on the first frame, `one second later` 60 frames after that, and `scene done: done` 30 frames after that. This example is not compiled by the doc tests (they cannot run Unity); the same calls are compiled and run in [the C# page](../dotnet/coroutines-and-threads.md).

Rules that matter in a frame loop:

- Every `Resume` is one metered entry into the script that owns the coroutine. Its `StepsPerCall` and `StepsPerFrame` limits apply, and `Tick()` refills the frame budget. A resume that runs out of steps throws `LuaException` and the coroutine is dead afterwards, so check `Status` (`LuaCoroutineStatus.Suspended`) instead of resuming a dead one: it throws `cannot resume dead coroutine`.
- `wait` outside a coroutine (a script's main chunk, or an export that the host called directly with `Call`) fails with Lua's own `attempt to yield from outside a coroutine`. Start the waiting code inside `coroutine.create`.
- A coroutine can call another script's function with `scripts.<name>.f()`. If that function waits, the whole coroutine suspends, and the other script keeps answering other calls meanwhile.
- A coroutine can be passed from one script to another. The receiving script gets a proxy that `coroutine.resume`, `status` and `close` accept.
- Dispose a `LuaCoroutine` when the scene is over (`Dispose` or `using`). If you unload a mod while the host still holds its coroutine, `Resume` throws `hlua: called function's script was unloaded` and `Status` is `Dead`.
- Unity's own `StartCoroutine` is a different thing. You can still drive a `LuaCoroutine` from one (`yield return null` between resumes), as long as it runs on the main thread, which it does.
- IL2CPP: `LuaYield` and `LuaCoroutine` need nothing extra. They are plain managed types, and the delegates you register are called from managed code. Only hlua's own native callbacks carry `MonoPInvokeCallback`.

## Memory limits and the host cap

Each script has its own `Memory` limit in its `LuaPolicy` (see [sandboxing in C#](../dotnet/sandboxing.md)). Two more limits matter in a game:

- Values that cross between states are copied, and one copy may grow its destination by at most twice the source script's `Memory`. A bigger copy fails with `not enough memory` in the copying script or, for a callback argument or call result, in your `Call`.
- The host state holds every callback argument, every call result and every table, function and coroutine you keep. Cap it with `_world.SetHostMemoryLimit(64UL << 20)` (0, the default, means unlimited). `_world.HostMemoryUsed` reports the bytes now. Going over throws `LuaException` containing `not enough memory`. A good start is the refs your game keeps plus twice the largest script limit. See [the host cap](../c/sandboxing.md#the-host-states-cap) and [`SetHostMemoryLimit`](../dotnet/README.md#sethostmemorylimitulong-bytes-and-hostmemoryused).

## Checking for leaks

`LuaWorld.LiveRefs` counts the tables, functions and coroutines the host holds right now. It goes up when you get one and down when you dispose it. In a test, read it before and after a piece of game code and expect the same number:

```csharp
ulong before = _world.LiveRefs;
RunOneFrameOfGameCode();
Assert.AreEqual(before, _world.LiveRefs);
```

A number that climbs every frame means a `LuaTable`, `LuaFunction` or `LuaCoroutine` is not being disposed. See [`LiveRefs`](../dotnet/README.md#liverefs).

## Tests

`tests/unity_hlua` is a Unity project that uses the package. It also depends on `com.unity.test-framework` 1.6.0.

- `Assets/Tests/EditMode/HluaEditModeTests.cs` has five tests: `LoadAndCall`, `RegisterLambda`, `TableForeach`, `CoroutineResumeAndYieldingDelegate` and `ResolverLoadsScript`. Each test creates a world in `SetUp` and disposes it in `TearDown`.
- `Assets/HluaSmoke.cs` runs one callback round trip when a player starts, and logs `hlua-unity: ok` or `hlua-unity: FAILED`.

Run the EditMode tests from the command line (replace `Unity` with your Editor executable):

```
Unity -batchmode -projectPath tests/unity_hlua -runTests -testPlatform EditMode -testResults results.xml
```

Or open the project and use Window > General > Test Runner.

`tests/unity_hlua/run-editmode.ps1` (Windows, `-Unity <path to Unity.exe>`) and `run-editmode.sh` (`UNITY=<path to Unity>`) build `unity_package`, run the EditMode tests, print total/passed/failed and exit non-zero on any failure. Do not run them while the Editor has the project open. CI does not run them (no license), and the coroutine test has not been run in the Editor yet.

To build the IL2CPP smoke player for Windows x64, run `Unity -batchmode -projectPath tests/unity_hlua -executeMethod HluaSmokeBuild.Build`. It writes `Build/Smoke/hlua_smoke.exe`.

## Troubleshooting

| Symptom | Cause and fix |
|---|---|
| `DllNotFoundException` for `hlua` | The library is missing from the platform folder, or it is for another platform. Using the release tarball avoids this. Or run `unity_package` on this machine, or copy the CI artifact. Check that the library's Inspector settings enable it for your platform. If you added the file while Unity was open, use Assets > Reimport. |
| `EntryPointNotFoundException` | The native library and the C# sources come from different builds. Run `unity_package` again. |
| Compile errors such as `LuaWorld` not found | `Runtime/` has no C# files yet. Run `unity_package`. |
| Library loads in the Editor but not in a player | The import settings are wrong for the player platform. Copy the `.meta` from `Plugins~/` again. |
| `InvalidOperationException: LuaWorld used from another thread` | Use the world on the thread that created it. |
| `hlua: step budget exhausted` every frame | `Tick()` is not called each frame, or `StepsPerFrame` is too small. |
| `hlua: call step limit exceeded` | One call ran past `StepsPerCall`. Fix the loop or raise the limit. |
| `not enough memory` | A script passed its `Memory` limit, or a copy passed twice the source limit, or the host cap is too low. Raise the limit, send less data, or see [Memory limits and the host cap](#memory-limits-and-the-host-cap). |
| `attempt to yield from outside a coroutine` | A `LuaYield` delegate (for example `wait`) ran in a main chunk or in a direct `Call`. Start the code inside `coroutine.create` and resume it from `Update`. |
| `cannot resume dead coroutine` | The coroutine finished, failed or was killed by a step limit. Check `Status` first. |
| `hlua: value belongs to another world` | A table, function or coroutine was passed into a different `LuaWorld`. Worlds share no data; copy the values. |
| `LiveRefs` grows every frame | A `LuaTable`, `LuaFunction` or `LuaCoroutine` is never disposed. |
| `callback failed` | Your C# callback threw. Read `InnerException` of the `LuaException`. |
| `no export 'update'` every frame | The mod has no `update` export. Add one, or leave the mod out of the list. |
| `script 'b' already loaded` | A mod reads `scripts.b` while it loads, and `b` is listed after it. List `b` first. |

## Worked example: a MonoBehaviour mod host

This example runs untrusted Lua mods on each frame. A mod is a `TextAsset` with a name. It exports `update(dt)`, and it can call `log(text)`, which the host registers. The three C# blocks below are one file, `ModHost.cs`, shown in parts. Attach it to a GameObject and assign the mods in the Inspector.

### The mod

A mod (`Assets/Mods/counter.txt`) that counts frames and logs once every 60 frames.

```lua
local n = 0

exports.update = function(dt)
  n = n + 1
  if n % 60 == 0 then log("one second") end
end
```

### The host: fields and policy

The policy is for untrusted code: safe libraries only, with memory and step limits.

```csharp
using System;
using System.Collections.Generic;
using Hlua;
using UnityEngine;

public class ModHost : MonoBehaviour
{
    [Serializable]
    public struct Mod
    {
        public string name;
        public TextAsset code;
    }

    static readonly LuaPolicy ModPolicy = new LuaPolicy
    {
        Libs = LuaLibs.Safe,

        // 16 MB per mod.
        Memory = 16 << 20,

        // Refilled by Tick() once per frame.
        StepsPerFrame = 100_000,

        // One entry into a mod.
        StepsPerCall = 10_000,
    };

    [SerializeField] Mod[] mods;
    LuaWorld _world;
    readonly List<LuaScript> _scripts = new List<LuaScript>();
```

Mods that should not read each other can be cut off with `LuaLibs.NoImport` or `LuaLibs.NoExport` in `ModPolicy`; see [Restricting exports](../dotnet/exports.md#restricting-exports).

### The host: Awake

`Awake` creates the world, registers `log`, sets the resolver and loads every mod. A broken mod is logged and the others still load.

```csharp
    void Awake()
    {
        _world = new LuaWorld();
        _world.Register("log", (Action<string>)(msg => Debug.Log(msg)));

        _world.Resolver = name =>
        {
            foreach (var m in mods)
                if (m.name == name) return (m.code.text, ModPolicy);
            return null;
        };

        // A mod reads scripts.<other> at load time only if that mod is listed earlier.
        // Reads inside functions work in any order: the resolver loads on first use.
        foreach (var m in mods)
        {
            try { _scripts.Add(_world.Load(m.name, m.code.text, ModPolicy)); }
            catch (LuaException e) { Debug.LogException(e); }
        }
    }
```

### The host: Update and OnDestroy

`Update` ticks the world once, then calls every mod. `OnDestroy` disposes the world.

```csharp
    void Update()
    {
        // Refills every mod's steps_per_frame: once per frame, before the mods run.
        _world.Tick();

        foreach (var s in _scripts)
        {
            try { s.Call("update", Time.deltaTime); }
            catch (LuaException e) { Debug.LogException(e); }
        }
    }

    void OnDestroy() => _world?.Dispose();
}
```

With the `counter` mod assigned, the Console shows this line once, on the 60th frame:

```text
one second
```

What it does:

- `Awake` creates the world, registers `log`, sets the resolver so that mods can read each other with `scripts.<name>`, and loads each mod with the same policy: safe libraries, 16 MB, 100 000 steps per frame and 10 000 steps per call. A mod that fails to load is logged and skipped.
- `Update` calls `Tick()`, then calls `update(dt)` on each mod. A failing mod is logged and the others still run.
- `OnDestroy` disposes the world, which frees every mod and its callbacks.
