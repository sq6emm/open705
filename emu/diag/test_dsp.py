#!/usr/bin/env python3
"""Emulation tests of the diagnostic firmware's group `dsp` (main/diag/t_dsp.c): IC553 id, FPGA configuration,
IF-DSP boot + identity, DV-DSP version, beep.

    scripts/dk.sh test python3 emu/diag/test_dsp.py [test ...]

Same rig and style as test_diag.py, with the DSP / FPGA / audio models of dsprig.py attached. Every test
checks the firmware's result line with the device present, absent or faulty, that nothing hangs, the
board's "never in a diagnostic" policy (Session.problems()) and that the DSP side is left unpowered
with every pin released (dsprig.idle_problems()).

Two board configurations (dsprig.py): the project's own models (tests without prefix) and the parts as the QEMU
machine models them (tests q_*: IC553 without RDID, counting FPGA, the real DSP programs' handshakes, FRM at
96 kHz). The q_ tests pin down what the firmware reports on that machine, model gaps included."""
import json, os, re, sys, time, zlib
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import rig, dsprig
from rig import Session, ROOT

OUT = os.path.join(ROOT, "out")
TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f

BS_ADDR, BS_CLOCKED = 0x180008, 348816          # docs/DSP_FPGA_BOOT.md section 7
BOOT_WORDS = (0x02, 0x80, 0xE0, 0xFF)           # top bytes of the words the boot / identity may put on RSPI3


def ok(cond, what, bad):
    if not cond: bad.append(what)

def end(s, bad):
    bad += s.problems(); bad += dsprig.idle_problems(s)

def kinds(s, kind): return [t for k, t in s.board.dspfpga.trace if k == kind]

def new(img=None): return Session(flags=3, setup=dsprig.make_setup(img) if img is not None else dsprig.setup)

def newq(img=None): return Session(flags=3, setup=dsprig.make_setup(img, qemu=True))

def patched(edit):
    img = bytearray(dsprig.image()); edit(img); return bytes(img)


@test
def t_fpgaid():
    """IC553 answers its JEDEC id with only PWRS on and the FPGA in reset; nothing but RDID on the bus"""
    s = new(); bad = []; fb = s.board.dspfpga
    r = s.run_test("fpgaid")
    ok(r[0] == "PASS" and "9d6015" in r[1] and "IS25LP016D" in r[1], "fpgaid: %s" % (r,), bad)
    ok([c[0] for c in fb.flash.cmds] == [0x9F], "IC553 commands %s" % fb.flash.cmds, bad)
    ok(not kinds(s, "fpga") or all("nSTATUS=0" in t for t in kinds(s, "fpga")), "FPGA touched: %s" % kinds(s, "fpga"), bad)
    ok(not fb.words, "RSPI3 words %s" % fb.words, bad)
    ok(s.board.pwrs_cycles == 1 and len(fb.rails_log) == 1, "rail cycles %d" % s.board.pwrs_cycles, bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res=r, rails_s=round(fb.max_rails_s, 3))


