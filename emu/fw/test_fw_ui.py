#!/usr/bin/env python3
"""Pixel goldens of the product firmware's operator UI (main/firmware/app: M1.5, diag's UI ported onto the RT-core API): group `fw`, suite
`fw-ui`.

    scripts/dk.sh t-fw-ui python3 -u emu/fw/test_fw_ui.py [test ...]
    GOLDEN_UPDATE=1 scripts/dk.sh t-fw-ui python3 -u emu/fw/test_fw_ui.py      (writes emu/fw/golden/<name>.png anew)

Each golden is the LCD FRONT buffer (the VDC5's, what the panel shows: uimodel/board.py framebuffer, RGB565 widened to 8 bits)
compared EXACTLY with emu/fw/golden/<name>.png; on a mismatch out/fw_test/<name>_got.png and <name>_diff.png (red = differs, grey
= the same, blue = masked) are written and the count of differing pixels is reported. Before a picture is compared it must be
stable: two captures 0.3 s apart are equal (a golden of a screen that still moves would be a lottery).
Determinism: the rig is uirig.py - the receiver rig of rxrig.py with the panorama frames of our IF-DSP program made CONSTANT (the
same 240 bins every frame), so the spectrum, waterfall and 3D view converge to a fixed picture once the history has filled; the
S-meter of the receiver model has no noise (the bar / needle settle); no time source (the UTC field stays empty); every
message line (5 s) has gone before a capture unless the message is the point. No region is masked: none is live once settled.
Every golden also checks the screen's content through the application's text rows (rad_text) and its state variables."""
import json, os, struct, sys, time
HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
import uirig as U
import test_fw_rx as fr

TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
ok = fr.ok
GOLDEN = os.path.join(HERE, "golden")
OUT = os.environ.get("FW_TEST_OUT") or os.path.join(ROOT, "out", "fw_test")     # (FW_TEST_OUT: another place for got / diff pictures)
UPDATE = os.environ.get("GOLDEN_UPDATE") == "1"
MSG_GONE = 5.3                                  # the message line shows a message 5 s


def golden(s, name, bad, res, mask=(), stable=0.3):
    """the front buffer now against emu/fw/golden/<name>.png (exact outside mask); first: stable over `stable` seconds"""
    U.sync3d(s); a = U.grab(s); s.run_for(stable); U.sync3d(s); got = U.grab(s)   # (20261219v11: a 3D screen captured right after a surface of glide phase 0)
    n, bb = U.compare(a, got, mask)
    if n:
        U.write_png(os.path.join(OUT, name + "_unstable.png"), *U.diff_picture(a, got, mask))
        bad.append("%s: picture not stable: %d pixels changed in %.1f s, box %s (out/fw_test/%s_unstable.png)" % (name, n, stable, bb, name))
    path = os.path.join(GOLDEN, name + ".png")
    if UPDATE:
        U.write_png(path, *got); res[name] = "written"; return
    if not os.path.exists(path):
        U.write_png(os.path.join(OUT, name + "_got.png"), *got)
        bad.append("%s: no golden emu/fw/golden/%s.png (GOLDEN_UPDATE=1 writes it)" % (name, name)); res[name] = "missing"; return
    want = U.read_png(path)
    n, bb = U.compare(want, got, mask)
    res[name] = n
    if n:
        U.write_png(os.path.join(OUT, name + "_got.png"), *got)
        U.write_png(os.path.join(OUT, name + "_diff.png"), *U.diff_picture(want, got, mask))
        bad.append("%s: %d pixels differ from the golden, box %s (out/fw_test/%s_got.png, %s_diff.png)" % (name, n, str(bb), name, name))


def common(s, bad):
    """the receive-only rules and the application's health after the test (test_fw_rx.sane + the UI's own counters)"""
    U.sane(s, bad)
    ok(s.u32("gfx_flips") > 0, "no LCD_FLIP at all", bad)


def go_home_screen(s, which):
    """MENU > Display > Home screen (a CHOICE) > which (0 MAIN, 1 ANALOG, 2 DUAL) > OK > BACK > BACK (leaving the menu commits)"""
    U.menu_key(s); U.tap(s, *U.MENU_TILE[0]); U.tap(s, *U.list_row(2))
    U.tap(s, *U.list_row(which)); U.tap(s, *U.CHOICE_OK); U.tap(s, *U.KEYS6[0]); U.tap(s, *U.KEYS6[0])


@test
def t_home():
    """the home screens with the receiver running (40 m, USB, unmuted at power-on with the start AF 51 - 20261215v06, owner; the
    night rule's MUTE until v05) and the panorama strip running:
    MAIN (20261218: home screen B - the 1 Hz frequency, the mode and filter chips, the S-meter in S units over a short bar, the 3D
    waterfall; holding the meter = the next meter) - the knob popup (DIAL-B turned 3 counts: VOLUME 54, captured
    within its 1.8 s) - MAIN in the NIGHT theme (MENU > THEME) - ANALOG and DUAL (MENU > Display > Home screen); goldens
    main, popup_af, main_night, analog, dual"""
    s = U.session(settle=6.0); bad = []; res = {}; t0 = s.m.t()
    s.run_for(4.0)                                                  # (20261218: the 3D history of home screen B full: 64 rows at 10 a second)
    r = U.rows(s)
    ok(U.screen(s) == "MAIN" and r[0] == "A 40m  USB FIL2 AGC-M RX" and r[1] == "7.074.000", "MAIN rows 0 / 1: %r" % r[:2], bad)
    ok(r[2].startswith("SPAN 48 kHz . 2D") and r[3] == "USB 2.4k" and r[4] == "7 050.00|7 098.00", "MAIN rows 2-4: %r" % r[2:5], bad)
    ok(r[7] == "S9+12|AF 51" and r[8].startswith("S-meter S9+12 >AF 51"), "MAIN meter rows: %r" % r[7:9], bad)   # (20261220: S9+12 - the new S-meter table, 7 MHz OFF -110.1 dB, was -111.0)
    ok(s.u32("rad_scope") == 1 and s.u32("rad_scope_drawn") > 20 and s.u32("scope_records") > 20, "scope strip: on %d drawn %d records %d" % (s.u32("rad_scope"), s.u32("rad_scope_drawn"), s.u32("scope_records")), bad)
    golden(s, "main", bad, res); mainpic = U.grab(s)
    # 20261218: holding the meter (home screen B) = the next meter (Po), the style stays BAR; 8 taps = round to S again
    U.long_tap(s, *U.MAIN_METER); s.run_for(0.5)
    ok(s.u32("rad_meter_style") == 0 and s.u32("rad_meter_sel") == 1 and U.row(s, 7).startswith("Po "), "meter held: style %d sel %d row 7 %r" % (s.u32("rad_meter_style"), s.u32("rad_meter_sel"), U.row(s, 7)), bad)
    for _ in range(8): U.tap(s, *U.MAIN_METER, after=0.2)
    s.run_for(MSG_GONE)
    ok(s.u32("rad_meter_sel") == 0 and U.row(s, 7) == "S9+12|AF 51", "meter round: sel %d row 7 %r" % (s.u32("rad_meter_sel"), U.row(s, 7)), bad)
    # the knob popup: DIAL-B 3 counts (AF 51 -> 54)
    U.knob_af(s, 3, after=0.4)
    ok(s.u32("rad_pop_kind") == 1 and s.u32("rad_af") == 54 and U.row(s, 7) == "S9+12|AF 54", "popup: kind %d AF %d row 7 %r" % (s.u32("rad_pop_kind"), s.u32("rad_af"), U.row(s, 7)), bad)
    golden(s, "popup_af", bad, res)
    s.run_for(2.0)
    ok(s.u32("rad_pop_kind") == 0, "popup still up after 1.8 s: kind %d" % s.u32("rad_pop_kind"), bad)
    # NIGHT: MENU > THEME (DAY -> NIGHT) > BACK
    U.menu_key(s); U.tap(s, *U.KEYS6[2]); U.tap(s, *U.KEYS6[0]); s.run_for(MSG_GONE)
    ok(s.u32("rad_theme") == 1 and U.screen(s) == "MAIN" and U.row(s, 0) == "A 40m  USB FIL2 AGC-M RX", "NIGHT: theme %d screen %s row 0 %r" % (s.u32("rad_theme"), U.screen(s), U.row(s, 0)), bad)
    golden(s, "main_night", bad, res)
    U.menu_key(s); U.tap(s, *U.KEYS6[2]); U.tap(s, *U.KEYS6[2]); U.tap(s, *U.KEYS6[2]); U.tap(s, *U.KEYS6[0])     # NIGHT -> PHOSPHOR -> AMBER -> DAY
    ok(s.u32("rad_theme") == 0, "theme back to DAY: %d" % s.u32("rad_theme"), bad)
    # ANALOG, DUAL: the home screen setting
    c0 = s.u32("set_commits")
    for which, name, keys in ((1, "ANALOG", "USB 2.4k AGC M P.AMP XVTR"), (2, "DUAL", "USB 2.4k AGC M P.AMP M<>S XVTR")):   # (20261222v96: home's header and chips)
        was = U.screen(s)
        go_home_screen(s, which)
        # FW BUG (main/firmware/app/lay.c ui_action A_BACK + ui_go's back stack): the menu was entered from the old home screen, so BACK out
        # of the menu pops that screen from the stack and shows the OLD home (e.g. MAIN) although ui_home is the new one; only a
        # further EXIT reaches the new home screen. Expected: leaving the menu shows the home screen just chosen.
        ok(U.screen(s) == name, "FW BUG: home screen set to %s, but leaving the menu by BACK shows %s (the old home from the back stack)" % (name, U.screen(s)), bad)
        if U.screen(s) != name: U.key(s, U.K_EXIT)                 # (the work-around, so the golden is still taken)
        s.run_for(MSG_GONE + 1.0)
        r = U.rows(s)
        ok(U.screen(s) == name and s.u32("ui_home") == U.SC[name] and r[3] == keys and r[1] == "7.074.000" and r[0] == ("A 40m  USB FIL2 AGC-M RX"),
           "%s (from %s): %s home %d rows %r" % (name, was, U.screen(s), s.u32("ui_home"), r[:4]), bad)
        ok(s.u32("set_commits") > c0, "leaving the menu with a change: no SETTINGS_PUT commit (set_commits %d)" % s.u32("set_commits"), bad)
        n = same_header(mainpic, U.grab(s)); res[name.lower() + "_header_px_differ"] = n
        ok(n == 0, "%s header: %d pixels differ from MAIN's header (y 0..75; 20261222v96)" % (name, n), bad)
        golden(s, name.lower(), bad, res)
    go_home_screen(s, 0)
    if U.screen(s) != "MAIN": U.key(s, U.K_EXIT)
    ok(U.screen(s) == "MAIN" and s.u32("ui_home") == 0, "home back to MAIN: %s" % U.screen(s), bad)
    common(s, bad)
    return dict(passed=not bad, bad=bad, goldens=res, emu_s=round(s.m.t() - t0, 1))


HEADER = (0, 0, 480, 76)                            # 20261222v95: the home screen's header (status row, frequency, mode / filter chips)
def same_header(a, b):
    """the pixels of the home header (HEADER) differing between two grabs: 0 = the screens share MAIN's header exactly"""
    n = 0
    for y in range(HEADER[1], HEADER[1] + HEADER[3]):
        ra, rb = a[2][y], b[2][y]
        n += sum(1 for x in range(HEADER[0], HEADER[0] + HEADER[2]) if ra[x] != rb[x])
    return n


@test
def t_scope():
    """the SCOPE screen (M.SCOPE key), 20261222v95 in the home screen's style (owner 2026-12-22: "inconsistent with the main screen, a lot
    of data at the top"): the header is MAIN's pixel for pixel (status row, 1 Hz frequency, mode / filter chips), no status text, no key
    row; value chips AGC / P.AMP / span / 2D-3D. 2D spectrum + waterfall, the waterfall full; then 3D (the 2D / 3D chip) with its history
    full; back to MAIN by M.SCOPE; goldens scope_2d, scope_3d"""
    s = U.session(settle=1.0); bad = []; res = {}; t0 = s.m.t()
    s.run_for(MSG_GONE); main = U.grab(s)
    U.key(s, U.K_MSCOPE); s.run_for(11.5)                            # (20261218v35: 11.5 s - the start-up is ~0.2 s longer with the APRS / MAP layouts: the 90 rows full with margin)
    r = U.rows(s)
    ok(U.screen(s) == "SCOPE" and s.u32("rad_view") == 1 and r[3] == "USB 2.4k AGC M P.AMP 48k 2D" and r[2] == "SPAN 48 kHz . 2D . REF 0 dB", "SCOPE: %s rows %r" % (U.screen(s), r[:4]), bad)
    n = same_header(main, U.grab(s)); res["header_px_differ"] = n
    ok(n == 0, "SCOPE header: %d pixels differ from MAIN's header (y 0..75)" % n, bad)
    d0 = s.u32("rad_scope_drawn"); s.run_for(0.5)
    ok(s.u32("rad_scope_drawn") - d0 >= 5, "frames drawn in 0.5 s: %d" % (s.u32("rad_scope_drawn") - d0), bad)
    golden(s, "scope_2d", bad, res)
    U.tap(s, *U.SCOPE_VIEW)
    ok(s.u32("rad_scope3d") == 1 and U.screen(s) == "SCOPE" and "3D waterfall" in U.msg(s), "3D: %d %s msg %r" % (s.u32("rad_scope3d"), U.screen(s), U.msg(s)), bad)
    s.run_for(11.0)                                                  # (v09: 64 rows + the waterfall under the 3D panel refilled)
    ok(U.row(s, 2) == "SPAN 48 kHz . 3D . REF 0 dB" and U.row(s, 3).endswith(" 3D"), "3D header / chip: %r %r" % (U.row(s, 2), U.row(s, 3)), bad)
    golden(s, "scope_3d", bad, res)
    U.tap(s, *U.SCOPE_VIEW); U.key(s, U.K_EXIT)                     # (v97: M.SCOPE on SCOPE = METER; EXIT = home)
    ok(s.u32("rad_scope3d") == 0 and U.screen(s) == "MAIN" and s.u32("rad_scope") == 1, "back: 3d %d %s scope %d" % (s.u32("rad_scope3d"), U.screen(s), s.u32("rad_scope")), bad)
    common(s, bad)
    return dict(passed=not bad, bad=bad, goldens=res, frames=s.u32("rx_scope_frames"), drawn=s.u32("rad_scope_drawn"), emu_s=round(s.m.t() - t0, 1))




# a busy band like the reference picture: a cluster of strong signals on the left, single carriers, a wide strong group on the right
MULTI = tuple([(7074000 - 20000 + 200 * i, -95 + (i * 37) % 30) for i in range(30)] + [(7074000 + df, lvl) for df, lvl in ((-6000, -84),
               (-1500, -73), (500, -60), (2600, -82), (6200, -98), (9000, -78))] + [(7074000 + 14000 + 200 * i, -70 + (i * 13) % 12) for i in range(14)])
