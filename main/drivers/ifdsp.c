/* open705 driver - the IF-DSP command link in receive (ifdsp.h). Moved from main/diag/m_ifdsp.c (milestone M1.2,
 * docs/M1_SPLIT_PLAN.md 3) unchanged: m_gap / m_xfer, put() with the 08M word-resend insurance, the reply handler (meter,
 * scope frames), identity, the 7E 00 capability query, the PLL-lock wait and lock watch, the "still running" check.
 * Protocol, sources and confidence of every word: main/diag/M_IFDSP.md.
 *
 * Receive only: ifd_put() is the one function that transmits a command word, and it sends nothing that the owner's guard
 * (ifd_open; diag: mif_allowed - no transmit bit, no keying, no TX audio, no change of the FPGA's boot-select field) does
 * not pass. The capability query `7E 00 00 00` alone goes straight to RSPI3, and only to our own program (mb_dsp_src). */
#include "diag.h"
#include "probe.h"
#include "rails.h"
#include "dsplink.h"
#include "dspfpga.h"                        /* mb_dsp_src(): the IF-DSP program is ours, from the card */
#include "ifdsp.h"

/* ---- RSPI3, as main/probes/audio_common/dsplink.c sets it up (dl_init); its word transfer is static there */
#define M_RSPI3    0xE800E000u
#define M_SPCR     REG8(M_RSPI3 + 0x00)
#define M_SPDR     REG8(M_RSPI3 + 0x04)
#define M_SPBFCR   REG8(M_RSPI3 + 0x20)
#define M_SPBFDR   REG16(M_RSPI3 + 0x22)
#define M_US(n)    ((n) * 384u)
#define LOCK_MS    300u                     /* longest wait for lock after tuning (as the transmit module) */
#define UNLK_MS    3u                       /* stock: UNLK low for about 3 ms = unlocked */

struct ifd_link ifd;
static int (*guard)(uint32_t w);
static void (*on_refused)(uint32_t w);

void ifd_open(int (*allowed)(uint32_t w), void (*refused)(uint32_t w))
{
    guard = allowed; on_refused = refused;
    memset(&ifd.m, 0, sizeof ifd.m);
    ifd.unlk_low = 0;
    ifd.sent = ifd.refused = 0; ifd.nlog = 0;
}
void ifd_log_clear(void) { ifd.nlog = 0; }

int ifd_alive(void)                         /* another test (group dsp) resets FPGA and DSP: the receiver is gone then */
{
    return rails_pwrs_is_on() && !(REG16(GPIO_PM(7)) & 0x0020u) && (REG16(GPIO_P(7)) & 0x0020u)    /* DRESD driven high */
        && (REG16(GPIO_P(2)) & 0x0004u) && (REG16(GPIO_PMC(3)) & 0x000Fu) == 0x000Fu;              /* nCONFIG high, RSPI3 pins */
}

static void m_gap(uint32_t us) { uint32_t t0 = pr_cycles(); while (pr_cycles() - t0 < M_US(us)) { } }
static int m_xfer(uint32_t tx)
{
    uint32_t t0;
    M_SPCR = 0x48;
    M_SPDR = (uint8_t)(tx >> 24); M_SPDR = (uint8_t)(tx >> 16); M_SPDR = (uint8_t)(tx >> 8); M_SPDR = (uint8_t)tx;
    t0 = pr_cycles();
    while ((M_SPBFDR & 0x3Fu) < 4u)
        if (pr_cycles() - t0 > M_US(2000)) { M_SPCR = 0x08; M_SPBFCR = 0xF2; M_SPBFCR = 0x32; return 0; }
    for (int i = 0; i < 4; i++) (void)M_SPDR;
    M_SPCR = 0x08;
    return 1;
}
/* ---- panorama frames of OUR IF-DSP program (docs/UI_DESIGN.md 4; ICOM's program has no such frames: the caller only switches
 * the scope on with an own program). Command `6C rr ss aa` (rate 0 off / 1 10 / 2 20 / 3 30 frames a second, span code 0..3 =
 * 48 / 24 / 12 / 6 kHz, 4..8 = 100 / 250 / 500 kHz / 1 / 2 MHz (FPGA OWN15 + IF-DSP 22A/B; above 25 MHz the IF window is ~1 MHz,
 * SM p76: the UI limits the span there to 250 kHz), average 0..8). Reply class C: header `Cs qq nn ff` (s span code, qq sequence, nn = 60 bin words,
 * ff flags: bit 0 ADC overload, bit 1 averaging), then nn words of 4 bins (8 bit, (dBFS + 160) x 2), MSB first = lower
 * frequency; bin 120 = the dial frequency. Each data word is read as soon as HSK0 rises (500 us bound). */
