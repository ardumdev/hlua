# hlua

Made by Claude (Anthropic's AI) together with ardumdev.

hlua is a hardened fork of Lua 5.5.1 for game hosts that run untrusted scripts (mods). Each script runs in its own sandboxed Lua state inside a *world*, under a policy the host sets: which libraries it gets, a memory limit, and VM step budgets per frame and per call. Scripts talk to each other only through `exports` and `scripts.<name>`, never through shared state.

## Features

- One `lua_State` per script, with a host-set policy that a script cannot change.
- Memory limit and VM step budgets (per frame and per call).
- Values are copied between scripts; functions become proxies.
- Host callbacks, and a resolver that loads other scripts on first use.
- An FFI-safe C API (`hlua/hlua.h`) and bindings for Rust, C#/.NET and Unity (Mono and IL2CPP).

## Install

Release downloads: <https://github.com/ardumdev/hlua/releases>.

| You use | Start here |
|---|---|
| C | [doc/hlua/c/getting-started.md](hlua/c/getting-started.md) |
| Rust | [bindings/rust/hlua/README.md](../bindings/rust/hlua/README.md) |
| C# / .NET | [bindings/dotnet/Hlua/README.md](../bindings/dotnet/Hlua/README.md) |
| Unity | [bindings/unity/com.hlua/README.md](../bindings/unity/com.hlua/README.md) |

## I want to...

| I want to... | Read |
|---|---|
| Get a first C program running | [doc/hlua/c/getting-started.md](hlua/c/getting-started.md) |
| Understand the model in one page | [doc/hlua.md](hlua.md) |
| Limit libraries, memory or VM steps | [doc/hlua/c/sandboxing.md](hlua/c/sandboxing.md) |
| Let scripts call each other, or load them lazily | [doc/hlua/c/exports-and-resolver.md](hlua/c/exports-and-resolver.md) |
| Add host callbacks, or manage refs | [doc/hlua/c/callbacks-and-refs.md](hlua/c/callbacks-and-refs.md) |
| Understand an error message | [doc/hlua/c/errors.md](hlua/c/errors.md) |
| Look up a function in `hlua.h` | [doc/hlua/c/api-reference.md](hlua/c/api-reference.md) |
| Use hlua from Rust | [doc/hlua/rust/README.md](hlua/rust/README.md) |
| Use hlua from C# | [doc/hlua/dotnet/README.md](hlua/dotnet/README.md) |
| Use hlua in Unity | [doc/hlua/unity/README.md](hlua/unity/README.md) |
| Test my game scripts with `hlua_test` | [doc/hlua/c/testing-scripts.md](hlua/c/testing-scripts.md) |
| See how it works inside | [doc/hlua/c/internals.md](hlua/c/internals.md) |
| Browse all the docs | [doc/hlua/README.md](hlua/README.md) |

## Build from source and run the tests

```
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

## Based on Lua 5.5.1

See [doc/readme.html](readme.html) for Lua itself.

## License

MIT, same as Lua. See [LICENSE](../LICENSE).
