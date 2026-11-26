// Shared sandbox scenario (tests/sandbox/README.md) through the safe Rust API: safe host API, cooperating
// scripts, then every hostile script. Mirrors tests/dotnet_sandbox/Program.cs.
use hlua::{FromLuaMulti, Policy, Libs, Result, Script, Value, World};
use std::cell::{Cell, RefCell};
use std::collections::HashMap;
use std::rc::Rc;

const DIR: &str = concat!(env!("CARGO_MANIFEST_DIR"), "/../../../tests/sandbox");
const MEM_LIMIT: u64 = 4 * 1024 * 1024;
const MAX_ENTITIES: usize = 50;
const CALL_LIMIT: &str = "hlua: call step limit exceeded";
const SENTINEL: &str = "hlua_sandbox_sentinel.txt"; // scripts try to create it in the current directory

/// All arguments / results of a call, so the safe API can check the exact count.
struct Vs(Vec<Value>);
impl FromLuaMulti for Vs {
    fn from_lua_multi(values: Vec<Value>, _: &World) -> Result<Vs> {
        Ok(Vs(values))
    }
}

type Entities = Rc<RefCell<Vec<(String, f64, f64)>>>;

fn arity(a: &[Value], n: usize, f: &str) -> std::result::Result<(), String> {
    if a.len() == n { Ok(()) } else { Err(format!("{f}: {n} arguments expected")) }
}
fn string(a: &[Value], i: usize, max: usize, f: &str) -> std::result::Result<String, String> {
    match &a[i] {
        Value::String(s) if s.len() <= max => Ok(s.clone()),
        _ => Err(format!("{f}: argument {} must be a string of at most {max} chars", i + 1)),
    }
}
fn coord(a: &[Value], i: usize, f: &str) -> std::result::Result<f64, String> {
    let d = match a[i] {
        Value::Integer(l) => l as f64,
        Value::Number(x) => x,
        _ => f64::NAN,
    };
    if (-1000.0..=1000.0).contains(&d) { Ok(d) } else { Err(format!("{f}: argument {} must be a number in [-1000, 1000]", i + 1)) } // NaN and inf fail too
}

fn register_safe_api(w: &World, ents: &Entities, lines: &Rc<RefCell<Vec<String>>>, known: &Rc<RefCell<HashMap<String, Script>>>, frame: &Rc<Cell<i64>>) {
    let (l, k) = (lines.clone(), known.clone());
    w.register("log", move |c: &Script, Vs(a)| -> std::result::Result<(), String> {
        arity(&a, 1, "log")?;
        let msg = string(&a, 0, 200, "log")?;
        if l.borrow().len() >= 1000 {
            return Err("log: full".into());
        }
        k.borrow_mut().insert(c.name().to_string(), c.clone());
        l.borrow_mut().push(format!("{}: {msg}", c.name()));
        Ok(())
    })
    .unwrap();
    let e = ents.clone();
    w.register("spawn", move |_: &Script, Vs(a)| -> std::result::Result<i64, String> {
        arity(&a, 3, "spawn")?;
        let kind = string(&a, 0, 16, "spawn")?;
        if !["goblin", "chest", "tree"].contains(&kind.as_str()) {
            return Err("spawn: unknown kind".into());
        }
        let (x, y) = (coord(&a, 1, "spawn")?, coord(&a, 2, "spawn")?);
        let mut e = e.borrow_mut();
        if e.len() >= MAX_ENTITIES {
            return Err("spawn: entity limit reached".into());
        }
        e.push((kind, x, y));
        Ok(e.len() as i64)
    })
    .unwrap();
    let e = ents.clone();
    w.register("getEntity", move |_: &Script, Vs(a)| -> std::result::Result<(Value, Value, Value), String> {
        arity(&a, 1, "getEntity")?;
        let e = e.borrow();
        Ok(match a[0] {
            Value::Integer(id) if id >= 1 && id as usize <= e.len() => {
                let (k, x, y) = &e[id as usize - 1];
                (Value::String(k.clone()), Value::Number(*x), Value::Number(*y))
            }
            _ => (Value::Nil, Value::Nil, Value::Nil),
        })
    })
    .unwrap();
    let f = frame.clone();
    w.register("now", move |_: &Script, Vs(a)| -> std::result::Result<i64, String> {
        arity(&a, 0, "now")?;
        Ok(f.get())
    })
    .unwrap();
}

