//! Coroutine methods: resume and status.
use crate::value::{call_raw, YIELD};
use crate::{ffi, Coroutine, FromLuaMulti, IntoLuaMulti, Result};
use std::cell::Cell;

/// What one `resume` did: the coroutine yielded these values, or returned them and is now dead.
#[derive(Debug, PartialEq, Eq)]
pub enum Resumed<R> {
    Yielded(R),
    Finished(R),
}

/// HLUA_CO_*: `Running` only from inside a callback this coroutine runs; `Normal` while it resumed another.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum CoStatus {
    Suspended,
    Running,
    Normal,
    Dead,
}

impl Coroutine {
    /// Resumes it in its script (metered like a script-side resume); at most 16 results.
    /// Err if it fails, is dead or not suspended, or its script was unloaded.
    pub fn resume<A: IntoLuaMulti, R: FromLuaMulti>(&self, args: A) -> Result<Resumed<R>> {
        let w = &self.0.world;
        let args = args.into_lua_multi(w)?;
        let yielded = Cell::new(false);
        let out = call_raw(w, &args, |a, n, out, max, nout| {
            // SAFETY: a/n point at raw views of args (alive here), out has room for max values.
            let rc = unsafe { ffi::hlua_resume(w.ptr(), self.0.id, a, n, out, max, nout) };
            yielded.set(rc == YIELD);
            if rc == YIELD { 0 } else { rc }
        })?;
        let r = R::from_lua_multi(out, w)?;
        Ok(if yielded.get() { Resumed::Yielded(r) } else { Resumed::Finished(r) })
    }

    /// Reads its status without running script code.
    pub fn status(&self) -> Result<CoStatus> {
        let w = &self.0.world;
        // SAFETY: the world is live; no script code runs.
        Ok(match unsafe { ffi::hlua_costatus(w.ptr(), self.0.id) } {
            0 => CoStatus::Suspended,
            1 => CoStatus::Running,
            2 => CoStatus::Normal,
            3 => CoStatus::Dead,
            _ => return Err(w.err()),
        })
    }
}
