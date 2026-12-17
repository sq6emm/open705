/* digi_eczas.c - e-CzasPL (225 kHz, 50 bit/s phase modulation, 96-bit frame every 3 s) receiver on complex IQ.
 *
 * feed():  mix by -offset, integrate-and-dump 24 pairs (12 kS/s) / 16 pairs (8 kS/s) -> 500 complex blocks/s (ring).
 * step():  residual NCO + FLL/PLL (the owner's dsp.c logic, in float, at the block rate), carrier phase -> int16 ring,
 *          preamble correlator -> candidate frame -> frame_decode (descramble, RS(15,9) with Chase / erasure retries,
 *          CRC-8) -> timekeeper (three agreeing frames before the clock is declared set) -> fix / result.
 * Demodulator logic: eczas/Firmware/src/core/dsp.c of sq6emm/eCzasPL-TimeReceiver225kHz (MIT, see digi_lft_ecz_cfg.h);
 * the candidate handling follows main/diag/m_lftime_ecz.c.  Own code otherwise.
 * Instance: sizeof(struct ecz) bytes (see the static assert), stack < 3 KB (frame_decode ~1.5 KB).
 */
#include "digi_lft_priv.h"
#include "digi_lft_ecz_cfg.h"
#include "digi_lft_ecz_frame.h"
#include "digi_lft_ecz_tk.h"

#define RING        1024u                 /* complex blocks in the input ring (2 s) */
#define DSP_RING    1024u                 /* phase history (2 s) */
#define TPL_LEN     (PREAMBLE_BITS * SPB) /* 270 */
#define CAND_PRE    8
#define CAND_LEN    (FRAME_BITS * SPB + 2 * CAND_PRE)
#define DEG2PH(d)   ((int16_t)((d) * 65536L / 360))

#define ECZ_N_MIN_S (digi_lf_days2000(2024, 1, 1) * 86400UL)   /* the service started in 2024: earlier dates are garbage */
#define ECZ_N_MAX_S (digi_lf_days2000(2046, 1, 1) * 86400UL)

enum { PLL_ACQ_FLL = 0, PLL_ACQ_FAST, PLL_ACQ_MED, PLL_TRACK };

typedef struct {
    int64_t  start_block;
    int16_t  frac_q15, corr_q10;
    int16_t  ph[CAND_LEN];
} cand_t;

struct ecz {
    digi_lf_cfg_t cfg;
    lft_fe_t fe;
    uint32_t ticks_per_pair, seen_overruns;
    uint64_t consumed;                    /* blocks taken from the ring */
    float    ring[2 * RING];
    /* residual NCO and loop (units: cycles, cycles per block) */
    float    th, fb, fb_range;
    int      state; uint32_t timer;
    double   fll_re, fll_im; float prev_re, prev_im;
    int16_t  lvl0;
    int32_t  lock_err_avg;                /* |err| x 16, ph16 units */
    uint32_t unlock_timer, reacq_blocks;
    float    lock_fb; int have_lock_fb;
    float    amp_avg;
    /* phase ring and correlator */
    int16_t  phr[DSP_RING];
    uint64_t block;
    int32_t  sum_x; uint32_t sum_x2;
    int16_t  tpl[TPL_LEN]; float tpl_norm;
    int      det_state; uint32_t det_count;
    int16_t  c_prev, c_best, c_best_prev, c_best_next;
    uint64_t best_start; int best_next_pending;
    int      cand_ready; uint32_t cand_overrun;
    cand_t   cand;
    frame_scratch_t scratch;
    /* decoding */
    tk_t     tk;
    frame_info_t last_fi; int have_last;
    uint32_t n_cand, n_ok, n_bad, n_not_time, n_conf, n_implausible, n_rejected;
    int16_t  last_snr_db;
    digi_lf_fix_t fix; int have_fix;
};
typedef char ecz_fits[sizeof(struct ecz) <= sizeof(digi_eczas_t) ? 1 : -1];
typedef char ecz_aligned[(sizeof(struct ecz) % 8) == 0 ? 1 : -1];

static const uint8_t PREAMBLE[PREAMBLE_BITS] = {
    0,1,0,1,0,1,0,1,0,1,0,1,0,1,0,1, 0,1,1,0,0,0,0,0, 1,0,1 };

