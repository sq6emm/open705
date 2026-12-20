#!/usr/bin/env python3
"""Emulation tests of the CPU audio paths (main/firmware/rtcore/apath.c, txa.c; rtcore/apath.h = FreeDV's interface; IF-DSP 27A words
7E 0C / 7E 0D, dsp/CONTRACT.md 7.2): suite `fw-apath`.

    scripts/dk.sh test python3 emu/fw/test_fw_apath.py [test ...]

Rig: emu/fw/test_fw_tx (the transmitter, the sub-CPU's hold, the IF-DSP link model) + emu/fw/iqrig.IqDsp (the IQ stream on SSIF3 with
the 7E 00 answer FE4F81AF; the debug word E000007C answered as 27A: bit 31 = the CPU audio paths) + the audio models of emu/diag
(SSIF0 / DMAC: s.board.audio.rx_source = what the IF-DSP sends on DCX_REC, s.board.audio.tx_words = what the CPU sends on DCR_PLAY).
The IF-DSP's own side of the paths (the microphone on DCX_REC, DCR_PLAY on the speaker) is checked on the SHARC model by
dsp/tools/apathcheck.py (dsp/check.sh step 18); here the CPU side: the words, the wire, the rates, the decimation and the queues.
This base has no FreeDV mode (main/firmware/fdv is on main v51, not on the unified branch): the four apath.h calls are driven
directly as FreeDV's transmit() / speaker() drive them (the firmware functions are called on the emulated CPU).
Tests:
  mic        keyed in USB (TX_ARM + PTT, the microphone the source): the first apath_mic_read joins the transmission (7E 02 01 00 +
             7E 0C 00 01), a 1 kHz tone on DCX_REC R comes back at 8 kS/s (every 6th frame: amplitude, frequency), apath_mic_ok = 1;
             apath_tx_write's samples on DCR_PLAY L; PTT off: 7E 0C 00 00 after the un-key, the next key-up is the microphone again
  rxplay     receiving with the IQ stream open: apath_rx_play of a 1 kHz tone at 8 kS/s -> 7E 0D 00 01, DCR_PLAY L carries it (48 kS/s,
             interpolated: crossings, peak), the queue limit (APATH_RXQ), apath_rx_mute -> 7E 0D 00 03 / 00 01; the IQ stream keeps
             running beside the playback (SSIF0 alone started: no SCUX reset) and after it; idle 400 ms -> 7E 0D 00 00 and the wire stops
  keyup      playing + muted, then a key-up: the playback stops (the IF-DSP cleared its bit), samples while keyed are dropped; after the
             un-key a new apath_rx_play sends 7E 0D 00 03 again (the mute kept)
  oldifdsp   an IF-DSP without the paths (E000007C = 0, as 25W): no 7E 0C / 7E 0D word, apath_rx_play taken and dropped, apath_mic_read
             silence (apath_mic_ok = 0)"""
import math, os, struct, sys, time, json
HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE); ROOT = os.path.dirname(EMU)
sys.path.insert(0, HERE)
import test_fw_boot as tb
import test_fw_tx as T
import rxrig, iqrig
import fwrig as F

TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
ok = tb.ok
SCRATCH = 0x205B0000                        # O705_RXA_AREA (reserved, unused): buffers for the calls
CAPS = 0xFE4F81AF                          # the transmit pair's 7E 00 answer (25W and 27A alike)
FS = 48000


def session(ap=True):
    """ap: the IF-DSP model answers the debug word E000007C as 27A (bit 31 = the CPU audio paths, vv / m of the last 7E 0D / 7E 0C);
    False: as 25W and older (0)"""
    r0 = rxrig.setup_rx
    box = {}
    def setup_rx(*a, **kw):
        inner = r0(*a, **kw)
        def setup(s): inner(s); box["iq"] = iqrig.IqDsp(s, caps=CAPS)
        setup.__module__ = "dsprig"
        return setup
    rxrig.setup_rx = setup_rx
    try: s, p = T.session()
    finally: rxrig.setup_rx = r0
    s.iq = box["iq"]
    st = dict(w0c=0, w0d=0)
    h = s.board.dspfpga.words; cb0 = h.cb
    def cb(w):
        cb0(w)
        if w >> 16 == 0x7E0C: st["w0c"] = w & 0xFF
        elif w >> 16 == 0x7E0D: st["w0d"] = w & 0xFF
        elif w == 0xE000007C: s.e0ans = (0x80000000 | st["w0d"] << 16 | st["w0c"]) if ap else 0
    h.cb = cb
    # (apath_cap_reset: whatever the firmware cached before this model's answer was hooked in is forgotten; it asks again at the first
    # apath use)
    s.m.call("apath_cap_reset"); s.run_for(0.3)
    return s, p


