/* open705 bootloader - weak fallbacks for the console/monitor interface (include/con.h). The real
 * implementation lives in main/bootloader/core/usb/ and main/bootloader/core/mon/ and overrides these at link time. */
#include "svc.h"
#define WEAK __attribute__((weak))
WEAK int  con_init(void) { log_printf("con: no USB console in this build (stub)"); return -1; }
WEAK void con_poll(void) { }
WEAK void con_shutdown(void) { }
WEAK void con_flush(uint32_t ms) { (void)ms; }
WEAK int  con_read(void *buf, int max) { (void)buf; (void)max; return 0; }
WEAK int  con_write(const void *buf, int n) { (void)buf; return n; }
WEAK int  con_connected(void) { return 0; }
WEAK void mon_poll(void) { }
WEAK int  mon_register(const char *name, const char *help, mon_cmd_fn fn) { (void)name; (void)help; (void)fn; return 0; }
WEAK void mon_fault(void *ctx, int kind)
{
    struct regs *r = ctx;
    log_printf("FAULT %s pc=%08x lr=%08x (no monitor): halting", exc_name(kind), r->pc, r->lr);
    for (;;) led_set(1);
}
