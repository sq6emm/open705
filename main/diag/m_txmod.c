/* open705 diagnostic firmware - modulated transmit: `tx mode | mic | tone | two | wav | micgain | moni | ctcss | cw | key | mod`.
 * What ICOM's firmware does per mode, where each value comes from and what is not known: main/diag/M_TXMOD.md (section numbers
 * below refer to it). The sequence, the protections and every way out stay in m_tx.c; this file is called from there.
 *
 * Nothing here can transmit on its own: the only words with a transmit or key bit are returned to / sent for m_tx.c's
 * start() (armed only), the key words and the stream exist only between mtxm_keyed(3) and mtxm_unkey(), and mtxm_unkey() is
 * the first statement of m_tx.c's stop(). The transmit-modulation slot of DCR_PLAY (word 1 of a frame) is written by
 * fill() alone, and fill() runs only while the stream of a keyed transmission is on; the playback slot (word 0) is never
 * written here. */
#include "diag.h"
#include "aud.h"
#include "rails.h"
#include "m_tx.h"
#include "m_txmod.h"
#include "m_ifdsp.h"
#include "m_audio.h"

extern int mtx_state;

enum { MD_AUTO, MD_CARRIER, MD_MODE };                                  /* MD_MODE + stock mode index (MIF_LSB ..) */
enum { SRC_MIC, SRC_TONE, SRC_TWO, SRC_WAV };
#define HALF        2400u                                               /* frames per DMA register set: 50 ms (as module AUDIO) */
#define CH_RX       AUD_CH_RX0
#define CH_TX       AUD_CH_TX0
#define ST_EN       0x01u
#define ST_ENDTC    0x60u
#define ST_SR       0x80u
#define W00_KEEP    0x000079E1u                                         /* word 00 bits that do not depend on receive / transmit (section 2) */
#define W00_TX      0x00800000u
#define W00_MOD     0x00000410u                                         /* bit 4 modulation on, bit 10 (stock st+0x335) */
#define W00_KEY     0x00210000u                                         /* bit 21 keyer carrier, bit 16 CW key */
#define W00_TONE    0x00100000u                                         /* bit 20: repeater tone encoder */
#define W00_MUTE_MIC 0x04u
#define W00_MUTE_USB 0x02u
#define W58_PLAY    0x00008000u                                         /* word 58 byte 1 = level of the CPU's stream (stock: 0x80 for a voice TX memory) */
#define WAV_PCM     ((int16_t *)AUDIO_PLAY_BASE)
#define UNIT_CYC(wpm) (CPU_HZ / 1000u * 1200u / (wpm))                  /* PARIS: one dot = 1200 / wpm ms, in CPU cycles */

uint32_t mtxm_buf[2][HALF * 2u];                                        /* DCR_PLAY register sets (read by the emulation tests) */
static uint32_t rxb[2][HALF * 2u];                                      /* DCX_REC is drained and dropped (the SSIF runs both directions) */
int mtxm_stream_on, mtxm_keyed_st, mtxm_keyer_on;                       /* (read by the emulation tests; mtxm_keyed = alias below) */
uint32_t mtxm_sets, mtxm_restarts;

static struct {
    uint8_t mode, src, micgain, moni, tone_on, tone_ix;                 /* settings */
    uint16_t f1, f2, level, tone_dhz;
    uint32_t wav_n, wav_sum;
    /* one transmission */
    uint8_t act, code, voice, cw, stream_want, src_done, tail, in_pump, last_rx, last_tx;
    uint32_t w_rx, w_tx2, w_tx3, b01, b58, b59, b61, t58, t59, t61, t01;
    uint32_t ph1, ph2, st1, st2, pos, t_alive, peak;
} M = { .mode = MD_AUTO, .src = SRC_MIC, .micgain = 0x80, .f1 = 1000, .f2 = 1900, .level = 8192 };

static struct { char txt[64]; uint8_t pos, ei, gap, down, done, manual; uint32_t t_edge, dur, unit, wpm; } K;

static const char *const mode_name[] = { "LSB", "USB", "CW", "CW-R", "RTTY", "RTTY-R", "AM", "FM" };
static const char *const src_name[] = { "microphone", "test tone", "two-tone", "WAV file" };

/* ---- stock tone list (0x20307D54, 0.1 Hz) and the number word 61 carries (stock FUN_20119b98: the DSP's list has one
 * more entry at 24) ---- */
