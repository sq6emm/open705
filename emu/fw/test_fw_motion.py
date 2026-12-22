#!/usr/bin/env python3
"""Emulation tests of the accelerometer driver of the product firmware (20261220: main/firmware/rtcore/accel.c, the MOTION / LEVEL screen's
data): suite `fw-motion`.

    scripts/dk.sh t-fw-motion python3 -u emu/fw/test_fw_motion.py [test ...]

Hardware (IC-705 service manual p.85, checked 20261220): IC753 KX123 on MO_SCL = P1_4 (ball B17) / MO_SDA = P1_5 (C16) = RIIC2, 4.7 k pull-ups
R756 / R757 to 3R3V, SDO/ADDR (pin 7) and nCS (pin 8) on 3R3V = I2C address 0x1F, INT1 -> MO_INT = P7_12 (ball M1) with the 100 k pull-down
R759, TRIG to ground through R758 (0 ohm), INT2 only to the test point CP751; p.77 (block diagram): "IC753 ACCELERO" on MO_SCL / MO_SDA / MO_INT.
Model: emu/diag/models/i2cdev.Kx123 on the rig's RIIC2 (the generic RIIC engine with its bus timing, emu/diag/models/riic.py): WHO_AM_I 0x20,
the data at the output data rate after CNTL1.PC1, DRDY on INT1 -> P7_12 (board.ext). The model's `accel` (g, three axes) is what the chip measures.
Cases:
  standby_default  power-up + 25 s: the firmware never touches the chip (no write, PC1 stays 0 = the chip's own stand-by)
  driver           MSG_ACCEL run: WHO_AM_I 0x20, the configuration (ODCNTL 50 Hz, INC1 / INC4 DRDY on INT1, CNTL1 PC1 | RES | DRDYE, +-2 g),
                   50 samples a second from the DRDY pin, X / Y / Z in mg, pitch / roll from the gravity vector (30 deg each way),
                   stand-by again (PC1 = 0, RIIC2 module stopped) on MSG_ACCEL standby; every driver step < 1 ms (accel_us_max)
  zero             ZERO: the vector now becomes the reference (pitch / roll 0), stored as accelzero=x,y,z (the settings store, EEPROM block S),
                   the angles relative to it afterwards, CLEAR forgets it
  moved_shaken     a still radio: neither; a new attitude: MOVED (counted); +-0.8 g shaking at 25 Hz: SHAKEN, shake_mg > 300
  console          `accel` (stand-by), `accel on` -> WHO_AM_I, X / Y / Z in g, the rate; `accel zero`, `accel off`; help lists it
  absent           no chip on the bus (NACK): state FAILED within 1 s, errors counted, nothing hangs (every step still < 1 ms)"""
import json, math, os, struct, sys, time
HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE); ROOT = os.path.dirname(EMU)
sys.path.insert(0, HERE); sys.path.insert(0, os.path.join(EMU, "diag"))
import test_fw_boot as tb
import rxrig
import fwrig as F

TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
ok = tb.ok

ACCEL, EV_ACCEL = 0x0405, 0x802C
OP_STANDBY, OP_RUN, OP_ZERO, OP_CLEAR, OP_GET = range(5)
ST_STANDBY, ST_STARTING, ST_RUNNING, ST_FAILED = range(4)
AF_ZERO, AF_MOVED, AF_SHAKEN, AF_DRDY = 1, 2, 4, 8
ACC = struct.Struct("<BBBBhhhhhhHHHhhhIIII")
NAMES = ("state", "who", "flags", "holders", "x", "y", "z", "pitch", "roll", "tilt", "g", "rate10", "shake", "zx", "zy", "zz",
         "samples", "errors", "moves", "shakes")
F.PAYLOAD[ACCEL] = 4


def accel(p, op):
    """MSG_ACCEL op -> (ACK status, the EV_ACCEL answer as a dict or None)"""
    st, d, ans = p.call(ACCEL, F.u8(op), t=0.02)
    ev = [a for a in ans if a[0] == EV_ACCEL]
    return st, (dict(zip(NAMES, ACC.unpack(ev[-1][2][:ACC.size]))) if ev else None)


def get(p): return accel(p, OP_GET)[1]
def setting(p, k):
    st, d, ans = p.call(F.SETTINGS_GET, F.setting(k))
    return ans[0][2].split(b"\0")[0].decode() if st == F.OK and ans and ans[0][0] == F.EV_SETTING else None


def clean(s, bad):
    ok(not s.m.violations, "violations: %s" % s.m.violations[:4], bad)
    ok(s.wdt_reset_at is None, "watchdog reset at %s" % s.wdt_reset_at, bad)
    ok(all(not e.writes for e in s.board.eeproms if e.addr not in (0x51, 0x53)), "EEPROM outside block S written", bad)
    ok(not s.board.sub.txs and not s.board.tx_seen, "transmit seen", bad)


