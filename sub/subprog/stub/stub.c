/* open705 - open RAM stub for programming the IC-705 sub CPU (STM32L051) application region.
 *
 * It is uploaded by the main CPU through ICOM's boot block exactly like ICOM's own stub "aux1"
 * (boot block 0x080005B6: enciphered upload to 0x20000008, then the boot block erases
 * 0x08002000..0x0800FFFF and calls the word at 0x20000008). It speaks the same enciphered frame
 * format as aux1 (FE FE <cmd> <escaped payload> FD, cipher state continued at 0x20000809/0x2000080A).
 *
 * Why not ICOM's aux1: (1) aux1 command 0 programs ANY address (boot block, EEPROM); (2) aux1
 * command 8 ("compare") erases the boot block when a compared block at/after 0x1F00 differs
 * (aux1 0x200001E0..0x200001F4); (3) aux1 hangs after every failure. This stub:
 *   00 aaaaaa <256 bytes>  program one block; only 0x002000..0x00FF00, block aligned; pages that
 *                          are not blank are erased first; verified by reading back  -> FB / FA
 *   01 hh ll               16-bit byte sum of 0x08000000..0x0800FFFF (as aux1)        -> FB / FA
 *   09 aaaaaa              read back one block 0x000000..0x00FF00 -> FB + 256 bytes, or FA
 *   0A                     identify -> FB 'O' 'S' <version>
 *   0F xx                  as aux1: PA15 (backlight) output low, no answer
 *   10                     -> FB, then system reset
 *   anything else          -> FA
 * It never writes below 0x08002000 and never returns.
 */
#include <stdint.h>

#define R(a)        (*(volatile uint32_t *)(a))
#define SPI_CR1     R(0x40013000)
#define SPI_SR      R(0x40013008)
#define SPI_DR      R(0x4001300C)
#define GPIOA_MODER R(0x50000000)
#define GPIOA_ODR   R(0x50000014)
#define GPIOB_MODER R(0x50000400)
#define GPIOB_IDR   R(0x50000410)
#define GPIOB_BSRR  R(0x50000418)
#define GPIOB_AFRL  R(0x50000420)
#define GPIOC_IDR   R(0x50000810)
#define FL_PECR     R(0x40022004)
#define FL_PEKEYR   R(0x4002200C)
#define FL_PRGKEYR  R(0x40022010)
#define FL_SR       R(0x40022018)
#define SCB_AIRCR   R(0xE000ED0C)

#define SCTRG   (1u << 13)      /* PC13 in  */
#define SCTXD   (1u << 5)       /* PB5 in / MOSI */
#define SCRXD   (1u << 4)       /* PB4 out / MISO */
#define SCACK   (1u << 7)       /* PB7 out */
#define SR_ERRS 0x00032F00u
#define STUB_VERSION 1
#define APP_LO  0x08002000u
#define FL_END  0x08010000u

#define KEY_PREV (*(volatile uint8_t *)0x20000809)
#define KEY_CTR  (*(volatile uint8_t *)0x2000080A)

void stub_main(void);
__attribute__((section(".entry"), used)) static void (*const entry)(void) = stub_main;

static void spi_flush(void)
{
    while (SPI_SR & 1) (void)SPI_DR;
    (void)SPI_DR; (void)SPI_SR;                    /* clears OVR */
}

/* one byte from the main CPU (boot block 0x08000140): 0 = ok, 1 = nothing / overrun */
static int rx(uint8_t *b)
{
    int r = 1;
    spi_flush();
    if (GPIOC_IDR & SCTRG) return 1;
    SPI_CR1 |= 0x40;
    GPIOB_MODER = (GPIOB_MODER & ~(3u << 10)) | (2u << 10);     /* PB5 = SPI1 MOSI */
    GPIOB_AFRL &= ~(0xFu << 20);
    GPIOB_BSRR = SCACK << 16;
    while (!(GPIOC_IDR & SCTRG)) { }
    *b = (uint8_t)SPI_DR;
    if (!(SPI_SR & 0x40)) r = 0;
    GPIOB_BSRR = SCACK;
    GPIOB_MODER &= ~(3u << 10);                                 /* PB5 back to input */
    return r;
}

/* one byte to the main CPU (boot block 0x080001CE) */
static void tx(uint8_t v)
{
    uint8_t dummy;
    spi_flush();
    while (!(GPIOC_IDR & SCTRG)) { }
    while (!(GPIOB_IDR & SCTXD)) { }
    GPIOB_BSRR = SCRXD << 16;                                   /* request: SCRXD low */
    while (GPIOB_IDR & SCTXD) {
        if (!(GPIOC_IDR & SCTRG)) {                             /* the main sends instead */
            GPIOB_BSRR = SCRXD;
            (void)rx(&dummy);
            GPIOB_BSRR = SCRXD << 16;
        }
    }
    GPIOB_MODER = (GPIOB_MODER & ~(3u << 8)) | (2u << 8);       /* PB4 = SPI1 MISO */
    GPIOB_AFRL &= ~(0xFu << 16);
    while (!(SPI_SR & 2)) { }
    SPI_DR = v;
    while (!(SPI_SR & 1)) { }
    GPIOB_BSRR = SCRXD;
    GPIOB_MODER = (GPIOB_MODER & ~(3u << 8)) | (1u << 8);       /* PB4 output high */
}

