#!/usr/bin/env python3
"""Core emulation tests of the bootloader body: boot steps, SD log, CMD.TXT, flash self-test, interlocks.
(firmware-main: test_fwm.py; POWER key + menu: test_menu.py; Restore ICOM / recovery.dat: test_restore.py;
blupdate: test_blupdate.py; the start code in block 0: test_bootloader.py)
    python3 emu/test_core.py [test ...]        (tools container, after scripts/build.sh)"""
import json, os, struct, sys, time
from testlib import *
import svcemu

CMD = "OPEN705/CMD.TXT"
WR = (0xD8, 0x02)


def boot(flash, files=None, card=True, **kw):
    kw.setdefault("usb", False)
    return Machine(flash, SDCard(mk_sd(files or {})) if card else None, syms(), **kw)


def writes(m):
    return [(hex(c), hex(a)) for c, a, n, ph in m.frames if c in WR and ph != "boot"]


def t_boot_log():
    """reset vector -> start code -> body; no firmware-main: menu. SD log, LED code 4, nothing written.
    POWER pressed in the menu: LED solid within the 10 ms tick"""
    fl = mk_flash("dump")
    m = boot(fl)
    r = go(m)
    t1 = m.t()
    m.run(until=lambda: m.t() > t1 + 4.0, max_seconds=120)
    log = sdlog(m)
    edges = [e for e in m.led_log if e[0] > t1]
    res = dict(run=r, entry=dict(sp=hex(m.entry_state["sp"]), cpsr=hex(m.entry_state["cpsr"])),
               image_loaded_ok=m.mem(0x20005000, m.syms["__blsvc_end"] - 0x20005000) == rd(os.path.join(BUILD, "svc.bin"))[:m.syms["__blsvc_end"] - 0x20005000],
               log_lines=log.splitlines(), led_code=var(m, "led_cur_code"), led_edges_in_4s=len(edges),
               sd=dict(reads=m.card.reads, writes=m.card.writes, fsck=sd_fsck(m.card.img)), files=names(m),
               flash_unchanged=m.flash_now() == fl, flash_cmds=sorted({"%02x" % fr[0] for fr in m.frames if fr[3] == "svc"}), violations=m.violations)
    need = ["==== open705 " + BL_TEXT + " build", "started by the start code in flash block 0: " + BL_TEXT + " ", "IS25LP128 ok", "firmware-main: missing",
            "menu: staying in the bootloader (firmware-main missing)", "main loop: menu"]
    res["missing_log_lines"] = [n for n in need if n not in log]
    res["pass"] = bool(r == "menu" and res["image_loaded_ok"] and not res["missing_log_lines"] and res["led_code"] == 4 and 15 <= res["led_edges_in_4s"] <= 18
                       and res["flash_unchanged"] and res["flash_cmds"] == ["05", "9f"] and res["sd"]["fsck"][0] == 0 and not m.violations)
    t2 = m.t(); m.pwrk = lambda t: 0
    m.run(until=lambda: m.t() > t2 + 1.0, max_seconds=60)
    e2 = [e for e in m.led_log if e[0] > t2 + 0.05]
    res["led_edges_while_power_held_1s"] = len(e2); res["led_on_while_held"] = m.led()
    res["pass"] = bool(res["pass"] and m.led() and len(e2) == 0)
    return res


def t_no_sd():
    """no card: the boot goes on. Without firmware-main: menu, LED code 4. With one: it is started."""
    fl = mk_flash("dump")
    m = boot(fl, card=False); r = go(m)
    t1 = m.t(); m.run(until=lambda: m.t() > t1 + 2.2, max_seconds=120)
    fl2 = mk_flash(fwm("ok")); m2 = boot(fl2, card=False); r2 = go(m2)
    res = dict(run=r, led_code=var(m, "led_cur_code"), flash_unchanged=m.flash_now() == fl, with_firmware=r2, confirm=fw_state(m2)["confirm_result"],
               violations=m.violations + m2.violations)
    res["pass"] = bool(r == "menu" and res["led_code"] == 4 and res["flash_unchanged"] and r2 == "fwm" and res["confirm"] == 0 and not res["violations"])
    return res