static const uint16_t ctcss[50] = { 670, 693, 719, 744, 770, 797, 825, 854, 885, 915, 948, 974, 1000, 1035, 1072, 1109, 1148, 1188, 1230, 1273,
    1318, 1365, 1413, 1462, 1514, 1567, 1598, 1622, 1655, 1679, 1713, 1738, 1773, 1799, 1835, 1862, 1899, 1928, 1966, 1995,
    2035, 2065, 2107, 2181, 2257, 2291, 2336, 2418, 2503, 2541 };
static unsigned tone_number(unsigned i) { return i > 0x17u ? i + 1u : i; }

/* ================================================================== the words (sections 2, 4) */
static int voice_code(unsigned c) { return c == 0x00 || c == 0x01 || c == 0x0A || c == 0x0B || c == 0x0C; }
static int cpu_src(void) { return M.src != SRC_MIC; }

static uint32_t wav_sum(void)
{
    uint32_t s = 0x1234u;
    for (uint32_t i = 0; i < M.wav_n; i++) s = s * 31u + (uint16_t)WAV_PCM[i];
    return s;
}

int mtxm_begin(int rx_on)
{
    char d[40];
    M.act = 0;
    if (M.mode == MD_CARRIER || (M.mode == MD_AUTO && !rx_on)) return 0;
    if (M.mode == MD_AUTO) {
        if (!mif_describe(d, sizeof d)) return 0;
        for (const char *p = d; *p; p++)
            if (p[0] == ' ' && ((p[1] == 'W' && p[2] == 'F') || (p[1] == 'D' && p[2] == 'V'))) {
                dprintf("tx: refused: the receiver is in a mode this module cannot transmit in (%s): tx mode <usb|lsb|cw|am|fm|carrier> or ifdsp mode ...", d);
                return -1;
            }
    }
    if (M.src == SRC_WAV && (!M.wav_n || wav_sum() != M.wav_sum)) {
        dprintf("tx: refused: the WAV in RAM is gone (the buffer was used by something else, e.g. audio play): tx wav <file> again");
        M.wav_n = 0;
        return -1;
    }
    M.act = 1;
    return 1;
}

void mtxm_block(uint32_t hz, const uint32_t *have, uint32_t *want)
{
    uint32_t keep, mute;
    if (have && M.mode == MD_AUTO) memcpy(want, have, MIF_NWORDS * sizeof want[0]);    /* the receiver's own block: nothing of receive changes */
    else {
        int m = M.mode - MD_MODE;
        mif_words(hz, m, m == MIF_FM ? 1 : 2, want);
    }
    want[0] &= ~0x200u;                                                 /* (bit 9: only in the first word 00 after a DSP start) */
    M.code = (uint8_t)(want[6] >> 16);
    M.voice = (uint8_t)voice_code(M.code);
    M.cw = M.code == 0x02 || M.code == 0x03;
    M.b01 = want[1] & ~0x800u;                                          /* AF gate closed while transmitting ... */
    M.t01 = M.b01 | (M.moni ? 0x800u : 0u);                             /* ... except with the monitor on (stock keeps bit 11 then) */
    want[1] = M.t01;
    M.w_rx = want[0];
    keep = want[0] & W00_KEEP;
    mute = !M.voice ? (W00_MUTE_MIC | W00_MUTE_USB) : cpu_src() ? (W00_MUTE_MIC | W00_MUTE_USB) : W00_MUTE_USB;
    M.w_tx2 = W00_TX | keep | mute | ((M.code == 0x0B || M.code == 0x0C) && M.tone_on ? W00_TONE : 0u);     /* stock: the tone bit is in both words */
    M.w_tx3 = M.w_tx2 | W00_MOD;
    M.b58 = want[22]; M.b59 = want[23]; M.b61 = want[24];
    M.t58 = 0x58000000u | (M.voice ? M.micgain : 0u) | (M.voice && cpu_src() ? W58_PLAY : 0u);
    M.t59 = 0x59000000u | M.moni;
    M.t61 = (M.code == 0x0B || M.code == 0x0C) && M.tone_on ? (M.b61 & 0xFF00FFFFu) | tone_number(M.tone_ix) << 16 : M.b61;
    M.stream_want = M.voice && cpu_src();
}

