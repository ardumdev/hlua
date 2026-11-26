//! Rust closures as Lua callbacks: registration storage and the extern "C" trampoline.
use crate::value::{from_raw, to_raw};
use crate::{ffi, FromLuaMulti, Inner, IntoLuaMulti, Policy, Result, Script, Value, World};
use std::any::Any;
use std::ffi::{c_void, CStr, CString};
use std::fmt::Display;
use std::os::raw::{c_char, c_int};
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::rc::{Rc, Weak};

/// What a registered closure may return: any `IntoLuaMulti`, `Yield<T>`, or `Result<T, E: Display>` of either (Err becomes a script error).
pub trait CallbackReturn {
    fn into_results(self, world: &World) -> std::result::Result<Vec<Value>, String>;
    /// True: the results are yielded from the calling script coroutine instead of returned.
    fn yields(&self) -> bool {
        false
    }
}

/// Returned by a closure: yields `T` from the script coroutine that called it; when the host resumes it, the
/// resume values become the call's results. Outside a coroutine the script gets "attempt to yield from outside a coroutine".
pub struct Yield<T>(pub T);
impl<T: IntoLuaMulti> CallbackReturn for Yield<T> {
    fn into_results(self, world: &World) -> std::result::Result<Vec<Value>, String> {
        self.0.into_results(world)
    }
    fn yields(&self) -> bool {
        true
    }
}
impl<T: IntoLuaMulti> CallbackReturn for T {
    fn into_results(self, world: &World) -> std::result::Result<Vec<Value>, String> {
        self.into_lua_multi(world).map_err(|e| e.to_string())
    }
}
impl<T: CallbackReturn, E: Display> CallbackReturn for std::result::Result<T, E> {
    fn into_results(self, world: &World) -> std::result::Result<Vec<Value>, String> {
        self.map_err(|e| e.to_string())?.into_results(world)
    }
    fn yields(&self) -> bool {
        matches!(self, Ok(t) if t.yields())
    }
}

type Erased = dyn Fn(&Script, Vec<Value>) -> std::result::Result<(Vec<Value>, bool), String>; // (results, yield)

pub(crate) struct Registration {
    world: Weak<Inner>, // Weak: the world owns this registration
    f: Box<Erased>,
}

impl World {
    /// Registers `f` as global `name` in every current and future script (same name replaces).
    pub fn register<A: FromLuaMulti, R: CallbackReturn>(&self, name: &str, f: impl Fn(&Script, A) -> R + 'static) -> Result<()> {
        self.register_in(0, name, f)
    }

    fn register_in<A: FromLuaMulti, R: CallbackReturn>(&self, scope: ffi::hlua_Script, name: &str, f: impl Fn(&Script, A) -> R + 'static) -> Result<()> {
        let c = crate::cstr(name)?;
        let reg = Box::new(Registration {
            world: Rc::downgrade(&self.0),
            f: Box::new(move |s, args| {
                let r = f(s, A::from_lua_multi(args, &s.world).map_err(|e| e.to_string())?);
                let y = r.yields();
                Ok((r.into_results(&s.world)?, y))
            }),
        });
        let ud = &*reg as *const Registration as *mut c_void; // the Box's heap address stays put when moved into the map
        // SAFETY: c is NUL-terminated; ud stays valid until hlua can no longer start it (retire()).
        let rc = unsafe { ffi::hlua_register(self.ptr(), scope, c.as_ptr(), trampoline, ud) };
        // Success or failure, hlua killed any old (scope, name) callback.
        self.forget(scope, name);
        self.check(rc)?;
        self.0.regs.borrow_mut().insert((scope, name.to_string()), reg);
        Ok(())
    }

    /// Frees now if no callback is running, else at the end of the outermost entry.
    pub(crate) fn retire(&self, r: Box<dyn Any>) {
        if self.0.depth.get() == 0 {
            drop(r);
        } else {
            self.0.retired.borrow_mut().push(r);
        }
    }
}

type ResolverFn = dyn Fn(&str) -> Option<(String, Policy)>;

pub(crate) struct Resolver {
    world: Weak<Inner>,
    f: Box<ResolverFn>,
}

