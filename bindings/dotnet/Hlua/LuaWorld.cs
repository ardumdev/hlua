using System;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.Runtime.InteropServices;

namespace Hlua
{
    /// <summary>One Lua world. Single-threaded: use it only from the creating thread. No finalizer: Dispose it or it leaks.</summary>
    public sealed class LuaWorld : IDisposable
    {
        internal IntPtr Handle;
        readonly int _owner = Environment.CurrentManagedThreadId;
        internal readonly ConcurrentQueue<uint> Dead = new ConcurrentQueue<uint>(); // refs of finalized tables/functions
        internal int Depth;            // callbacks running now
        internal Exception? Pending;   // non-LuaException from a callback, rethrown by the outermost call
        internal readonly Values.Budget Budget = new Values.Budget(); // conversion cap for one outermost entry
        internal readonly List<IntPtr> ResultStrings = new List<IntPtr>();
        readonly Dictionary<uint, LuaScript> _scripts = new Dictionary<uint, LuaScript>();
        readonly Dictionary<(uint Script, string Name), GCHandle> _callbacks = new Dictionary<(uint, string), GCHandle>();
        readonly List<GCHandle> _retired = new List<GCHandle>(); // freed at depth 0: a running call may still use them

        public LuaWorld()
        {
            Handle = Native.hlua_world_new();
            if (Handle == IntPtr.Zero) throw new LuaException("hlua_world_new failed");
        }

        internal IntPtr Check()
        {
            if (Handle == IntPtr.Zero) throw new ObjectDisposedException(nameof(LuaWorld));
            if (Environment.CurrentManagedThreadId != _owner) throw new InvalidOperationException("LuaWorld used from another thread");
            while (Dead.TryDequeue(out var r)) Native.hlua_release(Handle, r);
            if (Depth == 0) { foreach (var g in _retired) g.Free(); _retired.Clear(); Pending = null; Budget.Reset(); } // outermost entry: drop a stale failure, new conversion budget
            return Handle;
        }

        internal void RethrowPending()
        {
            if (Depth > 0 || Pending == null) return;
            var e = Pending;
            Pending = null;
            throw new LuaException("callback failed", e);
        }

        internal void FreeResultStrings()
        {
            foreach (var p in ResultStrings) Marshal.FreeHGlobal(p);
            ResultStrings.Clear();
        }

        internal unsafe LuaScript ScriptFor(uint id)
        {
            if (_scripts.TryGetValue(id, out var s)) return s;
            var n = Native.hlua_scriptname(Handle, id); // a script loaded by the resolver
            return _scripts[id] = new LuaScript(this, id, n == null ? "" : Marshal.PtrToStringUTF8((IntPtr)n) ?? "");
        }

        /// <summary>Makes fn a global in every script now and later. A first parameter of type LuaScript receives the calling script.</summary>
        public void Register(string name, Delegate fn) => Register(0, name, fn);

        internal unsafe void Register(uint script, string name, Delegate fn)
        {
            var h = Check();
            if (fn == null) throw new ArgumentNullException(nameof(fn));
            var n = Native.Utf8Z(name, nameof(name));
            var g = GCHandle.Alloc(new Callback(this, fn));
            int rc;
            fixed (byte* np = n) rc = Native.hlua_register(h, script, np, Callback.Entry, GCHandle.ToIntPtr(g));
            if (rc != 0) { g.Free(); throw Error(); } // an old handle stays tracked: hlua may have kept it alive (bad name)
            if (_callbacks.TryGetValue((script, name), out var old)) _retired.Add(old);
            _callbacks[(script, name)] = g;
        }

        /// <summary>Removes a callback registered with Register. Throws LuaException for an unknown name.</summary>
        public void Unregister(string name) => Unregister(0, name);

        internal unsafe void Unregister(uint script, string name)
        {
            var h = Check();
            fixed (byte* np = Native.Utf8Z(name, nameof(name)))
                if (Native.hlua_unregister(h, script, np) != 0) throw Error();
            if (_callbacks.Remove((script, name), out var g)) _retired.Add(g);
        }

        Func<string, (string Code, LuaPolicy Policy)?>? _resolver;
        GCHandle _resolverHandle;

        /// <summary>Called when a script reads scripts.&lt;name&gt; of a script not loaded: return the code to load it, or null.</summary>
        public Func<string, (string Code, LuaPolicy Policy)?>? Resolver
        {
            get { Check(); return _resolver; }
            set
            {
                var h = Check();
                _resolver = value;
                if (value != null && !_resolverHandle.IsAllocated)
                {
                    _resolverHandle = GCHandle.Alloc(this);
                    Native.hlua_world_resolver(h, Callback.ResolverEntry, GCHandle.ToIntPtr(_resolverHandle));
                }
                else if (value == null && _resolverHandle.IsAllocated)
                {
                    Native.hlua_world_resolver(h, null, IntPtr.Zero);
                    _retired.Add(_resolverHandle); // a running resolver may still hold it
                    _resolverHandle = default;
                }
            }
        }

        internal int Resolve(string name)
        {
            var r = _resolver?.Invoke(name);
            if (r == null) return 1;
            Load(name, r.Value.Code, r.Value.Policy);
            return 0;
        }

        internal void Forget(uint script)
        {
            _scripts.Remove(script);
            foreach (var k in new List<(uint Script, string Name)>(_callbacks.Keys))
                if (k.Script == script) { _retired.Add(_callbacks[k]); _callbacks.Remove(k); }
        }

        internal LuaException Error() => new LuaException(Native.LastError(Handle));

        public unsafe LuaScript Load(string name, string code, LuaPolicy policy)
        {
            var h = Check();
            var n = Native.Utf8Z(name, nameof(name));
            var c = System.Text.Encoding.UTF8.GetBytes(code ?? throw new ArgumentNullException(nameof(code)));
            var p = policy.ToNative();
            uint id;
            fixed (byte* np = n) fixed (byte* cp = c) // cp is null for empty code; hlua takes the length
                id = Native.hlua_load(h, np, cp, (UIntPtr)c.Length, &p);
            RethrowPending();
            if (id == 0) throw Error();
            return _scripts[id] = new LuaScript(this, id, name);
        }

        public LuaTable CreateTable()
        {
            var r = Native.hlua_table_new(Check());
            if (r == 0) throw Error();
            return new LuaTable(this, r);
        }

        public void Tick() { Native.hlua_world_tick(Check()); RethrowPending(); } // deferred __gc finalizers may call callbacks

        /// <summary>Frees the world. Throws InvalidOperationException inside a callback.
        /// A callback failure raised while freeing (for example from a __gc finalizer) is dropped, not rethrown.</summary>
        public void Dispose()
        {
            if (Handle == IntPtr.Zero) return;
            Check();
            if (Depth > 0) throw new InvalidOperationException("LuaWorld.Dispose inside a callback");
            Native.hlua_world_free(Handle);
            Handle = IntPtr.Zero;
            foreach (var g in _callbacks.Values) g.Free();
            if (_resolverHandle.IsAllocated) _resolverHandle.Free();
            foreach (var g in _retired) g.Free();
            _callbacks.Clear(); _retired.Clear();
            FreeResultStrings();
            Pending = null; // a failure from a __gc callback during free is dropped (documented)
        }
    }
}