static struct { uint8_t bins[IFD_SCOPE_BINS], fresh, span, flags; uint32_t seq, frames, bad, pads; } SC;
static void reply(uint32_t v);
uint32_t mif_scope_pad_words;               /* pad words read after frames (21C / 21D: 2 a frame; tests) */
static int scope_word(uint32_t *w)
{
    uint32_t t0 = pr_cycles();
    while (!dl_hsk0()) if (pr_cycles() - t0 > M_US(500)) return 0;
    return dl_poll(w) == DL_OK;
}
static void scope_frame(uint32_t h)
{
    unsigned n = (h >> 8) & 0xFFu;
    uint8_t b[IFD_SCOPE_BINS];
    if (n != IFD_SCOPE_BINS / 4u) { SC.bad++; return; }
    for (unsigned k = 0; k < n; k++) {
        uint32_t w;
        if (!scope_word(&w)) { SC.bad++; return; }
        if ((k & 7u) == 7u) bg_poll();              /* (the knobs are sampled there: a frame takes some ms) */
        b[4 * k] = (uint8_t)(w >> 24); b[4 * k + 1] = (uint8_t)(w >> 16); b[4 * k + 2] = (uint8_t)(w >> 8); b[4 * k + 3] = (uint8_t)w;
    }
    memcpy(SC.bins, b, sizeof b);
    SC.span = (uint8_t)((h >> 24) & 0x0Fu); SC.seq = (h >> 16) & 0xFFu; SC.flags = (uint8_t)h; SC.frames++; SC.fresh = 1;
    /* 21C / 21D: 8 pad bytes after the 61 words, and the DSP holds the link (HSK0 high) until they are clocked out: read up to
     * two more words while HSK0 stays high (100 us each); a real reply word there (class 1 / 9 / C) is handled, the rest dropped.
     * 21A / 21B send no pad: HSK0 falls, nothing is read. */
    for (int k = 0; k < 2; k++) {
        uint32_t t0 = pr_cycles(), w;
        while (!dl_hsk0()) if (pr_cycles() - t0 > M_US(100)) return;
        if (dl_poll(&w) != DL_OK) return;
        if ((w >> 28) == 1u || (w >> 28) == 9u || (w >> 28) == 0xCu) { reply(w); return; }
        SC.pads++; mif_scope_pad_words++;
    }
}
static void reply(uint32_t v)                       /* stock unpacker FUN_2011e024, the receive part */
{
    unsigned cls = v >> 28;
    ifd.m.replies++;
    if (cls == 0xC) { scope_frame(v); return; }
    if (cls == 0xA) { ifd.m.cla = v; ifd.m.cla_valid = 1; return; }   /* 20261218: tone module (dsp/src/tone.inc) */
    if (cls != 1 && cls != 9) return;               /* 0 flags, 2 TX meter, 7 CW tune offset, 8, F identity: not used here */
    ifd.m.raw = (uint16_t)((v >> 16) & 0x3FFu);
    ifd.m.ovf = (uint8_t)(v >> 31);
    if (((v >> 26) & 3u) == 2u) { ifd.m.noise = (uint8_t)v; ifd.m.noise_valid = 1; }
}
void ifd_reply(uint32_t v) { reply(v); }            /* v22: the transmitter's debug reads (a frame announced under the word) */
int ifd_is_scope_hdr(uint32_t v) { return (v >> 28) == 0xCu && ((v >> 24) & 0xFu) <= 8u && ((v >> 8) & 0xFFu) == 0x3Cu && !(v & 0xF0u); }
void ifd_drain(void)                                /* stock reads whenever HSK0 is high and writes only while it is low */
{
    uint32_t v = 0;
    for (int i = 0; i < 16 && dl_hsk0(); i++) { if (dl_poll(&v) != DL_OK) break; reply(v); }
}
/* 08M insurance for IF-DSP programs before 23C (dsp/RADIO_TEST.md 23C / 23D): a scope frame that starts in the us window
 * between our HSK0-low test and our word takes the word into the DSP's transmit DMA - it is lost, and a lost release word
 * 01xxxx50 latched "held" (S-meter 0, USB AF silent). A reply is never ready that fast (W = 50 us after a word), so HSK0 high
 * right after our word (the 30 us gap) means a frame started under it: the frame is read (drain), and the word sent once more.
 * Words are absolute settings, so a second copy is harmless; 23C+ announce frames and receive the racing word normally. */
