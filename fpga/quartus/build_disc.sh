#!/bin/sh
# Quartus Prime Lite compile of the M2 "listen-only pin-discovery" top (ic705_disc_top) in local
# Docker (no ssh, no network), followed by the pin-direction check, which fails the build if any
# hidden ball is not a plain input or if anything but FRM can drive.
#   fpga/quartus/build_disc.sh -> copies rtl_m2/ + quartus/ic705_disc.* to out/fpga/qbuild_disc/,
#                                 compiles there, copies summaries, the .pin file and the check
#                                 result to out/fpga/reports/. The .rbf stays in
#                                 out/fpga/qbuild_disc/quartus/output_files/.
# A failed pin check deletes the .rbf it does not vouch for.
# Only out/fpga/qbuild_disc is deleted (rebuilt by this script). Nothing is written to the source
# tree. OPEN705_TAG names the containers (default disc).
set -e
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
TAG=${OPEN705_TAG:-disc}
B="$ROOT/out/fpga/qbuild_disc"
R="$ROOT/out/fpga/reports"
rm -rf "$B"
mkdir -p "$B/quartus" "$R"
cp -r "$ROOT/fpga/rtl_m2" "$B/"
cp "$ROOT"/fpga/quartus/ic705_disc.qpf "$ROOT"/fpga/quartus/ic705_disc.qsf "$ROOT"/fpga/quartus/ic705_disc.sdc "$B/quartus/"
docker run --rm --network none --name "open705-fpga-$TAG" --label owner=claude \
  --user "$(id -u):$(id -g)" -v q705fpga-quartus:/opt/q:ro -v "$ROOT:/work" \
  -w /work/out/fpga/qbuild_disc/quartus -e HOME=/tmp q705fpga-qbase:1 \
  sh -c '/opt/q/intelFPGA_lite/quartus/bin/quartus_sh --flow compile ic705_disc > /work/out/fpga/qbuild_disc/compile.log 2>&1; rc=$?; echo EXIT $rc; tail -5 /work/out/fpga/qbuild_disc/compile.log; exit $rc'
O="$B/quartus/output_files"
cp "$O"/*.summary "$O"/ic705_disc.pin "$R/"
docker run --rm --network none --name "open705-fpga-$TAG-pins" --label owner=claude \
  --user "$(id -u):$(id -g)" -v "$ROOT:/work" -w /work/fpga -e HOME=/tmp -e PYTHONDONTWRITEBYTECODE=1 \
  q705fpga-dev:1 sh -c 'python3 model/gen_m2.py --check && python3 quartus/check_pins.py /work/out/fpga/qbuild_disc/quartus/output_files quartus/ic705_disc.qsf && python3 quartus/check_pins.py --selftest /work/out/fpga/qbuild_disc/quartus/output_files quartus/ic705_disc.qsf' \
  | tee "$R/ic705_disc.pincheck.txt"
grep -q '^PINCHECK PASS' "$R/ic705_disc.pincheck.txt" || { echo "pin check FAILED: do not use this bitstream"; rm -f "$O"/ic705_disc.rbf; exit 1; }
grep -q '^PINCHECK SELFTEST PASS' "$R/ic705_disc.pincheck.txt" || { echo "pin check self-test FAILED: the check cannot be trusted"; rm -f "$O"/ic705_disc.rbf; exit 1; }
ls -la "$O"/ic705_disc.rbf
