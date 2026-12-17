#!/bin/sh
# Build everything in this tree (Docker only; nothing is installed on the host):
#   1. bootloader 0.2            scripts/build.sh        -> out/open705_bootloader.bin, out/open705_install.dat, out/fwm/*.fwm, probes
#   2. sub-CPU firmware 2.00     sub/ (make)    -> sub/out/open705_sub_diag.bin, open705_substub.bin
#      + check that the image embedded in the diagnostics (main/diag/sub_diag_image.bin) is that build
#   3. diagnostics 0.6           scripts/build_diag.sh   -> out/open705_diag.fwm
#   4. DV-DSP reference link for the ref_* tests of emu/diag/test_m_dvdsp.py (optional: needs the QEMU machine's
#      C55x model sources, see emu/diag/m_dvdsp_ref/build.sh; without it those 6 tests are skipped)
# Then: scripts/test_all.sh
set -e
cd "$(dirname "$0")/.."
echo "== bootloader";   scripts/build.sh
echo "== sub-CPU firmware + embedded image check"; tools/sync_sub_image.sh
echo "== diagnostics";  scripts/build_diag.sh > out/diag_build.log 2>&1 || { cat out/diag_build.log; exit 1; }
grep -vE "^(CC|AS|GEN|LD) " out/diag_build.log || true
echo "== DV-DSP reference link"
sh emu/diag/m_dvdsp_ref/build.sh || echo "m_dvdsp_ref: NOT BUILT - the ref_* tests of test_m_dvdsp will be skipped"
echo "== time-signal reference tools (host build of main/diag/m_lftime_*.c, the reference simulators and recordings)"
sh emu/diag/m_lftime_ref/build.sh || echo "m_lftime_ref: NOT BUILT - the host_* / ref_* tests of test_m_lftime will be skipped"
echo "== images"
md5sum out/open705_bootloader.bin out/open705_install.dat out/open705_diag.fwm sub/out/open705_sub_diag.bin sub/out/open705_substub.bin main/diag/sub_diag_image.bin
