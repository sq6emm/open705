/* open705 diagnostic firmware - transmit module: `tx on | off | power | freq | timeout | status | calc | cal | page`
 * and the LCD page TX. The stock RX -> TX -> RX sequence, its values and where each comes from are written
 * down in main/diag/M_TX.md; the section numbers in the comments below refer to it. Everything marked
 * "replicated from stock" is done because the stock firmware does it, without its purpose being known.
 *
 * Transmit stays behind the arm word of the console (`tx-arm ...`, main.c): every function that drives a
 * transmit pin, sends a transmit frame to the sub-CPU or a transmit word to the IF-DSP is reached only
 * through start(), which refuses unless tx_armed is set. `tx calc`, `tx status`, `tx cal` and the settings
 * drive nothing.
 *
 * From receive (M_TX.md 14): when the IF-DSP module's receiver is on and / or the receive RF path is up, start() takes
 * them over as they are - no DSP / FPGA boot, RESL stays high, no all-relay reset - and stop() gives them back in the
 * state they had (mif_lend / mif_return, rfp_lend / rfp_resume). From idle everything is as before.
 *
 * One way out: stop(). It is called by `tx off`, by the time-out, by every protection, by any other console
 * command, by RE-RUN ALL, by a page change and when the console goes away (m_tx_poll / m_tx_before_cmd).
 * A CPU fault goes through safe_state() (fw.c) -> tx_all_off() (pins) + m_tx_abort() (state) + rails off. */
#include "diag.h"
#include "subcpu.h"
#include "rails.h"
#include "rf_bus.h"
#include "sub_diag.h"
#include "i2c.h"
#include "lcd.h"
#include "m_tx.h"
#include "m_audio.h"
#include "m_ifdsp.h"
#include "m_boot.h"
#include "m_txmod.h"

#define TX_PHRASE "I-AM-ON-A-DUMMY-LOAD-OR-EMULATOR"
#define B_SCTXS 0x0200u                 /* P4_9 */
#define B_RXS   0x2000u                 /* P3_13 */
#define B_VRXS  0x4000u                 /* P3_14 */
#define B_URXS  0x8000u                 /* P3_15 */
#define B_RX    0xE000u
#define B_RESL  0x0040u                 /* P10_6 */
#define B_RFSTB 0x0004u                 /* P6_2 */
#define B_DMSTB 0x0008u                 /* P6_3: IC111 (POCV DRIV ICCV MICBS) */
#define B_PASTB 0x0020u                 /* P6_5 */
#define B_DPSTB 0x0040u                 /* P6_6: IC131 (FIDV DIDV VUT1V VUT2V TRAPV) */
#define B_DSTB  (B_DMSTB | B_DPSTB)
#define BL_LEVEL 60
#define F_MIN 30000u
#define F_MAX 470000000u
enum { DM = 0, DP = 1 };
enum { CH_POCV = 1, CH_DRIV = 2, CH_ICCV = 3, CH_MICBS = 4 };                   /* IC111 */
enum { CH_FIDV = 1, CH_DIDV = 2, CH_VUT1V = 3, CH_VUT2V = 4, CH_TRAPV = 5 };    /* IC131 */
enum { WHY_NONE, WHY_CMD, WHY_TIMEOUT, WHY_OTHERCMD, WHY_RERUN, WHY_PAGE, WHY_CONSOLE, WHY_PROT, WHY_START, WHY_FAULT, WHY_SRC };

/* PA byte 1 / 2 coil bits (transmission order, section 3) */
#define PA0_HFVU_R 0x02u
#define PA0_HFVU_S 0x04u
#define PA1_HTX_R  0x01u
#define PA1_HTX_S  0x02u

/* ---- protections ---- */
#define THML_LO   7u                    /* stock: thermistor value outside 7..982 = sensor fault, no transmit */
#define THML_HI   982u
static const uint16_t thml_level[5] = { 0, 371, 531, 598, 1023 };     /* stock temperature levels: >= 2 power reduced, >= 3 no transmit */
#define RHO_CUT   511u                  /* ADDED (not stock): reflection coefficient x 1023 >= 511 = SWR 3.0 ... */
#define REFL_CUT  900u                  /* ... or REFL raw >= 900 (the QEMU model's own fold-back point) */
#define IDL_CUT   2340u                 /* ADDED (not stock): PA current >= 3.0 A (780 counts / A of the 12-bit value) */
#define CUT_N     3                     /* consecutive samples (2 ms apart) before an added cut-off acts */
#define ANA_MS    100u                  /* sub-CPU analog report period while transmitting */
#define ANA_MISS  3                     /* reports missed in a row = sub-CPU silent: off (ADDED) */

int mtx_state;                          /* 0 off, 1 set up for the band (receive side), 2 transmitting */
int mtx_why;                            /* why the last transmission ended (WHY_*) */
int mtx_page_no;                        /* = m_tx_page(), for the emulation tests */
int mtx_bar_po, mtx_bar_swr;            /* bar widths on the LCD page, pixels */
char mtx_text[13][LCD_COLS + 1];        /* the LCD page's rows */

static struct {
    uint32_t hz, timeout_s, t_on, t_fast, t_ana, t_draw, t_unlk;
    uint8_t pct, band, active, cleanup, rail, bus, dsp, sub0, fresh, cal_eeprom, cal_read, open, hold;
    uint8_t own, mindrive;              /* 08M: keyed on our own chain (word 00 refreshed); minimum drive (lowest power step [+ 7E 05]) */
    uint8_t rxown;                      /* 08Q: start() started the receiver itself (own pair from idle): stop() switches it off */
    uint8_t dtone;                      /* 08U: `tx tone on`: the IF-DSP's internal 1 kHz test tone (7E 02 03 00) is the TX source */
    int caps;                           /* 08Q: the 7E 00 answer read by start() right before the take-over (vv cc), -1 none */
    uint32_t t_w00;                     /* 08M: last refresh of word 00 */
    uint8_t rfl, dspl;                  /* the RF/PA bus is the receive path's (rf_path.c), the IF-DSP session the receiver's (m_ifdsp.c): lent, to give back */
    uint8_t rf[5], pa[3], dac[2][9];
    uint8_t n_refl, n_idl, n_miss, level, unlk_low;
    int page0;
    unsigned forl, refl, idl, alc, vdl, thml, vd_f;
    char why[72], sub_msg[64];
} X = { .hz = 14100000u, .timeout_s = 10, .pct = 10 };
#define PCT_EFF (X.mindrive ? 0u : (unsigned)X.pct)    /* 08M: `tx mindrive on` = the lowest RF power step (DRIV / POCV at power 0) */
/* 08Q: while transmitting on the own chain, the caps start() read from the DSP itself (the receiver is lent, its query refused);
 * otherwise the receiver's (RADIO / ifdsp on), -1 when it is off */
static int carrier_level_ok(void) { int c = (X.active && X.own) ? X.caps : mif_dsp_caps(); return MIF_CAP_CARRIER_LEVEL && c >= 0 && (c & MIF_CAP_CARRIER_LEVEL); }
#ifdef ICOM_CODE                        /* emulation builds only (-DICOM_CODE): the stock sequence on ICOM's images, `tx chain icom` */
static uint8_t chain_icom;              /* 08M: 1 = `tx chain icom`; 0 = own chain only */
#else
#define chain_icom 0                    /* the radio-shipped image: own chain only, `tx chain icom` does not exist (owner: no ICOM code) */
#endif
static uint8_t cal[MTX_CAL_SIZE];
static uint8_t rep[SUB_REPLY];
static const uint8_t *C = mtx_cal_default;

/* ================================================================== stock tables and formulas (sections 4-6) */
static unsigned c16(const uint8_t *c, int o) { return (unsigned)c[o] | (unsigned)c[o + 1] << 8; }

/* stock FUN_20126ec0: piecewise-linear interpolation over n points; lo / hi = hold the end value outside */
static unsigned itp(unsigned x, const uint16_t *xs, const uint16_t *ys, int n, int lo, int hi)
{
    int i = 0, x0, dx, y0, dy, v;
    unsigned d;
    while (i < n && x >= xs[i]) i++;
    if (i == n) { if (hi) return ys[n - 1]; i = n - 1; }
    else if (i == 0) { if (lo) return ys[0]; i = 1; }
    x0 = xs[i - 1]; dx = (xs[i] - xs[i - 1]) & 0xFFFF; y0 = ys[i - 1]; dy = ys[i] - ys[i - 1];
    if (dx == 0) return (unsigned)y0;
    while ((int)x < x0) { x0 -= dx; y0 -= dy; }
    d = (x - (unsigned)x0) & 0xFFFFu;
    v = dy < 0 ? y0 - (int)(((unsigned)(-dy) & 0xFFFFu) * d / (unsigned)dx) : y0 + (int)(((unsigned)dy & 0xFFFFu) * d / (unsigned)dx);
    return v < 0 ? 0u : v > 0xFFFF ? 0xFFFFu : (unsigned)v;
}
static unsigned itp8(unsigned x, const uint16_t *xs, const uint8_t *c, int first, int step, int n)   /* y = n calibration bytes */
{
    uint16_t ys[5];
    for (int k = 0; k < n; k++) ys[k] = c[first + step * k];
    return itp(x, xs, ys, n, 0, 0) & 0xFFu;
}

static const uint16_t ax_power[7] = { 0, 3, 13, 26, 64, 128, 255 };               /* 0x202e091c: RF power setting 0..255 */
static const uint16_t ax_g1[3] = { 764, 793, 823 }, ax_g3[3] = { 2197, 2227, 2258 }, ax_g4[4] = { 6561, 6637, 6713, 6866 };   /* Hz >> 16 */
static const uint16_t ax_vut_v[5] = { 1147, 1376, 1651, 2230, 3048 }, ax_vut_u[3] = { 6106, 6637, 7168 }, ax_trap[3] = { 0, 31250, 62500 };
static const uint32_t sub_hi[11] = { 1599999, 1999999, 3999999, 5799999, 7999999, 11999999, 14999999, 18999999, 21999999, 24999999, 29999999 };
static const uint8_t sub_i[11] = { 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9 };             /* 0x202e097c: HF sub-band -> index of the two per-sub-band tables */

static int band_of(uint32_t hz)
{
    int i = 0;
    for (int k = 0; k < MTX_NBAND; k++) if (hz >= mtx_band[k].lo) i = k;
    return i;
}
#define BT(i, off) (mtx_band[i].b[(off) - 4])      /* byte at the stock table offset */

/* stock FUN_2011b1a4 with the pre-amplifiers and the attenuator off: RF chain frame and PA byte 0 */
static uint8_t frames(int i, int tx, uint8_t rf[5])
{
    rf[0] = BT(i, 4) ? 0x10u : 0u;                                              /* HATONS on every V/UHF band */
    rf[1] = BT(i, 0x11) | 0x01u;                                                /* band-pass select + HPREOFS */
    rf[3] = (uint8_t)((BT(i, 0xE) & 0x3Fu) | (BT(i, 0xC) & 1u) << 7 | (BT(i, 0xD) & 1u) << 6);
    if (tx) { rf[2] = (uint8_t)((BT(i, 0x10) & 0x3Fu) | (BT(i, 0xF) & 0xC0u)); rf[4] = (uint8_t)(BT(i, 0xA) | (BT(i, 0xB) & 0x39u)); }
    else { rf[2] = BT(i, 0x10); rf[4] = BT(i, 0xB); }
    return tx ? (uint8_t)(BT(i, 0x12) | (BT(i, 0x13) & 0x1Fu)) : BT(i, 0x13);
}

