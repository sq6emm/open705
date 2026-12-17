#!/bin/sh
# Run the built bootloader on the IC-705 QEMU machine (second emulator, independent of emu/svcemu.py):
# reset vector -> start code -> bootloader (no firmware-main in flash: it stays in its menu) -> SD + flash + USB console, then the
# hardware USB acceptance check (tools/hw_usb_check.py) over QEMU's own USB host model.
# Run after scripts/build.sh, on the build host. Needs the QEMU tree (path in $QM, mounted
# read-only) and the image rza1h-dev:latest. Results: out/qemu/ (usb_check.txt, qemu.log, sd_after.img).
set -e
cd "$(dirname "$0")/.."
QM="${QM:-$HOME/work/qemu7300}"
mkdir -p out/qemu
scripts/dk.sh qemu-prep python3 -c "
import sys; sys.path.insert(0, 'emu')
import testlib
open('out/qemu/flash.bin', 'wb').write(bytes(testlib.mk_flash()))
open('out/qemu/sd.img', 'wb').write(bytes(testlib.mk_sd({}, size_mb=64)))
"
docker run --rm --name "${DK_PREFIX:-svc705}-qemu" --label owner=claude --label task=svc705 --network none \
  --user "$(id -u):$(id -g)" -e HOME=/tmp -v "$QM:/qm:ro" -v "$HOME/work/open705:/w" -w /w \
  rza1h-dev:latest python3 /w/emu/qemu/run_svc.py "$@" > out/test_qemu.log 2>&1 || { tail -n 20 out/test_qemu.log; exit 1; }
grep -E "^(PASS|FAIL|WARN|VERDICT)" out/test_qemu.log | cut -c1-140
# the card after the run: the log file the bootloader wrote must be there and the file system clean
scripts/dk.sh qemu-sd python3 -c "
import sys; sys.path.insert(0, 'emu')
import testlib
img = bytearray(open('out/qemu/sd_after.img', 'rb').read())
log = (testlib.sd_read(img, '/OPEN705/LOG.TXT') or b'').decode(errors='replace')
rc, last = testlib.sd_fsck(img)
ok = 'main loop: menu' in log and 'con: init ok' in log and rc == 0
print('%s qemu/sdlog   %d lines in OPEN705/LOG.TXT on the card; fsck.vfat %d (%s)' % ('PASS' if ok else 'FAIL', len(log.splitlines()), rc, last))
sys.exit(0 if ok else 1)
"
