#!/usr/bin/env python3
"""Emulation tests of the product firmware's USB CDC service console (main/firmware/rtcore/console.c, transport main/diag/lib/usb0.c by
inclusion): group `fw`, suite `fw-console`.

    scripts/dk.sh test python3 emu/fw/test_fw_console.py [test ...]

The rig's USB host model (emu/usbmodel, as for diag) enumerates the CDC function and types lines. Cases: ver, status (receiver
running on the receiver rig), log, screenshot usb decoded by tools/screenshot705.py and compared pixel by pixel with the frame
buffer, help, an unknown command, `bootmenu` (writes \\OPEN705\\CMD.TXT = "stay-in-the-menu", receiver off, watchdog reset) and
then the REAL BOOTLOADER (emu/testlib Machine, out/open705_bootloader.bin) started on that card with this product installed: it
stays in its menu (CMD.ERR) instead of starting firmware-main - and without the file it hands over; `bootmenu` without a card
refuses and does not reset; `reboot`. No EEPROM write, no transmit, in every case."""
import json, os, re, struct, sys, time
HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE); ROOT = os.path.dirname(EMU)
sys.path.insert(0, HERE); sys.path.insert(0, os.path.join(ROOT, "tools"))
import test_fw_boot as tb, rxrig
import testlib
from usbmodel.host import Host
import screenshot705

TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
ok = tb.ok


def connect(s):
    s.h = Host(s.m); s.h.enumerate(); s.h.open()
    s.out = s._until("fw> ", 400_000_000, 2000)
    return s.out

def cmd(s, line, insns=2_000_000_000):
    s.h.write(line.encode() + b"\r")
    t = s._until("=DONE", insns, 2000)
    s._until("fw> ", 50_000_000, 2000)
    return t

def clean(s, bad):
    ok(not s.m.violations, "violations: %s" % s.m.violations[:4], bad)
    ok(all(not e.writes for e in s.board.eeproms), "EEPROM written", bad)
    ok(not s.board.sub.txs and not s.board.tx_seen, "transmit seen", bad)


@test
def t_commands():
    """ver, status (RX RUNNING 7074000 Hz USB, S-meter dBm, confirm 0), log, help, an unknown command: each ends with =DONE and the
    prompt; nothing written"""
    s = rxrig.session(); bad = []; res = {}
    banner = connect(s)
    ok("service console" in banner, "banner %r" % banner[-200:], bad)
    for c in ("ver", "status", "log", "help", "frobnicate x", "scope dump", "scope ui", "dsp words", "dsp report", "panel off", "app pause", "app run", "panel on", "touch"): res[c] = cmd(s, c)
    ok("touch: last sample raw X" in res["touch"] and "app's last touch-down" in res["touch"], "touch %r" % res["touch"][-300:], bad)   # (v08)
    ok("sent " in res["dsp words"] and "refused 0" in res["dsp words"] and "ifdsp peek" in res["dsp report"], "dsp words / report %r %r" % (res["dsp words"][-300:], res["dsp report"][-300:]), bad)   # (v06)
    ok("polling OFF" in res["panel off"] and "PAUSED" in res["app pause"] and "running" in res["app run"], "panel / app switches", bad)
    ok(re.search(r"open705 fw 20[0-9]{6}v[0-9]{2} ", res["ver"]) and "EEP_WRITE_ENABLE=1" in res["ver"] and "API 0.9" in res["ver"], "ver %r" % res["ver"], bad)
    st = res["status"]
    ok("rx: RUNNING, 7074000 Hz USB FIL2" in st and "S-meter -" in st and "dBm" in st and "tuned" in st and "confirm() 0" in st, "status %r" % st, bad)
    ok("main loop: running" in res["log"] and "rx: on 7074000 Hz" in res["log"], "log tail %r" % res["log"][-300:], bad)
    ok("commands: ver | status | scope dump|ui | log | screenshot" in res["help"], "help %r" % res["help"], bad)
    ok("scope: stream OPEN" in st and "panel: knobs open" in st, "status scope / panel lines %r" % st[-600:], bad)                  # (v04)
    ok("scope frame seq" in res["scope dump"] and "bins: min" in res["scope dump"], "scope dump %r" % res["scope dump"][-400:], bad)   # (v05)
    ok("app: scope ON" in res["scope ui"] and "app last frame: min" in res["scope ui"], "scope ui %r" % res["scope ui"][-400:], bad)
    ok("unknown command 'frobnicate'" in res["frobnicate x"], "unknown %r" % res["frobnicate x"], bad)
    ok(s.u32("con_cmds") >= 5, "commands counted %d" % s.u32("con_cmds"), bad)
    # (v07) rx mute on|off: the RT-core mutes / unmutes the speaker (status: "MUTED" after the AF), help lists it
    m_on = cmd(s, "rx mute on"); st_on = cmd(s, "status"); m_off = cmd(s, "rx mute off"); st_off = cmd(s, "status")
    ok("rx: mute on: status 0" in m_on and " MUTED" in st_on.split("rx: ", 1)[-1].splitlines()[0], "rx mute on: %r / status %r" % (m_on[-200:], st_on[-400:]), bad)
    ok("rx: mute off: status 0" in m_off and " MUTED" not in st_off.split("rx: ", 1)[-1].splitlines()[0], "rx mute off: %r / status %r" % (m_off[-200:], st_off[-400:]), bad)
    ok("rx mute on|off" in res["help"], "help lacks rx mute: %r" % res["help"][-300:], bad)
    clean(s, bad)
    return dict(passed=not bad, bad=bad, ver=res["ver"].splitlines()[1:2], status=[l for l in st.splitlines() if l.strip()][1:5])