@test
def t_scope_3d_multi():
    """v09: the 3D surface with many signals (synthetic, a cluster of strong ones like the owner's reference picture
    docs/ui_ref/ref_3d_spectrum_aethersdr.jpg): SCOPE screen, 3D on (the 2D / 3D chip, 20261222v95), 64 history lines at 10 a second; golden
    scope_3d_multi; the frame time of the 3D panel (one application pass with a 3D frame, the RT-core's ccnt) under 60 ms"""
    s = U.session(stations=MULTI, settle=1.0); bad = []; res = {}
    U.key(s, U.K_MSCOPE); U.tap(s, *U.SCOPE_VIEW)
    ok(s.u32("rad_scope3d") == 1 and s.u32("rad_3d_rows") == 64, "3D: %d rows %d" % (s.u32("rad_scope3d"), s.u32("rad_3d_rows")), bad)
    s.run_for(10.0)
    s.m.uc.mem_write(s.syms["app_poll_us_max"], b"\0\0\0\0"); f0 = s.u32("rad_3d_frames")
    s.run_for(2.0)
    us = s.u32("app_poll_us_max"); fr = s.u32("rad_3d_frames") - f0
    res["frame_us_max"] = us; res["3d_frames_2s"] = fr; res["px"] = s.u32("rad_3d_px")
    ok(5 <= fr <= 22 and us < 60000, "3D: %d frames in 2 s, longest pass %u us" % (fr, us), bad)
    golden(s, "scope_3d_multi", bad, res)
    common(s, bad)
    return dict(passed=not bad, bad=bad, goldens=res)


def w32(s, name, v, off=0): s.m.uc.mem_write(s.syms[name] + off, struct.pack("<i", v))
# 20261222v99: the METER face's corners that hold the value readout (x 18..122, y 84..108) and "peak hold" (x 18..98, y 109..122) must be
# plain black in the rendered face (ameter.c face[], 464 x 174 at 8, 78): no scale label, tick or arc reaches them, and the readout is clipped
# to its box, so a readout no wider than the box (am_val_w <= VB_W 104) never touches the scale. The TX key (METER.LAY 404 84 64 44) covers
# its own rectangle (the face cache holds its background): on the panel the 6 px strips left of it and below it, towards the dial, are black.
METER_BOXES = ((18, 84, 122, 108), (18, 109, 98, 122))
METER_TX_RING = ((398, 84, 404, 134), (398, 128, 469, 134))
VB_W = 104
def meter_boxes_ink(s):
    """pixels that are not the face's background in the readout / peak corners of the face cache and around the TX key on the panel
    (0 = clear). 20261223v01 (owner): the face is the theme's screen background (ui_pal[K_BG]), not black - compared against that."""
    base, n = s.syms["face"], 0
    bg = s.m.mem(s.syms["ui_pal"], 2)                                  # (K_BG = ui_pal[0], RGB565 as stored)
    for x0, y0, x1, y1 in METER_BOXES:
        for y in range(y0, y1):
            row = s.m.mem(base + ((y - 78) * 464 + (x0 - 8)) * 2, (x1 - x0) * 2)
            n += sum(1 for k in range(0, len(row), 2) if row[k:k + 2] != bg)
    g = U.grab(s)
    sbg = g[2][76][2]                                                  # (the screen's background on the panel, left of the face)
    for x0, y0, x1, y1 in METER_TX_RING:
        n += sum(1 for y in range(y0, y1) for x in range(x0, x1) if g[2][y][x] != sbg)
    return n
@test
def t_meter():
    """20261222v95 (owner 2026-12-22: "one more screen without the waterfall, with a beautiful analog moving-needle S-meter"): the METER
    screen (app/ameter.c, ui/METER.LAY) - opened by M.SCOPE (v97: MAIN -> SCOPE -> METER; the MODE sheet has no METER tile any more); MAIN's header pixel for pixel; the analog meter settled
    on the station (S9+12, needle 0.55 of the S scale); a tap = the next meter (Po: the face drawn again, its name bold), 8 more = S again;
    hold = the peak needle off / on; a strong signal for 1 s leaves the ghost needle above the needle; the movement's step response
    (fast attack, slight overshoot, slow fall); the cost of a needle move (pixels, microseconds) and of the face; transmitting (the state
    written: UI only) = the Po needle and the TX line Po / SWR / ALC / Id / Vd; NIGHT; EXIT = back to MAIN; MENU > Display > Home screen
    METER makes it the home screen. Goldens meter, meter_tx, meter_night.
    20261222v99 (owner on v97): the face black in every theme, the dial bigger, the TX key in the face's top right corner (the FIL chip's
    column, SCOPE's chip row); the readout / peak / TX corners of the rendered face hold no scale ink in any of the 4 themes and the
    longest readouts ("S9+NN" of a -10 dBm signal, "Po 10.0W PEP") fit their box (UF_LB for the long one); a face pass under 30 ms"""
    s = U.session(settle=1.0); bad = []; res = {}; t0 = s.m.t()
    s.run_for(MSG_GONE); main = U.grab(s)
    U.key(s, U.K_MSCOPE); s.run_for(0.3)
    ok(U.screen(s) == "SCOPE", "M.SCOPE: %s" % U.screen(s), bad)
    U.key(s, U.K_MSCOPE); s.run_for(3.0)
    r = U.rows(s)
    ok(U.screen(s) == "METER" and r[3] == "USB 2.4k" and r[1] == "7.074.000" and r[7].startswith("S9+12"), "METER tile: %s rows %r" % (U.screen(s), r[:8]), bad)
    n = same_header(main, U.grab(s)); res["header_px_differ"] = n
    ok(n == 0, "METER header: %d pixels differ from MAIN's header (y 0..75)" % n, bad)
    s.run_for(MSG_GONE)
    pm, pk = U.i32(s, "am_pm"), U.i32(s, "am_pk_pm")
    ok(540 <= pm <= 560 and pk == pm, "needle settled: %d per mille (want S9+12 = 553), peak %d" % (pm, pk), bad)
    res["face_us"] = s.u32("am_face_us")
    golden(s, "meter", bad, res)
    n = meter_boxes_ink(s); res["corner_ink_day"] = n
    ok(n == 0 and s.u32("am_val_font") == 7 and 0 < s.u32("am_val_w") <= VB_W, "DAY: %d scale pixels in the readout / TX corners, readout font %d width %d" % (n, s.u32("am_val_font"), s.u32("am_val_w")), bad)
    # tap = the next meter (Po: receiving it rests at 0), 8 more = S again
    U.tap(s, *U.METER_FACE); s.run_for(1.5)
    ok(s.u32("rad_meter_sel") == 1 and U.i32(s, "am_pm") < 20 and U.row(s, 7).startswith("Po "), "tap: sel %d needle %d row 7 %r" % (s.u32("rad_meter_sel"), U.i32(s, "am_pm"), U.row(s, 7)), bad)
    for _ in range(8): U.tap(s, *U.METER_FACE, after=0.2)
    s.run_for(2.0)
    ok(s.u32("rad_meter_sel") == 0 and abs(U.i32(s, "am_pm") - pm) <= 5, "8 taps: sel %d needle %d" % (s.u32("rad_meter_sel"), U.i32(s, "am_pm")), bad)
    # hold = the peak needle on (20261222v96: stored as meterpeak, default off: a changed setting for the next commit)
    ok(s.u32("am_peak_on") == 0, "peak needle default: %d (want off)" % s.u32("am_peak_on"), bad)
    U.long_tap(s, *U.METER_FACE); s.run_for(0.3)
    ok(s.u32("am_peak_on") == 1 and U.msg(s) == "peak needle on" and s.u32("set_dirty") == 1, "hold: peak %d msg %r dirty %d" % (s.u32("am_peak_on"), U.msg(s), s.u32("set_dirty")), bad)
    # the TX key (20261222v96, as SCOPE's): TX is not enabled at power-on - it says so, nothing keyed
    tx0 = s.u32("rad_tx_presses")
    U.tap(s, *U.METER_TX); s.run_for(0.3)
    ok(s.u32("rad_tx_presses") == tx0 + 1 and U.msg(s).startswith("TX disabled") and U.i32(s, "rad_tx_st") != 2, "METER TX key: presses %d msg %r" % (s.u32("rad_tx_presses") - tx0, U.msg(s)), bad)
    # the ghost: -40 dBm for 1.2 s, then the station again: 0.5 s later the needle falls, the ghost holds the top
    st = list(s.board.rxm.stations)
    s.board.rxm.stations = [(7075000, -40.0)] + st[1:]; s.run_for(1.2)
    top = U.i32(s, "am_pm")
    s.board.rxm.stations = st; f0 = s.u32("am_frames"); s.run_for(0.5)
    nf = s.u32("am_frames") - f0; res["moves_per_s"] = nf * 2
    # (20261222v96: 50 a second on METER on the radio; the emulator's CPU model (~8x slower) bounds the main loop to ~16 passes a second with
    # a moving needle, so only "moving" is checked here - the rate itself is measured on the radio, docs/STATUS.md)
    ok(nf >= 6, "needle redraws while falling: %d in 0.5 s" % nf, bad)
    a, g = U.i32(s, "am_pm"), U.i32(s, "am_pk_pm"); res["ghost"] = dict(top=top, needle=a, peak=g)
    ok(top > 700 and g >= top - 5 and a < g - 60, "ghost: top %d, 0.5 s later needle %d peak %d" % (top, a, g), bad)
    s.run_for(4.0)
    ok(U.i32(s, "am_pk_pm") == U.i32(s, "am_pm"), "the ghost back on the needle after 4 s: %d %d" % (U.i32(s, "am_pk_pm"), U.i32(s, "am_pm")), bad)
    # v99: the longest S readout (-10 dBm: "S9+NN") in UF_BOLD inside its box
    s.board.rxm.stations = [(7075000, -10.0)] + st[1:]; s.run_for(1.0)
    v = U.row(s, 7).split("|")[0]; res["long_s"] = dict(text=v, font=s.u32("am_val_font"), w=s.u32("am_val_w"))
    ok(v.startswith("S9+") and len(v) == 5 and s.u32("am_val_font") == 7 and s.u32("am_val_w") <= VB_W, "long S readout %r: font %d width %d (box %d)" % (v, s.u32("am_val_font"), s.u32("am_val_w"), VB_W), bad)
    s.board.rxm.stations = st; s.run_for(4.0)
    # the cost of a needle move (the RT-core's cycle counter; the emulator runs ~8x slower than the radio) and of the face
    res["move_us_max"] = s.u32("am_us_max"); res["move_px"] = s.u32("am_px"); res["frames"] = s.u32("am_frames")
    ok(s.u32("am_us_max") < 8000 and 0 < s.u32("am_px") < 4000, "needle move: %d us max, %d pixels restored (emulator)" % (s.u32("am_us_max"), s.u32("am_px")), bad)
    res["face_pass_us"] = s.u32("am_face_pass_us")
    ok(res["face_us"] < 250000 and res["face_pass_us"] < 30000, "face render %d us, longest pass of it %d us (emulator; v99 limit 30 ms a pass, the watchdog is 126 ms)" % (res["face_us"], res["face_pass_us"]), bad)
    # the movement (am_steptest: 10 % -> 70 % of the scale and back)
    s.m.call("am_steptest", 100, 700)
    t = [U.i32(s, "am_test", 4 * k) for k in range(4)]; res["step"] = dict(rise_ms=t[0], overshoot_pm=t[1], fall_ms=t[2], settle_ms=t[3])
    ok(0 < t[0] <= 150 and 10 <= t[1] <= 80 and t[2] >= 600 and t[3] <= 500, "step response: rise %d ms overshoot %d pm fall %d ms settle %d ms" % tuple(t), bad)
    # transmitting (the state written - a UI picture only): Po 5.0 W, SWR 1.3, ALC 30 %, Id 1.45 A, Vd 13.8 V
    for m, v in ((1, 50), (2, 13), (3, 30), (5, 1450), (7, 13800)): w32(s, "rad_mval", v, 4 * m)
    w32(s, "rad_tx_st", 2); s.m.call("rad_ui_fresh"); s.run_for(MSG_GONE)
    r = U.rows(s)
    ok(r[5].startswith("Po 5.0W   SWR 1.3   ALC 30%") and r[7].startswith("Po 5.0W") and 490 <= U.i32(s, "am_pm") <= 510, "TX: rows 5 / 7 %r %r needle %d" % (r[5], r[7], U.i32(s, "am_pm")), bad)
    golden(s, "meter_tx", bad, res)
    # v99: the longest TX readout "Po 10.0W PEP": UF_LB (12), inside its box
    w32(s, "rad_mval", 100, 4); w32(s, "rad_pep", 1); s.m.call("rad_ui_fresh"); s.run_for(1.0)
    v = U.row(s, 7).split("|")[0]; res["long_tx"] = dict(text=v, font=s.u32("am_val_font"), w=s.u32("am_val_w"))
    ok(v == "Po 10.0W PEP" and s.u32("am_val_font") == 12 and s.u32("am_val_w") <= VB_W, "long TX readout %r: font %d width %d (box %d)" % (v, s.u32("am_val_font"), s.u32("am_val_w"), VB_W), bad)
    w32(s, "rad_pep", 0)
    w32(s, "rad_tx_st", 0)
    for m in (1, 2, 3, 5, 7): w32(s, "rad_mval", 0, 4 * m)
    s.m.call("rad_ui_fresh"); s.run_for(2.0)
    # NIGHT (MENU > THEME), back to DAY
    U.menu_key(s); U.tap(s, *U.KEYS6[2]); U.tap(s, *U.KEYS6[0]); s.run_for(MSG_GONE)
    ok(s.u32("rad_theme") == 1 and U.screen(s) == "METER", "NIGHT: theme %d %s" % (s.u32("rad_theme"), U.screen(s)), bad)
    golden(s, "meter_night", bad, res)
    # v99: the corners clear in NIGHT, PHOSPHOR and AMBER too (the face is built per theme), then DAY again
    for th in (1, 2, 3):
        if th > 1: U.menu_key(s); U.tap(s, *U.KEYS6[2]); U.tap(s, *U.KEYS6[0]); s.run_for(3.0)
        n = meter_boxes_ink(s); res["corner_ink_%d" % th] = n
        ok(s.u32("rad_theme") == th and U.screen(s) == "METER" and n == 0 and s.u32("am_face_pass_us") < 30000, "theme %d %s: %d scale pixels in the corners, face pass %d us" % (s.u32("rad_theme"), U.screen(s), n, s.u32("am_face_pass_us")), bad)
    U.menu_key(s); U.tap(s, *U.KEYS6[2]); U.tap(s, *U.KEYS6[0])
    # the BAND sheet from METER closes back to METER; EXIT = home (MAIN)
    U.tap(s, *U.MAIN_BANDT); ok(U.screen(s) == "BAND", "band target: %s" % U.screen(s), bad)
    U.tap(s, *U.MAIN_BANDT); ok(U.screen(s) == "METER", "band target again: %s (want METER)" % U.screen(s), bad)
    U.key(s, U.K_EXIT); ok(U.screen(s) == "MAIN", "EXIT on METER: %s" % U.screen(s), bad)
    # the home-screen choice (MENU > Display > Home screen, the 4th choice)
    go_home_screen(s, 3)
    if U.screen(s) != "METER": U.key(s, U.K_EXIT)                 # (the known back-stack issue of t_home)
    ok(U.screen(s) == "METER" and s.u32("ui_home") == U.SC["METER"], "home = METER: %s home %d" % (U.screen(s), s.u32("ui_home")), bad)
    U.key(s, U.K_EXIT); ok(U.screen(s) == "METER", "EXIT on the METER home: %s" % U.screen(s), bad)
    go_home_screen(s, 0)
    if U.screen(s) != "MAIN": U.key(s, U.K_EXIT)
    ok(U.screen(s) == "MAIN" and s.u32("ui_home") == 0, "home back to MAIN: %s" % U.screen(s), bad)
    common(s, bad)
    return dict(passed=not bad, bad=bad, goldens=res, emu_s=round(s.m.t() - t0, 1))