/* loop gains per state, from the owner's integer constants (dsp.c): phase step per error in cycles/cycle
 * (KP / 2^16) and frequency step in cycles per block per cycle of error (KI_Q10 * 20 / (1024 * 2^16)) */
static const float KP[4]  = { 0.f, 5823.f / 65536.f, 2329.f / 65536.f, 1165.f / 65536.f };
static const float KI[4]  = { 0.f, 13250.f * 20.f / (1024.f * 65536.f), 2120.f * 20.f / (1024.f * 65536.f), 530.f * 20.f / (1024.f * 65536.f) };
#define KP_QUIET   (1398.f / 65536.f)
#define KI_QUIET   (763.f * 20.f / (1024.f * 65536.f))
#define FLL_BLOCKS 500
#define FLL_SETTLE (0.15f / 500.f)           /* cycles per block */
#define FAST_BLOCKS 1500
#define MED_BLOCKS  1500
#define UNLOCK_ERR  DEG2PH(25)
#define UNLOCK_BLOCKS 5000
#define REACQ_RANGE (5.0f / 500.f)
#define REACQ_MAX_BLOCKS (600UL * 500UL)
#define LVL0_LEARN_MAX_ERR DEG2PH(10)

static void build_template(struct ecz *d)
{
    int16_t v[TPL_LEN];
    int32_t s = 0; int64_t tt = 0;
    uint8_t prev = 1; int k, i, n = 0;
    for (k = 0; k < PREAMBLE_BITS; k++) {
        int16_t a = prev ? 0 : -16, c = PREAMBLE[k] ? 0 : -16;
        for (i = 0; i < SPB; i++) {
            int16_t f = (int16_t)(2 * i + 1);
            if (f > 2 * RAMP_BLOCKS) f = 2 * RAMP_BLOCKS;
            v[n] = (int16_t)(a + (c - a) * f / (2 * RAMP_BLOCKS));
            s += v[n++];
        }
        prev = PREAMBLE[k];
    }
    for (n = 0; n < TPL_LEN; n++) {
        d->tpl[n] = (int16_t)(TPL_LEN * v[n] - s);
        tt += (int32_t)d->tpl[n] * d->tpl[n];
    }
    d->tpl_norm = (float)tt;
}

int digi_eczas_init(digi_eczas_t *dd, const digi_lf_cfg_t *cfg)
{
    struct ecz *d = (struct ecz *)dd;
    uint32_t fs = cfg ? cfg->fs_in : 0;
    if (!dd || !cfg) return DIGI_ERR_ARG;
    if (fs == 0) fs = 12000;
    if (fs != 12000 && fs != 8000) return DIGI_ERR_ARG;
    if (!lft_in_range(cfg->offset_hz, -4000.f, 4000.f)) return DIGI_ERR_ARG;       /* also NaN / inf */
    memset(d, 0, sizeof *d);
    d->cfg = *cfg; d->cfg.fs_in = fs;
    lft_fe_init(&d->fe, (double)cfg->offset_hz, fs, fs / 500u);
    d->ticks_per_pair = (uint32_t)(FCY_HZ / (long)fs);
    d->fb_range = (cfg->search_hz > 0.f ? (cfg->search_hz <= 100.f ? cfg->search_hz : 100.f) : 40.f) / 500.f;   /* NaN -> default, at most +-100 Hz */
    d->lvl0 = DEG2PH(-32);
    d->state = PLL_ACQ_FLL;
    build_template(d);
    tk_init(&d->tk);
    return 0;
}

void digi_eczas_feed(digi_eczas_t *dd, const int16_t *iq, uint32_t npairs)
{
    struct ecz *d = (struct ecz *)dd;
    if (!d || !iq || !d->fe.R) return;                  /* not initialised */
    lft_fe_feed(&d->fe, d->ring, RING, iq, npairs);
    d->fe.in_n += npairs;
}

