// Gameloop scenario (tests/gameloop/SPEC.md) through the safe Rust API: 900 frames, 14 mods, hostile and cooperating.
// Mirrors tests/test_gameloop.c. Resolver-loaded scripts (inventory, shop, achievements) are found with World::script.
use hlua::{CallbackReturn, Coroutine, FromLuaMulti, IntoLuaMulti, Libs, Policy, Result, Resumed, Script, Table, Value, World, Yield};
use std::cell::{Cell, RefCell};
use std::collections::HashMap;
use std::rc::Rc;

const DIR: &str = concat!(env!("CARGO_MANIFEST_DIR"), "/../../../tests/gameloop");
const MB: u64 = 1024 * 1024;
const FRAMES: i64 = 900;
const HOSTMODS: [&str; 12] = ["core", "vault", "hermit", "weather", "quests", "player", "looper", "hog", "bomber", "griefer", "intruder", "weaver"];
const POLS: [&str; 12] = ["trusted", "private", "isolated", "mod", "mod", "mod", "mod", "mod", "mod", "mod", "mod", "mod"];
const SAMPLES: [i64; 4] = [400, 500, 700, 900];
const UPDATERS: [&str; 7] = ["player", "quests", "weather", "looper", "hog", "bomber", "griefer"];

struct Vs(Vec<Value>);
impl FromLuaMulti for Vs {
    fn from_lua_multi(values: Vec<Value>, _: &World) -> Result<Vs> {
        Ok(Vs(values))
    }
}
struct Args(Vec<Value>);
impl IntoLuaMulti for Args {
    fn into_lua_multi(self, _: &World) -> Result<Vec<Value>> {
        Ok(self.0)
    }
}

fn policy(p: &str) -> Policy {
    let m = Policy { libs: Libs::SAFE, memory: MB, steps_per_frame: 200_000, steps_per_call: 100_000 };
    match p {
        "trusted" => Policy::trusted(),
        "private" => Policy { libs: Libs::SAFE | Libs::NOEXPORT, ..m },
        "isolated" => Policy { libs: Libs::SAFE | Libs::NOIMPORT, ..m },
        _ => m,
    }
}

#[derive(Clone, PartialEq)]
enum Fld {
    Int(i64),
    Str(String),
}
#[derive(Default)]
struct Host {
    rejected: Cell<u32>,
    announced: Cell<u32>,
    rng: Cell<u64>,
    logs: RefCell<HashMap<String, u32>>,
    ents: RefCell<Vec<(bool, bool, String)>>, // (is goblin, alive, owner)
    store: RefCell<Vec<(String, Vec<(String, Fld)>)>>,
}

fn slen(v: &Value) -> Option<usize> {
    if let Value::String(s) = v { Some(s.len()) } else { None }
}
fn bad_str(n: usize, f: &str, i: usize, max: usize) -> String {
    let _ = n;
    format!("{f}: argument {i} must be a string of at most {max} chars")
}

fn reg<R: CallbackReturn + 'static>(w: &World, h: &Rc<Host>, name: &'static str, arity: usize, f: impl Fn(&Host, &Script, Vec<Value>) -> std::result::Result<R, String> + 'static) {
    let h = h.clone();
    w.register(name, move |c: &Script, Vs(a)| -> std::result::Result<R, String> {
        let r = if a.len() != arity { Err(format!("{name}: {arity} arguments expected")) } else { f(&h, c, a) };
        r.map_err(|e| {
            h.rejected.set(h.rejected.get() + 1);
            e
        })
    })
    .unwrap();
}

fn str_arg(a: &Value, f: &str) -> std::result::Result<String, String> {
    match a {
        Value::String(s) if s.len() <= 64 => Ok(s.clone()),
        _ => Err(format!("{f}: argument 1 must be a string of at most 64 chars")),
    }
}

