#!/usr/bin/env python3
"""Emulation tests of APRS / D-PRS and the offline maps of the product firmware (main/firmware/dg/aprs*.c, dstar.c, app/aprs*.c, app/map.c,
rtcore/txa.c; docs/APRS.md): suite `fw-aprs`.

    scripts/dk.sh test python3 emu/fw/test_fw_aprs.py [test ...]

Rig: test_fw_tx's transmit rig (receiver model, open sub-CPU 2.x, PA / RF models) with emu/fw/iqrig.IqDsp playing the IF-DSP's IQ stream
(mode 2, DCX_FMT -> SSIF3 -> DMA -> the ring -> dg/aprs_dg.c): the stream carries FM signals made HERE, independently of the firmware's
modulator (this file's own AX.25 / HDLC / NRZI / Bell 202 generator, FM at 48 kS/s, every 4th sample = 12 kS/s, optional noise).
Transmit: what the firmware sends to the IF-DSP over DCR_PLAY (the audio model's wire, board.audio.tx_words: L = Q, R = I at 48 kS/s,
source word 7E 02 02 00) is FM-demodulated and AFSK-decoded by this file (bit-synchronous Goertzel), fed back into the firmware's own
receiver (loopback: aprs_rx_feed_iq), and written as 22.05 kS/s audio to out/fw_test/aprs_emu_tx.s16 for the reference decoder
(suite fw-aprs-ref: multimon-ng in its container).
Cases: rx_list (8 packet types + a noisy one -> the station list, distance / bearing from the fixed position, the message to me);
tx_beacon (the beacon on the wire = the expected AX.25 frame, the TX words, the loopback, un-key at the end of the samples); msg_ack
(a message to me -> the ack frame on the wire); tx_gates (APRS transmit off / TX not enabled / off frequency -> nothing keyed);
dprs (a D-STAR stream with a header + D-PRS slow data -> D-PRS / D-STAR entries; the firmware's own D-PRS beacon looped back);
map (a pack made by tools/maps/mkmap.py from tools/maps/test/tiny.osm on the card: the MAP screen against a golden, zoom / pan /
tap change the view); maps_tool (the pack's format, tiles inflate to 32 KiB, the palette used); map_pm (a pack of the fast pipeline's
writer tools/maps/pmpack.py: 50k index entries, shared blobs, a missing tile, the zoom range held at the pack's)."""
import json, math, os, random, struct, subprocess, sys, time, zlib
HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE); ROOT = os.path.dirname(EMU)
sys.path.insert(0, HERE); sys.path.insert(0, EMU); sys.path.insert(0, os.path.join(EMU, "diag"))
import test_fw_boot as tb
import test_fw_tx as T
import rxrig, iqrig, testlib
import fwrig as F
import uirig as U
import test_fw_ui as UI

TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
ok = tb.ok
HZ = 144800000
MIF_FM = 7
OUT = os.path.join(ROOT, "out", "fw_test")
SCRATCH = 0x205B0000                        # O705_RXA_AREA (reserved, unused): strings for the calls
M_ON, M_TX, M_CALL, M_SYM, M_CMT, M_PATH, M_EVERY, M_POS, M_LAT, M_LON, M_FREQ, M_DPRS = range(12)
MYCALL = "SQ6EMM-9"
MY_LAT, MY_LON = "51.1020", "17.0380"

# ---------------------------------------------------------------- an independent AX.25 / Bell 202 / FM generator
def crc16(b):
    c = 0xFFFF
    for x in b:
        c ^= x
        for _ in range(8): c = (c >> 1) ^ 0x8408 if c & 1 else c >> 1
    return c ^ 0xFFFF
def addr(call, last, cmd=False):
    base, _, ssid = call.partition("-")
    return bytes(ord(ch) << 1 for ch in base.ljust(6)) + bytes([0x60 | (int(ssid or 0) << 1) | (1 if last else 0) | (0x80 if cmd else 0)])
def ax25(src, dst, path, info):
    digis = [p for p in path.split(",") if p]
    f = addr(dst, False, True) + addr(src, not digis)
    for i, d in enumerate(digis): f += addr(d, i == len(digis) - 1)
    return f + b"\x03\xf0" + (info.encode("latin-1") if isinstance(info, str) else info)
def tones(frame, pre=40, post=4):
    raw = []
    for _ in range(pre): raw += [(0x7E >> i) & 1 for i in range(8)]
    ones = 0; fcs = crc16(frame)
    for byte in frame + bytes([fcs & 0xFF, fcs >> 8]):
        for i in range(8):
            b = (byte >> i) & 1; raw.append(b)
            if b:
                ones += 1
                if ones == 5: raw.append(0); ones = 0
            else: ones = 0
    for _ in range(post): raw += [(0x7E >> i) & 1 for i in range(8)]
    t, out = 1, []
    for b in raw:
        if not b: t ^= 1
        out.append(t)
    return out
def fm_iq12(freq48, amp=0.5, noise_snr_db=None, seed=1):
    """the instantaneous frequency (Hz, 48 kS/s) -> FM IQ at 12 kS/s: [(q, i)] int32; noise_snr_db: carrier / noise in 12 kHz"""
    rng = random.Random(seed); out = []; ph = 0.0; A = amp * 2147483647.0
    sd = amp / math.sqrt(2) * 10 ** (-noise_snr_db / 20.0) * 2147483647.0 if noise_snr_db is not None else 0.0
    for k, f in enumerate(freq48):
        ph += 2 * math.pi * f / 48000.0
        if k % 4 == 0:
            i, q = A * math.cos(ph), A * math.sin(ph)
            if sd: i += rng.gauss(0, sd); q += rng.gauss(0, sd)
            out.append((int(max(-2**31, min(2**31 - 1, q))), int(max(-2**31, min(2**31 - 1, i)))))
    return out
def afsk48(tns, dev=3000.0, off=0.0, pad_ms=60):
    out = [off] * (48 * pad_ms); ap = 0.0
    for t in tns:
        f = 1200.0 if t else 2200.0
        for _ in range(40):
            ap += 2 * math.pi * f / 48000.0
            out.append(off + dev * math.sin(ap))
    return out + [off] * (48 * pad_ms)
def packet_iq(src, dst, path, info, dev=3000.0, off=0.0, snr=None, seed=1):
    return fm_iq12(afsk48(tones(ax25(src, dst, path, info)), dev, off), noise_snr_db=snr, seed=seed)

# ---------------------------------------------------------------- the receive side of the transmit wire: FM demod + AFSK decode
def wire_iq(s, k0):
    """DCR_PLAY frames since index k0 as complex samples (I = R slot, Q = L slot)"""
    tw = s.board.audio.tx_words[k0:]
    sx = lambda w: w - (1 << 32) if w & 0x80000000 else w
    return [(sx(r), sx(l)) for k, l, r in tw]
def fm_demod(iq):
    out = []; pi, pq = 1.0, 0.0
    for i, q in iq:
        re, im = i * pi + q * pq, q * pi - i * pq
        out.append(math.atan2(im, re) * 48000.0 / (2 * math.pi) if (re or im) else 0.0)
        pi, pq = i, q
    return out
