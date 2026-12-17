/* open705 - mechanical meter movement (needle inertia) for every meter of the operator UI: S, Po, SWR, ALC, COMP, Id, Vd.
 * One model for all of them, as one moving-coil movement in a real rig: a mass-spring-damper
 *     th'' = w0^2 (target - th) - 2 zeta w0 th'
 * integrated at a fixed 100 Hz step (semi-implicit Euler), independent of how often a reading arrives (each reading is a step
 * target). Fixed point, Q16: 65536 = the full scale (no float: libgcc's soft-float helpers are Thumb code, which this image
 * keeps out - test subdiag call_thumb). Presets FAST / ANALOG (default) / SLOW. docs/UI_DESIGN.md 2a. */
#ifndef M_METER_H
#define M_METER_H
#include <stdint.h>

enum { MDYN_FAST, MDYN_ANALOG, MDYN_SLOW, MDYN_N };
/* MT_VD = "Vin": the DC jack voltage (pw.vin_mv; 0.8L renamed: it is not ICOM's Vd). MT_VDPA = "Vd": the PA supply HV (VDL).
 * MT_IIN = "Iin": the charger's input current (BQ25703A IIN, 50 mA steps; "--" when not valid) */
enum { MT_S, MT_PO, MT_SWR, MT_ALC, MT_COMP, MT_ID, MT_VD, MT_VDPA, MT_IIN, MT_N };
#define MQ 65536                                /* Q16: the full scale */

struct needle { int32_t th, v; };               /* position Q16, velocity Q16 per second */
struct meter_def {
    const char *name;
    uint8_t tx;                                 /* 1 = a transmit meter: idle (0) in receive; values only from tests / models */
    int32_t red;                                /* scale position (Q16) where the red zone starts; > MQ = none */
    int nt; int32_t tick[8]; const char *tl[8]; /* scale ticks: readings (units of meter_pos) and their labels */
};
extern const struct meter_def meter_defs[MT_N];
extern const char *const mdyn_name[MDYN_N];

void    needle_step(struct needle *n, int32_t target, int dyn);    /* one 10 ms integration step */
void    needle_steptest(int dyn, int32_t from, int32_t to, int *rise_ms, int *over_pm, int *settle_ms);   /* 10..90 % rise, overshoot per mille of the step, 2 % settling */
int32_t meter_pos(int meter, int32_t value);    /* reading -> Q16 of the scale (S: scale 0..255; Po 0.1 W; SWR x10; ALC %; COMP dB; Id mA; Vd mV) */
void    meter_labels(int meter, int x0, int w, char *row, int cols);   /* the scale's labels on a text row (12 px a column) */

/* ---- S-meter calibration, IARU Region 1 (docs/SMETER_CAL.md, HP 8642B measurements 2026-12-09): dBm = raw / 5.175 + OFF(f)
 * - PRE(f) [pre-amplifier on] + ATT(f) [attenuator on]; S9 = -73 dBm below 30 MHz, -93 dBm from 30 MHz up, 6 dB an S-unit,
 * above S9 in dB. Below raw 30 the reading is the receiver's noise floor: the floor value is shown (flag), not extrapolated.
 * Tenths of a dB throughout (integer). */
#define SM_FLOOR_RAW 30
int  smeter_cal_rows(void);
int  smeter_cal_get(int i, uint32_t *hi, int *off, int *pre, int *att);   /* row i: upper edge Hz, OFF / PRE / ATT x 10 */
int  smeter_row(uint32_t hz);                                   /* the calibration row of a frequency (tests) */
int  smeter_dbm10(uint32_t hz, unsigned raw, int pre, int att, int *floor);   /* calibrated dBm x 10; *floor = 1: at / below the floor */
void smeter_text(uint32_t hz, int dbm10, char *o, int cap);    /* "S7", "S9", "S9+20" (IARU R1) */
int  smeter_scale(uint32_t hz, int dbm10);                      /* the meter scale 0..255 (S1 13, S9 120, S9+60 241) for the needle */
#endif