@test
def t_reopen_echo():
    """20261220 (bench: tools/bench/radio.py sometimes lost its first command): a Linux tty echoes what the device sends until the
    program has set raw mode, so the banner + prompt came back as input and the first command ran as "open705 ... fw> ver". The
    host here does that: close, open, the banner echoed back within 20 ms, then (0.2 s later, as radio.py) `ver` - it must answer
    every time; the echoed banner line is dropped and the echoed prompt taken off the command (con_echo_drops)"""
    s = rxrig.session(); bad = []; res = []
    connect(s)
    for k in range(3):
        s.h.close(); s.run_for(0.4 + 0.2 * k); s.h.rxbuf[:] = b""
        s.h.open(); s.run_for(0.01)
        while s.h.poll_in(): pass
        echo = bytes(s.h.rxbuf); s.h.write(echo)                 # the tty's echo of the banner / prompt
        s.run_for(0.2); s.h.rxbuf[:] = b""
        s.h.write(b"ver\r"); s.run_for(1.0)
        while s.h.poll_in(): pass
        t = bytes(s.h.rxbuf).decode(errors="replace"); res.append(t[-120:])
        ok(echo.startswith(b"open705") and "open705 fw" in t and "=DONE" in t and "unknown" not in t, "reopen %d: echo %r answer %r" % (k, echo[:40], t[-200:]), bad)
    ok(s.u32("con_echo_drops") > 0, "no echo dropped", bad)
    clean(s, bad)
    return dict(passed=not bad, bad=bad, answers=res, drops=s.u32("con_echo_drops"))