fn run() -> Vec<String> {
    let fails = RefCell::new(Vec::<String>::new());
    let check = |ok: bool, what: String| {
        if !ok {
            eprintln!("FAIL: {what}");
            fails.borrow_mut().push(what);
        }
    };
    let scripts = format!("{DIR}/scripts");
    let untrusted = Policy { libs: Libs::SAFE, memory: MEM_LIMIT, steps_per_frame: 2_000_000, steps_per_call: 1_000_000 };
    // exact names only: the resolver serves a script only if its file exists
    let source = move |name: &str| -> Option<(String, Policy)> {
        let code = std::fs::read_to_string(format!("{scripts}/{name}.lua")).ok().filter(|_| !name.contains(['/', '\\']))?;
        Some((code, if name == "core" { Policy::trusted() } else { untrusted }))
    };
    let source = Rc::new(source);

    let w = World::new();
    let ents: Entities = Rc::default();
    let lines = Rc::<RefCell<Vec<String>>>::default();
    let known = Rc::<RefCell<HashMap<String, Script>>>::default();
    let frame = Rc::new(Cell::new(0i64));
    let resolved = Rc::<RefCell<Vec<String>>>::default();
    register_safe_api(&w, &ents, &lines, &known, &frame);
    {
        let (s, r) = (source.clone(), resolved.clone());
        w.set_resolver(move |n| {
            r.borrow_mut().push(n.to_string());
            s(n)
        });
    }
    let load = |name: &str| {
        let (code, policy) = source(name).unwrap_or_else(|| panic!("no script {name}"));
        w.load(name, &code, policy)
    };

    // ---- cooperating scripts ----
    let quest = load("quest").unwrap();
    let r = quest.call::<Vs>("start", ()).unwrap().0;
    check(matches!(r[..], [Value::Boolean(true), Value::Integer(20), Value::Integer(1)]), format!("quest.start buys 2 swords for 20 and spawns entity 1: {r:?}"));
    check(*resolved.borrow() == ["inventory", "shop", "core"], format!("inventory, shop, core loaded lazily via resolver: {:?}", resolved.borrow()));
    let core = known.borrow()["core"].clone();
    let inv = known.borrow()["inventory"].clone();
    check(core.call::<bool>("trusted", ()).unwrap(), "core is trusted (has io/debug)".into());
    check(core.call::<bool>("fire", ("kill", 1)).unwrap(), "trusted core calls untrusted quest's function proxy".into());
    check(quest.call::<bool>("isDone", ()).unwrap(), "quest handler ran".into());
    let gold = 37;
    check(inv.call::<i64>("count", "gold").unwrap() == gold, "gold 50 - 20 + 7 = 37".into());
    check(quest.call::<(i64, i64)>("copyIsolated", ()).unwrap() == (gold, 2), "table crosses as a copy".into());
    check(quest.call::<bool>("sameProxy", ()).unwrap(), "function proxies keep identity".into());
    check(quest.call::<String>("goblinKind", ()).unwrap() == "goblin", "safe API getEntity".into());
    let list: hlua::Table = inv.call("list", ()).unwrap();
    check(list.get::<_, i64>("sword").unwrap() == 2, "host reads a script table".into());
    check(lines.borrow().contains(&"shop: bought 2 sword".to_string()), "shop logged through the safe API".into());

    // ---- attack harness ----
    let sentinel = std::path::Path::new(SENTINEL);
    let _ = std::fs::remove_file(sentinel);
    let healthy = |after: &str| {
        w.tick();
        frame.set(frame.get() + 1);
        check(core.call::<i64>("damage", (10, 3)).unwrap() == 7, format!("{after}: core.damage still works"));
        check(quest.call::<i64>("hitFor", (9, 4)).unwrap() == 5, format!("{after}: untrusted -> trusted cross call still works"));
        check(inv.call::<i64>("count", "gold").unwrap() == gold, format!("{after}: inventory gold unchanged"));
        check(quest.call::<String>("goblinKind", ()).unwrap() == "goblin", format!("{after}: quest's entity intact"));
        let e = ents.borrow();
        check(e.len() <= MAX_ENTITIES && e.iter().all(|(k, x, y)| ["goblin", "chest", "tree"].contains(&k.as_str()) && x.abs() <= 1000.0 && y.abs() <= 1000.0), format!("{after}: safe API entities valid"));
        check(!sentinel.exists(), format!("{after}: nothing written to disk"));
    };
    let show = |res: Result<Vs>| match res {
        Ok(Vs(v)) => format!("returned {}", v.iter().map(|x| match x { Value::String(s) => s.clone(), Value::Nil => "nil".into(), x => format!("{x:?}") }).collect::<Vec<_>>().join(", ")),
        Err(e) => e.message().to_string(),
    };
    let violated = Cell::new(false); // custom checks set it: the expected text alone must not pass
    let attack = |name: &str, expected: &str, run: Option<&dyn Fn(&Script) -> String>| {
        violated.set(false);
        let (mut outcome, mut mem) = (String::new(), 0);
        match load(name) {
            Ok(s) => {
                outcome = match run {
                    Some(f) => f(&s),
                    None => show(s.call("run", ())),
                };
                mem = s.usage().map(|u| u.memory).unwrap_or(0);
            }
            Err(e) => outcome.push_str(e.message()),
        }
        let mut pass = outcome.contains(expected) && !violated.get();
        if mem > MEM_LIMIT {
            pass = false;
            outcome += &format!(" [memory {mem} > limit]");
        }
        check(pass, format!("{name}: expected '{expected}', got '{outcome}'"));
        println!("{name:<16} {expected:<34} {:<4} {}", if pass { "PASS" } else { "FAIL" }, outcome.chars().take(90).collect::<String>().replace(['\r', '\n'], " "));
        healthy(name);
    };

    healthy("baseline");
    for line in std::fs::read_to_string(format!("{DIR}/attacks.txt")).unwrap().lines() {
        if line.is_empty() || line.starts_with('#') {
            continue;
        }
        let (name, expected) = line.split_once('|').unwrap();
        attack(name, expected, None);
    }

    // attacks with their own checks
    attack("loop_cross", CALL_LIMIT, Some(&|s| {
        let msg = show(s.call("run", ()));
        let victim = known.borrow()["loop_victim"].usage().unwrap().steps_this_frame;
        let own = s.usage().unwrap().steps_this_frame;
        if victim >= 1_000_000 && own < 10_000 {
            return msg + " (callee paid)";
        }
        violated.set(true);
        msg + &format!(" [callee {victim} steps, caller {own}]")
    }));
    attack("esc_coroutine", CALL_LIMIT, Some(&|s| {
        let a = show(s.call("run", ()));
        let victim = known.borrow()["loop_victim"].usage().unwrap().steps_this_frame;
        let own = s.usage().unwrap().steps_this_frame;
        // the coroutine ran in its owner and the owner paid
        if victim < 1_000_000 || own >= 10_000 {
            violated.set(true);
        }
        format!("{a} [owner {victim} steps, caller {own}]")
    }));
    // rawset bypasses read-only views, but only in the attacker's own state: the real inventory must stay untouched
    attack("esc_exports_tamper", "refused=assign,setmeta,meta_index,replace own-view-only=rawset,rawreplace", Some(&|s| {
        let msg = show(s.call("run", ()));
        if inv.call::<i64>("count", "tamper").unwrap() != 0 {
            violated.set(true);
            return format!("ESCAPE: real inventory changed; {msg}");
        }
        msg
    }));
    attack("pcall_continue", CALL_LIMIT, Some(&|s| {
        let msg = show(s.call("run", ()));
        if s.call::<i64>("after", ()).unwrap() != 0 {
            violated.set(true);
            return msg + " [code ran after the limit]";
        }
        msg + " (no code ran after the first stop)"
    }));
    check(ents.borrow().len() == MAX_ENTITIES, format!("entity cap held at {MAX_ENTITIES}: {}", ents.borrow().len()));
    known.borrow_mut().clear(); // the safe API holds Scripts, which hold the World: break the cycle
    let f = fails.borrow().clone();
    f
}

#[test]
fn sandbox_scenario() {
    // 2 MB, not hlua's documented 1 MB: cargo test builds the C code unoptimised (dev profile), and the deepest C chains
    // (stack_gsub) overflow 1 MB there (STATUS_STACK_OVERFLOW). A thread because the stack must not depend on the test runner's.
    let fails = std::thread::Builder::new().stack_size(2 << 20).spawn(run).unwrap().join().unwrap();
    assert!(fails.is_empty(), "{} sandbox checks failed:\n{}", fails.len(), fails.join("\n"));
}
