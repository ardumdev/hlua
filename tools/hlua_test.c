/* hlua_test: runs every exports.test_* of each script under the hlua sandbox. See doc/hlua/c/testing-scripts.md */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hlua.h"
#include "lauxlib.h"

typedef struct { const char *dir; hlua_Policy pol; } Cfg;

static int cmpstr(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

/* shortcut: reads the whole file into memory, scripts are small; returns NULL if unreadable */
static char *slurp(const char *path, size_t *len) {
  FILE *f = fopen(path, "rb");
  size_t cap = 4096, n = 0, r;
  char *buf;
  if (!f) return NULL;
  buf = (char *)malloc(cap);
  while (buf && (r = fread(buf + n, 1, cap - n, f)) > 0) {
    n += r;
    if (n == cap) { char *nb = (char *)realloc(buf, cap *= 2); if (!nb) { free(buf); buf = NULL; } else buf = nb; }
  }
  fclose(f);
  *len = n;
  return buf;
}

static hlua_Script load_file(hlua_World *w, const Cfg *c, const char *name, const char *path) {
  size_t len;
  char *code = slurp(path, &len);
  hlua_Script s;
  if (!code) { hlua_seterror(w, "cannot read file"); return 0; }
  s = hlua_load(w, name, code, len, &c->pol);
  free(code);
  return s;
}

static int resolver(void *ud, hlua_World *w, const char *name) {
  const Cfg *c = (const Cfg *)ud;
  char path[4096];
  if (snprintf(path, sizeof path, "%s/%s.lua", c->dir, name) >= (int)sizeof path) return HLUA_ERROR;
  return load_file(w, c, name, path) ? HLUA_OK : HLUA_ERROR;
}

/* runs one script file; adds to *pass / *fail */
static void run_file(const Cfg *base, const char *path, int *pass, int *fail) {
  Cfg c = *base;
  char dir[4096], name[65];
  const char *slash = strrchr(path, '/'), *bs = strrchr(path, '\\'), *file;
  size_t n, dl;
  hlua_World *w;
  hlua_Script s;
  lua_State *L;
  char **names = NULL;
  int cnt = 0, cap = 0, i;
  if (bs && (!slash || bs > slash)) slash = bs;
  file = slash ? slash + 1 : path;
  dl = slash ? (size_t)(slash - path) : 0;
  if (!c.dir) {
    if (dl >= sizeof dir) dl = sizeof dir - 1;
    if (slash) memcpy(dir, path, dl); else dir[dl++] = '.';
    dir[dl] = 0;
    c.dir = dir;
  }
  n = strlen(file);
  if (n > 4 && !strcmp(file + n - 4, ".lua")) n -= 4;
  if (n > 64) n = 64;
  memcpy(name, file, n); name[n] = 0;

  w = hlua_world_new();
  hlua_world_resolver(w, resolver, &c);
  s = load_file(w, &c, name, path);
  if (!s) { printf("FAIL %s: %s\n", name, hlua_lasterror(w)); (*fail)++; hlua_world_free(w); return; }

  L = hlua_state(w, s);  /* game code: the only way to list exports */
  lua_getglobal(L, "exports");
  if (lua_istable(L, -1)) {
    lua_pushnil(L);
    while (lua_next(L, -2)) {
      if (lua_type(L, -2) == LUA_TSTRING && lua_isfunction(L, -1) && !strncmp(lua_tostring(L, -2), "test_", 5)) {
        if (cnt == cap) { cap = cap ? cap * 2 : 16; names = (char **)realloc(names, cap * sizeof *names); }
        names[cnt] = strdup(lua_tostring(L, -2));
        if (names[cnt]) cnt++;
      }
      lua_pop(L, 1);
    }
  }
  lua_pop(L, 1);
  qsort(names, (size_t)cnt, sizeof *names, cmpstr);
  for (i = 0; i < cnt; i++) {
    hlua_Value out[16];
    int32_t nout;
    hlua_world_tick(w);
    if (hlua_call(w, s, names[i], NULL, 0, out, 16, &nout) == HLUA_OK) { printf("PASS %s.%s\n", name, names[i]); (*pass)++; }
    else { printf("FAIL %s.%s: %s\n", name, names[i], hlua_lasterror(w)); (*fail)++; }
    free(names[i]);
  }
  free(names);
  hlua_world_free(w);
}

int main(int argc, char **argv) {
  Cfg c = { NULL, { HLUA_LIBS_SAFE, 4u << 20, 2000000, 1000000 } };
  int i, pass = 0, fail = 0, nfiles = 0;
  for (i = 1; i < argc; i++) {
    const char *a = argv[i];
    int more = i + 1 < argc;
    if (!strcmp(a, "--trusted")) c.pol.libs = HLUA_LIBS_ALL;
    else if (!strcmp(a, "--memory") && more) c.pol.memory = strtoull(argv[++i], NULL, 10);
    else if (!strcmp(a, "--steps-per-call") && more) c.pol.steps_per_call = strtoull(argv[++i], NULL, 10);
    else if (!strcmp(a, "--steps-per-frame") && more) c.pol.steps_per_frame = strtoull(argv[++i], NULL, 10);
    else if (!strcmp(a, "--dir") && more) c.dir = argv[++i];
    else if (a[0] == '-' && a[1]) goto usage;
    else { argv[++nfiles] = argv[i]; }  /* compact script paths to the front */
  }
  if (!nfiles) goto usage;
  for (i = 1; i <= nfiles; i++) run_file(&c, argv[i], &pass, &fail);
  printf("%d passed, %d failed\n", pass, fail);
  return (fail == 0 && pass > 0) ? 0 : 1;
usage:
  fprintf(stderr, "usage: hlua_test [--trusted] [--memory BYTES] [--steps-per-call N] [--steps-per-frame N] [--dir DIR] script.lua...\n");
  return 2;
}