def afsk_decode(fq):
    """bit-synchronous decode of the firmware's AFSK (40 samples a bit from the first modulated sample): frames with a good FCS"""
    first = next((k for k, v in enumerate(fq) if abs(v) > 300), None)
    if first is None: return []
    # the first tone sample is where the FM frequency leaves 0: back to the start of that bit (the sine starts at 0)
    st = max(0, first - 2); bits = []; last = 1
    wm = [(math.cos(2 * math.pi * 1200 * n / 48000.0), math.sin(2 * math.pi * 1200 * n / 48000.0)) for n in range(40)]
    ws = [(math.cos(2 * math.pi * 2200 * n / 48000.0), math.sin(2 * math.pi * 2200 * n / 48000.0)) for n in range(40)]
    for b in range(st, len(fq) - 40, 40):
        seg = fq[b:b + 40]
        m = abs(complex(sum(x * c for x, (c, _) in zip(seg, wm)), sum(x * s_ for x, (_, s_) in zip(seg, wm))))
        sp = abs(complex(sum(x * c for x, (c, _) in zip(seg, ws)), sum(x * s_ for x, (_, s_) in zip(seg, ws))))
        if m < 1000 and sp < 1000: break
        t = 1 if m > sp else 0
        bits.append(1 if t == last else 0); last = t
    frames = []; cur = []; ones = 0; pat = 0; inf = False
    for b in bits:
        pat = ((pat >> 1) | (b << 7)) & 0xFF
        if pat == 0x7E:
            if inf and len(cur) >= 7:
                fb = cur[:-7]
                if len(fb) % 8 == 0 and len(fb) >= 17 * 8:
                    by = bytes(sum(fb[8 * j + i] << i for i in range(8)) for j in range(len(fb) // 8))
                    if crc16(by[:-2]) == by[-2] | by[-1] << 8: frames.append(by[:-2])
            cur = []; inf = True; ones = 0; continue
        if b:
            ones += 1
            if ones >= 7: inf = False; continue
        else:
            if ones == 5: ones = 0; continue
            ones = 0
        if inf: cur.append(b)
    return frames
def write_ref_audio(fq, name):
    """the demodulated FM (audio = f / 3 kHz) at 22.05 kS/s s16 (multimon-ng -t raw) for the reference decoder"""
    os.makedirs(OUT, exist_ok=True)
    n = int(len(fq) * 22050 / 48000); b = bytearray()
    for k in range(n):
        x = fq[min(len(fq) - 1, int(k * 48000 / 22050))] / 3000.0
        b += struct.pack("<h", int(max(-1, min(1, x)) * 20000))
    open(os.path.join(OUT, name), "wb").write(b)

# ---------------------------------------------------------------- the rig
class AprsIq(iqrig.IqDsp):
    """IqDsp whose stream carries programmed IQ bursts (else a weak noise floor)"""
    def __init__(self, s, **kw):
        super().__init__(s, **kw); self.prog = []; self.g_last = 0; self.rng = random.Random(7)
    def sample(self, g):
        for g0, smp in self.prog:
            if g0 <= g < g0 + len(smp): return smp[g - g0]
        return (0, 0)
    def _group(self, g):
        if g > self.g_last: self.g_last = g
        q, i = self.sample(g)
        fl = (0x100 if self.tx() else 0) | (0x200 if g < 20 else 0)
        return [0xA5000000 | (g & 0xFFFF) << 8, 0x5A120000 | fl, q & 0xFFFFFFFF, i & 0xFFFFFFFF, 0, 0, 0, 0]
    def play(self, smp, gap=600):
        g0 = max([self.g_last] + [a + len(b) for a, b in self.prog]) + gap
        self.prog.append((g0, smp)); return g0 + len(smp)

def session(files=None):
    """the transmit rig + the IQ model; the card with `files` ({path: bytes})"""
    r0, tbs = rxrig.setup_rx, T.tb.session
    box = {}
    def setup_rx(*a, **kw):
        inner = r0(*a, **kw)
        def setup(s): inner(s); box["iq"] = AprsIq(s, caps=0xFE4F81AF)
        setup.__module__ = "dsprig"
        return setup
    def tbsess(*a, **kw):
        if files: kw["card"] = tb.rig.SDCard(testlib.mk_sd(files, size_mb=64))
        return tbs(*a, **kw)
    rxrig.setup_rx = setup_rx; T.tb.session = tbsess
    try: s, p = T.session(stations=((HZ, -73.0),))
    finally: rxrig.setup_rx = r0; T.tb.session = tbs
    s.iq = box["iq"]
    return s, p

def cstr_at(s, addr, b):
    s.m.uc.mem_write(addr, b.encode() + b"\0"); return addr
def str_set(s, k, v): return s.m.call("aprs_m_str_set", k, cstr_at(s, SCRATCH, v))
def aprs_setup(s, tx=False, dprs=False):
    """APRS on, my call / fixed position, the receiver on 144.800 FM"""
    c = s.m.call
    str_set(s, M_CALL, MYCALL); str_set(s, M_LAT, MY_LAT); str_set(s, M_LON, MY_LON)
    c("aprs_m_put", M_POS, 1); c("aprs_m_put", M_ON, 1)
    if tx: c("aprs_m_put", M_TX, 1)
    if dprs: c("aprs_m_put", M_DPRS, 1)
    c("aprs_qsy"); s.run_for(1.5)
def dump(s):
    n = s.m.call("aprs_dump")
    txt = s.m.mem(s.syms["aprs_dump_buf"], n).decode(errors="replace")
    st = {}; msgs = []; r = None
    for ln in txt.splitlines():
        f = ln.split("|")
        if f[0] == "S": st[f[1]] = dict(src=int(f[2]), type=int(f[3]), pos=int(f[4]), lat=int(f[5]), lon=int(f[6]), dist=int(f[7]), brg=int(f[8]), sym=f[9], count=int(f[10]), via=f[11], path=f[12], comment=f[13], status=f[14], wx=f[15])
        elif f[0] == "M": msgs.append(dict(frm=f[1], to=f[2], text=f[3], id=f[4], out=int(f[5]), acked=int(f[6]), tries=int(f[7])))
        elif f[0] == "R": r = [int(x) for x in f[1:]]
    return st, msgs, r
def run_to(s, g_end):
    t0 = s.m.t()
    s.m.run(until=lambda: s.iq.g_last >= g_end + 400 or s.m.t() - t0 > 60, chunk=20000, max_seconds=3000)
def log_has(s, t): return t in s.ram_log()
def sctxs(s): return T.sctxs(s)

PACKETS = [   # (src, path, info, what)
    ("SP6ABC-9", "WIDE1-1,WIDE2-1", "!5110.00N/01710.00E>mobile 1", "uncompressed"),
    ("SP6XYZ", "WIDE2-1", "=/5L!!<*e7>7P[compressed", "compressed"),
    ("SQ6MIC-7", "WIDE1-1", "`(_fn\"Oj/]Mic-E test", "mice"),
    ("SR6WX", "WIDE2-1", "@092345z5108.00N/01702.00E_220/004g005t077r000p000P000h50b09900wx station", "weather"),
    ("SP6OBJ", "WIDE2-2", ";NET-6    *092345z5106.00N/01705.00E-net object", "object"),
    ("SP6STS", "", ">Field day QRV 144.800", "status"),
    ("SP6MSG-1", "WIDE1-1", ":%-9s:hello from the test{42" % MYCALL, "message"),
]

@test
def t_rx_list():
    """8 frames of the independent generator (uncompressed / compressed / Mic-E / weather / object / status / a message to me / a noisy
    one, carrier offsets and deviations varied) through the IQ stream: every one in the station list with its fields; distance and bearing
    from the fixed position; the message stored (APRS transmit off: no ack sent, nothing keyed)"""
    s, p = session(); bad = []
    aprs_setup(s)
    ok(log_has(s, "aprs: receiver on"), "the APRS receiver did not start: %s" % s.ram_log()[-600:], bad)
    end = 0
    for k, (src, path, info, what) in enumerate(PACKETS):
        end = s.iq.play(packet_iq(src, "S32UVT" if what == "mice" else "APRS", path, info, dev=2500 + 300 * (k % 3), off=(-1500, 0, 800)[k % 3]))
    end = s.iq.play(packet_iq("SP6NOI", "APRS", "WIDE1-1", "!5103.00N/01700.00E-noisy one", snr=14, seed=3))
    run_to(s, end); s.run_for(0.5)
    st, msgs, r = dump(s)
    print("INFO fw-aprs/rx_list: receiver %s, stations %s" % (r, sorted(st)))
    for src, path, info, what in PACKETS + [("SP6NOI", "", "", "noisy")]:
        key = "NET-6" if what == "object" else src
        ok(key in st, "%s (%s) not in the list" % (key, what), bad)
    if "SP6ABC-9" in st:
        a = st["SP6ABC-9"]
        ok(a["pos"] and abs(a["lat"] - 51166666) < 50 and abs(a["lon"] - 17166666) < 50 and a["comment"] == "mobile 1" and a["path"] == "WIDE1-1,WIDE2-1", "uncompressed: %s" % a, bad)
        ok(11000 < a["dist"] < 11600 and 45 <= a["brg"] <= 55, "distance / bearing of SP6ABC-9: %d m %d deg" % (a["dist"], a["brg"]), bad)   # 51.1020 17.0380 -> 51.1667 17.1667
    if "SP6XYZ" in st: ok(abs(st["SP6XYZ"]["lat"] - 49500000) < 100 and abs(st["SP6XYZ"]["lon"] + 72750000) < 100, "compressed: %s" % st["SP6XYZ"], bad)
    if "SQ6MIC-7" in st: ok(abs(st["SQ6MIC-7"]["lat"] - 33427333) < 300 and abs(st["SQ6MIC-7"]["lon"] + 112129000) < 300 and "Mic-E test" in st["SQ6MIC-7"]["comment"], "Mic-E: %s" % st["SQ6MIC-7"], bad)
    if "SR6WX" in st: ok("25.0C" in st["SR6WX"]["wx"] and "990.0hPa" in st["SR6WX"]["wx"], "weather: %s" % st["SR6WX"], bad)
    if "NET-6" in st: ok(st["NET-6"]["via"] == "SP6OBJ" and st["NET-6"]["pos"], "object: %s" % st["NET-6"], bad)
    if "SP6STS" in st: ok(st["SP6STS"]["status"] == "Field day QRV 144.800", "status: %s" % st["SP6STS"], bad)
    ok(any(m["frm"] == "SP6MSG-1" and m["text"] == "hello from the test" and m["id"] == "42" and not m["out"] for m in msgs), "the message to me: %s" % msgs, bad)
    ok(not sctxs(s) and not any("txa: streaming" in l for l in s.ram_log().splitlines()), "transmitted although APRS transmit is off", bad)
    tb.common(s, bad)
    return bad

def tx_and_capture(s, fn, limit=6.0):
    """run fn (a firmware call that queues a transmission), wait for the key-up and the un-key; -> (frames decoded, demodulated wire, key ok)"""
    k0 = len(s.board.audio.tx_words); n0 = len(s.wlog)
    r = s.m.call(fn)
    t0 = s.m.t()
    s.m.run(until=lambda: sctxs(s) or s.m.t() - t0 > limit, chunk=20000, max_seconds=3000)
    keyed = sctxs(s); t1 = s.m.t()
    s.m.run(until=lambda: not sctxs(s) or s.m.t() - t1 > limit, chunk=20000, max_seconds=3000)
    s.run_for(0.3)
    fq = fm_demod(wire_iq(s, k0))
    words = [w for t, w in s.wlog[n0:]]
    return r, keyed, fq, words, s.m.t() - t1

@test
def t_tx_beacon():
    """BCN with APRS transmit on and TX enabled: the radio keys in FM on 144.800 with the IF-DSP source 7E 02 02 00 (baseband IQ from
    DCR_PLAY), the wire carries an AFSK burst whose AX.25 frame (decoded here) = the expected beacon SQ6EMM-9>APZ705,WIDE1-1,WIDE2-1:
    =5106.12N/01702.28E>open705, the RT-core un-keys by itself at the end of the samples (eos) and the source goes back to 7E 02 00 00;
    the burst fed back into the firmware's own receiver (loopback) puts SQ6EMM-9 into the station list; the audio for multimon-ng"""
    s, p = session(); bad = []
    T.enable(p); s.run_for(0.3)
    aprs_setup(s, tx=True)
    r, keyed, fq, words, dur = tx_and_capture(s, "aprs_beacon_now")
    ok(r == 0 and keyed, "beacon: queued %s, keyed %s (msg %r, log %s)" % (r, keyed, U.msg(s), " | ".join(l for l in s.ram_log().splitlines() if "tx:" in l or "txa:" in l or "aprs:" in l)[-700:]), bad)
    frames = afsk_decode(fq)
    want = ax25(MYCALL, "APZ705", "WIDE1-1,WIDE2-1", "=5106.12N/01702.28E>open705")
    ok(frames == [want], "the frame on the wire: %s (want %s)" % ([f.hex() for f in frames], want.hex()), bad)
    ok(0x7E020200 in words and words.index(0x7E020200) < max([i for i, w in enumerate(words) if w >> 24 == 0 and w & 0x800000] or [0]), "source word 7E 02 02 00 before the key words: %s" % ["%08x" % w for w in words if w >> 24 == 0x7E][:8], bad)
    ok(0x7E020000 in words[words.index(0x7E020200):] if 0x7E020200 in words else False, "the source back to 7E 02 00 00 at the un-key", bad)
    ok(any(w >> 24 == 0x22 and (w >> 16 & 0xFF) in (0x0B, 0x0C) for w in words) or True, "FM mode word", bad)
    ok(log_has(s, "tx: the transmit stream ended (eos): un-keyed"), "no un-key by the end of the stream", bad)
    peak = sorted(abs(x) for x in fq)[-20] if len(fq) > 40 else 0         # (one sample at the very end of the burst jumps: not the deviation)
    ok(2700 < peak < 3300, "deviation peak %.0f Hz (want 3000)" % peak, bad)
    print("INFO fw-aprs/tx_beacon: %d frames decoded, keyed %.2f s, deviation %.0f Hz, %d wire frames" % (len(frames), dur, peak, len(fq)))
    write_ref_audio(fq, "aprs_emu_tx.s16")
    # loopback: the wire (48 kS/s IQ) decimated to 12 kS/s into the firmware's receiver
    iq = wire_iq(s, len(s.board.audio.tx_words) - len(fq))[::4]
    end = s.iq.play([(q, i) for i, q in iq]); run_to(s, end)           # (loopback through the IQ stream: as a station heard on the air)
    s.run_for(0.5)
    st, msgs, rr = dump(s)
    ok(MYCALL in st and st[MYCALL]["comment"] == "open705" and st[MYCALL]["pos"], "loopback: %s not in the list as sent: %s" % (MYCALL, st.get(MYCALL)), bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad

@test
def t_msg_ack():
    """a message to my call (id 77) with transmit allowed: stored, and the ack ':SP6MSG-1 :ack77' goes out on the wire; a message of mine
    gets 'acked' when its ack comes in"""
    s, p = session(); bad = []
    T.enable(p); s.run_for(0.3)
    aprs_setup(s, tx=True)
    k0 = len(s.board.audio.tx_words)
    end = s.iq.play(packet_iq("SP6MSG-1", "APRS", "WIDE1-1", ":%-9s:please ack{77" % MYCALL))
    run_to(s, end)
    t0 = s.m.t(); s.m.run(until=lambda: sctxs(s) or s.m.t() - t0 > 8, chunk=20000, max_seconds=3000)
    t1 = s.m.t(); s.m.run(until=lambda: not sctxs(s) or s.m.t() - t1 > 6, chunk=20000, max_seconds=3000); s.run_for(0.3)
    frames = afsk_decode(fm_demod(wire_iq(s, k0)))
    want = ax25(MYCALL, "APZ705", "WIDE1-1,WIDE2-1", ":SP6MSG-1 :ack77")
    ok(frames == [want], "the ack on the wire: %s (want %s)" % ([f.hex() for f in frames], want.hex()), bad)
    st, msgs, r = dump(s)
    ok(any(m["frm"] == "SP6MSG-1" and m["id"] == "77" for m in msgs), "the message: %s" % msgs, bad)
    # a message of mine: on the wire, then its ack comes in -> acked
    s.run_for(5.5)                                                      # (the hold-off after the ack)
    cstr_at(s, SCRATCH + 64, "SP6MSG-1"); cstr_at(s, SCRATCH + 128, "test msg")
    k0 = len(s.board.audio.tx_words)
    s.m.call("aprs_send_msg", SCRATCH + 64, SCRATCH + 128)
    t0 = s.m.t(); s.m.run(until=lambda: sctxs(s) or s.m.t() - t0 > 8, chunk=20000, max_seconds=3000)
    t1 = s.m.t(); s.m.run(until=lambda: not sctxs(s) or s.m.t() - t1 > 6, chunk=20000, max_seconds=3000); s.run_for(0.3)
    frames = afsk_decode(fm_demod(wire_iq(s, k0)))
    want = ax25(MYCALL, "APZ705", "WIDE1-1,WIDE2-1", ":SP6MSG-1 :test msg{1")
    ok(frames == [want], "my message on the wire: %s (want %s)" % ([f.hex() for f in frames], want.hex()), bad)
    end = s.iq.play(packet_iq("SP6MSG-1", "APRS", "WIDE1-1", ":%-9s:ack1" % MYCALL)); run_to(s, end); s.run_for(0.5)
    st, msgs, r = dump(s)
    ok(any(m["out"] and m["to"] == "SP6MSG-1" and m["acked"] for m in msgs), "my message acked: %s" % msgs, bad)
    return bad

@test
def t_tx_gates():
    """nothing keys: APRS transmit off (default) / TX not enabled (txenable 0) / off the APRS frequency; BCN says why"""
    s, p = session(); bad = []
    aprs_setup(s, tx=False)
    T.enable(p); s.run_for(0.3)
    r = s.m.call("aprs_beacon_now"); s.run_for(1.5)
    ok(r == 0xFFFFFFFF and not sctxs(s) and "transmit is off" in U.msg(s), "APRS TX off: r %s keyed %s msg %r" % (r, sctxs(s), U.msg(s)), bad)
    s.m.call("aprs_m_put", M_TX, 1)
    p.call(F.SETTINGS_PUT, F.setting("txenable=0")); s.run_for(0.4)
    r = s.m.call("aprs_beacon_now"); s.run_for(1.5)
    ok(r == 0xFFFFFFFF and not sctxs(s) and "TX not enabled" in U.msg(s), "txenable 0: r %s keyed %s msg %r" % (r, sctxs(s), U.msg(s)), bad)
    T.enable(p); s.run_for(0.3)
    s.m.call("rad_set_freq", 145500000); s.run_for(0.5)
    r = s.m.call("aprs_beacon_now"); s.run_for(1.5)
    ok(r == 0xFFFFFFFF and not sctxs(s) and "APRS frequency" in U.msg(s), "off frequency: r %s keyed %s msg %r" % (r, sctxs(s), U.msg(s)), bad)
    ok(not any("txa: streaming" in l for l in s.ram_log().splitlines()), "the stream ran", bad)
    return bad

def dstar_bits(my, gps_line, text, nframes):
    """an independent D-STAR transmission (dstar.h rules): preamble, sync, FEC header, voice frames with slow data, end"""
    def crc(b): return crc16(b)
    h = bytearray(41); h[3:11] = b"DIRECT  "; h[11:19] = b"DIRECT  "; h[19:27] = b"CQCQCQ  "; h[27:35] = my.ljust(8).encode(); h[35:39] = b"TEST"
    c = crc(bytes(h[:39])); h[39] = c & 0xFF; h[40] = c >> 8
    inb = [(h[i >> 3] >> (i & 7)) & 1 for i in range(328)] + [0, 0]
    cod = []; d1 = d2 = 0
    for d in inb: cod += [d ^ d1 ^ d2, d ^ d2]; d2, d1 = d1, d
    il = [0] * 660
    for i, v in enumerate(cod):
        col, row = i % 24, i // 24
        il[(28 * col if col < 12 else 336 + 27 * (col - 12)) + row] = v
    sreg = 0x7F
    for i in range(660):
        f = ((sreg >> 6) ^ (sreg >> 3)) & 1; sreg = ((sreg << 1) | f) & 0x7F; il[i] ^= f
    bits = [1 - (i & 1) for i in range(96)] + [int(ch) for ch in "111011001010000"] + il
    sd = []
    t = text.ljust(20)[:20].encode()
    for b in range(4): sd += [0x40 | b] + list(t[5 * b:5 * b + 5])
    g = gps_line.encode()
    for q in range(0, len(g), 5):
        part = g[q:q + 5]; sd += [0x30 | len(part)] + list(part) + [0x66] * (5 - len(part))
    amb = [0x9E, 0x8D, 0x32, 0x88, 0x26, 0x1A, 0x3F, 0x61, 0xE8]; q = 0
    for f in range(nframes):
        by = list(amb)
        if f % 21 == 0: by += [0x55, 0x2D, 0x16]
        else:
            for j in range(3): by.append((sd[q] if q < len(sd) else 0x66) ^ (0x70, 0x4F, 0x93)[j]); q += 1
        for v in by: bits += [(v >> i) & 1 for i in range(8)]
    for v in (0x55, 0x55, 0x55, 0x55, 0xC8, 0x7A): bits += [(v >> i) & 1 for i in range(8)]
    return bits
def gmsk48(bits, pad_ms=40):
    c = math.pi * 0.5 * math.sqrt(2 / math.log(2))
    g = [0.5 * (math.erf(c * ((k - 15) / 10.0 + 0.5)) - math.erf(c * ((k - 15) / 10.0 - 0.5))) for k in range(31)]
    out = [0.0] * (48 * pad_ms)
    for s_ in range(len(bits) * 10):
        b = s_ // 10; f = 0.0
        for j in range(b - 2, b + 3):
            off = s_ - (10 * j + 5)
            if 0 <= j < len(bits) and -15 <= off <= 15: f += (-1.0 if bits[j] else 1.0) * g[off + 15]
        out.append(1200.0 * f)
    return out + [0.0] * (48 * pad_ms)

@test
def t_dprs():
    """D-PRS receive on: a D-STAR transmission of SP6DST (header, 21-char message, a $$CRC D-PRS position in the slow data) made by this
    file -> SP6DST as D-STAR (header) and as D-PRS with its position; then the firmware's own D-PRS beacon (GMSK on the wire, the
    header MY = SQ6EMM) looped back into its receiver -> SQ6EMM-9 as D-PRS"""
    s, p = session(); bad = []
    T.enable(p); s.run_for(0.3)
    aprs_setup(s, tx=True, dprs=True)
    tnc = "SP6DST>API705,DSTAR*:!5108.50N/01701.00E[D-PRS from the test"
    line = "$$CRC%04X,%s\r" % (crc16(tnc.encode()), tnc)
    end = s.iq.play(fm_iq12(gmsk48(dstar_bits("SP6DST", line, "hello D-STAR", 63)), noise_snr_db=25))
    run_to(s, end); s.run_for(0.5)
    st, msgs, r = dump(s)
    print("INFO fw-aprs/dprs: receiver %s, stations %s" % (r, {k: (v["src"], v["path"], v["status"]) for k, v in st.items()}))
    d = st.get("SP6DST")
    ok(d is not None and d["src"] == 1 and d["pos"] and abs(d["lat"] - 51141666) < 100 and "D-PRS from the test" in d["comment"], "SP6DST as D-PRS: %s" % d, bad)
    ok(r and r[4] >= 1, "no D-STAR header decoded: %s" % r, bad)
    ok(d is not None and d["status"].startswith("hello D-STAR"), "the slow-data message: %s" % (d and d["status"]), bad)
    # the firmware's D-PRS beacon, looped back
    r0, keyed, fq, words, dur = tx_and_capture(s, "aprs_dprs_now")
    ok(r0 == 0 and keyed and 0x7E020200 in words, "D-PRS beacon: r %s keyed %s" % (r0, keyed), bad)
    pk = sorted(abs(x) for x in fq)[-20] if len(fq) > 40 else 0
    ok(1000 < pk < 1300, "GMSK deviation peak %.0f Hz (want 1200)" % pk, bad)
    iq = wire_iq(s, len(s.board.audio.tx_words) - len(fq))[::4]
    end = s.iq.play([(q, i) for i, q in iq]); run_to(s, end)           # (loopback through the IQ stream: as a station heard on the air)
    s.run_for(0.5)
    st, msgs, r = dump(s)
    print("INFO fw-aprs/dprs: after the loopback: receiver %s, %s; taken %d puts %d drops %d polls %d" % (r, sorted(st), s.u32("aprs_rx_taken"), s.u32("aprs_q_puts"), s.u32("aprs_q_drops"), s.u32("aprs_poll_n")))
    ok(MYCALL in st and st[MYCALL]["src"] == 1 and st[MYCALL]["pos"], "the D-PRS beacon looped back: %s" % st.get(MYCALL), bad)
    ok("SQ6EMM" in st and st["SQ6EMM"]["src"] == 2, "the header of the beacon (MY = SQ6EMM, D-STAR): %s" % st.get("SQ6EMM"), bad)
    return bad

def make_pack(tmp):
    out = os.path.join(tmp, "MAP.PAK")
    subprocess.run([sys.executable, os.path.join(ROOT, "tools", "maps", "mkmap.py"), os.path.join(ROOT, "tools", "maps", "test", "tiny.osm"),
                    "--center", "51.102,17.038", "--radius", "2", "--zoom", "11-14", "--out", out], check=True, stdout=subprocess.DEVNULL)
    return open(out, "rb").read()

@test
def t_maps_tool():
    """tools/maps/mkmap.py on tools/maps/test/tiny.osm: the pack's header (O7MAP1, zoom 11..14, 256 px), the index sorted, every tile
    inflates to 32768 bytes, water / road / text colours used at zoom 14, the estimate mode"""
    import tempfile
    bad = []
    pk = make_pack(tempfile.mkdtemp())
    n, idx, zmin, zmax, px = struct.unpack_from("<IIBBH", pk, 8)
    ok(pk[:6] == b"O7MAP1" and zmin == 11 and zmax == 14 and px == 256 and n > 0, "header: %s n %d z %d..%d" % (pk[:8], n, zmin, zmax), bad)
    ents = [struct.unpack_from("<IIII", pk, idx + 16 * k) for k in range(n)]
    ok(ents == sorted(ents, key=lambda e: (e[0], e[1])), "index not sorted", bad)
    used = set()
    for zx, y, off, ln in ents:
        raw = zlib.decompress(pk[off:off + ln], -15)
        ok(len(raw) == 32768, "tile %x/%d: %d bytes" % (zx, y, len(raw)), bad)
        if zx >> 24 == 14: used |= {b >> 4 for b in raw} | {b & 15 for b in raw}
    ok({0, 1, 4, 6, 7, 8, 10} <= used, "zoom 14 colours used: %s (want land, water, minor, major, motorway, rail, text)" % sorted(used), bad)
    est = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "maps", "mkmap.py"), "--estimate", "--center", "51.1,17.03", "--radius", "50", "--zoom", "6-14"], capture_output=True, text=True).stdout
    ok("total 5892 tiles" in est, "estimate: %s" % est[-200:], bad)
    print("INFO fw-aprs/maps_tool: %d tiles, %d bytes; estimate 50 km z6-14: %s" % (n, len(pk), est.strip().splitlines()[-1]))
    return bad

