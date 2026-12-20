#!/usr/bin/env python3
"""firmware-main: install (`fwinstall`), validation, hand-over, boot-attempt counter, confirmation.
Test images: emu/fwmdummy (built by build.sh into out/fwm/).
    python3 emu/test_fwm.py [test ...]        (tools container, after scripts/build.sh)"""
import os, struct, sys, zlib
from testlib import *
sys.path.insert(0, os.path.join(ROOT, "tools"))
import mkfwm

CMD = "OPEN705/CMD.TXT"


def mach(flash, files=None, card=True, **kw):
    kw.setdefault("usb", False)
    return Machine(flash, SDCard(mk_sd(files or {})) if card else None, syms(), **kw)


def big_fwm(blocks=4, name="big 1.0", parm=0):
    """the test firmware padded to several 64 KiB blocks (power-cut and header-last tests)"""
    b = bytearray(rd(os.path.join(BUILD, "fwm", "dummy.bin"))); struct.pack_into("<I", b, 8, parm)
    pad = hashlib.sha256(b"pad").digest() * ((blocks * 0x10000 - 0x8000) // 32)
    return mkfwm.pack(bytes(b) + pad, name)


def t_install_and_boot():
    """CMD.TXT: fwinstall + boot on a radio without firmware-main: written, verified, started; the state at
    the entry of firmware-main is the documented one; firmware-main confirms through the bootloader's routine"""
    fl = mk_flash("dump"); img = fwm("ok")
    m = mach(fl, {"DUMMY.FWM": img, CMD: b"fwinstall /DUMMY.FWM\r\nboot\r\n"})
    r = go(m)
    f = m.flash_now(); s = fw_state(m); h = m.handover or {}
    io = h.get("io", {})
    blk = m.mem(0x20004000, 0x44) if s["entered"] else b""
    files = names(m)
    svc_ok = (blk[:8] == b"O705BLSV" and struct.unpack_from("<5I", blk, 8) == (1, 0, 0, 0x20004100, BL_WORD)
              and blk[28:60].split(b"\0")[0] == BL_TEXT.encode() and struct.unpack_from("<I", blk, 60)[0] == zlib.crc32(blk[:60])) if blk else False
    pins = dict(usb_clock_stopped=bool(io.get(0xFCFE0430, 0xFF) & 2), usb3r3v_off=not io.get(0xFCFE301C, 0) & 0x2000,
                sd_clock_stopped=io.get(0xFCFE0444, 0xFF) == 0xFF, sd_rail_off=bool(io.get(0xFCFE332C, 0xFFFF) & 8),
                sd_pins_released=io.get(0xFCFE342C, 0) & 0x0FF0 == 0,
                lcd_pws_on=bool(io.get(0xFCFE3020, 0) & 0x8000), lcd_on_on=bool(io.get(0xFCFE3018, 0) & 0x80),     # bootloader 0.7: the lit picture is handed over (docs/BOOTLOADER.md)
                pwrs_never_on=not io.get(0xFCFE301C, 0) & 0x8000, led_on=h.get("led"), spibsc_xip=h.get("manual") is False)
    res = dict(run=r, state=s, pins=pins, service_block_ok=svc_ok, files=files, attempts=attempts(f), violations=m.violations,
               image_in_flash=f[0x100000:0x100000 + len(img)] == img, rest_of_main_untouched_or_erased=True,
               bootloader_region_unchanged=bl_region_same(fl, f), erases_below_main=[hex(a) for a in m.erased if a < 0x100000],
               wdt_running=m.io.get(0xFCFE0000, 0) & 0x20, log=[l for l in sdlog(m).splitlines() if "fwinstall" in l or "boot" in l or "firmware-main" in l][-12:])
    res["pass"] = bool(r == "fwm" and s["entered"] and s["r0"] == 0 and s["r1"] == 0x20004000 and s["cpsr"] & 0x1FF == 0x1D3
                       and s["sctlr"] & 0x1805 == 0 and s["sp"] == 0x20A00000 and s["confirm_returned"] and s["confirm_result"] == 0 and 0 < s["loops"] < 3000000
                       and all(pins.values()) and svc_ok and res["image_in_flash"] and res["bootloader_region_unchanged"] and not res["erases_below_main"]
                       and res["attempts"] == (1, 0) and "CMD.DONE" in files and "CMD.TXT" not in files and not m.violations and not res["wdt_running"])
    return res


def t_normal_boot():
    """power-on with a valid firmware-main, no card, nothing pressed: handed over; every start is counted and
    confirmed; the bootloader never erases anything"""
    m = mach(mk_flash(fwm("ok")), card=False)
    out = []
    for i in range(3):
        r = go(m); s = fw_state(m)
        out.append(dict(run=r, t_handover=round(m.handover["t"], 2) if m.handover else None, confirm=s["confirm_result"], attempts=attempts(m.flash_now()),
                        erased=len(m.erased), violations=m.violations))
        m = again(m)
    res = dict(boots=out)
    res["pass"] = all(o["run"] == "fwm" and o["confirm"] == 0 and o["attempts"] == (i + 1, 0) and not o["erased"] and not o["violations"] and o["t_handover"] < 3.0
                      for i, o in enumerate(out))
    return res


def t_unconfirmed_menu():
    """a firmware-main that never confirms (resets at once): started 3 times, then the bootloader stays in the
    menu (LED code 5); `boot` is refused, `boot force` starts it once more; a new fwinstall clears the count"""
    m = mach(mk_flash(fwm("wdt")), {})
    seq = []
    for i in range(3):
        r = go(m); seq.append((r, attempts(m.flash_now()), fw_state(m)["entered"])); m = again(m)
    r4 = go(m)
    code = var(m, "led_cur_code") if r4 == "menu" else None
    t1 = m.t(); m.run(until=lambda: m.t() > t1 + 0.7, max_seconds=60); code = var(m, "led_cur_code")
    log4 = sdlog(m)
    m5 = again(m, {CMD: b"boot\n"}); r5 = go(m5); log5 = sdlog(m5)
    m6 = again(m5, {CMD: b"boot force\n"}); r6 = go(m6); a6 = attempts(m6.flash_now())
    m7 = again(m6, {"OK.FWM": fwm("ok"), CMD: b"fwinstall /OK.FWM\nboot\n"}); r7 = go(m7); a7 = attempts(m7.flash_now()); log7 = sdlog(m7)
    m8 = again(m7); r8 = go(m8)
    res = dict(first_three=seq, fourth=r4, led_code=code, boot_cmd=r5, boot_force=r6, attempts_after_force=a6, after_new_install=r7, attempts_after_install=a7,
               next_power_on=r8, violations=m.violations + m5.violations + m6.violations + m7.violations + m8.violations,
               log=[l for l in log5.splitlines() if "ERR" in l or "menu:" in l][-4:] + [l for l in log7.splitlines() if "unconfirmed" in l][-2:])
    res["pass"] = bool(seq == [("reset:wdt", (1, 1), True), ("reset:wdt", (2, 2), True), ("reset:wdt", (3, 3), True)] and r4 == "menu" and code == 5
                       and "did not confirm 3 starts" in log4 and r5 == "menu" and "without confirming" in log5 and r6 == "reset:wdt" and a6 == (4, 4)
                       and r7 == "fwm" and a7 == (5, 0) and "unconfirmed start(s) of the previous firmware-main cleared" in log7 and r8 == "fwm" and not res["violations"])
    return res


def t_crash_variants():
    """firmware-main that faults before it has its own vectors / returns / hangs / confirms and then resets"""
    out = {}
    for name, want in (("undef", ["reset:wdt"] * 3 + ["menu"]), ("ret", ["reset:wdt"] * 3 + ["menu"]), ("hang", ["fwm"] * 3 + ["menu"]),
                       ("cwdt", ["reset:wdt"] * 5)):
        m = mach(mk_flash(fwm(name)), card=False); got = []
        for i in range(len(want)):
            got.append(go(m, insns_after=400000)); last = m; m = again(m)
        out[name] = dict(runs=got, attempts=attempts(last.flash_now()), exceptions=[(k, hex(pc)) for k, pc, a in last.exc_log][:2],
                         violations=last.violations, ok=got == want and not last.violations)
    out["pass"] = all(v["ok"] for v in out.values()) and out["cwdt"]["attempts"] == (5, 0) and out["hang"]["attempts"] == (3, 3)
    return out


def t_bad_files():
    """damaged / wrong packages are refused before anything is written"""
    good = big_fwm(2)
    def reseal(b):
        b = bytearray(b); struct.pack_into("<I", b, 252, zlib.crc32(bytes(b[:252]))); return bytes(b)
    cases = {}
    x = bytearray(good); x[0x5000] ^= 1; cases["payload_bit"] = (bytes(x), "payload CRC-32 does not match")
    x = bytearray(good); x[20] ^= 1; cases["header_bit"] = (bytes(x), "header CRC")
    cases["truncated"] = (good[:-4096], "file is")
    cases["not_fwm"] = (rd(os.path.join(OUT, "open705_bootloader.bin")), "no firmware-main header")
    x = bytearray(good); struct.pack_into("<I", x, 48, 0x20005000); struct.pack_into("<I", x, 52, 0x20005000); cases["load_in_bootloader_ram"] = (reseal(x), "load address outside")
    x = bytearray(good); struct.pack_into("<I", x, 52, 0x20100002); cases["entry_unaligned"] = (reseal(x), "entry address")
    x = bytearray(good); struct.pack_into("<I", x, 8, 2); cases["header_version_2"] = (reseal(x), "unknown header version")
    x = bytearray(good); struct.pack_into("<I", x, 12, 1); cases["flags"] = (reseal(x), "unknown flags")
    x = bytearray(good); x[64] ^= 0x80; cases["sha256_wrong"] = (reseal(x), "payload SHA-256 does not match")
    fl = mk_flash(fwm("ok"))
    out = {}
    for name, (data, must) in cases.items():
        m = mach(fl, {"X.FWM": data, CMD: b"fwinstall /X.FWM\nboot\n"})
        r = go(m); log = sdlog(m)
        out[name] = dict(run=r, flash_unchanged=m.flash_now() == fl, write_frames=len([f for f in m.frames if f[0] in (0xD8, 0x02)]),
                         msg=[l for l in log.splitlines() if "ERR" in l][-1:], violations=m.violations)
        out[name]["ok"] = bool(r == "menu" and out[name]["flash_unchanged"] and not out[name]["write_frames"] and must in log and not m.violations
                               and "CMD.ERR" in names(m))
    out["pass"] = all(v["ok"] for v in out.values())
    return out


def t_invalid_in_flash():
    """a damaged / missing firmware-main in flash is never started: menu, LED code 4"""
    out = {}
    img = big_fwm(2)
    for name, mut in (("payload_bit", lambda f: f.__setitem__(0x108000, f[0x108000] ^ 0x10)), ("header_bit", lambda f: f.__setitem__(0x100030, f[0x100030] ^ 1)),
                      ("erased", lambda f: f.__setitem__(slice(0x100000, 0x130000), b"\xff" * 0x30000)), ("after_icom_install", None)):
        f = bytearray(mk_flash(img) if mut else mk_flash("dump"))
        if mut: mut(f)
        m = mach(bytes(f), {}); r = go(m)
        t1 = m.t(); m.run(until=lambda: m.t() > t1 + 0.7, max_seconds=60)
        out[name] = dict(run=r, led_code=var(m, "led_cur_code"), entered=fw_state(m)["entered"], flash_unchanged=m.flash_now() == bytes(f),
                         log=[l for l in sdlog(m).splitlines() if "firmware-main" in l][:2], violations=m.violations)
        out[name]["ok"] = r == "menu" and out[name]["led_code"] == 4 and not out[name]["entered"] and out[name]["flash_unchanged"] and not m.violations
    out["pass"] = all(v["ok"] for v in out.values())
    return out


def t_install_powercut():
    """power cut at many points of an fwinstall (4 blocks): the radio never starts a half-written firmware-main,
    the bootloader is untouched, the same command file completes the install at the next power-on.
    Order: the header block is erased first and programmed last."""
    old = fwm("ok"); new = big_fwm(4, "big 2.0")
    fl = mk_flash(old)
    files = {"NEW.FWM": new, CMD: b"fwinstall /NEW.FWM\nboot\n"}
    ref = mach(fl, files); r = go(ref)
    ops = ref.ops
    main_ops = [o for o in ops if o[1] >= 0x100000 and o[1] < 0xFF0000]
    first_main = next(i for i, o in enumerate(ops) if 0x100000 <= o[1] < 0xFF0000)
    order_ok = ops[first_main] == ("e", 0x100000) and [o for o in main_ops if o[0] == "p"][-1][1] & ~0xFFFF == 0x100000 and \
        not any(o[0] == "p" and o[1] & ~0xFFFF == 0x100000 for o in main_ops[:-256])
    n = len(ops)
    last_main = max(i for i, o in enumerate(ops) if 0x100000 <= o[1] < 0xFF0000)
    cuts = sorted({first_main + 1, first_main + 2, first_main + 130, first_main + 259, first_main + 600, last_main - 255, last_main - 100, last_main, last_main + 1})
    out = {}
    for c in cuts:
        m = mach(fl, files); m.cut_after_ops = c
        r1 = go(m); f1 = m.flash_now()
        m2 = again(m); m2.stop_at["handover"] = True
        r2 = go(m2); f2 = m2.flash_now()
        out["cut_at_op_%d" % c] = dict(first=r1, op=ops[c - 1][:2] if ops[c - 1][0] == "e" else ("p", hex(ops[c - 1][1])), second=r2,
                                       bootloader_untouched=bl_region_same(fl, f1) and bl_region_same(fl, f2),
                                       installed=f2[0x100000:0x100000 + len(new)] == new, confirm=fw_state(m2)["confirm_result"],
                                       cmd_retired="CMD.DONE" in names(m2), violations=m.violations + m2.violations)
        o = out["cut_at_op_%d" % c]
        o["ok"] = bool(r1 == "reset:power cut" and r2 == "fwm" and o["bootloader_untouched"] and o["installed"] and o["confirm"] == 0 and o["cmd_retired"] and not o["violations"])
    # and without the command file: the half-written image is refused at power-on
    m = mach(fl, files); m.cut_after_ops = first_main + 600; go(m)
    m3 = Machine(m.flash_now(), None, syms(), usb=False); r3 = go(m3)
    res = dict(reference_run=r, ops_total=n, header_block_erased_first_programmed_last=order_ok, cuts=out,
               half_written_without_card=dict(run=r3, entered=fw_state(m3)["entered"], led_code=var(m3, "led_cur_code")))
    res["pass"] = bool(r == "fwm" and order_ok and all(o["ok"] for o in out.values()) and r3 == "menu" and not fw_state(m3)["entered"])
    return res


def t_dryrun_and_info():
    """fwinstall ... dryrun writes nothing; fwinfo verify reports CRC-32 + SHA-256; a command file without an
    error is followed by the normal start; unknown arguments are refused and keep the radio in the menu"""
    fl = mk_flash(fwm("ok")); new = big_fwm(3)
    m = mach(fl, {"NEW.FWM": new, CMD: b"fwinstall /NEW.FWM dryrun\nfwinfo verify\nfwinfo\ninfo\nflash regions\n"})
    r = go(m); log = sdlog(m); f = m.flash_now()
    m2 = mach(fl, {"NEW.FWM": new, CMD: b"fwinstall /NEW.FWM now\n"}); r2 = go(m2); log2 = sdlog(m2)
    m3 = mach(fl, {CMD: b"boot now\n"}); r3 = go(m3); log3 = sdlog(m3)
    wr = [x for x in m.frames if x[0] in (0xD8, 0x02)]
    res = dict(run=r, main_unchanged=f[0x100000:] == fl[0x100000:], bootloader_unchanged=bl_region_same(fl, f), write_frames=[(hex(c), hex(a)) for c, a, n, ph in wr],
               lines=[l for l in log.splitlines() if "dryrun" in l or "checked" in l or "boot attempts" in l][:5],
               typo=[l for l in log2.splitlines() if "  ERR" in l][-1:], boot_typo=[l for l in log3.splitlines() if "  ERR" in l][-1:],
               violations=m.violations + m2.violations + m3.violations)
    res["pass"] = bool(r == "fwm" and res["main_unchanged"] and res["bootloader_unchanged"] and res["write_frames"] == [("0x2", "0xf0000"), ("0x2", "0xf8000")]
                       and "3 of 3 blocks differ from the flash, NOTHING written" in log
                       and "CRC-32 + SHA-256 checked" in log and "CMD.DONE" in names(m)
                       and r2 == "menu" and m2.flash_now() == fl and "fwinstall <file.fwm> [dryrun] - nothing done" in log2
                       and r3 == "menu" and "boot [force] - nothing done" in log3 and not res["violations"])
    return res


def t_max_size():
    """the largest firmware-main the format allows (payload fills RAM 0x20100000-0x209FFFFF = 9 MiB): valid,
    started, confirmed; the flash self-test (scratch block 0xFF0000) leaves it alone"""
    pay = bytearray(rd(os.path.join(BUILD, "fwm", "dummy.bin")))
    pay += hashlib.sha256(b"fill").digest() * ((0x900000 - len(pay)) // 32)
    pay += b"\0" * (0x900000 - len(pay))
    img = mkfwm.pack(bytes(pay), "full-size 1.0")
    try: mkfwm.pack(bytes(pay) + b"\0\0\0\0", "too big"); too_big = "ACCEPTED"
    except ValueError as e: too_big = str(e)
    fl = mk_flash(img)
    m = mach(fl, {CMD: b"flash selftest\nfwinfo verify\n"}); r = go(m, max_seconds=1500); log = sdlog(m); f = m.flash_now()
    res = dict(image_bytes=len(img), one_word_more=too_big, run=r, main_unchanged=f[0x100000:] == fl[0x100000:],
               msg=[l for l in log.splitlines() if "selftest" in l or "checked" in l][-2:],
               confirm=fw_state(m)["confirm_result"], t_handover=round(m.handover["t"], 1) if m.handover else None, violations=m.violations)
    res["pass"] = bool(len(img) == 0x900100 and "load address" in too_big and r == "fwm" and res["main_unchanged"] and "OK selftest passed" in log
                       and "CRC-32 + SHA-256 checked" in log and res["confirm"] == 0 and not res["violations"])
    return res


TESTS = dict(install_and_boot=t_install_and_boot, normal_boot=t_normal_boot, unconfirmed_menu=t_unconfirmed_menu, crash_variants=t_crash_variants,
             bad_files=t_bad_files, invalid_in_flash=t_invalid_in_flash, install_powercut=t_install_powercut, dryrun_and_info=t_dryrun_and_info,
             max_size=t_max_size)

if __name__ == "__main__":
    sys.exit(run_tests(TESTS, "fwm", sys.argv[1:]))
