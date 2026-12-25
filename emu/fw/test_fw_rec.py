#!/usr/bin/env python3
"""Emulation tests of the tape recorder (GitHub issue 7: main/firmware/rtcore/rec.c, txa.c / apath.c's recorder link, app/recui.c; IF-DSP 27C
word 7E 0C 00 02, dsp/CONTRACT.md 7.2): suite `fw-rec`.

    scripts/dk.sh test python3 emu/fw/test_fw_rec.py [test ...]

Rig: test_fw_apath's (the transmitter, the IF-DSP link model, the IQ stream model, SSIF0 / DMAC audio models) with the debug word E000007C
answered as 27C (bit 31 the CPU audio paths, bit 30 the recorder). The IF-DSP's side (what it puts on DCX_REC with bit 1: the receive audio
before the AF law, the modulation keyed, the low pass) is checked on the SHARC model by dsp/tools/apathcheck.py group recorder; here the
CPU side with synthetic DCX_REC audio: s.board.audio.rx_source gives a 700 Hz tone while receiving and a 1000 Hz tone while keyed.
Tests:
  rxtx      UTC set, `rec start` in receive -> 7E 0C 00 02, \\OPEN705\\REC\\YYYYMMDD_HHMMSS.WAV; keyed 1.5 s (USB, PTT), receive again,
            `rec stop`: RIFF / fmt (PCM mono 12000 Hz 16 bit) / data sizes consistent, "cue " + LIST adtl labels TX / RX at the key-up and the
            un-key, the samples: 700 Hz at the receive level before / after, 1000 Hz between the cues (crossings, amplitude: the R slot >> 16
            of every 4th frame), the length ~ the time recorded; 7E 0C 00 00 after the stop; fsck clean; rec_poll's longest pass
  rxonly    rectx=0 (stored): the keyed time left out (only 700 Hz in the file, the cue pair at the join)
  split     rec_split_ms = 2 s: seamless files (REC_nnnn.WAV without a time), the sample counts add up to the whole, every file valid
  cardgone  recording 7 s, the card pulled: stopped "SD card removed", no FatFs call on the gone card, no crash; the card back: the file
            on it valid up to the last 5 s header (sizes consistent with its length, the tone in it); a new recording works on it
  writefail the card refuses every write mid-recording: stopped "SD card full or write error", the state idle; a nearly full card: start
            refused "SD card full"
  poweroff  rec_finish (power.c state_flush: every power-off / reset) while recording: the ring written, header and cues, the file closed
  play      a 12 kHz 1 kHz WAV in \\OPEN705\\REC: `play` -> the receiver muted (7E 0D 00 03), DCR_PLAY L the tone x 2 at 48 kS/s, the
            end restores the mute (7E 0D 00 00 / the wire stops), recstat "idle: done"; a stereo / 8-bit file and a missing one refused;
            a key-up stops the playback
  ui        QUICK > Record starts it (the RT-core's recstat REC), the home indicator row (vfo.ind) shows "REC 0:00:0x"; MENU > Audio >
            Recorder > Recordings lists the file, a tap plays it ("PLAYING - tap: stop", indicator "PLAY ..."), Stop playback ends it;
            Record TX / Split files go to the RT-core (rectx / recsplit stored)
  oldifdsp  an IF-DSP without the recorder bit (27A: E000007C bit 30 = 0): `rec start` refused, no 7E 0C word, no file"""
import math, os, struct, sys, time, json
HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE); ROOT = os.path.dirname(EMU)
sys.path.insert(0, HERE); sys.path.insert(0, EMU)
import test_fw_boot as tb
import test_fw_tx as T
import test_fw_apath as A
import test_fw_time as TM
import rxrig, iqrig, testlib
import fwrig as F

TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
ok = tb.ok
SCR = A.SCRATCH
FS = 48000
RX_HZ, RX_LVL, TX_HZ, TX_LVL = 700.0, 0.30, 1000.0, 0.20


