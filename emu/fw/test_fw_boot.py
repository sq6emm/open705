#!/usr/bin/env python3
"""Emulation tests of the product firmware's start (main/firmware/, out/open705_fw.fwm): group `fw`, suite `fw-boot`
(docs/PRODUCT_FW_PLAN.md 5.1).

    scripts/dk.sh test python3 emu/fw/test_fw_boot.py [test ...]

The image is handed over exactly as the open bootloader does (emu/diag/rig.py: payload at its load address, SVC mode,
IRQ/FIQ masked, MMU off, r0 = 0, r1 = 0x20004000 with a service block whose confirm() is a stub that counts its calls).
Cases: hand-over state and home screen; confirm() exactly once after 2 s of main-loop life; nothing in
0x20000000-0x20004FFF touched before confirm() returns (only the service block itself is read); a crash loop (fault or
stall before 2 s) never confirms, so three starts in a row reach the bootloader's limit of 3 unconfirmed; the charge-only
start; no SD card -> built-in defaults. Every case also checks: no violation of the board policy, PWRS never raised, no
SPI-flash command, no I2C (so no EEPROM) access at all."""
import json, os, re, struct, sys, time, zlib
HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE); ROOT = os.path.dirname(EMU)
sys.path.insert(0, os.path.join(EMU, "diag"))
import rig, svcemu
from rig import Session
from unicorn import UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE, UC_HOOK_CODE, UC_MEM_WRITE
from unicorn.arm_const import UC_ARM_REG_PC

rig.FWM = os.environ.get("FW_FWM") or os.path.join(ROOT, "out", "open705_fw.fwm")     # (FW_FWM / FW_BUILD: another image, e.g. an agent's build)
rig.BUILD = os.environ.get("FW_BUILD") or os.path.join(ROOT, "build", "fw")
sys.path.insert(0, HERE)
import gicfw                                        # M2: the 1 kHz OSTM0 interrupt of TX_BUILD=1 images
sys.path.insert(0, os.path.join(EMU, "splash"))
import splashlib                                    # 20261220v77: the start screen shared with the bootloader (main/common/splash.h)
_load_syms = svcemu.load_syms                       # the rig reads <BUILD>/diag.sym: give it the product's symbol file
def _fw_syms(p):
    """fw.sym (nm -n) + fw.thumb (20261225: the Thumb-2 functions with their odd ELF value, main/firmware/Makefile): nm prints a Thumb
    function's address with bit 0 cleared, and the rig's call() runs a callee in ARM state for an even address - fdvb_running() of the
    Thumb-built fdv/fdvbench.c ran as ARM code and faulted. With bit 0 set, call() enters it in Thumb state."""
    if not p.endswith("diag.sym"): return _load_syms(p)
    s = _load_syms(os.path.join(rig.BUILD, "fw.sym"))
    th = os.path.join(rig.BUILD, "fw.thumb")
    if os.path.exists(th):
        for ln in open(th):
            q = ln.split()
            if len(q) == 2 and q[1] in s and int(q[0], 16) & 1: s[q[1]] = int(q[0], 16)
    return s
svcemu.load_syms = _fw_syms

OUT = os.path.join(ROOT, "out", "fw_test")
TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
def ok(cond, what, bad):
    if not cond: bad.append(what)

IMG_LO, IMG_HI = 0x20100000, 0x20300000
SVB, CONFIRM, COUNTER = 0x20004000, 0x20004100, 0x20004F00
UDF, LOOP = struct.pack("<I", 0xE7F000F0), struct.pack("<I", 0xEAFFFFFE)


def block(attempt=5, streak=0, ret=0, text=b"open705 boot 0.2"):
    b = b"O705BLSV" + struct.pack("<IIIII", 1, attempt, streak, CONFIRM, 0x200) + text.ljust(32, b"\0")
    b += struct.pack("<I", zlib.crc32(b))
    # confirm(): counts its calls in the word at 0x20004F00, returns ret (same stub as emu/diag/test_diag.py t_bootconfirm)
    code = struct.pack("<7I", 0xE59F1010, 0xE5912000, 0xE2822001, 0xE5812000, 0xE3A00000 if ret == 0 else 0xE3E00000 | (-ret - 1), 0xE12FFF1E, COUNTER)
    return b, code


