# Testing scripts with hlua_test

See also: [Sandboxing](sandboxing.md) · [Exports and resolver](exports-and-resolver.md) · [Errors](errors.md) · [README](../README.md)

`hlua_test` runs the tests in your Lua scripts under the real sandbox: the same libraries, limits and `scripts.<name>` resolution a host gives them. It is built with the project (CMake target `hlua_test`).

## Writing tests

Export functions whose names start with `test_`. Use plain `assert` or `error`; a test passes when it returns without an error.

```lua
-- inventory_test.lua
local inv = scripts.inventory

exports.test_add = function()
  assert(inv.add("sword", 1) == 1)
end

exports.test_bad_count = function()
  assert(not pcall(inv.add, "sword", -1))
end
```

The tool loads each script under its file name without `.lua`, calls every `test_*` export with no arguments in sorted order, and calls `hlua_world_tick` before each one, so every test has a fresh per-frame step budget. A script that fails to load counts as one failed test. Each script gets its own world.

## Running

```
hlua_test [--trusted] [--memory BYTES] [--steps-per-call N] [--steps-per-frame N] [--dir DIR] script.lua...
```

- Defaults: safe libraries, 4 MB, 1,000,000 steps per call, 2,000,000 per frame.
- `--trusted` opens all libraries unmodified. A limit of `0` means unlimited.
- `--dir DIR` is where `scripts.<name>` is read from (`DIR/<name>.lua`, same policy). Default: each script's own directory.
- Exit code: 0 if every test passed and at least one ran, 1 otherwise, 2 for bad usage.
- It runs on the main thread, so the default stack applies (1 MB on Windows, 8 MB on Linux).

Example, from the repository (the fixtures in `tests/scripts_selftest/`):

```
$ hlua_test tests/scripts_selftest/bad.lua
FAIL bad.test_assert: bad:1: boom
PASS bad.test_fine
FAIL bad.test_loop: hlua: call step limit exceeded
1 passed, 2 failed
```

## In CI

Run it as a build step; a non-zero exit fails the job:

```
cmake --build build --config Release --target hlua_test
build/Release/hlua_test scripts/*_test.lua
```
