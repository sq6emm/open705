#!/bin/sh
# Cross-check of the open705 JTTY receiver with WSJT-X v3.2.0-rc1's own encoder and decoder (Docker only).
#   main/digi/tools/jtty_xcheck.sh <jttyref-out-dir>          (tools/ref/jttyref/build.sh <wsjtx-src> <jttyref-out-dir> first)
# sjtty (the upstream encoder + noise) writes 12 kS/s captures out/digi/jtty/<case>_<n>.wav: clean messages of 1 .. 3 frames on
# channel 0 (1500 Hz) and channels 1 / 2 (1300 / 1700 Hz), and noisy ones at -13 / -15 / -17 dB (2500 Hz); rjtty (the upstream
# decoder, f0 1500, FTol 20 as the WSJT-X GUI defaults, smin 4.6) decodes each into <case>_<n>.ref; then `test_jtty ref` decodes
# the same files (resampled to 8 kS/s) and lists every message only one side found.  Exit 0 = the host test ran.
set -e
ROOT=$(cd "$(dirname "$0")/../../.." && pwd)
REF=$(cd "$1" && pwd)
D="$ROOT/out/digi/jtty"
rm -rf "$D"; mkdir -p "$D"
R="$ROOT/tools/ref/jttyref/run.sh"
gen() {   # name message f0 dt nfiles snr
    mkdir -p "$D/tmp"; (cd "$D/tmp" && rm -f ./*.wav && "$R" "$REF" sjtty "$2" "$3" "$4" 0 0 384 "$5" "$6" > /dev/null)
    for f in "$D"/tmp/*.wav; do n=$(basename "$f" .wav); mv "$f" "$D/$1_${n#000000_}.wav"; done
}
gen clean_cq     "CQ K1ABC CQ"            1500 0.30 1 99
gen clean_exch   "WB9XYZ 599 123"         1500 0.10 1 99
gen clean_text   "HELLO WORLD"            1500 0.45 1 99
gen clean_tunow  "TU NOW JA6DEF 599 102"  1500 0.20 1 99
gen clean_fd     "1D EMA"                 1300 0.25 1 99
gen clean_agn    "K1ABC AGN?"             1700 0.05 1 99
gen clean_grid   "599 FN42"               1650 0.35 1 99
gen clean_long   "QRL? THIS IS SQ6EMM TESTING JTTY" 1500 0.15 1 99
gen snr13        "WB9XYZ 599 123"         1500 0.30 10 -13
gen snr15        "CQ KA1ABC CQ"           1500 0.30 10 -15
gen snr17        "CQ KA1ABC CQ"           1500 0.30 10 -17
gen ch1snr14     "JA6DEF"                 1350 0.20 10 -14
rmdir "$D/tmp"
docker run --rm --name o705-jtty-ref-dec --label owner=claude --user "$(id -u):$(id -g)" -v "$REF:/o:ro" -v "$D:/w" -w /w o705-jttyref:1 sh -c '
  for f in *.wav; do /o/rjtty 4.6 0 384 1500 20 "$f" > "${f%.wav}.ref"; done'
cd "$ROOT"
NAME=jtty main/digi/tools/host.sh sh -c "make -s -j8 O=/o/host_jtty AGENT_PAT='jtty* digi_jtty test_jtty' /o/host_jtty/test_jtty && /o/host_jtty/test_jtty ${XCHECK_MODE:-ref} /o/jtty" | tee "$D/xcheck.txt"