class Watch:
    """bookkeeping hooks: confirm() call times, accesses to the bootloader's area, I2C register writes"""
    def __init__(self, s):
        self.s = s; self.calls = []; self.returned = None; self.low = []; self.i2c = []

    def attach(self, s, blk, code, crumb=None):
        uc = s.m.uc
        uc.mem_write(SVB, blk); uc.mem_write(CONFIRM, code); uc.mem_write(COUNTER, b"\0\0\0\0")
        if crumb: uc.mem_write(0x209E0000, crumb)
        def at_confirm(uc_, addr, size, ud): self.calls.append(s.m.t())
        uc.hook_add(UC_HOOK_CODE, at_confirm, None, CONFIRM, CONFIRM)
        def at_ret(uc_, addr, size, ud):            # the stub's `bx lr`: confirm() has returned after this instruction
            if self.returned is None: self.returned = s.m.t(); self.pwrs_at_confirm = s.board.pwrs_cycles
        uc.hook_add(UC_HOOK_CODE, at_ret, None, CONFIRM + 20, CONFIRM + 20)
        def low(uc_, access, addr, size, value, ud):
            pc = uc_.reg_read(UC_ARM_REG_PC)
            if CONFIRM <= pc < CONFIRM + 0x20: return           # the stub's own counter
            if self.returned is not None: return                # after confirm() returned: not this test's business
            write = access == UC_MEM_WRITE
            if write or not (SVB <= addr < SVB + 64): self.low.append(("W" if write else "R", "%08x" % addr, "%08x" % pc))
        uc.hook_add(UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE, low, None, 0x20000000, 0x20004FFF)
        def i2c(uc_, access, addr, size, value, ud):
            if self.returned is None: self.i2c.append("%08x" % addr)     # (M1: the receiver reads the calibration block after confirm)
        uc.hook_add(UC_HOOK_MEM_WRITE, i2c, None, 0xFCFEE000, 0xFCFEE3FF)

    def count(self): return struct.unpack("<I", self.s.m.mem(COUNTER, 4))[0]


TXBOOT = os.environ.get("FW_TXBOOT", "0") == "1"


def eeprom_ok(s, bad):
    """20261216v03 (owner decision 2026-12-16, enable it: radio images write the settings store): an EEP_WRITE_ENABLE=0 image writes no
    EEPROM at all; an =1 image only the chips of block S (0x51 / 0x53) and, with the GT24C1024 pair model, only inside block S"""
    ee = getattr(s.board, "eeproms", [])
    wen = "eep_write_enable" in s.syms and s.u32("eep_write_enable")
    if not wen:
        ok(all(not e.writes for e in ee), "EEPROM written: %s" % [(hex(e.addr), e.writes[:4]) for e in ee if e.writes], bad)
        return
    ok(all(not e.writes for e in ee if getattr(e, "addr", 0) not in (0x51, 0x53)), "EEPROM outside block S's chips written", bad)
    pair = getattr(s, "pair", None)
    if pair is not None and hasattr(pair, "outside"): ok(not pair.outside(), "EEPROM changed outside block S: %s" % pair.outside()[:4], bad)


BL_IMG = 0x20005000                                 # the bootloader's RAM image (main/bootloader/core/link.ld), still there at the hand-over
BL_PREBUILT = os.path.join(ROOT, "prebuilt", "bootloader", "OPEN705_BOOTLOADER_0.7_cacc77cd0dfa.bin")


def bl_head(family="EU", n=0x80):
    """2026-12-22: the first n bytes of the bootloader body as the start code puts them at 0x20005000 - the released bootloader 0.7 (E-keyed)
    or the same build re-keyed for the J family exactly as the JA release does it (tools/blrekey.py): vectors, the ICOM ID block at +0x40
    (model key + "SX4075 V4.52-x00"), the descriptor "O705BL" at +0x60. The product firmware reads the family from it (rtcore/boot.c)"""
    sys.path.insert(0, os.path.join(ROOT, "tools"))
    import mkbl, blrekey
    img = open(BL_PREBUILT, "rb").read()
    if family != "EU": img = blrekey.rekey(img, family)
    return bytes(mkbl.body_of(img)[:n])


def session(blk=None, code=None, extra=None, crumb=None, txboot=None, blhead=None, **kw):
    """txboot (20261216v03, owner decision 2026-12-16, turn off "TX disabled": the product enables TX at power-on, rad_txboot = 1): the
    suites run receive-only as validated (rad_txboot forced 0 when the receiver starts) unless txboot=True / FW_TXBOOT=1; blhead (2026-12-22):
    bytes put at BL_IMG before the start (bl_head(): the bootloader image the firmware reads its family from; None = that RAM stays 0)"""
    if blk is None: blk, code = block()
    if txboot is None: txboot = TXBOOT
    box = {}
    def setup(s):
        w = box["w"] = Watch(s); w.attach(s, blk, code, crumb)
        if blhead: s.m.uc.mem_write(BL_IMG, blhead)
        gicfw.install(s)
        if not txboot and "rad_txboot" in s.syms:
            # 20261218: the rule is kept on the variable itself, not on radio_rx_started's entry: in the merged build of 2026-12-18 the
            # application sent txenable=1 from radio_rx_started without that entry hook ever firing (TX came on, MICBS drove DMSTB in
            # every suite). Every READ of rad_txboot now finds 0 (the hook writes it just before the load is done).
            from unicorn import UC_HOOK_MEM_READ
            v = s.syms["rad_txboot"]
            s.m.uc.hook_add(UC_HOOK_MEM_READ, lambda uc, acc, addr, size, val, u: uc.mem_write(v, b"\0\0\0\0"), None, v, v + 3)
        if extra: extra(s)
    if extra is not None and getattr(extra, "__module__", "") == "dsprig": setup.__module__ = "dsprig"     # (its own DSP board instead of the default one)
    kw.setdefault("flags", 0); kw.setdefault("r1", SVB)
    s = Session(setup=setup, connect=False, **kw)
    s.w = box["w"]
    return s


