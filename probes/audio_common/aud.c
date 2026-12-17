/* open705 probes - SSIF / DMAC bring-up for the audio link (see aud.h). No interrupts: everything is polled. */
#include "aud.h"

#define STBCR8   REG8(0xFCFE0434u)      /* bit 1: SCUX */
#define STBCR11  REG8(0xFCFE0440u)      /* bit 5 SSIF0, bit 2 SSIF3, bit 0 SSIF5 */
#define SWRSR_CIM  REG32(0xE8209700u)
#define SSIPMD_CIM REG32(0xE820975Cu)

#define P2_RX0   0x0700u                /* P2_8 BCLK, P2_9 FRM, P2_10 DCX_REC */
#define P2_TX0   0x0800u                /* P2_11 DCR_PLAY */
#define P2_RX3   0x0040u                /* P2_6 DCX_LAN */
#define P7_RX5   0x0400u                /* P7_10 DCX_FMT */

static void rmw16(uint32_t a, uint16_t clr, uint16_t set) { REG16(a) = (uint16_t)((REG16(a) & ~clr) | set); }
static void rmw8(uint32_t a, uint8_t clr, uint8_t set) { REG8(a) = (uint8_t)((REG8(a) & ~clr) | set); }

int aud_rails_on(void)
{
    return (REG16(GPIO_PM(7)) & 0x8000u) == 0 && (REG16(GPIO_P(7)) & 0x8000u) != 0;
}

int aud_clock_check(struct aud_clk *c, uint32_t ms)
{
    uint16_t pibc = REG16(GPIO_PIBC(2)), last, v;
    uint32_t t0, win = ms * 384000u, n = 0;
    pr_memset(c, 0, sizeof *c);
    c->ppr2_and = 0xFFFF;
    /* pins still in port mode (PMC = 0): the input buffer makes PPR follow the pin. In alternative
     * mode (PMC = 1, PIPC = 1) PPR follows the pin anyway (the stock driver reads P2_9 that way). */
    rmw16(GPIO_PIBC(2), 0, (uint16_t)(P2_RX0 & ~REG16(GPIO_PMC(2))));
    last = REG16(GPIO_PPR(2));
    t0 = pr_cycles();
    while (pr_cycles() - t0 < win) {
        for (int i = 0; i < 64; i++) {
            v = REG16(GPIO_PPR(2));
            if ((v ^ last) & 0x0200u) c->frm_edges++;
            if ((v ^ last) & 0x0100u) c->bclk_edges++;
            if ((v ^ last) & 0x0400u) c->data_edges++;
            c->ppr2_and &= v; c->ppr2_or |= v;
            last = v;
        }
        if ((++n & 15u) == 0) pr_wdt_feed();
    }
    c->window_us = (pr_cycles() - t0) / 384u;
    REG16(GPIO_PIBC(2)) = pibc;
    c->frm_hz = c->window_us ? (uint32_t)(((uint64_t)c->frm_edges * 500000u) / c->window_us) : 0;
    return c->frm_hz >= AUD_FS - AUD_FS / 50 && c->frm_hz <= AUD_FS + AUD_FS / 50;
}

/* stock FUN_200fedc4, restricted to the pins of the requested streams (stock does all at once) */
static void pins(int src, int tx)
{
    uint16_t m2 = P2_RX0 | (src == AUD_SRC_LAN ? P2_RX3 : 0);
    rmw16(GPIO_PBDC(2), (uint16_t)(m2 | (tx ? P2_TX0 : 0)), 0);
    rmw16(GPIO_PFC(2), 0, (uint16_t)(m2 | (tx ? P2_TX0 : 0)));            /* PFC=1 PFCE=1 PFCAE=0: 4th alternative */
    rmw16(GPIO_PFCE(2), 0, (uint16_t)(m2 | (tx ? P2_TX0 : 0)));
    rmw16(GPIO_PFCAE(2), (uint16_t)(m2 | (tx ? P2_TX0 : 0)), 0);
    rmw16(GPIO_PIPC(2), 0, m2);                                            /* direction by the peripheral (not P2_11: stock) */
    rmw16(GPIO_PMC(2), 0, (uint16_t)(m2 | (tx ? P2_TX0 : 0)));
    if (tx) rmw16(GPIO_PM(2), P2_TX0, 0);                                  /* P2_11 output (stock port set-up FUN_2011c458: PM2 = 0x87E8) */
    if (src == AUD_SRC_FMT) {
        rmw16(GPIO_PBDC(7), P7_RX5, 0);
        rmw16(GPIO_PFC(7), 0, P7_RX5);                                     /* PFC=1 PFCE=0 PFCAE=0: 2nd alternative */
        rmw16(GPIO_PFCE(7), P7_RX5, 0);
        rmw16(GPIO_PFCAE(7), P7_RX5, 0);
        rmw16(GPIO_PIPC(7), 0, P7_RX5);
        rmw16(GPIO_PMC(7), 0, P7_RX5);
    }
}

