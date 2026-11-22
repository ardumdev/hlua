#include "minitest.h"

static long total = 0;

static void budget_hook(lua_State *L, lua_Debug *ar) {
  (void)ar;
  total += 1000;
  if (total > 1000000) luaL_error(L, "budget");
}

/* runs code under a count hook (count 1000); returns pcall status, message in *msg */
static int run_hooked(const char *code, const char **msg, lua_State **out) {
  lua_State *L = luaL_newstate();
  int st;
  luaL_openlibs(L);
  total = 0;
  lua_sethook(L, budget_hook, LUA_MASKCOUNT, 1000);
  st = mt_dostring(L, code);
  *msg = st != LUA_OK ? lua_tostring(L, -1) : "";
  *out = L;
  return st;
}

static void expect_budget(const char *code) {
  const char *msg; lua_State *L;
  int st = run_hooked(code, &msg, &L);
  CHECK(st == LUA_ERRRUN);
  CHECK_CONTAINS(msg, "budget");
  lua_close(L);
}

static void test_catastrophic_pattern(void) {
  expect_budget("return (('a'):rep(30)):find(('a*'):rep(30)..'b')");
}

static void test_insert_lying_len(void) {
  expect_budget("table.insert(setmetatable({}, {__len=function() return math.maxinteger - 1 end}), 1, 0)");
}

static void test_move_huge(void) {
  expect_budget("table.move({}, 1, math.maxinteger - 1, 2)");
}

static void test_remove_lying_len(void) {
  expect_budget("table.remove(setmetatable({}, {__len=function() return math.maxinteger - 1 end}), 1)");
}

static void test_long_pattern_positions(void) {
  expect_budget("local s=('a'):rep(20000); return s:find(('a'):rep(10000)..'$')");
}

static void test_long_class(void) {
  expect_budget("return ('a'):rep(2000):find('['..('b'):rep(2000)..'a]*$x')");
}

static void test_backref(void) {
  expect_budget("return (('a'):rep(2000)..'b'):rep(50):find('(' .. ('a'):rep(2000) .. ')b%1%1%1%1%1%1%1%1%1%1%1%1c')");
}

static void test_plain_find(void) {
  expect_budget("return ('a'):rep(40000):find(('a'):rep(19999)..'b', 1, true)");
}

static void test_sort_lying_len(void) {
  expect_budget("table.sort(setmetatable({}, {__len=function() return 2^31-2 end, __index=rawlen, __newindex=rawequal}))");
}

static void test_frontier_class(void) {
  expect_budget("return ('a'):rep(2000):find('%f['..('b'):rep(2000)..']')");
}

static void test_gsub_replacement(void) {
  expect_budget("return ('a'):rep(20000):gsub('', ('%0'):rep(20000))");
}

static void test_class_at_end_of_subject(void) {
  expect_budget("return (''):find('['..('b'):rep(3000000)..']')");
}

static void test_plain_scan_no_candidates(void) {
  expect_budget("return ('a'):rep(3000000):find('b', 1, true)");
}

static void test_long_pattern_nospecials(void) {
  expect_budget("return ('x'):find(('a'):rep(3000000))");
}

static void test_concat_c_index(void) {
  expect_budget("table.concat(setmetatable({}, {__index = table.concat}), '', 1, math.maxinteger)");
}

static void test_unpack_c_index(void) {
  expect_budget("local t = setmetatable({}, {__index = rawlen}); for i = 1, 3 do table.unpack(t, 1, 500000) end");
}

/* a position capture back-reference never matches and does no work: must not charge */
static void test_position_backref_not_charged(void) {
  const char *msg; lua_State *L;
  CHECK(run_hooked("assert(('a'):find('()%1') == nil)", &msg, &L) == LUA_OK);
  lua_close(L);
}

static void test_normal_results_no_hook(void) {
  lua_State *L = luaL_newstate();
  luaL_openlibs(L);
  CHECK(mt_dostring(L,
    "assert(('hello world'):find('o w') == 5)"
    "assert(('f(a(b)c)d'):match('%b()') == '(a(b)c)')"
    "assert(('aaab'):match('a-b') == 'aaab')"
    "assert(('aaab'):match('a*') == 'aaa')"
    "assert(('abc'):gsub('%w', '%0%0') == 'aabbcc')"
    "local t = {1,2,3}; table.insert(t, 1, 0); assert(table.concat(t, ',') == '0,1,2,3')"
    "assert(table.remove(t, 1) == 0 and table.concat(t, ',') == '1,2,3')"
    "local m = table.move({1,2,3}, 1, 3, 2); assert(table.concat(m, ',') == '1,1,2,3')"
  ) == LUA_OK);
  if (lua_gettop(L) > 0) printf("%s\n", lua_tostring(L, -1));
  lua_close(L);
}

int main(void) {
  MT_RUN(test_catastrophic_pattern);
  MT_RUN(test_insert_lying_len);
  MT_RUN(test_move_huge);
  MT_RUN(test_remove_lying_len);
  MT_RUN(test_long_pattern_positions);
  MT_RUN(test_long_class);
  MT_RUN(test_backref);
  MT_RUN(test_plain_find);
  MT_RUN(test_sort_lying_len);
  MT_RUN(test_frontier_class);
  MT_RUN(test_gsub_replacement);
  MT_RUN(test_class_at_end_of_subject);
  MT_RUN(test_plain_scan_no_candidates);
  MT_RUN(test_long_pattern_nospecials);
  MT_RUN(test_concat_c_index);
  MT_RUN(test_unpack_c_index);
  MT_RUN(test_position_backref_not_charged);
  MT_RUN(test_normal_results_no_hook);
  return MT_DONE();
}
