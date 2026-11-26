# Fuzzing

libFuzzer targets live in `tests/fuzz/fuzz_<name>.c` with seed inputs in `tests/fuzz/corpus/<name>/`. Any `HLUA_ERROR` is fine; crashes, sanitizer reports, leaks and inputs slower than 10 s are failures.

| Target | Fuzzes |
|---|---|
| `fuzz_load` | script text loaded as "mod" with `HLUA_LIBS_SAFE`, 1 MB memory and step limits, then its exports `init`, `update`, `f`, `main` called with no args and one integer, two ticks |
| `fuzz_api` | byte stream decoded into public C API calls on two worlds (tables, refs live/released/foreign/raw, calls, callrefs, loads, unloads, callbacks with nested calls, policies, ticks, collects); malformed values; aborts when `hlua_liverefs` stops matching the refs the harness holds; coroutine refs and `hlua_resume`/`hlua_costatus` are part of the stream |
| `fuzz_bridge` | bytes decoded into a Lua constructor program in script "src" (256 KB): nested, cyclic and shared tables, long and shared strings, closures, odd keys, nesting past 100, thousands of closures; the values go through every copy path (export results, host args, `scripts.src` reads and calls, proxy calls both ways, error objects, callback args and results) under a 4 MB host cap; aborts when one copy grows the host by more than 2x the source's limit or host memory is not given back after all refs are released |

## Build and run

Needs clang (with libFuzzer and the ASan/UBSan runtimes); `-DHLUA_FUZZ=ON` with another compiler is a configure error.

```sh
cmake -S . -B build -DHLUA_FUZZ=ON -DCMAKE_C_COMPILER=clang
cmake --build build -j --target fuzz_load fuzz_api fuzz_bridge   # only the fuzz targets: other executables do not link against the instrumented libraries
ctest --test-dir build -R fuzz_          # smoke: seed corpus + 2000 runs per target
mkdir work && cp tests/fuzz/corpus/load/* work/
build/fuzz_load work -max_total_time=300 -timeout=10
```

On Windows use the Docker image (`linux-test/Dockerfile` installs clang) and run the same commands inside it. A crash is written as `crash-*` in the current directory; keep it under `tests/fuzz/crashes/`, not in the corpus.

## CI

The `fuzz` job in `.github/workflows/ci.yml` builds with clang, runs the smoke tests, then each target for 60 s, and uploads crash files as an artifact on failure. `release` does not wait for it. A separate `tsan` job builds with clang `-fsanitize=thread` and runs `test_hlua_threads` (eight OS threads, each with its own worlds) and `test_hlua_worlds`; `release` waits for that one.