@test
def t_home_b():
    """20261218: home screen B (owner 2026-12-17, docs/ui_proposal/README.md) and its sheets, by touch: the amber MHz digits open the
    BAND sheet (golden band: t_menus), the digits again = closed; the mode chip opens the mode picker (golden sheet_mode), the filter
    chip replaces it with the filter picker (golden sheet_filter), the chip again = closed; on the mode picker MULTI moves the
    selection and MULTI push takes it (CW: the filter chip then shows "500"); a mode tile (USB) takes it and closes the picker; the
    frequency at 10.368.100.000 and the worst case 999.999.999.999 (the display offset rad_disp_off, written by the test: the transverter
    display path does not exist yet) - 44 px digits, GHz.MHz amber, the scale as offsets (goldens main_10ghz, main_999ghz)"""
    s = U.session(settle=6.0); bad = []; res = {}; t0 = s.m.t()
    U.tap(s, *U.MAIN_BANDT)
    ok(U.screen(s) == "BAND" and s.u32("rad_sel") == 4, "band target: %s sel %d" % (U.screen(s), s.u32("rad_sel")), bad)
    U.tap(s, *U.MAIN_BANDT)
    ok(U.screen(s) == "MAIN", "band target again: %s (want closed)" % U.screen(s), bad)
    U.tap(s, *U.MAIN_MODE); s.run_for(MSG_GONE)
    r = U.rows(s)
    ok(U.screen(s) == "MODE" and s.u32("rad_sel") == 1 and r[0] == "MODE  tap = take" and r[1] == "7.074.000" and r[3] == "USB 2.4k", "mode picker: %s sel %d rows %r" % (U.screen(s), s.u32("rad_sel"), r[:4]), bad)
    golden(s, "sheet_mode", bad, res)
    U.tap(s, *U.MAIN_FIL); s.run_for(0.5)
    ok(U.screen(s) == "FILTER" and s.u32("rad_sel") == 1 and U.row(s, 0) == "FILTER  tap = take", "filter chip on the mode picker: %s sel %d %r" % (U.screen(s), s.u32("rad_sel"), U.row(s, 0)), bad)
    golden(s, "sheet_filter", bad, res)
    U.tap(s, *U.MAIN_FIL)
    ok(U.screen(s) == "MAIN", "filter chip again: %s (want closed)" % U.screen(s), bad)
    U.tap(s, *U.MAIN_MODE); U.multi(s, 1)
    ok(U.screen(s) == "MODE" and s.u32("rad_sel") == 2, "MULTI +1 on the mode picker: %s sel %d" % (U.screen(s), s.u32("rad_sel")), bad)
    U.key(s, U.K_MULTI)
    ok(U.screen(s) == "MAIN" and s.u32("rad_mode") == 2 and U.row(s, 3) == "CW 500", "MULTI push: %s mode %d chips %r" % (U.screen(s), s.u32("rad_mode"), U.row(s, 3)), bad)
    U.tap(s, *U.MAIN_MODE); U.tap(s, *U.MODE_TILE[1])
    ok(U.screen(s) == "MAIN" and s.u32("rad_mode") == 1 and U.row(s, 3) == "USB 2.4k", "USB tile: %s mode %d chips %r" % (U.screen(s), s.u32("rad_mode"), U.row(s, 3)), bad)
    s.run_for(8.0)                                                  # (the 3D history full again, the message gone)
    for name, f, text, lo in (("main_10ghz", 10368100000, "10.368.100.000", "-24 kHz"), ("main_999ghz", 999999999999, "999.999.999.999", "-24 kHz")):
        s.m.uc.mem_write(s.syms["rad_disp_off"], struct.pack("<q", f - s.u32("rad_hz"))); s.run_for(1.0)
        ok(U.row(s, 1) == text, "%s: row 1 %r" % (name, U.row(s, 1)), bad)
        golden(s, name, bad, res)
    s.m.uc.mem_write(s.syms["rad_disp_off"], struct.pack("<q", 0)); s.run_for(0.5)
    ok(U.row(s, 1) == "7.074.000", "display offset 0 again: %r" % U.row(s, 1), bad)
    common(s, bad)
    return dict(passed=not bad, bad=bad, goldens=res, emu_s=round(s.m.t() - t0, 1))
@test
def t_menus():
    """the menu screens, by touch: MENU (the ten group tiles), GROUP (Display), CHOICE (Display > Theme), EDIT (CW keyer > Speed,
    a range editor, value changed with + once), XVTR (MENU > XVTR), BAND (20261218: the BAND sheet of home screen B, a tap on the MHz digits), FREQ (hold the frequency: direct entry,
    "14.074" typed); goldens menu, group_display, choice_theme, edit_cw_speed, xvtr, band, freq_entry"""
    s = U.session(settle=1.0); bad = []; res = {}; t0 = s.m.t()
    U.menu_key(s)
    r = U.rows(s)
    ok(U.screen(s) == "MENU" and r[0].startswith("MENU") and r[1] == "Display theme, light" and r[2] == "Audio AF at start, limit" and r[8] == "Calibration S-meter table", "MENU rows: %r" % r, bad)
    golden(s, "menu", bad, res)
    U.tap(s, *U.MENU_TILE[0])
    r = U.rows(s)
    ok(U.screen(s) == "GROUP" and r[0] == "MENU > Display (1/2)" and r[1].startswith("Backlight") and r[2] == "Theme DAY" and r[3] == "Home screen MAIN", "GROUP rows: %r" % r, bad)
    golden(s, "group_display", bad, res)
    U.tap(s, *U.list_row(1))
    r = U.rows(s)
    ok(U.screen(s) == "CHOICE" and r[0] == "CHOOSE Display > Theme (1/1)" and r[1] == "DAY *" and r[2] == "NIGHT " and r[4] == "AMBER ", "CHOICE rows: %r" % r, bad)
    golden(s, "choice_theme", bad, res)
    U.tap(s, *U.CHOICE_CANCEL)
    ok(U.screen(s) == "GROUP" and s.u32("rad_theme") == 0, "CANCEL: %s theme %d" % (U.screen(s), s.u32("rad_theme")), bad)
    U.tap(s, *U.KEYS6[0]); U.tap(s, *U.MENU_TILE[9]); U.tap(s, *U.list_row(2))
    U.tap(s, *U.EDIT_INC)
    r = U.rows(s)
    ok(U.screen(s) == "EDIT" and r[0] == "EDIT CW keyer > Speed (wpm)" and r[1].startswith("21") and r[2] == "5 .. 50: MULTI or -/+, push = OK", "EDIT rows: %r" % r, bad)
    golden(s, "edit_cw_speed", bad, res)
    U.tap(s, *U.EDIT_CANCEL)
    ok(U.screen(s) == "GROUP" and U.row(s, 3).startswith("Speed (wpm) 20"), "CANCEL: %s %r" % (U.screen(s), U.row(s, 3)), bad)
    U.tap(s, *U.KEYS6[0]); U.tap(s, *U.KEYS6[4])
    r = U.rows(s)
    ok(U.screen(s) == "XVTR" and r[3] == "BACK < PROF PROF > COPY CAL LO SAVE", "XVTR rows: %r" % r, bad)
    golden(s, "xvtr", bad, res)
    U.key(s, U.K_EXIT); U.key(s, U.K_EXIT); s.run_for(MSG_GONE)
    ok(U.screen(s) == "MAIN", "EXIT EXIT: %s" % U.screen(s), bad)
    U.tap(s, *U.MAIN_BANDT)
    r = U.rows(s)
    ok(U.screen(s) == "BAND" and r[0] == "BAND  tap = go; band in use = next stack" and s.u32("rad_sel") == 4 and r[3] == "USB 2.4k", "BAND: %s sel %d rows %r" % (U.screen(s), s.u32("rad_sel"), r[:4]), bad)
    golden(s, "band", bad, res)
    U.key(s, U.K_EXIT)
    U.long_tap(s, *U.MAIN_FREQ)
    for c in "14.074": U.tap(s, *U.FREQ_PAD[c], hold=0.12, after=0.25)
    s.run_for(0.5)
    r = U.rows(s)
    ok(U.screen(s) == "FREQ" and r[3].startswith("7 8 9 MHz 4 5 6 kHz"), "FREQ: %s rows %r" % (U.screen(s), r[:4]), bad)
    golden(s, "freq_entry", bad, res)
    U.tap(s, *U.KEYS6[0])
    ok(U.screen(s) == "MAIN" and s.u32("rad_hz") == 7074000, "FREQ BACK: %s %d" % (U.screen(s), s.u32("rad_hz")), bad)
    common(s, bad)
    return dict(passed=not bad, bad=bad, goldens=res, emu_s=round(s.m.t() - t0, 1))


@test
def t_menu_eq():
    """v21: MENU > Equalizer (the 11th tile, IF-DSP 23W): page 1 TX EQ (mic) / TX low 200 Hz / TX mid 1 kHz / TX high 2 kHz / Mic noise gate,
    page 2 RX EQ (speaker) / RX low 200 Hz / RX mid 1 kHz / RX high 2.5 kHz; defaults off / 0 dB / gate on. TX low +3 dB by the EDIT
    screen (-10..+10), TX EQ on, gate off, RX EQ on + RX high -2 dB: the application's values and, with the receiver running, the
    receive equalizer word 7E 09 to the IF-DSP (7E 09 A9 4A on, then 7E 09 A9 48 at -2 dB); golden group_eq"""
    s = U.session(settle=1.0); bad = []; res = {}; t0 = s.m.t()
    words = s.board.dspfpga.words
    U.menu_key(s)
    ok(U.screen(s) == "MENU", "MENU: %s" % U.screen(s), bad)
    U.tap(s, *U.MENU_TILE[10])
    r = U.rows(s)
    ok(U.screen(s) == "GROUP" and r[0] == "MENU > Equalizer (1/2)" and r[1] == "TX EQ (mic) off" and r[2] == "TX low 200 Hz 0 dB" and r[3] == "TX mid 1 kHz 0 dB"
       and r[4] == "TX high 2 kHz 0 dB" and r[5] == "Mic noise gate on", "Equalizer rows: %r" % r, bad)
    golden(s, "group_eq", bad, res)
    U.tap(s, *U.list_row(1))
    for _ in range(3): U.tap(s, *U.EDIT_INC)
    r = U.rows(s)
    ok(U.screen(s) == "EDIT" and r[0] == "EDIT Equalizer > TX low 200 Hz" and r[1].startswith("+3 dB") and r[2] == "-10 .. 10: MULTI or -/+, push = OK", "EDIT rows: %r" % r, bad)
    U.tap(s, *U.EDIT_OK)
    U.tap(s, *U.list_row(0)); U.tap(s, *U.list_row(1)); U.tap(s, *U.CHOICE_OK)          # TX EQ: on
    U.tap(s, *U.list_row(4)); U.tap(s, *U.list_row(0)); U.tap(s, *U.CHOICE_OK)          # Mic noise gate: off
    ok(U.i32(s, "rad_eq") == 3 and U.i32(s, "rad_eq_on") == 1 and U.i32(s, "rad_gate") == 0, "TX values: eq low %d on %d gate %d" % (U.i32(s, "rad_eq"), U.i32(s, "rad_eq_on"), U.i32(s, "rad_gate")), bad)
    n0 = len(words)
    U.tap(s, *U.GROUP_NEXT)                                                              # PAGE >
    r = U.rows(s)
    ok(r[0] == "MENU > Equalizer (2/2)" and r[1] == "RX EQ (speaker) off" and r[4] == "RX high 2.5 kHz 0 dB", "page 2 rows: %r" % r, bad)
    U.tap(s, *U.list_row(0)); U.tap(s, *U.list_row(1)); U.tap(s, *U.CHOICE_OK)          # RX EQ: on
    U.tap(s, *U.list_row(3))
    for _ in range(2): U.tap(s, *U.EDIT_DEC)
    U.tap(s, *U.EDIT_OK)
    ok(U.i32(s, "rad_eq_on", 4) == 1 and U.i32(s, "rad_eq", 20) == -2, "RX values: on %d high %d" % (U.i32(s, "rad_eq_on", 4), U.i32(s, "rad_eq", 20)), bad)
    w7e = [w for w in words[n0:] if w >> 24 == 0x7E]
    ok(0x7E09A94A in w7e and w7e[-1:] == [0x7E09A948], "RX EQ words to the IF-DSP: %s" % " ".join("%08x" % w for w in w7e), bad)
    U.tap(s, *U.KEYS6[0]); U.tap(s, *U.KEYS6[0])                                         # BACK, BACK: leaving the menu commits
    common(s, bad)
    return dict(passed=not bad, bad=bad, goldens=res, emu_s=round(s.m.t() - t0, 1))


@test
def t_v24_panels():
    """v24: the FUNCTION key's tiles (P.AMP ATT NB NR AGC / FILTER MUTE VFO SCOPE EQ, MULTI selection on NB), the QUICK list (page 1:
    RF power, Mic SSB (20261219v15: the MIC gain slot), TX bandwidth, Mic noise gate, TX EQ) and the MULTI pop-up over MAIN (RF power / Mic SSB / Filter / AGC, the
    first row selected); goldens function, quick, mpop_main"""
    s = U.session(settle=6.0); bad = []; res = {}; t0 = s.m.t()
    U.key(s, U.K_FUNCTION); U.multi(s, 2); s.run_for(MSG_GONE)
    r = U.rows(s)
    ok(U.screen(s) == "FUNC" and r[3] == "BACK QUICK SCOPE" and s.u32("rad_sel") == 2, "FUNC: %s rows %r sel %d" % (U.screen(s), r[:4], s.u32("rad_sel")), bad)
    golden(s, "function", bad, res)
    U.key(s, U.K_FUNCTION); U.key(s, U.K_QUICK); s.run_for(MSG_GONE)
    r = U.rows(s)
    ok(U.screen(s) == "GROUP" and r[0] == "MENU > QUICK (1/3)" and r[1].startswith("RF power ") and r[2].startswith("Mic SSB") and r[3].startswith("TX bandwidth")
       and r[4].startswith("Mic noise gate") and r[5].startswith("TX EQ"), "QUICK rows: %r" % r, bad)
    golden(s, "quick", bad, res)
    U.key(s, U.K_QUICK); s.run_for(MSG_GONE)
    U.key(s, U.K_MULTI, after=1.0)
    ok(s.u32("rad_mpop") == 1 and U.screen(s) == "MAIN", "pop-up: %d %s" % (s.u32("rad_mpop"), U.screen(s)), bad)
    golden(s, "mpop_main", bad, res)
    U.key(s, U.K_EXIT)
    ok(s.u32("rad_mpop") == 0, "EXIT: pop-up %d" % s.u32("rad_mpop"), bad)
    common(s, bad)
    return dict(passed=not bad, bad=bad, goldens=res, emu_s=round(s.m.t() - t0, 1))


