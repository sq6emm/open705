/* open705 product firmware - the wide IQ stream from the FPGA (docs/BANDWIDTH.md). GPL-3.
 *
 * What it is: FPGA OWN20W turns its scope down-converter into a continuous IQ stream when it snoops the word `AB mm gg oo`
 * (fpga/rtl/wide_rx.v): mm = 1: 96 kS/s 16 + 16 bit, 2 samples per 48 kHz frame on DFR_SCIF; 2: 192 kS/s 16 + 16 bit, 4 samples on
 * DFR_SCIF + DFR_WFM; 3: 384 kS/s 8 + 8 bit, 8 samples on both; gg = gain 2^g; oo bit 0 = counter test pattern, bit 7 = restart.
 * The IF-DSP (dsp/src/wide.inc) routes the two FPGA lines pin to pin to the CPU on its own word 7E 57 0m 00, sent with it: DFR_SCIF -> DCX_LAN
 * (DAI_P07 -> DAI_P05 -> P2_6 = SSIRxD5: line A) and DFR_WFM -> DCX_FMT (DAI_P06 -> DAI_P10 -> P7_10 = SSIRxD3: line B) [SM p.81,
 * p.85]. Centre = the dial (FP link) + the scope offset word 12, as the scope's. The receiver (DFR_RXIF), its audio and the
 * narrow panorama go on; the FPGA's wide spans (6C codes 4..8) and, on two lines, the WFM audio and the 12 kS/s stream of
 * rtcore/iq.c (the same SSIF3 / DCX_FMT) do not.
 *
 * This file: SSIF5 (line A, DMA channel 12, DMARS F6) and SSIF3 (line B, DMA channel 8, DMARS EE) as slaves of the SSIF0 clock
 * pins, each with the ping-pong DMA of rtcore/iq.c (two register sets, a set = 4800 words = 50 ms, the next one re-armed by the
 * main loop) into its own ring of 16 sets at O705_IQW_AREA. A line carries 96 000 words/s in every mode - the same load a line as
 * the 12 kS/s stream.
 *
 * Synchronisation: after a (re)start the FPGA sends 32 zero frames, one marker frame (L = 705AA500 | mode << 4 | line, R = ~L on
 * every line), then data. The marker is searched in each line's DMA stream; the word after it is the first data word of that line,
 * so the two DMA channels may start at different words. From then on words are only counted: a 48 kHz frame is 2 words on each
 * line, and the pin-to-pin route cannot lose one. If a DMA channel stops (the main loop was away for longer than its queued set)
 * the stream restarts by itself (AB with the restart bit, a new marker); the samples in between are counted as lost. No marker
 * within 400 ms of an open = the FPGA image or the IF-DSP program does not know the word: the stream closes with that reason.
 *
 * Consumer (main loop context only): iqw_read(dst, max_frames) copies whole frames, oldest first, as the words of line A then
 * line B: the little-endian memory image is I, Q, I, Q, ... (int16 pairs in modes 1 / 2, int8 pairs in mode 3). A consumer that
 * falls more than 14 sets (0.7 s) behind loses the oldest (counted). `iqw check` is such a consumer for the test pattern.
 *
 * Open on silicon [G]: SSIF5 has never run on the radio in the product (iq.c's `iq src lan` is a diagnosis aid); 32-bit data
 * words on SSIF3 are what the 12 kS/s stream uses there since 2026-12-15. Nothing of this was run on the radio. */
#include "rt.h"
#include "api.h"
#include "tx.h"

