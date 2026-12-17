#!/bin/sh
# Build the test firmware-main packages (inside the tools container, from the tree root):
#   out/fwm/dummy_ok.fwm        confirms, then idles         out/fwm/dummy_wdt.fwm    resets at once, never confirms
#   out/fwm/dummy_undef.fwm     faults before confirming     out/fwm/dummy_ret.fwm    returns to the bootloader's lr
#   out/fwm/dummy_cwdt.fwm      confirms, then resets        out/fwm/dummy_hang.fwm   loops, never confirms
set -e
mkdir -p build/fwm out/fwm
arm-none-eabi-gcc -mcpu=cortex-a9 -marm -nostdlib -Wl,-Ttext=0x20100000 -Wl,--build-id=none -o build/fwm/dummy.elf emu/fwmdummy/dummy.S
arm-none-eabi-objcopy -O binary build/fwm/dummy.elf build/fwm/dummy.bin
python3 - <<'PY'
import struct, sys
sys.path.insert(0, "tools")
import mkfwm
b = bytearray(open("build/fwm/dummy.bin", "rb").read())
assert b[4:8] == b"PARM"
for name, parm in (("ok", 0), ("wdt", 1), ("undef", 2), ("ret", 3), ("cwdt", 4), ("hang", 5)):
    struct.pack_into("<I", b, 8, parm)
    img = mkfwm.pack(bytes(b), "dummy-%s 1.0" % name)
    open("out/fwm/dummy_%s.fwm" % name, "wb").write(img)
    print("out/fwm/dummy_%s.fwm %d bytes" % (name, len(img)), mkfwm.parse(img)["sha256"][:16])
PY
