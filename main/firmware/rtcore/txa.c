/* open705 product firmware - the TRANSMIT SAMPLE STREAM (API 0.9 + 20261218, docs/API.md 22; o705api.h struct o705_txaring). GPL-3.
 *
 * The application writes int16 samples into the ring at O705_TXA_AREA (STREAM_OPEN kind TX_AUDIO); while the transmitter is keyed in
 * a voice mode with the stream open, this file sends them to the IF-DSP over DCR_PLAY (SSIF0 transmit, DMA channel 4, 48 kHz frames
 * of two 32-bit words; P2_11 = SSITxD0; the same set-up main/diag/m_txmod.c drives in the diagnostics: the aud.c calls, ping-pong
 * register sets, DCX_REC received on channel 3 and dropped because SSIF0 runs both directions):
 *   O705_TXA_FMT_AUDIO   frame word 0 (L) = sample << 16, word 1 = 0; the IF-DSP source 7E 02 01 00 (dsp/CONTRACT.md 7: "DCR_PLAY L is
 *                        the AUDIO of the normal modulator of the selected mode; 1.0 = full drive")
 *   O705_TXA_FMT_FMFREQ  phase += f x 2^32 / 48000 a frame; L = Q = A sin(phase), R = I = A cos(phase), A = 0.37733 (the IF-DSP's FM
 *                        carrier, tx.inc "FM = 0.37733 exp(j phi)") in Q31; the source 7E 02 02 00 (baseband IQ: limiter + RF ramp only)
 * Rates under 48 kS/s: linear interpolation. Underrun: silence (AUDIO 0, FMFREQ 0 Hz), counted; empty + eos: txa_done() -> tx.c
 * un-keys. tx.c calls txa_key(1) after the key words (state 3) and txa_key(0) first thing in the un-key; the IQ stream's SSIF3 (which
 * takes its clocks from the SSIF0 pins) is paused by iq.c while the transmitter holds the IF-DSP - iq_poll() is called here first so
 * that the pause has happened before SSIF0 is reconfigured; iq.c sets the pins up again when it resumes after the un-key.
 *
 * 20261219v12, RECEIVE PLAYBACK (rtcore/apath.c apath_rx_play; IF-DSP 27A word 7E 0D, dsp/CONTRACT.md 7.2): SSIF0 transmit also in
 * receive, PSETF frames (50 ms) a register set filled by apath_rx_fill (L = sample << 16, R = 0). The IQ stream may run meanwhile
 * (FreeDV's receiver reads it): its SSIF3 takes BCLK / FRM from the SSIF0 pins and needs the SSIF0 module clock, so while iq.c's
 * DMA runs the playback starts and stops ONLY SSIF0's own registers, P2_10 / P2_11 and DMA channels 3 / 4 (no SCUX reset, no
 * SSIPMD write, P2_8 / P2_9 and the clock left as iq.c set them); iq.c in turn leaves them on while the playback runs
 * (txa_play_running). A key-up stops the playback first (txa_key(1)): the transmitter's stream owns SSIF0 while keyed.
 * Integer only (this is soft-float RT-core code). */
/* 20261225 (GitHub issue 7, rtcore/rec.c): the RECORDER takes DCX_REC from SSIF0 too (txa_cap): in receive the playback's link runs
 * for it alone (DCR_PLAY zeros, 7E 0D bit 0 off: the IF-DSP does not read it), and while keyed without a transmit stream SSIF0 runs
 * "capture only" (T.capo: zeros on DCR_PLAY - the microphone mix adds DCR_PLAY R x word 58 byte 1 = 0; the IF-DSP's source stays the
 * microphone, txa_src_word 0); a stream opened during it (FreeDV joining) takes the running link over without a restart. Every
 * finished DCX_REC set goes to rec_feed (receive / keyed). */
#include "rt.h"
#include "mstamp.h"                     /* 20261225: ms_stamp_of (no timestamp in the future) */
#include "api.h"
#include "tx.h"
void apath_mic_set(const uint32_t *frames, uint32_t n);        /* apath.c: the DCX_REC frames of a finished set */
void rec_feed(const uint32_t *f, uint32_t n, int tx);          /* rec.c: the recorder */
static uint8_t cap_want;                                        /* rec.c wants DCX_REC (txa_cap) */
int txa_rxlink_on(void);
static void rxlink_stop(void);

