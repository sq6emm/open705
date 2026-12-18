#!/usr/bin/env python3
"""fontgen_fw.py TTF OUT.h - the product's UI fonts (M1.5 / v08 / v09): exactly tools/fontgen.py's seven fonts (same order, same
rasterization) plus "big_b", the list font (big, 19 px) in a bold weight (wght 800) for the current value of a choice list, and, in
every text font, code 0x7F = U+2264 "less than or equal" (the S-meter at or below its floor: "\\x7f" in C strings). Kept apart from
tools/fontgen.py so that diag's font header (build/fonts/ui_fonts.h) stays byte-identical; output build/fonts_fw/."""
import os, sys
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "tools"))
import fontgen
LE = "\x7f"
fontgen.FONTS = [(n, w, s, c + LE if c == fontgen.ASCII else c) for n, w, s, c in fontgen.FONTS] + [("big_b", 800, 19, fontgen.ASCII + LE)]
# 20261218 (home screen B, docs/ui_proposal/README.md "Frequency"): the frequency in groups of three at 1 Hz - digits 52 px below 1 GHz,
# 44 px from 1 GHz (weight 700), the Hz group 34 / 28 px (weight 600). Indices 8..11 (ui.h UF_D52 .. UF_H28)
_FD = " .0123456789"
fontgen.FONTS += [("dig_52", 700, 52, _FD), ("dig_44", 700, 44, _FD), ("hz_34", 600, 34, _FD), ("hz_28", 600, 28, _FD)]
# 20261218 (UI consistency, docs/UI_CONSISTENCY.md): "label_b", the label size (14 px) in the bold weight - the caption of a key / tile
# whose text does not fit the 19 px bold, and the MENU tile names: every caption is bold, as the home screen's chips. Index 12 (ui.h UF_LB)
fontgen.FONTS += [("label_b", 800, 14, fontgen.ASCII + LE)]
_raster = fontgen.raster
fontgen.raster = lambda f, ch, tab_w=None: _raster(f, "≤" if ch == LE else ch, tab_w)
if __name__ == "__main__":
    fontgen.main()
