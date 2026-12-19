#!/bin/sh
# Make main/codec2/port/libm/libm.h from musl 1.2.5 src/internal/libm.h (run once when the musl version changes; any POSIX sh).
#   main/codec2/tools/mklibmh.sh <musl-1.2.5 tree>
# The prologue (port/libm/libm_head.h) replaces musl's includes and the long double unions; then musl's text from the line
# "Support non-nearest rounding mode" to the end, with every line naming "long double" (or a __...l helper) dropped.
set -e
D=$(cd "$(dirname "$0")/.." && pwd)
M="$1/src/internal/libm.h"
{
  cat "$D/port/libm/libm_head.h"
  sed -n '/Support non-nearest rounding mode/,$p' "$M" | sed -e '/^#ifndef fp_barrierl/,/^#endif/d' -e '/^#ifndef fp_force_evall/,/^#endif/d' \
    -e '/long double/d' -e '/^#if LDBL_MANT_DIG != DBL_MANT_DIG/,/^#endif/d' -e 's/fp_force_evall(x);/(void)0;/'
} > "$D/port/libm/libm.h"
