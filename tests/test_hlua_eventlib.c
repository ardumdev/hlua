/* test_hlua_eventlib.c — built-in events: subscribe/unsubscribe globals (HLUA_LIB_EVENTS) and hlua_fire */
#include <stdlib.h>
#include <string.h>
#include "minitest.h"
#include "hlua.h"

static hlua_World *w;
static char rec[512];   /* what the rec(tag) callback saw, "tag;" each */
static char nesterr[256];
static int refires;
static hlua_Script victim;  /* the script kill() unloads */

static int cb_rec(void *ud, hlua_World *cw, hlua_Script caller, const hlua_Value *args, int32_t nargs,
                  hlua_Value *out, int32_t maxout, int32_t *nout) {
  (void)ud; (void)cw; (void)caller; (void)out; (void)maxout;
  *nout = 0;
  if (nargs >= 1 && args[0].type == HLUA_STRING && strlen(rec) + args[0].len + 2 < sizeof rec) {
    strncat(rec, args[0].str, args[0].len);
    strcat(rec, ";");
  }
  return HLUA_OK;
}

/* fires "deep" again from inside a handler; keeps the first failure's text */
static int cb_refire(void *ud, hlua_World *cw, hlua_Script caller, const hlua_Value *args, int32_t nargs,
                     hlua_Value *out, int32_t maxout, int32_t *nout) {
  (void)ud; (void)caller; (void)args; (void)nargs; (void)out; (void)maxout;
  *nout = 0;
  refires++;
  if (hlua_fire(cw, "deep", 0, NULL, 0, NULL, NULL) != HLUA_OK && !nesterr[0])
    snprintf(nesterr, sizeof nesterr, "%s", hlua_lasterror(cw));
  return HLUA_OK;
}

static int cb_kill(void *ud, hlua_World *cw, hlua_Script caller, const hlua_Value *args, int32_t nargs,
                   hlua_Value *out, int32_t maxout, int32_t *nout) {
  (void)ud; (void)caller; (void)args; (void)nargs; (void)out; (void)maxout;
  *nout = 0;
  return hlua_unload(cw, victim) == HLUA_OK ? HLUA_OK : HLUA_ERROR;
}

static void fresh(void) {
  if (w) hlua_world_free(w);
  w = hlua_world_new();
  rec[0] = 0;
  nesterr[0] = 0;
  refires = 0;
  hlua_register(w, 0, "rec", cb_rec, NULL);
  hlua_register(w, 0, "refire", cb_refire, NULL);
  hlua_register(w, 0, "kill", cb_kill, NULL);
}

static hlua_Script loadp(const char *name, const char *code, uint32_t libs, uint64_t steps_per_call) {
  hlua_Policy p = {0, 0, 0, 0};
  hlua_Script s;
  p.libs = libs;
  p.steps_per_call = steps_per_call;
  s = hlua_load(w, name, code, strlen(code), &p);
  if (!s) printf("load %s: %s\n", name, hlua_lasterror(w));
  return s;
}

static hlua_Script load(const char *name, const char *code) { return loadp(name, code, HLUA_LIBS_SAFE, 0); }

/* string result of export name of s, "" for none */
static const char *str(hlua_Script s, const char *name) {
  static char buf[256];
  hlua_Value out[1];
  int32_t nout = 0;
  buf[0] = 0;
  if (hlua_call(w, s, name, NULL, 0, out, 1, &nout) == HLUA_OK && nout == 1 && out[0].type == HLUA_STRING) {
    memcpy(buf, out[0].str, out[0].len);
    buf[out[0].len] = 0;
  }
  return buf;
}

static int fire(const char *event, hlua_Ref fields, int32_t *cancelled, int32_t *failed) {
  return hlua_fire(w, event, fields, NULL, 0, cancelled, failed);
}