static void pins_release(int src, int tx)
{
    uint16_t m2 = (uint16_t)(P2_RX0 | (src == AUD_SRC_LAN ? P2_RX3 : 0) | (tx ? P2_TX0 : 0));
    if (tx) rmw16(GPIO_PM(2), 0, P2_TX0);                                  /* input first, then back to port mode */
    rmw16(GPIO_PMC(2), m2, 0);
    rmw16(GPIO_PIPC(2), m2, 0);
    if (src == AUD_SRC_FMT) { rmw16(GPIO_PMC(7), P7_RX5, 0); rmw16(GPIO_PIPC(7), P7_RX5, 0); }
}

static int wait_frm(int level, uint32_t us)
{
    uint32_t t0 = pr_cycles();
    while (((REG16(GPIO_PPR(2)) >> 9) & 1u) != (unsigned)level)
        if (pr_cycles() - t0 > us * 384u) return -1;
    return 0;
}

#define NO_CH 0xFFu
static uint8_t armed_tx = NO_CH, armed_rx = NO_CH;      /* DMA channels set up and waiting for SETEN in aud_ssif_start() */

int aud_rx_channel(int src) { return src == AUD_SRC_LAN ? AUD_CH_RX3 : src == AUD_SRC_FMT ? AUD_CH_RX5 : AUD_CH_RX0; }

int aud_ssif_start(int src, int tx)
{
    uint8_t stb = (uint8_t)(0x20u | (src == AUD_SRC_LAN ? 0x04u : 0) | (src == AUD_SRC_FMT ? 0x01u : 0));
    rmw8(0xFCFE0440u, stb, 0); (void)STBCR11;                              /* module clocks on (stock clears 0x25) */
    pins(src, tx);
    rmw8(0xFCFE0434u, 0x02, 0); (void)STBCR8;                              /* SCUX clock: it owns the SSIF pin-sharing register */
    SWRSR_CIM = 0; SWRSR_CIM = 1;                                          /* stock: SCUX software reset pulse */
    SSIPMD_CIM = 0x4101u;                                                  /* stock: SSIF3 and SSIF5 take BCLK/FRM from the SSIF0 pins */
    for (int i = 0; i < 3; i++) {                                          /* stock FUN_200feda8 */
        static const uint8_t ch[3] = { 0, 3, 5 };
        if (ch[i] != 0 && ch[i] != src) continue;
        SSICR(ch[i]) = 0x002B0030u;                                        /* slave, 24 bit data in 32 bit slots */
        SSIFCR(ch[i]) = 0xC3u;                                             /* both FIFOs held in reset */
        SSISR(ch[i]) = 0;
    }
    /* stock FUN_200fef1c: FIFO resets released, receiver (and transmitter) enabled */
    if (tx) { SSIFCR(0) = 0xCCu; SSICR(0) = 0x3C2B0033u; REG32(SSIFTDR(0)) = 0; }
    else    { SSIFCR(0) = 0xC4u; SSICR(0) = 0x0C2B0031u; }                 /* differs from stock: SSIF0 receive-only, the values stock uses on SSIF3/5 */
    if (src != 0) { SSIFCR(src) = 0xC4u; SSICR(src) = 0x0C2B0031u; }
    /* stock FUN_200ff160: ten word-select edges, then SETEN of the channels back to back (interrupts
     * are masked for the whole probe run, as stock masks them here), in the stock order: SSIF0 receive
     * (ch 3), SSIF0 transmit (ch 4), then SSIF3 / SSIF5 receive (ch 8 / 12) - the order the stock
     * function produces when it is executed in emu/audiomodel (test stock_audio_reference). Nothing may
     * be put between the last edge and these writes: the first transmit word must go out in the slot
     * that starts next - after a RISING edge that is the LEFT one (test probe_tone checks the wire). */
    for (int i = 0; i < 5; i++)
        if (wait_frm(0, 2000) || wait_frm(1, 2000)) { armed_tx = armed_rx = NO_CH; return -1; }
    if (armed_rx == AUD_CH_RX0) REG32(DMAC_CH(armed_rx) + DM_CHCTRL) = 0x01u;   /* SETEN */
    if (armed_tx != NO_CH) REG32(DMAC_CH(armed_tx) + DM_CHCTRL) = 0x01u;
    if (armed_rx != NO_CH && armed_rx != AUD_CH_RX0) REG32(DMAC_CH(armed_rx) + DM_CHCTRL) = 0x01u;
    armed_tx = armed_rx = NO_CH;
    return 0;
}