struct vals { uint8_t pocv, driv, iccv, fidv, didv, vut1, vut2, trapv, p; };
static unsigned vd_thr(unsigned b) { return ((b - 4u) * 0x6ADu / 100u) * 0x3FFu / 0xCE4u; }   /* stock: calibration byte -> VDL counts */

/* the D/A values of one frequency / power / supply reading. cap = 0, or a drive byte the power is held under
 * (temperature level 2). tx: 1 = values while transmitting, 0 = in receive (VUT1V / VUT2V differ) */
static void values(uint32_t hz, unsigned pct, unsigned vd, unsigned cap, int tx, struct vals *o)
{
    int i = band_of(hz), g = BT(i, 5), k;
    const uint8_t *c = C, *d = c + 0x5E + 8 * g;
    unsigned f16 = hz >> 16, p, lim, corr, cs[3], d6 = d[6] ? d[6] : 1u;
    uint16_t ys[7], xs[2], y2[2];
    for (k = 0; k < 7; k++) ys[k] = d[k];
    p = itp(pct * 255u / 100u, ax_power, ys, 7, 1, 1);                          /* FUN_200626f4: power setting -> drive byte */
    if (cap && p > cap) p = cap;
    {                                                                           /* FUN_200625a8: limit by the PA supply */
        unsigned t133 = vd_thr(c[0x133]), t134 = vd_thr(c[0x134]), t18d = vd_thr(c[0x18D]), t18e = vd_thr(c[0x18E]);
        if (vd > t18e) {
            if (vd > t134) {
                xs[0] = (uint16_t)t134; xs[1] = (uint16_t)t133; y2[0] = (uint16_t)(p * (((unsigned)d[5] + d[6]) >> 1) / d6); y2[1] = (uint16_t)p;
                lim = itp(vd, xs, y2, 2, 0, 1) & 0xFFu;
                if (lim < d[5]) lim = d[5];
            } else {
                xs[0] = (uint16_t)t18e; xs[1] = (uint16_t)t18d; y2[0] = d[4]; y2[1] = d[5];
                lim = itp(vd, xs, y2, 2, 0, 1) & 0xFFu;
            }
        } else lim = 0;
        if (p > lim) p = lim;
    }
    if (g == 0) {
        for (k = 0; k < 10 && hz > sub_hi[k]; k++) { }
        corr = c[0x13E + sub_i[k]];
        for (int j = 0; j < 3; j++) cs[j] = c[0xCD + 3 * sub_i[k] + j];
    } else if (g == 2) {
        corr = d[6];
        for (int j = 0; j < 3; j++) cs[j] = c[0xF4 + j];
    } else {
        const uint16_t *ax = g == 1 ? ax_g1 : g == 3 ? ax_g3 : ax_g4;
        int n = g == 4 ? 4 : 3, cb = g == 1 ? 0x148 : g == 3 ? 0x14B : 0x14E, sb = g == 1 ? 0xEB : g == 3 ? 0xF7 : 0x100;
        corr = itp8(f16, ax, c, cb, 1, n);
        for (int j = 0; j < 3; j++) cs[j] = itp8(f16, ax, c, sb + j, 3, n);
    }
    o->p = (uint8_t)p;
    o->pocv = (uint8_t)(p * corr / d6);
    if (p < d[6]) {                                                             /* FUN_20062a18: drive level, two segments */
        if (p < d[5]) { unsigned q = (d[5] - d[0]) & 0xFFu; o->driv = (uint8_t)(((cs[1] - cs[0]) & 0xFFu) * ((p - d[0]) & 0xFFu) / (q ? q : 1u) + cs[0]); }
        else { unsigned q = (d[6] - d[5]) & 0xFFu; o->driv = (uint8_t)(((cs[2] - cs[1]) & 0xFFu) * ((p - d[5]) & 0xFFu) / (q ? q : 1u) + cs[1]); }
    } else o->driv = (uint8_t)cs[2];
    o->iccv = c[0x12E + g]; o->fidv = c[0x124 + g]; o->didv = c[0x129 + g];     /* FUN_200d3c7c */
    o->vut1 = o->vut2 = 255;
    if (!tx && BT(i, 4) == 1) {
        o->vut1 = (uint8_t)itp8(f16, ax_vut_v, c, 0x17A, 2, 5);
        if (hz >= 0x066FF300u) o->vut2 = (uint8_t)itp8(f16, ax_vut_v + 2, c, 0x17F, 2, 3);
    }
    if (!tx && BT(i, 4) == 2) { o->vut1 = (uint8_t)itp8(f16, ax_vut_u, c, 0x184, 2, 3); o->vut2 = (uint8_t)itp8(f16, ax_vut_u, c, 0x185, 2, 3); }
    o->trapv = 255;
    if ((hz >= mtx_band[17].lo && hz < mtx_band[19].lo) || (hz >= mtx_band[23].lo && hz < mtx_band[25].lo)) {
        ys[0] = c[0x18C]; ys[1] = c[0x18B]; ys[2] = c[0x18A];
        o->trapv = (uint8_t)itp(((1000000u - hz % 1000000u) & 0xFFFFFu) >> 4, ax_trap, ys, 3, 0, 0);
    }
}

/* ---- meters (section 8) ---- */
static unsigned po_mw(unsigned forl, int g)                                    /* forward power from the calibration points, mW */
{
    static const uint16_t mw[7] = { 0, 100, 500, 1000, 2500, 5000, 10000 };
    uint16_t xs[7];
    xs[0] = 0;
    for (int k = 1; k < 7; k++) xs[k] = (uint16_t)c16(C, 0x18 + 14 * g + 2 * k);
    return itp(forl, xs, mw, 7, 1, 0);
}
static unsigned po_meter(unsigned forl, int g)                                 /* the stock Po meter, percent of full scale (last point x 19/20) */
{
    unsigned full = c16(C, 0x18 + 14 * g + 12) * 19u / 20u;
    return full ? forl * 100u / full : 0u;
}
static unsigned rho10(unsigned f, unsigned r, int g)                           /* stock SWR meter: reflection coefficient x 1023 */
{
    unsigned c0 = c16(C, 0xA5 + 8 * g), c1 = c16(C, 0xA7 + 8 * g), c2 = c16(C, 0xA9 + 8 * g), c3 = c16(C, 0xAB + 8 * g), thr, k256, v;
    if (!c0 || c3 * c0 <= c2 * c1 || f <= 20u) return 0;
    thr = f * c1 / c0;
    if (r <= thr) return 0;
    k256 = (unsigned)((uint64_t)85u * c2 * 256u * c0 / (c3 * c0 - c2 * c1));
    v = (((r - thr) * k256 / 256u) >> 2) * 1023u / (64u * f);
    return v > 1023u ? 1023u : v;
}
static unsigned swr100(unsigned rho)                                           /* the stock meter scale: rho x 1023 -> SWR x 100 */
{
    static const uint16_t xs[10] = { 0, 204, 341, 438, 511, 613, 682, 837, 925, 1023 }, ys[10] = { 100, 150, 200, 250, 300, 400, 500, 1000, 2000, 9999 };
    return itp(rho, xs, ys, 10, 1, 1);
}

/* ---- calibration block: settings EEPROM, logical 0x3FD00, 0x194 bytes, READ ONLY (section 6) ---- */
static int cal_plausible(const uint8_t *c)
{
    for (int g = 0; g < 5; g++) {
        unsigned prev = 0, c0 = c16(c, 0xA5 + 8 * g);
        for (int k = 1; k < 7; k++) { unsigned v = c16(c, 0x18 + 14 * g + 2 * k); if (v <= prev || v > 1023u) return 0; prev = v; }
        for (int k = 3; k < 7; k++) if (c[0x5E + 8 * g + k] < c[0x5E + 8 * g + k - 1]) return 0;
        if (!c[0x5E + 8 * g + 6] || !c0 || c0 > 1023u || c16(c, 0xAB + 8 * g) * c0 <= c16(c, 0xA9 + 8 * g) * c16(c, 0xA7 + 8 * g)) return 0;
    }
    return 1;
}
static void cal_load(int say)
{
    int r = I2C_OK;
    i2c_open(0);
    for (unsigned o = 0; o < MTX_CAL_SIZE && r == I2C_OK; o += 0x40u) {         /* stock FUN_2005c32c: logical -> device address, 64-byte pages */
        uint32_t l = 0x3FD00u + o, ph = (l & 0x3Fu) + ((l & 0x7Fu) >> 6) * 0x20000u + (l >> 7) * 0x40u;
        unsigned n = MTX_CAL_SIZE - o > 0x40u ? 0x40u : MTX_CAL_SIZE - o;
        r = i2c_read(0, (uint8_t)(0x50u + (ph >> 16)), ph & 0xFFFFu, 2, cal + o, (int)n);
    }
    i2c_close(0);
    X.cal_read = 1;
    if (r == I2C_OK) for (int g = 0; g < 5; g++) { cal[0x18 + 14 * g] = 0; cal[0x19 + 14 * g] = 0; }     /* stock FUN_200068f8: first Po point = 0 */
    X.cal_eeprom = r == I2C_OK && cal_plausible(cal);
    C = X.cal_eeprom ? cal : mtx_cal_default;
    if (say || !X.cal_eeprom)
        dprintf("tx: calibration block (EEPROM 0x3FD00, read only): %s", r != I2C_OK ? "not readable - STOCK DEFAULTS are used" :
                X.cal_eeprom ? "read from the EEPROM, plausible - used" : "blank / not plausible - STOCK DEFAULTS are used");
}
/* The calibration block for the other modules (receive path: tuned-filter voltages; receiver: S-meter rows): this radio's
 * EEPROM block when it reads plausible, else the stock defaults. Found on the radio 2026-12-07: with the defaults the UHF
 * tuned filter sat about 15 dB off (VUT2V 136 where this radio's block gives about 95 at 433 MHz). Read only, once. */
const uint8_t *mtx_cal_get(void)
{
    if (!X.cal_read) cal_load(0);
    return C;
}

/* ================================================================== sub-CPU frames (section 7) */
static void f_freq(uint8_t f[13], uint32_t hz, int tx)       /* FC 02 <LED> 00 00 00 <5 BCD bytes, 10 digits of Hz> <TX bit> FE */
{
    uint32_t v = hz;
    f[0] = 0xFC; f[1] = 0x02; f[2] = 0x04; f[3] = f[4] = f[5] = 0; f[11] = tx ? 1 : 0; f[12] = 0xFE;
    for (int k = 10; k >= 6; k--) { f[k] = (uint8_t)((v % 10u) | ((v / 10u) % 10u) << 4); v /= 100u; }
}
static const uint8_t F_A1[]   = { 0xFB, 0xA1, 0xA1, 0xFE };
static const uint8_t F_LED[]  = { 0xFC, 0x02, 0x06, 0xFE };
static const uint8_t F_ZERO[] = { 0xFC, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFE };
static uint8_t f_pll(uint32_t hz) { return hz < 25000000u ? 0x07 : 0x03; }      /* command byte 0D: PLL + identity bits, bit 2 = below 25 MHz */

