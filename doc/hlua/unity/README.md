# hlua for Unity

The `com.hlua` package is the hlua C# API packaged for Unity 6: the same sources as `bindings/dotnet/Hlua`, an assembly definition (`Hlua.Runtime`, unsafe code allowed) and the native library for each platform. This page covers installing the package, where the native library goes, IL2CPP, threading and lifetime rules, the EditMode tests, troubleshooting, and a complete MonoBehaviour example that runs untrusted mods.

See also: [.NET binding](../dotnet/README.md) for the API, [values and tables](../dotnet/values-and-tables.md), [callbacks](../dotnet/callbacks.md), [sandboxing](../c/sandboxing.md) for policy and limits, and [the embedding model](../../hlua.md).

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

- One `LuaWorld` belongs to the thread that created it. Use it from the main thread. Another thread gets `InvalidOperationException`. A worker thread needs at least 1 MB of stack.
- Create the world in `Awake` and dispose it in `OnDestroy`. A disposed world is not reusable.
- Call `Tick()` once per frame, before your scripts run. It refills every script's `steps_per_frame` (see [the policy](../c/sandboxing.md)) and runs deferred finalizers.
- An exception thrown by one of your callbacks reaches your code as `LuaException` with the message `callback failed`. The original exception is `InnerException`. Inside the script the error is only "callback failed".
- `Dispose` inside a callback throws `InvalidOperationException`.

## Tests

`tests/unity_hlua` is a Unity project that uses the package. It also depends on `com.unity.test-framework` 1.6.0.

- `Assets/Tests/EditMode/HluaEditModeTests.cs` has four tests: `LoadAndCall`, `RegisterLambda`, `TableForeach` and `ResolverLoadsScript`. Each test creates a world in `SetUp` and disposes it in `TearDown`.
- `Assets/HluaSmoke.cs` runs one callback round trip when a player starts, and logs `hlua-unity: ok` or `hlua-unity: FAILED`.

Run the EditMode tests from the command line (replace `Unity` with your Editor executable):

```
Unity -batchmode -projectPath tests/unity_hlua -runTests -testPlatform EditMode -testResults results.xml
```

Or open the project and use Window > General > Test Runner.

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

## Tests

The EditMode tests are in `tests/unity_hlua/Assets/Tests/EditMode`. Run them all in batchmode (needs a licensed Editor; CI does not run them):

```text
powershell -File tests/unity_hlua/run-editmode.ps1 [-Unity <path to Unity.exe>]
UNITY=<path to Unity> tests/unity_hlua/run-editmode.sh
```

The script builds `unity_package`, runs the tests, prints total/passed/failed and exits non-zero on any failure. Do not run it while the Editor has the project open.
