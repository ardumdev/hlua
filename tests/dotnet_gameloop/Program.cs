using System.Globalization;
using System.Runtime.CompilerServices;
using System.Text;
using System.Text.RegularExpressions;
using Hlua;

// C# host of the shared gameloop scenario (tests/gameloop/SPEC.md): 900 frames over 15 mods; follows tests/test_gameloop.c.
// Public Hlua API only. Runs on a 1 MB thread (hlua's documented minimum). Exit 0 = all checks passed.
static class Program
{
    const int Frames = 900, MaxAlive = 64;
    const ulong MB = 1024 * 1024;
    static int fails;
    static void Check(bool ok, string what) { if (!ok) { Console.Error.WriteLine("FAIL: " + what); fails++; } }

    static int Main()
    {
        var t = new Thread(() =>
        {
            try { Run(); }
            catch (Exception e) { Console.Error.WriteLine("FAIL: unhandled " + e); fails++; }
        }, 1024 * 1024);
        t.Start();
        t.Join();
        Console.WriteLine(fails == 0 ? "dotnet_gameloop: all checks passed" : $"dotnet_gameloop: {fails} checks failed");
        return fails == 0 ? 0 : 1;
    }

    // ---- host state ----
    sealed class Mod { public string Name = ""; public LuaScript? Script, Last; public bool Limited; public int Logs, Errors; public long ErrFrame; public string LastErr = ""; public ulong[] Mem = new ulong[4]; } // Mem: live bytes at Samples // Last: kept after unload
    static readonly Dictionary<string, Mod> mods = new();
    static Mod ModOf(string name) { if (!mods.TryGetValue(name, out var m)) mods[name] = m = new Mod { Name = name }; return m; }

    sealed class Ent { public int Kind; public bool Alive; public string Owner = ""; }
    static readonly List<Ent> ents = new();
    static int nalive;
    static readonly string[] Kinds = { "goblin", "chest", "tree" };
    static long rng = 12345;
    static int rejected, announced;
    static readonly List<string> resolved = new();
    static long held, acquired;                  // tables/functions the host got and has not disposed / got in total
    static readonly List<LuaTable> pending = new(); // loadState results: disposed at the end of the frame
    static readonly List<(string Key, List<(string K, object V)> Fields)> store = new();
    static LuaWorld w = null!;
    static long frame;
    static string Dir = Path.Combine(AppContext.BaseDirectory, "gameloop");

    static readonly long[] Samples = { 400, 500, 700, 900 };
    static ulong ref100; // live-ref baseline at frame 100 (SPEC 5.8)
    static readonly string[] Updaters = { "player", "quests", "weather", "looper", "hog", "bomber", "griefer" };
    static readonly string[] HostMods = { "core", "vault", "hermit", "weather", "quests", "player", "looper", "hog", "bomber", "griefer", "intruder", "weaver" };

    static void Got(object? v) { if (v is LuaTable or LuaFunction or LuaCoroutine) { held++; acquired++; } }
    static void Rel(object? v) { if (v is LuaTable or LuaFunction or LuaCoroutine) { held--; ((IDisposable)v).Dispose(); } }
    static LuaCoroutine? hostco; // the held coroutine (SPEC 6 hold)
    static long wake;
    static bool keepco; // hold: Canon keeps a coroutine first result
    static readonly List<string> trace = new();

    // every failure of a callback counts as rejected; the text reaches the script unchanged
    static LuaException Fail(string msg) { rejected++; return new LuaException(msg); }
    static bool IsStr(object? v, int max) => v is string s && Encoding.UTF8.GetByteCount(s) <= max;
    static T Guard<T>(object?[] a, Func<T> body)
    {
        foreach (var x in a) Got(x);
        try { return body(); } finally { foreach (var x in a) Rel(x); }
    }
    static void Arity(object?[] a, int n, string fn) { if (a.Length != n) throw Fail($"{fn}: {n} arguments expected"); }