int m_tx_frame_ok(const uint8_t *f, int n)
{
    if (!tx_armed || !(X.active || X.cleanup)) return 0;
    if (n == 4 && f[0] == 0xFB) return f[1] == 0xA1 && f[2] == 0xA1 && f[3] == 0xFE;
    if (f[0] == 0xFD) return n >= 3 && (f[1] == SD_TX_OFF || f[1] == SD_TX_HOLD || f[1] == SD_TX_ALIVE);   /* open sub firmware 2.00: the hold */
    if (f[0] != 0xFC || f[n - 1] != 0xFE) return 0;
    if (n == 4 && f[1] == 0x0D) return f[2] == 0x00 || f[2] == 0x03 || f[2] == 0x07;
    if (n == 4 && f[1] == 0x02) return f[2] == 0x06;
    if (n == 13 && f[1] == 0x02) {
        if ((f[2] != 0x04 && f[2] != 0x00) || f[3] || f[4] || f[5] || f[11] > 1) return 0;
        for (int k = 6; k <= 10; k++) if ((f[k] & 0x0Fu) > 9u || (f[k] >> 4) > 9u) return 0;
        return 1;
    }
    return 0;
}

static int ana_read(uint32_t ms)                             /* one analog report (ALC VDL THML ...): 1 = values taken */
{
    uint32_t t0 = ms_now();
    for (int i = 0; i < 4; i++) if (sub_rx(rep, 500, 0, 0, 0) == 0) break;      /* nothing may be waiting */
    if (sub_request_analog() != SUB_OK) return 0;
    while (ms_now() - t0 < ms) {
        int n = sub_rx(rep, 2000, 0, 0, 0);
        if (n > 0 && sub_last_offset <= SUB_R_ANALOG && sub_last_offset + n >= SUB_R_ANALOG + 6) {
            X.alc = sub_val(rep, 0x27); X.vdl = sub_val(rep, 0x29); X.thml = sub_val(rep, 0x2B);
            if (X.vdl < X.vd_f) X.vd_f = X.vdl; else if (X.vd_f + 0x14u < X.vdl) X.vd_f = X.vdl - 0x14u;     /* stock FUN_20062574 */
            for (X.level = 0; X.level < 4 && X.thml >= thml_level[X.level + 1]; X.level++) { }
            return 1;
        }
        bg_poll();
    }
    return 0;
}

/* ---- open sub-CPU firmware 2.00 (subfw/PROTOCOL.md section 7): it opens TXS / VTXS / UTXS only for a "hold" that this side
 * enables (FD 30) after the stock frames and keeps alive (FD 31) at least every 250 ms; the answer of the keep-alive carries
 * the analog values, so it stands in for the stock analog request while transmitting. */
static const char *hold_why(unsigned r)
{
    static const char *const n[] = { "-", "off command", "keep-alive late", "SCTXS low", "mode change", "TX bit / frequency changed", "thermistor fault",
                                     "PA temperature", "PA supply", "its time limit", "test gate time" };
    return n[r <= 10u ? r : 0u];
}
static int hold_enable(void)                                 /* 0 ok, else the text is in X.sub_msg */
{
    static const char *const cause[] = { "?", "PLL not started", "no frequency", "TX bit not set", "thermistor fault", "PA temperature", "PA supply", "a gate is in use" };
    unsigned lim = X.timeout_s + 5u > 660u ? 660u : X.timeout_s + 5u;        /* the sub-CPU's own limit: a little after this side's time-out */
    uint8_t a[6] = { 'T', 'X', 'H', 'D', (uint8_t)(lim >> 8), (uint8_t)lim }, d[4], st = 0xFF;
    int k = sub_diag(SD_TX_HOLD, a, 6, d, sizeof d, &st, 100);
    if (k < 0) { snprintf_(X.sub_msg, sizeof X.sub_msg, "FD 30 (transmit hold): %s", k == SUB_E_NOREQ ? "no answer" : sub_err(k)); return -1; }
    if (st) { snprintf_(X.sub_msg, sizeof X.sub_msg, "sub-CPU refuses the hold: %s", st == 0xE3 && k >= 1 ? cause[d[0] <= 7 ? d[0] : 0] : sub_diag_status(st)); return -1; }
    X.hold = 1;
    return 0;
}
static int hold_alive(uint32_t ms)                           /* 1 = alive, values taken; 0 = no answer; -1 = the sub-CPU closed the gate (X.sub_msg) */
{
    uint8_t d[16], st = 0xFF;
    int k = sub_diag(SD_TX_ALIVE, 0, 0, d, sizeof d, &st, ms);
    if (k < 0) return 0;
    if (st || k < 16) { snprintf_(X.sub_msg, sizeof X.sub_msg, "sub-CPU closed the gate: %s", st == 0xE3 && k >= 2 ? hold_why(d[1]) : sub_diag_status(st)); X.hold = 0; return -1; }
    if (!(d[0] & 1u)) { snprintf_(X.sub_msg, sizeof X.sub_msg, "sub-CPU holds TXS low although SCTXS is high"); return -1; }
    X.alc = (unsigned)d[2] << 8 | d[3]; X.vdl = (unsigned)d[4] << 8 | d[5]; X.thml = (unsigned)d[6] << 8 | d[7];
    if (X.vdl < X.vd_f) X.vd_f = X.vdl; else if (X.vd_f + 0x14u < X.vdl) X.vd_f = X.vdl - 0x14u;
    for (X.level = 0; X.level < 4 && X.thml >= thml_level[X.level + 1]; X.level++) { }
    return 1;
}
static void hold_off(void)                                   /* FD 22: gates low, hold ended (SCTXS is low already) */
{
    uint8_t d[4], st;
    if (!X.open) return;
    (void)sub_diag(SD_TX_OFF, 0, 0, d, sizeof d, &st, 60);
    X.hold = 0;
}

/* ================================================================== RF / PA bus (section 3) */
static void pause_us(uint32_t us) { while (us > 1000u) { delay_us(1000); bg_poll(); us -= 1000u; } delay_us(us); }
static void strobe(uint16_t m) { REG32(GPIO_PSR(6)) = ((uint32_t)m << 16) | m; delay_us(2); REG32(GPIO_PSR(6)) = (uint32_t)m << 16; delay_us(2); }
static int rf_frame(const uint8_t f[5])
{
    if (rfb_bits(f, 40) != RFB_OK) return -1;
    strobe(B_RFSTB); memcpy(X.rf, f, 5);
    return 0;
}
static int pa_frame(uint8_t b0, uint8_t b1, uint8_t b2)
{
    uint8_t f[3] = { b0, b1, b2 };
    if (rfb_bits(f, 24) != RFB_OK) return -1;
    strobe(B_PASTB); memcpy(X.pa, f, 3);
    return 0;
}
/* BH2226 word: 12 bits, address A0..A3 (LSB first), then D7..D0, select low around it (stock encoder FUN_2011ec88) */
static int dac_word(int chip, unsigned addr, unsigned val)
{
    uint16_t cs = chip == DM ? B_DMSTB : B_DPSTB;
    uint8_t w[2] = { (uint8_t)(addr & 0x0Fu), 0 };
    int r;
    for (int i = 0; i < 8; i++) if (val >> (7 - i) & 1u) w[(4 + i) >> 3] |= (uint8_t)(1u << ((4 + i) & 7));
    REG32(GPIO_PSR(6)) = (uint32_t)cs << 16;
    delay_us(2);
    r = rfb_bits(w, 12);
    REG32(GPIO_PSR(6)) = ((uint32_t)cs << 16) | cs;
    delay_us(2);
    return r == RFB_OK ? 0 : -1;
}
static int dac_set(int chip, int ch, unsigned val)           /* as stock: a word only when the value changes */
{
    if (X.dac[chip][ch] == val) return 0;
    X.dac[chip][ch] = (uint8_t)val;
    return dac_word(chip, (unsigned)ch, val);
}
static void lpf_coils(unsigned mask, int set, uint8_t *b1, uint8_t *b2)
{
    static const uint8_t byte[7] = { 2, 2, 2, 2, 1, 1, 1 }, bit[7] = { 0x40, 0x10, 0x04, 0x01, 0x40, 0x10, 0x04 };      /* L1..L7 reset coil; set coil = << 1 */
    for (int k = 0; k < 7; k++) if (mask >> k & 1u) { uint8_t m = (uint8_t)(bit[k] << (set ? 1 : 0)); if (byte[k] == 1) *b1 |= m; else *b2 |= m; }
}
static void rx_pins(int rx)                                  /* T/R switch FUN_2012269c, PSR3 part: RXS, VRXS, URXS */
{
    uint16_t v = 0;
    if (rx) v = (uint16_t)(B_RXS | ((BT(X.band, 9) & 2u) ? B_VRXS : 0u) | ((BT(X.band, 9) & 1u) ? B_URXS : 0u));
    REG32(GPIO_PSR(3)) = ((uint32_t)B_RX << 16) | v;
}
static int unlk(void) { return pll_locked(); }               /* P0_4: 1 = LMX2571 locked (plat.c; shared with the receiver module) */

/* ================================================================== IF-DSP (section 7) */
static const uint32_t dsp_defaults[] = {     /* the block stock sends once after the DSP started (RX_CONTROL.md, stock boot trace) */
    0x00000000, 0x01000200, 0x020000A0, 0x11000000, 0x13000000, 0x20000000, 0x22000000, 0x2300FF00, 0x24000000,
    0x25000000, 0x27000000, 0x4007BDEF, 0x41000000, 0x42000000, 0x43000000, 0x44000000, 0x45000000, 0x46000000,
    0x50000000, 0x51000000, 0x52000000, 0x57000000, 0x58000000, 0x59000000, 0x61000000, 0x62000000, 0x71000000,
    0x020001A0, 0x01000201, 0x01001201 };
#define W_RX    0x00400902u             /* receive, RTTY (stock adjust-mode trace) */
#define W_TX2   0x00800902u             /* transmit, no modulation: sequencer state 2 */
#define W_TX3   0x00800912u             /* transmit + modulation (bit 4): state 3 = the RTTY mark carrier */
/* the block (slot order of m_ifdsp.h = order of dsp_defaults) the DSP holds in the stock adjust mode before the key words:
 * the default block with the receive set-up words of start(). Taking a running receiver over = sending the slots that differ. */
static void tx_block(uint32_t hz, uint32_t t[MIF_NWORDS])
{
    memcpy(t, dsp_defaults, MIF_NWORDS * sizeof t[0]);
    t[0] = W_RX; t[1] = 0x01841650u; t[2] = hz < 25000000u ? 0x020001A6u : 0x020001A2u; t[4] = 0x13000000u | (hz / 100u);
    t[5] = 0x210DD20Au; t[6] = 0x22040413u; t[13] = 0x4221C222u; t[22] = 0x58000000u;
}
static int dsp_words(const uint32_t *w, unsigned n)
{
    for (unsigned i = 0; i < n; i++) { if (mtx_dsp_word(w[i]) != 0) return -1; if (!(i & 7u)) bg_poll(); }
    return 0;
}

/* ================================================================== the way out */
static const char *why_name(int w)
{
    static const char *n[] = { "-", "tx off", "time-out", "console command other than tx", "RE-RUN ALL", "page change", "console went away",
                               "FAULT", "start failed", "CPU fault", "modulation source ended" };
    return n[w >= 0 && w <= 10 ? w : 0];
}
static void sub_clear(void)                                  /* TX state out of the sub-CPU's command struct, back to mode 2 */
{
    static const uint8_t pll0[] = { 0xFC, 0x0D, 0x00, 0xFE };
    int r, r2;
    hold_off();
    r = sub_tx(F_ZERO, sizeof F_ZERO);
    if (r == SUB_OK) r = sub_tx(pll0, sizeof pll0);
    r2 = sub_wake();
    mif_sub_mode2();
    if (r2 == SUB_OK) sub_backlight(BL_LEVEL);
    if (r != SUB_OK || r2 != SUB_OK)
        dprintf("tx: sub-CPU frames at shut-down NOT confirmed (%s / %s); SCTXS is low: no TXS without it", sub_err(r), sub_err(r2));
}

