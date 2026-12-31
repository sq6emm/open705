/* open705 product firmware - the receiver (milestone M1.2): FPGA + IF-DSP from the images built into this firmware, the RF
 * front end, tuning through the sub-CPU, mode / filter / AGC / NB / NR / PRE / ATT / AF / RF / SQL / MUTE / PBT, the calibrated
 * S-meter and the night rule. Reached only through the API (rtcore.c -> rx_command(); events EV_STATE / EV_METER).
 *
 * Where it comes from: the receiver policy of main/diag/m_ifdsp.c (the stock parameter block of 27 words rebuilt from the settings
 * and sent where it changed, the receive guard, word 01 = gate / hold, the PLL-lock wait and watch from 25 MHz up) and the
 * control part of main/diag/m_radio.c (band list, MUTE = AF 0 + gate closed with the S-meter going on, PBT, the calibrated S-meter
 * of docs/SMETER_CAL.md), ported - diag is not changed and keeps its own copies. The driver halves are shared with diag:
 * main/drivers/dspfpga.c (FPGA passive serial + SHARC boot from RAM), main/drivers/ifdsp.c (word link, replies, lock), main/drivers/rf_bus.c through
 * rfpath.c, main/drivers/subcpu.c (FD 15 / FD 14 tuning of the open sub-CPU firmware). Words, sources and confidence: main/diag/M_IFDSP.md.
 *
 * Rules held here:
 *   - no ICOM code: the FPGA and IF-DSP images are the ones built in (images.c: CRC-checked against this firmware's own
 *     allow-list, refused if they are ICOM's), loaded from RAM; this build has no -DICOM_CODE, so main/drivers/dspfpga.c never boots
 *     anything from IC553. ICOM's sub-CPU firmware is not driven either: tuning needs the open sub-CPU firmware ("O705..");
 *   - receive only: every word to the IF-DSP passes rx_allowed() (v13: but the debug read E0000010 = PAVG, sent by ifd_dbg_raw as tx.c
 *     sends E0000012) (no transmit / keying / TX-audio bit, the FPGA's boot-select
 *     field stays at "run", no 7E word except v21's 7E 09 = the receive equalizer of IF-DSP 23W), every RF frame goes through
 *     main/drivers/rf_bus.c's receive-only senders;
 *   - the night rule: after power-on the receiver starts with AF 0 and MUTE, whatever was asked before (SET_MUTE 0 /
 *     SET_AF afterwards are the operator's).
 * v21: the receive equalizer (IF-DSP 23W 7E 09 hh ll: low shelf 200 Hz, peak 1 kHz, high shelf 2.5 kHz, -10..+10 dB; on the speaker /
 * phones audio only, never the USB AF / IQ / decoder paths): setting rxeq "on,L,M,H" (RAM; the application stores eqrx / eqrxl / m / h),
 * console `rx eq L M H|on|off`; sent at every receiver start when on, and at once on a change (after the transmitter gives the IF-DSP
 * back if it holds it). */
#include "rt.h"
#include "mstamp.h"                     /* 20261225: ms_stamp_of (no timestamp in the future) */
#include "tx.h"
#include "rails.h"
#include "subcpu.h"
#include "sub_diag.h"
#include "dsplink.h"
#include "dspfpga.h"
#include "ifdsp.h"
#include "drvenv/diag.h"
#include "rfpath.h"
#include "images.h"
#include "api.h"                            /* (M1.5: the scope stream ring) */
#include "../../../sub/subfw/ifplan.h"      /* 20261219v13: the sub-CPU's first-LO plans (shared with the sub firmware) */

/* ---- stock mode index of the IF-DSP block (main/diag/m_ifdsp.h MIF_*) */
enum { M_LSB, M_USB, M_CW, M_CWR, M_RTTY, M_RTTYR, M_AM, M_FM, M_WFM, M_DV, M_N };
enum { AGC_OFF, AGC_FAST, AGC_MID, AGC_SLOW };

struct rxset {                              /* what the stock firmware keeps in its state struct 0x203E1B30 */
    uint32_t hz;
    uint8_t  mode, fil, af, rf, agc;
    uint8_t  nb, nb_level, nr, nr_level, route, preamp;
    int8_t   shape;
    uint8_t  pb; int16_t lo, hi;            /* pb 1 = edges lo..hi (PBT) */
    uint16_t pitch;
    uint8_t  stone, tone_pct;               /* M1.5: CW side tone keyed (word 00 bit 21), beep / side-tone level % (words 50 / 52) */
};
struct fdef { uint8_t form; int16_t a, b; };
static const struct mdef {
    const char *name;
    uint8_t code, cls, soft;
    uint16_t flags;
    uint8_t agc[3];
    struct fdef f[3];
} MD[M_N] = {   /* main/diag/m_ifdsp.c MD[] */
    { "LSB",    0x01, 0, 1, 0x0179, { 2, 7, 12 },  { { 1, 0, 3000 }, { 1, 300, 2700 }, { 1, 600, 2400 } } },
    { "USB",    0x00, 0, 1, 0x0179, { 2, 7, 12 },  { { 1, 0, 3000 }, { 1, 300, 2700 }, { 1, 600, 2400 } } },
    { "CW",     0x02, 1, 0, 0x02D9, { 0, 3, 5 },   { { 1, 300, 1500 }, { 2, 0, 500 }, { 2, 0, 250 } } },
    { "CW-R",   0x03, 1, 0, 0x02D9, { 0, 3, 5 },   { { 1, 300, 1500 }, { 2, 0, 500 }, { 2, 0, 250 } } },
    { "RTTY",   0x04, 2, 0, 0x0459, { 0, 3, 5 },   { { 1, 1000, 3400 }, { 2, 2210, 500 }, { 2, 2210, 250 } } },
    { "RTTY-R", 0x05, 2, 0, 0x0459, { 0, 3, 5 },   { { 1, 1000, 3400 }, { 2, 2210, 500 }, { 2, 2210, 250 } } },
    { "AM",     0x0A, 3, 0, 0x01F9, { 9, 11, 12 }, { { 1, -4500, 4500 }, { 1, -3000, 3000 }, { 1, -1500, 1500 } } },
    { "FM",     0x0C, 4, 0, 0x0134, { 0, 0, 0 },   { { 3, 15000, 0 }, { 3, 10000, 0 }, { 3, 7000, 0 } } },
    { "WFM",    0x0F, 5, 0, 0x0110, { 0, 0, 0 },   { { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 } } },
    { "DV",     0x10, 5, 0, 0x0014, { 0, 0, 0 },   { { 3, 15000, 0 }, { 3, 10000, 0 }, { 3, 7000, 0 } } },
};
#define RTTY_MARK  2125
#define RTTY_SHIFT 170
#define G_BASE     0x01841650u              /* word 01 in receive, AF gate closed */
#define G_OPEN     0x00000800u              /* bit 11: AF gate open */
#define G_USB      0x00004000u              /* bit 14: AF to the USB codec */
#define G_HOLD     (G_BASE | 1u)            /* bit 0: receiver hold (level 0, no audio) */
#define G_BTAF     0x00200000u              /* 20261216v05: bit 21 = the receive AF gate into the headset (IC301 L, DAX_DET2 slot 0) */
#define G_BTTONE   0x00400000u              /* 20261216v05: bit 22 = beeps / tones into the headset */
/* 20261216v05 (docs/BT_HEADSET_PLAN.md 2): the Bluetooth headset's audio, set by btsvc.c (rx_bt_route). Headset Only: bit 11 (speaker)
 * clear, bit 21 = what bit 11 would be (squelch open, not muted, not held), bit 22 set, word 52 byte 0 = the headset's own level
 * (0 while muted: the night rule applies to the headset too); Headset & Speaker: bit 11 as always, 21 / 22 as above, word 52 byte 0 =
 * the AF (stock: the main AF in that mode). Off: bits 21 / 22 clear, word 52 = the copy of word 50 as before. word 01 is built HERE only. */
static struct { uint8_t route, lvl, dirty, mic, mic_sent; } BTR = { .mic = 20, .mic_sent = 0xFF };   /* (20261216v07: mic = the headset mic gain dB, 7E 0A) */
#define NWORDS     IFD_NWORDS
static const uint32_t DEFAULTS[NWORDS] = {  /* the block stock sends once after the DSP started (trace) */
    0x00000000, 0x01000200, 0x020000A0, 0x11000000, 0x13000000, 0x20000000, 0x22000000, 0x2300FF00, 0x24000000,
    0x25000000, 0x27000000, 0x4007BDEF, 0x41000000, 0x42000000, 0x43000000, 0x44000000, 0x45000000, 0x46000000,
    0x50000000, 0x51000000, 0x52000000, 0x57000000, 0x58000000, 0x59000000, 0x61000000, 0x62000000, 0x71000000 };

/* ---- the band list (owner 2026-12-08: 630 m is the lowest band; IARU region 1 edges) - the RT-core owns it (API 2.2) */
static const struct band { const char *name; uint32_t lo, hi; } bands[] = {
    { "630m", 472000u, 479000u }, { "160m", 1810000u, 2000000u }, { "80m", 3500000u, 3800000u }, { "60m", 5351500u, 5366500u },
    { "40m", 7000000u, 7200000u }, { "30m", 10100000u, 10150000u }, { "20m", 14000000u, 14350000u }, { "17m", 18068000u, 18168000u },
    { "15m", 21000000u, 21450000u }, { "12m", 24890000u, 24990000u }, { "10m", 28000000u, 29700000u }, { "6m", 50000000u, 52000000u },
    { "4m", 70000000u, 70500000u }, { "2m", 144000000u, 146000000u }, { "70cm", 430000000u, 440000000u },
};
#define NBAND (int)(sizeof bands / sizeof bands[0])
static int band_of(uint32_t hz) { for (int i = 0; i < NBAND; i++) if (hz >= bands[i].lo && hz <= bands[i].hi) return i; return 0xFF; }

/* ---- state */
static struct rxset S;
static struct {
    int on, sq_open, held, muted, tune_ok, caps, state_dirty;
    int lock_pend; uint32_t lock_t0;        /* 20261219: a lock wait in progress (rx_poll's lock_watch finishes it), its start */
    int relock;                             /* 20261221v84: PLL restarts (HF visit) done in this lock wait */
    uint8_t rx, why, usb_af, sql, att;      /* rx: enum o705_rx */
    uint32_t tune_word, ident[6], boot_bytes, t_meter, starts;
    char err[96], tune_why[72];
} R = { .rx = O705_RX_NOT_STARTED, .muted = 1, .usb_af = 1, .caps = -1 };
static uint8_t usb_if_mode;
/* what the operator asked for (kept while RX is off; the night rule: AF 0 + MUTE until changed after power-on) */
static struct { uint32_t hz; uint8_t mode, api_mode, fil, af, rf, agc, nb, nr, pre, att, sql, muted; int16_t width, shift; uint8_t nb_level, nr_level; } W =
    { 7074000u, M_USB, O705_MODE_USB, 2, 0, 255, AGC_MID, 0, 0, 0, 0, 0, 1, 0, 0, 0x80, 0 };
/* 20261218 USB-D (owner: a USB-DATA mode whose settings suit the digital modes): the SSB data modes (USB-D / LSB-D) demodulate as USB /
 * LSB with their own receive profile - AGC FAST, NB off, NR off by default (FT8 / FT4 / WSPR want a quick AGC and no impulse / spectral
 * processing in front of the decoder). Entering a data mode from any other mode puts the operator's AGC / NB / NR aside (VP) and loads the
 * data profile (DP); leaving puts DP aside and gives the operator's back. A change made in the data mode belongs to DP (kept in RAM until
 * power-off). The filter is the SET_MODE command's own (CI-V 26 / the application choose it). Levels (nb_level / nr_level) are shared. */
static struct rxprof { uint8_t agc, nb, nr; } DP = { AGC_FAST, 0, 0 }, VP;
static int data_mode(int api) { return api == O705_MODE_USBD || api == O705_MODE_LSBD; }
static int pbt(int width, int shift);
static void rx_eq_start(void);              /* v21 */
static void rx_eq_poll(void);
struct mif_meter rx_meter;                 /* last status reply (tests) */
int rx_dbm10, rx_floor;                     /* calibrated level of the last reply */
uint32_t rx_last_error_ms;
static void set_rx(int rx);
static int dsp_touched;                     /* the FPGA / DSP side was set up in this run (its RSPI modules have a clock) */
/* M1.5: the scope stream (STREAM_OPEN scope / SCOPE_CFG) and the CW side-tone level (SET_CW practice) */
static struct { int on; uint8_t rate, span, avg; uint32_t seq, sent, xrun, t_chk, seen, t_xrun; uint8_t tx; } SC = { 0, 2, 0, 1, 0, 0, 0, 0, 0, 0, 0 };   /* (v22: tx = the transmit monitor, rx_scope_tx) */
static uint8_t cw_lvl = 100;
static void scope_poll(uint32_t t);
static void health(uint32_t t);
extern int rx_wide_ok;

/* ------------------------------------------------------------------ words from settings (the stock builder) */
static int normal_side(int mode) { return mode == M_LSB || mode == M_CW || mode == M_RTTY; }
static unsigned rx_gain(uint32_t hz, int pre)       /* word 27: stock default rows of the adjust block (P.AMP off / on) */
{
    if (hz < 25000000u) return pre ? 0x37 : 0x4A;
    if (hz < 75000000u) return pre ? 0x31 : 0x38;
    if (hz < 300000000u) return pre ? 0x37 : 0x72;
    return pre ? 0x41 : 0x68;
}
static unsigned af_chan(unsigned af)                /* word 50 / 52 bytes 2, 1 against the AF setting */
{
    static const uint8_t x[6] = { 96, 128, 160, 192, 224, 255 }, y[6] = { 0x80, 0x65, 0x41, 0x2F, 0x2B, 0x28 };
    if (af <= x[0]) return y[0];
    for (int i = 1; i < 6; i++)
        if (af <= x[i]) return (unsigned)((int)y[i - 1] + ((int)y[i] - (int)y[i - 1]) * (int)(af - x[i - 1]) / (int)(x[i] - x[i - 1]));
    return y[5];
}
/* 20261217v03: the tone bytes of word 50 / 52 are capped so a tone stays CLEAN at every AF. The speaker mixer multiplies the tone vector by
 * the fixed factor and level law B of byte 0 BEFORE its limiter (dsp/src/dsp_rx.asm s_bt3: x 3.0, clip 0.7026 on route 1; x 4.11, clip 0.9615
 * otherwise - the same ratio 4.27; the Bluetooth mixer 4.11 / 0.999 is below it). With af_chan alone the side tone (6.0 x trunc(0.7 x byte)
 * / 255) hit the limiter from AF ~100 on: at AF 128..255 a clipped, almost square tone, 3rd harmonic -15..-10 dBc ("CW side tone rasps",
 * owner 2026-12-17; IF-DSP simulation). Cap: peak <= 71 % of the limiter (-3 dB):
 *   side tone  trunc(0.7 x b) <= 0.71 x 255 / (6.0 x 4.27 x law) = 7.066 / law
 *   beep       b <= 0.71 x 255 / (2.1 x 4.27 x law) = 20.19 / law        (BAMP = 2.1 x byte / 255, dsp_rx.asm)
 * law B in Q16 (gen_rx_tables.py law_b): v <= 187: 0.03 v / 255 + 1.8 (v / 255)^3; above: 0.7319 + (v - 187) x 5 / 255. */
