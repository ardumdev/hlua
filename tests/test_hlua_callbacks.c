/* test_hlua_callbacks.c — host callbacks (hlua_register) through the public header; one white-box check of w->ncbs */
#include <stdio.h>
#include <string.h>
#include "minitest.h"
#include "hlua.h"
#include "lua.h"
#include "hlua_int.h"  /* white-box: w->ncbs and w->cbs for slot reuse and unload */

static hlua_World *w;

static hlua_Script load(const char *name, const char *code, const hlua_Policy *p) {
  hlua_Script s = hlua_load(w, name, code, strlen(code), p);
  if (!s) printf("load error: %s\n", hlua_lasterror(w));
  return s;
}

static hlua_Value I(int64_t i) { hlua_Value v; memset(&v, 0, sizeof v); v.type = HLUA_INTEGER; v.integer = i; return v; }
static hlua_Value S(const char *s) { hlua_Value v; memset(&v, 0, sizeof v); v.type = HLUA_STRING; v.str = s; v.len = strlen(s); return v; }
static int is_str(const hlua_Value *v, const char *s) {
  return v->type == HLUA_STRING && v->len == strlen(s) && memcmp(v->str, s, v->len) == 0;
}

#define CB(fn) static int fn(void *ud, hlua_World *cw, hlua_Script caller, const hlua_Value *args, \
                             int32_t nargs, hlua_Value *out, int32_t maxout, int32_t *nout)

CB(safe_read) {
  (void)ud; (void)caller; (void)maxout;
  if (nargs != 1 || !is_str(&args[0], "config.txt")) { hlua_seterror(cw, "access denied"); return HLUA_ERROR; }
  out[0] = S("volume=7");
  *nout = 1;
  return HLUA_OK;
}

static void test_safe_read_file(void) {
  hlua_Script s = load("reader", "exports.run = function()\n"
                                 "  local ok, err = pcall(safeReadFile, 'secret.txt')\n"
                                 "  return safeReadFile('config.txt'), ok, err\n"
                                 "end", NULL);
  hlua_Value out[3];
  int32_t n = -1;
  CHECK(hlua_register(w, s, "safeReadFile", safe_read, NULL) == HLUA_OK);
  CHECK(hlua_register(w, 9999, "x", safe_read, NULL) == HLUA_ERROR);
  CHECK(hlua_register(w, s, "x", NULL, NULL) == HLUA_ERROR);
  CHECK(hlua_call(w, s, "run", NULL, 0, out, 3, &n) == HLUA_OK);
  CHECK(n == 3 && is_str(&out[0], "volume=7"));
  CHECK(out[1].type == HLUA_BOOLEAN && out[1].boolean == 0 && is_str(&out[2], "access denied"));
}

CB(hello) {
  (void)ud; (void)caller; (void)args; (void)nargs; (void)maxout; (void)cw;
  out[0] = I(42);
  *nout = 1;
  return HLUA_OK;
}

static void test_global_and_per_script(void) {
  hlua_Script before = load("before", "exports.get = function() return hello() end\n"
                                      "exports.has = function() return only ~= nil end", NULL), after, other;
  hlua_Value out[1];
  int32_t n;
  CHECK(hlua_register(w, 0, "hello", hello, NULL) == HLUA_OK);
  after = load("after", "local v = hello()\nexports.get = function() return v end", NULL);  /* installed before the chunk runs */
  CHECK(after != 0);
  CHECK(hlua_call(w, before, "get", NULL, 0, out, 1, &n) == HLUA_OK && n == 1 && out[0].integer == 42);
  CHECK(hlua_call(w, after, "get", NULL, 0, out, 1, &n) == HLUA_OK && n == 1 && out[0].integer == 42);
  CHECK(hlua_register(w, before, "only", hello, NULL) == HLUA_OK);
  other = load("other", "exports.has = function() return only ~= nil end", NULL);
  CHECK(hlua_call(w, before, "has", NULL, 0, out, 1, &n) == HLUA_OK && out[0].boolean == 1);
  CHECK(hlua_call(w, other, "has", NULL, 0, out, 1, &n) == HLUA_OK && out[0].boolean == 0);
}

static hlua_Ref handler;

CB(subscribe) {
  hlua_Value k = S("hp"), v;
  (void)ud; (void)caller; (void)maxout;
  if (nargs != 2 || args[0].type != HLUA_TABLE || args[1].type != HLUA_FUNCTION) return HLUA_ERROR;
  if (hlua_table_get(cw, args[0].ref, &k, &v) != HLUA_OK || v.type != HLUA_INTEGER) return HLUA_ERROR;
  hlua_release(cw, args[0].ref);
  handler = args[1].ref;  /* kept as an event handler, released later */
  out[0] = v;
  *nout = 1;
  return HLUA_OK;
}

static void test_table_and_function_args(void) {
  hlua_Script s = load("ev", "local hits = 0\n"
                             "exports.setup = function()\n"
                             "  return subscribe({hp = 30}, function(x) hits = hits + x return hits end)\n"
                             "end", NULL);
  hlua_Value out[1], a = I(5);
  int32_t n;
  CHECK(hlua_register(w, s, "subscribe", subscribe, NULL) == HLUA_OK);
  CHECK(hlua_call(w, s, "setup", NULL, 0, out, 1, &n) == HLUA_OK && n == 1 && out[0].integer == 30);
  CHECK(handler != 0);
  CHECK(hlua_callref(w, handler, &a, 1, out, 1, &n) == HLUA_OK && out[0].integer == 5);
  CHECK(hlua_callref(w, handler, &a, 1, out, 1, &n) == HLUA_OK && out[0].integer == 10);
  hlua_release(w, handler);
}

