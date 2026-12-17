#!/usr/bin/env python3
"""Emulation tests of the screenshot command (main/diag/m_shot.c, tools/screenshot705.py, main/diag/SHOT.md).

    scripts/dk.sh test python3 emu/diag/test_m_shot.py [test ...]

The reference is the rig's own rendering of the frame buffer the modelled LCD controller scans out
(Board.framebuffer(): VDC5 graphics plane 2, RGB565 scaled x 255 / 31 and x 255 / 63 - the scaling of the QEMU
machine's VDC5 model). Every picture is decoded with the PC tool's own functions."""
import json, os, re, struct, sys, time, zlib
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, "..", "..", "tools"))
import rig, dsprig, m_audio_rig as ar
from rig import Session, ROOT
from svcemu import SDCard
import testlib
import screenshot705 as tool

OUT = os.path.join(ROOT, "out")
TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f


def ok(cond, what, bad):
    if not cond: bad.append(what)


def reference(s):
    """the picture as the rig renders it: (w, h, rows of bytes R G B)"""
    w, h, rows = s.board.framebuffer(s.m.mem)
    return w, h, [bytes(c for px in r for c in px) for r in rows]


def lines(t): return t.replace("\r", "").split("\n")


def summary(t):
    m = re.search(r"screenshot: (\d+) x (\d+) from (GR\d), frame buffer ([0-9a-f]{8}) RGB565 stride (\d+) -> (.+), BMP 24 bit (\d+) bytes, pixel data crc32 ([0-9a-f]{8})", t)
    return m and dict(w=int(m.group(1)), h=int(m.group(2)), plane=m.group(3), fb=int(m.group(4), 16), stride=int(m.group(5)), where=m.group(6), size=int(m.group(7)), crc=int(m.group(8), 16))


def check_picture(s, t, bad, what, before=None):
    """t = console text of `screenshot usb`; -> the BMP. before: the rig's rendering taken just before the command, for a
    page that redraws itself in the main loop (meters): every line must then be the line before or after the command."""
    try:
        bmp = tool.decode(lines(t)); w, h, rows = tool.bmp_pixels(bmp)
    except tool.ShotError as e:
        bad.append("%s: %s: %r" % (what, e, t[:200] + " ... " + t[-300:])); return None
    rw, rh, ref = reference(s)
    ok((w, h) == (rw, rh) == (480, 272), "%s: size %d x %d, rig %d x %d" % (what, w, h, rw, rh), bad)
    diff = sum(1 for i, (a, b) in enumerate(zip(rows, ref)) if a != b and (before is None or a != before[2][i]))
    ok(len(rows) == len(ref) and not diff, "%s: %d of %d lines differ from the rig's rendering" % (what, diff, h), bad)
    ok(len(set(ref)) > 4, "%s: the reference picture is (almost) blank - nothing proven" % what, bad)
    m = summary(t)
    ok(m and m["size"] == len(bmp) == 54 + 480 * 272 * 3 and m["crc"] == zlib.crc32(bmp[54:]) and m["plane"] == "GR2" and m["where"] == "USB console",
       "%s: summary line %s, file %d bytes, pixel crc %08x" % (what, m, len(bmp), zlib.crc32(bmp[54:])), bad)
    geo = s.board.vdc5.geometry()
    ok(m and m["fb"] == geo["fb"] and m["stride"] == geo["stride"], "%s: frame buffer %s, the controller has %08x stride %d" % (what, m, geo["fb"], geo["stride"]), bad)
    return bmp


