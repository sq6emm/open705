/* open705 boot-region writer (BBW): replaces the sub-CPU boot region 0x08000000..0x08001FFF (ICOM's boot
 * block -> open705 bootloader, back, or one bootloader version by the next) so that a power cut at any point
 * but one leaves a radio that boots and finishes the job by itself.
 *
 * It is installed as an ordinary application through the updater that is in place, together with a job
 * (tools/mkbbw.py, at 0x0800C000): the new region N, its boot path page mask, the boot path page mask of the
 * region in place O and the CRC-32 of each of O's 64 pages. A boot path = the pages a boot region needs from
 * reset to the start of a valid application. Both paths must go through the page holding 0x08000E70 (X, page
 * 28; the reset vector in pages 0/1 is the same in all regions and never written) and share no other page.
 *
 * Every start (the job is restartable): check its own CRC and the job, then
 *   X not yet N:   O's boot path intact (page CRCs)?  else stop.
 *                  phase 1: every page outside O's boot path (and not 0, 1, X) := N   (O keeps booting BBW)
 *                  N's boot path except X = N now?  else stop.
 *                  phase 2: X := N    <- the only step a power cut can break (erase + its non-zero words)
 *   phase 3:       every other page := N                                         (N boots BBW now)
 *   end (only before any page was written: "stop"; or after phase 3): erase BBW's last page (marker 0x0800FFFC, CRC) and reset; a page that does not take once writing has begun = reset and run again (never retire then): the boot region in
 *                  place finds no application and waits in its updater for the main CPU.
 * Nothing here talks to the main CPU; pins stay as reset left them (transmit gates: inputs, pulled down).
 */
#include <stdint.h>
#include "../../subfw/hw.h"

#define FL_PRGKEYR R32(0x40022010)
#define SR_ERRS 0x00032F00u
#define NPAGE 64u
#define XP 28u
#define JOB_MAGIC 0x5742374Fu                    /* "O7BW" */

struct job {
    uint32_t magic, version;
    uint32_t mask_o[2], mask_n[2];
    uint32_t crc_n, crc_o;
    uint32_t page_crc_o[NPAGE];
};
#define JOB ((const struct job *)0x0800C000u)
#define NEW ((const uint32_t *)0x0800C200u)
#define REGION ((volatile uint32_t *)0x08000000u)

void bbw_main(void) __attribute__((noreturn));

static const uint32_t crc_nib[16] = {
    0x00000000u, 0x1DB71064u, 0x3B6E20C8u, 0x26D930ACu, 0x76DC4190u, 0x6B6B51F4u, 0x4DB26158u, 0x5005713Cu,
    0xEDB88320u, 0xF00F9344u, 0xD6D6A3E8u, 0xCB61B38Cu, 0x9B64C2B0u, 0x86D3D2D4u, 0xA00AE278u, 0xBDBDF21Cu,
};

static uint32_t crc32(const volatile uint8_t *p, uint32_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    while (n--) {
        c ^= *p++;
        c = (c >> 4) ^ crc_nib[c & 15];
        c = (c >> 4) ^ crc_nib[c & 15];
    }
    return ~c;
}

static int bit(const uint32_t m[2], unsigned p) { return (int)((m[p >> 5] >> (p & 31)) & 1u); }

static int is_new(unsigned p)
{
    for (unsigned i = 0; i < 32; i++) if (REGION[p * 32 + i] != NEW[p * 32 + i]) return 0;
    return 1;
}

static int fl_wait(void)
{
    uint32_t n = 400000;
    while ((FL_SR & 1u) && --n) { }
    return n == 0;
}

static void fl_unlock(void)
{
    if (FL_PECR & 1u) { FL_PEKEYR = 0x89ABCDEFu; FL_PEKEYR = 0x02030405u; }
    if (FL_PECR & 2u) { FL_PRGKEYR = 0x8C9DAEBFu; FL_PRGKEYR = 0x13141516u; }
    FL_SR = SR_ERRS | 2u;
}

static void erase_page(volatile uint32_t *f)
{
    (void)fl_wait();
    FL_PECR |= 1u << 9;
    FL_PECR |= 1u << 3;
    f[0] = 0;
    (void)fl_wait();
    FL_PECR &= ~(1u << 3);
    FL_PECR &= ~(1u << 9);
    FL_SR = SR_ERRS | 2u;
}

/* page p := N (erase if not blank, then only the non-zero words: erased flash reads 0); 0 = done */
static int write_page(unsigned p)
{
    volatile uint32_t *f = REGION + p * 32;
    const uint32_t *src = NEW + p * 32;
    for (unsigned attempt = 0; attempt < 3; attempt++) {
        unsigned i;
        fl_unlock();
        for (i = 0; i < 32 && !f[i]; i++) { }
        if (i < 32) erase_page(f);
        for (i = 0; i < 32; i++) {
            if (!src[i] || f[i]) continue;
            (void)fl_wait();
            f[i] = src[i];
        }
        (void)fl_wait();
        FL_SR = SR_ERRS | 2u;
        FL_PECR |= 1u;
        if (is_new(p)) return 0;
    }
    return 1;
}

/* end of the job either way: BBW is no application any more, the boot region in place takes over */
static void finish(void) __attribute__((noreturn));
static void finish(void)
{
    fl_unlock();
    erase_page((volatile uint32_t *)0x0800FF80u);
    FL_PECR |= 1u;
    __asm__ volatile("dsb");
    SCB_AIRCR = 0x05FA0004u;
    for (;;) { }
}

/* a page did not take after the job started writing: BBW must NOT retire now (the updater pages of the old or
 * the new region may be half-written, and only BBW can still finish them). Reset and run again; a flash that
 * fails for good keeps the sub-CPU in this loop (recovery: programmer, docs/SUB_BOOTLOADER.md 3.3). */
static void retry(void) __attribute__((noreturn));
static void retry(void)
{
    FL_PECR |= 1u;
    __asm__ volatile("dsb");
    SCB_AIRCR = 0x05FA0004u;
    for (;;) { }
}

void bbw_main(void)
{
    const struct job *j = JOB;
    unsigned p;
    if (crc32((const volatile uint8_t *)0x08002000u, 0xDFF0u) != R32(0x0800FFF0u)) finish();
    if (j->magic != JOB_MAGIC || j->version != 1) finish();
    if (crc32((const volatile uint8_t *)NEW, 0x2000u) != j->crc_n) finish();
    for (p = 0; p < NPAGE; p++)
        if (bit(j->mask_o, p) && bit(j->mask_n, p) && p != 0 && p != 1 && p != XP) finish();
    if (!bit(j->mask_o, XP) || !bit(j->mask_n, XP)) finish();
    if (!is_new(0) || !is_new(1)) finish();                     /* the vector table pages are never written */

    if (!is_new(XP)) {
        for (p = 0; p < NPAGE; p++)
            if (bit(j->mask_o, p) && crc32((const volatile uint8_t *)(REGION + p * 32), 128) != j->page_crc_o[p])
                finish();
        for (p = 2; p < NPAGE; p++)                             /* phase 1 */
            if (p != XP && !bit(j->mask_o, p) && !is_new(p) && write_page(p)) retry();
        for (p = 2; p < NPAGE; p++)
            if (p != XP && bit(j->mask_n, p) && !is_new(p)) retry();
        if (write_page(XP)) retry();                           /* phase 2: the switch */
    }
    for (p = 2; p < NPAGE; p++)                                 /* phase 3 */
        if (!is_new(p) && write_page(p)) retry();
    finish();
}