#define STBCR8      0xFCFE0434u                     /* bit 1: SCUX (owns SSIPMD_CIM) */
#define STBCR11     0xFCFE0440u                     /* bit 5: SSIF0, bit 2: SSIF3, bit 0: SSIF5 */
#define SWRSR_CIM   0xE8209700u
#define SSIPMD_CIM  0xE820975Cu
#define P2_CLK      0x0300u                         /* P2_8 BCLK, P2_9 FRM (SSIF0 pins, 4th alternative) */
/* the two lines: SSIF, DMA channel, DMARS id, STBCR11 bit, port, pin, PFC, PFCE, CHCFG (rtcore/iq.c HWS[]: values proven there) */
static const struct line { uint8_t ssif, ch, rid, stb, port; uint16_t pin, pfc, pfce; uint32_t cfg; } LN[2] = {
    { 5, 12, 0xF6, 0x01, 2, 0x0040, 0x0040, 0x0040, 0x61122264u },      /* A: DCX_LAN = P2_6 = SSIRxD5 (4th alternative) */
    { 3, 8,  0xEE, 0x04, 7, 0x0400, 0x0400, 0x0000, 0x61122260u },      /* B: DCX_FMT = P7_10 = SSIRxD3 (2nd alternative) */
};
#define SSIF(l)     (0xE820B000u + 0x800u * LN[l].ssif)
#define SSICR(l)    REG32(SSIF(l) + 0x00u)
#define SSISR(l)    REG32(SSIF(l) + 0x04u)
#define SSIFCR(l)   REG32(SSIF(l) + 0x10u)
#define SSIFRDR(l)  (SSIF(l) + 0x1Cu)
#define CHB(l)      (0xE8200400u + 0x40u * (LN[l].ch - 8u))
#define CHSTAT(l)   REG32(CHB(l) + 0x24u)
#define CHCTRL(l)   REG32(CHB(l) + 0x28u)
#define CHCFG(l)    REG32(CHB(l) + 0x2Cu)
#define DMARS(l)    REG32(0xFCFE1000u + 4u * (LN[l].ch / 2u))   /* ch 8 / 12: the low half */
#define ST_EN       0x01u
#define ST_ER       0x10u
#define ST_END      0x20u
#define ST_SR       0x80u
#define CFG_REN     0x40000000u
#define CR_IDLE     0x00330030u                     /* slave, SWL 32, DWL 32 */
#define CR_RUN      0x0C330031u

#define SETW        O705_IQW_SET_WORDS
#define SET_BYTES   (SETW * 4u)
#define RINGW       (O705_IQW_SETS * SETW)          /* words of one line's ring */
#define HOLD_SETS   (O705_IQW_SETS - 2u)            /* the DMA writes set g and has g + 1 queued */
#define MARK        0x705AA500u
#define SYNC_MS     400u
enum { ST_CLOSED = 0, ST_SYNC, ST_RUN, ST_PAUSED };

static struct {
    uint8_t mode, gain, pat, state, nl, synced_once, found[2];
    uint32_t g[2], g_arm[2], pub[2], base[2], prevw[2], t_seen[2];   /* per line: set being filled, sets complete, first data word */
    uint32_t rd;                                    /* frames read since this synchronisation */
    uint32_t t_start;
    uint32_t frames, lost, resyncs, overruns, opens, er, word_fails;
    uint32_t wps[2], w_snap[2], t_snap;
    uint32_t chk_n, chk_err, chk_frames, chk_epoch; uint8_t chk_have, chk_on;
    const char *why;
} W;
static uint8_t off_pending;                         /* AB 00 still to send (closed while the transmitter held the IF-DSP) */
extern int rx_wide_iq;                              /* rx.c: the FPGA's scope links carry samples */
int rx_wide_word(uint32_t w);                       /* rx.c: AB .. .. .. through the receive guard */
int iq_is_open(void);                               /* iq.c: the 12 kS/s stream (SSIF3) is wanted */

static void check_run(unsigned reads);
static struct o705_iqwring *ring(void) { return (struct o705_iqwring *)O705_IQW_AREA; }
static uint32_t line_base(int l) { return O705_IQW_AREA + (uint32_t)sizeof(struct o705_iqwring) + (uint32_t)l * RINGW * 4u; }
static uint32_t slot(int l, uint32_t set) { return line_base(l) + (set % O705_IQW_SETS) * SET_BYTES; }
static void rmw16(uint32_t a, uint16_t clr, uint16_t set) { REG16(a) = (uint16_t)((REG16(a) & ~clr) | set); }
static uint32_t word_ab(int restart) { return 0xAB000000u | (uint32_t)W.mode << 16 | (uint32_t)W.gain << 8 | (restart ? 0x80u : 0u) | W.pat; }

