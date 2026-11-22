# C API reference

This page documents every constant, type and function of `hlua/hlua.h`: the world and script lifecycle, policies, the error and usage queries, calls, tables and refs, and callbacks. Every example here was compiled and run against `hlua_static` on Windows (MSVC, Release).

**See also:** [getting-started.md](getting-started.md) (build and link), [sandboxing.md](sandboxing.md) (what the policy means), [../README.md](../README.md) (index).

Examples assume `#include <stdio.h>`, `<string.h>` and `"hlua.h"`, and show the body of a function such as `main`. Each example creates and frees its own world and prints its result. The text under "Output:" is what it prints.

## Conventions

- **Return codes.** Functions that return `int` return `HLUA_OK` (0) or `HLUA_ERROR` (1). Functions that return a script id return `0` on failure. Functions that return a pointer return `NULL` when there is nothing to return.
- **Error text.** When an operation fails, hlua stores a message on the world. Read it with `hlua_lasterror`. Only the host sees it, except through callbacks (see callbacks-and-refs.md).
- **Ownership words.** *Owned by the world* means the pointer is valid until the named event and you must not free it. *Borrowed* means the same, for data inside a value you were given. *Copied* means hlua keeps its own copy.
- **Threads.** A world is single-threaded. Use it from one thread at a time.
- **NULL world.** Most functions accept a `NULL` world and do nothing, or return an error. Each entry says which.

## Constants

### `HLUA_API`

Marks the exported functions. It is `extern` on other platforms. On Windows it is `__declspec(dllexport)` when `HLUA_BUILD_DLL` is defined (building the DLL) and `__declspec(dllimport)` when `HLUA_USE_DLL` is defined (using the DLL). Plain static linking needs neither.

This block only checks that the header defines the macro. In a normal program you never use it directly.

```c
#ifdef HLUA_API
printf("HLUA_API is defined\n");
#endif
```

Output:

```text
HLUA_API is defined
```


### `HLUA_OK`, `HLUA_ERROR`

Return codes. `HLUA_OK` is 0 and `HLUA_ERROR` is 1.

Print the two return codes. Compare a call with `HLUA_OK` instead of relying on the numbers.

```c
printf("HLUA_OK = %d\n", HLUA_OK);
printf("HLUA_ERROR = %d\n", HLUA_ERROR);
```

Output:

```text
HLUA_OK = 0
HLUA_ERROR = 1
```


### Library bits: `HLUA_LIB_*`

Bits in `hlua_Policy.libs`. They are read only by `hlua_load`. Values are the same as the `LUA_*LIBK` values in `lualib.h`.

| Bit | Value | Library |
|---|---|---|
| `HLUA_LIB_BASE` | `0x001` | base (`print`, `pairs`, `load` ...) |
| `HLUA_LIB_PACKAGE` | `0x002` | package and `require` |
| `HLUA_LIB_COROUTINE` | `0x004` | coroutine |
| `HLUA_LIB_DEBUG` | `0x008` | debug |
| `HLUA_LIB_IO` | `0x010` | io |
| `HLUA_LIB_MATH` | `0x020` | math |
| `HLUA_LIB_OS` | `0x040` | os |
| `HLUA_LIB_STRING` | `0x080` | string |
| `HLUA_LIB_TABLE` | `0x100` | table |
| `HLUA_LIB_UTF8` | `0x200` | utf8 |

Load a script with only the base and math libraries, and ask the script which libraries it can see.

```c
hlua_World *w = hlua_world_new();
hlua_Policy p = { HLUA_LIB_BASE | HLUA_LIB_MATH, 0, 0, 0 };
const char *code = "exports.libs = function() return math ~= nil, string ~= nil end";
hlua_Script s = hlua_load(w, "calc", code, strlen(code), &p);

hlua_Value out[2];
int32_t nout = 0;
hlua_call(w, s, "libs", NULL, 0, out, 2, &nout);
printf("math: %d\n", out[0].boolean);
printf("string: %d\n", out[1].boolean);

hlua_world_free(w);
```

Output:

```text
math: 1
string: 0
```


### `HLUA_LIB_TRUSTED`, `HLUA_LIBS_SAFE`, `HLUA_LIBS_ALL`

- `HLUA_LIB_TRUSTED` (`0x10000`): open the libraries unmodified. Without it the safe wrappers apply, and `PACKAGE`, `DEBUG` and `IO` are never opened, even when their bits are set.
- `HLUA_LIBS_SAFE` (`0x3E5`): base, coroutine, math, os, string, table and utf8, with the safe wrappers.
- `HLUA_LIBS_ALL` (`0x103FF`): every library, with `HLUA_LIB_TRUSTED`.

The safe wrappers, and what they remove, are described in [sandboxing.md](sandboxing.md).

Print the two masks, then load the same check script with each and see that only the trusted one has `io`.

```c
printf("SAFE = 0x%X\n", HLUA_LIBS_SAFE);
printf("ALL = 0x%X\n", HLUA_LIBS_ALL);

hlua_World *w = hlua_world_new();
hlua_Policy safe = { HLUA_LIBS_SAFE, 0, 0, 0 };
hlua_Policy all = { HLUA_LIBS_ALL, 0, 0, 0 };
const char *code = "exports.hasio = function() return io ~= nil end";
hlua_Script a = hlua_load(w, "player", code, strlen(code), &safe);
hlua_Script b = hlua_load(w, "tool", code, strlen(code), &all);

hlua_Value out[1];
int32_t nout = 0;
hlua_call(w, a, "hasio", NULL, 0, out, 1, &nout);
printf("io in the safe script: %d\n", out[0].boolean);
hlua_call(w, b, "hasio", NULL, 0, out, 1, &nout);
printf("io in the trusted script: %d\n", out[0].boolean);

hlua_world_free(w);
```

Output:

```text
SAFE = 0x3E5
ALL = 0x103FF
io in the safe script: 0
io in the trusted script: 1
```


### Value types: `HLUA_NIL` to `HLUA_FUNCTION`

The `type` field of `hlua_Value`: `HLUA_NIL` (0), `HLUA_BOOLEAN` (1), `HLUA_INTEGER` (2), `HLUA_NUMBER` (3), `HLUA_STRING` (4), `HLUA_TABLE` (5), `HLUA_FUNCTION` (6).

Build an integer, a number and a string value. Each type uses its own field.

```c
hlua_Value hp = { .type = HLUA_INTEGER, .integer = 42 };
hlua_Value speed = { .type = HLUA_NUMBER, .number = 1.5 };
hlua_Value name = { .type = HLUA_STRING, .str = "hi", .len = 2 };

printf("integer: type=%d value=%lld\n", hp.type, (long long)hp.integer);
printf("number: type=%d value=%.1f\n", speed.type, speed.number);
printf("string: type=%d length=%d\n", name.type, (int)name.len);
printf("HLUA_NIL=%d HLUA_FUNCTION=%d\n", HLUA_NIL, HLUA_FUNCTION);
```

Output:

```text
integer: type=2 value=42
number: type=3 value=1.5
string: type=4 length=2
HLUA_NIL=0 HLUA_FUNCTION=6
```


## Types

### `hlua_World`

Opaque. Create with `hlua_world_new` and free with `hlua_world_free`. It owns every script in it, the refs it holds, and the last error text. Nothing in it survives `hlua_world_free`.

### `hlua_Script`

`uint32_t` id of a script. `0` is never a valid script. Ids start at 1 and are never reused. A load that fails while compiling or running the chunk also uses up its id; one rejected earlier (empty or duplicate name) does not. A script is valid from `hlua_load` until `hlua_unload` or `hlua_world_free`.