uint32_t mif_resent;                                /* words sent again after HSK0 rose under them (tests, `ifdsp status`) */
int ifd_put(uint32_t w)
{
    int again = 0;
    if (!guard || !guard(w)) { ifd.refused++; if (on_refused) on_refused(w); return IFD_E_REFUSED; }
    for (int i = 0; i < 4; i++) {
        uint32_t t0 = pr_cycles();
        ifd_drain();
        while (dl_hsk0() && pr_cycles() - t0 < M_US(2000)) { }
        if (dl_hsk0()) continue;
        m_gap(5);
        if (!m_xfer(w)) return IFD_E_LINK;
        m_gap(30);                                  /* stock: 0x3C0 timer counts before the next word */
        ifd.sent++;
        if (ifd.nlog < IFD_NLOG) ifd.log[ifd.nlog] = w;
        ifd.nlog++;
        pr_wdt_feed();
        if (dl_hsk0() && !again) { again = 1; mif_resent++; continue; }     /* a frame started under the word: read it, send again */
        return IFD_OK;
    }
    return again ? IFD_OK : IFD_E_LINK;
}
/* 20261219v04 (dvdsp.c): one word, sent exactly ONCE (no resend when HSK0 rises under it): the FPGA snoops every word on the bus
 * whatever the IF-DSP does with it, and the DV boot buffer counts the words it took - a second copy would spoil that count */
int ifd_put_once(uint32_t w)
{
    uint32_t t0 = pr_cycles();
    if (!guard || !guard(w)) { ifd.refused++; if (on_refused) on_refused(w); return IFD_E_REFUSED; }
    ifd_drain();
    while (dl_hsk0() && pr_cycles() - t0 < M_US(2000)) { }
    if (dl_hsk0()) { ifd_drain(); if (dl_hsk0()) return IFD_E_LINK; }
    m_gap(5);
    if (!m_xfer(w)) return IFD_E_LINK;
    m_gap(30);
    ifd.sent++;
    if (ifd.nlog < IFD_NLOG) ifd.log[ifd.nlog] = w;
    ifd.nlog++;
    pr_wdt_feed();
    return IFD_OK;
}
int ifd_ident(unsigned rec, unsigned half, uint32_t *v)
{
    int r = DL_E_BUSY;
    ifd_drain(); pr_delay_us(300);
    for (int i = 0; i < 3 && r == DL_E_BUSY; i++) { ifd_drain(); r = dl_identity(rec, half, v); }
    return r;
}
/* 08M: our program's extension queries (dsp/CONTRACT.md 7: ICOM's DSP ignores opcode 7E - a bare return - and ICOM's firmware never
 * sends it; asked only when the program is ours): `7E 00 00 00` capability (reply FE 4F vv cc), `7E 04 00 00` start-up status
 * (FE 43 hh cc). The fixed word goes straight to RSPI3, not through ifd_put(): 7E is no receive word of the guard.
 * 08O fix (radio, DIAG08N + 23H: "caps none"): the DSP answers 7E like an identity request - the class-F word is only QUEUED
 * (dsp_rx.asm ext_cmd: LK_IDWORD / LK_IDCNT) and goes out as the first word of the NEXT reply block, which the DSP builds for a
 * poll word 80000000 (board.inc f_req); it raises no HSK0 of its own. 08M / 08N waited 5 ms for HSK0 without polling: on silicon
 * nothing came, the queued word was then taken by the next status poll and dropped as class F. Now: polled as dl_identity()
 * does (up to 18 dl_poll), every other reply handled as usual (meter, scope frames). The rig's SHARC model raised HSK0 for
 * any queued reply, which hid this. raw / nraw (may be 0): every word read, for `ifdsp caps`. -1 = no answer. */