static uint32_t lawb_q16(unsigned v)
{
    if (v <= 1u) return 0;
    if (v <= 187u) { uint32_t c = v * v * v / 255u; return (1966u * v) / 255u + c * 117965u / 65025u; }   /* c x 117965 <= 3.03e9: 32 bits */
    return 47966u + (v - 187u) * 1285u;
}
static unsigned tone_byte(unsigned af, unsigned pct, int beep)
{
    unsigned b = af_chan(af);
    uint32_t law = lawb_q16(af);
    if (law) {
        uint32_t cap;
        if (beep) cap = 1323188u / law;                                 /* 20.19 x 65536 */
        else { uint32_t t = 463086u / law; cap = (t * 10u + 6u) / 7u; } /* 7.066 x 65536; the smallest byte with trunc(0.7 x byte) = t */
        if (b > cap) b = cap;
    }
    return b * pct / 100u;
}
static uint32_t w_filter(const struct rxset *s)     /* word 20 (edges) or 21 (narrow / FM); 0 = the mode has none */
{
    const struct mdef *m = &MD[s->mode];
    const struct fdef *f = &m->f[s->fil - 1];
    unsigned nrm = (unsigned)normal_side(s->mode);
    int form = f->form, a = f->a, b = f->b;
    if (s->pb == 1 && (m->flags & 1)) { form = 1; a = s->lo; b = s->hi; }
    else if (form == 2 && a == 0) a = s->pitch;
    if (form == 1) {
        unsigned soft = (unsigned)(s->shape >= 0 ? s->shape : m->soft);
        return 0x20000000u | soft << 23 | nrm << 22 | ((unsigned)((a + 8000) / 25) & 0x1FFu) << 9 | ((unsigned)(b / 25) & 0x1FFu);
    }
    if (form == 2) {
        unsigned soft = s->shape > 0;
        return 0x21000000u | ((unsigned)(a / 5) & 0x1FFFu) << 11 | soft << 10 | nrm << 9 | ((unsigned)(b / 50) & 0x3Fu);
    }
    if (form == 3) return 0x21000000u | ((unsigned)((a - 500) / 500 + 10) & 0x3Fu);
    return 0;
}
static unsigned agc_index(const struct rxset *s) { return s->agc == AGC_OFF ? 0u : (unsigned)MD[s->mode].agc[s->agc - 1] & 0xFu; }
static void build(const struct rxset *s, uint32_t t[NWORDS], const uint32_t *prev)
{
    const struct mdef *m = &MD[s->mode];
    unsigned fl = m->flags, code = (s->mode == M_FM && s->fil != 1) ? 0x0Bu : m->code, cb = tone_byte(s->af, s->tone_pct, 1), cs = tone_byte(s->af, s->tone_pct, 0);
    int bfo = s->mode == M_CW ? s->pitch : s->mode == M_CWR ? -(int)s->pitch
            : s->mode == M_RTTY ? RTTY_MARK : s->mode == M_RTTYR ? -(RTTY_MARK + RTTY_SHIFT) : 0;
    uint32_t f = w_filter(s);
    t[0] = 0x00400006u | (s->agc != AGC_OFF ? 0x100u : 0) | (((fl & 0x08) && s->nb) ? 0x4000u : 0) | (((fl & 0x10) && s->nr) ? 0x2000u : 0)
         | (m->cls == 2 ? 0x800u : 0) | (s->stone ? 0x00200000u : 0);     /* M1.5: the side tone (bit 21 only, never 23) */
    t[1] = prev[1];                                                     /* word 01: gate(), not the block */
    t[2] = 0x020000A0u | (uint32_t)s->route << 8 | (s->hz < 25000000u ? 4u : 0) | ((m->cls != 0 && m->cls != 3) ? 2u : 0) | (m->cls == 3 ? 1u : 0);
    t[3] = 0x11000000u | ((uint32_t)bfo & 0x1FFFu);
    t[4] = 0x13000000u | s->hz / 100u;
    t[5] = f ? f : prev[5];
    t[6] = 0x22000013u | code << 16 | code << 8;
    t[7] = 0x23000000u | (uint32_t)s->rf << 8 | agc_index(s);
    t[8] = 0x24078000u | s->nb_level;
    t[9] = prev[9];                                                     /* (manual notch: not in M1) */
    t[10] = 0x27000000u | rx_gain(s->hz, s->preamp) << 8;
    t[11] = 0x4007BDEFu;
    t[12] = 0x41000000u;
    t[13] = 0x42000000u | ((fl & 0x400) ? 8u << 18 : 0) | ((unsigned)((RTTY_MARK - 1000) / 5) & 0x1FFu) << 9 | (RTTY_SHIFT / 5);
    t[14] = 0x43000000u | ((unsigned)((s->pitch - 300) / 5) & 0x7Fu) << 8;
    t[15] = 0x44000000u;
    t[16] = 0x45800000u;
    t[17] = ((fl & 0x10) && s->nr) ? 0x46000000u | (s->nr_level & 0xFu) : prev[17];
    t[18] = 0x50000000u | cb << 16 | cs << 8 | s->af;
    t[19] = 0x51808064u;
    if (BTR.route == 1) { unsigned ba = W.muted ? 0u : (BTR.lvl * 255u + 50u) / 100u, bb = tone_byte(ba, s->tone_pct, 1), bs = tone_byte(ba, s->tone_pct, 0);   /* 20261216v05: Headset Only */
                          t[20] = 0x52000000u | bb << 16 | bs << 8 | ba; }
    else t[20] = 0x52000000u | cb << 16 | cs << 8 | s->af;
    t[21] = 0x572B2B00u;
    t[22] = 0x58000000u; t[23] = 0x59000000u; t[24] = 0x61000000u; t[25] = 0x62000000u; t[26] = 0x71000000u;
}

/* ------------------------------------------------------------------ the receive guard (main/diag/m_ifdsp.c mif_allowed, no 7E word) */
int rx_allowed(uint32_t w)
{
    static const uint8_t ok[] = { 0x00, 0x01, 0x02, 0x11, 0x12, 0x13, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x27, 0x30, 0x31, 0x40, 0x41, 0x42,
                                  0x43, 0x44, 0x45, 0x46, 0x50, 0x51, 0x52, 0x57, 0x58, 0x59, 0x61, 0x62, 0x6C, 0x71, 0x7E, 0xAB, 0xE0,   /* AB: wide IQ receive (rx_wide_word; AC = transmit samples is not here) */
                                  0xAD, 0xAE };     /* 20261219v06: the FPGA's DV boot buffer (fpga/rtl/dvboot.v; dvdsp.c) - AD / AE since OWN22A (AB / AC in OWN21D / OWN21E clashed with the wide IQ words) */
    static const uint8_t modes[] = { 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x0A, 0x0B, 0x0C, 0x0F, 0x10 };
    uint32_t op = w >> 24, i;
    for (i = 0; i < sizeof ok && ok[i] != op; i++) { }
    if (i == sizeof ok) return 0;
    /* transmit, keyer, TX tone, CW / FSK key, TX modulation; M1.5: bit 21 ALONE (the side tone in receive) only while CW practice
     * runs on a program that reported capability bit 7 (rx_cw_stone) - never bit 23 (main/diag/m_ifdsp.c 08M) */
    if (op == 0x00 && (w & 0x00B98418u) && !((w & 0x00B98418u) == 0x00200000u && rx_cw_stone())) return 0;
    if (op == 0x6C && (((w >> 16) & 0xFFu) > 3u || ((w >> 8) & 0xFFu) > 8u || (w & 0xFFu) > 8u)) return 0;   /* own IF-DSP scope: rate, span, average */
    if (op == 0x02 && (w & 0xB0u) != 0xA0u) return 0;                   /* the FPGA's boot-select field stays at "run" */
    if (op == 0x22) {
        uint32_t txm = (w >> 16) & 0xFFu, rxm = (w >> 8) & 0xFFu, lo = w & 0xFFu;
        for (i = 0; i < sizeof modes && modes[i] != rxm; i++) { }
        if (txm != rxm || i == sizeof modes || (lo != 0x00u && lo != 0x13u && lo != 0x19u)) return 0;
    }
    if (op == 0x40 && w != 0x4007BDEFu) return 0;
    if ((op == 0x58 || op == 0x59) && (w & 0x00FFFFFFu)) return 0;      /* TX audio level / monitor */
    if (op == 0xE0 && (w & 0x00FFFFF8u)) return 0;
    if (op == 0xAD && (w & 0x00FCFFFFu)) return 0;                     /* AD 0f 00 00: f bits 0 serve, 1 clear (OWN21E) */
    if (op == 0xAE && (w & 0x00F00000u)) return 0;                     /* AE 0a aa dd: address < 4096 (OWN21E) */
    if (op == 0x7E) {                       /* our extension words (dsp/CONTRACT.md 7): v21 7E 09 (the receive equalizer); M3: 7E 00 query,
                                             * 7E 01 mm xx (IQ stream: mm 0..3 or FF = query, xx stream 0..2), 7E 03 receive options. NEVER 7E 02
                                             * (the transmit data source) or any other 7E word from the receive side */
        uint32_t sub = (w >> 16) & 0xFFu, mm = (w >> 8) & 0xFFu;
        if (sub == 0x01u) return (mm <= 3u || mm == 0xFFu) && (w & 0xFFu) <= 2u;
        if (sub == 0x57u) return mm <= 3u && !(w & 0xFFu);          /* wide IQ: the IF-DSP route word 7E 57 0m 00 (never 7E 58 = the transmit route) */
        if (sub == 0x0Au) return mm == 0u && (w & 0xFFu) <= 30u;      /* 20261216v07: 7E 0A 00 gg, the BT MOD (headset mic) gain 0..30 dB (25Q) */
        if (sub == 0x0Bu) return (w & 0x0E00u) == 0u && ((w >> 12) & 0xFu) <= 3u;   /* 20261218: 7E 0B the receive tone squelch (kind 0..3, bits 8..0) */
        if (sub == 0x0Cu) return mm == 0u && (w & 0xFFu) <= 3u;       /* 20261219v12: 7E 0C 00 0m, the microphone to DCX_REC (IF-DSP 27A; rtcore/apath.c); 20261225 bit 1 the recorder (27C, rec.c) */
        if (sub == 0x0Du) return mm == 0u && (w & 0xFFu) <= 3u;       /* 20261219v12: 7E 0D 00 vv, DCR_PLAY to the speaker / the demodulator muted (27A; apath.c) */
        if (sub == 0x0Fu) return mm == 0u && (w & 0xFFu) <= 1u;
        return sub == 0x00u || sub == 0x03u || sub == 0x09u;
    }
    return 1;
}
/* 20261219v02 (dvdsp.c): one word for the FPGA's DV boot buffer (AD / AE since OWN22A; the IF-DSP drops both opcodes) through the receive link's
 * flow control (HSK0), while the receiver runs; 0 = sent */
int rx_fpga_word(uint32_t w)
{
    if (!R.on || ((w >> 24) != 0xADu && (w >> 24) != 0xAEu)) return -1;
    return ifd_put_once(w) == IFD_OK ? 0 : -1;  /* (20261219v04: never twice - ifd_put resends when HSK0 rises under a word) */
}
uint32_t rx_refused_n;
static void refused_say(uint32_t w) { rx_refused_n++; log_printf("rx: word %08x refused by the receive guard: not sent", w); }

/* ------------------------------------------------------------------ word 01, hold, lock */
static int put(uint32_t w) { return ifd_put(w); }
static int diff(void) { uint32_t t[NWORDS]; int n = 0; build(&S, t, ifd.w); for (int i = 0; i < NWORDS; i++) if (i != 1 && t[i] != ifd.w[i]) n++; return n; }
static int sync(void) { uint32_t t[NWORDS]; build(&S, t, ifd.w); return ifd_sync(t); }
static int gate(uint32_t w)
{
    w = (w & ~(G_USB | G_BTAF | G_BTTONE)) | (R.usb_af ? G_USB : 0);
    if (BTR.route) {                                                    /* 20261216v05: the headset */
        w |= G_BTTONE | ((w & G_OPEN) ? G_BTAF : 0);
        if (BTR.route == 1) w &= ~G_OPEN;                               /* Headset Only: the speaker gate closed (bit 12 beeps stays) */
    }
    return ifd_word01(w);
}
static uint32_t gate_word(void) { return G_BASE | ((R.sq_open && !R.muted) ? G_OPEN : 0) | (R.held ? 1u : 0); }
/* 20261219 (owner bug: a 100 kHz step into a frequency the PLL cannot lock on stalled the main loop 300 ms each): the lock wait no
 * longer blocks. Below IFD_F_LOCK, or locked at once: released now. Otherwise the hold stays (word 01 bit 0, as before) and lock_watch()
 * releases it in a later pass when UNLK reads locked - or reports HELD after RX_LOCK_MS (the old wait's 300 ms, ifdsp.c LOCK_MS). The
 * state shown in the wait stays RUNNING: the same as the old wait that ended locked a few ms later. */
#define RX_LOCK_MS 300u
uint32_t rx_lock_waits, rx_lock_timeouts;  /* (tests) */
/* 20261221v84 (radio, v61..v83, sub 2.12: booted with the dial at 50..70 MHz the LMX2571 never locked - HELD for minutes, also across
 * retunes inside 50..70 MHz - until the dial visited HF once; from then on 50 / 70 MHz locked). The HF visit is FD 15 below 25 MHz (the
 * sub firmware powers the PLL down) and the next FD 15 from 25 MHz up then runs the FULL restart (RESET, the whole start-up set, the LO
 * registers, FCAL; sub/subfw/op.c tune) instead of only the LO registers + FCAL. Recovery here: a lock wait that times out does the same
 * - FD 15 on RX_RELOCK_HZ, FD 15 on the frequency again - and waits once more, at most RX_RELOCK_N times, before HELD. */
#define RX_RELOCK_N 2
#define RX_RELOCK_HZ 7074000u
uint32_t rx_relocks;                        /* (tests) */
static int tune(uint32_t hz);
static void tune_say(void);
/* 20261221 (sub 2.12 rebuilt: the first FD 15 after boot primes the LMX2571, sub/subfw/op.c pll_prime): the radio has to show that
 * the relock above is no longer needed. The first lock since boot is logged with the counters, and so is every lock that needed a
 * restart; console `status` line "pll:" (rx_pll_describe). Pass on the radio: "relocks 0" after a boot on 50..70 MHz. */
