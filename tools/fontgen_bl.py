#!/usr/bin/env python3
"""fontgen_bl.py TTF OUT.h - the bootloader's screen fonts (bootloader 0.5): Nunito (SIL OFL 1.1, main/fonts/nunito/OFL.txt) rasterized
by tools/fontgen.py (same FreeType rasterization, same 4-bit alpha format as the product firmware's fonts), only three sizes so that
the image stays inside its RAM budget (main/bootloader/core/link.ld; emu/uimodel/test_display.py `budget`):

    label  14 px  wght 650  ASCII        URL, status lines, hints, the dialog text
    big    19 px  wght 750  ASCII        menu buttons, the firmware line
    title  48 px  wght 800  "open705"    the name on the boot screen

The output is committed (main/bootloader/core/bl_fonts.h), so the bootloader build needs no font step and the build id covers the glyphs.
Regenerate after a change here (Docker only, the fonttool image of tools/fonttool/Dockerfile):

    docker run --rm --user "$(id -u):$(id -g)" -v "$PWD:/work" -w /work o705-fonttool:1 \\
        python3 tools/fontgen_bl.py main/fonts/nunito/Nunito-wght.ttf main/bootloader/core/bl_fonts.h

The table order is the bootloader's enum (svc.h BF_LABEL, BF_BIG, BF_TITLE)."""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fontgen
fontgen.FONTS = [
    ("label", 650, 14, fontgen.ASCII),
    ("big",   750, 19, fontgen.ASCII),
    ("title", 800, 48, "open705"),
]
if __name__ == "__main__":
    fontgen.main()
