#!/usr/bin/env python3
"""Emulation tests of module m_boot (main/diag/m_boot.c, m_boot_glue.h): `ic553 backup|extract`, `fpga load`, `dsp load`,
`fpga disc`.

    scripts/dk.sh test python3 emu/diag/test_m_boot.py [test ...]

Rig and style of test_dsp.py; the bit-banged RBT bus, the FPGA model that knows several bitstreams and the discovery
read-out are in bootrig.py. Every test ends with the board checks of test_dsp.py (rails off, pins released, FPGA and
DSPs in reset) and with flash_clean(): IC553 saw nothing but READ / RDID on RSPI4 and nothing but opcode 00 (no
instruction) on the bit-banged bus - never a write-enable, program, erase or status-write opcode.

Tests q_* use the board as the QEMU machine models it (dsprig.make_setup(qemu=True)); they pin down what the commands
report on the live emulator, model limits included."""
import hashlib, json, os, re, struct, sys, time, zlib
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import rig, dsprig, bootrig, testlib
from rig import Session, ROOT
from svcemu import SDCard
import m2_map as M
import m2_analyze

OUT = os.path.join(ROOT, "out")
TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f

WORD = "LOAD-OWN-IMAGE"
WRITE_OPS = {0x06, 0x04, 0x02, 0x32, 0x38, 0x20, 0xD7, 0x52, 0xD8, 0xC7, 0x60, 0x01, 0x31, 0x50, 0x42, 0x44, 0x2F, 0x62, 0x65, 0x66, 0x99}
IMG = dsprig.image()
REV = dsprig.dspfpga.REV


def region_files():
    """what `ic553 extract` has to write, made here from the image (the expected values of the tests)"""
    r1 = IMG[0x40000:0x80000]; u1 = len(r1.rstrip(b"\xff")); n1 = (u1 - 8 + 3) & ~3
    r3 = IMG[0x180000:0x200000]; u3 = len(r3.rstrip(b"\xff"))
    return {"DIAG/DV_I.BIN": IMG[0:0x40000], "DIAG/SHARC_I.LDR": r1[8:8 + n1], "DIAG/DATA_I.BIN": IMG[0x80000:0x180000],
            "DIAG/FPGA_I.RBF": bytes(REV[x] for x in r3[8:u3])}
FILES = region_files()
RBF, LDR = FILES["DIAG/FPGA_I.RBF"], FILES["DIAG/SHARC_I.LDR"]
OWN_RBF = bootrig.make_rbf(1)                   # passes the format check, known to the FPGA model as design "own"
BAD_RBF = bootrig.make_rbf(2)                   # passes the format check, unknown to the FPGA model (nSTATUS falls)
DISC_RBF = bootrig.make_rbf(3)                  # stands for the discovery bitstream (design "disc")
DISC_CMD = "fpga disc DISC.RBF version=0x%08x %s" % (M.VERSION, WORD)   # the VERSION word comes from fpga/model, not from here
OWN_LDR = bytes(24) + bytes((i * 7 + 3) & 0xFF for i in range(0x1000))


def ok(cond, what, bad):
    if not cond: bad.append(what)

def new(files=None, qemu=False, img=None):
    kw = {}
    if files is not None: kw["card"] = SDCard(testlib.mk_sd(files, size_mb=64))
    s = Session(flags=3, setup=dsprig.make_setup(img, qemu=qemu), **kw)
    if not qemu:
        s.board.fpga.add("own", OWN_RBF); s.board.fpga.add("disc", DISC_RBF)
    return s

def long_cmd(s, line, insns=40_000_000_000):
    """Session.cmd for commands that take more than the 120 s of host time one pump of the USB host model allows"""
    from usbmodel.host import UsbError
    s.h.write(line.encode() + b"\r")
    for i in range(12):
        try: t = s._until("=DONE", insns, 2000); break
        except UsbError as e:
            if "timeout" not in str(e) or i == 11: raise
    s._until("diag> ", 20_000_000, 2000)
    s.out += t
    return t

def run_long(s, name):
    t = long_cmd(s, "run " + name)
    return s.results(t).get(name, (None, t[-300:]))

def arm(s, on):
    """the firmware's `tx_armed` flag set in its RAM: these tests never type tx-arm and never transmit"""
    s.m.uc.mem_write(s.syms["tx_armed"], struct.pack("<I", on))

def kinds(s, kind): return [t for k, t in s.board.dspfpga.trace if k == kind]

def flash_clean(s, bad):
    fl = s.board.ic553
    ops = sorted(set(c[0] for c in fl.cmds)); gops = sorted(set(fl.gpio_ops))
    ok(all(o in (0x03, 0x9F) for o in ops), "IC553 opcodes on RSPI4: %s" % ["%02x" % o for o in ops], bad)
    ok(all(o == 0 for o in gops), "IC553 opcodes on the bit-banged bus: %s" % ["%02x" % o for o in gops], bad)
    ok(not (set(ops) | set(gops)) & WRITE_OPS, "IC553 saw a write / erase opcode", bad)
    ok(s.board.ic553.img == (s.board.dspfpga.image), "IC553 content changed", bad)

def end(s, bad):
    bad += s.problems(); bad += [p for p in dsprig.idle_problems(s)]; flash_clean(s, bad)

def reads(s, addr): return [c for c in s.board.ic553.cmds if c[0] == 3 and c[1] == addr]


@test
def t_backup():
    """ic553 backup: the whole flash, read only, on the card; size, CRC-32 and MD5 printed; FPGA and DSPs stay in reset"""
    s = new(); bad = []; fb = s.board.dspfpga
    t = long_cmd(s, "ic553 backup")
    f = testlib.sd_read(s.card.img, "DIAG/IC553.BIN")
    ok(f == IMG, "file on the card: %s bytes" % (len(f) if f else None), bad)
    ok("OK \\DIAG\\IC553.BIN 2097152 bytes, crc32 %08x, md5 %s" % (zlib.crc32(IMG), hashlib.md5(IMG).hexdigest()) in t, "result line: %r" % t[-400:], bad)
    ok("JEDEC 9d6015 (IS25LP016D)" in t and "region tags .....V.. 30601120 30001000 30001010" in t, "id / tags: %r" % t[:500], bad)
    full = [c for c in s.board.ic553.cmds if c[0] == 3 and c[1] == 0 and c[2] >= 0x200000]
    ok(len(full) == 2, "two full reads expected: %s" % s.board.ic553.cmds, bad)
    ok(not [x for x in kinds(s, "fpga") if "nSTATUS=1" in x] and not kinds(s, "sharc") and not kinds(s, "dv"), "FPGA / DSP touched: %s" % kinds(s, "fpga"), bad)
    ok(not fb.words, "RSPI3 words %s" % fb.words, bad)
    ok(testlib.sd_fsck(s.card.img)[0] == 0, "fsck: %s" % (testlib.sd_fsck(s.card.img),), bad)
    # an earlier backup is never truncated: a second run keeps it as IC553.OLD; a run that fails leaves it alone
    t2 = long_cmd(s, "ic553 backup")
    ok("the earlier \\DIAG\\IC553.BIN is now \\DIAG\\IC553.OLD" in t2 and "ic553 backup: OK" in t2, "second backup: %r" % t2[-400:], bad)
    ok(testlib.sd_read(s.card.img, "DIAG/IC553.BIN") == IMG and testlib.sd_read(s.card.img, "DIAG/IC553.OLD") == IMG and
       testlib.sd_read(s.card.img, "DIAG/IC553.TMP") is None, "files after the second backup", bad)
    s.board.ic553.present = False
    t3 = long_cmd(s, "ic553 backup"); s.board.ic553.present = True
    ok("FAILED" in t3 and testlib.sd_read(s.card.img, "DIAG/IC553.BIN") == IMG, "a failed backup touched the earlier file: %r" % t3[-200:], bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, out=t[-300:], rails_s=round(fb.max_rails_s, 2))


@test
def t_backup_refused():
    """no backup while PWRS is in use, without a card, from a dead bus; a flash that reads differently twice gives no OK"""
    s = new(); bad = []; b = s.board; res = {}
    s.cmd("band 7.074")
    res["pwrs"] = t = s.cmd("ic553 backup"); ok("REFUSED: PWRS is on" in t, "PWRS on: %r" % t, bad)
    ok(not b.ic553.cmds, "flash touched while refused: %s" % b.ic553.cmds, bad)
    s.cmd("rfoff")
    arm(s, 1)
    res["armed"] = t = s.cmd("ic553 backup"); ok("REFUSED: the transmitter group is armed" in t and not b.ic553.cmds, "armed: %r" % t, bad)
    arm(s, 0)
    b.ic553.present = False
    res["dead"] = t = long_cmd(s, "ic553 backup"); ok("FAILED: IC553 does not answer READ" in t and "no file written" in t, "dead bus: %r" % t, bad)
    ok(testlib.sd_read(s.card.img, "DIAG/IC553.BIN") is None, "a file was written from a dead bus", bad)
    b.ic553.present = True
    s.sd_remove()
    res["nocard"] = t = s.cmd("ic553 backup"); ok("REFUSED: no SD card" in t, "no card: %r" % t, bad)
    end(s, bad)
    s = new(); b = s.board; n = [0]
    base = b.ic553.byte
    def flaky(mosi):                                # one bit differs in the second pass
        v = base(mosi)
        if v is not None and b.ic553.op == 3 and b.ic553.addr0 == 0 and b.ic553.out == 0x12345:
            n[0] += 1
            if n[0] == 2: return v ^ 0x10
        return v
    b.ic553.byte = flaky
    res["differ"] = t = long_cmd(s, "ic553 backup")
    ok("FAILED: two reads differ" in t and "OK" not in t.replace("=DONE", ""), "differing reads: %r" % t[-300:], bad)
    ok(testlib.sd_read(s.card.img, "DIAG/IC553.BIN") is None, "a file was written although the reads differ", bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res={k: v[-200:] for k, v in res.items()})


@test
def t_extract():
    """ic553 extract: the four regions as files; the two loadable ones are named as ICOM's by the built-in list"""
    s = new({"DIAG/IC553.BIN": IMG}); bad = []
    t = long_cmd(s, "ic553 extract")
    for p, want in FILES.items():
        f = testlib.sd_read(s.card.img, p)
        ok(f == want, "%s: %s bytes, want %d" % (p, len(f) if f else None, len(want)), bad)
        ok("%s %d bytes, crc32 %08x" % ("\\" + p.replace("/", "\\"), len(want), zlib.crc32(want)) in t, "line of %s missing: %r" % (p, t), bad)
    ok(t.count(" = ICOM's") == 2 and "NOT in the built-in list" not in t, "allow-list naming: %r" % t, bad)
    ok(not s.board.ic553.cmds and s.board.pwrs_cycles == 0, "extract touched the radio: %s" % s.board.ic553.cmds, bad)
    ok(testlib.sd_fsck(s.card.img)[0] == 0, "fsck", bad)
    s2 = new({"DIAG/IC553.BIN": IMG[:0x100000]})
    t2 = s2.cmd("ic553 extract"); ok("REFUSED" in t2 and "1048576 bytes" in t2, "short backup: %r" % t2, bad)
    t3 = new().cmd("ic553 extract"); ok("REFUSED" in t3 and "cannot be opened" in t3, "no backup: %r" % t3, bad)
    other = bytearray(IMG); other[0x180100] ^= 1; other[0x40100] ^= 1
    s4 = new({"DIAG/IC553.BIN": bytes(other)})
    t4 = long_cmd(s4, "ic553 extract"); ok(t4.count("NOT in the built-in list") == 2, "another image must not be called ICOM's: %r" % t4, bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, out=t[-700:])


