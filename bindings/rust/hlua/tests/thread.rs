//! A coroutine reaching the host is a Coroutine wherever it appears, and every ref is released.
use hlua::{Coroutine, Policy, Value, World};

const CODE: &str = r#"
local co = coroutine.create(print)
local t = { [co] = true, a = 1, c = co }
function exports.t() return t end
function exports.co() return 1, co, "x" end
function exports.pass() return log(co, co) end
"#;

#[test]
fn pairs_over_a_coroutine_key_visits_it_once() {
    let w = World::new();
    let s = w.load("t.lua", CODE, Policy::safe()).unwrap();
    let t: hlua::Table = s.call("t", ()).unwrap();
    let base = w.live_refs();
    for _ in 0..3 {
        let items: Vec<_> = t.pairs::<Value, Value>().take(100).collect::<hlua::Result<_>>().unwrap();
        assert_eq!(items.len(), 3, "iteration must not restart");
        assert_eq!(items.iter().filter(|(k, _)| matches!(k, Value::Coroutine(_))).count(), 1);
        assert!(matches!(t.get::<_, Value>("c").unwrap(), Value::Coroutine(_)));
        drop(items);
    }
    assert_eq!(w.live_refs(), base);
}

#[test]
fn callback_given_a_coroutine_receives_it() {
    let w = World::new();
    w.register("log", |_: &hlua::Script, (a, b): (Coroutine, Coroutine)| a.status().is_ok() && b.status().is_ok()).unwrap();
    let s = w.load("t.lua", CODE, Policy::safe()).unwrap();
    let base = w.live_refs();
    for _ in 0..3 {
        assert!(s.call::<bool>("pass", ()).unwrap());
    }
    assert_eq!(w.live_refs(), base);
}

#[test]
fn call_returning_a_coroutine_gives_it() {
    let w = World::new();
    let s = w.load("t.lua", CODE, Policy::safe()).unwrap();
    let base = w.live_refs();
    for _ in 0..3 {
        let (n, co, x): (i64, Coroutine, String) = s.call("co", ()).unwrap();
        assert_eq!((n, x.as_str()), (1, "x"));
        assert_eq!(co.status().unwrap(), hlua::CoStatus::Suspended);
    }
    assert_eq!(w.live_refs(), base);
}
