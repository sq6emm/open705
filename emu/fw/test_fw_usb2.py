#!/usr/bin/env python3
"""Emulation tests of the composite USB device (milestone M4 WP-A: main/firmware/rtcore/usbcdc.c + usbcon.c; docs/M4_PLAN.md "USB decision"):
suite `fw-usb2`.

    scripts/dk.sh test python3 emu/fw/test_fw_usb2.py [test ...]        (FW_FWM / FW_BUILD: another image)

Rig: the receiver rig (emu/fw/rxrig) + the USB host model (emu/usbmodel, CdcPort for ACM1 = interface 2, EP4 OUT / EP5 IN). Cases:
line coding and DTR per function (routed by wIndex); both functions at once (the console's `log` on ACM0 while ACM1 answers a burst
of CI-V frames: nothing lost, nothing crossed); the console fallback `civ on` (CI-V on ACM0, DTR drop -> console again; a typed
non-protocol byte -> console at once); VBUS gone ends the ACM1 session; the CI-V round-trip budget on ACM1 (emulated time)."""
import os, struct, sys, time
HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE); sys.path.insert(0, os.path.join(ROOT, "tools"))
import test_fw_boot as tb
import rxrig
from usbmodel.host import Host, CdcPort
import test_fw_console as TC
from test_fw_civ import civ, ans, q

TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
ok = tb.ok


def session():
    s = rxrig.session()
    s.h = Host(s.m); s.h.enumerate()
    return s, CdcPort(s.h)


def clean(s, bad):
    ok(not s.m.violations, "violations: %s" % s.m.violations[:4], bad)
    ok(all(not e.writes for e in s.board.eeproms), "EEPROM written", bad)


@test
def t_per_function():
    """SET_LINE_CODING 9600 on interface 2 and 115200 on interface 0 read back separately; DTR on interface 2 alone: no console banner
    on ACM0, ACM1 answers CI-V; DTR on interface 0: the banner; a class request to interface 4 (none) stalls"""
    s, a1 = session(); bad = []
    a1.open(9600)
    lc2 = s.h.control(0xA1, 0x21, 0, 2, 7); lc0 = s.h.control(0xA1, 0x21, 0, 0, 7)
    ok(struct.unpack("<I", lc2[:4])[0] == 9600 and struct.unpack("<I", lc0[:4])[0] == 115200, "line codings %s / %s" % (lc2.hex(), lc0.hex()), bad)
    s.run_for(0.3); b0 = s.h.drain()
    ok(b"service console" not in b0, "ACM0 banner on ACM1's DTR: %r" % b0[-100:], bad)
    ok(q(s, a1, civ(0x19, 0x00)) == ans(0x19, 0x00, 0xA4), "ACM1 CI-V", bad)
    s.h.open(); t = s._until("fw> ", 400_000_000, 2000)
    ok("service console" in t, "ACM0 banner: %r" % t[-200:], bad)
    try: s.h.control(0x21, 0x22, 3, 4, 0); ok(False, "interface 4 accepted", bad)
    except Exception as e: ok("STALL" in str(e), "interface 4: %s" % e, bad)
    clean(s, bad)
    return bad


@test
def t_both_at_once():
    """the console's `log` (several KB) on ACM0 while ACM1 gets 60 CI-V frames in one burst: all 60 answered in order, the console
    output complete (=DONE, the main-loop line), no CI-V byte on ACM0, no console text on ACM1"""
    s, a1 = session(); bad = []
    a1.open(); s.h.open(); s._until("fw> ", 400_000_000, 2000)
    s.h.write(b"log\r")
    burst = b"".join(civ(0x19, 0x00) if i % 2 else civ(0x03) for i in range(60))
    a1.write(burst)
    t = s.h.read_until(b"=DONE", insns=4_000_000_000).decode(errors="replace")
    a1.h.pump(lambda: (a1.poll_in() or True) and a1.rxbuf.count(b"\xfd") >= 60, insns=4_000_000_000, chunk=2000)
    while a1.poll_in(): pass
    frames = [f for f in bytes(a1.rxbuf).split(b"\xfd") if f]
    want = [(ans(0x19, 0x00, 0xA4) if i % 2 else ans(0x03, 0x00, 0x40, 0x07, 0x07, 0x00))[:-1] for i in range(60)]
    ok(frames == want, "ACM1: %d frames, first bad %s" % (len(frames), next((i for i, (a, b) in enumerate(zip(frames, want)) if a != b), None)), bad)
    ok("main loop: running" in t and "\xfe" not in t, "ACM0 log %r" % t[-200:], bad)
    ok(b"fw>" not in a1.rxbuf and b"DONE" not in a1.rxbuf, "console text on ACM1", bad)
    clean(s, bad)
    return bad


