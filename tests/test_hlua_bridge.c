/* test_hlua_bridge.c — white-box tests for hb_copy / hb_copyerror */
#include <stdlib.h>
#include "minitest.h"
#include "hlua_int.h"

static int copy_f(lua_State *to) {
  hb_copy(NULL, (lua_State *)lua_touserdata(to, 1), (int)lua_tointeger(to, 2), to);
  return 1;
}

/* copies global 'name' of 'from' into global 'c' of 'to'; returns pcall status,
   error message (if any) left in errbuf */
static char errbuf[256];
static int copyglobal(lua_State *from, const char *name, lua_State *to) {
  int top = lua_gettop(from), st;
  lua_getglobal(from, name);
  lua_pushcfunction(to, copy_f);
  lua_pushlightuserdata(to, from);
  lua_pushinteger(to, lua_gettop(from));
  st = lua_pcall(to, 2, 1, 0);
  errbuf[0] = 0;
  if (st == LUA_OK) lua_setglobal(to, "c");
  else { snprintf(errbuf, sizeof errbuf, "%s", lua_tostring(to, -1)); lua_pop(to, 1); }
  lua_settop(from, top);  /* a failed copy may leave items on 'from' */
  return st;
}

static lua_State *A, *B;
static void fresh(void) {
  if (A) { lua_close(A); lua_close(B); }
  A = luaL_newstate(); luaL_openlibs(A);
  B = luaL_newstate(); luaL_openlibs(B);
}
static int run(lua_State *L, const char *code) {
  int st = mt_dostring(L, code);
  if (st != LUA_OK) { printf("lua error: %s\n", lua_tostring(L, -1)); lua_pop(L, 1); }
  return st;
}

static void test_scalars(void) {
  fresh();
  run(A, "v = {i = 3, f = 3.0, b = true, s = 'a\\0b', x = -0.5}");
  CHECK(copyglobal(A, "v", B) == LUA_OK);
  CHECK(run(B, "assert(math.type(c.i) == 'integer' and c.i == 3)\n"
               "assert(math.type(c.f) == 'float' and c.f == 3.0)\n"
               "assert(c.b == true and c.x == -0.5)\n"
               "assert(#c.s == 3 and c.s == 'a\\0b')") == LUA_OK);
  run(A, "n = nil; s = 'x\\0y'");
  CHECK(copyglobal(A, "n", B) == LUA_OK);
  CHECK(run(B, "assert(c == nil)") == LUA_OK);
  CHECK(copyglobal(A, "s", B) == LUA_OK);
  CHECK(run(B, "assert(c == 'x\\0y')") == LUA_OK);
}

static void test_tables(void) {
  fresh();
  run(A, "local sub = {1, 2}\n"
         "t = {a = {b = {c = 'deep'}}, p = sub, q = sub}\n"
         "t.self = t\n"
         "t[{k = 1}] = 'tablekey'; t[10] = 'ten'");
  CHECK(copyglobal(A, "t", B) == LUA_OK);
  CHECK(run(B, "assert(c.a.b.c == 'deep')\n"
               "assert(c.self == c)\n"
               "assert(c.p == c.q and c.p[2] == 2)\n"
               "assert(c[10] == 'ten')\n"
               "local found\n"
               "for k, v in next, c do if type(k) == 'table' then found = k.k == 1 and v == 'tablekey' end end\n"
               "assert(found)") == LUA_OK);
}

static void test_metamethods_not_called(void) {
  fresh();
  run(A, "n = 0\n"
         "local function bad() n = n + 1; error('called') end\n"
         "t = setmetatable({a = 1, sub = setmetatable({}, {__index = bad})},\n"
         "  {__index = bad, __len = bad, __pairs = bad, __newindex = bad})");
  CHECK(copyglobal(A, "t", B) == LUA_OK);
  CHECK(run(B, "assert(getmetatable(c) == nil and getmetatable(c.sub) == nil)\n"
               "assert(c.a == 1 and c.zzz == nil)") == LUA_OK);
  CHECK(run(A, "assert(n == 0)") == LUA_OK);
}

