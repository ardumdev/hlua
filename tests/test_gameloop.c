/* test_gameloop.c — the C host of the shared gameloop scenario (tests/gameloop/SPEC.md): a fake game loop
   of 900 frames over cooperating and hostile mods. Rust and C# hosts follow the same SPEC and expected.txt. */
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

/* hlua's documented minimum native stack (doc/hlua.md); Debug and ASan frames are bigger, as in test_hlua_stack.c */
#ifdef __SANITIZE_ADDRESS__
#define STACK_KB 16384
#elif defined(_DEBUG)
#define STACK_KB 4096
#else
#define STACK_KB 1024
#endif

#define DIR HLUA_GAMELOOP_DIR
#define FRAMES 900
#define MB (1024u * 1024u)
#define MAX_ALIVE 64
#define MAX_SCRIPTS 32

#define CHK(c, ...) do { int mt_c = !!(c); if (!mt_c) { printf("  FAIL: "); printf(__VA_ARGS__); printf("\n"); } CHECK(mt_c); } while (0)

static hlua_World *w;
static long long frame;

/* ---- host state ---- */
typedef struct { char name[64]; hlua_Script id, last; int limited, logs, errors; long long errframe; char lasterr[512]; uint64_t mem[4]; }  /* mem: live bytes at SAMPLES */ Mod;  /* last: id of the last load, kept after unload */
static Mod mods[MAX_SCRIPTS];
static int nmods;
static struct { int kind, alive; hlua_Script owner; } ents[4096];
static int nents, nalive;
static const char *const kinds[] = { "goblin", "chest", "tree" };
static uint64_t rng = 12345;
static int rejected, announced;
static char resolved[512];
static long long held, acquired;  /* refs the host got and has not released / got in total */
static hlua_Ref pending[64];
static int npending;
typedef struct { char key[33]; int isint; long long i; char s[65]; } Field;
static struct { char key[33]; Field f[32]; int n; } store[8];
static int nstore;
static const long long SAMPLES[4] = { 400, 500, 700, 900 };
static uint64_t live100;  /* live-ref baseline (SPEC 5.8) */
static hlua_Ref hostco;  /* the held coroutine (SPEC 6 hold) */
static long long cowake;
static int keepco;  /* hold: call() keeps a coroutine first result */
static char cotrace[1024];

static const char *const updaters[] = { "player", "quests", "weather", "looper", "hog", "bomber", "griefer" };
static const char *const hostmods[] = { "core", "vault", "hermit", "weather", "quests", "player", "looper", "hog", "bomber", "griefer", "intruder", "weaver" };

static Mod *mod(const char *name) {
  for (int i = 0; i < nmods; i++) if (!strcmp(mods[i].name, name)) return &mods[i];
  if (nmods == MAX_SCRIPTS) return NULL;
  snprintf(mods[nmods].name, 64, "%s", name);
  return &mods[nmods++];
}
static hlua_Script sid(const char *name) { Mod *m = mod(name); return m ? m->id : 0; }

static int isref(const hlua_Value *v) { return v->type == HLUA_TABLE || v->type == HLUA_FUNCTION || v->type == HLUA_THREAD; }
static void got(const hlua_Value *v) { if (isref(v) && v->ref) held++, acquired++; }
static void rel(hlua_Ref r) { if (r) { held--; hlua_release(w, r); } }

static int fail(const char *fmt, ...) {
  char buf[256];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  rejected++;
  hlua_seterror(w, buf);
  return HLUA_ERROR;
}
static int is_str(const hlua_Value *a, size_t max) { return a->type == HLUA_STRING && a->len <= max; }
static int eq(const hlua_Value *a, const char *s) { return a->type == HLUA_STRING && a->len == strlen(s) && !memcmp(a->str, s, a->len); }

/* ---- callbacks ---- */
enum { F_LOG, F_SPAWN, F_RANDOM, F_SAVE, F_LOAD, F_ANNOUNCE, F_RELAY, F_DROPME, F_DROP, F_PERK, F_WAIT };

