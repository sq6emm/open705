/* open705 product firmware - the IQ stream from the IF-DSP (docs/M3_PLAN.md WP2, owner: agent M3-B). GPL-3.
 *
 * What it does: the IF-DSP program (ours: dsp/src/iqout.inc, CONTRACT.md 6.2 / 6.3.2) sends stream mode 2 (decimated complex
 * baseband, 12 kS/s, groups of 8 32-bit words: HDR A5 seq16 00, INFO 5A v mode flags 00, Q, I, 0 x 4) on DCX_FMT (DAI_P10 -> R228
 * -> CPU ball L3 = P7_10, dsp/SCHEMATIC_AUDIT.md 106 / 269) when it got `7E 01 02 00`. P7_10's 2nd alternative function is
 * SSIRxD3 (RZ/A1H HW manual table 54.25 "Pin Function (P7)", q705-rzp/ref/rza1h/man.txt 153399; P2_6 = DCX_LAN is SSIRxD5, 4th
 * alternative, man.txt 5536), so the stream is SSIF THREE (radio 2026-12-15, image b1f46b28: SSIF5 received a clocked stream of
 * zeros; aud.h's comments have 3 and 5 swapped). This file receives it: SSIF3 as a slave (BCLK / FRM from the SSIF0 pins,
 * SSIPMD_CIM = 0x4101 as stock), DMAC channel 8 (DMARS 0xEE, stock's SSIF3 channel) in ping-pong (REN | RSW, the two register sets)
 * writing set by set STRAIGHT into the ring of o705api.h (struct o705_iqring at O705_IQ_AREA, 16 sets of 4800 words = 50 ms each).
 *
 * Ring discipline (the DMA writes the set in progress g and has the next one g + 1 queued in the other register set): set g is
 * complete when CHSTAT.SR shows the other register set in use (radio: CHSTAT.END is NOT set at a register-set switch, only when the
 * channel stops; the hardware clears CHCFG.REN at the switch); then it is published (head_set = g + 1, t_ms, words_total) and the register set it used is pointed at set g + 2 and re-enabled
 * (CHCFG.REN, read-modify-write). The consumer may hold at most n_sets - 2 = 14 sets: when it is further behind, the producer moves
 * tail_set itself and counts lost_sets (ring overwrite). DMA overrun (the main loop did not come back within 50 ms, REN not re-set
 * in time): the channel stops after the queued set; both finished sets are published, the time not covered is counted in lost_sets
 * (at least 1) and the channel is armed again. The consumer sees the gap in the sequence numbers anyway (CONTRACT 6.3.2).
 *
 * Words to the IF-DSP (through rx.c rx_iq_word: the receive guard, only 7E 00 / 7E 01 / 7E 03, never 7E 02): `7E 01 02 00` at open
 * and after every receiver (re)start while open (rx.c start() -> iq_rx_started(): epoch + 1, the consumer re-locks), `7E 01 00 00`
 * at close (later, when the transmitter holds the IF-DSP). The capability is the 7E 00 reply rx.c asked at the start: cc bit 2 and
 * extension version (vv & 7F) = 1 (CONTRACT 7: FE4F0165 dsp_rx, FE4F81AF the transmit pair).
 *
 * Transmit: while the transmitter holds the IF-DSP (tx_rx_busy) the CPU side is paused - DMA and SSIF3 stopped, NO word to the DSP
 * (its stream keeps running, flagged TX, CONTRACT 6.5) - and resumed when it is given back (epoch + 1, no 7E word). The stream
 * stays open for the API through it. RX stop (RX_STOP, a lost receiver) closes it.
 *
 * Open on silicon [G]: whether SSIF3 sees the SSIF0 clocks with only SSIPMD_CIM (stock bit pattern), DWL 32 (SSICR 0x0C330031,
 * CONTRACT 6.3) vs the stock 24 bit (`iq dwl 24`), the justification and the Q sign: `iq stat` prints all of them. */
#include "rt.h"
#include "api.h"
#include "tx.h"

/* ---- registers (RZ/A1H; main/probes/audio_common/aud.h has the same values, not included: its probe.h is the probes' environment) */
#define STBCR8      0xFCFE0434u                     /* bit 1: SCUX */
#define STBCR11     0xFCFE0440u                     /* bit 5: SSIF0, bit 2: SSIF3 */
/* the two receive paths (`iq src fmt|lan`): DCX_FMT = P7_10 = SSIRxD3 (2nd alt.) -> SSIF3, DMA ch 8 (DMARS EE); DCX_LAN = P2_6 =
 * SSIRxD5 (4th alt., man.txt 5536) -> SSIF5, DMA ch 12 (DMARS F6). The DSP's 7E 01 mm xx stream number: 0 = DCX_FMT, 1 = DCX_LAN. */
