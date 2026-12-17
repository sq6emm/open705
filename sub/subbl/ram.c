/* open705 sub-CPU bootloader - flash routines run from RAM 0x20000608 (copied there before a stub starts).
 *
 * The table at 0x20000608 is an interface of the stub ICOM's main firmware uploads (ICOM aux1 0x200001EE:
 * "blx *(0x20000008 + 0x600)" when a compared boot-region block differs): table[0] erases the boot region
 * 0x08000000..0x08001FFF, table[1] the application region 0x08002000..0x0800FFFF; 0 = done. The updater
 * calls table[1] itself before it starts a stub. Pages are erased from the top down, so the page holding
 * the application's marker word 0x0800FFFC goes first; blank pages are skipped.
 * Everything here must stay in RAM while it runs: no calls outside this file, literals in the same section.
 */
#include <stdint.h>

#define RAMF __attribute__((section(".ramfunc"), noinline, used))
#define R32(a) (*(volatile uint32_t *)(a))
#define FL_PECR    R32(0x40022004)
#define FL_PEKEYR  R32(0x4002200C)
#define FL_PRGKEYR R32(0x40022010)
#define FL_SR      R32(0x40022018)
#define SR_ERRS    0x00032F00u

uint32_t ram_erase_boot(void);
uint32_t ram_erase_app(void);

static RAMF uint32_t wait_done(void)
{
    uint32_t n = 400000;
    while ((FL_SR & 1u) && --n) { }
    return n == 0 || (FL_SR & SR_ERRS) != 0;
}

static RAMF uint32_t erase_range(uint32_t lo, uint32_t hi)
{
    uint32_t bad = 0, a = hi;
    if (FL_PECR & 1u) { FL_PEKEYR = 0x89ABCDEFu; FL_PEKEYR = 0x02030405u; }
    if (FL_PECR & 2u) { FL_PRGKEYR = 0x8C9DAEBFu; FL_PRGKEYR = 0x13141516u; }
    FL_SR = SR_ERRS | 2u;
    while (a > lo) {
        volatile uint32_t *p;
        uint32_t i;
        a -= 128;
        p = (volatile uint32_t *)a;
        for (i = 0; i < 32 && !p[i]; i++) { }
        if (i == 32) continue;
        bad |= wait_done();
        FL_PECR |= 1u << 9;                 /* ERASE */
        FL_PECR |= 1u << 3;                 /* PROG */
        p[0] = 0;
        bad |= wait_done();
        FL_PECR &= ~(1u << 3);
        FL_PECR &= ~(1u << 9);
        FL_SR = SR_ERRS | 2u;
        for (i = 0; i < 32; i++) if (p[i]) bad = 1;
    }
    FL_PECR |= 1u;                          /* PELOCK: everything locked again */
    return bad;
}

RAMF uint32_t ram_erase_boot(void) { return erase_range(0x08000000u, 0x08002000u); }
RAMF uint32_t ram_erase_app(void)  { return erase_range(0x08002000u, 0x08010000u); }

__attribute__((section(".ramtab"), used)) uint32_t (*const ram_table[2])(void) = { ram_erase_boot, ram_erase_app };
