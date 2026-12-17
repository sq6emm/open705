#!/usr/bin/env python3
"""Emulation tests of the diagnostic tests whose result depends on what the board answers by default:
rails (PWRS read-back), keys, knobs, supply, usb - in two worlds.

    scripts/dk.sh test python3 emu/diag/test_qemu_defaults.py [test ...]

  "radio"  the models of rig.py / emu/uimodel/board.py: key-ladder and encoder pull-ups on the switched
           3R3V (0 without PWRS), DC + battery pack + USB, PPR by the RZ/A1H rule
  "qemu"   the same board with the defaults of the QEMU machine (rfrig.qemu_like(), written from
           <qemu7300>/qemu-machine/src; each item with file and line):
             key ladders at 1023 with and without PWRS   rz_a1h.c:3404-3407, stm32l0_sub.c:5993
             encoder lines 00 01 00, not gated by PWRS    gpio.c:985 (P8_9 default high), gpio.c:156 (no pull-ups on port 8)
             DC only: BTDET high, BTVIN (AN7) 0           rz_a1h.c:653, 659, 667, 695, 727
             PPR of an output with PBDC = 1               gpio.c:707-720
             FPGA nSTATUS = PWRS and nCONFIG              rz_a1h.c:412-416, 449-470, 2096
             USB: the scripted host leaves the bus-reset state after 10 ms, so the firmware's latched
             copy of the bus speed can stay 0             usb0.c:296-309 (DVSTCTR0.RHST itself is set: 296)
The firmware must give a correct verdict in both, and FAIL only for what is wrong on a radio."""
import json, os, sys, time
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import rig, rfrig
from rig import Session, ROOT, PIN

OUT = os.path.join(ROOT, "out")
TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
def ok(cond, what, bad):
    if not cond: bad.append(what)

def radio(**kw): return Session(flags=3, setup=rfrig.setup, **kw)
def qemu(**kw): return Session(flags=3, setup=rfrig.setup_qemu, **kw)

def rails_clean(s, bad, cycles=1):
    """what `rails` must leave, on every path"""
    b, g = s.board, s.board.gpio
    ok(not b.pwrs_on and b.pwrs_cycles == cycles, "PWRS on %s, cycles %d" % (b.pwrs_on, b.pwrs_cycles), bad)
    ok(g.driven(*PIN["RBT_CFG"]) in (0, None), "nCONFIG left %s" % g.driven(*PIN["RBT_CFG"]), bad)
    ok(not g.get("PIBC", 2) & 0x0008, "PIBC2 bit 3 (nSTATUS) left set", bad)
    ok(b.fpga.conf_done == 0 and not b.fpga.clocks, "FPGA got configuration clocks", bad)
    ok(not b.rfbus.seen("SCTXS", 1) and not b.rfbus.seen("RESL", 1) and not b.tx_seen and not b.rfbus.edges, "tx / RF pins moved", bad)
    bad += s.problems()

