# Getting started with hlua in C

This page builds hlua, links it into a C host program, and runs a first script. The host calls a script's exports once per frame, reads the results, and handles an error.

**See also:** [api-reference.md](api-reference.md) (every function), [sandboxing.md](sandboxing.md) (policy), [../../hlua.md](../../hlua.md) (compact guide), [README](../README.md) (index).

## Requirements

- CMake 3.20 or newer, and a C99 compiler.
- CI builds and tests on Windows, Linux and macOS. The commands on this page were run on Windows with the Visual Studio generator.
- Optional: the .NET and Rust tests run only when `dotnet` and `cargo` are on the path. CMake skips them otherwise. The .NET tests need the .NET 8 and .NET 10 SDKs.

## Use a release

Download `hlua-X.Y.Z-win-x64.zip`, `hlua-X.Y.Z-linux-x64.tar.gz` or `hlua-X.Y.Z-osx.tar.gz` from [GitHub Releases](https://github.com/ardumdev/hlua/releases) and unpack it. Each archive holds the shared library (`hlua.dll` and `hlua.lib` on Windows, `libhlua.so`, or `libhlua.dylib`) and the headers `hlua.h`, `lua.h` and `luaconf.h` (`hlua.h` includes `lua.h`). Put the unpacked folder on your include path, then:

- Windows: define `HLUA_USE_DLL`, link `hlua.lib`, and keep `hlua.dll` next to your executable.
- Linux and macOS: link `-lhlua` (add `-L<folder>`) and make the library findable at run time.

To build from source instead, continue below.

## Build from source

Windows (multi-config generator, so output goes to `build\Release`):

```
cmake -S . -B build
cmake --build build --config Release
```

Linux and macOS (the same commands as `.github/workflows/ci.yml`; output goes to `build/`):

```
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

The upstream `Makefile` in the repository root does not build hlua. Use CMake.

The build produces:

| Output | What it is |
|---|---|
| `hlua_static` (`hlua_static.lib` / `libhlua_static.a`) | hlua and Lua, linked into your program. The simplest option. |
| `hlua` (`hlua.dll` + `hlua.lib` / `libhlua.so` / `libhlua.dylib`) | hlua as a shared library. |
| `quickstart`, `test_*` | Test programs. |

## Run the tests

```
ctest --test-dir build -C Release --output-on-failure
```

The `quickstart` test compiles and runs the first C block of `doc/hlua.md`, so that example cannot go stale.

## Link your program

`hlua/hlua.h` includes `lua.h`. Put both `src` and `hlua` on your include path (`/I` for MSVC, `-I` for GCC and Clang).

**Static (default).** Link `hlua_static`. Do not define any macro. On Linux, also link `-lm -ldl`, as `CMakeLists.txt` does for non-Windows targets.

**Shared.** On Windows, define `HLUA_USE_DLL` when you compile, link `hlua.lib`, and keep `hlua.dll` next to your executable. On Linux and macOS, link `-lhlua` and make the library findable at run time.

This page does not cover using hlua as a CMake subproject. The CMake files assume the top-level source directory.

## Threads and stack size

- Run hlua on a thread with at least 1 MB of stack. Windows' default thread stack is 1 MB.
- Measured on Windows (MSVC) Release builds, the worst-case call chains in `tests/test_hlua_stack.c` pass from 544 KB, so 1 MB leaves about 1.9x headroom.
- Debug builds need more. They pass from 1536 KB, and the Debug test uses 4 MB.
- Do not run hlua on a thread with a smaller stack.

## Worked example: a first program

The program below does four things:

1. Loads a script named `enemy` with a policy: safe libraries, 16 MB of memory, 100 000 steps per frame, no per-call limit.
2. Calls the export `tick` once per frame. Each frame starts with `hlua_world_tick`, which refills the frame's steps. A call after the budget is used up fails with `hlua: step budget exhausted` until the next tick.
3. Reads the script's memory and steps for the frame with `hlua_usage`. The real numbers depend on the build, so the program only prints whether they are above zero.
4. Calls `fail`, which raises an error, and prints the text from `hlua_lasterror`. The text names the script and line, here `enemy:3`.

Integer arguments and results use `hlua_Value` with `type = HLUA_INTEGER`. Other types are listed in [api-reference.md](api-reference.md). The blocks below are one program, in order. Put them together in one file to build it.

### 1. The script

The script is a C string. It keeps `hp` in a local variable and exports two functions.

**Test:** `doc_example_c_getting_started_enemy`

```c
#include <stdio.h>
#include <string.h>
#include "hlua.h"

// The script: it keeps hp in a local and exports two functions.
static const char *code =
  "local hp = 10\n"
  "exports.tick = function() hp = hp - 1 return hp end\n"
  "exports.fail = function() error('no ammo') end\n";
```

### 2. Create the world and load the script

```c
int main(void) {
  hlua_World *w = hlua_world_new();

  // Safe libraries, 16 MB of memory, 100000 steps per frame, no per-call limit.
  hlua_Policy p = { HLUA_LIBS_SAFE, 16u << 20, 100000, 0 };
  hlua_Script s = hlua_load(w, "enemy", code, strlen(code), &p);
  if (!s) {
    fprintf(stderr, "load: %s\n", hlua_lasterror(w));
    return 1;
  }
```

### 3. Call `tick` once per frame

```c
  hlua_Value out[1];
  int32_t nout = 0;
  for (int frame = 0; frame < 3; frame++) {
    // Start of the frame: refill steps_per_frame.
    hlua_world_tick(w);

    if (hlua_call(w, s, "tick", NULL, 0, out, 1, &nout) == HLUA_OK && nout == 1)
      printf("frame %d: hp=%lld\n", frame, (long long)out[0].integer);
  }
```

### 4. Read usage

```c
  uint64_t memory = 0, steps = 0;
  if (hlua_usage(w, s, &memory, &steps) == HLUA_OK) {
    printf("memory used: %s\n", memory > 0 ? "yes" : "no");
    printf("steps used this frame: %s\n", steps > 0 ? "yes" : "no");
  }
```

### 5. Handle an error and clean up

```c
  if (hlua_call(w, s, "fail", NULL, 0, NULL, 0, NULL) == HLUA_ERROR)
    printf("error: %s\n", hlua_lasterror(w));

  hlua_world_free(w);
  return 0;
}
```

Output (exit code 0):

```text
frame 0: hp=9
frame 1: hp=8
frame 2: hp=7
memory used: yes
steps used this frame: yes
error: enemy:3: no ammo
```

For more examples, see `tests/test_hlua_call.c` (value helpers, the frame budget and `hlua_world_tick`).
