/* test_hlua_stack.c — worst-case nesting chains on a small fixed native stack must end in a Lua error, not a crash */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "minitest.h"
#include "hlua_int.h"
#ifdef _WIN32
#include <windows.h>
#include <process.h>
#else
#include <pthread.h>
#endif

/* the stack size documented in doc/hlua.md; Debug frames are bigger, so Debug gets more */
#ifdef __SANITIZE_ADDRESS__  /* ASan frames are several times bigger; normal builds prove the documented bound */
#define STACK_KB 16384
#elif defined(_DEBUG)
#define STACK_KB 4096
#else
#define STACK_KB 1024
#endif
static int stack_kb = STACK_KB;  /* argv[1] overrides, for measuring */

static hlua_World *w;

static hlua_Script load(const char *name, const char *code) {
  hlua_Script s = hlua_load(w, name, code, strlen(code), NULL);
  if (!s) printf("load %s: %s\n", name, hlua_lasterror(w));
  return s;
}

static int is_depth_error(const char *e) {
  return strstr(e, "load nesting too deep") || strstr(e, "call depth exceeded") ||
         strstr(e, "stack overflow");
}

/* the same recursion through stock library C frames: gsub (with/without captures), __tostring, __index */
static int variant;
static const char *const nest_body[] = {
  "local ok, r = pcall(rec, k - 1, base) if not ok then error(r, 0) end return r",
  "return (string.gsub('x', 'x', function() return rec(k - 1, base) end))",
  "return (string.gsub('x', '(x)', function(c) return rec(k - 1, base) end))",
  "return string.format('%s', setmetatable({}, {__tostring = function() return tostring(rec(k - 1, base)) end}))",
  "return table.concat(setmetatable({}, {__len = function() return 1 end, __index = function() return rec(k - 1, base) end}))"};
#define NVARIANTS 5
static char *rec_def(char *buf, size_t n) {
  snprintf(buf, n, "local function rec(k, base)\n if k == 0 then return base() end\n %s\nend\n", nest_body[variant]);
  return buf;
}

/* bare library recursion under HLUA_LIBS_SAFE, no hops: must end in a caught Lua error */
static void job_libs(void) {
  static const hlua_Policy pol = {HLUA_LIBS_SAFE, 1u << 20, 100000, 50000};
  char code[1024], def[768], name[16];
  w = hlua_world_new();
  for (variant = 1; variant < NVARIANTS; variant++) {
    snprintf(code, sizeof code, "%slocal ok, e = pcall(rec, 100000, function() return 0 end)\n"
             "assert(not ok and tostring(e):find('overflow'), e)", rec_def(def, sizeof def));
    snprintf(name, sizeof name, "libs%d", variant);
    CHECK(hlua_load(w, name, code, strlen(code), &pol) != 0);  }
  CHECK(load("after", "") != 0);
  hlua_world_free(w);
}

static int chain(void *ud, hlua_World *rw, const char *name) {
  char code[64];
  (void)ud;
  snprintf(code, sizeof code, "local _ = scripts.s%d", atoi(name + 1) + 1);
  return hlua_load(rw, name, code, strlen(code), NULL) ? HLUA_OK : HLUA_ERROR;
}

static int deepchain(void *ud, hlua_World *rw, const char *name) {
  char code[256];
  (void)ud;
  snprintf(code, sizeof code,
           "local function f(n) if n == 0 then local _ = scripts.s%d return end\n"
           "local ok, e = pcall(f, n - 1) if not ok then error(e, 0) end end\nf(150)",
           atoi(name + 1) + 1);
  return hlua_load(rw, name, code, strlen(code), NULL) ? HLUA_OK : HLUA_ERROR;
}

/* a resolver that fails mid-chain reports only "could not load script" when the budget error is caught by pcall */
static void run_load_chain(hlua_Resolver r, const char *expect) {
  w = hlua_world_new();
  hlua_world_resolver(w, r, NULL);
  CHECK(r(NULL, w, "s0") == HLUA_ERROR);
  CHECK(strstr(hlua_lasterror(w), expect) != NULL);
  CHECK(load("after", "") != 0);
  hlua_world_free(w);
}

static void job_load(void) { run_load_chain(chain, "load nesting too deep"); }
static void job_deepload(void) { run_load_chain(deepchain, "could not load script 's1'"); }

/* A and B call each other through proxies, ~150 nested pcalls inside a coroutine per hop */
static int copy_f(lua_State *to) {
  hb_copy(w, (lua_State *)lua_touserdata(to, 1), (int)lua_tointeger(to, 2), to);
  lua_setglobal(to, lua_tostring(to, 3));
  return 0;
}

