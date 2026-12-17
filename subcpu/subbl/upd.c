/* open705 sub-CPU bootloader - updater.
 *
 * Speaks the update protocol of ICOM's boot block (byte for byte as the main CPU sees it; evidence and
 * addresses in docs/SUB_BOOTLOADER.md section 1), so that every main-CPU side that exists keeps working:
 * ICOM's main firmware (its restore of the sub-CPU, with ICOM's RAM stub), and open705's subprog with the
 * open stub (installer, bootloader svc, diag, product firmware). Byte link = SPI1 slave, one byte per SCTRG
 * transaction, SCACK / SCRXD / SCTXD handshake.
 *
 *   wait:      FC frames act (FC 00 hi lo = backlight, FC 02 x = LEDs); "ICOM4075S" -> 55
 *   handshake: 00 -> 00; s -> ~s (cipher seed); key -> AA (0x1E or 0x63) / FF; "0.00-000" -> AA / FF (lower
 *              than the installed application's version text, unless key 0x63); length hi lo -> echoed;
 *              stub bytes deciphered to 0x20000008 (c = (prev + ctr) ^ p, prev = plain, ctr++, prev0 = s ^ key,
 *              ctr0 = 0x4B; state kept at 0x20000809 / 0x2000080A for the stub)
 *   then:      flash routines + table to 0x20000608 (table[0] = erase 0x08000000..0x08001FFF, table[1] =
 *              erase 0x08002000..0x0800FFFF, top page first), table[1](), AA, call *(0x20000008)
 *
 * Differences from ICOM's (deliberate): no endless loop after a refusal or a timeout (back to "wait"); stub
 * length limited to 4..0x600 bytes (above, ICOM's would overwrite its own flash routines); transmit gates
 * PC6..PC8 driven low on every entry; a fault or a returning stub resets into this updater.
 */
#include <stdint.h>
#include "../subfw/hw.h"

#define SCB_VTOR   R32(0xE000ED08)
#define FL_ACR     R32(0x40022000)
#define EXTI_IMR_  R32(0x40010400)
#define EXTI_FTSR_ R32(0x4001040C)
#define SYSCFG_EXTICR4 R32(0x40010014)
#define STUB_BASE  0x20000008u
#define STUB_MAX   0x600u
#define KEY_BYTE   (*(volatile uint8_t *)0x20000808u)
#define PREV       (*(volatile uint8_t *)0x20000809u)
#define CTR        (*(volatile uint8_t *)0x2000080Au)
#define RAMTAB     ((volatile uint32_t *)0x20000608u)
#define KEEP       ((volatile uint32_t *)0x20001C00u)
#define KEEP_MAGIC 0x55504454u
#define T_BYTE_MS  1500u        /* between handshake / stub bytes (ICOM: about 1 s, then endless loop) */
#define T_TX_MS    2000u        /* the main CPU has to fetch an answer byte */
#define T_TRG_MS   50u          /* SCTRG low -> high of one byte transaction */

extern const uint8_t __ram_lma[], __ram_vma[], __ram_end[];
extern const uint32_t __uvec[];

void upd_from_reset(uint32_t backlight) __attribute__((noreturn));
void upd_from_app_c(void) __attribute__((noreturn));
void upd_fault(void) __attribute__((noreturn));
uint32_t abi_cmp(const uint8_t *a, const uint8_t *b, uint32_t n);
void abi_spi_flush(void);
void abi_gpio_init(void);
void abi_tim2_init(void);

static uint32_t ms;

static void tick(void)
{
    if (SYST_CSR & 0x10000u) ms++;
}

static void reset_to_updater(void) __attribute__((noreturn));
static void reset_to_updater(void)
{
    irq_off();
    KEEP[2] = (RCC_APB1ENR & 1u) ? TIM2->CCR1 : 0;
    KEEP[0] = KEEP_MAGIC;
    KEEP[1] = ~KEEP_MAGIC;
    __asm__ volatile("dsb");
    SCB_AIRCR = 0x05FA0004u;
    for (;;) { }
}

void upd_fault(void) { reset_to_updater(); }

/* ---- ABI of ICOM application 1.20 (it calls these boot-region addresses) ---- */
uint32_t abi_cmp(const uint8_t *a, const uint8_t *b, uint32_t n)
{
    while (n--) if (*a++ != *b++) return 1;
    return 0;
}

