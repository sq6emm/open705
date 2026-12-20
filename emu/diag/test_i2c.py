#!/usr/bin/env python3
"""Emulation tests of the RIIC driver (main/drivers/i2c.c) under both RIIC models of the QEMU machine.

    scripts/dk.sh test python3 emu/diag/test_i2c.py [test ...]

Configuration A = the QEMU machine as it starts by default: RIIC0 / RIIC1 on the legacy stock-firmware-shaped
engine (models/riic_legacy.py, its interrupt lines into models/gic_min.py at 0xE8201000), RIIC2 on the generic
engine. Configuration B = every channel on the generic engine (models/riic.py: flags as the hardware manual
describes them), which is what rig.py builds; B gets a GIC model too, only to prove it is never touched.
The firmware tests eeprom, rtc, charger, usbdet, accel run in both, devices present and absent, plus the
controller-stuck cases; every session ends with Session.problems()."""
import json, os, sys, time
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import rig
from rig import Session
from unicorn.arm_const import UC_ARM_REG_SP
import riic_legacy, gic_min

TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
def ok(cond, what, bad):
    if not cond: bad.append(what)

I2C = ("eeprom", "rtc", "charger", "usbdet", "accel")
RIIC_IDS = [189 + 8 * ch + k for ch in (0, 1) for k in range(8)]


class BlindGic(gic_min.Gic):
    """a GIC whose pending registers can be made to read 0 (the request never arrives)"""
    blind = False
    def read(self, a, size):
        v = gic_min.Gic.read(self, a, size)
        return 0 if self.blind and 0x200 <= a - self.LO < 0x300 else v


class DeadRiic:
    """a channel that takes every write and never raises a flag"""
    def __init__(self, ch): self.base = 0xFCFEE000 + 0x400 * ch; self.devs = []
    def attach(self, d): self.devs.append(d); return d
    def read(self, a, size=1): return 0
    def write(self, a, size, v): pass


def swap(b, ch, new):
    old = b.riic[ch]
    for d in old.devs: new.attach(d)
    b.riic[ch] = new
    b.extra = [(lo, hi, new if mod is old else mod) for lo, hi, mod in b.extra]
    return new


def add_gic(s, edge=False):
    """The machine of the rig already has a storage-only GIC for the USB break-in interrupt at 0xE8201000
    (emu/usbmodel/gic.py). The pending / configuration registers of models/gic_min.py go in front of it."""
    g = s.board.gic = BlindGic(s.board, edge_ids=RIIC_IDS if edge else ())
    for lo, hi in gic_min.Gic.RANGES: s.m.mmio.insert(0, (lo, hi - lo, g.read, g.write))
    return g


def setup_a(edge=False):
    """A: legacy engine on RIIC0/1 + GIC pending model; edge = the RIIC IDs edge-configured in ICDICFR"""
    def setup(s):
        b = s.board
        add_gic(s, edge)
        for ch in (0, 1): swap(b, ch, riic_legacy.Riic(b, ch, gic=b.gic))
    return setup


def setup_b(s):
    """B: rig.py as it is (generic engine everywhere) + a GIC model that nothing should touch"""
    add_gic(s)


def run(s, names, bad, want="PASS"):
    res = {}
    for n in names:
        res[n] = s.run_test(n)
        ok(res[n][0] == want, "%s: %s" % (n, res[n]), bad)
    return res


def values(res, bad):
    def has(n, *subs):
        for x in subs: ok(x in res[n][1], "%s lacks %r: %s" % (n, x, res[n][1]), bad)
    has("eeprom", "50..53 ACK", "sum 2016"); has("rtc", "2026-01-01", "IRQ0"); has("charger", "id 40/78", "CHG_OK 1")
    has("usbdet", "ACK; device id 00"); has("accel", "WHO_AM_I 20", "DRDY on IRQ4", "16384")


