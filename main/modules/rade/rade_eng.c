/* open705 - module "RADE": FreeDV RADE V2 as a FreeDV submode (docs/FREEDV_RADE.md section 12). GPL-3.0-or-later; rade_c (BSD-2-Clause),
 * Opus 1.6.1 (BSD-3-Clause) and the mini-FARGAN of ezDV PR #62 (GPL-3.0) are compiled in from main/rade (main/rade/PROVENANCE.md).
 *
 * The module exports the FreeDV engine table of module FDV (main/modules/fdv/fdv_mod.h): the resident glue main/firmware/fdv/fdv.c
 * drives both the same way. Mode FDV_RADE2 only.
 *   RX: modem audio, 8 kS/s real (the USB pass band from the DIGI front end, as for 700D) -> float, imaginary part 0, x 2 / 16384
 *       (rade_c rade_api.h RADE_INT16_SCALE: Re{} halves the tuned component; the receiver's complex band-pass takes the upper one)
 *       -> rade_rx_v2_process per symbol (20 ms) -> 4 feature frames per latent (40 ms) -> the mini-FARGAN -> speech 16 kS/s.
 *   TX: speech 16 kS/s -> LPCNet feature analysis per 10 ms -> rade_tx_v2_process per 4 frames (encoder, OFDM, TX band-pass)
 *       -> the real part x 16384 -> modem audio 8 kS/s, 320 samples per 40 ms.
 * Memory (the codec2 port's heap = the decoder arena, given by the glue): one weight region of the decoder's size, holding EITHER the
 * decoder's weights (RX) OR the encoder's + the transmitter's state (TX) - the two do not fit side by side. They are data entries of
 * the module directory (RADEDEC, RADEENC), copied from the flash a slice per call (load_step) and checked against the SHA-256
 * compiled in (rade_wsha.h); the first RX after TX, and the first TX after RX, wait for that (~0.3-0.6 s; the speech of the first
 * TX frames is analysed meanwhile and sent late, not lost). The frame-sync net, the pitch DNN and the mini-FARGAN are in the image.
 * Stacks: every RX / TX call runs on a stack of its own (the LPCNet analysis needs ~57 KB, more than the SVC stack): RX in the heap,
 * TX in the weight region behind the encoder's weights.
 * Per call at most RX_SYM symbols and RX_FRM vocoder frames (the rest waits for the next main-loop pass): the longest pass stays short. */
#include "config.h"
#include <stdint.h>
#include <string.h>
#include "o705mod.h"
#include "fdv_mod.h"
#include "c2_port.h"
#include "nnet.h"
#include "lpcnet.h"
#include "lpcnet_private.h"
#include "rade_rx_v2.h"
#include "rade_tx_v2.h"
#include "fargan_mini.h"
#include "svc.h"                                        /* sha256_t (main/bootloader/core/sha256.c, compiled in) */
#include "rade_wsha.h"                                  /* DAT_RADEDEC_BYTES / _SHA256, DAT_RADEENC_* (tools/mkmod.py sha-h) */

int rade_blob_parse(WeightArray *list, int max, const void *blob, int len);   /* main/rade/port/rade_rt.c */
int init_pitchdnn(PitchDNN *model, const WeightArray *arrays);
extern const unsigned char rade_w_sync[], rade_w_pitch[];
extern const int rade_w_sync_len, rade_w_pitch_len;
void *malloc(size_t n);                                 /* (the codec2 port's heap) */
void free(void *p);

#define RX_SYM      2                                   /* receiver calls per rx() at most */
#define RX_FRM      4                                   /* vocoder frames per rx() at most */
#define RX_STACK    (32u * 1024u)
#define TX_STACK    (64u * 1024u)
#define INQ         4096u                               /* modem audio waiting (int16, power of two): 0.5 s */
#define FQ          16u                                 /* RX feature frames waiting for the vocoder (power of two) */
#define TXQ         128u                                /* TX feature frames waiting for the encoder (power of two): 1.28 s */
#define SLICE       (32u * 1024u)                       /* weight bytes copied + hashed per call */
#define MAXW        128
#define NFT         NB_TOTAL_FEATURES                   /* 36 floats a feature frame (rade_c's layout) */