uint32_t mtxm_word(int state, uint32_t legacy)
{
    if (!M.act) return legacy;
    return state == 0 ? M.w_rx : state == 2 ? M.w_tx2 : M.w_tx3;
}

unsigned mtxm_micbs(void) { return M.act && M.voice && M.src == SRC_MIC ? 255u : 0u; }      /* stock FUN_2011b538: 0xFF or 0 */
int mtxm_voice(void) { return M.act && M.voice; }                      /* 08U: this transmission is in a voice mode (USB / LSB / AM / FM) */

/* ================================================================== the CPU's audio: DCR_PLAY word 1 (section 3) */
static const int16_t sine64[65] = {
    0, 3212, 6393, 9512, 12539, 15446, 18204, 20787, 23170, 25329, 27245, 28898, 30273, 31356, 32137, 32609,
    32767, 32609, 32137, 31356, 30273, 28898, 27245, 25329, 23170, 20787, 18204, 15446, 12539, 9512, 6393, 3212,
    0, -3212, -6393, -9512, -12539, -15446, -18204, -20787, -23170, -25329, -27245, -28898, -30273, -31356, -32137, -32609,
    -32767, -32609, -32137, -31356, -30273, -28898, -27245, -25329, -23170, -20787, -18204, -15446, -12539, -9512, -6393, -3212, 0 };
static int32_t sine(uint32_t ph)
{
    uint32_t ix = ph >> 26, fr = (ph >> 18) & 0xFFu;
    return sine64[ix] + (((int32_t)sine64[ix + 1u] - sine64[ix]) * (int32_t)fr) / 256;
}
static int16_t next_sample(void)
{
    int32_t s = 0;
    if (M.src == SRC_TONE) { s = sine(M.ph1) * (int32_t)M.level / 32767; M.ph1 += M.st1; }
    else if (M.src == SRC_TWO) { s = (sine(M.ph1) + sine(M.ph2)) * (int32_t)(M.level / 2u) / 32767; M.ph1 += M.st1; M.ph2 += M.st2; }
    else if (M.src == SRC_WAV) { if (M.pos < M.wav_n) s = WAV_PCM[M.pos++]; else M.src_done = 1; }
    return (int16_t)s;
}
/* one register set: 8 kHz samples as sample << 16 in word 1 of every 6th frame, the five frames between zero (the stock
 * pump FUN_200ffe2c with its gate at 1: sample x 0x10000). Word 0 (playback) is never written: it stays zero. */
static void fill(int h)
{
    uint32_t *b = mtxm_buf[h];
    for (uint32_t k = 0; k < HALF / 6u; k++) {
        int16_t s = M.src_done ? 0 : next_sample();
        uint32_t a = (uint32_t)(s < 0 ? -s : s);
        b[12u * k + 1u] = (uint32_t)(int32_t)s << 16;
        if (a > M.peak) M.peak = a;
    }
}
static void stream_stop(void)
{
    if (!mtxm_stream_on) return;
    mtxm_stream_on = 0;
    aud_dma_stop(CH_TX); aud_dma_stop(CH_RX);
    aud_ssif_stop(AUD_SRC_REC, 1);                                      /* transmitter off, P2_11 an input again, module clock off */
    memset(mtxm_buf, 0, sizeof mtxm_buf);
}
static int stream_start(void)
{
    memset(mtxm_buf, 0, sizeof mtxm_buf);
    M.last_rx = M.last_tx = 0xFF;
    fill(0); fill(1);
    aud_dma_rx_arm(AUD_SRC_REC, (uint32_t)rxb[0], HALF * 8u);
    aud_dma_tx_arm((uint32_t)mtxm_buf[0], HALF * 8u);
    REG32(DMAC_CH(CH_RX) + DM_N1DA) = (uint32_t)rxb[1];                 /* the stock ping-pong, as m_audio.c */
    REG32(DMAC_CH(CH_RX) + DM_CHCFG) = 0x61122263u;
    REG32(DMAC_CH(CH_TX) + DM_N1SA) = (uint32_t)mtxm_buf[1];
    REG32(DMAC_CH(CH_TX) + DM_CHCFG) = 0x6122226Cu;
    if (aud_ssif_start(AUD_SRC_REC, 1)) {
        aud_dma_stop(CH_TX); aud_dma_stop(CH_RX);
        aud_ssif_stop(AUD_SRC_REC, 1);
        memset(mtxm_buf, 0, sizeof mtxm_buf);
        return -1;
    }
    M.t_alive = ccnt_read();
    mtxm_stream_on = 1;
    return 0;
}
static int pump(int ch, uint8_t *last)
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
static void stream_pump(void)
{
    int h, lost = 0;
    if (!mtxm_stream_on) return;
    if ((h = pump(CH_RX, &M.last_rx)) >= 0) M.t_alive = ccnt_read();
    else if (h == -2 || ccnt_read() - M.t_alive > (CPU_HZ / 1000u) * 300u) lost = 1;
    if (!lost) { h = pump(CH_TX, &M.last_tx); if (h >= 0) { if (M.src_done && M.tail < 255u) M.tail++; fill(h); mtxm_sets++; } else if (h == -2) lost = 1; }
    if (lost) {                                                         /* a set was missed or the clocks went: the stream stopped by itself */
        stream_stop();
        mtxm_restarts++;
        if (mtxm_keyed_st && M.stream_want && !M.src_done && mtxm_restarts < 20u) (void)stream_start();
    }
}

