/* open705 - module "RADEB": the RADE cost benchmark (radeb_mod.h, docs/FREEDV_RADE.md). GPL-3.0-or-later; rade_c (BSD-2-Clause) and
 * Opus 1.6.1 (BSD-3-Clause) are compiled in from main/rade (main/rade/PROVENANCE.md).
 *
 * Every item runs the real upstream code (the Opus kernels vec_neon.h with the firmware's NEON flags, rade_c's acquisition, OFDM and
 * networks) on weight arrays of the real shapes (main/rade/gen, tools/rade/mkshapes.py) that are filled here with pseudo-random values:
 * the networks' cost does not depend on the weight values (no data-dependent branches in the kernels, FZ + DN set), and the arrays
 * have the real sizes, so the memory traffic per call is the real one. int8 = 1: the float copies of the quantised layers are left
 * out (Opus's own build, DISABLE_DEBUG_FLOAT): the variant that fits the radio's RAM; 0 = rade_c's default (float), where it fits.
 * The "signal" is white noise (acquisition, modem) / random features; no output is meaningful except for `check` (alive, finite). */
#include "config.h"
#include <stdint.h>
#include <string.h>
#include "o705mod.h"
#include "radeb_mod.h"
#include "rade_shapes.h"
#include "nnet.h"
#include "fargan.h"
#include "lpcnet.h"
#include "lpcnet_private.h"
#include "rade_core.h"
#include "rade_dec.h"
#include "rade_enc.h"
#include "rade_dec_data.h"
#include "rade_enc_data.h"
#include "rade_v2_core.h"
#include "rade_dec_v2.h"
#include "rade_enc_v2.h"
#include "rade_dec_v2_data.h"
#include "rade_enc_v2_data.h"
#include "rade_ofdm.h"
#include "rade_acq.h"
#include "rade_bpf.h"
#include "rade_dsp.h"
#include "rade_v2_ofdm.h"
#include "rade_rx_v2.h"
#include "rade_tx_v2.h"
#include "rade_sync_data.h"
#include "fargan_mini.h"

int init_fargan(FARGAN *model, const WeightArray *arrays);
int init_pitchdnn(PitchDNN *model, const WeightArray *arrays);

/* ---- the arena: one item at a time */
static uint8_t *A0, *AP, *AE;
static void *take(uint32_t n)
{
    uintptr_t p = ((uintptr_t)AP + 63u) & ~(uintptr_t)63u;
    if (p + n > (uintptr_t)AE || p + n < p) { AP = AE + 1; return 0; }      /* (AP past AE = "too small"; open() reports the need) */
    AP = (uint8_t *)(p + n);
    return (void *)p;
}
static uint32_t rng = 0x12345678u;
static uint32_t rnd(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }
static float frnd(float a) { return a * ((float)(int32_t)(rnd() >> 8) / 8388608.0f - 1.0f); }   /* [-a, a) */

/* the WeightArray list of a model: shapes -> arrays in the arena, values pseudo-random; idx arrays = dense blocks (as upstream's: the
 * sparse layers of these models list every 4-column block); NULL-terminated as Opus's tables */
static const WeightArray *weights(const struct rade_shape *s, int n, int int8)
{
    WeightArray *w = take(sizeof *w * (uint32_t)(n + 1));
    int k = 0;
    if (!w) return 0;
    for (int i = 0; i < n; i++) {
        uint8_t *d;
        if (int8 && s[i].debug_float) continue;
        if (!(d = take((uint32_t)s[i].bytes))) return 0;
        if (s[i].type == WEIGHT_TYPE_int8) {                        /* (a word at a time: the set-up of 1.4 MB must stay well inside one
                                                                       main-loop pass, the watchdog allows 80 ms; values 0..63 a byte) */
            uint32_t *q = (uint32_t *)d; int j;
            for (j = 0; j < s[i].bytes / 4; j++) q[j] = rnd() & 0x3F3F3F3Fu;
            for (j *= 4; j < s[i].bytes; j++) d[j] = (uint8_t)(rnd() & 0x3Fu);
        }
        else if (s[i].type == WEIGHT_TYPE_float) {
            size_t L = strlen(s[i].name);
            float *f = (float *)d, a = L > 6 && !strcmp(s[i].name + L - 6, "_scale") ? 0.002f : 0.05f;
            for (int j = 0; j < s[i].bytes / 4; j++) f[j] = frnd(a);
        } else if (s[i].type == WEIGHT_TYPE_int) {                  /* *_weights_idx: N rows (= the bias length) in groups of 8 */
            char b[64]; int rows = 0, nidx = s[i].bytes / 4, groups, per, *x = (int *)d;
            size_t L = strlen(s[i].name) - strlen("weights_idx");
            memcpy(b, s[i].name, L); strcpy(b + L, "bias");
            for (int j = 0; j < n; j++) if (!strcmp(s[j].name, b)) rows = s[j].bytes / 4;
            if (!rows || rows % 8) return 0;
            groups = rows / 8; per = nidx / groups - 1;
            for (int g = 0, q = 0; g < groups; g++) { x[q++] = per; for (int c = 0; c < per; c++) x[q++] = 4 * c; }
        } else memset(d, 0, (size_t)s[i].bytes);
        w[k].name = s[i].name; w[k].type = s[i].type; w[k].size = s[i].bytes; w[k].data = d; k++;
    }
    memset(&w[k], 0, sizeof w[k]);
    return w;
}