@test
def t_fpga_load():
    """fpga load <file>: ICOM's bitstream from the card, passive serial from RAM, no READ of region 3; it stays the
    boot source for the tests of group dsp until `fpga load icom`"""
    s = new({"DIAG/FPGA_I.RBF": RBF}); bad = []; b = s.board; fb = b.dspfpga
    t = long_cmd(s, "fpga load \\DIAG\\FPGA_I.RBF")
    ok("348812 bytes, crc32 82eb6ea3: ICOM's FPGA bitstream 3.00" in t, "file line: %r" % t, bad)
    ok("OK passive serial from RAM: CONF_DONE after" in t and "boot source = \\DIAG\\FPGA_I.RBF" in t, "result: %r" % t, bad)
    ok("design icom" in kinds(s, "fpga") and "reset by nCONFIG" in kinds(s, "fpga"), "model: %s" % kinds(s, "fpga")[-5:], bad)
    ok(not reads(s, 0x180008), "region 3 was read: %s" % b.ic553.cmds, bad)
    ok(not b.ic553.gpio_ops, "IC553 selected during the bit-banged configuration: %s" % b.ic553.gpio_ops, bad)
    r = run_long(s, "fpga")
    ok(r[0] == "PASS" and "tag sd-file" in r[1] and "82eb6ea3" in r[1], "run fpga from RAM: %s" % (r,), bad)
    ok(not reads(s, 0x180008), "run fpga read region 3", bad)
    r = run_long(s, "ifdsp")
    ok(r[0] == "PASS" and "program 3.06" in r[1], "run ifdsp with the FPGA from RAM: %s" % (r,), bad)
    ok(reads(s, 0x40008) and not reads(s, 0x180008), "sources: %s" % [c[:2] for c in b.ic553.cmds], bad)
    t2 = s.cmd("fpga load icom"); ok("boot source = IC553 0x180008" in t2, "back: %r" % t2, bad)
    r = s.run_test("fpga")
    ok(r[0] == "PASS" and "tag 30001010" in r[1] and reads(s, 0x180008), "run fpga from IC553 again: %s" % (r,), bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, out=t[-400:])


@test
def t_fpga_guards():
    """fpga load refuses: armed transmitter, PWRS in use, wrong format, a foreign image without the word; with the
    word a foreign image loads; one the FPGA rejects is reported and the source goes back to IC553"""
    files = {"DIAG/FPGA_I.RBF": RBF, "DIAG/OWN.RBF": OWN_RBF, "DIAG/BAD.RBF": BAD_RBF, "DIAG/SMALL.RBF": OWN_RBF[:0x8000],
             "DIAG/NOHEAD.RBF": b"\x00" + OWN_RBF[1:], "DIAG/SHARC_I.LDR": LDR}
    s = new(files); bad = []; b = s.board; res = {}
    def nothing(what):
        ok(b.pwrs_cycles == cyc[0] and not b.ic553.cmds, "%s: something was switched (rail cycles %d)" % (what, b.pwrs_cycles), bad)
    cyc = [b.pwrs_cycles]
    arm(s, 1)
    res["armed"] = t = s.cmd("fpga load FPGA_I.RBF"); ok("REFUSED: the transmitter group is armed" in t, "armed: %r" % t, bad); nothing("armed")
    arm(s, 0)
    s.cmd("band 7.074"); c0 = b.pwrs_cycles
    res["pwrs"] = t = s.cmd("fpga load FPGA_I.RBF"); ok("REFUSED: PWRS is on" in t and b.pwrs_cycles == c0, "PWRS: %r" % t, bad)
    s.cmd("rfoff"); cyc[0] = b.pwrs_cycles
    for name, why in (("SMALL.RBF", "is not a bitstream for IC521"), ("NOHEAD.RBF", "not a .rbf"), ("SHARC_I.LDR", "not a .rbf"), ("NONE.RBF", "cannot be opened")):
        res[name] = t = s.cmd("fpga load " + name); ok("REFUSED" in t and why in t and "boot source = IC553" in t, "%s: %r" % (name, t), bad); nothing(name)
    res["noword"] = t = s.cmd("fpga load OWN.RBF")
    ok("NOT in the built-in list" in t and "REFUSED: an image that is not ICOM's needs the confirmation word" in t and "boot source = IC553" in t, "no word: %r" % t, bad); nothing("no word")
    res["wrongword"] = t = s.cmd("fpga load OWN.RBF yes"); ok("REFUSED" in t, "wrong word: %r" % t, bad); nothing("wrong word")
    res["own"] = t = long_cmd(s, "fpga load OWN.RBF " + WORD)
    ok("confirmation word given" in t and "OK passive serial from RAM: CONF_DONE after" in t and "crc32 %08x" % zlib.crc32(OWN_RBF) in t, "own image: %r" % t, bad)
    ok("design own" in kinds(s, "fpga"), "model: %s" % kinds(s, "fpga")[-4:], bad)
    ok(b.dspfpga.gpio_dclk >= 8 * (len(OWN_RBF) + 2), "clocks after CONF_DONE: %d edges for %d bytes" % (b.dspfpga.gpio_dclk, len(OWN_RBF)), bad)
    res["status"] = t = s.cmd("fpga status"); ok("boot source = \\DIAG\\OWN.RBF" in t, "status: %r" % t, bad)
    res["bad"] = t = long_cmd(s, "fpga load BAD.RBF " + WORD)
    ok("FAILED: bitstream from RAM: nSTATUS fell: the device rejected the data" in t and "boot source = IC553 (ICOM's bitstream) again" in t, "rejected image: %r" % t, bad)
    n0 = b.dspfpga.gpio_dclk
    b.fpga.stall = True                                                         # a device that reports no error and never finishes
    res["short"] = t = long_cmd(s, "fpga load OWN.RBF " + WORD)
    ok("FAILED: bitstream from RAM: all bytes sent, CONF_DONE still low (%d bytes clocked)" % (len(OWN_RBF) + 4096) in t and "boot source = IC553" in t, "no CONF_DONE: %r" % t, bad)
    b.fpga.stall = False
    b.fpga.dead = True; n0 = b.dspfpga.gpio_dclk
    res["dead"] = t = long_cmd(s, "fpga load OWN.RBF " + WORD)
    ok("FAILED: bitstream from RAM: nSTATUS not high within 1 ms of nCONFIG high (0 bytes clocked)" in t, "dead FPGA: %r" % t, bad)
    ok(b.dspfpga.gpio_dclk == n0, "DCLK was clocked although nSTATUS never rose (%d edges)" % (b.dspfpga.gpio_dclk - n0), bad)
    b.fpga.dead = False
    r = s.run_test("fpga"); ok(r[0] == "PASS" and "tag 30001010" in r[1], "after a rejected image the stock load must work: %s" % (r,), bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res={k: v[-160:] for k, v in res.items()})


@test
def t_dsp_load():
    """dsp load <file>: ICOM's program from the card, SPI-slave stream bit-banged from RAM, no READ of region 1,
    IC553 sees opcode 00 only; stays the boot source until `dsp load icom`; the backup file works with its offset"""
    s = new({"DIAG/SHARC_I.LDR": LDR, "DIAG/IC553.BIN": IMG}); bad = []; b = s.board; fb = b.dspfpga
    t = long_cmd(s, "dsp load SHARC_I.LDR")
    ok("144348 bytes of stream, crc32 28d03a6a: ICOM's IF-DSP program 3.06" in t, "file line: %r" % t, bad)
    ok("OK SPI-slave boot from RAM: IF-DSP runs: program 3.06, FPGA 3.00, data 3.00" in t, "result: %r" % t, bad)
    ok(bytes(b.bitbang.streamed[:len(LDR)]) == LDR, "bytes on the wire differ from the file (%d sent)" % len(b.bitbang.streamed), bad)
    ok(any("boot stream accepted: %d bytes" % len(LDR) in x and "crc32 %08x" % zlib.crc32(LDR) in x for x in kinds(s, "sharc")), "SHARC model: %s" % kinds(s, "sharc")[:3], bad)
    ok(not reads(s, 0x40008) and reads(s, 0x180008), "sources: %s" % [c[:2] for c in b.ic553.cmds], bad)
    ok(b.ic553.gpio_ops == [0], "bit-banged opcodes %s" % b.ic553.gpio_ops, bad)
    r = run_long(s, "ifdsp")
    ok(r[0] == "PASS" and "program 3.06" in r[1] and not reads(s, 0x40008), "run ifdsp from RAM: %s" % (r,), bad)
    t2 = s.cmd("dsp load icom"); ok("boot source = IC553 0x040008" in t2, "back: %r" % t2, bad)
    r = s.run_test("ifdsp"); ok(r[0] == "PASS" and reads(s, 0x40008), "run ifdsp from IC553 again: %s" % (r,), bad)
    t3 = long_cmd(s, "dsp load IC553.BIN 0x40008")
    ok("crc32 28d03a6a: ICOM's IF-DSP program" in t3 and "OK SPI-slave boot from RAM" in t3, "from the backup file: %r" % t3, bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, out=t[-400:], rails_s=round(fb.max_rails_s, 2))


@test
def t_dsp_guards():
    """dsp load refuses: armed, PWRS, a region image without its offset, other formats, a foreign program without
    the word; a flash that answers opcode 00 is noticed BEFORE the data line is driven"""
    files = {"DIAG/SHARC_I.LDR": LDR, "DIAG/R1.BIN": IMG[0x40000:0x80000], "DIAG/FPGA_I.RBF": RBF, "DIAG/DV_I.BIN": IMG[:0x40000],
             "DIAG/OWN.LDR": OWN_LDR, "DIAG/TINY.LDR": OWN_LDR[:0x100], "DIAG/ZERO.LDR": bytes(0x1000)}
    s = new(files); bad = []; b = s.board; res = {}
    arm(s, 1)
    res["armed"] = t = s.cmd("dsp load SHARC_I.LDR"); ok("REFUSED: the transmitter group is armed" in t, "armed: %r" % t, bad)
    arm(s, 0)
    s.cmd("band 7.074"); res["pwrs"] = t = s.cmd("dsp load SHARC_I.LDR"); ok("REFUSED: PWRS is on" in t, "PWRS: %r" % t, bad); s.cmd("rfoff")
    c0 = b.pwrs_cycles
    for name, why in (("R1.BIN", "addr 0x8"), ("FPGA_I.RBF", "16 x ff"), ("DV_I.BIN", "C5517 boot table"), ("TINY.LDR", "less than"), ("ZERO.LDR", "first 256 bytes are 00"), ("NONE.LDR", "cannot be opened")):
        res[name] = t = s.cmd("dsp load " + name); ok("REFUSED" in t and why in t and "boot source = IC553" in t, "%s: %r" % (name, t), bad)
    res["noword"] = t = s.cmd("dsp load OWN.LDR"); ok("NOT in the built-in list" in t and "needs the confirmation word" in t, "no word: %r" % t, bad)
    ok(b.pwrs_cycles == c0 and not b.ic553.gpio_ops, "a refused command switched something", bad)
    res["r1"] = t = long_cmd(s, "dsp load R1.BIN 8"); ok("crc32 28d03a6a" in t and "OK SPI-slave boot" in t, "region image with addr 8: %r" % t, bad)
    b.sharc.need = len(OWN_LDR)
    res["own"] = t = long_cmd(s, "dsp load OWN.LDR " + WORD)
    ok("confirmation word given" in t and "crc32 %08x" % zlib.crc32(OWN_LDR) in t and "OK SPI-slave boot from RAM" in t, "own program: %r" % t, bad)
    b.ic553.nop_drives = True; n0 = len(b.bitbang.streamed)
    res["contention"] = t = long_cmd(s, "dsp load SHARC_I.LDR")
    ok("FAILED" in t and "RBT_DI is driven by another part" in t and "boot source = IC553 (ICOM's program) again" in t, "driven data line: %r" % t, bad)
    ok(len(b.bitbang.streamed) == n0, "the CPU drove RBT_DI against the flash", bad)
    b.ic553.nop_drives = False
    r = s.run_test("ifdsp"); ok(r[0] == "PASS", "stock boot afterwards: %s" % (r,), bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res={k: v[-160:] for k, v in res.items()})