static void test_globals_by_policy(void) {
  static const char *HAS = "function exports.has() return type(subscribe) .. ',' .. type(unsubscribe) end\n";
  hlua_Script safe, none, all;
  int32_t cancelled = -1, failed = -1;
  fresh();
  safe = load("safe", HAS);
  none = loadp("none", HAS, HLUA_LIBS_SAFE & ~HLUA_LIB_EVENTS, 0);
  all = loadp("all", HAS, HLUA_LIBS_ALL, 0);
  CHECK(HLUA_LIBS_SAFE == 0x7E5);
  CHECK(HLUA_LIBS_ALL == 0x107FF);
  CHECK_STR(str(safe, "has"), "function,function");
  CHECK_STR(str(none, "has"), "nil,nil");
  CHECK_STR(str(all, "has"), "function,function");
  CHECK(fire("e", 0, &cancelled, &failed) == HLUA_OK);
  CHECK(cancelled == 0 && failed == 0);
}

static void test_order_source_and_copy(void) {
  hlua_Script a, b;
  hlua_Ref t;
  hlua_Value k = {HLUA_STRING}, v = {HLUA_INTEGER};
  int32_t cancelled = -1, failed = -1;
  fresh();
  b = load("b", "subscribe('hit', function(e, src) rec('b1:' .. src .. ':' .. e.n) end)\n");
  a = load("a", "subscribe('hit', function(e, src) rec('a1:' .. src .. ':' .. e.n); e.n = 99 end)\n"
                "subscribe('hit', function(e, src) rec('a2:' .. e.n) end)\n"
                "subscribe('other', function() rec('other') end)\n");
  CHECK(a && b);
  t = hlua_table_new(w);
  k.str = "n"; k.len = 1;
  v.integer = 5;
  CHECK(hlua_table_set(w, t, &k, &v) == HLUA_OK);
  CHECK(fire("hit", t, &cancelled, &failed) == HLUA_OK);
  CHECK_STR(rec, "b1:host:5;a1:host:5;a2:5;");  /* load order, then subscription order; each gets a fresh copy */
  CHECK(cancelled == 0 && failed == 0);
  CHECK(hlua_table_get(w, t, &k, &v) == HLUA_OK);
  CHECK(v.type == HLUA_INTEGER && v.integer == 5);  /* the handler's e.n = 99 stayed in its copy */
  hlua_release(w, t);
}

static void test_false_cancels(void) {
  int32_t cancelled = -1, failed = -1;
  fresh();
  load("a", "subscribe('e', function() rec('a1') return 0 end)\n"
            "subscribe('e', function() rec('a2') return nil, false end)\n"
            "subscribe('e', function() rec('a3') return 'x' end)\n");
  load("b", "subscribe('e', function() rec('b') return false end)\n");
  load("c", "subscribe('e', function() rec('c') end)\n");
  CHECK(fire("e", 0, &cancelled, &failed) == HLUA_OK);
  CHECK_STR(rec, "a1;a2;a3;b;");
  CHECK(cancelled == 1 && failed == 0);
}

static void test_errors_isolated(void) {
  hlua_Script loop;
  uint64_t mem, steps = 0, hsteps = 1;
  int32_t cancelled = -1, failed = -1;
  fresh();
  load("bad", "subscribe('e', function() error('boom') end)\n");
  loop = loadp("loop", "subscribe('e', function() while true do end end)\n", HLUA_LIBS_SAFE, 10000);
  load("good", "subscribe('e', function() rec('good') end)\n");
  CHECK(fire("e", 0, &cancelled, &failed) == HLUA_OK);
  CHECK_STR(rec, "good;");
  CHECK(cancelled == 0 && failed == 2);
  CHECK(hlua_usage(w, loop, &mem, &steps) == HLUA_OK);
  CHECK(steps >= 10000);  /* the looping script paid its own budget */
  CHECK(hlua_usage(w, 0, &mem, &hsteps) == HLUA_OK);
  CHECK(hsteps == 0);
}