/* ---- the items */
static int cur = -1;
static uint8_t *STK;                                    /* the calls' own stack (STKB bytes, start of the arena) */
static uint32_t STKB = RADEB_STACK;                     /* (the V2 receiver items: RADEB_STACK_RX2 - the decoder arena is just big enough) */
static uint32_t chk;
static union {
    struct { FARGANState st; float pcm[FARGAN_FRAME_SIZE]; float feat[NB_FEATURES]; } fg;
    struct { RADEDec m; RADEDecState s; float z[RADE_LATENT_DIM]; float f[RADE_FRAMES_PER_STEP * RADE_NUM_FEATURES_AUX]; } d1;
    struct { RADEDecV2 m; RADEDecV2State s; float z[RADE_V2_LATENT_DIM]; float f[RADE_V2_FRAMES_PER_STEP * RADE_V2_NUM_FEATURES]; } d2;
    struct { RADEEnc m; RADEEncState s; float z[RADE_LATENT_DIM]; float f[RADE_FRAMES_PER_STEP * RADE_NUM_FEATURES_AUX]; } e1;
    struct { RADEEncV2 m; RADEEncV2State s; float z[RADE_V2_LATENT_DIM]; float f[RADE_V2_FRAMES_PER_STEP * RADE_V2_NUM_FEATURES]; } e2;
    struct { LPCNetEncState st; opus_int16 pcm[LPCNET_FRAME_SIZE]; float f[NB_TOTAL_FEATURES]; } lp;
    struct { float pcm[FARGAN_FRAME_SIZE]; float feat[NB_FEATURES]; } fm;          /* (the mini-FARGAN's state: FM, in the arena) */
    struct { float feat[RADE_V2_FEATURES_OUT]; int pos, syms, synced; } r2;
    struct { float f[RADE_V2_FRAMES_PER_STEP * RADE_V2_NB_TOTAL_FEATURES]; RADE_COMP out[RADE_V2_NMF]; } t2;
} *U;
/* the V2 items (20261225): the mini-FARGAN's state and blob copy, the V2 receiver / transmitter, the receiver's input signal */
static void *FM;
static rade_rx_v2_state *RX2;
static rade_tx_v2_state *TX2;
static RADE_COMP *SIG2;
#define SIG2_FRAMES 10                                  /* 0.4 s of V2 signal, played in a loop: latents periodic over 10 frames */
#define SIG2_N (SIG2_FRAMES * RADE_V2_NMF)
/* the modem items (V1): state too big for the union's neighbours, in the arena */
static rade_ofdm *ofdm;
static rade_acq *acq;
static rade_bpf *bpf;
static RADE_COMP *rxbuf, *rxf, *rxc, *txo;
static float *zz, fmax_s;
static int tmax_s;
static RADE_COMP phase_s;