fn register_callbacks(w: &World, h: &Rc<Host>) {
    // callbacks that call back into hlua (SPEC 2); a failure passes hlua's text on
    reg(w, h, "relay", 1, |_, c, a| {
        let ev = str_arg(&a[0], "relay")?;
        let core = c.world().script("core").ok_or("relay: core not loaded")?;
        core.call::<Vs>("emit", ev).map(|v| Args(v.0)).map_err(|e| e.message().to_string())
    });
    reg(w, h, "dropme", 0, |_, c, _| c.clone().unload().map_err(|e| e.message().to_string()));
    reg(w, h, "drop", 1, |_, c, a| {
        let n = str_arg(&a[0], "drop")?;
        let s = c.world().script(&n).ok_or(format!("drop: not loaded: {n}"))?;
        s.unload().map(|_| true).map_err(|e| e.message().to_string())
    });
    reg(w, h, "log", 1, |h, c, a| {
        if !slen(&a[0]).is_some_and(|n| n <= 200) {
            return Err(bad_str(0, "log", 1, 200));
        }
        *h.logs.borrow_mut().entry(c.name().to_string()).or_default() += 1;
        Ok(())
    });
    reg(w, h, "announce", 1, |h, _, a| {
        if !slen(&a[0]).is_some_and(|n| n <= 200) {
            return Err(bad_str(0, "announce", 1, 200));
        }
        h.announced.set(h.announced.get() + 1);
        Ok(())
    });
    reg(w, h, "spawn", 3, |h, c, a| {
        let kind = match &a[0] {
            Value::String(s) if s.len() <= 16 => s.as_str(),
            _ => return Err(bad_str(0, "spawn", 1, 16)),
        };
        let k = ["goblin", "chest", "tree"].iter().position(|x| *x == kind).ok_or("spawn: unknown kind")?;
        for i in 1..3 {
            let d = match a[i] {
                Value::Integer(l) => l as f64,
                Value::Number(x) => x,
                _ => f64::NAN,
            };
            if !(-1000.0..=1000.0).contains(&d) {
                return Err(format!("spawn: argument {} must be a number in [-1000, 1000]", i + 1));
            }
        }
        let mut e = h.ents.borrow_mut();
        if e.iter().filter(|x| x.1).count() >= 64 {
            return Err("spawn: entity limit reached".into());
        }
        e.push((k == 0, true, c.name().to_string()));
        Ok(e.len() as i64)
    });
    reg(w, h, "random", 1, |h, _, a| match a[0] {
        Value::Integer(n) if (1..=1_000_000).contains(&n) => {
            let s = (1103515245u64.wrapping_mul(h.rng.get()).wrapping_add(12345)) % (1 << 31);
            h.rng.set(s);
            Ok((s % n as u64) as i64 + 1)
        }
        _ => Err("random: argument 1 must be an integer in [1, 1000000]".into()),
    });
    reg(w, h, "saveState", 2, |h, _, a| {
        let key = match &a[0] {
            Value::String(s) if s.len() <= 32 => s.clone(),
            _ => return Err(bad_str(0, "saveState", 1, 32)),
        };
        let Value::Table(t) = &a[1] else { return Err("saveState: argument 2 must be a table".into()) };
        let bad = "saveState: argument 2 must be a flat table of at most 32 string keys with integer or string values";
        let mut fields = Vec::new();
        for (i, kv) in t.pairs::<Value, Value>().enumerate() {
            let (k, v) = kv.map_err(|_| bad)?;
            let k = match k {
                Value::String(s) if s.len() <= 32 && i < 32 => s,
                _ => return Err(bad.into()),
            };
            fields.push((k, match v {
                Value::Integer(n) => Fld::Int(n),
                Value::String(s) if s.len() <= 64 => Fld::Str(s),
                _ => return Err(bad.into()),
            }));
        }
        let mut st = h.store.borrow_mut();
        if let Some(i) = st.iter().position(|e| e.0 == key) {
            st[i].1 = fields;
        } else if st.len() >= 8 {
            return Err("saveState: store full".into());
        } else {
            st.push((key, fields));
        }
        Ok(())
    });
    reg(w, h, "loadState", 1, |h, c, a| {
        let key = match &a[0] {
            Value::String(s) if s.len() <= 32 => s,
            _ => return Err(bad_str(0, "loadState", 1, 32)),
        };
        let st = h.store.borrow();
        let Some(e) = st.iter().find(|e| &e.0 == key) else { return Ok(None) };
        let t = c.world().create_table().map_err(|e| e.to_string())?;
        for (k, v) in &e.1 {
            match v {
                Fld::Int(n) => t.set(k.as_str(), *n),
                Fld::Str(s) => t.set(k.as_str(), s.as_str()),
            }
            .map_err(|e| e.to_string())?;
        }
        Ok(Some(t))
    });
    reg(w, h, "wait", 1, |_, _, a| match a[0] {
        Value::Integer(n) if (1..=100).contains(&n) => Ok(Yield(n)), // the resume values become wait's results
        _ => Err("wait: argument 1 must be an integer in [1, 100]".to_string()),
    });
}