def session(rec=True, card=None):
    """the fw-apath rig; E000007C answered as 27C (rec=True: bit 30 the recorder) or as 27A"""
    r0 = rxrig.setup_rx
    box = {}
    def setup_rx(*a, **kw):
        inner = r0(*a, **kw)
        def setup(s): inner(s); box["iq"] = iqrig.IqDsp(s, caps=A.CAPS)
        setup.__module__ = "dsprig"
        return setup
    rxrig.setup_rx = setup_rx
    t0 = tb.session
    if card is not None: tb.session = lambda *a, **kw: t0(*a, card=card, **kw)
    try: s, p = T.session()
    finally: rxrig.setup_rx = r0; tb.session = t0
    s.iq = box["iq"]
    st = s.apst = dict(w0c=0, w0d=0, tx=False)
    h = s.board.dspfpga.words; cb0 = h.cb
    def cb(w):
        cb0(w)
        if w >> 16 == 0x7E0C: st["w0c"] = w & 0xFF
        elif w >> 16 == 0x7E0D: st["w0d"] = w & 0xFF
        elif w == 0xE000007C: s.e0ans = 0x80000000 | (0x40000000 if rec else 0) | st["w0d"] << 16 | st["w0c"]
    h.cb = cb
    def src(ch, n0, n):                     # DCX_REC: both slots the same sample (27C); 700 Hz receiving, 1000 Hz keyed
        hz, lv = (TX_HZ, TX_LVL) if st["tx"] else (RX_HZ, RX_LVL)
        out = []
        for i in range(n0, n0 + n):
            if ch != 0: out.append((0, 0)); continue
            v = (int(lv * 0x7FFFFF * math.sin(2 * math.pi * hz * i / FS)) << 8) & 0xFFFFFFFF
            out.append((v, v))
        return out
    s.board.audio.rx_source = src
    s.m.call("apath_cap_reset"); s.run_for(0.3)
    return s, p


def th(s, name): return s.syms[name] | 1      # (rtcore/rec.c is Thumb-2: fw.sym (nm -n) lists the entry without bit 0)


def con(s, line):
    cmd, _, a = line.partition(" ")
    s.m.uc.mem_write(SCR, cmd.encode() + b"\0"); s.m.uc.mem_write(SCR + 0x40, a.encode() + b"\0")
    n = A.ival(s.m.call(th(s, "rec_console"), SCR, SCR + 0x40, SCR + 0x100, 900))
    return s.m.mem(SCR + 0x100, max(n, 0)).decode(errors="replace")


def put(s, kv):
    s.m.uc.mem_write(SCR + 0x800, kv.encode().ljust(120, b"\0"))
    return A.ival(s.m.call(th(s, "rec_put"), SCR + 0x800))


def stat(s): return con(s, "rec stat")
def ls(s): return sorted(x.rsplit("/", 1)[-1] for x in testlib.sd_ls(s.card.img if hasattr(s, "card") else s.m.card.img, "/OPEN705/REC") if x.upper().endswith(".WAV"))
def card_of(s): return s.m.sdhi.card
def w0c(s, n0=0): return A.allw(s, n0, 0x0C)


