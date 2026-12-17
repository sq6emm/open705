#!/bin/sh
# Compile the tests with g21k, convert, assemble with sasm.py, run in sharc_run, compare with the
# host. Runs INSIDE the project's tool container (gcc + python3; the i386 cc1/cpp are static):
#   IMG=rza1h-dev:latest ./docker.sh run sh run.sh
# Reads ifdsp/ (tools, core sources) without changing it; writes only /work/out/ifdsp/cc.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
IF=$HERE/..
OUT=${OUT:-/work/out/ifdsp/cc}
T=$OUT/t
CCBIN=${CCBIN:-$OUT/bin}                # where cc1 / cpp are (check.sh: the shared compiler, outputs in its own OUT)
CFLAGS21K=${CFLAGS21K:--O2}
mkdir -p "$T"
[ -x "$CCBIN/cc1" ] || { echo "no $CCBIN/cc1: run build_cc.sh in the open705-g21k:1 image first"; exit 1; }
for f in tests/fir tests/sm tests/extra tests/main rt/libcc; do
    b=$(basename $f)
    "$CCBIN/cpp" -undef -nostdinc -P "$HERE/$f.c" | "$CCBIN/cc1" -quiet $CFLAGS21K -o "$T/$b.s"
done
python3 -I -B "$HERE/g21k2sasm.py" "$T/fir.s" "$T/sm.s" "$T/extra.s" "$T/main.s" "$T/libcc.s" \
    -o "$T/cprog.inc" --dm 0xC1000 --map "$T/cprog.map" --sasm "$IF/tools/sharc"
printf '.include "%s"\n.include "cprog.inc"\n' "$HERE/rt/crt0.asm" > "$T/prog.asm"
python3 -I -B "$IF/tools/sharc/sasm.py" "$T/prog.asm" -o "$T/prog.bin" --list > "$T/prog.lst"
python3 -I -B "$IF/tools/sharc/sdis.py" "$T/prog.bin" > "$T/prog.dis" 2>&1 || true
echo "assembled: $(wc -l < "$T/prog.lst") instruction words"
# our own copy of the runner (same sources and flags as ifdsp/build.sh)
SRC=$IF/qemu-machine/src
[ -x "$OUT/sharc_run" ] || gcc -O2 -w -DSHARC_NO_AOT -I"$SRC" -o "$OUT/sharc_run" \
    "$IF/tools/sharc/sharc_run.c" "$SRC/sharc_core.c" "$SRC/sharc_iop.c" "$SRC/ak4951.c" -lm
gcc -O0 -w -DHOST -include stdio.h -o "$T/ref" "$HERE/tests/fir.c" "$HERE/tests/sm.c" "$HERE/tests/extra.c" "$HERE/tests/main.c"
"$T/ref" > "$T/ref.txt" || true      # main returns 0x1234 on purpose
python3 -I -B "$HERE/compare.py" "$T" "$OUT/sharc_run"
