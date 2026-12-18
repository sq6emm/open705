/*
 * AKM AK4951EN codec model and the IC-705's two codecs on the IF-DSP.
 *
 * Source: AK4951 datasheet 014008541-E-01 (2015/09), cited as [AK p.N]; board wiring: IC-705
 * service manual p.81 (MAIN UNIT 2/8), cited as [SM]; [G] marks a choice the datasheet leaves
 * open. docs/research/ak4951.md has the board map and the list of what is modelled.
 *
 * Signal path per frame (1/fs; fs = 48 kHz from the FPGA's FRM, [AK p.44 Figure 36]):
 *   analog pin -> input selector (INL/INR, Table 23) -> MIC-Amp (MGAIN, Table 24) -> ADC
 *   (0 dBFS = 0.9 x 2.3 Vpp at 0 dB, p.15 note 13; clipped at full scale) -> HPF1 (HPFAD/HPFC,
 *   Table 28) -> [ADCPF] programmable filter block (PMPFIL): MIC sensitivity (MGR, Rch), HPF2,
 *   LPF, FIL3, EQ0 + gain, 4-band EQ2-5 with EQnG gains, ALC / IVOL, EQ1 -> SDTO (PFSDO) and
 *   PFVOL -> DAC input select (PFDAC) -> mono/stereo (MONO) -> DVOL / SMUTE -> DAC -> headphone
 *   amp (PMHPL/R), speaker amp (LOSEL = 0: (L+R)/2, SPKG) or stereo line out (LOSEL = 1, LVCM).
 * Group delays 17/fs (ADC), 29/fs (DAC), +4/fs through the programmable filters [AK p.19].
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "ak4951.h"
#include "sharc_iop.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* ---- board constants ---- */
#define AK_BOARD_MCKI   12288000    /* MCKI = MCLK from the FPGA [SM; sharc_chip_status.md 1] */
#define AK_BOARD_FS     48000       /* LRCK = FRM */
#define AK_BOARD_BICK   64          /* BICK = BCLK, 64 fs (two 32-bit SPORT slots) */
#define AK_SVDD         3.3         /* SVDD = AVDD = 3R3V [SM] */

/* ---- datasheet constants ---- */
#define AK_ADC_FS_V     AK4951_ADC_FS_V
#define AK_HP_FS_V      0.80        /* HPL/HPR at 0 dBFS: 1.60 Vpp [AK p.16] */
#define AK_HP_CLIP_V    1.8         /* [G: DVDD / VEE rails, 1.8 V] */
#define AK_LO_FS_V      AK4951_LO_FS_V
#define AK_SPK_CLIP_V   2.0         /* SPP-SPN kept under 4.0 Vpp at SVDD 3.3 V [AK p.66 note 44] */
#define AK_GD_ADC       17          /* group delays in 1/fs [AK p.19] */
#define AK_GD_DAC       29
#define AK_GD_PF        4

#define MS(x)           ((int64_t)((x) * AK_BOARD_FS / 1000.0 + 0.5))

/* programmable filter stages enabled */
enum {
    AKPF_MGR = 1, AKPF_HPF2 = 2, AKPF_LPF = 4, AKPF_FIL3 = 8, AKPF_EQ0 = 16, AKPF_GN = 32,
    AKPF_EQ25 = 64, AKPF_EQ1 = 128,
};

/* default register values [AK p.79-92 "Default" rows] */
static const uint8_t ak_def[AK_NREG] = {
    [0x02] = 0x06, [0x04] = 0x44, [0x05] = 0x52, [0x06] = 0x0B, [0x07] = 0x14, [0x0A] = 0x60,
    [0x0C] = 0xE1, [0x0D] = 0xE1, [0x0E] = 0xE1, [0x10] = 0x80, [0x11] = 0x80, [0x13] = 0x18,
    [0x14] = 0x18, [0x1A] = 0x0C, [0x1B] = 0x01, [0x1D] = 0x03, [0x1E] = 0xB0, [0x1F] = 0x1F,
    [0x20] = 0x9F, [0x21] = 0x20, [0x31] = 0xC1,
};

/* writable bits: the R/W rows of the register definitions [AK p.79-92]; 0FH (VOL), 10H
 * (reserved, fixed 80H) and 31H (device information) are read only */
static const uint8_t ak_wmask[AK_NREG] = {
    0xE7, 0xBF, 0xFF, 0xDF, 0xEF, 0xFF, 0xCF, 0xB4, 0xBB, 0xF3, 0x7F, 0xFF, 0xFF, 0xFF, 0xFF, 0x00,
    0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0x1E, 0xFF, 0xFF, 0xFF, 0xFF, 0x3F, 0x07, 0xF3, 0x3F, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0x1F, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
};

/* volume tables: IVOL / ALC level in 0.375 dB steps (-193 = mute, -192 = -72 dB .. +96 =
 * +36 dB) [AK Table 46], DVOL code 00H (+12 dB) .. CBH (-89.5 dB), CCH mute [AK Table 51] */
#define IV_MUTE (-193)
#define IV_MAX  96
static double ak_ivg[IV_MAX - IV_MUTE + 1];
static double ak_dvg[0xCD];
static bool ak_tables;

static void ak_make_tables(void)
{
    if (ak_tables) {
        return;
    }
    for (int l = IV_MUTE; l <= IV_MAX; l++) {
        ak_ivg[l - IV_MUTE] = l == IV_MUTE ? 0.0 : pow(10, l * 0.375 / 20);
    }
    for (int c = 0; c <= 0xCC; c++) {
        ak_dvg[c] = c == 0xCC ? 0.0 : pow(10, (0x18 - c) * 0.5 / 20);
    }
    ak_tables = true;
}

