//! Coroutines reaching the host: resume/status, yielding closures, ownership.
use hlua::{CoStatus, Coroutine, Policy, Resumed, Script, Value, World, Yield};

const GEN: &str = r#"
local gen = coroutine.create(function() coroutine.yield(1) coroutine.yield(2) return 3 end)
function exports.gen() return gen end
"#;

#[test]
fn generator_yields_then_finishes_then_fails() {
    let w = World::new();
    let s = w.load("g.lua", GEN, Policy::safe()).unwrap();
    let co: Coroutine = s.call("gen", ()).unwrap();
    assert_eq!(co.status().unwrap(), CoStatus::Suspended);
    assert_eq!(co.resume::<_, i64>(()).unwrap(), Resumed::Yielded(1));
    assert_eq!(co.status().unwrap(), CoStatus::Suspended);
    assert_eq!(co.resume::<_, i64>(()).unwrap(), Resumed::Yielded(2));
    assert_eq!(co.resume::<_, i64>(()).unwrap(), Resumed::Finished(3));
    assert_eq!(co.status().unwrap(), CoStatus::Dead);
    assert!(co.resume::<_, i64>(()).unwrap_err().message().contains("cannot resume dead coroutine"));
}

#[test]
fn closure_returning_yield_suspends_the_script_coroutine() {
    let w = World::new();
    w.register("wait", |_: &Script, n: i64| Yield(n * 10)).unwrap();
    let s = w.load("t.lua", r#"
        local co = coroutine.create(function() local a = wait(1) local b = wait(2) return a + b end)
        function exports.task() return co end
        function exports.outside() return wait(1) end
    "#, Policy::safe()).unwrap();
    let co: Coroutine = s.call("task", ()).unwrap();
    assert_eq!(co.resume::<_, i64>(()).unwrap(), Resumed::Yielded(10));
    assert_eq!(co.resume::<_, i64>(100).unwrap(), Resumed::Yielded(20));
    assert_eq!(co.resume::<_, i64>(20).unwrap(), Resumed::Finished(120));
    assert!(s.call::<()>("outside", ()).unwrap_err().message().contains("attempt to yield from outside a coroutine"));
}

#[test]
fn coroutine_from_another_world_is_rejected() {
    let (a, b) = (World::new(), World::new());
    let co: Coroutine = a.load("g.lua", GEN, Policy::safe()).unwrap().call("gen", ()).unwrap();
    let sb = b.load("t.lua", "function exports.id(x) return x end", Policy::safe()).unwrap();
    assert_eq!(sb.call::<Value>("id", &co).unwrap_err().message(), "hlua: value belongs to another world");
    assert_eq!(sb.call::<Value>("id", co).unwrap_err().message(), "hlua: value belongs to another world");
}

#[test]
fn dropping_a_coroutine_releases_it() {
    let w = World::new();
    let s = w.load("g.lua", GEN, Policy::safe()).unwrap();
    let base = w.live_refs();
    for _ in 0..3 {
        let co: Coroutine = s.call("gen", ()).unwrap();
        assert_eq!(w.live_refs(), base + 1);
        let back: Coroutine = s.call("gen", ()).unwrap(); // a second ref to the same thread
        drop((co, back));
        w.tick();
        assert_eq!(w.live_refs(), base);
    }
}

#[test]
fn closure_returning_result_yield_yields_on_ok_and_fails_on_err() {
    let w = World::new();
    w.register("wait", |_: &Script, n: i64| if n < 0 { Err(format!("bad wait {n}")) } else { Ok(Yield(n * 10)) }).unwrap();
    let s = w.load("t.lua", r#"
        function exports.task() return coroutine.create(function() local a = wait(1) local b = wait(2) return a + b end) end
        function exports.bad() return coroutine.create(function() return wait(-1) end) end
        function exports.direct() return wait(-2) end
    "#, Policy::safe()).unwrap();
    let base = w.live_refs();
    for _ in 0..3 {
        let co: Coroutine = s.call("task", ()).unwrap();
        assert_eq!(co.resume::<_, i64>(()).unwrap(), Resumed::Yielded(10));
        assert_eq!(co.resume::<_, i64>(100).unwrap(), Resumed::Yielded(20));
        assert_eq!(co.resume::<_, i64>(20).unwrap(), Resumed::Finished(120));
        let bad: Coroutine = s.call("bad", ()).unwrap();
        assert!(bad.resume::<_, i64>(()).unwrap_err().message().contains("bad wait -1"));
        assert_eq!(bad.status().unwrap(), CoStatus::Dead);
        assert!(s.call::<()>("direct", ()).unwrap_err().message().contains("bad wait -2"));
        drop((co, bad));
        w.tick();
        assert_eq!(w.live_refs(), base);
    }
}