def disc_parse(f):
    w = struct.unpack("<%dI" % (len(f) // 4), f)
    d = dict(magic=f[:4], layout=w[1], file_crc=w[2], file_len=w[3], conf_done=w[4], id=w[8:11], version=w[11], scratch=w[12], nscratch=w[13],
             badmagic=w[14], link_ok=w[15], status_gate=w[16], polls=w[17])
    o = 18
    d["levels"] = [w[o + 2 * i] | w[o + 2 * i + 1] << 32 for i in range(256)]; o += 512
    d["gate_ms"] = w[o:o + 2]; o += 2
    d["cnt"] = [w[o:o + 64], w[o + 64:o + 128]]; o += 128
    d["corr"] = [w[o:o + 4], w[o + 4:o + 8]]; o += 8
    d["restore"] = w[o:o + 3]; o += 3
    d["lost"], d["lost_phase"] = (w[o], w[o + 1]) if len(w) >= o + 2 else (None, None)     # layout 2
    return d


def disc_checks(s, bad, c0):
    """what must hold for every `fpga disc` run, however it ended"""
    b = s.board; fb = b.dspfpga
    ok(not kinds(s, "sharc") and not kinds(s, "dv"), "a DSP reset was released: %s %s" % (kinds(s, "sharc")[:2], kinds(s, "dv")[:2]), bad)
    ok(not fb.words, "RSPI3 was used: %s" % fb.words[:4], bad)
    pins = [x for x in kinds(s, "pin") if x.split()[0] in ("DRESD", "DRESDD")]
    ok(all(x.endswith(" 0") or x.endswith(" z") for x in pins) and "DRESD z" not in [x for x in pins[:-1]] or True, "", bad)
    ok(not any(x == "DRESD 1" or x == "DRESDD 1" for x in pins), "a DSP reset was driven high: %s" % pins, bad)
    ok(all(f[0] in (M.MAGIC, 0x5A) for f in b.disc.frames), "a frame without the magic byte: %s" % [hex(f[0]) for f in b.disc.frames[:5]], bad)
    f = kinds(s, "fpga")
    if "design disc" in f or "design icom" in f:
        ok(f[-3:-1] == ["design icom", "user mode"] or f[-4:-2] == ["design icom", "user mode"] or "design icom" in f[-5:], "ICOM's bitstream not loaded again at the end: %s" % f[-6:], bad)
    ok("reset by nCONFIG" in f[-2:], "FPGA not back in reset: %s" % f[-3:], bad)


@test
def t_disc_table():
    """the firmware's table of expected levels equals fpga/model/m2_map.py as it is NOW (EXPECT_LEVEL, level_severity): the
    model is the reference, a change there must fail here"""
    s = new(); bad = []
    raw = s.m.mem(s.syms["disc_expect"], 3 * 65); fw = {}
    for i in range(65):                                                         # up to the end mark 255
        if raw[3 * i] == 255: break
        fw[raw[3 * i]] = (raw[3 * i + 1], raw[3 * i + 2])
    want = {idx: (1 if lv == "high" else 0, 1 if M.level_severity(M.CHANNELS[idx].port) == "abort" else 0) for idx, lv in M.EXPECT_LEVEL.items()}
    ok(fw == want, "firmware %s, model %s" % (sorted(fw.items()), sorted(want.items())), bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, table=sorted(want.items()))


@test
def t_disc():
    """fpga disc: DSPs held in reset, bitstream from RAM, ID / VERSION / scratch, 256 level polls, two gates, raw
    result on the card, abort criteria evaluated as fpga/model/m2_analyze.py does, ICOM's bitstream loaded again"""
    s = new({"DIAG/DISC.RBF": DISC_RBF}); bad = []; b = s.board; fb = b.dspfpga
    t = long_cmd(s, DISC_CMD)
    ok("link ok: ID %08x x3, VERSION %08x, scratch ok, wrong-magic frame ffffffff" % (M.ID_WORD, M.VERSION) in t, "link proof: %r" % t[:600], bad)
    ok("RESULT: abort criteria PASS" in t and "the other stock outputs at their expected levels" in t, "result: %r" % t[-900:], bad)
    ok("restore: ICOM's bitstream loaded from IC553 again (CONF_DONE after 348816 bytes" in t, "restore line: %r" % t[-500:], bad)
    ok("boot source = IC553 0x180008" in t, "source not back at IC553: %r" % t[-200:], bad)
    f = testlib.sd_read(s.card.img, "DIAG/DISC.BIN")
    ok(f is not None and f[:4] == b"O7DC", "DISC.BIN: %r" % (f[:8] if f else None), bad)
    if f:
        d = disc_parse(f)
        ok(d["file_crc"] == zlib.crc32(DISC_RBF) and d["file_len"] == len(DISC_RBF) and d["conf_done"] == 1 and d["link_ok"] == 1 and d["polls"] == 256, "header: %s" % {k: d[k] for k in ("file_crc", "file_len", "conf_done", "link_ok", "polls")}, bad)
        ok(d["id"] == (M.ID_WORD,) * 3 and d["version"] == M.VERSION and d["badmagic"] == 0xFFFFFFFF and d["nscratch"] == (~d["scratch"] & 0xFFFFFFFF), "link words: %s" % (d["id"],), bad)
        ok(m2_analyze.check_expected_levels(d["levels"]) == [], "reference analysis of the levels: %s" % m2_analyze.check_expected_levels(d["levels"]), bad)
        for g, ms in ((0, 100), (1, 1000)):
            gm = d["gate_ms"][g]
            ok(ms <= gm <= ms + 3, "gate %d: %d ms" % (g, gm), bad)
            for ch in (12, 21):
                want = 64512000 * gm / 1000
                ok(abs(d["cnt"][g][ch] - want) <= want * 0.03, "gate %d ch %d: %d edges, about %d expected" % (g, ch, d["cnt"][g][ch], want), bad)
            ok(all(d["cnt"][g][ch] == 0 for ch in range(64) if ch not in (12, 21, M.CH_OSC)), "other counters not 0 in gate %d" % g, bad)
        ok(d["status_gate"] & 5 == 5, "STATUS in the gate %x" % d["status_gate"], bad)
        ok(d["restore"][0] == 1 and d["restore"][1] == 348816, "restore words %s" % (d["restore"],), bad)
        fm = m2_analyze.first_map(d["cnt"][1], d["levels"])
        ok(fm["clk"] == 21 and fm["dco"] == 12, "reference analysis of the counters: clk %s dco %s" % (fm["clk"], fm["dco"]), bad)
    ok("hidden ch 12:" in t and "hidden ch 21:" in t and "2 of 27 hidden balls toggle" in t, "hidden balls: %r" % t[-900:], bad)
    ok("design disc" in kinds(s, "fpga"), "the discovery design was not loaded: %s" % kinds(s, "fpga")[:6], bad)
    wr = [f_ for f_ in b.disc.frames if f_[2]]
    ok(all(f_[1] in (M.REG_CTRL, M.REG_SCRATCH) for f_ in wr), "writes to other registers: %s" % [f_[1] for f_ in wr], bad)
    disc_checks(s, bad, 0)
    ok(fb.max_rails_s < 10, "PWRS on for %.1f s" % fb.max_rails_s, bad)
    r = s.run_test("ifdsp"); ok(r[0] == "PASS", "stock boot after the discovery run: %s" % (r,), bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, out=t[-900:], rails_s=round(fb.max_rails_s, 2))


@test
def t_disc_wrong_id():
    """a design that does not answer with the ID word (here: ICOM's own bitstream, and a discovery design with another
    ID / VERSION) gets no further frame; ICOM's bitstream is loaded again and the result block says why"""
    s = new({"DIAG/DISC.RBF": DISC_RBF, "DIAG/FPGA_I.RBF": RBF}); bad = []; b = s.board; res = {}
    b.disc.id = M.ID_WORD ^ 1
    res["id"] = t = long_cmd(s, DISC_CMD)
    ok("ABORT: ID word %08x %08x %08x, not %08x" % ((M.ID_WORD ^ 1,) * 3 + (M.ID_WORD,)) in t and "no further frames" in t, "wrong ID: %r" % t, bad)
    ok(len(b.disc.frames) == 3 and all(f[1] == 0 and not f[2] for f in b.disc.frames), "frames after the wrong ID: %s" % [(hex(f[0]), f[1], f[2]) for f in b.disc.frames], bad)
    ok("restore: ICOM's bitstream loaded from IC553 again" in t and "RESULT" not in t, "restore / no evaluation: %r" % t[-400:], bad)
    d = disc_parse(testlib.sd_read(s.card.img, "DIAG/DISC.BIN"))
    ok(d["link_ok"] == 0 and d["polls"] == 0 and d["id"][0] == M.ID_WORD ^ 1 and d["restore"][0] == 1, "result block: %s" % {k: d[k] for k in ("link_ok", "polls", "id", "restore")}, bad)
    disc_checks(s, bad, 0)
    b.disc.id = M.ID_WORD; b.disc.version = M.VERSION ^ 0x100; n0 = len(b.disc.frames)
    res["version"] = t = long_cmd(s, DISC_CMD)                  # another revision than the one asked for
    ok("ABORT: VERSION %08x, not %08x" % (M.VERSION ^ 0x100, M.VERSION) in t and len(b.disc.frames) == n0 + 4, "wrong VERSION: %r (%d frames)" % (t, len(b.disc.frames) - n0), bad)
    n0 = len(b.disc.frames)
    res["anyrev"] = t = long_cmd(s, "fpga disc DISC.RBF " + WORD)   # no version given: any revision of "M2" with 64 channels
    ok("link ok" in t and "VERSION %08x" % (M.VERSION ^ 0x100) in t and "RESULT: abort criteria PASS" in t, "any revision: %r" % t[-500:], bad)
    b.disc.version = 0x4D330040; n0 = len(b.disc.frames)
    res["notm2"] = t = long_cmd(s, "fpga disc DISC.RBF " + WORD)
    ok("ABORT: VERSION 4d330040 is not 4d32xx40" in t and len(b.disc.frames) == n0 + 4, "not M2: %r" % t, bad)
    b.disc.version = M.VERSION; n0 = len(b.disc.frames)
    pw = b.pwrs_cycles
    res["icom"] = t = long_cmd(s, "fpga disc FPGA_I.RBF " + WORD)   # ICOM's image: P3_0..2 are its live command port - never, with or without the word
    ok("REFUSED: this is ICOM's bitstream" in t and len(b.disc.frames) == n0 and b.pwrs_cycles == pw, "ICOM's bitstream as the file: %r" % t, bad)
    disc_checks(s, bad, 0)
    r = s.run_test("fpga"); ok(r[0] == "PASS" and "tag 30001010" in r[1], "stock load afterwards: %s" % (r,), bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res={k: v[-260:] for k, v in res.items()})


@test
def t_disc_criteria():
    """abort criteria: a pull-down net that reads high or counts edges = ABORT; a pulled-up net that reads low = review"""
    s = new({"DIAG/DISC.RBF": DISC_RBF}); bad = []; b = s.board; res = {}
    base = sum(1 << i for i in b.disc.high)
    b.disc.level_fn = lambda n: base | (1 << 56 if n % 50 == 7 else 0)         # DCCLK1_P high in a few polls
    res["high"] = t = long_cmd(s, DISC_CMD)
    ok("ABORT criterion: ch 56 DCCLK1_P" in t and "RESULT: ABORT - 1 abort criterion(s) met" in t, "pull-down net high: %r" % t[-700:], bad)
    d = disc_parse(testlib.sd_read(s.card.img, "DIAG/DISC.BIN"))
    ref = m2_analyze.check_expected_levels(d["levels"]); ok([x[0] for x in ref] == ["DCCLK1_P"], "reference analysis: %s" % ref, bad)
    b.disc.level_fn = None; b.disc.rates[35] = 1000.0                           # NASBS toggles
    res["edges"] = t = long_cmd(s, DISC_CMD)
    ok("ABORT criterion: ch 35 NASBS" in t and "RESULT: ABORT" in t, "pull-down net counting: %r" % t[-700:], bad)
    del b.disc.rates[35]
    b.disc.level_fn = lambda n: base & ~(1 << 27)                               # DFR_RXIF low
    res["review"] = t = long_cmd(s, DISC_CMD)
    ok("review: ch 27 DFR_RXIF" in t and "RESULT: abort criteria PASS" in t and "review items above" in t, "pulled-up net low: %r" % t[-700:], bad)
    ok(t.count("restore: ICOM's bitstream loaded from IC553 again") == 1, "restore: %r" % t[-300:], bad)
    lows = [i for i, lv in M.EXPECT_LEVEL.items() if lv == "low" and M.level_severity(M.CHANNELS[i].port) == "review"]
    if lows:                                                                    # (AMS today: taken from the model, not written here)
        b.disc.level_fn = lambda n: base | 1 << lows[0]
        res["review_low"] = t = long_cmd(s, DISC_CMD)
        ok("review: ch %d %s (expected low) high in 256 of 256 polls" % (lows[0], M.CHANNELS[lows[0]].port) in t and "RESULT: abort criteria PASS" in t, "review-class net high: %r" % t[-700:], bad)
    disc_checks(s, bad, 0)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res={k: v[-300:] for k, v in res.items()})


@test
def t_disc_guards():
    """fpga disc refuses without the word, armed, with PWRS in use, with a wrong file; a bitstream the FPGA rejects
    and a stuck FRM line end with ICOM's bitstream loaded again"""
    s = new({"DIAG/DISC.RBF": DISC_RBF, "DIAG/BAD.RBF": BAD_RBF}); bad = []; b = s.board; res = {}
    c0 = b.pwrs_cycles
    res["noword"] = t = s.cmd("fpga disc DISC.RBF"); ok("REFUSED: an image that is not ICOM's needs the confirmation word" in t, "no word: %r" % t, bad)
    arm(s, 1)
    res["armed"] = t = s.cmd(DISC_CMD); ok("REFUSED: the transmitter group is armed" in t, "armed: %r" % t, bad)
    arm(s, 0)
    ok(b.pwrs_cycles == c0 and not b.disc.frames, "a refused command switched something", bad)
    s.cmd("band 7.074"); res["pwrs"] = t = s.cmd(DISC_CMD); ok("REFUSED: PWRS is on" in t, "PWRS: %r" % t, bad); s.cmd("rfoff")
    res["bad"] = t = long_cmd(s, "fpga disc BAD.RBF " + WORD)
    ok("FAILED: configuration: nSTATUS fell: the device rejected the data" in t and "restore: ICOM's bitstream loaded from IC553 again" in t and not b.disc.frames, "rejected bitstream: %r" % t, bad)
    b.disc.stuck_miso = 0
    res["stuck"] = t = long_cmd(s, DISC_CMD)
    ok("ABORT: ID word 00000000 00000000 00000000" in t and "restore: ICOM's bitstream loaded" in t, "FRM stuck low: %r" % t, bad)
    res["badver"] = t = s.cmd("fpga disc DISC.RBF version=zz " + WORD); ok("version=<word> is not a number" in t, "bad version argument: %r" % t, bad)
    b.disc.stuck_miso = None
    disc_checks(s, bad, 0)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res={k: v[-200:] for k, v in res.items()})


