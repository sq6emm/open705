#!/bin/sh
# The dumphfdl reference for the open705 HFDL decoder tests (Docker only; not part of any build).
#   tools/ref/hfdl/build.sh <dumphfdl-source-dir> <out-dir>     image o705-hfdlref:1, binary <out-dir>/hfdlref
#   tools/ref/hfdl/run.sh <dumphfdl-source-dir> <out-dir> <args...>   (hfdlref --probe | hfdlref <iq> cf32 <rate> <centre> <chan>)
# Source: dumphfdl (GPL-3, szpajder/dumphfdl) commit bb7234bdf12ff1ca5f1dc99a5710555f968c4e6e: hfdl.c, block.c, fft.c,
# fft_fftw.c, fastddc.c, libcsdr*.c, input-common.c, input-file.c, input-helpers.c, metadata.c, crc.c, libfec/viterbi27_port.c
# compiled unchanged; shim/ stands in for config.h and the libacars type names (libacars itself is not packaged).
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
SRC=$(cd "$1" && pwd)
mkdir -p "$2"; OUT=$(cd "$2" && pwd)
docker build -q --label owner=claude -t o705-hfdlref:1 - < "$HERE/Dockerfile" >/dev/null
docker run --rm --name o705-jtty-hfdl-build --label owner=claude --user "$(id -u):$(id -g)" \
  -v "$SRC:/d:ro" -v "$HERE:/h:ro" -v "$OUT:/o" -w /o o705-hfdlref:1 sh -c '
  S=/d/src; gcc -O2 -g -std=gnu11 -w -I/h/shim -I$S -I$S/libfec /h/hfdlref.c $S/block.c $S/fft.c $S/fft_fftw.c $S/fastddc.c \
    $S/libcsdr.c $S/libcsdr_gpl.c $S/input-common.c $S/input-file.c $S/input-helpers.c $S/metadata.c $S/crc.c \
    $S/libfec/viterbi27_port.c -o /o/hfdlref -lliquid -lfftw3f -lm -lpthread'
echo "built $OUT/hfdlref"
