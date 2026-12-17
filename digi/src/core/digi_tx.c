/* SPDX-License-Identifier: GPL-3.0-or-later
 * digi_tx.c - message -> channel symbols (owner's encoders, ft8_lib) and the rate-independent modulator.
 * (GPL because it links the WSJT-X-derived JT4 / WSPR message packers.)
 */
#include "digi.h"
#include "digi_math.h"
#include "ft8/ft8/message.h"
#include "ft8/ft8/encode.h"
#include "ft8/ft8/constants.h"
#include "wsprenc.h"
#include "jt4enc.h"
#include "pi4enc.h"
#include "q65enc.h"

static void tx_clear(digi_txmsg_t *m)
{
    uint8_t *z = (uint8_t *)m;
    for (uint32_t i = 0; i < sizeof *m; i++) z[i] = 0;
}

static int ftx_pack(const char *msg, ftx_message_t *fm)
{
    if (!msg) return DIGI_ERR_ARG;
    ftx_message_init(fm);
    return ftx_message_encode(fm, 0, msg) == FTX_MESSAGE_RC_OK ? 0 : DIGI_ERR_MSG;
}

int digi_tx_ft8(digi_txmsg_t *m, const char *msg)
{
    ftx_message_t fm;
    if (!m) return DIGI_ERR_ARG;
    tx_clear(m);
    int rc = ftx_pack(msg, &fm);
    if (rc) return rc;
    ft8_encode(fm.payload, m->tones);
    m->mode = DIGI_FT8; m->nsym = FT8_NN; m->ntones = 8; m->gfsk_edge = 1;
    m->sym_s = 0.16; m->df_hz = 6.25; m->bt = 2.0f; m->ramp_s = 0.02f;         /* WSJT-X gen_ft8wave: nsps/8 */
    m->period_ms = 15000; m->start_ms = 500;
    return 0;
}

int digi_tx_ft4(digi_txmsg_t *m, const char *msg)
{
    ftx_message_t fm;
    if (!m) return DIGI_ERR_ARG;
    tx_clear(m);
    int rc = ftx_pack(msg, &fm);
    if (rc) return rc;
    ft4_encode(fm.payload, m->tones);                    /* 105 slots: ramp, 103 symbols, ramp */
    m->mode = DIGI_FT4; m->nsym = FT4_NN; m->ntones = 4; m->gfsk_edge = 0;
    m->sym_s = 0.048; m->df_hz = 12000.0 / 576.0; m->bt = 1.0f; m->ramp_s = 0.048f;   /* gen_ft4wave: one symbol */
    m->period_ms = 7500; m->start_ms = 500;
    return 0;
}

int digi_tx_wspr(digi_txmsg_t *m, const char *msg)
{
    if (!m || !msg) return DIGI_ERR_ARG;
    tx_clear(m);
    if (wspr_pack_message(msg, m->tones) != 0) return DIGI_ERR_MSG;
    m->mode = DIGI_WSPR; m->nsym = WSPR_NSYM; m->ntones = 4;
    m->sym_s = 8192.0 / 12000.0; m->df_hz = 12000.0 / 8192.0; m->ramp_s = 0.005f;
    m->period_ms = 120000; m->start_ms = 1000;
    return 0;
}

int digi_tx_jt4(digi_txmsg_t *m, const char *msg, int submode)
{
    static const uint8_t mult[7] = { 1, 2, 4, 9, 18, 36, 72 };
    if (!m || !msg || submode < 0 || submode > 6) return DIGI_ERR_ARG;
    tx_clear(m);
    if (jt4_encode_std(msg, m->tones) != 0 && jt4_encode(msg, m->tones) != 0) return DIGI_ERR_MSG;
    m->mode = DIGI_JT4; m->nsym = JT4_NSYM; m->ntones = 4;
    m->sym_s = 2520.0 / 11025.0; m->df_hz = 4.375 * mult[submode]; m->ramp_s = 0.005f;
    m->period_ms = 60000; m->start_ms = 1000;
    return 0;
}

int digi_tx_pi4(digi_txmsg_t *m, const char *msg)
{
    if (!m || !msg) return DIGI_ERR_ARG;
    tx_clear(m);
    if (pi4enc_symbols(msg, m->tones) != 0) return DIGI_ERR_MSG;
    m->mode = DIGI_PI4; m->nsym = PI4_NSYM; m->ntones = 4;
    m->sym_s = 1.0 / 6.0; m->df_hz = 234.375; m->ramp_s = 0.005f;
    m->period_ms = 60000; m->start_ms = 0;
    return 0;
}

int digi_tx_q65(digi_txmsg_t *m, const char *msg, int period_s, int submode)
{
    if (!m || !msg || submode < 0 || submode > 4 || !q65_period_ms(period_s)) return DIGI_ERR_ARG;
    tx_clear(m);
    if (q65_encode(msg, m->tones) != 0) return DIGI_ERR_MSG;
    m->mode = DIGI_Q65; m->nsym = Q65_NSYM; m->ntones = 65;
    m->sym_s = (double)q65_tx_samples(period_s) / (8000.0 * Q65_NSYM);          /* nsps(12 k) / 12000 */
    m->df_hz = (double)(1 << submode) / m->sym_s; m->ramp_s = 0.005f;
    m->period_ms = q65_period_ms(period_s); m->start_ms = q65_tx_start_ms(period_s);
    return 0;
}

