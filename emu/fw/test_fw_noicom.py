#!/usr/bin/env python3
"""Emulation tests of the owner's rule "no ICOM code is run" (2026-12-09) in the product firmware: group `fw`, suite `fw-noicom`
(docs/PRODUCT_FW_PLAN.md 5.1).

    scripts/dk.sh test python3 emu/fw/test_fw_noicom.py [test ...]

Cases: a whole receiver start reads nothing from IC553 (not one opcode); the firmware's allow-lists hold OUR images only and no
ICOM CRC appears anywhere in the image except the refuse list; an image that IS ICOM's (the refuse list made to match the
built-in one, in RAM) is refused before PWRS rises; a built-in image with one byte changed is refused (CRC); with the RAM
sources cleared the driver still never reads IC553 for a program (this build has no -DICOM_CODE); the built-in images are
byte-identical to main/firmware/images/MANIFEST and to what the drivers were given."""
import hashlib, json, os, struct, sys, time, zlib
HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
import rxrig, test_fw_boot as tb
import fwrig as F
from fwrig import Port

TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
ok = tb.ok
ICOM = {0x82EB6EA3: 348812, 0x28D03A6A: 144348}          # ICOM's FPGA bitstream 3.00 / IF-DSP program 3.06 (705E 1.40, IC553)
OWN = {0x9565D86D: 396896, 0x8710A103: 134992} if rxrig.TXB else {0x047E888D: 370173, 0xC56BCD3C: 104568}   # M2 TX_BUILD=1: OWN18T + 25S (20261217v09; 25Q 20261217v01..v03; 25O v05..v06; 25M v02..v04; 25K 20261216v01; 25I v06; 25G v04..v05; 25E v03; 25C v02, 25A v23; 23Y v22, 23W v21); else OWN18, 24D


def ic553_ops(s): return s.board.ic553.cmds + [("gpio", o) for o in getattr(s.board.ic553, "gpio_ops", []) if o != 0]


@test
def t_no_ic553():
    """a whole RX start and 2 s of receiving: IC553 (ICOM's images in the radio's flash) never sees a command - no READ of a
    program region, no RDID, nothing; the FPGA configured with OUR stream only (the model accepts no other)"""
    s = rxrig.session(); bad = []; b = s.board
    s.run_for(2.0)
    a = rxrig.app_state(s)
    ok(a["rx"] == F.RX_RUNNING, "receiver not running: %s" % a, bad)
    ok(not b.ic553.cmds, "IC553 commands: %s" % b.ic553.cmds[:6], bad)
    ok(not [o for o in getattr(b.ic553, "gpio_ops", []) if o != 0], "IC553 bit-banged opcodes: %s" % b.ic553.gpio_ops[:6], bad)
    ok(b.dspfpga.fpga.design == "icom" and set(b.dspfpga.fpga.streams) == {"icom"} and b.dspfpga.fpga.streams["icom"] == rxrig.OWN18.lstrip(b"\xff"),
       "FPGA model streams", bad)
    return dict(passed=not bad, bad=bad)


