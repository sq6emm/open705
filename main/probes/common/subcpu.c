/* open705 probes - sub-CPU link on SCIF3 (see subcpu.h for sources and the frame allow-list) */
#include "subcpu.h"

#define SCIF3      0xE8008800u
#define SCSMR      (SCIF3 + 0x00)
#define SCBRR      (SCIF3 + 0x04)
#define SCSCR      (SCIF3 + 0x08)
#define SCFTDR     (SCIF3 + 0x0C)
#define SCFSR      (SCIF3 + 0x10)
#define SCFRDR     (SCIF3 + 0x14)
#define SCFCR      (SCIF3 + 0x18)
#define SCSPTR     (SCIF3 + 0x20)
#define SCLSR      (SCIF3 + 0x24)
#define STBCR4     0xFCFE0424u      /* bit 4 = SCIF3 module stop */

#define B_SCK  0x0004u              /* P5_2 */
#define B_TXD  0x0008u              /* P5_3 */
#define B_RXD  0x0010u              /* P5_4 */
#define B_TRG  0x0800u              /* P7_11 */
#define B_ACK  0x0200u              /* P7_9 */

static uint8_t is_open, link_dead;
int sub_last_offset;

const char *const sub_key_names[16] = {
    "PBT-push", "MULTI-push", "RIT/dTX", "MENU", "AF/RF-SQL-push", "CALL/DR", "VOX/BK-IN", "FUNCTION",
    "M.SCOPE", "QUICK", "EXIT", "SPEECH/LOCK", "AUTOTUNE/RX>CS", "SCAN", "MPAD", "XFC" };

const char *sub_err(int e)
{
    switch (e) {
    case SUB_OK: return "ok";
    case SUB_E_ACK_HIGH: return "SCACK (P7_9) not high: sub-CPU not ready";
    case SUB_E_ACK_LOW: return "SCACK did not go low after SCTRG: no answer to the request";
    case SUB_E_TX: return "SCIF3 transmit flag timeout";
    case SUB_E_DENIED: return "frame is not on the probe allow-list (not sent)";
    case SUB_E_NOREQ: return "sub-CPU did not request a transfer (SCRXD stayed high)";
    case SUB_E_NOFRAME: return "clocked bytes in, but no FC..FE frame";
    case SUB_E_OVERRUN: return "SCIF3 receive overrun";
    case SUB_E_CLOSED: return "link not open, or closed after a broken transmit";
    }
    return "?";
}

static void rmw16(uint32_t a, uint16_t clr, uint16_t set) { REG16(a) = (uint16_t)((REG16(a) & (uint16_t)~clr) | set); }
int sub_ack(void) { return (REG16(GPIO_PPR(7)) & B_ACK) != 0; }
int sub_rxd(void) { return (REG16(GPIO_PPR(5)) & B_RXD) != 0; }

/* SCTXD: 1 = SCIF3 TXD3 (alternative 5), 0 = GPIO output (stock FUN_2006b220, same write order) */
static void txd_mux(int scif)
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

