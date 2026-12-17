/* open705 sub diagnostic firmware - link to the main CPU, the stock application's protocol.
 *
 * main -> sub: the main waits for SCACK high, pulls SCTRG low; we enable SPI1 (slave, LSB first,
 *   CPOL 1, CPHA 1) with DMA on receive and answer SCACK low; the main clocks one frame and
 *   raises SCTRG; we take the frame and raise SCACK.
 * sub -> main: we pull SCRXD (PB4, GPIO) low while SCTXD and SCTRG are high; the main answers
 *   SCTXD low; we hand PB4 to SPI1 and send the frame by DMA; the main clocks until FE and
 *   raises SCTXD.
 * Frames: FB Ax Ax FE mode; FC <offset> <data> FE command struct / report; FD <cmd> <data> FE
 * open705 diagnostics. Bytes >= 0xFB inside a frame travel as FF, (b & 0x0F). */
#include "fw.h"

#define SPI_CFG   0x0283u       /* SSM, LSBFIRST, CPOL, CPHA; slave selected (SSI = 0) */
#define RXMAX     64
#define TXREQ_MS  100u
#define TX_MS     30u

volatile uint8_t link_state, mode_req, cmd_dirty, req_dirty, diag_pending, diag_len;
volatile uint16_t link_rx_frames, link_rx_errors, link_tx_frames, link_tx_fail;
volatile uint16_t link_sctrg_falls;
uint8_t link_recoveries;
uint8_t diag_buf[64];
uint8_t link_txbuf[128];
static uint8_t rxbuf[RXMAX], rxdummy;
static volatile uint8_t tx_result, tx_len;
static volatile uint32_t tx_t0;

/* SPI1 back to a byte boundary, empty TX buffer, no RXNE / OVR: an RCC reset, as ICOM's application does
 * before every transfer (its 0x080039A0, called at 0x08003FBA for a report and 0x080041D6 for a frame).
 * SPE = 0 alone does not do it on the chip: one transfer with stray or missing clock edges left the slave
 * off its byte boundary and every later frame was garbage (radio 2026-12-08: acknowledged, never acted on). */
static void spi_reset(void)
{
    RCC_APB2RSTR |= 1u << 12;
    RCC_APB2RSTR &= ~(1u << 12);
    SPI_CR1 = SPI_CFG; SPI_CR2 = 0;
}

static void tx_stop(int ok)
{
    GPIOB->BSRR = PB_SCRXD;
    GPIOB->MODER = (GPIOB->MODER & ~(3u << 8)) | (1u << 8);     /* PB4 GPIO output, high */
    DMA_CCR(3) = 0; DMA_CCR(2) = 0;
    spi_reset();
    EXTI_IMR &= ~PB_SCTXD;
    EXTI_PR = PB_SCTXD;
    link_state = LS_IDLE;
    tx_result = ok ? 1 : 2;
    if (ok) link_tx_frames++; else link_tx_fail++;
}

static unsigned unescape(uint8_t *dst, unsigned max, const uint8_t *p, unsigned n)
{
    unsigned k = 0, esc = 0;
    for (unsigned i = 0; i < n; i++) {
        uint8_t b = p[i];
        if (esc) { b |= 0xF0; esc = 0; }
        else if (b == 0xFF) { esc = 1; continue; }
        if (k < max) dst[k] = b;
        k++;
    }
    return k;
}

static const uint8_t req_mask[3] = { 0x0C, 0x3F, 0x3B };   /* 0D: 1, 3 requests; 0, 4, 5 one-shot (op.c) */

static void parse(const uint8_t *f, unsigned n)
{
    uint8_t tmp[RXMAX];
    unsigned k;
    if (n < (f[0] == 0xFD ? 3u : 4u) || f[n - 1] != 0xFE) { link_rx_errors++; return; }
    switch (f[0]) {
    case 0xFB:
        if (n == 4 && f[1] == f[2] && f[1] >= 0xA1 && f[1] <= 0xA4) { mode_req = f[1]; break; }
        link_rx_errors++;
        return;
    case 0xFC:
        if (f[1] > CMD_SIZE - 1) { link_rx_errors++; return; }
        k = unescape(tmp, sizeof tmp, f + 2, n - 3);
        for (unsigned i = 0; i < k && f[1] + i < CMD_SIZE; i++) {
            unsigned o = f[1] + i;
            if (o >= 0x0B && o <= 0x0D) {                       /* request bits stay set until served */
                uint8_t rq = req_mask[o - 0x0B];
                cmd[o] = (uint8_t)((tmp[i] & ~rq) | ((cmd[o] | tmp[i]) & rq));
                req_dirty = 1;
            } else cmd[o] = tmp[i];
        }
        cmd_dirty = 1;
        break;
    case 0xFD:
        if (diag_pending) { link_rx_errors++; return; }
        k = unescape(diag_buf, sizeof diag_buf, f + 1, n - 2);
        if (k == 0 || k > sizeof diag_buf) { link_rx_errors++; return; }
        diag_len = (uint8_t)k;
        diag_pending = 1;
        break;
    default:
        link_rx_errors++;
        return;
    }
    link_rx_frames++;
}

