use hlua::{Function, Policy, Script, Table, Value, World};
use std::cell::{Cell, RefCell};
use std::rc::Rc;

thread_local!(static DROPPED: Cell<bool> = Cell::new(false));
/// Moved into a closure: records when hlua's binding frees that closure.
struct Guard;
impl Drop for Guard {
    fn drop(&mut self) {
        DROPPED.with(|d| d.set(true));
    }
}
fn dropped() -> bool {
    DROPPED.with(|d| d.get())
}

fn load(w: &World, name: &str, code: &str) -> Script {
    w.load(name, code, Policy::safe()).unwrap()
}

#[test]
fn add_closure() {
    let w = World::new();
    w.register("add", |_, (a, b): (i64, i64)| a + b).unwrap();
    let s = load(&w, "a", "function exports.f() return add(2, 3) end");
    assert_eq!(s.call::<i64>("f", ()).unwrap(), 5);
}

#[test]
fn closure_captures_state() {
    let w = World::new();
    let n = Rc::new(Cell::new(0));
    let n2 = n.clone();
    w.register("bump", move |_, ()| n2.set(n2.get() + 1)).unwrap();
    let s = load(&w, "a", "function exports.f() bump() bump() end");
    s.call::<()>("f", ()).unwrap();
    assert_eq!(n.get(), 2);
}

#[test]
fn caller_is_the_calling_script() {
    let w = World::new();
    w.register("whoami", |c: &Script, ()| c.name().to_string()).unwrap();
    let a = load(&w, "a", "function exports.f() return whoami() end");
    let b = load(&w, "b", "function exports.f() return whoami() end");
    assert_eq!(a.call::<String>("f", ()).unwrap(), "a");
    assert_eq!(b.call::<String>("f", ()).unwrap(), "b");
}

#[test]
fn per_script_register_reports_caller_and_is_private() {
    let w = World::new();
    let a = load(&w, "a", "function exports.f() return who() end");
    let b = load(&w, "b", "function exports.f() return who end");
    a.register("who", |c: &Script, ()| c.name().to_string()).unwrap();
    assert_eq!(a.call::<String>("f", ()).unwrap(), "a");
    assert!(matches!(b.call::<Value>("f", ()).unwrap(), Value::Nil));
}

#[test]
fn callback_creates_and_returns_table() {
    let w = World::new();
    w.register("mk", |c: &Script, n: i64| -> hlua::Result<Table> {
        let t = c.world().create_table()?;
        t.set("n", n)?;
        Ok(t)
    })
    .unwrap();
    let s = load(&w, "a", "function exports.f() return mk(7).n end");
    assert_eq!(s.call::<i64>("f", ()).unwrap(), 7);
}

#[test]
fn string_args_and_return() {
    let w = World::new();
    w.register("greet", |_, name: String| format!("hi {name}")).unwrap();
    let s = load(&w, "a", "function exports.f() return greet('bob') end");
    assert_eq!(s.call::<String>("f", ()).unwrap(), "hi bob");
}

#[test]
fn tuple_return_is_several_results() {
    let w = World::new();
    w.register("two", |_, ()| (1, "x")).unwrap();
    let s = load(&w, "a", "function exports.f() local a, b = two() return a, b end");
    assert_eq!(s.call::<(i64, String)>("f", ()).unwrap(), (1, "x".to_string()));
}

#[test]
fn err_reaches_pcall() {
    let w = World::new();
    w.register("fail", |_, ()| -> Result<(), &str> { Err("nope") }).unwrap();
    let s = load(&w, "a", "function exports.f() local ok, e = pcall(fail) return ok, e end");
    let (ok, e): (bool, String) = s.call("f", ()).unwrap();
    assert!(!ok);
    assert!(e.contains("nope"), "{e}");
}

#[test]
fn wrong_arg_type_mentions_expected() {
    let w = World::new();
    w.register("num", |_, n: i64| n).unwrap();
    let s = load(&w, "a", "function exports.f() return num('x') end");
    let e = s.call::<i64>("f", ()).unwrap_err();
    assert!(e.message().contains("expected"), "{e}");
}

#[test]
fn panic_reaches_rust_even_through_pcall() {
    let w = World::new();
    w.register("boom", |_, ()| -> i64 { panic!("kaboom") }).unwrap();
    let s = load(&w, "a", "msg = nil\nfunction exports.f() local ok, e = pcall(boom) msg = e return 1 end\nfunction exports.msg() return msg end");
    let r = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| s.call::<i64>("f", ())));
    assert!(r.is_err(), "Rust call must panic");
    assert!(s.call::<String>("msg", ()).unwrap().contains("callback failed"));
}

