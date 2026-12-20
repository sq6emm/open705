#!/usr/bin/env python3
"""Emulation tests of the bootloader's screen (main/bootloader/core/disp.c, main/bootloader/core/menu.c, `display` step of main/bootloader/core/main.c).

    python3 emu/uimodel/test_display.py [test ...]      (tools container, after scripts/build.sh)

The image brings the LCD up with the stock VDC5 sequence (the code of main/probes/common/lcd.c), switches
the backlight on through the sub-CPU (main/probes/common/subcpu.c with its frame allow-list) and draws
"open705" with the project URL under it, the firmware-main status and a progress line (Nunito, bootloader 0.5). Checked here on the same board
models as the UI probes (board.py):
  boot     the picture (pixel-exact against a host-side render of the same glyphs, bl_fonts.h), VDC5 = stock,
           frames = wake + backlight only, PNG written to out/svc_display.png
  cmd      `display off | on [level]` on the console
  reset    `reset` on the console: backlight 0, sub-CPU standby, LCD off BEFORE the watchdog starts
  exits    full boot chain: POWER 6 s in the menu, idle timeout, `reboot` from CMD.TXT, hand-over - same
  touch    the menu by touch: buttons, confirm dialog, sliding finger, start of firmware-main
  dead     a sub-CPU that never answers / a frame that breaks off: display skipped, image runs
  fault    the VDC5 register page aborts: step skipped, LCD power off again, image runs
  go       uploaded code (`go`): the display side is put back to its off state first
  sdflags  \\OPEN705\\NODISPLAY, the \\OPEN705\\DISPLAY.TRY guard, `display off` in CMD.TXT, the boot screen
  splash   the boot screen = the start screen shared with the firmware (main/common/splash.h): region + golden, out/splash/bl_splash.png
  budget   image / bss / frame buffer inside the RAM map of main/bootloader/core/link.ld
In every test: no forbidden pin (PWRS, SCRES, SCTXS, ...), only allow-listed frames, no violation of
the machine's I/O allow-list. Evidence: out/display_evidence.txt; exit code 0 = all pass.
"""
import json, os, re, struct, sys, time
HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE); ROOT = os.path.dirname(EMU)
sys.path.insert(0, HERE); sys.path.insert(0, EMU)
from uirig import Session, UsbError, ram_log
from board import Board, PIN, Vdc5, Gpio, regname, write_png
import stockref
import testlib
from testlib import mk_flash, mk_sd, sd_read, sd_ls, sd_fsck
import svcemu
from svcemu import Machine, SDCard
sys.path.insert(0, os.path.join(EMU, "splash"))
import splashlib                                    # the shared start screen (main/common/splash.h, bootloader 0.7)

OUT = os.path.join(ROOT, "out")
EV = []
W, H = 480, 272
TITLE = "open705"
URL = "https://github.com/sq6emm/open705"                  # since bootloader 0.4: the project URL, no author line
VERSION = testlib.BL_TEXT
HINT = "hold POWER: 3 s menu, 10 s recovery"               # bootloader 0.5 (disp.c BOOT_HINT)
MENU_HINT = "tap a button, or POWER: press = next, hold = select"
RESULT_HINT = "tap = back to the menu, POWER = next item"
CONFIRM_HINT = "POWER: press = NO, hold = YES"
LEVEL = 40                                  # default backlight level (of 100)
ALLOWED = re.compile(r"^(fba4a4fe|fba3a3fe|fc0000[0-6][0-9a-f]fe)$")
# the palette (main/bootloader/core/svc.h UI_*, docs/ui_proposal/README.md), RGB565
BG, SURF, LINE, TEXT, DIM, ACC, SELBG, ALARM = 0x0862, 0x1905, 0x29C9, 0xEF7E, 0x9516, 0xFD84, 0x2922, 0xFAC9
LABEL, BIG = 0, 1                           # svc.h BF_LABEL, BF_BIG (0.7: the logo is main/common/splash.h, no font)


def ev(title, text=""):
    EV.append("\n===== %s =====\n%s" % (title, text if isinstance(text, str) else "\n".join(str(x) for x in text)))


def frames_hex(fr): return [f.hex() for f in fr]


# ---------------------------------------------------------------- host-side renderer (the same glyph tables, the same arithmetic)
_fonts = []


def fonts():
    """main/bootloader/core/bl_fonts.h (tools/fontgen_bl.py): [(first, last, glyphs [(off, w, h, x, y, adv)], bits)] in table order"""
    if not _fonts:
        src = open(os.path.join(ROOT, "main", "bootloader", "core", "bl_fonts.h")).read()
        for name, first, last in re.findall(r'\{ "(\w+)", (\d+), (\d+), ', src):
            g = re.search(r"ufg_%s\[\d+\] = \{(.*?)\n\};" % name, src, re.S).group(1)
            b = re.search(r"ufb_%s\[\d+\] = \{(.*?)\n\};" % name, src, re.S).group(1)
            _fonts.append((int(first), int(last), [tuple(int(v) for v in t) for t in re.findall(r"\{ (-?\d+), (-?\d+), (-?\d+), (-?\d+), (-?\d+), (-?\d+) \}", g)],
                           bytes(int(v, 16) for v in re.findall(r"0x([0-9a-f]{2})", b))))
        assert len(_fonts) == 2, "bl_fonts.h: %d fonts" % len(_fonts)
    return _fonts


def _glyph(f, ch):
    first, last, gl, _ = fonts()[f]
    u = ord(ch)
    if not first <= u <= last: u = 32 if first <= 32 <= last else first
    return gl[u - first]


