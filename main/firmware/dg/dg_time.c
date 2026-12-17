/* open705 product firmware - decoder time (docs/M3_PLAN.md WP3, owner: agent M3-C; main/digi/INTEGRATION.md 6).
 *
 * 1. UTC of the next sample handed to the period decoder (digi_pdec_set_time) = UTC at which the newest IQ set was
 *    complete - the front end's group delay - the IF-DSP's FIR. The arrival time comes from the ring's t_ms stamps filtered
 *    against the pair count (12 000 pairs a second, losses included): ref = the earliest of (t_ms - pairs / 12) since the stream
 *    started, creeping up 1 ms every 100 sets so that a clock drift between the IF-DSP and the CPU is followed. The moment
 *    the RT-core noticed a set (one pass late at worst) is thereby not the time base.
 * 2. Decode-dt servo: the median dt of >= 3 decodes (FT8 / FT4 / Q65; the newest three periods) is the error of our clock
 *    (a signal starting late by dt = our clock is slow by dt... with the sign: new UTC = UTC - median). |median| >= 150 ms
 *    -> TIME_SET source DECODES through the API; then two periods are ignored while the decoder re-aligns. Not when the time
 *    comes from GPS. */
#include <stdint.h>
#include "dg_priv.h"
#include "api.h"

int dg_time_ms_of_day(uint32_t *ms_of_day)
{
    struct o705_utc u;
    if (!api_utc_get(&u)) return 0;
    *ms_of_day = (u.unix_s % 86400u) * 1000u + u.ms;
    return 1;
}

uint32_t dg_utc_day_s(uint32_t tod)
{
    struct o705_utc u;
    uint32_t s;
    if (!api_utc_get(&u)) return 0;
    s = u.unix_s - u.unix_s % 86400u + tod / 1000u;
    if (s > u.unix_s + 3600u) s -= 86400u;              /* a period of yesterday, delivered after midnight */
    return s;
}

/* the arrival reference counts stream PAIRS (12 kS/s, delivered + reported lost by the deframer) since the last reset, so a
 * set missing in the stream (sequence gap) or skipped in the ring does not move the time base; units 1/12 ms, modulo 2^32 */
void dg_time_reset(void) { dg_g.have_ref = 0; dg_g.pairs = 0; }

void dg_time_set_arrival(uint32_t idx, uint32_t t_ms)
{
    uint32_t cand = t_ms * 12u - dg_g.pairs;            /* 1/12 ms clock of pair 0 if this set had no delay */
    int32_t d;
    (void)idx;
    if (!dg_g.have_ref) { dg_g.have_ref = 1; dg_g.ref_ms = cand; dg_g.ref_n = 0; return; }
    d = (int32_t)(cand - dg_g.ref_ms);
    if (d < 0 || d > 24000) { dg_g.ref_ms = cand; dg_g.ref_n = 0; }     /* earlier = better; 2 s late: a stall, start over */
    else if (++dg_g.ref_n >= 100u) { dg_g.ref_n = 0; dg_g.ref_ms += 12u; }   /* creep 1 ms / 5 s: follows a clock drift */
}

void dg_time_feed_done(void)
{
    uint32_t tod, age, delay_ms;
    if (!dg_g.have_ref || !dg_g.pd || !dg_time_ms_of_day(&tod)) return;
    age = (uint32_t)((int32_t)(api_time_ms() * 12u - (dg_g.ref_ms + dg_g.pairs)) / 12);   /* ms since the newest pair arrived */
    if ((int32_t)age < 0) age = 0;
    delay_ms = (uint32_t)(digi_fe_delay(dg_g.fe) * 125.0f + (float)DG_DSP_DELAY_US + 500.0f) / 1000u;   /* 8 kS/s samples -> us -> ms */
    tod = tod + 86400000u - age - delay_ms;
    digi_pdec_set_time(dg_g.pd, tod % 86400000u);
}

/* ---- the servo */
static uint8_t sv_new;
static uint32_t period_ms(void) { return dg_g.pd && dg_g.pd->period_n ? dg_g.pd->period_n / 8u : 15000u; }

void dg_time_result(const digi_result_t *r)
{
    uint32_t i;
    if (!dg_g.pd || !dg_g.servo_on || !dg_g.pd->have_time) return;
    if (dg_g.mode != DG_FT8 && dg_g.mode != DG_FT4 && dg_g.mode != DG_Q65) return;
    if (dg_g.sv_sets && api_time_ms() - dg_g.time_sets_ms < DG_SERVO_HOLD * period_ms()) return;
    if (!(r->dt_s > -5.0f && r->dt_s < 5.0f)) return;
    if (dg_g.sv_n >= DG_SERVO_N) {                      /* full: drop the oldest */
        for (i = 1; i < DG_SERVO_N; i++) { dg_g.sv_dt[i - 1u] = dg_g.sv_dt[i]; dg_g.sv_t[i - 1u] = dg_g.sv_t[i]; }
        dg_g.sv_n--;
    }
    dg_g.sv_dt[dg_g.sv_n] = (int16_t)(r->dt_s * 1000.0f);
    dg_g.sv_t[dg_g.sv_n] = r->t_ms;
    dg_g.sv_n++; dg_g.sv_last_t = r->t_ms; sv_new = 1;
}

void dg_time_period_done(void)
{
    int16_t v[DG_SERVO_N], x;
    uint32_t i, j, n = 0, span = 3u * period_ms();
    int med;
    struct o705_utc u;
    if (!sv_new) return;
    sv_new = 0;
    for (i = 0; i < dg_g.sv_n; i++)                      /* the newest three periods only */
        if ((dg_g.sv_last_t + 86400000u - dg_g.sv_t[i]) % 86400000u < span) v[n++] = dg_g.sv_dt[i];
    if (n < DG_SERVO_MIN) return;
    for (i = 1; i < n; i++) { x = v[i]; for (j = i; j > 0 && v[j - 1u] > x; j--) v[j] = v[j - 1u]; v[j] = x; }
    med = n & 1u ? v[n / 2u] : (v[n / 2u - 1u] + v[n / 2u]) / 2;
    dg_g.sv_n = 0;
    if (med > -DG_SERVO_DT_MS && med < DG_SERVO_DT_MS) return;
    if (!api_utc_get(&u) || u.source == O705_UTC_GPS) return;
    {
        struct o705_time t;
        int64_t ms = (int64_t)u.unix_s * 1000 + u.ms - med;
        t.unix_s = (uint32_t)(ms / 1000); t.ms = (uint16_t)(ms % 1000); t.source = O705_UTC_DECODES; t.rsv = 0;
        if (!api_cmd(O705_MSG_TIME_SET, &t, sizeof t)) return;
    }
    dg_g.time_off_ms = (int16_t)-med; dg_g.sv_sets++; dg_g.time_sets_ms = api_time_ms();
    log_printf("digi: servo: median dt %s%d ms of %u decodes: UTC corrected by %s%d ms (TIME_SET decodes)", DG_SG(med), n, DG_SG(-med));
}