def common(s, bad, confirmed=True):
    m, b = s.m, s.board
    ok(not m.violations, "violations: %s" % m.violations[:4], bad)
    # M1: the RF bring-up (PWRS) starts only after confirm() returned (PRODUCT_FW_PLAN 4.1 steps 7-8)
    ok(getattr(s.w, "pwrs_at_confirm", b.pwrs_cycles) == 0, "PWRS raised before confirm() returned", bad)
    ok(not m.frames and not m.erased and not m.programmed, "SPI flash commands: %s" % sorted(set(c for c, a, n, ph in m.frames)), bad)
    wen = "eep_write_enable" in s.syms and s.u32("eep_write_enable")         # 20261216v03: the settings store READS block S over RIIC0 before confirm() (writes wait for it: eepcfg.c)
    ok(wen or not s.w.i2c, "I2C (RIIC) registers written before confirm() returned: %s" % s.w.i2c[:4], bad)
    eeprom_ok(s, bad)
    ok(not s.w.low, "bootloader area touched before confirm() returned: %s" % s.w.low[:4], bad)


def loop_t0(s): return s.u32("main_loop_t0") / 1000.0          # ms of the image's own clock at main-loop start


def png(s, name):
    os.makedirs(OUT, exist_ok=True)
    if s.board.framebuffer: rig.ub.write_png(os.path.join(OUT, name), *s.board.framebuffer(s.m.mem))


def app_log(s):
    """the application's own log ring (main/firmware/app/fmt.c: 16 lines of 96 bytes), oldest first"""
    n = s.u32("app_log_n")
    return [s.m.mem(s.syms["app_log"] + 96 * (i % 16), 96).split(b"\0")[0].decode(errors="replace") for i in range(max(0, n - 16), n)]


def splash_sig(s):
    """the panel as the splash leaves it (owner 2026-12-15: the splash stays until the receiver runs): every pixel the background
    colour but the shared region (20261220v77, main/common/splash.h: logo, link, rule in rows 0..149) and the info area (rows
    150..271: the firmware line, the progress line) -> dict(text, prog, other) of non-background pixels; a splash = the region exactly
    main/common/splash_art.h (other 0) and text in both"""
    w, h, rows = s.board.framebuffer(s.m.mem)
    want = splashlib.region_rgb()
    bg = want[2][2]
    t = p = o = 0
    for y in range(h):
        r = rows[y]
        for x in range(w):
            if y < len(want):
                if r[x] != want[y][x]: o += 1
                elif r[x] != bg: t += 1
            elif r[x] != bg: p += 1
    return dict(text=t, prog=p, other=o)
def is_splash(sig): return sig["other"] == 0 and sig["text"] > 500 and sig["prog"] > 50


def run_to_home(s, limit=30.0):
    """run until the application has drawn its home screen (app_home_shown), at most `limit` s; -> s.m.t() - start"""
    t0 = s.m.t()
    s.m.run(until=lambda: s.u32("app_home_shown") == 1 or s.m.t() - t0 > limit or s.wdt_reset_at is not None, chunk=20000, max_seconds=1200)
    return s.m.t() - t0


def yellow_pixels(s, y0, y1, x0=0, x1=480):
    fb = s.m.mem(0x20900000, 480 * 272 * 2)
    want = ((255 & 0xF8) << 8) | ((200 & 0xFC) << 3)
    return sum(1 for y in range(y0, y1) for x in range(x0, x1) if struct.unpack_from("<H", fb, (y * 480 + x) * 2)[0] == want)


@test
def t_handover():
    """the bootloader's hand-over: the image starts, reads the block, mounts the card, reaches its main loop with the splash
    still up (owner 2026-12-15: no radio screen before the receiver is initialised); RX_START after confirm fails on this board
    (no FPGA model: nSTATUS) and only then the home screen of the layout UI comes, with the failure on it; the version text is
    fw YYYYMMDDvNN <id>"""
    bad = []
    s = session()
    log = s.ram_log()
    ok(re.match(r"fw 20[0-9]{6}v[0-9]{2} ", s.hdr["version"]) and len(s.hdr["version"]) == 27, "header version text %r" % s.hdr["version"], bad)
    ok(s.hdr["load"] == 0x20100000 and s.hdr["entry"] == 0x20100000, "load/entry %x %x" % (s.hdr["load"], s.hdr["entry"]), bad)
    ok(s.m.mem(0x20100004, 8) == b"O705MAIN", "image magic", bad)
    ok(s.u32("boot_r1") == SVB, "r1 not kept: %08x" % s.u32("boot_r1"), bad)
    for t in ("open705 20", "boot: bootloader open705 boot 0.2 (200), start 5, 0 unconfirmed before", "hmi: LCD running",
              "sd: card ok", "built-in defaults", "main loop: running, splash until the receiver runs"):
        ok(t in log, "log lacks %r" % t, bad)
    ok(s.board.wdt.running(), "watchdog not running in RUN", bad)
    s.run_for(0.5)
    row0 = s.m.mem(s.syms["rad_text"], 41).split(b"\0")[0].decode(errors="replace")
    sig = splash_sig(s)
    ok(s.u32("app_home_shown") == 0 and row0 == "" and is_splash(sig) and s.u32("gfx_flips") > 0, "splash at main loop + 0.5 s: home shown %d, row 0 %r, pixels %s, flips %d" % (s.u32("app_home_shown"), row0, sig, s.u32("gfx_flips")), bad)
    png(s, "fw_splash_boot.png")
    dt = run_to_home(s); s.run_for(0.1)                     # (v07: app_home_shown is set in app_home_draw, the log line follows it)
    row0 = s.m.mem(s.syms["rad_text"], 41).split(b"\0")[0].decode(errors="replace"); msg = s.m.mem(s.syms["rad_msg"], 41).split(b"\0")[0].decode(errors="replace")
    alog = app_log(s); log = s.ram_log()
    ok(s.u32("app_home_shown") == 1 and s.u32("app_home_why") == 2 and row0.startswith("RADIO off") and msg == "RX FAILED: FPGA", "home screen after the failed RX start: shown %d why %d, row 0 %r, msg %r (%.1f s)" % (s.u32("app_home_shown"), s.u32("app_home_why"), row0, msg, dt), bad)
    ok("rx: NOT started" in log and any("app: home screen shown, receiver start failed" in l for l in alog), "log / app log: %s" % alog[-4:], bad)
    s.run_for(0.5)
    ok(not is_splash(splash_sig(s)), "home screen not on the panel", bad)
    png(s, "fw_home_boot.png")
    common(s, bad)
    return dict(passed=not bad, bad=bad, version=s.hdr["version"], log=[l for l in log.splitlines()][:12])