/* main/probes/audio_common/aud.c (linked through main/drivers/dsp_aud_inc.c; its header is the probes' environment, so declared here) */
int  aud_ssif_start(int src, int tx);
void aud_ssif_stop(int src, int tx);
void aud_dma_rx_arm(int src, uint32_t dst, uint32_t bytes);
void aud_dma_tx_arm(uint32_t srcbuf, uint32_t bytes);
void aud_dma_stop(int ch);
void iq_poll(void);
#define AUD_SRC_REC 0
#define CH_RX 3
#define CH_TX 4
#define DMAC_CH(n) (0xE8200000u + 0x40u * (n))
#define DM_N1SA 0x0Cu
#define DM_N1DA 0x10u
#define DM_CHSTAT 0x24u
#define DM_CHCTRL 0x28u
#define DM_CHCFG 0x2Cu
#define ST_EN 0x01u
#define ST_ENDTC 0x60u
#define ST_SR 0x80u

#define SETF 4800u                                  /* frames a DMA register set: 100 ms */
#define RING_SEC __attribute__((section(".rings"), aligned(32)))
static uint32_t txb[2][SETF * 2u] RING_SEC;         /* DCR_PLAY register sets (uncached: .rings) */
static uint32_t rxb[2][SETF * 2u] RING_SEC;         /* DCX_REC, both register sets (R slot = the microphone for apath_mic_read when the IF-DSP puts it there) */
static const int16_t sin_q[257] = {                 /* sin(2 pi i / 256) x 32767, i = 0 .. 256 */
#include "txa_sin.inc"
};
static struct {
    uint8_t open, fmt, on, done, div, capo;          /* capo: keyed, SSIF0 for the recorder only (no stream) */
    uint32_t rate;
    uint32_t ph;                                    /* FM phase */
    int32_t s0, s1; uint32_t sub;                   /* interpolation: the two samples, the frame within */
    uint32_t sets, restarts, t_alive, opens, keys, under_run;
    uint8_t last_rx, last_tx, dmark, auto_close;     /* auto_close: opened by apath_tx_write: closed again at the un-key */
    uint32_t d0;                                    /* sets filled when the end was reached */
} T;
static struct o705_txaring *ring(void) { return (struct o705_txaring *)O705_TXA_AREA; }
static int32_t isin(uint32_t ph) { uint32_t i = ph >> 24, f = (ph >> 16) & 0xFFu; return sin_q[i] + (((int32_t)sin_q[i + 1] - sin_q[i]) * (int32_t)f >> 8); }