int sub_open(void)
{
    /* SCTXD idle high as a GPIO output (stock port set-up FUN_2011c458: P5.3 = 1, PM5.3 = 0);
     * input buffers for the PPR reads of SCRXD and SCACK (stock PIBC5 = 0x0772, PIBC7 |= 0x0200) */
    REG32(GPIO_PSR(5)) = 0x00080008u;
    rmw16(GPIO_PM(5), B_TXD, 0);
    rmw16(GPIO_PIBC(5), 0, B_RXD);
    /* handshake pins exactly as stock FUN_20121d5c: SCTRG output high, SCACK input */
    REG32(GPIO_PSR(7)) = 0x0A000800u;                           /* same result as stock's P7 read-modify-write, without touching other bits */
    rmw16(GPIO_PIBC(7), 0x0A00, B_ACK);
    rmw16(GPIO_PBDC(7), 0x0A00, 0);
    rmw16(GPIO_PM(7), 0x0A00, B_ACK);
    rmw16(GPIO_PMC(7), 0x0A00, 0);
    rmw16(GPIO_PIPC(7), 0x0A00, 0);
    pr_delay_us(10000);                                         /* stock: FUN_20005b6c(10000) */
    /* SCIF3, stock FUN_20120ec4 (without its DMA / interrupt part: the probe polls) */
    REG8(STBCR4) = REG8(STBCR4) & (uint8_t)~0x10u; (void)REG8(STBCR4);
    REG16(SCSPTR) = REG16(SCSPTR) | 3u;
    REG16(SCSCR) = 0;
    REG16(SCFCR) = 0x0006;                                      /* FIFO resets */
    (void)REG16(SCFSR); REG16(SCFSR) = 0;
    REG16(SCSMR) = 0x0080;                                      /* clock-synchronous, P1/1 */
    REG8(SCBRR) = 7;                                            /* 64 MHz / 32 = 2 Mbit/s */
    REG16(SCFCR) = 0x0030;
    rmw16(GPIO_PBDC(5), B_SCK | B_RXD, 0); rmw16(GPIO_PFC(5), B_SCK | B_RXD, 0); rmw16(GPIO_PFCE(5), B_SCK | B_RXD, 0);
    rmw16(GPIO_PFCAE(5), 0, B_SCK | B_RXD); rmw16(GPIO_PIPC(5), 0, B_SCK | B_RXD); rmw16(GPIO_PMC(5), 0, B_SCK | B_RXD);
    is_open = 1; link_dead = 0;
    return 0;
}

void sub_close(void)
{
    if (!is_open) return;
    REG16(SCSCR) = 0;
    REG32(GPIO_PSR(5)) = 0x00080008u;
    txd_mux(0);
    REG32(GPIO_PSR(7)) = 0x08000800u;
    rmw16(GPIO_PMC(5), B_SCK | B_RXD, 0); rmw16(GPIO_PIPC(5), B_SCK | B_RXD, 0); rmw16(GPIO_PFCAE(5), B_SCK | B_RXD, 0);
    rmw16(GPIO_PM(5), 0, B_TXD | B_SCK | B_RXD);                /* inputs: R933..R935 hold the lines high */
    rmw16(GPIO_PM(7), 0, B_TRG);                                /* SCTRG input: R937 holds it high */
    rmw16(GPIO_PIBC(5), B_RXD, 0);
    rmw16(GPIO_PIBC(7), B_ACK, 0);                              /* (the output latches stay high: both pins are inputs now) */
    REG8(STBCR4) = REG8(STBCR4) | 0x10u; (void)REG8(STBCR4);
    is_open = 0;
}

/* key-ladder thresholds, command bytes 0x0E..0x15 (sub-CPU firmware 0x08004714: v = ADC >> 2;
 * v >= t[0] no key; t[2]..t[1] code 4; t[4]..t[3] code 3; t[6]..t[5] code 2; 0..t[7] code 1) */
const uint8_t sub_stock_thresholds[8] = { 0xE6, 0xCC, 0xB9, 0x8D, 0x74, 0x48, 0x35, 0x19 };

static int frame_allowed(const uint8_t *f, int n)
{
    if (n == 4 && f[0] == 0xFB && f[3] == 0xFE && f[1] == f[2] && (f[1] == 0xA4 || f[1] == 0xA3)) return 1;
    if (n == 5 && f[0] == 0xFC && f[1] == 0x00 && f[2] == 0x00 && f[3] <= 100 && f[4] == 0xFE) return 1;
    if (n == 4 && f[0] == 0xFC && f[3] == 0xFE &&
        ((f[1] == 0x0B && f[2] == 0x0C) || (f[1] == 0x0C && f[2] == 0x3F) || (f[1] == 0x0D && f[2] == 0x02))) return 1;
    if (n == 11 && f[0] == 0xFC && f[1] == 0x0E && f[10] == 0xFE) {
        for (int i = 0; i < 8; i++) if (f[2 + i] != sub_stock_thresholds[i]) return 0;
        return 1;
    }
    return 0;
}

static int wait_flag(uint32_t reg, uint16_t mask, uint32_t us)
{
    uint32_t t0 = pr_cycles();
    while ((REG16(reg) & mask) != mask) if (pr_cycles() - t0 > us * 384u) return -1;
    return 0;
}