static const struct hwsrc { uint8_t ssif, ch, rid, stb, port, xx; uint16_t pin, pfc, pfce; uint32_t cfg; const char *name; } HWS[2] = {
    { 3, 8, 0xEE, 0x04, 7, 0, 0x0400, 0x0400, 0x0000, 0x61122260u, "DCX_FMT (P7_10 SSIRxD3 -> SSIF3, DMA ch 8)" },
    { 5, 12, 0xF6, 0x01, 2, 1, 0x0040, 0x0040, 0x0040, 0x61122264u, "DCX_LAN (P2_6 SSIRxD5 -> SSIF5, DMA ch 12)" },
};
static uint8_t src_sel, iq_mode = 2;                /* (diagnosis: `iq src`, `iq mode 1|2|3`; the API stream is mode 2 on DCX_FMT) */
#define HW          (&HWS[src_sel])
#define STB_BITS    (0x20u | HW->stb)
#define SWRSR_CIM   0xE8209700u
#define SSIPMD_CIM  0xE820975Cu
#define SSIFN       (0xE820B000u + 0x800u * HW->ssif)
#define SSICRN      REG32(SSIFN + 0x00u)
#define SSISRN      REG32(SSIFN + 0x04u)
#define SSIFCRN     REG32(SSIFN + 0x10u)
#define SSIFRDRN    (SSIFN + 0x1Cu)
#define CHB         (0xE8200400u + 0x40u * (HW->ch - 8u))
#define N0DA        REG32(CHB + 0x04u)
#define N1DA        REG32(CHB + 0x10u)
#define CHSTAT      REG32(CHB + 0x24u)
#define CHCTRL      REG32(CHB + 0x28u)
#define CHCFG       REG32(CHB + 0x2Cu)
#define DMARSN      REG32(0xFCFE1000u + 4u * (HW->ch / 2u))  /* ch 8 / 12: low half */
#define ST_EN       0x01u
#define ST_ER       0x10u
#define ST_END      0x20u
#define ST_SR       0x80u
#define CFG_RUN     (HW->cfg)                       /* stock: REN | RSW, 32-bit units, level request, DEM; ch & 7 */
#define CFG_REN     0x40000000u
#define P2_CLK      0x0300u                         /* P2_8 BCLK, P2_9 FRM (SSIF0 pins, 4th alternative) */

#define SET_BYTES   (O705_IQ_SET_WORDS * 4u)
#define HOLD_MAX    (O705_IQ_SETS - 2u)             /* sets the consumer may hold: the DMA writes set g and has g + 1 queued */
#define W_OPEN      (0x7E010000u | (uint32_t)iq_mode << 8 | HW->xx)   /* mode 2, stream 0 = DCX_FMT */
#define W_OFF       0x7E010000u

static struct {
    uint8_t want, run, paused, off_pending, dwl24, lock, just, data32, phase, resend;
    uint32_t g, g_arm;                              /* the set the DMA is filling now (= head_set while running); the set armed in register set 0 */
    uint32_t t_run, t_seen;                         /* ms: stream (re)started; last poll that saw the channel running */
    uint32_t opens, restarts, pauses, overruns, dma_lost, ring_lost, word_fails, sr_mism, er;
    uint32_t wps, w_snap, t_snap;
    uint32_t ms_ref, us_ref, t_end_us; uint8_t cal, have_end;      /* set time stamps: the ms clock at a ms edge = us_ref; the last set's end */
    uint16_t last_seq; uint8_t have_seq;
    uint32_t seq_gaps, groups_lost, relocks, nolock_sets, sets_checked, info;
    struct { uint32_t t_ms, st, cfg0, cfg1, crtb; uint8_t kind; } ev[8]; uint32_t nev;   /* `iq dump`: the last DMA ends (radio diagnosis) */
} Q;

static struct o705_iqring *ring(void) { return api_iq_ring(); }
static uint32_t slot(uint32_t set) { return O705_IQ_AREA + (uint32_t)sizeof(struct o705_iqring) + (set % O705_IQ_SETS) * SET_BYTES; }
static void rmw16(uint32_t a, uint16_t clr, uint16_t set) { REG16(a) = (uint16_t)((REG16(a) & ~clr) | set); }

void iq_init(void)
{
    struct o705_iqring *r = ring();
    r->magic = O705_IQ_MAGIC; r->set_words = O705_IQ_SET_WORDS; r->n_sets = O705_IQ_SETS; r->fmt = O705_IQ_FMT_MODE2;
    r->head_set = r->tail_set = r->lost_sets = r->epoch = r->words_total = 0; r->rate = O705_IQ_RATE;
    for (int i = 0; i < 6; i++) r->rsv[i] = 0;
    for (unsigned i = 0; i < O705_IQ_SETS; i++) r->t_ms[i] = 0;
    memset(&Q, 0, sizeof Q);
}

uint32_t iq_cap_flags(void)
{
    int c = rx_caps_bits();                         /* vv cc of FE 4F vv cc, -1 = no answer (ICOM's program) / RX off */
    return (c >= 0 && (c & 0x04) && ((c >> 8) & 0x7F) == 1) ? O705_CAP_IQ : 0u;
}