static const char *const NAMES[RADEB_NITEMS] = {
    "FARGAN synthesis, 10 ms frame", "RADE V1 decoder, 40 ms latent", "RADE V1 modem RX in sync, 120 ms frame",
    "RADE V1 acquisition, 1/16 of a 120 ms frame", "RADE V2 decoder, 40 ms latent", "LPCNet analysis, 10 ms frame",
    "RADE V1 encoder, 40 ms", "RADE V1 OFDM modulator, 120 ms frame", "RADE V2 encoder, 40 ms",
    "FARGAN mini (ezDV PR 62, int8), 10 ms frame", "RADE V2 receiver in sync, 20 ms symbol", "RADE V2 receiver searching, 20 ms symbol",
    "RADE V2 transmitter, 40 ms frame",
};
static const uint32_t RATE[RADEB_NITEMS] = { 100000, 25000, 8333, 133333, 25000, 100000, 25000, 8333, 25000, 100000, 50000, 50000, 25000 };
static const char *name(int i) { return i >= 0 && i < RADEB_NITEMS ? NAMES[i] : "?"; }
static uint32_t rate_milli(int i) { return i >= 0 && i < RADEB_NITEMS ? RATE[i] : 0u; }

static int modem_open(void)
{
    ofdm = take(sizeof *ofdm); acq = take(sizeof *acq); bpf = take(sizeof *bpf);
    rxbuf = take(sizeof(RADE_COMP) * (2 * RADE_NMF + RADE_M + RADE_NCP)); rxf = take(sizeof(RADE_COMP) * (RADE_NMF + RADE_M));
    rxc = take(sizeof(RADE_COMP) * (RADE_NMF + RADE_M + RADE_NCP)); txo = take(sizeof(RADE_COMP) * RADE_NMF);
    zz = take(sizeof(float) * RADE_NZMF * RADE_LATENT_DIM);
    if (AP > AE) return -1;
    rade_ofdm_init(ofdm, 3);
    rade_acq_init(acq, ofdm, RADE_ACQ_FRANGE, RADE_ACQ_FSTEP);
    {   /* the receiver's band-pass as rade_rx_init sets it up */
        float w_min = ofdm->w[0], w_max = ofdm->w[RADE_NC - 1];
        rade_bpf_init(bpf, RADE_BPF_NTAP, RADE_FS, 1.2f * (w_max - w_min) * RADE_FS / (2.0f * (float)M_PI),
                      (w_max + w_min) * RADE_FS / (2.0f * (float)M_PI) / 2.0f, RADE_FS);
    }
    for (int i = 0; i < 2 * RADE_NMF + RADE_M + RADE_NCP; i++) { rxbuf[i].real = frnd(0.3f); rxbuf[i].imag = frnd(0.3f); }
    for (int i = 0; i < RADE_NZMF * RADE_LATENT_DIM; i++) zz[i] = frnd(1.0f);
    tmax_s = 300; fmax_s = 0.0f; phase_s = rade_cone();
    return 0;
}

/* rade_c src/rade_rx.c rade_rx_process(), the sync branch (BSD-2-Clause, Copyright (c) 2026 Peter B Marks), without the decoder
 * (item DEC1) and the state machine: what a synced receiver does per 120 ms modem frame besides the neural decoder */
static void sync1_step(void)
{
    int M = RADE_M, Ncp = RADE_NCP, Nmf = RADE_NMF, cand = 0, eoo = 0;
    float w, snr = 0.0f, fmax_hat = fmax_s;
    RADE_COMP ph = phase_s;
    rade_bpf_process(bpf, rxf, rxbuf + RADE_NMF, Nmf);
    rade_acq_refine(acq, rxbuf, &tmax_s, &fmax_hat, tmax_s - 8, tmax_s + 8, fmax_s - 1.0f, fmax_s + 1.0f, 0.1f);
    fmax_s = 0.9f * fmax_s + 0.1f * fmax_hat;
    rade_acq_check_pilots(acq, rxbuf, tmax_s, fmax_s, &cand, &eoo);
    if (tmax_s >= Nmf - M) tmax_s -= M;
    if (tmax_s < M + Ncp) tmax_s += M;
    w = 2.0f * (float)M_PI * fmax_s / (float)RADE_FS;
    for (int n = 0; n < Nmf + M + Ncp; n++) { ph = rade_cmul(phase_s, rade_cexp(-w * (n + 1))); rxc[n] = rade_cmul(rxbuf[tmax_s - Ncp + n], ph); }
    phase_s = rade_cscale(ph, 1.0f / rade_cabs(ph));
    rade_ofdm_demod_frame(ofdm, zz, rxc, -16, 0, 1, &snr);
    chk += (uint32_t)(int32_t)(zz[0] * 1000.0f) + (uint32_t)cand;
}