@test
def t_idle():
    """20261222v94: `idle` = the auto power-off / backlight timer state (both OFF by default: "apo off, backlight timer off"); `idle bl 15` /
    `idle apo 90` = a RAM-only override in SECONDS for a bench test (never stored: the settings text is unchanged, no EEPROM write; gone at
    the next restart or `idle off`); with the 15 s override and the operator idle for 20 s the backlight goes to 1, `idle wake` lights it
    again; bad arguments are refused; help lists the command"""
    s = rxrig.session(); bad = []; res = {}
    connect(s)
    res["idle"] = cmd(s, "idle")
    ok("idle: auto power off off, backlight timer off" in res["idle"], "idle %r" % res["idle"][-300:], bad)
    res["bl"] = cmd(s, "idle bl 15"); res["apo"] = cmd(s, "idle apo 90")
    ok("backlight timer 15 s (console override, RAM only)" in res["bl"] and "auto power off 90 s (console override, RAM only)" in res["apo"], "overrides %r %r" % (res["bl"][-200:], res["apo"][-200:]), bad)
    ok(s.u32("idle_apo_min") == 0 and s.u32("idle_bl_s") == 0, "the stored settings changed: %d %d" % (s.u32("idle_apo_min"), s.u32("idle_bl_s")), bad)
    s.m.uc.mem_write(s.syms["idle_t_act"], struct.pack("<I", (s.u32("api_clock_ms") - 20000) & 0xFFFFFFFF))
    s.run_for(1.5)
    ok(s.board.sub.backlight == 1, "override 15 s, idle 20 s: backlight %d" % s.board.sub.backlight, bad)
    res["wake"] = cmd(s, "idle wake"); s.run_for(0.5)
    ok(s.board.sub.backlight == 60 and "idle: awake" in res["wake"], "idle wake: backlight %d %r" % (s.board.sub.backlight, res["wake"][-100:]), bad)
    res["off"] = cmd(s, "idle off"); res["idle2"] = cmd(s, "idle")
    ok("idle: overrides cleared" in res["off"] and "auto power off off, backlight timer off" in res["idle2"], "idle off %r %r" % (res["off"][-100:], res["idle2"][-200:]), bad)
    for bad_arg in ("idle bl x", "idle bl -3", "idle apo 99999", "idle frob"):
        r = cmd(s, bad_arg); ok("idle: usage" in r, "%s: %r" % (bad_arg, r[-200:]), bad)
    res["help"] = cmd(s, "help")
    ok("idle [bl|apo <s>|off|wake]" in res["help"], "help %r" % res["help"][-400:], bad)
    clean(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_ui():
    """20261222v96: `ui` = the screen shown and the METER screen's drawing cost; `ui screen METER` shows METER (a bench aid: screenshots and
    timings on the radio without the touch panel; nothing stored); after it has drawn, the face time, its longest pass and needle moves are
    reported; `ui screen MAIN` back; an unknown screen is refused; help lists it"""
    s = rxrig.session(); bad = []; res = {}
    connect(s)
    res["ui"] = cmd(s, "ui")
    ok("ui: screen MAIN, home MAIN" in res["ui"], "ui %r" % res["ui"][-300:], bad)
    res["meter"] = cmd(s, "ui screen METER"); s.run_for(3.0)
    ok("ui: screen METER" in res["meter"] and s.u32("ui_cur") == 28, "ui screen METER: %r screen %d" % (res["meter"][-200:], s.u32("ui_cur")), bad)
    res["cost"] = cmd(s, "ui")
    import re
    m = re.search(r"METER face (\d+) us \(longest pass (\d+) us\); needle moves (\d+)", res["cost"])
    ok(m and int(m.group(1)) > 0 and 0 < int(m.group(2)) < 40000 and int(m.group(3)) > 0, "ui on METER: %r" % res["cost"][-400:], bad)
    f0 = s.u32("am_frames"); res["sweep"] = cmd(s, "ui sweep 2"); s.run_for(2.5)
    ok("ui: METER needle swept for 2 s" in res["sweep"] and s.u32("am_frames") - f0 >= 10 and s.u32("am_sweep_ms") == 0,
       "ui sweep 2: %r moves %d" % (res["sweep"][-200:], s.u32("am_frames") - f0), bad)
    res["bad"] = cmd(s, "ui screen NOPE")
    ok("ui: no screen 'NOPE'" in res["bad"], "unknown screen: %r" % res["bad"][-200:], bad)
    res["main"] = cmd(s, "ui screen MAIN"); s.run_for(0.5)
    ok(s.u32("ui_cur") == 0, "ui screen MAIN: %d" % s.u32("ui_cur"), bad)
    res["help"] = cmd(s, "help")
    ok("ui [screen <NAME>|sweep <s>]" in res["help"], "help %r" % res["help"][-300:], bad)
    clean(s, bad)
    return dict(passed=not bad, bad=bad, cost=res["cost"][-300:])


@test
def t_span_ref():
    """v24: `span` (no argument: the span, REF and the list of spans, the wide ones included - no widespan setting any more), `span 5`
    = 250 kHz (rad_span; the scope word 6C to the IF-DSP carries span 5), `span 9` refused, `ref -10` / `ref` / `ref 31` refused; help
    lists both"""
    s = rxrig.session(); bad = []; res = {}
    connect(s)
    for c in ("span", "span 5", "span 9", "ref -10", "ref", "ref 31", "help"): res[c] = cmd(s, c)
    ok("span: 0 = 48 kHz" in res["span"] and "8=2 MHz" in res["span"] and "not here" not in res["span"], "span %r" % res["span"][-300:], bad)
    w6c = s.board.ifdsp.p.get(0x6C, 0)
    ok("span: 5 = 250 kHz" in res["span 5"] and s.u32("rad_span") == 5 and (w6c >> 8) & 0xFF == 5, "span 5 %r rad_span %d 6C %08x" % (res["span 5"][-200:], s.u32("rad_span"), w6c), bad)
    ok("span: usage" in res["span 9"] and s.u32("rad_span") == 5, "span 9 %r" % res["span 9"][-200:], bad)
    ok("ref: -10 dB" in res["ref -10"] and "ref: -10 dB" in res["ref"] and "ref: usage" in res["ref 31"] and struct.unpack("<i", s.m.mem(s.syms["rad_scope_ref"], 4))[0] == -10,
       "ref %r %r %r" % (res["ref -10"][-100:], res["ref"][-100:], res["ref 31"][-100:]), bad)
    ok("span [0..8] | ref [-30..30]" in res["help"], "help %r" % res["help"][-300:], bad)
    clean(s, bad)
    return dict(passed=not bad, bad=bad, span=res["span"].splitlines()[1:2])


@test
def t_refosc():
    """20261220v78, the reference trim REFV on the console (rtcore/ref.c): bare `ref` = the scope REF line + the TCXO trim (duty 255 =
    ICOM's ROM default here: the rig's EEPROM pattern is no plausible calibration block); `ref duty 300` -> PWBFR_1G 300 at once (RAM);
    `ref ppm 1.0` = stock duty + 56 steps (18 ppb/step, measured 2026-12-20); `ref off` releases REFV (P8_14 an input), `ref stock` sets it up again with
    255; `ref trim 5` stores reftrim=5 in block S and drives 260; `ref duty 512` / `ref ppm x` refused; `ref 31` is still the scope's"""
    s = rxrig.session(); bad = []; res = {}; w = s.board.pwm; g = s.board.gpio
    connect(s)
    def c(line): res[line] = cmd(s, line); return res[line]
    c("ref")
    ok("ref: 0 dB" in res["ref"] or "ref: +0 dB" in res["ref"] or "REF offset" in res["ref"], "scope line %r" % res["ref"][-600:], bad)
    ok("refosc: REFV (P8_14 PWM1G -> TCXO VCONT) DRIVEN, duty 255/512" in res["ref"] and "source ROM default" in res["ref"] and w.duty() == 255, "ref %r duty %d" % (res["ref"][-600:], w.duty()), bad)
    c("ref duty 300")
    ok(w.duty() == 300 and w.running() and "duty 300/512" in res["ref duty 300"] and "bench" in res["ref duty 300"], "ref duty 300: %r PWBFR %d" % (res["ref duty 300"][-400:], w.duty()), bad)
    c("ref ppm 1.0")
    ok(w.duty() == 311, "ref ppm 1.0: PWBFR %d %r" % (w.duty(), res["ref ppm 1.0"][-300:]), bad)
    c("ref off")
    ok(g.driven(8, 14) is None and not w.running() and "off (bench" in res["ref off"], "ref off: pin %s %r" % (g.driven(8, 14), res["ref off"][-300:]), bad)
    c("ref stock")
    ok(g.driven(8, 14) == "alt" and g.fn(8, 14) == 6 and w.running() and w.duty() == 255 and "source ROM default" in res["ref stock"], "ref stock: pin %s PWBFR %d" % (g.driven(8, 14), w.duty()), bad)
    c("ref trim 5")
    ok(w.duty() == 260 and "reftrim=5" in res["ref trim 5"] and "reftrim=+5" in res["ref trim 5"], "ref trim 5: PWBFR %d %r" % (w.duty(), res["ref trim 5"][-500:]), bad)
    for bad_line in ("ref duty 512", "ref ppm x", "ref trim 101", "ref frob"): c(bad_line)
    ok(all("refosc: usage" in res[x] for x in ("ref duty 512", "ref ppm x", "ref trim 101", "ref frob")) and w.duty() == 260, "refusals %r" % [res[x][-120:] for x in ("ref duty 512", "ref ppm x", "ref trim 101", "ref frob")], bad)
    c("ref 31"); c("refosc")
    ok("ref: usage" in res["ref 31"] and "refosc: REFV" in res["refosc"], "ref 31 %r refosc %r" % (res["ref 31"][-200:], res["refosc"][-200:]), bad)
    ok(not s.m.violations, "violations: %s" % s.m.violations[:4], bad)
    tb.eeprom_ok(s, bad)
    ok(not s.board.sub.txs and not s.board.tx_seen, "transmit seen", bad)
    return dict(passed=not bad, bad=bad, ref=res["ref"].splitlines()[-6:])


@test
def t_screenshot():
    """`screenshot usb` = diag's m_shot protocol: tools/screenshot705.py decodes it (length + CRC-32 checked), a 480 x 272 BMP whose
    pixels are the front buffer's (RGB565 -> 24 bit as m_shot); `screenshot info` names the plane; `shot` is an alias"""
    s = rxrig.session(); bad = []
    connect(s)
    cmd(s, "app pause")                                     # (20261218: the application draws nothing between the capture and the check below -
                                                            # home screen B's meter / 3D waterfall move all the time)
    t = cmd(s, "screenshot usb")
    lines = t.replace("\r", "").split("\n")
    bmp = screenshot705.decode(lines)
    w, h = struct.unpack_from("<ii", bmp, 18)
    ok(bmp[:2] == b"BM" and (w, h) == (480, 272) and len(bmp) == 54 + 1440 * 272, "BMP %r %dx%d %d" % (bmp[:2], w, h, len(bmp)), bad)
    fb = s.m.mem(0x20900000, 480 * 272 * 2); diff = 0
    for y in range(0, 272, 7):
        r = bmp[54 + (271 - y) * 1440: 54 + (272 - y) * 1440]
        for x in range(0, 480, 5):
            px = struct.unpack_from("<H", fb, (y * 480 + x) * 2)[0]
            want = ((px & 31) * 255 // 31, ((px >> 5) & 63) * 255 // 63, (px >> 11) * 255 // 31)
            if tuple(r[3 * x:3 * x + 3]) != want: diff += 1
    ok(diff == 0, "%d sampled pixels differ from the frame buffer" % diff, bad)
    cmd(s, "app run")
    open(os.path.join(ROOT, "out", "fw_test", "fw_console_shot.bmp"), "wb").write(bmp)
    t2 = cmd(s, "screenshot info"); ok("shown plane base 20900000, 480 x 272" in t2, "info %r" % t2, bad)
    for src in ("front", "back"):                                                     # v07: the buffers by name
        t3 = cmd(s, "screenshot " + src); ok(("source %s" % ("front buffer" if src == "front" else "application back buffer")) in t3 and "SHOT-END" in t3, "screenshot %s %r" % (src, t3[-200:]), bad)
    t3 = cmd(s, "screenshot plane 2"); ok("base 20900000" in t3 and "SHOT-END" in t3, "screenshot plane 2 %r" % t3[-200:], bad)
    t3 = cmd(s, "shot usb"); ok("SHOT-END" in t3, "alias shot", bad)
    clean(s, bad)
    return dict(passed=not bad, bad=bad, bmp_bytes=len(bmp))


@test
def t_bootmenu():
    """`bootmenu`: \\OPEN705\\CMD.TXT = "stay-in-the-menu", receiver off (PWRS off), watchdog reset. Then the real bootloader on that
    card, with this product image as firmware-main: it runs the file once; since bootloader 0.6 the line is a command that keeps
    it in its menu without a failed operation (before: an unknown line, the failed file kept the menu) -> it stays in its menu (main
    loop, CMD.DONE, firmware-main NOT entered). Control: the same flash and card without CMD.TXT -> it hands over to firmware-main"""
    s = rxrig.session(); bad = []; res = {}
    connect(s)
    s.h.write(b"bootmenu\r")
    s.m.run(until=lambda: s.wdt_reset_at is not None or s.m.t() > 60, chunk=20000, max_seconds=600)
    log = s.ram_log()
    f = testlib.sd_read(s.card.img, "OPEN705/CMD.TXT")
    ok(f == b"stay-in-the-menu\r\n", "CMD.TXT %r" % f, bad)
    ok(s.wdt_reset_at is not None and "console: bootmenu: receiver off, watchdog reset" in log, "reset %s" % s.wdt_reset_at, bad)
    ok(not s.board.pwrs_on, "PWRS on at the reset", bad)
    clean(s, bad)
    # the real bootloader, this product installed, the card as the product left it
    img = open(os.environ.get("FW_FWM") or os.path.join(ROOT, "out", "open705_fw.fwm"), "rb").read()      # (FW_FWM: another image, as test_fw_boot)
    fl = testlib.mk_flash(img)
    m = testlib.Machine(fl, testlib.SDCard(bytearray(s.card.img)), testlib.syms(), usb=False)
    r = testlib.go(m); files = testlib.names(m)
    res["with_cmd"] = dict(run=r, files=files)
    ok(r == "menu" and "CMD.DONE" in files and "CMD.ERR" not in files and "CMD.TXT" not in files and m.phase != "fwm", "bootloader with CMD.TXT: %s %s" % (r, files), bad)
    card2 = bytearray(m.card.img)
    m2 = testlib.Machine(m.flash_now(), testlib.SDCard(card2), m.syms, usb=False)
    r2 = testlib.go(m2, insns_after=200000)
    res["without"] = r2
    ok(r2 != "menu" and m2.phase == "fwm", "bootloader without CMD.TXT: %s (phase %s)" % (r2, m2.phase), bad)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_bootmenu_usb_detach():
    """20261219v16 (rtcore/usbcdc.c con_detach, called by plat_reset): `bootmenu` detaches from USB before the watchdog reset -
    D+ pull-up (DPRPU) off first while the hub is still powered (UPWS high) for >= 350 ms (the hub reports the disconnect to
    the PC: status-change poll + debounce), never pulled up again, then USB3R3V off (UPWS low) for >= 250 ms before the reset;
    the module clock is stopped only after the last USB0 access (no model violation). Before v16 the reset came 50 ms after the
    command with the pull-up and the hub on."""
    s = rxrig.session(); bad = []
    connect(s)
    u = s.m.usb
    tr = dict(pull_off=None, hub_at_pull_off=None, hub_off=None, pull_again=False)
    def watch():
        t, pu, hp = s.m.t(), u.pullup(), u.hub_powered()
        if tr["pull_off"] is None:
            if not pu: tr["pull_off"], tr["hub_at_pull_off"] = t, hp
        elif pu: tr["pull_again"] = True
        if tr["hub_off"] is None and not hp: tr["hub_off"] = t
        return s.wdt_reset_at is not None or t > 60
    ok(u.pullup() and u.hub_powered(), "attached before the command", bad)
    s.h.write(b"bootmenu\r")
    s.m.run(until=watch, chunk=20000, max_seconds=600)
    rst = s.wdt_reset_at
    log = s.ram_log()
    ok(rst is not None, "no watchdog reset", bad)
    if rst is not None and tr["pull_off"] is not None and tr["hub_off"] is not None:
        tr.update(pullup_off_before_reset=round(rst - tr["pull_off"], 3), hub_powered_after_pullup_off=round(tr["hub_off"] - tr["pull_off"], 3),
                  rail_off_before_reset=round(rst - tr["hub_off"], 3))
        ok(tr["hub_at_pull_off"], "the hub was not powered when D+ was released", bad)
        ok(rst - tr["pull_off"] >= 0.05, "D+ released only %.3f s before the reset (< 50 ms)" % (rst - tr["pull_off"]), bad)
        ok(tr["hub_off"] - tr["pull_off"] >= 0.35, "D+ off with the hub powered only %.3f s" % (tr["hub_off"] - tr["pull_off"]), bad)
        ok(rst - tr["hub_off"] >= 0.25, "USB3R3V off only %.3f s before the reset" % (rst - tr["hub_off"]), bad)
    else: bad.append("pull-up / hub never released: %s" % tr)
    ok(not tr["pull_again"], "D+ pulled up again after the detach", bad)
    ok("usb: detached for the reset: D+ pull-up off" in log, "detach log line missing: %r" % log[-600:], bad)
    clean(s, bad)
    return dict(passed=not bad, bad=bad, trace=tr)


@test
def t_bootmenu_no_card_reboot():
    """no card: `bootmenu` refuses (CMD.TXT cannot be written; it says POWER held 3 s instead) and does NOT reset; `reboot`
    resets (receiver off first)"""
    s = rxrig.session(card=None); bad = []
    connect(s)
    t = cmd(s, "bootmenu")
    ok("bootmenu: FAILED: no SD card" in t and s.wdt_reset_at is None, "no card: %r" % t, bad)
    s.h.write(b"reboot\r")
    s.m.run(until=lambda: s.wdt_reset_at is not None or s.m.t() > 60, chunk=20000, max_seconds=600)
    ok(s.wdt_reset_at is not None and "console: reboot" in s.ram_log() and not s.board.pwrs_on, "reboot: %s" % s.wdt_reset_at, bad)
    clean(s, bad)
    return dict(passed=not bad, bad=bad)


class HostPort:
    """tools/svcfile.Link <-> the emulated USB host (as emu/test_integration.py); `mangle(data) -> data` may damage what is written"""
    def __init__(self, h, mangle=None): self.h, self.mangle = h, mangle
    def read(self, n):
        if not self.h.rxbuf: self.h.pump(lambda: self.h.poll_in(), insns=20000000, chunk=20000)
        while self.h.poll_in(): pass
        d = bytes(self.h.rxbuf[:n]); del self.h.rxbuf[:n]
        return d
    def write(self, b):
        """as Host.write, but a PC's host controller retries a NAKed OUT packet for as long as it takes: while the firmware waits for a busy
        card (up to 250 ms / 500 ms) nobody polls USB - Host.write's default NAK budget (3M instructions) would call that a dead device"""
        data = self.mangle(bytes(b)) if self.mangle else bytes(b)
        for i in range(0, len(data), 64):
            pkt = data[i:i + 64]
            def tx():
                self.h.poll_in()
                return self.h.u.bus_out(1, pkt)
            self.h.wait(tx, "bulk OUT", insns=2_000_000_000)


@test
def t_sd_put():
    """20261221v89 `sd put2` (rtcore/sdput.c) driven by tools/svcfile.py put: 1.5 MiB + 7 bytes to \\OPEN705\\MAPS\\MAP.PAK on a card (512-byte
    clusters - the file on the card is the data (SHA-256 verified by the radio), the FAT consistent (fsck); the main
    loop kept running during the transfer (rt_passes); one frame damaged on the way (a byte flipped) -> one 'N', the frame resent, still
    verified; a wrong SHA-256 -> ERR and the file removed; `sd ls`, `sd info`, `sd del`; the WLAN-only refusal is not reachable here.
    Prints the emulated throughput (the USB model moves packets as fast as the firmware takes them: the CPU / card side only)."""
    import hashlib, random as _r
    from svcfile import Link
    card = tb.rig.SDCard(testlib.mk_sd({"OPEN705/MAPS/OLD.TXT": b"old"}, size_mb=64))
    s = rxrig.session(card=card); bad = []; res = {}
    connect(s)
    data = _r.Random(5).randbytes(1536 * 1024 + 7)
    l = Link(HostPort(s.h), timeout=600)
    p0, t0 = s.u32("rt_passes"), s.m.t()
    res["put"] = l.put(data, "\\OPEN705\\MAPS\\MAP.PAK")
    dt = s.m.t() - t0; passes = s.u32("rt_passes") - p0
    res["emulated_kBps"] = round(len(data) / 1000.0 / dt) if dt else None
    ok(res["put"].startswith("OK %d bytes, sha256 verified" % len(data)), "put: %r" % res["put"], bad)
    ok(testlib.sd_read(s.card.img, "OPEN705/MAPS/MAP.PAK") == data, "the file on the card differs", bad)
    ok(passes > 20, "main loop passes during the transfer: %d" % passes, bad)
    # a damaged frame: the third one gets a flipped byte -> 'N', resent from the radio's `next`
    n = [0]
    def mangle(b):
        if b[:2] == b"\xa5\x5a":
            n[0] += 1
            if n[0] == 3: b = b[:100] + bytes([b[100] ^ 0xFF]) + b[101:]
        return b
    l2 = Link(HostPort(s.h, mangle), timeout=600)
    res["put_damaged"] = l2.put(data[:200000], "/OPEN705/B.BIN")
    ok(res["put_damaged"].startswith("OK 200000 bytes") and " 1 resent" in res["put_damaged"], "damaged frame: %r" % res["put_damaged"], bad)
    ok(testlib.sd_read(s.card.img, "OPEN705/B.BIN") == data[:200000], "B.BIN differs", bad)
    # a wrong SHA-256: the radio refuses the file at the end
    r = l.command("sd put2 /OPEN705/C.BIN 5000 " + "00" * 32)
    ok(r[-1].startswith("READY2"), "put2 with a wrong sha: %r" % r, bad)
    hdr = struct.pack("<IHH", 0, 5000, 0); body = b"x" * 5000
    s.h.write(b"\xa5\x5a" + hdr + body + struct.pack("<I", __import__("zlib").crc32(hdr + body)))
    res["bad_sha"] = s._until("fw> ", 400_000_000, 2000)
    ok("ERR SHA-256 of the data differs" in res["bad_sha"] and testlib.sd_read(s.card.img, "OPEN705/C.BIN") is None, "wrong sha: %r" % res["bad_sha"][-200:], bad)
    for c in ("sd ls /OPEN705/MAPS", "sd info", "sd del /OPEN705/B.BIN", "sd ls /OPEN705"): res[c] = cmd(s, c)
    ok("MAP.PAK" in res["sd ls /OPEN705/MAPS"] and str(len(data)) in res["sd ls /OPEN705/MAPS"], "ls %r" % res["sd ls /OPEN705/MAPS"], bad)
    ok("SD clock 16000 kHz" in res["sd info"], "info %r" % res["sd info"], bad)
    ok("B.BIN" not in res["sd ls /OPEN705"], "del: %r" % res["sd ls /OPEN705"], bad)
    fs = testlib.sd_fsck(s.card.img)
    ok(fs[0] == 0, "fsck: %s" % (fs,), bad)
    clean(s, bad)
    res["note"] = "emulated %s kB/s over %d main-loop passes (%.2f s guest)" % (res["emulated_kBps"], passes, dt)
    print("INFO fw-console/sd_put: %s" % res["note"])
    return dict(passed=not bad, bad=bad, res={k: (v[-300:] if isinstance(v, str) else v) for k, v in res.items()})


@test
def t_sd_put_busy():
    """20261221v90 (radio, v89: a watchdog reset during a 32 MiB `sd put2`, no feed for 87 ms, PCs in ms_now - an SDHI wait polling the
    time): a card that stays busy 200 ms after every 4th write command (the SD spec allows 250 ms / 500 ms) -> the upload completes and
    is verified, NO watchdog reset (sdhi.c waits feed the watchdog in the firmware build), the file on the card is the data, fsck clean;
    one more single 300 ms busy during a FAT update (f_close) too"""
    import random as _r
    from svcfile import Link
    card = tb.rig.SDCard(testlib.mk_sd({"OPEN705/X.TXT": b"x"}, size_mb=64))
    card.busy_s = 0.2; card.busy_every = 4
    s = rxrig.session(card=card); bad = []; res = {}
    connect(s)
    data = _r.Random(9).randbytes(1024 * 1024 + 3)
    try: res["put"] = Link(HostPort(s.h), timeout=600).put(data, "/OPEN705/BUSY.BIN")
    except Exception as e: res["put"] = "exception %s: %s" % (type(e).__name__, e)
    ok(s.wdt_reset_at is None, "watchdog reset at %s during the upload (busy card)" % s.wdt_reset_at, bad)
    ok(str(res["put"]).startswith("OK %d bytes, sha256 verified" % len(data)), "put: %r" % res["put"], bad)
    ok(testlib.sd_read(s.card.img, "OPEN705/BUSY.BIN") == data, "the file on the card differs", bad)
    ok(card.mb_writes >= 8, "write commands %d: the busy model was not exercised" % card.mb_writes, bad)
    fs = testlib.sd_fsck(s.card.img)
    ok(fs[0] == 0, "fsck: %s" % (fs,), bad)
    clean(s, bad)
    res["writes"] = card.mb_writes
    return dict(passed=not bad, bad=bad, res={k: (v[-300:] if isinstance(v, str) else v) for k, v in res.items()})


PATHBUF = 0x205B0000                        # O705_RXA_AREA (reserved, unused): a path string for direct api_file_read calls

@test
def t_sd_hotswap():
    """20261221v91 (:8099 rehearsal, v89 / v90: after the card was pulled and pushed in again while the firmware ran, every write failed -
    FatFs 1 - until a reset; the card had come back uninitialised and the firmware still had the old volume mounted): with a high-speed
    card the open map handle (fast seek) is dropped on removal, `sd info` says no card, an `sd put2` running at the removal ends with
    ERR and the console prompt; a DIFFERENT card pushed in is initialised again (CMD0 .. CMD3, high speed 32 MHz again), mounted, a file
    on it reads with its own content through the same path (no stale handle), `sd put2` writes and verifies; the same after pulling it
    and pushing the first card in again; the FAT of both cards consistent (fsck)"""
    import random as _r
    from svcfile import Link
    a = tb.rig.SDCard(testlib.mk_sd({"OPEN705/MAPS/MAP.PAK": b"A" * 70000}, size_mb=64)); a.hs = True
    b = tb.rig.SDCard(testlib.mk_sd({"OPEN705/MAPS/MAP.PAK": b"B" * 90000}, size_mb=64)); b.hs = True
    s = rxrig.session(card=a); bad = []; res = {}
    connect(s)
    path = b"/OPEN705/MAPS/MAP.PAK\0"; s.m.uc.mem_write(PATHBUF, path); buf = PATHBUF + 0x100
    def first(): n = s.m.call("api_file_read", PATHBUF, 0, buf, 16); return s.m.mem(buf, 16) if n == 16 else n   # (4 arguments: the rig passes r0..r3 only)
    ok(first() == b"A" * 16 and s.u32("sd_clmt_frags") >= 1, "card A: map file %r, fast seek %d" % (first(), s.u32("sd_clmt_frags")), bad)
    # a put2 running when the card goes
    r = Link(HostPort(s.h), timeout=60).command("sd put2 /OPEN705/P.BIN 100000 " + "00" * 32)
    ok(r[-1].startswith("READY2"), "put2: %r" % r, bad)
    hdr = struct.pack("<IHH", 0, 32768, 0); body = b"p" * 32768
    s.h.write(b"\xa5\x5a" + hdr + body + struct.pack("<I", __import__("zlib").crc32(hdr + body)))
    s.run_for(0.3)
    s.m.sdhi.eject()
    res["put_at_eject"] = s._until("fw> ", 800_000_000, 2000)
    ok("ERR" in res["put_at_eject"] and "removed" in res["put_at_eject"], "put2 at the removal: %r" % res["put_at_eject"][-300:], bad)
    s.run_for(0.5)
    res["info_out"] = cmd(s, "sd info")
    ok("ERR no SD card mounted" in res["info_out"] and s.u32("sd_clmt_frags") == 0 and s.u32("sd_mounted") == 0,
       "after removal: %r, fast seek %d, mounted %d" % (res["info_out"], s.u32("sd_clmt_frags"), s.u32("sd_mounted")), bad)
    for name, card, want in (("B", b, b"B" * 16), ("A again", a, b"A" * 16)):
        n_cmd = len(s.m.sdhi.cmdlog)
        if name != "B": s.m.sdhi.eject(); s.run_for(0.5)
        s.m.sdhi.insert(card); s.run_for(1.5)
        cmds = [c for c, x in s.m.sdhi.cmdlog[n_cmd:]]
        info = cmd(s, "sd info")
        ok("CMD0" in cmds and "CMD3" in cmds and card.ready and card.hs_on and "SD clock 32000 kHz" in info,
           "card %s: init %s, ready %s, hs %s, %r" % (name, cmds[:12], card.ready, card.hs_on, info[-200:]), bad)
        ok(first() == want, "card %s: the map file reads %r (want %r: a stale handle?)" % (name, first(), want), bad)
        data = _r.Random(len(name)).randbytes(70000 + len(name))
        try: put = Link(HostPort(s.h), timeout=600).put(data, "/OPEN705/H.BIN")
        except Exception as e: put = "exception %s" % e
        res["put " + name] = put
        ok(str(put).startswith("OK %d bytes, sha256 verified" % len(data)) and testlib.sd_read(card.img, "OPEN705/H.BIN") == data, "card %s: put %r" % (name, put), bad)
        fs = testlib.sd_fsck(card.img)
        ok(fs[0] == 0, "card %s fsck: %s" % (name, fs), bad)
    ok(s.wdt_reset_at is None, "watchdog reset at %s" % s.wdt_reset_at, bad)
    res["log"] = [x for x in s.ram_log().splitlines() if "sd" in x[:20] or "sd:" in x or "sd put" in x][-12:]
    clean(s, bad)
    return dict(passed=not bad, bad=bad, res={k: (v[-300:] if isinstance(v, str) else v) for k, v in res.items()})


@test
def t_sd_highspeed():
    """20261221v89 (sdhi.c SDHI_FAST): a card that offers high speed -> CMD6 check + switch, SD_CLK_CTRL 0x0100 (P1/2 = 32 MHz), the log
    says so, `sd info` 32000 kHz, the card still mounts; a card / board that reads wrong at 32 MHz -> back to 16 MHz (0x0101), logged, the
    card still mounts and reads"""
    bad = []; res = {}
    for hs_bad in (False, True):
        card = tb.rig.SDCard(testlib.mk_sd({"OPEN705/X.TXT": b"x" * 3000}))
        card.hs = True; card.hs_bad = hs_bad
        s = rxrig.session(card=card)
        connect(s)
        info = cmd(s, "sd info"); log = s.ram_log()
        clk = s.m.sdhi.r.get(0x24, 0)
        cmds = [c for c, a in s.m.sdhi.cmdlog if c == "CMD6"]
        res["bad" if hs_bad else "good"] = dict(clk="%04x" % clk, cmd6=len(cmds), log=[x for x in log.splitlines() if "sd:" in x][-3:])
        ok(len(cmds) == 2 and card.hs_on, "CMD6 check + switch: %d, hs_on %s" % (len(cmds), card.hs_on), bad)
        if hs_bad:
            ok(clk == 0x0101 and "32 MHz read check FAILED: back to 16 MHz" in log and "SD clock 16000 kHz" in info, "fallback: %04x %r" % (clk, info), bad)
        else:
            ok(clk == 0x0100 and "high-speed mode, SD clock 32 MHz" in log and "SD clock 32000 kHz" in info, "high speed: %04x %r" % (clk, info), bad)
        ok("sd: mounted" in log, "not mounted: %s" % log[-300:], bad)
        clean(s, bad)
    return dict(passed=not bad, bad=bad, res=res)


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
        print("%s fw-console/%-22s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:1500]))
        sys.stdout.flush()
    print("TOTAL fw-console: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