#[test]
fn vec_return_then_tick() {
    let w = World::new();
    w.register("list", |_, ()| vec![1i64, 2, 3]).unwrap();
    let s = load(&w, "a", "function exports.f() local t = list() return #t, t[3] end");
    assert_eq!(s.call::<(i64, i64)>("f", ()).unwrap(), (3, 3));
    w.tick();
    assert_eq!(s.call::<(i64, i64)>("f", ()).unwrap(), (3, 3));
}

#[test]
fn callback_calls_another_script() {
    let w = World::new();
    let b = load(&w, "b", "function exports.twice(x) return x * 2 end");
    let slot: Rc<RefCell<Option<Script>>> = Rc::new(RefCell::new(Some(b)));
    let s2 = slot.clone();
    w.register("viab", move |_, x: i64| -> hlua::Result<i64> { s2.borrow().as_ref().unwrap().call("twice", x) }).unwrap();
    let a = load(&w, "a", "function exports.f() return viab(21) + 0 end");
    assert_eq!(a.call::<i64>("f", ()).unwrap(), 42);
    slot.borrow_mut().take(); // break the Script -> World cycle
}

#[test]
fn reregister_replaces_and_old_copy_errors() {
    let w = World::new();
    let old_calls = Rc::new(Cell::new(0));
    let oc = old_calls.clone();
    w.register("v", move |_, ()| { oc.set(oc.get() + 1); 1 }).unwrap();
    let s = load(&w, "a", "function exports.save() saved = v end\nfunction exports.cur() return v() end\nfunction exports.old() local ok, e = pcall(saved) return tostring(e) end");
    s.call::<()>("save", ()).unwrap();
    w.register("v", |_, ()| 2).unwrap();
    assert_eq!(s.call::<i64>("cur", ()).unwrap(), 2);
    let e: String = s.call("old", ()).unwrap();
    assert!(e.contains("was unregistered"), "{e}");
    assert_eq!(old_calls.get(), 0);
}

#[test]
fn unload_then_reload_and_register() {
    let w = World::new();
    let a = load(&w, "a", "function exports.f() return k() end");
    a.register("k", |_, ()| 1).unwrap();
    assert_eq!(a.call::<i64>("f", ()).unwrap(), 1);
    a.unload().unwrap();
    let a = load(&w, "a", "function exports.f() return k() end");
    a.register("k", |_, ()| 2).unwrap();
    assert_eq!(a.call::<i64>("f", ()).unwrap(), 2);
}

#[test]
fn reregister_own_name_inside_callback_defers_free() {
    let w = World::new();
    let g = Guard;
    w.register("v", move |c: &Script, ()| -> hlua::Result<bool> {
        let _ = &g;
        c.world().register("v", |_, ()| true)?;
        Ok(dropped()) // still running: must not be freed yet
    })
    .unwrap();
    let s = load(&w, "a", "function exports.f() return v() end\nfunction exports.g() return v() end");
    assert!(!s.call::<bool>("f", ()).unwrap(), "old closure freed while running");
    assert!(dropped(), "old closure freed once the outermost call returned");
    assert!(s.call::<bool>("g", ()).unwrap());
}

#[test]
fn unload_inside_callback_defers_free() {
    let w = World::new();
    let b = load(&w, "b", "");
    b.register("k", { let g = Guard; move |_, ()| { let _ = &g; } }).unwrap();
    let slot: Rc<RefCell<Option<Script>>> = Rc::new(RefCell::new(Some(b)));
    let s2 = slot.clone();
    w.register("kill", move |c: &Script, ()| -> hlua::Result<(bool, String)> {
        let own = c.clone().unload().unwrap_err().to_string(); // hlua refuses to unload a running script
        s2.borrow_mut().take().unwrap().unload()?;
        Ok((dropped(), own))
    })
    .unwrap();
    let a = load(&w, "a", "function exports.f() return kill() end");
    let (freed, own): (bool, String) = a.call("f", ()).unwrap();
    assert!(own.contains("running"), "{own}");
    assert!(!freed, "unloaded script's closure freed while a callback ran");
    assert!(dropped(), "freed once the outermost call returned");
}

#[test]
fn nested_panic_rethrown_once_at_outermost_return() {
    let w = World::new();
    w.register("boom", |_, ()| -> i64 { panic!("kaboom") }).unwrap();
    let b = load(&w, "b", "function exports.f() return boom() end");
    let slot: Rc<RefCell<Option<Script>>> = Rc::new(RefCell::new(Some(b)));
    let inner_returned = Rc::new(Cell::new(false));
    let (s2, ir) = (slot.clone(), inner_returned.clone());
    w.register("viab", move |_, ()| -> hlua::Result<i64> {
        let r = s2.borrow().as_ref().unwrap().call::<i64>("f", ());
        ir.set(true); // the nested call must not unwind here
        r
    })
    .unwrap();
    let a = load(&w, "a", "function exports.f() pcall(viab) return 1 end");
    let r = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| a.call::<i64>("f", ())));
    assert!(r.is_err(), "outer call must panic");
    assert!(inner_returned.get(), "nested call rethrew early");
    slot.borrow_mut().take();
}

