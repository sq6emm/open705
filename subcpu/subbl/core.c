/* open705 sub-CPU bootloader - reset core.
 *
 * Everything between reset and the application lives in the section .core (one slot of 5 pages, A at
 * 0x08000A80 or B at 0x08000180) plus the jump at 0x08000E70: that is the bootloader's "boot path". A
 * replacement of the boot region (docs/SUB_BOOTLOADER.md) keeps the old boot path intact until the single
 * page 0x08000E00 is switched; it relies on this code reading nothing outside its slot on the way to the
 * application (checked by emu/test_subbl.py with every other page erased).
 *
 * What the applications rely on (taken over from ICOM's boot block, checked against it in emulation):
 *   SYSCLK = HSI16, AHB/APB prescalers 1, STOPWUCK = 1, voltage range 1, PWR + SYSCFG clocks on, flash
 *   pre-read on, VTOR = 0x08000000, RAM 0x20000000..0x20001BFF zero, thread mode, MSP = 0x20002000, call of
 *   0x0800220C. RAM 0x20001C00.. (the application's keep words) and the RCC_CSR reset flags are not touched.
 *
 * Application valid = word 0x0800FFFC points at "Icom Inc" (ICOM's rule) and, when the word 0x0800FFF0 is not
 * 0, the CRC-32 of 0x08002000..0x0800FFEF equals it (open705 images carry it; ICOM's 1.20 has 0 there).
 */
#include <stdint.h>
#include "../subfw/hw.h"

#define CORE    __attribute__((section(".core")))
#define CORE_RO __attribute__((section(".core.ro")))
#define FL_ACR    R32(0x40022000)
#define SCB_VTOR  R32(0xE000ED08)
#define KEEP      ((volatile uint32_t *)0x20001C00u)
#define KEEP_MAGIC 0x55504454u          /* "TDPU": the application's (and the updater's) "stay in the updater" */

void core_jump_app(void) __attribute__((noreturn));
void upd_from_reset(uint32_t backlight) __attribute__((noreturn));
void core_reset(void) __attribute__((noreturn));
void core_app_returned(void) __attribute__((noreturn));

static const uint32_t crc_nib[16] CORE_RO = {
    0x00000000u, 0x1DB71064u, 0x3B6E20C8u, 0x26D930ACu, 0x76DC4190u, 0x6B6B51F4u, 0x4DB26158u, 0x5005713Cu,
    0xEDB88320u, 0xF00F9344u, 0xD6D6A3E8u, 0xCB61B38Cu, 0x9B64C2B0u, 0x86D3D2D4u, 0xA00AE278u, 0xBDBDF21Cu,
};
static const uint8_t mark_text[8] CORE_RO = { 'I', 'c', 'o', 'm', ' ', 'I', 'n', 'c' };

static CORE uint32_t crc32(const volatile uint8_t *p, uint32_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    while (n--) {
        c ^= *p++;
        c = (c >> 4) ^ crc_nib[c & 15];
        c = (c >> 4) ^ crc_nib[c & 15];
    }
    return ~c;
}

static CORE int app_valid(void)
{
    uint32_t m = R32(0x0800FFFCu), c;
    if (m != 0x08000F4Cu) {
        if (m < 0x08002000u || m > 0x0800FFF0u) return 0;
        for (int i = 0; i < 8; i++) if (((const volatile uint8_t *)m)[i] != mark_text[i]) return 0;
    }
    c = R32(0x0800FFF0u);
    if (c && crc32((const volatile uint8_t *)0x08002000u, 0xDFF0u) != c) return 0;
    return 1;
}

/* the clock set-up ICOM's boot block leaves for the application (from reset: the CMSIS SystemInit masks it
 * applies first change nothing there and are left out) */
static CORE void clocks(void)
{
    RCC_CFGR |= 1u << 15;                                /* STOPWUCK: HSI16 after STOP */
    SCB_VTOR = 0x08000000u;
    FL_ACR |= 0x40u;                                     /* PRE_READ */
    RCC_APB2ENR |= 1u;                                   /* SYSCFG */
    RCC_APB1ENR |= 1u << 28;                             /* PWR */
    PWR_CR = (PWR_CR & ~(3u << 11)) | (1u << 11);        /* range 1 */
    RCC_ICSCR = (RCC_ICSCR & ~0x1F00u) | 0x1000u;        /* HSITRIM 16 */
    RCC_CR = (RCC_CR & ~9u) | 1u;                        /* HSI16 on, no divider */
    for (uint32_t n = 100000; !(RCC_CR & 4u) && n; n--) { }
    RCC_CFGR = (RCC_CFGR & ~0x3FF3u) | 1u;               /* SW = HSI16, HPRE = PPRE1 = PPRE2 = 1 */
    for (uint32_t n = 100000; ((RCC_CFGR >> 2) & 3u) != 1u && n; n--) { }
}

CORE void core_reset(void)
{
    irq_off();
    clocks();
    for (volatile uint32_t *p = (volatile uint32_t *)0x20000000u; p < KEEP; p++) *p = 0;
    if (KEEP[0] == KEEP_MAGIC && KEEP[1] == ~KEEP_MAGIC && (RCC_CSR & CSR_SFTRSTF)) {
        uint32_t level = KEEP[2];
        KEEP[0] = KEEP[1] = 0;                           /* asked for by a reset into the updater */
        upd_from_reset(level);
    }
    if (app_valid()) core_jump_app();
    upd_from_reset(0);
}

/* the application returned (it must not): a reset that ends in the updater */
CORE void core_app_returned(void)
{
    irq_off();
    KEEP[2] = 0;
    KEEP[0] = KEEP_MAGIC;
    KEEP[1] = ~KEEP_MAGIC;
    __asm__ volatile("dsb");
    SCB_AIRCR = 0x05FA0004u;
    for (;;) { }
}