### `hlua_Ref`

`uint32_t` handle to a table or function held by the world. `0` means none. Refs are described in callbacks-and-refs.md.

### `hlua_Policy`

```c
typedef struct hlua_Policy {
  uint32_t libs;             /* HLUA_LIB_* bits; used only by hlua_load */
  uint64_t memory;           /* max bytes the script's state may hold; 0 = unlimited */
  uint64_t steps_per_frame;  /* VM steps per frame (refilled by hlua_world_tick); 0 = unlimited */
  uint64_t steps_per_call;   /* VM steps per entry into the script; 0 = unlimited */
} hlua_Policy;
```

Fields are plain values, copied by `hlua_load` and `hlua_policy`. The limits themselves are explained in [sandboxing.md](sandboxing.md).

Fill the policy with the libraries and limits you want, then pass it to `hlua_load`.

```c
hlua_World *w = hlua_world_new();

// Safe libraries, 16 MB of memory, 100000 steps per frame, no per-call limit.
hlua_Policy p = { HLUA_LIBS_SAFE, 16u << 20, 100000, 0 };
const char *code = "exports.hp = 10";
hlua_Script s = hlua_load(w, "enemy", code, strlen(code), &p);
printf("loaded: %s\n", s != 0 ? "yes" : "no");

hlua_world_free(w);
```

Output:

```text
loaded: yes
```


### `hlua_Value`

A value passed to or from a script. The `type` field says which other field is used:

| `type` | Field used |
|---|---|
| `HLUA_NIL` | none |
| `HLUA_BOOLEAN` | `boolean` (0 = false, otherwise true) |
| `HLUA_INTEGER` | `integer` |
| `HLUA_NUMBER` | `number` |
| `HLUA_STRING` | `str` and `len` |
| `HLUA_TABLE`, `HLUA_FUNCTION` | `ref` |

`str` is **borrowed**. It points into a Lua string held by the world. It stays valid until the next `hlua_call`, `hlua_callref`, `hlua_table_get` or `hlua_table_next` at the same nesting level. Inside a callback, argument strings stay valid until the callback returns. Copy the bytes if you need them longer. A string you pass in is copied by hlua.

A string result points into memory the world owns, so copy it before the next call. This script returns an enemy name.

```c
hlua_World *w = hlua_world_new();
hlua_Policy p = { HLUA_LIBS_SAFE, 0, 0, 0 };
const char *code = "exports.name = function() return 'Goblin' end";
hlua_Script s = hlua_load(w, "enemy", code, strlen(code), &p);

hlua_Value out[1];
int32_t nout = 0;
hlua_call(w, s, "name", NULL, 0, out, 1, &nout);

// Copy the bytes now: the next hlua_call may invalidate out[0].str.
char name[32] = { 0 };
memcpy(name, out[0].str, out[0].len);
printf("name = %s (%d bytes)\n", name, (int)out[0].len);

hlua_world_free(w);
```

Output:

```text
name = Goblin (6 bytes)
```


### `hlua_Callback`

The type of a host function that a script can call. Signature:

```c
typedef int (*hlua_Callback)(void *ud, hlua_World *w, hlua_Script caller,
                             const hlua_Value *args, int32_t nargs,
                             hlua_Value *out, int32_t maxout, int32_t *nout);
```

The full contract (argument and result limits, refs, and lifetime) is in callbacks-and-refs.md.

A callback that adds one to its integer argument. It refuses anything else by returning `HLUA_ERROR`.

```c
static int add_one(void *ud, hlua_World *w, hlua_Script caller,
                   const hlua_Value *args, int32_t nargs,
                   hlua_Value *out, int32_t maxout, int32_t *nout) {
  (void)ud; (void)w; (void)caller;
  if (nargs != 1 || args[0].type != HLUA_INTEGER || maxout < 1) return HLUA_ERROR;

  out[0].type = HLUA_INTEGER;
  out[0].integer = args[0].integer + 1;
  *nout = 1;
  return HLUA_OK;
}
```

Register it under the name `addOne` and call it from a script.

```c
hlua_World *w = hlua_world_new();
hlua_Policy p = { HLUA_LIBS_SAFE, 0, 0, 0 };
hlua_register(w, 0, "addOne", add_one, NULL);

const char *code = "exports.run = function() return addOne(41) end";
hlua_Script s = hlua_load(w, "demo", code, strlen(code), &p);

hlua_Value out[1];
int32_t nout = 0;
hlua_call(w, s, "run", NULL, 0, out, 1, &nout);
printf("addOne(41) = %lld\n", (long long)out[0].integer);

hlua_world_free(w);
```

Output:

```text
addOne(41) = 42
```


### `hlua_Resolver`

The type of the host function that loads `scripts.<name>` on first use. Signature:

```c
typedef int (*hlua_Resolver)(void *ud, hlua_World *w, const char *name);
```

`name` is untrusted script input. It is 1 to 64 characters from `[A-Za-z0-9_.-]` with no `..`, but validate it anyway. The full contract is in exports-and-resolver.md.

A resolver that prints the name a script asked for, then refuses it.

```c
static int log_and_deny(void *ud, hlua_World *w, const char *name) {
  (void)ud; (void)w;
  printf("resolver asked for '%s'\n", name);
  return HLUA_ERROR;
}
```

Install it, then load a script that reads `scripts.missing`.

```c
hlua_World *w = hlua_world_new();
hlua_Policy p = { HLUA_LIBS_SAFE, 0, 0, 0 };
hlua_world_resolver(w, log_and_deny, NULL);

const char *code = "local m = scripts.missing";
if (hlua_load(w, "player", code, strlen(code), &p) == 0)
  printf("load failed: %s\n", hlua_lasterror(w));

hlua_world_free(w);
```

Output:

```text
resolver asked for 'missing'
load failed: player:1: hlua: could not load script 'missing'
```


## World functions

### `hlua_world_new`

```c
hlua_World *hlua_world_new(void);
```

Creates an empty world with no scripts. Returns `NULL` when memory is not available.

Create a world and check the result.

```c
hlua_World *w = hlua_world_new();
if (w == NULL) {
  printf("out of memory\n");
  return;
}

printf("world created\n");
hlua_world_free(w);
```

Output:

```text
world created
```


### `hlua_world_free`

```c
void hlua_world_free(hlua_World *w);
```

Closes every script in the world, then frees the world. Finalizers of the closing scripts run with a fresh budget each. `NULL` is a no-op. After the call, `w` and all its scripts and refs are invalid.

Freeing the world also closes its scripts. Freeing `NULL` is allowed.

```c
hlua_World *w = hlua_world_new();
hlua_Policy p = { HLUA_LIBS_SAFE, 0, 0, 0 };
hlua_Script s = hlua_load(w, "enemy", "", 0, &p);
printf("loaded script %u\n", (unsigned)s);

// This closes "enemy" too.
hlua_world_free(w);

// Freeing NULL does nothing.
hlua_world_free(NULL);
printf("done\n");
```

Output:

```text
loaded script 1
done
```


### `hlua_world_tick`

```c
void hlua_world_tick(hlua_World *w);
```

Call once per frame. For each script it resets `steps_per_frame` and clears the "exhausted" state, so calls work again. For scripts that are not running, it also resets `steps_per_call`, and runs the finalizers that were deferred while the script was out of budget. Then it releases refs of proxies the scripts have dropped. `NULL` is a no-op.

