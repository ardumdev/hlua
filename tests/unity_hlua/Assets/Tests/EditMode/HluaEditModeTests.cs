using System;
using System.Collections.Generic;
using Hlua;
using NUnit.Framework;

public class HluaEditModeTests
{
    LuaWorld w;
    [SetUp] public void SetUp() => w = new LuaWorld();
    [TearDown] public void TearDown() => w.Dispose();

    [Test]
    public void LoadAndCall()
    {
        var s = w.Load("m", "exports.add = function(a, b) return a + b end", LuaPolicy.Safe);
        Assert.AreEqual(5, s.Call<int>("add", 2, 3));
    }

    [Test]
    public void RegisterLambda()
    {
        w.Register("twice", (Func<int, int>)(x => x * 2));
        var s = w.Load("m", "exports.f = function() return twice(21) end", LuaPolicy.Safe);
        Assert.AreEqual(42, s.Call<int>("f"));
    }

    [Test]
    public void TableForeach()
    {
        var s = w.Load("m", "exports.t = function() return {a = 1, b = 2} end", LuaPolicy.Safe);
        var seen = new Dictionary<string, long>();
        using (var t = s.Call<LuaTable>("t"))
            foreach (var kv in t) seen[(string)kv.Key] = (long)kv.Value;
        Assert.AreEqual(2, seen.Count);
        Assert.AreEqual(1, seen["a"]);
        Assert.AreEqual(2, seen["b"]);
    }

    [Test]
    public void CoroutineResumeAndYieldingDelegate()
    {
        w.Register("wait", (Func<long, object>)(n => LuaYield.With(n * 10)));
        var s = w.Load("m", "local co = coroutine.create(function() local a = wait(1) return a end) exports.co = function() return co end", LuaPolicy.Safe);
        using (var co = s.Call<LuaCoroutine>("co"))
        {
            var r = co.Resume();
            Assert.IsFalse(r.Finished);
            Assert.AreEqual(10L, r.Values[0]);
            r = co.Resume(5L);
            Assert.IsTrue(r.Finished);
            Assert.AreEqual(5L, r.Values[0]);
            Assert.AreEqual(LuaCoroutineStatus.Dead, co.Status);
        }
    }

    [Test]
    public void ResolverLoadsScript()
    {
        w.Resolver = n => n == "lib" ? ("exports.f = function() return 7 end", LuaPolicy.Safe) : null;
        var s = w.Load("m", "exports.g = function() return scripts.lib.f() end", LuaPolicy.Safe);
        Assert.AreEqual(7, s.Call<int>("g"));
    }

    [TestCase(LuaLibs.Safe | LuaLibs.NoExport, LuaLibs.Safe, false)]
    [TestCase(LuaLibs.Safe, LuaLibs.Safe | LuaLibs.NoImport, false)]
    [TestCase(LuaLibs.Safe, LuaLibs.Safe, true)]
    public void NoExportNoImport(LuaLibs lib, LuaLibs reader, bool readable)
    {
        w.Load("a", "exports.f = function() return 1 end", new LuaPolicy { Libs = lib });
        var b = w.Load("b", "exports.r = function() return (pcall(function() return scripts.a.f end)) end", new LuaPolicy { Libs = reader });
        Assert.AreEqual(readable, b.Call<bool>("r"));
    }
}