static int ext_query(uint32_t w, uint32_t tag, uint32_t *raw, int max, int *nraw)
{
    uint32_t t0, v = 0; int n = 0;
    if (nraw) *nraw = 0;
    if (!mb_dsp_src()) return -1;
    ifd_drain();
    t0 = pr_cycles();
    while (dl_hsk0()) if (pr_cycles() - t0 > M_US(2000)) return -1;
    m_gap(5);
    if (!m_xfer(w)) return -1;
    m_gap(30);                                      /* (as after every word) */
    for (int i = 0; i < 18; i++) {                  /* stock FUN_201195b0 / dl_identity: 18 reads */
        pr_wdt_feed();
        if (dl_poll(&v) != DL_OK) continue;
        if (raw && n < max) raw[n] = v;
        n++; if (nraw) *nraw = n;
        if ((v & 0xFFFF0000u) == tag) return (int)(v & 0xFFFFu);
        reply(v);                                   /* (a status word, a scope frame, an older class-F word: handled as usual) */
    }
    return -1;
}
int ifd_caps_query(void) { return ext_query(0x7E000000u, 0xFE4F0000u, 0, 0, 0); }    /* vv cc: bit 15 = 7E 05, bit 7 = side tone */
int ifd_ext_raw(int status, uint32_t *raw, int max, int *nraw)
{
    return status ? ext_query(0x7E040000u, 0xFE430000u, raw, max, nraw) : ext_query(0x7E000000u, 0xFE4F0000u, raw, max, nraw);
}
int ifd_sync(const uint32_t t[IFD_NWORDS])          /* stock FUN_2011977c: the changed words, in table order */
{
    int r;
    for (int i = 0; i < IFD_NWORDS; i++) {
        if (i == 1 || t[i] == ifd.w[i]) continue;
        if ((r = ifd_put(t[i])) != IFD_OK) return r;
        ifd.w[i] = t[i];
    }
    return IFD_OK;
}
int ifd_word01(uint32_t w)
{
    int r;
    if (w == ifd.w[1]) return IFD_OK;
    if ((r = ifd_put(w)) == IFD_OK) ifd.w[1] = w;
    return r;
}
int ifd_status_poll(void)
{
    uint32_t v = 0; int got = 0;
    for (int i = 0; i < 2; i++) {                                       /* two polls: one of them is the noise word in FM / AM */
        ifd_drain();
        ifd.m.polls++;
        if (dl_poll(&v) == DL_OK) { reply(v); got++; }
    }
    return got;
}
/* After tuning, at IFD_F_LOCK and above: the hold stays until the lock detector reads locked (stock at 145 MHz: 01845e51, LMX2571
 * writes, FPGA word, RF / PA frames, D/A, relay pulse, 01845e50 about 4.7 ms after the hold). 1 = locked, or a frequency
 * where stock does not look at the line. 0 = not locked within LOCK_MS: the receiver stays held. */
int ifd_lock_wait(uint32_t hz)
{
    uint32_t t0;
    if (hz < IFD_F_LOCK) return 1;
    for (t0 = pr_ms(); !pll_locked() && pr_ms() - t0 < LOCK_MS; ) { pr_delay_us(500); bg_poll(); }
    return pll_locked();
}
void ifd_lock_reset(void) { ifd.unlk_low = 0; }
int ifd_pll_locked(void) { return pll_locked(); }   /* 20261219: one look at UNLK (the receiver's lock wait runs in its poll, rtcore/rx.c) */
/* Lock supervision while receiving at IFD_F_LOCK and above, as stock: UNLK low for UNLK_MS -> LOST (the owner sends word 01
 * with bit 0, once); locked again while held -> BACK (the gate word without it, once). */
int ifd_lock_watch(uint32_t hz, int muted, int held)
{
    uint32_t t;
    if (hz < IFD_F_LOCK || muted) { ifd.unlk_low = 0; return IFD_LOCK_SAME; }
    if (pll_locked()) {
        ifd.unlk_low = 0;
        return held ? IFD_LOCK_BACK : IFD_LOCK_SAME;
    }
    if (held) return IFD_LOCK_SAME;
    t = pr_ms();
    if (!ifd.unlk_low) { ifd.unlk_low = 1; ifd.t_unlk = t; return IFD_LOCK_SAME; }
    if (t - ifd.t_unlk < UNLK_MS) return IFD_LOCK_SAME;
    return IFD_LOCK_LOST;
}
int ifd_scope_poll(void)                    /* read what waits (a frame, status words); 1 = a new frame since the last ifd_scope_frame */
{
    if (dl_hsk0()) ifd_drain();
    return SC.fresh;
}
void ifd_scope_unfresh(void) { SC.fresh = 0; }
uint32_t ifd_scope_count(void) { return SC.frames; }
int ifd_scope_frame(uint8_t bins[IFD_SCOPE_BINS], unsigned *span, unsigned *flags, uint32_t *frames)
{
    if (!SC.fresh) return 0;
    memcpy(bins, SC.bins, IFD_SCOPE_BINS); SC.fresh = 0;
    if (span) *span = SC.span;
    if (flags) *flags = SC.flags;
    if (frames) *frames = SC.frames;
    return 1;
}