enum { PH_NONE, PH_RXLOAD, PH_RX, PH_TXLOAD, PH_TX, PH_FAIL };   /* (FAIL: weights missing / bad: nothing runs) */
struct rade_eng {
    int ph;
    uint8_t *R;                                         /* the weight region, DAT_RADEDEC_BYTES (64-byte aligned) */
    /* the weight load */
    const uint8_t *ld_src; uint32_t ld_n, ld_off; int ld_dec; sha256_t ld_sha; uint32_t ld_t0;
    WeightArray w[MAXW + 1], ws[8];
    /* RX */
    rade_rx_v2_state *rx; void *fg; uint8_t *rxstk;
    int fg_primed, fg_n, last_sync;
    float prime[5 * NB_TOTAL_FEATURES];
    int16_t inq[INQ]; uint32_t in_h, in_t;
    float fq[FQ][NFT]; uint32_t fq_h, fq_t;
    /* TX (in R behind the encoder's weights) */
    rade_tx_v2_state *tx; LPCNetEncState *le; uint8_t *txstk;
    float (*txq)[NFT]; uint32_t tq_h, tq_t;
    int16_t mic[LPCNET_FRAME_SIZE];
    uint32_t lost_in, lost_tx;
};
static struct fdv_eng *CE;                              /* the call running on its own stack */
static const int16_t *CX; static int CN, CR;

static uint32_t now_us(void) { return o705_api->time_us(); }

/* ---- the weights: RADEDEC / RADEENC from the directory into R, a slice a call, SHA-256 checked */
static void load_start(struct rade_eng *r, int dec)
{
    uint32_t n = 0;
    r->ld_src = o705_api->size >= sizeof(struct o705_modapi) ? o705_api->blob(dec ? "RADEDEC" : "RADEENC", &n) : 0;
    r->ld_n = n; r->ld_off = 0; r->ld_dec = dec; r->ld_t0 = now_us();
    sha256_init(&r->ld_sha);
    r->ph = dec ? PH_RXLOAD : PH_TXLOAD;
}
static int load_step(struct fdv_eng *e, struct rade_eng *r)    /* 1 = done (and the models set up), 0 = more, -1 failed */
{
    static const uint8_t SD[32] = DAT_RADEDEC_SHA256, SE[32] = DAT_RADEENC_SHA256;
    uint32_t want = r->ld_dec ? DAT_RADEDEC_BYTES : DAT_RADEENC_BYTES, k;
    uint8_t h[32];
    if (!r->ld_src || r->ld_n != want) { o705_api->log("rade: model weights %s missing in the firmware package", r->ld_dec ? "RADEDEC" : "RADEENC"); return -1; }
    k = r->ld_n - r->ld_off; if (k > SLICE) k = SLICE;
    memcpy(r->R + r->ld_off, r->ld_src + r->ld_off, k);
    sha256_update(&r->ld_sha, r->R + r->ld_off, k);
    r->ld_off += k;
    if (r->ld_off < r->ld_n) return 0;
    sha256_final(&r->ld_sha, h);
    if (memcmp(h, r->ld_dec ? SD : SE, 32)) { o705_api->log("rade: model weights %s: SHA-256 mismatch", r->ld_dec ? "RADEDEC" : "RADEENC"); return -1; }
    if (rade_blob_parse(r->w, MAXW, r->R, (int)r->ld_n) < 0) return -1;
    if (r->ld_dec) {
        o705_radedecv2_w = (const WeightArray (*)[])r->w; o705_radesync_w = (const WeightArray (*)[])r->ws;
        if (rade_rx_v2_init(r->rx, 1)) return -1;
        r->fg_primed = 0; r->fg_n = 0; r->last_sync = 0; r->fq_h = r->fq_t = 0;
        r->ph = PH_RX;
    } else {
        uintptr_t p = ((uintptr_t)r->R + r->ld_n + 63u) & ~(uintptr_t)63u;
        r->tx = (rade_tx_v2_state *)p; p = (p + sizeof *r->tx + 63u) & ~(uintptr_t)63u;
        r->le = (LPCNetEncState *)p;   p = (p + sizeof *r->le + 63u) & ~(uintptr_t)63u;
        (void)p;
        o705_radeencv2_w = (const WeightArray (*)[])r->w;
        if (rade_tx_v2_init(r->tx, 1)) return -1;
        r->ph = PH_TX;
    }
    o705_api->log("rade: RADE V2 %s weights loaded, %u bytes in %u ms", r->ld_dec ? "decoder" : "encoder", r->ld_n, (now_us() - r->ld_t0) / 1000u);
    (void)e;
    return 1;
}

