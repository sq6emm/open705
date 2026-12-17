#!/bin/sh
# Build the optional host reference tools of module m_lftime as static binaries into build/diag_lftime_ref/
# (used by emu/diag/test_m_lftime.py; its host_* / ref_* tests are SKIPPED when they are missing):
#   lft_host       the firmware's own decoder sources (main/diag/m_lftime_*.c), natively
#   lft_resamp     8 kHz <-> 10 kHz for the reference simulator
#   ecz_sim_ref    the owner's e-CzasPL host simulator, UNCHANGED sources (eczas/Firmware/host/sim.c + src/core)
#   dcfminsim_ref  the owner's DCF77 host simulator, UNCHANGED sources (firmware/host/dcfminsim.c + common)
#   rec/           the IC-705 recordings of the reference repository (eczas/Firmware/host/data), copied
# The reference repository is mounted read-only; nothing is installed on the host.
# (build/diag_lftime_ref: scripts/build.sh empties build/ except diag* - the name keeps these binaries.)
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"; ROOT="$(cd "$HERE/../../.." && pwd)"
REF="${LFT_REF:-$ROOT/../ref_eczas_dcf/repo}"
OUT="$ROOT/build/diag_lftime_ref"
mkdir -p "$OUT/rec"
docker run --rm --name "${DK_PREFIX:-o705lf}-lftref" --label owner=claude --user "$(id -u):$(id -g)" \
  -v "$ROOT/main/diag:/diag:ro" -v "$HERE:/src:ro" -v "$OUT:/out" -w /out python:3.12 sh -c '
  set -e
  gcc -O2 -Wall -Wextra -static -I/diag -o lft_host /src/lft_host.c /diag/m_lftime_ecz.c /diag/m_lftime_ecz_dsp.c \
      /diag/m_lftime_ecz_frame.c /diag/m_lftime_ecz_tk.c /diag/m_lftime_sintab.c /diag/m_lftime_dcf.c -lm
  gcc -O2 -static -o lft_resamp /src/lft_resamp.c -lm'
if [ -d "$REF/eczas/Firmware/src/core" ]; then
  docker run --rm --name "${DK_PREFIX:-o705lf}-lftref2" --label owner=claude --user "$(id -u):$(id -g)" \
    -v "$REF:/ref:ro" -v "$OUT:/out" -w /out python:3.12 sh -c '
    set -e
    C=/ref/eczas/Firmware/src/core; F=/ref/firmware
    gcc -O2 -static -I$C -o ecz_sim_ref /ref/eczas/Firmware/host/sim.c $C/dsp.c $C/frame.c $C/timekeeper.c $C/sintab.c -lm
    gcc -O2 -static -I$F/common -I$C -o dcfminsim_ref $F/host/dcfminsim.c $F/common/coh.c $F/common/dcf.c $F/common/dcfbits.c -lm
    cp /ref/eczas/Firmware/host/data/*.wav /ref/eczas/Firmware/host/data/README.md rec/'
else
  echo "m_lftime_ref: reference repository not found at $REF - only lft_host built (ref_* tests will be skipped)"
fi
ls -la "$OUT"
