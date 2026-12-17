#!/bin/sh
# Compile the tests with selcc for both encodings and dump the code sections (run in the rust image).
set -e
B=/work/out/ifdsp/selache/target/release; T=/work/out/ifdsp/selache/t; H=$(cd "$(dirname "$0")" && pwd)
mkdir -p $T/isa $T/visa
for f in fir sm extra main; do
  for m in isa:ADSP-21478 visa:ADSP-21569; do
    d=${m%%:*}; p=${m##*:}
    $B/selcc -proc $p -S -o $T/$d/$f.s $H/tests/$f.c
    $B/selcc -proc $p -c -o $T/$d/$f.doj $H/tests/$f.c
    $B/seldump -ns '*swco*' $T/$d/$f.doj > $T/$d/$f.dump
  done
done