void iqw_init(void)
{
    struct o705_iqwring *r = ring();
    memset(r, 0, sizeof *r);
    r->magic = O705_IQW_MAGIC; r->set_words = SETW; r->n_sets = O705_IQW_SETS;
    memset(&W, 0, sizeof W);
    W.why = "never opened";
}
static void hdr_update(void)
{
    struct o705_iqwring *r = ring();
    r->mode = W.mode; r->lines = W.nl; r->bits = W.mode == 3 ? 8u : 16u; r->rate = W.mode ? 48000u << W.mode : 0u;
    r->state = W.state; r->frames = W.frames; r->lost = W.lost; r->gain = W.gain;
}

/* ------------------------------------------------------------------ SSIF + DMA, one line (as rtcore/iq.c) */
static void dma_arm(int l, uint32_t g)
{
    W.g_arm[l] = g;                                 /* set x runs in register set (x - g_arm) & 1 */
    CHCTRL(l) = 0x02u;                              /* CLREN */
    CHCTRL(l) = 0x08u;                              /* SWRST: status cleared, register set 0 next */
    REG32(CHB(l) + 0x00u) = SSIFRDR(l); REG32(CHB(l) + 0x04u) = slot(l, g);      REG32(CHB(l) + 0x08u) = SET_BYTES;
    REG32(CHB(l) + 0x0Cu) = SSIFRDR(l); REG32(CHB(l) + 0x10u) = slot(l, g + 1u); REG32(CHB(l) + 0x14u) = SET_BYTES;
    CHCFG(l) = LN[l].cfg;
    REG32(CHB(l) + 0x30u) = 0; REG32(CHB(l) + 0x34u) = 0;
    DMARS(l) = (DMARS(l) & 0xFFFF0000u) | LN[l].rid;
}
static void dma_stop(int l)
{
    CHCTRL(l) = 0x02u; CHCTRL(l) = 0x60u;           /* CLREN, CLREND | CLRTC */
    DMARS(l) &= 0xFFFF0000u;
}
static uint8_t stb_bits(void) { return (uint8_t)(0x20u | LN[0].stb | (W.nl > 1 ? LN[1].stb : 0u)); }
static void hw_start(void)
{
    uint32_t now = ms_now();
    REG8(STBCR11) = (uint8_t)(REG8(STBCR11) & ~stb_bits()); (void)REG8(STBCR11);
    rmw16(GPIO_PBDC(2), P2_CLK, 0); rmw16(GPIO_PFC(2), 0, P2_CLK); rmw16(GPIO_PFCE(2), 0, P2_CLK); rmw16(GPIO_PFCAE(2), P2_CLK, 0);
    rmw16(GPIO_PIPC(2), 0, P2_CLK); rmw16(GPIO_PMC(2), 0, P2_CLK);
    for (int l = 0; l < W.nl; l++) {
        uint32_t pt = LN[l].port; uint16_t pn = LN[l].pin;
        rmw16(GPIO_PBDC(pt), pn, 0); rmw16(GPIO_PFC(pt), (uint16_t)(pn & ~LN[l].pfc), LN[l].pfc);
        rmw16(GPIO_PFCE(pt), (uint16_t)(pn & ~LN[l].pfce), LN[l].pfce); rmw16(GPIO_PFCAE(pt), pn, 0);
        rmw16(GPIO_PIPC(pt), 0, pn); rmw16(GPIO_PMC(pt), 0, pn);
    }
    REG8(STBCR8) = (uint8_t)(REG8(STBCR8) & ~0x02u); (void)REG8(STBCR8);
    REG32(SWRSR_CIM) = 0; REG32(SWRSR_CIM) = 1;
    REG32(SSIPMD_CIM) = 0x4101u;                    /* stock: SSIF3 / SSIF5 take BCLK / FRM from the SSIF0 pins */
    for (int l = 0; l < W.nl; l++) {
        SSICR(l) = CR_IDLE; SSIFCR(l) = 0xC3u; SSISR(l) = 0;
        W.g[l] = 0; W.pub[l] = 0; W.found[l] = 0; W.prevw[l] = 0; W.base[l] = 0; W.t_seen[l] = now; W.w_snap[l] = 0; W.wps[l] = 0;
        dma_arm(l, 0);
    }
    for (int l = 0; l < W.nl; l++) { SSIFCR(l) = 0xC4u; SSICR(l) = CR_RUN; CHCTRL(l) = 0x01u; }
    W.rd = 0; W.t_start = W.t_snap = now;
}
static void hw_stop(void)
{
    for (int l = 0; l < W.nl; l++) {
        dma_stop(l);
        SSICR(l) = CR_IDLE & ~0x3u; SSIFCR(l) = 0xC0u;
        rmw16(GPIO_PMC(LN[l].port), LN[l].pin, 0); rmw16(GPIO_PIPC(LN[l].port), LN[l].pin, 0);
    }
    rmw16(GPIO_PMC(2), P2_CLK, 0); rmw16(GPIO_PIPC(2), P2_CLK, 0);
    REG8(STBCR11) = (uint8_t)(REG8(STBCR11) | stb_bits()); (void)REG8(STBCR11);
    REG8(STBCR8) = (uint8_t)(REG8(STBCR8) | 0x02u); (void)REG8(STBCR8);
}