    static void Strs(object?[] a, string fn)
    {
        Arity(a, 1, fn);
        if (!IsStr(a[0], 200)) throw Fail($"{fn}: argument 1 must be a string of at most 200 chars");
    }

    static void RegisterCallbacks()
    {
        w.Register("log", (LuaScript caller, object?[] a) => Guard<object?>(a, () =>
        {
            Strs(a, "log");
            ModOf(caller.Name).Logs++;
            return null;
        }));
        w.Register("announce", (LuaScript caller, object?[] a) => Guard<object?>(a, () => { Strs(a, "announce"); announced++; return null; }));
        w.Register("spawn", (LuaScript caller, object?[] a) => Guard<object?>(a, () =>
        {
            Arity(a, 3, "spawn");
            if (!IsStr(a[0], 16)) throw Fail("spawn: argument 1 must be a string of at most 16 chars");
            int k = Array.IndexOf(Kinds, (string)a[0]!);
            if (k < 0) throw Fail("spawn: unknown kind");
            for (int i = 1; i <= 2; i++)
            {
                double d = a[i] switch { long l => l, double x => x, _ => double.NaN };
                if (!(d >= -1000 && d <= 1000)) throw Fail($"spawn: argument {i + 1} must be a number in [-1000, 1000]"); // NaN and inf fail
            }
            if (nalive >= MaxAlive) throw Fail("spawn: entity limit reached");
            ents.Add(new Ent { Kind = k, Alive = true, Owner = caller.Name });
            nalive++;
            return (object)(long)ents.Count;
        }));
        w.Register("random", (LuaScript caller, object?[] a) => Guard<object?>(a, () =>
        {
            Arity(a, 1, "random");
            if (a[0] is not long n || n < 1 || n > 1000000) throw Fail("random: argument 1 must be an integer in [1, 1000000]");
            rng = (1103515245L * rng + 12345L) % 2147483648L;
            return rng % n + 1;
        }));
        w.Register("saveState", (LuaScript caller, object?[] a) => Guard<object?>(a, () =>
        {
            const string bad = "saveState: argument 2 must be a flat table of at most 32 string keys with integer or string values";
            Arity(a, 2, "saveState");
            if (!IsStr(a[0], 32)) throw Fail("saveState: argument 1 must be a string of at most 32 chars");
            if (a[1] is not LuaTable t) throw Fail("saveState: argument 2 must be a table");
            var f = new List<(string K, object V)>();
            bool ok = true;
            try
            {
                foreach (var kv in t) // table/function keys and values are ours to dispose
                {
                    Got(kv.Key); Got(kv.Value);
                    if (f.Count == 32 || kv.Key is not string k || !IsStr(k, 32) || !(kv.Value is long || IsStr(kv.Value, 64))) ok = false;
                    else f.Add((k, kv.Value!));
                    Rel(kv.Key); Rel(kv.Value);
                    if (!ok) break;
                }
            }
            catch (LuaException) { ok = false; }
            if (!ok) throw Fail(bad);
            var key = (string)a[0]!;
            int s = store.FindIndex(e => e.Key == key);
            if (s < 0) { if (store.Count == 8) throw Fail("saveState: store full"); store.Add((key, f)); }
            else store[s] = (key, f);
            return null;
        }));
        w.Register("loadState", (LuaScript caller, object?[] a) => Guard<object?>(a, () =>
        {
            Arity(a, 1, "loadState");
            if (!IsStr(a[0], 32)) throw Fail("loadState: argument 1 must be a string of at most 32 chars");
            int s = store.FindIndex(e => e.Key == (string)a[0]!);
            if (s < 0) return null;
            var t = w.CreateTable();
            Got(t);
            pending.Add(t); // the script gets a copy; dispose after the call that triggered us
            try { foreach (var (k, v) in store[s].Fields) t[k] = v; }
            catch (LuaException) { throw Fail("loadState: out of memory"); }
            return t;
        }));
        // callbacks that call back into hlua (SPEC 2); a failure passes hlua's text on
        w.Register("relay", (LuaScript caller, object?[] a) => Guard<object?>(a, () =>
        {
            Name(a, "relay");
            try { var r = w.GetScript("core")!.Call("emit", a[0]); return r.Length > 0 ? r[0] : null; } // emit returns one integer
            catch (LuaException e) { throw Fail(e.Message); }
        }));
        w.Register("dropme", (LuaScript caller, object?[] a) => Guard<object?>(a, () =>
        {
            Arity(a, 0, "dropme");
            try { caller.Unload(); } catch (LuaException e) { throw Fail(e.Message); }
            return null;
        }));
        w.Register("drop", (LuaScript caller, object?[] a) => Guard<object?>(a, () =>
        {
            var n = Name(a, "drop");
            var s = w.GetScript(n) ?? throw Fail("drop: not loaded: " + n);
            try { s.Unload(); } catch (LuaException e) { throw Fail(e.Message); }
            ModOf(n).Script = null;
            return true;
        }));
    }