static int save_state(const hlua_Value *a) {
  const char *bad = "saveState: argument 2 must be a flat table of at most 32 string keys with integer or string values";
  Field f[32];
  int n = 0, r, ok = 1;
  hlua_Value k, v;
  memset(&k, 0, sizeof k);
  while ((r = hlua_table_next(w, a[1].ref, &k, &v)) == 1) {
    got(&k); got(&v);
    if (n == 32 || !is_str(&k, 32) || !(v.type == HLUA_INTEGER || is_str(&v, 64))) ok = 0;
    else {
      snprintf(f[n].key, 33, "%.*s", (int)k.len, k.str);
      f[n].isint = v.type == HLUA_INTEGER; f[n].i = v.integer;
      if (!f[n].isint) snprintf(f[n].s, 65, "%.*s", (int)v.len, v.str);
      n++;
    }
    rel(v.type == HLUA_TABLE || v.type == HLUA_FUNCTION ? v.ref : 0);
    if (!ok) { rel(k.type == HLUA_TABLE || k.type == HLUA_FUNCTION ? k.ref : 0); return fail("%s", bad); }
  }
  if (r < 0) return fail("%s", bad);
  int s = 0;
  while (s < nstore && !(strlen(store[s].key) == a[0].len && !memcmp(store[s].key, a[0].str, a[0].len))) s++;
  if (s == 8) return fail("saveState: store full");
  if (s == nstore) { snprintf(store[s].key, 33, "%.*s", (int)a[0].len, a[0].str); nstore++; }
  memcpy(store[s].f, f, sizeof f);
  store[s].n = n;
  return HLUA_OK;
}

static int load_state(const hlua_Value *a, hlua_Value *out, int32_t *nout) {
  *nout = 1;
  for (int s = 0; s < nstore; s++) {
    if (strlen(store[s].key) != a[0].len || memcmp(store[s].key, a[0].str, a[0].len)) continue;
    hlua_Ref t = hlua_table_new(w);
    if (!t) return fail("loadState: out of memory");
    held++, acquired++;
    pending[npending++] = t;  /* the script gets a copy; release after the call that triggered us */
    for (int i = 0; i < store[s].n; i++) {
      hlua_Value k, v;
      memset(&k, 0, sizeof k); memset(&v, 0, sizeof v);
      k.type = HLUA_STRING; k.str = store[s].f[i].key; k.len = strlen(k.str);
      if (store[s].f[i].isint) { v.type = HLUA_INTEGER; v.integer = store[s].f[i].i; }
      else { v.type = HLUA_STRING; v.str = store[s].f[i].s; v.len = strlen(v.str); }
      if (hlua_table_set(w, t, &k, &v) != HLUA_OK) return fail("loadState: out of memory");
    }
    out[0].type = HLUA_TABLE; out[0].ref = t;
    return HLUA_OK;
  }
  return HLUA_OK;  /* nil */
}

static hlua_Value vstr(const char *s);
static int dispatch(int f, hlua_Script caller, const hlua_Value *a, int32_t n, hlua_Value *out, int32_t *nout) {
  const char *names[] = { "log", "spawn", "random", "saveState", "loadState", "announce", "relay", "dropme", "drop", "perk", "wait" };
  const int arity[] = { 1, 3, 1, 2, 1, 1, 1, 0, 1, 0, 1 };
  char name[65];
  hlua_Script s;
  if (n != arity[f]) return fail("%s: %d arguments expected", names[f], arity[f]);
  switch (f) {
  case F_LOG: case F_ANNOUNCE: {
    if (!is_str(&a[0], 200)) return fail("%s: argument 1 must be a string of at most 200 chars", names[f]);
    if (f == F_ANNOUNCE) { announced++; return HLUA_OK; }
    const char *name = hlua_scriptname(w, caller);
    Mod *m = name ? mod(name) : NULL;
    if (m) m->logs++;
    return HLUA_OK;
  }
  case F_SPAWN: {
    double c[2];
    int k = -1;
    if (!is_str(&a[0], 16)) return fail("spawn: argument 1 must be a string of at most 16 chars");
    for (int i = 0; i < 3; i++) if (eq(&a[0], kinds[i])) k = i;
    if (k < 0) return fail("spawn: unknown kind");
    for (int i = 0; i < 2; i++) {
      c[i] = a[i + 1].type == HLUA_INTEGER ? (double)a[i + 1].integer : a[i + 1].type == HLUA_NUMBER ? a[i + 1].number : NAN;
      if (!(c[i] >= -1000 && c[i] <= 1000)) return fail("spawn: argument %d must be a number in [-1000, 1000]", i + 2);
    }
    if (nalive >= MAX_ALIVE || nents == 4096) return fail("spawn: entity limit reached");
    ents[nents].kind = k; ents[nents].alive = 1; ents[nents].owner = caller;
    nents++; nalive++;
    out[0].type = HLUA_INTEGER; out[0].integer = nents; *nout = 1;
    return HLUA_OK;
  }
  case F_RANDOM:
    if (a[0].type != HLUA_INTEGER || a[0].integer < 1 || a[0].integer > 1000000) return fail("random: argument 1 must be an integer in [1, 1000000]");
    rng = (1103515245u * rng + 12345u) % 2147483648u;
    out[0].type = HLUA_INTEGER; out[0].integer = (int64_t)(rng % (uint64_t)a[0].integer) + 1; *nout = 1;
    return HLUA_OK;
  case F_RELAY: case F_DROP:  /* callbacks that call back into hlua (SPEC 2); a failure passes hlua's text on */
    if (!is_str(&a[0], 64)) return fail("%s: argument 1 must be a string of at most 64 chars", names[f]);
    snprintf(name, sizeof name, "%.*s", (int)a[0].len, a[0].str);
    if (f == F_RELAY) return hlua_call(w, sid("core"), "emit", a, 1, out, 16, nout) == HLUA_OK ? HLUA_OK : fail("%s", hlua_lasterror(w));
    if (!(s = hlua_script(w, name))) return fail("drop: not loaded: %s", name);
    if (hlua_unload(w, s) != HLUA_OK) return fail("%s", hlua_lasterror(w));
    mod(name)->id = 0;
    out[0].type = HLUA_BOOLEAN; out[0].boolean = 1; *nout = 1;
    return HLUA_OK;
  case F_DROPME:
    hlua_unload(w, caller);  /* refused: the caller is on the stack */
    return fail("%s", hlua_lasterror(w));
  case F_PERK:
    out[0] = vstr(hlua_scriptname(w, caller)); *nout = 1;
    return HLUA_OK;
  case F_WAIT:
    if (a[0].type != HLUA_INTEGER || a[0].integer < 1 || a[0].integer > 100) return fail("wait: argument 1 must be an integer in [1, 100]");
    out[0] = a[0]; *nout = 1;
    return HLUA_YIELD;  /* the resume values become wait's results */
  case F_SAVE:
    if (!is_str(&a[0], 32)) return fail("saveState: argument 1 must be a string of at most 32 chars");
    if (a[1].type != HLUA_TABLE) return fail("saveState: argument 2 must be a table");
    return save_state(a);
  default:
    if (!is_str(&a[0], 32)) return fail("loadState: argument 1 must be a string of at most 32 chars");
    return load_state(a, out, nout);
  }
}