@test
def t_splash():
    """20261220v77 (owner request 2026-12-20): the splash = the start screen shared with the bootloader (main/common/splash.h). At main
    loop + 0.5 s: rows 0..149 = main/common/splash_art.h exactly (logo, link, rule: the same region as the bootloader's boot screen),
    the whole screen = emu/splash/golden/fw_splash.png exactly except the firmware line (rows 160..195: version + source id change
    with every build; checked to be drawn), the progress line "confirming the start ...". PNG out/splash/fw_splash.png for
    emu/splash/test_splash.py"""
    bad = []
    s = session()
    s.run_for(0.5)
    w, h, pix = s.board.framebuffer(s.m.mem)
    splashlib.write_png(os.path.join(splashlib.OUT, "fw_splash.png"), w, h, pix)
    said = s.m.mem(s.syms["splash_said"], 41).split(b"\0")[0].decode(errors="replace")
    bg = splashlib.region_rgb()[2][2]
    fwline = sum(1 for y in range(160, 196) for x in range(w) if pix[y][x] != bg)
    bad += splashlib.check_region(pix, "firmware splash") + splashlib.check_golden("fw_splash", pix, mask_rows=((160, 196),))
    ok(s.u32("app_home_shown") == 0 and said == "confirming the start ..." and fwline > 300, "home shown %d, progress line %r, firmware line %d pixels" % (s.u32("app_home_shown"), said, fwline), bad)
    common(s, bad)
    return dict(passed=not bad, bad=bad[:4], png="out/splash/fw_splash.png", golden="written" if splashlib.UPDATE else "compared")


@test
def t_confirm_once_after_2s():
    """confirm() is called exactly once, 2 s (+ one loop pass) after the main loop started, never before; result 0 shown"""
    bad = []
    s = session()
    t_loop = s.m.t()
    ok(s.w.count() == 0, "confirm() called before the main loop ran 2 s", bad)
    s.run_for(1.8)
    ok(s.w.count() == 0, "confirm() called after 1.8 s of main loop", bad)
    s.run_for(0.5)
    ok(s.w.count() == 1, "confirm() not called by 2.3 s of main loop (count %d)" % s.w.count(), bad)
    s.run_for(8.0)
    ok(s.w.count() == 1 and len(s.w.calls) == 1, "confirm() called %d times in 10 s" % s.w.count(), bad)
    dt = s.w.calls[0] - t_loop if s.w.calls else None
    ok(dt is not None and 1.95 <= dt <= 2.3, "confirm() %s s after the main loop started" % dt, bad)
    log = s.ram_log()
    ok(s.u32("bl_confirm_result") == 0 and "confirm() = 0 confirmed" in log, "result: %d" % s.u32("bl_confirm_result"), bad)
    ok(not s.board.wdt.fired and s.wdt_reset_at is None, "watchdog fired in RUN", bad)
    png(s, "fw_home_confirmed.png")
    common(s, bad)
    # a confirm() that fails (-3: flash not ready) is called once too, and the screen shows it; the radio keeps running
    b3, c3 = block(ret=-3)
    s3 = session(b3, c3); s3.run_for(3.0)
    ok(s3.w.count() == 1 and "confirm() = -3 flash not ready" in s3.ram_log(), "-3 case: count %d" % s3.w.count(), bad)
    common(s3, bad)
    return dict(passed=not bad, bad=bad, confirm_after_s=round(dt, 3) if dt else None)