    static object? Wait(LuaScript caller, object?[] a) => Guard<object?>(a, () =>
    {
        Arity(a, 1, "wait");
        if (a[0] is not long n || n < 1 || n > 100) throw Fail("wait: argument 1 must be an integer in [1, 100]");
        return LuaYield.With(n); // the resume values become wait's results
    });

    static string Name(object?[] a, string fn)
    {
        Arity(a, 1, fn);
        if (!IsStr(a[0], 64)) throw Fail($"{fn}: argument 1 must be a string of at most 64 chars");
        return (string)a[0]!;
    }

    static readonly Func<LuaScript, object?[], object?> Perk = (caller, a) => Guard<object?>(a, () => { Arity(a, 0, "perk"); return caller.Name; });

    // ---- loading ----
    static LuaPolicy Policy(string p)
    {
        var pol = new LuaPolicy { Libs = LuaLibs.Safe, Memory = MB, StepsPerFrame = 200000, StepsPerCall = 100000 };
        if (p == "trusted") return LuaPolicy.Trusted;
        if (p == "private") pol.Libs |= LuaLibs.NoExport;
        else if (p == "isolated") pol.Libs |= LuaLibs.NoImport;
        return pol;
    }

    // null when loaded, else the error text
    static string? LoadFile(string name, string file, string pol)
    {
        var path = Path.Combine(Dir, file);
        if (!File.Exists(path)) return "no such file";
        var p = Policy(pol);
        try
        {
            var s = w.Load(name, File.ReadAllText(path), p);
            var m = ModOf(name); m.Script = m.Last = s; m.Limited = p.Memory != 0;
            return null;
        }
        catch (LuaException e) { return e.Message; }
    }

    static (string Code, LuaPolicy Policy)? Resolve(string name)
    {
        resolved.Add(name);
        if (!name.All(c => (c >= 'a' && c <= 'z') || c == '_')) return null; // untrusted name
        if (HostMods.Contains(name)) return null;                              // managed by the host
        var path = Path.Combine(Dir, "mods", name + ".lua");
        if (!File.Exists(path)) return null;
        return (File.ReadAllText(path), Policy("mod"));
    }

    // ---- calls: results as canonical text ----
    static string Canon(object?[] r)
    {
        var parts = new List<string>();
        for (int i = 0; i < r.Length; i++)
        {
            var v = r[i];
            Got(v);
            parts.Add(v switch
            {
                null => "nil", bool b => b ? "true" : "false", long l => l.ToString(CultureInfo.InvariantCulture),
                double d => d.ToString("G17", CultureInfo.InvariantCulture), string s => s, byte[] raw => Encoding.UTF8.GetString(raw),
                LuaTable => "table", LuaCoroutine => "thread", _ => "function",
            });
            if (keepco && i == 0 && v is LuaCoroutine co && hostco == null) (hostco, wake) = (co, frame);
            else Rel(v);
        }
        return string.Join(",", parts);
    }

