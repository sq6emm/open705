#!/usr/bin/env python3
"""POWER key at power-on, the POWER-only menu, the menu from the console, LED codes.
    python3 emu/test_menu.py [test ...]        (tools container, after scripts/build.sh)"""
import os, re, struct, sys
from testlib import *
import svcemu
sys.path.insert(0, os.path.join(HERE, "uimodel"))
from board import Board

CMD = "OPEN705/CMD.TXT"
held = lambda secs: (lambda t: 0 if t < secs else 1)       # POWER down from the reset for <secs>


def mach(flash, files=None, card=True, **kw):
    kw.setdefault("usb", False)
    return Machine(flash, SDCard(mk_sd(files or {})) if card else None, syms(), **kw)


def rises(m, t0, t1):
    return len([e for e in m.led_log if t0 <= e[0] < t1 and e[1] == 1])


def edges(m, t0, t1):
    return len([e for e in m.led_log if t0 <= e[0] < t1])


def wait(m, secs):
    t1 = m.t() + secs
    return m.run(until=lambda: m.t() >= t1, max_seconds=300)


def press(m, secs, after=0.4):
    """POWER down for <secs>, then up; returns when <after> more seconds have passed (or the machine reset / handed over)"""
    t0 = m.t() + 0.05
    m.pwrk = lambda t: 0 if t0 <= t < t0 + secs else 1
    m.stop_at["handover"] = True
    r = m.run(until=lambda: m.t() >= t0 + secs + after, max_seconds=300)
    if r == "stop" and m.phase == "fwm":
        r = m.run(max_insns=3000000, max_seconds=300, chunk=100000)
        return "fwm" if r == "insns" else r
    return r


def menu_lines(m):
    return [l.split("] ", 1)[1] for l in ringlog(m).splitlines() if "] menu:" in l or "] action:" in l]


