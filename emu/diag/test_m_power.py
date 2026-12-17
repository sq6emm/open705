#!/usr/bin/env python3
"""Emulation tests of the power module (main/diag/m_power*.c, documentation main/diag/M_POWER.md).

    scripts/dk.sh test python3 emu/diag/test_m_power.py [test ...]

Everything runs in the Unicorn rig (rig.py). The charger / USB detector models are those of emu/diag/models
(written from the QEMU device sources); the sub-CPU analog values and the deep-standby registers are
patched / modelled here. Every session that does not end in deep standby ends with Session.problems()."""
import json, os, re, sys, time
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import rig
from rig import Session

TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
def ok(cond, what, bad):
    if not cond: bad.append(what)

STBCR1, DSCTR, DSSSR, DSESR, DSFR = 0xFCFE0020, 0xFCFF1802, 0xFCFF1804, 0xFCFF1806, 0xFCFF1808
# ICOM's own register values (stock 1.40: FUN_20019e40, table 0x202d7cf2) - nothing above these may ever be written
ICHG_MAX, VCHG, IIN_MAX = 960, 0x20C0, 2800
STOCK_FIXED = {0x04: 0xC0, 0x05: 0x20, 0x0A: 0x00, 0x0B: 0x00, 0x0C: 0x00, 0x0D: 0x18, 0x30: 0x10, 0x31: 0x02, 0x32: 0xB7, 0x33: 0x02,
               0x34: 0x00, 0x35: 0x00, 0x36: 0x54, 0x37: 0x4A, 0x38: 0x0C, 0x39: 0x19}


class Ds:
    """deep-standby control registers 0xFCFF1800.. as plain storage (the QEMU machine acts on them: rz_a1h.c)"""
    def __init__(self, dsfr=0): self.r = {DSFR: dsfr}; self.log = []
    def read(self, a, size): return self.r.get(a, 0)
    def write(self, a, size, v): self.r[a] = v; self.log.append((a, v))


def mk(an7=890, vin=612, temp=420, bts=None, dc=True, usb=False, usb_type=3, bat=True, vbat=7400, dsfr=0, **kw):
    """a session with the supply situation given: an7 = BTVIN count, vin/temp/bts = sub-CPU 10-bit values
    (bts None = consistent with an7, as stock expects: AN7 = 0.9615 x BTSENC)"""
    ds = Ds(dsfr)
    def setup(s):
        b = s.board
        b.ds = ds
        b.add(0xFCFF1800, 0xFCFF1812, ds)
        s.m.dsfr = dsfr
        b.adc.an[7] = an7
        b.pins[(7, 8)] = 0 if dc else 1; b.pins[(3, 9)] = 0 if usb else 1; b.pins[(5, 9)] = 0 if bat else 1
        b.pins[(9, 0)] = 1 if (dc or usb) else 0
        b.maxdet.usb_type = usb_type; b.maxdet.set_vbus(usb)
        b.bq.vbat_mv = vbat if bat else 0; b.bq.vbus_mv = 13800 if dc else 5000 if usb else 0
        b.ana = dict(vin=vin if dc else 0, temp=temp, bts=int(an7 / 0.9615) if bts is None else bts)
        orig = b.sub.image
        def image():
            im = orig(); pack = lambda v: bytes([v >> 7 & 7, v & 0x7F])
            im[0x2D:0x2F] = pack(b.ana["bts"]); im[0x2F:0x31] = pack(b.ana["vin"]); im[0x31:0x33] = pack(b.ana["temp"])
            return im
        b.sub.image = image
    kw.setdefault("flags", 3)
    s = Session(setup=setup, **kw)
    s.ds = ds
    return s


def reg16(s, r): return s.board.bq.regs[r] | s.board.bq.regs[r + 1] << 8
def st(s):
    """`power status` as a dict of its `key=value` words"""
    t = s.cmd("power status")
    return dict(re.findall(r"(\w+)=(\S+)", t)), t
def standby(s): return s.board.cpg.r.get(STBCR1, 0) & 0xC0 == 0xC0
def to_standby(s, seconds=6):
    t_end = s.m.t() + seconds
    def c():
        if s.h:
            while s.h.poll_in(): pass
        return standby(s) or s.m.t() >= t_end
    s.m.run(until=c, chunk=2000, max_seconds=600)
    return standby(s)
def limits(s, bad):
    """every byte ever written to the charger stays inside ICOM's values"""
    w = s.board.bq.writes; cur = {}
    for r, v in w:
        cur[r] = v
        if r in STOCK_FIXED: ok(v == STOCK_FIXED[r], "charger reg %02x written %02x, stock %02x" % (r, v, STOCK_FIXED[r]), bad)
        elif r == 0x00: ok(v in (0x0E, 0x0F), "ChargeOption0 low %02x" % v, bad)
        elif r == 0x01: ok(v in (0x06, 0x86), "ChargeOption0 high %02x" % v, bad)
        elif r == 0x0E: ok(v == 0, "IIN_HOST low %02x" % v, bad)
        elif r == 0x0F: ok(v * 50 <= IIN_MAX, "IIN_HOST %d mA" % (v * 50), bad)
        elif r == 0x3A: ok(v == 0x5F, "ADCOption low %02x" % v, bad)
        elif r == 0x3B: ok(v in (0x20, 0x60), "ADCOption high %02x" % v, bad)
        elif r in (0x02, 0x03):
            if 0x02 in cur and 0x03 in cur and r == 0x03:
                ok((cur[0x02] | cur[0x03] << 8) <= ICHG_MAX, "ChargeCurrent %d mA" % (cur[0x02] | cur[0x03] << 8), bad)
        else: bad.append("charger register %02x written (%02x): not in ICOM's set" % (r, v))