uint32_t rx_first_lock_hz, rx_first_lock_ms;     /* (tests, console) the first lock since boot: frequency, ms from the tune */
static void lock_say(uint32_t hz, uint32_t dt)
{
    if (rx_first_lock_hz && !R.relock) return;
    if (!rx_first_lock_hz) { rx_first_lock_hz = hz; rx_first_lock_ms = dt; }
    log_printf("rx: PLL locked at %u Hz %u ms after the last tune (%d restart(s) in this wait; since boot: lock waits %u, relocks %u, HELD %u)",
               hz, dt, R.relock, rx_lock_waits, rx_relocks, rx_lock_timeouts);
}
int rx_pll_describe(char *o, int cap)
{
    if (!rx_first_lock_hz) return snprintf_(o, cap, "no lock yet since boot; lock waits %u, relocks %u, HELD %u", rx_lock_waits, rx_relocks, rx_lock_timeouts);
    return snprintf_(o, cap, "first lock at %u Hz after %u ms; lock waits %u, relocks %u (PLL restarts through %u Hz), HELD %u", rx_first_lock_hz,
                     rx_first_lock_ms, rx_lock_waits, rx_relocks, RX_RELOCK_HZ, rx_lock_timeouts);
}
static void lock_begin(uint32_t hz)
{
    ifd_lock_reset();
    R.lock_pend = 0;
    if (hz < IFD_F_LOCK) { R.held = 0; return; }
    if (ifd_pll_locked()) { R.relock = 0; lock_say(hz, 0); R.held = 0; return; }
    R.relock = 0;
    R.held = 1; R.lock_pend = 1; R.lock_t0 = ms_now(); rx_lock_waits++;
}
static int release(void)
{
    int r;
    lock_begin(S.hz);
    if (!R.held && (r = gate(G_BASE)) != IFD_OK) return r;
    return gate(gate_word());
}
static void lock_watch(void)
{
    if (R.lock_pend) {                                                  /* 20261219: the lock wait of the last tune */
        if (ifd_pll_locked()) { lock_say(S.hz, ms_now() - R.lock_t0); R.lock_pend = 0; R.held = 0; if (gate(G_BASE) == IFD_OK) (void)gate(gate_word()); set_rx(O705_RX_RUNNING); return; }
        if (ms_now() - R.lock_t0 < RX_LOCK_MS) return;
        if (R.relock < RX_RELOCK_N && S.hz >= IFD_F_LOCK) {            /* 20261221v84: the HF visit, then wait again */
            R.relock++; rx_relocks++;
            log_printf("rx: PLL not locked within %u ms at %u Hz: PLL restart through %u Hz (%d of %d)", RX_LOCK_MS, S.hz, RX_RELOCK_HZ, R.relock, RX_RELOCK_N);
            tune(RX_RELOCK_HZ); tune(S.hz);
            if (!R.tune_ok) tune_say();
            ifd_lock_reset(); R.lock_t0 = ms_now();
            return;
        }
        R.lock_pend = 0; rx_lock_timeouts++; set_rx(O705_RX_HELD);
        log_printf("rx: HELD: PLL not locked within %u ms at %u Hz", RX_LOCK_MS, S.hz);
        return;
    }
    switch (ifd_lock_watch(S.hz, 0, R.held)) {
    case IFD_LOCK_BACK: R.held = 0; set_rx(O705_RX_RUNNING); if (gate(gate_word()) == IFD_OK) log_printf("rx: PLL locked at %u Hz: hold taken back", S.hz); break;
    case IFD_LOCK_LOST: R.held = 1; set_rx(O705_RX_HELD); if (gate(gate_word()) == IFD_OK) log_printf("rx: HELD: PLL unlocked at %u Hz", S.hz); break;
    }
}

/* ------------------------------------------------------------------ tuning through the sub-CPU (open sub-CPU firmware only) */
/* 20261217v09: the open sub firmware's version, asked ONCE (it was asked with every tune: FD 01 before each FD 15). A version query
 * that failed - no answer in 300 ms, or another frame of the shared link taken for it - made tune() send FD 14 (the tuning word
 * WITHOUT the first LO, sub firmware 1.x): below 25 MHz harmless, from 25 MHz up the LMX2571 was never programmed and the receiver
 * stayed HELD until the next retune (fw-rx smeter_pavg_vhf with 25S: 14.074 -> 144.174 MHz held for good, FD 01 then FD 14 in the
 * sub-CPU model). Now: cached while the sub-CPU link is up; unknown -> asked; still unknown -> this tune fails visibly (NOT tuned,
 * the next tune asks again) instead of a wrong command. */
#define RX_OPT_7E03 0x7E030015u     /* 20261217v10: 7E 03 receive options sent at every receiver start (see rx_start) */
static int sub_ver_cache = -1;
/* 20261221 (radio, out/radio2/pll_reboot_prime_2026-12-21.txt): a main-CPU restart without FB A3 (console `reboot` / `bootmenu`, REBOOT_BL,
 * a watchdog or fault reset) leaves the sub-CPU running (H3R3V) with its PLL state - started, on, the old LO - and the LMX2571 chip
 * enable high, while PWRS, and with it the TCXO X411 = the LMX2571's OSCin (SM p.82, p.90), went off with the main CPU. The first FD 15
 * on the same frequency then writes no PLL word (LO unchanged): no new VCO calibration on the returned reference, UNLK stays low, and
 * the v84 relock had to restart it 300 ms later (15 of 15 warm reboots). So the first FD 15 of every sub-CPU link (main start, or
 * the link back after it was down) is preceded by FD 12 PLL_OFF (since sub 1.00: chip enable low, the sub forgets its PLL state):
 * the FD 15 then is the sub's first start - primed by sub 2.12 rebuilt (sub/subfw/op.c pll_prime), the sequence that locked on
 * the radio. The same start as after a power-on, whatever state the sub-CPU was left in. The v84 relock stays as the fallback. */
static int pll_fresh;                       /* FD 12 sent on this link */
uint32_t rx_pll_offs;                       /* (tests) FD 12 sent */
int rx_sub_version(void)                    /* 20261218v13: the cached open sub firmware version (FD 01 asked only while unknown; the
                                             * link going down forgets it) - tune() and tx.c tx_arm (which asked FD 01 at every arm and
                                             * refused the key "sub-CPU" when that one answer was missed: fw-tx tone_key on v12) */
{
    if (!hmi_sub_ok || sub_fw_open != 1) { sub_ver_cache = -1; pll_fresh = 0; return -1; }
    if (sub_ver_cache < 0) { int v = sub_open_version(300); if (v >= 0) sub_ver_cache = v; }
    return sub_ver_cache;
}
/* 20261219v13 (radio: RDS fails on 89.8 / 90.0 / 96.0 MHz, decodes on 95.8 / 97.7): with ICOM's first-LO plan (LO in 1 MHz steps)
 * a signal on a whole MHz sits on the edge of the 38.35..39.35 MHz IF window (SM p.76) and wide signals (WFM MPX, RDS, DATV, wide
 * IQ) are cut. The open sub firmware 2.12 tunes with the centred plan when FD 15 carries a fifth byte 1: IF 38.85 MHz +- 100 kHz
 * (sub/subfw/ifplan.h, shared here: the NCO-only retune needs to know when the LO changes, the IF notch TRAPV where the IF is).
 * Older sub firmware: four bytes, ICOM's plan. The plan stays in the sub-CPU for the transmitter's stock frames. */
static unsigned if_plan;                    /* IFP_* of the last tune */
unsigned rx_if_plan(void) { return if_plan; }
int rx_sub_tune_args(uint32_t hz, uint8_t a[5])
{
    int v = rx_sub_version();
    a[0] = (uint8_t)(hz >> 24); a[1] = (uint8_t)(hz >> 16); a[2] = (uint8_t)(hz >> 8); a[3] = (uint8_t)hz;
    if (v < SUB_OPEN_V212) { if_plan = IFP_STOCK; return 4; }
    if_plan = IFP_CENTRED; a[4] = (uint8_t)IFP_CENTRED;
    return 5;
}
uint32_t rx_lo_mismatch;                    /* (tests) replies whose LO is not the plan's */
static uint32_t if_lo_seen, if_hz_seen;     /* 20261220: the LO the sub-CPU reported at the last tune (FD 15) and its frequency */
int rx_if_describe(char *o, int cap)        /* 20261220 (console `status` "if:"): the IF plan in use, the sub version, LO, word, IF */
{
    int v = rx_sub_version();
    if (!if_hz_seen) return snprintf_(o, cap, "no tune yet (sub %x.%02x)", v >= 0 ? v >> 8 : 0, v >= 0 ? v & 0xFF : 0);
    if (if_hz_seen < IFP_F_DIRECT) return snprintf_(o, cap, "%u Hz: direct sampling, no LO (sub %x.%02x, plan %s); word %u Hz", if_hz_seen,
                                                    v >> 8, v & 0xFF, if_plan == IFP_CENTRED ? "centred" : "stock", R.tune_word);
    return snprintf_(o, cap, "%u Hz: plan %s (sub %x.%02x), LO %u Hz, word %u Hz, IF %u Hz%s", if_hz_seen, if_plan == IFP_CENTRED ? "centred" : "stock",
                     v >> 8, v & 0xFF, if_lo_seen, R.tune_word, if_lo_seen - if_hz_seen,
                     if_lo_seen != ifp_lo(if_hz_seen, if_plan) || R.tune_word != ifp_word(if_hz_seen, if_plan) ? " - NOT the plan's" : "");
}
static int tune(uint32_t hz)
{
    static uint8_t rep[SUB_REPLY];
    char id[13]; uint8_t a[5], d[12], st = 0xFF, c; int k, v, na; unsigned plan0 = if_plan;
    R.tune_ok = 0; R.tune_word = 0;
    if (!hmi_sub_ok) { sub_ver_cache = -1; pll_fresh = 0; snprintf_(R.tune_why, sizeof R.tune_why, "the sub-CPU link is not up"); return 0; }
    if (sub_fw_open != 1) {
        id[0] = 0;
        if (sub_fw_open < 0) sub_read_ident(rep, id, 300);
        if (sub_fw_open != 1) {
            snprintf_(R.tune_why, sizeof R.tune_why, sub_fw_open < 0 ? "the sub-CPU gives no identity" : "the sub-CPU runs ICOM's firmware '%s': not driven (open sub firmware needed)", id);
            return 0;
        }
    }
    v = rx_sub_version();
    if (v < 0) { snprintf_(R.tune_why, sizeof R.tune_why, "FD 01: the sub-CPU did not report its version"); return 0; }
    na = rx_sub_tune_args(hz, a);
    c = v >= SUB_OPEN_V2 ? SD_TUNE : SD_FPGA_FREQ;                         /* 2.00 and later: tuning word AND first LO (FD 15) */
    if (c != SD_TUNE) na = 4;
    if (c == SD_TUNE && !pll_fresh) {                                      /* 20261221: a fresh PLL start on every link (above) */
        uint8_t d0[4], s0 = 0xFF; int k0 = sub_diag(SD_PLL_OFF, 0, 0, d0, sizeof d0, &s0, 300);
        pll_fresh = 1; rx_pll_offs++;
        if (k0 < 0 || s0) log_printf("rx: FD 12 PLL_OFF before the first tune not taken (%s, status %02x): the PLL starts from the state it was left in", k0 < 0 ? sub_err(k0) : "answered", s0);
        else log_printf("rx: FD 12 PLL_OFF before the first tune on this sub-CPU link: the LMX2571 starts afresh (sub-CPU %x.%02x)", v >> 8, v & 0xFF);
    }
    k = sub_diag(c, a, na, d, sizeof d, &st, 300);
    if (k < 0) { snprintf_(R.tune_why, sizeof R.tune_why, "FD %02x: %s", c, k == SUB_E_NOREQ ? "no answer from the sub-CPU" : sub_err(k)); return 0; }
    if (st || k < 4) { snprintf_(R.tune_why, sizeof R.tune_why, "FD %02x: status %02x, %d data bytes", c, st, k); return 0; }
    R.tune_word = (uint32_t)d[0] << 24 | (uint32_t)d[1] << 16 | (uint32_t)d[2] << 8 | d[3];
    R.tune_ok = 1;
    if (c == SD_TUNE && k >= 8) {                                          /* the LO it set: the plan's (ifplan.h) - else say so */
        uint32_t lo = (uint32_t)d[4] << 24 | (uint32_t)d[5] << 16 | (uint32_t)d[6] << 8 | d[7];
        if_lo_seen = lo; if_hz_seen = hz;
        if (lo != ifp_lo(hz, if_plan) || R.tune_word != ifp_word(hz, if_plan)) {
            if (!rx_lo_mismatch++) log_printf("rx: the sub-CPU's LO %u / word %u at %u Hz is not the IF plan's (%u / %u)", lo, R.tune_word, hz, ifp_lo(hz, if_plan), ifp_word(hz, if_plan));
        }
    }
    if (if_plan != plan0 && hz >= IFP_F_DIRECT) (void)rfp_dac_refresh();   /* the IF notch (TRAPV, 25..30 / 50..74.8 MHz) follows the IF: plan known only now */
    return 1;
}
static void tune_say(void)
{
    if (R.tune_ok) log_printf("rx: FPGA tuning word %08x given to the FPGA by the sub-CPU", R.tune_word);
    else log_printf("rx: NOT tuned - FPGA tuning word not sent: %s", R.tune_why);
}

/* ------------------------------------------------------------------ the receive RF path follows the frequency */
static int pre_cut(uint32_t dial)                  /* 20261220: the P.AMP lockout (o705api.h O705_PRE_MIN_HZ) - P.AMP off, not back by itself */
{
    if (dial >= O705_PRE_MIN_HZ || !W.pre) return 0;
    W.pre = 0; R.state_dirty = 1;
    log_printf("rx: P.AMP off below %u kHz (%u Hz)", O705_PRE_MIN_HZ / 1000u, (unsigned)dial);
    return 1;
}
static int rf_follow(uint32_t hz)                  /* the rfp_tune() result (v10: RFP_T_ROW = the RF row changed) */
{
    int r = rfp_tune(hz);
    if (r == RFP_T_ROW) {                               /* a row change: pre-amplifier / attenuator off (as `band`), then what was asked */
        if (W.pre && rfp_set_preamp(W.pre)) log_printf("rx: PRE not set: %s", rfp_error());
        if (W.att && hz < 74800000u && rfp_set_att(1)) log_printf("rx: ATT not set: %s", rfp_error());
    } else if (r != RFP_T_FAIL && !W.pre && rfp_preamp() && rfp_set_preamp(0)) log_printf("rx: PRE not cleared: %s", rfp_error());   /* (the P.AMP lockout, pre_cut) */
    if (r == RFP_T_FAIL) log_printf("rx: RF front end NOT set (%s): nothing reaches the receiver", rfp_error());
    S.preamp = rfp_preamp() != 0;
    return r;
}

/* ------------------------------------------------------------------ S-meter (docs/SMETER_CAL.md, main/diag/m_meter.c smcal) */
/* 20261220 (docs/SMETER_CAL.md "Method"): rows generated by tools/smeter_fit.py from the HP 8642B sweeps - the RF front end's own row
 * edges (rfpath.c) split at the measured frequencies; OFF dBm (PRE off), PRE / PRE2 dB (the reading rises by it with P.AMP1 / P.AMP2),
 * ATT dB (0 = no attenuator, V/UHF), x 10; src = where OFF came from (SMC_MEAS this sweep, SMC_INTERP log-f between measured rows,
 * SMC_C1209 the 2026-12-09 direct calibration - kept from 150 MHz up: the later HP->pad path read UHF low). */