int sub_tx(const uint8_t *f, int n)
{
    int r = SUB_OK, i, started = 0;
    if (!is_open || link_dead) return SUB_E_CLOSED;           /* after a transmit that broke off mid-frame: nothing more in this run */
    if (!frame_allowed(f, n)) return SUB_E_DENIED;
    pr_wdt_feed();
    for (i = 0; i < 20; i++) { pr_delay_us(10); if (sub_ack()) break; }             /* stock: 20 x 10 us */
    if (i == 20) return SUB_E_ACK_HIGH;                                               /* nothing driven yet */
    pr_delay_us(100);            /* the sub-CPU re-arms its SCTRG edge detector a few us after SCACK high (0x080040DC) */
    REG32(GPIO_PSR(7)) = 0x08000000u;                                                 /* SCTRG low */
    for (i = 0; i < 1600; i++) { pr_delay_us(10); if (!sub_ack()) break; }           /* stock: 200 us polled, 16 ms with DMA */
    if (i == 1600) r = SUB_E_ACK_LOW;
    else {
        txd_mux(1);
        REG16(SCSCR) = 0x0020;                                                        /* TE */
        for (i = 0; i < n && r == SUB_OK; i++) {
            if (wait_flag(SCFSR, 0x0020, 2000)) { r = SUB_E_TX; break; }              /* TDFE */
            REG8(SCFTDR) = f[i];
            started = 1;
            REG16(SCFSR) = 0;
            if (wait_flag(SCFSR, 0x0060, 2000)) r = SUB_E_TX;                         /* TEND + TDFE */
        }
    }
    REG16(SCSCR) = 0;
    REG32(GPIO_PSR(5)) = 0x00080008u;
    txd_mux(0);
    REG32(GPIO_PSR(7)) = 0x08000800u;                                                 /* SCTRG high */
    pr_wdt_feed();
    if (r == SUB_E_TX && started) link_dead = 1;     /* a partial frame is in the sub-CPU now: see subcpu.h */
    return r;
}

int sub_rx(uint8_t report[SUB_REPLY], uint32_t wait_us, uint8_t *raw, int *raw_n, int raw_max)
{
    uint32_t t0 = pr_cycles();
    uint8_t fr[0x40];                               /* offset + up to 0x36 data bytes */
    int n = -1, stray = 0, total = 0, r = SUB_E_NOFRAME, esc = 0, nraw = 0;
    if (raw_n) *raw_n = 0;
    if (!is_open) return SUB_E_CLOSED;
    while (sub_rxd()) {                                                               /* request = SCRXD low */
        if (pr_cycles() - t0 > wait_us * 384u) return 0;
        if (wait_us > 5000) pr_wdt_feed();
    }
    pr_wdt_feed();
    txd_mux(0);
    REG32(GPIO_PSR(5)) = 0x00080000u;                                                 /* SCTXD low: "go" */
    pr_delay_us(50);
    REG16(SCSCR) = 0x0010;                                                            /* RE: clock runs */
    while (total < 0x78 && stray < 10) {            /* 0x36 data bytes, each possibly escaped */
        uint8_t b;
        if (wait_flag(SCFSR, 0x0002, 1000)) break;                                    /* RDF */
        b = REG8(SCFRDR);
        REG16(SCFSR) = REG16(SCFSR) & (uint16_t)~0x0002u;
        total++;
        if (raw && nraw < raw_max) raw[nraw++] = b;
        if (n < 0) { if (b == 0xFC) n = 0; else stray++; continue; }
        if (b == 0xFE) { r = SUB_OK; break; }
        if (esc) { b = (uint8_t)(0xF0u | (b & 0x0Fu)); esc = 0; }
        else if (b == 0xFF) { esc = 1; continue; }
        if (n < (int)sizeof fr) fr[n++] = b;
    }
    REG16(SCSCR) = 0;
    if (REG16(SCLSR) & 1u) { REG16(SCLSR) = REG16(SCLSR) & (uint16_t)~1u; r = SUB_E_OVERRUN; }
    if (REG16(SCFSR) & 0x0090u) REG16(SCFSR) = REG16(SCFSR) & (uint16_t)~0x0090u;
    REG16(SCFCR) = 0x0036; REG16(SCFCR) = 0x0030;                                     /* drop what was clocked after FE */
    for (int i = 0; i < 20 && !sub_rxd(); i++) pr_delay_us(10);
    REG32(GPIO_PSR(5)) = 0x00080008u;                                                 /* SCTXD high */
    if (raw_n) *raw_n = nraw;
    pr_wdt_feed();
    if (r != SUB_OK) return r;
    if (n < 1 || fr[0] >= SUB_REPLY || fr[0] + (n - 1) > SUB_REPLY) return SUB_E_NOFRAME;
    sub_last_offset = fr[0];
    for (int i = 1; i < n; i++) report[fr[0] + i - 1] = fr[i];
    return n - 1;
}