def parse_wav(b):
    """-> dict(rate, ch, bits, data(list of int16), riff, cues [(id, pos)], labels {id: text}, data_hdr) or a string why not"""
    if not b or len(b) < 44 or b[:4] != b"RIFF" or b[8:12] != b"WAVE": return "not RIFF / WAVE (%r)" % (b[:12] if b else b)
    o, r = 12, dict(riff=struct.unpack("<I", b[4:8])[0], cues=[], labels={}, size=len(b))
    while o + 8 <= len(b):
        cid, sz = b[o:o + 4], struct.unpack("<I", b[o + 4:o + 8])[0]
        body = b[o + 8:o + 8 + sz]
        if cid == b"fmt ": r["fmt"], r["ch"], r["rate"] = struct.unpack("<HHI", body[:8]); r["bits"] = struct.unpack("<H", body[14:16])[0]
        elif cid == b"data":
            r["data_hdr"] = sz; body = b[o + 8:o + 8 + sz]
            r["data"] = list(struct.unpack("<%dh" % (len(body) // 2), body[:len(body) // 2 * 2]))
        elif cid == b"cue ":
            n = struct.unpack("<I", body[:4])[0]
            r["cues"] = [struct.unpack("<II", body[4 + 24 * i:12 + 24 * i]) for i in range(n)]
        elif cid == b"LIST" and body[:4] == b"adtl":
            q = 4
            while q + 12 <= len(body):
                lid, lsz, cue = body[q:q + 4], struct.unpack("<I", body[q + 4:q + 8])[0], struct.unpack("<I", body[q + 8:q + 12])[0]
                if lid == b"labl": r["labels"][cue] = body[q + 12:q + 8 + lsz].split(b"\0")[0].decode()
                q += 8 + lsz + (lsz & 1)
        o += 8 + sz + (sz & 1)
    return r


def tone_ok(x, hz, lvl, rate=12000, tol=0.05):
    if len(x) < 600: return False, "only %d samples" % len(x)
    zc = A.crossings(x)
    am = math.sqrt(2.0 * sum(v * v for v in x) / len(x)) / 32767.0
    want = len(x) * hz / rate
    good = abs(zc - want) <= max(3, 0.02 * want) and abs(am - lvl) <= tol * lvl
    return good, "%d samples, %d crossings (want %.0f = %g Hz), amplitude %.4f (want %.3f)" % (len(x), zc, want, hz, am, lvl)


def wait_rec(s, on=True, secs=3.0):
    t0 = s.m.t()
    while s.m.t() - t0 < secs:
        st = stat(s)
        if st.startswith("rec: REC") == on: return st
        s.run_for(0.1)
    return stat(s)


def keyed(s, p, secs, hb=True):
    st = s.apst
    T.enable(p); s.run_for(0.2)
    p.call(F.SET_FREQ, F.freq(14100000)); p.call(F.SET_MODE, F.mode(F.MODE["USB"], 2)); s.run_for(0.3)
    a = T.arm(p, mode=F.MODE["USB"])[0]
    st["tx"] = True
    b = T.ptt(p, 1)[0]
    t0 = s.m.t()
    while s.m.t() - t0 < secs:
        p.call(F.TX_HEARTBEAT, b""); s.run_for(0.1)
    was = T.sctxs(s)
    T.ptt(p, 0); s.run_for(0.05); st["tx"] = False
    s.run_for(0.4)
    return a == F.OK and b == F.OK and was


def segs(r):
    """the data between the cues: [(label of the cue it starts at or 'start', samples)]"""
    cut = [0] + [c[1] for c in r["cues"]] + [len(r["data"])]
    names = ["start"] + [r["labels"].get(c[0], "?") for c in r["cues"]]
    return [(names[i], r["data"][cut[i]:cut[i + 1]]) for i in range(len(cut) - 1)]


def trim(x, n=2400): return x[n:-n] if len(x) > 2 * n + 600 else []


@test
def t_rxtx():
    s, p = session(); bad = []; res = {}
    ok(TM.time_set(p, 1798193472_000, 2) == F.OK, "TIME_SET 2026-12-25 10:11:12 UTC (MANUAL)", bad)
    s.run_for(0.3)
    d0 = len(s.board.dspfpga.words)
    res["start"] = con(s, "rec start")
    st = wait_rec(s)
    ok(st.startswith("rec: REC 0:00:0") and ".WAV" in st, "recording: %r" % st, bad)
    ok(0x7E0C0002 in w0c(s, d0), "7E 0C 00 02 sent: %s" % A.hx(w0c(s, d0)), bad)
    s.run_for(2.0)
    kd = keyed(s, p, 1.5)
    ok(kd, "keyed in USB 1.5 s", bad)
    ok(0x7E0C0001 not in w0c(s, d0), "no microphone-tap word (bit 0) while recording a microphone transmission: %s" % A.hx(w0c(s, d0)), bad)
    s.run_for(2.0)
    res["stat"] = stat(s)
    d1 = len(s.board.dspfpga.words)
    con(s, "rec stop"); st = wait_rec(s, on=False)
    ok("idle: stopped" in st, "stopped: %r" % st, bad)
    s.run_for(0.3)
    ok(w0c(s, d1)[-1:] == [0x7E0C0000], "7E 0C 00 00 after the stop: %s" % A.hx(w0c(s, d1)), bad)
    names = ls(s); res["files"] = names
    ok(len(names) == 1 and len(names[0]) == 19 and names[0].startswith("20261225_1011") and names[0].endswith(".WAV"), "one file YYYYMMDD_HHMMSS.WAV of the UTC set (20261225_1011ss): %s" % names, bad)
    b = testlib.sd_read(card_of(s).img, "OPEN705/REC/" + names[0]) if names else None
    r = parse_wav(b)
    if isinstance(r, str): ok(False, r, bad); return bad
    n = len(r["data"])
    res["wav"] = dict(rate=r.get("rate"), ch=r.get("ch"), bits=r.get("bits"), n=n, riff=r["riff"], size=r["size"], cues=r["cues"], labels=r["labels"])
    ok(r.get("fmt") == 1 and r.get("ch") == 1 and r.get("rate") == 12000 and r.get("bits") == 16, "PCM mono 12000 Hz 16 bit: %s" % res["wav"], bad)
    ok(r["riff"] == r["size"] - 8 and r["data_hdr"] == 2 * n, "RIFF size %d = file %d - 8, data %d = 2 x %d samples" % (r["riff"], r["size"], r["data_hdr"], n), bad)
    ok(len(r["cues"]) == 2 and [r["labels"].get(c[0]) for c in r["cues"]] == ["TX", "RX"], "cues TX / RX: %s %s" % (r["cues"], r["labels"]), bad)
    ok(5.0 * 12000 <= n <= 8.5 * 12000, "length %.2f s (recorded ~6.5 s)" % (n / 12000.0), bad)
    sg = segs(r)
    if len(sg) == 3:
        for (nm, x), (hz, lv) in zip(sg, ((RX_HZ, RX_LVL), (TX_HZ, TX_LVL), (RX_HZ, RX_LVL))):
            g, why = tone_ok(trim(x), hz, lv)
            ok(g, "segment %s: %s" % (nm, why), bad)
        tx_s = len(sg[1][1]) / 12000.0
        ok(1.2 <= tx_s <= 2.2, "the keyed segment %.2f s (keyed 1.5 s)" % tx_s, bad)
    fs = testlib.sd_fsck(card_of(s).img)
    ok(fs[0] == 0, "fsck %s" % (fs,), bad)
    us = s.u32("rec_poll_us_max")
    ok(us < 60000, "rec_poll's longest pass %d us" % us, bad)
    ok(s.wdt_reset_at is None, "watchdog reset at %s" % s.wdt_reset_at, bad)
    print("INFO fw-rec/rxtx: %s" % json.dumps(res)[:1500])
    return bad


@test
def t_rxonly():
    s, p = session(); bad = []
    ok(put(s, "rectx=0") == 2, "rectx=0 is a stored key (2)", bad)
    s.m.uc.mem_write(SCR + 0x800, b"rectx=0".ljust(120, b"\0"))
    s.m.call("rt_setting_put", SCR + 0x800, SCR + 0x900); s.run_for(0.2)
    ok("tx left out" in stat(s), "rec stat: %r" % stat(s)[-160:], bad)
    con(s, "rec start"); wait_rec(s); s.run_for(1.5)
    keyed(s, p, 1.5); s.run_for(1.5)
    con(s, "rec stop"); wait_rec(s, on=False); s.run_for(0.3)
    names = ls(s)
    r = parse_wav(testlib.sd_read(card_of(s).img, "OPEN705/REC/" + names[0])) if names else "no file"
    if isinstance(r, str): ok(False, r, bad); return bad
    n = len(r["data"]); x = r["data"]
    ok(len(r["cues"]) == 2 and r["cues"][1][1] - r["cues"][0][1] < 1200, "the cue pair at the join: %s" % r["cues"], bad)
    g, why = tone_ok(x[1200:-1200], RX_HZ, RX_LVL, tol=0.08)
    ok(g and n < 4.5 * 12000, "only the receive tone, %.2f s: %s" % (n / 12000.0, why), bad)
    return bad


@test
def t_split():
    s, p = session(); bad = []
    s.m.uc.mem_write(s.syms["rec_split_ms"], struct.pack("<I", 2000))
    con(s, "rec start"); wait_rec(s); s.run_for(5.2)
    con(s, "rec stop"); wait_rec(s, on=False); s.run_for(0.3)
    names = ls(s)
    ok(len(names) >= 2 and len(set(names)) == len(names), "split files (the emulated RTC gives a time: YYYYMMDD_HHMMSS.WAV each): %s" % names, bad)
    tot = 0; phase_ok = True
    for nm in names:
        r = parse_wav(testlib.sd_read(card_of(s).img, "OPEN705/REC/" + nm))
        if isinstance(r, str): ok(False, "%s: %s" % (nm, r), bad); continue
        ok(r["riff"] == r["size"] - 8 and r["data_hdr"] == 2 * len(r["data"]), "%s: sizes riff %d data %d file %d" % (nm, r["riff"], r["data_hdr"], r["size"]), bad)
        g, why = tone_ok(r["data"][100:-100], RX_HZ, RX_LVL)
        ok(g, "%s: %s" % (nm, why), bad)
        tot += len(r["data"])
    ok(4.5 * 12000 <= tot <= 6.5 * 12000, "the files together %.2f s (recorded ~5.5 s, seamless)" % (tot / 12000.0), bad)
    return bad


@test
def t_cardgone():
    s, p = session(); bad = []
    card = card_of(s)
    con(s, "rec start"); wait_rec(s); s.run_for(7.0)
    s.m.sdhi.eject(); s.run_for(0.6)
    st = stat(s)
    ok("idle: SD card removed" in st, "after the removal: %r" % st, bad)
    s.run_for(0.5)
    s.m.sdhi.insert(card); s.run_for(1.5)
    names = ls(s)
    r = parse_wav(testlib.sd_read(card.img, "OPEN705/REC/" + names[0])) if names else "no file"
    if isinstance(r, str): ok(False, r, bad); return bad
    n = len(r["data"])
    ok(r["data_hdr"] >= 4.5 * 24000 and r["riff"] == 36 + r["data_hdr"] and r["size"] >= 44 + r["data_hdr"], "the file of the pulled card: data %d bytes in the header (>= 4.5 s), riff %d, file %d" % (
        r["data_hdr"], r["riff"], r["size"]), bad)
    g, why = tone_ok(r["data"][1200:-1200], RX_HZ, RX_LVL)
    ok(g, "its audio: %s" % why, bad)
    con(s, "rec start"); st = wait_rec(s); s.run_for(1.0); con(s, "rec stop"); wait_rec(s, on=False)
    ok(st.startswith("rec: REC") and len(ls(s)) == 2, "a new recording on the card put back: %r, files %s" % (st, ls(s)), bad)
    ok(s.wdt_reset_at is None, "watchdog reset at %s" % s.wdt_reset_at, bad)
    return bad


@test
def t_writefail():
    s, p = session(); bad = []
    con(s, "rec start"); wait_rec(s); s.run_for(1.5)
    card_of(s).fail_writes = True; s.run_for(1.5)
    st = stat(s)
    ok("idle: SD card full or write error" in st or "SD card write error" in st, "writes refused: %r" % st, bad)
    card_of(s).fail_writes = False
    ok(s.wdt_reset_at is None, "watchdog reset at %s" % s.wdt_reset_at, bad)
    # a nearly full card: the start refused (FSINFO free count < 4 MiB)
    big = testlib.mk_sd({"FILL.BIN": b"\0" * (61 * 1024 * 1024)}, size_mb=64)
    s2, p2 = session(card=tb.rig.SDCard(big))
    r = con(s2, "rec start"); s2.run_for(0.5)
    st = stat(s2)
    ok("idle: SD card full" in st and not ls(s2), "nearly full card: %r / %r, files %s" % (r, st, ls(s2)), bad)
    return bad


@test
def t_poweroff():
    s, p = session(); bad = []
    con(s, "rec start"); wait_rec(s); s.run_for(1.0)
    keyed(s, p, 0.8); s.run_for(0.6)
    s.m.call(th(s, "rec_finish")); s.run_for(0.2)
    st = stat(s)
    names = ls(s)
    r = parse_wav(testlib.sd_read(card_of(s).img, "OPEN705/REC/" + names[0])) if names else "no file"
    if isinstance(r, str): ok(False, r, bad); return bad
    ok("power-off" in st and r["riff"] == r["size"] - 8 and r["data_hdr"] == 2 * len(r["data"]) and len(r["cues"]) == 2,
       "closed at power-off: %r, riff %d file %d data %d, cues %s" % (st, r["riff"], r["size"], r["data_hdr"], r["cues"]), bad)
    ok(len(r["data"]) >= 2.0 * 12000, "everything up to the call in it: %.2f s" % (len(r["data"]) / 12000.0), bad)
    return bad


def wav(rate=12000, ch=1, bits=16, smp=()):
    data = struct.pack("<%dh" % len(smp), *smp) if bits == 16 else bytes(len(smp))
    fmt = struct.pack("<HHIIHH", 1, ch, rate, rate * ch * bits // 8, ch * bits // 8, bits)
    return b"RIFF" + struct.pack("<I", 4 + 24 + 8 + len(data)) + b"WAVEfmt " + struct.pack("<I", 16) + fmt + b"data" + struct.pack("<I", len(data)) + data


@test
def t_play():
    tone = [int(8000 * math.sin(2 * math.pi * 1000 * k / 12000.0)) for k in range(12000)]
    files = {"OPEN705/REC/T.WAV": wav(smp=tone), "OPEN705/REC/ST.WAV": wav(ch=2, smp=tone[:2000]), "OPEN705/REC/B8.WAV": wav(bits=8, smp=tone[:2000])}
    s, p = session(card=tb.rig.SDCard(testlib.mk_sd(files, size_mb=64))); bad = []; res = {}
    for nm, want in (("ST.WAV", "not a mono"), ("B8.WAV", "not a mono"), ("NONE.WAV", "no such file")):
        r = con(s, "play " + nm)
        ok(want in r, "play %s: %r" % (nm, r), bad)
    d0 = len(s.board.dspfpga.words); k0 = len(s.board.audio.tx_words)
    r = con(s, "play T.WAV")
    ok("playing" in r, "play T.WAV: %r" % r, bad)
    s.run_for(0.6); res["mid"] = stat(s)
    ok(res["mid"].startswith("rec: PLAY 0:00:0") and "T.WAV" in res["mid"], "recstat while playing: %r" % res["mid"], bad)
    s.run_for(1.4)
    ws = A.allw(s, d0, 0x0D)
    L = [A.s16(l) for k, l, rr in s.board.audio.tx_words[k0:]]
    nz = [i for i, v in enumerate(L) if v]
    x = L[nz[0]:nz[-1] + 1] if nz else []
    pk = max([abs(v) for v in x] or [0]); zc = A.crossings(x)
    ok(0x7E0D0003 in ws and 0x7E0D0001 not in ws, "the playback with the receiver muted (7E 0D 00 02 = the mute first, then 00 03): 7E 0D %s" % A.hx(ws), bad)
    ok(0.9 * 48000 <= len(x) <= 1.2 * 48000 and 15500 <= pk <= 16300 and abs(zc - len(x) / 48.0) <= 4, "DCR_PLAY L: %d frames (1 s), peak %d (want 2 x 8000), %d crossings (want %.0f: 1 kHz)" % (
        len(x), pk, zc, len(x) / 48.0), bad)
    s.run_for(0.8)
    st = stat(s); ws = A.allw(s, d0, 0x0D)
    ok("idle: done" in st and ws[-1:] == [0x7E0D0000], "the end: %r, 7E 0D %s (want the mute restored: 00 00 last)" % (st, A.hx(ws)), bad)
    # a key-up stops the playback
    con(s, "play T.WAV"); s.run_for(0.3)
    keyed(s, p, 0.3, hb=True)
    st = stat(s)
    ok("idle: stopped: transmitting" in st, "a key-up stops it: %r" % st, bad)
    print("INFO fw-rec/play: %s" % json.dumps(res))
    return bad


BIND = None
def bind_of(name):
    global BIND
    if BIND is None:
        src = open(os.path.join(ROOT, "main", "firmware", "app", "lay.c")).read()
        a = src.index("bind_name[B_N] = {"); b = src.index("};", a)
        BIND = [t.strip().strip('"') for t in src[a + len("bind_name[B_N] = {"):b].replace("\n", " ").split(",") if t.strip().startswith('"')]
    return BIND.index(name)


def ind(s):
    n = A.ival(s.m.call("ui_bind_text", bind_of("vfo.ind"), 0, SCR + 0x200, 64))
    return s.m.mem(SCR + 0x200, 64).split(b"\0")[0].decode(errors="replace")


def rows(s):
    n = A.ival(s.m.call("rad_menu_count"))
    out = []
    for i in range(n):
        a = s.m.call("rad_menu_item", i)
        s.m.call("rad_menu_val", i, SCR + 0x300, 64)
        out.append((s.m.mem(a, 48).split(b"\0")[0].decode(errors="replace"), s.m.mem(SCR + 0x300, 64).split(b"\0")[0].decode(errors="replace")))
    return out


def row_of(s, name):
    for i, (n, v) in enumerate(rows(s)):
        if n == name: return i
    return -1


@test
def t_ui():
    s, p = session(); bad = []; res = {}
    s.run_for(1.0)
    s.m.call("rad_quick_open"); s.run_for(0.3)
    i = row_of(s, "Record")
    ok(i >= 0, "QUICK has Record: %s" % rows(s), bad)
    s.m.call("rad_menu_do", i, 0); s.run_for(2.5)
    st = stat(s); res["ind"] = ind(s)
    ok(st.startswith("rec: REC") and res["ind"].startswith("REC 0:00:0"), "QUICK > Record: %r, indicator %r" % (st, res["ind"]), bad)
    ok(rows(s)[i][1].startswith("RECORDING"), "the Record row: %r" % (rows(s)[i],), bad)
    s.m.call("rad_menu_do", i, 0); s.run_for(1.0)
    ok(stat(s).startswith("rec: idle: stopped"), "QUICK > Record again stops: %r" % stat(s), bad)
    s.run_for(3.2)
    ok(ind(s) == "", "the indicator gone: %r" % ind(s), bad)
    # MENU > Audio > Recorder (the GROUP screen is up since QUICK: only the group changes)
    s.m.uc.mem_write(s.syms["set_grp"], struct.pack("<i", 1))               # G_AUDIO (menu.c: G_DISPLAY, G_AUDIO, ...)
    rr = rows(s); res["audio"] = rr
    g = row_of(s, "Recorder")
    ok(g >= 0, "MENU > Audio has Recorder: %s" % rr, bad)
    s.m.call("rad_menu_do", g, 0); s.run_for(0.5)
    rr = rows(s); res["rec"] = rr
    ok([n for n, v in rr] == ["Record", "Status", "Record TX", "Split files", "Recordings"], "MENU > Audio > Recorder rows: %s" % rr, bad)
    ok(dict(rr).get("Record TX") == "on (RX + TX)" and dict(rr).get("Split files") == "every 30 min", "defaults: %s" % rr, bad)
    grp_screen = s.u32("ui_cur")
    s.m.call("rad_menu_do", row_of(s, "Record TX"), 0); s.run_for(0.3)          # (an on / off row opens its CHOICE list)
    ch = rows(s); res["choice"] = ch
    s.m.call("rad_menu_do", 0, 0); s.run_for(0.5)                                # "off (RX only)": taken at once
    s.m.uc.mem_write(s.syms["ui_cur"], struct.pack("<i", grp_screen)); s.run_for(0.2)   # (back on the group: what OK would do)
    ok([n for n, v in ch][:2] == ["off (RX only)", "on (RX + TX)"] and "tx left out" in stat(s), "Record TX off reached the RT-core: choices %s, %r" % (ch, stat(s)[-120:]), bad)
    s.m.call("rad_menu_do", row_of(s, "Recordings"), 0); s.run_for(1.5)
    rr = rows(s); res["list"] = rr
    ok(len(rr) == 2 and rr[0][0] == "Stop playback" and rr[1][0].endswith(".WAV") and "tap: play" in rr[1][1], "Recordings: %s" % rr, bad)
    s.m.call("rad_menu_do", 1, 0); s.run_for(1.2)
    rr = rows(s); res["ind_play"] = ind(s)
    ok(rr[1][1] == "PLAYING - tap: stop" and res["ind_play"].startswith("PLAY 0:00:0"), "a tap plays it: %s, indicator %r" % (rr, res["ind_play"]), bad)
    s.m.call("rad_menu_do", 0, 0); s.run_for(1.2)
    ok(stat(s).startswith("rec: idle: stopped"), "Stop playback: %r" % stat(s), bad)
    print("INFO fw-rec/ui: %s" % json.dumps(res)[:2000])
    return bad


@test
def t_oldifdsp():
    s, p = session(rec=False); bad = []
    d0 = len(s.board.dspfpga.words)
    con(s, "rec start"); s.run_for(1.0)
    st = stat(s)
    ok("idle: the IF-DSP has no recorder" in st and not w0c(s, d0) and not ls(s), "27A: %r, 7E 0C %s, files %s" % (st, A.hx(w0c(s, d0)), ls(s)), bad)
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
        print("%s fw-rec/%-12s %s" % ("PASS" if not bad else "FAIL", n, json.dumps(dict(bad=bad, secs=round(time.time() - t0, 1)), default=str)[:3000]))
        sys.stdout.flush()
    print("TOTAL fw-rec: %d/%d passed" % (len(names) - fails, len(names)))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