static void rx_begin(void)
{
    if (link_state == LS_TXREQ || link_state == LS_TX) tx_stop(0);
    DMA_CCR(2) = 0;
    spi_reset();
    DMA_CNDTR(2) = RXMAX;
    DMA_CMAR(2) = (uint32_t)rxbuf;
    DMA_CCR(2) = 0x81;                                          /* MINC, EN */
    SPI_CR2 = 1;                                                /* RXDMAEN */
    SPI_CR1 = SPI_CFG | 0x40;
    GPIOB->MODER = (GPIOB->MODER & ~(3u << 10)) | (2u << 10);   /* PB5 = SPI1 MOSI */
    link_state = LS_RX;
    GPIOB->BSRR = PB_SCACK << 16;
}

static void rx_end(void)
{
    unsigned n = RXMAX - DMA_CNDTR(2);
    unsigned ovr = SPI_SR & 0x40;
    DMA_CCR(2) = 0;
    spi_reset();
    GPIOB->MODER &= ~(3u << 10);                               /* PB5 input */
    EXTI_PR = PB_SCTXD;
    link_state = LS_IDLE;
    if (ovr || n >= RXMAX) link_rx_errors++; else parse(rxbuf, n);
    GPIOB->BSRR = PB_SCACK;
}

static void tx_go(void)
{
    unsigned n = tx_len;
    DMA_CCR(3) = 0; DMA_CCR(2) = 0;
    spi_reset();
    DMA_CNDTR(3) = n; DMA_CMAR(3) = (uint32_t)link_txbuf;
    DMA_CNDTR(2) = n; DMA_CMAR(2) = (uint32_t)&rxdummy;         /* counts the bytes really clocked */
    SPI_CR2 = 3;
    DMA_CCR(2) = 0x01;
    DMA_CCR(3) = 0x91;                                          /* MINC, DIR, EN */
    SPI_CR1 = SPI_CFG | 0x40;
    GPIOB->MODER = (GPIOB->MODER & ~(3u << 8)) | (2u << 8);     /* PB4 = SPI1 MISO */
    link_state = LS_TX;
    tx_t0 = ms;
}

/* EXTI4_15: SCTRG (PC13) both edges, SCTXD (PB5) both edges while a report is on offer */
void link_exti(void)
{
    uint32_t pr = EXTI_PR;
    if (pr & PC_SCTRG) {
        EXTI_PR = PC_SCTRG;
        if (!(GPIOC->IDR & PC_SCTRG)) {
            link_sctrg_falls++;
            if (link_state != LS_RX) rx_begin();
        } else if (link_state == LS_RX) rx_end();
    }
    if (pr & PB_SCTXD & EXTI_IMR) {
        EXTI_PR = PB_SCTXD;
        if (link_state == LS_TXREQ) {
            if (!(GPIOB->IDR & PB_SCTXD)) tx_go();
        } else if (link_state == LS_TX) {
            if (GPIOB->IDR & PB_SCTXD) tx_stop(DMA_CNDTR(2) == 0);
        }
    }
}

void link_poll(void)
{
    irq_off();
    if (link_state == LS_TX) {
        if (DMA_CNDTR(2) == 0) tx_stop(1);
        else if (ms - tx_t0 > TX_MS) tx_stop(0);
    } else if (link_state == LS_TXREQ && ms - tx_t0 > TXREQ_MS) tx_stop(0);
    irq_on();
}

int link_send(unsigned n)
{
    int r = -1;
    irq_off();
    if (link_state == LS_IDLE && (GPIOC->IDR & PC_SCTRG) && (GPIOB->IDR & PB_SCTXD) && n && n <= sizeof link_txbuf) {
        tx_len = (uint8_t)n;
        tx_result = 0;
        tx_t0 = ms;
        link_state = LS_TXREQ;
        EXTI_PR = PB_SCTXD;
        EXTI_IMR |= PB_SCTXD;
        GPIOB->BSRR = PB_SCRXD << 16;                           /* "report ready" */
        r = 0;
    }
    irq_on();
    return r;
}

int link_tx_result(void)
{
    int r = tx_result;
    if (r) tx_result = 0;
    return r;
}

