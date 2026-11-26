/* test_hlua_exports.c — scripts.<name>.<export> between scripts, resolver, read-only views, safe unload */
#include <stdlib.h>
#include <string.h>
#include "minitest.h"
#include "hlua_int.h"

static const hlua_Policy trusted = {HLUA_LIBS_ALL, 0, 0, 0};
static hlua_World *w;

static void fresh(void) {
  if (w) hlua_world_free(w);
  w = hlua_world_new();
}

static hlua_Script load(const char *name, const char *code, const hlua_Policy *p) {
  hlua_Script s = hlua_load(w, name, code, strlen(code), p);
  if (!s) printf("load %s: %s\n", name, hlua_lasterror(w));
  return s;
}

static int run(hlua_Script s, const char *code) {
  lua_State *L = hlua_state(w, s);
  int st = L ? mt_dostring(L, code) : LUA_ERRRUN;
  if (st != LUA_OK && L) { printf("lua error: %s\n", lua_tostring(L, -1)); lua_pop(L, 1); }
  return st;
}

static const char *INVENTORY =
  "local items = {}\n"
  "count = 0\n"
  "function exports.addItem(name, cb)\n"
  "  items[name] = (items[name] or 0) + 1; count = count + 1\n"
  "  if cb then cb(name) end\n"
  "  return items[name]\n"
  "end\n"
  "function exports.getCount(name) return items[name] or 0 end\n";

/* the callback is created while shop loads: it must be owned by shop (sets shop's 'got') */
static const char *SHOP =
  "assert(scripts.inventory.addItem('sword') == 1)\n"
  "assert(scripts.inventory.addItem('sword', function(n) got = n end) == 2)\n"
  "assert(got == 'sword')\n"
  "assert(scripts.inventory.getCount('sword') == 2)\n";

static void test_load_time_call(void) {
  hlua_Script inv, shop;
  fresh();
  inv = load("inventory", INVENTORY, NULL);
  shop = load("shop", SHOP, NULL);
  CHECK(inv && shop);
  CHECK(run(inv, "assert(count == 2)") == LUA_OK);
  CHECK(run(shop, "assert(got == 'sword')") == LUA_OK);
  CHECK(lua_getglobal(w->H, "got") == LUA_TNIL);  /* not run in the host */
  lua_pop(w->H, 1);
}

static void test_trusted_untrusted(void) {
  hlua_Script game, client, game2;
  fresh();
  game = load("game", "function exports.hi(x) return 'game:' .. x end", &trusted);
  client = load("client", "function exports.hi(x) return 'client:' .. x end\n"
                          "assert(scripts.game.hi('c') == 'game:c')", NULL);
  game2 = load("game2", "function exports.hi(x) return 'game2:' .. x end\n"
                        "assert(scripts.game.hi('t') == 'game:t')", &trusted);
  CHECK(game && client && game2);
  CHECK(run(game, "assert(scripts.client.hi('g') == 'client:g')") == LUA_OK);
  CHECK(run(game, "assert(scripts.game2.hi('g') == 'game2:g')") == LUA_OK);
}

static void test_events(void) {
  static const hlua_Policy limited = {HLUA_LIBS_SAFE, 0, 100000, 0};
  hlua_Script ev, bad, good;
  fresh();
  ev = load("events",
            "local hs = {}\n"
            "function exports.on(f) hs[#hs + 1] = f end\n"
            "function exports.emit(...)\n"
            "  local n = 0\n"
            "  for _, h in ipairs(hs) do if pcall(h, ...) then n = n + 1 end end\n"
            "  return n\n"
            "end\n", &trusted);
  bad = load("bad", "scripts.events.on(function() while true do end end)", &limited);
  good = load("good", "scripts.events.on(function(x) got = x end)", NULL);
  CHECK(ev && bad && good);
  CHECK(run(ev, "assert(exports.emit(5) == 1)") == LUA_OK);
  CHECK(run(good, "assert(got == 5)") == LUA_OK);
}

static const char *sources[][2] = {
  {"inventory", NULL}, {"shop", NULL},
  {"a", "local _ = scripts.b"}, {"b", "local _ = scripts.a"},
};
static int nresolved;