@test
def t_digi():
    """M3: the DIGI screen - M.SCOPE held opens it: FT8 (the default), USB-D (20261218), the 40 m FT8 dial 7.074; header (mode, dial, decoder state,
    UTC + source), the decode list, the waterfall strip, keys BACK MODE BAND CLR TIME MENU (golden digi, the UTC field masked); MODE = FT4
    on its dial (7.0475), MODE x5 = FT8 again; BAND = the next band with an FT8 dial (30 m 10.136); TIME = the time on the message line;
    M.SCOPE held again = home, the decoder stopped"""
    import rxrig
    s = U.session(settle=6.0); bad = []; res = {}; t0 = s.m.t()
    SCD = 14                                                    # main/firmware/app/ui.h SC_DIGI
    U.key(s, U.K_MSCOPE, hold=1.0, after=1.0)
    a = rxrig.app_state(s)
    ok(s.u32("ui_cur") == SCD and s.u32("dgv_running") == 1, "DIGI: screen %d running %d" % (s.u32("ui_cur"), s.u32("dgv_running")), bad)
    ok(a["hz"] == 7074000 and a["mode"] == 11, "DIGI: %d Hz mode %d (want 7074000 USB-D = 11)" % (a["hz"], a["mode"]), bad)
    s.run_for(MSG_GONE)
    golden(s, "digi", bad, res, mask=((356, 0, 124, 22),))
    # (owner 2026-12-18) MODE = the decoder picker (DGMODE.LAY): a tile = that decoder, back on DIGI
    U.tap(s, *U.DG_MODEKEY, after=0.5)
    ok(s.u32("ui_cur") == U.SC["DGMODE"], "MODE: screen %d (want the decoder picker)" % s.u32("ui_cur"), bad)
    golden(s, "digi_picker", bad, res, mask=((356, 0, 124, 22),))
    U.tap(s, *U.DG_TILE[1], after=1.0)
    ok(s.u32("ui_cur") == SCD and rxrig.app_state(s)["hz"] == 7047500, "FT4 tile: screen %d dial %d" % (s.u32("ui_cur"), rxrig.app_state(s)["hz"]), bad)
    U.tap(s, *U.DG_MODEKEY, after=0.5); U.tap(s, *U.DG_TILE[6], after=0.8)  # CW (owner 2026-12-16: CW among the decoders)
    a = rxrig.app_state(s)
    ok(a["mode"] == 3 and s.u32("dgv_running") == 1, "CW tile: CW decoder in CW mode (API CW = 3): mode %d running %d" % (a["mode"], s.u32("dgv_running")), bad)
    U.tap(s, *U.DG_MODEKEY, after=0.5); U.tap(s, *U.DG_TILE[0], after=0.8)  # FT8
    a = rxrig.app_state(s)
    ok(a["hz"] == 7074000 and a["mode"] == 11, "FT8 tile: back to FT8 (USB-D) %d mode %d" % (a["hz"], a["mode"]), bad)
    U.tap(s, *U.centre(162, 238, 75, 32), after=1.0)
    ok(rxrig.app_state(s)["hz"] == 10136000, "BAND: 30 m FT8 %d" % rxrig.app_state(s)["hz"], bad)
    U.tap(s, *U.centre(384, 226, 88, 44), after=0.5)                 # TIME (20261222: five keys of 88)
    ok("UTC" in U.msg(s), "TIME: message %r" % U.msg(s), bad)
    U.key(s, U.K_MSCOPE, hold=1.0, after=1.0)
    ok(s.u32("ui_cur") != SCD and s.u32("dgv_running") == 0, "M.SCOPE held again: screen %d running %d" % (s.u32("ui_cur"), s.u32("dgv_running")), bad)
    common(s, bad)
    return dict(passed=not bad, bad=bad, goldens=res, emu_s=round(s.m.t() - t0, 1))


@test
def t_digi_x():
    """20261218: the own decoders on the DIGI screen - the picker's second page (MORE); PSK (index 16): 40 m 7.040, the label = PSK63; SSTV (17): LSB 7.165 and the picture view DGIMG (golden digi_picture); WEFAX (18): DWD 3855 -> USB-D 3853.1, BAND 7878.1; FT8 from the picture view = the list; ACARS (15): AM on 131.725 MHz, BAND = 131.525; RTTY (13): USB-D on the 40 m RTTY dial 7.040, the header
    label tapped = the next profile (50 Bd), held = reverse; NAVTEX (14): USB-D 516.3 kHz (the 518 kHz carrier 1700 Hz up), BAND = the
    next channel (490 kHz: 488.3), the label = SITOR-B; the decoder running after each choice"""
    import rxrig
    s = U.session(settle=6.0); bad = []; res = {}; t0 = s.m.t()
    U.key(s, U.K_MSCOPE, hold=1.0, after=1.0)
    U.tap(s, *U.DG_MODEKEY, after=0.5); U.dg_pick(s, U.DG_IDX["RTTY"], after=1.0)
    a = rxrig.app_state(s)
    ok(a["hz"] == 7040000 and a["mode"] == 11 and s.u32("dgv_running") == 1, "RTTY tile: %d Hz mode %d running %d" % (a["hz"], a["mode"], s.u32("dgv_running")), bad)
    U.tap(s, *U.centre(4, 0, 58, 22), after=0.8)
    ok(s.u32("dgv_rtty") == 1 and s.u32("dgv_running") == 1, "RTTY label tapped: profile %d running %d" % (s.u32("dgv_rtty"), s.u32("dgv_running")), bad)
    U.long_tap(s, *U.centre(4, 0, 58, 22), after=0.8)
    ok(s.u32("dgv_rtty") == 9 and s.u32("dgv_running") == 1, "RTTY label held: reverse (profile %d) running %d" % (s.u32("dgv_rtty"), s.u32("dgv_running")), bad)
    U.tap(s, *U.DG_MODEKEY, after=0.5); U.dg_pick(s, U.DG_IDX["NAVTEX"], after=1.0)
    a = rxrig.app_state(s)
    ok(a["hz"] == 516300 and a["mode"] == 11 and s.u32("dgv_running") == 1, "NAVTEX tile: %d Hz mode %d running %d" % (a["hz"], a["mode"], s.u32("dgv_running")), bad)
    U.tap(s, *U.centre(162, 238, 75, 32), after=1.0)
    ok(rxrig.app_state(s)["hz"] == 488300, "BAND: NAVTEX 490 kHz channel %d" % rxrig.app_state(s)["hz"], bad)
    U.tap(s, *U.centre(4, 0, 58, 22), after=0.8)
    ok(s.u32("dgv_navtex") == 1 and s.u32("dgv_running") == 1, "NAVTEX label: SITOR-B %d running %d" % (s.u32("dgv_navtex"), s.u32("dgv_running")), bad)
    U.tap(s, *U.DG_MODEKEY, after=0.5); U.dg_pick(s, U.DG_IDX["ACARS"], after=1.0)     # ACARS: AM on 131.725 MHz, BAND = 131.525
    a = rxrig.app_state(s)
    ok(a["hz"] == 131725000 and a["mode"] == 2 and s.u32("dgv_running") == 1, "ACARS tile: %d Hz mode %d (want AM = 2) running %d" % (a["hz"], a["mode"], s.u32("dgv_running")), bad)
    U.tap(s, *U.centre(162, 238, 75, 32), after=1.0)
    ok(rxrig.app_state(s)["hz"] == 131525000, "BAND: ACARS 131.525 %d" % rxrig.app_state(s)["hz"], bad)
    U.tap(s, *U.DG_MODEKEY, after=0.5); U.dg_pick(s, U.DG_IDX["PSK"], after=1.0)    # PSK: off band -> 40 m 7.040 USB-D; the label = PSK63
    a = rxrig.app_state(s)
    ok(a["hz"] == 7040000 and a["mode"] == 11 and s.u32("dgv_running") == 1, "PSK tile: %d Hz mode %d running %d" % (a["hz"], a["mode"], s.u32("dgv_running")), bad)
    U.tap(s, *U.centre(4, 0, 58, 22), after=0.8)
    ok(s.u32("dgv_psk") == 1 and s.u32("dgv_running") == 1, "PSK label: PSK63 %d running %d" % (s.u32("dgv_psk"), s.u32("dgv_running")), bad)
    # SSTV (17): 40 m 7.165 in LSB (API LSB = 0), the picture view (DGIMG) waiting for a VIS; the label = back to the list
    U.tap(s, *U.DG_MODEKEY, after=0.5); U.dg_pick(s, U.DG_IDX["SSTV"], after=1.0)
    a = rxrig.app_state(s)
    ok(a["hz"] == 7165000 and a["mode"] == 0 and s.u32("dgv_running") == 1 and s.u32("ui_cur") == U.SC["DGIMG"],
       "SSTV tile: %d Hz mode %d running %d screen %d" % (a["hz"], a["mode"], s.u32("dgv_running"), s.u32("ui_cur")), bad)
    s.run_for(MSG_GONE)
    golden(s, "digi_picture", bad, res, mask=((356, 0, 124, 22),))
    U.tap(s, *U.centre(162, 238, 75, 32), after=1.0)                          # BAND: 20 m 14.230, USB-D (SSTV above 10 MHz)
    a = rxrig.app_state(s)
    ok(a["hz"] == 14230000 and a["mode"] == 11 and s.u32("dgv_running") == 1, "SSTV BAND: %d Hz mode %d running %d" % (a["hz"], a["mode"], s.u32("dgv_running")), bad)
    U.tap(s, *U.centre(4, 0, 58, 22), after=0.8)
    ok(s.u32("ui_cur") == U.SC["DIGI"] and s.u32("dgv_running") == 1, "SSTV label: the list (screen %d)" % s.u32("ui_cur"), bad)
    # WEFAX (18): DWD 3855 kHz -> the USB-D dial 3853.1; BAND = 7880 -> 7878.1
    U.tap(s, *U.DG_MODEKEY, after=0.5); U.dg_pick(s, U.DG_IDX["WEFAX"], after=1.0)
    a = rxrig.app_state(s)
    ok(a["hz"] == 3853100 and a["mode"] == 11 and s.u32("ui_cur") == U.SC["DGIMG"], "WEFAX tile: %d Hz mode %d screen %d" % (a["hz"], a["mode"], s.u32("ui_cur")), bad)
    U.tap(s, *U.centre(162, 238, 75, 32), after=1.0)
    ok(rxrig.app_state(s)["hz"] == 7878100, "BAND: WEFAX 7880 %d" % rxrig.app_state(s)["hz"], bad)
    U.tap(s, *U.DG_MODEKEY, after=0.5); U.dg_pick(s, U.DG_IDX["FT8"], after=1.0)      # FT8 from the picture view: the list again
    ok(s.u32("ui_cur") == U.SC["DIGI"] and s.u32("dgv_running") == 1, "FT8 from the picture view: screen %d" % s.u32("ui_cur"), bad)
    common(s, bad)
    return dict(passed=not bad, bad=bad, goldens=res, emu_s=round(s.m.t() - t0, 1))


def dominant(s, box=(8, 22, 324, 52)):
    """the most frequent colour inside box that is not the screen's background (the panel's pixel at 0, 271): (r, g, b)"""
    w, h, px = U.grab(s); bg = px[h - 1][0]; n = {}
    x0, y0, bw, bh = box
    for y in range(y0, y0 + bh):
        for x in range(x0, x0 + bw):
            c = px[y][x]
            if c != bg: n[c] = n.get(c, 0) + 1
    return max(n, key=n.get) if n else bg

def near(c, hexrgb, tol=8):
    v = int(hexrgb.lstrip("#"), 16); want = (v >> 16, (v >> 8) & 255, v & 255)
    return all(abs(a - b) <= tol for a, b in zip(c, want))


@test
def t_freq_txcolour():
    """20261219 (owner): the main frequency coloured by TX status (rad_freq_tx_class: rad_tx_class of the radio's own TX frequency;
    a TRV band: its profile) - 14.074 MHz (amateur band): today's colours (the text / accent, neither amber nor grey); 26.965 MHz
    (outside: TX with a warning): the whole number orange #FF7A00 in DAY and AMBER (owner 2026-12-19: amber was too close to DAY's
    accent; PHOSPHOR keeps #FFB000) (palette txwarn); 118.1 MHz AM (the airband, locked): grey #808080
    (txoff); 118.1 with txair=1: orange. NIGHT: the same three as reds - normal #FF0000, medium #B00000, dim #600000. A TRV band with
    power limit 0 = grey, limit 3000 mW = normal. The palettes carry the colours by name (THEME_*.PAL txwarn / txoff)"""
    s = U.session(settle=6.0); bad = []; res = {}; t0 = s.m.t()
    def at(hz, mode=None, air=0):
        s.m.uc.mem_write(s.syms["rad_tx_air"], struct.pack("<i", air))
        if mode is not None: U.safe_call(s, "rad_mode_set", mode)
        U.safe_call(s, "rad_set_freq", hz); s.run_for(0.8)              # (not from inside the ring code: uirig.safe_call)
        return dominant(s), U.i32(s, "rad_tx_hz")
    for theme, normal, warn, off in ((0, ("#E8EEF4", "#FFB224"), "#FF7A00", "#808080"), (1, ("#FF0000",), "#B00000", "#600000"), (3, ("#FFC060", "#FFD27A"), "#FF7A00", "#808080")):
        s.m.call("ui_theme_set", theme); s.run_for(0.5)
        c, tx = at(14074000, 1)
        ok(any(near(c, n) for n in normal) and not near(c, warn) and not near(c, off), "theme %d 14.074 (tx %d): %s, want one of %s" % (theme, tx, c, normal), bad)
        c, tx = at(26965000)
        ok(near(c, warn), "theme %d 26.965 (tx %d): %s, want %s" % (theme, tx, c, warn), bad)
        c, tx = at(118100000, 6)
        ok(near(c, off), "theme %d 118.1 AM (tx %d): %s, want %s" % (theme, tx, c, off), bad)
        c, tx = at(118100000, None, air=1)
        ok(near(c, warn), "theme %d 118.1 txair=1: %s, want %s" % (theme, c, warn), bad)
        res[theme] = "ok"
    s.m.call("ui_theme_set", 0); s.m.uc.mem_write(s.syms["rad_tx_air"], struct.pack("<i", 0))
    s.m.call("rad_mode_set", 1); s.m.call("rad_set_freq", 14074000); s.run_for(0.5)
    xv = lambda pwr: s.m.uc.mem_write(s.syms["ui_xv"], struct.pack("<10s2xIIiHH", b"10G", 144000, 10368000, 0, 0, pwr))
    xv(0); s.m.call("xvtr_activate", 0); s.run_for(0.8)
    c = dominant(s)
    ok(U.i32(s, "xvtr_act") == 0 and near(c, "#808080"), "TRV 10G limit 0: act %d %s, want grey" % (U.i32(s, "xvtr_act"), c), bad)
    xv(3000); s.m.call("rad_ui_mark"); s.run_for(0.8)
    c = dominant(s)
    ok(any(near(c, n) for n in ("#E8EEF4", "#FFB224")), "TRV 10G limit 3000 mW: %s, want the normal colours" % (c,), bad)
    s.m.call("xvtr_activate", -1); s.run_for(0.5)
    common(s, bad)
    return dict(passed=not bad, bad=bad, res=res, emu_s=round(s.m.t() - t0, 1))


