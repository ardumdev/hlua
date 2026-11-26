use hlua::{Libs, Policy, World};

fn ok() -> (World, hlua::Script) {
    let w = World::new();
    let s = w.load("a.lua", "function f() return 1 end", Policy::safe()).unwrap();
    (w, s)
}

#[test]
fn load_name_and_world() {
    let (_w, s) = ok();
    assert_eq!(s.name(), "a.lua");
    s.world().tick();
}

#[test]
fn syntax_error_names_chunk() {
    let w = World::new();
    let e = w.load("bad.lua", "x = = 1", Policy::safe()).err().unwrap();
    assert!(e.message().contains("bad.lua"), "{e}");
}

#[test]
fn duplicate_name_errs() {
    let (w, _s) = ok();
    assert!(w.load("a.lua", "", Policy::safe()).is_err());
}

#[test]
fn usage_limits_remove() {
    let (_w, s) = ok();
    assert!(s.usage().unwrap().memory > 0);
    s.set_limits(Policy { steps_per_call: 1000, ..Policy::trusted() }).unwrap();
    s.remove("string.rep").unwrap();
}

#[test]
fn unload_then_clone_errs() {
    let (_w, s) = ok();
    let c = s.clone();
    s.unload().unwrap();
    assert!(c.usage().is_err());
}

#[test]
fn nul_in_name_errs() {
    let w = World::new();
    let e = w.load("a\0b", "", Policy::safe()).err().unwrap();
    assert_eq!(e.message(), "hlua: string contains NUL");
    let (_w, s) = ok();
    assert!(s.remove("a\0b").is_err());
}

#[test]
fn policy_and_libs() {
    let p = Policy { memory: 1 << 20, ..Policy::safe() };
    assert_eq!(p.libs, Libs::SAFE);
    assert_eq!(Libs::SAFE.bits(), 0x7E5);
    assert_eq!((Libs::SAFE | Libs::DEBUG).bits(), 0x7ED);
    assert_eq!(Policy::trusted().libs, Libs::ALL);
    assert_eq!(Libs::NOEXPORT.bits(), 0x20000);
    assert_eq!(Libs::NOIMPORT.bits(), 0x40000);
}

fn reads_a_f(w: &World, a: Policy, b: Policy) -> bool {
    w.load("a", "exports.f = function() return 1 end", a).unwrap();
    let s = w.load("b", "exports.r = function() return (pcall(function() return scripts.a.f end)) end", b).unwrap();
    s.call::<bool>("r", ()).unwrap()
}

#[test]
fn noimport_blocks_reading_other_scripts() {
    let p = Policy { libs: Libs::SAFE | Libs::NOIMPORT, ..Policy::safe() };
    assert!(!reads_a_f(&World::new(), Policy::safe(), p));
    assert!(reads_a_f(&World::new(), Policy::safe(), Policy::safe()));
}

#[test]
fn noexport_blocks_others_reading_exports() {
    let p = Policy { libs: Libs::SAFE | Libs::NOEXPORT, ..Policy::safe() };
    assert!(!reads_a_f(&World::new(), p, Policy::safe()));
}

#[test]
fn script_lookup_loaded_missing_unloaded() {
    let w = World::new();
    let s = w.load("a.lua", "function exports.f() return 1 end", Policy::safe()).unwrap();
    let found = w.script("a.lua").unwrap();
    assert_eq!(found.name(), "a.lua");
    assert_eq!(found.call::<i64>("f", ()).unwrap(), 1);
    assert!(found.usage().unwrap().memory > 0);
    assert!(w.script("nope").is_none());
    assert!(w.script("a\0b").is_none());
    found.unload().unwrap();
    assert!(s.usage().is_err()); // the same script: clones see the unload
    assert!(w.script("a.lua").is_none());
}

#[test]
fn script_lookup_sees_resolver_loaded() {
    let w = World::new();
    w.set_resolver(|n| (n == "lib").then(|| ("function exports.f() return 5 end".to_string(), Policy::safe())));
    assert!(w.script("lib").is_none()); // never calls the resolver
    let a = w.load("a", "function exports.f() return scripts.lib.f() end", Policy::safe()).unwrap();
    assert_eq!(a.call::<i64>("f", ()).unwrap(), 5);
    assert_eq!(w.script("lib").unwrap().call::<i64>("f", ()).unwrap(), 5);
}

#[test]
fn collect_garbage_lowers_usage() {
    let w = World::new();
    let s = w
        .load("g", "function exports.fill() t = {} for i = 1, 100000 do t[i] = {i} end end function exports.drop() t = nil end", Policy::safe())
        .unwrap();
    s.call::<()>("fill", ()).unwrap();
    let big = s.usage().unwrap().memory;
    s.call::<()>("drop", ()).unwrap();
    s.collect_garbage().unwrap();
    assert!(s.usage().unwrap().memory < big / 2, "{} vs {big}", s.usage().unwrap().memory);
}

#[test]
fn collect_garbage_unloaded_errs() {
    let (_w, s) = ok();
    let c = s.clone();
    s.unload().unwrap();
    assert_eq!(c.collect_garbage().unwrap_err().message(), "unknown script");
}

