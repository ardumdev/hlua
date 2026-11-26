//! Safe Rust bindings to hlua. Every type holds an `Rc`, so a world stays on one thread.
mod callback;
mod coroutine;
mod ffi;
mod table;
mod value;

pub use callback::{CallbackReturn, Yield};
pub use coroutine::{CoStatus, Resumed};
pub use value::{Bytes, Coroutine, FromLua, FromLuaMulti, Function, IntoLua, IntoLuaMulti, Table, Value};

use std::ffi::{c_char, CStr, CString};
use std::fmt;
use std::ops::BitOr;
use std::any::Any;
use std::cell::{Cell, RefCell};
use std::collections::HashMap;
use std::rc::Rc;

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Error(String);

impl Error {
    pub fn new(msg: impl Into<String>) -> Error {
        Error(msg.into())
    }
    pub fn message(&self) -> &str {
        &self.0
    }
}
impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(&self.0)
    }
}
impl std::error::Error for Error {}
pub type Result<T> = std::result::Result<T, Error>;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Libs(u32);

impl Libs {
    pub const BASE: Libs = Libs(0x1);
    pub const PACKAGE: Libs = Libs(0x2);
    pub const COROUTINE: Libs = Libs(0x4);
    pub const DEBUG: Libs = Libs(0x8);
    pub const IO: Libs = Libs(0x10);
    pub const MATH: Libs = Libs(0x20);
    pub const OS: Libs = Libs(0x40);
    pub const STRING: Libs = Libs(0x80);
    pub const TABLE: Libs = Libs(0x100);
    pub const UTF8: Libs = Libs(0x200);
    /// Globals subscribe/unsubscribe/event_set/fire (built-in events).
    pub const EVENTS: Libs = Libs(0x400);
    pub const TRUSTED: Libs = Libs(0x10000);
    /// Other scripts cannot read this script's exports (the host still can).
    pub const NOEXPORT: Libs = Libs(0x20000);
    /// This script cannot read other scripts' exports.
    pub const NOIMPORT: Libs = Libs(0x40000);
    pub const SAFE: Libs = Libs(0x1 | 0x4 | 0x20 | 0x40 | 0x80 | 0x100 | 0x200 | 0x400);
    pub const ALL: Libs = Libs(0x7FF | 0x10000);
    pub fn bits(self) -> u32 {
        self.0
    }
}
impl BitOr for Libs {
    type Output = Libs;
    fn bitor(self, o: Libs) -> Libs {
        Libs(self.0 | o.0)
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Policy {
    pub libs: Libs,
    pub memory: u64,
    pub steps_per_frame: u64,
    pub steps_per_call: u64,
}

impl Policy {
    pub fn safe() -> Policy {
        Policy { libs: Libs::SAFE, memory: 0, steps_per_frame: 0, steps_per_call: 0 }
    }
    pub fn trusted() -> Policy {
        Policy { libs: Libs::ALL, ..Policy::safe() }
    }
    fn raw(&self) -> ffi::hlua_Policy {
        ffi::hlua_Policy { libs: self.libs.0, memory: self.memory, steps_per_frame: self.steps_per_frame, steps_per_call: self.steps_per_call }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Usage {
    pub memory: u64,
    pub steps_this_frame: u64,
}

struct Inner {
    ptr: *mut ffi::hlua_World,
    depth: Cell<u32>,                                                  // world-entering FFI calls in progress
    panic: RefCell<Option<Box<dyn Any + Send>>>,                       // first callback panic, rethrown at depth 0
    regs: RefCell<HashMap<(ffi::hlua_Script, String), Box<callback::Registration>>>, // scope 0 = world-wide
    retired: RefCell<Vec<Box<dyn Any>>>,                                // registrations/resolvers replaced while a callback ran
    resolver: RefCell<Option<Box<callback::Resolver>>>,
    pending: RefCell<Vec<Value>>,                                      // the last callback's results, until hlua copied them
    callers: RefCell<HashMap<ffi::hlua_Script, (u64, u64)>>,              // per calling script: (elements, bytes) used by its typed callbacks
    active: Cell<Option<ffi::hlua_Script>>,                                // script whose callback is running (conv holds its counts)
    conv: Cell<(u32, u64, u64)>,                                       // table conversion: (nesting, elements, string bytes)
}

impl Drop for Inner {
    fn drop(&mut self) {
        // SAFETY: the pointer came from hlua_world_new and is freed exactly once, here.
        unsafe { ffi::hlua_world_free(self.ptr) }
    }
}

/// One Lua world; clones share it.
#[derive(Clone)]
pub struct World(Rc<Inner>);

fn cstr(s: &str) -> Result<CString> {
    CString::new(s).map_err(|_| Error::new("hlua: string contains NUL"))
}

impl World {
    pub fn new() -> World {
        // SAFETY: no preconditions.
        let p = unsafe { ffi::hlua_world_new() };
        assert!(!p.is_null(), "hlua_world_new returned NULL (out of memory)");
        World(Rc::new(Inner {
            ptr: p,
            depth: Cell::new(0),
            panic: RefCell::new(None),
            regs: RefCell::new(HashMap::new()),
            retired: RefCell::new(Vec::new()),
            resolver: RefCell::new(None),
            pending: RefCell::new(Vec::new()),
            callers: RefCell::new(HashMap::new()),
            active: Cell::new(None),
            conv: Cell::new((0, 0, 0)),
        }))
    }

    fn ptr(&self) -> *mut ffi::hlua_World {
        self.0.ptr
    }

    /// Wraps an FFI call that may run Lua (and so callbacks). The outermost one starts a new conversion budget; when it returns,
    /// frees retired registrations and pending results, then rethrows a callback panic.
    pub(crate) fn enter<T>(&self, f: impl FnOnce() -> T) -> T {
        let d = &self.0.depth;
        let (n, _, _) = self.0.conv.get();
        if d.get() == 0 && n == 0 {
            self.0.callers.borrow_mut().clear();
            self.0.conv.set((0, 0, 0)); // outermost host entry, not a get inside a host-side conversion: new budget
        }
        d.set(d.get() + 1);
        let r = f(); // only FFI calls go in here; trampolines never unwind
        d.set(d.get() - 1);
        if d.get() == 0 {
            let retired = std::mem::take(&mut *self.0.retired.borrow_mut());
            let pending = std::mem::take(&mut *self.0.pending.borrow_mut());
            drop((retired, pending));
            let p = self.0.panic.borrow_mut().take();
            if let Some(p) = p {
                std::panic::resume_unwind(p);
            }
        }
        r
    }

    // Copies hlua_lasterror at once: it is only valid until the next call.
    fn err(&self) -> Error {
        // SAFETY: the world is live; the returned string is NUL-terminated and copied before any other call.
        let p = unsafe { ffi::hlua_lasterror(self.ptr()) };
        if p.is_null() {
            return Error::new("hlua: unknown error");
        }
        Error::new(unsafe { CStr::from_ptr(p) }.to_string_lossy().into_owned())
    }

    fn check(&self, rc: i32) -> Result<()> {
        if rc == 0 { Ok(()) } else { Err(self.err()) }
    }

    pub fn load(&self, name: &str, code: &str, policy: Policy) -> Result<Script> {
        let cname = cstr(name)?;
        let p = policy.raw();
        // SAFETY: cname is NUL-terminated, code is passed with its length, p outlives the call.
        let id = self.enter(|| unsafe { ffi::hlua_load(self.ptr(), cname.as_ptr(), code.as_ptr() as *const c_char, code.len(), &p) });
        if id == 0 {
            return Err(self.err());
        }
        // SAFETY: id is a loaded script, so the name is a valid NUL-terminated string; copied now.
        let n = unsafe { ffi::hlua_scriptname(self.ptr(), id) };
        let name = if n.is_null() { name.to_string() } else { unsafe { CStr::from_ptr(n) }.to_string_lossy().into_owned() };
        Ok(Script { world: self.clone(), id, name })
    }

    /// The loaded script called `name`, or `None` (also while it is still loading). Never calls the resolver.
    pub fn script(&self, name: &str) -> Option<Script> {
        let cname = cstr(name).ok()?; // a name with a NUL cannot be loaded
        // SAFETY: cname is NUL-terminated; hlua_script runs no Lua.
        let id = unsafe { ffi::hlua_script(self.ptr(), cname.as_ptr()) };
        (id != 0).then(|| Script { world: self.clone(), id, name: name.to_string() })
    }

    /// Caps the host state's memory in bytes (0 = unlimited). Copies into it fail with "not enough memory".
    pub fn set_host_memory_limit(&self, bytes: u64) -> Result<()> {
        let p = Policy { memory: bytes, ..Policy::safe() }.raw();
        // SAFETY: the world is live and p outlives the call; id 0 is the host state.
        self.check(unsafe { ffi::hlua_policy(self.ptr(), 0, &p) })
    }
    /// Bytes the host state currently uses.
    pub fn host_memory_used(&self) -> Result<u64> {
        let (mut memory, mut steps) = (0, 0);
        // SAFETY: both out-pointers are valid for the call.
        self.check(unsafe { ffi::hlua_usage(self.ptr(), 0, &mut memory, &mut steps) })?;
        Ok(memory)
    }

    /// Host refs (tables, functions) minted in this world and not yet released: a leak counter.
    pub fn live_refs(&self) -> u64 {
        // SAFETY: the world is live; the call cannot fail or run Lua.
        unsafe { ffi::hlua_liverefs(self.ptr()) }
    }

    pub fn tick(&self) {
        // SAFETY: the world is live.
        self.enter(|| unsafe { ffi::hlua_world_tick(self.ptr()) })
    }

    /// Runs every handler subscribed to `event` with a copy of `fields`; handlers may change only the `writable` keys, and the result is written back into `fields`.
    pub fn fire(&self, event: &str, fields: &Table, writable: &[&str]) -> Result<Fired> {
        value::same_world(&fields.0, self)?;
        let ev = cstr(event)?;
        let names = writable.iter().map(|s| cstr(s)).collect::<Result<Vec<_>>>()?;
        let ptrs: Vec<*const c_char> = names.iter().map(|c| c.as_ptr()).collect();
        let (mut cancelled, mut failed) = (0, 0);
        // SAFETY: ev and every name are NUL-terminated and outlive the call; ptrs has writable.len() entries; the out-pointers are valid.
        let rc = self.enter(|| unsafe { ffi::hlua_fire(self.ptr(), ev.as_ptr(), fields.0.id, ptrs.as_ptr(), ptrs.len() as i32, &mut cancelled, &mut failed) });
        self.check(rc)?;
        Ok(Fired { cancelled: cancelled != 0, failed: failed as u32 })
    }
}

impl Default for World {
    fn default() -> World {
        World::new()
    }
}

/// Outcome of `World::fire`: whether a handler cancelled the event, and how many handlers errored.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Fired {
    pub cancelled: bool,
    pub failed: u32,
}

#[derive(Clone)]
pub struct Script {
    world: World,
    id: ffi::hlua_Script,
    name: String,
}

impl Script {
    pub fn name(&self) -> &str {
        &self.name
    }
    pub fn world(&self) -> World {
        self.world.clone()
    }
    /// Calls the script's exported global function `export`; at most 16 results.
    pub fn call<R: FromLuaMulti>(&self, export: &str, args: impl IntoLuaMulti) -> Result<R> {
        let w = &self.world;
        let args = args.into_lua_multi(w)?;
        let c = cstr(export)?;
        let out = value::call_raw(w, &args, |a, n, out, max, nout| {
            // SAFETY: a/n point at raw views of args (alive here), out has room for max values.
            unsafe { ffi::hlua_call(w.ptr(), self.id, c.as_ptr(), a, n, out, max, nout) }
        })?;
        R::from_lua_multi(out, w)
    }
    /// `policy.libs` is ignored: libraries are fixed at load.
    pub fn set_limits(&self, policy: Policy) -> Result<()> {
        let p = policy.raw();
        // SAFETY: the world is live and p outlives the call.
        self.world.check(unsafe { ffi::hlua_policy(self.world.ptr(), self.id, &p) })
    }
    pub fn remove(&self, path: &str) -> Result<()> {
        let c = cstr(path)?;
        // SAFETY: c is NUL-terminated.
        self.world.check(unsafe { ffi::hlua_remove(self.world.ptr(), self.id, c.as_ptr()) })
    }
    pub fn usage(&self) -> Result<Usage> {
        let (mut memory, mut steps_this_frame) = (0, 0);
        // SAFETY: both out-pointers are valid for the call.
        self.world.check(unsafe { ffi::hlua_usage(self.world.ptr(), self.id, &mut memory, &mut steps_this_frame) })?;
        Ok(Usage { memory, steps_this_frame })
    }
    /// Runs a full garbage collection in this script. Errors while the script is running.
    pub fn collect_garbage(&self) -> Result<()> {
        let w = &self.world;
        // SAFETY: the world is live; finalizers may run callbacks, so it goes through enter.
        w.check(w.enter(|| unsafe { ffi::hlua_collect(w.ptr(), self.id) }))
    }
    pub fn unload(self) -> Result<()> {
        // SAFETY: the world is live.
        let w = &self.world;
        w.check(w.enter(|| unsafe { ffi::hlua_unload(w.ptr(), self.id) }))?;
        // hlua never starts this script's callbacks again.
        let mine: Vec<_> = w.0.regs.borrow().keys().filter(|k| k.0 == self.id).cloned().collect();
        for k in mine {
            let r = w.0.regs.borrow_mut().remove(&k);
            if let Some(r) = r {
                w.retire(r);
            }
        }
        Ok(())
    }
}
