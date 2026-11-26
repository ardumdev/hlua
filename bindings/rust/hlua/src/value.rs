//! Lua values, Rust conversions and the marshalling helpers shared by call/callref/tables/callbacks.
use crate::{ffi, Error, Result, World};
use std::fmt;
use std::os::raw::c_int;
use std::rc::Rc;

pub(crate) const NIL: i32 = 0;
pub(crate) const YIELD: c_int = 2; // HLUA_YIELD
const BOOLEAN: i32 = 1;
const INTEGER: i32 = 2;
const NUMBER: i32 = 3;
const STRING: i32 = 4;
const TABLE: i32 = 5;
const FUNCTION: i32 = 6;
const THREAD: i32 = 7;
/// Most results hlua returns from one call (HLUA_MAXOUT); more are dropped by hlua.
pub(crate) const MAXOUT: usize = 16;

/// A ref received from hlua; released exactly once when the last holder drops.
pub(crate) struct Ref {
    pub(crate) world: World,
    pub(crate) id: ffi::hlua_Ref,
}
impl Drop for Ref {
    fn drop(&mut self) {
        // SAFETY: id was received from this world and this Ref is its only owner.
        unsafe { ffi::hlua_release(self.world.ptr(), self.id) }
    }
}

// Rc so &Table/&Function can become a Value without a ref-dup in the C ABI; the types are still not Clone.
pub struct Table(pub(crate) Rc<Ref>);
pub struct Function(pub(crate) Rc<Ref>);
/// A script coroutine (Lua thread): `resume` it and read its `status`.
pub struct Coroutine(pub(crate) Rc<Ref>);
impl fmt::Debug for Coroutine {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "Coroutine({})", self.0.id)
    }
}
impl fmt::Debug for Table {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "Table({})", self.0.id)
    }
}
impl fmt::Debug for Function {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "Function({})", self.0.id)
    }
}

/// A Lua value. A Lua string is \`String\` if valid UTF-8, else \`Bytes\`.
#[derive(Debug)]
pub enum Value {
    Nil,
    Boolean(bool),
    Integer(i64),
    Number(f64),
    String(String),
    Bytes(Vec<u8>),
    Table(Table),
    Function(Function),
    Coroutine(Coroutine),
}

impl Value {
    fn type_name(&self) -> &'static str {
        match self {
            Value::Nil => "nil",
            Value::Boolean(_) => "boolean",
            Value::Integer(_) | Value::Number(_) => "number",
            Value::String(_) | Value::Bytes(_) => "string",
            Value::Table(_) => "table",
            Value::Function(_) => "function",
            Value::Coroutine(_) => "thread",
        }
    }
}

/// Any Lua string as raw bytes (both ways).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Bytes(pub Vec<u8>);

pub trait IntoLua {
    fn into_lua(self, world: &World) -> Result<Value>;
}
pub trait FromLua: Sized {
    fn from_lua(value: Value, world: &World) -> Result<Self>;
}
pub trait IntoLuaMulti {
    fn into_lua_multi(self, world: &World) -> Result<Vec<Value>>;
}
pub trait FromLuaMulti: Sized {
    fn from_lua_multi(values: Vec<Value>, world: &World) -> Result<Self>;
}

fn expected(what: &str, v: &Value) -> Error {
    Error::new(format!("hlua: expected {what}, got {}", v.type_name()))
}

pub(crate) fn same_world(r: &Ref, world: &World) -> Result<()> {
    if Rc::ptr_eq(&r.world.0, &world.0) { Ok(()) } else { Err(Error::new("hlua: value belongs to another world")) }
}

impl IntoLua for Value {
    fn into_lua(self, world: &World) -> Result<Value> {
        match &self {
            Value::Table(Table(r)) | Value::Function(Function(r)) | Value::Coroutine(Coroutine(r)) => same_world(r, world)?,
            _ => {}
        }
        Ok(self)
    }
}
impl FromLua for Value {
    fn from_lua(v: Value, _: &World) -> Result<Value> {
        Ok(v)
    }
}

impl IntoLua for bool {
    fn into_lua(self, _: &World) -> Result<Value> {
        Ok(Value::Boolean(self))
    }
}
impl FromLua for bool {
    fn from_lua(v: Value, _: &World) -> Result<bool> {
        match v {
            Value::Boolean(b) => Ok(b),
            v => Err(expected("boolean", &v)),
        }
    }
}