static hlua_Script junk_s;
static char longarg[204];  /* same size as the junk strings, so a freed arg block gets reused */

CB(reenter) {
  hlua_Value a, r[1];
  int32_t n = 0;
  int i;
  (void)ud; (void)caller; (void)maxout;
  for (i = 0; i < 300; i++) {  /* garbage in H: a freed arg string would be overwritten */
    a = I(i);
    if (hlua_call(cw, junk_s, "junk", &a, 1, r, 1, &n) != HLUA_OK) return HLUA_ERROR;
  }
  if (nargs != 1 || !is_str(&args[0], longarg)) { hlua_seterror(cw, "arg clobbered"); return HLUA_ERROR; }
  out[0] = r[0];  /* a result string of the nested call, still valid */
  *nout = 1;
  return HLUA_OK;
}

static void test_reentrant_args_stay_valid(void) {
  hlua_Script s = load("re", "exports.run = function() return reenter(('A'):rep(203)) end", NULL);
  hlua_Value out[1];
  int32_t n;
  char want[300];
  junk_s = load("junk", "exports.junk = function(i) local s = ('junk'):rep(50) .. i return s, s .. 1, s .. 2, s .. 3, s .. 4, s .. 5, s .. 6, s .. 7 end", NULL);
  memset(longarg, 'A', 203);
  CHECK(hlua_register(w, s, "reenter", reenter, NULL) == HLUA_OK);
  CHECK(hlua_call(w, s, "run", NULL, 0, out, 1, &n) == HLUA_OK);
  if (n != 1) printf("error: %s\n", hlua_lasterror(w));
  memset(want, 0, sizeof want);
  for (n = 0; n < 50; n++) memcpy(want + 4 * n, "junk", 4);
  strcat(want, "299");
  CHECK(is_str(&out[0], want));
}

CB(two) {
  (void)ud; (void)caller; (void)args; (void)nargs; (void)maxout; (void)cw;
  out[0] = S("gold");
  out[1] = I(250);
  *nout = 2;
  return HLUA_OK;
}

CB(badnout) {
  (void)ud; (void)caller; (void)args; (void)nargs; (void)cw; (void)out;
  *nout = maxout + 1;
  return HLUA_OK;
}

static void test_results_types(void) {
  hlua_Script s = load("res", "exports.run = function()\n"
                              "  local a, b = two()\n"
                              "  return type(a), math.type(b), a, b, pcall(badnout)\n"
                              "end", NULL);
  hlua_Value out[6];
  int32_t n;
  CHECK(hlua_register(w, s, "two", two, NULL) == HLUA_OK);
  CHECK(hlua_register(w, s, "badnout", badnout, NULL) == HLUA_OK);
  CHECK(hlua_call(w, s, "run", NULL, 0, out, 6, &n) == HLUA_OK && n == 6);
  CHECK(is_str(&out[0], "string") && is_str(&out[1], "integer"));
  CHECK(is_str(&out[2], "gold") && out[3].type == HLUA_INTEGER && out[3].integer == 250);
  CHECK(out[4].type == HLUA_BOOLEAN && out[4].boolean == 0 && out[5].type == HLUA_STRING);
}

CB(failing) {
  (void)ud; (void)caller; (void)args; (void)nargs; (void)maxout; (void)out; (void)nout;
  hlua_seterror(cw, "nope");
  return HLUA_ERROR;
}

static void test_error_unwinds_through_proxy(void) {
  hlua_Script a = load("cbA", "exports.inner = function()\n"
                              "  local ok, e = pcall(failing)\n"
                              "  if ok then return 'bad' end\n"
                              "  error('again: ' .. e, 0)\n"
                              "end\n"
                              "exports.ping = function() return 'pong' end", NULL);
  hlua_Script b = load("cbB", "exports.outer = function() return pcall(scripts.cbA.inner) end", NULL);
  hlua_Value out[2];
  int32_t n;
  int i, good = 0;
  CHECK(hlua_register(w, a, "failing", failing, NULL) == HLUA_OK);
  for (i = 0; i < 1000; i++)
    good += hlua_call(w, b, "outer", NULL, 0, out, 2, &n) == HLUA_OK && n == 2 &&
            out[0].boolean == 0 && is_str(&out[1], "again: nope");
  CHECK(good == 1000);
  CHECK(hlua_call(w, a, "ping", NULL, 0, out, 1, &n) == HLUA_OK && is_str(&out[0], "pong"));
}

static hlua_Script chain[8];  /* a ring of states: each state's own count alone would allow 8 levels */
static int hops;

CB(hop) {
  hlua_Value r[1];
  int32_t n;
  (void)ud; (void)out; (void)maxout;
  hops++;
  if (hlua_call(cw, chain[(caller - chain[0] + 1) % 8], "go", args, nargs, r, 1, &n) != HLUA_OK) {
    hlua_seterror(cw, hlua_lasterror(cw));  /* forward on purpose: only explicit text reaches the script */
    return HLUA_ERROR;
  }
  *nout = 0;
  return HLUA_OK;
}

