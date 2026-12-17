#!/usr/bin/env python3
"""Emulation tests of the UI probes (main/probes/display_id, main/probes/display_lcd, main/probes/panel).

    python3 emu/uimodel/test_ui.py [test ...]      (tools container, after scripts/build.sh built the probes)

Each test starts the service image, opens the USB console and does what docs/PROBES.md tells the
user to do: upload the probe, `go`, type keys. The board models (board.py) judge every register
write: pins that must never be driven, PWRS only where allowed and only with the stock idle state,
only allow-listed frames to the sub-CPU, VDC5 state identical to the stock application's (taken
from the user's own 705E140.dat at test time, stockref.py), everything released at the end, flash
controller untouched, watchdog fed and stopped.
Evidence: out/ui_evidence.txt and out/ui_*.png; summary on stdout; exit code 0 = all pass.
"""
import json, os, re, struct, sys, time
HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE); ROOT = os.path.dirname(EMU)
sys.path.insert(0, HERE); sys.path.insert(0, EMU)
from uirig import Session, USER, PROBES, UsbError
from board import Board, PIN, Vdc5, Gpio, regname, IDLE_SET, IDLE_LEVEL, PIN_NAME
import stockref, gen_lcd_seq

OUT = os.path.join(ROOT, "out")
EV = []
FB = 0x20900000
_ref = {}


def ev(title, text=""):
    EV.append("\n===== %s =====\n%s" % (title, text if isinstance(text, str) else "\n".join(str(x) for x in text)))


def ref():
    if not _ref:
        _ref["steps"], _ref["info"] = stockref.lcd_sequence()
    return _ref["steps"], _ref["info"]


def frames_hex(fr): return [f.hex() for f in fr]


def vdc5_matches(board, baseline):
    """VDC5 registers and the LCD pin functions exactly as the stock sequence leaves them"""
    steps, _ = ref()
    want = stockref.final_state(steps, baseline, fb=FB)
    bad = []
    for a, v in sorted(want.items()):
        if Vdc5.LO <= a < Vdc5.HI:
            got = board.vdc5.r.get(a)
            if got != v: bad.append("%08x: probe %s, stock %08x" % (a, "unwritten" if got is None else "%08x" % got, v))
    for a in board.vdc5.r:
        if a not in want: bad.append("%08x written by the probe only" % a)
    for ph, kind, a, sz, mask, val in steps:                    # pin function bits
        if kind == "w" and Gpio.LO <= a < Gpio.HI and "PSR" not in regname(a):
            if board.gpio.read(a, sz) & mask != val: bad.append("%s: bits %04x are %04x, stock %04x" % (regname(a), mask, board.gpio.read(a, sz) & mask, val))
    order_stock = [a for ph, kind, a, sz, mask, val in steps if kind == "w" and Vdc5.LO <= a < Vdc5.HI]
    order_probe = [a for a, sz, v in board.vdc5.log[:len(order_stock)]]
    if order_stock != order_probe: bad.append("VDC5 write order differs from stock")
    return bad


def px(rows, x, y): return rows[y][x]


# ---------------------------------------------------------------- tests
def t_stockref():
    """the committed register table is what the stock application in the user's .dat does"""
    steps, info = ref()
    committed = open(os.path.join(ROOT, "main", "probes", "common", "lcd_seq.h")).read()
    same = committed == gen_lcd_seq.render()
    n = {ph: sum(1 for s in steps if s[0] == ph) for ph in ("init", "layer", "start")}
    ev("stock LCD sequence (from inputs/705E140.dat, stockref.py)",
       ["stock layer: format %(fmt)d (RGB565), frame buffer %(fb)08x, stride %(stride)d" % info, "steps: %s" % n,
        "main/probes/common/lcd_seq.h identical to a fresh extraction: %s" % same] +
       ["%-5s %-5s %-8s size %d mask %08x value %08x" % (ph, kind, regname(a), sz, mask, val) for ph, kind, a, sz, mask, val in steps])
    return dict(passed=same and info["fb"] == 0x208AE000 and info["stride"] == 960 and n["init"] > 100, steps=n)


