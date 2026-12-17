#!/usr/bin/env python3
"""Restore ICOM (original ICOM .dat -> the flash state ICOM's own updater leaves) and \\recovery.dat.
    python3 emu/test_restore.py [test ...]        (tools container, after scripts/build.sh)
Power cuts: one complete restore is recorded command by command (every block erase / page program);
the flash content at any cut point is rebuilt from that list (the cut command itself half done) and
  - classified by what is in the flash (which code would start, and is what it starts complete),
  - at sampled points really started from the reset vector in the emulator to confirm the classification,
  - at three points the cut is injected into a live run and the restore is repeated from the card."""
import hashlib, os, struct, sys, time
from testlib import *
from icom_rza1_decode import lzss_decompress
import svcemu
sys.path.insert(0, os.path.join(ROOT, "tools"))
import mkbl

CMD = "OPEN705/CMD.TXT"
DAT = os.path.join(IN, "705E140.dat")
held = lambda secs: (lambda t: 0 if t < secs else 1)
_m = {}


def stock_main():
    if "main" not in _m:
        body = dat_body(DAT); csz, osz = struct.unpack_from("<II", body, 0x10000)
        _m["main"] = lzss_decompress(body[0x10008:], osz)[0]
    return _m["main"]


def radio(main=None):
    """bootloader + (optionally) a firmware-main, the rest of the flash as the owner's dump has it"""
    f = bytearray(mk_flash("dump"))
    if main: f[0x100000:0x100000 + len(main)] = main
    return bytes(f)


def mach(flash, files=None, card=True, **kw):
    kw.setdefault("usb", False)
    m = Machine(flash, SDCard(mk_sd(files or {}, size_mb=96)) if card else None, syms(), **kw)
    return m


def what_starts(flash, max_seconds=900):
    """power-on with this flash content (no card): what runs?"""
    m = Machine(flash, None, syms(), usb=False, wrcsr=0xDF)
    m.stop_at["app"] = True
    r = m.run(max_seconds=max_seconds)
    if m.phase != "svc": return "NOTHING (%s%s)" % (r, "; " + m.violations[0][:60] if m.violations else "")
    main = stock_main()
    if m.mem(0x20005000, len(main)) == main: return "ICOM firmware 1.40"
    body = rd(os.path.join(BUILD, "svc.bin"))
    if m.mem(0x20005000, 0x8000) == body[:0x8000]:
        m.stop_at["app"] = False
        r2 = go(m)
        return "open705 bootloader -> %s" % r2
    return "UNKNOWN IMAGE"


def classify(f):
    """from the flash content alone: which code starts at power-on and is what it starts complete?"""
    bl = bl_image(); body = dat_body(DAT)
    if f[:0x10000] == bl[:0x10000]:
        return "open705" if f[0x10000:0xF0000] == bl[0x10000:0xF0000] else "BRICK (our start code, body damaged)"
    if f[:0x10000] == body[:0x10000]:
        if f[0xBF0000:0xBF0010] == TAG:
            return "icom-B" if f[0x600000:0xBF0000] == body[0x10000:0x600000] else "BRICK (ICOM stage, slot B incomplete)"
        return "icom-A" if f[0x10000:0x600000] == body[0x10000:0x600000] else "BRICK (ICOM stage, slot A incomplete)"
    return "BRICK (block 0 incomplete)"


