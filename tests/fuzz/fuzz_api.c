/* libFuzzer: random sequences of public C API calls on two worlds (refs live/stale/foreign/raw, malformed
   values, re-entrant callbacks). Every call must fail cleanly; the live-ref count must match what the harness holds. */
/* The seeds in tests/fuzz/corpus/api/ are hand-encoded for the current op()/mkval() decode layout; regenerate them if it changes. */
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hlua.h"

#define NPOOL 64
typedef struct { hlua_Ref r; int w, live; } Ent;

static const char helper[] =
  "local kept = {}\n"
  "exports.mk = function(...) return {1, 'two', x = {y = 3}, f = function(a) return a end}, ... end\n"
  "exports.fn = function() return function(...) return ... end end\n"
  "exports.str = function() return 'abc', 42, 1.5, true, nil end\n"
  "exports.keep = function(...) kept[#kept % 4 + 1] = {...} return #kept end\n"
  "exports.cb = function(...) return host(...) end\n"
  "exports.boom = function() error('boom') end\n"
  "exports.spin = function() while true do end end\n"
  "exports.deep = function(n) local t = {} for i = 1, (math.tointeger(n) or 0) % 300 do t = {t} end return t end\n"
  "exports.big = function() return string.rep('x', 1 << 20) end\n"
  "exports.co = function(n) return coroutine.create(function(a, ...)\n"
  "  for i = 1, (math.tointeger(n) or 0) % 4 do a = coroutine.yield(a, i, select('#', ...) > 0 and host(...)) end return a end) end\n";
static const char *const exportnames[] = {"mk", "fn", "str", "keep", "cb", "boom", "spin", "deep", "big", "nope", "co"};
static const char *const scriptnames[] = {"h", "x1", "x2", "x3"};
static const char *const cbnames[] = {"host", "h2", "bad.name", ""};

static const uint8_t *D;
static size_t N;
static hlua_World *W[2];
static hlua_Script S[2][4];  /* [0] the helper, 1..3 later loads */
static Ent pool[NPOOL];
static int npool, depth;
static int wid[2] = {0, 1};

static void fail(const char *why) { fprintf(stderr, "fuzz_api invariant broken: %s\n", why); abort(); }
static uint8_t u8(void) { if (!N) return 0; N--; return *D++; }
static uint64_t u64(void) { uint64_t v = 0; for (int i = 0; i < 8; i++) v = v << 8 | u8(); return v; }

static void check(int wi, int rc) {
  if (rc != HLUA_OK && rc != HLUA_ERROR) fail("return code not HLUA_OK/HLUA_ERROR");
  if (rc == HLUA_ERROR && !hlua_lasterror(W[wi])) fail("error without hlua_lasterror text");
}

static void check_refs(void) {
  for (int k = 0; k < 2; k++) {
    uint64_t n = 0;
    for (int i = 0; i < npool; i++) n += pool[i].live && pool[i].w == k;
    if (hlua_liverefs(W[k]) != n) fail("hlua_liverefs differs from the refs handed to the harness");
  }
}

/* a new ref handed to the harness: track it, or release it at once when the pool is full of live refs */
static void keepref(int wi, hlua_Ref r) {
  int i = npool;
  if (npool < NPOOL) npool++;
  else for (i = 0; i < NPOOL && pool[i].live; i++) {}
  if (i == NPOOL) { hlua_release(W[wi], r); return; }
  pool[i].r = r; pool[i].w = wi; pool[i].live = 1;
}

static void keep(int wi, const hlua_Value *v) {
  if (v->type != HLUA_TABLE && v->type != HLUA_FUNCTION && v->type != HLUA_THREAD) return;
  if (!v->ref) fail("table/function/thread value without a ref");
  keepref(wi, v->ref);
}

/* any pool ref (either world, live or released), 0, or raw bits */
static hlua_Ref pickref(void) {
  uint8_t c = u8();
  if (c < 200 && npool) return pool[c % npool].r;
  return c < 230 ? 0 : u64();
}