def deg(v): return v / 10.0
def near(a, b, tol): return a is not None and abs(a - b) <= tol


@test
def t_standby_default():
    """the default: nothing opens the MOTION screen - the chip is never addressed (it powers up in stand-by, PC1 = 0)"""
    s = rxrig.session(); bad = []
    s.run_for(25.0)
    kx = s.board.kx
    ok(not kx.writes, "KX123 written without the screen: %s" % kx.writes[:6], bad)
    ok(not kx.reg[0x18] & 0x80, "KX123 operating (CNTL1 %02x)" % kx.reg[0x18], bad)
    ok(s.u32("accel_state") == ST_STANDBY, "driver state %d" % s.u32("accel_state"), bad)
    clean(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_driver():
    """run: the configuration, 50 Hz from DRDY, X / Y / Z, pitch / roll; stand-by again; every step < 1 ms"""
    s = rxrig.session(); bad = []; res = {}
    p = F.Port(s); kx = s.board.kx
    kx.accel = [0.0, -1.0, 0.0]                              # (chip frame: the radio standing naturally, 20261222v94)
    st, a = accel(p, OP_RUN)
    ok(st == F.OK and a is not None, "MSG_ACCEL run: ACK %s answer %s" % (st, a), bad)
    s.run_for(1.5)
    a = get(p); res["flat"] = a
    ok(a and a["state"] == ST_RUNNING and a["who"] == 0x20, "running / WHO_AM_I: %s" % a, bad)
    ok(a and 450 <= a["rate10"] <= 550, "rate %s (50 Hz expected)" % (a and a["rate10"]), bad)
    ok(a and a["flags"] & AF_DRDY, "DRDY pin not used: flags %s" % (a and a["flags"]), bad)
    ok(a and near(a["x"], 0, 3) and near(a["y"], 1000, 3) and near(a["z"], 0, 3) and near(a["g"], 1000, 4), "natural right / up / front %s" % a, bad)
    ok(a and near(a["pitch"], 0, 3) and near(a["roll"], 0, 3) and near(a["tilt"], 0, 3), "flat angles %s" % a, bad)
    w = dict(kx.writes)
    ok(w.get(0x1B) == 0x02 and w.get(0x1C) == 0x30 and w.get(0x1F) == 0x10 and (w.get(0x18, 0) & 0xF8) == 0xE0,
       "configuration writes %s" % ["%02x=%02x" % x for x in kx.writes], bad)
    ok(kx.reg[0x18] & 0x80, "CNTL1.PC1 not set", bad)
    n0 = a["samples"] if a else 0; s.run_for(2.0); a = get(p)
    ok(a and 95 <= a["samples"] - n0 <= 105, "samples in 2 s: %s" % (a and a["samples"] - n0), bad)
    for name, g, want in (("pitch+30", (0.0, -math.sqrt(0.75), -0.5), (300, 0)), ("roll+30", (-0.5, -math.sqrt(0.75), 0.0), (0, 300)),
                          ("pitch-45", (0.0, -math.sqrt(0.5), math.sqrt(0.5)), (-450, 0)), ("on its back", (0.0, 1.0, 0.0), (1800, 1800))):
        kx.accel = list(g); s.run_for(0.8); a = get(p); res[name] = a
        ok(a and near(abs(a["pitch"]), abs(want[0]), 5) and (near(abs(a["roll"]), abs(want[1]), 5)), "%s: pitch %s roll %s (want %s)" % (name, a and a["pitch"], a and a["roll"], want), bad)
    kx.accel = [0.0, -1.0, 0.0]; s.run_for(0.5)
    us = s.u32("accel_us_max"); res["accel_us_max"] = us
    res["us_by_state"] = list(struct.unpack("<7I", s.m.mem(s.syms["accel_us_st"], 28)))   # (off open wai cfg run stop fail)
    res["us_hist"] = list(struct.unpack("<4I", s.m.mem(s.syms["accel_us_hist"], 16)))      # (calls < 250, < 500, < 1000, >= 1000 us)
    ok(0 < us < 1000, "longest driver step %d us (>= 1 ms)" % us, bad)
    st, a = accel(p, OP_STANDBY); s.run_for(0.3)
    ok(st == F.OK and a and a["state"] == ST_STANDBY, "standby: %s %s" % (st, a), bad)
    ok(not kx.reg[0x18] & 0x80, "PC1 still set after stand-by (CNTL1 %02x)" % kx.reg[0x18], bad)
    ok(s.u32("accel_state") == ST_STANDBY, "state %d" % s.u32("accel_state"), bad)
    nw = len(kx.writes); s.run_for(1.0)
    ok(len(kx.writes) == nw, "written while in stand-by", bad)
    st, d, ans = p.call(ACCEL, F.u8(9), t=0.02)
    ok(st == F.EINVAL, "op 9: %s" % st, bad)
    clean(s, bad)
    return dict(passed=not bad, bad=bad, res={k: (v if not isinstance(v, dict) else {n: v[n] for n in ("x", "y", "z", "pitch", "roll", "rate10")}) for k, v in res.items()})


@test
def t_orientation():
    """20261222v94 (owner, measured on the radio): the chip frame -> the radio frame, right = +X_chip, up = -Y_chip, front (towards the operator) = -Z_chip; the API
    reports x / y / z as Right / Up / Front. The radio standing naturally (front panel vertical): chip (-0.009, -0.997, -0.008) g -> pitch / roll about 0 (0.5 deg),
    Right -9 Up +997 Front +8 mg, tilt ~0.7; tilted right 30 deg (chip X -0.5): roll +30.0, pitch 0; the top tilted away (screen towards the sky: chip Z falls to
    -0.5): pitch +30.0, roll 0; tilted left: roll negative; the top towards the operator: pitch negative"""
    s = rxrig.session(); bad = []; res = {}
    p = F.Port(s); kx = s.board.kx
    kx.accel = [-0.009, -0.997, -0.008]
    accel(p, OP_RUN); s.run_for(1.5)
    a = get(p); res["natural"] = a
    ok(a and near(a["x"], -9, 3) and near(a["y"], 997, 3) and near(a["z"], 8, 3), "radio axes right / up / front: %s" % a, bad)
    ok(a and near(a["pitch"], 5, 3) and near(a["roll"], 5, 3) and a["tilt"] <= 10, "natural position: pitch %s roll %s tilt %s (want about 0)" % (a and a["pitch"], a and a["roll"], a and a["tilt"]), bad)
    h = math.sqrt(0.75)
    for name, g, want in (("tilted right 30", (-0.5, -h, 0.0), (0, 300)), ("top away 30", (0.0, -h, -0.5), (300, 0)),
                          ("tilted left 30", (0.5, -h, 0.0), (0, -300)), ("top towards me 30", (0.0, -h, 0.5), (-300, 0))):
        kx.accel = list(g); s.run_for(0.8); a = get(p); res[name] = a
        ok(a and near(a["pitch"], want[0], 4) and near(a["roll"], want[1], 4) and near(a["tilt"], 300, 4), "%s: pitch %s roll %s tilt %s (want %s, tilt 300)" % (name, a and a["pitch"], a and a["roll"], a and a["tilt"], want), bad)
    clean(s, bad)
    return dict(passed=not bad, bad=bad, res={k: {n: v[n] for n in ("x", "y", "z", "pitch", "roll", "tilt")} for k, v in res.items() if v})


@test
def t_zero():
    """ZERO takes the attitude now as level (stored accelzero=), the angles relative to it; CLEAR forgets it"""
    s = rxrig.session(); bad = []; res = {}
    p = F.Port(s); kx = s.board.kx
    kx.accel = [0.1, -math.sqrt(1 - 0.0125), 0.05]       # (chip frame, 20261222v94: natural = Y -1 g; right 0.1, front -0.05)
    accel(p, OP_RUN); s.run_for(1.5)
    a = get(p); res["before"] = a
    ok(a and near(a["pitch"], -29, 4) and near(a["roll"], -57, 4), "tilted before ZERO: %s" % a, bad)
    st, a = accel(p, OP_ZERO); s.run_for(0.3); a = get(p); res["zeroed"] = a
    ok(st == F.OK and a and a["flags"] & AF_ZERO and near(a["pitch"], 0, 2) and near(a["roll"], 0, 2), "after ZERO: %s %s" % (st, a), bad)
    ok(a and near(a["zx"], 100, 3) and near(a["zy"], 994, 3) and near(a["zz"], -50, 3), "zero vector (radio frame) %s" % a, bad)
    z = setting(p, "accelzero"); res["accelzero"] = z
    ok(z and z.startswith("accelzero=") and [abs(int(v) - w) <= 3 for v, w in zip(z.split("=")[1].split(","), (100, -994, 50))] == [True] * 3, "stored (chip frame) %r" % z, bad)
    kx.accel = [0.0, -1.0, 0.0]; s.run_for(0.8); a = get(p); res["flat"] = a
    ok(a and near(a["pitch"], 29, 4) and near(a["roll"], 57, 4) and near(a["tilt"], 64, 4), "natural after ZERO: %s" % a, bad)
    st, a = accel(p, OP_CLEAR); s.run_for(0.3); a = get(p)
    ok(st == F.OK and a and not a["flags"] & AF_ZERO and near(a["pitch"], 0, 2), "after CLEAR: %s" % a, bad)
    z = setting(p, "accelzero")
    ok(z == "accelzero=", "stored after CLEAR %r" % z, bad)
    clean(s, bad)
    return dict(passed=not bad, bad=bad, accelzero=res.get("accelzero"))


@test
def t_moved_shaken():
    """still: neither flag; a new attitude: MOVED; shaking: SHAKEN"""
    s = rxrig.session(); bad = []; res = {}
    p = F.Port(s); kx = s.board.kx
    kx.accel = [0.0, 0.0, 1.0]
    accel(p, OP_RUN); s.run_for(4.0)
    a = get(p); res["still"] = a
    ok(a and not a["flags"] & (AF_MOVED | AF_SHAKEN) and a["shake"] < 30, "still: %s" % a, bad)
    m0 = a["moves"] if a else 0
    kx.accel = [0.26, 0.0, 0.966]; s.run_for(0.6); a = get(p); res["moved"] = a
    ok(a and a["flags"] & AF_MOVED and a["moves"] > m0 and not a["flags"] & AF_SHAKEN, "moved: %s" % a, bad)
    s.run_for(4.0); a = get(p)
    ok(a and not a["flags"] & (AF_MOVED | AF_SHAKEN), "moved flag not gone after 4 s still: %s" % a, bad)
    k0 = a["shakes"] if a else 0
    for i in range(50):
        kx.accel = [0.8 if i % 2 else -0.8, 0.0, 1.0]; s.run_for(0.02)
    a = get(p); res["shaken"] = a
    ok(a and a["flags"] & AF_SHAKEN and a["shake"] > 300 and a["shakes"] > k0, "shaken: %s" % a, bad)
    kx.accel = [0.0, 0.0, 1.0]
    clean(s, bad)
    return dict(passed=not bad, bad=bad, res={k: {n: v[n] for n in ("flags", "shake", "moves", "shakes")} for k, v in res.items() if v})


@test
def t_console():
    """`accel` in stand-by, `accel on` -> WHO_AM_I / XYZ / rate, `accel zero`, `accel off`; help"""
    import test_fw_console as tc
    s = rxrig.session(); bad = []; res = {}
    kx = s.board.kx; kx.accel = [0.0, -1.0, 0.0]           # (chip frame: natural position)
    tc.connect(s)
    res["idle"] = tc.cmd(s, "accel")
    ok("accel: standby" in res["idle"], "accel idle %r" % res["idle"][-300:], bad)
    res["on"] = tc.cmd(s, "accel on"); s.run_for(1.5)
    res["read"] = tc.cmd(s, "accel")
    r = res["read"]
    ok("WHO_AM_I 0x20" in r and "Right +0.000 Up +1.000 Front +0.000 g" in r and "pitch +0.0 roll +0.0" in r, "accel %r" % r[-400:], bad)
    ok(any(("rate %d.%d Hz" % (v // 10, v % 10)) in r for v in range(480, 521)), "rate %r" % r[-400:], bad)
    res["zero"] = tc.cmd(s, "accel zero")
    ok("zero set" in res["zero"], "accel zero %r" % res["zero"][-300:], bad)
    res["off"] = tc.cmd(s, "accel off"); s.run_for(0.3)
    ok("accel: standby" in res["off"] and not kx.reg[0x18] & 0x80, "accel off %r CNTL1 %02x" % (res["off"][-300:], kx.reg[0x18]), bad)
    h = tc.cmd(s, "help")
    ok("accel [on|off|zero|clear]" in h, "help %r" % h[-500:], bad)
    clean(s, bad)
    return dict(passed=not bad, bad=bad, read=[l for l in r.splitlines() if l.startswith("accel")][:3])


@test
def t_absent():
    """no chip answering: FAILED, errors counted, short steps, the main loop keeps going"""
    s = rxrig.session(); bad = []
    p = F.Port(s); s.board.kx.present = False
    passes = s.u32("rt_passes")
    st, a = accel(p, OP_RUN); s.run_for(1.0)
    a = get(p)
    ok(a and a["state"] == ST_FAILED and a["errors"] > 0, "absent: %s" % a, bad)
    ok(s.u32("rt_passes") - passes > 50, "main loop passes %d" % (s.u32("rt_passes") - passes), bad)
    ok(s.u32("accel_us_max") < 1000, "longest step %d us" % s.u32("accel_us_max"), bad)
    clean(s, bad)
    return dict(passed=not bad, bad=bad, state=a)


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
        print("%s fw-motion/%-16s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:2500]))
        sys.stdout.flush()
    print("TOTAL fw-motion: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
