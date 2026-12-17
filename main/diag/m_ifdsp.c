/* open705 - module m_ifdsp: the IF-DSP (SHARC IC202, running ICOM's own DSP program) + FPGA signal chain in
 * RECEIVE, as a receiver control API (m_ifdsp.h), the console command `ifdsp ...` and the test group m_ifdsp.
 *
 * Everything the main CPU sends is one 32-bit command word on RSPI3 (opcode in the top byte). The stock firmware
 * keeps a block of 27 words (table 0x204987C0), rebuilds the whole block from its settings (builder FUN_2011b120)
 * and sends the words that changed (FUN_2011977c). This file does the same: struct rxset = the settings,
 * build() = the builder, sync() = the sender. Layouts, sources and confidence of every word: main/diag/M_IFDSP.md.
 *
 * Bring-up (FPGA configuration from IC553, SHARC boot stream) is main/drivers/dspfpga.c (mif_bringup / mif_teardown; until M1.2 t_dsp.c through m_ifdsp_glue.h).
 * The FPGA's tuning word is not on RSPI3: the sub-CPU clocks it into the FPGA; here it is asked for with the open
 * sub-CPU firmware's command FD 14 (stock rule), see tune().
 *
 * Receive only: put() is the one function that transmits a command word and it sends nothing that mif_allowed()
 * does not pass (no transmit bit, no keying, no TX audio, no change of the FPGA's boot-select field). */
#include "diag.h"
#include "probe.h"
#include "rails.h"
#include "dsplink.h"
#include "subcpu.h"
#include "sub_diag.h"
#include "m_ifdsp.h"
#include "ifdsp.h"                          /* main/drivers/ifdsp.h: the command link (M1.2) */
#include "m_tx.h"                           /* mtx_cal_default[]: the stock default calibration block (S-meter rows per band) */
int  mb_dcdc_restore(void);                 /* main/drivers/dspfpga.c: `fpga dcdc` word back to the image default before the stop */
uint32_t mb_dcdc_default(void);
int  mb_dsp_src(void);                      /* m_boot: 1 = the IF-DSP program is ours, from the card */
int  mif_stone_ok(void);

int  mif_bringup(struct tctx *c, int *st, uint32_t *boot_bytes);       /* main/drivers/dspfpga.c */
void mif_teardown(void);

/* ---- the settings (what the stock firmware keeps in its state struct 0x203E1B30) */
struct rxset {
    uint32_t hz;
    uint8_t  mode, fil;                     /* MIF_*, 1..3 */
    uint8_t  af, rf;
    uint8_t  agc; int8_t agc_idx;           /* MIF_AGC_*; idx >= 0: explicit time-constant index */
    uint8_t  nb, nb_level, nr, nr_level;
    uint8_t  notch, notch_pos, notch_w;     /* 0 off, 1 auto, 2 manual (one selector, as stock st+0x395) */
    uint8_t  route, preamp, muted;
    int8_t   shape;                         /* -1 = the mode's default, 0 sharp, 1 soft */
    uint8_t  pb;                            /* 0 = filter table, 1 = edges lo..hi, 2 = narrow centre / width */
    int16_t  lo, hi, centre, width;
    uint16_t pitch;                         /* CW pitch, Hz */
    uint8_t  tone_pct;                      /* beep / side-tone level bytes (words 50 / 52 bytes 2, 1) x tone_pct / 100; 100 = stock (m_cw.c) */
    uint8_t  stone;                         /* 08M: CW side tone keyed (word 00 bit 21; only with mif_stone_ok(), see mif_allowed) */
};
struct fdef { uint8_t form; int16_t a, b; };    /* 1: edges a..b Hz; 2: narrow, centre a (0 = CW pitch), width b; 3: FM, width a */
static const struct mdef {
    const char *name, *cmd;
    uint8_t code, cls, soft;                /* word 22 code (table 0x2030C02D); class (FUN_2002e534); default shape */
    uint16_t flags;                         /* stock row flags (table 0x2030C038): 1 edges, 4 FM, 8 NB, 10 NR, 20 ANF, 40 MN, 400 RTTY; classes 0..2
                                             * have a second row (flags 2 instead of 1) for the narrow form */
    uint8_t agc[3];                         /* time-constant index for FAST / MID / SLOW */
    struct fdef f[3];
} MD[MIF_NMODES] = {
    { "LSB",    "lsb",   0x01, 0, 1, 0x0179, { 2, 7, 12 },  { { 1, 0, 3000 }, { 1, 300, 2700 }, { 1, 600, 2400 } } },
    { "USB",    "usb",   0x00, 0, 1, 0x0179, { 2, 7, 12 },  { { 1, 0, 3000 }, { 1, 300, 2700 }, { 1, 600, 2400 } } },
    { "CW",     "cw",    0x02, 1, 0, 0x02D9, { 0, 3, 5 },   { { 1, 300, 1500 }, { 2, 0, 500 }, { 2, 0, 250 } } },
    { "CW-R",   "cwr",   0x03, 1, 0, 0x02D9, { 0, 3, 5 },   { { 1, 300, 1500 }, { 2, 0, 500 }, { 2, 0, 250 } } },
    { "RTTY",   "rtty",  0x04, 2, 0, 0x0459, { 0, 3, 5 },   { { 1, 1000, 3400 }, { 2, 2210, 500 }, { 2, 2210, 250 } } },
    { "RTTY-R", "rttyr", 0x05, 2, 0, 0x0459, { 0, 3, 5 },   { { 1, 1000, 3400 }, { 2, 2210, 500 }, { 2, 2210, 250 } } },
    { "AM",     "am",    0x0A, 3, 0, 0x01F9, { 9, 11, 12 }, { { 1, -4500, 4500 }, { 1, -3000, 3000 }, { 1, -1500, 1500 } } },
    { "FM",     "fm",    0x0C, 4, 0, 0x0134, { 0, 0, 0 },   { { 3, 15000, 0 }, { 3, 10000, 0 }, { 3, 7000, 0 } } },
    { "WFM",    "wfm",   0x0F, 5, 0, 0x0110, { 0, 0, 0 },   { { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 } } },                    /* no filter word (row flags) */
    { "DV",     "dv",    0x10, 5, 0, 0x0014, { 0, 0, 0 },   { { 3, 15000, 0 }, { 3, 10000, 0 }, { 3, 7000, 0 } } },         /* widths not traced: FM's */
};
#define RTTY_MARK  2125
#define RTTY_SHIFT 170
#define G_BASE     0x01841650u              /* word 01 as the stock firmware keeps it in receive, AF gate closed, HF */
#define G_OPEN     0x00000800u              /* bit 11: AF gate open (squelch open) */
#define G_USB      0x00004000u              /* bit 14: AF to the USB codec (IC301 ROUT -> USB_AF -> IC1191; SM p81 700 540 200 150, p87 180 420 180 240).
                                             * Stock: FUN_2011b5dc decides it, FUN_2011ac1c writes it; 0 without USB (the trace G_BASE comes from),
                                             * 1 in the 145 MHz trace (01845650 / 01845e51 / 01845e50). With "USB AF SQL" off it does not follow the
                                             * squelch. Its effect inside ICOM's DSP program is not proven here: only the radio can show it. */
static uint8_t usb_af;                      /* `audio usb on|off`: 0 after every start of the image */
#define G_HOLD     (G_BASE | 1u)            /* bit 0: receiver HOLD. Stock sets it around every change and while the synthesizer is
                                             * unlocked, and clears it once tuned and locked - on every band. While it is set ICOM's DSP
                                             * program reports level 0 / noise 0 and gives no audio (it is NOT a "V/UHF path" bit). */
#define F_LOCK     IFD_F_LOCK               /* from here up stock looks at UNLK (P0_4, the LMX2571's lock detector; main/drivers/ifdsp.c waits / watches) */
#define UNLK_MS    3u                       /* stock: UNLK low for about 3 ms = unlocked (main/drivers/ifdsp.c ifd_lock_watch) */

static const uint32_t DEFAULTS[MIF_NWORDS] = {      /* the block the stock firmware sends once after the DSP started (trace) */
    0x00000000, 0x01000200, 0x020000A0, 0x11000000, 0x13000000, 0x20000000, 0x22000000, 0x2300FF00, 0x24000000,
    0x25000000, 0x27000000, 0x4007BDEF, 0x41000000, 0x42000000, 0x43000000, 0x44000000, 0x45000000, 0x46000000,
    0x50000000, 0x51000000, 0x52000000, 0x57000000, 0x58000000, 0x59000000, 0x61000000, 0x62000000, 0x71000000 };

static struct rxset S;
static struct {
    int on, own_rails, sq_open;
    int lent;                               /* the session is with the transmit module (mif_lend .. mif_return): nothing is sent from here */
    int aud_closed;                         /* module AUDIO's mute (mif_audio_gate): the AF gate stays closed whatever the squelch decides */
    /* (M1.2: the block the DSP has, words sent / refused, the console's word log, the meter and the UNLK timer are the link's:
     * main/drivers/ifdsp.h struct ifd_link ifd) */
    uint32_t ident[6], boot_bytes;
    int tune_ok; uint32_t tune_word; char tune_why[72];     /* tune_ok 2 = by ICOM's sub firmware in its operate mode (word computed, not read back) */
    int sub0;                                               /* ICOM's sub firmware was put into its operate mode by tune() */
    int held;                               /* word 01 keeps bit 0 because the PLL is not locked (>= F_LOCK): on, but deaf - never shown as plain "on" */
    uint8_t sql, nsql;
    char err[96]; int err_st;
    int dcdc_back;                          /* mif_stop sent a7000000 (our FPGA's DC-DC word of `fpga dcdc` taken back) */
    int rf_auto;                          /* the receive RF path (rf_path.c) was idle at mif_start and brought up from here: mif_stop gives it back */
    int rf_res;                             /* last rfp_tune() result (RFP_T_*), RF_NONE = not looked at (test runs: own_rails 0) */
    int caps;                               /* 08M: vv cc (16 bits) of our program's `7E 00` reply FE 4F vv cc; -1 = no reply (ICOM's program) / not asked */
} R;
#define RF_NONE 9
/* radio 2026-12-08: without the RF front-end shift registers (IC152..156, service manual p89) loaded the receiver hears
 * nothing. Outside the test runs (own_rails) the receiver selects the band row of its frequency as `band <MHz>` does
 * (rf_path.c rfp_tune: only on a row change; inside the row the tuned-filter D/A words follow), and word 27 follows the
 * pre-amplifier that leaves on. */
