#!/usr/bin/env python3
"""Emulation tests of the continuous text / data decoders (main/firmware/dg/dg_dec.c + dg/dec_*.c): group `fw`, suite `fw-dec`.

    scripts/dk.sh test python3 emu/fw/test_fw_dec.py [test ...]      (FW_FWM / FW_BUILD: another image)

The rig (emu/fw/test_fw_digi.py: CYC_PER_INSN 2 = the radio's CPU) plays the IF-DSP's side of the IQ stream: a fixture's 8 kS/s audio
(emu/fw/fixtures/dec/*.s16.gz, made by main/firmware/dg/test/run.sh fix: the host generators, known text, noise added) -> 12 kS/s IQ
(the positive band = the audio, USB) -> stream mode-2 words, set by set into the IQ ring. The decoder runs in the firmware as on the
radio; its lines are read from the `=DIGI` log. Per case: the expected text is in the lines, no fault, the main loop's longest
pass (dg_poll) under the 80 ms watchdog margin, the decoder's CPU (dg_dec_us / dg_dec_samples) printed and below a bound.
Cases: interface (modes, refused subs, the console), olivia (8/250 at -6 dB), contestia (16/500 clean, -60 Hz), mfsk16 (-4 dB, +31 Hz),
nospot (rtcore/spot.c reports none of these modes)."""
import gzip, json, os, re, struct, sys, time
HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE); ROOT = os.path.dirname(EMU)
sys.path.insert(0, HERE)
import test_fw_digi as D
import digigen as G
import test_fw_boot as tb

FIX = os.path.join(HERE, "fixtures", "dec")
TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
ok = tb.ok
DG_OLIVIA, DG_CONTESTIA, DG_MFSK, DG_DSC, DG_POCSAG, DG_AX25 = 8, 9, 10, 11, 12, 13
DG_SELCAL, DG_ALE = 22, 23          # (20261219: the digi_x.h HF decoders through dg_dec.c, after JS8 20 / JTTY 21)


def fixtures():
    out = {}
    for ln in open(os.path.join(FIX, "fixtures.txt")):
        f = ln.rstrip("\n").split("|")
        out[f[0]] = dict(mode=int(f[1]), sub=int(f[2]), text=f[3], iq=len(f) > 4 and f[4] == "iq")
    return out


class AStream(D.Stream):
    """D.Stream with the pairs of one audio capture (played once, then zeros) instead of the period fixtures; pairs: the complex
    baseband itself (an FM channel)"""
    def __init__(self, s, audio, pairs=None):
        self.s = s; self.per = 15000
        self.all = pairs if pairs is not None else G.iq12(audio + [0] * (len(audio) % 2))
        self.u0 = D.DAY0 * 1000 + 12 * 3600 * 1000; self.t0 = s.m.t()
        self.n = 0; self.seq = 0; self.skip = set(); self.pushed = 0; self.hold = 0
        self.head = struct.unpack("<I", s.m.mem(D.IQ + 16, 4))[0]
        self.cal_t = s.m.t(); self.cal_ms = s.m.call("ms_now")

    def set_pairs(self, n):
        k = n * 600; a = self.all
        return [a[k + j] if k + j < len(a) else (0, 0) for j in range(600)]


