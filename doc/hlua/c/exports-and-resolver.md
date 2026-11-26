# Exports, `scripts` and the resolver

Scripts share code through their `exports` table. A script fills its own `exports`; another script reads it as `scripts.<name>.<export>`. When a script is not loaded yet, hlua asks the host's resolver to load it by name. This page covers those rules, what happens to values that cross between scripts, and what each side sees when something fails. The short model is in [the embedding guide](../../hlua.md#exports-model); the calls are listed in [api-reference.md](api-reference.md).

**See also:** [getting-started.md](getting-started.md), [sandboxing.md](sandboxing.md), [callbacks-and-refs.md](callbacks-and-refs.md), [errors.md](errors.md). In Rust: [exports.md](../rust/exports.md). In C#: [exports.md](../dotnet/exports.md).

## Exports

A script's chunk runs with a global `exports` table already in place. Put the functions and values that other scripts or the host may use into it. The host calls an export with `hlua_call(w, s, "name", args, nargs, out, maxout, &nout)`. The examples at the end do this.

## The `scripts` table

`scripts` is a read-only global in every script. `scripts.<name>` returns a view of that script's exports:

- Each read looks up the owner's current `exports` table, so the next read sees a value the owner has reassigned.
- Strings, numbers and booleans work as keys. A table or function key returns `nil` and nothing is copied. The caller pays for copying a string key; the owner pays nothing (`test_key_cost` in `tests/test_hlua_exports.c`).
- Writes raise an error: `scripts.x = 1` gives `scripts is read-only`, and `scripts.inventory.x = 1` gives `exports of 'inventory' are read-only`.
- `scripts.<own name>` is the script's own `exports` table, also while the script is still loading.

## Loading by name: the resolver

Install a resolver with `hlua_world_resolver`. Its type is `typedef int (*hlua_Resolver)(void *ud, hlua_World *w, const char *name)`. The resolver must call `hlua_load` with that `name` and return `HLUA_OK` on success or `HLUA_ERROR` otherwise. With no resolver installed, a missing name fails with `hlua: no script named '<name>'`.

- **Name check first.** The resolver only sees names of 1 to 64 characters from `A-Z a-z 0-9 _ . -` with no `..`. Any other name fails with `hlua: no script named '<name>'` and the resolver is not called. The name comes from untrusted script code, so check it again in the resolver and load only from your own sources.
- **Cost and cache.** Each resolver attempt is charged 1000 steps to the script that read the name. A name that failed is remembered by that script until the world's set of loaded scripts changes (a load or unload), so repeated reads of a missing name call the resolver once per change, not once per read. The cache lives in the caller's memory, one entry per distinct failing name.
- **Failure text.** If the resolver does not return `HLUA_OK`, the script sees only `hlua: could not load script '<name>'`. Text you set with `hlua_seterror` stays with the host.
- **Host side.** `hlua_lasterror` keeps the cause hlua recorded for its own limits, in brackets. For a chain where each script loads the next one and the nesting cap is reached, the host sees this (chunk name prefix included):

```text
s0:1: hlua: could not load script 's1' (cause: hlua: load nesting too deep)
```

- **Nesting cap.** A resolver load can start another resolver load. Nested loads are capped at 64. Cross-script calls, loads and host callbacks share one C-call budget. Both limits fail with a Lua error (`hlua: load nesting too deep`, `hlua: call depth exceeded`) rather than overflowing the native stack.
- **Cycles.** If script `a` reads `scripts.b` while `b` is still loading and reads `scripts.a`, the load fails with a cyclic-load cause that lists the loading chain. The script still sees only the generic text.
- **Long causes are cut.** A cause of 256 bytes or more is cut to 255 bytes that end in `...`.
- **Unload.** `hlua_unload` removes the name. A view taken before the unload fails with `hlua: no script named '<name>'` until a script of that name is loaded again. The same view then reads the new exports. `hlua_unload` returns `HLUA_ERROR` with `script is running` while the script has a call or a load in progress.

## What crosses between scripts

Values are copied between the two states. Only these results are defined:

| Value | What the other script gets |
|---|---|
| nil, boolean, number, string | copied |
| table | deep copy with no metatable; nesting over 100 levels fails with `hlua: table nesting too deep` |
| function | a proxy; calling it runs the original in its owner. A function always gives the same proxy, and a proxy sent back to its owner is the original function |
| error values | arrive as strings; a non-string, non-number error becomes `(error object is a <type> value)` |
| coroutine (thread) | a proxy, a full userdata (`type` gives `userdata`). `coroutine.resume` and `coroutine.close` accept it and run in the owner, metered by the owner's budget; results, yields and errors come back with Lua's usual shape (`true, ...` / `false, err`), including an unloaded owner (the unloaded error below) and a spent budget. `coroutine.status` accepts it too; it never raises and runs no script code, so it costs the owner nothing and works with its budget spent; after the owner was unloaded it returns `dead`. Same identity and round-trip rules as functions. The host gets an `HLUA_THREAD` ref (`hlua_resume`, `hlua_costatus`) |
| userdata and other types | fails with `hlua: cannot pass a <type> value` (for example `userdata`) |

A proxy whose owner was unloaded fails with `hlua: called function's script was unloaded`. Calling it gives, for example, `user:1: hlua: called function's script was unloaded`.

A proxy called inside a coroutine may yield: when the called function (or anything it calls, in any script) runs `coroutine.yield`, the caller's coroutine suspends as with a plain Lua call, and resuming it resumes the callee with the resume values. Each resume is a new entry into the callee's script, so its `steps_per_call` limit applies per resume. While suspended the callee is not running: it can be unloaded, and resuming then fails with the unloaded error above. Closing the caller's coroutine runs the callee's `__close` handlers, and so does a resume that fails before the callee runs (an uncopyable resume value, an exhausted frame budget: then at the next `hlua_world_tick`). After a kill they don't run. Each script keeps a few finished callee threads for reuse, so frequent calls from coroutines don't create a thread each. A callee thread that was ever passed to another script (`coroutine.running()` inside the callee) is not reused, so that script's proxy can never reach a later call. Outside a coroutine a yield fails as in plain Lua (`attempt to yield from outside a coroutine`).

## Restricting exports

By default every script can read every other script's exports. Two policy bits and one script-side table narrow that. The host is trusted and is never blocked: `hlua_call` always works.

- `HLUA_NOEXPORT` (`0x20000` in `hlua_Policy.libs`, fixed at load): no other script can read this script's exports. Each read through `scripts.<name>` checks the bit, so a view a script cached earlier is blocked too. Error: `hlua: script '<target>' does not export to other scripts`.
- `HLUA_NOIMPORT` (`0x40000`, fixed at load): this script cannot read `scripts.<other>`. The check runs before the lookup, so the resolver never runs for it. `scripts.<own name>` and exporting still work. Error: `hlua: script '<me>' may not use other scripts' exports`.
- `trustedonly`: every script has an empty global table `trustedonly`, next to `exports`. Set `trustedonly.<key> = true` and `exports.<key>` cannot be read through `scripts.<name>.<key>` by scripts loaded without `HLUA_LIB_TRUSTED`. Error: `hlua: export '<key>' of '<name>' is for trusted scripts only`.

Details of `trustedonly`:

- It is per top-level export key, and the script can change it at runtime. A value of `nil` or `false` allows the key again.
- It is checked with raw gets: metatables on `trustedonly` or `exports` do not run.
- Trusted scripts (loaded with `HLUA_LIB_TRUSTED`) and the host are not affected, and a script reads its own exports freely.
- Once a trusted script has read a value it can pass it on to an untrusted one; `trustedonly` guards the read, not what the reader does next.