@test
def t_fallback():
    """`civ on` on ACM0: CI-V answers there (19 00); DTR drop -> the console again (ver); `civ on` + a typed CR -> the console at once
    (prompt); `civ on`, DTR dropped BEFORE any byte (the terminal closed) -> still waiting; a CI-V program opens and closes -> console"""
    s, a1 = session(); bad = []
    s.h.open(); s._until("fw> ", 400_000_000, 2000)
    t = TC.cmd(s, "civ on"); ok("CI-V / framed API port" in t, "civ on %r" % t[-200:], bad)
    s.h.write(civ(0x19, 0x00)); r = s.h.read_until(b"\xfd"); ok(r == ans(0x19, 0x00, 0xA4), "CI-V on ACM0: %s" % r.hex(), bad)
    s.h.close(); s.run_for(0.2); ok(s.u32("usbcon_fallback") == 0, "fallback after DTR drop", bad)
    s.h.open(); s.h.write(b"ver\r"); t = s.h.read_until(b"=DONE").decode(errors="replace"); ok("open705 fw" in t, "console after: %r" % t[-100:], bad)
    s._until("fw> ", 50_000_000, 2000)
    TC.cmd(s, "civ on"); s.h.write(b"\r"); s.run_for(0.2)
    ok(s.u32("usbcon_fallback") == 0, "a typed CR did not give the console back", bad)
    s.h.write(b"ver\r"); t = s.h.read_until(b"=DONE").decode(errors="replace"); ok("open705 fw" in t, "console after CR: %r" % t[-100:], bad)
    s._until("fw> ", 50_000_000, 2000)
    TC.cmd(s, "civ on"); s.h.close(); s.run_for(0.3)
    ok(s.u32("usbcon_fallback") == 1, "fallback ended by a DTR drop before any session", bad)
    s.h.open(); s.h.write(civ(0x03)); r = s.h.read_until(b"\xfd"); ok(r == ans(0x03, 0x00, 0x40, 0x07, 0x07, 0x00), "CI-V program: %s" % r.hex(), bad)
    s.h.close(); s.run_for(0.2); ok(s.u32("usbcon_fallback") == 0, "fallback after the program closed", bad)
    clean(s, bad)
    return bad


@test
def t_vbus_and_budget():
    """CI-V round trips on ACM1: 100 x 03 polls, emulated time per poll (the USB full-speed budget of the plan's gate: < 5 ms each in
    the model); then VBUS gone (the PC switched the hub port off) ends the ACM1 session (log), VBUS + enumeration again: a new
    session answers"""
    s, a1 = session(); bad = []
    a1.open()
    t0 = s.m.t(); n = 0
    want = ans(0x03, 0x00, 0x40, 0x07, 0x07, 0x00)
    for _ in range(100):
        a1.write(civ(0x03))
        s.h.pump(lambda: (a1.poll_in() or True) and 0xFD in a1.rxbuf, insns=400_000_000, chunk=500)
        n += bytes(a1.rxbuf) == want; a1.rxbuf.clear()
    per = (s.m.t() - t0) / 100 * 1000
    print("budget: %.3f ms per CI-V 03 round trip (emulated)" % per)
    ok(n == 100 and per < 5.0, "100 polls: %d answered, %.2f ms each (emulated)" % (n, per), bad)
    s.h.u.bus_vbus(False); s.run_for(0.3)
    ok("ext: usb1: session ended (link down)" in s.ram_log(), "session end on VBUS loss", bad)
    s.h.enumerate(); a1.open()
    ok(q(s, a1, civ(0x19, 0x00)) == ans(0x19, 0x00, 0xA4), "new session after re-enumeration", bad)
    clean(s, bad)
    return [] if not bad else bad


if __name__ == "__main__":
    import json
    names = sys.argv[1:] or list(TESTS)
    n = 0
    for k in names:
        t0 = time.time()
        try: bad = TESTS[k]()
        except Exception as e:
            import traceback; bad = ["exception %r" % e, traceback.format_exc()[-1200:]]
        n += not bad
        print("%s fw-usb2/%-22s %s" % ("PASS" if not bad else "FAIL", k, json.dumps({"bad": bad, "secs": round(time.time() - t0, 1)})[:2000]), flush=True)
    print("TOTAL fw-usb2: %d/%d passed" % (n, len(names)))
    sys.exit(0 if n == len(names) else 1)
