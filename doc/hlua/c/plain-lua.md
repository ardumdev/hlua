# Plain Lua in C

This page shows hlua as a plain Lua wrapper with no sandbox limits: the full standard library, and `memory`, `steps_per_frame` and `steps_per_call` all set to 0 (unlimited). Each script still runs in its own Lua state and shares only exports with other scripts; see [What still differs](#what-still-differs-from-stock-lua).

**See also:** [getting-started.md](getting-started.md) (build and first program), [sandboxing.md](sandboxing.md) (policy in depth), [api-reference.md](api-reference.md) (every function), [../README.md](../README.md) (index).

## Full Lua, no limits

`HLUA_LIBS_ALL` opens every library unmodified, including `io`, `os`, `package` and `debug`. Zeros mean unlimited.

**Test:** `doc_example_c_plain_lua_full`

```c
#include <stdio.h>
#include <string.h>
#include "hlua.h"

static const char *code =
  "exports.answer = function() return 40 + 2 end\n"
  "exports.has_debug = function() return debug ~= nil and 1 or 0 end\n";

int main(void) {
  hlua_World *w = hlua_world_new();

  hlua_Policy p = { HLUA_LIBS_ALL, 0, 0, 0 };  /* trusted libraries, no limits */
  hlua_Script s = hlua_load(w, "tool", code, strlen(code), &p);
  if (!s) {
    fprintf(stderr, "load: %s\n", hlua_lasterror(w));
    return 1;
  }

  hlua_Value out[1];
  int32_t nout = 0;
  if (hlua_call(w, s, "answer", NULL, 0, out, 1, &nout) == HLUA_OK && nout == 1)
    printf("answer = %lld\n", (long long)out[0].integer);

  hlua_world_free(w);
  return 0;
}
```

Output (exit code 0):

```text
answer = 42
```

Trusted libraries can reach the file system and run processes (`io.open`, `os.execute`). Use `HLUA_LIBS_ALL` only for code you trust.

## Safe libraries, no limits

**Setup:** used by the C snippets on this page (the first program has its own `main`)

```c
#include <stdio.h>
#include <string.h>
#include "hlua.h"

static hlua_World *w;
static void docex_begin(void) { w = hlua_world_new(); }
static void docex_end(void) { hlua_world_free(w); }
```

The examples below are the body of a function, marked **Test:** when the test suite compiles and runs them.

`HLUA_LIBS_SAFE` with zeros gives the safe wrappers and no limits. `io`, `package` and `debug` are never opened in this mode. Passing `NULL` as the policy to `hlua_load` gives the same result.

**Test:** `doc_example_c_plain_lua_safe_no_limits`

```c
static const char *code =
  "exports.has_io = function() return io == nil and 1 or 0 end\n";

  hlua_Policy p = { HLUA_LIBS_SAFE, 0, 0, 0 };
  hlua_Script s = hlua_load(w, "tool", code, strlen(code), &p);
  /* hlua_load(w, "tool", code, strlen(code), NULL) is the same */

  hlua_Value out[1];
  int32_t nout = 0;
  if (hlua_call(w, s, "has_io", NULL, 0, out, 1, &nout) == HLUA_OK && nout == 1)
    printf("io hidden: %lld\n", (long long)out[0].integer);  /* prints 1 */
```

Output:

```text
io hidden: 1
```

## Calling Lua functions

`hlua_call` runs an export. It takes the export name, an array of `hlua_Value` arguments, and an array to receive results. It returns `HLUA_OK` or `HLUA_ERROR`; on error, read the text with `hlua_lasterror`.

**Test:** `doc_example_c_plain_lua_call`

```c
const char *code = "exports.double_it = function(x) return x * 2 end\n";
hlua_Script s = hlua_load(w, "tool", code, strlen(code), NULL);

hlua_Value arg = { .type = HLUA_INTEGER, .integer = 5 };
hlua_Value res[1];
int32_t n = 0;
if (hlua_call(w, s, "double_it", &arg, 1, res, 1, &n) == HLUA_OK && n == 1)
  printf("%lld\n", (long long)res[0].integer);
else
  printf("error: %s\n", hlua_lasterror(w));
```

Output:

```text
10
```

The script needs `exports.double_it = function(x) return x * 2 end`. For the frame budget and `hlua_world_tick`, see [getting-started.md](getting-started.md).

## What still differs from stock Lua

- Each script has its own `lua_State`. Globals are not shared between scripts.
- Scripts share only `exports` and `scripts.<name>`. Values are copied, and functions become proxies.
- `hlua_state(w, s)` returns the raw Lua C API for one script. Use it from game code only.
- Errors use the same format as before: `name:line: message`. See [errors.md](errors.md).
