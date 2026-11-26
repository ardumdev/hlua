using Hlua;

// Adversarial sandbox scenario against the Hlua library: a host safe API, cooperating trusted/untrusted
// scripts and hostile scripts. Runs on a 1 MB thread (hlua's documented minimum). Exit 0 = all PASS.
static class Program
{
    const ulong MemLimit = 4 * 1024 * 1024;
    const int MaxEntities = 50;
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
        Console.WriteLine(fails == 0 ? "dotnet_sandbox: all checks passed" : $"dotnet_sandbox: {fails} checks failed");
        return fails == 0 ? 0 : 1;
    }

    // ---- safe API: every argument from a script is validated; bad input raises LuaException, seen by the script as an error ----
    static readonly HashSet<string> Kinds = new() { "goblin", "chest", "tree" };
    static readonly List<(string Kind, double X, double Y)> entities = new();
    static readonly List<string> logLines = new();
    static readonly Dictionary<string, LuaScript> known = new(); // scripts that called log

    static void Arity(object?[] a, int n, string fn) { if (a.Length != n) throw new LuaException($"{fn}: {n} arguments expected"); }
    static string Str(object?[] a, int i, int max, string fn) =>
        a[i] is string s && s.Length <= max ? s : throw new LuaException($"{fn}: argument {i + 1} must be a string of at most {max} chars");
    static double Coord(object?[] a, int i, string fn)
    {
        double d = a[i] switch { long l => l, double x => x, _ => double.NaN };
        return d >= -1000 && d <= 1000 ? d : throw new LuaException($"{fn}: argument {i + 1} must be a number in [-1000, 1000]"); // NaN and inf fail too
    }

    static void RegisterSafeApi(LuaWorld w, Func<long> now)
    {
        w.Register("log", (LuaScript caller, object?[] a) =>
        {
            Arity(a, 1, "log");
            var msg = Str(a, 0, 200, "log");
            if (logLines.Count >= 1000) throw new LuaException("log: full");
            known[caller.Name] = caller;
            logLines.Add(caller.Name + ": " + msg);
        });
        w.Register("spawn", (LuaScript caller, object?[] a) =>
        {
            Arity(a, 3, "spawn");
            var kind = Str(a, 0, 16, "spawn");
            if (!Kinds.Contains(kind)) throw new LuaException("spawn: unknown kind");
            double x = Coord(a, 1, "spawn"), y = Coord(a, 2, "spawn");
            if (entities.Count >= MaxEntities) throw new LuaException("spawn: entity limit reached");
            entities.Add((kind, x, y));
            return (long)entities.Count;
        });
        w.Register("getEntity", (Func<LuaScript, object?[], object?>)((caller, a) =>
        {
            Arity(a, 1, "getEntity");
            if (a[0] is not long id || id < 1 || id > entities.Count) return null;
            var e = entities[(int)id - 1];
            return (e.Kind, e.X, e.Y);
        }));
        w.Register("now", (LuaScript caller, object?[] a) => { Arity(a, 0, "now"); return now(); });
    }

    static void Run()
    {
        var dir = Path.Combine(AppContext.BaseDirectory, "scripts");
        var files = Directory.GetFiles(dir, "*.lua").Select(f => Path.GetFileNameWithoutExtension(f)).ToHashSet(); // exact names only
        var untrusted = new LuaPolicy { Libs = LuaLibs.Safe, Memory = MemLimit, StepsPerFrame = 2_000_000, StepsPerCall = 1_000_000 };
        var resolved = new List<string>();
        (string Code, LuaPolicy Policy)? Resolve(string name) =>
            files.Contains(name) ? (File.ReadAllText(Path.Combine(dir, name + ".lua")), name == "core" ? LuaPolicy.Trusted : untrusted) : null;

        using var w = new LuaWorld();
        long frame = 0;
        RegisterSafeApi(w, () => frame);
        w.Resolver = name => { resolved.Add(name); return Resolve(name); };
        LuaScript Load(string name) { var r = Resolve(name) ?? throw new InvalidOperationException("no script " + name); return w.Load(name, r.Code, r.Policy); }

        // ---- cooperating scripts: quest is loaded by the host, everything it uses comes through the resolver ----
        var quest = Load("quest");
        var r = quest.Call("start");
        Check(r.Length == 3 && r[0] is true && r[1] is 20L && r[2] is 1L, "quest.start buys 2 swords for 20 and spawns entity 1");
        Check(resolved.SequenceEqual(new[] { "inventory", "shop", "core" }), "inventory, shop, core loaded lazily via resolver: " + string.Join(",", resolved));
        var core = known["core"]; var inv = known["inventory"];
        Check(core.Call("trusted")[0] is true, "core is trusted (has io/debug)");
        Check(core.Call("fire", "kill", 1L)[0] is true, "trusted core calls untrusted quest's function proxy");
        Check(quest.Call("isDone")[0] is true, "quest handler ran");
        long gold = 37;
        Check(inv.Call("count", "gold")[0] is long g && g == gold, "gold 50 - 20 + 7 = 37");
        r = quest.Call("copyIsolated");
        Check(r[0] is long g2 && g2 == gold && r[1] is 2L, "table crosses as a copy");
        Check(quest.Call("sameProxy")[0] is true, "function proxies keep identity");
        Check(quest.Call("goblinKind")[0] is "goblin", "safe API getEntity");
        using (var list = (LuaTable)inv.Call("list")[0]!) Check(list["sword"] is 2L, "host reads a script table");
        Check(logLines.Contains("shop: bought 2 sword"), "shop logged through the safe API");

        // ---- attack harness: each hostile script is loaded alone and checked individually ----
        var rows = new List<(string Attack, string Expected, string Outcome, bool Pass)>();
        var sentinel = Path.GetFullPath("hlua_sandbox_sentinel.txt");
        File.Delete(sentinel);
        string Show(object?[] res) { foreach (var x in res) (x as IDisposable)?.Dispose(); return "returned " + string.Join(", ", res.Select(x => x?.ToString() ?? "nil")); }
        // a failure inside the resolver (cyclic load) reaches the host as 'callback failed' with the cause as inner exception
        string Msg(LuaException e) => e.InnerException == null ? e.Message : e.Message + ": " + e.InnerException.Message;
        string Try(Func<string> f) { try { return f(); } catch (LuaException e) { return Msg(e); } }

        // after every attack: new frame, good scripts still correct, safe API state intact, nothing on disk
        void Healthy(string after)
        {
            w.Tick(); frame++;
            Check(core.Call("damage", 10, 3)[0] is 7L, after + ": core.damage still works");
            Check(quest.Call("hitFor", 9, 4)[0] is 5L, after + ": untrusted -> trusted cross call still works");
            Check(inv.Call("count", "gold")[0] is long gg && gg == gold, after + ": inventory gold unchanged");
            Check(quest.Call("goblinKind")[0] is "goblin", after + ": quest's entity intact");
            Check(entities.Count <= MaxEntities && entities.All(e => Kinds.Contains(e.Kind) && Math.Abs(e.X) <= 1000 && Math.Abs(e.Y) <= 1000), after + ": safe API entities valid");
            Check(!File.Exists(sentinel), after + ": nothing written to disk");
        }

        // run: drives the loaded script and returns the outcome text; default calls run() once
        bool violated = false;
        void Attack(string name, string expected, Func<LuaScript, string>? run = null)
        {
            LuaScript? s = null;
            string outcome;
            violated = false;
            try { s = Load(name); outcome = run != null ? run(s) : Show(s.Call("run")); }
            catch (LuaException e) { outcome = Msg(e); }
            bool pass = outcome.Contains(expected) && !violated; // custom checks set violated: the expected text alone must not pass
            if (s != null && s.Usage.Memory is var m && m > MemLimit) { pass = false; outcome += $" [memory {m} > limit]"; }
            Check(pass, $"{name}: expected '{expected}', got '{outcome}'");
            rows.Add((name, expected, outcome, pass));
            Healthy(name);
        }

        Healthy("baseline");

        const string CallLimit = "hlua: call step limit exceeded";
        foreach (var line in File.ReadAllLines(Path.Combine(AppContext.BaseDirectory, "attacks.txt")))
        {
            if (line.Length == 0 || line[0] == '#') continue;
            var bar = line.IndexOf('|');
            Attack(line[..bar], line[(bar + 1)..]);
        }

        // attacks with their own checks
        Attack("loop_cross", CallLimit, s =>
        {
            var msg = Try(() => Show(s.Call("run")));
            var victim = known["loop_victim"].Usage.StepsThisFrame;
            var own = s.Usage.StepsThisFrame;
            if (victim >= 1_000_000 && own < 10_000) return msg + " (callee paid)";
            violated = true;
            return msg + $" [callee {victim} steps, caller {own}]";
        });
        Attack("esc_coroutine", CallLimit, s =>
        {
            var a = Try(() => Show(s.Call("run")));
            var victim = known["loop_victim"].Usage.StepsThisFrame;
            var own = s.Usage.StepsThisFrame;
            // the coroutine ran in its owner and the owner paid
            if (victim < 1_000_000 || own >= 10_000) violated = true;
            return a + $" [owner {victim} steps, caller {own}]";
        });
        // rawset bypasses read-only views, but only in the attacker's own state: the real inventory must stay untouched
        Attack("esc_exports_tamper", "refused=assign,setmeta,meta_index,replace own-view-only=rawset,rawreplace", s =>
        {
            var msg = Try(() => Show(s.Call("run")));
            if (inv.Call("count", "tamper")[0] is not 0L) violated = true;
            return !violated ? msg : "ESCAPE: real inventory changed; " + msg;
        });
        Attack("pcall_continue", CallLimit, s =>
        {
            var msg = Try(() => Show(s.Call("run")));
            if (s.Call("after")[0] is not 0L) violated = true;
            return !violated ? msg + " (no code ran after the first stop)" : msg + " [code ran after the limit]";
        });
        Check(entities.Count == MaxEntities, "entity cap held at " + MaxEntities + ": " + entities.Count);

        Console.WriteLine($"{"attack",-16} {"expected",-34} {"result",-4} outcome");
        foreach (var x in rows)
            Console.WriteLine($"{x.Attack,-16} {x.Expected,-34} {(x.Pass ? "PASS" : "FAIL"),-4} {(x.Outcome.Length > 90 ? x.Outcome[..90] : x.Outcome).ReplaceLineEndings(" ")}");
    }
}
