/* libFuzzer: the input is decoded into a Lua constructor program run by script "src" (nested/cyclic/shared tables,
   long and shared strings, closures, odd keys, deep nesting, many closures). Its values go through every copy path:
   export results to the host, host args into scripts, scripts.src reads and calls, proxy calls both ways, error objects,
   callback args and results. Only clean errors are allowed, and the host state stays within the copy caps. */
#include <stdarg.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lua.h"
#include "hlua.h"
#include "hlua_int.h"  /* white-box: w->H for a full collection of the host state */

#define LIMIT (256 * 1024)  /* memory of src and dst */
#define SLACK (64 * 1024)   /* refs and bookkeeping in the host around one copy */
#define NHELD 64

static const uint8_t *D;
static size_t N;
static char code[1 << 16];
static size_t len;
static hlua_Ref held[NHELD];
static int nheld;

static void fail(const char *why) { fprintf(stderr, "fuzz_bridge invariant broken: %s\n", why); abort(); }
static uint8_t u8(void) { if (!N) return 0; N--; return *D++; }

static void emit(const char *fmt, ...) {
  va_list ap;
  int n;
  va_start(ap, fmt);
  n = vsnprintf(code + len, sizeof code - len, fmt, ap);
  va_end(ap);
  if (n < 0 || (size_t)n >= sizeof code - len) fail("generated program too long");
  len += (size_t)n;
}

static void check(hlua_World *w, int rc) {
  const char *e;
  if (rc == HLUA_OK) return;
  if (rc != HLUA_ERROR) fail("return code not HLUA_OK/HLUA_ERROR");
  e = hlua_lasterror(w);
  if (!e || !*e) fail("error without hlua_lasterror text");
}

static void hold(hlua_World *w, const hlua_Value *v) {
  if (v->type != HLUA_TABLE && v->type != HLUA_FUNCTION) return;
  if (!v->ref) fail("table/function value without a ref");
  if (nheld < NHELD) held[nheld++] = v->ref; else hlua_release(w, v->ref);
}

static uint64_t hostmem(hlua_World *w) {
  uint64_t m = 0;
  if (hlua_usage(w, 0, &m, NULL) != HLUA_OK) fail("hlua_usage of the host");
  return m;
}

/* one value expression; d bounds the Lua parser's nesting, the size check bounds the program */
static void gen(int d) {
  static const char *const nums[] = {"0", "-1", "math.maxinteger", "math.mininteger", "0/0", "1/0", "-1/0", "0.5", "-0.0", "2^53"};
  uint8_t c = u8();
  if (d > 6 || len > sizeof code / 4) c = 0;
  switch (c % 12) {
    case 0: emit("nil"); break;
    case 1: emit(c & 16 ? "true" : "false"); break;
    case 2: emit("(%s)", nums[u8() % 10]); break;
    case 3: {  /* short string, any bytes */
      int n = u8() % 16;
      emit("\"");
      while (n--) emit("\\%d", u8());
      emit("\"");
      break;
    }
    case 4: emit("string.rep(S, %d)", u8()); break;  /* up to ~76 KB */
    case 5: emit("S"); break;                         /* shared string */
    case 6: case 7: {  /* table: positional, named and arbitrary keys (nil/NaN keys fail in src: fine) */
      int n = u8() % 6;
      emit("reg({");
      while (n--) {
        switch (u8() % 3) {
          case 0: gen(d + 1); break;
          case 1: emit("k%d = ", u8() % 4); gen(d + 1); break;
          default: emit("["); gen(d + 1); emit("] = "); gen(d + 1); break;
        }
        emit(", ");
      }
      emit("})");
      break;
    }
    case 8: emit("R[%d]", u8() % 8 + 1); break;  /* shared subtable (nil when not made yet) */
    case 9: emit("function() return "); gen(d + 1); emit(" end"); break;
    case 10: emit("nest(%d, ", u8()); gen(d + 1); emit(")"); break;  /* past HB_MAXNEST */
    case 11: emit("many(%d, %d)", u8() * 40, u8() % 2); break;     /* closures: ~175 B as proxies vs ~32 B in src */
  }
}

static const char prelude[] =
  "local R, S = {}, string.rep('s', 300)\n"
  "local function reg(t) R[#R + 1] = t return t end\n"
  "local function nest(n, v) for i = 1, n do v = {v} end return v end\n"
  "local function many(n, k) local t = {} for i = 1, n do t[i] = k == 0 and function() end or {i} end return t end\n"
  "exports.echo = function(...)\n"
  "  local t = table.pack(...)\n"
  "  for i = 1, t.n do if type(t[i]) == 'function' then pcall(t[i], t[i]) end end\n"
  "  return ...\n"
  "end\n"
  "exports.boom = function(v) error(v) end\n"
  "exports.make = function()\n"
  "  R = {}\n";

