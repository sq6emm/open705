#!/usr/bin/env python3
"""Emulation tests of the rf and tx groups of the diagnostic firmware (main/diag/t_rf.c, main/diag/t_tx.c).

    scripts/dk.sh test python3 emu/diag/test_rf.py [test ...]

Same rig and output format as test_diag.py; the models of the RF/PA serial bus and of the sub-CPU's
transmit side are in rfrig.py. What is checked: the result line, what the parts on the bus saw (frames,
strobes, RESL, DAC words), the order and timing of RXS / SCTXS / TXS, the frames the sub-CPU got, the
state everything is left in, and the board policy (Session.problems()).

Two port models are covered (rfrig.ppr()): the RZ/A1H rule ("hw": PPR of an output shows the wire only with
PBDC = 1) and the QEMU machine's default ("qemu", Session(setup=rfrig.setup_qemu): written from
<qemu7300>/qemu-machine/src/gpio.c gpio_ppr() lines 703-720 - PPR of an output with PBDC = 1
returns only what other parts drive onto the pin, so a line driven high reads 0). Tests named *_qemu use
the second one; everything else the first."""
import json, os, struct, sys, time
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import rig, rfrig
from rig import Session, ROOT, PIN

OUT = os.path.join(ROOT, "out")
TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
def ok(cond, what, bad):
    if not cond: bad.append(what)

ARM = "tx-arm I-AM-ON-A-DUMMY-LOAD-OR-EMULATOR"
TXT = ("txreq", "txseq", "txcarrier")
Z5, Z3 = bytes(5), bytes(3)
F_A1, F_A4 = "fba1a1fe", "fba4a4fe"
F_PLL, F_PLL0 = "fc0d03fe", "fc0d00fe"
F_TXON = "fc0204000000001410000001fe"       # stock TX-start frame shape (pin_map.md 6) for 14.100 MHz
F_LED = "fc0206fe"
F_EN, F_EN0 = "fc1a01fe", "fc1a00fe"
F_ZERO = "fc0200000000000000000000fe"
ON_SEQ = [F_A1, F_PLL, F_TXON, F_LED, F_EN]
OFF_SEQ = [F_ZERO, F_EN0, F_PLL0, F_A4]


def new(flags=3, **kw): return Session(flags=flags, setup=rfrig.setup, **kw)
def newf(**kw): return new(fine=True, **kw)     # receive-path tests: 4 us time steps (dsprig.fine_time), a frame takes 0.3 ms instead of 7.7

def armed(flags=3, **kw):
    s = new(flags, **kw)
    s.board.tx_allowed = True
    t = s.cmd(ARM)
    s.cmd("tx chain icom")        # 08M: the stock sequence on ICOM's images is the test path `tx chain icom` (default: own chain only)
    assert "TX ARMED" in t, t
    return s

def subseq(seq, frames):
    """seq occurs in frames in this order (other frames may lie between)"""
    i = 0
    for f in frames:
        if i < len(seq) and f == seq[i]: i += 1
    return i == len(seq)

def hexframes(b): return [f.hex() for f in b.sub.frames]
def txframes(b): return [f.hex() for f in b.sub.tx_frames]

def tx_off(s, bad, sub_frames=True):
    """the state every tx test must leave, on every path"""
    b, g, bus = s.board, s.board.gpio, s.board.rfbus
    ok(g.driven(*PIN["SCTXS"]) in (0, None), "SCTXS left %s" % g.driven(*PIN["SCTXS"]), bad)
    ok(g.driven(*PIN["TRAS"]) in (0, None), "TRAS left %s" % g.driven(*PIN["TRAS"]), bad)
    ok(not bus.seen("TRAS", 1), "TRAS was driven high", bad)
    ok(g.driven(*PIN["RESL"]) in (0, None), "RESL left high", bad)
    ok(g.driven(*PIN["DMSTB"]) is None and g.driven(*PIN["DPSTB"]) is None, "DAC strobes left driven", bad)
    ok(g.driven(*PIN["RXS"]) in (0, None), "RXS left high", bad)
    ok(not any(v for d in bus.dac.values() for v in d.values()), "DAC registers %s" % bus.dac, bad)
    ok(not any(v for n, ch, v, r in bus.dac_words), "non-zero DAC word", bad)
    ok(not b.sub.txs, "sub-CPU TXS left high", bad)
    ok(not b.pwrs_on, "PWRS left on", bad)
    ok(not b.wdt.running(), "watchdog left running", bad)
    if sub_frames:
        c = b.sub.cmd
        ok(b.sub.mode == 2, "sub-CPU left in mode %d" % b.sub.mode, bad)
        ok(not c[0x0B] & 3 and not c[0x0D] & 1 and not any(c[6:0x0B]) and not (len(c) > 0x1A and c[0x1A]),
           "sub-CPU command struct keeps TX state: %s" % bytes(c).hex(), bad)
    ok(s.m.mem(s.syms["tx_running"], 1)[0] == 0 and s.m.mem(s.syms["tx_dirty"], 1)[0] == 0, "tx_running / tx_dirty left set", bad)


# ------------------------------------------------------------------ group rf
@test
def t_rfbus():
    """receive-only patterns with RESL low, idle pattern last, read-back; nothing transmit-related driven"""
    s = new(); bad = []; b = s.board; bus = b.rfbus
    r = s.run_test("rfbus")
    ok(r[0] == "PASS", "rfbus: %s" % (r,), bad)
    for x in ("001d4c4832", "025555", "RESL low", "RXS"): ok(x in r[1], "message lacks %r" % x, bad)
    ok([f for f, resl in bus.rf_frames] == [Z5, rfrig.RF_RX_7MHZ, Z5], "RF frames %s" % [f.hex() for f, x in bus.rf_frames], bad)
    ok([f for f, resl in bus.pa_frames] == [Z3, rfrig.PA_RESET, Z3, Z3], "PA frames %s" % [f.hex() for f, x in bus.pa_frames], bad)
    ok(not any(resl for f, resl in bus.rf_frames + bus.pa_frames) and not bus.seen("RESL", 1), "RESL was raised", bad)
    ok(bus.rf_latch == Z5 and bus.pa_latch == Z3, "latches left %s %s" % (bus.rf_latch.hex(), bus.pa_latch.hex()), bad)
    ok(bus.edges == 3 * 40 + 4 * 24, "%d clock edges" % bus.edges, bad)
    ok(not bus.dac_words and not any(n in ("DMSTB", "DPSTB") and l is not None for t, n, l in bus.log), "DAC strobes touched", bad)
    ok(bus.seen("RXS", 1) and b.gpio.driven(*PIN["RXS"]) in (0, None), "RXS not exercised / left high", bad)
    ok(not bus.seen("VRXS", 1) and not bus.seen("URXS", 1), "VRXS / URXS driven high (no documented pattern)", bad)
    ok(not bus.seen("SCTXS", 1) and not bus.seen("TRAS", 1) and not b.tx_seen, "transmit pin driven: %s" % b.tx_seen, bad)
    ok(not b.sub.tx_frames and F_A1 not in hexframes(b), "transmit frame sent", bad)
    ok(b.pwrs_cycles == 1 and not b.pwrs_on, "PWRS cycles %d on %s" % (b.pwrs_cycles, b.pwrs_on), bad)
    g = s.cmd("run rf"); res = Session.results(g)
    ok(all(res.get(n, ("?",))[0] == "PASS" for n in ("jacks", "plllock", "rfbus", "bands")) and "4 PASS, 0 FAIL, 0 SKIP" in g, "run rf: %s" % res, bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, res=r, group=res)


@test
def t_refv():
    """20261220v78: the reference trim REFV as the product sets it (m_ref.c, main/drivers/refosc.c = stock FUN_2011b394): a PWRS test
    (rfbus) sets P8_14 = PWM1G up once PWRS is on - the stock register order, PWCYR_1 0x1FF, duty 255 (the rig's EEPROM holds no
    plausible calibration block: ICOM's ROM default) - and releases it (pin an input, counter stopped) before PWRS drops; `ref`
    reports it, `ref duty 300` is kept for the next PWRS (RAM); the board's REFV policy (PWM1G only, only with PWRS) holds"""
    s = new(); bad = []; b = s.board; w = b.pwm
    r = s.run_test("rfbus")
    ok(r[0] == "PASS", "rfbus: %s" % (r,), bad)
    offs = [(o, v) for t, o, sz, v in w.log]
    ok(offs[:6] == [(w.PWPR_1, 0), (w.PWCR_1, 0), (w.PWCYR_1, 0x1FF), (w.PWBFR_1G, 255), (w.R06, 0xF7), (w.PWCR_1, 0x08)], "set-up %s" % offs[:8], bad)
    ok(offs[-1:] == [(w.PWCR_1, 0)] and b.gpio.driven(8, 14) is None and not b.pwrs_on, "release: %s pin %s" % (offs[-2:], b.gpio.driven(8, 14)), bad)
    t = s.cmd("ref")
    ok("off (PWRS off" in t and "duty 255/512" in t and "ROM default" in t, "ref: %r" % t[-400:], bad)
    t = s.cmd("ref duty 300")
    ok("bench" in t and "off (PWRS off" in t, "ref duty 300: %r" % t[-300:], bad)
    r = s.run_test("rfbus")
    ok(r[0] == "PASS" and (w.PWBFR_1G, 300) in [(o, v) for t_, o, sz, v in w.log[len(offs):]], "second rfbus with the bench duty: %s %s" % (r, w.log[len(offs):]), bad)
    ok("ref: usage" in s.cmd("ref duty 600"), "ref duty 600 accepted", bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, pwm=offs[:8])