/* fast = a protection acted: SCTXS low first, everything else after */
static void stop(int why, const char *text, int fast)
{
    int i = X.band, htx = (BT(i, 9) & 0x08u) != 0;
    uint8_t rf[5], prx = frames(i, 0, rf), ptx = frames(i, 1, rf), f[13];
    struct vals v;
    uint32_t t;
    int r_path = 0, r_rx = MIF_OK, own_rx = 0;
    if (!mtx_state && !X.active) return;
    if (mtx_state == 2) {                                    /* un-key (section 2.4) */
        mtx_unkeying = 1;                                    /* 08S: the un-key words may go out now (mtx_dsp_word blocks them otherwise) */
        if (!fast) { mtxm_unkey(); mtx_dsp_word(mtxm_word(2, W_TX2)); pause_us(3500); }  /* (m_txmod: key up, stream off;) modulation off, then the sequencer's way down */
        rx_pins(1);                                          /* one pass of the T/R switch: PSR3 ... */
        REG32(GPIO_PSR(4)) = (uint32_t)B_SCTXS << 16;        /* ... then PSR4: SCTXS low, the sub-CPU drops TXS / VTXS / UTXS */
        if (fast) { mtxm_unkey(); mtx_dsp_word(mtxm_word(2, W_TX2)); }
        pause_us(300);
        frames(i, 0, rf); rf_frame(rf);                      /* RF chain back to receive */
        pause_us(800);
        t = ms_now();
        if (htx) pa_frame(prx, PA1_HTX_R, 0);                /* HTX relay reset coil */
        else if (ptx != prx) pa_frame(prx, 0, 0);
        values(X.hz, PCT_EFF, X.vd_f, 0, 0, &v);
        dac_set(DP, CH_VUT1V, v.vut1); dac_set(DP, CH_VUT2V, v.vut2);
        pause_us(3000);
        dac_set(DM, CH_DRIV, 0); dac_set(DP, CH_FIDV, 0); dac_set(DP, CH_DIDV, 0);
        if (htx) { while (ms_now() - t < 12u) pause_us(500); pa_frame(prx, 0, 0); }      /* 12 ms coil pulse */
        if (X.dsp) { mtx_dsp_word(mtxm_word(0, W_RX)); mtxm_after_rx(); }
        if (X.dsp && X.own && X.mindrive && carrier_level_ok()) mtx_dsp_word(0x7E050000u);    /* 08M: carrier level back to 0 dB */
        if (X.dsp && X.own && X.dtone) { mtx_dsp_word(0x7E020000u); X.dtone = 0; }               /* 08U: the test tone off again */
        mtx_unkeying = 0;
        f_freq(f, X.hz, 0); sub_tx(f, sizeof f);             /* TX request bit and TX LED off */
    }
    /* shut-down: every D/A channel 0, sub-CPU cleared, rails; then
     *  - from idle: DSP off, receive pins low, RESL low, selects released (everything off, as before);
     *  - from receive (M_TX.md 14): the receive path gets its bus back and sends its own state again (RESL stays high, the
     *    selects stay high, no D/A word after the zeros), the receiver gets its IF-DSP session back and sends its block. */
    if (X.bus) {
        if (REG16(GPIO_P(10)) & B_RESL) for (int ch = 1; ch <= 8; ch++) { dac_word(DM, (unsigned)ch, 0); dac_word(DP, (unsigned)ch, 0); }
        if (!X.rfl) rx_pins(0);
        else if (X.pa[1] || X.pa[2] || (X.pa[0] & (PA0_HFVU_R | PA0_HFVU_S))) pa_frame(X.pa[0] & (uint8_t)~(PA0_HFVU_R | PA0_HFVU_S), 0, 0);     /* no coil stays on */
    }
    if (X.dsp && !X.dspl) { m_tx_dsp_quit(); X.dsp = 0; }
    REG32(GPIO_PSR(4)) = (uint32_t)B_SCTXS << 16;
    if (X.rfl) {
        r_path = rfp_resume(X.rf, X.pa[0]);                  /* pins, RF frame, PA byte 0, relays of the selection; bus closed */
        X.bus = 0;
    } else if (X.bus || !rfp_active()) {
        REG32(GPIO_PSR(10)) = (uint32_t)B_RESL << 16;
        REG16(GPIO_PM(6)) = REG16(GPIO_PM(6)) | B_DSTB;
        REG32(GPIO_PSR(6)) = (uint32_t)B_DSTB << 16;
        if (X.bus) { rfb_close(); X.bus = 0; }
    }                                                        /* (else: start() ended before the bus was taken - it is the receive path's, untouched) */
    memset(X.dac, 0, sizeof X.dac);
    if (X.sub0) { sub_clear(); X.sub0 = 0; }
    if (X.dsp) { r_rx = mif_return(); X.dsp = 0; }           /* after the sub-CPU is back in mode 2: the receiver tunes the FPGA / PLL again */
    own_rx = X.rxown;
    if (X.rxown) { mif_stop(); X.rxown = 0; }                /* 08Q: the receiver start() made for the own pair from idle: off again */
    if (X.rail) { rails_put(); X.rail = 0; }
    mtxm_end();
    X.active = 0; mtx_state = 0; mtx_why = why;
    snprintf_(X.why, sizeof X.why, "%s%s%s", why_name(why), text && text[0] ? ": " : "", text ? text : "");
    X.fresh = 1;
    dprintf("tx: OFF (%s)", X.why);
    if (X.rfl || X.dspl) {
        char d[40], a[112], b[96];
        if (own_rx) snprintf_(a, sizeof a, "the receiver started for transmit (own pair from idle) is off again");
        else if (!X.dspl) snprintf_(a, sizeof a, "no receiver was on");
        else if (r_rx == MIF_OK && mif_describe(d, sizeof d))   /* (from 25 MHz up the receiver waits for UNLK: not locked = held, not "on") */
            snprintf_(a, sizeof a, mif_held() ? "receiver %s restored but HELD: PLL not locked (ifdsp status)" : "receiver %s restored", d);
        else snprintf_(a, sizeof a, "receiver NOT restored (code %d): it is OFF now - ifdsp on", r_rx);
        if (!X.rfl) snprintf_(b, sizeof b, rfp_active() ? "receive path untouched" : "no receive path is set (RF/PA bus idle)");
        else if (r_path == 0) snprintf_(b, sizeof b, "receive path restored (rfpath)");
        else snprintf_(b, sizeof b, "receive path NOT restored (%s): idle - band ...", rfp_error());
        dprintf("tx: back in receive: %s; %s", a, b);
        log_printf("tx: off (%s): SCTXS low, D/A 0, sub-CPU mode 2; %s; %s", X.why, a, b);
    } else
        log_printf("tx: off (%s): SCTXS low, D/A 0, RESL low, sub-CPU mode 2, PWRS %s", X.why, rails_pwrs_is_on() ? "kept by another user" : "off");
    X.rfl = X.dspl = 0;
}

/* fault path (safe_state, fw.c): tx_all_off() has just put SCTXS / RESL low and released the selects, the rails go off
 * next. Nothing may be shifted or sent from here; the sub-CPU is cleared by the next poll. */
void m_tx_abort(void)
{
    REG32(GPIO_PSR(4)) = (uint32_t)B_SCTXS << 16;
    REG32(GPIO_PSR(10)) = (uint32_t)B_RESL << 16;
    mtxm_abort();
    if (!mtx_state && !X.active) return;
    REG32(GPIO_PSR(3)) = (uint32_t)B_RX << 16;
    if (X.dspl) mif_lend_abort();                            /* the receiver finds itself lost (rails) at its next call */
    if (X.rfl) rfp_fault_reset();                            /* the receive path: idle (RESL is low, the rails go) */
    X.rfl = X.dspl = 0; X.rxown = 0;                        /* (a receiver start() made is lost with the rails as well) */
    X.cleanup = X.sub0; X.sub0 = 0;
    X.rail = 0; X.bus = 0; X.dsp = 0; X.active = 0; mtx_state = 0; mtx_why = WHY_FAULT;
    memset(X.dac, 0, sizeof X.dac);
    snprintf_(X.why, sizeof X.why, "CPU fault (rails dropped by the fault path)");
    X.fresh = 1;
}

/* ================================================================== start: set-up for the band, then key-up */
static int fail(const char *fmt, ...)
{
    char b[72]; va_list ap;
    va_start(ap, fmt); vsnprintf_(b, sizeof b, fmt, ap); va_end(ap);
    stop(WHY_START, b, 1);
    return -1;
}