impl World {
    /// Removes the world-wide callback `name`; Err if there is none.
    pub fn unregister(&self, name: &str) -> Result<()> {
        self.unregister_in(0, name)
    }

    fn unregister_in(&self, scope: ffi::hlua_Script, name: &str) -> Result<()> {
        let c = crate::cstr(name)?;
        // SAFETY: c is NUL-terminated.
        self.check(unsafe { ffi::hlua_unregister(self.ptr(), scope, c.as_ptr()) })?;
        self.forget(scope, name);
        Ok(())
    }

    /// Drops the registration for (scope, name), if any, retiring it safely.
    fn forget(&self, scope: ffi::hlua_Script, name: &str) {
        let old = self.0.regs.borrow_mut().remove(&(scope, name.to_string()));
        if let Some(old) = old {
            self.retire(old);
        }
    }

    /// Loads `scripts.<name>` on demand from the source `f` returns (None: the script sees an error). Replaces any earlier resolver.
    pub fn set_resolver(&self, f: impl Fn(&str) -> Option<(String, Policy)> + 'static) {
        let r = Box::new(Resolver { world: Rc::downgrade(&self.0), f: Box::new(f) });
        let ud = &*r as *const Resolver as *mut c_void;
        // SAFETY: ud stays valid until hlua can no longer start it: the old box is retired after this call.
        unsafe { ffi::hlua_world_resolver(self.ptr(), resolver_trampoline, ud) };
        let old = self.0.resolver.borrow_mut().replace(r);
        if let Some(old) = old {
            self.retire(old);
        }
    }
}

unsafe extern "C" fn resolver_trampoline(ud: *mut c_void, w: *mut ffi::hlua_World, name: *const c_char) -> c_int {
    // SAFETY: ud is the live Resolver set by set_resolver; it is only freed via retire.
    let reg = &*(ud as *const Resolver);
    let r = catch_unwind(AssertUnwindSafe(|| {
        let name = CStr::from_ptr(name).to_str().ok()?;
        let (code, policy) = (reg.f)(name)?;
        let p = policy.raw();
        let cn = CString::new(name).ok()?;
        (ffi::hlua_load(w, cn.as_ptr(), code.as_ptr() as *const c_char, code.len(), &p) != 0).then_some(())
    }));
    match r {
        Ok(Some(())) => 0,
        Ok(None) => 1,
        Err(payload) => {
            stash_panic(&reg.world, payload);
            1
        }
    }
}

/// Keeps the first panic payload for the outermost entry to rethrow; a nested panic while stashing is dropped.
fn stash_panic(world: &Weak<Inner>, payload: Box<dyn Any + Send>) {
    if let Some(inner) = world.upgrade() {
        let _ = catch_unwind(AssertUnwindSafe(|| {
            let mut p = inner.panic.borrow_mut();
            if p.is_none() {
                *p = Some(payload);
            }
        }));
    }
}

impl Script {
    /// Removes this script's own callback `name`; Err if there is none.
    pub fn unregister(&self, name: &str) -> Result<()> {
        self.world.unregister_in(self.id, name)
    }

    /// Registers `f` as global `name` in this script only.
    pub fn register<A: FromLuaMulti, R: CallbackReturn>(&self, name: &str, f: impl Fn(&Script, A) -> R + 'static) -> Result<()> {
        self.world.register_in(self.id, name, f)
    }
}

/// Swaps the world's conversion counters for the calling script's own while its callback runs.
/// Nested callbacks (callback -> Lua -> callback) flush the outer caller's counts to the map first and reload them on exit.
struct CallerBudget<'a>(&'a World, ffi::hlua_Script, (u32, u64, u64), Option<ffi::hlua_Script>);
impl<'a> CallerBudget<'a> {
    fn new(world: &'a World, caller: ffi::hlua_Script) -> Self {
        let i = &world.0;
        let saved = i.conv.get();
        if let Some(p) = i.active.get() {
            i.callers.borrow_mut().insert(p, (saved.1, saved.2));
        }
        let (e, b) = i.callers.borrow().get(&caller).copied().unwrap_or((0, 0));
        i.conv.set((saved.0, e, b));
        CallerBudget(world, caller, saved, i.active.replace(Some(caller)))
    }
}
impl Drop for CallerBudget<'_> {
    fn drop(&mut self) {
        let i = &self.0 .0;
        let (_, e, b) = i.conv.get();
        let mut m = i.callers.borrow_mut();
        m.insert(self.1, (e, b));
        let (pe, pb) = self.3.and_then(|p| m.get(&p).copied()).unwrap_or((self.2 .1, self.2 .2));
        i.conv.set((self.2 .0, pe, pb));
        i.active.set(self.3);
    }
}