def clean(s, bad, legacy):
    """nothing written that must not be, bus and pins released, no request line left, nothing enabled in the GIC"""
    b = s.board
    ok(not any(e.writes for e in b.eeproms), "EEPROM written", bad)
    ok(not b.bq.writes, "charger written: %s" % b.bq.writes, bad)
    ok(not b.maxdet.writes, "MAX14656 written: %s" % b.maxdet.writes, bad)
    ok(all(r == 0x1E for r, v in b.rtc.writes), "RTC registers written: %s" % b.rtc.writes, bad)
    ok(not b.gpio.get("PMC", 1) & 0x3F, "RIIC pins left in alternate function: PMC1 %04x" % b.gpio.get("PMC", 1), bad)
    ok(not s.m.gic.enabled - {73}, "GIC IDs enabled: %s" % sorted(s.m.gic.enabled), bad)
    s.run_for(0.01)
    if legacy:
        for ch in (0, 1):
            r = b.riic[ch]; r.sync()
            ok(r.phase == riic_legacy.IDLE and r.cur is None, "riic%d left in phase %d" % (ch, r.phase), bad)
            ok(not any(r.lines), "riic%d lines left high: %s" % (ch, [riic_legacy.LINE[i] for i in range(6) if r.lines[i]]), bad)
        ok(not any(b.gic.pending(i) for i in RIIC_IDS), "RIIC requests left pending in the GIC", bad)
    else:
        ok(b.gic.reads == 0 and b.gic.writes == 0, "GIC touched on the generic engine: %d reads %d writes" % (b.gic.reads, b.gic.writes), bad)
    bad += s.problems()


@test
def t_a_present():
    """A (QEMU default): all five tests PASS with the modelled values, twice in one session; the bus sequence is the stock one"""
    s = Session(flags=3, setup=setup_a()); bad = []; b = s.board
    res = run(s, I2C, bad); values(res, bad)
    want = ["START", "addr 50 W", "ptr 00", "ptr 00", "RESTART", "addr 50 R", "DRR dummy"] + ["DRR %02x" % k for k in range(16)] + ["STOP"]
    ok(b.riic[0].trace[:len(want)] == want, "RIIC0 sequence: %s" % b.riic[0].trace[:len(want)], bad)
    ok(len(b.riic[0].trace) == 4 * len(want), "RIIC0 trace length %d" % len(b.riic[0].trace), bad)
    t1 = b.riic[1].trace
    ok(t1[:5] == ["START", "addr 32 W", "ptr 10", "RESTART", "addr 32 R"], "RIIC1 sequence: %s" % t1[:5], bad)
    w = [i for i, x in enumerate(t1) if x.startswith("data")]
    ok(len(w) == 2 and t1[w[0] - 3:w[0] + 2] == ["START", "addr 32 W", "ptr 1e", "data 20", "STOP"], "RTC write sequence: %s" % (t1[w[0] - 3:w[0] + 2] if w else t1[:40]), bad)
    ok(b.gic.reads > 0, "the GIC pending registers were never read", bad)
    res2 = run(s, I2C, bad); values(res2, bad)
    t = s.cmd("watch accel", keys=("z 1000 mg", b"x")); ok("watch accel ended" in t, "watch accel: %s" % t[-200:], bad)
    clean(s, bad, True)
    return dict(passed=not bad, bad=bad, res=res, gic_reads=b.gic.reads, gic_writes=b.gic.writes)


@test
def t_a_edge():
    """A with the RIIC interrupt IDs edge-configured (requests latch in the GIC): same results"""
    s = Session(flags=3, setup=setup_a(edge=True)); bad = []
    res = run(s, I2C, bad); values(res, bad)
    res2 = run(s, ("rtc", "eeprom"), bad)
    clean(s, bad, True)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_a_fine():
    """A with the rig's fine time base (0.25 us per cycle-counter read, 4 us steps: the engine's events arrive in
    the middle of the polling loops, as on QEMU), level- and edge-configured IDs"""
    bad = []; out = {}
    for edge in (False, True):
        s = Session(flags=3, setup=setup_a(edge=edge), fine=True)
        res = out["edge" if edge else "level"] = run(s, I2C, bad); values(res, bad)
        values(run(s, ("eeprom", "rtc", "charger", "usbdet", "accel"), bad), bad)
        clean(s, bad, True)
    return dict(passed=not bad, bad=bad, res=out)