@test
def t_lists():
    """the allow-lists of the image (fw_allow_fpga / fw_allow_dsp) hold OWN18 and 24D only; ICOM's CRCs are nowhere in the image
    except in the refuse list fw_icom; the built-in images in the image = main/firmware/images/* = MANIFEST"""
    s = tb.session(); bad = []; res = {}
    img = bytes(s.m.mem(0x20100000, s.hdr["length"]))
    def entries(sym, n):
        a = s.syms[sym] - 0x20100000
        return [struct.unpack_from("<II", img, a + 12 * i) for i in range(n)]
    fa, da, ic = entries("fw_allow_fpga", 1), entries("fw_allow_dsp", 1), entries("fw_icom", 2)
    res["allow"] = ["%08x/%d" % e for e in fa + da]; res["refuse"] = ["%08x/%d" % e for e in ic]
    ok(dict(fa + da) == OWN, "allow-lists: %s" % res["allow"], bad)
    ok(dict(ic) == ICOM, "refuse list: %s" % res["refuse"], bad)
    lo, hi = s.syms["fw_icom"] - 0x20100000, s.syms["fw_icom"] - 0x20100000 + 24
    for crc in ICOM:
        where = [i for i in range(0, len(img) - 3) if img[i:i + 4] == struct.pack("<I", crc) and not lo <= i < hi]
        ok(not where, "ICOM CRC %08x in the image at %s" % (crc, ["%08x" % (0x20100000 + w) for w in where[:4]]), bad)
    for sym, end, f in (("img_fpga", "img_fpga_end", "OWN22AT.RBF" if rxrig.TXB else "OWN18.RBF"), ("img_dsp", "img_dsp_end", "O705RX27E.LDR" if rxrig.TXB else "O705RX24D.LDR")):
        a, e = s.syms[sym] - 0x20100000, s.syms[end] - 0x20100000
        data = open(os.path.join(ROOT, "main", "firmware", "images", f), "rb").read()
        ok(img[a:e] == data and zlib.crc32(data) in OWN and OWN[zlib.crc32(data)] == len(data), "%s in the image differs from main/firmware/images" % f, bad)
        res[f] = "%08x %s" % (zlib.crc32(data), hashlib.md5(data).hexdigest())
    for l in open(os.path.join(ROOT, "main", "firmware", "images", "MANIFEST")):
        if l.startswith("#") or not l.strip(): continue
        f, n, c, m = l.split()[:4]
        d = open(os.path.join(ROOT, "main", "firmware", "images", f), "rb").read()
        ok(len(d) == int(n) and "%08x" % zlib.crc32(d) == c and hashlib.md5(d).hexdigest() == m, "MANIFEST line of %s" % f, bad)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_icom_refused():
    """an image that is ICOM's is refused before anything is switched on: the refuse list is made (in RAM) to name the built-in
    FPGA image as ICOM's - the application's RX_START is answered EIO, EV_STATE FAILED / IMAGE, the log says "ICOM code is not
    run", PWRS never rose, the FPGA saw no clock, IC553 nothing"""
    def patch(s):
        a = s.syms["fw_icom"]
        s.m.uc.mem_write(a, (struct.pack("<II", 0x9565D86D, 396896) if rxrig.TXB else struct.pack("<II", 0x047E888D, 370173)))
    s = rxrig.session(run=False); bad = []; b = s.board
    patch(s)
    a = rxrig.wait_rx(s)
    log = s.ram_log()
    ok(a["rx_status"] == F.EIO and a["rx"] == F.RX_FAILED and a["why"] == 1, "state: %s" % a, bad)
    ok("ICOM code is not run" in log and "ICOM's FPGA bitstream 3.00" in log, "log: %s" % [l for l in log.splitlines() if "rx:" in l][-3:], bad)
    ok(b.pwrs_cycles == 0 and b.dspfpga.fpga.clocks == 0 and not b.ic553.cmds, "something started: PWRS %d clocks %d" % (b.pwrs_cycles, b.dspfpga.fpga.clocks), bad)
    return dict(passed=not bad, bad=bad)


@test
def t_crc_bad():
    """one byte of the built-in IF-DSP image changed (in RAM): RX_START refused (image CRC), nothing switched on; the FPGA
    image the same way"""
    bad = []; res = {}
    for sym, off in (("img_dsp", 5000), ("img_fpga", 100000)):
        s = rxrig.session(run=False); b = s.board
        a0 = s.syms[sym] + off
        v = s.m.mem(a0, 1)[0]
        s.m.uc.mem_write(a0, bytes([v ^ 0x5A]))
        a = rxrig.wait_rx(s)
        log = s.ram_log()
        res[sym] = [l for l in log.splitlines() if "NOT started" in l][-1:]
        ok(a["rx_status"] == F.EIO and a["rx"] == F.RX_FAILED and a["why"] == 1 and "is not this release's image" in log, "%s: %s %s" % (sym, a, res[sym]), bad)
        ok(b.pwrs_cycles == 0 and b.dspfpga.fpga.clocks == 0, "%s: something started" % sym, bad)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_no_ic553_path():
    """this build has no -DICOM_CODE: with the drivers' RAM sources cleared (mb_fpga_set / mb_dsp_set 0), a DSP session start
    (main/drivers/dspfpga.c mif_bringup) is skipped with "not run by this image" - it never turns to IC553 for an image - and IC553 sees no
    READ of a program region"""
    s = rxrig.session(run=False); bad = []; b = s.board
    s.run_for(0.3)
    c = s.m.call
    ok(c("rails_get") == 1, "rails_get", bad)
    c("mb_fpga_set", 0, 0); c("mb_dsp_set", 0, 0)
    ctx = 0x20610000; stp = 0x20610100; bb = 0x20610104
    r = c("mif_bringup", ctx, stp, bb, max_seconds=300)
    st = struct.unpack("<i", s.m.mem(stp, 4))[0]
    text = s.m.mem(ctx, 96).split(b"\0")[0].decode(errors="replace")
    c("rails_put")
    reads = [x for x in b.ic553.cmds if x[0] == 3 and x[1] in (0x040008, 0x180008, 0x000000)]
    ok(r == 0 and st == 3 and "not run by this image" in text, "mif_bringup = %s, st %d: %r" % (r, st, text), bad)
    ok(not reads, "IC553 program reads: %s" % reads[:4], bad)
    return dict(passed=not bad, bad=bad, why=text)


if __name__ == "__main__":
    names = sys.argv[1:] or list(TESTS)
    res = {}
    for n in names:
        t0 = time.time()
        try: res[n] = TESTS[n]()
        except Exception as e:
            import traceback
            res[n] = dict(passed=False, error="%s: %s" % (type(e).__name__, e), tb=traceback.format_exc().splitlines()[-6:])
        res[n]["secs"] = round(time.time() - t0, 1)
        print("%s fw-noicom/%-14s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:1500]))
        sys.stdout.flush()
    print("TOTAL fw-noicom: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
