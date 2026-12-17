/* probe xipcheck - the XIP-after-write experiment of `flash xipcheck` (main/bootloader/core/xipchk.c) for a radio that
 * still runs bootloader 0.2 (70f2a8882957): the same code, run through the monitor's `go`.
 *
 *   go 0x20100000            asks for the word SCRATCH on the console (30 s), then runs the experiment:
 *                            flash id / status check, 4 test writes of the scratch block 0xFF0000 and
 *                            the original content back - through the running bootloader's own
 *                            ll_erase / ll_program and its write window (nothing below 0x100000 can be
 *                            touched; they refuse it). Nothing else is written; no rail, no pin changes.
 *   result 00000000 = done, the 0.3 order verified and the block restored; bad00004 = see the lines.
 *
 * The one probe that writes flash (docs/PROBES.md: "never in any probe: flash" - this is the documented
 * exception, owner's request 2026-12-13: prove the XIP hypothesis on the scratch block before blupdate).
 * Built against a given bootloader build (main/probes/Makefile SVCB=...): for the radio, against the kept 0.2
 * build build/stale_bl02_70f2a8882957 (see docs/BOOTLOADER.md "XIP check"). */
#include "probe.h"
#include "svcapi.h"
#define XC_PROBE
#include "../../bootloader/core/xipchk.c"

const char probe_name[] = "xipcheck";
const uint32_t probe_default_seconds = 120;

static uint8_t bufs[3][0x10000];

static void out(const char *fmt, ...)
{
    char b[168]; va_list ap;
    va_start(ap, fmt); pr_vsnprintf(b, 160, fmt, ap); va_end(ap);
    pr_printf("%s", b);
    (void)pr_poll();                    /* USB service between lines (the console queue is 4 KiB) */
}

uint32_t probe_main(uint32_t a0, uint32_t a2, uint32_t a3)
{
    const uint8_t *fwm = (const uint8_t *)0x18100000u;
    struct xc_env e;
    (void)a2; (void)a3;
    if (a0 != 0) { pr_printf("xipcheck: a0 must be 0"); return PR_E_ARG; }
    pr_wdt_off();                       /* a block erase takes longer than the watchdog period; nothing is switched */
    /* scratch block free? (a firmware-main package whose payload reaches 0xFF0000 would own it; the bootloader's limit is 9 MiB) */
    if (fwm[0] == 'O' && fwm[1] == '7' && fwm[2] == '0' && fwm[3] == '5' && fwm[4] == 'F' && fwm[5] == 'W' && fwm[6] == 'M' && fwm[7] == '1') {
        uint32_t len = fwm[56] | (uint32_t)fwm[57] << 8 | (uint32_t)fwm[58] << 16 | (uint32_t)fwm[59] << 24;
        pr_printf("xipcheck: firmware-main package in flash, payload %u bytes, ends at 0x%06x", len, 0x100100u + len);
        if (len > XC_BLOCK - 0x100100u) { pr_printf("xipcheck: firmware-main reaches the scratch block - nothing written"); return PR_E_HW; }
    }
    pr_printf("xipcheck: rewrites flash 0x%06x-0x%06x 5 times (4 patterns, then the original). Type SCRATCH + Enter within 30 s", XC_BLOCK, XC_BLOCK + 0xFFFFu);
    if (!pr_confirm("SCRATCH", 30)) return PR_E_NOCONF;
    e.out = out;
    e.erase = (int (*)(uint32_t))SVC_ll_erase;
    e.program = (int (*)(uint32_t, const uint8_t *))SVC_ll_program;
    e.win_lo = (uint32_t *)SVC_win_lo;
    e.win_hi = (uint32_t *)SVC_win_hi;
    e.fl_err = (const char *const *)SVC_fl_err;
    e.orig = bufs[0]; e.want = bufs[1]; e.prev = bufs[2];
    return xc_run(&e) ? PR_E_HW : PR_OK;
}
