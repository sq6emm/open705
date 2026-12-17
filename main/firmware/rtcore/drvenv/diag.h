/* open705 product firmware - what the shared drivers in ../drivers expect of their image (they were moved out of main/diag/, whose
 * diag.h they include). This is the product's own version of that header: only the declarations the drivers use, implemented
 * by the RT-core (main/firmware/rtcore/drvglue.c, plat.c, log.c). It is on the include path of main/firmware/ only (main/firmware/Makefile -Irtcore/drvenv);
 * main/diag/ keeps its own. No console, no test runner: t_fail() and friends only keep the message for the caller. */
#ifndef DIAG_H
#define DIAG_H
#include "svc.h"

/* ---- results: drivers report a failure through a context with a message (diag: a test's) */
enum { T_NOTRUN = 0, T_PASS, T_FAIL, T_SKIP, T_UNKNOWN, T_WARN };
struct tctx { char msg[96]; };
int  t_pass(struct tctx *c, const char *fmt, ...);
int  t_fail(struct tctx *c, const char *fmt, ...);
int  t_skip(struct tctx *c, const char *fmt, ...);
int  t_warn(struct tctx *c, const char *fmt, ...);
int  test_expired(void);                    /* 0 always: the product has no test time limit */

/* ---- platform (main/firmware/rtcore/plat.c, drvglue.c) */
void bg_poll(void);                         /* every long wait: watchdog */
int  pll_locked(void);                      /* UNLK P0_4: 1 = the V/UHF synthesizer (LMX2571) is locked */
int  wait_ms(uint32_t ms);                  /* 0 = waited (the product has no abort) */
void safe_state(void);
int  rails_get(void);                       /* 1 = PWRS on (counted references: the receive path and the receiver hold one each) */
void rails_put(void);
extern int pwrs_refs;
void dprintf(const char *fmt, ...);         /* (diag: console line) -> the RAM log */
int  log_printf(const char *fmt, ...);
extern int ui_sub_ok;                       /* the sub-CPU link is up (hmi.c) */
#endif
