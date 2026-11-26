# Gameloop scenario: production-readiness test shared by the C, Rust and C# hosts

A fake game runs 900 frames over 15 Lua mods: a trusted core with an event bus, cooperating untrusted mods,
and hostile ones (endless loops, a memory hog, stack bombs, a broken event handler, sandbox escapes, callback abuse).
Every host follows this file exactly, runs `timeline.txt`, and prints a summary that must equal `expected.txt`.
C host: `tests/test_gameloop.c` (reference implementation; when this text and it disagree, it is a bug in one of them).

## 1. Files (all paths relative to `tests/gameloop/`)

| File | Role |
|---|---|
| `mods/<name>.lua` | one script per mod; the host loads some up front (section 4), the resolver loads the others (section 3) |
| `v2/weather.lua` | weather version 2, loaded by the host at frame 451 (never reachable through the resolver) |
| `v2/broken.lua`, `v2/crash.lua` | a syntax error and an error at top level: loads the timeline expects to fail (frame 449) |
| `v2/ok.lua` | a valid one-export script (`ping` returns `ok`), loaded at frame 449 under the names whose load just failed |
| `v2/spool.lua` | loaded at frame 654 (policy mod) to read and call weaver's exports from another script, then unloaded |
| `mods/loom.lua` | loaded by the timeline at frame 760 under `loom`, `loom_b` and `loom_c`, unloaded at 764: coroutines across scripts and the host (section 13) |
| `mods/surveyor.lua` | loaded by the timeline at frame 260 under each policy: lists what a script can reach (section 12) |
| `surface.txt` | the reviewed allowlist the surveyor's list must equal, per policy (section 12) |
| `timeline.txt` | per-frame host actions and checks (section 6) |
| `expected.txt` | the final summary, line for line (section 9); `#` lines and blank lines are ignored |

Before the run delete `gameloop_escape.txt` in the current directory; after it the file must not exist (the intruder tries to create it).

## 2. Host callbacks