void aud_ssif_stop(int src, int tx)
{
    uint32_t t0;
    static const uint8_t ch[3] = { 0, 3, 5 };
    /* stock FUN_200ff430 */
    for (int i = 0; i < 3; i++) {
        if (ch[i] != 0 && ch[i] != src) continue;
        SSIFCR(ch[i]) = 0xC0u;
        SSICR(ch[i]) = 0x022B0030u;                                        /* receiver / transmitter off, idle flag enabled */
    }
    t0 = pr_cycles();
    while (pr_cycles() - t0 < 5000u * 384u) {                              /* bounded (stock: 2000 timer counts) */
        int idle = (SSISR(0) & SSISR_IIRQ) != 0;
        if (src != 0 && !(SSISR(src) & SSISR_IIRQ)) idle = 0;
        if (idle) break;
    }
    pins_release(src, tx);
    rmw8(0xFCFE0440u, 0, (uint8_t)(0x20u | (src == AUD_SRC_LAN ? 0x04u : 0) | (src == AUD_SRC_FMT ? 0x01u : 0)));
    (void)STBCR11;
}

static void dma_setup(int ch, uint32_t sa, uint32_t da, uint32_t bytes, uint32_t cfg, uint32_t rid)
{
    uint32_t b = DMAC_CH(ch);
    REG32(b + DM_CHCTRL) = 0x02u;                                          /* CLREN */
    REG32(b + DM_CHCTRL) = 0x08u;                                          /* SWRST (stock) */
    REG32(b + DM_N0SA) = sa; REG32(b + DM_N0DA) = da; REG32(b + DM_N0TB) = bytes;
    REG32(b + DM_N1SA) = sa; REG32(b + DM_N1DA) = da; REG32(b + DM_N1TB) = bytes;
    REG32(b + DM_CHCFG) = cfg;
    REG32(b + DM_CHITVL) = 0; REG32(b + DM_CHEXT) = 0;
    if (ch & 1) DMARS(ch) = (DMARS(ch) & 0x0000FFFFu) | (rid << 16);
    else        DMARS(ch) = (DMARS(ch) & 0xFFFF0000u) | rid;
}                                                                          /* (SETEN: aud_ssif_start / aud_dma_rx_start) */

/* stock CHCFG is 0x61122263 / 0x61122260 / 0x61122264 (RX) and 0x6122226C (TX): 32-bit units, level
 * request, end interrupt masked (DEM), two register sets in ping-pong (REN | RSW = 0x60000000).
 * differs from stock: REN/RSW cleared = ONE transfer of the whole buffer, then the channel stops by
 * itself. Nothing has to be serviced in real time, and a hung probe cannot leave a transfer running. */
void aud_dma_rx_arm(int src, uint32_t dst, uint32_t bytes)
{
    int ch = aud_rx_channel(src);
    static const uint8_t rid[3] = { 0xE2, 0xEE, 0xF6 };
    dma_setup(ch, SSIFRDR(src), dst, bytes, 0x01122260u | (uint32_t)(ch & 7), rid[src == 0 ? 0 : src == 3 ? 1 : 2]);
    armed_rx = (uint8_t)ch;
}

void aud_dma_tx_arm(uint32_t srcbuf, uint32_t bytes)
{
    dma_setup(AUD_CH_TX0, srcbuf, SSIFTDR(0), bytes, 0x0122226Cu, 0xE1);
    armed_tx = AUD_CH_TX0;
}

void aud_dma_rx_start(int src, uint32_t dst, uint32_t bytes)
{
    aud_dma_rx_arm(src, dst, bytes);
    REG32(DMAC_CH(armed_rx) + DM_CHCTRL) = 0x01u;                           /* SETEN */
    armed_rx = NO_CH;
}

uint32_t aud_dma_left(int ch)
{
    uint32_t b = DMAC_CH(ch);
    return (REG32(b + DM_CHSTAT) & CHSTAT_EN) ? REG32(b + DM_CRTB) : 0;
}
uint32_t aud_dma_stat(int ch) { return REG32(DMAC_CH(ch) + DM_CHSTAT); }