/* the marker of line l in a finished set: base = the word after it (word index counted from the start of the DMA) */
static void scan_set(int l, uint32_t set)
{
    const uint32_t *w = (const uint32_t *)slot(l, set);
    uint32_t mk = MARK | (uint32_t)W.mode << 4 | (uint32_t)l, prev = W.prevw[l];
    for (uint32_t i = 0; i < SETW; i++) {
        uint32_t v = w[i];
        if (prev == mk && v == ~mk) { W.base[l] = set * SETW + i + 1u; W.found[l] = 1; break; }
        prev = v;
    }
    W.prevw[l] = prev;
}
/* 1 = the channel stopped (overrun or error) */
static int dma_poll(int l, uint32_t now)
{
    uint32_t st = CHSTAT(l);
    if (st & ST_EN) {
        uint32_t done = W.g[l], rs = (done - W.g_arm[l]) & 1u;
        if (((st & ST_SR) != 0) == (rs != 0)) { W.t_seen[l] = now; return 0; }      /* still set g */
        REG32(CHB(l) + (rs ? 0x10u : 0x04u)) = slot(l, done + 2u);                   /* the register set that finished: set g + 2 */
        CHCFG(l) = CHCFG(l) | CFG_REN;
        if (st & (ST_END | 0x40u)) CHCTRL(l) = 0x60u;                                /* CLREND | CLRTC */
        W.g[l] = done + 1u; W.pub[l] = done + 1u; W.t_seen[l] = now;
        if (W.state == ST_SYNC && !W.found[l]) scan_set(l, done);
        return 0;
    }
    if (st & ST_ER) W.er++;
    return 1;
}

