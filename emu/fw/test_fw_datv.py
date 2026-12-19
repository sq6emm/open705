#!/usr/bin/env python3
"""Emulation tests of the DATV picture player of the product firmware (main/firmware/rtcore/vplay.c, the video module main/h264,
the TS demultiplexer main/datv/ts.c; docs/DATV_VIDEO.md): group `fw`, suite `fw-datv`.

    scripts/dk.sh test python3 emu/fw/test_fw_datv.py [test ...]

The rig runs the image at CYC_PER_INSN = 2 (192 MIPS: the project's convention for the radio's Cortex-A9, as fw-digi), so the
virtual seconds here are the radio's seconds as far as instruction counts go (the emulator counts instructions, not cycles: no
cache misses, no NEON / VFP timing - see docs/DATV_VIDEO.md 3.4 for what that means).

Streams: out/datv_video/{a,b,c}.ts + their sources and ffmpeg's own decode, made by main/datv/video_tools/make_streams.sh
(o705-dtv-ffmpeg:1). a = 320x240 15 fps High CABAC no B (avc2ts style), b = 352x288 25 fps High CABAC 3 B-frames, c = 320x240
Constrained Baseline. The firmware's pictures must be bit-identical to ffmpeg's (CRC-32 of every picture)."""
import json, os, struct, sys, time, zlib
HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE); ROOT = os.path.dirname(EMU)
sys.path.insert(0, HERE); sys.path.insert(0, os.path.join(ROOT, "tools"))
import test_fw_boot as tb
import rig

rig.CYC_PER_INSN = int(os.environ.get("DATV_CYC_PER_INSN", "2"))
MIPS = 384.0 / rig.CYC_PER_INSN
TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
ok = tb.ok
VID = os.environ.get("DATV_VIDEO_DIR") or os.path.join(ROOT, "out", "datv_video")
SCR = 0x206F0000                                  # console text (rings area, after the wide rings)
BUF = 0x206F1000                                  # TS packets: 0x206F1000..0x206FFFFF = 320 packets at a time
STREAMS = {"a": (320, 240, 15), "b": (352, 288, 25), "c": (320, 240, 15), "d": (320, 240, 15), "e": (352, 288, 25)}


def dcon(s, args=""):
    s.m.uc.mem_write(SCR, args.encode() + b"\0")
    s.m.call("datv_console", SCR, SCR + 0x100, 3000)
    return s.m.mem(SCR + 0x100, 3000).split(b"\0")[0].decode(errors="replace")


def num(txt, key):
    i = txt.find(key + " ")
    if i < 0: return None
    j = i + len(key) + 1; k = j
    while k < len(txt) and txt[k].isdigit(): k += 1
    return int(txt[j:k]) if k > j else None


def ref_crcs(name):
    """CRC-32 of every picture of ffmpeg's decode (Y, U, V planes in a row, as vd_pic_hash)"""
    w, h, _ = STREAMS[name]
    fs = w * h * 3 // 2
    d = open(os.path.join(VID, name + "_dec.yuv"), "rb").read()
    return [zlib.crc32(d[i:i + fs]) & 0xFFFFFFFF for i in range(0, len(d) - fs + 1, fs)]


def video_on(s, bad):
    t = dcon(s, "video on")
    ok("open" in t, "video on: %s" % t, bad)
    t0 = s.m.t()
    while s.m.t() - t0 < 5.0:
        s.run_for(0.05)
        st = dcon(s, "video stat")
        if "waiting" in st or "FAILED" in st: break
    return st


def feed_ts(s, data, step=40, max_backlog=8000):
    """all of data (TS packets) into the player, a chunk at a time, the main loop running in between (the decoder consumes)"""
    for i in range(0, len(data), 188 * step):
        chunk = data[i:i + 188 * step]
        while True:
            st = dcon(s, "video stat")
            if (num(st, "backlog") or 0) * 655 < max_backlog: break      # (backlog in % of the 64 KiB ring)
            s.run_for(0.02)
        s.m.uc.mem_write(BUF, chunk)
        dcon(s, "video ts %x %d" % (BUF, len(chunk) // 188))
        s.run_for(0.01)


def decode_stream(name):
    s = tb.session(); bad = []
    s.run_for(0.05)
    st = video_on(s, bad)
    ok("waiting" in st, "module unpacked, decoder open: %s" % st, bad)
    unpack_ms = num(st, "unpacked in")
    dcon(s, "video hash on")
    data = open(os.path.join(VID, name + ".ts"), "rb").read()
    t0 = s.m.t()
    feed_ts(s, data)
    for _ in range(400):                                                    # until the backlog is decoded
        s.run_for(0.05)
        st = dcon(s, "video stat")
        if num(st, "backlog") == 0 and "skip 0" in st: break
    s.run_for(0.3)
    dcon(s, "video flush"); s.run_for(0.05)
    st = dcon(s, "video stat")
    n = num(st, "hashes") or 0
    got = list(struct.unpack("<%dI" % n, s.m.mem(s.syms["vplay_hash"], 4 * n))) if n else []
    ref = ref_crcs(name)
    match = sum(1 for a, b in zip(got, ref) if a == b)
    ok(n == len(ref) and match == n, "%s: %d pictures decoded, %d of ffmpeg's %d bit-identical (first differing: %s): %s" % (
        name, n, match, len(ref), next((i for i, (a, b) in enumerate(zip(got, ref)) if a != b), None), st), bad)
    us = num(st, "decode us total") or 0
    insns = us * MIPS
    w, h, fps = STREAMS[name]
    res = dict(pictures=n, bit_identical=match, unpack_ms=unpack_ms, decode_insns=round(insns), insns_per_picture=round(insns / max(1, n)),
               insns_per_mb=round(insns / max(1, n) / (w * h / 256.0)), cpu_pct_at_stream_fps=round(insns / max(1, n) * fps / 192e6 * 100, 1),
               heap_peak=num(st, "heap peak"), stack=num(st, "stack"), slice_max_us=num(st, "slice max"), load_us=num(st, "open"), virtual_s=round(s.m.t() - t0, 2), stat=st)
    res["log"] = [l for l in s.ram_log().splitlines() if "h264" in l or "vplay" in l][:60]
    tb.common(s, bad)
    return dict(passed=not bad, bad=bad, **res)


@test
def t_decode_a():
    """stream a (320x240 15 fps, High profile, CABAC, no B-frames: what Portsdown 4's avc2ts sends) fed as TS packets: the module is
    unpacked into the arena, every picture is bit-identical to ffmpeg's decode; decode cost and memory"""
    return decode_stream("a")


@test
def t_decode_b():
    """stream b (352x288 25 fps, libx264 defaults: High, CABAC, 3 B-frames, 3 references): bit-identical, cost, memory"""
    return decode_stream("b")


@test
def t_decode_d():
    """stream d (320x240 15 fps, High, CABAC, 2 B-frames, 2 references): B-frames and reordering, bit-identical"""
    return decode_stream("d")


@test
def t_decode_c():
    """stream c (320x240 15 fps, Constrained Baseline, CAVLC): bit-identical, cost"""
    return decode_stream("c")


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
        print("%s fw-datv/%-22s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:3000]))
        sys.stdout.flush()
    print("TOTAL fw-datv: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