#[test]
fn unregister_world_wide() {
    let w = World::new();
    let g = Guard;
    w.register("v", move |_, ()| { let _ = &g; 1 }).unwrap();
    let a = load(&w, "a", "function exports.f() return v() end");
    assert_eq!(a.call::<i64>("f", ()).unwrap(), 1);
    w.unregister("v").unwrap();
    assert!(dropped(), "closure freed when idle");
    assert!(a.call::<i64>("f", ()).is_err());
    let b = load(&w, "b", "function exports.f() return v end");
    assert!(matches!(b.call::<Value>("f", ()).unwrap(), Value::Nil));
}

#[test]
fn unregister_per_script() {
    let w = World::new();
    let a = load(&w, "a", "function exports.f() return k() end");
    a.register("k", |_, ()| 1).unwrap();
    a.unregister("k").unwrap();
    assert!(a.call::<i64>("f", ()).is_err());
}

#[test]
fn unregister_unknown_errors() {
    let w = World::new();
    assert!(w.unregister("nope").is_err());
}

#[test]
fn unregister_self_while_running_defers_free() {
    let w = World::new();
    let g = Guard;
    w.register("v", move |c: &Script, ()| -> hlua::Result<bool> {
        let _ = &g;
        c.world().unregister("v")?;
        Ok(dropped())
    })
    .unwrap();
    let s = load(&w, "a", "function exports.f() return v() end");
    assert!(!s.call::<bool>("f", ()).unwrap(), "freed while running");
    assert!(dropped(), "freed after outermost call");
    assert!(s.call::<bool>("f", ()).is_err());
}

#[test]
fn unregistered_saved_copy_errors() {
    let w = World::new();
    w.register("v", |_, ()| 1).unwrap();
    let s = load(&w, "a", "function exports.save() saved = v end\nfunction exports.old() local ok, e = pcall(saved) return tostring(e) end");
    s.call::<()>("save", ()).unwrap();
    w.unregister("v").unwrap();
    let e: String = s.call("old", ()).unwrap();
    assert!(e.contains("was unregistered"), "{e}");
}

#[test]
fn resolver_loads_script_on_demand() {
    let w = World::new();
    w.set_resolver(|n| (n == "lib").then(|| ("function exports.f() return 5 end".to_string(), Policy::safe())));
    let a = load(&w, "a", "function exports.f() return scripts.lib.f() end");
    assert_eq!(a.call::<i64>("f", ()).unwrap(), 5);
}

#[test]
fn resolver_none_is_script_error() {
    let w = World::new();
    w.set_resolver(|_| None);
    let a = load(&w, "a", "function exports.f() return scripts.nope.f() end");
    let e = a.call::<i64>("f", ()).unwrap_err();
    assert!(e.message().contains("could not load script"), "{e}");
}

#[test]
fn resolver_panic_reaches_rust() {
    let w = World::new();
    w.set_resolver(|_| panic!("kaboom"));
    let a = load(&w, "a", "function exports.f() return pcall(function() return scripts.x.f() end) end");
    let r = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| a.call::<bool>("f", ())));
    assert!(r.is_err(), "Rust call must panic");
}

#[test]
fn replacing_resolver_uses_the_new_one() {
    let w = World::new();
    w.set_resolver(|_| Some(("function exports.f() return 1 end".to_string(), Policy::safe())));
    w.set_resolver(|_| Some(("function exports.f() return 2 end".to_string(), Policy::safe())));
    let a = load(&w, "a", "function exports.f() return scripts.lib.f() end");
    assert_eq!(a.call::<i64>("f", ()).unwrap(), 2);
}

// A script can alias one string/subtable many times for almost nothing; the host copy is capped.
#[test]
fn aliased_string_table_hits_the_conversion_cap() {
    let w = World::new();
    w.register("lines", |_, v: Vec<String>| v.len() as i64).unwrap();
    let s = load(&w, "a", "function exports.f() local s = string.rep('x', 1 << 20) local t = {} for i = 1, 100 do t[i] = s end local ok, e = pcall(lines, t) return tostring(e) end");
    let t = std::time::Instant::now();
    assert!(s.call::<String>("f", ()).unwrap().contains("value too large to convert"));
    assert!(t.elapsed().as_secs() < 10);
}

