use hlua::{Policy, Script, Table, World};
use std::collections::HashMap;

const CODE: &str = r#"
function exports.mk() return {1, 2, 3} end
function exports.kv() return {a = 1, b = 2} end
function exports.longkeys()
  local t = {}
  for i = 1, 50 do t["a-rather-long-key-number-" .. i .. string.rep("x", 40)] = i end
  return t
end
function exports.churn()
  local s = {}
  for i = 1, 200 do s[i] = string.rep("z", 100) .. i end
  return #s
end
function exports.tablekey() return {[{}] = 1} end
function exports.adder() return function(a, b) return a + b end end
function exports.sum(t) local n = 0 for _, v in ipairs(t) do n = n + v end return n end
function exports.sumvals(t) local n = 0 for _, v in pairs(t) do n = n + v end return n end
function exports.total(t) local n = 0 for _, r in ipairs(t) do for _, v in ipairs(r) do n = n + v end end return n end
function exports.nested() return {{1}, {2, 3}} end
function exports.holes() local t = {} for i = 1, 10 do t[i] = 'x' end t[5] = nil return t end
"#;

fn s() -> (World, Script) {
    let w = World::new();
    let s = w.load("t.lua", CODE, Policy::safe()).unwrap();
    (w, s)
}

#[test]
fn set_get_round_trip_and_missing() {
    let (w, _s) = s();
    let t = w.create_table().unwrap();
    t.set(1, "one").unwrap();
    t.set("x", 5).unwrap();
    t.set(true, 9).unwrap();
    assert_eq!(t.get::<_, String>(1).unwrap(), "one");
    assert_eq!(t.get::<_, i64>("x").unwrap(), 5);
    assert_eq!(t.get::<_, i64>(true).unwrap(), 9);
    assert_eq!(t.get::<_, Option<i64>>("nope").unwrap(), None);
}

#[test]
fn get_type_mismatch_is_err() {
    let (w, _s) = s();
    let t = w.create_table().unwrap();
    t.set("x", "text").unwrap();
    assert!(t.get::<_, i64>("x").is_err());
}

#[test]
fn len_and_pairs() {
    let (_w, s) = s();
    let t: Table = s.call("mk", ()).unwrap();
    assert_eq!(t.len().unwrap(), 3);
    let kv: Table = s.call("kv", ()).unwrap();
    let mut pairs: Vec<(String, i64)> = kv.pairs::<String, i64>().collect::<Result<_, _>>().unwrap();
    pairs.sort();
    assert_eq!(pairs, vec![("a".to_string(), 1), ("b".to_string(), 2)]);
}

#[test]
fn pairs_survives_script_calls_in_loop_body() {
    let (_w, s) = s();
    let t: Table = s.call("longkeys", ()).unwrap();
    let mut n = 0;
    let mut total = 0;
    for pair in t.pairs::<String, i64>() {
        let (k, v) = pair.unwrap();
        assert!(k.starts_with("a-rather-long-key-number-"));
        let _: i64 = s.call("churn", ()).unwrap(); // would invalidate a borrowed key string
        n += 1;
        total += v;
    }
    assert_eq!((n, total), (50, 1275));
}

#[test]
fn table_key_iterates() {
    let (_w, s) = s();
    let t: Table = s.call("tablekey", ()).unwrap();
    let v: Vec<(Table, i64)> = t.pairs::<Table, i64>().collect::<Result<_, _>>().unwrap();
    assert_eq!(v.len(), 1);
    assert_eq!(v[0].1, 1);
}

#[test]
fn function_call() {
    let (_w, s) = s();
    let f: hlua::Function = s.call("adder", ()).unwrap();
    assert_eq!(f.call::<i64>((1, 2)).unwrap(), 3);
}

#[test]
fn vec_and_slice_args() {
    let (_w, s) = s();
    assert_eq!(s.call::<i64>("sum", vec![1i64, 2, 3]).unwrap(), 6);
    let a = [4i64, 5];
    assert_eq!(s.call::<i64>("sum", &a[..]).unwrap(), 9);
}

#[test]
fn vec_from_table_and_nested() {
    let (_w, s) = s();
    assert_eq!(s.call::<Vec<i64>>("mk", ()).unwrap(), vec![1, 2, 3]);
    assert_eq!(s.call::<i64>("total", vec![vec![1i64, 2], vec![3]]).unwrap(), 6);
    assert_eq!(s.call::<Vec<Vec<i64>>>("nested", ()).unwrap(), vec![vec![1], vec![2, 3]]);
}

#[test]
fn hashmap_both_ways() {
    let (_w, s) = s();
    let m: HashMap<String, i64> = s.call("kv", ()).unwrap();
    assert_eq!(m, HashMap::from([("a".to_string(), 1), ("b".to_string(), 2)]));
    assert_eq!(s.call::<i64>("sumvals", m).unwrap(), 3);
}

#[test]
fn vec_refuses_holes() {
    let (_w, s) = s();
    let t: Table = s.call("holes", ()).unwrap();
    assert_eq!(t.len().unwrap(), 10); // the hole at 5 lies inside the raw length
    let e = s.call::<Vec<Option<String>>>("holes", ()).unwrap_err();
    assert!(e.to_string().contains("hole at index 5"), "{e}");
}