static hlua_Script pickscript(int wi) {
  uint8_t c = u8();
  return c < 192 ? S[wi][c & 3] : (hlua_Script)(c & 7);
}

static void mkval(hlua_Value *v) {
  uint8_t t = u8() % 10;
  memset(v, 0, sizeof *v);
  v->type = t < 8 ? t : t == 8 ? -1 : 1000;
  switch (t) {
    case HLUA_BOOLEAN: v->boolean = u8(); break;
    case HLUA_INTEGER: v->integer = (int64_t)u64(); break;
    case HLUA_NUMBER: { uint64_t b = u64(); memcpy(&v->number, &b, sizeof b); break; }  /* NaN/inf too */
    case HLUA_STRING: {
      size_t l = u8();
      if (l == 255) { v->str = NULL; v->len = 1 + u8(); break; }  /* str == NULL with len > 0 */
      if (l > N) l = N;
      v->str = (const char *)D; v->len = l; D += l; N -= l;
      break;
    }
    default: v->ref = pickref(); v->len = u8(); break;  /* TABLE/FUNCTION/THREAD and out-of-range types */
  }
}

static hlua_Policy mkpol(void) {  /* never 0 steps: scripts must not hang */
  hlua_Policy p = {HLUA_LIBS_SAFE, 0, 0, 0};
  p.memory = (1 + (uint64_t)u8()) * 16384;
  p.steps_per_frame = 1000 + (uint64_t)u8() * 4000;
  p.steps_per_call = 1000 + (uint64_t)u8() * 1000;
  return p;
}

static int cb(void *ud, hlua_World *w, hlua_Script caller, const hlua_Value *args, int32_t nargs,
              hlua_Value *out, int32_t maxout, int32_t *nout);

static void op(void) {
  int wi = u8() & 1, rc;
  hlua_World *w = W[wi];
  hlua_Value a[4], b, out[8];
  int32_t n = 0;
  switch (u8() % 18) {
    case 0: {
      hlua_Ref r = hlua_table_new(w);
      if (r) keepref(wi, r); else check(wi, HLUA_ERROR);
      break;
    }
    case 1: {
      hlua_Ref t = pickref();
      mkval(&a[0]);
      rc = hlua_table_get(w, t, &a[0], &b);
      check(wi, rc);
      if (rc == HLUA_OK) keep(wi, &b);
      break;
    }
    case 2: {
      hlua_Ref t = pickref();
      mkval(&a[0]); mkval(&a[1]);
      check(wi, hlua_table_set(w, t, &a[0], &a[1]));
      break;
    }
    case 3: {
      hlua_Ref t = pickref();
      mkval(&a[0]);
      for (int i = 0; i < 8; i++) {
        rc = hlua_table_next(w, t, &a[0], &b);
        if (rc == -1) { check(wi, HLUA_ERROR); break; }
        if (rc == 0) break;
        if (rc != 1) fail("hlua_table_next returned not 1/0/-1");
        keep(wi, &a[0]); keep(wi, &b);
      }
      break;
    }
    case 4: { uint64_t len; check(wi, hlua_table_len(w, pickref(), &len)); break; }
    case 5: {
      hlua_Ref r = pickref();
      hlua_release(w, r);
      for (int i = 0; i < npool; i++)
        if (pool[i].live && pool[i].w == wi && pool[i].r == r) pool[i].live = 0;
      break;
    }
    case 6: case 7: {
      hlua_Script s = pickscript(wi);
      const char *name = exportnames[u8() % 11];
      hlua_Ref fn = pickref();
      int32_t na = u8() % 5;
      for (int i = 0; i < na; i++) mkval(&a[i]);
      rc = (u8() & 1) ? hlua_call(w, s, name, a, na, out, 8, &n) : hlua_callref(w, fn, a, na, out, 8, &n);
      check(wi, rc);
      if (rc == HLUA_OK) {
        if (n < 0 || n > 8) fail("nout out of range");
        for (int i = 0; i < n; i++) keep(wi, &out[i]);
      }
      break;
    }
    case 8: {
      int slot = u8() & 3;
      hlua_Policy p = mkpol();
      const char *code = helper;
      size_t len = sizeof helper - 1;
      if (u8() & 1) { len = u8(); if (len > N) len = N; code = (const char *)D; D += len; N -= len; }
      hlua_Script s = hlua_load(w, scriptnames[slot], code, len, &p);
      if (s) S[wi][slot] = s; else check(wi, HLUA_ERROR);
      break;
    }
    case 9: check(wi, hlua_unload(w, pickscript(wi))); break;
    case 10: {
      hlua_Script s = (u8() & 1) ? 0 : pickscript(wi);
      const char *name = cbnames[u8() & 3];
      check(wi, hlua_register(w, s, name, (u8() & 7) ? cb : NULL, &wid[wi]));
      break;
    }
    case 11: {
      hlua_Script s = (u8() & 1) ? 0 : pickscript(wi);
      check(wi, hlua_unregister(w, s, cbnames[u8() & 3]));
      break;
    }
    case 12: hlua_world_tick(w); break;
    case 13: check(wi, hlua_collect(w, pickscript(wi))); break;
    case 14: {
      hlua_Script s = (u8() & 1) ? 0 : pickscript(wi);
      hlua_Policy p = mkpol();
      check(wi, hlua_policy(w, s, &p));
      break;
    }
    case 15: { uint64_t m, st; check(wi, hlua_usage(w, pickscript(wi), &m, &st)); break; }
    case 16: {
      hlua_Ref co = pickref();
      int32_t na = u8() % 5;
      for (int i = 0; i < na; i++) mkval(&a[i]);
      rc = hlua_resume(w, co, a, na, out, 8, &n);
      if (rc != HLUA_YIELD) check(wi, rc);
      if (rc != HLUA_ERROR) {
        if (n < 0 || n > 8) fail("nout out of range");
        for (int i = 0; i < n; i++) keep(wi, &out[i]);
      }
      break;
    }
    case 17:
      rc = hlua_costatus(w, pickref());
      if (rc < -1 || rc > HLUA_CO_DEAD) fail("hlua_costatus out of range");
      if (rc == -1) check(wi, HLUA_ERROR);
      break;
  }
  check_refs();
}