See the recipes in [sandboxing.md](sandboxing.md#granular-export-control) for `HLUA_NOEXPORT` and `HLUA_NOIMPORT`. None of the bits is in `HLUA_LIBS_SAFE` or `HLUA_LIBS_ALL`, so existing scripts behave as before.

### Example: trustedonly

`bank` marks `balance` as trusted-only. `mods` (safe) and `core` (trusted) have the same code that reads `bank`.

**Test:** `doc_example_c_exports_trustedonly`

```c
const char *bank =
  "trustedonly.balance = true\n"
  "exports.name = function() return 'bank' end\n"
  "exports.balance = function() return 'balance 100' end\n";
const char *reader =
  "exports.name = function() return scripts.bank.name() end\n"
  "exports.balance = function() return scripts.bank.balance() end\n";

load_script(w, "bank", bank, NULL);
hlua_Script mods = load_script(w, "mods", reader, NULL);
hlua_Policy core_policy = { HLUA_LIBS_ALL, 0, 0, 0 };
hlua_Script core = load_script(w, "core", reader, &core_policy);

call_text(w, mods, "name");
call_text(w, mods, "balance");
call_text(w, core, "balance");
```

Output:

```text
name -> bank
balance -> error: hlua: export 'balance' of 'bank' is for trusted scripts only
balance -> balance 100
```

## Examples

In every snippet `w` is a world from `hlua_world_new()`. `load_script` and `call_text` are two small helpers in the setup block: the first calls `hlua_load`, the second calls an export with no arguments and prints the string it returns, or the error.

**Setup:** used by the C snippets on this page (the complete programs have their own)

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

Every example marked **Test:** is compiled and run by the test suite, and the output shown is what it prints. Error texts that come from a script carry a `name:line:` prefix, as in Lua.

### One script reads another script's exports

`inventory` keeps a count per item. `shop` calls it through `scripts.inventory`.

```lua
-- inventory
local counts = {}
function exports.add(item, n)
  counts[item] = (counts[item] or 0) + n
  return counts[item]
end

-- shop
function exports.buy()
  local count = scripts.inventory.add('sword', 1)
  return 'sword count: ' .. count
end
```

The host keeps both Lua sources as C strings:

```c
static const char *inventory_code =
  "local counts = {}\n"
  "function exports.add(item, n)\n"
  "  counts[item] = (counts[item] or 0) + n\n"
  "  return counts[item]\n"
  "end\n";

static const char *shop_code =
  "function exports.buy()\n"
  "  local count = scripts.inventory.add('sword', 1)\n"
  "  return 'sword count: ' .. count\n"
  "end\n";
```

Load both scripts and call `shop.buy` twice. The second call sees the first call's state, because `inventory` is one script with one state.

**Test:** `doc_example_c_exports_shared_state`

```c
load_script(w, "inventory", inventory_code, NULL);
hlua_Script shop = load_script(w, "shop", shop_code, NULL);

call_text(w, shop, "buy");
call_text(w, shop, "buy");
```

Output:

```text
buy -> sword count: 1
buy -> sword count: 2
```

### Exports are read-only

A script cannot write to `scripts` or to another script's exports. Reading your own name gives your own `exports` table.

**Test:** `doc_example_c_exports_readonly`

```c
const char *inventory_code = "exports.add = function() return 1 end\n";
const char *player_code =
  "exports.inv = function()\n"
  "  local ok, err = pcall(function() scripts.inventory.x = 1 end)\n"
  "  return err\n"
  "end\n"
  "exports.all = function()\n"
  "  local ok, err = pcall(function() scripts.x = 1 end)\n"
  "  return err\n"
  "end\n"
  "exports.own = function() return tostring(scripts.player == exports) end\n";

load_script(w, "inventory", inventory_code, NULL);
hlua_Script player = load_script(w, "player", player_code, NULL);

call_text(w, player, "inv");
call_text(w, player, "all");
call_text(w, player, "own");
```

Output:

```text
inv -> player:2: exports of 'inventory' are read-only
all -> player:6: scripts is read-only
own -> true
```

### Missing scripts

With no resolver installed, a name that is not loaded fails with `hlua: no script named '<name>'`.

**Test:** `doc_example_c_exports_missing_script`

```c
const char *code =
  "exports.try = function()\n"
  "  local ok, err = pcall(function() return scripts.boss.hp end)\n"
  "  return err\n"
  "end\n";

hlua_Script s = load_script(w, "player", code, NULL);
call_text(w, s, "try");
```

Output:

```text
try -> player:2: hlua: no script named 'boss'
```

### Load a script by name with a resolver

The resolver below loads `boss` the first time a script reads `scripts.boss`. It refuses every other name.

```c
static const char *boss_code = "exports.hp = function() return 500 end\n";

/* Loads a script by name. Only names the host knows are accepted. */
static int resolver(void *ud, hlua_World *w, const char *name) {
  (void)ud;

  if (strcmp(name, "boss") == 0)
    return load_script(w, name, boss_code, NULL) ? HLUA_OK : HLUA_ERROR;

  return HLUA_ERROR;
}
```

The `player` script uses three names. `boss` is loaded by the resolver. `ghost` is a valid name the resolver refuses, so the script sees only the generic text. `../secret` is not a valid name, so the resolver is never called.

**Test:** `doc_example_c_exports_resolver_boss`

```c
const char *code =
  "exports.boss = function() return 'boss hp: ' .. scripts.boss.hp() end\n"
  "exports.ghost = function()\n"
  "  local ok, err = pcall(function() return scripts.ghost.hp end)\n"
  "  return err\n"
  "end\n"
  "exports.badname = function()\n"
  "  local ok, err = pcall(function() return scripts['../secret'] end)\n"
  "  return err\n"
  "end\n";

hlua_world_resolver(w, resolver, NULL);
hlua_Script s = load_script(w, "player", code, NULL);

call_text(w, s, "boss");
call_text(w, s, "ghost");
call_text(w, s, "badname");
```

Output:

```text
boss -> boss hp: 500
ghost -> player:3: hlua: could not load script 'ghost'
badname -> player:7: hlua: no script named '../secret'
```

Text you set with `hlua_seterror` inside a resolver stays with the host. A name from a script is untrusted input, so check it again in the resolver, as above.

### Example: load mods from a mods/ folder

Each mod is a folder under `mods/`. Its main script has the same name as the folder, and any other script in the folder is reached as `<mod>.<file>`:

```text
mods/
  shop/
    shop.lua      scripts.shop
    util.lua      scripts["shop.util"]
  weather/
    weather.lua   scripts.weather
```

```lua
-- mods/shop/shop.lua
function exports.label(item)
  return item .. ': ' .. scripts["shop.util"].gold(10)
end

-- mods/shop/util.lua
function exports.gold(n)
  return n .. ' gold'
end

-- mods/weather/weather.lua
function exports.today()
  return 'rain'
end
```

The resolver maps `<mod>` to `mods/<mod>/<mod>.lua` and `<mod>.<file>` to `mods/<mod>/<file>.lua`. It checks the name first and accepts one or two segments made only of `A-Z a-z 0-9 _`; names come from untrusted mod scripts, so this blocks path traversal out of `mods/`. A bad name or a missing file gives no script, and the script sees `could not load script`. Mods load with the safe policy. Run the program from the folder that contains `mods/`.

**Test:** `doc_example_c_exports_mods_folder`

```c
#include <stdio.h>
#include <string.h>
#include "hlua.h"

static hlua_Policy safe = { HLUA_LIBS_SAFE, 0, 0, 0 };

/* "shop" -> mods/shop/shop.lua, "shop.util" -> mods/shop/util.lua */
static int resolver(void *ud, hlua_World *w, const char *name) {
  (void)ud;
  char mod[64], path[160], code[4096];
  const char *dot = strchr(name, '.');
  size_t mlen = dot ? (size_t)(dot - name) : strlen(name);
  const char *f = dot ? dot + 1 : NULL;

  /* Names come from untrusted scripts: allow only 1 or 2 plain segments so no path can escape mods/. */
  if (mlen == 0 || mlen >= sizeof mod || (f && (!*f || strchr(f, '.')))) return HLUA_ERROR;
  for (const char *p = name; *p; p++)
    if (*p != '.' && !(*p == '_' || (*p >= '0' && *p <= '9') ||
        (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z'))) return HLUA_ERROR;

  memcpy(mod, name, mlen); mod[mlen] = 0;
  snprintf(path, sizeof path, "mods/%s/%s.lua", mod, f ? f : mod);

  FILE *fp = fopen(path, "rb");
  if (!fp) return HLUA_ERROR;
  size_t n = fread(code, 1, sizeof code, fp);
  fclose(fp);
  return hlua_load(w, name, code, n, &safe) ? HLUA_OK : HLUA_ERROR;
}

static void call_text(hlua_World *w, hlua_Script s, const char *name) {
  hlua_Value out[1];
  int32_t n = 0;
  if (hlua_call(w, s, name, NULL, 0, out, 1, &n) != HLUA_OK)
    printf("%s -> error: %s\n", name, hlua_lasterror(w));
  else if (n == 1 && out[0].type == HLUA_STRING)
    printf("%s -> %.*s\n", name, (int)out[0].len, out[0].str);
}

int main(void) {
  const char *game =
    "exports.run = function()\n"
    "  return scripts.shop.label('sword') .. ', weather: ' .. scripts.weather.today()\n"
    "end\n"
    "exports.bad = function()\n"
    "  local ok, err = pcall(function() return scripts['../secret'] end)\n"
    "  return err\n"
    "end\n"
    "exports.bad2 = function()\n"
    "  local ok, err = pcall(function() return scripts['shop.a.b'] end)\n"
    "  return err\n"
    "end\n";
  hlua_World *w = hlua_world_new();
  hlua_world_resolver(w, resolver, NULL);
  hlua_Script g = hlua_load(w, "game", game, strlen(game), &safe);

  call_text(w, g, "run");
  call_text(w, g, "bad");
  call_text(w, g, "bad2");
  hlua_world_free(w);
  return 0;
}
```

Output:

```text
run -> sword: 10 gold, weather: rain
bad -> game:5: hlua: no script named '../secret'
bad2 -> game:9: hlua: could not load script 'shop.a.b'
```

`game` is the host's own entry script. `../secret` is refused by hlua before the resolver runs. `shop.a.b` has too many segments, so the resolver returns no script.

### Values that cross between scripts

A table comes back as a deep copy with no metatable. A coroutine comes back as a proxy that the coroutine library accepts. This is a complete program; it has its own two small helpers.

**Test:** `doc_example_c_exports_values_cross`

```c
#include <stdio.h>
#include <string.h>
#include "hlua.h"

static hlua_Script load_script(hlua_World *w, const char *name, const char *code) {
  return hlua_load(w, name, code, strlen(code), NULL);
}

static void call_text(hlua_World *w, hlua_Script s, const char *name) {
  hlua_Value out[1];
  int32_t n = 0;
  if (hlua_call(w, s, name, NULL, 0, out, 1, &n) != HLUA_OK)
    printf("%s -> error: %s\n", name, hlua_lasterror(w));
  else
    printf("%s -> %.*s\n", name, (int)out[0].len, out[0].str);
}

int main(void) {
  hlua_World *w = hlua_world_new();
  const char *stats_code =
    "exports.stats = function()\n"
    "  return setmetatable({hp = 10}, {__index = function() return 9 end})\n"
    "end\n"
    "exports.thread = function() return coroutine.create(function() end) end\n";

  const char *player_code =
    "exports.table = function()\n"
    "  local t = scripts.stats.stats()\n"
    "  return 'hp=' .. t.hp .. ' other=' .. tostring(t.other) .. ' meta=' .. tostring(getmetatable(t))\n"
    "end\n"
    "exports.thread = function()\n"
    "  local co = scripts.stats.thread()\n"
    "  return type(co) .. ' ' .. coroutine.status(co) .. ' ' .. tostring(coroutine.resume(co)) .. ' ' .. coroutine.status(co)\n"
    "end\n";

  load_script(w, "stats", stats_code);
  hlua_Script player = load_script(w, "player", player_code);

  call_text(w, player, "table");
  call_text(w, player, "thread");
  hlua_world_free(w);
  return 0;
}
```

Output:

```text
table -> hp=10 other=nil meta=nil
thread -> userdata suspended true dead
```

### Unload and reload

A view taken before `hlua_unload` fails until a script of that name is loaded again. The same view then reads the new exports.

**Test:** `doc_example_c_exports_unload_reload`

```c
const char *stats_code = "exports.level = function() return 1 end\n";
const char *stats_v2 = "exports.level = function() return 2 end\n";
const char *player_code =
  "local view = scripts.stats\n"
  "exports.level = function() return 'level ' .. view.level() end\n";

hlua_Script stats = load_script(w, "stats", stats_code, NULL);
hlua_Script player = load_script(w, "player", player_code, NULL);

call_text(w, player, "level");

hlua_unload(w, stats);
call_text(w, player, "level");

load_script(w, "stats", stats_v2, NULL);
call_text(w, player, "level");
```

Output:

```text
level -> level 1
level -> error: player:2: hlua: no script named 'stats'
level -> level 2
```

### Example: events between scripts

Scripts with `HLUA_LIB_EVENTS` (part of `HLUA_LIBS_SAFE`) can fire events at each other with the built-in globals, with no exports and no host callbacks. Subscribers use `subscribe(event, handler)`; a handler is `function(e, source)`, may change the event with `event_set(key, value)` (only fields the firer lists as writable; here `price`) and cancels it with `return false`. The details are in [callbacks and refs, section 6](callbacks-and-refs.md#6-events-subscribers-can-change-or-cancel).

```lua
-- shop.lua
exports.buy = function(player, item, price)
  local ok, e, failed = fire("bought", { player = player, item = item, price = price }, { "price" })
  return (ok and "price " .. e.price or "cancelled") .. ", failed " .. failed
end

-- bad.lua
subscribe("bought", function() error("boom") end)

-- discount.lua
subscribe("bought", function(e)
  if e.item == "sword" then e.price = event_set("price", e.price // 2) end
end)

-- guard.lua
subscribe("bought", function(e)
  if e.player == "mallory" then return false end
end)

-- quests.lua
local last
local function on_bought(e) last = e.player .. " bought " .. e.item end
subscribe("bought", on_bought)
exports.last = function() return last end
exports.stop = function() return unsubscribe("bought", on_bought) end
```

Handlers run in load order: `bad`, `discount` (halves the price of a sword), `guard` (cancels `mallory`'s purchases), `quests`. The host buys, then unsubscribes `quests` and unloads `bad`:

**Test:** `doc_example_c_exports_events`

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

/* Calls an export and prints its string or boolean result. */
static void show(hlua_World *w, hlua_Script s, const char *label, const char *name) {
  hlua_Value out[1];
  int32_t n = 0;
  if (hlua_call(w, s, name, NULL, 0, out, 1, &n) != HLUA_OK) printf("%s: error: %s\n", label, hlua_lasterror(w));
  else if (n == 1 && out[0].type == HLUA_STRING) printf("%s: %.*s\n", label, (int)out[0].len, out[0].str);
  else if (n == 1 && out[0].type == HLUA_BOOLEAN) printf("%s: %s\n", label, out[0].boolean ? "true" : "false");
}

static void buy(hlua_World *w, hlua_Script shop, const char *player, const char *item, int price) {
  hlua_Value args[3] = {{HLUA_STRING}, {HLUA_STRING}, {HLUA_INTEGER}}, out[1];
  int32_t n = 0;
  args[0].str = player; args[0].len = strlen(player);
  args[1].str = item;   args[1].len = strlen(item);
  args[2].integer = price;
  if (hlua_call(w, shop, "buy", args, 3, out, 1, &n) == HLUA_OK && n == 1)
    printf("%s buys %s: %.*s\n", player, item, (int)out[0].len, out[0].str);
}

int main(void) {
  hlua_World *w = hlua_world_new();
  hlua_Script shop = load_file(w, "shop.lua");
  hlua_Script bad = load_file(w, "bad.lua");
  hlua_Script quests;
  load_file(w, "discount.lua");
  load_file(w, "guard.lua");
  quests = load_file(w, "quests.lua");

  buy(w, shop, "ann", "sword", 10);      /* bad fails, discount halves the price */
  buy(w, shop, "mallory", "axe", 8);     /* guard cancels: quests never runs */
  show(w, quests, "quests saw", "last");

  show(w, quests, "quests stops", "stop");
  buy(w, shop, "bob", "axe", 8);         /* quests no longer receives the event */
  show(w, quests, "quests saw", "last");

  hlua_unload(w, bad);                   /* an unloaded script's handlers are gone */
  buy(w, shop, "carol", "axe", 8);

  hlua_world_free(w);
  return 0;
}
```

Output:

```text
ann buys sword: price 5, failed 1
mallory buys axe: cancelled, failed 1
quests saw: ann bought sword
quests stops: true
bob buys axe: price 8, failed 1
quests saw: ann bought sword
carol buys axe: price 8, failed 0
```

What to rely on:

- **Copied fields.** The fields table is copied into each handler: strings, numbers and booleans by value, tables as deep copies, so assigning to `e` in a handler never reaches the firer. Changes go through `event_set`, limited to the fields the firer lists as writable (`price`), with the same Lua type.
- **Modify and cancel.** `event_set` changes the event for later handlers and for the firer (`discount` makes the sword cost 5; `fire` returns the final fields). A handler that returns `false` stops the later handlers (`quests` never sees `mallory`) and `fire` returns `false` as its first result.
- **Isolation.** A handler that errors does not stop the others or the `buy` call; `fire`'s third result counts the failures (`bad`: 1).
- **Who pays.** A handler runs in the subscriber's state, so its memory and step budget are the subscriber's. A looping handler fails in its own script and the firer goes on. The firer pays for copying the fields.
- **Unloading.** An unloaded script's handlers are gone, and `unsubscribe(event, handler)` removes one handler of the script that calls it (`true` if it was subscribed).
- **Source.** `source` is the name of the firing script (`"host"` for `hlua_fire`). Events nest at most 8 deep (`hlua: events nested too deeply`).