/* ------------------------------------------------------------------ SSIF3 + DMA ch 8 */
static void dma_arm(uint32_t g)
{
    Q.g_arm = g;                                    /* set x runs in register set (x - g_arm) & 1 */
    CHCTRL = 0x02u;                                 /* CLREN */
    CHCTRL = 0x08u;                                 /* SWRST (stock): status cleared, register set 0 next */
    REG32(CHB + 0x00u) = SSIFRDRN; N0DA = slot(g);     REG32(CHB + 0x08u) = SET_BYTES;
    REG32(CHB + 0x0Cu) = SSIFRDRN; N1DA = slot(g + 1u); REG32(CHB + 0x14u) = SET_BYTES;
    CHCFG = CFG_RUN;
    REG32(CHB + 0x30u) = 0; REG32(CHB + 0x34u) = 0;
    DMARSN = (DMARSN & 0xFFFF0000u) | HW->rid;      /* SSIF receive */
}
static void dma_stop(void)
{
    CHCTRL = 0x02u; CHCTRL = 0x60u;                 /* CLREN, CLREND | CLRTC */
    DMARSN &= 0xFFFF0000u;                          /* request source detached */
}
static uint32_t cr_idle(void) { return Q.dwl24 ? 0x002B0030u : 0x00330030u; }
static uint32_t cr_run(void)  { return Q.dwl24 ? 0x0C2B0031u : 0x0C330031u; }   /* slave, SWL 32, DWL 24 / 32 (CONTRACT 6.3), REN */
static void clk_cal(void);
static void hw_start(void)
{
    REG8(STBCR11) = (uint8_t)(REG8(STBCR11) & ~STB_BITS); (void)REG8(STBCR11);   /* SSIF0 (its pins carry the clocks) + SSIF3 */
    rmw16(GPIO_PBDC(2), P2_CLK, 0); rmw16(GPIO_PFC(2), 0, P2_CLK); rmw16(GPIO_PFCE(2), 0, P2_CLK); rmw16(GPIO_PFCAE(2), P2_CLK, 0);
    rmw16(GPIO_PIPC(2), 0, P2_CLK); rmw16(GPIO_PMC(2), 0, P2_CLK);
    { uint32_t pt = HW->port; uint16_t pn = HW->pin;
      rmw16(GPIO_PBDC(pt), pn, 0); rmw16(GPIO_PFC(pt), pn, HW->pfc); rmw16(GPIO_PFCE(pt), pn, HW->pfce); rmw16(GPIO_PFCAE(pt), pn, 0);
      rmw16(GPIO_PIPC(pt), 0, pn); rmw16(GPIO_PMC(pt), 0, pn); }
    REG8(STBCR8) = (uint8_t)(REG8(STBCR8) & ~0x02u); (void)REG8(STBCR8);      /* SCUX: owns the pin-sharing register */
    if (!txa_play_running()) { REG32(SWRSR_CIM) = 0; REG32(SWRSR_CIM) = 1; }   /* (20261219v12) no SCUX reset under the receive playback (txa.c) */
    REG32(SSIPMD_CIM) = 0x4101u;                    /* stock: SSIF3 / SSIF5 take BCLK / FRM from the SSIF0 pins */
    SSICRN = cr_idle(); SSIFCRN = 0xC3u; SSISRN = 0;
    dma_arm(Q.g);
    SSIFCRN = 0xC4u; SSICRN = cr_run();
    CHCTRL = 0x01u;                                 /* SETEN */
    if (!Q.cal) clk_cal();
    Q.have_end = 0;
    Q.run = 1; Q.t_run = Q.t_seen = Q.t_snap = ms_now(); Q.w_snap = ring()->words_total; Q.lock = 0; Q.have_seq = 0;
}
static void hw_stop(void)
{
    if (!Q.run) return;
    dma_stop();
    SSICRN = cr_idle() & ~0x3u; SSIFCRN = 0xC0u;
    if (!txa_play_running()) { rmw16(GPIO_PMC(2), P2_CLK, 0); rmw16(GPIO_PIPC(2), P2_CLK, 0); }   /* (20261219v12) the receive playback keeps the clock pins */
    rmw16(GPIO_PMC(HW->port), HW->pin, 0); rmw16(GPIO_PIPC(HW->port), HW->pin, 0);
    REG8(STBCR11) = (uint8_t)(REG8(STBCR11) | (txa_play_running() ? HW->stb : STB_BITS)); (void)REG8(STBCR11);   /* (20261219v12: the SSIF0 clock stays for the playback) */
    if (!txa_play_running()) { REG8(STBCR8) = (uint8_t)(REG8(STBCR8) | 0x02u); (void)REG8(STBCR8); }
    Q.run = 0;
}

/* ------------------------------------------------------------------ format check of a finished set (cheap: ~30 words a set) */
static int mk_shift(uint32_t w, uint32_t mk)       /* 24: marker in bits 31..24 (left-justified), 16: bits 23..16 (right-justified 24) */
{
    if ((w >> 24) == mk) return 24;
    if (((w >> 16) & 0xFFu) == mk && ((w >> 24) == 0 || (w >> 24) == 0xFFu)) return 16;
    return 0;
}
static int hdr_at(const uint32_t *w, int sh) { return mk_shift(w[0], 0xA5u) == sh && mk_shift(w[1], 0x5Au) == sh; }
static uint16_t seq_at(const uint32_t *w, int sh) { return (uint16_t)(w[0] >> (sh - 16)); }
static int find_phase(const uint32_t *w, int *sh)
{
    for (int p = 0; p < 8; p++) {
        int s = mk_shift(w[p], 0xA5u);
        if (s && hdr_at(w + p, s) && hdr_at(w + p + 8, s) && hdr_at(w + p + 16, s)
            && seq_at(w + p + 8, s) == (uint16_t)(seq_at(w + p, s) + 1u) && seq_at(w + p + 16, s) == (uint16_t)(seq_at(w + p, s) + 2u)) { *sh = s; return p; }
    }
    return -1;
}
static void check_set(uint32_t set)
{
    const uint32_t *w = O705_IQ_DATA(ring(), set);
    int sh = 0, p = find_phase(w, &sh), k;
    uint16_t s0, s1;
    Q.sets_checked++;
    if (p < 0) { if (Q.lock) Q.relocks++; Q.lock = 0; Q.have_seq = 0; Q.nolock_sets++; return; }
    k = (int)(O705_IQ_SET_WORDS - 8u - (unsigned)p) / 8;                     /* the last whole group of the set */
    s0 = seq_at(w + p, sh);
    s1 = seq_at(w + p + 8 * k, sh);
    if (!hdr_at(w + p + 8 * k, sh) || s1 != (uint16_t)(s0 + k)) {           /* a word lost or added inside the set */
        if (Q.lock) Q.relocks++;
        Q.lock = 0; Q.have_seq = 0; Q.nolock_sets++; return;
    }
    /* (phase p > 0: the group at words 4800 - 8 + p .. of the previous set straddles the set boundary, the first whole one here is +2) */
    if (Q.have_seq && Q.phase == p && s0 != (uint16_t)(Q.last_seq + (p ? 2u : 1u))) {
        uint16_t d = (uint16_t)(s0 - Q.last_seq - (p ? 1u : 0u));
        if (d > 1u && d < 0x8000u) { Q.seq_gaps++; Q.groups_lost += d - 1u; }
    } else if (Q.have_seq && Q.phase != p) Q.relocks++;
    Q.lock = 1; Q.phase = (uint8_t)p; Q.just = (uint8_t)sh; Q.last_seq = s1; Q.have_seq = 1; Q.info = w[p + 1];
    if ((w[p + 2] | w[p + 3]) & 0xFFu) Q.data32 = 1;
}

