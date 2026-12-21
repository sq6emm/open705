/* open705 sub firmware - board functions of IC901: pins, backlight, ADC, region
 * matrix, PLL (LMX2571) and FPGA serial lines, transmit gates. Register values that mirror the
 * stock application are marked with its flash address. */
#include "fw.h"

void delay_us(unsigned us)
{
    for (volatile unsigned n = us * 2u; n; n--) { }             /* about 8 cycles per turn at 16 MHz */
}

/* stock 0x080022BA: every output low except SCRXD and SCACK; PA13/14 stay SWD.
 * full = 0 leaves the four link pins PB4..PB7 as the link driver has them. */
void board_gpio_standby(int full)
{
    RCC_IOPENR |= 0x8F;
    GPIOA->ODR = 0;
    GPIOA->MODER = 0xA955FF1F; GPIOA->PUPDR = 0x24000000; GPIOA->OSPEEDR = 0xFFFFFFFF; GPIOA->OTYPER = 0;
    GPIOA->AFRH = (GPIOA->AFRH & 0x0FFFFFFFu) | 0x50000000u;    /* PA15 = TIM2_CH1 */
    if (full) {
        GPIOB->ODR = PB_SCRXD | PB_SCACK;
        GPIOB->MODER = 0x5555419F;
    } else {
        GPIOB->BSRR = 0xFF04u << 16;
        GPIOB->MODER = (GPIOB->MODER & 0x0000FF00u) | (0x5555419Fu & ~0x0000FF00u);
    }
    GPIOB->AFRL &= 0xFFFF0FFFu;                                 /* PB3 = SPI1_SCK */
    GPIOB->PUPDR = 0; GPIOB->OSPEEDR = 0xFFFFFFFF; GPIOB->OTYPER = 0;
    GPIOC->ODR = 0;
    GPIOC->MODER = 0x01155F00; GPIOC->PUPDR = 0x40000000; GPIOC->OSPEEDR = 0xFFFFFF3F; GPIOC->OTYPER = 0;
    GPIOD->ODR = 0; GPIOD->MODER = 0; GPIOD->PUPDR = 0x10; GPIOD->OSPEEDR = 0x30;
    GPIOH->ODR = 0; GPIOH->MODER = 5; GPIOH->PUPDR = 0; GPIOH->OSPEEDR = 0xF;
}

/* stock 0x08000A58: TIM2 channel 1 PWM on PA15, 16 MHz / 416 = 38.5 kHz */
void tim2_init(void)
{
    RCC_APB1ENR |= 1;
    TIM2->CR1 = 0;
    TIM2->PSC = 0;
    TIM2->ARR = 415;
    TIM2->CCMR1 = 0x68;
    TIM2->CCR1 = 0;
    TIM2->CCER = 1;
    TIM2->EGR = 1;
    TIM2->SR = 0;
    TIM2->CR1 = 0x81;
}

void backlight_set(unsigned level)                              /* stock 0x080049B6 */
{
    TIM2->CCR1 = level < 415 ? level : 416;
}

static void adc_on(void)
{
    unsigned n;
    RCC_APB2ENR |= 1u << 9;
    ADC_CFGR1 = 0;                                              /* 12 bit, single, software start */
    ADC_SMPR = 4;                                               /* stock value */
    if (ADC_CR & 1) return;
    ADC_CR = 1u << 31;                                          /* ADCAL */
    for (n = 100000; (ADC_CR & (1u << 31)) && n; n--) { }
    ADC_ISR = 0x89F;
    ADC_CR = 1;                                                 /* ADEN */
    for (n = 100000; !(ADC_ISR & 1) && n; n--) { }
}

static void adc_off(void)
{
    if (ADC_CR & 1) {
        unsigned n;
        ADC_CR = 2;                                             /* ADDIS */
        for (n = 100000; (ADC_CR & 1) && n; n--) { }
    }
    ADC_CCR = 0;
    RCC_APB2ENR &= ~(1u << 9);
}

