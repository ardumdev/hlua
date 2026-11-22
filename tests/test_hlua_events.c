/* test_hlua_events.c — subscribe/unsubscribe through exports: functions passed between scripts run in their owner */
#include <stdlib.h>
#include <string.h>
#include "minitest.h"
#include "hlua.h"

static const char *SHOP =
  "local handlers = {}\n"
  "function exports.subscribe(fn) handlers[#handlers + 1] = fn end\n"
  "function exports.unsubscribe(fn)\n"
  "  for i, h in ipairs(handlers) do if h == fn then table.remove(handlers, i) return end end\n"
  "end\n"
  "function exports.count() return #handlers end\n"
  "function exports.peek() return last end\n"
  "function exports.buy(playerId, itemId)\n"
  "  for i = #handlers, 1, -1 do\n"
  "    local ok, err = pcall(handlers[i], playerId, itemId)\n"
  "    if not ok and tostring(err):find('script was unloaded', 1, true) then table.remove(handlers, i) end\n"
  "  end\n"
  "  return 'bought'\n"
  "end\n";

/* each subscriber records what it got in its own global 'last' */
static const char *SUB =
  "function exports.on(p, i) last = p .. ':' .. i end\n"
  "function exports.last() return last end\n"
  "scripts.shop.subscribe(exports.on)\n";

static hlua_World *w;
static hlua_Script shop;

static hlua_Script load(const char *name, const char *code) {
  hlua_Script s = hlua_load(w, name, code, strlen(code), NULL);
  if (!s) printf("load %s: %s\n", name, hlua_lasterror(w));
  return s;
}

static void fresh(void) {
  if (w) hlua_world_free(w);
  w = hlua_world_new();
  shop = load("shop", SHOP);
}

static hlua_Value str(const char *s) { hlua_Value v = {HLUA_STRING}; v.str = s; v.len = strlen(s); return v; }

/* calls an export, copies a string/integer result into buf ("" for none) */
static int call(hlua_Script s, const char *name, char *buf, const hlua_Value *args, int n) {
  hlua_Value out[1];
  int32_t nout = 0;
  int st = hlua_call(w, s, name, args, n, out, 1, &nout);
  buf[0] = 0;
  if (st == HLUA_OK && nout == 1 && out[0].type == HLUA_STRING) { memcpy(buf, out[0].str, out[0].len); buf[out[0].len] = 0; }
  if (st == HLUA_OK && nout == 1 && out[0].type == HLUA_INTEGER) sprintf(buf, "%d", (int)out[0].integer);
  return st;
}

static int buy(void) {
  hlua_Value a[2] = {str("ann"), str("sword")};
  char b[64];
  return call(shop, "buy", b, a, 2);
}

static void expect(hlua_Script s, const char *name, const char *want) {
  char b[256];
  CHECK(call(s, name, b, NULL, 0) == HLUA_OK);
  CHECK_STR(b, want);
}

static void test_subscriber_receives(void) {
  hlua_Script q;
  fresh();
  q = load("quests", SUB);
  CHECK(q != 0);
  expect(q, "last", "");
  CHECK(buy() == HLUA_OK);
  expect(q, "last", "ann:sword");
}

static void test_two_subscribers(void) {
  hlua_Script a, b;
  fresh();
  a = load("a", SUB);
  b = load("b", SUB);
  CHECK(buy() == HLUA_OK);
  expect(a, "last", "ann:sword");
  expect(b, "last", "ann:sword");
  expect(shop, "count", "2");
}

static void test_unsubscribe_identity(void) {
  hlua_Script q;
  fresh();
  q = load("quests", SUB);
  expect(shop, "count", "1");
  q = load("q2", "function exports.on() end\n"
                 "scripts.shop.subscribe(exports.on)\n"
                 "function exports.off() scripts.shop.unsubscribe(exports.on) end\n");
  expect(shop, "count", "2");
  { char b[8]; CHECK(call(q, "off", b, NULL, 0) == HLUA_OK); }
  expect(shop, "count", "1");  /* the same function matches the stored proxy */
}

static void test_handler_error_isolated(void) {
  hlua_Script bad, q;
  fresh();
  q = load("quests", SUB);
  bad = load("bad", "function exports.on() error('boom') end\n"
                    "scripts.shop.subscribe(exports.on)\n");  /* called first: handlers run last to first */
  CHECK(q && bad);
  CHECK(buy() == HLUA_OK);
  expect(q, "last", "ann:sword");
  expect(shop, "count", "2");  /* an erroring handler stays subscribed */
}

static void test_unloaded_dropped(void) {
  hlua_Script q, r;
  fresh();
  q = load("quests", SUB);
  r = load("other", SUB);
  expect(shop, "count", "2");
  CHECK(hlua_unload(w, q) == HLUA_OK);
  CHECK(buy() == HLUA_OK);
  expect(shop, "count", "1");
  CHECK(buy() == HLUA_OK);
  expect(r, "last", "ann:sword");
}

static void test_runs_in_own_script(void) {
  hlua_Script q;
  fresh();
  q = load("quests", SUB);
  CHECK(buy() == HLUA_OK);
  expect(q, "last", "ann:sword");
  expect(shop, "peek", "");  /* shop's global 'last' is untouched */
}

int main(void) {
  MT_RUN(test_subscriber_receives);
  MT_RUN(test_two_subscribers);
  MT_RUN(test_unsubscribe_identity);
  MT_RUN(test_handler_error_isolated);
  MT_RUN(test_unloaded_dropped);
  MT_RUN(test_runs_in_own_script);
  if (w) hlua_world_free(w);
  return MT_DONE();
}
