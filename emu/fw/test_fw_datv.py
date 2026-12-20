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
import json, math, os, struct, sys, time, zlib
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


def icon(s, args="stat"):
    s.m.uc.mem_write(SCR, args.encode() + b"\0")
    s.m.call("iqw_console", SCR, SCR + 0x100, 3000)
    return s.m.mem(SCR + 0x100, 3000).split(b"\0")[0].decode(errors="replace")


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


def psnr(a, b):
    """PSNR in dB of two equal-length sequences of 8-bit values"""
    se = sum((x - y) * (x - y) for x, y in zip(a, b))
    return 99.0 if not se else 10 * math.log10(255.0 * 255.0 * len(a) / se)


def rgb565_planes(px):
    """RGB565 words -> R, G, B lists scaled back to 8 bit (the low bits repeated, as a display does)"""
    r = [((p >> 11) & 31) * 255 // 31 for p in px]; g = [((p >> 5) & 63) * 255 // 63 for p in px]; b = [(p & 31) * 255 // 31 for p in px]
    return r, g, b


def yuv_to_rgb(y, u, v):
    """BT.601 limited range, float (the reference for the firmware's integer conversion)"""
    c, d, e = y - 16.0, u - 128.0, v - 128.0
    cl = lambda x: 0 if x < 0 else 255 if x > 255 else int(x + 0.5)
    return cl(1.164 * c + 1.596 * e), cl(1.164 * c - 0.391 * d - 0.813 * e), cl(1.164 * c + 2.018 * d)


def src_frame_rgb(name, k):
    w, h, _ = STREAMS[name]
    fs = w * h * 3 // 2
    with open(os.path.join(VID, name + "_src.yuv"), "rb") as f:
        f.seek(k * fs); d = f.read(fs)
    Y, U, V = d[:w * h], d[w * h:w * h + w * h // 4], d[w * h + w * h // 4:]
    out = [yuv_to_rgb(Y[r * w + c], U[(r // 2) * (w // 2) + c // 2], V[(r // 2) * (w // 2) + c // 2]) for r in range(h) for c in range(w)]
    return [p[0] for p in out], [p[1] for p in out], [p[2] for p in out]


def iq_frames(path, mode=2):
    """an int16 IQ capture -> the wide rig's frame words (mode 2: 4 samples a 48 kHz frame, word = Q << 16 | I)"""
    d = open(path, "rb").read()
    n = len(d) // 4
    w = struct.unpack("<%dI" % n, d[:4 * n])                     # (little endian: I in the low half, Q in the high half)
    return [tuple(w[i:i + 4]) for i in range(0, n - 3, 4)]


@test
def t_chain():
    """the whole receive chain in real time at 192 MIPS: stream a (320x240 15 fps High CABAC) through the DVB-S transmitter at
    125 kS/s rate 3/4, Es/N0 10 dB, +2 % carrier, +20 ppm, 1 s of null packets first, the carrier off for 0.6 s at 5.0 s
    (main/datv/test/ts2iq) -> the FPGA's wide IQ words (iqwrig, mode 2 = 192 kS/s 16 bit) -> iqw -> datv (demodulator, Viterbi, RS)
    -> ts -> the decoder coroutine -> pictures. Checks: lock, the pictures before the gap bit-identical to ffmpeg's, lock lost in the
    gap and found again, pictures again after it, the frame rate, the CPU, the longest main-loop step (watchdog: 80 ms), the
    picture drawn from the still frame against its source (PSNR)"""
    import rxrig, iqrig, iqwrig
    cap = os.path.join(VID, "a_125k_r34.raw")
    frames = iq_frames(cap)
    inner = rxrig.setup_rx()
    def setup(s): inner(s); iqrig.IqDsp(s, caps=0xFE4F0165); iqwrig.WideRig(s, fpga=True, dsp=True, frames=frames)
    setup.__module__ = "dsprig"
    s = tb.session(extra=setup)
    rxrig.wait_rx(s)
    bad = []; m = s.m
    st = video_on(s, bad)
    ok("waiting" in st, "video module: %s" % st, bad)
    dcon(s, "video hash on")
    m.uc.mem_write(s.syms["main_pass_us_max"], b"\0\0\0\0")          # (the longest main-loop pass from here on)
    t = dcon(s, "rx 125000 34")
    ok("OK" in t, "datv rx: %s" % t, bad)
    t0 = m.t(); trace = []; still = None
    while m.t() - t0 < 7.6:
        s.run_for(0.25)
        st = dcon(s); vs = dcon(s, "video stat")
        lk = st.split("lock ")[1].split(",")[0] if "lock " in st else "?"
        trace.append((round(m.t() - t0, 2), lk, num(st, "packets"), num(vs, "pictures"), (vs.split("fps ")[1].split(",")[0] if "fps " in vs else "?"), num(vs, "decode cpu")))
        if still is None and m.t() - t0 > 2.0 and (num(vs, "pictures") or 0) >= 5:
            # the still frame (SMPTE bars, pictures 0..29) drawn 1:1 into the back buffer and compared with its source
            rv = dcon(s, "video draw 20940000 320 240")
            ok("drawn" in rv, "the picture drawn: %s" % rv, bad)
            px = struct.unpack("<%dH" % (320 * 240), m.mem(0x20940000, 320 * 240 * 2))
            got = rgb565_planes(px); ref = src_frame_rgb("a", 0)
            still = [round(psnr(got[i], ref[i]), 1) for i in range(3)]
    st = dcon(s); vs = dcon(s, "video stat")
    n = num(vs, "hashes") or 0
    got = list(struct.unpack("<%dI" % n, m.mem(s.syms["vplay_hash"], 4 * n))) if n else []
    ref = ref_crcs("a")
    lead_pics = 0
    while lead_pics < min(len(got), len(ref)) and got[lead_pics] == ref[lead_pics]: lead_pics += 1
    locks = [x[1] for x in trace]
    at = lambda t0_, t1_: [x for x in trace if t0_ <= x[0] <= t1_]
    lost = any("P" not in x[1] for x in at(3.6, 4.4))                    # (the carrier is off 3.5 .. 4.0 s of the capture)
    back = all(x[1] == "TCSP" for x in at(5.0, 7.3))                    # (the capture ends at 7.29 s: nothing after it)
    ok("TCSP" in locks[3], "locked within 1 s: %s" % trace[:4], bad)
    ok(lead_pics >= 25 and lead_pics == min(n, max(x[3] or 0 for x in at(0, 3.6))), "pictures before the gap bit-identical to ffmpeg's: %d (of %d decoded)" % (lead_pics, n), bad)
    ok(lost and back, "lock lost in the carrier gap and found again: %s" % [(x[0], x[1]) for x in trace], bad)
    p_gap = max(x[3] or 0 for x in at(0, 4.5)); pics_after = (at(0, 7.3)[-1][3] or 0) - p_gap
    ok(pics_after >= 30, "pictures after the gap: %d" % pics_after, bad)
    ok(still is not None and min(still) >= 30.0, "still frame drawn against its source, PSNR R/G/B dB: %s" % still, bad)
    pass_max = struct.unpack("<I", m.mem(s.syms["main_pass_us_max"], 4))[0]
    ok(pass_max < 50000, "longest main-loop pass %d us (watchdog late feed: 80 ms)" % pass_max, bad)
    rate = lambda t0_, t1_: ((at(t0_, t1_)[-1][3] or 0) - (at(t0_, t1_)[0][3] or 0)) / (at(t0_, t1_)[-1][0] - at(t0_, t1_)[0][0])
    fps = [round(rate(2.0, 3.5), 1), round(rate(5.0, 7.3), 1)]
    ok(min(fps) >= 13.0, "pictures / s while locked (the stream has 15): %s" % fps, bad)
    rx_lost = num(dcon(s), "relocks")
    tb.common(s, bad)
    log = [l for l in s.ram_log().splitlines() if "h264" in l or "vplay" in l][:40]
    return dict(passed=not bad, bad=bad, pictures=n, bit_identical_before_gap=lead_pics, log=log, pictures_after_gap=pics_after, fps=fps,
                still_psnr_rgb_db=still, relocks=rx_lost, main_pass_us_max=pass_max, trace=trace, stat=st, video=vs, iqw=icon(s))


def chain_session():
    """a session with the receiver rig and the wide IQ rig replaying the capture of stream a (main/datv/video_tools/make_streams.sh)"""
    import rxrig, iqrig, iqwrig
    frames = iq_frames(os.path.join(VID, "a_125k_r34.raw"))
    inner = rxrig.setup_rx()
    def setup(s): inner(s); iqrig.IqDsp(s, caps=0xFE4F0165); iqwrig.WideRig(s, fpga=True, dsp=True, frames=frames)
    setup.__module__ = "dsprig"
    s = tb.session(extra=setup)
    rxrig.wait_rx(s)
    return s


def lcd_rgb(s):
    w, h, rows = s.board.framebuffer(s.m.mem)
    return rows


@test
def t_screen():
    """the DATV screen (ui/DATV.LAY, app/datvview.c) on the LCD: entered (here with ui_go, as MENU > Receiver > DATV does) it starts
    the receiver (125 kS/s, FEC searched) and the player; the picture of stream a appears letterboxed in the picture area (320x240
    -> 265x199 at x 107, y 23); the still frame on the LCD against its source scaled the same way (PSNR); the header and the status
    line; FEC tapped = 1/2: the lock is lost; two taps more = 3/4: lock and pictures again; BACK to the home screen stops it all.
    PNG: out/fw_test/datv_screen.png"""
    import uirig as U
    s = chain_session(); bad = []; m = s.m
    s.run_for(4.0)                                                       # (the application past its splash, the home screen drawn)
    tb.png(s, "datv_before.png")
    s.m.call("ui_go", U.SC["DATV"]); t0 = m.t()
    s.run_for(0.3)
    ok(s.u32("datv_running") == 1 and s.u32("ui_cur") == U.SC["DATV"], "DATV screen entered, running %d" % s.u32("datv_running"), bad)
    pics = 0
    while m.t() - t0 < 4.0:
        s.run_for(0.2)
        pics = num(dcon(s, "video stat"), "pictures") or 0
        if pics >= 8 and m.t() - t0 >= 1.8: break
    s.run_for(0.15)                                                      # (the UI pass draws the newest picture)
    tb.png(s, "datv_screen.png")
    rows = lcd_rgb(s); ref = src_frame_rgb("a", 0)
    dw, dh, dx, dy = 265, 199, 107, 23
    got = [[], [], []]; exp = [[], [], []]
    for r in range(dh):
        sy = ((2 * r + 1) * 240) // (2 * dh)
        for c in range(dw):
            sx = ((2 * c + 1) * 320) // (2 * dw)
            px = rows[dy + r][dx + c]
            for k in range(3): got[k].append(px[k]); exp[k].append(ref[k][sy * 320 + sx])
    lcd_psnr = [round(psnr(got[k], exp[k]), 1) for k in range(3)]
    border = all(rows[100][x] == (0, 0, 0) for x in range(0, dx - 1)) and all(rows[100][x] == (0, 0, 0) for x in range(dx + dw + 1, 480))
    ok(pics >= 8 and s.u32("datv_pic_drawn") >= 1, "pictures decoded %d, drawn %d" % (pics, s.u32("datv_pic_drawn")), bad)
    ok(min(lcd_psnr) >= 28.0 and border, "LCD picture against the source (R/G/B PSNR dB %s), black border %s" % (lcd_psnr, border), bad)
    st = dcon(s)
    U.tap(s, *U.centre(162, 238, 75, 32), after=1.5)                     # FEC: AUTO -> 1/2
    st12 = dcon(s)
    ok("code rate 1/2" in st12 and "lock TCSP" not in st12, "FEC 1/2: no lock: %s" % st12.splitlines()[:2], bad)
    U.tap(s, *U.centre(162, 238, 75, 32), after=0.3); U.tap(s, *U.centre(162, 238, 75, 32), after=0.3)   # -> 2/3 -> 3/4
    p0 = num(dcon(s, "video stat"), "pictures") or 0
    s.run_for(2.5)
    st34 = dcon(s); p1 = num(dcon(s, "video stat"), "pictures") or 0
    ok("code rate 3/4" in st34 and "lock TCSP" in st34 and p1 > p0, "FEC 3/4: lock again, pictures %d -> %d: %s" % (p0, p1, st34.splitlines()[:2]), bad)
    tb.png(s, "datv_screen_34.png")
    U.tap(s, *U.centre(4, 238, 75, 32), after=0.5)                       # BACK
    s.m.call("ui_go", U.SC["MAIN"]); s.run_for(0.3)
    ok(s.u32("datv_running") == 0 and "off" in dcon(s), "left to the home screen: stopped (%s)" % dcon(s).splitlines()[0], bad)
    tb.common(s, bad)
    applog = tb.app_log(s)
    return dict(passed=not bad, bad=bad, lcd_psnr_rgb_db=lcd_psnr, applog=applog, pictures=pics, png=os.path.join(tb.OUT, "datv_screen.png"), stat=st)


@test
def t_too_big():
    """stream e (352x288 25 fps, libx264 defaults: 3 references + 3 B-frames + pyramid) needs more reference pictures than the
    1.4 MB heap holds: the player says so (out of memory), nothing crashes, the main loop keeps running, and the player still
    takes a stream that fits afterwards (stream a, after `video off` / `on`)"""
    s = tb.session(); bad = []
    s.run_for(0.05)
    # (20261220: the decoder is module H264 in the module arena now - its heap is the whole decoder arena after the stack, ~2.0 MB,
    #  and stream e fits. The out-of-memory path is checked with the heap capped at the 1.4 MB it had (vplay_heap_cap), then e plays)
    s.m.uc.mem_write(s.syms["vplay_heap_cap"], struct.pack("<I", 0x20860000 - (((s.syms["__dg_arena_start"] + 63) & ~63) + (32 << 10))))   # (the old VDM_BASE - the heap start)
    st = video_on(s, bad)
    feed_ts(s, open(os.path.join(VID, "e.ts"), "rb").read())
    s.run_for(1.0)
    st = dcon(s, "video stat")
    ok("out of memory" in st and num(st, "refused") > 0, "refused for memory: %s" % st, bad)
    s.m.uc.mem_write(s.syms["vplay_heap_cap"], struct.pack("<I", 0))
    dcon(s, "video off"); video_on(s, bad)
    feed_ts(s, open(os.path.join(VID, "e.ts"), "rb").read()[:188 * 600])
    s.run_for(1.0)
    st3 = dcon(s, "video stat")
    ok((num(st3, "pictures") or 0) >= 5 and "out of memory" not in st3, "stream e with the whole heap: %s" % st3, bad)
    dcon(s, "video off"); st2 = video_on(s, bad); dcon(s, "video hash on")
    feed_ts(s, open(os.path.join(VID, "a.ts"), "rb").read()[:188 * 400])
    s.run_for(1.0)
    st2 = dcon(s, "video stat")
    ok((num(st2, "pictures") or 0) >= 10 and num(st2, "errors") == 0, "stream a after it: %s" % st2, bad)
    tb.common(s, bad)
    return dict(passed=not bad, bad=bad, stat_e=st, stat_a=st2)


@test
def t_rx_profile():
    """where the DVB-S receiver's instructions go (docs/DATV_VIDEO.md 5: what moving Viterbi / Reed-Solomon to the DV-DSP would free):
    the first 2 s of the capture of stream a (125 kS/s, rate 3/4, at 192 kS/s) fed from memory, every executed basic block counted
    against the function it belongs to (fw.sym)"""
    import bisect
    from unicorn import UC_HOOK_BLOCK
    s = tb.session(); m = s.m
    syms = sorted((a & ~1, n) for n, a in s.syms.items() if 0x20100000 <= a < 0x20300000)
    addrs = [a for a, n in syms]
    raw = open(os.path.join(VID, "a_125k_r34.raw"), "rb").read()[:4 * 384000]
    dcon(s, "mem 2 125000 34"); s.run_for(0.01)
    # (20261220: the receiver is module DVBS - its functions from the module ELF at the slot base `mod list` shows)
    import test_fw_mod as TM
    sys.path.insert(0, os.path.join(ROOT, "tools")); import mkmod
    try: TM.tc.connect(s); d, _, _ = TM.mlist(s); base = d.get("DVBS", {}).get("base", 0)
    except Exception: base = 0                    # (no console: the module part of the profile is then "?")
    if base:
        el = mkmod.Elf(open(os.path.join(ROOT, "build", "fw", "mod", "dvbs", "mod.elf"), "rb").read())
        syms += [((v & ~1) + base, n) for n, v, sz, info, shndx in el.symbols() if n and (info & 15) == 2]
        syms.sort(); addrs = [a for a, n in syms]
    count = {}; on = [False]
    def blk(uc, addr, size, ud):
        if on[0]:
            i = bisect.bisect_right(addrs, addr) - 1
            n = syms[i][1] if i >= 0 else "?"
            count[n] = count.get(n, 0) + size // 4
    m.uc.hook_add(UC_HOOK_BLOCK, blk, None, 0x20010000, 0x202FFFFF)      # (the module arena 0x20010000.. + the image)
    for i in range(0, len(raw), 4 * 4096):
        chunk = raw[i:i + 4 * 4096]
        m.uc.mem_write(0x20800000, chunk)
        on[0] = True
        dcon(s, "feed %x %d" % (0x20800000, len(chunk) // 4))
        on[0] = False
    tot = sum(count.values()) or 1
    groups = {"viterbi": ("dvbs_vit",), "reed_solomon": ("dvbs_rs", "rs_"), "deinterleave_descramble": ("dvbs_ilv", "dvbs_prbs"),
              "demod_filter_loops": ("dvbs_rx_s16", "dvbs_rx_s8", "mix", "mf_", "symbol", "soft", "gardner", "chunk", "dv_")}
    g = {k: sum(c for n, c in count.items() if any(n.startswith(p) for p in v)) for k, v in groups.items()}
    top = sorted(count.items(), key=lambda x: -x[1])[:12]
    st = dcon(s)
    return dict(passed="lock TCSP" in st, insns_per_sample=round(tot / 384000.0, 1), share_pct={k: round(100.0 * v / tot, 1) for k, v in g.items()},
                top=[(n, round(100.0 * c / tot, 1)) for n, c in top], stat=st)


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