def t_power_at_start():
    """POWER at power-on: short press = normal start; held 3 s = menu (LED 10 Hz from 3 s); held 10 s = recovery.dat
    (LED 2.5 Hz from 10 s); a key that never comes up ends in the menu"""
    fl = mk_flash(fwm("ok"))
    out = {}
    for name, secs in (("not_pressed", 0), ("held_1s", 1.0), ("held_2_9s", 2.9)):
        m = mach(fl, pwrk=held(secs)); r = go(m)
        out[name] = dict(run=r, confirm=fw_state(m)["confirm_result"], attempts=attempts(m.flash_now()), noted="POWER is held since the start" in sdlog(m) if False else None,
                         violations=m.violations)
        out[name]["ok"] = r == "fwm" and out[name]["confirm"] == 0 and out[name]["attempts"] == (1, 0) and not m.violations
    m = mach(fl, pwrk=held(3.6)); r = go(m); wait(m, 4.5); log = sdlog(m)
    out["held_3_6s"] = dict(run=r, led_edges_3_05_to_3_55=edges(m, 3.05, 3.55), led_solid_before_3s=edges(m, 0.5, 2.95), started=fw_state(m)["entered"],
                            attempts=attempts(m.flash_now()), led_code=var(m, "led_cur_code"), heartbeat_flashes_per_2s=rises(m, m.t() - 4.0, m.t()) / 2,
                            log=[l for l in log.splitlines() if "POWER" in l or "menu:" in l][:4], violations=m.violations)
    o = out["held_3_6s"]
    o["ok"] = bool(r == "menu" and 8 <= o["led_edges_3_05_to_3_55"] <= 11 and o["led_solid_before_3s"] == 0 and not o["started"] and o["attempts"] == (0, 0)
                   and o["led_code"] == 1 and o["heartbeat_flashes_per_2s"] == 1 and "POWER held 3 s: menu forced" in log
                   and "menu: staying in the bootloader (POWER held 3 s)" in log and not m.violations)
    m = mach(fl, card=False, pwrk=held(3.6)); r = go(m); wait(m, 4.5)
    out["held_3_6s_no_card"] = dict(run=r, led_code=var(m, "led_cur_code"), heartbeat_flashes_per_2s=rises(m, m.t() - 4.0, m.t()) / 2, violations=m.violations)
    o = out["held_3_6s_no_card"]; o["ok"] = r == "menu" and o["led_code"] == 2 and o["heartbeat_flashes_per_2s"] == 2 and not m.violations
    m = mach(fl, pwrk=held(11.0)); r = go(m); wait(m, 1.0); log = sdlog(m)
    out["held_11s_no_recovery_file"] = dict(run=r, led_edges_10_1_to_10_9=edges(m, 10.1, 10.9), led_edges_9_to_10=edges(m, 9.0, 10.0), started=fw_state(m)["entered"],
                                            flash_unchanged=m.flash_now() == fl, led_code=var(m, "led_cur_code"),
                                            log=[l for l in log.splitlines() if "recovery" in l][:4], violations=m.violations)
    o = out["held_11s_no_recovery_file"]
    o["ok"] = bool(r == "menu" and 3 <= o["led_edges_10_1_to_10_9"] <= 5 and 18 <= o["led_edges_9_to_10"] <= 21 and not o["started"] and o["flash_unchanged"]
                   and "POWER held 10 s: recovery.dat requested" in log and "not on the card" in log and o["led_code"] == 6 and not m.violations)
    m = mach(fl, pwrk=lambda t: 0, ccnt_step=svcemu.CPU_HZ // 2000); r = go(m)
    out["stuck_key"] = dict(run=r, t_menu=round(m.t(), 1), started=fw_state(m)["entered"], flash_unchanged=m.flash_now() == fl, violations=m.violations)
    o = out["stuck_key"]; o["ok"] = r == "menu" and 60 <= o["t_menu"] < 62 and not o["started"] and o["flash_unchanged"] and not m.violations
    out["pass"] = all(v["ok"] for v in out.values())
    return out


def nav_sequence(ui):
    """the whole menu with the POWER key only; returns what happened"""
    fl = mk_flash(fwm("ok"))
    m = mach(fl, pwrk=held(3.6), ui=ui); r0 = go(m); wait(m, 0.5)
    st = dict(forced=r0)
    for i in range(4): press(m, 0.2)                              # item 1 -> 5
    t0 = m.t(); wait(m, 7.0)
    st["item5_led_flashes_per_period"] = rises(m, t0, t0 + 7.0) / 2    # 5 flashes + pause = 3.5 s
    t0 = m.t() + 0.05; m.pwrk = lambda t: 0 if t0 <= t < t0 + 2.0 else 1
    m.run(until=lambda: m.t() >= t0 + 1.0, max_seconds=60); st["led_at_1_0s_of_hold"] = m.led()
    m.run(until=lambda: m.t() >= t0 + 1.8, max_seconds=60); st["led_at_1_8s_of_hold"] = m.led()
    wait(m, 0.8)                                                  # released at 2.0 s: item 5 (Info) runs
    press(m, 1.1)                                                 # neither short nor long: ignored
    press(m, 0.2)                                                 # -> item 6 (the result page goes away)
    press(m, 0.2)                                                 # -> item 1 (wraps)
    st["before_select"] = dict(started=fw_state(m)["entered"], flash_unchanged=m.flash_now() == fl)
    st["select_item_1"] = press(m, 2.0, after=1.0)
    st["confirm"] = fw_state(m)["confirm_result"]; st["attempts"] = attempts(m.flash_now())
    st["lines"] = menu_lines(m)
    st["violations"] = m.violations
    return st


def t_power_menu():
    """the menu with the POWER key alone - with the screen dark (sub-CPU silent) and with the screen on: short
    press = next, hold 1.5 s = select (LED goes dark when armed), hold 6 s = reboot; every step is logged"""
    dark = nav_sequence(Board(sub_dead=True)); lit = nav_sequence(True)
    want = ["menu: item 2: Install open705", "menu: item 3: Restore ICOM", "menu: item 4: Check recovery", "menu: item 5: Info",
            "menu: item 5 selected: status", "action: info", "action: info -> ok", "menu: POWER press of 1100 ms ignored",
            "menu: item 6: Reboot", "menu: item 1: Start firmware", "menu: item 1 selected: start firmware-main", "action: boot force"]
    def ok(st):
        ls = [re.sub(r"press of \d+ ms", "press of 1100 ms", l) if abs(int((re.search(r"press of (\d+) ms", l) or [0, 1100])[1]) - 1100) <= 20 else l for l in st["lines"]]
        it = iter(ls)
        return bool(st["forced"] == "menu" and st["item5_led_flashes_per_period"] == 5 and st["led_at_1_0s_of_hold"] is True and st["led_at_1_8s_of_hold"] is False
                    and all(any(w in l for l in it) for w in want) and st["before_select"] == dict(started=False, flash_unchanged=True)
                    and st["select_item_1"] == "fwm" and st["confirm"] == 0 and st["attempts"] == (1, 0) and not st["violations"])
    # hold 6 s = reboot; item 6 = reboot
    fl = mk_flash(fwm("ok"))
    m = mach(fl, pwrk=held(3.6), ui=Board(sub_dead=True)); go(m); wait(m, 0.5)
    t0 = m.t() + 0.05; m.pwrk = lambda t: 0 if t0 <= t < t0 + 6.5 else 1
    m.run(until=lambda: m.t() >= t0 + 6.3, max_seconds=120); fast = edges(m, t0 + 6.05, t0 + 6.3)
    r6 = m.run(until=lambda: m.t() >= t0 + 8, max_seconds=120)
    m2 = mach(fl, pwrk=held(3.6), ui=Board(sub_dead=True)); go(m2); wait(m2, 0.5)
    for i in range(5): press(m2, 0.2)
    r_item6 = press(m2, 1.8, after=1.5)
    res = dict(dark=dark, lit=lit, dark_ok=ok(dark), lit_ok=ok(lit), same_log_dark_and_lit=[re.sub(r"\d+ ms", "N ms", l) for l in dark["lines"]] == [re.sub(r"\d+ ms", "N ms", l) for l in lit["lines"]],
               hold_6s=r6, led_edges_after_6s=fast, item_6=r_item6, flash_unchanged=m.flash_now() == fl and m2.flash_now() == fl, violations=m.violations + m2.violations)
    res["pass"] = bool(res["dark_ok"] and res["lit_ok"] and res["same_log_dark_and_lit"] and r6 == "reset:wdt" and fast >= 3 and r_item6 == "reset:wdt"
                       and res["flash_unchanged"] and not res["violations"])
    return res


def t_console_menu():
    """every menu item from the USB console: `menu`, `menu <n>`, next / select / yes / no - the same functions
    as the keys (same log lines), and the item's own command gives the same output"""
    from test_integration import up
    fl, m, h, l, dev = up(fwm("ok"), pwrk=held(3.6))
    norm = lambda ls: [re.sub(r"\d+ ms", "N ms", x) for x in ls]
    lst = l.command("menu")
    via_menu = l.command("menu 5"); direct = l.command("info")
    nxt = [l.command("menu next")[-1] for i in range(2)]              # 5 -> 6 -> 1
    two = l.command("menu 2")                                         # Install open705 (recovery.dat): no file -> ERR
    nxt.append(l.command("menu next")[-1])                            # -> 3
    sel = l.command("menu select")                                    # item 3 (Restore ICOM): asks
    no = l.command("menu no")
    yes_nothing = l.command("menu yes")
    bad = l.command("menu 9"); bad2 = l.command("menu 1 2")
    ask = l.command("menu 3"); wait(m, 21.5)
    after_timeout = l.command("menu yes")
    chk = l.command("menu 4")                                         # Check recovery.dat: no file -> ERR
    log = menu_lines(m)
    f_before = m.flash_now()
    try: start = l.command("menu 1")
    except Exception as e: start = ["(%s)" % e]
    r = go(m, from_menu=True)
    res = dict(list=lst, menu_5_equals_info=norm(via_menu) == norm(direct), next=nxt, select=sel[-1], no=no[-1], yes_without_question=yes_nothing[-1], bad=[bad[-1], bad2[-1]],
               ask=ask[-1], after_timeout=after_timeout[-1], check_without_file=chk[-1], start=start[-1:], run=r, confirm=fw_state(m)["confirm_result"],
               nothing_written_before_start=f_before == fl, log=log, violations=m.violations)
    need = ["menu: item 5 selected: status", "action: info", "menu: item 6: Reboot", "menu: item 1: Start firmware", "menu: item 2 selected", "action: recovery -> FAILED", "menu: item 3: Restore ICOM", "needs a confirmation", "menu: cancelled - nothing done",
            "menu: no confirmation within 20 s", "menu: item 4 selected", "action: recovery dryrun -> FAILED", "menu: item 1 selected", "action: boot force"]
    res["missing_log"] = [n for n in need if not any(n in x for x in log + menu_lines(m))]
    res["pass"] = bool(len([x for x in lst if re.match(r"[ >] \d ", x)]) == 6 and lst[-1] == "OK" and res["menu_5_equals_info"] and via_menu[-1] == "OK"
                       and nxt == ["OK item 6 Reboot", "OK item 1 Start firmware", "OK item 3 Restore ICOM"] and two[-1].startswith("ERR") and "confirm with `menu yes`" in sel[-1] and no[-1] == "OK cancelled"
                       and yes_nothing[-1].startswith("ERR nothing is waiting") and bad[-1].startswith("ERR") and bad2[-1].startswith("ERR")
                       and "confirm with `menu yes`" in ask[-1] and after_timeout[-1].startswith("ERR nothing is waiting") and chk[-1].startswith("ERR")
                       and res["nothing_written_before_start"] and r == "fwm" and res["confirm"] == 0 and not res["missing_log"] and not m.violations)
    return res


def t_led_codes():
    """the heartbeat code in the menu = flashes per 2 s: 1 ok, 2 no card, 3 flash id unexpected, 4 firmware-main
    missing / invalid, 5 three unconfirmed starts, 6 last operation failed"""
    ok = mk_flash(fwm("ok"))
    three = bytearray(mk_flash(fwm("wdt"))); three[0xF0000] = 0xF8                     # three attempts started, none confirmed
    cases = dict(code1=(ok, dict(pwrk=held(3.6)), True, None), code2=(ok, dict(pwrk=held(3.6)), False, None),
                 code3=(ok, dict(pwrk=held(3.6), flash_id=(0xEF, 0x40, 0x18)), True, None), code4=(mk_flash("erased"), {}, True, None),
                 code5=(bytes(three), {}, True, None), code6=(ok, {}, True, {CMD: b"bogus\n"}))
    out = {}
    for name, (fl, kw, card, files) in cases.items():
        m = mach(fl, files, card=card, **kw); r = go(m); wait(m, 0.6); t0 = m.t(); wait(m, 6.0)
        out[name] = dict(run=r, led_code=var(m, "led_cur_code"), flashes_per_2s=rises(m, t0, t0 + 6.0) / 3, flash_unchanged=m.flash_now() == fl, violations=m.violations)
        want = int(name[-1])
        out[name]["ok"] = r == "menu" and out[name]["led_code"] == want and out[name]["flashes_per_2s"] == want and out[name]["flash_unchanged"] and not m.violations
    out["pass"] = all(v["ok"] for v in out.values())
    return out


def t_key_during_operation():
    """a POWER press that begins while a command runs (console) is not taken as a menu action, also when it is
    released only after the command ended; the next press works again"""
    from test_integration import up
    fl, m, h, l, dev = up("dump")
    st = dict(t=None)
    def pw(t):
        if st["t"] is None and len(m.erased) >= 1: st["t"] = t           # the self-test is running
        if st["t"] is None: return 1
        end = st.get("end")
        return 0 if (end is None or t < end + 0.3) else 1
    m.pwrk = pw
    r = l.command("flash selftest")
    st["end"] = m.t(); wait(m, 1.5)
    n1 = len(menu_lines(m))
    press(m, 0.2)
    lines = menu_lines(m)
    res = dict(selftest=r[-1], key_went_down_during_the_test=st["t"] is not None and st["t"] < st["end"], menu_lines_after_release=lines[2:n1],
               next_press=lines[n1:], violations=m.violations)
    res["pass"] = bool(r[-1].startswith("OK") and res["key_went_down_during_the_test"] and n1 == 2 and any("menu: item 2" in x for x in lines[n1:]) and not m.violations)
    return res


def t_stay_in_menu():
    """\\OPEN705\\CMD.TXT = "stay-in-the-menu" (written by the firmware's / diag's `bootmenu`): the bootloader stays in its menu
    WITHOUT a failed operation (LED code 1, no "last operation failed" notice), the file is retired as CMD.DONE; the line wins
    over a `boot` in the same file. Before bootloader 0.6 the unknown line failed the file - the menu came up the same way, as
    "the last operation failed" (LED code 6)"""
    fl = mk_flash(fwm("ok"))
    out = {}
    for name, txt in (("alone", b"stay-in-the-menu\r\n"), ("with_boot", b"stay-in-the-menu\nboot\n")):
        m = mach(fl, {CMD: txt}); r = go(m); wait(m, 0.6); log = sdlog(m)
        out[name] = dict(run=r, led_code=var(m, "led_cur_code"), last_op_failed=var(m, "last_op_failed"), files=names(m), started=fw_state(m)["entered"],
                         log=[l for l in log.splitlines() if "cmd" in l or "menu: staying" in l][-4:], violations=m.violations)
        o = out[name]
        o["ok"] = bool(r == "menu" and o["led_code"] == 1 and o["last_op_failed"] == 0 and "CMD.DONE" in o["files"] and "CMD.ERR" not in o["files"]
                       and not o["started"] and "menu: staying in the bootloader (asked by \\OPEN705\\CMD.TXT)" in log and not m.violations)
    out["pass"] = all(v["ok"] for v in out.values())
    return out


TESTS = dict(power_at_start=t_power_at_start, power_menu=t_power_menu, console_menu=t_console_menu, led_codes=t_led_codes, key_during_operation=t_key_during_operation,
             stay_in_menu=t_stay_in_menu)

if __name__ == "__main__":
    sys.exit(run_tests(TESTS, "menu", sys.argv[1:]))