@test
def t_no_low_ram_access():
    """nothing in 0x20000000-0x20004FFF is written, and nothing but the 64-byte service block is read, before confirm()
    has returned; after it the block is unchanged; with r1 = 0 / a bad block confirm() is never called"""
    bad = []
    blk, code = block()
    s = session(blk, code); s.blk = blk
    s.run_for(3.0)
    ok(s.w.returned is not None, "confirm() did not return", bad)
    ok(not s.w.low, "accesses before confirm() returned: %s" % s.w.low[:6], bad)
    ok(s.m.mem(SVB, 64) == blk, "service block changed", bad)
    common(s, bad)
    s0 = session(blk, code, r1=0); s0.run_for(3.0)
    ok(s0.w.count() == 0 and "no service block (r1 = 00000000)" in s0.ram_log(), "r1 = 0: count %d" % s0.w.count(), bad)
    ok("nothing to confirm" in s0.ram_log() and s0.u32("main_loop_running") == 1, "r1 = 0: main loop / log", bad)
    bb = bytearray(blk); bb[30] ^= 1
    sb = session(bytes(bb), code); sb.run_for(3.0)
    ok(sb.w.count() == 0 and "service block invalid" in sb.ram_log(), "bad crc: count %d" % sb.w.count(), bad)
    return dict(passed=not bad, bad=bad)


def crash_run(patch, streak, crumb=None, limit=6.0):
    blk, code = block(attempt=10 + streak, streak=streak)
    s = session(blk, code, boot=False, crumb=crumb)
    # first the start-up as usual; then the main loop's application function is replaced by a fault / a stall
    s.m.uc.mem_write(s.syms["app_poll"], patch)
    s.m.run(until=lambda: s.wdt_reset_at is not None or s.m.t() > limit, chunk=20000, max_seconds=600)
    return s


@test
def t_crash_loop():
    """a start that faults (undefined instruction) or stalls (endless loop) in the main loop before 2 s never calls
    confirm(): the fault path records the fault, goes to the safe state and resets through the watchdog; a stall is reset
    by the watchdog. Three such starts in a row = three unconfirmed starts = the bootloader's menu (its own suite boot-fwm
    proves the menu decision). The next good start shows the previous start's fault and confirms."""
    bad = []; res = []
    crumb = None
    for streak, (kind, patch) in enumerate((("fault", UDF), ("stall", LOOP), ("fault", UDF))):
        s = crash_run(patch, streak)
        t0 = s.u32("main_loop_t0") if s.u32("main_loop_running") else None
        log = s.ram_log()
        res.append(dict(kind=kind, streak=streak, confirm_calls=s.w.count(), reset_at=s.wdt_reset_at, loop=t0 is not None))
        ok(t0 is not None, "%s %d: main loop not reached" % (kind, streak), bad)
        ok(s.w.count() == 0, "%s %d: confirm() called" % (kind, streak), bad)
        ok(s.wdt_reset_at is not None and s.wdt_reset_at < 2.0 + (t0 or 0) / 1000.0 + 1.0, "%s %d: no watchdog reset (%s)" % (kind, streak, s.wdt_reset_at), bad)
        if kind == "fault":
            ok("FAULT undefined instruction" in log and "in step main loop" in log, "%s %d: fault not logged" % (kind, streak), bad)
            ok(s.m.mem(0x209E0000, 4) == b"TUAF", "fault record not written", bad)
            crumb = s.m.mem(0x209E0000, 24)
            ok(not s.board.pwrs_on, "PWRS on after the fault", bad)
        ok(not s.w.low, "%s %d: bootloader area touched: %s" % (kind, streak, s.w.low[:3]), bad)
    # the 4th start (the bootloader's `boot force` or after a reinstall) is good: it shows the fault of the last start
    s = session(crumb=crumb); s.run_for(2.5)
    log = s.ram_log()
    ok("the previous start ended in a fault: undefined instruction" in log and s.w.count() == 1, "good start after the loop: %s" %
       [l for l in log.splitlines() if "fault" in l.lower()], bad)
    run_to_home(s); s.run_for(0.3)
    ok(s.u32("app_home_shown") == 1 and any("radio: last start ended in fault" in l for l in app_log(s)), "the fault message of the start (said on the splash) not in the app log: %s" % app_log(s)[-6:], bad)
    png(s, "fw_home_after_fault.png")
    common(s, bad)
    return dict(passed=not bad, bad=bad, starts=res)


