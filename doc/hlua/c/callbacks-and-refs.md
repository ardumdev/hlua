# Host callbacks, strings and refs

This page covers how the host gives scripts functions with `hlua_register`, the exact contract a callback must follow, and how long strings and table or function refs stay valid on the host side. The examples were compiled and run, and the output shown is what they print.

See also: [Getting started](getting-started.md), [API reference](api-reference.md), [Sandboxing](sandboxing.md), [Exports and resolver](exports-and-resolver.md), [Errors](errors.md).

## Registering a callback

```c
int hlua_register(hlua_World *w, hlua_Script s, const char *name, hlua_Callback f, void *ud);
int hlua_unregister(hlua_World *w, hlua_Script s, const char *name);
```

- `name` is a plain global name: no dots, not empty. A dotted or empty name returns `HLUA_ERROR`.
- `s == 0` registers a global callback. It is installed in every loaded script and in every script loaded later.
- `s` set to a script id registers a callback for that script only. A per-script callback hides a global one of the same name in that script. When the per-script callback is removed, the live global one comes back.
- Registering a name again in the same scope replaces the old callback.
- The call is all-or-nothing. On `HLUA_ERROR` the new `f` is never called, and an old callback of the same scope and name is killed too. After `HLUA_ERROR` the host may free `f` and `ud`.
- `hlua_register` with a NULL `f`, an unknown script id, or no memory returns `HLUA_ERROR`.
- `hlua_unregister` kills the callback named `name` in scope `s`. It returns `HLUA_ERROR` if there is no live one.

## The callback contract

```c
typedef int (*hlua_Callback)(void *ud, hlua_World *w, hlua_Script caller,
                             const hlua_Value *args, int32_t nargs,
                             hlua_Value *out, int32_t maxout, int32_t *nout);
```

