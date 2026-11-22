using UnityEditor;
using UnityEditor.Build;
using UnityEditor.Build.Reporting;
using UnityEditor.SceneManagement;

// Batchmode entry: -executeMethod HluaSmokeBuild.Build -> Build/Smoke/hlua_smoke.exe (Windows x64, IL2CPP)
public static class HluaSmokeBuild
{
    public static void Build()
    {
        const string scene = "Assets/Smoke.unity";
        EditorSceneManager.SaveScene(EditorSceneManager.NewScene(NewSceneSetup.EmptyScene), scene);
        PlayerSettings.SetScriptingBackend(NamedBuildTarget.Standalone, ScriptingImplementation.IL2CPP);
        var r = BuildPipeline.BuildPlayer(new[] { scene }, "Build/Smoke/hlua_smoke.exe", BuildTarget.StandaloneWindows64, BuildOptions.None);
        EditorApplication.Exit(r.summary.result == BuildResult.Succeeded ? 0 : 1);
    }
}