static int cb(void *ud, hlua_World *w, hlua_Script caller, const hlua_Value *args, int32_t nargs,
              hlua_Value *out, int32_t maxout, int32_t *nout) {
  int wi = *(int *)ud, n;
  (void)caller;
  if (w != W[wi]) fail("callback got another world");
  for (int i = 0; i < nargs; i++) keep(wi, &args[i]);
  check_refs();
  if (depth < 3) {  /* re-entrancy: nested API ops from inside a callback */
    int k = u8() % 4;
    depth++;
    while (k--) op();
    depth--;
  }
  n = u8() % 3;
  if (n > maxout) n = maxout;
  for (int i = 0; i < n; i++) mkval(&out[i]);
  *nout = n;
  if (u8() < 32) { hlua_seterror(w, "cb refused"); return HLUA_ERROR; }
  return u8() < 32 ? HLUA_YIELD : HLUA_OK;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  hlua_Policy p = {HLUA_LIBS_SAFE, 1u << 20, 1000000, 200000};
  D = data; N = size; npool = 0; depth = 0;
  memset(S, 0, sizeof S);
  for (int k = 0; k < 2; k++) {
    if (!(W[k] = hlua_world_new())) fail("hlua_world_new");
    if (!(S[k][0] = hlua_load(W[k], "h", helper, sizeof helper - 1, &p))) fail(hlua_lasterror(W[k]));
    check(k, hlua_policy(W[k], 0, &p));
    check(k, hlua_register(W[k], 0, "host", cb, &wid[k]));
  }
  for (int i = 0; N && i < 256; i++) op();
  for (int i = 0; i < npool; i++)
    if (pool[i].live) { hlua_release(W[pool[i].w], pool[i].r); pool[i].live = 0; }
  check_refs();  /* every ref handed out was released */
  hlua_world_free(W[0]);
  hlua_world_free(W[1]);
  return 0;
}
