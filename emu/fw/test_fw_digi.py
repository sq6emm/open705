#!/usr/bin/env python3
"""Emulation tests of the decoder glue of the product firmware (main/firmware/dg/; docs/M3_PLAN.md WP3): group `fw`, suite `fw-digi`.
Owner: agent M3-C.

    scripts/dk.sh test python3 emu/fw/test_fw_digi.py [test ...]      (FW_FWM / FW_BUILD: another image)

The rig runs the image at CYC_PER_INSN = 2 (192 MIPS: the decoders get the CPU they get on the radio) and plays the IF-DSP's
side of the IQ stream itself: it writes stream mode-2 words (emu/fw/digigen.py stream(): fixtures emu/fw/fixtures/*.s16.gz ->
12 kS/s IQ -> groups of 8 words) set by set (4800 words = 50 ms of virtual time) straight into the IQ ring at O705_IQ_AREA,
with t_ms = the RT-core's ms clock at the instant the set's last word arrived (the exact virtual time of the 50 ms boundary, not when
the main loop happens to look), as rtcore/iq.c stamps the SSIF5 DMA's sets (M3-B: from the DMA's CRTB + the us clock, independent
of the main loop's timing). DIGI_JITTER_US (or the *_jitter tests): the image's test hook iq_test_jitter_us makes every main-loop
pass 2 .. N us longer at random (iq_poll), the decodes / dt / servo must not change. The stream's
sample k is UTC U0 + k / 12000 (a fixture period starts on a UTC period boundary); the image gets UTC by TIME_SET (manual)
through the aux ring pair. Decodes are read from the `=DIGI` log lines.
Cases: interface; FT8 (two fixtures, decodes == host decodes of the same capture: texts, SNR within 1 dB, dt within 0.1 s,
hh:mm:ss = the period); servo (clock 1.5 s fast -> TIME_SET decodes, FT8 decodes again with |dt| < 0.4 s within 3 periods);
lost (sets missing / ring overrun: no crash, damaged counted, decodes resume); fault (dg_fault from the main loop and a damaged
arena guard: re-init, the radio keeps running); soak (10 virtual minutes FT8: no skipped period, every period decoded);
stretch: ft4, wspr, jt4, pi4, q65. Q65 choices (2026-12-18): q65_combos (every period x submode against the library), q65_30a / q65_60a /
q65_60d (a decode at each period), q65_ui (the DIGI header label: tap = submode, hold = period, BAND = the Q65 dials), q65_store (dgq65
in block S across a restart). Spots (20261218, rtcore/spot.c, WLAN model + simulated network): spot_psk (PSKReporter datagrams of the
FT8 decodes, the locator from GPS then manual), spot_wspr (WSPRnet POSTs of the WSPR decodes, a refused connection retried)."""
import json, os, re, struct, sys, time
HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE); ROOT = os.path.dirname(EMU)
sys.path.insert(0, HERE); sys.path.insert(0, os.path.join(ROOT, "tools"))
import test_fw_boot as tb
import test_fw_console as tc
import fwrig as F
import digigen as G
import rig

rig.CYC_PER_INSN = int(os.environ.get("DIGI_CYC_PER_INSN", "2"))
TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
JITTER = [int(os.environ.get("DIGI_JITTER_US", "0"))]       # main-loop jitter (us) of every session (the image's iq_test_jitter_us)
ok = tb.ok
IQ = 0x20600000
DAY0 = 1765843200                          # 2025-12-16 00:00:00 UTC
CHUNK = 200000                             # instructions per rig step (~1 ms of virtual time at 2 cycles / instruction)


def run_until_t(s, t_end):
    m = s.m
    if m.t() >= t_end: return
    m.run(until=lambda: m.t() >= t_end or s.wdt_reset_at is not None, chunk=CHUNK, max_seconds=100000)


class Stream:
    """the IF-DSP + SSIF5 DMA side: periods of fixture audio -> mode-2 words -> the ring, one set per 50 ms of virtual time"""
    def __init__(self, s, fixtures, u_start_ms, t0=None):
        self.s = s; self.meta = G.meta(); self.fx = fixtures
        self.per = self.meta[fixtures[0]]["period_ms"]
        self.pairs = {}
        for n in set(fixtures):
            mt = self.meta[n]
            self.pairs[n] = G.iq12(G.period_audio(G.load(n), mt["period_ms"], mt["capture_ms"], mt["pre_ms"]))
        self.u0 = u_start_ms                     # UTC (ms, unix) of stream sample 0
        self.t0 = s.m.t() if t0 is None else t0  # virtual time of stream sample 0
        self.n = 0; self.seq = 0; self.skip = set(); self.pushed = 0; self.hold = 0
        self.head = struct.unpack("<I", s.m.mem(IQ + 16, 4))[0]
        self.cal_t = s.m.t(); self.cal_ms = s.m.call("ms_now")      # (the image's ms clock against virtual time, once)

    def ms_at(self, t):                          # the image's ms clock at virtual time t
        return int(self.cal_ms + (t - self.cal_t) * 1000.0) & 0xFFFFFFFF

    def utc_ms(self, t=None):                    # the true UTC at virtual time t
        return self.u0 + ((self.s.m.t() if t is None else t) - self.t0) * 1000.0

    def set_pairs(self, n):
        out = []; k = n * 600
        per_pairs = self.per * 12
        for j in range(600):
            u = self.u0 * 12 + k + j             # UTC in 1/12 ms
            pi = u // per_pairs; off = u % per_pairs
            out.append(self.pairs[self.fx[pi % len(self.fx)]][off])
        return out

    def push(self, n):
        w, self.seq = G.words(self.set_pairs(n), self.seq)
        if n in self.skip: return
        m = self.s.m; uc = m.uc
        h = self.head
        uc.mem_write(IQ + 128 + (h % 16) * 19200, w)
        clk = self.ms_at(self.t0 + (n + 1) * 0.05)       # (the set's end, whenever the image's main loop sees it)
        uc.mem_write(IQ + 64 + (h % 16) * 4, struct.pack("<I", clk))
        self.head = h + 1
        if self.hold: return                    # (the consumer is stalled: head is published by release())
        tail = struct.unpack("<I", m.mem(IQ + 20, 4))[0]
        if h + 1 - tail > 16:                   # the consumer is 16 sets behind: overwrite the oldest (o705api.h)
            lost = struct.unpack("<I", m.mem(IQ + 24, 4))[0]
            uc.mem_write(IQ + 20, struct.pack("<I", h + 1 - 16)); uc.mem_write(IQ + 24, struct.pack("<I", lost + 1))
        uc.mem_write(IQ + 16, struct.pack("<I", self.head))
        wt = struct.unpack("<I", m.mem(IQ + 32, 4))[0]
        uc.mem_write(IQ + 32, struct.pack("<I", (wt + 4800) & 0xFFFFFFFF))
        self.pushed += 1

    def release(self):
        """end of a consumer stall (hold): publish head; when the consumer is more than 16 sets behind, the producer has
        overwritten the oldest ones (tail advanced, lost_sets counted) - what rtcore/iq.c does while dg_poll does not run"""
        m = self.s.m; uc = m.uc
        tail = struct.unpack("<I", m.mem(IQ + 20, 4))[0]; lost = struct.unpack("<I", m.mem(IQ + 24, 4))[0]
        if self.head - tail > 16:
            uc.mem_write(IQ + 24, struct.pack("<I", lost + self.head - 16 - tail)); uc.mem_write(IQ + 20, struct.pack("<I", self.head - 16))
        uc.mem_write(IQ + 16, struct.pack("<I", self.head))
        self.hold = 0

    def run(self, seconds, every=None):
        """run the image for `seconds` of virtual time, pushing every set when it is complete"""
        t_end = self.s.m.t() + seconds
        while True:
            t_next = self.t0 + (self.n + 1) * 0.05
            if t_next > t_end: run_until_t(self.s, t_end); return
            run_until_t(self.s, t_next)
            if self.s.wdt_reset_at is not None: return
            self.push(self.n); self.n += 1
            if every and self.n % 20 == 0: every(self)