/* script -> callback -> hlua_call -> script ... with pcall recursion per level: one C-call budget */
static void test_callback_chain_depth(void) {
  const char *code = "exports.go = function(n)\n"
                     "  local function r(k)\n"
                     "    if k == 0 then return hop(n + 1) end\n"
                     "    local ok, e = pcall(r, k - 1)\n"
                     "    if not ok then error(e, 0) end\n"
                     "    return e\n"
                     "  end\n"
                     "  return r(150)\n"
                     "end\n"
                     "exports.ping = function() return 'pong' end";
  hlua_Value a = I(0), out[1];
  int32_t n;
  const char *e;
  char name[16];
  int i;
  for (i = 0; i < 8; i++) {  /* consecutive ids */
    sprintf(name, "chain%d", i);
    chain[i] = load(name, code, NULL);
    CHECK(chain[i] == chain[0] + i && hlua_register(w, chain[i], "hop", hop, NULL) == HLUA_OK);
  }
  CHECK(hlua_call(w, chain[0], "go", &a, 1, out, 1, &n) == HLUA_ERROR);
  e = hlua_lasterror(w);
  CHECK(strstr(e, "call depth exceeded") || strstr(e, "stack overflow"));
  if (!strstr(e, "call depth exceeded") && !strstr(e, "stack overflow")) printf("error: %s\n", e);
  CHECK(hops <= 2);  /* 150 pcalls per level: a shared 200-level budget runs out in the second level */
  if (hops > 2) printf("hops: %d\n", hops);
  CHECK(hlua_call(w, chain[0], "ping", NULL, 0, out, 1, &n) == HLUA_OK && is_str(&out[0], "pong"));
}

static int unload_rc = -1;

CB(selfdestruct) {
  (void)ud; (void)args; (void)nargs; (void)out; (void)maxout;
  unload_rc = hlua_unload(cw, caller);
  *nout = 0;
  return HLUA_OK;
}

static void test_unload_during_callback(void) {
  hlua_Script s;
  hlua_Value out[1];
  int32_t n;
  CHECK(hlua_register(w, 0, "selfdestruct", selfdestruct, NULL) == HLUA_OK);
  s = load("doomed", "selfdestruct()\nexports.run = function() selfdestruct() return 'alive' end", NULL);
  CHECK(s != 0 && unload_rc == HLUA_ERROR);  /* refused while loading */
  unload_rc = -1;
  CHECK(hlua_call(w, s, "run", NULL, 0, out, 1, &n) == HLUA_OK && is_str(&out[0], "alive"));
  CHECK(unload_rc == HLUA_ERROR);  /* refused while running */
  CHECK(hlua_unload(w, s) == HLUA_OK);
}

CB(nop) {
  (void)ud; (void)cw; (void)caller; (void)args; (void)nargs; (void)out; (void)maxout;
  *nout = 0;
  return HLUA_OK;
}

static char seen_name[32];

CB(record_name) {
  const char *n = hlua_scriptname(cw, caller);
  (void)ud; (void)args; (void)nargs; (void)out; (void)maxout;
  strcpy(seen_name, n ? n : "(null)");
  *nout = 0;
  return HLUA_OK;
}

static void test_scriptname(void) {
  hlua_Script s;
  CHECK(hlua_register(w, 0, "recordName", record_name, NULL) == HLUA_OK);
  s = load("namer", "recordName()", NULL);
  CHECK(s != 0 && strcmp(seen_name, "namer") == 0);  /* works while the script is still loading */
  CHECK(hlua_scriptname(w, s) != NULL && strcmp(hlua_scriptname(w, s), "namer") == 0);
  CHECK(hlua_scriptname(w, 0) == NULL && hlua_scriptname(w, 99999) == NULL && hlua_scriptname(NULL, s) == NULL);
  CHECK(hlua_unload(w, s) == HLUA_OK);
  CHECK(hlua_scriptname(w, s) == NULL);
}

/* copying the args into the host state is charged to the calling script */
static void test_arg_copy_charged_to_caller(void) {
  hlua_Script s = load("big", "exports.mk = function() T = {} for i = 1, 2000 do T[i] = ('x'):rep(100) .. i end end\n"
                              "exports.pass = function() nop(T) end", NULL);
  uint64_t u1 = 0, u2 = 0;
  int32_t n;
  CHECK(hlua_register(w, s, "nop", nop, NULL) == HLUA_OK);
  CHECK(hlua_call(w, s, "mk", NULL, 0, NULL, 0, &n) == HLUA_OK);
  CHECK(hlua_usage(w, s, NULL, &u1) == HLUA_OK);
  CHECK(hlua_call(w, s, "pass", NULL, 0, NULL, 0, &n) == HLUA_OK);
  CHECK(hlua_usage(w, s, NULL, &u2) == HLUA_OK);
  CHECK(u2 - u1 >= 2000);
}

static hlua_Script leak_s;
static int leak_explicit;

CB(leaky) {  /* a nested call fails with "secret"; the callback does not set its own text unless asked */
  hlua_Value o[1];
  int32_t k;
  (void)ud; (void)caller; (void)args; (void)nargs; (void)out; (void)maxout; (void)nout;
  if (hlua_call(cw, leak_s, "boom", NULL, 0, o, 1, &k) != HLUA_ERROR) return HLUA_OK;
  if (leak_explicit) hlua_seterror(cw, "explicit");
  return HLUA_ERROR;
}

CB(inner_set) {
  (void)ud; (void)caller; (void)args; (void)nargs; (void)out; (void)maxout; (void)nout;
  hlua_seterror(cw, "inner secret");
  return HLUA_ERROR;
}

CB(outer_noset) {  /* its script swallows the inner callback's error, then it fails without text */
  hlua_Value o[1];
  int32_t k;
  (void)ud; (void)args; (void)nargs; (void)out; (void)maxout; (void)nout;
  hlua_call(cw, caller, "swallow", NULL, 0, o, 1, &k);
  return HLUA_ERROR;
}