def dead_end(s, bad):
    """conditions at the deep-standby entry"""
    b, g = s.board, s.board.gpio
    drv = ["P%d_%d=%s" % (n, i, g.driven(n, i)) for n in range(1, 12) for i in range(16) if g.driven(n, i) in (0, 1)]
    ok(not drv, "pins still driven in deep standby (their level would be kept by IOKEEP): %s" % drv[:8], bad)
    ok(not b.pwrs_on, "PWRS on", bad); ok(not b.wdt.running(), "watchdog running", bad)
    ok(b.sub.mode == 1 and b.sub.backlight == 0, "sub-CPU mode %d backlight %d" % (b.sub.mode, b.sub.backlight), bad)
    ok(s.ds.r.get(DSESR, 0) & 0x2418 == 0, "DSESR %04x: wake edges must be falling" % s.ds.r.get(DSESR, 0), bad)
    ok(s.ds.r.get(DSCTR, 0) & 0xC0 == 0, "DSCTR %02x" % s.ds.r.get(DSCTR, 0), bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)


@test
def t_status():
    """monitor only: sources, battery voltage and estimate; nothing is written to the charger, group m_power passes"""
    s = mk(); bad = []
    d, t = st(s)
    ok(d.get("state") == "RUN" and d.get("source") == "DC" and d.get("manager") == "off", "status %s" % t, bad)
    ok(d.get("bat") == "pack" and d.get("an7") == "890" and d.get("bat_mv") == "7997", "battery %s" % d, bad)
    ok(d.get("level") == "10" and d.get("pct") == "100", "estimate %s" % d, bad)
    ok(d.get("vin_mv") == "11552" and d.get("temp") == "ok", "sub values %s" % d, bad)
    ok(d.get("chip") == "40/78" and d.get("vbus_mv") == "13760", "charger read %s" % d, bad)
    t2 = s.cmd("run m_power"); r = s.results(t2)
    for n in ("pwsense", "pwchip", "pwusbint"): ok(r.get(n, ("?",))[0] == "PASS", "%s: %s" % (n, r.get(n)), bad)
    t3 = s.cmd("power rails")
    ok("PWRS" in t3 and "HIZS" in t3 and "UPWS" in t3, "rails %s" % t3, bad)
    s.cmd("power page"); s.run_for(2.5); s.cmd("page 1")
    ok(s.board.bq.writes == [], "charger written with the manager off: %s" % s.board.bq.writes[:6], bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, status=t[-600:])


