//! Odd values through Script::call / FromLua / IntoLua.
use hlua::{Bytes, Policy, Script, Table, Value, World};
use std::collections::HashMap;

const CODE: &str = r#"
function exports.echo(...) return ... end
function exports.nan() return 0/0 end
function exports.inf() return math.huge, -math.huge end
function exports.negzero() return -0.0 end
function exports.three() return 3.0 end
function exports.maxint() return math.maxinteger, math.mininteger end
function exports.two63() return 2^63 end
function exports.mt(x) return math.type(x) end
function exports.odd() return "a\0b\xff\xfe\xc3\x28z" end
function exports.many() return 1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17 end
function exports.cyc() local t = {} t[1] = t t.self = t return t end
"#;

fn s() -> (World, Script) {
    let w = World::new();
    let s = w.load("v.lua", CODE, Policy::safe()).unwrap();
    (w, s)
}

#[test]
fn nan_and_inf_as_f64_ok_as_i64_err() {
    let (_w, s) = s();
    assert!(s.call::<f64>("nan", ()).unwrap().is_nan());
    assert_eq!(s.call::<(f64, f64)>("inf", ()).unwrap(), (f64::INFINITY, f64::NEG_INFINITY));
    assert!(s.call::<f64>("echo", f64::NAN).unwrap().is_nan());
    assert_eq!(s.call::<f64>("echo", f64::INFINITY).unwrap(), f64::INFINITY);
    for f in ["nan", "inf"] {
        let e = s.call::<i64>(f, ()).unwrap_err();
        assert_eq!(e.message(), "hlua: expected i64, got number", "{f}");
    }
    let e = s.call::<i64>("echo", f64::NEG_INFINITY).unwrap_err();
    assert_eq!(e.message(), "hlua: expected i64, got number");
}

#[test]
fn negative_zero_and_float_three() {
    let (_w, s) = s();
    let z: f64 = s.call("negzero", ()).unwrap();
    assert!(z == 0.0 && z.is_sign_negative());
    assert!(s.call::<f64>("echo", -0.0f64).unwrap().is_sign_negative());
    assert_eq!(s.call::<i64>("three", ()).unwrap(), 3); // integral float converts
    assert!(matches!(s.call::<Value>("three", ()).unwrap(), Value::Number(n) if n == 3.0));
    assert!(matches!(s.call::<Value>("echo", 3i64).unwrap(), Value::Integer(3)));
    assert_eq!(s.call::<String>("mt", 3.0f64).unwrap(), "float");
    assert_eq!(s.call::<String>("mt", 3i64).unwrap(), "integer");
    assert_eq!(s.call::<f64>("echo", 1.5f64).unwrap(), 1.5);
    assert!(s.call::<i64>("echo", 1.5f64).is_err()); // fractional float is not an i64
}

#[test]
fn int_limits_and_2_pow_63() {
    let (_w, s) = s();
    assert_eq!(s.call::<(i64, i64)>("maxint", ()).unwrap(), (i64::MAX, i64::MIN));
    assert_eq!(s.call::<i64>("echo", i64::MIN).unwrap(), i64::MIN);
    assert_eq!(s.call::<i64>("echo", i64::MAX).unwrap(), i64::MAX);
    assert!(matches!(s.call::<Value>("two63", ()).unwrap(), Value::Number(n) if n == 9223372036854775808.0));
    let e = s.call::<i64>("two63", ()).unwrap_err();
    assert_eq!(e.message(), "hlua: expected i64, got number");
    assert_eq!(s.call::<f64>("two63", ()).unwrap(), 9223372036854775808.0);
    let e = s.call::<u64>("echo", u64::MAX).unwrap_err(); // does not fit a Lua integer
    assert_eq!(e.message(), format!("hlua: {} does not fit a Lua integer", u64::MAX));
}

#[test]
fn bytes_with_nul_and_invalid_utf8_round_trip() {
    let (_w, s) = s();
    let odd = b"a\0b\xff\xfe\xc3\x28z".to_vec();
    assert_eq!(s.call::<Bytes>("odd", ()).unwrap(), Bytes(odd.clone()));
    assert_eq!(s.call::<Bytes>("echo", Bytes(odd.clone())).unwrap(), Bytes(odd.clone()));
    assert!(matches!(s.call::<Value>("echo", Bytes(odd)).unwrap(), Value::Bytes(_)));
    let e = s.call::<String>("odd", ()).unwrap_err();
    assert_eq!(e.message(), "hlua: string is not valid UTF-8");
    assert_eq!(s.call::<Bytes>("echo", Bytes(vec![])).unwrap(), Bytes(vec![]));
}

#[test]
fn seventeen_returns_into_an_eight_tuple() {
    let (_w, s) = s();
    let t: (i64, i64, i64, i64, i64, i64, i64, i64) = s.call("many", ()).unwrap();
    assert_eq!(t, (1, 2, 3, 4, 5, 6, 7, 8));
}

#[test]
fn cyclic_table_converts_only_as_deep_as_the_type() {
    let (_w, s) = s();
    let t: Table = s.call("cyc", ()).unwrap();
    let again: Table = t.get("self").unwrap(); // the cycle is intact as refs
    assert_eq!(again.get::<_, Table>(1).unwrap().len().unwrap(), 1);
    // A fixed-depth Rust type stops at the cycle with a type error, never loops.
    let e = s.call::<Vec<Vec<i64>>>("cyc", ()).unwrap_err();
    assert_eq!(e.message(), "hlua: expected i64, got table");
    let e = s.call::<HashMap<String, i64>>("cyc", ()).unwrap_err(); // key 1 is not a String
    assert_eq!(e.message(), "hlua: expected string, got number");
    assert_eq!(s.call::<Vec<Table>>("cyc", ()).unwrap().len(), 1);
}
