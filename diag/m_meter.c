/* open705 - mechanical meter movement (m_meter.h), integer fixed point (Q16). */
#include "diag.h"                           /* snprintf_ */
#include "m_meter.h"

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
static const struct { uint32_t hi; int16_t off, pre, att; } smcal[] = {
    {    100000u, -1038,  -27, 191 },          /* 70 kHz */
    {    300000u, -1105,   66, 197 },          /* 137.5 kHz */
    {   1000000u, -1121,  108, 197 },          /* 475 kHz */
    {   2500000u, -1124,  108, 197 },          /* 1.84 MHz */
    {   5000000u, -1123,  108, 201 },          /* 3.6 MHz (-112.25) */
    {   8500000u, -1110,  112, 201 },          /* 7.074 MHz */
    {  12000000u, -1121,  106, 197 },          /* 10.136 MHz */
    {  17000000u, -1114,  104, 199 },          /* 14.074 MHz (-111.36) */
    {  24000000u, -1108,  108, 203 },          /* 21.074 MHz */
    {  30000000u, -1090,  122, 201 },          /* 28.074 MHz */
    {  60000000u, -1097,  118, 201 },          /* 50.313 MHz */
    { 100000000u, -1015,  104, 195 },          /* 70.154 MHz */
    { 300000000u, -1239,  131,   0 },          /* 144.174 MHz */
    { 0xFFFFFFFFu, -1191, 155,   0 },          /* 432.174 MHz */
};
int smeter_cal_rows(void) { return (int)(sizeof smcal / sizeof smcal[0]); }
int smeter_cal_get(int i, uint32_t *hi, int *off, int *pre, int *att)  /* the menu's read-only view */
{
    if (i < 0 || i >= smeter_cal_rows()) return -1;
    *hi = smcal[i].hi; *off = smcal[i].off; *pre = smcal[i].pre; *att = smcal[i].att;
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
    if (pre) d -= smcal[r].pre;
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