#[test]
fn aliased_subtable_hits_the_conversion_cap() {
    let w = World::new();
    w.register("grid", |_, g: Vec<Vec<i64>>| g.len() as i64).unwrap();
    let s = load(&w, "a", "function exports.f() local r = {} for i = 1, 2000 do r[i] = i end local g = {} for i = 1, 600 do g[i] = r end local ok, e = pcall(grid, g) return tostring(e) end");
    let t = std::time::Instant::now();
    assert!(s.call::<String>("f", ()).unwrap().contains("value too large to convert"));
    assert!(t.elapsed().as_secs() < 10);
}

// The cap spans one host entry: a script cannot reset it by calling the callback again.
#[test]
fn repeated_conversions_share_one_budget_per_host_entry() {
    let w = World::new();
    w.register("grid", |_, g: Vec<Vec<i64>>| g.len() as i64).unwrap();
    let s = load(&w, "a", "local r = {} for i = 1, 1000 do r[i] = i end local g = {} for i = 1, 100 do g[i] = r end\nfunction exports.f(n) local ok, e for i = 1, n do ok, e = pcall(grid, g) if not ok then return i - 1, tostring(e) end end return n, '' end");
    let t = std::time::Instant::now();
    let (n, e): (i64, String) = s.call("f", 20).unwrap();
    assert_eq!(n, 9, "{e}");
    assert!(e.contains("value too large to convert"), "{e}");
    assert!(t.elapsed().as_secs() < 10);
    let (n, _): (i64, String) = s.call("f", 5).unwrap();
    assert_eq!(n, 5, "budget resets at the next host entry");
}

// A callback that calls back into Lua (each(fn)) must not reset the caller's budget: nested conversions count like direct ones.
#[test]
fn reentrant_callbacks_share_the_callers_budget() {
    let w = World::new();
    w.register("grid", |_, g: Vec<Vec<i64>>| g.len() as i64).unwrap();
    w.register("each", |_, f: Function| f.call::<bool>(()).unwrap_or(false)).unwrap(); // an exhausted budget also refuses the bool result
    let s = load(&w, "a", "local r = {} for i = 1, 1000 do r[i] = i end local g = {} for i = 1, 100 do g[i] = r end\nfunction exports.f(n) for i = 1, n do if not each(function() return (pcall(grid, g)) end) then return i - 1 end end return n end");
    assert_eq!(s.call::<i64>("f", 20).unwrap(), 9, "same cap as calling grid directly");
}

// Pairs charges every key/value: 2M entries aliasing one 1 MB string must stop at the cap, not copy 2 TB.
#[test]
fn pairs_on_aliased_strings_hits_the_cap() {
    let w = World::new();
    let s = load(&w, "a", "function exports.f() local s = string.rep('x', 1 << 20) local t = {} for i = 1, 2000000 do t[i] = s end return t end");
    let t: Table = s.call("f", ()).unwrap();
    let start = std::time::Instant::now();
    let err = t.pairs::<i64, String>().take(1000).find_map(|r| r.err());
    assert!(err.expect("cap must trip").to_string().contains("value too large to convert"));
    assert!(start.elapsed().as_secs() < 10);
}

// One script exhausting its conversion budget must not make another script's callback fail in the same host entry.
#[test]
fn one_callers_budget_does_not_block_another() {
    let w = World::new();
    w.register("grid", |_, g: Vec<Vec<i64>>| g.len() as i64).unwrap();
    w.set_resolver(|_| Some(("function exports.g() local r = {} for i = 1, 1000 do r[i] = i end local g = {} for i = 1, 100 do g[i] = r end return pcall(grid, g) end".to_string(), Policy::safe())));
    let a = load(&w, "a", "local r = {} for i = 1, 1000 do r[i] = i end local g = {} for i = 1, 100 do g[i] = r end\nfunction exports.f() for i = 1, 20 do if not pcall(grid, g) then break end end return scripts.b.g() end");
    assert!(a.call::<bool>("f", ()).unwrap(), "b's budget is its own");
}

// Table::get gets a fresh budget per call even inside a callback (where enter() does not reset): 100 x 1 MB (> the 64 MB cap in total) all succeed, one value over the cap fails.
#[test]
fn table_get_has_a_fresh_budget_per_call() {
    let w = World::new();
    w.register("probe", |_, t: Table| -> String {
        for i in 1..=100i64 {
            if let Err(e) = t.get::<_, String>(i) {
                return format!("get {i}: {e}");
            }
        }
        match t.get::<_, String>("big") {
            Err(e) => e.to_string(),
            Ok(_) => "big succeeded".into(),
        }
    })
    .unwrap();
    let s = load(&w, "a", "function exports.f() local s = string.rep('x', 1 << 20) local t = {} for i = 1, 100 do t[i] = s end t.big = string.rep('x', 65 << 20) return probe(t) end");
    let r = s.call::<String>("f", ()).unwrap();
    assert!(!r.starts_with("get "), "{r}");
    assert!(r.contains("value too large to convert"), "{r}");
}
