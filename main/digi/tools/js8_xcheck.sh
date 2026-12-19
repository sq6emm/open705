#!/bin/sh
# Cross-check of the open705 JS8 decoder with JS8Call's own decoder on the same captures (Docker only).
#   main/digi/tools/js8_xcheck.sh <js8call-source-dir>
# test_js8 captures -> out/digi/js8/<name>.s16 (8 kS/s, one period, three frames) + <name>.txt (submode, expected frames);
# js8ref dec (JS8Call a7ff1be0's decoder, tools/ref/js8ref) and test_js8's decoder (captures_dec) both decode each file;
# a line per capture and frame: ref / ours found, SNR.  Exit 0 = every expected frame found by both.
set -e
ROOT=$(cd "$(dirname "$0")/../../.." && pwd)
SRC=$(cd "$1" && pwd)
cd "$ROOT"
NAME=dec3x main/digi/tools/host.sh sh -c "make -s -j16 /o/host/test_js8 && /o/host/test_js8 captures captures_dec" > out/digi/js8/ours.txt
docker run --rm -e LC_ALL=C.UTF-8 --label owner=claude --user "$(id -u):$(id -g)" -v "$SRC:/src:ro" -v "$ROOT/out/digi/js8:/w" -w /w o705-js8ref:1 sh -c '
for t in *.txt; do n=${t%.txt}; case $n in ours|ref|xcheck) continue;; esac
  sm=$(head -1 $t); echo "== $n $sm"; /src/js8ref dec $sm $n.s16; done' > out/digi/js8/ref.txt
bad=0
for t in out/digi/js8/*.txt; do
  n=$(basename "$t" .txt); case $n in ours|ref|xcheck) continue;; esac
  tail -n +2 "$t" | while read -r fr bits f0 dt snr; do
    r=$(awk -v n="$n" -v fr="$fr" '$1=="=="{c=($2==n)} c && $1=="DEC" && $5==fr {print "ref snr " $2 " dt " $3 " f " $4; exit}' out/digi/js8/ref.txt)
    o=$(awk -v n="$n" -v fr="$fr" '$1=="CAP"{c=($2==n)} c && $1=="DEC" && $2==fr {print "ours snr " $3 " dt " $4 " f " $5; exit}' out/digi/js8/ours.txt)
    printf "%-18s %s %s gen snr %s | %s | %s\n" "$n" "$fr" "$bits" "$snr" "${r:-ref MISSING}" "${o:-ours MISSING}"
  done
done | tee out/digi/js8/xcheck.txt
! grep -q MISSING out/digi/js8/xcheck.txt