static int resolver(void *ud, hlua_World *rw, const char *name) {
  size_t i;
  (void)ud;
  nresolved++;
  for (i = 0; i < sizeof(sources) / sizeof(sources[0]); i++)
    if (strcmp(sources[i][0], name) == 0)
      return hlua_load(rw, name, sources[i][1], strlen(sources[i][1]), NULL) ? HLUA_OK : HLUA_ERROR;
  return HLUA_OK;  /* unknown: the lookup reports it */
}

static void test_resolver(void) {
  hlua_Script shop;
  sources[0][1] = INVENTORY;
  sources[1][1] = SHOP;
  fresh();
  hlua_world_resolver(w, resolver, NULL);
  nresolved = 0;
  shop = load("shop", SHOP, NULL);
  CHECK(shop != 0);
  CHECK(nresolved == 1);
  CHECK(run(shop, "assert(scripts.inventory.getCount('sword') == 2)") == LUA_OK);
  CHECK(hlua_load(w, "a", sources[2][1], strlen(sources[2][1]), NULL) == 0);
  CHECK_CONTAINS(hlua_lasterror(w), "could not load script");  /* what scripts see */
  CHECK_CONTAINS(hlua_lasterror(w), "cyclic load");  /* the host keeps the cause */
}

static void test_missing(void) {
  hlua_Script c;
  fresh();
  c = load("c", "", NULL);
  CHECK(run(c, "local ok, e = pcall(function() return scripts.nope end)\n"
               "assert(not ok and e:find(\"no script named 'nope'\"), e)") == LUA_OK);
}

static void test_read_only(void) {
  hlua_Script c;
  fresh();
  CHECK(load("inventory", INVENTORY, NULL) != 0);
  c = load("c", "", NULL);
  CHECK(run(c, "local ok, e = pcall(function() scripts.inventory.x = 1 end)\n"
               "assert(not ok and e:find(\"exports of 'inventory' are read-only\", 1, true), e)\n"
               "ok, e = pcall(function() scripts.x = 1 end)\n"
               "assert(not ok and e:find('scripts is read-only', 1, true), e)\n"
               "assert(getmetatable(scripts.inventory) == false)\n"
               "assert(getmetatable(scripts) == false)") == LUA_OK);
}

static void test_unload_running(void) {
  hlua_Script a;
  HScript *sc;
  fresh();
  a = load("a", "", NULL);
  sc = hw_script(w, a);
  sc->running = 1;
  CHECK(hlua_unload(w, a) == HLUA_ERROR);
  CHECK_CONTAINS(hlua_lasterror(w), "script is running");
  sc->running = 0;
  CHECK(hlua_unload(w, a) == HLUA_OK);
}

static hlua_Script owner;
static int kill_owner(lua_State *L) {
  lua_pushinteger(L, hlua_unload(w, owner));
  return 1;
}

/* B calls A's export, which calls B's C function that tries to unload A mid-call */
static void test_unload_owner_in_call(void) {
  hlua_Script b;
  lua_State *B;
  fresh();
  owner = load("A", "function exports.f() return scripts.B.kill() end", NULL);
  b = load("B", "", NULL);
  B = hlua_state(w, b);
  lua_getglobal(B, "exports");
  lua_pushcfunction(B, kill_owner);
  lua_setfield(B, -2, "kill");
  lua_pop(B, 1);
  CHECK(run(b, "assert(scripts.A.f() == 1)") == LUA_OK);  /* HLUA_ERROR */
  CHECK(hlua_state(w, owner) != NULL);
  CHECK(run(b, "assert(scripts.A.f() == 1)") == LUA_OK);
}