    static (bool Ok, string Res) Call(string script, string fn, params object?[] args)
    {
        var m = ModOf(script);
        if (m.Script == null) return (false, "not loaded: " + script);
        try { return (true, Canon(m.Script.Call(fn, args))); }
        catch (LuaException e) { return (false, e.Message); }
    }

    static int nchecks, nhost;
    // 1 pass, 0 fail
    static int Expect(bool ok, string res, string exp)
    {
        return exp[0] switch
        {
            '=' => ok && res == exp[1..] ? 1 : 0,
            '~' => ok && res.Contains(exp[1..]) ? 1 : 0,
            '!' => !ok && exp[1..].Split('|').Any(res.Contains) ? 1 : 0, // !a|b: any alternative
            _ => 0,
        };
    }

    static void Action(string[] f)
    {
        bool ok, host = false; string res, exp; int pass; // host: the outcome text is made by the host, not hlua (SPEC 6)
        if (f[1] is "call" or "hold" && f.Length == 6)
        {
            var args = f[4].Length == 0 ? Array.Empty<object?>() : f[4].Split(',').Select(t => Regex.IsMatch(t, "^-?[0-9]+$") ? (object)long.Parse(t, CultureInfo.InvariantCulture) : t).ToArray();
            keepco = f[1] == "hold";
            (ok, res) = Call(f[2], f[3], args);
            keepco = false;
            exp = f[5]; pass = Expect(ok, res, exp);
        }
        else if (f[1] == "cotrace" && f.Length == 3) { res = string.Join(";", trace); exp = f[2]; pass = Expect(true, res, exp); }
        else if (f[1] == "lasterr" && f.Length == 5)
        {
            var m = ModOf(f[2]);
            res = m.LastErr;
            exp = f[4]; pass = m.ErrFrame == long.Parse(f[3], CultureInfo.InvariantCulture) ? Expect(res.Length == 0, res, exp) : 0;
            res = $"frame {m.ErrFrame}: {res}";
        }
        else
        {
            if (f[1] == "unload" && f.Length == 4)
            {
                var m = ModOf(f[2]);
                var s = m.Last ?? w.GetScript(f[2]);
                (ok, res, host) = (false, "not loaded: " + f[2], s == null); // no handle: hlua is not called
                if (s != null) try { s.Unload(); m.Script = null; ok = true; } catch (LuaException e) { res = e.Message; }
                exp = f[3];
            }
            else if (f[1] == "load" && f.Length == 6) { var err = LoadFile(f[2], f[3], f[4]); ok = err == null; res = err ?? ""; host = err == "no such file"; exp = f[5]; }
            else if (f[1] is "unregister" or "register" && f.Length == 4)
            {
                (ok, res) = (true, "");
                var dot = f[2].IndexOf('.'); // <script>.<callback>: that script's own callback; register only knows perk (SPEC 6)
                var s = dot < 0 ? null : ModOf(f[2][..dot]).Script!;
                var cb = f[2][(dot + 1)..];
                try
                {
                    if (f[1] == "register") s!.Register(cb, Perk);
                    else if (s != null) s.Unregister(cb);
                    else w.Unregister(cb);
                }
                catch (LuaException e) { ok = false; res = e.Message; }
                exp = f[3];
            }
            else if (f[1] == "surface" && f.Length == 4)
            {
                // SPEC 12: survey() and surface.txt's lines for this policy are the same set; every difference is reported
                (ok, res) = Call(f[2], "survey");
                var want = File.ReadAllLines(Path.Combine(Dir, "surface.txt")).Select(l => l.TrimEnd('\r')).Where(l => l.Length > 0 && l[0] != '#' && l.Contains(' '))
                    .Where(l => l[..l.IndexOf(' ')].Split(',').Contains(f[3])).Select(l => l[(l.IndexOf(' ') + 1)..]).ToList();
                var have = res.Split('\n');
                var diff = want.Except(have).Select(e => $"missing '{e}'").Concat(have.Except(want).Select(g => $"not in surface.txt '{g}'")).ToList();
                if (ok && diff.Count > 0) (ok, res) = (false, string.Join("; ", diff));
                exp = "ok";
            }
            else { Check(false, "bad timeline action: " + f[1]); return; }
            res = ok ? "ok" : res;
            pass = exp == "ok" ? (ok ? 1 : 0) : Expect(ok, res, exp);
        }
        if (host) nhost++; else nchecks++;
        Check(pass == 1, $"frame {frame}: {f[1]} {f[2]}: expected '{exp}', got '{res}'");
    }

