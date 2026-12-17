/* open705 product firmware - `digi selftest` (docs/M3_PLAN.md WP1, owner: M3-LEAD): the VFP / NEON path of the digi library on
 * the target - a 1024-point complex FFT (digi_fft, NEON radix-4 core) of a tone at bin 37 must peak at bin 37 with every other bin
 * at least 60 dB down; timed with the RT-core's microsecond clock (MMU / D-cache on vs off shows here). */
#include "dg.h"
#include "dg_priv.h"
#include "api.h"
#include "digi.h"

#define N 1024u
#define BIN 37u
static float st_tab[N], st_z[2u * N] __attribute__((aligned(16)));
uint32_t dg_selftest_us;

int dg_selftest(char *o, int cap)
{
    digi_fft_t f;
    float a = 6.28318530718f * (float)BIN / (float)N, a2 = a * a;
    float c = 1.0f - a2 / 2.0f + a2 * a2 / 24.0f - a2 * a2 * a2 / 720.0f, s = a * (1.0f - a2 / 6.0f + a2 * a2 / 120.0f - a2 * a2 * a2 / 5040.0f);
    float re = 1.0f, im = 0.0f, pk = 0.0f, other = 0.0f;
    uint32_t t0, kmax = 0;
    if (digi_fft_init(&f, N, st_tab)) return dg_fmt(o, cap, "digi selftest: FAILED: digi_fft_init");
    for (uint32_t i = 0; i < N; i++) {
        float r2 = re * c - im * s, i2 = re * s + im * c;
        st_z[2u * i] = re; st_z[2u * i + 1u] = im; re = r2; im = i2;
    }
    t0 = api_time_us();
    digi_fft(&f, st_z);
    dg_selftest_us = api_time_us() - t0;
    for (uint32_t k = 0; k < N; k++) {
        float p = st_z[2u * k] * st_z[2u * k] + st_z[2u * k + 1u] * st_z[2u * k + 1u];
        if (p > pk) { if (pk > other) other = pk; pk = p; kmax = k; } else if (p > other) other = p;
    }
    if (kmax != BIN || !(other * 1e6f < pk))
        return dg_fmt(o, cap, "digi selftest: FAILED: peak bin %u (want %u), peak / next %d", kmax, BIN, other > 0 ? (int)(pk / other) : -1);
    return dg_fmt(o, cap, "digi selftest: OK: FFT %u NEON, peak bin %u, others > 60 dB down, %u us", N, kmax, dg_selftest_us);
}
