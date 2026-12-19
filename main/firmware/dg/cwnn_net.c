/* open705 product firmware - the neural CW reader's network (cwnn_priv.h), frame by frame.
 *
 * The graph of tools/cwnn/model.py Student: 4 x [conv 3x3 over (time, frequency) + BatchNorm (folded) + ReLU], max pool of
 * frequency pairs after layers 2, 3, 4; projection, LayerNorm, ReLU; GRU (layers x hidden, torch gate order r z n);
 * linear to the vocabulary. The time axis of the convolutions is streamed: layer l outputs frame t when it has frame
 * t + 1 (each layer lags one frame, the network four), with zeros before the first frame - exactly torch's padding at
 * the start of a sequence. Weights: the blob of tools/cwnn/export.py (int8, one scale per row), used in place (const, in
 * the image); the convolutions are dequantised once into RAM and run in float32 (NEON on the target: plain multiply-add,
 * no fused ops, fixed order); the projection, the GRU and the output run int8 x int16 with exact int32 sums. */
#include <string.h>
#include "cwnn_priv.h"
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#define CWNN_NEON 1
#endif

/* ---- math ---- */
static inline float f_of(uint32_t u) { union { uint32_t u; float f; } v; v.u = u; return v.f; }
static inline uint32_t u_of(float f) { union { uint32_t u; float f; } v; v.f = f; return v.u; }

float cwnn_expf(float x)
{
    float k, r, p;
    int32_t ki;
    if (x > 88.0f) x = 88.0f;
    if (x < -87.0f) x = -87.0f;
    k = x * 1.44269504089f;
    ki = (int32_t)(k >= 0.0f ? k + 0.5f : k - 0.5f);
    k = (float)ki;
    r = (x - k * 0.693145751953125f) - k * 1.428606765330187e-06f;
    p = 1.0f + r * (1.0f + r * (0.5f + r * (0.166666671633f + r * (0.0416664853692f + r * (0.00833336077631f +
        r * (0.00138878042344f + r * 0.000198393030534f))))));
    return p * f_of((uint32_t)(ki + 127) << 23);
}

float cwnn_log10f(float x)
{
    uint32_t u;
    int32_t e;
    float m, s, s2, l;
    if (!(x > 0.0f)) return -38.0f;
    u = u_of(x);
    e = (int32_t)((u >> 23) & 0xFFu) - 127;
    if (e == -127) return -38.0f;                       /* (denormal: as good as zero here) */
    m = f_of((u & 0x007FFFFFu) | 0x3F800000u);          /* 1 .. 2 */
    if (m > 1.41421356f) { m *= 0.5f; e++; }
    s = (m - 1.0f) / (m + 1.0f); s2 = s * s;
    l = 2.0f * s * (1.0f + s2 * (0.333333333f + s2 * (0.2f + s2 * (0.142857143f + s2 * (0.111111111f + s2 * 0.0909090909f)))));
    return (l + (float)e * 0.69314718056f) * 0.434294481903f;
}

static inline float sigm(float x) { return 1.0f / (1.0f + cwnn_expf(-x)); }
static inline float tanh_(float x) { return 1.0f - 2.0f / (cwnn_expf(2.0f * x) + 1.0f); }

/* y = W x + b with the int8 weights: x quantised per call to int16 (one scale: max |x| -> 32767), exact int32 sums
 * (the same bits on the host and on the target), y = sum * row scale * x scale + b */