@test
def t_hang():
    """(20261218, the owner's radio stuck in the FT8 screen: audio on, UI / keys / console dead, no reset) the main loop stuck in a
    loop that keeps feeding the watchdog (app_poll replaced by `bl wdt_feed; b .-4`): the hang detector (tick.c hang_tick) takes 8
    PCs the 1 kHz tick interrupted after 30 s without an rtcore_poll pass, writes the fault record (kind 8, main loop hang) and stops
    feeding: watchdog reset; the next start logs the hang with its PCs. Before 30 s: no reset"""
    bad = []; res = {}
    blk, code = block(attempt=10, streak=0)
    s = session(blk, code, boot=False)
    a = s.syms["app_poll"]; f = s.syms["wdt_feed"]
    bl = 0xEB000000 | (((f - (a + 8)) >> 2) & 0xFFFFFF)
    s.m.uc.mem_write(a, struct.pack("<II", bl, 0xEAFFFFFD))
    s.m.run(until=lambda: s.wdt_reset_at is not None or s.m.t() > 25.0, chunk=20000, max_seconds=1200)
    ok(s.wdt_reset_at is None, "reset before 30 s (%s)" % s.wdt_reset_at, bad)
    s.m.run(until=lambda: s.wdt_reset_at is not None or s.m.t() > 40.0, chunk=20000, max_seconds=1200)
    crumb = s.m.mem(0x209E0000, 24)
    kind, pc = struct.unpack_from("<II", crumb, 4)
    pcs = struct.unpack("<8I", s.m.mem(0x209E0040, 32))
    bc = s.syms["boot_confirmed"]                       # (v20: wdt_feed checks the tick and calls boot_confirmed)
    near = [p for p in pcs if a <= p < a + 8 or f <= p < f + 0x100 or bc <= p < bc + 0x40]
    res.update(reset_at=s.wdt_reset_at, kind=kind, pcs=["%08x" % p for p in pcs], app_poll="%08x" % a, wdt_feed="%08x" % f)
    ok(s.wdt_reset_at is not None and 30.0 <= s.wdt_reset_at - s.u32("main_loop_t0") / 1000.0 <= 31.0, "no reset ~30 s after the stall: %s" % s.wdt_reset_at, bad)
    ok(crumb[:4] == b"TUAF" and kind == 8, "hang record: %r kind %d" % (crumb[:4], kind), bad)
    ok(len(near) == 8, "the 8 samples are not in the stuck loop: %s" % res["pcs"], bad)
    s2 = session(crumb=crumb + bytes(40) + s.m.mem(0x209E0040, 32)); s2.run_for(2.5)
    log = s2.ram_log()
    ok("the previous start ended in a fault: main loop hang" in log and "main loop hung for 30 s" in log, "next start's log: %s" % [l for l in log.splitlines() if "fault" in l or "hung" in l], bad)
    return dict(passed=not bad, bad=bad, **res)


@test
def t_irq_stop():
    """(v19, the owner's radio hung in FT8 and the hang detector never fired: the 1 kHz interrupt itself had stopped while the main
    loop went on feeding the watchdog) app_poll replaced by `cpsid i; bx lr`: the main loop keeps running with interrupts masked;
    irq_watch (cycle-counter clock) finds tick_ms frozen for 3 s, records the interrupt state (kind 9, CPSR with the I bit) and stops
    feeding: watchdog reset; the next start logs it"""
    bad = []; res = {}
    blk, code = block(attempt=10, streak=0)
    s = session(blk, code, boot=False)
    a = s.syms["app_poll"]
    s.m.uc.mem_write(a, struct.pack("<II", 0xF10C0080, 0xE12FFF1E))
    s.m.run(until=lambda: s.wdt_reset_at is not None or s.m.t() > 12.0, chunk=20000, max_seconds=1200)
    crumb = s.m.mem(0x209E0000, 24)
    kind = struct.unpack_from("<I", crumb, 4)[0]
    h = struct.unpack("<8I", s.m.mem(0x209E0040, 32))
    res.update(reset_at=s.wdt_reset_at, kind=kind, cpsr="%08x" % h[0])
    t0 = s.u32("main_loop_t0") / 1000.0
    ok(s.wdt_reset_at is not None and 4.9 <= s.wdt_reset_at - t0 <= 6.5, "no reset ~3 s after confirm() (2 s into the loop; the watch is armed then): %s (loop at %.2f)" % (s.wdt_reset_at, t0), bad)
    ok(crumb[:4] == b"TUAF" and kind == 9 and h[0] & 0x80, "record: %r kind %d CPSR %08x (want kind 9, I bit set)" % (crumb[:4], kind, h[0]), bad)
    ok("IRQ STOPPED" in s.ram_log(), "not logged before the reset", bad)
    s2 = session(crumb=crumb + bytes(40) + s.m.mem(0x209E0040, 32)); s2.run_for(2.5)
    log = s2.ram_log()
    ok("the previous start ended in a fault: 1 kHz interrupt stopped" in log and "the 1 kHz interrupt had stopped" in log, "next start's log: %s" % [l for l in log.splitlines() if "fault" in l or "interrupt" in l], bad)
    return dict(passed=not bad, bad=bad, **res)


