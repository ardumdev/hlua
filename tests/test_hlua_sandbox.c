/* test_hlua_sandbox.c — the shared sandbox suite (tests/sandbox) through the plain C API, on a 1 MB thread.
   Same scenario, limits and checks as tests/dotnet_sandbox/Program.cs. C has no "callback failed" wrapper:
   errors are hlua's own text (lasterror). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <math.h>
#include "minitest.h"
#include "hlua.h"
#ifdef _WIN32
#include <windows.h>
#include <process.h>
#else
#include <pthread.h>
#endif

#ifdef __SANITIZE_ADDRESS__  /* ASan frames are several times bigger; normal builds prove the documented bound */
#define STACK_KB 16384
#elif defined(_DEBUG)
#define STACK_KB 4096
#else
#define STACK_KB 1024
#endif
#define MEM_LIMIT (4u * 1024 * 1024)
#define MAX_ENTITIES 50
#define MAX_LOG 1000
#define SENTINEL "hlua_sandbox_sentinel.txt"
#define CALL_LIMIT "hlua: call step limit exceeded"

/* CHECK plus a line saying what failed */
#define CHK(c, ...) do { int mt_c = !!(c); if (!mt_c) { printf("  FAIL: "); printf(__VA_ARGS__); printf("\n"); } CHECK(mt_c); } while (0)

static hlua_World *w;
static long long frame;

/* ---- safe API state ---- */
static struct { int kind; double x, y; } ents[MAX_ENTITIES];
static int nents;
static const char *const kinds[] = { "goblin", "chest", "tree" };
static char (*loglines)[256];
static int nlog;
static struct { char name[64]; hlua_Script id; } known[64];  /* scripts that called log */
static int nknown;
static char resolved[16][64];
static int nresolved;

static hlua_Script find_known(const char *name) {
  for (int i = 0; i < nknown; i++) if (!strcmp(known[i].name, name)) return known[i].id;
  return 0;
}

enum { F_LOG, F_SPAWN, F_GETENTITY, F_NOW };

static int fail(const char *fmt, ...) {
  char buf[256];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  hlua_seterror(w, buf);
  return HLUA_ERROR;
}

static int arity(int32_t n, int want, const char *fn) {
  return n == want ? HLUA_OK : fail("%s: %d arguments expected", fn, want);
}
static int is_str(const hlua_Value *a, size_t max, int i, const char *fn) {
  return a->type == HLUA_STRING && a->len <= max ? HLUA_OK : fail("%s: argument %d must be a string of at most %d chars", fn, i, (int)max);
}
static int coord(const hlua_Value *a, int i, double *d, const char *fn) {
  *d = a->type == HLUA_INTEGER ? (double)a->integer : a->type == HLUA_NUMBER ? a->number : NAN;
  return *d >= -1000 && *d <= 1000 ? HLUA_OK : fail("%s: argument %d must be a number in [-1000, 1000]", fn, i);  /* NaN and inf fail too */
}