/* the TX layout's fixed parts (LPCNet state, feature queue, TX stack) sit behind the ENCODER's weights in R: set up before they load,
 * so that the analysis runs while the encoder's weights come in */
static void tx_layout(struct rade_eng *r)
{
    uintptr_t p = ((uintptr_t)r->R + DAT_RADEENC_BYTES + 63u) & ~(uintptr_t)63u;
    p = (p + sizeof(rade_tx_v2_state) + 63u) & ~(uintptr_t)63u;
    r->le = (LPCNetEncState *)p; p = (p + sizeof(LPCNetEncState) + 63u) & ~(uintptr_t)63u;
    r->txq = (float (*)[NFT])p;  p = (p + sizeof(float) * NFT * TXQ + 63u) & ~(uintptr_t)63u;
    r->txstk = (uint8_t *)p;
    lpcnet_encoder_init(r->le);
    { WeightArray wp[40]; if (rade_blob_parse(wp, 39, rade_w_pitch, rade_w_pitch_len) >= 0) init_pitchdnn(&r->le->pitchdnn.model, wp); }
    r->tq_h = r->tq_t = 0;
}

/* ---- own stacks (main/modules/radeb/radeb.c: the same trampoline) */
__attribute__((naked, noinline)) static void on_stack(void *top, void (*fn)(void))
{
    __asm__ volatile("push {r4, lr}\n mov r4, sp\n mov sp, r0\n blx r1\n mov sp, r4\n pop {r4, pc}\n");
}

/* ---- RX */
static void rx_body(void)
{
    struct fdv_eng *e = CE;
    struct rade_eng *r = (struct rade_eng *)e->f;
    float pcm[LPCNET_FRAME_SIZE];
    int16_t o[LPCNET_FRAME_SIZE];
    uint32_t t0 = now_us();
    for (int i = 0; i < CN; i++) { if (r->in_h - r->in_t >= INQ) { r->in_t++; r->lost_in++; } r->inq[r->in_h++ & (INQ - 1u)] = CX[i]; }
    if (CN > 0) return;                                 /* (data calls only queue: the glue makes one work call a pass, rx(0, 0)) */
    if (r->ph == PH_RXLOAD) {
        int rc = load_step(e, r);
        r->in_t = r->in_h;                              /* (no receiver yet: the audio meanwhile is dropped) */
        if (rc < 0) { r->ph = PH_FAIL; CR = -1; }
        return;
    }
    for (int s = 0; s < RX_SYM; s++) {
        RADE_COMP in[RADE_V2_SYM_LEN + 64];
        float f[RADE_V2_FEATURES_OUT];
        int nin = rade_rx_v2_nin(r->rx), v;
        if (nin > (int)(sizeof in / sizeof in[0])) nin = (int)(sizeof in / sizeof in[0]);
        if ((int)(r->in_h - r->in_t) < nin || FQ - (r->fq_h - r->fq_t) < RADE_V2_FRAMES_PER_STEP) break;
        for (int i = 0; i < nin; i++) { in[i].real = (float)r->inq[r->in_t++ & (INQ - 1u)] * (2.0f / 16384.0f); in[i].imag = 0.0f; }
        v = rade_rx_v2_process(r->rx, f, in);
        e->st.frames++; CR++;
        if (r->rx->state == RADE_RX_V2_SYNC) e->st.sync_frames++;
        if (r->rx->state == RADE_RX_V2_SYNC && !r->last_sync) r->fg_primed = 0, r->fg_n = 0;   /* (a new over: the vocoder starts again) */
        r->last_sync = r->rx->state == RADE_RX_V2_SYNC;
        if (v & 1) for (int k = 0; k < RADE_V2_FRAMES_PER_STEP; k++) memcpy(r->fq[r->fq_h++ & (FQ - 1u)], &f[k * NFT], sizeof(float) * NFT);
        if (now_us() - t0 > 12000u) break;
    }
    for (int k = 0; k < RX_FRM && r->fq_h != r->fq_t; k++) {
        const float *f = r->fq[r->fq_t++ & (FQ - 1u)];
        if (!r->fg_primed) {                            /* as lpcnet_demo -fargan-synthesis: the first 5 frames prime FARGAN */
            if (r->fg_n == 0 && fargan_mini_open(r->fg, fargan_mini_blob, fargan_mini_blob_len)) { CR = -1; return; }
            memcpy(&r->prime[r->fg_n * NB_FEATURES], f, sizeof(float) * NB_TOTAL_FEATURES);
            if (++r->fg_n == 5) { float z[320]; memset(z, 0, sizeof z);   /* (fargan.h FARGAN_CONT_SAMPLES) */ fargan_mini_cont(r->fg, z, r->prime); r->fg_primed = 1; }
            continue;
        }
        fargan_mini_synthesize(r->fg, pcm, f);
        for (int i = 0; i < LPCNET_FRAME_SIZE; i++) {
            float v = 32768.0f * pcm[i];
            o[i] = (int16_t)(v > 32767.0f ? 32767 : v < -32767.0f ? -32767 : (int)(v + (v >= 0.0f ? 0.5f : -0.5f)));
        }
        e->st.speech_out += LPCNET_FRAME_SIZE;
        if (e->speech_fn) e->speech_fn(e->user, o, LPCNET_FRAME_SIZE);
    }
    e->st.sync = r->rx->state == RADE_RX_V2_SYNC;
    e->st.snr_db = r->rx->snr_est_dB;
    e->st.foff_hz = r->rx->freq_offset;
}
static int e_rx(struct fdv_eng *e, const int16_t *x, int n)
{
    struct rade_eng *r = (struct rade_eng *)e->f;
    if (!r || r->ph == PH_FAIL) return 0;
    if (r->ph == PH_TXLOAD || r->ph == PH_TX) { r->in_h = r->in_t = 0; load_start(r, 1); }   /* (back from TX: the decoder's weights again) */
    CE = e; CX = x; CN = n > 0 ? n : 0; CR = 0;
    on_stack(r->rxstk + RX_STACK, rx_body);
    return CR < 0 ? 0 : CR;
}