@test
def t_b_ackbt():
    """one open session on RIIC2 (KX123): a 1-byte read, a 2-byte read, then a 3-byte read - every byte of the later reads is ACKed
    (the model enforces the hardware rule: ACKBT is taken only if ACKWP was already 1 before the write) and ACKBT is 0 between them"""
    s = Session(flags=3, setup=setup_b); bad = []; b = s.board; r2 = b.riic[2]; kx = b.kx
    A = 0x20600000
    def rd(reg, n):
        s.m.uc.mem_write(A, b"\xEE" * 8)
        sp = s.m.uc.reg_read(UC_ARM_REG_SP) - 0x400                  # Machine.call() puts the callee's SP here: stack arguments 5 and 6 (buf, n)
        s.m.uc.mem_write(sp, A.to_bytes(4, "little") + n.to_bytes(4, "little"))
        rc = s.m.call("i2c_read", 2, kx.addr, reg, 1) & 0xFFFFFFFF
        return rc, bytes(s.m.mem(A, n))
    ok(s.m.call("i2c_open", 2) == 0, "i2c_open", bad)
    # the model's rule itself (register level, ACKWP is no bit of the register)
    r2.write(r2.base + 0x10, 1, 0x58); ok(not r2.mr3 & 0x08, "model: ACKBT taken from MR3 = 0x58 with ACKWP 0 before", bad)
    r2.write(r2.base + 0x10, 1, 0x10); r2.write(r2.base + 0x10, 1, 0x58); ok(r2.mr3 & 0x08, "model: ACKBT not taken with ACKWP 1 before", bad)
    r2.write(r2.base + 0x10, 1, 0x10); ok(not r2.mr3 & 0x08, "model: ACKBT not cleared with ACKWP 1 before", bad)
    r2.write(r2.base + 0x10, 1, 0x00)
    want = bytes(kx.reg[0x0F:0x12])
    for reg, n in ((0x0F, 1), (0x0F, 2), (0x0F, 3), (0x0F, 1), (0x0F, 3)):
        rc, got = rd(reg, n)
        ok(rc == 0 and got == want[:n], "read %d bytes after the earlier ones: rc %d data %s, expected %s" % (n, rc, got.hex(), want[:n].hex()), bad)
        ok(not r2.mr3 & 0x08, "ACKBT still 1 after the %d-byte read" % n, bad)
    s.m.call("i2c_close", 2)
    clean(s, bad, False)
    return dict(passed=not bad, bad=bad)


class AnyAddr(int):
    def __eq__(self, o): return True                    # a slave that answers every address (SDA stuck low reads as ACK)
    __hash__ = int.__hash__


@test
def t_b_scan_all():
    """`i2c scan` on a bus where all 112 addresses ACK (SDA stuck low): the 200-byte line is not overrun, the rest is counted"""
    s = Session(flags=3, setup=setup_b); bad = []; b = s.board
    d = b.riic[1].attach(rig.m_i2c.I2cDev(b)); d.addr = AnyAddr(0)
    d.read = lambda: 0xFF; d.write = lambda v: True
    t = s.cmd("i2c scan 1")
    ok("scan: ACK from" in t and "more (line full)" in t, "scan output: %s" % t[-400:], bad)
    line = [l for l in t.splitlines() if "ACK from" in l]
    ok(line and len(line[0].split("ACK from", 1)[1]) < 200, "scan line length: %s" % [len(l) for l in line], bad)
    ok("fault" not in t.lower() and "exception" not in t.lower(), "console: %s" % t[-300:], bad)
    t = s.cmd("i2c probe 1 10"); ok("i2c 1 probe " in t and ": ok" in t, "console dead after the scan: %s" % t[-200:], bad)
    clean(s, bad, False)
    return dict(passed=not bad, bad=bad)