@test
def t_rfbus_broken():
    """a bus line that does not follow its latch -> FAIL naming the line; SCTXS not low -> PWRS refused; no hang, bus left idle"""
    bad = []; res = {}
    for name, port, bit, lvl in (("MDAT", 6, 0, 1), ("MCK", 6, 1, 0), ("RFSTB", 6, 2, 0), ("PASTB", 6, 5, 1), ("RXS", 3, 13, 0)):
        s = new(); b = s.board
        b.stuck[(port, bit)] = lvl
        r = res[name] = s.run_test("rfbus")
        ok(r[0] == "FAIL" and name in r[1], "%s stuck: %s" % (name, r), bad)
        ok(b.rfbus.rf_latch == Z5 and b.rfbus.pa_latch == Z3, "%s: latches not zero" % name, bad)
        ok(all(b.gpio.driven(*PIN[n]) in (0, None) for n in ("MDAT", "MCK", "RFSTB", "PASTB", "RESL", "RXS")), "%s: bus not idle" % name, bad)
        ok(not b.rfbus.seen("RESL", 1) and not b.tx_seen and not b.rfbus.dac_words, "%s: RESL / tx pins" % name, bad)
        bad += s.problems()
    s = new(); b = s.board
    b.stuck[(4, 9)] = 1
    r = res["SCTXS"] = s.run_test("rfbus")
    ok(r[0] == "FAIL" and "PWRS refused" in r[1], "SCTXS high: %s" % (r,), bad)
    ok(not b.rfbus.edges and b.pwrs_cycles == 0, "bus clocked without PWRS", bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, res=res)


def pbdc_left(g):
    """PBDC bits still set on the pins the read-backs use (bus, RXS, SCTXS, the reference outputs of rfb_pin_rb())"""
    use = {2: 0x7000, 3: 0x2002, 4: 0x0200, 6: 0x0027, 11: 0x0001}
    return {n: hex(g.get("PBDC", n) & m) for n, m in use.items() if g.get("PBDC", n) & m}


class _FakeGpio:
    def __init__(self, **r): self.r = r
    def get(self, k, n): return self.r.get(k, 0xFFFF if k == "PM" else 0)
class _FakeBoard:
    def __init__(self, rule, ext=0, stuck=None, **r):
        self.gpio = _FakeGpio(**r); self.ppr_rule = rule; self.stuck = stuck or {}; self._ext = ext
    def external(self, n, bit): return self._ext >> bit & 1


@test
def t_ppr_model():
    """the PPR rule of the rig, bit by bit, against qemu-machine/src/gpio.c gpio_ppr() (lines 707-720)"""
    bad = []
    def rd(rule, ext=0, stuck=None, **r): return rfrig.ppr(_FakeBoard(rule, ext, stuck, **r), 6)
    for rule in ("hw", "qemu"):
        # output, PBDC = 0: the latch, whatever the wire does (gpio.c:713 `~pm & ~pbdc`)
        ok(rd(rule, PM=0xFFFE, P=1) == 1 and rd(rule, PM=0xFFFE, P=0, ext=1) == 0, "%s: output without PBDC is not the latch" % rule, bad)
        ok(rd(rule, PM=0xFFFE, P=1, stuck={(6, 0): 0}) == 1, "%s: a stuck wire is visible without PBDC" % rule, bad)
        # input: the pin with PIBC = 1, the latch with PIBC = 0 (gpio.c:713 `pm & ~pibc`)
        ok(rd(rule, ext=1, PIBC=1) == 1 and rd(rule, ext=1) == 0 and rd(rule, ext=0, P=1) == 1, "%s: input / PIBC" % rule, bad)
        # alternate function: the pin (gpio.c:713 `~pmc &`)
        ok(rd(rule, ext=1, PMC=1) == 1 and rd(rule, ext=0, PMC=1, P=1) == 0, "%s: function pin" % rule, bad)
        # output with PBDC = 1, wire forced: the wire in both rules
        ok(rd(rule, PM=0xFFFE, PBDC=1, P=0, stuck={(6, 0): 1}) == 1, "%s: forced-high wire not seen with PBDC" % rule, bad)
    # output with PBDC = 1, nothing else on the wire: hardware reads what it drives; QEMU reads `ext` (gpio.c:716-719)
    ok(rd("hw", PM=0xFFFE, PBDC=1, P=1) == 1 and rd("hw", PM=0xFFFE, PBDC=1, P=0) == 0, "hw: output with PBDC does not read its own level", bad)
    ok(rd("qemu", PM=0xFFFE, PBDC=1, P=1) == 0 and rd("qemu", PM=0xFFFE, PBDC=1, P=0, ext=1) == 1, "qemu: output with PBDC is not the external level", bad)
    ok(rd("hw", PM=0xFFFE, PBDC=1, P=1, stuck={(6, 0): 0}) == 0, "hw: forced-low wire not seen with PBDC", bad)
    return dict(passed=not bad, bad=bad)


@test
def t_rfbus_readback():
    """how the firmware reads back: PBDC set for exactly the pins it reads, for the time of the read, and cleared again"""
    s = new(); bad = []; b = s.board; g = b.gpio
    n0 = len(g.log)
    r = s.run_test("rfbus")
    ok(r[0] == "PASS" and "edges ok" in r[1], "rfbus: %s" % (r,), bad)
    w = g.log[n0:]
    pb6 = [v for k, n, v in w if k == "PBDC" and n == 6]; pb3 = [v for k, n, v in w if k == "PBDC" and n == 3]
    ok(0x0027 in pb6 and pb6[-1] == 0 and all(v in (0, 0x0027) for v in pb6), "PBDC6 writes %s" % [hex(v) for v in pb6], bad)
    ok(0x2000 in pb3 and pb3[-1] & 0x2000 == 0, "PBDC3 writes %s" % [hex(v) for v in pb3], bad)
    ok(not pbdc_left(g), "PBDC left set: %s" % pbdc_left(g), bad)
    ok(s.m.mem(s.syms["rfb_rb"], 1)[0] == 1, "rfb_rb is 0 on the hardware rule", bad)
    ok("PPR shows no driven output" not in s.ram_log(), "the hardware rule was taken for the emulator one", bad)
    # the reference pins of the probe: one of them stuck low changes nothing (the others answer) ...
    s2 = new(); s2.board.stuck[(2, 12)] = 0
    r2 = s2.run_test("rfbus"); ok(r2[0] == "PASS" and "edges ok" in r2[1], "one reference low: %s" % (r2,), bad)
    # ... and with one reference low a broken bus line is still a failure
    s3 = new(); s3.board.stuck[(2, 12)] = 0; s3.board.stuck[(6, 1)] = 0
    r3 = s3.run_test("rfbus"); ok(r3[0] == "FAIL" and "MCK" in r3[1], "MCK stuck with one reference low: %s" % (r3,), bad)
    bad += s.problems() + s2.problems() + s3.problems()
    return dict(passed=not bad, bad=bad, res=[r, r2, r3])


def qnew(flags=3, **kw): return Session(flags=flags, setup=rfrig.setup_qemu, **kw)