    // ---- the frame loop ----
    // SPEC 5 step 2: resume the held coroutine with the frame number once its wait is over; trace every outcome
    static void CoResume()
    {
        try
        {
            var r = hostco!.Resume(frame);
            if (!r.Finished) wake = frame + (r.Values.Length > 0 && r.Values[0] is long n ? n : 1);
            trace.Add($"{frame}:{(r.Finished ? "done:" : "")}{Canon(r.Values)}");
            if (!r.Finished) return;
        }
        catch (LuaException e) { trace.Add($"{frame}:error:{e.Message}"); }
        Rel(hostco);
        hostco = null;
    }

    static void UpdatePhase()
    {
        foreach (var name in Updaters)
        {
            var m = ModOf(name);
            if (m.Script == null) continue;
            var (ok, res) = Call(name, "update", frame);
            if (!ok) { m.Errors++; m.ErrFrame = frame; m.LastErr = res; }
        }
    }

    static void Emit(string ev, long arg)
    {
        var (ok, res) = Call("core", "emit", ev, arg);
        Check(ok, $"frame {frame}: emit {ev}: {res}");
    }

    static void HostEvents()
    {
        if (frame % 4 == 0)
            for (int i = 0; i < ents.Count; i++)
                if (ents[i].Alive && ents[i].Kind == 0) { ents[i].Alive = false; nalive--; Emit("killed", i + 1); break; }
        if (frame % 100 == 0) Emit("day", frame / 100);
        foreach (var e in ents) if (e.Alive && e.Owner == "griefer") { e.Alive = false; nalive--; }
    }

    static void EndOfFrame()
    {
        foreach (var t in pending) Rel(t);
        pending.Clear();
        Check(held == (hostco != null ? 1 : 0), $"frame {frame}: host holds {held} refs");
        for (int i = 0; frame == 449 && i < 200; i++) // failed loads in bulk (SPEC 5.9)
        {
            bool c = i % 2 == 1;
            var err = LoadFile(c ? "crash" : "broken", c ? "v2/crash.lua" : "v2/broken.lua", "mod");
            Check(err != null && err.Contains(c ? "crash while loading" : "expected near 'return'"), $"frame 449: failed load {i}: {err}");
        }
        foreach (var m in mods.Values)
        {
            if (m.Script == null) continue;
            ulong mem = m.Script.Usage.Memory;
            Check(!m.Limited || mem <= MB, $"frame {frame}: {m.Name} uses {mem} bytes");
            int k = Array.IndexOf(Samples, frame);
            if (k >= 0)
            {
                m.Script.CollectGarbage(); // live bytes only
                m.Mem[k] = m.Script.Usage.Memory - (m.Name == "hog" ? (ulong)(frame % 16) * 65536 : 0); // hog: its live list is frame mod 16 strings (SPEC 10)
            }
        }
        if (frame == 100) RefProbes();
        if (frame == 449 || frame == 900) // a ref leak anywhere on the host side raises the live-ref count (SPEC 5.8)
        {
            var r = w.LiveRefs;
            Console.WriteLine($"live refs frame {frame}: {r} (frame 100: {ref100})");
            Check(r <= ref100 + 8, $"frame {frame}: live refs {r}, frame 100 {ref100}: host-side refs leak");
        }
    }

