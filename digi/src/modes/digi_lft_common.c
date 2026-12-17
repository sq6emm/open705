/* digi_lft_common.c - shared by the DCF77 and e-CzasPL decoders: IQ front end (mixer + boxcar), civil date, text.
 * Own code.  No libm, no file-scope mutable state. */
#include "digi_lft_priv.h"

void lft_fe_init(lft_fe_t *f, double offset_hz, uint32_t fs_in, uint32_t R)
{
    double s, c, w = 6.283185307179586 * offset_hz / (double)fs_in;
    memset(f, 0, sizeof *f);
    dm_sincos(w, &s, &c);
    f->pre = 1.0f; f->pim = 0.0f;
    f->sre = (float)c; f->sim = (float)-s;
    f->R = R;
}

void lft_fe_feed(lft_fe_t *f, float *ring, uint32_t n, const int16_t *iq, uint32_t npairs)
{
    float pre = f->pre, pim = f->pim, sre = f->sre, sim = f->sim, ar = f->are, ai = f->aim;
    uint32_t cnt = f->cnt, R = f->R, mask = n - 1;
    const float inv = 1.0f / (float)R;
    while (npairs--) {
        float i = (float)iq[0], q = (float)iq[1];
        iq += 2;
        ar += i * pre - q * pim;
        ai += i * pim + q * pre;
        {   float t = pre * sre - pim * sim;
            pim = pre * sim + pim * sre; pre = t; }
        if (++cnt == R) {
            float m = 1.5f - 0.5f * (pre * pre + pim * pim);      /* renormalise (Newton step of 1/|p|) */
            pre *= m; pim *= m;
            if (f->wr - f->rd >= n) { f->rd = f->wr - n + 1; f->overruns++; }
            ring[2 * (f->wr & mask)] = ar * inv;
            ring[2 * (f->wr & mask) + 1] = ai * inv;
            f->wr++;
            ar = ai = 0; cnt = 0;
        }
    }
    f->pre = pre; f->pim = pim; f->are = ar; f->aim = ai; f->cnt = cnt;
}

void lft_fe_drop(lft_fe_t *f, float *ring, uint32_t n, uint32_t npairs)
{
    const uint32_t R = f->R, mask = n - 1;
    const float inv = 1.0f / (float)R;
    uint32_t left = npairs;
    if (!npairs) return;
    while (left) {                                      /* zeros add nothing: only the block boundaries matter */
        uint32_t need = R - f->cnt;
        if (left < need) { f->cnt += left; break; }
        left -= need; f->cnt = 0;
        if (f->wr - f->rd >= n) { f->rd = f->wr - n + 1; f->overruns++; }
        ring[2 * (f->wr & mask)] = f->are * inv;
        ring[2 * (f->wr & mask) + 1] = f->aim * inv;
        f->wr++;
        f->are = f->aim = 0;
    }
    {   /* mixer phase: phasor *= step^npairs (square and multiply, in double), renormalised */
        double br = (double)f->sre, bi = (double)f->sim, pr = 1.0, pi = 0.0, m;
        uint32_t e = npairs;
        while (e) {
            double t;
            if (e & 1u) { t = pr * br - pi * bi; pi = pr * bi + pi * br; pr = t; }
            t = br * br - bi * bi; bi = 2.0 * br * bi; br = t;
            m = 1.5 - 0.5 * (br * br + bi * bi); br *= m; bi *= m;
            e >>= 1;
        }
        m = 1.5 - 0.5 * (pr * pr + pi * pi); pr *= m; pi *= m;
        {   double t = (double)f->pre * pr - (double)f->pim * pi;
            f->pim = (float)((double)f->pre * pi + (double)f->pim * pr); f->pre = (float)t; }
        {   float q = f->pre * f->pre + f->pim * f->pim;
            if (!(q > 0.5f && q < 2.0f)) { f->pre = 1.0f; f->pim = 0.0f; } }
    }
}

/* ------------------------------------------------------------------------------------------------ dates */
static int leap_year(int y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }

uint32_t digi_lf_days2000(int y, int mo, int d)
{
    static const uint16_t cum[12] = { 0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334 };
    int yy = y - 2000;
    uint32_t n = (uint32_t)yy * 365u + (uint32_t)((yy + 3) / 4) - (uint32_t)((yy + 99) / 100) + (uint32_t)((yy + 399) / 400);
    n += cum[(mo - 1) % 12] + (mo > 2 && leap_year(y) ? 1u : 0u);
    return n + (uint32_t)(d - 1);
}

void digi_lf_civil(uint32_t utc_s, int *y, int *mo, int *d, int *h, int *mi, int *s)
{
    uint32_t days = utc_s / 86400u, rem = utc_s % 86400u;
    int yy = 2000 + (int)(days / 366u);
    static const uint8_t dim[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    int m = 1;
    while (digi_lf_days2000(yy + 1, 1, 1) <= days) yy++;
    days -= digi_lf_days2000(yy, 1, 1);
    for (;;) {
        uint32_t l = dim[m - 1] + (m == 2 && leap_year(yy) ? 1u : 0u);
        if (days < l) break;
        days -= l; m++;
    }
    *y = yy; *mo = m; *d = (int)days + 1;
    *h = (int)(rem / 3600u); *mi = (int)(rem / 60u % 60u); *s = (int)(rem % 60u);
}

void lft_zone_text(char *out, uint32_t utc_s, const char *zone)
{
    int y, mo, d, h, mi, s, k = 0;
    digi_lf_civil(utc_s, &y, &mo, &d, &h, &mi, &s);
    #define PUT2(v) do { out[k++] = (char)('0' + (v) / 10); out[k++] = (char)('0' + (v) % 10); } while (0)
    out[k++] = (char)('0' + y / 1000); out[k++] = (char)('0' + y / 100 % 10); PUT2(y % 100);
    out[k++] = '-'; PUT2(mo); out[k++] = '-'; PUT2(d); out[k++] = ' ';
    PUT2(h); out[k++] = ':'; PUT2(mi); out[k++] = ':'; PUT2(s); out[k++] = 'Z';
    if (zone && zone[0]) { out[k++] = ' '; while (*zone && k < 42) out[k++] = *zone++; }
    out[k] = 0;
    #undef PUT2
}

int lft_db10(float num, float den)
{
    if (num <= 0.0f) return -99;
    if (den <= 0.0f) return 99;
    return dm_iround(10.0f * dm_log10f(num / den));
}

/* DCF77 pseudo-random sequence (PTB-Mitteilungen 114 (2004) 4.3): begins 00000100011000010011100101010110000...
 * Chip 0 is 0, the 9-stage register (taps 5, 9) delivers chips 1 .. 511 (from the owner's firmware/common/dcf.c). */
void digi_dcf77_prn(uint8_t chips[512])
{
    int sr = 0, b1 = 1, k;
    chips[0] = 0;
    for (k = 1; k < 512; k++) {
        sr = ((sr << 1) | b1) & 0x1FF;
        b1 = ((sr >> 4) & 1) ^ ((sr >> 8) & 1);
        chips[k] = (uint8_t)b1;
    }
}