enum { SMC_MEAS, SMC_INTERP, SMC_C1209 };
static const struct { uint32_t hi; int16_t off, pre, pre2, att; uint8_t src; } smcal[] = {
    /* SMCAL-BEGIN (tools/smeter_fit.py table) */
    {      34641u,  -905, -113, -101,  192, SMC_MEAS },   /* 0.03-0.03464 MHz: 0.03 MHz */
    {      44721u,  -954, -113, -101,  192, SMC_MEAS },   /* 0.03464-0.04472 MHz: 0.04 MHz */
    {      54772u,  -990,  -87,  -78,  192, SMC_MEAS },   /* 0.04472-0.05477 MHz: 0.05 MHz */
    {      64807u, -1016,  -50,  -41,  192, SMC_MEAS },   /* 0.05477-0.06481 MHz: 0.06 MHz */
    {      74833u, -1036,  -31,  -20,  192, SMC_MEAS },   /* 0.06481-0.07483 MHz: 0.07 MHz */
    {      84852u, -1055,  -20,   -3,  192, SMC_MEAS },   /* 0.07483-0.08485 MHz: 0.08 MHz */
    {      94868u, -1067,    1,   24,  193, SMC_MEAS },   /* 0.08485-0.09487 MHz: 0.09 MHz */
    {     104880u, -1075,   20,   44,  193, SMC_MEAS },   /* 0.09487-0.1049 MHz: 0.1 MHz */
    {     114891u, -1083,   36,   61,  194, SMC_MEAS },   /* 0.1049-0.1149 MHz: 0.11 MHz */
    {     124899u, -1091,   48,   73,  194, SMC_MEAS },   /* 0.1149-0.1249 MHz: 0.12 MHz */
    {     133697u, -1096,   58,   84,  194, SMC_MEAS },   /* 0.1249-0.1337 MHz: 0.13 MHz */
    {     138744u, -1097,   65,   92,  194, SMC_MEAS },   /* 0.1337-0.1387 MHz: 0.1375 MHz */
    {     144913u, -1100,   65,   92,  194, SMC_MEAS },   /* 0.1387-0.1449 MHz: 0.14 MHz */
    {     157321u, -1103,   72,   98,  195, SMC_MEAS },   /* 0.1449-0.1573 MHz: 0.15 MHz */
    {     172336u, -1108,   78,  106,  195, SMC_MEAS },   /* 0.1573-0.1723 MHz: 0.165 MHz */
    {     189736u, -1112,   82,  110,  195, SMC_MEAS },   /* 0.1723-0.1897 MHz: 0.18 MHz */
    {     223606u, -1112,   89,  118,  195, SMC_MEAS },   /* 0.1897-0.2236 MHz: 0.2 MHz */
    {     273861u, -1115,   96,  126,  195, SMC_MEAS },   /* 0.2236-0.2739 MHz: 0.25 MHz */
    {     377491u, -1116,  102,  135,  194, SMC_MEAS },   /* 0.2739-0.3775 MHz: 0.3 MHz */
    {     689202u, -1111,  110,  152,  194, SMC_MEAS },   /* 0.3775-0.6892 MHz: 0.475 MHz */
    {    1600000u, -1112,  110,  156,  204, SMC_MEAS },   /* 0.6892-1.6 MHz: 1 MHz */
    {    2000000u, -1114,  109,  155,  195, SMC_MEAS },   /* 1.6-2 MHz: 1.84 MHz */
    {    3400000u, -1113,  110,  156,  198, SMC_INTERP },   /* 2-3.4 MHz: no point (OFF interp) */
    {    4700000u, -1112,  110,  157,  200, SMC_MEAS },   /* 3.4-4.7 MHz: 3.6 MHz */
    {    6000000u, -1119,  109,  153,  202, SMC_MEAS },   /* 4.7-6 MHz: 5.357 MHz */
    {    6900000u, -1107,  111,  155,  200, SMC_INTERP },   /* 6-6.9 MHz: no point (OFF interp) */
    {    7300001u, -1101,  112,  156,  199, SMC_MEAS },   /* 6.9-7.3 MHz: 7.074 MHz */
    {    8000000u, -1103,  111,  154,  199, SMC_INTERP },   /* 7.3-8 MHz: no point (OFF interp) */
    {   11000000u, -1112,  106,  150,  199, SMC_MEAS },   /* 8-11 MHz: 10.136 MHz */
    {   13900000u, -1108,  106,  151,  197, SMC_INTERP },   /* 11-13.9 MHz: no point (OFF interp) */
    {   14350001u, -1105,  105,  151,  196, SMC_MEAS },   /* 13.9-14.35 MHz: 14.074 MHz */
    {   15000000u, -1106,  106,  152,  197, SMC_INTERP },   /* 14.35-15 MHz: no point (OFF interp) */
    {   20000000u, -1113,  110,  157,  201, SMC_MEAS },   /* 15-20 MHz: 18.1 MHz */
    {   20900000u, -1102,  109,  154,  201, SMC_INTERP },   /* 20-20.9 MHz: no point (OFF interp) */
    {   21450001u, -1099,  109,  153,  201, SMC_MEAS },   /* 20.9-21.45 MHz: 21.074 MHz */
    {   22000000u, -1099,  109,  153,  201, SMC_INTERP },   /* 21.45-22 MHz: no point (OFF interp) */
    {   25000000u, -1099,  110,  155,  201, SMC_MEAS },   /* 22-25 MHz: 24.915 MHz */
    {   26000000u, -1088,  117,  162,  201, SMC_INTERP },   /* 25-26 MHz: no point (OFF interp) */
    {   27017105u, -1079,  123,  168,  200, SMC_MEAS },   /* 26-27.02 MHz: 26 MHz */
    {   30000000u, -1080,  122,  167,  201, SMC_MEAS },   /* 27.02-30 MHz: 28.074 MHz */
    {   33000000u, -1081,  121,  166,  201, SMC_INTERP },   /* 30-33 MHz: no point (OFF interp) */
    {   40000000u, -1083,  120,  165,  201, SMC_INTERP },   /* 33-40 MHz: no point (OFF interp) */
    {   45000000u, -1084,  119,  164,  201, SMC_INTERP },   /* 40-45 MHz: no point (OFF interp) */
    {   50000000u, -1085,  118,  163,  201, SMC_INTERP },   /* 45-50 MHz: no point (OFF interp) */
    {   52123910u, -1086,  118,  162,  200, SMC_MEAS },   /* 50-52.12 MHz: 50.313 MHz */
    {   60000000u, -1085,  116,  163,  201, SMC_MEAS },   /* 52.12-60 MHz: 54 MHz */
    {   64878655u, -1053,  103,  151,  198, SMC_MEAS },   /* 60-64.88 MHz: 60 MHz */
    {   72051342u, -1005,  104,  152,  195, SMC_MEAS },   /* 64.88-72.05 MHz: 70.154 MHz */
    {   74800000u,  -982,  135,  182,  213, SMC_MEAS },   /* 72.05-74.8 MHz: 74 MHz */
    {   93808315u, -1229,  133,  133,    0, SMC_MEAS },   /* 74.8-93.81 MHz: 88 MHz */
    {  108000000u, -1239,  127,  127,    0, SMC_MEAS },   /* 93.81-108 MHz: 100 MHz */
    {  137000000u, -1220,  132,  132,    0, SMC_MEAS },   /* 108-137 MHz: 118 MHz */
    {  140541232u, -1230,  126,  126,    0, SMC_MEAS },   /* 137-140.5 MHz: 137 MHz */
    {  149489029u, -1229,  131,  131,    0, SMC_MEAS },   /* 140.5-149.5 MHz: 144.174 MHz */
    {  164225454u, -1220,  136,  136,    0, SMC_MEAS },   /* 149.5-164.2 MHz: 155 MHz */
    {  186080627u, -1200,  112,  112,    0, SMC_MEAS },   /* 164.2-186.1 MHz: 174 MHz */
    {  200000000u, -1108,  163,  163,    0, SMC_MEAS },   /* 186.1-200 MHz: 199 MHz */
    {  415775901u, -1194,  154,  154,    0, SMC_MEAS },   /* 400-415.8 MHz: 400 MHz */
    {  436069444u, -1181,  155,  155,    0, SMC_MEAS },   /* 415.8-436.1 MHz: 432.174 MHz */
    {  454268642u, -1174,  156,  156,    0, SMC_MEAS },   /* 436.1-454.3 MHz: 440 MHz */
    { 0xFFFFFFFFu, -1056,  156,  156,    0, SMC_MEAS },   /* 454.3-470 MHz: 469 MHz */
    /* SMCAL-END */
};
#define SM_ROWS  (int)(sizeof smcal / sizeof smcal[0])
#define SM_ROWS_MAX 64                      /* (the PAVG offsets; app/menu.c MENU_CAL_ROWS the MENU rows) - 20261220: 61 rows with the 30-300 kHz sweep */
_Static_assert(SM_ROWS <= SM_ROWS_MAX, "smcal: more rows than SM_ROWS_MAX");
static int sm_row(uint32_t hz) { int r = 0; while (hz >= smcal[r].hi && r < SM_ROWS - 1) r++; return r; }
int rx_smeter_dbm10(uint32_t hz, unsigned raw, int pre, int att)        /* tenths of a dBm; raw below O705_SM_FLOOR_RAW = the floor */
{
    int r = sm_row(hz), fl = raw < O705_SM_FLOOR_RAW, d;
    d = (int)((fl ? O705_SM_FLOOR_RAW : raw) * 10000u / 5175u) + smcal[r].off;     /* raw / 5.175 dB, in tenths */
    if (pre) d -= pre == 2 ? smcal[r].pre2 : smcal[r].pre;          /* (20261220: P.AMP2 its own column) */
    if (att) d += smcal[r].att;
    return d;
}
/* ---- v13: below the raw floor, the IF-DSP's PAVG (debug word E0000010 of our program, IEEE float, power). Radio 2026-12-13, 7.074 MHz,
 * 24D, HP 8642B: 10 log10(PAVG) = 0.97 x dBm - 3.7 (PRE off), linear +-0.7 dB from -115 to -80 dBm, floor ~ -121 dBm
 * (out/radio2/pavg_cal.txt; PRE on gave the same PAVG). Level = P / 0.97 + offset, offset self-calibrated where the raw detector is
 * valid too (raw >= 40 and <= -80 dBm: offset += (S_cal - level) / 16 per reading) per band row x PRE / ATT, starting at 3.7 / 0.97 dB
 * (+ the row's ATT dB with the attenuator). Below raw 30 the level is shown as PAVG gives it (v97; before: down to the PAVG floor + 3 dB, floor = the smoothed
 * PAVG's running minimum, rising 0.08 dB/s, below that "<=" at that value). All integer (no float in this image). */
static const uint32_t l2t[65] = {          /* (v23: uint32_t - l2t[64] = 65536 was 0 in uint16_t: the last mantissa interval read wrong) */
    0, 1466, 2909, 4331, 5732, 7112, 8473, 9814, 11136, 12440, 13727, 14996, 16248, 17484, 18704, 19909, 21098,
    22272, 23433, 24579, 25711, 26830, 27936, 29029, 30109, 31178, 32234, 33279, 34312, 35334, 36346, 37346, 38336, 39316, 40286, 41246,
    42196, 43137, 44068, 44990, 45904, 46809, 47705, 48593, 49472, 50344, 51207, 52063, 52911, 53751, 54584, 55410, 56229, 57040, 57845,
    58643, 59434, 60219, 60997, 61769, 62534, 63294, 64047, 64794, 65536 };          /* log2(1 + i / 64) x 65536 */
#define PV_BAD (-0x7FFFFFFF)
int rx_pavg_db100(uint32_t f)               /* 10 log10 of a positive normal IEEE float, hundredths of a dB; PV_BAD otherwise (tests call it) */
{
    uint32_t e = (f >> 23) & 0xFFu, m = f & 0x7FFFFFu, i = m >> 17;
    int32_t l2;
    if ((f >> 31) || !e || e == 0xFFu) return PV_BAD;
    l2 = ((int32_t)e - 127) * 65536 + (int32_t)l2t[i] + (int32_t)(((l2t[i + 1] - l2t[i]) * ((m >> 1) & 0xFFFFu)) >> 16);
    return (int)((int64_t)l2 * 30103 / (65536 * 100));
}
#define PV_OFF0 381                         /* hundredths: 3.7 / 0.97 dB */
#define PV_ST   6                           /* v97: offset states a row: P.AMP 0 / 1 / 2, the same with ATT */
static struct { int ok, p100, floor100, key, d_last, d_prev, cal_prev; uint32_t t_ok, reads, bad, cal_n; int16_t off[SM_ROWS_MAX][PV_ST]; uint8_t init; } PV;
int rx_ext_dbm10, rx_ext_flags;             /* the last reading sent (console, tests) */
/* M3 (owner report: S6 with no signal on 144 / 432 MHz): the PAVG offset is kept per smcal row (not per band row) and starts at the 7 MHz
 * calibration moved by the row's analog gain difference of the raw-detector table (smcal off, tenths -> hundredths): 144 MHz -12.9 dB,
 * 432 MHz -8.1 dB, HF rows within +-1.5 dB. Before, every row started at the 7 MHz value and self-calibration needs a signal. */
/* v97 (owner 2026-12-22: 70 MHz stuck at "<=S6"): the P.AMP's gain is in PAVG as in the raw detector (radio, out/mds_70m_1543.txt,
 * mds_v95_main.txt: 14.074 MHz PRE1 +10.5 / PRE2 +15.1 dB, 70.2 MHz PRE1 +10 dB on PAVG), so the offset starts at the row's PRE / PRE2 /
 * ATT terms of the raw table (was: PRE ignored - P.AMP read 10-15 dB high below the raw floor - and ATT a fixed 20 dB) and is kept per
 * P.AMP level: st = P.AMP 0 / 1 / 2 (+ 3 with ATT), the key = row << 3 | st */
static int pv_st(void) { int p = rfp_preamp(); return (p > 2 ? 2 : p < 0 ? 0 : p) + (rfp_att() ? 3 : 0); }
static int pv_key(void) { return sm_row(S.hz) << 3 | pv_st(); }
int rx_pv_off0(int r, int st)               /* (the 7.074 MHz row, P.AMP off: where PV_OFF0 was calibrated) */
{
    int p = st % 3, o = PV_OFF0 + (smcal[r].off - smcal[sm_row(7074000u)].off) * 10;
    if (p) o -= (p == 2 ? smcal[r].pre2 : smcal[r].pre) * 10;
    if (st >= 3) o += smcal[r].att * 10;
    return o;
}
static void pv_poll(uint32_t t)
{
    uint32_t v; int d, k;
    if (!PV.init) {
        for (int r = 0; r < SM_ROWS; r++) for (int st = 0; st < PV_ST; st++) PV.off[r][st] = (int16_t)rx_pv_off0(r, st);
        PV.init = 1;
    }
    if (!ifd_dbg_raw(0xE0000010u, &v)) { PV.bad++; return; }
    if ((v >> 28) != 2u && (v >> 28) != 3u) { PV.bad++; return; }          /* a status / flags / scope word came first: next time */
    if ((d = rx_pavg_db100(v)) == PV_BAD) { PV.bad++; return; }
    k = pv_key();
    if (k != PV.key || !PV.ok || t - PV.t_ok > 1000u) { PV.key = k; PV.p100 = d; PV.floor100 = d; }
    else {
        if (d - PV.p100 > 300 || PV.p100 - d > 300) PV.p100 = d;          /* (a step over 3 dB: taken at once; else smoothed 1/4) */
        else PV.p100 += (d - PV.p100) / 4;
        if (PV.p100 < PV.floor100) PV.floor100 = PV.p100;
        else if (PV.floor100 < -9000) PV.floor100++;                     /* (rises 0.01 dB a reading, ~0.08 dB/s; never above P -90 dB) */
    }
    PV.d_prev = PV.d_last; PV.d_last = d;
    PV.ok = 1; PV.t_ok = t; PV.reads++;
}
static int pv_level(int raw, int cal10, uint32_t t, int *flags)   /* the reading to send (tenths of a dBm); *flags O705_SM_EXT / LE */
{
    int r, st, lvl100;
    *flags = 0;
    if (!PV.ok || t - PV.t_ok > 600u || R.held) return cal10;
    r = PV.key >> 3; st = PV.key & 7;
    lvl100 = PV.p100 * 100 / 97 + PV.off[r][st];
    {   int steady = cal10 - PV.cal_prev <= 5 && PV.cal_prev - cal10 <= 5 && PV.d_last - PV.d_prev <= 100 && PV.d_prev - PV.d_last <= 100
                     && PV.d_last - PV.p100 <= 100 && PV.p100 - PV.d_last <= 100;   /* (both readings steady: a level change reaches them at different times) */
        PV.cal_prev = cal10;
        if (steady && raw >= 40 && cal10 <= -800 && PV.p100 >= PV.floor100 + 1000) {   /* both valid and steady: track the offset slowly */
        int o = PV.off[r][st] + (cal10 * 10 - lvl100) / 16;
        PV.off[r][st] = (int16_t)(o < -3000 ? -3000 : o > 3000 ? 3000 : o);
        PV.cal_n++; }
    }
    if (raw >= O705_SM_FLOOR_RAW) return cal10;
    /* v97 (owner 2026-12-22): below the raw floor the reading IS PAVG's (the power in the pass band, noise included), shown as a
     * plain value: no "<=" (O705_SM_LE is no longer sent; before, "<=" the PAVG floor + 3 dB, and that floor - a running minimum rising
     * 0.08 dB/s - crept up under a steady carrier until the carrier itself read "<="). Continuous with the raw detector at its floor:
     * the offset is the one fitted where both are valid, and the reading never exceeds the raw floor's */
    *flags = O705_SM_EXT;
    r = lvl100 >= 0 ? (lvl100 + 5) / 10 : -((-lvl100 + 5) / 10);
    return r > cal10 ? cal10 : r;                                         /* (never above the raw floor's reading) */
}
static int s_scale(uint32_t hz, int dbm10)                /* 0..255: S0 .. S9 = 0 .. 120, S9 .. S9+60 = 120 .. 241 (squelch scale) */
{
    int rel = dbm10 - (hz < 30000000u ? -730 : -930), v = rel <= 0 ? 120 + rel * 120 / 540 : 120 + rel * 121 / 600;
    return v < 0 ? 0 : v > 255 ? 255 : v;
}

