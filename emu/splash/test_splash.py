#!/usr/bin/env python3
"""The start screen shared by the bootloader and the product firmware (owner request 2026-12-20; main/common/splash.h, layout spec
tools/splashgen.py): from power-on through the bootloader into the firmware one picture until the receiver runs.

    scripts/dk.sh t-splash python3 -u emu/splash/test_splash.py [capture] [compare] [fonts]
    (after scripts/build.sh AND scripts/build_fw.sh; GOLDEN_UPDATE=1 writes emu/splash/golden/*.png anew)

  capture  runs emu/uimodel/test_display.py splash (bootloader boot screen in the real boot chain, golden bl_splash.png) and
           emu/fw/test_fw_boot.py splash (firmware splash at main loop + 0.5 s, golden fw_splash.png): out/splash/bl_splash.png,
           out/splash/fw_splash.png
  compare  the shared region (rows 0 .. SPLASH_REGION_H-1: logo, link, rule) of the two screenshots pixel-identical - nothing else
           allowed in it - and equal to main/common/splash_art.h; writes out/splash/compare.png (bootloader left, firmware right)
  fonts    the info lines use the same glyphs in both stages: bl_fonts.h label / big = the firmware's F_LABEL / F_BIG
           (build/fonts_fw/ui_fonts.h) for every ASCII character
  handover emu/splash/test_handover.py: the real bootloader chain into this firmware-main, sampled every frame period: the panel
           lit, the backlight never 0 and rows 0..149 unchanged from the bootloader's first lit frame to the firmware's splash
Exit code 0 = all pass."""
import os, re, subprocess, sys, time
HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
import splashlib as S


def t_capture():
    bad, out = [], []
    for cmd in (["emu/uimodel/test_display.py", "splash"], ["emu/fw/test_fw_boot.py", "splash"]):
        p = subprocess.run([sys.executable, "-u"] + cmd, cwd=ROOT, capture_output=True, text=True)
        lines = [l for l in p.stdout.splitlines() if l.startswith(("PASS", "FAIL"))]
        out += lines
        if p.returncode or not lines or not all(l.startswith("PASS") for l in lines):
            bad.append("%s: rc %d %s %s" % (" ".join(cmd), p.returncode, lines[-1:] or "", p.stderr[-400:]))
    return dict(passed=not bad, bad=bad, runs=[l[:200] for l in out])


def t_compare():
    a = S.art()
    paths = [os.path.join(S.OUT, n + ".png") for n in ("bl_splash", "fw_splash")]
    if not all(os.path.exists(p) for p in paths): return dict(passed=False, bad=["no %s (run `capture` first)" % [p for p in paths if not os.path.exists(p)]])
    (w, h, bl), (w2, h2, fw) = (S.read_png(p) for p in paths)
    bad = []
    if (w, h, w2, h2) != (a["W"], a["H"], a["W"], a["H"]): bad.append("sizes %s" % [(w, h), (w2, h2)])
    rh = a["REGION_H"]
    n = S.diff_count(bl, fw, 0, rh)
    if n: bad.append("shared region (rows 0..%d): %d pixels differ between the bootloader's and the firmware's screen" % (rh - 1, n))
    bad += S.check_region(bl, "bootloader") + S.check_region(fw, "firmware")
    info = S.diff_count(bl, fw, rh, h)                       # (the info area differs on purpose: each stage says what it is doing)
    gap = 16
    rows = [bl[y] + [(40, 40, 40)] * gap + fw[y] for y in range(h)]
    S.write_png(os.path.join(S.OUT, "compare.png"), 2 * w + gap, h, rows)
    return dict(passed=not bad, bad=bad, region_rows=rh, region_diff=n, info_area_diff=info, png="out/splash/compare.png")


def _glyphs(path, name):
    src = open(path).read()
    g = re.search(r"ufg_%s\[\d+\] = \{(.*?)\n\};" % name, src, re.S).group(1)
    b = bytes(int(v, 16) for v in re.findall(r"0x([0-9a-f]{2})", re.search(r"ufb_%s\[\d+\] = \{(.*?)\n\};" % name, src, re.S).group(1)))
    first = int(re.search(r'\{ "%s", (\d+), ' % name, src).group(1))
    gl = [tuple(int(v) for v in t) for t in re.findall(r"\{ (-?\d+), (-?\d+), (-?\d+), (-?\d+), (-?\d+), (-?\d+) \}", g)]
    return {first + i: (w, h, x, y, adv, b[off:off + (w * h + 1) // 2]) for i, (off, w, h, x, y, adv) in enumerate(gl)}


def t_fonts():
    blh, fwh = os.path.join(ROOT, "main", "bootloader", "core", "bl_fonts.h"), os.path.join(ROOT, "build", "fonts_fw", "ui_fonts.h")
    if not os.path.exists(fwh): return dict(passed=False, bad=["no build/fonts_fw/ui_fonts.h (scripts/build_fw.sh)"])
    bad = []
    for name in ("label", "big"):
        a, b = _glyphs(blh, name), _glyphs(fwh, name)
        diff = [chr(c) for c in range(32, 127) if a.get(c) != b.get(c)]
        if diff: bad.append("%s: %d ASCII glyphs differ between the bootloader and the firmware: %r" % (name, len(diff), "".join(diff[:20])))
    return dict(passed=not bad, bad=bad)


def t_handover():
    """bootloader 0.7 -> firmware-main with the screen lit all the way (emu/splash/test_handover.py, its own process: two rigs)"""
    p = subprocess.run([sys.executable, "-u", "emu/splash/test_handover.py"], cwd=ROOT, capture_output=True, text=True)
    lines = [l for l in p.stdout.splitlines() if l.startswith(("PASS", "FAIL"))]
    ok = p.returncode == 0 and lines and lines[-1].startswith("PASS")
    return dict(passed=bool(ok), run=(lines[-1] if lines else p.stderr[-600:])[:900])


TESTS = dict(capture=t_capture, compare=t_compare, fonts=t_fonts, handover=t_handover)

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
        print("%s splash/%-8s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, {k: v for k, v in res[n].items() if k != "passed"}))
        sys.stdout.flush()
    print("TOTAL splash: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