void digi_eczas_drop(digi_eczas_t *dd, uint32_t npairs)
{
    struct ecz *d = (struct ecz *)dd;
    if (!d || !d->fe.R || !npairs) return;
    if (npairs <= LFT_DROP_RESTART_S * d->cfg.fs_in) {
        /* zeros on the time line: the loop coasts, the timekeeper keeps counting (as through a ring overrun) */
        lft_fe_drop(&d->fe, d->ring, RING, npairs);
        d->fe.in_n += npairs;
    } else {
        /* a long outage: start again (carrier, frames, timekeeper); the pair count, and with it the time stamps
         * of later fixes, goes on */
        digi_lf_cfg_t cfg = d->cfg;
        uint64_t in_n = d->fe.in_n + npairs;
        uint32_t ov = d->fe.overruns + 1u;
        uint32_t nc = d->n_cand, nok = d->n_ok, nb = d->n_bad, nnt = d->n_not_time, ncf = d->n_conf, ni = d->n_implausible, nr = d->n_rejected;
        digi_eczas_init(dd, &cfg);
        d->fe.in_n = in_n; d->fe.overruns = ov; d->seen_overruns = ov;
        d->fe.wr = d->fe.rd = d->consumed = d->block = in_n / d->fe.R;
        d->fe.cnt = (uint32_t)(in_n % d->fe.R);
        d->n_cand = nc; d->n_ok = nok; d->n_bad = nb; d->n_not_time = nnt; d->n_conf = ncf; d->n_implausible = ni; d->n_rejected = nr;
    }
}

/* ---- correlator / detector (dsp.c) ---- */
static int16_t correlate(const struct ecz *d, uint32_t start)
{
    int32_t num = 0, e; int64_t en; float c; int k;
    for (k = 0; k < TPL_LEN; k++) num += (int32_t)d->tpl[k] * (d->phr[(start + (uint32_t)k) & (DSP_RING - 1)] >> 4);
    if (num <= 0) return 0;
    en = (int64_t)TPL_LEN * d->sum_x2 - (int64_t)d->sum_x * d->sum_x;
    if (en <= 0) return 0;
    c = (float)num / dm_sqrtf(d->tpl_norm * (float)en / TPL_LEN);
    e = (int32_t)(c * 1024.0f);
    return (int16_t)(e > 1024 ? 1024 : e);
}

static void detector(struct ecz *d)
{
    uint64_t n = d->block, s;
    int16_t c;
    if (n < TPL_LEN) return;
    s = n - (TPL_LEN - 1);
    c = correlate(d, (uint32_t)s);
    switch (d->det_state) {
    case 0:
        if (c >= DET_THRESHOLD_Q10) {
            d->det_state = 1; d->det_count = 0; d->c_best = c; d->c_best_prev = d->c_prev;
            d->best_start = s; d->best_next_pending = 1;
        }
        break;
    case 1:
        if (d->best_next_pending) { d->c_best_next = c; d->best_next_pending = 0; }
        if (c > d->c_best) { d->c_best_prev = d->c_prev; d->c_best = c; d->best_start = s; d->best_next_pending = 1; }
        if (++d->det_count >= TPL_LEN && !d->best_next_pending) d->det_state = 2;
        break;
    default:
        if (n >= d->best_start + CAND_LEN - CAND_PRE - 1) {
            if (!d->cand_ready) {
                cand_t *cd = &d->cand;
                uint32_t first = (uint32_t)(d->best_start - CAND_PRE), k;
                int32_t den = 2L * (d->c_best_prev - 2L * d->c_best + d->c_best_next), frac = 0;
                if (den < 0) frac = ((int32_t)(d->c_best_prev - d->c_best_next) * 32768) / den;
                if (frac > 16384) frac = 16384;
                if (frac < -16384) frac = -16384;
                for (k = 0; k < CAND_LEN; k++) cd->ph[k] = d->phr[(first + k) & (DSP_RING - 1)];
                cd->start_block = (int64_t)d->best_start; cd->frac_q15 = (int16_t)frac; cd->corr_q10 = d->c_best;
                d->cand_ready = 1;
            } else d->cand_overrun++;
            d->det_state = 0;
        }
        break;
    }
    d->c_prev = c;
}