static void matvec(const cwnn_mat_t *m, const float *x, float *y)
{
    int16_t xq[CWNN_MAXH];
    uint32_t r, c, n = m->cols;
    float mx = 0.0f, xs, inv;
    for (c = 0; c < n; c++) { float a = x[c] < 0.0f ? -x[c] : x[c]; if (a > mx) mx = a; }
    if (mx == 0.0f) { for (r = 0; r < m->rows; r++) y[r] = m->b[r]; return; }
    xs = mx / 32767.0f; inv = 32767.0f / mx;
    for (c = 0; c < n; c++) { float v = x[c] * inv; xq[c] = (int16_t)(v >= 0.0f ? v + 0.5f : v - 0.5f); }
#ifdef CWNN_NEON
    if (!(n & 15u) && !(m->rows & 1u)) {             /* two rows at a time: the x loads shared (the same sums, exact) */
        for (r = 0; r < m->rows; r += 2u) {
            const int8_t *w0 = m->q + r * n, *w1 = w0 + n;
            int32x4_t a0 = vdupq_n_s32(0), a1 = a0, b0 = a0, b1 = a0;
            int32x2_t t0, t1;
            for (c = 0; c < n; c += 16u) {
                int8x16_t q0 = vld1q_s8(w0 + c), q1 = vld1q_s8(w1 + c);
                int16x8_t xl = vld1q_s16(xq + c), xh = vld1q_s16(xq + c + 8u);
                int16x8_t l0 = vmovl_s8(vget_low_s8(q0)), h0 = vmovl_s8(vget_high_s8(q0));
                int16x8_t l1 = vmovl_s8(vget_low_s8(q1)), h1 = vmovl_s8(vget_high_s8(q1));
                a0 = vmlal_s16(a0, vget_low_s16(l0), vget_low_s16(xl)); a1 = vmlal_s16(a1, vget_high_s16(l0), vget_high_s16(xl));
                a0 = vmlal_s16(a0, vget_low_s16(h0), vget_low_s16(xh)); a1 = vmlal_s16(a1, vget_high_s16(h0), vget_high_s16(xh));
                b0 = vmlal_s16(b0, vget_low_s16(l1), vget_low_s16(xl)); b1 = vmlal_s16(b1, vget_high_s16(l1), vget_high_s16(xl));
                b0 = vmlal_s16(b0, vget_low_s16(h1), vget_low_s16(xh)); b1 = vmlal_s16(b1, vget_high_s16(h1), vget_high_s16(xh));
            }
            a0 = vaddq_s32(a0, a1); b0 = vaddq_s32(b0, b1);
            t0 = vadd_s32(vget_low_s32(a0), vget_high_s32(a0)); t1 = vadd_s32(vget_low_s32(b0), vget_high_s32(b0));
            t0 = vpadd_s32(t0, t1);
            y[r] = (float)vget_lane_s32(t0, 0) * m->sc[r] * xs + m->b[r];
            y[r + 1u] = (float)vget_lane_s32(t0, 1) * m->sc[r + 1u] * xs + m->b[r + 1u];
        }
        return;
    }
#endif
    for (r = 0; r < m->rows; r++) {
        const int8_t *w = m->q + r * n;
        int32_t s;
#ifdef CWNN_NEON
        int32x4_t a0 = vdupq_n_s32(0), a1 = a0;
        int32x2_t t;
        for (c = 0; c + 16u <= n; c += 16u) {
            int8x16_t wq = vld1q_s8(w + c);
            int16x8_t wl = vmovl_s8(vget_low_s8(wq)), wh = vmovl_s8(vget_high_s8(wq));
            int16x8_t xl = vld1q_s16(xq + c), xh = vld1q_s16(xq + c + 8u);
            a0 = vmlal_s16(a0, vget_low_s16(wl), vget_low_s16(xl));
            a1 = vmlal_s16(a1, vget_high_s16(wl), vget_high_s16(xl));
            a0 = vmlal_s16(a0, vget_low_s16(wh), vget_low_s16(xh));
            a1 = vmlal_s16(a1, vget_high_s16(wh), vget_high_s16(xh));
        }
        a0 = vaddq_s32(a0, a1);
        t = vadd_s32(vget_low_s32(a0), vget_high_s32(a0));
        s = vget_lane_s32(vpadd_s32(t, t), 0);
#else
        s = 0; c = 0;
#endif
        for (; c < n; c++) s += (int32_t)w[c] * (int32_t)xq[c];
        y[r] = (float)s * m->sc[r] * xs + m->b[r];
    }
}

/* ---- the blob ---- */
static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/* walk the blob (4-byte aligned, little endian: the scales / biases are used in place); mem == 0: only count.
 * Returns the floats of RAM needed (the dequantised convolutions), 0 = bad blob */