static void test_error_text_only_from_seterror(void) {
  hlua_Script s = load("cbLeak", "exports.boom = function() error('secret') end\n"
                                 "exports.swallow = function() pcall(inner_set) return 1 end\n"
                                 "exports.run = function(f) return select(2, pcall(_G[f])) end", NULL);
  hlua_Value out[1], a = S("leaky");
  int32_t n;
  leak_s = s;
  CHECK(hlua_register(w, s, "leaky", leaky, NULL) == HLUA_OK);
  CHECK(hlua_register(w, s, "inner_set", inner_set, NULL) == HLUA_OK);
  CHECK(hlua_register(w, s, "outer_noset", outer_noset, NULL) == HLUA_OK);
  leak_explicit = 0;
  CHECK(hlua_call(w, s, "run", &a, 1, out, 1, &n) == HLUA_OK && is_str(&out[0], "callback failed"));
  leak_explicit = 1;
  CHECK(hlua_call(w, s, "run", &a, 1, out, 1, &n) == HLUA_OK && is_str(&out[0], "explicit"));
  a = S("outer_noset");
  CHECK(hlua_call(w, s, "run", &a, 1, out, 1, &n) == HLUA_OK && is_str(&out[0], "callback failed"));
}

CB(counter) {
  (void)cw; (void)caller; (void)args; (void)nargs; (void)out; (void)maxout;
  ++*(int *)ud;
  *nout = 0;
  return HLUA_OK;
}

/* pcall(f) in the script: out[0] = ok, out[1] = error text */
static int run2(hlua_Script s, const char *exp, hlua_Value *out) {
  int32_t n = 0;
  return hlua_call(w, s, exp, NULL, 0, out, 2, &n) == HLUA_OK && n >= 1;
}

static void test_unregister_global(void) {
  int c = 0;
  hlua_Script s, later;
  hlua_Value out[2];
  int32_t n;
  CHECK(hlua_register(w, 0, "ucnt", counter, &c) == HLUA_OK);
  s = load("ug", "local f = ucnt\n"
                 "exports.direct = function() return pcall(function() return ucnt() end) end\n"
                 "exports.saved = function() return pcall(f) end", NULL);
  CHECK(run2(s, "direct", out) && out[0].boolean == 1 && c == 1);
  CHECK(hlua_unregister(w, 0, "ucnt") == HLUA_OK);
  CHECK(run2(s, "direct", out) && out[0].boolean == 0);
  CHECK(run2(s, "saved", out) && out[0].boolean == 0);
  CHECK(out[1].type == HLUA_STRING && strstr(out[1].str, "hlua: callback 'ucnt' was unregistered"));
  CHECK(c == 1);
  later = load("ug2", "exports.has = function() return ucnt ~= nil end", NULL);
  CHECK(hlua_call(w, later, "has", NULL, 0, out, 1, &n) == HLUA_OK && out[0].boolean == 0);
  CHECK(hlua_unregister(w, 0, "ucnt") == HLUA_ERROR);
  CHECK_CONTAINS(hlua_lasterror(w), "no callback named 'ucnt'");
  CHECK(hlua_unregister(w, 0, "neverRegistered") == HLUA_ERROR);
}

static void test_dead_slots_reused(void) {
  int ca = 0, cb = 0, k;
  size_t n0;
  hlua_Script s;
  hlua_Value out[2];
  CHECK(hlua_register(w, 0, "ra", counter, &ca) == HLUA_OK);
  s = load("reuse", "local f = ra\nexports.saved = function() return pcall(f) end\n"
                    "exports.rb = function() return pcall(rb) end", NULL);
  CHECK(hlua_unregister(w, 0, "ra") == HLUA_OK);
  n0 = w->ncbs;
  CHECK(hlua_register(w, 0, "rb", counter, &cb) == HLUA_OK);  /* takes ra's dead slot */
  CHECK(w->ncbs == n0);
  CHECK(run2(s, "saved", out) && out[0].boolean == 0);
  CHECK(out[1].type == HLUA_STRING && strstr(out[1].str, "hlua: callback 'ra' was unregistered"));
  CHECK(run2(s, "rb", out) && out[0].boolean == 1);
  CHECK(ca == 0 && cb == 1);
  for (k = 0; k < 100; k++) {  /* per-object register/unregister churn must not grow the table */
    CHECK(hlua_register(w, 0, "churn", counter, &cb) == HLUA_OK);
    CHECK(hlua_unregister(w, 0, "churn") == HLUA_OK);
  }
  CHECK(w->ncbs <= n0 + 1);
}

static void test_unregister_per_script(void) {
  int ca = 0, cb = 0;
  hlua_Script a = load("upa", "exports.saved = function() return pcall(F) end\n"
                               "exports.keep = function() F = pc end", NULL), b;
  int32_t n;
  CHECK(hlua_register(w, a, "pc", counter, &ca) == HLUA_OK);
  CHECK(hlua_call(w, a, "keep", NULL, 0, NULL, 0, &n) == HLUA_OK);
  b = load("upb", "exports.run = function() return pcall(pc) end", NULL);
  CHECK(hlua_register(w, b, "pc", counter, &cb) == HLUA_OK);
  CHECK(hlua_unregister(w, a, "pc") == HLUA_OK);
  {
    hlua_Value out[2];
    CHECK(run2(a, "saved", out) && out[0].boolean == 0);
    CHECK(run2(b, "run", out) && out[0].boolean == 1);
  }
  CHECK(ca == 0 && cb == 1);
  CHECK(hlua_unregister(w, a, "pc") == HLUA_ERROR);
}

