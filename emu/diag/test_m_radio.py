#!/usr/bin/env python3
"""Emulation tests of module m_radio (main/diag/m_radio.c, main/diag/M_RADIO.md): the OPERATOR application RADIO - LCD page with a
big frequency, main dial tuning with selectable step, band up / down (630 m .. 70 cm) with a per-band memory, mode and
filter cycle, AF on encoder B (DIAL-B) with a low default and a MUTE button, S-meter bar, PRE / ATT, a PTT / TX element that
only says "TX disabled", console `radio on|off|status|cfg`, autostart from \\OPEN705\\RADIO.CFG (optional own FPGA by CRC).

    DK_PREFIX=o705radio scripts/dk.sh test python3 emu/diag/test_m_radio.py [test ...]

Rig: test_m_ifdsp's receiver set (dsprig in its QEMU-like configuration + RxModel + MSharc + OpenSub = FD 14 tuning word),
the panel of rig.DBoard (touch controller, DIAL-A/B/C quadrature lines, main dial on MTU2 ch 1, key bitmap of the sub-CPU).
Expected DSP words are the stock values of test_m_ifdsp (MODES / CONTROLS), not the firmware's tables."""
import json, os, re, struct, sys, time, zlib
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import rig, dsprig, testlib
from rig import Session, ROOT
from svcemu import SDCard
import test_m_ifdsp as ti

OUT = os.path.join(ROOT, "out")
TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
def ok(cond, what, bad):
    if not cond: bad.append(what)

# touch buttons of the page (x, y centres in screen pixels): row A y 144..182, row B y 184..222, six buttons of 80 px
# the operator page (docs/UI_DESIGN.md phase 1): ten keys of 92 x 58 / 62 px, row A y 144..202, row B y 208..270, x = 96 px columns;
# a key acts on release (short) or after 0.6 s held (long: the function printed on the key). Status bar x >= 420 = the TX element.
# 0.8I (the owner's design "01 Main", main/diag/m_radio_view.c): six keys y 238..269 (MENU BAND MODE FILTER <ctx> SCOPE, 79 px pitch),
# status bar slots (MODE / FIL / AGC / P.AMP / NB-NR-MUTE / Vd / RX = the TX element), the VFO box and STEP left of the frequency
BTN = {"M_BACK": (41, 254), "M_PREV": (120, 254), "M_NEXT": (199, 254),          # MENU.LAY keys: BACK < PAGE  PAGE >
       "MENU": (41, 254), "BAND": (120, 254), "MODE": (199, 254), "FIL": (278, 254), "MUTE": (357, 254), "SPAN": (357, 254), "SCOPE": (436, 254),
       "A/B": (28, 36), "STEP": (30, 58), "AGC": (120, 11), "PRE": (180, 11), "NB": (250, 11), "TX": (465, 11)}