static void test_unsubscribe_and_duplicates(void) {
  hlua_Script s;
  fresh();
  s = load("s", "local function h() rec('h') end\n"
                "subscribe('e', h)\n"
                "subscribe('e', h)\n"
                "function exports.off() return tostring(unsubscribe('e', h)) .. ',' .. tostring(unsubscribe('e', h)) end\n");
  CHECK(fire("e", 0, NULL, NULL) == HLUA_OK);
  CHECK_STR(rec, "h;");  /* subscribed twice, runs once */
  CHECK_STR(str(s, "off"), "true,false");
  rec[0] = 0;
  CHECK(fire("e", 0, NULL, NULL) == HLUA_OK);
  CHECK_STR(rec, "");
}

static void test_unloaded_skipped(void) {
  hlua_Script a;
  fresh();
  a = load("a", "subscribe('e', function() rec('a') end)\n");
  load("b", "subscribe('e', function() rec('b') end)\n");
  CHECK(hlua_unload(w, a) == HLUA_OK);
  CHECK(fire("e", 0, NULL, NULL) == HLUA_OK);
  CHECK_STR(rec, "b;");
}

static void test_own_functions_only(void) {
  hlua_Script s;
  int32_t failed = -1;
  fresh();
  load("x", "function exports.f() rec('x') end\n");
  s = load("s", "function exports.proxy() return select(2, pcall(subscribe, 'e', scripts.x.f)) end\n"
                "function exports.host() return select(2, pcall(subscribe, 'e', rec)) end\n");
  CHECK_CONTAINS(str(s, "proxy"), "hlua: subscribe(event, handler) expects a function of this script");
  CHECK_CONTAINS(str(s, "host"), "hlua: subscribe(event, handler) expects a function of this script");
  CHECK(fire("e", 0, NULL, &failed) == HLUA_OK);
  CHECK_STR(rec, "");  /* neither got subscribed */
  CHECK(failed == 0);
}

static void test_unload_mid_fire(void) {
  int32_t cancelled = -1, failed = -1;
  fresh();
  load("a", "subscribe('e', function() rec('a1') kill() end)\n"
            "subscribe('e', function() rec('a2') end)\n");
  victim = load("b", "subscribe('e', function() rec('b') end)\n");
  load("c", "subscribe('e', function() rec('c') end)\n");
  CHECK(fire("e", 0, &cancelled, &failed) == HLUA_OK);
  CHECK_STR(rec, "a1;a2;c;");  /* b went during a's first handler: skipped, the rest still run */
  CHECK(cancelled == 0 && failed == 0);
  CHECK(hlua_script(w, "b") == 0);
}

static hlua_Script loadpol(const char *name, const char *code, uint64_t memory, uint64_t steps_per_frame) {
  hlua_Policy p = {0, 0, 0, 0};
  hlua_Script s;
  p.libs = HLUA_LIBS_SAFE;
  p.memory = memory;
  p.steps_per_frame = steps_per_frame;
  s = hlua_load(w, name, code, strlen(code), &p);
  if (!s) printf("load %s: %s\n", name, hlua_lasterror(w));
  return s;
}

static void test_full_subscriber_isolated(void) {
  hlua_Script evil;
  int32_t cancelled = -1, failed = -1;
  fresh();
  evil = loadpol("evil", "for i = 1, 60 do subscribe('e', function() end) end\n"
                         "function exports.fill() pcall(function() while true do keep = {keep} end end) end\n", 256 * 1024, 0);
  load("guard", "subscribe('e', function() rec('guard') return false end)\n");
  CHECK(evil != 0);
  CHECK(hlua_call(w, evil, "fill", NULL, 0, NULL, 0, NULL) == HLUA_OK);
  CHECK(fire("e", 0, &cancelled, &failed) == HLUA_OK);  /* evil's list can't be copied: its failure, not the fire's */
  CHECK_STR(rec, "guard;");
  CHECK(cancelled == 1 && failed == 1);
}