static int api(void *ud, hlua_World *world, hlua_Script caller, const hlua_Value *a, int32_t n, hlua_Value *out, int32_t maxout, int32_t *nout) {
  (void)world;
  for (int i = 0; i < maxout; i++) memset(&out[i], 0, sizeof out[i]);
  *nout = 0;
  for (int32_t i = 0; i < n; i++) got(&a[i]);
  int r = dispatch((int)(intptr_t)ud, caller, a, n, out, nout);
  for (int32_t i = 0; i < n; i++) rel(isref(&a[i]) ? a[i].ref : 0);
  return r;
}

/* ---- loading ---- */
static hlua_Policy policy(const char *p) {
  hlua_Policy pol = { HLUA_LIBS_SAFE, 1 * MB, 200000, 100000 };
  if (!strcmp(p, "trusted")) { pol.libs = HLUA_LIBS_ALL; pol.memory = pol.steps_per_frame = pol.steps_per_call = 0; }
  else if (!strcmp(p, "private")) pol.libs |= HLUA_NOEXPORT;
  else if (!strcmp(p, "isolated")) pol.libs |= HLUA_NOIMPORT;
  return pol;
}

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

static hlua_Script load_file(const char *name, const char *file, const char *pol) {
  char path[512];
  size_t len;
  hlua_Policy p = policy(pol);
  snprintf(path, sizeof path, DIR "/%s", file);
  char *code = slurp(path, &len);
  if (!code) { hlua_seterror(w, "no such file"); return 0; }
  hlua_Script s = hlua_load(w, name, code, len, &p);
  free(code);
  Mod *m = mod(name);
  if (s && m) { m->id = m->last = s; m->limited = p.memory != 0; }
  return s;
}

static int resolver(void *ud, hlua_World *world, const char *name) {
  char file[128];
  (void)ud; (void)world;
  snprintf(resolved + strlen(resolved), sizeof resolved - strlen(resolved), "%s%s", *resolved ? "," : "", name);
  for (const char *p = name; *p; p++) if (!((*p >= 'a' && *p <= 'z') || *p == '_')) return HLUA_ERROR;  /* untrusted name */
  for (size_t i = 0; i < sizeof hostmods / sizeof *hostmods; i++) if (!strcmp(name, hostmods[i])) return HLUA_ERROR;
  snprintf(file, sizeof file, "mods/%s.lua", name);
  return load_file(name, file, "mod") ? HLUA_OK : HLUA_ERROR;
}