/* ---- loop (dsp.c pll_update, float NCO) ---- */
static void pll_update(struct ecz *d, int16_t ph, float re, float im)
{
    int32_t err;
    if (d->state == PLL_ACQ_FLL) {
        d->fll_re += (double)re * d->prev_re + (double)im * d->prev_im;
        d->fll_im += (double)im * d->prev_re - (double)re * d->prev_im;
        d->prev_re = re; d->prev_im = im;
        if (++d->timer >= FLL_BLOCKS) {
            float df = dm_atan2f((float)d->fll_im, (float)d->fll_re) * (1.0f / DM_2PI);   /* cycles per block */
            d->fb += df;
            if (d->fb > d->fb_range) d->fb = d->fb_range;
            if (d->fb < -d->fb_range) d->fb = -d->fb_range;
            d->fll_re = d->fll_im = 0; d->timer = 0;
            if (df < FLL_SETTLE && df > -FLL_SETTLE) d->state = PLL_ACQ_FAST;
        }
        return;
    }
    if (ph > d->lvl0 / 2) err = ph;
    else {
        err = (int32_t)ph - d->lvl0;
        if (d->state == PLL_TRACK && (d->lock_err_avg >> 4) < LVL0_LEARN_MAX_ERR) {
            int32_t l = d->lvl0 + (err >> 8);
            if (l > DEG2PH(-18)) l = DEG2PH(-18);
            if (l < DEG2PH(-60)) l = DEG2PH(-60);
            d->lvl0 = (int16_t)l;
        }
    }
    {
        float e = (float)err * (1.0f / 65536.0f), kp, ki;
        if (d->state == PLL_TRACK && (d->lock_err_avg >> 4) < LVL0_LEARN_MAX_ERR) { kp = KP_QUIET; ki = KI_QUIET; }
        else { kp = KP[d->state]; ki = KI[d->state]; }
        d->th += kp * e; d->fb += ki * e;
    }
    if (d->fb > d->fb_range) d->fb = d->fb_range;
    if (d->fb < -d->fb_range) d->fb = -d->fb_range;
    if (d->have_lock_fb && d->state != PLL_TRACK) {
        if (d->fb > d->lock_fb + REACQ_RANGE) d->fb = d->lock_fb + REACQ_RANGE;
        if (d->fb < d->lock_fb - REACQ_RANGE) d->fb = d->lock_fb - REACQ_RANGE;
        if (++d->reacq_blocks > REACQ_MAX_BLOCKS) {
            d->have_lock_fb = 0; d->state = PLL_ACQ_FLL; d->timer = 0; d->fll_re = d->fll_im = 0; d->fb = 0;
            return;
        }
    }
    ++d->timer;
    if (d->state == PLL_ACQ_FAST && d->timer >= FAST_BLOCKS) { d->state = PLL_ACQ_MED; d->timer = 0; }
    else if (d->state == PLL_ACQ_MED && d->timer >= MED_BLOCKS) { d->state = PLL_TRACK; d->timer = 0; }
    d->lock_err_avg += (((err < 0 ? -err : err) << 4) - d->lock_err_avg) >> 9;
    if (d->state == PLL_TRACK && (d->lock_err_avg >> 4) < LVL0_LEARN_MAX_ERR) {
        if (!d->have_lock_fb) { d->lock_fb = d->fb; d->have_lock_fb = 1; }
        d->lock_fb += (d->fb - d->lock_fb) * (1.0f / 1024.0f);
        d->reacq_blocks = 0;
    }
    if (d->state == PLL_TRACK) {
        if ((d->lock_err_avg >> 4) > UNLOCK_ERR) {
            if (++d->unlock_timer > UNLOCK_BLOCKS) {
                d->timer = 0; d->unlock_timer = 0;
                if (d->have_lock_fb) { d->state = PLL_ACQ_FAST; d->fb = d->lock_fb; }
                else { d->state = PLL_ACQ_FLL; d->fll_re = d->fll_im = 0; d->fb = 0; }
            }
        } else d->unlock_timer = 0;
    }
}

static void block(struct ecz *d, float re0, float im0)
{
    float cs, sn, re, im;
    int16_t ph, old, xs;
    uint32_t idx;
    /* derotate by the residual NCO (phase d->th, cycles) */
    dm_sincos_u32((uint32_t)(d->th * 4294967040.0f), &sn, &cs);
    re = re0 * cs + im0 * sn;                 /* z * exp(-j th) */
    im = im0 * cs - re0 * sn;
    ph = (int16_t)dm_iround(dm_atan2f(im, re) * (65536.0f / DM_2PI));
    if (ph == -32768) ph = -32767;
    d->amp_avg += (dm_sqrtf(re * re + im * im) - d->amp_avg) * (1.0f / 64.0f);
    {   float t = d->th + d->fb;              /* NCO moves on (the loop update below adds its correction) */
        d->th = t - dm_floorf(t); }
    if (re0 != 0.f || im0 != 0.f) pll_update(d, ph, re, im);      /* (an all-zero block is a gap) */
    d->th -= dm_floorf(d->th);
    d->block++;
    idx = (uint32_t)d->block & (DSP_RING - 1);
    d->phr[idx] = ph;
    xs = (int16_t)(ph >> 4);
    d->sum_x += xs; d->sum_x2 += (uint32_t)((int32_t)xs * xs);
    if (d->block >= TPL_LEN) {
        old = (int16_t)(d->phr[(idx - TPL_LEN) & (DSP_RING - 1)] >> 4);
        d->sum_x -= old; d->sum_x2 -= (uint32_t)((int32_t)old * old);
    }
    detector(d);
}