static void test_subscription_limit(void) {
  hlua_Script s;
  fresh();
  s = load("s", "local hs = {}\n"
                "for i = 1, 64 do hs[i] = function() end; subscribe('e', hs[i]) end\n"
                "function exports.more() return select(2, pcall(subscribe, 'e', function() end)) end\n"
                "function exports.again() subscribe('e', hs[1]); subscribe('f', hs[1]); return 'ok' end\n");
  CHECK_CONTAINS(str(s, "more"), "hlua: too many subscriptions");
  CHECK_STR(str(s, "again"), "ok");  /* a duplicate is still a no-op; the limit is per event */
}

static void test_exhausted_stops_list(void) {
  int32_t failed = -1;
  fresh();
  loadpol("x", "for i = 1, 10 do subscribe('e', function() rec('x') while true do end end) end\n", 0, 10000);
  load("good", "subscribe('e', function() rec('good') end)\n");
  CHECK(fire("e", 0, NULL, &failed) == HLUA_OK);
  CHECK_STR(rec, "x;good;");
  CHECK(failed == 1);  /* the first handler used the frame budget up; the other nine are never entered */
  CHECK(fire("e", 0, NULL, &failed) == HLUA_OK);
  CHECK_STR(rec, "x;good;good;");
  CHECK(failed == 0);  /* still exhausted: skipped before its list is fetched */
}

static const char *const AMOUNT[] = {"amount"};

/* a host table {amount = n} */
static hlua_Ref amount_table(lua_Integer n) {
  hlua_Ref t = hlua_table_new(w);
  hlua_Value k = {HLUA_STRING}, v = {HLUA_INTEGER};
  k.str = "amount"; k.len = 6;
  v.integer = n;
  CHECK(hlua_table_set(w, t, &k, &v) == HLUA_OK);
  return t;
}

static hlua_Value amount_of(hlua_Ref t) {
  hlua_Value k = {HLUA_STRING}, v = {HLUA_NIL};
  k.str = "amount"; k.len = 6;
  CHECK(hlua_table_get(w, t, &k, &v) == HLUA_OK);
  return v;
}

static void test_event_set_writable(void) {
  hlua_Ref t;
  hlua_Value v;
  int32_t cancelled = -1, failed = -1;
  fresh();
  load("a", "subscribe('dmg', function(e) rec('a:' .. e.amount); rec('ret:' .. event_set('amount', e.amount // 2)) end)\n");
  load("b", "subscribe('dmg', function(e) rec('b:' .. e.amount) end)\n");
  t = amount_table(10);
  CHECK(hlua_fire(w, "dmg", t, AMOUNT, 1, &cancelled, &failed) == HLUA_OK);
  CHECK_STR(rec, "a:10;ret:5;b:5;");  /* a later handler sees the change */
  CHECK(cancelled == 0 && failed == 0);
  v = amount_of(t);
  CHECK(v.type == HLUA_INTEGER && v.integer == 5);  /* the host table holds the final value */
  hlua_release(w, t);
}

static void test_event_set_float_into_integer(void) {
  hlua_Ref t;
  hlua_Value v;
  int32_t failed = -1;
  fresh();
  load("a", "subscribe('dmg', function(e) event_set('amount', 2.5) end)\n");
  t = amount_table(10);
  CHECK(hlua_fire(w, "dmg", t, AMOUNT, 1, NULL, &failed) == HLUA_OK);
  CHECK(failed == 0);
  v = amount_of(t);
  CHECK(v.type == HLUA_NUMBER && v.number == 2.5);
  hlua_release(w, t);
}

