#!/usr/bin/env python3
"""USB acceptance check of the open705 bootloader on a real IC-705.

    hw_usb_check.py [-p PORT] [--wait SECONDS] [--bulk BYTES] [--fault-test] [-o REPORT]

Run it on the PC the radio is plugged into, after the bootloader was installed and stays in its menu.
Without -p the port is found by USB id 1209:0705; --wait keeps looking for that long.

It exercises what the emulator cannot prove about the USB console (main/bootloader/core/usb/README.md, "Not
verifiable without hardware"): enumeration and the VBUS0 sense path, 1/2/3-byte FIFO tails,
payloads around and at multiples of the 64-byte packet size, a larger transfer checked against the
radio's own CRC, and that the link stays up meanwhile. Every block is fresh random data, so data
left in RAM by an earlier run cannot pass for a write that did not happen.

It only talks to the debug monitor (ver, usb, crc, log, rb, wb) and only writes user RAM
0x20101000..0x209EFFFF: no flash, no SD card, no protected register, nothing is unlocked. A program
loaded at 0x20100000 that is larger than 4 KiB is overwritten.

--fault-test additionally reads an unmapped address to see the monitor recover from the data
abort. If aborts are not synchronous on the real bus the monitor may hang (recover: hold POWER 5 s,
or remove power) - so it is off by default; run it once the rest passes.

Exit code: 0 = PASS, 1 = PASS with warnings (WARN), 2 = FAIL, 3 = no usable device.
"""
import argparse
import glob
import os
import random
import re
import sys
import time
import zlib

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "gdbtool"))

VID, PID = "1209", "0705"
BASE = 0x20101000                      # user RAM, above a probe loaded at 0x20100000
USER_END = 0x209F0000                  # first address after user RAM (the debuggee stack follows)
MAX_BULK = USER_END - BASE
FAULT_ADDR = 0xFFFFF000                # unmapped: the monitor must answer with a fault, not die
# packet tails of 1/2/3 bytes, sizes around one and two 64-byte packets, exact multiples of 64
TAIL_SIZES = (1, 2, 3, 4, 5, 6, 7, 61, 62, 63, 64, 65, 66, 67, 127, 128, 129, 191, 192, 1023, 1024, 4096)
RANK = {"PASS": 0, "WARN": 1, "FAIL": 2}


class _Broken(Exception):
    """a check that lost the link midway; the text is the detail to report"""


def _usb_fields(text):
    """`usb` prints 'name value' pairs; return them as a dict of ints (hex for the register dumps)"""
    out = {"forced": 1 if "(forced)" in text else 0}
    for name, val in re.findall(r"\b([A-Za-z][A-Za-z0-9]*) ([0-9a-fA-F]+)\b", text.replace("(forced)", "")):
        out[name] = int(val, 16 if name.isupper() else 10)
    return out


def _crc_ok(answer, blk):
    m = re.search(r"=CRC ([0-9a-fA-F]{8})", answer)
    return bool(m) and int(m.group(1), 16) == zlib.crc32(blk)


def run_checks(link, bulk=100000, fault_test=False, base=BASE, seed=None, resync_wait=3.5):
    """Run the acceptance checks over a monitor link (tools/gdbtool/svc705.Link or compatible).
    Returns a list of dicts {name, status: PASS|WARN|FAIL, detail}. resync_wait: seconds to let the
    monitor's 3 s binary-transfer timeout expire before the prompt is looked for again."""
    if base != BASE or not 1 <= bulk <= MAX_BULK:
        raise ValueError("bulk must be 1..%d bytes at 0x%08x" % (MAX_BULK, BASE))
    res = []
    rnd = random.Random(seed)
    fresh = lambda n: bytes(rnd.getrandbits(8) for _ in range(n)) if n < 4096 else rnd.getrandbits(8 * n).to_bytes(n, "little")
    before = {}

    def console():
        link.sync()
        ver = link.cmd("ver").strip()
        if "bootloader 0." not in ver: return "FAIL", ver
        if "unlocked" in ver: return "WARN", "monitor is unlocked (type `lock`): " + ver
        return "PASS", ver

    def usb_link():
        txt = link.cmd("usb")
        f = _usb_fields(txt); before.update(f)
        flat = " | ".join(txt.strip().splitlines())
        if f.get("configured") != 1: return "FAIL", "not configured: " + flat
        if f.get("speed") != 2: return "FAIL", "not full speed: " + flat
        if f["forced"]: return "WARN", "D+ pull-up was forced: VBUS0 sense path did not report the host: " + flat
        return "PASS", flat

    def tails():
        bad = []
        for n in TAIL_SIZES:
            blk = fresh(n)
            try:
                link.write_mem(base, blk)
                if link.read_mem(base, n) != blk or not _crc_ok(link.cmd("crc 0x%x %d" % (base, n)), blk): bad.append(str(n))
            except Exception as e:                           # the sizes found so far are the useful part
                bad.append("%d(%s)" % (n, type(e).__name__))
                raise _Broken("sizes with wrong data: %s - stopped there: %s" % (" ".join(bad), e))
        if bad: return "FAIL", "sizes with wrong data: " + " ".join(bad)
        return "PASS", "%d sizes ok (%d..%d bytes)" % (len(TAIL_SIZES), TAIL_SIZES[0], TAIL_SIZES[-1])

    def bulk_xfer():
        blk = fresh(bulk)
        t0 = time.time(); link.write_mem(base, blk)
        t1 = time.time(); back = link.read_mem(base, bulk)
        t2 = time.time()
        crc = link.cmd("crc 0x%x %d" % (base, bulk))
        if back != blk: return "FAIL", "read-back differs from the data sent"
        if not _crc_ok(crc, blk): return "FAIL", "radio RAM differs from the data sent (monitor says %s)" % crc.strip()
        rate = lambda dt: "%.0f kB/s" % (bulk / 1000.0 / dt) if dt > 0.001 else "n/a"
        return "PASS", "%d bytes; put %s, get %s; CRC confirmed by the radio" % (bulk, rate(t1 - t0), rate(t2 - t1))

    def fault():
        try:
            link.read_mem(FAULT_ADDR, 64)
            return "FAIL", "reading 0x%08x gave data instead of a fault" % FAULT_ADDR
        except IOError as e:
            msg = str(e)
        ver = link.cmd("ver")
        if "fault" not in msg: return "FAIL", "unexpected answer: " + msg
        return ("PASS" if "bootloader 0." in ver else "FAIL"), "fault reported (%s), monitor alive" % msg

    def stable():
        f = _usb_fields(link.cmd("usb"))
        if "bootloader 0." not in link.cmd("ver"): return "FAIL", "monitor does not answer `ver` after the transfers"
        if f.get("configured") != 1: return "FAIL", "link no longer configured"
        notes = ["%s %d -> %d" % (k, before[k], f.get(k, 0)) for k in ("resets", "txdrop") if k in before and f.get(k, 0) != before[k]]
        if notes: return "WARN", "changed during the run: " + ", ".join(notes)
        return "PASS", "no bus reset, no dropped console bytes; rx %d tx %d bytes" % (f.get("rx", 0), f.get("tx", 0))

    def log():
        lines = [l.strip() for l in link.cmd("log", 30).splitlines() if "usb:" in l or "con:" in l]
        if not lines: return "WARN", "no usb: lines in the log"
        return "PASS", "\n".join(lines)

    checks = [("console", console), ("link", usb_link), ("tails", tails), ("bulk", bulk_xfer)]
    if fault_test: checks.append(("fault", fault))
    checks += [("stable", stable), ("log", log)]
    for name, fn in checks:
        try:
            status, detail = fn(); lost = False
        except Exception as e:                               # a dead link must end in a report, not a traceback
            status, detail, lost = "FAIL", str(e) if isinstance(e, _Broken) else "%s: %s" % (type(e).__name__, e), True
        res.append(dict(name=name, status=status, detail=detail))
        if name == "console" and status == "FAIL": break     # nothing else can work without a prompt
        if lost:
            # the monitor may still be inside a binary transfer and the buffer holds half an answer:
            # wait out its timeout and find the prompt again, or the next answers are off by one
            try:
                time.sleep(resync_wait); link.sync()
            except Exception as e:
                res.append(dict(name="resync", status="FAIL", detail="link lost, remaining checks skipped (%s: %s)" % (type(e).__name__, e)))
                break
    return res


