using System;
using System.Collections;
using System.Collections.Generic;
using System.Globalization;
using System.Text;

namespace Hlua
{
    internal static unsafe class Values
    {
        const int MaxOut = 16; // hlua drops results beyond maxout
        static readonly UTF8Encoding Strict = new UTF8Encoding(false, true);

        internal static void Release(LuaWorld w, ref ulong rf)
        {
            if (rf == 0 || w.Handle == IntPtr.Zero) return; // world already freed the ref
            Native.hlua_release(w.Check(), rf);
            rf = 0;
        }

        const int MaxDepth = 100;
        delegate void Body(HluaValue* vals);
        delegate int NativeCall(IntPtr h, HluaValue* args, int nargs, HluaValue* @out, int* nout);

        internal static object?[] Call(LuaWorld w, uint script, string export, object?[]? args)
        {
            var ex = Native.Utf8Z(export, nameof(export));
            return Invoke(w, args, (h, a, n, o, no) => { fixed (byte* ep = ex) return Native.hlua_call(h, script, ep, a, n, o, MaxOut, no); }, out _);
        }

        internal static object?[] CallRef(LuaWorld w, ulong fn, object?[]? args)
        {
            Live(fn);
            return Invoke(w, args, (h, a, n, o, no) => Native.hlua_callref(h, fn, a, n, o, MaxOut, no), out _);
        }

        internal static LuaResult ResumeRef(LuaWorld w, ulong co, object?[]? args)
        {
            Live(co);
            var v = Invoke(w, args, (h, a, n, o, no) => Native.hlua_resume(h, co, a, n, o, MaxOut, no), out var rc);
            return new LuaResult(rc == 0, v);
        }

        // rc is 0 or HLUA_YIELD (only hlua_resume returns it) on success.
        static object?[] Invoke(LuaWorld w, object?[]? args, NativeCall call, out int rcOut)
        {
            int rc0 = 0;
            var h = w.Check();
            args ??= Array.Empty<object?>();
            object?[] outv = null!;
            WithArgs(w, args, ap =>
            {
                var res = new HluaValue[MaxOut];
                int nout;
                fixed (HluaValue* op = res)
                {
                    int rc = call(h, ap, args.Length, op, &nout);
                    rc0 = rc;
                    bool ok = rc == 0 || rc == Native.Yield;
                    // Convert everything now: result strings are only valid until the next native call.
                    LuaException? bad = null;
                    if (ok) try { outv = FromLuaAll(w, op, nout); } catch (LuaException e) { bad = e; }
                    w.RethrowPending();
                    if (!ok) throw w.Error();
                    if (bad != null) throw bad;
                }
            });
            rcOut = rc0;
            return outv;
        }

        internal static object? TableGet(LuaWorld w, ulong t, object key)
        {
            var h = w.Check();
            Live(t);
            object? r = null;
            WithArgs(w, new[] { key }, kp =>
            {
                HluaValue o;
                int rc = Native.hlua_table_get(h, t, kp, &o);
                w.RethrowPending();
                if (rc != 0) throw w.Error();
                var b = new Budget(); // one value per call; the caps still bound it
                r = FromLua(w, o, b);
            });
            return r;
        }

        internal static void TableSet(LuaWorld w, ulong t, object key, object? val)
        {
            var h = w.Check();
            Live(t);
            WithArgs(w, new[] { key, val }, p => { int rc = Native.hlua_table_set(h, t, p, p + 1); w.RethrowPending(); if (rc != 0) throw w.Error(); });
        }

        internal static long TableLen(LuaWorld w, ulong t)
        {
            var h = w.Check();
            ulong n;
            if (Native.hlua_table_len(h, Live(t), &n) != 0) throw w.Error();
            return checked((long)n);
        }

        // null key = start; returns null at the end.
        internal static KeyValuePair<object, object?>? TableNext(LuaWorld w, ulong t, object? key, Budget b)
        {
            var h = w.Check();
            Live(t);
            KeyValuePair<object, object?>? r = null;
            WithArgs(w, new[] { key }, kp =>
            {
                HluaValue val;
                int rc = Native.hlua_table_next(h, t, kp, &val);
                w.RethrowPending();
                if (rc < 0) throw w.Error();
                if (rc > 0)
                {
                    var kv = stackalloc HluaValue[2];
                    kv[0] = *kp; kv[1] = val;
                    var p = FromLuaAll(w, kv, 2, b); // a refused key throws: a null cursor would restart the iteration
                    r = new KeyValuePair<object, object?>(p[0]!, p[1]);
                }
            });
            return r;
        }

