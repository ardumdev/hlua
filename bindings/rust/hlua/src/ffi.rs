#![allow(non_camel_case_types)]
use std::os::raw::{c_char, c_int, c_void};

pub type hlua_Script = u32;
pub type hlua_Ref = u64;
pub enum hlua_World {}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct hlua_Policy {
    pub libs: u32,
    pub memory: u64,
    pub steps_per_frame: u64,
    pub steps_per_call: u64,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct hlua_Value {
    pub type_: i32,
    pub boolean: i32,
    pub integer: i64,
    pub number: f64,
    pub str: *const c_char,
    pub len: usize,
    pub ref_: hlua_Ref,
}

pub type hlua_Callback = unsafe extern "C" fn(*mut c_void, *mut hlua_World, hlua_Script, *const hlua_Value, i32, *mut hlua_Value, i32, *mut i32) -> c_int;
pub type hlua_Resolver = unsafe extern "C" fn(*mut c_void, *mut hlua_World, *const c_char) -> c_int;

#[allow(dead_code)] // value/table/callback functions are used by plans 26-29
extern "C" {
    pub fn hlua_world_new() -> *mut hlua_World;
    pub fn hlua_world_free(w: *mut hlua_World);
    pub fn hlua_world_tick(w: *mut hlua_World);
    pub fn hlua_fire(w: *mut hlua_World, event: *const c_char, fields: hlua_Ref, writable: *const *const c_char, nwritable: i32, cancelled: *mut i32, failed: *mut i32) -> c_int;
    pub fn hlua_world_resolver(w: *mut hlua_World, f: hlua_Resolver, ud: *mut c_void);
    pub fn hlua_lasterror(w: *mut hlua_World) -> *const c_char;
    pub fn hlua_seterror(w: *mut hlua_World, msg: *const c_char);
    pub fn hlua_load(w: *mut hlua_World, name: *const c_char, code: *const c_char, len: usize, p: *const hlua_Policy) -> hlua_Script;
    pub fn hlua_unload(w: *mut hlua_World, s: hlua_Script) -> c_int;
    pub fn hlua_script(w: *mut hlua_World, name: *const c_char) -> hlua_Script;
    pub fn hlua_collect(w: *mut hlua_World, s: hlua_Script) -> c_int;
    pub fn hlua_scriptname(w: *mut hlua_World, s: hlua_Script) -> *const c_char;
    pub fn hlua_policy(w: *mut hlua_World, s: hlua_Script, p: *const hlua_Policy) -> c_int;
    pub fn hlua_remove(w: *mut hlua_World, s: hlua_Script, path: *const c_char) -> c_int;
    pub fn hlua_register(w: *mut hlua_World, s: hlua_Script, name: *const c_char, f: hlua_Callback, ud: *mut c_void) -> c_int;
    pub fn hlua_unregister(w: *mut hlua_World, s: hlua_Script, name: *const c_char) -> c_int;
    pub fn hlua_call(w: *mut hlua_World, s: hlua_Script, export: *const c_char, args: *const hlua_Value, nargs: i32, out: *mut hlua_Value, maxout: i32, nout: *mut i32) -> c_int;
    pub fn hlua_callref(w: *mut hlua_World, f: hlua_Ref, args: *const hlua_Value, nargs: i32, out: *mut hlua_Value, maxout: i32, nout: *mut i32) -> c_int;
    pub fn hlua_resume(w: *mut hlua_World, co: hlua_Ref, args: *const hlua_Value, nargs: i32, out: *mut hlua_Value, maxout: i32, nout: *mut i32) -> c_int;
    pub fn hlua_costatus(w: *mut hlua_World, co: hlua_Ref) -> c_int;
    pub fn hlua_usage(w: *mut hlua_World, s: hlua_Script, memory: *mut u64, steps: *mut u64) -> c_int;
    pub fn hlua_liverefs(w: *mut hlua_World) -> u64;
    pub fn hlua_table_new(w: *mut hlua_World) -> hlua_Ref;
    pub fn hlua_table_get(w: *mut hlua_World, t: hlua_Ref, key: *const hlua_Value, out: *mut hlua_Value) -> c_int;
    pub fn hlua_table_set(w: *mut hlua_World, t: hlua_Ref, key: *const hlua_Value, val: *const hlua_Value) -> c_int;
    pub fn hlua_table_next(w: *mut hlua_World, t: hlua_Ref, key: *mut hlua_Value, val: *mut hlua_Value) -> c_int;
    pub fn hlua_table_len(w: *mut hlua_World, t: hlua_Ref, len: *mut u64) -> c_int;
    pub fn hlua_release(w: *mut hlua_World, r: hlua_Ref);
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::mem::{offset_of, size_of};
    #[test]
    fn layout() {
        assert_eq!(size_of::<hlua_Value>(), 48);
        assert_eq!(
            [offset_of!(hlua_Value, type_), offset_of!(hlua_Value, boolean), offset_of!(hlua_Value, integer),
             offset_of!(hlua_Value, number), offset_of!(hlua_Value, str), offset_of!(hlua_Value, len), offset_of!(hlua_Value, ref_)],
            [0, 4, 8, 16, 24, 32, 40]);
        assert_eq!(size_of::<hlua_Policy>(), 32);
        assert_eq!(
            [offset_of!(hlua_Policy, libs), offset_of!(hlua_Policy, memory), offset_of!(hlua_Policy, steps_per_frame), offset_of!(hlua_Policy, steps_per_call)],
            [0, 8, 16, 24]);
    }
}