def apply(f, op, torn=False):
    if op[0] == "e": f[op[1]:op[1] + (0x8000 if torn else 0x10000)] = b"\xff" * (0x8000 if torn else 0x10000)
    else:
        d = op[2][:len(op[2]) // 2] if torn else op[2]
        for i, b in enumerate(d): f[op[1] + i] &= b


def t_dryrun():
    """restoreicom ... dryrun / recovery dryrun: file fully verified, flash compared, nothing written"""
    fl = radio(fwm("ok"))
    raw = rd(DAT)
    m = mach(fl, {"705E140.dat": raw, "recovery.dat": raw, CMD: b"restoreicom /705E140.dat dryrun\nrecovery dryrun\n"})
    r = go(m, max_seconds=1800); log = sdlog(m); f = m.flash_now()
    res = dict(run=r, main_unchanged=f[0x100000:] == fl[0x100000:], bootloader_unchanged=bl_region_same(fl, f),
               write_frames=[(hex(c), hex(a)) for c, a, n, ph in m.frames if c in (0xD8, 0x02)],
               lines=[l.split("] ", 1)[1] for l in log.splitlines() if "differ" in l or "dryrun" in l or "icom:" in l][:14], files=names(m, "/"),
               violations=m.violations)
    res["pass"] = bool(r == "fwm" and res["main_unchanged"] and res["bootloader_unchanged"] and res["write_frames"] == [("0x2", "0xf0000"), ("0x2", "0xf8000")]
                       and log.count("blocks would be written, NOTHING written") == 2 and "model key matches this radio" in log and "known official file" in log
                       and "recovery.dat" in [x.lower() for x in res["files"]] and not m.violations)
    return res


def t_bad_files():
    """files that must be refused before the first write: damaged container, other model, our own install .dat
    (no ICOM boot stage), a firmware-main package, a truncated file; and the missing / wrong confirmation"""
    fl = radio(fwm("ok")); raw = rd(DAT)
    body, start, da, key, iv = mkbl.dat_decode(raw)
    cases = {}
    x = bytearray(raw); x[0x300000] ^= 1; cases["bit_error"] = (bytes(x), "container MD5 mismatch")
    cases["truncated"] = (raw[:da + 8], "not an IC-705 firmware container")        # cut inside the MD5-protected container
    cases["open705_install_dat"] = (rd(os.path.join(OUT, "open705_install.dat")), "does not carry the tag of ICOM's A/B stage")
    cases["fwm_package"] = (fwm("ok") + bytes(0x10000), "not an IC-705 firmware container")
    # another model: one byte of the model key inside the main image changed, container re-sealed
    head0 = lzss_decompress(body[0x10008:], 0x80)[0]
    for k in range(0x08, 0x90):
        b2 = bytearray(body); b2[0x10008 + k] ^= 0x01
        h2 = lzss_decompress(bytes(b2[0x10008:0x10008 + 0x400]), 0x80)[0]
        if h2[:0x40] == head0[:0x40] and h2[0x40:0x50] != head0[0x40:0x50] and h2[0x50:] == head0[0x50:]: break
    else: raise RuntimeError("no stream byte found that changes only the model key")
    dom = mkbl.autokey_encode(bytes(b2), start, key, iv)
    cases["other_model"] = (raw[:start] + dom + hashlib.md5(dom).digest() + raw[da + 16:], "for another radio model")
    out = {}
    for name, (data, must) in cases.items():
        m = mach(fl, {"X.DAT": data, CMD: b"restoreicom /X.DAT YES-RESTORE-ICOM\n"}); m.allow_bl = True
        r = go(m, max_seconds=1800); log = sdlog(m)
        out[name] = dict(run=r, flash_unchanged=m.flash_now() == fl, writes=len([1 for c, a, n, ph in m.frames if c in (0xD8, 0x02)]),
                         msg=[l.split("] ", 1)[1] for l in log.splitlines() if "  ERR" in l][-1:], violations=m.violations)
        out[name]["ok"] = bool(r == "menu" and out[name]["flash_unchanged"] and not out[name]["writes"] and must in log and not m.violations)
    for name, cmd, must in (("no_token", "restoreicom /705E140.dat\n", "REPLACES this bootloader"), ("recovery_without_token", "recovery\n", "Use menu item 3 (Restore ICOM) or `recovery YES-RESTORE-ICOM` - nothing done"),
                            ("no_file", "restoreicom /NOPE.DAT YES-RESTORE-ICOM\n", "cannot open")):
        m = mach(fl, {"705E140.dat": raw, "recovery.dat": raw, CMD: cmd.encode()}); m.allow_bl = True
        r = go(m, max_seconds=1800); log = sdlog(m)
        out[name] = dict(run=r, flash_unchanged=m.flash_now() == fl, msg=[l.split("] ", 1)[1] for l in log.splitlines() if "  ERR" in l][-1:], violations=m.violations)
        out[name]["ok"] = bool(r == "menu" and out[name]["flash_unchanged"] and must in log and not m.violations)
    out["pass"] = all(v["ok"] for v in out.values())
    return out


def restore_ref():
    """one complete Restore ICOM (recovery.dat + command file), recorded"""
    if "ref" not in _m:
        fl = radio(fwm("ok"))
        m = mach(fl, {"recovery.dat": rd(DAT), CMD: b"recovery YES-RESTORE-ICOM\n"}); m.allow_bl = True
        t0 = time.time(); r = m.run(until=in_menu(m), max_seconds=3600)
        _m["ref"] = (fl, m, r, round(time.time() - t0))
    return _m["ref"]


def t_restore():
    """the real thing: the whole 16 MiB flash equals the state ICOM's updater leaves; recovery.dat is renamed;
    the radio then starts ICOM's firmware from the reset vector"""
    fl, m, r, secs = restore_ref()
    f = m.flash_now(); want = icom_end_state(); log = sdlog(m)
    diff = [hex(a) for a in range(0, 0x1000000, 0x10000) if f[a:a + 0x10000] != want[a:a + 0x10000]]
    ops = m.ops
    i0 = next(i for i, o in enumerate(ops) if o[1] < 0x10000)                 # first command that touches block 0
    before0 = sorted({o[1] & ~0xFFFF for o in ops[:i0] if o[1] < 0x100000})
    i7 = next(i for i, o in enumerate(ops) if 0x10000 <= o[1] < 0x100000)     # first command in 0x010000-0x0FFFFF
    blk0_done = max(i for i, o in enumerate(ops) if o[1] < 0x10000)
    res = dict(run=r, host_seconds=secs, virtual_seconds=round(m.t()), flash_equals_icom_end_state=f == want, blocks_differing=diff[:8],
               sha256=sha(f), commands=dict(total=len(ops), erases=len([o for o in ops if o[0] == "e"]), programs=len([o for o in ops if o[0] == "p"])),
               bootloader_region_untouched_before_block0=before0 == [], block0_written_before_the_rest_of_the_region=blk0_done < i7,
               block0_commands=blk0_done - i0 + 1, files_root=names(m, "/"), fsck=sd_fsck(m.card.img), violations=m.violations,
               log=[l.split("] ", 1)[1] for l in log.splitlines() if "icom:" in l or "Restore ICOM" in l or "recovery" in l][-22:])
    res["then_power_on"] = what_starts(f)
    low = [x.lower() for x in res["files_root"]]
    res["pass"] = bool(r == "reset:wdt" and res["flash_equals_icom_end_state"] and res["bootloader_region_untouched_before_block0"]
                       and res["block0_written_before_the_rest_of_the_region"] and "recovery.done" in low and "recovery.dat" not in low
                       and res["fsck"][0] == 0 and not m.violations and res["then_power_on"] == "ICOM firmware 1.40")
    return res


def t_powercut():
    """power cut at every block of the restore (reconstructed from the recorded commands): which code starts"""
    fl, m, r, secs = restore_ref()
    ops = m.ops
    f = bytearray(fl)
    last_of_block = {}
    for i, o in enumerate(ops): last_of_block[(o[1] & ~0xFFFF, sum(1 for _ in ()))] = i
    i0 = next(i for i, o in enumerate(ops) if o[1] < 0x10000); i0e = max(i for i, o in enumerate(ops) if o[1] < 0x10000)
    points = set()
    for i, o in enumerate(ops):
        if o[0] == "e": points.add(i)                                   # cut inside every block erase
        if i + 1 < len(ops) and ops[i + 1][0] == "e": points.add(i)     # cut inside the last page program of every block
    points |= set(range(i0 - 3, i0e + 4))                              # every command around and inside the block-0 step
    points.add(len(ops) - 1)
    hist = {}; brick = []; samples = {}; firsts = {}
    for i, o in enumerate(ops):
        if i in points:
            g = bytearray(f); apply(g, o, torn=True)
            c = classify(g)
            hist[c] = hist.get(c, 0) + 1
            if c.startswith("BRICK"): brick.append(i)
            if c not in firsts: firsts[c] = i
            samples.setdefault(c, []).append(i)
        apply(f, o)
    assert bytes(f) == m.flash_now()
    # the step each brick point lies in
    brick_in_block0 = all(i0 <= i <= i0e for i in brick)
    # confirm the classification by really starting sampled states
    chosen = []
    for c, idx in samples.items():
        pick = sorted({idx[0], idx[len(idx) // 2], idx[-1]})
        chosen += [(i, c) for i in pick]
    emu = {}
    for i, c in sorted(chosen):
        g = bytearray(fl)
        for o in ops[:i]: apply(g, o)
        apply(g, ops[i], torn=True)
        got = what_starts(bytes(g))
        # our bootloader starts; it hands over only when firmware-main was not touched yet (cut in the self-test on the scratch block)
        main_same = bytes(g[0x100000:0xFF0000]) == bytes(fl[0x100000:0xFF0000])
        want = {"open705": "open705 bootloader -> " + ("fwm" if main_same else "menu"), "icom-A": "ICOM firmware 1.40", "icom-B": "ICOM firmware 1.40"}.get(c, "NOTHING")
        emu["cut_in_command_%d (%s 0x%06x): %s" % (i, "erase" if ops[i][0] == "e" else "program", ops[i][1], c)] = dict(started=got, ok=got.startswith(want))
    res = dict(commands=len(ops), cut_points_classified=len(points), classes=hist, first_command_of_each_class=firsts,
               brick_points=len(brick), brick_window_commands=[min(brick), max(brick)] if brick else None, block0_commands=[i0, i0e],
               every_brick_point_is_inside_the_block0_write=brick_in_block0, emulated=emu)
    res["pass"] = bool(brick and brick_in_block0 and set(hist) <= {"open705", "icom-A", "icom-B", "BRICK (block 0 incomplete)"}
                       and {"open705", "icom-A", "icom-B"} <= set(hist) and all(v["ok"] for v in emu.values()))
    return res


def t_powercut_resume():
    """live power cuts: in step 1 and just before block 0 the bootloader starts again, runs the command file
    again and completes the restore; after block 0 the radio is ICOM's and starts ICOM's firmware"""
    fl, mref, r, secs = restore_ref()
    ops = mref.ops
    i0 = next(i for i, o in enumerate(ops) if o[1] < 0x10000); i0e = max(i for i, o in enumerate(ops) if o[1] < 0x10000)
    i1 = next(i for i, o in enumerate(ops) if 0x100000 <= o[1] < 0xFC0000)
    want = icom_end_state()
    out = {}
    for name, cut in (("step1_block_20", i1 + 20 * 257 + 100), ("marker_written_before_block0", i0 - 1)):
        m = mach(fl, {"recovery.dat": rd(DAT), CMD: b"recovery YES-RESTORE-ICOM\n"}); m.allow_bl = True; m.cut_after_ops = cut + 1
        r1 = m.run(until=in_menu(m), max_seconds=3600); f1 = m.flash_now()
        m2 = again(m); m2.allow_bl = True
        r2 = m2.run(until=in_menu(m2), max_seconds=3600); f2 = m2.flash_now()
        out[name] = dict(first=r1, bootloader_intact_after_cut=f1[:0xF0000] == fl[:0xF0000], second=r2, end_state=f2 == want,
                         blocks_written_second_run=len(m2.erased), files=[x.lower() for x in names(m2, "/")], violations=m.violations + m2.violations)
        o = out[name]
        o["ok"] = bool(r1 == "reset:power cut" and o["bootloader_intact_after_cut"] and r2 == "reset:wdt" and o["end_state"] and "recovery.done" in o["files"] and not o["violations"])
    m = mach(fl, {"recovery.dat": rd(DAT), CMD: b"recovery YES-RESTORE-ICOM\n"}); m.allow_bl = True; m.cut_after_ops = i0e + 1 + 3 * 257
    r1 = m.run(until=in_menu(m), max_seconds=3600); f1 = m.flash_now()
    out["after_block0_in_step7"] = dict(first=r1, state=classify(f1), then_power_on=what_starts(f1), violations=m.violations)
    o = out["after_block0_in_step7"]; o["ok"] = r1 == "reset:power cut" and o["state"] == "icom-B" and o["then_power_on"] == "ICOM firmware 1.40" and not m.violations
    out["pass"] = all(v["ok"] for v in out.values())
    return out


def t_recovery_fwm():
    """\\recovery.dat = firmware-main package: never flashed on a normal start with a valid firmware-main;
    installed automatically ONCE when firmware-main is missing (then renamed); installed by POWER 10 s"""
    old = fwm("ok"); new = fwm("cwdt")
    out = {}
    fl = radio(old)
    m = mach(fl, {"recovery.dat": new}); r = go(m)
    out["normal_start_ignores_the_file"] = dict(run=r, main_unchanged=m.flash_now()[0x100000:] == fl[0x100000:], files=[x.lower() for x in names(m, "/")], violations=m.violations)
    o = out["normal_start_ignores_the_file"]; o["ok"] = r == "fwm" and o["main_unchanged"] and "recovery.dat" in o["files"] and not m.violations
    fl2 = radio()
    m = mach(fl2, {"recovery.dat": old}); r = go(m); f = m.flash_now(); log = sdlog(m)
    m2 = again(m); r2 = go(m2)
    out["auto_when_missing"] = dict(run=r, installed=f[0x100000:0x100000 + len(old)] == old, confirm=fw_state(m)["confirm_result"], files=[x.lower() for x in names(m, "/")],
                                    next_power_on=r2, writes_next_power_on=len(m2.erased), bootloader_unchanged=bl_region_same(fl2, f), violations=m.violations + m2.violations,
                                    log=[l.split("] ", 1)[1] for l in log.splitlines() if "recovery" in l][:4])
    o = out["auto_when_missing"]
    o["ok"] = bool(r == "fwm" and o["installed"] and o["confirm"] == 0 and "recovery.done" in o["files"] and "recovery.dat" not in o["files"] and r2 == "fwm"
                   and o["writes_next_power_on"] == 0 and o["bootloader_unchanged"] and not o["violations"])
    m = mach(fl, {"recovery.dat": new}, pwrk=held(10.6)); r = go(m); f = m.flash_now(); log = sdlog(m)
    out["power_10s"] = dict(run=r, installed=f[0x100000:0x100000 + len(new)] == new, files=[x.lower() for x in names(m, "/")], led_edges_10_1_to_10_5=len([e for e in m.led_log if 10.1 < e[0] < 10.5]),
                            log=[l.split("] ", 1)[1] for l in log.splitlines() if "recovery" in l or "POWER" in l][:6], violations=m.violations)
    o = out["power_10s"]
    o["ok"] = bool(r == "reset:wdt" and o["installed"] and "recovery.done" in o["files"] and "recovery.dat" not in o["files"] and "installed" in log and not m.violations)
    m = mach(fl2, {"recovery.dat": b"this is not firmware" * 1000}); r = go(m); log = sdlog(m)
    out["unknown_file"] = dict(run=r, flash_unchanged=m.flash_now() == fl2, files=[x.lower() for x in names(m, "/")], violations=m.violations)
    o = out["unknown_file"]; o["ok"] = r == "menu" and o["flash_unchanged"] and "recovery.dat" in o["files"] and not m.violations
    bad = bytearray(old); bad[300] ^= 1
    m = mach(fl2, {"recovery.dat": bytes(bad)}); r = go(m); log = sdlog(m)
    out["damaged_package"] = dict(run=r, flash_unchanged=m.flash_now() == fl2, files=[x.lower() for x in names(m, "/")], msg=[l.split("] ", 1)[1] for l in log.splitlines() if "  ERR" in l][-1:],
                                  violations=m.violations)
    o = out["damaged_package"]; o["ok"] = r == "menu" and o["flash_unchanged"] and "recovery.dat" in o["files"] and "does not match" in log and not m.violations
    out["pass"] = all(v["ok"] for v in out.values())
    return out


def t_recovery_icom():
    """\\recovery.dat = ICOM file: never automatic. POWER 10 s + release + nothing = nothing written; POWER 10 s +
    release + second press within 5 s (LED long-on while waiting) = Restore ICOM starts; menu item 3 asks first"""
    raw = rd(DAT)
    out = {}
    fl2 = radio()
    m = mach(fl2, {"recovery.dat": raw}); r = go(m, max_seconds=1800)
    out["missing_firmware_is_not_enough"] = dict(run=r, flash_unchanged=m.flash_now() == fl2, violations=m.violations)
    o = out["missing_firmware_is_not_enough"]; o["ok"] = r == "menu" and o["flash_unchanged"] and not m.violations
    fl = radio(fwm("ok"))
    m = mach(fl, {"recovery.dat": raw}, pwrk=held(10.6)); m.allow_bl = True; r = go(m, max_seconds=1800); log = sdlog(m)
    on = [e for e in m.led_log if 10.7 < e[0] < 15.5]
    out["no_second_press"] = dict(run=r, flash_unchanged=m.flash_now() == fl, led_edges_while_waiting=len(on), files=[x.lower() for x in names(m, "/")],
                                  log=[l.split("] ", 1)[1] for l in log.splitlines() if "recovery" in l][:4], violations=m.violations)
    o = out["no_second_press"]
    o["ok"] = bool(r == "menu" and o["flash_unchanged"] and 8 <= o["led_edges_while_waiting"] <= 11 and "not confirmed - nothing written" in log and "recovery.dat" in o["files"] and not m.violations)
    m = mach(fl, {"recovery.dat": raw}, pwrk=lambda t: 0 if (t < 10.6 or 12.0 < t < 12.4) else 1); m.allow_bl = True
    r = m.run(until=lambda: len([a for a in m.erased if a < 0xFF0000]) >= 3 or in_menu(m)(), max_seconds=1800); log = ringlog(m)
    out["second_press"] = dict(run=r, first_blocks_erased=[hex(a) for a in m.erased if a < 0xFF0000][:3], bootloader_untouched_so_far=m.flash_now()[:0xF0000] == fl[:0xF0000],
                               log=[l.strip() for l in log.splitlines() if "RESTORE ICOM" in l or "action:" in l][:3], violations=m.violations)
    o = out["second_press"]
    o["ok"] = bool(r == "until" and o["first_blocks_erased"][:1] == ["0x100000"] and o["bootloader_untouched_so_far"] and "action: recovery YES-RESTORE-ICOM" in log and not m.violations)
    # the menu: item 2 refuses an ICOM file, item 4 checks it, item 3 asks, `menu no` cancels, `menu 3` + `menu yes` starts
    from test_integration import up, HostPort
    flm, m, h, l, dev = up(fwm("ok"), files={"recovery.dat": raw}, pwrk=held(3.6)); m.allow_bl = True
    i2 = l.command("menu 2"); i4 = l.command("menu 4"); i3 = l.command("menu 3"); no = l.command("menu no"); unchanged = m.flash_now() == flm
    l.command("menu 3")
    h.write(b"menu yes\r")
    r = m.run(until=lambda: len([a for a in m.erased if a < 0xFF0000]) >= 2 or m.reset_event is not None, max_seconds=1800)
    out["menu"] = dict(item2=i2[-1][:90], item4=i4[-1], item3=i3[-1], no=no[-1], nothing_written_until_yes=unchanged, after_yes=r,
                       first_blocks_erased=[hex(a) for a in m.erased if a < 0xFF0000][:2], violations=m.violations)
    o = out["menu"]
    o["ok"] = bool(i2[-1].startswith("ERR") and "menu item 3 (Restore ICOM)" in i2[-1] and i4[-1].startswith("OK dryrun") and "confirm with `menu yes`" in i3[-1] and no[-1] == "OK cancelled"
                   and unchanged and r == "until" and o["first_blocks_erased"][:1] == ["0x100000"] and not m.violations)
    out["pass"] = all(v["ok"] for v in out.values())
    return out


TESTS = dict(dryrun=t_dryrun, bad_files=t_bad_files, restore=t_restore, powercut=t_powercut, powercut_resume=t_powercut_resume,
             recovery_fwm=t_recovery_fwm, recovery_icom=t_recovery_icom)

if __name__ == "__main__":
    sys.exit(run_tests(TESTS, "restore", sys.argv[1:]))
