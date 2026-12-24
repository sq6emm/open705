/* open705 product firmware - the module manager's interface (rtcore/mod.c; docs/MODULES.md). Main loop only.
 *
 * Client pattern (the feature's own code, resident):
 *     const struct my_exports *x = mod_get("CWNN", &st);      every (re)start of the feature
 *     if (!x) { st == MOD_PENDING: try again next pass (the load runs sliced in mod_poll); else refused: mod_why() }
 *     ... use x->fn(...) ...
 *     mod_put("CWNN");                                         when the feature is left (the module is unloaded at 0 users)
 * After a CPU fault inside the module (rtcore/fault.c) its users count is forced to 0 and the module is dropped: a client's
 * fault handler forgets the pointer WITHOUT mod_put and calls mod_get again when it restarts. */
#ifndef MOD_H
#define MOD_H
#include <stdint.h>

/* the manifest compiled into the resident image (tools/mkmod.py manifest -> build/fw/mod_manifest.c) */
struct mod_manifest {
    const char *name, *version;
    uint32_t raw_bytes, ram_bytes, heap_bytes;
    uint8_t  sha256[32];
    const char *deps[2];                                /* (from the module header) loaded first, "" = none */
};
extern const struct mod_manifest mod_manifest[];
extern const uint32_t mod_manifest_n;

enum { MOD_READY = 0, MOD_PENDING = 1, MOD_EUNKNOWN = -1, MOD_ENOENT = -2, MOD_ENOMEM = -3, MOD_EBAD = -4, MOD_EHASH = -5,
       MOD_EABI = -6, MOD_EINIT = -7, MOD_EFAULT = -8, MOD_EDISABLED = -9, MOD_EBUSY = -10 };

const void *mod_get(const char *name, int *status);     /* the exports when loaded (users + 1), else 0 and status (MOD_PENDING: a load runs) */
void mod_put(const char *name);                         /* users - 1; at 0 the module is unloaded (fini, slot freed) */
int  mod_state(const char *name);                       /* MOD_READY, MOD_PENDING, 0 > error of the last attempt; MOD_ENOENT = idle / not loaded */
const char *mod_why(const char *name);                  /* the reason of the last refusal ("" = none) */
void mod_poll(void);                                    /* main loop: the sliced load (never while transmitting) */
/* a data pack of the module directory (main/modules/DATA), unpacked to dst (RAM), 8 KiB a call: *d zeroed before the first call.
 * 1 = more, 0 = done and its CRC-32 is right (d->done = its bytes), < 0 = MOD_E* */
struct mod_data { const uint8_t *c; uint32_t raw, n, ci, zpos, crc, done; };
int  mod_data_step(const char *name, void *dst, uint32_t cap, struct mod_data *d);
int  mod_console(const char *args, char *o, int cap);   /* `mod ...` */
int  mod_fault_note(uint32_t pc, uint32_t lr);          /* rtcore/fault.c: 1 = pc / lr inside a loaded module (marked faulted, dropped next pass) */
#endif