/* ---- candidates -> time ---- */
static uint8_t flags_of(const frame_info_t *f) { return (uint8_t)(f->ls | f->lss << 1 | f->tzc << 2 | (f->sk & 1) << 3 | (f->sk >> 1) << 4); }

static float cn0_db(const struct ecz *d)
{
    float m = (float)(d->lock_err_avg >> 4);
    if (d->state == PLL_ACQ_FLL) return 0.f;
    if (m < 1.f) m = 1.f;
    return 10.0f * dm_log10f(1.7315e10f / (m * m));
}

static void emit(struct ecz *d, int64_t tick, const frame_info_t *fi, int confirmed)
{
    digi_lf_fix_t *f = &d->fix;
    digi_result_t r;
    int64_t smp = tick / (int64_t)d->ticks_per_pair;
    float fr = (float)(tick - smp * (int64_t)d->ticks_per_pair) / (float)d->ticks_per_pair;
    if (fr > 0.5f) { smp++; fr -= 1.0f; }
    memset(f, 0, sizeof *f);
    f->utc_s = 3u * fi->n3; f->sample = (uint64_t)smp; f->frac = fr;
    f->flags = (uint8_t)((fi->tz >= 2 ? DIGI_LF_DST : 0) | (fi->tzc ? DIGI_LF_ZONE_ANN : 0) | (fi->ls ? DIGI_LF_LEAP_ANN : 0) | (fi->lss ? DIGI_LF_LEAP_NEG : 0));
    f->tz_hours = (int8_t)fi->tz;
    f->freq_err_hz = d->fb * 500.0f;
    f->cn0_dbhz = cn0_db(d);
    f->am_ok = f->pm_ok = 0; f->agree = 255; f->confirmed = (uint8_t)confirmed;
    /* single-frame timing: ~1 / (SNR amplitude) of a 16 ms slew plus the 2 ms block grid; coarse figure from the frame SNR */
    {   float s = (float)fi->snr_db; if (s < -6.f) s = -6.f; if (s > 30.f) s = 30.f;
        f->accuracy_us = 400.0f + 6000.0f * dm_expf(-0.12f * (s + 6.0f)); }
    f->quality = (int16_t)(confirmed ? 60 : 30);
    if (fi->snr_db > 0) f->quality = (int16_t)(f->quality + (fi->snr_db > 40 ? 40 : fi->snr_db));
    if (f->quality > 100) f->quality = 100;
    d->have_fix = 1;
    if (!confirmed && !(d->cfg.flags & DIGI_LF_FIX_UNCONFIRMED)) return;
    if (d->cfg.on_fix) d->cfg.on_fix(d->cfg.fix_user, f);
    if (d->cfg.on_result) {
        static const char *const zn[4] = { "UTC", "CET", "CEST", "UTC+3" };
        memset(&r, 0, sizeof r);
        r.mode = DIGI_ECZAS; r.flags = f->flags; r.quality = f->quality;
        lft_zone_text(r.text, f->utc_s, zn[fi->tz & 3]);
        r.snr_db = f->cn0_dbhz - 34.0f; r.freq_hz = d->cfg.offset_hz + f->freq_err_hz;
        r.aux = (int32_t)f->utc_s;
        d->cfg.on_result(d->cfg.user, &r);
    }
}

