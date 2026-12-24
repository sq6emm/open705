/* open705 - module "RADE": the RADE V2 receiver (demodulator + decoder, rade_c) and the quarter-width FARGAN voice of ezDV, int8 weights
 * (main/rade/README.md). The weights are the data pack RADEW: they do not fit the module arena. GPL-3.0-or-later (the parts: BSD). */
#include <string.h>
#include <math.h>
#include <arm_neon.h>
#include "o705mod.h"
#include "rade_mod.h"
#include "nnet_q8.h"
#include "lpcnet.h"
#include "fargan.h"
#include "rade_rx_v2.h"
extern int q8_pld;
void rade_rt_reset(void);
struct st { rade_rx_v2_state rx; FARGANState fg; RADE_COMP in[512]; float lat[RADE_V2_LATENT_DIM], feat[RADE_FRAMES * NB_TOTAL_FEATURES]; };

static int s_open(void *p, const void *w)
{
    struct st *s = p;
    float z[FARGAN_CONT_SAMPLES], f[5 * NB_TOTAL_FEATURES];
    rade_rt_reset();
    if (q8_models_bind(w, q8_models_size)) return -1;
    memset(s, 0, sizeof *s); memset(z, 0, sizeof z); memset(f, 0, sizeof f);
    if (rade_rx_v2_nin_max() > 512 || rade_rx_v2_n_features_out() != RADE_FRAMES * NB_TOTAL_FEATURES) return -2;
    if (rade_rx_v2_init(&s->rx, 1)) return -3;
    fargan_init(&s->fg);
    fargan_cont(&s->fg, z, f);
    return 0;
}
static int s_nin(void *p) { return rade_rx_v2_nin(&((struct st *)p)->rx); }
static int s_demod(void *p, const int16_t *x)
{
    struct st *s = p; int n = rade_rx_v2_nin(&s->rx);
    for (int i = 0; i < n; i++) { s->in[i].real = x[i] * (1.0f / 32768.0f); s->in[i].imag = 0.0f; }
    return rade_rx_v2_demod(&s->rx, s->lat, s->in);
}
static void s_decode(void *p) { struct st *s = p; rade_rx_v2_decode(&s->rx, s->feat, s->lat); }
static void s_voice(void *p, int k, int16_t *pcm)
{
    struct st *s = p; float o[RADE_VOICE_N];
    fargan_synthesize(&s->fg, o, s->feat + k * NB_TOTAL_FEATURES);
    for (int i = 0; i < RADE_VOICE_N; i++) { float v = o[i] * 32768.0f; pcm[i] = (int16_t)(v > 32767.0f ? 32767.0f : v < -32767.0f ? -32767.0f : v); }
}
static int s_sync(void *p) { return ((struct st *)p)->rx.state == RADE_RX_V2_SYNC; }
static void s_pld(int on) { q8_pld = on; }
static uint32_t s_mem(const void *p, uint32_t n, int pld)
{
    const uint8_t *a = p, *e = a + (n & ~63u); uint8x16_t s = vdupq_n_u8(0);
    for (; a < e; a += 64) {
        if (pld) { __builtin_prefetch(a + 256); __builtin_prefetch(a + 288); }
        s = veorq_u8(s, veorq_u8(veorq_u8(vld1q_u8(a), vld1q_u8(a + 16)), veorq_u8(vld1q_u8(a + 32), vld1q_u8(a + 48))));
    }
    return vgetq_lane_u32(vreinterpretq_u32_u8(s), 0);
}
static struct rade_exports X = { RADE_EXPORTS_VER, sizeof(struct st), 0, s_open, s_nin, s_demod, s_decode, s_voice, s_sync, s_pld, s_mem };
static int init(const struct o705_modapi *api) { o705_api = api; X.weight_bytes = (uint32_t)q8_models_size; return 0; }
O705_MODULE("RADE", "rade-v2-ezdv", init, 0, &X, RADE_EXPORTS_VER, 0, O705_MOD_F_FPU);