static int start(void)
{
    static struct tctx tc;
    static const uint8_t pa_reset[3] = { 0x02, 0x55, 0x55 };
    int i, hf, htx, r, md, rx_on = mif_is_on(), path_on = rfp_active();
    uint8_t rf[5], prx, ptx, f[13], pll[4] = { 0xFC, 0x0D, 0, 0xFE }, b1 = 0, b2 = 0;
    char ident[13];
    struct vals v;
    unsigned cap = 0;
    uint32_t t = 0, w[8];
    if (!ui_sub_ok) { dprintf("tx: refused: the sub-CPU link is not up"); return -1; }
    if (mb_dsp_kept()) { dprintf("tx: refused: an own IF-DSP program is kept running for analysis (`dsp release` first)"); return -1; }
    if ((md = mtxm_begin(rx_on)) < 0) return -1;            /* m_txmod: 0 = the adjust-mode carrier below, 1 = a mode transmission */
    if (rx_on) {                                             /* rule (M_TX.md 14): with the receiver on, transmit is on ITS frequency */
        X.hz = mif_freq();
        dprintf("tx: the receiver is on: transmit on its frequency, %u Hz; the IF-DSP is taken over as it runs (no boot) and given back", X.hz);
    }
    if (path_on) dprintf("tx: the receive path is up: the RF/PA bus is taken over as it is (RESL stays high) and given back");
    i = band_of(X.hz); hf = (BT(i, 9) & 0x10u) != 0; htx = (BT(i, 9) & 0x08u) != 0; pll[2] = f_pll(X.hz);
    m_audio_suspend();                                       /* module AUDIO: no audio session (playback on DCR_PLAY) while this module is on;
                                                              * audio_open() refuses until it is off again (M_AUDIO.md 10) */
    cal_load(0);
    if (!rails_get()) { dprintf("tx: refused: PWRS refused by the rail interlock (SCTXS not low?)"); return -1; }
    X.rail = 1; X.active = 1; X.band = (uint8_t)i; X.fresh = 1; X.vd_f = 0xFFFFu;
    X.n_refl = X.n_idl = X.n_miss = X.unlk_low = 0;
    X.rfl = X.dspl = 0; X.rxown = 0; X.caps = -1;
    memset(X.dac, 0, sizeof X.dac);
    /* 08M, the chain (owner 2026-12-09: no ICOM code, our IF-DSP transmits): by default ONLY an allow-listed transmit pair of
     * our images from the card (m_boot.c tx_pairs: FPGA OWN18T + IF-DSP 23O / 23M / 23K), ICOM's images refused. Checked first, before
     * anything else is asked or driven. `tx chain icom` exists only in the emulation build (-DICOM_CODE: the stock sequence on
     * the rigs' models of ICOM's images); the radio-shipped image has the own chain alone. */
    if (!chain_icom) {
        char pr[40];
        int caps;
        if (!mb_tx_pair(pr, sizeof pr))
        {
            dprintf("tx: refused: FPGA %s %08x + IF-DSP %s %08x is not an allow-listed TX pair (own chain: OWN18T + 23O / 23M / 23K; ICOM's images refused)",
                    mb_fpga_src() ? "SD" : "ICOM", mb_fpga_src() ? mb_fpga_crc() : 0u, mb_dsp_src() ? "SD" : "ICOM", mb_dsp_src() ? mb_dsp_crc_now() : 0u);
            return fail("not an allow-listed TX pair (OWN18T + 23O/23M/23K only)");
        }
        X.own = 1;
        /* 08Q (radio 2026-12-10: `tx on` from idle keyed the RF side while the IF-DSP gave no reply at all - no RF): from idle
         * the pair is brought up EXACTLY as RADIO / `ifdsp on` does (mif_start_with: FPGA + SHARC from RAM, the default block,
         * six identity answers, 7E 00, the operate block, tuned and released), and then taken over like any running receiver
         * (mif_lend below: no second boot); `tx off` switches this receiver off again. */
        if (!rx_on) {
            r = mif_start_with(X.hz, MIF_USB, 2, 0, 1);
            if (r != MIF_OK) return fail("IF-DSP pair did not start as a receiver: %s", mif_error());
            X.rxown = 1; rx_on = 1; path_on = rfp_active();
            dprintf("tx: the pair was started as a receiver on %u Hz (as RADIO does) and is taken over from it; `tx off` switches it off", X.hz);
        }
        /* 08S: the panorama off before the take-over (6C000000; RADIO sends 6C again 1 s after `tx off`): no scope frames on
         * the link while m_tx has it - they kept HSK0 busy and the key words were dropped (radio, DIAG08R) */
        if (rx_on) mif_scope(0, 0, 0);
        /* never key with a silent DSP: our program must answer 7E 00 NOW (polled) and report transmit (bit 1) */
        caps = mif_caps_now();
        if (caps < 0) return fail("the IF-DSP does not answer (no 7E 00 reply): NOT keyed");
        if (!(caps & MIF_CAP_TX)) return fail("the IF-DSP reports no transmit (7E 00 caps %04x, bit 1 clear)", (unsigned)caps);
        X.caps = caps;
        dprintf("tx: own chain: %s, IF-DSP answers (7E 00 caps %04x)", pr, (unsigned)caps);
    } else {
        if (mb_fpga_src() || mb_dsp_src())                   /* the stock sequence: never behind a boot source from the SD card */
            return fail("%s boot source is an SD file: `%s load icom` first (tx chain icom)", mb_fpga_src() ? "FPGA" : "IF-DSP", mb_fpga_src() ? "fpga" : "dsp");
        X.own = 0;
        dprintf("tx: chain ICOM (test path: `tx chain icom`) - the owner's rule is the own chain");
    }
    rfb_pin_rb();
    /* ---- sub-CPU: which firmware, analog values, stock inhibits (still in mode 2: nothing is armed yet) */
    r = sub_read_ident(rep, ident, 300);
    if (r <= 0) return fail("sub-CPU gives no identity (%s)", r < 0 ? sub_err(r) : "silence");
    X.open = 0; X.hold = 0;
    if (sub_fw_open == 1) {                                  /* open firmware: 2.00 and later has the continuous gate */
        int ver = sub_open_version(300);
        if (ver < SUB_OPEN_V2)
            return fail("open sub firmware %d.%02x has no hold gate: subflash diag", ver < 0 ? 0 : ver >> 8, ver < 0 ? 0 : ver & 0xFF);
        X.open = 1;
    } else if (!streq(ident, SUB_IDENT_E140))
        return fail("sub-CPU firmware '%s' is neither ICOM's %s nor the open one", ident, SUB_IDENT_E140);
    if (!ana_read(300)) return fail("no analog report from the sub-CPU (THML / VDL unknown)");
    if (X.thml < THML_LO || X.thml > THML_HI) return fail("PA thermistor value %u outside %u..%u (stock: no transmit)", X.thml, THML_LO, THML_HI);
    if (X.level >= 3) return fail("PA temperature level %u (THML %u >= %u; stock: no transmit)", X.level, X.thml, thml_level[3]);
    if (X.vd_f <= vd_thr(C[0x18E])) return fail("PA supply VDL %u <= %u (stock: drive 0 below this)", X.vdl, vd_thr(C[0x18E]));
    if (X.level >= 2) { cap = C[0x5E + 8 * BT(i, 5) + 5]; dprintf("tx: PA temperature level 2 (THML %u): power held at the 5 W drive level", X.thml); }
    /* [own] measured on the radio with ICOM's sub firmware (2026-12-07, analyzer): asked for 400 / 410 MHz the carrier came
     * out at 440 / 450 MHz, asked for 470 MHz at 431 MHz, with the PLL reporting lock; 420 and 460 MHz gave nothing. From
     * 380 MHz up outside 430..450 MHz a warning is printed; the transmission is not refused (user's decision). */
    if (X.hz >= 380000000u && (X.hz < 430000000u || X.hz > 450000000u))
        dprintf("tx: WARNING %u Hz: on the radio UHF outside 430..450 MHz came out 40 MHz off (or not at all) - keyed anyway", X.hz);
    /* ---- sub-CPU mode 0, PLL, frequency (TX bit clear) */
    X.sub0 = 1;
    if ((r = sub_tx(F_A1, sizeof F_A1)) != SUB_OK) return fail("FB A1 A1 FE (mode 0): %s", sub_err(r));
    sub_backlight(BL_LEVEL);        /* ICOM's sub firmware clears its command struct on the mode change: the screen went dark for the whole transmission (radio, 2026-12-07) */
    pause_us(10000);
    for (int k = 0; k < 6; k++) if (sub_rx(rep, 3000, 0, 0, 0) == 0) break;
    if ((r = sub_tx(pll, 4)) != SUB_OK) return fail("FC 0D %02X FE: %s", pll[2], sub_err(r));
    f_freq(f, X.hz, 0);
    if ((r = sub_tx(f, sizeof f)) != SUB_OK) return fail("frequency frame: %s", sub_err(r));
    if (rx_on) {
        /* ---- IF-DSP from receive (section 14): the running receiver's session, AF gate closed; the slots of the block that
         * differ from the stock adjust-mode block are sent - the DSP then holds what it holds after the boot path below */
        uint32_t have[MIF_NWORDS], want[MIF_NWORDS];
        if ((r = mif_lend(have)) != MIF_OK) return fail("IF-DSP: the receiver's session could not be taken over (code %d)", r);
        X.dsp = 1; X.dspl = 1;
        if (md) mtxm_block(X.hz, have, want); else tx_block(X.hz, want);
        for (int k = 1; k <= MIF_NWORDS; k++) {                                 /* table order, word 00 last */
            int q = k % MIF_NWORDS;
            if (want[q] != have[q] && mtx_dsp_word(want[q]) != 0) return fail("IF-DSP command link does not take the words");
            if (!(k & 7)) bg_poll();
        }
    } else {
        /* ---- IF-DSP from idle: boot, receive set-up in RTTY at the frequency (stock words) */
        if (m_tx_dsp_boot(&tc) != 0) return fail("IF-DSP: %s", tc.msg);
        X.dsp = 1;
        if (md) {                                            /* m_txmod: the mode's own block over the start block */
            uint32_t want[MIF_NWORDS];
            if (dsp_words(dsp_defaults, sizeof dsp_defaults / 4u)) return fail("IF-DSP command link does not take the words");
            mtxm_block(X.hz, 0, want);
            for (int k = 1; k <= MIF_NWORDS; k++) {
                int q = k % MIF_NWORDS;
                if ((want[q] != dsp_defaults[q] || !q) && mtx_dsp_word(want[q]) != 0) return fail("IF-DSP command link does not take the words");
                if (!(k & 7)) bg_poll();
            }
        } else {
        w[0] = X.hz < 25000000u ? 0x020001A6u : 0x020001A2u; w[1] = 0x13000000u | (X.hz / 100u); w[2] = 0x210DD20Au; w[3] = 0x22040413u;
        w[4] = 0x4221C222u; w[5] = 0x58000000u; w[6] = 0x01841650u; w[7] = W_RX;
        if (dsp_words(dsp_defaults, sizeof dsp_defaults / 4u) || dsp_words(w, 8)) return fail("IF-DSP command link does not take the words");
        }
    }
    if (path_on) {
        /* ---- RF / PA bus from receive (section 14): the receive path has RESL high, the selects high, the band's frames in
         * the chains and the relays set. No zero frames, no RESL edge, no all-relay reset: the relays are moved only if the
         * path stands on another band (rf_path.c does it, receive pulses); the D/A converters, which the receive path never
         * writes, get the stock set-up and zero words now, then the receive values of the band as in section 2.2 */
        uint8_t lp = 0, pa0 = 0;
        for (int k = 0; k < 7; k++) if (BT(i, 8) >> k & 1u) lp = (uint8_t)(k + 1);
        if (rfp_lend(lp, hf, rf, &pa0) != 0) return fail("RF/PA bus: the receive path could not be taken over: %s", rfp_error());
        X.bus = 1; X.rfl = 1;
        memcpy(X.rf, rf, 5); X.pa[0] = pa0; X.pa[1] = X.pa[2] = 0;
        if (rfp_lent_moved()) dprintf("tx: the receive path stands on band row %d, transmit needs row %d: low-pass / HF_VU relay moved for transmit, moved back after",
                                      rfp_row(), rfp_row_of(X.hz));
        for (int c = DM; c <= DP; c++) { dac_word(c, 9, 0); dac_word(c, 12, 0xFF); dac_word(c, 15, 0xFF); }
        for (int ch = 1; ch <= 8; ch++) { dac_word(DM, (unsigned)ch, 0); dac_word(DP, (unsigned)ch, 0); }
        rx_pins(1);
        prx = frames(i, 0, rf);
        values(X.hz, PCT_EFF, X.vd_f, cap, 0, &v);
        dac_set(DM, CH_ICCV, v.iccv);
        dac_set(DP, CH_VUT1V, v.vut1); dac_set(DP, CH_VUT2V, v.vut2); dac_set(DP, CH_TRAPV, v.trapv);
        dac_set(DM, CH_POCV, v.pocv);
        if (!streq(rfb_error(), "ok")) return fail("RF/PA bus: %s", rfb_error());
    } else {
        /* ---- RF / PA bus as stock initialises it (section 2.1) */
        if (rfb_open() != RFB_OK || rfb_idle() != RFB_OK) return fail("RF/PA bus: %s", rfb_error());
        X.bus = 1;
        REG32(GPIO_PSR(6)) = ((uint32_t)B_DSTB << 16) | B_DSTB;                     /* latch first: the selects come up high */
        REG32(GPIO_PSR(10)) = ((uint32_t)B_RESL << 16) | B_RESL;
        REG16(GPIO_PM(6)) = REG16(GPIO_PM(6)) & (uint16_t)~B_DSTB;
        delay_us(10);
        for (int c = DM; c <= DP; c++) { dac_word(c, 9, 0); dac_word(c, 12, 0xFF); dac_word(c, 15, 0xFF); }      /* replicated from stock (FUN_2011f58c) */
        for (int ch = 1; ch <= 8; ch++) { dac_word(DM, (unsigned)ch, 0); dac_word(DP, (unsigned)ch, 0); }
        if (rfb_bits(pa_reset, 24) != RFB_OK) return fail("RF/PA bus: %s", rfb_error());
        strobe(B_PASTB); memcpy(X.pa, pa_reset, 3);                                 /* every relay reset coil, 30 ms */
        pause_us(30000);
        pa_frame(0, 0, 0);
        /* ---- receive state on the band (section 2.2) */
        rx_pins(1);
        prx = frames(i, 0, rf);
        values(X.hz, PCT_EFF, X.vd_f, cap, 0, &v);
        if (rf_frame(rf) || pa_frame(prx, 0, 0)) return fail("RF/PA bus: %s", rfb_error());
        dac_set(DM, CH_ICCV, v.iccv);
        dac_set(DP, CH_VUT1V, v.vut1); dac_set(DP, CH_VUT2V, v.vut2); dac_set(DP, CH_TRAPV, v.trapv);
        if (hf) { pa_frame(prx | PA0_HFVU_S, 0, 0); t = ms_now(); }
        dac_set(DM, CH_POCV, v.pocv);
        if (hf) {
            lpf_coils(BT(i, 8), 1, &b1, &b2);
            pause_us(1500); pa_frame(prx | PA0_HFVU_S, b1, b2);                     /* low-pass set coil, 12 ms */
            pause_us(12000); pa_frame(prx | PA0_HFVU_S, 0, 0);
            while (ms_now() - t < 32u) pause_us(500);                               /* HF_VU set coil 32 ms in all */
            pa_frame(prx, 0, 0);
        }
    }
    mtx_state = 1;
    /* ---- key-up (section 2.3) */
    f_freq(f, X.hz, 1);
    if ((r = sub_tx(f, sizeof f)) != SUB_OK || (r = sub_tx(F_LED, sizeof F_LED)) != SUB_OK) return fail("TX request frames: %s", sub_err(r));
    rx_pins(0);                                                                 /* state 1: neither receive nor transmit */
    pause_us(3500);                                                             /* >= 7 ticks of 500 us */
    if (!BT(i, 0xD)) {                                                          /* 25 MHz and above: stock stays in state 1 while the PLL is unlocked */
        for (t = ms_now(); !unlk() && ms_now() - t < 300u; ) pause_us(500);
        if (!unlk()) return fail("PLL not locked (UNLK low for 300 ms at %u Hz): stock does not key", X.hz);
    }
    if (X.open && hold_enable() != 0) return fail("%s", X.sub_msg);            /* open sub firmware: the gate follows SCTXS from here */
    ptx = frames(i, 1, rf);
    values(X.hz, PCT_EFF, X.vd_f, cap, 1, &v);
    if (rf_frame(rf)) return fail("RF/PA bus: %s", rfb_error());
    pause_us(800);
    t = ms_now();
    if (htx) pa_frame(ptx, PA1_HTX_S, 0);                                       /* HTX relay set coil */
    else if (ptx != X.pa[0]) pa_frame(ptx, 0, 0);                               /* (X.pa[0] = the receive value; from receive: what the path had, pre-amplifier bit included) */
    pause_us(400);
    dac_set(DP, CH_VUT1V, v.vut1); dac_set(DP, CH_VUT2V, v.vut2);
    dac_set(DM, CH_DRIV, v.driv); dac_set(DP, CH_FIDV, v.fidv); dac_set(DP, CH_DIDV, v.didv);
    if (mtxm_micbs()) dac_set(DM, CH_MICBS, mtxm_micbs());                      /* m_txmod: microphone bias (stock: 255 in transmit) */
    pause_us(600);
    delay_us(2);                                                                /* one-shot of 0x20 MTU2 counts */
    rx_pins(0);                                                                 /* stock writes PSR3, then PSR4 */
    REG32(GPIO_PSR(4)) = ((uint32_t)B_SCTXS << 16) | B_SCTXS;                   /* state 2: TX request to the sub-CPU */
    mtx_state = 2; X.t_on = ms_now(); X.page0 = ui_page; X.t_fast = X.t_ana = X.t_on; X.t_unlk = 0;
    mtx_w00_n = 0;                                                              /* 08S: the word-00 log of this transmission */
    X.dtone = 0;
    if (X.own && mtxm_voice() && mtx_dsp_word(0x7E020000u) != 0) {              /* 08U: TX sources as ICOM's bits say (microphone), as the product */
        stop(WHY_PROT, "IF-DSP did not take 7E020000 (link busy)", 1); return -1;
    }
    if (X.own && X.mindrive && carrier_level_ok() && mtx_dsp_word(0x7E050020u) != 0) {    /* 08M: carrier 32 dB down (23G..23J word) */
        stop(WHY_PROT, "IF-DSP did not take 7E050020 (link busy)", 1); return -1;
    }
    if ((r = mtx_dsp_word(mtxm_word(2, W_TX2))) != 0) { char e[64]; snprintf_(e, sizeof e, "IF-DSP did not take the key word %08x (%d)", mtxm_word(2, W_TX2), r); stop(WHY_PROT, e, 1); return -1; }
    mtxm_keyed(2);
    pause_us(4000);
    if ((r = mtx_dsp_word(mtxm_word(3, W_TX3))) != 0) { char e[64]; snprintf_(e, sizeof e, "IF-DSP did not take the key word %08x (%d)", mtxm_word(3, W_TX3), r); stop(WHY_PROT, e, 1); return -1; }   /* state 3: carrier */
    mtxm_keyed(3);
    X.t_w00 = ms_now();
    if (htx) { while (ms_now() - t < 11u) pause_us(500); pa_frame(ptx, 0, 0); } /* coil released about 11 ms after it was energised */
    dprintf("tx: ON f=%u band=%d power=%u%s POCV=%u DRIV=%u ICCV=%u timeout=%u s - `tx off` ends it", X.hz, i, PCT_EFF,
            X.mindrive ? (carrier_level_ok() ? " (MIN DRIVE: lowest step + carrier -32 dB)" : " (MIN DRIVE: lowest step; the IF-DSP has no 7E 05 carrier level)") : "",
            X.dac[DM][CH_POCV], X.dac[DM][CH_DRIV], X.dac[DM][CH_ICCV], X.timeout_s);
    return 0;
}