@test
def t_fpgaid_absent():
    """no answer -> FAIL with the value read; another part -> FAIL with its id; no hang, rails off"""
    s = new(); bad = []; b = s.board; res = {}
    b.ic553.present = False
    res["absent"] = s.run_test("fpgaid"); ok(res["absent"][0] == "FAIL" and "ffffff" in res["absent"][1], "absent: %s" % (res["absent"],), bad)
    b.ic553.present = True; b.ic553.ID = (0xEF, 0x40, 0x15)
    res["other"] = s.run_test("fpgaid"); ok(res["other"][0] == "FAIL" and "ef4015" in res["other"][1], "other part: %s" % (res["other"],), bad)
    b.ic553.ID = (0xFF, 0xFF, 0xFF)                                         # READ works, RDID does not: named as such
    res["noid"] = r = s.run_test("fpgaid"); ok(r[0] == "WARN" and "READ ok (4/4" in r[1] and "RDID" in r[1], "no RDID: %s" % (r,), bad)
    b.ic553.ID = (0x9D, 0x60, 0x15)
    res["back"] = s.run_test("fpgaid"); ok(res["back"][0] == "PASS", "back: %s" % (res["back"],), bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_fpga():
    """nCONFIG pulse, stock Passive Serial load from IC553, CONF_DONE, reset again"""
    s = new(); bad = []; fb = s.board.dspfpga; img = dsprig.image()
    r = s.run_test("fpga")
    crc = zlib.crc32(img[BS_ADDR:BS_ADDR + BS_CLOCKED])
    ok(r[0] == "PASS" and "CONF_DONE after %d bytes" % BS_CLOCKED in r[1], "fpga: %s" % (r,), bad)
    ok("%08x" % crc in r[1], "crc %08x not in %r" % (crc, r[1]), bad)
    ok("30001010" in r[1], "bitstream tag not reported: %r" % r[1], bad)
    ok(any(t.startswith("CONF_DONE after") for t in kinds(s, "fpga")) and "user mode" in kinds(s, "fpga"), "model: %s" % kinds(s, "fpga")[-4:], bad)
    ok("reset by nCONFIG" in kinds(s, "fpga"), "FPGA not put back into reset by nCONFIG before the rails went off", bad)
    reads = [c for c in fb.flash.cmds if c[0] == 3]
    ok(any(c[1] == BS_ADDR and c[2] >= BS_CLOCKED for c in reads), "bitstream READ: %s" % reads, bad)
    ok(any("03180008 in 8-bit frames, SPBR=0" in t and "nCONFIG=0" in t for t in kinds(s, "rbtcmd")), "READ not sent the stock way: %s" % kinds(s, "rbtcmd"), bad)
    ok(not fb.words, "RSPI3 words %s" % fb.words, bad)
    ok(not kinds(s, "sharc") and not kinds(s, "dv"), "DSP resets touched", bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res=r, rails_s=round(fb.max_rails_s, 3))


@test
def t_fpga_faulty():
    """no flash / erased region -> SKIP with the reason; damaged bitstream, dead FPGA -> FAIL; no hang"""
    bad = []; res = {}
    s = new(); b = s.board
    b.ic553.present = False
    res["noflash"] = r = s.run_test("fpga"); ok(r[0] == "SKIP" and "does not answer READ" in r[1], "no flash: %s" % (r,), bad)
    b.ic553.present = True; b.ic553.ID = (0xFF, 0xFF, 0xFF)                 # a source is judged by its content, not by the id
    res["noid"] = r = s.run_test("fpga"); ok(r[0] == "PASS", "flash without RDID: %s" % (r,), bad)
    b.ic553.ID = (0x9D, 0x60, 0x15)
    b.ic553.present = True; b.fpga.dead = True
    res["dead"] = r = s.run_test("fpga"); ok(r[0] == "FAIL" and "nSTATUS" in r[1], "dead FPGA: %s" % (r,), bad)
    b.fpga.dead = False
    def erase(img): img[0x180000:0x200000] = b"\xff" * 0x80000
    b.ic553.img = patched(erase)
    res["erased"] = r = s.run_test("fpga"); ok(r[0] == "SKIP" and "erased" in r[1], "erased: %s" % (r,), bad)
    def damage(img): img[BS_ADDR + 20000] ^= 0x10
    b.ic553.img = patched(damage)
    res["damaged"] = r = s.run_test("fpga"); ok(r[0] == "FAIL" and "nSTATUS fell" in r[1], "damaged: %s" % (r,), bad)
    def cut(img): img[BS_ADDR + 300000:0x200000] = b"\xff" * (0x200000 - BS_ADDR - 300000)
    b.ic553.img = patched(cut)
    res["cut"] = r = s.run_test("fpga"); ok(r[0] == "FAIL", "cut: %s" % (r,), bad)
    b.ic553.img = dsprig.image()
    res["good"] = r = s.run_test("fpga"); ok(r[0] == "PASS", "good again: %s" % (r,), bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_ifdsp():
    """FPGA, SHARC boot from IC553 with the HSK0 flow control, identity words; the C5517 stays in reset"""
    s = new(); bad = []; fb = s.board.dspfpga
    r = s.run_test("ifdsp")
    ok(r[0] == "PASS" and "program 3.06" in r[1] and "FPGA 3.00" in r[1] and "data 3.00" in r[1], "ifdsp: %s" % (r,), bad)
    sh = kinds(s, "sharc")
    ok(any(t.startswith("boot stream accepted") and "from 040008" in t for t in sh) and "running (HSK1 high)" in sh, "model: %s" % sh, bad)
    ok(not kinds(s, "dv"), "C5517 touched: %s" % kinds(s, "dv"), bad)
    ok(all(w >> 24 in BOOT_WORDS for w in fb.words) and not fb.other_words, "RSPI3 words %s" % ["%08x" % w for w in fb.other_words], bad)
    ok([w for w in fb.words if w >> 24 == 0x02] == [0x02000090, 0x020000A0], "boot select words %s" % ["%08x" % w for w in fb.words if w >> 24 == 2], bad)
    ok(sorted(w for w in fb.words if w >> 24 == 0xE0) == [0xE0000000 + i for i in range(6)], "identity requests", bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res=r, rails_s=round(fb.max_rails_s, 3))


@test
def t_ifdsp_faulty():
    """SHARC that never takes the stream / stalls it / runs but is silent; erased program; no flash"""
    bad = []; res = {}
    s = new(); b = s.board
    b.sharc.need = 1 << 30
    res["nostream"] = r = s.run_test("ifdsp"); ok(r[0] == "FAIL", "never accepts: %s" % (r,), bad)
    b.sharc.need = dsprig.dspfpga.Sharc(b.dspfpga, dsprig.image()).need
    b.sharc.mute = True
    res["mute"] = r = s.run_test("ifdsp"); ok(r[0] == "FAIL" and "identity" in r[1], "mute: %s" % (r,), bad)
    b.sharc.mute = False
    b.sharc.scenario = "slow"; b.sharc.pause_s = 2.5
    res["stall"] = r = s.run_test("ifdsp"); ok(r[0] == "FAIL" and "HSK0" in r[1], "stalled: %s" % (r,), bad)
    b.sharc.scenario = None
    def erase(img): img[0x40000:0x80000] = b"\xff" * 0x40000
    b.ic553.img = patched(erase)
    res["erased"] = r = s.run_test("ifdsp"); ok(r[0] == "SKIP" and "erased" in r[1], "erased: %s" % (r,), bad)
    b.ic553.img = dsprig.image(); b.ic553.present = False
    res["noflash"] = r = s.run_test("ifdsp"); ok(r[0] == "SKIP", "no flash: %s" % (r,), bad)
    b.ic553.present = True; b.fpga.dead = True
    res["nofpga"] = r = s.run_test("ifdsp"); ok(r[0] == "FAIL" and "FPGA" in r[1], "no FPGA: %s" % (r,), bad)
    b.fpga.dead = False
    res["good"] = r = s.run_test("ifdsp"); ok(r[0] == "PASS", "good again: %s" % (r,), bad)
    ok(not b.dspfpga.other_words, "words %s" % b.dspfpga.other_words, bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_dvdsp():
    """FPGA, boot select 3, DRESDD released as an input, version frame on RSPI0; the SHARC stays in reset"""
    s = new(); bad = []; fb = s.board.dspfpga
    r = s.run_test("dvdsp")
    ok(r[0] == "PASS" and '"1.41"' in r[1], "dvdsp: %s" % (r,), bad)
    dv = kinds(s, "dv")
    ok(any("boots from IC553" in t for t in dv) and "version request" in dv, "model: %s" % dv, bad)
    ok(not kinds(s, "sharc"), "SHARC touched: %s" % kinds(s, "sharc"), bad)
    ok(fb.words == [0x02000030], "RSPI3 words %s" % ["%08x" % w for w in fb.words], bad)
    ok("DRESDD z" in kinds(s, "pin") and "DRESDD 1" not in kinds(s, "pin"), "DRESDD must be released as an input, never driven high", bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res=r, rails_s=round(fb.max_rails_s, 3))


@test
def t_dvdsp_absent():
    """C5517 that does not boot -> FAIL after the bounded wait; erased boot table -> SKIP"""
    bad = []; res = {}
    s = new(); b = s.board
    b.dvdsp.dead = True
    t0 = s.m.t()
    res["dead"] = r = s.run_test("dvdsp"); ok(r[0] == "FAIL" and "no version frame" in r[1], "dead: %s" % (r,), bad)
    ok(s.m.t() - t0 < 8, "took %.1f s" % (s.m.t() - t0), bad)
    b.dvdsp.dead = False
    def erase(img): img[0:0x40000] = b"\xff" * 0x40000
    b.ic553.img = patched(erase)
    res["erased"] = r = s.run_test("dvdsp"); ok(r[0] == "SKIP" and "erased" in r[1], "erased: %s" % (r,), bad)
    def notable(img): img[0:2] = b"\x12\x34"
    b.ic553.img = patched(notable)
    res["notable"] = r = s.run_test("dvdsp"); ok(r[0] == "SKIP" and "09aa" in r[1], "no 09AA boot table: %s" % (r,), bad)
    b.ic553.img = dsprig.image()
    res["good"] = r = s.run_test("dvdsp"); ok(r[0] == "PASS", "good again: %s" % (r,), bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res=res)


def beep_checks(s, bad, want=1):
    b = s.board; d = b.ifdsp; fb = b.dspfpga
    ok(len(b.beeps) == want, "beeps %s" % b.beeps, bad)
    for x in b.beeps:
        ok(x["tone"] == 0x32 and 0 < x["level"] <= 0x20, "beep tone / level %s" % x, bad)
        ok(x["gate"] and x["route"] == 1, "beep with the AF gate closed or not on the internal speaker route: %s" % x, bad)
        ok(x["t_off"] is not None and 0.02 <= x["t_off"] - x["t_on"] <= 0.5, "beep length %s" % x, bad)
    if d.words:
        ok(d.p.get(0x44) == 0x44000000, "beep generator left on: %08x" % d.p.get(0x44, 0), bad)
        ok(d.p.get(0x50) == 0x50000000 and d.p.get(0x52) == 0x52000000, "levels left: %08x %08x" % (d.p.get(0x50, 0), d.p.get(0x52, 0)), bad)
        ok(not d.p.get(0x01, 0) & 0x800, "AF gate left open: %08x" % d.p.get(0x01, 0), bad)
    ok(not d.tx_seen and not d.errors, "IF-DSP word errors %s" % d.errors[:4], bad)
    ok(all(not (w >> 24 == 0x00 and w & 0x00800000) for t, w in d.words), "transmit bit sent", bad)
    ok(all((w & 0xFF) == 0 for t, w in d.words if w >> 24 in (0x50, 0x52)), "AF volume not zero", bad)
    ok(set(w for w in fb.words if w >> 24 == 0x02 and w & 0xB0 != 0xA0) <= {0x02000090, 0x02000030}, "boot select words", bad)


@test
def t_beep():
    """FPGA + SHARC boot, receive word set with volume 0, short low-level beep, beep off, mute, identity"""
    s = new(); bad = []; b = s.board; fb = b.dspfpga
    dsprig.fine_time(s)                             # the firmware counts FRM edges
    r = s.run_test("beep")
    frm = re.search(r"FRM (\d+) Hz", r[1])
    ok(r[0] == "PASS" and frm and 47040 <= int(frm.group(1)) <= 48960 and "f0333036" in r[1], "beep: %s" % (r,), bad)
    beep_checks(s, bad)
    ok(not kinds(s, "dv"), "C5517 touched", bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res=r, beeps=b.beeps, words=["%08x" % w for t, w in b.ifdsp.words][-12:], rails_s=round(fb.max_rails_s, 3))


@test
def t_beep_faulty():
    """silent IF-DSP -> FAIL and no command word at all; no word clock -> FAIL, beep off and muted anyway"""
    bad = []; res = {}
    s = new(); b = s.board
    dsprig.fine_time(s)
    b.sharc.mute = True
    res["mute"] = r = s.run_test("beep"); ok(r[0] == "FAIL" and "identity" in r[1], "mute: %s" % (r,), bad)
    ok(not b.dspfpga.other_words and not b.beeps, "words sent to a DSP that does not answer: %s" % b.dspfpga.other_words, bad)
    b.sharc.mute = False; b.audio_clocks = False
    res["noclock"] = r = s.run_test("beep"); ok(r[0] == "FAIL" and "FRM 0 Hz" in r[1], "no clock: %s" % (r,), bad)
    beep_checks(s, bad)
    b.audio_clocks = True; b.ic553.present = False
    res["noflash"] = r = s.run_test("beep"); ok(r[0] == "SKIP", "no flash: %s" % (r,), bad)
    b.ic553.present = True
    res["good"] = r = s.run_test("beep"); ok(r[0] == "PASS", "good again: %s" % (r,), bad)
    beep_checks(s, bad, want=2)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res=res)


# ---------------------------------------------------------------- the QEMU machine's models (dsprig.py, qemu=True)
def reads_only(s, bad, rdid=False):
    ops = [c[0] for c in s.board.dspfpga.flash.cmds]
    ok(set(ops) <= ({0x03, 0x9F} if rdid else {0x03}), "IC553 opcodes %s" % sorted(set(ops)), bad)


@test
def t_q_fpgaid():
    """a flash that serves READ but has no RDID: FAIL that says so (READ answers, tags), not 'does not answer'"""
    s = newq(); bad = []; fb = s.board.dspfpga
    r = s.run_test("fpgaid")
    ok(r[0] == "WARN" and "READ ok (4/4" in r[1] and "RDID" in r[1] and "ffffff" in r[1] and "30001010" in r[1] and "emulator model limit" in r[1], "fpgaid: %s" % (r,), bad)
    ok(fb.flash.cmds[0][0] == 0x9F and len(fb.flash.cmds) > 1, "IC553 commands %s" % fb.flash.cmds, bad)
    reads_only(s, bad, rdid=True)
    ok(not kinds(s, "fpga") or all("nSTATUS=0" in t for t in kinds(s, "fpga")), "FPGA touched: %s" % kinds(s, "fpga"), bad)
    ok(not fb.words, "RSPI3 words %s" % fb.words, bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res=r, rails_s=round(fb.max_rails_s, 3))


@test
def t_q_fpgaid_absent():
    """no IC553 image in the machine (RSPI4 reads 00): FAIL 'does not answer'"""
    s = newq(); bad = []; b = s.board
    b.ic553.present = False
    r = s.run_test("fpgaid"); ok(r[0] == "FAIL" and "does not answer" in r[1] and "000000" in r[1], "absent: %s" % (r,), bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res=r)


@test
def t_q_fpga():
    """the bitstream source is found by its content (no RDID on the bus at all); CONF_DONE after the counted bytes"""
    s = newq(); bad = []; fb = s.board.dspfpga; img = dsprig.image()
    r = s.run_test("fpga")
    crc = zlib.crc32(img[BS_ADDR:BS_ADDR + BS_CLOCKED])
    ok(r[0] == "PASS" and "CONF_DONE after %d bytes" % BS_CLOCKED in r[1] and "%08x" % crc in r[1] and "30001010" in r[1], "fpga: %s" % (r,), bad)
    reads_only(s, bad)
    ok(any("03180008 in 8-bit frames, SPBR=0" in t and "nCONFIG=0" in t for t in kinds(s, "rbtcmd")), "READ not sent the stock way: %s" % kinds(s, "rbtcmd"), bad)
    ok(not fb.words and not kinds(s, "sharc") and not kinds(s, "dv"), "DSP side touched", bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res=r, rails_s=round(fb.max_rails_s, 3))


@test
def t_q_fpga_absent():
    """no image (reads 00) -> SKIP; erased region -> SKIP 'erased'; FPGA that never releases nSTATUS -> FAIL"""
    bad = []; res = {}
    s = newq(); b = s.board
    b.ic553.present = False
    res["noflash"] = r = s.run_test("fpga"); ok(r[0] == "SKIP" and "does not answer READ" in r[1], "no flash: %s" % (r,), bad)
    b.ic553.present = True
    def erase(img): img[0x180000:0x200000] = b"\xff" * 0x80000
    b.ic553.img = patched(erase)
    res["erased"] = r = s.run_test("fpga"); ok(r[0] == "SKIP" and "erased" in r[1], "erased: %s" % (r,), bad)
    b.ic553.img = dsprig.image(); b.fpga.dead = True
    res["dead"] = r = s.run_test("fpga"); ok(r[0] == "FAIL" and "nSTATUS" in r[1], "dead FPGA: %s" % (r,), bad)
    b.fpga.dead = False
    res["good"] = r = s.run_test("fpga"); ok(r[0] == "PASS", "good again: %s" % (r,), bad)
    reads_only(s, bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res=res)


def q_ifdsp_checks(s, r, bad):
    fb = s.board.dspfpga; sh = kinds(s, "sharc")
    ok(r[0] == "PASS" and "program 3.06" in r[1] and "FPGA 3.00" in r[1] and "data 3.00" in r[1], "ifdsp: %s" % (r,), bad)
    ok(any(t.startswith("boot stream accepted") and "from 040008" in t for t in sh) and "program started (HSK1 low)" in sh and "running (HSK1 high)" in sh, "model: %s" % sh, bad)
    ok([w for w in fb.words if w >> 24 == 0x02][-2:] == [0x02000090, 0x020000A0], "boot select words %s" % ["%08x" % w for w in fb.words if w >> 24 == 2], bad)
    ok(all(w >> 24 in BOOT_WORDS for w in fb.words) and not fb.other_words, "RSPI3 words %s" % ["%08x" % w for w in fb.other_words], bad)
    reads_only(s, bad)


@test
def t_q_ifdsp():
    """kernel pacing with HSK0, HSK1 low ends the stream, replies 50 us late, a status word per poll: 6/6 identity"""
    s = newq(); bad = []; fb = s.board.dspfpga
    dsprig.fine_time(s)                             # the 50 us reply latency needs time steps below it
    r = s.run_test("ifdsp")
    q_ifdsp_checks(s, r, bad)
    ok(sorted(set(w for w in fb.words if w >> 24 == 0xE0)) == [0xE0000000 + i for i in range(6)], "identity requests", bad)
    ok(fb.sharc.polls > 0, "the model's poll answers were not exercised", bad)
    ok(not kinds(s, "dv"), "C5517 touched: %s" % kinds(s, "dv"), bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res=r, polls=fb.sharc.polls, rails_s=round(fb.max_rails_s, 3))


@test
def t_q_ifdsp_variants():
    """HSK0 low before HSK1 low at the program start (stock's main loop still sees HSK1); words waiting at the start;
    a DSP that answers no poll"""
    bad = []; res = {}
    s = newq(); b = s.board
    dsprig.fine_time(s)
    b.sharc.hsk0_early = True
    res["hsk0_early"] = r = s.run_test("ifdsp"); q_ifdsp_checks(s, r, bad)
    b.sharc.hsk0_early = False; b.sharc.unsolicited = (0x10000000, 0x10290000)
    res["unsolicited"] = r = s.run_test("ifdsp"); q_ifdsp_checks(s, r, bad)
    b.sharc.unsolicited = (); b.sharc.poll_word = None
    res["nopoll"] = r = s.run_test("ifdsp"); q_ifdsp_checks(s, r, bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_q_ifdsp_absent():
    """silent program -> FAIL; kernel that stalls -> FAIL after the bounded wait; erased program -> SKIP; no image -> SKIP"""
    bad = []; res = {}
    s = newq(); b = s.board
    b.sharc.mute = True
    res["mute"] = r = s.run_test("ifdsp"); ok(r[0] == "FAIL" and "identity" in r[1], "mute: %s" % (r,), bad)
    b.sharc.mute = False; b.sharc.scenario = "slow"; b.sharc.pause_s = 2.5
    res["stall"] = r = s.run_test("ifdsp"); ok(r[0] == "FAIL" and "HSK0" in r[1], "stalled: %s" % (r,), bad)
    b.sharc.scenario = None
    def erase(img): img[0x40000:0x80000] = b"\xff" * 0x40000
    b.ic553.img = patched(erase)
    res["erased"] = r = s.run_test("ifdsp"); ok(r[0] == "SKIP" and "erased" in r[1], "erased: %s" % (r,), bad)
    b.ic553.img = dsprig.image(); b.ic553.present = False
    res["noflash"] = r = s.run_test("ifdsp"); ok(r[0] == "SKIP" and "does not answer READ" in r[1], "no flash: %s" % (r,), bad)
    b.ic553.present = True
    res["good"] = r = s.run_test("ifdsp"); ok(r[0] == "PASS", "good again: %s" % (r,), bad)
    ok(not b.dspfpga.other_words, "words %s" % b.dspfpga.other_words, bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_q_dvdsp():
    """the DV program announces itself ~0.35 s after the release and answers the identify request: "1.41" """
    s = newq(); bad = []; fb = s.board.dspfpga
    r = s.run_test("dvdsp")
    ok(r[0] == "PASS" and '"1.41"' in r[1], "dvdsp: %s" % (r,), bad)
    dv = kinds(s, "dv")
    ok(any("boots from IC553" in t for t in dv) and "version frame announced" in dv, "model: %s" % dv, bad)
    ok(not kinds(s, "sharc"), "SHARC touched: %s" % kinds(s, "sharc"), bad)
    ok(fb.words == [0x02000030], "RSPI3 words %s" % ["%08x" % w for w in fb.words], bad)
    ok("DRESDD z" in kinds(s, "pin") and "DRESDD 1" not in kinds(s, "pin"), "DRESDD must be released as an input, never driven high", bad)
    reads_only(s, bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res=r, rails_s=round(fb.max_rails_s, 3))


@test
def t_q_dvdsp_absent():
    """C5517 that never leaves its boot ROM -> FAIL after the bounded wait; no boot table -> SKIP"""
    bad = []; res = {}
    s = newq(); b = s.board
    b.dvdsp.dead = True
    t0 = s.m.t()
    res["dead"] = r = s.run_test("dvdsp"); ok(r[0] == "FAIL" and "no version frame" in r[1], "dead: %s" % (r,), bad)
    ok(s.m.t() - t0 < 8, "took %.1f s" % (s.m.t() - t0), bad)
    b.dvdsp.dead = False
    def erase(img): img[0:0x40000] = b"\xff" * 0x40000
    b.ic553.img = patched(erase)
    res["erased"] = r = s.run_test("dvdsp"); ok(r[0] == "SKIP" and "erased" in r[1], "erased: %s" % (r,), bad)
    b.ic553.img = dsprig.image()
    res["good"] = r = s.run_test("dvdsp"); ok(r[0] == "PASS", "good again: %s" % (r,), bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_q_beep():
    """the whole beep sequence against the program's handshakes. FRM: the QEMU machine clocks P2_9 at 96 kHz (its
    model gap, gpio.c SSIF_FRAME_HZ) -> FAIL that names the rate, beep off + mute sent; at 48 kHz -> PASS"""
    bad = []; res = {}
    s = newq(); b = s.board
    dsprig.fine_time(s, chunk=100)
    res["96k"] = r = s.run_test("beep")
    frm = re.search(r"FRM (\d+) Hz", r[1])
    ok(r[0] == "WARN" and frm and 94080 <= int(frm.group(1)) <= 97920 and "2 x 48 kHz" in r[1], "beep at 96 kHz: %s" % (r,), bad)
    beep_checks(s, bad)
    b.frm_hz = 48000
    res["48k"] = r = s.run_test("beep")
    frm = re.search(r"FRM (\d+) Hz", r[1])
    ok(r[0] == "PASS" and frm and 47040 <= int(frm.group(1)) <= 48960 and "f0333036" in r[1], "beep at 48 kHz: %s" % (r,), bad)
    beep_checks(s, bad, want=2)
    ok(not kinds(s, "dv"), "C5517 touched", bad)
    reads_only(s, bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res=res, beeps=b.beeps, polls=b.sharc.polls)


@test
def t_q_beep_absent():
    """silent program -> FAIL and no command word; FRM not clocked -> FAIL 'no word clock', beep off + mute sent"""
    bad = []; res = {}
    s = newq(); b = s.board
    dsprig.fine_time(s, chunk=100)
    b.sharc.mute = True
    res["mute"] = r = s.run_test("beep"); ok(r[0] == "FAIL" and "identity" in r[1], "mute: %s" % (r,), bad)
    ok(not b.dspfpga.other_words and not b.beeps, "words sent to a DSP that does not answer: %s" % b.dspfpga.other_words, bad)
    b.sharc.mute = False; b.audio_clocks = False
    res["noclock"] = r = s.run_test("beep"); ok(r[0] == "FAIL" and "FRM 0 Hz" in r[1], "no clock: %s" % (r,), bad)
    beep_checks(s, bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_q_group():
    """`run dsp` on the QEMU-like board: what the shared machine is expected to print (two model gaps = two WARNs)"""
    s = newq(); bad = []; b = s.board; fb = b.dspfpga
    dsprig.fine_time(s, chunk=100)
    t = s.cmd("run dsp", insns=40_000_000_000)
    res = Session.results(t)
    for n, want in (("fpgaid", "WARN"), ("fpga", "PASS"), ("ifdsp", "PASS"), ("dvdsp", "PASS"), ("beep", "WARN")):
        ok(res.get(n, (None,))[0] == want, "%s: %s" % (n, res.get(n)), bad)
    ok("RDID" in res.get("fpgaid", ("", ""))[1] and "2 x 48 kHz" in res.get("beep", ("", ""))[1], "reasons: %s / %s" % (res.get("fpgaid"), res.get("beep")), bad)
    ok("3 PASS, 0 FAIL, 0 SKIP, 2 WARN" in t, "summary: %s" % t[-200:], bad)
    ok(len(fb.rails_log) == 1, "rail cycles in the group run: %d" % len(fb.rails_log), bad)
    beep_checks(s, bad)
    pins = kinds(s, "pin")
    ok("SCTXS 1" not in pins and "RESL 1" not in pins and not any(p.startswith(("RXS 1", "VRXS 1", "URXS 1")) for p in pins), "TX / RF lines moved: %s" % sorted(set(pins)), bad)
    ok(not b.sub.tx_frames, "sub-CPU transmit frames", bad)
    reads_only(s, bad, rdid=True)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res=res, rails_s=round(fb.max_rails_s, 3))


@test
def t_group():
    """`run dsp` in table order with one rail cycle, then single tests in another order; list / report rows"""
    s = new(); bad = []; b = s.board; fb = b.dspfpga
    dsprig.fine_time(s)
    t = s.cmd("run dsp", insns=20_000_000_000)
    res = Session.results(t)
    for n in ("fpgaid", "fpga", "ifdsp", "dvdsp", "beep"):
        ok(res.get(n, (None,))[0] == "PASS", "%s: %s" % (n, res.get(n)), bad)
    ok("5 PASS, 0 FAIL, 0 SKIP" in t, "summary: %s" % t[-200:], bad)
    ok(len(fb.rails_log) == 1, "rail cycles in the group run: %d" % len(fb.rails_log), bad)
    beep_checks(s, bad)
    bad += dsprig.idle_problems(s)
    for n in ("beep", "dvdsp", "fpgaid", "ifdsp", "fpga"):
        r = s.run_test(n); res[n + "/alone"] = r
        ok(r[0] == "PASS", "%s alone: %s" % (n, r), bad)
    lst = s.cmd("list")
    ok(all(re.search(r"\] %-10s dsp " % n, lst) for n in ("fpgaid", "fpga", "ifdsp", "dvdsp", "beep")), "list rows", bad)
    pins = kinds(s, "pin")
    ok("SCTXS 1" not in pins and "RESL 1" not in pins and not any(p.startswith(("RXS 1", "VRXS 1", "URXS 1")) for p in pins), "TX / RF lines moved: %s" % sorted(set(pins)), bad)
    ok(not b.sub.tx_frames, "sub-CPU transmit frames", bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res=res, rails_s=round(fb.max_rails_s, 3))


@test
def t_others():
    """the DSP models attached do not change the other groups' PWRS tests (shared rails, shared pins)"""
    s = new(); bad = []; res = {}
    for n in ("rails", "keys", "knobs", "jacks", "fpgaid", "keys"):
        res[n] = s.run_test(n); ok(res[n][0] == "PASS", "%s: %s" % (n, res[n]), bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res=res)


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
        print("%s diag/%-12s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:1500]))
        sys.stdout.flush()
    print("TOTAL diag: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