static void acq1_step(void)
{
    int t, nmf = acq->nmf;
    float f;
    acq->nmf = RADE_NMF / 16;                                       /* 1/16 of the timing range (radeb_mod.h) */
    chk += (uint32_t)rade_acq_detect_pilots(acq, rxbuf, &t, &f) + (uint32_t)t;
    acq->nmf = nmf;
}

__attribute__((naked, noinline)) static void on_stack(void *top, void (*fn)(void));
static int O_item, O_int8, O_rc;
static uint32_t O_need;
static int open_body(int item, int int8, uint32_t *need);
static void open_tramp(void) { O_rc = open_body(O_item, O_int8, &O_need); }
static int open_item(int item, int int8, void *arena, uint32_t bytes, uint32_t *need)
{
    cur = -1; chk = 0;
    A0 = AP = (uint8_t *)arena; AE = A0 + bytes;
    STKB = item == RADEB_RX2 || item == RADEB_RX2S ? RADEB_STACK_RX2 : RADEB_STACK;
    STK = take(STKB);                                   /* the calls run on their own stack (radeb_mod.h RADEB_STACK) */
    if (!STK) { *need = STKB + 4096u; return -1; }
    for (uint32_t *p = (uint32_t *)STK; p < (uint32_t *)(STK + STKB); p++) *p = 0x5AA55AA5u;
    O_item = item; O_int8 = int8; O_need = 0;
    on_stack(STK + STKB, open_tramp);            /* (the set-up too: fargan_cont runs the 44 KB-frame subframe) */
    *need = O_rc ? O_need + STKB : O_need;      /* (set up: AP - A0 counts the stack already) */
    return O_rc;
}
static int open_body(int item, int int8, uint32_t *need)
{
    const WeightArray *w = 0;
    { uint32_t ub = item == RADEB_RX2 || item == RADEB_RX2S ? (uint32_t)sizeof U->r2 : (uint32_t)sizeof *U;   /* (r2 is at offset 0) */
      U = take(ub);
      if (U) memset(U, 0, ub); }
    if (!U) goto small;
    switch (item) {
    case RADEB_FARGAN: {
        float pcm0[FARGAN_CONT_SAMPLES], f0[5 * NB_TOTAL_FEATURES];
        if (!(w = weights(fargan_shapes, fargan_nshapes, int8))) break;
        fargan_init(&U->fg.st);
        if (init_fargan(&U->fg.st.model, w)) return -2;
        memset(pcm0, 0, sizeof pcm0);
        for (int i = 0; i < 5 * NB_TOTAL_FEATURES; i++) f0[i] = (i % NB_TOTAL_FEATURES) == NB_BANDS ? 0.0f : frnd(0.5f);
        fargan_cont(&U->fg.st, pcm0, f0);
        break; }
    case RADEB_DEC1:
        if (!(w = weights(radedec_shapes, radedec_nshapes, int8))) break;
        if (init_radedec(&U->d1.m, w, RADE_NUM_FEATURES_AUX * RADE_FRAMES_PER_STEP)) return -2;
        rade_init_decoder(&U->d1.s);
        break;
    case RADEB_DEC2:
        if (!(w = weights(radedec_v2_shapes, radedec_v2_nshapes, int8))) break;
        if (init_radedecv2(&U->d2.m, w)) return -2;
        rade_init_decoder_v2(&U->d2.s);
        break;
    case RADEB_ENC1:
        if (!(w = weights(radeenc_shapes, radeenc_nshapes, int8))) break;
        if (init_radeenc(&U->e1.m, w, RADE_NUM_FEATURES_AUX * RADE_FRAMES_PER_STEP)) return -2;
        rade_init_encoder(&U->e1.s);
        break;
    case RADEB_ENC2:
        if (!(w = weights(radeenc_v2_shapes, radeenc_v2_nshapes, int8))) break;
        if (init_radeencv2(&U->e2.m, w)) return -2;
        rade_init_encoder_v2(&U->e2.s);
        break;
    case RADEB_LPCNET:
        if (!(w = weights(pitchdnn_shapes, pitchdnn_nshapes, int8))) break;
        lpcnet_encoder_init(&U->lp.st);
        if (init_pitchdnn(&U->lp.st.pitchdnn.model, w)) return -2;
        break;
    case RADEB_SYNC1: case RADEB_ACQ1: case RADEB_MOD1:
        if (modem_open()) goto small;
        w = (const WeightArray *)1;
        break;
    case RADEB_FARGANM: {                               /* the real int8 weights: the blob copied into the arena (64-byte aligned) */
        float pcm0[FARGAN_CONT_SAMPLES], f0[5 * NB_TOTAL_FEATURES];
        uint8_t *bl = take((uint32_t)fargan_mini_blob_len);
        if (!bl || !(FM = take((uint32_t)fargan_mini_state_bytes()))) break;
        memcpy(bl, fargan_mini_blob, (size_t)fargan_mini_blob_len);
        if (fargan_mini_open(FM, bl, fargan_mini_blob_len)) return -2;
        memset(pcm0, 0, sizeof pcm0);
        for (int i = 0; i < 5 * NB_TOTAL_FEATURES; i++) f0[i] = (i % NB_TOTAL_FEATURES) == NB_BANDS ? 0.0f : frnd(0.5f);
        fargan_mini_cont(FM, pcm0, f0);
        w = (const WeightArray *)1;
        break; }
    case RADEB_RX2: case RADEB_RX2S: {
        const WeightArray *ws;
        if (!(SIG2 = take(sizeof(RADE_COMP) * SIG2_N)) || !(RX2 = take(sizeof *RX2))) break;
        if (!(w = weights(radedec_v2_shapes, radedec_v2_nshapes, int8)) || !(ws = weights(radesync_shapes, radesync_nshapes, 0))) { w = 0; break; }
        o705_radedecv2_w = (const WeightArray (*)[])w; o705_radesync_w = (const WeightArray (*)[])ws;
        if (rade_rx_v2_init(RX2, 1)) return -2;
        if (item == RADEB_RX2) {                        /* a V2 modem signal: the real modulator (rade_v2_ofdm_mod_frame) on latents that
                                                           change smoothly from frame to frame, as the encoder's do (the receiver's wrong
                                                           carrier detector needs that), periodic over SIG2_FRAMES frames */
            const rade_v2_ofdm *o = &RX2->ofdm;      /* (the receiver's own tables, set up by rade_rx_v2_init: no second copy) */
            float z[RADE_V2_LATENT_DIM], a[RADE_V2_LATENT_DIM], ph[RADE_V2_LATENT_DIM];
            for (int d = 0; d < RADE_V2_LATENT_DIM; d++) { a[d] = 0.5f + frnd(0.4f); ph[d] = frnd(3.14159265f); }
            for (int k = 0; k < SIG2_FRAMES; k++) {
                for (int d = 0; d < RADE_V2_LATENT_DIM; d++) z[d] = a[d] * cosf(6.2831853f * (float)k / SIG2_FRAMES + ph[d]);
                rade_v2_ofdm_mod_frame(o, SIG2 + k * RADE_V2_NMF, z);
            }
        } else for (int i = 0; i < SIG2_N; i++) { SIG2[i].real = frnd(0.5f); SIG2[i].imag = frnd(0.5f); }
        U->r2.pos = 0; U->r2.syms = 0; U->r2.synced = item == RADEB_RX2S;
        break; }
    case RADEB_TX2:
        if (!(TX2 = take(sizeof *TX2)) || !(w = weights(radeenc_v2_shapes, radeenc_v2_nshapes, int8))) { w = 0; break; }
        o705_radeencv2_w = (const WeightArray (*)[])w;
        if (rade_tx_v2_init(TX2, 1)) return -2;
        break;
    default: return -2;
    }
    if (!w) goto small;
    *need = (uint32_t)(AP - A0);
    cur = item;
    return 0;
small:
    {   /* how much it would need: the same set-up against an unbounded arena, sizes only */
        uint32_t n = sizeof *U + 64u;
        const struct rade_shape *s = 0; int k = 0;
        switch (item) {
        case RADEB_FARGAN: s = fargan_shapes; k = fargan_nshapes; break;
        case RADEB_DEC1: s = radedec_shapes; k = radedec_nshapes; break;
        case RADEB_DEC2: s = radedec_v2_shapes; k = radedec_v2_nshapes; break;
        case RADEB_ENC1: s = radeenc_shapes; k = radeenc_nshapes; break;
        case RADEB_ENC2: s = radeenc_v2_shapes; k = radeenc_v2_nshapes; break;
        case RADEB_LPCNET: s = pitchdnn_shapes; k = pitchdnn_nshapes; break;
        case RADEB_FARGANM: n += (uint32_t)fargan_mini_blob_len + (uint32_t)fargan_mini_state_bytes() + 128u; break;
        case RADEB_RX2: case RADEB_RX2S: s = radedec_v2_shapes; k = radedec_v2_nshapes;
            n += sizeof(rade_rx_v2_state) + sizeof(RADE_COMP) * SIG2_N + sizeof(rade_v2_ofdm) + 31492u + 1024u; break;
        case RADEB_TX2: s = radeenc_v2_shapes; k = radeenc_v2_nshapes; n += sizeof(rade_tx_v2_state) + 64u; break;
        default: n += sizeof(rade_ofdm) + sizeof(rade_acq) + sizeof(rade_bpf) + 64u * 1024u; break;
        }
        for (int i = 0; i < k; i++) if (!(int8 && s[i].debug_float)) n += (uint32_t)s[i].bytes + 64u + sizeof(WeightArray);
        *need = n;
    }
    return -1;
}