@test
def t_usb():
    """screenshot usb: the decoded picture equals the rig's rendering pixel for pixel - boot page, a drawn test page, a page
    drawn behind the firmware's back; alias shot; printed length / CRC; nothing of the display changed"""
    s = Session(flags=3); bad = []; b = s.board
    n0 = len(b.vdc5.log)
    t = s.cmd("screenshot usb"); bmp1 = check_picture(s, t, bad, "boot page")
    ok("SHOT-BEGIN bmp 391734 480 272" in t and re.search(r"SHOT-END 391734 [0-9a-f]{8}", t), "frame lines: %r" % t[:120], bad)
    s.cmd("run lcd")                                        # the firmware draws its test pattern
    t = s.cmd("shot usb"); bmp2 = check_picture(s, t, bad, "after run lcd (alias shot)")
    ok(bmp1 and bmp2 and bmp1 != bmp2, "the picture did not change with the page", bad)
    # a pattern with every 5/6/5 level, written into the frame buffer the controller points at
    geo = b.vdc5.geometry()
    for y in range(272):
        s.m.uc.mem_write(geo["fb"] + y * geo["stride"], struct.pack("<480H", *[((x * 31 // 479) << 11 | (y * 63 // 271) << 5 | ((x + y) & 31)) for x in range(480)]))
    t = s.cmd("screenshot usb"); bmp3 = check_picture(s, t, bad, "colour ramp")
    if bmp3:
        w, h, rows = tool.bmp_pixels(bmp3)
        ok(rows[0][:3] == bytes((0, 0, 0)) and rows[271][479 * 3:] == bytes((255, 255, (750 & 31) * 255 // 31)), "corner pixels: %s %s" % (rows[0][:3].hex(), rows[271][479 * 3:].hex()), bad)
        png = tool.png(w, h, rows)
        ok(png[:8] == b"\x89PNG\r\n\x1a\n" and zlib.decompress(png[png.index(b"IDAT") + 4:-16]) == b"".join(b"\0" + r for r in rows), "PNG of the tool does not hold the picture", bad)
        open(os.path.join(OUT, "diag_shot.bmp"), "wb").write(bmp3); open(os.path.join(OUT, "diag_shot.png"), "wb").write(png)
    ok(len(b.vdc5.log) == n0, "LCD controller registers written by the screenshot: %s" % b.vdc5.log[n0:n0 + 4], bad)
    ok(b.picture_visible(), "picture gone: %s" % b.picture_state(), bad)
    t = s.cmd("screenshot a b"); ok("usage" in t, "two arguments: %r" % t, bad)
    # a console line of something else in the middle of the block is not part of the file; a Ctrl-C typed earlier does not stop it
    s.h.write(b"\x03"); s.run_for(0.05)
    t = s.cmd("screenshot usb"); ok("SHOT-END" in t and "Ctrl-C" not in t, "after an earlier Ctrl-C: %r" % t[-200:], bad)
    i = t.index("\n", t.index("SHOT-BEGIN") + 400) + 1
    try: ok(tool.decode(lines(t[:i] + "wlan: station 02:00:00:70:05:0a joined\r\n" + t[i:])) == tool.decode(lines(t)), "noise line changed the file", bad)
    except tool.ShotError as e: bad.append("noise line inside the block: %s" % e)
    t = s.cmd("help"); ok("screenshot" in t and "shot" in t, "help line", bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad)


@test
def t_info():
    """screenshot info: the scan-out configuration from the controller's registers (not from the firmware's variables):
    changed registers show up and the picture follows them; states without a usable plane are refused in words"""
    s = Session(flags=3); bad = []; b = s.board; V = b.vdc5
    geo = V.geometry()
    t = s.cmd("screenshot info")
    ok("VDC5 channel 0 clocked, panel clock on" in t, "clock line: %r" % t, bad)
    g2 = next((l for l in lines(t) if "GR2:" in l), "")
    ok("SHOWN" in g2 and "base %08x" % geo["fb"] in g2 and "format 0 RGB565" in g2 and "480 x 272" in g2 and "stride 960" in g2 and "display select 3" in g2, "GR2 line: %r" % g2, bad)
    ok(all(("%s: not shown" % n) in t for n in ("GR0", "GR1", "GR3")), "other planes: %r" % t, bad)
    ok("a screenshot reads GR2: 480 x 272 RGB565 at %08x, stride 960" % geo["fb"] in t, "last line: %r" % t[-200:], bad)
    # another frame buffer programmed behind the firmware's back: the command follows the register
    fb2 = 0x20940000
    for y in range(272): s.m.uc.mem_write(fb2 + y * 960, struct.pack("<480H", *[(0xF800 if (x // 16 + y // 16) & 1 else 0x07E0) for x in range(480)]))
    old = V.r[V.GR2_FLM2]; V.r[V.GR2_FLM2] = fb2
    t = s.cmd("screenshot info"); ok("base %08x" % fb2 in t, "info does not show the new base: %r" % t, bad)
    t = s.cmd("screenshot usb")
    try:
        w, h, rows = tool.bmp_pixels(tool.decode(lines(t)))
        ok(rows[0][:3] == bytes((0, 255, 0)) and rows[0][16 * 3:16 * 3 + 3] == bytes((255, 0, 0)) and "frame buffer %08x" % fb2 in t, "picture not from the programmed base: %s" % rows[0][:6].hex(), bad)
    except tool.ShotError as e: bad.append("other base: %s" % e)
    V.r[V.GR2_FLM2] = old
    # states that give no picture
    def refused(change, word, what):
        keep = dict(V.r); change()
        t = s.cmd("screenshot usb"); ok("FAILED" in t and word in t and "SHOT-BEGIN" not in t, "%s: %r" % (what, t), bad)
        V.r.clear(); V.r.update(keep)
    refused(lambda: V.r.__setitem__(V.GR2_AB1, V.r[V.GR2_AB1] & ~3), "no graphics plane is shown", "display select 0")
    refused(lambda: V.r.__setitem__(V.GR2_FLM_RD, 0), "no graphics plane is shown", "frame read off")
    refused(lambda: V.r.__setitem__(V.GR2_FLM6, V.r[V.GR2_FLM6] | 4 << 28), "not RGB565", "ARGB8888 plane")
    refused(lambda: V.r.__setitem__(V.GR2_FLM2, 0x18000000), "not in RAM", "base outside RAM")
    refused(lambda: V.r.__setitem__(V.GR2_FLM3, 100 << 16), "size / stride", "stride below 2 x width")
    t = s.cmd("screenshot usb"); ok("SHOT-END" in t, "after the registers were restored: %r" % t[-200:], bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, info=[l for l in lines(s.cmd("screenshot info")) if "screenshot:" in l])


@test
def t_file():
    """screenshot [<file>]: BMP on the card identical to the USB stream; automatic names SHOT0001, SHOT0002; a given
    name; printed CRC; no card -> refused in words, USB form still works"""
    s = Session(flags=3, card=SDCard(testlib.mk_sd({}, size_mb=64))); bad = []
    t = s.cmd("screenshot usb"); usb = check_picture(s, t, bad, "usb")
    t = s.cmd("screenshot"); m = summary(t)
    f1 = testlib.sd_read(s.card.img, "OPEN705/SHOT0001.BMP")
    ok(m and m["where"] == "\\OPEN705\\SHOT0001.BMP" and f1 is not None and f1 == usb, "first file: %r, %s bytes" % (t, f1 and len(f1)), bad)
    ok(m and f1 and m["crc"] == zlib.crc32(f1[54:]) and m["size"] == len(f1), "printed size / CRC of the file: %s" % m, bad)
    t = s.cmd("shot"); m = summary(t)
    f2 = testlib.sd_read(s.card.img, "OPEN705/SHOT0002.BMP")
    ok(m and m["where"] == "\\OPEN705\\SHOT0002.BMP" and f2 == usb, "second file: %r" % t, bad)
    t = s.cmd("screenshot PAGE.BMP"); ok(testlib.sd_read(s.card.img, "OPEN705/PAGE.BMP") == usb and "\\OPEN705\\PAGE.BMP" in t, "named file: %r" % t, bad)
    t = s.cmd("screenshot \\DIAG\\X.BMP"); ok(testlib.sd_read(s.card.img, "DIAG/X.BMP") == usb, "path with a directory: %r" % t, bad)
    if f1:
        w, h, rows = tool.bmp_pixels(f1); ok((w, h, rows) == reference(s), "file differs from the rig's rendering", bad)
    bad += s.problems()
    s = Session(flags=3, card=None)
    t = s.cmd("screenshot"); ok("FAILED" in t and "no card" in t and "screenshot usb" in t, "no card: %r" % t, bad)
    t = s.cmd("screenshot usb"); check_picture(s, t, bad, "usb without a card")
    bad += s.problems()
    return dict(passed=not bad, bad=bad)


@test
def t_audio():
    """with the receiver's audio session running (LCD page AUDIO, switched rails on): screenshot usb delivers the page
    and the DMA stream loses nothing; the file form is refused (no SD transfer while the rails are on)"""
    s = Session(flags=3, setup=dsprig.setup, card=SDCard(testlib.mk_sd({}, size_mb=64))); bad = []; b = s.board
    b.audio.rx_source = ar.tone(1000, 0.25, 440, 0.05)
    t = s.cmd("audio on"); s.run_for(1.5)
    ok(s.u32("aud_pg_active") == 1 and b.pwrs_on, "audio page not running: %r" % t, bad)
    x0, st0, rx0 = s.u32("aud_xruns"), s.u32("aud_stalls"), s.u32("aud_rx_halves")
    before = reference(s)
    t = s.cmd("screenshot usb"); check_picture(s, t, bad, "audio page", before)
    ok(before[2] != reference(Session(flags=3))[2], "the AUDIO page is not on the screen", bad)
    ok(s.u32("aud_xruns") == x0 and s.u32("aud_stalls") == st0 and s.u32("aud_rx_halves") > rx0,
       "audio stream disturbed: missed %d -> %d, stalls %d -> %d, sets %d -> %d" % (x0, s.u32("aud_xruns"), st0, s.u32("aud_stalls"), rx0, s.u32("aud_rx_halves")), bad)
    ok(s.u32("aud_pg_active") == 1 and b.pwrs_on, "session ended by the screenshot", bad)
    t = s.cmd("screenshot"); ok("FAILED" in t and "switched rails are on" in t and "screenshot usb" in t and testlib.sd_read(s.card.img, "OPEN705/SHOT0001.BMP") is None, "file form with the rails on: %r" % t, bad)
    t = s.cmd("audio status"); ok("session open" in t and ", 0 missed, 0 stalls" in t, "audio status: %r" % t, bad)
    s.cmd("audio off")
    bad += s.problems(); bad += dsprig.idle_problems(s); bad += ar.idle_problems(s)
    return dict(passed=not bad, bad=bad)


@test
def t_tool():
    """tools/screenshot705.py end to end over TCP (as against the QEMU machine's console relay): a relay that passes the
    command to the emulated radio; a damaged first answer is detected by the CRC and the command repeated; .bmp and .png"""
    import socket, threading, subprocess
    s = Session(flags=3); bad = []
    srv = socket.socket(); srv.bind(("127.0.0.1", 0)); srv.listen(1); port = srv.getsockname()[1]
    seen = []
    def relay():
        c, _ = srv.accept(); buf = b""
        while True:
            try: d = c.recv(4096)
            except OSError: break
            if not d: break
            buf += d
            while b"\r" in buf:
                line, buf = buf.split(b"\r", 1)
                t = s.cmd(line.decode()); seen.append(line.decode())
                if seen.count("screenshot usb") == 1 and line == b"screenshot usb":      # first answer: one character lost on the way
                    i = t.index("\n", t.index("SHOT-BEGIN")) + 40; t = t[:i] + t[i + 1:]
                c.sendall(t.encode("latin1") + b"\r\ndiag> ")
        c.close()
    th = threading.Thread(target=relay, daemon=True); th.start()
    out = os.path.join(OUT, "diag_shot_tool")
    for f in (out + ".bmp", out + ".png"):
        if os.path.exists(f): os.remove(f)
    old = sys.argv; sys.argv = ["screenshot705.py", "-p", "127.0.0.1:%d" % port, "-o", out, "--info"]
    import io, contextlib
    txt = io.StringIO()
    try:
        with contextlib.redirect_stdout(txt): rc = tool.main()
    finally: sys.argv = old
    txt = txt.getvalue()
    ok(rc == 0 and "attempt 1:" in txt and seen == ["screenshot info", "screenshot usb", "screenshot usb"], "tool run: rc %s, commands %s, output %r" % (rc, seen, txt[-500:]), bad)
    ok("GR2: SHOWN" in txt, "--info output: %r" % txt[:300], bad)
    try:
        bmp = open(out + ".bmp", "rb").read(); w, h, rows = tool.bmp_pixels(bmp)
        ok((w, h, rows) == reference(s), "the tool's .bmp differs from the rig's rendering", bad)
        png = open(out + ".png", "rb").read()
        ok(zlib.decompress(png[png.index(b"IDAT") + 4:-16]) == b"".join(b"\0" + r for r in rows) and struct.unpack(">II", png[16:24]) == (480, 272), "the tool's .png differs", bad)
    except Exception as e: bad.append("files of the tool: %s" % e)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, tool_output=txt.splitlines()[-2:])


if __name__ == "__main__":
    names = sys.argv[1:] or list(TESTS)
    res = {}
    os.makedirs(OUT, exist_ok=True)
    for n in names:
        t0 = time.time()
        try: res[n] = TESTS[n]()
        except Exception as e:
            import traceback
            res[n] = dict(passed=False, error="%s: %s" % (type(e).__name__, e), tb=traceback.format_exc().splitlines()[-6:])
        res[n]["secs"] = round(time.time() - t0, 1)
        print("%s m_shot/%-10s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:1500]))
        sys.stdout.flush()
    print("TOTAL m_shot: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