@test
def t_freq_region():
    """20261222v93 (owner): the main frequency's colour follows the chosen band plan (rad_tx_reg 1 = IARU R1 default, 2, 3, 4 = Japan; MENU > Receiver >
    Band plan): DAY theme; 146.5 MHz FM: orange (outside) in R1, normal in R2 and R3; 7.25 MHz: orange in R1 and R3, normal in R2; 425 MHz FM:
    orange in R1 and R3, normal in R2; 70.2 MHz: normal in R1, orange in R2 and R3; 14.074 normal in all three; 118.1 MHz AM (locked) grey in all"""
    s = U.session(settle=6.0); bad = []; res = {}; t0 = s.m.t()
    s.m.call("ui_theme_set", 0); s.run_for(0.5)
    normal, warn, off = ("#E8EEF4", "#FFB224"), "#FF7A00", "#808080"
    def at(reg, hz, mode):
        s.m.uc.mem_write(s.syms["rad_tx_reg"], struct.pack("<i", reg))
        U.safe_call(s, "rad_mode_set", mode); U.safe_call(s, "rad_set_freq", hz); s.run_for(0.8)
        return dominant(s)
    # (hz, mode, colour in R1, R2, R3, Japan): n normal, w warning, o off (2026-12-22: Japan - 146.5 / 425 / 70.2 outside, 3.64 MHz a gap, 3.67 in)
    for hz, mode, want in ((146500000, 7, "wnnw"), (7250000, 1, "wnww"), (425000000, 7, "wnww"), (70200000, 1, "nwww"), (14074000, 1, "nnnn"), (118100000, 6, "oooo"),
                           (3640000, 0, "nnnw"), (3670000, 0, "nnnn")):
        for reg in (1, 2, 3, 4):
            c = at(reg, hz, mode); w = want[reg - 1]
            good = (any(near(c, n) for n in normal) and not near(c, warn) and not near(c, off)) if w == "n" else near(c, warn) if w == "w" else near(c, off)
            ok(good, "R%d %d Hz: %s, want %s" % (reg, hz, c, {"n": normal, "w": warn, "o": off}[w]), bad)
    s.m.uc.mem_write(s.syms["rad_tx_reg"], struct.pack("<i", 1))
    common(s, bad)
    return dict(passed=not bad, bad=bad, res=res, emu_s=round(s.m.t() - t0, 1))


@test
def t_idle_menu():
    """20261222v94: MENU > Display > Backlight timer (OFF | 15 s | 30 s | 1 min | 3 min | 5 min) and MENU > System > Auto power off (OFF | 30 | 60 | 90 |
    120 min - ICOM's list), both OFF by default; the choice list shows the values; a pick + OK applies at once (idle_bl_s seconds / idle_apo_min
    minutes) and leaving the menu stores it (SETTINGS_PUT bltimer / apo: GET reads it back); picking OFF again is 0"""
    import fwrig as F
    from fwrig import Port
    s = U.session(settle=3.0); bad = []; res = {}; t0 = s.m.t(); p = Port(s)
    def get(k):
        st, d, ans = p.call(F.SETTINGS_GET, F.setting(k))
        return ans[0][2].split(b"\0")[0].decode() if st == F.OK and ans else None
    def pick(group, idx, row, want_rows):
        U.open_menu_item(s, group, idx)
        got = [U.row(s, i) for i in range(9)]
        res.setdefault("rows", []).append(got)
        ok(U.screen(s) == "CHOICE", "item %d of group %d: screen %s rows %r" % (idx, group, U.screen(s), got), bad)
        ok(all(any(w in r for r in got) for w in want_rows), "choice list %r lacks %r" % (got, want_rows), bad)
        U.tap(s, *U.list_row(row)); U.tap(s, *U.CHOICE_OK); U.tap(s, *U.KEYS6[0]); U.tap(s, *U.KEYS6[0])
    ok(s.u32("idle_bl_s") == 0 and s.u32("idle_apo_min") == 0, "defaults %d %d" % (s.u32("idle_bl_s"), s.u32("idle_apo_min")), bad)
    pick(0, 6, 2, ("OFF", "15 s", "30 s", "1 min"))
    ok(s.u32("idle_bl_s") == 30 and get("bltimer") == "bltimer=30", "backlight timer: %d %s" % (s.u32("idle_bl_s"), get("bltimer")), bad)
    pick(8, 9, 1, ("OFF", "30 min", "60 min", "90 min"))
    ok(s.u32("idle_apo_min") == 30 and get("apo") == "apo=30", "auto power off: %d %s" % (s.u32("idle_apo_min"), get("apo")), bad)
    pick(8, 9, 4, ("120 min",))
    ok(s.u32("idle_apo_min") == 120 and get("apo") == "apo=120", "auto power off 120: %d %s" % (s.u32("idle_apo_min"), get("apo")), bad)
    pick(8, 9, 0, ("OFF",)); pick(0, 6, 0, ("OFF",))
    ok(s.u32("idle_bl_s") == 0 and s.u32("idle_apo_min") == 0 and get("apo") == "apo=0", "OFF again: %d %d %s" % (s.u32("idle_bl_s"), s.u32("idle_apo_min"), get("apo")), bad)
    common(s, bad)
    return dict(passed=not bad, bad=bad, res=res, emu_s=round(s.m.t() - t0, 1))


@test
def t_band_no_message():
    """20261222v94 (owner): a band pick shows no message on the screen ("<band> register n/3" and "TRV <name>" are gone; the log line stays); the band stack
    behaviour is unchanged: 2 m picked twice = register 2 (144.174 -> the stack's second register 144.050 MHz FM)"""
    s = U.session(settle=3.0); bad = []
    U.safe_call(s, "rad_band_pick", 13); s.run_for(0.6)
    ok(U.msg(s) == "" and s.u32("rad_hz") == 145500000, "first pick: msg %r hz %d" % (U.msg(s), s.u32("rad_hz")), bad)
    U.safe_call(s, "rad_band_pick", 13); s.run_for(0.6)
    ok(U.msg(s) == "" and s.u32("rad_hz") == 144174000, "second pick (next register): msg %r hz %d" % (U.msg(s), s.u32("rad_hz")), bad)
    ok(any("band 2m register 2/3" in l for l in U.app_log(s)), "log line: %s" % U.app_log(s)[-3:], bad)
    return dict(passed=not bad, bad=bad)