static void step_body(void)
{
    switch (cur) {
    case RADEB_FARGAN:
        for (int i = 0; i < NB_FEATURES; i++) U->fg.feat[i] = i == NB_BANDS ? frnd(0.3f) : frnd(0.5f);
        fargan_synthesize(&U->fg.st, U->fg.pcm, U->fg.feat);
        chk += (uint32_t)(int32_t)(U->fg.pcm[7] * 32768.0f);
        break;
    case RADEB_DEC1:
        for (int i = 0; i < RADE_LATENT_DIM; i++) U->d1.z[i] = frnd(1.0f);
        rade_core_decoder(&U->d1.s, &U->d1.m, U->d1.f, U->d1.z, 0);
        chk += (uint32_t)(int32_t)(U->d1.f[0] * 1000.0f);
        break;
    case RADEB_DEC2:
        for (int i = 0; i < RADE_V2_LATENT_DIM; i++) U->d2.z[i] = frnd(1.0f);
        rade_core_decoder_v2(&U->d2.s, &U->d2.m, U->d2.f, U->d2.z, 0);
        chk += (uint32_t)(int32_t)(U->d2.f[0] * 1000.0f);
        break;
    case RADEB_ENC1:
        for (int i = 0; i < RADE_FRAMES_PER_STEP * RADE_NUM_FEATURES_AUX; i++) U->e1.f[i] = frnd(1.0f);
        rade_core_encoder(&U->e1.s, &U->e1.m, U->e1.z, U->e1.f, 0, 3);
        chk += (uint32_t)(int32_t)(U->e1.z[0] * 1000.0f);
        break;
    case RADEB_ENC2:
        for (int i = 0; i < RADE_V2_FRAMES_PER_STEP * RADE_V2_NUM_FEATURES; i++) U->e2.f[i] = frnd(1.0f);
        rade_core_encoder_v2(&U->e2.s, &U->e2.m, U->e2.z, U->e2.f, 0);
        chk += (uint32_t)(int32_t)(U->e2.z[0] * 1000.0f);
        break;
    case RADEB_LPCNET:
        for (int i = 0; i < LPCNET_FRAME_SIZE; i++) U->lp.pcm[i] = (opus_int16)((int32_t)(rnd() >> 20) - 2048);
        lpcnet_compute_single_frame_features(&U->lp.st, U->lp.pcm, U->lp.f, 0);
        chk += (uint32_t)(int32_t)(U->lp.f[0] * 1000.0f);
        break;
    case RADEB_FARGANM:
        for (int i = 0; i < NB_FEATURES; i++) U->fm.feat[i] = i == NB_BANDS ? frnd(0.3f) : frnd(0.5f);
        fargan_mini_synthesize(FM, U->fm.pcm, U->fm.feat);
        chk += (uint32_t)(int32_t)(U->fm.pcm[7] * 32768.0f);
        break;
    case RADEB_RX2: case RADEB_RX2S: {                  /* one rade_rx_v2_process call: nin samples of the looped signal */
        RADE_COMP in[RADE_V2_SYM_LEN + 64];
        int nin = rade_rx_v2_nin(RX2), r;
        if (nin > (int)(sizeof in / sizeof in[0])) nin = (int)(sizeof in / sizeof in[0]);
        for (int i = 0; i < nin; i++) { in[i] = SIG2[U->r2.pos]; if (++U->r2.pos == SIG2_N) U->r2.pos = 0; }
        r = rade_rx_v2_process(RX2, U->r2.feat, in);
        U->r2.syms++;
        chk += (uint32_t)r + (uint32_t)RX2->state + (uint32_t)(int32_t)(U->r2.feat[0] * 1000.0f);
        break; }
    case RADEB_TX2:
        for (int i = 0; i < RADE_V2_FRAMES_PER_STEP * RADE_V2_NB_TOTAL_FEATURES; i++) U->t2.f[i] = frnd(1.0f);
        chk += (uint32_t)rade_tx_v2_process(TX2, U->t2.out, U->t2.f) + (uint32_t)(int32_t)(U->t2.out[3].real * 1000.0f);
        break;
    case RADEB_SYNC1: sync1_step(); break;
    case RADEB_ACQ1: acq1_step(); break;
    case RADEB_MOD1:
        for (int i = 0; i < RADE_NZMF * RADE_LATENT_DIM; i++) zz[i] = frnd(1.0f);
        rade_ofdm_mod_frame(ofdm, txo, zz);
        chk += (uint32_t)(int32_t)(txo[5].real * 1000.0f);
        break;
    default: break;
    }
}
/* Opus keeps its layer scratch on the stack: run_fargan_subframe alone has a 44 KB frame (gcc -fstack-usage), compute_conv2d_c
 * (the pitch DNN) 33 KB - more than the firmware's 44 KiB SVC stack. Every call runs on a stack of its own in the arena; a fault inside
 * it returns through the firmware's recovery (fdv_poll_guarded), which restores the SVC stack. */
