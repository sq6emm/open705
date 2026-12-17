/* open705 - subprog HAL for the RZ/A1H main CPU: SCIF3 (clock-synchronous master) + link pins,
 * register for register as the stock firmware's updater transport:
 *   tx       FUN_2006b350 (wait SCACK high 20 x 10 us; SCTRG low; wait SCACK low; TXD3 function,
 *            TE; per byte wait TDFE, FTDR, wait TEND; SCR 0; SCTXD GPIO high; SCTRG high)
 *   rx_byte  FUN_2006b4e8 (wait SCRXD low 20 x 10 us; SCTXD GPIO low; 50 us; RE; wait RDF; SCR 0;
 *            read; clear flags; wait SCRXD high; SCTXD high)
 *   reset    FUN_2006c2bc (P10_7 = 0 as output for 10 ms, back to input, 10 ms)
 *   pin mux  FUN_2006b220, link set-up FUN_20120ec4 / FUN_20121d5c (as open705 main/probes/common/subcpu.c)
 * Differences from stock, all on the safe side: SCACK low is awaited up to 20 ms instead of
 * 200 us (a late answer after giving up would be taken as a byte by the boot block), flag waits
 * are bounded, and the receive FIFO is reset after each byte. */
#include "subprog.h"

#define REG8(a)  (*(volatile uint8_t  *)(a))
#define REG16(a) (*(volatile uint16_t *)(a))
#define REG32(a) (*(volatile uint32_t *)(a))
#define GPIO_PSR(n)   (0xFCFE3100u + 4u * (n))
#define GPIO_PPR(n)   (0xFCFE3200u + 4u * (n))
#define GPIO_PM(n)    (0xFCFE3300u + 4u * (n))
#define GPIO_PMC(n)   (0xFCFE3400u + 4u * (n))
#define GPIO_PFC(n)   (0xFCFE3500u + 4u * (n))
#define GPIO_PFCE(n)  (0xFCFE3600u + 4u * (n))
#define GPIO_PMSR(n)  (0xFCFE3800u + 4u * (n))
#define GPIO_PMCSR(n) (0xFCFE3900u + 4u * (n))
#define GPIO_PFCAE(n) (0xFCFE3A00u + 4u * (n))
#define GPIO_PIBC(n)  (0xFCFE7000u + 4u * (n))
#define GPIO_PBDC(n)  (0xFCFE7100u + 4u * (n))
#define GPIO_PIPC(n)  (0xFCFE7200u + 4u * (n))
#define SCIF3   0xE8008800u
#define SCSMR   (SCIF3 + 0x00)
#define SCBRR   (SCIF3 + 0x04)
#define SCSCR   (SCIF3 + 0x08)
#define SCFTDR  (SCIF3 + 0x0C)
#define SCFSR   (SCIF3 + 0x10)
#define SCFRDR  (SCIF3 + 0x14)
#define SCFCR   (SCIF3 + 0x18)
#define SCSPTR  (SCIF3 + 0x20)
#define SCLSR   (SCIF3 + 0x24)
#define STBCR4  0xFCFE0424u
#define B_SCK 0x0004u       /* P5_2 */
#define B_TXD 0x0008u       /* P5_3 */
#define B_RXD 0x0010u       /* P5_4 */
#define B_TRG 0x0800u       /* P7_11 */
#define B_ACK 0x0200u       /* P7_9 */
#define B_RES 0x0080u       /* P10_7 */

static void rmw16(uint32_t a, uint16_t clr, uint16_t set) { REG16(a) = (uint16_t)((REG16(a) & (uint16_t)~clr) | set); }
static int ack(void) { return (REG16(GPIO_PPR(7)) & B_ACK) != 0; }
static int rxd(void) { return (REG16(GPIO_PPR(5)) & B_RXD) != 0; }

static void txd_mux(int scif)                           /* stock FUN_2006b220 */
{
    if (scif) {
        rmw16(GPIO_PBDC(5), B_TXD, 0); rmw16(GPIO_PFC(5), B_TXD, 0); rmw16(GPIO_PFCE(5), B_TXD, 0);
        rmw16(GPIO_PFCAE(5), 0, B_TXD); rmw16(GPIO_PIPC(5), 0, B_TXD); rmw16(GPIO_PMC(5), 0, B_TXD);
    } else {
        rmw16(GPIO_PM(5), B_TXD, 0); rmw16(GPIO_PMC(5), B_TXD, 0); rmw16(GPIO_PBDC(5), B_TXD, 0);
        rmw16(GPIO_PFC(5), B_TXD, 0); rmw16(GPIO_PFCE(5), B_TXD, 0); rmw16(GPIO_PFCAE(5), B_TXD, 0);
        rmw16(GPIO_PIPC(5), B_TXD, 0);
    }
}

static int wait_flag(uint32_t reg, uint16_t mask, uint32_t us)
{
    while ((REG16(reg) & mask) != mask) {
        if (us-- == 0) return -1;
        subprog_plat_delay_us(1);
    }
    return 0;
}

