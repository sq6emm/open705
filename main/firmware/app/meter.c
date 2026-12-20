/* open705 - mechanical meter movement (m_meter.h), integer fixed point (Q16). */
#include "ui.h"

/* w0^2 [1/s^2] and 2 zeta w0 in Q8 [1/s], with this integrator (100 Hz semi-implicit Euler), a mid-scale step:
 *   FAST   w0 25, zeta 0.65: 10..90 % rise 0.08 s, overshoot 4.1 %, 2 % settling 0.21 s
 *   ANALOG w0 10, zeta 0.70: 0.21 s, 3.6 %, 0.56 s - a classic movement, the same dynamics up and down
 *   SLOW   w0  5, zeta 0.75: 0.46 s, 2.4 %, 1.08 s
 * A step to the end of the scale rests on the pin (103 %) instead of overshooting. */
static const int32_t W0SQ[MDYN_N] = { 625, 100, 25 }, K8[MDYN_N] = { 8320, 3584, 1920 };
#define DT_Q16 655                                  /* 0.01 s */
const char *const mdyn_name[MDYN_N] = { "FAST", "ANALOG", "SLOW" };

/* the scales: S as the S-meter scale (120 = S9, 241 = S9+60); Po 0..10 W; SWR 1..inf (position = reflection coefficient
 * (s-1)/(s+1), as a real SWR scale); ALC 0..100 % (zone over 50 %); COMP 0..30 dB; Id 0..4 A; Vd 0..16 V */
#define NONE (2 * MQ)
const struct meter_def meter_defs[MT_N] = {
    { "S",    0, 120 * MQ / 255, 8, { 13, 40, 67, 93, 120, 160, 201, 241 }, { "1", "3", "5", "7", "9", "+20", "+40", "+60" } },
    { "Po",   1, NONE,   6, { 0, 20, 40, 60, 80, 100 }, { "0", "2", "4", "6", "8", "10W" } },
    { "SWR",  1, MQ / 2, 6, { 10, 15, 20, 30, 50, 990 }, { "1", "1.5", "2", "3", "5", "inf" } },
    { "ALC",  1, MQ / 2, 5, { 0, 25, 50, 75, 100 }, { "0", "25", "50", "75", "100%" } },
    { "COMP", 1, NONE,   4, { 0, 10, 20, 30 }, { "0", "10", "20", "30dB" } },
    { "Id",   1, NONE,   5, { 0, 1000, 2000, 3000, 4000 }, { "0", "1", "2", "3", "4A" } },
    { "Vin",  0, NONE,   5, { 0, 4000, 8000, 12000, 16000 }, { "0", "4", "8", "12", "16V" } },
    { "Vd",   0, NONE,   5, { 0, 4000, 8000, 12000, 16000 }, { "0", "4", "8", "12", "16V" } },
    { "Iin",  0, NONE,   5, { 0, 1000, 2000, 3000, 4000 }, { "0", "1", "2", "3", "4A" } },
};

void needle_step(struct needle *n, int32_t target, int dyn)
{
    int d = dyn < 0 || dyn >= MDYN_N ? MDYN_ANALOG : dyn;
    int64_t a = (int64_t)W0SQ[d] * (target - n->th) - (((int64_t)K8[d] * n->v) >> 8);    /* Q16 / s^2 */
    n->v += (int32_t)((a * DT_Q16) >> 16);
    n->th += (int32_t)(((int64_t)n->v * DT_Q16) >> 16);
    if (n->th < -MQ / 50) { n->th = -MQ / 50; if (n->v < 0) n->v = 0; }              /* the pins at both ends of a real scale */
    if (n->th > MQ + 3 * MQ / 100) { n->th = MQ + 3 * MQ / 100; if (n->v > 0) n->v = 0; }
}