A script that spends its whole frame budget keeps failing until the next tick. Here the budget is 1000 steps per frame.

```c
hlua_World *w = hlua_world_new();
hlua_Policy p = { HLUA_LIBS_SAFE, 0, 1000, 0 };
const char *code = "exports.work = function(n)\n"
                   "  local sum = 0\n"
                   "  for i = 1, n do sum = sum + i end\n"
                   "  return sum\n"
                   "end";
hlua_Script s = hlua_load(w, "enemy", code, strlen(code), &p);

hlua_Value n = { .type = HLUA_INTEGER, .integer = 100000 };
hlua_Value out[1];
int32_t nout = 0;
if (hlua_call(w, s, "work", &n, 1, out, 1, &nout) == HLUA_ERROR)
  printf("big call: %s\n", hlua_lasterror(w));

// Even a small call fails now, because the frame budget is used up.
n.integer = 10;
if (hlua_call(w, s, "work", &n, 1, out, 1, &nout) == HLUA_ERROR)
  printf("small call: %s\n", hlua_lasterror(w));

// The next frame starts: the budget is refilled.
hlua_world_tick(w);
if (hlua_call(w, s, "work", &n, 1, out, 1, &nout) == HLUA_OK)
  printf("after tick: work(10) = %lld\n", (long long)out[0].integer);

hlua_world_free(w);
```

Output:

```text
big call: hlua: step budget exhausted
small call: hlua: step budget exhausted
after tick: work(10) = 55
```


### `hlua_world_resolver`

```c
void hlua_world_resolver(hlua_World *w, hlua_Resolver f, void *ud);
```

Installs the resolver for `scripts.<name>`. Scripts see a missing script as a failed load (`hlua: could not load script '<name>'`), and the resolver's own error text stays with the host. `f == NULL` turns the resolver off. `ud` is passed back to `f` unchanged and is not freed by hlua. Does nothing for a `NULL` world.

A resolver that loads the script `items` the first time a script asks for it, and refuses every other name.

```c
static int load_items(void *ud, hlua_World *w, const char *name) {
  (void)ud;
  if (strcmp(name, "items") != 0) return HLUA_ERROR;

  hlua_Policy p = { HLUA_LIBS_SAFE, 0, 0, 0 };
  const char *code = "exports.sword = 12";
  return hlua_load(w, "items", code, strlen(code), &p) ? HLUA_OK : HLUA_ERROR;
}
```

A script reads `scripts.items`, which the resolver loads on first use.

```c
hlua_World *w = hlua_world_new();
hlua_Policy p = { HLUA_LIBS_SAFE, 0, 0, 0 };
hlua_world_resolver(w, load_items, NULL);

const char *code = "local items = scripts.items\n"
                   "exports.damage = function() return items.sword end";
hlua_Script s = hlua_load(w, "player", code, strlen(code), &p);

hlua_Value out[1];
int32_t nout = 0;
hlua_call(w, s, "damage", NULL, 0, out, 1, &nout);
printf("sword damage = %lld\n", (long long)out[0].integer);

hlua_world_free(w);
```

Output:

```text
sword damage = 12
```

A name the resolver refuses fails the load. The script sees only a generic text. Passing `NULL` turns the resolver off, and then the error changes.

```c
hlua_World *w = hlua_world_new();
hlua_Policy p = { HLUA_LIBS_SAFE, 0, 0, 0 };
hlua_world_resolver(w, load_items, NULL);

const char *code = "x = scripts.missing.value";
hlua_load(w, "a", code, strlen(code), &p);
printf("refused: %s\n", hlua_lasterror(w));

hlua_world_resolver(w, NULL, NULL);
hlua_load(w, "b", code, strlen(code), &p);
printf("no resolver: %s\n", hlua_lasterror(w));

hlua_world_free(w);
```

Output:

```text
refused: a:1: hlua: could not load script 'missing'
no resolver: b:1: hlua: no script named 'missing'
```


### `hlua_lasterror`

```c
const char *hlua_lasterror(hlua_World *w);
```

Returns the text of the last error recorded on the world, or an empty string if there is none, or if `w` is `NULL`. The pointer is **owned by the world**. It stays valid until the next error is recorded on that world (by any failing `hlua_*` call or by `hlua_seterror`), or until the world is freed. Copy it to keep it. Most successful calls leave the text as it was, but a call that runs a host callback or the resolver resets it to an empty string. Read it right after the call that failed.

Read the text right after a failed call. A world with no error gives an empty string.

```c
hlua_World *w = hlua_world_new();
printf("before: '%s'\n", hlua_lasterror(w));

const char *code = "x = = 1";
if (hlua_load(w, "bad", code, strlen(code), NULL) == 0)
  printf("load failed: %s\n", hlua_lasterror(w));

// A NULL world gives an empty string too.
printf("NULL world: '%s'\n", hlua_lasterror(NULL));

hlua_world_free(w);
```

Output:

```text
before: ''
load failed: bad:1: unexpected symbol near '='
NULL world: ''
```


### `hlua_seterror`

```c
void hlua_seterror(hlua_World *w, const char *msg);
```

Sets the error text of the world. The text is copied. Use it inside a callback to choose the text the script sees when the callback returns `HLUA_ERROR`. A `NULL` `msg` stores an empty string. Does nothing for a `NULL` world.

Example:

A callback that refuses an action sets its own text, so the script sees a clear message instead of `callback failed`.

```c
static int deny_trade(void *ud, hlua_World *w, hlua_Script caller,
                   const hlua_Value *args, int32_t nargs,
                   hlua_Value *out, int32_t maxout, int32_t *nout) {
  (void)ud; (void)caller; (void)args; (void)nargs; (void)out; (void)maxout;
  hlua_seterror(w, "inventory is full");
  *nout = 0;
  return HLUA_ERROR;
}
```

```c
hlua_World *w = hlua_world_new();
hlua_Policy p = { HLUA_LIBS_SAFE, 0, 0, 0 };
hlua_register(w, 0, "trade", deny_trade, NULL);

const char *code = "exports.run = function()\n"
                   "  local ok, err = pcall(trade)\n"
                   "  return err\n"
                   "end";
hlua_Script s = hlua_load(w, "shop", code, strlen(code), &p);

hlua_Value out[1];
int32_t nout = 0;
hlua_call(w, s, "run", NULL, 0, out, 1, &nout);
printf("the script saw: %.*s\n", (int)out[0].len, out[0].str);

hlua_world_free(w);
```

Output:

```text
the script saw: inventory is full
```


## Script functions

### `hlua_load`

```c
hlua_Script hlua_load(hlua_World *w, const char *name, const char *code,
                      size_t len, const hlua_Policy *p);
```

Loads and runs a script. The script gets a fresh state with the libraries and limits from `p`. The chunk runs during the load, so a script's top-level code runs now. Returns the script id, or `0` on failure, with the reason in `hlua_lasterror`.

- `name` must not be empty and must be unique in the world. It is the name `scripts.<name>` uses.
- `code` is text only. Binary chunks are refused. `code` may be `NULL` only with `len == 0`.
- `p == NULL` means `{HLUA_LIBS_SAFE, 0, 0, 0}`: safe libraries, no limits.
- `libs` is applied here only. The trusted flag is described under the constants.
- Every script has a count hook, so a limit set later with `hlua_policy` takes effect.
- Every script gets an `exports` table before its code runs.
- `w == NULL` returns 0 and records no error.