        // A second ref to the same table/function, via a temp table (the C ABI has no ref dup).
        internal static object Dup(LuaWorld w, object v)
        {
            var tmp = Native.hlua_table_new(w.Check());
            if (tmp == 0) throw w.Error();
            try { TableSet(w, tmp, 1L, v); return TableGet(w, tmp, 1L)!; }
            finally { Native.hlua_release(w.Handle, tmp); }
        }

        // Marshals args (strings into one pinned buffer, collections into temp tables), runs body, then releases the temp tables.
        static void WithArgs(LuaWorld w, object?[] args, Body body)
        {
            var temps = new List<ulong>();
            try { Marshal(w, args, temps, 0, body); }
            finally { foreach (var r in temps) Native.hlua_release(w.Handle, r); }
            GC.KeepAlive(args); // LuaTable/LuaFunction args must not be finalized while their refs are in use
        }

        // A ref is a registry index of the world that made it; in another world it names an unrelated value.
        internal static ulong Own(LuaWorld w, LuaWorld owner, ulong rf) =>
            ReferenceEquals(owner, w) ? rf : throw new LuaException("hlua: value belongs to another world");

        static void Marshal(LuaWorld w, object?[] args, List<ulong> temps, int depth, Body body)
        {
            var vals = new HluaValue[args.Length];
            var enc = new byte[args.Length][];
            int total = 0;
            for (int i = 0; i < args.Length; i++)
            {
                switch (args[i])
                {
                    case null: break;
                    case bool b: vals[i].Type = 1; vals[i].Boolean = b ? 1 : 0; break;
                    case sbyte or byte or short or ushort or int or uint or long:
                        vals[i].Type = 2; vals[i].Integer = System.Convert.ToInt64(args[i], CultureInfo.InvariantCulture); break;
                    case ulong u: vals[i].Type = 2; vals[i].Integer = checked((long)u); break;
                    case float or double: vals[i].Type = 3; vals[i].Number = System.Convert.ToDouble(args[i], CultureInfo.InvariantCulture); break;
                    case string s: vals[i].Type = 4; enc[i] = Encoding.UTF8.GetBytes(s); total = checked(total + enc[i].Length); break;
                    case byte[] raw: vals[i].Type = 4; enc[i] = raw; total = checked(total + raw.Length); break;
                    case LuaTable t: vals[i].Type = 5; vals[i].Ref = Live(Own(w, t.World, t.Ref)); break;
                    case LuaFunction f: vals[i].Type = 6; vals[i].Ref = Live(Own(w, f.World, f.Ref)); break;
                    case LuaCoroutine c: vals[i].Type = 7; vals[i].Ref = Live(Own(w, c.World, c.Ref)); break;
                    case IEnumerable e: vals[i].Type = 5; vals[i].Ref = NewTable(w, e, temps, depth + 1); break;
                    default: throw new ArgumentException("hlua: cannot pass " + args[i]!.GetType() + " to Lua");
                }
            }
            var buf = new byte[checked(total + 1)]; // pinned for the whole native call; +1 so it is never empty
            fixed (byte* bp = buf)
            fixed (HluaValue* ap = vals)
            {
                int off = 0;
                for (int i = 0; i < args.Length; i++)
                {
                    if (enc[i] == null) continue;
                    enc[i].CopyTo(new Span<byte>(bp + off, enc[i].Length));
                    vals[i].Str = bp + off; vals[i].Len = (UIntPtr)enc[i].Length;
                    off += enc[i].Length;
                }
                body(ap);
            }
        }

        // Callback results: hlua reads them after the callback returns, so strings go to unmanaged memory
        // (freed at the next callback) and temp tables to the release queue (drained at the next entry).
        internal static int Results(LuaWorld w, object?[] res, HluaValue* outp, int maxout)
        {
            int n = Math.Min(res.Length, maxout);
            var temps = new List<ulong>();
            try
            {
                Marshal(w, res, temps, 0, ap =>
                {
                    for (int i = 0; i < n; i++)
                    {
                        var v = ap[i];
                        if (v.Type == 4)
                        {
                            long len = (long)(ulong)v.Len;
                            var p = System.Runtime.InteropServices.Marshal.AllocHGlobal((IntPtr)Math.Max(1, len));
                            w.ResultStrings.Add(p);
                            Buffer.MemoryCopy(v.Str, (void*)p, len, len);
                            v.Str = (byte*)p;
                        }
                        outp[i] = v;
                    }
                });
            }
            finally { foreach (var r in temps) w.Dead.Enqueue(r); }
            return n;
        }