@test
def t_estimate():
    """battery estimate from ICOM's level tables (0x202d7e20 BP-272, 0x202d7e38 BP-307) and pack classification"""
    s = mk(); bad = []; res = {}
    for an7, lvl, pct, kind in ((879, 10, 100, "pack"), (900, 10, 100, "pack"), (785, 2, 20, "pack"), (822, 6, 60, "pack"), (700, 1, 3, "pack"),
                                (683, 1, 0, "pack"), (600, 1, 0, "pack"), (100, 0, 0, "none")):
        s.board.adc.an[7] = an7; s.board.ana["bts"] = int(an7 / 0.9615); s.run_for(1.3)
        d, t = st(s); res[an7] = (d.get("level"), d.get("pct"), d.get("bat"))
        ok(d.get("level") == str(lvl) and d.get("pct") == str(pct) and d.get("bat") == kind, "an7 %d -> %s, want %s" % (an7, res[an7], (lvl, pct, kind)), bad)
    s.board.adc.an[7] = 600; s.board.ana["bts"] = 0; s.run_for(1.3)          # between 0x216 and 0x28b and no sense value from the sub-CPU
    d, t = st(s); ok(d.get("bat") == "low" and d.get("level") == "0", "an7 600 without BTSENC: %s" % d, bad)
    s.board.adc.an[7] = 800; s.board.ana["bts"] = 832; s.run_for(1.3); s.cmd("power pack bp307")
    d, t = st(s); ok(d.get("level") == "6" and d.get("pack") == "BP-307", "BP-307 table: %s" % d, bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_chg_dc():
    """manager on, DC + pack: ICOM's register set, 64 mA below 5.85 V then 192 mA (radio on) / 960 mA (off profile), input 2.8 A"""
    s = mk(an7=640, bts=700); bad = []; b = s.board
    t = s.cmd("power charge on"); s.run_for(1.5)
    d, t1 = st(s)
    ok(d.get("charge") == "PRE" and reg16(s, 0x02) == 64, "pre-charge below 0x28b: %s ichg %d" % (d.get("charge"), reg16(s, 0x02)), bad)
    b.adc.an[7] = 800; b.ana["bts"] = 832; s.run_for(2.0)
    d, t1 = st(s)
    ok(d.get("charge") == "FAST" and d.get("ichg_set") == "192" and d.get("vchg_set") == "8384" and d.get("iin_set") == "2800", "fast: %s" % t1[-500:], bad)
    ok(reg16(s, 0x02) == 0x00C0 and reg16(s, 0x04) == 0x20C0 and reg16(s, 0x0E) == 0x3800 and reg16(s, 0x0C) == 0x1800 and reg16(s, 0x0A) == 0,
       "registers: ichg %04x vchg %04x iin %04x vsysmin %04x vin %04x" % tuple(reg16(s, r) for r in (2, 4, 0xE, 0xC, 0xA)), bad)
    ok(reg16(s, 0x00) == 0x060E, "ChargeOption0 %04x (charging: inhibit off, low-power off)" % reg16(s, 0), bad)
    ok(tuple(reg16(s, r) for r in (0x30, 0x32, 0x34, 0x36, 0x38)) == (0x0210, 0x02B7, 0x0000, 0x4A54, 0x190C), "option registers %s" % [hex(reg16(s, r)) for r in (0x30, 0x32, 0x34, 0x36, 0x38)], bad)
    s.cmd("power charge profile off"); s.run_for(1.5)
    ok(reg16(s, 0x02) == 0x03C0, "off profile on DC: %d mA, stock 960" % reg16(s, 0x02), bad)
    s.cmd("power charge profile mid"); s.run_for(1.5)
    ok(reg16(s, 0x02) == 960, "mid profile on DC: %d mA, stock 960" % reg16(s, 0x02), bad)
    s.cmd("power charge off"); s.run_for(1.0)
    ok(reg16(s, 0x00) & 1 == 1, "manager off: charge must be inhibited (%04x)" % reg16(s, 0), bad)
    n = len(b.bq.writes); s.run_for(2.0)
    ok(len(b.bq.writes) == n, "charger written after `charge off`", bad)
    ev = s.cmd("power events")
    ok("FAST" in ev and "manager on" in ev, "events: %s" % ev[-400:], bad)
    limits(s, bad); bad += s.problems()
    return dict(passed=not bad, bad=bad, writes=len(b.bq.writes))


@test
def t_chg_usb():
    """USB charger: MAX14656 class as stock (2 x INT1 then STATUS1, table 0x202da1d8) -> input limit 1.5 A / 500 mA and ICOM's currents"""
    bad = []; res = {}
    for typ, cls, iin, i_op, i_off, i_mid in ((3, 3, 1500, 192, 704, 640), (1, 1, 500, 64, 192, 128), (5, 2, 1000, 64, 448, 384), (6, 4, 2000, 192, 960, 896)):
        s = mk(dc=False, usb=True, usb_type=typ, an7=800)
        s.cmd("power charge on"); s.run_for(4.5)
        d, t = st(s); got = [d.get("source"), d.get("iin_set"), d.get("ichg_set")]
        ok(d.get("source") == "USB%d" % cls and d.get("charge") == "FAST" and d.get("iin_set") == str(iin) and d.get("ichg_set") == str(i_op), "type %d: %s" % (typ, t[-400:]), bad)
        ok(reg16(s, 0x0E) == (iin // 50) << 8, "type %d IIN_HOST %04x" % (typ, reg16(s, 0x0E)), bad)
        s.cmd("power charge profile off"); s.run_for(1.2); got.append(reg16(s, 2)); ok(reg16(s, 2) == i_off, "type %d off profile %d mA, stock %d" % (typ, reg16(s, 2), i_off), bad)
        s.cmd("power charge profile mid"); s.run_for(1.2); got.append(reg16(s, 2)); ok(reg16(s, 2) == i_mid, "type %d mid profile %d mA, stock %d" % (typ, reg16(s, 2), i_mid), bad)
        ok(s.board.maxdet.writes == [], "MAX14656 written", bad)
        res[typ] = got; limits(s, bad); bad += s.problems()
    # unplug: back to idle, charge inhibited; a port type the table maps to class 0 never charges
    s.board.pins[(3, 9)] = 1; s.board.pins[(9, 0)] = 0; s.board.maxdet.set_vbus(False); s.run_for(2.0)
    d, t = st(s); ok(d.get("source") == "none" and d.get("charge") == "IDLE" and reg16(s, 0) & 1, "after unplug: %s" % t[-300:], bad)
    s2 = mk(dc=False, usb=True, usb_type=0, an7=800); s2.cmd("power charge on"); s2.run_for(6.0)
    d, t = st(s2); ok(d.get("source") == "none" and d.get("charge") != "FAST" and reg16(s2, 0) & 1, "unknown USB source: %s" % t[-300:], bad)
    bad += s2.problems()
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_chg_end():
    """end of charge as stock: full at VBAT >= 8320 mV with ICHG <= 64 mA, re-start below count 879, time limit of the table"""
    s = mk(an7=870, vbat=8100); bad = []; b = s.board
    s.cmd("power charge on"); s.run_for(1.5)
    d, t = st(s); ok(d.get("charge") == "FAST" and d.get("limit_min") == "1260", "start: %s" % t[-300:], bad)
    b.bq.vbat_mv = 8400; b.adc.an[7] = 885; b.ana["bts"] = 920; s.run_for(1.5)
    d, t = st(s); ok(d.get("charge") == "FAST", "full needs one period of the minute counter first: %s" % d.get("charge"), bad)
    s.cmd("power tick 1"); s.run_for(1.5)
    d, t = st(s); ok(d.get("charge") == "FULL" and reg16(s, 0) & 1, "full: %s reg0 %04x" % (d.get("charge"), reg16(s, 0)), bad)
    b.adc.an[7] = 870; b.ana["bts"] = 905; b.bq.vbat_mv = 8000; s.run_for(2.5)
    d, t = st(s); ok(d.get("charge") == "FAST" and not reg16(s, 0) & 1, "re-start below 879: %s" % d.get("charge"), bad)
    s.cmd("power tick 1260"); s.run_for(1.5)
    d, t = st(s); ok(d.get("charge") == "TIMEOUT" and reg16(s, 0) & 1, "time limit: %s" % t[-300:], bad)
    s.run_for(2.0); d, t = st(s); ok(d.get("charge") == "TIMEOUT", "timeout must latch: %s" % d.get("charge"), bad)
    limits(s, bad); bad += s.problems()
    return dict(passed=not bad, bad=bad)


@test
def t_chg_guard():
    """no charge when a condition ICOM checks is not met: temperature (0x58 / 0xe7, back at 0x69..0xde), no temperature
    reading, no pack, sense mismatch, DC outside 0x84..0xd2, CHG_OK low; the charger answers with another id -> no write"""
    bad = []; res = {}
    s = mk(an7=800); b = s.board
    s.cmd("power charge on"); s.run_for(1.5)
    d, t = st(s); ok(d.get("charge") == "FAST", "baseline %s" % t[-300:], bad)
    for name, key, val, word in (("cold", "temp", 300, "cold"), ("hot", "temp", 940, "hot"), ("mismatch", "bts", 300, "sense"), ("vin", "vin", 900, "vin")):
        old = b.ana[key]; b.ana[key] = val; s.run_for(3.0)
        d, t = st(s); res[name] = (d.get("charge"), d.get("hold"))
        ok(d.get("charge") == "WAIT" and word in d.get("hold", "") and reg16(s, 0) & 1, "%s: %s" % (name, res[name]), bad)
        b.ana[key] = old; s.run_for(3.0)
        d, t = st(s); ok(d.get("charge") == "FAST" and not reg16(s, 0) & 1, "%s gone: %s %s" % (name, d.get("charge"), d.get("hold")), bad)
    b.ana["temp"] = 300; s.run_for(3.0); b.ana["temp"] = 400; s.run_for(3.0)          # 100 = 0x64: inside 0x58..0xe7 but below 0x69
    d, t = st(s); ok(d.get("charge") == "WAIT", "temperature hysteresis (stock 0x69): %s" % d.get("charge"), bad)
    b.ana["temp"] = 420; s.run_for(3.0)
    b.pins[(9, 0)] = 0; s.run_for(1.5); d, t = st(s); ok(d.get("charge") == "WAIT" and "chgok" in d.get("hold", ""), "CHG_OK low: %s" % d, bad)
    b.pins[(9, 0)] = 1; b.adc.an[7] = 100; b.ana["bts"] = 104; s.run_for(2.5)
    d, t = st(s); ok(d.get("charge") in ("IDLE", "WAIT") and "nobat" in d.get("hold", "") and reg16(s, 0) & 1, "no pack: %s" % d, bad)
    limits(s, bad); bad += s.problems()
    s2 = mk(an7=800, sub_dead=True); s2.cmd("power charge on"); s2.run_for(2.5)
    d, t = st(s2); ok(d.get("charge") != "FAST" and "notemp" in d.get("hold", "") and reg16(s2, 0) & 1, "no sub-CPU values: %s" % t[-300:], bad)
    limits(s2, bad); bad += s2.problems()
    s3 = mk(an7=800); s3.board.bq.regs[0x2F] = 0x79; s3.cmd("power charge on"); s3.run_for(2.0)
    d, t = st(s3); ok(s3.board.bq.writes == [] and "chip" in d.get("hold", ""), "another charger id: writes %s hold %s" % (s3.board.bq.writes[:4], d.get("hold")), bad)
    bad += s3.problems()
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_gate():
    """the write gate in i2c_write(): the charger is refused unless the manager is on AND the value is one of ICOM's"""
    s = mk(an7=800); bad = []; b = s.board
    t = s.cmd("power poke 02 00c0"); ok("refused" in t and b.bq.writes == [], "manager off: %s" % t, bad)
    s.cmd("power charge on"); s.run_for(1.5); n = len(b.bq.writes)
    for reg, val, why in (("02", "0400", "1024 mA"), ("04", "2100", "8448 mV"), ("0e", "4000", "3200 mA"), ("06", "1000", "OTG"), ("34", "8000", "HIZ"), ("0c", "1000", "vsysmin")):
        t = s.cmd("power poke %s %s" % (reg, val)); ok("refused" in t, "%s (%s) not refused: %s" % (reg, why, t), bad)
    ok(len(b.bq.writes) == n, "a refused value reached the chip: %s" % b.bq.writes[n:], bad)
    t = s.cmd("power poke 02 0040"); ok("written" in t, "64 mA is inside the limits: %s" % t, bad)
    r = s.run_test("charger"); ok(r[0] == "PASS", "test charger: %s" % (r,), bad)
    limits(s, bad); bad += s.problems()
    return dict(passed=not bad, bad=bad)


@test
def t_chip_watch():
    """the charger lost its registers (brown-out): seen at the read-back of 0Ah / 0Eh as stock does, programmed again"""
    s = mk(an7=800); bad = []; b = s.board
    s.cmd("power charge on"); s.run_for(1.5)
    for r in (0x02, 0x03, 0x0E, 0x0F): b.bq.regs[r] = 0
    b.bq.regs[0x0F] = 0x41
    s.run_for(7.0)
    ok(reg16(s, 0x0E) == 0x3800 and reg16(s, 0x02) == 192, "after the reset: iin %04x ichg %d" % (reg16(s, 0x0E), reg16(s, 0x02)), bad)
    ok("lost its settings" in s.cmd("power events"), "no event", bad)
    limits(s, bad); bad += s.problems()
    return dict(passed=not bad, bad=bad)


@test
def t_off_deep():
    """`power off`: console told, sub-CPU to standby, LCD off, every pin an input, DSSSR/DSESR as stock, STBCR1 = C0, WFI"""
    bad = []; res = {}
    s = mk(); b = s.board
    ok(b.sub.mode == 2 and b.sub.backlight > 0, "before: sub mode %d backlight %d" % (b.sub.mode, b.sub.backlight), bad)
    s.h.write(b"power off\r")
    ok(to_standby(s), "deep standby not entered: STBCR1 %02x" % b.cpg.r.get(STBCR1, 0), bad)
    out = bytes(s.h.rxbuf).decode(errors="replace"); res["console"] = out[-200:]
    ok("deep standby" in out and "POWER" in out, "console: %r" % out[-300:], bad)
    ok(s.ds.r.get(DSSSR, 0) == 0x0400, "manager off: DSSSR %04x, want 0400 (POWER key only)" % s.ds.r.get(DSSSR, 0), bad)
    dead_end(s, bad)
    # manager on, no source: DC / USB / pack wake the radio as in stock (DSSSR 2418)
    s2 = mk(dc=False, an7=800); s2.cmd("power charge on"); s2.run_for(1.0)
    s2.h.write(b"power off\r")
    ok(to_standby(s2), "s2: deep standby not entered", bad)
    ok(s2.ds.r.get(DSSSR, 0) == 0x2418, "manager on: DSSSR %04x, want 2418" % s2.ds.r.get(DSSSR, 0), bad)
    ok(reg16(s2, 0) == 0x860F, "charger left inhibited + low power (stock no-source value 860F): %04x" % reg16(s2, 0), bad)
    dead_end(s2, bad); limits(s2, bad)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_off_charge():
    """`power off` with a source and the manager on = ICOM's charge-while-off: stays up with the display dark, CHARGE LED,
    off-profile current; POWER long = on again (watchdog reset); source gone -> deep standby"""
    press = []
    s = mk(an7=800, pwrk=lambda t: 0 if any(a <= t < z for a, z in press) else 1); bad = []; b = s.board
    s.cmd("power charge on"); s.run_for(1.5)
    t = s.cmd("power off"); s.run_for(2.5)
    d, t1 = st(s)
    ok(d.get("state") == "CHARGE-OFF" and d.get("charge") == "FAST" and reg16(s, 2) == 960, "charge-off: %s" % t1[-400:], bad)
    ok(b.gpio.driven(10, 5) == 1 and b.gpio.driven(10, 3) == 0, "LEDs: CHARGE %s POWER %s" % (b.gpio.driven(10, 5), b.gpio.driven(10, 3)), bad)
    ok(not b.pwrs_on and not standby(s), "PWRS %s standby %s" % (b.pwrs_on, standby(s)), bad)
    s.cmd("power bltime 1"); s.run_for(2.5)
    ok(b.sub.backlight == 0, "display not dark: backlight %d" % b.sub.backlight, bad)
    press.append((s.m.t() + 0.1, s.m.t() + 0.4)); s.run_for(1.0)
    ok(b.sub.backlight > 0 and s.u32("ui_page") == s.u32("pw_page_no"), "short POWER: backlight %d page %d" % (b.sub.backlight, s.u32("ui_page")), bad)
    limits(s, bad); bad += s.problems()
    # the source goes away -> deep standby with the wake sources armed
    b.pins[(7, 8)] = 1; b.pins[(9, 0)] = 0; b.ana["vin"] = 0; b.bq.vbus_mv = 0
    ok(to_standby(s, 8), "source gone: no deep standby", bad)
    ok(s.ds.r.get(DSSSR, 0) == 0x2418, "DSSSR %04x" % s.ds.r.get(DSSSR, 0), bad)
    dead_end(s, bad)
    # POWER held 2 s in charge-off = switch on = watchdog reset to the bootloader
    s2 = mk(an7=800, pwrk=lambda t: 0 if any(a <= t < z for a, z in press) else 1)
    s2.cmd("power charge on"); s2.run_for(1.5); s2.cmd("power off"); s2.run_for(1.0)
    press.append((s2.m.t() + 0.1, s2.m.t() + 2.6))
    t_end = s2.m.t() + 5
    s2.m.run(until=lambda: bool(s2.wdt_reset_at) or s2.board.wdt.fired or s2.m.t() > t_end, chunk=2000, max_seconds=600)
    ok(bool(s2.wdt_reset_at) or s2.board.wdt.fired, "POWER 2 s in charge-off: no reset", bad)
    ok(not standby(s2) and not s2.m.violations, "s2 standby %s violations %s" % (standby(s2), s2.m.violations[:3]), bad)
    return dict(passed=not bad, bad=bad)


@test
def t_wake():
    """start after a deep-standby wake: by DC / USB / pack (DSFR 0008 / 2000 / 0010) -> charge-while-off, no automatic run;
    by POWER (0400) or a cold start -> the normal start"""
    bad = []; res = {}
    for dsfr, why, charge in ((0x0008, "DC", True), (0x2000, "USB", True), (0x0400, "POWER", False), (0x0408, "POWER", False), (0, "cold", False)):
        s = mk(an7=800, dsfr=dsfr, flags=2)
        d, t = st(s); res[hex(dsfr)] = (d.get("state"), d.get("wake"), d.get("manager"))
        ran = sum(1 for i in range(s.u32("n_tests")) if s.m.mem(s.syms["results"] + i * 104 + 1, 1)[0])
        if charge:
            ok(d.get("state") == "CHARGE-OFF" and d.get("wake") == why and d.get("manager") == "on" and ran == 0, "DSFR %04x: %s, %d tests ran" % (dsfr, res[hex(dsfr)], ran), bad)
        else:
            ok(d.get("state") == "RUN" and d.get("wake") == why and d.get("manager") == "off" and ran > 30, "DSFR %04x: %s, %d tests ran" % (dsfr, res[hex(dsfr)], ran), bad)
            ok(s.board.bq.writes == [], "charger written after a normal start", bad)
        ok(s.ds.r.get(DSFR, 0) & 0x7FFF == 0 or s.m.dsfr & 0x7FFF == 0, "DSFR flags not cleared", bad)
        limits(s, bad); bad += s.problems()
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_lowbat():
    """on the pack alone below count 683 (6.14 V) for the set time -> event + deep standby; with DC or above the limit nothing"""
    bad = []
    s = mk(dc=False, an7=670); s.cmd("power lowbat 2")
    ok(to_standby(s, 8), "low battery: no shutdown", bad)
    out = bytes(s.h.rxbuf).decode(errors="replace"); ok("low battery" in out, "console %r" % out[-200:], bad)
    dead_end(s, bad)
    s2 = mk(dc=True, an7=670); s2.cmd("power lowbat 1"); ok(not to_standby(s2, 4), "shutdown with DC present", bad)
    s3 = mk(dc=False, an7=700); s3.cmd("power lowbat 1"); ok(not to_standby(s3, 4), "shutdown above the limit", bad)
    s4 = mk(dc=False, an7=670); s4.cmd("power lowbat off"); ok(not to_standby(s4, 4), "shutdown although switched off", bad)
    d, t = st(s4); ok(d.get("lowbat") == "LOW", "flag: %s" % d.get("lowbat"), bad)
    bad += s2.problems() + s3.problems() + s4.problems()
    return dict(passed=not bad, bad=bad)


@test
def t_page():
    """LCD page POWER: live rows; touch CHARGE toggles the manager; touch OFF twice = power off; POWER held 2 s on this page = off"""
    press = []
    s = mk(an7=800, pwrk=lambda t: 0 if any(a <= t < z for a, z in press) else 1); bad = []; b = s.board
    def rows(): return [s.m.mem(s.syms["pw_text"] + 41 * i, 41).split(b"\0")[0].decode() for i in range(11)]
    def find(w): return next((x for x in rows() if w in x), "")
    def tap(x, y): b.touch.touch(x, y); s.run_for(0.4); b.touch.release(); s.run_for(0.4)
    s.cmd("power page"); s.run_for(2.5)
    ok(s.u32("ui_page") == s.u32("pw_page_no"), "page %d" % s.u32("ui_page"), bad)
    ok("DC" in find("source") and "7.19" in find("battery") and "40/78" in find("charger") and "13760" in find("VBUS"), "rows %s" % rows(), bad)
    ok("manager off" in find("charge"), "charge row %r" % find("charge"), bad)
    tap(100, 205); s.run_for(2.0)
    ok("FAST" in find("charge") and "192" in find("charge"), "after CHARGE button: %r" % find("charge"), bad)
    tap(100, 205); s.run_for(1.5)
    ok("manager off" in find("charge"), "second touch: %r" % find("charge"), bad)
    tap(380, 205); s.run_for(0.5)
    ok(not standby(s) and "again" in s.m.mem(s.syms["pw_btn"], 41).split(b"\0")[0].decode(), "one touch must only ask", bad)
    s.run_for(6.0); ok(not standby(s), "confirmation must expire", bad)
    limits(s, bad); bad += s.problems()
    tap(380, 205); b.touch.touch(380, 205)
    ok(to_standby(s, 6), "two touches: no power off", bad)
    b.touch.release(); dead_end(s, bad)
    s2 = mk(an7=800, pwrk=lambda t: 0 if any(a <= t < z for a, z in press) else 1)
    s2.cmd("power page"); s2.run_for(1.0); press.append((s2.m.t() + 0.1, s2.m.t() + 2.6))
    ok(to_standby(s2, 8), "POWER 2 s on page POWER: no power off", bad)
    ok(s2.u32("run_counter") == 0, "re-run started instead", bad)
    dead_end(s2, bad)
    return dict(passed=not bad, bad=bad, rows=rows() if False else None)


@test
def t_key_off():
    """owner's finding 2026-12-08: POWER held 2 s on any page = power off (console line, deep standby / charge-while-off by
    m_power's rules, NO re-run of the tests); a short press still turns the page; a press made while a job blocks the main
    loop is refused with a console line (never off in the middle of a job); during a test run the run ends, then off"""
    bad = []; press = []
    key = lambda t: 0 if any(a <= t < z for a, z in press) else 1
    # 1. idle, page 0: short press = next page, nothing else
    s = mk(pwrk=key); b = s.board
    p0 = s.u32("ui_page"); press.append((s.m.t() + 0.05, s.m.t() + 0.3)); s.run_for(0.8)
    ok(s.u32("ui_page") != p0 and not standby(s), "short press: page %d -> %d, standby %s" % (p0, s.u32("ui_page"), standby(s)), bad)
    # 2. held 2.6 s: off, no test run
    rc = s.u32("run_counter"); press.append((s.m.t() + 0.1, s.m.t() + 2.7))
    ok(to_standby(s, 8), "POWER held 2.6 s: no deep standby", bad)
    out = bytes(s.h.rxbuf).decode(errors="replace")
    ok("POWER key held" in out and "deep standby" in out, "console: %r" % out[-300:], bad)
    ok(s.u32("run_counter") == rc, "a test run was started (run_counter %d -> %d)" % (rc, s.u32("run_counter")), bad)
    ok(s.ds.r.get(DSSSR, 0) == 0x0400, "DSSSR %04x, want 0400" % s.ds.r.get(DSSSR, 0), bad)
    dead_end(s, bad)
    # 3. manager on, source and pack not full: charge-while-off, not deep standby; held 2 s again = on (m_power's rule)
    s2 = mk(an7=800, pwrk=key); s2.cmd("power charge on"); s2.run_for(1.5)
    press.append((s2.m.t() + 0.1, s2.m.t() + 2.7)); s2.run_for(4.0)
    d, t = st(s2)
    ok(d.get("state") == "CHARGE-OFF" and not standby(s2) and not s2.board.pwrs_on, "charge-while-off expected: %s" % t[-300:], bad)
    limits(s2, bad)
    # 4. held while a console job blocks the main loop: refused, said so; the radio stays on
    s3 = mk(pwrk=key)
    s3.h.write(b"dbg wait 4000\r"); s3.run_for(0.3)
    press.append((s3.m.t() + 0.1, s3.m.t() + 2.7))
    t = s3._until("=DONE", 3_000_000_000, 2000); s3.run_for(1.0)
    out = t + bytes(s3.h.rxbuf).decode(errors="replace")
    ok(not standby(s3) and "NOT switched off" in out and "`dbg`" in out, "press during a job: standby %s, console %r" % (standby(s3), out[-300:]), bad)
    ok("dbg: waited 4000 ms" in out, "the job did not end normally: %r" % out[-300:], bad)
    bad += s3.problems()
    # 5. held during a test run: the run ends, then off
    s4 = mk(pwrk=key, fine=True)
    s4.h.write(b"run all\r"); s4.run_for(1.0)
    press.append((s4.m.t() + 0.1, s4.m.t() + 2.7))
    ok(to_standby(s4, 60), "POWER held during `run all`: no power off", bad)
    out = bytes(s4.h.rxbuf).decode(errors="replace") + s4.out
    ok("run aborted" in out and "switching off" in out, "run not ended / no line: %r" % out[-400:], bad)
    dead_end(s4, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_save():
    """power save: the backlight goes to the dim level after the idle time and comes back on POWER / a power command"""
    press = []
    s = mk(pwrk=lambda t: 0 if any(a <= t < z for a, z in press) else 1); bad = []; b = s.board
    full = b.sub.backlight
    s.cmd("power save on 2"); s.run_for(3.5)
    ok(0 < b.sub.backlight < full, "not dimmed: %d (full %d)" % (b.sub.backlight, full), bad)
    s.cmd("power status"); s.run_for(0.5); ok(b.sub.backlight == full, "a command must wake the display: %d" % b.sub.backlight, bad)
    s.run_for(3.5); ok(b.sub.backlight < full, "not dimmed again", bad)
    pg = s.u32("ui_page"); press.append((s.m.t() + 0.1, s.m.t() + 0.3)); s.run_for(1.0)
    ok(b.sub.backlight == full and s.u32("ui_page") == pg, "POWER wakes the display without turning the page: bl %d page %d->%d" % (b.sub.backlight, pg, s.u32("ui_page")), bad)
    s.cmd("power save off"); s.run_for(3.5); ok(b.sub.backlight == full, "dimmed although off", bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad)


@test
def t_regress():
    """`run all` with the module linked in: no FAIL, the three m_power tests are part of it, nothing written to the charger, HIZS untouched"""
    s = mk(flags=3, fine=True); bad = []                         # beep needs the fine-time rig (as test_diag / test_dsp)
    t = s.cmd("run all", insns=6_000_000_000)
    m = re.search(r"run \d+ done: (\d+) PASS, (\d+) FAIL, (\d+) SKIP(?:, (\d+) WARN)?", t)
    ok(m and m.group(2) == "0", "summary %s; not PASS: %s" % (m.group(0) if m else t[-300:], {k: v for k, v in s.results(t).items() if v[0] == "FAIL"}), bad)
    r = s.results(t)
    for n in ("pwsense", "pwchip", "pwusbint"): ok(r.get(n, ("?",))[0] == "PASS", "%s: %s" % (n, r.get(n)), bad)
    ok(s.board.bq.writes == [] and s.board.maxdet.writes == [], "charger / detector written during run all", bad)
    ok(s.board.gpio.driven(10, 4) is None, "HIZS driven", bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, summary=m.group(0) if m else None)


@test
def t_opensub():
    """the open sub-CPU firmware (REAL image main/diag/sub_diag_image.bin, co-simulation emu/diag/subemu): the module reads
    its analog report - TEMP only after FC 02 04 (TEMP_PWS); not fed the divider reads FULL SCALE (service manual p86,
    the sub model emulates it), which is never taken as a temperature and makes the module feed it again - and the
    values follow the sub-CPU's ADC inputs; a temperature outside the stock window still holds the charge (NTC on the
    supply side: a high value is HOT)"""
    sys.path.insert(0, os.path.join(HERE, "subemu"))
    import couple
    s = Session(flags=3, setup=couple.setup(couple.diag_image())); c = s.couple; bad = []
    c.sub.adc.update({4: 2448, 5: 2400, 7: 3560, 8: 1500, 9: 1200})            # VIN 612, TEMP 600, BTSENC 890, VDL 375, THML 300 (10 bit)
    s.run_for(0.5)
    d, t = st(s)
    ok(d.get("sub") == "ok" and d.get("vin") == "612" and d.get("temp") == "ok" and d.get("temp_raw") == "600" and d.get("bts") == "890"
       and d.get("vdl") == "375" and d.get("thml") == "300", "status with the open firmware: %s" % [l for l in t.splitlines() if "sub=" in l], bad)
    ok(abs(int(d.get("vin_mv", "0")) - 11552) <= 20, "vin_mv %s" % d.get("vin_mv"), bad)
    fr = [f.hex() for f in c.frames]
    ok("fc0204fe" in fr and fr.index("fc0204fe") < fr.index("fc0c3ffe") and "fc0d02fe" in fr, "frames %s" % fr, bad)
    ok("hot" not in d.get("hold", "") and "notemp" not in d.get("hold", ""), "holds: %s" % [l for l in t.splitlines() if "hold=" in l], bad)
    # the byte with TEMP_PWS cleared behind the module's back (as the transmit module's last frame, FB A3 or a sub-CPU
    # reset do; radio 2026-12-08: temp_raw=1023 "cold" for good): the divider is not fed, full scale is read
    c.sub.uc.mem_write(couple.sub_cmd_addr() + 2, b"\x00")
    s.run_for(0.3)
    ok(c.sub.wire("B", 2) == 0, "TEMP_PWS still on after the byte was cleared", bad)
    s.run_for(3.0)
    d, t = st(s)
    ok(d.get("temp") == "ok" and d.get("temp_raw") == "600" and c.sub.wire("B", 2) == 1,
       "after the byte was cleared, the module must feed the divider again: %s" % [l for l in t.splitlines() if "sub=" in l], bad)
    c.sub.adc[4] = 2927; c.sub.adc[5] = 3800                                    # 13.8 V; TEMP 950 = 8-bit 237 > 0xE7: hot
    d, t = st(s)
    ok(d.get("vin") == "731" and d.get("temp") == "hot" and "hot" in d.get("hold", ""), "after the inputs changed: %s" % [l for l in t.splitlines() if "sub=" in l or "hold=" in l], bad)
    ok(c.gates() == "" and not c.txs_seen and c.mode == 2, "sub-CPU gates %r mode %d" % (c.gates(), c.mode), bad)
    ok(not c.faults and not c.unknown, "sub model faults %s, frames outside the policy %s" % (c.faults[:2], [f.hex() for f in c.unknown[:3]]), bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad)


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
        print("%s m_power/%-12s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:1800]))
        sys.stdout.flush()
    print("TOTAL m_power: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
