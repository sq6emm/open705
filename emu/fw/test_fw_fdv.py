#!/usr/bin/env python3
"""Emulation tests of the FreeDV digital-voice mode of the product firmware (main/firmware/fdv/, app/fdview.c, rtcore/apath_stub.c;
docs/FREEDV.md): group `fw`, suite `fw-fdv`.

    scripts/dk.sh test python3 emu/fw/test_fw_fdv.py [test ...]          (FW_FWM / FW_BUILD: another image)

Fixtures emu/fw/fixtures/fdv/ (emu/fw/fdvgen.sh, made with UPSTREAM codec2 1.3.0 freedv_tx / freedv_rx): the modem signal of each mode
(tx_<mode>, the speech of codec2's hts1a.raw, upstream's text "cq cq cq hello world"), upstream's decode of it (rx_<mode>), test
frames (tf_<mode>), the speech (speech.s16.gz).
RX: the rig plays the IF-DSP's side of the IQ stream itself, as fw-digi does (digigen.iq12: the 8 kS/s modem audio as 12 kS/s IQ
above the dial = USB, stream mode-2 words set by set, one 50 ms set per 50 ms of virtual time, straight into the IQ ring); the
firmware's FreeDV glue takes the ring -> deframer -> the DIGI front end -> the engine -> speech into the PCM-path stub
(apath_stub.rx ring, drained by the rig). TX: the operator keys the transmitter through the normal gates (the application's TX key,
txenable, TX_ARM / PTT of the RT-core); the rig feeds the speech into the stub's microphone ring; the stub's TX ring = the modem
samples handed to apath_tx_write.
The image runs at CYC_PER_INSN = 2 (192 MIPS, the radio's CPU): the glue's own microsecond figures are the CPU per frame on the target.
Cases: interface (fdv_start / stop, refusals, the console, the DIGI decoders and FreeDV exclusive), rx_700d / rx_700e / rx_1600
(sync, the received text, the speech handed to the stub against upstream's decode of the same signal: the same speech, aligned,
exact samples counted; the receiver's own audio muted), ber_700d / ber_700e / ber_1600 (test frames: 0 bit errors), tx_700d /
tx_700e / tx_1600 (PTT by the application's TX key: the modem samples handed to apath_tx_write == upstream's freedv_tx output
bit for bit; un-keyed = no more samples), tx_gate (TX not enabled: the key refused, no modem sample), fault (a codec2 assertion
inside the engine: dropped, re-opened, the radio keeps running), ui (the MODE sheet's FreeDV tile -> the FDV screen, USB, the
submode label, back home = FreeDV off; 20261225: the cycle reaches RADE V2); rx_radev2 / tx_radev2 (RADE V2, module RADE,
fixtures from the A9 harness emu/fw/radegen.sh: sync, SNR, the speech envelope against the harness, bounded passes, own stacks / the modem
samples bit for bit the harness's); bench_rade (`fdv bench rade`, docs/FREEDV_RADE.md)."""
import gzip, json, os, re, struct, sys, time
HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE); ROOT = os.path.dirname(EMU)
sys.path.insert(0, HERE); sys.path.insert(0, os.path.join(ROOT, "tools"))
import test_fw_boot as tb
import test_fw_console as tc
import fwrig as F
import digigen as G
import rig

rig.CYC_PER_INSN = int(os.environ.get("FDV_CYC_PER_INSN", "2"))
TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
ok = tb.ok
FIX = os.path.join(HERE, "fixtures", "fdv")
META = json.load(open(os.path.join(FIX, "fdv.json")))
MODES = {"700D": 0, "700E": 1, "1600": 2, "RADEV2": 3}        # (20261225: RADE V2 = fdv.h FDV_RADE2, module RADE)
SC_FDV = 21                                        # main/firmware/app/ui.h: the screen after DGIMG (20261219 merge: DGSUB 19, DGIMG 20, FDV 21)
IQ = 0x20600000
CHUNK = 200000
RING = 8192                                        # rtcore/apath.h APATH_STUB_RING
HDR = 19 * 4                                       # struct apath_stub: 19 words, then tx[], rx[], mic[]
A_TXH, A_TXT, A_TXD, A_RXH, A_RXT, A_RXD, A_MICH, A_MICT = 4, 8, 12, 16, 20, 24, 28, 32
A_MUTE, A_TXCALLS = 48, 56