unsigned link_frame(uint8_t kind, uint8_t head, const uint8_t *data, unsigned n)
{
    unsigned k = 0;
    link_txbuf[k++] = kind;
    for (unsigned i = 0; i <= n; i++) {
        uint8_t b = i ? data[i - 1] : head;
        if (b >= 0xFB) { link_txbuf[k++] = 0xFF; b &= 0x0F; }
        link_txbuf[k++] = b;
    }
    link_txbuf[k++] = 0xFE;
    return k;
}

void link_init(void)
{
    RCC_APB2ENR |= (1u << 12) | 1u;                             /* SPI1, SYSCFG */
    RCC_AHBENR |= 1u;                                           /* DMA1 */
    DMA_CCR(2) = 0; DMA_CCR(3) = 0;
    DMA_CSELR = (DMA_CSELR & ~0xFF0u) | 0x110u;                 /* ch2 = SPI1_RX, ch3 = SPI1_TX */
    DMA_CPAR(2) = (uint32_t)&SPI_DR;
    DMA_CPAR(3) = (uint32_t)&SPI_DR;
    SPI_CR1 = SPI_CFG; SPI_CR2 = 0;
    SYSCFG_EXTICR(1) = (SYSCFG_EXTICR(1) & ~0xF0u) | 0x10u;     /* line 5  = PB5 */
    SYSCFG_EXTICR(3) = (SYSCFG_EXTICR(3) & ~0xF0u) | 0x20u;     /* line 13 = PC13 */
    EXTI_RTSR |= PC_SCTRG | PB_SCTXD;
    EXTI_FTSR |= PC_SCTRG | PB_SCTXD;
    EXTI_PR = 0xFFFF;
    EXTI_IMR = (EXTI_IMR & ~0xFFFFu) | PC_SCTRG;
    link_state = LS_IDLE;
    NVIC_ISER = 1u << 7;                                        /* EXTI4_15 */
    if (!(GPIOC->IDR & PC_SCTRG)) { irq_off(); rx_begin(); irq_on(); }   /* the main is already calling */
}

/* link watchdog: the link back to its idle state (as after link_init): receive / offer ended, SPI1 reset,
 * PB5 input, SCACK high; a transaction the main CPU has begun (SCTRG low) is started again */
void link_recover(void)
{
    irq_off();
    if (link_state == LS_TXREQ || link_state == LS_TX) tx_stop(0);
    DMA_CCR(2) = 0;
    spi_reset();
    GPIOB->MODER &= ~(3u << 10);
    EXTI_PR = PC_SCTRG | PB_SCTXD;
    link_state = LS_IDLE;
    GPIOB->BSRR = PB_SCACK;
    if (!(GPIOC->IDR & PC_SCTRG)) rx_begin();
    link_recoveries++;
    irq_on();
}

/* No parsable frame for LW_MS while the main CPU keeps starting transactions (at least LW_FALLS SCTRG edges):
 * the slave is assumed out of step - link reset. LW_MAX resets in a row without a good frame in between: the
 * application gives the CPU to the boot block's updater (the main CPU can always install an image there).
 * A quiet link is never judged (standby, or a main CPU that sends nothing). */
#define LW_MS    2000u
#define LW_FALLS 3u
#define LW_MAX   3u
int link_watch(void)
{
    static uint32_t t0;
    static uint16_t frames, falls;
    static uint8_t bad;
    uint16_t f = link_rx_frames, s = link_sctrg_falls;
    if (f != frames) { frames = f; falls = s; t0 = ms; bad = 0; return 0; }
    if (s == falls) { t0 = ms; return 0; }
    if (ms - t0 < LW_MS || (uint16_t)(s - falls) < LW_FALLS) return 0;
    link_recover();
    falls = link_sctrg_falls; frames = link_rx_frames; t0 = ms;
    return ++bad >= LW_MAX ? 2 : 1;
}

/* everything off, pins as the boot block's updater expects them */
void link_quiesce(void)
{
    NVIC_ICER = 0xFFFFFFFFu;
    EXTI_IMR &= ~0xFFFFu;
    EXTI_PR = 0xFFFF;
    DMA_CCR(2) = 0; DMA_CCR(3) = 0;
    spi_reset();                                                /* the updater only sets SPE: start it on a byte boundary */
    SPI_CR1 = 0;
    GPIOB->BSRR = PB_SCRXD | PB_SCACK;
    GPIOB->MODER = (GPIOB->MODER & ~((3u << 8) | (3u << 10) | (3u << 14) | (3u << 6))) | (1u << 8) | (1u << 14) | (2u << 6);
    GPIOB->AFRL &= ~0x00FFF000u;
}
