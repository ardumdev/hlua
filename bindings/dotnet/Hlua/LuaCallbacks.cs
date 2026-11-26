using System;
using System.Collections.Generic;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;

namespace Hlua
{
    // One registered delegate; its GCHandle is the native 'ud'.
    internal sealed unsafe class Callback
    {
        internal static readonly NativeCallback Entry = Run; // static field: the native pointer must stay valid

        readonly LuaWorld _world;
        readonly Delegate _fn;
        readonly Type[] _types;
        readonly bool _wantsScript, _rawArgs, _void;

        internal Callback(LuaWorld world, Delegate fn)
        {
            _world = world;
            _fn = fn;
            var inv = fn.GetType().GetMethod("Invoke")!; // not fn.Method: a closed static (extension) method lists its bound parameter
            var ps = inv.GetParameters();
            _types = Array.ConvertAll(ps, p => p.ParameterType);
            _wantsScript = _types.Length > 0 && _types[0] == typeof(LuaScript);
            _rawArgs = _types.Length == (_wantsScript ? 2 : 1) && _types[_types.Length - 1] == typeof(object[]);
            _void = inv.ReturnType == typeof(void);
        }

        [MonoPInvokeCallback(typeof(NativeCallback))]
        static int Run(IntPtr ud, IntPtr wh, uint caller, HluaValue* args, int nargs, HluaValue* @out, int maxout, int* nout)
        {
            *nout = 0;
            LuaWorld? w = null;
            try // nothing may unwind into C
            {
                var cb = (Callback)GCHandle.FromIntPtr(ud).Target!;
                w = cb._world;
                w.Depth++;
                try { return cb.Invoke(caller, args, nargs, @out, maxout, nout); }
                finally { w.Depth--; }
            }
            catch (Exception e)
            {
                if (w != null && w.Pending == null) w.Pending = e;
                return 1; // the script sees "callback failed"
            }
        }

        internal static readonly NativeResolver ResolverEntry = Resolve; // static field: the native pointer must stay valid

        [MonoPInvokeCallback(typeof(NativeResolver))]
        static int Resolve(IntPtr ud, IntPtr wh, byte* name)
        {
            LuaWorld? w = null;
            try // nothing may unwind into C
            {
                w = (LuaWorld)GCHandle.FromIntPtr(ud).Target!;
                w.Depth++;
                try { return w.Resolve(Marshal.PtrToStringUTF8((IntPtr)name)!); }
                finally { w.Depth--; }
            }
            catch (Exception e)
            {
                if (w != null && w.Pending == null) w.Pending = e;
                return 1;
            }
        }

        int Invoke(uint caller, HluaValue* args, int nargs, HluaValue* @out, int maxout, int* nout)
        {
            var w = _world;
            w.FreeResultStrings(); // hlua copied the previous callback's result strings already
            object?[] raw;
            try { raw = Values.FromLuaAll(w, args, nargs); }
            catch (LuaException e) { return Fail(e.Message); }
            var call = new object?[_types.Length];
            object? r;
            try
            {
                int k = 0;
                if (_wantsScript) call[k++] = w.ScriptFor(caller);
                if (_rawArgs) call[k] = raw;
                else
                    for (int i = 0; k < call.Length; i++, k++)
                        call[k] = i < nargs ? Values.Convert(raw[i], _types[k], w.BudgetFor(caller)) : _types[k].IsValueType ? Activator.CreateInstance(_types[k]) : null;
            }
            catch (Exception e) when (e is InvalidCastException || e is OverflowException)
            {
                Dispose(raw, call);
                return Fail(e.Message);
            }
            try { r = _fn.DynamicInvoke(call); }
            catch (TargetInvocationException e) when (e.InnerException is LuaException le) { return Fail(le.Message); }
            catch (TargetInvocationException e) when (e.InnerException != null)
            {
                if (w.Pending == null) w.Pending = e.InnerException;
                return 1;
            }
            finally { Dispose(raw, call); }
            if (_void) return 0;
            object?[] res;
            if (r is LuaYield y) res = y.Values;
            else if (r is ITuple t) { res = new object?[t.Length]; for (int i = 0; i < t.Length; i++) res[i] = t[i]; }
            else res = new[] { r };
            *nout = Values.Results(w, res, @out, maxout);
            return r is LuaYield ? Native.Yield : 0;
        }

        // Received tables/functions handed to the delegate are its own; the rest are released here.
        void Dispose(object?[] raw, object?[] call)
        {
            if (_rawArgs) return;
            foreach (var x in raw) if (x is IDisposable d && Array.IndexOf(call, x) < 0) d.Dispose();
        }

        int Fail(string msg)
        {
            fixed (byte* p = Native.Utf8Z(msg.Replace('\0', ' '), nameof(msg))) Native.hlua_seterror(_world.Handle, p);
            return 1;
        }
    }
}