macro_rules! ints {
    ($($t:ty),*) => {$(
        impl IntoLua for $t {
            fn into_lua(self, _: &World) -> Result<Value> {
                i64::try_from(self).map(Value::Integer).map_err(|_| Error::new(format!("hlua: {self} does not fit a Lua integer")))
            }
        }
        impl FromLua for $t {
            fn from_lua(v: Value, _: &World) -> Result<$t> {
                let i = match v {
                    Value::Integer(i) => i,
                    // 2^63 bounds: exactly representable, so the range check is exact.
                    Value::Number(n) if n.fract() == 0.0 && n >= -9223372036854775808.0 && n < 9223372036854775808.0 => n as i64,
                    v => return Err(expected(stringify!($t), &v)),
                };
                <$t>::try_from(i).map_err(|_| Error::new(format!("hlua: {i} is out of range for {}", stringify!($t))))
            }
        }
    )*};
}
ints!(i8, i16, i32, i64, isize, u8, u16, u32, u64, usize);

macro_rules! floats {
    ($($t:ty),*) => {$(
        impl IntoLua for $t {
            fn into_lua(self, _: &World) -> Result<Value> {
                Ok(Value::Number(self as f64))
            }
        }
        impl FromLua for $t {
            fn from_lua(v: Value, _: &World) -> Result<$t> {
                match v {
                    Value::Integer(i) => Ok(i as $t),
                    Value::Number(n) => Ok(n as $t),
                    v => Err(expected(stringify!($t), &v)),
                }
            }
        }
    )*};
}
floats!(f32, f64);

impl IntoLua for String {
    fn into_lua(self, _: &World) -> Result<Value> {
        Ok(Value::String(self))
    }
}
impl IntoLua for &str {
    fn into_lua(self, _: &World) -> Result<Value> {
        Ok(Value::String(self.to_string()))
    }
}
impl FromLua for String {
    fn from_lua(v: Value, _: &World) -> Result<String> {
        match v {
            Value::String(s) => Ok(s),
            Value::Bytes(_) => Err(Error::new("hlua: string is not valid UTF-8")),
            v => Err(expected("string", &v)),
        }
    }
}

impl IntoLua for Bytes {
    fn into_lua(self, _: &World) -> Result<Value> {
        Ok(Value::Bytes(self.0))
    }
}
impl FromLua for Bytes {
    fn from_lua(v: Value, _: &World) -> Result<Bytes> {
        match v {
            Value::String(s) => Ok(Bytes(s.into_bytes())),
            Value::Bytes(b) => Ok(Bytes(b)),
            v => Err(expected("string", &v)),
        }
    }
}

impl<T: IntoLua> IntoLua for Option<T> {
    fn into_lua(self, world: &World) -> Result<Value> {
        match self {
            Some(t) => t.into_lua(world),
            None => Ok(Value::Nil),
        }
    }
}
impl<T: FromLua> FromLua for Option<T> {
    fn from_lua(v: Value, world: &World) -> Result<Option<T>> {
        match v {
            Value::Nil => Ok(None),
            v => T::from_lua(v, world).map(Some),
        }
    }
}

impl IntoLua for Table {
    fn into_lua(self, world: &World) -> Result<Value> {
        Value::Table(self).into_lua(world)
    }
}
impl IntoLua for &Table {
    fn into_lua(self, world: &World) -> Result<Value> {
        Value::Table(Table(self.0.clone())).into_lua(world)
    }
}
impl FromLua for Table {
    fn from_lua(v: Value, _: &World) -> Result<Table> {
        match v {
            Value::Table(t) => Ok(t),
            v => Err(expected("table", &v)),
        }
    }
}
impl IntoLua for Function {
    fn into_lua(self, world: &World) -> Result<Value> {
        Value::Function(self).into_lua(world)
    }
}
impl IntoLua for &Function {
    fn into_lua(self, world: &World) -> Result<Value> {
        Value::Function(Function(self.0.clone())).into_lua(world)
    }
}
impl FromLua for Function {
    fn from_lua(v: Value, _: &World) -> Result<Function> {
        match v {
            Value::Function(f) => Ok(f),
            v => Err(expected("function", &v)),
        }
    }
}
impl IntoLua for Coroutine {
    fn into_lua(self, world: &World) -> Result<Value> {
        Value::Coroutine(self).into_lua(world)
    }
}
impl IntoLua for &Coroutine {
    fn into_lua(self, world: &World) -> Result<Value> {
        Value::Coroutine(Coroutine(self.0.clone())).into_lua(world)
    }
}
impl FromLua for Coroutine {
    fn from_lua(v: Value, _: &World) -> Result<Coroutine> {
        match v {
            Value::Coroutine(c) => Ok(c),
            v => Err(expected("thread", &v)),
        }
    }
}