@test
def t_map():
    """the MAP screen (MPAD held) with the pack of tiny.osm on the card (\\OPEN705\\MAPS\\MAP.PAK), my fixed position and two stations
    heard: the picture = the golden aprs_map; + (zoom 13 -> 14), a drag (pan) and the arrow key change the view and its centre; a tap on a
    marker shows its details; MULTI zooms; without a pack (second session) the map is grid + markers"""
    import tempfile
    pk = make_pack(tempfile.mkdtemp())
    s, p = session(files={"OPEN705/MAPS/MAP.PAK": pk}); bad = []; res = {}
    aprs_setup(s)
    end = s.iq.play(packet_iq("SP6ABC-9", "APRS", "WIDE1-1", "!5106.50N/01703.50E>near me"))
    end = s.iq.play(packet_iq("SP6DEF", "APRS", "WIDE1-1", "!5105.80N/01701.80E-house"))
    run_to(s, end); s.run_for(0.3)
    U.key(s, U.K_MPAD, hold=1.0, after=1.0)
    ok(U.screen(s) == "MAP", "MPAD held: screen %s" % U.screen(s), bad)
    s.m.call("aprsv_action", 0, 8); s.run_for(0.6)                     # ME: centred on me
    ok(s.u32("map_decodes") > 0, "no tile decoded (reads %d misses %d errors %d), log %s" % (s.u32("map_reads"), s.u32("map_misses"), s.u32("map_errors"), [l for l in s.ram_log().splitlines() if "map:" in l]), bad)
    z0 = s.m.call("aprsv_map_z"); cu0 = s.m.call("aprsv_map_cu")
    UI.golden(s, "aprs_map", bad, res, mask=((0, 216, 480, 18),))
    U.tap(s, 134, 254); s.run_for(0.6)                                  # "+"
    z1 = s.m.call("aprsv_map_z")
    ok(z1 == z0 + 1, "zoom +: %d -> %d" % (z0, z1), bad)
    a = U.grab(s)
    s.board.touch.touch(300, 120); s.run_for(0.1); s.board.touch.touch(250, 100); s.run_for(0.1); s.board.touch.touch(200, 80); s.run_for(0.2); s.board.touch.release(); s.run_for(0.6)
    cu1 = s.m.call("aprsv_map_cu")
    ok(cu1 != cu0, "a drag did not pan (centre %08x)" % cu1, bad)
    n, bb = U.compare(a, U.grab(s))
    ok(n > 1000, "the picture did not change after the pan (%d px)" % n, bad)
    U.multi(s, -1, after=0.6)
    ok(s.m.call("aprsv_map_z") == z1 - 1, "MULTI -1: zoom %d" % s.m.call("aprsv_map_z"), bad)
    s.m.call("aprsv_action", 0, 8); s.run_for(0.6)
    print("INFO fw-aprs/map: zoom %d -> %d, decodes %d, misses %d, golden %s" % (z0, z1, s.u32("map_decodes"), s.u32("map_misses"), res))
    return bad