unsafe extern "C" fn trampoline(
    ud: *mut c_void,
    w: *mut ffi::hlua_World,
    caller: ffi::hlua_Script,
    args: *const ffi::hlua_Value,
    nargs: i32,
    out: *mut ffi::hlua_Value,
    maxout: i32,
    nout: *mut i32,
) -> c_int {
    // Nothing in here may unwind into C: every Rust step runs inside catch_unwind.
    let r = catch_unwind(AssertUnwindSafe(|| -> std::result::Result<bool, String> {
        // SAFETY: ud is a live Registration (freed only via retire, never while a call can start).
        let reg = &*(ud as *const Registration);
        let world = World(reg.world.upgrade().ok_or("hlua: world is gone")?);
        // hlua copies a callback's results onto its own stack right after it returns, so earlier ones are free.
        let _budget = CallerBudget::new(&world, caller);
        let stale = std::mem::take(&mut *world.0.pending.borrow_mut());
        drop(stale);
        let raw = if nargs <= 0 { &[][..] } else { std::slice::from_raw_parts(args, nargs as usize) };
        // SAFETY: args were written by hlua for this world and stay valid until we return.
        let args: Vec<std::result::Result<Value, _>> = raw.iter().map(|a| from_raw(&world, a)).collect(); // all converted: every ref owned or released
        let args = args.into_iter().collect::<crate::Result<Vec<Value>>>().map_err(|e| e.to_string())?;
        let n = ffi::hlua_scriptname(w, caller);
        let name = if n.is_null() { String::new() } else { CStr::from_ptr(n).to_string_lossy().into_owned() };
        let script = Script { world: world.clone(), id: caller, name };
        let (mut vals, yields) = (reg.f)(&script, args)?;
        vals.truncate(maxout.max(0) as usize);
        for (i, v) in vals.iter().enumerate() {
            *out.add(i) = to_raw(v);
        }
        *nout = vals.len() as i32;
        // Result strings/refs must outlive this return: hlua copies them after it.
        world.0.pending.borrow_mut().extend(vals);
        Ok(yields)
    }));
    match r {
        Ok(Ok(yields)) => if yields { crate::value::YIELD } else { 0 },
        Ok(Err(msg)) => {
            let c = CString::new(msg.replace('\0', " ")).unwrap_or_default();
            ffi::hlua_seterror(w, c.as_ptr());
            1
        }
        Err(payload) => {
            // The script sees "callback failed"; Rust gets the panic back when the outermost entry returns.
            stash_panic(&(*(ud as *const Registration)).world, payload);
            1
        }
    }
}

#[cfg(test)]
mod tests {
    use crate::{Policy, Script, World};

    #[test]
    fn earlier_result_refs_are_freed_before_the_call_ends() {
        let w = World::new();
        w.register("mk", |c: &Script, ()| c.world().create_table()).unwrap();
        w.register("held", |c: &Script, ()| c.world().0.pending.borrow().len() as i64).unwrap();
        let s = w.load("a", "function exports.f() for i = 1, 50 do mk() end return held() end", Policy::safe()).unwrap();
        assert_eq!(s.call::<i64>("f", ()).unwrap(), 0);
    }

    #[test]
    fn earlier_result_strings_are_freed_before_the_call_ends() {
        let w = World::new();
        w.register("str", |_: &Script, ()| "x".repeat(100)).unwrap();
        w.register("held", |c: &Script, ()| c.world().0.pending.borrow().len() as i64).unwrap();
        let s = w.load("a", "function exports.f() for i = 1, 50 do str() end return held() end", Policy::safe()).unwrap();
        assert_eq!(s.call::<i64>("f", ()).unwrap(), 0);
    }
}