@test
def t_no_menu_softkey():
    """20261222v94 (owner rule: the physical MENU key is always there, no screen carries a MENU softkey): the key row of FUNC, APRS, GPS, DIGI, DGIMG,
    MOTION, DATV, FDV and the MENU > group list has no "MENU" key (and no hole: the key rows span the width); the physical MENU key on each opens
    MENU, EXIT returns to that screen"""
    import glob, re
    bad = []; res = {}
    for f in sorted(glob.glob(os.path.join(ROOT, "main", "firmware", "ui", "*.LAY"))):          # the layouts themselves: no key whose text is MENU (MENU.LAY's own tiles are not keys)
        for ln in open(f):
            if re.match(r"key\s+\S+\s+.*\btext=MENU\b", ln): bad.append("%s: a MENU softkey: %s" % (os.path.basename(f), ln.strip()))
    s = U.session(settle=2.0)
    def keyrow():
        for r in [U.row(s, i) for i in range(16)]:
            if "BACK" in r.split() or r.startswith("BACK"): return r
        return None
    for name in ("FUNC", "APRS", "GPS", "DIGI", "DGIMG", "MOTION", "DATV", "FDV", "GROUP"):
        if name == "GROUP": U.menu_key(s); U.tap(s, *U.MENU_TILE[0])
        else: U.safe_call(s, "ui_go", U.SC[name]); s.run_for(1.0)
        if U.screen(s) != name: bad.append("%s: not reached (%s)" % (name, U.screen(s))); U.key(s, U.K_EXIT); continue
        kr = keyrow(); res[name] = kr
        ok(kr is None or "MENU" not in kr.split(), "%s key row %r (a MENU softkey)" % (name, kr), bad)
        if name == "GROUP": U.key(s, U.K_EXIT); U.key(s, U.K_EXIT); continue
        U.menu_key(s); s.run_for(0.4)
        ok(U.screen(s) == "MENU", "%s: the MENU key gave %s" % (name, U.screen(s)), bad)
        U.key(s, U.K_EXIT); s.run_for(0.4)
        ok(U.screen(s) == name, "%s: EXIT from MENU gave %s" % (name, U.screen(s)), bad)
        U.safe_call(s, "ui_go", U.SC["MAIN"]); s.run_for(0.5)
    print("no_menu_softkey", res)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_kbd_numpad():
    """20261222v94 (owner, field): MENU > Transverters, a number field (Radio IF / Transverter RF / LO error / TX delay) opens a NUMERIC keypad: only
    digits (RF / IF also "." = MHz, LO error also "-"), no letters, no SHIFT / 123 / SPACE; typing "144.2" in Radio IF gives 144200 kHz (up to 3
    decimals, more refused). The profile NAME keyboard has lower case (default) and SHIFT capitals; the name is stored and shown as typed ("Rx-2m")"""
    s = U.session(settle=1.0); bad = []; res = {}
    def keys_shown(): return U.row(s, 3)
    U.menu_key(s); U.tap(s, *U.MENU_TILE[6])
    U.tap(s, *U.list_row(2))
    res["IF"] = (keys_shown(), U.row(s, 4))
    ok(U.screen(s) == "KBD" and keys_shown().replace(" ", "") == "1234567890." and not any(c.isalpha() for c in keys_shown()) and "SHIFT" not in U.row(s, 4) and "123" not in U.row(s, 4) and "ABC" not in U.row(s, 4),
       "IF keypad: %s keys %r %r" % (U.screen(s), keys_shown(), U.row(s, 4)), bad)
    U.tap(s, *U.KBD_SHOW); U.tap(s, *U.KBD_SLOT[0]); U.tap(s, *U.KBD_SLOT[3]); U.tap(s, *U.KBD_SLOT[3]); U.tap(s, *U.KBD_SLOT[10]); U.tap(s, *U.KBD_SLOT[1])
    ok(U.row(s, 1) == "144.2_", "typed %r" % U.row(s, 1), bad)
    U.tap(s, *U.KBD_SLOT[12])                                      # a slot with no key: nothing
    U.tap(s, *U.KBD_SHIFT); U.tap(s, *U.KBD_PAGE); U.tap(s, *U.KBD_SPACE)
    ok(U.row(s, 1) == "144.2_" and keys_shown().replace(" ", "") == "1234567890.", "blank keys / shift / page / space did something: %r %r" % (U.row(s, 1), keys_shown()), bad)
    U.tap(s, *U.KBD_OK)
    ok(U.screen(s) == "GROUP" and xv(s, 0)["if_khz"] == 144200, "144.2 MHz: %s IF %d kHz" % (U.screen(s), xv(s, 0)["if_khz"]), bad)
    U.tap(s, *U.list_row(2)); U.tap(s, *U.KBD_SHOW)
    for sl in (0, 0, 0, 10, 0, 0, 0, 0): U.tap(s, *U.KBD_SLOT[sl])    # 111.1111: four decimals
    U.tap(s, *U.KBD_OK)
    ok(U.screen(s) == "KBD" and "decimals" in U.msg(s) and xv(s, 0)["if_khz"] == 144200, "4 decimals: %s msg %r IF %d" % (U.screen(s), U.msg(s), xv(s, 0)["if_khz"]), bad)
    U.tap(s, *U.KBD_CANCEL)
    U.tap(s, *U.GROUP_NEXT); U.tap(s, *U.list_row(0))
    res["err"] = keys_shown()
    ok(U.screen(s) == "KBD" and keys_shown().replace(" ", "") == "1234567890-", "LO error keypad: %s %r" % (U.screen(s), keys_shown()), bad)
    U.tap(s, *U.KBD_CANCEL); U.tap(s, *U.list_row(1))
    ok(U.screen(s) == "KBD" and keys_shown().replace(" ", "") == "1234567890", "TX delay keypad: %s %r" % (U.screen(s), keys_shown()), bad)
    U.tap(s, *U.KBD_CANCEL)
    # the name: lower case and capitals as typed
    U.tap(s, *U.GROUP_PREV); U.tap(s, *U.list_row(1)); U.tap(s, *U.KBD_SHOW)
    ok(U.screen(s) == "KBD" and U.kbd_page(s) == 0 and keys_shown() == U.KBD_PAGES[0], "name keyboard: %s %r" % (U.screen(s), keys_shown()), bad)
    U.kbd_type(s, "Rx-2m")
    ok(U.row(s, 1) == "Rx-2m_", "name typed %r (lower case kept)" % U.row(s, 1), bad)
    U.tap(s, *U.KBD_OK)
    ok(U.screen(s) == "GROUP" and xv(s, 0)["name"] == "Rx-2m" and any("Rx-2m" in r for r in U.rows(s)[:6]), "name stored as typed: %r rows %r" % (xv(s, 0)["name"], U.rows(s)[:6]), bad)
    print("kbd_numpad", res)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_kbd_return():
    """20261222v94 (owner, field): OK / CANCEL / EXIT on a keyboard returns to the menu it was opened from, the same list page and row (MENU > Transverters,
    MENU > Spots), never to the MENU tiles"""
    s = U.session(settle=1.0); bad = []; res = {}
    def st(): return (U.screen(s), s.u32("rad_sel"), s.u32("rad_menu_page"), U.row(s, 0))
    def group_case(tag, tile, page, row, typed):
        for how in ("ok", "cancel", "exit"):
            U.menu_key(s); U.tap(s, *U.MENU_TILE[tile])
            for _ in range(page): U.tap(s, *U.GROUP_NEXT)
            before = st(); U.tap(s, *U.list_row(row))
            if U.screen(s) != "KBD": bad.append("%s: no keyboard: %s" % (tag, U.screen(s))); U.key(s, U.K_EXIT); U.key(s, U.K_EXIT); continue
            if typed: U.tap(s, *U.KBD_SHOW); U.kbd_type(s, typed)
            if how == "ok": U.tap(s, *U.KBD_OK)
            elif how == "cancel": U.tap(s, *U.KBD_CANCEL)
            else: U.key(s, U.K_EXIT)
            after = st(); res["%s/%s" % (tag, how)] = (before, after)
            ok(after[0] == "GROUP" and after[3] == before[3] and after[2] == page and after[1] == page * 5 + row, "%s %s: before %s after %s (want the same GROUP, page %d row %d)" % (tag, how, before, after, page, page * 5 + row), bad)
            U.key(s, U.K_EXIT); U.key(s, U.K_EXIT)
    group_case("xvtr name", 6, 0, 1, "Q")
    group_case("xvtr IF", 6, 0, 2, "144000")
    group_case("xvtr RF", 6, 0, 3, "10368000")
    group_case("xvtr LO err", 6, 1, 0, "-150")
    group_case("xvtr TX delay", 6, 1, 1, "20")
    group_case("spots call", 14, 0, 0, "SQ6EMM")
    def xvtr_case(tag, via, field, typed):
        for how in ("ok", "cancel", "exit"):
            if via == "direct": U.safe_call(s, "ui_go", U.SC["XVTR"]); s.run_for(0.4)
            else:
                U.menu_key(s); U.tap(s, *U.MENU_TILE[6]); U.tap(s, *U.GROUP_NEXT); U.tap(s, *U.list_row(4)); s.run_for(0.4)
            if U.screen(s) != "XVTR": bad.append("%s: not the XVTR screen: %s" % (tag, U.screen(s))); U.key(s, U.K_EXIT); U.key(s, U.K_EXIT); continue
            cur = s.u32("ui_xv_cur"); r0 = U.rows(s)[:4]
            U.tap(s, *XROW[field]); s.run_for(0.3)
            if U.screen(s) != "KBD": bad.append("%s %s: no keyboard: %s" % (tag, field, U.screen(s))); U.key(s, U.K_EXIT); U.key(s, U.K_EXIT); continue
            if typed: U.tap(s, *U.KBD_SHOW); U.kbd_type(s, typed)
            if how == "ok": U.tap(s, *U.KBD_OK)
            elif how == "cancel": U.tap(s, *U.KBD_CANCEL)
            else: U.key(s, U.K_EXIT)
            res["%s %s/%s" % (tag, field, how)] = (U.screen(s), s.u32("ui_xv_cur"), U.rows(s)[:2])
            ok(U.screen(s) == "XVTR" and s.u32("ui_xv_cur") == cur, "%s %s %s: screen %s profile %d (was %d), want the XVTR screen of the same profile" % (tag, field, how, U.screen(s), s.u32("ui_xv_cur"), cur), bad)
            U.key(s, U.K_EXIT); U.key(s, U.K_EXIT)
            if U.screen(s) != "MAIN": U.key(s, U.K_EXIT)
    for via in ("direct", "menu"):
        for field, typed in (("name", "Q"), ("if", "144000"), ("rf", "10368000"), ("err", "-150"), ("txd", "20"), ("pwr", "100")):
            xvtr_case("xvtr screen " + via, via, field, typed)
    print("kbd_return", res)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_kbd():
    """20261216v04: the on-screen keyboard (KBD.LAY) of every MENU text field, by touch. MENU > WLAN, Mode station:
    SSID opens the keyboard (title, "0/32", the letters page, SHIFT 123 CLR); "Ham-Shack 5" typed (SHIFT = one capital, 123 for the
    digit / symbol, SPACE), OK -> "SSID Ham-Shack 5"; opened again it shows the SSID (prefill; golden kbd_letters); DEL + a letter +
    CANCEL = unchanged; EXIT = CANCEL; an empty SSID (CLR) refused with the message, the keyboard stays.
    Password: opens EMPTY, masked "*" (SHIFT 123 SHOW); "Ab1!x" typed -> "*****" (goldens kbd_symbols = the 123 page, kbd_symbols2
    = the #+= page); SHOW shows it, HIDE masks it; OK with 5 characters (WPA2) refused (message 8..63, nothing sent, the keyboard
    stays); SHIFT twice = caps lock (two capitals), SHIFT = off; DEL; OK -> "Password ***", one SETTINGS_PUT; the password never in a
    text row while masked, the log or the application log. XVTR > Name: the keyboard with the name, a letter typed in capitals"""
    s = U.session(settle=1.0); bad = []; res = {}; t0 = s.m.t(); seen = []
    U.menu_key(s); U.tap(s, *U.MENU_TILE[11])
    U.tap(s, *U.list_row(0)); U.tap(s, *U.list_row(1)); U.tap(s, *U.CHOICE_OK)
    ok(U.screen(s) == "GROUP" and U.row(s, 3) == "SSID (none)", "WLAN station rows %r" % U.rows(s)[:5], bad)
    # the SSID
    U.tap(s, *U.list_row(2))
    r = U.rows(s)
    ok(U.screen(s) == "KBD" and r[:5] == ["KBD WLAN > SSID", "_", "0/32", U.KBD_PAGES[0], "SHIFT 123 CLR"], "SSID keyboard %s %r" % (U.screen(s), r[:5]), bad)
    U.kbd_type(s, "Ham-Shack 5")
    r = U.rows(s)
    ok(r[1] == "Ham-Shack 5_" and r[2] == "11/32", "SSID typed %r" % r[:3], bad)
    U.tap(s, *U.KBD_OK)
    ok(U.screen(s) == "GROUP" and U.row(s, 3) == "SSID Ham-Shack 5" and U.cstr(s, "rad_wl_ssid") == "Ham-Shack 5", "after OK %r" % U.rows(s)[:5], bad)
    U.tap(s, *U.list_row(2)); s.run_for(MSG_GONE)
    r = U.rows(s)
    ok(U.screen(s) == "KBD" and r[1] == "Ham-Shack 5_" and r[2] == "11/32" and r[3] == U.KBD_PAGES[0], "SSID prefill %r" % r[:4], bad)
    golden(s, "kbd_letters", bad, res)
    U.tap(s, *U.KBD_DEL); U.tap(s, *U.KBD_DEL); U.kbd_type(s, "x")
    ok(U.row(s, 1) == "Ham-Shackx_", "DEL DEL x: %r" % U.row(s, 1), bad)
    U.tap(s, *U.KBD_CANCEL)
    ok(U.screen(s) == "GROUP" and U.row(s, 3) == "SSID Ham-Shack 5", "CANCEL: %s %r" % (U.screen(s), U.rows(s)[:4]), bad)
    U.tap(s, *U.list_row(2)); U.tap(s, *U.KBD_DEL); U.key(s, U.K_EXIT)
    ok(U.screen(s) == "GROUP" and U.row(s, 3) == "SSID Ham-Shack 5", "EXIT = CANCEL: %s %r" % (U.screen(s), U.rows(s)[:4]), bad)
    n0 = s.u32("net_puts")
    U.tap(s, *U.list_row(2)); U.tap(s, *U.KBD_SHOW)
    ok(U.row(s, 1) == "_", "CLR: %r" % U.row(s, 1), bad)
    U.tap(s, *U.KBD_OK)
    m = U.msg(s)
    ok(U.screen(s) == "KBD" and "1..32" in m and s.u32("net_puts") == n0, "an empty SSID: %s msg %r puts %d" % (U.screen(s), m, s.u32("net_puts") - n0), bad)
    U.tap(s, *U.KBD_CANCEL)
    ok(U.row(s, 3) == "SSID Ham-Shack 5", "after the refused SSID %r" % U.rows(s)[:4], bad)
    # the password
    U.tap(s, *U.list_row(3))
    r = U.rows(s)
    ok(U.screen(s) == "KBD" and r[:5] == ["KBD WLAN > Password", "_", "0/63", U.KBD_PAGES[0], "SHIFT 123 SHOW"], "password keyboard %r" % r[:5], bad)
    U.kbd_type(s, "Ab1!x", seen=seen)
    r = U.rows(s)
    ok(r[1] == "*****_" and r[2] == "5/63", "password typed %r" % r[:3], bad)
    U.tap(s, *U.KBD_PAGE); s.run_for(MSG_GONE)
    ok(U.kbd_page(s) == 1 and U.row(s, 4) == "#+= ABC SHOW", "123 page %r" % U.rows(s)[3:5], bad)
    golden(s, "kbd_symbols", bad, res)
    U.tap(s, *U.KBD_SHIFT)
    ok(U.kbd_page(s) == 2 and U.row(s, 4) == "123 ABC SHOW", "#+= page %r" % U.rows(s)[3:5], bad)
    golden(s, "kbd_symbols2", bad, res)
    seen.extend(U.rows(s))
    U.tap(s, *U.KBD_SHOW)
    r = U.rows(s)
    ok(r[1] == "Ab1!x_" and r[4].endswith("HIDE"), "SHOW: %r" % r[:5], bad)
    U.tap(s, *U.KBD_SHOW)
    r = U.rows(s); seen.extend(r)
    ok(r[1] == "*****_" and r[4].endswith("SHOW"), "HIDE: %r" % r[:5], bad)
    n0 = s.u32("net_puts")
    U.tap(s, *U.KBD_OK)
    m = U.msg(s)
    ok(U.screen(s) == "KBD" and "8..63" in m and s.u32("net_puts") == n0 and U.row(s, 1) == "*****_", "a 5-character WPA2 password: %s msg %r puts %d" % (U.screen(s), m, s.u32("net_puts") - n0), bad)
    U.tap(s, *U.KBD_PAGE)                                                                # letters
    U.tap(s, *U.KBD_SHIFT); U.tap(s, *U.KBD_SHIFT)
    ok(U.row(s, 4) == "CAPS 123 SHOW" and U.row(s, 3) == U.KBD_PAGES[0].upper(), "caps lock %r" % U.rows(s)[3:5], bad)
    U.tap(s, *U.KBD_SLOT[0]); U.tap(s, *U.KBD_SLOT[1])
    U.tap(s, *U.KBD_SHIFT)
    ok(U.row(s, 4) == "SHIFT 123 SHOW" and U.row(s, 3) == U.KBD_PAGES[0], "caps off %r" % U.rows(s)[3:5], bad)
    U.kbd_type(s, "ez", seen=seen); U.tap(s, *U.KBD_DEL)
    U.tap(s, *U.KBD_SHOW)
    ok(U.row(s, 1) == "Ab1!xQWe_" and U.row(s, 2) == "8/63", "caps lock + DEL: %r" % U.rows(s)[:3], bad)
    U.tap(s, *U.KBD_SHOW); seen.extend(U.rows(s))
    U.tap(s, *U.KBD_OK)
    seen.extend(U.rows(s))
    ok(U.screen(s) == "GROUP" and U.row(s, 4) == "Password ***" and s.u32("net_puts") == n0 + 1 and s.u32("rad_wl_haspass") == 1, "password OK: %s %r puts %d" % (U.screen(s), U.rows(s)[:5], s.u32("net_puts") - n0), bad)
    ok(not [x for x in seen if "Ab1!x" in x], "the password in a masked text row: %r" % [x for x in seen if "Ab1!x" in x][:3], bad)
    ok("Ab1!x" not in s.ram_log() and not any("Ab1!x" in l for l in U.app_log(s)) and "Ab1!x" not in U.msg(s), "the password in the log / application log / message", bad)
    # the transverter name (XVTR screen: the Name row)
    U.tap(s, *U.KEYS6[0]); U.tap(s, *U.KEYS6[4])
    ok(U.screen(s) == "XVTR", "XVTR: %s" % U.screen(s), bad)
    U.tap(s, *U.centre(160, 30, 316, 24))
    r = U.rows(s); name = r[1][:-1]
    ok(U.screen(s) == "KBD" and r[0] == "KBD Transverters > Name" and r[2] == "%d/9" % len(name) and r[3] == U.KBD_PAGES[0], "XVTR name keyboard %r" % r[:5], bad)   # (20261222v94: lower case as typed, SHIFT = capital)
    U.tap(s, *U.KBD_DEL); U.kbd_type(s, "q")
    ok(U.row(s, 1) == name[:-1] + "q_", "XVTR name typed %r (was %r)" % (U.row(s, 1), name), bad)
    U.tap(s, *U.KBD_OK)
    ok(U.screen(s) == "XVTR", "XVTR after OK: %s" % U.screen(s), bad)
    U.key(s, U.K_EXIT); U.key(s, U.K_EXIT); U.key(s, U.K_EXIT)
    common(s, bad)
    return dict(passed=not bad, bad=bad, goldens=res, xvtr_name=name, emu_s=round(s.m.t() - t0, 1))


# ---------------------------------------------------------------- 20261218v30: MENU > Transverters on the keyboard (owner 2026-12-18)
XV_FMT, XV_SIZE = "<10s2xIIiHH", 28                     # struct xvtr (app/ui.h): name, if_khz, rf_khz, lo_err_hz, txdelay_ms, pwr_mw
def xv(s, i):
    n, f_if, f_rf, err, txd, pwr = struct.unpack(XV_FMT, s.m.mem(s.syms["ui_xv"] + XV_SIZE * i, XV_SIZE))
    return dict(name=n.split(b"\0")[0].decode(), if_khz=f_if, rf_khz=f_rf, err=err, txd=txd, pwr=pwr)
def cfg_copy(text, seq=1, flags=1):
    """one copy of block S as the store writes it (2 KiB: header O7CF v1, the text, 0xFF to the end)"""
    import zlib
    t = text.encode(); h = struct.pack("<4sBBHI", b"O7CF", 1, flags, len(t), seq)
    return h + struct.pack("<I", zlib.crc32(h + t)) + t + b"\xff" * (0x800 - 16 - len(t))
XROW = {k: U.centre(160, 28 + 24 * i, 312, 22) for i, k in enumerate(("name", "if", "rf", "lo", "err", "txd", "tx", "pwr"))}   # XVTR.LAY value cells
def kbd_num(s, text):
    """the open numeric keypad (20261222v94: digits on slots 0..9 = 1234567890, "." slot 10, "-" slot 11): CLR, then the keys"""
    U.tap(s, *U.KBD_SHOW)
    for ch in text: U.tap(s, *U.KBD_SLOT[(int(ch) - 1) % 10 if ch.isdigit() else 10 if ch == "." else 11])
def store_get(s, key):
    import fwrig as F
    st, d, ans = F.Port(s).call(F.SETTINGS_GET, F.setting(key))
    return ans[0][2].split(b"\0")[0].decode() if st == F.OK and ans else None

