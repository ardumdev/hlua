using System;

namespace Hlua
{
    /// <summary>A Lua function held by the host. Dispose it; a forgotten one is released on the owner thread after GC.</summary>
    public sealed class LuaFunction : IDisposable
    {
        internal readonly LuaWorld World;
        internal ulong Ref;
        internal LuaFunction(LuaWorld world, ulong rf) { World = world; Ref = rf; }

        ~LuaFunction() { if (Ref != 0) World.Dead.Enqueue(Ref); } // never native code here: wrong thread

        public void Dispose() { Values.Release(World, ref Ref); GC.SuppressFinalize(this); }

        public object?[] Call(params object?[] args) { var r = Values.CallRef(World, Ref, args); GC.KeepAlive(this); return r; } // KeepAlive: the finalizer must not release Ref mid-call

        public T Call<T>(params object?[] args) => Values.First<T>(Call(args));
    }
}