void abi_spi_flush(void)
{
    (void)SPI_DR;
    (void)SPI_SR;
}

/* the board's pin set-up (IC901, service manual p86): every output low except SCACK / SCRXD (idle high),
 * PA15 = TIM2_CH1 (backlight), PA13/PA14 SWD, link SCK on PB3, SCTRG (PC13) falling edge on EXTI13 */
void abi_gpio_init(void)
{
    RCC_IOPENR |= 0x8Fu;
    GPIOA->ODR = 0;          GPIOA->MODER = 0xA955FF1Fu; GPIOA->PUPDR = 0x24000000u;
    GPIOA->OSPEEDR = ~0u;    GPIOA->OTYPER = 0;          GPIOA->AFRH = 0x50000000u;
    GPIOB->ODR = PB_SCACK | PB_SCRXD; GPIOB->MODER = 0x5555419Fu; GPIOB->PUPDR = 0;
    GPIOB->OSPEEDR = ~0u;    GPIOB->OTYPER = 0;          GPIOB->AFRL = 0;
    GPIOC->ODR = 0;          GPIOC->MODER = 0x01155F00u; GPIOC->PUPDR = 0x40000000u;
    GPIOC->OSPEEDR = 0xFFFFFF3Fu; GPIOC->OTYPER = 0;
    EXTI_IMR_ = 1u << 13;    SYSCFG_EXTICR4 = 0x20u;     EXTI_FTSR_ = 1u << 13;
    GPIOD->ODR = 0;          GPIOD->MODER = 0;           GPIOD->PUPDR = 0x10u;
    GPIOD->OSPEEDR = 0x30u;  GPIOD->OTYPER = 0;
    GPIOH->ODR = 0;          GPIOH->MODER = 5u;          GPIOH->PUPDR = 0;
    GPIOH->OSPEEDR = 0xFu;   GPIOH->OTYPER = 0;
}

static void tim2_setup(uint32_t level)
{
    RCC_APB1RSTR |= 1u;
    RCC_APB1RSTR &= ~1u;
    RCC_APB1ENR |= 1u;
    TIM2->PSC = 0;
    TIM2->ARR = 415;            /* 16 MHz / 416 = 38.5 kHz */
    TIM2->EGR = 1;
    TIM2->CR1 = 0x80;
    TIM2->CR2 = 0;
    TIM2->SMCR = 0;
    TIM2->CCMR1 = 0x68;         /* PWM 1, preload */
    TIM2->CCR1 = level >= 415u ? 416u : level;
    TIM2->CCER = 1;
    TIM2->SR = 0;
    TIM2->CR1 = 0x81;
}

void abi_tim2_init(void)
{
    irq_off();
    tim2_setup(0);
    irq_on();
}

/* ---- byte link ---- */
static void spi_flush(void)
{
    while (SPI_SR & 1u) (void)SPI_DR;
    (void)SPI_DR;
    (void)SPI_SR;
}

/* one byte from the main CPU: 0 = byte, 1 = no transaction now, 2 = overrun / several bytes / timeout */
static int rx(uint8_t *b)
{
    uint32_t t0;
    int r = 2;
    spi_flush();
    if (GPIOC->IDR & PC_SCTRG) return 1;
    SPI_CR1 |= 0x40u;
    GPIOB->MODER = (GPIOB->MODER & ~(3u << 10)) | (2u << 10);    /* PB5 = SPI1 MOSI */
    GPIOB->AFRL &= ~(0xFu << 20);
    GPIOB->BSRR = PB_SCACK << 16;
    t0 = ms;
    while (!(GPIOC->IDR & PC_SCTRG)) { tick(); if (ms - t0 > T_TRG_MS) break; }
    if ((GPIOC->IDR & PC_SCTRG) && (SPI_SR & 1u)) {              /* a whole byte arrived (RXNE), not a stale DR */
        *b = (uint8_t)SPI_DR;
        if (!(SPI_SR & 0x40u)) r = 0;
    }
    GPIOB->BSRR = PB_SCACK;
    GPIOB->MODER &= ~(3u << 10);                                 /* PB5 back to input */
    return r;
}