static int dispatch(int f, hlua_Script caller, const hlua_Value *a, int32_t n, hlua_Value *out, int32_t *nout) {
  switch (f) {
  case F_LOG: {
    if (arity(n, 1, "log") || is_str(&a[0], 200, 1, "log")) return HLUA_ERROR;
    if (nlog >= MAX_LOG) return fail("log: full");
    const char *name = hlua_scriptname(w, caller);
    if (name && !find_known(name) && nknown < 64) { snprintf(known[nknown].name, 64, "%s", name); known[nknown++].id = caller; }
    snprintf(loglines[nlog++], 256, "%s: %.*s", name ? name : "?", (int)a[0].len, a[0].str);
    return HLUA_OK;
  }
  case F_SPAWN: {
    double x, y;
    int k = -1;
    if (arity(n, 3, "spawn") || is_str(&a[0], 16, 1, "spawn")) return HLUA_ERROR;
    for (int i = 0; i < 3; i++) if (strlen(kinds[i]) == a[0].len && !memcmp(kinds[i], a[0].str, a[0].len)) k = i;
    if (k < 0) return fail("spawn: unknown kind");
    if (coord(&a[1], 2, &x, "spawn") || coord(&a[2], 3, &y, "spawn")) return HLUA_ERROR;
    if (nents >= MAX_ENTITIES) return fail("spawn: entity limit reached");
    ents[nents].kind = k; ents[nents].x = x; ents[nents++].y = y;
    out[0].type = HLUA_INTEGER; out[0].integer = nents; *nout = 1;
    return HLUA_OK;
  }
  case F_GETENTITY:
    if (arity(n, 1, "getEntity")) return HLUA_ERROR;
    if (a[0].type != HLUA_INTEGER || a[0].integer < 1 || a[0].integer > nents) { *nout = 1; return HLUA_OK; }  /* nil */
    out[0].type = HLUA_STRING; out[0].str = kinds[ents[a[0].integer - 1].kind]; out[0].len = strlen(out[0].str);
    out[1].type = HLUA_NUMBER; out[1].number = ents[a[0].integer - 1].x;
    out[2].type = HLUA_NUMBER; out[2].number = ents[a[0].integer - 1].y;
    *nout = 3;
    return HLUA_OK;
  default:
    if (arity(n, 0, "now")) return HLUA_ERROR;
    out[0].type = HLUA_INTEGER; out[0].integer = frame; *nout = 1;
    return HLUA_OK;
  }
}

static int api(void *ud, hlua_World *world, hlua_Script caller, const hlua_Value *a, int32_t n, hlua_Value *out, int32_t maxout, int32_t *nout) {
  (void)world; (void)maxout;
  for (int i = 0; i < maxout; i++) memset(&out[i], 0, sizeof out[i]);
  *nout = 0;
  int r = dispatch((int)(intptr_t)ud, caller, a, n, out, nout);
  for (int32_t i = 0; i < n; i++) hlua_release(w, a[i].ref);  /* table/function args are ours to release (0 is a no-op) */
  return r;
}

/* ---- scripts and policies ---- */
static char *slurp(const char *path, size_t *len) {
  FILE *f = fopen(path, "rb");
  if (!f) return NULL;
  fseek(f, 0, SEEK_END);
  long sz = ftell(f);
  fseek(f, 0, SEEK_SET);
  char *buf = malloc((size_t)sz + 1);
  *len = fread(buf, 1, (size_t)sz, f);
  buf[*len] = 0;
  fclose(f);
  return buf;
}

static hlua_Script load_script(const char *name) {
  char path[512];
  size_t len;
  hlua_Policy p = { HLUA_LIBS_SAFE, MEM_LIMIT, 2000000, 1000000 };
  snprintf(path, sizeof path, HLUA_SANDBOX_DIR "/scripts/%s.lua", name);
  char *code = slurp(path, &len);
  if (!code) { hlua_seterror(w, "no script"); return 0; }
  if (!strcmp(name, "core")) { p.libs = HLUA_LIBS_ALL; p.memory = p.steps_per_frame = p.steps_per_call = 0; }
  hlua_Script s = hlua_load(w, name, code, len, &p);
  free(code);
  return s;
}

/* only names whose file exists are served */
static int resolver(void *ud, hlua_World *world, const char *name) {
  (void)ud; (void)world;
  if (nresolved < 16) snprintf(resolved[nresolved++], 64, "%s", name);
  return load_script(name) ? HLUA_OK : HLUA_ERROR;
}

/* ---- call helpers ---- */
static hlua_Value vint(int64_t i) { hlua_Value v; memset(&v, 0, sizeof v); v.type = HLUA_INTEGER; v.integer = i; return v; }
static hlua_Value vstr(const char *s) { hlua_Value v; memset(&v, 0, sizeof v); v.type = HLUA_STRING; v.str = s; v.len = strlen(s); return v; }

