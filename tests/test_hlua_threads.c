/* test_hlua_threads.c — many worlds on many OS threads at once, each world used by one thread (public API only).
   Run under ThreadSanitizer in CI (tsan job): the only shared library state is the world-tag counter. */
#include <stdio.h>
#include <string.h>
#include "minitest.h"
#include "hlua.h"
#ifdef _WIN32
#include <windows.h>
#include <process.h>
#else
#include <pthread.h>
#endif

#define NTHREADS 8
#define ROUNDS 300

static const char *LIB = "exports.who = function() return tag() end";
static const char *MAIN = "local n = 0\n"
  "exports.run = function() n = n + 1; return scripts.lib.who() .. n end\n"
  "exports.gen = function() return coroutine.create(function(s) while true do s = s + coroutine.yield(s) end end) end";

static int cb_tag(void *ud, hlua_World *w, hlua_Script caller, const hlua_Value *args, int32_t nargs,
                  hlua_Value *out, int32_t maxout, int32_t *nout) {
  (void)w; (void)caller; (void)args; (void)nargs; (void)maxout;
  memset(out, 0, sizeof *out);
  out[0].type = HLUA_STRING; out[0].str = (const char *)ud; out[0].len = strlen((const char *)ud);
  *nout = 1;
  return HLUA_OK;
}

static hlua_Value I(int64_t i) { hlua_Value v; memset(&v, 0, sizeof v); v.type = HLUA_INTEGER; v.integer = i; return v; }

/* one round: two fresh worlds, loads, cross-script calls, callbacks, a coroutine, refs, a tick; returns failures */
static int round_of(const char *tag) {
  int bad = 0, i;
  hlua_World *w = hlua_world_new(), *other = hlua_world_new();
  hlua_Policy p = { HLUA_LIBS_SAFE, 0, 1000000, 0 };
  hlua_Value out[1], k = I(1), v = I(42), got;
  hlua_Script s;
  hlua_Ref co, t;
  int32_t n;
  char want[32];
  bad += hlua_register(w, 0, "tag", cb_tag, (void *)tag) != HLUA_OK;
  bad += hlua_load(w, "lib", LIB, strlen(LIB), &p) == 0;
  s = hlua_load(w, "main", MAIN, strlen(MAIN), &p);
  bad += s == 0;
  for (i = 1; i <= 3; i++) {
    snprintf(want, sizeof want, "%s%d", tag, i);
    bad += !(hlua_call(w, s, "run", NULL, 0, out, 1, &n) == HLUA_OK && n == 1 && out[0].type == HLUA_STRING &&
             out[0].len == strlen(want) && memcmp(out[0].str, want, out[0].len) == 0);
  }
  bad += !(hlua_call(w, s, "gen", NULL, 0, out, 1, &n) == HLUA_OK && n == 1 && out[0].type == HLUA_THREAD);
  co = out[0].ref;
  for (i = 1; i <= 3; i++) {
    hlua_Value a = I(i);
    bad += !(hlua_resume(w, co, &a, 1, out, 1, &n) == HLUA_YIELD && n == 1 && out[0].integer == i * (i + 1) / 2);
  }
  hlua_release(w, co);
  t = hlua_table_new(w);
  bad += hlua_table_set(w, t, &k, &v) != HLUA_OK;
  bad += !(hlua_table_get(w, t, &k, &got) == HLUA_OK && got.integer == 42);
  bad += hlua_table_get(other, t, &k, &got) != HLUA_ERROR;  /* tags of concurrently made worlds differ */
  hlua_release(w, t);
  bad += hlua_liverefs(w) != 0;
  hlua_world_tick(w);
  hlua_world_free(other);
  hlua_world_free(w);
  return bad;
}

static const char *TAGS[NTHREADS] = { "a", "b", "c", "d", "e", "f", "g", "h" };
static int fails[NTHREADS];  /* each slot written by its own thread only, read after join */

static void job(int i) { int r; for (r = 0; r < ROUNDS; r++) fails[i] += round_of(TAGS[i]); }

#ifdef _WIN32
static unsigned __stdcall thunk(void *i) { job((int)(intptr_t)i); return 0; }
#else
static void *thunk(void *i) { job((int)(intptr_t)i); return NULL; }
#endif

static void test_worlds_in_parallel(void) {
  int i;
#ifdef _WIN32
  HANDLE th[NTHREADS];
  for (i = 0; i < NTHREADS; i++) { th[i] = (HANDLE)_beginthreadex(NULL, 0, thunk, (void *)(intptr_t)i, 0, NULL); CHECK(th[i] != NULL); }
  for (i = 0; i < NTHREADS; i++) if (th[i]) { WaitForSingleObject(th[i], INFINITE); CloseHandle(th[i]); }
#else
  pthread_t th[NTHREADS];
  int ok[NTHREADS];
  for (i = 0; i < NTHREADS; i++) { ok[i] = pthread_create(&th[i], NULL, thunk, (void *)(intptr_t)i) == 0; CHECK(ok[i]); }
  for (i = 0; i < NTHREADS; i++) if (ok[i]) pthread_join(th[i], NULL);
#endif
  for (i = 0; i < NTHREADS; i++) CHECK(fails[i] == 0);
}

int main(void) {
  MT_RUN(test_worlds_in_parallel);
  return MT_DONE();
}