void needle_steptest(int dyn, int32_t from, int32_t to, int *rise_ms, int *over_pm, int *settle_ms)
{
    struct needle n = { from, 0 };
    int32_t step = to - from, a10 = from + step / 10, a90 = from + step / 10 * 9, peak = from;
    int t10 = -1, t90 = -1, settle = 0;
    for (int k = 1; k <= 300; k++) {                                   /* 3 s at 100 Hz */
        int64_t e, s = step < 0 ? -(int64_t)step : step;
        needle_step(&n, to, dyn);
        if (t10 < 0 && (step > 0 ? n.th >= a10 : n.th <= a10)) t10 = k;
        if (t90 < 0 && (step > 0 ? n.th >= a90 : n.th <= a90)) t90 = k;
        if (step > 0 ? n.th > peak : n.th < peak) peak = n.th;
        e = (int64_t)(n.th - to) * 50;
        if (e > s || e < -s) settle = k;                                /* outside 2 % of the step */
    }
    *rise_ms = t10 >= 0 && t90 >= 0 ? (t90 - t10) * 10 : -1;
    *over_pm = step ? (int)((int64_t)(peak - to) * 1000 / step) : 0;
    *settle_ms = settle * 10;
}

int32_t meter_pos(int meter, int32_t v)
{
    int64_t p;
    switch (meter) {
    case MT_S:    p = (int64_t)v * MQ / 255; break;
    case MT_PO:   p = (int64_t)v * MQ / 100; break;                    /* 0.1 W */
    case MT_SWR:  p = v <= 10 ? 0 : (int64_t)(v - 10) * MQ / (v + 10); break;   /* SWR x 10 -> reflection coefficient */
    case MT_ALC:  p = (int64_t)v * MQ / 100; break;
    case MT_COMP: p = (int64_t)v * MQ / 30; break;
    case MT_ID: case MT_IIN: p = (int64_t)v * MQ / 4000; break;        /* mA */
    default:      p = (int64_t)v * MQ / 16000; break;                  /* mV */
    }
    return p < 0 ? 0 : p > MQ ? MQ : (int32_t)p;
}

/* ---- S-meter calibration (docs/SMETER_CAL.md): rows by upper frequency edge; OFF dBm (PRE off), PRE dB (the reading rises by
 * it with the pre-amplifier on), ATT dB (the reading falls by it with the attenuator on; 0 = no attenuator on V/UHF), x 10.
 * 18 / 24.9 MHz were not measured: the 17-24 / 24-30 MHz rows (neighbours) apply. */