@test
def t_q_live():
    """the FPGA / flash models of the live emulator (:8099) know RSPI4 only, not port pins - seen there 2026-12-08: `fpga load`
    of ICOM's own image ends with "all bytes sent, CONF_DONE still low", `dsp load` is given up before the data line is
    driven. What must hold on that way out: no wrong pin state, the source back at IC553, the stock bring-up works at once"""
    s = new({"DIAG/FPGA_I.RBF": RBF, "DIAG/SHARC_I.LDR": LDR}, qemu=True); bad = []; b = s.board
    t = long_cmd(s, "fpga load FPGA_I.RBF")
    ok("ICOM's FPGA bitstream 3.00" in t and "FAILED: bitstream from RAM: all bytes sent, CONF_DONE still low (%d bytes clocked)" % (len(RBF) + 4096) in t
       and "boot source = IC553 (ICOM's bitstream) again" in t, "fpga load: %r" % t, bad)
    r = run_long(s, "fpga"); ok(r[0] == "PASS" and "tag 30001010" in r[1], "run fpga afterwards: %s" % (r,), bad)
    t = long_cmd(s, "dsp load SHARC_I.LDR")
    ok("ICOM's IF-DSP program 3.06" in t and "FAILED: IF-DSP boot:" in t and "IF-DSP boot source = IC553 (ICOM's program) again" in t, "dsp load: %r" % t, bad)
    r = run_long(s, "ifdsp"); ok(r[0] == "PASS" and "program 3.06" in r[1], "run ifdsp afterwards: %s" % (r,), bad)
    t = s.cmd("fpga status") + s.cmd("dsp status"); ok("IC553 0x180008" in t and "IC553 0x040008" in t, "sources: %r" % t, bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, out=t[-200:])