def verdict(res):
    return max((r["status"] for r in res), key=RANK.get, default="FAIL")


def report(res):
    out = ["open705 bootloader - USB acceptance check on hardware"]
    for r in res:
        first, *rest = r["detail"].splitlines() or [""]
        out.append("%-4s %-8s %s" % (r["status"], r["name"], first))
        out += ["              " + l for l in rest]
    out.append("VERDICT: " + verdict(res))
    return "\n".join(out) + "\n"


def _read(path):
    with open(path) as f: return f.read().strip().lower()


def find_port(sysroot="/sys/class/tty"):
    """/dev path of the CDC-ACM port whose USB device is 1209:0705, or None"""
    for tty in sorted(glob.glob(os.path.join(sysroot, "ttyACM*"))):
        usb = os.path.dirname(os.path.realpath(os.path.join(tty, "device")))      # interface -> USB device
        try:
            ids = [_read(os.path.join(usb, "idVendor")), _read(os.path.join(usb, "idProduct"))]
        except OSError:
            continue
        if ids == [VID, PID]: return "/dev/" + os.path.basename(tty)
    return None


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("-p", "--port", help="serial port (default: found by USB id %s:%s)" % (VID, PID))
    ap.add_argument("--wait", type=float, default=0, help="seconds to wait for the device to appear")
    ap.add_argument("--bulk", type=int, default=100000, help="size of the large transfer, 1..%d bytes" % MAX_BULK)
    ap.add_argument("--fault-test", action="store_true", help="also read an unmapped address (see above)")
    ap.add_argument("-o", "--out", help="also write the report to this file")
    a = ap.parse_args()
    if not 1 <= a.bulk <= MAX_BULK: ap.error("--bulk must be 1..%d" % MAX_BULK)
    port, t_end = a.port, time.time() + a.wait
    while not port:
        port = find_port()
        if port or time.time() >= t_end: break
        time.sleep(0.5)
    if not port:
        print("no %s:%s device. Hub (0451:2046) visible but no monitor = controller/attach problem, see the usb: lines\n"
              "in \\OPEN705\\LOG.TXT; nothing at all = UPWS / VBUS sense (main/bootloader/core/usb/README.md)." % (VID, PID))
        return 3
    print("port %s" % port)
    tr = None
    while tr is None:                                        # the /dev node and its group can lag behind sysfs
        try:
            import svc705
            tr = svc705.SerialPort(port)
        except Exception as e:
            if time.time() >= t_end:
                print("cannot open %s: %s: %s (pyserial installed? user in group dialout? port in use?)" % (port, type(e).__name__, e))
                return 3
            time.sleep(0.5)
    try:
        res = run_checks(svc705.Link(tr), bulk=a.bulk, fault_test=a.fault_test)
    finally:
        tr.close()
    txt = report(res)
    print(txt, end="")
    if a.out:
        with open(a.out, "w") as f: f.write(time.strftime("%Y-%m-%d %H:%M:%S ") + port + "\n" + txt)
    return RANK[verdict(res)]


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        print("\ninterrupted - no verdict"); sys.exit(3)