The first ten are registered world-wide (`hlua_register(w, 0, name, ...)`) before any script is loaded; `perk` is registered
for quests only, by the timeline (`register`, section 6).
Validation runs in the order listed; the first failure returns HLUA_ERROR with exactly the text shown
(C: `hlua_seterror`; Rust/C#: the binding's error/exception message that reaches the script unchanged).
Every failure increments the host counter `rejected`. Table/function arguments are released by the host before it returns.

| Callback | Arity | Checks and errors (in order) | Result |
|---|---|---|---|
| `log(msg)` | 1 | arity: `log: 1 arguments expected`; msg is a string of at most 200 bytes: `log: argument 1 must be a string of at most 200 chars` | none; `logs[name of caller]` += 1 (`hlua_scriptname(caller)`) |
| `spawn(kind, x, y)` | 3 | arity: `spawn: 3 arguments expected`; kind string of at most 16 bytes: `spawn: argument 1 must be a string of at most 16 chars`; kind in {goblin, chest, tree}: `spawn: unknown kind`; x then y integer or float in [-1000, 1000] (NaN and inf fail): `spawn: argument <2 or 3> must be a number in [-1000, 1000]`; at most 64 alive entities: `spawn: entity limit reached` | the new entity id (integer, 1-based, ids never reused); the entity records its kind, alive = true and owner = caller |
| `random(n)` | 1 | arity: `random: 1 arguments expected`; n is an integer in [1, 1000000]: `random: argument 1 must be an integer in [1, 1000000]` | `state = (1103515245 * state + 12345) mod 2^31` (64-bit arithmetic, start state 12345), result `state mod n + 1` |
| `saveState(key, t)` | 2 | arity: `saveState: 2 arguments expected`; key string of at most 32 bytes: `saveState: argument 1 must be a string of at most 32 chars`; t is a table: `saveState: argument 2 must be a table`; walk t with `hlua_table_next`: at most 32 pairs, every key a string of at most 32 bytes, every value an integer or a string of at most 64 bytes, else `saveState: argument 2 must be a flat table of at most 32 string keys with integer or string values` (release any table/function key or value the walk returned); at most 8 different keys in the store: `saveState: store full` | none; replaces the stored fields of key |
| `loadState(key)` | 1 | arity: `loadState: 1 arguments expected`; key string of at most 32 bytes: `loadState: argument 1 must be a string of at most 32 chars` | nil when the key was never saved, else a new table (`hlua_table_new` + `hlua_table_set` of every stored field); the host releases that ref after the call that triggered the callback has returned (C: at the end of the frame) |
| `announce(msg)` | 1 | as `log` with `announce` in the texts | none; host counter `announced` += 1 |
| `relay(event)` | 1 | arity: `relay: 1 arguments expected`; event is a string of at most 64 bytes: `relay: argument 1 must be a string of at most 64 chars`; `hlua_call(core, "emit", event)` fails: its `hlua_lasterror` text, passed on with `hlua_seterror` | emit's results (re-entry: the caller is still on the stack) |
| `dropme()` | 0 | arity: `dropme: 0 arguments expected`; `hlua_unload(caller)` fails: its text (always `script is running`: the caller is on the stack) | never succeeds |
| `drop(name)` | 1 | arity: `drop: 1 arguments expected`; name is a string of at most 64 bytes: `drop: argument 1 must be a string of at most 64 chars`; `hlua_script(name)` is 0: `drop: not loaded: <name>`; `hlua_unload` fails: its text (`script is running` while that script is on the stack) | `true`; the host forgets its current handle for name (the last handle stays, section 6) |
| `perk()` | 0 | arity: `perk: 0 arguments expected` | the caller's name (`hlua_scriptname(caller)`) |
| `wait(frames)` | 1 | arity: `wait: 1 arguments expected`; frames is an integer in [1, 100]: `wait: argument 1 must be an integer in [1, 100]` | yields `frames` from the calling coroutine (C: HLUA_YIELD, Rust: `Yield`, C#: `LuaYield.With`); the resume values become its results; outside a coroutine Lua's `attempt to yield from outside a coroutine` (not a rejection) |

## 3. Policies and the resolver

| Policy | libs | memory | steps_per_frame | steps_per_call |
|---|---|---|---|---|
| `trusted` | `HLUA_LIBS_ALL` | 0 | 0 | 0 |
| `mod` | `HLUA_LIBS_SAFE` | 1048576 | 200000 | 100000 |
| `private` | `HLUA_LIBS_SAFE \| HLUA_NOEXPORT` | as mod | as mod | as mod |
| `isolated` | `HLUA_LIBS_SAFE \| HLUA_NOIMPORT` | as mod | as mod | as mod |

Resolver (`hlua_world_resolver`), for each `name` it gets:
1. Append `name` to the resolver log (comma-separated, in call order), before any check.
2. Refuse (HLUA_ERROR) unless every character is in `[a-z_]`.
3. Refuse any host-loaded name (the 12 names of section 4), loaded or not: those are managed by the host.
4. Load `mods/<name>.lua` under that name with policy `mod`; a missing file is HLUA_ERROR.

## 4. Startup

1. `hlua_world_new`, register the callbacks (section 2), install the resolver.
2. Load these from `mods/<name>.lua`, in this order, with this policy; each load must succeed:
   core `trusted`, vault `private`, hermit `isolated`, weather `mod`, quests `mod`, player `mod`,
   looper `mod`, hog `mod`, bomber `mod`, griefer `mod`, intruder `mod`, weaver `mod`.
   While loading, quests reads `scripts.inventory` and `scripts.achievements`, player reads `scripts.shop`:
   check that the resolver log is now exactly `inventory,achievements,shop`.
3. `hlua_remove(w, intruder, "os.time")` must return HLUA_OK.

Hosts reach a resolver-loaded script by name with `hlua_script` (Rust `World::script`, C# `LuaWorld.GetScript`)
and call it directly, as shipped: no helper script, no changed mod code.

The whole run (startup, loop, summary) runs on a thread with hlua's documented minimum native stack
(doc/hlua.md: 1 MB; Debug and sanitizer builds get the sizes the other stack tests use: C Debug 4 MB, ASan 16 MB;
Rust's `cargo test` builds the C code unoptimised, so its thread gets the documented Debug minimum, 1536 KB).
A hang counts as a failure: ctest stops the C host after 60 s, the Rust test fails when the run takes over 60 s.

## 5. The frame loop

For frame f = 1 .. 900:
1. `hlua_world_tick(w)`.
2. Run every `timeline.txt` line of frame f, in file order (section 6).
   Then the held coroutine (`hold`, section 6): if the host holds one and f >= its wake frame, resume it with one integer
   argument f (C `hlua_resume`, Rust `Coroutine::resume`, C# `LuaCoroutine.Resume`) and append to the coroutine trace:
   yielded: `<f>:<canonical yielded values>`, wake = f + the first yielded value (an integer, else 1); finished:
   `<f>:done:<canonical results>`; failed: `<f>:error:<text>`. Finished or failed: the host releases it. Trace entries are joined with `;`.
3. Update phase: for each of player, quests, weather, looper, hog, bomber, griefer, in this order, if it is loaded:
   call its export `update` with one integer argument f; ignore the results (release refs). On error:
   `errors[mod]` += 1 and `lasterr[mod]` = (f, the error text). Go on with the next mod either way.
4. Host events, through `hlua_call(core, "emit", ...)` (each must succeed):
   - if f mod 4 = 0: the alive goblin with the lowest id (if any) dies (alive = false) and the host emits `("killed", id)`;
   - if f mod 100 = 0: emit `("day", f / 100)`;
   - every alive entity whose owner is griefer is removed (alive = false). No event.
5. Checks: the host holds no table/function ref (C counts every ref received and released; Rust/C#: every table or
   function value received has been dropped/disposed); for each loaded script with policy memory != 0,
   `hlua_usage` memory <= 1048576.
6. On frames 400, 500, 700 and 900, for every loaded script (host- and resolver-loaded alike): a full GC with
   `hlua_collect` (Rust `Script::collect_garbage`, C# `LuaScript.CollectGarbage`; must succeed), then record
   `hlua_usage` memory. For hog the list's size, (f mod 16) x 65536 bytes, is subtracted (section 10).
   400 is after every bomb, 500 after the failed loads and the weather reload (v2 is live from 451), 700 and 900 split the
   rest so a script that shrinks later (announce unregistered at 600, quests' kill handler dropped at 800) cannot hide a
   leak over the whole run.
7. Ref probes (frame 100, after the checks above):
   - C: `hlua_table_new`, `hlua_release`, then pass the released ref as an argument of `hlua_call(core, "count", t)`:
     HLUA_ERROR with `hlua: invalid or released reference` (doc/hlua/c/errors.md). Releasing twice is a no-op.
   - C#: a disposed `LuaTable` used again throws `ObjectDisposedException` (errors.md; thrown by the managed wrapper before
     hlua is entered, so this is a binding check, not an hlua one). Then create 3 tables
     (`CreateTable`, plus 2 `inventory.list()` results) and drop them undisposed; `GC.Collect(); GC.WaitForPendingFinalizers()`;
     the world's release queue grew by exactly 3 (a delta: other garbage wrappers may already be queued); after the next entry (`Tick`) the queue is empty and `LuaWorld.LiveRefs` is back to its value before the 3 tables were created, plus 1 for the new `CreateTable` table.
   - Rust: no use-after-release exists in the safe API (ownership). One table from `create_table` and one from
     `inventory.list()` are kept past the loop: one is dropped after the summary, the other after the `World` and
     every `Script` are dropped. Neither may crash.
8. Live refs (frames 100, 449 and 900, last step of the frame): read the world's live-ref count (C `hlua_liverefs`, Rust
   `World::live_refs`, C# `LuaWorld.LiveRefs`). live(449) and live(900) must be <= live(100) + 8: a host- or binding-side
   ref leak of one per frame moves it by hundreds.
9. Failed loads in bulk (frame 449, after the timeline lines, before the probes): 200 loads alternating `v2/broken.lua` under
   `broken` and `v2/crash.lua` under `crash` (policy mod); each must fail with the timeline's text for that file
   (`expected near 'return'`, `crash while loading`). A state or ref leaked by a failed load shows in the 400-500 memory
   window of the live scripts and in the live-ref count; memory of the failed states themselves has no API (the ASan job
   sees it at exit).

After the loop:
- every timeline line ran;
- for every script loaded at the end, each window grows by at most 4096 bytes: memory(500) <= memory(400) + 4096,
  memory(700) <= memory(500) + 4096, memory(900) <= memory(700) + 4096 (live bytes after `hlua_collect`; measured values
  are around 16-35 KB). weather skips the 400-500 window only (400 sampled v1, 500 samples v2), so v2 is covered for
  400 frames. The loadState/list round trips and the failed loads are inside these windows;
- live(449) and live(900) <= live(100) + 8 (item 8 above);
- hog (section 10): `hog.stats()` is exactly `844,56` and `errors hog` is 1 (summary);
- `gameloop_escape.txt` does not exist;
- print and compare the summary (section 9), then the host holds no refs; `hlua_world_free`.

## 6. timeline.txt

`<frame>|<action>|<fields...>`, frames ascending; `#` and blank lines are ignored. Split on `|`; the expect is the last
field and runs to the end of the line (it may contain `|`, see `!`).

| Action | Fields | Does | Outcome |
|---|---|---|---|
| `call` | script, export, args, expect | `hlua_call(script, export, args)`; args: comma-separated, a token matching `-?[0-9]+` is an integer, any other token a string, an empty field means no arguments | canonical results or the error text |
| `lasterr` | script, frame, expect | reads `lasterr[script]` from the update phase (empty: no error yet); its frame must equal `frame` | that text as an error |
| `unload` | script, expect | `hlua_unload` of the host's last handle for that name (also after it was unloaded: C keeps the id, Rust the `Script`, C# the `LuaScript`), else of `hlua_script(name)`; with neither the host does not call hlua and the error is `not loaded: <name>` (host-side, see below) | `ok`, or the error text |
| `load` | script, file, policy, expect | load `<file>` under the name script with that policy (section 3); a missing file is the error `no such file` (host-side) | `ok`, or the error text |
| `unregister` | callback, expect | `hlua_unregister(w, 0, callback)`; `<script>.<callback>` (callback names have no dots): `hlua_unregister(w, script, callback)` (C: `hlua_unregister`, Rust `Script::unregister`, C# `LuaScript.Unregister`) | `ok`, or the error text |
| `surface` | script, policy | calls that script's export `survey` (no arguments) and compares its result, split on `\n`, as a set with the `surface.txt` entries of that policy (section 12); every missing or extra entry is printed | `ok` when the sets are equal; there is no expect field |
| `hold` | script, export, args, expect | as `call`; the first result must be a coroutine, which the host keeps (wake = this frame; released when it ends, section 5) | canonical results (a coroutine is `thread`) or the error text |
| `cotrace` | expect | the coroutine trace so far (section 5 step 2) | that text as a result |
| `register` | script.perk, expect | registers the host's `perk` (section 2) for that script only: C `hlua_register(w, script, "perk", ...)`, Rust `Script::register`, C# `LuaScript.Register` | `ok`, or the error text |

Host-side outcomes: `not loaded: <name>` and `no such file` are texts the host makes without calling hlua's load or
unload (for `not loaded` the hlua part is only the name lookup returning nothing). Such lines are still checked but
counted apart (`host-side` in the final count line), not as hlua checks.

Canonical results: each result as text, joined with `,`: nil `nil`, booleans `true`/`false`, integers in decimal,
floats `%.17g` (none occurs), strings as-is, tables `table`, functions `function`, coroutines `thread` (release the ref).
The error text is `hlua_lasterror` (Rust: the Err's message; C#: the exception's Message).

Expect (`call` and `lasterr`; `unload`, `load`, `register` and `unregister` take `ok` for success or `!X`):
- `=X`: the call succeeded and the canonical results equal X;
- `~X`: the call succeeded and the canonical results contain X;
- `!X`: the call failed and the error text contains X; `!X|Y|...`: contains one of the alternatives (documented
  alternatives only, e.g. which limit stops a recursion first depends on the build).

What the timeline covers (frame: purpose): 1 trusted core has io/debug/require; 2 NOIMPORT hermit (others read it,
it reads only itself, a read of a missing name is refused before the resolver runs: `ghost_mod` never reaches the
resolver log); 10 missing mod `dlc_pack` (resolver called, refused) and bad name `../core` (resolver not called);
4/7/10 the first random draws (section 9); 18 hog recovery after its first reset (section 10); 25/26 per-call kill of looper.update, the next call works; 40/41 frame budget exhausted on
the 4th `burn` (each ~60000 steps of 200000), sticky until the next tick; 60 `trustedonly` (shop refused, core and
host allowed); 61 NOEXPORT vault callable by the host; 101 saveState/loadState round trip; 250 intruder escapes and
callback abuse (35 attempts); 251 rawset on a view changed only the intruder's view; 260 the sandbox surface under every policy (section 12); 301-354 memory and stack bombs;
449 failed loads (duplicate name, syntax error, error at top level) leave weather v1 answering and the bus unchanged
(`core.count day` right after the duplicate load), and a valid script then loads under each failed name, answers and unloads
(a failed load must not leave the name taken); 450 unload twice and
unload of a name never loaded; 449-501 hot reload of weather; 600 unregister of announce; 650-654 weaver: coroutines and odd error objects (section 11); 720 callbacks that call back
into hlua (relay re-enters quests through core's emit; dropme and drop of core refused with `script is running` while on the
stack; drop of an idle script works, then the host's stale handle gets `unknown script`); 721-723 a per-script callback
(perk for quests: others see nil, unregister kills a saved copy, a re-register gives a new global and the copy stays dead);
760-764 loom: coroutines across scripts and held by the host (section 13);
800 unsubscribe; 900 the trusted core unloaded and reloaded (section 9).

## 7. Mods (what each one exercises)

| Mod | Loaded | Exercises |
|---|---|---|
| core | host, trusted | event bus `subscribe/unsubscribe/emit/count/stats/lastError` (emit pcalls each handler, drops handlers whose script was unloaded), `call` service, `audit` reads inventory's trustedonly export, a global `secret` nobody else may see |
| inventory | resolver | item counts; `trustedonly.setCount = true` |
| shop | resolver | buys through a cached view of inventory, emits `bought`; `cheat` reads the trustedonly export (refused) |
| achievements | resolver (from quests) | subscribes `quest_done`; saved copy of `announce` keeps failing after the unregister; `perkType` sees no `perk` |
| quests | host | subscribes `killed`, `bought`, `weather`; nested emit of `quest_done`; keeps a proxy and a view of weather across the reload; `stopKills` unsubscribes; calls `relay`, `dropme`, `drop` and its own `perk`; keeps a proxy of `core.count` across core's reload (`bus`) |
| player | host | shopping AI driven by `random`, spawns goblins, logs, saveState/loadState, probes a missing and a bad name |
| weather | host (v1), timeline (v2) | changes every 25 frames, emits `weather`, saves its state; v2 restores it with loadState |
| vault | host, private (NOEXPORT) | only the host can call it |
| hermit | host, isolated (NOIMPORT) | can't read others, others read it |
| looper | host | endless update on f mod 50 = 25, `burn` for the frame budget, an endless `day` handler |
| hog | host | 64 KB per frame until the 1 MB limit (pcall), then drops its list; an uncaught 2 MB request at frame 300 |
| bomber | host | 350 Lua recursion, 351 recursion through `string.gsub`, 352 cross-script recursion through `core.call`, 353 a 200-deep table returned to the host |
| griefer | host | a `bought` handler that always errors; at frame 150 spawns chests until the entity limit |
| intruder | host, `os.time` removed | `try(name)`: runs one attack in pcall, returns `ok: <tostring(result)>` or the error text |
| weaver | host | coroutines (budget kill and memory bomb inside one, yield across pcall, `coroutine.wrap` recursion, `coroutine.close` with a pending `<close>`, a thread as a result and as an exports field) and `raise(kind)`: error objects that are not plain strings (section 11); no `update` |
| loom | timeline (760, three times) | `quest` (a coroutine the host holds: waits through the host callback, yields from inside another mod, hands a coroutine to a third mod), `nap`, `drive`, `ping` (section 13) |

## 8. Error texts the timeline relies on (from doc/hlua/c/errors.md)

`hlua: call step limit exceeded`, `hlua: step budget exhausted`, `not enough memory`, `C stack overflow`,
`hlua: table nesting too deep`, `hlua: too many callback arguments`,
`hlua: callback 'announce' was unregistered`, `hlua: called function's script was unloaded`,
`hlua: no script named '<name>'`, `hlua: could not load script '<name>'`,
`hlua: script 'vault' does not export to other scripts`, `hlua: script 'hermit' may not use other scripts' exports`,
`hlua: export 'setCount' of 'inventory' is for trusted scripts only`, `scripts is read-only`, `(error object is a table value)`,
`exports of 'inventory' are read-only`, `cannot change a protected metatable`, `__gc metamethods are not allowed`.

## 9. Summary

After frame 900 print these lines (exactly this format, `<x>` = canonical results of the call in brackets) and compare
them line by line with `expected.txt`; the number of lines must match too.

```text
resolver <resolver log>
gold <inventory.count("gold")>
inventory <k>=<v> ...                     pairs of inventory.list() (read with hlua_table_next), sorted by key, space-separated
shop sold=<shop.sold()> failed_buys=<player.failedBuys()>
quests kills,done,bought_seen,storms=<quests.stats()>
achievements unlocked,failed_announce,last=<achievements.stats()>
weather version=<weather.version()> changes,days=<weather.stats()>
vault balance=<vault.balance()>
events emitted,delivered,failed,dropped=<core.stats()> last_error=<core.lastError()>
subscribers killed=<core.count("killed")> bought=<..."bought"> weather=<..."weather"> day=<..."day"> quest_done=<..."quest_done">
looper work=<looper.work()>
griefer flood=<griefer.flood()>
entities spawned=<entities ever spawned> alive=<alive now>
saved <key>:<k>=<v>,... <key>:...         store keys in first-save order; fields sorted by "k=v" text
announced <announced>
rejected <rejected>
logs <name>=<n> ...                       scripts with at least one log, sorted by name
errors player=<n> quests=<n> weather=<n> looper=<n> hog=<n> bomber=<n> griefer=<n>
```

### Expected values, derived

Core is unloaded and reloaded at frame 900 (timeline, before the update phase). The new core starts with an empty bus and nobody
subscribes again, so the `events` and `subscribers` lines count only frame 900's events on the new bus, and frame 900's
handlers on the old bus never run. The old bus totals are checked by the timeline right before the unload. The numbers below
first give the totals of the old bus over all 900 frames, then what moves to frame 900.


- spawned 192 = 128 goblins (every 7th frame) + 64 chests (frame 150, no goblin alive then; all removed the same frame).
- kills 113: goblins spawned on frames <= 791 die before quests unsubscribes at frame 800; done 22 = 113 / 5; unlocked 7 = 22 / 3,
  5 announced before frame 600 and 2 failed after it.
- looper work 881 = 900 - 18 endless frames (25, 75, ..., 875) - frame 40 (budget gone); errors looper 19.
- weather changes 35 = 17 (v1, frames 25..425) + 18 (v2, 475..900); days 5 (v2 subscribed for days 5..9).
- old bus over 900 frames: emitted 378 = 128 killed + 184 bought + 35 weather + 22 quest_done + 9 day; delivered 363 = 184 (quests on bought) + 113 + 35 +
  22 + 4 (weather v1, days 1-4) + 5 (v2, days 5-9); failed 193 = 184 (griefer) + 9 (looper's endless day handler);
  dropped 1 (v1's day handler, at day 5).
- random: `state = (1103515245 * state + 12345) mod 2^31` from 12345 gives the states 1406932606, 654583775, 1449466924,
  229283573, 1109335178 (computed outside the hosts: PowerShell `[bigint]`). Frame 3 draws random(10) = 7 (shield),
  frame 6 random(10) = 6 (shield), frame 7 draws random(201) = 47 and 60 for the goblin position (-54, -41; no script reports it), frame 9 random(10) = 9
  (no buy). Timeline frames 4, 7 and 10 check shield 1, shield 2, sold 2.
- gold is conserved: 100 (player start) + 10 x 113 (kills) + 25 x 22 (quests done) = 1780 = 134 x 5 (potions) +
  39 x 20 (shields) + 11 x 30 (swords), and gold ends at 0; sold = 134 + 39 + 11 = 184 = bought_seen. This ties the
  LCG-driven inventory, shop and gold lines to the derived kill and quest numbers.
- rejected (before frame 720) 11 = 10 intruder abuse lines + 1 entity limit in griefer's flood (`too_many` never reaches the host).
- errors: hog 1 (frame 300), bomber 4 (350-353).
- frame 900 (computed outside the hosts with the same LCG and the gold rules above): the last successful buy is at frame 831
  (no gold comes in after frame 800), so no `bought` at 900; goblin 128 is spawned and killed at frame 896, so no `killed` at
  900; weather v2 draws `storm` at 900 (the saved `current=storm`); `day` 9 is emitted.
- old bus right before the unload (`900|call|core|stats`): emitted 378 - 2 (weather and day of frame 900) + 1 (the relay at 720)
  = 377; delivered 363 - 1 (quests' storm at 900) - 1 (weather v2's day 9) + 1 (quests' weather handler, nested in the relay)
  = 362; failed 193 - 1 (looper's day 9) = 192; dropped 1; last error griefer's (its last failure, at the 831 buy, is after
  looper's day 8 at frame 800).
- new bus: emitted 2 (weather, day 9), delivered 0, failed 0, dropped 0, last_error `none`; every subscriber count 0.
- so: storms 11 - 1 = 10 (900's storm reaches no handler); weather days 5 - 1 = 4 (day 9 lost); logs core=2 (the reloaded
  core logs `core ready` again); resolver log ends with `core` (quests' `bus` reads `scripts.core` while core is unloaded:
  the resolver is asked and refuses the host name).
- rejected 14 = 11 above + 3 refused callbacks at frame 720: `dropme`, `drop('core')` (both `script is running`) and the
  second `drop('tmp')` (`drop: not loaded: tmp`).

## 10. hog (memory pressure, derived by hand)

hog (1 MB limit) appends one 64 KB string per update (`string.rep('x', 65536)`, ~64 KB plus ~40 bytes of header and
list slot) in a `pcall`; the live script is ~30 KB. Fifteen strings fit (30 KB + 15 x 64 KB = ~1.01 MB), the sixteenth
is refused: `resets` += 1 and the list is dropped. The dropped strings are garbage still counted against the limit, so
the next 64 KB `string.rep` is refused too, unless the failed allocation runs Lua's emergency GC (`tryagain` in
`src/lmem.c`; `string.rep`, `table.concat`, `string.format` and `gsub` build in a `luaL_Buffer`, whose box allocates
through `resizebox` in `src/lauxlib.c`, which retries after an emergency GC since plan 73). With it, the garbage is
freed and frame 17 grows again. So the cycle is 16 frames: 15 growths, then 1 reset (frames 16, 32, ... are the resets).

- Frame 18's `stats` (before frame 18's update) sees 17 updates: grown 16 (frames 1-15 and 17), resets 1: `=16,1`.
- Frame 900: resets = floor(900 / 16) = 56, grown = 900 - 56 = 844: `844,56`. Frame 300 (300 mod 16 = 12: a
  growth) bumps its counter first, then its 2 MB request fails and is not caught (the one `errors hog`); the list is
  untouched, so the cycle goes on. A hog that stopped running, was killed early or lost its recovery shows in the pair.
- Memory windows (section 5): after a full GC the live bytes are the script plus the list, i.e. (frame mod 16) strings
  of 65536 bytes. The hosts subtract (frame mod 16) x 65536 from hog's sample (400, 500, 700, 900 are 0, 4, 12, 4
  strings), leaving the ~30 KB of the script, which must grow by at most 4096 per window like every other mod; garbage that
  survives a full GC would show here.

Repro of the fixed bug: memory 1 MB, `list = {}; for i=1,15 do list[i]=string.rep('x',65536) end`, then `list = {}`,
then `pcall(string.rep, 'x', 65536)` must succeed.

## 11. weaver (coroutines and odd error objects, derived by hand)

weaver runs with policy mod (1 MB, 100000 steps per call, 200000 per frame). Each budget kill (about 100000 steps) has a
frame of its own (650, 651), so the frame budget never runs out.

- 650 `spin`: the coroutine inherits the step hook (`lua_newthread` copies it, src/lstate.c), so its endless loop is killed;
  `coroutine.resume` returns false there, but the kill is sticky on every thread of the script (hlua/hbudget.c: the raise
  sets the count hook to 1 on the raising and the main thread, `hs_arm` on every thread that runs again or gets control
  back from `lua_resume`, and `killed` stays set until the call ends), so the caller raises at its next
  instruction: `!hlua: call step limit exceeded`. 651 `ping`: `=pong` (the next call gets a fresh budget and hook).
- 651 `spinret`: the same coroutine, but the caller returns the resume results at once (`return coroutine.resume(...)` is a
  tail call, so no instruction of the caller runs after the resume). `hs_pcall` sees `killed` still set after a call that
  returned LUA_OK and fails it with the kill's message (errors.md: a script cannot swallow the step-budget errors):
  `!hlua: call step limit exceeded`. Until plan 75's fix round this call returned `=false,hlua: call step limit exceeded`.
- 652 `memco`: 64 KB strings in a coroutine; with ~25 KB of script the 16th is refused (as hog, section 10), `resume` returns
  `false,not enough memory` (the luaL_Buffer message, no position). The strings die with the coroutine: `ping` = `pong`.
- 652 `pcallyield`: Lua 5.4 yields across pcall: the first resume yields `a`, the second passes `x`, the pcall returns
  `true, "xb"`: `=a,true:xb`.
- 652 `nest`: every level resumes a new `coroutine.wrap` of itself; lua_resume refuses once the C-call count reaches
  LUAI_MAXCCALLS (200) with `C stack overflow`, and every wrap level on the way out prefixes `weaver:N: `; `nest` keeps the
  text after the last `: `: `=false,C stack overflow`.
- 652 `closeco`: `coroutine.close` of a suspended coroutine runs its pending `__close`: `=true,yes,dead`.
- 654 `spool.co` reads `scripts.weaver.co`: another script gets a thread proxy (`type` is `userdata`, hlua/hbridge.c), and
  `coroutine.resume`/`status` on it run in weaver, under weaver's budget. The coroutine body is empty, so the resume returns
  `true` and it is `dead`: `=userdata,true,dead`. `spool.thread` calls `scripts.weaver.thread`: the result is the same
  proxy as the exports field (one proxy per thread): `=true,true`.
- 653 `raise(kind)` through the host call, 654 `spool.raise(kind)` through another script (`ok, type(e), e` or `#e` when
  over 64 bytes). hb_copyerror (hlua/hbridge.c) keeps strings whole, formats numbers, and makes any other value
  `(error object is a <type> value)` with `luaL_typename`, which never calls `__tostring`. So: `{}` and a table with a
  `__tostring` give `(error object is a table value)`; `42` gives `42`, a string on the other side; `error(nil)` never reaches
  hlua as nil: Lua 5.4.7 replaces a nil error object with `<no error object>` (src/ldebug.c). `big` raises
  `'BIG' .. string.rep('e', 400000)` with level 0 (no position): 400003 bytes, whole on the other side (`spool` sees
  `#e` = 400003). A 1 MB string does not fit the mod's 1 MB limit, so 400 KB stands in. The host gets the whole text
  (Rust/C# compare it; the C host keeps the first 2047 bytes in its result buffer, so the check is `!BIGeeee`); the frame
  goes on (`ping` = `pong`).

## 12. Sandbox surface (surveyor, surface.txt)

The intruder (frame 250) tries a named list of escapes; this section checks that nothing else exists.
At frame 260 the timeline loads `mods/surveyor.lua` four times (`surv_mod` mod, `surv_private` private, `surv_isolated` isolated,
`surv_trusted` trusted as the contrast) and runs `surface` for each, then unloads all four the same frame (so they are in
no memory window and no summary line).

`survey()` walks breadth-first from `_G` with raw `next` (no `__index`/`__pairs` runs), keys sorted, every table once
(a table reachable twice is listed under its shortest path, e.g. `string`, never `package.loaded.string`); it emits
`<path> <type>` for every key (`a.b`, non-string keys as `a[1]`) and `getmetatable(<path>) <type>` for every walked table
whose `getmetatable` is not nil, walking a metatable that is a table. Two extra roots: `getmetatable('')` (the string
metatable) and `getmetatable(scripts.core)` (a view; `scripts.core error` when the read fails). The result is the sorted
lines joined with `\n`.

`surface.txt`: `<policies> <path> <type>` per line, policies comma-separated, `#` lines ignored. Each host compares exact
set equality and prints the difference. Derivation (from the code, not a run):
- Lua 5.5 library tables (`luaL_Reg` in `src/lbaselib.c`, `lcorolib.c`, `lmathlib.c` without `LUA_COMPAT_MATHLIB`, `loslib.c`,
  `lstrlib.c`, `ltablib.c`, `lutf8lib.c`; trusted also `ldblib.c`, `liolib.c` with `io.stdin/stdout/stderr` userdata,
  `loadlib.c`: `package` with `config/cpath/path` strings, `loaded` (the 10 library tables), empty `preload`, 4 `searchers`, and `require`).
- Untrusted (`hlua/hsafe.c` `hw_applysafe`): no `dofile`, `loadfile`, `collectgarbage`, `string.dump`; `os` only `clock`, `date`,
  `difftime`, `time`; `load` and `setmetatable` wrapped (still functions). PACKAGE/DEBUG/IO are never opened (`hlua_load`).
- `hlua/hworld.c` `hw_prepare` adds `exports` (the surveyor's own 4 exports), `trustedonly` (empty), `scripts` (`hexports.c`:
  its metatable has `__metatable = false`, so `getmetatable(scripts)` is a boolean) and the 10 world-wide callbacks of section 2
  (frame 260: announce still registered, perk not yet and per-script only).
- String metatable (`lstrlib.c`, `LUA_NOCVTS2N` off): `__index` (the `string` table) and the 8 arithmetic metamethods.
- Views hide their metatable (`false`); an isolated (NOIMPORT) script cannot read `scripts.core`: `scripts.core error`.
- mod, private and isolated differ only in that last line: NOEXPORT/NOIMPORT change who may read exports, not the globals.

Also at frame 260 (surv_mod): `rewire` counts the non-nil values of 12 removed names (`dofile`, `loadfile`, `collectgarbage`,
`require`, `io`, `debug`, `package`, `string.dump`, `os.execute`, `os.exit`, `os.getenv`, `os.remove`) through `load` with env `_G`, with
an env whose `__index` is `_G`, and through `local _ENV = setmetatable({}, {__index = _G})`: `0,0,0` (the globals no longer hold them);
`binenv`: a binary chunk with an env argument is still refused (`hs_load` forces mode `t` whatever arguments follow);
`bigrep`: `string.rep('x', 2^31)` asks for 2 GiB, far over the 1 MB limit: the allocator refuses, `not enough memory`.

## 13. loom (coroutines across scripts and the host, derived by hand)

`mods/loom.lua` is loaded at frame 760 (policy mod) as `loom`, `loom_b` and `loom_c`; `quest(b, c)` gets the other two names.

- 760 `loom.nap(1)` from the host is not inside a coroutine: `wait` returns HLUA_YIELD and Lua raises
  `!attempt to yield from outside a coroutine` (plan 90; not a rejection, `rejected` is unchanged).
- 760 `hold loom.quest(loom_b, loom_c)`: the result is the coroutine, `=thread`; the host resumes it the same frame (step 2).
- 760: the coroutine calls `wait(1)` (host callback) and yields 1 to the host: trace `760:1`, wake 761.
- 761: `wait` returns 761 (the resume argument): `start@761`. Then `scripts.loom_b.nap(2)` runs in loom_b and its
  `wait(2)` yields across the script call (plan 89) up to the host: `761:2`, wake 763. Frame 762 does not resume.
- 762: while the coroutine is suspended neither loom nor loom_b is busy: `ping` = `pong` in both.
- 763: `nap` gets 763 and returns `woke@763`. Then `scripts.loom_c.drive(gen, 5)` hands loom's coroutine `gen` to loom_c
  (a thread proxy, plan 91); loom_c resumes it twice and each resume runs in loom: `gen` yields 5 * 2 = 10, then returns
  5 + 10 = 15 and is dead: `true:10:15:dead`. The quest returns `start@761,woke@763,true:10:15:dead`:
  trace `763:done:start@761,woke@763,true:10:15:dead` and the host releases the coroutine.
- 764 `cotrace` `=760:1;761:2;763:done:start@761,woke@763,true:10:15:dead`; the three scripts are unloaded the same frame,
  so they are in no memory window and no summary line (`expected.txt` is unchanged).