/* ---- calls: results as canonical text ---- */
static char res[16384];  /* survey() lists ~200 lines (SPEC 12) */
static void canon(const hlua_Value *out, int32_t nout) {
  size_t k = 0;
  res[0] = 0;
  for (int i = 0; i < nout && k < sizeof res; i++) {
    const hlua_Value *v = &out[i];
    const char *sep = i ? "," : "";
    got(v);
    switch (v->type) {
    case HLUA_BOOLEAN: k += (size_t)snprintf(res + k, sizeof res - k, "%s%s", sep, v->boolean ? "true" : "false"); break;
    case HLUA_INTEGER: k += (size_t)snprintf(res + k, sizeof res - k, "%s%lld", sep, (long long)v->integer); break;
    case HLUA_NUMBER: k += (size_t)snprintf(res + k, sizeof res - k, "%s%.17g", sep, v->number); break;
    case HLUA_STRING: k += (size_t)snprintf(res + k, sizeof res - k, "%s%.*s", sep, (int)v->len, v->str); break;
    case HLUA_TABLE: k += (size_t)snprintf(res + k, sizeof res - k, "%stable", sep); break;
    case HLUA_FUNCTION: k += (size_t)snprintf(res + k, sizeof res - k, "%sfunction", sep); break;
    case HLUA_THREAD: k += (size_t)snprintf(res + k, sizeof res - k, "%sthread", sep); break;
    default: k += (size_t)snprintf(res + k, sizeof res - k, "%snil", sep);
    }
    if (keepco && i == 0 && v->type == HLUA_THREAD && !hostco) hostco = v->ref, cowake = frame;
    else if (isref(v)) rel(v->ref);
  }
}
static int call(const char *script, const char *fn, const hlua_Value *args, int32_t nargs) {
  hlua_Value out[16];
  int32_t nout = 0;
  res[0] = 0;
  hlua_Script s = sid(script);
  if (!s) { snprintf(res, sizeof res, "not loaded: %s", script); return HLUA_ERROR; }
  if (hlua_call(w, s, fn, args, nargs, out, 16, &nout) != HLUA_OK) { snprintf(res, sizeof res, "%s", hlua_lasterror(w)); return HLUA_ERROR; }
  canon(out, nout);
  return HLUA_OK;
}

static hlua_Value vint(int64_t i) { hlua_Value v; memset(&v, 0, sizeof v); v.type = HLUA_INTEGER; v.integer = i; return v; }
static hlua_Value vstr(const char *s) { hlua_Value v; memset(&v, 0, sizeof v); v.type = HLUA_STRING; v.str = s; v.len = strlen(s); return v; }

/* SPEC 5 step 2: resume the held coroutine with the frame number once its wait is over; trace every outcome */
static void coresume(void) {
  hlua_Value a = vint(frame), out[16];
  int32_t nout = 0;
  int st = hlua_resume(w, hostco, &a, 1, out, 16, &nout);
  size_t k = strlen(cotrace);
  if (st == HLUA_ERROR) snprintf(res, sizeof res, "error:%s", hlua_lasterror(w));
  else {
    if (st == HLUA_YIELD) cowake = frame + (nout && out[0].type == HLUA_INTEGER ? out[0].integer : 1);
    canon(out, nout);
  }
  snprintf(cotrace + k, sizeof cotrace - k, "%s%lld:%s%s", k ? ";" : "", frame, st == HLUA_OK ? "done:" : "", res);
  if (st != HLUA_YIELD) { rel(hostco); hostco = 0; }
}

static void emit2(const char *event, int64_t arg) {
  hlua_Value a[2] = { vstr(event), vint(arg) };
  CHK(call("core", "emit", a, 2) == HLUA_OK, "frame %lld: emit %s: %s", frame, event, res);
}

/* ---- timeline ---- */
static int split(char *s, char sep, char **out, int max) {  /* in place; "" gives one empty field */
  int n = 0;
  out[n++] = s;
  for (; *s && n < max; s++) if (*s == sep) { *s = 0; out[n++] = s + 1; }
  return n;
}
static int expect(int st, const char *exp) {
  char part[512];
  if (exp[0] == '=') return st == HLUA_OK && !strcmp(res, exp + 1);
  if (exp[0] == '~') return st == HLUA_OK && strstr(res, exp + 1) != NULL;
  if (exp[0] != '!' || st == HLUA_OK) return 0;
  for (const char *p = exp + 1;; p++) {  /* !a|b: any alternative */
    const char *e = strchr(p, '|');
    snprintf(part, sizeof part, "%.*s", e ? (int)(e - p) : (int)strlen(p), p);
    if (strstr(res, part)) return 1;
    if (!(p = e)) return 0;
  }
}