/* one byte to the main CPU (request with SCRXD low, the main answers SCTXD low and clocks it): 0 = sent */
static int tx(uint8_t v)
{
    uint8_t dummy;
    uint32_t t0 = ms;
    int r = 1;
    spi_flush();
    while (!(GPIOC->IDR & PC_SCTRG) || !(GPIOB->IDR & PB_SCTXD)) { tick(); if (ms - t0 > T_TX_MS) return 1; }
    GPIOB->BSRR = PB_SCRXD << 16;
    while (GPIOB->IDR & PB_SCTXD) {
        tick();
        if (!(GPIOC->IDR & PC_SCTRG)) {                          /* the main sends instead: take it, ask again */
            GPIOB->BSRR = PB_SCRXD;
            (void)rx(&dummy);
            GPIOB->BSRR = PB_SCRXD << 16;
        }
        if (ms - t0 > T_TX_MS) { GPIOB->BSRR = PB_SCRXD; return 1; }
    }
    SPI_CR1 |= 0x40u;
    GPIOB->MODER = (GPIOB->MODER & ~(3u << 8)) | (2u << 8);      /* PB4 = SPI1 MISO */
    GPIOB->AFRL &= ~(0xFu << 16);
    while (!(SPI_SR & 2u)) { tick(); if (ms - t0 > T_TX_MS) goto out; }
    SPI_DR = v;
    while (!(SPI_SR & 1u)) { tick(); if (ms - t0 > T_TX_MS) goto out; }
    r = 0;
out:
    GPIOB->BSRR = PB_SCRXD;
    GPIOB->MODER = (GPIOB->MODER & ~(3u << 8)) | (1u << 8);      /* PB4 output, high */
    return r;
}

static int rx_wait(uint8_t *b)
{
    uint32_t t0 = ms;
    for (;;) {
        IWDG_KR = 0xAAAAu;                                       /* no effect unless an application started it */
        if (rx(b) == 0) return 0;
        tick();
        if (ms - t0 > T_BYTE_MS) return -1;
    }
}

/* ---- the handshake ---- */
/* 8 characters -> value, 4 bits each; '-', '.', 'A', 'J', 'E' count as 0; anything else makes it 0 */
static uint32_t version_value(const volatile uint8_t *s)
{
    uint32_t r = 0;
    for (int i = 0; i < 8; i++) {
        uint8_t c = s[i];
        r <<= 4;
        if (c >= '0' && c <= '9') r += (uint32_t)(c - '0');
        else if (c != '-' && c != '.' && c != 'A' && c != 'J' && c != 'E') return 0;
    }
    return r;
}

static uint32_t installed_version(void)
{
    uint32_t p = R32(0x0800FFF4u);
    if (p < 0x08000000u || p > 0x0800FFF0u) return 0;            /* erased application: nothing to compare */
    return version_value((const volatile uint8_t *)p);
}

static void handshake(void)
{
    uint8_t b, key, ver[8];
    uint32_t n, i;
    volatile uint8_t *dst = (volatile uint8_t *)STUB_BASE;
    do { if (rx_wait(&b)) return; } while (b != 0x00);
    if (tx(0x00)) return;
    if (rx_wait(&b)) return;
    PREV = b;
    if (tx((uint8_t)~b)) return;
    if (rx_wait(&key)) return;
    KEY_BYTE = key;
    PREV = (uint8_t)(PREV ^ key);
    CTR = 0x4B;
    if (key != 0x1E && key != 0x63) { (void)tx(0xFF); return; }   /* 0x1E: "CTCSS AGC" at *(0x08001FFC) */
    if (tx(0xAA)) return;
    for (i = 0; i < 8; i++) if (rx_wait(&ver[i])) return;
    if (key != 0x63 && version_value(ver) < installed_version()) { (void)tx(0xFF); return; }
    if (tx(0xAA)) return;
    if (rx_wait(&b)) return;
    n = (uint32_t)b << 8;
    if (rx_wait(&b)) return;
    n |= b;
    if (n < 4 || n > STUB_MAX) { (void)tx(0xFF); return; }
    if (tx((uint8_t)(n >> 8)) || tx((uint8_t)n)) return;
    for (i = 0; i < n; i++) {
        uint8_t p;
        if (rx_wait(&b)) return;
        p = (uint8_t)((uint8_t)(PREV + CTR) ^ b);
        PREV = p;
        CTR = (uint8_t)(CTR + 1);
        dst[i] = p;
    }
    for (i = 0; i < (uint32_t)(__ram_end - __ram_vma); i++)
        ((volatile uint8_t *)__ram_vma)[i] = __ram_lma[i];
    if (((uint32_t (*)(void))RAMTAB[1])() != 0) { (void)tx(0xFF); return; }
    (void)tx(0xAA);
    ((void (*)(void))R32(STUB_BASE))();
    reset_to_updater();                                          /* a stub must not return */
}