@test
def t_b_fine():
    """B with the fine time base"""
    s = Session(flags=3, setup=setup_b, fine=True); bad = []
    res = run(s, I2C, bad); values(res, bad)
    clean(s, bad, False)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_b_present():
    """B (all generic): all five PASS with the same values, the GIC is not touched"""
    s = Session(flags=3, setup=setup_b); bad = []
    res = run(s, I2C, bad); values(res, bad)
    res2 = run(s, I2C, bad); values(res2, bad)
    t = s.cmd("watch accel", keys=("z 1000 mg", b"x")); ok("watch accel ended" in t, "watch accel: %s" % t[-200:], bad)
    clean(s, bad, False)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_b_absent():
    """B: devices absent -> FAIL "no ACK", partial EEPROM set, no hang; present again -> PASS"""
    s = Session(flags=3, setup=setup_b); bad = []; b = s.board; res = {}
    devs = b.eeproms + [b.rtc, b.bq, b.maxdet, b.kx]
    for d in devs: d.present = False
    for n in I2C:
        res[n] = s.run_test(n); ok(res[n][0] == "FAIL" and "no ACK" in res[n][1], "%s: %s" % (n, res[n]), bad)
    b.eeproms[0].present = b.eeproms[1].present = True
    res["eeprom2"] = s.run_test("eeprom"); ok(res["eeprom2"][0] == "FAIL" and "2 of 4" in res["eeprom2"][1], "eeprom partial: %s" % (res["eeprom2"],), bad)
    for d in devs: d.present = True
    values(run(s, I2C, bad), bad)
    clean(s, bad, False)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_a_nack():
    """A: an address NACK as the legacy engine produces it (riic.c 1194-1202, the EEPROM write-cycle window, here
    held open on both channels) -> FAIL "no ACK" on RIIC0/1; KX123 absent on the generic RIIC2 -> "no ACK";
    afterwards everything PASSes again"""
    s = Session(flags=3, setup=setup_a()); bad = []; b = s.board; res = {}
    for ch in (0, 1): b.riic[ch].ee_busy_until = 1e9
    b.kx.present = False
    for n in I2C:
        res[n] = s.run_test(n); ok(res[n][0] == "FAIL" and "no ACK" in res[n][1], "%s: %s" % (n, res[n]), bad)
    # 4 = the eeprom test's four chips; + 1 (20261220v77): the calibration block read (READ ONLY, m_ref.c via mtx_cal_get) when the
    # accel test raises PWRS - the reference trim REFV is set up from its +0x118 word (not readable here: ICOM's ROM default)
    ok(b.riic[0].trace.count("NACK") == 5 and "NACK" in b.riic[1].trace, "NACKs seen by the model: %s" % b.riic[0].trace, bad)
    for ch in (0, 1): b.riic[ch].ee_busy_until = 0.0
    b.kx.present = True
    values(run(s, I2C, bad), bad)
    clean(s, bad, True)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_a_absent():
    """A, slaves really absent. The legacy engine does not NACK a missing slave (riic.c 1220-1223: the result of
    i2c_start_transfer() is only logged) and reads return FF, so the firmware cannot see the absence there:
    what is required is no hang, no timeout, and the result that FF data gives. RIIC2 (generic) -> "no ACK"."""
    s = Session(flags=3, setup=setup_a()); bad = []; b = s.board; res = {}
    for d in b.eeproms + [b.rtc, b.bq, b.maxdet, b.kx]: d.present = False
    for n in I2C: res[n] = s.run_test(n)
    for n in I2C: ok(res[n][0] in ("PASS", "FAIL") and "timeout" not in res[n][1], "%s: %s" % (n, res[n]), bad)
    ok(res["accel"][0] == "FAIL" and "no ACK" in res["accel"][1], "accel: %s" % (res["accel"],), bad)
    ok(res["rtc"][0] == "FAIL" and "not BCD" in res["rtc"][1], "rtc on FF data: %s" % (res["rtc"],), bad)
    ok(res["charger"][0] == "FAIL" and "manufacturer ff device ff" in res["charger"][1], "charger on FF data: %s" % (res["charger"],), bad)
    ok(res["eeprom"][0] == "PASS" and "sum 16320" in res["eeprom"][1], "eeprom on FF data: %s" % (res["eeprom"],), bad)
    ok(res["usbdet"][0] == "PASS" and "device id ff" in res["usbdet"][1], "usbdet on FF data: %s" % (res["usbdet"],), bad)
    clean(s, bad, True)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_a_stuck():
    """A: the transmit / receive requests never show up in the GIC -> FAIL with the timeout text, bounded, engine left
    idle; with the requests back the same session PASSes"""
    s = Session(flags=3, setup=setup_a()); bad = []; b = s.board; res = {}
    b.gic.blind = True
    t0 = s.m.t()
    for n in ("eeprom", "rtc", "charger", "usbdet"):
        res[n] = s.run_test(n); ok(res[n][0] == "FAIL" and "timeout" in res[n][1], "%s: %s" % (n, res[n]), bad)
    ok(s.m.t() - t0 < 2.0, "four stuck tests took %.2f s of machine time" % (s.m.t() - t0), bad)
    for ch in (0, 1): ok(b.riic[ch].phase == riic_legacy.IDLE, "riic%d left in phase %d after the timeouts" % (ch, b.riic[ch].phase), bad)
    b.gic.blind = False
    values(run(s, I2C, bad), bad)
    clean(s, bad, True)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_b_stuck():
    """a controller that never raises any flag (RIIC0 and RIIC1) -> FAIL with the timeout text, bounded; RIIC2 still works"""
    def setup(s):
        setup_b(s)
        for ch in (0, 1): swap(s.board, ch, DeadRiic(ch))
    s = Session(flags=3, setup=setup); bad = []; res = {}
    t0 = s.m.t()
    for n in ("eeprom", "rtc", "charger", "usbdet"):
        res[n] = s.run_test(n); ok(res[n][0] == "FAIL" and "timeout" in res[n][1], "%s: %s" % (n, res[n]), bad)
    ok(s.m.t() - t0 < 2.0, "four stuck tests took %.2f s of machine time" % (s.m.t() - t0), bad)
    res["accel"] = s.run_test("accel"); ok(res["accel"][0] == "PASS", "accel: %s" % (res["accel"],), bad)
    ok(s.board.gic.writes == 0, "GIC written", bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, res=res)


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
        print("%s i2c/%-12s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:1800]))
        sys.stdout.flush()
    print("TOTAL i2c: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
