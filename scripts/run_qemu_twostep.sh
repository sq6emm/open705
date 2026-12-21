#!/bin/sh
# The two-step install (docs/RELEASE_PACKAGES.md "Two-step install") on the IC-705 QEMU machine, after ICOM's updater wrote
# package A (emu/qemu/test_twostep.py): full (card = the release's sdcard/), nofile (no recovery.dat: the step-1 installer
# stops in the menu), again (recovery.dat added to that card, machine started again from its flash = a power cycle).
#   scripts/run_qemu_twostep.sh [<release dir>]      default: the newest out/release/<ver>; results in out/qemu_twostep/
# Needs the QEMU tree ($QM, mounted read-only), the image rza1h-dev:latest, inputs/dump1.bin (the stock flash). Docker only.
set -e
cd "$(dirname "$0")/.."
QM="${QM:-$HOME/work/qemu7300}"
REL="${1:-$(ls -d out/release/[0-9]*v[0-9][0-9] | sort | tail -1)}"
O=out/qemu_twostep
rm -rf "$O"; mkdir -p "$O"
P="${DK_PREFIX:-svc705}"
scripts/dk.sh qemu2s-prep python3 -I emu/qemu/test_twostep.py prep "$REL" "$O"
q() {   # one QEMU run: case, flash, card
    docker run --rm --name "$P-qemu2s-$1" --label owner=claude --label task=svc705 --network none \
      --user "$(id -u):$(id -g)" -e HOME=/tmp -v "$QM:/qm:ro" -v "$PWD:/w" -w /w \
      rza1h-dev:latest python3 -u /w/emu/qemu/test_twostep.py run "$1" "/w/$O" "/w/$2" "/w/$3" > "$O/$1.log" 2>&1 || { tail -n 20 "$O/$1.log"; exit 1; }
    grep "guest" "$O/$1.log" | cut -c1-120
}
q full "$O/flash_in.bin" "$O/sd_full.img" &
q nofile "$O/flash_in.bin" "$O/sd_nofile.img"
wait
scripts/dk.sh qemu2s-addrec python3 -I emu/qemu/test_twostep.py addrec "$REL" "$O" nofile_sd.img sd_again.img
q again "$O/nofile_flash.bin" "$O/sd_again.img"
scripts/dk.sh qemu2s-verify python3 -I emu/qemu/test_twostep.py verify "$REL" "$O"