/* power or supply changed while transmitting: POCV and DRIV as stock recomputes them */
static void retune_power(void)
{
    struct vals v;
    unsigned cap = X.level >= 2 ? C[0x5E + 8 * BT(X.band, 5) + 5] : 0u;
    values(X.hz, PCT_EFF, X.vd_f, cap, 1, &v);
    dac_set(DM, CH_POCV, v.pocv); dac_set(DM, CH_DRIV, v.driv);
}

/* ================================================================== measuring, protections, poll */
void adc_open(void); int adc_read(int ch);
static void sample(void)
{
    adc_open();
    X.forl = (unsigned)adc_read(2) & 0x3FFu; X.refl = (unsigned)adc_read(3) & 0x3FFu;
    (void)adc_read(1); X.idl = REG16(0xE8005800u + 2u) >> 4;                    /* IDL: the 12-bit value, as stock (ADDRB >> 4) */
}

/* 08U: `tx tone on|off` - the IF-DSP's internal 1 kHz test tone (7E 02 03 00, transmit images only) as the TX source / back to
 * the normal sources (7E 02 00 00). Only while keyed on the own chain in a voice mode; through mtx_dsp_word (the TX-time guard:
 * no receive word 00 while keyed). 0 sent */
int m_tx_dsp_tone(int on)
{
    if (mtx_state != 2 || !X.own || !mtxm_voice()) {
        dprintf("refused: tx tone on|off needs a transmission on the own chain in a voice mode (tx mode usb|lsb|am|fm, tx on)");
        return -1;
    }
    if (mtx_dsp_word(on ? 0x7E020300u : 0x7E020000u) != 0) { dprintf("tx tone: the IF-DSP did not take %08x", on ? 0x7E020300u : 0x7E020000u); return -1; }
    X.dtone = (uint8_t)(on != 0);
    dprintf("tx tone: %s (7E 02 %02x 00)%s", on ? "IF-DSP internal 1 kHz test tone 0.25 is the TX source" : "normal TX sources (microphone)", on ? 3u : 0u,
            on ? " - USB: RF 1 kHz above the carrier" : "");
    return 0;
}

static void draw(void);
void m_tx_poll(void)
{
    uint32_t t = ms_now();
    int g = BT(X.band, 5);
    mtx_page_no = m_tx_page();
    if (X.cleanup && tx_armed && ui_sub_ok && !mtx_state) {                     /* after a CPU fault: the sub-CPU is still in mode 0 */
        sub_clear(); X.cleanup = 0;
        dprintf("tx: OFF (%s); sub-CPU cleared, back in mode 2", X.why);
    }
    if (mtx_state == 2) {
        if (t - X.t_on >= X.timeout_s * 1000u) { char b[24]; snprintf_(b, sizeof b, "%u s", X.timeout_s); stop(WHY_TIMEOUT, b, 0); }
        else if (!con_connected()) stop(WHY_CONSOLE, 0, 0);
        else if (ui_req_rerun) stop(WHY_RERUN, 0, 0);
        else if (ui_page != X.page0) stop(WHY_PAGE, 0, 0);
        else if (!pwrs_refs || !rails_pwrs_is_on()) { m_tx_abort(); dprintf("tx: OFF (the rails were dropped under the transmitter)"); }
        else { const char *e = mtxm_poll(); if (e) stop(WHY_SRC, e, 0); }
    }
    if (mtx_state == 2 && t - X.t_fast >= 2u) {
        unsigned rho;
        X.t_fast = t;
        if (!BT(X.band, 0xD)) {                                                 /* stock: PLL unlock (>= 25 MHz) for about 3 ms ends transmit */
            if (unlk()) X.unlk_low = 0;
            else if (!X.unlk_low) { X.unlk_low = 1; X.t_unlk = t; }
            else if (t - X.t_unlk >= 3u) { stop(WHY_PROT, "PLL unlock (UNLK low >= 3 ms; stock rule)", 1); return; }
        }
        sample();
        rho = rho10(X.forl, X.refl, g);
        X.n_refl = (rho >= RHO_CUT || X.refl >= REFL_CUT) ? (uint8_t)(X.n_refl + 1) : 0;
        X.n_idl = X.idl >= IDL_CUT ? (uint8_t)(X.n_idl + 1) : 0;
        if (X.n_refl >= CUT_N) { char b[64]; snprintf_(b, sizeof b, "reflected power: SWR %u.%u (REFL %u FORL %u); added cut-off", swr100(rho) / 100u, swr100(rho) / 10u % 10u, X.refl, X.forl); stop(WHY_PROT, b, 1); return; }
        if (X.n_idl >= CUT_N) { char b[64]; snprintf_(b, sizeof b, "PA current %u.%02u A (IDL %u >= %u); added cut-off", X.idl / 780u, X.idl % 780u * 100u / 780u, X.idl, IDL_CUT); stop(WHY_PROT, b, 1); return; }
    }
    if (mtx_state == 2 && t - X.t_ana >= ANA_MS) {
        unsigned vd0 = X.vd_f, lv0 = X.level;
        X.t_ana = t;
        int got = X.open ? hold_alive(30) : ana_read(30);
        if (got < 0) { stop(WHY_PROT, X.sub_msg, 1); return; }                  /* open sub firmware: it closed the gate, with its reason */
        if (!got) {
            if (++X.n_miss >= ANA_MISS) { stop(WHY_PROT, "sub-CPU silent (no analog report); added cut-off", 1); return; }
        } else {
            char b[64];
            X.n_miss = 0;
            if (X.thml < THML_LO || X.thml > THML_HI) { snprintf_(b, sizeof b, "PA thermistor value %u outside %u..%u (stock rule)", X.thml, THML_LO, THML_HI); stop(WHY_PROT, b, 1); return; }
            if (X.level >= 3) { snprintf_(b, sizeof b, "PA temperature level %u (THML %u; stock rule)", X.level, X.thml); stop(WHY_PROT, b, 1); return; }
            if (X.vd_f != vd0 || X.level != lv0) retune_power();
        }
    }
    /* 08M, own chain: our IF-DSP ends a transmission 1.0 s after the last word 00 (dsp/RADIO_TEST.md 23A refresh rule):
     * the current word 00 again every 200 ms while keyed. A stalled loop (> 1 s) therefore un-keys at the DSP by itself. */
    if (mtx_state == 2 && X.own && t - X.t_w00 >= 200u) {
        uint32_t v;
        X.t_w00 = t;
        if (!(mtx_w00_want >> 24) && (mtx_w00_want & 0x00800000u)) mtx_dsp_word(mtx_w00_want);    /* 08S: the WANTED key word (never a receive word) */
        /* 08R: 23I / 23J end a transmission by themselves when their TX SPORT backs up for 10 ms (TXERR = 1, TXFS low) and stay so
         * until an un-key word. Asked every 200 ms (E0000012 = TXERR << 24 | words dropped): TXERR seen = transmit OFF, said why */
        if (ifd_dbg_raw(0xE0000012u, &v) && (v >> 28) == 0u && (v >> 24 & 1u)) {
            char b[64];
            snprintf_(b, sizeof b, "IF-DSP TXERR: TX SPORT stalled 10 ms (E0000012 %08x)", v);
            stop(WHY_PROT, b, 1); return;
        }
    }
    if (ui_lcd_ok && !ui_hold && ui_page == m_tx_page() && (X.fresh || t - X.t_draw >= 250u)) { X.t_draw = t; draw(); }
}