@test
def t_xvtr_kbd():
    """20261218v30 (owner: "frequency entry in MENU > Transverters from the keyboard, not +/-"; "no lower range - only IF and TRV RF";
    TX delay 10..500 ms typed): the EEPROM holds an OLD 6-field line xvtr2=OLD,1296000,1300000,144000,-150,500 (RF from, RF to, IF,
    LO error, power): it loads (RF = the old RF from, TX delay 0). MENU > Transverters: Radio IF opens the keyboard on the digits page
    with the current value; CLR, 144000, OK -> 144000; RF 10368000; the LO row shows 10224000 kHz (RF - IF); a letter on the RF keyboard
    is refused (digits only, text unchanged), CANCEL keeps the value; RF = IF and RF 400 GHz refused (the keyboard stays). XVTR screen:
    TX delay 5 and 501 refused (message, the keyboard stays), 300 taken; LO error -150; golden xvtr_10g (the profile screen: IF, RF,
    LO, LO error, TX delay, power); leaving the menu commits xvtr1=v2,XVTR1,144000,10368000,-150,300,0 and xvtr2 in the new format"""
    import eeprom_model as E, test_fw_settings as TS, rig
    fwm0, b0 = rig.FWM, rig.BUILD
    rig.FWM, rig.BUILD = TS.EEPW
    bad = []; res = {}; kv = kv2 = None
    try:
        halves = E.default_image()
        halves[1][0xF400:0xFC00] = cfg_copy("cfgver=1\nxvtr2=OLD,1296000,1300000,144000,-150,500\n")
        box = {}
        def after(s): box["pair"] = E.Gt24Pair(s.board, halves).attach(s.board.riic[0])
        s = U.session(settle=1.0, after=after); t0 = s.m.t()
        x2 = xv(s, 1)
        ok(x2 == dict(name="OLD", if_khz=144000, rf_khz=1296000, err=-150, txd=0, pwr=500), "the old 6-field line loaded as %r" % x2, bad)
        U.menu_key(s); U.tap(s, *U.MENU_TILE[6])
        r = U.rows(s)
        ok(U.screen(s) == "GROUP" and r[0] == "MENU > Transverters (1/3)" and r[3] == "Radio IF (kHz) 0 kHz" and r[4] == "Transverter RF (kHz) 0 kHz",
           "Transverters rows %r" % r[:6], bad)
        # Radio IF: the keyboard on the digits page with the current value
        U.tap(s, *U.list_row(2))
        r = U.rows(s)
        ok(U.screen(s) == "KBD" and r[0] == "KBD Transverters > Radio IF (kHz)" and r[1] == "0_" and r[3].replace(" ", "") == "1234567890." and "SHIFT" not in r[4] and "ABC" not in r[4],   # (20261222v94: the numeric keypad)
           "IF keyboard %s %r" % (U.screen(s), r[:5]), bad)
        kbd_num(s, "144000")
        ok(U.row(s, 1) == "144000_", "IF typed %r" % U.row(s, 1), bad)
        U.tap(s, *U.KBD_OK)
        ok(U.screen(s) == "GROUP" and U.row(s, 3) == "Radio IF (kHz) 144000 kHz" and xv(s, 0)["if_khz"] == 144000, "IF OK: %s %r" % (U.screen(s), U.rows(s)[:5]), bad)
        # Transverter RF; the LO derived
        U.tap(s, *U.list_row(3))
        ok(U.screen(s) == "KBD" and U.row(s, 1) == "0_", "RF keyboard %r" % U.rows(s)[:3], bad)
        kbd_num(s, "10368000"); U.tap(s, *U.KBD_OK)
        r = U.rows(s)
        ok(U.screen(s) == "GROUP" and r[4] == "Transverter RF (kHz) 10368000 kHz" and r[5] == "LO (kHz) 10224000 kHz (RF - IF)" and xv(s, 0)["rf_khz"] == 10368000,
           "RF OK: %s %r" % (U.screen(s), r[:6]), bad)
        # a letter: refused (digits only); CANCEL keeps the value
        U.tap(s, *U.list_row(3)); U.tap(s, *U.KBD_DEL); U.tap(s, *U.KBD_PAGE); U.tap(s, *U.KBD_SLOT[12])   # (20261222v94: no letters page, a blank key does nothing)
        ok(U.row(s, 3).replace(" ", "") == "1234567890." and U.row(s, 1) == "1036800_", "numeric keypad: keys %r text %r" % (U.row(s, 3), U.row(s, 1)), bad)
        U.tap(s, *U.KBD_CANCEL)
        ok(U.screen(s) == "GROUP" and xv(s, 0)["rf_khz"] == 10368000 and U.row(s, 4) == "Transverter RF (kHz) 10368000 kHz", "CANCEL: %r" % U.rows(s)[:5], bad)
        # RF = IF, RF above 300 GHz: refused, the keyboard stays
        U.tap(s, *U.list_row(3)); kbd_num(s, "144000"); U.tap(s, *U.KBD_OK)
        ok(U.screen(s) == "KBD" and "IF" in U.msg(s) and xv(s, 0)["rf_khz"] == 10368000, "RF = IF: %s msg %r" % (U.screen(s), U.msg(s)), bad)
        kbd_num(s, "400000000"); U.tap(s, *U.KBD_OK)
        ok(U.screen(s) == "KBD" and "300000000" in U.msg(s) and xv(s, 0)["rf_khz"] == 10368000, "RF 400 GHz: %s msg %r" % (U.screen(s), U.msg(s)), bad)
        U.tap(s, *U.KBD_CANCEL)
        # the profile screen: TX delay, LO error
        U.tap(s, *U.KEYS6[0]); U.tap(s, *U.KEYS6[4])
        ok(U.screen(s) == "XVTR", "XVTR: %s" % U.screen(s), bad)
        U.tap(s, *XROW["txd"])
        r = U.rows(s)
        ok(U.screen(s) == "KBD" and r[0] == "KBD Transverters > TX delay (ms)" and r[1] == "0_" and r[3].replace(" ", "") == "1234567890", "TX delay keypad %r" % r[:4], bad)   # (20261222v94: numeric keypad)
        kbd_num(s, "5"); U.tap(s, *U.KBD_OK)
        m = U.msg(s)
        ok(U.screen(s) == "KBD" and "TX delay: 0 (off) or 10..500 ms" in m and xv(s, 0)["txd"] == 0, "TX delay 5: %s msg %r" % (U.screen(s), m), bad)
        kbd_num(s, "501"); U.tap(s, *U.KBD_OK)
        ok(U.screen(s) == "KBD" and xv(s, 0)["txd"] == 0, "TX delay 501: %s" % U.screen(s), bad)
        kbd_num(s, "300"); U.tap(s, *U.KBD_OK)
        ok(U.screen(s) == "XVTR" and xv(s, 0)["txd"] == 300, "TX delay 300: %s %r" % (U.screen(s), xv(s, 0)), bad)
        U.tap(s, *XROW["err"])
        ok(U.screen(s) == "KBD" and U.row(s, 0) == "KBD Transverters > LO error (Hz)", "LO error keyboard %r" % U.rows(s)[:2], bad)
        kbd_num(s, "-150"); U.tap(s, *U.KBD_OK)
        ok(U.screen(s) == "XVTR" and xv(s, 0)["err"] == -150, "LO error -150: %r" % xv(s, 0), bad)
        s.run_for(MSG_GONE)
        golden(s, "xvtr_10g", bad, res)
        # leaving the menu commits the new format
        n0 = s.u32("eep_commit_runs")
        U.key(s, U.K_EXIT); U.key(s, U.K_EXIT); U.key(s, U.K_EXIT)
        for _ in range(40):
            if s.u32("eep_commit_runs") != n0: break
            s.run_for(0.1)
        kv, kv2 = store_get(s, "xvtr1"), store_get(s, "xvtr2")
        ok(kv == "xvtr1=v2,XVTR1,144000,10368000,-150,300,0", "stored xvtr1 %r" % kv, bad)
        ok(kv2 == "xvtr2=v2,OLD,144000,1296000,-150,0,500", "stored xvtr2 (rewritten in the new format) %r" % kv2, bad)
        ok(s.u32("gfx_flips") > 0, "no LCD_FLIP at all", bad)       # (U.sane does not know the EEPROM pair model: TS.end checks it, faults included)
        s.pair = box["pair"]; TS.end(s, bad)
    finally:
        rig.FWM, rig.BUILD = fwm0, b0
    return dict(passed=not bad, bad=bad, goldens=res, xvtr1=kv, xvtr2=kv2)


@test
def t_wfall_perf():
    """20261219 (owner: the waterfall not smooth, blocky; docs/WATERFALL.md): the scope's motion on a LIVE band (wfall_rig.py: noise,
    keyed CW, a drifting carrier, FT8-like tones - every frame different), sampled every 5 ms of emulated time over 3 s:
    home screen B - 3D surfaces >= 9 a second (before: 4.7, 200..256 ms apart), history lines 9..11 a second (before: 96..155 ms
    apart): counted in DSP frames (independent of the main loop's pass timing and of the code layout) a line exactly every 2nd frame, a
    surface begun every 2nd frame (at most one other step, none over 4), no interval over 210 ms (one frame lost on the link + a pass); SCOPE 2D - frames
    drawn >= 18 a second (before 15: the spectrum took 25 ms), waterfall rows painted = lines pushed, 9..11 a second, as steady (before
    7.3 a second, 130..137 ms); every application pass under 40 ms; the fast 3D path (rad_3d_fast: a surface every frame when one costs
    under rad_3d_fast_us - on the radio; the emulator's 48 MIPS needs the threshold raised to run it, and its CPU is then full): >= 12
    surfaces a second, passes under 50 ms; back to 10 a second at the normal threshold;
    (20261219v14: the rates at least 8 a second and at least 0.45 x the frames taken - the emulator's main loop takes 17..20 frames a
    second, the radio's 20; the cadence itself is the frame-step check)
    20261219v11 (owner: segments in depth): the home B surface continuous in depth - under 3 % of the vertical pixel neighbours jump
    by more than 40 in luminance (v50: 5.7 %), the longest pass under 20 ms; at 192 rows (more strips, <= 6) >= 2.5 surfaces a second,
    passes under 30 ms, continuous too"""
    import wfall_rig as W
    s = W.session(settle=8.0); bad = []; res = {}
    # (the 6 s / 2-off windows of v54 were a stopgap: the cadence is now checked in DSP frames, which does not move with the code layout)
    m = W.measure(s, 3.0); res["main"] = m
    ok(U.screen(s) == "MAIN", "screen %s" % U.screen(s), bad)
    def steady(x, slack):                                           # (the cadence counted in DSP frames: 2 frames a line / a surface at 20 frames
        fs = x["frames_steps"]; return sum(v for k, v in fs.items() if k != "2") <= slack and all(int(k) <= 4 for k in fs)   #  and 10 a second)
    ok(m["rad_3d_frames"]["per_s"] >= 8.0 and m["rad_3d_frames"]["per_s"] >= 0.45 * m["scope_records"]["per_s"] and steady(m["rad_3d_starts"], 1) and m["rad_3d_frames"]["dt_ms_max"] <= 210, "home B: 3D surfaces %r starts %r" % (m["rad_3d_frames"], m["rad_3d_starts"]), bad)
    ok(8.0 <= m["rad_hist_lines"]["per_s"] <= 11.0 and m["rad_hist_lines"]["per_s"] >= 0.45 * m["scope_records"]["per_s"] and steady(m["rad_hist_lines"], 0) and m["rad_hist_lines"]["dt_ms_max"] <= 210, "home B: history lines %r" % m["rad_hist_lines"], bad)
    ok(m["pass_us_max"] < 40000, "home B: longest pass %d us" % m["pass_us_max"], bad)
    ds = W.depth_steps(U.grab(s), U.MAIN_SCOPE); res["main"]["depth_steps"] = ds; res["main"]["surface_us"] = s.u32("rad_3d_us")
    ok(ds < 0.03, "home B: the 3D surface not continuous in depth: %.4f of the vertical neighbours jump (v50 with rows as strips: 0.057)" % ds, bad)
    ok(m["pass_us_max"] < 20000, "home B: longest pass %d us (target < 20 ms a strip)" % m["pass_us_max"], bad)
    # 20261219v11: 192 rows (the densest MENU choice): more strips (<= 6), every pass still short, the surface still continuous
    s.m.uc.mem_write(s.syms["rad_3d_rows"], struct.pack("<i", 192)); s.run_for(21.0)
    m = W.measure(s, 3.0); res["main_192"] = m
    ds = W.depth_steps(U.grab(s), U.MAIN_SCOPE); m["depth_steps"] = ds; m["surface_us"] = s.u32("rad_3d_us")
    ok(m["rad_3d_frames"]["per_s"] >= 2.5 and m["pass_us_max"] < 30000 and ds < 0.03,
       "home B 192 rows: surfaces %r longest pass %d us depth steps %.4f" % (m["rad_3d_frames"], m["pass_us_max"], ds), bad)
    s.m.uc.mem_write(s.syms["rad_3d_rows"], struct.pack("<i", 64)); s.run_for(2.0)
    s.m.uc.mem_write(s.syms["rad_3d_fast_us"], struct.pack("<I", 60000)); s.run_for(1.0)
    m = W.measure(s, 2.0); res["main_fast"] = m
    ok(s.u32("rad_3d_fast") == 1 and m["rad_3d_frames"]["per_s"] >= 12.0 and m["pass_us_max"] < 50000,
       "home B fast path: fast %d surfaces %r pass %d us" % (s.u32("rad_3d_fast"), m["rad_3d_frames"], m["pass_us_max"]), bad)
    s.m.uc.mem_write(s.syms["rad_3d_fast_us"], struct.pack("<I", 8000)); s.run_for(1.0)
    ok(s.u32("rad_3d_fast") == 0, "fast path not left at the normal threshold (surface %d us)" % s.u32("rad_3d_us"), bad)
    U.key(s, U.K_MSCOPE); s.run_for(10.0)
    m = W.measure(s, 3.0); res["scope2d"] = m
    ok(U.screen(s) == "SCOPE" and s.u32("rad_scope3d") == 0, "SCOPE 2D: %s 3d %d" % (U.screen(s), s.u32("rad_scope3d")), bad)
    ok(m["rad_scope_drawn"]["per_s"] >= 18.0, "SCOPE 2D: frames drawn %r" % m["rad_scope_drawn"], bad)
    # (20261219 integration: rows painted and lines pushed are counted in the same 3 s window - one line pushed just before the window
    #  and painted inside it counts once more on one side: equal within one count at each end of the window, 2 / 3 s; v52 gave 30 rows / 29 lines, v11 28 / 29 - a
    #  line pushed on a frame not drawn is painted on the next drawn one. That no row is lost is the frame-step check: a row every 2nd frame)
    ok(abs(m["rad_wf_rows"]["per_s"] - m["rad_hist_lines"]["per_s"]) <= 0.67 and 9.0 <= m["rad_wf_rows"]["per_s"] <= 11.0 and steady(m["rad_wf_rows"], 1) and steady(m["rad_hist_lines"], 0) and m["rad_wf_rows"]["dt_ms_max"] <= 210,
       "SCOPE 2D: rows %r lines %r" % (m["rad_wf_rows"], m["rad_hist_lines"]), bad)
    ok(m["pass_us_max"] < 40000, "SCOPE 2D: longest pass %d us" % m["pass_us_max"], bad)
    U.key(s, U.K_EXIT)                                              # (v97: M.SCOPE on SCOPE = METER)
    U.sane(s, bad)
    for k in res: res[k] = {n: v for n, v in res[k].items() if n in ("pass_us_max", "prof_us_max", "rad_3d_frames", "rad_wf_rows", "rad_hist_lines", "rad_scope_drawn", "rad_3d_starts", "depth_steps", "surface_us", "surface_us_max")}
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_pmr():
    """20261218: the PMR446 screen (PMR.LAY, app/pmr.c, docs/PMR.md) from the MODE sheet's PMR tile: channel 3 with CTCSS 11 (97.4 Hz), the
    RX / TSQL state, the S-meter, the receive-only note (golden pmr; the message line masked: it changes with the time)"""
    s = U.session(settle=4.0); bad = []; res = {}; t0 = s.m.t()
    U.tap(s, *U.MAIN_MODE); U.tap(s, *U.MODE_TILE[12], after=0.8)
    ok(U.screen(s) == "PMR", "PMR tile: %s" % U.screen(s), bad)
    U.dial(s, 2, after=0.5)
    for _ in range(11): U.tap(s, *U.PMR_KEY[4], after=0.15)
    s.run_for(MSG_GONE)
    ok(U.row(s, 0) == "PMR CH 3 446.03125 MHz" and U.row(s, 1) == "CTCSS 11 (97.4 Hz)", "PMR rows %r %r" % (U.row(s, 0), U.row(s, 1)), bad)
    golden(s, "pmr", bad, res, mask=((8, 178, 464, 18),))
    U.key(s, U.K_EXIT)
    ok(U.screen(s) == "MAIN", "EXIT: %s" % U.screen(s), bad)
    common(s, bad)
    return dict(passed=not bad, bad=bad, goldens=res, emu_s=round(s.m.t() - t0, 1))