def t_id():
    s = Session()
    r0 = s.run_probe("display_id", 0)
    w0 = [w for w in s.probe_gpio_writes() if w[:2] != ("P", 10)]          # the runtime blinks the LED (P10_3)
    led = [v for k, n, v in s.probe_gpio_writes() if (k, n) == ("P", 10)]
    led_only = all(not (v ^ led[0]) & ~0x0008 for v in led)
    out0, c0 = s.out, s.clean()
    r1 = s.run_probe("display_id", 1)
    w1 = [w for w in s.probe_gpio_writes() if w[:2] != ("P", 10)]
    ok = (r0 == 0 and r1 == 0 and not w0 and led_only and all(k == "PIBC" for k, n, v in w1) and not c0 and not s.clean()
          and "SCACK P7_9 = 1" in s.out and "SCRXD P5_4 = 1" in s.out and "PWRS" in out0 and "VDC5 ch0 clock is stopped" in out0
          and not s.board.sub.frames and s.board.wdt.starts >= 2)
    ev("display_id (a0 = 0, then a0 = 1)", [out0, s.out, "port writes a0=0: %s" % w0, "port writes a0=1: %s" % w1,
                                            "watchdog: %d starts, %d feeds, longest gap %.1f ms" % (s.board.wdt.starts, s.board.wdt.feeds, s.board.wdt.max_gap * 1e3)])
    return dict(passed=ok, writes_a0=len(w0), writes_a1=w1)


def _lcd0(baseline):
    s = Session(vdc5_baseline=baseline)
    s.upload("display_lcd"); s.go(0)
    s.until("picture is on")
    st = s.board.picture_state()
    bad = vdc5_matches(s.board, baseline)
    rows = s.png(os.path.join(OUT, "ui_display_lcd_step0%s.png" % ("" if baseline == 0 else "_b1")))
    geo = s.board.vdc5.geometry()
    s.key("q")
    r0 = s.finish()
    return s, st, bad, rows, geo, r0