#[test]
fn collect_garbage_of_running_script_errs() {
    let w = World::new();
    let msg = std::rc::Rc::new(std::cell::RefCell::new(String::new()));
    let m = msg.clone();
    w.register("gc", move |me, ()| *m.borrow_mut() = me.collect_garbage().unwrap_err().message().to_string()).unwrap();
    let s = w.load("r", "function exports.f() gc() end", Policy::safe()).unwrap();
    s.call::<()>("f", ()).unwrap();
    assert_eq!(*msg.borrow(), "script is running");
}

#[test]
fn unload_from_finalizer_errs() {
    let w = World::new();
    let msg = std::rc::Rc::new(std::cell::RefCell::new(String::new()));
    let m = msg.clone();
    w.register("despawn", move |me, ()| *m.borrow_mut() = me.clone().unload().map_or_else(|e| e.message().to_string(), |_| "unloaded".into())).unwrap();
    let s = w.load("fin", "keep = setmetatable({}, {__gc = function() despawn() end}) function exports.drop() keep = nil end", Policy::trusted()).unwrap();
    s.call::<()>("drop", ()).unwrap();
    s.collect_garbage().unwrap();
    assert_eq!(*msg.borrow(), "script is running");
    assert!(w.script("fin").is_some());
}

const MAIN: &str = "local n = 0
function exports.run() n = n + 1; return tag() .. ':' .. scripts.lib.who() .. ':' .. n end
function exports.boom() return boom() end
function exports.spin() for i = 1, 1e9 do end end";

fn world_tagged(t: &'static str) -> (World, hlua::Script) {
    let w = World::new();
    w.set_resolver(move |n| (n == "lib").then(|| (format!("function exports.who() return '{t}-lib' end"), Policy::safe())));
    w.register("tag", move |_, ()| t.to_string()).unwrap();
    w.register("boom", move |_, ()| -> String { if t == "A" { panic!("boom in A") } t.to_string() }).unwrap();
    let s = w.load("main", MAIN, Policy { steps_per_frame: 100_000, ..Policy::safe() }).unwrap();
    (w, s)
}

#[test]
fn two_worlds_do_not_affect_each_other() {
    let (a, sa) = world_tagged("A");
    let (b, sb) = world_tagged("B");
    let run = |s: &hlua::Script| s.call::<String>("run", ());
    assert_eq!(run(&sa).unwrap(), "A:A-lib:1");
    assert_eq!(run(&sb).unwrap(), "B:B-lib:1");
    a.tick();
    assert_eq!(run(&sa).unwrap(), "A:A-lib:2");
    b.tick();
    assert_eq!(run(&sb).unwrap(), "B:B-lib:2");
    // a panic in A's callback comes back once from A and leaves nothing in B
    let p = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| sa.call::<String>("boom", ())));
    assert!(p.is_err());
    assert_eq!(sb.call::<String>("boom", ()).unwrap(), "B");
    assert_eq!(run(&sb).unwrap(), "B:B-lib:3");
    assert_eq!(run(&sa).unwrap(), "A:A-lib:3");
    // A spends its frame budget; B keeps running; only A's tick refills A
    assert!(sa.call::<()>("spin", ()).is_err());
    assert_eq!(run(&sb).unwrap(), "B:B-lib:4");
    b.tick();
    assert!(run(&sa).is_err());
    a.tick();
    assert_eq!(run(&sa).unwrap(), "A:A-lib:4");
    // a table of one world is refused by the other
    let t = a.create_table().unwrap();
    let e = sb.call::<()>("run", &t).err().unwrap();
    assert_eq!(e.message(), "hlua: value belongs to another world");
    assert!(b.create_table().unwrap().set("k", t).is_err());
    // dropping A leaves B running
    drop((sa, a));
    assert_eq!(run(&sb).unwrap(), "B:B-lib:5");
    b.tick();
}

#[test]
fn live_refs_counts_tables() {
    let w = World::new();
    let s = w.load("t.lua", "function exports.tbl() return {} end", Policy::safe()).unwrap();
    assert_eq!(w.live_refs(), 0);
    let a = w.create_table().unwrap();
    let b = w.create_table().unwrap();
    assert_eq!(w.live_refs(), 2);
    drop(a);
    assert_eq!(w.live_refs(), 1);
    let t: hlua::Table = s.call("tbl", ()).unwrap();
    assert_eq!(w.live_refs(), 2);
    drop(t);
    assert_eq!(w.live_refs(), 1);
    drop(b);
    assert_eq!(w.live_refs(), 0);
}

#[test]
fn host_memory_limit() {
    let w = World::new();
    w.register("sink", |_, _t: Vec<String>| ()).unwrap();
    let s = w.load("h.lua", "function exports.send() local t = {} for i = 1, 200 do t[i] = string.rep('x', 1000) .. i end sink(t) end", Policy::safe()).unwrap();
    let before = w.host_memory_used().unwrap();
    assert!(before > 0);
    w.set_host_memory_limit(before + 64 * 1024).unwrap();
    let e = s.call::<()>("send", ()).unwrap_err();
    assert!(e.message().contains("not enough memory"), "{}", e.message());
    w.set_host_memory_limit(0).unwrap();
    s.call::<()>("send", ()).unwrap();
    w.tick();
    assert_ne!(w.host_memory_used().unwrap(), before);
}
