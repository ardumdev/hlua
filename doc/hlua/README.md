# hlua documentation

hlua is a hardened fork of Lua 5.5.1 for game hosts that run untrusted scripts. Each script runs in its own Lua state inside a *world*, under a policy the host sets: which libraries it has, how much memory it may use, and how many VM steps it may run per frame and per call. The only public C interface is `hlua/hlua.h`. The C#, Rust and Unity bindings wrap that same C ABI.

**See also:** [../hlua.md](../hlua.md) (compact guide), [c/getting-started.md](c/getting-started.md) (first C program).

## Pages

### C

- [c/getting-started.md](c/getting-started.md): build, link and run a first C host program.
- [c/api-reference.md](c/api-reference.md): every item in `hlua.h`.
- [c/sandboxing.md](c/sandboxing.md): policy, libraries, memory and step limits.
- [c/exports-and-resolver.md](c/exports-and-resolver.md): scripts talking to scripts, and the resolver.
- [c/callbacks-and-refs.md](c/callbacks-and-refs.md): host callbacks, refs and their lifetimes.
- [c/errors.md](c/errors.md): the error texts hlua produces.
- [c/testing-scripts.md](c/testing-scripts.md): unit-test your Lua scripts with `hlua_test`.
- [c/internals.md](c/internals.md): how the C code works.

### Rust

- [rust/README.md](rust/README.md): getting started, `World` and `Script`.
- [rust/values-and-tables.md](rust/values-and-tables.md): values and tables.
- [rust/callbacks.md](rust/callbacks.md): host callbacks.
- [rust/exports.md](rust/exports.md): exports and `scripts`.

### .NET (C#)

- [dotnet/README.md](dotnet/README.md): getting started, `LuaWorld` and `LuaScript`.
- [dotnet/values-and-tables.md](dotnet/values-and-tables.md): values and tables.
- [dotnet/callbacks.md](dotnet/callbacks.md): host callbacks.
- [dotnet/exports.md](dotnet/exports.md): exports and `scripts`.

### Unity

- [unity/README.md](unity/README.md): the `com.hlua` package.

## Core concepts

- **World** (`hlua_World`): holds every script. Use a world from one thread at a time. Freeing it closes all its scripts.
- **Script** (`hlua_Script`): one loaded script, with its own Lua state. Loading returns an id, or 0 on failure.
- **Policy** (`hlua_Policy`): libraries (fixed at load), memory in bytes, steps per frame and steps per call. Only the host sets it; a script cannot change its own policy.
- **Exports**: a script fills its `exports` table. The host calls those functions with `hlua_call`.
- **`scripts.<name>`**: read-only views of other scripts' exports. A host resolver loads them on first use.
- **Refs**: tables and functions held by the world. You receive a ref for each one and must release it.
- **Callbacks**: host functions a script can call as globals.
- **Frame tick**: call `hlua_world_tick` once per frame. It refills every script's `steps_per_frame`.