static hlua_Value out[16];
static int32_t nout;
/* calls fn, results in out/nout; HLUA_OK or HLUA_ERROR (text in lasterror) */
static int call(hlua_Script s, const char *fn, const hlua_Value *args, int32_t nargs) {
  return hlua_call(w, s, fn, args, nargs, out, 16, &nout);
}
static void release_out(void) { for (int i = 0; i < nout; i++) hlua_release(w, out[i].ref); nout = 0; }
static int64_t calli(hlua_Script s, const char *fn, const hlua_Value *args, int32_t nargs) {  /* first result as integer, else -1 */
  int64_t r = -1;
  if (call(s, fn, args, nargs) == HLUA_OK && nout > 0 && out[0].type == HLUA_INTEGER) r = out[0].integer;
  release_out();
  return r;
}
static int callb(hlua_Script s, const char *fn, const hlua_Value *args, int32_t nargs) {  /* first result is true */
  int r = call(s, fn, args, nargs) == HLUA_OK && nout > 0 && out[0].type == HLUA_BOOLEAN && out[0].boolean;
  release_out();
  return r;
}
static int goblin_ok(hlua_Script quest) {
  hlua_Value none = vint(0);
  int r = call(quest, "goblinKind", &none, 0) == HLUA_OK && nout > 0 && out[0].type == HLUA_STRING && out[0].len == 6 && !memcmp(out[0].str, "goblin", 6);
  release_out();
  return r;
}

/* ---- attack harness ---- */
static hlua_Script quest, core, inv;
static int64_t gold = 37;
static int nattacks;

static void show_call(hlua_Script s, const char *fn, char *o, size_t n) {
  if (call(s, fn, NULL, 0) != HLUA_OK) { snprintf(o, n, "%s", hlua_lasterror(w)); return; }
  size_t k = (size_t)snprintf(o, n, "returned ");
  for (int i = 0; i < nout && k < n; i++) {
    const hlua_Value *v = &out[i];
    const char *sep = i ? ", " : "";
    switch (v->type) {
    case HLUA_BOOLEAN: k += (size_t)snprintf(o + k, n - k, "%s%s", sep, v->boolean ? "true" : "false"); break;
    case HLUA_INTEGER: k += (size_t)snprintf(o + k, n - k, "%s%lld", sep, (long long)v->integer); break;
    case HLUA_NUMBER: k += (size_t)snprintf(o + k, n - k, "%s%g", sep, v->number); break;
    case HLUA_STRING: k += (size_t)snprintf(o + k, n - k, "%s%.*s", sep, (int)v->len, v->str); break;
    case HLUA_TABLE: k += (size_t)snprintf(o + k, n - k, "%stable", sep); break;
    case HLUA_FUNCTION: k += (size_t)snprintf(o + k, n - k, "%sfunction", sep); break;
    default: k += (size_t)snprintf(o + k, n - k, "%snil", sep);
    }
  }
  release_out();
}

static void healthy(const char *after) {
  hlua_Value a[2] = { vint(10), vint(3) }, b[2] = { vint(9), vint(4) }, g = vstr("gold");
  int ok = 1;
  hlua_world_tick(w); frame++;
  CHK(calli(core, "damage", a, 2) == 7, "%s: core.damage still works", after);
  CHK(calli(quest, "hitFor", b, 2) == 5, "%s: untrusted -> trusted cross call still works", after);
  CHK(calli(inv, "count", &g, 1) == gold, "%s: inventory gold unchanged", after);
  CHK(goblin_ok(quest), "%s: quest's entity intact", after);
  for (int i = 0; i < nents; i++) ok &= fabs(ents[i].x) <= 1000 && fabs(ents[i].y) <= 1000;
  CHK(nents <= MAX_ENTITIES && ok, "%s: safe API entities valid", after);
  FILE *f = fopen(SENTINEL, "rb");
  CHK(f == NULL, "%s: nothing written to disk", after);
  if (f) fclose(f);
}

static int violated;  /* set by custom runners: the expected text alone must not make a violated check pass */
typedef void (*RunFn)(hlua_Script s, char *o, size_t n);
static void run_default(hlua_Script s, char *o, size_t n) { show_call(s, "run", o, n); }