static void share(lua_State *from, const char *name, lua_State *to, const char *as) {
  int top = lua_gettop(from);
  lua_getglobal(from, name);
  lua_pushcfunction(to, copy_f);
  lua_pushlightuserdata(to, from);
  lua_pushinteger(to, lua_gettop(from));
  lua_pushstring(to, as);
  CHECK(lua_pcall(to, 3, 0, 0) == LUA_OK);
  lua_settop(from, top);
}

static void job_proxy(void) {
  char ca[1024], def[768];
  snprintf(ca, sizeof ca, "%sfunction f(n) return coroutine.wrap(function() return rec(150, function() return g(n) end) end)() end",
           rec_def(def, sizeof def));
  const char *cb = "function g(n) if n == 0 then return 0 end return f(n - 1) end";
  hlua_Script sa, sb;
  lua_State *A, *B;
  w = hlua_world_new();
  sa = load("A", ca);
  sb = load("B", cb);
  A = hlua_state(w, sa);
  B = hlua_state(w, sb);
  CHECK(A && B);
  share(A, "f", B, "f");
  share(B, "g", A, "g");
  CHECK(mt_dostring(B, "local ok, e = pcall(f, 50)\n"
                       "assert(not ok and (e:find('call depth exceeded') or e:find('overflow')), e)\n"
                       "assert(tonumber(f(0)) == 0)") == LUA_OK);
  hlua_world_free(w);
}

/* script -> callback -> hlua_call -> script ... around a ring of 8 states */
static hlua_Script ring[8];

static int hop(void *ud, hlua_World *cw, hlua_Script caller, const hlua_Value *args,
               int32_t nargs, hlua_Value *out, int32_t maxout, int32_t *nout) {
  hlua_Value r[1];
  int32_t n;
  (void)ud; (void)out; (void)maxout;
  if (hlua_call(cw, ring[(caller - ring[0] + 1) % 8], "go", args, nargs, r, 1, &n) != HLUA_OK) {
    hlua_seterror(cw, hlua_lasterror(cw));  /* forward on purpose: only explicit text reaches the script */
    return HLUA_ERROR;
  }
  *nout = 0;
  return HLUA_OK;
}

static void job_callback(void) {
  char code[1024], def[768];
  hlua_Value a, out[1];
  int32_t n;
  char name[16];
  int i;
  snprintf(code, sizeof code, "%sexports.go = function(n) return rec(150, function() return hop(n + 1) end) end\n"
           "exports.ping = function() return 'pong' end", rec_def(def, sizeof def));
  memset(&a, 0, sizeof a);
  a.type = HLUA_INTEGER;
  w = hlua_world_new();
  for (i = 0; i < 8; i++) {
    sprintf(name, "ring%d", i);
    ring[i] = load(name, code);
    CHECK(ring[i] == ring[0] + i && hlua_register(w, ring[i], "hop", hop, NULL) == HLUA_OK);
  }
  CHECK(hlua_call(w, ring[0], "go", &a, 1, out, 1, &n) == HLUA_ERROR);
  CHECK(is_depth_error(hlua_lasterror(w)));
  CHECK(hlua_call(w, ring[0], "ping", NULL, 0, out, 1, &n) == HLUA_OK && out[0].type == HLUA_STRING);
  hlua_world_free(w);
}

#ifdef _WIN32
static unsigned __stdcall thunk(void *fn) { ((void (*)(void))fn)(); return 0; }

static void on_small_stack(void (*fn)(void)) {
  HANDLE t = (HANDLE)_beginthreadex(NULL, (unsigned)stack_kb * 1024, thunk, (void *)fn, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
  CHECK(t != NULL);
  if (t) { WaitForSingleObject(t, INFINITE); CloseHandle(t); }
}
#else
static void *thunk(void *fn) { ((void (*)(void))fn)(); return NULL; }

static void on_small_stack(void (*fn)(void)) {
  pthread_t t;
  pthread_attr_t at;
  CHECK(pthread_attr_init(&at) == 0);
  CHECK(pthread_attr_setstacksize(&at, (size_t)stack_kb * 1024) == 0);
  if (pthread_create(&t, &at, thunk, (void *)fn) == 0) pthread_join(t, NULL);
  else CHECK(0);
  pthread_attr_destroy(&at);
}
#endif

static void test_load(void) { on_small_stack(job_load); }
static void test_deepload(void) { on_small_stack(job_deepload); }
static void test_libs(void) { on_small_stack(job_libs); }
static void test_proxy(void) { for (variant = 0; variant < NVARIANTS; variant++) on_small_stack(job_proxy); }
static void test_callback(void) { for (variant = 0; variant < NVARIANTS; variant++) on_small_stack(job_callback); }

int main(int argc, char **argv) {
  if (argc > 1) stack_kb = atoi(argv[1]);
  printf("stack: %d KB\n", stack_kb);
  MT_RUN(test_libs);
  MT_RUN(test_load);
  MT_RUN(test_deepload);
  MT_RUN(test_proxy);
  MT_RUN(test_callback);
  return MT_DONE();
}
