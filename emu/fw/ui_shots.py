#!/usr/bin/env python3
"""Screenshots of every operator-UI screen of the product firmware (main/firmware/ui/*.LAY), for the UI consistency audit
(docs/UI_CONSISTENCY.md) and the owner's contact sheet. Not a test: it only navigates (touch / panel keys) and writes PNGs.

    scripts/dk.sh ui-shots python3 -u emu/fw/ui_shots.py out/ui_unify/after       (DAY, then the NIGHT copies of some screens)
    scripts/dk.sh ui-sheet python3 -u emu/fw/ui_shots.py --sheet out/ui_unify/after out/ui_unify/contact_after.png

Pictures: <dir>/<nn>_<screen>.png (the LCD front buffer, 480 x 272). --sheet tiles the PNGs of a directory into one picture
(4 columns, 2 px apart, each with its file name above it in a 5x7 font) - stdlib only, no PIL in the tools container."""
import os, sys
HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, HERE)


def shots(out):
    import uirig as U
    os.makedirs(out, exist_ok=True)
    n = [0]
    def shot(name, settle=0.6):
        s.run_for(settle)
        U.write_png(os.path.join(out, "%02d_%s.png" % (n[0], name)), *U.grab(s)); n[0] += 1
        print("shot", name, U.screen(s), flush=True)
    def home():
        for _ in range(4):
            if U.screen(s) == "MAIN" and not s.u32("rad_mpop"): return
            U.key(s, U.K_EXIT)
    s = U.session(settle=6.0)
    s.run_for(4.0)
    for night in (0, 1):
        sfx = "_night" if night else ""
        shot("main" + sfx, 5.3)
        U.knob_af(s, 1, after=0.4); shot("popup" + sfx, 0.0); s.run_for(2.0)
        U.key(s, U.K_MULTI, after=1.0); shot("mpop" + sfx, 0.0); U.key(s, U.K_EXIT)
        U.tap(s, *U.MAIN_BANDT); shot("band" + sfx); U.key(s, U.K_EXIT)
        U.tap(s, *U.MAIN_MODE); shot("mode" + sfx); U.key(s, U.K_EXIT)
        U.tap(s, *U.MAIN_FIL); shot("filter" + sfx); U.key(s, U.K_EXIT)
        U.key(s, U.K_MSCOPE); shot("scope" + sfx, 3.0); U.key(s, U.K_EXIT); home()
        U.key(s, U.K_MSCOPE); U.key(s, U.K_MSCOPE); shot("meter" + sfx, 3.0); U.key(s, U.K_EXIT); home()   # (20261222v95; v97: M.SCOPE MAIN -> SCOPE -> METER)
        U.key(s, U.K_FUNCTION); shot("func" + sfx); U.key(s, U.K_FUNCTION); home()
        U.key(s, U.K_QUICK); shot("quick" + sfx); U.key(s, U.K_QUICK); home()
        U.menu_key(s); shot("menu" + sfx)
        U.tap(s, *U.MENU_TILE[0]); shot("group" + sfx)
        U.tap(s, *U.list_row(1)); shot("choice" + sfx); U.tap(s, *U.CHOICE_CANCEL)
        U.tap(s, *U.KEYS6[0]); U.tap(s, *U.MENU_TILE[9]); U.tap(s, *U.list_row(2)); shot("edit" + sfx); U.tap(s, *U.EDIT_CANCEL)
        U.tap(s, *U.KEYS6[0]); U.tap(s, *U.MENU_TILE[11]); U.tap(s, *U.list_row(0)); U.tap(s, *U.list_row(1)); U.tap(s, *U.CHOICE_OK)
        U.tap(s, *U.list_row(2)); shot("kbd" + sfx); U.tap(s, *U.KBD_CANCEL)
        U.tap(s, *U.KEYS6[0]); U.tap(s, *U.KEYS6[4]); shot("xvtr" + sfx)
        home()
        U.long_tap(s, *U.MAIN_FREQ)
        for c in "14.074": U.tap(s, *U.FREQ_PAD[c], hold=0.12, after=0.25)
        shot("freq" + sfx); U.tap(s, *U.KEYS6[0]); home()
        U.key(s, U.K_MSCOPE, hold=1.0, after=1.0); shot("digi" + sfx, 5.3)
        U.tap(s, *U.DG_MODEKEY, after=0.5); shot("dgmode" + sfx)
        U.tap(s, *U.DG_TILE[5], after=0.8)
        U.long_tap(s, *U.DG_MODEKEY, after=0.6); shot("dgsub" + sfx)
        U.key(s, U.K_EXIT)
        U.tap(s, *U.DG_MODEKEY, after=0.5); U.tap(s, *U.DG_TILE[0], after=0.8)
        U.key(s, U.K_MSCOPE, hold=1.0, after=1.0); home()
        for which, name in ((1, "analog"), (2, "dual")):
            U.menu_key(s); U.tap(s, *U.MENU_TILE[0]); U.tap(s, *U.list_row(2))
            U.tap(s, *U.list_row(which)); U.tap(s, *U.CHOICE_OK); U.tap(s, *U.KEYS6[0]); U.tap(s, *U.KEYS6[0])
            if U.screen(s) != name.upper(): U.key(s, U.K_EXIT)
            shot(name + sfx, 5.3)
        U.menu_key(s); U.tap(s, *U.MENU_TILE[0]); U.tap(s, *U.list_row(2))
        U.tap(s, *U.list_row(0)); U.tap(s, *U.CHOICE_OK); U.tap(s, *U.KEYS6[0]); U.tap(s, *U.KEYS6[0])
        if U.screen(s) != "MAIN": U.key(s, U.K_EXIT)
        if not night:
            U.menu_key(s); U.tap(s, *U.KEYS6[2]); U.tap(s, *U.KEYS6[0]); home(); s.run_for(5.3)
    print("done", n[0], "pictures in", out)