// \`()\` is only the empty multi (no IntoLua/FromLua for it), so it doesn't clash with the tuple impls.
impl<T: IntoLua> IntoLuaMulti for T {
    fn into_lua_multi(self, world: &World) -> Result<Vec<Value>> {
        Ok(vec![self.into_lua(world)?])
    }
}
impl<T: FromLua> FromLuaMulti for T {
    fn from_lua_multi(values: Vec<Value>, world: &World) -> Result<T> {
        T::from_lua(values.into_iter().next().unwrap_or(Value::Nil), world)
    }
}

macro_rules! tuples {
    ($(($($n:ident),*)),*) => {$(
        #[allow(non_snake_case, unused_variables)]
        impl<$($n: IntoLua),*> IntoLuaMulti for ($($n,)*) {
            fn into_lua_multi(self, world: &World) -> Result<Vec<Value>> {
                let ($($n,)*) = self;
                Ok(vec![$($n.into_lua(world)?),*])
            }
        }
        #[allow(non_snake_case, unused_variables, unused_mut)]
        impl<$($n: FromLua),*> FromLuaMulti for ($($n,)*) {
            fn from_lua_multi(values: Vec<Value>, world: &World) -> Result<Self> {
                let mut it = values.into_iter();
                Ok(($($n::from_lua(it.next().unwrap_or(Value::Nil), world)?,)*))
            }
        }
    )*};
}
tuples!((), (A), (A, B), (A, B, C), (A, B, C, D), (A, B, C, D, E), (A, B, C, D, E, F), (A, B, C, D, E, F, G), (A, B, C, D, E, F, G, H));

pub(crate) fn blank(type_: i32) -> ffi::hlua_Value {
    ffi::hlua_Value { type_, boolean: 0, integer: 0, number: 0.0, str: std::ptr::null(), len: 0, ref_: 0 }
}

/// Raw view of \`v\`; a STRING points into \`v\`'s buffer, so \`v\` must outlive the FFI call that reads it.
pub(crate) fn to_raw(v: &Value) -> ffi::hlua_Value {
    match v {
        Value::Nil => blank(NIL),
        Value::Boolean(b) => ffi::hlua_Value { boolean: *b as i32, ..blank(BOOLEAN) },
        Value::Integer(i) => ffi::hlua_Value { integer: *i, ..blank(INTEGER) },
        Value::Number(n) => ffi::hlua_Value { number: *n, ..blank(NUMBER) },
        Value::String(s) => ffi::hlua_Value { str: s.as_ptr().cast(), len: s.len(), ..blank(STRING) },
        Value::Bytes(b) => ffi::hlua_Value { str: b.as_ptr().cast(), len: b.len(), ..blank(STRING) },
        Value::Table(Table(r)) => ffi::hlua_Value { ref_: r.id, ..blank(TABLE) },
        Value::Function(Function(r)) => ffi::hlua_Value { ref_: r.id, ..blank(FUNCTION) },
        Value::Coroutine(Coroutine(r)) => ffi::hlua_Value { ref_: r.id, ..blank(THREAD) },
    }
}

