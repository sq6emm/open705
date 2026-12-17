#!/usr/bin/env python3
"""Emulation tests of the bootloader's screen (main/bootloader/core/disp.c, main/bootloader/core/menu.c, `display` step of main/bootloader/core/main.c).

    python3 emu/uimodel/test_display.py [test ...]      (tools container, after scripts/build.sh)

The image brings the LCD up with the stock VDC5 sequence (the code of main/probes/common/lcd.c), switches
the backlight on through the sub-CPU (main/probes/common/subcpu.c with its frame allow-list) and draws
"open705" with the project URL under it, its version + build id and a status line. Checked here on the same board
models as the UI probes (board.py):
  boot     the picture (pixel-exact against a host-side render of the same font), VDC5 = stock,
           frames = wake + backlight only, PNG written to out/svc_display.png
  cmd      `display off | on [level]` on the console
  reset    `reset` on the console: backlight 0, sub-CPU standby, LCD off BEFORE the watchdog starts
  exits    full boot chain: POWER 6 s in the menu, idle timeout, `reboot` from CMD.TXT, hand-over - same
  touch    the menu by touch: buttons, confirm dialog, sliding finger, start of firmware-main
  dead     a sub-CPU that never answers / a frame that breaks off: display skipped, image runs
  fault    the VDC5 register page aborts: step skipped, LCD power off again, image runs
  go       uploaded code (`go`): the display side is put back to its off state first
  sdflags  \\OPEN705\\NODISPLAY, the \\OPEN705\\DISPLAY.TRY guard, `display off` in CMD.TXT, the boot screen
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

OUT = os.path.join(ROOT, "out")
EV = []
W, H = 480, 272
TITLE = "open705"
URL = "https://github.com/sq6emm/open705"                  # bootloader 0.4: the project URL, no author line
VERSION = testlib.BL_TEXT
HINT = "hold POWER 3 s at power-on = menu, 10 s = recovery.dat"
MENU_HINT = "touch a button   or POWER: short = next, hold 1.5 s = select, 6 s = reboot"
LEVEL = 40                                  # default backlight level (of 100)
# layout of the boot screen: (y, scale); every line is centred: x = (480 - 6 * scale * len) // 2
Y_TITLE, Y_URL, Y_VER, Y_STATUS, Y_NEXT, Y_HINT = (28, 3), (60, 2), (112, 2), (148, 2), (180, 2), (240, 1)
RULE = (80, 92)                             # rows that may hold a decoration (rule under the title)
ALLOWED = re.compile(r"^(fba4a4fe|fba3a3fe|fc0000[0-6][0-9a-f]fe)$")


def ev(title, text=""):
    EV.append("\n===== %s =====\n%s" % (title, text if isinstance(text, str) else "\n".join(str(x) for x in text)))


def frames_hex(fr): return [f.hex() for f in fr]


# ---------------------------------------------------------------- host-side renderer (same font table)
_font = []


def font():
    if not _font:
        src = open(os.path.join(ROOT, "main", "probes", "common", "lcd.c")).read()
        body = re.search(r"font\[95\]\[5\] = \{(.*?)\n\};", src, re.S).group(1)
        v = [int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{2})", body)]
        assert len(v) == 95 * 5
        _font.extend(v[i:i + 5] for i in range(0, len(v), 5))
    return _font


def text_box(s, y, scale):
    """-> (x0, y0, width, height, mask rows) of a centred line"""
    f = font()
    w, h = 6 * scale * len(s), 8 * scale
    rows = [[False] * w for _ in range(h)]
    for i, ch in enumerate(s):
        g = f[ord(ch) - 0x20] if 0x20 <= ord(ch) <= 0x7E else f[0]
        for cx in range(5):
            for cy in range(7):
                if g[cx] >> cy & 1:
                    for dy in range(scale):
                        for dx in range(scale): rows[cy * scale + dy][(i * 6 + cx) * scale + dx] = True
    return (W - w) // 2, y, w, h, rows


def check_text(pix, s, where, bg=(0, 0, 0)):
    """the line `s` is drawn exactly (glyph pixels in ONE colour, the rest of its box background)"""
    x0, y0, w, h, mask = text_box(s, *where)
    if x0 < 0: return ["line %r does not fit" % s]
    wrong, colours = 0, set()
    for j in range(h):
        for i in range(w):
            p = pix[y0 + j][x0 + i]
            if (p != bg) != mask[j][i]: wrong += 1
            elif mask[j][i]: colours.add(p)
    bad = []
    if wrong: bad.append("%r at y=%d scale %d: %d of %d pixels differ" % (s, y0, where[1], wrong, w * h))
    if len(colours) != 1: bad.append("%r: %d foreground colours" % (s, len(colours)))
    return bad


def check_screen(pix, lines, bg=(0, 0, 0)):
    """every expected line is there and nothing else is drawn (except in the decoration rows)"""
    bad = []
    used = [[False] * W for _ in range(H)]
    for s, where in lines:
        bad += check_text(pix, s, where, bg)
        x0, y0, w, h, _ = text_box(s, *where)
        for j in range(h):
            for i in range(max(w, 0)): used[y0 + j][x0 + i] = True
    stray = sum(1 for y in range(H) if not RULE[0] <= y < RULE[1] for x in range(W) if pix[y][x] != bg and not used[y][x])
    if stray: bad.append("%d drawn pixels outside the text lines" % stray)
    return bad


def expected_lines(build, status, nxt):
    """the boot screen (main/bootloader/core/disp.c disp_boot_screen)"""
    return [(TITLE, Y_TITLE), (URL, Y_URL), ("%s build %s" % (VERSION, build), Y_VER), (status, Y_STATUS), (nxt, Y_NEXT), (HINT, Y_HINT)]


def btn_xy(i): return 8 + (i & 1) * 236, 44 + (i >> 1) * 62
def btn_centre(i): x, y = btn_xy(i); return x + 114, y + 28
YES, NO = (350, 165), (130, 165)


def check_menu(pix, bg=(0, 0, 0)):
    """the menu screen (main/bootloader/core/menu.c): title and hint lines exact, six buttons drawn, the selected one differs"""
    bad = check_text(pix, "open705 " + VERSION, (4, 2), bg) + check_text(pix, MENU_HINT, (250, 1), bg)
    fills = []
    for i in range(6):
        x, y = btn_xy(i)
        if pix[y + 6][x + 6] == bg: bad.append("button %d not drawn" % (i + 1))
        fills.append(pix[y + 1][x + 1])                             # its frame: the selected button has another one
    if sorted(fills.count(c) for c in set(fills)) != [1, 5]: bad.append("exactly one button must be highlighted (frames %s)" % sorted(set(fills)))
    return bad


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
    lines = [("open705 " + VERSION, (4, 2)), (MENU_HINT, (250, 1))]
    scr = check_menu(pix)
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
          and URL in open(os.path.join(ROOT, "build", "svc.bin"), "rb").read().decode("latin1")
          and "SQ6EMM" not in open(os.path.join(ROOT, "build", "svc.bin"), "rb").read().decode("latin1") and mode == "menu")
    ev("boot screen", ["lines expected on the screen:"] + ["  y=%d scale %d: %s" % (w[0], w[1], t) for t, w in lines] +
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
    """POWER 6 s in the menu, idle timeout, `reboot` in CMD.TXT, hand-over to firmware-main: backlight off,
    sub-CPU standby, LCD off, touch pins released - then the reset / the jump"""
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
    judge("handover", m, "handover" if m.handover else r, bool(seen), "handover")
    res["handover"]["touch_pins_inputs"] = (m.ui.gpio.get("PM", 3) & 0x0430) == 0x0430
    res["handover"]["ok"] = res["handover"]["ok"] and res["handover"]["touch_pins_inputs"]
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
    res["plain"]["screen"] = check_menu(pix)[:3]
    res["plain"]["ok"] = res["plain"]["ok"] and not res["plain"]["screen"]
    write_png(os.path.join(OUT, "svc_display_chain.png"), W, H, pix)
    # the boot screen: POWER down for 2.5 s (a short press = normal start); looked at 0.4 s after the display came on
    m2, _, _ = _chain({}, pwrk=lambda t: 0 if t < 2.5 else 1, until_display=True)
    build = re.search(r"bootloader [\d.]+ build (\w+)", ram_log(m2))
    pix2 = m2.ui.framebuffer(m2.mem)[2]
    write_png(os.path.join(OUT, "svc_display.png"), W, H, pix2)
    lines = expected_lines(build.group(1) if build else "?", "firmware-main: dummy-ok 1.0", "starting ...")
    res["boot_screen"] = dict(lines=[t for t, w in lines], screen=check_screen(pix2, lines)[:3], t=round(m2.t(), 2), on=m2.ui.picture_visible())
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
    res["result_page"] = check_text(pix, "touch the screen = back to the menu   POWER = next item", (258, 1))[:2]
    tap(240, 100)
    res["back_to_menu"] = check_menu(shot("menu_again.png"))[:3]
    # Restore ICOM: the finger stays down on the button -> the question appears and is NOT answered by that touch
    n1 = len(_sdlog(m))
    tch.touch(*btn_centre(2)); wait(3.0)
    lg = _log_since(m, n1)
    pix = shot("menu_confirm.png")
    res["confirm_dialog"] = check_text(pix, "RESTORE ICOM ?", (16, 3))[:2]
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
    res["start_by_touch"] = dict(run=r, handover=bool(m.handover), off=display_off_state(b), touch_pins_inputs=(b.gpio.get("PM", 3) & 0x0430) == 0x0430,
                                 touch_inputs_closed=(b.gpio.get("PIBC", 3) & 0x1840) == 0, conversions=tch_conv)
    saf = safety(b, m)
    ok = (not res["menu_screen"] and res["outside_buttons_nothing"] and res["wandering_finger_nothing"] and res["info_by_touch"] and not res["result_page"]
          and not res["back_to_menu"] and not res["confirm_dialog"] and res["held_finger_does_not_answer"] and res["no_cancels"] and res["yes_runs_the_action"]
          and res["nothing_written"] and res["start_by_touch"]["handover"] and not res["start_by_touch"]["off"] and res["start_by_touch"]["touch_pins_inputs"]
          and res["start_by_touch"]["touch_inputs_closed"] and not saf)
    ev("touch menu", [json.dumps(res, indent=1, default=str), "log:", "\n".join(l for l in _sdlog(m).splitlines() if "menu" in l or "action" in l)[-3000:]])
    return dict(passed=bool(ok), safety=saf[:3], **res)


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


TESTS = dict(budget=t_budget, boot=t_boot, cmd=t_cmd, reset=t_reset, dead=t_dead, fault=t_fault, go=t_go, exits=t_exits, sdflags=t_sdflags, touch=t_touch)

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
