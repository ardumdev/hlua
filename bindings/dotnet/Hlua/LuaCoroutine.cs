using System;

namespace Hlua
{
    public enum LuaCoroutineStatus { Suspended, Running, Normal, Dead }

    /// <summary>Outcome of one Resume: Finished = it returned (Values are its results), else it yielded (Values are the yielded values). Dispose received tables/functions/coroutines in Values.</summary>
    public readonly struct LuaResult
    {
        public bool Finished { get; }
        public object?[] Values { get; }
        internal LuaResult(bool finished, object?[] values) { Finished = finished; Values = values; }
    }

    /// <summary>Typed outcome of Resume<T>: Finished tells return from yield; Value is the first result converted like LuaScript.Call<T>.</summary>
    public readonly struct LuaResult<T>
    {
        public bool Finished { get; }
        public T Value { get; }
        internal LuaResult(bool finished, T value) { Finished = finished; Value = value; }
    }

    /// <summary>A Lua coroutine held by the host. Dispose it; a forgotten one is released on the owner thread after GC.</summary>
    public sealed class LuaCoroutine : IDisposable
    {
        internal readonly LuaWorld World;
        internal ulong Ref;
        internal LuaCoroutine(LuaWorld world, ulong rf) { World = world; Ref = rf; }

        ~LuaCoroutine() { if (Ref != 0) World.Dead.Enqueue(Ref); } // never native code here: wrong thread

        public void Dispose() { Values.Release(World, ref Ref); GC.SuppressFinalize(this); }

        /// <summary>Resumes it with args (the first resume's are its arguments, later ones are the results of its yield).</summary>
        public LuaResult Resume(params object?[] args) { var r = Values.ResumeRef(World, Ref, args); GC.KeepAlive(this); return r; } // KeepAlive: the finalizer must not release Ref mid-call

        /// <summary>Resume with the same conversion as Call<T>: first value converted, the rest released.</summary>
        public LuaResult<T> Resume<T>(params object?[] args) { var r = Resume(args); return new LuaResult<T>(r.Finished, Values.First<T>(r.Values)); }

        public LuaCoroutineStatus Status
        {
            get
            {
                int s = Native.hlua_costatus(World.Check(), Values.Live(Ref));
                GC.KeepAlive(this);
                return s < 0 ? throw World.Error() : (LuaCoroutineStatus)s;
            }
        }
    }

    /// <summary>Return it from a registered delegate to yield its values from the calling script coroutine.</summary>
    public sealed class LuaYield
    {
        internal readonly object?[] Values;
        LuaYield(object?[] values) { Values = values; }
        public static LuaYield With(params object?[] values) => new LuaYield(values);
    }
}