/* ------------------------------------------------------------------ stream control */
static uint32_t avail_frames(void)                  /* whole frames complete on every line */
{
    uint32_t n = 0xFFFFFFFFu;
    for (int l = 0; l < W.nl; l++) {
        uint32_t w = W.pub[l] * SETW, f = w > W.base[l] ? (w - W.base[l]) / 2u : 0u;
        if (f < n) n = f;
    }
    return n;
}
static void drop_old(void)                          /* frames the DMA is about to overwrite: the consumer was too slow */
{
    uint32_t lo = 0;
    for (int l = 0; l < W.nl; l++) {
        if (W.g[l] > HOLD_SETS) {
            uint32_t w0 = (W.g[l] - HOLD_SETS) * SETW, f = w0 > W.base[l] ? (w0 - W.base[l] + 1u) / 2u : 0u;
            if (f > lo) lo = f;
        }
    }
    if (W.rd < lo) { W.lost += lo - W.rd; W.frames += lo - W.rd; W.rd = lo; }
}
static int start(const char *why)
{
    int r;
    hw_start();                                     /* the DMA runs before the word: the marker cannot be missed */
    if ((r = rx_wide_word(word_ab(1))) != O705_OK) {
        hw_stop(); W.word_fails++;
        log_printf("iqw: AB word not sent (%d): stream not started (%s)", r, why);
        return r == O705_ESTATE ? O705_ESTATE : O705_EIO;
    }
    W.state = ST_SYNC;
    return O705_OK;
}
static void shut(const char *why)
{
    if (W.state == ST_SYNC || W.state == ST_RUN) hw_stop();
    W.state = ST_CLOSED; W.why = why; rx_wide_iq = 0;
    if (rx_running()) { if (tx_rx_busy() || rx_wide_word(0xAB000000u) != O705_OK) off_pending = 1; }
    hdr_update();
    log_printf("iqw: closed (%s): %u frames, %u lost, %u resyncs", why, W.frames, W.lost, W.resyncs);
}
int iqw_is_open(void) { return W.state != ST_CLOSED; }
int iqw_open(unsigned mode, unsigned gain, unsigned pat)
{
    int r;
    if (mode < 1 || mode > 3 || gain > 15 || pat > 1) return O705_EINVAL;
    if (!rx_running() || tx_rx_busy()) return O705_ESTATE;
    if (W.state != ST_CLOSED) return O705_EBUSY;
    if (iq_is_open()) return O705_ESTATE;           /* the 12 kS/s stream: the same SSIF clock set-up (and SSIF3 on two lines) */
    if (mode >= 2 && rx_dial_mode() == O705_MODE_WFM) return O705_ESTATE;   /* DFR_WFM carries the WFM audio */
    W.mode = (uint8_t)mode; W.gain = (uint8_t)gain; W.pat = (uint8_t)pat; W.nl = mode == 1 ? 1 : 2; W.synced_once = 0;
    W.frames = W.lost = W.resyncs = W.overruns = 0; W.chk_have = 0; W.chk_on = 0; W.chk_err = W.chk_frames = 0;
    ring()->epoch = 0;
    if ((r = start("opened")) != O705_OK) return r;
    W.opens++; W.why = "open";
    hdr_update();
    log_printf("iqw: opened mode %u (%u kS/s, %u bit, %u line%s), gain %u%s", mode, 48u << mode, mode == 3 ? 8u : 16u, W.nl, W.nl > 1 ? "s" : "", gain, pat ? ", test pattern" : "");
    return O705_OK;
}
int iqw_close(void)
{
    if (W.state != ST_CLOSED) shut("closed by request");
    return O705_OK;
}
int iqw_gain(unsigned gain)
{
    if (gain > 15) return O705_EINVAL;
    W.gain = (uint8_t)gain; hdr_update();
    if (W.state != ST_SYNC && W.state != ST_RUN) return O705_OK;
    return rx_wide_word(word_ab(0));
}
void iqw_rx_stopped(void) { if (W.state != ST_CLOSED) { if (W.state != ST_PAUSED) hw_stop(); W.state = ST_CLOSED; W.why = "receiver off"; rx_wide_iq = 0; hdr_update(); } }
void iqw_safe(void)                                 /* the fault path: the DMA channels stopped, nothing else */
{
    if (W.state == ST_SYNC || W.state == ST_RUN) for (int l = 0; l < W.nl; l++) { CHCTRL(l) = 0x02u; SSICR(l) = 0; }
    W.state = ST_CLOSED; rx_wide_iq = 0;
}
/* the DMA channels: finished sets taken, the next ones armed. 1 = a channel had stopped and the stream was restarted (or closed).
 * Called from iqw_poll and from every iqw_read: a consumer that works through a backlog keeps the DMA fed as long as one of its
 * chunks takes less than a set (50 ms). */
