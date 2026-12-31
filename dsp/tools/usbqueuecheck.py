#!/usr/bin/env python3
"""Exercise the actual USB queue assembly against the SPORT transmit-buffer model."""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE / "sharc"))
import sasm


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--run", required=True)
    args = parser.parse_args()
    source = (HERE.parent / "src" / "board.inc").read_text()
    queue = source[source.index("ub_wr:"):source.index("# ---- (25O) Bluetooth AF:")]
    debug = source[source.index("dm46:"):source.index("dm_z:")]
    program = """
.equ SPCTL1, 0xC01
.equ TXSP1A, 0xC64
.equ BTW, 0xB3391
.equ USB_DROP, 0xB2496
.equ USB_Q, 0xB6A00
.equ USB_RP, 0xB6A20
.equ USB_WP, 0xB6A21
.equ RES, 0xC0000
.data USB_RP
.word USB_Q, USB_Q
.org 0x8C100
.entry start
start:
    R0 = 0x020189F1
    DM(SPCTL1) = R0
    R0 = 0x11000000
    DM(TXSP1A) = R0
    R0 = 0x22000000
    DM(BTW) = R0
    R4 = 0x33000000
    CALL ub_wr
    R0 = DM(USB_WP)
    DM(RES + 0) = R0
    R0 = DM(USB_Q)
    DM(RES + 1) = R0
    R0 = 0x44000000
    DM(BTW) = R0
    R4 = 0x55000000
    CALL ub_wr
    R0 = DM(USB_WP)
    DM(RES + 2) = R0
    R0 = DM(USB_Q + 1)
    DM(RES + 3) = R0
    R0 = DM(USB_Q + 2)
    DM(RES + 4) = R0
    R0 = DM(USB_RP)
    DM(RES + 5) = R0
    R0 = 0x020189F0
    DM(SPCTL1) = R0
    R0 = 0x020189F1
    DM(SPCTL1) = R0
    CALL usb_flush
    R0 = DM(USB_RP)
    DM(RES + 6) = R0
    R0 = 0x020189F0
    DM(SPCTL1) = R0
    R0 = 0x020189F1
    DM(SPCTL1) = R0
    CALL usb_flush
    R0 = DM(USB_RP)
    DM(RES + 7) = R0
    R0 = USB_Q + 31
    DM(USB_RP) = R0
    DM(USB_WP) = R0
    R0 = 0x11000000
    DM(TXSP1A) = R0
    R0 = 0x66000000
    DM(BTW) = R0
    R4 = 0x77000000
    CALL ub_wr
    R0 = DM(USB_WP)
    DM(RES + 8) = R0
    R0 = DM(USB_Q + 31)
    DM(RES + 9) = R0
    R0 = DM(USB_Q)
    DM(RES + 10) = R0
    R0 = USB_Q
    DM(USB_RP) = R0
    R0 = USB_Q + 30
    DM(USB_WP) = R0
    R0 = 0x88000000
    DM(BTW) = R0
    R4 = 0x99000000
    CALL ub_wr
    R0 = DM(USB_WP)
    DM(RES + 11) = R0
    R0 = DM(USB_DROP)
    DM(RES + 12) = R0
    R5 = 14
    CALL dm46
    DM(RES + 13) = R5
    BIT CLR MODE1 0x1000
    IDLE
cs_dbg:
    RTS
""" + debug + queue
    binary = sasm.Asm().run(program).binary()
    with tempfile.NamedTemporaryFile(suffix=".bin") as f:
        f.write(binary)
        f.flush()
        result = subprocess.run([args.run, "--prog", f.name, "-q", "-n", "10000",
                                 "--dw", "c0000:e"], capture_output=True, text=True, check=True)
    match = re.search(r"^DW c0000:((?: [0-9a-f]{8})+)", result.stdout, re.M)
    if not match:
        raise RuntimeError("runner did not return queue test results:\n" + result.stdout)
    values = [int(value, 16) for value in match.group(1).split()]
    expected = [
        (0xB6A01, "one-slot write retains right word"),
        (0x33000000, "retained right word"),
        (0xB6A03, "full SPORT queues the next pair"),
        (0x44000000, "queued left word"),
        (0x55000000, "queued right word"),
        (0xB6A00, "full SPORT does not consume queue"),
        (0xB6A02, "flush consumes only two available slots"),
        (0xB6A03, "flush consumes remaining word"),
        (0xB6A01, "pair wraps around the ring"),
        (0x66000000, "wrapped left word"),
        (0x77000000, "wrapped right word"),
        (0xB6A1E, "overflow does not commit a partial pair"),
        (1, "overflow counts one dropped frame"),
        (1, "debug read reports USB drops"),
    ]
    failed = False
    for index, (want, label) in enumerate(expected):
        got = values[index] if index < len(values) else None
        ok = got == want
        print("%s %s: %s (expected %08x)" %
              ("PASS" if ok else "FAIL", label, "%08x" % got if got is not None else "missing", want))
        failed |= not ok
    return int(failed)


if __name__ == "__main__":
    raise SystemExit(main())