static void test_unsupported(void) {
  static int x;
  fresh();
  run(A, "co = coroutine.create(print); ud = io.stdout; tk = {[co] = 1}");
  CHECK(copyglobal(A, "co", B) != LUA_OK);
  CHECK_CONTAINS(errbuf, "hlua: cannot pass a thread value");
  CHECK(copyglobal(A, "ud", B) != LUA_OK);
  CHECK_CONTAINS(errbuf, "hlua: cannot pass a userdata value");
  lua_pushlightuserdata(A, &x); lua_setglobal(A, "lud");
  CHECK(copyglobal(A, "lud", B) != LUA_OK);
  CHECK_CONTAINS(errbuf, "hlua: cannot pass a userdata value");
  CHECK(copyglobal(A, "tk", B) != LUA_OK);
  CHECK_CONTAINS(errbuf, "hlua: cannot pass a thread value");
  CHECK(lua_gettop(A) == 0);
}

static void test_nesting(void) {
  fresh();
  run(A, "local function nest(n) local t = {} for i = 2, n do t = {t} end return t end\n"
         "ok = nest(100); bad = nest(101)");
  CHECK(copyglobal(A, "ok", B) == LUA_OK);
  CHECK(copyglobal(A, "bad", B) != LUA_OK);
  CHECK_CONTAINS(errbuf, "hlua: table nesting too deep");
}

/* counts bytes newly allocated (growth only) in a state */
static size_t allocated;
static void *count_alloc(void *ud, void *p, size_t osize, size_t nsize) {
  (void)ud;
  if (nsize == 0) { free(p); return NULL; }
  if (p == NULL) osize = 0;
  if (nsize > osize) allocated += nsize - osize;
  return realloc(p, nsize);
}

/* security fix: a long string referenced many times is copied once, not per reference */
static void test_long_string_not_amplified(void) {
  lua_State *T = lua_newstate(count_alloc, NULL, 0);
  luaL_openlibs(T);
  fresh();
  run(A, "local s = string.rep('x', 100000); t = {} for i = 1, 1000 do t[i] = s end");
  allocated = 0;
  CHECK(copyglobal(A, "t", T) == LUA_OK);
  CHECK(allocated < 2 * 100000 + 100000);  /* ~1 string + tables, not 1000 strings (100 MB) */
  CHECK(run(T, "assert(#c == 1000 and #c[1] == 100000 and c[1] == c[1000])") == LUA_OK);
  lua_close(T);
}

static const char *copyerr(const char *code) {
  static char buf[256];
  lua_State *E = luaL_newstate(), *T = luaL_newstate();
  luaL_openlibs(E);
  run(E, code);
  lua_getglobal(E, "e");
  hb_copyerror(E, -1, T);
  snprintf(buf, sizeof buf, "%s", lua_type(T, -1) == LUA_TSTRING ? lua_tostring(T, -1) : "(not a string)");
  lua_getglobal(E, "n");
  if (lua_tointeger(E, -1) != 0) snprintf(buf, sizeof buf, "__tostring was called");
  lua_close(E); lua_close(T);
  return buf;
}

static void test_copyerror(void) {
  CHECK_STR(copyerr("e = 'boom'"), "boom");
  CHECK_STR(copyerr("e = 42"), "42");
  CHECK_STR(copyerr("e = 1.5"), "1.5");
  CHECK_STR(copyerr("n = 0; e = setmetatable({}, {__tostring = function() n = n + 1 return 'x' end})"),
            "(error object is a table value)");
  CHECK_STR(copyerr("e = nil"), "(error object is a nil value)");
}

int main(void) {
  MT_RUN(test_scalars);
  MT_RUN(test_tables);
  MT_RUN(test_metamethods_not_called);
  MT_RUN(test_unsupported);
  MT_RUN(test_nesting);
  MT_RUN(test_copyerror);
  MT_RUN(test_long_string_not_amplified);
  lua_close(A); lua_close(B);
  return MT_DONE();
}