static void test_reregister_replaces(void) {
  int old = 0, now = 0;
  hlua_Value out[2];
  hlua_Script s;
  CHECK(hlua_register(w, 0, "rr", counter, &old) == HLUA_OK);
  s = load("rrs", "local f = rr\n"
                  "exports.saved = function() return pcall(f) end\n"
                  "exports.now = function() return pcall(rr) end", NULL);
  CHECK(hlua_register(w, 0, "rr", counter, &now) == HLUA_OK);
  CHECK(run2(s, "saved", out) && out[0].boolean == 0);
  CHECK(out[1].type == HLUA_STRING && strstr(out[1].str, "was unregistered"));
  CHECK(run2(s, "now", out) && out[0].boolean == 1);
  CHECK(old == 0 && now == 1);
  CHECK(hlua_unregister(w, 0, "rr") == HLUA_OK);
}

static void test_unload_kills_per_script(void) {
  int c = 0;
  size_t i;
  hlua_Value out[2];
  int32_t n;
  hlua_Script a = load("ukA", "exports.get = function() return uk end", NULL), b;
  CHECK(hlua_register(w, a, "uk", counter, &c) == HLUA_OK);
  b = load("ukB", "exports.grab = function() F = scripts.ukA.get() end\n"
                  "exports.run = function() return pcall(F) end", NULL);
  CHECK(hlua_call(w, b, "grab", NULL, 0, NULL, 0, &n) == HLUA_OK);
  CHECK(run2(b, "run", out) && out[0].boolean == 1 && c == 1);
  for (i = 0; i < w->ncbs && !(w->cbs[i].f && w->cbs[i].owner == a); i++) {}
  CHECK(i < w->ncbs);
  CHECK(hlua_unload(w, a) == HLUA_OK);
  CHECK(i < w->ncbs && w->cbs[i].f == NULL);  /* white-box: the proxy below fails anyway, so check the entry itself */
  CHECK(run2(b, "run", out) && out[0].boolean == 0);
  CHECK(c == 1);
  CHECK(hlua_unregister(w, a, "uk") == HLUA_ERROR);
}

static void test_unregister_override_restores_global(void) {
  int cg = 0, cs = 0;
  hlua_Value out[2];
  hlua_Script s;
  CHECK(hlua_register(w, 0, "ov", counter, &cg) == HLUA_OK);
  s = load("ovs", "exports.run = function() return pcall(function() return ov() end) end", NULL);
  CHECK(hlua_register(w, s, "ov", counter, &cs) == HLUA_OK);  /* overrides the global in s */
  CHECK(run2(s, "run", out) && out[0].boolean == 1 && cs == 1 && cg == 0);
  CHECK(hlua_unregister(w, s, "ov") == HLUA_OK);
  CHECK(run2(s, "run", out) && out[0].boolean == 1);  /* the still-live global is back */
  CHECK(cs == 1 && cg == 1);
  CHECK(hlua_unregister(w, 0, "ov") == HLUA_OK);
}

static void test_unregister_keeps_script_globals(void) {
  int c = 0;
  hlua_Value out[1];
  int32_t n;
  hlua_Script s;
  CHECK(hlua_register(w, 0, "kg", counter, &c) == HLUA_OK);
  s = load("kgs", "kg = 5\nexports.get = function() return kg end", NULL);
  CHECK(hlua_unregister(w, 0, "kg") == HLUA_OK);
  CHECK(hlua_call(w, s, "get", NULL, 0, out, 1, &n) == HLUA_OK && out[0].type == HLUA_INTEGER && out[0].integer == 5);
}

static int selfun_rc = -1;

CB(selfun) {
  (void)ud; (void)caller; (void)args; (void)nargs; (void)maxout;
  selfun_rc = hlua_unregister(cw, 0, "selfun");
  out[0] = I(7);
  *nout = 1;
  return HLUA_OK;
}

static void test_unregister_self_while_running(void) {
  hlua_Value out[3];
  int32_t n;
  hlua_Script s;
  CHECK(hlua_register(w, 0, "selfun", selfun, NULL) == HLUA_OK);
  s = load("selfs", "local f = selfun\nexports.run = function() return f(), pcall(f) end", NULL);
  CHECK(hlua_call(w, s, "run", NULL, 0, out, 3, &n) == HLUA_OK && n == 3);
  CHECK(selfun_rc == HLUA_OK && out[0].type == HLUA_INTEGER && out[0].integer == 7);
  CHECK(out[1].type == HLUA_BOOLEAN && out[1].boolean == 0);
}

/* result strings are on hlua's side once the callback returns: a nested entry (a trusted __gc run by the
   copy into the script) may reuse the buffer the previous results pointed into */
static char rbuf[128];
static int rletter;
CB(reuse) {
  (void)ud; (void)cw; (void)caller; (void)args; (void)nargs; (void)maxout;
  rletter = rletter == 'z' ? 'a' : rletter + 1;
  memset(rbuf, rletter, sizeof rbuf);  /* overwrites the previous call's results */
  out[0].type = out[1].type = HLUA_STRING;
  out[0].str = rbuf; out[1].str = rbuf + 64;
  out[0].len = out[1].len = 64;
  *nout = 2;
  return HLUA_OK;
}

static void test_result_strings_copied_before_next_entry(void) {
  hlua_Policy p;
  hlua_Script s;
  hlua_Value out[1];
  int32_t n;
  memset(&p, 0, sizeof p);
  p.libs = HLUA_LIBS_ALL;
  CHECK(hlua_register(w, 0, "reuse", reuse, NULL) == HLUA_OK);
  s = load("reuseS", "exports.run = function()\n"
                     "  collectgarbage('incremental', 1, 1000, 1)\n"
                     "  local gc = {__gc = function() reuse() end}\n"
                     "  for i = 1, 20000 do\n"
                     "    setmetatable({}, gc)\n"
                     "    local a, b = reuse()\n"
                     "    if a ~= b then return false end\n"
                     "  end\n"
                     "  return true\n"
                     "end", &p);
  CHECK(hlua_call(w, s, "run", NULL, 0, out, 1, &n) == HLUA_OK && n == 1);
  CHECK(out[0].type == HLUA_BOOLEAN && out[0].boolean == 1);
  CHECK(hlua_unregister(w, 0, "reuse") == HLUA_OK);
  CHECK(hlua_unload(w, s) == HLUA_OK);
}