- `ud` is the pointer you passed to `hlua_register`. `caller` is the script that called the function.
- `args` holds at most 32 values. More than 32 raises `hlua: too many callback arguments` in the script.
- String arguments are valid until the callback returns. Copy them to keep them.
- Every TABLE, FUNCTION or THREAD argument is a new ref. Release it with `hlua_release`, or keep it (see [pattern 3](#3-keep-a-script-function-as-an-event-handler)).
- Write at most `maxout` results (16) to `out` and set `*nout`. A count above 16 raises `hlua: callback returned N results` in the script.
- Result strings are copied right after the callback returns, before any script code or other callback runs. The game may free them after that, for example when its next callback starts.
- Result refs stay yours. The script gets its own copy of the value, but the ref is still yours to release.
- Return `HLUA_OK` for success. Return `HLUA_ERROR` to raise an error in the calling script. The script sees the text the callback set with `hlua_seterror`, or `callback failed` if it set none.
- Errors from failing `hlua_*` calls inside the callback never reach the script. Text set by nested callbacks does not either. To forward one, pass it to `hlua_seterror`.
- A callback may call any `hlua_*` function, including `hlua_call` into another script.
- Never let an exception or panic escape the callback. Unwinding through hlua is undefined behaviour.
- A world is single-threaded. Use it from one thread at a time.
- Nested callbacks share the depth limit with proxies. Past the limit the script sees `hlua: call depth exceeded`.

## Errors raised by a callback

| You do | The script sees |
|---|---|
| return `HLUA_ERROR` after `hlua_seterror(w, "x and y must be 0..100")` | `x and y must be 0..100` |
| return `HLUA_ERROR` without `hlua_seterror` | `callback failed` |
| more than 32 arguments | `<chunk>:<line>: hlua: too many callback arguments` |
| `*nout` is 17 | `<chunk>:<line>: hlua: callback returned 17 results` |
| call a callback after it was unregistered | `<chunk>:<line>: hlua: callback 'ping' was unregistered` |

Texts set with `hlua_seterror` and `callback failed` reach the script as-is. Errors that hlua raises itself are prefixed with the script name and line, as in Lua's own error messages. `hlua_lasterror` on the host shows the same text the script saw.

## Unregister and what saved copies see

Once `hlua_unregister` returns, `hlua_register` has replaced the callback, or the owning script was unloaded, hlua never starts a new call of the old `f` or `ud`. A call that is already running finishes. Free `ud` only when you are not inside that callback.

A script can keep a copy of a callback in a variable. That copy stays in the script, but calling it raises `hlua: callback '<name>' was unregistered` and never reaches `f`.

## Lifetime cheat sheet

| Thing | Valid until | Who frees it |
|---|---|---|
| Callback argument string (`args[i].str`) | the callback returns | hlua (copy it to keep it) |
| Callback argument TABLE, FUNCTION or THREAD ref | you call `hlua_release` | you |
| Callback result string (`out[i].str`) | copied right after the callback returns, before any script code runs | you, once hlua has copied it |
| Callback result TABLE, FUNCTION or THREAD ref | the callback returns and the script gets its copy; release it after the `hlua_call` that triggered it returns | you |
| String result of `hlua_call`, `hlua_callref`, `hlua_table_get`, `hlua_table_next` | the next such call at the same nesting level | the world (copy it to keep it) |
| TABLE, FUNCTION or THREAD result of `hlua_call`, `hlua_callref`, `hlua_table_get`, `hlua_table_next`, `hlua_table_new` | you call `hlua_release` | you |
| Ref you pass in (`hlua_table_set`, `hlua_callref` and so on) | you call `hlua_release` | you |
| `hlua_lasterror` text | the next call on that world | the world |
| `hlua_scriptname` text | the script is unloaded or the world is freed | the world |
| `ud` of a callback | after `hlua_unregister` or a replacing `hlua_register` returns, and not inside the callback | you |

Releasing a ref twice does nothing, and neither does `hlua_release(w, 0)`. Using a released ref fails with `hlua: invalid or released reference`. `hlua_liverefs(w)` counts the refs handed out and not yet released; compare it before and after a stretch of code to find a leak. A ref is only valid in the world that made it (`hlua: value belongs to another world`). A callback may return `HLUA_YIELD` to make the calling coroutine wait; see [coroutines-and-threads.md](coroutines-and-threads.md).

## Patterns

Each pattern is a callback plus a small script that uses it, with the output it prints. Every pattern marked **Test:** is compiled and run by the test suite, as the body of a function after the setup block below. In every snippet `w` is a world from `hlua_world_new()`. The two helpers in the setup block load a script and call an export with no arguments, printing the string it returns or the error.

**Setup:** used by every C example on this page

```c
#include <stdio.h>
#include <string.h>
#include "hlua.h"

static hlua_World *w;
static void docex_begin(void) { w = hlua_world_new(); }
static void docex_end(void) { hlua_world_free(w); }

/* Loads a script and returns its id, or 0 on failure. */
static hlua_Script load_script(hlua_World *w, const char *name, const char *code,
                               const hlua_Policy *policy) {
  return hlua_load(w, name, code, strlen(code), policy);
}

/* Calls an export with no arguments and prints the string it returns, or the error. */
static void call_text(hlua_World *w, hlua_Script s, const char *name) {
  hlua_Value out[1];
  int32_t n = 0;

  if (hlua_call(w, s, name, NULL, 0, out, 1, &n) != HLUA_OK)
    printf("%s -> error: %s\n", name, hlua_lasterror(w));
  else if (n == 1 && out[0].type == HLUA_STRING)
    printf("%s -> %.*s\n", name, (int)out[0].len, out[0].str);
  else
    printf("%s -> ok\n", name);
}
```

### 1. A validated host API

Check every argument and fail with `hlua_seterror`. The script catches the text with `pcall`; an uncaught error would end the call and the host would read the same text from `hlua_lasterror`.

```c
static int is_str(const hlua_Value *v, const char *s) {
  return v->type == HLUA_STRING && v->len == strlen(s) && memcmp(v->str, s, v->len) == 0;
}

static int spawned = 0;

static int spawn(void *ud, hlua_World *w, hlua_Script caller,
                 const hlua_Value *args, int32_t nargs,
                 hlua_Value *out, int32_t maxout, int32_t *nout) {
  (void)ud; (void)caller; (void)out; (void)maxout;
  *nout = 0;

  if (nargs != 3) {
    hlua_seterror(w, "spawn expects (kind, x, y)");
    return HLUA_ERROR;
  }
  if (!is_str(&args[0], "orc") && !is_str(&args[0], "elf")) {
    hlua_seterror(w, "unknown kind");
    return HLUA_ERROR;
  }
  if (args[1].type != HLUA_INTEGER || args[2].type != HLUA_INTEGER) {
    hlua_seterror(w, "x and y must be integers");
    return HLUA_ERROR;
  }
  if (args[1].integer < 0 || args[1].integer > 100 ||
      args[2].integer < 0 || args[2].integer > 100) {
    hlua_seterror(w, "x and y must be 0..100");
    return HLUA_ERROR;
  }

  spawned++;
  return HLUA_OK;
}
```

The script tries a bad kind, a bad position and a good call:

**Test:** `doc_example_c_callbacks_validated_api`

```c
const char *code =
  "exports.badKind = function()\n"
  "  local ok, err = pcall(spawn, 'dragon', 1, 1)\n"
  "  return err\n"
  "end\n"
  "exports.badRange = function()\n"
  "  local ok, err = pcall(spawn, 'elf', 500, 1)\n"
  "  return err\n"
  "end\n"
  "exports.good = function()\n"
  "  spawn('orc', 5, 5)\n"
  "  return 'spawned'\n"
  "end\n";

hlua_register(w, 0, "spawn", spawn, NULL);
hlua_Script s = load_script(w, "enemy", code, NULL);

call_text(w, s, "badKind");
call_text(w, s, "badRange");
call_text(w, s, "good");
printf("enemies spawned: %d\n", spawned);
```

Output:

```text
badKind -> unknown kind
badRange -> x and y must be 0..100
good -> spawned
enemies spawned: 1
```

### 2. Returning a table to the script

The host creates the table and returns its ref. The script gets its own copy, so the host can release the ref once the call that triggered the callback has returned.

```c
static hlua_Ref stats_ref;

static int get_stats(void *ud, hlua_World *w, hlua_Script caller,
                     const hlua_Value *args, int32_t nargs,
                     hlua_Value *out, int32_t maxout, int32_t *nout) {
  hlua_Value key = {0}, value = {0};
  (void)ud; (void)caller; (void)args; (void)nargs; (void)maxout;

  stats_ref = hlua_table_new(w);
  key.type = HLUA_STRING;
  key.str = "hp";
  key.len = 2;
  value.type = HLUA_INTEGER;
  value.integer = 30;
  if (!stats_ref || hlua_table_set(w, stats_ref, &key, &value) != HLUA_OK)
    return HLUA_ERROR;

  out[0].type = HLUA_TABLE;
  out[0].ref = stats_ref;
  *nout = 1;
  return HLUA_OK;
}
```

**Test:** `doc_example_c_callbacks_stats_table`

```c
const char *code =
  "exports.hp = function()\n"
  "  return 'hp: ' .. getStats().hp\n"
  "end\n";

hlua_register(w, 0, "getStats", get_stats, NULL);
hlua_Script s = load_script(w, "player", code, NULL);

call_text(w, s, "hp");

/* The script already has its own copy, so the host can release the ref. */
hlua_release(w, stats_ref);
```

Output:

```text
hp -> hp: 30
```

### 3. Keep a script function as an event handler

A FUNCTION argument is a new ref. Keep it if the host will call it later, and release it when you replace or drop it.

```c
static hlua_Ref handler_ref;

static int on_event(void *ud, hlua_World *w, hlua_Script caller,
                    const hlua_Value *args, int32_t nargs,
                    hlua_Value *out, int32_t maxout, int32_t *nout) {
  (void)ud; (void)caller; (void)out; (void)maxout;
  *nout = 0;

  if (nargs != 1 || args[0].type != HLUA_FUNCTION) {
    hlua_seterror(w, "onEvent expects a function");
    return HLUA_ERROR;
  }

  /* Drop the old handler, keep the new ref until the host is done with it. */
  if (handler_ref) hlua_release(w, handler_ref);
  handler_ref = args[0].ref;
  return HLUA_OK;
}
```

The script registers a handler. Later the host calls it with `hlua_callref` and releases it. A script that passes a non-function gets `onEvent expects a function`.

**Test:** `doc_example_c_callbacks_handler_ref`

```c
const char *code =
  "exports.setup = function()\n"
  "  onEvent(function(damage) return damage * 2 end)\n"
  "end\n"
  "exports.bad = function()\n"
  "  local ok, err = pcall(onEvent, 'not a function')\n"
  "  return err\n"
  "end\n";

hlua_register(w, 0, "onEvent", on_event, NULL);
hlua_Script s = load_script(w, "enemy", code, NULL);

call_text(w, s, "setup");
call_text(w, s, "bad");

/* Later, for example when the player hits the enemy, the host calls the handler. */
hlua_Value arg = {0}, result[1];
int32_t n = 0;
arg.type = HLUA_INTEGER;
arg.integer = 21;
if (hlua_callref(w, handler_ref, &arg, 1, result, 1, &n) == HLUA_OK)
  printf("handler(21) = %lld\n", (long long)result[0].integer);

hlua_release(w, handler_ref);
handler_ref = 0;
```

Output:

```text
setup -> ok
bad -> onEvent expects a function
handler(21) = 42
```

### 4. A caller-aware callback

`caller` is the script that made the call. `hlua_scriptname` returns its name, valid until that script is unloaded.

```c
static int who_am_i(void *ud, hlua_World *w, hlua_Script caller,
                    const hlua_Value *args, int32_t nargs,
                    hlua_Value *out, int32_t maxout, int32_t *nout) {
  const char *name = hlua_scriptname(w, caller);
  (void)ud; (void)args; (void)nargs; (void)maxout;

  out[0].type = HLUA_STRING;
  out[0].str = name ? name : "unknown";
  out[0].len = strlen(out[0].str);
  *nout = 1;
  return HLUA_OK;
}
```

Two scripts with the same code get their own names back:

**Test:** `doc_example_c_callbacks_caller_name`

```c
const char *code = "exports.who = function() return 'called by ' .. whoAmI() end\n";

hlua_register(w, 0, "whoAmI", who_am_i, NULL);
hlua_Script alpha = load_script(w, "alpha", code, NULL);
hlua_Script beta = load_script(w, "beta", code, NULL);

call_text(w, alpha, "who");
call_text(w, beta, "who");
```

Output:

```text
who -> called by alpha
who -> called by beta
```

### 5. Unregister, and what saved copies see

After `hlua_unregister`, a copy that a script saved in a variable still exists but raises an error and never reaches the host function. A second `hlua_unregister` returns `HLUA_ERROR`, because no live callback is left.

```c
static int ping(void *ud, hlua_World *w, hlua_Script caller,
                const hlua_Value *args, int32_t nargs,
                hlua_Value *out, int32_t maxout, int32_t *nout) {
  (void)ud; (void)w; (void)caller; (void)args; (void)nargs; (void)maxout;

  out[0].type = HLUA_INTEGER;
  out[0].integer = 1;
  *nout = 1;
  return HLUA_OK;
}
```

The script saves `ping` in `kept`, and the host unregisters it:

**Test:** `doc_example_c_callbacks_unregister_copy`

```c
const char *code =
  "local kept\n"
  "exports.grab = function()\n"
  "  kept = ping\n"
  "  return 'ping gave ' .. ping()\n"
  "end\n"
  "exports.later = function()\n"
  "  local ok, err = pcall(kept)\n"
  "  return err\n"
  "end\n";

hlua_register(w, 0, "ping", ping, NULL);
hlua_Script s = load_script(w, "enemy", code, NULL);
call_text(w, s, "grab");

printf("first unregister: %s\n", hlua_unregister(w, 0, "ping") == HLUA_OK ? "ok" : "error");
printf("second unregister: %s\n", hlua_unregister(w, 0, "ping") == HLUA_OK ? "ok" : "error");
call_text(w, s, "later");
```

Output:

```text
grab -> ping gave 1
first unregister: ok
second unregister: error
later -> hlua: callback 'ping' was unregistered
```

The saved copy was called through `pcall(kept)`, so the text has no position prefix. A direct call in Lua code adds the `<chunk>:<line>:` prefix.

### 6. Events subscribers can change or cancel

Scripts with `HLUA_LIB_EVENTS` (part of `HLUA_LIBS_SAFE`) have the globals `subscribe(event, handler)`, `unsubscribe(event, handler)`, `event_set(key, value)` and `fire(event, fields, writable)`. The host fires an event with `hlua_fire`: it builds a table with the fields and lists the ones handlers may change. Each handler is called as `handler(e, source)`: `e` is a copy of the fields, `source` is `"host"` for events the host fired or the name of the script that fired it. Handlers run in script load order, then in subscription order.

First, the host creates an event and Lua handles it. Nothing is writable and nothing cancels; each script prints what it got.

```lua
-- greeter.lua
subscribe("player_joined", function(e, source)
  print("greeter: welcome " .. e.name .. " (level " .. e.level .. "), source " .. source)
end)

-- logger.lua
subscribe("player_joined", function(e, source)
  print("logger: " .. e.name .. " joined, source " .. source)
end)
```

**Test:** `doc_example_c_events_host_fire`

```c
#include <stdio.h>
#include <string.h>
#include "hlua.h"

static hlua_Script load_file(hlua_World *w, const char *path) {
  char buf[4096];
  FILE *f = fopen(path, "rb");
  size_t n;

  if (!f) return 0;
  n = fread(buf, 1, sizeof buf, f);
  fclose(f);
  return hlua_load(w, path, buf, n, NULL);
}

int main(void) {
  hlua_World *w = hlua_world_new();
  hlua_Ref e = hlua_table_new(w);
  hlua_Value k = {0}, v = {0};
  int32_t cancelled = 0, failed = 0;

  load_file(w, "greeter.lua");
  load_file(w, "logger.lua");

  /* The event: { name = "ann", level = 3 } */
  k.type = HLUA_STRING;
  k.str = "name";
  k.len = 4;
  v.type = HLUA_STRING;
  v.str = "ann";
  v.len = 3;
  hlua_table_set(w, e, &k, &v);
  k.str = "level";
  k.len = 5;
  v.type = HLUA_INTEGER;
  v.integer = 3;
  hlua_table_set(w, e, &k, &v);

  if (hlua_fire(w, "player_joined", e, NULL, 0, &cancelled, &failed) == HLUA_OK)
    printf("cancelled %d, failed %d\n", cancelled, failed);

  hlua_release(w, e);
  hlua_world_free(w);
  return 0;
}
```

Output:

```text
greeter: welcome ann (level 3), source host
logger: ann joined, source host
cancelled 0, failed 0
```

Handlers can also change or cancel the event. Here the host lists `amount` and `bonus` as writable:

```lua
-- shield.lua
subscribe("damage", function(e, source)
  if source ~= "host" then return end  -- ignore events another script faked
  if e.target == "player" then
    e.amount = event_set("amount", e.amount // 2)
  end
end)

-- god.lua
subscribe("damage", function(e)
  if e.target == "king" then return false end
end)

-- prankster.lua
local seen, errs = {}, {}
subscribe("damage", function(e)
  seen[#seen + 1] = e.target
  errs = {
    select(2, pcall(event_set, "target", "nobody")),  -- read-only
    select(2, pcall(event_set, "amount", "lots")),    -- wrong type
    select(2, pcall(event_set, "bonus", 1)),          -- writable, but not in the event
  }
end)
exports.report = function()
  return "saw " .. table.concat(seen, ",") .. "; " .. table.concat(errs, "; ")
end
exports.poke = function()
  return select(2, pcall(event_set, "amount", 1))
end
```

**Test:** `doc_example_c_events_cancel_modify`

```c
#include <stdio.h>
#include <string.h>
#include "hlua.h"

static hlua_Script load_file(hlua_World *w, const char *path) {
  char buf[4096];
  FILE *f = fopen(path, "rb");
  size_t n;

  if (!f) return 0;
  n = fread(buf, 1, sizeof buf, f);
  fclose(f);
  return hlua_load(w, path, buf, n, NULL);
}

static void damage(hlua_World *w, const char *target, int64_t amount) {
  static const char *const writable[] = { "amount", "bonus" };
  hlua_Ref e = hlua_table_new(w);
  hlua_Value k = {0}, v = {0};
  int32_t cancelled = 0;

  k.type = HLUA_STRING;
  k.str = "target";
  k.len = 6;
  v.type = HLUA_STRING;
  v.str = target;
  v.len = strlen(target);
  hlua_table_set(w, e, &k, &v);
  k.str = "amount";
  v.type = HLUA_INTEGER;
  v.integer = amount;
  hlua_table_set(w, e, &k, &v);

  hlua_fire(w, "damage", e, writable, 2, &cancelled, NULL);

  hlua_table_get(w, e, &k, &v);  /* the final value of amount */
  printf("damage on %s: amount %lld%s\n", target, (long long)v.integer, cancelled ? " (cancelled)" : "");
  hlua_release(w, e);
}

int main(void) {
  hlua_World *w = hlua_world_new();
  hlua_Script prankster;
  hlua_Value out[1];
  int32_t n = 0;

  /* Handlers run in load order. */
  load_file(w, "shield.lua");
  load_file(w, "god.lua");
  prankster = load_file(w, "prankster.lua");

  /* No event is being handled yet. */
  if (hlua_call(w, prankster, "poke", NULL, 0, out, 1, &n) == HLUA_OK && n == 1)
    printf("poke: %.*s\n", (int)out[0].len, out[0].str);

  damage(w, "player", 10);
  damage(w, "king", 10);
  damage(w, "orc", 7);

  if (hlua_call(w, prankster, "report", NULL, 0, out, 1, &n) == HLUA_OK && n == 1)
    printf("prankster: %.*s\n", (int)out[0].len, out[0].str);

  hlua_world_free(w);
  return 0;
}
```

Output:

```text
poke: hlua: event_set called outside an event
damage on player: amount 5
damage on king: amount 10 (cancelled)
damage on orc: amount 7
prankster: saw player,orc; hlua: event field 'target' is read-only; hlua: event field 'amount' must be a number; hlua: event has no field 'bonus'
```

The rules:

- Each handler gets a copy `e` of the fields. Tables are copied into a script, so editing `e` in place never reaches the host; changes go through `event_set`. After `hlua_fire` the fields table holds the final values.
- `event_set(key, value)` changes the event for later handlers and for the host, and returns the new value (`e.amount = event_set("amount", ...)` keeps the local copy in step). It only works inside a handler, for the event that handler is handling.
- The host lists the writable fields in `hlua_fire`. Any other field raises `hlua: event field '<key>' is read-only`. A value of another Lua type raises `hlua: event field '<key>' must be a <type>` (integer and float both count as number), and a writable key the event does not have raises `hlua: event has no field '<key>'`. These are normal script errors that `pcall` can catch; `prankster` triggers all three. Outside a handler `event_set` raises `hlua: event_set called outside an event` (the `poke` line above).
- A handler that returns `false` cancels the event: later handlers do not run (here `prankster` never sees the king) and `*cancelled` is 1. Any other return value, or none, continues.
- A handler that raises an error is isolated: it counts in `*failed` and the next handler still runs. Handlers run under their own script's budget.
- `source` is `"host"` for `hlua_fire`. A script that fires an event itself with `fire(event, fields, writable)` is the source (`"host"` is not allowed as a script name), so a handler that only trusts the host starts with `if source ~= "host" then return end`. Events nest at most 8 deep (`hlua: events nested too deeply`).
