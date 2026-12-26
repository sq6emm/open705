#!/usr/bin/env python3
"""The HM-243 microphone keys (20261225, owner: "add the A, B, UP and DOWN keys of the original HM-243"): group `fw`, suite `fw-mic`.

    scripts/dk.sh t-fw-mic python3 -u emu/fw/test_fw_mic.py [test ...]

The keys are a resistor ladder on MUDL = AN6 (P1_14; SM p18 "Key input signal from HM-243", p77 MUDL), sampled by the RT-core
(main/firmware/rtcore/mickey.c) every 5 ms: a level held 30 ms in one key's window = PRESS, back in the open window 30 ms = RELEASE.
EV_KEY codes O705_KEY_MICUP / MICDN / MICA / MICB (api/o705api.h). UP / DN: PRESS = one step, held = HOLD again after 500 ms and then
every 20 ms (micud=1 fast, 50 steps/s; default) or 40 ms (micud=0 slow, 25 steps/s). A / B: PRESS, HOLD once at O705_KEY_HOLD_MS,
RELEASE; the application runs the function set in MENU > Receiver > Mic key A / Mic key B (mica / micb). No key acts while the
transmitter is keyed; a key that reads pressed at power-on is ignored until the line was seen open. `mic` (console) shows the line,
the key and the levels held ("plateaus") since `mic clear` - the measurement of a microphone's ladder.
Rig: emu/fw/uirig.py; the ladder levels are set on the A/D model (board.adc.an[6], 0..1023; 1023 = no key)."""
import json, os, struct, sys, time
HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE); sys.path.insert(0, os.path.join(os.path.dirname(HERE), "diag"))
import uirig as U
import rxrig
import rig
import fwrig as F
from fwrig import Port
import test_fw_console as tc

TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
def ok(cond, what, bad):
    if not cond: bad.append(what)

OPEN = 1023
LVL = {"up": 355, "dn": 553}            # the middles of the UP / DN windows (mickey.c mk_win)
def hz(s): return s.u32("rad_hz")
def w32(s, name, v): s.m.uc.mem_write(s.syms[name], struct.pack("<I", v))
def line(s, v): s.board.adc.an[6] = v
def press(s, k, secs=0.1, after=0.15):
    line(s, LVL[k] if k in LVL else k); s.run_for(secs); line(s, OPEN); s.run_for(after)


@test
def t_idle_updn():
    """no key: nothing; UP = one step up, DN = one step down (100 Hz step); a level between the windows and a 15 ms glitch = nothing"""
    s = U.session(settle=1.0); bad = []; res = {}
    f0 = hz(s); s.run_for(0.5)
    ok(hz(s) == f0, "idle line moved the frequency: %d -> %d" % (f0, hz(s)), bad)
    press(s, "up")
    ok(hz(s) == f0 + 100, "UP: %d (want %d)" % (hz(s), f0 + 100), bad)
    press(s, "dn"); press(s, "dn")
    ok(hz(s) == f0 - 100, "UP, DN, DN: %d (want %d)" % (hz(s), f0 - 100), bad)
    press(s, 450)                       # (between UP and DN: no key)
    ok(hz(s) == f0 - 100, "a level between the windows tuned: %d" % hz(s), bad)
    line(s, LVL["up"]); s.run_for(0.015); line(s, OPEN); s.run_for(0.1)       # (shorter than the 30 ms debounce)
    ok(hz(s) == f0 - 100, "a 15 ms glitch tuned: %d" % hz(s), bad)
    res["ev"] = s.u32("mk_events")
    ok(res["ev"] >= 6, "events counted %d (3 presses, 3 releases)" % res["ev"], bad)
    U.sane(s, bad)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_hold_repeat():
    """UP held 1.5 s: 1 + HOLD at 0.5 s, then every 20 ms (micud default fast) = about 51 steps; micud=0 (slow, 40 ms): about 26;
    a bad micud refused"""
    s = U.session(settle=1.0); bad = []; res = {}; p = Port(s)
    f0 = hz(s); press(s, "up", 1.5, 0.3); n_fast = (hz(s) - f0) // 100
    st, d, ans = p.call(F.SETTINGS_PUT, F.setting("micud=0"))
    ok(st == 0, "micud=0: status %d" % st, bad)
    f1 = hz(s); press(s, "dn", 1.5, 0.3); n_slow = (f1 - hz(s)) // 100
    st, d, ans = p.call(F.SETTINGS_PUT, F.setting("micud=7"))
    ok(st != 0, "micud=7 accepted", bad)
    res.update(fast=n_fast, slow=n_slow)
    ok(45 <= n_fast <= 56, "fast hold 1.5 s: %d steps (want ~51)" % n_fast, bad)
    ok(22 <= n_slow <= 30, "slow hold 1.5 s: %d steps (want ~26)" % n_slow, bad)
    U.sane(s, bad)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_powerup_held():
    """a key held while the radio starts is ignored until the line was seen open; then it works"""
    s = rxrig.session(after=lambda s: line(s, LVL["up"])); bad = []        # (after: the board before the image runs)
    s.run_for(1.0)
    f0 = hz(s); s.run_for(0.8)
    ok(hz(s) == f0 and s.u32("mk_events") == 0, "a line held since start-up acted: %d -> %d, events %d" % (f0, hz(s), s.u32("mk_events")), bad)
    line(s, OPEN); s.run_for(0.2); press(s, "up")
    ok(hz(s) == f0 + 100, "after it was released: %d (want %d)" % (hz(s), f0 + 100), bad)
    return dict(passed=not bad, bad=bad)


