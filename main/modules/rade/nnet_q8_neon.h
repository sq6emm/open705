/* open705 - the Cortex-A9 NEON kernel of nnet_q8.c: acc[r] += row r (k int8 weights, k = 32, 64 or 96) times x. Exact: |w|, |x| <= 127,
 * so two int8 products fit an int16 - the same integer sums as the C code. Two builds of it, with and without preloading the next
 * four rows (the L2 cache is off: the weights come straight from the on-chip RAM); q8_pld chooses. GPL-3.0-or-later. */
#include <arm_neon.h>
int q8_pld;
static inline __attribute__((always_inline)) void gemv_k(const int8_t *w, const int8_t *x, int32_t *acc, int rows, int k, int pld)
{
    int r = 0;
    for (; r + 4 <= rows; r += 4, w += 4 * k) {
        int32x4_t s[4] = { vdupq_n_s32(0), vdupq_n_s32(0), vdupq_n_s32(0), vdupq_n_s32(0) };
        int32x2_t p, q, t, u;
        for (int i = 0; i < k; i += 16) {
            int8x16_t v = vld1q_s8(x + i);
            int8x8_t vl = vget_low_s8(v), vh = vget_high_s8(v);
            for (int j = 0; j < 4; j++) {
                int8x16_t a = vld1q_s8(w + j * k + i);
                if (pld && !(i & 16)) __builtin_prefetch(w + (4 + j) * k + i);
                s[j] = vpadalq_s16(s[j], vmlal_s8(vmull_s8(vget_low_s8(a), vl), vget_high_s8(a), vh));
            }
        }
        p = vpadd_s32(vget_low_s32(s[0]), vget_high_s32(s[0])); q = vpadd_s32(vget_low_s32(s[1]), vget_high_s32(s[1]));
        t = vpadd_s32(vget_low_s32(s[2]), vget_high_s32(s[2])); u = vpadd_s32(vget_low_s32(s[3]), vget_high_s32(s[3]));
        vst1q_s32(acc + r, vaddq_s32(vld1q_s32(acc + r), vcombine_s32(vpadd_s32(p, q), vpadd_s32(t, u))));
    }
    for (; r < rows; r++, w += k) { int32_t s = 0; for (int i = 0; i < k; i++) s += w[i] * x[i]; acc[r] += s; }
}
static void gemv_block(const int8_t *w, const int8_t *x, int32_t *acc, int rows, int k)
{
    if (q8_pld) { if (k == 96) gemv_k(w, x, acc, rows, 96, 1); else gemv_k(w, x, acc, rows, k, 1); }
    else        { if (k == 96) gemv_k(w, x, acc, rows, 96, 0); else gemv_k(w, x, acc, rows, k, 0); }
}
