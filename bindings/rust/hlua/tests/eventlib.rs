use hlua::{Fired, Libs, Policy, World};

#[test]
fn handlers_run_in_order_and_event_set_writes_back() {
    let w = World::new();
    let s = w.load("a", r#"
        order, src = "", nil
        subscribe("hit", function(e, source) order = order .. "1"; src = source; event_set("dmg", e.dmg * 2) end)
        subscribe("hit", function(e, source) order = order .. "2" end)
        function exports.order() return order end
        function exports.src() return src end
    "#, Policy::safe()).unwrap();
    let t = w.create_table().unwrap();
    t.set("dmg", 5).unwrap();
    assert_eq!(w.fire("hit", &t, &["dmg"]).unwrap(), Fired { cancelled: false, failed: 0 });
    assert_eq!(s.call::<String>("order", ()).unwrap(), "12");
    assert_eq!(s.call::<String>("src", ()).unwrap(), "host");
    assert_eq!(t.get::<_, i64>("dmg").unwrap(), 10);
}

#[test]
fn false_cancels_and_error_counts_as_failed() {
    let w = World::new();
    let s = w.load("a", r#"
        ran = 0
        subscribe("x", function() error("boom") end)
        subscribe("x", function() ran = ran + 1; return false end)
        function exports.ran() return ran end
    "#, Policy::safe()).unwrap();
    let t = w.create_table().unwrap();
    assert_eq!(w.fire("x", &t, &[]).unwrap(), Fired { cancelled: true, failed: 1 });
    assert_eq!(s.call::<i64>("ran", ()).unwrap(), 1);
}

#[test]
fn no_events_lib_means_no_subscribe() {
    let w = World::new();
    let s = w.load("a", "function exports.has() return subscribe ~= nil end", Policy { libs: Libs::BASE, ..Policy::safe() }).unwrap();
    assert!(!s.call::<bool>("has", ()).unwrap());
}

#[test]
fn table_of_another_world_is_refused() {
    let (a, b) = (World::new(), World::new());
    let t = b.create_table().unwrap();
    let e = a.fire("x", &t, &[]).unwrap_err();
    assert_eq!(e.message(), "hlua: value belongs to another world");
}

#[test]
fn callback_can_fire_from_inside_a_handler() {
    let w = World::new();
    w.register("refire", |c, ()| {
        let w = c.world();
        let t = w.create_table().unwrap();
        w.fire("inner", &t, &[]).unwrap();
    }).unwrap();
    let s = w.load("a", r#"
        hits = 0
        subscribe("inner", function() hits = hits + 1 end)
        subscribe("outer", function() refire() end)
        function exports.hits() return hits end
    "#, Policy::safe()).unwrap();
    let t = w.create_table().unwrap();
    assert_eq!(w.fire("outer", &t, &[]).unwrap(), Fired { cancelled: false, failed: 0 });
    assert_eq!(s.call::<i64>("hits", ()).unwrap(), 1);
}
