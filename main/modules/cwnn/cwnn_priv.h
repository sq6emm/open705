/* open705 product firmware - the neural CW reader, internals (cwnn.h). */
#ifndef CWNN_PRIV_H
#define CWNN_PRIV_H
#include <stdint.h>
#include "cwnn.h"

/* ---- network (cwnn_net.c) ---- */
#define CWNN_MAXC     64u              /* conv channels at most */
#define CWNN_MAXH     256u             /* GRU hidden at most */
#define CWNN_MAXL     3u               /* GRU layers at most */
#define CWNN_MAXV     72u              /* vocabulary at most */

typedef struct {
    uint32_t rows, cols;
    float   *w;                        /* conv / LayerNorm: rows x cols, row major, dequantised into RAM; others 0 */
    const int8_t *q;                   /* the int8 weights in the blob (rows x cols) */
    const float  *sc;                  /* one scale per row (blob) */
    const float  *b;                   /* rows (blob) */
} cwnn_mat_t;

typedef struct {
    uint32_t k, c1, c2, h, l, v;
    uint32_t cin[4], cout[4], kin[4];  /* conv layer l: input channels, output channels, input bins */
    cwnn_mat_t conv[4];                /* BatchNorm folded in; cols = cin * 9 ([cin][kt][kf]) */
    cwnn_mat_t proj;                   /* h x (c2 * k / 8) */
    cwnn_mat_t ln;                     /* LayerNorm: w = gamma (rows = h, cols = 1), b = beta */
    cwnn_mat_t ih[CWNN_MAXL], hh[CWNN_MAXL];   /* GRU: 3h x in / 3h x h (gates r, z, n), with their biases */
    cwnn_mat_t out;                    /* v x h */
    uint32_t params;
} cwnn_net_t;

/* one stream through the network (one station): conv input rings (3 time columns per layer), GRU state */
typedef struct {
    uint32_t nin[4];                   /* frames received by each conv layer */
    float   *ring[4];                  /* layer l: 3 x cin x kin */
    float    h[CWNN_MAXL][CWNN_MAXH];
    uint32_t nout;                     /* logit frames produced */
} cwnn_ns_t;

uint32_t cwnn_net_bytes(const uint8_t *blob, uint32_t len);          /* dequantised weights: bytes; 0 = bad blob */
int      cwnn_net_load(cwnn_net_t *n, const uint8_t *blob, uint32_t len, float *mem, uint32_t mem_floats);
uint32_t cwnn_ns_floats(const cwnn_net_t *n);
void     cwnn_ns_init(const cwnn_net_t *n, cwnn_ns_t *s, float *mem);
void     cwnn_ns_reset(const cwnn_net_t *n, cwnn_ns_t *s);
/* one strip frame in (k values); returns 1 and the logits (v values) of the frame 4 back, 0 while the conv fills */
int      cwnn_ns_push(const cwnn_net_t *n, cwnn_ns_t *s, const float *x, float *logits, float *scratch);
#define CWNN_SCRATCH_FLOATS (2u * CWNN_MAXC * 32u + 8u * CWNN_MAXH)

extern const uint8_t cwnn_weights[];
extern const uint32_t cwnn_weights_len;

/* small math (cwnn_net.c): accurate enough to match PyTorch to ~1e-6 relative */
float cwnn_expf(float x);
float cwnn_log10f(float x);
#endif