static void ak_log(AK4951 *a, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void ak_log(AK4951 *a, const char *fmt, ...)
{
    char buf[200];
    int n;
    va_list ap;
    if (!a->log) {
        return;
    }
    n = snprintf(buf, sizeof(buf), "codec %s: ", a->name);
    va_start(ap, fmt);
    vsnprintf(buf + n, sizeof(buf) - n, fmt, ap);
    va_end(ap);
    a->log(a->opaque, buf);
}

#define R(x) (a->reg[(x)])

/* ---- filter helpers ---- */

static inline double f1(const AkC1 *c, AkS1 *s, double x)
{
    double y = c->a0 * x + c->a1 * s->x1 - c->b1 * s->y1;
    s->x1 = x;
    s->y1 = y;
    return y;
}

static inline double f2(const AkC2 *c, AkS2 *s, double x)
{
    double w = c->a * (x - s->x2) + c->b * s->w1 + c->c * s->w2;
    s->x2 = s->x1;
    s->x1 = x;
    s->w2 = s->w1;
    s->w1 = w;
    return w;
}

static inline double sat(double x)
{
    return x > 0.99999988 ? 0.99999988 : x < -1.0 ? -1.0 : x;
}

/* coefficient registers: X = real x 2^13, two's complement, MSB = sign [AK p.52 note 40] */
static double c14(const AK4951 *a, int lo)
{
    int v = a->reg[lo] | ((a->reg[lo + 1] & 0x3F) << 8);
    return (v >= 0x2000 ? v - 0x4000 : v) / 8192.0;
}

static double c16(const AK4951 *a, int lo)
{
    return (int16_t)(a->reg[lo] | (a->reg[lo + 1] << 8)) / 8192.0;
}

/* first-order bilinear HPF / zero-pole section in the datasheet's form [AK p.48, p.50] */
static AkC1 hpf_coef(double fc_fs)
{
    double t = 1.0 / tan(M_PI * fc_fs), d = 1.0 + t;
    AkC1 c = { t / d, -t / d, (1.0 - t) / d };
    return c;
}

static AkC1 eq0_coef(double k_db, double fc1_fs, double fc2_fs)
{
    double t1 = 1.0 / tan(M_PI * fc1_fs), t2 = 1.0 / tan(M_PI * fc2_fs), g = pow(10, k_db / 20);
    AkC1 c = { g * (1.0 + t2) / (1.0 + t1), g * (1.0 - t2) / (1.0 + t1), (1.0 - t1) / (1.0 + t1) };
    return c;
}

/* ---- clocks [AK p.29-35] ---- */

static bool ak_clock_ok(AK4951 *a, int64_t *lock)
{
    /* sampling frequency per FS3-0: EXT mode / PLL with MCKI [Table 7, 13], PLL with BICK
     * [Table 9]; 0 = N/A */
    static const int fs_ext[16] = { 8000, 12000, 16000, 0, 0, 11025, 0, 22050, 0, 24000, 32000,
                                    48000, 0, 0, 0, 44100 };
    static const int fs_bick[16] = { 8000, 12000, 11025, 0, 0, 16000, 24000, 22050, 44100, 0,
                                     32000, 48000, 0, 0, 0, 0 };
    bool pll = R(0x01) & 4, ms = R(0x01) & 8;
    int fsc = R(0x06) & 15, cm = R(0x06) >> 6, pllm = R(0x05) >> 4;
    *lock = 0;
    if (ms) {
        /* master mode: the codec would drive LRCK / BICK, which the FPGA drives too (BCLK / FRM
         * through R258 / R259 [SM]): no valid frame [G] */
        return false;
    }
    if (!pll) {
        /* EXT slave: MCKI = 256/384/512/1024 fs [Table 12], fs from FS3-0 [Table 13] */
        static const int ratio[4] = { 256, 384, 512, 1024 };
        int fs = fs_ext[fsc];
        return fs == AK_BOARD_FS && AK_BOARD_MCKI == ratio[cm] * fs && !(cm == 3 && fs > 24000) &&
               AK_BOARD_BICK >= 32;
    }
    /* PLL slave: the reference is BICK (PLL3-0 = 0010 32 fs / 0011 64 fs); MCKI references
     * belong to PLL master mode [Table 3, Table 6]; lock time 2 ms [Table 6] */
    *lock = MS(2.0);
    return ((pllm == 2 && AK_BOARD_BICK == 32) || (pllm == 3 && AK_BOARD_BICK == 64)) &&
           fs_bick[fsc] == AK_BOARD_FS;
}

/* ---- registers -> derived parameters ---- */

static int iv_level(int code)
{
    return code <= 4 ? IV_MUTE : (code > 0xF1 ? 0xF1 : code) - 0x91;   /* [Table 46] */
}

static void ak_derive(AK4951 *a)
{
    static const double mgain_db[11] = { 0, 3, 6, 9, 12, 15, 18, 21, 24, 27, 30 };
    static const double hpf1_fc[4] = { 3.7, 14.8, 118.4, 236.8 };       /* @48 kHz [Table 28] */
    static const int in_l[4] = { AK_LIN1, AK_LIN2, AK_LIN3, -1 };
    static const int in_r[4] = { AK_RIN1, AK_RIN2, AK_RIN3, -1 };
    static const double lmth[8][2] = { { -2.5, -4.1 }, { -2.5, -3.3 }, { -4.1, -6.0 },
                                       { -4.1, -5.0 }, { -6.0, -8.5 }, { -6.0, -7.2 },
                                       { -8.5, -12.0 }, { -8.5, -10.1 } };   /* [Table 36] */
    static const double rg_step[8] = { 0.00424, 0.00212, 0.00106, 0.00106, 0.00106, 0.00106,
                                       0.00106, 0.00106 };                /* [Table 39] */
    static const int rg_div[8] = { 1, 1, 1, 2, 4, 8, 16, 32 };
    static const double rf_step[4] = { 0.0032, 0.0042, 0.0064, 0.0127 };   /* [Table 41] */
    static const int wtm[4] = { 128, 256, 512, 1024 };                      /* [Table 38] */
    static const double pfvol[4] = { 1.0, 0.501187, 0.251189, 0.125893 };  /* [Table 48] */
    static const int eqt[4] = { 256, 2048, 8192, 16384 };                   /* [Table 34] */
    int64_t lock;
    int mg = (R(0x02) & 7) | ((R(0x02) >> 3) & 8);
    a->mg = mg <= 10 ? pow(10, mgain_db[mg] / 20) / AK_ADC_FS_V : 0.0;
    /* INL1-0 / INR1-0 [Table 23]; RIN3 shares the BEEP pin: not selectable with PMBP = 1 */
    a->insel[0] = in_l[(R(0x03) >> 2) & 3];
    a->insel[1] = in_r[R(0x03) & 3];
    if (a->insel[1] == AK_RIN3 && (R(0x00) & 0x20)) {
        a->insel[1] = -1;
    }
    a->dmic = R(0x08) & 1;
    if (a->dmic) {
        a->adc_on[0] = R(0x08) & 0x10;      /* PMDML / PMDMR [Table 22] */
        a->adc_on[1] = R(0x08) & 0x20;
    } else {
        a->adc_on[0] = R(0x00) & 1;         /* PMADL / PMADR [Table 21] */
        a->adc_on[1] = R(0x00) & 2;
    }
    a->hpf1 = hpf_coef(hpf1_fc[(R(0x1B) >> 1) & 3] / 48000.0);
    a->clk_ok = ak_clock_ok(a, &lock);

    /* programmable filters [AK p.46-53] */
    a->pf = 0;
    a->mgr = R(0x11) / 128.0;                       /* [Table 29] */
    if (R(0x11) != 0x80) a->pf |= AKPF_MGR;
    if (R(0x1C) & 1) {
        a->pf |= AKPF_HPF2;
        a->hpf2 = (AkC1){ c14(a, 0x1E), -c14(a, 0x1E), c14(a, 0x20) };
    }
    if (R(0x1C) & 2) {
        a->pf |= AKPF_LPF;
        a->lpf = (AkC1){ c14(a, 0x22), c14(a, 0x22), c14(a, 0x24) };
    }
    if (R(0x1C) & 0x10) {
        double fa = c14(a, 0x26);
        a->pf |= AKPF_FIL3;
        a->fil3 = (AkC1){ fa, (R(0x27) & 0x80) ? fa : -fa, c14(a, 0x28) };   /* F3AS: LPF / HPF */
    }
    if (R(0x1C) & 0x20) {
        a->pf |= AKPF_EQ0;
        a->eq0 = (AkC1){ c16(a, 0x2A), c16(a, 0x2E), c14(a, 0x2C) };
    }
    a->gn = (R(0x1C) & 0x80) ? 15.848932 : (R(0x1C) & 0x40) ? 3.981072 : 1.0;   /* [Table 32] */
    if (a->gn != 1.0) a->pf |= AKPF_GN;
    for (int n = 1; n <= 5; n++) {
        int base = n == 1 ? 0x32 : 0x38 + 6 * (n - 2);
        if (R(0x30) & (1 << (n - 1))) {
            a->pf |= n == 1 ? AKPF_EQ1 : AKPF_EQ25;
        }
        a->eq[n] = (AkC2){ c16(a, base), c16(a, base + 2), c16(a, base + 4) };
        if (n >= 2) {
            int g = R(0x16 + n - 2) >> 2, t = R(0x16 + n - 2) & 3;
            bool common = R(0x15) & (1 << (n - 1)); /* EQCn = 15H bit n-1 [AK p.87, Figure 42] */
            /* EQG_DATA = 4 x code + 3 (code >= 1), 0 = mute; gain = EQG_DATA / 256 [Table 33] */
            a->eqg_t[n] = common ? (g ? (4 * g + 3) / 256.0 : 0.0) : 1.0;
            a->eqg_rate[n] = (255.0 / 256.0) / eqt[t];
            if (!common) {
                a->eqg[n] = 1.0;                    /* the path change acts at once [AK p.53] */
            }
        }
    }
    a->pfvol = pfvol[(R(0x1D) >> 4) & 3];

    /* volumes */
    a->iv_tgt[0] = iv_level(R(0x0D));
    a->iv_tgt[1] = iv_level((R(0x07) & 4) ? R(0x0D) : R(0x0E));   /* IVOLC */
    a->iv_div = (R(0x0A) & 0x40) ? 4 : 1;                          /* IVTM: 944 / 236 fs [Table 47] */
    for (int c = 0; c < 2; c++) {
        int code = c && !(R(0x07) & 0x10) ? R(0x14) : R(0x13);     /* DVOLC */
        a->dv_tgt[c] = (R(0x07) & 0x20) || code >= 0xCC ? 0xCC : code;   /* SMUTE */
    }
    a->dv_div = (R(0x09) & 1) ? 1 : 4;                             /* DVTM: 204 / 816 fs [Table 52] */

    /* ALC [AK p.54-59] */
    {
        int l = R(0x0B) & 3, l2 = (R(0x0B) >> 6) & 1, rg = (R(0x0B) >> 2) & 7;
        static const double eqfc[4] = { 12000, 24000, 48000, 0 };   /* [Table 35] */
        int ef = (R(0x0A) >> 4) & 3;
        a->lim_lvl = pow(10, lmth[l | (l2 << 2)][0] / 20);
        a->rst_lvl = pow(10, lmth[l | (l2 << 2)][1] / 20);
        a->wtm = wtm[(R(0x0A) >> 2) & 3];
        a->rg_step = rg_step[rg];
        a->rg_div = rg_div[rg];
        a->rf_step = rf_step[R(0x0A) & 3];
        a->fr_div = (R(0x09) & 0x20) ? 16 : 4;                     /* FRATT [Table 42] */
        a->ref_db = iv_level(R(0x0C)) * 0.375;                     /* [Table 40] */
        if (R(0x0C) <= 4) a->ref_db = -72.0;
        /* ALCEQ: first-order zero-pole HPF, pole 150 Hz, zero 100 Hz at the top fs of the range
         * (-3.5 dB below) [Table 35, Figure 44]; N/A (11): no EQ in the detection [G] */
        if (eqfc[ef] > 0) {
            double s = 48000.0 / eqfc[ef];
            a->alceq = eq0_coef(20 * log10(100.0 / 150.0), 150.0 * s / 48000.0, 100.0 * s / 48000.0);
        } else {
            a->alceq = (AkC1){ 1, 0, 0 };
        }
    }
}

static void ak_reset_state(AK4951 *a)
{
    memset(&a->s_hpf1, 0, (char *)(a + 1) - (char *)&a->s_hpf1);    /* signal state to the end */
    a->alc = false;
    a->alc_att = a->alc_wait = a->alc_rdiv = a->alc_fdiv = 0;
    a->alc_fast = false;
    for (int n = 0; n < 6; n++) {
        a->eqg[n] = 1.0;
    }
}

static void ak_power_on_regs(AK4951 *a)
{
    memcpy(a->reg, ak_def, sizeof(a->reg));
    a->ptr = 0;
    ak_reset_state(a);
    a->t_clk = a->t_vcom = a->t_adc = a->t_dac = a->t_hp[0] = a->t_hp[1] = 0;
    ak_derive(a);
    for (int c = 0; c < 2; c++) {
        a->iv_cur[c] = a->iv_tgt[c];
        a->dv_cur[c] = a->dv_tgt[c];
        a->iv_cnt[c] = a->dv_cnt[c] = 0;
    }
    a->alc_db = a->iv_cur[0] * 0.375;
    a->alc_g = ak_ivg[a->iv_cur[0] - IV_MUTE];
}

void ak4951_init(AK4951 *a, const char *name)
{
    ak_make_tables();
    memset(a, 0, sizeof(*a));
    snprintf(a->name, sizeof(a->name), "%s", name);
    ak_power_on_regs(a);
    /* power-up: the part must see PDN = L, and leaves reset on the first I2C command after
     * PDN = H [AK p.36]; the board's PDN lines are high while the DSP's AMI pins are inputs
     * [G: pull-ups, sharc.c straps], so the codec waits for the dummy command */
    a->pdn = true;
    a->state = AK_DUMMY;
}

void ak4951_set_pdn(AK4951 *a, bool level)
{
    if (level == a->pdn) {
        return;
    }
    a->pdn = level;
    if (!level) {
        /* PDN = L: power-down, all registers to their defaults [AK p.78 note 49, p.36] */
        ak_power_on_regs(a);
        a->state = AK_RESET;
        ak_log(a, "PDN low: reset");
    } else if (a->state == AK_RESET) {
        a->state = AK_DUMMY;
        ak_log(a, "PDN high: waiting for the dummy command");
    }
}

uint8_t ak4951_read(AK4951 *a, int reg)
{
    if (reg >= AK_NREG) {
        return 0;
    }
    if (reg == 0x0F) {
        /* VOL7-0: the current volume in 0.75 dB steps [Table 43]; manual mode: IVOL Lch [G] */
        double db = a->alc ? a->alc_db : a->iv_cur[0] * 0.375;
        if (!a->alc && a->iv_cur[0] == IV_MUTE) return 0x00;
        if (db >= 36.0) return 0xFF;
        if (db < -53.25) return db < -72.0 ? 0x00 : 0x10;
        return (uint8_t)(0xA0 + 2 * (int)floor(db / 0.75));
    }
    return a->reg[reg];
}

static void ak_write(AK4951 *a, int r, uint8_t v)
{
    uint8_t old = a->reg[r], nv = (old & ~ak_wmask[r]) | (v & ak_wmask[r]);
    a->writes++;
    a->reg[r] = nv;
    ak_log(a, "reg %02x = %02x%s", r, v, nv != v ? " (read-only bits ignored)" : "");
    if (r == 0x00) {
        if ((nv & 0x40) && !(old & 0x40)) {
            a->t_vcom = a->now + MS(2.0);           /* VCOM / regulator: 2.0 ms max [AK p.97] */
        }
        if (!(R(0x08) & 1) && (nv & 3) && !(old & 3)) {
            /* ADC initialisation cycle when one of PMADL / PMADR rises from both 0 [AK p.37] */
            static const int adrst[4] = { 1059, 267, 531, 135 };   /* [Table 19] */
            a->t_adc = a->now + adrst[R(0x09) >> 6];
            memset(a->s_hpf1, 0, sizeof(a->s_hpf1));
        }
        if ((nv & 4) && !(old & 4)) {
            a->t_dac = a->now + 2;                  /* DAC initialisation 2/fs [AK p.37] */
        }
        if ((nv & 0x80) && !(old & 0x80)) {
            /* PMPFIL up: IVOL starts at the written value, filters from rest [AK p.60, p.48] */
            memset(a->s_hpf2, 0, (char *)&a->dpos - (char *)a->s_hpf2);
            a->iv_cur[0] = iv_level(R(0x0D));
            a->iv_cur[1] = iv_level((R(0x07) & 4) ? R(0x0D) : R(0x0E));
        }
    } else if (r == 0x01) {
        for (int c = 0; c < 2; c++) {
            if ((nv & (0x10 << c)) && !(old & (0x10 << c))) {
                a->t_hp[c] = a->now + MS(34.2);     /* HP amp + charge pump: 34.2 ms [AK p.65] */
            }
        }
    } else if (r == 0x08) {
        if ((nv & 1) && (nv & 0x30) && !(old & 0x30)) {
            static const int adrst[4] = { 1059, 267, 531, 135 };
            a->t_adc = a->now + adrst[R(0x09) >> 6];   /* digital mic: same cycle [AK p.37] */
        }
    } else if (r == 0x0B) {
        if ((nv & 0x20) && !(old & 0x20)) {
            /* ALC starts from the IVOL value [AK p.100 (12)] */
            a->alc = true;
            a->alc_db = a->iv_cur[0] * 0.375;
            a->alc_g = ak_ivg[a->iv_cur[0] - IV_MUTE];
            a->alc_att = a->alc_wait = a->alc_rdiv = 0;
            a->alc_fast = false;
        } else if (!(nv & 0x20) && (old & 0x20)) {
            /* back to manual mode: IVOL moves from the ALC volume to IVL [G] */
            int l = (int)lrint(a->alc_db / 0.375);
            a->alc = false;
            a->iv_cur[0] = a->iv_cur[1] = l < IV_MUTE ? IV_MUTE : l > IV_MAX ? IV_MAX : l;
        }
    }
    {
        int64_t lock;
        ak_derive(a);
        if (!(R(0x00) & 0x80)) {
            /* IVL / IVR written while PMPFIL = 0 take effect at once when it rises [AK p.60] */
            a->iv_cur[0] = a->iv_tgt[0];
            a->iv_cur[1] = a->iv_tgt[1];
        }
        ak_clock_ok(a, &lock);
        if (!lock) {
            a->t_clk = 0;                           /* EXT mode: no PLL */
        } else if ((r == 0x01 && (nv & 4) && !(old & 4)) || ((r == 0x05 || r == 0x06) && nv != old)) {
            /* PLL lock after PMPLL rises or the PLL / FS setting changes [Table 6, AK p.30] */
            a->t_clk = a->now + lock;
        }
    }
    if (a->on_write) {
        a->on_write(a->opaque, a, r, nv);
    }
}

bool ak4951_i2c(AK4951 *a, int addr, int phase, bool rd, uint8_t *val)
{
    if (a->ti18) {                                  /* (open705 26A) the 0x18 codec stub: no dummy command, address 0x18 */
        if (a->state == AK_RESET) return false;
        a->state = AK_RUN;
        if (phase == 0) return addr == 0x18;
        if (addr != 0x18) return false;
        if (rd) *val = a->treg[a->ptr & 0x7F];
        else if (phase == 1) { a->ptr = *val & 0x7F; return true; }
        else { a->treg[a->ptr & 0x7F] = *val; ak_log(a, "reg %02x = %02x (0x18 codec)", a->ptr, *val); }
        a->ptr = (a->ptr + 1) & 0x7F;
        return true;
    }
    if (a->state == AK_RESET) {
        return false;                               /* PDN = L: powered down [G: no ACK] */
    }
    if (phase == 0) {
        if (a->state == AK_DUMMY) {
            /* the first command after PDN = H releases the reset (8 SCL clocks, any address)
             * and is not acknowledged [AK p.36 Figure 24/25] */
            a->state = AK_RUN;
            ak_log(a, "reset released by the dummy command (address %02x not acknowledged)", addr);
            return false;
        }
        return addr == 0x12;                        /* 0010010, AK4951EN [AK p.72 Figure 56] */
    }
    if (addr != 0x12) {
        return false;
    }
    if (rd) {
        *val = ak4951_read(a, a->ptr);
    } else if (phase == 1) {
        a->ptr = *val & 0x7F;                       /* register address, MSB fixed 0 [Figure 57] */
        return true;
    } else if (a->ptr < AK_NREG) {
        ak_write(a, a->ptr, *val);
    } else {
        ak_log(a, "write to %02x ignored (50H-7FH prohibited)", a->ptr);   /* [AK p.78 note 51] */
    }
    /* auto increment, roll over to 00H after 4FH [AK p.71, p.73] */
    a->ptr = a->ptr >= 0x4F ? 0 : a->ptr + 1;
    return true;
}

/* ---- the digital block ---- */

static inline double ivol(AK4951 *a, int c, double x)
{
    if (a->iv_cur[c] != a->iv_tgt[c] && ++a->iv_cnt[c] >= a->iv_div) {
        a->iv_cnt[c] = 0;
        a->iv_cur[c] += a->iv_cur[c] < a->iv_tgt[c] ? 1 : -1;
    }
    return x * ak_ivg[a->iv_cur[c] - IV_MUTE];
}

/* ALC [AK p.54-59]: limiter on the level after ALCEQ (detection 2), the clipping level
 * +0.53 dBFS on the plain output (detection 1); recovery after the waiting period, up to REF */
static void alc(AK4951 *a, double x[2])
{
    static const double clip = 1.0628, l116 = 0.87498;     /* +0.53 dBFS, -1.16 dBFS */
    double l1, l2;
    bool ch = false;
    x[0] *= a->alc_g;
    x[1] *= a->alc_g;
    l1 = fmax(fabs(x[0]), fabs(x[1]));
    l2 = l1;
    if (!(R(0x0B) & 0x80)) {                        /* ALCEQN = 0: detection through ALCEQ */
        double e0 = f1(&a->alceq, &a->s_alceq[0], x[0]), e1 = f1(&a->alceq, &a->s_alceq[1], x[1]);
        l2 = fmax(fabs(e0), fabs(e1));
    }
    if (a->alc_att > 0 || l2 >= a->lim_lvl) {
        /* limiter: once started, 16 attenuation steps [AK p.55]; step by output level
         * [Table 37]; an output at the clipping level starts fast recovery (FRN = 0) [G] */
        if (a->alc_att == 0) {
            a->alc_att = 16;
            if (l1 >= clip && !(R(0x09) & 0x10) && !a->alc_fast) {
                a->alc_fast = true;
                a->alc_fast_ref = a->alc_db;
            }
        }
        a->alc_db -= l1 >= clip ? 0.38148 : l1 >= l116 ? 0.06812 : 0.02548;
        a->alc_att--;
        a->alc_wait = 0;
        ch = true;
    } else if (l2 >= a->rst_lvl) {
        a->alc_wait = 0;                            /* recovery waiting counter reset [AK p.56] */
    } else if (a->alc_wait < a->wtm) {
        a->alc_wait++;
    } else if (a->alc_fast && a->alc_db < a->alc_fast_ref) {
        a->alc_db += a->rf_step;                    /* fast recovery [Table 41] */
        ch = true;
    } else {
        a->alc_fast = false;
        if (a->alc_db < a->ref_db && ++a->alc_rdiv >= a->rg_div) {
            a->alc_rdiv = 0;
            a->alc_db = fmin(a->alc_db + a->rg_step, a->ref_db);   /* [Table 39, 40] */
            ch = true;
        }
    }
    if (a->alc_fast && ++a->alc_fdiv >= a->fr_div) {
        a->alc_fdiv = 0;
        a->alc_fast_ref -= 0.00106;                 /* FRATT [Table 42; G: the reference decays] */
    }
    if (ch) {
        if (a->alc_db > 36.0) a->alc_db = 36.0;
        if (a->alc_db < -72.0) a->alc_db = -72.0;
        a->alc_g = pow(10, a->alc_db / 20);
    }
}

static void pf_block(AK4951 *a, double x[2])
{
    unsigned pf = a->pf;
    if (pf & AKPF_MGR) {
        x[1] *= a->mgr;
    }
    /* AHPF (automatic wind noise reduction): the datasheet gives no algorithm: 0 dB [G] */
    for (int c = 0; c < 2; c++) {
        if (pf & AKPF_HPF2) x[c] = f1(&a->hpf2, &a->s_hpf2[c], x[c]);
        if (pf & AKPF_LPF) x[c] = f1(&a->lpf, &a->s_lpf[c], x[c]);
        if (pf & AKPF_FIL3) x[c] = f1(&a->fil3, &a->s_fil3[c], x[c]);
        if (pf & AKPF_EQ0) x[c] = f1(&a->eq0, &a->s_eq0[c], x[c]);
        if (pf & AKPF_GN) x[c] *= a->gn;
    }
    if (pf & AKPF_EQ25) {
        /* H = 1 + G2 h2 + G3 h3 + G4 h4 + G5 h5 [AK p.51] */
        for (int n = 2; n <= 5; n++) {
            if (a->eqg[n] != a->eqg_t[n]) {
                double d = a->eqg_t[n] - a->eqg[n];
                a->eqg[n] = fabs(d) <= a->eqg_rate[n] ? a->eqg_t[n] : a->eqg[n] + (d > 0 ? 1 : -1) * a->eqg_rate[n];
            }
        }
        for (int c = 0; c < 2; c++) {
            double y = x[c];
            for (int n = 2; n <= 5; n++) {
                if (R(0x30) & (1 << (n - 1))) {
                    y += a->eqg[n] * f2(&a->eq[n], &a->s_eq[n][c], x[c]);
                }
            }
            x[c] = y;
        }
    }
    if (a->alc) {
        alc(a, x);
    } else {
        x[0] = ivol(a, 0, x[0]);
        x[1] = ivol(a, 1, x[1]);
    }
    if (pf & AKPF_EQ1) {
        x[0] += f2(&a->eq[1], &a->s_eq[1][0], x[0]);    /* H = 1 + h1 */
        x[1] += f2(&a->eq[1], &a->s_eq[1][1], x[1]);
    }
    x[0] = sat(x[0]);
    x[1] = sat(x[1]);
}

static inline double dvol(AK4951 *a, int c, double x)
{
    if (a->dv_cur[c] != a->dv_tgt[c] && ++a->dv_cnt[c] >= a->dv_div) {
        a->dv_cnt[c] = 0;
        a->dv_cur[c] += a->dv_cur[c] < a->dv_tgt[c] ? 1 : -1;   /* soft transition [AK p.61-62] */
    }
    return x * ak_dvg[a->dv_cur[c]];
}

static inline int32_t to24(double x)
{
    x = sat(x) * 8388608.0;
    return x > 8388607.0 ? 8388607 : (int32_t)(x >= 0 ? x + 0.5 : x - 0.5);
}

void ak4951_frame(AK4951 *a, const int32_t sdti[2], const double ain[AK_NAIN], int32_t sdto[2],
                  double aout[AK_NAOUT])
{
    unsigned p, pa, pp, pd;
    double adc[2] = { 0, 0 }, pf[2] = { 0, 0 }, dac[2] = { 0, 0 }, ad[2], pd2[2], dd[2];
    bool clk, vcom;

    aout[0] = aout[1] = aout[2] = aout[3] = 0;
    sdto[0] = sdto[1] = 0;
    if (a->state != AK_RUN) {
        return;
    }
    clk = a->clk_ok && a->now >= a->t_clk;
    vcom = (R(0x00) & 0x40) && a->now >= a->t_vcom;
    p = ++a->dpos & (AK_DLY - 1);
    pa = (p - AK_GD_ADC) & (AK_DLY - 1);
    pp = (p - AK_GD_PF) & (AK_DLY - 1);
    pd = (p - AK_GD_DAC) & (AK_DLY - 1);

    /* ADC: MIC-Amp + ADC per channel, mono modes [Table 21], HPF1 */
    if (clk && (a->adc_on[0] || a->adc_on[1])) {
        if (!a->dmic && vcom && a->now >= a->t_adc) {
            /* a digital microphone (DMIC = 1) would read DMDAT on LIN1: on the board LIN1 is a
             * test point (IC251) or the BT_MOD audio line (IC301), no PDM data: zero [G] */
            for (int c = 0; c < 2; c++) {
                int pin = a->insel[c];
                double v = pin >= 0 ? ain[pin] * a->mg : 0.0;
                adc[c] = v > 1.0 ? 0.99999988 : v < -1.0 ? -1.0 : v;
            }
            if (!a->adc_on[0]) adc[0] = adc[1];
            if (!a->adc_on[1]) adc[1] = adc[0];
        }
        if (R(0x1B) & 1) {
            adc[0] = f1(&a->hpf1, &a->s_hpf1[0], adc[0]);
            adc[1] = f1(&a->hpf1, &a->s_hpf1[1], adc[1]);
        }
    }
    a->dl_adc[0][p] = adc[0];
    a->dl_adc[1][p] = adc[1];
    ad[0] = a->dl_adc[0][pa];
    ad[1] = a->dl_adc[1][pa];

    /* programmable filter block: input ADC or SDTI (ADCPF) */
    if (clk && (R(0x00) & 0x80)) {
        if (R(0x1D) & 2) {
            pf[0] = ad[0];
            pf[1] = ad[1];
        } else {
            pf[0] = sdti[0] / 8388608.0;
            pf[1] = sdti[1] / 8388608.0;
        }
        pf_block(a, pf);
    }
    a->dl_pf[0][p] = pf[0];
    a->dl_pf[1][p] = pf[1];
    pd2[0] = a->dl_pf[0][pp];
    pd2[1] = a->dl_pf[1][pp];

    /* SDTO: ADC (+HPF1) or the programmable filter output (PFSDO); a powered-down filter
     * block outputs 0 [G] */
    if (clk) {
        if (R(0x1D) & 1) {
            sdto[0] = to24(pd2[0]);
            sdto[1] = to24(pd2[1]);
        } else {
            sdto[0] = to24(ad[0]);
            sdto[1] = to24(ad[1]);
        }
    }

    /* DAC input select [Table 49], mono [Table 50], DVOL / SMUTE */
    if (clk && (R(0x00) & 4) && a->now >= a->t_dac) {
        double s0 = sdti[0] / 8388608.0, s1 = sdti[1] / 8388608.0;
        switch ((R(0x1D) >> 2) & 3) {
        case 0: dac[0] = s0; dac[1] = s1; break;
        case 1: dac[0] = a->pfvol * pd2[0]; dac[1] = a->pfvol * pd2[1]; break;
        case 2: dac[0] = (s0 + a->pfvol * pd2[0]) / 2; dac[1] = (s1 + a->pfvol * pd2[1]) / 2; break;
        default: break;                             /* N/A */
        }
        switch (R(0x04) & 3) {
        case 1: dac[1] = dac[0]; break;
        case 2: dac[0] = dac[1]; break;
        case 3: dac[0] = dac[1] = (dac[0] + dac[1]) / 2; break;
        default: break;
        }
        dac[0] = sat(dvol(a, 0, dac[0]));
        dac[1] = sat(dvol(a, 1, dac[1]));
    }
    a->dl_dac[0][p] = dac[0];
    a->dl_dac[1][p] = dac[1];
    dd[0] = a->dl_dac[0][pd];
    dd[1] = a->dl_dac[1][pd];

    /* analog outputs (BEEP / RIN3 is not connected on either codec [SM]: no BEEP signal) */
    if (!vcom) {
        return;
    }
    for (int c = 0; c < 2; c++) {
        if ((R(0x01) & (0x10 << c)) && a->now >= a->t_hp[c]) {
            double v = dd[c] * AK_HP_FS_V;          /* [AK p.65 Table 56] */
            aout[AK_HPL + c] = v > AK_HP_CLIP_V ? AK_HP_CLIP_V : v < -AK_HP_CLIP_V ? -AK_HP_CLIP_V : v;
        }
    }
    if ((R(0x01) & 2) && (R(0x02) & 0x80)) {        /* PMSL, SLPSN: normal operation */
        if (R(0x01) & 1) {
            /* stereo line out [AK p.68 Table 59/60]: DACL, LVCM gain, swing VSS3..SVDD [G] */
            static const double lvg[4] = { 1.0, 1.258925, 1.258925, 1.584893 };
            static const double vcm[4] = { 1.3, 1.5, 1.3, 1.5 };
            if (R(0x04) & 0x20) {
                int l = R(0x04) >> 6;
                for (int c = 0; c < 2; c++) {
                    double v = dd[c] * AK_LO_FS_V * lvg[l];
                    if (v < -vcm[l]) v = -vcm[l];
                    if (v > AK_SVDD - vcm[l]) v = AK_SVDD - vcm[l];
                    aout[c ? AK_PIN19 : AK_PIN20] = v;
                }
            }
        } else if (R(0x02) & 0x20) {
            /* speaker amp, BTL, (L+R)/2 [AK p.66 Table 57]; SPP = +v/2, SPN = -v/2 */
            static const double spk[4] = { 1.685, 2.115, 2.665, 4.235 };
            double v = (dd[0] + dd[1]) / 2 * spk[R(0x03) >> 6];
            if (v > AK_SPK_CLIP_V) v = AK_SPK_CLIP_V;
            if (v < -AK_SPK_CLIP_V) v = -AK_SPK_CLIP_V;
            aout[AK_PIN20] = v / 2;
            aout[AK_PIN19] = -v / 2;
        }
    }
}

/* ---- the board ---- */

static const uint32_t akb_sport_base[8] = { 0xC00, 0xC00, 0x400, 0x400, 0x800, 0x800, 0x4800, 0x4800 };

static int64_t akb_now(AkBoard *b)
{
    SharcIop *s = b->iop;
    if (b->hz_key != ((uint64_t)s->frame_hz << 32 | s->core_hz)) {
        b->hz_key = (uint64_t)s->frame_hz << 32 | s->core_hz;
        b->frames_per_cycle = (double)s->frame_hz / s->core_hz;
    }
    /* no 64-bit division per frame; at a frame edge it may round one frame low (timers only) */
    return (int64_t)(s->core->cycles * b->frames_per_cycle);
}

/* the SPORT channel that drives (tx) / reads (rx) a board net, through the SRU routes the IOP
 * computed (sharc_iop.c sport_route); hint = the last one found */
static int akb_chan(AkBoard *b, int net, bool tx, int hint)
{
    SharcIop *s = b->iop;
    for (int i = -1; i < 16; i++) {
        int c = i < 0 ? hint : i;
        if (c < 0) continue;
        SharcSpRoute *r = &s->sproute[c >> 1][c & 1];
        if (tx) {
            for (int k = 0; k < r->ntx; k++) {
                if (r->tx_net[k] == net) return c;
            }
        } else if (r->rx_kind == 2 && r->rx_net == net) {
            return c;
        }
    }
    return -1;
}

/* SPORT word format on the wire [HWR A-84 SPCTLx, Table 11-5]: I2S / LJ (OPMODE, bit 17),
 * data delay (I2S: one BCLK after the frame edge) and the LRCK half that carries the SPORT's
 * first word of a frame (L_FIRST: I2S left = LRCK low, LJ left = high); standard mode: LAFS
 * early / late FS and LFS active level [G] */
static void akb_fmt(uint32_t ctl, int *delay, int *half0)
{
    *delay = (ctl & (1u << 17)) ? 0 : 1;
    *half0 = (ctl & (1u << 16)) ? 0 : 1;            /* 0 = LRCK low half, 1 = high */
}

static int32_t akb_get(uint32_t h, int dif)
{
    switch (dif) {
    case 0: return (int32_t)(h << 8) >> 8;                     /* 24-bit LSB justified */
    case 1: return (int32_t)((uint32_t)((int32_t)(h << 16) >> 16) << 8);   /* 16-bit LSB justified */
    case 2: return (int32_t)h >> 8;                             /* 24-bit MSB justified */
    default: return (int32_t)(h << 1) >> 8;                     /* I2S */
    }
}

static void akb_step(AkBoard *b, int k)
{
    SharcIop *s = b->iop;
    AK4951 *a = &b->c[k];
    AkIo *io = &b->io[k];
    int32_t sdti[2] = { 0, 0 }, sdto[2];
    double ain[AK_NAIN] = { 0 }, aout[AK_NAOUT];

    if (io->done && io->tick == s->frames) {
        return;
    }
    io->tick = s->frames;
    io->done = true;
    a->now = akb_now(b);
    if (io->tx_pend) {
        /* the SDTI frame received in the previous frame [AK p.38 Table 20]: the SPORT's words
         * on the LRCK halves, the codec's L / R per DIF1-0 */
        int dif = R(0x05) & 3, cl = dif == 3 ? 0 : 1, d, h0;
        uint32_t w0 = io->tx[0], w1 = io->ntx > 1 ? io->tx[1] : 0;
        io->tx_pend = false;
        akb_fmt(io->sp_ctl_tx, &d, &h0);
        if (h0 == cl && d == (dif == 3) && dif >= 2) {
            sdti[0] = (int32_t)w0 >> 8;
            sdti[1] = (int32_t)w1 >> 8;
        } else {
            uint32_t h[2];
            h[h0] = d ? ((io->tx_last & 1) << 31) | (w0 >> 1) : w0;
            h[!h0] = d ? ((w0 & 1) << 31) | (w1 >> 1) : w1;
            sdti[0] = akb_get(h[cl], dif);
            sdti[1] = akb_get(h[!cl], dif);
        }
        io->tx_last = w1;
    }
    if (b->ain) {
        b->ain(b->opaque, k, ain);
    }
    ak4951_frame(a, sdti, ain, sdto, aout);
    {
        /* SDTO [AK p.38 Table 20]: 24-bit MSB justified (modes 0-2) or I2S, Lch on the high /
         * low LRCK half; the SPORT reads its slot with its own delay */
        int dif = R(0x05) & 3, cl = dif == 3 ? 0 : 1, d, h0;
        io->rxch = akb_chan(b, k ? AKB_NET_DAR_MIC2 : AKB_NET_DAR_MIC1, false, io->rxch);
        io->sp_ctl_rx = io->rxch >= 0 ? s->reg[akb_sport_base[io->rxch >> 1] + ((io->rxch >> 1) & 1)] : 0;
        akb_fmt(io->sp_ctl_rx, &d, &h0);
        if (h0 == cl && d == (dif == 3)) {
            io->rx[0] = (uint32_t)sdto[0] << 8;
            io->rx[1] = (uint32_t)sdto[1] << 8;
        } else {
            uint32_t h[2];
            h[cl] = ((uint32_t)sdto[0] & 0xFFFFFF) << (dif == 3 ? 7 : 8);
            h[!cl] = ((uint32_t)sdto[1] & 0xFFFFFF) << (dif == 3 ? 7 : 8);
            /* word 1's last bit would come from the next frame's first half: 0 [G] */
            io->rx[0] = d ? (h[h0] << 1) | (h[!h0] >> 31) : h[h0];
            io->rx[1] = d ? (h[!h0] << 1) : h[!h0];
        }
        io->nrx = 0;
    }
    if (b->aout) {
        b->aout(b->opaque, k, aout);
    }
}

void akb_init(AkBoard *b, SharcIop *iop)
{
    memset(b, 0, sizeof(*b));
    b->iop = iop;
    ak4951_init(&b->c[0], "IC251");
    ak4951_init(&b->c[1], "IC301");
    b->io[0].txch = b->io[0].rxch = b->io[1].txch = b->io[1].rxch = -1;
}

bool akb_sport_tx(AkBoard *b, int net, uint32_t w)
{
    int k = net == AKB_NET_DAX_DET1 ? 0 : net == AKB_NET_DAX_DET2 ? 1 : -1;
    SharcIop *s = b->iop;
    if (k < 0) {
        return false;
    }
    akb_step(b, k);
    AkIo *io = &b->io[k];
    if (!io->tx_pend || io->tx_tick != s->frames) {
        io->tx_tick = s->frames;
        io->tx_pend = true;
        io->ntx = 0;
        io->txch = akb_chan(b, net, true, io->txch);
        io->sp_ctl_tx = io->txch >= 0 ? s->reg[akb_sport_base[io->txch >> 1] + ((io->txch >> 1) & 1)] : 0;
    }
    if (io->ntx < 2) {
        io->tx[io->ntx++] = w;
    }
    return true;
}

bool akb_sport_rx(AkBoard *b, int net, uint32_t *w)
{
    int k = net == AKB_NET_DAR_MIC1 ? 0 : net == AKB_NET_DAR_MIC2 ? 1 : -1;
    if (k < 0) {
        return false;
    }
    akb_step(b, k);
    AkIo *io = &b->io[k];
    *w = io->rx[io->nrx < 2 ? io->nrx : 1];
    io->nrx++;
    return true;
}

void akb_flags(AkBoard *b, uint32_t flags)
{
    /* PDN_CODEC1 = AMI ADDR3 = FLAG11 -> IC251 PDN (R253), PDN_CODEC2 = ADDR4 = FLAG12 -> IC301
     * (R301) [SM; sharc_chip_status.md 1]. The AMI pins carry FLAG15-0 only with SYSCTL EPDATA =
     * 011 [HWR table 24-15]; otherwise the lines stay at their pull-up level [G, as the straps
     * the program reads]. FLAGS bit 2n = the FLGn pin level (output or input). */
    bool ami_flags = ((b->iop->reg[IOP_SYSCTL] >> 21) & 7) == 3;
    for (int k = 0; k < 2; k++) {
        bool l = ami_flags ? (flags >> (22 + 2 * k)) & 1 : true;
        if (l != b->c[k].pdn) {
            b->c[k].now = akb_now(b);
            ak4951_set_pdn(&b->c[k], l);
        }
    }
}

bool akb_twi_byte(AkBoard *b, int bus, int addr, int phase, bool rd, uint8_t *val)
{
    if (bus < 0 || bus > 1) {
        return false;
    }
    akb_flags(b, b->iop->core->flags);  /* a SYSCTL change since the last FLAGS write */
    b->c[bus].now = akb_now(b);
    return ak4951_i2c(&b->c[bus], addr, phase, rd, val);
}
