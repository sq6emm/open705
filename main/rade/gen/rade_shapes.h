/* open705 - the weight shapes of the RADE / Opus models (main/rade/gen/*_shapes.c, made by tools/rade/mkshapes.py from the
 * upstream data files) for the radio benchmark (main/modules/radeb): the arrays are filled with pseudo-random values in RAM.
 * debug_float = 1: one of the float copies of a quantised layer that Opus's own build leaves out (DISABLE_DEBUG_FLOAT); rade_c keeps
 * them (its default, float weights) - the benchmark's "int8 variant" leaves them out, as Opus does. */
#ifndef RADE_SHAPES_H
#define RADE_SHAPES_H
#include "nnet.h"
struct rade_shape { const char *name; int type; int bytes; int debug_float; };
extern const struct rade_shape fargan_shapes[], pitchdnn_shapes[], radedec_shapes[], radeenc_shapes[], radedec_v2_shapes[], radeenc_v2_shapes[], radesync_shapes[];
extern const int fargan_nshapes, pitchdnn_nshapes, radedec_nshapes, radeenc_nshapes, radedec_v2_nshapes, radeenc_v2_nshapes, radesync_nshapes;
#endif
