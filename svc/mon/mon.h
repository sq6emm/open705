/* open705 bootloader - debug monitor internals (console in mon.c, GDB remote stub in gdb.c) */
#ifndef MON_H
#define MON_H
#include "svc.h"

struct fault_info { int kind; uint32_t pc, cpsr, dfar, dfsr, ifar, ifsr; };
extern struct fault_info mon_last_fault;    /* last exception taken by the debuggee / a probe / the monitor */
extern struct regs dbg;                     /* debuggee context (uploaded code, gdb program) */
extern int mon_brk;                         /* 1 = host activity interrupts running uploaded code */
extern int mon_unlocked;                    /* session token accepted (`unlock <token>`) */

void mprintf(const char *fmt, ...);         /* console line (CR LF appended) */
/* guarded memory access: 0 ok, -1 CPU fault (see mon_last_fault), -2 refused by the write policy.
 * width 1/2/4, or 0 = 4/2 for an aligned access of exactly that length, else bytes */
int  mon_mem_read(uint32_t addr, void *buf, uint32_t len, int width);
int  mon_mem_write(uint32_t addr, const void *buf, uint32_t len, int width);
/* run the debuggee context until its next exception; returns EXC_* (dbg + mon_last_fault updated) */
int  mon_run(void);
int  mon_step(void);                        /* one instruction via temporary breakpoints (ARM + Thumb) */
void mon_dbg_reset(void);                   /* fresh debuggee context: SYS mode, sp = USER_STACK, lr = user_return */
int  mon_exec(char *line);                  /* run one console command line; 0 ok, -1 unknown */

#define BKPT_ARM   0xE7F001F0u              /* permanently undefined (ARM); -> EXC_UNDEF with pc on it */
#define BKPT_THUMB 0xDE01u                  /* permanently undefined (Thumb) */
int  mon_is_bkpt(uint32_t pc, uint32_t cpsr);

extern int gdb_active;
void gdb_enter(void);
void gdb_rx(uint8_t c);
#endif