/* ---- 08O read-back of OUR program's state (radio: no 7E 00 reply, no RF on the first own-code TX). What the link offers in
 * 23H / 24B (dsp/src/board.inc f_id, p18_dbg): the reply block of a poll (status word: class 1 receive / class 2 transmit
 * COMP meter, class 0 when its flags changed), and the debug words `E00000kk`, kk = 06 + k, each answered as the first word of
 * the next reply block. There is no read-back of the last command word in these images (only the PROBE = 7 images report it,
 * on HSK1). Read only: E0 is the identity request, whose kk >= 6 our program takes as a debug read; sent to OUR program only
 * (mb_dsp_src), not through the receive guard (which passes E0 with kk 0..7 only). */
static const char *const dbg_name[IFD_DBG_N] = {
    "SPORT4 A words read (frame clock count)", "last Q word (XQ_RAW)", "last I word (XI_RAW)",
    "RXON << 16 | DEMOD << 8 | frame clock seen", "speaker samples written", "speaker samples dropped", "SPCTL4",
    "SPCTL2 (bit 0 SPEN_A = TX SPORT on: 030189f1 while transmitting)", "DFR_WFM slot-0 word", "CV_INITD << 8 | CV_ERR",
    "PAVG (float bits)", "LK_STATUS (class 1 receive, class 2 transmit)" };
const char *ifd_dbg_name(unsigned k) { return k < IFD_DBG_N ? dbg_name[k] : "?"; }
int ifd_dbg_word(unsigned k, uint32_t *v) { return k < IFD_DBG_N && ifd_dbg_raw(0xE0000006u + k, v); }
/* 08R: any debug word E00000xx of our program (e.g. E0000012 = TXERR << 24 | words dropped, 23I / 23J); 1 = read */
int ifd_dbg_raw(uint32_t w, uint32_t *v)
{
    uint32_t t0;
    if (!mb_dsp_src() || (w & 0xFFFFFF00u) != 0xE0000000u) return 0;
    ifd_drain();
    t0 = pr_cycles();
    while (dl_hsk0()) if (pr_cycles() - t0 > M_US(2000)) return 0;
    m_gap(5);
    if (!m_xfer(w)) return 0;
    m_gap(30);
    pr_wdt_feed();
    return dl_poll(v) == DL_OK;                     /* the first word of the next block (a class-0 / 7 change would come first) */
}
int ifd_poll_raw(uint32_t *v)                       /* one poll 80000000, the first word of the block, NOT handled (raw) */
{
    pr_wdt_feed();
    return dl_poll(v) == DL_OK;
}
void ifd_report(void (*pf)(const char *, ...))
{
    uint32_t v;
    if (!mb_dsp_src()) { pf("ifdsp peek: the IF-DSP program is not ours: nothing asked"); return; }
    for (int i = 0; i < 3; i++) {
        if (ifd_poll_raw(&v)) pf("ifdsp peek: poll %d: %08x (class %x%s)", i + 1, v, v >> 28,
                                 (v >> 28) == 2u ? ": TRANSMIT status" : (v >> 28) == 1u || (v >> 28) == 9u ? ": receive status" : (v >> 28) == 0u ? ": flags" : "");
        else pf("ifdsp peek: poll %d: no reply (HSK0 did not rise within 500 us)", i + 1);
    }
    for (unsigned k = 0; k < IFD_DBG_N; k++) {
        if (ifd_dbg_word(k, &v)) pf("ifdsp peek: E00000%02x -> %08x  %s", 6u + k, v, dbg_name[k]);
        else pf("ifdsp peek: E00000%02x -> no reply  %s", 6u + k, dbg_name[k]);
    }
    if (ifd_dbg_word(0, &v)) pf("ifdsp peek: E0000006 again -> %08x (the frame counter must have grown)", v);
}