/* 20261218 (split / RIT / XFC, rtcore/vfo.c): the receiver tunes at dial + vfo_rx_offset(dial); W.hz and EV_STATE.hz stay the dial */
static uint32_t s_dial;                     /* the dial S.hz was tuned for */
static uint32_t tuned(uint32_t dial) { return o705_rx_clamp((int64_t)dial + vfo_rx_offset(dial)); }   /* (20261219: never into the gap) */
static int rx_tsql(void), rx_tone_ok(void);             /* 20261218: the receive tone squelch (below, rx_tone_*) */
static void rx_tone_start(void), rx_tone_poll(void), rx_tone_heard(void);
/* ------------------------------------------------------------------ state event */
static void state_send(void)
{
    struct { struct o705_state s; struct o705_state_lv lv; } __attribute__((packed)) e;   /* (20261220 v70: the levels appended) */
    struct o705_state s;
    int pre = rfp_preamp();
    s.rx = R.rx; s.hz = R.on ? s_dial : W.hz; s.band_row = (uint8_t)band_of(s.hz); s.mode = W.api_mode; s.vfo = vfo_state_bits();   /* (0.9: O705_SV_*) */
    s.filter = R.on ? S.fil : W.fil; s.why = R.rx == O705_RX_FAILED ? R.why : 0;
    s.flags = (uint16_t)((W.muted ? O705_ST_MUTED : 0) | (pre == 1 ? O705_ST_PRE1 : pre == 2 ? O705_ST_PRE2 : 0) | (rfp_att() ? O705_ST_ATT : 0)
            | (R.tune_ok && R.on ? O705_ST_TUNED : 0) | (R.sq_open ? O705_ST_SQL_OPEN : 0) | (W.nb ? O705_ST_NB : 0) | (W.nr ? O705_ST_NR : 0)
            | (uint16_t)W.agc << 8 | (SC.on && R.on ? O705_ST_SCOPE : 0) | (R.on && rx_tsql() ? O705_ST_TSQL : 0) | (R.on && rx_tone_ok() ? O705_ST_TONE : 0));
    e.s = s; e.lv.af = (uint8_t)W.af; e.lv.rf = (uint8_t)W.rf; e.lv.sql = (uint8_t)W.sql; e.lv.levels = 1;
    if (rt_event(O705_EV_STATE, &e, sizeof e)) { R.state_dirty = 0; vfo_mark(); }
}
static void set_rx(int rx) { if (R.rx != rx) { R.rx = (uint8_t)rx; } R.state_dirty = 1; }

/* ------------------------------------------------------------------ session */
static void lost(const char *why)
{
    log_printf("rx: receiver lost (%s): off", why);
    R.on = 0; R.why = O705_RXW_LINK; set_rx(O705_RX_FAILED);
    if (rails_pwrs_is_on()) mif_teardown();
    rails_put();
    rfp_off();
}
static int chk(void)
{
    if (!R.on) return O705_ESTATE;
    if (!ifd_alive()) { lost("FPGA / IF-DSP not running any more"); return O705_EIO; }
    return O705_OK;
}
static int fail_start(int why, const char *fmt, const char *a)
{
    snprintf_(R.err, sizeof R.err, fmt, a);
    log_printf("rx: NOT started: %s", R.err);
    R.why = (uint8_t)why; set_rx(O705_RX_FAILED); rx_last_error_ms = ms_now();
    return O705_EIO;
}
/* 20261218v17: the codec board variant the IF-DSP read at its start (25U: debug word E0000073 = 80000000 | straps; bit 0 IC251, bit 1
 * IC301 an AK4951; a clear bit = ICOM's 0x18 codec, programmed with ICOM's lists). -1 = no answer (an image before 25U). */
int rx_codec_board(void)
{
    uint32_t v;
    if (!ifd_dbg_raw(0xE0000073u, &v) || !(v >> 31) || (v & 0x7FFFFFFCu)) return -1;
    return (int)(v & 3u);
}

static int start(void)
{
    static const uint8_t idq[6] = { 2, 3, 0, 1, 4, 5 };
    struct tctx c; uint32_t t[NWORDS]; int st = T_FAIL, r = IFD_OK, i;
    char why[96];
    if (R.on) return O705_OK;
    R.starts++; R.err[0] = 0; c.msg[0] = 0;
    set_rx(O705_RX_STARTING); state_send();
    /* 1: the images built into this firmware: CRC-checked, not ICOM's, into the drivers' RAM stores */
    if (!images_load(why, sizeof why)) return fail_start(O705_RXW_IMAGE, "%s", why);
    /* 2: PWRS (held while the receiver runs: the ADC keeps the set-up our FPGA writes at configuration) */
    if (!rails_get()) return fail_start(O705_RXW_RAILS, "%s", "PWRS refused by the rail interlock (SCTXS not low?)");
    /* 3: the RF front end of the frequency (its own PWRS reference) */
    S.hz = tuned(W.hz); s_dial = W.hz;
    pre_cut(W.hz);
    rf_follow(S.hz);
    if (!rfp_active()) { rails_put(); return fail_start(O705_RXW_RFPATH, "RF front end: %s", rfp_error()); }
    /* 4: FPGA (passive serial from RAM) + SHARC boot from RAM */
    dsp_touched = 1;
    if (!mif_bringup(&c, &st, &R.boot_bytes)) { rfp_off(); rails_put(); return fail_start(st == T_SKIP ? O705_RXW_IMAGE : (c.msg[0] == 'F' ? O705_RXW_FPGA : O705_RXW_DSP), "%s", c.msg); }
    dl_init();
    /* 5: the settings -> the stock start-up block, identity, operate block (main/diag/m_ifdsp.c mif_start_with) */
    memset(&S, 0, sizeof S);
    S.hz = tuned(W.hz); S.mode = W.mode; S.fil = W.fil; S.af = W.muted ? 0 : W.af; S.rf = W.rf; S.agc = W.agc;
    S.nb = W.nb; S.nb_level = W.nb_level; S.nr = W.nr; S.nr_level = W.nr_level; S.route = 1; S.shape = -1; S.pitch = 600; S.tone_pct = cw_lvl;
    SC.on = 0;
    S.preamp = rfp_preamp() != 0;
    ifd_open(rx_allowed, refused_say);
    R.held = 0; R.lock_pend = 0; R.caps = -1; R.sq_open = 1; R.muted = W.muted; R.sql = W.sql;
    R.on = 1;
    for (i = 0; i < NWORDS && r == IFD_OK; i++) { r = put(DEFAULTS[i]); ifd.w[i] = DEFAULTS[i]; }
    if (r != IFD_OK) { snprintf_(why, sizeof why, "IF-DSP started, but default word %d of %d was not taken", i, NWORDS); goto bad; }
    for (i = 0; i < 6; i++) {
        if (ifd_ident((unsigned)idq[i] >> 1, idq[i] & 1u, &R.ident[idq[i]]) != DL_OK) { snprintf_(why, sizeof why, "IF-DSP started but no answer to identity request %d of 6", i + 1); goto bad; }
        bg_poll();
    }
    R.caps = ifd_caps_query();
    if ((r = put(0x12000000u)) != IFD_OK || (r = put(0x30000500u)) != IFD_OK || (r = put(0x3100CB33u)) != IFD_OK) goto badw;
    if ((r = put(0x020001A0u)) != IFD_OK) goto badw;
    ifd.w[2] = 0x020001A0u;
    if ((r = put(0x01000201u)) != IFD_OK || (r = put(0x01001201u)) != IFD_OK) goto badw;
    ifd.w[1] = 0x01001201u;
    tune(S.hz);
    build(&S, t, ifd.w);
    t[0] |= 0x200u;
    for (i = 0; i < NWORDS; i++) {
        if (i == 1 || t[i] == ifd.w[i]) continue;
        if ((r = put(t[i])) != IFD_OK) goto badw;
        ifd.w[i] = t[i];
    }
    ifd.w[0] &= ~0x200u;
    if ((r = put(0x30000502u)) != IFD_OK) goto badw;
    if ((r = gate(G_HOLD)) != IFD_OK || (r = release()) != IFD_OK) goto badw;
    rx_eq_start();                                                      /* v21: 7E 09 when the receive equalizer is on */
    rx_tone_start();                                                    /* 20261218: 7E 0B when a receive tone is set */
    /* 20261217v10: 7E 03 receive options = the program's default 0x14 (bit 4 real FM noise detector, bit 2 noise words in AM) + bit 0
     * FM de-emphasis (750 us, 6 dB / octave, unity at 1 kHz; dsp/CONTRACT.md 7). Never sent before: FM ran WITHOUT de-emphasis -
     * every amateur FM transmitter pre-emphasises, so voice came out shrill and the hiss loud at any volume (owner: "FM sounds ugly
     * even at AF 1"). The DSP applies it in FM / DV only (rxfeat.inc rxf_fm); the other modes do not read the bit. */
    if (put(RX_OPT_7E03) != IFD_OK) log_printf("rx: 7E 03 (FM de-emphasis) not sent");
    if (usb_if_mode && (img_dsp_crc_seen != IMG_DSP_USBIF_CRC || put(0x7E0F0001u) != IFD_OK)) {
        snprintf_(why, sizeof why, "USB IF selection could not be restored"); goto bad;
    }
    BTR.mic_sent = 0xFF; if (BTR.route) BTR.dirty = 1;                  /* 20261216v07: the program starts at its own BT MOD gain default: ours again */
    iq_rx_started();                                                    /* M3: 7E 01 02 00 again when the IQ stream is open (rx_restart) */
    apath_rx_started();                                                 /* 20261219v12: the CPU audio paths' 7E 0D state again (rtcore/apath.c) */
    /* 6: what was asked beyond the start block */
    if ((W.width || W.shift) && pbt(W.width, W.shift) != O705_OK) log_printf("rx: PBT %d / %d not applied", W.width, W.shift);
    if (W.sql) R.sq_open = 1;
    R.t_meter = 0;
    set_rx(R.held && !R.lock_pend ? O705_RX_HELD : O705_RX_RUNNING);   /* (20261219: a lock wait in progress = RUNNING until it ends) */
    {
        char v[3][5]; ver3(v[0], R.ident[0]); ver3(v[1], R.ident[2]); ver3(v[2], R.ident[4]);
        log_printf("rx: on %u Hz %s FIL%u, AF %u%s; IF-DSP program %s FPGA %s data %s (0x%x boot bytes, caps %x); receive only", S.hz, MD[S.mode].name, S.fil,
                   S.af, W.muted ? " MUTED (night rule)" : "", v[0], v[1], v[2], R.boot_bytes, R.caps);
    }
    {   /* 20261218v17 (IF-DSP 25U): which codec variant the board has (straps FLAG11 / FLAG12, debug word E0000073) */
        int b = rx_codec_board();
        if (b < 0) log_printf("rx: codec board variant: no answer (IF-DSP before 25U)");
        else log_printf("rx: codec board variant: speaker / mic codec IC251 %s, USB / BT codec IC301 %s",
                        (b & 1) ? "AK4951 (0x12)" : "0x18 codec (ICOM's other board)", (b & 2) ? "AK4951 (0x12)" : "0x18 codec (ICOM's other board)");
    }
    tune_say();
    return O705_OK;
badw:
    snprintf_(why, sizeof why, "IF-DSP answered its identity, but a word of the operate block was not taken (%u sent)", ifd.sent);
bad:
    dl_off(); mif_teardown();
    R.on = 0;
    rfp_off(); rails_put();
    return fail_start(O705_RXW_LINK, "%s", why);
}
static int stop(void)
{
    if (!R.on) { if (R.rx != O705_RX_NOT_STARTED) set_rx(O705_RX_NOT_STARTED); return O705_OK; }
    iqw_rx_stopped(); iq_rx_stopped();                                    /* M3: the SSIF5 DMA off before the DSP goes into reset */
    if (ifd_alive()) { if (SC.on) put(0x6C000000u); gate(G_HOLD); dl_off(); mif_teardown(); }
    SC.on = 0;
    dsp_touched = 0;                                    /* (everything in reset, RSPI clocks off: nothing for the fault path to do) */
    R.on = 0; R.tune_ok = 0;
    rfp_off();
    rails_put();
    set_rx(O705_RX_NOT_STARTED);
    log_printf("rx: off - DSP + FPGA in reset, RF path idle, rails given back");
    return O705_OK;
}
void rx_safe(void)                          /* the fault path: pins only, FPGA / DSPs in reset (safe_state drops the rails) */
{
    R.on = 0; rfp_fault_reset();
    if (dsp_touched) maud_quiet();
}

/* a change of the block; hold = the stock word 01 pulse around it (mode changes) */
static int apply(int hold)
{
    int r;
    if (!diff()) return O705_OK;
    if (hold && gate(G_HOLD) != IFD_OK) return O705_EIO;
    if ((r = sync()) != IFD_OK) return O705_EIO;
    if (hold && release() != IFD_OK) return O705_EIO;
    return O705_OK;
}
/* v10 (owner: audio jumps while the dial turns): a retune is classified.
 *  (a) NCO only: the same RF row, the same first LO (below 25 MHz: direct sampling, no LO; from 25 MHz up: the same LO of the IF plan - ICOM's 1 MHz
 *      step or, 20261219v13, the centred plan's 100 kHz step, sub/subfw/ifplan.h) and no IF-DSP word but word 13 (dial / 100 Hz) differs from what the DSP has: word 13
 *      alone and the FPGA tuning word through the sub-CPU - NO word-01 hold, no block resend, no lock wait, so no mute, no AGC or
 *      filter reset. At the dial's rate (EV_KNOB at most every 20 ms) this is one word + one sub-CPU frame a step.
 *  (b) anything else (band / RF row, LO step from 25 MHz up, a word of the block that follows the frequency: 02 range bit, 27 gain):
 *      the stock retune with the hold (word 01 bit 0, the words, tuning, PLL lock wait, gate word). */