Errors (examples of the text): `script name must not be empty`, `no code`, `script 'x' already loaded`, `not enough memory`, and compile or runtime errors such as `name:1: ...`. A failed load frees its state and leaves no script behind.

Load a script and keep the id. A duplicate name and a syntax error both return `0`, with the reason in `hlua_lasterror`.

```c
hlua_World *w = hlua_world_new();
hlua_Policy p = { HLUA_LIBS_SAFE, 16u << 20, 100000, 0 };
const char *code = "exports.hp = 10";
hlua_Script s = hlua_load(w, "enemy", code, strlen(code), &p);
printf("enemy has id %u\n", (unsigned)s);

// The name "enemy" is taken.
if (hlua_load(w, "enemy", "", 0, NULL) == 0)
  printf("duplicate: %s\n", hlua_lasterror(w));

// The code has a syntax error.
if (hlua_load(w, "broken", "x = = 1", 7, NULL) == 0)
  printf("syntax: %s\n", hlua_lasterror(w));

hlua_world_free(w);
```

Output:

```text
enemy has id 1
duplicate: script 'enemy' already loaded
syntax: broken:1: unexpected symbol near '='
```

Ids are never reused, and a `NULL` world returns `0` without recording an error.

```c
hlua_World *w = hlua_world_new();
hlua_Script a = hlua_load(w, "first", "", 0, NULL);
hlua_Script b = hlua_load(w, "second", "", 0, NULL);
printf("ids: %u then %u\n", (unsigned)a, (unsigned)b);

printf("NULL world: %u\n", (unsigned)hlua_load(NULL, "a", "", 0, NULL));

hlua_world_free(w);
```

Output:

```text
ids: 1 then 2
NULL world: 0
```


### `hlua_unload`

```c
int hlua_unload(hlua_World *w, hlua_Script s);
```

Unloads a script and frees its state. Returns `HLUA_OK`, or `HLUA_ERROR` for an unknown or already unloaded id, or while the script is running or still loading (`script is running`). The name becomes free again. The id is never reused. Callbacks registered for that script stop being called (see callbacks-and-refs.md). Afterwards `hlua_state` and `hlua_scriptname` return `NULL`.

Unload a script. Its id stops working, and its name can be used again with a new id.

```c
hlua_World *w = hlua_world_new();
hlua_Policy p = { HLUA_LIBS_SAFE, 0, 0, 0 };
hlua_Script s = hlua_load(w, "enemy", "", 0, &p);

printf("first unload: %s\n", hlua_unload(w, s) == HLUA_OK ? "ok" : "error");
printf("second unload: %s\n", hlua_unload(w, s) == HLUA_OK ? "ok" : "error");

hlua_Script again = hlua_load(w, "enemy", "", 0, &p);
printf("same name, new id: %s\n", again > s ? "yes" : "no");

hlua_world_free(w);
```

Output:

```text
first unload: ok
second unload: error
same name, new id: yes
```


### `hlua_scriptname`

```c
const char *hlua_scriptname(hlua_World *w, hlua_Script s);
```

Returns the name of a loaded or still-loading script, for example a callback's `caller`. Returns `NULL` for id `0`, an unknown id, an unloaded or failed script, or a `NULL` world. The pointer is **owned by the world**. It stays valid until the script is unloaded or the world is freed.

Look up a script name by id. After the script is unloaded the answer is `NULL`.

```c
hlua_World *w = hlua_world_new();
hlua_Policy p = { HLUA_LIBS_SAFE, 0, 0, 0 };
hlua_Script s = hlua_load(w, "enemy", "", 0, &p);
printf("name: %s\n", hlua_scriptname(w, s));

hlua_unload(w, s);
const char *name = hlua_scriptname(w, s);
printf("after unload: %s\n", name == NULL ? "NULL" : name);

hlua_world_free(w);
```

Output:

```text
name: enemy
after unload: NULL
```


### `hlua_policy`

```c
int hlua_policy(hlua_World *w, hlua_Script s, const hlua_Policy *p);
```

Changes a script's memory and step limits. Takes effect from the next allocation or step. `p->libs` is ignored: libraries are fixed at load. Returns `HLUA_OK`, or `HLUA_ERROR` for an unknown id or `p == NULL`. Scripts cannot call this.

Tighten the step limit of a running script. This script has no limit at first, so a long loop works. After `hlua_policy` and a tick, the same loop fails.

```c
hlua_World *w = hlua_world_new();
hlua_Policy p = { HLUA_LIBS_SAFE, 1u << 20, 0, 0 };
const char *code = "exports.work = function(n)\n"
                   "  local sum = 0\n"
                   "  for i = 1, n do sum = sum + i end\n"
                   "  return sum\n"
                   "end";
hlua_Script s = hlua_load(w, "enemy", code, strlen(code), &p);

hlua_Value n = { .type = HLUA_INTEGER, .integer = 100000 };
hlua_Value out[1];
int32_t nout = 0;
if (hlua_call(w, s, "work", &n, 1, out, 1, &nout) == HLUA_OK)
  printf("no limit: %lld\n", (long long)out[0].integer);

// Allow only 1000 steps per frame from now on.
p.steps_per_frame = 1000;
hlua_policy(w, s, &p);
hlua_world_tick(w);
if (hlua_call(w, s, "work", &n, 1, out, 1, &nout) == HLUA_ERROR)
  printf("with limit: %s\n", hlua_lasterror(w));

// A NULL policy is an error.
printf("NULL policy: %s\n", hlua_policy(w, s, NULL) == HLUA_ERROR ? "error" : "ok");

hlua_world_free(w);
```

Output:

```text
no limit: 5000050000
with limit: hlua: step budget exhausted
NULL policy: error
```


### `hlua_remove`

```c
int hlua_remove(hlua_World *w, hlua_Script s, const char *path);
```

Removes a field from a script's globals: one function such as `"os.time"` or `"print"`, or a whole library such as `"os"`. The path is walked with raw access, so metatables are not used. A missing last key is not an error. Returns `HLUA_ERROR` for an unknown id, `path == NULL`, or when a middle part is not a table, with the text `not a table: <prefix>`.

Remove `string.rep` from a script and ask the script whether it is still there.

```c
hlua_World *w = hlua_world_new();
hlua_Policy p = { HLUA_LIBS_SAFE, 0, 0, 0 };
const char *code = "exports.hasrep = function() return string.rep ~= nil end";
hlua_Script s = hlua_load(w, "enemy", code, strlen(code), &p);

hlua_Value out[1];
int32_t nout = 0;
hlua_call(w, s, "hasrep", NULL, 0, out, 1, &nout);
printf("before: %d\n", out[0].boolean);

hlua_remove(w, s, "string.rep");
hlua_call(w, s, "hasrep", NULL, 0, out, 1, &nout);
printf("after: %d\n", out[0].boolean);

hlua_world_free(w);
```

Output:

```text
before: 1
after: 0
```

A path through something that is not a table is an error.

```c
hlua_World *w = hlua_world_new();
hlua_Policy p = { HLUA_LIBS_SAFE, 0, 0, 0 };
hlua_Script s = hlua_load(w, "enemy", "", 0, &p);

if (hlua_remove(w, s, "nope.x") == HLUA_ERROR)
  printf("error: %s\n", hlua_lasterror(w));

hlua_world_free(w);
```

Output:

```text
error: not a table: nope
```

Remove one function, then the whole library it belongs to.