int txa_open(const struct o705_stream_open *o)
{
    struct o705_txaring *r = ring();
    int keep = (o->rsv & 1u) && T.open && o->format == T.fmt && o->rate == T.rate;
    if (o->ring_id != O705_RING_TXA || (o->format != O705_TXA_FMT_AUDIO && o->format != O705_TXA_FMT_FMFREQ)) return O705_EINVAL;
    if (o->rate != 8000u && o->rate != 12000u && o->rate != 16000u && o->rate != 24000u && o->rate != 48000u) return O705_EINVAL;
    if (T.on) return O705_ESTATE;
    T.open = 1; T.fmt = o->format; T.rate = o->rate; T.div = (uint8_t)(48000u / o->rate); T.opens++;
    r->magic = O705_TXA_MAGIC; r->fmt = o->format; r->rate = o->rate; r->n = O705_TXA_SAMPLES;
    if (!keep) { r->head = r->tail = 0; r->eos = 0; r->played = 0; r->underruns = 0; }
    r->keyed = 0;
    log_printf("txa: transmit stream open: %s, %u S/s (the next key-ups take their modulation from it)", o->format == O705_TXA_FMT_AUDIO ? "audio" : "FM frequency", o->rate);
    return O705_OK;
}
int txa_close(void)
{
    if (T.on) return O705_ESTATE;                   /* (the stream of a keyed transmission ends with its un-key) */
    if (T.open) log_printf("txa: transmit stream closed (%u samples played, %u underruns)", ring()->played, ring()->underruns);
    T.open = 0; ring()->keyed = 0;
    return O705_OK;
}
int txa_is_open(void) { return T.open; }
int txa_streaming(void) { return T.on; }
int txa_open_auto(int fmt, int rate)        /* apath.c: the stream opened for a transmission already keyed (closed at its un-key) */
{
    struct o705_stream_open o = { O705_STREAM_TX_AUDIO, O705_RING_TXA, (uint8_t)fmt, 0, (uint32_t)rate };
    int r;
    if (T.open && T.fmt == fmt && T.rate == (uint32_t)rate) return O705_OK;
    if ((r = txa_open(&o)) == O705_OK) T.auto_close = 1;
    return r;
}
uint32_t txa_src_word(int fm)                       /* the IF-DSP transmit source for a key-up (0 = the microphone mix: no stream) */
{
    if (!T.open) return 0;
    if (T.fmt == O705_TXA_FMT_FMFREQ) return fm ? 0x7E020200u : 0xFFFFFFFFu;    /* (FMFREQ outside FM: refused) */
    return 0x7E020100u;
}
/* the next sample at 48 kS/s (interpolated), from the ring; 1 = a real one, 0 = silence (underrun / end) */
static int next(int32_t *v)
{
    struct o705_txaring *r = ring();
    int real = 1;
    if (T.sub == 0) {
        T.s0 = T.s1;
        if (r->tail != r->head) { T.s1 = O705_TXA_DATA(r)[r->tail % O705_TXA_SAMPLES]; r->tail = r->tail + 1u; r->played = r->played + 1u; }
        else { T.s1 = 0; real = 0; if (r->eos) T.done = 1; else { r->underruns = r->underruns + 1u; T.under_run++; } }
    }
    *v = T.s0 + (T.s1 - T.s0) * (int32_t)T.sub / (int32_t)T.div;
    if (++T.sub >= T.div) T.sub = 0;
    return real;
}
static void fill(int h)
{
    uint32_t *b = txb[h];
    if (T.capo) { memset(b, 0, sizeof txb[0]); return; }   /* (the recorder alone: silence on DCR_PLAY) */
    for (uint32_t k = 0; k < SETF; k++) {
        int32_t v;
        next(&v);
        if (T.done) v = 0;
        if (T.fmt == O705_TXA_FMT_AUDIO) { b[2u * k] = (uint32_t)(v << 16); b[2u * k + 1u] = 0; }
        else {
            /* phase step = f x 2^32 / 48000 = f x 89478.4853 */
            T.ph += (uint32_t)(v * 89478 + (v * 497) / 1024);
            b[2u * k] = (uint32_t)(isin(T.ph) * 24729);                    /* Q = A sin: Q15 x Q16 (0.37733) = Q31 */
            b[2u * k + 1u] = (uint32_t)(isin(T.ph + 0x40000000u) * 24729); /* I = A cos */
        }
    }
}
static int pump1(int ch, uint8_t *last)
{
    uint32_t b = DMAC_CH(ch), st = REG32(b + DM_CHSTAT);
    int done;
    if (!(st & ST_ENDTC)) return (st & ST_EN) ? -1 : -2;
    done = (st & ST_SR) ? 0 : 1;
    REG32(b + DM_CHCTRL) = 0x60u;
    REG32(b + DM_CHCFG) = REG32(b + DM_CHCFG) | 0x41000000u;
    *last = (uint8_t)done;
    return done;
}
static void hw_stop(void)
{
    aud_dma_stop(CH_TX); aud_dma_stop(CH_RX);
    aud_ssif_stop(AUD_SRC_REC, 1);                  /* transmitter off, P2_8..P2_11 inputs, the module clock off */
}
static int hw_start(void)
{
    fill(0); fill(1);
    aud_dma_rx_arm(AUD_SRC_REC, (uint32_t)rxb[0], SETF * 8u);
    aud_dma_tx_arm((uint32_t)txb[0], SETF * 8u);
    REG32(DMAC_CH(CH_RX) + DM_N1DA) = (uint32_t)rxb[1];
    REG32(DMAC_CH(CH_RX) + DM_CHCFG) = 0x61122263u;         /* the stock ping-pong (REN | RSW) */
    REG32(DMAC_CH(CH_TX) + DM_N1SA) = (uint32_t)txb[1];
    REG32(DMAC_CH(CH_TX) + DM_CHCFG) = 0x6122226Cu;
    if (aud_ssif_start(AUD_SRC_REC, 1)) { hw_stop(); return -1; }
    T.t_alive = ms_now();
    return 0;
}
void txa_key(int on)
{
    struct o705_txaring *r = ring();
    if (on) {
        if (txa_play_running()) txa_play_stop();       /* (20261219v12) the receive playback gives SSIF0 to the transmitter first */
        if (txa_rxlink_on()) rxlink_stop();             /* (issue 7) and the recorder's receive link */
        if (T.on || (T.capo && !T.open)) return;
        if (T.capo) {                                   /* (issue 7) a stream joins the recorder's running link: no restart */
            T.ph = 0; T.s0 = T.s1 = 0; T.sub = 0; T.done = 0; T.dmark = 0; T.keys++; T.capo = 0;
            T.on = 1; r->keyed = 1;
            log_printf("txa: streaming to the IF-DSP on the recorder's link (%u S/s)", T.rate);
            return;
        }
        if (!T.open && !cap_want) return;
        iq_poll();                                  /* (tx_rx_busy() is 1 now: the IQ stream's SSIF3 / DMA are paused first) */
        T.ph = 0; T.s0 = T.s1 = 0; T.sub = 0; T.done = 0; T.dmark = 0; T.sets = 0;
        if (T.open) T.keys++; else T.capo = 1;
        if (hw_start()) { T.capo = 0; log_printf("txa: DCR_PLAY did not start (no frame clock from the IF-DSP): transmitting without the stream"); return; }
        if (T.capo) { log_printf("txa: DCX_REC received while keyed (the recorder)"); return; }
        T.on = 1; r->keyed = 1;
        log_printf("txa: streaming to the IF-DSP (%s, %u S/s, %u samples waiting)", T.fmt == O705_TXA_FMT_AUDIO ? "audio" : "FM frequency", T.rate, r->head - r->tail);
    } else {
        apath_key_end();                            /* (20261219v12) every un-key: the microphone tap's word is cleared after it */
        if (T.capo) { T.capo = 0; hw_stop(); }
        if (!T.on) return;
        T.on = 0; r->keyed = 0;
        hw_stop();
        if (T.auto_close) { T.auto_close = 0; T.open = 0; }          /* (apath: the next microphone key-up is the microphone again) */
        log_printf("txa: stream stopped: %u samples played, %u underruns, %u sets, %u restarts", r->played, r->underruns, T.sets, T.restarts);
    }
}
/* (issue 7) tx.c at the modulation-on word of a key-up WITHOUT the CPU's stream: the recorder's capture-only link (nothing without it) */
void txa_key_cap(void) { if (cap_want && !T.open) txa_key(1); }
/* ---- 20261219v12: receive playback (head of this file) ---------------------------------------------------------------------- */
#define PSETF 2400u                                 /* frames a register set in receive playback: 50 ms */
int iq_hw_running(void);                            /* iq.c: its SSIF3 DMA runs (it owns P2_8 / P2_9, the SSIF0 clock, SCUX) */
static struct { uint8_t on, play, light, last_rx, last_tx; uint32_t t_alive, sets, starts, restarts, fails, t_fail; } PL;   /* (issue 7) on = SSIF0 runs in receive, play = for the playback (else the recorder alone) */
#define SSIF0_CR    REG32(0xE820B000u)
#define SSIF0_SR    REG32(0xE820B004u)
#define SSIF0_FCR   REG32(0xE820B010u)
#define SSIF0_TDR   0xE820B018u
#define P2_D0       0x0C00u                         /* P2_10 SSIRxD0 (DCX_REC), P2_11 SSITxD0 (DCR_PLAY): 4th alternative */
static void prmw16(uint32_t a, uint16_t clr, uint16_t set) { REG16(a) = (uint16_t)((REG16(a) & ~clr) | set); }
static int frm_wait(int level)                      /* P2_9 = FRM (the IF-DSP's frame clock); bounded 2 ms */
{
    uint32_t t0 = rt_us_now();
    while (((REG16(GPIO_PPR(2)) >> 9) & 1u) != (unsigned)level) if (rt_us_now() - t0 > 2000u) return -1;
    return 0;
}
static void pfill(int h) { if (PL.play) apath_rx_fill(txb[h], PSETF); else memset(txb[h], 0, PSETF * 8u); }   /* (issue 7: the recorder's link alone: zeros) */
static void play_hw_stop(void)
{
    aud_dma_stop(CH_TX); aud_dma_stop(CH_RX);
    if (!iq_hw_running()) { aud_ssif_stop(AUD_SRC_REC, 1); return; }   /* (the IQ stream running now - started before or after us - keeps its pins / clocks) */
    SSIF0_FCR = 0xC0u; SSIF0_CR = 0x022B0030u;      /* SSIF0 alone off (stock FUN_200ff430's values); the clock pins stay iq.c's */
    prmw16(GPIO_PM(2), 0, 0x0800u);                 /* P2_11 an input first, then both data pins back to port mode */
    prmw16(GPIO_PMC(2), P2_D0, 0); prmw16(GPIO_PIPC(2), P2_D0, 0);
}
static int play_hw_start(void)
{
    pfill(0); pfill(1);
    aud_dma_rx_arm(AUD_SRC_REC, (uint32_t)rxb[0], PSETF * 8u);   /* (DCX_REC: SSIF0 receives with the transmitter; dropped) */
    aud_dma_tx_arm((uint32_t)txb[0], PSETF * 8u);
    REG32(DMAC_CH(CH_RX) + DM_N1DA) = (uint32_t)rxb[1];
    REG32(DMAC_CH(CH_RX) + DM_CHCFG) = 0x61122263u;
    REG32(DMAC_CH(CH_TX) + DM_N1SA) = (uint32_t)txb[1];
    REG32(DMAC_CH(CH_TX) + DM_CHCFG) = 0x6122226Cu;
    PL.light = (uint8_t)(iq_hw_running() != 0);
    if (!PL.light) { if (aud_ssif_start(AUD_SRC_REC, 1)) { play_hw_stop(); return -1; } }
    else {                                          /* the IQ stream runs: SSIF0's own registers and data pins only */
        prmw16(GPIO_PBDC(2), P2_D0, 0); prmw16(GPIO_PFC(2), 0, P2_D0); prmw16(GPIO_PFCE(2), 0, P2_D0); prmw16(GPIO_PFCAE(2), P2_D0, 0);
        prmw16(GPIO_PIPC(2), 0, 0x0400u); prmw16(GPIO_PMC(2), 0, P2_D0); prmw16(GPIO_PM(2), 0x0800u, 0);
        SSIF0_CR = 0x002B0030u; SSIF0_FCR = 0xC3u; SSIF0_SR = 0;
        SSIF0_FCR = 0xCCu; SSIF0_CR = 0x3C2B0033u; REG32(SSIF0_TDR) = 0;
        for (int i = 0; i < 5; i++) if (frm_wait(0) || frm_wait(1)) { play_hw_stop(); return -1; }
        REG32(DMAC_CH(CH_RX) + DM_CHCTRL) = 0x01u;  /* SETEN, the order of aud_ssif_start */
        REG32(DMAC_CH(CH_TX) + DM_CHCTRL) = 0x01u;
    }
    PL.t_alive = ms_now();
    return 0;
}
int txa_play_running(void) { return PL.on && PL.play; }
int txa_rxlink_on(void) { return PL.on; }          /* (issue 7) SSIF0 runs in receive (the playback and / or the recorder): iq.c keeps its clock */
static int rxlink_start(void)
{
    if (PL.on) return 0;
    if (T.on || T.capo || tx_rx_busy()) return -1;  /* (the transmitter owns SSIF0) */
    if (play_hw_start()) { PL.fails++; PL.t_fail = ms_stamp_of(ms_now()); return -1; }
    PL.on = 1; PL.sets = 0; PL.starts++; PL.t_fail = 0;
    return 0;
}
static void rxlink_stop(void) { if (!PL.on) return; PL.on = 0; PL.play = 0; play_hw_stop(); }
int txa_play_start(void)
{
    if (PL.play) return 0;
    if (rxlink_start()) return -1;
    PL.play = 1;
    log_printf("txa: receive playback on DCR_PLAY (%s)", PL.light ? "beside the IQ stream: SSIF0 alone" : "SSIF0 with its pins");
    return 0;
}
void txa_play_stop(void)
{
    if (!PL.play) return;
    PL.play = 0;
    if (!cap_want) rxlink_stop();                   /* (issue 7: the recorder keeps the link) */
    log_printf("txa: receive playback stopped (%u sets, %u restarts)", PL.sets, PL.restarts);
}
/* (issue 7, rtcore/rec.c every pass) the recorder wants DCX_REC: in receive the link starts now (a failed start again after 500 ms);
 * keyed, txa_key starts the capture with the key-up */