static int service(uint32_t now)
{
    int stopped = 0;
    for (int l = 0; l < W.nl; l++) stopped |= dma_poll(l, now);
    if (stopped) {                                  /* the main loop / the consumer was away for more than the queued set */
        uint32_t a = W.state == ST_RUN ? avail_frames() : 0u, gone = 0;
        for (int l = 0; l < W.nl; l++) if (now - W.t_seen[l] > gone) gone = now - W.t_seen[l];
        if (W.state == ST_RUN) { uint32_t un = a > W.rd ? a - W.rd : 0u; W.lost += un + gone * 48u; W.frames += un + gone * 48u; }
        hw_stop(); W.overruns++; W.resyncs++;
        if (start("resync after a DMA overrun") != O705_OK) shut("AB word not taken at the resync");
        hdr_update();
        return 1;
    }
    return 0;
}
void iqw_poll(void)
{
    uint32_t now;
    if (off_pending) {
        if (!rx_running()) off_pending = 0;
        else if (!tx_rx_busy() && rx_wide_word(0xAB000000u) == O705_OK) off_pending = 0;
    }
    if (W.state == ST_CLOSED) return;
    now = ms_now();
    if (!rx_running()) { iqw_rx_stopped(); return; }
    if (tx_rx_busy()) { if (W.state != ST_PAUSED) { hw_stop(); W.state = ST_PAUSED; hdr_update(); } return; }
    if (W.nl > 1 && rx_dial_mode() == O705_MODE_WFM) { shut("WFM selected: DFR_WFM is needed for its audio"); return; }
    if (W.state == ST_PAUSED) { if (start("after the transmission") != O705_OK) shut("AB word not taken after the transmission"); else W.resyncs++; return; }
    if (service(now)) return;
    if (W.state == ST_SYNC) {
        int all = 1;
        for (int l = 0; l < W.nl; l++) all &= W.found[l];
        if (all) { W.state = ST_RUN; W.synced_once = 1; W.rd = 0; ring()->epoch++; hdr_update(); }
        else if (now - W.t_start > SYNC_MS) { shut("no marker on the lines: the FPGA image or the IF-DSP program has no wide IQ (needs OWN20W + src/wide.inc)"); return; }
    }
    if (W.state == ST_RUN) { drop_old(); if (W.chk_on) check_run(4); }
    if (now - W.t_snap >= 1000u) {
        for (int l = 0; l < W.nl; l++) { uint32_t w = W.pub[l] * SETW; W.wps[l] = (uint32_t)((uint64_t)(w - W.w_snap[l]) * 1000u / (now - W.t_snap)); W.w_snap[l] = w; }
        W.t_snap = now; hdr_update();
    }
}