uint32_t rx_tune_nco, rx_tune_full;
static int diff_but13(void) { uint32_t t[NWORDS]; int n = 0; build(&S, t, ifd.w); for (int i = 0; i < NWORDS; i++) if (i != 1 && i != 4 && t[i] != ifd.w[i]) n++; return n; }
static int set_freq(uint32_t dial)
{
    int r = chk(), row;
    uint32_t old = S.hz, hz = tuned(dial);                              /* (20261218: + RIT / XFC) */
    if (r != O705_OK) return r;
    S.hz = hz; s_dial = dial;
    pre_cut(dial);
    row = rf_follow(hz);
    if (!rfp_active()) { R.why = O705_RXW_RFPATH; return O705_EIO; }
    if (row != RFP_T_ROW && !R.held && !diff_but13()
        && ((hz < IFD_F_LOCK && old < IFD_F_LOCK) || (hz >= IFD_F_LOCK && old >= IFD_F_LOCK && ifp_lo(hz, if_plan) == ifp_lo(old, if_plan)))) {
        rx_tune_nco++;
        if (sync() != IFD_OK) return O705_EIO;                              /* (word 13 only) */
        tune(hz);
        if (!R.tune_ok) tune_say();
        return O705_OK;
    }
    rx_tune_full++;
    if (diff() || hz >= IFD_F_LOCK) {                                   /* stock retune: word 01 bit 0, the words, [tuning, lock], gate word */
        if (gate(ifd.w[1] | 1u) != IFD_OK || sync() != IFD_OK) return O705_EIO;
    }
    tune(hz);
    if (!R.tune_ok) tune_say();
    lock_begin(hz);                                                     /* (20261219: no wait here - lock_watch finishes it) */
    set_rx(O705_RX_RUNNING);
    return gate(gate_word()) == IFD_OK ? O705_OK : O705_EIO;
}
static int api_mode_to(int m)                                           /* enum o705_mode -> stock mode index, -1 = not here */
{
    static const int8_t map[] = { M_LSB, M_USB, M_AM, M_CW, M_RTTY, M_FM, M_WFM, M_CWR, M_RTTYR, -1, M_LSB, M_USB, M_AM, M_FM };
    return m >= 0 && m < (int)sizeof map ? map[m] : -1;
}
static int pbt(int width, int shift)                                    /* main/diag/m_radio.c rad_pbt: word 20 edges, SSB / AM only */
{
    const struct fdef *f = &MD[S.mode].f[S.fil - 1];
    int lo = f->a, hi = f->b, c, h;
    if (!(S.mode == M_USB || S.mode == M_LSB || S.mode == M_AM)) return (width || shift) ? O705_ERANGE : O705_OK;
    if (!width && !shift) { S.pb = 0; return apply(0); }
    c = (lo + hi) / 2 + shift; h = (width ? width : hi - lo) / 2;
    lo = (c - h) / 25 * 25; hi = (c + h) / 25 * 25;
    if (lo < -8000) lo = -8000;
    if (hi > 8000) hi = 8000;
    if (lo >= hi || hi < 0) return O705_ERANGE;
    S.pb = 1; S.lo = (int16_t)lo; S.hi = (int16_t)hi;
    return apply(0);
}
static int mute(int on)
{
    int r = chk();
    W.muted = (uint8_t)(on != 0);
    if (r != O705_OK) return r == O705_ESTATE ? O705_OK : r;            /* (kept for the next start) */
    R.muted = W.muted;
    S.af = R.muted ? 0 : W.af;                                          /* MUTE = AF 0 AND the gate closed; the S-meter goes on */
    if (apply(0) != O705_OK) return O705_EIO;
    return gate(gate_word()) == IFD_OK ? O705_OK : O705_EIO;
}

/* ------------------------------------------------------------------ the API */
int rx_running(void) { return R.on; }
uint32_t rx_dial_hz(void) { return W.hz; }                             /* 20261218 (rtcore/vfo.c): the selected VFO */
int rx_dial_mode(void) { return W.api_mode; }
int rx_dial_filter(void) { return W.fil; }
uint32_t rx_tuned_hz(void) { return R.on ? S.hz : tuned(W.hz); }       /* where the receiver listens (tx.c give_back) */
void rx_state_mark(void) { R.state_dirty = 1; }
int rx_vfo_retune(void)                         /* vfo.c: the offset changed - the dial again with the new offset */
{
    int r;
    if (!R.on) return O705_OK;
    if (tx_rx_busy()) return O705_ESTATE;
    r = set_freq(W.hz); R.state_dirty = 1;
    return r;
}
void rx_bt_route(int route, unsigned lvl_pct)   /* 20261216v05 (btsvc.c): applied at the next rx_poll() pass (never while the transmitter holds the DSP) */
{
    uint8_t r = (uint8_t)(route >= 0 && route <= 2 ? route : 0), l = (uint8_t)(lvl_pct > 100u ? 100u : lvl_pct);
    if (r == BTR.route && l == BTR.lvl) return;
    if (r != BTR.route) log_printf("rx: headset audio %s", r == 1 ? "ON (headset only: speaker off)" : r == 2 ? "ON (headset and speaker)" : "off (speaker)");
    BTR.route = r; BTR.lvl = l; BTR.dirty = 1;
}
void rx_bt_mic(unsigned db)                 /* 20261216v07 (btsvc.c): the headset mic gain (dB, 0..30) - 7E 0A 00 gg at the next rx_poll() pass while a headset is on */
{
    uint8_t g = (uint8_t)(db > 30u ? 30u : db);
    if (g == BTR.mic) return;
    BTR.mic = g; BTR.dirty = 1;
    log_printf("rx: headset mic gain %u dB (IF-DSP 7E 0A)", g);
}
unsigned rx_bt_mic_db(void) { return BTR.mic; }
int rx_af_open(void) { return R.on && !R.held && R.sq_open && !R.muted; }
int rx_command(uint16_t type, const uint8_t *p, uint16_t n, int *detail)
{
    uint8_t v = p && n >= 1 ? p[0] : 0;
    int r;
    (void)detail;
    switch (type) {
    case O705_MSG_RX_START: r = start(); R.state_dirty = 1; return r;
    case O705_MSG_RX_STOP: iq_close(); r = stop(); R.state_dirty = 1; return r;     /* (M3: RX_STOP closes the IQ stream; rx_restart keeps it) */
    case O705_MSG_SET_FREQ: {
        const struct o705_set_freq *f = (const void *)p;
        if (f->vfo > 1) return O705_EINVAL;
        if (!o705_rx_ok(f->hz)) return O705_ERANGE;                     /* (20261219: not into 200-400 MHz either, o705api.h) */
        if (f->vfo == 1) return O705_ENOTIMPL;                          /* (VFO B: the application's own in M1) */
        W.hz = f->hz; R.state_dirty = 1;
        pre_cut(f->hz);                                                 /* (also stored: RX_START starts without it) */
        if (!R.on) return O705_OK;                                      /* stored: used by RX_START */
        return set_freq(f->hz); }
    case O705_MSG_SET_MODE: {
        const struct o705_set_mode *m = (const void *)p;
        int mi = api_mode_to(m->mode), change;
        if (m->mode > O705_MODE_FMD || m->filter < 1 || m->filter > 3) return O705_EINVAL;
        if (mi < 0) return O705_ERANGE;                                 /* DV: the DV-DSP is not started by this firmware */
        if (data_mode(m->mode) != data_mode(W.api_mode)) {             /* 20261218 USB-D: the receive profile of the data modes in / out */
            struct rxprof *keep = data_mode(m->mode) ? &VP : &DP, *load = data_mode(m->mode) ? &DP : &VP;
            keep->agc = W.agc; keep->nb = W.nb; keep->nr = W.nr;
            W.agc = load->agc; W.nb = load->nb; W.nr = load->nr;
            log_printf("rx: %s: AGC %u NB %u NR %u (%s profile)", data_mode(m->mode) ? "data mode" : "data mode left", W.agc, W.nb, W.nr, data_mode(m->mode) ? "data" : "the operator's");
        }
        W.mode = (uint8_t)mi; W.api_mode = m->mode; W.fil = m->filter; W.width = W.shift = 0; R.state_dirty = 1;
        if (!R.on) return O705_OK;
        if ((r = chk()) != O705_OK) return r;
        change = mi != S.mode;
        S.mode = (uint8_t)mi; S.fil = m->filter; S.pb = 0;
        S.agc = W.agc; S.nb = W.nb; S.nr = W.nr;
        if (change) { S.shape = -1; ifd.m.noise_valid = 0; }
        return apply(change); }
    case O705_MSG_SET_PBT: {
        const struct o705_set_pbt *b = (const void *)p;
        if (b->width_hz > 8000 || (b->width_hz && b->width_hz < 100) || b->shift_hz < -2000 || b->shift_hz > 2000) return O705_EINVAL;
        W.width = (int16_t)b->width_hz; W.shift = b->shift_hz;
        if (!R.on) return O705_OK;
        if ((r = chk()) != O705_OK) return r;
        return pbt(b->width_hz, b->shift_hz); }
    case O705_MSG_SET_AGC:
        if (v > O705_AGC_SLOW) return O705_EINVAL;
        W.agc = v; R.state_dirty = 1;
        if (!R.on) return O705_OK;
        if ((r = chk()) != O705_OK) return r;
        S.agc = v; return apply(0);
    case O705_MSG_SET_NB:
        if (v > 10) return O705_EINVAL;
        W.nb = v != 0; if (v) W.nb_level = (uint8_t)(v * 255u / 10u); R.state_dirty = 1;
        if (!R.on) return O705_OK;
        if ((r = chk()) != O705_OK) return r;
        S.nb = v != 0; if (v) S.nb_level = W.nb_level = (uint8_t)(v * 255u / 10u); return apply(0);
    case O705_MSG_SET_NR:
        if (v > 15) return O705_EINVAL;
        W.nr = v != 0; if (v) W.nr_level = v; R.state_dirty = 1;
        if (!R.on) return O705_OK;
        if ((r = chk()) != O705_OK) return r;
        S.nr = v != 0; if (v) S.nr_level = W.nr_level = v; return apply(0);
    case O705_MSG_SET_ATT:
        if (v > 1) return O705_EINVAL;
        W.att = v; R.state_dirty = 1;
        if (!R.on) return O705_OK;
        if ((r = chk()) != O705_OK) return r;
        if ((S.hz >= 74800000u) && v) return O705_ERANGE;               /* no attenuator on the V/UHF path (as stock) */
        return rfp_set_att(v) ? O705_EIO : O705_OK;
    case O705_MSG_SET_PREAMP:
        if (v > 2) return O705_EINVAL;
        if (v && W.hz < O705_PRE_MIN_HZ) return O705_EDENIED;          /* 20261220: the P.AMP lockout (o705api.h) - CI-V answers FA */
        W.pre = v; R.state_dirty = 1;
        if (!R.on) return O705_OK;
        if ((r = chk()) != O705_OK) return r;
        if (rfp_set_preamp(v)) return O705_EIO;
        S.preamp = v != 0;                                              /* the IF-DSP's RX total gain (word 27) follows */
        return apply(0);
    case O705_MSG_SET_SQL:
        if (W.sql != v) R.state_dirty = 1;                             /* (20261220 v71: EV_STATE carries the levels) */
        W.sql = v; R.sql = v;
        if (!R.on) return O705_OK;
        if ((r = chk()) != O705_OK) return r;
        if (!v) { R.sq_open = 1; return gate(gate_word()) == IFD_OK ? O705_OK : O705_EIO; }
        return O705_OK;                                                 /* (decided at the next status poll) */
    case O705_MSG_SET_AF:
        if (W.af != v) R.state_dirty = 1;
        W.af = v;
        if (!R.on) return O705_OK;
        if ((r = chk()) != O705_OK) return r;
        if (R.muted) return O705_OK;                                    /* (muted: AF stays 0 until unmuted) */
        S.af = v; return apply(0);
    case O705_MSG_SET_RF:
        if (W.rf != v) R.state_dirty = 1;
        W.rf = v;
        if (!R.on) return O705_OK;
        if ((r = chk()) != O705_OK) return r;
        S.rf = v; return apply(0);
    case O705_MSG_SET_MUTE:
        if (v > 1) return O705_EINVAL;
        R.state_dirty = 1;
        return mute(v);
    }
    return O705_EUNKNOWN;
}

/* ------------------------------------------------------------------ main loop: meter 8 Hz, squelch, lock watch, EV_STATE */
static int noise_mode(void) { return S.mode == M_AM || S.mode == M_FM || S.mode == M_WFM; }
/* 20261225 (issue #8): the FM NOISE squelch, key fmsql=1 (RAM; the application stores MENU > Receiver > FM / repeater > FM squelch). In FM with
 * the IF-DSP's noise word (dsp/CONTRACT.md: 81 = no signal .. 0 = fully quieted) the SQL level 1..255 sets the noise it may have: open
 * below 81 - SQL x 80 / 255, closed again 4 counts above that (hysteresis); without a noise word, and in every other mode: the S-meter
 * squelch as before. fmsql=0 (the default): the S-meter squelch in FM too. */
static uint8_t fm_nsql;
uint32_t rx_nsql_opens;                     /* (tests) the noise squelch opened */
static int nsql_thr(void) { return 81 - (int)R.sql * 80 / 255; }
/* v05 (radio 20261215v04: the meter at full scale after every transmission): the settle window after the transmitter gives the receiver
 * back (tx.c give_back -> rx_after_tx, right after its word 01 without the hold). Our IF-DSP program (dsp/src/dsp_rx.asm) zeroes the
 * receiver input while held and after the release gives 10 ms of silence + a 10 ms fade-in; its PAVG (the S-meter's power and E0000010)
 * is a 1/256-per-sample average at 48 kHz (tau 5.3 ms: ~75 ms for a 60 dB step), the S word comes every 10 ms; the RF path's relays and
 * tuned-filter D/A settle in give_back meanwhile. So for RX_SETTLE_MS no status poll is taken: no EV_METER (the application keeps the
 * reading of before the transmission), no squelch decision (the gate stays as it was), no PAVG read (its floor is a running minimum
 * that rises 0.08 dB/s - one reading of the rising average would pin it low for minutes) and PAVG restarts (PV.ok 0, as after a
 * transmission over 1 s). At the end of the window the poll comes at once: the first reading is a fresh, settled one.
 * 300 ms = the DSP's ~100 ms (hold release + fade-in + PAVG settled to 0.1 dB) + two meter periods (2 x 125 ms) of margin. */