def t_fault_in_step():
    """the SDHI register page aborts (data abort in the sd step): the step is skipped, the boot continues -
    to the menu without firmware-main, to firmware-main with one"""
    fl = mk_flash("dump")
    m = boot(fl, unmapped=(0xE804E000,)); r = go(m)
    m2 = boot(mk_flash(fwm("ok")), unmapped=(0xE804E000,)); r2 = go(m2)
    res = dict(run=r, exceptions=[(k, hex(pc), hex(a)) for k, pc, a in m.exc_log], faults_recovered=var(m, "panic_count"), flash_unchanged=m.flash_now() == fl,
               with_firmware=r2, exceptions2=len(m2.exc_log), confirm=fw_state(m2)["confirm_result"], violations=m.violations + m2.violations)
    res["pass"] = bool(r == "menu" and res["faults_recovered"] == 1 and res["flash_unchanged"] and r2 == "fwm" and res["exceptions2"] >= 1 and res["confirm"] == 0
                       and not res["violations"])
    return res


def t_fs_timeout():
    """cyclic root-directory chain on a card that answers very slowly: the FatFs call is cut off by the
    deadline, the SD side is dropped and the bootloader goes on (here: to the menu)"""
    fl = mk_flash("dump")
    img = mk_sd({"A.TXT": b"x"})
    base = PART_LBA * 512
    rsvd = struct.unpack_from("<H", img, base + 14)[0]; fatsz = struct.unpack_from("<I", img, base + 36)[0]
    root = struct.unpack_from("<I", img, base + 44)[0]
    for k in range(2):
        struct.pack_into("<I", img, base + (rsvd + k * fatsz) * 512 + 4 * root, root)
    rootsec = base + (rsvd + 2 * fatsz) * 512 + (root - 2) * 512
    for i in range(16):
        img[rootsec + 32 * i:rootsec + 32 * i + 32] = (b"F%07dTXT" % i) + bytes([0x20]) + bytes(20)
    m = Machine(fl, SDCard(img), syms(), usb=False)
    m.card.bre_delay = 6000
    r = go(m, max_seconds=1500)
    ring = ringlog(m)
    res = dict(run=r, t_main_loop=round(m.t(), 1), fs_timed_out=var(m, "fs_timed_out"), sd_reads=m.card.reads, violations=m.violations,
               log=[l.strip() for l in ring.splitlines() if "sd" in l or "cmd" in l][-6:])
    res["pass"] = bool(r == "menu" and res["fs_timed_out"] == 1 and res["t_main_loop"] < 150 and not m.violations)
    return res


def t_long_line():
    """a 500-character command line (and a 500-char %s in the log) must not hang the formatter"""
    fl = mk_flash("dump")
    m = boot(fl, {CMD: ("x" * 500 + " arg\ninfo\n").encode()})
    r = go(m); log = sdlog(m)
    res = dict(run=r, files=names(m), longest_log_line=max(len(l) for l in log.splitlines()) if log else 0, violations=m.violations,
               tail=[l[:90] for l in log.splitlines()[-4:]])
    res["pass"] = bool(r == "menu" and "CMD.ERR" in res["files"] and "unknown command" in log and not m.violations and 150 < res["longest_log_line"] < 260)
    return res


