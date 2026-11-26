//! Many worlds on many OS threads at once: World is !Send, so each thread creates and drives its own.
use hlua::{Coroutine, Policy, Resumed, World};

const MAIN: &str = r#"
local n = 0
function exports.run() n = n + 1; return scripts.lib.who() .. n end
function exports.gen() return coroutine.create(function(s) while true do s = s + coroutine.yield(s) end end) end
"#;

fn drive(tag: String) {
    for _ in 0..200 {
        let w = World::new();
        let t = tag.clone();
        w.register("tag", move |_: &hlua::Script, ()| t.clone()).unwrap();
        w.load("lib", "function exports.who() return tag() end", Policy::safe()).unwrap();
        let s = w.load("main", MAIN, Policy::safe()).unwrap();
        for i in 1..=3 {
            assert_eq!(s.call::<String>("run", ()).unwrap(), format!("{tag}{i}"));
        }
        let co: Coroutine = s.call("gen", ()).unwrap();
        for (i, want) in [(1, 1), (2, 3), (3, 6)] {
            assert_eq!(co.resume::<_, i64>(i).unwrap(), Resumed::Yielded(want));
        }
        drop(co);
        let tb = w.create_table().unwrap();
        tb.set("k", 42).unwrap();
        assert_eq!(tb.get::<_, i64>("k").unwrap(), 42);
        drop(tb);
        assert_eq!(w.live_refs(), 0);
        w.tick();
    }
}

#[test]
fn eight_threads_each_drive_their_own_worlds() {
    let hs: Vec<_> = (0..8).map(|i| std::thread::spawn(move || drive(format!("t{i}-")))).collect();
    for h in hs {
        h.join().unwrap();
    }
}