/* fix round 1: table/function keys never reach the target; string keys are paid by the caller */
static void test_key_cost(void) {
  hlua_Script v, c;
  uint64_t v0, v1, c0, c1;
  fresh();
  v = load("victim", "exports[1] = 'one'; exports[true] = 'yes'; exports.k = 'kv'", NULL);
  c = load("c", "big = {} for i = 1, 10000 do big[i] = i end\n"
                "keys = {} for i = 1, 10 do keys[i] = string.rep('x', 100000) .. i end", NULL);
  CHECK(v && c);
  hlua_usage(w, v, NULL, &v0);
  hlua_usage(w, c, NULL, &c0);
  CHECK(run(c, "for i = 1, 10 do\n"
               "  assert(scripts.victim[big] == nil)\n"
               "  assert(scripts.victim[print] == nil)\n"
               "  assert(scripts.victim[keys[i]] == nil)\n"
               "end\n"
               "assert(scripts.victim[1] == 'one' and scripts.victim[true] == 'yes' and scripts.victim.k == 'kv')") == LUA_OK);
  hlua_usage(w, v, NULL, &v1);
  hlua_usage(w, c, NULL, &c1);
  CHECK(v1 == v0);                                  /* the target paid nothing */
  CHECK(c1 - c0 >= 10 * 100000 / HLUA_ALLOCSTEP);   /* the caller paid for the key copies */
}

static const char *asked;
static int nasked;
static int record(void *ud, hlua_World *rw, const char *name) {
  (void)ud; (void)rw;
  asked = name;
  nasked++;
  return HLUA_OK;
}

/* resolver names come from untrusted Lua: only plain names reach the host */
static void test_resolver_names(void) {
  hlua_Script c;
  fresh();
  CHECK(load("inventory", INVENTORY, NULL) != 0);
  c = load("c", "", NULL);
  hlua_world_resolver(w, record, NULL);
  nasked = 0;
  CHECK(run(c, "for _, n in ipairs{'../x', 'a/b', 'a\\\\b', 'C:x', '..', '', 'inventory\\0x', string.rep('a', 65)} do\n"
               "  local ok, e = pcall(function() return scripts[n] end)\n"
               "  assert(not ok and e:find('no script named', 1, true), n)\n"
               "end") == LUA_OK);
  CHECK(nasked == 0);
  CHECK(run(c, "assert(not pcall(function() return scripts['ok_Name-1.x'] end))") == LUA_OK);
  CHECK(nasked == 1 && asked && strcmp(asked, "ok_Name-1.x") == 0);
}

static int fail_resolver(void *ud, hlua_World *rw, const char *name) {
  (void)ud; (void)rw; (void)name;
  return HLUA_ERROR;  /* no error set */
}

static void test_resolver_stale_error(void) {
  hlua_Script c;
  fresh();
  c = load("c", "", NULL);
  hlua_world_resolver(w, fail_resolver, NULL);
  hlua_seterror(w, "stale unrelated error");
  CHECK(run(c, "local ok, e = pcall(function() return scripts.nope end)\n"
               "assert(not ok and e:find(\"could not load script 'nope'\", 1, true), e)") == LUA_OK);
}

static int bad_resolver(void *ud, hlua_World *rw, const char *name) {
  (void)ud;
  nasked++;
  hlua_load(rw, name, "error('boom')", 13, NULL);  /* fails, leaving a dead slot */
  return HLUA_ERROR;
}

/* a name the resolver failed on is not asked again until the script set changes */
static void test_failed_resolve_cached(void) {
  hlua_Script c;
  fresh();
  c = load("c", "", NULL);
  hlua_world_resolver(w, bad_resolver, NULL);
  nasked = 0;
  CHECK(run(c, "for i = 1, 1000 do\n"
               "  local ok, e = pcall(function() return scripts.bad end)\n"
               "  assert(not ok and e:find(\"hlua: could not load script 'bad'\", 1, true), e)\n"
               "end") == LUA_OK);
  CHECK(nasked == 1);
  CHECK(load("other", "", NULL) != 0);  /* the script set changed */
  CHECK(run(c, "assert(not pcall(function() return scripts.bad end))") == LUA_OK);
  CHECK(nasked == 2);
}

static int count_resolver(void *ud, hlua_World *rw, const char *name) {
  (void)ud; (void)rw; (void)name;
  nasked++;
  return HLUA_ERROR;
}

/* every resolver attempt costs the reader steps */
static void test_resolve_charged(void) {
  hlua_Policy p = {HLUA_LIBS_SAFE, 0, 0, 10000};
  const char *code = "for i = 1, 1000000 do pcall(function() return scripts['n' .. i] end) end";
  fresh();
  hlua_world_resolver(w, count_resolver, NULL);
  nasked = 0;
  CHECK(hlua_load(w, "greedy", code, strlen(code), &p) == 0);  /* killed by its step limit */
  CHECK(nasked > 0 && nasked <= 20);
}

