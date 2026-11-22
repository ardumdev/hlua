using Hlua;

var w = new LuaWorld();
var s = w.Load("main", "exports.add = function(a, b) return a + b end", LuaPolicy.Safe);
var r = s.Call<int>("add", 1, 2);
if (r != 3) { Console.Error.WriteLine("FAIL: add returned " + r); return 1; }
return 0;