__attribute__((naked, noinline)) static void on_stack(void *top, void (*fn)(void))
{
    __asm__ volatile("push {r4, lr}\n mov r4, sp\n mov sp, r0\n blx r1\n mov sp, r4\n pop {r4, pc}\n");
}
static void step(void) { if (STK) on_stack(STK + STKB, step_body); }
static uint32_t stack_used(void)                        /* the deepest the item's calls went so far, bytes */
{
    const uint32_t *p = (const uint32_t *)STK;
    if (!STK) return 0;
    while (p < (const uint32_t *)(STK + STKB) && *p == 0x5AA55AA5u) p++;
    return (uint32_t)((STK + STKB) - (const uint8_t *)p);
}
static uint32_t check(void) { return chk; }

static int nitems(void) { return RADEB_NITEMS; }
static const char *chain(int c, uint8_t it[4])
{
    static const struct { const char *name; uint8_t it[4]; } CH[] = {
        { "RADE V1 RX in sync", { RADEB_FARGAN, RADEB_DEC1, RADEB_SYNC1, 255 } },
        { "RADE V1 RX searching", { RADEB_ACQ1, 255, 255, 255 } },
        { "RADE V2 RX in sync, full FARGAN", { RADEB_RX2, RADEB_FARGAN, 255, 255 } },
        { "RADE V2 RX in sync, mini-FARGAN", { RADEB_RX2, RADEB_FARGANM, 255, 255 } },
        { "RADE V2 RX searching", { RADEB_RX2S, 255, 255, 255 } },
        { "RADE V1 TX", { RADEB_LPCNET, RADEB_ENC1, RADEB_MOD1, 255 } },
        { "RADE V2 TX", { RADEB_LPCNET, RADEB_TX2, 255, 255 } },
    };
    if (c < 0 || c >= (int)(sizeof CH / sizeof CH[0])) return 0;
    memcpy(it, CH[c].it, 4);
    return CH[c].name;
}
static int ready(void)
{
    if (cur != RADEB_RX2) return 1;
    if (RX2->state != RADE_RX_V2_SYNC) return 0;
    if (!U->r2.synced) { U->r2.synced = 1; o705_api->log("fdv bench: %s: in sync after %d symbols", NAMES[cur], U->r2.syms); }
    return 1;
}

static const struct radeb_exports X = { RADEB_EXPORTS_VER, name, rate_milli, open_item, step, check, stack_used, nitems, chain, ready };
static int init(const struct o705_modapi *api) { o705_api = api; return 0; }
O705_MODULE("RADEB", "rade_c-9d7a950-b2", init, 0, &X, RADEB_EXPORTS_VER, 0, O705_MOD_F_FPU);
