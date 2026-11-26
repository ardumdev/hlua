using System;
using System.Runtime.InteropServices;
using System.Text;

namespace Hlua
{
    [StructLayout(LayoutKind.Sequential)]
    internal struct NativePolicy { public uint Libs; public ulong Memory, StepsPerFrame, StepsPerCall; }

    [StructLayout(LayoutKind.Sequential)]
    internal unsafe struct HluaValue { public int Type, Boolean; public long Integer; public double Number; public byte* Str; public UIntPtr Len; public ulong Ref; }

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    internal unsafe delegate int NativeCallback(IntPtr ud, IntPtr w, uint caller, HluaValue* args, int nargs, HluaValue* @out, int maxout, int* nout);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    internal unsafe delegate int NativeResolver(IntPtr ud, IntPtr w, byte* name);

    // IL2CPP looks this attribute up by name to allow a static method as a native callback.
    [AttributeUsage(AttributeTargets.Method)]
    internal sealed class MonoPInvokeCallbackAttribute : Attribute { public MonoPInvokeCallbackAttribute(Type type) { } }

    // The C ABI of hlua/hlua.h; blittable signatures only (IL2CPP-safe).
    internal static unsafe class Native
    {
        const string L = "hlua";
        const CallingConvention C = CallingConvention.Cdecl;
        public const int Yield = 2; // HLUA_YIELD

        [DllImport(L, CallingConvention = C)] public static extern IntPtr hlua_world_new();
        [DllImport(L, CallingConvention = C)] public static extern void hlua_world_free(IntPtr w);
        [DllImport(L, CallingConvention = C)] public static extern void hlua_world_tick(IntPtr w);
        [DllImport(L, CallingConvention = C)] public static extern byte* hlua_lasterror(IntPtr w);
        [DllImport(L, CallingConvention = C)] public static extern uint hlua_load(IntPtr w, byte* name, byte* code, UIntPtr len, NativePolicy* p);
        [DllImport(L, CallingConvention = C)] public static extern int hlua_unload(IntPtr w, uint s);
        [DllImport(L, CallingConvention = C)] public static extern int hlua_policy(IntPtr w, uint s, NativePolicy* p);
        [DllImport(L, CallingConvention = C)] public static extern int hlua_remove(IntPtr w, uint s, byte* path);
        [DllImport(L, CallingConvention = C)] public static extern uint hlua_script(IntPtr w, byte* name);
        [DllImport(L, CallingConvention = C)] public static extern int hlua_collect(IntPtr w, uint s);
        [DllImport(L, CallingConvention = C)] public static extern ulong hlua_liverefs(IntPtr w);
        [DllImport(L, CallingConvention = C)] public static extern int hlua_usage(IntPtr w, uint s, ulong* memory, ulong* steps);

        [DllImport(L, CallingConvention = C)] public static extern int hlua_call(IntPtr w, uint s, byte* export, HluaValue* args, int nargs, HluaValue* @out, int maxout, int* nout);
        [DllImport(L, CallingConvention = C)] public static extern int hlua_callref(IntPtr w, ulong fn, HluaValue* args, int nargs, HluaValue* @out, int maxout, int* nout);
        [DllImport(L, CallingConvention = C)] public static extern int hlua_resume(IntPtr w, ulong co, HluaValue* args, int nargs, HluaValue* @out, int maxout, int* nout);
        [DllImport(L, CallingConvention = C)] public static extern int hlua_costatus(IntPtr w, ulong co);
        [DllImport(L, CallingConvention = C)] public static extern ulong hlua_table_new(IntPtr w);
        [DllImport(L, CallingConvention = C)] public static extern int hlua_table_get(IntPtr w, ulong t, HluaValue* key, HluaValue* @out);
        [DllImport(L, CallingConvention = C)] public static extern int hlua_table_set(IntPtr w, ulong t, HluaValue* key, HluaValue* val);
        [DllImport(L, CallingConvention = C)] public static extern int hlua_table_next(IntPtr w, ulong t, HluaValue* key, HluaValue* val);
        [DllImport(L, CallingConvention = C)] public static extern int hlua_table_len(IntPtr w, ulong t, ulong* len);
        [DllImport(L, CallingConvention = C)] public static extern void hlua_release(IntPtr w, ulong r);
        [DllImport(L, CallingConvention = C)] public static extern void hlua_seterror(IntPtr w, byte* msg);
        [DllImport(L, CallingConvention = C)] public static extern byte* hlua_scriptname(IntPtr w, uint s);
        [DllImport(L, CallingConvention = C)] public static extern int hlua_register(IntPtr w, uint s, byte* name, NativeCallback f, IntPtr ud);

        [DllImport(L, CallingConvention = C)] public static extern int hlua_fire(IntPtr w, byte* evt, ulong fields, byte** writable, int nwritable, int* cancelled, int* failed);

        [DllImport(L, CallingConvention = C)] public static extern int hlua_unregister(IntPtr w, uint s, byte* name);
        [DllImport(L, CallingConvention = C)] public static extern void hlua_world_resolver(IntPtr w, NativeResolver? f, IntPtr ud);

        public static byte[] Utf8Z(string s, string what)
        {
            if (s.IndexOf('\0') >= 0) throw new ArgumentException(what + " must not contain NUL");
            var b = new byte[Encoding.UTF8.GetByteCount(s) + 1];
            Encoding.UTF8.GetBytes(s, 0, s.Length, b, 0);
            return b;
        }

        public static string LastError(IntPtr w)
        {
            var p = hlua_lasterror(w); // valid until the next call: copy now
            return p == null ? "unknown error" : Marshal.PtrToStringUTF8((IntPtr)p) ?? "unknown error";
        }
    }
}