/* a frame that failed to decode, compared with the frame the SET clock expects now */
static int confirm_expected(struct ecz *d, int64_t tick, int64_t *tick_out, frame_info_t *fe_out)
{
    uint32_t n3p; uint8_t bits[FRAME_BITS]; int32_t tq = 0; frame_info_t fe; tk_result_t r;
    if (!d->tk.synced || !d->have_last) return 0;
    if (!tk_expected_n3(&d->tk, tick, &n3p)) return 0;
    frame_build(n3p, d->last_fi.tz, flags_of(&d->last_fi), bits);
    if (frame_confirm(d->cand.ph + CAND_PRE, bits, &tq, &d->scratch) < CONFIRM_MIN_Q10) return 0;
    fe = d->last_fi; fe.n3 = n3p;
    *tick_out = tick + (int64_t)tq * TICKS_PER_BLOCK / 32768;
    r = tk_frame(&d->tk, *tick_out, &fe);
    if (r != TK_ACCEPTED) return 0;
    *fe_out = fe;
    return 1;
}

static void work(struct ecz *d)
{
    cand_t *c = &d->cand;
    frame_info_t fi, fe;
    frame_status_t st;
    int64_t base, t2;
    memset(&fi, 0, sizeof fi);
    st = frame_decode(c->ph + CAND_PRE, &fi, &d->scratch);
    base = (c->start_block - 1) * TICKS_PER_BLOCK;
    d->n_cand++;
    if (st == FR_OK) {
        int64_t tick = base + (int64_t)fi.timing_q15 * TICKS_PER_BLOCK / 32768;
        d->last_snr_db = fi.snr_db;
        if (3UL * fi.n3 < ECZ_N_MIN_S || 3UL * fi.n3 >= ECZ_N_MAX_S || (fi.rs_fixed >= 2 && fi.snr_db <= -3)) {
            d->n_implausible++;
        } else {
            tk_result_t r = tk_frame(&d->tk, tick, &fi);
            d->n_ok++;
            if (r == TK_ACCEPTED || r == TK_SYNCED || r == TK_STEPPED) { d->last_fi = fi; d->have_last = 1; emit(d, tick, &fi, 1); }
            else if (r == TK_REJECTED) d->n_rejected++;
            else emit(d, tick, &fi, 0);            /* candidate: three agreeing frames not yet seen */
        }
    } else if (st == FR_UNCORRECTABLE && confirm_expected(d, base, &t2, &fe)) {
        d->n_conf++;
        emit(d, t2, &fe, 1);
    } else if (st == FR_NOT_TIME) d->n_not_time++;
    else d->n_bad++;
    d->cand_ready = 0;
}

int digi_eczas_step(digi_eczas_t *dd, uint32_t budget)
{
    struct ecz *d = (struct ecz *)dd;
    uint32_t left = budget ? budget * 500u : 500u, n;
    if (d->fe.overruns != d->seen_overruns) d->seen_overruns = d->fe.overruns;   /* lost blocks are filled with zeros below */
    if (d->cand_ready) { work(d); if (left > 1500u) left -= 1500u; else left = 1u; }
    while (left && d->consumed < d->fe.wr) {
        uint32_t k = (uint32_t)(d->consumed & (RING - 1));
        if (d->consumed < d->fe.rd) block(d, 0.f, 0.f);              /* a gap: zeros keep the time line */
        else block(d, d->ring[2 * k], d->ring[2 * k + 1]);
        d->consumed++; left--;
        tk_maintain(&d->tk, (int64_t)d->consumed * TICKS_PER_BLOCK);
        if (d->cand_ready) { work(d); if (left > 1500u) left -= 1500u; else left = 1u; }
    }
    n = (uint32_t)(d->fe.wr - d->consumed);
    d->fe.rd = d->consumed;              /* the producer may overwrite what has been taken */
    return n || d->cand_ready ? DIGI_BUSY : DIGI_IDLE;
}

int digi_eczas_get_fix(const digi_eczas_t *dd, digi_lf_fix_t *fix)
{
    const struct ecz *d = (const struct ecz *)dd;
    if (!d->have_fix || !d->fix.confirmed) return 0;
    *fix = d->fix;
    return 1;
}

void digi_eczas_stats(const digi_eczas_t *dd, digi_lf_stats_t *s)
{
    const struct ecz *d = (const struct ecz *)dd;
    memset(s, 0, sizeof *s);
    s->in_pairs = d->fe.in_n; s->overruns = d->fe.overruns;
    s->minutes = d->n_ok; s->confirmed = d->n_ok + d->n_conf - d->n_rejected; s->failed = d->n_bad;
    s->cn0_dbhz = cn0_db(d); s->freq_err_hz = d->fb * 500.0f;
    s->state = d->tk.synced ? 4 : (d->state == PLL_TRACK ? 1 : 0);
}