@test
def t_rfbus_qemu():
    """QEMU port model (gpio.c:707-720): rfbus passes on the latches and says so; a line held HIGH from outside still fails"""
    s = qnew(); bad = []; b = s.board; bus = b.rfbus; res = {}
    r = res["plain"] = s.run_test("rfbus")
    ok(r[0] == "PASS" and "pins n/a" in r[1] and "latch ok" in r[1], "rfbus: %s" % (r,), bad)
    for x in ("001d4c4832", "025555", "RESL low", "RXS"): ok(x in r[1], "message lacks %r" % x, bad)
    ok(len(r[1]) <= 95, "message of %d characters (struct tctx holds 95)" % len(r[1]), bad)
    ok([f for f, resl in bus.rf_frames] == [Z5, rfrig.RF_RX_7MHZ, Z5] and [f for f, resl in bus.pa_frames] == [Z3, rfrig.PA_RESET, Z3, Z3], "frames", bad)
    ok(bus.edges == 3 * 40 + 4 * 24 and not bus.seen("RESL", 1) and not b.tx_seen and not bus.dac_words, "edges / RESL / tx pins", bad)
    ok(s.m.mem(s.syms["rfb_rb"], 1)[0] == 0 and "PPR shows no driven output" in s.ram_log(), "the probe did not see the emulator rule", bad)
    ok(not pbdc_left(b.gpio), "PBDC left set: %s" % pbdc_left(b.gpio), bad)
    bad += s.problems()
    # qom-set /machine/gpio pin "6.0=1" (gpio.c:1254): an external high on a line driven low is seen there too
    for name, port, bit in (("MDAT", 6, 0), ("MCK", 6, 1), ("RFSTB", 6, 2), ("PASTB", 6, 5), ("RXS", 3, 13)):
        s = qnew(); b = s.board
        b.stuck[(port, bit)] = 1
        r = res[name] = s.run_test("rfbus")
        ok(r[0] == "FAIL" and name in r[1], "%s held high: %s" % (name, r), bad)
        ok(b.rfbus.rf_latch == Z5 and b.rfbus.pa_latch == Z3 and not b.rfbus.seen("RESL", 1) and not b.tx_seen, "%s: latches / RESL / tx pins" % name, bad)
        ok(all(b.gpio.driven(*PIN[n]) in (0, None) for n in ("MDAT", "MCK", "RFSTB", "PASTB", "RESL", "RXS")), "%s: bus not idle" % name, bad)
        bad += s.problems()
    s = qnew(); b = s.board
    b.stuck[(4, 9)] = 1
    r = res["SCTXS"] = s.run_test("rfbus")
    ok(r[0] == "FAIL" and "PWRS refused" in r[1] and b.pwrs_cycles == 0 and not b.rfbus.edges, "SCTXS high: %s" % (r,), bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_tx_qemu():
    """QEMU port model: the armed tx tests run to the end on the latches (SCTXS / RXS read-backs), the result says so, same pin order and un-key"""
    s = Session(flags=3, setup=rfrig.setup_qemu); bad = []; b = s.board; bus = b.rfbus
    b.tx_allowed = True
    assert "TX ARMED" in s.cmd(ARM)
    s.cmd("tx chain icom")        # 08M: the stock sequence on ICOM's images is the test path `tx chain icom` (default: own chain only)
    r = s.run_test("txseq")
    ok(r[0] == "PASS" and "latch; pin n/a" in r[1] and "not documented" in r[1] and "TRAS" in r[1] and len(r[1]) <= 95, "txseq: %s" % (r,), bad)
    seq = [(n, l) for t, n, l in bus.log if n in ("RXS", "SCTXS", "TXS", "TRAS") and l is not None]
    ok(seq[-6:] == [("RXS", 1), ("RXS", 0), ("SCTXS", 1), ("RXS", 1), ("SCTXS", 0), ("RXS", 0)], "pin order %s" % seq, bad)
    tx_off(s, bad)
    ok(not pbdc_left(b.gpio), "PBDC left set: %s" % pbdc_left(b.gpio), bad)
    r3 = s.run_test("txreq"); ok(r3[0] == "PASS", "txreq: %s" % (r3,), bad)
    tx_off(s, bad)
    bad += s.problems()
    s = Session(flags=3, setup=rfrig.setup_qemu); b = s.board; b.tx_allowed = True
    assert "TX ARMED" in s.cmd(ARM)
    s.cmd("tx chain icom")        # 08M: the stock sequence on ICOM's images is the test path `tx chain icom` (default: own chain only)
    r2 = s.run_test("txcarrier")
    ok(r2[0] == "PASS" and "not documented: stopped after step" in r2[1], "txcarrier: %s" % (r2,), bad)
    carrier_checks(s, bad, 0.025)
    tx_off(s, bad)
    bad += s.problems()
    # SCTXS held high from outside while this image drives it low: seen on the pin in this model too
    s = Session(flags=3, setup=rfrig.setup_qemu); b = s.board; b.tx_allowed = True
    assert "TX ARMED" in s.cmd(ARM)
    s.cmd("tx chain icom")        # 08M: the stock sequence on ICOM's images is the test path `tx chain icom` (default: own chain only)
    b.stuck[(4, 9)] = 1
    r4 = s.run_test("txreq")
    ok(r4[0] == "FAIL" and b.pwrs_cycles == 0 and not b.sub.tx_frames, "txreq with SCTXS held high: %s" % (r4,), bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, res=[r, r2, r3, r4])


# ------------------------------------------------------------------ group tx, unarmed
@test
def t_tx_unarmed():
    """without the arm phrase: every tx test and the group are refused, nothing is sent or driven"""
    s = new(); bad = []; b = s.board; out = {}
    for line in ["run tx"] + ["run " + n for n in TXT]:
        t = out[line] = s.cmd(line)
        ok("refused" in t and "tx-arm" in t and "PASS" not in t, "%s: %r" % (line, t[-200:]), bad)
    for line in ("tx-arm", "tx-arm yes", "tx-arm i-am-on-a-dummy-load-or-emulator", ARM + "X"):
        t = s.cmd(line)
        ok("refused" in t and "TX ARMED" not in t, "%s accepted: %r" % (line, t[-200:]), bad)
    ok(s.u32("tx_armed") == 0, "tx_armed set", bad)
    t = s.cmd("run txcarrier"); ok("refused" in t, "after wrong phrases: %r" % t[-200:], bad)
    t = s.cmd("list")
    for n in TXT: ok(any(n in l and "[tx: needs tx-arm]" in l and " tx " in l for l in t.splitlines()), "list: %s" % n, bad)
    ok(not b.sub.tx_frames and F_A1 not in hexframes(b) and set(hexframes(b)) <= {F_A4, "fc00003cfe"}, "frames %s" % hexframes(b), bad)
    ok(not b.rfbus.log and not b.rfbus.edges and not b.tx_seen and b.pwrs_cycles == 0, "pins moved: %s" % b.rfbus.log[:6], bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad)


@test
def t_runall():
    """`run all` (quick flags) runs rfbus and none of the tx tests"""
    s = newf(); bad = []; b = s.board     # fine time: run all contains `beep`, which counts the edges of the 48 kHz word clock (coarse steps alias it: FRM 11.8 kHz)
    t = s.cmd("run all", insns=20_000_000_000)
    res = Session.results(t)
    ok(res.get("rfbus", ("?",))[0] == "PASS", "rfbus in run all: %s" % (res.get("rfbus"),), bad)
    ok(not any(n in res for n in TXT), "tx test ran: %s" % [n for n in TXT if n in res], bad)
    ok(not any(n in t for n in TXT), "tx test named in the run", bad)
    ok(not [n for n, r in res.items() if r[0] == "FAIL"], "tests that FAIL in run all: %s" % [(n, r[1][:90]) for n, r in res.items() if r[0] == "FAIL"], bad)
    rep = s.cmd("report")
    for n in TXT: ok(any(n in l and "not run (group tx)" in l for l in rep.splitlines()), "report: %s" % n, bad)
    # the receiver tests (group dsp) tune through ICOM's operate mode since 2026-12-07 (FB A1, FC 0D, frequency frames): allowed only
    # with the TX bit 0 in every frequency frame and the sub-CPU back in mode 2 at the end; no frame the model counts as a transmit frame
    fq = [f for f in b.sub.frames if len(f) == 13 and f[:2] == b"\xfc\x02"]
    ok(not b.sub.tx_frames and fq and all(f[11] == 0 for f in fq) and b.sub.mode == 2,
       "transmit frame sent: tx_frames %s, %d frequency frames, TX byte %s, sub mode %d" % (txframes(b), len(fq), sorted(set(f[11] for f in fq)), b.sub.mode), bad)
    # 0.6: test `bands` raises RESL (chain outputs on) with both DAC selects held high - the board model flags RESL high without them
    ok(not b.rfbus.seen("SCTXS", 1) and not b.tx_seen and all(rfrig.rx_dac_word(n, ch, v) for n, ch, v, r in b.rfbus.dac_words) and b.rfbus.relay["HTX"] != 1, "transmit pin driven", bad)   # (test `bands`: the receive D/A words of IC131 only)
    ok(b.gpio.driven(*PIN["RESL"]) in (0, None) and b.gpio.driven(*PIN["DMSTB"]) is None and b.rfbus.rf_latch == Z5 and b.rfbus.pa_latch == Z3, "receive path left on after run all", bad)
    bad += s.problems()
    tot = [l for l in t.splitlines() if "done:" in l]
    return dict(passed=not bad, bad=bad, total=tot[-1].strip() if tot else None, n=len(res))


# ------------------------------------------------------------------ group tx, armed
@test
def t_txreq():
    """TX request frames to the sub-CPU with SCTXS low: frames in order, no TXS, un-key frames, mode 2"""
    s = armed(); bad = []; b = s.board; bus = b.rfbus
    r = s.run_test("txreq")
    ok(r[0] == "PASS" and "not documented" in r[1], "txreq: %s" % (r,), bad)
    fr = txframes(b)
    ok(subseq(ON_SEQ + OFF_SEQ, fr), "frames %s" % fr, bad)
    ok(fr.count(F_A1) == 1 and fr[-1] == "fc00003cfe", "A1 count / last frame: %s" % fr[-3:], bad)
    ok(any(e == "sub-CPU mode 0" for t, e in b.events), "model never saw mode 0", bad)
    ok(not bus.seen("TXS", 1) and not bus.seen("SCTXS", 1) and not b.tx_seen, "TXS / SCTXS rose: %s" % bus.log, bad)
    ok(not bus.seen("RESL", 1) and not bus.dac_words and not bus.edges, "RF bus touched", bad)
    ok(b.sub.backlight == 60, "backlight %d" % b.sub.backlight, bad)
    tx_off(s, bad)
    r2 = s.run_test("subid"); ok(r2[0] == "PASS", "subid afterwards: %s" % (r2,), bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, res=r, frames=fr)


@test
def t_txseq():
    """T/R pins in the stock order: RXS low, >= 3.5 ms, SCTXS high (read back on the pin), back; sub-CPU in mode 2 -> no TXS"""
    s = armed(); bad = []; b = s.board; bus = b.rfbus
    r = s.run_test("txseq")
    ok(r[0] == "PASS" and "not documented" in r[1] and "TRAS" in r[1], "txseq: %s" % (r,), bad)
    seq = [(n, l) for t, n, l in bus.log if n in ("RXS", "SCTXS", "TXS", "TRAS") and l is not None]
    ok(seq == [("RXS", 0), ("SCTXS", 0), ("TRAS", 0), ("RXS", 1), ("RXS", 0), ("SCTXS", 1), ("RXS", 1), ("SCTXS", 0), ("RXS", 0)]
       or seq[3:] == [("RXS", 1), ("RXS", 0), ("SCTXS", 1), ("RXS", 1), ("SCTXS", 0), ("RXS", 0)], "pin order %s" % seq, bad)
    if bus.times("SCTXS", 1):
        t_rx0 = [t for t in bus.times("RXS", 0) if t < bus.times("SCTXS", 1)[0]][-1]
        gap = bus.times("SCTXS", 1)[0] - t_rx0
        held = [t for t in bus.times("SCTXS", 0) if t > bus.times("SCTXS", 1)[0]][0] - bus.times("SCTXS", 1)[0]
        ok(0.0035 <= gap < 0.006, "RXS low -> SCTXS high %.4f s" % gap, bad)
        ok(0.009 <= held < 0.05, "SCTXS high for %.4f s (quick: 10 ms)" % held, bad)
    else: gap = held = None
    ok(b.tx_seen == {"SCTXS"}, "tx_seen %s" % b.tx_seen, bad)
    ok(not bus.seen("TXS", 1) and F_A1 not in txframes(b) and b.sub.mode == 2, "sub-CPU keyed / mode 0", bad)
    ok(not bus.seen("RESL", 1) and not bus.dac_words, "RESL / DAC", bad)
    tx_off(s, bad)
    # disarm: refused again, nothing moves
    n_log = len(bus.log)
    t = s.cmd("tx-disarm"); ok("tx disarmed" in t and s.u32("tx_armed") == 0, "tx-disarm: %r" % t[-100:], bad)
    for line in ["run tx"] + ["run " + n for n in TXT]:
        t = s.cmd(line); ok("refused" in t and "PASS" not in t, "after disarm %s: %r" % (line, t[-150:]), bad)
    ok(len(bus.log) == n_log, "pins moved after tx-disarm", bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, res=r, gap=gap, held=held)


def carrier_checks(s, bad, hold_min):
    b, bus = s.board, s.board.rfbus
    fr = txframes(b)
    ok(subseq(ON_SEQ + OFF_SEQ, fr), "frames %s" % fr, bad)
    on, off = bus.times("TXS", 1), bus.times("TXS", 0)
    ok(len(on) == 1 and len(off) == 1 and off[0] - on[0] >= hold_min, "TXS on %s off %s" % (on, off), bad)
    ok(b.tx_seen == {"SCTXS", "DMSTB", "DPSTB"}, "tx_seen %s" % b.tx_seen, bad)
    words = bus.dac_words
    want = sorted((n, ch) for n in ("DMSTB", "DPSTB") for ch in range(1, 9))
    ok(len(words) == 32 and sorted((n, ch) for n, ch, v, r in words[:16]) == want and sorted((n, ch) for n, ch, v, r in words[16:]) == want
       and all(r == 1 and v == 0 for n, ch, v, r in words), "DAC words (16 at key-up, 16 at un-key, all 0, RESL high): %s" % words[:34], bad)
    ok(all(f in (Z5, Z3) for f, r in bus.rf_frames + bus.pa_frames), "non-zero RF/PA frame", bad)
    if on:
        hi = bus.times("RESL", 1); lo = [t for t in bus.times("RESL", 0) if hi and t > hi[0]]
        ok(len(hi) == 1 and lo and hi[0] < on[0] and lo[0] > off[0], "RESL high %s low %s around TXS %s %s" % (hi, lo, on, off), bad)
        sc = bus.times("SCTXS", 1)
        ok(len(sc) == 1 and abs(sc[0] - on[0]) < 1e-4, "TXS did not follow SCTXS: %s %s" % (sc, on), bad)
    return fr


@test
def t_txcarrier():
    """the documented part of the stock key-up: DACs zeroed, TX request, T/R pins -> TXS for the hold time, un-key"""
    s = armed(); bad = []; b = s.board
    r = s.run_test("txcarrier")
    ok(r[0] == "PASS" and "not documented: stopped after step" in r[1], "txcarrier: %s" % (r,), bad)
    fr = carrier_checks(s, bad, 0.025)
    tx_off(s, bad)
    g = s.cmd("run tx"); res = Session.results(g)
    ok(all(res.get(n, ("?",))[0] == "PASS" for n in TXT) and "3 PASS, 0 FAIL, 1 SKIP" in g, "run tx: %s" % res, bad)
    ok(res.get("txgate", ("?",))[0] == "SKIP" and "open diagnostic firmware" in res["txgate"][1], "txgate on ICOM's sub-CPU firmware (needs the open one): %s" % (res.get("txgate"),), bad)
    tx_off(s, bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, res=r, group=res, frames=fr, log=[x for x in b.rfbus.log if x[1] in ("TXS", "SCTXS", "RESL")][:12])


@test
def t_tx_abort():
    """Ctrl-C while keyed (normal speed, 300 ms hold): FAIL, and the whole un-key sequence ran"""
    s = armed(flags=1); bad = []; b = s.board; bus = b.rfbus
    t = s.cmd("run txcarrier", keys=("txcarrier: keyed", b"\x03"))
    r = Session.results(t).get("txcarrier", (None, t[-300:]))
    ok(r[0] == "FAIL" and "abort" in r[1], "txcarrier with Ctrl-C: %s" % (r,), bad)
    on, off = bus.times("TXS", 1), bus.times("TXS", 0)
    ok(len(on) == 1 and len(off) == 1 and off[0] - on[0] < 0.25, "TXS on %s off %s (the hold is 0.3 s)" % (on, off), bad)
    ok(subseq(ON_SEQ + OFF_SEQ, txframes(b)), "frames %s" % txframes(b), bad)
    tx_off(s, bad)
    r2 = s.run_test("txseq"); ok(r2[0] == "PASS", "txseq afterwards: %s" % (r2,), bad)
    tx_off(s, bad)
    # the same test left alone, at normal speed: the full 300 ms
    n0 = len(bus.log)
    r3 = s.run_test("txcarrier")
    ok(r3[0] == "PASS" and r3[1].endswith("(RF/PA/DSP)"), "txcarrier at normal speed: %s" % (r3,), bad)
    on2 = [t for t, n, l in bus.log[n0:] if n == "TXS" and l == 1]; off2 = [t for t, n, l in bus.log[n0:] if n == "TXS" and l == 0]
    ok(len(on2) == 1 and len(off2) == 1 and 0.299 <= off2[0] - on2[0] < 0.32, "TXS on %s off %s" % (on2, off2), bad)
    tx_off(s, bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, res=r, txs_abort_s=round(off[0] - on[0], 4) if on and off else None, normal=r3,
                txs_normal_s=round(off2[0] - on2[0], 4) if on2 and off2 else None)


@test
def t_tx_fail():
    """PA thermistor out of the stock window -> FAIL before anything is sent; sub-CPU dead -> SKIP; sub-CPU dying while keyed -> FAIL, pins off"""
    bad = []; res = {}
    s = armed(); b = s.board
    b.sub.thml = 0
    r = res["thml"] = s.run_test("txcarrier")
    ok(r[0] == "FAIL" and "THML" in r[1], "THML 0: %s" % (r,), bad)
    ok(F_A1 not in txframes(b) and not b.rfbus.seen("SCTXS", 1) and not b.rfbus.seen("RESL", 1), "keyed with a thermistor fault", bad)
    tx_off(s, bad); bad += s.problems()

    s = armed(sub_dead=True); b = s.board
    for n in TXT:
        r = res["dead-" + n] = s.run_test(n)
        ok(r[0] == "SKIP" and "sub-CPU" in r[1], "%s with a dead sub-CPU: %s" % (n, r), bad)
    ok(not b.rfbus.seen("SCTXS", 1) and not b.rfbus.seen("RESL", 1) and not b.tx_seen, "pins driven with a dead sub-CPU", bad)
    tx_off(s, bad, sub_frames=False); bad += s.problems()

    s = armed(); b = s.board
    b.on_txs.append(lambda: setattr(b.sub, "dead", True))
    r = res["dies"] = s.run_test("txcarrier")
    ok(r[0] == "FAIL" and "un-key" in r[1], "sub-CPU dies while keyed: %s" % (r,), bad)
    ok(b.rfbus.seen("SCTXS", 1), "never keyed", bad)
    tx_off(s, bad, sub_frames=False)
    r = res["after"] = s.run_test("txseq")
    ok(r[0] in ("SKIP", "FAIL"), "txseq with the sub-CPU still dead: %s" % (r,), bad)
    tx_off(s, bad, sub_frames=False)
    bad += [x for x in s.problems()]
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_tx_fault():
    """CPU fault (undefined instruction) while keyed: caught, tx_all_off() ran (t_tx.c catches the fault itself), runner goes on"""
    s = armed(); bad = []; b = s.board; bus = b.rfbus
    a = s.syms["tx_hold_poll"]
    s.m.uc.mem_write(a, struct.pack("<I", 0xE7F000F0))
    r = s.run_test("txcarrier")
    ok(r[0] == "FAIL" and "fault: undef" in r[1], "txcarrier with a fault: %s" % (r,), bad)
    on, off = bus.times("TXS", 1), bus.times("TXS", 0)
    ok(len(on) == 1 and len(off) == 1, "TXS on %s off %s" % (on, off), bad)
    ok(subseq(ON_SEQ + OFF_SEQ, txframes(b)), "frames %s" % txframes(b), bad)
    tx_off(s, bad)
    ok(s.u32("panic_count") == 1, "panic_count %d" % s.u32("panic_count"), bad)
    r2 = s.run_test("subid"); ok(r2[0] == "PASS", "subid afterwards: %s" % (r2,), bad)
    r3 = s.run_test("rfbus"); ok(r3[0] == "PASS", "rfbus afterwards: %s" % (r3,), bad)
    tx_off(s, bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, res=r, after=[r2, r3], txs_high_s=round(off[0] - on[0], 4) if on and off else None)


# ------------------------------------------------------------------ receive path (0.6): main/diag/rf_path.c
# Reference = the stock firmware's own routines, executed (stockrf.py); expected RXS / VRXS / URXS from
# the stock band table parsed here (byte +9 bit 1 / bit 0, FUN_2012269c); decoded text = rfrig.filters(),
# the port of the QEMU machine's decoder. Nothing below reads a table of main/diag/rf_path.c.
import re, stockrf
NROWS = stockrf.ROWS
_tab = None
def stock_table():
    global _tab
    if _tab is None: _tab = stockrf.table()
    return _tab

def pulses(events):
    """[(t_s, kind, bytes)] -> coil pulses [(coil, t_on, t_off)] in the order they start, as the PA chain outputs drive them"""
    on = {}; out = []
    for t, k, f in events:
        if k != "pa": continue
        now = rfrig.coils_of(f)
        for n in sorted(now - set(on)): on[n] = t
        for n in sorted(set(on) - now): out.append((n, on.pop(n), t))
    assert not on, "coil left energised: %s" % on
    return sorted(out, key=lambda x: (x[1], x[0]))

def stock_events(s, n0=0, t0=None):
    ev = [(t * stockrf.TICK_S, k, v) for t, k, v in s.events[n0:] if k in ("rf", "pa")]
    return ev

def cmp_seq(name, got, want, bad, slack=0.0025):
    """got / want: [(t, kind, bytes)]. Same frames in the same order; every coil pulse at least as long as
    stock's and at most `slack` longer; the distance of every pulse start from the first one likewise."""
    ok([(k, f.hex()) for t, k, f in got] == [(k, f.hex()) for t, k, f in want],
       "%s: frames %s, stock %s" % (name, [(k, f.hex()) for t, k, f in got], [(k, f.hex()) for t, k, f in want]), bad)
    try: pg, pw = pulses(got), pulses(want)
    except AssertionError as e: bad.append("%s: %s" % (name, e)); return []
    ok([p[0] for p in pg] == [p[0] for p in pw], "%s: coils %s, stock %s" % (name, [p[0] for p in pg], [p[0] for p in pw]), bad)
    ga = gb = None; enda = endb = -1.0                 # a group = pulses that overlap; starts are compared inside a group
    for (n, a0, a1), (m, b0, b1) in zip(pg, pw):
        da, db = a1 - a0, b1 - b0
        ok(db - 1e-6 <= da <= db + slack, "%s: coil %s pulse %.2f ms, stock %.2f ms" % (name, n, da * 1e3, db * 1e3), bad)
        if b0 >= endb: ga, gb = a0, b0
        ok(a0 >= enda or b0 < endb, "%s: coil %s overlaps the previous group, stock's does not" % (name, n), bad)
        enda, endb = max(enda, a1), max(endb, b1)
        oa, ob = a0 - ga, b0 - gb
        ok(ob - 1e-6 <= oa <= ob + slack, "%s: coil %s starts %.2f ms after its group's first, stock %.2f ms" % (name, n, oa * 1e3, ob * 1e3), bad)
    return [(n, round((a1 - a0) * 1e3, 2)) for n, a0, a1 in pg]

def bus_events(bus, n0=0): return [(t, k, f) for t, k, f, resl in bus.frames[n0:]]

def rx_pins(b): return tuple(1 if b.gpio.driven(*PIN[n]) == 1 else 0 for n in ("RXS", "VRXS", "URXS"))
def want_pins(row):
    r = stock_table()[row][1]
    return (1, 1 if r[9] & 2 else 0, 1 if r[9] & 1 else 0)

def path_on(s, bad, what):
    """the state the receive path holds: outputs enabled, DAC selects inactive, rails on, nothing of the transmitter"""
    b, g, bus = s.board, s.board.gpio, s.board.rfbus
    ok(g.driven(*PIN["RESL"]) == 1, "%s: RESL not high" % what, bad)
    ok(g.driven(*PIN["DMSTB"]) == 1 and g.driven(*PIN["DPSTB"]) == 1, "%s: DAC selects not held high" % what, bad)
    ok(b.pwrs_on and b.wdt.running(), "%s: PWRS / watchdog guard not on" % what, bad)
    ok(not bus.coil_on, "%s: coil left energised %s" % (what, bus.coil_on), bad)
    no_tx(s, bad, what)

def no_tx(s, bad, what):
    b, bus = s.board, s.board.rfbus
    rx_dac_ok(bus, bad, what)                       # (0.6+: IC131 set-up, zeros, VUT1V / VUT2V / TRAPV only)
    ok(not bus.seen("SCTXS", 1) and not bus.seen("TRAS", 1) and not b.tx_seen, "%s: transmit pin driven %s" % (what, b.tx_seen), bad)
    ok(not b.sub.tx_frames and not b.sub.txs, "%s: transmit frame / TXS" % what, bad)
    ok(bus.relay["HTX"] != 1, "%s: HTX relay set" % what, bad)
    ok(not any(resl and k == "rf" and (f[4] & 0x80 or f[2] & 0x80) for t, k, f, resl in bus.frames), "%s: TXIFS / HFTXFS sent" % what, bad)

def path_off(s, bad, what):
    b, g, bus = s.board, s.board.gpio, s.board.rfbus
    ok(bus.rf_latch == Z5 and bus.pa_latch == Z3, "%s: latches %s %s" % (what, bus.rf_latch.hex(), bus.pa_latch.hex()), bad)
    ok(all(g.driven(*PIN[n]) in (0, None) for n in ("MDAT", "MCK", "RFSTB", "PASTB", "RESL", "RXS", "VRXS", "URXS")), "%s: bus / RESL / RXS not idle" % what, bad)
    ok(g.driven(*PIN["DMSTB"]) is None and g.driven(*PIN["DPSTB"]) is None, "%s: DAC selects left driven" % what, bad)
    ok(not b.pwrs_on and not b.wdt.running(), "%s: PWRS / watchdog left on" % what, bad)
    ok(not bus.coil_on, "%s: coil left energised" % what, bad)
    ok(not pbdc_left(g), "%s: PBDC left %s" % (what, pbdc_left(g)), bad)
    no_tx(s, bad, what)

def parse(text):
    """the lines `band` / `rfpath` print -> dict"""
    d = {}
    m = re.search(r"RF ((?:[0-9a-f]{2} ?){5}) PA ((?:[0-9a-f]{2} ?){3})", text)
    if m: d["rf"] = bytes.fromhex(m.group(1)); d["pa"] = bytes.fromhex(m.group(2))
    m = re.search(r"RXS (\d) VRXS (\d) URXS (\d)", text)
    if m: d["pins"] = tuple(int(x) for x in m.groups())
    m = re.search(r"RESL (\d)", text)
    if m: d["resl"] = int(m.group(1))
    m = re.search(r"band row (\d+)", text)
    if m: d["row"] = int(m.group(1))
    m = re.search(r"(RX-BPF: .*)", text)
    if m: d["filters"] = m.group(1).rstrip("\r\n")
    return d


@test
def t_band_rows():
    """`rfoff` + `band <n>` for all 29 rows: from idle the frames, their order and the relay pulses equal what stock sends from power-on
    for that row; RXS / VRXS / URXS as stock; decoded line = the QEMU decoder's text for what the chain holds"""
    s = newf(); bad = []; b = s.board; bus = b.rfbus; out = {}
    for row in range(NROWS):
        ref = stockrf.StockRf(); ref.power_on(); ref.select(row); ref.run(160)
        n0 = len(bus.frames)
        t = s.cmd("band %d" % row); d = parse(t)
        got = bus_events(bus, n0)
        ok([(k, f.hex(), resl) for tt, k, f, resl in bus.frames[n0:n0 + 2]] == [("rf", "00" * 5, 0), ("pa", "00" * 3, 0)], "row %d: first two frames not zero with RESL low" % row, bad)
        ok(all(resl for tt, k, f, resl in bus.frames[n0 + 2:]), "row %d: frame with RESL low after the outputs were enabled" % row, bad)
        pl = cmp_seq("row %d" % row, got, stock_events(ref), bad)
        rf_ref, pa0_ref = ref.frame_now()
        ok(bus.rf_out() == rf_ref and bus.pa_out() == bytes([pa0_ref, 0, 0]), "row %d: chain holds %s %s, stock %s %02x0000" % (row, bus.rf_out().hex(), bus.pa_out().hex(), rf_ref.hex(), pa0_ref), bad)
        ok(d.get("rf") == rf_ref and d.get("pa") == bytes([pa0_ref, 0, 0]) and d.get("row") == row and d.get("resl") == 1, "row %d: printed %s" % (row, d), bad)
        ok(rx_pins(b) == want_pins(row) and d.get("pins") == want_pins(row), "row %d: RXS/VRXS/URXS %s printed %s, stock %s" % (row, rx_pins(b), d.get("pins"), want_pins(row)), bad)
        ok(d.get("filters") == bus.filters(), "row %d: printed %r, decoder %r" % (row, d.get("filters"), bus.filters()), bad)
        lp = stock_table()[row][1][8]
        ok(bus.lpf_set() == ({lp.bit_length()} if lp else set()), "row %d: relays %s, table byte +8 = %02x" % (row, bus.relay, lp), bad)
        ok(bus.relay["HF_VU"] == (1 if stock_table()[row][1][9] & 0x10 else 0), "row %d: HF_VU relay %s" % (row, bus.relay["HF_VU"]), bad)
        path_on(s, bad, "row %d" % row)
        out[row] = dict(rf=bus.rf_out().hex(), pa=bus.pa_out().hex(), pins=rx_pins(b), filters=bus.filters(), pulses=pl)
        t = s.cmd("rfoff")
        path_off(s, bad, "row %d rfoff" % row)
    ok(b.pwrs_cycles == NROWS, "PWRS cycles %d" % b.pwrs_cycles, bad)
    bad += s.problems()
    json.dump(out, open(os.path.join(OUT, "rf_path_rows.json"), "w"), indent=1)
    return dict(passed=not bad, bad=bad[:8], rows=len(out), row6=out.get(6))


@test
def t_band_change():
    """band after band without rfoff: only the changed frames are sent, old relay reset, 4 ms, new relay set, coil lengths as stock"""
    order = (6, 7, 6, 5, 0, 24, 25, 28, 26, 27, 20, 21, 6)
    s = newf(); bad = []; b = s.board; bus = b.rfbus; res = {}
    ref = stockrf.StockRf(); ref.power_on()
    for i, row in enumerate(order):
        r0 = len(ref.events); ref.select(row); ref.run(160)
        n0 = len(bus.frames)
        d = parse(s.cmd("band %d" % row))
        got = bus_events(bus, n0)
        want = stock_events(ref, r0)
        if i == 0: got = got[4:]                                 # the power-on part (4 frames) is covered by band_rows
        res["%d>%d" % (order[i - 1] if i else -1, row)] = cmp_seq("-> %d" % row, got, want, bad)
        rf_ref, pa0_ref = ref.frame_now()
        ok(bus.rf_out() == rf_ref and bus.pa_out() == bytes([pa0_ref, 0, 0]), "-> %d: chain holds %s %s" % (row, bus.rf_out().hex(), bus.pa_out().hex()), bad)
        ok(rx_pins(b) == want_pins(row), "-> %d: RXS/VRXS/URXS %s" % (row, rx_pins(b)), bad)
        ok(d.get("filters") == bus.filters(), "-> %d: printed %r, decoder %r" % (row, d.get("filters"), bus.filters()), bad)
        path_on(s, bad, "-> %d" % row)
    ok(b.pwrs_cycles == 1, "PWRS cycles %d" % b.pwrs_cycles, bad)
    s.cmd("rfoff"); path_off(s, bad, "rfoff")
    bad += s.problems()
    return dict(passed=not bad, bad=bad[:8], res=res)


@test
def t_band_freq():
    """`band <MHz>`: the row is the stock table's row for that frequency (largest lower edge <= f); `band <n>` = row n; out-of-table values still select a row"""
    s = newf(); bad = []; res = {}
    tab = stock_table()
    def row_of(hz): return max(i for i in range(NROWS) if tab[i][0] <= hz or i == 0)
    cases = ["0.03", "0.5", "1.6", "1.999999", "3.5", "5.3", "6.9", "7.074", "7.3", "7.300001", "10.1", "14.2", "14.35", "14.350001", "18.1", "21.2", "24.9",
             "28.5", "29.7", "35.0", "50.1", "70.2", "74.8", "100.0", "118.0", "145.5", "199.0", "433.5", "469.999", "0.001", "500.0", "300.0"]
    for c in cases:
        hz = int(round(float(c) * 1e6))
        d = parse(s.cmd("band " + c)); res[c] = d.get("row")
        ok(d.get("row") == row_of(hz), "band %s -> row %s, stock table says %d" % (c, d.get("row"), row_of(hz)), bad)
    for n in (0, 7, 28):
        d = parse(s.cmd("band %d" % n))
        ok(d.get("row") == n, "band %d -> row %s" % (n, d.get("row")), bad)
    t = s.cmd("band")
    ok("usage" in t, "band without argument: %r" % t[-200:], bad)
    t = s.cmd("band x")
    ok("usage" in t, "band x: %r" % t[-200:], bad)
    s.cmd("rfoff"); path_off(s, bad, "rfoff")
    bad += s.problems()
    return dict(passed=not bad, bad=bad[:8], res=res)


@test
def t_preamp_att():
    """`preamp off|1|2`, `att on|off` on HF, 50 MHz, VHF and UHF rows: the frames equal stock's for that setting (FUN_2011f78c / FUN_2011b1a4)"""
    s = newf(); bad = []; b = s.board; bus = b.rfbus; res = {}
    for row in (6, 0, 24, 26, 28):
        s.cmd("band %d" % row)
        for pre, att in ((1, 0), (2, 0), (2, 1), (0, 1), (1, 1), (0, 0)):
            ref = stockrf.StockRf(); ref.select(row, pre, att); rf_ref, pa0_ref = ref.frame_now()
            s.cmd("preamp %s" % ("off" if not pre else pre)); t = s.cmd("att %s" % ("on" if att else "off")); d = parse(t)
            ok(bus.rf_out() == rf_ref and bus.pa_out() == bytes([pa0_ref, 0, 0]),
               "row %d preamp %d att %d: chain %s %s, stock %s %02x0000" % (row, pre, att, bus.rf_out().hex(), bus.pa_out().hex(), rf_ref.hex(), pa0_ref), bad)
            ok(d.get("filters") == bus.filters(), "row %d preamp %d att %d: printed %r, decoder %r" % (row, pre, att, d.get("filters"), bus.filters()), bad)
            want = ("off" if not pre else "ON VPRES" if row == 26 else "ON UPRES") if row >= 25 else ("off", "ON P1", "ON P2")[pre]
            ok((" | preamp: %s | HF ATT: " % want) in (d.get("filters") or ""), "row %d preamp %d: text %r, expected preamp: %s" % (row, pre, d.get("filters"), want), bad)
            res["%d/%d/%d" % (row, pre, att)] = bus.rf_out().hex() + " " + bus.pa_out().hex()
        path_on(s, bad, "row %d" % row)
    s.cmd("preamp 1"); s.cmd("att on")
    d = parse(s.cmd("band 6"))
    ok(d.get("rf") == bytes.fromhex("001d4c4832"), "band after preamp / att does not start from pre-amplifier and attenuator off: %s" % d, bad)
    ok(not [c for c in bus.coils if c[0].startswith("HTX")] or all(c[0] == "HTXRS" for c in bus.coils if c[0].startswith("HTX")), "HTX set coil", bad)
    for bogus in ("preamp 3", "preamp", "att", "att maybe"):
        ok("usage" in s.cmd(bogus), "%s: no usage line" % bogus, bad)
    s.cmd("rfoff"); path_off(s, bad, "rfoff")
    bad += s.problems()
    return dict(passed=not bad, bad=bad[:8], res=res)

# Stock receive D/A words of the PA unit's IC131 (QEMU log of the stock firmware 705E 1.40, <qemu7300>/bias_q.log,
# lines "PA D/A (IC131) DAn = v" while in receive): DA3 VUT1V / DA4 VUT2V = the two varactor voltages of the V/UHF tuned
# band-pass filter, DA5 TRAPV = the IF trap (25-30 / 50-75 MHz). Nothing here reads a table of the firmware under test.
STOCK_RX_DAC = {14100000: (255, 255, 255), 28500000: (255, 255, 163), 50100000: (255, 255, 189), 145000000: (184, 116, 255), 433000000: (182, 136, 255)}
RX_DAC_SETUP = [(9, 0), (12, 255), (15, 255)]       # BH2226 set-up words of stock FUN_2011f58c

def rx_dac_ok(bus, bad, what):
    """the only D/A traffic the receive path may make: IC131 (DPSTB) set-up words, zeros, and values on channels 3..5"""
    w = bus.dac_words
    ok(all(n == "DPSTB" for n, ch, v, r in w), "%s: a word went to IC111 (DMSTB): %s" % (what, [x for x in w if x[0] != "DPSTB"][:2]), bad)
    ok(all(r == 1 for n, ch, v, r in w), "%s: D/A word with RESL low" % what, bad)
    ok(all(v == 0 or ch in (3, 4, 5) or (ch, v) in RX_DAC_SETUP for n, ch, v, r in w),
       "%s: non-zero value outside VUT1V / VUT2V / TRAPV: %s" % (what, [x for x in w if x[2] and x[1] not in (3, 4, 5) and (x[1], x[2]) not in RX_DAC_SETUP][:3]), bad)
    ok(not bus.dac["DPSTB"].get(1) and not bus.dac["DPSTB"].get(2) and not bus.dac["DMSTB"], "%s: PA bias / IC111 register set: %s" % (what, bus.dac), bad)

@test
def t_vut_rx():
    """receive D/A words: `band <MHz>` sets VUT1V / VUT2V (V/UHF tuned band-pass) and TRAPV as the stock firmware does in
    receive (stock trace), after the stock set-up words of IC131; the PA bias channels and IC111 are never written"""
    s = newf(); bad = []; b = s.board; bus = b.rfbus; res = {}
    for hz, want in STOCK_RX_DAC.items():
        n0 = len(bus.dac_words)
        t = s.cmd("band %d.%06d" % (hz // 1000000, hz % 1000000))
        d = bus.dac["DPSTB"]; got = (d.get(3), d.get(4), d.get(5))
        ok(got == want, "%d Hz: VUT1V / VUT2V / TRAPV %s, stock receive trace %s" % (hz, got, want), bad)
        ok("VUT1V %d VUT2V %d TRAPV %d" % want in t, "%d Hz: the values are not printed: %r" % (hz, t[-300:]), bad)
        res[hz] = got
        if not n0:
            w = [(ch, v) for n, ch, v, r in bus.dac_words]
            ok(w[:3] == RX_DAC_SETUP and w[3:11] == [(c, 0) for c in range(1, 9)], "first band: set-up words + 8 zero channels expected first, got %s" % w[:12], bad)
        rx_dac_ok(bus, bad, "%d Hz" % hz)
        path_on(s, bad, "%d Hz" % hz)
    # pre-amplifier / attenuator / a row number keep the tuned-filter values of the selection; rfpath shows them
    s.cmd("band 145.000000"); s.cmd("preamp 1"); s.cmd("att on")
    d = bus.dac["DPSTB"]
    ok((d.get(3), d.get(4), d.get(5)) == (184, 116, 255) and "VUT1V 184 VUT2V 116 TRAPV 255" in s.cmd("rfpath"), "preamp / att changed the tuned filter: %s" % d, bad)
    s.cmd("band 6"); d = bus.dac["DPSTB"]
    ok((d.get(3), d.get(4), d.get(5)) == (255, 255, 255), "band 6 (HF row): %s, stock 255 / 255 / 255" % d, bad)
    s.cmd("rfoff")
    ok(not bus.dac["DPSTB"] and not bus.dac["DMSTB"], "rfoff: D/A registers not in reset %s" % bus.dac, bad)
    path_off(s, bad, "rfoff")
    bad += s.problems()
    return dict(passed=not bad, bad=bad[:8], res=res)


@test
def t_bpf_lpf():
    """`bpf` changes only the band-pass select bits (to stock's bits for a row that uses that filter), `lpf` only the relays (old reset, new set)"""
    s = newf(); bad = []; b = s.board; bus = b.rfbus; res = {}
    tab = stock_table()
    BP = {"B0": 0, "B1": 1, "B2": 2, "B3": 3, "B4": 6, "B5": 10, "B6": 14, "B7": 21, "B8": 24, "vhf": 26, "uhf": 28, "vuf1": 25}
    M1, M2 = 0xFE, 0x3F                                 # byte 1: B7_8S, HSS, NHSS; byte 2: HSSOE, B0S, B1_6S, B0_6S, B7S, B8S
    s.cmd("band 6")
    base = bus.rf_out()
    for name, row in BP.items():
        ref = stockrf.StockRf(); ref.select(row); rf_ref, pa0_ref = ref.frame_now()
        n0 = len(bus.frames)
        d = parse(s.cmd("bpf " + name)); rf = bus.rf_out()
        ok(rf[1] & M1 == rf_ref[1] & M1 and rf[2] & M2 == rf_ref[2] & M2, "bpf %s: select bits %02x %02x, stock row %d %02x %02x" % (name, rf[1], rf[2], row, rf_ref[1], rf_ref[2]), bad)
        ok(rf[0] == base[0] and rf[3] == base[3] and rf[4] == base[4] and rf[1] & 1 == base[1] & 1 and rf[2] & 0xC0 == base[2] & 0xC0, "bpf %s: other bits changed: %s (was %s)" % (name, rf.hex(), base.hex()), bad)
        ok(bus.pa_out()[0] & 0xE0 == pa0_ref & 0xE0 and not bus.pa_out()[1] and not bus.pa_out()[2], "bpf %s: PA %s, stock V/UHF filter bits %02x" % (name, bus.pa_out().hex(), pa0_ref & 0xE0), bad)
        ok(not pulses(bus_events(bus, n0)), "bpf %s: relay pulse" % name, bad)
        ok(d.get("filters") == bus.filters(), "bpf %s: printed %r, decoder %r" % (name, d.get("filters"), bus.filters()), bad)
        if name.startswith("B"): ok(("RX-BPF: %s " % name) in bus.filters() and "mismatch" not in bus.filters(), "bpf %s: decoder says %s" % (name, bus.filters()), bad)
        res[name] = rf.hex()
    s.cmd("bpf B4")
    ok(bus.rf_out() == base, "bpf B4 does not give the band 6 frame back: %s" % bus.rf_out().hex(), bad)
    prev = 3
    for name in ("L1", "L2", "L3", "L4", "L5", "L6", "L7", "none", "L3", "L3"):
        n0 = len(bus.frames); rf0 = bus.rf_out()
        d = parse(s.cmd("lpf " + name))
        new_ = 0 if name == "none" else int(name[1])
        pl = pulses(bus_events(bus, n0))
        want = ([("L%dRS" % prev)] if prev and prev != new_ else []) + ([("L%dSS" % new_)] if new_ and prev != new_ else [])
        ok([p[0] for p in pl] == want, "lpf %s after L%d: coils %s, expected %s" % (name, prev, [p[0] for p in pl], want), bad)
        ok(all(0.0115 - 1e-6 <= p[2] - p[1] <= 0.014 for p in pl), "lpf %s: pulse lengths %s" % (name, [(p[0], round((p[2] - p[1]) * 1e3, 2)) for p in pl]), bad)
        if len(pl) == 2: ok(0.004 - 1e-6 <= pl[1][1] - pl[0][1] <= 0.0065, "lpf %s: set %.2f ms after reset" % (name, (pl[1][1] - pl[0][1]) * 1e3), bad)
        ok(bus.lpf_set() == ({new_} if new_ else set()), "lpf %s: relays %s" % (name, bus.relay), bad)
        ok(bus.rf_out() == rf0 and bus.relay["HF_VU"] == 1, "lpf %s: RF frame / HF_VU changed" % name, bad)
        ok(d.get("filters") == bus.filters(), "lpf %s: printed %r, decoder %r" % (name, d.get("filters"), bus.filters()), bad)
        prev = new_; res[name] = [(p[0], round((p[2] - p[1]) * 1e3, 2)) for p in pl]
    for bogus in ("bpf", "bpf B9", "lpf", "lpf L8", "lpf 0"):
        ok("usage" in s.cmd(bogus), "%s: no usage line" % bogus, bad)
    path_on(s, bad, "after bpf / lpf")
    s.cmd("rfoff"); path_off(s, bad, "rfoff")
    bad += s.problems()
    return dict(passed=not bad, bad=bad[:8], res=res)


@test
def t_rfoff():
    """rfoff = the idle state of 0.5 (chains zero, RESL low, selects released, RXS low, PWRS off); applied by reboot, `run`, RE-RUN ALL (POWER long)
    and a fault; `rfpath` reports both states; an individual command from idle brings the path up with the stock power-on sequence"""
    s = newf(); bad = []; b = s.board; bus = b.rfbus; res = {}
    t = s.cmd("rfpath"); res["idle"] = t.strip().splitlines()[-3:]
    ok("idle" in t and b.pwrs_cycles == 0 and not bus.edges, "rfpath from idle: %r / touched the bus" % t[-200:], bad)
    t = s.cmd("rfoff")
    ok(b.pwrs_cycles == 0 and not bus.edges, "rfoff from idle touched the rails / bus", bad)
    s.cmd("band 14.2"); path_on(s, bad, "band 14.2")
    t = s.cmd("rfpath"); d = parse(t)
    ok(d.get("rf") == bus.rf_out() and d.get("pa") == bus.pa_out() and d.get("filters") == bus.filters() and d.get("resl") == 1 and d.get("row") == 10, "rfpath: %s" % d, bad)
    n0 = len(bus.frames)
    t = s.cmd("rfoff")
    ok([(k, f.hex(), resl) for tt, k, f, resl in bus.frames[n0:]] == [("rf", "00" * 5, 1), ("pa", "00" * 3, 1)], "rfoff frames %s" % [(k, f.hex(), r) for tt, k, f, r in bus.frames[n0:]], bad)
    ok(not pulses(bus_events(bus, n0)), "rfoff pulsed a relay", bad)
    path_off(s, bad, "rfoff")
    ok(bus.lpf_set() == {4}, "latching relay moved by rfoff: %s" % bus.relay, bad)
    ok("idle" in s.cmd("rfpath"), "rfpath after rfoff", bad)
    # a test run: rfoff first (rfbus needs RESL low and finds it)
    s.cmd("band 7.1"); path_on(s, bad, "band 7.1")
    r = s.run_test("rfbus"); res["rfbus"] = r
    ok(r[0] == "PASS", "rfbus after band: %s" % (r,), bad)
    path_off(s, bad, "run rfbus")
    s.cmd("band 7.1")
    r = s.run_test("subid"); ok(r[0] == "PASS", "subid: %s" % (r,), bad)
    path_off(s, bad, "run subid")
    # individual command from idle: stock power-on sequence, then the change on an all-zero RF frame
    n0 = len(bus.frames)
    d = parse(s.cmd("bpf B4"))
    fr = [(k, f.hex(), resl) for tt, k, f, resl in bus.frames[n0:]]
    ok(fr[:4] == [("rf", "00" * 5, 0), ("pa", "00" * 3, 0), ("pa", "025555", 1), ("pa", "000000", 1)], "bpf from idle: %s" % fr, bad)
    ok(bus.rf_out() == bytes.fromhex("001c0c0000") and d.get("filters") == bus.filters(), "bpf from idle: RF %s, %r" % (bus.rf_out().hex(), d.get("filters")), bad)
    path_on(s, bad, "bpf from idle")
    t = s.cmd("subflash check")                          # the sub-CPU updater starts from idle as well
    path_off(s, bad, "subflash check")
    s.cmd("rfoff"); path_off(s, bad, "rfoff")
    bad += s.problems()
    return dict(passed=not bad, bad=bad[:8], res=res)


@test
def t_rfoff_rerun():
    """RE-RUN ALL (touch button; POWER held 2 s is power off since 2026-12-08) and `reboot` apply rfoff first"""
    bad = []; res = {}
    s = Session(flags=3, fine=True, setup=rfrig.setup); b = s.board; bus = b.rfbus
    s.cmd("band 3.6"); path_on(s, bad, "band 3.6")
    n0 = len(bus.frames)
    b.touch.touch(100, 255); s.run_for(0.3); b.touch.release()
    txt = s._until("run 1 (all)", 2_000_000_000, 2000)
    ok([(k, f.hex()) for tt, k, f, resl in bus.frames[n0:]] == [("rf", "00" * 5), ("pa", "00" * 3)], "RE-RUN ALL: frames before the run %s" % [(k, f.hex()) for tt, k, f, r in bus.frames[n0:]], bad)
    ok(b.gpio.driven(*PIN["RESL"]) in (0, None) and b.gpio.driven(*PIN["DMSTB"]) is None and rx_pins(b) == (0, 0, 0), "RE-RUN ALL: path still on when the run starts", bad)
    txt = s._until("run 1 done", 6_000_000_000, 2000); txt += s._until("WARN", 50_000_000, 2000); s.run_for(0.2)
    res["rerun"] = txt.strip().splitlines()[-1][-70:]
    ok("0 FAIL" in txt, "RE-RUN ALL: %s" % res["rerun"], bad)
    path_off(s, bad, "RE-RUN ALL")
    bad += s.problems()
    s.cmd("band 145.5"); path_on(s, bad, "band 145.5")
    ok(rx_pins(b) == (1, 1, 0), "band 145.5 pins %s" % (rx_pins(b),), bad)
    n0 = len(bus.frames)
    s.h.write(b"reboot\r"); s._until("watchdog reset -> bootloader", 400_000_000, 2000)
    ok([(k, f.hex()) for tt, k, f, resl in bus.frames[n0:]] == [("rf", "00" * 5), ("pa", "00" * 3)], "reboot: frames %s" % [(k, f.hex()) for tt, k, f, r in bus.frames[n0:]], bad)
    path_off(s, bad, "reboot")
    return dict(passed=not bad, bad=bad[:8], res=res)


@test
def t_band_fault():
    """CPU fault inside a receive-path command: fault path drops RESL, the selects, RXS and PWRS; the next `band` starts from the power-on sequence"""
    s = newf(); bad = []; b = s.board; bus = b.rfbus; g = b.gpio
    s.cmd("band 7.1"); path_on(s, bad, "band 7.1")
    keep = bytes(s.m.mem(s.syms["rfp_print"], 4))
    s.m.uc.mem_write(s.syms["rfp_print"], struct.pack("<I", 0xE7F000F0))
    s.m.uc.ctl_remove_cache(s.syms["rfp_print"], s.syms["rfp_print"] + 8)        # the function ran before: drop its translation
    t = s.cmd("preamp 1")
    ok("FAULT in the main loop" in t, "no fault report: %r" % t[-300:], bad)
    ok(g.driven(*PIN["RESL"]) in (0, None) and g.driven(*PIN["DMSTB"]) is None and g.driven(*PIN["DPSTB"]) is None and rx_pins(b) == (0, 0, 0), "fault: RESL / selects / RXS left on", bad)
    ok(not b.pwrs_on and not b.wdt.running() and not bus.coil_on, "fault: PWRS / watchdog / coil left on", bad)
    s.m.uc.mem_write(s.syms["rfp_print"], keep); s.m.uc.ctl_remove_cache(s.syms["rfp_print"], s.syms["rfp_print"] + 8)
    ok("idle" in s.cmd("rfpath"), "rfpath after the fault does not say idle", bad)
    n0 = len(bus.frames)
    d = parse(s.cmd("band 7.1"))
    fr = [(k, f.hex(), resl) for tt, k, f, resl in bus.frames[n0:]]
    ok(fr[:4] == [("rf", "00" * 5, 0), ("pa", "00" * 3, 0), ("pa", "025555", 1), ("pa", "000000", 1)] and d.get("rf") == bytes.fromhex("001d4c4832"), "band after the fault: %s" % fr, bad)
    path_on(s, bad, "band after the fault")
    s.cmd("rfoff"); path_off(s, bad, "rfoff")
    bad += s.problems()
    return dict(passed=not bad, bad=bad[:8])


@test
def t_bands():
    """test `bands` (group rf): all 29 rows in table order, the RF frames equal stock's, read-back of every edge, ends with rfoff; part of `run rf` and `run all`"""
    s = newf(); bad = []; b = s.board; bus = b.rfbus
    r = s.run_test("bands")
    ok(r[0] == "PASS" and "29" in r[1], "bands: %s" % (r,), bad)
    want = []
    for row in range(NROWS):
        ref = stockrf.StockRf(); ref.select(row); want.append(ref.frame_now())
    rf = [f for t, k, f, resl in bus.frames if k == "rf" and resl]
    exp = []
    for f, p in want:
        if not exp or exp[-1] != f: exp.append(f)
    ok(rf[:-1] == exp and rf[-1] == Z5, "RF frames %s, stock %s" % ([f.hex() for f in rf], [f.hex() for f in exp]), bad)
    ref = stockrf.StockRf(); ref.power_on()
    for row in range(NROWS): ref.select(row); ref.run(160)
    cmp_seq("sweep", bus_events(bus)[:-2], stock_events(ref), bad)
    ok(bus.lpf_set() == set() and bus.relay["HF_VU"] == 0, "relays after the sweep (row 28 = UHF): %s" % bus.relay, bad)
    path_off(s, bad, "bands")
    ok(b.pwrs_cycles == 1, "PWRS cycles %d" % b.pwrs_cycles, bad)
    g = s.cmd("run rf"); res = Session.results(g)
    ok(all(res.get(n, ("?",))[0] == "PASS" for n in ("jacks", "plllock", "rfbus", "bands")) and "4 PASS, 0 FAIL, 0 SKIP" in g, "run rf: %s" % res, bad)
    path_off(s, bad, "run rf")
    bad += s.problems()
    # a clock line that does not follow: FAIL naming it, everything off
    s = newf(); b = s.board
    b.stuck[(6, 1)] = 0
    r2 = s.run_test("bands")
    ok(r2[0] == "FAIL" and "MCK" in r2[1], "bands with MCK stuck: %s" % (r2,), bad)
    ok(not b.rfbus.seen("RESL", 1), "RESL raised although the bus is broken", bad)
    path_off(s, bad, "bands, MCK stuck")
    bad += s.problems()
    # a DAC select that cannot be held high: outputs are not enabled
    s = newf(); b = s.board
    b.stuck[(6, 6)] = 0
    r3 = s.run_test("bands")
    ok(r3[0] == "FAIL" and "DPSTB" in r3[1], "bands with DPSTB stuck low: %s" % (r3,), bad)
    ok(not b.rfbus.seen("RESL", 1), "RESL raised with a DAC select that reads low", bad)
    path_off(s, bad, "bands, DPSTB stuck")
    t = s.cmd("band 7.1")
    ok("DPSTB" in t and not b.rfbus.seen("RESL", 1), "band with DPSTB stuck low: %r" % t[-200:], bad)
    path_off(s, bad, "band, DPSTB stuck")
    bad += s.problems()
    return dict(passed=not bad, bad=bad[:8], res=r, broken=[r2, r3])


@test
def t_band_qemu():
    """the QEMU machine's port rule (an output driven high reads 0 on PPR): band / bands work, judged on the latch"""
    s = Session(flags=3, fine=True, setup=rfrig.setup_qemu); bad = []; b = s.board; bus = b.rfbus
    d = parse(s.cmd("band 7.074"))
    ok(d.get("rf") == bytes.fromhex("001d4c4832") and d.get("filters") == bus.filters() and "B4" in bus.filters() and "L3" in bus.filters(), "band 7.074: %s" % d, bad)
    path_on(s, bad, "band 7.074")
    s.cmd("rfoff"); path_off(s, bad, "rfoff")
    r = s.run_test("bands")
    ok(r[0] == "PASS" and "pins n/a" in r[1], "bands: %s" % (r,), bad)
    path_off(s, bad, "bands")
    bad += s.problems()
    return dict(passed=not bad, bad=bad[:8], res=r, filters=d.get("filters"))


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
    print("TOTAL diag-rf: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