def t_cmd_file():
    """\\OPEN705\\CMD.TXT: run once and retired; a card that cannot be written -> pending reboot NOT executed (no
    reboot loop); nonce already in LOG.TXT -> not run again; a failed file keeps the radio in the menu and can be retried"""
    fl = mk_flash(fwm("ok"))
    m = boot(fl, {CMD: b"reboot\n"})
    m.run(until=lambda: b"cmd: executing" in m.mem(m.syms["ring"], 0x4000), max_seconds=600, chunk=20000)
    m.card.fail_writes = True
    r = go(m); ring = ringlog(m)
    a = dict(run=r, main_unchanged=m.flash_now()[0x100000:] == fl[0x100000:], log=[l.strip() for l in ring.splitlines() if "cmd" in l][-3:], violations=m.violations)
    a["pass"] = bool(r == "fwm" and a["main_unchanged"] and "pending boot/reset NOT executed" in ring and not m.violations)
    m2 = boot(fl, {CMD: b"nonce 20261119a\nreboot\n", "OPEN705/LOG.TXT": b"old log\r\n[ 1.000] cmd: nonce 20261119a consumed\r\n"})
    r2 = go(m2); log2 = sdlog(m2)
    b = dict(run=r2, files=names(m2), log=[l for l in log2.splitlines() if "nonce" in l], violations=m2.violations)
    b["pass"] = bool(r2 == "fwm" and "already executed - NOT run again" in log2 and "CMD.TXT" not in b["files"] and not m2.violations)
    m3 = boot(fl, {CMD: b"nonce fresh01\nreboot\n"}); r3 = go(m3); log3 = sdlog(m3)
    c = dict(run=r3, consumed="nonce fresh01 consumed" in log3, files=names(m3))
    c["pass"] = bool(r3 == "reset:wdt" and c["consumed"] and "CMD.DONE" in c["files"])
    m4 = boot(fl, {CMD: b"nonce retry01\nbogus-command\nreboot\n"}); r4 = go(m4); log4 = sdlog(m4)
    t1 = m4.t(); m4.run(until=lambda: m4.t() > t1 + 0.7, max_seconds=60)
    m5 = again(m4, {CMD: b"nonce retry01\nreboot\n"}); r5 = go(m5)
    d = dict(failed_run=r4, led_code=var(m4, "led_cur_code"), consumed_after_failure="nonce retry01 consumed" in log4, files=names(m4), retry_same_nonce=r5,
             started_after_failure=fw_state(m4)["entered"])
    d["pass"] = bool(r4 == "menu" and d["led_code"] == 6 and not d["consumed_after_failure"] and "CMD.ERR" in d["files"] and r5 == "reset:wdt" and not d["started_after_failure"])
    return dict(unwritable_card=a, nonce_already_used=b, fresh_nonce_runs=c, failed_file_can_be_retried=d,
                **{"pass": a["pass"] and b["pass"] and c["pass"] and d["pass"]})


