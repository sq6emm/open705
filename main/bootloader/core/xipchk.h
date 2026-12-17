/* open705 - XIP-after-write experiment on the scratch block 0xFF0000 (main/bootloader/core/xipchk.c).
 * Built into the bootloader (`flash xipcheck`, main/bootloader/core/cmd.c) and into the probe main/probes/xipcheck, which
 * runs the same code on bootloader 0.2 (the one on the radio) through the monitor's `go`. */
#ifndef XIPCHK_H
#define XIPCHK_H
#include <stdint.h>

#define XC_BLOCK 0x00FF0000u               /* the only block this code erases / programs */

struct xc_env {
    void (*out)(const char *fmt, ...);     /* one console line */
    /* the running bootloader's low-level primitives (main/bootloader/core/flash.c, identical in 0.2 and 0.3): manual mode
     * must be on; they refuse every address outside [*win_lo, *win_hi) and everything below 0x100000 */
    int  (*erase)(uint32_t addr);
    int  (*program)(uint32_t addr, const uint8_t *page);
    uint32_t *win_lo, *win_hi;
    const char *const *fl_err;             /* the bootloader's last flash error text */
    uint8_t *orig, *want, *prev;           /* 3 x 64 KiB of RAM */
};

/* 0 = every step done, the 0.3 order verified, original content restored; <0 = see the lines printed */
int xc_run(const struct xc_env *e);
#endif