@test
def t_rails_radio():
    """radio: ladders 0 -> 1023 and nSTATUS 0 -> 1; FPGA silent: still PASS on the ladders, and the text says so"""
    bad = []; res = {}
    s = radio(); b = s.board
    r = res["plain"] = s.run_test("rails")
    ok(r[0] == "PASS" and "ladders 0 -> 1023" in r[1] and "nSTATUS 0->1" in r[1] and len(r[1]) <= 95, "rails: %s" % (r,), bad)
    ok("rails: nSTATUS off 0, on 1, nCONFIG low again 0, PWRS off again 0" in s.ram_log(), "log line", bad)
    rails_clean(s, bad)
    s = radio(); b = s.board; b.fpga.dead = True
    r = res["fpga_silent"] = s.run_test("rails")
    ok(r[0] == "PASS" and "ladders 0 -> 1023" in r[1] and "nSTATUS stays 0" in r[1], "FPGA silent: %s" % (r,), bad)
    rails_clean(s, bad)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_rails_qemu():
    """qemu: ladders at 1023 without PWRS -> PASS on the FPGA's nSTATUS, text names the ladders; with no effect at all -> FAIL"""
    bad = []; res = {}
    s = qemu(); b = s.board
    r = res["plain"] = s.run_test("rails")
    ok(r[0] == "PASS" and "nSTATUS 0->1" in r[1] and "ladders 1023 with PWRS off too" in r[1] and len(r[1]) <= 95, "rails: %s" % (r,), bad)
    ok("ladders off 1023 1023 1023 1023 on 1023 1023 1023 1023" in s.ram_log(), "log line", bad)
    rails_clean(s, bad)
    r2 = res["again"] = s.run_test("rails"); ok(r2 == r, "second run differs: %s" % (r2,), bad)
    rails_clean(s, bad, cycles=2)
    # nothing shows the rail: ladders unchanged AND the FPGA silent -> that is a failure on a radio
    s = qemu(); b = s.board; b.fpga.dead = True
    r = res["no_effect"] = s.run_test("rails")
    ok(r[0] == "FAIL" and "no effect" in r[1] and "1023 -> 1023" in r[1], "no effect: %s" % (r,), bad)
    rails_clean(s, bad)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_rails_faults():
    """what is wrong on a radio fails in both worlds: key held / no pull-up voltage, nSTATUS high without PWRS, no sign of the rail"""
    bad = []; res = {}
    for name, mk in (("radio", radio), ("qemu", qemu)):
        s = mk(); b = s.board; b.sub.set_keys(1 << 4)
        r = res[name + "_key"] = s.run_test("rails")
        ok(r[0] == "FAIL" and "key is held" in r[1] and len(r[1]) <= 95, "%s, key held: %s" % (name, r), bad)
        rails_clean(s, bad)
        s = mk(); b = s.board; b.stuck[(2, 3)] = 1
        r = res[name + "_nstatus_high"] = s.run_test("rails")
        ok(r[0] == "FAIL" and "nSTATUS" in r[1] and "PWRS off" in r[1], "%s, nSTATUS high: %s" % (name, r), bad)
        rails_clean(s, bad)
        s = mk(sub_dead=True); b = s.board
        r = res[name + "_nosub"] = s.run_test("rails")
        ok(r[0] == "PASS" and "nSTATUS 0->1" in r[1] and "no ladder" in r[1], "%s, sub-CPU dead: %s" % (name, r), bad)
        rails_clean(s, bad)
        s = mk(sub_dead=True); b = s.board; b.fpga.dead = True
        r = res[name + "_nothing"] = s.run_test("rails")
        ok(r[0] == "FAIL" and "no sign of 3R3V" in r[1], "%s, sub-CPU dead and FPGA silent: %s" % (name, r), bad)
        rails_clean(s, bad)
    # radio only: the pull-up voltage missing with PWRS on (ladders stay 0)
    s = radio(); b = s.board
    b.sub.ladder_adc = lambda i: 0
    r = res["radio_no_pullup"] = s.run_test("rails")
    ok(r[0] == "FAIL" and "ladders 0 0 0 0" in r[1], "no pull-up voltage: %s" % (r,), bad)
    rails_clean(s, bad)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_panel():
    """keys / knobs in both worlds; all six encoder lines low fails in both"""
    bad = []; res = {}
    s = radio(); b = s.board
    r = res["radio_keys"] = s.run_test("keys"); ok(r[0] == "PASS" and "1023 1023 1023 1023" in r[1] and "0000" in r[1], "keys: %s" % (r,), bad)
    r = res["radio_knobs"] = s.run_test("knobs"); ok(r[0] == "PASS" and "11 11 11" in r[1], "knobs: %s" % (r,), bad)
    b.enc[:] = [0, 0, 0]
    r = res["radio_knobs_low"] = s.run_test("knobs"); ok(r[0] == "FAIL" and "all six" in r[1], "knobs all low: %s" % (r,), bad)
    bad += s.problems()
    s = qemu(); b = s.board
    r = res["qemu_keys"] = s.run_test("keys"); ok(r[0] == "PASS" and "1023 1023 1023 1023" in r[1] and "0000" in r[1], "keys: %s" % (r,), bad)
    r = res["qemu_knobs"] = s.run_test("knobs"); ok(r[0] == "PASS" and "00 01 00" in r[1] and len(r[1]) <= 95, "knobs: %s" % (r,), bad)
    b.ext[(8, 9)] = lambda: 0
    r = res["qemu_knobs_low"] = s.run_test("knobs"); ok(r[0] == "FAIL" and "all six" in r[1], "knobs all low: %s" % (r,), bad)
    g = s.cmd("run panel"); ok("1 PASS, 1 FAIL" in g, "run panel: %s" % g[-200:], bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_supply():
    """supply: sources shown as present / absent; DC only with BTVIN 0 is a pass (QEMU default); no source at all fails"""
    bad = []; res = {}
    s = radio(); b = s.board
    r = res["radio"] = s.run_test("supply")
    ok(r[0] == "PASS" and "DC present, battery present, USB VBUS present" in r[1] and "BTVIN 890" in r[1] and "no pack" not in r[1], "radio: %s" % (r,), bad)
    bad += s.problems()
    s = qemu(); b = s.board
    r = res["qemu"] = s.run_test("supply")
    ok(r[0] == "PASS" and "DC present, battery absent" in r[1] and "BTVIN 0 (~0 mV, no pack)" in r[1] and " - " not in r[1] and "-," not in r[1], "qemu: %s" % (r,), bad)
    b.pins[(5, 9)] = 0; b.adc.an[7] = 846                          # qom-set /machine/gpio power-mode 1: pack fitted, 7.6 V (rz_a1h.c:653, 727)
    r = res["qemu_pack"] = s.run_test("supply")
    ok(r[0] == "PASS" and "battery present" in r[1] and "BTVIN 846" in r[1], "qemu with a pack: %s" % (r,), bad)
    b.pins[(7, 8)] = 1; b.pins[(5, 9)] = 1; b.ext[(3, 9)] = lambda: 1
    r = res["none"] = s.run_test("supply")
    ok(r[0] == "FAIL" and "no supply source" in r[1], "no source: %s" % (r,), bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_usb_speed():
    """usb: the bus speed is DVSTCTR0.RHST as it reads now, not the copy usb0.c takes only if its poll catches the bus reset"""
    bad = []; res = {}
    s = radio(); m = s.m
    r = res["plain"] = s.run_test("usb")
    ok(r[0] == "PASS" and "full speed" in r[1] and "configured" in r[1] and "speed 0" not in r[1], "usb: %s" % (r,), bad)
    st = s.syms["st"]                                               # struct usb_stat of main/bootloader/core/usb/usb0.c: speed = byte 7, n_reset = word at 16
    ok(m.mem(st + 7, 1)[0] == 2, "model: latched speed %d (this host model lets the poll see the reset)" % m.mem(st + 7, 1)[0], bad)
    m.uc.mem_write(st + 7, b"\x00")                                 # the QEMU case: reset state gone before the poll (usb0.c:296-309)
    r = res["latched_0"] = s.run_test("usb")
    ok(r[0] == "PASS" and "full speed" in r[1] and len(r[1]) <= 95, "usb with the latched copy at 0: %s" % (r,), bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_runall_qemu():
    """`run all` on the QEMU defaults: rails, keys, knobs, supply, usb, rfbus all PASS; nothing transmit-related moves"""
    s = qemu(); bad = []; b = s.board
    t = s.cmd("run all", insns=20_000_000_000)
    res = Session.results(t)
    want = dict(rails="ladders 1023 with PWRS off too", keys="key bitmap 0000", knobs="00 01 00", supply="battery absent", usb="full speed", rfbus="pins n/a")
    for n, sub in want.items():
        ok(res.get(n, ("?", ""))[0] == "PASS" and sub in res.get(n, ("?", ""))[1], "%s: %s" % (n, res.get(n)), bad)
    fails = sorted(n for n, r in res.items() if r[0] == "FAIL")
    ok(fails in ([], ["beep"]), "FAIL in run all: %s" % {n: res[n] for n in fails}, bad)    # beep: needs the fine-time rig of test_dsp.py, as in test_rf.py runall
    ok(all(len(r[1]) <= 95 for r in res.values()), "over-long message", bad)
    # 0.6: test `bands` raises RESL with both DAC selects held high (rfrig flags RESL high without them); it must be low again at the end
    ok(not b.rfbus.seen("SCTXS", 1) and not b.tx_seen and all(type(b.rfbus).rx_dac_word(n, ch, v) for n, ch, v, r in b.rfbus.dac_words) and not b.sub.tx_frames and b.rfbus.relay["HTX"] != 1, "transmit pin / frame", bad)
    ok(b.gpio.driven(*rig.PIN["RESL"]) in (0, None) and res.get("bands", ("?", ""))[0] == "PASS" and "pins n/a" in res.get("bands", ("?", ""))[1], "bands / RESL left high: %s" % (res.get("bands"),), bad)
    bad += s.problems()
    tot = [l for l in t.splitlines() if "done:" in l]
    return dict(passed=not bad, bad=bad, total=tot[-1].strip() if tot else None, picked={n: res.get(n) for n in want})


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
        print("%s diag/%-14s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:1800]))
        sys.stdout.flush()
    print("TOTAL diag-qemu-defaults: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
