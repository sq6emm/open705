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
B="$ROOT/out/fpga/qbuild"
rm -rf "$B"
mkdir -p "$B" "$ROOT/out/fpga/reports"
cp -r "$ROOT/fpga/rtl" "$ROOT/fpga/quartus" "$B/"
cp "$ROOT"/fpga/rtl/*.hex "$B/quartus/"
# IC705_TX=1 fpga/quartus/build.sh: the transmit image (OWN..T: TX_EN = 1, DAC balls outputs, docs/TX_OWN.md), the one the
# product firmware loads; the macro is added to the copied .qsf only
if [ "${IC705_TX:-0}" = 1 ]; then echo 'set_global_assignment -name VERILOG_MACRO "IC705_TX=1"' >> "$B/quartus/ic705_fpga.qsf"; fi
docker run --rm --network none --name "open705-fpga-$TAG" --label owner=claude \
  --user "$(id -u):$(id -g)" -v q705fpga-quartus:/opt/q:ro -v "$ROOT:/work" \
  -w /work/out/fpga/qbuild/quartus -e HOME=/tmp q705fpga-qbase:1 \
  sh -c '/opt/q/intelFPGA_lite/quartus/bin/quartus_sh --flow compile ic705_fpga > /work/out/fpga/qbuild/compile.log 2>&1; rc=$?; echo EXIT $rc; tail -5 /work/out/fpga/qbuild/compile.log; exit $rc'
O="$B/quartus/output_files"
R="$ROOT/out/fpga/reports"
cp "$O"/*.summary "$O"/ic705_fpga.pin "$R/"
docker run --rm --network none --name "open705-fpga-$TAG-pins" --label owner=claude \
  --user "$(id -u):$(id -g)" -v "$ROOT:/work" -w /work/fpga -e HOME=/tmp -e PYTHONDONTWRITEBYTECODE=1 \
  q705fpga-dev:1 sh -c 'python3 quartus/check_pins.py --full /work/out/fpga/qbuild/quartus/output_files quartus/ic705_fpga.qsf; python3 quartus/check_pins.py --full-selftest /work/out/fpga/qbuild/quartus/output_files quartus/ic705_fpga.qsf' \
  | tee "$R/ic705_fpga.pincheck.txt"
grep -q '^PINCHECK-FULL PASS' "$R/ic705_fpga.pincheck.txt" || { echo "configuration-pin check FAILED"; rm -f "$O"/ic705_fpga.rbf; exit 1; }
grep -q '^PINCHECK-FULL SELFTEST PASS' "$R/ic705_fpga.pincheck.txt" || { echo "configuration-pin self-test FAILED: the check cannot be trusted"; rm -f "$O"/ic705_fpga.rbf; exit 1; }
ls -la "$O"/*.rbf
