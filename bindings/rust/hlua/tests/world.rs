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
    assert_eq!(Libs::SAFE.bits(), 0x3E5);
    assert_eq!((Libs::SAFE | Libs::DEBUG).bits(), 0x3ED);
    assert_eq!(Policy::trusted().libs, Libs::ALL);
}