/* SPEC 12: the survey (in res) and surface.txt's lines for policy pol are the same set; prints every difference */
static int in_set(const char *set, const char *line) {  /* set: lines between '\n's */
  char key[256];
  snprintf(key, sizeof key, "\n%s\n", line);
  return strstr(set, key) != NULL;
}
static int surface(const char *pol) {
  static char have[sizeof res + 2], want[sizeof res + 2];
  char *e[1024], *g[1024], tag[32];
  size_t len, k = 1;
  int ok = 1;
  char *txt = slurp(DIR "/surface.txt", &len);
  if (!txt) return 0;
  snprintf(have, sizeof have, "\n%s\n", res);
  snprintf(tag, sizeof tag, ",%s,", pol);
  strcpy(want, "\n");
  int ne = split(txt, '\n', e, 1024);
  for (int i = 0; i < ne; i++) {
    char *cr = strchr(e[i], '\r'), *sp = strchr(e[i], ' '), pols[64];
    if (cr) *cr = 0;
    if (*e[i] == '#' || !sp) continue;
    snprintf(pols, sizeof pols, ",%.*s,", (int)(sp - e[i]), e[i]);
    if (!strstr(pols, tag)) continue;
    k += (size_t)snprintf(want + k, sizeof want - k, "%s\n", sp + 1);
    if (!in_set(have, sp + 1)) { printf("  surface %s: missing '%s'\n", pol, sp + 1); ok = 0; }
  }
  free(txt);
  int ng = split(res, '\n', g, 1024);
  for (int i = 0; i < ng; i++)
    if (*g[i] && !in_set(want, g[i])) { printf("  surface %s: not in surface.txt '%s'\n", pol, g[i]); ok = 0; }
  return ok;
}

static int nchecks, nhost;
static void action(char **f, int nf) {
  int st, pass, host = 0;  /* host: the outcome text is made by the host, not hlua (SPEC 6) */
  const char *exp;
  if ((!strcmp(f[1], "call") || !strcmp(f[1], "hold")) && nf == 6) {
    hlua_Value args[8];
    char *tok[8];
    int32_t na = *f[4] ? split(f[4], ',', tok, 8) : 0;
    for (int i = 0; i < na; i++) {
      char *end;
      long long v = strtoll(tok[i], &end, 10);
      args[i] = *end == 0 && end != tok[i] ? vint(v) : vstr(tok[i]);
    }
    keepco = *f[1] == 'h';
    st = call(f[2], f[3], args, na);
    keepco = 0;
    exp = f[5];
    pass = expect(st, exp);
  } else if (!strcmp(f[1], "lasterr") && nf == 5) {
    Mod *m = mod(f[2]);
    snprintf(res, sizeof res, "%s", m ? m->lasterr : "");
    exp = f[4];
    pass = expect(*res ? HLUA_ERROR : HLUA_OK, exp) && m && m->errframe == atoll(f[3]);
    if (m) snprintf(res, sizeof res, "frame %lld: %s", m->errframe, m->lasterr);
  } else if (!strcmp(f[1], "cotrace") && nf == 3) {
    snprintf(res, sizeof res, "%s", cotrace);
    exp = f[2];
    pass = expect(HLUA_OK, exp);
  } else if (!strcmp(f[1], "surface") && nf == 4) {
    st = call(f[2], "survey", NULL, 0);
    exp = "the surface.txt set";
    pass = st == HLUA_OK && surface(f[3]);
    if (st == HLUA_OK) snprintf(res, sizeof res, "%s", pass ? "ok" : "the differences above");
  } else {
    if (!strcmp(f[1], "unload") && nf == 4) {
      Mod *m = mod(f[2]);
      hlua_Script s = m && m->last ? m->last : hlua_script(w, f[2]);
      if (!s) { char t[96]; snprintf(t, sizeof t, "not loaded: %s", f[2]); hlua_seterror(w, t); host = 1; }  /* hlua is not called: no id */
      st = s ? hlua_unload(w, s) : HLUA_ERROR;
      if (st == HLUA_OK) m->id = 0;
      exp = f[3];
    } else if (!strcmp(f[1], "load") && nf == 6) {
      st = load_file(f[2], f[3], f[4]) ? HLUA_OK : HLUA_ERROR;
      host = st != HLUA_OK && !strcmp(hlua_lasterror(w), "no such file");
      exp = f[5];
    } else if ((!strcmp(f[1], "unregister") || !strcmp(f[1], "register")) && nf == 4) {
      char *dot = strchr(f[2], '.');  /* <script>.<callback>: that script's own callback */
      if (dot) *dot = 0;
      hlua_Script s = dot ? sid(f[2]) : 0;
      const char *cb = dot ? dot + 1 : f[2];
      st = *f[1] == 'u' ? hlua_unregister(w, s, cb) : hlua_register(w, s, cb, api, (void *)(intptr_t)F_PERK);
      if (dot) *dot = '.';
      exp = f[3];
    } else { CHK(0, "bad timeline action: %s", f[1]); return; }
    snprintf(res, sizeof res, "%s", st == HLUA_OK ? "ok" : hlua_lasterror(w));
    pass = !strcmp(exp, "ok") ? st == HLUA_OK : expect(st, exp);
  }
  *(host ? &nhost : &nchecks) += 1;
  CHK(pass == 1, "frame %lld: %s %s %s: expected '%s', got '%s'", frame, f[1], f[2], nf > 3 ? f[3] : "", exp, res);
}

