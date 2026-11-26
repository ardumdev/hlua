using System;

namespace Hlua
{
    public sealed class LuaScript
    {
        readonly uint _id;
        public string Name { get; }
        public LuaWorld World { get; }

        internal LuaScript(LuaWorld world, uint id, string name) { World = world; _id = id; Name = name; }

        public object?[] Call(string export, params object?[] args) => Values.Call(World, _id, export, args);

        public T Call<T>(string export, params object?[] args) => Values.First<T>(Call(export, args));

        /// <summary>Makes fn a global of this script only. A first parameter of type LuaScript receives the calling script.</summary>
        public void Register(string name, Delegate fn) => World.Register(_id, name, fn);

        /// <summary>Removes a callback registered on this script. Throws LuaException for an unknown name.</summary>
        public void Unregister(string name) => World.Unregister(_id, name);

        public unsafe LuaUsage Usage
        {
            get
            {
                var h = World.Check();
                ulong m, s;
                if (Native.hlua_usage(h, _id, &m, &s) != 0) throw World.Error();
                return new LuaUsage(m, s);
            }
        }

        /// <summary>Runs a full garbage collection in this script. Throws LuaException if it is unloaded or running (a callback cannot collect its caller).</summary>
        public void CollectGarbage()
        {
            var h = World.Check();
            int rc = Native.hlua_collect(h, _id); // __gc finalizers may call callbacks
            World.RethrowPending();
            if (rc != 0) throw World.Error();
        }

        /// <summary>Libs are ignored by hlua after load.</summary>
        public unsafe void SetLimits(LuaPolicy policy)
        {
            var h = World.Check();
            var p = policy.ToNative();
            if (Native.hlua_policy(h, _id, &p) != 0) throw World.Error();
        }

        public unsafe void Remove(string path)
        {
            var h = World.Check();
            fixed (byte* pp = Native.Utf8Z(path, nameof(path)))
                if (Native.hlua_remove(h, _id, pp) != 0) throw World.Error();
        }

        public void Unload()
        {
            var h = World.Check();
            int rc = Native.hlua_unload(h, _id); // runs __gc finalizers, which may call callbacks
            if (rc == 0) World.Forget(_id);
            World.RethrowPending();
            if (rc != 0) throw World.Error();
        }
    }
}