# ---------------------------------------------------------------- the contact sheet (stdlib)
FONT = {}
def _font():
    # 5x7 glyphs for [a-z0-9_]: enough for the file names
    g = {
        "a": "01110 00001 01111 10001 01111", "b": "10000 10000 11110 10001 10001 10001 11110", "c": "01110 10000 10000 10001 01110",
        "d": "00001 00001 01111 10001 10001 10001 01111", "e": "01110 10001 11111 10000 01110", "f": "00110 01000 11100 01000 01000 01000 01000",
        "g": "01111 10001 01111 00001 01110", "h": "10000 10000 11110 10001 10001 10001 10001", "i": "00100 00000 01100 00100 00100 00100 01110",
        "j": "00010 00000 00110 00010 00010 10010 01100", "k": "10000 10010 10100 11000 10100 10010 10001", "l": "01100 00100 00100 00100 00100 00100 01110",
        "m": "11010 10101 10101 10101 10101", "n": "10110 11001 10001 10001 10001", "o": "01110 10001 10001 10001 01110",
        "p": "11110 10001 11110 10000 10000", "q": "01111 10001 01111 00001 00001", "r": "10110 11001 10000 10000 10000",
        "s": "01111 10000 01110 00001 11110", "t": "01000 01000 11100 01000 01000 01001 00110", "u": "10001 10001 10001 10011 01101",
        "v": "10001 10001 10001 01010 00100", "w": "10001 10001 10101 10101 01010", "x": "10001 01010 00100 01010 10001",
        "y": "10001 10001 01111 00001 01110", "z": "11111 00010 00100 01000 11111", "_": "00000 00000 00000 00000 00000 00000 11111",
        "0": "01110 10001 10011 10101 11001 10001 01110", "1": "00100 01100 00100 00100 00100 00100 01110", "2": "01110 10001 00001 00010 00100 01000 11111",
        "3": "11111 00010 00100 00010 00001 10001 01110", "4": "00010 00110 01010 10010 11111 00010 00010", "5": "11111 10000 11110 00001 00001 10001 01110",
        "6": "00110 01000 10000 11110 10001 10001 01110", "7": "11111 00001 00010 00100 01000 01000 01000", "8": "01110 10001 10001 01110 10001 10001 01110",
        "9": "01110 10001 10001 01111 00001 00010 01100",
    }
    for k, v in g.items():
        rows = v.split()
        rows = ["00000"] * (7 - len(rows)) + rows if len(rows) < 7 else rows
        FONT[k] = rows


def sheet(src, dst, cols=4):
    import uirig as U
    _font()
    files = sorted(f for f in os.listdir(src) if f.endswith(".png"))
    pics = [(f[:-4], U.read_png(os.path.join(src, f))) for f in files]
    W, H, gap, lab = 480, 272, 4, 12
    nrow = (len(pics) + cols - 1) // cols
    tw, th = cols * (W + gap) + gap, nrow * (H + lab + gap) + gap
    rows = [[(40, 40, 40)] * tw for _ in range(th)]
    for i, (name, (w, h, px)) in enumerate(pics):
        x0 = gap + (i % cols) * (W + gap); y0 = gap + (i // cols) * (H + lab + gap)
        cx = x0 + 2
        for ch in name.lower():
            gl = FONT.get(ch)
            if gl:
                for gy, line in enumerate(gl):
                    for gx, bit in enumerate(line):
                        if bit == "1": rows[y0 + 2 + gy][cx + gx] = (255, 255, 255)
            cx += 6
        for y in range(h):
            rows[y0 + lab + y][x0:x0 + w] = px[y]
    U.write_png(dst, tw, th, rows)
    print("sheet", dst, tw, th, len(pics), "pictures")


if __name__ == "__main__":
    if sys.argv[1] == "--sheet": sheet(sys.argv[2], sys.argv[3])
    else: shots(sys.argv[1])
