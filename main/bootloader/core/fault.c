/* open705 bootloader - exception policy.
 * start.S saves the interrupted context to exc_regs and calls fault_c(). Faults during the boot
 * steps are recovered by the core (the failing step is skipped); once the main loop runs every
 * exception is handed to the monitor (mon_fault), which owns probes, uploaded code and gdb. */
#include "svc.h"

struct regs exc_regs, panic_regs;
uint32_t boot_jb[12];
volatile int boot_jb_armed, main_loop_running, panic_count;
int panic_kind;

const char *exc_name(int k)
{
    static const char *n[] = {"?", "undef", "svc", "pabt", "dabt", "rsvd", "irq", "fiq"};
    return n[k >= 1 && k <= 7 ? k : 0];
}

void fault_c(struct regs *r, int kind)
{
    fl_force_xip();                       /* never leave the flash in manual mode / armed */
    if (plat_resetting || handed_over) plat_reset_now(); /* fault in the clean-up before a reset, or after the hand-over
                                             * (firmware-main crashed before it set its own vectors): reset */
    /* whatever operation was interrupted is over: give the key / idle handling and the LED back */
    op_inhibit = 0; in_disk_io = 0; led_busy(0); led_key_override = -1;
    if (main_loop_running) {
        mon_fault(r, kind);
        return;                           /* monitor chose to resume the frame */
    }
    panic_regs = *r; panic_kind = kind; panic_count++;
    if (boot_jb_armed) { boot_jb_armed = 0; svc_longjmp(boot_jb, kind); }
    for (;;) led_set(1);                  /* fault before any recovery point: solid LED */
}
