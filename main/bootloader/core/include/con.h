#ifndef CON_H
#define CON_H
#include <stdint.h>
/* console transport + monitor, implemented by the USB agent */
int  con_init(void);                       /* USB3R3V on, USB0 device + CDC; 0 ok, <0 err (also logged via log_printf) */
void con_poll(void);                       /* service USB; call often from the main loop */
int  con_read(void *buf, int max);         /* non-blocking */
int  con_write(const void *buf, int n);
int  con_connected(void);
void mon_poll(void);                       /* human console + GDB RSP over con_* */
typedef int (*mon_cmd_fn)(int argc, char **argv);
int  mon_register(const char *name, const char *help, mon_cmd_fn fn);  /* you register sd/flash/restore/reboot cmds */
void mon_fault(void *ctx, int kind);       /* your abort/undef handlers call this; it must return to the monitor loop */
/* provided BY YOU for them: */
int  log_printf(const char *fmt, ...);     /* SD log (+ console mirror) */
int  sec_token_ok(const char *tok);        /* per-session unlock check for dangerous pokes */
int  addr_write_allowed(uint32_t a, uint32_t n, int unlocked); /* deny-list: flash XIP window always refused, dangerous peripheral ranges need unlocked */

/* ---- notes from the core side (see also include/plat.h and docs/INTEGRATION.md) ----
 * mon_fault(ctx, kind): ctx = struct regs * (plat.h: r0-r12, sp, lr, pc, cpsr of the interrupted
 *   context; pc already adjusted to the faulting / bkpt instruction), kind = EXC_* (plat.h).
 *   It is called in the exception mode (ABT/UND/SVC-exception stack, IRQ/FIQ masked). If it returns,
 *   start.S resumes the (possibly modified) frame with exc_resume. Before the main loop runs, faults
 *   are handled by the core (boot-step recovery) and mon_fault is not called.
 * log_printf(): timestamped line to the RAM ring and \OPEN705\LOG.TXT (synced per line). Not mirrored to
 *   the console unless the core is executing a console command.
 * sec_token_ok(tok): true when tok equals this session's token (8 hex digits, printed by the core
 *   command `token`). addr_write_allowed(): 1 = allowed, 0 = refused (see main/bootloader/core/sec.c for the list). */
#endif