/* event_set's copy into the host state is billed to the handler's script: steps grow with the value's size */
static void test_event_set_charged(void) {
  static const char *const V[] = {"v"};
  hlua_Script s;
  hlua_Ref t;
  hlua_Value k = {HLUA_STRING}, v = {HLUA_STRING};
  uint64_t s0, s1, s2;
  int32_t failed = -1;
  fresh();
  s = load("a", "local small, big = 'x', string.rep('x', 1 << 20)\n"
                "subscribe('ev', function(e) event_set('v', e.amount == 1 and big or small) end)\n");
  t = amount_table(0);
  k.str = "v"; k.len = 1;
  v.str = ""; v.len = 0;
  CHECK(hlua_table_set(w, t, &k, &v) == HLUA_OK);
  CHECK(hlua_usage(w, s, NULL, &s0) == HLUA_OK);
  CHECK(hlua_fire(w, "ev", t, V, 1, NULL, &failed) == HLUA_OK && failed == 0);
  CHECK(hlua_usage(w, s, NULL, &s1) == HLUA_OK);
  hlua_release(w, t);
  t = amount_table(1);
  CHECK(hlua_table_set(w, t, &k, &v) == HLUA_OK);
  CHECK(hlua_fire(w, "ev", t, V, 1, NULL, &failed) == HLUA_OK && failed == 0);
  CHECK(hlua_usage(w, s, NULL, &s2) == HLUA_OK);
  CHECK(s2 - s1 >= s1 - s0 + (1 << 20) / 128);  /* 1 step per 64 bytes copied; unbilled it adds ~0 */
  hlua_release(w, t);
}

/* steps a script pays for fire('x', fields with a 256 KiB string) to n of its own no-op handlers */
static uint64_t fire_cost(int n) {
  char code[512];
  hlua_Script s;
  uint64_t s0, s1;
  fresh();
  snprintf(code, sizeof code, "big = {s = string.rep('x', 1 << 18)}\n"
                              "for i = 1, %d do subscribe('x', function() end) end\n"
                              "function exports.go() fire('x', big) end\n", n);
  s = load("f", code);
  CHECK(hlua_usage(w, s, NULL, &s0) == HLUA_OK);
  CHECK(hlua_call(w, s, "go", NULL, 0, NULL, 0, NULL) == HLUA_OK);
  CHECK(hlua_usage(w, s, NULL, &s1) == HLUA_OK);
  return s1 - s0;
}

static void test_script_fire_charged(void) {
  uint64_t one = fire_cost(1), nine = fire_cost(9);
  CHECK(nine - one >= 8 * (1 << 18) / 128);  /* 1 step per 64 bytes per handler copy; unbilled it adds ~0 */
}

/* steps script f pays to fire 'x' at 64 handlers of script b that return 'ret' */
static uint64_t result_cost(const char *ret) {
  char code[512];
  hlua_Script f;
  uint64_t s0, s1;
  int32_t failed = -1;
  fresh();
  f = load("f", "function exports.go() local ok, _, n = fire('x', {a = 1}) return ok and n end\n");
  snprintf(code, sizeof code, "local big = {s = string.rep('x', 1 << 16)}\n"
                              "for i = 1, 64 do subscribe('x', function() return %s end) end\n", ret);
  load("b", code);
  CHECK(hlua_usage(w, f, NULL, &s0) == HLUA_OK);
  CHECK(hlua_call(w, f, "go", NULL, 0, NULL, 0, NULL) == HLUA_OK);
  CHECK(hlua_usage(w, f, NULL, &s1) == HLUA_OK);
  CHECK(hlua_fire(w, "x", 0, NULL, 0, NULL, &failed) == HLUA_OK && failed == 0);  /* host fires reduce results too */
  return s1 - s0;
}

/* a subscriber's results never cross into the host state: only "is it exactly false" does */
static void test_handler_results_not_copied(void) {
  uint64_t none = result_cost(""), big = result_cost("big, big, big");
  CHECK(big <= none + 64);  /* copied, it would add ~1 step per 64 bytes: 64 x 1024 */
}

static char bigstr[1 << 16];
static hlua_Ref hostbig;  /* fields of the host fire cb_hostfire runs */

static int cb_big(void *ud, hlua_World *cw, hlua_Script caller, const hlua_Value *args, int32_t nargs,
                  hlua_Value *out, int32_t maxout, int32_t *nout) {
  (void)ud; (void)cw; (void)caller; (void)args; (void)nargs; (void)maxout;
  memset(&out[0], 0, sizeof out[0]);
  out[0].type = HLUA_STRING;
  out[0].str = bigstr;
  out[0].len = sizeof bigstr;
  *nout = 1;
  return HLUA_OK;
}

