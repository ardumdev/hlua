//! Table and Function methods, plus Vec/slice/HashMap conversions (tables built on the fly).
use crate::value::{blank, budgeted, call_raw, converting, from_raw, to_raw, MAXOUT, NIL};
use crate::{ffi, Coroutine, Error, Function, FromLua, FromLuaMulti, IntoLua, IntoLuaMulti, Result, Table, Value, World};
use std::collections::HashMap;
use std::hash::Hash;
use std::rc::Rc;

impl World {
    pub fn create_table(&self) -> Result<Table> {
        // SAFETY: the world is live.
        let id = unsafe { ffi::hlua_table_new(self.ptr()) };
        if id == 0 {
            return Err(self.err());
        }
        Ok(Table(Rc::new(crate::value::Ref { world: self.clone(), id })))
    }
}

impl Table {
    fn world(&self) -> &World {
        &self.0.world
    }

    pub fn get<K: IntoLua, V: FromLua>(&self, key: K) -> Result<V> {
        let w = self.world();
        let k = key.into_lua(w)?;
        let kr = to_raw(&k);
        let mut out = blank(NIL);
        // SAFETY: kr borrows k, which lives past the call; out is valid for writing.
        w.check(w.enter(|| unsafe { ffi::hlua_table_get(w.ptr(), self.0.id, &kr, &mut out) }))?;
        // SAFETY: out was just written by hlua and nothing else called the FFI since.
        budgeted(w, &mut (0, 0, 0), || V::from_lua(unsafe { from_raw(w, &out) }?, w))
    }

    pub fn set<K: IntoLua, V: IntoLua>(&self, key: K, value: V) -> Result<()> {
        let w = self.world();
        let (k, v) = (key.into_lua(w)?, value.into_lua(w)?);
        let (kr, vr) = (to_raw(&k), to_raw(&v));
        // SAFETY: kr/vr borrow k/v, which live past the call.
        w.check(w.enter(|| unsafe { ffi::hlua_table_set(w.ptr(), self.0.id, &kr, &vr) }))
    }

    /// Raw length (no __len).
    pub fn len(&self) -> Result<u64> {
        let w = self.world();
        let mut n = 0;
        // SAFETY: n is valid for writing.
        w.check(unsafe { ffi::hlua_table_len(w.ptr(), self.0.id, &mut n) })?;
        Ok(n)
    }

    /// Iterates all pairs. After an Err the iterator ends.
    pub fn pairs<K: FromLua, V: FromLua>(&self) -> impl Iterator<Item = Result<(K, V)>> {
        Pairs { table: Table(self.0.clone()), prev: Value::Nil, done: false, budget: (0, 0, 0), _kv: std::marker::PhantomData::<(K, V)> }
    }
}

struct Pairs<K, V> {
    table: Table,
    prev: Value, // owned copy of the last key; never a pointer received from C
    done: bool,
    budget: (u32, u64, u64), // one budget for the whole iteration
    _kv: std::marker::PhantomData<(K, V)>,
}

// A second owner of a key: string bytes are copied, a table/function/coroutine key shares its ref.
fn dup(v: &Value) -> Value {
    match v {
        Value::Nil => Value::Nil,
        Value::Boolean(b) => Value::Boolean(*b),
        Value::Integer(i) => Value::Integer(*i),
        Value::Number(n) => Value::Number(*n),
        Value::String(s) => Value::String(s.clone()),
        Value::Bytes(b) => Value::Bytes(b.clone()),
        Value::Table(t) => Value::Table(Table(t.0.clone())),
        Value::Function(f) => Value::Function(Function(f.0.clone())),
        Value::Coroutine(c) => Value::Coroutine(Coroutine(c.0.clone())),
    }
}