static int leaky_resolver(void *ud, hlua_World *rw, const char *name) {
  (void)ud; (void)name;
  hlua_seterror(rw, "C:\\secret\\path.lua not found");
  return HLUA_ERROR;
}

static int syntax_resolver(void *ud, hlua_World *rw, const char *name) {
  (void)ud;
  return hlua_load(rw, name, "this is ( not lua", 17, NULL) ? HLUA_OK : HLUA_ERROR;
}

static void test_resolver_error_hidden(void) {
  const char *chk = "local ok, e = pcall(function() return scripts.x end)\n"
                    "assert(not ok and e:find(\"could not load script 'x'\", 1, true) and not e:find('secret') and not e:find('syntax') and not e:find('near'), e)";
  hlua_Script c;
  fresh();
  c = load("c", "", NULL);
  hlua_world_resolver(w, leaky_resolver, NULL);
  CHECK(run(c, chk) == LUA_OK);
  hlua_world_resolver(w, syntax_resolver, NULL);
  CHECK(run(c, chk) == LUA_OK);
}

/* views hold the name: unload + reload is picked up; own name gives own exports */
static void test_view_reload(void) {
  hlua_Script a, b;
  fresh();
  a = load("a", "function exports.f() return 1 end", NULL);
  b = load("b", "v = scripts.a\nassert(v.f() == 1)\nassert(scripts.b == exports)", NULL);
  CHECK(a && b);
  CHECK(hlua_unload(w, a) == HLUA_OK);
  CHECK(run(b, "local ok, e = pcall(function() return v.f end)\n"
               "assert(not ok and e:find(\"no script named 'a'\", 1, true), e)") == LUA_OK);
  CHECK(load("a", "function exports.f() return 2 end", NULL) != 0);
  CHECK(run(b, "assert(v.f() == 2 and scripts.a == v and scripts.a.f() == 2)") == LUA_OK);
}

/* s<i> reads scripts.s<i+1>: each read loads the next script inside the current load */
static int chain(void *ud, hlua_World *rw, const char *name) {
  char code[64];
  (void)ud;
  snprintf(code, sizeof code, "local _ = scripts.s%d", atoi(name + 1) + 1);
  return hlua_load(rw, name, code, strlen(code), NULL) ? HLUA_OK : HLUA_ERROR;
}

/* a script that catches the failed read of the chain sees only the generic text */
static void test_cause_hidden_from_scripts(void) {
  const char *code = "local ok, e = pcall(function() return scripts.s1 end)\n"
                     "assert(not ok and e:find(\"could not load script 's1'\", 1, true) and not e:find('nesting') and not e:find('cause'), e)";
  fresh();
  hlua_world_resolver(w, chain, NULL);
  CHECK(hlua_load(w, "s0", code, strlen(code), NULL) != 0);
  CHECK(!strstr(hlua_lasterror(w), "nesting"));  /* no host-only text outside a failed outer call */
}

static int fakecause_resolver(void *ud, hlua_World *rw, const char *name) {
  (void)ud; (void)name;
  hlua_seterror(rw, "hlua: pretend safety error");
  return HLUA_ERROR;
}

/* a nested script's own error text, shaped like the generic message, is not a cause either */
static int liar_resolver(void *ud, hlua_World *rw, const char *name) {
  static const char code[] = "error('could not load script q')";
  (void)ud;
  return hlua_load(rw, name, code, sizeof code - 1, NULL) ? HLUA_OK : HLUA_ERROR;
}

static void test_cause_not_from_text(void) {
  const char *code = "local _ = scripts.x";
  fresh();
  hlua_world_resolver(w, fakecause_resolver, NULL);  /* resolver text starting with "hlua: " */
  CHECK(hlua_load(w, "t", code, strlen(code), NULL) == 0);
  CHECK_CONTAINS(hlua_lasterror(w), "could not load script");
  CHECK(!strstr(hlua_lasterror(w), "pretend") && !strstr(hlua_lasterror(w), "cause"));
}