/* ------------------------------------------------------------------ ring */
/* Set time stamps (coordinator 2026-12-15: fw-digi's dt moved with the main loop's timing when t_ms was ms_now() at the poll).
 * t_ms = the moment the set's LAST word arrived, independent of when the main loop looks: at the poll that sees the end, the words
 * already in the next set (CRTB of the running transfer) are converted back to time (96 000 words/s, 125 / 12 us a word) from the
 * free-running microsecond clock; sets without such a measure (the second of an overrun) are the previous end + 50 ms. The us clock
 * is mapped to the ms clock (ms_now, api_time_ms) once at a ms edge (clk_cal), so the stamps carry no ms quantisation jitter either. */
static void clk_cal(void)
{
    uint32_t m0 = ms_now(), m, u, n = 0;
    do { m = ms_now(); u = rt_us_now(); } while (m == m0 && ++n < 2000000u);
    Q.ms_ref = m; Q.us_ref = u; Q.cal = 1;
}
static uint32_t us_to_ms(uint32_t us)
{
    uint32_t d = us - Q.us_ref;
    if (d < 0x80000000u && d >= 1000000000u) { uint32_t k = d / 1000u; Q.us_ref += k * 1000u; Q.ms_ref += k; d -= k * 1000u; }   /* (the us clock wraps in 71 min) */
    return d < 0x80000000u ? Q.ms_ref + d / 1000u : Q.ms_ref - (0u - d + 999u) / 1000u;
}
void delay_us(uint32_t us);                        /* plat.c */
volatile uint32_t iq_test_jitter_us;                /* test hook (fw-digi jitter variant): iq_poll waits 2 .. this many us a pass */
volatile uint32_t iq_test_external;                 /* test hook (fw-digi cw_rows): 1 = the ring is fed by the test (receiver rig), iq_poll leaves it alone */
static void publish_at(uint32_t set, uint32_t t_end_us)
{
    struct o705_iqring *r = ring();
    Q.t_end_us = t_end_us; Q.have_end = 1;
    r->t_ms[set % O705_IQ_SETS] = us_to_ms(t_end_us);
    r->words_total += O705_IQ_SET_WORDS;
    r->head_set = set + 1u;
    if (r->head_set - r->tail_set > HOLD_MAX) {                               /* the consumer is behind: the oldest go */
        uint32_t n = r->head_set - HOLD_MAX - r->tail_set;
        r->tail_set = r->head_set - HOLD_MAX; r->lost_sets += n; Q.ring_lost += n;
    }
    check_set(set);
}
static void publish(uint32_t set) { publish_at(set, Q.have_end ? Q.t_end_us + 50000u : rt_us_now()); }
static void dma_poll(uint32_t now)
{
    uint32_t st = CHSTAT;
    if (st & ST_EN) {
        uint32_t done = Q.g, rs = (done - Q.g_arm) & 1u;                    /* the register set set g runs in */
        if (((st & ST_SR) != 0) == (rs != 0)) { Q.t_seen = now; return; }  /* still set g */
        {   /* the other register set runs: set g is complete (radio: no END here, REN cleared by the hardware) */
            uint32_t crtb = REG32(CHB + 0x20u), us = rt_us_now(), into = crtb <= SET_BYTES ? (SET_BYTES - crtb) / 4u : 0u;   /* words in the next set */
            uint32_t cfg0, k = Q.nev++ % 8u;
            if (rs) N1DA = slot(done + 2u); else N0DA = slot(done + 2u);
            cfg0 = CHCFG;
            CHCFG = cfg0 | CFG_REN;
            if (st & (ST_END | 0x40u)) CHCTRL = 0x60u;                       /* CLREND | CLRTC */
            Q.ev[k].t_ms = now; Q.ev[k].st = st; Q.ev[k].cfg0 = cfg0; Q.ev[k].cfg1 = CHCFG; Q.ev[k].crtb = crtb; Q.ev[k].kind = 1;
            Q.g = done + 1u;
            publish_at(done, us - into * 125u / 12u);
            Q.t_seen = now;
        }
        return;
    }
    /* the channel stopped: after the queued set too (the main loop was away for more than one set), or an error */
    {
        uint32_t gap = now - Q.t_seen, lost = gap / 50u > 2u ? gap / 50u - 2u : 1u, k = Q.nev++ % 8u;
        Q.ev[k].t_ms = now; Q.ev[k].st = st; Q.ev[k].cfg0 = CHCFG; Q.ev[k].cfg1 = gap; Q.ev[k].crtb = REG32(CHB + 0x20u); Q.ev[k].kind = 2;
        CHCTRL = 0x60u;
        if (st & ST_ER) { Q.er++; log_printf("iq: DMA ch 8 error (CHSTAT %08x): armed again", st); }
        else { publish(Q.g); publish(Q.g + 1u); Q.g += 2u; }
        Q.overruns++; Q.dma_lost += lost; ring()->lost_sets += lost;
        SSISRN = 0;                                                          /* receive overflow flag */
        dma_arm(Q.g); CHCTRL = 0x01u;
        Q.t_seen = now; Q.have_seq = 0;
    }
}