@test
def t_ab_functions():
    """A / B = the MENU functions (mica / micb): defaults A = VFO A/B, B = MUTE; A set to Off: nothing; never a transmission"""
    s = U.session(settle=1.0); bad = []; res = {}
    a = s.u32("mk_lvl_a"); b = s.u32("mk_lvl_b")
    res["levels"] = [a, b]
    ok(a and b, "A / B levels not set (mickey.c mk_win)", bad)
    if a and b:
        m0 = s.u32("rad_muted")
        press(s, b)
        msg = lambda: s.m.mem(s.syms["rad_msg"], 40).split(b"\0")[0].decode(errors="replace")
        ok(s.u32("rad_muted") == (0 if m0 else 1), "B (MUTE): muted %d -> %d" % (m0, s.u32("rad_muted")), bad)
        ok(msg() == ("MUTE off" if m0 else "MUTE"), "B (MUTE): message %r (want the AF-held one, rad_mute_toggle)" % msg(), bad)   # 20261226 (owner)
        press(s, b)
        ok(s.u32("rad_muted") == m0, "B again: muted %d" % s.u32("rad_muted"), bad)
        ok(msg() == ("MUTE" if m0 else "MUTE off"), "B again: message %r" % msg(), bad)
        n0 = s.u32("rad_vfo"); press(s, a, 0.1, 0.6)
        ok(s.u32("rad_vfo") == n0 ^ 1, "A (VFO A/B): VFO %d -> %d" % (n0, s.u32("rad_vfo")), bad)
        w32(s, "rad_mica", 0)                                     # Off
        n1 = s.u32("rad_vfo"); f0 = hz(s); press(s, a, 0.1, 0.6)
        ok(s.u32("rad_vfo") == n1 and hz(s) == f0, "A set to Off acted", bad)
    U.sane(s, bad)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_not_in_tx():
    """while the transmitter is keyed (mk_tx_test: the tests' stand-in for tx_rx_busy()) UP does not tune; afterwards it does"""
    s = U.session(settle=1.0); bad = []
    w32(s, "mk_tx_test", 1)
    f0 = hz(s); press(s, "up")
    ok(hz(s) == f0, "UP tuned while transmitting: %d -> %d" % (f0, hz(s)), bad)
    w32(s, "mk_tx_test", 0); s.run_for(0.1); press(s, "up")
    ok(hz(s) == f0 + 100, "UP after the transmission: %d" % hz(s), bad)
    U.sane(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_console():
    """`mic`: the line, the key, the plateaus since `mic clear` (a measurement of the ladder); help lists it"""
    s = U.session(settle=1.0); bad = []; res = {}
    tc.connect(s)
    res["clear"] = tc.cmd(s, "mic clear")
    press(s, "up", 0.3, 0.3); press(s, 700, 0.3, 0.3)
    r = res["mic"] = tc.cmd(s, "mic")
    ok("mic: line" in r and "key none" in r, "mic %r" % r[-400:], bad)
    ok("UP" in r and any((" %d " % v) in r for v in range(350, 361)), "plateau of UP not listed: %r" % r[-600:], bad)
    ok(any((" %d " % v) in r for v in range(695, 706)), "plateau 700 not listed: %r" % r[-600:], bad)
    h = tc.cmd(s, "help")
    ok("mic [clear]" in h, "help %r" % h[-500:], bad)
    return dict(passed=not bad, bad=bad, mic=[l for l in r.splitlines() if l.startswith("mic")][:12])


@test
def t_menu_rows():
    """MENU > Receiver has Mic UP/DN speed, Mic key A, Mic key B (the strings of menu.c's rows in the image)"""
    bad = []; img = open(rig.FWM, "rb").read()
    for n in ("Mic UP/DN speed", "Mic key A", "Mic key B"):
        ok(n.encode() + b"\0" in img, "MENU row %r missing" % n, bad)
    return dict(passed=not bad, bad=bad)


def main(names):
    names = names or list(TESTS)
    results = {}; t0 = time.time()
    for n in names:
        w0 = time.time()
        try: r = TESTS[n]()
        except Exception as e:
            import traceback; r = dict(passed=False, error="%s: %s" % (type(e).__name__, e), tb=traceback.format_exc()[-1500:])
        r["secs"] = round(time.time() - w0, 1)
        results[n] = r
        print("%-6s fw-mic/%-14s %s" % ("PASS" if r.get("passed") else "FAIL", n, json.dumps({k: v for k, v in r.items() if k != "passed"}, default=str)[:1500]), flush=True)
    npass = sum(1 for r in results.values() if r.get("passed"))
    print("TOTAL fw-mic: %d/%d passed (%.0f s)" % (npass, len(results), time.time() - t0))
    return 0 if npass == len(results) else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