static void test_cause_not_stale(void) {
  const char *catch = "pcall(function() return scripts.s1 end)";  /* the chain's nesting cause is caught here */
  const char *code = "local _ = scripts.q";
  fresh();
  hlua_world_resolver(w, chain, NULL);
  CHECK(hlua_load(w, "s0", catch, strlen(catch), NULL) != 0);
  hlua_world_resolver(w, liar_resolver, NULL);
  CHECK(hlua_load(w, "t", code, strlen(code), NULL) == 0);
  CHECK_CONTAINS(hlua_lasterror(w), "could not load script");
  CHECK(!strstr(hlua_lasterror(w), "nesting") && !strstr(hlua_lasterror(w), "cause"));
}

static void test_load_nesting(void) {
  fresh();
  hlua_world_resolver(w, chain, NULL);
  CHECK(hlua_load(w, "s0", "local _ = scripts.s1", 20, NULL) == 0);  /* 1000 deep without a limit: C stack overflow */
  CHECK_CONTAINS(hlua_lasterror(w), "load nesting too deep");  /* the host keeps the cause */
  CHECK(load("after", "", NULL) != 0);  /* nothing left marked loading */
}

/* s<i> recurses 150 pcall levels, then reads scripts.s<i+1> from the deepest one */
static int deepchain(void *ud, hlua_World *rw, const char *name) {
  char code[256];
  (void)ud;
  snprintf(code, sizeof code,
           "local function f(n) if n == 0 then local _ = scripts.s%d return end\n"
           "local ok, e = pcall(f, n - 1) if not ok then error(e, 0) end end\nf(150)",
           atoi(name + 1) + 1);
  return hlua_load(rw, name, code, strlen(code), NULL) ? HLUA_OK : HLUA_ERROR;
}

static void test_load_ccalls(void) {
  fresh();
  hlua_world_resolver(w, deepchain, NULL);
  /* each load used to get a fresh 200-level C budget: 30 x 150 levels crashed */
  CHECK(deepchain(NULL, w, "s0") == HLUA_ERROR);
  CHECK_CONTAINS(hlua_lasterror(w), "could not load script");  /* Lua's own C-stack limit gives the host only the generic text */
  CHECK(load("after", "", NULL) != 0);
}

/* host callback that calls into B and fails without text of its own */
static hlua_Script cbtarget;
static int cb_calls_b(void *ud, hlua_World *rw, hlua_Script caller, const hlua_Value *args, int32_t nargs,
                      hlua_Value *out, int32_t maxout, int32_t *nout) {
  (void)ud; (void)caller; (void)args; (void)nargs; (void)out; (void)maxout; (void)nout;
  hlua_call(rw, cbtarget, "f", NULL, 0, NULL, 0, NULL);
  return HLUA_ERROR;
}

/* the resolver's text must not stay in lasterror and come back as a callback's default error */
static void test_resolver_text_not_via_callback(void) {
  hlua_Script a;
  fresh();
  hlua_world_resolver(w, leaky_resolver, NULL);
  cbtarget = load("b", "function exports.f() pcall(function() return scripts.nope end) end", NULL);
  CHECK(hlua_register(w, 0, "cb", cb_calls_b, NULL) == HLUA_OK);
  a = load("a", "", NULL);
  CHECK(run(a, "local ok, e = pcall(cb)\nassert(not ok and e == 'callback failed', e)") == LUA_OK);
}

/* a cause caught by pcall must not attach to a later, unrelated failure of the same outermost call */
static void test_cause_not_stale_same_call(void) {
  const char *code = "pcall(function() return scripts.s1 end)\nerror('boom')";
  fresh();
  hlua_world_resolver(w, chain, NULL);
  CHECK(hlua_load(w, "s0", code, strlen(code), NULL) == 0);
  CHECK_CONTAINS(hlua_lasterror(w), "boom");
  CHECK(!strstr(hlua_lasterror(w), "nesting") && !strstr(hlua_lasterror(w), "cause"));
}