static void rf_follow(uint32_t hz)
{
    R.rf_res = R.own_rails ? rfp_tune(hz) : RF_NONE;
    if (R.rf_res == RFP_T_ROW || R.rf_res == RFP_T_FAIL) S.preamp = rfp_preamp() != 0;  /* inside the row `ifdsp pre` stays */
}
int (*mif_tune_hook)(uint32_t hz, uint32_t *word);

/* ------------------------------------------------------------------ words from settings (the stock builder) */
static int normal_side(int mode) { return mode == MIF_LSB || mode == MIF_CW || mode == MIF_RTTY; }  /* row base mode = mode */
static unsigned rx_gain(uint32_t hz, int pre)       /* word 27: stock default rows of the adjust block (P.AMP off / on) */
{
    if (hz < 25000000u) return pre ? 0x37 : 0x4A;
    if (hz < 75000000u) return pre ? 0x31 : 0x38;
    if (hz < 300000000u) return pre ? 0x37 : 0x72;
    return pre ? 0x41 : 0x68;
}
static unsigned af_chan(unsigned af)                /* word 50 / 52 bytes 2, 1 (beep / side tone level) against the AF setting */
{
    static const uint8_t x[6] = { 96, 128, 160, 192, 224, 255 }, y[6] = { 0x80, 0x65, 0x41, 0x2F, 0x2B, 0x28 };
    if (af <= x[0]) return y[0];
    for (int i = 1; i < 6; i++)
        if (af <= x[i]) return (unsigned)((int)y[i - 1] + ((int)y[i] - (int)y[i - 1]) * (int)(af - x[i - 1]) / (int)(x[i] - x[i - 1]));
    return y[5];
}
static uint32_t w_filter(const struct rxset *s)     /* word 20 (edges) or 21 (narrow / FM); 0 = the mode has none */
{
    const struct mdef *m = &MD[s->mode];
    const struct fdef *f = &m->f[s->fil - 1];
    unsigned nrm = (unsigned)normal_side(s->mode);
    int form = f->form, a = f->a, b = f->b;
    if (s->pb == 1 && (m->flags & 1)) { form = 1; a = s->lo; b = s->hi; }
    else if (s->pb == 2 && m->cls <= 2) { form = 2; a = s->centre; b = s->width; }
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
static uint32_t w_notch(const struct rxset *s)      /* stock FUN_20119bf8 */
{
    const struct mdef *m = &MD[s->mode];
    int step = m->cls == 3 ? 8 : 4, centre = m->cls == 1 ? s->pitch / 5 : (m->cls == 0 || m->cls == 2) ? 300 : 4;
    int nrm = normal_side(s->mode), pos = s->notch_pos ? s->notch_pos : 1, v, neg;
    if (nrm) step = -step;
    v = step * (pos - 128) + centre;
    neg = v < 0; if (neg) v = -v;
    return 0x25000000u | (uint32_t)(neg ^ nrm) << 23 | ((2u - s->notch_w) & 3u) << 16 | ((uint32_t)v & 0x3FFu);
}
static unsigned agc_index(const struct rxset *s)
{
    if (s->agc == MIF_AGC_OFF) return 0;
    return (unsigned)(s->agc_idx >= 0 ? s->agc_idx : MD[s->mode].agc[s->agc - 1]) & 0xFu;
}
static void build(const struct rxset *s, uint32_t t[MIF_NWORDS], const uint32_t *prev)
{
    const struct mdef *m = &MD[s->mode];
    unsigned fl = m->flags, code = (s->mode == MIF_FM && s->fil != 1) ? 0x0Bu : m->code, ch = af_chan(s->af) * s->tone_pct / 100u;
    int bfo = s->mode == MIF_CW ? s->pitch : s->mode == MIF_CWR ? -(int)s->pitch
            : s->mode == MIF_RTTY ? RTTY_MARK : s->mode == MIF_RTTYR ? -(RTTY_MARK + RTTY_SHIFT) : 0;
    uint32_t f = w_filter(s);
    t[0] = 0x00400006u | (s->agc != MIF_AGC_OFF ? 0x100u : 0) | (((fl & 0x08) && s->nb) ? 0x4000u : 0) | (((fl & 0x10) && s->nr) ? 0x2000u : 0)
         | (((fl & 0x20) && s->notch == 1) ? 0x1000u : 0) | (m->cls == 2 ? 0x800u : 0) | (((fl & 0x40) && s->notch == 2) ? 0x40u : 0)
         | (s->stone ? 0x00200000u : 0);                                /* 08M: side tone in receive (23E / 23F), bit 23 never */
    t[1] = prev[1];                                                     /* word 01: gate(), not the block */
    t[2] = 0x020000A0u | (uint32_t)s->route << 8 | (s->hz < 25000000u ? 4u : 0) | ((m->cls != 0 && m->cls != 3) ? 2u : 0) | (m->cls == 3 ? 1u : 0);
    t[3] = 0x11000000u | ((uint32_t)bfo & 0x1FFFu);
    t[4] = 0x13000000u | s->hz / 100u;
    t[5] = f ? f : prev[5];
    t[6] = 0x22000013u | code << 16 | code << 8;
    t[7] = 0x23000000u | (uint32_t)s->rf << 8 | agc_index(s);
    t[8] = 0x24078000u | s->nb_level;                                   /* depth 7, width 0x80: the menu defaults */
    t[9] = (t[0] & 0x40u) ? w_notch(s) : prev[9];
    t[10] = 0x27000000u | rx_gain(s->hz, s->preamp) << 8;
    t[11] = 0x4007BDEFu;
    t[12] = 0x41000000u;
    t[13] = 0x42000000u | ((fl & 0x400) ? 8u << 18 : 0) | ((unsigned)((RTTY_MARK - 1000) / 5) & 0x1FFu) << 9 | (RTTY_SHIFT / 5);
    t[14] = 0x43000000u | ((unsigned)((s->pitch - 300) / 5) & 0x7Fu) << 8;
    t[15] = 0x44000000u;
    t[16] = 0x45800000u;
    t[17] = ((fl & 0x10) && s->nr) ? 0x46000000u | (s->nr_level & 0xFu) : prev[17];
    t[18] = s->muted ? 0x50000000u : 0x50000000u | ch << 16 | ch << 8 | s->af;
    t[19] = 0x51808064u;
    t[20] = s->muted ? 0x52000000u : 0x52000000u | ch << 16 | ch << 8 | s->af;
    t[21] = 0x572B2B00u;
    t[22] = 0x58000000u; t[23] = 0x59000000u; t[24] = 0x61000000u; t[25] = 0x62000000u; t[26] = 0x71000000u;
}
static void defaults(struct rxset *s, uint32_t hz, int mode, int fil)
{
    memset(s, 0, sizeof *s);
    s->hz = hz; s->mode = (uint8_t)mode; s->fil = (uint8_t)fil;
    s->af = 0x33; s->rf = 0xFF; s->agc = MIF_AGC_MID; s->agc_idx = -1; s->nb_level = 0x80; s->notch_pos = 128; s->notch_w = 1;
    s->route = 1; s->shape = -1; s->pitch = 600; s->tone_pct = 100;
}
void mif_words(uint32_t hz, int mode, int fil, uint32_t out[MIF_NWORDS])
{
    struct rxset s;
    defaults(&s, hz, mode, fil);
    build(&s, out, DEFAULTS);
    out[0] |= 0x200u;                                                   /* bit 9: set in the first word 00 after a start (trace 00400306) */
    (void)hz;
    out[1] = G_BASE | G_OPEN;                                           /* gate open, no hold: what the receiver ends with on every band once tuned and locked */
}

/* ------------------------------------------------------------------ the link */
int mif_allowed(uint32_t w)
{
    static const uint8_t ok[] = { 0x00, 0x01, 0x02, 0x11, 0x12, 0x13, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x27, 0x30, 0x31, 0x40, 0x41, 0x42,
                                  0x43, 0x44, 0x45, 0x46, 0x50, 0x51, 0x52, 0x57, 0x58, 0x59, 0x61, 0x62, 0x6C, 0x71, 0xE0 };
    static const uint8_t modes[] = { 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x0A, 0x0B, 0x0C, 0x0F, 0x10 };
    uint32_t op = w >> 24, i;
    /* 08M: 7E 05 00 LL = transmit attenuation LL 0..60 dB of our 23G / 23H - only to OUR program reporting bit 15 of its
     * 7E 00 reply; every other 7E word (and 7E 05 to any other program) stays refused */
    if (op == 0x7E)
        return (w & 0x00FFFF00u) == 0x00050000u && (w & 0xFFu) <= 60u && R.on && R.caps >= 0 && (R.caps & (int)MIF_CAP_CARRIER_LEVEL) && mb_dsp_src();
    for (i = 0; i < sizeof ok && ok[i] != op; i++) { }
    if (i == sizeof ok) return 0;
    /* word 00: 23 transmit, 21 keyer, 20 / 19 TX tone, 16 CW key, 15 FSK key, 10 modulation routing, 4 TX modulation, 3 tone key.
     * 08M: bit 21 ALONE (23 and every other bit of the set clear) passes only with mif_stone_ok(): `ifdsp stone on` (OFF at every
     * start, not stored - the owner's decision is pending) AND our program running AND its 7E 00 reply has cc bit 7 (side tone in
     * receive; dsp/RADIO_TEST.md: dsp_rx FE4F01E5, dsp_trx FE4F01E7). Our 23E / 23F key the tone with it in receive, no transmit. */
    if (op == 0x00 && (w & 0x00B98418u) && !((w & 0x00B98418u) == 0x00200000u && mif_stone_ok())) return 0;
    if (op == 0x02 && (w & 0xB0u) != 0xA0u) return 0;                   /* the FPGA's boot-select field must stay at "run" */
    if (op == 0x22) {                                                   /* byte 2 = TRANSMIT mode: only "the receive mode" */
        uint32_t txm = (w >> 16) & 0xFFu, rxm = (w >> 8) & 0xFFu, lo = w & 0xFFu;
        for (i = 0; i < sizeof modes && modes[i] != rxm; i++) { }
        if (txm != rxm || i == sizeof modes || (lo != 0x00u && lo != 0x13u && lo != 0x19u)) return 0;
    }
    if (op == 0x40 && w != 0x4007BDEFu) return 0;                       /* only the stock value */
    if ((op == 0x58 || op == 0x59) && (w & 0x00FFFFFFu)) return 0;      /* TX audio levels / monitor */
    if (op == 0xE0 && (w & 0x00FFFFF8u)) return 0;
    if (op == 0x6C && (((w >> 16) & 0xFFu) > 3u || ((w >> 8) & 0xFFu) > 8u || (w & 0xFFu) > 8u)) return 0;   /* own IF-DSP scope: rate, span, average */
    return 1;
}
/* the word sender, the reply handler (meter, scope frames), identity and the 7E 00 query are the link's: main/drivers/ifdsp.c (M1.2).
 * put(): every word through the guard above (ifd_open(mif_allowed, ...) at mif_start); a refused word is said here. */
static void refused_say(uint32_t w) { dprintf("ifdsp: word %08x refused by the receive guard: not sent", w); }
static int put(uint32_t w) { return ifd_put(w); }
/* 08M: the CW side tone of OUR IF-DSP in receive (23E / 23F), keyed by word 00 bit 21 - behind `ifdsp stone on`, OFF at every
 * start of the image (not stored: the owner decides). m_cw uses it when ready, else the beep oscillator (word 44). */
int mif_stone_enable;
int mif_stone_ok(void) { return mif_stone_enable && R.on && !R.lent && R.caps >= 0 && (R.caps & 0x80) && mb_dsp_src(); }
int mif_stone_ready(void) { return mif_stone_ok(); }
int mif_dsp_caps(void) { return R.on ? R.caps : -1; }
static int diff(void)                               /* words of the block that the settings changed */
{
    uint32_t t[MIF_NWORDS]; int n = 0;
    build(&S, t, ifd.w);
    for (int i = 0; i < MIF_NWORDS; i++) if (i != 1 && t[i] != ifd.w[i]) n++;
    return n;
}
static int sync(void)                               /* stock FUN_2011977c: the changed words, in table order (main/drivers/ifdsp.c ifd_sync) */
{
    uint32_t t[MIF_NWORDS];
    build(&S, t, ifd.w);
    return ifd_sync(t);
}
static int gate(uint32_t w)
{
    w = (w & ~G_USB) | (usb_af ? G_USB : 0);                            /* every word 01 of the receiver carries the USB AF gate as it is set */
    return ifd_word01(w);
}
static uint32_t gate_word(void)                     /* the one place that composes word 01: gate decision, + bit 0 while held (stock: "..51") */
{
    if (S.muted) return G_HOLD;
    return G_BASE | ((R.sq_open && !R.aud_closed) ? G_OPEN : 0) | (R.held ? 1u : 0);
}
/* After tuning, at F_LOCK and above: the hold stays until the lock detector reads locked (main/drivers/ifdsp.c ifd_lock_wait; stock at
 * 145 MHz: 01845e51, LMX2571 writes, FPGA word, RF / PA frames, D/A, relay pulse, 01845e50 about 4.7 ms after the hold). */
static int lock_wait(void) { return ifd_lock_wait(S.hz); }
static int release(void)                            /* after a hold: stock sends ..51, [lock], ..50, then the gate decision */
{
    int r;
    ifd_lock_reset();
    if (S.muted) { R.held = 0; return MIF_OK; }     /* (muted: word 01 stays G_HOLD; the lock is looked at when the mute ends) */
    R.held = !lock_wait();
    if (!R.held && (r = gate(G_BASE)) != MIF_OK) return r;
    return gate(gate_word());
}
/* Lock supervision while receiving at F_LOCK and above, as stock: UNLK low for UNLK_MS -> word 01 with bit 0, once; locked
 * again -> the gate word without it, once (the timer: main/drivers/ifdsp.c ifd_lock_watch). Called from the main loop (m_ifdsp_poll)
 * and from every status poll. */
static void lock_watch(void)
{
    switch (ifd_lock_watch(S.hz, S.muted, R.held)) {
    case IFD_LOCK_BACK:
        R.held = 0;
        if (gate(gate_word()) == MIF_OK) dprintf("ifdsp: PLL locked (UNLK high) at %u Hz: hold taken back, word 01 = %08x", S.hz, ifd.w[1]);
        break;
    case IFD_LOCK_LOST:
        R.held = 1;
        if (gate(gate_word()) == MIF_OK)
            dprintf("ifdsp: HELD: PLL unlocked (UNLK low for %u ms) at %u Hz: word 01 = %08x, no reception until it locks", UNLK_MS, S.hz, ifd.w[1]);
        break;
    }
}

/* ------------------------------------------------------------------ session */
static int alive(void) { return ifd_alive(); }      /* another test (group dsp) resets FPGA and DSP: the receiver is gone then */
/* ICOM's sub firmware back to mode 2 (frames as the transmit module's shut-down); every way out of a session that tune() entered the
 * operate mode in goes through here (stop, lost, failed start, failed return): mode 0 left behind keeps the PLL / transmit gate armed */
static void sub_back_to_mode2(void)
{
    static const uint8_t zero[13] = { 0xFC, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFE }, pll0[4] = { 0xFC, 0x0D, 0x00, 0xFE };
    if (!R.sub0) return;
    sub_tx(zero, 13); sub_tx(pll0, 4);
    if (sub_wake() == SUB_OK) sub_backlight(60);
    R.sub0 = 0;
}
static void lost(void)
{
    int own = R.own_rails;
    R.on = 0; R.lent = 0; R.rf_auto = 0;   /* (a path left up is the operator's now: `rfoff`; a test run ends it anyway) */
    sub_back_to_mode2();
    if (rails_pwrs_is_on()) { mif_teardown(); if (own) rails_put(); }
}
static int chk(void)
{
    if (!R.on) return MIF_E_OFF;
    if (!alive()) { lost(); return MIF_E_LOST; }
    if (R.lent) return MIF_E_BUSY;
    return MIF_OK;
}
int mif_is_on(void) { return R.on && alive(); }
int mif_lent(void) { return R.on && R.lent; }          /* 08Q: the receiver is with another module (RADIO leaves it alone) */
/* 08Q, the transmit module before it keys: our program asked AGAIN (7E 00, polled) - proof that the IF-DSP runs and answers
 * now; the cc is kept. -1 = no answer (or not ours / receiver off / lent) */
int mif_caps_now(void)
{
    if (chk() != MIF_OK) return -1;
    R.caps = ifd_caps_query();
    return R.caps;
}
void mif_sub_mode2(void) { R.sub0 = 0; }                 /* the transmit module put the sub-CPU back into mode 2: tune() enters the operate mode again */

/* FPGA tuning word (30 bit, Hz; f >= 25 MHz: f mod 1 MHz + 25.162 MHz - stock sub-CPU firmware 0x0800247A). The sub-CPU owns the
 * wires to the FPGA (PA8 / PA9 / PA10). Open sub-CPU firmware: FD 14 <Hz, 4 bytes> does exactly this (2.00: FD 15, with the LO). ICOM's sub-CPU firmware tunes
 * only in its operate mode (FB A1 + frequency bytes), which also arms the PLL and the transmit gate: entered from here (R.sub0), with the TX bit
 * 0 in every frame, and left again by sub_back_to_mode2() when the session ends, however it ends. */
static int tune(uint32_t hz)
{
    static uint8_t rep[SUB_REPLY];
    char id[13]; uint8_t a[4], d[12], st = 0xFF, c; int k;
    R.tune_ok = 0; R.tune_word = 0;
    if (mif_tune_hook) {
        if (mif_tune_hook(hz, &R.tune_word)) { R.tune_ok = 1; return 1; }
        snprintf_(R.tune_why, sizeof R.tune_why, "the tuning hook failed");
        return 0;
    }
    if (!ui_sub_ok) { snprintf_(R.tune_why, sizeof R.tune_why, "the sub-CPU link is not up"); return 0; }
    if (sub_fw_open != 1) {
        id[0] = 0;
        if (sub_fw_open < 0) sub_read_ident(rep, id, 300);              /* (once: known to be ICOM's, the sub-CPU may be in mode 0 and would not answer) */
        if (sub_fw_open != 1) {
            /* ICOM's sub firmware (radio, 2026-12-07): it tunes the FPGA and the first LO only in its operate mode. The same
             * stock frames the transmit module keys with, the TX bit 0: FB A1 A1 FE, FC 0D 07|03 FE, FC 02 04 00 00 00 <BCD Hz> 00 FE.
             * TXS needs the TX bit AND SCTXS high; neither is touched here. The word is not read back: it is computed as that
             * firmware does (stock 0x0800247A). mif_stop() puts the sub-CPU back into mode 2. */
            static const uint8_t a1[4] = { 0xFB, 0xA1, 0xA1, 0xFE };
            uint8_t pll[4] = { 0xFC, 0x0D, (uint8_t)(hz < 25000000u ? 0x07 : 0x03), 0xFE }, f[13];
            uint32_t v = hz; int r;
            if (sub_fw_open < 0) { snprintf_(R.tune_why, sizeof R.tune_why, "the sub-CPU gives no identity"); return 0; }
            f[0] = 0xFC; f[1] = 0x02; f[2] = 0x04; f[3] = f[4] = f[5] = 0; f[11] = 0; f[12] = 0xFE;
            for (int q = 10; q >= 6; q--) { f[q] = (uint8_t)((v % 10u) | ((v / 10u) % 10u) << 4); v /= 100u; }
            r = SUB_OK;
            if (!R.sub0) { r = sub_tx(a1, 4); if (r == SUB_OK) { R.sub0 = 1; sub_backlight(60); delay_us(10000); } }
            if (r == SUB_OK) r = sub_tx(pll, 4);
            if (r == SUB_OK) r = sub_tx(f, 13);
            if (r != SUB_OK) { snprintf_(R.tune_why, sizeof R.tune_why, "ICOM sub firmware '%s', operate-mode frames: %s", id[0] ? id : "(identity read earlier)", sub_err(r)); return 0; }
            R.tune_word = hz < 25000000u ? hz : hz % 1000000u + 25162000u;
            R.tune_ok = 2;
            return 1;
        }
    }
    a[0] = (uint8_t)(hz >> 24); a[1] = (uint8_t)(hz >> 16); a[2] = (uint8_t)(hz >> 8); a[3] = (uint8_t)hz;
    /* open firmware 2.00: FD 15 = the tuning word AND the first local oscillator (LMX2571; needed from 25 MHz up), as ICOM's
     * firmware does both in its operate mode. Older open firmware: FD 14, the tuning word alone. */
    c = sub_open_version(300) >= SUB_OPEN_V2 ? SD_TUNE : SD_FPGA_FREQ;
    k = sub_diag(c, a, 4, d, sizeof d, &st, 300);
    if (k < 0) { snprintf_(R.tune_why, sizeof R.tune_why, "FD %02x: %s", c, k == SUB_E_NOREQ ? "no answer from the sub-CPU" : sub_err(k)); return 0; }
    if (st || k < 4) { snprintf_(R.tune_why, sizeof R.tune_why, "FD %02x: status %02x, %d data bytes", c, st, k); return 0; }
    R.tune_word = (uint32_t)d[0] << 24 | (uint32_t)d[1] << 16 | (uint32_t)d[2] << 8 | d[3];
    R.tune_ok = 1;
    return 1;
}

int mif_start(uint32_t hz, int mode, int own_rails) { return mif_start_with(hz, mode, 2, -1, own_rails); }
const char *mif_error(void) { return R.err[0] ? R.err : "bad arguments"; }
void mif_s_text(unsigned scale, char *o, int cap);
/* as mif_start, with the filter and the AF setting of the operate block given (module RADIO: its low AF is in the first
 * words 50 / 52 the DSP gets, the stock 0x33 is never sent); fil 1..3, af < 0 = the stock default */
int mif_start_with(uint32_t hz, int mode, int fil, int af, int own_rails)
{
    static const uint8_t idq[6] = { 2, 3, 0, 1, 4, 5 };                 /* the order of the stock firmware */
    struct tctx c; uint32_t t[MIF_NWORDS]; int st = T_FAIL, r = MIF_OK, i;
    if (R.on && !alive()) lost();
    if (R.on || hz < MIF_F_MIN || hz > MIF_F_MAX || mode < 0 || mode >= MIF_NMODES || fil < 1 || fil > 3 || af > 255) return MIF_E_ARG;
    R.err[0] = 0; R.err_st = T_FAIL; c.msg[0] = 0;
    if (own_rails && !rails_get()) { snprintf_(R.err, sizeof R.err, "PWRS refused by the rail interlock (SCTXS not low?)"); return MIF_E_BOOT; }
    R.own_rails = own_rails;
    {   /* RF front end first (its own PWRS reference); ours to give back if it was idle */
        int was = rfp_active();
        rf_follow(hz);
        R.rf_auto = R.rf_res != RF_NONE && !was && rfp_active();
    }
    if (!mif_bringup(&c, &st, &R.boot_bytes)) {
        memcpy(R.err, c.msg, sizeof R.err); R.err[sizeof R.err - 1] = 0; R.err_st = st;
        if (R.rf_auto) { rfp_off(); R.rf_auto = 0; }
        if (own_rails) rails_put();
        return MIF_E_BOOT;
    }
    dl_init();
    defaults(&S, hz, mode, fil);
    if (af >= 0) S.af = (uint8_t)af;
    S.preamp = rfp_preamp() != 0;                                       /* the receive path's pre-amplifier (on already / off after a row change): its gain byte in word 27 */
    ifd_open(mif_allowed, refused_say);                                 /* the receive guard; meter, counters, word log, UNLK timer cleared */
    R.held = 0; R.caps = -1;
    R.on = 1; R.lent = 0; R.own_rails = own_rails; R.sq_open = 1; R.aud_closed = 0; R.sql = R.nsql = 0;
    for (i = 0; i < MIF_NWORDS && r == MIF_OK; i++) { r = put(DEFAULTS[i]); ifd.w[i] = DEFAULTS[i]; }
    if (r != MIF_OK) { snprintf_(R.err, sizeof R.err, "IF-DSP started, but default word %d of %d was not taken (HSK0 / RSPI3)", i, MIF_NWORDS); goto bad; }
    for (i = 0; i < 6; i++) {
        int k = ifd_ident((unsigned)idq[i] >> 1, idq[i] & 1u, &R.ident[idq[i]]);
        if (k != DL_OK) {
            snprintf_(R.err, sizeof R.err, "IF-DSP started (HSK1 high) but no answer to identity request %d of 6 (e000000%u)", i + 1, idq[i]);
            r = MIF_E_LINK; goto bad;
        }
        bg_poll();
    }
    R.caps = ifd_caps_query();                                              /* 08M: our program only (ICOM's is never asked) */
    /* replicated from stock (trace): scope words, then word 02 with the speaker route and the first two forms of word 01 */
    if ((r = put(0x12000000u)) != MIF_OK || (r = put(0x30000500u)) != MIF_OK || (r = put(0x3100CB33u)) != MIF_OK) goto badw;
    if ((r = put(0x020001A0u)) != MIF_OK) goto badw;
    ifd.w[2] = 0x020001A0u;
    if ((r = put(0x01000201u)) != MIF_OK || (r = put(0x01001201u)) != MIF_OK) goto badw;
    ifd.w[1] = 0x01001201u;
    tune(hz);
    build(&S, t, ifd.w);
    t[0] |= 0x200u;
    for (i = 0; i < MIF_NWORDS; i++) {
        if (i == 1 || t[i] == ifd.w[i]) continue;
        if ((r = put(t[i])) != MIF_OK) goto badw;
        ifd.w[i] = t[i];
    }
    ifd.w[0] &= ~0x200u;                                                  /* (the stock builder clears bit 9 again) */
    if ((r = put(0x30000502u)) != MIF_OK) goto badw;
    if ((r = gate(G_HOLD)) != MIF_OK || (r = release()) != MIF_OK) goto badw;
    return MIF_OK;
badw:
    snprintf_(R.err, sizeof R.err, "IF-DSP answered its identity, but a word of the operate block was not taken (%u sent)", ifd.sent);
bad:
    dl_off();
    mif_teardown();
    sub_back_to_mode2();
    if (R.rf_auto) { rfp_off(); R.rf_auto = 0; }
    if (own_rails) rails_put();
    R.on = 0;
    return r == MIF_E_REFUSED ? r : MIF_E_LINK;
}

int mif_mute(int on)
{
    int r = chk();
    if (r != MIF_OK) return r;
    if (on) {
        if ((r = gate(G_HOLD)) != MIF_OK) return r;
        S.muted = 1; R.held = 0;                                        /* (muted is its own state; the lock is looked at again when it ends) */
        return sync();
    }
    if (!S.muted) return MIF_OK;
    S.muted = 0;
    if ((r = sync()) != MIF_OK) return r;
    return release();
}
int mif_stop(void)
{
    int r = chk(), own = R.own_rails;
    if (r != MIF_OK) return r;
    R.dcdc_back = mb_dcdc_restore();                                    /* our FPGA: a DC-DC sync word of `fpga dcdc` back to the image default first */
    mif_mute(1);
    dl_off();
    mif_teardown();
    R.on = 0;
    sub_back_to_mode2();
    if (R.rf_auto) { R.rf_auto = 0; rfp_off(); }                        /* the RF path mif_start brought up from idle (a `band` path stays) */
    if (own) rails_put();
    return MIF_OK;
}

/* a change of the block; hold = the stock word 01 pulse around it (mode changes) */
static int apply(int hold)
{
    int r;
    if (!diff()) return MIF_OK;
    if (hold && (r = gate(G_HOLD)) != MIF_OK) return r;
    if ((r = sync()) != MIF_OK) return r;
    return hold ? release() : MIF_OK;
}
int mif_set_freq(uint32_t hz)
{
    int r = chk();
    if (r != MIF_OK) return r;
    if (hz < MIF_F_MIN || hz > MIF_F_MAX) return MIF_E_ARG;
    S.hz = hz;
    { int was = rfp_active(); rf_follow(hz); if (R.rf_res != RF_NONE && !was && rfp_active()) R.rf_auto = 1; }   /* brought up again here: ours */
                                                   /* RF front end (row change: frames + relays as `band`), word 27 with the words below */
    if (diff() || hz >= F_LOCK) {                                      /* stock retune: word 01 bit 0, the words, [tuning, lock], the gate word again */
        if ((r = gate(ifd.w[1] | 1u)) != MIF_OK || (r = sync()) != MIF_OK) return r;
    }
    tune(hz);
    ifd_lock_reset();
    R.held = !S.muted && !lock_wait();                                  /* not locked in time: the hold stays (mif_held), nothing pretends to receive */
    return gate(gate_word());
}
int mif_set_mode(int mode, int fil)
{
    int r = chk(), change;
    if (r != MIF_OK) return r;
    if (mode < 0 || mode >= MIF_NMODES || fil < 0 || fil > 3) return MIF_E_ARG;
    change = mode != S.mode;
    S.mode = (uint8_t)mode;
    if (fil) S.fil = (uint8_t)fil;
    if (change || fil) S.pb = 0;
    if (change) { S.shape = -1; S.agc_idx = -1; ifd.m.noise_valid = 0; }
    return apply(change);
}
int mif_set_filter(int fil)
{
    int r = chk();
    if (r != MIF_OK) return r;
    if (fil < 1 || fil > 3) return MIF_E_ARG;
    S.fil = (uint8_t)fil; S.pb = 0;
    return apply(0);
}
int mif_set_passband(int lo_hz, int hi_hz)
{
    int r = chk();
    if (r != MIF_OK) return r;
    if (!(MD[S.mode].flags & 1) || lo_hz < -8000 || hi_hz > 8000 || hi_hz < 0 || lo_hz >= hi_hz) return MIF_E_ARG;
    S.pb = 1; S.lo = (int16_t)lo_hz; S.hi = (int16_t)hi_hz;
    return apply(0);
}
int mif_set_narrow(int centre_hz, int width_hz)
{
    int r = chk();
    if (r != MIF_OK) return r;
    if (MD[S.mode].cls > 2 || width_hz < 50 || width_hz > 500 || centre_hz < 0 || centre_hz > 8000) return MIF_E_ARG;
    S.pb = 2; S.centre = (int16_t)centre_hz; S.width = (int16_t)width_hz;
    return apply(0);
}
int mif_set_shape(int soft) { int r = chk(); if (r != MIF_OK) return r; S.shape = soft ? 1 : 0; return apply(0); }
int mif_set_af(unsigned af) { int r = chk(); if (r != MIF_OK) return r; if (af > 255) return MIF_E_ARG; S.af = (uint8_t)af; return apply(0); }
int mif_set_rf(unsigned rf) { int r = chk(); if (r != MIF_OK) return r; if (rf > 255) return MIF_E_ARG; S.rf = (uint8_t)rf; return apply(0); }
int mif_set_agc(int sel, int idx)
{
    int r = chk();
    if (r != MIF_OK) return r;
    if (sel < MIF_AGC_OFF || sel > MIF_AGC_SLOW || idx > 12) return MIF_E_ARG;
    S.agc = (uint8_t)sel; S.agc_idx = (int8_t)(idx < 0 || sel == MIF_AGC_OFF ? -1 : idx);
    return apply(0);
}
int mif_set_nb(int on, int level)
{
    int r = chk();
    if (r != MIF_OK) return r;
    if (level > 255) return MIF_E_ARG;
    S.nb = on != 0; if (level >= 0) S.nb_level = (uint8_t)level;
    return apply(0);
}
int mif_set_nr(int on, int level)
{
    int r = chk();
    if (r != MIF_OK) return r;
    if (level > 15) return MIF_E_ARG;
    S.nr = on != 0; if (level >= 0) S.nr_level = (uint8_t)level;
    return apply(0);
}
int mif_set_anf(int on)
{
    int r = chk();
    if (r != MIF_OK) return r;
    if (on) S.notch = 1; else if (S.notch == 1) S.notch = 0;
    return apply(0);
}
int mif_set_notch(int on, int pos, int width)
{
    int r = chk();
    if (r != MIF_OK) return r;
    if (pos > 255 || width > 2) return MIF_E_ARG;
    if (on) S.notch = 2; else if (S.notch == 2) S.notch = 0;
    if (pos >= 0) S.notch_pos = (uint8_t)pos;
    if (width >= 0) S.notch_w = (uint8_t)width;
    return apply(0);
}
int mif_set_route(unsigned route) { int r = chk(); if (r != MIF_OK) return r; if (route < 1 || route > 3) return MIF_E_ARG; S.route = (uint8_t)route; return apply(0); }
int mif_set_preamp(int on) { int r = chk(); if (r != MIF_OK) return r; S.preamp = on != 0; return apply(0); }
int mif_beep(unsigned tone, unsigned ms)
{
    int r = chk();
    if (r != MIF_OK) return r;
    if (tone < 1 || tone > 255 || ms < 1 || ms > 2000) return MIF_E_ARG;
    if ((r = put(0x44000000u | tone << 16)) != MIF_OK) return r;
    pr_delay_ms(ms);
    return put(0x44000000u);
}
int mif_raw(uint32_t w) { int r = chk(); return r != MIF_OK ? r : put(w); }
int mif_set_tone_level(unsigned pct)        /* module m_cw: side-tone / beep level; 100 = the stock bytes */
{
    int r = chk();
    if (r != MIF_OK) return r;
    if (pct > 100) return MIF_E_ARG;
    S.tone_pct = (uint8_t)pct;
    return apply(0);
}
int mif_stone_key(int down)                 /* 08M, module m_cw: our IF-DSP's side tone on / off (word 00 bit 21 only) */
{
    int r = chk();
    if (r != MIF_OK) return r;
    if (!mif_stone_ok()) {                  /* (switched off while keyed: the tone is taken back - word 00 without bit 21 is a receive word) */
        if (S.stone) { S.stone = 0; apply(0); }
        return MIF_E_REFUSED;
    }
    S.stone = down ? 1 : 0;
    r = apply(0);
    if (r != MIF_OK) S.stone = 0;
    return r;
}

/* ---- for the module AUDIO (m_audio_dsp.c). While this receiver is on, that module opens no DSP session of its own: it reads
 * the audio settings from here and changes them through here, so the block above stays what the DSP has. Its volume is
 * mif_set_af(), its route mif_set_route(), its beep / voice words go through mif_raw(); its mute is the one thing with no
 * setting here: bit 11 of word 01 alone, held closed until it is released (the squelch decision keeps working underneath). */
int mif_audio_gate(int closed)
{
    int r = chk();
    if (r != MIF_OK) return r;
    R.aud_closed = closed != 0;
    return S.muted ? MIF_OK : gate(gate_word());
}
/* Receiver audio to the USB codec: bit 14 of word 01 and nothing else (receive direction only: no modulation source, no
 * transmit level word). Receiver off or lent: the setting is kept and goes out with the next word 01. 1 = sent now. */
int mif_usb_af(int on)
{
    usb_af = on != 0;
    if (chk() != MIF_OK) return 0;
    return gate(ifd.w[1]) == MIF_OK ? 1 : MIF_E_LINK;
}
int mif_usb_af_get(void) { return usb_af; }
int mif_audio_get(unsigned *af, unsigned *route, int *closed, uint32_t *prog_ident)
{
    int r = chk();
    if (r != MIF_OK) return r;
    if (af) *af = S.af;
    if (route) *route = S.route;
    if (closed) *closed = R.aud_closed;
    if (prog_ident) *prog_ident = R.ident[0];
    return MIF_OK;
}

/* ---- for the transmit module (m_tx.c; M_TX.md section 14). ICOM's firmware goes from receive to transmit and back in the running
 * DSP program: no boot, only command words. mif_lend() closes the AF gate and hands the session over: the transmit module then
 * sends ITS words (the transmit bits this file's guard refuses) with its own sender. mif_return() puts the receive state back the
 * way a stock mode change does it: word 01 with bit 0, every word of the block as it was before the loan (all 26, whatever the
 * borrower changed - each one passes the receive guard), the FPGA tuning word, then the gate words by the squelch / mute state
 * as it was. Nothing of the settings (struct rxset, squelch thresholds, module AUDIO's mute) changes over a loan. */
int mif_lend(uint32_t blk[MIF_NWORDS])
{
    int r = chk();
    if (r != MIF_OK) return r;
    { uint8_t u = usb_af; usb_af = 0; r = gate(G_BASE); usb_af = u; }  /* AF gate closed before anything else changes - the USB one too: */
    if (r != MIF_OK) return r;                                          /* no receiver audio to USB while the transmit module has the DSP */
    memcpy(blk, ifd.w, sizeof ifd.w);
    R.lent = 1;
    return MIF_OK;
}
int mif_return(void)
{
    int r = MIF_OK, own = R.own_rails;
    if (!R.on || !R.lent) return MIF_E_OFF;
    R.lent = 0;
    if (!alive()) { lost(); return MIF_E_LOST; }
    ifd_log_clear();
    ifd.w[1] = 0;                                                         /* (what the borrower left in word 01 is not known here) */
    r = gate(G_HOLD);
    for (int i = 0; i < MIF_NWORDS && r == MIF_OK; i++) if (i != 1) r = put(ifd.w[i]);
    if (r == MIF_OK) {
        tune(S.hz);
        r = S.muted ? MIF_OK : release();
    }
    if (r != MIF_OK) {                                                  /* the receive state is not known to be back: off, not half on */
        dl_off(); mif_teardown(); R.on = 0;
        sub_back_to_mode2();
        if (own) rails_put();
    }
    return r;
}
void mif_lend_abort(void) { R.lent = 0; }
int mif_held(void) { return R.on && R.held; }
void m_ifdsp_poll(void) { if (R.on && !R.lent && alive()) lock_watch(); }
/* for the time-signal module (m_lftime.c): the running receiver's whole setting taken and put back (frequency, mode, filter,
 * AGC, RF gain, NB / NR / notch, squelch thresholds), and whether the FPGA has its tuning word. The way back is a retune as
 * mif_set_freq() does it: hold, the words that differ, the tuning word, the lock wait at F_LOCK and above (not locked in
 * time: the receiver stays held, mif_held()), the gate word. Refused while the session is lent to the transmit module. */
int mif_save(uint8_t buf[MIF_SAVE])
{
    typedef char fits[sizeof S + 2 <= MIF_SAVE ? 1 : -1];
    if (chk() != MIF_OK) return 0;
    memcpy(buf, &S, sizeof S); buf[sizeof S] = R.sql; buf[sizeof S + 1] = R.nsql;
    (void)sizeof(fits);
    return 1;
}
int mif_restore(const uint8_t buf[MIF_SAVE])
{
    int r = chk();
    if (r != MIF_OK) return r;
    memcpy(&S, buf, sizeof S);
    if (diff() || S.hz >= F_LOCK) {                                     /* as a retune: word 01 bit 0, the words, [tuning, lock], the gate word again */
        if ((r = gate(ifd.w[1] | 1u)) != MIF_OK || (r = sync()) != MIF_OK) return r;
    }
    tune(S.hz);
    ifd_lock_reset();
    R.held = !S.muted && !lock_wait();
    if ((r = gate(gate_word())) != MIF_OK) return r;
    return mif_set_squelch(buf[sizeof S], buf[sizeof S + 1]);
}
uint32_t mif_tune_word(void) { return R.tune_word; }
int mif_tuned(const char **why) { if (why) *why = R.tune_why; return R.on && R.tune_ok; }
uint32_t mif_freq(void) { return R.on && alive() ? S.hz : 0u; }
int mif_describe(char *o, int cap)
{
    if (!R.on || !alive()) return 0;
    snprintf_(o, cap, "%u Hz %s FIL%u", S.hz, MD[S.mode].name, S.fil);
    return 1;
}

/* ---- S-meter and squelch. Stock: the DSP only measures (class-1 reply: 10-bit level, in FM / AM / DV every other word a noise
 * sample); the CPU scales the level with three calibration points per band and decides the squelch, which reaches the DSP as
 * word 01 bit 11. The decision rule below is this module's own (thresholds on the scale / on the noise sample). */
/* Stock default rows of the adjust block (+0x00: S0 / S9 / S9+60 dB raw, u16, for HF, 50M, VHF, UHF): 61 / 252 / 558,
 * 57 / 249 / 552, 117 / 213 / 519, 111 / 195 / 500. The band of a frequency = the band of its RX total-gain byte (rx_gain). */
static unsigned scale_of(unsigned raw, uint32_t hz)
{
    const uint8_t *c = mtx_cal_get() + 6u * (hz < 25000000u ? 0u : hz < 75000000u ? 1u : hz < 300000000u ? 2u : 3u);
    unsigned s0 = c[0] | (unsigned)c[1] << 8, s9 = c[2] | (unsigned)c[3] << 8, s60 = c[4] | (unsigned)c[5] << 8, v;
    if (raw <= s0 || s9 <= s0 || s60 <= s9) return 0;
    if (raw <= s9) return ((raw - s0) * 120 + (s9 - s0) / 2) / (s9 - s0);
    v = 120 + ((raw - s9) * 121 + (s60 - s9) / 2) / (s60 - s9);
    return v > 255 ? 255 : v;
}
static void s_text(unsigned scale, char *o, int cap)
{
    unsigned db = scale > 120 ? ((scale - 120) * 60 + 60) / 121 : 0;
    if (db) snprintf_(o, cap, "S9+%u", db);
    else snprintf_(o, cap, "S%u", scale >= 120 ? 9u : (scale * 9 + 60) / 120);
}
void mif_s_text(unsigned scale, char *o, int cap) { s_text(scale, o, cap); }
static int noise_mode(void) { return S.mode == MIF_AM || S.mode == MIF_FM || S.mode == MIF_WFM || S.mode == MIF_DV; }
int mif_service(struct mif_meter *m)
{
    int r = chk(), got, open = 1;
    if (r != MIF_OK) return r;
    lock_watch();
    got = ifd_status_poll();                                            /* two polls: one of them is the noise word in FM / AM */
    if (got) ifd.m.scale = (uint8_t)scale_of(ifd.m.raw, S.hz);
    if (got && !(ifd.w[1] & 1u)) {                                        /* (hold bit set - mute, unlocked: the DSP reports level 0 / noise 0, which
                                                                         * says nothing about the signal: the squelch decision stays as it was) */
        if (R.sql && ifd.m.scale < R.sql) open = 0;
        if (R.nsql && noise_mode() && ifd.m.noise_valid && ifd.m.noise >= R.nsql) open = 0;
        R.sq_open = open;
        if (!S.muted) r = gate(gate_word());
    } else if (!got) r = MIF_E_LINK;
    ifd.m.gate = (ifd.w[1] & G_OPEN) != 0;
    if (m) *m = ifd.m;
    return r;
}
int mif_scope(int rate, int span, int avg)
{
    int r = chk();
    if (r != MIF_OK) return r;
    if (rate < 0 || rate > 3 || span < 0 || span > 8 || avg < 0 || avg > 8) return MIF_E_ARG;
    r = put(0x6C000000u | (uint32_t)rate << 16 | (uint32_t)span << 8 | (uint32_t)avg);
    if (r == MIF_OK) ifd_scope_unfresh();
    return r;
}
int mif_scope_poll(void)                    /* read what waits (a frame, status words); 1 = a new frame since the last call of mif_scope_frame */
{
    if (chk() != MIF_OK) return 0;
    return ifd_scope_poll();
}
uint32_t mif_scope_count(void) { return ifd_scope_count(); }
int mif_scope_frame(uint8_t bins[MIF_SCOPE_BINS], unsigned *span, unsigned *flags, uint32_t *frames) { return ifd_scope_frame(bins, span, flags, frames); }
int mif_set_squelch(unsigned level, unsigned noise)
{
    int r = chk();
    if (r != MIF_OK) return r;
    if (level > 255 || noise > 255) return MIF_E_ARG;
    R.sql = (uint8_t)level; R.nsql = (uint8_t)noise;
    if (!level && !noise) { R.sq_open = 1; return S.muted ? MIF_OK : gate(gate_word()); }
    return mif_service(0);
}

/* ------------------------------------------------------------------ console: ifdsp <subcommand ...> */
static void usage(void)
{
    dprintf("usage: ifdsp on [hz] [mode] [fil] | off | status | words [hz] [mode] [fil]      (receiver: IF-DSP + FPGA, receive only)");
    dprintf("       ifdsp freq <hz> | mode <lsb|usb|cw|cwr|rtty|rttyr|am|fm|wfm|dv> [1-3] | fil <1-3>");
    dprintf("       ifdsp bw <lo hz> <hi hz> | nar <centre hz> <width 50..500> | shape <sharp|soft>");
    dprintf("       ifdsp af <0-255> | rf <0-255> | agc <off|fast|mid|slow|0-12> | sql <0-255> [noise 0-255]");
    dprintf("       ifdsp nb <on|off> [0-255] | nr <on|off> [0-15] | anf <on|off> | notch <on|off> [0-255] [wide|mid|nar]");
    dprintf("       ifdsp spk <1-3> | pre <0|1> | mute | unmute | beep [tone] [ms] | smeter | watch [s] | raw <word> | caps [status] | peek");
}
static int num(const char *s, int lo, int hi, int *v)
{
    uint32_t u; int neg = 0;
    if (!s) return 0;
    if (*s == '-') { neg = 1; s++; }
    if (parse_u32(s, &u) || u > 0x7FFFFFFFu) return 0;
    *v = neg ? -(int)u : (int)u;
    return *v >= lo && *v <= hi;
}
static int onoff(const char *s) { return !s ? -1 : streq(s, "on") || streq(s, "1") ? 1 : streq(s, "off") || streq(s, "0") ? 0 : -1; }
static int mode_of(const char *s)
{
    if (s) for (int i = 0; i < MIF_NMODES; i++) if (streq(s, MD[i].cmd)) return i;
    return -1;
}
static void show_words(const uint32_t *w)
{
    for (int i = 0; i < MIF_NWORDS; i += 9)
        dprintf("ifdsp:  %08x %08x %08x %08x %08x %08x %08x %08x %08x", w[i], w[i + 1], w[i + 2], w[i + 3], w[i + 4], w[i + 5], w[i + 6], w[i + 7], w[i + 8]);
}
static void show_sent(const char *what)
{
    char b[120]; int k = 0, n = ifd.nlog > 10 ? 10 : ifd.nlog;
    b[0] = 0;
    for (int i = 0; i < n; i++) k += snprintf_(b + k, (int)sizeof b - k, " %08x", ifd.log[i]);
    if (!ifd.nlog) dprintf("ifdsp: %s: no word changed", what);
    else dprintf("ifdsp: %s: sent%s%s", what, b, ifd.nlog > n ? " ..." : "");
}
static void show_rf(void)                           /* what rf_follow() did to the RF front end */
{
    char d[200];
    if (R.rf_res == RFP_T_ROW || R.rf_res == RFP_T_SAME) {
        rfp_decode(d, sizeof d);
        dprintf("ifdsp: RF front end: band row %d %s for %u Hz (as `band`): %s", rfp_row(), R.rf_res == RFP_T_ROW ? "selected" : "kept", S.hz, d);
    }
    else if (R.rf_res == RFP_T_LENT) dprintf("ifdsp: RF front end: lent to the transmit module, not changed");
    else if (R.rf_res == RFP_T_FAIL) dprintf("ifdsp: RF front end NOT set (%s): nothing reaches the receiver - `rfpath`, `band <MHz>`", rfp_error());
}
static void show_tune(void)
{
    if (R.tune_ok == 2) dprintf("ifdsp: tuned by ICOM's sub firmware in its operate mode (frequency frame, TX bit 0); FPGA word %08x computed, not read back", R.tune_word);
    else if (R.tune_ok) dprintf("ifdsp: FPGA tuning word %08x given to the FPGA by the sub-CPU (FD 14)", R.tune_word);
    else dprintf("ifdsp: FPGA tuning word NOT sent: %s", R.tune_why);
}
static void show_hold(void)                         /* never a silent "on" while word 01 keeps the hold bit */
{
    if (R.held) dprintf("ifdsp: HELD: PLL not locked (UNLK P0_4 low) at %u Hz: word 01 = %08x keeps bit 0 (receiver hold) - "
                        "S-meter 0, no audio until the synthesizer locks", S.hz, ifd.w[1]);
}
static void show_meter(int r)
{
    char s[12], n[8];
    if (r == MIF_E_LINK) { dprintf("ifdsp: no status reply from the IF-DSP to the poll 80000000 (%u polls, %u replies so far)", ifd.m.polls, ifd.m.replies); return; }
    s_text(ifd.m.scale, s, sizeof s);
    if (ifd.m.noise_valid) snprintf_(n, sizeof n, "%u", ifd.m.noise); else snprintf_(n, sizeof n, "-");
    dprintf("ifdsp: S-meter raw %u scale %u = %s%s, noise %s, AF gate %s%s (squelch %u / noise %u)%s", ifd.m.raw, ifd.m.scale, s, ifd.m.ovf ? " OVF" : "",
            n, (ifd.w[1] & G_OPEN) ? "open" : "closed", S.muted ? " (muted)" : R.aud_closed ? " (audio mute on)" : "", R.sql, R.nsql,
            R.held ? " - HELD: PLL not locked" : "");
}
static void show_state(void)
{
    char v[3][5];
    for (int i = 0; i < 3; i++) {
        uint32_t x = R.ident[2 * i]; char a = (char)(x >> 16), b = (char)(x >> 8), d = (char)x;
        v[i][0] = a >= 0x20 && a < 0x7F ? a : '?'; v[i][1] = '.'; v[i][2] = b >= 0x20 && b < 0x7F ? b : '?'; v[i][3] = d >= 0x20 && d < 0x7F ? d : '?'; v[i][4] = 0;
    }
    dprintf("ifdsp: IF-DSP runs: program %s, FPGA %s, data %s (0x%x boot bytes)", v[0], v[1], v[2], R.boot_bytes);
}
static void report(int r, const char *what)
{
    if (r == MIF_OK) show_sent(what);
    else if (r == MIF_E_OFF) dprintf("ifdsp: the receiver is off (ifdsp on)");
    else if (r == MIF_E_LOST) dprintf("ifdsp: the receiver was lost (FPGA / IF-DSP reset by another test or the rails dropped): now off, nothing sent");
    else if (r == MIF_E_REFUSED) dprintf("ifdsp: %s: refused by the receive guard", what);
    else if (r == MIF_E_BUSY) dprintf("ifdsp: %s: not now - the transmit module has the IF-DSP (tx off first)", what);
    else if (r == MIF_E_ARG) dprintf("ifdsp: %s: not possible in this mode / with these values (usage: ifdsp)", what);
    else dprintf("ifdsp: %s: the IF-DSP did not take a word (HSK0 stays high or RSPI3 does not shift)", what);
}

void ifdsp_cmd(char *arg)
{
    char *av[6] = { 0, 0, 0, 0, 0, 0 }; int ac = 0, r, a = 0, b = 0, m;
    static const char *const known[] = { "freq", "mode", "fil", "bw", "nar", "shape", "af", "rf", "agc", "sql", "nb", "nr", "anf", "notch",
                                         "spk", "pre", "mute", "unmute", "beep", "smeter", "watch", "raw", "off" };
    const char *c;
    unsigned i;
    while (*arg && ac < 6) {
        av[ac++] = arg;
        while (*arg && *arg != ' ') arg++;
        if (*arg) { *arg++ = 0; while (*arg == ' ') arg++; }
    }
    if (!ac) { usage(); return; }
    c = av[0];
    ifd_log_clear();
    if (streq(c, "on") || streq(c, "words")) {
        int hz = 7074000, fil = 2; m = MIF_USB;
        if (av[1] && !num(av[1], (int)MIF_F_MIN, (int)MIF_F_MAX, &hz)) { dprintf("usage: ifdsp %s [hz %u..%u] [mode] [fil 1-3]", c, MIF_F_MIN, MIF_F_MAX); return; }
        if (av[2] && (m = mode_of(av[2])) < 0) { dprintf("usage: ifdsp %s [hz] [lsb|usb|cw|cwr|rtty|rttyr|am|fm|wfm|dv] [fil 1-3]", c); return; }
        if (av[3] && !num(av[3], 1, 3, &fil)) { dprintf("usage: ifdsp %s [hz] [mode] [fil 1-3]", c); return; }
        if (streq(c, "words")) {
            uint32_t t[MIF_NWORDS];
            mif_words((uint32_t)hz, m, fil, t);
            dprintf("ifdsp: %u Hz %s FIL%d, nothing sent - operate block:", (uint32_t)hz, MD[m].name, fil);
            show_words(t);
            return;
        }
        if (mif_is_on()) { dprintf("ifdsp: the receiver is already on (ifdsp off first)"); return; }
        r = mif_start((uint32_t)hz, m, 1);
        if (r != MIF_OK) { dprintf("ifdsp: not started: %s", R.err[0] ? R.err : "bad arguments"); return; }
        if (fil != 2) mif_set_filter(fil);
        show_state();
        show_rf();
        show_tune();
        if (R.held) dprintf("ifdsp: %u Hz %s FIL%u, AF %u: %u words sent, receiver HELD (not locked)", S.hz, MD[S.mode].name, S.fil, S.af, ifd.sent);
        else dprintf("ifdsp: %u Hz %s FIL%u, AF %u: %u words sent, AF gate %s", S.hz, MD[S.mode].name, S.fil, S.af, ifd.sent, (ifd.w[1] & G_OPEN) ? "open" : "closed");
        show_hold();
        return;
    }
    if (streq(c, "status")) {
        if (chk() != MIF_OK) { dprintf("ifdsp: the receiver is off"); return; }
        show_state();
        r = mif_service(0);                             /* (first: the lock line is looked at here too) */
        dprintf("ifdsp: %s, %u Hz %s FIL%u, AF %u RF %u, AGC %s idx %u, NB %u/%u NR %u/%u notch %u, route %u, %u words sent, %u refused, %u sent again (frame under the word)",
                R.held ? "HELD (PLL not locked)" : "on", S.hz, MD[S.mode].name, S.fil, S.af, S.rf, S.agc == MIF_AGC_OFF ? "off" : S.agc == MIF_AGC_FAST ? "fast" : S.agc == MIF_AGC_MID ? "mid" : "slow",
                agc_index(&S), S.nb, S.nb_level, S.nr, S.nr_level, S.notch, S.route, ifd.sent, ifd.refused, (unsigned)mif_resent);
        show_tune();
        if (S.hz >= F_LOCK) dprintf("ifdsp: PLL lock detector UNLK (P0_4) = %d: %s", pll_locked(), pll_locked() ? "locked" : "NOT locked");
        else dprintf("ifdsp: PLL lock detector: not looked at below 25 MHz (stock rule)");
        show_hold();
        show_meter(r);
        dprintf("ifdsp: the block as the DSP has it (00 01 02 11 13 20/21 22 23 24 | 25 27 40 41 42 43 44 45 46 | 50 51 52 57 58 59 61 62 71):");
        show_words(ifd.w);
        return;
    }
    if (streq(c, "stone")) {                        /* 08M: our IF-DSP's CW side tone in receive - OFF by default, not stored */
        if (av[1] && (streq(av[1], "on") || streq(av[1], "off"))) {
            mif_stone_enable = streq(av[1], "on");
            if (!mif_stone_enable && R.on && S.stone) mif_stone_key(0);
        } else if (av[1]) { dprintf("usage: ifdsp stone [on|off]   CW side tone of OUR IF-DSP (23E / 23F / 23G / 23H / 24A / 24B, word 00 bit 21; never bit 23)"); return; }
        dprintf("ifdsp: side tone by our IF-DSP %s; program %s, 7E 00 caps %s%04x; %s", mif_stone_enable ? "ENABLED" : "off (default)",
                R.on ? (mb_dsp_src() ? "ours" : "ICOM's") : "not running", R.on && R.caps >= 0 ? "" : "none / ", R.on && R.caps >= 0 ? (unsigned)R.caps : 0u,
                mif_stone_ok() ? "READY: cw practice keys word 00 bit 21" : "not ready: cw practice uses the beep (word 44)");
        return;
    }
    if (streq(c, "peek")) {                         /* 08O: OUR program's state read back (raw polls + debug words E0000006..11) */
        if ((r = chk()) != MIF_OK) { report(r, c); return; }
        ifd_report(dprintf);
        return;
    }
    if (streq(c, "caps")) {                         /* 08O: 7E 00 (or 7E 04 with `status`) once more, every word the polls read printed */
        uint32_t raw[18]; int n = 0, k, st = av[1] && streq(av[1], "status");
        if (av[1] && !st) { dprintf("usage: ifdsp caps [status]   OUR IF-DSP: 7E 00 (capabilities, FE 4F vv cc) / 7E 04 (start-up status, FE 43 hh cc), raw reply words"); return; }
        if ((r = chk()) != MIF_OK) { report(r, c); return; }
        if (!mb_dsp_src()) { dprintf("ifdsp: caps: the IF-DSP program is ICOM's (IC553): 7E is not asked"); return; }
        k = ifd_ext_raw(st, raw, (int)(sizeof raw / sizeof raw[0]), &n);
        for (i = 0; i < (unsigned)n && i < sizeof raw / sizeof raw[0]; i++) dprintf("ifdsp: caps: poll read %u: %08x", i + 1, raw[i]);
        if (!st && k >= 0) R.caps = k;              /* (the receiver's capabilities as asked now) */
        dprintf("ifdsp: caps: 7E %s sent, %d word(s) read: %s %04x%s", st ? "04 00 00" : "00 00 00", n, k >= 0 ? (st ? "FE 43" : "FE 4F") : "NO reply",
                k >= 0 ? (unsigned)k : 0u, st || k < 0 ? "" : ((k & 0x80) ? " (bit 7 side tone)" : " (no side tone)"));
        if (!st && k >= 0 && (k & (int)MIF_CAP_CARRIER_LEVEL)) dprintf("ifdsp: caps: bit 15 = 7E 05 TX attenuation");
        return;
    }
    for (i = 0; i < sizeof known / sizeof known[0] && !streq(c, known[i]); i++) { }
    if (i == sizeof known / sizeof known[0]) { usage(); return; }
    if ((r = chk()) != MIF_OK) { report(r, c); return; }

    if (streq(c, "off")) {
        int rf = R.rf_auto;
        mif_stop(); show_sent("off (muted, link off, DSP + FPGA in reset, rails given back)");
        if (rf) dprintf("ifdsp: RF front end back to idle (`ifdsp on` had brought it up; a `band` path stays)");
        if (R.dcdc_back) dprintf("ifdsp: our FPGA's DC-DC sync word %08x (this image's default) sent before the stop (`fpga dcdc` had set another)", mb_dcdc_default());
    }
    else if (streq(c, "freq")) {
        if (!num(av[1], (int)MIF_F_MIN, (int)MIF_F_MAX, &a)) { dprintf("usage: ifdsp freq <hz %u..%u>", MIF_F_MIN, MIF_F_MAX); return; }
        R.rf_res = RF_NONE;
        r = mif_set_freq((uint32_t)a); report(r, "freq");
        show_rf();
        if (r == MIF_OK) { show_tune(); show_hold(); }
    }
    else if (streq(c, "mode")) {
        if ((m = mode_of(av[1])) < 0 || (av[2] && !num(av[2], 1, 3, &a))) { dprintf("usage: ifdsp mode <lsb|usb|cw|cwr|rtty|rttyr|am|fm|wfm|dv> [fil 1-3]"); return; }
        r = mif_set_mode(m, a); report(r, MD[m].name); show_hold();
    }
    else if (streq(c, "fil")) {
        if (!num(av[1], 1, 3, &a)) { dprintf("usage: ifdsp fil <1-3>"); return; }
        report(mif_set_filter(a), "filter");
    }
    else if (streq(c, "bw")) {
        if (!num(av[1], -8000, 7975, &a) || !num(av[2], 0, 8000, &b) || a >= b) { dprintf("usage: ifdsp bw <lo hz -8000..> <hi hz ..8000>, lo < hi (audio edges from the carrier point)"); return; }
        report(mif_set_passband(a, b), "pass-band");
    }
    else if (streq(c, "nar")) {
        if (!num(av[1], 0, 8000, &a) || !num(av[2], 50, 500, &b)) { dprintf("usage: ifdsp nar <centre hz> <width 50..500 hz>"); return; }
        report(mif_set_narrow(a, b), "narrow filter");
    }
    else if (streq(c, "shape")) {
        if (!av[1] || (!streq(av[1], "sharp") && !streq(av[1], "soft"))) { dprintf("usage: ifdsp shape <sharp|soft>"); return; }
        report(mif_set_shape(streq(av[1], "soft")), "shape");
    }
    else if (streq(c, "af")) {
        if (!num(av[1], 0, 255, &a)) { dprintf("usage: ifdsp af <0-255>"); return; }
        report(mif_set_af((unsigned)a), "AF gain");
    }
    else if (streq(c, "rf")) {
        if (!num(av[1], 0, 255, &a)) { dprintf("usage: ifdsp rf <0-255>"); return; }
        report(mif_set_rf((unsigned)a), "RF gain");
    }
    else if (streq(c, "agc")) {
        int sel = !av[1] ? -1 : streq(av[1], "off") ? MIF_AGC_OFF : streq(av[1], "fast") ? MIF_AGC_FAST : streq(av[1], "mid") ? MIF_AGC_MID
                : streq(av[1], "slow") ? MIF_AGC_SLOW : -1;
        a = -1;
        if (sel < 0 && num(av[1], 0, 12, &a)) sel = S.agc == MIF_AGC_OFF ? MIF_AGC_MID : S.agc;
        if (sel < 0) { dprintf("usage: ifdsp agc <off|fast|mid|slow|0-12>   (0-12: time-constant index 0.1 .. 6.0 s)"); return; }
        report(mif_set_agc(sel, a), "AGC");
    }
    else if (streq(c, "sql")) {
        if (!num(av[1], 0, 255, &a) || (av[2] && !num(av[2], 0, 255, &b))) { dprintf("usage: ifdsp sql <S-meter scale 0-255, 0 = open> [noise 0-255, 0 = off]"); return; }
        r = mif_set_squelch((unsigned)a, (unsigned)b); report(r == MIF_E_LINK ? MIF_OK : r, "squelch");
        if (r == MIF_E_LINK) show_meter(r);
    }
    else if (streq(c, "nb") || streq(c, "nr")) {
        int nb = streq(c, "nb"), on = onoff(av[1]);
        a = -1;
        if (on < 0 || (av[2] && !num(av[2], 0, nb ? 255 : 15, &a))) { dprintf("usage: ifdsp %s <on|off> [level 0-%u]", c, nb ? 255u : 15u); return; }
        report(nb ? mif_set_nb(on, a) : mif_set_nr(on, a), nb ? "noise blanker" : "noise reduction");
    }
    else if (streq(c, "anf")) {
        if ((a = onoff(av[1])) < 0) { dprintf("usage: ifdsp anf <on|off>"); return; }
        report(mif_set_anf(a), "auto notch");
    }
    else if (streq(c, "notch")) {
        int on = onoff(av[1]), w = !av[3] ? -1 : streq(av[3], "wide") ? 0 : streq(av[3], "mid") ? 1 : streq(av[3], "nar") ? 2 : -2;
        a = -1;
        if (on < 0 || (av[2] && !num(av[2], 0, 255, &a)) || w == -2) { dprintf("usage: ifdsp notch <on|off> [position 0-255] [wide|mid|nar]"); return; }
        report(mif_set_notch(on, a, w), "manual notch");
    }
    else if (streq(c, "spk")) {
        if (!num(av[1], 1, 3, &a)) { dprintf("usage: ifdsp spk <1-3>   (word 02 bits 9:8: 1 = internal speaker, 2 / 3 = with a plug in the SP jack)"); return; }
        report(mif_set_route((unsigned)a), "speaker route");
    }
    else if (streq(c, "pre")) {
        if ((a = onoff(av[1])) < 0) { dprintf("usage: ifdsp pre <0|1>   (RX total gain byte of word 27 for P.AMP off / on)"); return; }
        report(mif_set_preamp(a), "RX total gain");
    }
    else if (streq(c, "mute")) report(mif_mute(1), "mute");
    else if (streq(c, "unmute")) { report(mif_mute(0), "unmute"); show_hold(); }
    else if (streq(c, "beep")) {
        a = 0x32; b = 150;
        if ((av[1] && !num(av[1], 1, 255, &a)) || (av[2] && !num(av[2], 1, 2000, &b))) { dprintf("usage: ifdsp beep [tone 1-255] [ms 1-2000]"); return; }
        report(mif_beep((unsigned)a, (unsigned)b), "beep");
    }
    else if (streq(c, "smeter")) { r = mif_service(0); show_meter(r); if (ifd.nlog) show_sent("squelch"); }
    else if (streq(c, "watch")) {
        uint32_t t0 = pr_ms(), tl = t0, p0 = ifd.m.polls, g0 = ifd.w[1];
        a = 5;
        if (av[1] && !num(av[1], 1, 600, &a)) { dprintf("usage: ifdsp watch [seconds 1-600]"); return; }
        r = MIF_OK;
        while (pr_ms() - t0 < (uint32_t)a * 1000u && !abort_req()) {
            r = mif_service(0);
            if (r == MIF_E_OFF || r == MIF_E_LOST) break;
            if (ifd.w[1] != g0 || pr_ms() - tl >= 1000u) { show_meter(r); g0 = ifd.w[1]; tl = pr_ms(); }
            pr_delay_ms(50);
        }
        abort_clear();
        if (r == MIF_E_OFF || r == MIF_E_LOST) { report(r, c); return; }
        show_meter(r);
        dprintf("ifdsp: watch %d s: %u polls", a, ifd.m.polls - p0);
        if (ifd.nlog) show_sent("squelch");
    }
    else if (streq(c, "raw")) {
        uint32_t w;
        if (!av[1] || parse_hex32(av[1], &w)) { dprintf("usage: ifdsp raw <word, hex, e.g. 44320000>   (one word through the receive guard; not kept in the block)"); return; }
        report(mif_raw(w), "raw word");
    }
}

/* ------------------------------------------------------------------ tests, group m_ifdsp */
static void takeover(void)                          /* a receiver left on from the console: the test starts from reset */
{
    if (!R.on) return;
    if (alive()) mif_stop(); else lost();
}
static int start_fail(struct tctx *c) { return R.err_st == T_SKIP ? t_skip(c, "%s", R.err) : t_fail(c, "%s", R.err); }
static void ver(char *o, uint32_t x)
{
    char a = (char)(x >> 16), b = (char)(x >> 8), d = (char)x;
    o[0] = a >= 0x20 && a < 0x7F ? a : '?'; o[1] = '.'; o[2] = b >= 0x20 && b < 0x7F ? b : '?'; o[3] = d >= 0x20 && d < 0x7F ? d : '?'; o[4] = 0;
}

/* start as the stock firmware does (default block, identity, operate block for 14.100 MHz USB, AF gate), the status poll gives the
 * S-meter, the squelch decision moves word 01 bit 11, stop leaves everything in reset */
int t_mifrx(struct tctx *c)
{
    struct mif_meter m; char p[5], f[5], d[5], s[12]; uint32_t g_closed, g_open, tw; int n = 0, tuned, r;
    takeover();
    if (mif_start(14100000u, MIF_USB, 0) != MIF_OK) return start_fail(c);
    ver(p, R.ident[0]); ver(f, R.ident[2]); ver(d, R.ident[4]);
    tuned = R.tune_ok; tw = R.tune_word;
    memset(&m, 0, sizeof m);
    for (int i = 0; i < 4 && !test_expired(); i++) { if (mif_service(&m) == MIF_OK) n++; wait_ms(20); }
    if (!n) { r = (int)ifd.sent; mif_stop(); return t_fail(c, "%d words accepted, but no status reply to the poll 80000000 (S-meter)", r); }
    mif_set_squelch(255, 0); g_closed = ifd.w[1];     /* threshold above any signal: gate closes */
    mif_set_squelch(0, 0);   g_open = ifd.w[1];
    r = (int)ifd.refused;
    mif_stop();
    if ((g_closed & G_OPEN) || !(g_open & G_OPEN)) return t_fail(c, "squelch: word 01 was %08x closed / %08x open (bit 11)", g_closed, g_open);
    if (r) return t_fail(c, "%d words refused by the receive guard", r);
    s_text(m.scale, s, sizeof s);
    if (!tuned) return t_warn(c, "prog %s FPGA %s data %s; S raw %u = %s; FPGA tuning word not sent (sub-CPU firmware)", p, f, d, m.raw, s);
    return t_pass(c, "prog %s FPGA %s data %s, 14.1 MHz USB: S raw %u = %s, AF gate ok, FPGA word %08x", p, f, d, m.raw, s, tw);
}

/* every mode and filter, every control and a band walk: all words accepted, the DSP still answers its identity and the status poll */
int t_mifctl(struct tctx *c)
{
    static const uint32_t fq[5] = { 14100000u, 50100000u, 145500000u, 433500000u, 7100000u };
    struct mif_meter m; uint32_t id = 0, sent; const char *bad = 0; int r = MIF_OK, nm = 0, nc = 0, k;
    takeover();
    if (mif_start(7100000u, MIF_USB, 0) != MIF_OK) return start_fail(c);
#define STEP(x, what) do { if (!bad && !test_expired()) { if ((r = (x)) != MIF_OK) bad = what; else nc++; } } while (0)
    for (int mo = MIF_LSB; mo <= MIF_FM && !bad; mo++)
        for (int fi = 1; fi <= 3 && !bad && !test_expired(); fi++) { if ((r = mif_set_mode(mo, fi)) != MIF_OK) bad = MD[mo].name; else nm++; bg_poll(); }
    STEP(mif_set_mode(MIF_USB, 2), "USB");
    STEP(mif_set_af(0), "AF"); STEP(mif_set_af(255), "AF"); STEP(mif_set_af(0x33), "AF");
    STEP(mif_set_rf(128), "RF"); STEP(mif_set_rf(255), "RF");
    STEP(mif_set_agc(MIF_AGC_FAST, -1), "AGC"); STEP(mif_set_agc(MIF_AGC_SLOW, -1), "AGC"); STEP(mif_set_agc(MIF_AGC_OFF, -1), "AGC"); STEP(mif_set_agc(MIF_AGC_MID, -1), "AGC");
    STEP(mif_set_nb(1, 200), "NB"); STEP(mif_set_nb(0, 128), "NB");
    STEP(mif_set_nr(1, 8), "NR"); STEP(mif_set_nr(0, -1), "NR");
    STEP(mif_set_anf(1), "ANF"); STEP(mif_set_notch(1, 100, 0), "notch"); STEP(mif_set_notch(0, -1, -1), "notch");
    STEP(mif_set_passband(150, 2850), "pass-band"); STEP(mif_set_narrow(1500, 300), "narrow"); STEP(mif_set_shape(0), "shape"); STEP(mif_set_filter(2), "filter");
    STEP(mif_set_route(2), "route"); STEP(mif_set_route(1), "route"); STEP(mif_set_preamp(1), "gain"); STEP(mif_set_preamp(0), "gain");
    for (int i = 0; i < 5; i++) STEP(mif_set_freq(fq[i]), "frequency");
    STEP(mif_mute(1), "mute"); STEP(mif_mute(0), "unmute");
#undef STEP
    k = 0;
    if (!bad) { for (int i = 0; i < 3; i++) if (mif_service(&m) == MIF_OK) k++; }
    if (!bad && ifd_ident(0, 0, &id) != DL_OK) bad = "identity after the walk";
    sent = ifd.sent; r = (int)ifd.refused;
    if (mif_is_on()) mif_stop(); else takeover();
    if (bad) return t_fail(c, "%s: word not taken (%u sent, %d refused, %d settings + %d steps done)", bad, sent, r, nm, nc);
    if (test_expired()) return t_fail(c, "time over after %d settings + %d steps", nm, nc);
    if (id != R.ident[0]) return t_fail(c, "identity word %08x after the walk, %08x before", id, R.ident[0]);
    if (r) return t_fail(c, "%d words refused by the receive guard", r);
    return t_pass(c, "%d mode/filter settings + %d control steps: %u words taken, identity same, status %d/3", nm, nc, sent, k);
}