def mic_src(hz=1000.0, level=0.25):
    def src(ch, n0, n):
        out = []
        for i in range(n0, n0 + n):
            if ch != 0: out.append((0, 0)); continue
            v = (int(level * 0x7FFFFF * math.sin(2 * math.pi * hz * i / FS)) << 8) & 0xFFFFFFFF
            out.append((v, v))                  # (27A: both slots carry the sample)
        return out
    return src


def s16(w):
    v = (w >> 16) & 0xFFFF
    return v - 0x10000 if v & 0x8000 else v


def w7e(s, n0=0, sub=None): return [w for t, w in s.wlog[n0:] if w >> 24 == 0x7E and (sub is None or (w >> 16 & 0xFF) == sub)]
def allw(s, n0=0, sub=None): return [w for w in s.board.dspfpga.words[n0:] if w >> 24 == 0x7E and (sub is None or (w >> 16 & 0xFF) == sub)]
def hx(ws): return " ".join("%08x" % w for w in ws)
def call(s, fn, *a): return s.m.call(fn, *a)
def ival(v): return v - (1 << 32) if v & 0x80000000 else v
def describe(s):
    n = call(s, "apath_describe", SCRATCH + 0x8000, 700)
    return s.m.mem(SCRATCH + 0x8000, max(0, n)).decode(errors="replace")


def mic_read(s, rate=8000, total=4000, chunk=320, hb=None):
    got = []
    t0 = s.m.t()
    while len(got) < total and s.m.t() - t0 < 6.0:
        n = ival(call(s, "apath_mic_read", SCRATCH, chunk, rate))
        if n > 0: got += list(struct.unpack("<%dh" % n, s.m.mem(SCRATCH, 2 * n)))
        if hb: hb()
        s.run_for(0.02)
    return got


def rx_play(s, smp, rate=8000, chunk=400, hb=None):
    taken = 0; i = 0; t0 = s.m.t()
    while i < len(smp) and s.m.t() - t0 < 10.0:
        b = smp[i:i + chunk]
        s.m.uc.mem_write(SCRATCH + 0x1000, struct.pack("<%dh" % len(b), *b))
        k = ival(call(s, "apath_rx_play", SCRATCH + 0x1000, len(b), rate))
        i += max(k, 0); taken += max(k, 0)
        if hb: hb()
        s.run_for(0.02)
    return taken


def crossings(x): return sum(1 for a, b in zip(x, x[1:]) if a < 0 <= b)


def key(s, p, prime=True):
    if prime: call(s, "apath_rx_mute", 0); s.run_for(0.2)           # (as FreeDV starts: the first apath call, in receive - the IF-DSP is asked then)
    T.enable(p); s.run_for(0.3)
    p.call(F.SET_FREQ, F.freq(14100000)); p.call(F.SET_MODE, F.mode(F.MODE["USB"], 2)); s.run_for(0.5)
    st = T.arm(p, mode=F.MODE["USB"])[0]; st2 = T.ptt(p, 1)[0]; s.run_for(0.3)
    return st == F.OK and st2 == F.OK and T.sctxs(s)