void txa_cap(int on)
{
    cap_want = (uint8_t)(on != 0);
    if (!on) { if (PL.on && !PL.play) rxlink_stop(); return; }
    if (!PL.on && !T.on && !T.capo && !tx_rx_busy() && rx_running() && (!PL.t_fail || ms_now() - PL.t_fail > 500u)) {
        if (!rxlink_start()) log_printf("txa: DCX_REC received in receive (the recorder; %s)", PL.light ? "beside the IQ stream" : "SSIF0 with its pins");
    }
}
static void play_pump(void)
{
    int h, lost = 0;
    if ((h = pump1(CH_RX, &PL.last_rx)) >= 0) { PL.t_alive = ms_now(); rec_feed(rxb[h], PSETF, 0); }
    else if (h == -2 || ms_now() - PL.t_alive > 300u) lost = 1;
    if (!lost) {
        h = pump1(CH_TX, &PL.last_tx);
        if (h >= 0) { pfill(h); PL.sets++; }
        else if (h == -2) lost = 1;
    }
    if (lost) {
        play_hw_stop(); PL.restarts++;
        if (PL.restarts < 1000u && !play_hw_start()) return;
        PL.on = 0; PL.play = 0; PL.t_fail = ms_stamp_of(ms_now());
        log_printf("txa: receive playback: DCR_PLAY stopped and could not be restarted");
    }
}
int txa_done(void) { if (T.done && !T.dmark) { T.dmark = 1; T.d0 = T.sets; } return T.on && T.dmark && T.sets >= T.d0 + 2u; }   /* the end reached the wire: the two sets after it played */
#include "apath.h"
/* apath.h (FreeDV) is called by code merged later and by the emulator tests: kept by the linker (--gc-sections) through this table */
void *volatile const txa_apath_entries[] = { (void *)apath_tx_write, (void *)apath_tx_space, (void *)apath_mic_read, (void *)apath_rx_play, (void *)apath_rx_mute, (void *)apath_mic_ok, (void *)apath_cap_reset };
void txa_pump(void)
{
    int h, lost = 0;
    if (!T.on && !T.capo) { (void)txa_apath_entries[0]; if (PL.on) play_pump(); return; }   /* (20261219v12) the receive playback between transmissions */
    if ((h = pump1(CH_RX, &T.last_rx)) >= 0) { T.t_alive = ms_now(); if (T.on) apath_mic_set(rxb[h], SETF); rec_feed(rxb[h], SETF, 1); }
    else if (h == -2 || ms_now() - T.t_alive > 300u) lost = 1;
    if (!lost) {
        h = pump1(CH_TX, &T.last_tx);
        if (h >= 0) { fill(h); T.sets++; if (T.on) ring()->sets = T.sets; }
        else if (h == -2) lost = 1;
    }
    if (lost) {                                     /* a set missed or the clocks went: the channel stopped by itself */
        hw_stop(); T.restarts++; ring()->restarts = T.restarts;
        if (T.restarts < 20u && !hw_start()) return;
        if (T.capo) { T.capo = 0; log_printf("txa: DCX_REC while keyed stopped (the recorder misses the rest of this transmission)"); return; }
        T.on = 0; ring()->keyed = 0; T.done = 1;
        log_printf("txa: DCR_PLAY stopped and could not be restarted: the stream ends");
    }
}
int txa_describe(char *o, int cap)
{
    struct o705_txaring *r = ring();
    return snprintf_(o, cap, "txa: %s fmt %u rate %u, %s, head %u tail %u eos %u played %u underruns %u sets %u restarts %u keys %u",
                     T.open ? "open" : "closed", T.fmt, T.rate, T.on ? "STREAMING" : "idle", r->head, r->tail, r->eos, r->played, r->underruns, T.sets, T.restarts, T.keys);
}