int m_tx_active(void) { return mtx_state || X.active; }

void m_tx_before_cmd(const char *line)
{
    if (!mtx_state && !X.active) return;
    if (!line[0] || (line[0] == 't' && line[1] == 'x' && (line[2] == ' ' || !line[2]))) return;
    stop(WHY_OTHERCMD, 0, 0);
}

/* ================================================================== LCD page TX */
int m_tx_page(void) { return ui_inputs_page() + 3; }      /* GPS is INPUTS + 1, POWER INPUTS + 2: TX stays outside the NEXT PAGE cycle */
void m_tx_draw(void) { X.fresh = 1; }
static void put(int row, uint16_t fg, const char *fmt, ...)
{
    char b[LCD_COLS + 1]; va_list ap;
    va_start(ap, fmt); vsnprintf_(b, sizeof b, fmt, ap); va_end(ap);
    if (!X.fresh && streq(b, mtx_text[row])) return;
    snprintf_(mtx_text[row], sizeof mtx_text[row], "%s", b);
    lcd_printf(0, 1 + row, fg, C_BLACK, "%s", b);
}
static void bar(int row, int w, uint16_t c)
{
    if (w < 0) w = 0;
    if (w > 480) w = 480;
    lcd_rect(0, 16 * (1 + row) + 2, w, 12, c); lcd_rect(w, 16 * (1 + row) + 2, 480 - w, 12, RGB(40, 40, 40));
}
static void draw(void)
{
    int on = mtx_state == 2, g = BT(band_of(X.hz), 5);
    unsigned mw = on ? po_mw(X.forl, g) : 0u, rho = on ? rho10(X.forl, X.refl, g) : 0u, s = swr100(rho);
    put(0, on ? C_RED : C_GREEN, "TX  %s  %u.%06u MHz  band %d", on ? "ON " : "OFF", X.hz / 1000000u, X.hz % 1000000u, band_of(X.hz));
    put(2, C_WHITE, "power %u %%  POCV %u DRIV %u ICCV %u", X.pct, X.dac[DM][CH_POCV], X.dac[DM][CH_DRIV], X.dac[DM][CH_ICCV]);
    put(3, C_WHITE, "Po %u.%u W  (FORL %u)", (mw + 50u) / 1000u, (mw + 50u) % 1000u / 100u, on ? X.forl : 0u);
    mtx_bar_po = (int)(mw * 460u / 10000u); bar(4, mtx_bar_po, C_GREEN);
    put(5, s >= 300u ? C_RED : C_WHITE, "SWR %u.%u  (REFL %u)", s / 100u, s % 100u / 10u, on ? X.refl : 0u);
    mtx_bar_swr = (int)(rho * 480u / 1023u); bar(6, mtx_bar_swr, s >= 300u ? C_RED : C_YELLOW);
    if (on) put(7, C_WHITE, "Id %u.%02u A  Vd %u.%u V  ALC %u  THML %u", X.idl / 780u, X.idl % 780u * 100u / 780u, X.vdl / 53u, X.vdl % 53u * 10u / 53u, X.alc, X.thml);
    else put(7, C_GREY, "Id -  Vd -  ALC -  THML -");
    if (on) put(9, C_YELLOW, "time %u / %u s", (ms_now() - X.t_on) / 1000u, X.timeout_s);
    else put(9, C_WHITE, "time-out %u s   %s", X.timeout_s, tx_armed ? "armed" : "NOT armed (tx-arm)");
    put(10, C_CYAN, "last off: %s", X.why[0] ? X.why : "-");
    put(12, C_GREY, "console: tx on | off | power N | freq Hz");
    X.fresh = 0;
}

/* ================================================================== console */
static void status(void)
{
    int i = band_of(X.hz), g = BT(i, 5), on = mtx_state == 2;
    if (!X.cal_read) cal_load(0);
    dprintf("tx: state=%s f=%u band=%d g=%d power=%u timeout=%u t=%u.%u cal=%s armed=%d", on ? "ON" : "OFF", X.hz, i, g, X.pct, X.timeout_s,
            on ? (ms_now() - X.t_on) / 1000u : 0u, on ? (ms_now() - X.t_on) % 1000u / 100u : 0u, X.cal_eeprom ? "eeprom" : "defaults", tx_armed);
    dprintf("tx: chain=%s mindrive=%s%s", chain_icom ? "icom (test path)" : "own", X.mindrive ? "on" : "off",
            on && X.own ? " - word 00 refreshed every 200 ms" : "");
    if (on) {
        unsigned mw, rho, s;
        sample(); ana_read(60);
        mw = po_mw(X.forl, g); rho = rho10(X.forl, X.refl, g); s = swr100(rho);
        dprintf("tx: Po=%u.%02u W meter=%u %% FORL=%u REFL=%u SWR=%u.%02u rho=%u", mw / 1000u, mw % 1000u / 10u, po_meter(X.forl, g), X.forl, X.refl, s / 100u, s % 100u, rho);
        dprintf("tx: Id=%u.%02u A IDL=%u Vd=%u.%02u V VDL=%u ALC=%u THML=%u templevel=%u UNLK=%d", X.idl / 780u, X.idl % 780u * 100u / 780u, X.idl,
                X.vdl / 53u, X.vdl % 53u * 100u / 53u, X.vdl, X.alc, X.thml, X.level, unlk());
        dprintf("tx: DAC POCV=%u DRIV=%u ICCV=%u MICBS=%u FIDV=%u DIDV=%u VUT1V=%u VUT2V=%u TRAPV=%u", X.dac[DM][CH_POCV], X.dac[DM][CH_DRIV], X.dac[DM][CH_ICCV],
                X.dac[DM][CH_MICBS], X.dac[DP][CH_FIDV], X.dac[DP][CH_DIDV], X.dac[DP][CH_VUT1V], X.dac[DP][CH_VUT2V], X.dac[DP][CH_TRAPV]);
        dprintf("tx: RF=%02x%02x%02x%02x%02x PA0=%02x HF_VU=%s LPF=%02x HTX=%s RXS=%d VRXS=%d URXS=%d SCTXS=%d RESL=%d", X.rf[0], X.rf[1], X.rf[2], X.rf[3], X.rf[4], X.pa[0],
                (BT(i, 9) & 0x10u) ? "HF" : "VU", BT(i, 8), (BT(i, 9) & 0x08u) ? "TX" : "none", (REG16(GPIO_P(3)) & B_RXS) != 0, (REG16(GPIO_P(3)) & B_VRXS) != 0,
                (REG16(GPIO_P(3)) & B_URXS) != 0, (REG16(GPIO_P(4)) & B_SCTXS) != 0, (REG16(GPIO_P(10)) & B_RESL) != 0);
    }
    dprintf("tx: last off: %s", X.why[0] ? X.why : "-");
}

static void calc(uint32_t hz, unsigned pct)
{
    int i = band_of(hz);
    uint8_t rx[5], tx[5], prx = frames(i, 0, rx), ptx = frames(i, 1, tx), f[13];
    struct vals v, r;
    char s[32]; int n = 0;
    if (!X.cal_read) cal_load(0);
    values(hz, pct, 1023, 0, 1, &v); values(hz, pct, 1023, 0, 0, &r);
    f_freq(f, hz, 1);
    for (int k = 0; k < 13; k++) n += snprintf_(s + n, (int)sizeof s - n, "%02x", f[k]);
    dprintf("calc: f=%u band=%d g=%d  (%s; supply taken as full; nothing is driven)", hz, i, BT(i, 5), X.cal_eeprom ? "calibration from the EEPROM" : "stock default calibration");
    dprintf("calc: RFrx=%02x%02x%02x%02x%02x RFtx=%02x%02x%02x%02x%02x PArx=%02x PAtx=%02x lpf=%02x hfvu=%d htx=%d vrxs=%d urxs=%d", rx[0], rx[1], rx[2], rx[3], rx[4],
            tx[0], tx[1], tx[2], tx[3], tx[4], prx, ptx, BT(i, 8), (BT(i, 9) >> 4) & 1, (BT(i, 9) >> 3) & 1, (BT(i, 9) >> 1) & 1, BT(i, 9) & 1);
    dprintf("calc: POCV=%u DRIV=%u ICCV=%u FIDV=%u DIDV=%u VUT1Vrx=%u VUT2Vrx=%u TRAPV=%u", v.pocv, v.driv, v.iccv, v.fidv, v.didv, r.vut1, r.vut2, v.trapv);
    dprintf("calc: sub=fc0d%02xfe,%s,fc0206fe", f_pll(hz), s);
}

static char *word(char **p)
{
    char *s = *p, *e;
    while (*s == ' ') s++;
    for (e = s; *e && *e != ' '; e++) { }
    if (*e) *e++ = 0;
    *p = e;
    return s;
}