static int cb_hostfire(void *ud, hlua_World *cw, hlua_Script caller, const hlua_Value *args, int32_t nargs,
                       hlua_Value *out, int32_t maxout, int32_t *nout) {
  (void)ud; (void)caller; (void)args; (void)nargs; (void)out; (void)maxout;
  *nout = 0;
  return hlua_fire(cw, "h", hostbig, NULL, 0, NULL, NULL);
}

/* steps script f pays to fire 'x' at a handler that runs 'body' n times; c has 64 no-op handlers for host event 'h' */
static uint64_t nested_cost(const char *body, int n) {
  char code[256];
  hlua_Script f;
  hlua_Value k = {HLUA_STRING}, v = {HLUA_STRING};
  uint64_t s0, s1;
  int32_t failed = -1;
  fresh();
  memset(bigstr, 'x', sizeof bigstr);
  hlua_register(w, 0, "big", cb_big, NULL);
  hlua_register(w, 0, "hostfire", cb_hostfire, NULL);
  hostbig = hlua_table_new(w);
  k.str = "s"; k.len = 1;
  v.str = bigstr; v.len = sizeof bigstr;
  CHECK(hlua_table_set(w, hostbig, &k, &v) == HLUA_OK);
  f = load("f", "function exports.go() local ok, _, n = fire('x', {a = 1}) return ok and n end\n");
  snprintf(code, sizeof code, "subscribe('x', function() for i = 1, %d do %s end end)\n", n, body);
  load("b", code);
  load("c", "for i = 1, 64 do subscribe('h', function() end) end\n");
  CHECK(hlua_usage(w, f, NULL, &s0) == HLUA_OK);
  CHECK(hlua_call(w, f, "go", NULL, 0, NULL, 0, NULL) == HLUA_OK);
  CHECK(hlua_usage(w, f, NULL, &s1) == HLUA_OK);
  CHECK(hlua_fire(w, "x", 0, NULL, 0, NULL, &failed) == HLUA_OK && failed == 0);
  hlua_release(w, hostbig);
  return s1 - s0;
}

/* host callbacks and host fires stay host-paid inside a script fire: the firer pays only its own fire's copies */
static void test_nested_host_work_not_billed(void) {
  uint64_t cb1 = nested_cost("big()", 1), cb8 = nested_cost("big()", 8);
  uint64_t hf0 = nested_cost("hostfire()", 0), hf4 = nested_cost("hostfire()", 4);
  CHECK(cb8 <= cb1 + 64);  /* billed, each result adds ~1024 steps */
  CHECK(hf4 <= hf0 + 64);  /* billed, each host fire adds 64 copies x ~1024 steps */
}

/* a script fire bills the firer as it goes: past its frame budget the remaining handlers never run */
static void test_script_fire_stops_at_budget(void) {
  hlua_Script s;
  const char *p;
  int n = 0;
  fresh();
  s = loadpol("f", "big = {s = string.rep('x', 1 << 18)}\n"
                   "for i = 1, 64 do subscribe('x', function() rec('h') end) end\n"
                   "function exports.go() fire('x', big) end\n", 0, 20000);
  CHECK(s != 0);
  hlua_world_tick(w);
  CHECK(hlua_call(w, s, "go", NULL, 0, NULL, 0, NULL) == HLUA_ERROR);
  CHECK_CONTAINS(hlua_lasterror(w), "hlua: step budget exhausted");
  for (p = rec; (p = strstr(p, "h;")) != NULL; p += 2) n++;
  CHECK(n >= 1 && n <= 8);  /* each copy of e costs ~4096 steps: about 5 fit in 20000, not 64 */
  CHECK(fire("x", 0, NULL, NULL) == HLUA_OK);  /* the frame was popped: a host fire still works */
}

