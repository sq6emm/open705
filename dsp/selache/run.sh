#!/bin/sh
# EXPERIMENT run (in rza1h-dev: gcc + python3): link, build the host reference and our own copy of
# the runner (same sources and flags as ifdsp/build.sh), run, compare.
set -e
H=$(cd "$(dirname "$0")" && pwd); IF=$H/..; OUT=/work/out/ifdsp/selache; T=$OUT/t/run
python3 -I -B $H/sel2sht.py -o $T/prog.bin --map $T/prog.map $T/crt0.doj $T/fir.doj $T/sm.doj $T/extra.doj $T/main.doj $T/fdiv.doj $T/runtime.doj
python3 -I -B $IF/tools/sharc/sdis.py $T/prog.bin > $T/prog.dis 2>&1 || true
SRC=$IF/qemu-machine/src
[ -x "$OUT/sharc_run" ] || gcc -O2 -w -DSHARC_NO_AOT -I"$SRC" -o "$OUT/sharc_run" \
    "$IF/tools/sharc/sharc_run.c" "$SRC/sharc_core.c" "$SRC/sharc_iop.c" "$SRC/ak4951.c" -lm
gcc -O0 -w -DHOST -include stdio.h -o $T/ref $H/tests/fir.c $H/tests/sm.c $H/tests/extra.c $H/tests/main.c
$T/ref > $T/ref.txt || true
python3 -I -B $H/compare.py $T $OUT/sharc_run "$@"