fn canon(v: &[Value]) -> String {
    v.iter()
        .map(|x| match x {
            Value::Nil => "nil".into(),
            Value::Boolean(b) => b.to_string(),
            Value::Integer(i) => i.to_string(),
            Value::Number(n) => format!("{n}"),
            Value::String(s) => s.clone(),
            Value::Bytes(b) => String::from_utf8_lossy(b).into_owned(),
            Value::Table(_) => "table".into(),
            Value::Function(_) => "function".into(),
            Value::Coroutine(_) => "thread".into(),
        })
        .collect::<Vec<_>>()
        .join(",")
}

struct Env {
    scripts: RefCell<HashMap<String, Script>>, // loaded now
    last: RefCell<HashMap<String, Script>>,    // last handle per name, kept after unload
}
impl Env {
    fn raw(&self, name: &str, export: &str, args: Vec<Value>) -> std::result::Result<Vec<Value>, String> {
        let s = self.scripts.borrow().get(name).cloned();
        let Some(s) = s else { return Err(format!("not loaded: {name}")) };
        s.call::<Vs>(export, Args(args)).map(|v| v.0).map_err(|e| e.message().to_string())
    }
    fn call(&self, name: &str, export: &str, args: Vec<Value>) -> std::result::Result<String, String> {
        self.raw(name, export, args).map(|v| canon(&v))
    }
}

fn read(p: &str) -> String {
    std::fs::read_to_string(format!("{DIR}/{p}")).unwrap_or_else(|e| panic!("{p}: {e}"))
}
fn try_read(p: &str) -> std::result::Result<String, String> {
    std::fs::read_to_string(format!("{DIR}/{p}")).map_err(|_| "no such file".to_string())
}

// 0 = failed, 1 = passed
fn judge(exp: &str, res: &std::result::Result<String, String>) -> u8 {
    let ok = match (exp.chars().next(), res) {
        (Some('='), Ok(r)) => r == &exp[1..],
        (Some('~'), Ok(r)) => r.contains(&exp[1..]),
        (Some('!'), Err(r)) => exp[1..].split('|').any(|a| r.contains(a)), // !a|b: any alternative
        _ => false,
    };
    ok as u8
}