static void test_event_set_errors(void) {
  static const char *const WR[] = {"amount", "missing"};
  hlua_Script s;
  hlua_Ref t;
  hlua_Value k = {HLUA_STRING}, v = {HLUA_STRING};
  int32_t failed = -1;
  fresh();
  load("other", "function exports.setit() return select(2, pcall(event_set, 'amount', 1)) end\n");
  s = load("s", "function exports.outside() return select(2, pcall(event_set, 'amount', 1)) end\n"
                "subscribe('dmg', function(e)\n"
                "  rec(select(2, pcall(event_set, 'name', 'y')))\n"
                "  rec(select(2, pcall(event_set, 'missing', 1)))\n"
                "  rec(select(2, pcall(event_set, 'amount', 'x')))\n"
                "  rec(scripts.other.setit())\n"
                "end)\n");
  CHECK_STR(str(s, "outside"), "hlua: event_set called outside an event");
  t = amount_table(10);
  k.str = "name"; k.len = 4;
  v.str = "orc"; v.len = 3;
  CHECK(hlua_table_set(w, t, &k, &v) == HLUA_OK);
  CHECK(hlua_fire(w, "dmg", t, WR, 2, NULL, &failed) == HLUA_OK);
  CHECK_STR(rec, "hlua: event field 'name' is read-only;"
                 "hlua: event has no field 'missing';"
                 "hlua: event field 'amount' must be a number;"
                 "hlua: event_set called outside an event;");  /* another script, called by the handler */
  CHECK(failed == 0);
  CHECK(amount_of(t).integer == 10);
  hlua_release(w, t);
}

static void test_script_fire(void) {
  hlua_Script f;
  fresh();
  load("s1", "subscribe('hit', function(e, src) rec('s1:' .. src .. ':' .. e.amount); event_set('amount', 7) end)\n");
  load("s2", "subscribe('hit', function() error('boom') end)\n");
  load("s3", "subscribe('hit', function(e) rec('s3:' .. e.amount) return false end)\n");
  load("s4", "subscribe('hit', function() rec('s4') end)\n");
  f = load("firer", "function exports.go()\n"
                    "  local src = {amount = 10}\n"
                    "  local ok, fields, failed = fire('hit', src, {'amount'})\n"
                    "  return tostring(ok) .. ',' .. fields.amount .. ',' .. failed .. ',' .. src.amount\n"
                    "end\n"
                    "function exports.plain() local ok, fields, failed = fire('none') return tostring(ok) .. ',' .. type(fields) .. ',' .. failed end\n"
                    "function exports.badw() return select(2, pcall(fire, 'hit', nil, {1})) end\n");
  CHECK_STR(str(f, "go"), "false,7,1,10");
  CHECK_STR(rec, "s1:firer:10;s3:7;");
  CHECK_STR(str(f, "plain"), "true,table,0");
  CHECK_CONTAINS(str(f, "badw"), "hlua: fire(event, fields, writable): bad writable list");
}

static void test_nested_event_set(void) {
  hlua_Ref t;
  fresh();
  load("a", "subscribe('outer', function(e)\n"
            "  rec('o:' .. e.amount)\n"
            "  local ok, f = fire('inner', {amount = 1}, {'amount'})\n"
            "  rec('if:' .. f.amount)\n"
            "  event_set('amount', 20)\n"
            "end)\n");
  load("b", "subscribe('inner', function(e) event_set('amount', 2) end)\n"
            "subscribe('outer', function(e) rec('bo:' .. e.amount) end)\n");
  t = amount_table(10);
  CHECK(hlua_fire(w, "outer", t, AMOUNT, 1, NULL, NULL) == HLUA_OK);
  CHECK_STR(rec, "o:10;if:2;bo:20;");  /* b's inner event_set changed the inner event only */
  CHECK(amount_of(t).integer == 20);
  hlua_release(w, t);
}