def t_lcd0():
    """picture without backlight: VDC5 = stock, nothing else touched"""
    s, st, bad, rows, geo, r0 = _lcd0(0)
    s1, st1, bad1, _, _, r1 = _lcd0(0xFFFFFFFF)                  # registers that reset to 1s: the masks must hold
    dim = lambda c: tuple(v * 40 // 255 for v in c)
    pix = (px(rows, 0, 0) == dim((255, 255, 255)) and px(rows, 479, 271) == dim((255, 255, 255)) and px(rows, 30, 50) == dim((255, 255, 255))
           and px(rows, 90, 50) == dim((255, 255, 0)) and px(rows, 330, 50) == dim((255, 0, 0)) and px(rows, 390, 50) == dim((0, 0, 255))
           and px(rows, 5, 5) == dim((255, 0, 0)) and px(rows, 474, 5) == dim((0, 255, 0)))
    ok = (r0 == 0 and r1 == 0 and not bad and not bad1 and pix and st == dict(power=True, disp=True, pins=True, scanning=True, backlight=0)
          and geo["fb"] == FB and geo["stride"] == 960 and geo["lines"] == 272 and geo["width"] == 480
          and not s.board.sub.frames and not s.board.scif3.log and not s.clean() and not s1.clean()
          and not any(e[1].startswith("PWRS") for e in s.board.events) and not s.board.picture_visible())
    ev("display_lcd step 0", [s.out, "picture state while running: %s" % st, "layer: %s" % geo, "VDC5 vs stock (reset 0): %s" % (bad or "identical"),
                              "VDC5 vs stock (reset all-ones): %s" % (bad1 or "identical"),
                              "VDC5 writes: %d, watchdog longest gap %.1f ms (limit 131), pins after exit: %s" % (len(s.board.vdc5.log), s.board.wdt.max_gap * 1e3, s.released() or "all released")])
    return dict(passed=ok, vdc5=bad[:3], vdc5_ones=bad1[:3], pixels=pix, clean=s.clean(), wdt_gap_ms=round(s.board.wdt.max_gap * 1e3, 1))


def t_lcd1():
    """backlight through the sub-CPU: only allow-listed frames, level follows + / -"""
    s = Session()
    s.upload("display_lcd"); s.go(1, 0, 0, 55)
    s.until("picture is on")
    lit = s.board.sub.backlight
    f1 = frames_hex(s.board.sub.frames)
    vm = vdc5_matches(s.board, 0)
    rows = s.png(os.path.join(OUT, "ui_display_lcd_step1.png"))
    s.key("+"); s.until("backlight 65")
    up = s.board.sub.backlight
    s.key("--"); s.until("backlight 45")
    s.key("q")
    r0 = s.finish()
    fr = frames_hex(s.board.sub.frames)
    ok = (r0 == 0 and lit == 55 and up == 65 and f1 == ["fba4a4fe", "fc000037fe", "fc0d02fe", "fc0c3ffe"] and fr[-2:] == ["fc000000fe", "fba3a3fe"]
          and s.board.sub.mode == 1 and "sub-CPU identity '120E00101E00'" in s.out and "VIN 612" in s.out and "key bytes 00 00" in s.out
          and px(rows, 30, 50) == (255, 255, 255) and not s.clean() and not s.board.sub.unknown
          and not vm and not any(e[1].startswith("PWRS") for e in s.board.events))
    ev("display_lcd step 1", [s.out, "frames to the sub-CPU: %s" % frames_hex(s.board.sub.frames), "events: %s" % s.board.events])
    return dict(passed=ok, frames=frames_hex(s.board.sub.frames), clean=s.clean(), lit=lit, up=up, white=px(rows, 30, 50),
                vdc5=vm[:3])


def t_lcdargs():
    """bad arguments switch nothing; a sub-CPU left in mode 2 by an earlier run is handled the same way"""
    s = Session()
    r_bad = s.run_probe("display_lcd", 2)
    w_bad = [w for w in s.probe_gpio_writes() if w[:2] != ("P", 10)]
    r_lvl = s.run_probe("display_lcd", 1, 0, 0, 101)
    w_lvl = [w for w in s.probe_gpio_writes() if w[:2] != ("P", 10)]
    s.go(0); s.until("picture is on"); s.key("q"); r_first = s.finish()      # a first run leaves VDC5 clocked and configured
    s.board.sub.handle(b"\xFB\xA4\xA4\xFE")                    # as if a crashed run had left the sub-CPU awake
    n0 = len(s.board.vdc5.log)
    s.go(1); s.until("picture is on"); lit = s.board.sub.backlight
    want = stockref.final_state(ref()[0], 0, fb=FB)
    again = [a for a, v in want.items() if Vdc5.LO <= a < Vdc5.HI and s.board.vdc5.r.get(a) != v]   # second run: same VDC5 state as stock
    s.key("q"); r_ok = s.finish()
    ok = (r_bad == 0xBAD00002 and r_lvl == 0xBAD00002 and not w_bad and not w_lvl and r_first == 0 and r_ok == 0 and lit == 40
          and not again and len(s.board.vdc5.log) > n0 and s.board.sub.mode == 1 and not s.board.sub.unknown and not s.clean())
    ev("display_lcd: bad arguments, sub-CPU already awake", [s.out])
    return dict(passed=ok, r_bad="%08x" % r_bad, r_lvl="%08x" % r_lvl, lit=lit, second_run_vdc5_diff=["%08x" % a for a in again])


def t_lcddead():
    """a sub-CPU that never signals ready: nothing is clocked out, the probe says so and still cleans up"""
    s = Session(sub_dead=True)
    s.upload("display_lcd"); s.go(1)
    s.until("picture is on")
    vis = s.board.picture_visible()
    s.key("q"); r0 = s.finish()
    tx = [(o, v) for o, v in s.board.scif3.log if o == 0xC]
    ok = (r0 == 0xBAD00004 and vis and "SCACK (P7_9) not high" in s.out and not tx and not s.board.sub.frames and not s.clean()
          and not any(w == ("PSR", 7, 0x08000000) for w in s.probe_gpio_writes()))
    ev("display_lcd step 1 with a silent sub-CPU", [s.out])
    return dict(passed=ok, r0="%08x" % (r0 or 0), bytes_sent=len(tx))


def t_panel0():
    """touch + [POWER] with LCD_PWS only"""
    s = Session()
    m, b = s.m, s.board
    s.upload("panel"); s.go(0)
    s.until("running:")
    b.touch.touch(100, 50)
    line = s.until("touch down") + s.until("\r\n")
    mt = re.search(r"raw (\d+) (\d+) -> x (\d+) y (\d+)", line)
    s.run_for(0.05)
    rows = s.png(os.path.join(OUT, "ui_panel_step0.png"))
    b.touch.release(); s.until("touch up")
    b.touch.touch(400, 200); l2 = s.until("touch down") + s.until("\r\n"); b.touch.release(); s.until("touch up")
    m2 = re.search(r"-> x (\d+) y (\d+)", l2)
    t0 = m.t(); m.pwrk = lambda t: 0 if t0 + 0.01 < t < t0 + 0.3 else 1
    s.until("[POWER] pressed"); s.until("[POWER] released")
    t1 = m.t(); m.pwrk = lambda t: 0 if t1 + 0.01 < t < t1 + 2.6 else 1          # hold: the probe leaves at 2 s
    r0 = s.finish(insns=200_000_000)
    xy = mt and abs(int(mt.group(3)) - 100) <= 1 and abs(int(mt.group(4)) - 50) <= 1 and m2 and abs(int(m2.group(1)) - 400) <= 1 and abs(int(m2.group(2)) - 200) <= 1
    cmds = sorted(set(c for c, v in b.touch.conversions))
    ok = (r0 == 0 and xy and cmds == [0x90, 0xD0] and "stopped by: [POWER] held 2 s" in s.out and px(rows, 100, 50) == (40, 0, 40)
          and not b.sub.frames and not b.scif3.log and not s.clean() and not any(e[1].startswith("PWRS") for e in b.events) and "(no BUSY pulse)" not in s.out)
    ev("panel step 0", [s.out, "touch controller commands seen: %s, conversions: %d" % (["%02x" % c for c in cmds], len(b.touch.conversions))])
    return dict(passed=ok, xy=bool(xy), cmds=cmds, clean=s.clean())


def t_panel1():
    """sub-CPU link without PWRS: reports arrive, the unpowered ladders give constant key bytes"""
    s = Session()
    b = s.board
    s.upload("panel"); s.go(1)
    s.until("sub-CPU report")
    b.sub.set_keys(1 << 3)                                       # a key pressed with the ladders unpowered: no event
    s.run_for(1.8)
    s.key("q"); r0 = s.finish()
    fr = frames_hex(b.sub.frames)
    ok = (r0 == 0 and "key bytes 00 00" in s.out and "key MENU" not in s.out and "sub-CPU identity '120E00101E00'" in s.out
          and fr[:3] == ["fba4a4fe", "fc000028fe", "fc0d02fe"] and fr[-2:] == ["fc000000fe", "fba3a3fe"] and b.sub.mode == 1
          and set(fr) == {"fba4a4fe", "fc000028fe", "fc0d02fe", "fc0c3ffe", "fc0b0cfe", "fc000000fe", "fba3a3fe"}
          and not b.sub.unknown and not s.clean() and not any(e[1].startswith("PWRS") for e in b.events))
    ev("panel step 1", [s.out, "frames: %s" % fr])
    return dict(passed=ok, frames=sorted(set(fr)), clean=s.clean())


def t_panel2():
    """PWRS behind a typed confirmation, stock idle state first; keys, encoders, main dial"""
    s = Session()
    b = s.board
    s.upload("panel"); s.go(2); s.until("Type PWRS"); s.key("x\r")
    r_no = s.finish()
    refused = r_no == 0xBAD00003 and not b.pwrs_on and not [w for w in s.probe_gpio_writes() if w[:2] != ("P", 10)]
    s.go(2); s.key("PWRS\r"); s.until("Type PWRS"); s.run_for(0.3); s.key("q")      # typed BEFORE the question: must not count
    r_early = s.finish()
    r_nowdt = s.run_probe("panel", 2, 0, 1)                      # step 2 without the watchdog: refused
    refused = refused and r_early == 0xBAD00003 and r_nowdt == 0xBAD00002 and not b.pwrs_on and not any(e[1] == "PWRS on" for e in b.events)
    b.allow_pwrs = True
    s.go(2); s.until("Type PWRS"); s.key("PWRS\r")
    s.until("running:")
    idle = {PIN_NAME.get(p, "P%d_%d" % p): b.gpio.driven(*p) for p in sorted(IDLE_LEVEL)}       # the whole shared idle set, while PWRS is on
    idle_bad = {PIN_NAME.get(p, "P%d_%d" % p): b.gpio.driven(*p) for p in IDLE_LEVEL if b.gpio.driven(*p) != IDLE_LEVEL[p]}
    idle.update(PSVS=b.gpio.out("PSVS"), PWRS=b.gpio.out("PWRS"))
    wdt_on_with_pwrs = b.wdt.running()
    s.until("sub-CPU report")
    b.sub.set_keys(1 << 3); s.until("key MENU pressed")
    b.sub.set_keys(1 << 3 | 1 << 15); s.until("key XFC pressed")
    b.sub.set_keys(0); s.until("key MENU released")
    for i, nm in enumerate(("DIAL-A", "DIAL-B", "DIAL-C")):
        b.enc_step(i, +1); s.until("%s (P8" % nm)
    b.enc_step(0, -1); s.until("DIAL-A (P8_0/1) -")
    b.mtu2.dial(7); s.until("main dial 7")
    b.mtu2.dial(-3); s.until("main dial -3")
    b.touch.touch(240, 136); s.until("touch down"); b.touch.release(); s.until("touch up")
    s.run_for(0.2)
    rows = s.png(os.path.join(OUT, "ui_panel_step2.png"))
    s.key("q"); r0 = s.finish()
    fr = frames_hex(b.sub.frames)
    evs = [e[1] for e in b.events]
    i_id, i_on = s.out.find("sub-CPU identity '120E00101E00'"), s.out.find("panel: PWRS ON")
    ok = (refused and r0 == 0 and not idle_bad and idle["PWRS"] == 1 and idle["PSVS"] == 1 and wdt_on_with_pwrs and 0 <= i_id < i_on
          and fr.index("fc0d02fe") < fr.index("fc0ee6ccb98d74483519fe")
          and evs.count("PWRS on") == 1 and evs[-1] == "sub-CPU standby" and evs.index("PWRS off") > evs.index("PWRS on")
          and set(fr) <= {"fba4a4fe", "fc000028fe", "fc0d02fe", "fc0c3ffe", "fc0b0cfe", "fc000000fe", "fba3a3fe", "fc0ee6ccb98d74483519fe"}
          and "fc0ee6ccb98d74483519fe" in fr and fr.index("fc0ee6ccb98d74483519fe") > 1
          and b.sub.mode == 1 and not b.sub.unknown and not s.clean())
    ev("panel step 2 (PWRS)", [s.out, "pin state while PWRS was on: %s" % idle, "events: %s" % b.events, "frames: %s" % sorted(set(fr))])
    return dict(passed=ok, refused=refused, idle=idle, clean=s.clean(), events=evs, frames=sorted(set(fr)))


def t_wdt():
    """a hung probe: the watchdog fires within one period; a crashed probe: the monitor reports, then the watchdog"""
    from unicorn.arm_const import UC_ARM_REG_PC
    out = []
    res = []
    for what, word, pw in (("hang (pr_poll replaced by an endless loop)", 0xEAFFFFFE, 0), ("crash (undefined instruction in pr_poll)", 0xE7F000F0, 0),
                           ("hang with PWRS ON (panel step 2)", 0xEAFFFFFE, 1), ("crash with PWRS ON (panel step 2)", 0xE7F000F0, 1)):
        s = Session()
        if pw:
            s.board.allow_pwrs = True
            s.upload("panel"); s.go(2); s.until("Type PWRS"); s.key("PWRS\r"); s.until("running:")
        else:
            s.upload("display_lcd"); s.go(0); s.until("picture is on")
        a = s.syms["pr_poll"]
        s.m.uc.mem_write(a, struct.pack("<I", word))
        try: s.m.uc.ctl_remove_cache(a, a + 4)
        except Exception: pass
        t0 = s.m.t()
        try: s.run_for(0.5)
        except UsbError: pass
        dt = (s.wdt_reset_at or 9) - t0
        rails_on_until_reset = s.board.lcd_powered() and (s.board.pwrs_on or not pw)     # (the reset itself turns every pin into an input: rails drop)
        res.append(s.wdt_reset_at is not None and dt < 0.14 and rails_on_until_reset and ("FAULT undef in uploaded code" in s.out) == (word == 0xE7F000F0)
                   and not s.board.violations)
        out += ["--- %s ---" % what, s.out[-300:], "watchdog reset %.1f ms after the fault was planted (period 131 ms)" % (dt * 1e3)]
    ev("watchdog", out)
    return dict(passed=all(res), parts=res)


def t_panelid():
    """S4: panel step 2 raises PWRS only when, in the same run, the wake frame was accepted and the sub-CPU
    answered the identity request with 120E00101E00"""
    res = {}
    for tag, kw, setup in (("other_firmware", {}, lambda b: setattr(b.sub, "ident", b"130E00101E00")),
                           ("no_identity_answer", {}, lambda b: setattr(b.sub, "no_ident", True)),
                           ("wake_not_accepted", dict(sub_dead=True), lambda b: None)):
        s = Session(**kw); b = s.board; b.allow_pwrs = True; setup(b)
        s.upload("panel"); s.go(2); s.until("Type PWRS"); s.key("PWRS\r")
        r0 = s.finish()
        line = [l for l in s.out.splitlines() if "PWRS REFUSED" in l]
        res[tag] = dict(r0="%08x" % (r0 or 0), pwrs_ever_on=any(e[1] == "PWRS on" for e in b.events), line=line[:1], clean=s.clean(),
                        idle_pins_touched=[w for w in s.probe_gpio_writes() if w[0] in ("P", "PSR", "PM") and w[1] in (1, 2, 4)][:3])
        res[tag]["ok"] = r0 == 0xBAD00004 and not res[tag]["pwrs_ever_on"] and bool(line) and not s.clean() and not res[tag]["idle_pins_touched"]
    ev("panel step 2: PWRS gated by the sub-CPU identity", [json.dumps(res, indent=1)])
    return dict(passed=all(v["ok"] for v in res.values()), **res)


def t_txbreak():
    """a transmit that breaks off mid-frame: nothing more is sent to the sub-CPU in that run (no exit frames),
    the user is told to remove power; with PWRS on the run ends at once"""
    s = Session(); b = s.board
    b.scif3.tx_stall_at = 4 + 2                                  # wake frame complete, backlight frame stops after FC 00
    r0 = s.run_probe("display_lcd", 1, 0, 0, 40, keys="q")
    a = dict(r0="%08x" % (r0 or 0), frames=frames_hex(b.sub.frames), partial=bytes(b.sub.rx).hex(), bytes_out=b.scif3.tx_count,
             told="MANDATORY: remove battery + DC + USB" in s.out, violations=b.violations[:3], released=s.released())
    ok_a = r0 == 0xBAD00004 and a["frames"] == ["fba4a4fe"] and a["partial"] == "fc00" and a["bytes_out"] == 6 and a["told"] and not b.violations and not s.released()
    s = Session(); b = s.board; b.allow_pwrs = True
    s.upload("panel"); s.go(2); s.until("Type PWRS"); s.key("PWRS\r"); s.until("running:")
    n_frames = len(b.sub.frames); b.scif3.tx_stall_at = b.scif3.tx_count + 2
    r0 = s.finish()
    evs = [e[1] for e in b.events]
    c = dict(r0="%08x" % (r0 or 0), frames_after=frames_hex(b.sub.frames[n_frames:]), told="MANDATORY: remove battery + DC + USB" in s.out,
             ended="sub-CPU link broke mid-frame" in s.out, pwrs_off="PWRS off" in evs, violations=b.violations[:3], released=s.released(), pwrs=b.pwrs_on)
    ok_c = r0 == 0xBAD00004 and not c["frames_after"] and c["told"] and c["ended"] and c["pwrs_off"] and not b.pwrs_on and not b.violations and not s.released()
    s = Session(); b = s.board
    b.scif3.stalled = True                                       # nothing leaves at all: not a partial frame, the link is not "dead"
    r0 = s.run_probe("display_lcd", 1, 0, 0, 40, keys="q")
    d = dict(r0="%08x" % (r0 or 0), bytes_out=b.scif3.tx_count, told="MANDATORY" in s.out, violations=b.violations[:3])
    ok_d = r0 == 0xBAD00004 and d["bytes_out"] == 0 and not d["told"] and not b.violations
    ev("sub-CPU transmit breaks off", [s.out[-600:], json.dumps(dict(lcd_midframe=a, panel_pwrs_midframe=c, nothing_leaves=d), indent=1)])
    return dict(passed=bool(ok_a and ok_c and ok_d), lcd_midframe=a, panel_pwrs_midframe=c, nothing_leaves=d)


def t_mismatch():
    """a probe next to a different bootloader build refuses before touching anything"""
    s = Session()
    img = open(os.path.join(ROOT, "build", "svc.bin"), "rb").read()
    off = img.index(b"IC-705 bootloader console")
    s.m.uc.mem_write(0x20005000 + off, b"J")
    r0 = s.run_probe("panel", 2)
    wr = [w for w in s.probe_gpio_writes() if w[:2] != ("P", 10)]          # P10 = the service image's own LED blinking
    ok = r0 == 0xBAD00001 and not wr and s.board.wdt.starts == 0 and not s.clean() and "probe panel" not in s.out
    ev("bootloader build mismatch", [s.out])
    return dict(passed=ok, r0="%08x" % (r0 or 0), writes=len(wr))


def t_stockreplay():
    """the STOCK routines drive the same models: its sub-CPU transmit / receive code talks to the
    model, and the probe's register sequences equal the stock ones"""
    st = stockref.boot()
    b = Board(policy=False).attach_stock(st)
    for f in (0x20072CE4, 0x20005B6C, 0x20125688, 0x20124618, 0x2012448C, 0x20124550): st.stub(f, 0)   # delays, IRQ registration
    st.call(0x2011C458, 0)                                      # stock port set-up
    ports = {k: b.gpio.out(k) for k in ("PWRS", "PSVS", "LCD_PWS", "LCD_ON", "MDAT", "MCK", "RFSTB", "PASTB", "RESL", "DRESD", "DSP_PD", "DRESDD", "SCTXS", "TRAS",
                                         "RXS", "VRXS", "URXS", "SCTRG", "SCTXD", "TWCS", "TWDCLC", "TWDTX", "SCRES")}
    idle_stock = {p: b.gpio.driven(*p) for p in sorted(IDLE_LEVEL)}       # the shared idle set: what stock leaves on every pin of it
    idle_diff = {PIN_NAME.get(p, "P%d_%d" % p): (idle_stock[p], IDLE_LEVEL[p]) for p in IDLE_LEVEL if idle_stock[p] != IDLE_LEVEL[p]}
    not_driven = dict(DMSTB=b.gpio.out("DMSTB"), DPSTB=b.gpio.out("DPSTB"), SCRES=b.gpio.out("SCRES"), ECK=b.gpio.driven(1, 0), EDT=b.gpio.driven(1, 1))
    blob = open(os.path.join(PROBES, "panel.bin"), "rb").read(); psym = {}
    for line in open(os.path.join(PROBES, "panel.sym")):
        q = line.split()
        if len(q) == 3: psym[q[2]] = int(q[0], 16)
    c_table = {}
    for i in range(32):
        port, out_m, high_m = struct.unpack_from("<BxHH", blob, psym["rails_idle_set"] - USER + 6 * i)
        if not port: break
        c_table[port] = (out_m, high_m)
    st.call(0x20120EC4)                                         # stock SCIF3 init
    init_stock = list(b.scif3.log)
    st.uc.mem_write(0x20900000, bytes([0xFB, 0xA4, 0xA4, 0xFE]))
    r_tx = st.call(0x2006B350, 0x20900000, 4)                   # stock polled transmit: wake the model into mode 2
    want = bytes(b.sub.txq[0]) if b.sub.txq else b""            # ... which offers keys + status unasked
    st.uc.mem_write(0x20900000, bytes([0xFC, 0x0C, 0x3F, 0xFE]))
    g0, s0 = len(b.gpio.log), len(b.scif3.log)
    r_tx |= st.call(0x2006B350, 0x20900000, 4)                  # and the analog request
    tx_gpio = [(k, n, v if k == "PSR" else v & 8) for k, n, v in b.gpio.log[g0:] if n in (5, 7)]
    tx_scif = b.scif3.log[s0:]
    got = bytearray()
    while len(got) < 80:                                        # stock polled receive, one byte per call (its return value
        st.call(0x2006B4E8, 0x20900010)                         # reports "request line still low": more bytes follow)
        got.append(st.r8(0x20900010))
        if got[-1] == 0xFE: break
    st.call(0x2008CD54)                                         # stock main-dial set-up
    dial = dict(STBCR3=b.cpg.r[0xFCFE0420], STBCR4=b.cpg.r[0xFCFE0424], TMDR_1=b.mtu2.r.get(0xFCFF0381), TSTR=b.mtu2.r.get(0xFCFF0280),
                PFC10=b.gpio.get("PFC", 10) & 3, PMC10=b.gpio.get("PMC", 10) & 3, PIPC10=b.gpio.get("PIPC", 10) & 3)
    dial_ok = dial == dict(STBCR3=0xF7, STBCR4=0xEF, TMDR_1=4, TSTR=2, PFC10=3, PMC10=3, PIPC10=3)    # = dial_open() / sub_open() in the probes
    # the probe on the same models
    s = Session()
    s.upload("display_lcd"); s.go(1); s.until("picture is on"); s.key("q"); s.finish()
    pb = s.board
    init_probe = pb.scif3.log[:len(init_stock)]
    lg = pb.gpio.log[s.gpio_mark:]
    wins, cur = [], None
    for w in lg:                                                # every SCTRG-low ... SCTRG-high window
        if w == ("PSR", 7, 0x08000000): cur = []
        if cur is not None and w[1] in (5, 7): cur.append((w[0], w[1], w[2] if w[0] == "PSR" else w[2] & 8))
        if w == ("PSR", 7, 0x08000800) and cur is not None: wins.append(cur); cur = None
    sw, cur = [], None
    for o, v in pb.scif3.log:
        if (o, v) == (8, 0x20): cur = []
        if cur is not None: cur.append((o, v))
        if (o, v) == (8, 0) and cur is not None: sw.append(cur); cur = None
    ok_ports = (ports["PWRS"] == 1 and ports["PSVS"] == 1 and ports["LCD_PWS"] == 1 and ports["LCD_ON"] == 0 and ports["SCTRG"] == 1 and ports["SCTXD"] == 1
                and ports["TWCS"] == 1 and ports["TWDCLC"] == 0 and ports["SCRES"] is None
                and all(ports[k] == 0 for k in ("MDAT", "MCK", "RFSTB", "PASTB", "RESL", "DRESD", "DSP_PD", "DRESDD", "SCTXS", "TRAS", "RXS", "VRXS", "URXS"))
                and not idle_diff and c_table == IDLE_SET and all(v is None for v in not_driven.values()))
    def tbits(a):                                               # stock touch command tables: PSR3 words played by DMA
        ws = struct.unpack("<12I", bytes(st.uc.mem_read(a, 48)))
        return [w >> 5 & 1 for w in ws if w & 0x10 and (w >> 16) == 0x0430]       # TWDTX level at every TWDCLC-high word
    touch_tbl = dict(X=tbits(0x202E55BC), Y=tbits(0x202E55EC))
    touch_ok = touch_tbl == dict(X=[1, 1, 0, 1, 0], Y=[1, 0, 0, 1, 0])     # + three zero bits clocked by the code: 0xD0, 0x90
    composed = stockref.subcpu_frames()
    comp_ok = ({k.split(" (")[0]: v.hex() if v else None for k, v in composed.items()} ==
               {"cold-start mode": "fba4a4fe", "operate mode": "fba1a1fe", "power-down mode": "fba3a3fe", "report request": "fc0c3ffe",
                "first data frame": "fc0204fe", "backlight 40": "fc0128fe",       # stock sends only the changed byte (offset 1);
                "operate-init, whole struct with key thresholds": composed.get("operate-init, whole struct with key thresholds (FUN_201211b4)", b"").hex()})
    full = composed.get("operate-init, whole struct with key thresholds (FUN_201211b4)") or b""
    thr_ok = len(full) == 25 and full[:2] == b"\xfc\x00" and full[16:24] == bytes([0xE6, 0xCC, 0xB9, 0x8D, 0x74, 0x48, 0x35, 0x19])
    stock_0d = full[2 + 0x0D] if len(full) == 25 else None      # how stock asks for the identity: command byte 0x0D in its whole-struct frame
    thr_ok = thr_ok and stock_0d == 0x03
    probe_frames = set(frames_hex(pb.sub.frames))
    ok = (ok_ports and r_tx == 0 and frames_hex(b.sub.frames) == ["fba4a4fe", "fc0c3ffe"] and len(want) == 6 and bytes(got) == want and init_probe == init_stock
          and tx_gpio in wins and tx_scif in sw and comp_ok and thr_ok and dial_ok and touch_ok
          and probe_frames == {"fba4a4fe", "fc000028fe", "fc0d02fe", "fc0c3ffe", "fc000000fe", "fba3a3fe"})
    ev("stock replay", ["stock port set-up FUN_2011c458 leaves: %s" % ports,
                        "shared idle set (main/probes/common/rails.c), table compiled into panel.bin: %s" % {k: "out %04x high %04x" % v for k, v in sorted(c_table.items())},
                        "  = the model's table: %s; stock FUN_2011c458 on every pin of it: %s" % (c_table == IDLE_SET, "identical" if not idle_diff else "DIFFERS %s" % idle_diff),
                        "  stock leaves as inputs (never driven by a probe either): %s" % not_driven,
                        "stock asks for the identity with command byte 0x0D = %s in its whole-struct frame; the probe sends FC 0D 02 FE (identity bit only, no PLL-init bit 0)" % ("%02x" % stock_0d if stock_0d is not None else "?"),
                        "stock SCIF3 init FUN_20120ec4: %s" % [(b.scif3.NAMES.get(o, o), "%x" % v) for o, v in init_stock],
                        "probe sub_open():              %s" % [(b.scif3.NAMES.get(o, o), "%x" % v) for o, v in init_probe],
                        "stock FUN_2006b350(FC 0C 3F FE) -> model received %s" % frames_hex(b.sub.frames),
                        "  port writes:  %s" % [(k + str(n), "%x" % v) for k, n, v in tx_gpio],
                        "  SCIF3 writes: %s" % [(b.scif3.NAMES.get(o, o), "%x" % v) for o, v in tx_scif],
                        "probe transmit windows identical to the stock one: ports %s, SCIF3 %s" % (tx_gpio in wins, tx_scif in sw),
                        "stock FUN_2006b4e8 x %d read the model's report: %s" % (len(got), bytes(got) == want), "  %s" % bytes(got).hex(),
                        "stock main-dial set-up FUN_2008cd54 + module stop bits: %s" % dial,
                        "stock touch command tables 0x202e55bc / 0x202e55ec, first five bits: %s (+ 000 = D0 / 90)" % touch_tbl,
                        "frames the stock application composes (from its DMA transmit buffer):"] +
       ["  %-52s %s" % (k, v.hex() if v else None) for k, v in composed.items()] +
       ["frames the probe sent in display_lcd step 1: %s  (never: fb a1 / fb a2, command bytes 2..0x0A)" % sorted(probe_frames)])
    return dict(passed=ok, ports=ok_ports, tx=r_tx, rx=len(got), init_same=init_probe == init_stock, tx_ports_same=tx_gpio in wins, tx_scif_same=tx_scif in sw, stock_frames=comp_ok)


TESTS = dict(stockref=t_stockref, id=t_id, lcd0=t_lcd0, lcd1=t_lcd1, lcdargs=t_lcdargs, lcddead=t_lcddead, panel0=t_panel0, panel1=t_panel1, panel2=t_panel2,
             panelid=t_panelid, txbreak=t_txbreak, wdt=t_wdt, mismatch=t_mismatch, stockreplay=t_stockreplay)

if __name__ == "__main__":
    names = sys.argv[1:] or list(TESTS)
    res = {}
    os.makedirs(OUT, exist_ok=True)
    for n in names:
        t0 = time.time()
        try: res[n] = TESTS[n]()
        except Exception as e:
            import traceback
            res[n] = dict(passed=False, error="%s: %s" % (type(e).__name__, e), tb=traceback.format_exc().splitlines()[-8:])
        res[n]["secs"] = round(time.time() - t0, 1)
        print("%s ui/%-11s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:1200]))
        sys.stdout.flush()
    with open(os.path.join(OUT, "ui_evidence.txt"), "w") as f:
        f.write("open705 UI probes - emulation evidence (emu/uimodel/test_ui.py)\n" + "\n".join(EV) + "\n\n===== summary =====\n")
        for n, r in res.items(): f.write("%-11s %s\n" % (n, "PASS" if r.get("passed") else "FAIL"))
    print("TOTAL ui: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