/* ------------------------------------------------------------------ stream control */
static int stream_start(const char *why)
{
    int r;
    Q.g = ring()->head_set;
    hw_start();
    if ((r = rx_iq_word(W_OPEN)) != O705_OK) {
        hw_stop(); Q.word_fails++;
        log_printf("iq: 7E 01 02 00 not sent (%d): stream not started (%s)", r, why);
        return r == O705_ESTATE ? O705_ESTATE : O705_EIO;
    }
    ring()->epoch++;
    log_printf("iq: stream mode 2 on DCX_FMT (SSIF3 DMA ch 8, DWL %u) %s, epoch %u", Q.dwl24 ? 24u : 32u, why, ring()->epoch);
    return O705_OK;
}
int iq_open(const struct o705_stream_open *o)
{
    int r;
    if (o->ring_id != O705_RING_IQ || o->format != O705_IQ_FMT_MODE2 || o->rate != O705_IQ_RATE) return O705_EINVAL;
    if (!rx_running()) return O705_ESTATE;
    if (!iq_cap_flags()) return O705_ENOTIMPL;
    if (Q.want) return O705_OK;                                             /* (open already) */
    if (iqw_is_open()) return O705_ESTATE;                                  /* the wide IQ stream (rtcore/iqw.c) has the SSIF clock set-up (and SSIF3 on two lines) */
    if (tx_rx_busy()) return O705_ESTATE;
    ring()->tail_set = ring()->head_set;                                    /* a fresh open: nothing old to read */
    if ((r = stream_start("opened")) != O705_OK) return r;
    Q.want = 1; Q.paused = 0; Q.off_pending = 0; Q.opens++;
    return O705_OK;
}
int iq_is_open(void) { return Q.want; }
int iq_hw_running(void) { return Q.run; }      /* (20261219v12, txa.c: the receive playback shares the SSIF0 pins / clock with this DMA) */
int iq_close(void)
{
    if (!Q.want) return O705_OK;
    Q.want = 0; Q.paused = 0;
    hw_stop();
    if (rx_running()) {
        if (tx_rx_busy() || rx_iq_word(W_OFF) != O705_OK) Q.off_pending = 1;    /* (sent when the receiver has the IF-DSP again) */
    }
    log_printf("iq: stream closed (%u sets, %u lost)", ring()->head_set, ring()->lost_sets);
    return O705_OK;
}
/* rx.c: the receiver was stopped (RX_STOP closes the stream itself; rx_restart keeps it wanted) / started again */
void iq_rx_stopped(void) { hw_stop(); Q.off_pending = 0; Q.resend = 0; }
void iq_rx_started(void)
{
    if (!Q.want) return;
    Q.paused = 0;
    if (!iq_cap_flags()) { Q.want = 0; log_printf("iq: the restarted IF-DSP program offers no IQ stream: closed"); return; }
    Q.restarts++; Q.resend = 1;                     /* (7E 01 + DMA in the next iq_poll: the rest of the start sequence may block for a while) */
}
void iq_poll(void)
{
    uint32_t now;
    if (iq_test_jitter_us) { static uint32_t x = 12345u; x = x * 1103515245u + 12345u; delay_us(2u + (x >> 16) % (iq_test_jitter_us - 1u)); }
    now = ms_now();
    if (Q.off_pending) {
        if (!rx_running()) Q.off_pending = 0;
        else if (!tx_rx_busy() && rx_iq_word(W_OFF) == O705_OK) Q.off_pending = 0;
    }
    if (!Q.want) return;
    if (!rx_running()) { hw_stop(); Q.want = 0; Q.paused = 0; log_printf("iq: receiver off: stream closed"); return; }
    if (tx_rx_busy()) { if (Q.run) { hw_stop(); Q.paused = 1; Q.pauses++; } return; }
    if (Q.paused) { Q.paused = 0; Q.g = ring()->head_set; hw_start(); ring()->epoch++; return; }   /* (the DSP's stream ran on: no word) */
    if (Q.resend) { Q.resend = 0; if (stream_start("re-sent after the receiver start") != O705_OK) Q.want = 0; return; }
    if (!Q.run || iq_test_external) return;
    dma_poll(now);
    if (now - Q.t_snap >= 1000u) {
        uint32_t w = ring()->words_total;
        Q.wps = (uint32_t)((uint64_t)(w - Q.w_snap) * 1000u / (now - Q.t_snap));
        Q.w_snap = w; Q.t_snap = now;
    }
}
void iq_safe(void)                                  /* the fault path: the DMA stopped, nothing else (pins: safe_state) */
{
    if (Q.run) { CHCTRL = 0x02u; SSICRN = 0; }
    Q.run = 0; Q.want = 0; Q.paused = 0; Q.off_pending = 0;
}

