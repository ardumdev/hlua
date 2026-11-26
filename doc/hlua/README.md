# hlua documentation

hlua is a hardened fork of Lua 5.5.1 for game hosts that run untrusted scripts. Each script runs in its own Lua state inside a *world*, under a policy the host sets: which libraries it has, how much memory it may use, and how many VM steps it may run per frame and per call. The only public C interface is `hlua/hlua.h`. The C#, Rust and Unity bindings wrap that same C ABI.

**See also:** [../hlua.md](../hlua.md) (compact guide), [c/getting-started.md](c/getting-started.md) (first C program).

## Pages

### C

- [c/getting-started.md](c/getting-started.md): build, link and run a first C host program.
- [c/api-reference.md](c/api-reference.md): every item in `hlua.h`.
- [c/sandboxing.md](c/sandboxing.md): policy, libraries, memory and step limits.
- [c/plain-lua.md](c/plain-lua.md): hlua as a plain Lua wrapper, with no limits.
- [c/exports-and-resolver.md](c/exports-and-resolver.md): scripts talking to scripts, and the resolver.
- [c/callbacks-and-refs.md](c/callbacks-and-refs.md): host callbacks, refs and their lifetimes, and built-in events (`hlua_fire`).
- [c/coroutines-and-threads.md](c/coroutines-and-threads.md): yielding callbacks, `hlua_resume`, yields across scripts, and OS threads.
- [c/errors.md](c/errors.md): the error texts hlua produces.
- [c/testing-scripts.md](c/testing-scripts.md): unit-test your Lua scripts with `hlua_test`.
- [c/fuzzing.md](c/fuzzing.md): build and run the libFuzzer targets.
- [c/internals.md](c/internals.md): how the C code works.

### Rust

- [rust/README.md](rust/README.md): getting started, `World` and `Script`.
- [rust/plain-lua.md](rust/plain-lua.md): hlua as a plain Lua wrapper, with no limits.
- [rust/values-and-tables.md](rust/values-and-tables.md): values and tables.
- [rust/sandboxing.md](rust/sandboxing.md): libraries, memory and step budgets (`Policy`, `Libs`).
- [rust/callbacks.md](rust/callbacks.md): host callbacks and events (`World::fire`).
- [rust/exports.md](rust/exports.md): exports and `scripts`.
- [rust/coroutines-and-threads.md](rust/coroutines-and-threads.md): `Coroutine`, `Yield` callbacks, and threads.

### .NET (C#)

- [dotnet/README.md](dotnet/README.md): getting started, `LuaWorld` and `LuaScript`.
- [dotnet/plain-lua.md](dotnet/plain-lua.md): hlua as a plain Lua wrapper, with no limits.
- [dotnet/values-and-tables.md](dotnet/values-and-tables.md): values and tables.
- [dotnet/sandboxing.md](dotnet/sandboxing.md): libraries, memory and step budgets (`LuaPolicy`, `LuaLibs`).
- [dotnet/callbacks.md](dotnet/callbacks.md): host callbacks and events (`LuaWorld.Fire`).
- [dotnet/exports.md](dotnet/exports.md): exports and `scripts`.
- [dotnet/coroutines-and-threads.md](dotnet/coroutines-and-threads.md): `LuaCoroutine`, `LuaYield` delegates, and threads.

### Unity

- [unity/README.md](unity/README.md): the `com.hlua` package, script coroutines across frames, memory limits and threads.

## Core concepts

- **World** (`hlua_World`): holds every script. Use a world from one thread at a time; different worlds may run on different threads at once. Freeing it closes all its scripts.
- **Script** (`hlua_Script`): one loaded script, with its own Lua state. Loading returns an id, or 0 on failure.
- **Policy** (`hlua_Policy`): libraries (fixed at load), memory in bytes, steps per frame and steps per call. Only the host sets it; a script cannot change its own policy.
- **Exports**: a script fills its `exports` table. The host calls those functions with `hlua_call`.
- **`scripts.<name>`**: read-only views of other scripts' exports. A host resolver loads them on first use.
- **Refs**: tables, functions and coroutines held by the world. You receive a ref for each one and must release it.
- **Callbacks**: host functions a script can call as globals.
- **Events**: scripts with `HLUA_LIB_EVENTS` (part of the safe set) get `subscribe`, `unsubscribe`, `event_set` and `fire`. The host fires with `hlua_fire`; handlers can change the fields marked writable or cancel the event.
- **Frame tick**: call `hlua_world_tick` once per frame. It refills every script's `steps_per_frame`.