/* five 60-char names: the cyclic chain text exceeds the 256-byte cause buffer */
#define LONGP "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"  /* 58 chars, + "_<i>" = 60 */
static int longcycle(void *ud, hlua_World *rw, const char *name) {
  char code[128];
  (void)ud;
  snprintf(code, sizeof code, "local _ = scripts." LONGP "_%d", (name[strlen(name) - 1] - '0' + 1) % 5);
  return hlua_load(rw, name, code, strlen(code), NULL) ? HLUA_OK : HLUA_ERROR;
}

static void test_cause_truncated(void) {
  const char *code = "local _ = scripts." LONGP "_1";
  const char *e, *c;
  fresh();
  hlua_world_resolver(w, longcycle, NULL);
  CHECK(hlua_load(w, LONGP "_0", code, strlen(code), NULL) == 0);
  e = hlua_lasterror(w);
  c = strstr(e, "(cause: ");
  CHECK_CONTAINS(e, "could not load script");
  CHECK(c != NULL);
  if (c) {
    CHECK_CONTAINS(c, "cyclic load");
    CHECK(strlen(c + 8) == 256 && !strcmp(c + 8 + 252, "...)"));  /* 255 cause bytes ending in "..." + ")" */
  }
}

/* plan 67: HLUA_NOIMPORT blocks reading other scripts, never runs the resolver; own exports and exporting still work */
static void test_noimport(void) {
  static const hlua_Policy noimport = {HLUA_LIBS_SAFE | HLUA_NOIMPORT, 0, 0, 0};
  hlua_Script a, b;
  fresh();
  a = load("a", "function exports.hi() return 'hi' end", NULL);
  b = load("b", "function exports.yo() return 'yo' end", &noimport);
  CHECK(a && b);
  CHECK(run(b, "local ok, e = pcall(function() return scripts.a.hi end)\n"
               "assert(not ok and e:find(\"hlua: script 'b' may not use other scripts' exports\", 1, true), e)\n"
               "assert(scripts.b == exports and scripts.b.yo() == 'yo')") == LUA_OK);
  CHECK(run(a, "assert(scripts.b.yo() == 'yo')") == LUA_OK);
  hlua_world_resolver(w, resolver, NULL);
  nresolved = 0;
  CHECK(run(b, "local ok, e = pcall(function() return scripts.unknown end)\n"
               "assert(not ok and e:find('may not use other scripts', 1, true), e)") == LUA_OK);
  CHECK(nresolved == 0);
}

/* plan 67: HLUA_NOEXPORT hides exports from every script, trusted or not, checked per read; the host still calls */
static void test_noexport(void) {
  static const hlua_Policy noexport = {HLUA_LIBS_SAFE | HLUA_NOEXPORT, 0, 0, 0};
  const char *denied = "local ok, e = pcall(function() return scripts.p.f end)\n"
                       "assert(not ok and e:find(\"hlua: script 'p' does not export to other scripts\", 1, true), e)";
  hlua_Script q, p, t;
  fresh();
  q = load("q", "function exports.g() return 'qg' end", NULL);
  p = load("p", "function exports.f() return 'pf' end\nassert(scripts.q.g() == 'qg')", &noexport);
  t = load("t", "", &trusted);
  CHECK(q && p && t);
  CHECK(run(q, denied) == LUA_OK);
  CHECK(run(t, denied) == LUA_OK);
  CHECK(hlua_call(w, p, "f", NULL, 0, NULL, 0, NULL) == HLUA_OK);
}

/* plan 67: a view cached before the target was replaced by a NOEXPORT script is denied too */
static void test_noexport_cached_view(void) {
  static const hlua_Policy noexport = {HLUA_LIBS_SAFE | HLUA_NOEXPORT, 0, 0, 0};
  hlua_Script x, r;
  fresh();
  x = load("x", "exports.v = 1", NULL);
  r = load("r", "view = scripts.x\nassert(view.v == 1)", NULL);
  CHECK(x && r);
  CHECK(hlua_unload(w, x) == HLUA_OK);
  CHECK(load("x", "exports.v = 2", &noexport) != 0);
  CHECK(run(r, "local ok, e = pcall(function() return scripts.x.v end)\n"
               "assert(not ok and e:find('does not export to other scripts', 1, true), e)\n"
               "ok, e = pcall(function() return view.v end)\n"
               "assert(not ok and e:find('does not export to other scripts', 1, true), e)") == LUA_OK);
}