# 0.8J menu: MENU.LAY group tiles (4 x 3 from y 30), GROUP.LAY rows (5 x 40 px from y 32), EDIT.LAY keys
def row_scope_edges(s): return (row(s, 4).split("|") + ["", ""])[:2]
def digit_x(s): return [struct.unpack("<i", s.m.mem(s.syms["ui_freq_x"] + 4 * i, 4))[0] for i in range(s.u32("ui_freq_n"))]
def tile(g): return (60 + 119 * (g % 4), 62 + 68 * (g // 4))
def ROW(k): return (240, 32 + 40 * k + 20)
def pick(s, k):
    """the CHOICE window (08L: enumerations / on-off / images): choice k (pages of 5, ">" key)"""
    page = s.u32("rad_menu_page")
    for p in range(abs(k // 5 - page)): touch(s, (282, 254) if k // 5 > page else (198, 254))
    touch(s, ROW(k % 5))
def menu_set(s, g, i, presses, leave=True):
    """MENU -> group g -> item i (pages of 5) -> its editor: an int = the choice to pick in the CHOICE list, a string = "+" / "-"
    presses in the range editor -> OK; leave: BACK BACK to the home screen"""
    touch(s, "MENU"); touch(s, tile(g))
    for p in range(i // 5): touch(s, "M_NEXT")
    touch(s, ROW(i % 5))
    if isinstance(presses, int): pick(s, presses)
    else:
        for c in presses: touch(s, EDIT[c])
    touch(s, EDIT["OK"])
    if leave: touch(s, "M_BACK"); touch(s, "M_BACK", after=0.8)
EDIT = {"-": (79, 170), "+": (401, 170), "<": (198, 170), ">": (282, 170), "CANCEL": (120, 254), "OK": (360, 254)}
def c565(r, g, b): return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)
BG, SCOPE_FILL, SCOPE_CYAN, WF_GROUND = c565(0x0B, 0x0F, 0x14), c565(0x1F, 0x3C, 0x4C), c565(0x5C, 0xC8, 0xF5), c565(0x08, 0x10, 0x1A)
def fb565(s):
    """the frame buffer as RGB565 words, rows of 480 (no panel / backlight model in between)"""
    import struct
    g = s.board.vdc5.geometry()
    return [struct.unpack("<480H", s.m.mem(g["fb"] + y * g["stride"], 960)) for y in range(272)]
def spec_col(fb, x, y0=80, h=64):
    """height of the spectrum at column x: trace + the area under it (SCOPE view: spectrum y 80..143)"""
    # 0.8K: anti-aliased trace edges blend over the fill: count every pixel that differs from the column's background (its top
    # pixel) except the grid's rows
    grid = {y0 + h * k // 4 for k in (1, 2, 3)}
    top = fb[y0][x]
    return sum(1 for y in range(y0 + 1, y0 + h) if y not in grid and fb[y][x] != top)
# the band list the owner asked for (630 m 472-479 kHz first), default frequency and mode of each
BANDS = [("630m", 474200, "USB"), ("160m", 1850000, "LSB"), ("80m", 3700000, "LSB"), ("60m", 5357000, "USB"), ("40m", 7100000, "LSB"),
         ("30m", 10136000, "USB"), ("20m", 14200000, "USB"), ("17m", 18130000, "USB"), ("15m", 21200000, "USB"), ("12m", 24940000, "USB"),
         ("10m", 28500000, "USB"), ("6m", 50150000, "USB"), ("4m", 70200000, "USB"), ("2m", 145500000, "FM"), ("70cm", 433500000, "FM")]
MODE_CODE = {"LSB": 0x01, "USB": 0x00, "CW": 0x02, "AM": 0x0A, "FM": 0x0B}     # word 22 RX mode byte (FM FIL2 / FIL3 = 0b, stock FUN_20119bbc)
MIF = {"LSB": 0, "USB": 1, "CW": 2, "AM": 6, "FM": 7}
KEY_MULTI, KEY_AFPUSH = 1 << 1, 1 << 4      # sub_key_names: bit 1 MULTI-push, bit 4 AF/RF-SQL-push


class LateSub(ti.OpenSub):
    frames_seen = None
    """the open sub-CPU firmware that does not answer the identity request (FC 0D 02) before ident_after seconds - the radio
    2026-12-08 (DIAG07A): the autostart ran before anything had the identity, tune() gave up, the receiver stayed deaf"""
    ident_after = 0.0
    def handle(self, f):
        if self.frames_seen is None: self.frames_seen = []
        self.frames_seen.append(bytes(f).hex())
        if bytes(f[:3]) == b"\xfc\x0d\x02" and self.b.t() < self.ident_after:
            self.ident_drops = getattr(self, "ident_drops", 0) + 1; return
        return ti.OpenSub.handle(self, f)

SPAN_HZ = (48000, 24000, 12000, 6000)
def scope_frame(rxm, span, seq):
    """what OUR IF-DSP program sends for the panorama (docs/UI_DESIGN.md 4): header Cs qq 3c ff + 60 words of 4 bins, (dBFS + 160) x 2,
    bin 120 = the dial; stations at dBm - 20 dBFS on a -125 dBFS floor (a MODEL of the frames, for the CPU side)"""
    import random
    r = random.Random(seq); f = rxm.dial(); bw = SPAN_HZ[span] / 240.0
    fl = getattr(rxm, "scope_floor", -125.0)                # noise floor, dBFS
    bins = [max(0, min(255, int((fl + 160) * 2 + r.randint(-3, 3)))) for i in range(240)]
    for i in range(getattr(rxm, "scope_junk", 0)): bins[i] = 200 + r.randint(0, 55)      # 21B on the radio: garbage at the left edge
    for hz, dbm in rxm.stations:
        k = 120 + int(round((hz - f) / bw))
        if 0 <= k < 240: bins[k] = max(0, min(255, int((dbm - 20 + 160) * 2)))
    words = [((0xC0 | span) << 24) | (seq & 0xFF) << 16 | 60 << 8]
    for i in range(0, 240, 4): words.append(bins[i] << 24 | bins[i + 1] << 16 | bins[i + 2] << 8 | bins[i + 3])
    return words, bins

class ScopeSharc(ti.MSharc):
    """MSharc + the panorama frames of our program while word 6C has a rate (10 / 20 / 30 frames a second)"""
    def _tick(self):
        ti.MSharc._tick(self)
        if self.state != "running": return
        rb = self.b.rxm.b                                   # (self.b = the DSP / FPGA board; the rig board has the word decoder)
        w = rb.ifdsp.p.get(0x6C, 0); rate = (w >> 16) & 0xFF
        if not rate: return
        now = self.b.now()
        if now < getattr(self, "sc_next", 0.0): return
        self.sc_next = now + 1.0 / (10 * rate); self.sc_seq = (getattr(self, "sc_seq", 0) + 1) & 0xFF
        words, bins = scope_frame(self.b.rxm, (w >> 8) & 3, self.sc_seq)
        rb.scope_sent = getattr(rb, "scope_sent", 0) + 1
        words = words + [0] * getattr(rb, "scope_pad", 2)    # 21C / 21D: 8 pad bytes, HSK0 high until clocked out (21A / B: none)
        self.pending.extend((now + dsprig.Q_W, x) for x in words)

def new(stations=((7075000, -73.0),), flags=3, files=None, connect=True, boot_fpga=False, ident_after=0.0, scope=False, night=False):
    """test_m_ifdsp.new() with a card and boot flags of our choice; boot_fpga: dsprig's pin-level FPGA (own bitstreams load).
    09: the night rule (bootmute=1, the default) boots with AF 0 + MUTE also without a RADIO.CFG; sessions without card files
    get the pre-09 start state AF 10 / not muted back (the tests of the AF path were written on it) unless night=True -
    t_bootmute tests the rule itself"""
    s = _new(stations, flags, files, connect, boot_fpga, ident_after, scope)
    if files is None and connect and not night:
        s.m.uc.mem_write(s.syms["rad_af"], struct.pack("<i", 10)); s.m.uc.mem_write(s.syms["rad_muted"], struct.pack("<i", 0))
    return s

def _new(stations, flags, files, connect, boot_fpga, ident_after, scope):
    inner = dsprig.make_setup(qemu=not boot_fpga)
    def setup(s):
        inner(s)
        b = s.board; fb = b.dspfpga
        if not boot_fpga: fb.sharc.__class__ = ScopeSharc if scope else ti.MSharc
        fb.rxm = b.rxm = ti.RxModel(s); b.rxm.stations = list(stations)
        b.sub.fd_frames = []; b.sub.fp_words = []; b.sub.locked = 0
        b.ext[(0, 4)] = lambda: 1 if b.sub.locked else 0        # UNLK
        b.sub.__class__ = LateSub; b.sub.ident = b"O705D1100D01"; b.sub.ident_after = ident_after
    setup.__module__ = "dsprig"
    kw = {}
    if files is not None: kw["card"] = SDCard(testlib.mk_sd(files, size_mb=64))
    return Session(flags=flags, setup=setup, connect=connect, **kw)

def row(s, i): return s.m.mem(s.syms["rad_text"] + 41 * i, 41).split(b"\0")[0].decode(errors="replace")
def rows(s): return [row(s, i) for i in range(9)]
def find(s, word): return next((x for x in rows(s) if word in x), "")
def hold(s, name, after=0.6): touch(s, name, hold=1.0, after=after)          # long press
def multi(s, n):                                                             # DIAL-C (MULTI): 4 quadrature counts = one detent
    for i in range(4 * abs(n)): s.board.enc_step(2, 1 if n > 0 else -1); s.run_for(0.01)
    s.run_for(1.0)
def band_step(s, n):                                                         # 0.8I: no physical band key (MULTI is printed MULTI)
    for i in range(abs(n)): s.cmd("radio band %s" % ("up" if n > 0 else "down"))
    s.run_for(1.0)
def touch(s, name, hold=0.25, after=0.35):
    x, y = BTN[name] if isinstance(name, str) else name
    s.board.touch.touch(x, y); s.run_for(hold); s.board.touch.release(); s.run_for(after)
def key(s, bit):
    s.board.sub.set_keys(bit); s.run_for(0.5); s.board.sub.set_keys(0); s.run_for(0.5)
def p(s, op): return s.board.ifdsp.p.get(op, 0)
def words(s, op, start=0): return [w for w in s.board.dspfpga.words[start:] if w >> 24 == op]
def hz(s): return s.u32("rad_hz")
def pend(s): return bytes(s.h.rxbuf).decode(errors="replace")
def on_page(s): return s.u32("rad_page_shown") == 1
def end(s, bad):
    bad += s.problems(); bad += dsprig.idle_problems(s)
def radio_on(s, line="radio on 7074000 usb"):
    t = s.cmd(line); s.run_for(0.6)
    return t


@test
def t_on_off():
    """`radio on <Hz> <mode>`: receiver up (FPGA + IF-DSP, RF front end), page RADIO shown, LOW AF from the first operate word
    (never the stock 0x33), big frequency, S-meter refreshed 5-10 times a second; `radio status`; `radio off` = all back off"""
    s = new(); bad = []; b = s.board
    t = s.cmd("radio"); ok("radio on" in t and "radio off" in t and "radio status" in t, "usage: %s" % t[-400:], bad)
    t = s.cmd("radio status"); ok("off" in t, "status when off: %s" % t[-200:], bad)
    t = radio_on(s)
    ok("radio: on" in t and s.u32("rad_on") == 1 and b.pwrs_on, "radio on: %s" % t[-500:], bad)
    ok(on_page(s), "page RADIO not shown (ui_page %d)" % s.u32("ui_page"), bad)
    ok(p(s, 0x13) == 0x13011454 and b.sub.fp_words[-1:] == [7074000], "tuned: 13 %08x fp %s" % (p(s, 0x13), b.sub.fp_words[-3:]), bad)
    w50 = words(s, 0x50)
    ok(w50 and w50[-1] == 0x5080800A and not [w for w in w50 if w & 0xFF > 10], "AF words (default 10, never louder): %s" % ti.hx(w50), bad)
    ok("40m" in row(s, 0) and "USB" in row(s, 0) and "FIL2" in row(s, 0) and "100 Hz" in row(s, 5), "rows 0 / 5: %r %r" % (row(s, 0), row(s, 5)), bad)
    ok("7.074.000" in row(s, 1), "frequency row: %r" % row(s, 1), bad)
    ok(p(s, 0x01) & 0x4000, "USB AF gate (word 01 bit 14) not on by default: %08x" % p(s, 0x01), bad)
    ok(re.search(r"\bS9\b", find(s, "S-meter")), "S-meter row with the S9 station: %r" % find(s, "S-meter"), bad)
    ok(re.search(r">AF 10\b", row(s, 8)) and "MUTE" not in row(s, 0), "AF line: %r / %r" % (row(s, 8), row(s, 0)), bad)
    rig.ub.write_png(os.path.join(OUT, "radio_ui_main.png"), *b.framebuffer(s.m.mem))
    n0 = b.rxm.n; t0 = s.m.t(); s.run_for(2.0)
    rate = (b.rxm.n - n0) / 2.0 / (s.m.t() - t0)             # mif_service polls twice per call
    ok(5.0 <= rate <= 10.5, "S-meter refresh %.1f per second" % rate, bad)
    t = s.cmd("radio status")
    ok("USB AF on" in t and "7074000 Hz USB FIL2" in t and "AF 10" in t and "step 100 Hz" in t and "40m" in t and "S9" in t, "status: %s" % t[-500:], bad)
    t = s.cmd("radio on 7074000 usb"); ok("already on" in t, "second on: %s" % t[-200:], bad)
    t = s.cmd("radio off"); s.run_for(0.4)
    ok("radio: off" in t and s.u32("rad_on") == 0 and not b.pwrs_on, "off: %s PWRS %s" % (t[-300:], b.pwrs_on), bad)
    ok(not on_page(s), "page still shown after radio off", bad)
    t = s.cmd("ifdsp status"); ok("off" in t, "receiver after radio off: %s" % t[-200:], bad)
    for line in ("radio on 10 usb", "radio on 7074000 xyz", "radio on 500000000"):
        t = s.cmd(line); ok("usage" in t and s.u32("rad_on") == 0, "%r: %s" % (line, t[-200:]), bad)
    t = radio_on(s, "radio on 145.5 fm")
    ok(s.u32("rad_on") == 1 and hz(s) == 145500000 and s.u32("rad_mode") == MIF["FM"] and "145.500.000" in row(s, 1), "MHz form: %s %r" % (t[-300:], row(s, 1)), bad)
    rig.ub.write_png(os.path.join(OUT, "diag_radio.png"), *b.framebuffer(s.m.mem))
    s.cmd("radio off")
    ok(not b.ifdsp.errors, "word errors: %s" % b.ifdsp.errors[:3], bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, rate=round(rate, 2), rows=[x for x in rows(s) if x])


@test
def t_dial():
    """main dial (MTU2 ch 1) tunes by the step; STEP touch cycles 10 Hz / 100 Hz / 1 kHz / 10 kHz; a step lands on
    the step grid; every retune reaches the DSP (word 13) and the FPGA (tuning word through the sub-CPU)"""
    s = new(); bad = []; b = s.board
    radio_on(s)
    b.mtu.rotate(1, 5); s.run_for(0.4)
    ok(hz(s) == 7074500 and b.sub.fp_words[-1] == 7074500 and "7.074.500" in row(s, 1), "+5 x 100 Hz: %d fp %s %r" % (hz(s), b.sub.fp_words[-2:], row(s, 1)), bad)
    ok(p(s, 0x13) == 0x13011459, "word 13 %08x" % p(s, 0x13), bad)
    touch(s, "STEP"); ok(s.u32("rad_step") == 1000 and "1 kHz" in row(s, 5), "STEP -> 1 kHz: %d %r" % (s.u32("rad_step"), row(s, 5)), bad)
    b.mtu.rotate(1, -2); s.run_for(0.4)
    ok(hz(s) == 7073000, "-2 x 1 kHz from 7074500 (grid): %d" % hz(s), bad)
    key(s, KEY_MULTI); ok(s.u32("rad_step") == 1000 and "MULTI menu not available yet" in s.ram_log()[-3000:] + row(s, 5), "MULTI push: its printed function only: %d %r" % (s.u32("rad_step"), row(s, 5)), bad)
    touch(s, "STEP"); ok(s.u32("rad_step") == 10000, "STEP -> 10 kHz: %d" % s.u32("rad_step"), bad)
    b.mtu.rotate(1, 1); s.run_for(0.4)
    ok(hz(s) == 7080000, "+1 x 10 kHz from 7073000: %d" % hz(s), bad)
    touch(s, "STEP"); ok(s.u32("rad_step") == 10, "10 kHz -> 10 Hz: %d" % s.u32("rad_step"), bad)
    b.mtu.rotate(1, 3); s.run_for(0.4)
    ok(hz(s) == 7080030 and b.sub.fp_words[-1] == 7080030, "+3 x 10 Hz: %d fp %s" % (hz(s), b.sub.fp_words[-1:]), bad)
    touch(s, "STEP"); ok(s.u32("rad_step") == 100, "10 Hz -> 100 Hz: %d" % s.u32("rad_step"), bad)
    b.mtu.rotate(1, -40); s.run_for(0.5)
    ok(hz(s) == 7076100, "-40 x 100 Hz from 7080030: %d" % hz(s), bad)
    # off the page (NEXT PAGE) the receiver keeps running, the dial does not tune
    s.cmd("page 1"); s.run_for(0.4)                 # (the page's keys are all its own: leaving = `page` / POWER short / MENU > Diagnostics)
    ok(not on_page(s) and s.u32("rad_on") == 1 and b.pwrs_on, "NEXT PAGE: page %d on %d" % (s.u32("ui_page"), s.u32("rad_on")), bad)
    f0 = hz(s); b.mtu.rotate(1, 5); s.run_for(0.4)
    ok(hz(s) == f0, "dial tuned while the page is not shown: %d -> %d" % (f0, hz(s)), bad)
    s.cmd("page radio"); s.run_for(0.5)
    ok(on_page(s), "page radio", bad)
    b.mtu.rotate(1, 1); s.run_for(0.4); ok(hz(s) == f0 + 100, "dial after coming back: %d" % hz(s), bad)
    s.cmd("radio off")
    end(s, bad)
    return dict(passed=not bad, bad=bad, fp=b.sub.fp_words[-6:])


@test
def t_band():
    """BAND up / down (`radio band up|down`; 0.8I: MULTI no longer steps bands, its print is MULTI) walks the list 630 m .. 70 cm with the default frequency and mode of each band, wrapping round; the band
    left keeps its last frequency / mode in RAM; a frequency outside every band goes to the next band in that direction"""
    s = new(); bad = []; b = s.board
    radio_on(s)                                     # 7.074 USB = inside 40 m
    seen = []
    for i in range(len(BANDS)):
        band_step(s, 1)
        name, f, mode = BANDS[(5 + i) % len(BANDS)]
        if name == "40m": f, mode = 7074000, "USB"         # 40 m was left at 7.074 USB when the walk began: its memory
        seen.append((row(s, 0)[:24], hz(s)))
        ok(hz(s) == f and s.u32("rad_mode") == MIF[mode] and name in row(s, 0), "BAND+ to %s: %d mode %d %r" % (name, hz(s), s.u32("rad_mode"), row(s, 0)), bad)
        ok(p(s, 0x13) == 0x13000000 | f // 100 and (p(s, 0x22) >> 8) & 0xFF == MODE_CODE[mode], "%s words 13 %08x 22 %08x" % (name, p(s, 0x13), p(s, 0x22)), bad)
        fp = f if f < 25000000 else f % 1000000 + 25162000
        ok(b.sub.fp_words[-1] == fp, "%s FPGA word %s" % (name, b.sub.fp_words[-1:]), bad)
    ok(hz(s) == 7074000, "after a full round (40 m memory): %d" % hz(s), bad)
    # memory: 40 m keeps what it had when it was left
    b.mtu.rotate(1, -10); s.run_for(0.4); touch(s, "MODE")       # 7.073 MHz, USB -> CW
    f40, m40 = hz(s), s.u32("rad_mode")
    band_step(s, 1); ok(hz(s) == 10136000, "30 m default: %d" % hz(s), bad)
    b.mtu.rotate(1, 3); s.run_for(0.4); f30 = hz(s)
    band_step(s, -1); ok(hz(s) == f40 and s.u32("rad_mode") == m40, "40 m memory: %d mode %d, want %d %d" % (hz(s), s.u32("rad_mode"), f40, m40), bad)
    band_step(s, 1); ok(hz(s) == f30, "30 m memory: %d want %d" % (hz(s), f30), bad)
    # 630 m <- 160 m, and BAND- from 630 m wraps to 70 cm
    for i in range(5): band_step(s, -1)
    ok(hz(s) == 474200 and "630m" in row(s, 0), "630 m: %d %r" % (hz(s), row(s, 0)), bad)
    band_step(s, -1); ok(hz(s) == 433500000, "BAND- from 630 m: %d" % hz(s), bad)
    s.cmd("radio off")
    radio_on(s, "radio on 9000000 usb")             # between 40 m and 30 m
    ok("--" in row(s, 0) or "gen" in row(s, 0), "no band name outside the bands: %r" % row(s, 0), bad)
    band_step(s, 1); ok(10100000 <= hz(s) <= 10150000, "BAND+ from 9 MHz: %d" % hz(s), bad)
    s.cmd("radio off")
    radio_on(s, "radio on 9000000 usb")
    band_step(s, -1); ok(7000000 <= hz(s) <= 7200000, "BAND- from 9 MHz: %d" % hz(s), bad)
    s.cmd("radio off")
    ok(not b.ifdsp.errors, "word errors: %s" % b.ifdsp.errors[:3], bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, seen=seen)


@test
def t_mode_fil():
    """MODE cycles LSB / USB / CW / AM / FM, FIL cycles FIL1..3: the stock words of test_m_ifdsp"""
    s = new(); bad = []; b = s.board
    radio_on(s)
    for mode in ("CW", "AM", "FM", "LSB", "USB"):
        touch(s, "MODE")
        code = (p(s, 0x22) >> 8) & 0xFF
        ok(s.u32("rad_mode") == MIF[mode] and code == MODE_CODE[mode] and mode in row(s, 0), "MODE -> %s: %d code %02x %r" % (mode, s.u32("rad_mode"), code, row(s, 0)), bad)
    for fil, w20 in ((3, 0x2082B060), (1, 0x20828078), (2, 0x2082986C)):
        touch(s, "FIL")
        ok(s.u32("rad_fil") == fil and p(s, 0x20) == w20 and "FIL%d" % fil in row(s, 0), "FIL%d: %d %08x %r" % (fil, s.u32("rad_fil"), p(s, 0x20), row(s, 0)), bad)
    t = s.cmd("radio status"); ok("USB FIL2" in t, "status: %s" % t[-300:], bad)
    s.cmd("radio off")
    ok(not b.ifdsp.errors, "word errors: %s" % b.ifdsp.errors[:3], bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_af_mute():
    """AF on encoder B (DIAL-B, AF/RF-SQL) with the knob on AF (default); MUTE key = AF 0 and the AF gate closed, the S-meter keeps
    working; the AF setting is kept for unmute; `radio af` / `radio mute`; aflimit caps the AF"""
    s = new(); bad = []; b = s.board
    radio_on(s)
    for i in range(6): b.enc_step(1, +1); s.run_for(0.02)
    s.run_for(0.4)
    ok(s.u32("rad_af") == 16 and p(s, 0x50) == 0x50808010 and re.search(r">AF 16\b", row(s, 8)), "encoder B +6: %d %08x %r" % (s.u32("rad_af"), p(s, 0x50), row(s, 8)), bad)
    for i in range(20): b.enc_step(1, -1); s.run_for(0.02)
    s.run_for(0.4)
    ok(s.u32("rad_af") == 0 and p(s, 0x50) == 0x50808000, "encoder B -20 (floor 0): %d %08x" % (s.u32("rad_af"), p(s, 0x50)), bad)
    s.cmd("radio af 5")
    touch(s, "MUTE")
    ok(s.u32("rad_muted") == 1 and p(s, 0x50) == 0x50808000 and p(s, 0x52) == 0x52808000 and not p(s, 0x01) & 0x800, "MUTE: %08x %08x %08x" % (p(s, 0x50), p(s, 0x52), p(s, 0x01)), bad)
    ok("MUTE" in row(s, 0), "MUTE flag: %r" % row(s, 0), bad)
    s.run_for(0.5); ok(re.search(r"\bS9\b", find(s, "S-meter")), "S-meter while muted: %r" % find(s, "S-meter"), bad)
    for i in range(5): b.enc_step(1, +1); s.run_for(0.02)
    s.run_for(0.4); ok(s.u32("rad_af") == 10 and p(s, 0x50) == 0x50808000, "AF while muted: %d %08x" % (s.u32("rad_af"), p(s, 0x50)), bad)
    touch(s, "MUTE")
    ok(s.u32("rad_muted") == 0 and p(s, 0x50) == 0x5080800A and p(s, 0x01) & 0x800, "unmute: %08x %08x" % (p(s, 0x50), p(s, 0x01)), bad)
    t = s.cmd("radio af 300"); ok("usage" in t, "radio af 300: %s" % t[-200:], bad)
    t = s.cmd("radio af 40"); ok(s.u32("rad_af") == 40 and p(s, 0x50) == 0x50808028, "radio af 40: %s %08x" % (t[-200:], p(s, 0x50)), bad)
    t = s.cmd("radio mute"); ok(s.u32("rad_muted") == 1, "radio mute: %s" % t[-200:], bad)
    t = s.cmd("radio unmute"); ok(s.u32("rad_muted") == 0 and p(s, 0x50) == 0x50808028, "radio unmute: %s" % t[-200:], bad)
    s.cmd("radio off")
    ok(not b.ifdsp.errors, "word errors: %s" % b.ifdsp.errors[:3], bad)
    end(s, bad)
    s = new(flags=2, files={CFG: b"autostart=1\nrunall=0\nbootmute=0\naflimit=32\naf=20\n"}); b = s.board
    s.m.run(until=lambda: s.u32("rad_auto_done") == 1, max_seconds=600, chunk=20000); s.run_for(0.5)
    for i in range(40): b.enc_step(1, +1); s.run_for(0.01)
    s.run_for(0.4); ok(s.u32("rad_af") == 32 and p(s, 0x50) & 0xFF == 32, "aflimit=32: %d %08x" % (s.u32("rad_af"), p(s, 0x50)), bad)
    s.cmd("radio off"); end(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_pre_att():
    """PRE/ATT key: tap = pre-amplifier, hold = attenuator (rf_path.c) - word 27 follows the pre-amplifier; a band change switches
    both off (as `band`) and the status bar shows it"""
    s = new(); bad = []; b = s.board
    radio_on(s)
    ok("PRE" not in row(s, 0) and "ATT" not in row(s, 0), "start: %r" % row(s, 0), bad)
    touch(s, "PRE")
    ok(p(s, 0x27) == 0x27003700 and " PRE" in row(s, 0), "PRE on: %08x %r" % (p(s, 0x27), row(s, 0)), bad)
    hold(s, "PRE")
    ok(" ATT" in row(s, 0), "ATT on (hold): %r" % row(s, 0), bad)
    t = s.cmd("rfpath"); ok("preamp: ON P1" in t and "HF ATT: on" in t and s.u32("rad_on") == 1, "rfpath: %s" % t[-400:], bad)
    touch(s, "PRE"); ok(p(s, 0x27) == 0x27004A00 and " PRE" not in row(s, 0), "PRE off: %08x" % p(s, 0x27), bad)
    touch(s, "PRE"); band_step(s, 1)
    ok(" PRE" not in row(s, 0) and " ATT" not in row(s, 0) and p(s, 0x27) == 0x27004A00, "after a band change: %r %08x" % (row(s, 0), p(s, 0x27)), bad)
    t = s.cmd("rfpath"); ok("HF ATT: off" in t, "rfpath after band: %s" % t[-300:], bad)
    s.cmd("radio off")
    end(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_tx_disabled():
    """the PTT / TX element only says "TX disabled": no transmit frame, pin or word; the module's source has no transmit call"""
    s = new(); bad = []; b = s.board
    radio_on(s)
    fd0 = len(b.sub.fd_frames); w0 = len(b.dspfpga.words)
    touch(s, "TX")
    ok(s.u32("rad_tx_presses") == 1 and "TX disabled" in "".join(rows(s)), "TX touch: %d %s" % (s.u32("rad_tx_presses"), rows(s)), bad)
    ok("TX disabled" in s.ram_log()[-3000:], "no log line", bad)
    ok(s.u32("rad_on") == 1 and s.u32("tx_armed") == 0, "state after TX", bad)
    tx_fd = [f.hex() for f in b.sub.fd_frames[fd0:] if f[1] in (0x20, 0x21, 0x22, 0x30, 0x31)]
    ok(not tx_fd, "transmit gate frames: %s" % tx_fd, bad)
    ok(not [w for w in b.dspfpga.words[w0:] if w >> 24 == 0 and w & 0x00F99838], "transmit bits in word 00: %s" % ti.hx(b.dspfpga.words[w0:]), bad)
    t = s.cmd("radio tx"); ok("TX disabled" in t, "radio tx: %s" % t[-200:], bad)
    src = open(os.path.join(ROOT, "main", "diag", "m_radio.c")).read()
    code = re.sub(r"/\*.*?\*/|//[^\n]*", "", src, flags=re.S)
    hits = re.findall(r"\b(m_tx\w*|mtx\w*|mif_lend|mif_return|tx_on\w*|tx_arm\w*|tx_armed|txmod\w*|mtxm\w*|sub_tx\w*|rfp_lend|rfp_resume|SCTXS|TRAS)\b", code)
    ok(not hits and '#include "m_tx.h"' not in src, "transmit identifiers in m_radio.c: %s" % sorted(set(hits)), bad)
    s.cmd("radio off")
    end(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_console_and_runs():
    """console lines that are not the radio's own end RADIO first (like the other modules); `run ...` and RE-RUN ALL do not
    start while RADIO is on - they end it, then run; `ifdsp off` ends RADIO too; whitelisted lines keep it"""
    s = new(); bad = []; b = s.board
    radio_on(s)
    for line in ("ver", "version", "radio status", "ifdsp smeter", "rfpath", "help", "log", "report", "list", "power status", "fpga status",
                 "dsp status", "gps status", "time status", "tx status", "nosuchcommand"):
        t = s.cmd(line); ok(s.u32("rad_on") == 1 and "radio: ended" not in t, "%r ended RADIO: %s" % (line, t[-200:]), bad)
    t = s.cmd("version"); ok("Open705 diagnostics" in t, "version alias: %s" % t[-200:], bad)
    t = s.cmd("run sd")
    ok("radio: ended" in t and t.index("radio: ended") < t.index("[") and s.u32("rad_on") == 0, "run sd: %s" % t[:400], bad)
    ok(s.results(t).get("sd", ("?",))[0] == "PASS", "run sd result: %s" % t[-300:], bad)
    s.run_for(0.4); ok(not b.pwrs_on, "PWRS after the run", bad)
    radio_on(s)
    t = s.cmd("ifdsp off"); s.run_for(0.5)
    ok(s.u32("rad_on") == 0 and "RADIO off" in row(s, 0), "ifdsp off: rad_on %d %r" % (s.u32("rad_on"), row(s, 0)), bad)
    touch(s, "BAND", after=1.5)                     # on the page while off: any key starts it again (FPGA + DSP boot ~0.9 s)
    ok(s.u32("rad_on") == 1 and b.pwrs_on and hz(s) == 7074000, "ON (key): %d %d" % (s.u32("rad_on"), hz(s)), bad)
    hold(s, "MENU", after=0.8); ok(s.u32("rad_on") == 0 and not b.pwrs_on, "OFF (MENU held)", bad)
    hold(s, "MENU", after=1.5); ok(s.u32("rad_on") == 1, "ON again (MENU held)", bad)
    t = s.cmd("band 14.1"); ok("radio: ended" in t and s.u32("rad_on") == 0, "band: %s" % t[:300], bad)
    s.cmd("rfoff")
    radio_on(s)
    rc = s.u32("run_counter")
    rc0 = s.u32("run_counter")
    b.touch.touch(100, 255); s.run_for(0.3); b.touch.release(); s.run_for(0.5)       # bottom left on the RADIO page = its BAND key, never RE-RUN ALL
    ok(s.u32("run_counter") == rc0 and s.u32("rad_on") == 1, "a touch on the RADIO page started a test run", bad)
    s.cmd("page 1"); s.run_for(0.4)
    b.touch.touch(100, 255); s.run_for(0.3); b.touch.release()                       # RE-RUN ALL on the result page, RADIO running
    s.m.run(until=lambda: s.u32("run_counter") > rc and ("run %d done" % s.u32("run_counter")) in s.ram_log()[-6000:], max_seconds=2400, chunk=200000)
    s.run_for(1.0)
    log = s.ram_log()
    ok(("run %d done" % s.u32("run_counter")) in log, "the run did not end", bad)
    ok(s.u32("run_counter") > rc and s.u32("rad_on") == 0, "RE-RUN ALL: counter %d on %d" % (s.u32("run_counter"), s.u32("rad_on")), bad)
    i_end = log.rfind("radio: ended"); i_run = log.rfind("run %d" % s.u32("run_counter"))
    ok(0 <= i_end and (i_run < 0 or i_end < i_run), "RADIO not ended before the run: %d %d" % (i_end, i_run), bad)
    res = s.results(pend(s) + s.out)
    for name in ("ifdsp", "fpga", "bands", "knobs"):
        ok(res.get(name, ("?",))[0] in ("PASS", "WARN"), "%s in the run: %s" % (name, res.get(name)), bad)
    del s.h.rxbuf[:]
    end(s, bad)
    return dict(passed=not bad, bad=bad, run={k: v[0] for k, v in res.items()})


CFG = "OPEN705/RADIO.CFG"

@test
def t_autostart():
    """\\OPEN705\\RADIO.CFG: autostart=1 starts RADIO at power-on with the file's frequency / mode / AF / step / mute;
    runall=0 skips the automatic test run; no file or autostart=0: nothing starts; `radio cfg` shows the keys"""
    bad = []; res = {}
    cfg = b"# open705 RADIO\r\nautostart=1\r\nrunall=0\r\nbootmute=0\r\nfreq=14074000\r\nmode=usb\r\nfil=3\r\naf=12\r\nstep=1000\r\nbogus=7\r\n"
    s = new(flags=2, files={CFG: cfg}, stations=((14075000, -73.0),)); b = s.board
    s.m.run(until=lambda: s.u32("rad_on") == 1, max_seconds=300, chunk=20000); s.run_for(0.8)
    ok(s.u32("rad_on") == 1 and hz(s) == 14074000 and s.u32("rad_af") == 12 and s.u32("rad_step") == 1000 and s.u32("rad_fil") == 3,
       "autostart: on %d hz %d af %d step %d fil %d" % (s.u32("rad_on"), hz(s), s.u32("rad_af"), s.u32("rad_step"), s.u32("rad_fil")), bad)
    ok(s.u32("run_counter") == 0, "runall=0: a test run happened (%d)" % s.u32("run_counter"), bad)
    ok(on_page(s) and "14.074.000" in row(s, 1), "page: %r" % row(s, 1), bad)
    ok(words(s, 0x50) and not [w for w in words(s, 0x50) if w & 0xFF > 12], "AF words: %s" % ti.hx(words(s, 0x50)), bad)
    log = s.ram_log()
    ok("radio: RADIO.CFG" in log and "bogus" in log and "ICOM's FPGA" in log, "log: %s" % log[-1500:], bad)
    t = s.cmd("radio cfg"); ok("autostart=1" in t and "af=12" in t and "freq=14074000" in t, "radio cfg: %s" % t[-600:], bad)
    s.cmd("radio off"); end(s, bad)
    # muted start
    s = new(flags=2, files={CFG: b"autostart=1\nrunall=0\nbootmute=0\nmute=1\naf=30\nusbaf=0\n"})
    s.m.run(until=lambda: s.u32("rad_on") == 1, max_seconds=300, chunk=20000); s.run_for(0.6)
    ok(s.u32("rad_muted") == 1 and s.u32("rad_af") == 30 and hz(s) == 7074000, "mute=1: %d af %d hz %d" % (s.u32("rad_muted"), s.u32("rad_af"), hz(s)), bad)
    ok(not [w for w in words(s, 0x50) if w & 0xFF], "muted start sent AF: %s" % ti.hx(words(s, 0x50)), bad)
    ok(not p(s, 0x01) & 0x4000, "usbaf=0: word 01 %08x" % p(s, 0x01), bad)
    s.cmd("radio off"); end(s, bad)
    # autostart=0 (and runall=0 so that nothing runs): nothing starts
    s = new(flags=2, files={CFG: b"autostart=0\nrunall=0\n"}); s.run_for(1.0)
    ok(s.u32("rad_on") == 0 and s.u32("run_counter") == 0 and not s.board.pwrs_on, "autostart=0: on %d runs %d" % (s.u32("rad_on"), s.u32("run_counter")), bad)
    end(s, bad)
    # boot flag "no automatic run" (monitor `go`, the emulator's default here): no autostart either
    s = new(flags=3, files={CFG: b"autostart=1\nrunall=0\n"}); s.run_for(1.0)
    ok(s.u32("rad_on") == 0, "flags 3: autostart happened", bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_bootmute():
    """the owner's night rule (09): bootmute=1 - the default, also with no key in the file - starts with AF 0 and MUTE whatever
    af= / mute= say: no AF word above 0 reaches the IF-DSP; `radio cfg` and the log say so; MENU > Audio "Start muted";
    bootmute=0 gives af= / mute= back; the MUTE key / AF knob still work after it"""
    bad = []; res = {}
    for cfg in (b"autostart=1\nrunall=0\naf=30\nmute=0\n", b"autostart=1\nrunall=0\nbootmute=1\naf=30\n"):
        s = new(flags=2, files={CFG: cfg}); b = s.board
        s.m.run(until=lambda: s.u32("rad_auto_done") == 1, max_seconds=600, chunk=20000); s.run_for(0.6)
        ok(s.u32("rad_on") == 1 and s.u32("rad_af") == 0 and s.u32("rad_muted") == 1, "%r: on %d af %d muted %d" % (cfg, s.u32("rad_on"), s.u32("rad_af"), s.u32("rad_muted")), bad)
        ok(words(s, 0x50) and not [w for w in words(s, 0x50) if w & 0xFF], "%r: AF words %s" % (cfg, ti.hx(words(s, 0x50))), bad)
        ok("power-on: AF 0 and MUTE" in s.ram_log(), "no log line", bad)
        res["cfg"] = t = s.cmd("radio cfg"); ok("bootmute=1" in t and "af=30" in t, "radio cfg: %s" % t[-500:], bad)
        t = s.cmd("radio unmute"); s.run_for(0.3)
        for i in range(5): b.enc_step(1, +1); s.run_for(0.01)
        s.run_for(0.4); ok(s.u32("rad_muted") == 0 and s.u32("rad_af") == 5 and p(s, 0x50) & 0xFF == 5, "after unmute + 5 steps: %d %d %08x" % (s.u32("rad_muted"), s.u32("rad_af"), p(s, 0x50)), bad)
        s.cmd("radio off"); end(s, bad)
    s = new(night=True); radio_on(s)                    # no RADIO.CFG at all: the default bootmute=1 holds
    ok(s.u32("rad_af") == 0 and s.u32("rad_muted") == 1 and not [w for w in words(s, 0x50) if w & 0xFF], "no file: af %d muted %d %s" % (s.u32("rad_af"), s.u32("rad_muted"), ti.hx(words(s, 0x50))), bad)
    s.cmd("radio off"); end(s, bad)
    s = new(flags=2, files={CFG: b"autostart=1\nrunall=0\nbootmute=0\naf=30\nmute=0\n"})
    s.m.run(until=lambda: s.u32("rad_auto_done") == 1, max_seconds=600, chunk=20000); s.run_for(0.6)
    ok(s.u32("rad_af") == 30 and s.u32("rad_muted") == 0 and p(s, 0x50) & 0xFF == 30, "bootmute=0: af %d muted %d %08x" % (s.u32("rad_af"), s.u32("rad_muted"), p(s, 0x50)), bad)
    ok("power-on: AF 0 and MUTE" not in s.ram_log(), "bootmute=0 logged the night rule", bad)
    s.cmd("radio off"); end(s, bad)
    src = open(os.path.join(ROOT, "main", "diag", "m_settings.c")).read()
    ok('"Start muted", "bootmute"' in src and '"bootmute"' in src[src.index("managed[]"):], "menu item / managed key missing", bad)
    return dict(passed=not bad, bad=bad, res=res)


def dsp_seq(s, start=0):
    """the receiver's start-up on RSPI3: boot select .. first gate word 01841e50 (polls / reads dropped)"""
    w = ti.wire(s, start)
    i = w.index(0x02000090); j = w.index(0x01841E50, i)
    return w[i:j + 1]

@test
def t_autostart_same():
    """the autostart is the console path: the same RSPI3 words and the same FPGA tuning (FD 14) as a typed `radio on`, also
    when the sub-CPU answers its identity only seconds after power-on; the receiver hears the station"""
    bad = []
    cfg = b"autostart=1\nrunall=0\naf=10\n"
    s = new(flags=2, files={CFG: cfg}, ident_after=3.0); b = s.board
    s.m.run(until=lambda: s.u32("rad_auto_done") == 1, max_seconds=600, chunk=20000); s.run_for(1.5)
    auto = dsp_seq(s)
    ok(s.u32("rad_on") == 1 and b.sub.fp_words[:1] == [7074000], "autostart tuning: on %d fp %s drops %d" % (s.u32("rad_on"), b.sub.fp_words, getattr(b.sub, "ident_drops", 0)), bad)
    ok(getattr(b.sub, "ident_drops", 0) > 0, "the rig did not delay the identity", bad)
    ok(re.search(r"\bS9\b", find(s, "S-meter")), "autostart deaf: %r" % find(s, "S-meter"), bad)
    t = s.cmd("radio status"); ok("tuned: FPGA word 006bf0d0" in t, "status tuning line: %s" % t[-400:], bad)
    ok("radio: autostart" in s.ram_log() and "radio on 7074000 usb" in s.ram_log(), "the autostart did not go through the console line: %s" % s.ram_log()[-1500:], bad)
    s.cmd("radio off"); end(s, bad)
    s = new(night=True); b = s.board                   # (both sides with the power-on state of the night rule)
    radio_on(s)
    cons = dsp_seq(s)
    ok(auto == cons, "autostart words differ from `radio on`:\n auto %s\n cons %s" % (ti.hx(auto), ti.hx(cons)), bad)
    ok(b.sub.fp_words[:1] == [7074000], "console tuning %s" % b.sub.fp_words, bad)
    s.cmd("radio off"); end(s, bad)
    # the safety net: a receiver that lost its tuning word is tuned again by the poll
    s = new(ident_after=1e9); b = s.board
    t = radio_on(s)
    ok(not b.sub.fp_words and "NOT tuned" in t, "no identity at all: %s fp %s" % (t[-300:], b.sub.fp_words), bad)
    b.sub.ident_after = 0.0; s.run_for(3.0)
    ok(b.sub.fp_words[-1:] == [7074000] and "tuned again" in s.ram_log(), "retune: fp %s" % b.sub.fp_words, bad)
    s.cmd("radio off"); end(s, bad)
    return dict(passed=not bad, bad=bad, words=len(auto))


@test
def t_poll_switches():
    """bisecting the radio's -22 dB with RADIO (2026-12-08): `radio meter <0-10>` (S-meter polls per second, 0 = none) and
    `radio keys on|off` (sub-CPU key requests of the page) change what RADIO puts on RSPI3 / the sub-CPU link; RADIO.CFG
    meter= / keys= set them at start"""
    s = new(); bad = []; b = s.board
    radio_on(s)
    def count(sec):
        w0 = len(b.dspfpga.words); n0 = len(b.sub.frames_seen)
        s.run_for(sec)
        polls = sum(1 for w in b.dspfpga.words[w0:] if w == 0x80000000)
        keys = sum(1 for f in b.sub.frames_seen[n0:] if f.startswith("fc0b0c"))
        return polls, keys
    p, k = count(1.0); ok(p >= 10 and k >= 3, "default: %d polls %d key requests a second" % (p, k), bad)
    t = s.cmd("radio meter 0"); t += s.cmd("radio keys off")
    p, k = count(1.0); ok(p == 0 and k == 0 and "S-meter off" in find(s, "S-meter"), "quiet: %d polls %d keys %r" % (p, k, find(s, "S-meter")), bad)
    s.cmd("radio meter 2"); p, k = count(2.0); ok(6 <= p <= 10 and k == 0, "meter 2: %d polls in 2 s (2 per reading) %d keys" % (p, k), bad)
    s.cmd("radio keys on"); s.cmd("radio meter 8"); p, k = count(1.0); ok(p >= 10 and k >= 3, "back: %d %d" % (p, k), bad)
    t = s.cmd("radio meter 11"); ok("usage" in t, "meter 11: %s" % t[-200:], bad)
    s.cmd("radio off"); end(s, bad)
    s = new(flags=2, files={CFG: b"autostart=1\nrunall=0\nmeter=0\nkeys=0\n"}); b = s.board
    s.m.run(until=lambda: s.u32("rad_auto_done") == 1, max_seconds=600, chunk=20000); s.run_for(0.5)
    p, k = count(1.0); ok(p == 0 and k == 0, "cfg meter=0 keys=0: %d %d" % (p, k), bad)
    s.cmd("radio off"); end(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_adcprime():
    """ADC priming (radio 2026-12-09): ICOM's SHARC program configures the AD9266 over SPI at its boot, gated by SCS_ADC, which our
    FPGA does not pass. So before the first start on an own FPGA, RADIO boots ICOM's FPGA + DSP once (receiver on, AF 0, muted,
    about 2 s), stops it, and only then starts on the own bitstream. adcprime=1 is the default with an own fpga=; once per power-on;
    `radio prime` on demand; adcprime=0 skips it"""
    import bootrig
    own = bootrig.make_rbf(1); crc = zlib.crc32(own)
    bad = []; res = {}
    for prime in (None, 0):
        cfg = "autostart=1\nrunall=0\nfpga=\\DIAG\\OWN8.RBF\nfpgacrc=%08x\n" % crc + ("adcprime=%d\n" % prime if prime is not None else "")
        s = new(flags=2, files={CFG: cfg.encode(), "DIAG/OWN8.RBF": own}, connect=False, boot_fpga=True); b = s.board
        s.board.fpga.add("own", own)
        s.m.run(until=lambda: s.u32("rad_auto_done") == 1, max_seconds=900, chunk=20000)
        log = s.ram_log()
        icom_reads = [c for c in b.ic553.cmds if c[0] == 3 and c[1] == 0x180008]
        if prime is None:
            # (the rig's model of an own design does not run the IF-DSP: the start on it may fail here; it must come after the priming)
            i_p, i_d, i_on = log.find("radio: ADC priming: ICOM's FPGA + DSP"), log.find("radio: ADC priming done"), max(log.rfind("radio: on "), log.rfind("radio: NOT started"))
            ok(0 <= i_p < i_d < i_on, "priming lines / order: %d %d %d %s" % (i_p, i_d, i_on, log[-2500:]), bad)
            ok(icom_reads, "ICOM's FPGA was not configured from IC553 for the priming", bad)
            ok(s.u32("rad_primed") == 1 or "radio: NOT started" in log, "rad_primed", bad)
            seg = log[i_p:i_on] if i_on > i_p >= 0 else ""
            ok("rails: PWRS off" not in seg, "PWRS dropped between the priming and the own start (the ADC's 1R8VA follows 3R3V = PWRS, SM p82 / p76): %s" % seg[-800:], bad)
        else:
            ok("ADC priming" not in log and not icom_reads, "adcprime=0 primed: %s" % log[-1500:], bad)
        s.connect()
        t = s.cmd("fpga status"); ok("OWN8.RBF" in t, "own FPGA not the source after priming: %s" % t[-300:], bad)
        if prime is None:
            n = len(icom_reads)
            s.cmd("radio on"); s.run_for(0.5); s.cmd("radio off")       # (PWRS was off before it: the ADC lost its set-up -> primed again)
            ok(len([c for c in b.ic553.cmds if c[0] == 3 and c[1] == 0x180008]) == n + 1, "a start after PWRS off did not prime again", bad)
            n += 1
            t = s.cmd("radio prime"); res["prime"] = t[-300:]
            ok("ADC priming done" in t and len([c for c in b.ic553.cmds if c[0] == 3 and c[1] == 0x180008]) == n + 1, "radio prime: %s" % t[-400:], bad)
            t = s.cmd("fpga status"); ok("OWN8.RBF" in t, "source after radio prime: %s" % t[-300:], bad)
        s.cmd("fpga load icom")
        bad += s.problems()
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_raw0_retry():
    """a receiver whose S-meter stays at raw 0 for 5 s (not held, S-meter on) is restarted once, with a log line"""
    s = new(); bad = []; b = s.board
    radio_on(s)
    b.rxm.force = 0x10000000                            # status word with level 0
    s.run_for(7.0)
    log = s.ram_log()
    ok("S-meter raw 0 for 5 s" in log and s.u32("rad_on") == 1 and s.u32("rad_raw0_retries") == 1, "retry: %d %s" % (s.u32("rad_raw0_retries"), log[-1200:]), bad)
    s.run_for(7.0)
    ok(s.u32("rad_raw0_retries") == 1 and s.u32("rad_on") == 1, "retried more than once: %d" % s.u32("rad_raw0_retries"), bad)
    b.rxm.force = None
    s.cmd("radio off"); end(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_autostart_dsp():
    """RADIO.CFG dsp= / dspcrc=: the IF-DSP program from the card as the boot source (the `dsp load` path) - in the built-in
    lists or with a matching dspcrc - after the ADC priming, which itself runs ICOM's FPGA AND ICOM's DSP from IC553; otherwise
    ICOM's program; `radio status` names the IF-DSP source"""
    img = dsprig.image(); r1 = img[0x40000:0x80000]; u1 = len(r1.rstrip(b"\xff")); ldr = r1[8:8 + ((u1 - 8 + 3) & ~3)]
    fake = bytes(24) + bytes((i * 7 + 3) & 0xFF for i in range(0x1000))
    bad = []
    for name, data, crcl, good in (("SHARC_I.LDR", ldr, "", True), ("OWN.LDR", fake, "dspcrc=deadbeef\n", False)):
        cfg = "autostart=1\nrunall=0\ndsp=\\DIAG\\%s\n%s" % (name, crcl)
        s = new(flags=2, files={CFG: cfg.encode(), "DIAG/" + name: data}, connect=False, boot_fpga=True); b = s.board
        s.m.run(until=lambda: s.u32("rad_auto_done") == 1, max_seconds=900, chunk=20000); s.run_for(0.5)
        log = s.ram_log()
        if good:
            i_l, i_p, i_d = log.find("dsp load: OK SPI-slave boot from RAM"), log.find("radio: ADC priming: ICOM's FPGA + DSP"), log.find("radio: ADC priming done")
            ok(0 <= i_l < i_p < i_d and "radio: IF-DSP = \\DIAG\\SHARC_I.LDR" in log, "order load / priming: %d %d %d %s" % (i_l, i_p, i_d, log[-2000:]), bad)
            ok([c for c in b.ic553.cmds if c[0] == 3 and c[1] == 0x40008], "priming did not boot ICOM's DSP from IC553", bad)
        else:
            ok("radio: IF-DSP: \\DIAG\\OWN.LDR not used" in log and "ADC priming" not in log, "refused: %s" % log[-1500:], bad)
        ok(s.u32("rad_on") == 1, "%s: receiver not on: %s" % (name, log[-800:]), bad)
        s.connect()
        t = s.cmd("radio status")
        ok(("IF-DSP from the SD card: \\DIAG\\SHARC_I.LDR" in t) == good and (good or "IF-DSP ICOM's (IC553)" in t), "status: %s" % t[-500:], bad)
        s.cmd("radio off"); s.cmd("dsp load icom")
        bad += s.problems()
    return dict(passed=not bad, bad=bad)


@test
def t_post_restart():
    """radio 2026-12-09 (DIAG07E): the first start after power-on / priming comes up degraded (S8, SINAD 39.6 dB), every later
    start is good. restart=1 (default): about 3 s after the autostart's `radio on` (or a start with priming) one receiver
    restart with the same settings, logged "radio: post-priming restart"; restart=0: none; a plain console start: none"""
    bad = []
    for cfgl, want in ((b"autostart=1\nrunall=0\nfreq=14074000\n", 1), (b"autostart=1\nrunall=0\nrestart=0\n", 0)):
        s = new(flags=2, files={CFG: cfgl}, stations=((14075000, -73.0),)); b = s.board
        s.m.run(until=lambda: s.u32("rad_auto_done") == 1, max_seconds=600, chunk=20000)
        n0 = s.ram_log().count("boot select word 02000090")
        s.run_for(5.0)
        log = s.ram_log(); n = log.count("boot select word 02000090") - n0
        ok(log.count("radio: post-priming restart") == want and n == want and s.u32("rad_on") == 1, "%r: restarts %d boots %d on %d" % (cfgl, log.count("radio: post-priming restart"), n, s.u32("rad_on")), bad)
        if want: ok(hz(s) == 14074000 and re.search(r"\bS9\b", find(s, "S-meter")), "after the restart: %d %r" % (hz(s), find(s, "S-meter")), bad)
        s.cmd("radio off")
        radio_on(s); s.run_for(4.0)
        ok(s.ram_log().count("radio: post-priming restart") == want, "a console start restarted", bad)
        s.cmd("radio off"); end(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_rail_hold():
    """the ADC is powered from 1R8VA = IC417 LP5907 from 3R3V (EN tied to IN, SM p82), 3R3V = IC41 DC-DC enabled by PWRS (SM p76):
    every PWRS off loses ICOM's ADC set-up. RADIO holds its own PWRS reference from its start (priming included) until `radio off` /
    the OFF button / a line that ends it: the post-priming restart and the raw-0 restart never drop PWRS; `radio off` does"""
    bad = []
    s = new(flags=2, files={CFG: b"autostart=1\nrunall=0\n"}); b = s.board
    s.m.run(until=lambda: s.u32("rad_auto_done") == 1, max_seconds=600, chunk=20000)
    i0 = s.ram_log().rfind("radio: on ")
    s.run_for(5.0)
    log = s.ram_log(); seg = log[i0:]
    ok("radio: post-priming restart" in seg and "rails: PWRS off" not in seg and b.pwrs_on, "post-priming restart dropped PWRS: %s" % seg[-1200:], bad)
    b.rxm.force = 0x10000000; s.run_for(7.0); b.rxm.force = None
    seg = s.ram_log()[i0:]
    ok("S-meter raw 0 for 5 s" in seg and "rails: PWRS off" not in seg and b.pwrs_on, "raw-0 restart dropped PWRS", bad)
    t = s.cmd("radio off"); s.run_for(0.3)
    ok(not b.pwrs_on and s.u32("pwrs_refs") == 0, "radio off: PWRS %s refs %d" % (b.pwrs_on, s.u32("pwrs_refs")), bad)
    radio_on(s); hold(s, "MENU", after=0.8)
    ok(not b.pwrs_on and s.u32("pwrs_refs") == 0, "OFF (MENU held): PWRS %s refs %d" % (b.pwrs_on, s.u32("pwrs_refs")), bad)
    hold(s, "MENU", after=1.5); t = s.cmd("run sd"); s.run_for(0.3)
    ok(s.u32("rad_on") == 0 and s.u32("pwrs_refs") == 0 and not b.pwrs_on, "run sd: refs %d" % s.u32("pwrs_refs"), bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_vfo_ab():
    """VFO A/B (UI_DESIGN phase 1): A/B key swaps the two VFOs (frequency, mode, filter), A/B held = A=B, a tap on the other VFO's
    line or on the status bar swaps too; the status bar names the VFO in use"""
    s = new(); bad = []; b = s.board
    radio_on(s)
    hold(s, "A/B")                                  # A=B: B = 7.074 USB
    b.mtu.rotate(1, 10); s.run_for(0.4)            # A = 7.075
    ok(hz(s) == 7075000 and row(s, 0).startswith("A") and "7.074.000" in row(s, 5), "A after A=B and +10: %d %r %r" % (hz(s), row(s, 0), row(s, 5)), bad)
    touch(s, "MODE")                                # A: CW
    touch(s, "A/B")
    ok(hz(s) == 7074000 and s.u32("rad_mode") == MIF["USB"] and row(s, 0).startswith("B") and p(s, 0x13) == 0x13011454, "B: %d mode %d %r" % (hz(s), s.u32("rad_mode"), row(s, 0)), bad)
    ok("7.075.000" in row(s, 5) and "CW" in row(s, 5), "the other VFO's line: %r" % row(s, 5), bad)
    touch(s, (200, 88))                             # tap on the other VFO's line
    ok(hz(s) == 7075000 and s.u32("rad_mode") == MIF["CW"] and row(s, 0).startswith("A"), "back to A: %d %r" % (hz(s), row(s, 0)), bad)
    touch(s, "A/B"); ok(row(s, 0).startswith("B"), "VFO box tap: %r" % row(s, 0), bad)
    s.cmd("radio off"); end(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_band_grid():
    """BAND key = grid of the 15 bands; a tap goes to the band's stack register in use; the band in use tapped again = its next
    register (phone, data, CW presets); BAND held = next register at once; a tap on the header = back"""
    s = new(); bad = []; b = s.board
    radio_on(s)
    cell = lambda i: (48 + 96 * (i % 5), 59 + 69 * (i // 5))         # BAND.LAY: tiles 92 x 66 from y 26, pitch 96 / 69
    touch(s, "BAND"); ok(s.u32("rad_overlay") == 1 and "BAND" in row(s, 0), "grid open: %d %r" % (s.u32("rad_overlay"), row(s, 0)), bad)
    rig.ub.write_png(os.path.join(OUT, "radio_ui_grid.png"), *b.framebuffer(s.m.mem))
    touch(s, cell(6), after=1.0)
    ok(s.u32("rad_overlay") == 0 and hz(s) == 14200000 and s.u32("rad_mode") == MIF["USB"], "20 m: %d" % hz(s), bad)
    touch(s, "BAND"); touch(s, cell(6), after=1.0)
    ok(hz(s) == 14074000 and s.u32("rad_mode") == MIF["USB"], "20 m register 2 (data): %d" % hz(s), bad)
    hold(s, "BAND", after=1.0)
    ok(hz(s) == 14030000 and s.u32("rad_mode") == MIF["CW"], "BAND held = register 3 (CW): %d mode %d" % (hz(s), s.u32("rad_mode")), bad)
    b.mtu.rotate(1, 5); s.run_for(0.4); f = hz(s)
    touch(s, "BAND"); touch(s, cell(4), after=1.0); ok(7000000 <= hz(s) <= 7200000, "40 m: %d" % hz(s), bad)
    touch(s, "BAND"); touch(s, cell(6), after=1.0); ok(hz(s) == f, "20 m keeps register 3 with its last frequency: %d want %d" % (hz(s), f), bad)
    touch(s, "BAND"); touch(s, (240, 20)); ok(s.u32("rad_overlay") == 0 and hz(s) == f, "header = back", bad)
    s.cmd("radio off"); end(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_digit_step():
    """a tap on a digit of the big frequency makes it the tuning step (10 Hz .. 1 MHz); the bar under the digit follows"""
    s = new(); bad = []; b = s.board
    radio_on(s)                                     # 7.074.000: the digit cells as the firmware drew them (ui_freq_x, tabular digits)
    xs = digit_x(s)
    ok(len(xs) == 7, "digit cells: %s" % xs, bad)
    for i, st in ((3, 1000), (5, 10), (1, 100000), (0, 1000000), (4, 100)):
        touch(s, (xs[i] + 8, 50)); ok(s.u32("rad_step") == st, "tap digit %d (x %d): step %d want %d" % (i, xs[i] + 8, s.u32("rad_step"), st), bad)
    touch(s, (xs[0] + 8, 50)); b.mtu.rotate(1, 1); s.run_for(0.6)
    ok(hz(s) == 8000000, "1 MHz step: %d" % hz(s), bad)
    s.cmd("radio off"); end(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_agc_nb_nr_knob():
    """AGC key cycles FAST/MID/SLOW/OFF (hold = OFF), NB/NR key = NB (hold = NR): the stock words; AF/RF-SQL push cycles the knob
    function AF -> RF -> SQL (words 23 RF byte, squelch threshold), back to AF after 10 s idle; settings survive a restart"""
    s = new(); bad = []; b = s.board
    radio_on(s)
    touch(s, "AGC"); ok(s.u32("rad_agc") == 3 and p(s, 0x23) & 0xFF == 0x0C and "AGC-S" in row(s, 0), "AGC SLOW: %08x %r" % (p(s, 0x23), row(s, 0)), bad)
    hold(s, "AGC"); ok(s.u32("rad_agc") == 0 and not p(s, 0x00) & 0x100, "AGC OFF: %08x" % p(s, 0x00), bad)
    touch(s, "AGC"); ok(s.u32("rad_agc") == 1 and p(s, 0x00) & 0x100 and p(s, 0x23) & 0xFF == 0x02, "AGC FAST: %08x %08x" % (p(s, 0x00), p(s, 0x23)), bad)
    touch(s, "NB"); ok(s.u32("rad_nb") == 1 and p(s, 0x00) & 0x4000 and " NB" in row(s, 0), "NB: %08x" % p(s, 0x00), bad)
    hold(s, "NB"); ok(s.u32("rad_nr") == 1 and p(s, 0x00) & 0x2000 and " NR" in row(s, 0), "NR: %08x" % p(s, 0x00), bad)
    key(s, KEY_AFPUSH); ok(s.u32("rad_kfn") == 1 and ">RF" in row(s, 8), "knob -> RF: %r" % row(s, 8), bad)
    for i in range(5): b.enc_step(1, -1); s.run_for(0.02)
    s.run_for(0.4); ok(s.u32("rad_rf") == 235 and (p(s, 0x23) >> 8) & 0xFF == 235, "RF 235: %d %08x" % (s.u32("rad_rf"), p(s, 0x23)), bad)
    key(s, KEY_AFPUSH); ok(s.u32("rad_kfn") == 2 and ">SQL" in row(s, 8), "knob -> SQL: %r" % row(s, 8), bad)
    for i in range(5): b.enc_step(1, +1); s.run_for(0.02)
    s.run_for(0.4); ok(s.u32("rad_sql") == 20 and "SQL 20" in row(s, 8), "SQL 20: %r" % row(s, 8), bad)
    s.run_for(10.5); ok(s.u32("rad_kfn") == 0 and ">AF" in row(s, 8), "knob back to AF after 10 s: %r" % row(s, 8), bad)
    s.cmd("radio off"); radio_on(s)
    ok(p(s, 0x00) & 0x6000 == 0x6000 and (p(s, 0x23) >> 8) & 0xFF == 235 and p(s, 0x23) & 0xFF == 0x02, "settings after a restart: %08x %08x" % (p(s, 0x00), p(s, 0x23)), bad)
    s.cmd("radio off")
    ok(not b.ifdsp.errors, "word errors: %s" % b.ifdsp.errors[:3], bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_menu_theme():
    """0.8J MENU: group tiles -> a group's items -> the value editor (big - / +, OK, CANCEL): backlight (sub-CPU FC 00 + the
    power-save level), theme DAY -> NIGHT (backlight 10), dial speed, S-meter readings, the Diagnostics pages, Receiver off; Transmit
    is a read-only line (DISABLED)"""
    s = new(); bad = []; b = s.board
    radio_on(s)
    touch(s, "MENU"); ok(s.u32("rad_overlay") == 2 and row(s, 0).startswith("MENU") and "Display" in row(s, 1), "menu open: %r %r" % (row(s, 0), row(s, 1)), bad)
    rig.ub.write_png(os.path.join(OUT, "radio_ui_menu.png"), *b.framebuffer(s.m.mem))
    touch(s, tile(0)); ok(cur(s) == "GROUP" and row(s, 1).startswith("Backlight 60 %"), "Display group: %s %r" % (cur(s), row(s, 1)), bad)
    rig.ub.write_png(os.path.join(OUT, "radio_ui_group.png"), *b.framebuffer(s.m.mem))
    touch(s, ROW(0)); ok(cur(s) == "CHOICE" and "Backlight" in row(s, 0) and "* now" in row(s, 5), "choice window: %s %r %r" % (cur(s), row(s, 0), row(s, 5)), bad)
    rig.ub.write_png(os.path.join(OUT, "radio_ui_choice.png"), *b.framebuffer(s.m.mem))
    pick(s, 5); ok(s.u32("rad_bl") == 100 and s.u32("pw_bl_full") == 100, "backlight 100: %d %d" % (s.u32("rad_bl"), s.u32("pw_bl_full")), bad)
    pick(s, 4); ok(s.u32("rad_bl") == 60, "backlight 60: %d" % s.u32("rad_bl"), bad)
    touch(s, EDIT["OK"]); ok(cur(s) == "GROUP", "OK = back to the group: %s" % cur(s), bad)
    touch(s, ROW(1)); pick(s, 1); touch(s, EDIT["OK"])
    ok(s.u32("rad_night") == 1 and s.u32("rad_bl") == 10, "night: %d bl %d" % (s.u32("rad_night"), s.u32("rad_bl")), bad)
    touch(s, "M_BACK"); touch(s, tile(2)); touch(s, ROW(2)); pick(s, 1); touch(s, EDIT["OK"])
    ok(s.u32("rad_dialdiv") == 2, "dial speed: %d" % s.u32("rad_dialdiv"), bad)
    touch(s, "M_BACK"); touch(s, tile(4)); touch(s, ROW(3)); pick(s, 2); touch(s, EDIT["OK"])
    ok(s.u32("rad_meter_hz") == 4, "S-meter readings: %d" % s.u32("rad_meter_hz"), bad)
    touch(s, "M_BACK"); touch(s, tile(1)); touch(s, ROW(0))           # Audio > AF at start: a range -> the - / + editor, held = repeat
    ok(cur(s) == "EDIT", "a range opens the -/+ editor: %s" % cur(s), bad)
    rig.ub.write_png(os.path.join(OUT, "radio_ui_edit.png"), *b.framebuffer(s.m.mem))
    touch(s, EDIT["+"], hold=1.5); n = s.u32("rad_menu_page")
    t = row(s, 1); ok(re.match(r"\d+", t) and int(re.match(r"\d+", t).group(0)) >= 14, "auto-repeat: AF at start %r (from 10)" % t, bad)
    touch(s, EDIT["CANCEL"])
    touch(s, "M_BACK"); touch(s, "M_BACK", after=0.8); ok(s.u32("rad_overlay") == 0 and cur(s) == "MAIN", "BACK BACK: home", bad)
    rig.ub.write_png(os.path.join(OUT, "radio_ui_night.png"), *b.framebuffer(s.m.mem))
    b.mtu.rotate(1, 4); s.run_for(0.5); ok(hz(s) == 7074200, "dial speed 1/2: 4 counts = 2 steps: %d" % hz(s), bad)
    tx0 = s.u32("rad_tx_presses")
    touch(s, "MENU"); touch(s, tile(2)); touch(s, "M_NEXT"); touch(s, "M_NEXT"); touch(s, ROW(0))     # Receiver page 3: Transmit
    ok(cur(s) == "GROUP" and "DISABLED" in row(s, 1) and s.u32("rad_tx_presses") == tx0, "Transmit read-only: %s %r" % (cur(s), row(s, 1)), bad)
    touch(s, "M_BACK"); touch(s, tile(9)); touch(s, ROW(0)); s.run_for(0.4)
    ok(s.u32("ui_page") == 0 and s.u32("rad_on") == 1, "Diagnostics: page %d" % s.u32("ui_page"), bad)
    s.cmd("page radio"); s.run_for(0.5)
    touch(s, "MENU"); touch(s, tile(2)); touch(s, "M_NEXT"); touch(s, ROW(4), after=0.8)     # Receiver = item 9
    ok(s.u32("rad_on") == 0 and not b.pwrs_on, "menu Receiver off", bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_scope():
    """phase 2 (docs/UI_DESIGN.md 4), CPU side against the frame spec: the panorama only with OUR IF-DSP program (word 6C never to
    ICOM's); menu Scope / `radio scope`: 6C rr ss aa; frames (class C, 60 words) drawn as spectrum (2 px a bin) + waterfall; SPAN
    key = span code; a tap on the spectrum tunes there (snapped to the step); SCOPE key = off (6C000000), main view back"""
    s = new(stations=((14075000, -73.0),), scope=True); bad = []; b = s.board; m = s.m
    radio_on(s, "radio on 14074000 usb")
    n0 = len(words(s, 0x6C))
    t = s.cmd("radio scope on"); ok("needs our IF-DSP" in t and len(words(s, 0x6C)) == n0 and s.u32("rad_scope") == 0, "ICOM's DSP: %s" % t[-200:], bad)
    import struct
    m.uc.mem_write(s.syms["mb_dsp_len"], struct.pack("<I", 58584)); m.uc.mem_write(s.syms["mb_dsp_crc"], struct.pack("<I", 0x357B5A7D))   # as after dsp= 19B
    touch(s, "MENU"); touch(s, tile(3))                                # the Scope group
    ok(row(s, 1).startswith("Scope off"), "Scope group: %s" % rows(s), bad)
    touch(s, ROW(0)); pick(s, 1); s.run_for(1.2)                       # Scope: on (the choice window; the SCOPE screen opens)
    ok(s.u32("rad_scope") == 1 and p(s, 0x6C) == 0x6C020001, "scope on: %d %08x" % (s.u32("rad_scope"), p(s, 0x6C)), bad)
    f0 = s.u32("rad_scope_frames"); s.run_for(1.0); nf = s.u32("rad_scope_frames") - f0
    ok(12 <= nf <= 24, "frames drawn in 1 s at 20/s: %d (sent %d)" % (nf, getattr(b, "scope_sent", 0)), bad)
    bins = list(s.m.mem(s.syms["rad_scope_bins"], 240))
    ok(bins.index(max(bins)) == 125 and max(bins) == 134, "peak bin %d value %d (station +1 kHz, 200 Hz a bin)" % (bins.index(max(bins)), max(bins)), bad)
    w, h, px = b.framebuffer(s.m.mem); fb = fb565(s)
    col = lambda x: spec_col(fb, x)
    ok(s.u32("rad_view") == 1 and col(250) > col(100) + 15, "SCOPE view, spectrum column at the station %d vs floor %d" % (col(250), col(100)), bad)
    ok(fb[144][250] != fb[144][100], "waterfall row: %04x vs %04x" % (fb[144][250], fb[144][100]), bad)
    ok("14.074.000" in row(s, 1) and "SPAN 48 kHz" in row(s, 2), "text rows: %r %r" % (row(s, 1), row(s, 2)), bad)
    ok(re.search(r"\bS9\b", row(s, 8)), "S-meter with frames (and their pad words) on the link: %r" % row(s, 8), bad)
    pads = s.u32("mif_scope_pad_words"); ok(abs(pads - 2 * s.u32("rad_scope_frames")) <= 4, "pad words read by the frame reader: %d for %d frames" % (pads, s.u32("rad_scope_frames")), bad)
    ok(not s.ram_log().count("refused"), "words refused", bad)
    rig.ub.write_png(os.path.join(OUT, "radio_ui_scope.png"), w, h, px)
    touch(s, "SPAN", after=0.8)                     # SPAN: 24 kHz, 100 Hz a bin
    s.run_for(0.6); bins = list(s.m.mem(s.syms["rad_scope_bins"], 240))
    ok(p(s, 0x6C) == 0x6C020101 and bins.index(max(bins)) == 130, "span 1: %08x peak %d" % (p(s, 0x6C), bins.index(max(bins))), bad)
    touch(s, (261, 110), after=0.8)                 # tap the station in the spectrum
    ok(hz(s) == 14075000, "tune from the scope: %d" % hz(s), bad)
    touch(s, "SCOPE", after=0.8)                    # MAIN: the main view, the panorama keeps running in its strip
    f0 = s.u32("rad_scope_frames"); s.run_for(0.5); fb = fb565(s)
    ok(s.u32("rad_view") == 0 and s.u32("rad_scope") == 1 and s.u32("rad_scope_frames") > f0 and "step" in row(s, 5), "main view: %d %d %r" % (s.u32("rad_view"), s.u32("rad_scope"), row(s, 5)), bad)
    ok(spec_col(fb, 241, 148, 50) > spec_col(fb, 100, 148, 50) + 10, "main view strip: station %d floor %d" % (spec_col(fb, 241, 148, 50), spec_col(fb, 100, 148, 50)), bad)
    rig.ub.write_png(os.path.join(OUT, "radio_ui_main_scope.png"), *b.framebuffer(s.m.mem))
    t = s.cmd("radio scope off"); s.run_for(0.4)
    ok(s.u32("rad_scope") == 0 and p(s, 0x6C) == 0x6C000000, "scope off: %d %08x %s" % (s.u32("rad_scope"), p(s, 0x6C), t[-100:]), bad)
    s.cmd("radio off")
    b.ifdsp.errors[:] = [e for e in b.ifdsp.errors if "opcode 6c" not in e]
    ok(not b.ifdsp.errors, "word errors: %s" % b.ifdsp.errors[:3], bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, frames=nf)


@test
def t_pbt():
    """WIDTH / SHIFT of the pass band on the PBT knob (DIAL-A): shift 25 Hz a count, PBT push = width 50 Hz a count; word 20 = the
    -6 dB edges (dsp/RADIO_TEST.md: ((lo + 8000) / 25) << 9 | hi / 25, the stock shape bit kept); FILTER / MODE = back to the
    filter's edges; `radio width` / `radio shift`; CW: not yet (message)"""
    s = new(); bad = []; b = s.board
    radio_on(s)                                     # USB FIL2: 300..2700
    for i in range(4): b.enc_step(0, +1); s.run_for(0.02)
    s.run_for(0.5)
    ok(s.u32("rad_shift") == 100 and p(s, 0x20) == 0x2082A070, "shift +100: %d %08x (want 2082a070 = 400..2800)" % (s.u32("rad_shift"), p(s, 0x20)), bad)
    ok(">S100" in row(s, 5) and "W0" in row(s, 5), "row 5: %r" % row(s, 5), bad)
    key(s, 1 << 0); ok(s.u32("rad_pbt_fn") == 1, "PBT push -> width", bad)
    for i in range(8): b.enc_step(0, -1); s.run_for(0.02)
    s.run_for(0.5)
    ok(s.u32("rad_width") == 2000 and p(s, 0x20) == 0x2082B068, "width 2000: %d %08x (want 2082b068 = 600..2600)" % (s.u32("rad_width"), p(s, 0x20)), bad)
    touch(s, "FIL"); touch(s, "FIL"); touch(s, "FIL")                     # FIL3, FIL1, FIL2: the filter's edges again
    ok(s.u32("rad_width") == 0 and s.u32("rad_shift") == 0 and p(s, 0x20) == 0x2082986C, "back to FIL2: %08x" % p(s, 0x20), bad)
    t = s.cmd("radio width 1800"); ok(p(s, 0x20) == 0x2082B060, "radio width 1800: %s %08x (want 2082b060 = 600..2400)" % (t[-150:], p(s, 0x20)), bad)
    t = s.cmd("radio shift -200"); ok(s.u32("rad_shift") == 0xFFFFFF38 and "shift -200" in t, "radio shift -200: %s" % t[-150:], bad)
    s.cmd("radio mode cw"); t = s.cmd("radio width 500"); ok("SSB and AM only" in t, "CW: %s" % t[-150:], bad)
    s.cmd("radio off")
    ok(not b.ifdsp.errors, "word errors: %s" % b.ifdsp.errors[:3], bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_autostart_dsp20():
    """the coordinator's 08D check: RADIO.CFG dsp=\\DIAG\\O705RX20B.LDR dspcrc=c017d615 passes every gate (format, CRC in the own
    allow-list, trial boot) and becomes the IF-DSP source before RADIO starts (the real file from out/ifdsp/radio)"""
    ldr = open(os.path.join(ROOT, "out", "ifdsp", "radio", "O705RX20B.LDR"), "rb").read()
    cfg = b"autostart=1\nrunall=0\ndsp=\\DIAG\\O705RX20B.LDR\ndspcrc=c017d615\n"
    bad = []
    s = new(flags=2, files={CFG: cfg, "DIAG/O705RX20B.LDR": ldr}, connect=False, boot_fpga=True); b = s.board
    b.sharc.need = len(ldr)
    s.m.run(until=lambda: s.u32("rad_auto_done") == 1, max_seconds=900, chunk=20000); s.run_for(0.5)
    log = s.ram_log()
    ok("O705RX20B.LDR 61228 bytes of stream, crc32 c017d615: open705 dsp_conv 20B" in log, "allow-list line: %s" % log[-2500:], bad)
    ok("dsp load: OK SPI-slave boot from RAM" in log and "radio: IF-DSP = \\DIAG\\O705RX20B.LDR (crc32 c017d615)" in log, "trial / source: %s" % log[-2500:], bad)
    s.connect(); t = s.cmd("dsp status"); ok("O705RX20B.LDR" in t and "c017d615" in t, "dsp status: %s" % t[-300:], bad)
    s.cmd("radio off"); s.cmd("dsp load icom")
    bad += s.problems()
    return dict(passed=not bad, bad=bad)


@test
def t_meter_step():
    """the mechanical meter movement (owner request 2026-12-09: simulate the behaviour of a mechanical meter): the firmware's own needle
    model, th'' = w0^2 (target - th) - 2 zeta w0 th' at a fixed 100 Hz, mid-scale steps 0.1 -> 0.7 and back (`radio meter test`):
    ANALOG rise 10-90 % 0.18..0.30 s with 3..5 % overshoot and 2 % settling < 0.7 s; FAST < 0.13 s, 3..5.5 %; SLOW 0.35..0.65 s,
    1.5..3.5 %; the fall has the same dynamics (a real movement)"""
    s = new(); bad = []; res = {}
    t = s.cmd("radio meter test")
    for name, rlo, rhi, olo, ohi, smax in (("FAST", 50, 130, 30, 55, 300), ("ANALOG", 180, 300, 30, 50, 700), ("SLOW", 350, 650, 15, 35, 1300)):
        for direction in ("0.1 -> 0.7", "0.7 -> 0.1"):
            m = re.search(r"meter %s step %s: \w+ \S+ %% (\d+) ms, \w+ (\d+)\.(\d) %%, settling 2 %% (\d+) ms" % (name, direction), t)
            if not m: bad.append("no line for %s %s: %s" % (name, direction, t[-800:])); continue
            r, o, st = int(m.group(1)), int(m.group(2)) * 10 + int(m.group(3)), int(m.group(4))
            res["%s %s" % (name, direction)] = (r, o / 10.0, st)
            ok(rlo <= r <= rhi and olo <= o <= ohi and st <= smax, "%s %s: rise %d ms overshoot %.1f %% settling %d ms" % (name, direction, r, o / 10.0, st), bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_smeter_cal():
    """S-meter calibration, IARU R1 (docs/SMETER_CAL.md): the firmware's table by frequency row (edges), dBm = raw / 5.175 + OFF
    - PRE + ATT, the floor below raw 30 (shown, not extrapolated), the S-unit text (S9 = -73 dBm < 30 MHz, -93 dBm from 30 MHz,
    6 dB an S-unit, dB above S9), the meter scale; live: `radio status`, the page row and the dBm readout"""
    s = new(stations=((14075000, -73.0),)); bad = []; res = {}
    def calc(line):
        t = s.cmd("radio smeter calc " + line)
        m = re.search(r"row (\d+), (<?)(-?\d+\.\d) dBm = (<?)(S\S+) \(scale (\d+)\)", t)
        if not m: bad.append("calc %s: %s" % (line, t[-300:])); return None
        return int(m.group(1)), float(m.group(3)), m.group(4) == "<", m.group(5), int(m.group(6))
    for hz, want_row in ((99999, 0), (100000, 1), (299999, 1), (300000, 2), (999999, 2), (1000000, 3), (2499999, 3), (2500000, 4), (4999999, 4),
                    (5000000, 5), (8499999, 5), (8500000, 6), (11999999, 6), (12000000, 7), (16999999, 7), (17000000, 8), (23999999, 8),
                    (24000000, 9), (29999999, 9), (30000000, 10), (59999999, 10), (60000000, 11), (99999999, 11), (100000000, 12),
                    (299999999, 12), (300000000, 13), (470000000, 13)):
        r = calc("%d 100" % hz); ok(r and r[0] == want_row, "row of %d Hz: %s want %d" % (hz, r, want_row), bad)
    r = calc("14074000 253"); ok(r and r[1] == -62.6 and r[3] == "S9+10" and 138 <= r[4] <= 143, "14.074 raw 253: %s" % (r,), bad)
    r = calc("14074000 253 pre"); ok(r and r[1] == -73.0 and r[3] == "S9", "PRE term (10.4 dB): %s" % (r,), bad)
    r = calc("14074000 253 att"); ok(r and r[1] == -42.7 and r[3] == "S9+30", "ATT term (19.9 dB): %s" % (r,), bad)
    r = calc("145000000 253 att"); ok(r and r[1] == -75.1, "V/UHF: no attenuator term: %s" % (r,), bad)
    r = calc("70000 253 pre"); ok(r and r[1] == -52.3, "70 kHz: PRE -2.7 dB (it lowers the reading: + 2.7 dB to the dBm): %s" % (r,), bad)
    r = calc("7074000 10"); ok(r and r[2] and r[1] == -105.3, "below raw 30: the floor reading, marked: %s" % (r,), bad)
    for hz, dbm, want in ((14074000, -121, "S1"), (14074000, -73, "S9"), (14074000, -53, "S9+20"), (14074000, -13, "S9+60"), (14074000, -79, "S8"),
                          (14074000, -127, "S0"), (145000000, -141, "S1"), (145000000, -93, "S9"), (145000000, -53, "S9+40"), (29999999, -93, "S6"),
                          (30000000, -93, "S9")):
        t = s.cmd("radio smeter text %d %d" % (hz, dbm)); m = re.search(r"= (S\S+) \(scale (\d+)\)", t)
        res["%d %d" % (hz, dbm)] = m.group(1) if m else t[-120:]
        ok(m and m.group(1) == want, "%d Hz %d dBm: %s want %s" % (hz, dbm, t[-150:], want), bad)
    t = s.cmd("radio smeter text 14074000 -73"); ok("(scale 120)" in t, "S9 on the scale = 120: %s" % t[-100:], bad)
    t = s.cmd("radio smeter text 14074000 -13"); ok("(scale 241)" in t, "S9+60 = 241: %s" % t[-100:], bad)
    # live: the rig's station -73 dBm -> raw 253 (its law) -> -62.6 dBm with the 14 MHz row
    radio_on(s, "radio on 14074000 usb"); s.run_for(1.0)
    t = s.cmd("radio status"); ok("S-meter S9+10 -62.6 dBm IARU R1" in t and "row 7" in t, "status: %s" % t[-500:], bad)
    ok("S9+10" in row(s, 8), "page: %r" % row(s, 8), bad)
    s.cmd("radio smeter dbm"); s.run_for(0.5); ok("S9+10 -63dBm" in row(s, 8), "dBm readout: %r" % row(s, 8), bad)
    s.cmd("radio off"); end(s, bad)
    s = new(flags=2, files={CFG: b"autostart=1\nrunall=0\nsmeterdbm=1\n"})
    s.m.run(until=lambda: s.u32("rad_auto_done") == 1, max_seconds=600, chunk=20000)
    ok(s.u32("rad_dbm") == 1, "RADIO.CFG smeterdbm=1", bad)
    s.cmd("radio off"); end(s, bad)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_meter_live():
    """the S-meter needle follows a level step with the ANALOG dynamics although readings come only 8 times a second (each reading
    is a step target); the bar's tip is the needle; tap on the meter cycles S -> Po -> SWR -> ALC -> COMP -> Id -> Vd; transmit
    meters show test values only (`radio meterval`), idle otherwise; NEEDLE style on an arc; RADIO.CFG meterdyn / meterstyle / pep"""
    s = new(stations=((14075000, -130.0),)); bad = []; b = s.board
    radio_on(s, "radio on 14074000 usb"); s.run_for(1.0)
    pm = lambda m=0: struct.unpack("<i", s.m.mem(s.syms["rad_needle_pm"] + 4 * m, 4))[0]
    import struct
    p0 = pm(); b.rxm.stations = [(14075000, -53.0)]                # S9+20: scale about 160 -> 0.63
    trace = []
    for i in range(75): s.run_for(0.02); trace.append((round(0.02 * (i + 1), 2), pm()))
    final = trace[-1][1]; peak = max(v for t, v in trace)
    t10 = next(t for t, v in trace if v >= p0 + 0.1 * (final - p0)); t90 = next(t for t, v in trace if v >= p0 + 0.9 * (final - p0))
    ok(650 <= final <= 760, "final position %d per mille (rig -53 dBm = raw 355 = -43 dBm calibrated = S9+30 = 0.71)" % final, bad)
    ok(0.12 <= t90 - t10 <= 0.45 and peak <= final + 0.09 * (final - p0) + 5, "live rise %.2f s, peak %d final %d" % (t90 - t10, peak, final), bad)
    ok(abs(s.u32("rad_bar_px") - final * 412 // 1000) <= 12, "bar tip %d vs needle %d" % (s.u32("rad_bar_px"), final), bad)
    rig.ub.write_png(os.path.join(OUT, "radio_ui_meter_bar.png"), *b.framebuffer(s.m.mem))
    # tap on the meter: the next meter; transmit meters idle, test values move them (no transmit anywhere)
    touch(s, (240, 108)); ok(s.u32("rad_meter_sel") == 1 and row(s, 6).startswith("Po"), "tap -> Po: %d %r" % (s.u32("rad_meter_sel"), row(s, 6)), bad)
    ok(pm(1) < 20 and "Po 0.0W" in row(s, 8), "Po idle in receive: %d %r" % (pm(1), row(s, 8)), bad)
    s.cmd("radio meterval po 50"); s.run_for(1.2)
    ok(470 <= pm(1) <= 530 and "Po 5.0W" in row(s, 8), "Po 5 W test value: %d %r %s" % (pm(1), row(s, 8), rows(s)), bad)
    s.cmd("radio meterval swr 20"); s.cmd("radio metersel swr"); s.run_for(1.2)
    ok(300 <= pm(2) <= 370 and "SWR 2.0" in row(s, 8), "SWR 2.0 = reflection 0.33: %d %r" % (pm(2), row(s, 8)), bad)
    s.cmd("radio metersel vin"); s.run_for(3.0)                         # 0.8L: our DC-jack meter is "Vin" (ICOM's Vd = the PA supply)
    ok("Vin " in row(s, 8) and "Vin 0.0V" not in row(s, 8) and pm(6) > 100, "Vin live (the DC jack, sampled every 2 s): %r %d" % (row(s, 8), pm(6)), bad)
    s.cmd("radio metersel s"); t = s.cmd("radio meterstyle needle"); s.run_for(1.0)
    w, h, px = b.framebuffer(s.m.mem); fb = fb565(s)
    lit = sum(1 for y in range(102, 132) for x in range(120, 380) if fb[y][x] != BG)
    ok(s.u32("rad_meter_style") == 1 and lit > 150, "needle drawn: style %d, %d lit pixels" % (s.u32("rad_meter_style"), lit), bad)
    rig.ub.write_png(os.path.join(OUT, "radio_ui_meter_needle.png"), w, h, px)
    s.cmd("radio metersel po"); s.run_for(1.0); rig.ub.write_png(os.path.join(OUT, "radio_ui_meter_needle_po.png"), *b.framebuffer(s.m.mem))
    s.cmd("radio off"); end(s, bad)
    s = new(flags=2, files={CFG: b"autostart=1\nrunall=0\nmeterdyn=slow\nmeterstyle=needle\npep=1\n"})
    s.m.run(until=lambda: s.u32("rad_auto_done") == 1, max_seconds=600, chunk=20000); s.run_for(0.5)
    ok(s.u32("rad_meter_dyn") == 2 and s.u32("rad_meter_style") == 1 and s.u32("rad_pep") == 1, "RADIO.CFG meter keys: %d %d %d" % (s.u32("rad_meter_dyn"), s.u32("rad_meter_style"), s.u32("rad_pep")), bad)
    s.cmd("radio off"); end(s, bad)
    return dict(passed=not bad, bad=bad, trace=trace[::5])


@test
def t_scope_ref():
    """08F (radio, 21B): with no signal the noise sat below the fixed -130 dBFS floor - black trace and waterfall. Automatic
    reference = the median of the bins (smoothed) - 6 dB: the noise is visible near the bottom and the waterfall's dark blue;
    SPAN held = REF +10 dB steps (also the menu); garbage in the first bins (21B) replaced by the median (menu "Scope edge")"""
    import struct
    s = new(stations=((14075000, -103.0),), scope=True); bad = []; b = s.board; m = s.m
    b.rxm.scope_floor = -150.0; b.rxm.scope_junk = 10
    radio_on(s, "radio on 14074000 usb")
    m.uc.mem_write(s.syms["mb_dsp_len"], struct.pack("<I", 75404)); m.uc.mem_write(s.syms["mb_dsp_crc"], struct.pack("<I", 0x15F18E43))
    s.cmd("radio scope on"); s.run_for(2.0)
    fl = struct.unpack("<i", s.m.mem(s.syms["rad_scope_floor"], 4))[0]
    ok(abs(fl - (20 - 12)) <= 4, "floor %d (noise 20 - 12)" % fl, bad)
    w, h, px = b.framebuffer(s.m.mem); fb = fb565(s)
    col = lambda x: spec_col(fb, x)
    ok(1 <= col(100) <= 12, "noise column visible near the bottom: %d px" % col(100), bad)
    ok(fb[144][100] != WF_GROUND, "waterfall noise above the ground colour: %04x" % fb[144][100], bad)
    ok(col(250) > col(100) + 20, "station -103 dBm (-123 dBFS) stands out: %d vs %d" % (col(250), col(100)), bad)
    bins = list(s.m.mem(s.syms["rad_scope_bins"], 240))
    ok(max(bins[:16]) <= max(bins[16:40]) and col(10) <= col(100) + 6, "left-edge junk clipped: %s / col %d" % (bins[:12], col(10)), bad)
    rig.ub.write_png(os.path.join(OUT, "radio_ui_scope_ref.png"), w, h, px)
    menu_set(s, 3, 10, "++"); s.run_for(1.0)                             # MENU > Scope > REF offset +5 +5 (0.8J: SPAN held = SPEED)
    fl2 = struct.unpack("<i", s.m.mem(s.syms["rad_scope_floor"], 4))[0]
    ok(s.u32("rad_scope_ref") == 10 and fl2 - fl >= 18, "menu REF +10: floor %d -> %d" % (fl, fl2), bad)
    s.run_for(5.0); ok("REF +10 dB" in row(s, 2), "row 2: %r" % row(s, 2), bad)       # (the header shows messages for 5 s)
    s.cmd("radio off")
    b.ifdsp.errors[:] = [e for e in b.ifdsp.errors if "opcode 6c" not in e]
    end(s, bad)
    return dict(passed=not bad, bad=bad, floor=fl)


@test
def t_scope_zoom():
    """panorama zoom with one touch (resistive panel: no pinch, docs/TOUCH_MULTITOUCH.md); MULTI does not zoom (0.8I: physical
    keys do their printed function only); short tap = tune; double tap = zoom in around the tapped frequency;
    hold 400 ms then drag up / down = zoom in / out (24 px a step); a sample jumping > 40 px is ignored; the band stays"""
    import struct
    s = new(stations=((14075000, -73.0),), scope=True); bad = []; b = s.board; m = s.m
    b.scope_pad = 0                                 # (frames of 21A / 21B: no pad words)
    radio_on(s, "radio on 14074000 usb")
    m.uc.mem_write(s.syms["mb_dsp_len"], struct.pack("<I", 61228)); m.uc.mem_write(s.syms["mb_dsp_crc"], struct.pack("<I", 0xC017D615))
    s.cmd("radio scope on"); s.run_for(0.5)
    span = lambda: (p(s, 0x6C) >> 8) & 0xFF
    # 0.8I: MULTI does only what its print says (the MULTI menu: not available yet) - no zoom, no band change
    for i in range(4): b.enc_step(2, +1); s.run_for(0.01)
    s.run_for(0.5); ok(span() == 0 and hz(s) == 14074000 and "MULTI menu not available yet" in s.ram_log()[-2000:], "MULTI turn: span %d hz %d" % (span(), hz(s)), bad)
    s.cmd("radio scope span 3"); s.run_for(0.3)
    key(s, KEY_MULTI); ok(span() == 3, "MULTI push: no zoom: %d" % span(), bad)
    s.cmd("radio scope span 0"); s.run_for(0.3)
    # short tap = tune (bin 125 = +1 kHz at 48 kHz span)
    touch(s, (251, 110), hold=0.15, after=0.6); ok(hz(s) == 14075000 and span() == 0, "tap: %d span %d" % (hz(s), span()), bad)
    # double tap = zoom in around the tapped frequency (the first tap tunes, the second zooms)
    b.touch.touch(291, 110); s.run_for(0.12); b.touch.release(); s.run_for(0.12)
    b.touch.touch(291, 110); s.run_for(0.12); b.touch.release(); s.run_for(0.6)
    ok(hz(s) == 14080000 and span() == 1, "double tap: %d span %d (want 14080000 = bin 145 at 200 Hz, span 1)" % (hz(s), span()), bad)
    # hold, then drag up 50 px = 2 steps in; then a second stroke: hold, drag down 30 px = 1 step out
    z0 = s.u32("rad_zoom_events"); f0 = hz(s)
    b.touch.touch(240, 180); s.run_for(0.55)
    for y in range(170, 125, -5): b.touch.touch(240, y); s.run_for(0.05)
    s.run_for(0.3); b.touch.release(); s.run_for(0.5)                 # (a finger rests a moment at the end of a drag)
    ok(span() == 3 and hz(s) == f0, "drag up 55 px: span %d hz %d" % (span(), hz(s)), bad)
    b.touch.touch(240, 120); s.run_for(0.55)
    for y in range(125, 155, 5): b.touch.touch(240, y); s.run_for(0.05)
    s.run_for(0.3); b.touch.release(); s.run_for(0.5)
    ok(span() == 2 and hz(s) == f0, "drag down 30 px: span %d hz %d" % (span(), hz(s)), bad)
    # a glitch sample (jump > 40 px) inside a hold is ignored: no zoom
    z1 = s.u32("rad_zoom_events")
    b.touch.touch(240, 150); s.run_for(0.55); b.touch.touch(240, 60); s.run_for(0.05); b.touch.touch(240, 150); s.run_for(0.2)
    b.touch.release(); s.run_for(0.5)
    ok(s.u32("rad_zoom_events") == z1 and span() == 2, "glitch zoomed: %d -> %d span %d" % (z1, s.u32("rad_zoom_events"), span()), bad)
    ok(s.u32("rad_band") == 6, "band changed: %d" % s.u32("rad_band"), bad)
    s.cmd("radio off")
    b.ifdsp.errors[:] = [e for e in b.ifdsp.errors if "opcode 6c" not in e]
    end(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_autostart_dsp21():
    """O705RX21B (panorama frames): RADIO.CFG dsp=\\\\DIAG\\\\O705RX21B.LDR (in the own allow-list: no dspcrc needed) passes every gate;
    the scope gate takes it as our program (`radio scope on` sends 6C020001); without frames the word goes again once a second
    (dsp/RADIO_TEST.md 21: a word in the ~5 us before a frame is lost); `radio scope off` = 6C000000"""
    ldr = open(os.path.join(ROOT, "out", "ifdsp", "radio", "O705RX21B.LDR"), "rb").read()
    bad = []
    s = new(flags=2, files={CFG: b"autostart=1\nrunall=0\nrestart=0\ndsp=\\DIAG\\O705RX21B.LDR\n", "DIAG/O705RX21B.LDR": ldr}, connect=False, boot_fpga=True); b = s.board
    b.sharc.need = len(ldr)
    s.m.run(until=lambda: s.u32("rad_auto_done") == 1, max_seconds=900, chunk=20000); s.run_for(0.5)
    log = s.ram_log()
    ok("O705RX21B.LDR 75404 bytes of stream, crc32 15f18e43: open705 dsp_conv 21B" in log and "radio: IF-DSP = \\DIAG\\O705RX21B.LDR (crc32 15f18e43)" in log,
       "gates: %s" % log[-2500:], bad)
    s.connect()
    if s.u32("rad_on"):
        n0 = len([w for w in b.dspfpga.words if w >> 24 == 0x6C])
        t = s.cmd("radio scope on"); s.run_for(2.6)
        sent = [w for w in b.dspfpga.words if w >> 24 == 0x6C][n0:]
        ok("scope on" in t and sent and sent[0] == 0x6C020001 and 3 <= len(sent) <= 5, "scope words without frames: %s %s" % (["%08x" % w for w in sent], t[-200:]), bad)
        t = s.cmd("radio scope off"); ok([w for w in b.dspfpga.words if w >> 24 == 0x6C][-1] == 0x6C000000, "off word", bad)
    else: bad.append("RADIO not on with 21B in this rig: %s" % log[-800:])
    s.cmd("radio off"); s.cmd("dsp load icom")
    bad += s.problems()
    return dict(passed=not bad, bad=bad)


class _HookWords(list):
    """the FPGA model's word list with a callback per word sent (the SHARC model only sees E0 words)"""
    def append(self, w):
        list.append(self, w)
        if w not in (0x80000000, 0xFFFFFFFF): self.cb(w)

def hook_words(fb, cb):
    h = _HookWords(fb.words); h.cb = cb; fb.words = h


@test
def t_stone_23f():
    """08M: our IF-DSP's CW side tone (23F, word 00 bit 21). The start asks our program `7E 00` (FE 4F 01 E7: cc bit 7);
    `ifdsp stone` is OFF by default -> cw practice beeps (word 44), word 00 bit 21 refused; `ifdsp stone on` -> the key sets
    word 00 bit 21 (bit 23 never), no beep; `ifdsp stone off` takes it back; a program without bit 7 stays on the beep"""
    ldr = open(os.path.join(ROOT, "out", "ifdsp", "radio", "O705RX23F.LDR"), "rb").read()
    bad = []; res = {}
    s = new(flags=2, files={CFG: b"autostart=1\nrunall=0\nrestart=0\nbootmute=0\nmode=cw\nfreq=7030000\ndsp=\\DIAG\\O705RX23F.LDR\n", "DIAG/O705RX23F.LDR": ldr},
            connect=False, boot_fpga=True); b = s.board; sh = b.sharc
    sh.need = len(ldr); caps = [0xFE4F01E7]; asked = []
    def word(w):
        if w == 0x7E000000:
            asked.append(w)
            if caps[0] is not None and sh.state == "running": sh.queue_id(caps[0])
    hook_words(b.dspfpga, word)
    s.m.run(until=lambda: s.u32("rad_auto_done") == 1, max_seconds=900, chunk=20000); s.run_for(0.5)
    s.connect()
    ok(s.u32("rad_on") == 1 and asked, "RADIO on %d, 7E 00 asked %s: %s" % (s.u32("rad_on"), asked, s.ram_log()[-800:]), bad)
    res["off"] = t = s.cmd("ifdsp stone"); ok("off (default)" in t and "caps 01e7" in t and "not ready" in t, "stone default: %s" % t[-300:], bad)
    def key(n):
        m = len(b.dspfpga.words)
        for i in range(n):
            b.adc.an[4] = 100; s.run_for(0.03); b.adc.an[4] = 1023; s.run_for(0.12)
        s.run_for(0.3)
        return b.dspfpga.words[m:]
    s.cmd("cw on"); s.run_for(0.1)
    w = key(1)
    ok([x for x in w if x >> 24 == 0x44 and x & 0xFF0000] and not [x for x in w if x >> 24 == 0 and x & 0x00200000], "stone off: beep expected: %s" % ti.hx(w[-12:]), bad)
    res["on"] = t = s.cmd("ifdsp stone on"); ok("ENABLED" in t and "READY" in t, "stone on: %s" % t[-300:], bad)
    w = key(2)
    w00 = [x for x in w if x >> 24 == 0]
    ok([x for x in w00 if x & 0x00200000] and not [x for x in w00 if x & 0x00800000], "stone on: word 00 %s" % ti.hx(w00), bad)
    ok(w00 and not w00[-1] & 0x00200000, "key up: bit 21 still set: %s" % ti.hx(w00[-2:]), bad)
    ok(not [x for x in w if x >> 24 == 0x44 and x & 0xFF0000], "beep while the side tone is ready: %s" % ti.hx(w), bad)
    s.cmd("ifdsp stone off"); w = key(1)
    ok(not [x for x in w if x >> 24 == 0 and x & 0x00200000] and [x for x in w if x >> 24 == 0x44 and x & 0xFF0000], "stone off again: %s" % ti.hx(w[-12:]), bad)
    s.cmd("cw off"); s.cmd("radio off")
    # a program without bit 7 (cc 67): never ready, the beep stays
    caps[0] = 0xFE4F0167; s.cmd("radio on 7030000 cw"); s.run_for(0.5)
    res["no7"] = t = s.cmd("ifdsp stone on"); ok("caps 0167" in t and "not ready" in t, "no bit 7: %s" % t[-300:], bad)
    s.cmd("cw on"); s.run_for(0.1); w = key(1)
    ok(not [x for x in w if x >> 24 == 0 and x & 0x00200000] and [x for x in w if x >> 24 == 0x44 and x & 0xFF0000], "no bit 7: %s" % ti.hx(w[-12:]), bad)
    s.cmd("cw off"); s.cmd("ifdsp stone off"); s.cmd("radio off")
    # the guard itself (`ifdsp raw`, receiver of module ifdsp): bit 21 alone only when ready; bit 23 / bit 21 + 20 never
    caps[0] = 0xFE4F01E7; t = s.cmd("ifdsp on 7030000 cw")
    t = s.cmd("ifdsp raw 00200000"); ok("refused" in t, "bit 21 passed with stone off: %s" % t[-200:], bad)
    s.cmd("ifdsp stone on")
    m = len(b.dspfpga.words); t = s.cmd("ifdsp raw 00600106")
    ok("refused" not in t and 0x00600106 in b.dspfpga.words[m:], "bit 21 alone refused with stone ready: %s" % t[-200:], bad)
    for wd in ("00a00000", "00e00106", "00300000", "00210000"):
        t = s.cmd("ifdsp raw " + wd); ok("refused" in t, "%s passed: %s" % (wd, t[-200:]), bad)
    s.cmd("ifdsp stone off"); s.cmd("ifdsp off"); s.cmd("dsp load icom")
    bad += s.problems()
    return dict(passed=not bad, bad=bad, res={k: v[-300:] for k, v in res.items()})


@test
def t_txatt_23h():
    """08M: 23H reports bit 15 of its 7E 00 reply (FE4F81E7): the guard lets 7E 05 00 LL (LL 0..60) through to it - and
    to nothing else; `tx mindrive` names the DSP part (7E050020); `fpga aa` sends AA002000 / AA006000 only with bit 15 and
    our bitstream; a program without bit 15 (FE4F01E7) gets neither"""
    ldr = open(os.path.join(ROOT, "out", "ifdsp", "radio", "O705RX23H.LDR"), "rb").read()
    bad = []; res = {}
    s = new(flags=2, files={CFG: b"autostart=1\nrunall=0\nrestart=0\nbootmute=0\nfreq=7030000\ndsp=\\DIAG\\O705RX23H.LDR\n", "DIAG/O705RX23H.LDR": ldr},
            connect=False, boot_fpga=True); b = s.board; sh = b.sharc
    sh.need = len(ldr); caps = [0xFE4F81E7]
    def word(w):
        if w == 0x7E000000 and caps[0] is not None and sh.state == "running": sh.queue_id(caps[0])
    hook_words(b.dspfpga, word)
    s.m.run(until=lambda: s.u32("rad_auto_done") == 1, max_seconds=900, chunk=20000); s.run_for(0.5)
    s.connect()
    ok(s.u32("rad_on") == 1, "RADIO on with 23H: %s" % s.ram_log()[-600:], bad)
    s.cmd("radio off"); t = s.cmd("ifdsp on 7030000 usb"); ok("not started" not in t, "ifdsp on: %s" % t[-300:], bad)
    res["stone"] = t = s.cmd("ifdsp stone"); ok("caps 81e7" in t, "caps: %s" % t[-300:], bad)
    m = len(b.dspfpga.words)
    for wd, good in (("7e050020", True), ("7e05003c", True), ("7e05003d", False), ("7e050120", False), ("7e060000", False), ("7e010200", False)):
        t = s.cmd("ifdsp raw " + wd); ok(("refused" not in t) == good, "ifdsp raw %s: %s" % (wd, t[-200:]), bad)
    sent = [w for w in b.dspfpga.words[m:] if w >> 24 == 0x7E]
    ok(sent == [0x7E050020, 0x7E05003C], "7E words on the wire %s" % ti.hx(sent), bad)
    res["mindrive"] = t = s.cmd("tx mindrive on"); ok("7E 05 00 20" in t and "no DSP part" not in t, "mindrive: %s" % t[-300:], bad)
    s.cmd("tx mindrive off")
    t = s.cmd("fpga aa aa002000"); ok("REFUSED" in t and "ICOM" in t, "fpga aa on ICOM's bitstream: %s" % t[-300:], bad)
    s.m.uc.mem_write(s.syms["mb_fpga_store"] + 4, struct.pack("<II", 386152, 0x618AF177))      # our bitstream as the source (model)
    m = len(b.dspfpga.words)
    res["aa"] = t = s.cmd("fpga aa aa006000"); ok("aa006000 sent" in t and "REVERSED" in t, "fpga aa: %s" % t[-300:], bad)
    t = s.cmd("fpga aa aa002000"); ok("aa002000 sent" in t, "fpga aa forward: %s" % t[-300:], bad)
    ok([w for w in b.dspfpga.words[m:] if w >> 24 == 0xAA] == [0xAA006000, 0xAA002000], "AA words %s" % ti.hx([w for w in b.dspfpga.words[m:] if w >> 24 == 0xAA]), bad)
    t = s.cmd("dsp word aa002000"); ok("REFUSED" in t, "dsp word AA: %s" % t[-200:], bad)
    s.m.uc.mem_write(s.syms["mb_fpga_store"] + 4, struct.pack("<II", 0, 0))
    s.cmd("ifdsp off")
    # the same program reporting no bit 15
    caps[0] = 0xFE4F01E7; t = s.cmd("ifdsp on 7030000 usb")
    t = s.cmd("ifdsp raw 7e050020"); ok("refused" in t, "7E 05 without bit 15: %s" % t[-200:], bad)
    t = s.cmd("tx mindrive"); ok("no DSP part" in t, "mindrive without bit 15: %s" % t[-300:], bad)
    s.m.uc.mem_write(s.syms["mb_fpga_store"] + 4, struct.pack("<II", 386152, 0x618AF177))
    t = s.cmd("fpga aa aa002000"); ok("REFUSED" in t and "bit 15 clear" in t, "fpga aa without bit 15: %s" % t[-300:], bad)
    s.m.uc.mem_write(s.syms["mb_fpga_store"] + 4, struct.pack("<II", 0, 0))
    s.cmd("ifdsp off"); s.cmd("dsp load icom")
    bad += s.problems()
    return dict(passed=not bad, bad=bad, res={k: v[-300:] for k, v in res.items()})


@test
def t_tx_keeps_radio():
    """08Q (radio 2026-12-10: every `tx` line ended RADIO, so `tx on` never took the running receiver over): `tx-arm`,
    `tx status`, `tx power`, `tx chain`, `tx mindrive` keep RADIO on; a refused `tx on` (no TX pair) leaves it on too"""
    s = new(); bad = []
    radio_on(s)
    for line in ("tx-arm I-AM-ON-A-DUMMY-LOAD-OR-EMULATOR", "tx status", "tx power 0", "tx chain", "tx mindrive", "tx on"):
        t = s.cmd(line); s.run_for(0.2)
        ok(s.u32("rad_on") == 1 and "radio: ended" not in t, "%r ended RADIO: %s" % (line, t[-300:]), bad)
    ok(s.u32("mtx_state") == 0, "transmitting without a TX pair", bad)
    s.cmd("radio off"); end(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_word_resend():
    """08M insurance for IF-DSP programs before 23C: a scope frame that starts right under a command word (HSK0 high at once,
    a reply is never that fast) makes put() read it and send the word once more; `ifdsp status` counts it"""
    s = new(); bad = []; b = s.board; sh = b.dspfpga.sharc
    radio_on(s)
    lost = []
    def word(w):
        if w >> 24 == 0x01 and w & 0xFF == 0x50 and not lost:        # the release word of a retune: a frame starts under it
            lost.append(w); sh.pending.append((b.dspfpga.now(), 0x00000000))
    hook_words(b.dspfpga, word)
    m = ti.mark(s); s.cmd("radio freq 7.1"); s.run_for(0.5)
    got = ti.wire(s, m); rel = [x for x in got if lost and x == lost[0]]
    ok(lost and len(rel) == 2, "release word sent %d times (want 2): %s" % (len(rel), ti.hx(got)), bad)
    t = s.cmd("ifdsp status"); ok("1 sent again" in t, "status: %s" % t[-400:], bad)
    ok(s.u32("mif_resent") == 1, "mif_resent %d" % s.u32("mif_resent"), bad)
    s.cmd("radio off"); end(s, bad)
    return dict(passed=not bad, bad=bad)


def forge(data, want):
    """data + 4 bytes whose CRC-32 is want (the radio-proven own bitstream's CRC on a model stream of its length)"""
    import struct
    crc = zlib.crc32(data) ^ 0xffffffff; new = want ^ 0xffffffff
    for i in range(32): new = (((new ^ 0xEDB88320) << 1) | 1) & 0xffffffff if new & 0x80000000 else (new << 1) & 0xffffffff
    return data + struct.pack("<I", new ^ crc)

@test
def t_autostart_fpga():
    """fpga=<file> in RADIO.CFG: an own bitstream is the FPGA boot source only when its CRC matches fpgacrc= (or is in the
    built-in allow-list); otherwise ICOM's FPGA from IC553 is used and the receiver starts all the same"""
    import bootrig
    own = bootrig.make_rbf(1); crc = zlib.crc32(own)
    own9 = forge(bootrig.make_rbf(10, 358482 - 4), 0x20D6EE67)         # the built-in own entry: OWN10.RBF, 358482 bytes, 20d6ee67
    assert len(own9) == 358482 and zlib.crc32(own9) == 0x20D6EE67
    bad = []
    for want, good in (("%08x" % crc, True), ("deadbeef", False), (None, False), ("builtin", True)):
        name = "OWN10.RBF" if want == "builtin" else "OWN8.RBF"
        cfg = "autostart=1\nrunall=0\nfpga=\\DIAG\\%s\n" % name + ("fpgacrc=%s\n" % want if want and want != "builtin" else "")
        img = own9 if want == "builtin" else own
        s = new(flags=2, files={CFG: cfg.encode(), "DIAG/" + name: img}, connect=False, boot_fpga=True)
        s.board.fpga.add("own", img)
        s.m.run(until=lambda: s.u32("rad_auto_done") == 1, max_seconds=900, chunk=20000)
        log = s.ram_log()
        ok(s.u32("rad_auto_done") == 1, "autostart did not finish (%s)" % want, bad)
        if good:
            ok("fpga load: OK passive serial from RAM" in log and "radio: FPGA = \\DIAG\\%s" % name in log, "own FPGA (crc %s): %s" % (want, log[-1500:]), bad)
            if want == "builtin": ok("open705 fpga r9" in log, "built-in own entry not named: %s" % log[-1500:], bad)
        else:
            ok("fpga load: OK" not in log and "ICOM's FPGA" in log and "OWN8.RBF" in log, "own FPGA refused (crc %s): %s" % (want, log[-1500:]), bad)
            ok(s.u32("rad_on") == 1, "receiver with ICOM's FPGA (crc %s) not on: %s" % (want, log[-800:]), bad)
        s.run_for(1.0)                              # (0.8K: the first full anti-aliased redraw before the USB pull-up wait)
        s.connect()
        t = s.cmd("radio off") + s.cmd("fpga status")
        ok((name in t) == good, "fpga status (crc %s): %s" % (want, t[-300:]), bad)
        s.cmd("fpga load icom")
        bad += s.problems()
    return dict(passed=not bad, bad=bad, crc="%08x" % crc)


@test
def t_rx_own18t():
    """08M: receive on the TRANSMIT images is receive on the receive images, in the two halves the rig can model (its model of
    an own FPGA design does not run the IF-DSP, see `adcprime`): (1) IF-DSP 23F against 23E from the card: RADIO on, the
    same command words from the boot select to the first gate word; (2) FPGA OWN18T against OWN18 (model streams with the
    real files' CRC / length): loaded from the card, no ADC priming either - so `tx on` on OWN18T + 23F needs no reload"""
    import bootrig
    bad = []; seqs = {}
    for tag, dsp in (("rx", "O705RX23E.LDR"), ("tx", "O705RX23F.LDR")):
        ldr = open(os.path.join(ROOT, "out", "ifdsp", "radio", dsp), "rb").read()
        cfg = "autostart=1\nrunall=0\nrestart=0\ndsp=\\DIAG\\%s\n" % dsp
        s = new(flags=2, files={CFG: cfg.encode(), "DIAG/" + dsp: ldr}, connect=False, boot_fpga=True); b = s.board
        b.sharc.need = len(ldr)
        s.m.run(until=lambda: s.u32("rad_auto_done") == 1, max_seconds=900, chunk=20000); s.run_for(0.5)
        log = s.ram_log()
        ok(s.u32("rad_on") == 1 and "radio: IF-DSP = \\DIAG\\%s" % dsp in log, "%s: %s" % (tag, log[-1500:]), bad)
        w = [x for x in b.dspfpga.words if x not in (0x80000000, 0xFFFFFFFF)]
        i = max(k for k, x in enumerate(w) if x == 0x02000090) if 0x02000090 in w else 0
        j = w.index(0x01841E50, i) if 0x01841E50 in w[i:] else len(w)
        seqs[tag] = w[i:j + 1]
        s.connect(); s.cmd("radio off"); s.cmd("dsp load icom")
        bad += s.problems()
    ok(seqs.get("rx") and seqs.get("rx") == seqs.get("tx"), "receive words differ:\n rx %s\n tx %s" % (ti.hx(seqs.get("rx", [])), ti.hx(seqs.get("tx", []))), bad)
    for tag, rbf, crc, n in (("rx", "OWN18.RBF", 0x047E888D, 370173), ("tx", "OWN18T.RBF", 0x618AF177, 386152)):
        img = forge(bootrig.make_rbf(18, n - 4), crc); assert zlib.crc32(img) == crc and len(img) == n
        cfg = "autostart=1\nrunall=0\nrestart=0\nfpga=\\DIAG\\%s\n" % rbf
        s = new(flags=2, files={CFG: cfg.encode(), "DIAG/" + rbf: img}, connect=False, boot_fpga=True); b = s.board
        b.fpga.add("own", img)
        s.m.run(until=lambda: s.u32("rad_auto_done") == 1, max_seconds=900, chunk=20000); s.run_for(0.5)
        log = s.ram_log()
        ok("radio: FPGA = \\DIAG\\%s" % rbf in log and "ADC priming" not in log, "%s FPGA: %s" % (tag, log[-1200:]), bad)
        s.connect(); s.cmd("radio off"); s.cmd("fpga load icom")
        bad += s.problems()
    return dict(passed=not bad, bad=bad, words=len(seqs.get("rx", [])))


AMBER, TEXT, HZ_GREY, NIGHT_RED = c565(0xFF, 0xB2, 0x24), c565(0xE8, 0xEE, 0xF4), c565(0xB9, 0xC4, 0xD0), c565(0xFF, 0, 0)
def colours(fb, x0, x1, y0, y1): return {fb[y][x] for y in range(y0, y1) for x in range(x0, x1)}

@test
def t_view_08i():
    """0.8I, the owner's design "01 Main" (docs/ui_ref/Main.dc.html at 1x): the design's palette (background #0B0F14, MHz digits
    amber, kHz text, Hz grey), status bar (mode, FIL + width, AGC, P.AMP, flags, Vd, RX), six keys MENU BAND MODE FILTER MUTE
    SCOPE, taps on the status bar items (AGC / P.AMP held = ATT / NB), the scope strip with its frequency header; NIGHT = red on
    black; SCOPE key = the SCOPE view, held = 2D <-> 3D; the 3D waterfall with hidden lines removed, frames drawn >= 10 / s"""
    import struct
    s = new(stations=((14075000, -73.0),), scope=True); bad = []; b = s.board; m = s.m
    radio_on(s, "radio on 14074000 usb"); s.run_for(2.5)
    fb = fb565(s)
    ok(fb[100][2] == BG and fb[0][240] == BG, "background #0B0F14: %04x %04x" % (fb[100][2], fb[0][240]), bad)
    xs = digit_x(s)                                                     # 14.074.000: 8 digit cells
    ok(len(xs) == 8 and AMBER in colours(fb, xs[0], xs[2], 26, 80), "MHz digits amber: %s" % xs, bad)
    ok(len(xs) == 8 and TEXT in colours(fb, xs[2], xs[5], 26, 80) and HZ_GREY in colours(fb, xs[6], 476, 26, 80), "kHz text / Hz grey", bad)
    ok(row(s, 3) == "MENU BAND MODE FILTER MUTE SCOPE", "keys: %r" % row(s, 3), bad)
    ok("FIL2" in row(s, 0) and "AGC-M" in row(s, 0) and row(s, 0).endswith("RX"), "status: %r" % row(s, 0), bad)
    ok("SCOPE: needs our IF-DSP" in row(s, 2), "scope strip header without our DSP: %r" % row(s, 2), bad)
    rig.ub.write_png(os.path.join(OUT, "radio_08i_main.png"), *b.framebuffer(s.m.mem))
    touch(s, "AGC"); ok(s.u32("rad_agc") == 3 and "AGC-S" in row(s, 0), "status bar AGC tap: %d %r" % (s.u32("rad_agc"), row(s, 0)), bad)
    hold(s, "AGC"); ok(s.u32("rad_agc") == 0, "AGC held = OFF: %d" % s.u32("rad_agc"), bad)
    touch(s, "PRE"); hold(s, "PRE"); ok(" PRE" in row(s, 0) and " ATT" in row(s, 0), "P.AMP tap / held: %r" % row(s, 0), bad)
    touch(s, "NB"); ok(" NB" in row(s, 0), "NB tap: %r" % row(s, 0), bad)
    touch(s, "TX"); ok(s.u32("rad_tx_presses") == 1, "RX element = TX disabled: %d" % s.u32("rad_tx_presses"), bad)
    touch(s, (240, 115)); ok(s.u32("rad_meter_sel") == 1, "meter strip tap = next meter: %d" % s.u32("rad_meter_sel"), bad)
    s.cmd("radio metersel s")
    # night: red on black
    menu_set(s, 0, 1, 1)                                               # Display > Theme: NIGHT
    fb = fb565(s)
    ok(s.u32("rad_night") == 1 and fb[100][2] == 0 and NIGHT_RED in colours(fb, xs[0], xs[2], 26, 80), "night: bg %04x, red digits" % fb[100][2], bad)
    ok(not [c for c in colours(fb, 0, 480, 0, 272) if (c & 0x07FF)], "night: only red tones on the screen", bad)
    rig.ub.write_png(os.path.join(OUT, "radio_08i_night.png"), *b.framebuffer(s.m.mem))
    menu_set(s, 0, 1, 0)                                               # theme DAY again
    # our IF-DSP: SCOPE key = SCOPE view; held = 3D
    m.uc.mem_write(s.syms["mb_dsp_len"], struct.pack("<I", 58584)); m.uc.mem_write(s.syms["mb_dsp_crc"], struct.pack("<I", 0x357B5A7D))
    touch(s, "SCOPE", after=1.5)
    ok(s.u32("rad_scope") == 1 and s.u32("rad_view") == 1 and row(s, 3).endswith("SPAN MAIN"), "SCOPE view: %d %d %r" % (s.u32("rad_scope"), s.u32("rad_view"), row(s, 3)), bad)
    rig.ub.write_png(os.path.join(OUT, "radio_08i_scope2d.png"), *b.framebuffer(s.m.mem))
    hold(s, "SCOPE", after=0.4); ok(s.u32("rad_scope3d") == 1, "SCOPE held = 3D: %d" % s.u32("rad_scope3d"), bad)
    d0, f0 = s.u32("rad_scope_drawn"), s.u32("rad_scope_frames"); s.run_for(2.0)
    fps = (s.u32("rad_scope_drawn") - d0) / 2.0
    cols, hidden = s.u32("rad_3d_cols"), s.u32("rad_3d_hidden")
    ok(fps >= 10.0, "3D frames drawn %.1f / s (received %d in 2 s)" % (fps, s.u32("rad_scope_frames") - f0), bad)
    ok(cols > 5000 and hidden > 300, "3D: %d pixels drawn, %d hidden behind nearer traces" % (cols, hidden), bad)
    t = s.cmd("radio scope time"); us = s.u32("rad_scope_us")
    ok("3D" in t and 0 < us < 50000, "frame time %d us: %s" % (us, t[-200:]), bad)
    fb = fb565(s)
    front = sum(1 for y in range(200, 232) for x in range(0, 480, 2) if fb[y][x] != c565(0x0E, 0x14, 0x1C))
    ok(front > 300, "the live trace in front (bottom, coloured by level): %d lit pixels" % front, bad)
    rig.ub.write_png(os.path.join(OUT, "radio_08i_scope3d.png"), *b.framebuffer(s.m.mem))
    touch(s, "SCOPE", after=0.8)                                       # MAIN view, still 3D in the strip
    ok(s.u32("rad_view") == 0 and s.u32("rad_scope") == 1, "MAIN: %d" % s.u32("rad_view"), bad)
    s.run_for(1.0); rig.ub.write_png(os.path.join(OUT, "radio_08i_main3d.png"), *b.framebuffer(s.m.mem))
    t = s.cmd("radio scope 2d"); s.run_for(1.0); us2 = s.u32("rad_scope_us")
    ok(s.u32("rad_scope3d") == 0 and 0 < us2 < 50000, "radio scope 2d: %s, %d us" % (t[-100:], us2), bad)
    rig.ub.write_png(os.path.join(OUT, "radio_08i_main2d.png"), *b.framebuffer(s.m.mem))
    s.cmd("radio off")
    b.ifdsp.errors[:] = [e for e in b.ifdsp.errors if "opcode 6c" not in e]
    end(s, bad)
    return dict(passed=not bad, bad=bad, fps_3d=fps, frame_us_3d=us, frame_us_2d_main=us2, px_drawn=cols, px_hidden=hidden)


def cur(s): return ["MAIN", "SCOPE", "ANALOG", "DUAL", "BAND", "MENU", "XVTR", "FREQ", "GROUP", "EDIT", "CHOICE", "POPUP"][s.u32("ui_cur")]
def msg(s): return s.m.mem(s.syms["rad_msg"], 41).split(b"\0")[0].decode(errors="replace")
def pkey(s, bit, hold=0.3):
    s.board.sub.set_keys(1 << bit); s.run_for(hold); s.board.sub.set_keys(0); s.run_for(0.4)

@test
def t_phys_keys():
    """the physical keys do what is PRINTED on them (docs/UI_PHYSICAL_KEYS.md, SM p22): MENU = menu, EXIT = back, M.SCOPE = scope,
    AF/RF/SQL push = knob function, TWIN PBT push = shift / width (held: PBT clear); not yet implemented prints say "<FUNC> not
    available yet" (FUNCTION, QUICK, RIT, CALL / DR, SPEECH / LOCK, AUTOTUNE, SCAN, MPAD, XFC, MULTI menu, CLR) and change nothing;
    VOX / BK-IN and dTX = "TX disabled"; MULTI selects and applies in the BAND / MENU lists only; POWER short stays on the page"""
    s = new(); bad = []; b = s.board
    radio_on(s); s.run_for(0.5)
    f0, m0, st0 = hz(s), s.u32("rad_mode"), s.u32("rad_step")
    for bit, label in ((7, "FUNCTION"), (9, "QUICK"), (2, "RIT"), (5, "CALL"), (11, "SPEECH"), (12, "AUTOTUNE"), (13, "SCAN"), (14, "MPAD"), (15, "XFC"), (1, "MULTI menu")):
        pkey(s, bit); ok(msg(s) == "%s not available yet" % label and cur(s) == "MAIN", "%s: %r on %s" % (label, msg(s), cur(s)), bad)
    for bit, label in ((5, "DR"), (11, "LOCK"), (1, "CLR")):
        pkey(s, bit, hold=1.0); ok(msg(s) == "%s not available yet" % label, "%s held: %r" % (label, msg(s)), bad)
    ok(hz(s) == f0 and s.u32("rad_mode") == m0 and s.u32("rad_step") == st0, "a not-available key changed the receiver: %d %d %d" % (hz(s), s.u32("rad_mode"), s.u32("rad_step")), bad)
    tx0 = s.u32("rad_tx_presses")
    pkey(s, 6); pkey(s, 6, hold=1.0); pkey(s, 2, hold=1.0)                 # VOX, BK-IN, dTX
    ok(s.u32("rad_tx_presses") == tx0 + 3 and s.u32("rad_on") == 1, "VOX / BK-IN / dTX = TX disabled: %d" % (s.u32("rad_tx_presses") - tx0), bad)
    pkey(s, 3); ok(cur(s) == "MENU", "MENU key: %s" % cur(s), bad)
    multi(s, 2); ok(s.u32("rad_sel") == 2, "MULTI in the menu = selection: %d" % s.u32("rad_sel"), bad)
    pkey(s, 10); ok(cur(s) == "MAIN", "EXIT: %s" % cur(s), bad)
    s.cmd("ui screen BAND"); multi(s, 1); sel = s.u32("rad_sel"); pkey(s, 1, hold=0.3); s.run_for(0.6)
    ok(cur(s) == "MAIN" and s.u32("rad_band") == sel, "MULTI push in BAND = go: band %d sel %d %s" % (s.u32("rad_band"), sel, cur(s)), bad)
    multi(s, 1); ok(s.u32("rad_band") == sel, "MULTI on the home screen: no band change", bad)
    pkey(s, 8); ok("needs our IF-DSP" in msg(s) and cur(s) == "MAIN", "M.SCOPE with ICOM's DSP: %r" % msg(s), bad)
    pkey(s, 4); ok(s.u32("rad_kfn") == 1, "AF/RF/SQL push: %d" % s.u32("rad_kfn"), bad)
    pkey(s, 0); ok(s.u32("rad_pbt_fn") == 1, "TWIN PBT push: %d" % s.u32("rad_pbt_fn"), bad)
    s.cmd("radio shift 200"); pkey(s, 0, hold=1.0); ok(s.u32("rad_shift") == 0 and msg(s) == "PBT clear", "TWIN PBT held = clear: %d %r" % (s.u32("rad_shift"), msg(s)), bad)
    s.cmd("radio off"); end(s, bad)
    return dict(passed=not bad, bad=bad)

BAD_MAIN = b"# a broken layout: the third line names a bind that does not exist\nlabel a 0 0 100 20 text=OK\nlabel b 0 20 100 20 bind=nonsense\n"
OWN_MAIN = b"screen MAIN\nbox bg 0 0 480 272 bg=#202020\nlabel t 10 10 300 30 text=\"OWN LAYOUT\" font=big fg=#00FF00\nfreq f 0 60 480 60 bind=freq.main\nkey k1 4 238 75 32 text=MENU tap=menu\n"

@test
def t_layouts():
    """0.8I screens from layout files: every built-in layout draws (screenshot each: out/radio_lay_<NAME>.png); themes DAY / NIGHT /
    PHOSPHOR / AMBER; an own \\OPEN705\\UI\\MAIN.LAY replaces the built-in; a broken one never does (built-in + an error line); `ui
    check` names the line; `ui export` writes the built-ins to the card; a broken theme file is refused the same way"""
    files = {CFG: b"autostart=1\nrunall=0\n", "OPEN705/UI/MAIN.LAY": BAD_MAIN, "OPEN705/UI/ANALOG.LAY": OWN_MAIN.replace(b"MAIN\n", b"ANALOG\n", 1),
             "OPEN705/UI/THEME_AMBER.PAL": b"bg #000000\ntext nonsense\n"}
    bad = []
    s = new(flags=2, files=files)
    s.m.run(until=lambda: s.u32("rad_auto_done") == 1, max_seconds=600, chunk=20000); s.run_for(1.0); b = s.board
    t = s.cmd("ui list")
    ok("MAIN.LAY line 3: unknown bind 'nonsense'" in t or "MAIN.LAY line 3" in t, "error of the broken MAIN.LAY: %s" % t[-600:], bad)
    ok(re.search(r"ANALOG\s+\d+ widgets, \\\\OPEN705", t) or "\\OPEN705\\UI\\ANALOG" in t, "own ANALOG.LAY used: %s" % t[-600:], bad)
    ok(re.search(r"MAIN\s+\d\d widgets, built-in", t), "MAIN = built-in after the broken file: %s" % t[-600:], bad)
    ok("THEME_AMBER.PAL" in t or "THEME_AMBER" in s.ram_log(), "broken theme reported: %s" % t[-300:], bad)
    ok(row(s, 3) == "MENU BAND MODE FILTER MUTE SCOPE" and "7.074.000" in row(s, 1), "the built-in MAIN works: %r %r" % (row(s, 3), row(s, 1)), bad)
    t = s.cmd("ui check MAIN.LAY"); ok("line 3: unknown bind 'nonsense'" in t, "ui check: %s" % t[-300:], bad)
    t = s.cmd("ui check ANALOG.LAY"); ok("OK, 4 widgets" in t, "ui check good file: %s" % t[-300:], bad)
    shots = {}
    for name in ("MAIN", "SCOPE", "ANALOG", "DUAL", "BAND", "MENU", "XVTR", "FREQ", "GROUP", "EDIT"):
        s.cmd("ui screen %s" % name); s.run_for(0.8)
        fb = fb565(s)
        shots[name] = len({fb[y][x] for y in range(0, 272, 4) for x in range(0, 480, 4)})
        ok(cur(s) == name and shots[name] >= 3, "%s drawn: %s, %d colours" % (name, cur(s), shots[name]), bad)
        rig.ub.write_png(os.path.join(OUT, "radio_lay_%s.png" % name), *b.framebuffer(s.m.mem))
    s.cmd("ui screen ANALOG"); s.run_for(0.5); fb = fb565(s)
    ok(fb[200][470] == c565(0x20, 0x20, 0x20) and c565(0, 0xFF, 0) in colours(fb, 10, 300, 10, 40), "own ANALOG.LAY drawn", bad)
    s.cmd("ui set builtin"); s.cmd("ui screen ANALOG"); s.run_for(0.6)
    t = s.cmd("ui list"); ok(re.search(r"ANALOG\s+\d\d widgets, built-in", t), "layout set built-in: %s" % t[-500:], bad)
    rig.ub.write_png(os.path.join(OUT, "radio_lay_ANALOG.png"), *b.framebuffer(s.m.mem))
    for th in ("NIGHT", "PHOSPHOR", "AMBER"):
        s.cmd("ui theme %s" % th); s.cmd("ui screen MAIN"); s.run_for(0.6)
        rig.ub.write_png(os.path.join(OUT, "radio_lay_theme_%s.png" % th), *b.framebuffer(s.m.mem))
    ok(fb565(s)[100][2] == c565(0x0E, 0x09, 0x00), "AMBER background: %04x" % fb565(s)[100][2], bad)
    s.cmd("ui theme DAY")
    # frequency entry: 1 4 . 2 MHz
    s.cmd("ui screen FREQ"); s.run_for(0.4)
    for k in ((240 + 0 * 59 + 27, 28 + 102 + 23), (240 + 0 * 59 + 27, 28 + 51 + 23), (240 + 0 * 59 + 27, 28 + 153 + 23), (240 + 1 * 59 + 27, 28 + 102 + 23)):
        touch(s, k)                                  # 1 4 . 2
    touch(s, (240 + 3 * 59 + 27, 28 + 23), after=0.8)                    # MHz
    ok(hz(s) == 14200000 and cur(s) == "MAIN", "F-INP 14.2 MHz: %d %s" % (hz(s), cur(s)), bad)
    t = s.cmd("ui export"); ok("16 of 16 built-in files written" in t, "ui export: %s" % t[-200:], bad)
    s.cmd("radio off"); bad += s.problems()
    return dict(passed=not bad, bad=bad, colours=shots)


@test
def t_scope_auto():
    """08J (radio bug with 08I: the strip said "SCOPE: needs our IF-DSP program" while 21D ran): with OUR IF-DSP loaded at the
    start the home screen's strip runs the panorama by itself (scopeauto=1, default) and stays on MAIN; scopeauto=0: the strip
    says "SCOPE off - tap to start" and a tap starts it on MAIN; bind dsp.own = "DSP own 21D"; ICOM's DSP: the old text"""
    ldr = open(os.path.join(ROOT, "out", "ifdsp", "radio", "O705RX21D.LDR"), "rb").read()
    bad = []; res = {}
    for auto in (1, 0):
        cfg = b"autostart=1\nrunall=0\nrestart=0\ndsp=\\DIAG\\O705RX21D.LDR\n" + (b"scopeauto=0\n" if not auto else b"")
        s = new(flags=2, files={CFG: cfg, "DIAG/O705RX21D.LDR": ldr}, connect=False, boot_fpga=True); b = s.board
        b.sharc.need = len(ldr)
        s.m.run(until=lambda: s.u32("rad_auto_done") == 1, max_seconds=900, chunk=20000); s.run_for(1.0)
        s.connect()
        if not s.u32("rad_on"): bad.append("RADIO not on with 21D (scopeauto=%d): %s" % (auto, s.ram_log()[-800:])); continue
        sent = [w for w in b.dspfpga.words if w >> 24 == 0x6C]
        t = s.cmd("ui list")
        if auto:
            ok(s.u32("rad_scope") == 1 and cur(s) == "MAIN" and sent and sent[0] == 0x6C020001, "auto: scope %d on %s, words %s" % (s.u32("rad_scope"), cur(s), ["%08x" % w for w in sent[:3]]), bad)
            ok(row(s, 2).startswith("SPAN 48 kHz"), "auto: strip header %r" % row(s, 2), bad)
        else:
            ok(s.u32("rad_scope") == 0 and not sent and row(s, 2) == "SCOPE off - tap to start", "scopeauto=0: %d %r %s" % (s.u32("rad_scope"), row(s, 2), sent[:2]), bad)
            touch(s, (240, 190), after=0.8)
            sent = [w for w in b.dspfpga.words if w >> 24 == 0x6C]
            ok(s.u32("rad_scope") == 1 and cur(s) == "MAIN" and sent and sent[0] == 0x6C020001, "tap on the strip: scope %d %s %s" % (s.u32("rad_scope"), cur(s), sent[:2]), bad)
        s.run_for(1.0); rig.ub.write_png(os.path.join(OUT, "radio_scope_auto%d.png" % auto), *b.framebuffer(s.m.mem))
        s.cmd("ui screen GROUP"); s.run_for(0.2)
        s.m.uc.mem_write(s.syms["set_grp"], struct.pack("<i", 8)); s.run_for(0.4)            # System group: IF-DSP running
        res[auto] = [r for r in rows(s) if "IF-DSP running" in r]
        ok(res[auto] and "DSP own 21D" in res[auto][0], "dsp.own: %s" % rows(s), bad)
        s.cmd("ui screen MAIN"); s.cmd("radio off"); s.cmd("dsp load icom")
        bad += s.problems()
    return dict(passed=not bad, bad=bad, dsp=res)

@test
def t_scope_speed():
    """08J: the history (waterfall / 3D) takes one line per SPEED period (20 .. 0.5 lines/s), each the average (or peak) of the
    frames since the last line; the live trace still follows every frame; SPAN held cycles the speed; slow = less noise"""
    s = new(stations=((14075000, -95.0),), scope=True); bad = []; b = s.board; m = s.m
    radio_on(s, "radio on 14074000 usb")
    m.uc.mem_write(s.syms["mb_dsp_len"], struct.pack("<I", 75380)); m.uc.mem_write(s.syms["mb_dsp_crc"], struct.pack("<I", 0x3B6C8736))   # 21D
    s.cmd("radio scope on"); s.run_for(1.0)
    noise = lambda: (lambda v: sum((x - sum(v) / len(v)) ** 2 for x in v) / len(v))([x for i, x in enumerate(s.m.mem(s.syms["rad_hist_last"], 240)) if abs(i - 125) > 6])
    rates = {}
    for sp, want in (("20", 20), ("2", 2), ("0.5", 0.5)):
        s.cmd("radio scope speed %s" % sp); s.run_for(2.2)
        h0, f0 = s.u32("rad_hist_lines"), s.u32("rad_scope_frames"); s.run_for(4.0)
        rates[sp] = ((s.u32("rad_hist_lines") - h0) / 4.0, (s.u32("rad_scope_frames") - f0) / 4.0, round(noise(), 2))
        ok(abs(rates[sp][0] - min(want, rates[sp][1])) <= max(1.0, 0.3 * want) and rates[sp][1] >= 15, "speed %s: %s lines/s (frames %s/s)" % (sp, rates[sp][0], rates[sp][1]), bad)
    ok(rates["0.5"][2] <= rates["20"][2], "averaging: noise variance %s (0.5/s) vs %s (20/s)" % (rates["0.5"][2], rates["20"][2]), bad)
    s.cmd("radio scope speed 10"); s.cmd("radio scope 3d"); s.cmd("radio scope speed3d 2")
    sp0 = s.u32("rad_3d_speed"); hold(s, "SPAN"); ok(s.u32("rad_3d_speed") == (sp0 + 1) % 6, "SPAN held = 3D speed: %d -> %d" % (sp0, s.u32("rad_3d_speed")), bad)
    s.cmd("radio scope speed3d 2"); s.run_for(8.0)
    rig.ub.write_png(os.path.join(OUT, "radio_scope3d_slow.png"), *b.framebuffer(s.m.mem))
    s.cmd("radio scope peak"); s.run_for(4.0); rig.ub.write_png(os.path.join(OUT, "radio_scope3d_slow_peak.png"), *b.framebuffer(s.m.mem))
    s.cmd("radio scope avg"); s.cmd("radio scope 2d"); s.cmd("radio scope speed 2"); s.run_for(6.0)
    rig.ub.write_png(os.path.join(OUT, "radio_scope2d_slow.png"), *b.framebuffer(s.m.mem))
    s.cmd("radio off")
    b.ifdsp.errors[:] = [e for e in b.ifdsp.errors if "opcode 6c" not in e]
    end(s, bad)
    return dict(passed=not bad, bad=bad, rates=rates)

@test
def t_fonts():
    """0.8K fonts: Nunito (OFL) rasterized at build time to 4-bit alpha; descenders g j p q y hang below the common baseline,
    a x H sit on it (vertical metrics from the font); glyph sheets of every size for the owner (out/radio_font_<name>.png);
    MAIN / ANALOG / MENU with the new fonts"""
    s = new(); bad = []; b = s.board
    t = s.cmd("ui fonts check")
    rows_ = re.findall(r"font (\w+)\s+ascent (\d+) descent (\d+) cap (\d+): bottom g (-?\d+) j (-?\d+) p (-?\d+) q (-?\d+) y (-?\d+) \| a (-?\d+) x (-?\d+) H (-?\d+)", t)
    ok(len(rows_) == 4, "text fonts: %s" % t[-800:], bad)
    for r in rows_:
        name, desc = r[0], [int(v) for v in r[4:9]]; on = [int(v) for v in r[9:12]]
        ok(all(d >= 2 for d in desc) and all(-1 <= v <= 1 for v in on), "font %s: descenders %s, on the baseline %s" % (name, desc, on), bad)
    for n, name in enumerate(("small", "label", "big", "dig_l", "dig_m", "dig_s", "huge")):
        s.cmd("ui fonts %d" % n); s.run_for(0.3)
        rig.ub.write_png(os.path.join(OUT, "radio_font_%s.png" % name), *b.framebuffer(s.m.mem))
    s.cmd("ui fonts"); s.run_for(0.3); rig.ub.write_png(os.path.join(OUT, "radio_font_all.png"), *b.framebuffer(s.m.mem))
    s.run_for(20.5)
    radio_on(s, "radio on 14074000 usb"); s.run_for(1.0)
    for scr in ("MAIN", "ANALOG", "MENU", "GROUP", "DUAL", "BAND"):
        if scr == "GROUP": touch(s, tile(0))
        else: s.cmd("ui screen %s" % scr)
        s.run_for(0.8); rig.ub.write_png(os.path.join(OUT, "radio_fonts_%s.png" % scr), *b.framebuffer(s.m.mem))
    s.cmd("ui screen MAIN"); s.cmd("radio off"); end(s, bad)
    return dict(passed=not bad, bad=bad, metrics=rows_)

@test
def t_aa():
    """0.8K anti-aliasing: Wu lines (spectrum trace, meter arc / needle / ticks), rounded keys with blended corners, soft spectrum
    top, sub-pixel 3D tops; `ui aa off|on` (MENU > Display): the same screens before / after (out/radio_aa_<off|on>_<screen>.png);
    the 3D frame time with AA off and on"""
    s = new(stations=((14075000, -73.0),), scope=True); bad = []; b = s.board; m = s.m
    radio_on(s, "radio on 14074000 usb")
    m.uc.mem_write(s.syms["mb_dsp_len"], struct.pack("<I", 75380)); m.uc.mem_write(s.syms["mb_dsp_crc"], struct.pack("<I", 0x3B6C8736))   # 21D
    s.cmd("radio scope on"); s.cmd("ui screen MAIN"); s.run_for(1.5)
    res = {}
    for aa in ("off", "on"):
        s.cmd("ui aa %s" % aa); s.cmd("radio scope 2d"); s.cmd("ui screen MAIN"); s.run_for(1.5)
        fb = fb565(s); res[aa + "_key_colours"] = len(colours(fb, 4, 14, 238, 246))     # a key's top-left corner
        rig.ub.write_png(os.path.join(OUT, "radio_aa_%s_MAIN.png" % aa), *b.framebuffer(s.m.mem))
        s.cmd("ui screen ANALOG"); s.run_for(1.2); rig.ub.write_png(os.path.join(OUT, "radio_aa_%s_ANALOG.png" % aa), *b.framebuffer(s.m.mem))
        s.cmd("ui screen SCOPE"); s.cmd("radio scope 3d"); s.cmd("radio scope speed3d 2"); s.run_for(5.0)
        s.cmd("radio scope time"); s.run_for(2.0); t = s.cmd("radio scope time")
        mm = re.search(r"longest (\d+) us", t); res[aa + "_3d_us"] = int(mm.group(1)) if mm else None
        rig.ub.write_png(os.path.join(OUT, "radio_aa_%s_SCOPE3D.png" % aa), *b.framebuffer(s.m.mem))
    ok(res["on_key_colours"] > res["off_key_colours"], "rounded corners blended: %s" % res, bad)
    ok(res["on_3d_us"] and res["on_3d_us"] < 50000, "3D frame time with AA: %s" % res, bad)
    s.cmd("radio scope 2d"); s.cmd("ui screen MAIN"); s.cmd("radio off")
    b.ifdsp.errors[:] = [e for e in b.ifdsp.errors if "opcode 6c" not in e]
    end(s, bad)
    return dict(passed=not bad, bad=bad, **res)

@test
def t_wide_span():
    """wide spans (FPGA OWN15 + IF-DSP 22A/B): span codes 4..8 = 100 / 250 / 500 kHz / 1 / 2 MHz in `6C rr ss aa`; SPAN, the menu and
    the zoom gestures cover all nine (2 MHz .. 6 kHz); above 25 MHz at most 250 kHz (SM p76: the IF window is ~1 MHz): a wider span
    is refused there and a retune above 25 MHz brings it down to 250 kHz; the scale edges follow"""
    s = new(stations=((14075000, -73.0),), scope=True); bad = []; b = s.board; m = s.m
    radio_on(s, "radio on 14074000 usb")
    m.uc.mem_write(s.syms["mb_dsp_len"], struct.pack("<I", 75380)); m.uc.mem_write(s.syms["mb_dsp_crc"], struct.pack("<I", 0x3B6C8736))
    s.cmd("radio scope on"); s.run_for(0.5)
    t = s.cmd("radio scope span 8"); s.run_for(0.4)
    ok(p(s, 0x6C) == 0x6C020801 and "SPAN 6.45 MHz" in row(s, 2), "span 8: %08x %r %s" % (p(s, 0x6C), row(s, 2), t[-120:]), bad)
    s.cmd("ui screen MAIN"); s.run_for(0.6); rig.ub.write_png(os.path.join(OUT, "radio_span_wide8.png"), *b.framebuffer(s.m.mem))
    lo, hi = row_scope_edges(s)
    ok(lo.startswith("10 848") and hi.startswith("17 299"), "edges at fs 6.4512 MS/s around 14.074 MHz: %r %r" % (lo, hi), bad)
    s.cmd("ui screen SCOPE"); s.run_for(0.3)
    s.cmd("radio scope span 0"); s.run_for(0.3)                         # 48 kHz, then drag down 2 steps = 100 / 250 kHz
    b.touch.touch(240, 120); s.run_for(0.55)
    for y in range(125, 175, 5): b.touch.touch(240, y); s.run_for(0.05)
    s.run_for(0.3); b.touch.release(); s.run_for(0.5)
    ok(s.u32("rad_span") == 5, "zoom out past 48 kHz: span code %d (want 5 = 250 kHz)" % s.u32("rad_span"), bad)
    seen = []
    for i in range(9): touch(s, "SPAN", after=0.3); seen.append(s.u32("rad_span"))
    ok(sorted(set(seen)) == list(range(9)), "SPAN covers all nine: %s" % seen, bad)
    s.cmd("radio scope span 8"); s.cmd("radio freq 145.5"); s.run_for(0.6)
    ok(s.u32("rad_span") == 5 and p(s, 0x6C) == 0x6C020501, "above 25 MHz: span %d word %08x" % (s.u32("rad_span"), p(s, 0x6C)), bad)
    t = s.cmd("radio scope span 7"); ok("refused" in t and s.u32("rad_span") == 5, "1 MHz at 145 MHz refused: %s" % t[-160:], bad)
    s.cmd("radio off")
    b.ifdsp.errors[:] = [e for e in b.ifdsp.errors if "opcode 6c" not in e]
    end(s, bad)
    return dict(passed=not bad, bad=bad, spans=seen)

@test
def t_noflicker():
    """08J flicker fix (radio: the waterfall / 3D flickered): RADIO draws into a RAM back buffer and copies finished rectangles to
    the visible frame buffer. The visible buffer, sampled at short irregular moments while scope frames are drawn, never shows a
    cleared or half-drawn spectrum (every column has its trace / fill) nor an emptied 3D area"""
    import random
    s = new(stations=((14075000, -73.0),), scope=True); bad = []; b = s.board; m = s.m
    radio_on(s, "radio on 14074000 usb")
    m.uc.mem_write(s.syms["mb_dsp_len"], struct.pack("<I", 75380)); m.uc.mem_write(s.syms["mb_dsp_crc"], struct.pack("<I", 0x3B6C8736))
    s.cmd("radio scope on"); s.run_for(1.5)                            # the SCOPE screen: spectrum y 80..143
    g = b.vdc5.geometry(); rnd = random.Random(7)
    row_of = lambda y: struct.unpack("<480H", s.m.mem(g["fb"] + y * g["stride"], 960))
    worst2d = 0; n2d = 0
    for i in range(120):
        s.run_for(rnd.uniform(0.0007, 0.009))
        rows_ = [row_of(y) for y in range(80, 144, 2)]
        empty = sum(1 for x in range(0, 480, 3) if not any(r[x] in (SCOPE_FILL, SCOPE_CYAN) for r in rows_))
        worst2d = max(worst2d, empty); n2d += 1
    ok(worst2d <= 4, "visible spectrum: up to %d of 160 sampled columns without trace / fill in %d samples" % (worst2d, n2d), bad)
    s.cmd("radio scope 3d"); s.cmd("radio scope speed3d 5"); s.run_for(2.0)
    lit = []
    for i in range(80):
        s.run_for(rnd.uniform(0.0007, 0.009))
        rows_ = [row_of(y) for y in range(150, 232, 3)]
        bg = rows_[-1][2]
        lit.append(sum(1 for r in rows_ for x in range(0, 480, 4) if r[x] != bg))
    ok(min(lit) >= 0.6 * max(lit), "visible 3D: lit pixels between %d and %d (a cleared state would drop near 0)" % (min(lit), max(lit)), bad)
    ok(s.u32("gfx_presents") > 50, "presents: %d" % s.u32("gfx_presents"), bad)
    s.cmd("radio scope 2d"); s.cmd("radio off")
    b.ifdsp.errors[:] = [e for e in b.ifdsp.errors if "opcode 6c" not in e]
    end(s, bad)
    return dict(passed=not bad, bad=bad, worst_2d_empty_cols=worst2d, lit_3d=(min(lit), max(lit)))

@test
def t_supply():
    """0.8L supply readout, only what the hardware measures: Vin = the DC jack (pw.vin_mv; was "Vd"), Vd = the PA supply VDL (SM
    p93 / p86), Iin = the BQ25703A input current in 50 mA steps, valid only while the gated charge manager runs the charger's ADC
    (no write of its own) and a source is there - else "Iin --"; never a made-up total"""
    s = new(); bad = []; b = s.board
    radio_on(s); s.run_for(2.5)
    s.cmd("radio metersel iin"); s.run_for(1.0)
    ok("Iin --" in row(s, 8), "manager off: %r" % row(s, 8), bad)
    s.cmd("radio off")                                                     # (`power` ends RADIO: the manager first, then RADIO)
    t = s.cmd("power charge on"); b.bq.iin_ma = 400; s.run_for(1.5)        # the model's input current: ADCIIN = 8 x 50 mA
    radio_on(s); s.cmd("radio metersel iin"); s.run_for(3.0)
    ok("Iin 0.40A" in row(s, 8), "manager on, IIN 8: %r (%s)" % (row(s, 8), t[-120:]), bad)
    rig.ub.write_png(os.path.join(OUT, "radio_supply_iin.png"), *b.framebuffer(s.m.mem))
    s.cmd("radio metersel vd"); s.run_for(3.0); vd = row(s, 8)
    ok(re.search(r"Vd (\d+\.\dV|--)", vd), "Vd (PA supply): %r" % vd, bad)
    s.cmd("radio metersel vin"); s.run_for(1.0); ok("Vin " in row(s, 8), "Vin: %r" % row(s, 8), bad)
    s.cmd("radio off"); s.cmd("power charge off"); s.run_for(1.0); radio_on(s); s.cmd("radio metersel iin"); s.run_for(1.5)
    ok("Iin --" in row(s, 8), "manager off again: %r" % row(s, 8), bad)
    s.cmd("radio metersel s"); s.cmd("radio off"); end(s, bad)
    return dict(passed=not bad, bad=bad, vd=vd)

@test
def t_scope_look():
    """08L: the waterfall coloured by strength (classic map: noise dark blue, a strong tone warm), the display range (REF .. REF +
    30/45/60/75 dB), the 3D view as a surface drawn back to front (filled, outlined, coloured by level, perspective), its frame time;
    screenshots 2D / 3D / maps (out/radio_look_*.png)"""
    s = new(stations=((14075000, -73.0), (14086000, -100.0)), scope=True); bad = []; b = s.board; m = s.m
    radio_on(s, "radio on 14074000 usb")
    m.uc.mem_write(s.syms["mb_dsp_len"], struct.pack("<I", 75380)); m.uc.mem_write(s.syms["mb_dsp_crc"], struct.pack("<I", 0x3B6C8736))
    s.cmd("radio scope on"); s.cmd("radio scope speed 10"); s.run_for(6.0)
    fb = fb565(s)
    rgbf = lambda c: ((c >> 11) << 3, ((c >> 5) & 63) << 2, (c & 31) << 3)
    tone, noise = rgbf(fb[150][250]), rgbf(fb[150][100])             # (a row the waterfall has filled after 6 s at 10 lines a second)
    ok(tone[0] > 150 and noise[2] >= noise[0] and sum(noise) < 300, "waterfall colours: tone %s noise %s" % (tone, noise), bad)
    rig.ub.write_png(os.path.join(OUT, "radio_look_2d_classic.png"), *b.framebuffer(s.m.mem))
    for mp in ("mono", "theme"):
        s.cmd("radio scope map %s" % mp); s.run_for(5.0); rig.ub.write_png(os.path.join(OUT, "radio_look_2d_%s.png" % mp), *b.framebuffer(s.m.mem))
    s.cmd("radio scope map classic"); s.cmd("radio scope range 30"); s.run_for(5.0)
    rig.ub.write_png(os.path.join(OUT, "radio_look_2d_range30.png"), *b.framebuffer(s.m.mem))
    s.cmd("radio scope range 60"); s.cmd("radio scope 3d"); s.cmd("radio scope speed3d 5"); s.run_for(4.0)
    s.cmd("radio scope time"); s.run_for(2.0); t = s.cmd("radio scope time")
    mm = re.search(r"longest (\d+) us", t); us = int(mm.group(1)) if mm else None
    ok(us is not None and us < 50000, "3D frame time %s us" % us, bad)
    ok(s.u32("rad_3d_hidden") > 100, "painter's order: %d pixels of farther lines covered" % s.u32("rad_3d_hidden"), bad)
    rig.ub.write_png(os.path.join(OUT, "radio_look_3d.png"), *b.framebuffer(s.m.mem))
    s.cmd("ui screen MAIN"); s.run_for(3.0); rig.ub.write_png(os.path.join(OUT, "radio_look_3d_main.png"), *b.framebuffer(s.m.mem))
    s.cmd("radio scope 2d"); s.cmd("radio off")
    b.ifdsp.errors[:] = [e for e in b.ifdsp.errors if "opcode 6c" not in e]
    end(s, bad)
    return dict(passed=not bad, bad=bad, tone=tone, noise=noise, frame_3d_us=us)

@test
def t_meter_label():
    """08L (owner): the meter strip's left label is the meter's VALUE ("S9" / "-73 dBm" with the dBm setting / "Po 5.0W"), not its
    name; the AF/RF/SQL knob shows what it sets and the value ("AF 10", "RF 255", "SQL 0") instead of ">AF", lit after use"""
    s = new(); bad = []; b = s.board
    radio_on(s); s.run_for(1.5)
    ml = lambda: (row(s, 7).split("|") + ["", ""])[:2]
    ok(re.match(r"S\d", ml()[0]) and ml()[1] == "AF 10", "label / knob: %r" % (ml(),), bad)
    s.cmd("radio smeter dbm"); s.run_for(1.0); ok(re.match(r"-\d+ dBm", ml()[0]), "dBm label: %r" % ml()[0], bad)
    s.cmd("radio smeter nodbm"); s.cmd("radio meterval po 50"); s.cmd("radio metersel po"); s.run_for(1.0)
    ok(ml()[0] == "Po 5.0W", "Po label: %r" % ml()[0], bad)
    rig.ub.write_png(os.path.join(OUT, "radio_meter_label_po.png"), *b.framebuffer(s.m.mem))
    s.cmd("radio metersel s"); s.cmd("radio meterval po 0")
    for i in range(4): b.enc_step(1, +1); s.run_for(0.02)
    s.run_for(0.4); ok(ml()[1] == "AF 14" and s.u32("rad_knob_t") != 0, "knob turned (1 a count): %r" % ml()[1], bad)
    key(s, KEY_AFPUSH); ok(ml()[1] == "RF 255", "knob pushed: %r" % ml()[1], bad)
    rig.ub.write_png(os.path.join(OUT, "radio_meter_label_s.png"), *b.framebuffer(s.m.mem))
    s.cmd("radio off"); end(s, bad)
    return dict(passed=not bad, bad=bad)

@test
def t_popup():
    """08L knob popup (POPUP.LAY): turning AF/RF-SQL shows "VOLUME" with a bar and the value, live; the AF/RF-SQL push shows the new
    function ("RF GAIN"); TWIN PBT shows "PBT SHIFT" / "PBT WIDTH"; gone ~1.8 s after the last change, the screen under it intact"""
    s = new(); bad = []; b = s.board
    radio_on(s); s.run_for(1.5)
    before = fb565(s)
    for i in range(12): b.enc_step(1, +1); s.run_for(0.02)
    s.run_for(0.3)
    mid = fb565(s)
    ok(s.u32("rad_pop_kind") == 1 and s.u32("rad_af") == 22 and mid[160][120] != before[160][120], "VOLUME popup: kind %d af %d" % (s.u32("rad_pop_kind"), s.u32("rad_af")), bad)
    rig.ub.write_png(os.path.join(OUT, "radio_popup_volume.png"), *b.framebuffer(s.m.mem))
    key(s, KEY_AFPUSH); ok(s.u32("rad_pop_kind") == 2, "push -> RF GAIN popup: %d" % s.u32("rad_pop_kind"), bad)
    rig.ub.write_png(os.path.join(OUT, "radio_popup_rfgain.png"), *b.framebuffer(s.m.mem))
    for i in range(4): b.enc_step(0, +1); s.run_for(0.02)
    s.run_for(0.3); ok(s.u32("rad_pop_kind") == 4, "PBT shift popup: %d" % s.u32("rad_pop_kind"), bad)
    rig.ub.write_png(os.path.join(OUT, "radio_popup_pbt.png"), *b.framebuffer(s.m.mem))
    s.run_for(2.5)
    after = fb565(s)
    ok(s.u32("rad_pop_kind") == 0 and after[200][240] == before[200][240] and after[150][90] == before[150][90], "popup gone, the screen under it intact", bad)
    s.cmd("radio off"); end(s, bad)
    return dict(passed=not bad, bad=bad, renders=s.u32("rad_pop_renders"))

CFG0 = b"# the owner's own line\nautostart=1\nrunall=0\nfreq=7074000\nnight=0\nfoo=bar\nagc=mid\nagc=fast\n"

@test
def t_settings():
    """0.8J settings menu, persistence round-trip: values changed by touch and MULTI in the editor (CANCEL restores), the
    transverter profile (name by characters, RF by digits), the read-only calibration view, an IF-DSP image that is not an
    allowed boot stream refused by its check; leaving the menu writes RADIO.CFG atomically: the old file as RADIO.BAK, no
    RADIO.TMP left, own lines / unknown keys kept, a managed key replaced in place (duplicate dropped, night= -> theme=); a new
    boot reads every value back"""
    files = {CFG: CFG0, "DIAG/JUNK.LDR": b"\x00" * 4096}
    bad = []
    s = new(flags=2, files=files)
    s.m.run(until=lambda: s.u32("rad_auto_done") == 1, max_seconds=600, chunk=20000); s.run_for(4.0); b = s.board   # (after the post-priming restart)
    ok(s.u32("rad_on") == 1 and s.u32("rad_agc") == 1, "start: on %d agc %d (the later agc= wins at read)" % (s.u32("rad_on"), s.u32("rad_agc")), bad)
    menu_set(s, 0, 1, 1, leave=False)                                  # Display > Theme: NIGHT
    touch(s, ROW(0)); pick(s, 5); touch(s, EDIT["CANCEL"])            # Backlight 100 then CANCEL: back to its value
    ok(s.u32("rad_bl") == 10 and s.u32("rad_theme") == 1, "CANCEL restores: bl %d theme %d" % (s.u32("rad_bl"), s.u32("rad_theme")), bad)
    touch(s, "M_BACK"); touch(s, tile(2)); touch(s, ROW(0))           # Receiver > AGC: MULTI +2 -> SLOW, MULTI push = OK
    multi(s, 2); key(s, KEY_MULTI)
    ok(s.u32("rad_agc") == 3 and cur(s) == "GROUP", "AGC by MULTI: %d %s" % (s.u32("rad_agc"), cur(s)), bad)
    touch(s, ROW(2)); pick(s, 1); touch(s, EDIT["OK"])                 # Dial speed 1/2
    touch(s, "M_BACK"); touch(s, tile(6))                              # Transverters: name "VHF" + RF from 1296000 kHz
    touch(s, ROW(1)); ok(cur(s) == "EDIT" and "XVTR1" in row(s, 1), "name editor: %r" % row(s, 1), bad)
    # characters " A..Z0..9-/." by MULTI: 'X' -> 'V' (-2), 'V' -> 'H' (-14), 'T' -> 'F' (-14), 'R' -> ' ' (-18), '1' -> ' ' (+12, wraps)
    for steps, move in ((-2, True), (-14, True), (-14, True), (-18, True), (12, False)):
        multi(s, steps)
        if move: touch(s, EDIT[">"])
    touch(s, EDIT["OK"])
    name = s.m.mem(s.syms["ui_xv"], 10).split(b"\0")[0].decode(errors="replace")
    ok(name == "VHF", "profile name: %r" % name, bad)
    touch(s, ROW(2))                                                   # RF from: 9 digits, the cursor from the top digit (10^8 kHz)
    for move, plus in ((3, 1), (1, 2), (1, 9), (1, 2)):                # 10^5 x1, 10^4 x2, 10^3 x9, 10^2 x2 = 129 200 kHz
        for i in range(move): touch(s, EDIT[">"], hold=0.12, after=0.15)
        for i in range(plus): touch(s, EDIT["+"], hold=0.12, after=0.15)
    touch(s, EDIT["OK"])
    rf = struct.unpack("<I", s.m.mem(s.syms["ui_xv"] + 12, 4))[0]
    ok(rf == 129200, "RF from: %d kHz (want 129 200 = 100 000 + 20 000 + 9 000 + 200)" % rf, bad)
    touch(s, "M_BACK"); touch(s, tile(7))                              # Calibration: read only
    ok("IARU R1" in row(s, 1) and "-103.8" in row(s, 2), "calibration view: %r %r" % (row(s, 1), row(s, 2)), bad)
    touch(s, ROW(1)); ok(cur(s) == "GROUP", "a read-only row opens nothing: %s" % cur(s), bad)
    rig.ub.write_png(os.path.join(OUT, "radio_ui_calibration.png"), *b.framebuffer(s.m.mem))
    touch(s, "M_BACK"); touch(s, "M_BACK", after=1.0)                  # leaving the menu: saved
    ok(s.u32("set_save_count") == 1 and s.u32("set_dirty") == 0, "saved on leaving the menu: %d" % s.u32("set_save_count"), bad)
    img = s.card.img
    new_cfg = testlib.sd_read(img, CFG) or b""; bak = testlib.sd_read(img, "OPEN705/RADIO.BAK")
    t = new_cfg.decode(errors="replace")
    ok(bak == CFG0, "RADIO.BAK = the old file: %r" % bak, bad)
    ok(testlib.sd_read(img, "OPEN705/RADIO.TMP") is None, "RADIO.TMP left behind", bad)
    for want in ("# the owner's own line", "foo=bar", "freq=7074000", "autostart=1", "runall=0", "theme=night", "agc=slow", "dialdiv=2", "xvtr1=VHF,129200,"):
        ok(want in t, "RADIO.CFG lacks %r: %r" % (want, t), bad)
    ok("night=" not in t and t.count("agc=") == 1 and t.index("agc=") < t.index("foo=bar") + 40, "replaced in place: %r" % t, bad)
    # the IF-DSP image: JUNK.LDR is no boot stream -> refused when checked (receiver off)
    s.cmd("radio off"); s.run_for(0.5); s.cmd("page radio"); s.run_for(0.5)
    touch(s, "MENU"); touch(s, tile(8)); touch(s, ROW(4))              # System > IF-DSP image
    ok("ICOM (IC553)" in row(s, 1), "image choices: %r" % row(s, 1), bad)
    ok("JUNK.LDR" in "".join(rows(s)), "the card's file offered: %s" % rows(s), bad)
    pick(s, 1)
    touch(s, EDIT["OK"], after=1.5)
    ok("refused" in msg(s) or "refused" in s.ram_log()[-3000:], "JUNK.LDR refused by its check: %r" % msg(s), bad)
    touch(s, "M_BACK"); touch(s, "M_BACK", after=1.0)
    t2 = (testlib.sd_read(s.card.img, CFG) or b"").decode(errors="replace")
    ok("JUNK" not in t2, "a refused image is not stored: %r" % t2, bad)
    bad += s.problems()
    # a new boot from the written file
    s2 = new(flags=2, files={CFG: new_cfg})
    s2.m.run(until=lambda: s2.u32("rad_auto_done") == 1, max_seconds=600, chunk=20000); s2.run_for(4.0)
    name2 = s2.m.mem(s2.syms["ui_xv"], 10).split(b"\0")[0].decode(errors="replace")
    ok(s2.u32("rad_theme") == 1 and s2.u32("rad_agc") == 3 and s2.u32("rad_dialdiv") == 2 and name2.startswith("VHF"),
       "round trip: theme %d agc %d dial %d name %r" % (s2.u32("rad_theme"), s2.u32("rad_agc"), s2.u32("rad_dialdiv"), name2), bad)
    s2.cmd("radio off"); bad += s2.problems()
    return dict(passed=not bad, bad=bad, cfg=t)

@test
def t_touch_log():
    """`touch log on|off`: raw touch lines at 25 Hz (pen, x y, raw X Y; z1 z2 when IC41 answers the ADS7846 Z commands, else
    "no Z"); read-only; off stops them"""
    s = new(); bad = []
    t = s.cmd("touch log on"); ok("log on" in t, "on: %s" % t[-200:], bad)
    n0 = s.u32("touch_log_lines"); s.run_for(1.0); n1 = s.u32("touch_log_lines")
    ok(20 <= n1 - n0 <= 30, "lines a second: %d" % (n1 - n0), bad)
    s.board.touch.touch(200, 100); s.run_for(0.4); s.board.touch.release(); s.run_for(0.2)
    log = s.ram_log()[-6000:]
    m_ = re.search(r"touch: t=\d+ pen=1 x=(\d+) y=(\d+) raw \d+ \d+ (z1=\d+ z2=\d+|no Z)", log)
    ok(m_ and abs(int(m_.group(1)) - 200) <= 3 and abs(int(m_.group(2)) - 100) <= 3, "pen line: %s" % (m_.group(0) if m_ else log[-600:]), bad)
    ok("pen=0" in log, "pen up lines", bad)
    t = s.cmd("touch log off"); n2 = s.u32("touch_log_lines"); s.run_for(0.5)
    ok(s.u32("touch_log_lines") == n2, "off: still printing", bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, z=(m_.group(3) if m_ else None))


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
        print("%s m_radio/%-16s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:1800]))
        sys.stdout.flush()
    print("TOTAL m_radio: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