```c
hlua_World *w = hlua_world_new();
hlua_Policy p = { HLUA_LIBS_SAFE, 0, 0, 0 };
const char *code = "exports.has = function() return os ~= nil, os ~= nil and os.time ~= nil end";
hlua_Script s = hlua_load(w, "enemy", code, strlen(code), &p);

hlua_Value out[2];
int32_t nout = 0;

/* Remove one function. */
hlua_remove(w, s, "os.time");
hlua_call(w, s, "has", NULL, 0, out, 2, &nout);
printf("after os.time: os=%d os.time=%d\n", out[0].boolean, out[1].boolean);

/* Remove the whole library. */
hlua_remove(w, s, "os");
hlua_call(w, s, "has", NULL, 0, out, 2, &nout);
printf("after os: os=%d os.time=%d\n", out[0].boolean, out[1].boolean);

hlua_world_free(w);
```

Output:

```text
after os.time: os=1 os.time=0
after os: os=0 os.time=0
```

Removing `string` does not stop string methods such as `("x"):rep`; remove `string.rep` itself for that. See [sandboxing.md](sandboxing.md#remove-one-function-or-a-whole-library).


### `hlua_usage`

```c
int hlua_usage(hlua_World *w, hlua_Script s, uint64_t *memory,
                uint64_t *steps_this_frame);
```

Reports a script's use. `*memory` is the bytes its state holds now. `*steps_this_frame` is the steps used since the last tick, plus allocation charge not yet counted. Either output pointer may be `NULL`. Returns `HLUA_ERROR` for an unknown id.

Read the memory a script holds and the steps it used this frame. The numbers depend on the build, so the example prints only comparisons.

```c
hlua_World *w = hlua_world_new();
hlua_Policy p = { HLUA_LIBS_SAFE, 0, 0, 0 };
const char *code = "local t = {} for i = 1, 100 do t[i] = i end";
hlua_Script s = hlua_load(w, "enemy", code, strlen(code), &p);

uint64_t memory = 0, steps = 0;
hlua_usage(w, s, &memory, &steps);
printf("memory in use: %s\n", memory > 0 ? "yes" : "no");
printf("steps used this frame: %s\n", steps > 0 ? "yes" : "no");

// Either pointer may be NULL.
hlua_usage(w, s, NULL, NULL);

// An unknown id is an error.
printf("unknown id: %s\n", hlua_usage(w, 999, &memory, &steps) == HLUA_ERROR ? "error" : "ok");

hlua_world_free(w);
```

Output:

```text
memory in use: yes
steps used this frame: yes
unknown id: error
```


### `hlua_state`

```c
lua_State *hlua_state(hlua_World *w, hlua_Script s);
```

Returns the raw `lua_State` of a script, or `NULL` for an unknown or unloaded id or a `NULL` world. The state is **owned by the world**, valid until the script is unloaded or the world is freed. This is an escape hatch for game code you control: it skips every rule in this reference, including the limits and the ref rules.

Use the raw Lua state to read a global the script set. Only do this in game code you control.

```c
hlua_World *w = hlua_world_new();
hlua_Policy p = { HLUA_LIBS_SAFE, 0, 0, 0 };
const char *code = "score = 42";
hlua_Script s = hlua_load(w, "enemy", code, strlen(code), &p);

lua_State *L = hlua_state(w, s);
lua_getglobal(L, "score");
printf("score = %lld\n", (long long)lua_tointeger(L, -1));
lua_pop(L, 1);

printf("id 0: %s\n", hlua_state(w, 0) == NULL ? "NULL" : "a state");

hlua_world_free(w);
```

Output:

```text
score = 42
id 0: NULL
```


## Worked example

A complete program: a world with a resolver that refuses all loads, one loaded script, a removed global, a usage read, a failed load, and a clean shutdown.

```c
#include <stdio.h>
#include <string.h>
#include "hlua.h"

// A resolver that refuses every on-demand load.
static int deny_all(void *ud, hlua_World *w, const char *name) {
  (void)ud; (void)w; (void)name;
  return HLUA_ERROR;
}

int main(void) {
  hlua_World *w = hlua_world_new();
  if (w == NULL) return 1;
  hlua_world_resolver(w, deny_all, NULL);

  // Load one script: 16 MB of memory, 100000 steps per frame.
  hlua_Policy p = { HLUA_LIBS_SAFE, 16u << 20, 100000, 0 };
  const char *code = "exports.hp = 10";
  hlua_Script s = hlua_load(w, "enemy", code, strlen(code), &p);
  if (s == 0) {
    fprintf(stderr, "load failed: %s\n", hlua_lasterror(w));
    hlua_world_free(w);
    return 1;
  }

  // Take a function away from the script, then read its usage.
  if (hlua_remove(w, s, "string.rep") != HLUA_OK) return 1;

  uint64_t memory = 0, steps = 0;
  if (hlua_usage(w, s, &memory, &steps) != HLUA_OK) return 1;
  printf("memory used: %s\n", memory > 0 ? "yes" : "no");

  // A failed load reports its reason.
  if (hlua_load(w, "broken", "x = = 1", 7, NULL) == 0)
    printf("error: %s\n", hlua_lasterror(w));

  // Start of the next frame, then a clean shutdown.
  hlua_world_tick(w);
  if (hlua_unload(w, s) != HLUA_OK) return 1;
  hlua_world_free(w);
  return 0;
}
```

Output:

```text
memory used: yes
error: broken:1: unexpected symbol near '='
```

## Calls

Calls into a script, or into a function value the game holds. Arguments and results are `hlua_Value` arrays. The examples use the same includes as above.

Rules for every call on this page:

- A string result is valid until the next `hlua_call`, `hlua_callref`, `hlua_table_get` or `hlua_table_next` at the same nesting level. Copy it to keep it.
- Every table or function value you receive is a new ref. Release each one once.
- Refs you pass in stay yours.

### `hlua_call`

```c
int hlua_call(hlua_World *w, hlua_Script s, const char *exportname,
              const hlua_Value *args, int32_t nargs,
              hlua_Value *out, int32_t maxout, int32_t *nout);
```

Calls `exports[exportname]` in script `s`. The export is read raw from the script's `exports` table and must be a function. Up to `maxout` results are written to `out`, and `*nout` is set to the number written. Results past `maxout` are dropped without an error. `*nout` is 0 on entry and on error. `out` may be `NULL` when `maxout` is 0, and `nout` may be `NULL`.

There is no fixed cap on `nargs`; the Lua stack is the limit. `HLUA_MAXARGS` (32) applies to callback arguments only, see [Callbacks](#callbacks).

Returns `HLUA_OK` or `HLUA_ERROR`. On error, `hlua_lasterror(w)` gives the text: `unknown script`, `no export name`, `no export 'x'`, `export 'x' is not a function`, `invalid arguments` (negative `nargs` or `maxout`, `NULL` args with `nargs > 0`, or `NULL` out with `maxout > 0`), or the error the script raised, which may start with a position such as `e:2: boom`. A value that cannot cross into the host, such as a thread, fails the call with `hlua: cannot pass a thread value`. Tables are copied when they cross, so a thread nested inside a returned table fails the call the same way.

Call an export with two integer arguments and read one integer result.

```c
hlua_World *w = hlua_world_new();
hlua_Policy p = { HLUA_LIBS_SAFE, 0, 0, 0 };
const char *code = "exports.damage = function(base, bonus) return base + bonus end";
hlua_Script s = hlua_load(w, "combat", code, strlen(code), &p);

hlua_Value args[2] = {
  { .type = HLUA_INTEGER, .integer = 30 },
  { .type = HLUA_INTEGER, .integer = 12 },
};
hlua_Value out[1];
int32_t nout = 0;
if (hlua_call(w, s, "damage", args, 2, out, 1, &nout) == HLUA_OK)
  printf("damage = %lld (%d result)\n", (long long)out[0].integer, (int)nout);

hlua_world_free(w);
```

Output:

```text
damage = 42 (1 result)
```

A function can return several values. Results past `maxout` are dropped without an error, and `nout` says how many were written.

```c
hlua_World *w = hlua_world_new();
hlua_Policy p = { HLUA_LIBS_SAFE, 0, 0, 0 };
const char *code = "exports.stats = function() return 100, 25, 7 end";
hlua_Script s = hlua_load(w, "player", code, strlen(code), &p);

// Room for only two of the three results.
hlua_Value out[2];
int32_t nout = 0;
hlua_call(w, s, "stats", NULL, 0, out, 2, &nout);
printf("results: %d\n", (int)nout);
printf("hp = %lld, mana = %lld\n", (long long)out[0].integer, (long long)out[1].integer);

hlua_world_free(w);
```

Output:

```text
results: 2
hp = 100, mana = 25
```

A string is passed with its length, so it may contain a NUL byte. The length is what counts.

```c
hlua_World *w = hlua_world_new();
hlua_Policy p = { HLUA_LIBS_SAFE, 0, 0, 0 };
const char *code = "exports.echo = function(s) return s, #s end";
hlua_Script s = hlua_load(w, "chat", code, strlen(code), &p);

hlua_Value msg = { .type = HLUA_STRING, .str = "a\0b", .len = 3 };
hlua_Value out[2];
int32_t nout = 0;
hlua_call(w, s, "echo", &msg, 1, out, 2, &nout);
printf("returned %d bytes, Lua length %lld\n", (int)out[0].len, (long long)out[1].integer);

hlua_world_free(w);
```

Output:

```text
returned 3 bytes, Lua length 3
```

A missing export, an error raised by the script, and a value that cannot cross into the host each return `HLUA_ERROR`. `nout` is 0 after an error.

```c
hlua_World *w = hlua_world_new();
hlua_Policy p = { HLUA_LIBS_SAFE, 0, 0, 0 };
const char *code = "exports.crash = function() error('out of mana') end\n"
                   "exports.thread = function() return coroutine.create(print) end";
hlua_Script s = hlua_load(w, "mage", code, strlen(code), &p);

hlua_Value out[1];
int32_t nout = 0;
if (hlua_call(w, s, "nope", NULL, 0, out, 1, &nout) == HLUA_ERROR)
  printf("missing: %s (nout=%d)\n", hlua_lasterror(w), (int)nout);
if (hlua_call(w, s, "crash", NULL, 0, out, 1, &nout) == HLUA_ERROR)
  printf("raised: %s\n", hlua_lasterror(w));
if (hlua_call(w, s, "thread", NULL, 0, out, 1, &nout) == HLUA_ERROR)
  printf("thread: %s\n", hlua_lasterror(w));

hlua_world_free(w);
```

Output:

```text
missing: no export 'nope' (nout=0)
raised: mage:1: out of mana
thread: hlua: cannot pass a thread value
```


### `hlua_callref`

```c
int hlua_callref(hlua_World *w, hlua_Ref fn,
                 const hlua_Value *args, int32_t nargs,
                 hlua_Value *out, int32_t maxout, int32_t *nout);
```

Calls a function value the game holds: a ref from a `HLUA_FUNCTION` result or argument. Arguments, results and errors work as in `hlua_call`. The function runs in the script that owns it, and that script's step and memory limits apply. Passing `0`, or a ref that is not a function, returns `HLUA_ERROR` with `hlua: not a function` as the last error. The ref stays yours after the call; release it when you are done.

An export returns a function. Keep its ref and call it later with `hlua_callref`.

```c
hlua_World *w = hlua_world_new();
hlua_Policy p = { HLUA_LIBS_SAFE, 0, 0, 0 };
const char *code = "exports.makeAdder = function(bonus)\n"
                   "  return function(n) return n + bonus end\n"
                   "end";
hlua_Script s = hlua_load(w, "buffs", code, strlen(code), &p);

hlua_Value bonus = { .type = HLUA_INTEGER, .integer = 5 };
hlua_Value out[1];
int32_t nout = 0;
hlua_call(w, s, "makeAdder", &bonus, 1, out, 1, &nout);
hlua_Ref add = out[0].ref;

hlua_Value n = { .type = HLUA_INTEGER, .integer = 10 };
hlua_callref(w, add, &n, 1, out, 1, &nout);
printf("add(10) = %lld\n", (long long)out[0].integer);

hlua_release(w, add);
hlua_world_free(w);
```

Output:

```text
add(10) = 15
```

The function runs under the step budget of the script that owns it.

```c
hlua_World *w = hlua_world_new();
hlua_Policy p = { HLUA_LIBS_SAFE, 0, 100000, 0 };
const char *code = "exports.make = function()\n"
                   "  return function(n)\n"
                   "    local sum = 0\n"
                   "    for i = 1, n do sum = sum + i end\n"
                   "    return sum\n"
                   "  end\n"
                   "end";
hlua_Script s = hlua_load(w, "timer", code, strlen(code), &p);

hlua_Value out[1];
int32_t nout = 0;
hlua_call(w, s, "make", NULL, 0, out, 1, &nout);
hlua_Ref sum = out[0].ref;

hlua_Value n = { .type = HLUA_INTEGER, .integer = 1000000000 };
if (hlua_callref(w, sum, &n, 1, out, 1, &nout) == HLUA_ERROR)
  printf("error: %s\n", hlua_lasterror(w));

hlua_release(w, sum);
hlua_world_free(w);
```

Output:

```text
error: hlua: step budget exhausted
```

Ref `0`, or a ref that is not a function, is an error.

```c
hlua_World *w = hlua_world_new();
int32_t nout = 0;

if (hlua_callref(w, 0, NULL, 0, NULL, 0, &nout) == HLUA_ERROR)
  printf("error: %s\n", hlua_lasterror(w));

hlua_world_free(w);
```

Output:

```text
error: hlua: not a function
```


## Tables and refs

A table or function crosses the boundary as a ref: a `hlua_Ref` handle to a value the world holds. `0` means none. The table functions use raw access (`lua_rawget`, `lua_rawset`, `lua_next`, `lua_rawlen`), so `__index`, `__newindex` and `__len` are never called. Strings you pass in are copied into Lua.

### `hlua_table_new`

```c
hlua_Ref hlua_table_new(hlua_World *w);
```

Creates an empty table in the world and returns a ref to it. Returns `0` for a `NULL` world or when the table cannot be created. The table lives until you release the ref.

Create a table, store an item name in it, read the name back, and release the ref.

```c
hlua_World *w = hlua_world_new();
hlua_Ref item = hlua_table_new(w);

hlua_Value key = { .type = HLUA_STRING, .str = "name", .len = 4 };
hlua_Value name = { .type = HLUA_STRING, .str = "sword", .len = 5 };
hlua_table_set(w, item, &key, &name);

hlua_Value got;
hlua_table_get(w, item, &key, &got);
printf("name = %.*s\n", (int)got.len, got.str);

// A key that was never set reads as nil.
hlua_Value other = { .type = HLUA_STRING, .str = "damage", .len = 6 };
hlua_table_get(w, item, &other, &got);
printf("damage is nil: %d\n", got.type == HLUA_NIL);

hlua_release(w, item);
hlua_world_free(w);
```

Output:

```text
name = sword
damage is nil: 1
```


### `hlua_table_get`

```c
int hlua_table_get(hlua_World *w, hlua_Ref t, const hlua_Value *key, hlua_Value *out);
```

Reads `t[key]` with raw access into `*out`. A missing key gives `HLUA_NIL`. Returns `HLUA_OK`, or `HLUA_ERROR` with `hlua: not a table` when `t` is not a table ref, or `invalid arguments` when `key` or `out` is `NULL`. A string value is valid until the next get, call or next at this level. A table or function value is a new ref to release.

A script returns an item table. Read one field, then a key that does not exist.

```c
hlua_World *w = hlua_world_new();
hlua_Policy p = { HLUA_LIBS_SAFE, 0, 0, 0 };
const char *code = "exports.item = function() return { name = 'axe', damage = 7 } end";
hlua_Script s = hlua_load(w, "items", code, strlen(code), &p);

hlua_Value out[1];
int32_t nout = 0;
hlua_call(w, s, "item", NULL, 0, out, 1, &nout);
hlua_Ref item = out[0].ref;

hlua_Value key = { .type = HLUA_STRING, .str = "damage", .len = 6 };
hlua_Value got;
hlua_table_get(w, item, &key, &got);
printf("damage = %lld\n", (long long)got.integer);

hlua_Value missing = { .type = HLUA_STRING, .str = "armor", .len = 5 };
hlua_table_get(w, item, &missing, &got);
printf("armor is nil: %d\n", got.type == HLUA_NIL);

hlua_release(w, item);
hlua_world_free(w);
```

Output:

```text
damage = 7
armor is nil: 1
```


### `hlua_table_set`

```c
int hlua_table_set(hlua_World *w, hlua_Ref t, const hlua_Value *key, const hlua_Value *val);
```

Sets `t[key] = val` with raw access. Setting `val` to nil removes the key. Returns `HLUA_OK`, or `HLUA_ERROR` with: `table index is nil` or `table index is NaN` (Lua's own messages, for a bad key), `invalid arguments` for a `NULL` key or value, or `hlua: not a table` for a bad ref. A table or function `val` stays yours. The table keeps the value alive, so you may release your ref after the call.

Set a field, overwrite it, then remove it by setting nil.

```c
hlua_World *w = hlua_world_new();
hlua_Ref item = hlua_table_new(w);
hlua_Value key = { .type = HLUA_STRING, .str = "durability", .len = 10 };
hlua_Value value = { .type = HLUA_INTEGER, .integer = 100 };
hlua_Value got;

hlua_table_set(w, item, &key, &value);
hlua_table_get(w, item, &key, &got);
printf("set: %lld\n", (long long)got.integer);

value.integer = 90;
hlua_table_set(w, item, &key, &value);
hlua_table_get(w, item, &key, &got);
printf("overwritten: %lld\n", (long long)got.integer);

hlua_Value nil = { .type = HLUA_NIL };
hlua_table_set(w, item, &key, &nil);
hlua_table_get(w, item, &key, &got);
printf("removed: %d\n", got.type == HLUA_NIL);

hlua_release(w, item);
hlua_world_free(w);
```

Output:

```text
set: 100
overwritten: 90
removed: 1
```

A nil key is refused with Lua's own message.

```c
hlua_World *w = hlua_world_new();
hlua_Ref item = hlua_table_new(w);
hlua_Value nil = { .type = HLUA_NIL };
hlua_Value value = { .type = HLUA_INTEGER, .integer = 1 };

if (hlua_table_set(w, item, &nil, &value) == HLUA_ERROR)
  printf("error: %s\n", hlua_lasterror(w));

hlua_release(w, item);
hlua_world_free(w);
```

Output:

```text
error: table index is nil
```


### `hlua_table_next`

```c
int hlua_table_next(hlua_World *w, hlua_Ref t, hlua_Value *key, hlua_Value *val);
```

Walks a table. Start with `key->type == HLUA_NIL`. Each call that returns 1 writes the next pair to `*key` and `*val`; pass the key back in to get the next pair. Returns 1 for a pair, 0 when the walk is over (`val` is then nil and `key` is unchanged), or -1 on error (`hlua: not a table`, `invalid arguments`). The order is Lua's `next` order and is not defined.

Refs: each table or function key or value is a new ref. Release a value once you have used it, since the next call overwrites it. A table or function key is still needed by the next call, so release it after that call returns. When the walk returns 0, the last key still holds a ref, so release it then. The second example below does this.

Walk a list of integer keys. Integer keys and values need no release. Start with a nil key and stop when the call returns something other than 1.

```c
hlua_World *w = hlua_world_new();
hlua_Policy p = { HLUA_LIBS_SAFE, 0, 0, 0 };
const char *code = "exports.prices = function() return { 10, 20, 30 } end";
hlua_Script s = hlua_load(w, "shop", code, strlen(code), &p);

hlua_Value out[1];
int32_t nout = 0;
hlua_call(w, s, "prices", NULL, 0, out, 1, &nout);
hlua_Ref prices = out[0].ref;

// A nil key starts the walk.
hlua_Value key = { .type = HLUA_NIL }, val;
int64_t total = 0;
int count = 0;
while (hlua_table_next(w, prices, &key, &val) == 1) {
  total += val.integer;
  count++;
}
printf("%d prices, total %lld\n", count, (long long)total);

hlua_release(w, prices);
hlua_world_free(w);
```

Output:

```text
3 prices, total 60
```

When the keys are tables, each key is a ref. Release it after the next call has used it. The walk may visit the pairs in any order.

```c
hlua_World *w = hlua_world_new();
hlua_Policy p = { HLUA_LIBS_SAFE, 0, 0, 0 };
const char *code = "exports.owners = function() return { [{}] = 'axe', [{}] = 'bow' } end";
hlua_Script s = hlua_load(w, "owners", code, strlen(code), &p);

hlua_Value out[1];
int32_t nout = 0;
hlua_call(w, s, "owners", NULL, 0, out, 1, &nout);
hlua_Ref owners = out[0].ref;

hlua_Value key = { .type = HLUA_NIL }, val;
int count = 0, r;
for (;;) {
  hlua_Ref prev = key.type == HLUA_TABLE ? key.ref : 0;
  r = hlua_table_next(w, owners, &key, &val);

  // The walk needed the previous key until now.
  if (prev) hlua_release(w, prev);
  if (r != 1) break;
  count++;
}
printf("%d pairs, walk ended with %d\n", count, r);

hlua_release(w, owners);
hlua_world_free(w);
```

Output:

```text
2 pairs, walk ended with 0
```


### `hlua_table_len`

```c
int hlua_table_len(hlua_World *w, hlua_Ref t, uint64_t *len);
```

Writes the raw length of table `t` to `*len`. `__len` is not called. Returns `HLUA_OK`, or `HLUA_ERROR` with `hlua: not a table` for a bad ref, or `invalid arguments` for a `NULL` `len`.

Build a table with three entries and read its raw length. A bad ref is an error.

```c
hlua_World *w = hlua_world_new();
hlua_Ref list = hlua_table_new(w);

for (int64_t i = 1; i <= 3; i++) {
  hlua_Value key = { .type = HLUA_INTEGER, .integer = i };
  hlua_Value value = { .type = HLUA_INTEGER, .integer = i * 10 };
  hlua_table_set(w, list, &key, &value);
}

uint64_t len = 0;
hlua_table_len(w, list, &len);
printf("length = %llu\n", (unsigned long long)len);

if (hlua_table_len(w, 0, &len) == HLUA_ERROR)
  printf("error: %s\n", hlua_lasterror(w));

hlua_release(w, list);
hlua_world_free(w);
```

Output:

```text
length = 3
error: hlua: not a table
```


### `hlua_release`

```c
void hlua_release(hlua_World *w, hlua_Ref r);
```

Releases a ref. After this the ref must not be used. Releasing the same ref twice is undefined. A `NULL` world or ref `0` does nothing. The value becomes collectable once nothing else holds it. The examples above release their refs.

Release a ref when you are done with it, and do not use it afterwards. Releasing `0` does nothing.

```c
hlua_World *w = hlua_world_new();
hlua_Ref item = hlua_table_new(w);
printf("ref is valid: %d\n", item != 0);

hlua_release(w, item);
hlua_release(w, 0);
printf("released\n");

hlua_world_free(w);
```

Output:

```text
ref is valid: 1
released
```


## Callbacks

A callback is a C function that a script calls by name. `hlua_register` makes one a global of a script, or of every script when the scope is `0`. A script's own callback hides a global of the same name in that script. A callback runs inside the script's call and may call any `hlua_*` function. The callback contract and the patterns for keeping refs are in [callbacks-and-refs.md](callbacks-and-refs.md).

### `hlua_register`

```c
int hlua_register(hlua_World *w, hlua_Script s, const char *name,
                  hlua_Callback f, void *ud);
```

Makes `name` a global function of script `s`, or of every loaded script and every later load when `s` is `0`. Calls go to `f(ud, w, caller, args, nargs, out, maxout, nout)`, where `caller` is the id of the calling script. Registering a name again replaces the old callback.

`name` must be non-empty and must not contain a `.`; otherwise the error is `callback name must be a plain global name`.

All-or-nothing: returns `HLUA_ERROR` for an unknown `s` or a `NULL` `f` (`unknown script or no callback`), a bad name, a memory failure, or a failed install. Invalid arguments leave any old callback of the same (s, name) in place. A later failure (memory or install) removes it too, and then `f` is never called, so you may free `ud`.

Arguments: `args` is valid until `f` returns. At most 32 arrive (`HLUA_MAXARGS`). With more, the script fails with `hlua: too many callback arguments` and `f` is not called. A table or function argument is a new ref: release it when done.

Results: `f` writes at most `maxout` (16) values to `out` and sets `*nout`. A count above 16 fails the script with `hlua: callback returned N results`. Result strings are copied as soon as `f` returns. Result refs stay yours.

Return `HLUA_ERROR` to raise an error in the calling script. The text is the one this callback last set with `hlua_seterror`, or `callback failed` if it set none. Errors from nested `hlua_*` calls do not reach the script.

A callback that reads only `config.txt` and refuses any other file, with a message the script can see.

```c
static int safe_read(void *ud, hlua_World *w, hlua_Script caller,
                   const hlua_Value *args, int32_t nargs,
                   hlua_Value *out, int32_t maxout, int32_t *nout) {
  (void)ud; (void)caller; (void)maxout;
  if (nargs != 1 || args[0].type != HLUA_STRING ||
      args[0].len != 10 || memcmp(args[0].str, "config.txt", 10) != 0) {
    hlua_seterror(w, "access denied");
    return HLUA_ERROR;
  }

  out[0] = (hlua_Value){ .type = HLUA_STRING, .str = "volume=7", .len = 8 };
  *nout = 1;
  return HLUA_OK;
}
```

Register it for one script. The script tries a forbidden file inside `pcall`, then the allowed one.

```c
hlua_World *w = hlua_world_new();
hlua_Policy p = { HLUA_LIBS_SAFE, 0, 0, 0 };
const char *code = "exports.run = function()\n"
                   "  local ok, err = pcall(readFile, 'secret.txt')\n"
                   "  return readFile('config.txt'), err\n"
                   "end";
hlua_Script s = hlua_load(w, "reader", code, strlen(code), &p);
hlua_register(w, s, "readFile", safe_read, NULL);

hlua_Value out[2];
int32_t nout = 0;
hlua_call(w, s, "run", NULL, 0, out, 2, &nout);
printf("config: %.*s\n", (int)out[0].len, out[0].str);
printf("secret: %.*s\n", (int)out[1].len, out[1].str);

hlua_world_free(w);
```

Output:

```text
config: volume=7
secret: access denied
```

A name with a dot is refused.

```c
hlua_World *w = hlua_world_new();

if (hlua_register(w, 0, "bad.name", safe_read, NULL) == HLUA_ERROR)
  printf("error: %s\n", hlua_lasterror(w));

hlua_world_free(w);
```

Output:

```text
error: callback name must be a plain global name
```


### `hlua_unregister`

```c
int hlua_unregister(hlua_World *w, hlua_Script s, const char *name);
```

Removes callback `name` in scope `s`: `0` means the global, any other `s` means that script's own callback. Returns `HLUA_ERROR` with `no callback named 'name'` when none is live, `unknown script` for an unknown `s`, or `no callback name` for a `NULL` name.

Removing a global takes it out of every script that still has it installed. Removing a script's own callback brings back the live global of the same name in that script, if there is one.

Lifetime: once `hlua_unregister` returns, hlua never starts a new call of the old `f` and `ud`. A call that is already running finishes, so free `ud` only when you are not inside that callback. A script that kept a copy of the function raises `hlua: callback 'name' was unregistered` when it calls the copy.

A callback `hello` that returns the integer 42.

```c
static int hello(void *ud, hlua_World *w, hlua_Script caller,
                   const hlua_Value *args, int32_t nargs,
                   hlua_Value *out, int32_t maxout, int32_t *nout) {
  (void)ud; (void)w; (void)caller; (void)args; (void)nargs; (void)maxout;
  out[0] = (hlua_Value){ .type = HLUA_INTEGER, .integer = 42 };
  *nout = 1;
  return HLUA_OK;
}
```

Register `hello` as a global. One script keeps a copy of it in `kept`; another call looks it up fresh. After `hlua_unregister`, the fresh lookup fails, and the old copy raises its own error.

```c
hlua_World *w = hlua_world_new();
hlua_Policy p = { HLUA_LIBS_SAFE, 0, 0, 0 };
hlua_register(w, 0, "hello", hello, NULL);

const char *code = "local kept = hello\n"
                   "exports.kept = function() return kept() end\n"
                   "exports.fresh = function() return hello() end";
hlua_Script s = hlua_load(w, "npc", code, strlen(code), &p);

hlua_Value out[1];
int32_t nout = 0;
hlua_call(w, s, "fresh", NULL, 0, out, 1, &nout);
printf("fresh = %lld\n", (long long)out[0].integer);

hlua_unregister(w, 0, "hello");
if (hlua_unregister(w, 0, "hello") == HLUA_ERROR)
  printf("second unregister: %s\n", hlua_lasterror(w));

if (hlua_call(w, s, "kept", NULL, 0, out, 1, &nout) == HLUA_ERROR)
  printf("kept copy: %s\n", hlua_lasterror(w));
if (hlua_call(w, s, "fresh", NULL, 0, out, 1, &nout) == HLUA_ERROR)
  printf("fresh lookup: %s\n", hlua_lasterror(w));

hlua_world_free(w);
```

Output:

```text
fresh = 42
second unregister: no callback named 'hello'
kept copy: npc:2: hlua: callback 'hello' was unregistered
fresh lookup: npc:3: attempt to call a nil value (global 'hello')
```