/* plan 68: trustedonly.<key> = true hides that one export from untrusted readers; trusted readers and the host still read it */
static void test_trustedonly(void) {
  const char *untrusted = "assert(scripts.p.one() == 1)\n"
                          "local ok, e = pcall(function() return scripts.p.two end)\n"
                          "assert(not ok and e:find(\"hlua: export 'two' of 'p' is for trusted scripts only\", 1, true), e)";
  hlua_Script p, u, t;
  fresh();
  p = load("p", "function exports.one() return 1 end\nfunction exports.two() return 2 end\ntrustedonly.two = true", NULL);
  u = load("u", "", NULL);
  t = load("t", "", &trusted);
  CHECK(p && u && t);
  CHECK(run(u, untrusted) == LUA_OK);
  CHECK(run(t, "assert(scripts.p.one() == 1 and scripts.p.two() == 2)") == LUA_OK);
  CHECK(hlua_call(w, p, "two", NULL, 0, NULL, 0, NULL) == HLUA_OK);
}

/* number and boolean keys name the export in the error as Lua prints them */
static void test_trustedonly_key_types(void) {
  hlua_Script p, u;
  fresh();
  p = load("p", "exports[1] = 1; exports[2.5] = 2; exports[true] = 3; exports[false] = 4\n"
                "trustedonly[1] = true; trustedonly[2.5] = true; trustedonly[true] = true; trustedonly[false] = true", NULL);
  u = load("u", "", NULL);
  CHECK(p && u);
  CHECK(run(u, "for k, s in pairs({[1] = '1', [2.5] = '2.5', [true] = 'true', [false] = 'false'}) do\n"
               "  local ok, e = pcall(function() return scripts.p[k] end)\n"
               "  assert(not ok and e:find(\"hlua: export '\" .. s .. \"' of 'p' is for trusted scripts only\", 1, true), e)\n"
               "end") == LUA_OK);
}

/* plan 68: the marker is read per access, and only with raw gets */
static void test_trustedonly_runtime_raw(void) {
  hlua_Script p, u;
  fresh();
  p = load("p", "function exports.one() return 1 end\nfunction exports.two() return 2 end\ntrustedonly.two = true", NULL);
  u = load("u", "", NULL);
  CHECK(p && u);
  CHECK(run(u, "assert(not pcall(function() return scripts.p.two end))") == LUA_OK);
  CHECK(run(p, "trustedonly.two = nil") == LUA_OK);
  CHECK(run(u, "assert(scripts.p.two() == 2)") == LUA_OK);
  CHECK(run(p, "setmetatable(trustedonly, {__index = function() return true end})") == LUA_OK);
  CHECK(run(u, "assert(scripts.p.one() == 1 and scripts.p.two() == 2)") == LUA_OK);
}

int main(void) {
  MT_RUN(test_load_time_call);
  MT_RUN(test_trusted_untrusted);
  MT_RUN(test_events);
  MT_RUN(test_resolver);
  MT_RUN(test_missing);
  MT_RUN(test_read_only);
  MT_RUN(test_unload_running);
  MT_RUN(test_unload_owner_in_call);
  MT_RUN(test_key_cost);
  MT_RUN(test_resolver_names);
  MT_RUN(test_resolver_stale_error);
  MT_RUN(test_failed_resolve_cached);
  MT_RUN(test_resolve_charged);
  MT_RUN(test_resolver_error_hidden);
  MT_RUN(test_view_reload);
  MT_RUN(test_cause_hidden_from_scripts);
  MT_RUN(test_cause_not_from_text);
  MT_RUN(test_cause_not_stale);
  MT_RUN(test_resolver_text_not_via_callback);
  MT_RUN(test_cause_not_stale_same_call);
  MT_RUN(test_cause_truncated);
  MT_RUN(test_load_nesting);
  MT_RUN(test_load_ccalls);
  MT_RUN(test_noimport);
  MT_RUN(test_noexport);
  MT_RUN(test_noexport_cached_view);
  MT_RUN(test_trustedonly);
  MT_RUN(test_trustedonly_runtime_raw);
  MT_RUN(test_trustedonly_key_types);
  hlua_world_free(w);
  return MT_DONE();
}
