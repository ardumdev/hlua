use hlua::{Policy, Script, Value, World};

const SHOP: &str = "
local handlers = {}
function exports.subscribe(fn) handlers[#handlers + 1] = fn end
function exports.unsubscribe(fn)
  for i, h in ipairs(handlers) do if h == fn then table.remove(handlers, i) return end end
end
function exports.count() return #handlers end
function exports.peek() return last end
function exports.buy(playerId, itemId)
  for i = #handlers, 1, -1 do
    local ok, err = pcall(handlers[i], playerId, itemId)
    if not ok and tostring(err):find('script was unloaded', 1, true) then table.remove(handlers, i) end
  end
end";

/// Each subscriber records what it got in its own global 'last'.
const SUB: &str = "
function exports.on(p, i) last = p .. ':' .. i end
function exports.last() return last end
scripts.shop.subscribe(exports.on)";

fn setup() -> (World, Script) {
    let w = World::new();
    let shop = w.load("shop", SHOP, Policy::safe()).unwrap();
    (w, shop)
}

fn sub(w: &World, name: &str, code: &str) -> Script {
    w.load(name, code, Policy::safe()).unwrap()
}

fn buy(shop: &Script) {
    shop.call::<()>("buy", ("ann", "sword")).unwrap();
}

fn last(s: &Script) -> Value {
    s.call::<Value>("last", ()).unwrap()
}

fn count(shop: &Script) -> i64 {
    shop.call::<i64>("count", ()).unwrap()
}

#[test]
fn subscriber_receives_args() {
    let (w, shop) = setup();
    let q = sub(&w, "quests", SUB);
    assert!(matches!(last(&q), Value::Nil));
    buy(&shop);
    assert_eq!(q.call::<String>("last", ()).unwrap(), "ann:sword");
}

#[test]
fn two_subscribers_both_called() {
    let (w, shop) = setup();
    let a = sub(&w, "a", SUB);
    let b = sub(&w, "b", SUB);
    buy(&shop);
    assert_eq!(a.call::<String>("last", ()).unwrap(), "ann:sword");
    assert_eq!(b.call::<String>("last", ()).unwrap(), "ann:sword");
    assert_eq!(count(&shop), 2);
}

#[test]
fn unsubscribe_by_same_function() {
    let (w, shop) = setup();
    sub(&w, "quests", SUB);
    let q2 = sub(&w, "q2", "function exports.on() end
        scripts.shop.subscribe(exports.on)
        function exports.off() scripts.shop.unsubscribe(exports.on) end");
    assert_eq!(count(&shop), 2);
    q2.call::<()>("off", ()).unwrap();
    assert_eq!(count(&shop), 1); // the same function matches the stored proxy
}

#[test]
fn handler_error_does_not_stop_others_or_buy() {
    let (w, shop) = setup();
    let q = sub(&w, "quests", SUB);
    sub(&w, "bad", "function exports.on() error('boom') end
        scripts.shop.subscribe(exports.on)"); // runs first: handlers are called last to first
    buy(&shop);
    assert_eq!(q.call::<String>("last", ()).unwrap(), "ann:sword");
    assert_eq!(count(&shop), 2); // an erroring handler stays subscribed
}

#[test]
fn unloaded_subscriber_is_dropped() {
    let (w, shop) = setup();
    let q = sub(&w, "quests", SUB);
    let r = sub(&w, "other", SUB);
    assert_eq!(count(&shop), 2);
    q.unload().unwrap();
    buy(&shop);
    assert_eq!(count(&shop), 1);
    buy(&shop);
    assert_eq!(r.call::<String>("last", ()).unwrap(), "ann:sword");
}

#[test]
fn handler_runs_in_its_own_script() {
    let (w, shop) = setup();
    let q = sub(&w, "quests", SUB);
    buy(&shop);
    assert_eq!(q.call::<String>("last", ()).unwrap(), "ann:sword");
    assert!(matches!(shop.call::<Value>("peek", ()).unwrap(), Value::Nil)); // shop's 'last' is untouched
}
