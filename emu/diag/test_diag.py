#!/usr/bin/env python3
"""Emulation tests of the diagnostic firmware (main/diag/, out/open705_diag.fwm).

    scripts/dk.sh test python3 emu/diag/test_diag.py [test ...]

Every test boots the image the way the open bootloader hands over (see rig.py), talks to it over the
emulated USB console and checks: the result line of each firmware test with the device present,
absent or faulty; no hang; and the board's "never in a diagnostic" policy (Session.problems())."""
import json, os, re, struct, sys, time
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import rig
from rig import Session, ROOT

OUT = os.path.join(ROOT, "out")
TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f


def ok(cond, what, bad):
    if not cond: bad.append(what)


@test
def t_pack():
    """the .fwm is what the contract says and reproducible"""
    import fwmpack, hashlib
    img = open(rig.FWM, "rb").read(); h = fwmpack.check(img); bad = []
    ok(img[:8] == b"O705FWM1" and struct.unpack_from("<II", img, 8) == (1, 0), "magic/version/flags", bad)
    ok(h["load"] == 0x20100000 and h["entry"] == 0x20100000, "load/entry %x %x" % (h["load"], h["entry"]), bad)
    ok(len(img) == 256 + h["length"], "length", bad)
    ok(fwmpack.pack(img[256:], h["version"]) == img, "re-pack differs", bad)
    ok(img[256 + 4:256 + 12] == b"O705DIAG", "image magic", bad)
    return dict(passed=not bad, bad=bad, md5=hashlib.md5(img).hexdigest(), version=h["version"])


@test
def t_boot():
    """hand-over, start-up steps, console, help/list/report, no auto-run with flag bit 0"""
    s = Session(flags=3); bad = []
    log = s.ram_log()
    for needle in ("open705 diagnostics", "sd: card ok", "con: init ok", "ui: LCD running", "ready - type help"):
        ok(needle in log, "log lacks %r" % needle, bad)
    t = s.cmd("help"); ok("run all" in t and "tx-arm" in t, "help text", bad)
    t = s.cmd("list"); ok("[01] " in t and "UNKNOWN - not tested" in t, "list", bad)
    t = s.cmd("report"); ok("not run" in t, "report before a run", bad)
    t = s.cmd("bogus"); ok("unknown command" in t, "unknown command", bad)
    ok(s.board.picture_visible() and s.board.sub.backlight > 0, "LCD picture %s" % s.board.picture_state(), bad)
    ok(s.board.sub.mode == 2, "sub mode %d" % s.board.sub.mode, bad)
    bad += s.problems()
    s.board.framebuffer and rig.ub.write_png(os.path.join(OUT, "diag_boot.png"), *s.board.framebuffer(s.m.mem))
    return dict(passed=not bad, bad=bad, frames=[f.hex() for f in s.board.sub.frames])