static void test_nesting(void) {
  int32_t cancelled = -1, failed = -1;
  fresh();
  load("a", "subscribe('deep', function() rec('d') refire() end)\n");
  CHECK(fire("deep", 0, &cancelled, &failed) == HLUA_OK);
  CHECK_STR(rec, "d;d;d;d;d;d;d;d;");  /* 8 levels run, re-entering the running script */
  CHECK(refires == 8);
  CHECK_STR(nesterr, "hlua: events nested too deeply");
  CHECK(cancelled == 0 && failed == 0);
}

static void test_bad_args(void) {
  hlua_World *w2;
  hlua_Ref foreign, stale, fn;
  hlua_Script s;
  hlua_Value out[1];
  int32_t nout = 0;
  char longname[66];
  fresh();
  s = load("s", "function exports.f() return function() end end\n"
                "function exports.badsub() return select(2, pcall(subscribe, 'e', 1)) end\n"
                "function exports.badname() return select(2, pcall(subscribe, '', print)) end\n");
  w2 = hlua_world_new();
  foreign = hlua_table_new(w2);
  CHECK(fire("e", foreign, NULL, NULL) == HLUA_ERROR);
  CHECK_CONTAINS(hlua_lasterror(w), "hlua: value belongs to another world");
  hlua_world_free(w2);
  stale = hlua_table_new(w);
  hlua_release(w, stale);
  CHECK(fire("e", stale, NULL, NULL) == HLUA_ERROR);
  CHECK_CONTAINS(hlua_lasterror(w), "hlua: invalid or released reference");
  CHECK(hlua_call(w, s, "f", NULL, 0, out, 1, &nout) == HLUA_OK && out[0].type == HLUA_FUNCTION);
  fn = out[0].ref;
  CHECK(fire("e", fn, NULL, NULL) == HLUA_ERROR);
  CHECK_CONTAINS(hlua_lasterror(w), "hlua: not a table");
  hlua_release(w, fn);
  CHECK(fire("", 0, NULL, NULL) == HLUA_ERROR);
  CHECK_CONTAINS(hlua_lasterror(w), "hlua: event name");
  CHECK(fire(NULL, 0, NULL, NULL) == HLUA_ERROR);
  CHECK_CONTAINS(hlua_lasterror(w), "hlua: event name");
  memset(longname, 'x', 65);
  longname[65] = 0;
  CHECK(fire(longname, 0, NULL, NULL) == HLUA_ERROR);
  CHECK_CONTAINS(hlua_lasterror(w), "hlua: event name");
  longname[64] = 0;
  CHECK(fire(longname, 0, NULL, NULL) == HLUA_OK);  /* 64 bytes is fine */
  CHECK_CONTAINS(str(s, "badsub"), "hlua: subscribe(event, handler) expects a string and a function");
  CHECK_CONTAINS(str(s, "badname"), "hlua: event name");
}

int main(void) {
  MT_RUN(test_globals_by_policy);
  MT_RUN(test_order_source_and_copy);
  MT_RUN(test_false_cancels);
  MT_RUN(test_errors_isolated);
  MT_RUN(test_unsubscribe_and_duplicates);
  MT_RUN(test_unloaded_skipped);
  MT_RUN(test_own_functions_only);
  MT_RUN(test_unload_mid_fire);
  MT_RUN(test_full_subscriber_isolated);
  MT_RUN(test_subscription_limit);
  MT_RUN(test_exhausted_stops_list);
  MT_RUN(test_nesting);
  MT_RUN(test_bad_args);
  MT_RUN(test_event_set_writable);
  MT_RUN(test_event_set_float_into_integer);
  MT_RUN(test_event_set_charged);
  MT_RUN(test_script_fire_charged);
  MT_RUN(test_handler_results_not_copied);
  MT_RUN(test_nested_host_work_not_billed);
  MT_RUN(test_script_fire_stops_at_budget);
  MT_RUN(test_event_set_errors);
  MT_RUN(test_script_fire);
  MT_RUN(test_nested_event_set);
  if (w) hlua_world_free(w);
  return MT_DONE();
}
