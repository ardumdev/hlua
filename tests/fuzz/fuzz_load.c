/* libFuzzer: arbitrary script text loaded and run under the untrusted policy. Any HLUA_ERROR is fine. */
#include <stdint.h>
#include <stddef.h>
#include "hlua.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  static const char *const names[] = {"init", "update", "f", "main"};
  hlua_World *w = hlua_world_new();
  if (!w) return 0;
  hlua_Policy p = {HLUA_LIBS_SAFE, 1u << 20, 1000000, 200000};
  hlua_Script s = hlua_load(w, "mod", (const char *)data, size, &p);
  if (s) {
    hlua_Value arg = {HLUA_INTEGER}, out[4];
    arg.integer = 7;
    for (int i = 0; i < 4; i++) {
      int32_t n;
      hlua_call(w, s, names[i], NULL, 0, out, 4, &n);
      hlua_call(w, s, names[i], &arg, 1, out, 4, &n);
    }
  }
  hlua_world_tick(w);
  hlua_world_tick(w);
  hlua_world_free(w);
  return 0;
}