/* ---- wait for the main CPU ---- */
static void leds(uint8_t x)
{
    GPIOA->BSRR = (x & 1u ? PA_LED_RX : PA_LED_RX << 16) | (x & 2u ? PA_LED_TX : PA_LED_TX << 16);
}

static void backlight(uint32_t level)
{
    if (!(RCC_APB1ENR & 1u) || !(TIM2->CR1 & 1u)) tim2_setup(0);
    TIM2->CCR1 = level >= 415u ? 416u : level;
}

static void serve(void) __attribute__((noreturn));
static void serve(void)
{
    static const uint8_t magic[9] = { 'I', 'C', 'O', 'M', '4', '0', '7', '5', 'S' };
    uint8_t win[9], fr[10];
    unsigned flen = 0, esc = 0;
    for (unsigned i = 0; i < 9; i++) win[i] = 0;
    for (;;) {
        uint8_t b;
        IWDG_KR = 0xAAAAu;
        tick();
        if (rx(&b)) continue;
        if (b == 0xFC) { flen = 1; esc = 0; continue; }
        if (b == 0xFE) {
            if (flen >= 2 && !esc) {
                if (fr[0] == 2) leds(fr[1]);
                else if (fr[0] == 0 && flen >= 4) backlight((uint32_t)fr[1] << 8 | fr[2]);
            }
            flen = 0;
            continue;
        }
        if (b == 0xFF) {
            if (flen) { if (esc) flen = 0; else esc = 1; }
            continue;
        }
        if (flen) {
            if (flen >= 10) { flen = 0; continue; }
            if (esc) {
                if (b < 0x0B || b > 0x0F) { flen = 0; continue; }
                b = (uint8_t)(b + 0xF0);
                esc = 0;
            }
            fr[flen - 1] = b;
            flen++;
            continue;
        }
        for (unsigned i = 0; i < 8; i++) win[i] = win[i + 1];
        win[8] = b;
        unsigned i;
        for (i = 0; i < 9 && win[i] == magic[i]; i++) { }
        if (i < 9) continue;
        for (i = 0; i < 9; i++) win[i] = 0;
        if (tx(0x55)) continue;
        handshake();
    }
}

static void link_setup(void)
{
    RCC_IOPENR |= 0x8Fu;
    GPIOC->BSRR = (PC_TXS | PC_VTXS | PC_UTXS) << 16;            /* transmit gates low (if driven at all) */
    GPIOB->BSRR = PB_SCACK | PB_SCRXD;
    GPIOB->MODER = (GPIOB->MODER & ~((3u << 6) | (3u << 8) | (3u << 10) | (3u << 14))) |
                   (2u << 6) | (1u << 8) | (1u << 14);           /* PB3 SCK (AF0), PB4 / PB7 out high, PB5 in */
    GPIOB->AFRL &= ~((0xFu << 12) | (0xFu << 16) | (0xFu << 20));
    GPIOC->MODER &= ~(3u << 26);                                 /* PC13 SCTRG in */
    RCC_APB2ENR |= 1u << 12;
    RCC_APB2RSTR |= 1u << 12;                                    /* SPI1 back to a byte boundary */
    RCC_APB2RSTR &= ~(1u << 12);
    SPI_CR2 = 0;
    SPI_CR1 = 0x283;                                             /* slave, SSM, LSB first, CPOL 1, CPHA 1 */
    SYST_RVR = 15999;                                            /* 1 ms at 16 MHz, polled */
    SYST_CVR = 0;
    SYST_CSR = 5;
}

/* from reset: no valid application, or asked for by the keep words */
void upd_from_reset(uint32_t backlight_level)
{
    irq_off();
    SCB_VTOR = (uint32_t)__uvec;
    abi_gpio_init();
    EXTI_IMR_ = 0;                                               /* (polled here) */
    tim2_setup(backlight_level);
    link_setup();
    serve();
}

/* 0x080007BC: an application hands over (interrupts off, fresh stack) */
void upd_from_app_c(void)
{
    NVIC_ICER = ~0u;
    NVIC_ICPR = ~0u;
    SYST_CSR = 0;
    SCB_VTOR = (uint32_t)__uvec;
    link_setup();
    serve();
}
