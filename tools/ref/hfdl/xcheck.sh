#!/bin/sh
# Cross-check of the open705 HFDL receiver against dumphfdl's (Docker only).
#   tools/ref/hfdl/xcheck.sh <dumphfdl-source-dir>
# 1. test_hfdl hfdl_xcheck_gen (main/digi/src/xstage/hf/build_hfdl.sh): our transmitter's frames (8 rates, 2 hard, 4 weak = reported only) as USB
#    audio (decoded by our dec_hfdl.c: <case>.ours) and as 16 kS/s complex baseband (<case>.cf32), the sent octets (<case>.want);
# 2. tools/ref/hfdl/build.sh: dumphfdl's physical layer (hfdlref);  3. hfdlref on every .cf32 (dial = centre = 8942 kHz);
# 4. per case: the PDU octets of dumphfdl, ours and the sent ones must agree (the first <PDU length> octets; dumphfdl's last
#    octets after the PDU may differ: its traceback reads 6 decisions past the block).
set -e
HERE=$(cd "$(dirname "$0")" && pwd); ROOT=$(cd "$HERE/../../.." && pwd)
SRC=$(cd "$1" && pwd); OUT="$ROOT/out/digi/host_hfdl"
"$ROOT/main/digi/src/xstage/hf/build_hfdl.sh" hfdl_xcheck_gen | grep -v '^ *|' | tail -12
"$HERE/build.sh" "$SRC" "$OUT" >/dev/null
fail=0
for w in "$OUT"/xc/*.want; do
  c=$(basename "$w" .want)
  "$HERE/run.sh" "$SRC" "$OUT" "xc/$c.cf32" cf32 16000 8942000 8942000 > "$OUT/xc/$c.ref" 2>/dev/null || true
  n=$(cut -d' ' -f1 "$w"); want=$(cut -d' ' -f2 "$w" | cut -c1-$((2 * n)))
  ref=$(grep -m1 '^PDU' "$OUT/xc/$c.ref" | sed 's/.* //' | cut -c1-$((2 * n)))
  rfcs=$(grep -m1 '^PDU' "$OUT/xc/$c.ref" | sed 's/.*fcs=\([a-z-]*\).*/\1/')
  rate=$(grep -m1 '^PDU' "$OUT/xc/$c.ref" | sed 's/.*rate=\([0-9]*\) slot=\(.\).*/\1 \2/')
  ours=$(grep -m1 '^OURS' "$OUT/xc/$c.ours" | sed 's/.* //' | cut -c1-$((2 * n)))
  r1=FAIL; r2=FAIL
  [ -n "$ref" ] && [ "$ref" = "$want" ] && r1=ok
  [ -n "$ours" ] && [ "$ours" = "$want" ] && r2=ok
  case $c in weak*) ;; *) [ "$r1" = ok ] && [ "$r2" = ok ] || fail=1 ;; esac   # (weak*: reported only)
  echo "$c: dumphfdl $r1 (rate/slot ${rate:-none}, fcs ${rfcs:-none}), open705 $r2, $n octets"
done
[ $fail = 0 ] && echo "xcheck: all agree" || { echo "xcheck: DISAGREE"; exit 1; }
