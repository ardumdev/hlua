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
| coroutine, userdata and other types | fails with `hlua: cannot pass a <type> value` (for example `thread`) |

A proxy whose owner was unloaded fails with `hlua: called function's script was unloaded`. Calling it gives, for example, `user:1: hlua: called function's script was unloaded`.

## Examples

In every snippet `w` is a world from `hlua_world_new()`. `load_script` and `call_text` are two small helpers: the first calls `hlua_load`, the second calls an export with no arguments and prints the string it returns, or the error.

```c
#include <stdio.h>
#include <string.h>
#include "hlua.h"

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

The snippets were compiled and run; the output shown is what they print. Error texts that come from a script carry a `name:line:` prefix, as in Lua.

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

```c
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

A table comes back as a deep copy with no metatable. A coroutine cannot cross at all.

```c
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
  "  local ok, err = pcall(scripts.stats.thread)\n"
  "  return err\n"
  "end\n";

load_script(w, "stats", stats_code, NULL);
hlua_Script player = load_script(w, "player", player_code, NULL);

call_text(w, player, "table");
call_text(w, player, "thread");
```

Output:

```text
table -> hp=10 other=nil meta=nil
thread -> hlua: cannot pass a thread value
```

### Unload and reload

A view taken before `hlua_unload` fails until a script of that name is loaded again. The same view then reads the new exports.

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

### Example: events (subscribe through exports)

A script can offer an event by exporting `subscribe` and `unsubscribe`. A subscriber passes one of its own functions. The function arrives as a proxy, so the publisher calls it and it runs in the subscriber. No new API is needed.

```lua
-- shop (publisher)
local handlers = {}
function exports.subscribe(fn) handlers[#handlers + 1] = fn end
function exports.unsubscribe(fn)
  for i, h in ipairs(handlers) do if h == fn then table.remove(handlers, i) return end end
end
function exports.count() return #handlers end
function exports.buy(playerId, itemId)
  for i = #handlers, 1, -1 do
    local ok, err = pcall(handlers[i], playerId, itemId)
    if not ok and tostring(err):find("script was unloaded", 1, true) then table.remove(handlers, i) end
  end
end

-- quests (subscriber)
function exports.onItemBought(playerId, itemId) last = playerId .. " bought " .. itemId end
function exports.last() return last end
function exports.stop() scripts.shop.unsubscribe(exports.onItemBought) end
scripts.shop.subscribe(exports.onItemBought)
```

`bad` is a second subscriber whose handler always errors. The host publishes with `shop.buy`, then unsubscribes `quests` and unloads `bad`:

```c
#include <stdio.h>
#include <string.h>
#include "hlua.h"

static const char *shop_code =
  "local handlers = {}\n"
  "function exports.subscribe(fn) handlers[#handlers + 1] = fn end\n"
  "function exports.unsubscribe(fn)\n"
  "  for i, h in ipairs(handlers) do if h == fn then table.remove(handlers, i) return end end\n"
  "end\n"
  "function exports.count() return #handlers end\n"
  "function exports.buy(playerId, itemId)\n"
  "  for i = #handlers, 1, -1 do\n"
  "    local ok, err = pcall(handlers[i], playerId, itemId)\n"
  "    if not ok and tostring(err):find(\"script was unloaded\", 1, true) then table.remove(handlers, i) end\n"
  "  end\n"
  "end\n";

static const char *quests_code =
  "function exports.onItemBought(playerId, itemId) last = playerId .. \" bought \" .. itemId end\n"
  "function exports.last() return last end\n"
  "function exports.stop() scripts.shop.unsubscribe(exports.onItemBought) end\n"
  "scripts.shop.subscribe(exports.onItemBought)\n";

static const char *bad_code =
  "function exports.onItemBought() error(\"boom\") end\n"
  "scripts.shop.subscribe(exports.onItemBought)\n";

static hlua_Script load_script(hlua_World *w, const char *name, const char *code) {
  hlua_Policy safe = {HLUA_LIBS_SAFE, 0, 0, 0};
  return hlua_load(w, name, code, strlen(code), &safe);
}

/* Calls an export and prints its string or integer result. */
static void show(hlua_World *w, hlua_Script s, const char *label, const char *name) {
  hlua_Value out[1];
  int32_t n = 0;
  if (hlua_call(w, s, name, NULL, 0, out, 1, &n) != HLUA_OK) printf("%s: error: %s\n", label, hlua_lasterror(w));
  else if (n == 1 && out[0].type == HLUA_STRING) printf("%s: %.*s\n", label, (int)out[0].len, out[0].str);
  else if (n == 1 && out[0].type == HLUA_INTEGER) printf("%s: %d\n", label, (int)out[0].integer);
}

static void buy(hlua_World *w, hlua_Script shop, const char *player, const char *item) {
  hlua_Value args[2] = {{HLUA_STRING}, {HLUA_STRING}};
  args[0].str = player; args[0].len = strlen(player);
  args[1].str = item;   args[1].len = strlen(item);
  hlua_call(w, shop, "buy", args, 2, NULL, 0, NULL);
}

int main(void) {
  hlua_World *w = hlua_world_new();
  hlua_Script shop = load_script(w, "shop", shop_code);
  hlua_Script quests = load_script(w, "quests", quests_code);
  hlua_Script bad = load_script(w, "bad", bad_code);

  buy(w, shop, "ann", "sword");          /* bad runs first and fails; quests still runs */
  show(w, quests, "quests saw", "last");
  show(w, shop, "subscribers", "count");

  hlua_call(w, quests, "stop", NULL, 0, NULL, 0, NULL);  /* quests unsubscribes its own function */
  show(w, shop, "subscribers", "count");

  hlua_unload(w, bad);                   /* its handler is dropped on the next buy */
  buy(w, shop, "bob", "axe");
  show(w, shop, "subscribers", "count");

  hlua_world_free(w);
  return 0;
}
```

Output:

```text
quests saw: ann bought sword
subscribers: 2
subscribers: 1
subscribers: 0
```

What to rely on:

- **Identity.** The same function always gives the same proxy, so `unsubscribe(exports.onItemBought)` matches what `subscribe` stored.
- **Copied arguments.** Strings, numbers and booleans are copied into the subscriber; tables are deep copies, so a handler cannot change the publisher's data.
- **The subscriber pays.** A handler runs in the subscriber's state, so its memory and step budget are the subscriber's. A looping handler fails in its own script and the publisher goes on. It sets its own globals; the publisher cannot see them (`last` above exists only in `quests`).
- **pcall isolation.** A handler that errors does not stop the other handlers or the `buy` call. It stays subscribed.
- **Unloaded subscribers.** Calling a proxy whose script was unloaded fails with `script was unloaded`; the publisher above drops it on that error.
- **Depth limit.** Handlers that publish again nest through cross-script calls, which share one call-depth budget (`hlua: call depth exceeded`).