@test
def t_mic():
    s, p = session(); bad = []
    s.board.audio.rx_source = mic_src(1000.0, 0.25)
    keyed = key(s, p)
    ok(keyed, "keyed in USB: sctxs %s" % T.sctxs(s), bad)
    n0 = len(s.wlog)
    ok(not w7e(s, 0, 0x0C), "no 7E 0C before apath_mic_read: %s" % hx(w7e(s, 0, 0x0C)), bad)
    got = mic_read(s, 8000, 4000, hb=lambda: p.call(F.TX_HEARTBEAT, b""))
    ws = w7e(s, n0)
    ok(0x7E020100 in ws and 0x7E0C0001 in ws, "apath_mic_read joined the transmission: words %s" % hx(ws), bad)
    ok(call(s, "apath_mic_ok") == 1, "apath_mic_ok = %d" % call(s, "apath_mic_ok"), bad)
    nz = [i for i, v in enumerate(got) if v]
    x = got[nz[0]:] if nz else []
    pk = max([abs(v) for v in x] or [0])
    zc = crossings(x)
    want = 0.25 * 32767
    am = math.sqrt(2.0 * sum(v * v for v in x) / max(len(x), 1))
    ok(len(x) >= 2000 and abs(am - want) <= 0.03 * want, "the tone back from DCX_REC R: %d samples, amplitude %.0f (sqrt 2 x rms; want %.0f +-3 %%)" % (len(x), am, want), bad)
    ok(abs(zc - len(x) / 8.0) <= 3, "1 kHz at 8 kS/s: %d crossings in %d samples (want %.0f: every 6th frame taken)" % (zc, len(x), len(x) / 8.0), bad)
    # 16 kS/s: every 3rd frame
    got16 = mic_read(s, 16000, 4000, hb=lambda: p.call(F.TX_HEARTBEAT, b""))
    x16 = got16[200:]
    ok(len(x16) > 2000 and abs(crossings(x16) - len(x16) / 16.0) <= 3, "16 kS/s: %d crossings in %d samples (want %.0f)" % (crossings(x16), len(x16), len(x16) / 16.0), bad)
    # the modem's samples on DCR_PLAY L
    k0 = len(s.board.audio.tx_words)
    tone = [int(8000 * math.sin(2 * math.pi * 600 * k / 8000.0)) for k in range(1600)]
    s.m.uc.mem_write(SCRATCH + 0x1000, struct.pack("<1600h", *tone))
    taken = ival(call(s, "apath_tx_write", SCRATCH + 0x1000, 1600, 8000))
    p.call(F.TX_HEARTBEAT, b""); s.run_for(0.4); p.call(F.TX_HEARTBEAT, b"")
    L = [s16(l) for k, l, r in s.board.audio.tx_words[k0:]]
    pk = max([abs(v) for v in L] or [0])
    ok(taken == 1600 and 15000 <= pk <= 16500, "apath_tx_write: taken %d, DCR_PLAY L peak %d (want 2 x 8000)" % (taken, pk), bad)
    T.ptt(p, 0); s.run_for(0.8)
    ws = w7e(s, n0)
    ok(not T.sctxs(s) and 0x7E0C0000 in ws and ws.index(0x7E0C0000) > ws.index(0x7E0C0001), "un-keyed, then 7E 0C 00 00: %s" % hx(ws), bad)
    n1 = len(s.wlog)
    T.ptt(p, 1); s.run_for(0.4); T.ptt(p, 0); s.run_for(0.4)
    w2 = w7e(s, n1)
    ok(0x7E020100 not in w2 and 0x7E0C0001 not in w2 and 0x7E020000 in w2, "the next key-up is the microphone's: %s" % hx(w2), bad)
    print("INFO fw-apath/mic: %s" % describe(s).replace("\n", " | "))
    return bad


@test
def t_rxplay():
    s, p = session(); bad = []
    st = p.call(F.STREAM_OPEN, struct.pack("<BBBxI", 3, 2, 2, 12000))[0]
    s.run_for(0.5)
    ring = lambda: struct.unpack("<9I", s.m.mem(0x20600000, 36))
    h0 = ring()[4]; t0 = s.m.t()
    ok(st == F.OK, "STREAM_OPEN IQ: %s" % st, bad)
    d0 = len(s.board.dspfpga.words); k0 = len(s.board.audio.tx_words)
    tone = [int(16384 * math.sin(2 * math.pi * 1000 * k / 8000.0)) for k in range(8000)]
    taken = rx_play(s, tone)
    s.run_for(0.05)
    ws = allw(s, d0, 0x0D)
    ok(taken == 8000 and ws[:1] == [0x7E0D0001], "apath_rx_play: taken %d, 7E 0D words %s (want 7E0D0001 first)" % (taken, hx(ws)), bad)
    L = [s16(l) for k, l, r in s.board.audio.tx_words[k0:]]
    R = [r for k, l, r in s.board.audio.tx_words[k0:]]
    nz = [i for i, v in enumerate(L) if v]
    x = L[nz[0]:nz[-1] + 1] if nz else []
    pk = max([abs(v) for v in x] or [0])
    zc = crossings(x)
    ok(len(x) > 30000 and 16000 <= pk <= 16400 and abs(zc - len(x) / 48.0) <= 4 and not any(R), "DCR_PLAY L: %d frames, peak %d (want 16384), %d crossings (want %.0f = 1 kHz at 48 kS/s), R slot 0" % (
        len(x), pk, zc, len(x) / 48.0), bad)
    h1 = ring()[4]; el = s.m.t() - t0
    ok(h1 - h0 >= 0.8 * el / 0.05, "the IQ stream ran beside the playback: %d sets in %.2f s (want >= 80 %% of one per 50 ms)" % (h1 - h0, el), bad)
    ok(any("beside the IQ stream" in l for l in s.ram_log().splitlines()), "the playback started SSIF0 alone (the IQ stream's pins / clock kept)", bad)
    d1 = len(s.board.dspfpga.words)
    call(s, "apath_rx_mute", 1); s.run_for(0.05)
    call(s, "apath_rx_mute", 0); s.run_for(0.05)
    ws = allw(s, d1, 0x0D)
    ok(ws[:2] == [0x7E0D0003, 0x7E0D0001], "apath_rx_mute 1 / 0 while playing: %s" % hx(ws), bad)
    s.run_for(1.0)
    n2 = len(s.board.audio.tx_words); s.run_for(0.3); n3 = len(s.board.audio.tx_words)
    ws = allw(s, d1, 0x0D)
    ok(ws[-1:] == [0x7E0D0000] and n3 == n2, "idle: %s, the wire stopped (%d -> %d frames)" % (hx(ws), n2, n3), bad)
    h2 = ring()[4]; s.run_for(0.5); h3 = ring()[4]
    ok(h3 - h2 >= 8, "the IQ stream runs on after the playback stopped: %d sets in 0.5 s" % (h3 - h2), bad)
    ok(not allw(s, 0, 0x0C), "no 7E 0C in receive: %s" % hx(allw(s, 0, 0x0C)), bad)
    # the queue limit: from idle, one call of 4000 samples takes exactly APATH_RXQ = 2048
    s.m.uc.mem_write(SCRATCH + 0x1000, struct.pack("<4000h", *tone[:4000]))
    k = ival(call(s, "apath_rx_play", SCRATCH + 0x1000, 4000, 8000))
    ok(k == 2048, "one call of 4000 samples from idle: %d taken (want 2048 = APATH_RXQ)" % k, bad)
    print("INFO fw-apath/rxplay: %s" % describe(s).replace("\n", " | "))
    return bad