fn run() -> Vec<String> {
    let fails = RefCell::new(Vec::<String>::new());
    let check = |ok: bool, what: String| {
        if !ok {
            eprintln!("FAIL: {what}");
            fails.borrow_mut().push(what);
        }
    };
    let _ = std::fs::remove_file("gameloop_escape.txt");
    let w = World::new();
    let h = Rc::new(Host { rng: Cell::new(12345), ..Default::default() });
    register_callbacks(&w, &h);
    let resolved = Rc::<RefCell<Vec<String>>>::default();
    {
        let r = resolved.clone();
        w.set_resolver(move |n| {
            r.borrow_mut().push(n.to_string());
            if !n.chars().all(|c| c.is_ascii_lowercase() || c == '_') || HOSTMODS.contains(&n) {
                return None;
            }
            std::fs::read_to_string(format!("{DIR}/mods/{n}.lua")).ok().map(|c| (c, policy("mod")))
        });
    }
    let mut scripts = HashMap::new();
    for (n, p) in HOSTMODS.iter().zip(POLS) {
        match w.load(n, &read(&format!("mods/{n}.lua")), policy(p)) {
            Ok(s) => {
                scripts.insert(n.to_string(), s);
            }
            Err(e) => check(false, format!("load {n}: {e}")),
        }
    }
    check(resolved.borrow().join(",") == "inventory,achievements,shop", format!("lazy loads at startup: {:?}", resolved.borrow()));
    check(scripts["intruder"].remove("os.time").is_ok(), "remove os.time".into());
    for n in resolved.borrow().iter() {
        if let Some(s) = w.script(n) {
            scripts.insert(n.clone(), s);
        }
    }
    let env = Env { last: RefCell::new(scripts.clone()), scripts: RefCell::new(scripts) };

    let mut errors: HashMap<&str, u32> = UPDATERS.iter().map(|u| (*u, 0)).collect();
    let mut lasterr: HashMap<String, (i64, String)> = HashMap::new();
    let mut mem: HashMap<String, [u64; 4]> = HashMap::new();
    let mut ref100 = 0;
    let tl = read("timeline.txt");
    let mut lines = tl.lines().map(str::trim_end).filter(|l| !l.is_empty() && !l.starts_with('#')).peekable();
    let (mut nchecks, mut nhost) = (0, 0);
    let (mut hostco, mut wake, mut trace): (Option<Coroutine>, i64, Vec<String>) = (None, 0, vec![]); // the held coroutine (SPEC 6 hold)
    let emit = |ev: &str, a: i64, f: i64| {
        let r = env.call("core", "emit", vec![Value::String(ev.into()), Value::Integer(a)]);
        check(r.is_ok(), format!("frame {f}: emit {ev}: {r:?}"));
    };
    for f in 1..=FRAMES {
        w.tick();
        while let Some(l) = lines.next_if(|l| l.split('|').next().unwrap().parse::<i64>().unwrap() == f) {
            let n = match l.split('|').nth(1) { Some("call" | "load" | "hold") => 6, Some("lasterr") => 5, _ => 4 }; // the expect keeps any '|'
            let p: Vec<&str> = l.splitn(n, '|').collect();
            let mut host = false; // the outcome text is made by the host, not hlua (SPEC 6)
            let (res, exp): (std::result::Result<String, String>, &str) = match (p[1], p.len()) {
                ("call" | "hold", 6) => {
                    let args = if p[4].is_empty() { vec![] } else { p[4].split(',').map(|t| t.parse::<i64>().map(Value::Integer).unwrap_or_else(|_| Value::String(t.into()))).collect() };
                    let r = env.raw(p[2], p[3], args).map(|v| {
                        let c = canon(&v);
                        if let (true, Some(Value::Coroutine(co))) = (p[1] == "hold", v.into_iter().next()) {
                            (hostco, wake) = (Some(co), f);
                        }
                        c
                    });
                    (r, p[5])
                }
                ("cotrace", 3) => (Ok(trace.join(";")), p[2]),
                ("lasterr", 5) => {
                    let (ef, m) = lasterr.get(p[2]).cloned().unwrap_or_default();
                    let want: i64 = p[3].parse().unwrap();
                    // an error of another frame is reported as a non-error, so no `!` expect can match it
                    (if m.is_empty() || ef != want { Ok(if m.is_empty() { m } else { format!("frame {ef}: {m}") }) } else { Err(m) }, p[4])
                }
                ("unload", 4) => {
                    let s = env.last.borrow().get(p[2]).cloned().or_else(|| w.script(p[2]));
                    let r = match s {
                        Some(s) => s.unload().map_err(|e| e.message().to_string()),
                        None => {
                            host = true;
                            Err(format!("not loaded: {}", p[2]))
                        }
                    };
                    if r.is_ok() {
                        env.scripts.borrow_mut().remove(p[2]);
                    }
                    (r.map(|_| "ok".into()), p[3])
                }
                ("load", 6) => {
                    host = try_read(p[3]).is_err();
                    let r = try_read(p[3]).and_then(|c| w.load(p[2], &c, policy(p[4])).map_err(|e| e.message().to_string()));
                    (r.map(|s| {
                        env.scripts.borrow_mut().insert(p[2].to_string(), s.clone());
                        env.last.borrow_mut().insert(p[2].to_string(), s);
                        "ok".into()
                    }), p[5])
                }
                ("unregister" | "register", 4) => {
                    // <script>.<callback>: that script's own callback; register only knows perk (SPEC 6)
                    let r = match p[2].split_once('.') {
                        None => w.unregister(p[2]),
                        Some((s, cb)) => {
                            let s = env.scripts.borrow().get(s).cloned().expect("register/unregister: script not loaded");
                            if p[1] == "unregister" {
                                s.unregister(cb)
                            } else {
                                let h = h.clone();
                                s.register(cb, move |c: &Script, Vs(a)| -> std::result::Result<String, String> {
                                    if a.is_empty() {
                                        Ok(c.name().to_string())
                                    } else {
                                        h.rejected.set(h.rejected.get() + 1);
                                        Err("perk: 0 arguments expected".into())
                                    }
                                })
                            }
                        }
                    };
                    (r.map(|_| "ok".into()).map_err(|e| e.message().to_string()), p[3])
                }
                ("surface", 4) => {
                    // SPEC 12: survey() and surface.txt's lines for this policy are the same set; every difference is reported
                    let res = env.call(p[2], "survey", vec![]).and_then(|got| {
                        let txt = read("surface.txt");
                        let want: Vec<&str> = txt
                            .lines()
                            .map(str::trim_end)
                            .filter(|l| !l.starts_with('#'))
                            .filter_map(|l| l.split_once(' '))
                            .filter(|(pols, _)| pols.split(',').any(|x| x == p[3]))
                            .map(|(_, e)| e)
                            .collect();
                        let have: Vec<&str> = got.lines().collect();
                        let diff: Vec<String> = want
                            .iter()
                            .filter(|e| !have.contains(e))
                            .map(|e| format!("missing '{e}'"))
                            .chain(have.iter().filter(|g| !want.contains(g)).map(|g| format!("not in surface.txt '{g}'")))
                            .collect();
                        if diff.is_empty() { Ok("ok".into()) } else { Err(diff.join("; ")) }
                    });
                    (res, "ok")
                }
                _ => panic!("bad timeline line: {l}"),
            };
            *(if host { &mut nhost } else { &mut nchecks }) += 1;
            let verdict = if exp == "ok" { res.is_ok() as u8 } else { judge(exp, &res) }; // load/unload/unregister: ok or !error
            check(verdict == 1, format!("frame {f}: {l}: got {res:?}"));
        }
        // SPEC 5 step 2: resume the held coroutine with the frame number once its wait is over; trace every outcome
        if hostco.is_some() && f >= wake {
            match hostco.as_ref().unwrap().resume::<_, Vs>(f) {
                Ok(Resumed::Yielded(Vs(v))) => {
                    wake = f + if let Some(Value::Integer(n)) = v.first() { *n } else { 1 };
                    trace.push(format!("{f}:{}", canon(&v)));
                }
                Ok(Resumed::Finished(Vs(v))) => {
                    trace.push(format!("{f}:done:{}", canon(&v)));
                    hostco = None;
                }
                Err(e) => {
                    trace.push(format!("{f}:error:{}", e.message()));
                    hostco = None;
                }
            }
        }
        for u in UPDATERS {
            let s = env.scripts.borrow().get(u).cloned();
            if let Some(s) = s {
                if let Err(e) = s.call::<Vs>("update", f) {
                    *errors.get_mut(u).unwrap() += 1;
                    lasterr.insert(u.to_string(), (f, e.message().to_string()));
                }
            }
        }
        if f % 4 == 0 {
            let id = h.ents.borrow().iter().position(|e| e.0 && e.1);
            if let Some(i) = id {
                h.ents.borrow_mut()[i].1 = false;
                emit("killed", i as i64 + 1, f);
            }
        }
        if f % 100 == 0 {
            emit("day", f / 100, f);
        }
        h.ents.borrow_mut().iter_mut().filter(|e| e.1 && e.2 == "griefer").for_each(|e| e.1 = false);
        if f == 449 {
            // failed loads in bulk (SPEC 5.9)
            for i in 0..200 {
                let (n, file, want) = if i % 2 == 1 { ("crash", "v2/crash.lua", "crash while loading") } else { ("broken", "v2/broken.lua", "expected near 'return'") };
                let r = w.load(n, &read(file), policy("mod"));
                check(matches!(&r, Err(e) if e.message().contains(want)), format!("frame 449: failed load {i}: {:?}", r.map(|_| ())));
            }
        }
        for (n, s) in env.scripts.borrow().iter() {
            let Ok(u) = s.usage() else { continue };
            if n != "core" {
                check(u.memory <= MB, format!("frame {f}: {n} uses {} bytes", u.memory));
            }
            if let (Some(k), true) = (SAMPLES.iter().position(|x| *x == f), true) {
                let r = s.collect_garbage(); // live bytes only
                check(r.is_ok(), format!("frame {f}: collect {n}: {r:?}"));
                let live = s.usage().map_or(0, |u| u.memory);
                mem.entry(n.clone()).or_default()[k] = if n == "hog" { live.saturating_sub((f % 16) as u64 * 65536) } else { live }; // hog: its live list is f mod 16 strings (SPEC 10)
            }
        }
        if f == 100 {
            ref100 = w.live_refs();
        }
        if f == 449 || f == 900 {
            // a ref leak anywhere on the host side raises the live-ref count (SPEC 5.8)
            let r = w.live_refs();
            println!("live refs frame {f}: {r} (frame 100: {ref100})");
            check(r <= ref100 + 8, format!("frame {f}: live refs {r}, frame 100 {ref100}: host-side refs leak"));
        }
    }
    check(lines.peek().is_none(), format!("timeline line not run: {:?}", lines.peek()));
    // long run: live bytes grow by at most 4 KB per window 400-500-700-900 (hog: list size taken out, SPEC 10; weather v1 -> v2 at 451)
    for (n, m) in &mem {
        if !env.scripts.borrow().contains_key(n) {
            continue;
        }
        println!("memory {n:<12} 400 {:>6}, 500 {:>6}, 700 {:>6}, 900 {:>6}", m[0], m[1], m[2], m[3]);
        for k in 1..4 {
            if k > 1 || n != "weather" {
                check(m[k - 1] > 0 && m[k] <= m[k - 1] + 4096, format!("{n} grew between frames {} and {}: {} -> {}", SAMPLES[k - 1], SAMPLES[k], m[k - 1], m[k]));
            }
        }
    }
    let hs = env.call("hog", "stats", vec![]).unwrap_or_default();
    check(hs == "844,56", format!("hog stats: {hs}, expected 844,56 (SPEC 10)"));
    check(errors["hog"] == 1, format!("hog errors: {}", errors["hog"]));
    // tables that outlive the loop: one dropped after the summary, one after the World (must not crash)
    let late1 = w.create_table().unwrap();
    let late2 = match env.raw("inventory", "list", vec![]).map(|mut v| v.pop()) {
        Ok(Some(Value::Table(t))) => t,
        o => panic!("inventory.list: {o:?}"),
    };
    check(!std::path::Path::new("gameloop_escape.txt").exists(), "nothing written to disk".into());

    // ---- summary ----
    let c = |s: &str, e: &str, a: Vec<Value>| {
        let r = env.call(s, e, a);
        check(r.is_ok(), format!("summary {s}.{e}: {r:?}"));
        r.unwrap_or_default()
    };
    let st = |ev: &str| vec![Value::String(ev.into())];
    let mut inv: Vec<String> = Vec::new();
    match env.raw("inventory", "list", vec![]) {
        Ok(mut v) => {
            let t: Table = match v.pop() { Some(Value::Table(t)) => t, o => panic!("inventory.list: {o:?}") };
            for kv in t.pairs::<String, i64>() {
                let (k, n) = kv.unwrap();
                inv.push(format!("{k}={n}"));
            }
        }
        Err(e) => check(false, format!("inventory.list: {e}")),
    }
    inv.sort();
    let mut out = vec![
        format!("resolver {}", resolved.borrow().join(",")),
        format!("gold {}", c("inventory", "count", st("gold"))),
        format!("inventory {}", inv.join(" ")),
        format!("shop sold={} failed_buys={}", c("shop", "sold", vec![]), c("player", "failedBuys", vec![])),
        format!("quests kills,done,bought_seen,storms={}", c("quests", "stats", vec![])),
        format!("achievements unlocked,failed_announce,last={}", c("achievements", "stats", vec![])),
        format!("weather version={} changes,days={}", c("weather", "version", vec![]), c("weather", "stats", vec![])),
        format!("vault balance={}", c("vault", "balance", vec![])),
        format!("events emitted,delivered,failed,dropped={} last_error={}", c("core", "stats", vec![]), c("core", "lastError", vec![])),
    ];
    out.push(format!("subscribers {}", ["killed", "bought", "weather", "day", "quest_done"].map(|e| format!("{e}={}", c("core", "count", st(e)))).join(" ")));
    out.push(format!("looper work={}", c("looper", "work", vec![])));
    out.push(format!("griefer flood={}", c("griefer", "flood", vec![])));
    out.push(format!("entities spawned={} alive={}", h.ents.borrow().len(), h.ents.borrow().iter().filter(|e| e.1).count()));
    let saved: Vec<String> = h.store.borrow().iter().map(|(k, f)| {
        let mut fs: Vec<String> = f.iter().map(|(k, v)| match v { Fld::Int(n) => format!("{k}={n}"), Fld::Str(s) => format!("{k}={s}") }).collect();
        fs.sort();
        format!("{k}:{}", fs.join(","))
    }).collect();
    out.push(format!("saved {}", saved.join(" ")));
    out.push(format!("announced {}", h.announced.get()));
    out.push(format!("rejected {}", h.rejected.get()));
    let mut logs: Vec<_> = h.logs.borrow().iter().map(|(k, v)| format!("{k}={v}")).collect();
    logs.sort();
    out.push(format!("logs {}", logs.join(" ")));
    out.push(format!("errors {}", UPDATERS.iter().map(|u| format!("{u}={}", errors[u])).collect::<Vec<_>>().join(" ")));
    println!("{}", out.join("\n"));
    let exp: Vec<String> = read("expected.txt").lines().map(|l| l.trim_end().to_string()).filter(|l| !l.is_empty() && !l.starts_with('#')).collect();
    for (i, e) in exp.iter().enumerate() {
        check(out.get(i) == Some(e), format!("summary line {}: expected '{e}', got '{}'", i + 1, out.get(i).map_or("(missing)", |s| s)));
    }
    check(out.len() == exp.len(), format!("summary has {} lines, expected.txt {}", out.len(), exp.len()));
    println!("timeline checks: {nchecks} hlua + {nhost} host-side");
    check(nchecks >= 80, format!("timeline checks ran: {nchecks}"));
    drop(late1);
    env.scripts.borrow_mut().clear(); // scripts hold the World, which holds the callbacks
    env.last.borrow_mut().clear();
    drop(w);
    drop(late2); // the last owner of the world
    let f = fails.borrow().clone();
    f
}

#[test]
fn gameloop_scenario() {
    // hlua's documented minimum stack (doc/hlua.md): 1 MB, and 1536 KB for unoptimised C (cargo test's dev profile).
    let stack = if cfg!(debug_assertions) { 1536 << 10 } else { 1 << 20 };
    let (tx, rx) = std::sync::mpsc::channel();
    let t = std::thread::Builder::new().stack_size(stack).spawn(move || {
        let r = run();
        let _ = tx.send(());
        r
    }).unwrap();
    // watchdog: a regressed step limit must fail the test, not hang it
    let done = rx.recv_timeout(std::time::Duration::from_secs(60));
    assert!(!matches!(done, Err(std::sync::mpsc::RecvTimeoutError::Timeout)), "gameloop did not finish within 60 s");
    let fails = t.join().unwrap();
    assert!(fails.is_empty(), "{} gameloop checks failed:\n{}", fails.len(), fails.join("\n"));
}
