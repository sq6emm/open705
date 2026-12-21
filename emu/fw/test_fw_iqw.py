#!/usr/bin/env python3
"""Emulation tests of the wide IQ stream of the product firmware (main/firmware/rtcore/iqw.c, docs/BANDWIDTH.md): group `fw`, suite
`fw-iqw`. Rigs: rxrig (receiver, our IF-DSP images) + iqrig (the 12 kS/s stream) + iqwrig (FPGA OWN20W word AB, the IF-DSP's
pin-to-pin routes, SSIF5 = line A, SSIF3 = line B).

    scripts/dk.sh test python3 emu/fw/test_fw_iqw.py [test ...]     (IQW_SECS: virtual seconds of the long pattern run, default 120)

The fixtures emu/fw/fixtures/wide_m2.bin / wide_m3.bin are the frame words the FPGA RTL produced in fpga/sim/test_wide.py (top-level
run of modes 2 / 3: a comb of 8 ADC tones to the claimed band edge + one tone in the alias band; written to out/fpga/sim/work/ by
that test, copied here). The spectrum tests replay them through the route model and the firmware and measure the tones again."""
import cmath, json, math, os, re, struct, sys, time
HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE); ROOT = os.path.dirname(EMU)
sys.path.insert(0, HERE); sys.path.insert(0, os.path.join(ROOT, "tools"))
import test_fw_boot as tb, rxrig, iqrig, iqwrig
import fwrig as F
from fwrig import Port

TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
ok = tb.ok
SCR = 0x206F0000                                  # scratch RAM (rings area, after the wide rings 0x2064C000..0x206E2100)
BUF = 0x206F1000
FS = {1: 96000, 2: 192000, 3: 384000}
NPF = {1: 2, 2: 4, 3: 8}                          # samples per 48 kHz frame
def iq_open(ring=2, fmt=2, rate=12000): return struct.pack("<BBBxI", 3, ring, fmt, rate)
SCOPE_CFG = 0x0203                                # O705_MSG_SCOPE_CFG { span, avg, rsv[2] }


def session(fpga=True, dsp=True, frames=None, caps=0xFE4F0165):
    inner = rxrig.setup_rx()
    def setup(s): inner(s); iqrig.IqDsp(s, caps=caps); iqwrig.WideRig(s, fpga=fpga, dsp=dsp, frames=frames)
    setup.__module__ = "dsprig"
    s = tb.session(extra=setup)
    rxrig.wait_rx(s)
    return s


def con(s, args=""):
    s.m.uc.mem_write(SCR, args.encode() + b"\0")
    s.m.call("iqw_console", SCR, SCR + 0x100, 3000)
    return s.m.mem(SCR + 0x100, 3000).split(b"\0")[0].decode(errors="replace")


def num(txt, key):
    """the unsigned number after `key ` in a console text, None when absent"""
    i = txt.find(key + " ")
    if i < 0: return None
    j = i + len(key) + 1; k = j
    while k < len(txt) and txt[k].isdigit(): k += 1
    return int(txt[j:k]) if k > j else None


def read_frames(s, max_frames):
    """iqw_read(dst, max_frames): the merged words of whole frames (2 words a frame in mode 1, else 4), oldest first"""
    n = s.m.call("iqw_read", BUF, max_frames)
    return n