uint32_t digi_tx_wait_ms(const digi_txmsg_t *m, uint32_t utc_ms_of_day, uint32_t late_ok_ms)
{
    if (!m || m->period_ms == 0) return 0;               /* not a packed message */
    uint32_t p = (utc_ms_of_day % 86400000u + m->period_ms - m->start_ms % m->period_ms) % m->period_ms;   /* ms since the last start */
    if (p <= late_ok_ms) return 0;
    return m->period_ms - p;
}

/* ---------------------------------------------------------------------------------------------- modulator */
int digi_mod_init(digi_mod_t *o, const digi_txmsg_t *m, double fs_hz, double f0_hz, float level)
{
    if (!o || !m || m->nsym == 0 || m->nsym > DIGI_TX_MAXSYM || m->ntones == 0) return DIGI_ERR_ARG;
    /* every comparison is written so that NaN fails it: rate 1 kS/s .. 100 MS/s, symbol length and spacing sane */
    if (!(fs_hz >= 1000.0 && fs_hz <= 1.0e8) || !(m->sym_s > 0.0 && m->sym_s < 1.0e4) || !(m->df_hz >= 0.0 && m->df_hz < 1.0e8)) return DIGI_ERR_ARG;
    if (!(m->bt >= 0.0f && m->bt <= 100.0f) || !(m->ramp_s >= 0.0f && m->ramp_s < 1.0e4f)) return DIGI_ERR_ARG;   /* inf / NaN made erf(NaN) (fuzz finding) */
    double fmax = f0_hz + m->df_hz * (double)(m->ntones - 1);
    if (!(fmax < 0.5 * fs_hz) || !(f0_hz > -0.5 * fs_hz)) return DIGI_ERR_ARG;
    if (!((double)m->nsym * m->sym_s * fs_hz < 4294967040.0)) return DIGI_ERR_ARG;      /* the sample counter is 32 bits */
    o->m = m; o->fs = fs_hz; o->sps = m->sym_s * fs_hz; o->f0 = f0_hz;
    o->n = 0; o->phase = 0;
    double tot = (double)m->nsym * o->sps;
    o->nsamp = (uint32_t)tot; if ((double)o->nsamp < tot) o->nsamp++;
    o->level = level > 0.0f ? (level > 32767.0f ? 32767.0f : level) : 20000.0f;
    return 0;
}

uint32_t digi_mod_total(const digi_mod_t *o) { return o->nsamp; }

/* one sample: advance the phase; returns the envelope, *hz the instantaneous frequency */
static float mod_step(digi_mod_t *o, float *hz)
{
    const digi_txmsg_t *m = o->m;
    double u = (double)o->n / o->sps;                    /* symbol time */
    int k = (int)u;
    if (k >= m->nsym) k = m->nsym - 1;
    float fr = (float)(u - (double)k), t = (float)m->tones[k];
    if (m->bt > 0.0f) {                                  /* GFSK: step response G(d) = (1 + erf(c bt d)) / 2 at each boundary */
        const float cb = 5.336446f * m->bt;              /* pi * sqrt(2 / ln 2) */
        if (fr < 0.5f) {
            float prev = k > 0 ? (float)m->tones[k - 1] : (m->gfsk_edge ? t : 0.0f);
            if (prev != t) t += (prev - t) * 0.5f * (1.0f - dm_erff(cb * fr));
        } else {
            float next = k + 1 < m->nsym ? (float)m->tones[k + 1] : (m->gfsk_edge ? t : 0.0f);
            if (next != t) t += (next - t) * 0.5f * (1.0f + dm_erff(cb * (fr - 1.0f)));
        }
    }
    double f = o->f0 + m->df_hz * (double)t;
    *hz = (float)f;
    double inc = f / o->fs * 4294967296.0;
    o->phase += (uint32_t)(int64_t)(inc >= 0 ? inc + 0.5 : inc - 0.5);
    float env = 1.0f;
    float ramp = m->ramp_s * (float)o->fs;
    if (ramp >= 1.0f) {
        float a = (float)o->n, b = (float)(o->nsamp - 1u - o->n);
        float x = a < b ? a : b;
        if (x < ramp) { float s = dm_sinf(0.5f * DM_PI * x / ramp); env = s * s; }
    }
    o->n++;
    return env;
}

uint32_t digi_mod_audio(digi_mod_t *o, int16_t *out, uint32_t n)
{
    uint32_t i = 0;
    for (; i < n && o->n < o->nsamp; i++) {
        float s, c, hz;
        dm_sincos_u32(o->phase, &s, &c);
        float env = mod_step(o, &hz);
        out[i] = (int16_t)dm_iround(o->level * env * s);
    }
    return i;
}

uint32_t digi_mod_iq(digi_mod_t *o, int16_t *iq, uint32_t n)
{
    uint32_t i = 0;
    for (; i < n && o->n < o->nsamp; i++) {
        float s, c, hz;
        dm_sincos_u32(o->phase, &s, &c);
        float env = mod_step(o, &hz);
        iq[2 * i] = (int16_t)dm_iround(o->level * env * c);
        iq[2 * i + 1] = (int16_t)dm_iround(o->level * env * s);
    }
    return i;
}

uint32_t digi_mod_freq(digi_mod_t *o, float *hz, float *env, uint32_t n)
{
    uint32_t i = 0;
    for (; i < n && o->n < o->nsamp; i++) {
        float f, e = mod_step(o, &f);
        hz[i] = f;
        if (env) env[i] = e;
    }
    return i;
}
