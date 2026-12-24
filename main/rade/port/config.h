/* open705 - Opus / rade_c config.h for the bare-metal Cortex-A9 harness (tools/rade/arm, docs/FREEDV_RADE.md): float build, no RTCD,
 * NEON through the compiler (-mfpu=neon-vfpv3: dnn/vec.h picks vec_neon.h), C99 variable-length arrays as Opus's configure sets. */
#ifndef O705_RADE_CONFIG_H
#define O705_RADE_CONFIG_H
#define OPUS_BUILD
#define VAR_ARRAYS 1
#define FLOAT_APPROX 1
#define DISABLE_DEBUG_FLOAT 1
#define HAVE_STDINT_H 1
#define PACKAGE_VERSION "1.6.1"
#define restrict __restrict
#endif
