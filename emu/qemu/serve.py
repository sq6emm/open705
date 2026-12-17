#!/usr/bin/env python3
"""Keep one IC-705 QEMU machine running for the install rehearsal (rza1h-dev container, /qm read-only).

    docker run -d ... -e REH=/w/out/rehearsal rza1h-dev:latest python3 /w/emu/qemu/serve.py

Uses the QEMU tree's harness in its server mode (JSON proxy on 127.0.0.1:4445 inside the container;
emu/qemu/drive.py is the client), with three additions: the flash is one writable file that also
receives every program/erase ($REH/flash_rw.bin), the SD card is $REH/sd_pre.img (QEMU works on a
copy, /tmp/emu<pid>_sd.img), and USB port A of the radio ends at the unix socket /tmp/usba.sock.
The radio is not powered on here: drive.py does that.
"""
import os, sys
REH = os.environ.get("REH", "/w/out/rehearsal")
os.environ["Q705_FLASH"] = os.path.join(REH, "flash_rw.bin")
os.environ["Q705_FLASH_SAVE"] = os.path.join(REH, "flash_rw.bin")
os.environ["Q705_SD"] = os.path.join(REH, "sd_pre.img")
os.environ.setdefault("Q705_ICOUNT", "shift=3,sleep=off")
sys.path.insert(0, "/qm")
import harness

_Emu = harness.Emu


class Emu(_Emu):
    def __init__(self, *a, **k):
        if not k.get("attach") and not (a and a[0]):
            k["extra"] = ["-chardev", "socket,id=usba,path=/tmp/usba.sock,server=on,wait=off"]
            k["env_extra"] = {"RZA1H_DEBUG": os.environ.get("RZA1H_DEBUG", "wdt,usb0")}
            k["logfile"] = os.path.join(REH, "qemu.log")
            k["gdb"] = False
        _Emu.__init__(self, *a, **k)


harness.Emu = Emu
harness._serve(["serve", "--noboot"])
