/* open705 bootloader - what the core (start.S, plat.c, fault.c) offers to the console/monitor side */
#ifndef PLAT_H
#define PLAT_H
#include <stdint.h>

/* exception frame = the single static exc_regs filled by start.S on every exception */
struct regs { uint32_t r[13], sp, lr, pc, cpsr; };
extern struct regs exc_regs;
enum { EXC_UNDEF = 1, EXC_SVC, EXC_PABT, EXC_DABT, EXC_RSVD, EXC_IRQ, EXC_FIQ };
const char *exc_name(int kind);
uint32_t read_dfsr(void), read_dfar(void), read_ifsr(void), read_ifar(void);

/* setjmp/longjmp that also restore the CPU mode (usable from an exception handler to get back
 * into SVC-mode monitor code). jb = {cpsr, r4-r11, sp, lr}. */
int  svc_setjmp(uint32_t jb[12]);
void svc_longjmp(uint32_t jb[12], int v) __attribute__((noreturn));

/* Enter the context stored in exc_regs (r0-r12, banked sp/lr of the target mode, pc, cpsr).
 * The target mode must differ from the caller's mode: the core runs in SVC mode, so run uploaded
 * code / the gdb debuggee in SYS mode (cpsr 0xDF, +0x20 for Thumb). Does not return; the next
 * exception lands in mon_fault() with exc_regs updated. */
void exc_resume(void) __attribute__((noreturn));
/* `svc #0x705`: use as the lr of uploaded code, its return arrives as mon_fault(.., EXC_SVC) */
void user_return(void);

uint32_t ccnt_read(void);       /* PMU cycle counter, 384 MHz */
uint32_t ms_now(void);          /* ms since boot */
void delay_us(uint32_t us);
void delay_ms(uint32_t ms);
void icache_flush(void);        /* call after writing code to RAM (I-cache is on, MMU/D-cache off) */
void bg_poll(void);             /* LED pattern + con_poll(); the core calls it from its long loops */
void plat_reset(void) __attribute__((noreturn));   /* watchdog reset (stock sequence) */
void core_loop_extra(void);      /* core part of the main loop (POWER-key exit); any loop that replaces the main loop must call it */

/* RAM available to the monitor for uploaded code / gdb programs (never used by the core) */
#define USER_BASE  0x20100000u
#define USER_END   0x209F0000u
#define USER_STACK 0x20A00000u  /* SYS-mode sp preset by start.S */
#endif