/* ---- TX */
static void tx_body(void)
{
    struct fdv_eng *e = CE;
    struct rade_eng *r = (struct rade_eng *)e->f;
    int i = 0;
    while (i < CN) {                                    /* the speech: LPCNet features per 10 ms, queued */
        int k = LPCNET_FRAME_SIZE - e->tx_have;
        if (k > CN - i) k = CN - i;
        memcpy(&r->mic[e->tx_have], CX + i, sizeof(int16_t) * (size_t)k);
        e->tx_have += k; i += k;
        if (e->tx_have < LPCNET_FRAME_SIZE) break;
        e->tx_have = 0;
        if (r->tq_h - r->tq_t >= TXQ) { r->tq_t++; r->lost_tx++; }
        lpcnet_compute_single_frame_features(r->le, r->mic, r->txq[r->tq_h++ & (TXQ - 1u)], 0);
    }
    if (r->ph == PH_TXLOAD) { if (load_step(e, r) < 0) { r->ph = PH_FAIL; CR = -1; } return; }
    while (r->tq_h - r->tq_t >= RADE_V2_FRAMES_PER_STEP && CR < 2) {   /* 4 frames -> one modem frame (40 ms), two per call at most */
        float f[RADE_V2_FRAMES_PER_STEP * NFT];
        RADE_COMP iq[RADE_V2_NMF];
        int16_t o[RADE_V2_NMF];
        int n;
        for (int k = 0; k < RADE_V2_FRAMES_PER_STEP; k++) memcpy(&f[k * NFT], r->txq[r->tq_t++ & (TXQ - 1u)], sizeof(float) * NFT);
        n = rade_tx_v2_process(r->tx, iq, f);
        for (int j = 0; j < n; j++) {
            float v = iq[j].real * 16384.0f;
            o[j] = (int16_t)(v > 32767.0f ? 32767 : v < -32767.0f ? -32767 : (int)(v + (v >= 0.0f ? 0.5f : -0.5f)));
        }
        e->st.tx_frames++; e->st.modem_out += (uint32_t)n; CR++;
        if (e->modem_fn) e->modem_fn(e->user, o, n);
    }
}
static int e_tx(struct fdv_eng *e, const int16_t *x, int n)
{
    struct rade_eng *r = (struct rade_eng *)e->f;
    if (!r || r->ph == PH_FAIL) return 0;
    if (r->ph != PH_TX && r->ph != PH_TXLOAD) { tx_layout(r); load_start(r, 0); }   /* (the first TX call: R takes the TX layout) */
    CE = e; CX = x; CN = n > 0 ? n : 0; CR = 0;
    on_stack(r->txstk + TX_STACK, tx_body);
    return CR < 0 ? 0 : CR;
}