        // IDictionary / IEnumerable<KeyValuePair<K,V>> -> table of entries; other IEnumerable -> sequence 1..n.
        static ulong NewTable(LuaWorld w, IEnumerable e, List<ulong> temps, int depth)
        {
            if (depth > MaxDepth) throw new ArgumentException("hlua: collection nested deeper than " + MaxDepth);
            var h = w.Handle;
            var t = Native.hlua_table_new(h);
            if (t == 0) throw w.Error();
            temps.Add(t);
            Body set = p => { if (Native.hlua_table_set(h, t, p, p + 1) != 0) throw w.Error(); };
            if (e is IDictionary d)
                foreach (DictionaryEntry kv in d) Marshal(w, new[] { kv.Key, kv.Value }, temps, depth, set);
            else if (KvType(e.GetType()) is Type kt) // IReadOnlyDictionary<K,V> or any IEnumerable<KeyValuePair<K,V>>
            {
                var kp = kt.GetProperty("Key")!; var vp = kt.GetProperty("Value")!;
                foreach (var x in e) Marshal(w, new[] { kp.GetValue(x), vp.GetValue(x) }, temps, depth, set);
            }
            else
            {
                long i = 0;
                foreach (var x in e) Marshal(w, new[] { ++i, x }, temps, depth, set);
            }
            return t;
        }

        static Type? KvType(Type t)
        {
            foreach (var i in t.GetInterfaces())
                if (i.IsGenericType && i.GetGenericTypeDefinition() == typeof(IEnumerable<>))
                {
                    var a = i.GetGenericArguments()[0];
                    if (a.IsGenericType && a.GetGenericTypeDefinition() == typeof(KeyValuePair<,>)) return a;
                }
            return null;
        }

        // First result converted; every other ref-owning result is released, also when Convert throws.
        internal static T First<T>(object?[] r)
        {
            object? keep = null;
            try
            {
                if (r.Length == 0) return default!;
                var v = Convert<T>(r[0]);
                keep = v;
                return v;
            }
            finally { foreach (var x in r) if (x is IDisposable d && !ReferenceEquals(x, keep)) d.Dispose(); }
        }

        internal static ulong Live(ulong rf) => rf != 0 ? rf : throw new ObjectDisposedException("LuaTable/LuaFunction/LuaCoroutine");

        internal static object? FromLua(LuaWorld w, HluaValue v, Budget? b = null)
        {
            if (v.Type != 4) b?.Add(0); // strings charge their length below
            switch (v.Type)
            {
                case 1: return v.Boolean != 0;
                case 2: return v.Integer;
                case 3: return v.Number;
                case 4:
                    b?.Add((long)(ulong)v.Len); // before the copy: aliased strings are free for the script
                    var bytes = v.Len == UIntPtr.Zero ? Array.Empty<byte>() : new ReadOnlySpan<byte>(v.Str, (int)v.Len).ToArray();
                    try { return Strict.GetString(bytes); } catch (DecoderFallbackException) { return bytes; }
                case 5: return new LuaTable(w, v.Ref);
                case 6: return new LuaFunction(w, v.Ref);
                case 0: return null;
                case 7: return new LuaCoroutine(w, v.Ref);
                default: throw new LuaException("hlua: unsupported value type " + v.Type);
            }
        }

        // Converts all n values even if one fails, so every received ref gets an owner or is released.
        internal static object?[] FromLuaAll(LuaWorld w, HluaValue* v, int n, Budget? b = null)
        {
            var r = new object?[n];
            Exception? err = null;
            for (int i = 0; i < n; i++)
                try { r[i] = FromLua(w, v[i], b); } catch (Exception e) when (e is LuaException || e is InvalidCastException) { err ??= e; }
            if (err == null) return r;
            foreach (var x in r) (x as IDisposable)?.Dispose();
            throw err;
        }

        static string LuaType(object? v) => v switch
        {
            null => "nil", bool => "boolean", long => "integer", double => "number",
            string or byte[] => "string", LuaTable => "table", LuaCoroutine => "thread", _ => "function",
        };

        // Caps all conversions of one outermost host entry (and every callback it triggers): a script can alias
        // one string/subtable many times for almost nothing, and call a callback again for a few steps.
        internal sealed class Budget
        {
            const long MaxElems = 1_000_000, MaxBytes = 64L << 20;
            long _elems, _bytes;
            internal int Active; // conversions running; the host-side ones enter the world per element
            internal void Reset() { if (Active == 0) _elems = _bytes = 0; }
            internal void Charge(object? v) => Add(v is string s ? Encoding.UTF8.GetByteCount(s) : v is byte[] raw ? raw.Length : 0);
            internal void Add(long bytes) // one element of this many bytes
            {
                _elems++; _bytes += bytes;
                if (_elems > MaxElems || _bytes > MaxBytes) throw new InvalidCastException("hlua: value too large to convert");
            }
        }