def arc_trace(g, wr):
    """issue #9: the needle face's arc traced from right of its centre leftwards along its top edge in the picture g (wr = the widget's
    x, y, w, h): {x: y of the arc's top pixel}; the trace stops at the first column without the arc's continuation (a gap or its end)"""
    x0, y0, w, h = wr; px = g[2]
    bg = px[y0 + h - 2][x0 + 2]                                       # (the face's background: the bottom left corner, below the arc's end)
    xs = x0 + w // 2 + 30; y = next((y for y in range(y0, y0 + h) if px[y][xs] != bg), None)
    tr = {}
    if y is None: return tr, bg
    tr[xs] = y
    for x in range(xs - 1, x0 - 1, -1):
        y = next((yy for yy in range(max(y0, y - 1), min(y0 + h, y + 4)) if px[yy][x] != bg), None)
        if y is None: break
        tr[x] = y
    return tr, bg


def label_vs_arc(s, wr, what, bad, res, fits=1):
    """issue #9: the meter's value label on a needle face (ANALOG; any "meter" widget in NEEDLE style) never covers the arc: the arc is
    unbroken from right of its centre to its left end (the label's box used to blank it between S3 and S5), every column of the label's box
    (rad_ml_box: x, y, w, h, the text's width, its font) lies above the arc with a clear row and holds the label's ink; on a face with room
    (fits=1: ANALOG's 98 px) the text keeps the label font (F_LABEL = 1) and fits its box (not clipped)"""
    g = U.grab(s); tr, bg = arc_trace(g, wr)
    end = min(tr) if tr else None
    r = dict(text=U.row(s, 7).split("|")[0], arc_end=end)
    ok(end is not None and end <= wr[0] + 24, "%s: the arc is broken at x %s (traced from x %d to %s; label %r)" % (what, None if end is None else end - 1, wr[0] + wr[2] // 2 + 30, end, r["text"]), bad)
    if "rad_ml_box" in s.syms:
        bx, by, bw, bh, tw, f = (U.i32(s, "rad_ml_box", 4 * k) for k in range(6)); r["box"] = (bx, by, bw, bh, tw, f)
        hit = [x for x in range(bx, bx + bw) if x in tr and tr[x] <= by + bh]
        ok(not hit, "%s: the label box %s reaches the arc at x %s" % (what, (bx, by, bw, bh), hit[:3]), bad)
        if fits: ok(0 < tw <= bw - 2 and f == 1, "%s: label %r %d px wide (font %d) in a %d px box (clipped / not the label font)" % (what, r["text"], tw, f, bw), bad)
        ink = sum(1 for y in range(by, by + bh) for x in range(bx, bx + bw) if g[2][y][x] != bg)
        ok(ink > 20, "%s: label %r: %d pixels of ink in its box" % (what, r["text"], ink), bad)
    else: bad.append("%s: no rad_ml_box (the value label's box) in the image" % what)
    res[what] = r


SM_LEVELS = (("S1", -138.0), ("S3", -126.0), ("S4", -120.0), ("S5", -114.0), ("S9", -85.0), ("S9+40", -44.0), ("S9+74", -10.0), ("S9+95", 11.0))
@test
def t_smeter_label():
    """issue #9 (owner: "s-meter text is partially covering s-meter"): the value label of the NEEDLE meter (ANALOG home screen; PMR's meter
    in the NEEDLE style) at S1 / S3 / S4 / S5 / S9 / S9+40 / S9+74 / S9+95, in S units and in dBm (the longest label, "-104 dBm"), DAY and
    NIGHT: the label never covers the arc, its ticks or its numbers (label_vs_arc)"""
    s = U.session(settle=4.0); bad = []; res = {}; t0 = s.m.t()
    st = list(s.board.rxm.stations)
    go_home_screen(s, 1)
    if U.screen(s) != "ANALOG": U.key(s, U.K_EXIT)                 # (the known back-stack issue of t_home)
    s.run_for(MSG_GONE)
    ok(U.screen(s) == "ANALOG", "ANALOG: %s" % U.screen(s), bad)
    for th in (0, 1):
        if th: U.menu_key(s); U.tap(s, *U.KEYS6[2]); U.tap(s, *U.KEYS6[0]); s.run_for(MSG_GONE)
        for dbm in (0, 1):
            w32(s, "rad_dbm", dbm); s.m.call("rad_ui_fresh")
            for name, lv in SM_LEVELS:
                if th and name not in ("S3", "S5", "S9+95"): continue
                s.board.rxm.stations = [(7075000, lv)] + st[1:]; s.run_for(3.0)
                label_vs_arc(s, (8, 78, 290, 98), "ANALOG %s%s%s" % (name, " dBm" if dbm else "", " NIGHT" if th else ""), bad, res)
    U.menu_key(s); U.tap(s, *U.KEYS6[2]); U.tap(s, *U.KEYS6[2]); U.tap(s, *U.KEYS6[2]); U.tap(s, *U.KEYS6[0])   # NIGHT -> DAY
    ok(s.u32("rad_theme") == 0, "theme back to DAY: %d" % s.u32("rad_theme"), bad)
    s.board.rxm.stations = st; w32(s, "rad_dbm", 0)
    # PMR's "meter" widget (348 x 40) in the NEEDLE style (MENU > Meters > Style)
    go_home_screen(s, 0)
    if U.screen(s) != "MAIN": U.key(s, U.K_EXIT)
    U.tap(s, *U.MAIN_MODE); U.tap(s, *U.MODE_TILE[12], after=0.8)
    ok(U.screen(s) == "PMR", "PMR tile: %s" % U.screen(s), bad)
    w32(s, "rad_meter_style", 1); s.m.call("rad_view_meter_reset"); s.m.call("rad_ui_fresh")
    for dbm in (0, 1):
        w32(s, "rad_dbm", dbm); s.m.call("rad_ui_fresh"); s.run_for(3.0)
        label_vs_arc(s, (124, 90, 348, 40), "PMR needle%s" % (" dBm" if dbm else ""), bad, res, fits=0)
    w32(s, "rad_meter_style", 0); w32(s, "rad_dbm", 0); s.m.call("rad_view_meter_reset"); s.m.call("rad_ui_fresh")
    U.key(s, U.K_EXIT)
    common(s, bad)
    return dict(passed=not bad, bad=bad, goldens=res, emu_s=round(s.m.t() - t0, 1))


@test
def t_motion():
    """20261220: the MOTION / LEVEL screen (ui/MOTION.LAY, app/motion.c) from MENU > Display > Motion / level screen: the KX123 model at a fixed
    attitude (X 0.17 g, Y -0.09 g): pitch +9.8 / roll -5.2 deg, the bubble off centre, the XYZ bars, the 5 s trace full and flat, STILL;
    goldens motion (DAY) and motion_amber (AMBER); the accelerometer runs only while the screen is shown (MENU: stand-by, back: running,
    BACK home: stand-by); the application's longest pass on the screen"""
    import math
    s = U.session(settle=4.0); bad = []; res = {}; t0 = s.m.t()
    kx = s.board.kx; kx.accel = [0.17, -math.sqrt(1 - 0.17 ** 2 - 0.09 ** 2), 0.09]      # (chip frame, 20261222v94: right 0.17, up 0.981, front -0.09)
    ok(s.u32("accel_state") == 0, "accelerometer running before the screen: %d" % s.u32("accel_state"), bad)
    s.m.uc.mem_write(s.syms["app_poll_us_max"], struct.pack("<I", 0)); s.run_for(3.0); res["home_us_max"] = s.u32("app_poll_us_max")   # (the home screen B with its 3D waterfall: the reference)
    U.open_menu_item(s, U.MENU_DISPLAY, U.ROW_MOTION)
    ok(U.screen(s) == "MOTION" and s.u32("accel_state") == 2, "MOTION: %s accel %d" % (U.screen(s), s.u32("accel_state")), bad)
    s.run_for(6.5)                                                  # (the trace: 5.1 s)
    r = U.rows(s)
    ok(r[0].startswith("MOTION 50 Hz +-2 g") and r[1] == "Pitch -5.2 Roll -9.8" and r[2] == "Right +0.170 Up +0.981 Front -0.090 g" and r[3] == "STILL", "rows %r" % r[:5], bad)
    s.m.uc.mem_write(s.syms["app_poll_us_max"], struct.pack("<I", 0)); s.run_for(3.0)
    res["app_us_max"] = s.u32("app_poll_us_max")
    ok(res["app_us_max"] < max(15000, res["home_us_max"] + 3000), "longest application pass on MOTION %d us (home B %d us)" % (res["app_us_max"], res["home_us_max"]), bad)
    golden(s, "motion", bad, res)
    U.menu_key(s)
    s.run_for(0.4)
    ok(U.screen(s) == "MENU" and s.u32("accel_state") == 0, "MENU: %s accel %d (stand-by expected)" % (U.screen(s), s.u32("accel_state")), bad)
    for _ in range(3): U.tap(s, *U.KEYS6[2])                         # DAY -> NIGHT -> PHOSPHOR -> AMBER
    U.tap(s, *U.KEYS6[0])
    ok(U.screen(s) == "MOTION" and s.u32("rad_theme") == 3 and s.u32("accel_state") == 2, "back: %s theme %d accel %d" % (U.screen(s), s.u32("rad_theme"), s.u32("accel_state")), bad)
    s.run_for(6.5)
    golden(s, "motion_amber", bad, res)
    U.menu_key(s); U.tap(s, *U.KEYS6[2]); U.tap(s, *U.KEYS6[0])     # AMBER -> DAY
    U.tap(s, *U.KEYS5[0], after=0.6)
    ok(U.screen(s) == "MAIN" and s.u32("accel_state") == 0 and not kx.reg[0x18] & 0x80, "BACK: %s accel %d CNTL1 %02x" % (U.screen(s), s.u32("accel_state"), kx.reg[0x18]), bad)
    common(s, bad)
    return dict(passed=not bad, bad=bad, goldens=res, emu_s=round(s.m.t() - t0, 1))


@test
def t_gps():
    """20261220: the GPS screen (ui/GPS.LAY, app/gnssview.c) from MENU > Display > GPS screen with the receiver off in MENU (gpson=0): the
    screen holds it on; the fixture emu/fw/fixtures/gnss_multi.nmea (GPS + SBAS + GLONASS + Galileo + BeiDou + QZSS): the sky plot by
    constellation (used = filled), the SNR bars, 3D fix 20 / 30, DOPs, position, JO81mc, altitude, speed / course; goldens gps (DAY) and
    gps_night (NIGHT) with the UTC row and the TTFF row masked; BACK: released, the receiver off again"""
    s = U.session(settle=4.0); bad = []; res = {}; t0 = s.m.t()
    s.board.gps.load_replay(U.FIXTURE_GNSS)
    s.m.uc.mem_write(s.syms["app_poll_us_max"], struct.pack("<I", 0)); s.run_for(3.0); res["home_us_max"] = s.u32("app_poll_us_max")   # (the home screen B with its 3D waterfall: the reference)
    U.open_menu_item(s, U.MENU_DISPLAY, U.ROW_GPS)
    ok(U.screen(s) == "GPS", "GPS: %s" % U.screen(s), bad)
    s.run_for(12.0)
    r = U.rows(s)
    ok(r[0] == "GPS 3D fix 20/30" and r[1] == "3D fix  used 20 / 30 in view" and r[2] == "HDOP 0.82 PDOP 1.41 VDOP 1.15", "rows 0-2 %r" % r[:3], bad)
    ok(r[3] == "51.10790 N  17.03850 E" and r[4] == "JO81mc  alt 121.4 m" and r[5] == "10.8 km/h  course 75.3", "rows 3-5 %r" % r[3:6], bad)
    ok(r[6].startswith("2026-12-20 10:15:") and r[6].endswith(" UTC") and r[7].startswith("TTFF "), "rows 6-7 %r" % r[6:8], bad)
    s.m.uc.mem_write(s.syms["app_poll_us_max"], struct.pack("<I", 0)); s.run_for(3.0)
    res["app_us_max"] = s.u32("app_poll_us_max")
    ok(res["app_us_max"] < max(15000, res["home_us_max"] + 3000), "longest application pass on GPS %d us (home B %d us)" % (res["app_us_max"], res["home_us_max"]), bad)
    s.m.uc.mem_write(s.syms["app_poll_us_max"], struct.pack("<I", 0))   # (a full redraw of the sky plot + SNR bars: USED on and off, as when the satellites change)
    U.tap(s, *U.KEYS5[2], after=0.6); U.tap(s, *U.KEYS5[2], after=0.6)
    res["redraw_us_max"] = s.u32("app_poll_us_max")
    ok(res["redraw_us_max"] < 40000, "longest application pass with the sky redrawn %d us (emulator; 40 ms = 5 ms on the radio)" % res["redraw_us_max"], bad)
    mask = ((212, 111, 260, 34),)                                   # (the UTC time row and TTFF row)
    golden(s, "gps", bad, res, mask=mask)
    U.menu_key(s); U.tap(s, *U.KEYS6[2]); U.tap(s, *U.KEYS6[0])     # NIGHT
    s.run_for(2.0)
    ok(U.screen(s) == "GPS" and s.u32("rad_theme") == 1, "NIGHT: %s %d" % (U.screen(s), s.u32("rad_theme")), bad)
    golden(s, "gps_night", bad, res, mask=mask)
    U.menu_key(s); U.tap(s, *U.KEYS6[2]); U.tap(s, *U.KEYS6[2]); U.tap(s, *U.KEYS6[2]); U.tap(s, *U.KEYS6[0])   # NIGHT -> DAY
    U.tap(s, *U.KEYS5[0], after=0.6); s.run_for(4.0)
    ok(U.screen(s) == "MAIN" and s.board.gpio.driven(11, 1) != 1, "BACK: %s GPSPWS %s" % (U.screen(s), s.board.gpio.driven(11, 1)), bad)
    common(s, bad)
    return dict(passed=not bad, bad=bad, goldens=res, emu_s=round(s.m.t() - t0, 1))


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
        print("%s fw-ui/%-16s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:2500]))
        sys.stdout.flush()
    print("TOTAL fw-ui: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