/* ------------------------------------------------------------------ the consumer's side */
unsigned iqw_read(uint32_t *dst, unsigned max_frames)
{
    uint32_t a, n, ia, ib = 0;
    const uint32_t *pa, *pb = 0;
    if (W.state != ST_RUN || tx_rx_busy() || !rx_running()) return 0;
    if (service(ms_now())) return 0;
    drop_old();
    a = avail_frames();
    n = a > W.rd ? a - W.rd : 0u;
    if (n > max_frames) n = max_frames;
    if (!n) return 0;
    pa = (const uint32_t *)line_base(0); ia = (W.base[0] + 2u * W.rd) % RINGW;
    if (W.nl > 1) {
        pb = (const uint32_t *)line_base(1); ib = (W.base[1] + 2u * W.rd) % RINGW;
        for (uint32_t k = 0; k < n; k++, dst += 4) {
            dst[0] = pa[ia]; if (++ia == RINGW) ia = 0;
            dst[1] = pa[ia]; if (++ia == RINGW) ia = 0;
            dst[2] = pb[ib]; if (++ib == RINGW) ib = 0;
            dst[3] = pb[ib]; if (++ib == RINGW) ib = 0;
        }
    } else {
        for (uint32_t k = 0; k < n; k++, dst += 2) {
            dst[0] = pa[ia]; if (++ia == RINGW) ia = 0;
            dst[1] = pa[ia]; if (++ia == RINGW) ia = 0;
        }
    }
    W.rd += n; W.frames += n;
    return n;
}
/* `iqw check`: a consumer for the FPGA's counter pattern (I = n, Q = ~n): from the first `iqw check` on, every main loop pass reads
 * up to `reads` x 256 frames and tests them sample by sample (bounded: a main loop step must stay far below the watchdog's 126 ms) */