uint16_t adc_read(unsigned ch)
{
    unsigned n;
    if (!(RCC_APB2ENR & (1u << 9)) || !(ADC_CR & 1)) return 0xFFFF;
    if (ch == 17 && !(ADC_CCR & (1u << 22))) { ADC_CCR |= 1u << 22; delay_us(3000); }
    if (ch == 18 && !(ADC_CCR & (1u << 23))) { ADC_CCR |= 1u << 23; delay_us(20); }
    ADC_CHSELR = 1u << ch;
    ADC_ISR = 0x1E;
    ADC_CR = 1u | 4u;                                           /* ADSTART */
    for (n = 20000; !(ADC_ISR & 4) && n; n--) { }
    if (!n) return 0xFFFF;
    return (uint16_t)(ADC_DR & 0xFFF);
}

/* stock 0x08004A50: PB8..PB15 high one at a time, read PC0..PC2 after ten equal samples */
void matrix_scan(void)
{
    uint32_t saved = GPIOB->ODR & 0xFF00u;
    uint8_t m[3] = { 0, 0, 0 };
    for (unsigned k = 0; k < 8; k++) {
        uint32_t v = 0, last = 0xFFFFFFFFu;
        unsigned same = 0, guard = 0;
        GPIOB->BSRR = (0xFF00u << 16) | (0x100u << k);
        delay_us(10);
        while (same < 10 && guard++ < 1000) {
            v = GPIOC->IDR & 7;
            if (v == last) same++; else { same = 0; last = v; }
        }
        for (unsigned i = 0; i < 3; i++) if (v & (1u << i)) m[i] |= (uint8_t)(1u << k);
    }
    GPIOB->BSRR = (0xFF00u << 16) | saved;
    for (unsigned i = 0; i < 3; i++) matrix[i] = m[i];
}

/* ---- LMX2571 on PCK / PDAT / PLSTB, chip enable PC12 (stock 0x08002AD8, 0x0800304C, 0x08002636).
 * PC12 = net RESPL, straight to IC201 pin 19 CE (SM p.90). The chip's supply 3R3V (Vcc3p3 pins through EP201) is not
 * switched with it, so CE alone starts the internal LDOs (VregVCO 2.2 uF C205, VrefVCO 0.1 uF C204, SM p.90).
 * SNAS654A 7.5.1: CE HIGH, wait 100 us for the LDOs, then R0 RESET=1: fw.h PLL_CE_SETTLE_US. */
void pll_enable(void)
{
    if ((GPIOC->MODER >> 22 & 3) == 1 && (GPIOC->ODR & PC_PLCE)) return;
    GPIOC->BSRR = PC_PLSTB;
    GPIOC->MODER = (GPIOC->MODER & ~(3u << 22)) | (1u << 22);   /* latch line becomes an output, high */
    GPIOC->BSRR = PC_PLCE;
    delay_us(PLL_CE_SETTLE_US);
}

uint16_t pll_words;                                             /* words clocked into the LMX2571 since reset */
uint16_t pll_r0;                                                /* R0 shadow (op.c): RESET is written as R0 | 0x2000 (stock 0x08002672) */

void pll_write(uint8_t reg, uint16_t val)
{
    uint32_t w = (uint32_t)(reg & 0x7F) << 16 | val;            /* bit 23 = 0: write */
    GPIOC->BSRR = PC_PLSTB << 16;
    for (int i = 23; i >= 0; i--) {
        GPIOC->BSRR = (PC_PCK << 16) | ((w >> i) & 1 ? PC_PDAT : PC_PDAT << 16);
        GPIOC->BSRR = PC_PCK;                                   /* data taken on the rising edge */
    }
    GPIOC->BSRR = (PC_PCK | PC_PDAT) << 16;
    GPIOC->BSRR = PC_PLSTB;
    pll_words++;
}

