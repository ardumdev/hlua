using Hlua;

int failed = 0;
void Check(bool ok, string what) { if (!ok) { failed++; Console.Error.WriteLine("FAIL: " + what); } }
T? Throws<T>(Action a) where T : Exception { try { a(); } catch (T e) { return e; } return null; }

var t = new Thread(() =>
{
    var w = new LuaWorld();
    var s = w.Load("main", "function f() return 1 end", LuaPolicy.Safe);
    Check(s.Name == "main", "Name");
    Check(ReferenceEquals(s.World, w), "World");
    var e = Throws<LuaException>(() => w.Load("bad", "x = = 1", LuaPolicy.Safe));
    Check(e != null && e.Message.Contains("bad"), "syntax error names chunk");
    Check(Throws<LuaException>(() => w.Load("main", "", LuaPolicy.Safe)) != null, "duplicate name");
    Check(s.Usage.Memory > 0, "Usage.Memory");
    s.SetLimits(new LuaPolicy { Libs = LuaLibs.Safe, Memory = 1 << 20, StepsPerCall = 100_000 });
    s.Remove("string.rep");
    Check(Throws<ArgumentException>(() => w.Load("a\0b", "", LuaPolicy.Safe)) != null, "NUL in name");
    Check((uint)LuaLibs.Safe == 0x7E5, "Safe bits");
    Check((uint)LuaLibs.NoExport == 0x20000 && (uint)LuaLibs.NoImport == 0x40000, "NoExport/NoImport bits");
    foreach (var (pa, pb, want) in new[] {
        (LuaPolicy.Safe, new LuaPolicy { Libs = LuaLibs.Safe | LuaLibs.NoImport }, false),
        (new LuaPolicy { Libs = LuaLibs.Safe | LuaLibs.NoExport }, LuaPolicy.Safe, false),
        (LuaPolicy.Safe, LuaPolicy.Safe, true) })
    {
        using var fw = new LuaWorld();
        fw.Load("a", "exports.f = function() return 1 end", pa);
        var fb = fw.Load("b", "exports.r = function() return (pcall(function() return scripts.a.f end)) end", pb);
        Check(fb.Call<bool>("r") == want, "NoExport/NoImport behaviour " + want);
    }
    Exception? other = null;
    var t2 = new Thread(() => { try { w.Tick(); } catch (Exception x) { other = x; } });
    t2.Start(); t2.Join();
    Check(other is InvalidOperationException, "other thread");
    w.Tick();
    s.Unload();
    Check(Throws<LuaException>(() => { var _ = s.Usage; }) != null, "Usage after Unload");

    // plan 31: Call / Call<T>
    var c = w.Load("calls", @"
        exports.add = function(a, b) return a + b end
        exports.echo = function(...) return ... end
        exports.none = function() end
        exports.multi = function() return 1, 'a', true end
        exports.raw = function() return '\255' end
        exports.half = function() return 2.5 end
        exports.big = function() return 300 end
        exports.boom = function() error('boom') end
        exports.tbl = function() return {1} end
        exports.pair = function() return 1, {} end
        exports.fn = function() return function() end end
        exports.rep = function() return string.rep('x', 3) end
        exports.spin = function() while true do end end", LuaPolicy.Safe);
    var r = c.Call("add", 2, 3);
    Check(r.Length == 1 && r[0] is long l5 && l5 == 5, "add -> 5L");
    Check(c.Call<int>("add", 2, 3) == 5, "Call<int>");
    Check(c.Call<double>("add", 2, 3) == 5.0, "Call<double>");
    Check((string?)c.Call("echo", "héllo")[0] == "héllo", "utf8 round-trip");
    Check((string?)c.Call("echo", "a\0b")[0] == "a\0b", "NUL string round-trip");
    Check(c.Call("raw")[0] is byte[] rb && rb.Length == 1 && rb[0] == 255, "invalid utf8 -> byte[]");
    Check(Throws<InvalidCastException>(() => c.Call<string>("raw")) != null, "Call<string> of byte[]");
    Check(c.Call("echo", new byte[] { 0, 255 })[0] is byte[] rb2 && rb2.SequenceEqual(new byte[] { 0, 255 }), "byte[] round-trip");
    Check(c.Call("echo", true)[0] is true, "bool");
    var rn = c.Call("echo", new object?[] { null });
    Check(rn.Length == 1 && rn[0] == null, "null <-> nil");
    var rm = c.Call("multi");
    Check(rm.Length == 3 && (long)rm[0]! == 1 && (string)rm[1]! == "a" && (bool)rm[2]!, "several results");
    Check(c.Call("none").Length == 0, "none -> empty");
    Check(c.Call<int>("none") == 0, "none -> default");
    Check(Throws<InvalidCastException>(() => c.Call<int>("half")) != null, "Call<int> of 2.5");
    Check(Throws<OverflowException>(() => c.Call<byte>("big")) != null, "Call<byte> of 300");
    Check(Throws<OverflowException>(() => c.Call("echo", ulong.MaxValue)) != null, "ulong.MaxValue");
    Check(Throws<ArgumentException>(() => c.Call("echo", DateTime.Now)) != null, "DateTime");
    var eb = Throws<LuaException>(() => c.Call("boom"));
    Check(eb != null && eb.Message.Contains("boom"), "error('boom')");
    Check(Throws<LuaException>(() => c.Call("nope")) != null, "unknown export");
    Check(Throws<Exception>(() => c.Call("none", (object?[])null!)) == null, "null args array");
    var tb = c.Call("tbl")[0] as LuaTable;
    Check(tb != null, "table result");
    tb?.Dispose();
    // Call<T> must release results it does not return (refs are reused once freed)
    var t0 = (LuaTable)c.Call("tbl")[0]!; t0.Dispose();
    Check(t0.Ref == 0, "Dispose releases (Ref zeroed)");
    {
        var l0 = w.LiveRefs;
        var ta = w.CreateTable(); var tb2 = w.CreateTable();
        Check(w.LiveRefs == l0 + 2, "LiveRefs: two tables");
        ta.Dispose(); Check(w.LiveRefs == l0 + 1, "LiveRefs: one disposed");
        var tc = c.Call<LuaTable>("tbl"); Check(w.LiveRefs == l0 + 2, "LiveRefs: returned table");
        tc.Dispose(); tb2.Dispose(); Check(w.LiveRefs == l0, "LiveRefs: back to start");
    }
    var live = w.LiveRefs;
    for (int i = 0; i < 50; i++)
    {
        c.Call<int>("pair");        Throws<InvalidCastException>(() => c.Call<int>("tbl"));
    }
    Check(w.LiveRefs == live, "Call<T> does not leak refs");
    var t1 = (LuaTable)c.Call("tbl")[0]!;
    var kept = c.Call<LuaTable>("tbl"); Check(kept.Ref != 0, "returned table not disposed"); kept.Dispose();
    Check(c.Call("echo", t1)[0] is LuaTable, "LuaTable as argument");
    var fn = (LuaFunction)c.Call("fn")[0]!;
    Check(c.Call("echo", fn)[0] is LuaFunction, "LuaFunction as argument");
    fn.Dispose(); t1.Dispose();
    Check(Throws<ObjectDisposedException>(() => c.Call("echo", t1)) != null, "disposed LuaTable as argument");
    Check(Throws<ObjectDisposedException>(() => c.Call("echo", fn)) != null, "disposed LuaFunction as argument");
    Check(c.Call<byte[]>("echo", "hi").SequenceEqual(new byte[] { 104, 105 }), "Call<byte[]> of a string");
    Check(c.Call<string>("rep") == "xxx", "string.rep present");
    c.Remove("string.rep");
    Check(Throws<LuaException>(() => c.Call("rep")) != null, "removed string.rep fails");
    c.SetLimits(new LuaPolicy { Libs = LuaLibs.Safe, StepsPerCall = 1000 });
    Check(Throws<LuaException>(() => c.Call("spin")) != null, "step limit");

    // plan 32: LuaTable, LuaFunction, collections
    var tt = w.Load("tables", @"
        exports.echo = function(...) return ... end
        exports.add = function(a, b) return a + b end
        exports.seq = function() return {1, 2, 3} end
        exports.ab = function() return {a = 1, b = 2} end
        exports.strs = function() return {'x', 'y'} end
        exports.nested = function() return {{1, 2}, {3}} end
        exports.tkey = function() return {[{}] = 1} end
        exports.tkeys = function() return {[{}] = 1, [{}] = 2, [function() end] = 3} end
        exports.mixed = function() return {1, 'x'} end
        exports.adder = function() return function(a, b) return a + b end end
        exports.sum = function(t) local s = 0 for _, v in ipairs(t) do s = s + v end return s end
        exports.cat = function(t) return table.concat(t, ',') end
        exports.get = function(t, k) return t[k] end
        exports.holes = function() local t = {} for i = 1, 10 do t[i] = 'x' end t[5] = nil return t end", LuaPolicy.Safe);
    using (var nt = w.CreateTable())
    {
        nt["x"] = 1;
        Check(nt.Get<long>("x") == 1 && nt["x"] is long lx && lx == 1, "table set/get");
        Check(nt["missing"] == null, "missing key -> null");
        nt["x"] = null;
        Check(nt["x"] == null, "set null removes");
        nt["k"] = new[] { 4, 5 };
        Check(nt.Get<int[]>("k").SequenceEqual(new[] { 4, 5 }), "Get<int[]>");
        Check(tt.Call<int[]>("get", nt, "k").SequenceEqual(new[] { 4, 5 }), "created table passed to Lua");
    }
    using (var sq = tt.Call<LuaTable>("seq")) Check(sq.Length == 3, "Length of {1,2,3}");
    using (var ab = tt.Call<LuaTable>("ab"))
    {
        var seen = new Dictionary<string, long>();
        foreach (var kv in ab) { seen[(string)kv.Key] = (long)kv.Value!; tt.Call("echo", "zzz", 1); }
        Check(seen.Count == 2 && seen["a"] == 1 && seen["b"] == 2, "foreach over {a=1,b=2} with a call in the body");
    }
    using (var tk = tt.Call<LuaTable>("tkey"))
    {
        var kvs = tk.ToList();
        Check(kvs.Count == 1 && kvs[0].Key is LuaTable && (long)kvs[0].Value! == 1, "table key iterates");
        foreach (var kv in kvs) ((IDisposable)kv.Key).Dispose();
    }
    using (var tk = tt.Call<LuaTable>("tkeys"))
    {
        long sum = 0;
        foreach (var kv in tk) { sum += (long)kv.Value!; ((IDisposable)kv.Key).Dispose(); }
        Check(sum == 6, "disposing each table/function key inside foreach");
    }
    using (var adder = tt.Call<LuaFunction>("adder"))
    {
        Check(adder.Call<int>(1, 2) == 3, "LuaFunction.Call<int>");
        Check(adder.Call(2, 2)[0] is long l4 && l4 == 4, "LuaFunction.Call");
    }
    Check(tt.Call<int>("sum", new[] { 1, 2, 3 }) == 6, "int[] arg");
    Check(tt.Call<string>("cat", new List<string> { "a", "b" }) == "a,b", "List<string> arg");
    Check(tt.Call<int>("get", new Dictionary<string, int> { ["k"] = 7 }, "k") == 7, "Dictionary<string,int> arg");
    Check(tt.Call<int>("get", new Dictionary<string, int> { ["k"] = 8 }.Where(_ => true), "k") == 8, "IEnumerable<KeyValuePair> arg");
    using (var ht = tt.Call<LuaTable>("holes")) Check(ht.Length == 10, "hole at 5 lies inside Length");
    Check(Throws<InvalidCastException>(() => tt.Call<List<string>>("holes"))?.Message.Contains("hole at index 5") == true, "sequence with a hole -> InvalidCastException");
    Check(tt.Call<int[]>("seq").SequenceEqual(new[] { 1, 2, 3 }), "Call<int[]>");
    Check(tt.Call<List<string>>("strs").SequenceEqual(new[] { "x", "y" }), "Call<List<string>>");
    var dct = tt.Call<Dictionary<string, int>>("ab");
    Check(dct.Count == 2 && dct["a"] == 1 && dct["b"] == 2, "Call<Dictionary<string,int>>");
    var nst = tt.Call<List<int[]>>("nested");
    Check(nst.Count == 2 && nst[0].SequenceEqual(new[] { 1, 2 }) && nst[1].SequenceEqual(new[] { 3 }), "Call<List<int[]>>");
    Check(tt.Call<List<int[]>>("echo", new List<int[]> { new[] { 9 } })[0][0] == 9, "nested collection round-trip");
    Check(Throws<InvalidCastException>(() => tt.Call<int[]>("mixed")) != null, "wrong element type");
    var deep = new List<object>(); deep.Add(deep);
    Check(Throws<ArgumentException>(() => tt.Call("echo", deep)) != null, "self-referencing list -> depth limit");
    Leak(w);
    GC.Collect(); GC.WaitForPendingFinalizers();
    Check(w.Dead.Count > 0, "finalized refs queued");
    w.Tick();
    Check(w.Dead.Count == 0, "Tick drains queued refs");
    Check(tt.Call<int>("add", 1, 1) == 2, "world fine after GC release");
    var dt = w.CreateTable(); dt.Dispose(); dt.Dispose();
    Check(Throws<ObjectDisposedException>(() => dt["x"] = 1) != null, "LuaTable after Dispose");
    Check(Throws<ObjectDisposedException>(() => { var _ = dt.Length; }) != null, "Length after Dispose");
    var df = tt.Call<LuaFunction>("adder"); df.Dispose();
    Check(Throws<ObjectDisposedException>(() => df.Call(1, 2)) != null, "LuaFunction after Dispose");

    // plan 33: callbacks
    var logged = new List<string>();
    w.Register("add", (Func<int, int, int>)((a, b) => a + b));
    w.Register("log", (Action<string>)logged.Add);
    w.Register("fmt", (Func<double, string>)(d => d.ToString("0.0", System.Globalization.CultureInfo.InvariantCulture)));
    w.Register("whoami", (Func<LuaScript, string>)(caller => caller.Name));
    w.Register("counts", (Func<LuaScript, int[]>)(caller => new[] { ReferenceEquals(caller.World, w) ? 1 : 0, 2 }));
    w.Register("pair", (Func<(int, string)>)(() => (7, "seven")));
    w.Register("nums", (Func<int[]>)(() => new[] { 1, 2, 3 }));
    w.Register("nope", (Action)(() => throw new LuaException("nope")));
    w.Register("secret", (Action)(() => throw new IOException("secret-path")));
    var cb = w.Load("cb", @"
        exports.add = function() return add(2, 3) end
        exports.log = function(s) log(s) end
        exports.fmt = function() return fmt(2) end
        exports.who = function() return whoami() end
        exports.counts = function() local t = counts() return t[1] + t[2] end
        exports.pair = function() return pair() end
        exports.sum = function() local s = 0 for _, v in ipairs(nums()) do s = s + v end return s end
        exports.nope = function() local ok, e = pcall(nope) return tostring(e) end
        exports.secret = function() secret() end
        exports.psecret = function() local ok, e = pcall(secret) log(tostring(e)) end
        exports.badarg = function() local ok, e = pcall(add, 'x', 1) return tostring(e) end
        exports.other = function() return other() end
        exports.mine = function() return mine() end
        exports.keep = function() saved = rr end
        exports.old = function() local ok, e = pcall(saved) return tostring(e) end
        exports.rr = function() return rr() end
        exports.dispose = function() dispose() end", LuaPolicy.Safe);
    Check(cb.Call<int>("add") == 5, "cb Func<int,int,int>");
    cb.Call("log", "hi"); Check(logged.SequenceEqual(new[] { "hi" }), "cb Action<string>");
    Check(cb.Call<string>("fmt") == "2.0", "cb Func<double,string>");
    Check(cb.Call<string>("who") == "cb", "cb caller (world-wide)");
    Check(cb.Call<int>("counts") == 3, "cb Func<LuaScript,int[]> with caller.World");
    var pr = cb.Call("pair"); Check(pr.Length == 2 && (long)pr[0]! == 7 && (string)pr[1]! == "seven", "cb tuple -> 2 results");
    Check(cb.Call<int>("sum") == 6, "cb int[] -> table"); w.Tick();
    Check(cb.Call<int>("sum") == 6, "cb int[] after Tick");
    Check(cb.Call<string>("nope").Contains("nope"), "cb LuaException message reaches pcall");
    var se = Throws<LuaException>(() => cb.Call("secret"));
    Check(se?.InnerException is IOException && !se.Message.Contains("secret"), "cb other exception -> host LuaException(inner)");
    var pe = Throws<LuaException>(() => cb.Call("psecret"));
    Check(pe?.InnerException is IOException, "cb other exception rethrown even after pcall");
    Check(logged.Last().Contains("callback failed") && !logged.Last().Contains("secret"), "script sees only 'callback failed'");
    Check(cb.Call<string>("badarg").Contains("expected"), "cb wrong arg type -> 'expected'");
    var cb2 = w.Load("cb2", @"
        exports.seven = function() return 7 end
        exports.who = function() return whoami() end
        exports.hasmine = function() return mine ~= nil end
        exports.mine2 = function() return mine2() end", LuaPolicy.Safe);
    w.Register("other", (Func<int>)(() => cb2.Call<int>("seven")));
    Check(cb.Call<int>("other") == 7, "callback calls another script");
    Check(cb2.Call<string>("who") == "cb2", "world-wide register reaches later loads");
    cb.Register("mine", (Func<LuaScript, string>)(caller => "mine:" + caller.Name));
    Check(cb.Call<string>("mine") == "mine:cb", "per-script register with caller");
    Check(!cb2.Call<bool>("hasmine"), "per-script register only in that script");
    int oldHits = 0;
    w.Register("rr", (Func<int>)(() => { oldHits++; return 1; }));
    cb.Call("keep");
    w.Register("rr", (Func<int>)(() => 2));
    Check(cb.Call<int>("rr") == 2, "re-register replaces");
    Check(cb.Call<string>("old").Contains("was unregistered") && oldHits == 0, "old copy errors, old delegate not invoked");
    cb2.Register("mine2", (Func<int>)(() => 1));
    Check(cb2.Call<int>("mine2") == 1, "per-script mine2");
    cb2.Unload();
    var cb3 = w.Load("cb2", "exports.mine2 = function() return mine2() end exports.who = function() return whoami() end", LuaPolicy.Safe);
    cb3.Register("mine2", (Func<int>)(() => 2));
    Check(cb3.Call<int>("mine2") == 2 && cb3.Call<string>("who") == "cb2", "Unload, reload, re-register");
    // plan 33 fix round 1: conversion cap, delegate Invoke signature, stale pending exception
    w.Register("lines", (Func<string[], int>)(a => a.Length));
    w.Register("grid", (Func<int[][], int>)(g => g.Length));
    w.Register("shout", (Func<string, string>)"hi ".Shout); // extension method bound to an instance
    var big = w.Load("big", @"
        exports.lines = function() local s = string.rep('x', 1 << 20) local t = {} for i = 1, 100 do t[i] = s end local ok, e = pcall(lines, t) return tostring(e) end
        exports.grid = function() local r = {} for i = 1, 2000 do r[i] = i end local g = {} for i = 1, 600 do g[i] = r end local ok, e = pcall(grid, g) return tostring(e) end
        exports.shout = function() return shout('there') end", LuaPolicy.Safe);
    var sw = System.Diagnostics.Stopwatch.StartNew();
    Check(big.Call<string>("lines").Contains("value too large to convert"), "aliased string table hits the byte cap");
    Check(big.Call<string>("grid").Contains("value too large to convert"), "aliased subtable hits the element cap");
    Check(sw.ElapsedMilliseconds < 10_000, "cap errors come quickly");
    Check(big.Call<string>("shout") == "hi there", "extension-method delegate bound to an instance");
    var gcs = w.Load("gcs", "keep = setmetatable({}, {__gc = function() secret() end})", LuaPolicy.Trusted);
    Check(Throws<LuaException>(() => gcs.Unload())?.InnerException is IOException, "callback failure during Unload is rethrown by Unload");
    Check(cb.Call<int>("add") == 5, "no stale callback failure on the next Call");
    // plan 33 fix round 2: conversion budget per host entry, retired handles at depth > 0
    w.Register("grid2", (Func<int[][], int>)(g => g.Length));
    var loop = w.Load("loop", @"
        local r = {} for i = 1, 1000 do r[i] = i end
        local g = {} for i = 1, 100 do g[i] = r end
        exports.loop = function(n) local ok, e for i = 1, n do ok, e = pcall(grid2, g) if not ok then return i - 1, tostring(e) end end return n, '' end", LuaPolicy.Safe);
    sw.Restart();
    var lr = loop.Call("loop", 20);
    Check((long)lr[0]! == 9 && ((string)lr[1]!).Contains("value too large to convert"), "repeated callback conversions share one budget per host entry");
    Check(sw.ElapsedMilliseconds < 10_000, "budget error comes quickly");
    lr = loop.Call("loop", 5);
    Check((long)lr[0]! == 5, "under-cap repeated calls work; budget resets at the next host entry");
    // plan 114: enumeration/indexing are budgeted; the callback budget is per calling script
    {
        var ew = w.Load("enumbig", @"
            local s = string.rep('x', 1 << 20) local t = {} for i = 1, 2000000 do t[i] = s end
            exports.big = function() return t end
            exports.huge = function() return {k = string.rep('x', 65 << 20), small = 7} end", LuaPolicy.Trusted);
        sw.Restart();
        using (var bt = ew.Call<LuaTable>("big"))
        {
            int n = 0;
            var ex = Throws<InvalidCastException>(() => { foreach (var kv in bt) if (++n > 2000) break; }); // unbudgeted: n reaches 2000 instead
            Check(ex != null && ex.Message.Contains("value too large to convert"), "enumerating aliased strings hits the budget");
        }
        Check(sw.ElapsedMilliseconds < 10_000, "enumeration budget error comes quickly");
        // non-string elements are charged too (fix round 1): 600k int pairs = 1.2M elements > cap
        var iw = w.Load("enumints", "local t = {} for i = 1, 600000 do t[i] = i end exports.ints = function() return t end", LuaPolicy.Trusted);
        using (var it = iw.Call<LuaTable>("ints"))
        {
            int n = 0;
            var ex = Throws<InvalidCastException>(() => { foreach (var kv in it) n++; });
            Check(ex != null && n < 600000, "enumerating integers hits the element cap");
        }
        using (var ht = ew.Call<LuaTable>("huge"))
        {
            Check(ht.Get<long>("small") == 7, "indexer reads a normal value");
            Check(Throws<InvalidCastException>(() => { var _ = ht["k"]; }) != null, "indexer refuses a value over the byte cap");
        }
        w.Register("grid3", (Func<int[][], int>)(g => g.Length));
        w.Register("inc3", (Func<int, int>)(x => x + 1));
        w.Load("pcb", "exports.f = function() return inc3(1) end", LuaPolicy.Safe);
        var hostile = w.Load("hostile", @"
            local r = {} for i = 1, 1000 do r[i] = i end
            local g = {} for i = 1, 100 do g[i] = r end
            exports.run = function()
                for i = 1, 20 do if not pcall(grid3, g) then break end end
                local ok, v = pcall(scripts.pcb.f) return ok and v or tostring(v)
            end", LuaPolicy.Safe);
        Check(hostile.Call("run")[0] is long two && two == 2, "one script exhausting its callback budget leaves another script's callbacks working");
    }
    w.Register("rr2", (Func<int>)(() => { w.Register("rr2", (Func<int>)(() => 2)); GC.Collect(); GC.WaitForPendingFinalizers(); return 1; }));
    var rrs = w.Load("rrs", "exports.f = function() return rr2() end", LuaPolicy.Safe);
    Check(rrs.Call<int>("f") == 1, "re-register own name inside callback returns normally");
    Check(rrs.Call<int>("f") == 2, "host then calls the new version");
    var victim = w.Load("victim", "exports.f = function() return vk() end", LuaPolicy.Safe);
    victim.Register("vk", (Func<int>)(() => 3));
    Check(victim.Call<int>("f") == 3, "victim callback");
    w.Register("killer", (Func<LuaScript, string>)(caller =>
    {
        var own = Throws<LuaException>(() => caller.Unload())?.Message ?? "unloaded";
        victim.Unload(); // retires victim's "vk" handle while this callback runs
        GC.Collect(); GC.WaitForPendingFinalizers();
        return own;
    }));
    var ks = w.Load("ks", "exports.f = function() return killer() end", LuaPolicy.Safe);
    Check(ks.Call<string>("f").Contains("running"), "callback cannot unload its calling script");
    var victim2 = w.Load("victim", "exports.f = function() return vk() end", LuaPolicy.Safe);
    victim2.Register("vk", (Func<int>)(() => 4));
    Check(victim2.Call<int>("f") == 4, "script unloaded inside a callback reloads and re-registers");
    Exception? de = null;
    w.Register("dispose", (Action)(() => { try { w.Dispose(); } catch (Exception x) { de = x; } }));
    cb.Call("dispose");
    Check(de is InvalidOperationException, "Dispose inside a callback -> InvalidOperationException");
    Check(cb.Call<int>("add") == 5, "world alive after refused Dispose");
    // plan 34: Unregister, Resolver
    w.Register("ua", (Func<int>)(() => 1));
    var us = w.Load("us", @"
        exports.ua = function() return ua() end
        exports.hasua = function() return ua ~= nil end
        exports.pu = function() return pu() end
        exports.selfu = function() return selfu() end
        exports.sv = function() saved2 = sv end
        exports.oldsv = function() local ok, e = pcall(saved2) return tostring(e) end
        exports.lib = function() return scripts.lib.f() end
        exports.nolib = function() local ok, e = pcall(function() return scripts.nolib.f() end) return tostring(e) end
        exports.boomlib = function() return scripts.boomlib.f() end
        exports.rl = function() return scripts.rl.who() end
        exports.fresh = function() local ok, e = pcall(function() return scripts.fresh.f() end) return tostring(e) end", LuaPolicy.Safe);
    Check(us.Call<int>("ua") == 1, "ua before Unregister");
    w.Unregister("ua");
    Check(Throws<LuaException>(() => us.Call("ua")) != null, "world-wide Unregister: call errors");
    Check(!w.Load("us2", "exports.hasua = function() return ua ~= nil end", LuaPolicy.Safe).Call<bool>("hasua"), "later loads do not have it");
    us.Register("pu", (Func<int>)(() => 5));
    Check(us.Call<int>("pu") == 5, "per-script pu");
    us.Unregister("pu");
    Check(Throws<LuaException>(() => us.Call("pu")) != null, "per-script Unregister: call errors");
    Check(Throws<LuaException>(() => w.Unregister("never")) != null, "Unregister unknown name");
    Check(Throws<LuaException>(() => us.Unregister("never")) != null, "script Unregister unknown name");
    w.Register("selfu", (Func<int>)(() => { w.Unregister("selfu"); GC.Collect(); GC.WaitForPendingFinalizers(); return 1; }));
    Check(us.Call<int>("selfu") == 1, "delegate unregistering itself returns normally");
    Check(Throws<LuaException>(() => us.Call("selfu")) != null, "next call after self-unregister errors");
    w.Register("sv", (Func<int>)(() => 1));
    us.Call("sv");
    w.Unregister("sv");
    Check(us.Call<string>("oldsv").Contains("was unregistered"), "saved copy errors 'was unregistered'");
    w.Resolver = n => n == "lib" ? ("exports.f = function() return 42 end", LuaPolicy.Safe) : null;
    Check(w.Resolver != null, "Resolver getter");
    Check(us.Call<int>("lib") == 42, "resolver loads scripts.lib");
    Check(us.Call<string>("nolib").Contains("could not load script"), "null result -> 'could not load script'");
    w.Resolver = n => n == "rl" ? ("exports.who = function() return whoami() end", LuaPolicy.Safe) : null;
    Check(us.Call<string>("rl") == "rl", "callback from resolver-loaded script gets its LuaScript");
    w.Resolver = n => throw new IOException("resolver-secret");
    var re = Throws<LuaException>(() => us.Call("boomlib"));
    Check(re?.InnerException is IOException, "resolver exception -> host LuaException(inner)");
    w.Resolver = n => ("exports.f = function() return 1 end", LuaPolicy.Safe);
    w.Resolver = null;
    Check(w.Resolver == null, "Resolver = null");
    Check(us.Call<string>("fresh").Contains("no script named"), "Resolver = null stops loading");

    // events: subscribe through exports (functions passed between scripts run in their owner)
    {
        using var ew = new LuaWorld();
        var shop = ew.Load("shop", @"
            local handlers = {}
            function exports.subscribe(fn) handlers[#handlers + 1] = fn end
            function exports.unsubscribe(fn)
              for i, h in ipairs(handlers) do if h == fn then table.remove(handlers, i) return end end
            end
            function exports.count() return #handlers end
            function exports.peek() return last end
            function exports.buy(playerId, itemId)
              for i = #handlers, 1, -1 do
                local ok, err = pcall(handlers[i], playerId, itemId)
                if not ok and tostring(err):find('script was unloaded', 1, true) then table.remove(handlers, i) end
              end
            end", LuaPolicy.Safe);
        const string Sub = @"
            function exports.on(p, i) last = p .. ':' .. i end
            function exports.last() return last end
            scripts.shop.subscribe(exports.on)";
        var q = ew.Load("quests", Sub, LuaPolicy.Safe);
        Check(q.Call<string?>("last") == null, "events: nothing yet");
        shop.Call("buy", "ann", "sword");
        Check(q.Call<string>("last") == "ann:sword", "events: subscriber receives (playerId, itemId)");
        Check(shop.Call("peek")[0] == null, "events: handler ran in its own script");
        var q2 = ew.Load("q2", @"
            function exports.on() end
            scripts.shop.subscribe(exports.on)
            function exports.off() scripts.shop.unsubscribe(exports.on) end", LuaPolicy.Safe);
        Check(shop.Call<int>("count") == 2, "events: two subscribers");
        q2.Call("off");
        Check(shop.Call<int>("count") == 1, "events: unsubscribe by the same function");
        var q3 = ew.Load("q3", Sub, LuaPolicy.Safe);
        var bad = ew.Load("bad", "function exports.on() error('boom') end\nscripts.shop.subscribe(exports.on)", LuaPolicy.Safe);
        shop.Call("buy", "bob", "axe");  // bad runs first: handlers are called last to first
        Check(q.Call<string>("last") == "bob:axe" && q3.Call<string>("last") == "bob:axe", "events: a failing handler does not stop the others");
        Check(shop.Call<int>("count") == 3, "events: a failing handler stays subscribed");
        q.Unload();
        shop.Call("buy", "cat", "bow");
        Check(shop.Call<int>("count") == 2, "events: unloaded subscriber is dropped");
        shop.Call("buy", "dan", "map");
        Check(q3.Call<string>("last") == "dan:map", "events: later buys still work");
    }
    {   // GetScript / CollectGarbage
        var gs = new LuaWorld();
        var gm = gs.Load("gmain", @"
            exports.fill = function() big = {} for i = 1, 20000 do big[i] = {i} end end
            exports.drop = function() big = nil end
            exports.hi = function() return 7 end
            exports.gc = function() return collect_me() end", LuaPolicy.Safe);
        Check(ReferenceEquals(gs.GetScript("gmain"), gm), "GetScript returns the load handle");
        Check(gs.GetScript("nope") == null, "GetScript missing -> null");
        gs.Resolver = n => n == "glib" ? ("exports.f = function() return 42 end", LuaPolicy.Safe) : null;
        Check(gs.GetScript("glib") == null, "GetScript never calls the resolver");
        var gl = gs.Load("glib", "exports.f = function() return 42 end", LuaPolicy.Safe);
        var gl2 = gs.GetScript("glib");
        Check(gl2 != null && gl2.Name == "glib" && gl2.Call<int>("f") == 42 && gl2.Usage.Memory > 0, "looked-up handle calls and has usage");
        Check(ReferenceEquals(gl, gl2), "same handle for the same id");
        gl.Unload();
        Check(gs.GetScript("glib") == null, "GetScript after Unload -> null");
        gs.Resolver = n => n == "rl2" ? ("exports.g = function() return 1 end", LuaPolicy.Safe) : null;
        var rl = gs.Load("holder", "exports.use = function() return scripts.rl2.g() end", LuaPolicy.Safe);
        Check(rl.Call<int>("use") == 1, "resolver loads rl2");
        var r2 = gs.GetScript("rl2");
        Check(r2 != null && r2.Name == "rl2" && r2.Call<int>("g") == 1, "GetScript of a resolver-loaded script");
        gm.Call("fill");
        ulong full = gm.Usage.Memory;
        gm.Call("drop");
        gm.CollectGarbage();
        Check(gm.Usage.Memory < full / 2, "CollectGarbage lowers usage");
        var ge = Throws<LuaException>(() => gl.CollectGarbage());
        Check(ge != null && ge.Message.Contains("unknown script"), "CollectGarbage on unloaded script");
        string? inCb = null;
        gs.Register("collect_me", (Func<LuaScript, int>)(caller => { inCb = Throws<LuaException>(caller.CollectGarbage)?.Message; return 1; }));
        gm.Call("gc");
        Check(inCb != null && inCb.Contains("script is running"), "CollectGarbage of the calling script in a callback");
        string? finUnload = null;
        gs.Register("despawn", (Func<LuaScript, int>)(caller => { finUnload = Throws<LuaException>(caller.Unload)?.Message ?? "unloaded"; return 1; }));
        var fin = gs.Load("fin", "keep = setmetatable({}, {__gc = function() despawn() end}) exports.drop = function() keep = nil end", LuaPolicy.Trusted);
        fin.Call("drop");
        fin.CollectGarbage();
        Check(finUnload != null && finUnload.Contains("script is running") && ReferenceEquals(gs.GetScript("fin"), fin), "Unload of the caller from its finalizer");
        gs.Dispose();
    }
    {   // plan 79: marshalling edge cases
        var me = w.Load("edges", @"
            exports.echo = function(...) return ... end
            exports.nan = function() return 0/0 end
            exports.inf = function() return 1/0 end
            exports.ninf = function() return -1/0 end
            exports.nz = function() return -0.0 end
            exports.three = function() return 3.0 end
            exports.maxi = function() return math.maxinteger end
            exports.mini = function() return math.mininteger end
            exports.p63 = function() return 2^63 end
            exports.bytes = function() return 'a\0b\255' end
            exports.big = function() local t = {} for i = 1, 100000 do t[i] = i end return t end
            exports.cyc = function() local t = {} t.self = t return t end
            exports.shared = function() local s = {7} return {a = s, b = s} end
            exports.many = function() return 1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17 end", LuaPolicy.Trusted);
        foreach (var n in new[] { "nan", "inf", "ninf" })
        {
            Check(double.IsNaN(me.Call<double>(n)) == (n == "nan") && me.Call(n)[0] is double, n + " as double/object");
            Check((n == "nan" ? (Exception?)Throws<InvalidCastException>(() => me.Call<long>(n)) : Throws<OverflowException>(() => me.Call<long>(n))) != null, n + " into Call<long>");
            Check((n == "nan" ? (Exception?)Throws<InvalidCastException>(() => me.Call<int>(n)) : Throws<OverflowException>(() => me.Call<int>(n))) != null, n + " into Call<int>");
        }
        Check(double.IsPositiveInfinity(me.Call<double>("inf")) && double.IsNegativeInfinity(me.Call<double>("ninf")), "inf/-inf as double");
        Check(me.Call("inf")[0] is double, "inf as object is double");
        Check(double.IsNaN(me.Call<double>("echo", double.NaN)) && double.IsNegativeInfinity(me.Call<double>("echo", double.NegativeInfinity)), "NaN/-inf round-trip");
        Check(double.IsNegative(me.Call<double>("nz")) && me.Call<double>("nz") == 0.0, "-0.0 keeps its sign");
        Check(me.Call("nz")[0] is double nzd && double.IsNegative(nzd), "-0.0 as object");
        Check(me.Call("three")[0] is double d3 && d3 == 3.0, "3.0 stays a double as object");
        Check(me.Call<long>("three") == 3 && me.Call<int>("three") == 3, "3.0 narrows to 3");
        Check(me.Call("echo", 3)[0] is long, "3 stays an integer as object");
        Check(me.Call<double>("echo", 3) == 3.0, "3 into Call<double>");
        Check(Throws<InvalidCastException>(() => me.Call<long>("echo", 1.5)) != null, "1.5 into Call<long>");
        Check(Throws<InvalidCastException>(() => me.Call<int>("echo", 1.5)) != null, "1.5 into Call<int>");
        Check(me.Call<long>("maxi") == long.MaxValue && me.Call<long>("mini") == long.MinValue, "maxinteger/mininteger");
        Check(me.Call("maxi")[0] is long lmx && lmx == long.MaxValue && me.Call<double>("maxi") == 9.2233720368547758E18, "maxinteger as object/double");
        Check(Throws<OverflowException>(() => me.Call<int>("maxi")) != null && Throws<OverflowException>(() => me.Call<int>("mini")) != null, "limits into Call<int>");
        Check(me.Call<long>("echo", long.MaxValue) == long.MaxValue && me.Call<long>("echo", long.MinValue) == long.MinValue, "long limits round-trip");
        Check(Throws<OverflowException>(() => me.Call("echo", 9223372036854775808UL)) != null, "2^63 as ulong argument");
        Check(me.Call("p63")[0] is double p63 && p63 == 9223372036854775808.0, "2^63 from Lua is a double");
        Check(Throws<OverflowException>(() => me.Call<long>("p63")) != null, "2^63 into Call<long>");
        Check(me.Call<double>("p63") == 9223372036854775808.0, "2^63 into Call<double>");
        Check(me.Call<byte[]>("bytes").SequenceEqual(new byte[] { 97, 0, 98, 255 }), "bytes with NUL and invalid UTF-8");
        Check(me.Call("bytes")[0] is byte[], "invalid UTF-8 string -> byte[]");
        var nb = new byte[] { 0, 0xC3, 0x28, 0xFF, 0 };
        Check(me.Call<byte[]>("echo", nb).SequenceEqual(nb), "byte[] with NUL and invalid UTF-8 round-trip");
        Check(me.Call("echo", nb)[0] is byte[], "byte[] comes back as byte[]");
        Check(me.Call<Dictionary<long, long>>("big").Count == 100000, "100k-entry table -> Dictionary");
        Check(me.Call<long[]>("big").Length == 100000, "100k-entry table -> long[]");
        using (var cy = me.Call<LuaTable>("cyc"))
        {
            using var back = cy["self"] as LuaTable;
            Check(back != null && back.Length == 0 && back["self"] is LuaTable, "cyclic table walks through LuaTable");
            (back!["self"] as LuaTable)?.Dispose();
            var cd = me.Call<Dictionary<string, Dictionary<string, object>>>("cyc"); // characterization test (pins incidental behaviour, not the depth guard): a finite target type ends the walk at the first object-typed value
            Check(cd["self"]["self"] is LuaTable, "cyclic table -> nested Dictionary terminates at a LuaTable");
            (cd["self"]["self"] as LuaTable)?.Dispose();
        }
        using (var sh = me.Call<LuaTable>("shared"))
        {
            using var a = (LuaTable)sh["a"]!; using var b2 = (LuaTable)sh["b"]!;
            a["x"] = 1;
            Check(b2["x"] is long bx && bx == 1, "shared table seen through both keys");
            Check(me.Call<Dictionary<string, long[]>>("shared").Count == 2, "shared table -> Dictionary copies");
        }
        { // depth guard (Marshal side): collections nested deeper than MaxDepth=100 are rejected, not recursed into
            object nest = new List<object>();
            for (int i = 0; i < 150; i++) nest = new List<object> { nest };
            Check(Throws<ArgumentException>(() => me.Call("echo", nest)) != null, "collection nested 150 deep is rejected");
        }
        var many = me.Call("many");
        Check(many.Length == 16 && (long)many[15]! == 16, "17 results truncated to 16 (got " + many.Length + ")");
        Check(me.Call<int>("many") == 1, "Call<int> of 17 results");
        // a LuaTable/LuaFunction of another world is refused. Two fresh worlds with the same sequence give the
        // host-held values the same ref index, so without the check world A would get its own value at that index.
        using var wa = new LuaWorld(); using var wb = new LuaWorld();
        const string xsrc = "exports.t = function() return {v = NAME} end exports.f = function() return function() return NAME end end exports.peek = function(x) if type(x) == 'table' then return x.v elseif type(x) == 'function' then return x() end return tostring(x) end";
        var sa = wa.Load("x", xsrc.Replace("NAME", "'A-secret'"), LuaPolicy.Safe);
        var sb = wb.Load("x", xsrc.Replace("NAME", "'B'"), LuaPolicy.Safe);
        using var ta = sa.Call<LuaTable>("t"); using var fa = sa.Call<LuaFunction>("f");
        using var xtb = sb.Call<LuaTable>("t"); using var fb = sb.Call<LuaFunction>("f");
        wa.Register("give", (Func<object>)(() => xtb));
        const string xmsg = "hlua: value belongs to another world";
        foreach (var (what, act) in new (string, Func<object?>)[] {
            ("LuaTable argument", () => sa.Call<string>("peek", xtb)),
            ("LuaFunction argument", () => sa.Call<string>("peek", fb)),
            ("LuaFunction.Call argument", () => fa.Call(xtb)),
            ("LuaTable value set", () => { ta["k"] = xtb; return null; }),
            ("LuaTable key set", () => { ta[fb] = 1; return null; }),
            ("LuaTable key get", () => ta[xtb]),
            ("nested in a list", () => sa.Call("peek", new List<object> { xtb })) })
        {
            object? got = null;
            var xe = Throws<LuaException>(() => got = act());
            Check(xe?.Message == xmsg, what + " of another LuaWorld throws LuaException(\"" + xmsg + "\"), got " + (xe?.Message ?? "result " + got));
        }
        var cbx = Throws<LuaException>(() => wa.Load("cb", "exports.run = function() return give() end", LuaPolicy.Safe).Call("run"));
        Check(cbx != null && (cbx.Message + cbx.InnerException?.Message).Contains(xmsg), "callback result of another LuaWorld is refused, got " + cbx?.Message);
        Check(sa.Call<string>("peek", ta) == "A-secret" && sb.Call<string>("peek", xtb) == "B", "same-world values still pass");
    }
    w.Dispose();
    Check(Throws<ObjectDisposedException>(() => w.Tick()) != null, "after Dispose");
}, 1 << 20);
t.Start(); t.Join();

// plan 80: two worlds on two threads, same script/callback names, each world used only by its own thread
{
    const string mainSrc = @"local n = 0
        function exports.run() n = n + 1; return tag() .. ':' .. scripts.lib.who() .. ':' .. n end
        function exports.boom() return boom() end
        function exports.spin() for i = 1, 1e9 do end end";
    using var bar = new Barrier(2);
    void Run(string tag)
    {
        try
        {
            var w = new LuaWorld();
            w.Resolver = n => n == "lib" ? ("function exports.who() return '" + tag + "-lib' end", LuaPolicy.Safe) : null;
            w.Register("tag", (Func<string>)(() => tag));
            w.Register("boom", (Func<string>)(() => tag == "A" ? throw new InvalidOperationException("boom in A") : tag));
            var s = w.Load("main", mainSrc, new LuaPolicy { Libs = LuaLibs.Safe, StepsPerFrame = 100_000 });
            string Main(int n) => tag + ":" + tag + "-lib:" + n;
            bar.SignalAndWait();
            Check(s.Call<string>("run") == Main(1), tag + " run 1");
            w.Tick();
            bar.SignalAndWait();
            if (tag == "A")
            {
                var be = Throws<LuaException>(() => s.Call("boom"));
                Check(be?.Message == "callback failed" && be.InnerException is InvalidOperationException, "A's failing callback rethrown as LuaException(callback failed, InvalidOperationException)");
            }
            else Check(s.Call<string>("boom") == "B", "B's boom of the same name is fine");
            bar.SignalAndWait();
            Check(s.Call<string>("run") == Main(2), tag + " run 2 (A rethrows once only)");
            if (tag == "A") Check(Throws<LuaException>(() => s.Call("spin")) != null, "A spends its frame budget");
            bar.SignalAndWait();
            if (tag == "B") { Check(s.Call<string>("run") == Main(3), "B runs while A is out of budget"); w.Tick(); }
            bar.SignalAndWait();
            if (tag == "A")
            {
                Check(Throws<LuaException>(() => s.Call("run")) != null, "B's tick does not refill A");
                w.Tick();
                Check(s.Call<string>("run") == Main(3), "A's own tick refills A");
                w.Dispose();
            }
            bar.SignalAndWait();
            if (tag == "B") { Check(s.Call<string>("run") == Main(4), "B keeps running after A is disposed"); w.Tick(); w.Dispose(); }
        }
        catch (Exception x) { Check(false, "world " + tag + " threw " + x); bar.RemoveParticipant(); }
    }
    var ta2 = new Thread(() => Run("A")); var tb2 = new Thread(() => Run("B"));
    ta2.Start(); tb2.Start(); ta2.Join(); tb2.Join();
}

// plan 85: host memory cap
{
    using var w = new LuaWorld();
    w.Register("hsink", (Func<string[], int>)(a => a.Length));
    var s = w.Load("h", "exports.send = function() local t = {} for i = 1, 200 do t[i] = string.rep('x', 1000) .. i end return hsink(t) end", LuaPolicy.Safe);
    var before = w.HostMemoryUsed;
    Check(before > 0, "HostMemoryUsed > 0");
    w.SetHostMemoryLimit(before + 64 * 1024);
    Check(Throws<LuaException>(() => s.Call("send"))?.Message.Contains("not enough memory") == true, "host cap -> not enough memory");
    w.SetHostMemoryLimit(0);
    Check(s.Call<int>("send") == 200, "cap 0 restores");
    w.Tick();
    Check(w.HostMemoryUsed != before, "HostMemoryUsed changes after a callback got data");
}

// plan 94: coroutines reach the host as LuaCoroutine; delegates can yield; no ref leaks
{
    const string Gen = "local gen = coroutine.create(function() coroutine.yield(1) coroutine.yield(2) return 3 end) function exports.gen() return gen end";
    using var w = new LuaWorld();
    var s = w.Load("g", Gen, LuaPolicy.Safe);
    using (var co = s.Call<LuaCoroutine>("gen"))
    {
        Check(co.Status == LuaCoroutineStatus.Suspended, "new coroutine is suspended");
        var r = co.Resume();
        Check(!r.Finished && (long)r.Values[0]! == 1, "resume 1 yields 1");
        Check(co.Status == LuaCoroutineStatus.Suspended, "still suspended after a yield");
        r = co.Resume();
        Check(!r.Finished && (long)r.Values[0]! == 2, "resume 2 yields 2");
        r = co.Resume();
        Check(r.Finished && (long)r.Values[0]! == 3, "resume 3 finishes with 3");
        Check(co.Status == LuaCoroutineStatus.Dead, "finished coroutine is dead");
        Check(Throws<LuaException>(() => co.Resume())?.Message.Contains("cannot resume dead coroutine") == true, "resume of a dead coroutine fails");
    }

    // typed resume: same conversion rules as Call<T>; yield vs finish still visible; failed conversion leaks nothing
    {
        var ys = w.Load("y", "local co = coroutine.create(function() coroutine.yield(10) return 'done', coroutine.create(print) end) function exports.mk() return co end", LuaPolicy.Safe);
        using var co = ys.Call<LuaCoroutine>("mk");
        var l0 = w.LiveRefs;
        var r = co.Resume<long>();
        Check(!r.Finished && r.Value == 10, "Resume<T>: yields 10");
        var r2 = co.Resume<string>();
        Check(r2.Finished && r2.Value == "done", "Resume<T>: finishes with done");
        Check(w.LiveRefs == l0, "Resume<T>: extra coroutine result released");
        var bad = w.Load("b", "local co = coroutine.create(function() return {} end) function exports.mk() return co end", LuaPolicy.Safe);
        using var bc = bad.Call<LuaCoroutine>("mk");
        var l1 = w.LiveRefs;
        Check(Throws<InvalidCastException>(() => bc.Resume<long>()) != null, "Resume<T>: conversion failure throws");
        Check(w.LiveRefs == l1, "Resume<T>: failed conversion leaks no refs");
    }

    // a delegate returning LuaYield.With suspends the script coroutine; resume values become the call's results
    w.Register("wait", (Func<long, object?>)(n => LuaYield.With(n * 10)));
    var ts = w.Load("t", @"
        local co = coroutine.create(function() local a = wait(1) local b = wait(2) return a + b end)
        function exports.task() return co end
        function exports.outside() return wait(1) end", LuaPolicy.Safe);
    using (var co = ts.Call<LuaCoroutine>("task"))
    {
        var r = co.Resume();
        Check(!r.Finished && (long)r.Values[0]! == 10, "yielding delegate: first yield 10");
        r = co.Resume(100L);
        Check(!r.Finished && (long)r.Values[0]! == 20, "yielding delegate: second yield 20");
        r = co.Resume(20L);
        Check(r.Finished && (long)r.Values[0]! == 120, "resume values are the delegate's results");
    }
    Check(Throws<LuaException>(() => ts.Call("outside"))?.Message.Contains("attempt to yield from outside a coroutine") == true, "yield outside a coroutine fails");

    // another world rejects it, by argument
    using var w2 = new LuaWorld();
    var id = w2.Load("id", "function exports.id(x) return x end", LuaPolicy.Safe);
    using (var co = s.Call<LuaCoroutine>("gen"))
        Check(Throws<LuaException>(() => id.Call("id", co))?.Message == "hlua: value belongs to another world", "coroutine of another world is rejected");

    // Dispose and the finalizer release the ref; pairs/get/callback paths hand out coroutines without leaks or restarts
    w.Register("log", (Action<object?, object?>)((a, b) => { (a as IDisposable)?.Dispose(); (b as IDisposable)?.Dispose(); }));
    var th = w.Load("th", @"
        local co = coroutine.create(print)
        local t = { [co] = true, a = 1, c = co }
        function exports.t() return t end
        function exports.co() return 1, co, 'x' end
        function exports.pass() return log(co, co) end", LuaPolicy.Safe);
    using var tbl = th.Call<LuaTable>("t");
    var live = w.LiveRefs;
    for (int round = 0; round < 3; round++)
    {
        int n = 0, cos = 0;
        foreach (var kv in tbl) { if (kv.Key is LuaCoroutine) cos++; (kv.Key as IDisposable)?.Dispose(); (kv.Value as IDisposable)?.Dispose(); if (++n >= 100) break; }
        Check(n == 3 && cos == 1, "pairs over a coroutine key gives 3 items without restarting");
        using (var c = tbl.Get<LuaCoroutine>("c")) Check(c.Status == LuaCoroutineStatus.Suspended, "table get returns a coroutine");
        th.Call("pass");
        var res = th.Call("co");
        Check(res[0] is long && res[1] is LuaCoroutine && res[2] is string, "call returns (1, coroutine, 'x')");
        (res[1] as IDisposable)?.Dispose();
        Check(w.LiveRefs == live, "refs stay at baseline in round " + round);
    }
    Check(w.LiveRefs == live, "coroutine values leak no refs");
    Leak2(w);
    GC.Collect(); GC.WaitForPendingFinalizers();
    w.Tick();
    Check(w.LiveRefs == live, "a forgotten LuaCoroutine is released after GC");
}

// plan 129: LuaWorld.Fire
{
    using var w = new LuaWorld();
    var rec = new List<string>();
    w.Register("rec", (Action<string>)(s => rec.Add(s)));
    w.Register("fireInner", (Func<long>)(() => w.Fire("inner", null).Failed));
    var ev = new LuaPolicy { Libs = LuaLibs.Safe | LuaLibs.Events };
    w.Load("a", "subscribe('dmg', function(e, src) rec('a:' .. src .. ':' .. e.amount); event_set('amount', e.amount // 2) end)\n" +
                "subscribe('dmg', function(e) rec('a2') end)\n" +
                "subscribe('stop', function() rec('s1'); return false end)\n" +
                "subscribe('stop', function() rec('s2') end)\n" +
                "subscribe('bad', function() error('boom') end)\n" +
                "subscribe('bad', function() rec('after-bad') end)\n" +
                "subscribe('outer', function() rec('inner-failed:' .. fireInner()) end)\n" +
                "subscribe('inner', function() rec('inner') end)\n" +
                "subscribe('multi', function(e) event_set('amount', 99); event_set('other', 1) end)\n", ev);
    using (var f = w.CreateTable())
    {
        f["amount"] = 10L;
        var r = w.Fire("dmg", f, "amount");
        Check(!r.Cancelled && r.Failed == 0, "Fire dmg result");
        Check(string.Join(",", rec) == "a:host:10,a2", "Fire runs handlers in order with source host: " + string.Join(",", rec));
        Check(f.Get<long>("amount") == 5, "event_set result visible in the table");
    }
    using (var f = w.CreateTable())
    {
        f["amount"] = 10L; f["other"] = 0L;
        var r = w.Fire("multi", f, "amount");
        Check(r.Failed == 1 && f.Get<long>("other") == 0, "event_set on a non-writable field leaves it unchanged and fails the handler");
        f["amount"] = 10L;
        r = w.Fire("multi", f);
        Check(r.Failed == 1 && f.Get<long>("amount") == 10 && f.Get<long>("other") == 0, "Fire with no writable names changes nothing");
        r = w.Fire("multi", f, (string[])null!);
        Check(r.Failed == 1 && f.Get<long>("amount") == 10, "null writable array is treated as empty");
    }
    rec.Clear();
    Check(w.Fire("stop", null).Cancelled && string.Join(",", rec) == "s1", "return false cancels, null fields ok");
    rec.Clear();
    var rb = w.Fire("bad", null);
    Check(rb.Failed == 1 && !rb.Cancelled && string.Join(",", rec) == "after-bad", "erroring handler counts, next still runs");
    rec.Clear();
    w.Fire("outer", null);
    Check(string.Join(",", rec) == "inner,inner-failed:0", "Fire from a callback inside a handler nests: " + string.Join(",", rec));
    using var w2 = new LuaWorld();
    using var t2 = w2.CreateTable();
    var ex = Throws<LuaException>(() => w.Fire("dmg", t2));
    Check(ex != null && ex.Message.Contains("another world"), "table of another world throws");
    Check(Throws<ArgumentException>(() => w.Fire("a\0b", null)) != null, "NUL in event name");
}

// plan 96: eight OS threads at once, each creating and driving its own worlds (calls, callbacks, coroutines, refs, ticks)
{
    const string mainSrc = @"local n = 0
        function exports.run() n = n + 1; return scripts.lib.who() .. n end
        function exports.gen() return coroutine.create(function(s) while true do s = s + coroutine.yield(s) end end) end";
    var errors = new System.Collections.Concurrent.ConcurrentQueue<string>();
    void Drive(string tag)
    {
        try
        {
            for (int round = 0; round < 100; round++)
            {
                using var w = new LuaWorld();
                w.Register("tag", (Func<string>)(() => tag));
                w.Load("lib", "function exports.who() return tag() end", LuaPolicy.Safe);
                var s = w.Load("main", mainSrc, LuaPolicy.Safe);
                for (int i = 1; i <= 3; i++) if (s.Call<string>("run") != tag + i) errors.Enqueue(tag + " run " + i);
                using (var co = s.Call<LuaCoroutine>("gen"))
                    foreach (var (a, want) in new[] { (1L, 1L), (2L, 3L), (3L, 6L) })
                        if (co.Resume<long>(a) is var r && (r.Finished || r.Value != want)) errors.Enqueue(tag + " resume " + a);
                using (var t = w.CreateTable()) { t["k"] = 42L; if (t.Get<long>("k") != 42) errors.Enqueue(tag + " table"); }
                if (w.LiveRefs != 0) errors.Enqueue(tag + " live refs");
                w.Tick();
            }
        }
        catch (Exception x) { errors.Enqueue(tag + " threw " + x); }
    }
    var ths = Enumerable.Range(0, 8).Select(i => new Thread(() => Drive("t" + i + "-"))).ToList();
    ths.ForEach(x => x.Start()); ths.ForEach(x => x.Join());
    Check(errors.IsEmpty, "8 threads x own worlds: " + string.Join("; ", errors));
}

[System.Runtime.CompilerServices.MethodImpl(System.Runtime.CompilerServices.MethodImplOptions.NoInlining)]
static void Leak2(LuaWorld w) { var s = w.GetScript("g")!; for (int i = 0; i < 10; i++) s.Call("gen"); }

[System.Runtime.CompilerServices.MethodImpl(System.Runtime.CompilerServices.MethodImplOptions.NoInlining)]
static void Leak(LuaWorld w) { for (int i = 0; i < 1000; i++) w.CreateTable(); }
if (failed == 0) Console.WriteLine("dotnet_hlua: ok");
return failed == 0 ? 0 : 1;

static class Ext { public static string Shout(this string s, string x) => s + x; }