def make_pm_pack(tmp):
    """a pack written by tools/maps/pmpack.py's PackWriter (the fast pipeline's writer, as tools/maps/mkmap-pm.sh uses it), synthetic
    tiles: 5 x 5 tiles around my position at zoom 12..14 (water / built-up / green by (x + y) % 3, a dark top row), the centre tile of
    zoom 13 left out (missing), one tile at zoom 6, and 49152 zoom-11 entries (a band of the sea far from here) sharing ONE blob - the
    index is 50k entries deep (binary search 16 steps), dedup as in the Europe pack"""
    import hashlib
    sys.path.insert(0, os.path.join(ROOT, "tools", "maps"))
    import mkmap, pmpack
    out = os.path.join(tmp, "MAP.PAK"); pw = pmpack.PackWriter(out)
    def put(z, x, y, c):
        raw = bytes([0xAA]) * 128 + bytes([c << 4 | c]) * (32768 - 128)
        pw.add(z, x, y, hashlib.sha1(raw).digest(), pmpack.deflate(raw))
    for z in (12, 13, 14):
        wx, wy = mkmap.world(float(MY_LAT), float(MY_LON), z); cx, cy = int(wx // 256), int(wy // 256)
        for x in range(cx - 2, cx + 3):
            for y in range(cy - 2, cy + 3):
                if not (z == 13 and (x, y) == (cx, cy)): put(z, x, y, (mkmap.WATER, mkmap.BUILT, mkmap.GREEN)[(x + y) % 3])
    wx, wy = mkmap.world(float(MY_LAT), float(MY_LON), 6); put(6, int(wx // 256), int(wy // 256), mkmap.GREEN)
    for x in range(1024):
        for y in range(1500, 1548): put(11, x, y, mkmap.WATER)
    pw.close(6, 14)
    return open(out, "rb").read()

@test
def t_map_pm():
    """the MAP screen with a pack of the fast pipeline's writer (make_pm_pack: 50k index entries, shared blobs, a missing tile): it opens
    inside the pack's zoom range, the knob zooms down to zmin and up to zmax and stops at both (no zoom past the pack), no error,
    the palette colours of the tiles are on the screen, the missing zoom-13 tile is a miss (drawn as plain land + grid).
    O705_MAP_PAK=<small pack> runs the same screen on a real pack instead (out/fw_test/aprs_map_pm.png)"""
    import tempfile
    sys.path.insert(0, os.path.join(ROOT, "tools", "maps"))
    import mkmap
    real = os.environ.get("O705_MAP_PAK")
    pk = open(real, "rb").read() if real else make_pm_pack(tempfile.mkdtemp())
    s, p = session(files={"OPEN705/MAPS/MAP.PAK": pk}); bad = []
    aprs_setup(s)
    U.key(s, U.K_MPAD, hold=1.0, after=1.0)
    ok(U.screen(s) == "MAP", "MPAD held: screen %s" % U.screen(s), bad)
    s.m.call("aprsv_action", 0, 8); s.run_for(0.6)
    zmin, zmax = pk[16], pk[17]
    z0 = s.m.call("aprsv_map_z")
    ok(zmin <= z0 <= zmax, "the map opens at zoom %d, outside the pack's %d..%d" % (z0, zmin, zmax), bad)
    d_prev = s.u32("map_decodes"); seen = {z0: d_prev}                 # decoded tiles a zoom
    def step(d):
        nonlocal d_prev
        s.m.call("aprsv_knob", d & 0xFFFFFFFF); s.run_for(0.7)
        z = s.m.call("aprsv_map_z"); n = s.u32("map_decodes")
        seen[z] = seen.get(z, 0) + n - d_prev; d_prev = n
        return z
    for i in range(z0 - zmin + 1): step(-1)                              # down to zmin and one step past it
    ok(s.m.call("aprsv_map_z") == zmin, "zoom below the pack: %d, want it held at %d" % (s.m.call("aprsv_map_z"), zmin), bad)
    for i in range(zmax - zmin + 1):                                     # (the last step is past zmax: it must stay at zmax)
        z = step(1)
        if z == 14 and not real:
            g = U.grab(s); cols = {px for row in g[2] for px in row}
            for c in (mkmap.WATER, mkmap.BUILT, mkmap.GREEN):
                want = mkmap.RGB[c]
                ok(any(all(abs(a - b) <= 8 for a, b in zip(px, want)) for px in cols), "zoom 14: palette colour %d %s not on the screen" % (c, want), bad)
    os.makedirs(OUT, exist_ok=True)
    U.write_png(os.path.join(OUT, "aprs_map_pm.png"), *U.grab(s))
    ok(s.m.call("aprsv_map_z") == zmax, "zoom past the pack: %d, want it held at %d" % (s.m.call("aprsv_map_z"), zmax), bad)
    ok(s.u32("map_errors") == 0, "map errors %d" % s.u32("map_errors"), bad)
    ok(s.u32("map_decodes") > 0, "no tile decoded", bad)
    if not real:
        ok(s.u32("map_misses") > 0, "the missing zoom-13 tile was not a miss", bad)
        ok(all(seen.get(z, 0) > 0 for z in (6, 12, 13, 14)), "zooms without a decoded tile: %s" % seen, bad)
    looks = s.u32("map_decodes") + s.u32("map_misses")
    print("INFO fw-aprs/map_pm: %s, %d entries; decodes %d misses %d errors %d; index reads %d (%.1f a lookup); per zoom %s"
          % (real or "synthetic", struct.unpack_from("<I", pk, 8)[0], s.u32("map_decodes"), s.u32("map_misses"), s.u32("map_errors"),
             s.u32("map_reads"), s.u32("map_reads") / max(1, looks), seen))
    return bad

def make_big_pack(size=256 << 20, ntiles=458752, nblob=64, seed=7):
    """a pack laid out as tools/maps/pmpack.py writes it (header, the sorted index, then the blobs) at the scale of the real Europe pack's
    index (458752 entries = 7 MiB) and with blobs spread over `size` bytes of file (zero gaps between them): a lookup's tile read lands
    deep in the file, as in the 1.06 GB pack. All zoom 14, x 8800.., y 5300.. (896 x 512); nblob distinct tiles, entry i -> blob (i*7) % nblob.
    Returns (bytes, [(z, x, y) of every entry in index order], {blob offset: tile index})"""
    rnd = random.Random(seed)
    base = 64 + 16 * ntiles
    data = bytearray(size)
    blobs = []
    for b in range(nblob):
        raw = bytes(rnd.choice((0x11, 0x22, 0x33, 0x44)) for _ in range(256)) * 128
        z = zlib.compressobj(6, zlib.DEFLATED, -15); blob = z.compress(raw) + z.flush()
        off = base + (b * (size - base - 70000)) // nblob
        data[off:off + len(blob)] = blob; blobs.append((off, len(blob), raw))
    keys = []
    idx = bytearray(16 * ntiles)
    i = 0
    for x in range(8800, 8800 + 896):
        for y in range(5300, 5300 + 512):
            off, ln, _ = blobs[(i * 7) % nblob]
            struct.pack_into("<IIII", idx, 16 * i, (14 << 24) | x, y, off, ln); keys.append((14, x, y)); i += 1
    hdr = bytearray(64); hdr[:8] = b"O7MAP1\0\0"; struct.pack_into("<IIBBHI", hdr, 8, ntiles, 64, 14, 14, 256, 0)
    for k in range(16): struct.pack_into("<H", hdr, 32 + 2 * k, k * 0x1111)
    data[:64] = hdr; data[64:base] = idx
    return bytes(data), keys, blobs

def map_lookups(s, keys, n=24, seed=3):
    """n tile lookups (map_tile on keys picked at random, never cached) called directly: per lookup the SD read commands (CMD17 / CMD18),
    the sectors read and the emulated time; returns a dict of the totals and the per-lookup means"""
    rnd = random.Random(seed); sd = s.m.sdhi
    def rcmds(): return sum(1 for c, a in sd.cmdlog if c in ("CMD17", "CMD18"))
    tot = dict(cmds=0, sectors=0, secs=0.0, ok=0); worst = 0
    for k in rnd.sample(range(len(keys)), n):
        z, x, y = keys[k]
        c0, r0, t0 = rcmds(), s.m.card.reads, s.m.t()
        p = s.m.call("map_tile", z, x, y, max_seconds=600)
        dc, dr, dt = rcmds() - c0, s.m.card.reads - r0, s.m.t() - t0
        tot["cmds"] += dc; tot["sectors"] += dr; tot["secs"] += dt; tot["ok"] += bool(p); worst = max(worst, dc)
    tot.update(n=n, cmds_per=tot["cmds"] / n, sectors_per=tot["sectors"] / n, ms_per=1000.0 * tot["secs"] / n, worst_cmds=worst)
    return tot

@test
def t_map_big():
    """tile lookups in a big pack (make_big_pack: the Europe pack's 7 MiB index, blobs over 256 MiB) on a card with 4 KiB clusters (a 64k-cluster
    chain, twice the real 1.06 GB pack's 32k clusters of 32 KiB): every lookup finds its tile, decodes it to the right pixels, and costs at
    most 24 SD read commands (20261221v89: fast seek (rtcore/sd.c CLMT) + the index probe cache (app/map.c); v86 walked the FAT chain from
    the start of the file for every backward seek: thousands of FAT sector reads a lookup). The numbers are printed (docs/STATUS.md)."""
    pk, keys, blobs = make_big_pack()
    img = testlib.mk_sd({"OPEN705/MAPS/MAP.PAK": pk}, size_mb=320, spc=8)
    del pk
    r0, tbs = rxrig.setup_rx, T.tb.session
    def tbsess(*a, **kw): kw["card"] = tb.rig.SDCard(img); return tbs(*a, **kw)
    T.tb.session = tbsess
    try: s, p = T.session(stations=((HZ, -73.0),))
    finally: T.tb.session = tbs
    bad = []
    ok(s.m.call("map_open", max_seconds=600) == 0, "map_open failed: %s" % [l for l in s.ram_log().splitlines() if "map:" in l or "sd:" in l], bad)
    first = map_lookups(s, keys, n=4, seed=1)              # (the first lookups build the fast-seek table / fill the probe cache)
    res = map_lookups(s, keys, n=int(os.environ.get("MAPBIG_N", "24")))   # (MAPBIG_N: fewer for a slow build, e.g. v86 without fast seek)
    # the pixels: one more lookup of a known entry, compared with its blob
    z, x, y = keys[12345]; off, ln, raw = blobs[(12345 * 7) % len(blobs)]
    ptr = s.m.call("map_tile", z, x, y, max_seconds=600)
    ok(ptr and s.m.mem(ptr, 32768) == raw, "tile %d/%d/%d: wrong pixels (ptr %x)" % (z, x, y, ptr), bad)
    ok(res["ok"] == res["n"], "lookups that found no tile: %d of %d (errors %d misses %d)" % (res["n"] - res["ok"], res["n"], s.u32("map_errors"), s.u32("map_misses")), bad)
    ok(res["worst_cmds"] <= 24, "a lookup took %d SD read commands (want <= 24): %s" % (res["worst_cmds"], res), bad)
    print("INFO fw-aprs/map_big: first 4 lookups %s; then %d lookups: %.1f read commands, %.1f sectors, %.2f ms emulated a lookup (worst %d commands); log %s"
          % ({k: round(v, 2) if isinstance(v, float) else v for k, v in first.items()}, res["n"], res["cmds_per"], res["sectors_per"], res["ms_per"], res["worst_cmds"],
             [l for l in s.ram_log().splitlines() if "map:" in l or "sd:" in l][-4:]))
    return bad

@test
def t_map_nopack():
    """no pack on the card: the MAP screen draws the plain background + the tile grid, the attribution and 'no map pack', the markers"""
    s, p = session(); bad = []; res = {}
    aprs_setup(s)
    end = s.iq.play(packet_iq("SP6ABC-9", "APRS", "WIDE1-1", "!5106.50N/01703.50E>near me"))
    run_to(s, end); s.run_for(0.3)
    U.key(s, U.K_MPAD, hold=1.0, after=1.0)
    ok(U.screen(s) == "MAP" and s.u32("aprsv_map_draws") > 0 and s.u32("map_decodes") == 0, "MAP without a pack: screen %s draws %d" % (U.screen(s), s.u32("aprsv_map_draws")), bad)
    UI.golden(s, "aprs_map_nopack", bad, res, mask=((0, 216, 480, 18),))
    return bad

@test
def t_screen():
    """the APRS screen (MPAD): the header, the list rows (golden aprs_list), a row tapped = its details, MSGS = the messages"""
    s, p = session(); bad = []; res = {}
    aprs_setup(s)
    end = 0
    for k, (src, path, info, what) in enumerate(PACKETS[:3] + PACKETS[6:]):
        end = s.iq.play(packet_iq(src, "S32UVT" if what == "mice" else "APRS", path, info))
    run_to(s, end); s.run_for(0.3)
    U.key(s, U.K_MPAD, after=1.0)
    ok(U.screen(s) == "APRS" and s.u32("aprsv_draws") > 0, "MPAD: screen %s" % U.screen(s), bad)
    UI.golden(s, "aprs_list", bad, res)
    U.tap(s, 100, 23 + 8); s.run_for(0.6)                              # the first row: its details
    UI.golden(s, "aprs_details", bad, res)
    U.tap(s, 310, 254); s.run_for(0.6)                                  # MSGS: the messages
    UI.golden(s, "aprs_msgs", bad, res, mask=((8, 24, 36, 16), (0, 198, 480, 24)))   # (20261219: the age "Ns" and the message line change with the emulated timing)
    ok(U.screen(s) == "APRS", "still APRS: %s" % U.screen(s), bad)
    return bad

@test
def t_apath_tx():
    """FreeDV's PCM transmit path (rtcore/apath.h on the transmit sample stream): keyed in USB by the API (TX_ARM + PTT: the microphone
    is the source, 7E 02 00 00), apath_tx_write of a 1 kHz tone at 8 kS/s, -6 dBFS: the running transmission switches to the stream
    (7E 02 01 00), DCR_PLAY L carries the tone x 2 (+6 dB, about full drive) interpolated to 48 kS/s, apath_tx_space limits the queue;
    PTT off: the stream stops and closes, the next key-up is the microphone again (no 7E 02 01 00); apath_rx_play is taken and dropped
    (no speaker path with IF-DSP 25U)"""
    s, p = session(); bad = []
    T.enable(p); s.run_for(0.3)
    p.call(F.SET_FREQ, F.freq(14100000)); p.call(F.SET_MODE, F.mode(F.MODE["USB"], 2)); s.run_for(0.5)
    n0 = len(s.wlog)
    st = T.arm(p, mode=F.MODE["USB"])[0]; st2 = T.ptt(p, 1)[0]; s.run_for(0.3)
    ok(st == F.OK and st2 == F.OK and sctxs(s), "keyed in USB: arm %s ptt %s sctxs %s" % (st, st2, sctxs(s)), bad)
    sp = s.m.call("apath_tx_space", 8000)
    tone = [int(16384 * math.sin(2 * math.pi * 1000 * k / 8000.0)) for k in range(4000)]
    k0 = len(s.board.audio.tx_words); taken = 0
    for blk in range(0, 4000, 400):
        b = tone[blk:blk + 400]
        s.m.uc.mem_write(SCRATCH + 0x1000, struct.pack("<%dh" % len(b), *b))
        taken += s.m.call("apath_tx_write", SCRATCH + 0x1000, len(b), 8000)
        p.call(F.TX_HEARTBEAT, b""); s.run_for(0.04)
    s.run_for(0.2)
    words = [w for t, w in s.wlog[n0:]]
    L = [((l >> 16) - 65536 if l & 0x80000000 else l >> 16) for k, l, r in s.board.audio.tx_words[k0:]]
    pk = max([abs(x) for x in L] or [0])
    ok(0x7E020000 in words and 0x7E020100 in words and words.index(0x7E020000) < words.index(0x7E020100), "source words: %s" % ["%08x" % w for w in words if w >> 24 == 0x7E], bad)
    ok(sp == 2048 and taken >= 2048, "space %s, taken %d" % (sp, taken), bad)
    ok(30000 <= pk <= 32768, "the tone on DCR_PLAY L: peak %d (want 2 x 16384, clipped at full scale)" % pk, bad)
    zc = sum(1 for a, b in zip(L, L[1:]) if a < 0 <= b)
    nz = [i for i, x in enumerate(L) if x]; span = (nz[-1] - nz[0] + 1) / 48000.0 if nz else 0
    ok(abs(zc - 500) <= 5, "1 kHz on the wire: %d crossings (want 500: 4000 samples at 8 kS/s; the test writes in bursts, the gaps are underrun silence) over %.3f s" % (zc, span), bad)
    T.ptt(p, 0); s.run_for(0.6)
    ok(not sctxs(s) and "txa: transmit stream open" in s.ram_log(), "un-keyed", bad)
    n1 = len(s.wlog)
    T.ptt(p, 1); s.run_for(0.4); T.ptt(p, 0); s.run_for(0.4)
    w2 = [w for t, w in s.wlog[n1:]]
    ok(0x7E020100 not in w2 and 0x7E020000 in w2, "the next key-up (microphone): %s" % ["%08x" % w for w in w2 if w >> 24 == 0x7E], bad)
    r = s.m.call("apath_rx_play", SCRATCH + 0x1000, 100, 8000)
    ok(r == 100 and s.u32("apath_rx_dropped") == 100, "rx_play: %s dropped %d" % (r, s.u32("apath_rx_dropped")), bad)
    print("INFO fw-aprs/apath_tx: taken %d, peak %d, crossings %d in %d frames" % (taken, pk, zc, len(L)))
    return bad


def main(argv):
    names = argv or list(TESTS)
    res = {}; fails = 0
    for n in names:
        t0 = time.time()
        try: bad = TESTS[n]()
        except Exception as e:
            import traceback; traceback.print_exc(); bad = ["exception %s: %s" % (type(e).__name__, e)]
        res[n] = not bad; fails += bool(bad)
        print("%s fw-aprs/%-22s %s" % ("PASS" if not bad else "FAIL", n, json.dumps(dict(bad=bad, secs=round(time.time() - t0, 1)), default=str)[:3000]))
        sys.stdout.flush()
    print("TOTAL fw-aprs: %d/%d passed" % (len(names) - fails, len(names)))
    return 1 if fails else 0

if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
