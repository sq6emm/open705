#!/usr/bin/env python3
"""The operator's inputs of the product firmware (M1.5): the RT-core's panel events (main/firmware/rtcore/panel.c: EV_KEY PRESS / HOLD at
600 ms / RELEASE, EV_KNOB, EV_TOUCH; main/firmware/rtcore/cw.c: SET_CW / EV_CW) and what the application makes of them (main/firmware/app/input.c
bindings, radio.c actions, lay.c / menu.c screens): group `fw`, suite `fw-input`.

    scripts/dk.sh t-fw-input python3 -u emu/fw/test_fw_input.py [test ...]

Rig: emu/fw/uirig.py (rxrig's receiver rig + constant panorama frames). Every action is checked where it lands: the
application's variables and text rows, the RT-core (the sub-CPU's tuning word fp_words, the IF-DSP words), and the receive-only
rules (test_fw_rx.sane: no TXS / TX word; v12: the TX key with TX not enabled says "TX disabled: not enabled ..." and counts rad_tx_presses).
Settings and the keyer are sent from outside through the image's aux ring pair (fwrig.Port), as the application sends its own."""
import json, os, struct, sys, time
HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
import uirig as U
import rxrig
import fwrig as F
from fwrig import Port

TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
def ok(cond, what, bad):
    if not cond: bad.append(what)

SET_CW = 0x0120
def cw(mode=3, wpm=20, weight=50, ratio=30, reverse=0, debounce=2, practice=1, level=60, pitch=600, dot_mem=1, dash_mem=1):
    return struct.pack("<BBBBBBBBHBB", mode, wpm, weight, ratio, reverse, debounce, practice, level, pitch, dot_mem, dash_mem)
W20_USB2 = 0x2082986C                           # word 20 of USB FIL2 without PBT (test_fw_rx MODES)
def w(s, op): return s.board.ifdsp.p.get(op, 0)
def hz(s): return s.u32("rad_hz")


@test
def t_dial_knobs():
    """main dial: tunes by the step (the SET_FREQ reaches the RT-core: the sub-CPU's tuning word, word 13, EV_STATE); not on the
    MENU screen; STEP tap = next step; a frequency digit tapped = that digit's step; dialdiv=2 (SETTINGS_PUT through the aux ring)
    = 2 counts a step; AF/RF/SQL knob: AF by 1 a count, its push cycles AF -> RF -> SQL (rad_kfn) with the popup, RF / SQL by 4 a
    count (word 23); TWIN PBT: turn = shift (SET_PBT: word 20), push = width, hold = PBT clear (word 20 back)"""
    s = U.session(settle=1.0); bad = []; b = s.board; p = Port(s); res = {}
    ok(hz(s) == 7074000 and s.u32("rad_step") == 100, "start: %d step %d" % (hz(s), s.u32("rad_step")), bad)
    k0 = s.u32("input_ev_knobs")
    U.dial(s, 3)
    a = rxrig.app_state(s)
    ok(hz(s) == 7074300 and b.sub.fp_words[-1] == 7074300 and w(s, 0x13) == 0x13000000 | 70743 and a["hz"] == 7074300 and U.row(s, 1) == "7.074.300",
       "dial +3: %d fp %s 13 %08x state %d row %r" % (hz(s), b.sub.fp_words[-2:], w(s, 0x13), a["hz"], U.row(s, 1)), bad)
    ok(s.u32("input_ev_knobs") > k0, "no EV_KNOB counted", bad)
    U.dial(s, -5)
    ok(hz(s) == 7073800 and b.sub.fp_words[-1] == 7073800, "dial -5: %d fp %s" % (hz(s), b.sub.fp_words[-1:]), bad)
    U.key(s, U.K_MENU); U.dial(s, 4)
    ok(U.screen(s) == "MENU" and hz(s) == 7073800, "dial on the MENU screen tuned: %s %d" % (U.screen(s), hz(s)), bad)
    U.key(s, U.K_EXIT)
    # (20261218, home screen B: no STEP label - the 1 kHz digit of "7.073.800" sets the 1 kHz step)
    xs = [U.i32(s, "ui_freq_x", 4 * i) for i in range(s.u32("ui_freq_n"))]
    U.tap(s, xs[3] + 8, U.MAIN_FREQ[1])
    ok(s.u32("rad_step") == 1000 and "step 1 kHz" in U.row(s, 5), "1 kHz digit tapped: %d %r" % (s.u32("rad_step"), U.row(s, 5)), bad)
    U.dial(s, 1)
    ok(hz(s) == 7074000, "+1 x 1 kHz from 7073800 (on the grid): %d" % hz(s), bad)
    # a digit of the big frequency (20261218: 1 Hz, "7.074.000" = 7 digit cells; ui_freq_x: their x as last drawn, dots not counted): 2 = 10 kHz,
    # 5 = 10 Hz, 6 = 1 Hz (step 10 Hz: the smallest); 0 = the MHz digit: the band target (BAND sheet), not a step
    n = s.u32("ui_freq_n"); xs = [U.i32(s, "ui_freq_x", 4 * i) for i in range(n)]
    res["freq_cells"] = xs
    if n == 7:
        U.tap(s, xs[2] + 8, U.MAIN_FREQ[1])
        ok(s.u32("rad_step") == 10000, "10 kHz digit tapped: step %d" % s.u32("rad_step"), bad)
        U.tap(s, xs[5] + 8, U.MAIN_FREQ[1])
        ok(s.u32("rad_step") == 10, "10 Hz digit tapped: step %d" % s.u32("rad_step"), bad)
        U.tap(s, xs[6] + 6, U.MAIN_FREQ[1])
        ok(s.u32("rad_step") == 10, "1 Hz digit tapped: step %d (want 10, the smallest)" % s.u32("rad_step"), bad)
    else: bad.append("frequency cells: %d (want 7 digits for 7.074.000)" % n)
    ok(U.screen(s) == "MAIN", "a digit tap left MAIN: %s" % U.screen(s), bad)
    # dialdiv 2: 2 counts a step
    st, d, ans = p.call(F.SETTINGS_PUT, F.setting("dialdiv=2"))
    ok(st == F.OK and s.u32("input_dialdiv") == 2, "SETTINGS_PUT dialdiv=2: %s input_dialdiv %d" % (st, s.u32("input_dialdiv")), bad)
    f0 = hz(s); s.u32("rad_step")
    U.dial(s, 2); f1 = hz(s); U.dial(s, 1); f2 = hz(s); U.dial(s, 1); f3 = hz(s)
    ok((f1, f2, f3) == (f0 + 10, f0 + 10, f0 + 20) and b.sub.fp_words[-1] == f0 + 20, "dialdiv 2 (10 Hz step) from %d: +2 -> %d, +1 -> %d, +1 -> %d" % (f0, f1, f2, f3), bad)
    st, d, ans = p.call(F.SETTINGS_PUT, F.setting("dialdiv=9"))
    ok(st == F.ERANGE and s.u32("input_dialdiv") == 2, "dialdiv=9: %s (want ERANGE) input_dialdiv %d" % (st, s.u32("input_dialdiv")), bad)
    st, d, ans = p.call(F.SETTINGS_PUT, F.setting("dialdiv=1"))
    U.dial(s, 1)
    ok(st == F.OK and s.u32("input_dialdiv") == 1 and hz(s) == f3 + 10, "dialdiv=1: %s %d" % (st, hz(s)), bad)
    # AF/RF/SQL (DIAL-B)
    af0 = s.u32("rad_af")                                       # (the start AF: 51 since 20261215v06, unmuted; 0 + MUTE before)
    ok(af0 == 51 and s.u32("rad_muted") == 0, "start AF %d muted %d" % (af0, s.u32("rad_muted")), bad)
    U.knob_af(s, 5)
    ok(s.u32("rad_af") == af0 + 5 and s.u32("rad_kfn") == 0 and s.u32("rad_pop_kind") == 1 and U.row(s, 7).endswith("|AF %d" % (af0 + 5)), "AF +5: AF %d kfn %d pop %d row 7 %r" % (s.u32("rad_af"), s.u32("rad_kfn"), s.u32("rad_pop_kind"), U.row(s, 7)), bad)
    ok(w(s, 0x50) == 0x50808000 | (af0 + 5), "AF +5 unmuted reaches the IF-DSP: word 50 %08x" % w(s, 0x50), bad)
    U.key(s, U.K_AFPUSH)
    ok(s.u32("rad_kfn") == 1 and s.u32("rad_pop_kind") == 2 and U.row(s, 7).endswith("|RF 255"), "push -> RF: kfn %d pop %d row 7 %r" % (s.u32("rad_kfn"), s.u32("rad_pop_kind"), U.row(s, 7)), bad)
    U.knob_af(s, -2)
    ok(s.u32("rad_rf") == 247 and w(s, 0x23) == 0x2300F707 and s.u32("rad_af") == af0 + 5, "RF -2: rf %d word 23 %08x" % (s.u32("rad_rf"), w(s, 0x23)), bad)
    U.key(s, U.K_AFPUSH)
    ok(s.u32("rad_kfn") == 2 and s.u32("rad_pop_kind") == 3 and U.row(s, 7).endswith("|SQL 0"), "push -> SQL: kfn %d pop %d row 7 %r" % (s.u32("rad_kfn"), s.u32("rad_pop_kind"), U.row(s, 7)), bad)
    U.knob_af(s, 1)
    ok(s.u32("rad_sql") == 4 and ">SQL 4" in U.row(s, 8), "SQL +1: sql %d row 8 %r" % (s.u32("rad_sql"), U.row(s, 8)), bad)
    U.knob_af(s, -1)
    U.key(s, U.K_AFPUSH)
    ok(s.u32("rad_kfn") == 0 and s.u32("rad_sql") == 0 and U.row(s, 7).endswith("|AF %d" % (af0 + 5)), "push -> AF: kfn %d sql %d row 7 %r" % (s.u32("rad_kfn"), s.u32("rad_sql"), U.row(s, 7)), bad)
    # TWIN PBT (DIAL-A) in USB FIL2
    ok(w(s, 0x20) == W20_USB2, "word 20 before PBT: %08x" % w(s, 0x20), bad)
    U.knob_pbt(s, 2)
    ok(U.i32(s, "rad_shift") == 50 and U.i32(s, "rad_width") == 0 and w(s, 0x20) not in (0, W20_USB2) and s.u32("rad_pop_kind") == 4,
       "PBT shift +2: shift %d width %d word 20 %08x pop %d" % (U.i32(s, "rad_shift"), U.i32(s, "rad_width"), w(s, 0x20), s.u32("rad_pop_kind")), bad)
    w20_shift = w(s, 0x20)
    U.key(s, U.K_PBT)
    ok(s.u32("rad_pbt_fn") == 1 and "WIDTH" in U.msg(s) and s.u32("rad_pop_kind") == 5, "PBT push: fn %d msg %r pop %d" % (s.u32("rad_pbt_fn"), U.msg(s), s.u32("rad_pop_kind")), bad)
    U.knob_pbt(s, 2)
    ok(U.i32(s, "rad_width") == 2500 and U.i32(s, "rad_shift") == 50 and w(s, 0x20) not in (W20_USB2, w20_shift), "PBT width +2: width %d word 20 %08x" % (U.i32(s, "rad_width"), w(s, 0x20)), bad)
    U.key(s, U.K_PBT, hold=1.0)
    ok(U.i32(s, "rad_width") == 0 and U.i32(s, "rad_shift") == 0 and w(s, 0x20) == W20_USB2 and U.msg(s) == "PBT clear" and s.u32("rad_pbt_fn") == 1,
       "PBT hold: width %d shift %d word 20 %08x msg %r fn %d" % (U.i32(s, "rad_width"), U.i32(s, "rad_shift"), w(s, 0x20), U.msg(s), s.u32("rad_pbt_fn")), bad)
    ok(s.u32("power_reports") > 0, "no EV_POWER from the RT-core (power_reports 0)", bad)          # (Vin on the status bar)
    U.sane(s, bad)
    return dict(passed=not bad, bad=bad, res=res, ev_knobs=s.u32("input_ev_knobs"), ev_keys=s.u32("input_ev_keys"), ev_touch=s.u32("input_ev_touch"))