@test
def t_keyup():
    s, p = session(); bad = []
    call(s, "apath_rx_mute", 1); s.run_for(0.05)
    d0 = len(s.board.dspfpga.words)
    tone = [int(8000 * math.sin(2 * math.pi * 700 * k / 8000.0)) for k in range(2400)]
    rx_play(s, tone)
    ok(allw(s, d0, 0x0D)[:1] == [0x7E0D0003], "muted playback: %s" % hx(allw(s, d0, 0x0D)), bad)
    keyed = key(s, p, prime=False)
    ok(keyed and not call(s, "txa_play_running"), "keyed: the playback stopped (running %d)" % call(s, "txa_play_running"), bad)
    dr0 = s.u32("apath_rx_dropped")
    s.m.uc.mem_write(SCRATCH + 0x1000, struct.pack("<400h", *tone[:400]))
    r = ival(call(s, "apath_rx_play", SCRATCH + 0x1000, 400, 8000))
    ok(r == 400 and s.u32("apath_rx_dropped") - dr0 == 400, "apath_rx_play while keyed: %d taken and dropped (%d)" % (r, s.u32("apath_rx_dropped") - dr0), bad)
    T.ptt(p, 0); s.run_for(0.8)
    d1 = len(s.board.dspfpga.words)
    rx_play(s, tone)
    ws = allw(s, d1, 0x0D)
    ok(not T.sctxs(s) and ws[:1] == [0x7E0D0003], "after the transmission: %s (want 7E0D0003: the mute kept, the playback on again)" % hx(ws), bad)
    return bad


@test
def t_oldifdsp():
    s, p = session(ap=False); bad = []
    d0 = len(s.board.dspfpga.words); k0 = len(s.board.audio.tx_words)
    tone = [int(8000 * math.sin(2 * math.pi * 700 * k / 8000.0)) for k in range(800)]
    taken = rx_play(s, tone)
    call(s, "apath_rx_mute", 1); s.run_for(0.2)
    ok(taken == 800 and s.u32("apath_rx_dropped") >= 800 and not allw(s, d0, 0x0D) and len(s.board.audio.tx_words) == k0,
       "no capability bit 14: taken %d, dropped %d, 7E 0D words %s, DCR_PLAY frames %d" % (taken, s.u32("apath_rx_dropped"), hx(allw(s, d0, 0x0D)), len(s.board.audio.tx_words) - k0), bad)
    s.board.audio.rx_source = mic_src(1000.0, 0.25)
    keyed = key(s, p)
    got = mic_read(s, 8000, 1600, hb=lambda: p.call(F.TX_HEARTBEAT, b""))
    ok(keyed and len(got) > 800 and not any(got) and call(s, "apath_mic_ok") == 0 and not allw(s, 0, 0x0C), "mic: %d samples, all 0 %s, apath_mic_ok %d, 7E 0C %s" % (
        len(got), not any(got), call(s, "apath_mic_ok"), hx(allw(s, 0, 0x0C))), bad)
    ok(any("no microphone path" in l for l in s.ram_log().splitlines()), "logged once: no microphone path", bad)
    T.ptt(p, 0); s.run_for(0.5)
    return bad


def main(argv):
    names = argv or list(TESTS)
    fails = 0
    for n in names:
        t0 = time.time()
        try: bad = TESTS[n]()
        except Exception as e:
            import traceback; traceback.print_exc(); bad = ["exception %s: %s" % (type(e).__name__, e)]
        fails += bool(bad)
        print("%s fw-apath/%-12s %s" % ("PASS" if not bad else "FAIL", n, json.dumps(dict(bad=bad, secs=round(time.time() - t0, 1)), default=str)[:3000]))
        sys.stdout.flush()
    print("TOTAL fw-apath: %d/%d passed" % (len(names) - fails, len(names)))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