/* ---- the FDV engine table */
static int e_open(struct fdv_eng *e, int mode, const struct fdv_cfg *c, fdv_pcm_fn speech, fdv_pcm_fn modem, fdv_chr_fn chars, void *user)
{
    struct rade_eng *r;
    (void)c; (void)chars;
    if (mode != 3) return -1;                           /* (fdv.h FDV_RADE2: the glue's number for RADE V2) */
    memset(e, 0, sizeof *e);
    e->mode = mode; e->speech_fn = speech; e->modem_fn = modem; e->user = user;
    e->cf_samples = LPCNET_FRAME_SIZE; e->n_nom = RADE_V2_NMF; e->nin = RADE_V2_SYM_LEN; e->n_speech = 4 * LPCNET_FRAME_SIZE;
    r = (struct rade_eng *)malloc(sizeof *r);
    if (!r) return -2;
    memset(r, 0, sizeof *r);
    r->R = (uint8_t *)malloc(DAT_RADEDEC_BYTES + 64u);
    r->rx = (rade_rx_v2_state *)malloc(sizeof(rade_rx_v2_state));
    r->fg = malloc((size_t)fargan_mini_state_bytes());
    r->rxstk = (uint8_t *)malloc(RX_STACK);
    if (!r->R || !r->rx || !r->fg || !r->rxstk) return -2;
    r->R = (uint8_t *)(((uintptr_t)r->R + 63u) & ~(uintptr_t)63u);
    if (rade_blob_parse(r->ws, 7, rade_w_sync, rade_w_sync_len) < 0) return -3;
    e->f = (struct freedv *)r;
    load_start(r, 1);
    return 0;
}
static void e_close(struct fdv_eng *e) { e->f = 0; }   /* (the glue drops the heap with the mode) */
static void e_set_squelch(struct fdv_eng *e, int on, float db) { (void)e; (void)on; (void)db; }   /* (RADE: speech only in sync) */
static void e_set_text(struct fdv_eng *e, const char *t) { (void)e; (void)t; }                   /* (no text channel in RADE V2) */
static void e_tx_reset(struct fdv_eng *e) { e->tx_have = 0; }
static int  e_nin(const struct fdv_eng *e) { return e->nin; }
static int  e_rx_pending(const struct fdv_eng *e) { const struct rade_eng *r = (const struct rade_eng *)e->f; return r ? (int)(r->in_h - r->in_t) : 0; }
static int  e_n_nom_modem(const struct fdv_eng *e) { (void)e; return RADE_V2_NMF; }
static int  e_n_speech(const struct fdv_eng *e) { (void)e; return 4 * LPCNET_FRAME_SIZE; }
static void e_stats(const struct fdv_eng *e, struct fdv_stats *s) { *s = e->st; }

static const struct fdv_exports X = {
    FDV_EXPORTS_VER, e_open, e_close, e_set_squelch, e_set_text, e_rx, e_tx, e_tx_reset, e_nin, e_rx_pending, e_n_nom_modem, e_n_speech,
    e_stats, c2p_heap_init, c2p_heap_stats, c2p_set_fail_hook, c2p_assert_fail,
};
static int init(const struct o705_modapi *api) { o705_api = api; return api->minor >= 1u ? 0 : -1; }
O705_MODULE("RADE", "rade_c-9d7a950-v2m1", init, 0, &X, FDV_EXPORTS_VER, 0, O705_MOD_F_FPU);