def t_idle_timeout():
    """idle limit in the menu: default 20 min. With a startable firmware-main the radio restarts (and starts it);
    without one nothing happens; `idle off` stays."""
    fl = mk_flash(fwm("ok"))
    hold = lambda t: 0 if t < 3.5 else 1                # POWER held 3.5 s from the reset: menu forced
    m = boot(fl, {CMD: b"idle 1\n"}, ccnt_step=svcemu.CPU_HZ // 2000, pwrk=hold)
    r0 = go(m); t1 = m.t()
    r = m.run(until=lambda: m.t() > t1 + 100, max_seconds=900)
    log = sdlog(m)
    m2 = boot(fl, {CMD: b"idle off\n"}, ccnt_step=svcemu.CPU_HZ // 2000, pwrk=hold)
    go(m2); t2 = m2.t(); r2 = m2.run(until=lambda: m2.t() > t2 + 150, max_seconds=900)
    fl3 = mk_flash("dump")
    m3 = boot(fl3, {CMD: b"idle 1\n"}, ccnt_step=svcemu.CPU_HZ // 2000)
    go(m3); t3 = m3.t(); r3 = m3.run(until=lambda: m3.t() > t3 + 100, max_seconds=900); log3 = sdlog(m3)
    m4 = boot(fl3, card=False); go(m4)
    res = dict(forced_menu=r0, run=r, reset_after_s=round(m.t() - t1, 1), default_minutes=var(m4, "idle_limit_min", "<I"), idle_off_run=r2,
               no_firmware_run=r3, no_firmware_flash_unchanged=m3.flash_now() == fl3, violations=m.violations + m2.violations + m3.violations,
               log=[l for l in (log + log3).splitlines() if "idle" in l])
    res["pass"] = bool(r0 == "menu" and r == "reset:wdt" and 55 < res["reset_after_s"] < 70 and res["default_minutes"] == 20 and r2 == "until"
                       and r3 == "until" and res["no_firmware_flash_unchanged"] and "firmware-main cannot be started - staying in the menu" in log3
                       and not res["violations"])
    return res


def t_selftest():
    """flash selftest: scratch block 0xFF0000 copied to RAM, two pattern passes, original content back"""
    fl = bytearray(mk_flash("dump"))
    fl[0xFF0000:0x1000000] = hashlib.sha256(b"something").digest() * (0x10000 // 32)
    fl = bytes(fl)
    m = boot(fl, {CMD: b"flash selftest\n"}); r = go(m)
    ops = [fr for fr in m.frames if fr[3] == "svc" and fr[0] in WR]
    res = dict(run=r, flash_identical_after=m.flash_now() == fl, erases=len([x for x in ops if x[0] == 0xD8]), page_programs=len([x for x in ops if x[0] == 0x02]),
               all_in_scratch_block=all(x[1] >= 0xFF0000 for x in ops), full_pages=all(x[2] == 256 for x in ops if x[0] == 0x02),
               gate=var(m, "selftest_passed"), violations=m.violations, log=[l for l in sdlog(m).splitlines() if "selftest" in l])
    res["pass"] = bool(r == "menu" and res["flash_identical_after"] and res["erases"] == 3 and res["page_programs"] == 3 * 256 and res["all_in_scratch_block"]
                       and res["full_pages"] and res["gate"] == 1 and not m.violations)
    return res


def t_selftest_fail():
    """a flash that ignores page programs: the self-test (run automatically before the first write) fails and
    the write is refused; nothing outside the scratch block is touched"""
    fl = bytearray(mk_flash("dump")); fl[0xFF0000:0x1000000] = hashlib.sha256(b"something").digest() * (0x10000 // 32); fl = bytes(fl)
    m = boot(fl, {"OK.FWM": fwm("ok"), CMD: b"fwinstall /OK.FWM\n"})
    m.pp_ignored = True
    r = go(m); f = m.flash_now(); log = sdlog(m)
    r_again = m.call("selftest_auto")                    # a second write attempt in the same session
    res = dict(run=r, gate=var(m, "selftest_passed"), everything_below_scratch_untouched=f[:0xFF0000] == fl[:0xFF0000],
               erases=sorted({hex(a) for a in m.erased}), second_attempt_refused=r_again == 0xFFFFFFFF, violations=m.violations,
               log=[l for l in log.splitlines() if "selftest" in l or "  ERR" in l][-4:], ring=[l.strip() for l in ringlog(m).splitlines() if "earlier" in l][-1:])
    res["pass"] = bool(r == "menu" and res["gate"] == 0 and res["everything_below_scratch_untouched"] and res["erases"] == ["0xff0000"]
                       and "could NOT restore the scratch block" in log and res["second_attempt_refused"] and not res["violations"])
    return res


def t_selftest_cut():
    """power cut in the middle of the self-test: only the scratch block is affected; the bootloader and an installed
    firmware-main are intact and start at the next power-on; the next self-test passes"""
    fl = mk_flash(fwm("ok"))
    out = {}
    for cut in (1, 2, 140, 258, 400, 515):
        m = boot(fl, {CMD: b"flash selftest\n"}); m.cut_after_ops = cut
        r1 = go(m); f1 = m.flash_now()
        m2 = again(m); r2 = go(m2)                      # CMD.TXT is still there: self-test again, then the normal start
        out["cut_at_op_%d" % cut] = dict(first=r1, only_scratch_changed=f1[:0xFF0000] == fl[:0xFF0000], second=r2, gate=var(m2, "selftest_passed"),
                                         confirm=fw_state(m2)["confirm_result"], violations=m.violations + m2.violations)
        o = out["cut_at_op_%d" % cut]
        o["ok"] = bool(r1 == "reset:power cut" and o["only_scratch_changed"] and r2 == "fwm" and o["gate"] == 1 and o["confirm"] == 0 and not o["violations"])
    out["pass"] = all(o["ok"] for o in out.values())
    return out


def t_fault_in_selftest():
    """CPU fault while the self-test holds op_inhibit / the busy LED and the SPIBSC is in manual mode: all three
    are released by the fault path, the menu works afterwards"""
    fl = mk_flash("dump")
    m = boot(fl, {CMD: b"flash selftest\n"})
    inh = lambda: var(m, "op_inhibit")
    m.run(until=lambda: inh() >= 1 and len(m.erased) >= 2 and not m.manual, max_seconds=600, chunk=5000)
    before = inh()
    m.pending_exc = ("dabt", m.pc, 0x40000000); m._inject()
    r = go(m)
    after = inh(); busy = var(m, "led_busy_on")
    t1 = m.t(); m.pwrk = lambda t: 0 if t1 + 0.3 < t < t1 + 0.6 else 1          # a short press: next menu item
    m.run(until=lambda: m.t() > t1 + 1.5, max_seconds=120)
    ring = ringlog(m)
    res = dict(run=r, inhibit_before_fault=before, inhibit_after=after, busy_led_after=busy, spibsc_manual_after=m.manual,
               menu_reacts="menu: item 2" in ring, exceptions=[(k, hex(pc)) for k, pc, a in m.exc_log], violations=m.violations)
    res["pass"] = bool(r == "menu" and before >= 1 and after == 0 and busy == 0 and not m.manual and res["menu_reacts"] and not m.violations)
    return res


def t_guard_direct():
    """call the lowest-level erase / program primitives directly with bootloader-region addresses"""
    fl = mk_flash("dump")
    m = boot(fl); go(m)
    n0 = len(m.frames); s = m.syms; out = {}
    poke = lambda name, v: m.uc.mem_write(s[name], struct.pack("<I", v))
    poke("win_lo", 0); poke("win_hi", 0x1000000)        # the widest window, but no bootloader key
    for name, fn, arg in (("ll_erase(0x000000)", "ll_erase", 0), ("ll_erase(0x010000)", "ll_erase", 0x10000), ("ll_erase(0x0f0000)", "ll_erase", 0xF0000),
                          ("ll_program(0x000000)", "ll_program", 0), ("ll_program(0x0fff00)", "ll_program", 0xFFF00),
                          ("ll_state_word(0x0efffc)", "ll_state_word", 0xEFFFC), ("ll_state_word(0x100000)", "ll_state_word", 0x100000),
                          ("ll_state_word(0x000400)", "ll_state_word", 0x400)):
        r = m.call(fn, arg, 0x20100000)
        out[name] = "refused" if r == 0xFFFFFFFF else "RETURNED %r" % r
    poke("win_lo", 0); poke("win_hi", 0)
    r = m.call("ll_erase", 0x200000, 0)
    out["ll_erase(0x200000) with no armed window"] = "refused" if r == 0xFFFFFFFF else "RETURNED %r" % r
    r = m.call("fl_state_clear", 0x10000, 0)
    out["fl_state_clear(offset past the state block)"] = "refused" if r == 0xFFFFFFFF else "RETURNED %r" % r
    chk = {}
    for a, n, unl, want in ((0x18000000, 4, 1, 0), (0x18010000, 1, 0, 0), (0x1FFFFFFF, 1, 1, 0), (0x17FFFFFE, 4, 1, 0),
                            (0x3FEFA000, 4, 0, 0), (0x3FEFA000, 4, 1, 1), (0xFCFEE000, 1, 0, 0), (0xE8008800, 2, 0, 0),
                            (0xFCFE301C, 2, 0, 0), (0xFCFE301C, 2, 1, 1), (0xE8010000, 2, 0, 0), (0x20005000, 4, 0, 0),
                            (0x20100000, 0x1000, 0, 1), (0x209FFFFC, 4, 0, 1), (0xFFFFFFFE, 4, 1, 0),
                            (0xE800E800, 2, 0, 0), (0xE800EFFE, 2, 0, 0), (0xE800E800, 2, 1, 1), (0xE800F000, 2, 0, 1),
                            (0x58000000, 4, 1, 0), (0x60100000, 4, 1, 0), (0x7FEFA000, 4, 1, 0), (0x3FFFFFFE, 4, 1, 0), (0x80000000, 4, 0, 1)):
        got = m.call("addr_write_allowed", a, n, unl)
        chk["%08x+%x unlocked=%d" % (a, n, unl)] = "ok" if got == want else "WRONG (%r)" % got
    out["addr_write_allowed"] = chk
    out["write_frames_issued"] = len([f for f in m.frames[n0:] if f[0] in WR])
    out["flash_unchanged"] = m.flash_now() == fl
    out["violations"] = m.violations
    out["pass"] = bool(all(v == "refused" for k, v in out.items() if k.startswith(("ll_", "fl_"))) and all(v == "ok" for v in chk.values())
                       and out["write_frames_issued"] == 0 and out["flash_unchanged"] and not m.violations)
    return out


def neg(cmd, must, files=None, fl=None, **kw):
    fl = fl or mk_flash(fwm("ok"))
    f = {CMD: cmd.encode()}; f.update(files or {})
    mkw = {k: kw.pop(k) for k in list(kw) if k in ("flash_id",)}
    m = boot(fl, f, **mkw)
    r = go(m); log = sdlog(m)
    res = dict(run=r, flash_unchanged=m.flash_now() == fl, writes=writes(m)[:4], violations=m.violations, files=names(m),
               msg=[l for l in log.splitlines() if "  ERR" in l][-1:])
    res["pass"] = bool(r == "menu" and res["flash_unchanged"] and not res["writes"] and not m.violations and all(x in log for x in must) and "CMD.ERR" in res["files"])
    return res


def t_unknown_args():
    """misspelled / surplus arguments and the commands of the old slot layout: refused, nothing done, the radio
    stays in the menu (firmware-main is NOT started after a failed command file)"""
    img = fwm("ok")
    cases = {
        "fwinstall_extra": ("fwinstall /X.FWM dryrun now\n", "fwinstall <file.fwm> [dryrun] - nothing done"),
        "fwinstall_typo": ("fwinstall /X.FWM dry\n", "fwinstall <file.fwm> [dryrun] - nothing done"),
        "boot_extra": ("boot force now\n", "boot [force] - nothing done"),
        "boot_slot": ("boot A\n", "boot [force] - nothing done"),
        "reboot_extra": ("reboot A\n", "unknown argument 'A'"),
        "reset_extra": ("reset now\n", "unknown argument 'now'"),
        "selftest_extra": ("flash selftest quick\n", "unknown argument 'quick'"),
        "erase_extra": ("flash erase main YES-MAIN-ERASE please\n", "unknown argument 'please'"),
        "recovery_typo": ("recovery yes\n", "recovery [dryrun | YES-RESTORE-ICOM] - nothing done"),
        "restoreicom_no_token": ("restoreicom /705E140.dat\n", "REPLACES this bootloader"),
        "restoreicom_wrong_token": ("restoreicom /705E140.dat YES\n", "REPLACES this bootloader"),
        "blupdate_extra": ("blupdate /BL.BIN YES-BLUPDATE-00000000 now\n", "blupdate <bootloader-image.bin>"),
        "old_restoredat": ("restoredat /705E140.dat\n", "unknown command restoredat"),
        "old_selfupdate": ("selfupdate /S.BIN 00 YES\n", "unknown command selfupdate"),
        "old_restore": ("restore A /S.BIN 00\n", "unknown command restore"),
        "old_flash_write": ("flash write picture /P.BIN 00 YES\n", "flash id|regions|selftest|xipcheck|sha256|read|erase"),
        "menu_in_file": ("menu 1\n", "the menu is not active"),
    }
    out = {}
    for name, (cmd, must) in cases.items():
        r = neg(cmd, [must], {"X.FWM": img})
        out[name] = dict(passed=r["pass"], run=r["run"], flash_unchanged=r["flash_unchanged"], msg=r["msg"])
    out["pass"] = all(v["passed"] for v in out.values())
    return out


def t_interlocks():
    """what may be written by which command: nothing below 0x100000 without blupdate / Restore ICOM and their
    tokens; firmware-main erase needs its token; a flash chip that is not the IS25LP128 is never written"""
    img = fwm("ok"); fl = mk_flash(img)
    out = {}
    out["erase_bootloader"] = neg("flash erase bootloader YES-MAIN-ERASE\n", ["only `flash erase main YES-MAIN-ERASE` exists"])
    out["erase_all"] = neg("flash erase all YES-MAIN-ERASE\n", ["only `flash erase main YES-MAIN-ERASE` exists"])
    out["erase_scratch"] = neg("flash erase scratch\n", ["only `flash erase main YES-MAIN-ERASE` exists"])
    out["erase_main_no_token"] = neg("flash erase main\n", ["needs the confirm token YES-MAIN-ERASE"])
    out["erase_main_wrong_token"] = neg("flash erase main YES\n", ["needs the confirm token YES-MAIN-ERASE"])
    out["wrong_flash_id_fwinstall"] = neg("fwinstall /X.FWM\n", ["writes refused"], {"X.FWM": big(img)}, flash_id=(0xEF, 0x40, 0x18))
    out["wrong_flash_id_erase"] = neg("flash erase main YES-MAIN-ERASE\n", ["writes refused"], flash_id=(0xEF, 0x40, 0x18))
    out["wrong_flash_id_selftest"] = neg("flash selftest\n", ["writes refused"], flash_id=(0xEF, 0x40, 0x18))
    out["blupdate_without_token"] = neg("blupdate /BL.BIN\nbogus\n", ["OK to write it: blupdate /BL.BIN YES-BLUPDATE-"], {"BL.BIN": bl_image()})
    out["blupdate_wrong_token"] = neg("blupdate /BL.BIN YES-BLUPDATE-00000000\n", ["wrong token"], {"BL.BIN": bl_image()})
    # the one erase that exists: firmware-main gone, bootloader region untouched, the radio stays in the menu
    m = boot(fl, {CMD: b"flash erase main YES-MAIN-ERASE\n"}); r = go(m, max_seconds=1500); f = m.flash_now()
    t1 = m.t(); m.run(until=lambda: m.t() > t1 + 0.7, max_seconds=60)
    e = dict(run=r, main_erased=f[0x100000:] == b"\xff" * 0xF00000, bootloader_region_identical=f[:0x100000] == fl[:0x100000],
             erases_below_main=[hex(a) for a in m.erased if a < 0x100000], led_code=var(m, "led_cur_code"), violations=m.violations,
             msg=[l for l in sdlog(m).splitlines() if "erased" in l][-1:])
    e["pass"] = bool(r == "menu" and e["main_erased"] and e["bootloader_region_identical"] and not e["erases_below_main"] and e["led_code"] == 4 and not m.violations)
    out["erase_main"] = e
    out["pass"] = all(v["pass"] for v in out.values())
    return out


def t_sd_swap():
    """the card is pulled and put back (same card with a new file, then another card) while the bootloader runs:
    without a card a clear error; after the insertion the volume is mounted again by itself, the new files are
    seen, the header's recovery.dat state follows, the log goes on on the new card; nothing is written to flash"""
    from test_integration import up
    fl, m, h, l, dev = up("dump", {"A.TXT": b"first card"})
    def wait(secs):
        t1 = m.t() + secs; m.run(until=lambda: m.t() >= t1, max_seconds=300)
    first = l.command("sd ls /")
    card1 = m.card
    m.sdhi.eject(); wait(0.5)
    none = l.command("sd ls /"); info_none = l.command("info")
    card1.img = sd_put(card1.img, "C.TXT", b"added while the card was out")
    m.sdhi.insert(card1); wait(1.5)
    same = l.command("sd ls /")
    m.sdhi.eject(); wait(0.5)
    m.sdhi.insert(SDCard(mk_sd({"B.TXT": b"second card", "recovery.dat": b"junk" * 200}))); wait(1.5)
    other = l.command("sd ls /"); info = l.command("info")
    ring = ringlog(m); log2 = sdlog(m)
    txt = lambda r: " ".join(r)
    res = dict(first=first[-3:], no_card=none[-1], info_no_card=[x for x in info_none if x.startswith("sd:")], same_card=same[-4:], other_card=other[-4:],
               info=[x for x in info if x.startswith("sd:") or x.startswith("recovery.dat")],
               log=[x.split("] ", 1)[-1] for x in ring.splitlines() if "sd: card" in x or "sd: FAT" in x][-8:],
               log_on_new_card="sd: card inserted" in log2, flash_unchanged=m.flash_now() == fl, violations=m.violations)
    res["pass"] = bool("A.TXT" in txt(first) and none[-1].startswith("ERR no SD card") and "C.TXT" in txt(same) and "A.TXT" in txt(same)
                       and "B.TXT" in txt(other) and "A.TXT" not in txt(other) and any("mounted" in x for x in res["info"])
                       and any("neither" in x for x in res["info"]) and ring.count("sd: card removed") == 2 and ring.count("sd: card inserted") == 2
                       and res["log_on_new_card"] and res["flash_unchanged"] and not m.violations)
    return res


def big(img):
    return img


def t_dump():
    """dump <region> <file>: flash -> SD file, SHA-256 reported; nothing written to the flash"""
    fl = mk_flash(fwm("ok"))
    m = boot(fl, {CMD: b"dump bootloader /BL.BIN\ndump scratch /SC.BIN\nflash sha256 bootloader\nflash sha256 0x100000 0x200\n"})
    r = go(m, max_seconds=1500); log = sdlog(m)
    res = dict(run=r, bootloader_file_ok=sd_read(m.card.img, "BL.BIN") == fl[:0x100000], scratch_file_ok=sd_read(m.card.img, "SC.BIN") == fl[0xFF0000:],
               sha_reported=sha(fl[:0x100000]) in log and sha(fl[0x100000:0x100200]) in log, main_unchanged=m.flash_now()[0x100000:] == fl[0x100000:],
               writes=writes(m), fsck=sd_fsck(m.card.img), violations=m.violations)
    res["pass"] = bool(r == "fwm" and res["bootloader_file_ok"] and res["scratch_file_ok"] and res["sha_reported"] and res["main_unchanged"]
                       and res["writes"] == [("0x2", "0xf0000"), ("0x2", "0xf8000")] and res["fsck"][0] == 0 and not m.violations)
    return res


TESTS = dict(sd_swap=t_sd_swap, boot_log=t_boot_log, no_sd=t_no_sd, fault_in_step=t_fault_in_step, fs_timeout=t_fs_timeout, long_line=t_long_line, cmd_file=t_cmd_file,
             idle_timeout=t_idle_timeout, selftest=t_selftest, selftest_fail=t_selftest_fail, selftest_cut=t_selftest_cut, fault_in_selftest=t_fault_in_selftest,
             guard_direct=t_guard_direct, unknown_args=t_unknown_args, interlocks=t_interlocks, dump=t_dump)

if __name__ == "__main__":
    sys.exit(run_tests(TESTS, "core", sys.argv[1:]))