static uint32_t walk(cwnn_net_t *n, const uint8_t *blob, uint32_t len, float *mem, uint32_t cap)
{
    uint32_t off = 28, used = 0, i, l;
    cwnn_net_t t;
    cwnn_mat_t *list[4 + 3 + 2 * CWNN_MAXL];
    uint32_t nl = 0;
    if (!n) n = &t;
    if (len < 28 || memcmp(blob, "CWN1", 4) || ((uintptr_t)blob & 3u)) return 0;
    memset(n, 0, sizeof *n);
    n->k = rd32(blob + 4); n->c1 = rd32(blob + 8); n->c2 = rd32(blob + 12); n->h = rd32(blob + 16); n->l = rd32(blob + 20); n->v = rd32(blob + 24);
    if (n->k != CWNN_K || !n->c1 || n->c1 > CWNN_MAXC || !n->c2 || n->c2 > CWNN_MAXC || !n->h || n->h > CWNN_MAXH || (n->h & 3u) ||
        !n->l || n->l > CWNN_MAXL || !n->v || n->v > CWNN_MAXV || n->c2 * (n->k / 8u) > CWNN_MAXH) return 0;
    n->cin[0] = 1; n->cout[0] = n->c1; n->kin[0] = n->k;
    n->cin[1] = n->c1; n->cout[1] = n->c1; n->kin[1] = n->k;
    n->cin[2] = n->c1; n->cout[2] = n->c2; n->kin[2] = n->k / 2u;
    n->cin[3] = n->c2; n->cout[3] = n->c2; n->kin[3] = n->k / 4u;
    for (i = 0; i < 4; i++) list[nl++] = &n->conv[i];
    list[nl++] = &n->proj; list[nl++] = &n->ln;
    for (l = 0; l < n->l; l++) { list[nl++] = &n->ih[l]; list[nl++] = &n->hh[l]; }
    list[nl++] = &n->out;
    for (i = 0; i < nl; i++) {
        uint32_t rows, cols, r, c;
        cwnn_mat_t *m = list[i];
        if (off + 8u > len) return 0;
        rows = rd32(blob + off); cols = rd32(blob + off + 4); off += 8;
        if (rows > 4096u || cols > 4096u || off + rows * 8u + rows * cols > len) return 0;
        m->rows = rows; m->cols = cols;
        m->sc = (const float *)(const void *)(blob + off);
        m->b = (const float *)(const void *)(blob + off + rows * 4u);
        m->q = (const int8_t *)(blob + off + rows * 8u);
        off += rows * 8u + ((rows * cols + 3u) & ~3u);
        if (i < 4u) {                                   /* convolutions: float in RAM (the weights are reused across the bins) */
            if (mem) {
                if (used + rows * cols > cap) return 0;
                m->w = mem + used;
                for (r = 0; r < rows; r++) for (c = 0; c < cols; c++)   /* blocked by 4 outputs: w[((r / 4) * cols + c) * 4 + r % 4] */
                    m->w[((r / 4u) * cols + c) * 4u + (r & 3u)] = m->sc[r] * (float)m->q[r * cols + c];
            }
            used += rows * cols;
        }
        n->params += m == &n->ln ? 2u * rows : rows * cols + rows;
    }
    for (i = 0; i < 4; i++) if (n->conv[i].rows != n->cout[i] || (n->cout[i] & 3u) || n->conv[i].cols != n->cin[i] * 9u) return 0;
    if (n->proj.rows != n->h || n->proj.cols != n->c2 * (n->k / 8u) || n->ln.rows != n->h || n->ln.cols != 0) return 0;
    for (l = 0; l < n->l; l++)
        if (n->ih[l].rows != 3u * n->h || n->ih[l].cols != n->h || n->hh[l].rows != 3u * n->h || n->hh[l].cols != n->h) return 0;
    if (n->out.rows != n->v || n->out.cols != n->h) return 0;
    return used ? used : 1u;
}

uint32_t cwnn_net_bytes(const uint8_t *blob, uint32_t len) { return walk(0, blob, len, 0, 0) * 4u; }

int cwnn_net_load(cwnn_net_t *n, const uint8_t *blob, uint32_t len, float *mem, uint32_t mem_floats)
{
    return mem && walk(n, blob, len, mem, mem_floats) ? 0 : DIGI_ERR_ARG;
}

