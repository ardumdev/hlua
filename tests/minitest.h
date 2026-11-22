#ifndef MINITEST_H
#define MINITEST_H
#include <stdio.h>
#include <string.h>
#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"

static int mt_failures = 0;

#define CHECK(cond) do { if (!(cond)) { mt_failures++; \
  printf("%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_STR(a, b) do { const char *mt_a = (a), *mt_b = (b); \
  if (!mt_a || !mt_b || strcmp(mt_a, mt_b) != 0) { mt_failures++; \
  printf("%s:%d: CHECK_STR failed: \"%s\" vs \"%s\"\n", __FILE__, __LINE__, \
  mt_a ? mt_a : "(null)", mt_b ? mt_b : "(null)"); } } while (0)
#define CHECK_CONTAINS(h, n) do { const char *mt_h = (h), *mt_n = (n); \
  if (!mt_h || !mt_n || !strstr(mt_h, mt_n)) { mt_failures++; \
  printf("%s:%d: CHECK_CONTAINS failed: \"%s\" not in \"%s\"\n", __FILE__, __LINE__, \
  mt_n ? mt_n : "(null)", mt_h ? mt_h : "(null)"); } } while (0)
#define MT_RUN(fn) do { printf("RUN %s\n", #fn); fn(); } while (0)
#define MT_DONE() (printf("%s (%d failures)\n", mt_failures ? "FAIL" : "OK", mt_failures), mt_failures ? 1 : 0)

static int mt_dostring(lua_State *L, const char *code) {
  int st = luaL_loadstring(L, code);
  return st != LUA_OK ? st : lua_pcall(L, 0, 0, 0);
}
#endif