def rgb(p): return ((p >> 11) * 255 // 31, (p >> 5 & 63) * 255 // 63, (p & 31) * 255 // 31)
def uwidth(f, s): return sum(_glyph(f, c)[5] for c in s)


def _mix(fg, bg, a):
    r = ((fg >> 11) * a + (bg >> 11) * (15 - a)) // 15
    g = (((fg >> 5) & 63) * a + ((bg >> 5) & 63) * (15 - a)) // 15
    b = ((fg & 31) * a + (bg & 31) * (15 - a)) // 15
    return r << 11 | g << 5 | b


class Canvas:
    """the frame buffer as disp.c draws it (RGB565), for a pixel-exact comparison"""
    def __init__(self, c=BG): self.p = [[c] * W for _ in range(H)]

    def rect(self, x, y, w, h, c):
        for j in range(max(0, y), min(H, y + h)):
            for i in range(max(0, x), min(W, x + w)): self.p[j][i] = c

    def rrect(self, x, y, w, h, c):                                  # disp_rrect: radius 6
        ins = (4, 2, 1, 1, 0, 0)
        for j in range(6):
            if 2 * j >= h: break
            self.rect(x + ins[j], y + j, w - 2 * ins[j], 1, c); self.rect(x + ins[j], y + h - 1 - j, w - 2 * ins[j], 1, c)
        if h > 12: self.rect(x, y + 6, w, h - 12, c)

    def text(self, f, x, y, fg, bg, s):
        bits = fonts()[f][3]
        for ch in s:
            off, gw, gh, gx, gy, adv = _glyph(f, ch)
            for j in range(gh):
                for i in range(gw):
                    k = j * gw + i
                    a = (bits[off + (k >> 1)] >> (0 if k & 1 else 4)) & 15
                    xx, yy = x + gx + i, y + gy + j
                    if a and 0 <= xx < W and 0 <= yy < H: self.p[yy][xx] = fg if a == 15 else _mix(fg, bg, a)
            x += adv
        return x

    def centre(self, f, y, fg, bg, s): self.text(f, (W - uwidth(f, s)) // 2, y, fg, bg, s)

    def rgb(self):                                                   # as board.framebuffer() shows RGB565 (backlight on)
        return [[((p >> 11) * 255 // 31, (p >> 5 & 63) * 255 // 63, (p & 31) * 255 // 31) for p in row] for row in self.p]


def compare(pix, want, box=(0, 0, W, H), what="screen"):
    """pixel-exact comparison of a box (x, y, w, h) of the screen with the host render"""
    x0, y0, w, h = box
    exp = want.rgb()
    wrong = sum(1 for y in range(y0, y0 + h) for x in range(x0, x0 + w) if pix[y][x] != exp[y][x])
    return ["%s: %d of %d pixels differ from the host render" % (what, wrong, w * h)] if wrong else []


def boot_canvas(status, status_colour, nxt):
    """the boot screen (main/bootloader/core/disp.c disp_boot_screen): the shared region of main/common/splash.h (logo, link, rule:
    rendered from splash_art.h, emu/splash/splashlib.py) + this stage's info lines"""
    c = Canvas()
    for y, row in enumerate(splashlib.region565()): c.p[y] = list(row)
    c.centre(BIG, 186, status_colour, BG, status)
    c.centre(LABEL, 214, ACC, BG, nxt)
    c.text(LABEL, 12, 258, DIM, BG, VERSION)
    c.text(LABEL, W - 12 - uwidth(LABEL, HINT), 258, DIM, BG, HINT)
    return c


ITEMS = ["Start firmware", "Install open705", "Restore ICOM", "Check recovery", "Info", "Reboot"]
def btn_xy(i): return 8 + (i & 1) * 236, 72 + (i >> 1) * 58
def btn_centre(i): x, y = btn_xy(i); return x + 114, y + 25
BTN_W, BTN_H = 228, 50
YES, NO = (350, 165), (130, 165)


def tile(c, x, y, w, h, hot, fill):
    if hot: c.rrect(x, y, w, h, ACC); c.rrect(x + 2, y + 2, w - 4, h - 4, SELBG)
    else: c.rrect(x, y, w, h, fill)


def menu_canvas(sel):
    """the menu (main/bootloader/core/menu.c menu_redraw) without the status line (y 40..60: depends on the radio's state)"""
    c = Canvas()
    c.text(BIG, 12, 28, TEXT, BG, "open705")
    c.text(LABEL, 468 - uwidth(LABEL, VERSION), 28, DIM, BG, VERSION)
    c.rect(12, 63, 456, 1, LINE)
    for i, label in enumerate(ITEMS):
        x, y = btn_xy(i); hot = i == sel; bg = SELBG if hot else SURF
        tile(c, x, y, BTN_W, BTN_H, hot, SURF)
        c.text(BIG, x + 16, y + 32, ACC if hot else DIM, bg, str(i + 1))
        c.text(BIG, x + 40, y + 32, ACC if hot else TEXT, bg, label)
    c.centre(LABEL, 262, DIM, BG, MENU_HINT)
    return c


def check_menu(pix):
    """the menu screen: header, separator, six buttons and the hint pixel-exact, exactly one button highlighted
    (whichever it is); the status line between them is checked by its text in the tests that know the state"""
    for sel in range(6):
        x, y = btn_xy(sel)
        if pix[y + BTN_H // 2][x] == rgb(ACC): break
    else: return ["no button highlighted"]
    c = menu_canvas(sel)
    return compare(pix, c, (0, 0, W, 38), "menu header") + compare(pix, c, (0, 62, W, H - 62), "menu buttons + hint (item %d selected)" % (sel + 1))


def check_status(pix, left, right=None, colour=DIM):
    """the menu's status line (baseline 54) exactly"""
    c = Canvas()
    c.text(LABEL, 12, 54, colour, BG, left)
    if right: c.text(LABEL, 468 - uwidth(LABEL, right), 54, DIM, BG, right)
    return compare(pix, c, (0, 38, W, 24), "status line")


def confirm_canvas():
    """the Restore ICOM question (menu.c, V_CONFIRM)"""
    c = Canvas()
    c.centre(BIG, 40, ALARM, BG, "Restore ICOM firmware?")
    c.centre(LABEL, 72, TEXT, BG, "This replaces the open705 bootloader and firmware")
    c.centre(LABEL, 92, TEXT, BG, "with ICOM's firmware from \\recovery.dat on the card.")
    c.centre(LABEL, 112, DIM, BG, "Keep the power on until the radio restarts.")
    for x, label, hot, fill, fg in ((NO[0] - 90, "NO", 1, SURF, ACC), (YES[0] - 90, "YES", 0, ALARM, BG)):
        tile(c, x, 130, 180, 70, hot, fill)
        c.text(BIG, x + (180 - uwidth(BIG, label)) // 2, 172, fg, SELBG if hot else fill, label)
    c.centre(LABEL, 262, DIM, BG, CONFIRM_HINT)
    return c


def check_result_hint(pix):
    c = Canvas(); c.centre(LABEL, 264, DIM, BG, RESULT_HINT)
    return compare(pix, c, (0, 246, W, H - 246), "result page hint")


# ---------------------------------------------------------------- common checks
def vdc5_matches(board, fb):
    """VDC5 registers, write order and LCD pin functions exactly as the stock sequence leaves them"""
    steps, _ = stockref.lcd_sequence()
    want = stockref.final_state(steps, 0, fb=fb)
    bad = []
    for a, v in sorted(want.items()):
        if Vdc5.LO <= a < Vdc5.HI and board.vdc5.r.get(a) != v:
            bad.append("%08x: image %s, stock %08x" % (a, board.vdc5.r.get(a), v))
    for a in board.vdc5.r:
        if a not in want: bad.append("%08x written by the image only" % a)
    for ph, kind, a, sz, mask, val in steps:
        if kind == "w" and Gpio.LO <= a < Gpio.HI and "PSR" not in regname(a):
            if board.gpio.read(a, sz) & mask != val: bad.append("%s: bits %04x differ from stock" % (regname(a), mask))
    order_stock = [a for ph, kind, a, sz, mask, val in steps if kind == "w" and Vdc5.LO <= a < Vdc5.HI]
    if order_stock != [a for a, sz, v in board.vdc5.log[:len(order_stock)]]: bad.append("VDC5 write order differs from stock")
    return bad


def safety(b, m):
    """what must hold in every run; -> list of problems"""
    g, bad = b.gpio, []
    if m.violations: bad.append("violations: %s" % m.violations[:4])
    if b.violations: bad.append("board violations: %s" % b.violations[:4])
    for f in frames_hex(b.sub.frames):
        if not ALLOWED.match(f): bad.append("frame %s is not wake / standby / backlight" % f)
    if b.sub.unknown: bad.append("frames the sub-CPU model rejects: %s" % frames_hex(b.sub.unknown))
    for name in ("PWRS", "PSVS", "SCRES", "SCTXS", "RESL", "DRESD", "DRESDD", "DMSTB", "DPSTB", "DSP_PD"):
        if g.out(name) is not None: bad.append("%s is driven (%s)" % (name, g.out(name)))
    for k, n, v in g.log:                                       # PWRS = P7_15: never a set/reset bit, never an output, never a function pin
        if n == 7 and ((k in ("PSR", "PMSR", "PMCSR") and v >> 16 & 0x8000) or (k == "PM" and not v & 0x8000) or (k in ("PMC", "P") and v & 0x8000)):
            bad.append("P7_15 (PWRS) touched: %s7 = %x" % (k, v)); break
    if any(e[1].startswith("PWRS") for e in b.events): bad.append("PWRS event")
    return bad


def display_off_state(b):
    """[] when backlight, sub-CPU and LCD are back in the state before the display step"""
    g, bad = b.gpio, []
    st = b.picture_state()
    if st["power"] or g.out("LCD_PWS") is not None: bad.append("LCD_PWS still driven (%s)" % g.out("LCD_PWS"))
    if g.out("LCD_ON") is not None: bad.append("LCD_ON still driven (%s)" % g.out("LCD_ON"))
    if st["pins"]: bad.append("pixel bus pins still on VDC5")
    if st["scanning"]: bad.append("VDC5 still scanning")
    if b.sub.backlight: bad.append("backlight %d" % b.sub.backlight)
    if b.sub.mode != 1 and not b.sub.dead: bad.append("sub-CPU not in standby (mode %d)" % b.sub.mode)
    for name in ("SCTRG", "SCTXD", "SCSCK"):
        if g.out(name) is not None: bad.append("%s still driven" % name)
    if not b.cpg.stopped(0xFCFE0424, 4): bad.append("SCIF3 clock left running")
    return bad


def u32(m, name): return struct.unpack("<I", m.mem(m.syms[name], 4))[0]
def s32(m, name): return struct.unpack("<i", m.mem(m.syms[name], 4))[0]


def console_facts(s):
    """version, build id, mode and LED code as the console and the log give them"""
    ver = s.h.cmd("ver")
    info = s.h.cmd("info", insns=600_000_000)
    mv = re.search(r"(bootloader [\d.]+) monitor \(built src (\w+)\)", ver)
    ml = re.search(r"main loop: .*LED code (-?\d+)", ram_log(s.m))
    return (mv.group(1) if mv else None, mv.group(2) if mv else None, "menu" if u32(s.m, "menu_active") else "-", int(ml.group(1)) if ml else None, info)


_base = {}


def baseline_dirs():
    """pin directions / functions of the image with the display step disabled (what 'released' means)"""
    if "d" not in _base:
        s = Session()
        _base["d"] = s.board.gpio.directions()
        _base["led"] = s32(s.m, "led_cur_code")
    return _base["d"]


def dirs_diff(b):
    want, now = baseline_dirs(), b.gpio.directions()
    return ["%s%d %04x (off state %04x)" % (k, n, now[(k, n)], v) for (k, n), v in sorted(want.items()) if now[(k, n)] != v]


# ---------------------------------------------------------------- tests
def t_boot():
    """the boot screen: text, VDC5 = stock, backlight through the two allowed frames, nothing else touched"""
    s = Session(display=True)
    b, m = s.board, s.m
    ver, build, mode, code, info = console_facts(s)
    fb = m.syms.get("disp_fb", 0)
    st = b.picture_state()
    geo = b.vdc5.geometry()
    pix = s.png(os.path.join(OUT, "svc_display.png"))
    lines = [("open705", "header, 19 px"), (VERSION, "header right, 14 px"), (MENU_HINT, "hint, 14 px"), ("firmware missing | recovery.dat: none", "status line")]
    scr = check_menu(pix) + check_status(pix, "firmware missing", "recovery.dat: none", ALARM)
    vm = vdc5_matches(b, fb)
    fr = frames_hex(b.sub.frames)
    log = ram_log(m)
    order = [log.find("step: " + x) for x in ("sd", "flash", "console", "display", "command file")]
    saf = safety(b, m)
    disp = s.h.cmd("display")
    ok = (ver == VERSION and build and not scr and not vm and st == dict(power=True, disp=True, pins=True, scanning=True, backlight=LEVEL)
          and geo["fb"] == fb and fb and geo["stride"] == 960 and geo["lines"] == H and geo["width"] == W and geo["fmt"] == 0
          and fr == ["fba4a4fe", "fc0000%02xfe" % LEVEL] and b.sub.mode == 2 and not b.sub.txq and b.sub.cur is None
          and -1 not in order and order == sorted(order) and not saf and not b.wdt.running() and b.wdt.starts == 0
          and VERSION in info and "display on" in disp and "backlight %d" % LEVEL in disp
          and all(bm[5] in open(os.path.join(ROOT, "build", "svc.bin"), "rb").read() for bm in splashlib.art()["bm"])     # 0.7: logo + project URL = the bitmaps of main/common/splash_art.h
          and "SQ6EMM" not in open(os.path.join(ROOT, "build", "svc.bin"), "rb").read().decode("latin1") and mode == "menu")
    ev("menu screen (no firmware-main)", ["texts expected on the screen:"] + ["  %s: %s" % (w, t) for t, w in lines] +
       ["screen vs host render: %s" % (scr or "identical"), "VDC5 vs stock: %s" % (vm or "identical"), "layer: %s" % geo, "picture state: %s" % st,
        "frames to the sub-CPU: %s" % fr, "events: %s" % b.events, "safety: %s" % (saf or "ok"), "`display`: %s" % disp.strip(),
        "log:", "\n".join(l for l in log.splitlines() if "display" in l or "step:" in l)])
    return dict(passed=bool(ok), version=ver, build=build, mode=mode, led_code=code, screen=scr[:3], vdc5=vm[:3], frames=fr, state=st, safety=saf[:3],
                png="out/svc_display.png")


def t_cmd():
    """`display off` puts everything back, `display on [level]` brings it up again, bad arguments do nothing"""
    s = Session(display=True)
    b, m = s.board, s.m
    r_off = s.h.cmd("display off")
    off = display_off_state(b) + dirs_diff(b)
    f_off = frames_hex(b.sub.frames)
    n = len(b.gpio.log)
    r_bad = s.h.cmd("display on 101") + s.h.cmd("display bogus") + s.h.cmd("display on 0")
    untouched = not [w for w in b.gpio.log[n:] if w[1] != 10] and len(b.sub.frames) == len(f_off)      # (port 10 = the Power LED, it keeps flashing)
    r_on = s.h.cmd("display on 60")
    st = b.picture_state()
    ver, build, mode, code, _ = console_facts(s)
    scr = check_menu(s.png(os.path.join(OUT, "svc_display_again.png")))
    r_lvl = s.h.cmd("display on 25")       # already on: only the level changes
    lvl = b.sub.backlight
    r_off2 = s.h.cmd("display off")
    r_off3 = s.h.cmd("display off")       # already off: nothing is sent
    fr = frames_hex(b.sub.frames)
    saf = safety(b, m)
    ok = (not off and f_off == ["fba4a4fe", "fc0000%02xfe" % LEVEL, "fc000000fe", "fba3a3fe"] and untouched and r_bad.count("ERR") == 3
          and "OK" in r_off and "OK" in r_on and st == dict(power=True, disp=True, pins=True, scanning=True, backlight=60) and not scr and lvl == 25
          and fr[4:] == ["fba4a4fe", "fc00003cfe", "fc000019fe", "fc000000fe", "fba3a3fe"] and not display_off_state(b) and not dirs_diff(b)
          and "OK" in r_off2 and "OK" in r_off3 and not saf)
    ev("display off / on", [r_off, r_bad, r_on, r_lvl, r_off2, r_off3, "frames: %s" % fr, "after the first off: %s" % (off or "everything released")])
    return dict(passed=bool(ok), off=off[:4], frames=fr, state_after_on=st, level=lvl, safety=saf[:3], bad_args_touch_nothing=untouched)


def t_reset():
    """console `reset`: the display side is switched off before the watchdog is started"""
    s = Session(display=True)
    b, m = s.board, s.m
    t0 = m.t()
    s.h.write(b"reset\r")
    try: s.h.pump(lambda: b.wdt.running(), insns=40_000_000, chunk=500)
    except UsbError: pass
    started, t1 = b.wdt.running(), m.t()
    off = display_off_state(b) + dirs_diff(b)
    fr = frames_hex(b.sub.frames)
    evs = [e[1] for e in b.events]
    saf = safety(b, m)
    ok = (started and not off and fr == ["fba4a4fe", "fc0000%02xfe" % LEVEL, "fc000000fe", "fba3a3fe"] and evs[-2:] == ["backlight 0", "sub-CPU standby"]
          and t1 - t0 < 1.0 and not saf)
    ev("reset with the display on", ["watchdog started: %s, %.0f ms after the command" % (started, (t1 - t0) * 1e3), "frames: %s" % fr, "events: %s" % b.events,
                                    "state at the moment the watchdog starts: %s" % (off or "backlight 0, sub-CPU standby, LCD off, pins released")])
    return dict(passed=bool(ok), wdt_started=started, ms_to_reset=round((t1 - t0) * 1e3), off=off[:4], frames=fr, safety=saf[:3])


kw_until_display = [False]


def _chain(files=None, card=True, ui=None, **kw):
    kw_until_display[0] = kw.pop("until_display", False)
    """the real chain: reset vector -> start code -> bootloader, with the UI board. A valid firmware-main is in
    flash and POWER is held 3.6 s (menu forced) unless the caller says otherwise."""
    fl = mk_flash(kw.pop("main", testlib.fwm("ok")))
    img = mk_sd(files or {}) if card else None
    kw.setdefault("pwrk", lambda t: 0 if t < 3.6 else 1)
    m = Machine(fl, SDCard(img) if card else None, testlib.syms(), usb=False, ui=ui if ui is not None else True, **kw)
    a = m.syms["main_loop_running"]
    if kw_until_display[0]:
        kw_until_display[0] = False
        t_on = []
        def u():
            if not t_on and m.phase == "svc" and m.ui.picture_visible() and m.ui.sub.backlight == LEVEL: t_on.append(m.t())
            return bool(t_on) and m.t() > t_on[0] + 0.4
        return m, fl, m.run(until=u, max_seconds=300, chunk=20000)
    r = m.run(until=lambda: struct.unpack("<I", m.mem(a, 4))[0] == 1, max_seconds=300)
    return m, fl, r


def _sdlog(m): return (sd_read(m.card.img, "OPEN705/LOG.TXT") or b"").decode(errors="replace")


def t_exits():
    """POWER 6 s in the menu, idle timeout, `reboot` in CMD.TXT: backlight off, sub-CPU standby, LCD off, touch pins released - then
    the reset. Hand-over to firmware-main (0.7): the picture stays lit for it (layer on 0x20900000), touch pins released"""
    res, out = {}, []
    # the off state of this rig: the same chain with the step disabled by \OPEN705\NODISPLAY
    m0, _, _ = _chain({"OPEN705/NODISPLAY": b""})
    want = m0.ui.gpio.directions()
    def judge(tag, m, r, on_before, t_exit):
        b = m.ui
        now = b.gpio.directions()
        own = {3: 0x1C70, 5: 0x001C, 6: 0xFF80, 7: 0x0A00, 8: 0x8000, 10: 0xFF00, 11: 0xF000}       # the display side's pins (the SD pins differ without a card)
        diff = ["%s%d" % k for k in sorted(want) if (now[k] ^ want[k]) & own.get(k[1], 0)]
        fr = frames_hex(b.sub.frames)
        t_bl = [t for t, e in b.events if e == "backlight 0"]
        res[tag] = dict(run=r, on_before=on_before, off=display_off_state(b) + diff, frames=fr, safety=safety(b, m),
                        ms_backlight_off_to_reset=round((m.t() - t_bl[-1]) * 1e3) if t_bl else None)
        res[tag]["ok"] = (r == (t_exit if isinstance(t_exit, str) else "reset:wdt") and on_before and not res[tag]["off"] and fr[-2:] == ["fc000000fe", "fba3a3fe"] and fr[:2] == ["fba4a4fe", "fc0000%02xfe" % LEVEL]
                          and len(fr) == 4 and not res[tag]["safety"] and t_bl and m.t() - t_bl[-1] < 0.5)
        out.append("--- %s ---\n%s\nevents: %s" % (tag, json.dumps(res[tag], default=str), b.events))
    m, fl, r = _chain(card=False)                                   # menu, POWER held 6 s = restart; no card
    on = m.ui.picture_visible() and m.ui.sub.backlight == LEVEL
    t1 = m.t(); m.pwrk = lambda t: 0 if t1 + 0.5 < t < t1 + 7.5 else 1
    r = m.run(until=lambda: m.t() > t1 + 12, max_seconds=600)
    judge("power_6s", m, r, on, t1)
    m = Machine(mk_flash(testlib.fwm("ok")), SDCard(mk_sd({})), testlib.syms(), usb=False, ui=True)     # normal start: hand-over
    seen = []
    def watch0():
        if m.phase == "svc" and m.ui.picture_visible() and m.ui.sub.backlight == LEVEL: seen.append(1)
        return False
    m.stop_at["handover"] = True
    r = m.run(until=watch0, max_seconds=300, chunk=20000)
    # bootloader 0.7 (owner decision 2026-12-20): a normal start leaves the picture lit for firmware-main - copied to 0x20900000, layer 2
    # scanning it, LCD power / LCD_ON / pixel pins on, the sub-CPU in mode 2 with the backlight on, no exit frame; the touch pins released
    # and the SCIF3 link closed (emu/splash/test_handover.py follows it into the firmware)
    b = m.ui; fr = frames_hex(b.sub.frames); fbm = 0x20900000
    res["handover"] = dict(run="handover" if m.handover else r, on_before=bool(seen), lit=b.picture_visible() and b.sub.backlight == LEVEL, frames=fr,
                           layer="%08x" % b.vdc5.geometry()["fb"], picture_copied=m.mem(fbm, 480 * 272 * 2) == m.mem(m.syms["disp_fb"], 480 * 272 * 2),
                           touch_pins_inputs=(b.gpio.get("PM", 3) & 0x0430) == 0x0430, scif3_pins_inputs=(b.gpio.get("PM", 5) & 0x001C) == 0x001C,
                           safety=safety(b, m), logged="display: stays on for firmware-main" in _sdlog(m))
    h = res["handover"]
    h["ok"] = (h["run"] == "handover" and h["on_before"] and h["lit"] and fr == ["fba4a4fe", "fc0000%02xfe" % LEVEL] and h["layer"] == "%08x" % fbm
               and h["picture_copied"] and h["touch_pins_inputs"] and h["scif3_pins_inputs"] and not h["safety"] and h["logged"])
    out.append("--- handover ---\n%s\nevents: %s" % (json.dumps(h, default=str), b.events))
    m, fl, r = _chain({"OPEN705/CMD.TXT": b"idle 1\n"}, ccnt_step=svcemu.CPU_HZ // 2000)
    on = m.ui.picture_visible() and m.ui.sub.backlight == LEVEL
    t1 = m.t()
    r = m.run(until=lambda: m.t() > t1 + 100, max_seconds=900)
    judge("idle_timeout", m, r, on, t1)
    log_idle = _sdlog(m)
    m = Machine(mk_flash(testlib.fwm("ok")), SDCard(mk_sd({"OPEN705/CMD.TXT": b"reboot\n"})), testlib.syms(), usb=False, ui=True)
    seen = []
    def watch():
        if m.phase == "svc" and m.ui.picture_visible() and m.ui.sub.backlight == LEVEL: seen.append(1)
        return False
    r = m.run(until=watch, max_seconds=300, chunk=20000)
    judge("cmdfile_reboot", m, r, bool(seen), 0)
    res["cmdfile_reboot"]["retired"] = "CMD.DONE" in " ".join(sd_ls(m.card.img, "/OPEN705")).upper()
    res["cmdfile_reboot"]["fsck"] = sd_fsck(m.card.img)[0]
    ok = all(v["ok"] for v in res.values()) and res["cmdfile_reboot"]["retired"] and res["cmdfile_reboot"]["fsck"] == 0 and "display: off" in log_idle
    ev("exit paths", out + ["log of the idle-timeout run:", "\n".join(l for l in log_idle.splitlines() if "display" in l or "idle" in l)])
    return dict(passed=bool(ok), **res)


def t_dead():
    """no answer from the sub-CPU, or a frame that breaks off: no display, everything off, the image runs on"""
    res, out = {}, []
    baseline_dirs()
    s = Session(display=True, sub_dead=True)
    b, m = s.board, s.m
    ver, build, mode, code, info = console_facts(s)
    tx = [(o, v) for o, v in b.scif3.log if o == 0xC]
    log = ram_log(m)
    res["silent"] = dict(off=display_off_state(b) + dirs_diff(b), bytes_sent=len(tx), frames=frames_hex(b.sub.frames), led_code=s32(m, "led_cur_code"),
                         faults=s32(m, "panic_count"), safety=safety(b, m), sctrg_pulled_low=any(w == ("PSR", 7, 0x08000000) for w in b.gpio.log),
                         logged="display: skipped" in log and "SCACK (P7_9) not high" in log, console_ok="OK" in info)
    r_on = s.h.cmd("display on")
    res["silent"]["display_on_again"] = r_on.strip().splitlines()[-2:] if r_on.strip() else []
    res["silent"]["ok"] = (not res["silent"]["off"] and not tx and not res["silent"]["frames"] and res["silent"]["led_code"] == _base["led"]
                           and res["silent"]["faults"] == 0 and not res["silent"]["safety"] and not res["silent"]["sctrg_pulled_low"]
                           and res["silent"]["logged"] and res["silent"]["console_ok"] and "ERR" in r_on and not display_off_state(b) and not dirs_diff(b))
    out += ["--- silent sub-CPU ---", "\n".join(l for l in log.splitlines() if "display" in l), r_on]
    # the backlight frame stops after two bytes: a partial frame sits in the sub-CPU -> nothing more may be sent
    s = Session(display=True, pre_boot=lambda bd: setattr(bd.scif3, "tx_stall_at", 4 + 2))
    b, m = s.board, s.m
    log = ram_log(m)
    info = s.h.cmd("info", insns=600_000_000)
    g = b.gpio
    lcd_off = [x for x in display_off_state(b) if "sub-CPU" not in x and "backlight" not in x] + dirs_diff(b)
    res["midframe"] = dict(frames=frames_hex(b.sub.frames), partial=bytes(b.sub.rx).hex(), bytes_out=b.scif3.tx_count, lcd_off=lcd_off,
                           told="remove battery + DC + USB" in log, led_code=s32(m, "led_cur_code"), safety=safety(b, m), console_ok="OK" in info)
    n = b.scif3.tx_count
    r_on = s.h.cmd("display on")
    res["midframe"]["display_on_refused"] = "ERR" in r_on and b.scif3.tx_count == n and not b.lcd_powered()
    res["midframe"]["ok"] = (res["midframe"]["frames"] == ["fba4a4fe"] and res["midframe"]["partial"] == "fc00" and res["midframe"]["bytes_out"] == 6
                             and not lcd_off and res["midframe"]["told"] and res["midframe"]["led_code"] == _base["led"] and not res["midframe"]["safety"]
                             and res["midframe"]["console_ok"] and res["midframe"]["display_on_refused"])
    out += ["--- frame breaks off ---", "\n".join(l for l in log.splitlines() if "display" in l), r_on]
    ev("dead sub-CPU / broken frame", out)
    return dict(passed=all(v["ok"] for v in res.values()), **res)


def t_fault():
    """CPU fault inside the display step (the VDC5 register page aborts): skipped, LCD power off again, image runs"""
    baseline_dirs()
    s = Session(display=True, unmapped=(0xFCFF7000,))
    b, m = s.board, s.m
    log = ram_log(m)
    info = s.h.cmd("info", insns=600_000_000)
    off = display_off_state(b) + dirs_diff(b)
    res = dict(off=off[:6], faults=s32(m, "panic_count"), led_code=s32(m, "led_cur_code"), frames=frames_hex(b.sub.frames), safety=safety(b, m),
               logged="FAULT in step display: dabt" in log, console_ok="OK" in info, exceptions=[(k, hex(pc), hex(a)) for k, pc, a in m.exc_log][:3],
               lcd_pws_was_on=any(w == ("PSR", 8, 0x80008000) for w in b.gpio.log))
    ok = (not off and res["faults"] == 1 and res["led_code"] == _base["led"] and not res["frames"] and not res["safety"] and res["logged"]
          and res["console_ok"] and res["lcd_pws_was_on"] and "main loop" in log)
    ev("fault in the display step", ["\n".join(l for l in log.splitlines() if "display" in l or "FAULT" in l or "main loop" in l), "state: %s" % (off or "everything released")])
    return dict(passed=bool(ok), **res)


def t_go():
    """uploaded code never starts with the display side on: `go` switches it off first; a probe then runs as before"""
    s = Session(display=True)
    b, m = s.board, s.m
    on = b.picture_visible() and b.sub.backlight == LEVEL
    s.upload("display_lcd"); s.go(1, 0, 0, 55)
    s.until("probe display_lcd")
    at_start = dict(frames=frames_hex(b.sub.frames), off=display_off_state(b) + dirs_diff(b))
    s.until("picture is on")
    lit = b.sub.backlight
    s.key("q")
    r0 = s.finish()
    fr = frames_hex(b.sub.frames)
    clean = [c for c in s.clean() if not c.startswith("pins not released")]      # (the rig compares with the state before `go`: display on)
    after = display_off_state(b) + dirs_diff(b)
    r_on = s.h.cmd("display on")
    back = b.picture_visible() and b.sub.backlight == LEVEL
    saf = [x for x in safety(b, m) if "fc0d02fe" not in x and "fc0c3ffe" not in x]   # the probe's own report requests
    ok = (on and at_start["frames"] == ["fba4a4fe", "fc0000%02xfe" % LEVEL, "fc000000fe", "fba3a3fe"] and not at_start["off"] and r0 == 0 and lit == 55
          and fr[4:] == ["fba4a4fe", "fc000037fe", "fc0d02fe", "fc0c3ffe", "fc000000fe", "fba3a3fe"] and not clean and not after
          and "OK" in r_on and back and not saf and "display: off (uploaded code" in ram_log(m))
    ev("go with the display on", [s.out[:1500], "frames: %s" % fr, "state when the probe printed its first line: %s" % at_start, r_on])
    return dict(passed=bool(ok), at_start=at_start, r0=r0, frames=fr, clean=clean, after=after[:4], back_on=back, safety=saf[:3])


def t_sdflags():
    r"""\OPEN705\NODISPLAY, the \OPEN705\DISPLAY.TRY guard and `display off` in CMD.TXT; the boot screen in the real chain"""
    res, out = {}, []
    m, fl, r = _chain({})                                           # plain boot with a card
    b = m.ui
    ls = [x.upper() for x in sd_ls(m.card.img, "/OPEN705")]
    res["plain"] = dict(run=r, on=b.picture_visible() and b.sub.backlight == LEVEL, try_left=any("DISPLAY.TRY" in x for x in ls), fsck=sd_fsck(m.card.img)[0],
                        safety=safety(b, m), led_code=s32(m, "led_cur_code"), flash_unchanged=m.flash_now() == fl)
    res["plain"]["ok"] = (r == "until" and res["plain"]["on"] and not res["plain"]["try_left"] and res["plain"]["fsck"] == 0 and not res["plain"]["safety"]
                          and res["plain"]["led_code"] == 1 and res["plain"]["flash_unchanged"])
    pix = b.framebuffer(m.mem)[2]
    res["plain"]["screen"] = (check_menu(pix) + check_status(pix, "firmware dummy-ok 1.0", "recovery.dat: none"))[:3]
    res["plain"]["ok"] = res["plain"]["ok"] and not res["plain"]["screen"]
    write_png(os.path.join(OUT, "svc_display_chain.png"), W, H, pix)
    # the boot screen: POWER down for 2.5 s (a short press = normal start); looked at 0.4 s after the display came on
    m2, _, _ = _chain({}, pwrk=lambda t: 0 if t < 2.5 else 1, until_display=True)
    pix2 = m2.ui.framebuffer(m2.mem)[2]
    write_png(os.path.join(OUT, "svc_display.png"), W, H, pix2)
    lines = ["open705", URL, "firmware dummy-ok 1.0", "starting ...", VERSION, HINT]          # bootloader 0.5: no build id on the screen (console `ver`, menu Info)
    res["boot_screen"] = dict(lines=lines, screen=compare(pix2, boot_canvas("firmware dummy-ok 1.0", TEXT, "starting ..."), what="boot screen")[:3], t=round(m2.t(), 2), on=m2.ui.picture_visible())
    res["boot_screen"]["ok"] = not res["boot_screen"]["screen"] and res["boot_screen"]["on"]
    for tag, files, needle in (("nodisplay", {"OPEN705/NODISPLAY": b""}, "NODISPLAY"), ("try_guard", {"OPEN705/DISPLAY.TRY": b""}, "DISPLAY.TRY")):
        m, fl, r = _chain(files)
        b = m.ui
        log = _sdlog(m)
        ls = [x.upper() for x in sd_ls(m.card.img, "/OPEN705")]
        lcd_writes = [w for w in b.gpio.log if w[1] in (5, 6) or (w[1] == 8 and w[0] != "PIBC") or (w[1] == 7 and w[0] == "PSR" and w[2] >> 16 & 0x0A00)]
        res[tag] = dict(run=r, lcd_port_writes=len(lcd_writes), vdc5_writes=len(b.vdc5.log), scif3_writes=len(b.scif3.log), frames=frames_hex(b.sub.frames),
                        logged=[l for l in log.splitlines() if "display" in l][-1:], file_kept=any(needle in x for x in ls), led_code=s32(m, "led_cur_code"),
                        safety=safety(b, m))
        res[tag]["ok"] = (r == "until" and not lcd_writes and not b.vdc5.log and not b.scif3.log and not b.sub.frames and res[tag]["file_kept"]
                          and res[tag]["led_code"] == 1 and not res[tag]["safety"] and bool(res[tag]["logged"]) and needle in res[tag]["logged"][0])
    m, fl, r = _chain({"OPEN705/CMD.TXT": b"display off\n"})
    b = m.ui
    res["cmdfile_off"] = dict(run=r, off=display_off_state(b), frames=frames_hex(b.sub.frames), retired="CMD.DONE" in " ".join(sd_ls(m.card.img, "/OPEN705")).upper(),
                              safety=safety(b, m))
    res["cmdfile_off"]["ok"] = (r == "until" and not res["cmdfile_off"]["off"] and res["cmdfile_off"]["frames"] == ["fba4a4fe", "fc0000%02xfe" % LEVEL, "fc000000fe", "fba3a3fe"]
                                and res["cmdfile_off"]["retired"] and not res["cmdfile_off"]["safety"])
    ev("card switches", [json.dumps(res, indent=1, default=str)])
    return dict(passed=all(v["ok"] for v in res.values()), **res)


def _log_since(m, mark): return _sdlog(m)[mark:]


def t_touch():
    """the menu by touch: buttons, the confirm dialog of Restore ICOM (NO lies where the button was, YES elsewhere),
    a resting / wandering finger does nothing, the result page, Start firmware: hand-over with the touch pins released"""
    m, fl, r = _chain({})
    b, tch = m.ui, m.ui.touch
    res = {}
    def wait(secs):
        t1 = m.t() + secs
        return m.run(until=lambda: m.t() >= t1, max_seconds=300)
    def tap(x, y, secs=0.15, after=0.25):
        tch.touch(x, y); r1 = wait(secs); tch.release()
        return wait(after) if r1 == "until" else r1
    def view(): return s32(m, "view") if "view" in m.syms else None
    def shot(name):
        pix = b.framebuffer(m.mem)[2]; write_png(os.path.join(OUT, name), W, H, pix); return pix
    wait(0.3)
    res["menu_screen"] = check_menu(shot("menu.png"))[:3]
    n0 = len(_sdlog(m))
    tap(470, 20)                                                   # not on a button
    tap(240, 136)                                                  # the gap between the two columns
    res["outside_buttons_nothing"] = "menu: touch" not in _log_since(m, n0)
    for k in range(22):                                            # a finger that slides across the button row: it has moved 20 pixels
        tch.touch(20 + k * 20, btn_centre(4)[1])                   # before every sample (X + Y conversion), so never 3 samples in one place
        c0 = len(tch.conversions)
        m.run(until=lambda: len(tch.conversions) >= c0 + 2, max_seconds=60, chunk=300)
    res["slide_samples"] = len(tch.conversions)
    tch.release(); wait(0.2)
    res["wandering_finger_nothing"] = "action:" not in _log_since(m, n0)
    tap(*btn_centre(4))                                            # 5 Info
    lg = _log_since(m, n0)
    res["info_by_touch"] = "menu: touch at" in lg and ": item 5" in lg and "action: info -> ok" in lg
    pix = shot("menu_result.png")
    res["result_page"] = check_result_hint(pix)[:2]
    tap(240, 100)
    res["back_to_menu"] = check_menu(shot("menu_again.png"))[:3]
    # Restore ICOM: the finger stays down on the button -> the question appears and is NOT answered by that touch
    n1 = len(_sdlog(m))
    tch.touch(*btn_centre(2)); wait(3.0)
    lg = _log_since(m, n1)
    pix = shot("menu_confirm.png")
    res["confirm_dialog"] = compare(pix, confirm_canvas(), what="confirm dialog")[:2]
    res["held_finger_does_not_answer"] = "needs a confirmation" in lg and ": YES" not in lg and ": NO" not in lg and "cancelled" not in lg and "action:" not in lg
    tch.release(); wait(0.3)
    tap(*NO)
    lg = _log_since(m, n1)
    res["no_cancels"] = "touch at 1" in lg and ": NO" in lg and "menu: cancelled - nothing done" in lg and "action:" not in lg
    n2 = len(_sdlog(m))
    tap(*btn_centre(2)); tap(240, 20)                              # question again; a touch beside YES / NO does nothing
    still = "cancelled" not in _log_since(m, n2) and "action:" not in _log_since(m, n2)
    tap(*YES, after=1.5)
    lg = _log_since(m, n2)
    res["yes_runs_the_action"] = still and ": YES" in lg and "action: restoreicom /recovery.dat YES-RESTORE-ICOM" in lg and "FAILED" in lg   # no file on this card
    res["nothing_written"] = m.flash_now()[:0xF0000] == fl[:0xF0000] and m.flash_now()[0x100000:] == fl[0x100000:]
    tap(240, 100)                                                  # leave the result page
    tch_conv = len(tch.conversions)
    m.stop_at["handover"] = True
    r = tap(*btn_centre(0), after=3.0)                             # 1 Start firmware
    # (0.7: the hand-over leaves the panel lit with the start screen - not the menu - on the firmware's front buffer 0x20900000)
    res["start_by_touch"] = dict(run=r, handover=bool(m.handover), lit=b.picture_visible() and b.sub.backlight == LEVEL, layer="%08x" % b.vdc5.geometry()["fb"],
                                 start_screen=splashlib.check_region(b.framebuffer(m.mem)[2], "panel at the jump"),
                                 touch_pins_inputs=(b.gpio.get("PM", 3) & 0x0430) == 0x0430,
                                 touch_inputs_closed=(b.gpio.get("PIBC", 3) & 0x1840) == 0, conversions=tch_conv)
    sbt = res["start_by_touch"]
    saf = safety(b, m)
    ok = (not res["menu_screen"] and res["outside_buttons_nothing"] and res["wandering_finger_nothing"] and res["info_by_touch"] and not res["result_page"]
          and not res["back_to_menu"] and not res["confirm_dialog"] and res["held_finger_does_not_answer"] and res["no_cancels"] and res["yes_runs_the_action"]
          and res["nothing_written"] and sbt["handover"] and sbt["lit"] and sbt["layer"] == "20900000" and not sbt["start_screen"] and sbt["touch_pins_inputs"]
          and sbt["touch_inputs_closed"] and not saf)
    ev("touch menu", [json.dumps(res, indent=1, default=str), "log:", "\n".join(l for l in _sdlog(m).splitlines() if "menu" in l or "action" in l)[-3000:]])
    return dict(passed=bool(ok), safety=saf[:3], **res)


def t_splash():
    """bootloader 0.7 (owner request 2026-12-20): the boot screen = the start screen shared with the product firmware. The picture in the
    real boot chain (as `sdflags` looks at it, 0.4 s after the display came on, firmware-main valid, "starting ..."): rows 0..149 =
    main/common/splash_art.h exactly (logo, link, rule), the whole screen = emu/splash/golden/bl_splash.png exactly and = the host
    render; PNG out/splash/bl_splash.png for emu/splash/test_splash.py (the same region of the firmware's splash must be identical)"""
    m, _, _ = _chain({}, pwrk=lambda t: 0 if t < 2.5 else 1, until_display=True)
    pix = m.ui.framebuffer(m.mem)[2]
    splashlib.write_png(os.path.join(splashlib.OUT, "bl_splash.png"), W, H, pix)
    bad = splashlib.check_region(pix, "bootloader boot screen") + splashlib.check_golden("bl_splash", pix)
    bad += compare(pix, boot_canvas("firmware dummy-ok 1.0", TEXT, "starting ..."), what="boot screen")
    on = m.ui.picture_visible()
    if not on: bad.append("panel not on")
    ev("shared start screen (bootloader)", bad or ["region = splash_art.h, screen = golden = host render; out/splash/bl_splash.png"])
    return dict(passed=not bad, bad=bad[:4], png="out/splash/bl_splash.png", golden="written" if splashlib.UPDATE else "compared")


def t_budget():
    """RAM map: image inside its budget, bss (with the 261 KiB frame buffer) below the stacks, link.ld = the symbols"""
    sy = svcemu.load_syms(os.path.join(ROOT, "build", "svc.sym"))
    ld = open(os.path.join(ROOT, "main", "bootloader", "core", "link.ld")).read()
    img_len = int(re.search(r"IMG\s*\(rwx\)\s*:\s*ORIGIN = 0x20005000, LENGTH = (0x[0-9A-Fa-f]+)", ld).group(1), 16)
    bss_org = int(re.search(r"BSS\s*\(rw\)\s*:\s*ORIGIN = (0x[0-9A-Fa-f]+)", ld).group(1), 16)
    size = os.path.getsize(os.path.join(ROOT, "build", "svc.bin"))
    fb = sy.get("disp_fb", 0)
    res = dict(image_bytes=size, image_budget=img_len, image_end="%08x" % sy["__image_end"], bss="%08x-%08x" % (sy["__bss_start"], sy["__bss_end"]),
               bss_bytes=sy["__bss_end"] - sy["__bss_start"], bss_free=0x200E0000 - sy["__bss_end"], frame_buffer="%08x" % fb)
    ok = (size <= img_len and sy["__image_end"] <= 0x20005000 + img_len == bss_org == sy["__bss_start"] and sy["__bss_end"] <= 0x200E0000
          and sy["__bss_start"] <= fb and fb + W * H * 2 <= sy["__bss_end"] and fb % 32 == 0 and img_len >= size + 0x4000)
    ev("RAM budget", [json.dumps(res)])
    return dict(passed=bool(ok), **res)


TESTS = dict(budget=t_budget, boot=t_boot, splash=t_splash, cmd=t_cmd, reset=t_reset, dead=t_dead, fault=t_fault, go=t_go, exits=t_exits, sdflags=t_sdflags, touch=t_touch)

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
        print("%s display/%-8s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:1500]))
        sys.stdout.flush()
    with open(os.path.join(OUT, "display_evidence.txt"), "w") as f:
        f.write("open705 bootloader screen - emulation evidence (emu/uimodel/test_display.py)\n" + "\n".join(EV) + "\n\n===== summary =====\n")
        for n, r in res.items(): f.write("%-9s %s\n" % (n, "PASS" if r.get("passed") else "FAIL"))
    print("TOTAL display: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