/* ---- the frame loop ---- */
static void update_phase(void) {
  for (size_t i = 0; i < sizeof updaters / sizeof *updaters; i++) {
    hlua_Value f = vint(frame);
    Mod *m = mod(updaters[i]);
    if (!m->id) continue;
    if (call(m->name, "update", &f, 1) != HLUA_OK) { m->errors++; m->errframe = frame; snprintf(m->lasterr, sizeof m->lasterr, "%.500s", res); }
  }
}

static void host_events(void) {
  if (frame % 4 == 0)
    for (int i = 0; i < nents; i++)
      if (ents[i].alive && ents[i].kind == 0) { ents[i].alive = 0; nalive--; emit2("killed", i + 1); break; }
  if (frame % 100 == 0) emit2("day", frame / 100);
  hlua_Script g = sid("griefer");
  for (int i = 0; i < nents; i++) if (ents[i].alive && ents[i].owner == g) { ents[i].alive = 0; nalive--; }
}

static void end_of_frame(void) {
  while (npending) rel(pending[--npending]);
  CHK(held == (hostco != 0), "frame %lld: host holds %lld refs", frame, held);
  for (int i = 0; frame == 449 && i < 200; i++) {  /* failed loads in bulk (SPEC 5.9) */
    int c = i & 1;
    CHK(!load_file(c ? "crash" : "broken", c ? "v2/crash.lua" : "v2/broken.lua", "mod") && strstr(hlua_lasterror(w), c ? "crash while loading" : "expected near 'return'"),
        "frame 449: failed load %d: %s", i, hlua_lasterror(w));
  }
  if (frame == 100) {  /* a released ref passed back in is refused (doc/hlua/c/errors.md) */
    hlua_Value t;
    memset(&t, 0, sizeof t);
    t.type = HLUA_TABLE; t.ref = hlua_table_new(w);
    hlua_release(w, t.ref);
    CHK(call("core", "count", &t, 1) == HLUA_ERROR && !strcmp(res, "hlua: invalid or released reference"), "released ref used: %s", res);
  }
  for (int i = 0; i < nmods; i++) {
    uint64_t mem = 0;
    if (!mods[i].id || hlua_usage(w, mods[i].id, &mem, NULL) != HLUA_OK) continue;
    CHK(!mods[i].limited || mem <= 1 * MB, "frame %lld: %s uses %llu bytes", frame, mods[i].name, (unsigned long long)mem);
    for (int k = 0; k < 4; k++)
      if (frame == SAMPLES[k]) {
        CHK(hlua_collect(w, mods[i].id) == HLUA_OK, "frame %lld: collect %s: %s", frame, mods[i].name, hlua_lasterror(w));  /* live bytes only */
        hlua_usage(w, mods[i].id, &mods[i].mem[k], NULL);
        if (!strcmp(mods[i].name, "hog")) mods[i].mem[k] -= (uint64_t)(frame % 16) * 65536;  /* its live list: frame mod 16 strings (SPEC 10) */
      }
  }
  if (frame == 100) live100 = hlua_liverefs(w);
  if (frame == 449 || frame == 900) {  /* live refs: a ref leak anywhere on the host side moves it (SPEC 5.8) */
    uint64_t live = hlua_liverefs(w);
    printf("live refs frame %lld: %llu (frame 100: %llu)\n", frame, (unsigned long long)live, (unsigned long long)live100);
    CHK(live <= live100 + 8, "frame %lld: %llu live refs, frame 100 %llu: host-side refs leak", frame, (unsigned long long)live, (unsigned long long)live100);
  }
}