static int fl_wait(void)
{
    uint32_t n = 400000;
    while ((FL_SR & 1) && --n) { }
    return n == 0;
}

static void fl_unlock(void)
{
    if (FL_PECR & 1) { FL_PEKEYR = 0x89ABCDEFu; FL_PEKEYR = 0x02030405u; }
    if (FL_PECR & 2) { FL_PRGKEYR = 0x8C9DAEBFu; FL_PRGKEYR = 0x13141516u; }
    FL_SR = SR_ERRS | 2;
}

static int program(uint32_t a, const uint8_t *d)
{
    volatile uint32_t *f = (volatile uint32_t *)a;
    const volatile uint8_t *fb = (const volatile uint8_t *)a;
    int bad = 0;
    unsigned i, pg;
    fl_unlock();
    for (pg = 0; pg < 256; pg += 128) {
        for (i = 0; i < 128 && !fb[pg + i]; i++) { }
        if (i < 128) {                                          /* not blank: page erase */
            bad |= fl_wait();
            FL_PECR |= 1u << 9;
            FL_PECR |= 1u << 3;
            f[pg / 4] = 0;
            bad |= fl_wait();
            FL_PECR &= ~(1u << 3);
            FL_PECR &= ~(1u << 9);
        }
    }
    for (i = 0; i < 64 && !bad; i++) {
        uint32_t w = d[4 * i] | (uint32_t)d[4 * i + 1] << 8 | (uint32_t)d[4 * i + 2] << 16 | (uint32_t)d[4 * i + 3] << 24;
        if (!w) continue;                                       /* erased state is 0 */
        bad |= fl_wait();
        f[i] = w;
    }
    bad |= fl_wait();
    if (FL_SR & SR_ERRS) bad = 1;
    FL_SR = SR_ERRS | 2;
    FL_PECR |= 1;                                               /* PELOCK: everything locked again */
    for (i = 0; i < 256; i++) if (fb[i] != d[i]) bad = 1;
    return bad;
}

static void command(const uint8_t *b, unsigned n)
{
    uint32_t a = 0x08000000u + ((uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3]);
    unsigned i;
    switch (b[0]) {
    case 0x00:
        if (n != 260 || (a & 0xFF) || a < APP_LO || a >= FL_END || program(a, b + 4)) break;
        tx(0xFB);
        return;
    case 0x01: {
        const volatile uint8_t *p = (const volatile uint8_t *)0x08000000u;
        uint16_t s = 0;
        if (n != 3) break;
        for (i = 0; i < 0x10000; i++) s = (uint16_t)(s + p[i]);
        if (s != (uint16_t)(b[1] << 8 | b[2])) break;
        tx(0xFB);
        return;
    }
    case 0x09:
        if (n != 4 || (a & 0xFF) || a >= FL_END) break;
        tx(0xFB);
        for (i = 0; i < 256; i++) tx(*(const volatile uint8_t *)(a + i));
        return;
    case 0x0A:
        if (n != 1) break;
        tx(0xFB); tx('O'); tx('S'); tx(STUB_VERSION);
        return;
    case 0x0F:
        if (n != 2) return;
        GPIOA_ODR &= ~(1u << 15);
        GPIOA_MODER = (GPIOA_MODER & ~(3u << 30)) | (1u << 30);
        return;
    case 0x10:
        if (n != 1) break;
        tx(0xFB);
        SCB_AIRCR = 0x05FA0004u;
        for (;;) { }
    }
    tx(0xFA);
}

void stub_main(void)
{
    uint8_t buf[264];
    unsigned n = 0;
    int esc = 0, in = 0;
    for (;;) {
        uint8_t c, p;
        if (rx(&c)) continue;
        p = (uint8_t)((uint8_t)(KEY_PREV + KEY_CTR) ^ c);
        KEY_PREV = p;
        KEY_CTR = (uint8_t)(KEY_CTR + 1);
        if (p == 0xFE) { n = 0; esc = 0; in = 1; continue; }
        if (!in) continue;
        if (p == 0xFD) { in = 0; if (n) command(buf, n); continue; }
        if (p == 0xFF) { esc = 1; continue; }
        if (esc) { p |= 0xF0; esc = 0; }
        if (n < sizeof buf) buf[n++] = p; else in = 0;
    }
}