/* a global register that fails in one script (at its memory quota) is undone everywhere: f/ud is never called */
static void test_global_register_all_or_nothing(void) {
  int c = 0;
  hlua_Policy p;
  hlua_Script before, full, later;
  hlua_Value out[2];
  int32_t n;
  memset(&p, 0, sizeof p);
  p.libs = HLUA_LIBS_SAFE;
  p.memory = 256 * 1024;
  before = load("aonBefore", "exports.direct = function() return pcall(function() return aonCb() end) end", NULL);
  full = load("aonFull", "local function grow() while true do L = {L} end end\n"
                         "exports.fill = function() pcall(grow) end", &p);
  CHECK(hlua_call(w, full, "fill", NULL, 0, NULL, 0, &n) == HLUA_OK);
  CHECK(hlua_register(w, 0, "aonCb", counter, &c) == HLUA_ERROR);
  CHECK(run2(before, "direct", out) && out[0].boolean == 0);
  later = load("aonLater", "exports.direct = function() return pcall(function() return aonCb() end) end", NULL);
  CHECK(run2(later, "direct", out) && out[0].boolean == 0);
  CHECK(c == 0);
  CHECK(hlua_unregister(w, 0, "aonCb") == HLUA_ERROR);
  CHECK(hlua_unload(w, full) == HLUA_OK);
}

static void clobber_h(void) {  /* as test_string_lifetime: collect, then reuse any freed 200-byte block */
  int i;
  lua_gc(w->H, LUA_GCCOLLECT);
  lua_checkstack(w->H, 2);
  lua_newtable(w->H);  /* kept until all are made: the heap may hand out free blocks in random order */
  for (i = 0; i < 20000; i++) {
    lua_pushfstring(w->H, "%s%d", "zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz", 10000 + i);  /* 200 bytes */
    lua_rawseti(w->H, -2, i + 1);
  }
  lua_pop(w->H, 1);
}

static int is_abab(const hlua_Value *v) {
  return v->type == HLUA_STRING && v->len == 200 && memcmp(v->str, "abab", 4) == 0 && v->str[199] == 'b';
}

static const char *cbloop = "for i = 1, 4 do ldNop(string.rep('A', 1 << 16)) end";
static hlua_Script ab_s;
static const hlua_Policy trusted = {HLUA_LIBS_SAFE | HLUA_LIB_TRUSTED, 0, 0, 0};
static const char *ldbad = "local mt = {__gc = function() ldNop(('x'):rep(300)) end}\n"
                           "local keep = {setmetatable({}, mt), setmetatable({}, mt)}\n"
                           "error('bad mod')";

/* callbacks run by a loading chunk anchor above the host: its last result strings stay valid */
static void test_load_callbacks_keep_host_results(void) {
  hlua_Value out[1];
  int32_t n;
  ab_s = load("abab", "exports.big = function() return ('ab'):rep(100) end", NULL);
  CHECK(hlua_register(w, 0, "ldNop", nop, NULL) == HLUA_OK);
  CHECK(hlua_call(w, ab_s, "big", NULL, 0, out, 1, &n) == HLUA_OK && n == 1);
  CHECK(load("ldLoop", cbloop, NULL) != 0);
  clobber_h();
  CHECK(is_abab(&out[0]));
  /* a failing chunk is closed with its close-time finalizer callbacks above the host too */
  CHECK(hlua_call(w, ab_s, "big", NULL, 0, out, 1, &n) == HLUA_OK && n == 1);
  CHECK(hlua_load(w, "ldBad", ldbad, strlen(ldbad), &trusted) == 0);
  CHECK(strstr(hlua_lasterror(w), "bad mod") != NULL);
  clobber_h();
  CHECK(is_abab(&out[0]));
}

static int rk_ok = -1;

static int keep_resolver(void *ud, hlua_World *rw, const char *name) {
  hlua_Value out[1];
  int32_t n;
  (void)ud;
  if (hlua_call(rw, ab_s, "big", NULL, 0, out, 1, &n) != HLUA_OK || n != 1) return HLUA_ERROR;
  if (!hlua_load(rw, name, cbloop, strlen(cbloop), NULL)) return HLUA_ERROR;
  clobber_h();
  rk_ok = is_abab(&out[0]);
  return HLUA_OK;
}

static int twice_resolver(void *ud, hlua_World *rw, const char *name) {
  hlua_Value out[1];
  int32_t n, i;
  (void)ud;
  for (i = 0; i < 2; i++)  /* two calls: the second would drop the host's anchor if they shared its level */
    if (hlua_call(rw, ab_s, "big", NULL, 0, out, 1, &n) != HLUA_OK) return HLUA_ERROR;
  return hlua_load(rw, name, "", 0, NULL) ? HLUA_OK : HLUA_ERROR;
}

/* a finalizer run by hlua_unload is script code at host depth 0: only hx_find's own depth bump
   keeps the resolver's results above the host's last results */
static void test_resolver_from_unload_keeps_host_results(void) {
  static const hlua_Policy trusted = { HLUA_LIBS_ALL, 0, 0, 0 };
  hlua_Script fin = load("rzFin", "G = setmetatable({}, {__gc = function() local _ = scripts.rzLoaded end})", &trusted);
  hlua_Value out[1];
  int32_t n;
  CHECK(fin != 0);
  hlua_world_resolver(w, twice_resolver, NULL);
  CHECK(hlua_call(w, ab_s, "big", NULL, 0, out, 1, &n) == HLUA_OK && n == 1);
  CHECK(hlua_unload(w, fin) == HLUA_OK);
  hlua_world_resolver(w, NULL, NULL);
  CHECK(hw_byname(w, "rzLoaded") != NULL);  /* the finalizer really reached the resolver */
  clobber_h();
  CHECK(is_abab(&out[0]));
}

