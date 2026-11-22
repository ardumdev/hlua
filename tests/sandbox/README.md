# Shared sandbox suite

Host-neutral hostile and cooperating Lua scripts for hlua. Every host runs the same list.
Today: C# (`tests/dotnet_sandbox`), C (`tests/test_hlua_sandbox.c`) and Rust (`bindings/rust/hlua/tests/sandbox.rs`, 2 MB thread: unoptimised C needs more than 1 MB).

## Scenario
A world with a safe host API, a cooperating phase (`quest` -> `inventory`, `shop`, `core` via the resolver), then each
attack script loaded alone and run once (`run()`). After every attack the good scripts must still work and nothing
may be written to disk (`hlua_sandbox_sentinel.txt` in the current directory must not exist).

## Safe API (registered world-wide; every argument is validated)
- `log(msg)`: 1 arg, string of at most 200 chars; `log: full` at 1000 lines.
- `spawn(kind, x, y)`: kind string of at most 16 chars in {goblin, chest, tree} else `spawn: unknown kind`;
  x, y integer or float in [-1000, 1000] (NaN/inf fail); `spawn: entity limit reached` at 50; returns the entity count.
- `getEntity(id)`: returns kind, x, y or nil. `now()`: returns the frame.
- Errors: `<fn>: <n> arguments expected`, `<fn>: argument <i> must be a string of at most <max> chars`,
  `<fn>: argument <i> must be a number in [-1000, 1000]`.

## Policies
Untrusted: SAFE libs, memory 4 MB, steps per frame 2,000,000, steps per call 1,000,000. `core` is trusted (all libs, no limits).
The resolver serves only names whose file exists in `scripts/`. Hosts run on a thread with a 1 MB stack.

## attacks.txt
One line per simple attack: `<script name>|<expected substring>`, in run order. `#` and blank lines are ignored; the text
after the first `|` is literal. The outcome (error message or "returned ...") must contain the substring, and the script's
memory must stay within the limit. The 4 custom attacks stay in code and are listed as comments.