#define RX_SETTLE_MS 300u
static uint32_t rx_t_settle;                /* ms_now() | 1 when the window started, 0 = none */
uint32_t rx_settles;                        /* windows completed (tests) */
void rx_after_tx(void) { rx_t_settle = ms_stamp_of(ms_now()); PV.ok = 0; }
void rx_poll(void)
{
    uint32_t t = ms_now();
    if (R.on) {
        if (!ifd_alive()) lost("FPGA / IF-DSP not running any more");
        else {
            lock_watch();
            if (rx_t_settle && (int32_t)(t - rx_t_settle) < (int32_t)RX_SETTLE_MS) { }   /* v05: settling after a transmission: no reading (20261219v13: signed - rx_t_settle = ms_now() | 1 can be 1 ms AHEAD of t, the unsigned difference then wrapped and the window was skipped: fw-tx meter_release) */
            else if (t - R.t_meter >= 125u || rx_t_settle) {
                int got;
                if (rx_t_settle) { rx_t_settle = 0; rx_settles++; }
                R.t_meter = t;
                got = ifd_status_poll();
                if (got) {
                    struct o705_meter m;
                    int open = 1;
                    rx_meter = ifd.m;
                    rx_tone_heard();                                            /* 20261218: the class-A word of the tone squelch */
                    rx_dbm10 = rx_smeter_dbm10(S.hz, ifd.m.raw, rfp_preamp(), rfp_att());   /* (20261220: the P.AMP level 0 / 1 / 2) */ rx_floor = ifd.m.raw < O705_SM_FLOOR_RAW;
                    if (!(ifd.w[1] & 1u)) {                             /* (held: the DSP reports level 0 - the decision stays) */
                        /* (20261217v12 tried an FM noise squelch on the IF-DSP's noise byte: on the radio that byte reads 0 on pure noise
                         * and on a carrier alike - the `status` line shows it now; the S-meter squelch stays until the noise word is found) */
                        if (R.sql && fm_nsql && S.mode == M_FM && ifd.m.noise_valid) {   /* 20261225: the FM noise squelch */
                            open = (int)ifd.m.noise < nsql_thr() + (R.sq_open ? 4 : 0);
                            if (open && !R.sq_open) rx_nsql_opens++;
                        } else if (R.sql && (!ifd.m.raw || s_scale(S.hz, rx_dbm10) < R.sql)) open = 0;
                        (void)noise_mode;
                        if (open != R.sq_open) { R.sq_open = open; R.state_dirty = 1; gate(gate_word()); }
                    }
                    memset(&m, 0, sizeof m);
                    if (!R.held) pv_poll(t);                                /* v13: PAVG (our program only: ifd_dbg_raw; never while TX holds the DSP - rx_poll waits) */
                    rx_ext_dbm10 = pv_level(R.held ? 0 : (int)ifd.m.raw, rx_dbm10, t, &rx_ext_flags);
                    m.s_raw = (uint16_t)((R.held ? 0 : ifd.m.raw) | (unsigned)rx_ext_flags); m.dbm_x10 = (int16_t)rx_ext_dbm10;
                    rt_event(O705_EV_METER, &m, sizeof m);
                }
            }
        }
    }
    if (BTR.dirty && R.on && !tx_rx_busy()) {                         /* 20261216v05: the headset route / level; 20261216v07: + its mic gain (7E 0A) */
        BTR.dirty = 0;
        if (sync() != IFD_OK || gate(gate_word()) != IFD_OK) BTR.dirty = 1;
        else if (BTR.route && BTR.mic != BTR.mic_sent) { if (put(0x7E0A0000u | BTR.mic) == IFD_OK) BTR.mic_sent = BTR.mic; else BTR.dirty = 1; }
    }
    if (R.on && SC.on) scope_poll(t);
    if (R.on) rx_eq_poll();                 /* v21: a changed receive equalizer (also one made while the transmitter held the IF-DSP) */
    if (R.on) rx_tone_poll();               /* 20261218: a changed receive tone (also one made while the transmitter held the IF-DSP) */
    if (R.on) health(t);
    { static int led = -1; static uint32_t t_led; int want = R.on; if (want != led && t - t_led >= 500u) { t_led = t; if (hmi_rx_led(want) == 0) led = want; } }   /* v09: the RX LED (green) while receiving */
    if (R.state_dirty) state_send();
}

/* 20261220v69: the levels EV_STATE does not carry (CI-V 14 01 / 02 / 03 reads) */
int rx_level(int which) { return which == 1 ? W.af : which == 2 ? W.rf : which == 3 ? W.sql : -1; }
/* ---- the service console's `status` line */
int rx_describe(char *o, int cap)
{
    static const char *const st[] = { "not started", "starting", "RUNNING", "HELD (PLL not locked)", "unlocked", "FAILED" };
    static const char *const why[] = { "", "image", "PWRS", "FPGA", "IF-DSP", "IF-DSP link", "RF path", "sub-CPU" };
    uint32_t hz = R.on ? S.hz : W.hz;
    int fil = R.on ? S.fil : W.fil, n;
    n = snprintf_(o, cap, "%s%s%s, %u Hz %s FIL%d, AF %u%s, AGC %u, PRE %d ATT %d", R.rx <= O705_RX_FAILED ? st[R.rx] : "?",
                  R.rx == O705_RX_FAILED ? ": " : "", R.rx == O705_RX_FAILED && R.why < 8 ? why[R.why] : "", hz, MD[W.mode].name, fil,
                  W.af, W.muted ? " MUTED" : "", W.agc, rfp_preamp(), rfp_att());
    if (R.on && n < cap) n += snprintf_(o + n, cap - n, ", S-meter %d.%d dBm (raw %u)%s, %s", rx_dbm10 / 10, (rx_dbm10 < 0 ? -rx_dbm10 : rx_dbm10) % 10,
                                        rx_meter.raw, rx_floor ? " floor" : "", R.tune_ok ? "tuned" : "NOT tuned");
    if (R.on && n < cap) n += snprintf_(o + n, cap - n, ", SQL %u %s (noise %s%u)", R.sql, R.sq_open ? "open" : "closed",     /* 20261217v12 */
                                        ifd.m.noise_valid ? "" : "-", ifd.m.noise);
    if (R.on && PV.ok && n < cap) {               /* v13 */
        int r = PV.key >> 3, st2 = PV.key & 7, a = rx_ext_dbm10 < 0 ? -rx_ext_dbm10 : rx_ext_dbm10, oa = PV.off[r][st2] < 0 ? -PV.off[r][st2] : PV.off[r][st2];
        n += snprintf_(o + n, cap - n, "; PAVG %d.%02d dB floor %d.%02d, offset %s%d.%02d dB (smcal row %d st %d, %u cal), shown %s%d.%d dBm%s%s (%u reads, %u not taken)",
                       PV.p100 / 100, (PV.p100 < 0 ? -PV.p100 : PV.p100) % 100, PV.floor100 / 100, (PV.floor100 < 0 ? -PV.floor100 : PV.floor100) % 100,
                       PV.off[r][st2] < 0 ? "-" : "", oa / 100, oa % 100, r, st2, PV.cal_n, rx_ext_dbm10 < 0 ? "-" : "", a / 10, a % 10,
                       (rx_ext_flags & O705_SM_EXT) ? " (PAVG)" : "", (rx_ext_flags & O705_SM_LE) ? " (<=)" : "", PV.reads, PV.bad);
    }
    if (R.rx == O705_RX_FAILED && R.err[0] && n < cap) n += snprintf_(o + n, cap - n, " (%s)", R.err);
    return n;
}

/* ------------------------------------------------------------------ M1.5: the scope stream (our IF-DSP program's panorama frames,
 * word 6C rr ss aa; main/drivers/ifdsp.c reads the class-C replies) into the stream ring O705_RING_SCOPE */
uint32_t rx_scope_frames, rx_scope_xrun;
static uint32_t sc_words, sc_last_word, sc_t_frame, sc_opens, sc_word_fails;
uint8_t rx_scope_last[O705_SCOPE_BINS], rx_scope_last_span, rx_scope_last_flags; uint32_t rx_scope_last_seq;   /* the last frame (console `scope dump`) */
static int scope_word(void)
{
    uint32_t w = 0x6C000000u | (uint32_t)SC.rate << 16 | (uint32_t)SC.span << 8 | SC.avg;
    int ok = put(w) == IFD_OK;
    sc_word_fails = ok ? 0 : sc_word_fails + 1;
    sc_words++; sc_last_word = ok ? w : 0xFFFFFFFFu;
    return ok;
}
int rx_scope_cfg(const struct o705_scope_cfg *c)
{
    if (c->span > 8 || c->avg > 8) return O705_EINVAL;
    if ((R.on ? S.hz : W.hz) > 25000000u && c->span > 5) return O705_ERANGE;  /* the IF window above 25 MHz (SM p76) */
    if (c->span > 3 && (!rx_wide_ok || rx_wide_iq)) return O705_ERANGE;         /* v08: the wide path hung the IF-DSP on the radio: off until widespan=1 */
    SC.span = c->span; SC.avg = c->avg;
    if (!SC.on || !R.on) return O705_OK;
    if (chk() != O705_OK) return O705_EIO;
    ifd_scope_unfresh();
    return scope_word() ? O705_OK : O705_EIO;
}
int rx_scope_open(const struct o705_stream_open *o)
{
    if (o->ring_id != O705_RING_SCOPE || o->format != O705_SCOPE_FMT_240 || (o->rate != 10 && o->rate != 20 && o->rate != 30)) return O705_EINVAL;
    if (!R.on) return O705_ESTATE;
    if (chk() != O705_OK) return O705_EIO;
    if (S.hz > 25000000u && SC.span > 5) SC.span = 5;
    if (SC.span > 3 && (!rx_wide_ok || rx_wide_iq)) SC.span = 0;               /* (v08: the wide path only with widespan=1) */
    SC.rate = (uint8_t)(o->rate / 10u);
    if (!scope_word()) log_printf("rx: scope word 6C not taken by the IF-DSP link: stream open all the same, sent again within 1 s");   /* (v04: v03 gave EIO and stayed closed) */
    ifd_scope_unfresh();
    sc_opens++;
    if (!SC.on) { SC.on = 1; SC.seen = ifd_scope_count(); SC.t_chk = ms_now(); sc_t_frame = 0; R.state_dirty = 1; }
    return O705_OK;
}
int rx_scope_close(void)
{
    if (!SC.on) return O705_OK;
    SC.on = 0; R.state_dirty = 1;
    if (!R.on || chk() != O705_OK) return O705_OK;
    return put(0x6C000000u) == IFD_OK ? O705_OK : O705_EIO;
}
/* v22: the transmit monitor. The transmitter closes the scope for its key-up (rx_scope_close: no frame on the link during the key-up
 * words and the 7E 00 query); keyed in a voice mode it calls rx_scope_tx(1): the 6C word of the stream (rate / span / average as the
 * application set them) goes to the IF-DSP again - 23Y fills the frames with ITS transmit output while keyed (frame flag bit 3, the bin
 * axis of the receiver: bin 120 = the carrier = the dial) - and tx_poll forwards them with rx_scope_tx_poll exactly as rx_poll does in
 * receive. Before the un-key words rx_scope_tx(0) stops them; give_back then opens the receiver's stream as before. v23 (IF-DSP 25A):
 * the wide spans (4..8) too - keyed, the DSP computes the transmit spectrum itself and places it on the wide axis (owner: the transmitted
 * signal at every span). rx_scope_tx_drop (console `tx scope nodraw`, a radio A/B aid): the frames are read from the link and dropped. */
uint32_t rx_scope_tx_frames, rx_scope_tx_dropped;
uint8_t rx_scope_tx_drop;
int rx_scope_tx(int on)
{
    if (on) {
        if (SC.tx || !R.on || !SC.rate || SC.span > 8) return 0;     /* (v23: every span - IF-DSP 25A places the transmit spectrum on the wide axes too) */
        SC.tx = 1; SC.on = 1;
        ifd_scope_unfresh(); SC.seen = ifd_scope_count(); SC.t_chk = ms_now();
        if (!scope_word()) log_printf("rx: scope word 6C not taken while transmitting (sent again within 1 s)");
        return 1;
    }
    if (!SC.tx) return 0;
    SC.tx = 0; SC.on = 0;
    (void)put(0x6C000000u);
    ifd_scope_unfresh();
    return 1;
}
void rx_scope_tx_poll(uint32_t t) { if (SC.tx && SC.on) scope_poll(t); }
static void scope_poll(uint32_t t)
{
    uint8_t m[O705_MSG_MAX];
    struct o705_hdr *h = (struct o705_hdr *)(void *)m;
    struct o705_scope_frame *f = (struct o705_scope_frame *)(void *)(m + sizeof *h);
    unsigned span = 0, flags = 0; uint32_t n = 0;
    ifd_scope_poll();
    int got = ifd_scope_frame(f->bins, &span, &flags, &n);
    if (got && SC.tx && rx_scope_tx_drop) { rx_scope_tx_dropped++; got = 0; }     /* v23: `tx scope nodraw`: read from the link, not drawn */
    if (got) {
        h->len = (uint16_t)O705_MSG_MAX; h->type = O705_EV_SCOPE; h->seq = ++SC.seq;
        f->seq = n; f->span = (uint8_t)span; f->flags = (uint8_t)flags; f->nbins = (uint16_t)O705_SCOPE_BINS;
        sc_t_frame = t ? t : 1;
        for (unsigned i = 0; i < O705_SCOPE_BINS; i++) rx_scope_last[i] = f->bins[i];
        rx_scope_last_span = (uint8_t)span; rx_scope_last_flags = (uint8_t)flags; rx_scope_last_seq = n;
        if (o705_ring_put(api_scope_ring, m, O705_MSG_MAX) == O705_RING_OK) { SC.sent++; rx_scope_frames++; if (SC.tx) rx_scope_tx_frames++; }
        else {
            SC.xrun++; rx_scope_xrun++;
            if (t - SC.t_xrun >= 1000u) { struct o705_set_u8 r = { O705_RING_SCOPE, { 0, 0, 0 } }; SC.t_xrun = t; rt_event(O705_EV_STREAM_XRUN, &r, sizeof r); }
        }
    }
    if (t - SC.t_chk >= 1000u) {                /* no frame for 1 s: the word once more (diag: a word in the ~5 us before a frame is lost) */
        if (ifd_scope_count() == SC.seen) scope_word();
        SC.seen = ifd_scope_count(); SC.t_chk = t;
    }
}

/* ------------------------------------------------------------------ M1.5: the CW practice side tone (cw.c) */
uint32_t rx_cw_last;                         /* the last side-tone word (console `cw`) */
int rx_cw_stone(void) { return R.on && cw_on() && R.caps >= 0 && (R.caps & 0x80); }   /* our IF-DSP's own side tone (7E 00 bit 7) */
int rx_caps_bits(void) { return R.on ? R.caps : -1; }
int rx_usb_if_get(void) { return usb_if_mode; }
int rx_usb_if_set(unsigned mode)
{
    int st;
    if (mode > 1) return O705_EINVAL;
    if (tx_rx_busy()) return O705_ESTATE;
    if ((st = chk()) != O705_OK) return st;
    if (img_dsp_crc_seen != IMG_DSP_USBIF_CRC) {
        if (mode) { log_printf("rx: USB IF unsupported by IF-DSP %08x", img_dsp_crc_seen); return O705_EDENIED; }
    } else if (put(0x7E0F0000u | mode) != IFD_OK) {
        log_printf("rx: USB AF/IF word not sent"); return O705_EIO;
    }
    usb_if_mode = (uint8_t)mode;
    return O705_OK;
}
/* M3 (WP2): the IQ stream's words (rtcore/iq.c) - through the receive guard, never while the transmitter holds the IF-DSP */
int rx_iq_word(uint32_t w)
{
    uint32_t h = w >> 16; int r;
    if (h != 0x7E00u && h != 0x7E01u && h != 0x7E03u) return O705_EINVAL;
    if (tx_rx_busy()) return O705_ESTATE;
    if ((r = chk()) != O705_OK) return r;
    return put(w) == IFD_OK ? O705_OK : O705_EIO;
}
/* 20261219v12 (rtcore/apath.c): the CPU audio paths' words 7E 0C 00 0m / 7E 0D 00 vv (IF-DSP 27A, dsp/CONTRACT.md 7.2) in receive -
 * through the receive guard, never while the transmitter holds the IF-DSP (then tx.c sends them: tx_ap_word) */
int rx_ap_word(uint32_t w)
{
    uint32_t h = w >> 16; int r;
    if ((h != 0x7E0Cu && h != 0x7E0Du) || !rx_allowed(w)) return O705_EINVAL;
    if (tx_rx_busy()) return O705_ESTATE;
    if ((r = chk()) != O705_OK) return r;
    return put(w) == IFD_OK ? O705_OK : O705_EIO;
}
/* wide IQ (rtcore/iqw.c, docs/BANDWIDTH.md): the word AB mm gg oo of the FPGA OWN20W (with the IF-DSP's route word, below) - receive only
 * (AC, the transmit sample word, is never sent from here). While mm != 0 the FPGA's scope links carry samples: the panorama stays on
 * the narrow spans (rx_scope_cfg / rx_scope_open refuse or clamp 4..8). */