void aud_dma_stop(int ch)
{
    uint32_t b = DMAC_CH(ch);
    REG32(b + DM_CHCTRL) = 0x02u;                                          /* CLREN (stock stop) */
    REG32(b + DM_CHCTRL) = 0x60u;                                          /* CLREND | CLRTC */
    if (ch & 1) DMARS(ch) &= 0x0000FFFFu; else DMARS(ch) &= 0xFFFF0000u;   /* request source detached */
}

uint32_t aud_isqrt64(uint64_t v)
{
    uint64_t r = 0, b = 1ull << 62;
    while (b > v) b >>= 2;
    while (b) { if (v >= r + b) { v -= r + b; r = (r >> 1) + b; } else r >>= 1; b >>= 2; }
    return (uint32_t)r;
}

void aud_stats(const uint32_t *raw, uint32_t frames, int slot, struct aud_stat *s)
{
    int64_t sum = 0; uint64_t sq = 0; int32_t prev = 0, mean;
    pr_memset(s, 0, sizeof *s);
    s->min = 32767; s->max = -32768; s->and_bits = 0xFFFFFFFFu; s->n = frames;
    for (uint32_t i = 0; i < frames; i++) {
        uint32_t w = raw[2 * i + slot]; int32_t v = (int16_t)(w >> 16);
        s->or_bits |= w; s->and_bits &= w;
        if (v < s->min) s->min = v;
        if (v > s->max) s->max = v;
        if (v) s->nonzero++;
        sum += v;
        if ((i & 0x3FFFu) == 0) pr_wdt_feed();
    }
    mean = frames ? (int32_t)(sum / (int64_t)frames) : 0;
    s->mean = mean;
    for (uint32_t i = 0; i < frames; i++) {
        int32_t v = (int16_t)(raw[2 * i + slot] >> 16) - mean;
        sq += (uint64_t)((int64_t)v * v);
        if (i && ((v >= 0) != (prev >= 0))) s->zero_cross++;
        prev = v;
        if ((i & 0x3FFFu) == 0) pr_wdt_feed();
    }
    s->rms = frames ? aud_isqrt64(sq / frames) : 0;
    s->est_hz = frames ? (uint32_t)(((uint64_t)s->zero_cross * AUD_FS) / (2u * frames)) : 0;
}

void aud_print_stat(const char *name, const struct aud_stat *s)
{
    pr_printf("  %s: n=%u min=%d max=%d mean=%d rms=%u (16-bit units) nonzero=%u zero-cross=%u (~%u Hz if a tone)",
              name, s->n, s->min, s->max, s->mean, s->rms, s->nonzero, s->zero_cross, s->est_hz);
    pr_printf("  %s: OR of all words %08x, AND %08x (bits never set / always set: data width, stuck lines)", name, s->or_bits, s->and_bits);
}

uint32_t aud_make_wav(uint32_t base, uint32_t frames)
{
    const uint32_t *raw = (const uint32_t *)AUD_RAW(base);
    uint8_t *h = (uint8_t *)base; int16_t *o = (int16_t *)(base + 44u);
    uint32_t bytes = frames * 4u;
    static const uint8_t hdr[44] = { 'R','I','F','F', 0,0,0,0, 'W','A','V','E', 'f','m','t',' ', 16,0,0,0, 1,0, 2,0,
                                     0x80,0xBB,0,0, 0x00,0xEE,0x02,0, 4,0, 16,0, 'd','a','t','a', 0,0,0,0 };
    for (uint32_t i = 0; i < frames; i++) {                                /* out pointer stays behind the in pointer */
        uint32_t l = raw[2 * i], r = raw[2 * i + 1];
        o[2 * i] = (int16_t)(l >> 16); o[2 * i + 1] = (int16_t)(r >> 16);
        if ((i & 0x3FFFu) == 0) pr_wdt_feed();
    }
    pr_memcpy(h, hdr, 44);
    h[4] = (uint8_t)(bytes + 36u); h[5] = (uint8_t)((bytes + 36u) >> 8); h[6] = (uint8_t)((bytes + 36u) >> 16); h[7] = (uint8_t)((bytes + 36u) >> 24);
    h[40] = (uint8_t)bytes; h[41] = (uint8_t)(bytes >> 8); h[42] = (uint8_t)(bytes >> 16); h[43] = (uint8_t)(bytes >> 24);
    return bytes + 44u;
}