static void check_run(unsigned reads)
{
    static uint32_t buf[256 * 4];
    unsigned n, wpf = W.nl * 2u;
    if (ring()->epoch != W.chk_epoch) { W.chk_epoch = ring()->epoch; W.chk_have = 0; }     /* a resync: the count starts again */
    while (reads-- && (n = iqw_read(buf, 256)) != 0) {
        const uint8_t *b = (const uint8_t *)buf;
        unsigned ns = W.mode == 3 ? n * wpf * 2u : n * wpf;                 /* samples */
        for (unsigned i = 0; i < ns; i++) {
            uint32_t iv, qv, m = W.mode == 3 ? 0xFFu : 0xFFFFu;
            if (W.mode == 3) { iv = b[2 * i]; qv = b[2 * i + 1]; }
            else { iv = (uint32_t)b[4 * i] | (uint32_t)b[4 * i + 1] << 8; qv = (uint32_t)b[4 * i + 2] | (uint32_t)b[4 * i + 3] << 8; }
            if (!W.chk_have) { W.chk_n = iv; W.chk_have = 1; }
            if (iv != (W.chk_n & m) || qv != (~W.chk_n & m)) { W.chk_err++; W.chk_n = iv; }
            W.chk_n++;
        }
        W.chk_frames += n;
    }
}
static const char *state_txt(void)
{
    return W.state == ST_RUN ? "RUN" : W.state == ST_SYNC ? "SYNC (waiting for the marker)" : W.state == ST_PAUSED ? "PAUSED (transmit holds the IF-DSP)" : "closed";
}
static unsigned num(const char **a) { unsigned v = 0; while (**a == ' ') (*a)++; while (**a >= '0' && **a <= '9') v = v * 10u + (unsigned)(*(*a)++ - '0'); return v; }
int iqw_console(const char *args, char *o, int cap)
{
    int n = 0;
    while (*args == ' ') args++;
    if (!strncmp(args, "open", 4)) {
        const char *a = args + 4; unsigned mode, gain, pat; int st;
        while (*a == ' ') a++;
        if (*a < '1' || *a > '9') return snprintf_(o, cap, "iqw: usage: iqw open 1|2|3 [gain 0..15] [pat]   (1 = 96 kS/s 16 bit, 2 = 192 kS/s 16 bit, 3 = 384 kS/s 8 bit; 96 / 192 / 384 work too)");
        mode = num(&a); gain = num(&a);
        if (mode == 96u || mode == 192u || mode == 384u) mode = mode == 96u ? 1u : mode == 192u ? 2u : 3u;   /* 20261220 (radio: `iqw open 192`): the rate as the mode */
        while (*a == ' ') a++;
        pat = !strncmp(a, "pat", 3);
        st = iqw_open(mode, gain, pat);
        /* 20261220 (radio, 97.7 MHz WFM: `iqw open 2` and then "state closed"): each refusal names its reason, and the next step */
        return snprintf_(o, cap, "iqw: open mode %u (%u kS/s) gain %u%s: %s", mode, mode >= 1 && mode <= 3 ? 48u << mode : 0u, gain, pat ? " pattern" : "", st == O705_OK ? "OK - `iqw check` reads and tests it, `iqw stat` shows the rate, `iqw close` ends it" :
                         st == O705_EINVAL ? "refused: usage (mode 1..3 or 96 / 192 / 384, gain 0..15)" : st == O705_EBUSY ? "refused: open already (`iqw close` first)" :
                         st != O705_ESTATE ? "FAILED (AB word not taken)" :
                         !rx_running() ? "refused: receiver off" :
                         tx_rx_busy() ? "refused: the transmitter holds the IF-DSP" :
                         iq_is_open() ? (rx_dial_mode() == O705_MODE_WFM ? "refused: RDS in WFM holds the 12 kS/s IQ stream - select another mode (FM, USB, ...) first" :
                                         "refused: the 12 kS/s IQ stream is open (DIGI / FreeDV running: leave it first)") :
                         rx_dial_mode() == O705_MODE_WFM ? "refused: WFM is selected (DFR_WFM carries its audio) - mode 1 (96 kS/s) works in WFM, modes 2 / 3 in any other mode" :
                         "refused (state)");
    }
    if (!strcmp(args, "close")) { iqw_close(); return snprintf_(o, cap, "iqw: closed"); }
    if (!strncmp(args, "gain", 4)) {
        const char *a = args + 4; unsigned g = num(&a); int st = iqw_gain(g);
        return snprintf_(o, cap, "iqw: gain %u (x %u): %s", g, 1u << (g & 15u), st == O705_OK ? "OK" : st == O705_EINVAL ? "refused: 0..15" : "word not taken");
    }
    if (!strcmp(args, "check")) {
        /* 20261220 (radio, unified v07 session: every first `iqw check` answered "frames 0" while the stream ran - the first call only
         * armed the consumer, the count came with the next passes): the first call also runs one slice at once (the consoles call
         * this from the main loop, as iqw_poll), so the answer already counts the frames waiting; later calls report the running count */
        int first = !W.chk_on;
        W.chk_on = 1;
        if (first && W.state == ST_RUN && !tx_rx_busy()) check_run(4);
        return snprintf_(o, cap, "iqw: check: frames %u errors %u (state %s)%s", W.chk_frames, W.chk_err, state_txt(),
                         first ? (W.state == ST_RUN ? "; checking every pass from now on" : "; armed: checks once the stream runs") : "");
    }
    if (*args && strcmp(args, "stat")) return snprintf_(o, cap, "iqw: usage: iqw [stat] | open 1|2|3 [gain] [pat] | close | gain 0..15 | check");
    n += snprintf_(o + n, cap - n, "iqw: state %s", state_txt());
    if (W.state == ST_CLOSED) n += snprintf_(o + n, cap - n, " (%s)", W.why);
    n += snprintf_(o + n, cap - n, "\niqw: mode %u (%u kS/s, %u bit, %u line%s), gain %u%s, epoch %u, opens %u\n", W.mode, W.mode ? 48u << W.mode : 0u, W.mode == 3 ? 8u : 16u,
                   W.nl, W.nl == 1 ? "" : "s", W.gain, W.pat ? ", test pattern" : "", ring()->epoch, W.opens);
    n += snprintf_(o + n, cap - n, "iqw: frames %u, lost %u, resyncs %u, overruns %u, DMA errors %u, AB words not taken %u\n", W.frames, W.lost, W.resyncs, W.overruns, W.er, W.word_fails);
    n += snprintf_(o + n, cap - n, "iqw: words/s A %u B %u, sets A %u B %u, first data word A %u B %u, frames waiting %u", W.wps[0], W.wps[1], W.pub[0], W.pub[1], W.base[0], W.base[1],
                   W.state == ST_RUN && avail_frames() > W.rd ? avail_frames() - W.rd : 0u);
    return n;
}