/* ---- the stream ---- */
static uint32_t ring_floats(const cwnn_net_t *n, uint32_t l) { return 3u * n->cin[l] * (n->kin[l] + 2u); }   /* (+2: zero pads) */
uint32_t cwnn_ns_floats(const cwnn_net_t *n) { uint32_t s = 0, l; for (l = 0; l < 4; l++) s += ring_floats(n, l); return s; }

void cwnn_ns_init(const cwnn_net_t *n, cwnn_ns_t *s, float *mem)
{
    uint32_t l;
    for (l = 0; l < 4; l++) { s->ring[l] = mem; mem += ring_floats(n, l); }
    cwnn_ns_reset(n, s);
}

void cwnn_ns_reset(const cwnn_net_t *n, cwnn_ns_t *s)
{
    uint32_t l;
    for (l = 0; l < 4; l++) { memset(s->ring[l], 0, ring_floats(n, l) * sizeof(float)); s->nin[l] = 0; }
    memset(s->h, 0, sizeof s->h);
    s->nout = 0;
}

/* conv layer l: output column (cout x kin, ReLU applied) for the middle frame of the ring */
static void conv_col(const cwnn_net_t *n, const cwnn_ns_t *s, uint32_t l, float *out)
{
    const cwnn_mat_t *m = &n->conv[l];
    uint32_t ci = n->cin[l], K = n->kin[l], W = K + 2u, t = s->nin[l], J = ci * 9u, o, i, kt, kf, j, f;
    const float *rp[CWNN_MAXC * 9u];                 /* im2col without the copy: row j = (i, kt, kf) is a slice of a ring column */
    for (i = 0; i < ci; i++)
        for (kt = 0; kt < 3; kt++)                   /* (frames t-3 .. t-1 = slots (t)%3 .. (t+2)%3); x[0] = pad, x[1 + f] = bin f */
            for (kf = 0; kf < 3; kf++) rp[i * 9u + kt * 3u + kf] = s->ring[l] + ((t + kt) % 3u) * ci * W + i * W + kf;
    /* weights blocked by 4 outputs (cwnn_net_load): wb[j * 4 + 0..3] = outputs o..o+3 at row j */
    for (o = 0; o < m->rows; o += 4u) {
        const float *wb = m->w + o * J;
#ifdef CWNN_NEON
        if (!(K & 7u)) {                             /* 4 outputs x 8 bins: 8 accumulators */
            for (f = 0; f < K; f += 8u) {
                float32x4_t a0 = vdupq_n_f32(m->b[o]), a1 = a0, b0 = vdupq_n_f32(m->b[o + 1u]), b1 = b0;
                float32x4_t c0 = vdupq_n_f32(m->b[o + 2u]), c1 = c0, e0 = vdupq_n_f32(m->b[o + 3u]), e1 = e0, z = vdupq_n_f32(0.0f);
                for (j = 0; j < J; j++) {
                    const float *p = rp[j] + f;
                    float32x4_t x0 = vld1q_f32(p), x1 = vld1q_f32(p + 4u), w = vld1q_f32(wb + j * 4u);
                    float32x2_t wl = vget_low_f32(w), wh = vget_high_f32(w);
                    a0 = vmlaq_lane_f32(a0, x0, wl, 0); a1 = vmlaq_lane_f32(a1, x1, wl, 0);
                    b0 = vmlaq_lane_f32(b0, x0, wl, 1); b1 = vmlaq_lane_f32(b1, x1, wl, 1);
                    c0 = vmlaq_lane_f32(c0, x0, wh, 0); c1 = vmlaq_lane_f32(c1, x1, wh, 0);
                    e0 = vmlaq_lane_f32(e0, x0, wh, 1); e1 = vmlaq_lane_f32(e1, x1, wh, 1);
                }
                vst1q_f32(out + o * K + f, vmaxq_f32(a0, z)); vst1q_f32(out + o * K + f + 4u, vmaxq_f32(a1, z));
                vst1q_f32(out + (o + 1u) * K + f, vmaxq_f32(b0, z)); vst1q_f32(out + (o + 1u) * K + f + 4u, vmaxq_f32(b1, z));
                vst1q_f32(out + (o + 2u) * K + f, vmaxq_f32(c0, z)); vst1q_f32(out + (o + 2u) * K + f + 4u, vmaxq_f32(c1, z));
                vst1q_f32(out + (o + 3u) * K + f, vmaxq_f32(e0, z)); vst1q_f32(out + (o + 3u) * K + f + 4u, vmaxq_f32(e1, z));
            }
            continue;
        }
#endif
        for (kf = 0; kf < 4u; kf++) {                /* (kf: the output within the block) */
            float *y = out + (o + kf) * K;
            for (f = 0; f < K; f++) {
                float a = m->b[o + kf];
                for (j = 0; j < J; j++) a += wb[j * 4u + kf] * rp[j][f];
                y[f] = a > 0.0f ? a : 0.0f;
            }
        }
    }
}

