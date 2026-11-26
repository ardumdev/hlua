using System;
using System.Collections;
using System.Collections.Generic;

namespace Hlua
{
    /// <summary>A Lua table held by the host. Dispose it; a forgotten one is released on the owner thread after GC.</summary>
    public sealed class LuaTable : IDisposable, IEnumerable<KeyValuePair<object, object?>>
    {
        internal readonly LuaWorld World;
        internal ulong Ref;
        internal LuaTable(LuaWorld world, ulong rf) { World = world; Ref = rf; }

        ~LuaTable() { if (Ref != 0) World.Dead.Enqueue(Ref); } // never native code here: wrong thread

        public void Dispose() { Values.Release(World, ref Ref); GC.SuppressFinalize(this); }

        /// <summary>Raw get/set; a missing key reads null, setting null removes. Received tables/functions are new objects you own.</summary>
        public object? this[object key]
        {
            get { var v = Values.TableGet(World, Ref, key); GC.KeepAlive(this); return v; } // KeepAlive: the finalizer must not release Ref mid-call
            set { Values.TableSet(World, Ref, key, value); GC.KeepAlive(this); }
        }

        public T Get<T>(object key) => Values.First<T>(new[] { this[key] });

        /// <summary>Raw length (like rawlen).</summary>
        public long Length { get { var n = Values.TableLen(World, Ref); GC.KeepAlive(this); return n; } }

        /// <summary>Pairs enumeration. Yielded table/function keys and values are yours to dispose, even mid-loop.</summary>
        public IEnumerator<KeyValuePair<object, object?>> GetEnumerator()
        {
            var b = new Values.Budget(); // caps the whole walk
            object? cursor = null; // the managed key is re-marshalled for the next step, never the old native string
            try
            {
                while (Values.TableNext(World, Ref, cursor, b) is KeyValuePair<object, object?> kv)
                {
                    GC.KeepAlive(this);
                    (cursor as IDisposable)?.Dispose();
                    cursor = kv.Key is LuaTable or LuaFunction or LuaCoroutine ? Values.Dup(World, kv.Key) : kv.Key; // own ref: the caller may dispose kv.Key
                    yield return kv;
                }
            }
            finally { (cursor as IDisposable)?.Dispose(); GC.KeepAlive(this); }
        }

        IEnumerator IEnumerable.GetEnumerator() => GetEnumerator();
    }
}