def load(name):
    raw = gzip.open(os.path.join(FIX, name + ".s16.gz")).read()
    return list(struct.unpack("<%dh" % (len(raw) // 2), raw))


def run_until_t(s, t_end):
    m = s.m
    if m.t() >= t_end: return
    m.run(until=lambda: m.t() >= t_end or s.wdt_reset_at is not None, chunk=CHUNK, max_seconds=100000)


def u32(s, a): return struct.unpack("<I", s.m.mem(a, 4))[0]
def w32(s, a, v): s.m.uc.mem_write(a, struct.pack("<I", v & 0xFFFFFFFF))
def scr(s):                                        # the screen's name (ui_scr_name[ui_cur])
    p = u32(s, s.syms["ui_scr_name"] + 4 * s.u32("ui_cur"))
    return s.m.mem(p, 12).split(b"\0")[0].decode()


class Stub:
    """20261219 (the APRS merge: rtcore/apath.c, the REAL PCM paths, replaces apath_stub.c): the same view for the tests, taken at the
    real interface - tx = the samples FreeDV handed to apath_tx_write as they stand in the transmit sample ring (O705_TXA_AREA; apath
    doubles them, +6 dB, saturating - tx_case compares with upstream's samples doubled the same way), rx = what it handed to apath_rx_play (a hook: the real function drops
    them - no CPU audio to the speaker with IF-DSP 25U), mute = the last apath_rx_mute, txcalls = apath_tx_write calls, the microphone
    = apath_mic_read answered from mic_put's queue (a hook: IF-DSP 25U does not put the microphone on DCX_REC yet)"""
    def __init__(self, s):
        from unicorn import UC_HOOK_CODE
        from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_LR, UC_ARM_REG_PC
        self.s = s; self.tx, self.rx = [], []; self.mute = 0; self.txcalls = 0; self.mic = []; self.idx = 0
        def at(name, fn): a = s.syms[name] & ~1; s.m.uc.hook_add(UC_HOOK_CODE, fn, None, a, a)
        def rx_play(uc, addr, size, ud):
            p, n = uc.reg_read(UC_ARM_REG_R0), uc.reg_read(UC_ARM_REG_R1)
            if 0 < n < 100000: self.rx += struct.unpack("<%dh" % n, bytes(uc.mem_read(p, 2 * n)))
        def rx_mute(uc, addr, size, ud): self.mute = 1 if uc.reg_read(UC_ARM_REG_R0) else 0
        def tx_write(uc, addr, size, ud): self.txcalls += 1
        at("apath_rx_play", rx_play); at("apath_rx_mute", rx_mute); at("apath_tx_write", tx_write)
        s.m.call("apath_mic_inject", 0x205B0000, 0)                   # (the queue is the test's from now on: no DCX_REC samples, as the old hook's empty answer)
        # (20261220: the microphone through the firmware's apath_mic_inject - the code hook that faked apath_mic_read's return was not
        #  honoured inside every translation block: on v69 the real body ran with s = 0, a data abort, tx_1600 sent nothing)
    def poll(self):
        s = self.s; a = 0x20580000                                  # O705_TXA_AREA: magic, fmt, rate, n, head, eos, tail, ...
        magic, fmt, rate, n, head = struct.unpack("<5I", s.m.mem(a, 20))
        if magic != 0x41545837 or not n: return                    # (O705_TXA_MAGIC)
        if head < self.idx: self.idx = 0                            # (opened again: from its start)
        while self.idx < head:
            i = self.idx % n; k = min(head - self.idx, n - i)
            self.tx += list(struct.unpack("<%dh" % k, s.m.mem(a + 64 + 2 * i, 2 * k)))
            self.idx += k
    def mic_room(self): return self.s.m.call("apath_mic_room")
    def mic_put(self, pcm):
        pcm = list(pcm)
        while pcm:
            k = min(len(pcm), 2048)
            self.s.m.uc.mem_write(0x205B0000, struct.pack("<%dh" % k, *pcm[:k]))       # (O705_RXA_AREA, reserved: the call's buffer)
            n = self.s.m.call("apath_mic_inject", 0x205B0000, k)
            if not n: break
            pcm = pcm[n:]
    def u(self, off): return {A_MUTE: self.mute, A_TXCALLS: self.txcalls}[off]


class _OldStub:
    """(the apath_stub.c rig, before 20261219; kept for reference)"""
    def __init__(self, s):
        self.s, self.a = s, s.syms["apath_stub"]; self.tx, self.rx = [], []
    def _drain(self, h, t, off):
        s, a = self.s, self.a
        head, tail = u32(s, a + h), u32(s, a + t)
        n = (head - tail) & 0xFFFFFFFF
        out = []
        while n:
            i = tail % RING; k = min(n, RING - i)
            out += struct.unpack("<%dh" % k, s.m.mem(a + HDR + off + 2 * i, 2 * k))
            tail = (tail + k) & 0xFFFFFFFF; n -= k
        w32(s, a + t, tail)
        return out
    def poll(self):
        self.tx += self._drain(A_TXH, A_TXT, 0); self.rx += self._drain(A_RXH, A_RXT, 2 * RING)
    def mic_room(self): return RING - ((u32(self.s, self.a + A_MICH) - u32(self.s, self.a + A_MICT)) & 0xFFFFFFFF)
    def mic_put(self, pcm):
        s, a = self.s, self.a
        h = u32(s, a + A_MICH)
        for k in range(0, len(pcm), 256):
            blk = pcm[k:k + 256]; i = h % RING
            if i + len(blk) > RING: blk = blk[:RING - i]
            s.m.uc.mem_write(a + HDR + 4 * RING + 2 * i, struct.pack("<%dh" % len(blk), *blk))
            h = (h + len(blk)) & 0xFFFFFFFF
            if len(blk) < len(pcm[k:k + 256]):
                rest = pcm[k + len(blk):k + 256]
                s.m.uc.mem_write(a + HDR + 4 * RING, struct.pack("<%dh" % len(rest), *rest)); h = (h + len(rest)) & 0xFFFFFFFF
        w32(s, a + A_MICH, h)
    def u(self, off): return u32(self.s, self.a + off)


class IqPlayer:
    """the IF-DSP + SSIF5 DMA side of the IQ stream (as test_fw_digi.Stream): 8 kS/s audio -> 12 kS/s IQ (USB, above the dial) ->
    mode-2 words, one 4800-word set per 50 ms of virtual time into the ring at O705_IQ_AREA"""
    def __init__(self, s, audio):
        self.s = s
        self.pairs = G.iq12(audio)
        self.n = 0; self.seq = 0
        self.head = u32(s, IQ + 16)
        self.t0 = s.m.t(); self.cal_t = s.m.t(); self.cal_ms = s.m.call("ms_now")
    def done(self): return self.n * 600 >= len(self.pairs)
    def push(self):
        m = self.s.m; uc = m.uc
        k = self.n * 600
        p = self.pairs[k:k + 600]
        p = p + [(0, 0)] * (600 - len(p))
        w, self.seq = G.words(p, self.seq)
        h = self.head
        uc.mem_write(IQ + 128 + (h % 16) * 19200, w)
        clk = int(self.cal_ms + (self.t0 + (self.n + 1) * 0.05 - self.cal_t) * 1000.0) & 0xFFFFFFFF
        uc.mem_write(IQ + 64 + (h % 16) * 4, struct.pack("<I", clk))
        self.head = h + 1
        tail = u32(self.s, IQ + 20)
        if h + 1 - tail > 16:
            w32(self.s, IQ + 20, h + 1 - 16); w32(self.s, IQ + 24, u32(self.s, IQ + 24) + 1)
        w32(self.s, IQ + 16, self.head)
        w32(self.s, IQ + 32, u32(self.s, IQ + 32) + 4800)
        self.n += 1
    def run(self, seconds, every=None):
        t_end = self.s.m.t() + seconds
        while True:
            t_next = self.t0 + (self.n + 1) * 0.05
            if t_next > t_end: run_until_t(self.s, t_end); return
            run_until_t(self.s, t_next)
            if self.s.wdt_reset_at is not None: return
            self.push()
            if every: every()


def fdv(s, line=""):
    if not s.h: tc.connect(s)
    return tc.cmd(s, ("fdv " + line).strip())


def status(s):
    r = fdv(s, "status")
    d = {"raw": r[-1200:]}
    for k, rx in (("sync", r"sync (\d+)"), ("frames", r"frames (\d+) \(sync (\d+), bad (\d+)\)"), ("ber", r"ber (\d+) ppm \((\d+)/(\d+)\)"),
                  ("speech", r"speech (\d+) \(lost (\d+)\)"), ("tx", r"tx frames (\d+), modem (\d+), mic (\d+)"),
                  ("rxus", r"rx us max (\d+) avg (\d+)"), ("txus", r"tx us max (\d+) avg (\d+)"), ("heap", r"heap (\d+) of (\d+)"),
                  ("faults", r"faults (\d+)"), ("text", r"text '([^']*)'"), ("state", r"fdv: \S+ ([a-zA-Z ]+?),")):
        g = re.search(rx, r)
        if g: d[k] = g.groups() if len(g.groups()) > 1 else g[1]
    return d


def align(want, got, win=400):
    """the offset of `want` (upstream's speech) in `got` (the stub's): an exact window from want's synced middle found in got; then
    (offset, samples compared, samples equal) over the overlap from that window on"""
    nz = [i for i in range(len(want)) if want[i]]
    if not nz: return None
    for start in range(len(want) // 2, nz[0], -win):
        key = struct.pack("<%dh" % win, *want[start:start + win])
        pos = struct.pack("<%dh" % len(got), *got).find(key)
        if pos >= 0 and pos % 2 == 0:
            off = pos // 2 - start
            lo = max(nz[0], -off, 0); hi = min(len(want), len(got) - off)
            eq = sum(1 for i in range(lo, hi) if want[i] == got[i + off])
            return off, hi - lo, eq
    return None


def env_match(want, got, blk=160):
    """the 20 ms energy envelopes of two speech signals: (lag in blocks, correlation coefficient) at the best lag. 1600's decoder runs
    on every unsquelched frame (upstream's file run: from sample 0, squelch off; the firmware: after 0.1 s of silence, squelch on), so
    its phase memory differs and the samples are not the same; the speech is (the envelope, frame by frame)"""
    def env(x): return [sum(v * v for v in x[i:i + blk]) ** 0.5 for i in range(0, len(x) - blk, blk)]
    a, b = env(want), env(got)
    best = (0, -1.0)
    for lag in range(-len(a) // 2, len(b) - len(a) // 2):
        pairs = [(a[i], b[i + lag]) for i in range(len(a)) if 0 <= i + lag < len(b)]
        if len(pairs) < len(a) // 2: continue
        n = len(pairs); ma = sum(p[0] for p in pairs) / n; mb = sum(p[1] for p in pairs) / n
        sab = sum((p[0] - ma) * (p[1] - mb) for p in pairs); saa = sum((p[0] - ma) ** 2 for p in pairs); sbb = sum((p[1] - mb) ** 2 for p in pairs)
        r = sab / (saa * sbb) ** 0.5 if saa and sbb else 0.0
        if r > best[1]: best = (lag, r)
    return best


def engine_open(s, limit=2.0, mod="FDV"):
    """20261219 (docs/MODULES.md): codec2 + the engine are the loadable module FDV - fdv_start returns at once and the engine opens
    when the module is loaded (~0.2 s at 192 MIPS), as the operator sees it on the FDV screen; the signal starts after that"""
    t_end = s.m.t() + limit
    while s.m.t() < t_end:
        if "module %s loaded" % mod in s.ram_log()[-4000:]: return True
        s.run_for(0.02)
    return False


def setup(boot_settle=2.5, s=None):
    s = s or tb.session()
    if not s.h: tc.connect(s)                          # (the USB console first: plugged late, the image did not pull D+ up in time)
    run_until_t(s, s.m.t() + boot_settle)            # confirm(), MMU on
    return s


@test
def t_interface():
    """fdv.h: fdv_start refuses a bad mode (-1), starts 700D (state waiting for IQ, the receiver's audio muted at the stub); the `fdv`
    console (status, sql, text, test, off) ends with =DONE; FreeDV and the DIGI decoders exclusive (fdv_start stops dg, dg_start stops
    FreeDV: one IQ ring consumer, one arena); fdv_stop un-mutes"""
    s = setup(); bad = []; c = s.m.call; st = Stub(s)
    ok("apath_tx_write" in s.syms and "apath_stub" not in s.syms, "the real PCM paths (rtcore/apath.c) are in the image", bad)
    ok(c("fdv_start", 7) != 0 and c("fdv_start", 4) != 0 and c("fdv_start", 0xFFFFFFFF) != 0, "fdv_start bad mode", bad)
    ok(c("fdv_start", 0) == 0 and c("fdv_running") == 1 and st.u(A_MUTE) == 1, "fdv_start 700D: running %d mute %d" % (c("fdv_running"), st.u(A_MUTE)), bad)
    tc.connect(s)
    res = {k: fdv(s, k) for k in ("status", "sql -3.5", "sql off", "text SQ6EMM open705", "test on", "test off")}
    ok("fdv: 700D" in res["status"] and "=DONE" in res["status"], "status %r" % res["status"][-300:], bad)
    ok("squelch on -3.5 dB" in res["sql -3.5"] and "squelch off" in res["sql off"] and "TX text 'SQ6EMM open705'" in res["text SQ6EMM open705"], "console %s" % res, bad)
    ok("test frames on" in res["test on"] and "test frames off" in res["test off"], "test %s" % res, bad)
    r = fdv(s, "on RADEV2")                          # (20261225: RADE V2 from the console; the modes list names it)
    ok("fdv: RADEV2 on" in r and c("fdv_running") == 1 and "RADEV2" in fdv(s, "on X"), "fdv on RADEV2: %r" % r[-200:], bad)
    c("fdv_start", 0)
    ok(c("dg_start", 1, 0) == 0 and c("fdv_running") == 0, "dg_start did not stop FreeDV: running %d" % c("fdv_running"), bad)
    ok(c("fdv_start", 1) == 0 and c("fdv_running") == 1, "fdv_start 700E after DIGI", bad)
    d = tc.cmd(s, "digi stat")
    ok("mode off" in d or "state off" in d or "off" in d.split("\n")[0], "digi still running beside FreeDV: %r" % d[-200:], bad)
    c("fdv_stop")
    ok(c("fdv_running") == 0 and st.u(A_MUTE) == 0, "fdv_stop: running %d mute %d" % (c("fdv_running"), st.u(A_MUTE)), bad)
    tc.clean(s, bad); tb.common(s, bad)
    return dict(passed=not bad, bad=bad)


def rx_case(mode, testframes=False):
    s = setup(); bad = []; st = Stub(s)
    m = MODES[mode]; meta = META[mode]
    ok(s.m.call("fdv_start", m) == 0, "fdv_start %s" % mode, bad)
    ok(engine_open(s), "%s: module FDV not loaded" % mode, bad)
    if testframes: fdv(s, "test on")
    sig = load(("tf_" if testframes else "tx_") + mode)
    # 0.1 s of silence before (not more: half a second of digital zeros winds the front end's gain up and the signal's first 8 ms clip -
    # bit errors in the first synced frame; a receiver always has noise), after: nothing for the BER (frames after the signal count
    # errors while the demodulator still holds sync), 0.5 s for the speech (the decoder's last frames)
    audio = [0] * 800 + sig + ([] if testframes else [0] * 4000)
    p = IqPlayer(s, audio)
    w0 = time.time()
    p.run(len(audio) / 8000.0 + (0.0 if testframes else 0.3), every=st.poll)
    st.poll()
    s.run_for(0.1); st.poll()   # (20261219: the IQ sets already in the ring are processed - no new signal is fed; the count depended on the
                                #  main loop's phase at the last set: 130 / 133 sync frames of 1600 between two builds with the same decoder)
    d = status(s)
    out = dict(mode=mode, wall_s=round(time.time() - w0, 1), status=d.get("raw", "")[-700:], rx_us=d.get("rxus"), heap=d.get("heap"))
    fr = d.get("frames", ("0", "0", "0"))
    ok(int(fr[1]) >= meta["sync_frames"] - 3, "%s: sync frames %s (upstream %d of %d): %s" % (mode, fr, meta["sync_frames"], meta["frames"], d.get("raw", "")[-500:]), bad)
    ok(st.u(A_MUTE) == 1, "receiver audio not muted", bad)
    if testframes:
        b = d.get("ber", ("1", "0", "0"))
        ok(int(b[1]) == 0 and int(b[2]) >= 1000, "%s test frames: errors %s of %s bits (upstream: %s)" % (mode, b[1], b[2], meta["ber"]), bad)
        out["ber"] = b
    else:
        want = load("rx_" + mode)
        lag, r = env_match(want, st.rx)
        out["speech"] = dict(samples=len(st.rx), envelope_lag=lag, envelope_r=round(r, 4))
        ok(r >= 0.95, "%s speech: the 20 ms energy envelope of what apath_rx_play got against upstream's decode: r %.3f (lag %d)" % (mode, r, lag), bad)
        al = align(want, st.rx)
        if al: out["speech"].update(offset=al[0], compared=al[1], equal=al[2])
        if mode != "1600":                           # OFDM: the decoder starts on the first synced frame as upstream's -> the same samples
            ok(al is not None and al[1] >= len(want) // 2 and al[2] >= al[1] * 0.98, "%s speech: exact samples %s (offset, compared, equal)" % (mode, al), bad)
        ok("cq cq" in d.get("text", ""), "%s text %r (upstream %r)" % (mode, d.get("text"), meta["text"]), bad)
        out["text"] = d.get("text")
    tc.clean(s, bad); tb.common(s, bad)
    out.update(passed=not bad, bad=bad)
    return out


@test
def t_rx_700d(): return rx_case("700D")
@test
def t_rx_700e(): return rx_case("700E")
@test
def t_rx_1600(): return rx_case("1600")
@test
def t_ber_700d(): return rx_case("700D", True)
@test
def t_ber_700e(): return rx_case("700E", True)
@test
def t_ber_1600(): return rx_case("1600", True)


def rade_weights(s, what, limit=6.0):
    """module RADE copies the decoder's / the encoder's int8 weights (1.9 / 1.2 MB, data entries RADEDEC / RADEENC of the module
    directory) from the flash a slice a pass, SHA-256 checked: until then the receiver drops the audio / the transmitter queues"""
    t_end = s.m.t() + limit
    while s.m.t() < t_end:
        if "RADE V2 %s weights loaded" % what in s.ram_log()[-4000:]: return True
        s.run_for(0.05)
    return False


@test
def t_rx_radev2():
    """RADE V2 (docs/FREEDV_RADE.md section 12): fdv_start(FDV_RADE2) loads module RADE, its decoder weights come in from the
    module directory (SHA-256 checked); the modem signal of tx_RADEV2 (6 s of speech, made by rade_c's V2 transmitter on the A9 harness,
    emu/fw/radegen.sh) played as USB audio through the IQ stream: the receiver syncs, reports an SNR, the mini-FARGAN's 16 kS/s speech
    goes to apath_rx_play and matches the harness's decode of the same signal (rx_RADEV2) in its 20 ms energy envelope; the work stays
    bounded per main-loop pass (the glue's one work call: rx us max) and the SVC stack is not used for it (own stacks)"""
    s = setup(); bad = []; st = Stub(s)
    from unicorn.arm_const import UC_ARM_REG_SP
    STK_LO = 0x209F0000                                # main/firmware/link.ld: the SVC stack (44 KiB)
    fill_to = STK_LO + 24 * 1024
    s.m.uc.mem_write(STK_LO, b"\x5a\xa5\x5a\xa5" * ((fill_to - STK_LO) // 4))
    ok(s.m.call("fdv_start", 3) == 0, "fdv_start RADEV2", bad)
    ok(engine_open(s, 4.0, "RADE"), "module RADE not loaded: %s" % s.ram_log()[-500:], bad)
    ok(rade_weights(s, "decoder"), "decoder weights not loaded: %s" % s.ram_log()[-500:], bad)
    ld = re.search(r"RADE V2 decoder weights loaded, (\d+) bytes in (\d+) ms", s.ram_log())
    audio = [0] * 800 + load("tx_RADEV2") + [0] * 8000
    p = IqPlayer(s, audio)
    w0 = time.time()
    p.run(4.0, every=st.poll)                        # (the SNR in the middle of the signal: rade_rx_v2 estimates it every symbol)
    mid = status(s)
    p.run(len(audio) / 8000.0 - 4.0 + 0.3, every=st.poll)
    s.run_for(0.2); st.poll()
    d = status(s)
    raw = s.m.mem(STK_LO, fill_to - STK_LO)
    low = next((i for i in range(0, len(raw), 4) if raw[i:i + 4] != b"\x5a\xa5\x5a\xa5"), len(raw))
    stk = 0x209FB000 - (STK_LO + low)
    fr = d.get("frames", ("0", "0", "0")); rxus = d.get("rxus", ("0", "0"))
    snr = re.search(r"snr (-?[\d.]+) dB", mid.get("raw", ""))
    want = load("rx_RADEV2")
    lag, r = env_match(want, st.rx, blk=320)
    out = dict(wall_s=round(time.time() - w0, 1), status=d.get("raw", "")[-600:], speech=len(st.rx), want=len(want), envelope_lag=lag,
               envelope_r=round(r, 4), snr=snr and snr[1], rx_us=rxus, svc_stack=stk, weights=ld and ld.groups())
    ok(int(fr[1]) >= 200, "sync symbols %s (the harness: 285 of 299 on the complex signal): %s" % (fr, d.get("raw", "")[-500:]), bad)
    ok(snr is not None and float(snr[1]) >= 10.0, "SNR %s on a clean signal" % (snr and snr[1]), bad)
    ok(len(st.rx) >= 0.8 * len(want), "speech samples %d (harness %d)" % (len(st.rx), len(want)), bad)
    ok(r >= 0.9, "RADE V2 speech: envelope r %.3f (lag %d) against the harness's decode" % (r, lag), bad)
    ok(int(rxus[0]) <= 30000, "longest work call %s us (one main-loop pass; the watchdog allows 80 ms)" % rxus[0], bad)
    ok(stk <= 40 * 1024, "SVC stack used %d of 45056 bytes (the module runs its calls on its own stacks)" % stk, bad)
    ok(st.u(A_MUTE) == 1, "receiver audio not muted", bad)
    tc.clean(s, bad); tb.common(s, bad)
    out.update(passed=not bad, bad=bad)
    return out


def tx_session():
    import test_fw_tx as tt
    s, p = tt.session(); return s, p, tt


def tx_case(mode, enable=True):
    """the FDV screen, the TX key (PTT through the application and the RT-core's gates), the speech in the microphone ring"""
    s, p, tt = tx_session(); bad = []; st = Stub(s)
    import uirig as U
    p.call(F.SET_FREQ, F.freq(14236000)); s.run_for(0.3)
    if enable: tt.enable(p); s.run_for(0.3)
    rade = mode == "RADEV2"                            # (20261225: module RADE, 16 kS/s speech; the encoder's weights come in at the key)
    ok(s.m.call("fdv_start", MODES[mode]) == 0, "fdv_start", bad)
    ok(engine_open(s, 4.0 if rade else 2.0, "RADE" if rade else "FDV"), "module not loaded", bad)
    tc.connect(s)
    fdv(s, "text cq cq cq hello world")
    s.m.call("ui_go", SC_FDV)                       # the FDV screen: its TX label is SCOPE's (tap = TX, the normal path)
    s.run_for(0.3)
    ok(scr(s) == "FDV", "screen %s" % scr(s), bad)
    U.tap(s, 454, 11, after=0.2)
    t0 = s.m.t()
    s.m.run(until=lambda: (tt.sctxs(s) and tt.i32(s, "rad_tx_st") == 2) or s.m.t() - t0 > 4.0, chunk=20000, max_seconds=600)
    if enable: s.run_for(0.2)                          # (the application tells the glue at its next pass: fdv_tx(1) drops older microphone samples)
    sp = load("speech16" if rade else "speech")
    k = 0
    if enable:
        ok(tt.sctxs(s) and tt.i32(s, "rad_tx_st") == 2, "TX key: not keyed (msg %r)" % U.msg(s), bad)
        t_end = s.m.t() + len(sp) / (16000.0 if rade else 8000.0) + (2.0 if rade else 1.0)
        while s.m.t() < t_end:
            room = st.mic_room()
            if room > 512 and k < len(sp): n = min(room - 256, len(sp) - k, 2048); st.mic_put(sp[k:k + n]); k += n
            s.run_for(0.05); st.poll()
        U.tap(s, 454, 11, after=0.5); st.poll()
        n_after = len(st.tx); s.run_for(0.5); st.poll()
        ok(not tt.sctxs(s), "still keyed after the second tap", bad)
        ok(len(st.tx) == n_after, "modem samples after un-keying: %d" % (len(st.tx) - n_after), bad)
        want = [max(-32768, min(32767, 2 * v)) for v in load("tx_" + mode)]   # (20261219: as rtcore/apath.c puts them in the ring: x2, saturating)
        got = st.tx[:len(want)]
        diff = sum(1 for a, b in zip(want, got) if a != b)
        if rade:                                   # (the A9 harness's transmitter = the same code: the same samples expected; the
            ok(len(got) == len(want) and diff == 0, "%s: %d modem samples handed to apath_tx_write, %d of the harness's %d, %d differ" %   #  firmware sends no EOO frame at un-keying)
               (mode, len(st.tx), len(got), len(want), diff), bad)
            ok("RADE V2 encoder weights loaded" in s.ram_log(), "encoder weights: %s" % s.ram_log()[-400:], bad)
        else:
            ok(len(got) == len(want) and diff == 0, "%s: %d modem samples handed to apath_tx_write, %d of upstream's %d, %d differ" % (mode, len(st.tx), len(got), len(want), diff), bad)
        d = status(s)
        out = dict(mode=mode, modem=len(st.tx), want=len(want), differ=diff, tx_us=d.get("txus"), tx=d.get("tx"))
    else:
        s.run_for(1.0); st.poll()
        ok(not tt.sctxs(s) and U.msg(s).startswith("TX disabled"), "TX key without txenable: keyed %s msg %r" % (tt.sctxs(s), U.msg(s)), bad)
        st.mic_put(sp[:4000]); s.run_for(1.0); st.poll()
        ok(len(st.tx) == 0 and st.u(A_TXCALLS) == 0, "modem samples without TX: %d (calls %d)" % (len(st.tx), st.u(A_TXCALLS)), bad)
        out = dict(mode=mode, modem=len(st.tx), msg=U.msg(s))
    out.update(passed=not bad, bad=bad)
    return out


@test
def t_tx_700d(): return tx_case("700D")
@test
def t_tx_700e(): return tx_case("700E")
@test
def t_tx_1600(): return tx_case("1600")
@test
def t_tx_radev2(): return tx_case("RADEV2")
@test
def t_tx_gate(): return tx_case("700D", enable=False)


@test
def t_fault():
    """a failed codec2 assertion inside the engine (`fdv inject assert`): the CPU fault path drops the engine only (logged, counted),
    it is opened again 0.5 s later, the radio and the console keep running; the RX path works after it (sync on a signal)"""
    s = setup(); bad = []; st = Stub(s)
    ok(s.m.call("fdv_start", 0) == 0, "fdv_start", bad)
    ok(engine_open(s), "module FDV not loaded", bad)
    tc.connect(s)
    r = fdv(s, "inject assert")
    s.run_for(1.0)
    log = s.ram_log()
    ok("codec2 assertion 'inject'" in log and "re-opened after a fault" in log, "log %s" % log[-600:], bad)
    d = status(s)
    ok(d.get("faults") == "1", "faults %s (%s)" % (d.get("faults"), d.get("raw", "")[-300:]), bad)
    p = IqPlayer(s, [0] * 2000 + load("tx_700D"))
    p.run(3.5, every=st.poll)
    d = status(s)
    ok(int(d.get("frames", ("0", "0", "0"))[1]) >= 10, "no sync after the fault: %s" % d.get("raw", "")[-400:], bad)
    tc.clean(s, bad); tb.common(s, bad)
    return dict(passed=not bad, bad=bad, status=d.get("raw", "")[-300:])


@test
def t_ui():
    """the MODE sheet's 12th tile "FreeDV" -> the FDV screen: FreeDV 700D running, the receiver in USB, the header label "700D";
    tapping the label = the next submode (700E, the engine re-opened), the squelch key toggles the squelch; BACK -> home = FreeDV off"""
    import uirig as U
    s = U.session(settle=3.0); bad = []
    U.tap(s, *U.MAIN_MODE)
    ok(scr(s) == "MODE", "mode chip: %s" % scr(s), bad)
    U.tap(s, *U.MODE_TILE[11], after=0.8)          # (20261220: the 5 x 3 MODE grid since v58 PMR - tile 11 = FreeDV)
    ok(scr(s) == "FDV" and s.m.call("fdv_running") == 1 and s.u32("rad_mode") == 1, "FreeDV tile: screen %s running %d mode %d" % (scr(s), s.m.call("fdv_running"), s.u32("rad_mode")), bad)
    r0 = U.rows(s)
    ok(any("700D" in x for x in r0), "rows %r" % r0, bad)
    U.tap(s, 46, 11, after=0.8)                      # the header label: the next submode
    ok(any("700E" in x for x in U.rows(s)), "submode tap: rows %r" % U.rows(s), bad)
    U.tap(s, *U.centre(290, 226, 88, 44), after=0.5)  # SQL: toggled off (20261222: five keys of 88, no MENU softkey)
    tc.connect(s)
    ok("squelch off" in fdv(s, "status"), "SQL key: %s" % fdv(s, "status")[-300:], bad)
    U.tap(s, 46, 11, after=0.8); U.tap(s, 46, 11, after=1.5)   # (20261225) 1600, then RADE V2: module RADE, no text channel
    rr = U.rows(s)
    st2 = fdv(s, "status")
    ok(any("RADE V2" in x for x in rr) and "fdv: RADEV2" in st2 and s.m.call("fdv_running") == 1, "RADE V2 submode: rows %r status %r" % (rr, st2[-200:]), bad)
    U.tap(s, *U.KEYS6[0], after=0.8)                 # BACK
    ok(scr(s) in ("MAIN", "ANALOG", "DUAL") and s.m.call("fdv_running") == 0, "BACK: screen %s running %d" % (scr(s), s.m.call("fdv_running")), bad)
    return dict(passed=not bad, bad=bad, rows=r0)


BENCH_ITEMS = ("FARGAN synthesis", "RADE V1 decoder", "RADE V1 modem RX in sync", "RADE V1 acquisition", "RADE V2 decoder",
               "LPCNet analysis", "RADE V1 encoder", "RADE V1 OFDM modulator", "RADE V2 encoder",
               "FARGAN mini", "RADE V2 receiver in sync", "RADE V2 receiver searching", "RADE V2 transmitter")   # (20261225: + phase 2)
BENCH_CHAINS = ("RADE V1 RX in sync", "RADE V1 RX searching", "RADE V2 RX in sync, full FARGAN", "RADE V2 RX in sync, mini-FARGAN",
                "RADE V2 RX searching", "RADE V1 TX", "RADE V2 TX")


def bench_wait(s, limit):
    t_end = s.m.t() + limit
    while s.m.t() < t_end:
        if "fdv bench: end" in s.ram_log()[-3000:] or "fdv bench: stopped" in s.ram_log()[-3000:]: return True
        s.run_for(0.1)
    return False


@test
def t_bench_rade():
    """`fdv bench rade 3` (docs/FREEDV_RADE.md "Benchmark on the radio"): module RADEB loads, every item of the RADE chains runs on its
    real code with real-shaped int8 weights in the decoder arena, timed with the cycle counter; the report has all nine items and the
    five chains; the main loop keeps running (no fault, no watchdog). The figures at the rig's 2 cycles an instruction agree with the
    instruction counts of the A9 harness (tools/rade/arm, docs/FREEDV_RADE.md): FARGAN 2.26 M instructions a frame -> 4.5 M cycles."""
    s = setup(); bad = []
    from unicorn.arm_const import UC_ARM_REG_SP
    STK_LO, STK_TOP = 0x209F0000, 0x209FB000           # main/firmware/link.ld: the SVC stack, 44 KiB (the main loop runs on it)
    fdv(s, "")

    fill_to = STK_LO + 24 * 1024                       # (the bottom 24 KiB: deeper than the main loop ever goes - FreeDV 18-21 KB, docs/FREEDV.md)
    s.m.uc.mem_write(STK_LO, b"\x5a\xa5\x5a\xa5" * ((fill_to - STK_LO) // 4))
    r = fdv(s, "bench rade 3")
    ok("RADE started" in r, "start: %r" % r[-300:], bad)
    ok(bench_wait(s, 60.0), "the bench did not finish: %s" % s.ram_log()[-800:], bad)
    raw = s.m.mem(STK_LO, fill_to - STK_LO)
    low = next((i for i in range(0, len(raw), 4) if raw[i:i + 4] != b"\x5a\xa5\x5a\xa5"), len(raw))
    stk = STK_TOP - (STK_LO + low)
    ok(stk <= 40 * 1024, "SVC stack used %d of 45056 bytes during the bench (the module runs its calls on its own stack)" % stk, bad)
    log = s.ram_log()
    for g in re.finditer(r"bench: ([^:]+): avg \d+ cycles, max \d+, set-up (\d+) cycles", log):
        ok(int(g[2]) < 25_000_000, "%s: set-up %s cycles in one main-loop pass (65 ms at 384 MHz; the watchdog allows 80 ms)" % (g[1], g[2]), bad)
    for g in re.finditer(r"bench: ([^:]+): \d+ calls.*?, stack (\d+)", log):
        ok(int(g[2]) < 96 * 1024 - 8192, "%s: its own stack %s of 98304 bytes" % (g[1], g[2]), bad)
    for it in BENCH_ITEMS:
        g = re.search(re.escape(it) + r"[^:]*: (\d+) calls, avg (\d+) cyc", log)
        ok(g is not None and int(g[1]) == 3 and int(g[2]) > 0, "item %s: %s" % (it, g.group(0) if g else "missing"), bad)
    for ch in BENCH_CHAINS:
        g = re.search(r"fdv bench: = " + re.escape(ch) + r"[^:]*: (INCOMPLETE )?(\d+)\.(\d) %", log)
        ok(g is not None and not g[1], "chain %s: %s" % (ch, g.group(0) if g else "missing"), bad)
    g = re.search(r"FARGAN synthesis[^:]*: \d+ calls, avg (\d+) cyc", log)
    fg = int(g[1]) if g else 0
    ok(3_400_000 <= fg <= 5_700_000, "FARGAN frame %d cycles at 2 cycles / insn, harness 2.26 M insn = 4.52 M cycles (+-25 %%)" % fg, bad)
    g = re.search(r"fdv bench: = RADE V1 RX in sync[^:]*: (\d+)\.(\d) %", log)
    v1 = int(g[1]) if g else 0
    ok(120 <= v1 <= 300, "V1 RX in sync %d %% at 2 cycles / insn (harness: 202 %% with float weights and the port's byte memcpy)" % v1, bad)
    # 20261225 (phase 2): the mini-FARGAN of ezDV PR #62 on its real int8 weights - 38.9 MMAC/s against the full model's 305, so between
    # 5 and 35 % of the full model's cycles; the V2 receiver reached sync on the module's own V2 signal (else the item fails: not ready);
    # the complete V2 RX chain with the mini-FARGAN below the one with the full model
    g = re.search(r"FARGAN mini[^:]*: \d+ calls, avg (\d+) cyc", log)
    fm = int(g[1]) if g else 0
    ok(0.05 * fg <= fm <= 0.35 * fg, "mini-FARGAN frame %d cycles vs the full model's %d" % (fm, fg), bad)
    ok(re.search(r"RADE V2 receiver in sync[^:]*: in sync after \d+ symbols", log) is not None, "V2 receiver: no sync: %s" % log[-800:], bad)
    pm = re.search(r"= RADE V2 RX in sync, mini-FARGAN: (\d+)\.\d %", log); pf = re.search(r"= RADE V2 RX in sync, full FARGAN: (\d+)\.\d %", log)
    ok(pm and pf and int(pm[1]) < int(pf[1]), "V2 RX mini %s vs full %s" % (pm and pm[0], pf and pf[0]), bad)
    ok("fault" not in log.lower().split("fdv bench: rade")[-1], "a fault during the bench: %s" % log[-600:], bad)
    st = fdv(s, "bench")
    ok("done" in st and "FAILED" not in st, "status %r" % st[-400:], bad)
    ok(s.m.call("fdvb_running") == 0 and s.wdt_reset_at is None, "still running / watchdog", bad)
    # exclusive with FreeDV: fdv_start stops a running bench; `fdv bench stop` stops it
    fdv(s, "bench rade 50"); s.run_for(0.5)
    ok(s.m.call("fdvb_running") == 1, "second bench not running", bad)
    ok(s.m.call("fdv_start", 0) == 0 and s.m.call("fdvb_running") == 0 and s.m.call("fdv_running") == 1, "fdv_start did not stop the bench", bad)
    s.m.call("fdv_stop")
    fdv(s, "bench rade 50"); s.run_for(0.3)
    r = fdv(s, "bench stop")
    ok("stopped" in r and s.m.call("fdvb_running") == 0, "bench stop: %r" % r[-200:], bad)
    tc.clean(s, bad); tb.common(s, bad)
    res = {it: (re.search(re.escape(it) + r"[^:]*: \d+ calls, avg (\d+) cyc", log) or [None, None])[1] for it in BENCH_ITEMS}
    res.update({ch: (re.search(r"= " + re.escape(ch) + r"[^:]*: (?:INCOMPLETE )?([\d.]+) %", log) or [None, None])[1] for ch in BENCH_CHAINS})
    res.update({"stack " + g[1]: g[2] for g in re.finditer(r"bench: ([^:]+): \d+ calls.*?, stack (\d+)", log)})
    res.update({"setup " + g[1]: g[2] for g in re.finditer(r"bench: ([^:]+): avg \d+ cycles, max \d+, set-up (\d+) cycles", log)})
    return dict(passed=not bad, bad=bad, bench=res, svc_stack=stk)


def main():
    names = sys.argv[1:] or list(TESTS)
    res = {}; failed = 0
    for n in names:
        t0 = time.time()
        try: r = TESTS[n]()
        except Exception as e:
            import traceback; traceback.print_exc(); r = dict(passed=False, bad=["exception %r" % e])
        r["secs"] = round(time.time() - t0, 1)
        res[n] = r
        print("%s %s %s" % ("PASS" if r["passed"] else "FAIL", n, json.dumps({k: v for k, v in r.items() if k != "passed"})[:1500]), flush=True)
        failed += not r["passed"]
    print("TOTAL %d/%d passed" % (len(names) - failed, len(names)))
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