int rx_wide_iq;
int rx_wide_word(uint32_t w)
{
    int r;
    if ((w >> 24) != 0xABu) return O705_EINVAL;
    if (tx_rx_busy()) return O705_ESTATE;
    if ((r = chk()) != O705_OK) return r;
    if (w & 0x00030000u) {
        if (SC.span > 3) { SC.span = 3; if (SC.on) (void)scope_word(); R.state_dirty = 1; }
        rx_wide_iq = 1;
    } else rx_wide_iq = 0;
    {   /* two words: the IF-DSP's route 7E 57 0m 00 (dsp/src/wide.inc: an extension sub-function, so no other word pays for its test)
         * and the FPGA's AB word. Route first when the stream starts (the marker must pass), last when it ends */
        uint32_t m = (w >> 16) & 3u, d = 0x7E570000u | m << 8;
        if (m) return put(d) == IFD_OK && put(w) == IFD_OK ? O705_OK : O705_EIO;
        r = put(w) == IFD_OK;
        return put(d) == IFD_OK && r ? O705_OK : O705_EIO;
    }
}
int rx_cw_tone(int on, unsigned pitch_hz)   /* 0 = sent */
{
    if (chk() != O705_OK) return -1;
    if (rx_cw_stone() || S.stone) {             /* word 00 bit 21 (the block's word 0 with the flag); taken back the same way */
        S.stone = (uint8_t)(on && rx_cw_stone());
        rx_cw_last = 0x00400006u | (S.stone ? 0x00200000u : 0);  /* (word 00 as keyed; the exact block word is in `dsp words`) */
        if (apply(0) != O705_OK) return -1;
        if (S.stone || !on) return 0;
    }
    rx_cw_last = on ? 0x44000000u | (uint32_t)(pitch_hz / 10u) << 16 : 0x44000000u;
    return put(rx_cw_last) == IFD_OK ? 0 : -1;   /* the beep oscillator */
}
extern volatile uint8_t tx_link_main;       /* tx.c (v21) */
void rx_cw_level(unsigned pct)
{
    cw_lvl = (uint8_t)(pct > 100 ? 100 : pct);
    if (!R.on || chk() != O705_OK) return;
    S.tone_pct = cw_lvl;
    tx_link_main++; apply(0); tx_link_main--;      /* v21: SET_CW while a CW transmission is keyed: no CW key word from the interrupt meanwhile */
}

/* ---- the service console's `scope` line (M1.5 / v04: the owner's radio showed no scope trace with v03) */
int rx_scope_describe(char *o, int cap)
{
    uint32_t t = ms_now();
    int n = snprintf_(o, cap, "stream %s (opens %u, rate %u/s span %u avg %u), 6C sent %u last %08x, DSP frames %u, to ring %u xrun %u, ",
                      SC.on && R.on ? "OPEN" : "closed", sc_opens, SC.rate * 10u, SC.span, SC.avg, sc_words, sc_last_word, ifd_scope_count(),
                      SC.sent, SC.xrun);
    if (n < cap) n += snprintf_(o + n, cap - n, "ring used %u/8 drops %u, last frame %s%u ms ago, caps %s%x (side tone %s)",
                                o705_ring_used(api_scope_ring), api_scope_ring->drops, sc_t_frame ? "" : "never ", sc_t_frame ? t - sc_t_frame : 0u,
                                R.caps < 0 ? "none " : "", R.caps < 0 ? 0u : (unsigned)R.caps, R.caps >= 0 && (R.caps & 0x80) ? "yes" : "no");
    return n;
}

/* ---- v08: RX health watchdog (radio, v07: the IF-DSP hung after a wide span - HSK0 stuck high, millions of reply words, the 6C word
 * never taken, no frame for minutes, USB audio silent; only a reboot cleared it). Detected here and recovered by a full receiver
 * restart from the built-in images, the operator's state kept (W), the scope stream reopened at its rate; at most one restart in
 * 20 s. Reasons: 1 no scope frame for 2 s with the stream open, 2 a reply flood (> 4000 reply words a second), 3 the 6C word not
 * taken 3 times in a row, 4 the console's `rx restart`. The application gets EV_FAULT code O705_FAULT_RX_RESTART (addr = reason). */
uint32_t rx_restarts, rx_restart_why, rx_restart_ms;
int rx_wide_ok = 1;                         /* v24: spans 4..8 always (proven on the radio v22/v23); SETTINGS_PUT widespan=0 still turns them off (tests) */
int rx_restart(int why)
{
    struct o705_fault f = { O705_FAULT_RX_RESTART, 0, 0, 0 };
    int rate = SC.on ? SC.rate : 0, r;
    static const char *const nm[] = { "", "no scope frame for 2 s", "reply flood", "6C word not taken 3 times", "console" };
    rx_restarts++; rx_restart_why = (uint32_t)why; rx_restart_ms = ms_now();
    log_printf("rx: HEALTH: %s - receiver restarted from the built-in images (restart %u)", why >= 1 && why <= 4 ? nm[why] : "?", rx_restarts);
    stop();
    r = start();
    if (r == O705_OK && rate) {                 /* the stream as it was */
        SC.rate = (uint8_t)rate; scope_word(); ifd_scope_unfresh();
        SC.on = 1; SC.seen = ifd_scope_count(); SC.t_chk = ms_now(); sc_t_frame = ms_now();
    }
    R.state_dirty = 1;
    f.addr = (uint32_t)why; f.pc = (uint32_t)r;
    rt_event(O705_EV_FAULT, &f, sizeof f);
    return r;
}
static void health(uint32_t t)
{
    static uint32_t t_s, rep0, t_open;
    int why = 0;
    if (SC.on && !sc_t_frame && !t_open) t_open = t;
    if (!SC.on) t_open = 0;
    if (SC.on && sc_t_frame && (int32_t)(t - sc_t_frame) > 2000) why = 1;   /* (20261219v07: signed - t may be older than a restart that ran inside this pass and set sc_t_frame / rx_restart_ms; unsigned, that read as 49 days and restarted again) (frames came, then stopped: a program that never sends frames is not restarted for it) */
    if (t - t_s >= 1000u) { if (t_s && ifd.m.replies - rep0 > 4000u) why = 2; rep0 = ifd.m.replies; t_s = t; }
    if (sc_word_fails >= 3) why = 3;
    if (!why || (rx_restart_ms && (int32_t)(t - rx_restart_ms) < 20000)) return;
    if (rx_restarts >= 3) { static int said; if (!said) { said = 1; log_printf("rx: HEALTH: reason %d again after 3 restarts: no more automatic restarts (console `rx restart`)", why); } return; }
    sc_word_fails = 0; t_open = 0;
    rx_restart(why);
    t_s = 0;
}

/* ------------------------------------------------------------------ v21: the equalizer payload (7E 08 TX / 7E 09 RX, IF-DSP 23W,
 * dsp/CONTRACT.md 7) and the receive equalizer */
uint32_t eq_word(int on, const int8_t g[3])
{ return (on ? 0x8000u : 0u) | (uint32_t)(g[0] + 10) << 10 | (uint32_t)(g[1] + 10) << 5 | (uint32_t)(g[2] + 10); }
static const char *num_i(const char *s, int *v)    /* [+-]digits -> the end, 0 = none */
{
    int neg = 0, x = 0, n = 0;
    if (*s == '-') { neg = 1; s++; } else if (*s == '+') s++;
    while (*s >= '0' && *s <= '9' && n < 3) { x = x * 10 + (*s++ - '0'); n++; }
    if (!n || (*s >= '0' && *s <= '9')) return 0;
    *v = neg ? -x : x;
    return s;
}
int eq_parse(const char *s, uint8_t *on, int8_t g[3])
{
    int v[4];
    for (int k = 0; k < 4; k++) {
        if (!(s = num_i(s, &v[k]))) return -1;
        if (k < 3) { if (*s != ',') return -1; s++; }
    }
    if (*s || (v[0] != 0 && v[0] != 1)) return -1;
    for (int k = 1; k < 4; k++) if (v[k] < -10 || v[k] > 10) return -1;
    *on = (uint8_t)v[0]; g[0] = (int8_t)v[1]; g[1] = (int8_t)v[2]; g[2] = (int8_t)v[3];
    return 0;
}
int eq_args(const char *p, uint8_t *on, int8_t g[3])
{
    int v[3];
    while (*p == ' ') p++;
    if (!strcmp(p, "on")) { *on = 1; return 0; }
    if (!strcmp(p, "off")) { *on = 0; return 0; }
    for (int k = 0; k < 3; k++) {
        while (*p == ' ') p++;
        if (!(p = num_i(p, &v[k])) || v[k] < -10 || v[k] > 10) return -1;
        if (k < 2 && *p != ' ') return -1;
    }
    while (*p == ' ') p++;
    if (*p) return -1;
    *on = 1; g[0] = (int8_t)v[0]; g[1] = (int8_t)v[1]; g[2] = (int8_t)v[2];
    return 0;
}
int eq_text(char *o, int cap, int on, const int8_t g[3])
{
    return snprintf_(o, cap, "%s %s%d/%s%d/%s%d dB", on ? "ON" : "off", g[0] > 0 ? "+" : "", g[0], g[1] > 0 ? "+" : "", g[1],
                     g[2] > 0 ? "+" : "", g[2]);          /* low / mid / high */
}
static struct { uint8_t on, pending; int8_t g[3]; uint32_t sent_n, last; } RQ;
static uint32_t rq_word(void) { return 0x7E090000u | eq_word(RQ.on, RQ.g); }
static void rx_eq_send(void)
{
    uint32_t w = rq_word();
    if (put(w) == IFD_OK) { RQ.pending = 0; RQ.sent_n++; RQ.last = w; }
}
static void rx_eq_start(void) { RQ.pending = 0; if (RQ.on) rx_eq_send(); }      /* (the DSP starts with the equalizer off) */
static void rx_eq_poll(void) { if (RQ.pending && chk() == O705_OK) rx_eq_send(); }
static void rx_eq_changed(void) { RQ.pending = 1; if (R.on && !tx_rx_busy() && chk() == O705_OK) rx_eq_send(); }
/* 20261218 (PMR446, FM tones; docs/PMR.md): the receive tone squelch. Key rxtone (RAM; tone.c tokens "0" / "c885" / "d023n"), sent as our
 * IF-DSP's 7E 0B word (dsp/CONTRACT.md: bits 15..12 kind 1 CTCSS / 2 DCS normal / 3 DCS inverted, bits 8..0 the CTCSS table index or the
 * 9-bit DCS code): in FM the IF-DSP keeps the speaker gate closed unless that tone / code is heard and reports it in the class-A word
 * (bit 8 on, bit 9 heard). EV_STATE: O705_ST_TSQL while a tone is set in FM, O705_ST_TONE while it is heard (the PMR scan's busy test). */
static struct { int8_t kind; int16_t val; uint8_t pending, heard; uint32_t sent_n; } RT;
static uint32_t rt_word(void) { return 0x7E0B0000u | (RT.kind ? ((uint32_t)RT.kind << 12 | (uint32_t)RT.val) : 0u); }
static void rx_tone_send(void) { if (put(rt_word()) == IFD_OK) { RT.pending = 0; RT.sent_n++; } }
static void rx_tone_start(void) { RT.pending = 0; RT.heard = 0; if (RT.kind) rx_tone_send(); }   /* (the program starts with it off) */
static void rx_tone_poll(void) { if (RT.pending && chk() == O705_OK) rx_tone_send(); }
static int rx_tsql(void) { return RT.kind && S.mode == M_FM; }
static int rx_tone_ok(void) { return rx_tsql() && RT.heard; }
static void rx_tone_heard(void)             /* after a status poll: the class-A word's bit 9 */
{
    int h = rx_tsql() && ifd.m.cla_valid && (ifd.m.cla & 0x200u);
    if (h != RT.heard) { RT.heard = (uint8_t)h; R.state_dirty = 1; }
}
/* 20261219 (integration, coordinator): the tone module is in IF-DSP 25Y, which is HELD BACK (a unified IF-DSP image is being built);
 * this build runs 25U, which has no 7E 0B. So a receive tone is refused (ENOTIMPL, logged once) and nothing is sent: plain carrier
 * squelch as before. RX_TONE_DSP = 1 again with the image that has the tone module. */
#define RX_TONE_DSP 1                       /* 20261220 (unified merge): IF-DSP 27A has the tone module (7E 0B) */
static int rx_tone_setting(const char *kv, int put_, char *out, int cap)
{
    int k, v;
    static uint8_t said;
    if (strncmp(kv, "rxtone", 6) || (kv[6] != '=' && kv[6])) return 0;
    if (!put_) { int n = snprintf_(out, cap, "rxtone="); tone_text(out + n, cap - n, RT.kind, RT.val); return 1; }
    if (kv[6] != '=' || tone_parse(kv + 7, &k, &v)) return -O705_ERANGE;
    if (k && !RX_TONE_DSP) {
        if (!said) { said = 1; log_printf("rx: receive tone squelch (CTCSS / DCS) not available: IF-DSP 25U has no tone module (held back until the unified IF-DSP image)"); }
        return -O705_ENOTIMPL;
    }
    if (k != RT.kind || v != RT.val) {
        RT.kind = (int8_t)k; RT.val = (int16_t)v; RT.pending = 1; RT.heard = 0; ifd.m.cla_valid = 0; R.state_dirty = 1;
        if (R.on && !tx_rx_busy() && chk() == O705_OK) rx_tone_send();
    }
    return 1;
}
int rx_setting(const char *kv, int put_, char *out, int cap)
{
    uint8_t on; int8_t g[3];
    { int u = utc_setting(kv, put_, out, cap); if (u) return u; }      /* M3: utc_off (rtcore/utc.c, RAM only) */
    { int u = rx_tone_setting(kv, put_, out, cap); if (u) return u; }  /* 20261218: rxtone */
    if (!strncmp(kv, "fmsql", 5) && (kv[5] == '=' || !kv[5])) {         /* 20261225: the FM noise squelch (RAM) */
        if (!put_) { snprintf_(out, cap, "fmsql=%u", fm_nsql); return 1; }
        if (kv[5] != '=' || (kv[6] != '0' && kv[6] != '1') || kv[7]) return -O705_ERANGE;
        fm_nsql = (uint8_t)(kv[6] - '0'); return 1;
    }
    if (strncmp(kv, "rxeq", 4) || (kv[4] != '=' && kv[4])) return 0;
    if (!put_) { snprintf_(out, cap, "rxeq=%u,%d,%d,%d", RQ.on, RQ.g[0], RQ.g[1], RQ.g[2]); return 1; }
    if (kv[4] != '=' || eq_parse(kv + 5, &on, g)) return -O705_ERANGE;
    RQ.on = on; RQ.g[0] = g[0]; RQ.g[1] = g[1]; RQ.g[2] = g[2];
    rx_eq_changed();
    return 1;
}
int rx_eq_console(const char *a, char *o, int cap)
{
    uint8_t on = RQ.on; int8_t g[3] = { RQ.g[0], RQ.g[1], RQ.g[2] }; char kv[32], t[40]; int n;
    while (*a == ' ') a++;
    if (*a && eq_args(a, &on, g)) return snprintf_(o, cap, "rx: usage: rx eq <low> <mid> <high> (-10..+10 dB, turns it on) | on | off");
    if (*a) { snprintf_(kv, sizeof kv, "rxeq=%u,%d,%d,%d", on, g[0], g[1], g[2]); (void)rx_setting(kv, 1, t, sizeof t); }
    n = snprintf_(o, cap, "rx: equalizer ");
    if (n < cap) n += eq_text(o + n, cap - n, RQ.on, RQ.g);
    if (n < cap) n += snprintf_(o + n, cap - n, ", word %08x (low shelf 200 Hz, peak 1 kHz, high shelf 2.5 kHz; speaker / phones only) %s", rq_word(),
                                !R.on ? "(sent at the receiver start)" : RQ.pending ? "(pending: sent when the transmitter gives the IF-DSP back)" : "(sent)");
    return n;
}
