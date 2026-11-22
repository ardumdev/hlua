use hlua::{Bytes, Policy, Script, Value, World};

const CODE: &str = r#"
function exports.add(a, b) return a + b end
function exports.echo(...) return ... end
function exports.bad() return "\xff" end
function exports.boom() error("boom") end
function exports.pair() return "x", true end
function exports.none() end
function exports.tbl() return {1, 2} end
"#;

fn s() -> (World, Script) {
    let w = World::new();
    let s = w.load("c.lua", CODE, Policy::safe()).unwrap();
    (w, s)
}

#[test]
fn add_as_int_and_float() {
    let (_w, s) = s();
    let n: i64 = s.call("add", (2, 3)).unwrap();
    assert_eq!(n, 5);
    let f: f64 = s.call("add", (2, 3)).unwrap();
    assert_eq!(f, 5.0);
}

#[test]
fn strings_round_trip() {
    let (_w, s) = s();
    let r: String = s.call("echo", "héllo").unwrap();
    assert_eq!(r, "héllo");
    let r: String = s.call("echo", "a\0b").unwrap();
    assert_eq!(r, "a\0b");
}

#[test]
fn invalid_utf8_is_bytes() {
    let (_w, s) = s();
    assert!(matches!(s.call::<Value>("bad", ()).unwrap(), Value::Bytes(b) if b == vec![0xff]));
    assert_eq!(s.call::<Bytes>("bad", ()).unwrap(), Bytes(vec![0xff]));
    let e = s.call::<String>("bad", ()).unwrap_err();
    assert_eq!(e.message(), "hlua: string is not valid UTF-8");
    let r: Bytes = s.call("echo", Bytes(vec![0, 255])).unwrap();
    assert_eq!(r, Bytes(vec![0, 255]));
}

#[test]
fn bool_nil_option_tuples() {
    let (_w, s) = s();
    assert!(s.call::<bool>("echo", true).unwrap());
    assert_eq!(s.call::<Option<i64>>("echo", None::<i64>).unwrap(), None);
    assert_eq!(s.call::<Option<i64>>("echo", Some(7)).unwrap(), Some(7));
    let (a, b): (String, bool) = s.call("pair", ()).unwrap();
    assert_eq!((a.as_str(), b), ("x", true));
    let (a, b): (Option<i64>, Option<String>) = s.call("none", ()).unwrap();
    assert_eq!((a, b), (None, None));
    let (a, b, c): (i64, String, f64) = s.call("echo", (1, "two", 3.5)).unwrap();
    assert_eq!((a, b.as_str(), c), (1, "two", 3.5));
}

#[test]
fn conversion_errors() {
    let (_w, s) = s();
    assert!(s.call::<()>("echo", u64::MAX).is_err());
    assert!(s.call::<i8>("echo", 300).is_err());
    let e = s.call::<i64>("echo", 2.5).unwrap_err();
    assert!(e.message().starts_with("hlua: expected"), "{e}");
    assert!(s.call::<i64>("echo", "x").unwrap_err().message().contains("string"));
}

#[test]
fn lua_errors() {
    let (_w, s) = s();
    let e = s.call::<()>("boom", ()).unwrap_err();
    assert!(e.message().contains("boom"), "{e}");
    assert!(s.call::<()>("nope", ()).is_err());
}

#[test]
fn table_result_drops() {
    let (_w, s) = s();
    let v: Value = s.call("tbl", ()).unwrap();
    assert!(matches!(v, Value::Table(_)));
    drop(v);
    let _: i64 = s.call("add", (1, 1)).unwrap();
}