@test
def t_wdt_starve():
    """(v20, the owner's radio: hung at the FT8 decode start, neither detector fired - a loop with interrupts off feeding the watchdog)
    after confirm() app_poll becomes `cpsid i; loop: bl wdt_feed; b loop`: wdt_feed refuses 3 s after tick_ms stopped (OSTM1), records
    its caller (inside the patched loop) and the return addresses on the stack (kind 10), the watchdog resets; the next start logs it"""
    bad = []; res = {}
    blk, code = block(attempt=10, streak=0)
    s = session(blk, code, boot=False)
    # app_poll: return while bl_confirm_result != 0 (not yet confirmed), then interrupts off and wdt_feed for ever (code written
    # before the start: the emulator does not retranslate code patched while it runs with the MMU on)
    a = s.syms["app_poll"]; f = s.syms["wdt_feed"]
    bl = 0xEB000000 | (((f - (a + 20 + 8)) >> 2) & 0xFFFFFF)
    s.m.uc.mem_write(a, struct.pack("<8I", 0xE59F1014, 0xE5911000, 0xE3510000, 0x112FFF1E, 0xF10C0080, bl, 0xEAFFFFFD, s.syms["bl_confirm_result"]))
    s.m.run(until=lambda: s.w.count() > 0 or s.m.t() > 8.0, chunk=20000, max_seconds=600)
    ok(s.w.count() > 0, "confirm() not called", bad)
    t1 = s.m.t()
    s.m.run(until=lambda: s.wdt_reset_at is not None or s.m.t() > t1 + 10.0, chunk=20000, max_seconds=1200)
    crumb = s.m.mem(0x209E0000, 24)
    kind, pc, cpsr = struct.unpack_from("<III", crumb, 4)
    res.update(after_s=None if s.wdt_reset_at is None else round(s.wdt_reset_at - t1, 2), kind=kind, pc="%08x" % pc, cpsr="%08x" % cpsr, app_poll="%08x" % a)
    ok(s.wdt_reset_at is not None and 2.9 <= s.wdt_reset_at - t1 <= 4.0, "no reset ~3 s after the stall: %s" % res["after_s"], bad)
    ok(crumb[:4] == b"TUAF" and kind == 10 and a + 20 <= pc <= a + 28 and cpsr & 0x80, "record: %r kind %d caller %08x CPSR %08x (want kind 10, caller in app_poll, I bit)" % (crumb[:4], kind, pc, cpsr), bad)
    s2 = session(crumb=crumb + bytes(40) + s.m.mem(0x209E0040, 32)); s2.run_for(2.5)
    log = s2.ram_log()
    ok("watchdog fed while the 1 kHz interrupt stood still: from %08x" % pc in log, "next start's log: %s" % [l for l in log.splitlines() if "fault" in l or "watchdog fed" in l], bad)
    return dict(passed=not bad, bad=bad, **res)


@test
def t_late_feed():
    """(v21) a loop that never feeds the watchdog (app_poll = `b .`): 80 ms after the last feed the 1 kHz tick takes 8 PCs (all in
    the loop) and writes the record (kind 11) before the watchdog resets at ~126 ms; the next start logs it with the PCs"""
    bad = []; res = {}
    blk, code = block(attempt=10, streak=0)
    s = session(blk, code, boot=False)
    a = s.syms["app_poll"]
    s.m.uc.mem_write(a, struct.pack("<I", 0xEAFFFFFE))
    s.m.run(until=lambda: s.wdt_reset_at is not None or s.m.t() > 6.0, chunk=20000, max_seconds=600)
    crumb = s.m.mem(0x209E0000, 24)
    kind, pc, gap = struct.unpack_from("<III", crumb, 4)
    pcs = struct.unpack("<8I", s.m.mem(0x209E0040, 32))
    res.update(reset_at=s.wdt_reset_at, kind=kind, gap=gap, pcs=["%08x" % p for p in pcs], app_poll="%08x" % a)
    ok(s.wdt_reset_at is not None, "no watchdog reset", bad)
    ok(crumb[:4] == b"TUAF" and kind == 11 and 80 <= gap <= 120 and all(p == a for p in pcs), "record: %r kind %d gap %d PCs %s (want kind 11, all at app_poll)" % (crumb[:4], kind, gap, res["pcs"]), bad)
    s2 = session(crumb=crumb + bytes(40) + s.m.mem(0x209E0040, 32)); s2.run_for(2.5)
    log = s2.ram_log()
    ok("no watchdog feed for %u ms before the reset" % gap in log and ("%08x" % a) in log, "next start's log: %s" % [l for l in log.splitlines() if "fault" in l or "watchdog" in l], bad)
    return dict(passed=not bad, bad=bad, **res)


BXLR = struct.pack("<I", 0xE12FFF1E)
def stub_return(s, name):
    """make the image's function `name` return at once: ARM bx lr, or Thumb bx lr for a Thumb-2 function (an odd address in syms,
    fw.thumb: 20261226 app/radio.c joined THUMB_SRCS - the ARM word written at the odd address broke rad_ui_start)"""
    a = s.syms[name]
    s.m.uc.mem_write(a & ~1, struct.pack("<H", 0x4770) if a & 1 else BXLR)

