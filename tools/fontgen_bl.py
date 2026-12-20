#!/usr/bin/env python3
"""fontgen_bl.py TTF OUT.h - the bootloader's screen fonts (bootloader 0.5; 0.7: two sizes): Nunito (SIL OFL 1.1, main/fonts/nunito/OFL.txt) rasterized
by tools/fontgen.py (same FreeType rasterization, same 4-bit alpha format as the product firmware's fonts), only two sizes so that
the image stays inside its RAM budget (main/bootloader/core/link.ld; emu/uimodel/test_display.py `budget`):

    label  14 px  wght 650  ASCII        status lines, hints, the dialog text
    big    19 px  wght 700  ASCII        menu buttons, the firmware line

The output is committed (main/bootloader/core/bl_fonts.h), so the bootloader build needs no font step and the build id covers the glyphs.
Regenerate after a change here (Docker only, the fonttool image of tools/fonttool/Dockerfile):

    docker run --rm --user "$(id -u):$(id -g)" -v "$PWD:/work" -w /work o705-fonttool:1 \\
        python3 tools/fontgen_bl.py main/fonts/nunito/Nunito-wght.ttf main/bootloader/core/bl_fonts.h

Both are exactly the product firmware's F_LABEL / F_BIG (tools/fontgen.py), so the info lines of the shared start screen look the same in
both stages (bootloader 0.7). The logo "open705" (48 px until 0.6) is no font any more: main/common/splash.h (tools/splashgen.py).
The table order is the bootloader's enum (svc.h BF_LABEL, BF_BIG)."""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fontgen
fontgen.FONTS = [
    ("label", 650, 14, fontgen.ASCII),
    ("big",   700, 19, fontgen.ASCII),
]
if __name__ == "__main__":
    fontgen.main()