@test
def t_core():
    """ram / qspi / sd / usb with everything present"""
    s = Session(flags=3); bad = []; res = {}
    for n in ("ram", "qspi", "sd", "usb"):
        res[n] = s.run_test(n)
        ok(res[n][0] == "PASS", "%s: %s" % (n, res[n]), bad)
    ok("payload CRC ok" in res["qspi"][1], "qspi did not verify the firmware-main header", bad)
    import testlib
    rep = testlib.sd_read(s.card.img, "DIAG/REPORT.TXT"); tst = testlib.sd_read(s.card.img, "DIAG/SDTEST.BIN")
    ok(rep is not None and b"ram" in rep and b"PASS" in rep, "REPORT.TXT content %r" % (rep[-200:] if rep else None), bad)
    ok(tst is not None and len(tst) == 4096, "SDTEST.BIN", bad)
    ok(testlib.sd_fsck(s.card.img)[0] == 0, "fsck %s" % (testlib.sd_fsck(s.card.img),), bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_core_absent():
    """no SD card -> SKIP; wrong flash id -> FAIL; nothing hangs"""
    s = Session(flags=3, card=None); bad = []; res = {}
    res["sd"] = s.run_test("sd"); ok(res["sd"][0] == "SKIP" and "no card" in res["sd"][1], "sd: %s" % (res["sd"],), bad)
    s.m.flash_id = (0xEF, 0x40, 0x18)
    res["qspi"] = s.run_test("qspi"); ok(res["qspi"][0] == "FAIL" and "ef4018" in res["qspi"][1], "qspi: %s" % (res["qspi"],), bad)
    s.m.flash_id = (0x9D, 0x60, 0x18); s.m.sr = 0
    res["qspi2"] = s.run_test("qspi"); ok(res["qspi2"][0] == "FAIL" and "QE" in res["qspi2"][1], "qspi QE: %s" % (res["qspi2"],), bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, res=res)


PERIPH = ("clock", "wdt", "eeprom", "lcd", "touch", "light", "leds", "pwrkey", "supply", "adc", "rtc", "charger", "usbdet", "accel",
          "subid", "subbl", "subana", "subspk", "rails", "keys", "knobs", "jacks", "plllock")

def run_named(s, names, bad, want="PASS"):
    res = {}
    for n in names:
        res[n] = s.run_test(n)
        ok(res[n][0] == want, "%s: %s" % (n, res[n]), bad)
    return res


@test
def t_periph():
    """timers, I2C devices, ADC, UI, sub-CPU link, rails, panel: everything present -> PASS with the modelled values"""
    s = Session(flags=3); bad = []; b = s.board
    res = run_named(s, PERIPH, bad)
    def has(n, *subs):
        for x in subs: ok(x in res[n][1], "%s lacks %r: %s" % (n, x, res[n][1]), bad)
    has("clock", "OSTM0/MTU2 = 64", "time base OSTM1")
    has("wdt", "4 overflows"); ok(b.wdt.intervals >= 4, "wdt model saw %d intervals" % b.wdt.intervals, bad)
    has("eeprom", "50..53 ACK"); has("adc", "PHOTOL 300", "SKYS 1023"); has("light", "= 300")
    has("supply", "DC present", "battery present", "USB VBUS present")
    has("rtc", "2026-01-01", "IRQ0"); has("charger", "id 40/78", "CHG_OK 1"); has("accel", "WHO_AM_I 20", "DRDY on IRQ4", "16384")
    has("subid", "120E00101E00"); has("rails", "-> 1023"); has("keys", "key bitmap 0000"); has("knobs", "11 11 11")
    ok(not any(e.writes for e in b.eeproms), "EEPROM written", bad)
    ok(not b.bq.writes, "charger written: %s" % b.bq.writes, bad)
    ok(b.pwrs_cycles >= 2, "PWRS cycles %d" % b.pwrs_cycles, bad)
    ok(b.sub.backlight == 60, "backlight left at %d" % b.sub.backlight, bad)
    ok(not b.gpio.get("PMC", 1) & 0x3F, "RIIC pins left in alternate function: PMC1 %04x" % b.gpio.get("PMC", 1), bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_periph_absent():
    """devices missing or dead -> FAIL / SKIP with a reason, no hang, the run goes on"""
    s = Session(flags=3, sub_dead=True); bad = []; b = s.board; res = {}
    for d in b.eeproms + [b.rtc, b.bq, b.maxdet, b.kx]: d.present = False
    for n, word in (("eeprom", "no ACK"), ("rtc", "no ACK"), ("charger", "no ACK"), ("usbdet", "no ACK"), ("accel", "no ACK")):
        res[n] = s.run_test(n); ok(res[n][0] == "FAIL" and word in res[n][1], "%s: %s" % (n, res[n]), bad)
    b.eeproms[0].present = b.eeproms[1].present = True
    res["eeprom2"] = s.run_test("eeprom"); ok(res["eeprom2"][0] == "FAIL" and "2 of 4" in res["eeprom2"][1], "eeprom partial: %s" % (res["eeprom2"],), bad)
    b.kx.present = True; b.kx.reg[0x0F] = 0x1B
    res["accel2"] = s.run_test("accel"); ok(res["accel2"][0] == "FAIL" and "1b" in res["accel2"][1], "accel id: %s" % (res["accel2"],), bad)
    res["subid"] = s.run_test("subid"); ok(res["subid"][0] == "FAIL", "subid: %s" % (res["subid"],), bad)
    for n in ("subbl", "subana", "subspk", "keys"):
        res[n] = s.run_test(n); ok(res[n][0] == "SKIP", "%s: %s" % (n, res[n]), bad)
    res["rails"] = s.run_test("rails"); ok(res["rails"][0] == "PASS" and "no ladder" in res["rails"][1], "rails: %s" % (res["rails"],), bad)
    ok(not any(e.writes for e in b.eeproms) and not b.bq.writes, "EEPROM / charger written", bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_radio():
    """GPS / WLAN / Bluetooth: present -> PASS with the module versions; absent -> FAIL, bounded; modules left off"""
    s = Session(flags=3); bad = []; b = s.board; g = b.gpio
    res = run_named(s, ("gps", "wlan", "bt"), bad)
    ok("13196" in res["gps"][1] and "NMEA" in res["gps"][1], "gps: %s" % (res["gps"],), bad)
    ok("2.0.0.0 / 2.2.0.7 / 3.17.0.4" in res["wlan"][1], "wlan: %s" % (res["wlan"],), bad)
    ok("'1.12'" in res["bt"][1], "bt: %s" % (res["bt"],), bad)
    for p, n in (((11, 1), "GPSPWS"), ((2, 0), "WI_PWS"), ((2, 1), "WI_NHIB"), ((4, 10), "BTPWS")):
        ok(g.driven(*p) in (None, 0), "%s left %s" % (n, g.driven(*p)), bad)
    b.gps.present = b.wlan.present = b.bt.present = False
    for n in ("gps", "wlan", "bt"):
        r = res[n + "_absent"] = s.run_test(n); ok(r[0] == "FAIL" and "silent" in r[1], "%s absent: %s" % (n, r), bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_fault():
    """a CPU fault inside a test -> FAIL(fault), safe state, the run continues; also with PWRS on"""
    s = Session(flags=3, unmapped=[0xE8005000, 0xFCFF0000]); bad = []; b = s.board; res = {}
    res["adc"] = s.run_test("adc"); ok(res["adc"][0] == "FAIL" and "fault: dabt" in res["adc"][1] and "e80058" in res["adc"][1], "adc: %s" % (res["adc"],), bad)
    res["pwrkey"] = s.run_test("pwrkey"); ok(res["pwrkey"][0] == "PASS", "after the fault: %s" % (res["pwrkey"],), bad)
    res["knobs"] = s.run_test("knobs"); ok(res["knobs"][0] == "FAIL" and "fault" in res["knobs"][1], "knobs: %s" % (res["knobs"],), bad)
    ok(b.pwrs_cycles == 1 and not b.pwrs_on, "PWRS after a fault with the rails on: cycles %d on %s" % (b.pwrs_cycles, b.pwrs_on), bad)
    t = s.cmd("run panel"); r = Session.results(t)
    ok(r.get("keys", ("",))[0] == "PASS" and r.get("knobs", ("",))[0] == "FAIL" and "1 PASS, 1 FAIL" in t, "group run after faults: %s" % t[-300:], bad)
    t = s.cmd("watch adc"); ok("FAULT in the main loop" in s.cmd("ver") + t or "fault" in t.lower(), "fault in a watch view: %s" % t[-200:], bad)
    res["rtc"] = s.run_test("rtc"); ok(res["rtc"][0] == "PASS", "rtc after everything: %s" % (res["rtc"],), bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, res=res, exc=len(s.m.exc_log))


@test
def t_autorun():
    """r0 = 0 path (quick flag only): the whole list runs by itself, tx never, summary + UNKNOWN lines, report on the card"""
    s = Session(flags=2, fine=True); bad = []; b = s.board
    log = s.ram_log()
    mt = re.search(r"run 1 done: (\d+) PASS, (\d+) FAIL, (\d+) SKIP", log)
    ok(mt is not None, "no summary line in the log", bad)
    t = s.cmd("report"); r = Session.results(t)
    # group subdiag needs the open sub-CPU firmware: with ICOM's (this rig) its tests SKIP by themselves, nothing else may
    skips = {k for k, v in r.items() if v[0] == "SKIP" and k.startswith("sd") and "ICOM's firmware" in v[1] and "subflash diag" in v[1]}
    ok(len(skips) == 8, "subdiag tests skipped on ICOM's sub-CPU firmware: %s" % sorted(skips), bad)
    fails = {k: v for k, v in r.items() if v[0] != "PASS" and k not in skips}
    ok(not fails, "not PASS in the automatic run: %s" % fails, bad)
    ok(len(r) >= 35, "only %d results" % len(r), bad)
    ok("UNKNOWN - not tested" in log, "UNKNOWN lines missing", bad)
    ok(not b.tx_seen and not b.sub.tx_frames and not b.sub.txs, "transmit activity in the automatic run", bad)
    ok(not any(e.writes for e in b.eeproms) and not b.bq.writes, "EEPROM / charger written", bad)
    s.run_for(0.3)
    import testlib
    rep = testlib.sd_read(s.card.img, "DIAG/REPORT.TXT")
    ok(rep is not None and b"run 1 done" in rep and rep.count(b"PASS") >= 30, "REPORT.TXT: %r" % (rep[-150:] if rep else None), bad)
    ok(testlib.sd_fsck(s.card.img)[0] == 0, "fsck", bad)
    bad += s.problems()
    rig.ub.write_png(os.path.join(OUT, "diag_autorun.png"), *b.framebuffer(s.m.mem))
    return dict(passed=not bad, bad=bad, summary=mt.group(0) if mt else None, n=len(r), wdt_max_gap_ms=round(b.wdt.max_gap * 1000, 1), boot_s=round(s.m.t(), 1))


@test
def t_crumb():
    """a test that never returned (chip reset by the watchdog) is reported FAIL at the next start and the automatic run is skipped"""
    def setup(s): s.m.uc.mem_write(0x209EFFE0, struct.pack("<III", 0x0D1A6C0B, 4, 0xFFFFFFFB))
    s = Session(flags=2, setup=setup); bad = []
    log = s.ram_log()
    ok("chip was reset during this test" in log and "automatic run skipped" in log, "log: %s" % log[-400:], bad)
    ok("run 1 done" not in log, "automatic run happened", bad)
    t = s.cmd("report"); ok("FAIL" in t and "did not return" in t, "report: %s" % t[-300:], bad)
    s2 = Session(flags=3); ok("chip was reset" not in s2.ram_log(), "crumb reported without a crumb", bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad)


@test
def t_go():
    """started by the monitor's `go 0x20100000` (SYS mode, IRQs unmasked, other stack): same result"""
    s = Session(flags=3, cpsr=0x5F); bad = []
    ok(s.run_test("pwrkey")[0] == "PASS", "pwrkey", bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return dict(passed=not bad, bad=bad)


@test
def t_bootmenu():
    """20261220 (coordinator: getting from DIAG back to the bootloader menu needed a failing CMD.TXT): `bootmenu` writes
    \\OPEN705\\CMD.TXT = "stay-in-the-menu" and restarts with the product firmware's USB detach (lib/usb0.c con_detach): D+ off
    with the hub powered for >= 350 ms, never pulled up again, USB3R3V off >= 250 ms before the watchdog reset; `reboot` detaches too.
    No card: refused, no restart"""
    import testlib
    bad = []; res = {}
    for cmd in (b"bootmenu", b"reboot"):
        s = Session(flags=3); u = s.m.usb
        tr = dict(pull_off=None, hub_at_pull_off=None, hub_off=None, pull_again=False)
        def watch():
            t, pu, hp = s.m.t(), u.pullup(), u.hub_powered()
            if tr["pull_off"] is None:
                if not pu: tr["pull_off"], tr["hub_at_pull_off"] = t, hp
            elif pu: tr["pull_again"] = True
            if tr["hub_off"] is None and not hp: tr["hub_off"] = t
            return s.wdt_reset_at is not None or t > 60
        ok(u.pullup() and u.hub_powered(), "%s: attached before" % cmd, bad)
        s.h.write(cmd + b"\r")
        s.m.run(until=watch, chunk=20000, max_seconds=600)
        rst = s.wdt_reset_at; k = cmd.decode()
        ok(rst is not None, "%s: no watchdog reset" % k, bad)
        if rst is not None and tr["pull_off"] is not None and tr["hub_off"] is not None:
            res[k] = dict(pullup_off_with_hub=round(tr["hub_off"] - tr["pull_off"], 3), rail_off_before_reset=round(rst - tr["hub_off"], 3))
            ok(tr["hub_at_pull_off"] and tr["hub_off"] - tr["pull_off"] >= 0.35, "%s: D+ off with the hub powered only %.3f s" % (k, tr["hub_off"] - tr["pull_off"]), bad)
            ok(rst - tr["hub_off"] >= 0.25, "%s: USB3R3V off only %.3f s before the reset" % (k, rst - tr["hub_off"]), bad)
        else: bad.append("%s: pull-up / hub never released: %s" % (k, tr))
        ok(not tr["pull_again"], "%s: D+ pulled up again" % k, bad)
        f = testlib.sd_read(s.card.img, "OPEN705/CMD.TXT")
        ok((f == b"stay-in-the-menu\r\n") == (cmd == b"bootmenu"), "%s: CMD.TXT %r" % (k, f), bad)
        ok(not s.m.violations, "%s: violations %s" % (k, s.m.violations[:3]), bad)
    s = Session(flags=3, card=None)
    t = s.cmd("bootmenu"); s.run_for(1.0)
    ok("FAILED" in t and s.wdt_reset_at is None and s.m.usb.pullup(), "no card: %r reset %s" % (t[-200:], s.wdt_reset_at), bad)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_ui():
    """POWER short = next page (held 2 s = power off: test_m_power key_off); touch buttons; watch views end on a key and restore the table"""
    press = []                                           # (t0, t1) intervals with the key held
    s = Session(flags=3, pwrk=lambda t: 0 if any(a <= t < z for a, z in press) else 1); bad = []; b = s.board
    p0 = s.u32("ui_page"); t = s.m.t(); press.append((t + 0.05, t + 0.25)); s.run_for(0.5)
    ok(s.u32("ui_page") == p0 + 1, "short press: page %d -> %d" % (p0, s.u32("ui_page")), bad)
    b.touch.touch(400, 255); s.run_for(0.3); b.touch.release(); s.run_for(0.2)
    ok(s.u32("ui_page") == (p0 + 2) % 3 or s.u32("ui_page") == p0 + 2, "NEXT PAGE button: page %d" % s.u32("ui_page"), bad)
    t = s.cmd("watch adc", keys=("AN0 light 296", b"x")); ok("watch adc ended" in t, "watch adc: %s" % t[-200:], bad)
    b.sub.set_keys(1 << 4)
    t = s.cmd("watch keys", keys=("keys 0010", b"x")); ok("ladders" in t and "watch keys ended" in t, "watch keys: %s" % t[-300:], bad)
    b.sub.set_keys(0)
    seen = {}
    def snap():                                          # the tilt dot is on the LCD while the view runs
        seen["fb"] = b.framebuffer(s.m.mem)
    s.h.write(b"watch accel\r"); s.out += s._until("z 1000 mg", 2_000_000_000, 2000); s.run_for(0.3); snap()
    rig.ub.write_png(os.path.join(OUT, "diag_watch_accel.png"), *b.framebuffer(s.m.mem))
    s.h.write(b"x"); t = s._until("=DONE", 2_000_000_000, 2000); s._until("diag> ", 20_000_000, 2000)
    ok("watch accel ended" in t, "watch accel: %s" % t[-200:], bad)
    t = s.cmd("watch gps", keys=("$GPGGA", b"x")); ok("watch gps ended" in t, "watch gps: %s" % t[-200:], bad)
    b.touch.touch(100, 100)
    t = s.cmd("watch touch", keys=("touch x 100 y 100", b"x")); ok("watch touch ended" in t, "watch touch: %s" % t[-200:], bad)   # (20261220: the panel model's touch at 100, 100 comes back as exactly 100, 100 through the stock calibration - the old expectation "x 9x" was stale; diag-diag had not been run for a while)
    b.touch.release()
    t = s.cmd("watch knobs", keys=("encoder A 0", b"x")); ok("watch knobs ended" in t, "watch knobs: %s" % t[-200:], bad)
    t = s.cmd("watch nonsense"); ok("watch what?" in t, "watch usage", bad)
    ok(s.u32("ui_hold") == 0 and not b.pwrs_on, "after the watches: hold %d PWRS %s" % (s.u32("ui_hold"), b.pwrs_on), bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad)


@test
def t_handover():
    """exactly what the bootloader does: r0 = 0 -> automatic run with the full-length tests (slow in emulation)"""
    s = Session(flags=0, connect=False, fine=True); bad = []; b = s.board
    log = s.ram_log()
    mt = re.search(r"run 1 done: (\d+) PASS, (\d+) FAIL, (\d+) SKIP, (\d+) WARN, (\d+) ms", log)
    ok(mt is not None and mt.group(2) == "0", "summary: %s" % (mt.group(0) if mt else log[-300:]), bad)
    ok("7608 KiB ok" in log or "KiB ok" in log, "RAM test line", bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, summary=mt.group(0) if mt else None, fails=re.findall(r"\[\d\d\] \S+\s+(?:FAIL|SKIP) [^\r]*", log)[:6])


@test
def t_timebase():
    """the firmware's own time base (OSTM1) with no help from the harness: delays and periods come out right"""
    s = Session(flags=3, ostm_time=True); bad = []; b = s.board; res = {}
    ok("time base: OSTM1" in s.ram_log(), "log: no OSTM1 time base line", bad)
    res = run_named(s, ("clock", "wdt", "rtc", "gps", "accel"), bad)
    ok("2052 us" in res["wdt"][1] or "204" in res["wdt"][1] or "205" in res["wdt"][1], "wdt interval: %s" % (res["wdt"],), bad)
    t0 = s.m.t(); r = s.run_test("leds"); dt = s.m.t() - t0          # quick mode: 3 x 20 ms + overhead
    ok(r[0] == "PASS" and 0.05 < dt < 0.2, "leds took %.3f s of machine time" % dt, bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, res=res, leds_s=round(dt, 3))


@test
def t_opensub():
    """an own sub-CPU firmware (identity starts with O705) is recognised: PASS with the TODO text, not a failure"""
    s = Session(flags=3); bad = []
    s.board.sub.ident = b"O705SUBDIAG1"
    r = s.run_test("subid"); ok(r[0] == "PASS" and "O705SUBDIAG1" in r[1] and "run subdiag" in r[1], "subid: %s" % (r,), bad)
    s.board.sub.ident = b"999X00000000"
    r2 = s.run_test("subid"); ok(r2[0] == "FAIL" and "not the analysed firmware" in r2[1], "foreign identity: %s" % (r2,), bad)
    ok("boot confirm" in s.ram_log(), "diag_confirm_boot() not called", bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, res=[r, r2])


@test
def t_bootconfirm():
    """bootloader 0.2 service block at r1: confirm() is called once, early, result logged; bad block / no block: skipped"""
    import zlib
    def block(text=b"open705 boot 0.2", attempt=5, streak=1, ret=0):
        b = b"O705BLSV" + struct.pack("<IIIII", 1, attempt, streak, 0x20004100, 0x200) + text.ljust(32, b"\0")
        b += struct.pack("<I", zlib.crc32(b))
        code = struct.pack("<7I", 0xE59F1010, 0xE5912000, 0xE2822001, 0xE5812000, 0xE3A00000 if ret == 0 else 0xE3E00000 | (-ret - 1), 0xE12FFF1E, 0x20004F00)
        return b, code                           # confirm(): counts its calls in the word at 0x20004F00, returns ret
    bad = []; res = {}
    def boot(blk, code, r1=0x20004000):
        def setup(s):
            s.m.uc.mem_write(0x20004000, blk); s.m.uc.mem_write(0x20004100, code); s.m.uc.mem_write(0x20004F00, b"\0\0\0\0")
        s = Session(flags=3, setup=setup, r1=r1)
        return s, struct.unpack("<I", s.m.mem(0x20004F00, 4))[0], s.ram_log()
    b, c = block()
    s, calls, log = boot(b, c)
    ok(calls == 1, "confirm() called %d times" % calls, bad)
    ok("boot confirm 0 = confirmed" in log and "open705 boot 0.2" in log and "start 5, 1 unconfirmed" in log, "log: %s" % [l for l in log.splitlines() if "confirm" in l], bad)
    ok(log.index("boot confirm 0") < log.index("ui: LCD"), "confirm came after the LCD step", bad)
    ok(s.m.mem(0x20004000, 64) == b, "service block changed", bad)
    ok(not any(c_ in (0x9F, 0x05) for c_, a, n, ph in s.m.frames), "SPI flash controller used before/around the confirmation", bad)
    t = s.cmd("report"); ok("bootloader: open705 boot 0.2, boot confirm result 0" in t, "report lacks the bootloader line", bad)
    r = s.run_test("ram"); ok(r[0] == "PASS" and s.m.mem(0x20004000, 64) == b, "RAM test touched the service page: %s" % (r,), bad)
    bad += s.problems()
    b3, c3 = block(ret=-3)
    s, calls, log = boot(b3, c3); ok(calls == 1 and "boot confirm -3 = flash not ready" in log, "-3: %s" % [l for l in log.splitlines() if "confirm" in l], bad)
    bb = bytearray(b); bb[30] ^= 1
    s, calls, log = boot(bytes(bb), c); ok(calls == 0 and "service block invalid" in log and "ready - type help" in log, "bad crc: calls %d" % calls, bad)
    s, calls, log = boot(b, c, r1=0); ok(calls == 0 and "no service block" in log, "r1 = 0: calls %d" % calls, bad)
    s, calls, log = boot(b"\0" * 64, c); ok(calls == 0 and "ready - type help" in log, "no magic: calls %d" % calls, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_sdswap():
    """0.5: card removed / another card inserted while running: SKIP fast without a card, re-init + re-mount + REPORT.TXT on the NEW card"""
    import testlib
    from svcemu import SDCard
    s = Session(flags=3); bad = []; old = s.card
    def timed(name):
        t0 = s.m.t(); r = s.run_test(name); return r, s.m.t() - t0
    r, dt = timed("sd"); ok(r[0] == "PASS", "sd at start: %s" % (r,), bad)
    s.sd_remove(); s.run_for(0.5)
    ok("sd: card removed" in s.ram_log(), "no log line for the removal", bad)
    r, dt = timed("sd"); ok(r[0] == "SKIP" and "no card in the slot" in r[1] and dt < 1.0, "sd without a card: %s in %.2f s" % (r, dt), bad)
    t0 = s.m.t(); s.cmd("report"); ok(s.m.t() - t0 < 1.0, "report without a card took %.2f s" % (s.m.t() - t0), bad)
    ok(s.u32("sd_mounted") == 0 and s.u32("out_sd_ok") == 0, "mount / files not dropped", bad)
    new = SDCard(testlib.mk_sd({"NEWCARD.TXT": b"second card\n"}, size_mb=128))
    s.sd_insert(new); s.run_for(1.5)
    ok("sd: card inserted" in s.ram_log(), "no log line for the insertion", bad)
    ok(s.u32("out_sd_ok") == 1, "output files not re-attached after the insertion (idle)", bad)
    r, dt = timed("sd"); ok(r[0] == "PASS" and "128 MiB" in r[1] and "report file open" in r[1], "sd on the new card: %s" % (r,), bad)
    s.cmd("report"); s.run_for(0.5)
    rep = testlib.sd_read(new.img, "DIAG/REPORT.TXT")
    ok(rep is not None and b"sd " in rep and b"128 MiB" in rep, "REPORT.TXT on the new card: %r" % (rep[-200:] if rep else rep), bad)
    ok(testlib.sd_read(new.img, "DIAG/SDTEST.BIN") is not None and testlib.sd_read(new.img, "NEWCARD.TXT") == b"second card\n", "files on the new card", bad)
    ok(testlib.sd_fsck(new.img)[0] == 0 and testlib.sd_fsck(old.img)[0] == 0, "fsck new %s old %s" % (testlib.sd_fsck(new.img), testlib.sd_fsck(old.img)), bad)
    # removed during idle, the same card back
    s.sd_remove(); s.run_for(2.0); s.sd_insert(new); s.run_for(1.5)
    r, dt = timed("sd"); ok(r[0] == "PASS" and "report file open" in r[1], "same card back: %s" % (r,), bad)
    # swapped faster than the idle loop looks (only the latched removal flag tells): the old card is back
    n = s.ram_log().count("sd: card removed")
    s.sd_remove(); s.sd_insert(old); s.run_for(1.5)
    ok(s.ram_log().count("sd: card removed") == n + 1, "fast swap not noticed", bad)
    r, dt = timed("sd"); ok(r[0] == "PASS" and "64 MiB" in r[1] and "report file open" in r[1], "fast swap: %s" % (r,), bad)
    # the card lost its state with no card-detect change: the failed transfer makes the state unknown, one re-init, PASS
    s.sd_glitch()
    r, dt = timed("sd"); ok(r[0] == "PASS", "after a card reset without card-detect: %s" % (r,), bad)
    ok(s.u32("fs_timed_out") == 0, "fs_timed_out left set", bad)
    s.cmd("report"); s.run_for(0.5)
    ok(testlib.sd_fsck(old.img)[0] == 0, "fsck old at the end %s" % (testlib.sd_fsck(old.img),), bad)
    # no card at all from the start: quick SKIP, then a card comes
    s2 = Session(flags=3, card=None)
    t0 = s2.m.t(); r = s2.run_test("sd"); ok(r[0] == "SKIP" and s2.m.t() - t0 < 1.0, "no card from the start: %s" % (r,), bad)
    c2 = SDCard(testlib.mk_sd({}, size_mb=128)); s2.sd_insert(c2); s2.run_for(1.5)
    r = s2.run_test("sd"); ok(r[0] == "PASS" and "report file open" in r[1], "card inserted after a start without one: %s" % (r,), bad)
    bad += s.problems() + s2.problems()
    return dict(passed=not bad, bad=bad)


@test
def t_inputs():
    """0.5: LCD page INPUTS: live keys / ladders / POWER / encoders / dial / touch; PWRS on while shown, off when left; buttons work"""
    press = []
    s = Session(flags=3, pwrk=lambda t: 0 if any(a <= t < z for a, z in press) else 1); bad = []; b = s.board
    def row(i): return s.m.mem(s.syms["inp_text"] + 41 * i, 41).split(b"\0")[0].decode()
    def rows(): return [row(i) for i in range(13)]
    def find(word): return next((x for x in rows() if word in x), "")
    ok(not b.pwrs_on, "PWRS on before the page", bad)
    t = s.cmd("page inputs"); s.run_for(0.6)
    ip = s.u32("ui_page")
    ok(s.u32("inp_active") == 1 and b.pwrs_on, "page entered: active %d PWRS %s page %d" % (s.u32("inp_active"), b.pwrs_on, ip), bad)
    ok("PWRS on" in row(0) and "keys 0000" in find("keys") and "1023 1023 1023 1023" in find("ladders") and "POWER up" in find("POWER"),
       "idle text: %s" % rows(), bad)
    b.sub.set_keys(1 << 4); s.run_for(0.7)
    ok("keys 0010" in find("keys") and len(find("keys")) > 10 and s.u32("inp_keys") == 0x10, "key press: %r" % find("keys"), bad)
    b.sub.set_keys(0); s.run_for(0.7)
    ok("keys 0000" in find("keys"), "key release: %r" % find("keys"), bad)
    for i in range(4): b.enc_step(0, +1); s.run_for(0.02)
    for i in range(8): b.enc_step(2, -1); s.run_for(0.02)
    b.mtu.rotate(1, 37)
    s.run_for(0.5)
    e = find("enc")
    ok(re.search(r"A 4\b", e) and re.search(r"B 0\b", e) and re.search(r"C -8\b", e), "encoders: %r" % e, bad)
    ok("dial 37" in find("dial"), "main dial: %r" % find("dial"), bad)
    b.touch.touch(100, 100); s.run_for(0.4)
    tl = find("touch"); m = re.search(r"x (\d+) y (\d+)", tl)
    ok(m and abs(int(m.group(1)) - 100) < 12 and abs(int(m.group(2)) - 100) < 12 and "down" in tl, "touch: %r" % tl, bad)
    ok(s.u32("ui_page") == ip and b.pwrs_on, "a touch on the body changed the page", bad)
    b.touch.release(); s.run_for(0.3)
    ok("up" in find("touch"), "pen up: %r" % find("touch"), bad)
    t = s.m.t(); press.append((t + 0.05, t + 2.5)); s.run_for(0.4)
    ok("POWER down" in find("POWER"), "POWER key: %r" % find("POWER"), bad)
    rig.ub.write_png(os.path.join(OUT, "diag_inputs.png"), *b.framebuffer(s.m.mem))
    press.clear(); s.run_for(0.4)                           # released after 0.35 s = short press = next page, as on every page
    ok(s.u32("ui_page") != ip and s.u32("inp_active") == 0 and not b.pwrs_on, "POWER short on the page: page %d PWRS %s" % (s.u32("ui_page"), b.pwrs_on), bad)
    s.cmd("page inputs"); s.run_for(0.6)
    ok(s.u32("inp_active") == 1 and b.pwrs_on, "back on the page", bad)
    # console stays usable: a command suspends the page (rails off for it) and the page comes back
    r = s.run_test("sd"); ok(r[0] == "PASS", "run sd while the page is shown: %s" % (r,), bad)
    r = s.run_test("rails"); ok(r[0] == "PASS", "run rails while the page is shown: %s" % (r,), bad)
    s.run_for(0.6)
    ok(s.u32("inp_active") == 1 and b.pwrs_on and s.u32("ui_page") == ip, "page not resumed after a console command: active %d PWRS %s page %d row0 %r log %s" % (s.u32("inp_active"), b.pwrs_on, s.u32("ui_page"), row(0), s.ram_log()[-500:]), bad)
    # NEXT PAGE button leaves: PWRS off, encoder pins released
    b.touch.touch(400, 255); s.run_for(0.3); b.touch.release(); s.run_for(0.3)
    ok(s.u32("ui_page") != ip and s.u32("inp_active") == 0 and not b.pwrs_on, "left by NEXT PAGE: page %d active %d PWRS %s" % (s.u32("ui_page"), s.u32("inp_active"), b.pwrs_on), bad)
    ok("rails: PWRS off" in s.ram_log(), "no PWRS off line", bad)
    # reachable with NEXT PAGE from the last page before it, and RE-RUN ALL works from it
    for i in range(16):
        if s.u32("ui_page") == ip: break
        b.touch.touch(400, 255); s.run_for(0.3); b.touch.release(); s.run_for(0.3)
    s.run_for(0.5)
    ok(s.u32("ui_page") == ip and s.u32("inp_active") == 1 and b.pwrs_on, "NEXT PAGE does not reach the page", bad)
    b.touch.touch(100, 255); s.run_for(0.3); b.touch.release()
    s.m.run(until=lambda: s.u32("run_counter") >= 1, max_seconds=900, chunk=20000); s.run_for(1.0)
    ok(s.u32("run_counter") >= 1, "RE-RUN ALL from the page did not run", bad)
    del s.h.rxbuf[:]
    t = s.cmd("page"); s.run_for(0.3)
    ok(s.u32("inp_active") == 0 and not b.pwrs_on, "after leaving: active %d PWRS %s" % (s.u32("inp_active"), b.pwrs_on), bad)
    # watch ends on a touch (console client gone)
    s.h.write(b"watch adc\r"); s.out += s._until("AN0 light", 2_000_000_000, 2000)
    b.touch.touch(200, 120); t = s._until("=DONE", 2_000_000_000, 2000); s._until("diag> ", 20_000_000, 2000); b.touch.release()
    ok("watch adc ended" in t, "watch adc not ended by a touch: %s" % t[-200:], bad)
    s.run_for(0.3)
    ok(s.u32("ui_hold") == 0 and not b.pwrs_on, "after the watch: hold %d PWRS %s" % (s.u32("ui_hold"), b.pwrs_on), bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, rows=[x for x in rows() if x])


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
    print("TOTAL diag: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
