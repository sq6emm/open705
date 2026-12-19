/* vstubs.c - the two libavutil functions the trimmed build leaves out (open705, GPL-3.0-or-later, own code).
 * av_expr_parse_and_eval (libavutil/eval.c): options are never set from strings here, so number parsing is refused.
 * av_get_random_seed (libavutil/random_seed.c, /dev/random or the clock): a fixed seed - only dithering / hashing uses it. */
#include <stdint.h>
#include "libavutil/error.h"
#include "libavutil/eval.h"
#include "libavutil/random_seed.h"

int av_expr_parse_and_eval(double *res, const char *s, const char *const *const_names, const double *const_values,
                           const char *const *func1_names, double (*const *funcs1)(void *, double),
                           const char *const *func2_names, double (*const *funcs2)(void *, double, double),
                           void *opaque, int log_offset, void *log_ctx)
{
    (void)s; (void)const_names; (void)const_values; (void)func1_names; (void)funcs1; (void)func2_names; (void)funcs2;
    (void)opaque; (void)log_offset; (void)log_ctx;
    *res = 0;
    return AVERROR(ENOSYS);
}
uint32_t av_get_random_seed(void) { return 0x0705DA7Au; }