enum { SMC_MEAS, SMC_INTERP, SMC_C1209 };
static const struct { uint32_t hi; int16_t off, pre, pre2, att; uint8_t src; } smcal[] = {   /* (20261220: the RT-core's table, rtcore/rx.c, the same generator) */
    /* SMCAL-BEGIN (tools/smeter_fit.py table) */
    {      34641u,  -905, -113, -101,  192, SMC_MEAS },   /* 0.03-0.03464 MHz: 0.03 MHz */
    {      44721u,  -954, -113, -101,  192, SMC_MEAS },   /* 0.03464-0.04472 MHz: 0.04 MHz */
    {      54772u,  -990,  -87,  -78,  192, SMC_MEAS },   /* 0.04472-0.05477 MHz: 0.05 MHz */
    {      64807u, -1016,  -50,  -41,  192, SMC_MEAS },   /* 0.05477-0.06481 MHz: 0.06 MHz */
    {      74833u, -1036,  -31,  -20,  192, SMC_MEAS },   /* 0.06481-0.07483 MHz: 0.07 MHz */
    {      84852u, -1055,  -20,   -3,  192, SMC_MEAS },   /* 0.07483-0.08485 MHz: 0.08 MHz */
    {      94868u, -1067,    1,   26,  193, SMC_MEAS },   /* 0.08485-0.09487 MHz: 0.09 MHz */
    {     104880u, -1075,   20,   44,  193, SMC_MEAS },   /* 0.09487-0.1049 MHz: 0.1 MHz */
    {     114891u, -1083,   36,   61,  194, SMC_MEAS },   /* 0.1049-0.1149 MHz: 0.11 MHz */
    {     124899u, -1091,   48,   73,  194, SMC_MEAS },   /* 0.1149-0.1249 MHz: 0.12 MHz */
    {     133697u, -1096,   58,   84,  194, SMC_MEAS },   /* 0.1249-0.1337 MHz: 0.13 MHz */
    {     138744u, -1097,   65,   93,  194, SMC_MEAS },   /* 0.1337-0.1387 MHz: 0.1375 MHz */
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
    {  164225454u, -1239,  136,  136,    0, SMC_C1209 },   /* 149.5-164.2 MHz: 155 MHz (OFF 1209) */
    {  186080627u, -1239,  112,  112,    0, SMC_C1209 },   /* 164.2-186.1 MHz: 174 MHz (OFF 1209) */
    {  200000000u, -1239,  163,  163,    0, SMC_C1209 },   /* 186.1-200 MHz: 199 MHz (OFF 1209) */
    {  415775901u, -1191,  158,  158,    0, SMC_C1209 },   /* 400-415.8 MHz: 400 MHz (OFF 1209) */
    {  436069444u, -1191,  162,  162,    0, SMC_C1209 },   /* 415.8-436.1 MHz: 432.174 MHz (OFF 1209) */
    {  454268642u, -1191,  163,  163,    0, SMC_C1209 },   /* 436.1-454.3 MHz: 440 MHz (OFF 1209) */
    { 0xFFFFFFFFu, -1191,  162,  162,    0, SMC_C1209 },   /* 454.3-470 MHz: 469 MHz (OFF 1209) */
    /* SMCAL-END */
};
int smeter_cal_rows(void) { return (int)(sizeof smcal / sizeof smcal[0]); }
int smeter_cal_get(int i, uint32_t *hi, int *off, int *pre, int *pre2, int *att)  /* the menu's read-only view */
{
    if (i < 0 || i >= smeter_cal_rows()) return -1;
    *hi = smcal[i].hi; *off = smcal[i].off; *pre = smcal[i].pre; *pre2 = smcal[i].pre2; *att = smcal[i].att;
    return 0;
}
int smeter_row(uint32_t hz)
{
    int i = 0;
    while (hz >= smcal[i].hi && i < (int)(sizeof smcal / sizeof smcal[0]) - 1) i++;
    return i;
}
int smeter_dbm10(uint32_t hz, unsigned raw, int pre, int att, int *floor)
{
    int r = smeter_row(hz), fl = raw < SM_FLOOR_RAW;
    int d = (int)((fl ? SM_FLOOR_RAW : raw) * 10000u / 5175u) + smcal[r].off;    /* raw / 5.175 dB, in tenths */
    if (pre) d -= pre == 2 ? smcal[r].pre2 : smcal[r].pre;
    if (att) d += smcal[r].att;
    if (floor) *floor = fl;
    return d;
}
static int s9_10(uint32_t hz) { return hz < 30000000u ? -730 : -930; }
void smeter_text(uint32_t hz, int dbm10, char *o, int cap)
{
    int rel = dbm10 - s9_10(hz);                                    /* tenths of a dB from S9 */
    if (rel > 4) {                                                  /* above S9: dB, rounded */
        int db = (rel + 5) / 10;
        if (db > 0) { snprintf_(o, cap, "S9+%d", db); return; }
    }
    {
        int s = 9 + (rel >= 0 ? (rel + 30) / 60 : -((-rel + 29) / 60));     /* nearest S-unit (6 dB) */
        if (s < 0) s = 0;
        if (s > 9) s = 9;
        snprintf_(o, cap, "S%d", s);
    }
}
int smeter_scale(uint32_t hz, int dbm10)
{
    int rel = dbm10 - s9_10(hz), v;
    if (rel <= 0) v = 120 + rel * 120 / 540;                       /* S0 (S9 - 54 dB) .. S9 = 0 .. 120 */
    else v = 120 + rel * 121 / 600;                                 /* S9 .. S9+60 = 120 .. 241 */
    return v < 0 ? 0 : v > 255 ? 255 : v;
}

void meter_labels(int meter, int x0, int w, char *row, int cols)
{
    const struct meter_def *d = &meter_defs[meter];
    int last = 0;
    for (int i = 0; i < cols; i++) row[i] = ' ';
    row[cols] = 0;
    for (int i = 0; d->name[i] && i < cols; i++) row[i] = d->name[i], last = i + 2;
    for (int k = 0; k < d->nt; k++) {
        int c = (x0 + (int)(((int64_t)meter_pos(meter, d->tick[k]) * w) >> 16)) / 12, n = 0;
        while (d->tl[k][n]) n++;
        if (c < last) c = last;
        if (c + n > cols) c = cols - n;
        for (int i = 0; i < n; i++) row[c + i] = d->tl[k][i];
        last = c + n + 1;
    }
}