@test
def t_splash_timeout():
    """owner 2026-12-15: the splash stays until the receiver is up, but the operator is never stuck on it - a receiver start that
    never answers (here: the application's rad_ui_start made an immediate return, so RX_START is never sent) leaves the splash
    after 20 s of main-loop life: the home screen with "receiver not running after 20 s"; the splash before that, the confirm
    as usual. The failed start (an answer) is t_handover's case."""
    bad = []; res = {}
    s = session()
    stub_return(s, "rad_ui_start")
    s.run_for(19.5)
    sig = splash_sig(s)
    ok(s.w.count() == 1 and s.u32("app_home_shown") == 0 and is_splash(sig), "main loop + 19.5 s: confirm %d, home shown %d, pixels %s" % (s.w.count(), s.u32("app_home_shown"), sig), bad)
    dt = run_to_home(s, limit=5.0) + 19.5
    msg = s.m.mem(s.syms["rad_msg"], 41).split(b"\0")[0].decode(errors="replace")
    res.update(home_after_s=round(dt, 2), home_ms=s.u32("app_home_ms"), msg=msg)
    ok(s.u32("app_home_shown") == 1 and s.u32("app_home_why") == 3 and 19.9 <= dt <= 20.6 and 20000 <= s.u32("app_home_ms") <= 20100, "timeout: home shown %d why %d after %.2f s (%d ms)" % (s.u32("app_home_shown"), s.u32("app_home_why"), dt, s.u32("app_home_ms")), bad)
    ok(msg == "receiver not running after 20 s" and any("app: home screen shown, receiver start timed out" in l for l in app_log(s)), "message %r, app log %s" % (msg, app_log(s)[-3:]), bad)
    s.run_for(0.5)
    row0 = s.m.mem(s.syms["rad_text"], 41).split(b"\0")[0].decode(errors="replace")
    ok(row0.startswith("RADIO off") and not is_splash(splash_sig(s)), "home screen on the panel: row 0 %r" % row0, bad)
    png(s, "fw_home_rx_timeout.png")
    common(s, bad)
    return dict(passed=not bad, bad=bad, res=res)


class Ds:
    """deep-standby control registers 0xFCFF1800.. as plain storage (as emu/diag/test_m_power.py)"""
    DSFR = 0xFCFF1808
    def __init__(self, dsfr=0): self.r = {self.DSFR: dsfr}; self.log = []
    def read(self, a, size): return self.r.get(a, 0)
    def write(self, a, size, v): self.r[a] = v; self.log.append((a, v))


@test
def t_charge_only():
    """woken by DC (DSFR 0008), not by the key: the charge-only start (20261225: charging while off, emu/fw/test_fw_power.py
    wake_*); nothing else starts (no SD, no home screen, no receiver), the display dark; DSFR flags cleared; the start is still
    confirmed after 2 s. This rig cannot charge (BTSENC 0 against BTVIN 890: hold `sense`), so the radio goes back to deep standby,
    the charger inhibited, POWER the only wake source (DC and USB are present). A wake by the key (0400) is a normal start."""
    bad = []; res = {}
    ds = Ds(0x0008)
    s = session(extra=lambda s_: s_.board.add(0xFCFF1800, 0xFCFF1812, ds))
    log = s.ram_log()
    ok("charge-only start" in log and "woken by DC" in log, "no charge-only start: %s" % log[-400:], bad)
    ok("sd:" not in log and "home screen" not in log, "something else started: %s" % [l for l in log.splitlines() if "sd:" in l or "home" in l], bad)
    ok((Ds.DSFR, 0) in ds.log, "DSFR flags not cleared: %s" % ds.log, bad)
    s.run_for(2.5)
    ok(s.w.count() == 1, "charge-only start not confirmed (count %d)" % s.w.count(), bad)
    ok(s.board.sub.backlight == 0 and s.u32("hmi_lcd_ok") == 0 and not s.board.pwrs_on, "charge-only: display not dark (backlight %s)" % s.board.sub.backlight, bad)
    s.m.run(until=lambda: s.board.cpg.r.get(0xFCFE0020, 0) & 0xC0 == 0xC0 or s.m.t() > 12.0, chunk=20000, max_seconds=600)
    ok(s.board.cpg.r.get(0xFCFE0020, 0) & 0xC0 == 0xC0 and ds.r.get(0xFCFF1804) == 0x0400, "cannot charge: no deep standby (DSSSR %s)" % ds.r.get(0xFCFF1804), bad)
    ok("power: charging while off ends (cannot charge: sense)" in s.ram_log(), "log: %s" % s.ram_log()[-400:], bad)
    ok(s.wdt_reset_at is None, "restarted", bad)
    common(s, bad)
    dk = Ds(0x0400)
    k = session(extra=lambda s_: s_.board.add(0xFCFF1800, 0xFCFF1812, dk))
    ok("charge-only" not in k.ram_log() and "main loop: running, splash until the receiver runs" in k.ram_log(), "key wake is not a normal start", bad)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_no_sd_defaults():
    """no card in the slot: "sd: no card", built-in defaults, confirm after 2 s, home screen (after the RX start) - the card is
    never needed"""
    bad = []
    s = session(card=None)
    log = s.ram_log()
    ok("sd: no card in the slot" in log and "built-in defaults" in log and "main loop: running, splash until the receiver runs" in log, "log: %s" % log[-500:], bad)
    s.run_for(2.5)
    ok(s.w.count() == 1, "not confirmed without a card (count %d)" % s.w.count(), bad)
    run_to_home(s); s.run_for(0.3)
    ok(s.u32("app_home_shown") == 1, "no home screen without a card", bad)
    png(s, "fw_home_no_sd.png")
    common(s, bad)
    return dict(passed=not bad, bad=bad)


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
        print("%s fw-boot/%-22s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:1500]))
        sys.stdout.flush()
    print("TOTAL fw-boot: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