/// Owned copy of a received value: string bytes are copied, a TABLE/FUNCTION/THREAD ref is taken over.
/// An unknown type is refused.
/// SAFETY: \`r\` was just written by hlua for \`world\` and no other FFI call happened since.
pub(crate) unsafe fn from_raw(world: &World, r: &ffi::hlua_Value) -> Result<Value> {
    let v = match r.type_ {
        NIL => Value::Nil,
        BOOLEAN => Value::Boolean(r.boolean != 0),
        INTEGER => Value::Integer(r.integer),
        NUMBER => Value::Number(r.number),
        STRING => {
            charge(world, r.len as u64)?; // before the copy: an aliased string must not be duplicated past the cap
            let b = if r.len == 0 { Vec::new() } else { std::slice::from_raw_parts(r.str.cast::<u8>(), r.len).to_vec() };
            match String::from_utf8(b) {
                Ok(s) => Value::String(s),
                Err(e) => Value::Bytes(e.into_bytes()),
            }
        }
        TABLE => Value::Table(Table(Rc::new(Ref { world: world.clone(), id: r.ref_ }))),
        FUNCTION => Value::Function(Function(Rc::new(Ref { world: world.clone(), id: r.ref_ }))),
        THREAD => Value::Coroutine(Coroutine(Rc::new(Ref { world: world.clone(), id: r.ref_ }))),
        t => return Err(Error::new(format!("hlua: unsupported value type {t}"))),
    };
    if r.type_ != STRING {
        charge(world, 0)?; // on Err `v` drops here, releasing its ref
    }
    Ok(v)
}

/// Runs one hlua_call/hlua_callref-shaped FFI call with \`args\` and returns its results as owned values.
pub(crate) fn call_raw(
    world: &World,
    args: &[Value],
    f: impl FnOnce(*const ffi::hlua_Value, i32, *mut ffi::hlua_Value, i32, *mut i32) -> c_int,
) -> Result<Vec<Value>> {
    let raw: Vec<ffi::hlua_Value> = args.iter().map(to_raw).collect(); // borrows args' buffers until f returns
    let mut out = [blank(NIL); MAXOUT];
    let mut nout = 0;
    let rc = world.enter(|| f(raw.as_ptr(), raw.len() as i32, out.as_mut_ptr(), MAXOUT as i32, &mut nout));
    if rc != 0 {
        return Err(world.err());
    }
    // Copy every result before anything else touches the FFI (borrowed strings die on the next call).
    // SAFETY: hlua wrote nout (<= MAXOUT) results for this world just now.
    // Convert all before failing, so every result's ref gets an owner (or is released).
    let vals: Vec<Result<Value>> = out[..(nout.clamp(0, MAXOUT as i32) as usize)].iter().map(|r| unsafe { from_raw(world, r) }).collect();
    vals.into_iter().collect()
}

// Caps all table conversions of one outermost host entry (and every callback it triggers): a script can alias
// one string/subtable many times for almost nothing, and call a callback again for a few steps.
const MAX_ELEMS: u64 = 1_000_000;
const MAX_BYTES: u64 = 64 << 20;

/// Runs a table conversion; the budget is reset only by `World::enter` at the outermost host entry.
pub(crate) fn converting<T>(world: &World, f: impl FnOnce() -> Result<T>) -> Result<T> {
    struct Nest<'a>(&'a std::cell::Cell<(u32, u64, u64)>);
    impl Drop for Nest<'_> {
        fn drop(&mut self) {
            let (d, e, b) = self.0.get();
            self.0.set((d - 1, e, b));
        }
    }
    let c = &world.0.conv;
    let (d, e, b) = c.get();
    c.set((d + 1, e, b));
    let _n = Nest(c); // restores the nesting even if a FromLua impl panics
    f()
}

/// Runs `f` against its own budget `own`, unless already inside a table conversion (then the shared one counts).
pub(crate) fn budgeted<T>(world: &World, own: &mut (u32, u64, u64), f: impl FnOnce() -> T) -> T {
    let c = &world.0.conv;
    if c.get().0 > 0 {
        return f();
    }
    let saved = c.replace(*own);
    let r = f();
    *own = c.replace(saved);
    r
}

/// Counts one received element (and its string bytes) against the current budget.
fn charge(world: &World, bytes: u64) -> Result<()> {
    let c = &world.0.conv;
    let (d, e, b) = c.get();
    let (e, b) = (e + 1, b + bytes);
    c.set((d, e, b));
    if e > MAX_ELEMS || b > MAX_BYTES { Err(Error::new("hlua: value too large to convert")) } else { Ok(()) }
}
