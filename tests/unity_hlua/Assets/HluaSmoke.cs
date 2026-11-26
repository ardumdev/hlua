using System;
using Hlua;
using UnityEngine;

// IL2CPP player smoke: a registered C# callback called from Lua; the result goes to the player log.
public static class HluaSmoke
{
    [RuntimeInitializeOnLoadMethod(RuntimeInitializeLoadType.AfterSceneLoad)]
    static void Run()
    {
        if (Application.isEditor) return;
        // The Test Framework's player loads UnityEngine.TestRunner (it gets no -runTests); quitting would kill the run.
        var underTests = Array.Exists(AppDomain.CurrentDomain.GetAssemblies(), a => a.GetName().Name == "UnityEngine.TestRunner");
        var ok = false;
        try
        {
            using (var w = new LuaWorld())
            {
                w.Register("twice", (Func<int, int>)(x => x * 2));
                var s = w.Load("smoke", "exports.f = function() return twice(21) end", LuaPolicy.Safe);
                ok = s.Call<int>("f") == 42;
            }
        }
        catch (Exception e) { Debug.LogException(e); }
        Debug.Log(ok ? "hlua-unity: ok" : "hlua-unity: FAILED");
        if (!underTests) Application.Quit(ok ? 0 : 1);
    }
}
