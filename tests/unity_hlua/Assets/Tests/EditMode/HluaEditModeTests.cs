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
    public void ResolverLoadsScript()
    {
        w.Resolver = n => n == "lib" ? ("exports.f = function() return 7 end", LuaPolicy.Safe) : null;
        var s = w.Load("m", "exports.g = function() return scripts.lib.f() end", LuaPolicy.Safe);
        Assert.AreEqual(7, s.Call<int>("g"));
    }
}
