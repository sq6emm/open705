#!/bin/sh
# Quartus Prime Lite compile of the IC521 design in local Docker (no ssh, no network).
#   fpga/quartus/build.sh   -> copies rtl/ + quartus/ to out/fpga/qbuild/, compiles there,
#                              copies the *.summary files and the .pin file to out/fpga/reports/,
#                              then checks the configuration balls of the fit (check_pins.py --full:
#                              passive serial, DCLK / DATA0 not driven) and fails without its PASS line
# Image q705fpga-qbase:1 (Ubuntu 22.04 + Quartus' runtime libraries); Quartus Lite 25.1std +
# the Cyclone 10 LP device package live in the named volume q705fpga-quartus (mounted read-only).
# Nothing is written into the source tree. OPEN705_TAG names the container (default quartus).
set -e
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
TAG=${OPEN705_TAG:-quartus}
# IC705_TX=1: the transmit image (macro IC705_TX: TX_EN = 1, DAC balls driven), built in out/fpga/qbuild_t/
# QSEED=n: fitter seed n (default: the .qsf's), built in ...qbuild[_t]_s<n>/
SFX="${IC705_TX:+_t}${QSEED:+_s$QSEED}"
B="$ROOT/out/fpga/qbuild$SFX"
QB="qbuild$SFX"
rm -rf "$B"
mkdir -p "$B" "$ROOT/out/fpga/reports$SFX"
cp -r "$ROOT/fpga/rtl" "$ROOT/fpga/quartus" "$B/"
cp "$ROOT"/fpga/rtl/*.hex "$B/quartus/"
[ -z "$IC705_TX" ] || echo 'set_global_assignment -name VERILOG_MACRO "IC705_TX=1"' >> "$B/quartus/ic705_fpga.qsf"
[ -z "$QSEED" ] || echo "set_global_assignment -name SEED $QSEED" >> "$B/quartus/ic705_fpga.qsf"
docker run --rm --network none --name "open705-fpga-$TAG" --label owner=claude \
  --user "$(id -u):$(id -g)" -v q705fpga-quartus:/opt/q:ro -v "$ROOT:/work" \
  -w "/work/out/fpga/$QB/quartus" -e HOME=/tmp -e QB="$QB" q705fpga-qbase:1 \
  sh -c '/opt/q/intelFPGA_lite/quartus/bin/quartus_sh --flow compile ic705_fpga > /work/out/fpga/$QB/compile.log 2>&1; rc=$?; echo EXIT $rc; tail -5 /work/out/fpga/$QB/compile.log; exit $rc'
O="$B/quartus/output_files"
R="$ROOT/out/fpga/reports$SFX"
cp "$O"/*.summary "$O"/ic705_fpga.pin "$R/"
docker run --rm --network none --name "open705-fpga-$TAG-pins" --label owner=claude \
  --user "$(id -u):$(id -g)" -v "$ROOT:/work" -w /work/fpga -e HOME=/tmp -e PYTHONDONTWRITEBYTECODE=1 -e QB="$QB" \
  q705fpga-dev:1 sh -c 'python3 quartus/check_pins.py --full /work/out/fpga/$QB/quartus/output_files /work/out/fpga/$QB/quartus/ic705_fpga.qsf; python3 quartus/check_pins.py --full-selftest /work/out/fpga/$QB/quartus/output_files /work/out/fpga/$QB/quartus/ic705_fpga.qsf' \
  | tee "$R/ic705_fpga.pincheck.txt"
grep -q '^PINCHECK-FULL PASS' "$R/ic705_fpga.pincheck.txt" || { echo "configuration-pin check FAILED"; rm -f "$O"/ic705_fpga.rbf; exit 1; }
grep -q '^PINCHECK-FULL SELFTEST PASS' "$R/ic705_fpga.pincheck.txt" || { echo "configuration-pin self-test FAILED: the check cannot be trusted"; rm -f "$O"/ic705_fpga.rbf; exit 1; }
ls -la "$O"/*.rbf