/* same through the resolver: its own result strings survive the callbacks of the script it loads */
static void test_resolver_load_callbacks_keep_results(void) {
  hlua_Script s = load("rkUser", "exports.get = function() return scripts.rkLoaded ~= nil end", NULL);
  hlua_Value out[1];
  int32_t n;
  hlua_world_resolver(w, keep_resolver, NULL);
  CHECK(hlua_call(w, s, "get", NULL, 0, out, 1, &n) == HLUA_OK && out[0].boolean == 1);
  hlua_world_resolver(w, NULL, NULL);
  CHECK(rk_ok == 1);
  CHECK(hlua_unregister(w, 0, "ldNop") == HLUA_OK);
}

/* deferred finalizers at tick and close-time ones at unload run callbacks at host depth 0: the host's
   last result strings survive two of them */
static void test_finalizers_keep_host_results(void) {
  static const hlua_Policy p = { HLUA_LIBS_ALL, 0, 100000, 0 };
  hlua_Value out[1];
  int32_t n;
  int c = 0;
  hlua_Script s;
  CHECK(hlua_register(w, 0, "fkCount", counter, &c) == HLUA_OK);
  s = load("fkFin", "local gc = {__gc = function() fkCount() end}\n"
                    "keep = {setmetatable({}, gc), setmetatable({}, gc)}\n"
                    "kept = {setmetatable({}, gc), setmetatable({}, gc)}\n"
                    "exports.drop = function() keep = nil end\n"
                    "exports.spin = function() while true do end end", &p);
  CHECK(hlua_call(w, s, "drop", NULL, 0, NULL, 0, &n) == HLUA_OK);
  CHECK(hlua_call(w, s, "spin", NULL, 0, NULL, 0, &n) == HLUA_ERROR);
  CHECK(hlua_collect(w, s) == HLUA_OK && c == 0);  /* out of frame budget: deferred to the tick */
  CHECK(hlua_call(w, ab_s, "big", NULL, 0, out, 1, &n) == HLUA_OK && n == 1);
  hlua_world_tick(w);
  CHECK(c == 2);
  clobber_h();
  CHECK(is_abab(&out[0]));
  CHECK(hlua_call(w, ab_s, "big", NULL, 0, out, 1, &n) == HLUA_OK && n == 1);
  CHECK(hlua_unload(w, s) == HLUA_OK);
  CHECK(c == 4);
  clobber_h();
  CHECK(is_abab(&out[0]));
  CHECK(hlua_unregister(w, 0, "fkCount") == HLUA_OK);
}

static int freed_refusals, again_calls;
#define FREED(call) (freed_refusals += (call) && strcmp(hlua_lasterror(cw), "hlua: world is being freed") == 0)
CB(free_world) {
  hlua_Value v[1];
  int32_t n = 0;
  (void)ud; (void)args; (void)nargs; (void)maxout;
  hlua_world_free(cw);  /* the world is in use: freed when the outermost hlua call returns */
  hlua_world_free(cw);  /* still only once */
  FREED(hlua_call(cw, caller, "noop", NULL, 0, v, 1, &n) == HLUA_ERROR);
  FREED(hlua_load(cw, "x", "", 0, NULL) == 0);
  FREED(hlua_unload(cw, caller) == HLUA_ERROR);
  FREED(hlua_collect(cw, caller) == HLUA_ERROR);
  FREED(hlua_table_new(cw) == 0);
  FREED(hlua_register(cw, 0, "x", free_world, NULL) == HLUA_ERROR);
  hlua_world_tick(cw);  /* refused: does nothing */
  out[0] = I(1);
  *nout = 1;
  return HLUA_OK;
}

CB(again) {
  (void)ud; (void)cw; (void)caller; (void)args; (void)nargs; (void)out; (void)maxout;
  again_calls++;
  *nout = 0;
  return HLUA_OK;
}

/* freed from a callback (of a call, then of a finalizer under hlua_collect): later calls are refused,
   no callback runs again, and the outermost call frees the world once (ASan/LSan) and fails */
static void test_world_free_in_callback(void) {
  const char *code = "exports.noop = function() end exports.run = function() pcall(freeWorld) pcall(again) return 1 end "
                     "keep = setmetatable({}, {__gc = function() pcall(freeWorld) again() end}) "
                     "exports.drop = function() keep = nil end";
  hlua_Policy p = {HLUA_LIBS_ALL, 0, 0, 0};
  int via;
  for (via = 0; via < 2; via++) {
    hlua_World *fw = hlua_world_new();
    hlua_Script s;
    hlua_Value out[1];
    int32_t n = 0;
    CHECK(hlua_register(fw, 0, "freeWorld", free_world, NULL) == HLUA_OK);
    CHECK(hlua_register(fw, 0, "again", again, NULL) == HLUA_OK);
    s = hlua_load(fw, "fw", code, strlen(code), &p);
    CHECK(s != 0);
    freed_refusals = again_calls = 0;
    if (via) {
      CHECK(hlua_call(fw, s, "drop", NULL, 0, NULL, 0, &n) == HLUA_OK);
      CHECK(hlua_collect(fw, s) == HLUA_ERROR);
    } else CHECK(hlua_call(fw, s, "run", NULL, 0, out, 1, &n) == HLUA_ERROR && n == 0);  /* no results from a freed world */
    CHECK(freed_refusals == 6 && again_calls == 0);
    /* fw is gone: no hlua_world_free here */
  }
}