def time_set(s, unix_ms, src=2):
    p = F.Port(s)
    st = p.call(F.TIME_SET, struct.pack("<IHBx", int(unix_ms // 1000), int(unix_ms % 1000), src), t=0.002)[0]
    return st


DIGI = re.compile(r"=DIGI (\w+) (p?\d+) ([+-]\d+) ([+-]\d+\.\d+) (\d+\.\d) (-?\d+) (-?\d+) (.*)")
class Lines:
    def __init__(self, s): self.s = s; self.seen = []; self.keys = set(); self.other = []
    def poll(self):
        for ln in self.s.ram_log().splitlines():
            if "=DIGI " in ln:
                g = DIGI.search(ln)
                if g and ln not in self.keys:
                    self.keys.add(ln)
                    self.seen.append(dict(mode=g[1], t=g[2], snr=int(g[3]), dt=float(g[4]), freq=float(g[5]), q=int(g[6]), aux=int(g[7]), text=g[8].strip()))
            elif ("digi:" in ln or "FAULT" in ln) and ln not in self.keys:
                self.keys.add(ln); self.other.append(ln.strip()[-200:])
        return self.seen


def u32(s, name, off=0): return struct.unpack("<I", s.m.mem(s.syms[name] + off, 4))[0]


def fw_utc_ms(s):
    """the image's UTC now (ms, unix): api_utc_base extrapolated with its ms clock, as api_utc_get does"""
    us, ms, _src, _q, at = struct.unpack("<IHBBI", s.m.mem(s.syms["api_utc_base"], 12))
    d = (s.m.call("ms_now") - at) & 0xFFFFFFFF
    return us * 1000 + ms + (d if d < 0x80000000 else d - (1 << 32))


def setup(mode=1, sub=0, fixtures=("ft8a",), utc_err_ms=0, pre_s=3.0, boot_settle=2.5, start_at=None, s=None):
    """boot, UTC by TIME_SET (true + utc_err_ms), decoder on, stream from pre_s before a period boundary (s: a session already
    booted, e.g. with the WLAN model: spot_session)"""
    s = s or tb.session(); bad = []
    if JITTER[0]: s.m.uc.mem_write(s.syms["iq_test_jitter_us"], struct.pack("<I", JITTER[0]))
    run_until_t(s, s.m.t() + boot_settle)            # confirm(), MMU on
    per = G.meta()[fixtures[0]]["period_ms"]
    # the first period boundary at least pre_s ahead; true UTC now = boundary - pre_s
    b = DAY0 * 1000 + 12 * 3600 * 1000 + per * 40
    st = Stream(s, list(fixtures), b - int(pre_s * 1000))
    ok(time_set(s, st.utc_ms() + utc_err_ms) == F.OK, "TIME_SET", bad)
    # TIME_SET carries no measurement instant: rtcore/utc.c utc_set takes it as UTC at ms_now() of the pass that processes it, up to
    # a main-loop pass after the send (18..20 ms here, just after boot). The stream's UTC follows the UTC the image took, so the
    # decodes' dt does not depend on where in a pass the rig happened to send (v99 js8_slow: -19.3 ms against v98's -17.9 ms put
    # one JS8 Slow frame on the other side of its 0.16 s dt step). A deliberate clock error (utc_err_ms) stays in.
    st.u0 += int(round(fw_utc_ms(s) - st.utc_ms() - utc_err_ms))
    r = s.m.call("dg_start", mode, sub)
    ok(r == 0, "dg_start %d %d: %d" % (mode, sub, r - (1 << 32) if r >> 31 else r), bad)
    return s, st, bad


def console(s, *cmds):
    if not s.h: tc.connect(s)
    return {c: tc.cmd(s, c) for c in cmds}


def match(fw, host, dsnr=1.0, ddt=0.1):
    """host decodes vs firmware decodes of one period: missing / extra texts, SNR (the line's whole dB vs the host's rounded) / dt / freq deviations"""
    out = dict(missing=[], extra=[], off=[])
    for h in host:
        f = [x for x in fw if x["text"] == h["text"]]
        if not f: out["missing"].append(h["text"]); continue
        f = f[0]
        if abs(f["snr"] - int(round(h["snr"]))) > dsnr or abs(f["dt"] - h["dt"]) > ddt or abs(f["freq"] - h["freq"]) > 2.0:
            out["off"].append((h["text"], h["snr"], f["snr"], h["dt"], f["dt"], h["freq"], f["freq"]))
    for f in fw:
        if f["text"] not in [h["text"] for h in host]: out["extra"].append(f["text"])
    return out


def hhmmss(ms): t = (ms // 1000) % 86400; return "%02d%02d%02d" % (t // 3600, t // 60 % 60, t % 60)


@test
def t_interface():
    """dg.h: dg_band_dial (FT8 40 m = 7074000, 20 m = 14074000, a bad row = 0), dg_start refuses mode 0 / 99 / JT4 sub 9, takes FT8;
    dg_stop; the `digi` console answers (stat, ft8, lines, off, usage) with =DONE; iq / utc consoles"""
    s = tb.session(); bad = []
    c = s.m.call
    ok(c("dg_band_dial", 1, 4) == 7074000 and c("dg_band_dial", 1, 6) == 14074000 and c("dg_band_dial", 1, 99) == 0, "dg_band_dial", bad)
    ok(c("dg_start", 0, 0) != 0 and c("dg_start", 99, 0) != 0 and c("dg_start", 4, 9) != 0 and c("dg_start", 1, 0) == 0, "dg_start", bad)
    c("dg_stop")
    tc.connect(s)
    res = {k: tc.cmd(s, k) for k in ("digi stat", "digi ft8", "digi lines", "digi dial 7074000", "digi off", "digi frob", "iq stat", "utc")}
    ok("digi: mode" in res["digi stat"] and "digi: start ft8 sub 0: 0" in res["digi ft8"] and "digi: off" in res["digi off"], "digi console %s" % res, bad)
    ok("no lines" in res["digi lines"] and "digi: dial 7074000" in res["digi dial 7074000"] and "usage: digi" in res["digi frob"], "digi console 2 %s" % res, bad)
    ok("iq: stream" in res["iq stat"] and "utc:" in res["utc"], "iq / utc console %s" % res, bad)
    tc.clean(s, bad); tb.common(s, bad)
    return dict(passed=not bad, bad=bad)


def run_periods(fixtures, mode, sub, periods, utc_err_ms=0, extra=None, pre_s=3.0, servo=True):
    s, st, bad = setup(mode, sub, fixtures, utc_err_ms, pre_s)
    if not servo: s.m.call("dg_servo", 0)                # (fixtures with one constant dt: the servo would take it for a clock error)
    L = Lines(s)
    w0 = time.time(); per = st.per / 1000.0
    st.run(pre_s + per * periods + min(per, 15.0) * 0.99, every=lambda x: None)
    L.poll()
    return s, st, bad, L, time.time() - w0


def stats(s):
    r = console(s, "digi stat")["digi stat"]
    d = {}
    for k in ("periods", "skipped", "aborted", "damaged", "faults", "lines", "decoded", "last_us", "max_slice_us", "stack_peak",
              "time_jumps", "reinits", "corrections"):
        g = re.search(r"(\d+) %s\b" % k if k == "corrections" else r"\b%s (\d+)" % k, r)
        if g: d[k] = int(g[1])
    g = re.search(r"pass max (\d+) us \(all (\d+)\)", r)
    if g: d["pass_max_us"] = int(g[2])
    g = re.search(r"state (\S+)", r)
    if g: d["state"] = g[1]
    d["raw"] = r[-900:]
    return d


def check_periods(s, st, L, fixtures, bad, ddt=0.1, utc_shift_ms=0, periods=None):
    """every complete period of the run against the host decodes of its fixture"""
    meta = G.meta(); res = []
    per = st.per
    first = (st.u0 + per - 1) // per * per                     # first boundary in the stream
    t_now = st.utc_ms()
    k = 0
    while first + k * per + per + min(per, 15000) * 0.9 <= t_now and (periods is None or k < periods):
        b = first + k * per
        fx = st.fx[(b // per) % len(st.fx)]
        tag = hhmmss(b + utc_shift_ms)
        fw = [x for x in L.seen if x["t"] == tag]
        m = match(fw, meta[fx]["host"], ddt=ddt)
        res.append(dict(period=tag, fixture=fx, fw=len(fw), host=len(meta[fx]["host"]), **m))
        ok(not m["missing"] and not m["extra"] and not m["off"], "period %s %s: %s" % (tag, fx, m), bad)
        k += 1
    return res


@test
def t_ft8():
    """two FT8 fixtures in alternate periods (4 periods): every period's decodes == the host decodes of its capture (texts; SNR
    within 1 dB; dt within 0.1 s; frequency within 2 Hz), hh:mm:ss = the period's UTC; nothing skipped; CPU per period"""
    s, st, bad, L, wall = run_periods(("ft8a", "ft8b"), 1, 0, 4, servo=False)   # (M3-B: ft8a's own median dt is -164 ms, over the servo's
    res = check_periods(s, st, L, ("ft8a", "ft8b"), bad)                         #  150 ms: with the servo on the test depended on the stamps)
    ok(len(res) >= 3, "periods checked %d" % len(res), bad)
    d = stats(s)
    ok(d.get("skipped") == 0 and d.get("damaged", 0) <= 1 and d.get("faults") == 0, "stats %s" % d, bad)
    # (v21, the owner's radio hung in the DIGI screen at the first decode: put_line stored line seq S in slot S - 1, dg_lines read
    # slot S - the DIGI screen's take() looped for ever on an empty slot) the line ring as dg_lines gives it: the newest lines,
    # their texts among the decodes, seq without gaps
    import test_fw_console as tc
    tc.connect(s)
    out = tc.cmd(s, "digi lines 4")
    got = [ln for ln in out.splitlines() if ln.strip() and not ln.startswith(("digi lines", "=DONE", "fw>"))]
    texts = [x["text"] for x in L.seen[-4:]]
    ok(len(got) == 4 and texts[-1] in got[-1] and texts[-2] in got[-2], "digi lines 4 = %r, the newest decodes %r (want them last, in order)" % (got, texts[-2:]), bad)
    tb.common(s, bad)
    return dict(passed=not bad, bad=bad, periods=res, stats={k: v for k, v in d.items() if k != "raw"}, wall_s=round(wall), lines=len(L.seen),
                other=L.other[-6:])


@test
def t_servo():
    """the clock is 1.5 s fast (TIME_SET manual + 1500 ms): FT8 decodes still (dt about +1.5 s), the servo sends TIME_SET decodes
    with about -1.5 s; within 3 periods the decodes are back at |dt| < 0.4 s and the UTC source is 3 (decodes)"""
    s, st, bad, L, wall = run_periods(("ft8a",), 1, 0, 4, utc_err_ms=1500)
    seen = L.seen
    late = [x for x in seen if x["dt"] > 1.0]
    corr = [x for x in L.other if "servo" in x]
    ok(late, "decodes with dt ~ +1.5 before the correction: %s" % [(x["t"], x["dt"]) for x in seen][:6], bad)
    hd = sorted(h["dt"] for h in G.meta()["ft8a"]["host"])
    med_host = (hd[len(hd) // 2] if len(hd) % 2 else (hd[len(hd) // 2 - 1] + hd[len(hd) // 2]) / 2) * 1000.0
    want = -(1500.0 + med_host)                                 # the servo zeroes the fixture's own median dt
    g = re.search(r"corrected by ([+-]\d+) ms", corr[0]) if corr else None
    ok(g and abs(int(g[1]) - want) <= 60, "servo line %s (want about %+.0f ms: 1500 ms + the host median dt %+.0f ms)" % (corr, want, med_host), bad)
    # the periods after the correction: the last period must decode with good dt
    tags = sorted(set(x["t"] for x in seen))
    last = [x for x in seen if x["t"] == tags[-1]] if tags else []
    # (the servo zeroes the MEDIAN: each decode then sits at its host dt minus the host median, within the 0.1 s of check_periods)
    hdt = {h["text"]: h["dt"] for h in G.meta()["ft8a"]["host"]}
    ok(last and len(last) >= 8 and all(abs(x["dt"] - (hdt.get(x["text"], 0.0) - med_host / 1000.0)) < 0.1 for x in last),
       "last period %s: %s (host dt - host median %+.0f ms)" % (tags[-1:], [(x["text"], x["dt"], round(hdt.get(x["text"], 0.0) - med_host / 1000.0, 3)) for x in last], med_host), bad)
    d = stats(s)
    u = console(s, "utc")["utc"]
    ok(re.search(r"source (3|decodes)\b", u), "utc %r" % u, bad)
    g = re.search(r"\.(\d{3}) UTC \(unix (\d+)\)", u) or re.search(r"utc: (\d+)\.(\d+) source", u)
    if g:
        ms = int(g[2]) * 1000 + int(g[1]) if "unix" in g.group(0) else int(g[1]) * 1000 + int(g[2])
        err = ms - st.utc_ms()
        ok(abs(err - (-med_host)) < 200, "UTC after the servo off by %d ms (want the fixture's median %+.0f ms)" % (err, -med_host), bad)
    else: ok(False, "utc not parsed %r" % u, bad)
    tb.common(s, bad)
    return dict(passed=not bad, bad=bad, servo=corr, periods=tags, stats={k: v for k, v in d.items() if k != "raw"}, wall_s=round(wall))


@test
def t_lost():
    """missing sets in the stream (sequence gaps: 3 sets = 150 ms inside one capture, 1 set in another) and a ring overrun (the
    rig does not let the image run for 1 s of sets): no crash, the deframer's losses counted, the damaged capture counted,
    the period after decodes again"""
    s, st, bad = setup(1, 0, ("ft8a",))
    s.m.call("dg_servo", 0)                                   # (ft8a's median dt -164 ms is over the servo's 150 ms: not a clock error here)
    L = Lines(s)
    per = st.per
    first = (st.u0 + per - 1) // per * per
    k0 = int((first - st.u0) * 12 // 600)                     # set index of the first boundary
    st.skip |= {k0 + 100, k0 + 101, k0 + 102}                 # period 0: 150 ms gone -> damaged (> 100 ms)
    st.skip |= {k0 + 300 + 120}                               # period 1: 50 ms gone -> zero-filled, decodes
    st.run(3.0 + 15.0 * 2 + 0.5)
    # overrun: the consumer stalls for 1.5 s (30 sets arrive in real time, head is published only at the end: 14 are overwritten)
    st.hold = 1; st.run(1.5); st.release()
    st.run(15.0 * 2 + 14.0)
    L.poll(); d = stats(s)
    ok(s.wdt_reset_at is None and d.get("faults") == 0, "reset / faults %s" % d, bad)
    ok(d.get("damaged", 0) >= 1, "damaged %s" % d, bad)
    raw = d["raw"]; g = re.search(r"iq sets (\d+) lost (\d+)", raw)
    ok(g and int(g[2]) >= 4, "iq lost %s" % (g and g.group(0)), bad)
    tags = sorted(set(x["t"] for x in L.seen))
    ok(len(tags) >= 2 and len([x for x in L.seen if x["t"] == tags[-1]]) >= 8, "decodes after the losses: %s" % [(t, len([x for x in L.seen if x["t"] == t])) for t in tags], bad)
    ok(all(abs(x["dt"]) < 0.4 for x in L.seen) and not [x for x in L.other if "servo" in x], "the time reference survives the losses (dt of every decode < 0.4 s, no servo step): %s %s"
       % ([(x["t"], x["dt"]) for x in L.seen if abs(x["dt"]) >= 0.4][:4], [x for x in L.other if "servo" in x]), bad)
    tb.common(s, bad)
    return dict(passed=not bad, bad=bad, periods=[(t, len([x for x in L.seen if x["t"] == t])) for t in tags], stats={k: v for k, v in d.items() if k != "raw"},
                other=L.other[-8:])


def jittered(f, us=50):
    def t():
        j0 = JITTER[0]; JITTER[0] = us
        try: r = f()
        finally: JITTER[0] = j0
        r["jitter_us"] = us
        return r
    t.__doc__ = "%s; with every main-loop pass 2 .. %d us longer at random (iq_test_jitter_us)" % ((f.__doc__ or "").strip().split(";")[0], us)
    return t
TESTS["ft8_jitter"] = jittered(t_ft8)
TESTS["servo_jitter"] = jittered(t_servo)
TESTS["lost_jitter"] = jittered(t_lost)


@test
def t_fault():
    """`digi inject fault` (dg_fault from the main loop) and `digi inject guard` (the decoder's arena guard damaged: the decode
    ends DIGI_ERR_CORRUPT): each time the decoder is re-initialised, the main loop and the receiver keep running, and FT8 decodes
    again in a later period"""
    s, st, bad = setup(1, 0, ("ft8a",))
    L = Lines(s)
    st.run(3.0 + 15.0 + 1.0)
    console(s, "digi inject fault")
    st.run(15.0 + 15.0)
    console(s, "digi inject guard")
    st.run(15.0 * 3)
    L.poll(); d = stats(s)
    ok(d.get("faults", 0) >= 2 and d.get("reinits", 0) >= 2, "faults / reinits %s" % d, bad)
    ok(any("re-initialised" in x for x in L.other) and any("decoder failed" in x for x in L.other), "log %s" % L.other, bad)
    tags = sorted(set(x["t"] for x in L.seen))
    ok(tags and len([x for x in L.seen if x["t"] == tags[-1]]) >= 8 and s.wdt_reset_at is None, "decodes after the faults %s" % tags, bad)
    ok(u32(s, "main_loop_running") == 1, "main loop", bad)
    tb.common(s, bad)
    return dict(passed=not bad, bad=bad, periods=[(t, len([x for x in L.seen if x["t"] == t])) for t in tags], stats={k: v for k, v in d.items() if k != "raw"},
                other=L.other[-8:])


@test
def t_soak():
    """10 virtual minutes of FT8 (40 periods, the two fixtures alternating): no skipped period, no fault, every period decoded
    as the host decoded it; the longest dg_poll pass and the decoder's CPU per period"""
    n = int(os.environ.get("DIGI_SOAK_PERIODS", "40"))
    s, st, bad, L, wall = run_periods(("ft8a", "ft8b"), 1, 0, n)
    res = check_periods(s, st, L, ("ft8a", "ft8b"), bad)
    d = stats(s)
    ok(d.get("skipped") == 0 and d.get("faults") == 0 and len(res) >= n - 1, "stats %s periods %d" % (d, len(res)), bad)
    tb.common(s, bad)
    return dict(passed=not bad, bad=bad, periods=len(res), stats={k: v for k, v in d.items() if k != "raw"}, wall_s=round(wall),
                bad_periods=[r for r in res if r["missing"] or r["extra"] or r["off"]][:5])


def stretch(name, mode, sub, periods=2, ddt=0.15):
    s, st, bad, L, wall = run_periods((name,), mode, sub, periods)
    res = check_periods(s, st, L, (name,), bad, ddt=ddt)
    ok(res, "no period checked", bad)
    d = stats(s)
    ok(d.get("skipped") == 0 and d.get("faults") == 0, "stats %s" % d, bad)
    tb.common(s, bad)
    return dict(passed=not bad, bad=bad, periods=res, stats={k: v for k, v in d.items() if k != "raw"}, wall_s=round(wall), lines=L.seen[:8])

@test
def t_ft4(): """FT4 (stretch): decodes == host""";  return stretch("ft4", 2, 0, 3)
@test
def t_wspr(): """WSPR (stretch): decodes == host"""; return stretch("wspr", 3, 0, 1, ddt=0.3)
@test
def t_jt4(): """JT4A (stretch): decodes == host""";  return stretch("jt4a", 4, 0, 1, ddt=0.3)
@test
def t_pi4(): """PI4 (stretch): decodes == host""";   return stretch("pi4", 5, 0, 1, ddt=0.3)
@test
def t_q65():
    """Q65-15A (stretch): one period per 77-bit message type of the q65 test set (13 fixtures, digigen.py Q65_MSGS): every
    period's decode == the host decode (text incl. <...> for hashed calls, SNR, dt, frequency)"""
    fx = sorted(n for n in G.meta() if n.startswith("q65m"))
    s, st, bad, L, wall = run_periods(tuple(fx), 6, 0x10, len(fx), servo=False)   # q65m fixtures all start +0.2 s (digigen Q65_GEN): servo off, it has t_servo
    res = check_periods(s, st, L, tuple(fx), bad, ddt=0.15)
    ok(len(res) >= len(fx), "periods checked %d of %d" % (len(res), len(fx)), bad)
    d = stats(s)
    ok(d.get("skipped") == 0 and d.get("faults") == 0, "stats %s" % d, bad)
    tb.common(s, bad)
    return dict(passed=not bad, bad=bad, decoded=[(r["period"], r["fixture"], r["fw"]) for r in res], stats={k: v for k, v in d.items() if k != "raw"},
                wall_s=round(wall), texts=sorted(set(x["text"] for x in L.seen)))


Q65_OK = {(p, m) for p, n in ((15, 3), (30, 4), (60, 5)) for m in range(n)}     # library: 15A..C, 30A..D, 60A..E (main/digi/DESIGN.md "Q65")
def q65_sub(per, m): return {60: 0x00, 15: 0x10, 30: 0x20}[per] | m
def q65_name(sub): return "%d%s" % ({0: 60, 1: 15, 2: 30}[(sub >> 4) & 3], "ABCDE"[sub & 7])


@test
def t_q65_combos():
    """2026-12-18: every Q65 period x submode: dg_start takes exactly the ones the library decodes (15A..C, 30A..D, 60A..E; it
    logs 'digi: q65 sub N on' and the library's init does not refuse), refuses the rest (15D/E, 30E, period field 3, stray bits)
    with no 'refused: library init' line; dg_band_dial Q65 = WSJT-X 2.7.0's dials 6 m 50.275, 2 m 144.116, 70 cm 432.065 MHz, none on 40 m / 4 m"""
    s = tb.session(); bad = []; c = s.m.call; res = {}
    for per in (15, 30, 60):
        for m in range(5):
            sub = q65_sub(per, m)
            r = c("dg_start", 6, sub); r = r - (1 << 32) if r >> 31 else r
            log = s.ram_log()
            on = ("digi: q65 sub %d on" % sub) in log
            res[q65_name(sub)] = r
            ok((r == 0 and on) if (per, m) in Q65_OK else r != 0, "Q65-%s: dg_start %d, started %s" % (q65_name(sub), r, on), bad)
            ok(c("dg_q65_ok", sub) == (1 if (per, m) in Q65_OK else 0), "dg_q65_ok(0x%02x)" % sub, bad)
            c("dg_stop")
    for sub in (0x30, 0x08, 0x40, 0x13 | 0x80):
        ok(c("dg_start", 6, sub) != 0, "dg_start q65 0x%02x accepted" % sub, bad)
    ok("refused: library init" not in s.ram_log(), "the library refused a combination dg_q65_ok took: %s" % [l for l in s.ram_log().splitlines() if "refused" in l][:4], bad)
    dials = {r: c("dg_band_dial", 6, r) for r in (4, 11, 12, 13, 14)}
    ok(dials == {4: 0, 11: 50275000, 12: 0, 13: 144116000, 14: 432065000}, "Q65 dials %s" % dials, bad)
    tb.common(s, bad)
    return dict(passed=not bad, bad=bad, started=sorted(k for k, v in res.items() if v == 0), refused=sorted(k for k, v in res.items() if v != 0), dials=dials)


def q65_period(name, sub, periods):
    """one Q65 fixture (digigen.py) through the firmware at its own period: every complete period's decode == the host decode"""
    s, st, bad, L, wall = run_periods((name,), 6, sub, periods, servo=False)   # (the fixture's signal starts +0.2 s: servo off as t_q65)
    res = check_periods(s, st, L, (name,), bad, ddt=0.15)
    ok(len(res) >= periods and all(r["fw"] >= 1 for r in res), "periods checked %s" % res, bad)
    d = stats(s)
    ok(d.get("skipped") == 0 and d.get("faults") == 0, "stats %s" % d, bad)
    tb.common(s, bad)
    return dict(passed=not bad, bad=bad, periods=res, stats={k: v for k, v in d.items() if k != "raw"}, wall_s=round(wall), lines=L.seen[:4])

@test
def t_q65_30a(): """Q65-30A (2026-12-18, the DIGI screen's period choice): two 30 s periods, decodes == host"""; return q65_period("q65_30a", 0x20, 2)
@test
def t_q65_60a(): """Q65-60A (the default of the DIGI screen, 6 m / 2 m): one 60 s period, decode == host"""; return q65_period("q65_60a", 0x00, 1)
@test
def t_q65_60d(): """Q65-60D (a wide submode, microwave EME): one 60 s period, decode == host"""; return q65_period("q65_60d", 0x03, 1)


DGM = (4, 0, 58, 22)                        # main/firmware/ui/DIGI.LAY: the header's mode label (tap = submode, hold = period in Q65)
def q65_started(s):
    g = re.findall(r"digi: q65 sub (\d+) on", s.ram_log())
    return int(g[-1]) if g else None


def digi_q65(s, bad):
    """M.SCOPE held = DIGI (FT8), MODE = the decoder picker (owner 2026-12-18), the Q65 tile = Q65, back on DIGI"""
    import uirig as U
    U.key(s, U.K_MSCOPE, hold=1.0, after=1.0)
    U.tap(s, *U.DG_MODEKEY, after=0.5)
    ok(s.u32("ui_cur") == U.SC["DGMODE"], "DIGI MODE key: screen %d (want the decoder picker)" % s.u32("ui_cur"), bad)
    U.tap(s, *U.DG_TILE[5], after=0.8)                                       # Q65
    ok(s.u32("ui_cur") == U.SC["DIGI"] and s.u32("dgv_running") == 1, "DIGI Q65: screen %d running %d" % (s.u32("ui_cur"), s.u32("dgv_running")), bad)


@test
def t_q65_ui():
    """2026-12-18, the DIGI screen in Q65 (receiver rig, touch): Q65-60A first (default), header "Q65-60A" (picture
    out/fw_test/digi_q65.png); BAND = the next band with a Q65 dial (40 m -> 6 m 50.275 MHz); a tap on the header's mode label =
    the next submode (60B; the decoder restarted on sub 1, the dial kept, SETTINGS_PUT dgq65=60B, message "Q65-60B ..."), held =
    the next period (15B, 30B); taps cycle 30C 30D 30A; held = 60A; 60E held = 15C (the 15 s period's highest); MODE = CW (the
    label is the MODE key again); the RT-core's store answers dgq65=15C"""
    import uirig as U, rxrig
    s = U.session(settle=6.0); bad = []; seen = []
    os.makedirs(os.path.join(ROOT, "out", "fw_test"), exist_ok=True)
    digi_q65(s, bad)
    ok(s.u32("dgv_q65") == 0 and q65_started(s) == 0, "Q65 default: dgv_q65 %d, started sub %s (want 60A = 0)" % (s.u32("dgv_q65"), q65_started(s)), bad)
    a = rxrig.app_state(s)
    ok(a["mode"] == 11 and a["filter"] == 1 and (a["flags"] >> 8) & 3 == 1 and not a["flags"] & 0xC0, "DIGI entered: state %s (want USB-D = API mode 11, FIL1, AGC FAST, no NB / NR)" % a, bad)
    U.tap(s, *U.centre(162, 238, 75, 32), after=1.0)                         # BAND
    hz = rxrig.app_state(s)["hz"]
    ok(hz == 50275000, "BAND in Q65: %d (want the 6 m Q65 dial 50275000)" % hz, bad)
    s.run_for(5.3)
    U.write_png(os.path.join(ROOT, "out", "fw_test", "digi_q65.png"), *U.grab(s))
    def step(hold, want, what):
        n0 = s.u32("dgv_q65_puts")
        if hold: U.long_tap(s, *U.centre(*DGM), after=0.8)
        else: U.tap(s, *U.centre(*DGM), after=0.8)
        q, st = s.u32("dgv_q65"), q65_started(s)
        seen.append(q65_name(q))
        ok(q == want and st == want and s.u32("dgv_running") == 1 and s.u32("dgv_q65_puts") == n0 + 1,
           "%s: dgv_q65 0x%02x started 0x%s running %d puts %d (want Q65-%s)" % (what, q, "%02x" % st if st is not None else "-", s.u32("dgv_running"),
                                                                                s.u32("dgv_q65_puts") - n0, q65_name(want)), bad)
        ok(("Q65-%s" % q65_name(want)) in U.msg(s), "%s: message %r" % (what, U.msg(s)), bad)
    step(0, 0x01, "tap")
    ok(rxrig.app_state(s)["hz"] == 50275000, "the dial kept on a submode change: %d" % rxrig.app_state(s)["hz"], bad)
    step(1, 0x11, "hold")
    step(1, 0x21, "hold")
    step(0, 0x22, "tap"); step(0, 0x23, "tap"); step(0, 0x20, "tap")
    step(1, 0x00, "hold")
    for w in (0x01, 0x02, 0x03, 0x04): step(0, w, "tap")
    step(1, 0x12, "hold from 60E")
    ans = F.Port(s).call(F.SETTINGS_GET, F.setting("dgq65"))
    kv = ans[2][0][2].split(b"\0")[0].decode() if ans[0] == F.OK and ans[2] else None
    ok(kv == "dgq65=15C", "the store: %r" % kv, bad)
    # v27 (owner 2026-12-18): the decoder key held in Q65 = the period / submode picker; a tile = that choice, stored, DIGI again
    for idx, want in ((6, 0x23), (2, 0x12)):                                 # 30D, then back to 15C (the checks below keep 15C)
        n0 = s.u32("dgv_q65_puts")
        U.long_tap(s, *U.DG_MODEKEY, after=0.6)
        ok(s.u32("ui_cur") == U.SC["DGSUB"], "decoder key held in Q65: screen %d (want the Q65 picker %d)" % (s.u32("ui_cur"), U.SC["DGSUB"]), bad)
        if want == 0x23: U.write_png(os.path.join(ROOT, "out", "fw_test", "digi_q65_picker.png"), *U.grab(s))
        U.tap(s, *U.DG_SUB[idx], after=0.8)
        q, st = s.u32("dgv_q65"), q65_started(s)
        ok(s.u32("ui_cur") == U.SC["DIGI"] and q == want and st == want and s.u32("dgv_running") == 1 and s.u32("dgv_q65_puts") == n0 + 1,
           "picker tile %d: screen %d dgv_q65 0x%02x started %s running %d puts %d (want DIGI, Q65-%s)" % (idx, s.u32("ui_cur"), q, st, s.u32("dgv_running"),
                                                                                                  s.u32("dgv_q65_puts") - n0, q65_name(want)), bad)
        seen.append("picker:" + q65_name(q))
    U.tap(s, *U.DG_MODEKEY, after=0.5)                                       # MODE: the decoder picker (owner 2026-12-18)
    ok(s.u32("ui_cur") == U.SC["DGMODE"], "MODE in Q65: screen %d (want the decoder picker)" % s.u32("ui_cur"), bad)
    U.tap(s, *U.DG_TILE[6], after=0.8)                                       # CW
    ok(s.u32("ui_cur") == U.SC["DIGI"], "CW tile: screen %d (want DIGI again)" % s.u32("ui_cur"), bad)
    a = rxrig.app_state(s)
    ok(a["mode"] == 3 and s.u32("dgv_q65") == 0x12, "MODE after Q65: CW (mode %d), the Q65 choice kept 0x%02x" % (a["mode"], s.u32("dgv_q65")), bad)
    U.tap(s, *U.centre(*DGM), after=0.5)                                      # the label outside Q65 = MODE: the picker
    ok(s.u32("ui_cur") == U.SC["DGMODE"], "label tap in CW: screen %d (want the decoder picker)" % s.u32("ui_cur"), bad)
    U.key(s, U.K_EXIT, after=0.5)
    ok(s.u32("ui_cur") == U.SC["DIGI"] and rxrig.app_state(s)["mode"] == 3, "EXIT on the picker: screen %d mode %d (want DIGI, CW kept)" % (s.u32("ui_cur"), rxrig.app_state(s)["mode"]), bad)
    U.tap(s, *U.DG_MODEKEY, after=0.5); U.tap(s, *U.DG_TILE[0], after=0.8)   # FT8
    a = rxrig.app_state(s)
    ok(a["mode"] == 11 and a["filter"] == 1 and (a["flags"] >> 8) & 3 == 1 and s.u32("dgv_q65") == 0x12, "FT8 tile: state %s (want FT8 in USB-D = API mode 11, FIL1, AGC FAST), the Q65 choice kept" % a, bad)
    U.sane(s, bad)
    return dict(passed=not bad, bad=bad, cycle=seen, store=kv)


@test
def t_q65_store():
    """2026-12-18: the Q65 choice survives a power cycle: receiver rig + the GT24C1024 pair (EEPW image, emu/fw/eeprom_model): DIGI,
    Q65, header tapped once (60B) -> the store commits dgq65=60B to block S; a second start on the same EEPROM: SETTINGS_GET dgq65
    = 60B, and (once menu.c's set_load_key hands its unknown keys to dgv_load_key) the DIGI screen starts Q65 on 60B"""
    import uirig as U, rxrig, eeprom_model as E
    import test_fw_settings as TS
    fwm0, b0 = rig.FWM, rig.BUILD
    rig.FWM, rig.BUILD = TS.EEPW
    try:
        box = {}
        def pair(halves):
            def after(s): box["pair"] = E.Gt24Pair(s.board, halves).attach(s.board.riic[0])
            return after
        bad = []
        s = U.session(settle=6.0, after=pair(None))
        digi_q65(s, bad)
        n0 = s.u32("eep_commit_runs")
        U.tap(s, *U.centre(*DGM), after=0.8)
        ok(s.u32("dgv_q65") == 1 and q65_started(s) == 1, "tap: 0x%02x" % s.u32("dgv_q65"), bad)
        for _ in range(40):
            if s.u32("eep_commit_runs") != n0: break
            s.run_for(0.1)
        _, text = TS.copy(box["pair"], 0x51)
        _, text2 = TS.copy(box["pair"], 0x53)
        ok("dgq65=60B" in (text or "") + (text2 or ""), "block S after the commit: %r / %r" % (text, text2), bad)
        s.pair = box["pair"]; TS.end(s, bad)                     # (the store suite's checks: nothing outside S written, no fault)
        halves = box["pair"].halves_mem
        s2 = U.session(settle=6.0, after=pair(halves))
        ans = F.Port(s2).call(F.SETTINGS_GET, F.setting("dgq65"))
        kv = ans[2][0][2].split(b"\0")[0].decode() if ans[0] == F.OK and ans[2] else None
        ok(kv == "dgq65=60B", "after the restart the store answers %r" % kv, bad)
        reload = "pending: menu.c set_load_key does not call dgv_load_key yet"
        if "dgv_load_key" in s2.syms:
            digi_q65(s2, bad)
            reload = q65_name(s2.u32("dgv_q65"))
            ok(s2.u32("dgv_q65") == 1 and q65_started(s2) == 1, "after the restart DIGI Q65 starts on %s (want 60B)" % reload, bad)
        s2.pair = box["pair"]; TS.end(s2, bad)
    finally:
        rig.FWM, rig.BUILD = fwm0, b0
    return dict(passed=not bad, bad=bad, store=kv, reload=reload)


@test
def t_cw():
    """CW (stretch): the library's CW test capture (gen_capture2 cw: 20 wpm at 700 Hz, 30 wpm at 1500 Hz, +3 dB) played for 75 s:
    the words the firmware decodes on each tone cover >= 80 % of the host decoder's words on that tone, both calls are there.
    The default engine (20261218: the neural reader, main/modules/cwnn/cwnn.c; dg_start(DG_CW, 0))"""
    return cw_case(0)


@test
def t_cw_classic():
    """CW, the classic engine (digi_cw; dg_start(DG_CW, 1)): the same capture and the same checks as t_cw"""
    return cw_case(1)


# ---- 20261219 (owner): the CW screen = one row per signal (CW Skimmer style; main/firmware/dg/cwnn_rows.c, app/cwview.c)
MORSE = {"A": ".-", "B": "-...", "C": "-.-.", "D": "-..", "E": ".", "F": "..-.", "G": "--.", "H": "....", "I": "..", "J": ".---",
         "K": "-.-", "L": ".-..", "M": "--", "N": "-.", "O": "---", "P": ".--.", "Q": "--.-", "R": ".-.", "S": "...", "T": "-",
         "U": "..-", "V": "...-", "W": ".--", "X": "-..-", "Y": "-.--", "Z": "--..", "0": "-----", "1": ".----", "2": "..---",
         "3": "...--", "4": "....-", "5": ".....", "6": "-....", "7": "--...", "8": "---..", "9": "----."}
# (audio Hz, WPM, text, keyed from / to s): three signals at different pitches and speeds, the third one goes silent at 16 s
CW_ROWS_SIG = [(700, 18, "CQ CQ DE SP6ABC SP6ABC K", 0.5, 60.0), (1000, 26, "TEST DL1XYZ DL1XYZ TEST", 1.0, 60.0),
               (1700, 32, "VVV DE OK1TEH OK1TEH VVV", 0.8, 16.0)]


def cw_rows_audio(seed=3, sig=None):
    """60 s of 8 kS/s audio: the CW_ROWS_SIG signals (5 ms raised-cosine edges, the text repeated) in white noise"""
    import random, math
    rng = random.Random(seed); n = 60 * 8000
    a = [rng.gauss(0.0, 1500.0) for _ in range(n)]
    for f, wpm, text, t0, t1 in (sig or CW_ROWS_SIG):
        dot = 1.2 / wpm; marks = []; t = t0
        while t < t1:
            for wd in text.split():
                for ci, ch in enumerate(wd):
                    for ei, el in enumerate(MORSE[ch]):
                        d = dot * (3 if el == "-" else 1)
                        if t + d < t1: marks.append((t, t + d))
                        t += d + dot
                    t += 2 * dot
                t += 4 * dot
            t += 7 * dot
        w = 2 * math.pi * f / 8000.0; e = int(0.005 * 8000)
        for m0, m1 in marks:
            i0, i1 = int(m0 * 8000), min(n, int(m1 * 8000))
            for i in range(i0, i1):
                g = 1.0 if i - i0 >= e and i1 - i >= e else 0.5 - 0.5 * math.cos(math.pi * min(i - i0, i1 - i) / e)
                a[i] += 3000.0 * g * math.sin(w * i)
    return [max(-32768, min(32767, int(v))) for v in a]


def cw_rows(s):
    """the rows (dg.h struct dg_cwrow, cwnn_rows.c cwr_rows / cwr_used, read from RAM: the console is not attached in the
    receiver rig), by frequency, without the ones past dg_cw_drop_ms: [dict(id, hz, wpm, age, text)]"""
    now = s.m.call("ms_now"); drop = u32(s, "dg_cw_drop_ms"); out = []
    used = s.m.mem(s.syms["cwr_used"], 12)
    for k in range(12):
        b = s.m.mem(s.syms["cwr_rows"] + 284 * k, 284)
        rid, hz, wpm, snr, rf, t0, t1, chars, ln = struct.unpack("<IHBbIIIIH", b[:26])
        age = (now - t1) & 0xFFFFFFFF
        if used[k] and age <= drop: out.append(dict(id=rid, hz=hz, wpm=wpm, snr=snr, age=age, text=b[26:26 + ln].decode(errors="replace").strip()))
    return sorted(out, key=lambda r: r["hz"])


@test
def t_cw_rows():
    """CW screen (owner 2026-12-19): three generated CW signals (700 Hz 18 WPM, 1000 Hz 26 WPM, 1700 Hz 32 WPM, the last one
    silent from 16 s) on the DIGI screen in CW (the neural reader on 2 of them, a skimmer channel - the classic decoder - on the other): each station's text lands in its own row
    (sorted by frequency, the calls in the right rows); the silent one dims (dim time 8 s here) and leaves (25 s); a tap on
    a row tunes it onto the CW pitch (the dial moves by its offset) and shows its whole text, a tap there = the rows again.
    Golden digi_cw_rows (the rows, one dimmed); pictures out/fw_test/digi_cw_rows.png, digi_cw_open.png"""
    import uirig as U, rxrig
    import test_fw_ui as TU
    s = U.session(stations=(), settle=6.0); bad = []; res = {}   # (no rig stations: the IQ is the test's audio only)
    os.makedirs(os.path.join(ROOT, "out", "fw_test"), exist_ok=True)

    s.m.uc.mem_write(s.syms["dg_cw_dim_ms"], struct.pack("<I", 8000)); s.m.uc.mem_write(s.syms["dg_cw_drop_ms"], struct.pack("<I", 25000))   # (shorter for the test)
    s.m.uc.mem_write(s.syms["iq_test_external"], struct.pack("<I", 1))   # (the IQ ring = the test's audio only: the rig's IF-DSP stream not taken)
    U.key(s, U.K_MSCOPE, hold=1.0, after=1.0)
    U.tap(s, *U.DG_MODEKEY, after=0.5); U.tap(s, *U.DG_TILE[6], after=0.8)   # CW
    ok(s.u32("dgv_running") == 1 and rxrig.app_state(s)["mode"] == 3,
       "CW on the DIGI screen: running %d, stations %d" % (s.u32("dgv_running"), s.m.mem(s.syms["dg_cw_nst"], 1)[0]), bad)
    st = Stream(s, ["cw"], DAY0 * 1000 + 12 * 3600 * 1000)
    st.pairs["cw"] = G.iq12(cw_rows_audio())
    st.run(30.0)
    rows = cw_rows(s)
    texts = {f: " ".join(r["text"] for r in rows if abs(r["hz"] - f) < 60) for f, *_ in CW_ROWS_SIG}
    res["rows_30s"] = rows
    if "cwnn_dbg" in s.syms: res["stations_30s"] = [struct.unpack("<8I", s.m.mem(s.syms["cwnn_dbg"] + 32 * i, 32)) for i in range(4)]   # (diagnostic only; since v53 cwnn_dbg lives in module CWNN: not in the resident symbols)
    ok([r["hz"] for r in rows] == sorted(r["hz"] for r in rows), "rows by frequency: %s" % [r["hz"] for r in rows], bad)
    for f, wpm, text, *_ in CW_ROWS_SIG:
        call = [w for w in text.split() if any(c.isdigit() for c in w)][0]
        ok(call in texts[f], "%d Hz row has %s: %r" % (f, call, texts[f]), bad)
        ok(sum(1 for r in rows if abs(r["hz"] - f) < 60) == 1, "one row at %d Hz: %s" % (f, [r["hz"] for r in rows]), bad)
    c = [r for r in rows if abs(r["hz"] - 1700) < 60]
    st.run(10.0)
    c = [r for r in cw_rows(s) if abs(r["hz"] - 1700) < 60]
    ok(c and c[0]["age"] > 8000 and s.u32("cwv_dimmed") >= 1, "the silent 1700 Hz row dimmed at 40 s: %s dimmed %d" % (c, s.u32("cwv_dimmed")), bad)
    TU.golden(s, "digi_cw_rows", bad, res, mask=((356, 0, 116, 22), (8, 149, 464, 16), (0, 166, 480, 57)))   # (UTC, message, waterfall - 20261219: DIGI.LAY in the common UI style)
    U.write_png(os.path.join(ROOT, "out", "fw_test", "digi_cw_rows.png"), *U.grab(s))
    st.run(17.0)
    rows = cw_rows(s)
    res["rows_58s"] = rows
    ok(not [r for r in rows if abs(r["hz"] - 1700) < 60] and len(rows) == 2, "the silent row left: %s" % [r["hz"] for r in rows], bad)
    # a tap on the 1000 Hz row (the second): onto the CW pitch, its whole text shown
    hz0 = rxrig.app_state(s)["hz"]
    k = [i for i, r in enumerate(rows) if abs(r["hz"] - 1000) < 60]
    if k:
        U.tap(s, 240, 23 + 15 * k[0] + 7, after=0.8)
        d = rxrig.app_state(s)["hz"] - hz0
        ok(s.u32("cwv_tuned") == 1 and d == struct.unpack("<i", s.m.mem(s.syms["cwv_last_dhz"], 4))[0] and d != 0 and s.u32("cwv_open_id") != 0,
           "tap on the 1000 Hz row: dial %+d Hz (cwv_last_dhz %d), open %d" % (d, struct.unpack("<i", s.m.mem(s.syms["cwv_last_dhz"], 4))[0], s.u32("cwv_open_id")), bad)
        res["tune_hz"] = d
        U.write_png(os.path.join(ROOT, "out", "fw_test", "digi_cw_open.png"), *U.grab(s))
        U.tap(s, 240, 23 + 60, after=0.8)
        ok(s.u32("cwv_open_id") == 0, "tap on the open text: the rows again (open %d)" % s.u32("cwv_open_id"), bad)
    else: bad.append("no 1000 Hz row to tap: %s" % rows)
    tb.common(s, bad)
    return dict(passed=not bad, bad=bad, **{k: v for k, v in res.items()})


# ---- 20261219 (owner): the CW skimmer's spots to the RBN Aggregator over telnet (rtcore/rbn.c, dg/cwnn_rows.c spots; docs/RBN.md)
RBN_LINE = re.compile(r"DX de (?P<spotter>[A-Z\d\\/-]+)-#:\s*(?P<freq>[\d.]+)\s+(?P<call>[A-Z\d\\/-]+)\s+(?P<mode>[A-Z\d]+)\s+(?P<snr>[\d-]+) dB\s+"
                      r"(?P<wpm>\d+) WPM\s+(?P<msg>[A-Za-z\d ]+?)\s*(?P<time>[0-9]{4})Z")   # (the regex of rbn-lib 0.1.4 src/packet.rs)


@test
def t_rbn():
    """RBN feed (owner 2026-12-19): rbnfeed=1, mycall SQ6EMM, the WLAN station up; a telnet client on tcp 7300 gets "Please enter
    your callsign: ", sends its call, gets the greeting and the prompt "SQ6EMM-#>"; generated CW on the 7.025 MHz dial: 800 Hz
    "CQ CQ DE DL1ABC DL1ABC K" (repeated) and 1300 Hz "SP9XYZ DE OK1AB OK1AB 599 TU" (a QSO, no CQ) -> exactly ONE spot line,
    as CW Skimmer's (parsed with rbn-lib's regex): spotter SQ6EMM, 7025.8 kHz, DL1ABC, CW, the SNR, the WPM, CQ, the UTC hhmm;
    the repeated CQs are not spotted again (10 min), the QSO is not spotted; `rbn` console status"""
    s, W, bad = spot_session([("mycall", MYCALL), ("rbnfeed", "1")], {})
    s, st, bad2 = setup(7, 0, ("cw",), pre_s=0.5, s=s); bad += bad2
    s.m.call("dg_set_dial", 7025000)
    sig = [(800, 22, "CQ CQ DE DL1ABC DL1ABC K", 0.5, 60.0), (1300, 20, "SP9XYZ DE OK1AB OK1AB 599 TU", 1.0, 60.0)]
    st.pairs["cw"] = G.iq12(cw_rows_audio(seed=5, sig=sig))
    c = s.net.net_connect(7300)
    ok(c is not None, "nothing listens on tcp 7300", bad)
    if c is None: return dict(passed=False, bad=bad)
    st.run(1.0); g = c.take().decode(errors="replace")
    ok("Please enter your callsign:" in g, "login prompt %r" % g, bad)
    c.send(b"SQ6EMM-1\r\n"); st.run(1.0); g = c.take().decode(errors="replace")
    ok("Hello SQ6EMM-1" in g and "SQ6EMM-#>" in g, "greeting %r" % g, bad)
    st.run(50.0); t = c.take().decode(errors="replace")
    spots = [m.groupdict() for m in RBN_LINE.finditer(t)]
    res = dict(lines=[ln for ln in t.splitlines() if ln.startswith("DX de")], spots=spots)
    ok(len(spots) == 1, "one spot: %s" % res["lines"], bad)
    if spots:
        p = spots[0]
        utc = st.utc_ms() // 1000 % 86400
        ok(p["spotter"] == MYCALL and p["call"] == "DL1ABC" and p["mode"] == "CW" and abs(float(p["freq"]) - 7025.8) < 0.15 and
           p["msg"].strip() == "CQ" and 15 <= int(p["wpm"]) <= 30 and -20 < int(p["snr"]) < 40, "spot fields %s" % p, bad)
        ok(abs((int(p["time"][:2]) * 60 + int(p["time"][2:])) - utc // 60) <= 1, "spot time %s (UTC now %02d%02d)" % (p["time"], utc // 3600, utc // 60 % 60), bad)
    ok("OK1AB" not in t, "the QSO (no CQ) spotted: %r" % t[-300:], bad)
    r = console(s, "rbn")["rbn"]
    res["console"] = r.strip()[-300:]
    ok("rbn: on, tcp port 7300, listening" in r and "spot lines 1" in r, "rbn console %r" % r, bad)
    c.close()
    tb.common(s, bad)
    return dict(passed=not bad, bad=bad, **res)


# the texts gen_capture2 keys into the cw fixture (main/digi/test/gen_capture2.c)
CW_SENT = {700: "CQ CQ DE SP6ABC SP6ABC K CQ CQ DE SP6ABC SP6ABC PSE K TEST 12345 67890",
           1500: "VVV DE SR6LEG JO81 VVV DE SR6LEG JO81 VVV DE SR6LEG JO81 VVV DE SR6LEG JO81 VVV DE SR6LEG JO81 AR"}


def cw_case(sub):
    """>= 80 % of the sent words on each tone (both engines); the classic engine also >= 80 % of the host decoder's words (that
    reference is the classic decoder itself: its misreads, e.g. "UV" for the first VVV or "E" from noise, are in it)"""
    s, st, bad = setup(7, sub, ("cw",), pre_s=0.5)
    L = Lines(s)
    st.run(75.0); L.poll()
    host = G.meta()["cw"]["host"]; res = {}
    for f0 in (700, 1500):
        hw = set(" ".join(h["text"] for h in host if abs(h["freq"] - f0) < 50).split())
        fw = set(" ".join(x["text"] for x in L.seen if abs(x["freq"] - f0) < 50).split())
        sw = set(CW_SENT[f0].split())
        cov, scov = len(hw & fw) / max(1, len(hw)), len(sw & fw) / len(sw)
        res[f0] = dict(host=sorted(hw), fw=sorted(fw), cover=round(cov, 2), sent_cover=round(scov, 2))
        ok(scov >= 0.8, "tone %d: %.0f %% of the sent words %s" % (f0, scov * 100, res[f0]), bad)
        if sub == 1: ok(cov >= 0.8, "tone %d: %.0f %% of the host words %s" % (f0, cov * 100, res[f0]), bad)
    ok("SP6ABC" in res[700]["fw"] and "SR6LEG" in res[1500]["fw"], "calls %s" % res, bad)
    d = stats(s)
    ok(d.get("faults") == 0, "stats %s" % d, bad)
    eng = re.search(r"digi: cw (neural|classic)[^\n]*", d.get("raw", ""))
    ok(eng is not None and eng[1] == ("classic" if sub == 1 else "neural"), "engine line %s" % (eng[0] if eng else None), bad)
    tb.common(s, bad)
    return dict(passed=not bad, bad=bad, tones=res, lines=len(L.seen), engine=eng[0] if eng else None,
                stats={k: v for k, v in d.items() if k != "raw"})


# ================================================================ 20261218: the own stream decoders (main/firmware/dg/dgx*.c) - signals of
# known content from emu/fw/dgxgen.py (pure Python, seeded; the generator checked against minimodem / multimon-ng in a container)
import dgxgen as X
DG_RTTY, DG_NAVTEX, DG_ACARS, DG_PSK31, DG_SSTV, DG_WEFAX = 14, 15, 16, 17, 18, 19   # (dg.h: after the dg_dec.c modes DG_OLIVIA 8 .. DG_AX25 13)


class XStream(Stream):
    """a finite signal (12 kS/s IQ pairs) instead of the period fixtures: sample k at UTC u0 + k / 12000, zeros after the end"""
    def __init__(self, s, pairs, u_start_ms):
        self.s = s; self.per = 15000; self.fx = None; self.px = pairs
        self.u0 = u_start_ms; self.t0 = s.m.t()
        self.n = 0; self.seq = 0; self.skip = set(); self.pushed = 0; self.hold = 0
        self.head = struct.unpack("<I", s.m.mem(IQ + 16, 4))[0]
        self.cal_t = s.m.t(); self.cal_ms = s.m.call("ms_now")

    def set_pairs(self, n):
        k = n * 600; p = self.px; L = len(p)
        return [p[k + j] if k + j < L else (0, 0) for j in range(600)]

    def secs(self): return len(self.px) / 12000.0


def xsetup(mode, sub, pairs, boot_settle=2.5):
    """boot, UTC by TIME_SET, the decoder on, the signal streamed from now"""
    s = tb.session(); bad = []
    run_until_t(s, s.m.t() + boot_settle)
    st = XStream(s, pairs, DAY0 * 1000 + 12 * 3600 * 1000)
    ok(time_set(s, st.utc_ms()) == F.OK, "TIME_SET", bad)
    r = s.m.call("dg_start", mode, sub)
    ok(r == 0, "dg_start %d %d: %d" % (mode, sub, r - (1 << 32) if r >> 31 else r), bad)
    return s, st, bad


def xrun(mode, sub, pairs, extra_s=3.0):
    s, st, bad = xsetup(mode, sub, pairs)
    L = Lines(s); w0 = time.time()
    st.run(st.secs() + extra_s); L.poll()
    return s, st, bad, L, time.time() - w0


def char_ratio(sent, got):
    """character similarity of the decoded text to the sent one (difflib ratio over the texts with single spaces: 1 - ~CER)"""
    import difflib
    return difflib.SequenceMatcher(None, " ".join(sent.split()), " ".join(got.split()), autojunk=False).ratio()


def words_cover(sent, got):
    """share of the sent words found in the decoded text (as a multiset, in any order)"""
    from collections import Counter
    a, b = Counter(sent.split()), Counter(got.split())
    return sum(min(v, b[k]) for k, v in a.items()) / max(1, sum(a.values()))


def x_common(s, bad, d, pass_us=25000):
    """the CPU budget: no dg_poll pass over pass_us (the main loop keeps feeding: rtcore/tick.c late_tick 80 ms), no fault"""
    ok(d.get("faults") == 0 and d.get("reinits") == 0, "faults %s" % d, bad)
    ok(d.get("pass_max_us", 1 << 30) < pass_us, "longest dg_poll pass %s us >= %d" % (d.get("pass_max_us"), pass_us), bad)
    ok(s.wdt_reset_at is None, "watchdog reset", bad)
    tb.common(s, bad)


def rtty_case(snr, cover_min, baud=45.45, shift=170.0, sub=0, fc=1500.0, exact=False):
    audio = X.rtty(X.RTTY_TEXT, baud=baud, shift=shift, fc=fc, snr_db=snr, seed=int(snr * 10) + 7)
    s, st, bad, L, wall = xrun(DG_RTTY, sub, G.iq12(audio))
    got = [x for x in L.seen if x["mode"] == "rtty"]
    text = " ".join(x["text"] for x in got)
    cov = char_ratio(X.RTTY_TEXT, text); wcov = words_cover(X.RTTY_TEXT, text)
    ok(got, "no rtty lines (%s)" % L.other[-4:], bad)
    if exact: ok(" ".join(X.RTTY_TEXT.split()) == " ".join(text.split()), "text %r" % text, bad)
    ok(cov >= cover_min, "characters %.0f %% (words %.0f %%) %r" % (cov * 100, wcov * 100, text), bad)
    ok(all(abs(x["freq"] - fc) < 15 for x in got), "audio Hz %s" % [x["freq"] for x in got], bad)
    if snr >= 5: ok(all(abs(x["snr"] - snr) <= 3 for x in got), "SNR %s (sent %+d dB)" % ([x["snr"] for x in got], snr), bad)
    ok(all(x["aux"] == int(round(baud * 100)) for x in got), "aux (baud x 100) %s" % [x["aux"] for x in got], bad)
    cons = console(s, "digi lines 4", "digi stat")
    ok("rtty" in cons["digi lines 4"] and "mode rtty" in cons["digi stat"], "console %s" % cons, bad)
    d = stats(s); x_common(s, bad, d)
    return dict(passed=not bad, bad=bad, chars=round(cov, 3), words=round(wcov, 2), lines=[(x["snr"], x["freq"], x["text"]) for x in got], wall_s=round(wall),
                stats={k: v for k, v in d.items() if k != "raw"})

@test
def t_rtty():
    """RTTY 45.45 Bd / 170 Hz at +10 dB (2500 Hz): the whole text exactly (lines at CR LF / word wrap), the audio frequency within 15 Hz,
    SNR within 3 dB, aux = 4545, the console's `digi lines` / `digi stat`; the longest pass under 25 ms"""
    return rtty_case(10, 1.0, exact=True)

@test
def t_rtty_weak():
    """RTTY 45.45 / 170 at -6 dB (2500 Hz; minimodem copies about as well): character similarity >= 80 % (minimodem copies about as well; the words are 60..85 %)"""
    return rtty_case(-6, 0.8)

@test
def t_rtty_850():
    """RTTY 50 Bd / 850 Hz (sub 2, the DWD weather profile) at +5 dB, tones at 1800 +- 425 Hz: character similarity >= 98 %"""
    return rtty_case(5, 0.98, baud=50, shift=850, sub=2, fc=1800.0)


def navtex_case(snr, ratio_min, exact=False):
    audio = X.navtex(snr_db=snr, seed=int(snr * 10) + 11)
    s, st, bad, L, wall = xrun(DG_NAVTEX, 0, G.iq12(audio))
    got = [x for x in L.seen if x["mode"] == "navtex"]
    texts = [x["text"] for x in got]
    (id1, body1), (id2, body2) = X.NAVTEX_MSGS
    hdr = [t for t in texts if t.startswith("ZCZC ")]
    want_hdr = ["ZCZC %s navigational warning" % id1, "ZCZC %s navigational warning (repeat)" % id1, "ZCZC %s weather forecast" % id2]
    ok(hdr == want_hdr, "headers %s" % hdr, bad)
    def body(mid):                                            # the lines after the header of mid (the first copy) up to its NNNN
        i = texts.index("ZCZC %s" % mid + (" navigational warning" if mid == id1 else " weather forecast")) if any(t.startswith("ZCZC " + mid) for t in texts) else -1
        if i < 0: return "", ""
        out = []
        for t in texts[i + 1:]:
            if t.startswith("NNNN"): return " ".join(out), t
            out.append(t)
        return " ".join(out), ""
    res = {}
    for mid, b in ((id1, body1), (id2, body2)):
        txt, end = body(mid); r = char_ratio(b.replace("\r\n", " "), txt); res[mid] = (round(r, 3), end)
        if exact: ok(" ".join(b.split()) == txt and end.startswith("NNNN %s " % mid) and end.endswith(" ch 0 err"), "%s: %r / %r" % (mid, txt, end), bad)
        ok(r >= ratio_min, "%s: characters %.0f %% %r" % (mid, r * 100, txt), bad)
    ok(all(abs(x["freq"] - 1700) < 15 for x in got), "audio Hz %s" % [x["freq"] for x in got], bad)
    cons = console(s, "digi msgs")["digi msgs"]
    ok(re.search(r"%s weather forecast: \d+ ch \d+ err, seen 1" % id2, cons) and re.search(r"%s navigational warning: \d+ ch \d+ err, seen 2" % id1, cons),
       "digi msgs %r" % cons, bad)
    d = stats(s); x_common(s, bad, d)
    return dict(passed=not bad, bad=bad, bodies=res, lines=texts, msgs=cons, wall_s=round(wall), stats={k: v for k, v in d.items() if k != "raw"})

@test
def t_navtex():
    """NAVTEX (SITOR-B FEC, 100 Bd / 170 Hz at 1700 Hz audio = the 518 kHz carrier on the USB-D dial 516.3 kHz) at +10 dB: two messages,
    the first sent twice: the headers "ZCZC SA42 navigational warning", the repeat marked and not shown again, "ZCZC SE07 weather
    forecast"; the texts exact, NNNN with 0 errors; `digi msgs` lists both (SA42 seen twice)"""
    return navtex_case(10, 1.0, exact=True)

@test
def t_navtex_weak():
    """NAVTEX at -3 dB (2500 Hz): the three headers, the message texts >= 97 % of the characters"""
    return navtex_case(-3, 0.97)


def acars_expect(m):
    """the lines dgx_acars.c makes of an ACARS_MSGS entry: the header line, then the text (CR LF breaks, 38 characters a line)"""
    reg = m["reg"].lstrip("."); lab = m["label"].replace("\x7f", "d")
    if m["bid"].isdigit(): head = "%s %s %s %s" % (reg, m["flight"], lab, m["msn"])
    else: head = "%s %s %s up" % (reg, lab, m["bid"])
    body = []
    for part in m["text"].replace("\r\n", "\n").split("\n"):
        while part: body.append(part[:38]); part = part[38:]
    return [head] + body


def acars_case(snr, need, seed=5):
    msgs = X.ACARS_MSGS
    pairs = X.acars_iq([X.acars_frame(**m) for m in msgs], snr_db=snr, seed=seed)
    s, st, bad, L, wall = xrun(DG_ACARS, 0, pairs, extra_s=1.0)
    got = [x["text"] for x in L.seen if x["mode"] == "acars"]
    found = 0
    for m in msgs:
        e = acars_expect(m)
        if e[0] in got:
            i = got.index(e[0])
            ok(got[i:i + len(e)] == e, "block %s: %s (want %s)" % (e[0], got[i:i + len(e)], e), bad)
            found += 1
    known = set(l for m in msgs for l in acars_expect(m))
    ok(all(g in known for g in got), "lines that were not sent: %s" % [g for g in got if g not in known], bad)
    ok(found >= need, "%d of %d blocks (need %d): %s (%s)" % (found, len(msgs), need, got, L.other[-3:]), bad)
    aux = [x["aux"] for x in L.seen if x["mode"] == "acars"]
    ok(all(a in (0x4831, 0x355A, 0x5F64) for a in aux), "aux (the label) %s" % aux, bad)
    d = stats(s); x_common(s, bad, d)
    return dict(passed=not bad, bad=bad, blocks=found, lines=got, wall_s=round(wall), stats={k: v for k, v in d.items() if k != "raw"})

@test
def t_acars():
    """ACARS from the IQ (AM, the carrier 250 Hz off the dial, MSK 2400 bit/s, audio SNR +20 dB in 2500 Hz): the three blocks (two
    downlinks with message number / flight id / text, one uplink "_d" without text), every line exact, nothing else; aux = the label"""
    return acars_case(20, 3)

@test
def t_acars_weak():
    """ACARS at +11 dB (about the threshold of the one-bit differential detector: 15 of 18 blocks on the host): >= 2 of the 3 blocks,
    exact (the BCS lets no wrong block through)"""
    return acars_case(11, 2, seed=41)


def psk_case(snr, ratio_min, sub=0, baud=31.25, fc=1000.0, exact=False, df=3.0):
    audio = X.psk(X.PSK_TEXT, baud=baud, fc=fc, snr_db=snr, seed=int(snr * 10) + 23, df=df)
    s, st, bad, L, wall = xrun(DG_PSK31, sub, G.iq12(audio))
    got = [x for x in L.seen if x["mode"] == "psk31"]
    text = " ".join(x["text"] for x in got)
    r = char_ratio(X.PSK_TEXT, text)
    ok(got, "no psk31 lines (%s)" % L.other[-4:], bad)
    if exact: ok(" ".join(X.PSK_TEXT.split()) == " ".join(text.split()), "text %r" % text, bad)
    ok(r >= ratio_min, "characters %.0f %% %r" % (r * 100, text), bad)
    ok(all(abs(x["freq"] - fc - df) < 4 for x in got), "audio Hz %s (sent %.0f)" % ([x["freq"] for x in got], fc + df), bad)
    ok(all(x["aux"] == int(round(baud * 100)) for x in got), "aux %s" % [x["aux"] for x in got], bad)
    if snr >= 5: ok(all(abs(x["snr"] - snr) <= 3 for x in got), "SNR %s (sent %+d dB)" % ([x["snr"] for x in got], snr), bad)
    d = stats(s); x_common(s, bad, d)
    return dict(passed=not bad, bad=bad, chars=round(r, 3), lines=[(x["snr"], x["freq"], x["text"]) for x in got], wall_s=round(wall),
                stats={k: v for k, v in d.items() if k != "raw"})

@test
def t_psk31():
    """PSK31 at +10 dB, the transmitter 3 Hz off 1000 Hz (AFC): the text exactly (incl. the 10-bit varicodes of Z and ?), freq within 4 Hz,
    SNR within 3 dB, aux = 3125"""
    return psk_case(10, 1.0, exact=True)

@test
def t_psk31_weak():
    """PSK31 at -9 dB (2500 Hz; about 1 dB above the usual limit of the mode; the first word or two go by before the lock): >= 90 % of the characters"""
    return psk_case(-9, 0.9)

@test
def t_psk63_125():
    """PSK63 at 0 dB on 1700 Hz and PSK125 at +3 dB on 1200 Hz (sub 1 / 2): the text exactly each"""
    a = psk_case(0, 1.0, sub=1, baud=62.5, fc=1700.0, exact=True, df=0.0)
    b = psk_case(3, 1.0, sub=2, baud=125.0, fc=1200.0, exact=True, df=0.0)
    return dict(passed=a["passed"] and b["passed"], bad=a["bad"] + b["bad"], psk63=a, psk125=b)


# ---- the image decoders: the picture in the image's memory (dg_img) against the reference, the BMP the RT-core saved on the card
def img_session(mode, sub, pairs):
    import testlib, svcemu
    card = svcemu.SDCard(testlib.mk_sd({}, size_mb=64))
    s = tb.session(card=card); bad = []
    run_until_t(s, s.m.t() + 2.5)
    st = XStream(s, pairs, DAY0 * 1000 + 12 * 3600 * 1000)
    ok(time_set(s, st.utc_ms()) == F.OK, "TIME_SET", bad)
    r = s.m.call("dg_start", mode, sub)
    ok(r == 0, "dg_start %d %d: %d" % (mode, sub, r), bad)
    return s, st, bad, card


def img_read(s):
    """dg_img (dgx.h dgx_img_t): px, w, h, rows, done, busy, seq -> (w, h, rows, done, [[(r, g, b)]])"""
    a = s.syms["dg_img"]
    px, w, h, rows, done = struct.unpack("<IHHHB", s.m.mem(a, 11))
    raw = s.m.mem(px, w * max(rows, 1) * 2) if px and w else b""
    out = []
    for y in range(rows):
        row = []
        for x in range(w):
            c = raw[(y * w + x) * 2] | raw[(y * w + x) * 2 + 1] << 8
            row.append(((c >> 8) & 0xF8, (c >> 3) & 0xFC, (c << 3) & 0xF8))
        out.append(row)
    return w, h, rows, done, out


def card_file(card, path):
    """a file of the emulated SD card (mtools in the tools container), None when absent"""
    import tempfile, subprocess, testlib
    d = tempfile.mkdtemp(); img = os.path.join(d, "sd.img"); out = os.path.join(d, "f")
    open(img, "wb").write(bytes(card.img))
    r = subprocess.run(["mcopy", "-n", "-i", testlib._mi(img), "::" + path, out], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    return open(out, "rb").read() if r.returncode == 0 and os.path.exists(out) else None


def bmp_check(data, w, h, pic, bad, name):
    """a 24-bit bottom-up BMP of w x h whose pixels are the picture's (RGB565 widened: within 8)"""
    ok(data is not None and data[:2] == b"BM", "%s: no BMP on the card" % name, bad)
    if not data or data[:2] != b"BM": return
    off, bw, bh, bpp = struct.unpack("<I", data[10:14])[0], struct.unpack("<i", data[18:22])[0], struct.unpack("<i", data[22:26])[0], struct.unpack("<H", data[28:30])[0]
    ok(bw == w and bh == h and bpp == 24, "%s: BMP %dx%d %d bit (want %dx%d 24)" % (name, bw, bh, bpp, w, h), bad)
    stride = (w * 3 + 3) & ~3; worst = 0
    for y in range(0, h, max(1, h // 16)):
        for x in range(0, w, max(1, w // 16)):
            o = off + (h - 1 - y) * stride + x * 3
            b, g, r = data[o], data[o + 1], data[o + 2]
            pr, pg, pb = pic[y][x]
            worst = max(worst, abs(r - pr), abs(g - pg), abs(b - pb))
    ok(worst <= 8, "%s: BMP pixels differ from the picture by up to %d" % (name, worst), bad)


def pic_error(got, ref, rows):
    e = [0.0, 0.0, 0.0]; n = 0
    for y in range(rows):
        for x in range(len(ref[0])):
            for c in range(3): e[c] += abs(got[y][x][c] - ref[y][x][c])
            n += 1
    return [round(v / max(1, n), 1) for v in e]


def sstv_case(mode, snr, ppm, err_max, sub=0):
    vis, W, H = X.SSTV_MODES[mode][:3]
    f, ref = X.sstv_freqs(mode)
    pairs = X.fm_iq(f, snr_db=snr, clock_ppm=ppm, seed=int(snr) + 3, tail_s=2.0)
    s, st, bad, card = img_session(DG_SSTV, sub, pairs)
    L = Lines(s); w0 = time.time()
    st.run(st.secs() + 3.0); L.poll()
    got = [x["text"] for x in L.seen if x["mode"] == "sstv"]
    name = [m[1] for m in (("M1", "Martin M1"), ("M2", "Martin M2"), ("S1", "Scottie S1"), ("S2", "Scottie S2"), ("R36", "Robot 36"),
                           ("R72", "Robot 72"), ("PD90", "PD90"), ("PD120", "PD120")) if m[0] == mode][0]
    ok(got[:2] == ["SSTV %s (VIS %d)" % (name, vis), "SSTV %s done, %d rows" % (name, H)], "lines %s" % got, bad)
    w, h, rows, done, pic = img_read(s)
    ok(w == W and h == H and rows == H and done == 1, "picture %dx%d rows %d done %d" % (w, h, rows, done), bad)
    err = pic_error(pic, ref, min(rows, H)) if rows else [255, 255, 255]
    ok(max(err) <= err_max, "mean abs error per channel %s (max %d)" % (err, err_max), bad)
    s.run_for(3.0)
    ok(any("img: saved /OPEN705/IMG/SSTV0001.BMP" in l for l in s.ram_log().splitlines()), "no 'img: saved' log line", bad)
    if rows: bmp_check(card_file(card, "/OPEN705/IMG/SSTV0001.BMP"), W, H, pic, bad, "SSTV0001.BMP")
    pu = s.u32("imgsave_us_max")
    ok(pu < 30000, "imgsave_poll took %d us" % pu, bad)
    d = stats(s); x_common(s, bad, d)
    return dict(passed=not bad, bad=bad, lines=got, error=err, imgsave_us_max=pu, wall_s=round(time.time() - w0),
                stats={k: v for k, v in d.items() if k != "raw"})

@test
def t_sstv_m1():
    """SSTV Martin M1 (VIS 44) from the IQ at +15 dB (2500 Hz), the transmitter's clock 60 ppm fast (slant): the VIS line, the whole
    picture (320 x 256, done), mean abs error per channel <= 25 against the reference (colour bars, ramp, checkerboard); the RT-core
    saved \\OPEN705\\IMG\\SSTV0001.BMP (24 bit, the same pixels); imgsave_poll short"""
    return sstv_case("M1", 15, 60, 25)

@test
def t_sstv_r36():
    """SSTV Robot 36 (VIS 8, YCrCb, chroma every other line) at +12 dB, the clock 80 ppm slow: the whole picture (320 x 240), mean abs
    error <= 60 (noise: the 44 ms chroma lines; at +30 dB the host decoder is at 10 / 6 / 15)"""
    return sstv_case("R36", 12, -80, 60)

@test
def t_wefax():
    """WEFAX (120 lines a minute, IOC 576) from the IQ at +15 dB: start tone, phasing, the chart (160 lines = 80 rows of 904), the stop
    tone ends it; mean abs error <= 25 (grey levels 0..255) against the chart; saved as \\OPEN705\\IMG\\WEFAX0001.BMP"""
    chart = X.wefax_chart()
    pairs = X.fm_iq(X.wefax_freqs(chart), snr_db=15.0, lead_s=3.0, tail_s=3.0, seed=17)
    s, st, bad, card = img_session(DG_WEFAX, 0, pairs)
    L = Lines(s); w0 = time.time()
    st.run(st.secs() + 3.0); L.poll()
    got = [x["text"] for x in L.seen if x["mode"] == "wefax"]
    ok(got[:3] == ["WEFAX start IOC 576", "WEFAX phasing", "WEFAX picture"] and len(got) == 4 and got[3].startswith("WEFAX done, ") and
       got[3].endswith("(stop tone)"), "lines %s" % got, bad)
    w, h, rows, done, pic = img_read(s)
    ok(w == 904 and rows >= 78 and done == 1, "picture %dx%d rows %d done %d" % (w, h, rows, done), bad)
    ref = [[(int((chart[2 * y][x] + chart[2 * y + 1][x]) / 2 * 252),) * 3 for x in range(904)] for y in range(min(rows, 79))]
    err = pic_error(pic, ref, min(rows, 79)) if rows else [255]
    ok(max(err) <= 25, "mean abs error %s" % err, bad)
    s.run_for(3.0)
    ok(any("img: saved /OPEN705/IMG/WEFAX0001.BMP" in l for l in s.ram_log().splitlines()), "no 'img: saved' log line", bad)
    if rows: bmp_check(card_file(card, "/OPEN705/IMG/WEFAX0001.BMP"), 904, rows, pic, bad, "WEFAX0001.BMP")
    d = stats(s); x_common(s, bad, d)
    return dict(passed=not bad, bad=bad, lines=got, error=err, wall_s=round(time.time() - w0), stats={k: v for k, v in d.items() if k != "raw"})


# ================================================================ 20261218: spot reporting (rtcore/spot.c) - PSKReporter (UDP / IPFIX) and
# WSPRnet (HTTP POST) of the radio's own decodes over the WLAN station of the emulator's network model (emu/diag/models/cc3120_net.py:
# nothing leaves the harness; report.pskreporter.info / wsprnet.org are names of the model's DNS table)
PSK_IP, WSPRNET_IP = "192.168.1.30", "192.168.1.31"
MYCALL, MYGRID = "SQ6EMM", "JO81lc"                 # (mygrid is stored as AA00aa: "jo81LC" -> "JO81lc")
# the transmitting stations the reporter must find in each FT8 fixture (the receiver SQ6EMM itself never; free text never; a grid only
# from a 4-character locator that is not RR73; SP6ABC's grid comes from "CQ SP6ABC JO81" even when "DL1XYZ SP6ABC RR73" came first)
SPOT_EXP = {"ft8a": {"DL1XYZ": "", "K1ABC": "FN42", "SP9QRP": "KO00", "SP6ABC": "JO81", "OK2KKW": "JO60"},
            "ft8b": {"DL1XYZ": "", "K1ABC": "FN42", "SP6ABC": "JO81", "OK2KKW": "JO60"}}


def maiden(lat, lon):
    """the reference Maidenhead locator (6 characters, AA00aa) of a position, degrees north / east"""
    lon, lat = lon + 180.0, lat + 90.0
    return "%c%c%d%d%c%c" % (65 + int(lon // 20), 65 + int(lat // 10), int(lon % 20 // 2), int(lat % 10), 97 + int(lon % 2 * 12), 97 + int(lat % 1 * 24))


def spot_session(keys, hosts):
    """a booted image with the WLAN model (station joined: the receiver is not running in the digi rig, so wlansvc starts the module
    20 s after confirm()), the given settings keys sent as the menu does, the model's DNS names"""
    sys.path.insert(0, os.path.join(EMU, "diag")); sys.path.insert(0, os.path.join(EMU, "diag", "models"))
    import test_fw_wlan as W
    def model(w):
        w.passphrase = W.FIX_PASS
        w.hosts.update(hosts)
    s = tb.session(extra=lambda x: W.attach_net(x, model), card=W.card({}))
    s.net = s.board.wlan; s.port = F.Port(s)
    run_until_t(s, s.m.t() + 2.5)
    bad = []
    for k, v in list(W.profile()) + list(keys):
        ok(W.put(s, k, v) == F.OK, "SETTINGS_PUT %s=%s" % (k, v), bad)
    up = W.run_until(s, lambda: W.state(s) == "UP", 40.0)
    ok(up, "WLAN not UP: %s" % W.state(s), bad)
    return s, W, bad


def spot_kick(s):
    """the reporter's test hook (as `spot send`): send what is queued at the next pass - written straight into RAM so the IQ stream
    keeps its timing (a console command would hold the stream back)"""
    if "spot_test_send" in s.syms: s.m.uc.mem_write(s.syms["spot_test_send"], struct.pack("<I", 1))


def lines_of(st, L, tag, n, limit):
    """run the stream until the period `tag` has n decode lines (or limit seconds)"""
    t_end = st.s.m.t() + limit
    while st.s.m.t() < t_end and st.s.wdt_reset_at is None:
        st.run(0.5); L.poll()
        if len([x for x in L.seen if x["t"] == tag]) >= n: return True
    return False


def ipfix(d):
    """one PSKReporter datagram -> header, templates, receiver record, sender records (field order of the sender template variant D:
    senderCallsign, frequency, sNR, iMD, mode, informationSource, senderLocator, flowStartSeconds)"""
    ver, ln, t, seq, rid = struct.unpack(">HHIII", d[:16])
    out = dict(ver=ver, len=ln, size=len(d), t=t, seq=seq, rid=rid, sets=[], tmpl={}, rx=None, tx=[], bad=[])
    i = 16
    def sv(b, j):
        n = b[j]; return b[j + 1:j + 1 + n].decode("latin1"), j + 1 + n
    while i + 4 <= len(d):
        sid, sl = struct.unpack(">HH", d[i:i + 4])
        body = d[i + 4:i + sl]
        out["sets"].append((sid, sl))
        if sl < 4 or sl % 4: out["bad"].append("set %04x length %d" % (sid, sl)); break
        if sid in (2, 3): out["tmpl"][sid] = bytes(d[i:i + sl])
        elif sid == 0x9992:
            c, j = sv(body, 0); g, j = sv(body, j); sw, j = sv(body, j)
            out["rx"] = (c, g, sw)
            if any(body[j:]): out["bad"].append("receiver set: not null padded")
        elif sid == 0x9993:
            j = 0
            while j < len(body) and body[j]:
                c, j = sv(body, j); f, snr, imd = struct.unpack(">Ibb", body[j:j + 6]); j += 6
                m, j = sv(body, j); src = body[j]; j += 1; g, j = sv(body, j); fs = struct.unpack(">I", body[j:j + 4])[0]; j += 4
                out["tx"].append(dict(call=c, freq=f, snr=snr, imd=imd, mode=m, src=src, grid=g, t=fs))
            if any(body[j:]): out["bad"].append("sender set: not null padded")
        i += sl
    if i != len(d) or ln != len(d): out["bad"].append("length %d / header %d / sets end at %d" % (len(d), ln, i))
    return out


RX_TMPL = bytes.fromhex("0003002499920003" "0001" "8002FFFF0000768F" "8004FFFF0000768F" "8008FFFF0000768F" "0000")
TX_TMPL = bytes.fromhex("0002004499930008" "8001FFFF0000768F" "800500040000768F" "800600010000768F" "800700010000768F"
                        "800AFFFF0000768F" "800B00010000768F" "8003FFFF0000768F" "00960004")


def psk_sent(s): return [d for (dst, d) in s.net.udp_sent if dst == (PSK_IP, 4739)]


@test
def t_spot_psk():
    """PSKReporter (20261218): pskrep=1 with mycall empty -> nothing queued, nothing sent; mycall=sq6emm (stored SQ6EMM) -> the next FT8
    period's transmitting stations in one datagram to report.pskreporter.info:4739 (DNS looked up): IPFIX header (version 10, length,
    export time, sequence 0, random id), both templates (receiver options template + sender variant D), the receiver record (SQ6EMM, the
    locator of the board's GPS model (mygrid auto, gpson=1, timesrc=rtc) by the reference formula; datagram 2 after mygrid=jo81lc: JO81lc,
    "open705 <fw>"), one sender record per call (dial + audio Hz, SNR of the decode, FT8, informationSource 1, locator, the period's
    start); the next period: only the call not reported yet on that band (dedupe), same source socket, same random id, sequence = the
    records before, templates again (the first three datagrams); no datagram by the timer within the first 2 minutes; pskrep=0 -> nothing"""
    hosts = {"report.pskreporter.info": PSK_IP}
    # the locator: mygrid not set = auto (owner 2026-12-18) = the GPS fix of the board's receiver model (timesrc=rtc: its time is not used, the
    # stream's TIME_SET stays the clock); before period 2 a manual locator, which wins over GPS
    s, W, bad = spot_session([("pskrep", "1"), ("timesrc", "rtc"), ("gpson", "1"), ("mycall", "")], hosts)
    gps_loc = maiden(s.board.gps.lat, s.board.gps.lon)
    s, st, bad2 = setup(1, 0, ("ft8a", "ft8b"), pre_s=3.0, s=s); bad += bad2
    s.m.call("dg_servo", 0)
    DIAL = 14074000
    s.m.call("dg_set_dial", DIAL & 0xFFFFFFFF, DIAL >> 32)     # (20261218v30: dg_set_dial(uint64_t): r0 low, r1 high)
    L = Lines(s); per = st.per
    first = (st.u0 + per - 1) // per * per
    meta = G.meta()
    def tag(k): return hhmmss(first + k * per)
    def fx(k): return st.fx[((first + k * per) // per) % len(st.fx)]
    def nhost(k): return len(meta[fx(k)]["host"])
    res = {}
    # period 0: mycall empty -> nothing
    ok(lines_of(st, L, tag(0), nhost(0), 3.0 + per / 1000.0 + 12.0), "period 0: decodes %d" % len([x for x in L.seen if x["t"] == tag(0)]), bad)
    spot_kick(s); st.run(0.5)
    ok(not psk_sent(s), "a datagram without mycall: %d" % len(psk_sent(s)), bad)
    ok(W.put(s, "mycall", "sq6emm") == F.OK, "mycall=sq6emm", bad)
    res["mycall"] = W.get(s, "mycall")
    ok(res["mycall"] == "mycall=SQ6EMM", "mycall stored as %r" % res["mycall"], bad)
    # period 1 (ft8b): the first datagram
    ok(lines_of(st, L, tag(1), nhost(1), per / 1000.0 + 12.0), "period 1: decodes", bad)
    st.run(1.0)
    ok(not psk_sent(s), "a datagram before the timer / `spot send`: %d" % len(psk_sent(s)), bad)
    spot_kick(s); st.run(1.0)
    dg = psk_sent(s)
    ok(len(dg) == 1, "datagrams after period 1: %d" % len(dg), bad)
    unix_k = lambda k: (first + k * per) // 1000
    def check(p, k, want, seq0, n_desc, loc):
        ok(not p["bad"] and p["ver"] == 10, "datagram %d: %s" % (n_desc, p["bad"]), bad)
        ok(p["seq"] == seq0, "sequence %d, want %d (the records before)" % (p["seq"], seq0), bad)
        ok(abs(p["t"] - st.utc_ms() / 1000.0) < 5, "export time %d vs UTC %d" % (p["t"], st.utc_ms() // 1000), bad)
        ok(p["tmpl"].get(3) == RX_TMPL and p["tmpl"].get(2) == TX_TMPL, "templates %s" % {k_: v.hex() for k_, v in p["tmpl"].items()}, bad)
        ok(p["rx"] is not None and p["rx"][0] == MYCALL and p["rx"][1] == loc and p["rx"][2].startswith("open705 2026"), "receiver record %s" % (p["rx"],), bad)
        got = {x["call"]: x for x in p["tx"]}
        ok(sorted(got) == sorted(want) and len(got) == len(p["tx"]), "period %d senders %s, want %s" % (k, [x["call"] for x in p["tx"]], sorted(want)), bad)
        for c, g in want.items():
            x = got.get(c)
            if not x: continue
            fw = [l for l in L.seen if l["t"] == tag(k) and c in l["text"].split()]
            ok(x["grid"] == g, "%s locator %r want %r" % (c, x["grid"], g), bad)
            ok(x["mode"] == "FT8" and x["src"] == 1 and x["imd"] == 0 and x["t"] == unix_k(k), "%s fields %s (period start %d)" % (c, x, unix_k(k)), bad)
            ok(any(abs(x["freq"] - (DIAL + l["freq"])) <= 1 and x["snr"] == l["snr"] for l in fw), "%s freq %d snr %d vs decodes %s" % (c, x["freq"], x["snr"], [(l["freq"], l["snr"], l["text"]) for l in fw]), bad)
    p1 = ipfix(dg[0]) if dg else None
    if p1:
        check(p1, 1, SPOT_EXP[fx(1)], 0, 1, gps_loc)
        res["dgram1"] = dict(size=p1["size"], seq=p1["seq"], rx=p1["rx"], senders=[(x["call"], x["grid"], x["freq"], x["snr"]) for x in p1["tx"]])
    res["spotloc_gps"] = W.get(s, "spotloc")
    ok(res["spotloc_gps"] == "spotloc=%s (GPS)" % gps_loc, "spotloc %r, want %s (GPS)" % (res["spotloc_gps"], gps_loc), bad)
    ok(W.put(s, "mygrid", "jo81lc") == F.OK, "mygrid=jo81lc", bad)          # (a manual locator wins over the GPS fix)
    res["spotloc_manual"] = W.get(s, "spotloc")
    ok(res["spotloc_manual"] == "spotloc=JO81lc (manual)", "spotloc %r" % res["spotloc_manual"], bad)
    # period 2 (ft8a): only the station not reported yet
    ok(lines_of(st, L, tag(2), nhost(2), per / 1000.0 + 12.0), "period 2: decodes", bad)
    spot_kick(s); st.run(1.0)
    dg = psk_sent(s)
    ok(len(dg) == 2, "datagrams after period 2: %d" % len(dg), bad)
    if len(dg) >= 2 and p1:
        p2 = ipfix(dg[1])
        sent1 = set(SPOT_EXP[fx(1)])
        check(p2, 2, {c: g for c, g in SPOT_EXP[fx(2)].items() if c not in sent1}, len(p1["tx"]), 2, MYGRID)
        ok(p2["rid"] == p1["rid"] and p1["rid"] != 0, "random id %08x / %08x" % (p1["rid"], p2["rid"]), bad)
        res["dgram2"] = dict(seq=p2["seq"], senders=[x["call"] for x in p2["tx"]])
    srcs = set(c[1][2] for c in s.net.cmdlog if c[0] == 0x940D and len(c[1]) >= 12 and struct.unpack(">H", c[1][4:6])[0] == 4739)
    ok(len(srcs) == 1, "UDP sockets used for the datagrams: %s (want one)" % srcs, bad)
    ok(len([c for c in s.net.cmdlog if c[0] == 0x9C20 and b"pskreporter" in c[1]]) >= 1, "no DNS lookup of report.pskreporter.info", bad)
    # pskrep=0: nothing more
    ok(W.put(s, "pskrep", "0") == F.OK, "pskrep=0", bad)
    ok(lines_of(st, L, tag(3), nhost(3), per / 1000.0 + 12.0), "period 3: decodes", bad)
    spot_kick(s); st.run(1.0)
    ok(len(psk_sent(s)) == 2, "a datagram with pskrep=0: %d" % len(psk_sent(s)), bad)
    out = console(s, "spot stat", "spot")
    res["stat"] = out["spot stat"][-600:]
    ok("pskreporter" in out["spot stat"].lower() and "off" in out["spot stat"].lower(), "spot stat %r" % out["spot stat"][-400:], bad)
    pu = s.u32("spot_poll_us_max") if "spot_poll_us_max" in s.syms else None
    ok(pu is not None and pu < 20000, "spot_poll() took %s us" % pu, bad)
    ok(not s.net.errors, "module protocol errors: %s" % s.net.errors[:4], bad)
    tb.common(s, bad)
    return dict(passed=not bad, bad=bad, poll_us_max=pu, **res)


class WsprNet:
    """the simulated wsprnet.org:80: every connection one HTTP request (the head + Content-Length body); answer `code` and close"""
    def __init__(self, code=200):
        self.code, self.reqs = code, []
    def __call__(self, c, data):
        c.buf = getattr(c, "buf", b"") + data
        if b"\r\n\r\n" not in c.buf: return
        head, body = c.buf.split(b"\r\n\r\n", 1)
        n = [int(l.split(b":")[1]) for l in head.split(b"\r\n") if l.lower().startswith(b"content-length:")]
        if not n or len(body) < n[0]: return
        self.reqs.append((head.decode("latin1"), body[:n[0]].decode("latin1")))
        c.send(b"HTTP/1.1 %d %s\r\nContent-Type: text/html\r\nContent-Length: 16\r\n\r\n1 spot(s) added\n" % (self.code, b"OK" if self.code == 200 else b"ERR"))
        c.close()


@test
def t_spot_wspr():
    """WSPRnet (20261218): wsprnet=1, one WSPR period (2 decodes): wsprnet.org refuses the connection -> counted as a failure, nothing
    hangs (spot_poll short), tried again after the back-off; the server up -> one POST /post/ per spot (HTTP/1.1, Host, Content-Type
    application/x-www-form-urlencoded, Content-Length, Connection: close) with function=wspr, date, time, sig, dt, drift, tqrg (dial + audio,
    MHz), tcall, tgrid, dbm, version, rcall, rgrid, rqrg (the dial), mode=2; answered 200 -> counted as sent"""
    from urllib.parse import parse_qsl
    s, W, bad = spot_session([("wsprnet", "1"), ("mycall", MYCALL), ("mygrid", "jo81LC")], {"wsprnet.org": WSPRNET_IP})
    s, st, bad2 = setup(3, 0, ("wspr",), pre_s=3.0, s=s); bad += bad2
    DIAL = 14095600
    s.m.call("dg_set_dial", DIAL & 0xFFFFFFFF, DIAL >> 32)     # (20261218v30: dg_set_dial(uint64_t): r0 low, r1 high)
    L = Lines(s); per = st.per
    first = (st.u0 + per - 1) // per * per
    tag = hhmmss(first)
    ok(lines_of(st, L, tag, 2, 3.0 + per / 1000.0 + 40.0), "WSPR decodes %s" % L.seen, bad)
    st.run(2.0)
    conns = [c for c in s.net.cmdlog if c[0] == 0x9406 and struct.unpack(">H", c[1][4:6])[0] == 80]
    ok(len(conns) >= 1, "no connect to wsprnet.org:80 (refused) after the decodes", bad)
    srv = WsprNet()
    s.net.tcp_servers[(WSPRNET_IP, 80)] = srv
    W.run_until(s, lambda: len(srv.reqs) >= 2, 70.0)
    ok(len(srv.reqs) == 2, "POSTs %d" % len(srv.reqs), bad)
    s.run_for(1.0)
    want = {}
    for l in L.seen:
        if l["t"] == tag:
            w = l["text"].split()
            want[w[0]] = (w[1], w[2], l)
    import datetime
    d0 = datetime.datetime.utcfromtimestamp(first // 1000)
    for head, body in srv.reqs:
        lines = head.split("\r\n")
        ok(lines[0] == "POST /post/ HTTP/1.1", "request line %r" % lines[0], bad)
        hd = {l.split(":", 1)[0].lower(): l.split(":", 1)[1].strip() for l in lines[1:] if ":" in l}
        ok(hd.get("host") == "wsprnet.org" and hd.get("content-type") == "application/x-www-form-urlencoded" and hd.get("connection", "").lower() == "close",
           "headers %s" % hd, bad)
        q = parse_qsl(body, keep_blank_values=True)
        keys = [k for k, v in q]; f = dict(q)
        ok(keys == ["function", "date", "time", "sig", "dt", "drift", "tqrg", "tcall", "tgrid", "dbm", "version", "rcall", "rgrid", "rqrg", "mode"],
           "fields %s" % keys, bad)
        x = want.get(f.get("tcall"))
        ok(x is not None, "tcall %r not decoded (%s)" % (f.get("tcall"), list(want)), bad)
        if not x: continue
        grid, dbm, l = x
        ok(f["function"] == "wspr" and f["date"] == d0.strftime("%y%m%d") and f["time"] == d0.strftime("%H%M"), "date / time %s" % f, bad)
        ok(f["sig"] == str(l["snr"]) and abs(float(f["dt"]) - l["dt"]) <= 0.051 and f["drift"] == "0", "sig / dt / drift %s vs %s" % (f, l), bad)
        ok(f["tgrid"] == grid and f["dbm"] == dbm and f["mode"] == "2" and f["rcall"] == MYCALL and f["rgrid"] == MYGRID, "spot fields %s" % f, bad)
        ok(f["rqrg"] == "%.6f" % (DIAL / 1e6) and abs(float(f["tqrg"]) * 1e6 - (DIAL + l["freq"])) <= 1.01 and len(f["tqrg"].split(".")[1]) == 6, "qrg %s" % f, bad)
        ok(f["version"].startswith("open705-2026"), "version %r" % f["version"], bad)
    out = console(s, "spot stat")["spot stat"]
    ok("wsprnet" in out.lower() and re.search(r"\b2 sent", out) and re.search(r"failures [1-9]", out), "spot stat %r" % out[-500:], bad)
    pu = s.u32("spot_poll_us_max") if "spot_poll_us_max" in s.syms else None
    ok(pu is not None and pu < 20000, "spot_poll() took %s us" % pu, bad)
    ok(not s.net.errors, "module protocol errors: %s" % s.net.errors[:4], bad)
    tb.common(s, bad)
    return dict(passed=not bad, bad=bad, posts=[b for h, b in srv.reqs], connects=len([c for c in s.net.cmdlog if c[0] == 0x9406]), poll_us_max=pu,
                stat=out[-500:])


# ---- 20261223v04: the CI-V decodes extension (7F 10..12, docs/CIV.md 6.4) on real decodes, through the USB data port (ACM1)
def civ_usb(s):
    from usbmodel.host import Host, CdcPort
    s.h = Host(s.m); s.h.enumerate(); a1 = CdcPort(s.h); a1.open()
    return a1


def civ_drain(s, a1, t):
    """pump the USB host for t s of virtual time: every frame the radio sent (FE FE .. FD) -> list of bytes"""
    t_end = s.m.t() + t
    def c():
        while a1.poll_in(): pass                                            # (the host takes the IN data while it runs)
        return s.m.t() >= t_end
    s.h.pump(c, insns=4_000_000_000, chunk=2000)
    while a1.poll_in(): pass
    raw = bytes(a1.rxbuf); a1.rxbuf.clear()
    return [f + b"\xfd" for f in raw.split(b"\xfd") if f.startswith(b"\xfe\xfe")]


def bcdv(b, le=False):
    b = bytes(reversed(b)) if le else bytes(b)
    return int(b.hex())


def line_of(f):
    """FE FE to A4 7F 11 01 <seq 4> <hhmmss 3> <mode> <snr> <sign> <dt 2> <sign> <audio 2> <rf 6 LE> <len> <text> FD -> dict"""
    d = f[4:-1]
    if len(d) < 25 or d[:3] != b"\x7f\x11\x01": return None
    n = bcdv(d[24:25])
    return dict(to=f[2], seq=bcdv(d[3:7]), t=d[7:10].hex(), mode=bcdv(d[10:11]), snr=bcdv(d[11:12]) * (-1 if d[12] else 1),
                dt=bcdv(d[13:15]) * (-1 if d[15] else 1) / 100.0, audio=bcdv(d[16:18]), rf=bcdv(d[18:24], le=True), text=d[25:25 + n].decode(), ok=len(d) == 25 + n)


@test
def t_civ_decodes():
    """FT8 decodes (fixtures ft8a + ft8b, 2 periods, dial 14.074 MHz) read over CI-V (the stream stops while the host reads: 7F 10 state 03
    running or 01 waiting for IQ): civdgpush=1 -> every new line arrives unsolicited as
    FE FE 00 A4 7F 11 01 ... FD (to address 00); 7F 10 = running FT8, newest = the line count, oldest 1; 7F 11 00000000 16 = one frame per
    line in seq order (1..N) + the end frame 7F 11 00 <count> <newest> <oldest>: text, SNR, dt, audio frequency, RF = dial + audio and the
    period's hhmmss exactly as the image's own =DIGI lines; 7F 11 <N-1> 01 = the last line only"""
    import test_fw_civ as TC
    s, st, bad = setup(1, 0, ("ft8a", "ft8b"), pre_s=3.0)
    s.m.call("dg_servo", 0); s.m.call("dg_set_dial", 14074000, 0)            # (uint64: r0 = low, r1 = high word)
    a1 = civ_usb(s); p = F.Port(s)
    ok(p.call(F.SETTINGS_PUT, F.setting("civdgpush=1"))[0] == F.OK, "civdgpush=1", bad)
    a1.write(TC.civ(0x7F, 0x10)); civ_drain(s, a1, 0.2)                     # (the CI-V session; the push starts from the newest line now)
    L = Lines(s)
    st.run(3.0 + 15.0 * 2 + 14.85, every=lambda x: None)
    seen = L.poll()
    pushed = [line_of(f) for f in civ_drain(s, a1, 1.5)]
    pushed = [x for x in pushed if x and x["to"] == 0x00]
    ok(len(seen) >= 2, "decodes %d" % len(seen), bad)
    ok([x["text"] for x in pushed] == [x["text"] for x in seen], "pushed %s want %s" % ([x["text"] for x in pushed], [x["text"] for x in seen]), bad)
    p.call(F.SETTINGS_PUT, F.setting("civdgpush=0"))
    a1.write(TC.civ(0x7F, 0x10)); fr = civ_drain(s, a1, 0.3)
    n = len(seen)
    want = TC.ans(0x7F, 0x10, 0x03, 0x01, 0x00, *TC.bcdbe(n, 4), *TC.bcdbe(1, 4), *TC.bcdbe(n, 1))
    if fr and len(fr[0]) > 7 and fr[0][6] == 0x01: want = want[:6] + b"\x01" + want[7:]        # (state 01 = waiting for IQ: the rig stops the stream while the host reads)
    ok(len(fr) == 1 and fr[0][:len(want) - 1] == want[:-1] and fr[0][-9:-1] == b"ft8     ", "7F 10 %s want %s.. ft8" % ([f.hex() for f in fr], want[:-1].hex()), bad)
    got = []
    since = 0
    while since < n:
        a1.write(TC.civ(0x7F, 0x11, *TC.bcdbe(since, 4), 0x16)); fr = civ_drain(s, a1, 0.5)
        ls = [line_of(f) for f in fr]; end = [f for f in fr if f[4:7] == b"\x7f\x11\x00"]
        ok(end and bcdv(end[0][7:8]) == len([x for x in ls if x]) and bcdv(end[0][8:12]) == n and bcdv(end[0][12:16]) == 1, "end frame %s" % [f.hex() for f in end], bad)
        ls = [x for x in ls if x]
        if not ls: break
        got += ls; since = ls[-1]["seq"]
    ok([x["seq"] for x in got] == list(range(1, n + 1)), "seq %s" % [x["seq"] for x in got], bad)
    for x, y in zip(got, seen):
        ok(x["ok"] and x["to"] == 0xE0 and x["mode"] == 1 and x["text"] == y["text"] and x["snr"] == y["snr"] and abs(x["dt"] - y["dt"]) < 0.006
           and abs(x["audio"] - y["freq"]) <= 0.5 and x["rf"] == 14074000 + x["audio"] and x["t"] == y["t"], "line %s vs =DIGI %s" % (x, y), bad)
    a1.write(TC.civ(0x7F, 0x11, *TC.bcdbe(n - 1, 4), 0x01)); fr = civ_drain(s, a1, 0.5)
    ls = [line_of(f) for f in fr]; ls = [x for x in ls if x]
    ok(len(ls) == 1 and ls[0]["seq"] == n and ls[0]["text"] == seen[-1]["text"], "since N-1: %s" % ls, bad)
    tb.common(s, bad)
    return dict(passed=not bad, bad=bad, lines=n, texts=[x["text"] for x in seen])


@test
def t_civ_spots():
    """CW skimmer spot over CI-V: generated CW on the 7.025 MHz dial (800 Hz "CQ CQ DE DL1ABC DL1ABC K" and a QSO at 1300 Hz, as t_rbn) ->
    7F 12 00000000 08 = one spot frame FE FE E0 A4 7F 12 01 <seq 00000001> <hhmmss> <rf 6 LE> <snr> <sign> <wpm> "CQ      " "DL1ABC      "
    FD + the end frame 7F 12 00 01 <newest 1> <oldest 1>; RF within 150 Hz of 7025.8 kHz, WPM 15..30"""
    import test_fw_civ as TC
    s, st, bad = setup(7, 0, ("cw",), pre_s=0.5)
    s.m.call("dg_set_dial", 7025000, 0)
    sig = [(800, 22, "CQ CQ DE DL1ABC DL1ABC K", 0.5, 60.0), (1300, 20, "SP9XYZ DE OK1AB OK1AB 599 TU", 1.0, 60.0)]
    st.pairs["cw"] = G.iq12(cw_rows_audio(seed=5, sig=sig))
    a1 = civ_usb(s)
    st.run(52.0)
    a1.write(TC.civ(0x7F, 0x12, 0, 0, 0, 0, 0x08)); fr = civ_drain(s, a1, 0.5)
    sp = [f for f in fr if f[4:7] == b"\x7f\x12\x01"]; end = [f for f in fr if f[4:7] == b"\x7f\x12\x00"]
    ok(len(sp) == 1 and len(sp[0]) == 4 + 39 + 1, "spot frames %s" % [f.hex() for f in fr], bad)
    if sp:
        d = sp[0][4:-1]
        rf = bcdv(d[10:16], le=True)
        ok(bcdv(d[3:7]) == 1 and d[19:27] == b"CQ      " and d[27:39] == b"DL1ABC      " and abs(rf - 7025800) <= 150 and 15 <= bcdv(d[18:19]) <= 30,
           "spot %s (rf %d)" % (d.hex(), rf), bad)
    ok(end and end[0][7:16] == bytes([0x01, 0, 0, 0, 1, 0, 0, 0, 1]), "end frame %s" % [f.hex() for f in end], bad)
    tb.common(s, bad)
    return dict(passed=not bad, bad=bad)


if __name__ == "__main__":
    names = sys.argv[1:] or [n for n in TESTS if n not in ("soak", "wspr", "jt4", "pi4")] + (["soak"] if os.environ.get("DIGI_SOAK") else [])
    res = {}
    for n in names:
        t0 = time.time()
        try: res[n] = TESTS[n]()
        except Exception as e:
            import traceback
            res[n] = dict(passed=False, error="%s: %s" % (type(e).__name__, e), tb=traceback.format_exc().splitlines()[-6:])
        res[n]["secs"] = round(time.time() - t0, 1)
        print("%s fw-digi/%-22s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:3000]))
        sys.stdout.flush()
    print("TOTAL fw-digi: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