/* ================================================================== CW key (section 5) */
static const char *morse(char c)
{
    static const char *const az[26] = { ".-", "-...", "-.-.", "-..", ".", "..-.", "--.", "....", "..", ".---", "-.-", ".-..", "--", "-.", "---", ".--.",
                                        "--.-", ".-.", "...", "-", "..-", "...-", ".--", "-..-", "-.--", "--.." };
    static const char *const dg[10] = { "-----", ".----", "..---", "...--", "....-", ".....", "-....", "--...", "---..", "----." };
    if (c >= 'a' && c <= 'z') c = (char)(c - 32);
    if (c >= 'A' && c <= 'Z') return az[c - 'A'];
    if (c >= '0' && c <= '9') return dg[c - '0'];
    switch (c) { case '/': return "-..-."; case '?': return "..--.."; case '.': return ".-.-.-"; case ',': return "--..--"; case '=': return "-...-"; case '-': return "-....-"; }
    return 0;
}
static void key(int down)
{
    if (K.down == (uint8_t)down) return;
    K.down = (uint8_t)down;
    mtx_dsp_word(down ? M.w_tx3 | W00_KEY : M.w_tx3);                   /* stock: 00A10516 / 00800516 */
}
static int k_step(void)                                                 /* the next element or gap; 0 = the text is sent */
{
    for (;;) {
        char c = K.txt[K.pos];
        const char *m;
        if (!c) return 0;
        if (c == ' ') { K.pos++; K.ei = 0; K.gap = 0; key(0); K.dur = 4u * K.unit; return 1; }      /* 3 (character gap) + 4 = 7 units */
        if (!(m = morse(c))) { K.pos++; continue; }
        if (!K.gap) { K.gap = 1; key(1); K.dur = (m[K.ei] == '-' ? 3u : 1u) * K.unit; return 1; }
        K.gap = 0; K.ei++; key(0);
        if (m[K.ei]) K.dur = K.unit;
        else { K.pos++; K.ei = 0; K.dur = 3u * K.unit; }
        return 1;
    }
}
static void keyer(void)
{
    if (!mtxm_keyer_on) return;
    while (ccnt_read() - K.t_edge >= K.dur) {
        K.t_edge += K.dur;
        if (!k_step()) { key(0); mtxm_keyer_on = 0; K.done = 1; break; }
    }
}

/* ================================================================== called from m_tx.c */
void mtxm_keyed(int state)
{
    if (!M.act) return;
    if (state == 2) {                                                   /* table order, as the stock sender */
        if (M.t58 != M.b58) mtx_dsp_word(M.t58);
        if (M.t59 != M.b59) mtx_dsp_word(M.t59);
        if (M.t61 != M.b61) mtx_dsp_word(M.t61);
        return;
    }
    M.ph1 = M.ph2 = 0; M.pos = 0; M.src_done = 0; M.tail = 0; M.peak = 0;
    M.st1 = (uint32_t)(((uint64_t)M.f1 << 32) / AUDIO_PLAY_FS); M.st2 = (uint32_t)(((uint64_t)M.f2 << 32) / AUDIO_PLAY_FS);
    memset(&K, 0, sizeof K); mtxm_keyer_on = 0; mtxm_sets = mtxm_restarts = 0;
    mtxm_keyed_st = 1;
    if (M.stream_want && stream_start() != 0)
        dprintf("tx: modulation stream NOT started: no word clock on FRM (P2_9) - transmitting without modulation");
    if (M.cw) dprintf("tx: mode %s: no carrier until the key: tx cw \"TEXT\" [wpm] | tx key down | tx key up", mode_name[M.code == 0x03 ? 3 : 2]);
    else if (M.voice && M.src == SRC_MIC) dprintf("tx: modulation: microphone (codec -> IF-DSP), mic gain %u, MICBS 255; nothing on DCR_PLAY", M.micgain);
    else if (M.voice) dprintf("tx: modulation: %s from the main CPU in the transmit-modulation slot of DCR_PLAY%s", src_name[M.src], mtxm_stream_on ? "" : " (NOT running)");
}