void subprog_rza1_open(void)
{
    REG32(GPIO_PSR(5)) = 0x00080008u;                   /* SCTXD idle high, GPIO output */
    rmw16(GPIO_PM(5), B_TXD, 0);
    rmw16(GPIO_PIBC(5), 0, B_RXD);
    REG32(GPIO_PSR(7)) = 0x0A000800u;                   /* SCTRG high */
    rmw16(GPIO_PIBC(7), 0x0A00, B_ACK);
    rmw16(GPIO_PBDC(7), 0x0A00, 0);
    rmw16(GPIO_PM(7), 0x0A00, B_ACK);                   /* SCTRG output, SCACK input */
    rmw16(GPIO_PMC(7), 0x0A00, 0);
    rmw16(GPIO_PIPC(7), 0x0A00, 0);
    subprog_plat_delay_us(10000);
    REG8(STBCR4) = REG8(STBCR4) & (uint8_t)~0x10u; (void)REG8(STBCR4);
    REG16(SCSPTR) = REG16(SCSPTR) | 3u;
    REG16(SCSCR) = 0;
    REG16(SCFCR) = 0x0006;
    (void)REG16(SCFSR); REG16(SCFSR) = 0;
    REG16(SCSMR) = 0x0080;                              /* clock synchronous */
    REG8(SCBRR) = 7;                                    /* 2 Mbit/s */
    REG16(SCFCR) = 0x0030;
    rmw16(GPIO_PBDC(5), B_SCK | B_RXD, 0); rmw16(GPIO_PFC(5), B_SCK | B_RXD, 0); rmw16(GPIO_PFCE(5), B_SCK | B_RXD, 0);
    rmw16(GPIO_PFCAE(5), 0, B_SCK | B_RXD); rmw16(GPIO_PIPC(5), 0, B_SCK | B_RXD); rmw16(GPIO_PMC(5), 0, B_SCK | B_RXD);
}

static int rza1_tx(const uint8_t *p, unsigned n)
{
    int r = 0, i;
    for (i = 0; i < 20; i++) { subprog_plat_delay_us(10); if (ack()) break; }
    if (i == 20) return -1;                             /* nothing driven */
    subprog_plat_delay_us(100);                         /* the stock application re-arms its SCTRG edge
                                                           detector a few us after SCACK high (0x080040DC) */
    REG32(GPIO_PSR(7)) = 0x08000000u;                   /* SCTRG low */
    for (i = 0; i < 2000; i++) { subprog_plat_delay_us(10); if (!ack()) break; }
    if (i == 2000) r = -2;
    else {
        txd_mux(1);
        REG16(SCSCR) = 0x0020;                          /* TE */
        for (unsigned k = 0; k < n && r == 0; k++) {
            if (wait_flag(SCFSR, 0x0020, 2000)) { r = -3; break; }      /* TDFE */
            REG8(SCFTDR) = p[k];
            REG16(SCFSR) = 0;
            if (wait_flag(SCFSR, 0x0060, 2000)) r = -3;                 /* TEND + TDFE */
        }
    }
    REG16(SCSCR) = 0;
    REG32(GPIO_PSR(5)) = 0x00080008u;                   /* SCTXD high */
    txd_mux(0);
    REG32(GPIO_PSR(7)) = 0x08000800u;                   /* SCTRG high */
    return r;
}

static int rza1_rx_byte(uint8_t *b)
{
    int r = 0, i;
    for (i = 0; i < 20; i++) { subprog_plat_delay_us(10); if (!rxd()) break; }
    if (i == 20) return -1;                             /* no request */
    txd_mux(0);
    REG32(GPIO_PSR(5)) = 0x00080000u;                   /* SCTXD low: "go" */
    subprog_plat_delay_us(50);
    REG16(SCSCR) = 0x0010;                              /* RE: the clock runs */
    if (wait_flag(SCFSR, 0x0002, 2000)) r = -3;         /* RDF */
    REG16(SCSCR) = 0;
    if (r == 0) *b = REG8(SCFRDR);
    REG16(SCFSR) = REG16(SCFSR) & (uint16_t)~0x0002u;
    if (REG16(SCFSR) & 0x0090u) REG16(SCFSR) = REG16(SCFSR) & (uint16_t)~0x0090u;
    if (REG16(SCLSR) & 1u) REG16(SCLSR) = REG16(SCLSR) & (uint16_t)~1u;
    REG16(SCFCR) = 0x0036; REG16(SCFCR) = 0x0030;       /* drop anything clocked after the byte */
    for (i = 0; i < 20 && !rxd(); i++) subprog_plat_delay_us(10);
    REG32(GPIO_PSR(5)) = 0x00080008u;                   /* SCTXD high */
    return r;
}

static void rza1_reset(void)
{
    REG32(GPIO_PMCSR(10)) = 0x00800000u;                /* port mode */
    REG32(GPIO_PSR(10)) = 0x00800000u;                  /* P10_7 = 0 */
    REG32(GPIO_PMSR(10)) = 0x00800000u;                 /* output: SCRES low */
    subprog_plat_delay_us(10000);
    REG32(GPIO_PMSR(10)) = 0x00800080u;                 /* input: R911 pulls NRST up */
    subprog_plat_delay_us(10000);
}

const struct subprog_hal *subprog_rza1_hal(void)
{
    static const struct subprog_hal hal = { rza1_tx, rza1_rx_byte, rza1_reset,
                                            subprog_plat_delay_us, subprog_plat_ms, subprog_plat_log };
    return &hal;
}