    // SPEC 5.7: a disposed table is refused; undisposed ones are released by the world's next entry after a GC
    static void RefProbes()
    {
        var d = w.CreateTable();
        d.Dispose();
        ref100 = w.LiveRefs;
        try { _ = d.Length; Check(false, "disposed LuaTable used"); } catch (ObjectDisposedException) { }
        int before = w.Dead.Count; // a delta: other garbage wrappers may already be queued
        var live = w.LiveRefs; // queued refs still count until the world's next entry
        Abandon();
        GC.Collect();
        GC.WaitForPendingFinalizers();
        var queued = w.Dead.ToArray();
        Check(queued.Length - before == 3, $"finalized refs queued: {queued.Length - before} new ({before} before)");
        using var t = w.CreateTable(); // the next entry: drains the queue
        Check(w.Dead.IsEmpty && w.LiveRefs == live + 1, $"finalized refs released: queue {w.Dead.Count}, live {w.LiveRefs}, expected {live + 1}");
    }

    [MethodImpl(MethodImplOptions.NoInlining)] // nothing may keep these alive
    static void Abandon()
    {
        w.CreateTable();
        ModOf("inventory").Script!.Call("list");
        ModOf("inventory").Script!.Call("list");
    }

    // ---- summary ----
    static string R(string script, string fn, params object?[] args)
    {
        var (ok, res) = Call(script, fn, args);
        Check(ok, $"summary {script}.{fn}: {res}");
        return res;
    }

    static string Summary()
    {
        var sb = new StringBuilder();
        var inv = new List<string>();
        sb.Append("resolver ").Append(string.Join(",", resolved)).Append('\n');
        sb.Append("gold ").Append(R("inventory", "count", "gold")).Append('\n');
        try
        {
            using var list = (LuaTable)ModOf("inventory").Script!.Call("list")[0]!;
            Got(list);
            foreach (var kv in list) inv.Add($"{kv.Key}={kv.Value}");
            Rel(list);
        }
        catch (Exception e) { Check(false, "inventory.list: " + e.Message); }
        inv.Sort(string.CompareOrdinal);
        sb.Append("inventory ").Append(string.Join(" ", inv)).Append('\n');
        sb.Append($"shop sold={R("shop", "sold")} failed_buys={R("player", "failedBuys")}\n");
        sb.Append($"quests kills,done,bought_seen,storms={R("quests", "stats")}\n");
        sb.Append($"achievements unlocked,failed_announce,last={R("achievements", "stats")}\n");
        sb.Append($"weather version={R("weather", "version")} changes,days={R("weather", "stats")}\n");
        sb.Append($"vault balance={R("vault", "balance")}\n");
        sb.Append($"events emitted,delivered,failed,dropped={R("core", "stats")} last_error={R("core", "lastError")}\n");
        sb.Append("subscribers");
        foreach (var ev in new[] { "killed", "bought", "weather", "day", "quest_done" }) sb.Append($" {ev}={R("core", "count", ev)}");
        sb.Append('\n');
        sb.Append($"looper work={R("looper", "work")}\n");
        sb.Append($"griefer flood={R("griefer", "flood")}\n");
        sb.Append($"entities spawned={ents.Count} alive={nalive}\n");
        sb.Append("saved");
        foreach (var (key, fields) in store)
        {
            var kv = fields.Select(x => $"{x.K}={x.V}").ToList();
            kv.Sort(string.CompareOrdinal);
            sb.Append($" {key}:{string.Join(",", kv)}");
        }
        sb.Append($"\nannounced {announced}\nrejected {rejected}\nlogs");
        foreach (var m in mods.Values.Where(m => m.Logs > 0).OrderBy(m => m.Name, StringComparer.Ordinal)) sb.Append($" {m.Name}={m.Logs}");
        sb.Append("\nerrors");
        foreach (var n in Updaters) sb.Append($" {n}={ModOf(n).Errors}");
        return sb.Append('\n').ToString();
    }

