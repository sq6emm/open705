#!/usr/bin/env python3
"""Waterfall measurements and pictures for docs/WATERFALL.md (not a suite; the suite's check is test_fw_ui.py t_wfall_perf).

    scripts/dk.sh wf-probe python3 -u emu/fw/wfall_probe.py <tag> [screens]      tag: before / after; screens: main scope2d scope3d dual

On the live-band rig (wfall_rig.py): per screen the numbers (rows / 3D frames a second and their intervals, the longest application
pass, the scope drawing time) -> out/waterfall/<tag>.json, the whole panel -> out/waterfall/<tag>_<screen>.png, a GIF of the scope
area (3 s at 20 captures a second) -> out/waterfall/<tag>_<screen>.gif and a strip of 6 captures 0.25 s apart ->
out/waterfall/<tag>_<screen>_strip.png."""
import json, os, struct, sys
HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
import uirig as U
import wfall_rig as W
from test_fw_ui import go_home_screen

OUT = os.path.join(ROOT, "out", "waterfall")
BOX = dict(main=(0, 128, 480, 130), scope2d=(0, 80, 480, 142), scope3d=(0, 80, 480, 142), dual=(0, 158, 480, 64))


def shots(s, tag, name, res):
    res[name] = W.measure(s, 3.0)
    print(name, json.dumps(res[name]), flush=True)
    U.write_png(os.path.join(OUT, "%s_%s.png" % (tag, name)), *U.grab(s))
    for i, f in enumerate(W.strip(s, 60, 0.05, BOX[name])): U.write_png(os.path.join(OUT, "frames", "%s_%s_%03d.png" % (tag, name, i)), *f)
    U.write_png(os.path.join(OUT, "%s_%s_strip.png" % (tag, name)), *W.stack(W.strip(s, 6, 0.25, BOX[name])))


ZOOM = dict(main=(150, 150, 160, 90), scope2d=(150, 100, 160, 110), scope3d=(150, 90, 160, 110), dual=(150, 160, 160, 60))


def compare(ta="before", tb="after"):
    """out/waterfall/compare_<screen>.png (before | after, the whole panel) and zoom_<screen>.png (a part of the scope 4 x, pixel for
    pixel: before above, after below)"""
    for name, (x, y, w, h) in ZOOM.items():
        p = [os.path.join(OUT, "%s_%s.png" % (t, name)) for t in (ta, tb)]
        if not all(os.path.exists(q) for q in p): continue
        a, b = U.read_png(p[0]), U.read_png(p[1])
        U.write_png(os.path.join(OUT, "compare_%s%s.png" % ("" if (ta, tb) == ("before", "after") else ta + "_" + tb + "_", name)), *W.side(a, b))
        z = []
        for img in (a, b):
            cw, ch, rows = W.crop(img, (x, y, w, h))
            z.append((cw * 4, ch * 4, [[px for px in r for _ in range(4)] for r in rows for _ in range(4)]))
        U.write_png(os.path.join(OUT, "zoom_%s%s.png" % ("" if (ta, tb) == ("before", "after") else ta + "_" + tb + "_", name)), *W.stack(z, gap=6))
    print("written compare_*.png, zoom_*.png")


def main():
    if sys.argv[1] == "compare": return compare(*sys.argv[2:4])
    tag = sys.argv[1]; want = sys.argv[2:] or ["main", "scope2d", "scope3d", "dual"]
    res = {}; os.makedirs(OUT, exist_ok=True)
    s = W.session(settle=1.0)
    if os.environ.get("WF_ROWS"): s.m.uc.mem_write(s.syms["rad_3d_rows"], struct.pack("<i", int(os.environ["WF_ROWS"])))
    s.run_for(7.0 + int(os.environ.get("WF_ROWS", "64")) / 10.0)
    res["defaults"] = dict(scope_rate=s.u32("rad_scope_rate"), wf_speed=s.u32("rad_wf_speed"), speed3d=s.u32("rad_3d_speed"),
                           rows3d=s.u32("rad_3d_rows"), smooth=s.u32("rad_scope_smooth"), range=s.u32("rad_scope_range"))
    if "main" in want: shots(s, tag, "main", res)
    if "scope2d" in want or "scope3d" in want:
        U.key(s, U.K_MSCOPE); s.run_for(10.0)
        if "scope2d" in want: shots(s, tag, "scope2d", res)
        if "scope3d" in want:
            U.tap(s, *U.SCOPE_VIEW); s.run_for(8.0)            # (20261222v95: the 2D / 3D chip)
            shots(s, tag, "scope3d", res)
            U.tap(s, *U.SCOPE_VIEW)
        U.key(s, U.K_MSCOPE)
    if "dual" in want:
        go_home_screen(s, 2)
        if U.screen(s) != "DUAL": U.key(s, U.K_EXIT)
        s.run_for(8.0)
        shots(s, tag, "dual", res)
    p = os.path.join(OUT, tag + ".json")
    old = json.load(open(p)) if os.path.exists(p) else {}
    old.update(res)
    json.dump(old, open(p, "w"), indent=1)
    print("written", p)


if __name__ == "__main__":
    main()