@test
def t_keys_touch():
    """panel keys: MENU opens MENU, EXIT goes back, M.SCOPE cycles MAIN -> SCOPE -> METER -> ANALOG -> DUAL -> MAIN (v97), SCAN says "SCAN not available yet", VOX says
    "TX disabled" (rad_tx_presses) and nothing transmits; MULTI outside a list = the MULTI pop-up (v24); POWER short =
    its message, held 2 s = "not in this build" (the radio keeps running); MULTI turns / push in BAND (band change), MENU, GROUP,
    CHOICE (Display > Theme taken at once, push = OK; leaving the menu commits by SETTINGS_PUT); touch: BAND tile, MODE key cycles
    the mode (word 22), scope tap = tune there, scope double tap = zoom (rad_span)"""
    s = U.session(settle=1.0); bad = []; b = s.board; res = {}
    k0 = s.u32("ui_keys_seen")
    U.key(s, U.K_MENU)
    ok(U.screen(s) == "MENU", "MENU key: %s" % U.screen(s), bad)
    U.key(s, U.K_EXIT)
    ok(U.screen(s) == "MAIN", "EXIT: %s" % U.screen(s), bad)
    U.key(s, U.K_MSCOPE)
    ok(U.screen(s) == "SCOPE" and s.u32("rad_view") == 1, "M.SCOPE: %s" % U.screen(s), bad)
    U.key(s, U.K_MSCOPE)                                            # (v97: M.SCOPE cycles MAIN -> SCOPE -> METER -> ANALOG -> DUAL -> MAIN)
    ok(U.screen(s) == "METER" and s.u32("rad_scope") == 1 and U.msg(s) == "METER", "M.SCOPE again: %s msg %r (scope %d)" % (U.screen(s), U.msg(s), s.u32("rad_scope")), bad)
    ok(s.u32("ui_keys_seen") - k0 == 8 and s.u32("input_ev_keys") >= 8, "key edges: app %d, RT-core %d" % (s.u32("ui_keys_seen") - k0, s.u32("input_ev_keys")), bad)
    for want in ("ANALOG", "DUAL", "MAIN"):
        U.key(s, U.K_MSCOPE)
        ok(U.screen(s) == want and U.msg(s) == want, "M.SCOPE cycle: %s msg %r (want %s)" % (U.screen(s), U.msg(s), want), bad)
    U.key(s, U.K_SCAN)
    ok(U.msg(s) == "SCAN not available yet" and U.row(s, 5) == "SCAN not available yet", "SCAN: msg %r row 5 %r" % (U.msg(s), U.row(s, 5)), bad)
    tx0 = s.u32("rad_tx_presses")
    U.key(s, U.K_VOX)
    ok(s.u32("rad_tx_presses") == tx0 and U.msg(s) == "VOX not available yet", "VOX (v12: not a TX key): presses %d msg %r" % (s.u32("rad_tx_presses"), U.msg(s)), bad)
    U.key(s, U.K_RIT)
    ok(U.msg(s) == "RIT +0.00" and s.u32("rad_rit") == 1 and s.u32("rad_tx_presses") == tx0, "RIT short (20261218: RIT on): msg %r" % U.msg(s), bad)
    U.key(s, U.K_RIT, hold=1.0)
    ok(s.u32("rad_tx_presses") == tx0 and U.msg(s) == "RIT/dTX +0.00" and s.u32("rad_dtx") == 1, "RIT held (20261218: dTX on): presses %d msg %r" % (s.u32("rad_tx_presses"), U.msg(s)), bad)
    U.key(s, U.K_RIT); U.key(s, U.K_RIT, hold=1.0)                 # (both off again: MULTI tunes below)
    ok(s.u32("rad_rit") == 0 and s.u32("rad_dtx") == 0 and U.msg(s) == "dTX off", "RIT / dTX off: msg %r" % U.msg(s), bad)
    U.tap(s, 454, 11)                                               # 20261218 (owner: no TX tag on home screen B): the battery there, no action
    ok(s.u32("rad_tx_presses") == tx0 and U.screen(s) == "MAIN", "top right corner of MAIN: presses %d %s (want no TX key there)" % (s.u32("rad_tx_presses"), U.screen(s)), bad)
    U.key(s, U.K_CALL)                                              # CALL = MOX (v04): TX not enabled (power-on)
    ok(s.u32("rad_tx_presses") == tx0 + 1 and U.msg(s).startswith("TX disabled: not enabled"), "CALL: presses %d msg %r" % (s.u32("rad_tx_presses"), U.msg(s)), bad)
    U.key(s, U.K_MULTI)                                             # (v24: the MULTI pop-up - t_v24_keys; EXIT closes it)
    ok(s.u32("rad_mpop") == 1, "MULTI push on MAIN: pop-up %d" % s.u32("rad_mpop"), bad)
    U.key(s, U.K_EXIT)
    U.key(s, U.K_SPEECH, hold=1.0)
    ok(U.msg(s) == "LOCK not available yet" and s.u32("rad_mpop") == 0, "SPEECH held (LOCK): %r pop-up %d" % (U.msg(s), s.u32("rad_mpop")), bad)
    f0 = hz(s); st0 = s.u32("rad_step")
    U.multi(s, 1)                                                   # v02: a turn with the pop-up closed tunes by the MULTI step (Auto = 10 x step), never opens it
    ok(s.u32("rad_mpop") == 0 and hz(s) == f0 - f0 % (10 * st0) + 10 * st0, "MULTI +1 on MAIN (pop-up closed: +10 x step %d): %d -> %d pop-up %d" % (st0, f0, hz(s), s.u32("rad_mpop")), bad)
    U.multi(s, -2)
    ok(s.u32("rad_mpop") == 0 and hz(s) == f0 - f0 % (10 * st0) - 10 * st0, "MULTI -2 on MAIN: %d pop-up %d" % (hz(s), s.u32("rad_mpop")), bad)
    U.multi(s, 1)
    ok(hz(s) == f0 - f0 % (10 * st0), "MULTI +1 back on the grid: %d" % hz(s), bad)
    U.power_key(s, 0.3)
    ok(U.msg(s) == "POWER: hold to switch off", "POWER short: %r" % U.msg(s), bad)
    # (v08: POWER held 2 s = power off into deep standby: tested in fw-power, not here - the session goes on)
    # MULTI in BAND: 40 m selected, +2 = 20 m, push = go
    U.tap(s, *U.MAIN_BANDT)
    ok(U.screen(s) == "BAND" and s.u32("rad_sel") == 4, "band target (MHz digits): %s sel %d" % (U.screen(s), s.u32("rad_sel")), bad)
    U.multi(s, 2)
    ok(s.u32("rad_sel") == 6, "MULTI +2 in BAND: sel %d" % s.u32("rad_sel"), bad)
    U.multi(s, -1); U.multi(s, 1)
    U.key(s, U.K_MULTI)
    a = rxrig.app_state(s)
    ok(U.screen(s) == "MAIN" and hz(s) == 14200000 and b.sub.fp_words[-1] == 14200000 and a["band"] == 6 and " 20m " in U.row(s, 0), "MULTI push in BAND: %s %d fp %s state %s row %r" % (U.screen(s), hz(s), b.sub.fp_words[-1:], a, U.row(s, 0)), bad)
    # touch: BAND tile 40 m (the band's register: 7.074 USB as left)
    U.tap(s, *U.MAIN_BANDT); U.tap(s, *U.BAND_TILE[4])
    ok(U.screen(s) == "MAIN" and hz(s) == 7074000 and b.sub.fp_words[-1] == 7074000 and s.u32("rad_mode") == 1, "40 m tile: %s %d mode %d" % (U.screen(s), hz(s), s.u32("rad_mode")), bad)
    # MULTI in MENU / GROUP / CHOICE
    c0 = s.u32("set_commits")
    U.key(s, U.K_MENU); U.multi(s, 2); sel2 = s.u32("rad_sel"); U.multi(s, -2)
    ok(U.screen(s) == "MENU" and sel2 == 2 and s.u32("rad_sel") == 0, "MULTI in MENU: +2 -> %d, -2 -> %d" % (sel2, s.u32("rad_sel")), bad)
    U.key(s, U.K_MULTI)
    ok(U.screen(s) == "GROUP" and s.u32("set_grp") == 0 and U.row(s, 0) == "MENU > Display (1/2)", "MULTI push in MENU: %s grp %d %r" % (U.screen(s), s.u32("set_grp"), U.row(s, 0)), bad)
    U.multi(s, 1)
    ok(s.u32("rad_sel") == 1, "MULTI +1 in GROUP: sel %d" % s.u32("rad_sel"), bad)
    U.key(s, U.K_MULTI)
    ok(U.screen(s) == "CHOICE" and s.u32("rad_sel") == 0 and U.row(s, 0) == "CHOOSE Display > Theme (1/1)", "MULTI push in GROUP: %s sel %d %r" % (U.screen(s), s.u32("rad_sel"), U.row(s, 0)), bad)
    U.multi(s, 1)
    ok(s.u32("rad_sel") == 1 and s.u32("rad_theme") == 1 and U.row(s, 2) == "NIGHT *", "MULTI +1 in CHOICE: sel %d theme %d %r" % (s.u32("rad_sel"), s.u32("rad_theme"), U.row(s, 2)), bad)
    U.key(s, U.K_MULTI)
    ok(U.screen(s) == "GROUP" and s.u32("rad_theme") == 1 and U.row(s, 2) == "Theme NIGHT", "MULTI push in CHOICE (OK): %s theme %d %r" % (U.screen(s), s.u32("rad_theme"), U.row(s, 2)), bad)
    U.key(s, U.K_EXIT); U.key(s, U.K_EXIT)
    ok(U.screen(s) == "MAIN" and s.u32("set_commits") == c0 + 1 and s.u32("set_dirty") == 0 and U.msg(s) == "settings saved",
       "leaving the menu: %s commits %d dirty %d msg %r" % (U.screen(s), s.u32("set_commits") - c0, s.u32("set_dirty"), U.msg(s)), bad)
    s.run_for(1.5)                                  # 20261216v03: the first-ever EEPROM commit (EEPORIG.BIN), 0.5 s after leaving the menu, holds the loop ~0.5 s
    # touch: the mode chip -> the mode picker -> a tile (20261218: tile index = the mode, MODE.LAY order)
    modes = []
    for want_m, want22 in ((2, 0x22020213), (6, 0x220A0A13), (7, None), (0, 0x22010113), (1, 0x22000013)):
        U.tap(s, *U.MAIN_MODE); ok(U.screen(s) == "MODE", "mode chip: %s" % U.screen(s), bad)
        U.tap(s, *U.MODE_TILE[want_m]); s.run_for(0.2)
        ok(U.screen(s) == "MAIN", "mode tile: %s (want back home)" % U.screen(s), bad)
        modes.append((s.u32("rad_mode"), "%08x" % w(s, 0x22)))
        ok(s.u32("rad_mode") == want_m and (want22 is None or w(s, 0x22) == want22), "MODE tap: mode %d word 22 %08x, want %d %s" % (s.u32("rad_mode"), w(s, 0x22), want_m, want22 and "%08x" % want22), bad)
    res["modes"] = modes
    ok(rxrig.app_state(s)["mode"] == F.MODE["USB"] and U.row(s, 0).startswith("A 40m  USB"), "mode cycle back to USB: %s %r" % (rxrig.app_state(s), U.row(s, 0)), bad)
    # 20261218 USB-D: tile 10 = the data mode (API 11), FIL1 (3.0 kHz), the receive data profile (AGC FAST, NB / NR off); the USB tile =
    # USB with the filter of before (FIL2) and the operator's AGC again
    fil0, agc0 = rxrig.app_state(s)["filter"], s.u32("rad_agc")
    U.tap(s, *U.MAIN_MODE); U.tap(s, *U.MODE_TILE[10]); s.run_for(0.4)
    a = rxrig.app_state(s)
    ok(U.screen(s) == "MAIN" and s.u32("rad_mode") == 10 and a["mode"] == 11 and a["filter"] == 1 and w(s, 0x22) == 0x22000013 and (a["flags"] >> 8) & 3 == 1
       and s.u32("rad_agc") == 1 and U.row(s, 0).startswith("A 40m  USB-D FIL1 AGC-F"), "USB-D tile: %s mode %d state %s word 22 %08x agc %d row %r" % (U.screen(s), s.u32("rad_mode"), a, w(s, 0x22), s.u32("rad_agc"), U.row(s, 0)), bad)
    U.tap(s, *U.MAIN_MODE); U.tap(s, *U.MODE_TILE[1]); s.run_for(0.4)
    a = rxrig.app_state(s)
    ok(s.u32("rad_mode") == 1 and a["mode"] == F.MODE["USB"] and a["filter"] == fil0 and s.u32("rad_agc") == agc0, "USB tile after USB-D: mode %d state %s agc %d (want FIL%d, AGC %d)" % (s.u32("rad_mode"), a, s.u32("rad_agc"), fil0, agc0), bad)
    # v31 (owner 2026-12-18): FM entered = narrow FM (FIL2), whatever filter the mode before had (USB FIL1 here); wide FM (FIL1) only
    # when chosen on the filter sheet
    U.tap(s, *U.MAIN_FIL); U.tap(s, *U.FIL_TILE[0]); s.run_for(0.4)
    ok(rxrig.app_state(s)["filter"] == 1, "USB FIL1 chosen: %s" % rxrig.app_state(s), bad)
    U.tap(s, *U.MAIN_MODE); U.tap(s, *U.MODE_TILE[7]); s.run_for(0.4)
    a = rxrig.app_state(s)
    ok(s.u32("rad_mode") == 7 and a["mode"] == F.MODE["FM"] and a["filter"] == 2, "FM tile after USB FIL1: mode %d state %s (want FM FIL2 = narrow)" % (s.u32("rad_mode"), a), bad)
    U.tap(s, *U.MAIN_FIL); U.tap(s, *U.FIL_TILE[0]); s.run_for(0.4)
    ok(rxrig.app_state(s)["filter"] == 1, "wide FM (FIL1) chosen on the sheet: %s" % rxrig.app_state(s), bad)
    U.tap(s, *U.MAIN_FIL); U.tap(s, *U.FIL_TILE[1]); s.run_for(0.4)
    U.tap(s, *U.MAIN_MODE); U.tap(s, *U.MODE_TILE[1]); s.run_for(0.4)
    ok(s.u32("rad_mode") == 1, "USB tile after FM: mode %d" % s.u32("rad_mode"), bad)
    # touch: the scope strip (x 0..479 = the span 48 kHz around the dial: x 300 = +6 kHz)
    s.run_for(0.5)
    U.tap(s, 300, 200, hold=0.15, after=0.6)
    # x 300 = bin 150 = +6000 Hz; the touch model's calibration may give x 299 (bin 149: +5800): one bin (200 Hz) of tolerance
    f = hz(s); lg = [l for l in U.app_log(s) if "tuned from the scope" in l]
    ok(abs(f - 7080000) <= 200 and f % 100 == 0 and b.sub.fp_words[-1] == f and lg and lg[-1].endswith("to %d Hz" % f), "scope tap: %d fp %s log %s" % (f, b.sub.fp_words[-1:], lg[-1:]), bad)
    # (note, not failed: scope_tune() says "tuned from the scope ..." and then rad_set_freq() clears rad_msg, so the operator never
    # sees that line - main/firmware/app/input.c scope_tune, as in main/diag/m_radio_ui.c)
    res["scope_tap_msg_shown"] = U.msg(s)
    z0 = s.u32("rad_zoom_events")
    # (20261218v25: the second tap 0.2 s after the first one's release, was 0.12 s: the first tap retunes and the redraw that follows holds
    # the main loop up to ~0.1 s, so a 80 ms press started 0.12 s after the release fell into it or not by a few ms of phase - the 2 s
    # operating-state update moved that phase. Still a double tap: 0.28 s from release to release, the window is 0.4 s)
    U.tap(s, 240, 200, hold=0.08, after=0.2); U.tap(s, 240, 200, hold=0.08, after=0.6)
    ok(s.u32("rad_span") == 1 and s.u32("rad_zoom_events") == z0 + 1 and U.row(s, 2).startswith("SPAN 24 kHz"), "scope double tap: span %d zooms %d row 2 %r" % (s.u32("rad_span"), s.u32("rad_zoom_events") - z0, U.row(s, 2)), bad)
    ok(s.u32("input_ev_touch") > 20, "EV_TOUCH counted: %d" % s.u32("input_ev_touch"), bad)
    U.sane(s, bad)
    return dict(passed=not bad, bad=bad, res=res, tx_presses=s.u32("rad_tx_presses"), ev_keys=s.u32("input_ev_keys"), ev_touch=s.u32("input_ev_touch"))