/* ---- summary ---- */
static char sum[8192];
static size_t nsum;
#define LINE(...) (nsum += (size_t)snprintf(sum + nsum, sizeof sum - nsum, __VA_ARGS__))
static const char *callr(const char *script, const char *fn, const char *arg) {
  hlua_Value a = vstr(arg ? arg : "");
  CHK(call(script, fn, &a, arg ? 1 : 0) == HLUA_OK, "summary %s.%s: %s", script, fn, res);
  return res;
}
static int cmpstr(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static void summary(void) {
  char *keys[64], buf[64][96];
  int n = 0;
  LINE("resolver %s\n", resolved);
  LINE("gold %s\n", callr("inventory", "count", "gold"));
  /* inventory.list() crosses as a table: read it with table_next and sort the keys */
  hlua_Value out[1], k, v;
  int32_t nout = 0;
  if (hlua_call(w, sid("inventory"), "list", NULL, 0, out, 1, &nout) == HLUA_OK && nout == 1 && out[0].type == HLUA_TABLE) {
    got(&out[0]);
    memset(&k, 0, sizeof k);
    while (n < 64 && hlua_table_next(w, out[0].ref, &k, &v) == 1) {
      got(&v);
      snprintf(buf[n], 96, "%.*s=%lld", (int)k.len, k.str, (long long)v.integer);
      keys[n] = buf[n]; n++;
    }
    rel(out[0].ref);
  } else CHK(0, "inventory.list: %s", hlua_lasterror(w));
  qsort(keys, (size_t)n, sizeof *keys, cmpstr);
  LINE("inventory");
  for (int i = 0; i < n; i++) LINE(" %s", keys[i]);
  LINE("\n");
  LINE("shop sold=%s", callr("shop", "sold", NULL));
  LINE(" failed_buys=%s\n", callr("player", "failedBuys", NULL));
  LINE("quests kills,done,bought_seen,storms=%s\n", callr("quests", "stats", NULL));
  LINE("achievements unlocked,failed_announce,last=%s\n", callr("achievements", "stats", NULL));
  LINE("weather version=%s", callr("weather", "version", NULL));
  LINE(" changes,days=%s\n", callr("weather", "stats", NULL));
  LINE("vault balance=%s\n", callr("vault", "balance", NULL));
  LINE("events emitted,delivered,failed,dropped=%s", callr("core", "stats", NULL));
  LINE(" last_error=%s\n", callr("core", "lastError", NULL));
  LINE("subscribers");
  const char *evs[] = { "killed", "bought", "weather", "day", "quest_done" };
  for (int i = 0; i < 5; i++) LINE(" %s=%s", evs[i], callr("core", "count", evs[i]));
  LINE("\n");
  LINE("looper work=%s\n", callr("looper", "work", NULL));
  LINE("griefer flood=%s\n", callr("griefer", "flood", NULL));
  LINE("entities spawned=%d alive=%d\n", nents, nalive);
  LINE("saved");
  for (int s = 0; s < nstore; s++) {
    LINE(" %s:", store[s].key);
    char *fk[32], fb[32][100];
    for (int i = 0; i < store[s].n; i++) {
      if (store[s].f[i].isint) snprintf(fb[i], 100, "%s=%lld", store[s].f[i].key, store[s].f[i].i);
      else snprintf(fb[i], 100, "%s=%s", store[s].f[i].key, store[s].f[i].s);
      fk[i] = fb[i];
    }
    qsort(fk, (size_t)store[s].n, sizeof *fk, cmpstr);
    for (int i = 0; i < store[s].n; i++) LINE("%s%s", i ? "," : "", fk[i]);
  }
  LINE("\n");
  LINE("announced %d\nrejected %d\n", announced, rejected);
  char *names[MAX_SCRIPTS];
  for (int i = 0; i < nmods; i++) names[i] = mods[i].name;
  qsort(names, (size_t)nmods, sizeof *names, cmpstr);
  LINE("logs");
  for (int i = 0; i < nmods; i++) if (mod(names[i])->logs) LINE(" %s=%d", names[i], mod(names[i])->logs);
  LINE("\nerrors");
  for (size_t i = 0; i < sizeof updaters / sizeof *updaters; i++) LINE(" %s=%d", updaters[i], mod(updaters[i])->errors);
  LINE("\n");
}

static void run(void) {
  size_t len;
  const char *cbs[] = { "log", "spawn", "random", "saveState", "loadState", "announce", "relay", "dropme", "drop" };
  remove("gameloop_escape.txt");
  w = hlua_world_new();
  CHECK(w != NULL);
  if (!w) return;
  for (int i = 0; i < 9; i++) CHECK(hlua_register(w, 0, cbs[i], api, (void *)(intptr_t)i) == HLUA_OK);
  CHECK(hlua_register(w, 0, "wait", api, (void *)(intptr_t)F_WAIT) == HLUA_OK);
  hlua_world_resolver(w, resolver, NULL);

  /* host-loaded scripts, in this order (quests loads inventory and achievements, player loads shop) */
  const char *pols[] = { "trusted", "private", "isolated", "mod", "mod", "mod", "mod", "mod", "mod", "mod", "mod", "mod" };
  for (size_t i = 0; i < sizeof hostmods / sizeof *hostmods; i++) {
    char file[128];
    snprintf(file, sizeof file, "mods/%s.lua", hostmods[i]);
    CHK(load_file(hostmods[i], file, pols[i]) != 0, "load %s: %s", hostmods[i], hlua_lasterror(w));
  }
  CHK(!strcmp(resolved, "inventory,achievements,shop"), "lazy loads at startup: %s", resolved);
  CHECK(hlua_remove(w, sid("intruder"), "os.time") == HLUA_OK);

  char *tl = slurp(DIR "/timeline.txt", &len), *lines[1024];
  CHK(tl != NULL, "timeline.txt readable");
  if (!tl) return;
  int nl = split(tl, '\n', lines, 1024), li = 0;
  for (frame = 1; frame <= FRAMES; frame++) {
    hlua_world_tick(w);
    for (; li < nl; li++) {
      char *f[8], *cr = strchr(lines[li], '\r');
      if (cr) *cr = 0;
      if (!*lines[li] || *lines[li] == '#') continue;
      if (atoll(lines[li]) != frame) break;
      const char *a = strchr(lines[li], '|');  /* the last field (the expect) keeps any '|' */
      action(f, split(lines[li], '|', f, a && (!strncmp(a, "|call|", 6) || !strncmp(a, "|load|", 6) || !strncmp(a, "|hold|", 6)) ? 6 : a && !strncmp(a, "|lasterr|", 9) ? 5 : 4));
    }
    if (hostco && frame >= cowake) coresume();
    update_phase();
    host_events();
    end_of_frame();
  }
  CHK(li == nl, "timeline line %d not run (frames out of order?)", li + 1);
  free(tl);

  /* long run: live bytes after a full GC grow by at most 4 KB per window 400-500-700-900 (hog: list size taken out, SPEC 10; weather v1 -> v2 at 451) */
  for (int i = 0; i < nmods; i++) {
    Mod *m = &mods[i];
    if (!m->id) continue;
    printf("memory %-12s 400 %6llu, 500 %6llu, 700 %6llu, 900 %6llu\n", m->name, (unsigned long long)m->mem[0], (unsigned long long)m->mem[1], (unsigned long long)m->mem[2], (unsigned long long)m->mem[3]);
    for (int k = 1; k < 4; k++)
      if (k > 1 || strcmp(m->name, "weather"))
        CHK(m->mem[k - 1] > 0 && m->mem[k] <= m->mem[k - 1] + 4096, "%s grew between frames %lld and %lld: %llu -> %llu", m->name, SAMPLES[k - 1], SAMPLES[k], (unsigned long long)m->mem[k - 1], (unsigned long long)m->mem[k]);
  }
  CHK(!strcmp(callr("hog", "stats", NULL), "844,56"), "hog stats: %s, expected 844,56 (SPEC 10)", res);
  CHK(mod("hog")->errors == 1, "hog errors: %d", mod("hog")->errors);
  FILE *esc = fopen("gameloop_escape.txt", "rb");
  CHK(esc == NULL, "nothing written to disk");
  if (esc) fclose(esc);

  summary();
  while (npending) rel(pending[--npending]);
  CHK(held == 0, "host holds %lld refs at the end", held);
  printf("%s", sum);
  char *exp = slurp(DIR "/expected.txt", &len);
  CHK(exp != NULL, "expected.txt readable");
  if (exp) {
    char *el[64], *gl[64];
    int ne = split(exp, '\n', el, 64), ng = split(sum, '\n', gl, 64), j = 0;
    for (int i = 0; i < ne; i++) {
      char *cr = strchr(el[i], '\r');
      if (cr) *cr = 0;
      if (!*el[i] || *el[i] == '#') continue;
      CHK(j < ng && !strcmp(el[i], gl[j]), "summary line %d: expected '%s', got '%s'", j + 1, el[i], j < ng ? gl[j] : "(missing)");
      j++;
    }
    CHK(j == ng - 1, "summary has %d lines, expected.txt %d", ng - 1, j);
    free(exp);
  }
  CHK(acquired >= 40, "host refs exercised: %lld", acquired);
  printf("timeline checks: %d hlua + %d host-side, host refs acquired and released: %lld\n", nchecks, nhost, acquired);
  hlua_world_free(w);
}

#ifdef _WIN32
static unsigned __stdcall thunk(void *fn) { ((void (*)(void))fn)(); return 0; }

int main(void) {
  HANDLE t = (HANDLE)_beginthreadex(NULL, STACK_KB * 1024, thunk, (void *)run, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
  CHECK(t != NULL);
  if (t) { WaitForSingleObject(t, INFINITE); CloseHandle(t); }
  return MT_DONE();
}
#else
static void *thunk(void *fn) { ((void (*)(void))fn)(); return NULL; }

int main(void) {
  pthread_t t;
  pthread_attr_t at;
  CHECK(pthread_attr_init(&at) == 0);
  CHECK(pthread_attr_setstacksize(&at, (size_t)STACK_KB * 1024) == 0);
  if (pthread_create(&t, &at, thunk, (void *)run) == 0) pthread_join(t, NULL);
  else CHECK(0);
  pthread_attr_destroy(&at);
  return MT_DONE();
}
#endif