/* register values the stock application loads at PLL start (its 0x08002F54 / 0x08002CC0) */
const struct pll_reg { uint8_t reg; uint16_t val; } pll_tab[] = {
    { 60, 0xA000 }, { 58, 0x8C00 }, { 53, 0x7806 }, { 47, 0x0000 }, { 46, 0x001A }, { 42, 0x0200 },
    { 41, 0x0008 }, { 40, 0x081C }, { 39, 0x11FB }, { 35, 0x2854 }, { 34, 0xC000 }, { 33, 0 }, { 32, 0 },
    { 31, 0 }, { 30, 0 }, { 29, 0 }, { 28, 0 }, { 27, 0 }, { 26, 0 }, { 25, 0 }, { 24, 0x0010 },
    { 23, 0x0344 }, { 22, 0x9168 }, { 21, 0x0204 }, { 20, 0x3027 }, { 19, 0xFC00 }, { 18, 0xE2B0 },
    { 17, 0 }, { 16, 0 }, { 15, 0 }, { 14, 0 }, { 13, 0 }, { 12, 0 }, { 11, 0 }, { 10, 0 }, { 9, 0 },
    { 8, 0 }, { 7, 0 }, { 6, 0x0061 }, { 5, 0x0101 }, { 4, 0 }, { 3, 0 }, { 2, 0 }, { 1, 0 },
};

const unsigned pll_tab_n = sizeof pll_tab / sizeof pll_tab[0];

/* chip enable, reset, the start-up set -> words written */
unsigned pll_load_table(void)
{
    unsigned n = 0;
    pll_enable();
    pll_write(0, (uint16_t)(pll_r0 | 0x2000));                  /* RESET */
    delay_us(PLL_RESET_US);
    for (unsigned i = 0; i < sizeof pll_tab / sizeof pll_tab[0]; i++, n++) pll_write(pll_tab[i].reg, pll_tab[i].val);
    delay_us(PLL_SET_US);                                       /* then the LO registers and R0 with FCAL_EN, last */
    return n + 1;
}

unsigned pll_init_default(void)
{
    unsigned n = pll_load_table();
    pll_write(0, 0x0043);
    op_pll_raw(1);
    return n + 1;
}

/* ---- FPGA tuning word: USART1 synchronous, PA8 clock, PA9 data, PA10 strobe (stock 0x080025AA,
 * 0x0800244C): four bytes, most significant byte first with its top two bits 0, then a strobe pulse */
void fpga_word(uint32_t w)
{
    unsigned n;
    if (!(RCC_APB2ENR & (1u << 14)) || !(USART1->CR1 & 1)) {
        RCC_CCIPR = (RCC_CCIPR & ~3u) | 2u;                     /* USART1 clock = HSI16 */
        RCC_APB2ENR |= 1u << 14;
        USART1->CR1 = 0;
        USART1->CR2 = 0x0900;                                   /* CLKEN, LBCL, CPOL 0, CPHA 0 */
        USART1->CR3 = 0;
        USART1->BRR = 0x10;                                     /* 2 Mbit/s with OVER8 */
        USART1->CR1 = 0x8009;                                   /* OVER8, TE, UE */
        GPIOA->BSRR = PA_FPSTB << 16;
        GPIOA->AFRH = (GPIOA->AFRH & ~0xFFu) | 0x44u;           /* PA8 = CK, PA9 = TX */
        GPIOA->MODER = (GPIOA->MODER & ~(0xFu << 16)) | (0xAu << 16);
    }
    for (int i = 3; i >= 0; i--) {
        uint8_t b = (uint8_t)(w >> (8 * i));
        if (i == 3) b &= 0x3F;
        for (n = 20000; !(USART1->ISR & 0x80) && n; n--) { }
        USART1->TDR = b;
    }
    for (n = 20000; !(USART1->ISR & 0x40) && n; n--) { }
    GPIOA->BSRR = PA_FPSTB;
    delay_us(40);                                               /* ICOM: high from the TC interrupt to its next main-loop
                                                                 * pass (0x0800289A .. 0x08002834), ~30 us; 2.00 had 2 us */
    GPIOA->BSRR = PA_FPSTB << 16;
}

static void fpga_off(void)
{
    if (RCC_APB2ENR & (1u << 14)) { USART1->CR1 = 0; RCC_APB2ENR &= ~(1u << 14); }
}

void board_run_enter(void)
{
    adc_on();
    con_init();
    matrix_scan();
}

void board_run_leave(void)
{
    tx_gate_off();
    op_reset();                                                 /* the PLL lines go low below: chip disabled */
    fpga_off();
    adc_off();
    TIM2->CCR1 = 0;
    TIM2->EGR = 1;
    board_gpio_standby(0);                                      /* PLL lines, LEDs, strobes low */
    con_off();
}