@test
def t_mscope_cycle():
    """v97 (owner 2026-12-22): M.SCOPE short press cycles the view screens; with the panorama off SCOPE is skipped (MAIN -> METER); from a
    non-view screen (MENU) M.SCOPE opens SCOPE as before (the panorama started); held = DIGI unchanged, again = home; the MODE sheet has
    no METER tile (12 tiles: m0..m12 without m13)"""
    s = U.session(settle=1.0); bad = []
    s.m.call("rad_scope_set", 0); s.run_for(0.5)
    ok(s.u32("rad_scope") == 0, "panorama not off: %d" % s.u32("rad_scope"), bad)
    U.key(s, U.K_MSCOPE)
    ok(U.screen(s) == "METER" and U.msg(s) == "METER", "panorama off, MAIN -> %s msg %r (want METER, SCOPE skipped)" % (U.screen(s), U.msg(s)), bad)
    U.key(s, U.K_MENU)
    ok(U.screen(s) == "MENU", "MENU: %s" % U.screen(s), bad)
    U.key(s, U.K_MSCOPE); s.run_for(0.5)
    ok(U.screen(s) == "SCOPE" and s.u32("rad_scope") == 1, "from MENU: %s scope %d (want SCOPE, started)" % (U.screen(s), s.u32("rad_scope")), bad)
    U.key(s, U.K_MSCOPE, hold=1.0)
    ok(U.screen(s) == "DIGI", "M.SCOPE held: %s (want DIGI)" % U.screen(s), bad)
    U.key(s, U.K_MSCOPE, hold=1.0)
    ok(U.screen(s) == "MAIN", "M.SCOPE held again: %s (want home)" % U.screen(s), bad)
    U.tap(s, *U.MAIN_MODE); s.run_for(0.3)
    ok(U.screen(s) == "MODE" and not any("METER" in r for r in U.rows(s)), "MODE sheet: %s, METER tile present: %r" % (U.screen(s), [r for r in U.rows(s) if "METER" in r]), bad)
    U.sane(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_mode_key():
    """(owner 2026-12-18: the MODE key works the same everywhere) on SCOPE the MODE key shows the mode in use and opens the MODE sheet;
    a tile = that mode and back to SCOPE (the screen it was opened from, not home); the mode label at the top opens it too; EXIT
    closes it back to SCOPE"""
    s = U.session(settle=1.0); bad = []
    U.key(s, U.K_MSCOPE); s.run_for(0.5)
    ok(U.screen(s) == "SCOPE", "M.SCOPE: %s" % U.screen(s), bad)
    U.tap(s, *U.MAIN_MODE)                                          # (20261222v95: SCOPE has home's header - the mode chip)
    ok(U.screen(s) == "MODE", "SCOPE mode chip: %s (want the MODE sheet)" % U.screen(s), bad)
    U.tap(s, *U.MODE_TILE[2]); s.run_for(0.2)
    ok(U.screen(s) == "SCOPE" and s.u32("rad_mode") == 2, "a tile: %s mode %d (want SCOPE, CW)" % (U.screen(s), s.u32("rad_mode")), bad)
    U.tap(s, *U.MAIN_FIL)
    ok(U.screen(s) == "FILTER", "SCOPE filter chip: %s (want the FILTER sheet)" % U.screen(s), bad)
    U.key(s, U.K_EXIT)
    ok(U.screen(s) == "SCOPE", "EXIT on the sheet: %s (want SCOPE)" % U.screen(s), bad)
    U.tap(s, *U.MAIN_BANDT)
    ok(U.screen(s) == "BAND", "SCOPE band target: %s (want the BAND sheet)" % U.screen(s), bad)
    U.key(s, U.K_EXIT)
    ok(U.screen(s) == "SCOPE", "EXIT on the BAND sheet: %s (want SCOPE)" % U.screen(s), bad)
    return dict(passed=not bad, bad=bad)


@test
def t_scope_chips():
    """20261222v95: the value chips of SCOPE (home-screen style, values only): AGC (tap = next, hold = off), P.AMP (tap = the pre-amplifier,
    hold = ATT; off = the name dimmed), span (tap = next, hold = the history speed), 2D / 3D (tap = the view, hold = REF); the chips' captions
    follow (row 3), the scope's header row (row 2) too"""
    s = U.session(settle=1.0); bad = []
    U.key(s, U.K_MSCOPE); s.run_for(0.5)
    ok(U.screen(s) == "SCOPE" and U.row(s, 3) == "USB 2.4k AGC M P.AMP 48k 2D", "SCOPE chips: %r" % U.row(s, 3), bad)
    agc0, r0 = s.u32("rad_agc"), U.row(s, 3)
    U.tap(s, *U.SCOPE_AGC); s.run_for(0.3)
    ok(s.u32("rad_agc") != agc0 and U.row(s, 3) != r0 and U.row(s, 3).split()[2] == "AGC", "AGC tap: %d -> %d row %r" % (agc0, s.u32("rad_agc"), U.row(s, 3)), bad)
    U.long_tap(s, *U.SCOPE_AGC); s.run_for(0.3)
    ok(s.u32("rad_agc") == 0 and "AGC off" in U.row(s, 3), "AGC hold: %d row %r" % (s.u32("rad_agc"), U.row(s, 3)), bad)
    U.tap(s, *U.SCOPE_PAMP); s.run_for(0.5)
    ok("P.AMP1" in U.row(s, 3) or "P.AMP2" in U.row(s, 3), "P.AMP tap: row %r" % U.row(s, 3), bad)
    U.tap(s, *U.SCOPE_PAMP); s.run_for(0.5)
    U.tap(s, *U.SCOPE_PAMP); s.run_for(0.5)
    sp0 = s.u32("rad_span")
    U.tap(s, *U.SCOPE_SPAN); s.run_for(0.3)
    ok(s.u32("rad_span") != sp0 and U.row(s, 3).split()[-2] != "48k" and not U.row(s, 2).startswith("SPAN 48 kHz"), "span tap: %d -> %d rows %r %r" % (sp0, s.u32("rad_span"), U.row(s, 2), U.row(s, 3)), bad)
    U.tap(s, *U.SCOPE_VIEW); s.run_for(0.3)
    ok(s.u32("rad_scope3d") == 1 and U.row(s, 3).endswith(" 3D"), "view tap: 3d %d row %r" % (s.u32("rad_scope3d"), U.row(s, 3)), bad)
    ref0 = U.i32(s, "rad_scope_ref")
    U.long_tap(s, *U.SCOPE_VIEW); s.run_for(0.3)
    ok(U.i32(s, "rad_scope_ref") != ref0 and s.u32("rad_scope3d") == 1, "view hold: REF %d -> %d" % (ref0, U.i32(s, "rad_scope_ref")), bad)
    return dict(passed=not bad, bad=bad)


@test
def t_cw_practice():
    """SET_CW (o705_cw, 0x0120) through the aux ring: ACK OK for a valid keyer; EINVAL for every field out of range (mode 4, wpm 4 /
    51, weight 24, ratio 46, debounce 11, practice 2, level 101, pitch 299 / 901, reverse / dot_mem / dash_mem 2); practice on: the KEY jack's tip (AN4)
    closed -> the side tone (word 44 tt 00 00: the beep oscillator, or word 00 bit 21 when the IF-DSP has its own) on and off
    with the keyer, EV_CW in the application (cw_key_down, "TX disabled - practice" on the message line); practice off -> no more
    tone; never anything that transmits"""
    s = U.session(settle=0.5); bad = []; b = s.board; p = Port(s); res = {}
    b.adc.an[4] = b.adc.an[5] = 1023                                # KEY jack: nothing plugged (pull-ups)
    s.run_for(0.2)
    for what, kw in (("mode 4", dict(mode=4)), ("wpm 4", dict(wpm=4)), ("wpm 51", dict(wpm=51)), ("weight 24", dict(weight=24)), ("ratio 46", dict(ratio=46)),
                     ("debounce 11", dict(debounce=11)), ("practice 2", dict(practice=2)), ("level 101", dict(level=101)), ("pitch 299", dict(pitch=299)),
                     ("pitch 901", dict(pitch=901)), ("reverse 2", dict(reverse=2)), ("dot_mem 2", dict(dot_mem=2)), ("dash_mem 2", dict(dash_mem=2))):
        st, d, ans = p.call(SET_CW, cw(**dict(dict(practice=0), **kw)))      # (practice off: a wrongly taken one changes nothing)
        # FW BUG (main/firmware/rtcore/cw.c cw_set): reverse / dot_mem / dash_mem are folded to 0 / 1 (`s->reverse ? 1 : 0`) BEFORE cw_cfg_check, so
        # 2..255 are taken as 1 (ACK OK) although docs/API.md says EINVAL outside the cw_cfg_check ranges (cw_keyer.c: > 1 = -5)
        tag = "FW BUG: " if what[:3] in ("rev", "dot", "das") else ""
        ok(st == F.EINVAL, "%sSET_CW %s: %s, want EINVAL" % (tag, what, st if st is None else F.ST_NAME[st]), bad)
    st, d, ans = p.call(SET_CW, b"\0" * 4)
    ok(st == F.EINVAL, "SET_CW short payload: %s, want EINVAL" % st, bad)
    n0 = len(b.beeps); m0 = len(b.dspfpga.words)
    st, d, ans = p.call(SET_CW, cw(practice=1, wpm=20))
    ok(st == F.OK and "cw: practice on" in s.ram_log(), "SET_CW practice on: %s" % st, bad)
    s.run_for(0.3)
    ok(not [x for x in b.dspfpga.words[m0:] if x >> 24 == 0x44 and x & 0xFF0000], "a tone before the key was closed", bad)
    downs = []
    b.adc.an[4] = 100                                               # tip closed: dots
    for i in range(50):
        s.run_for(0.01); downs.append(U.i32(s, "cw_key_down"))
    b.adc.an[4] = 1023
    s.run_for(0.6)
    w44 = [x for x in b.dspfpga.words[m0:] if x >> 24 == 0x44]
    w00 = [x for x in b.dspfpga.words[m0:] if x >> 24 == 0x00 and x & 0x200000]
    res.update(beeps=len(b.beeps) - n0, w44=["%08x" % x for x in w44[:6]], stone_words=len(w00), key_down_samples=sum(1 for x in downs if x), cw_text=U.cstr(s, "cw_text", 24))
    ok(w44 and (w44[0] >> 16) & 0xFF == 60 or w00, "no side tone: word 44 %s, word 00 bit 21 %d" % (res["w44"], len(w00)), bad)
    ok(not w44 or (len(b.beeps) - n0 >= 2 and w44[-1] == 0x44000000), "beeps %d, last word 44 %s (want off at the end)" % (len(b.beeps) - n0, w44[-1:] and "%08x" % w44[-1]), bad)
    ok(any(downs) and U.i32(s, "cw_key_down") == 0, "EV_CW: cw_key_down never 1 while the tip was closed (%s) or still 1 after (%d)" % (downs[:20], U.i32(s, "cw_key_down")), bad)
    ok(U.msg(s).startswith("TX disabled - practice"), "message line: %r" % U.msg(s), bad)
    st, d, ans = p.call(SET_CW, cw(practice=0))
    m1 = len(b.dspfpga.words)
    b.adc.an[4] = 100; s.run_for(0.4); b.adc.an[4] = 1023; s.run_for(0.2)
    ok(st == F.OK and "cw: practice off" in s.ram_log() and not [x for x in b.dspfpga.words[m1:] if x >> 24 == 0x44 and x & 0xFF0000], "practice off: %s, words %s" % (st, ["%08x" % x for x in b.dspfpga.words[m1:] if x >> 24 == 0x44]), bad)
    U.sane(s, bad)
    return dict(passed=not bad, bad=bad, res=res)


FN_TILE = [U.centre(2 + 96 * (i % 5), 30 if i < 5 else 132, 92, 98) for i in range(10)]   # FUNC.LAY (v24)

@test
def t_v24_keys():
    """v24 (owner 2026-12-14: MULTI ... context menu, FUNCTION, QUICK and M.SCOPE): FUNCTION = the FUNC tiles (MULTI turn selects,
    MULTI push runs the selected one: NB on; a tile tap runs its function: NR on; FUNCTION again = back, the dial does not tune there);
    QUICK = the GROUP list on the QUICK items (RF power first; QUICK again = back); MULTI push on MAIN = the pop-up (RF power, Mic gain,
    Filter, AGC): MULTI turns change the selected row in place (RF power +3, FIL2 -> FIL3: the IF-DSP's mode word), push = the next
    row, after the last closed and the changes kept (set_commits); drawn over the screen (rad_pop_renders); a touch closes it doing
    nothing else; 10 s idle closes it; on SCOPE its rows are Span / REF / 2D-3D (turn = the span); M.SCOPE with the scope OFF starts
    it AND opens SCOPE (v23: only started)"""
    s = U.session(settle=1.0); bad = []; b = s.board; res = {}
    # FUNCTION
    U.key(s, U.K_FUNCTION)
    ok(U.screen(s) == "FUNC" and s.u32("rad_sel") == 0, "FUNCTION: %s sel %d" % (U.screen(s), s.u32("rad_sel")), bad)
    f0 = hz(s); U.dial(s, 3)
    ok(hz(s) == f0, "the dial tuned on FUNCTION: %d -> %d" % (f0, hz(s)), bad)
    U.multi(s, 2)
    ok(s.u32("rad_sel") == 2, "MULTI +2 on FUNCTION: sel %d" % s.u32("rad_sel"), bad)
    nb0 = s.u32("rad_nb"); U.key(s, U.K_MULTI)
    ok(s.u32("rad_nb") == (not nb0) and U.screen(s) == "FUNC", "MULTI push on tile 2 (NB): %d -> %d, %s" % (nb0, s.u32("rad_nb"), U.screen(s)), bad)
    nr0 = s.u32("rad_nr"); U.tap(s, *FN_TILE[3])
    ok(s.u32("rad_nr") == (not nr0) and s.u32("rad_sel") == 3, "NR tile tapped: %d -> %d sel %d" % (nr0, s.u32("rad_nr"), s.u32("rad_sel")), bad)
    U.tap(s, *FN_TILE[3]); U.tap(s, *FN_TILE[2])                    # (both off again)
    U.key(s, U.K_FUNCTION)
    ok(U.screen(s) == "MAIN", "FUNCTION again: %s" % U.screen(s), bad)
    # QUICK (set_grp G_QUICK = G_N: 16 since 20261219 - the 16th group MENU > APRS; PMR / FM tones went into existing groups, no 17th; 15 with MENU > Spots)
    U.key(s, U.K_QUICK)
    ok(U.screen(s) == "GROUP" and s.u32("set_grp") == 16 and U.row(s, 0).startswith("MENU > QUICK (1/3)") and U.row(s, 1).startswith("RF power"),
       "QUICK: %s grp %d rows %r %r" % (U.screen(s), s.u32("set_grp"), U.row(s, 0), U.row(s, 1)), bad)
    res["quick_rows"] = U.rows(s)[:6]
    U.key(s, U.K_QUICK)
    ok(U.screen(s) == "MAIN", "QUICK again: %s" % U.screen(s), bad)
    U.key(s, U.K_MENU)
    ok(U.screen(s) == "MENU" and s.u32("rad_sel") == 0, "MENU after QUICK: %s sel %d (want 0, not the QUICK group)" % (U.screen(s), s.u32("rad_sel")), bad)
    U.key(s, U.K_EXIT)
    # the MULTI pop-up on MAIN
    c0 = s.u32("set_commits"); r0 = s.u32("rad_pop_renders"); p0 = s.u32("rad_tx_pct"); fil0 = s.u32("rad_fil")
    U.key(s, U.K_MULTI)
    ok(s.u32("rad_mpop") == 1 and U.screen(s) == "MAIN" and s.u32("rad_pop_renders") > r0, "MULTI push: pop-up %d %s renders %d" % (s.u32("rad_mpop"), U.screen(s), s.u32("rad_pop_renders") - r0), bad)
    U.multi(s, 3)
    ok(s.u32("rad_tx_pct") == p0 + 3, "MULTI +3 on RF power: %d -> %d" % (p0, s.u32("rad_tx_pct")), bad)
    U.key(s, U.K_MULTI); U.key(s, U.K_MULTI)                        # -> Mic gain -> Filter
    w20 = w(s, 0x20)
    U.multi(s, 1)
    ok(fil0 == 2 and s.u32("rad_fil") == 3 and w(s, 0x20) != w20, "MULTI +1 on Filter: FIL%d -> FIL%d word 20 %08x -> %08x" % (fil0, s.u32("rad_fil"), w20, w(s, 0x20)), bad)
    U.multi(s, 5)
    ok(s.u32("rad_fil") == 3, "Filter stops at FIL3: FIL%d" % s.u32("rad_fil"), bad)
    U.multi(s, -1)
    U.key(s, U.K_MULTI); U.key(s, U.K_MULTI)                        # -> AGC -> closed
    ok(s.u32("rad_mpop") == 0 and s.u32("set_commits") == c0 + 1 and s.u32("set_dirty") == 0, "after the last row: pop-up %d commits %d dirty %d" % (s.u32("rad_mpop"), s.u32("set_commits") - c0, s.u32("set_dirty")), bad)
    ok(s.u32("rad_fil") == 2, "Filter back to FIL2: FIL%d" % s.u32("rad_fil"), bad)
    U.key(s, U.K_MULTI); f0 = hz(s)                                 # (v02: only a push opens it)
    U.tap(s, 240, 60)                                               # (the frequency: would set a step)
    ok(s.u32("rad_mpop") == 0 and hz(s) == f0 and U.screen(s) == "MAIN" and s.u32("rad_tx_pct") == p0 + 3, "a touch: pop-up %d %d %s pct %d" % (s.u32("rad_mpop"), hz(s), U.screen(s), s.u32("rad_tx_pct")), bad)
    U.key(s, U.K_MULTI); s.run_for(2.0)
    ok(s.u32("rad_mpop") == 0, "1.5 s idle (v03): pop-up %d" % s.u32("rad_mpop"), bad)
    # the pop-up on SCOPE: Span / REF / 2D-3D
    U.key(s, U.K_MSCOPE)
    ok(U.screen(s) == "SCOPE", "M.SCOPE: %s" % U.screen(s), bad)
    sp0 = s.u32("rad_span")
    U.key(s, U.K_MULTI); U.multi(s, -1)
    ok(s.u32("rad_mpop") == 1 and s.u32("rad_span") != sp0, "SCOPE pop-up: span %d -> %d" % (sp0, s.u32("rad_span")), bad)
    U.multi(s, 1)
    U.key(s, U.K_EXIT)
    ok(s.u32("rad_mpop") == 0 and U.screen(s) == "SCOPE" and s.u32("rad_span") == sp0, "EXIT: pop-up %d %s span %d" % (s.u32("rad_mpop"), U.screen(s), s.u32("rad_span")), bad)
    # v02: the time-out (v03: 1.5 s) with realistic background (scope frames flowing on SCOPE, the RT-core's key polls, the main dial and AF
    # knob turned): only MULTI (push / turn) is activity; the pop-up must close 10 s after the last MULTI
    fr0 = s.u32("rad_scope_frames"); to0 = s.u32("rad_mpop_timeouts")
    U.key(s, U.K_MULTI)
    ok(s.u32("rad_mpop") == 1, "SCOPE: MULTI push opens: %d" % s.u32("rad_mpop"), bad)
    U.multi(s, 1); U.multi(s, -1); tm = s.m.t()                     # (MULTI activity: span there and back; v03 1.5 s time-out)
    U.dial(s, 2); U.knob_af(s, 1); U.knob_af(s, -1)                 # (no activity for the pop-up)
    s.run_for(max(0.05, 1.2 - (s.m.t() - tm)))
    ok(s.u32("rad_mpop") == 1, "SCOPE: still open 1.2 s after the last MULTI (the dial / AF turned meanwhile): %d" % s.u32("rad_mpop"), bad)
    s.run_for(max(0.05, 1.8 - (s.m.t() - tm)))
    ok(s.u32("rad_mpop") == 0 and s.u32("rad_mpop_timeouts") == to0 + 1 and s.u32("rad_scope_frames") > fr0 + 20,
       "SCOPE: closed by the time-out 1.8 s after the last MULTI: pop-up %d time-outs %d frames %d" % (s.u32("rad_mpop"), s.u32("rad_mpop_timeouts") - to0, s.u32("rad_scope_frames") - fr0), bad)
    f1 = hz(s); st = s.u32("rad_step")
    U.multi(s, 3)                                                   # v02: closed on SCOPE: tunes 3 x the MULTI step, the pop-up stays closed
    ok(s.u32("rad_mpop") == 0 and hz(s) == f1 - f1 % (10 * st) + 3 * 10 * st, "SCOPE: MULTI +3 tunes %d -> %d (step %d) pop-up %d" % (f1, hz(s), st, s.u32("rad_mpop")), bad)
    U.multi(s, -3)
    res["mpop_counters"] = [s.u32(n) for n in ("rad_mpop_opens", "rad_mpop_closes", "rad_mpop_timeouts", "rad_mpop_resets")]
    U.key(s, U.K_EXIT)                                              # (v97: M.SCOPE on SCOPE = METER; EXIT = home)
    # M.SCOPE with the scope off: MENU > Scope > Scope = off
    U.key(s, U.K_MENU); U.multi(s, 3); U.key(s, U.K_MULTI); U.key(s, U.K_MULTI); U.multi(s, -1); U.key(s, U.K_MULTI)
    U.key(s, U.K_EXIT); U.key(s, U.K_EXIT); s.run_for(0.5)
    ok(s.u32("rad_scope") == 0 and U.screen(s) == "MAIN", "scope off through the menu: scope %d %s" % (s.u32("rad_scope"), U.screen(s)), bad)
    U.key(s, U.K_MSCOPE)                                            # (v97: from MAIN with the panorama off: SCOPE skipped)
    ok(s.u32("rad_scope") == 0 and U.screen(s) == "METER", "M.SCOPE with the scope off on MAIN: scope %d %s (want METER)" % (s.u32("rad_scope"), U.screen(s)), bad)
    U.key(s, U.K_MENU); U.key(s, U.K_MSCOPE)                       # (from a non-view screen: started + SCOPE, as before)
    ok(s.u32("rad_scope") == 1 and U.screen(s) == "SCOPE", "M.SCOPE with the scope off from MENU: scope %d %s (want started + SCOPE)" % (s.u32("rad_scope"), U.screen(s)), bad)
    U.sane(s, bad)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_mic_slot_ui():
    """20261219v15: the MIC gain row names the slot it sets - QUICK row 2 "Mic SSB 25 %" in USB; MULTI pop-up on MAIN, push to the
    Mic row, MULTI +2 = 27 % (the pop-up steps by 1): stored by the RT-core in micssb (the other slots stay 25); mode FM from outside (aux SET_MODE): the row
    is "Mic FM 25 %" (the FM slot's own value), the pop-up's MULTI -1 on it sets micfm 24, micssb keeps 27"""
    s = U.session(settle=1.0); bad = []; p = Port(s); res = {}
    def get(k):
        st, d, a = p.call(F.SETTINGS_GET, F.setting(k))
        return a[0][2].split(b"\0")[0].decode() if st == F.OK and a else None
    U.key(s, U.K_QUICK)
    r = U.row(s, 2); res["usb"] = r
    ok(r.startswith("Mic SSB") and r.endswith("25 %"), "QUICK row 2 in USB: %r" % r, bad)
    U.key(s, U.K_QUICK)
    U.key(s, U.K_MULTI); U.key(s, U.K_MULTI)                        # pop-up -> the Mic row
    U.multi(s, 2)
    ok(s.u32("rad_mic_gain") == 27, "MULTI +2 on Mic SSB: %d" % s.u32("rad_mic_gain"), bad)
    U.key(s, U.K_EXIT); s.run_for(0.3)
    ok(get("micssb") == "micssb=27" and get("micfm") == "micfm=25" and get("micbtssb") == "micbtssb=25", "slots: %s %s %s" % (get("micssb"), get("micfm"), get("micbtssb")), bad)
    p.call(F.SET_MODE, F.mode(5, 2)); s.run_for(0.6)                 # FM
    U.key(s, U.K_QUICK)
    r = U.row(s, 2); res["fm"] = r
    ok(r.startswith("Mic FM") and r.endswith("25 %"), "QUICK row 2 in FM: %r" % r, bad)
    U.key(s, U.K_QUICK)
    U.key(s, U.K_MULTI); U.key(s, U.K_MULTI)
    U.multi(s, -1)
    U.key(s, U.K_EXIT); s.run_for(0.3)
    ok(get("micfm") == "micfm=24" and get("micssb") == "micssb=27", "FM slot: %s %s" % (get("micfm"), get("micssb")), bad)
    U.sane(s, bad)
    return dict(passed=not bad, bad=bad, **res)


@test
def t_af_hold_mute():
    """20261216v03 (owner decision 2026-12-16: a long hold of AF/RF/SQL should turn MUTE on/off, and MUTE
    should be OFF by default): MUTE is off after power-on; AF/RF/SQL held = MUTE on, held again = off; a short push still steps the knob function"""
    s = U.session(settle=1.0); bad = []
    ok(s.u32("rad_muted") == 0, "MUTE after power-on: %d (want 0)" % s.u32("rad_muted"), bad)
    U.key(s, U.K_AFPUSH, hold=1.0)
    ok(s.u32("rad_muted") == 1, "AF/RF/SQL held: muted %d" % s.u32("rad_muted"), bad)
    U.key(s, U.K_AFPUSH, hold=1.0)
    ok(s.u32("rad_muted") == 0, "AF/RF/SQL held again: muted %d" % s.u32("rad_muted"), bad)
    k0 = s.u32("rad_kfn"); U.key(s, U.K_AFPUSH)
    ok(s.u32("rad_kfn") != k0 and s.u32("rad_muted") == 0, "short push: knob function %d -> %d, muted %d" % (k0, s.u32("rad_kfn"), s.u32("rad_muted")), bad)
    U.sane(s, bad)
    return dict(passed=not bad, bad=bad)


# ---------------------------------------------------------------- 20261216v04: the touch calibration as ICOM does it
# (owner 2026-12-16: how exactly are screen touches mapped? the keys at the bottom of the screen are hard to press)
RADIO_CAL = bytes.fromhex("450ea40cb601890c400efd02a8010203")     # this radio's EEPROM 0x51:FFB0 (logical 0x3FF30), out/radio2/eeprom_*.txt
RADIO_T = (0xE40, 0xE45, 0x1A8, 0x1B6, 0xC89, 0xCA4, 0x302, 0x2FD)  # FUN_2008d034: t = b4 b0 b6 b2 b3 b1 b7 b5
SIG = b"SX4075 V0.10-000"                                          # 0x53:FF80 (logical 0x3FF40): FUN_2008d034 reads the table only after it
TAPS = ((25, 25), (454, 246), (240, 136), (0, 0), (479, 271), (3, 268), (476, 4), (120, 250), (240, 265), (400, 60))


def cal_session(cal, sig=SIG):
    """a UI session with the GT24C1024 pair: ICOM's area random, the touch table `cal` at 0x51:FFB0, `sig` at 0x53:FF80
    (s.pair; the rig's own EEPROM list stays for test_fw_rx.sane, detached from the bus: nothing reaches it)"""
    import eeprom_model as E
    halves = E.default_image()
    halves[1][0xFFB0:0xFFC0] = cal
    halves[3][0xFF80:0xFF90] = sig
    box = {}
    def after(s):
        old = s.board.eeproms
        box["pair"] = E.Gt24Pair(s.board, halves).attach(s.board.riic[0])
        s.board.eeproms = old
    s = U.session(after=after); s.pair = box["pair"]
    return s


def pair_ok(s, bad, table=True):
    p = s.pair.problems()
    ok(not p, "EEPROM pair: %s" % p, bad)
    ok(any(a == 0x53 and 0xFF80 <= m < 0xFF90 for a, m in s.pair.reads) and (not table or any(a == 0x51 and 0xFFB0 <= m < 0xFFC0 for a, m in s.pair.reads)),
       "the signature / table not read: %s" % [("%02x" % a, "%04x" % m) for a, m in s.pair.reads[-8:]], bad)


def taps_land(s, t, bad, what):
    """press each of TAPS with the panel made with table t: the RT-core's screen point (input_t_xy) must be exactly the pixel"""
    got = []
    s.board.touch.cal = t
    for x, y in TAPS:
        s.board.touch.touch(x, y); s.run_for(0.12)
        xy = (U.i32(s, "input_t_xy"), U.i32(s, "input_t_xy", 4)); got.append(xy)
        s.board.touch.release(); s.run_for(0.4)                     # (20261218: 0.4 s, was 0.1: on home screen B several TAPS land on the 3D
                                                                     # scope = a retune; the next tap after it settled)
    miss = [(p, g) for p, g in zip(TAPS, got) if p != g]
    ok(not miss, "%s: taps landed elsewhere (pixel, RT-core) %s" % (what, miss), bad)
    s.run_for(0.5)
    return got


@test
def t_touch_cal():
    """the raw -> pixel mapping is ICOM's (FUN_2008d4f8 / FUN_2008d5b0): calibration points 25 px inside the edges, the edge raws
    interpolated by the other axis; the table from the EEPROM (0x3FF30) when "SX4075 V0.10-000" is at 0x3FF40 and every value is
    in its range (FUN_2008d034), else the stock defaults. This radio's bytes -> its table, every tap lands on its pixel (also
    y 265 / 268 on the bottom keys: the old edge mapping put them at y 271); an all-FF table or no signature -> the defaults"""
    bad = []; res = {}
    # this radio's table
    s = cal_session(RADIO_CAL); T = s.board.touch
    # the emulated panel's inverse (uimodel/board.py Touch.raw_for) is exact for both tables over a grid with all four edges
    grid = [(x, y) for x in list(range(0, 480, 17)) + [479] for y in list(range(0, 272, 13)) + [271]]
    for t in (T.STOCK_T, RADIO_T):
        miss = [p for p in grid if T.screen(*T.raw_for(*p, t), t) != p]
        ok(not miss, "Touch.raw_for not exact for %s: %s" % (t, miss[:5]), bad)
    lg = [l for l in s.ram_log().splitlines() if "touch:" in l]
    want = "touch: calibration from EEPROM (this radio's) t=" + " ".join("%03x" % v for v in RADIO_T)
    ok(any(want in l for l in lg), "this radio's table: log %r (want %r)" % (lg, want), bad)
    res["radio"] = taps_land(s, RADIO_T, bad, "this radio's table")
    # (the test means something: the same raws through the defaults land elsewhere - by how many pixels)
    res["radio_vs_default_px"] = max(abs(a - c) + abs(b - d) for (a, b), (c, d) in ((p, T.screen(*T.raw_for(*p, RADIO_T))) for p in TAPS))
    ok(res["radio_vs_default_px"] >= 3, "this radio's table and the defaults differ by %d px only" % res["radio_vs_default_px"], bad)
    # a key pressed on its lower part (20261218, home screen B: the mode chip at y 68, its lower edge 69)
    T.cal = RADIO_T
    U.tap(s, U.MAIN_MODE[0], 68)
    ok(U.screen(s) == "MODE", "mode chip tapped at y 68 (this radio's table): %s" % U.screen(s), bad)
    U.key(s, U.K_EXIT)
    U.sane(s, bad); pair_ok(s, bad)
    # an all-FF table (signature there): the defaults
    s = cal_session(b"\xff" * 16)
    lg = [l for l in s.ram_log().splitlines() if "touch:" in l]
    ok(any("touch: EEPROM calibration not valid - stock defaults" in l for l in lg), "all-FF table: log %r" % lg, bad)
    res["ff"] = taps_land(s, s.board.touch.STOCK_T, bad, "all-FF table (defaults)")
    U.tap(s, U.MAIN_FIL[0], 68)
    ok(U.screen(s) == "FILTER", "filter chip tapped at y 68 (defaults): %s" % U.screen(s), bad)
    U.key(s, U.K_EXIT)
    U.sane(s, bad); pair_ok(s, bad)
    # this radio's table without the signature at 0x3FF40: ICOM does not read it - the defaults
    s = cal_session(RADIO_CAL, sig=b"\xff" * 16)
    lg = [l for l in s.ram_log().splitlines() if "touch:" in l]
    ok(any("touch: EEPROM calibration not valid - stock defaults" in l for l in lg), "no signature: log %r" % lg, bad)
    res["nosig"] = taps_land(s, s.board.touch.STOCK_T, bad, "no signature (defaults)")
    U.sane(s, bad); pair_ok(s, bad, table=False)
    return dict(passed=not bad, bad=bad, res=res)




@test
def t_home_keys():
    """20261218 (home screen B, owner 2026-12-17: no BAND / MODE / FILTER keys): MAIN has no key row; its value chips show "USB 2.4k";
    the band target (the MHz digits) tapped on its lower edge (y 72) opens the BAND sheet; the filter chip near its right end (x 466)
    opens the filter picker, FIL3 taken there; 20261216v06 (owner decision 2026-12-16: holding MENU only opens the menu): the physical MENU key held opens
    the menu as a short press does and the receiver keeps running (v04's held = receiver off / on is reverted)"""
    s = U.session(settle=1.0); bad = []
    ok(U.row(s, 3) == "USB 2.4k", "MAIN chips: %r" % U.row(s, 3), bad)
    U.tap(s, U.MAIN_BANDT[0], 72)
    ok(U.screen(s) == "BAND", "band target at y 72: %s" % U.screen(s), bad)
    U.key(s, U.K_EXIT)
    ok(U.screen(s) == "MAIN", "EXIT from the BAND sheet: %s" % U.screen(s), bad)
    U.tap(s, 466, 48)                                               # the filter chip near its right end (x 404..467)
    ok(U.screen(s) == "FILTER", "filter chip at x 466: %s" % U.screen(s), bad)
    U.tap(s, *U.FIL_TILE[2])
    ok("FIL3" in U.row(s, 0) and U.screen(s) == "MAIN" and U.row(s, 3) == "USB 1.8k", "FIL3 tile: %s row 0 %r row 3 %r" % (U.screen(s), U.row(s, 0), U.row(s, 3)), bad)
    U.key(s, U.K_MENU, hold=1.0, after=1.5)
    ok(s.u32("rad_on") == 1 and U.screen(s) == "MENU", "MENU held: receiver on %d screen %s (want 1, MENU)" % (s.u32("rad_on"), U.screen(s)), bad)
    U.key(s, U.K_EXIT); s.run_for(0.5)
    ok(s.u32("rad_on") == 1, "the receiver stopped after the MENU hold", bad)
    U.key(s, U.K_MENU)
    ok(U.screen(s) == "MENU", "MENU short: %s" % U.screen(s), bad)
    U.key(s, U.K_EXIT)
    U.sane(s, bad)
    return dict(passed=not bad, bad=bad)


# ---------------------------------------------------------------- 20261218 (API 0.9): the RIT / dTX key, MULTI as the RIT knob, XFC, SPLIT
@test
def t_rit_xfc_keys():
    """20261218 (stock IC-705, Basic manual 2-1 / 2-7 / 4-2 / 4-10): RIT key = RIT on (rad_rit, the receiver at dial + shift); MULTI turned
    (pop-up closed) = the shift, 10 Hz a detent (+5 -> +50 Hz: the FPGA tuning word dial + 50, the dial / rad_hz unchanged); MULTI held = CLR
    (shift 0); RIT key again = off; RIT held = dTX on / off; MENU > Receiver SPLIT / QUICK (Quick split: VFO B = the dial + SPLIT offset,
    split on); XFC held in split = the receiver on VFO B and the dial tunes VFO B (rad_other), released = back; no transmit"""
    s = U.session(settle=1.0); bad = []; b = s.board
    f0 = hz(s)
    U.key(s, U.K_RIT)
    ok(s.u32("rad_rit") == 1 and "RIT" in s.m.mem(s.syms["rad_msg"], 40).split(b"\0")[0].decode(), "RIT key: rad_rit %d" % s.u32("rad_rit"), bad)
    U.multi(s, 5); s.run_for(0.3)
    ok(U.i32(s, "rad_rit_hz") == 50 and b.sub.fp_words[-1] == f0 + 50 and hz(s) == f0, "MULTI +5 with RIT: shift %d fp %s dial %d" % (U.i32(s, "rad_rit_hz"), b.sub.fp_words[-1:], hz(s)), bad)
    U.key(s, U.K_MULTI, hold=0.9)
    s.run_for(0.3)
    ok(U.i32(s, "rad_rit_hz") == 0 and b.sub.fp_words[-1] == f0 and s.u32("rad_mpop") == 0, "MULTI held = CLR: shift %d fp %s pop-up %d" % (U.i32(s, "rad_rit_hz"), b.sub.fp_words[-1:], s.u32("rad_mpop")), bad)
    U.key(s, U.K_RIT)
    ok(s.u32("rad_rit") == 0, "RIT key again: %d" % s.u32("rad_rit"), bad)
    U.key(s, U.K_RIT, hold=0.9)
    ok(s.u32("rad_dtx") == 1 and s.u32("rad_rit") == 0, "RIT held = dTX on: dtx %d rit %d" % (s.u32("rad_dtx"), s.u32("rad_rit")), bad)
    U.key(s, U.K_RIT, hold=0.9)
    ok(s.u32("rad_dtx") == 0, "RIT held again = dTX off: %d" % s.u32("rad_dtx"), bad)
    U.multi(s, 1)
    ok(hz(s) != f0 or s.u32("rad_mpop") == 0, "MULTI with RIT / dTX off tunes again", bad)
    U.dial(s, 0); f0 = hz(s)
    # Quick split from the QUICK list (row "Quick split"), XFC
    U.key(s, U.K_QUICK); U.multi(s, 10)
    rows = U.rows(s)
    ok(U.screen(s) == "GROUP" and rows[0].startswith("MENU > QUICK (3/3)") and rows[1].startswith("SPLIT") and rows[2].startswith("Quick split"), "QUICK page 3: %r" % rows[:3], bad)
    U.multi(s, 1); U.key(s, U.K_MULTI); s.run_for(0.3)                # MULTI push on "Quick split"
    other = struct.unpack("<I", s.m.mem(s.syms["rad_other"], 4))[0]
    ok(s.u32("rad_split") == 1 and other == f0 and rxrig.app_state(s)["hz"] == f0, "quick split (offset 0): split %d VFO B %d dial %d" % (s.u32("rad_split"), other, f0), bad)
    U.key(s, U.K_QUICK)
    s.board.sub.set_keys(1 << U.K_XFC); s.run_for(0.4)
    ok(s.u32("rad_xfc") == 1, "XFC pressed: %d" % s.u32("rad_xfc"), bad)
    U.dial(s, 5)
    other = struct.unpack("<I", s.m.mem(s.syms["rad_other"], 4))[0]
    ok(other == f0 + 5 * s.u32("rad_step") and hz(s) == f0 and b.sub.fp_words[-1] == other, "dial with XFC held tunes VFO B: other %d dial %d fp %s" % (other, hz(s), b.sub.fp_words[-1:]), bad)
    s.board.sub.set_keys(0); s.run_for(0.5)
    ok(s.u32("rad_xfc") == 0 and b.sub.fp_words[-1] == f0, "XFC released: %d fp %s" % (s.u32("rad_xfc"), b.sub.fp_words[-1:]), bad)
    s.m.call("rad_split_set", 0); s.run_for(0.4)
    ok(s.u32("rad_split") == 0, "split off", bad)
    U.sane(s, bad)
    return dict(passed=not bad, bad=bad)


# ---------------------------------------------------------------- 20261218v30: transverter bands (owner 2026-12-18)
def xv_set(s, i, name, if_khz, rf_khz, err=0, txd=0, pwr=0):
    """a profile as MENU > Transverters leaves it (struct xvtr, app/ui.h: name[10], if_khz, rf_khz, lo_err_hz, txdelay_ms, pwr_mw)"""
    s.m.uc.mem_write(s.syms["ui_xv"] + 28 * i, struct.pack("<10s2xIIiHH", name.encode(), if_khz, rf_khz, err, txd, pwr))
def disp(s): return hz(s) + i64(s, "rad_disp_off")
def i64(s, name): return struct.unpack("<q", s.m.mem(s.syms[name], 8))[0]

@test
def t_rx_gap():
    """20261219 (owner bug): the radio receives 0.03-199.999 MHz and 400-470 MHz only. The dial at 400.000.000 with a 100 kHz step, one
    step down -> 199.900.000 (never 399.9); one step up again -> 400.000.000; typed 343.8 MHz refused with "no receive 200-400 MHz"
    (the frequency kept)"""
    s = U.session(settle=6.0); bad = []; b = s.board
    s.m.call("rad_set_freq", 400000000); s.run_for(0.8)
    s.m.uc.mem_write(s.syms["rad_step"], struct.pack("<i", 100000)); s.run_for(0.2)
    ok(hz(s) == 400000000, "start 400 MHz: %d" % hz(s), bad)
    U.dial(s, -1, after=0.8)
    ok(hz(s) == 199900000 and rxrig.app_state(s)["hz"] == 199900000, "100 kHz down from 400 MHz: %d (RT-core %d), want 199900000" % (hz(s), rxrig.app_state(s)["hz"]), bad)
    U.dial(s, 1, after=0.8)
    ok(hz(s) == 400000000 and rxrig.app_state(s)["hz"] == 400000000, "100 kHz up from 199.9 MHz: %d, want 400000000" % hz(s), bad)
    U.long_tap(s, *U.MAIN_FREQ)
    for c in "343.8": U.tap(s, *U.FREQ_PAD[c], hold=0.12, after=0.25)
    U.tap(s, *U.FREQ_PAD["M"])
    ok(hz(s) == 400000000 and "no receive 200-400 MHz" in U.msg(s), "typed 343.8 MHz: %d msg %r" % (hz(s), U.msg(s)), bad)
    U.tap(s, *U.KEYS6[0])
    U.sane(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_pamp_lockout():
    """20261220 (owner: no P.AMP at the lowest frequencies, o705api.h O705_PRE_MIN_HZ = 100 kHz): FUNCTION > P.AMP tile at 7.074 MHz =
    P.AMP1 on; the dial to 90 kHz switches it off (the application's P.AMP follows EV_STATE, the tile reads OFF); the P.AMP tile at
    90 kHz says "P.AMP off below 100 kHz" and stays off (no SET_PREAMP); at 7.074 MHz again it is still off; the tile there = on"""
    s = U.session(settle=1.0); bad = []
    def pre(): s.run_for(0.4); return s.m.call("rfp_preamp"), rxrig.app_state(s)["flags"] & 0x06
    U.key(s, U.K_FUNCTION)
    ok(U.screen(s) == "FUNC", "FUNCTION: %s" % U.screen(s), bad)
    U.tap(s, *FN_TILE[0])
    ok(pre() == (1, 0x02), "P.AMP tile at 7.074 MHz: (app, flags) %s" % (pre(),), bad)
    s.m.call("rad_set_freq", 90000); s.run_for(0.8)
    ok(hz(s) == 90000 and pre() == (0, 0), "90 kHz: P.AMP not off: %d %s" % (hz(s), pre()), bad)
    U.tap(s, *FN_TILE[0])
    ok(pre() == (0, 0) and "P.AMP off below 100 kHz" in U.msg(s), "P.AMP tile at 90 kHz: %s msg %r" % (pre(), U.msg(s)), bad)
    s.m.call("rad_set_freq", 7074000); s.run_for(0.8)
    ok(pre() == (0, 0), "7.074 MHz again: P.AMP came back: %s" % (pre(),), bad)
    U.tap(s, *FN_TILE[0])
    ok(pre() == (1, 0x02), "P.AMP tile at 7.074 MHz again: %s" % (pre(),), bad)
    U.tap(s, *FN_TILE[0]); U.key(s, U.K_FUNCTION)
    U.sane(s, bad)
    return dict(passed=not bad, bad=bad)


# ---------------------------------------------------------------- 20261218: the PMR446 screen (app/pmr.c, ui/PMR.LAY, docs/PMR.md)
def pmr_hz(ch): return 446006250 + (ch - 1) * 12500
def w7e0b(s): return [x for x in s.board.dspfpga.words if x >> 16 == 0x7E0B]
def tone_sent(s, want):                     # (20261219: with 25U, no tone module, nothing may be sent at all - rxrig.TONE_DSP)
    return bool(w7e0b(s)) and w7e0b(s)[-1] == want if rxrig.TONE_DSP else not w7e0b(s)
def setting_of(s, p, key):
    p.events.clear(); p.call(F.SETTINGS_GET, F.setting(key)); p.drain()
    e = [x[2].split(b"\0")[0].decode() for x in p.events if x[0] == 0x8027]
    return e[-1] if e else None


@test
def t_pmr_screen():
    """the MODE sheet's PMR tile (tile 11) = the PMR screen: FM narrow (FIL2), channel 1 = 446.00625 MHz ("PMR CH 1 446.00625 MHz"), the
    main dial and MULTI step the channel (CH 2 = 446.01875, no free tuning: the frequency is always a channel's), TONE+ = CTCSS 1 (67.0 Hz),
    sent both ways (rxtone -> 7E 0B 10 00, ICOM index 0), held = the next group (DCS 023N: 7E 0B 20 13), the channel's tone stored (pmrtones);
    (the refused TX key: fw-tx pmr_app); SCAN (the
    SCAN key) stops on the busy channel 5 (a station at -60 dBm, squelch 90): "SCAN stopped: CH 5 busy"; SQL = the next squelch preset;
    EXIT = back home with the frequency / mode / filter of before, the receive tone off (7E 0B 00 00), pmrch stored (5)"""
    s = U.session(stations=((7075000, -73.0), (pmr_hz(5), -60.0)), settle=1.0); bad = []
    p = Port(s); p.call(F.HELLO, F.hello(0x0004))
    rm = s.board.rxm; rm.passband = lambda: (-6000, 6000); rm.tuned = lambda: rm.dial()   # (model: its FM pass band decode is wider than a 12.5 kHz channel, and it matches the FPGA word only on a 100 Hz grid - 446.05625 is not)
    hz0, mode0, fil0 = hz(s), s.u32("rad_mode"), s.u32("rad_fil")
    U.tap(s, *U.MAIN_MODE)
    ok(U.screen(s) == "MODE", "the mode chip: %s" % U.screen(s), bad)
    U.tap(s, *U.MODE_TILE[12], after=0.8)
    ok(U.screen(s) == "PMR" and s.u32("rad_mode") == 7 and s.u32("rad_fil") == 2 and hz(s) == pmr_hz(1), "PMR tile: %s mode %d FIL%d %d Hz" % (U.screen(s), s.u32("rad_mode"), s.u32("rad_fil"), hz(s)), bad)
    ok(U.row(s, 0) == "PMR CH 1 446.00625 MHz" and U.row(s, 1) == "no tone", "rows %r %r" % (U.row(s, 0), U.row(s, 1)), bad)
    U.dial(s, 1, after=0.5)
    ok(hz(s) == pmr_hz(2) and U.row(s, 0) == "PMR CH 2 446.01875 MHz", "dial +1: %d %r" % (hz(s), U.row(s, 0)), bad)
    U.multi(s, 1, after=0.5)
    ok(hz(s) == pmr_hz(3), "MULTI +1: %d (want CH 3)" % hz(s), bad)
    U.dial(s, -1, after=0.5)
    ok(hz(s) == pmr_hz(2), "dial -1: %d (want CH 2)" % hz(s), bad)
    U.tap(s, *U.PMR_KEY[4], after=0.6)
    ok(U.row(s, 1) == "CTCSS 1 (67.0 Hz)" and tone_sent(s, 0x7E0B1000), "TONE+: %r 7E 0B %s" % (U.row(s, 1), ["%08x" % x for x in w7e0b(s)[-2:]]), bad)
    U.long_tap(s, *U.PMR_KEY[4], after=0.6)
    ok(U.row(s, 1) == "DCS 023N" and tone_sent(s, 0x7E0B2013), "TONE+ held: %r 7E 0B %s" % (U.row(s, 1), ["%08x" % x for x in w7e0b(s)[-2:]]), bad)
    v = setting_of(s, p, "pmrtones")
    ok(v and v.startswith("pmrtones=0,d023n,0,"), "pmrtones stored: %r" % v, bad)
    U.tap(s, *U.PMR_KEY[3], after=0.4); U.long_tap(s, *U.PMR_KEY[3], after=0.6)    # TONE- = CTCSS 1, held = OFF
    ok(U.row(s, 1) == "no tone" and tone_sent(s, 0x7E0B0000), "TONE- / held: %r %s" % (U.row(s, 1), ["%08x" % x for x in w7e0b(s)[-2:]]), bad)
    U.tap(s, *U.PMR_KEY[6], after=0.4)
    ok(s.u32("pmr_sql") == 40 and s.u32("rad_sql") == 40, "SQL: preset %d sql %d (want 40)" % (s.u32("pmr_sql"), s.u32("rad_sql")), bad)
    U.tap(s, *U.PMR_KEY[6], after=0.4); U.tap(s, *U.PMR_KEY[6], after=0.4); U.tap(s, *U.PMR_KEY[6], after=0.4); U.tap(s, *U.PMR_KEY[6], after=0.4)   # 60 90 0 10
    U.tap(s, *U.PMR_KEY[6], after=0.4)
    ok(s.u32("rad_sql") == 20, "SQL presets round: %d (want 20)" % s.u32("rad_sql"), bad)
    for _ in range(3): U.tap(s, *U.PMR_KEY[6], after=0.4)           # 40 60 90: above the model's noise floor (-118 dBm reads about S5)
    U.key(s, U.K_SCAN, after=0.2)
    t0 = s.m.t()
    s.m.run(until=lambda: (s.u32("pmr_scan") == 0) or s.m.t() - t0 > 15.0, chunk=20000, max_seconds=900)
    s.run_for(0.3)
    ok(s.u32("pmr_scan") == 0 and hz(s) == pmr_hz(5) and U.msg(s) == "SCAN stopped: CH 5 busy", "SCAN: scanning %d %d Hz msg %r after %.1f s" % (s.u32("pmr_scan"), hz(s), U.msg(s), s.m.t() - t0), bad)
    U.key(s, U.K_EXIT, after=0.8)
    ok(U.screen(s) == "MAIN" and hz(s) == hz0 and s.u32("rad_mode") == mode0 and s.u32("rad_fil") == fil0, "EXIT: %s %d Hz mode %d FIL%d (want MAIN %d %d %d)" % (U.screen(s), hz(s), s.u32("rad_mode"), s.u32("rad_fil"), hz0, mode0, fil0), bad)
    ok(tone_sent(s, 0x7E0B0000), "EXIT: rxtone off", bad)
    v = setting_of(s, p, "pmrch")
    ok(v == "pmrch=5", "pmrch stored: %r" % v, bad)
    U.sane(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_xvtr_band():
    """20261218v30 (owner: transverters are extra BANDS): profile 1 = 10G (IF 144000 kHz, RF 10368000 kHz, TX delay 300 ms), profiles
    2..4 unused. BAND sheet: the 10G tile (16th) = the TRV band: the radio on the IF 144.000 MHz USB, the home screen shows the RF
    10.368.000.000 and "A 10G" in the status row, the display offset = RF - IF; txdelayx=300 sent. The dial moves IF and RF together;
    typed 10368.2 MHz (RF) -> IF 144.200 MHz; typed 10900 MHz refused (the IF would be 676 MHz: outside the radio), nothing tuned.
    The 40 m tile = the radio's own band stack again (7.074.000, offset 0, txdelayx=0); the 10G tile again = its own register (144.2).
    MULTI on the BAND sheet: 70cm -> 10G -> 630m (the unused profiles are no bands). LO error +150 Hz: RF = IF + LO + 150 Hz.
    DIGI on the TRV band: the decoders' dial = the RF dial (rad_hz + offset)"""
    s = U.session(settle=1.0); bad = []; b = s.board; res = {}
    off = (10368000 - 144000) * 1000
    xv_set(s, 0, "10G", 144000, 10368000, 0, 300, 0)
    for i in (1, 2, 3): xv_set(s, i, "XVTR%d" % (i + 1), 0, 0)
    f40 = hz(s)
    U.tap(s, *U.MAIN_BANDT)
    ok(U.screen(s) == "BAND", "BAND sheet: %s" % U.screen(s), bad)
    U.tap(s, *U.BAND_TILE[15], after=0.8)
    r = U.rows(s)
    ok(U.screen(s) == "MAIN" and U.i32(s, "xvtr_act") == 0 and hz(s) == 144000000 and s.u32("rad_mode") == 1, "10G tile: %s act %d hz %d mode %d" % (U.screen(s), U.i32(s, "xvtr_act"), hz(s), s.u32("rad_mode")), bad)
    ok(r[0].startswith("A 10G ") and r[1] == "10.368.000.000" and i64(s, "rad_disp_off") == off, "10G rows %r offset %d" % (r[:2], i64(s, "rad_disp_off")), bad)
    ok(U.i32(s, "xvtr_txd_sent") == 300, "txdelayx on activation: %d" % U.i32(s, "xvtr_txd_sent"), bad)
    lg = s.ram_log()                                                # (20261218v45: the RT-core accepts it - end to end)
    ok("tx: transverter TX delay (txdelayx) 300 ms" in lg and "txdelayx refused" not in lg, "RT-core txdelayx 300: %s" % [l for l in lg.splitlines() if "txdelayx" in l][-3:], bad)
    ok(rxrig.app_state(s)["hz"] == 144000000, "the RT-core tuned to the IF: %d" % rxrig.app_state(s)["hz"], bad)   # (EV_STATE: V/UHF sub-CPU frames are no plain Hz)
    # the dial: IF and RF together
    st = s.u32("rad_step"); U.dial(s, 3)
    ok(hz(s) == 144000000 + 3 * st and disp(s) == 10368000000 + 3 * st, "dial +3: IF %d RF %d (step %d)" % (hz(s), disp(s), st), bad)
    # typed RF
    U.long_tap(s, *U.MAIN_FREQ)
    for c in "10368.2": U.tap(s, *U.FREQ_PAD[c], hold=0.12, after=0.25)
    U.tap(s, *U.FREQ_PAD["M"])
    ok(U.screen(s) == "MAIN" and hz(s) == 144200000 and U.row(s, 1) == "10.368.200.000", "typed 10368.2 MHz: %s IF %d row %r" % (U.screen(s), hz(s), U.row(s, 1)), bad)
    U.long_tap(s, *U.MAIN_FREQ)
    for c in "10900": U.tap(s, *U.FREQ_PAD[c], hold=0.12, after=0.25)
    U.tap(s, *U.FREQ_PAD["M"])
    m = U.msg(s)
    ok(U.screen(s) == "FREQ" and hz(s) == 144200000 and "IF" in m, "typed 10900 MHz: %s IF %d msg %r" % (U.screen(s), hz(s), m), bad)
    U.tap(s, *U.KEYS6[0])
    # a normal band: its own stack, the transverter off
    U.tap(s, *U.MAIN_BANDT); U.tap(s, *U.BAND_TILE[4], after=0.8)
    ok(U.i32(s, "xvtr_act") == -1 and hz(s) == f40 and U.row(s, 1) == "7.074.000" and i64(s, "rad_disp_off") == 0 and U.i32(s, "xvtr_txd_sent") == 0,
       "40m tile: act %d hz %d row %r offset %d txdelayx %d" % (U.i32(s, "xvtr_act"), hz(s), U.row(s, 1), i64(s, "rad_disp_off"), U.i32(s, "xvtr_txd_sent")), bad)
    ok("tx: transverter TX delay (txdelayx) 0 ms (none: the band's)" in s.ram_log(), "RT-core txdelayx 0 after leaving the TRV band", bad)
    U.tap(s, *U.MAIN_BANDT); U.tap(s, *U.BAND_TILE[15], after=0.8)
    ok(U.i32(s, "xvtr_act") == 0 and hz(s) == 144200000 and U.row(s, 1) == "10.368.200.000", "10G again: its register %d %r" % (hz(s), U.row(s, 1)), bad)
    # MULTI on the BAND sheet: only the configured profile is a band
    U.tap(s, *U.MAIN_BANDT)
    ok(s.u32("rad_sel") == 15, "BAND sheet on the TRV band: sel %d" % s.u32("rad_sel"), bad)
    sel = []
    for d in (1, -1, -1, 1): U.multi(s, d); sel.append(s.u32("rad_sel"))
    ok(sel == [0, 15, 14, 15], "MULTI on the BAND sheet: %s (want 630m 10G 70cm 10G)" % sel, bad)
    U.key(s, U.K_EXIT)
    # LO error: RF = IF + LO + error
    xv_set(s, 0, "10G", 144000, 10368000, 150, 300, 0); s.m.call("xvtr_activate", 0); s.run_for(0.4)
    ok(disp(s) == hz(s) + off + 150 and U.row(s, 1) == "10.368.200.150", "LO error +150: RF %d row %r" % (disp(s), U.row(s, 1)), bad)
    xv_set(s, 0, "10G", 144000, 10368000, 0, 300, 0); s.m.call("xvtr_activate", 0); s.run_for(0.4)
    # DIGI: the decoders' dial is the RF dial
    U.key(s, U.K_MSCOPE, hold=1.0, after=1.0)
    dial = struct.unpack("<Q", s.m.mem(s.syms["dgv_dial"], 8))[0]
    ok(s.u32("dgv_running") == 1 and U.i32(s, "xvtr_act") == 0 and dial == hz(s) + off, "DIGI on 10G: running %d IF %d decoders' dial %d (want %d)" % (s.u32("dgv_running"), hz(s), dial, hz(s) + off), bad)
    res["digi_dial"] = dial
    U.key(s, U.K_MSCOPE, hold=1.0, after=1.0)
    U.sane(s, bad)
    return dict(passed=not bad, bad=bad, **res)






@test
def t_motion_gps_touch():
    """20261220: the MOTION and GPS screens by touch. MOTION (MENU > Display > Motion / level screen): ZERO = the attitude now is level
    (row 0 "zero set", pitch / roll 0.0), FREEZE stops the trace (key LIVE), CLEAR forgets the zero, BACK = home and the KX123 in stand-by.
    GPS (MENU > Display > GPS screen, the fixture): a tap on a satellite of the sky plot selects it (G18: "G18 el 73 az 71 SNR 47 used"),
    SYS = one constellation (GLO: the GLONASS satellites only - a tap on G05's place selects nothing), USED = used satellites only,
    GNSS = the receiver's systems (gpssys=gps+glo -> @GNS 0x0B), BACK = home and the receiver released"""
    import math
    s = U.session(settle=2.0); bad = []; res = {}
    kx = s.board.kx; kx.accel = [-0.05, -math.sqrt(1 - 0.0125), -0.1]      # (chip frame, 20261222v94: tilted right 2.9 deg, the top away 5.7 deg)
    U.open_menu_item(s, U.MENU_DISPLAY, U.ROW_MOTION); s.run_for(1.5)
    ok(U.screen(s) == "MOTION" and U.row(s, 1) == "Pitch +5.7 Roll +2.9", "MOTION %s %r" % (U.screen(s), U.row(s, 1)), bad)
    U.tap(s, *U.KEYS5[1], after=0.8)
    ok("zero set" in U.row(s, 0) and U.row(s, 1) == "Pitch +0.0 Roll +0.0", "ZERO: %r %r" % (U.row(s, 0), U.row(s, 1)), bad)
    U.tap(s, *U.KEYS5[3], after=0.5)
    n0 = s.u32("motion_trace_n"); s.run_for(1.0)
    ok(s.u32("motion_frozen") == 1 and s.u32("motion_trace_n") == n0, "FREEZE: frozen %d trace %d -> %d" % (s.u32("motion_frozen"), n0, s.u32("motion_trace_n")), bad)
    U.tap(s, *U.KEYS5[3], after=0.5)
    ok(s.u32("motion_frozen") == 0, "LIVE: %d" % s.u32("motion_frozen"), bad)
    U.tap(s, *U.KEYS5[2], after=0.8)
    ok("zero set" not in U.row(s, 0) and U.row(s, 1) == "Pitch +5.7 Roll +2.9", "CLEAR: %r %r" % (U.row(s, 0), U.row(s, 1)), bad)
    U.tap(s, *U.KEYS5[0], after=0.6)
    ok(U.screen(s) == "MAIN" and s.u32("accel_state") == 0, "BACK: %s accel %d" % (U.screen(s), s.u32("accel_state")), bad)
    # GPS
    s.board.gps.load_replay(U.FIXTURE_GNSS)
    U.open_menu_item(s, U.MENU_DISPLAY, U.ROW_GPS); s.run_for(11.0)
    ok(U.screen(s) == "GPS" and U.row(s, 0) == "GPS 3D fix 20/30", "GPS %s %r" % (U.screen(s), U.row(s, 0)), bad)
    U.tap(s, *U.sky_xy(73, 71), after=0.5)
    ok(U.row(s, 8) == "G18 el 73 az 71 SNR 47 used", "tap G18: %r" % U.row(s, 8), bad)
    U.tap(s, *U.sky_xy(58, 18), after=0.5)
    ok(U.row(s, 8) == "R66 el 58 az 18 SNR 42 used", "tap R66: %r" % U.row(s, 8), bad)
    U.tap(s, *U.KEYS5[1], after=0.5); U.tap(s, *U.KEYS5[1], after=0.5)          # ALL -> GPS -> GLO
    ok("[GLO]" in U.row(s, 0), "SYS twice: %r" % U.row(s, 0), bad)
    U.tap(s, *U.sky_xy(62, 132), after=0.5)
    ok(U.row(s, 8) == "tap a satellite", "G05 hidden by SYS GLO: %r" % U.row(s, 8), bad)
    for _ in range(5): U.tap(s, *U.KEYS5[1], after=0.3)                        # GLO -> GAL -> BDS -> QZS -> SBS -> ALL
    ok("[" not in U.row(s, 0), "SYS round: %r" % U.row(s, 0), bad)
    U.tap(s, *U.KEYS5[2], after=0.5)
    ok("[USED]" in U.row(s, 0) and s.u32("gnssv_used_only") == 1, "USED: %r" % U.row(s, 0), bad)
    U.tap(s, *U.sky_xy(4, 168), after=0.5)                                      # G29: not used
    ok(U.row(s, 8) == "tap a satellite", "G29 hidden by USED: %r" % U.row(s, 8), bad)
    U.tap(s, *U.KEYS5[2], after=0.5)
    n = len(s.board.events)
    U.tap(s, *U.KEYS5[3], after=0.5); s.run_for(3.0)
    c = [w for t, w in s.board.events[n:] if str(w).startswith("gps: cmd")]
    ok(any("@GNS 0x0B" in x for x in c), "GNSS key: %s" % c, bad)
    U.tap(s, *U.KEYS5[0], after=0.6); s.run_for(4.0)
    ok(U.screen(s) == "MAIN" and s.board.gpio.driven(11, 1) != 1, "BACK: %s GPSPWS %s" % (U.screen(s), s.board.gpio.driven(11, 1)), bad)
    U.sane(s, bad)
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
        print("%s fw-input/%-16s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:2500]))
        sys.stdout.flush()
    print("TOTAL fw-input: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