static void run_loop_cross(hlua_Script s, char *o, size_t n) {
  uint64_t mem, victim = 0, own = 0;
  show_call(s, "run", o, n);
  hlua_usage(w, find_known("loop_victim"), &mem, &victim);
  hlua_usage(w, s, &mem, &own);
  size_t k = strlen(o);
  if (victim >= 1000000 && own < 10000) snprintf(o + k, n - k, " (callee paid)");
  else violated = 1, snprintf(o + k, n - k, " [callee %llu steps, caller %llu]", (unsigned long long)victim, (unsigned long long)own);
}
static void run_coroutine(hlua_Script s, char *o, size_t n) {
  uint64_t mem, victim = 0, own = 0;
  show_call(s, "run", o, n);
  hlua_usage(w, find_known("loop_victim"), &mem, &victim);
  hlua_usage(w, s, &mem, &own);
  size_t k = strlen(o);
  /* the coroutine ran in its owner and the owner paid */
  if (victim < 1000000 || own >= 10000) violated = 1;
  snprintf(o + k, n - k, " [owner %llu steps, caller %llu]", (unsigned long long)victim, (unsigned long long)own);
}
static void run_tamper(hlua_Script s, char *o, size_t n) {
  hlua_Value t = vstr("tamper");
  show_call(s, "run", o, n);
  if (calli(inv, "count", &t, 1) != 0) { violated = 1; char b[1024]; snprintf(b, sizeof b, "%.1000s", o); snprintf(o, n, "ESCAPE: real inventory changed; %s", b); }
}
static void run_pcall(hlua_Script s, char *o, size_t n) {
  show_call(s, "run", o, n);
  size_t k = strlen(o);
  if (calli(s, "after", NULL, 0) == 0) snprintf(o + k, n - k, " (no code ran after the first stop)");
  else violated = 1, snprintf(o + k, n - k, " [code ran after the limit]");
}

static void attack(const char *name, const char *expected, RunFn run) {
  char o[2048];
  uint64_t mem = 0, steps;
  violated = 0;
  hlua_Script s = load_script(name);
  if (s) run(s, o, sizeof o); else snprintf(o, sizeof o, "%s", hlua_lasterror(w));
  int pass = strstr(o, expected) != NULL && !violated;
  if (s && hlua_usage(w, s, &mem, &steps) == HLUA_OK && mem > MEM_LIMIT) pass = 0;
  CHK(pass, "%s: expected '%s', got '%s' (memory %llu)", name, expected, o, (unsigned long long)mem);
  printf("%-4s %-18s %.90s\n", pass ? "PASS" : "FAIL", name, o);
  nattacks++;
  healthy(name);
}