def samples(words, mode):
    """merged words -> complex samples (the little-endian memory image is I, Q, I, Q, ...)"""
    raw = struct.pack("<%dI" % len(words), *words)
    if mode == 3: v = struct.unpack("<%db" % len(raw), raw)
    else: v = struct.unpack("<%dh" % (len(raw) // 2), raw)
    return [complex(v[i], v[i + 1]) for i in range(0, len(v) - 1, 2)]


def rx_errors_ok(s, bad):
    errs = [e for e in s.board.ifdsp.errors if not any(k in e for k in ("(7e00", "(7e01", "(7e03", "(7e09", "opcode 6c ", "opcode ab ", "(ab0", "(7e57"))]
    ok(not errs, "IF-DSP word errors: %s" % errs[:3], bad)


@test
def t_rules():
    """closed after the start; `iqw open` with a bad mode / gain is refused; with RX off it is refused (receiver off); the ring header
    at O705_IQW_AREA; no AB word on the wire before an open"""
    s = tb.session(); s.run_for(0.05); bad = []
    txt = con(s, "stat")
    ok("closed" in txt, "stat after the start: %s" % txt, bad)
    for a in ("open 0", "open 4", "open 3 16", "open x"):
        t = con(s, a)
        ok("usage" in t or "refused" in t, "`iqw %s`: %s" % (a, t), bad)
    t = con(s, "open 3")
    ok("refused" in t and "receiver off" in t, "open with RX off: %s" % t, bad)
    hdr = struct.unpack("<8I", s.m.mem(0x2064C000, 32))
    ok(hdr[0] == 0x57514F37 and hdr[1] == 4800 and hdr[2] == 16, "ring header %s" % [hex(v) for v in hdr], bad)
    tb.common(s, bad)
    return dict(passed=not bad, bad=bad)


def pattern_run(mode, secs, bad, step=0.25):
    s = session(); b = s.board; res = {}
    t = con(s, "open %d 0 pat" % mode)
    ok("OK" in t, "open %d pattern: %s" % (mode, t), bad)
    con(s, "check")                               # the firmware's own consumer from now on: every main loop pass reads and tests
    s.run_for(0.3)
    st = con(s, "stat")
    ok("state RUN" in st, "0.3 s after the open: %s" % st, bad)
    c0 = con(s, "check"); f0 = num(c0, "frames") or 0; t0 = s.m.t()
    t_end = s.m.t() + secs; errs = 0
    while s.m.t() < t_end:
        s.run_for(min(step, t_end - s.m.t()))
        c = con(s, "check")
        errs = num(c, "errors")
    t1 = s.m.t(); f1 = num(c, "frames")
    st = con(s, "stat")
    exp = (t1 - t0) * 48000
    ok(errs == 0, "pattern errors: %s (%s)" % (errs, c), bad)
    ok(f1 is not None and abs((f1 - f0) - exp) < 0.03 * 48000 + 4800, "frames read %s in %.1f s, want %.0f" % (f1 and f1 - f0, t1 - t0, exp), bad)
    ok(num(st, "lost") == 0 and num(st, "resyncs") == 0 and num(st, "overruns") == 0, "stat after %.0f s: %s" % (secs, st), bad)
    ab = [w for t_, w in b.wide.words]
    dw = [w for t_, w in b.wide.dwords]
    ok(dw == [0x7E570000 | mode << 8] and b.wide.dwords[0][0] <= b.wide.words[0][0], "the IF-DSP route word before the FPGA word: %s" % ["%08x" % w for w in dw], bad)
    ok(ab == [0xAB000081 | mode << 16], "AB words on the wire: %s" % ["%08x" % w for w in ab], bad)
    mw = re.search(r"words/s A (\d+) B (\d+)", st); wa, wb = (int(mw.group(1)), int(mw.group(2))) if mw else (None, None)
    ok(wa is not None and abs(wa - 96000) < 5500 and (mode == 1 or abs(wb - 96000) < 5500), "words/s: %s" % st, bad)
    rx_errors_ok(s, bad)
    tb.common(s, bad)
    res.update(frames=f1 - f0 if f1 else None, secs=round(t1 - t0, 1), samples_per_s=round((f1 - f0) * NPF[mode] / (t1 - t0)) if f1 else None, stat=st)
    return s, res


@test
def t_open_syntax():
    """20261220 (radio, 97.7 MHz WFM: `iqw open 192` -> usage, `iqw open 2` -> nothing visible, `iqw check` -> state closed): the rate
    works as the mode (`iqw open 192` = mode 2) and the answer says what to do next; in WFM modes 2 / 3 are refused with that reason
    and mode 1 (96 kS/s) - in WFM RDS holds the 12 kS/s IQ stream, so the open is refused with that reason; in FM `iqw open 96`
    opens and `iqw check` counts frames"""
    s = session(); bad = []; res = {}
    t = con(s, "open 192"); res["open192"] = t
    ok("open mode 2 (192 kS/s)" in t and "OK" in t, "open 192: %r" % t, bad)
    con(s, "close"); s.run_for(0.2)
    p = Port(s); p.call(F.SET_MODE, F.mode(F.MODE["WFM"], 1)); s.run_for(1.0)
    t = con(s, "open 2"); res["wfm_open2"] = t        # (in WFM, RDS runs on the 12 kS/s IQ stream: the radio's case at 97.7 MHz)
    ok("refused: RDS in WFM holds the 12 kS/s IQ stream" in t, "open 2 in WFM: %r" % t, bad)
    p.call(F.SET_MODE, F.mode(F.MODE["FM"], 2)); s.run_for(1.0)
    t = con(s, "open 96"); res["fm_open96"] = t
    ok("open mode 1 (96 kS/s)" in t and "OK" in t, "open 96 in FM: %r" % t, bad)
    s.run_for(1.0); c = con(s, "check"); res["check"] = c
    ok((num(c, "frames") or 0) > 0 and "state RUN" in c, "check in FM mode 1: %r" % c, bad)
    con(s, "close")
    tb.common(s, bad)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_first_check():
    """20261220 (radio, unified v07 session): the radio's order - `iqw open 1 0 pat`, 1.5 s with no consumer (the ring full, frames
    counted lost), `iqw stat`, then the FIRST `iqw check`: it already reads and counts the frames waiting (one slice, 1024 frames,
    0 pattern errors); before, the first call only armed the consumer and answered "frames 0" on the radio every time"""
    s = session(); bad = []
    t = con(s, "open 1 0 pat")
    ok("OK" in t, "open 1 pattern: %s" % t, bad)
    s.run_for(1.5)
    st = con(s, "stat")
    ok("state RUN" in st and (num(st, "waiting") or 0) > 0, "stat before the first check: %s" % st, bad)
    c = con(s, "check")
    ok((num(c, "frames") or 0) >= 1024 and num(c, "errors") == 0 and "checking every pass" in c, "the first check: %r" % c, bad)
    s.run_for(0.5); c2 = con(s, "check")
    ok((num(c2, "frames") or 0) > (num(c, "frames") or 0) and num(c2, "errors") == 0, "the second check: %r" % c2, bad)
    con(s, "close")
    tb.common(s, bad)
    return dict(passed=not bad, bad=bad, first=c, second=c2)


@test
def t_pattern_m3():
    """the accept run of the path: mode 3 (384 kS/s, 8 + 8 bit, two lines), the FPGA's counter pattern, IQW_SECS (120) virtual
    seconds with a consumer every 250 ms (`iqw check` = iqw_read + the counter test): every sample in order (0 pattern errors), 0 lost,
    0 resyncs, 0 DMA overruns, 96000 words/s on both lines, exactly one AB word"""
    bad = []
    s, res = pattern_run(3, float(os.environ.get("IQW_SECS", "120")), bad)
    return dict(passed=not bad, bad=bad, **res)


@test
def t_pattern_m2():
    """mode 2 (192 kS/s, 16 + 16 bit, two lines), 20 s"""
    bad = []
    s, res = pattern_run(2, 20.0, bad)
    return dict(passed=not bad, bad=bad, **res)


@test
def t_pattern_m1():
    """mode 1 (96 kS/s, 16 + 16 bit, line A only), 20 s; the 12 kS/s decoder stream is refused meanwhile and opens after the close"""
    bad = []
    s, res = pattern_run(1, 20.0, bad)
    p = Port(s)
    st = p.call(F.STREAM_OPEN, iq_open())[0]
    ok(st == F.ESTATE, "STREAM_OPEN IQ (12 kS/s) while the wide stream is open: %s, want ESTATE" % st, bad)
    # (20261221v89) con() is s.m.call: it runs iqw_console from wherever the rig stopped the main loop - when that was inside iqw_poll
    # after its "state != CLOSED" test, the resumed iqw_poll resynced the just-closed stream (state RUN again, epoch 2; seen when the SD
    # driver's boot timing moved the stop point). On the radio the console runs between main-loop steps, never inside one. So: closed
    # again if the first close was undone that way.
    for _ in range(3):
        con(s, "close"); s.run_for(0.1)
        if not s.m.call("iqw_is_open"): break
    st = p.call(F.STREAM_OPEN, iq_open())[0]
    ok(st == F.OK, "STREAM_OPEN IQ after `iqw close`: %s" % st, bad)
    t = con(s, "open 3")
    ok("refused" in t, "`iqw open` while the 12 kS/s stream is open: %s" % t, bad)
    s.run_for(1.0); iqrig.consume(s)
    r = iqrig.ring(s)
    ok(r["head"] >= 15, "the 12 kS/s stream runs after the wide one: %s" % r, bad)
    return dict(passed=not bad, bad=bad, **res)


def tone_levels(z, fs, freqs):
    n = len(z)
    w = [0.35875 - 0.48829 * math.cos(2 * math.pi * k / (n - 1)) + 0.14128 * math.cos(4 * math.pi * k / (n - 1)) - 0.01168 * math.cos(6 * math.pi * k / (n - 1)) for k in range(n)]
    sw = sum(w)
    out = []
    for f in freqs:
        st = cmath.exp(-2j * math.pi * f / fs); ph = 1 + 0j; acc = 0j
        for k in range(n):
            acc += z[k] * w[k] * ph; ph *= st
        out.append(20 * math.log10(abs(acc) / sw + 1e-12))
    return out


def spectrum(mode, nfft, gain, bad):
    """RTL frames (fixture) -> routes -> SSIF / DMA -> ring -> iqw_read: the tones of fpga/sim/test_wide.py top() measured again"""
    fx = os.path.join(HERE, "fixtures", "wide_m%d.bin" % mode)
    fr = iqwrig.frames_load(fx)
    # the fixture holds the whole RTL run: zero frames, the marker, then data; the rig sends its own preamble, so only the data
    mk = 0x705AA500 | mode << 4
    k = next(i for i, f in enumerate(fr) if f[0] == mk and f[1] == mk ^ 0xFFFFFFFF)
    data = fr[k + 1:]
    s = session(frames=data)
    t = con(s, "open %d %d" % (mode, gain))
    ok("OK" in t, "open: %s" % t, bad)
    s.run_for(0.2 + len(data) / 48000.0)
    words = []
    while True:
        n = read_frames(s, 512)
        if not n: break
        words += struct.unpack("<%dI" % (n * 4), s.m.mem(BUF, n * 16))
    fs = FS[mode]; npf = NPF[mode]
    z = samples(words, mode)
    exp = [complex(*p) for p in zip(*[iter(sum(([v for v in struct.unpack("<16b" if mode == 3 else "<8h", struct.pack("<4I", *f))] for f in data), []))] * 2)]
    n = min(len(z), len(exp))
    ok(n >= len(data) * npf and z[:len(data) * npf] == exp[:len(data) * npf], "the samples read = the FPGA's frames, in order: %d of %d" % (n, len(data) * npf), bad)
    edge = 170e3 * fs / 384e3; bw = fs / float(nfft)
    tones = [round(r * edge / bw) * bw for r in (-0.97, -0.71, -0.36, -0.05, 0.13, 0.52, 0.88, 1.0)]
    alias = round(1.30 * edge / bw) * bw - fs
    full = float(1 << (7 if mode == 3 else 15))
    zz = [v / full for v in z[40 * npf:40 * npf + nfft]]
    lv = tone_levels(zz, fs, tones + [alias])
    spread = max(lv[:8]) - min(lv[:8])
    ok(len(zz) == nfft and spread < 0.5, "8 tones to +-%.1f kHz: spread %.2f dB, levels %s dBFS" % (edge / 1e3, spread, [round(v, 2) for v in lv[:8]]), bad)
    ok(min(lv[:8]) - lv[8] > (45 if mode == 3 else 60), "alias tone %.1f dB below the tones" % (min(lv[:8]) - lv[8]), bad)
    rx_errors_ok(s, bad)
    tb.common(s, bad)
    return dict(samples=len(z), fs=fs, edge_khz=edge / 1e3, spread_db=round(spread, 3), levels=[round(v, 2) for v in lv[:8]], alias_db=round(min(lv[:8]) - lv[8], 1))


@test
def t_spectrum_m3():
    """end to end at 384 kS/s: the words the FPGA RTL produced for 8 ADC tones between -165 and +170 kHz and one at +221 kHz
    (alias band) come out of iqw_read sample for sample; the tones are flat within 0.5 dB to +-170 kHz, the alias >= 45 dB down"""
    bad = []
    r = spectrum(3, 8192, 2, bad)
    return dict(passed=not bad, bad=bad, **r)


@test
def t_spectrum_m2():
    """end to end at 192 kS/s, 16 bit: flat within 0.5 dB to +-85 kHz, the alias >= 60 dB down"""
    bad = []
    r = spectrum(2, 4096, 1, bad)
    return dict(passed=not bad, bad=bad, **r)


@test
def t_no_fpga():
    """an FPGA image without the wide mode (OWN18: no marker on the lines): the stream closes itself within 0.5 s with the reason,
    sends AB 00, and the 12 kS/s stream opens afterwards; the same with an IF-DSP program without the routes (silent lines)"""
    out = {}; bad = []
    for name, kw in (("fpga", dict(fpga=False)), ("dsp", dict(dsp=False))):
        s = session(**kw); p = Port(s); b = s.board
        t = con(s, "open 3")
        ok("OK" in t, "%s: open: %s" % (name, t), bad)
        s.run_for(0.6)
        st = con(s, "stat")
        ok("closed" in st and "no marker" in st, "%s: stat: %s" % (name, st), bad)
        ab = ["%08x" % w for t_, w in b.wide.words]
        ok(len(ab) == 2 and ab[-1] == "ab000000", "%s: AB words %s" % (name, ab), bad)
        ok(p.call(F.STREAM_OPEN, iq_open())[0] == F.OK, "%s: STREAM_OPEN IQ afterwards" % name, bad)
        rx_errors_ok(s, bad); tb.common(s, bad)
        out[name] = st
    return dict(passed=not bad, bad=bad, **out)


@test
def t_overrun():
    """the main loop away for longer than the DMA's queue (the re-enable of both channels dropped for 0.3 s): the stream re-synchronises
    itself (AB with the restart bit, a new marker), counts the overrun and the lost samples, and the pattern is in order again"""
    s = session(); bad = []; b = s.board
    con(s, "open 3 0 pat"); s.run_for(0.5)
    c = con(s, "check")
    ok(num(c, "errors") == 0, "before: %s" % c, bad)
    iqwrig.stall(s, 0.3)
    s.run_for(1.0)
    st = con(s, "stat")
    ok("state RUN" in st and num(st, "resyncs") >= 1 and num(st, "overruns") >= 1, "after the stall: %s" % st, bad)
    con(s, "check")                               # (the first read after the resync starts a new count)
    s.run_for(1.0)
    c = con(s, "check"); e0 = num(c, "errors")
    s.run_for(2.0)
    c = con(s, "check")
    ok(num(c, "errors") == e0, "pattern after the resync: %s" % c, bad)
    ok(len(b.wide.words) >= 2 and all(w & 0x80 for t_, w in b.wide.words), "AB words: %s" % ["%08x" % w for t_, w in b.wide.words], bad)
    tb.common(s, bad)
    return dict(passed=not bad, bad=bad, stat=st)


@test
def t_scope_and_gain():
    """while the wide stream runs the FPGA scope links carry samples: SCOPE_CFG with a wide span (code 6) is refused (ERANGE) and a
    narrow one taken; `iqw gain 5` sends AB with the new gain and no restart; after the close wide spans are accepted again"""
    s = session(); bad = []; p = Port(s); b = s.board
    con(s, "open 2"); s.run_for(0.3)
    cfg = lambda span: struct.pack("<BBBB", span, 1, 0, 0)
    st = p.call(SCOPE_CFG, cfg(6))[0]
    ok(st == F.ERANGE, "SCOPE_CFG span 6 with the wide stream: %s, want ERANGE" % st, bad)
    ok(p.call(SCOPE_CFG, cfg(2))[0] == F.OK, "SCOPE_CFG span 2", bad)
    t = con(s, "gain 5"); s.run_for(0.2)
    ab = ["%08x" % w for t_, w in b.wide.words]
    ok(ab == ["ab020080", "ab020500"] and "state RUN" in con(s, "stat") and b.wide.starts == 1, "gain: %s, AB words %s, starts %d" % (t, ab, b.wide.starts), bad)
    con(s, "close"); s.run_for(0.1)
    ok(p.call(SCOPE_CFG, cfg(6))[0] == F.OK, "SCOPE_CFG span 6 after the close", bad)
    ok(b.wide.words[-1][1] == 0xAB000000, "AB 00 at the close: %08x" % b.wide.words[-1][1], bad)
    rx_errors_ok(s, bad); tb.common(s, bad)
    return dict(passed=not bad, bad=bad, ab=ab)


@test
def t_load():
    """CPU cost of the stream in emulated instructions. The emulator's clock is 8 CPU cycles an instruction (48 M instructions per
    virtual second) and the main loop spins freely, so instructions per main loop pass = 48 M / (passes per second, rt_passes):
    measured with the stream closed, running in mode 3 without a consumer (what iqw_poll adds), and with the pattern consumer
    (iqw_read + the test of every sample). iqw_read alone: instructions per sample from one call."""
    s = session(); bad = []; m = s.m
    def passes_per_s(secs=1.0):
        a = struct.unpack("<I", m.mem(m.syms["rt_passes"], 4))[0]; t0 = m.t()
        s.run_for(secs)
        return (struct.unpack("<I", m.mem(m.syms["rt_passes"], 4))[0] - a) / (m.t() - t0)
    n0 = passes_per_s()
    con(s, "open 3 0 pat"); s.run_for(0.4)
    n1 = passes_per_s()
    c0 = m.cycles; n = read_frames(s, 2048); rd = (m.cycles - c0) / 8.0
    per_sample = rd / max(1, n * 8)               # (includes the rig's call overhead, about 2000 instructions)
    con(s, "check"); s.run_for(0.4)
    n2 = passes_per_s()
    st = con(s, "stat")
    i0, i1, i2 = 48e6 / n0, 48e6 / n1, 48e6 / n2
    poll_s = (i1 - i0) * n1                       # instructions a second the running stream costs in this main loop
    cons_s = 48e6 - i1 * n2                       # ... and the consumer of all 384 000 samples a second on top
    ok(n0 > 200 and n1 > 200 and poll_s < 2.0e6, "main loop passes/s: closed %.0f, stream running %.0f: iqw_poll adds %.0f instructions a pass, %.2f M a second" % (n0, n1, i1 - i0, poll_s / 1e6), bad)
    ok(n >= 1000 and per_sample < 12, "iqw_read: %d frames, %.1f instructions per sample" % (n, per_sample), bad)
    ok("overruns 0" in st and "resyncs 0" in st and cons_s < 20e6, "with the pattern consumer: %.0f passes/s, %.1f M instructions a second (%.0f per sample): %s" % (n2, cons_s / 1e6, cons_s / 384000.0, st), bad)
    res = dict(passes_per_s_closed=round(n0), passes_per_s_stream=round(n1), passes_per_s_consumer=round(n2), insns_per_pass_closed=round(i0),
               poll_insns_per_pass=round(i1 - i0), poll_insns_per_s=round(poll_s), read_insns_per_sample=round(per_sample, 2),
               read_insns_per_s_384k=round(per_sample * 384000), read_cpu_pct_at_192mips=round(per_sample * 384000 / 192e6 * 100, 2),
               consumer_insns_per_s=round(cons_s), consumer_insns_per_sample=round(cons_s / 384000.0, 1))
    tb.common(s, bad)
    return dict(passed=not bad, bad=bad, **res)


def dcon(s, args=""):
    s.m.uc.mem_write(SCR, args.encode() + b"\0")
    s.m.call("datv_console", SCR, SCR + 0x100, 3000)
    return s.m.mem(SCR + 0x100, 3000).split(b"\0")[0].decode(errors="replace")


@test
def t_datv_decode():
    """the DVB-S receiver built into the firmware (main/datv, rtcore/datv.c) on the emulated Cortex-A9: the capture
    fixtures/dvbs_250k_r12_s8.raw.gz (main/datv/test/gen_capture: 250 kS/s, code rate 1/2, 384 kS/s int8 as wide mode 3 delivers it,
    Es/N0 8 dB, carrier +5 % of the symbol rate, clock +20 ppm, 80 packets sent) fed from memory gives the 44 transport-stream packets
    the host build gives, bit for bit (FNV-1a c0b8fb2b), none uncorrectable; instructions per input sample"""
    import gzip
    raw = gzip.open(os.path.join(HERE, "fixtures", "dvbs_250k_r12_s8.raw.gz"), "rb").read()
    s = session(); bad = []; m = s.m
    t = dcon(s, "mem 3 250000 12"); s.run_for(0.01)
    ok("OK" in t, "datv mem: %s" % t, bad)
    step = 4096; insns = 0.0                      # (2048 pairs a call: about 12 ms of the emulated CPU; the main loop runs in between)
    for i in range(0, len(raw), step):
        chunk = raw[i:i + step]
        m.uc.mem_write(BUF, chunk)
        c0 = m.cycles
        dcon(s, "feed %x %d" % (BUF, len(chunk) // 2))
        insns += (m.cycles - c0) / 8.0
        s.run_for(0.002)
    st = dcon(s, "stat")
    pk = num(st, "packets"); un = num(st, "uncorrectable")
    ok(pk == 44 and un == 0 and "hash c0b8fb2b" in st, "TS packets %s, uncorrectable %s (host: 44, 0, hash c0b8fb2b): %s" % (pk, un, st), bad)
    ok("lock TCSP" in st, "lock flags: %s" % st, bad)
    per = insns / (len(raw) / 2)
    ok(per < 500, "instructions per input sample: %.0f" % per, bad)
    tb.common(s, bad)
    return dict(passed=not bad, bad=bad, packets=pk, insns_per_sample=round(per), insns_per_s_384k=round(per * 384000), cpu_pct_at_192mips=round(per * 384000 / 192e6 * 100, 1), stat=st)


@test
def t_datv_rx():
    """`datv rx 250000 12` opens the wide stream in mode 3 (AB 03 with gain 4), `datv rx 125000` would take mode 2, 62500 mode 1;
    with no signal (zero samples) the receiver reports no lock, the AGC raises the FPGA gain, and `datv stop` closes the stream"""
    s = session(); bad = []; b = s.board
    t = dcon(s, "rx 250000 12")
    ok("OK" in t, "datv rx: %s" % t, bad)
    s.run_for(1.2)
    st = dcon(s, "stat"); wst = con(s, "stat")
    ok("ON (wide IQ stream)" in st and "384 kS/s" in st and "state RUN" in wst, "running: %s | %s" % (st, wst), bad)
    ab = ["%08x" % w for t_, w in b.wide.words]
    ok(ab[0] == "ab030480" and len(ab) >= 3 and all(a.startswith("ab03") for a in ab), "AB words (open with gain 4, then the AGC's steps up): %s" % ab[:8], bad)
    ok(num(st, "packets") == 0 and "lock TCSP" not in st, "no signal: %s" % st, bad)
    # The emulator's CPU is 48 MIPS (8 cycles an instruction); the receiver needs about 115 M instructions a second at 384 kS/s.
    # So here it cannot keep up and the wide stream drops the oldest samples (`lost`) - but the slices keep the DMA fed: no
    # overrun, no resync. (On the radio the project assumes 192 MIPS: main/datv/dvbs.h.)
    ok(num(wst, "overruns") == 0 and num(wst, "resyncs") == 0, "the receiver's slices keep the DMA fed: %s" % wst, bad)
    t = dcon(s, "stop"); s.run_for(0.1)
    ok("closed" in con(s, "stat") and b.wide.words[-1][1] == 0xAB000000, "after stop: %s" % con(s, "stat"), bad)
    dcon(s, "rx 125000"); s.run_for(0.2)
    ok("mode 2 " in con(s, "stat"), "datv rx 125000: %s" % con(s, "stat"), bad)
    dcon(s, "stop"); s.run_for(0.1)
    # 62.5 kS/s at 96 kS/s is about 29 M instructions a second: that fits the emulator's CPU - nothing may be lost
    dcon(s, "rx 62500 12"); s.run_for(2.0)
    w1 = con(s, "stat")
    ok("mode 1 " in w1 and "state RUN" in w1 and num(w1, "lost") == 0 and num(w1, "overruns") == 0, "datv rx 62500 for 2 s: %s" % w1, bad)
    dcon(s, "stop"); s.run_for(0.1)
    rx_errors_ok(s, bad); tb.common(s, bad)
    return dict(passed=not bad, bad=bad, stat=st, stat_62k5=w1)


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
        print("%s fw-iqw/%-22s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:3000]))
        sys.stdout.flush()
    print("TOTAL fw-iqw: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