    static void Run()
    {
        var escape = "gameloop_escape.txt";
        File.Delete(escape);
        using var world = new LuaWorld();
        w = world;
        RegisterCallbacks();
        w.Register("wait", Wait);
        w.Resolver = Resolve;

        var pols = new[] { "trusted", "private", "isolated", "mod", "mod", "mod", "mod", "mod", "mod", "mod", "mod", "mod" };
        for (int i = 0; i < HostMods.Length; i++)
        {
            var err = LoadFile(HostMods[i], $"mods/{HostMods[i]}.lua", pols[i]);
            Check(err == null, $"load {HostMods[i]}: {err}");
        }
        Check(string.Join(",", resolved) == "inventory,achievements,shop", "lazy loads at startup: " + string.Join(",", resolved));
        foreach (var n in resolved)
        {
            var m = ModOf(n);
            m.Script = m.Last = w.GetScript(n);
            m.Limited = true; // resolver policy: mod
        }
        ModOf("intruder").Script!.Remove("os.time");

        var lines = File.ReadAllLines(Path.Combine(Dir, "timeline.txt")).Select(l => l.TrimEnd('\r')).Where(l => l.Length > 0 && l[0] != '#').ToList();
        int li = 0;
        for (frame = 1; frame <= Frames; frame++)
        {
            w.Tick();
            for (; li < lines.Count && long.Parse(lines[li].Split('|')[0], CultureInfo.InvariantCulture) == frame; li++)
            {
                var act = lines[li].Split('|')[1];
                Action(lines[li].Split('|', act is "call" or "load" or "hold" ? 6 : act == "lasterr" ? 5 : 4)); // the expect keeps any '|'
            }
            if (hostco != null && frame >= wake) CoResume();
            UpdatePhase();
            HostEvents();
            EndOfFrame();
        }
        Check(li == lines.Count, $"timeline line {li + 1} not run (frames out of order?)");

        // long run: live bytes grow by at most 4 KB per window 400-500-700-900 (hog: list size taken out, SPEC 10; weather v1 -> v2 at 451)
        foreach (var m in mods.Values.Where(m => m.Script != null))
        {
            Console.WriteLine($"memory {m.Name,-12} 400 {m.Mem[0],6}, 500 {m.Mem[1],6}, 700 {m.Mem[2],6}, 900 {m.Mem[3],6}");
            for (int k = m.Name == "weather" ? 2 : 1; k < 4; k++)
                Check(m.Mem[k - 1] > 0 && m.Mem[k] <= m.Mem[k - 1] + 4096, $"{m.Name} grew between frames {Samples[k - 1]} and {Samples[k]}: {m.Mem[k - 1]} -> {m.Mem[k]}");
        }
        Check(R("hog", "stats") == "844,56", $"hog stats: {R("hog", "stats")}, expected 844,56 (SPEC 10)");
        Check(ModOf("hog").Errors == 1, "hog errors: " + ModOf("hog").Errors);
        Check(!File.Exists(escape), "nothing written to disk");

        var sum = Summary();
        foreach (var t in pending) Rel(t);
        pending.Clear();
        Check(held == 0, $"host holds {held} refs at the end");
        Console.Write(sum);
        var exp = File.ReadAllLines(Path.Combine(Dir, "expected.txt")).Select(l => l.TrimEnd('\r')).Where(l => l.Length > 0 && l[0] != '#').ToList();
        var got = sum.TrimEnd('\n').Split('\n');
        for (int i = 0; i < exp.Count; i++)
            Check(i < got.Length && exp[i] == got[i], $"summary line {i + 1}: expected '{exp[i]}', got '{(i < got.Length ? got[i] : "(missing)")}'");
        Check(exp.Count == got.Length, $"summary has {got.Length} lines, expected.txt {exp.Count}");
        Check(acquired >= 40, "host refs exercised: " + acquired);
        Console.WriteLine($"timeline checks: {nchecks} hlua + {nhost} host-side, host refs acquired and released: {acquired}");
    }
}