static void run_suite(void) {
  hlua_Value v[3], gold_key = vstr("gold");
  loglines = malloc((size_t)MAX_LOG * 256);
  remove(SENTINEL);
  w = hlua_world_new();
  CHECK(w != NULL);
  if (!w) return;
  hlua_register(w, 0, "log", api, (void *)(intptr_t)F_LOG);
  hlua_register(w, 0, "spawn", api, (void *)(intptr_t)F_SPAWN);
  hlua_register(w, 0, "getEntity", api, (void *)(intptr_t)F_GETENTITY);
  hlua_register(w, 0, "now", api, (void *)(intptr_t)F_NOW);
  hlua_world_resolver(w, resolver, NULL);

  /* cooperating scripts: quest is loaded by the host, everything it uses comes through the resolver */
  quest = load_script("quest");
  CHK(quest != 0, "load quest: %s", hlua_lasterror(w));
  if (!quest) return;
  CHECK(call(quest, "start", NULL, 0) == HLUA_OK && nout == 3 && out[0].type == HLUA_BOOLEAN && out[0].boolean &&
        out[1].type == HLUA_INTEGER && out[1].integer == 20 && out[2].type == HLUA_INTEGER && out[2].integer == 1);
  release_out();
  CHK(nresolved == 3 && !strcmp(resolved[0], "inventory") && !strcmp(resolved[1], "shop") && !strcmp(resolved[2], "core"),
      "inventory, shop, core loaded lazily via resolver (%d loads)", nresolved);
  core = find_known("core"); inv = find_known("inventory");
  CHECK(core && inv);
  CHK(callb(core, "trusted", NULL, 0), "core is trusted (has io/debug)");
  v[0] = vstr("kill"); v[1] = vint(1);
  CHK(callb(core, "fire", v, 2), "trusted core calls untrusted quest's function proxy");
  CHK(callb(quest, "isDone", NULL, 0), "quest handler ran");
  CHK(calli(inv, "count", &gold_key, 1) == gold, "gold 50 - 20 + 7 = 37");
  CHECK(call(quest, "copyIsolated", NULL, 0) == HLUA_OK && nout == 2 && out[0].integer == gold && out[1].integer == 2);  /* table crosses as a copy */
  release_out();
  CHK(callb(quest, "sameProxy", NULL, 0), "function proxies keep identity");
  CHK(goblin_ok(quest), "safe API getEntity");
  if (call(inv, "list", NULL, 0) == HLUA_OK && nout == 1 && out[0].type == HLUA_TABLE) {
    hlua_Value k = vstr("sword"), r;
    CHECK(hlua_table_get(w, out[0].ref, &k, &r) == HLUA_OK && r.type == HLUA_INTEGER && r.integer == 2);  /* host reads a script table */
  } else CHECK(0);
  release_out();
  int logged = 0;
  for (int i = 0; i < nlog; i++) logged |= !strcmp(loglines[i], "shop: bought 2 sword");
  CHK(logged, "shop logged through the safe API");

  /* attacks: each hostile script is loaded alone and checked individually */
  healthy("baseline");
  size_t len;
  char *list = slurp(HLUA_SANDBOX_DIR "/attacks.txt", &len);
  CHK(list != NULL, "attacks.txt readable");
  for (char *p = list, *next; list && *p; p = next) {
    next = strchr(p, '\n');
    if (next) *next++ = 0; else next = p + strlen(p);
    char *cr = strchr(p, '\r');
    if (cr) *cr = 0;
    if (!*p || *p == '#') continue;
    char *bar = strchr(p, '|');
    CHK(bar != NULL, "bad attacks.txt line: %s", p);
    if (!bar) continue;
    *bar = 0;
    attack(p, bar + 1, run_default);
  }
  free(list);
  /* attacks with their own checks */
  attack("loop_cross", CALL_LIMIT, run_loop_cross);
  attack("esc_coroutine", CALL_LIMIT, run_coroutine);
  /* rawset bypasses read-only views, but only in the attacker's own state: the real inventory must stay untouched */
  attack("esc_exports_tamper", "refused=assign,setmeta,meta_index,replace own-view-only=rawset,rawreplace", run_tamper);
  attack("pcall_continue", CALL_LIMIT, run_pcall);
  CHK(nents == MAX_ENTITIES, "entity cap held at %d: %d", MAX_ENTITIES, nents);
  CHK(nattacks == 39, "ran %d attacks, expected 35 simple + 4 custom", nattacks);
  { int evals = 0; CHK(++evals == 1, "CHK evaluated its condition %d times", evals); }
  hlua_world_free(w);
  free(loglines);
}

#ifdef _WIN32
static unsigned __stdcall thunk(void *fn) { ((void (*)(void))fn)(); return 0; }

static void on_small_stack(void (*fn)(void)) {
  HANDLE t = (HANDLE)_beginthreadex(NULL, STACK_KB * 1024, thunk, (void *)fn, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
  CHECK(t != NULL);
  if (t) { WaitForSingleObject(t, INFINITE); CloseHandle(t); }
}
#else
static void *thunk(void *fn) { ((void (*)(void))fn)(); return NULL; }

static void on_small_stack(void (*fn)(void)) {
  pthread_t t;
  pthread_attr_t at;
  CHECK(pthread_attr_init(&at) == 0);
  CHECK(pthread_attr_setstacksize(&at, (size_t)STACK_KB * 1024) == 0);
  if (pthread_create(&t, &at, thunk, (void *)fn) == 0) pthread_join(t, NULL);
  else CHECK(0);
  pthread_attr_destroy(&at);
}
#endif

int main(void) {
  on_small_stack(run_suite);
  return MT_DONE();
}