void mtxm_unkey(void)
{
    if (!M.act) return;
    M.in_pump = 1;                                                      /* (no pump / keyer step from a wait inside this) */
    mtxm_keyer_on = 0;
    if (mtxm_keyed_st && K.down) key(0);                                /* key up before anything else */
    K.down = 0; K.manual = 0;
    stream_stop();
    mtxm_keyed_st = 0;
    M.in_pump = 0;
}

void mtxm_after_rx(void)
{
    if (!M.act) return;
    if (M.t58 != M.b58) mtx_dsp_word(M.b58);
    if (M.t59 != M.b59) mtx_dsp_word(M.b59);
    if (M.t61 != M.b61) mtx_dsp_word(M.b61);
    if (M.t01 != M.b01) mtx_dsp_word(M.b01);
}

void mtxm_end(void)
{
    mtxm_keyer_on = 0; K.down = 0;
    stream_stop();
    mtxm_keyed_st = 0;
    M.act = 0;
}

void mtxm_abort(void)                                                   /* CPU fault: the rails go next; nothing is sent */
{
    mtxm_keyer_on = 0; K.down = 0; mtxm_keyed_st = 0; M.act = 0; M.in_pump = 0;
    if (mtxm_stream_on) { mtxm_stream_on = 0; aud_dma_stop(CH_TX); aud_dma_stop(CH_RX); aud_ssif_stop(AUD_SRC_REC, 1); }
}

const char *mtxm_poll(void)
{
    if (!M.act || !mtxm_keyed_st) return 0;
    if (K.done) { K.done = 0; dprintf("tx: cw: text sent (%u wpm), key up", K.wpm); }
    if (M.stream_want && M.src_done && (M.tail >= 2u || !mtxm_stream_on)) return "end of the WAV file";    /* the last filled set has gone out */
    return 0;
}

void mtxm_pump(void)
{
    if (!mtxm_keyed_st || M.in_pump) return;
    M.in_pump = 1;
    keyer();
    stream_pump();
    M.in_pump = 0;
}

/* ================================================================== console */
static char *tok(char **p)
{
    char *s = *p, *e;
    while (*s == ' ') s++;
    for (e = s; *e && *e != ' '; e++) { }
    if (*e) *e++ = 0;
    *p = e;
    return s;
}
static void show(void)
{
    char m[24];
    if (M.mode == MD_AUTO) snprintf_(m, sizeof m, "auto");
    else if (M.mode == MD_CARRIER) snprintf_(m, sizeof m, "carrier");
    else snprintf_(m, sizeof m, "%s", mode_name[M.mode - MD_MODE]);
    dprintf("tx: mode=%s%s source=%s micgain=%u moni=%u ctcss=%s", m,
            M.mode == MD_AUTO ? " (the receiver's mode while it is on, else the adjust-mode carrier)" : M.mode == MD_CARRIER ? " (adjust-mode RTTY mark, M_TX.md)" : "",
            src_name[M.src], M.micgain, M.moni, M.tone_on ? "on" : "off");
    if (M.src == SRC_TONE) dprintf("tx: tone %u Hz, peak %u", M.f1, M.level);
    if (M.src == SRC_TWO) dprintf("tx: two-tone %u + %u Hz, peak of the sum %u", M.f1, M.f2, M.level);
    if (M.src == SRC_WAV) dprintf("tx: WAV in RAM: %u samples at 8 kHz (%u ms)", M.wav_n, M.wav_n / 8u);
    if (M.tone_on) dprintf("tx: CTCSS %u.%u Hz: word 61 = %08x, word 00 bit 20 (FM only)", M.tone_dhz / 10u, M.tone_dhz % 10u, 0x61000000u | tone_number(M.tone_ix) << 16);
    if (M.act && mtxm_keyed_st)
        dprintf("tx: transmitting: word 22 code %02x, word 00 = %08x, word 58 = %08x, stream %s (%u sets, %u restarts, peak %u), key %s", M.code,
                K.down ? M.w_tx3 | W00_KEY : M.w_tx3, M.t58, mtxm_stream_on ? "on" : "off", mtxm_sets, mtxm_restarts, M.peak, K.down ? "DOWN" : "up");
}
static int busy(void)
{
    if (!m_tx_active()) return 0;
    dprintf("refused: transmitting; tx off first");
    return 1;
}
static int level_arg(char *a, uint32_t *lv)
{
    *lv = 8192u;
    return !a[0] || (parse_u32(a, lv) == 0 && *lv >= 1u && *lv <= 32767u);
}

