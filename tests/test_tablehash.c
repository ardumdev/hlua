/* hlua: number keys hash through a per-table seed (F8), so crafted keys can't share one chain */
#include <math.h>
#include "minitest.h"
#include "lobject.h"
#include "ltable.h"

/* longest collision chain in the table on top of the stack */
static int maxchain(lua_State *L) {
  const Table *t = (const Table *)lua_topointer(L, -1);
  int i, best = 0;
  for (i = 0; i < (int)sizenode(t); i++) {
    const Node *n = gnode(t, i);
    int len = 1;
    if (isempty(gval(n))) continue;
    while (gnext(n) != 0) { n += gnext(n); len++; }
    if (len > best) best = len;
  }
  printf("  max chain %d\n", best);
  return best;
}

static void fill(lua_State *L, int ints) {
  int i;
  lua_newtable(L);
  for (i = 1; i <= 50000; i++) {
    /* ints: multiples of 65535 = (sizenode-1)|1 at 65536 nodes; floats: differ below the 31 bits l_hashfloat kept */
    if (ints) lua_pushinteger(L, (lua_Integer)i * 65535);
    else lua_pushnumber(L, 1 + i * ldexp(1, -40));
    lua_pushboolean(L, 1);
    lua_rawset(L, -3);
  }
}

static void test_int_keys_spread(void) {
  lua_State *L = luaL_newstate();
  fill(L, 1);
  CHECK(maxchain(L) < 32);
  lua_close(L);
}

static void test_float_keys_spread(void) {
  lua_State *L = luaL_newstate();
  fill(L, 0);
  CHECK(lua_rawlen(L, -1) == 0 && maxchain(L) < 32);
  lua_close(L);
}

static void test_table_semantics(void) {
  lua_State *L = luaL_newstate();
  luaL_openlibs(L);
  CHECK(mt_dostring(L,
    "local t = {} t[1] = 'a' assert(t[1.0] == 'a') t[2^53] = 'b' assert(t[math.tointeger(2^53)] == 'b')\n"
    "t[-0.0] = 'z' assert(t[0] == 'z') t[0] = 'y' assert(t[-0.0] == 'y')\n"
    "t[0.5] = 'h' assert(t[0.5] == 'h' and t[1/2] == 'h')\n"
    "assert(not pcall(function() t[0/0] = 1 end)) assert(t[0/0] == nil)\n"
    "local u, live = {}, {}\n"
    "for i = 1, 20000 do local k = (i % 3 == 0) and i * 7919 or (i % 3 == 1) and i + 0.25 or ('s' .. i)\n"
    "  u[k] = i live[k] = true\n"
    "  if i % 5 == 0 then local d = (i % 2 == 0) and (i - 1) + 0.25 or (i - 3) * 7919 if u[d] then u[d] = nil live[d] = nil end end end\n"
    "local seen, n = {}, 0\n"
    "for k in pairs(u) do assert(live[k] and not seen[k]) seen[k] = true n = n + 1 end\n"
    "for k in pairs(live) do assert(seen[k]) end\n"
    "assert(n > 10000)\n") == LUA_OK);
  lua_close(L);
}

int main(void) {
  MT_RUN(test_int_keys_spread);
  MT_RUN(test_float_keys_spread);
  MT_RUN(test_table_semantics);
  return MT_DONE();
}