impl<K: FromLua, V: FromLua> Iterator for Pairs<K, V> {
    type Item = Result<(K, V)>;
    fn next(&mut self) -> Option<Self::Item> {
        if self.done {
            return None;
        }
        let w = self.table.world().clone();
        let mut key = to_raw(&self.prev); // re-marshalled from Rust memory
        let mut val = blank(NIL);
        // SAFETY: key borrows self.prev, which lives past the call; val is valid for writing.
        let rc = w.enter(|| unsafe { ffi::hlua_table_next(w.ptr(), self.table.0.id, &mut key, &mut val) });
        if rc != 1 {
            self.done = true;
            return if rc == 0 { None } else { Some(Err(w.err())) };
        }
        let mut budget = self.budget;
        let item = budgeted(&w, &mut budget, || {
            // SAFETY: both were just written by hlua; copied before any other FFI call. The received key is never passed back.
            let (k, v) = match unsafe { (from_raw(&w, &key), from_raw(&w, &val)) } {
                (Ok(k), Ok(v)) => (k, v),
                (Err(e), _) | (_, Err(e)) => {
                    self.done = true; // a refused key can't be the next cursor: Nil would restart the iteration
                    return Some(Err(e));
                }
            };
            self.prev = dup(&k); // the old key (and its ref, if any) drops only now
            Some(K::from_lua(k, &w).and_then(|k| V::from_lua(v, &w).map(|v| (k, v))))
        });
        self.budget = budget;
        item
    }
}

impl Function {
    pub fn call<R: FromLuaMulti>(&self, args: impl IntoLuaMulti) -> Result<R> {
        let w = &self.0.world;
        let args = args.into_lua_multi(w)?;
        let out = call_raw(w, &args, |a, n, out, max, nout| {
            debug_assert_eq!(max as usize, MAXOUT);
            // SAFETY: a/n point at raw views of args (alive here), out has room for max values.
            unsafe { ffi::hlua_callref(w.ptr(), self.0.id, a, n, out, max, nout) }
        })?;
        R::from_lua_multi(out, w)
    }
}

fn seq<T: IntoLua>(items: impl IntoIterator<Item = T>, world: &World) -> Result<Value> {
    let t = world.create_table()?;
    for (i, x) in items.into_iter().enumerate() {
        t.set(i as i64 + 1, x)?;
    }
    Ok(Value::Table(t))
}

impl<T: IntoLua> IntoLua for Vec<T> {
    fn into_lua(self, world: &World) -> Result<Value> {
        seq(self, world)
    }
}
impl<T: Clone + IntoLua> IntoLua for &[T] {
    fn into_lua(self, world: &World) -> Result<Value> {
        seq(self.iter().cloned(), world)
    }
}
impl<T: FromLua> FromLua for Vec<T> {
    fn from_lua(v: Value, world: &World) -> Result<Vec<T>> {
        let t = Table::from_lua(v, world)?;
        converting(world, || {
            // A nil inside 1..len is refused: a script can forge a raw length near 2^63 with ~70 keys.
            (1..=t.len()? as i64)
                .map(|i| match t.get::<_, Value>(i)? {
                    Value::Nil => Err(Error::new(format!("hlua: sequence has a hole at index {i}"))),
                    v => T::from_lua(v, world),
                })
                .collect()
        })
    }
}

impl<K: IntoLua, V: IntoLua> IntoLua for HashMap<K, V> {
    fn into_lua(self, world: &World) -> Result<Value> {
        let t = world.create_table()?;
        for (k, v) in self {
            t.set(k, v)?;
        }
        Ok(Value::Table(t))
    }
}
impl<K: FromLua + Eq + Hash, V: FromLua> FromLua for HashMap<K, V> {
    fn from_lua(v: Value, world: &World) -> Result<HashMap<K, V>> {
        let t = Table::from_lua(v, world)?;
        converting(world, || {
            t.pairs::<Value, Value>()
                .map(|kv| {
                    let (k, v) = kv?;
                    Ok((K::from_lua(k, world)?, V::from_lua(v, world)?))
                })
                .collect()
        })
    }
}