int m_txmod_cmd(char *arg)
{
    static const char *const names[] = { "mode", "mic", "tone", "two", "wav", "micgain", "moni", "ctcss", "cw", "key", "mod", 0 };
    char *p = arg, *e, *sub, *a1, *a2, *a3;
    uint32_t v = 0, v2 = 0, lv = 0;
    int i, n;
    while (*p == ' ') p++;
    for (e = p; *e && *e != ' '; e++) { }
    n = (int)(e - p);
    for (i = 0; names[i]; i++) if ((int)strlen(names[i]) == n && !memcmp(names[i], p, (size_t)n)) break;
    if (!names[i]) return 0;
    sub = tok(&arg);
    if (streq(sub, "cw")) {                                             /* tx cw "TEXT" [wpm] */
        char *q, *t; uint32_t wpm = 20; int len = 0, sendable = 0;
        while (*arg == ' ') arg++;
        if (*arg == '"') { t = ++arg; for (q = t; *q && *q != '"'; q++) { } if (*q) *q++ = 0; arg = q; }
        else t = tok(&arg);
        a1 = tok(&arg);
        if (a1[0] && (parse_u32(a1, &wpm) != 0 || wpm < 5u || wpm > 60u)) { dprintf("refused: usage: tx cw \"TEXT\" [wpm 5..60]"); return 1; }
        while (t[len]) { if (morse(t[len])) sendable++; len++; }
        if (!sendable || len >= (int)sizeof K.txt) { dprintf("refused: usage: tx cw \"TEXT\" [wpm 5..60] (1..63 characters: letters, digits, / ? . , = -)"); return 1; }
        if (!M.act || !mtxm_keyed_st || !M.cw) { dprintf("refused: the key works only while transmitting in CW: tx mode cw, tx on"); return 1; }
        M.in_pump = 1;
        mtxm_keyer_on = 0; key(0);
        memset(&K, 0, sizeof K);
        memcpy(K.txt, t, (size_t)len + 1u);
        K.wpm = wpm; K.unit = UNIT_CYC(wpm); K.t_edge = ccnt_read(); K.dur = 0;
        mtxm_keyer_on = 1;
        M.in_pump = 0;
        dprintf("tx: cw: sending %d characters at %u wpm (dot %u ms); tx key up stops it", len, wpm, 1200u / wpm);
        return 1;
    }
    a1 = tok(&arg); a2 = tok(&arg); a3 = tok(&arg);
    if (streq(sub, "key")) {
        int down = streq(a1, "down");
        if (!down && !streq(a1, "up")) { dprintf("refused: usage: tx key down | up"); return 1; }
        if (!M.act || !mtxm_keyed_st || !M.cw) { dprintf("refused: the key works only while transmitting in CW: tx mode cw, tx on"); return 1; }
        M.in_pump = 1;
        mtxm_keyer_on = 0; K.manual = (uint8_t)down;
        key(down);
        M.in_pump = 0;
        dprintf("tx: key %s (word 00 = %08x)%s", down ? "DOWN" : "up", down ? M.w_tx3 | W00_KEY : M.w_tx3, down ? " - carrier until tx key up, tx off or the time-out" : "");
    } else if (streq(sub, "mod")) show();
    else if (streq(sub, "mode")) {
        static const char *const mn[] = { "lsb", "usb", "cw", "cwr", "rtty", "rttyr", "am", "fm" };
        if (!a1[0]) { show(); return 1; }
        if (busy()) return 1;
        if (streq(a1, "auto")) M.mode = MD_AUTO;
        else if (streq(a1, "carrier")) M.mode = MD_CARRIER;
        else {
            for (i = 0; i < 8 && !streq(a1, mn[i]); i++) { }
            if (i == 8) { dprintf("refused: usage: tx mode auto | carrier | usb | lsb | cw | cwr | am | fm | rtty | rttyr"); return 1; }
            M.mode = (uint8_t)(MD_MODE + i);
        }
        show();
    } else if (streq(sub, "mic")) {
        if (busy()) return 1;
        M.src = SRC_MIC; show();
    } else if (streq(sub, "tone")) {
        if (parse_u32(a1, &v) != 0 || v < 50u || v > 3400u || !level_arg(a2, &lv)) { dprintf("refused: usage: tx tone <50..3400 Hz> [peak 1..32767]"); return 1; }
        if (busy()) return 1;
        M.src = SRC_TONE; M.f1 = (uint16_t)v; M.level = (uint16_t)lv; show();
    } else if (streq(sub, "two")) {
        if (parse_u32(a1, &v) != 0 || parse_u32(a2, &v2) != 0 || v < 50u || v > 3400u || v2 < 50u || v2 > 3400u || v == v2 || !level_arg(a3, &lv)) {
            dprintf("refused: usage: tx two <Hz> <Hz> [peak 1..32767] (two different tones, 50..3400 Hz)"); return 1;
        }
        if (busy()) return 1;
        M.src = SRC_TWO; M.f1 = (uint16_t)v; M.f2 = (uint16_t)v2; M.level = (uint16_t)lv; show();
    } else if (streq(sub, "wav")) {
        struct audio_wav w; int r;
        if (!a1[0]) { dprintf("refused: usage: tx wav <file.wav>"); return 1; }
        if (busy()) return 1;
        if (rails_pwrs_is_on()) { dprintf("refused: the switched rails are on (receiver, page AUDIO / INPUTS): the SD card is not used then - load the file first"); return 1; }
        m_audio_suspend();
        if ((r = audio_wav_load(a1, WAV_PCM, AUDIO_PLAY_MAX, &w)) != AUD_OK) { M.wav_n = 0; dprintf("refused: tx wav: %s (%s)", audio_err(r), audio_why); return 1; }
        M.wav_n = w.samples; M.wav_sum = wav_sum(); M.src = SRC_WAV;
        dprintf("tx: %s: %u Hz, %u channel(s), %u frames -> %u samples at 8 kHz (%u ms) in RAM; transmit ends at the end of the file", a1, w.rate, w.channels, w.frames, w.samples, w.samples / 8u);
    } else if (streq(sub, "micgain")) {
        if (parse_u32(a1, &v) != 0 || v > 255u) { dprintf("refused: usage: tx micgain <0..255> (word 58 byte 0; stock default 128)"); return 1; }
        if (busy()) return 1;
        M.micgain = (uint8_t)v; show();
    } else if (streq(sub, "moni")) {
        if (parse_u32(a1, &v) != 0 || v > 255u) { dprintf("refused: usage: tx moni <0..255> (word 59; 0 = off)"); return 1; }
        if (busy()) return 1;
        M.moni = (uint8_t)v; show();
    } else if (streq(sub, "ctcss")) {
        uint32_t dhz = 0; int dot = 0, bad = !a1[0];
        if (streq(a1, "off")) { if (busy()) return 1; M.tone_on = 0; show(); return 1; }
        for (char *q = a1; *q && !bad; q++) {                           /* "88.5" or "100" */
            if (*q == '.' && !dot) dot = 1;
            else if (*q >= '0' && *q <= '9' && dot < 2) { dhz = dhz * 10u + (uint32_t)(*q - '0'); if (dot) dot = 2; }
            else bad = 1;
        }
        if (dot != 2) dhz *= 10u;
        for (i = 0; i < 50 && ctcss[i] != dhz; i++) { }
        if (bad || i == 50) { dprintf("refused: usage: tx ctcss <Hz> | off (one of ICOM's 50 tones, 67.0 .. 254.1)"); return 1; }
        if (busy()) return 1;
        M.tone_on = 1; M.tone_ix = (uint8_t)i; M.tone_dhz = (uint16_t)dhz; show();
    }
    return 1;
}
