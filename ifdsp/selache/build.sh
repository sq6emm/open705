#!/bin/sh
# EXPERIMENT build (run in the rust image open705-selache:1): selcc -S for the tests and the two
# libsel pieces they need, fix2147x.py is NOT run here (python lives in the other image); this
# script only compiles C to assembly (stage 1) or assembles fixed text to ISA objects (stage 2).
set -e
B=/work/out/ifdsp/selache/target/release; T=/work/out/ifdsp/selache/t/run; H=$(cd "$(dirname "$0")" && pwd)
L=/work/out/ifdsp/selache/src/libsel
mkdir -p $T
case "$1" in
1)  for f in fir sm extra main; do $B/selcc -proc ADSP-21478 -S -o $T/$f.s $H/tests/$f.c; done
    $B/selcc -proc ADSP-21478 -I $L/include -S -o $T/fdiv.s $L/src/support/fdiv.c
    cp $L/src/support/runtime.s $T/runtime.s; cp $H/rt/crt0.s $T/crt0.s ;;
2)  for f in crt0 fir sm extra main fdiv runtime; do $B/selas -proc ADSP-21478 -o $T/$f.doj $T/$f.fix.s; done ;;
esac