int sub_backlight(int level)
{
    uint8_t f[5] = { 0xFC, 0x00, 0x00, 0, 0xFE };
    f[3] = (uint8_t)(level < 0 ? 0 : level > 100 ? 100 : level);
    return sub_tx(f, 5);
}
static int mode(uint8_t code)
{
    uint8_t f[4] = { 0xFB, code, code, 0xFE };
    int r = sub_tx(f, 4);
    for (int i = 0; i < 10; i++) pr_delay_us(1000);    /* the sub-CPU re-initialises with its SCTRG interrupt off (0x08002350) */
    return r;
}
int sub_wake(void)    { return mode(0xA4); }
int sub_standby(void) { return mode(0xA3); }
int sub_request_keys(void)   { static const uint8_t f[4] = { 0xFC, 0x0B, 0x0C, 0xFE }; return sub_tx(f, 4); }
int sub_request_analog(void) { static const uint8_t f[4] = { 0xFC, 0x0C, 0x3F, 0xFE }; return sub_tx(f, 4); }
int sub_request_ident(void)  { static const uint8_t f[4] = { 0xFC, 0x0D, 0x02, 0xFE }; return sub_tx(f, 4); }
int sub_link_dead(void) { return link_dead; }

int sub_read_ident(uint8_t report[SUB_REPLY], char id[13], uint32_t ms)
{
    uint32_t t0;
    int r, n;
    id[0] = 0;
    /* reports already on offer (keys + status after a wake) are read first: one request = one report in flight,
     * as in the stock sequence (it reads after every request, FUN_201211b4) */
    for (int i = 0; i < 4; i++) if (sub_rx(report, 3000, 0, 0, 0) == 0) break;
    if ((r = sub_request_ident()) != SUB_OK) return r;
    t0 = pr_ms();
    while (pr_ms() - t0 < ms) {                         /* bounded by ms; other reports (keys after a wake) may come first */
        n = sub_rx(report, 2000, 0, 0, 0);
        if (n > 0 && sub_last_offset <= SUB_R_IDENT && sub_last_offset + n >= SUB_R_IDENT + 12) {
            for (int i = 0; i < 12; i++) { uint8_t c = report[SUB_R_IDENT + i]; id[i] = (c >= 0x20 && c < 0x7F) ? (char)c : '?'; }
            id[12] = 0;
            return 1;
        }
        if (pr_poll() != PR_RUN) return 0;
    }
    return 0;
}

int sub_shutdown(void)
{
    int r, r2;
    if (link_dead) {
        pr_sdlog("sub-CPU: a frame broke off mid-way - NO exit frames sent; the sub-CPU stays in mode 2.");
        pr_sdlog("MANDATORY: remove battery + DC + USB, wait for the dark LED + 10 s, before anything else.");
        return SUB_E_CLOSED;
    }
    r = sub_backlight(0);
    pr_printf("backlight off: %s", sub_err(r));
    r2 = sub_standby();
    pr_printf("sub-CPU back to standby (FB A3 A3 FE): %s", sub_err(r2));
    if (link_dead) return sub_shutdown();               /* broke in one of these two: say so */
    return r ? r : r2;
}
int sub_key_thresholds(void)
{
    uint8_t f[11] = { 0xFC, 0x0E };
    for (int i = 0; i < 8; i++) f[2 + i] = sub_stock_thresholds[i];
    f[10] = 0xFE;
    return sub_tx(f, 11);
}
unsigned sub_val(const uint8_t *report, int off) { return ((unsigned)(report[off] & 7u) << 7) | (report[off + 1] & 0x7Fu); }