/* put one input column (cin x kin) into layer l's ring */
static void ring_put(const cwnn_net_t *n, cwnn_ns_t *s, uint32_t l, const float *x)
{
    uint32_t ci = n->cin[l], K = n->kin[l], W = K + 2u, i;
    float *dst = s->ring[l] + (s->nin[l] % 3u) * ci * W;
    for (i = 0; i < ci; i++) { dst[i * W] = 0.0f; memcpy(dst + i * W + 1u, x + i * K, K * sizeof(float)); dst[i * W + K + 1u] = 0.0f; }
    s->nin[l]++;
}

int cwnn_ns_push(const cwnn_net_t *n, cwnn_ns_t *s, const float *x, float *logits, float *scratch)
{
    float *a = scratch, *b = scratch + CWNN_MAXC * 32u, *g = scratch + 2u * CWNN_MAXC * 32u;
    uint32_t l, i, H = n->h, ll;
    ring_put(n, s, 0, x);
    for (l = 0; l < 4; l++) {
        uint32_t K = n->kin[l], co = n->cout[l];
        if (s->nin[l] < 2u) return 0;
        /* the ring holds frames nin-3 (zero before the start), nin-2, nin-1: output = frame nin-2 */
        conv_col(n, s, l, a);
        if (l >= 1) {                                    /* pool frequency pairs */
            for (i = 0; i < co * K / 2u; i++) b[i] = a[2u * i] > a[2u * i + 1u] ? a[2u * i] : a[2u * i + 1u];
        } else memcpy(b, a, co * K * sizeof(float));
        if (l < 3) ring_put(n, s, l + 1u, b);
    }
    /* b = c2 x k/8 (channel major, as torch's permute + flatten) -> projection, LayerNorm, ReLU */
    {
        float *p = g, mean = 0.0f, var = 0.0f, inv;
        matvec(&n->proj, b, p);
        for (i = 0; i < H; i++) mean += p[i];
        mean /= (float)H;
        for (i = 0; i < H; i++) { float d = p[i] - mean; var += d * d; }
        var /= (float)H;
        inv = 1.0f / __builtin_sqrtf(var + 1e-5f);
        for (i = 0; i < H; i++) { float v = (p[i] - mean) * inv * n->ln.sc[i] + n->ln.b[i]; p[i] = v > 0.0f ? v : 0.0f; }
    }
    /* GRU layers */
    for (ll = 0; ll < n->l; ll++) {
        float *xin = g + (ll & 1u) * CWNN_MAXH, *gi = g + 2u * CWNN_MAXH, *gh = gi + 3u * CWNN_MAXH;
        float *h = s->h[ll];
        matvec(&n->ih[ll], xin, gi);
        matvec(&n->hh[ll], h, gh);
        for (i = 0; i < H; i++) {
            float r = sigm(gi[i] + gh[i]), z = sigm(gi[H + i] + gh[H + i]);
            float nn = tanh_(gi[2u * H + i] + r * gh[2u * H + i]);
            h[i] = (1.0f - z) * nn + z * h[i];
        }
        memcpy(g + ((ll + 1u) & 1u) * CWNN_MAXH, h, H * sizeof(float));
    }
    matvec(&n->out, g + (n->l & 1u) * CWNN_MAXH, logits);
    s->nout++;
    return 1;
}