void m_tx_cmd(char *arg)
{
    char *sub, *a1, *a2;
    uint32_t v = 0, v2 = 0;
    {   /* 08U: `tx tone on|off` = the IF-DSP's internal test tone (23M / 23N); `tx tone <Hz>` stays m_txmod's CPU tone source */
        const char *p = arg, *q;
        while (*p == ' ') p++;
        if (p[0] == 't' && p[1] == 'o' && p[2] == 'n' && p[3] == 'e' && p[4] == ' ') {
            for (q = p + 5; *q == ' '; q++) { }
            if (streq(q, "on") || streq(q, "off")) { m_tx_dsp_tone(streq(q, "on")); return; }
        }
    }
    if (m_txmod_cmd(arg)) return;                            /* tx mode | mic | tone | two | wav | micgain | moni | ctcss | cw | key | mod */
    sub = word(&arg); a1 = word(&arg); a2 = word(&arg);
    if (streq(sub, "on")) {
        if (!tx_armed) dprintf("refused: transmit is not armed; type: tx-arm " TX_PHRASE);
        else if (mtx_state) dprintf("tx: already on (f=%u, %u s of %u)", X.hz, (ms_now() - X.t_on) / 1000u, X.timeout_s);
        else start();
    } else if (streq(sub, "off")) {
        if (!mtx_state && !X.active) dprintf("tx: already off");
        else stop(WHY_CMD, 0, 0);
    } else if (streq(sub, "peek")) {                         /* 08P: our IF-DSP's state while keyed (main/drivers/ifdsp.c ifd_report: raw polls -
                                                              * class 2 = transmitting - and debug words, E000000d SPCTL2 030189f1 = TX SPORT on) */
        if (!X.dsp) { dprintf("tx peek: the IF-DSP is not up (tx on first; tx timeout 10 gives time)"); return; }
        dprintf("tx peek: state %d, word 00 taken last %08x, wanted %08x", mtx_state, mtx_w00, mtx_w00_want);
        {   uint32_t n = mtx_w00_n, i0 = n > MTX_W00_LOG ? n - MTX_W00_LOG : 0, t0 = mtx_w00_log[i0 % MTX_W00_LOG].t, nok = 0;
            for (uint32_t i = i0; i < n; i++) if (mtx_w00_log[i % MTX_W00_LOG].r) nok++;
            dprintf("tx peek: word-00 log since key-up: %u words, %u NOT taken; the last %u:", n, nok, n - i0);
            for (uint32_t i = i0; i < n; i++) {
                const struct mtx_w00_ev *e = &mtx_w00_log[i % MTX_W00_LOG];
                dprintf("tx peek:   +%5u ms  %08x  %s", e->t - t0, e->w, e->r == 0 ? "taken" : e->r == -1 ? "NOT taken: HSK0 busy" : e->r == -3 ? "BLOCKED: receive word while keyed" : "NOT taken: RSPI3");
            }
        }
        ifd_report(dprintf);
        {   uint32_t dv;
            if (ifd_dbg_raw(0xE0000012u, &dv)) dprintf("ifdsp peek: E0000012 -> %08x  TXERR %u, TX words dropped %u (23I / 23J)", dv, (unsigned)(dv >> 24) & 1u, (unsigned)(dv & 0xFFFFFFu));
            else dprintf("ifdsp peek: E0000012 -> no reply  TXERR << 24 | TX words dropped (23I / 23J)");
        }
        {   /* 08T: 23K's key-time words E0000013..1B (dsp/RADIO_TEST.md 23K), sampled while keyed */
            static const char *const kn[9] = { "SPCTL2 right after the key's enable write (want ..4189F1)", "SPCTL2 1 ms later (DXS_A in bits 31..30)",
                "words written to TXSP2A in the first 1 ms (~96 if A shifts)", "words written since the key", "SRU_CLK0 at the key (want 06318C63)",
                "SRU_FS0 at the key", "SRU_PIN0 at the key (want 04C61794)", "SRU_PBEN0 at the key", "largest backlog << 16 | frames without progress" };
            uint32_t kv;
            for (unsigned k = 0; k < 9; k++) {
                if (ifd_dbg_raw(0xE0000013u + k, &kv)) dprintf("ifdsp peek: E00000%02x -> %08x  %s", 0x13u + k, kv, kn[k]);
                else dprintf("ifdsp peek: E00000%02x -> no reply  %s", 0x13u + k, kn[k]);
                if (mtx_state == 2 && (k & 3u) == 3u && (mtx_w00_want & 0x00800000u)) mtx_dsp_word(mtx_w00_want);   /* (the key word in between) */
            }
        }
        {   /* 08U: 23M's microphone-path words E000001C..22 and the codec log E0000023..49 (dsp/RADIO_TEST.md 23M) */
            static const char *const mn[7] = { "largest |IN_MIC| since the key", "largest |IN_MIC| since power-up", "words read from RXSP3B since power-up (~96000/s)",
                "SPCTL3 now (want ..4189F1; 28..27 DXS_B, 26 DERR_B)", "SRU_DAT1 (want 05012189)", "SRU_PBEN3 (want 0101F79B)", "codec register writes logged (39 = both complete)" };
            uint32_t mv;
            for (unsigned k = 0; k < 7; k++) {
                if (!ifd_dbg_raw(0xE000001Cu + k, &mv)) dprintf("ifdsp peek: E00000%02x -> no reply  %s", 0x1Cu + k, mn[k]);
                else if (k < 2) {
                    union { uint32_t u; float f; } c; c.u = mv;
                    float f = c.f < 0 ? -c.f : c.f; unsigned ip = (unsigned)f, fp = (unsigned)((f - (float)ip) * 1000000.0f);
                    dprintf("ifdsp peek: E00000%02x -> %08x = %u.%06u  %s", 0x1Cu + k, mv, ip, fp, mn[k]);
                } else dprintf("ifdsp peek: E00000%02x -> %08x  %s", 0x1Cu + k, mv, mn[k]);
                if (mtx_state == 2 && (k & 3u) == 3u && (mtx_w00_want & 0x00800000u)) mtx_dsp_word(mtx_w00_want);
            }
            for (unsigned n = 0; n < 39; n++) {
                if (!ifd_dbg_raw(0xE0000023u + n, &mv)) dprintf("ifdsp peek: codec log %2u (E00000%02x): no reply", n, 0x23u + n);
                else {   /* 08V: the TWI result raw (low 16 bits): bit 8 = the wait ran out, bit 4 = done, bit 5 = error, other bits as read */
                    unsigned res = mv & 0xFFFFu;
                    dprintf("ifdsp peek: codec log %2u %s: reg %02x = %02x  result %04x%s%s%s", n, n < 15 ? "codec 1" : "IC251  ", (unsigned)(mv >> 24), (unsigned)(mv >> 16) & 0xFFu,
                            res, res & 0x100u ? " WAIT-RAN-OUT" : "", res & 0x10u ? " done" : "", res & 0x20u ? " ERROR" : "");
                }
                if (mtx_state == 2 && (n & 3u) == 3u && (mtx_w00_want & 0x00800000u)) mtx_dsp_word(mtx_w00_want);
            }
            {   /* 08V: 23O's SPORT3 A words */
                static const char *const on[3] = { "SPORT3 A words drained", "SPCTL3 1 ms after the key", "SPCTL3 bits 31..26 ORed over all frames" };
                for (unsigned k = 0; k < 3; k++) {
                    if (ifd_dbg_raw(0xE000004Bu + k, &mv)) dprintf("ifdsp peek: E00000%02x -> %08x  %s", 0x4Bu + k, mv, on[k]);
                    else dprintf("ifdsp peek: E00000%02x -> no reply  %s", 0x4Bu + k, on[k]);
                }
            }
        }
        if (mtx_state == 2 && (mtx_w00_want & 0x00800000u)) mtx_dsp_word(mtx_w00_want);    /* 08S: the key word again at once after sampling */
    } else if (streq(sub, "power")) {
        if (parse_u32(a1, &v) != 0 || v > 100u) { dprintf("refused: usage: tx power <0..100> (percent, ICOM's RF POWER setting)"); return; }
        X.pct = (uint8_t)v; X.fresh = 1;
        if (mtx_state == 2) retune_power();
        dprintf("tx: power=%u %%%s", X.pct, mtx_state == 2 ? " (POCV / DRIV updated)" : "");
    } else if (streq(sub, "freq")) {
        uint32_t rx = mif_freq();                            /* rule (M_TX.md 14): while the receiver is on, transmit follows its frequency */
        if (!a1[0]) {
            if (rx) dprintf("tx: f=%u band=%d - the receiver's frequency: the receiver is on and transmit follows it (ifdsp freq <Hz> moves both)", rx, band_of(rx));
            else dprintf("tx: f=%u band=%d (stored value; no receiver is on)", X.hz, band_of(X.hz));
            return;
        }
        if (parse_u32(a1, &v) != 0 || v < F_MIN || v > F_MAX) { dprintf("refused: usage: tx freq [<Hz>] (%u..%u)", F_MIN, F_MAX); return; }
        if (mtx_state) { dprintf("refused: transmitting; tx off first"); return; }
        if (rx && v != rx) { dprintf("refused: the receiver is on at %u Hz and transmit follows it; type: ifdsp freq %u (moves both) or ifdsp off first", rx, v); return; }
        X.hz = v; X.fresh = 1;
        dprintf("tx: f=%u band=%d", X.hz, band_of(X.hz));
    } else if (streq(sub, "timeout")) {
        if (parse_u32(a1, &v) != 0 || v < 1u || v > 600u) { dprintf("refused: usage: tx timeout <1..600> (seconds)"); return; }
        X.timeout_s = v; X.fresh = 1;
        dprintf("tx: timeout=%u s", X.timeout_s);
    } else if (streq(sub, "chain")) {                        /* 08M: own (default, the owner's rule) | icom (stock sequence, emulation tests) */
        if (a1[0]) {
            if (mtx_state || X.active) { dprintf("refused: transmitting; tx off first"); return; }
#ifdef ICOM_CODE
            if (streq(a1, "own")) chain_icom = 0;
            else if (streq(a1, "icom")) chain_icom = 1;
            else { dprintf("refused: usage: tx chain [own|icom]"); return; }
#else
            if (!streq(a1, "own")) { dprintf("refused: usage: tx chain [own] - the own chain is the only one in this image (no ICOM code)"); return; }
#endif
        }
        {
            char pr[40]; int ok = mb_tx_pair(pr, sizeof pr);
            dprintf("tx: chain %s%s; sources now: %s", chain_icom ? "ICOM (test path, not stored)" : "own (allow-listed TX pairs only: OWN18T + 23O, 23M, 23K)",
                    chain_icom ? "" : ", ICOM's images refused", ok ? pr : "not an allow-listed TX pair");
        }
    } else if (streq(sub, "mindrive")) {                     /* 08M: minimum drive for the DAC-order test */
        if (a1[0]) {
            if (streq(a1, "on")) X.mindrive = 1;
            else if (streq(a1, "off")) X.mindrive = 0;
            else { dprintf("refused: usage: tx mindrive [on|off]"); return; }
            X.fresh = 1;
            if (mtx_state == 2) retune_power();
        }
        dprintf("tx: mindrive %s: lowest RF power step (power 0 for DRIV / POCV)%s", X.mindrive ? "ON" : "off",
                carrier_level_ok() ? " + IF-DSP carrier -32 dB (7E 05 00 20)" : "; the IF-DSP does not report the carrier-level word 7E 05: no DSP part (needs 23G / 23H / 23I / 23J)");
    } else if (streq(sub, "status")) status();
    else if (streq(sub, "calc")) {
        if (parse_u32(a1, &v) != 0 || v < F_MIN || v > F_MAX || parse_u32(a2, &v2) != 0 || v2 > 100u) { dprintf("refused: usage: tx calc <Hz> <percent>"); return; }
        calc(v, v2);
    } else if (streq(sub, "cal")) {
        if (mtx_state) { dprintf("refused: transmitting; tx off first"); return; }
        cal_load(1);
    } else if (streq(sub, "page")) { ui_page = m_tx_page(); X.fresh = 1; ui_redraw(); }
    else dprintf("usage: tx on | off | power <0..100> | freq [<Hz>] | timeout <s> | status | calc <Hz> <percent> | cal | page | chain [own|icom] | mindrive [on|off] | mode | mic | tone | two | wav | micgain | moni | ctcss | cw | key | mod (M_TXMOD.md)");
}
