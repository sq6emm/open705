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
stretch: ft4, wspr, jt4, pi4, q65."""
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


def setup(mode=1, sub=0, fixtures=("ft8a",), utc_err_ms=0, pre_s=3.0, boot_settle=2.5, start_at=None):
    """boot, UTC by TIME_SET (true + utc_err_ms), decoder on, stream from pre_s before a period boundary"""
    s = tb.session(); bad = []
    if JITTER[0]: s.m.uc.mem_write(s.syms["iq_test_jitter_us"], struct.pack("<I", JITTER[0]))
    run_until_t(s, s.m.t() + boot_settle)            # confirm(), MMU on
    per = G.meta()[fixtures[0]]["period_ms"]
    # the first period boundary at least pre_s ahead; true UTC now = boundary - pre_s
    b = DAY0 * 1000 + 12 * 3600 * 1000 + per * 40
    st = Stream(s, list(fixtures), b - int(pre_s * 1000))
    ok(time_set(s, st.utc_ms() + utc_err_ms) == F.OK, "TIME_SET", bad)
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


@test
def t_cw():
    """CW (stretch): the library's CW test capture (gen_capture2 cw: 20 wpm at 700 Hz, 30 wpm at 1500 Hz, +3 dB) played for 75 s:
    the words the firmware decodes on each tone cover >= 80 % of the host decoder's words on that tone, both calls are there"""
    s, st, bad = setup(7, 0, ("cw",), pre_s=0.5)
    L = Lines(s)
    st.run(75.0); L.poll()
    host = G.meta()["cw"]["host"]; res = {}
    for f0 in (700, 1500):
        hw = set(" ".join(h["text"] for h in host if abs(h["freq"] - f0) < 50).split())
        fw = set(" ".join(x["text"] for x in L.seen if abs(x["freq"] - f0) < 50).split())
        cov = len(hw & fw) / max(1, len(hw))
        res[f0] = dict(host=sorted(hw), fw=sorted(fw), cover=round(cov, 2))
        ok(cov >= 0.8, "tone %d: %.0f %% of the host words %s" % (f0, cov * 100, res[f0]), bad)
    ok("SP6ABC" in res[700]["fw"] and "SR6LEG" in res[1500]["fw"], "calls %s" % res, bad)
    d = stats(s)
    ok(d.get("faults") == 0, "stats %s" % d, bad)
    tb.common(s, bad)
    return dict(passed=not bad, bad=bad, tones=res, lines=len(L.seen), stats={k: v for k, v in d.items() if k != "raw"})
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
