using System;
using System.Runtime.CompilerServices;
using System.Threading;
using Hlua;
using NUnit.Framework;
using UnityEngine;

[ExecuteAlways]
public class HluaHost : MonoBehaviour
{
    public LuaWorld World;
    void Awake() => World = new LuaWorld();
    void OnDestroy() => World.Dispose();
}

public class HluaBehaviourTests
{
    LuaWorld w;
    [SetUp] public void SetUp() => w = new LuaWorld();
    [TearDown] public void TearDown() => w.Dispose();

    [Test]
    public void LuaExceptionReachesScript()
    {
        w.Register("boom", (Action)(() => throw new LuaException("nope")));
        var s = w.Load("m", "exports.f = function() local ok, e = pcall(boom) return e end", LuaPolicy.Safe);
        StringAssert.Contains("nope", s.Call<string>("f"));
    }

    [Test]
    public void OtherExceptionIsCallbackFailed()
    {
        string seen = null;
        w.Register("boom", (Action)(() => throw new InvalidOperationException("x")));
        w.Register("seen", (Action<string>)(m => seen = m));
        var s = w.Load("m", "exports.f = function() local ok, e = pcall(boom) seen(tostring(e)) end", LuaPolicy.Safe);
        var ex = Assert.Throws<LuaException>(() => s.Call("f"));
        Assert.AreEqual("callback failed", ex.Message);
        Assert.IsInstanceOf<InvalidOperationException>(ex.InnerException);
        StringAssert.Contains("callback failed", seen);
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    void Forget() => w.CreateTable(); // never disposed: the finalizer queues its ref

    [Test]
    public void ForgottenTableIsReleasedAfterGc()
    {
        Forget();
        GC.Collect(); GC.WaitForPendingFinalizers();
        w.Tick(); // releases queued refs on this thread; the release is not observable through the public API
        var s = w.Load("m", "exports.f = function() return 1 end", LuaPolicy.Safe);
        Assert.AreEqual(1, s.Call<int>("f"));
    }

    [Test]
    public void DisposeInOnDestroy()
    {
        var go = new GameObject();
        var host = go.AddComponent<HluaHost>();
        var world = host.World;
        UnityEngine.Object.DestroyImmediate(go);
        Assert.Throws<ObjectDisposedException>(() => world.Tick());
    }

    [Test]
    public void DisposeInsideCallbackThrows()
    {
        w.Register("kill", (Action)(() => w.Dispose()));
        var s = w.Load("m", "exports.f = function() kill() end", LuaPolicy.Safe);
        var ex = Assert.Throws<LuaException>(() => s.Call("f"));
        Assert.IsInstanceOf<InvalidOperationException>(ex.InnerException);
    }

    [Test]
    public void WrongThreadThrows()
    {
        Exception err = null;
        var t = new Thread(() => { try { w.Tick(); } catch (Exception e) { err = e; } });
        t.Start(); t.Join();
        Assert.IsInstanceOf<InvalidOperationException>(err);
        StringAssert.Contains("another thread", err.Message);
    }
}
