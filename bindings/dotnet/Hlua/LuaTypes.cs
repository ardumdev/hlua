using System;

namespace Hlua
{
    [Flags]
    public enum LuaLibs : uint
    {
        None = 0, Base = 0x1, Package = 0x2, Coroutine = 0x4, Debug = 0x8, Io = 0x10, Math = 0x20,
        Os = 0x40, String = 0x80, Table = 0x100, Utf8 = 0x200, Trusted = 0x10000,
        Safe = Base | Coroutine | Math | Os | String | Table | Utf8,
        All = 0x3FF | Trusted,
    }

    /// <summary>Limits and libraries for a script; 0 = unlimited.</summary>
    public struct LuaPolicy
    {
        public LuaLibs Libs { get; set; }
        public ulong Memory { get; set; }
        public ulong StepsPerFrame { get; set; }
        public ulong StepsPerCall { get; set; }
        public static LuaPolicy Safe => new LuaPolicy { Libs = LuaLibs.Safe };
        public static LuaPolicy Trusted => new LuaPolicy { Libs = LuaLibs.All };

        internal NativePolicy ToNative() =>
            new NativePolicy { Libs = (uint)Libs, Memory = Memory, StepsPerFrame = StepsPerFrame, StepsPerCall = StepsPerCall };
    }

    public readonly struct LuaUsage
    {
        public ulong Memory { get; }
        public ulong StepsThisFrame { get; }
        internal LuaUsage(ulong memory, ulong steps) { Memory = memory; StepsThisFrame = steps; }
    }

    public sealed class LuaException : Exception
    {
        public LuaException(string message) : base(message) { }
        public LuaException(string message, Exception inner) : base(message, inner) { }
    }
}