        internal static object? Convert(object? v, Type type, Budget? b = null)
        {
            b ??= (v as LuaTable)?.World.BudgetFor(0) ?? new Budget(); // a lone top-level string is one copy
            b.Active++;
            try { return Convert(v, type, 0, b); }
            finally { b.Active--; }
        }

        static object? Convert(object? v, Type type, int depth, Budget b)
        {
            b.Charge(v);
            var t = Nullable.GetUnderlyingType(type) ?? type;
            if (v == null)
            {
                if (type.IsValueType && t == type) throw Bad(v, type);
                return null;
            }
            if (t.IsInstanceOfType(v)) return v;
            switch (Type.GetTypeCode(t))
            {
                case TypeCode.SByte: case TypeCode.Byte: case TypeCode.Int16: case TypeCode.UInt16:
                case TypeCode.Int32: case TypeCode.UInt32: case TypeCode.Int64: case TypeCode.UInt64:
                    if (v is long || (v is double d && d == Math.Floor(d))) return System.Convert.ChangeType(v, t, CultureInfo.InvariantCulture);
                    break;
                case TypeCode.Single: case TypeCode.Double:
                    if (v is long || v is double) return System.Convert.ChangeType(v, t, CultureInfo.InvariantCulture);
                    break;
                case TypeCode.Object:
                    if (t == typeof(byte[]) && v is string s) return Encoding.UTF8.GetBytes(s);
                    if (v is LuaTable tbl) return FromTable(tbl, t, depth + 1, b) ?? throw Bad(v, type);
                    break;
            }
            throw Bad(v, type);
        }

        // T[], List<T>/IList<T>/IReadOnlyList<T>/IEnumerable<T> read 1..Length; Dictionary/IDictionary/IReadOnlyDictionary<K,V> via pairs. null: not a collection target.
        static object? FromTable(LuaTable tbl, Type t, int depth, Budget b)
        {
            if (depth > MaxDepth) throw new InvalidCastException("hlua: table nested deeper than " + MaxDepth);
            if (t.IsArray && t.GetArrayRank() == 1)
            {
                var list = Seq(tbl, t.GetElementType()!, depth, b);
                var arr = Array.CreateInstance(t.GetElementType()!, list.Count);
                list.CopyTo(arr, 0);
                return arr;
            }
            if (!t.IsGenericType) return null;
            var g = t.GetGenericTypeDefinition();
            var a = t.GetGenericArguments();
            if (g == typeof(List<>) || g == typeof(IList<>) || g == typeof(IReadOnlyList<>) || g == typeof(IEnumerable<>))
                return Seq(tbl, a[0], depth, b);
            if (g == typeof(Dictionary<,>) || g == typeof(IDictionary<,>) || g == typeof(IReadOnlyDictionary<,>))
            {
                var dict = (IDictionary)Activator.CreateInstance(typeof(Dictionary<,>).MakeGenericType(a))!;
                foreach (var kv in tbl) dict[Take(kv.Key, a[0], depth, b)!] = Take(kv.Value, a[1], depth, b);
                return dict;
            }
            return null;
        }

        static IList Seq(LuaTable tbl, Type et, int depth, Budget b)
        {
            var list = (IList)Activator.CreateInstance(typeof(List<>).MakeGenericType(et))!;
            for (long i = 1, n = tbl.Length; i <= n; i++)
            {
                var x = tbl[i];
                // A script can forge a raw length near 2^63 with ~70 keys; refusing holes bounds the loop by real entries.
                if (x == null) throw new InvalidCastException("hlua: sequence has a hole at index " + i);
                list.Add(Take(x, et, depth, b));
            }
            return list;
        }

        // Converts a received value and disposes it unless it is the result itself.
        static object? Take(object? x, Type t, int depth, Budget b)
        {
            object? keep = null;
            try { return keep = Convert(x, t, depth, b); }
            finally { if (x is IDisposable d && !ReferenceEquals(x, keep)) d.Dispose(); }
        }

        static InvalidCastException Bad(object? v, Type t) => new InvalidCastException("hlua: expected " + t.Name + ", got " + LuaType(v));

        internal static T Convert<T>(object? v) => (T)Convert(v, typeof(T))!;
    }
}