def load(name):
    raw = gzip.open(os.path.join(FIX, name + ".s16.gz"), "rb").read()
    return list(struct.unpack("<%dh" % (len(raw) // 2), raw))


def norm(t): return re.sub(r"\s+", " ", t.upper()).strip()


def run_fixture(name, extra_s=5.0):
    fx = fixtures()[name]; bad = []
    s = tb.session()
    D.run_until_t(s, s.m.t() + 2.5)
    cap = os.environ.get("DEC_CAPTURE")          # diagnosis: the decoder's input audio (dg_dec_audio's pcm) to this file (s16)
    if cap:
        from unicorn import UC_HOOK_CODE
        from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_R1
        fo = open(cap, "wb"); a = s.syms["dg_dec_audio"] & ~1
        def hk(uc, addr, size, u):
            p, n = uc.reg_read(UC_ARM_REG_R0), uc.reg_read(UC_ARM_REG_R1)
            fo.write(bytes(uc.mem_read(p, 2 * n)))
        s.m.uc.hook_add(UC_HOOK_CODE, hk, None, a, a)
    pairs = None
    if fx["iq"]:                                 # (an FM channel: the complex baseband, 12 kS/s s16 I, Q -> x 16384)
        raw = gzip.open(os.path.join(FIX, name + ".iq16.gz"), "rb").read(); v = struct.unpack("<%dh" % (len(raw) // 2), raw)
        pairs = [(v[2 * k] * 16384, v[2 * k + 1] * 16384) for k in range(len(v) // 2)]
        audio = [0] * (len(pairs) * 2 // 3)
    else:
        audio = load(name)
    st = AStream(s, audio, pairs)
    ok(D.time_set(s, st.utc_ms()) == D.F.OK, "TIME_SET", bad)
    r = s.m.call("dg_start", fx["mode"], fx["sub"])
    ok(r == 0, "dg_start %d %d: %d" % (fx["mode"], fx["sub"], r - (1 << 32) if r >> 31 else r), bad)
    L = D.Lines(s)
    st.run(len(audio) / 8000.0 + extra_s, every=lambda _st: L.poll())
    L.poll()
    text = " ".join(x["text"] for x in L.seen)
    ok(norm(fx["text"]) in norm(text), "%s: expected '%s' in '%s'" % (name, fx["text"], text), bad)
    ok(s.wdt_reset_at is None, "watchdog reset", bad)
    us, smp = D.u32(s, "dg_dec_us"), D.u32(s, "dg_dec_samples")
    cpu = 100.0 * us / max(1, smp * 125)
    pmax = D.u32(s, "dg_dec_call_us_max")       # (the longest decoder call = most of a dg_poll pass; the watchdog margin is 80 ms)
    faults = [x for x in L.other if "fault" in x.lower()]
    ok(not faults, "faults %s" % faults, bad)
    ok(pmax < 60000, "decoder call max %d us (late_tick 80 ms)" % pmax, bad)
    ok(cpu < 25.0, "decoder cpu %.1f %%" % cpu, bad)
    tb.common(s, bad)
    return dict(passed=not bad, bad=bad, text=text, lines=[(x["mode"], x["snr"], x["freq"], x["q"], x["text"]) for x in L.seen],
                cpu_pct=round(cpu, 1), call_max_us=pmax, samples=smp)


@test
def t_interface():
    """dg_start: Olivia subs 0..4 taken, 5 refused; Contestia 0..4 / 8 refused; MFSK 0, 1 / 2 refused; `digi olivia 2` starts, the stat
    line shows the decoder cpu; dg_band_dial has no dial for them (0)"""
    s = tb.session(); bad = []; c = s.m.call
    def st(m, sub): r = c("dg_start", m, sub); return r - (1 << 32) if r >> 31 else r
    ok(all(st(DG_OLIVIA, k) == 0 for k in range(5)) and st(DG_OLIVIA, 5) != 0, "olivia subs", bad)
    ok(all(st(DG_CONTESTIA, k) == 0 for k in range(5)) and st(DG_CONTESTIA, 8) != 0, "contestia subs", bad)
    ok(st(DG_MFSK, 0) == 0 and st(DG_MFSK, 1) == 0 and st(DG_MFSK, 2) != 0, "mfsk subs", bad)
    ok(c("dg_band_dial", DG_OLIVIA, 4) == 0, "no dial", bad)
    ok(st(DG_DSC, 0) == 0 and st(DG_DSC, 1) == 0 and st(DG_DSC, 2) != 0, "dsc subs", bad)
    ok(c("dg_dec_dial", DG_DSC, 0, 3) == 8412800 and c("dg_dec_dial", DG_DSC, 1, 0) == 156525000 and c("dg_dec_dial", DG_DSC, 0, 6) == 0, "dsc dials", bad)
    res = D.console(s, "digi olivia 2", "digi stat", "digi mfsk 1", "digi off")
    ok("digi: start olivia sub 2: 0" in res["digi olivia 2"] and "decoder cpu" in res["digi stat"], "console %s" % res, bad)
    ok("digi: start mfsk sub 1: 0" in res["digi mfsk 1"], "console mfsk %s" % res, bad)
    tb.common(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_olivia(): """Olivia 8/250, -6 dB in 2500 Hz, +22 Hz: the text decoded"""; return run_fixture("olivia_8-250")
@test
def t_contestia(): """Contestia 16/500 clean, -60 Hz"""; return run_fixture("contestia_16-500")
@test
def t_mfsk16(): """MFSK16 at -4 dB, +31 Hz"""; return run_fixture("mfsk16")


@test
def t_dsc_hf(): """DSC MF/HF (USB audio, 100 Bd): a distress alert at 0 dB in 2500 Hz: MMSI, nature, position, time"""; return run_fixture("dsc_hf")
@test
def t_dsc_vhf(): """DSC VHF ch 70 (the FM channel's IQ, 1200 Bd AFSK, CNR 14 dB, +220 Hz): an individual call with ACK RQ"""; return run_fixture("dsc_vhf")
@test
def t_pocsag(): """POCSAG 1200 Bd from the FM channel's IQ (CNR 14 dB, -150 Hz): a numeric and an alphanumeric page"""; return run_fixture("pocsag1200")
@test
def t_ax25(): """AX.25 1200 AFSK from the FM channel's IQ (CNR 15 dB, +1200 Hz Doppler: the line shows df+1.. Hz)"""; return run_fixture("ax25")


@test
def t_hf_iface():
    """20261219 (decoders group 3, SELCAL / ALE wired): dg_start SELCAL / ALE sub 0 taken, sub 1 refused; their channel lists
    (dg_dec_dial: SELCAL NAT 2899 .. 13306 kHz, ALE 3596 .. 28146 kHz, BAND steps through them); `digi selcal` / `digi ale` start"""
    s = tb.session(); bad = []; c = s.m.call
    def st(m, sub): r = c("dg_start", m, sub); return r - (1 << 32) if r >> 31 else r
    ok(st(DG_SELCAL, 0) == 0 and st(DG_SELCAL, 1) != 0, "selcal subs", bad)
    ok(st(DG_ALE, 0) == 0 and st(DG_ALE, 1) != 0, "ale subs", bad)
    ok(c("dg_dec_dial", DG_SELCAL, 0, 1) == 5598000 and c("dg_dec_dial", DG_SELCAL, 0, 6) == 0, "selcal dials", bad)
    ok(c("dg_dec_dial", DG_ALE, 0, 3) == 14109000 and c("dg_dec_dial", DG_ALE, 0, 8) == 0, "ale dials", bad)
    res = D.console(s, "digi selcal", "digi ale", "digi off")
    ok("digi: start selcal sub 0: 0" in res["digi selcal"] and "digi: start ale sub 0: 0" in res["digi ale"], "console %s" % res, bad)
    tb.common(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_selcal(): """SELCAL (host generator test_hf selcal_files): the call AB-CD at 0 dB per tone in 2500 Hz"""; return run_fixture("selcal")
@test
def t_ale_call(): """ALE 2G (host generator test_hf ale_files, the gr-ale-checked encoder): an individual call, +20 dB"""; return run_fixture("ale_call")
@test
def t_ale_amd(): """ALE 2G: a call with an AMD text message, +20 dB"""; return run_fixture("ale_amd")


@test
def t_nospot():
    """rtcore/spot.c's mode_name() (the filter of what is reported to PSKReporter / WSPRnet) names only the WSJT modes: the
    continuous decoders' lines (mode >= DG_OLIVIA) are never reported"""
    src = open(os.path.join(ROOT, "main", "firmware", "rtcore", "spot.c")).read()
    m = re.search(r"static const char \*mode_name\(int m\)\s*\{(.*?)\n\}", src, re.S)
    body = m.group(1) if m else ""
    cases = re.findall(r"case (DG_\w+):", body)
    bad = []
    ok(m is not None and "default: return 0" in body, "mode_name has a default of 0", bad)
    ok(set(cases) <= {"DG_FT8", "DG_FT4", "DG_WSPR", "DG_JT4", "DG_PI4", "DG_Q65"}, "reported modes %s" % cases, bad)
    return dict(passed=not bad, bad=bad, cases=cases)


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
        print("%s fw-dec/%-22s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:3000]))
        sys.stdout.flush()
    print("TOTAL fw-dec: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
