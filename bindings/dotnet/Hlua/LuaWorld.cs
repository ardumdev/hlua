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
        internal readonly ConcurrentQueue<ulong> Dead = new ConcurrentQueue<ulong>(); // refs of finalized tables/functions
        internal int Depth;            // callbacks running now
        internal Exception? Pending;   // non-LuaException from a callback, rethrown by the outermost call
        readonly Dictionary<uint, Values.Budget> _budgets = new Dictionary<uint, Values.Budget>(); // conversion cap per calling script (0 = host) for one outermost entry
        internal Values.Budget BudgetFor(uint caller) => _budgets.TryGetValue(caller, out var b) ? b : _budgets[caller] = new Values.Budget();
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
            if (Depth == 0) { foreach (var g in _retired) g.Free(); _retired.Clear(); Pending = null; foreach (var b in _budgets.Values) b.Reset(); } // outermost entry: drop a stale failure, new conversion budget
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

        /// <summary>Runs the handlers that scripts (loaded with LuaLibs.Events) subscribed to eventName, as handler(e, "host"). fields (null = none) is updated in place with the values handlers change via event_set, limited to the names in writable. A handler returning false cancels; a handler error only counts in Failed.</summary>
        public unsafe LuaFireResult Fire(string eventName, LuaTable? fields, params string[] writable)
        {
            var h = Check();
            var ev = Native.Utf8Z(eventName, nameof(eventName));
            var rf = fields == null ? 0 : Values.Own(this, fields.World, fields.Ref);
            writable ??= Array.Empty<string>();
            var names = new IntPtr[writable.Length];
            int cancelled = 0, failed = 0, rc;
            try
            {
                for (int i = 0; i < names.Length; i++)
                {
                    var b = Native.Utf8Z(writable[i], "writable name");
                    names[i] = Marshal.AllocHGlobal(b.Length);
                    Marshal.Copy(b, 0, names[i], b.Length);
                }
                fixed (byte* ep = ev)
                fixed (IntPtr* np = names)
                    rc = Native.hlua_fire(h, ep, rf, (byte**)np, names.Length, &cancelled, &failed);
            }
            finally { foreach (var p in names) if (p != IntPtr.Zero) Marshal.FreeHGlobal(p); }
            GC.KeepAlive(fields);
            RethrowPending();
            if (rc != 0) throw Error();
            return new LuaFireResult(cancelled != 0, failed);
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

        /// <summary>The loaded script with this name, or null (also while it is still loading). Never calls the Resolver.</summary>
        public unsafe LuaScript? GetScript(string name)
        {
            var h = Check();
            uint id;
            fixed (byte* np = Native.Utf8Z(name, nameof(name))) id = Native.hlua_script(h, np);
            return id == 0 ? null : ScriptFor(id);
        }

        public LuaTable CreateTable()
        {
            var r = Native.hlua_table_new(Check());
            if (r == 0) throw Error();
            return new LuaTable(this, r);
        }

        /// <summary>Caps the host state's memory in bytes (0 = unlimited). Copies into it fail with "not enough memory".</summary>
        public unsafe void SetHostMemoryLimit(ulong bytes)
        {
            var h = Check();
            var p = new LuaPolicy { Memory = bytes }.ToNative();
            if (Native.hlua_policy(h, 0, &p) != 0) throw Error();
        }

        /// <summary>Bytes the host state currently uses.</summary>
        public unsafe ulong HostMemoryUsed
        {
            get
            {
                var h = Check();
                ulong m, s;
                if (Native.hlua_usage(h, 0, &m, &s) != 0) throw Error();
                return m;
            }
        }

        /// <summary>Host refs (tables, functions) minted in this world and not yet released: a leak counter.
        /// Refs of finalized wrappers are released, and so stop counting, at the world's next call.</summary>
        public ulong LiveRefs => Native.hlua_liverefs(Check());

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