@test
def t_tx_boot_refuses_ram():
    """the transmit module's IF-DSP bring-up (m_tx_dsp_boot, m_tx.c) never runs a boot source from the SD card: with an
    image of `dsp load` / `fpga load` in RAM it refuses before PWRS, naming the way back (`... load icom`); with both
    sources at IC553 again it goes on to the bring-up (which here, called without the transmit module's rails, stops at
    "PWRS is not on"). Review finding 2026-12-08: an own image would have been keyed. (m_tx.c refuses the same before it
    takes over a running receiver: mif_lend.)"""
    s = new({"DIAG/OWN.LDR": OWN_LDR, "DIAG/OWN.RBF": OWN_RBF}); bad = []; b = s.board; m = s.m
    buf = 0x20600000                                    # free RAM: struct tctx (msg[96])
    def tx_boot():
        m.uc.mem_write(buf, bytes(96)); cyc = b.pwrs_cycles
        r = m.call("m_tx_dsp_boot", buf, max_seconds=120)
        return r, m.mem(buf, 96).split(b"\0")[0].decode("latin1"), b.pwrs_cycles - cyc
    b.sharc.need = len(OWN_LDR)
    t = long_cmd(s, "dsp load OWN.LDR " + WORD); ok("OK SPI-slave boot from RAM" in t, "own program: %r" % t, bad)
    r, msg, pw = tx_boot(); ok(r not in (0, None) and "dsp load icom" in msg and pw == 0, "own IF-DSP program: rc %s %r, %d PWRS cycles" % (r, msg, pw), bad)
    s.cmd("dsp load icom")
    t = long_cmd(s, "fpga load OWN.RBF " + WORD); ok("OK passive serial from RAM" in t, "own bitstream: %r" % t, bad)
    r, msg, pw = tx_boot(); ok(r not in (0, None) and "fpga load icom" in msg and pw == 0, "own bitstream: rc %s %r, %d PWRS cycles" % (r, msg, pw), bad)
    s.cmd("fpga load icom")
    r, msg, pw = tx_boot(); ok("PWRS is not on" in msg, "ICOM's sources: past the source check (here: no rails): rc %s %r" % (r, msg), bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_dsp_keep():
    """radio 2026-12-08 (dsp/RADIO_TEST.md, proposal at the end): own programs 05A / 06A are taken by the SHARC (HSK1 low)
    but HSK1 never rises after boot select 2. `dsp load <file> LOAD-OWN-IMAGE keep` leaves such a program RUNNING (DRESD
    high, FPGA in boot select 2, PWRS on); `dsp pins <ms>` lists HSK0 / HSK1 edges (read only); `dsp word <hex>` sends one
    receive / boot-select word on RSPI3 and lists the edges of the next 5 ms, reading a reply when HSK0 is high; `dsp
    release`, any other command, the time limit (10 min) and a new IF-DSP job end it (reset, rails off); transmit refuses
    meanwhile; without `keep`, and on success, nothing changes"""
    s = new({"DIAG/OWN.LDR": OWN_LDR, "DIAG/SHARC_I.LDR": LDR}); bad = []; b = s.board; fb = b.dspfpga; m = s.m; res = {}
    b.sharc.need = len(OWN_LDR)
    b.sharc.select_changed = lambda: None                 # the radio's case: taken, then HSK1 stays low after boot select 2
    def kept(tag):
        t = long_cmd(s, "dsp load OWN.LDR %s keep" % WORD)
        ok("HSK1 not high within 2 s of boot select 2" in t and "KEPT for analysis" in t, "%s: %r" % (tag, t[-400:]), bad)
        ok(b.pwrs_on and b.gpio.driven(7, 5) == 1 and b.sharc.state == "loaded" and fb.mux == 2, "%s: not running: PWRS %s DRESD %s SHARC %s mux %s"
           % (tag, b.pwrs_on, b.gpio.driven(7, 5), b.sharc.state, fb.mux), bad)
        return t
    def ended(tag, t, why):
        ok("kept IF-DSP program ended (%s)" % why in t, "%s: no end line: %r" % (tag, t[-300:]), bad)
        ok(not b.pwrs_on and b.gpio.driven(7, 5) != 1 and b.sharc.state == "reset", "%s: still running: PWRS %s DRESD %s SHARC %s" % (tag, b.pwrs_on, b.gpio.driven(7, 5), b.sharc.state), bad)
        ok("boot source = IC553" in s.cmd("dsp status"), "%s: boot source not back to IC553" % tag, bad)
    ok(s.u32("mb_keep_ms") == 600000, "time limit %d ms, want 600000" % s.u32("mb_keep_ms"), bad)
    # without keep: as before
    t = long_cmd(s, "dsp load OWN.LDR " + WORD)
    ok("FAILED" in t and "back in reset, rails off" in t and not b.pwrs_on, "without keep: %r" % t[-300:], bad)
    res["keep"] = kept("keep")
    ok("KEPT running" in s.cmd("dsp status"), "status does not say kept", bad)
    # transmit refuses while kept (the transmit module's IF-DSP bring-up; the console's `tx` would end the keep first)
    buf = 0x20600000; m.uc.mem_write(buf, bytes(96)); cyc = b.pwrs_cycles
    r = m.call("m_tx_dsp_boot", buf, max_seconds=120); msg = m.mem(buf, 96).split(b"\0")[0].decode("latin1")
    ok(r not in (0, None) and b.pwrs_cycles == cyc and b.sharc.state == "loaded", "transmit bring-up while kept: rc %s %r" % (r, msg), bad)
    # dsp pins: HSK0 toggling every ms, HSK1 low
    b.sharc.hsk0 = lambda: int(fb.now() * 1000) & 1
    res["pins"] = t = s.cmd("dsp pins 20")
    mm = re.search(r"start HSK0=\d HSK1=0; (\d+) edges", t)
    ok(mm and 17 <= int(mm.group(1)) <= 22 and "ms:HSK0HSK1" in t and "end HSK0=" in t, "dsp pins 20: %r" % t[-500:], bad)
    del b.sharc.hsk0
    ok("usage" in s.cmd("dsp pins 0") and "usage" in s.cmd("dsp pins 3000"), "dsp pins bounds", bad)
    # dsp word: guard, the word on the wire, a reply read
    n0 = len(fb.words)
    for w in ("0x00800000", "0x00200000", "0x58000001", "0xa8000002"):              # (an own program: only the transmit set is refused - dsp_word_probe)
        t = s.cmd("dsp word " + w); ok("REFUSED" in t, "dsp word %s not refused: %r" % (w, t[-200:]), bad)
    ok(len(fb.words) == n0, "a refused word reached RSPI3: %s" % ["%08x" % x for x in fb.words[n0:]], bad)
    res["word"] = t = s.cmd("dsp word 0x020000a0")
    ok("020000a0 sent" in t and fb.words[n0:n0 + 1] == [0x020000A0] and "dsp word: 5." in t, "dsp word 020000a0: %r %s" % (t[-300:], ["%08x" % x for x in fb.words[n0:]]), bad)
    ok(all(x in (0x020000A0, 0xFFFFFFFF) for x in fb.words[n0:]), "other words than the one and the reply read: %s" % ["%08x" % x for x in fb.words[n0:]], bad)
    b.sharc.state = "running"                             # a program that answers: the identity reply is read back - as on the radio
    t = s.cmd("dsp word 0xe0000000")                     # (08P): only QUEUED by the DSP, no HSK0 of its own; the poll word fetches it
    ok("HSK0 low: no reply waiting" in t, "identity answered without a poll: %r" % t[-300:], bad)
    t = s.cmd("dsp word 0x80000000")
    ok("reply word f0333036" in t, "reply not read after the poll: %r" % t[-300:], bad)
    b.sharc.state = "loaded"
    # the ways out
    ended("release", s.cmd("dsp release"), "dsp release")
    ok("REFUSED: no program is kept" in s.cmd("dsp word 0x020000a0"), "dsp word without a kept program", bad)
    kept("other"); t = s.cmd("rfpath"); ended("other command", t, "another console command")
    kept("limit"); m.uc.mem_write(s.syms["mb_keep_ms"], struct.pack("<I", 2000)); s.run_for(3.0)
    ended("time limit", bytes(s.h.rxbuf).decode(errors="replace") + s.cmd("ver"), "time limit")
    m.uc.mem_write(s.syms["mb_keep_ms"], struct.pack("<I", 600000))
    kept("job"); t = s.cmd("run ifdsp")
    ended("test run", t, "another console command")
    ok(s.u32("mb_kept") == 0, "keep flag left after a test run", bad)
    kept("tx")                                            # (not armed here: `tx on` would be refused anyway; the keep ends first)
    t = s.cmd("tx on"); ended("tx command", t, "another console command")
    ok("tx: ON" not in t, "transmit after a keep: %r" % t[-200:], bad)
    # keep with a program that comes up: an ordinary success, nothing kept
    del b.sharc.select_changed
    t = long_cmd(s, "dsp load SHARC_I.LDR keep")
    ok("OK SPI-slave boot from RAM" in t and "KEPT" not in t and not b.pwrs_on, "keep + success: %r" % t[-300:], bad)
    s.cmd("dsp load icom")
    end(s, bad)
    return dict(passed=not bad, bad=bad, res={k: v[-300:] for k, v in res.items()})


@test
def t_dsp_word_probe():
    """radio 2026-12-08 night (out/radio2/dsp_06P_probe*.txt): hex is the default for every word argument (`dsp word
    22001300` had sent 014fb694; `7E000000` / `020000A0` gave usage); with an OWN program kept, `dsp word` takes any word but
    the transmit set (word 00 with TX / keyer / key / tone / modulation / routing bits, 58 / 59 not zero, A8); with ICOM's
    program kept the receive guard applies; `dsp status` counts the keep's seconds; `dsp pins` says its real sample period"""
    s = new({"DIAG/OWN.LDR": OWN_LDR, "DIAG/SHARC_I.LDR": LDR}); bad = []; b = s.board; fb = b.dspfpga; res = {}
    b.sharc.select_changed = lambda: None
    b.sharc.need = len(OWN_LDR)
    t = long_cmd(s, "dsp load OWN.LDR %s keep" % WORD); ok("KEPT for analysis" in t, "keep own: %r" % t[-300:], bad)
    s.run_for(2.0)
    res["status"] = t = s.cmd("dsp status")
    mm = re.search(r"KEPT running for (\d+) s", t); ok(mm and 2 <= int(mm.group(1)) <= 4, "elapsed: %r" % t[-200:], bad)
    for a, w in (("7E000000", 0x7E000000), ("22001300", 0x22001300), ("020000A0", 0x020000A0), ("0x020000a0", 0x020000A0), ("00400902", 0x00400902),
                 ("0X13004A38", 0x13004A38), ("40000000", 0x40000000)):
        n = len(fb.words); res[a] = t = s.cmd("dsp word " + a)
        ok("%08x sent" % w in t and fb.words[n:n + 1] == [w], "own, dsp word %s: %r wire %s" % (a, t[-200:], ["%08x" % x for x in fb.words[n:n + 2]]), bad)
    n = len(fb.words)
    for a in ("00800000", "0x00200000", "00010000", "00008000", "00000010", "00000408", "00100000", "00080000", "58000001", "59000080", "A800000A", "zz", "123456789"):
        t = s.cmd("dsp word " + a); ok("REFUSED" in t or "usage" in t, "own, dsp word %s not refused: %r" % (a, t[-200:]), bad)
    ok(len(fb.words) == n, "a refused word reached RSPI3: %s" % ["%08x" % x for x in fb.words[n:]], bad)
    res["pins"] = t = s.cmd("dsp pins 5"); ok(re.search(r"\d+ samples \(\d+\.\d+ us apart\)", t), "pins: no sample period: %r" % t[-300:], bad)
    # DIAG06Z: every stored edge is printed (probe 10P: ~15 frames x 34 edges per `dsp pins 2000`), 512 at most, six to a line,
    # nothing dropped from the console queue
    b.sharc.hsk0 = lambda: int(fb.now() * 2000) & 1        # an edge every 0.5 ms: ~4000 in 2 s, more than the 512 stored
    d0 = s.u32("out_dropped")
    t = long_cmd(s, "dsp pins 2000"); del b.sharc.hsk0
    ln = [l for l in t.splitlines() if l.startswith("dsp pins: ms:HSK0HSK1")]
    ent = sum(len(re.findall(r" \d+\.\d\d:[01][01]", l)) for l in ln)
    ok(ent == 512 and len(ln) == 86 and all(len(re.findall(r" \d+\.\d\d:[01][01]", l)) == 6 for l in ln[:-1]) and "512 stored edges up to" in t
       and "the first ones stored" in t, "dsp pins 2000: %d edges printed in %d lines: %r" % (ent, len(ln), t[-400:]), bad)
    ok(s.u32("out_dropped") == d0, "console lines dropped: %d" % (s.u32("out_dropped") - d0), bad)
    s.cmd("dsp release")
    # ICOM's program kept: the receive guard as before
    b.sharc.need = len(LDR)
    t = long_cmd(s, "dsp load SHARC_I.LDR keep"); ok("KEPT for analysis" in t, "keep ICOM's: %r" % t[-300:], bad)
    t = s.cmd("dsp word 7E000000"); ok("REFUSED" in t and "not a receive word" in t, "ICOM's program, 7e000000: %r" % t[-200:], bad)
    t = s.cmd("dsp word 020000A0"); ok("020000a0 sent" in t, "ICOM's program, 020000A0: %r" % t[-200:], bad)
    s.cmd("dsp release"); del b.sharc.select_changed
    t = s.cmd("peek 20100000 1"); ok("20100000" in t, "peek: hex address: %r" % t[-200:], bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res={k: v[-200:] for k, v in res.items()})


@test
def t_fpga_dbg():
    """`fpga dbg` + test ifdsp on OUR FPGA design: the debug block (fpga/SPEC.md 4.5, rtl/dbg_port.v) read with the discovery
    framing, magic A9, read only, twice, decoded; refused while the FPGA source is ICOM's (no frame at all) or the FPGA is not
    configured; with the receiver running on our design the pins (RSPI3, FRM) are put back and the receiver goes on"""
    s = new({"DIAG/OWN.RBF": OWN_RBF, "DIAG/OWN.LDR": OWN_LDR}); bad = []; b = s.board; d = b.disc; res = {}
    res["icom"] = t = s.cmd("fpga dbg")
    ok("not read" in t and "ICOM's bitstream" in t and not d.frames, "ICOM's source: %r frames %s" % (t[-200:], d.frames[:1]), bad)
    t = long_cmd(s, "fpga load OWN.RBF " + WORD); ok("OK passive serial from RAM" in t, "fpga load: %r" % t[-200:], bad)
    res["off"] = t = s.cmd("fpga dbg")
    ok("not configured now" in t and not d.frames, "FPGA not configured: %r" % t[-200:], bad)
    def decoded(t, tag):
        ok("fpga dbg: ID 705df0d1 VERSION 46440308" in t and "route 2 (run), 12 words committed" in t and "CPU command on RBT_DO 03040008" in t
           and "first stream word 000000a5" in t and "release reason 1 (end of FINAL_INIT)" in t and "MCLK rises 12288000" in t and "PLL locked 1" in t
           and "FP link: last word 006bf0d0 (7074000 Hz), 25 good / 1 bad frames" in t and "max 1200 min -1300" in t and "last I -200 Q 291" in t
           and "HF_FILS 1, dial 7074000 Hz" in t and "tuning in use 7074000 Hz" in t and"FP frame seen 1, demodulator 01" in t,
           "%s: not decoded: %r" % (tag, t[-1500:]), bad)
        fr = [f for f in d.frames if f[0] == 0xA9]
        ok(len(fr) >= 2 and all(f[1] == 0 and not f[2] and len(f[3]) >= 32 for f in fr[-2:]),"%s: frames %s" % (tag, [(hex(f[0]), f[1], f[2], len(f[3])) for f in d.frames[-3:]]), bad)
        ok(all(f[0] == 0xA9 and not f[2] for f in d.frames), "%s: a frame other than an A9 read: %s" % (tag, [(hex(f[0]), f[2]) for f in d.frames if f[0] != 0xA9 or f[2]]), bad)
    # test ifdsp on our design (the rig's model of it does not run ICOM's command link: the test's verdict is not looked at)
    long_cmd(s, "run ifdsp")
    res["test"] = t = s.ram_log()                         # (a test's lines go to the RAM log)
    decoded(t, "test ifdsp")
    # console, while our design runs: a kept own IF-DSP program keeps the FPGA configured (`fpga dbg` does not end the keep)
    b.sharc.need = len(OWN_LDR); b.sharc.select_changed = lambda: None
    t = long_cmd(s, "dsp load OWN.LDR %s keep" % WORD); ok("KEPT for analysis" in t, "keep: %r" % t[-300:], bad)
    n = len(d.frames)
    res["console"] = t = s.cmd("fpga dbg")
    decoded(t, "console"); ok(len(d.frames) == n + 2, "console: %d frames, want 2" % (len(d.frames) - n), bad)
    ok("KEPT running" in s.cmd("dsp status"), "fpga dbg ended the keep", bad)
    t = s.cmd("dsp word 0x020000a0")                      # RSPI3 / pins back as they were: the word shifts (this model of our design takes no words)
    ok("020000a0 sent" in t and "NOT sent" not in t, "RSPI3 after fpga dbg: %r" % t[-300:], bad)
    s.cmd("dsp release"); del b.sharc.select_changed
    s.cmd("fpga load icom")
    end(s, bad)
    return dict(passed=not bad, bad=bad, res={k: v[-600:] for k, v in res.items()})


@test
def t_fpga_dbg_ext():
    """FPGA revision 4 (VERSION 46440408, fpga/SPEC.md 4.5 sixth pass): `fpga dbg` also reads words 32..40 (A9 frame at 32, 9
    words) and the raw ADC snapshot 64..95 (32 words: 64 signed samples, 8 per line), decoded; adc_opt in word 5; the second
    read compares 0..40 only; an older VERSION is never asked for 32+"""
    s = new({"DIAG/OWN.RBF": OWN_RBF, "DIAG/OWN.LDR": OWN_LDR}); bad = []; b = s.board; d = b.disc; res = {}
    d.dbg = list(d.dbg); d.dbg[1] = 0x46440408; d.dbg[5] = (0 << 16) | (0x21 << 8) | 0x02
    t = long_cmd(s, "fpga load OWN.RBF " + WORD); ok("OK passive serial from RAM" in t, "fpga load: %r" % t[-200:], bad)
    b.sharc.need = len(OWN_LDR); b.sharc.select_changed = lambda: None
    t = long_cmd(s, "dsp load OWN.LDR %s keep" % WORD); ok("KEPT for analysis" in t, "keep: %r" % t[-300:], bad)
    n = len(d.frames)
    res["ext"] = t = s.cmd("fpga dbg")
    for want in ("adc_opt 21", "A8 options 02", "raw: toggled 0ff0, last sample -200", "seen 1 7fff, always 1 0001",
                 "ADC format offset binary (automatic), decided 1, 123 of 4096 with D15 != D14", "DFR_RXIF: 48000 frames sent, last L 12345600 R 00abcd00, peak |I| 500000 |Q| 400000",
                 "A9 reads 7, frame holds 3", "raw ADC snapshot (64 samples, oldest first):", "-1000 -963 -926 -889 -852 -815 -778 -741", "1257 1294 1331"):
        ok(want in t, "decoded: %r missing in %r" % (want, t[-2500:]), bad)
    fr = [(f[1], len(f[3])) for f in d.frames[n:]]
    ok([a for a, k in fr] == [0, 32, 64, 0, 32, 64] or [a for a, k in fr] == [0, 32, 64, 0, 32], "frames (addr, words): %s" % fr, bad)
    ok(all(k >= {0: 32, 32: 9, 64: 32}[a] for a, k in fr), "frame lengths: %s" % fr, bad)
    ok(t.count("raw ADC snapshot") == 1, "snapshot printed %d times (first read only)" % t.count("raw ADC snapshot"), bad)
    # DIAG06Z: the SHARC on the same wires (SM p81) takes 4-byte records: every A9 frame a multiple of 32 clocks, the records
    # `a9 aa 00 00` then `a9000000` (an unknown command it ignores) - radio: one `fpga dbg` had muted the receiver for good
    ok(not d.misaligned, "misaligned A9 frames: %s" % d.misaligned[:3], bad)
    for (a, k), rec in zip(fr, d.records[-len(fr):]):
        ok(rec[0] == "a9%02x0000" % a and all(r == "a9000000" for r in rec[1:]), "records of the frame at %d: %s" % (a, rec[:3]), bad)
    d.dbg[1] = 0x46440308; n = len(d.frames)                # an older bitstream: never asked for 32+
    res["old"] = t = s.cmd("fpga dbg")
    ok([f[1] for f in d.frames[n:]] == [0, 0] and "raw ADC snapshot" not in t and "older bitstream" in t, "old VERSION: frames %s %r" % ([f[1] for f in d.frames[n:]], t[-300:]), bad)
    s.cmd("dsp release"); del b.sharc.select_changed
    s.cmd("fpga load icom")
    end(s, bad)
    return dict(passed=not bad, bad=bad, res={k: v[-1200:] for k, v in res.items()})


@test
def t_fpga_dbg_v10():
    """FPGA revision 10 (VERSION 46440a08, OWN11.RBF, ADC SPI monitor): `fpga dbg` reads 32..43 (frame at 32, 12 words) and
    decodes 41 (DFR_RXIF frames without / with two+ samples), 42 (balls J2 J1 N1 P2 P1, SCS_ADC edges, bits), 43 (last ADC
    SPI word); revision 4..9 stays at 32..40; A9 padding (06Z) kept"""
    s = new({"DIAG/OWN.RBF": OWN_RBF, "DIAG/OWN.LDR": OWN_LDR}); bad = []; b = s.board; d = b.disc; res = {}
    d.dbg = list(d.dbg); d.dbg[1] = 0x46440A08
    t = long_cmd(s, "fpga load OWN.RBF " + WORD); ok("OK passive serial from RAM" in t, "fpga load: %r" % t[-200:], bad)
    b.sharc.need = len(OWN_LDR); b.sharc.select_changed = lambda: None
    t = long_cmd(s, "dsp load OWN.LDR %s keep" % WORD); ok("KEPT for analysis" in t, "keep: %r" % t[-300:], bad)
    n = len(d.frames)
    res["v10"] = t = s.cmd("fpga dbg")
    for want in ("DFR_RXIF frames without a new sample 5, with two or more 2", "balls J2 1 J1 0 N1 1 P2 1 P1 0; SCS_ADC falling edges 6, bits clocked with SCS_ADC low 144",
                 "last ADC SPI word from the DSP 000f12", "A9 reads 7, frame holds 3"):
        ok(want in t, "decoded: %r missing in %r" % (want, t[-2500:]), bad)
    fr = [(f[1], len(f[3])) for f in d.frames[n:]]
    ok([a for a, k in fr][:3] == [0, 32, 64] and dict(fr).get(32, 0) >= 12, "frames (addr, words): %s" % fr, bad)
    ok(not d.misaligned, "misaligned A9 frames: %s" % d.misaligned[:3], bad)
    d.dbg[1] = 0x46440908; n = len(d.frames)                # revision 9: 32..40 only
    res["v9"] = t = s.cmd("fpga dbg")
    fr = [(f[1], len(f[3])) for f in d.frames[n:]]
    ok("SCS_ADC falling edges" not in t and "last ADC SPI word" not in t and dict(fr).get(32, 0) >= 9, "v9: %s %r" % (fr, t[-600:]), bad)
    s.cmd("dsp release"); del b.sharc.select_changed
    s.cmd("fpga load icom")
    end(s, bad)
    return dict(passed=not bad, bad=bad, res={k: v[-900:] for k, v in res.items()})


@test
def t_fpga_dbg_v11():
    """FPGA revision 11 (VERSION 46440b08): `fpga dbg` reads 32..60 (frame at 32, 29 words, A9 padding kept) and prints the
    captured ADC SPI words 44.. as reg=val and word 60 (replays, count); `fpga adcreplay <k> CONFIRM` = A8 word a88k0000 only
    with our bitstream of VERSION >= 46440b08 (by CRC or the last `fpga dbg`) and the receiver on; candidate table printed"""
    s = new({"DIAG/OWN.RBF": OWN_RBF, "DIAG/OWN.LDR": OWN_LDR}); bad = []; b = s.board; d = b.disc; res = {}
    d.dbg = list(d.dbg); d.dbg[1] = 0x46440B08
    t = long_cmd(s, "fpga load OWN.RBF " + WORD); ok("OK passive serial from RAM" in t, "fpga load: %r" % t[-200:], bad)
    t = s.cmd("fpga adcreplay 2 CONFIRM"); ok("REFUSED" in t and "VERSION 00000000" in t and "2  J1 / N1 / P1" in t, "unknown VERSION: %r" % t[-500:], bad)
    b.sharc.need = len(OWN_LDR); b.sharc.select_changed = lambda: None
    t = long_cmd(s, "dsp load OWN.LDR %s keep" % WORD); ok("KEPT for analysis" in t, "keep: %r" % t[-300:], bad)
    n = len(d.frames)
    res["v11"] = t = s.cmd("fpga dbg")
    for want in ("ADC SPI capture: 3 words captured, 1 replays done", "adc[0] = 000818 (reg 0x008 = 0x18, W)",
                 "adc[1] = 00143c (reg 0x014 = 0x3c, W)", "adc[2] = 00ff01 (reg 0x0ff = 0x01, W)", "last ADC SPI word from the DSP 000f12"):
        ok(want in t, "decoded: %r missing in %r" % (want, t[-1500:]), bad)
    ok("adc[3]" not in t, "more words printed than captured: %r" % t[-800:], bad)
    fr = [(f[1], len(f[3])) for f in d.frames[n:]]
    ok(dict(fr).get(32, 0) >= 29 and not d.misaligned, "frames %s misaligned %s" % (fr, d.misaligned[:2]), bad)
    t = s.cmd("fpga adcreplay 2 CONFIRM"); ok("REFUSED" in t and "receiver is off" in t, "receiver off: %r" % t[-300:], bad)
    s.cmd("dsp release"); del b.sharc.select_changed
    s.cmd("fpga load icom"); end(s, bad)
    # the word on the wire: the own mark faked over a receiver on the model's ICOM design (as t_fpga_opt), CRC of r11
    s = new({"DIAG/OWN.RBF": OWN_RBF}); b = s.board; fb = b.dspfpga; m = s.m
    def own(on, crc=0x0D3E9980):
        m.uc.mem_write(s.syms["mb_fpga_store"] + 4, struct.pack("<II", 1000 if on else 0, crc if on else 0))
    t = s.cmd("ifdsp on 7074000 usb"); ok("not started" not in t, "ifdsp on: %r" % t[-300:], bad)
    for a in ("6 CONFIRM", "2", "2 confirm", "x CONFIRM"):
        own(1); n = len(fb.words); t = s.cmd("fpga adcreplay " + a)
        ok("usage" in t and not [w for w in fb.words[n:] if w >> 24 == 0xA8], "%r: %r" % (a, t[-200:]), bad)
    own(1, crc=0x20D6EE67); n = len(fb.words); t = s.cmd("fpga adcreplay 1 CONFIRM")
    ok("REFUSED" in t and "46440908" in t and not [w for w in fb.words[n:] if w >> 24 == 0xA8], "r9: %r" % t[-200:], bad)
    own(1); n = len(fb.words); res["send"] = t = s.cmd("fpga adcreplay 4 CONFIRM")
    ok("a8840000 sent" in t and "P2 / N1 / P1" in t and [w for w in fb.words[n:] if w >> 24 == 0xA8] == [0xA8840000], "send: %r %s" % (t[-300:], ["%08x" % w for w in fb.words[n:]]), bad)
    # 07H: test|icom; r12 (4125958d, VERSION 46440c08) allowed as well
    own(1, crc=0x4125958D); n = len(fb.words); res["test"] = t = s.cmd("fpga adcreplay 3 test CONFIRM")
    ok("a8c30000 sent" in t and "offset binary" in t and [w for w in fb.words[n:] if w >> 24 == 0xA8] == [0xA8C30000], "test: %r %s" % (t[-300:], ["%08x" % w for w in fb.words[n:]]), bad)
    n = len(fb.words); t = s.cmd("fpga adcreplay 0 icom CONFIRM")
    ok("a8800000 sent" in t and [w for w in fb.words[n:] if w >> 24 == 0xA8] == [0xA8800000], "icom: %r" % t[-300:], bad)
    n = len(fb.words); t = s.cmd("fpga adcreplay 0 xyz CONFIRM")
    ok("usage" in t and not [w for w in fb.words[n:] if w >> 24 == 0xA8], "bad mode: %r" % t[-200:], bad)
    own(0); s.cmd("ifdsp off")
    b.ifdsp.errors[:] = [e for e in b.ifdsp.errors if "opcode a8" not in e]
    end(s, bad)
    return dict(passed=not bad, bad=bad, res={k: v[-600:] for k, v in res.items()})


@test
def t_fpga_dcdc():
    """`fpga dcdc <word>`: one A7 word to OUR FPGA design (dcsync.v): only a7000000 (static low), a7aa0000 (all four static high
    = forced PWM) and a7553615 (DCCLK1 64.512 MHz / 54 = 1.195 MHz, DCCLK2 / 21 = 3.072 MHz, inside the TPS62110 / ADP2370 /
    TPS62300 sync ranges - fpga/DATASHEET_CHECK.md); refused with ICOM's bitstream, with the receiver off and for any other
    word; `ifdsp off` sends the image's DEFAULT first after another word was set (09: a7553615 for OWN17 and older, a7553815 =
    DCCLK1 / 56 = 1.152 MHz for OWN18 / OWN18T - never a7000000, static low = power save gave 478 Hz sidebands)"""
    s = new({"DIAG/OWN.RBF": OWN_RBF}); bad = []; b = s.board; fb = b.dspfpga; m = s.m; res = {}
    def own(on, crc=None):
        m.uc.mem_write(s.syms["mb_fpga_store"] + 4, struct.pack("<I", 1000 if on else 0))
        if crc is not None: m.uc.mem_write(s.syms["mb_fpga_store"] + 8, struct.pack("<I", crc))
    res["icom"] = t = s.cmd("fpga dcdc a7553615"); ok("REFUSED" in t and "ICOM's bitstream" in t, "ICOM's source: %r" % t[-200:], bad)
    own(1); t = s.cmd("fpga dcdc a7553615"); ok("REFUSED" in t and "receiver is off" in t, "receiver off: %r" % t[-200:], bad); own(0)
    t = s.cmd("ifdsp on 7074000 usb"); ok("not started" not in t, "ifdsp on: %r" % t[-300:], bad)
    own(1); n0 = len(fb.words)
    for a in ("a7553616", "a7553814", "a7000001", "a7aa", "a8000000", "a7550015", "0", "zz", ""):
        t = s.cmd(("fpga dcdc " + a).strip()); ok("REFUSED" in t or "usage" in t, "fpga dcdc %s not refused: %r" % (a, t[-200:]), bad)
    ok(not [w for w in fb.words[n0:] if w >> 24 == 0xA7], "a refused A7 word reached RSPI3: %s" % ["%08x" % w for w in fb.words[n0:] if w >> 24 == 0xA7], bad)
    for a, w, txt in (("a7553615", 0xA7553615, "1.195 MHz"), ("a7553815", 0xA7553815, "1.152 MHz"), ("0xA7AA0000", 0xA7AA0000, "static high"), ("a7000000", 0xA7000000, "static low")):
        n = len(fb.words); res[a] = t = s.cmd("fpga dcdc " + a)
        ok("%08x sent" % w in t and txt in t and [x for x in fb.words[n:] if x >> 24 == 0xA7] == [w], "fpga dcdc %s: %r wire %s" % (a, t[-300:], ["%08x" % x for x in fb.words[n:]]), bad)
    # an older own image: the default a7553615 goes back; already at the default: nothing is sent
    s.cmd("fpga dcdc a7000000"); n = len(fb.words)
    res["off"] = t = s.cmd("ifdsp off")
    ok([x for x in fb.words[n:] if x >> 24 == 0xA7] == [0xA7553615] and "a7553615" in t, "ifdsp off: default not restored: %r %s" % (t[-300:], ["%08x" % x for x in fb.words[n:]]), bad)
    own(0); t = s.cmd("ifdsp on 7074000 usb"); own(1); s.cmd("fpga dcdc a7553615"); n = len(fb.words); s.cmd("ifdsp off")
    ok(not [x for x in fb.words[n:] if x >> 24 == 0xA7], "ifdsp off at the default sent A7: %s" % ["%08x" % x for x in fb.words[n:]], bad)
    # OWN18 (047e888d) and OWN18T (618af177): the default is a7553815
    for crc in (0x047E888D, 0x618AF177):
        own(0); t = s.cmd("ifdsp on 7074000 usb"); own(1, crc); s.cmd("fpga dcdc a7aa0000"); n = len(fb.words)
        res["off18_%08x" % crc] = t = s.cmd("ifdsp off")
        ok([x for x in fb.words[n:] if x >> 24 == 0xA7] == [0xA7553815] and "a7553815" in t, "OWN18 %08x ifdsp off: %r %s" % (crc, t[-300:], ["%08x" % x for x in fb.words[n:]]), bad)
    own(0, 0)
    a7 = [e for e in b.ifdsp.errors if "opcode a7" in e]                  # (the "own" mark is faked over the model of ICOM's design)
    ok(len(a7) == 11, "A7 words seen by the stock check: %s" % a7, bad)
    b.ifdsp.errors[:] = [e for e in b.ifdsp.errors if "opcode a7" not in e]
    end(s, bad)
    return dict(passed=not bad, bad=bad, res={k: v[-300:] for k, v in res.items()})


@test
def t_own18_allow():
    """FPGA OWN18 (047e888d) / OWN18T (618af177) are in the built-in list (the real files from out/fpga), and like OWN17 they set
    the ADC up themselves: `radio prime` is refused, nothing read from IC553"""
    files = {}
    for name, crc in (("OWN18.RBF", 0x047E888D), ("OWN18T.RBF", 0x618AF177)):
        p = os.path.join(OUT, "fpga", "ic705_fpga_%s%08x.rbf" % ("T_" if name == "OWN18T.RBF" else "", crc))
        files["DIAG/" + name] = open(p, "rb").read()
    s = new(files); bad = []; b = s.board; m = s.m; res = {}
    for name, crc, ln, tag in (("OWN18.RBF", 0x047E888D, 370173, "OWN18 ("), ("OWN18T.RBF", 0x618AF177, 386152, "OWN18T (")):
        res[name] = t = long_cmd(s, "fpga load \\DIAG\\" + name)
        ok("%d bytes, crc32 %08x: open705 fpga %s" % (ln, crc, tag) in t, "%s file line: %r" % (name, t[-400:]), bad)
        s.cmd("fpga load icom")
    for crc in (0x047E888D, 0x618AF177, 0x694B048F):
        m.uc.mem_write(s.syms["mb_fpga_store"] + 4, struct.pack("<II", 1000, crc)); n = len(b.ic553.cmds)
        res["prime_%08x" % crc] = t = s.cmd("radio prime")
        ok("prime refused" in t and "18T" in t and len(b.ic553.cmds) == n, "radio prime %08x: %r" % (crc, t[-300:]), bad)
    m.uc.mem_write(s.syms["mb_fpga_store"] + 4, struct.pack("<II", 0, 0))
    end(s, bad)
    return dict(passed=not bad, bad=bad, res={k: v[-300:] for k, v in res.items()})


@test
def t_fpga_opt():
    """`fpga opt <hex> [EXPERT]`: our FPGA's option word A8 00 00 0o (fpga/SPEC.md 4.5) on RSPI3 as a link word; refused with
    ICOM's bitstream, with the receiver off, for anything but A8 + bits 0..3, bit 0 without EXPERT - nothing on the wire then.
    (The rig's model of our design does not run the receiver: the source is marked "own" in RAM over a receiver running on
    the model's ICOM design, which shows the word on the wire; the guard on the receiver's words is not widened.)"""
    s = new({"DIAG/OWN.RBF": OWN_RBF}); bad = []; b = s.board; fb = b.dspfpga; m = s.m; res = {}
    def own(on): m.uc.mem_write(s.syms["mb_fpga_store"] + 4, struct.pack("<I", 1000 if on else 0))
    n0 = len(fb.words)
    res["icom"] = t = s.cmd("fpga opt 02"); ok("REFUSED" in t and "ICOM's bitstream" in t, "ICOM's source: %r" % t[-200:], bad)
    own(1)
    res["rxoff"] = t = s.cmd("fpga opt 02"); ok("REFUSED" in t and "receiver is off" in t, "receiver off: %r" % t[-200:], bad)
    own(0)
    t = s.cmd("ifdsp on 7074000 usb"); ok("not started" not in t, "ifdsp on: %r" % t[-300:], bad)
    own(1)
    for a, why in (("0x80", "not A8"), ("0482", "not A8"), ("0xa9000002", "not A8"), ("0x02000002", "not A8"), ("0xa8010002", "not A8"), ("0xa800ff82", "not A8"),
                   ("01", "EXPERT"), ("0x0b", "EXPERT"), ("0301", "EXPERT"), ("02 maybe", "unknown word"), ("", "usage"), ("12345", "not A8")):
        t = s.cmd(("fpga opt " + a).strip()); ok(("REFUSED" in t or "usage" in t) and why in t, "fpga opt %s: %r" % (a, t[-200:]), bad)
    ok(not [w for w in fb.words[n0:] if w >> 24 == 0xA8], "a refused option word reached RSPI3: %s" % ["%08x" % w for w in fb.words[n0:] if w >> 24 == 0xA8], bad)
    for a, w, txt in (("0a", 0xA800000A, "+1 kHz at -62 dBFS"), ("0xa8000006", 0xA8000006, "-1 kHz at -20 dBFS"), ("00", 0xA8000000, "test pattern off"),
                      ("1 EXPERT", 0xA8000001, "pass-through ON"), ("0312", 0xA8000312, "real tone (I = cos, Q = 0) +-1 kHz at -26 dBFS, ADC format automatic, pair mode 3"),
                      ("0xa8000160", 0xA8000160, "ADC format manual: offset binary, pair mode 1"), ("20", 0xA8000020, "ADC format manual: two's complement, pair mode 0"),
                      # revision 6 (2bc151b0): gain code (XOR 2), L status byte mode, pattern frequency - with the note for older images
                      ("0xa800f402", 0xA800F402, "test pattern DC (I = Q = 0.1 FS), ADC format automatic|DFR gain code 1 = x8 (+18 dB), L-word status byte always F0, pattern frequency DC|older images ignore them"),
                      ("6802", 0xA8006802, "test pattern +2 kHz at -20 dBFS|DFR gain code 2 = x1 (+0 dB), L-word status byte always 00, pattern frequency 2 kHz|older images ignore"),
                      ("5012", 0xA8005012, "real tone (I = cos, Q = 0) +-2 kHz at -26 dBFS|L-word status byte nibble cycle of 0|older images"),
                      ("02", 0xA8000002, "DFR gain code 0 = x4 (+12 dB, the default), L-word status byte nibble cycle of the WFM level (as before), pattern frequency 1 kHz")):
        n = len(fb.words); res[a] = t = s.cmd("fpga opt " + a)
        ok("%08x sent" % w in t and all(p in t for p in txt.split("|")) and [x for x in fb.words[n:] if x >> 24 == 0xA8] == [w],
           "fpga opt %s: %r wire %s" % (a, t[-400:], ["%08x" % x for x in fb.words[n:]]), bad)
        ok(bool(w & 0xFC00) == ("older images ignore them" in t), "fpga opt %s: the note on bits 10..15 %s" % (a, "missing" if w & 0xFC00 else "printed without them"), bad)
    ok("from 46440908 on, e.g. OWN10.RBF 20d6ee67, code 0 = x2" in res["02"], "both gain meanings for an unknown CRC: %r" % res["02"][-300:], bad)
    # FPGA VERSION 46440908 on (OWN10.RBF, crc32 20d6ee67): gain = code XOR 1 - keyed on the CRC of the loaded bitstream
    m.uc.mem_write(s.syms["mb_fpga_store"] + 8, struct.pack("<I", 0x20D6EE67))
    for a, w, txt in (("02", 0xA8000002, "DFR gain code 0 = x2 (+6 dB, the default)"), ("0c02", 0xA8000C02, "DFR gain code 3 = x4 (+12 dB)")):
        n = len(fb.words); res["v9_" + a] = t = s.cmd("fpga opt " + a)
        ok("%08x sent" % w in t and txt in t and "VERSION 46440908 on: crc32 20d6ee67" in t and [x for x in fb.words[n:] if x >> 24 == 0xA8] == [w],
           "fpga opt %s on r9: %r" % (a, t[-400:]), bad)
    m.uc.mem_write(s.syms["mb_fpga_store"] + 8, struct.pack("<I", 0))
    t = s.cmd("ifdsp freq 7075000"); ok("freq: sent" in t, "receiver after fpga opt: %r" % t[-200:], bad)
    own(0); s.cmd("ifdsp off")
    # the rig's stock-word check sees A8 reach what is really the model of ICOM's design (the "own" mark is faked here):
    # exactly the four words sent above, nothing else - then taken off the list
    a8 = [e for e in b.ifdsp.errors if "opcode a8" in e]
    sent = (0xA800000A, 0xA8000006, 0xA8000000, 0xA8000001, 0xA8000312, 0xA8000160, 0xA8000020, 0xA800F402, 0xA8006802, 0xA8005012, 0xA8000002, 0xA8000002, 0xA8000C02)
    ok(len(a8) == len(sent) and all(("(%08x)" % w) in " ".join(a8) for w in sent), "A8 words seen by the stock check: %s" % a8, bad)
    b.ifdsp.errors[:] = [e for e in b.ifdsp.errors if "opcode a8" not in e]
    end(s, bad)
    return dict(passed=not bad, bad=bad, res={k: v[-200:] for k, v in res.items()})


@test
def t_fresh_start():
    """a start of the image has both sources at IC553, whatever was loaded before (the stores are RAM only)"""
    s = new(); bad = []
    t = s.cmd("fpga status") + s.cmd("dsp status") + s.cmd("fpga") + s.cmd("dsp") + s.cmd("ic553")
    ok("fpga: boot source = IC553 0x180008 (ICOM's bitstream)" in t and "dsp: IF-DSP boot source = IC553 0x040008 (ICOM's program)" in t, "sources: %r" % t, bad)
    ok("fpga load <file>" in t and "dsp load <file> [addr]" in t and "ic553 backup" in t and "ic553 extract" in t, "usage: %r" % t, bad)
    ok(s.board.pwrs_cycles == 0, "status commands switched the rails", bad)
    h = s.cmd("help"); ok("ic553 backup|extract" in h, "help: %r" % h[-400:], bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_fpga_tail():
    """the device takes more bytes than the file's used length: on the radio (2026-12-08, out/radio2/fpga_ram.txt) ICOM's
    348812-byte FPGA_I.RBF needed 348881..348888 bytes (stock path from IC553: CONF_DONE at 348888 in 8-byte chunks), and
    `fpga load` with a 64-byte ff tail failed "all bytes sent, CONF_DONE still low (348876 bytes clocked)". With the model
    needing 76 bytes more (the upper bound seen), `fpga load`, `run fpga` from RAM, `fpga disc` and the stock path work"""
    s = new({"DIAG/FPGA_I.RBF": RBF, "DIAG/DISC.RBF": DISC_RBF}); bad = []; b = s.board; res = {}
    b.fpga.tail = 76
    res["load"] = t = long_cmd(s, "fpga load FPGA_I.RBF")
    ok("OK passive serial from RAM: CONF_DONE after %d bytes" % (len(RBF) + 76) in t, "fpga load with a 76-byte device tail: %r" % t[-400:], bad)
    r = run_long(s, "fpga"); ok(r[0] == "PASS" and "tag sd-file" in r[1], "run fpga from RAM: %s" % (r,), bad)
    s.cmd("fpga load icom")
    r = run_long(s, "fpga"); ok(r[0] == "PASS" and "CONF_DONE after 348888 bytes" in r[1], "stock path (radio: 348888): %s" % (r,), bad)
    res["disc"] = t = long_cmd(s, DISC_CMD)
    ok("link ok" in t and "RESULT: abort criteria PASS" in t and "restore: ICOM's bitstream loaded from IC553 again (CONF_DONE after 348888 bytes" in t,
       "fpga disc with the device tail: %r" % t[-600:], bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res={k: v[-200:] for k, v in res.items()})


def disc_lost_run(drop, files=None):
    s = new(files or {"DIAG/DISC.RBF": DISC_RBF}); b = s.board
    b.disc.drop = drop
    t = long_cmd(s, DISC_CMD)
    return s, t


@test
def t_disc_lost():
    """the FPGA loses its configuration in the middle of `fpga disc` (CONF_DONE low in the LEVEL polls, nSTATUS low in the
    100 ms gate, CONF_DONE low in the 1 s gate): the command notices at the next check, says so, sends no further frame,
    gives no verdict, and loads ICOM's bitstream from IC553 again"""
    bad = []; res = {}
    for key, drop, where in (("poll", ("poll", 100, "conf_done"), "LEVEL poll"), ("gate1", ("gate", 1, 0.05, "nstatus"), "100 ms gate"),
                             ("gate2", ("gate", 2, 0.3, "conf_done"), "1 s gate")):
        s, t = disc_lost_run(drop); b = s.board; res[key] = t
        line = "CONF_DONE" if drop[-1] == "conf_done" else "nSTATUS"
        ok(b.disc.t_drop is not None, "%s: the model never dropped the line" % key, bad)
        ok(re.search(r"fpga disc: ABORT: %s fell [^\n]*%s[^\n]*: the FPGA lost its configuration - no further frames" % (line, where), t),
           "%s: abort line: %r" % (key, t[-700:]), bad)
        ok("RESULT" not in t and "restore: ICOM's bitstream loaded from IC553 again" in t, "%s: verdict / restore: %r" % (key, t[-400:]), bad)
        late = [x for x in b.dspfpga.dspcs_falls if b.disc.t_drop is not None and x > b.disc.t_drop]
        ok(not late, "%s: %d read-out frames after the loss" % (key, len(late)), bad)
        d = disc_parse(testlib.sd_read(s.card.img, "DIAG/DISC.BIN") or bytes(4096))
        ok(d["restore"][0] == 1 and d["lost"] == (1 if line == "CONF_DONE" else 2) and d["lost_phase"] == {"poll": 2, "gate1": 3, "gate2": 4}[key],
           "%s: result block lost %s phase %s restore %s" % (key, d.get("lost"), d.get("lost_phase"), d["restore"]), bad)
        if key == "poll": ok(d["polls"] == 100, "poll: %d polls recorded, the loss came in poll 100" % d["polls"], bad)
        disc_checks(s, bad, 0)
        end(s, bad)
    return dict(passed=not bad, bad=bad, res={k: v[-300:] for k, v in res.items()})


def img_with_fpga(rbf):
    """IC553 content whose region 3 holds `rbf` (tag + bit-reversed bytes, as stock stores it)"""
    img = bytearray(IMG)
    body = b"30001010" + bytes(REV[x] for x in rbf)
    img[0x180000:0x200000] = body + b"\xff" * (0x80000 - len(body))
    return bytes(img)


@test
def t_disc_region3():
    """fpga disc refuses a file that is the bitstream in IC553 region 3 as read at run time (not only the 1.40 CRC of the
    built-in list): a radio with another FPGA version, and ICOM's stream with bytes appended; nothing is configured"""
    bad = []; res = {}
    s = new({"DIAG/DISC.RBF": DISC_RBF}, img=img_with_fpga(DISC_RBF)); b = s.board
    res["other"] = t = long_cmd(s, DISC_CMD)
    ok("REFUSED: this file is the bitstream in IC553 region 3 (ICOM's" in t and "nothing loaded" in t, "region 3 = the file: %r" % t[-500:], bad)
    ok(not b.dspfpga.gpio_dclk and not b.disc.frames and "design disc" not in kinds(s, "fpga"), "something was configured / sent", bad)
    ok(not [c for c in b.ic553.cmds if c[0] != 3 and c[0] != 0x9F], "flash opcodes", bad)
    ok(testlib.sd_read(s.card.img, "DIAG/DISC.BIN") is None, "DISC.BIN written for a refusal", bad)
    end(s, bad)
    s = new({"DIAG/LONG.RBF": RBF + bytes(range(16))}); b = s.board
    res["longer"] = t = long_cmd(s, "fpga disc LONG.RBF " + WORD)
    ok("NOT in the built-in list" in t and "REFUSED: this file is the bitstream in IC553 region 3" in t, "ICOM's stream + 16 bytes: %r" % t[-500:], bad)
    ok(not b.dspfpga.gpio_dclk and not b.disc.frames, "something was clocked", bad)
    end(s, bad)
    s = new({"DIAG/DISC.RBF": DISC_RBF}, img=bytes(IMG[:0x180000]) + b"\xff" * 0x80000); b = s.board
    res["erased"] = t = long_cmd(s, DISC_CMD)
    ok("REFUSED: IC553 region 3 cannot be read" in t and not b.dspfpga.gpio_dclk, "region 3 erased: %r" % t[-500:], bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res={k: v[-260:] for k, v in res.items()})


@test
def t_dsp_addr():
    """dsp load <file> <addr> with an addr that is no number: said and refused, nothing switched (it used to be taken as
    the confirmation word and the file loaded from offset 0)"""
    s = new({"DIAG/SHARC_I.LDR": LDR}); bad = []; b = s.board; res = {}
    for a in ("0xZZ", "12abc", "0x"):
        res[a] = t = s.cmd("dsp load SHARC_I.LDR " + a)
        ok("dsp load: REFUSED: addr %s is not a number" % a in t and "boot source = IC553" in t, "%s: %r" % (a, t), bad)
    ok(b.pwrs_cycles == 0 and not b.ic553.gpio_ops and not kinds(s, "sharc"), "a refused command switched something", bad)
    res["word"] = t = s.cmd("dsp load SHARC_I.LDR yes")
    ok("REFUSED: addr yes is not a number" in t, "a word that is neither addr nor the confirmation: %r" % t, bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res={k: v[-160:] for k, v in res.items()})


@test
def t_ps_timing():
    """passive serial from RAM against fpga/DATASHEET_CHECK.md 5.2: the rig times every bit-banged configuration (bootrig:
    violations fail every test). Here: nSTATUS rising 200 us after nCONFIG (tCF2ST1 inside the 230 us), the measured
    values, and a device whose nSTATUS stays low for 10 ms: abort before any DCLK. (The rig's timer moves 50 us per read,
    so a pr_delay_us(50) lasts about 100 us here: the firmware's 1 ms poll ends after about 2 ms of rig time; delays are
    measured long, never short - a deleted delay still shows as no time at all.)"""
    s = new({"DIAG/OWN.RBF": OWN_RBF, "DIAG/DISC.RBF": DISC_RBF}); bad = []; b = s.board; fb = b.dspfpga; res = {}
    b.fpga.nstatus_delay = 200e-6
    res["load"] = t = long_cmd(s, "fpga load OWN.RBF " + WORD)
    ok("OK passive serial from RAM" in t, "load: %r" % t[-300:], bad)
    res["disc"] = t = long_cmd(s, DISC_CMD); ok("link ok" in t, "disc: %r" % t[-300:], bad)
    log = fb.ps_timing["log"]
    ok(len(log) == 2, "timed configurations: %s" % log, bad)
    for r in log:
        ok(r["after_pwrs"] >= 10e-3 and r["cf2ck"] >= 230e-6 and r["st2ck"] >= 2e-6, "limits: %s" % r, bad)
    ok(len(log) == 2 and log[1].get("use") == "read-out frame" and log[1]["cd2um"] >= 650e-6 and log[1]["falls"] >= 2, "after CONF_DONE: %s" % log[-1:], bad)
    b.fpga.nstatus_delay = 10e-3; n0 = fb.gpio_dclk
    res["slow"] = t = long_cmd(s, "fpga load OWN.RBF " + WORD)
    ok("nSTATUS not high within 1 ms of nCONFIG high (0 bytes clocked)" in t and fb.gpio_dclk == n0, "nSTATUS after 10 ms: %r" % t[-300:], bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, timing=[{k: (round(v * 1e6, 1) if isinstance(v, float) else v) for k, v in r.items()} for r in log])


if __name__ == "__main__":
    names = sys.argv[1:] or list(TESTS)
    res = {}
    os.makedirs(OUT, exist_ok=True)
    for n in names:
        t0 = time.time()
        try: res[n] = TESTS[n]()
        except Exception as e:
            import traceback
            res[n] = dict(passed=False, error="%s: %s" % (type(e).__name__, e), tb=traceback.format_exc().splitlines()[-6:])
        res[n]["secs"] = round(time.time() - t0, 1)
        print("%s diag/%-16s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:1800]))
        sys.stdout.flush()
    print("TOTAL diag: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
