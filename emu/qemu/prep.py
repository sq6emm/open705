#!/usr/bin/env python3
"""Flash and card images for runs of the bootloader on a QEMU IC-705 machine (tools container, after scripts/build.sh):

    scripts/dk.sh qemu-prep python3 emu/qemu/prep.py          -> out/qemu/

  flash_menu.bin        bootloader + ICOM's firmware where firmware-main belongs (= right after the SD install):
                        no valid firmware-main -> the bootloader stays in its menu, LED code 4
  flash_fwm.bin         bootloader + the test firmware-main "dummy-ok 1.0": normal start hands over to it
  sd_plain.img          FAT32 card, empty
  sd_recovery_fwm.img   card with \\recovery.dat = a firmware-main package (dummy-ok 1.0)
  sd_recovery_icom.img  card with \\recovery.dat = ICOM's 705E140.dat
  sd_install.img        card with \\OPEN705\\NEW.FWM (dummy-ok 1.0) for `fwinstall /OPEN705/NEW.FWM`
This script only writes files; it starts no emulator."""
import hashlib, os, sys
HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, os.path.dirname(HERE))
import testlib
from testlib import mk_flash, mk_sd, fwm, rd, IN, OUT

out = os.path.join(OUT, "qemu"); os.makedirs(out, exist_ok=True)
files = {
    "flash_menu.bin": bytes(mk_flash("dump")),
    "flash_fwm.bin": bytes(mk_flash(fwm("ok"))),
    "sd_plain.img": bytes(mk_sd({}, size_mb=96)),
    "sd_recovery_fwm.img": bytes(mk_sd({"recovery.dat": fwm("ok")}, size_mb=96)),
    "sd_recovery_icom.img": bytes(mk_sd({"recovery.dat": rd(os.path.join(IN, "705E140.dat"))}, size_mb=96)),
    "sd_install.img": bytes(mk_sd({"OPEN705/NEW.FWM": fwm("ok")}, size_mb=96)),
}
for name, data in files.items():
    open(os.path.join(out, name), "wb").write(data)
    print("%-22s %9d bytes  md5 %s" % (name, len(data), hashlib.md5(data).hexdigest()))