/* reads src through scripts.src, calls its closures and back into it (dst closure as an arg), forwards to the host */
static const char dstcode[] =
  "exports.run = function(...)\n"
  "  local src = scripts.src\n"
  "  local a = table.pack(src.make())\n"
  "  for i = 1, a.n do if type(a[i]) == 'function' then pcall(a[i]) end end\n"
  "  pcall(src.boom, a[1])\n"
  "  local r = table.pack(src.echo(function() return a[1], a[2] end, ...))\n"
  "  return host(table.unpack(r, 1, r.n))\n"
  "end\n";

static void build(void) {
  int n;
  len = 0;
  emit("%s  local v1, v2, v3 = ", prelude);
  gen(0); emit(", "); gen(0); emit(", "); gen(0); emit("\n");
  for (n = u8() % 4; n--;) {  /* cycles and shared subtables */
    int a = u8() % 8 + 1, b = u8() % 8 + 1, c = u8() % 8 + 1;
    emit("  if R[%d] then R[%d][R[%d] or %d] = R[%d] or v1 end\n", a, a, b, u8(), c);
  }
  if (u8() & 1) emit("  return v1, v2, v3, table.unpack(R, 1, %d)\n", u8() % 40);  /* past 16 results / 32 args */
  else emit("  return v1, v2, v3\n");
  emit("end\n");
}

/* callback: keeps every arg ref and returns the args as results (host -> script) */
static int cb(void *ud, hlua_World *w, hlua_Script caller, const hlua_Value *args, int32_t nargs,
              hlua_Value *out, int32_t maxout, int32_t *nout) {
  int i;
  (void)ud; (void)caller;
  for (i = 0; i < nargs; i++) hold(w, &args[i]);
  *nout = nargs < maxout ? nargs : maxout;
  memcpy(out, args, (size_t)*nout * sizeof *out);
  return HLUA_OK;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  hlua_Policy hp = {0, 4u << 20, 0, 0};
  hlua_Policy p = {HLUA_LIBS_SAFE, LIMIT, 1000000, 200000};
  hlua_Value out[16], res[16], refs[16];
  int32_t n = 0, m, nrefs = 0, i;
  hlua_Script src, dst;
  hlua_World *w;
  uint64_t base;
  int rc;
  D = data; N = size; nheld = 0;
  build();
  if (!(w = hlua_world_new())) fail("hlua_world_new");
  check(w, hlua_register(w, 0, "host", cb, NULL));
  check(w, hlua_policy(w, 0, &hp));
  if (!(dst = hlua_load(w, "dst", dstcode, sizeof dstcode - 1, &p))) fail(hlua_lasterror(w));
  src = hlua_load(w, "src", code, len, &p);
  if (!src) { check(w, HLUA_ERROR); goto done; }
  base = hostmem(w);

  /* script -> host: one copy, capped at 2x src's limit */
  if (hlua_call(w, src, "make", NULL, 0, out, 16, &n) != HLUA_OK) { check(w, HLUA_ERROR); n = 0; }
  if (hostmem(w) > base + 2 * LIMIT + SLACK) fail("host grew past 2x the source's memory limit in one copy");
  for (i = 0; i < n; i++) hold(w, &out[i]);
  for (i = 0; i < n; i++)  /* refs stay valid after the next call; strings in out do not */
    if (out[i].type == HLUA_TABLE || out[i].type == HLUA_FUNCTION) refs[nrefs++] = out[i];

  /* host -> dst args; dst reads/calls src; dst -> host callback; host -> dst results */
  if (hlua_call(w, dst, "run", out, n, res, 16, &m) == HLUA_OK) for (i = 0; i < m; i++) hold(w, &res[i]);
  else check(w, HLUA_ERROR);
  for (i = 0; i < nrefs; i++) {  /* proxy calls from the host, error objects from src */
    if (refs[i].type == HLUA_FUNCTION) {
      if (hlua_callref(w, refs[i].ref, refs, nrefs, res, 16, &m) == HLUA_OK) for (int k = 0; k < m; k++) hold(w, &res[k]);
      else check(w, HLUA_ERROR);
    }
    rc = hlua_call(w, src, "boom", &refs[i], 1, res, 16, &m);
    if (rc == HLUA_OK) fail("error() returned HLUA_OK");
    check(w, rc);
  }

  for (i = 0; i < nheld; i++) hlua_release(w, held[i]);
  hlua_world_tick(w);
  lua_gc(w->H, LUA_GCCOLLECT);  /* runs the proxies' __gc */
  lua_gc(w->H, LUA_GCCOLLECT);  /* frees the finalized proxies */
  hlua_world_tick(w);
  if (hostmem(w) > base + LIMIT) fail("host memory not given back after releasing every ref");
done:
  hlua_world_free(w);
  return 0;
}