/* ---- callbacks that yield (HLUA_YIELD) ---- */

static int64_t waited[4];
static int nwaited;

CB(wait_cb) {  /* yields n * 10; the resume values become its results */
  (void)ud; (void)caller; (void)cw; (void)maxout;
  if (nargs != 1 || args[0].type != HLUA_INTEGER) return HLUA_ERROR;
  if (nwaited < 4) waited[nwaited++] = args[0].integer;
  out[0] = I(args[0].integer * 10);
  *nout = 1;
  return HLUA_YIELD;
}

static void test_callback_yields(void) {
  hlua_Script s = load("yielder", "exports.run = function()\n"
                                  "  local co = coroutine.create(function() local a = wait(1) local b = wait(2) return a + b end)\n"
                                  "  local _, y1 = coroutine.resume(co)\n"
                                  "  local _, y2 = coroutine.resume(co, 100)\n"
                                  "  local ok, r = coroutine.resume(co, 20)\n"
                                  "  return y1, y2, ok, r, coroutine.status(co)\n"
                                  "end", NULL);
  hlua_Value out[5];
  int32_t n = 0;
  nwaited = 0;
  CHECK(hlua_register(w, s, "wait", wait_cb, NULL) == HLUA_OK);
  CHECK(hlua_call(w, s, "run", NULL, 0, out, 5, &n) == HLUA_OK && n == 5);
  CHECK(nwaited == 2 && waited[0] == 1 && waited[1] == 2);
  CHECK(out[0].type == HLUA_INTEGER && out[0].integer == 10);
  CHECK(out[1].type == HLUA_INTEGER && out[1].integer == 20);
  CHECK(out[2].type == HLUA_BOOLEAN && out[2].boolean == 1);
  CHECK(out[3].type == HLUA_INTEGER && out[3].integer == 120);
  CHECK(is_str(&out[4], "dead"));
}

static void test_callback_yield_outside_coroutine(void) {
  hlua_Script s = load("yieldout", "exports.run = function() return pcall(wait, 1) end", NULL);
  hlua_Value out[2];
  int32_t n = 0;
  uint64_t refs = hlua_liverefs(w);
  CHECK(hlua_register(w, s, "wait", wait_cb, NULL) == HLUA_OK);
  CHECK(hlua_call(w, s, "run", NULL, 0, out, 2, &n) == HLUA_OK && n == 2);
  CHECK(out[0].type == HLUA_BOOLEAN && out[0].boolean == 0);
  CHECK(out[1].type == HLUA_STRING && strstr(out[1].str, "attempt to yield from outside a coroutine") != NULL);
  CHECK(hlua_liverefs(w) == refs);
}

/* A's coroutine -> scripts.yB.f -> callback yields: suspends A's coroutine (plan 89 hops) */
static void test_callback_yield_across_hop(void) {
  hlua_Script b = load("yB", "exports.f = function(n) return wait(n) + 1 end", NULL);
  hlua_Script a = load("yA", "exports.run = function()\n"
                             "  local co = coroutine.create(scripts.yB.f)\n"
                             "  local _, y = coroutine.resume(co, 3)\n"
                             "  local ok, r = coroutine.resume(co, 7)\n"
                             "  return y, ok, r\n"
                             "end", NULL);
  hlua_Value out[3];
  int32_t n = 0;
  CHECK(b && a);
  CHECK(hlua_register(w, b, "wait", wait_cb, NULL) == HLUA_OK);
  CHECK(hlua_call(w, a, "run", NULL, 0, out, 3, &n) == HLUA_OK && n == 3);
  CHECK(out[0].type == HLUA_INTEGER && out[0].integer == 30);
  CHECK(out[1].type == HLUA_BOOLEAN && out[1].boolean == 1);
  CHECK(out[2].type == HLUA_INTEGER && out[2].integer == 8);
}

int main(void) {
  w = hlua_world_new();
  MT_RUN(test_safe_read_file);
  MT_RUN(test_global_and_per_script);
  MT_RUN(test_table_and_function_args);
  MT_RUN(test_reentrant_args_stay_valid);
  MT_RUN(test_results_types);
  MT_RUN(test_error_unwinds_through_proxy);
  MT_RUN(test_callback_chain_depth);
  MT_RUN(test_unload_during_callback);
  MT_RUN(test_arg_copy_charged_to_caller);
  MT_RUN(test_error_text_only_from_seterror);
  MT_RUN(test_scriptname);
  MT_RUN(test_unregister_global);
  MT_RUN(test_unregister_per_script);
  MT_RUN(test_dead_slots_reused);
  MT_RUN(test_reregister_replaces);
  MT_RUN(test_unload_kills_per_script);
  MT_RUN(test_unregister_override_restores_global);
  MT_RUN(test_unregister_keeps_script_globals);
  MT_RUN(test_unregister_self_while_running);
  MT_RUN(test_global_register_all_or_nothing);
  MT_RUN(test_result_strings_copied_before_next_entry);
  MT_RUN(test_load_callbacks_keep_host_results);
  MT_RUN(test_resolver_load_callbacks_keep_results);
  MT_RUN(test_resolver_from_unload_keeps_host_results);
  MT_RUN(test_finalizers_keep_host_results);
  MT_RUN(test_world_free_in_callback);
  MT_RUN(test_callback_yields);
  MT_RUN(test_callback_yield_outside_coroutine);
  MT_RUN(test_callback_yield_across_hop);
  hlua_world_free(w);
  return MT_DONE();
}