/* ------------------------------------------------------------------ `iq stat`: level, DC, tone (Q sign) of the newest set */
extern int rx_pavg_db100(uint32_t f);               /* rx.c: 10 log10 of a positive IEEE float, hundredths of a dB */
static int db100_u64(uint64_t x)                    /* 10 log10(x), hundredths (x > 0) */
{
    int e = 63;
    if (!x) return -99999;
    while (!(x >> e)) e--;
    uint32_t m = e >= 23 ? (uint32_t)(x >> (e - 23)) : (uint32_t)(x << (23 - e));
    return rx_pavg_db100((uint32_t)(e + 127) << 23 | (m & 0x7FFFFFu));
}
static int32_t atan_turn24(int64_t y, int64_t x)    /* atan2 in 2^-24 of a turn (CORDIC, vectoring) */
{
    static const int32_t at[23] = { 2097152, 1238021, 654136, 332050, 166669, 83416, 41718, 20860, 10430, 5215, 2608, 1304, 652, 326,
                                    163, 81, 41, 20, 10, 5, 3, 1, 1 };
    int32_t a = 0;
    while (x > 0x3FFFFFFFll || x < -0x3FFFFFFFll || y > 0x3FFFFFFFll || y < -0x3FFFFFFFll) { x /= 2; y /= 2; }
    while (x && y && x < 0x10000000ll && x > -0x10000000ll && y < 0x10000000ll && y > -0x10000000ll) { x *= 2; y *= 2; }
    if (x < 0) { int64_t t = x; if (y >= 0) { x = y; y = -t; a = 1 << 22; } else { x = -y; y = t; a = -(1 << 22); } }
    for (int i = 0; i < 23; i++) {
        int64_t nx, ny;
        if (y > 0) { nx = x + (y >> i); ny = y - (x >> i); a += at[i]; }
        else       { nx = x - (y >> i); ny = y + (x >> i); a -= at[i]; }
        x = nx; y = ny;
    }
    return a;
}
static int32_t sample(uint32_t w) { return Q.just == 16 ? (int32_t)(w << 8) >> 8 : (int32_t)w >> 8; }   /* 24-bit units */
static int fmt_db(char *o, int cap, int d)
{
    int a = d < 0 ? -d : d;
    return snprintf_(o, cap, "%s%d.%d", d < 0 ? "-" : "", a / 100, a % 100 / 10);
}
static int level_line(char *o, int cap)
{
    const struct o705_iqring *r = ring();
    if (!r->head_set || !Q.lock) return snprintf_(o, cap, "iq: level: no locked set yet");
    const uint32_t *w = O705_IQ_DATA(r, r->head_set - 1u);
    int p = Q.phase, n = 0, ng = 0, tx = 0, settle = 0;
    int64_t si = 0, sq = 0, cr = 0, dt = 0; uint64_t qi = 0, qq = 0; int32_t pk = 0, pi = 0, pq = 0;
    for (int g = p; g + 8 <= (int)O705_IQ_SET_WORDS; g += 8) {
        int32_t q = sample(w[g + 2]), i = sample(w[g + 3]);
        uint32_t fl = (w[g + 1] >> 8) & 0xFFu;
        if (fl & 1u) tx++;
        if (fl & 2u) settle++;
        si += i; sq += q; qi += (uint64_t)((int64_t)i * i); qq += (uint64_t)((int64_t)q * q);
        if (i > pk || -i > pk) pk = i < 0 ? -i : i;
        if (q > pk || -q > pk) pk = q < 0 ? -q : q;
        if (ng) { cr += ((int64_t)pi * q - (int64_t)pq * i) >> 8; dt += ((int64_t)pi * i + (int64_t)pq * q) >> 8; }
        pi = i; pq = q; ng++;
    }
    {
        uint64_t fs2 = (uint64_t)0x7FFFFF * 0x7FFFFF;      /* full scale 2^23 (24-bit units), squared */
        int ri = db100_u64(qi / (uint64_t)ng) - db100_u64(fs2), rq = db100_u64(qq / (uint64_t)ng) - db100_u64(fs2), rp = db100_u64((uint64_t)pk * (uint64_t)pk) - db100_u64(fs2);
        int32_t mi = (int32_t)(si / ng), mq = (int32_t)(sq / ng);
        int dci = mi ? db100_u64((uint64_t)((int64_t)mi * mi)) - db100_u64(fs2) : -99999, dcq = mq ? db100_u64((uint64_t)((int64_t)mq * mq)) - db100_u64(fs2) : -99999;
        int32_t a = atan_turn24(cr, dt), f10 = (int32_t)((int64_t)a * 120000 / (1 << 24));   /* tenths of a Hz at 12 kS/s */
        n += snprintf_(o + n, cap - n, "iq: level (set %u, %d samples): I rms ", r->head_set - 1u, ng);
        n += fmt_db(o + n, cap - n, ri); n += snprintf_(o + n, cap - n, " Q rms "); n += fmt_db(o + n, cap - n, rq);
        n += snprintf_(o + n, cap - n, " peak "); n += fmt_db(o + n, cap - n, rp);
        n += snprintf_(o + n, cap - n, " dBFS, DC I "); n += dci < -9000 ? snprintf_(o + n, cap - n, "0") : fmt_db(o + n, cap - n, dci);
        n += snprintf_(o + n, cap - n, " Q "); n += dcq < -9000 ? snprintf_(o + n, cap - n, "0") : fmt_db(o + n, cap - n, dcq);
        n += snprintf_(o + n, cap - n, " dBFS, tone %s%d.%d Hz (z = I + jQ: + = above the dial), flags TX %d SETTLING %d", f10 < 0 ? "-" : "+",
                       (f10 < 0 ? -f10 : f10) / 10, (f10 < 0 ? -f10 : f10) % 10, tx, settle);
    }
    return n;
}
static const char *just_txt(void)
{
    if (!Q.just) return "? (no lock)";
    if (Q.just == 16) return "RJ24 (A5 in bits 23..16: right-justified 24 bit -> DIGI_DFR_F_RJ24)";
    return Q.data32 ? "LJ32 (A5 in bits 31..24, sample low bytes used: 32-bit data)" : "LJ (A5 in bits 31..24, sample low bytes 0: 24-bit data or quiet)";
}
/* ---- radio diagnosis (coordinator 2026-12-15: lost every 2nd set, no lock, level -200 dBFS on silicon) */
static const uint32_t *newest(uint32_t *set)
{
    const struct o705_iqring *r = ring();
    *set = r->head_set ? r->head_set - 1u : 0u;
    return O705_IQ_DATA(r, *set);
}
static int iq_dump(const char *a, char *o, int cap)
{
    uint32_t nw = 32, from = 0, set, i; const uint32_t *w = newest(&set); int n = 0;
    while (*a == ' ') a++;
    if (*a) { nw = 0; while (*a >= '0' && *a <= '9') nw = nw * 10u + (uint32_t)(*a++ - '0'); if (!nw) nw = 32; if (nw > 96) nw = 96; }
    while (*a == ' ') a++;
    while (*a >= '0' && *a <= '9') from = from * 10u + (uint32_t)(*a++ - '0');
    if (from > O705_IQ_SET_WORDS - nw) from = O705_IQ_SET_WORDS - nw;
    n += snprintf_(o + n, cap - n, "iq: dump set %u (head %u, %s, %s, DSP mode %u), %u words from word %u:", set, ring()->head_set, Q.run ? "DMA running" : "DMA off",
                   HW->name, iq_mode, nw, from);
    for (i = 0; i < nw && n < cap - 12; i++) n += snprintf_(o + n, cap - n, "%s%08x", i % 8 ? " " : "\n  ", w[from + i]);
    n += snprintf_(o + n, cap - n, "\niq: SSIF3 SSICR %08x SSISR %08x SSIFCR %08x SSIFSR %08x | SSIPMD %08x STBCR11 %02x STBCR8 %02x | PMC2 %04x PFC2 %04x PFCE2 %04x PIPC2 %04x PMC7 %04x PFC7 %04x PFCE7 %04x PIPC7 %04x",
                   SSICRN, SSISRN, SSIFCRN, REG32(SSIFN + 0x14u), REG32(SSIPMD_CIM), REG8(STBCR11), REG8(STBCR8), REG16(GPIO_PMC(2)), REG16(GPIO_PFC(2)),
                   REG16(GPIO_PFCE(2)), REG16(GPIO_PIPC(2)), REG16(GPIO_PMC(7)), REG16(GPIO_PFC(7)), REG16(GPIO_PFCE(7)), REG16(GPIO_PIPC(7)));
    n += snprintf_(o + n, cap - n, "\niq: DMA ch8 CHSTAT %08x CHCFG %08x CRSA %08x CRDA %08x CRTB %08x N0DA %08x N1DA %08x DMARS %08x | ring data %08x, g %u g_arm %u",
                   CHSTAT, CHCFG, REG32(CHB + 0x18u), REG32(CHB + 0x1Cu), REG32(CHB + 0x20u), N0DA, N1DA, DMARSN, slot(0), Q.g, Q.g_arm);
    n += snprintf_(o + n, cap - n, "\niq: last DMA ends (kind 1 = one set, CHCFG before / after the REN write; 2 = stopped, CHCFG / gap ms):");
    for (i = Q.nev > 8u ? Q.nev - 8u : 0u; i < Q.nev && n < cap - 80; i++) {
        uint32_t k = i % 8u;
        n += snprintf_(o + n, cap - n, "\n  t %u kind %u CHSTAT %08x %08x %08x CRTB %08x", Q.ev[k].t_ms, Q.ev[k].kind, Q.ev[k].st, Q.ev[k].cfg0, Q.ev[k].cfg1, Q.ev[k].crtb);
    }
    return n;
}
static int iq_raw(char *o, int cap)
{
    uint32_t set, i, j, zero[2] = { 0, 0 }, orw = 0, andw = 0xFFFFFFFFu, distinct = 0, top[5] = { 0, 0, 0, 0, 0 }, bt[16];
    static uint32_t seen[64];                       /* (distinct values among the first 64 different ones met) */
    const uint32_t *w = newest(&set); int n = 0, ns = 0;
    for (i = 0; i < 16; i++) bt[i] = 0;
    for (i = 0; i < O705_IQ_SET_WORDS; i++) {
        uint32_t v = w[i], tb = v >> 24;
        if (!v) zero[i & 1u]++;
        orw |= v; andw &= v;
        top[tb == 0 ? 0 : tb == 0xFFu ? 1 : tb == 0xA5u ? 2 : tb == 0x5Au ? 3 : 4]++;
        for (j = 0; j < 8; j++) { if (v >> (24 + j) & 1u) bt[8 + j]++; if (v >> j & 1u) bt[j]++; }
        for (j = 0; j < (uint32_t)ns && seen[j] != v; j++) { }
        if (j == (uint32_t)ns) { distinct++; if (ns < 64) seen[ns++] = v; }
        if (ns == 64 && j == 64) distinct--;        /* (only the first 64 are told apart: "64+") */
    }
    n += snprintf_(o + n, cap - n, "iq: raw set %u: zero words %u (even slots %u, odd %u) of %u, distinct %u%s, OR %08x AND %08x\n", set, zero[0] + zero[1], zero[0], zero[1],
                   O705_IQ_SET_WORDS, distinct, ns == 64 ? "+" : "", orw, andw);
    n += snprintf_(o + n, cap - n, "iq: raw top byte: 00 %u, FF %u, A5 %u, 5A %u, other %u\niq: raw bits 31..24 set:", top[0], top[1], top[2], top[3], top[4]);
    for (i = 16; i-- > 8;) n += snprintf_(o + n, cap - n, " %u", bt[i]);
    n += snprintf_(o + n, cap - n, "; bits 7..0 set:");
    for (i = 8; i-- > 0;) n += snprintf_(o + n, cap - n, " %u", bt[i]);
    return n;
}
int iq_console(const char *args, char *o, int cap)
{
    const struct o705_iqring *r = ring();
    int n = 0;
    while (*args == ' ') args++;
    if (!strncmp(args, "dwl", 3)) {
        const char *a = args + 3; while (*a == ' ') a++;
        if (!strcmp(a, "24") || !strcmp(a, "32")) {
            Q.dwl24 = a[0] == '2';
            if (Q.run) { hw_stop(); Q.g = ring()->head_set; hw_start(); ring()->epoch++; }
        }
        return snprintf_(o, cap, "iq: SSIF3 data word length %u bit (SSICR %08x)%s", Q.dwl24 ? 24u : 32u, cr_run(), Q.run ? ", restarted" : "");
    }
    if (!strcmp(args, "on")) {
        struct o705_stream_open so = { O705_STREAM_IQ, O705_RING_IQ, O705_IQ_FMT_MODE2, 0, O705_IQ_RATE };
        int st = iq_open(&so);
        return snprintf_(o, cap, "iq: open: %s", st == O705_OK ? "OK" : st == O705_ESTATE ? "refused: receiver off or transmit holds the IF-DSP" :
                         st == O705_ENOTIMPL ? "refused: IF-DSP has no IQ stream (7E 00 gave no cc bit 2)" : "FAILED (7E 01 not taken)");
    }
    if (!strcmp(args, "off")) { iq_close(); return snprintf_(o, cap, "iq: closed"); }
    if (!strncmp(args, "dump", 4)) return iq_dump(args + 4, o, cap);
    if (!strncmp(args, "src", 3) || !strncmp(args, "mode", 4)) {       /* diagnosis: another DSP stream / CPU path, restarted with 7E 01 */
        const char *a = args + (args[0] == 's' ? 3 : 4); int was = Q.want;
        while (*a == ' ') a++;
        if (args[0] == 's') { if (!strcmp(a, "fmt") || !strcmp(a, "lan")) { if (was) iq_close(); src_sel = a[0] == 'l'; } }
        else if (a[0] >= '1' && a[0] <= '3' && !a[1]) { if (was) iq_close(); iq_mode = (uint8_t)(a[0] - '0'); }
        if (was && !Q.want) { struct o705_stream_open so = { O705_STREAM_IQ, O705_RING_IQ, O705_IQ_FMT_MODE2, 0, O705_IQ_RATE }; (void)iq_open(&so); }
        return snprintf_(o, cap, "iq: source %s, DSP mode %u (word %08x)%s%s", HW->name, iq_mode, W_OPEN, iq_mode != 2 ? " - DIAGNOSIS ONLY: the ring is not mode 2" : "",
                         Q.want ? ", stream reopened" : "");
    }
    if (!strcmp(args, "raw")) return iq_raw(o, cap);
    if (*args && strcmp(args, "stat")) return snprintf_(o, cap, "iq: usage: iq [stat] | on | off | dwl 24|32 | dump [n [from]] | raw | src fmt|lan | mode 1|2|3");
    {
        int c = rx_caps_bits();
        n += snprintf_(o + n, cap - n, "iq: stream %s, mode 2 on DCX_FMT, SSIF3 DWL %u (SSICR %08x), caps %s%04x (IQ %s)\n",
                       Q.want ? (Q.paused ? "OPEN, paused (transmit holds the IF-DSP)" : "OPEN") : "closed", Q.dwl24 ? 24u : 32u, cr_run(),
                       c < 0 ? "none " : "", c < 0 ? 0u : (unsigned)c, iq_cap_flags() ? "yes" : "no");
        n += snprintf_(o + n, cap - n, "iq: words/s %u, sets %u (tail %u), lost %u (DMA overruns %u = %u sets, ring overwrites %u), epoch %u, opens %u restarts %u pauses %u\n",
                       Q.run ? Q.wps : 0u, r->head_set, r->tail_set, r->lost_sets, Q.overruns, Q.dma_lost, Q.ring_lost, r->epoch, Q.opens, Q.restarts, Q.pauses);
        n += snprintf_(o + n, cap - n, "iq: lock %s (phase %u, seq %u, INFO %08x), seq gaps %u (%u groups), relocks %u, sets without lock %u of %u, justification %s",
                       Q.lock ? "YES" : "no", Q.phase, Q.last_seq, Q.info, Q.seq_gaps, Q.groups_lost, Q.relocks, Q.nolock_sets, Q.sets_checked, just_txt());
        if (Q.sr_mism || Q.er || Q.word_fails) n += snprintf_(o + n, cap - n, ", DMA SR mismatches %u errors %u, 7E words not taken %u", Q.sr_mism, Q.er, Q.word_fails);
        n += snprintf_(o + n, cap - n, "\n");
        n += level_line(o + n, cap - n);
    }
    return n;
}
