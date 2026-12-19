/* open705 - the test module of the module system (docs/MODULES.md, emu/fw/test_fw_mod.py; console `mod call MODTEST <fn>`).
 * Checks code, data relocations (a table of pointers in .data), .bss, the API table and api->alloc; `fault` traps on purpose
 * (a module fault must stay inside the module). GPL-3.0-or-later. */
#include "o705mod.h"

static const int v1 = 1000, v2 = 200, v3 = 30;
static const int *tab[3] = { &v1, &v2, &v3 };       /* .data: three ABS32 relocations */
static int counter;                                  /* .bss */
static char text[48];
static uint8_t *heap;

static int add(int a, int b) { return a + b + counter; }
static int fault(int how) { if (how) __builtin_trap(); return 0; }
static uint32_t sum(void) { uint32_t s = 0; for (int i = 0; i < 3; i++) s += (uint32_t)*tab[i]; return s + (heap && heap[0] == 0 ? 4u : 0u); }
static const char *hello(void) { o705_api->snprintf(text, sizeof text, "modtest %u.%u t=%u", o705_api->abi, o705_api->minor, o705_api->time_ms() > 0); return text; }
static uint32_t heapsz(void) { return heap ? 4096u : 0u; }

struct modtest_x { uint32_t ver; int (*add)(int, int); int (*fault)(int); uint32_t (*sum)(void); const char *(*hello)(void); uint32_t (*heap)(void); };
static const struct modtest_x X = { 1, add, fault, sum, hello, heapsz };

static int init(const struct o705_modapi *api)
{
    o705_api = api;
    if (api->abi != O705_MODAPI_ABI) return -1;
    counter = 0;                                     /* (.bss is zero: add(40, 2) = 42) */
    heap = api->alloc(4096);
    api->log("modtest: init, heap %s", heap ? "ok" : "none");
    return heap ? 0 : -2;
}
static void fini(void) { o705_api->log("modtest: fini"); }

O705_MODULE("MODTEST", "1.0", init, fini, &X, 1, 4096, 0);
