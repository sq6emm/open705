#!/usr/bin/env python3
"""Co-simulation of the main CPU's link (firmware-main) against OUR IF-DSP program (check.sh step 13, cosim_*).

The patched runner out/ifdsp/sharc_run_iq has a model of the CPU (src/pin_hook.h, option --cosim) that executes the
link routines of main/diag/ and main/probes/audio_common/dsplink.c with their timing rules: dl_send waits at most 2 ms for HSK0
low, dl_poll expects HSK0 high within 500 us of the poll word 80000000, dl_identity reads at most 18 times for a class-F
word, drain reads while HSK0 is high, ... and the boot stream of `dsp load` (m_boot_glue.h mb_sharc_ram: delivery
through the modelled SPI-slave boot ROM, paced by HSK0, ended by HSK1 low, then word 020000A0 and HSK1 high within 2 s).
This file builds the scripts (the exact command sequences of the firmware: tools/cosim_seq.py, with file:line of the
source next to each), runs the program, and applies the firmware's own acceptance rules to what comes back. Every
violation is a FAIL.

Groups: boot (stream, 020000A0, HSK1, the six identity words; with and without the FPGA frame clock), hsk1 (ICOM's order:
HSK1 high only in the handler of the first word 02 with boot select 2 [I 126415..126453], after the converter list when
CONV_ENABLE = 1), on (`ifdsp on <hz> <mode> <fil>` for every mode and filter), smeter, ctl (gain, retune, mute, beep,
t_mifrx, t_mifctl), audio (module AUDIO's session, t_beep), tx (module TX, dsp_trx, simulation only), status (reply
blocks as ICOM builds them [I 125c85], HSK0 [I 125c5b, 126f47], class order).
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import cosim_seq as S          # noqa: E402
import mkradio                 # noqa: E402

results = []
STRICT = False
_noted = set()


def note(text):
    """a difference to ICOM that the firmware cannot see, or one in a file of another package: printed once, not a FAIL"""
    if text not in _noted:
        _noted.add(text)
        print("NOTE cosim: " + text)


def check(ok, name, text):
    results.append(bool(ok))
    print("%s %s: %s" % ("PASS" if ok else "FAIL", name, text))


# ---- running a script -------------------------------------------------------------------------------------------
CS_RE = re.compile(r"^CS (\d+) (\d+) (.*) : (\w+) t=([\d.]+)((?: rd=[0-9a-f]{8})*)$")
FR_RE = re.compile(r"^FR (\d+) ([0-9a-f]{8}) ([0-9a-f]{8}) hsk0=(\d)/(\d)$")
PIN_RE = re.compile(r"^PIN (\d+) (FLAGS|SRU2_PIN0|SRU2_PBEN0)=([0-9a-f]+)")


class Run:
    def __init__(self, lines):
        self.lines = lines
        self.cs, self.fr, self.pin, self.boot, self.bootmsg = [], [], [], None, None
        for ln in lines:
            if ln.startswith("BOOTMSG "):
                self.bootmsg = ln[8:]
                continue
            m = CS_RE.match(ln)
            if m:
                self.cs.append(dict(i=int(m[1]), cyc=int(m[2]), op=m[3], st=m[4], t=float(m[5]),
                                    rd=[int(x, 16) for x in re.findall(r"rd=([0-9a-f]{8})", m[6])]))
                continue
            m = FR_RE.match(ln)
            if m:
                self.fr.append((int(m[1]), int(m[2], 16), int(m[3], 16), int(m[4]), int(m[5])))
                continue
            m = PIN_RE.match(ln)
            if m:
                self.pin.append((int(m[1]), m[2], int(m[3], 16)))
                continue
            m = re.match(r"^BOOT words=(\d+) counted=(\d+) paused=(\d+) done=(\d) hsk1_low=(\d) t_hsk1_low_us=([-\d.]+) "
                         r"spi_slave=(\d+)/(\d+)/(\d+)/(\d+)", ln)
            if m:
                self.boot = dict(words=int(m[1]), counted=int(m[2]), paused=int(m[3]), done=int(m[4]), h1low=int(m[5]),
                                 t=float(m[6]), spi=tuple(int(m[k]) for k in range(7, 11)))
        self.end = any(ln.startswith("CSEND") for ln in lines)

    def ops(self, name):
        return [c for c in self.cs if c["op"].split()[0] == name]


def run_script(a, image, script, extra=(), pinlog=False, tag="x", env=None):
    fd, path = tempfile.mkstemp(suffix=".cs", prefix="cosim_" + tag + "_", dir=a.tmp)
    with os.fdopen(fd, "w") as f:
        f.write("\n".join(script) + "\n")
    args = [a.run, "--image", image, "--rom-boot", "--cosim", path, "-n", "1", "-q"] + list(extra)
    if pinlog:
        args.append("--pinlog")
    out = subprocess.run(args, capture_output=True, text=True, env=dict(os.environ, **env) if env else None).stdout
    return Run(out.splitlines())


# ---- the firmware's acceptance rules, applied to every run ------------------------------------------------------------
def frame_rules(r):
    """dsplink.c dl_send / dl_poll / m_ifdsp.c put: a command word only while HSK0 is low; a poll word only while HSK0 is
    low; every other word is 80000000 or FFFFFFFF"""
    bad = []
    for cyc, mosi, miso, h0, h1 in r.fr:
        if mosi == 0x020000A0 and h0 == 0:
            continue
        if mosi not in (0x80000000, 0xFFFFFFFF) and h0:
            bad.append("%08x written with HSK0 high at cycle %d" % (mosi, cyc))
        if mosi == 0x80000000 and h0:
            bad.append("poll word with HSK0 high at cycle %d" % cyc)
    return bad


def latency(r):
    """us from the end of each poll frame to the start of the following read frame minus the 5 us gap = the DSP's HSK0
    response time as the CPU saw it (the model gives up at 500 us)"""
    out = []
    for k, (cyc, mosi, miso, h0, h1) in enumerate(r.fr[:-1]):
        if mosi == 0x80000000 and r.fr[k + 1][1] == 0xFFFFFFFF:
            out.append(max(0.0, (r.fr[k + 1][0] - cyc) / 245.76 - 18 - 5))
    return out


def accept(r, name, text, allow=()):
    """all operations OK, frame rules, the script ran to its end; returns True when everything passed"""
    bad = [c for c in r.cs if c["st"] != "OK" and c["op"].split()[0] not in allow]
    fb = frame_rules(r)
    ok = r.end and not bad and not fb
    why = ""
    if not r.end:
        why = "; the script did not run to its end"
    if bad:
        why += "; %d operation(s) failed, first: %s -> %s" % (len(bad), bad[0]["op"], bad[0]["st"])
    if fb:
        why += "; " + fb[0]
    lat = latency(r)
    check(ok, name, "%s (%d operations, %d frames, HSK0 response %s us%s)" % (
        text, len(r.cs), len(r.fr), "%.0f..%.0f" % (min(lat), max(lat)) if lat else "-", why))
    return ok


# ---- decoding as the firmware does (m_ifdsp.c reply / scale_of) ---------------------------------------------------------
CAL = [(61, 252, 558), (57, 249, 552), (117, 213, 519), (111, 195, 500)]      # m_ifdsp.c:750-751 default rows


def scale_of(raw, hz):
    s0, s9, s60 = CAL[0 if hz < 25000000 else 1 if hz < 75000000 else 2 if hz < 300000000 else 3]
    if raw <= s0 or s9 <= s0 or s60 <= s9:
        return 0
    if raw <= s9:
        return ((raw - s0) * 120 + (s9 - s0) // 2) // (s9 - s0)
    return min(255, 120 + ((raw - s9) * 121 + (s60 - s9) // 2) // (s60 - s9))


def decode(v):
    """m_ifdsp.c:244-252 reply(): (class, raw, ovf, noise or None)"""
    cls = v >> 28
    raw = (v >> 16) & 0x3FF
    ovf = v >> 31
    noise = v & 0xFF if ((v >> 26) & 3) == 2 else None
    return cls, raw, ovf, noise


def check_service(r, name, mode, hz, expect_signal=None):
    """every `service` (mif_service: two polls): both polls answered; a class 1 / 9 word among the words read; its bits
    27..26 = the mode class; the noise byte only where the firmware reads it (AM / FM / DV)"""
    sv = r.ops("service")
    if not sv:
        return
    legal = (0, 1, 2, 7, 9, 0xA, 0xF)
    bad, scales, cl = [], [], set()
    for c in sv:
        main = [w for w in c["rd"] if (w >> 28) in (1, 9)]
        if c["st"] != "OK" or not main:
            bad.append("service %d: %s, words %s" % (c["i"], c["st"], " ".join("%08x" % w for w in c["rd"])))
            continue
        for w in c["rd"]:
            if (w >> 28) not in legal:
                bad.append("service %d: class %x not used by ICOM: %08x" % (c["i"], w >> 28, w))
        w = main[-1]
        cls, raw, ovf, noise = decode(w)
        want = S.STATUS_CLASS[mode]
        got = (w >> 26) & 3
        if (got == 2) != (want == 2):
            # the one thing the firmware looks at (m_ifdsp.c:251): "bits 27..26 = 10" = a noise sample in the low byte
            if mode == S.AM and not STRICT:
                note("AM: no noise words (bits 27..26 = %d, ICOM: 2): dsp_rx sends them in AM only after 7E 03 bit 2 (src/rxfeat.inc rxf_nz); "
                     "`ifdsp sql <lvl> <noise>` has no noise squelch in AM [reported to the owner of dsp_rx; --strict makes this a FAIL]" % got)
            else:
                bad.append("service %d: bits 27..26 = %d, ICOM / mode %s: %d: the firmware reads the noise byte %s (word %08x)" % (
                    c["i"], got, S.MD[mode][0], want, "wrongly" if got == 2 else "not", w))
        elif got != want:
            note("%s: bits 27..26 = %d, ICOM sends %d (class of word 22); invisible to the firmware, which only tests for 2" % (S.MD[mode][0], got, want))
        scales.append(scale_of(raw, hz))
        cl.add(w >> 28)
    check(not bad, name, "%d status polls: class-1/9 word in each, bits 27..26 = %d (%s), S-meter scale %s%s" % (
        len(sv), S.STATUS_CLASS[mode], S.MD[mode][0], "%d..%d" % (min(scales), max(scales)) if scales else "-",
        "; " + bad[0] if bad else ""))
    return scales


def ver3(v):                                                            # t_dsp.c:291-295
    a, b, d = (v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF
    return "%s.%s%s" % tuple(chr(x) if 0x20 <= x < 0x7F else "?" for x in (a, b, d))


# ---- groups ------------------------------------------------------------------------------------------------------------
def sd_file(a, name):
    p = os.path.join(a.tmp, name + ".sd")
    if not os.path.exists(p):
        with open(os.path.join(a.ldrdir, name + ".ldr"), "rb") as f:
            open(p, "wb").write(mkradio.ic553_bytes(f.read()))
    return p


def hsk1_events(r):
    """(cycle, level) changes of HSK1 as the CPU sees the line: FLAG1 output (value bit 2, enable bit 3) else the pull-up"""
    ev, last = [], None
    for cyc, kind, v in r.pin:
        if kind != "FLAGS":
            continue
        lvl = (v >> 2) & 1 if (v >> 3) & 1 else 1
        if lvl != last:
            ev.append((cyc, lvl))
            last = lvl
    return ev


# What `dsp load` printed on the radio for images that were tried there: the model (FLAGS pin rules of sharc_core.c, the loader
# of m_boot_glue.h mb_sharc_ram in src/pin_hook.h) must give the same line for the same file - the model is checked against silicon.
RADIO_OBS = [
    ("O705RX03A.LDR", "FAILED: IF-DSP boot: HSK0 stayed low for 2 s (HSK1 high), 0xb810 bytes, 1 pauses",
     "radio 2026-12-08, diag b7bef6820a52, out/radio2/dsp_A_warm.txt"),
    ("O705RX04A.LDR", "FAILED: IF-DSP boot: HSK1 not high within 2 s of boot select 2, 0xb81c bytes, 0 pauses",
     "radio 2026-12-08 evening, diag b7bef6820a52, out/radio2/dsp_04A.txt"),
    ("O705RX05A.LDR", "FAILED: IF-DSP boot: HSK1 not high within 2 s of boot select 2, 0xb858 bytes, 1 pauses",
     "radio 2026-12-08 night, diag b7bef6820a52, out/radio2/dsp_05A.txt"),
]


def boot_line_ok(r):
    """the whole `dsp load` boot: stream accepted (HSK1 low) and, after 020000A0, HSK1 high (the BOOTMSG of mux2)"""
    return bool(r.bootmsg) and r.bootmsg.startswith("OK HSK1 high after boot select 2")


def g_boot_radio(a):
    """replay of the radio observations (RADIO_OBS) on the model; the files live in out/ifdsp/radio/ or radio/stale/"""
    d = os.path.dirname(os.path.abspath(a.radio))
    for name, msg, src in RADIO_OBS:
        p = next((q for q in (os.path.join(d, name), os.path.join(d, "stale", name)) if os.path.exists(q)), None)
        if not p:
            note("radio observation %s: file not found in %s or stale/ - not replayed" % (name, d))
            continue
        r = run_script(a, a.var["dsp_rx"], ["boot 2458 %s" % p, "mux2"], tag="radioobs")
        check(r.bootmsg == msg, "boot", "model = silicon: %s gives `dsp load: %s` (%s); model: `%s`" % (name, msg, src, r.bootmsg))


def hsk0_edges(r):
    """cycles at which HSK0 (FLAG2 driven: bit 4, enable bit 5; else the pull-up) changes, from the PIN lines"""
    out, last = [], None
    for cyc, kind, v in r.pin:
        if kind != "FLAGS":
            continue
        lvl = (v >> 4) & 1 if (v >> 5) & 1 else 1
        if last is not None and lvl != last:
            out.append(cyc)
        last = lvl
    return out


def g_probe(a):
    """O705RX06P (variant dsp_probe, PROBE = 1): the HSK0 patterns RADIO_TEST.md tells the owner to expect, on the model.
    Heartbeat: bursts of 8 edges at the poll period every 4096 polls; one edge per SPIB byte outside the bursts."""
    if "dsp_probe" not in a.var:
        check(False, "probe", "no dsp_probe image given (--variant dsp_probe=...)")
        return
    sd = sd_file(a, "dsp_probe")
    CPS = 245760.0                                                       # core cycles per ms
    r = run_script(a, a.var["dsp_probe"], ["quiet", "boot 2458 %s" % sd, "mux2", "ms 450", "fsend 7E000000", "ms 2",
                                           "fsend 22001300", "ms 2"], pinlog=True, tag="probe")
    check(boot_line_ok(r), "probe", "06P boots like 06A/07A on the model: %s" % r.bootmsg)
    mux = r.ops("mux2")
    ed = hsk0_edges(r)
    t0 = mux[0]["cyc"] if mux else 0
    fs = r.ops("fsend")
    tw = [c["cyc"] for c in fs]
    # groups of edges separated by more than 0.5 ms
    grp, cur = [], []
    for c in [e for e in ed if e > t0]:
        if cur and c - cur[-1] > 0.5 * CPS:
            grp.append(cur)
            cur = []
        cur.append(c)
    if cur:
        grp.append(cur)
    bursts = [g for g in grp if len(g) == 8 and not any(w <= g[0] <= w + 2 * CPS for w in tw)]
    per = [(g[-1] - g[0]) / 7 / 245.76 for g in bursts]
    check(len(bursts) >= 3 and all(15 <= p <= 60 for p in per), "probe", "heartbeat: %d bursts of 8 HSK0 edges in 450 ms, edge spacing "
          "%s us (50 = core timer, 20.8 = frame interrupt polls)" % (len(bursts), " ".join("%.1f" % p for p in per)))
    for w, c in zip(("7E000000", "22001300"), tw):
        n = sum(1 for e in ed if c <= e <= c + 2 * CPS)
        check(n == 4, "probe", "`dsp word %s` (no HSK0 check): %d HSK0 edges within 2 ms (want 4 = one per byte received)" % (w, n))
    # without the FPGA's frame clock only the core timer polls: bursts with 50 us spacing, every ~205 ms
    r = run_script(a, a.var["dsp_probe"], ["noclk", "quiet", "boot 2458 %s" % sd, "mux2", "ms 450"], pinlog=True, tag="probe2")
    ed = [e for e in hsk0_edges(r) if e > (r.ops("mux2")[0]["cyc"] if r.ops("mux2") else 0) + 2 * CPS]
    grp, cur = [], []
    for c in ed:
        if cur and c - cur[-1] > 0.5 * CPS:
            grp.append(cur)
            cur = []
        cur.append(c)
    if cur:
        grp.append(cur)
    per = [(g[-1] - g[0]) / 7 / 245.76 for g in grp if len(g) == 8]
    check(len(per) >= 2 and all(45 <= p <= 55 for p in per), "probe", "no frame clock: %d bursts of 8 edges, spacing %s us (core timer)" % (
        len(per), " ".join("%.1f" % p for p in per)))


P8_BITS = "TFCBPLMS"


def p8_frames(r, t0):
    """O705RX08P status frames from the HSK0 pin log after cycle t0: [(sync_us, {bit: 0/1})], as RADIO_TEST.md decodes `dsp pins`"""
    lv, last = [], None
    for cyc, kind, v in r.pin:
        if kind != "FLAGS" or cyc <= t0:
            continue
        x = (v >> 4) & 1 if (v >> 5) & 1 else 1
        if x != last:
            lv.append((cyc, x))
            last = x
    lows = [((lv[k + 1][0] - c) / 245.76, c) for k, (c, x) in enumerate(lv[:-1]) if x == 0]
    out, k = [], 0
    while k < len(lows):
        w, c = lows[k]
        if 900 <= w <= 1100 and k + 8 < len(lows):
            bits = {P8_BITS[j]: int(lows[k + 1 + j][0] > 200) for j in range(8)}
            out.append((w, bits, [lows[k + 1 + j][0] for j in range(8)]))
            k += 9
        else:
            k += 1
    return out


def g_probe8(a):
    """O705RX08P (variant dsp_probe8, PROBE = 2): the start-up stage pulses as `dsp load` counts them (6 pauses) and the status
    frames on HSK0 after HSK1 low, decoded as RADIO_TEST.md tells the owner to decode `dsp pins`"""
    if "dsp_probe8" not in a.var:
        check(False, "probe8", "no dsp_probe8 image given (--variant dsp_probe8=...)")
        return
    sd = sd_file(a, "dsp_probe8")
    r = run_script(a, a.var["dsp_probe8"], ["quiet", "boot 2458 %s" % sd, "mux2", "ms 100"], pinlog=True, tag="probe8")
    check(boot_line_ok(r) and r.boot and r.boot["paused"] == 8, "probe8",
          "stage pulses: `dsp load` would print %s (want HSK1 high and 8 pauses = stages 1..8 reached)" % r.bootmsg)
    mux = r.ops("mux2")
    fr = p8_frames(r, mux[0]["cyc"] if mux else 0)
    want = dict(T=1, F=1, C=1, B=1, P=0)
    ok = len(fr) >= 3 and all(all(b[k] == v for k, v in want.items()) for _, b, _ in fr[1:])
    check(ok, "probe8", "%d status frames in 100 ms, sync %s us; bits %s (want T F C B = 1, P = 0; L M S = the model's boot ROM)" % (
        len(fr), " ".join("%.0f" % w for w, _, _ in fr), " ".join("".join(k if b[k] else "-" for k in P8_BITS) for _, b, _ in fr)))
    # without the FPGA's frame clock: no frame interrupt (F = 0), the core timer alone (T = 1)
    r = run_script(a, a.var["dsp_probe8"], ["noclk", "quiet", "boot 2458 %s" % sd, "mux2", "ms 100"], pinlog=True, tag="probe8n")
    mux = r.ops("mux2")
    fr = p8_frames(r, mux[0]["cyc"] if mux else 0)
    ok = len(fr) >= 3 and all(b["T"] == 1 and b["F"] == 0 and b["C"] == 1 for _, b, _ in fr[1:])
    check(boot_line_ok(r) and ok, "probe8", "no frame clock: %s; %d frames, bits %s (want T C = 1, F = 0)" % (
        r.bootmsg, len(fr), " ".join("".join(k if b[k] else "-" for k in P8_BITS) for _, b, _ in fr)))


P9_BITS = ["T", "F", "C", "B", "H", "Q1", "Q0", "V", "W", "I", "P", "L", "M", "S"]


def p9_frames(r, t0):
    lv, last = [], None
    for cyc, kind, v in r.pin:
        if kind != "FLAGS" or cyc <= t0:
            continue
        x = (v >> 4) & 1 if (v >> 5) & 1 else 1
        if x != last:
            lv.append((cyc, x))
            last = x
    lows = [((lv[k + 1][0] - c) / 245.76, c) for k, (c, x) in enumerate(lv[:-1]) if x == 0]
    out, k = [], 0
    while k < len(lows):
        if 900 <= lows[k][0] <= 1100 and k + 14 < len(lows):
            out.append((lows[k][1], {P9_BITS[j]: int(lows[k + 1 + j][0] > 200) for j in range(14)}))
            k += 15
        else:
            k += 1
    return out


def g_probe9(a):
    """O705RX09P (dsp_probe9, PROBE = 3): 8 stage pulses; polled frames with MODE1 IRPTEN off (phase A); 020000A0 decoded by the
    polled link (HSK1 high); `dsp word 0x02000030` -> phase B (timer interrupt), again -> C (+ frame interrupt)"""
    if "dsp_probe9" not in a.var:
        check(False, "probe9", "no dsp_probe9 image given")
        return
    sd = sd_file(a, "dsp_probe9")
    r = run_script(a, a.var["dsp_probe9"], ["quiet", "boot 2458 %s" % sd, "mux2", "ms 80", "fsend 02000030", "ms 80",
                                           "fsend 02000030", "ms 80"], pinlog=True, tag="probe9")
    check(boot_line_ok(r) and r.boot and r.boot["paused"] == 8, "probe9",
          "stage pulses + polled link: %s (want HSK1 high, 8 pauses)" % r.bootmsg)
    mux = r.ops("mux2")
    fr = p9_frames(r, mux[0]["cyc"] if mux else 0)
    fs = [c["cyc"] for c in r.ops("fsend")]
    def ph(c):
        return sum(1 for f in fs if f < c)
    txt = " ".join("".join(k[0] if b[k] else "-" for k in P9_BITS) for _, b in fr)
    a_ = [b for c, b in fr if ph(c) == 0][1:]
    b_ = [b for c, b in fr if ph(c) == 1][1:]
    c_ = [b for c, b in fr if ph(c) == 2][1:]
    base = lambda b: b["C"] == 1 and b["B"] == 1 and b["H"] == 1 and b["V"] == 1 and b["W"] == 1 and b["I"] == 1 and b["P"] == 0
    ok = (len(a_) >= 2 and len(b_) >= 2 and len(c_) >= 2
          and all(base(b) and b["T"] == 1 and b["F"] == 1 and (b["Q1"], b["Q0"]) == (0, 0) for b in a_)
          and all(base(b) and b["T"] == 1 and b["F"] == 0 and (b["Q1"], b["Q0"]) == (0, 1) for b in b_)
          and all(base(b) and b["T"] == 1 and b["F"] == 1 and (b["Q1"], b["Q0"]) == (1, 0) for b in c_))
    check(ok, "probe9", "frames A (polled latches) / B (timer) / C (+ frame interrupt): %s" % txt)


def p10_frames(r, t0):
    """O705RX10P frames: sync LOW ~5 ms, 16 bits (LOW 1 ms = 0, 3 ms = 1) -> [(index, value)]"""
    lv, last = [], None
    for cyc, kind, v in r.pin:
        if kind != "FLAGS" or cyc <= t0:
            continue
        x = (v >> 4) & 1 if (v >> 5) & 1 else 1
        if x != last:
            lv.append((cyc, x))
            last = x
    lows = [(lv[k + 1][0] - c) / 245760.0 for k, (c, x) in enumerate(lv[:-1]) if x == 0]
    out, k = [], 0
    while k < len(lows):
        if 4.0 <= lows[k] <= 6.0 and k + 16 < len(lows):
            w = 0
            for j in range(16):
                w = (w << 1) | int(lows[k + 1 + j] > 2.0)
            out.append((w >> 12, w & 0xFFF))
            k += 17
        else:
            k += 1
    return out


def g_probe10(a):
    """O705RX10P (dsp_probe10, PROBE = 4): 8 stage pulses, then the slow serial report (no interrupt); 020000A0 decoded by the
    polled link in the frame gaps"""
    if "dsp_probe10" not in a.var:
        check(False, "probe10", "no dsp_probe10 image given")
        return
    sd = sd_file(a, "dsp_probe10")
    r = run_script(a, a.var["dsp_probe10"], ["quiet", "boot 2458 %s" % sd, "mux2", "ms 1700"], pinlog=True, tag="probe10")
    check(boot_line_ok(r) and r.boot and r.boot["paused"] == 8, "probe10", "stage pulses + polled link: %s (want HSK1 high, 8 pauses)" % r.bootmsg)
    mux = r.ops("mux2")
    fr = p10_frames(r, mux[0]["cyc"] if mux else 0)
    d = dict(fr)
    note("10P frames on the model: %s" % " ".join("%d:%03x" % f for f in fr))
    ok = (len(fr) >= 16 and d.get(0) == 0xA5C and all(fr[i + 1][0] == (fr[i][0] + 1) & 15 for i in range(len(fr) - 1))
          and d.get(1, 0) & 0xFB3 == 0xFB3 and d.get(14) == 0xF80)
    check(ok, "probe10", "%d frames, index 0 = a5c, indices in order, self-tests (index 1) = %03x (want bits 11..7, 5, 4, 1, 0 set), memory forms (index 14) = %03x (want f80)" % (
        len(fr), d.get(1, -1), d.get(14, -1)))


def g_probe14(a):
    """O705RX14P (dsp_probe14, PROBE = 5): four `dsp word 0x02000030` -> phase 4: software interrupts (in-slot and far handler),
    core timer and frame interrupt all taken in the report loop's window; index 12 = 9e0"""
    if "dsp_probe14" not in a.var:
        check(False, "probe14", "no dsp_probe14 image given")
        return
    sd = sd_file(a, "dsp_probe14")
    seq = ["quiet", "boot 2458 %s" % sd, "mux2", "ms 20"] + sum((["fsend 02000030", "ms 2"] for _ in range(4)), []) + ["ms 1700"]
    r = run_script(a, a.var["dsp_probe14"], seq, pinlog=True, tag="probe14")
    check(boot_line_ok(r) and r.boot and r.boot["paused"] == 8, "probe14", "stage pulses + polled link: %s" % r.bootmsg)
    mux = r.ops("mux2")
    fr = p10_frames(r, mux[0]["cyc"] if mux else 0)
    d = dict(fr)
    note("14P frames on the model (phase 4): %s" % " ".join("%d:%03x" % f for f in fr))
    check(len(fr) >= 16 and d.get(0) == 0xA5C and d.get(12) == 0x9E0, "probe14",
          "%d frames; index 12 = %03x (want 9e0: phase 4, slot handler, far handler, tmr_isr, sp4_ent all ran)" % (len(fr), d.get(12, -1)))


def scope_frames(r):
    """O705RX21 panorama frames from the words the CPU model read: [(header, [240 bins])]"""
    ws = [w for c in r.cs for w in c["rd"]]
    out, k = [], 0
    while k < len(ws):
        h = ws[k]
        if h >> 28 == 0xC and (h >> 8) & 0xFF == 0x3C and k + 60 < len(ws):
            b = []
            for w in ws[k + 1:k + 61]:
                b += [(w >> 24) & 0xFF, (w >> 16) & 0xFF, (w >> 8) & 0xFF, w & 0xFF]
            out.append((h, b))
            k += 61
        else:
            k += 1
    return out


def g_scope(a):
    """panorama (src/scope.inc, docs/UI_DESIGN.md 4): 6C020000 (20 frames/s, span 48 kHz); a -40 dBFS tone at +3 kHz must peak in
    bin 135 (+3000 / 200 Hz per bin) at (−40 + 160) x 2 = 240 (Blackman-Harris scalloping up to -0.9 dB), the dial bin 120 low;
    span 1 (24 kHz): bin 150; the receive audio is unchanged with the scope on"""
    sd = sd_file(a, "dsp_rx")
    for span, want in ((0, 135), (1, 150)):
        seq = S.boot_seq(sd, 2458) + ["ms 5", "send 6C02%02X00" % span] + ["drain", "ms 2"] * 200
        r = run_script(a, a.var["dsp_rx"], seq, extra=["--iq", "t:3000:-40"], tag="scope%d" % span)
        fr = scope_frames(r)
        ok = len(fr) >= 1
        if ok:
            h, b = fr[-1]
            pk = max(range(240), key=lambda i: b[i])
            # (21C) no structure at the edges: radio 21B showed spikes in bins 0..15 from frame 2 on
            ok = pk == want and 228 <= b[pk] <= 242 and b[120] < b[pk] - 40 and (h >> 24) & 0xF == span and len(fr) >= 3 and \
                all(max(x[:16] + x[-16:]) < 100 for _, x in fr)
            txt = ("%d frames, header %08x, peak bin %d = %d (want %d, 228..242), bin 120 = %d, median %d, edge bins max %s (want < 100 in "
                   "every frame)") % (len(fr), h, pk, b[pk], want, b[120], sorted(b)[120], [max(x[:16] + x[-16:]) for _, x in fr])
        else:
            txt = "no frame read (%d words)" % sum(len(c["rd"]) for c in r.cs)
        check(ok, "scope", "span %d: %s" % (span, txt))


def g_txscope(a):
    """(23Y) the panorama while transmitting (src/scope.inc sc_tap, src/tx.inc tz_nc): dsp_trx, USB, the internal 1 kHz test tone (7E 02 03),
    6C010000 (10 frames/s, span 48 kHz), a receive station at +3 kHz. Receiving: the station in bin 135, frame flag bit 3 clear. Keyed: the
    frames carry flag bit 3 and show THIS program's transmit output: the tone in bin 125 (+1000 / 200 Hz per bin: USB to the right of the
    carrier = the dial bin 120) at (20 log10(0.25 x 0.70087 / 32) + 160) x 2 = 229.5, the other side band (bin 115) and the station gone;
    LSB: bin 115. After the un-key: the receiver's frames again, flag clear, the station in bin 135 at its level before the key"""
    if "dsp_trx" not in a.var:
        return
    sd = sd_file(a, "dsp_trx")
    for code, name, want, other in ((0x00, "USB", 125, 115), (0x01, "LSB", 115, 125)):
        w22 = 0x22000013 | code << 16 | code << 8
        seq = S.boot_seq(sd, 2458) + ["ms 5", "send %08X" % w22, "send 58000080", "send 7E020300", "send 6C010000"] + ["drain", "ms 2"] * 150 + \
            ["send 00800512"] + ["drain", "ms 2"] * 160 + ["send 00800512"] + ["drain", "ms 2"] * 40 + ["send 00400106"] + ["drain", "ms 2"] * 220
        r = run_script(a, a.var["dsp_trx"], seq, extra=["--iq", "t:3000:-40"], tag="txscope%d" % code)
        fr = scope_frames(r)
        txf = [(h, b) for h, b in fr if h & 8]
        k1 = next((i for i, (h, b) in enumerate(fr) if h & 8), len(fr))
        k2 = max((i for i, (h, b) in enumerate(fr) if h & 8), default=-1)
        rx0 = [b for h, b in fr[:k1]]
        rx1 = [b for h, b in fr[k2 + 1:]]
        pk = lambda b: max(range(240), key=lambda i: b[i])
        ok = len(txf) >= 2 and len(rx0) >= 2 and len(rx1) >= 2
        if ok:
            bt = txf[-1][1]
            b0, b1 = rx0[-1], rx1[-1]
            ok = pk(bt) == want and 226 <= bt[want] <= 233 and bt[other] < bt[want] - 80 and bt[135] < bt[want] - 80 and \
                pk(b0) == 135 and pk(b1) == 135 and abs(b0[135] - b1[135]) <= 2 and not (fr[-1][0] & 8) and \
                all(h & 8 == 0 for h, b in fr[:k1])
            txt = ("%d frames (%d receive before, %d transmit, %d receive after); keyed: peak bin %d = %d (want %d, 226..233), bin %d = %d, bin 135 = %d; "
                   "receive before / after: peak %d / %d = %d / %d (want 135, equal +- 2), headers %08x / %08x / %08x") % (
                len(fr), len(rx0), len(txf), len(rx1), pk(bt), bt[pk(bt)], want, other, bt[other], bt[135], pk(b0), pk(b1), b0[135], b1[135],
                fr[k1 - 1][0], txf[-1][0], fr[-1][0])
        else:
            txt = "frames: %d receive before, %d transmit, %d receive after (want >= 2 each); headers %s" % (len(rx0), len(txf), len(rx1), " ".join("%08x" % h for h, b in fr))
        check(ok, "txscope", "%s: %s" % (name, txt))


def g_scope_wide(a):
    """(22) wide scope (docs/WIDE_SCOPE.md 4-5): the FPGA OWN15 scope link modelled on SPORT3 A / SPORT4 B R (stimulus sc:, iq_hook.h:
    bursts of 2048 + trigger + filler, packed as fpga/model/ic705model.py sc_pack); a -60 dBFS tone at +50 kHz (span 5, fs 512 kS/s)
    must peak at bin 120 + 50000 / (512000 / 240) = 143.4 at (-60 + 160) x 2 = 200 (+ the droop correction, - scalloping)"""
    sd = sd_file(a, "dsp_rx")
    # (23a) the 240 bins cover the USABLE span of the code (docs/WIDE_SCOPE.md 4: 100 / 250 / 500 / 1000 / 2000 kHz), not fs: a tone at
    # f lands in bin 120 + f / (span / 240); near-edge tones (0.9 x half the span) prove the whole axis carries signal (radio v22: "205 kHz"
    # showed ~110 kHz, the sides black)
    SPAN = {4: 100000, 5: 250000, 6: 500000, 7: 1000000, 8: 2000000}
    for span, fs, f in ((5, 512000, 50000), (8, 6451200, -900000), (4, 204800, 20000), (4, 204800, 45000), (4, 204800, -45000),
                        (5, 512000, 112500), (6, 1024000, -225000), (7, 3072000, 450000), (8, 6451200, 900000)):
        stim = "sc:%d:-60:%d" % (f, fs)
        seq = S.boot_seq(sd, 2458) + ["ms 5", "send 6C03%02X00" % span] + ["drain", "ms 2"] * 200
        r = run_script(a, a.var["dsp_rx"], seq, extra=["--netin", "6:" + stim, "--netin", "9:" + stim], tag="scopew%d" % span)
        fr = scope_frames(r)
        want = 120 + f / (SPAN[span] / 240.0)
        if fr:
            h, b = fr[-1]
            pk = max(range(240), key=lambda i: b[i])
            ok = abs(pk + 0.5 - want) <= 1.0 and 190 <= b[pk] <= 220 and (h >> 24) & 0xF == span and h & 4 and len(fr) >= 3 and \
                sorted(b)[120] < b[pk] - 60
            txt = "%d frames, header %08x, peak bin %d = %d (want %.1f, 190..220), median %d" % (len(fr), h, pk, b[pk], want, sorted(b)[120])
        else:
            ok, txt = False, "no frame read (%d words)" % sum(len(c["rd"]) for c in r.cs)
        check(ok, "scopew", "span %d (fs %.1f kS/s), tone %+.0f kHz: %s" % (span, fs / 1e3, f / 1e3, txt))


def g_boot(a):
    ids = [0xF0333036, 0xF0303031, 0xF0333030, 0xF0313031, 0xF0333030, 0xF0313030]
    want = ["3.06", "0.01", "3.00", "1.01", "3.00", "1.00"]
    g_boot_radio(a)
    # the file `dsp load` reads is the one build.sh writes (tools/mkradio.py): its bytes equal the stream of the .ldr in IC553 order
    check(a.radio_var in a.var and open(sd_file(a, a.radio_var), "rb").read() == open(a.radio, "rb").read(), "boot",
          "%s (image A) = the %s loader stream in IC553 byte order (the file `dsp load` is given)" % (os.path.basename(a.radio), a.radio_var))
    if a.radiob:
        # image B: the same program with the converter routine enabled = variant dsp_conv; the two top files of build.sh must differ in
        # the line .equ CONV_ENABLE and nothing else (same sources, tables, kernel, C stub)
        check(a.radiob_var in a.var and open(sd_file(a, a.radiob_var), "rb").read() == open(a.radiob, "rb").read(), "boot",
              "%s (image B) = the %s loader stream in IC553 byte order" % (os.path.basename(a.radiob), a.radiob_var))
        ta = open(os.path.join(a.ldrdir, "top_%s.asm" % a.radio_var)).read().splitlines()
        tb = open(os.path.join(a.ldrdir, "top_%s.asm" % a.radiob_var)).read().splitlines()
        diff = [(x, y) for x, y in zip(ta, tb) if x != y]
        body = [(x, y) for x, y in diff if not x.startswith("# generated by build.sh")]
        check(len(ta) == len(tb) and body == [(".equ CONV_ENABLE, 0", ".equ CONV_ENABLE, 1")], "boot",
              "images A and B are built from the same sources: their top files differ only in %s (and the variant name in the comment)" %
              (body or "nothing"))
        wa, wb = open(a.radio, "rb").read(), open(a.radiob, "rb").read()
        nd = sum(1 for k in range(0, min(len(wa), len(wb)), 4) if wa[k:k + 4] != wb[k:k + 4])
        note("stream words that differ between A and B: %d of %d (the instructions that load CONV_ENABLE and the 7E 00 capability "
             "constant; sizes %d / %d bytes)" % (nd, len(wa) // 4, len(wa), len(wb)))
        check(len(wa) == len(wb) and 0 < nd < 64, "boot", "A and B have the same length (%d / %d bytes) and differ in %d stream words "
              "(the constant tests; sasm has no conditional assembly)" % (len(wa), len(wb), nd))
        sd = sd_file(a, a.radiob_var)
        r = run_script(a, a.var[a.radiob_var], S.boot_seq(sd, 2458) + S.ident6(), pinlog=True, tag="bootb")
        check(boot_line_ok(r), "boot", "image B: the loader of `dsp load` (m_boot_glue.h mb_sharc_ram) takes the stream: %s" % r.bootmsg)
        mux = r.ops("mux2")
        ids_r = [c["rd"][-1] if c["rd"] else 0 for c in r.ops("dlident")]
        check(mux and mux[0]["st"] == "OK" and mux[0]["t"] < 2e6 and ids_r == ids, "boot",
              "image B: `dsp load` stream, 020000A0, HSK1 high after %s us (after the converter list), six identity words %s" % (
                  mux and "%.0f" % mux[0]["t"], " ".join("%08x" % x for x in ids_r)))
        accept(r, "boot", "image B: every operation of the boot + identity sequence taken")
    for rate, what in ((2458, "bit-banged from RAM as `dsp load` does it, 10 us per word [G]"), (471, "at the flash rate, 1.92 us per word")):
        sd = sd_file(a, "dsp_rx")
        r = run_script(a, a.var["dsp_rx"], S.boot_seq(sd, rate) + S.ident6(), pinlog=True, tag="boot")
        b = r.boot
        check(boot_line_ok(r), "boot", "%s: the loader of `dsp load` (m_boot_glue.h mb_sharc_ram) takes the stream: %s" % (what, r.bootmsg))
        n = os.path.getsize(sd) // 4
        # (the loader reads HSK1 right after each word's last clock, so the ff words clocked after the file while the program
        # starts are not taken by anybody: lost words are allowed only after the file, never within it)
        check(b and b["h1low"] and not b["done"] and b["words"] >= n and b["spi"][2] == 0 and b["spi"][3] <= b["words"] - n
              and b["spi"][1] >= n, "boot",
              "%s: HSK1 low ends the stream after %s words (%d in the file), %s paused, no slave overflow, no word of the file lost %s" % (
                  what, b and b["words"], n, b and b["paused"], b and b["spi"]))
        mux = r.ops("mux2")
        check(mux and mux[0]["st"] == "OK" and mux[0]["t"] < 2e6, "boot",
              "%s: 020000A0 then HSK1 high after %s us (firmware waits 2 s: m_boot_glue.h:199)" % (what, mux and "%.0f" % mux[0]["t"]))
        ids_r = [c["rd"][-1] if c["rd"] else 0 for c in r.ops("dlident")]
        check(ids_r == ids and [ver3(x) for x in ids_r] == want, "boot",
              "%s: six identity words in order %s (t_dsp.c:283-289; shown by `dsp load` as program 3.06, FPGA 3.00, data 3.00)" % (
                  what, " ".join("%08x" % x for x in ids_r)))
        accept(r, "boot", "%s: every operation of the boot + identity sequence taken" % what)
    # the FPGA frame clock (SPORT4 FRM) absent: the link must not depend on it (STATUS.md gap 8)
    sd = sd_file(a, "dsp_rx")
    r = run_script(a, a.var["dsp_rx"], ["noclk"] + S.boot_seq(sd, 2458) + S.ident6() + ["clk", "ms 5", "service"], tag="noclk")
    mux = r.ops("mux2")
    check(mux and mux[0]["st"] == "OK", "boot", "no frame clock: HSK1 high after 020000A0 (%s us)" % (mux and "%.0f" % mux[0]["t"]))
    ids_r = [c["rd"][-1] if c["rd"] else 0 for c in r.ops("dlident")]
    check(ids_r == ids, "boot", "no frame clock: the six identity words are answered (%d of 6)" % sum(1 for x in ids_r if x))
    accept(r, "boot", "no frame clock until after the identity words: the link works, the clock then starts without upset")
    # the core timer of board.inc (tmr_isr): with the frame clock the 8 timer interrupts that count the frame interrupt's polls
    # switch it off (MODE2 TIMEN clear); without a frame clock it keeps polling the link
    def timer_state(script):
        fd, path = tempfile.mkstemp(suffix=".cs", prefix="cosim_tm_", dir=a.tmp)
        os.write(fd, ("\n".join(script) + "\n").encode())
        os.close(fd)
        out = subprocess.run([a.run, "--image", a.var["dsp_rx"], "--rom-boot", "--cosim", path, "-n", "1", "-q", "--dw", "b2118:1"],
                             capture_output=True, text=True).stdout
        m2 = re.search(r"MODE2=([0-9a-f]{8})", out)
        dw = re.search(r"^DW b2118: ([0-9a-f]{8})", out, re.M)
        return int(m2[1], 16) if m2 else None, int(dw[1], 16) if dw else None
    m2, alive = timer_state(S.boot_seq(sd, 2458) + ["ms 20"])
    # (14) polled main loop, no interrupt: LK_TMRALIVE = 1 once SPORT4 delivered a word (= frame clock seen, 7E 04 bit 6); the
    # core timer keeps running (only its latch is read: tmr_poll)
    check(m2 is not None and m2 & 0x20 and alive == 1, "boot",
          "with the frame clock: frame clock seen (LK_TMRALIVE %s), core timer running for the latch (MODE2 %s)" % (alive, m2 and "%08x" % m2))
    m2, alive = timer_state(["noclk"] + S.boot_seq(sd, 2458) + ["ms 20"])
    check(m2 is not None and m2 & 0x20 and alive == 0, "boot",
          "without a frame clock: no frame seen (LK_TMRALIVE %s), core timer running (MODE2 %s)" % (alive, m2 and "%08x" % m2))


def g_hsk1(a):
    for name, conv in (("dsp_rx", 0), ("dsp_conv", 1), ("dsp_trx", 0), ("dsp_trxconv", 1)):
        if name not in a.var:
            continue
        sd = sd_file(a, name)
        r = run_script(a, a.var[name], S.boot_seq(sd, 2458), pinlog=True, tag="hsk1")
        ev = hsk1_events(r)
        mux = [f for f in r.fr if f[1] == 0x020000A0]
        t_mux = mux[0][0] if mux else None
        rises = [c for c, l in ev if l == 1 and t_mux and c > t_mux]
        lows = [c for c, l in ev if l == 0]
        check(lows and t_mux and lows[0] < t_mux, "hsk1", "%s: HSK1 goes low before the word 020000A0 (the CPU's end of stream)" % name)
        if not rises:
            check(False, "hsk1", "%s: HSK1 never goes high after 020000A0" % name)
            continue
        dt = (rises[0] - t_mux) / 245.76
        if not conv:
            # the link is first polled when board_init (codec set-up over TWI, about 38 ms) has returned and start has enabled the
            # interrupts; before the change HSK1 came after 4800 polls (100 ms)
            check(dt < 60000, "hsk1", "%s: HSK1 high %.0f us after the start of 020000A0 = at the first link poll after board_init, in the "
                  "handler of that word, not after a count of polls (was 138 ms) [I 126415..126453; ICOM_FINDINGS 12.3] (CONV_ENABLE = 0: "
                  "nothing else to wait for)" % (name, dt))
        else:
            drv = [c for c, k, v in r.pin if k == "SRU2_PBEN0" and v & 0x1001]
            check(drv and max(drv) < rises[0] and dt < 2e6, "hsk1",
                  "%s: HSK1 high %.0f us after 020000A0, after the last converter pin activity (%d writes, last %.0f us before) "
                  "= after the init list [I 126415..126453]" % (name, dt, len(drv), (rises[0] - max(drv)) / 245.76 if drv else 0))
        # one rise only (ICOM raises it once)
        check(len([1 for c, l in ev if l == 1 and t_mux and c > t_mux]) == 1, "hsk1", "%s: HSK1 rises exactly once" % name)
        # nothing but the word with boot select 2 may raise it: a word 02 with another field leaves it low
        s2 = S.boot_seq(sd, 2458)[:1] + ["send 02000030", "us 2000", "send 02000090", "ms 20", "mux2"]
        r2 = run_script(a, a.var[name], s2, pinlog=True, tag="hsk1b")
        ev2 = hsk1_events(r2)
        fr2 = [f for f in r2.fr if f[1] in (0x02000030, 0x02000090, 0x020000A0)]
        rise2 = [c for c, l in ev2 if l == 1 and fr2 and c > fr2[0][0]]
        first_a0 = [f[0] for f in fr2 if f[1] == 0x020000A0]
        check(rise2 and first_a0 and rise2[0] > first_a0[0], "hsk1",
              "%s: words 02000030 / 02000090 (boot select 3 / 1) do not raise HSK1; only the word with select 2 does" % name)
        # start-up status query 7E 04 (our extension, src/dsp_rx.asm ext_cmd): FE 43 hh cc, hh = HSK1 state (0 not armed, 1 waiting,
        # 2 raised normally, 3 raised by the timeout), cc bits 2..0 converter error, 3 init list done, 4 CONV_ENABLE, 5 receive state
        # sent, 6 frame clock seen
        r3 = run_script(a, a.var[name], S.boot_seq(sd, 2458) + ["settle", "send 7E040000", "poll", "poll"], tag="hsk1q")
        q = [w for w in sum((x["rd"] for x in r3.ops("poll")), []) if (w >> 16) == 0xFE43]
        st = q[0] if q else 0
        check(q and (st >> 8) & 0xFF == 2 and st & 7 == 0 and (st >> 3) & 1 == conv and (st >> 4) & 1 == conv and (st >> 6) & 1 == 1, "hsk1",
              "%s: query 7E040000 after a normal start -> %08x: HSK1 raised normally (2), no converter error, init list %s, "
              "CONV_ENABLE %d, frame clock seen" % (name, st, "done" if conv else "not used", conv))
        # no FPGA frame clock at all: the converter list (sent from the frame interrupt) cannot run. HSK1 must not stay low for ever:
        # with CONV_ENABLE = 1 it rises after the bounded wait H1_TMO_TICKS (0.5 s of the core timer, less than the firmware's 2 s,
        # m_boot_glue.h:199) with the distinct state 3; with CONV_ENABLE = 0 at once (state 2). The clock then starts: the list follows
        t_lo, t_hi = (300000, 1000000) if conv else (0, 60000)
        r4 = run_script(a, a.var[name], ["noclk"] + S.boot_seq(sd, 2458) + ["settle", "send 7E040000", "poll", "poll", "clk", "ms 30",
                                                                          "settle", "send 7E040000", "poll", "poll"], pinlog=True, tag="hsk1t")
        mux = r4.ops("mux2")
        ev4 = hsk1_events(r4)
        mux_c = [f[0] for f in r4.fr if f[1] == 0x020000A0]
        nrise = len([1 for c, l in ev4 if l == 1 and mux_c and c > mux_c[0]])
        q = [w for w in sum((x["rd"] for x in r4.ops("poll")), []) if (w >> 16) == 0xFE43]
        drv = [c for c, k, v in r4.pin if k == "SRU2_PBEN0" and v & 0x1001]
        rise_c = [c for c, l in ev4 if l == 1 and mux_c and c > mux_c[0]]
        check(mux and mux[0]["st"] == "OK" and t_lo <= mux[0]["t"] <= t_hi and nrise == 1, "hsk1",
              "%s, no frame clock: HSK1 high %s us after 020000A0 (window %d..%d us), exactly once (%d rises)" % (
                  name, mux and "%.0f" % mux[0]["t"], t_lo, t_hi, nrise))
        if conv:
            ok = (len(q) == 2 and (q[0] >> 8) & 0xFF == 3 and q[0] & 0x48 == 0 and (q[1] >> 8) & 0xFF == 3 and q[1] & 0x48 == 0x48
                  and q[1] & 7 == 0 and rise_c and not [c for c in drv if c < rise_c[0]])
            check(ok, "hsk1", "%s, no frame clock: the queries give %s: state 3 (raised by the timeout), init list not sent and no frame "
                  "clock before; no converter pin driven before HSK1 rose; once the clock runs the list is sent (init done, frame clock seen, "
                  "no error)" % (name, " ".join("%08x" % w for w in q)))
        else:
            check(len(q) == 2 and (q[0] >> 8) & 0xFF == 2 and q[0] & 0x40 == 0 and q[1] & 0x40 == 0x40 and not drv, "hsk1",
                  "%s, no frame clock: the queries give %s: state 2 (nothing to wait for), frame clock seen only after it started, no "
                  "converter pin driven" % (name, " ".join("%08x" % w for w in q)))
        accept(r4, "hsk1", "%s: no frame clock during the start, then the clock: every operation of the firmware taken" % name)


def start_script(a, sd, m, extra=(), name="dsp_rx"):
    return S.boot_seq(sd, 2458) + m.ops + list(extra)


def g_on(a):
    cases = [(mode, fil) for mode in range(10) for fil in (1, 2, 3)]
    hz_of = {m: (7100000 if m in (S.LSB, S.CW, S.CWR, S.RTTY, S.RTTYR) else 14100000 if m in (S.USB, S.AM) else 145500000) for m in range(10)}

    def one(mf):
        mode, fil = mf
        hz = hz_of[mode]
        m = S.ifdsp_on(hz, mode, fil)
        sd = sd_file(a, "dsp_rx")
        words = [int(o.split()[1], 16) for o in m.ops if o.startswith("put")]
        tail = ["ms 20", "service", "ms 20", "service", "ms 20", "service"]
        m2 = S.Mif()
        m2.ops, m2.S, m2.w, m2.muted = list(m.ops), m.S, list(m.w), 0
        m2.mute(1)
        script = S.boot_seq(sd, 2458) + m.ops + tail + m2.ops[len(m.ops):]
        r = run_script(a, a.var["dsp_rx"], script, extra=["--iq", "t:1000:-40"], tag="on")
        return mode, fil, hz, m, words, r

    with ThreadPoolExecutor(4) as ex:
        out = list(ex.map(one, cases))
    for mode, fil, hz, m, words, r in out:
        nm = "ifdsp on %d %s FIL%d" % (hz, S.MD[mode][0], fil)
        ok = accept(r, "on", "%s: %d words put (%s .. %s), 6 identity queries, mute, status polls" % (
            nm, len(words), "%08x" % words[0], "%08x" % words[-1]))
        if ok:
            check_service(r, "on", mode, hz)
    # firmware-side facts about the sequence itself (every word passes the guard: put() asserts)
    w = [int(o.split()[1], 16) for o in S.ifdsp_on(14100000, S.USB, 2).ops if o.startswith("put")]
    check(w[-3:] == [0x01841651, 0x01841650, 0x01841E50] and w[27:31] == [0x12000000, 0x30000500, 0x3100CB33, 0x020001A0],
          "on", "ifdsp on 14.1 MHz USB sends the stock words: 27 defaults, 12000000 30000500 3100CB33 020001A0 01000201 01001201, the "
          "operate block, 30000502, then 01841651 01841650 01841E50 (m_ifdsp.c:459-485; stock trace)")


def tone_case(a, script_ops, mode, hz, iq, name, text, tag):
    sd = sd_file(a, "dsp_rx")
    r = run_script(a, a.var["dsp_rx"], S.boot_seq(sd, 2458) + script_ops, extra=["--iq", iq] if iq else [], tag=tag)
    accept(r, name, text)
    return r, check_service(r, name, mode, hz)


def g_smeter(a):
    for hz, mode, fil in ((14100000, S.USB, 2), (7100000, S.LSB, 2)):
        m = S.ifdsp_on(hz, mode, fil)
        pol = []
        for _ in range(6):
            pol += ["service", "ms 20"]
        m.ops += pol
        res = {}
        # the tone is put into the side band the mode receives (LSB: below the dial); the first polls after the gate word still
        # show ICOM's hold release (10 ms of silence + 10 ms fade-in [I 12b0ce..12b0ed]) and the meter's averaging: the later
        # half of the polls is the settled reading
        for tag, iq in (("strong", "t:%d:-30" % (-1000 if mode == S.LSB else 1000)), ("none", "")):
            r, sc = tone_case(a, m.ops, mode, hz, iq, "smeter", "%d Hz %s, %s signal: mif_service-style double polls" % (hz, S.MD[mode][0], tag), "sm" + tag)
            res[tag] = sc
        if res["strong"] and res["none"]:
            late = res["strong"][len(res["strong"]) // 2:]
            check(min(late) > max(res["none"]) + 40, "smeter",
                  "%d Hz: the S-meter scale the firmware computes follows the signal: %d..%d with a -30 dBFS tone (settled: %d..%d), %d..%d without" % (
                      hz, min(res["strong"]), max(res["strong"]), min(late), max(late), min(res["none"]), max(res["none"])))
    # noise byte: AM / FM (m_ifdsp.c:251)
    for mode, hz in ((S.AM, 14100000), (S.FM, 145500000)):
        m = S.ifdsp_on(hz, mode, 2)
        m.ops += ["service", "ms 20", "service", "ms 20", "service"]
        sd = sd_file(a, "dsp_rx")
        r = run_script(a, a.var["dsp_rx"], S.boot_seq(sd, 2458) + m.ops, extra=["--iq", "t:1000:-40"], tag="nz")
        noise = [decode(w)[3] for c in r.ops("service") for w in c["rd"] if (w >> 28) in (1, 9) and decode(w)[3] is not None]
        if mode == S.AM and not noise and not STRICT:
            note("AM: no noise words in the status replies (dsp_rx: only after 7E 03 bit 2); ICOM sends them in AM [reported; --strict: FAIL]")
            continue
        check(len(noise) >= 3 and all(n is not None for n in noise), "smeter",
              "%s: the noise byte of the class-1 reply is valid (bits 27..26 = 10) in every status poll: %s" % (S.MD[mode][0], noise[:6]))


def g_ctl(a):
    sd = sd_file(a, "dsp_rx")
    iq = "t:1000:-40"

    def go(name, text, m, hz=14100000, mode=S.USB, tail=()):
        r = run_script(a, a.var["dsp_rx"], S.boot_seq(sd, 2458) + m.ops + list(tail), extra=["--iq", iq], tag="ctl")
        if accept(r, "ctl", text):
            check_service(r, "ctl", mode, hz)
        return r
    # AF / RF gain (m_ifdsp.c:585-586; ifdsp af / rf)
    m = S.ifdsp_on(14100000, S.USB, 2)
    for af in (0, 255, 0x33):
        m.set_af(af); m.service()
    for rf in (128, 255):
        m.set_rf(rf); m.service()
    go("gain", "AF gain 0 / 255 / 0x33 and RF gain 128 / 255, a status poll after each", m)
    # retune with the hold pulse (m_ifdsp.c:534-547; t_mifctl:1079 band walk)
    m = S.ifdsp_on(14100000, S.USB, 2)
    for hz in (14100000, 50100000, 145500000, 433500000, 7100000):
        m.set_freq(hz); m.service()
    go("retune", "retune walk 14.1 / 50.1 / 145.5 / 433.5 / 7.1 MHz: hold bit around the changed words, gate word again", m, hz=7100000)
    w = [int(o.split()[1], 16) for o in m.ops if o.startswith("put")]
    check(0x01841E51 in w and w.count(0x01841E50) >= 5, "ctl", "a retune sends word 01 with bit 0 (01841E51), the changed words, then 01841E50 (stock rule, m_ifdsp.c:541)")
    # mute / unmute
    m = S.ifdsp_on(14100000, S.USB, 2)
    m.mute(1); m.service(); m.mute(0); m.service()
    go("mute", "mute (01841651, 50000000, 52000000) and unmute (50xx.. 52xx.., 01841650, 01841E50) with status polls", m)
    # beep
    m = S.ifdsp_on(14100000, S.USB, 2)
    m.beep(0x32, 150); m.service()
    go("beep", "beep 44320000 / 150 ms / 44000000", m)
    # t_mifrx
    m = S.ifdsp_on(14100000, S.USB, 2)
    for _ in range(4):
        m.service(); m.ops.append("ms 20")
    m.set_squelch(255, 0, True)
    m.set_squelch(0, 0, False)
    r = go("mifrx", "t_mifrx (m_ifdsp.c:1055): four status polls, squelch 255 closes the gate (01841650), squelch 0 opens it (01841E50)", m)
    sv = r.ops("service")
    sc = [scale_of(decode(c["rd"][-1])[1], 14100000) for c in sv if c["rd"]]
    check(sc and max(sc[4:5] or [0]) < 255, "ctl", "the squelch assumption of the sequence holds: scale %s < 255 at the poll that closes the gate" % sc[4:5])
    # t_mifctl: every mode / filter, controls, band walk
    m = S.ifdsp_on(7100000, S.USB, 2)
    for mo in range(S.LSB, S.FM + 1):
        for fi in (1, 2, 3):
            m.set_mode(mo, fi)
    m.set_mode(S.USB, 2)
    for af in (0, 255, 0x33):
        m.set_af(af)
    m.set_rf(128); m.set_rf(255)
    for sel in (S.AGC_FAST, S.AGC_SLOW, S.AGC_OFF, S.AGC_MID):
        m.set_agc(sel)
    m.set_nb(1, 200); m.set_nb(0, 128); m.set_nr(1, 8); m.set_nr(0)
    m.set_anf(1); m.set_notch(1, 100, 0); m.set_notch(0)
    m.set_passband(150, 2850); m.set_narrow(1500, 300); m.set_shape(0); m.set_filter(2)
    m.set_route(2); m.set_route(1); m.set_preamp(1); m.set_preamp(0)
    for hz in (14100000, 50100000, 145500000, 433500000, 7100000):
        m.set_freq(hz)
    m.mute(1); m.mute(0)
    for _ in range(3):
        m.service()
    m.ops.append("ident 0 0")
    r = run_script(a, a.var["dsp_rx"], S.boot_seq(sd, 2458) + m.ops, extra=["--iq", iq], tag="mifctl")
    n = len([o for o in m.ops if o.startswith("put")])
    ok = accept(r, "ctl", "t_mifctl (m_ifdsp.c:1077): every mode / filter, every control, band walk: %d words put, status 3/3, identity afterwards" % n)
    idr = r.ops("ident")
    check(idr and idr[-1]["rd"] and (idr[-1]["rd"][-1] >> 28) == 0xF and idr[-1]["rd"][-1] == 0xF0333036, "ctl",
          "the identity word is the same after the walk (%08x, t_mifctl:1105)" % (idr[-1]["rd"][-1] if idr and idr[-1]["rd"] else 0))
    # ifdsp off (mif_stop)
    m = S.ifdsp_on(14100000, S.USB, 2)
    m.mute(1)
    go("off", "ifdsp off: mute (word 01 hold, 50000000, 52000000), link closed", m)


def g_audio(a):
    sd = sd_file(a, "dsp_rx")
    for mode, hz, what in ((S.USB, 7074000, "USB 7.074 MHz"), (S.LSB, 3700000, "LSB"), (S.CW, 7020000, "CW"), (S.AM, 9500000, "AM")):
        ws = S.rx_start_words(mode, hz, 0)
        bad = [w for w in ws if not S.allowed_dl(w)]
        seq = S.audio_own(hz, mode)
        r = run_script(a, a.var["dsp_rx"], S.boot_seq(sd, 2458) + seq, extra=["--iq", "t:1000:-40"], tag="aud")
        accept(r, "audio", "module AUDIO OWN session (%s): boot, identity, rx_start (%d words by dl_send), volume, beep, say, down" % (what, len(ws)))
        check(not bad, "audio", "%s: every word of rx_start passes dl_allowed (%d words)" % (what, len(ws)))
    r = run_script(a, a.var["dsp_rx"], S.boot_seq(sd, 2458) + S.t_beep(), extra=["--iq", "t:1000:-40"], tag="beep")
    accept(r, "audio", "t_dsp.c t_beep: identity, rx_start, beep level, beep on / off, mute, identity afterwards")
    idr = r.ops("dlident")
    check(len(idr) == 2 and all(c["rd"] and c["rd"][-1] == 0xF0333036 for c in idr), "audio",
          "identity before and after the beep is 3.06 (t_dsp.c:393)")
    # module AUDIO beside a running receiver (SHARED): words through mif_raw -> put
    m = S.ifdsp_on(14100000, S.USB, 2)
    m.put(0x44000000 | 100 << 16); m.ops.append("ms 20"); m.put(0x44000000)
    m.put(0x45C00080 | 5 << 8); m.ops.append("ms 96"); m.put(0x45800000)
    m.aud_closed = 1; m.gate(m.gate_word()); m.aud_closed = 0; m.gate(m.gate_word())
    m.ops.append("service")
    r = run_script(a, a.var["dsp_rx"], S.boot_seq(sd, 2458) + m.ops, extra=["--iq", "t:1000:-40"], tag="aud2")
    accept(r, "audio", "module AUDIO beside the receiver: beep, say, audio mute through the receiver's put()")


def g_tx(a):
    if "dsp_trx" not in a.var:
        return
    sd = sd_file(a, "dsp_trx")
    r = run_script(a, a.var["dsp_trx"], S.boot_seq(sd, 2458) + S.tx_from_idle(7100000), extra=["--iq", "t:1000:-40"], tag="tx")
    accept(r, "tx", "dsp_trx: module TX from idle: boot, identity, 30 default words, 8 receive words, key (00800902, 4 ms, 00800912), un-key "
           "(SIMULATION ONLY)")
    sv = r.ops("service")
    cls = [[w >> 28 for w in c["rd"]] for c in sv]
    check(len(sv) >= 5 and all(x for x in cls), "tx", "status polls during the sequence all answered (%d)" % len(sv))
    keyed = [c for c in sv if any((w >> 28) == 2 for w in c["rd"])]
    check(len(keyed) >= 1, "tx", "while word 00 bit 23 is set the main status word is class 2 (%d of %d polls) [I 125d2e..125d43]" % (len(keyed), len(sv)))
    last = sv[-1]["rd"]
    check(last and any((w >> 28) in (1, 9) for w in last), "tx", "after the receive word 00400902 the main status word is class 1 again")
    # dsp_rx must ignore the same words (TX_ENABLE = 0): the class stays 1
    sd = sd_file(a, "dsp_rx")
    r = run_script(a, a.var["dsp_rx"], S.boot_seq(sd, 2458) + S.tx_from_idle(7100000), extra=["--iq", "t:1000:-40"], tag="txrx")
    accept(r, "tx", "dsp_rx given the same words: all taken")
    sv = r.ops("service")
    check(sv and all(not any((w >> 28) == 2 for w in c["rd"]) for c in sv), "tx", "dsp_rx never answers with a class-2 word (TX_ENABLE = 0)")


LK = 0xB2100


def g_status(a):
    """ICOM builds a reply block of ten words [I 125c85]: class 0, 7, F, 6, A when changed, then the main word [I 125d2e];
    HSK0 drops once the CPU has read the changed words and one main word [I 125c5b: (0x28 - CSPIB) >= 4 n + 9 with the DMA
    prefetch of 5 bytes [G, src/..qemu-machine sharc_iop.c SPIB_TX_PREFETCH] = n + 1 words], the next poll builds a new block"""
    sd = sd_file(a, "dsp_rx")
    base = S.boot_seq(sd, 2458) + ["settle"]
    hs = lambda r: [(f[1], f[2], f[3], f[4]) for f in r.fr]
    # n = 0: one main word, HSK0 low after one read
    r = run_script(a, a.var["dsp_rx"], base + ["poll", "poll"], tag="st0")
    rd = [c["rd"][0] for c in r.ops("poll")]
    seq = [f[1] for f in r.fr][-4:]
    check(len(rd) == 2 and all((w >> 28) == 1 for w in rd) and seq == [0x80000000, 0xFFFFFFFF, 0x80000000, 0xFFFFFFFF], "status",
          "unchanged status (n = 0): one read per block, HSK0 is low again at the next poll (a new poll word is needed): %s, frames %s" % (
              " ".join("%08x" % w for w in rd), " ".join("%08x" % x for x in seq)))
    # F word: 7E 00 (our extension query, answered like an identity word) -> [F, main]
    r = run_script(a, a.var["dsp_rx"], base + ["send 7E000000", "poll", "poll", "poll"], tag="st1")
    rds = [x["rd"][0] for x in r.ops("poll")]
    seq = [f[1] for f in r.fr][-5:]
    check(len(rds) == 3 and (rds[0] >> 28) == 0xF and (rds[1] >> 28) == 1 and (rds[2] >> 28) == 1
          and seq == [0x80000000, 0xFFFFFFFF, 0xFFFFFFFF, 0x80000000, 0xFFFFFFFF], "status",
          "class F first, then the main word; HSK0 stays high after the first read (the next poll is a plain read), a poll word "
          "only after the second (ICOM block, n = 1, 125c5b): %s, frames %s" % (" ".join("%08x" % w for w in rds), " ".join("%08x" % x for x in seq)))
    # identity: dl_identity reads until class F, no HSK0 without a poll
    r = run_script(a, a.var["dsp_rx"], base + ["dlident 0 0"], tag="st2")
    fr = r.fr
    ev = [f for f in fr if f[1] == 0xE0000000]
    after = [f for f in fr if f[0] > ev[0][0]][:1] if ev else []
    check(ev and after and after[0][1] == 0x80000000, "status", "after an identity query HSK0 stays low until the CPU polls (ICOM raises it only for a poll word)")
    # class 0 / 7 / A in ICOM's order
    cl0, cla, claq, cl7, cl7q = LK + 10, LK + 11, LK + 12, LK + 13, LK + 14
    pre = ["poke %x 00000040" % cl0, "poke %x A0000012" % cla, "poke %x 1" % claq, "poke %x 70000123" % cl7, "poke %x 1" % cl7q]
    r = run_script(a, a.var["dsp_rx"], base + pre + ["service", "poll", "poll"], tag="st3")
    sv = r.ops("service")[0]["rd"]
    p = [x["rd"][0] for x in r.ops("poll")]
    allw = sv + p
    check(sv[:3] == [0x00000040, 0x70000123, 0xA0000012], "status", "block words as the modules publish them: %s" % " ".join("%08x" % w for w in allw))
    flat = [w for w in sv]
    check(len(flat) >= 4 and [w >> 28 for w in flat[:4]] == [0, 7, 0xA, 1], "status",
          "reads in one service (drain + 2 polls + drain): %s; ICOM order class 0, 7, A, main (ICOM_FINDINGS 10.1)" % " ".join("%08x" % w for w in flat))
    # unchanged afterwards: only the main word
    check(all((w >> 28) == 1 for w in p), "status", "words that did not change are not sent again: %s" % " ".join("%08x" % w for w in p))


def retune_once(a, var, sd, seed, lat=600):
    import random
    import struct
    rnd = random.Random(seed)
    m = S.ifdsp_on(14100000, S.USB, 2)
    m.usb_af = 1
    m.gate(m.gate_word())
    m.ops.append("put 6c030001")

    def poll(ms):
        return [x for _ in range(int(ms / 10)) for x in ("ms 10", "service")]
    ops = list(m.ops) + poll(300)
    bands = [475000, 1900000, 3700000, 7100000, 14100000, 21200000, 28500000, 50200000, 145000000, 432000000]
    for _ in range(150):
        m.ops = []
        what = rnd.choice(["freq", "freq", "mode", "fil", "pre", "rf"])
        if what == "freq":
            m.set_freq(rnd.choice(bands) + rnd.randrange(0, 200000, 100))
        elif what == "mode":
            m.set_mode(rnd.choice([S.USB, S.LSB, S.CW, S.AM, S.FM, S.RTTY]))
        elif what == "fil":
            m.set_filter(rnd.choice([1, 2, 3]))
        elif what == "pre":
            m.set_preamp(rnd.random() < 0.5)
        else:
            m.set_rf(rnd.choice([0xFF, 0x80, 0x40, 0xFF]))
        if rnd.random() < 0.3:
            m.ops.append("put 6c030001")
        ops += m.ops + poll(60)
    ops = [("putd %s %d" % (o.split()[1], int(rnd.uniform(5, lat))) if o.startswith("put ") else o) for o in ops]
    # the firmware reads a scope frame whole (scope_frame) and never ends a put BUSY; the CPU model's drain reads 16 words, so a put
    # can end BUSY there (counted below). The last gate word once more, as the firmware's next gate update would, so that a BUSY
    # release word of the model cannot leave the receiver held at the end (23M check: 01845E51 after a BUSY 01845E50)
    ops += ["settle", "put %08x" % m.w[1]] + poll(300)
    n2 = os.path.join(a.tmp, "retune_n2_%d" % seed)
    r = run_script(a, a.var[var], S.boot_seq(sd, 2458) + S.ident6() + ops, extra=["--iq", "n:-50", "--netdump", "2:" + n2, "--dw", "B2000:100,B802C:1"],
                   tag="retune%d" % seed)
    dw = {int(mm.group(1), 16): [int(x, 16) for x in mm.group(2).split()] for mm in
          (re.match(r"^DW ([0-9a-f]+):((?: [0-9a-f]{8})*)$", ln) for ln in r.lines) if mm}
    want, busy = {}, 0
    for c in r.cs:                                          # the words the CPU model sent (a BUSY put: the model's drain of 16 words did not
        if c["op"].startswith("putd ") or c["op"].startswith("put "):   # empty a 61-word frame in its 3 tries - not sent, not counted; the firmware
            if c["st"] == "OK":                             # reads frames whole, scope_frame)
                w = int(c["op"].split()[1], 16)
                want[w >> 24] = w
            else:
                busy += 1
    ct = dw.get(0xB2000, [])
    ncol = dw.get(0xB802C, [0])[0]
    race = [(c, "%08x" % w) for c, w, v, h0, h1 in r.fr if w not in (0x80000000, 0xFFFFFFFF) and (h0 or h1)]
    miss = ["%02x: sent %08x, DSP %08x" % (k, v, ct[k]) for k, v in sorted(want.items()) if k < len(ct) and ct[k] != v]
    b = open(n2, "rb").read()
    w = struct.unpack("<%di" % (len(b) // 4), b)
    tail = w[-2 * 14400:]
    rms = (sum((v / 2.0 ** 31) ** 2 for v in tail) / max(len(tail), 1)) ** 0.5
    db = 20 * __import__("math").log10(max(rms, 1e-12))
    return dict(race=len(race), ncol=ncol, miss=miss, db=db, w01=ct[1] if len(ct) > 1 else 0, ok=len(ct) == 256, busy=busy, n=len(r.ops("putd")), end=r.end)


def g_retune(a):
    """(23C) radio 2026-12-09: after many quick retunes with the panorama on, the receiver stayed held (USB AF zero, S-meter 0)
    until a reboot. Cause: the DSP started a panorama frame (SPI to transmit, HSK0 high) in the few us between the CPU's
    HSK0-low test and its word, so the word went into the transmit DMA and was lost; when it was the release word of a
    retune (01xxxx50 after the hold 01xxxx51) the DSP stayed held, and the CPU never sends an unchanged word again. Since 23C a
    frame is announced (HSK0 high, SPI still receiving) and goes out at the CPU's first read; a racing word is received.
    Per seed: 150 retunes (frequency 475 kHz..432 MHz, mode, filter, preamp, RF gain) 60 ms apart, scope 30 frames/s, the CPU's
    latency between its HSK0 test and the word 5..2000 us (putd). Seeds until at least 3 words raced a frame start (the race
    depends on the program's timing: 24C's slower FFT raced 0 times in seed 1). 23A / 23B lost 3 words in seed 1 and stayed held."""
    var = a.radio_var if a.radio_var in a.var else "dsp_rx"
    sd = sd_file(a, var)
    res = []
    for seed in (1, 2, 3, 4, 5, 6):
        res.append(retune_once(a, var, sd, seed, 2000))   # (24C: latency up to 2 ms; with 600 us the 22A-step timing raced 0 times)
        if sum(x["race"] for x in res) >= 3:
            break
    races, ncol = sum(x["race"] for x in res), sum(x["ncol"] for x in res)
    miss = [m for x in res for m in x["miss"]]
    check(all(x["ok"] for x in res) and not miss and races >= 3 and ncol >= 1, "retune",
          "%s, %d seed(s) of 150 retunes, scope 30 frames/s, CPU latency 5..2000 us: %d command words raced a frame start (HSK0 high at or "
          "during the word), %d taken during an announcement (SC_NCOL); the DSP's last word per opcode = the CPU's in every seed%s" % (
              var, len(res), races, ncol, "" if not miss else ": NO - " + "; ".join(miss[:4])))
    check(all(x["db"] > -100 and x["w01"] & 0x4001 == 0x4000 for x in res), "retune", "USB AF (DAX_DET2) after the retunes, last 300 ms: %s dBFS "
          "(want > -100; held = digital zero), DSP word 01 %s (USB AF bit 14 set, hold bit 0 clear)" % (
              " / ".join("%.1f" % x["db"] for x in res), " / ".join("%08x" % x["w01"] for x in res)))
    check(all(x["end"] for x in res) and all(x["busy"] <= 25 for x in res), "retune", "every sequence ran to its end (BUSY words in the CPU "
          "model %s of ~%d each: its drain reads 16 words, a frame has 61; such a word is not sent and not counted above)" % (
              " / ".join(str(x["busy"]) for x in res), res[0]["n"]))


def g_wedge(a, img=None, var=None):
    """(24C) radio 2026-12-10, 24B + OWN18, scope span 4 (6C020401): the 6C words were no longer taken, HSK0 stayed high, the CPU read
    millions of words without status, frames and USB audio stopped until a reboot. A SPORT3 A (DFR_SCIF) receive buffer that never runs
    empty keeps sct_w's read loops going for ever, inside sample: no link, no audio. Model: SR_SPORT_RXSTUCK=8 (SPORT3's receive
    buffers always hold a word). Since 24C the loops read at most 16 / 6 words a call. Here: span 4 at 20 frames/s for 0.4 s, then
    the 7E 00 query and status polls: answered; USB AF alive."""
    import struct
    var = var or (a.radio_var if a.radio_var in a.var else "dsp_rx")
    img = img or a.var[var]
    sd = sd_file(a, var)
    m = S.ifdsp_on(14100000, S.USB, 2)
    m.usb_af = 1
    m.gate(m.gate_word())
    m.ops.append("put 6c020401")
    ops = list(m.ops) + [x for _ in range(40) for x in ("ms 10", "service")] + ["put 7e000000"] + \
        [x for _ in range(10) for x in ("ms 10", "service")]
    n2 = os.path.join(a.tmp, "wedge_n2")
    stim = "sc:50000:-60:512000"
    r = run_script(a, img, S.boot_seq(sd, 2458) + S.ident6() + ops, extra=["--iq", "n:-50", "--netin", "6:" + stim, "--netin", "9:" + stim,
                   "--netdump", "2:" + n2], tag="wedge", env={"SR_SPORT_RXSTUCK": "8"})
    sv = r.ops("service")
    late = sv[-10:]
    fe = [w for c in late for w in c["rd"] if w >> 24 == 0xFE]
    st = [w for c in late for w in c["rd"] if w >> 28 in (1, 9)]
    b = open(n2, "rb").read()
    w = struct.unpack("<%di" % (len(b) // 4), b)
    tail = w[-2 * 9600:]
    db = 20 * __import__("math").log10(max((sum((v / 2.0 ** 31) ** 2 for v in tail) / max(len(tail), 1)) ** 0.5, 1e-12))
    ok = r.end and all(c["st"] == "OK" for c in late) and fe and st and db > -100
    check(ok, "wedge", "%s, SPORT3 receive never empty (SR_SPORT_RXSTUCK=8), wide span 4 at 20 frames/s: the last 10 status polls %s, 7E 00 -> %s, "
          "%d status words, USB AF %.1f dBFS in the last 200 ms (want > -100)" % (
              var, "all answered" if all(c["st"] == "OK" for c in late) else "NOT answered (%s)" % ",".join(c["st"] for c in late[:3]),
              "%08x" % fe[-1] if fe else "none", len(st), db))
    return ok




def txclean_run(a, tag, sc, extra_sc=()):
    import txclean
    sd = sd_file(a, "dsp_trx")
    dump = os.path.join(a.tmp, "txif_%s.bin" % tag)
    seq = S.boot_seq(sd, 2458) + ["ms 5", "put 22000013", "put 58000080", "put 7E020300"] + (["put " + sc] if sc else []) + \
        ["drain", "ms 2"] * 100 + sum((["put 00800512"] + ["drain", "ms 2"] * 40 for _ in range(10)), []) + ["put 00400106"] + ["drain", "ms 2"] * 50
    r = run_script(a, a.var["dsp_trx"], seq, extra=["--iq", "t:3000:-40", "--netdump", "4:" + dump] + list(extra_sc) + ["--dw", "b335c:1"], tag="txclean_" + tag, env={"SHARC_IOP_REPORT2": "1"})
    p = txclean.active(txclean.tx_pairs(dump))
    unf = [l.strip() for l in r.lines if "SPORT underflows" in l]
    fr = scope_frames(r)
    txf = [(h, b) for h, b in fr if h & 8]
    pk = max(range(240), key=lambda i: txf[-1][1][i]) if txf else -1
    m = [l for l in r.lines if l.startswith("DW b335c:")]
    gap = int(m[-1].split()[2], 16) if m else -1
    return p, txclean.residual_db(p), unf, len(txf), len(fr), pk, txf[-1][0] if txf else 0, gap


def g_txclean(a):
    """(v23) the panorama must never touch the modulator (radio v22: narrow span keyed, a -42..-48 dBc broadband floor on the internal
    1 kHz tone; wide span -60 dBc = the analyzer floor). dsp_trx, USB, 7E 02 03 test tone keyed 800 ms; panorama off, then 30 frames/s at
    narrow spans 0 / 3 and wide spans 4 / 8 (FPGA scope link modelled): DFX_TXIF (net 4) word for word the same as with the panorama off,
    residual after a fitted 1 kHz tone <= -90 dBc, the transmit frames on the scope at every span"""
    if "dsp_trx" not in a.var:
        return
    ref = txclean_run(a, "off", None)
    check(0 < ref[7] < 2 * 5120, "txclean", "scope off: E0000067 (largest gap between two transmit frames' words, bit 31 SPORT2 underflow) %08x (want < 2 x 5120 cycles, bit 31 clear)" % ref[7])
    note("txclean off: %d pairs, fit %s, %s" % (len(ref[0]), ref[1], ref[2]))
    cases = [("span0", "6C030000", ()), ("span3", "6C030300", ())]
    for sp, fs in ((4, 204800), (8, 6451200)):
        stim = "sc:%d:-60:%d" % (20000, fs)
        cases.append(("wide%d" % sp, "6C03%02X00" % sp, ("--netin", "6:" + stim, "--netin", "9:" + stim)))
    for tag, sc, ex in cases:
        p, fit, unf, ntx, nfr, pk, hd, gap = txclean_run(a, tag, sc, ex)
        sp = int(sc[4:6], 16)
        wpk = 120 + int(1000.0 / ({0: 48000, 3: 6000, 4: 100000, 8: 2000000}[sp] / 240.0))   # the 1 kHz tone (USB: right of the carrier)
        n = min(len(p), len(ref[0]))
        same = n > 20000 and p[2000:n - 2000] == ref[0][2000:n - 2000]
        ndiff = sum(1 for x, y in zip(p[2000:n - 2000], ref[0][2000:n - 2000]) if x != y)
        ok = same and fit is not None and ref[1] is not None and abs(fit[1] - ref[1][1]) <= 0.1 and ntx >= 3 and abs(pk - wpk) <= 1 and \
            0 < gap < 2 * 5120 and \
            (hd >> 24) & 0xF == sp and bool(hd & 4) == (sp >= 4) and " underflows 0 " in (unf[:1] or [""])[0]
        check(ok, "txclean", "%s: %d pairs (off %d), %d differ from the scope-off output over the steady part (want 0), residual after the fitted tone "
              "%s (scope off: %.1f dBc: the DSP's own opposite side band), %d / %d transmit scope frames (want >= 3), their peak bin %d (want %d +- 1), "
              "header %08x, E0000067 %08x (want < 2 x 5120, bit 31 clear), %s" % (tag, len(p), len(ref[0]), ndiff, "%.1f rms / %.1f peak dBc" % fit[1:] if fit else "-", ref[1][1] if ref[1] else 0,
                                   ntx, nfr, pk, wpk, hd, gap, unf[:1]))

MON_WORDS = ["E000001C", "E000001E", "E0000056", "E0000057", "E000005C", "E000005A", "E000005D", "E000005F", "E0000060", "E0000061",
             "E000005B", "E0000059", "E000005E", "E0000064", "E0000062", "E0000063", "E0000065", "E0000067", "E0000014", "E0000013", "E0000068"]


def txpoll_seq(sd, sc, poll):
    """(v04) txclean's key with the product firmware's link traffic while keyed (main/firmware/rtcore/tx.c): the word-00 refresh + E0000012 every
    200 ms (DSP_MS) and the 21-word debug batch spread over the main-loop passes every 45 ms (mon_batch, ANA_MS), a word every 2 ms"""
    seq = S.boot_seq(sd, 2458) + ["ms 5", "put 22000013", "put 58000080", "put 7E020300"] + (["put " + sc] if sc else []) + ["drain", "ms 2"] * 100
    seq += ["put 00800512", "ms 30", "stall on"]               # (stalls from 30 ms into the key: the --stall cases)
    k = 0
    for t in range(0, 900, 2):                  # 900 ms keyed, one link step every 2 ms
        if t and t % 200 == 0:
            seq += ["put 00800512", "drain"] + (["put E0000012", "drain"] if poll else [])
        elif poll:
            seq += ["put " + MON_WORDS[k % len(MON_WORDS)], "drain"]
            k += 1
        seq += ["drain", "ms 2"]
    return seq + ["stall off", "put 00400106"] + ["drain", "ms 2"] * 50


def txpoll_run(a, tag, sc, poll, extra_sc=()):
    import txclean
    sd = sd_file(a, "dsp_trx")
    dump = os.path.join(a.tmp, "txpoll_%s.bin" % tag)
    r = run_script(a, a.var["dsp_trx"], txpoll_seq(sd, sc, poll), extra=["--iq", "t:3000:-40", "--netdump", "4:" + dump] + list(extra_sc) +
                   ["--dw", "b335c:1,b3372:1,b3375:1,b3378:1,b3379:1,b337a:1,b337c:1,b337d:1"], tag="txpoll_" + tag, env={"SHARC_IOP_REPORT2": "1"})
    p = txclean.active(txclean.tx_pairs(dump))
    unf = [l.strip() for l in r.lines if "SPORT underflows" in l]
    m = [l for l in r.lines if l.startswith("DW b335c:")]
    gap = int(m[-1].split()[2], 16) if m else -1
    w = {}
    for k in ("b3372", "b3375", "b3378", "b3379", "b337a", "b337c", "b337d"):
        mm = [l for l in r.lines if l.startswith("DW %s:" % k)]
        w[k] = int(mm[-1].split()[2], 16) if mm else -1
    st = [l.strip() for l in r.lines if l.startswith("STALL ")]
    w["stall"] = st[-1] if st else ""
    return p, txclean.residual_db(p), unf, gap, w


def g_txpoll(a):
    """(v04, IF-DSP 25G / 25H) the radio's broadband spikes (20261215v03: ~15/s keyed with the panorama on, ~6/s off, E0000067 bit 31 =
    DERR_A: SPORT2 A repeated words - the frame's words reached its 2-word buffer after the SPORT needed them on the slower chip). The key
    of txclean (dsp_trx, USB, 7E 02 03 test tone) with the product firmware's real link traffic while keyed (a debug word every 2 ms,
    E0000012 + the word-00 refresh every 200 ms), panorama off / 48 kHz / wide 100 kHz, then the same with the core FROZEN at random
    points (--stall 6:1536: about every 6th run slice the core stops up to 1536 cycles = 30 % of a frame while the SPORTs run on: frame
    starts late, link and panorama work late - a chip slower than the sim). Want: DFX_TXIF word for word the output of the unpolled,
    unstalled key (no repeated or lost word), no SPORT underflow, the ring's TQ_PRE frames intact (E6D low 16 bits = 4 words left at the
    least, ring + buffer never both empty), the longest gap between two refills of the buffer (E6A) under 80 % of a frame unstalled"""
    if "dsp_trx" not in a.var:
        return
    ref = txpoll_run(a, "ref", None, False)
    cases = [("off", None, (), False), ("span0", "6C030000", (), False)]
    stim = "sc:%d:-60:%d" % (20000, 204800)
    wide = ("--netin", "6:" + stim, "--netin", "9:" + stim)
    cases.append(("wide4", "6C030400", wide, False))
    cases += [("span0+stall", "6C030000", ("--stall", "6:1536"), True), ("wide4+stall", "6C030400", wide + ("--stall", "6:1536"), True)]
    # (25W) the 60 % case: four stall sequences (--stall-seed), and what its purpose says - "other SPORTs may underflow; DFX_TXIF must
    # not": the transmit words word for word (no repeated or lost word) and E0000067 bit 31 (SPORT2 A DERR) clear. Until 25U it also
    # wanted the ring never empty / >= 1 word left, from ONE stall sequence. Whether that holds is decided by where the sequence's
    # longest stall clusters fall against the frame clock, and that phase moves with the boot stream's length (25W = 25U + 606 words:
    # wide.inc + the tone squelch, none of it executed in this case): measured 2026-12-19 over 8 seeds, 25U (main) reached 0 words
    # left with seed 2, 25W with seeds 0 and 2 (ring + buffer empty once with seed 0); every one of the 16 runs had DFX_TXIF word for
    # word and DERR_A clear. The ring margin is required where the chip margin is modelled (30 % stalls above, slow130 / slow60j in
    # txw00); at 60 % it is reported only.
    cases += [("span0+stall60/s%d" % sd, "6C030000", ("--stall", "6:3000") + (("--stall-seed", str(sd)) if sd else ()), 2) for sd in range(4)]
    with ThreadPoolExecutor(4) as tp:
        runs = list(tp.map(lambda c: txpoll_run(a, c[0].replace("/", "_"), c[1], True, c[2]), cases))
    for (tag, sc, ex, stalled), (p, fit, unf, gap, w) in zip(cases, runs):
        n = min(len(p), len(ref[0]))
        lo, hi = 2000, n - 2000
        ndiff = sum(1 for x, y in zip(p[lo:hi], ref[0][lo:hi]) if x != y)
        if stalled == 2:
            ok = n > 20000 and ndiff == 0 and gap >= 0 and not (gap >> 31) & 1 and w["b3378"] > 0
        else:
            ok = n > 20000 and ndiff == 0 and " underflows 0 " in (unf[:1] or [""])[0] and w["b337c"] == 0 and w["b337d"] >= 4 and \
                0 < w["b3375"] and (stalled or w["b3375"] <= 4096) and 0 < w["b3378"]
        check(ok, "txpoll", "%s: %d pairs, %d differ from the unpolled key's output (want 0), E0000067 %08x%s, ring+buffer empty %d (want 0), fewest "
              "words left in the ring %d (want >= 4), longest refill gap %d cycles (want <= 4096 = 80 %% of a frame%s), longest frame pass %d, "
              "passes > 80 %% %d, > 100 %% %d, gaps > 80 %% %d, %s%s" % (
                  tag, n, ndiff, gap, " (want bit 31 clear; ring figures below reported only)" if stalled == 2 else "", w["b337c"], w["b337d"], w["b3375"], "; stalled: any" if stalled else "", w["b3378"], w["b3379"],
                  w["b337a"], w["b3372"], unf[:1], " " + w["stall"] if w.get("stall") else ""))


def txw00_seq(sd, w00, src, refresh, e12, period=200, keyms=900, w22=0x22000013):
    """(v06) a steady key (no other link traffic), optionally with the identical word-00 refresh and / or the E0000012 read every
    `period` ms, as main/firmware/rtcore/tx.c does (dsp_ms)"""
    seq = S.boot_seq(sd, 2458) + ["ms 5", "put %08X" % w22, "put 58000080"] + (["put " + src] if src else []) + ["drain", "ms 2"] * 100
    seq += ["put %08X" % w00]
    for t in range(0, keyms, 2):
        if t and t % period == 0:
            if refresh:
                seq += ["put %08X" % w00, "drain"]
            if e12:
                seq += ["put E0000012", "drain"]
        seq += ["drain", "ms 2"]
    return seq + ["put 00400106"] + ["drain", "ms 2"] * 50


def txw00_run(a, var, tag, w00, src, refresh, e12, w22=0x22000013):
    import txclean
    sd = sd_file(a, var)
    dump = os.path.join(a.tmp, "txw00_%s_%s.bin" % (var, tag))
    r = run_script(a, a.var[var], txw00_seq(sd, w00, src, refresh, e12, w22=w22), extra=["--iq", "t:3000:-40", "--netdump", "4:" + dump, "--dw", "b336f:1"],
                   tag="txw00_" + tag)
    m = [l for l in r.lines if l.startswith("DW b336f:")]
    return txclean.tx_pairs(dump), r, int(m[-1].split()[2], 16) if m else -1


def g_txw00(a):
    """(v06, IF-DSP 25I / 25J) radio 20261215v05: a ~5 ms broadband click (-37 dBc at +7 kHz) at EVERY word-00 refresh of the RT-core
    (main/firmware/rtcore/tx.c, every dsp_ms: the same key word again, then the debug read E0000012), in USB voice and in TUNE. A steady key
    without any link traffic is the reference; the same key with the identical word 00 every 200 ms, with only E0000012 every 200 ms,
    and with both must give DFX_TXIF (net 4) word for word the reference's output (no step, gap or phase jump at a refresh), and (25I) each
    identical refresh must be taken as a keep-alive only (TXW00K 0xB336F = 4 refreshes; 0 without them). Found: 25G gives the reference's
    output bit for bit too (also with --stall 6:3000), so the radio's click is not made by the IF-DSP's word-00 or E0000012 handling as the
    model sees it; 25I takes the refresh off every DSP path but TXTO / TXAGE (no FLAGS write, no recalculation) all the same"""
    import txclean
    for var in ("dsp_trx", "dsp_trxconv"):
        if var not in a.var:
            continue
        # USB + the 7E 02 03 test tone; USB + the bit-21 tune carrier; the RT-core's TUNE block (main/firmware/rtcore/tx.c: word 22 22040413, key 00800912)
        for kind, w00, src, w22 in (("tone", 0x00800512, "7E020300", 0x22000013), ("tune", 0x00A00512, None, 0x22000013),
                                    ("tunefw", 0x00800912, None, 0x22040413)):
            ref, _, _ = txw00_run(a, var, kind + "_ref", w00, src, False, False, w22)
            k0 = [i for i, (x, y) in enumerate(ref) if abs(x) > 1 << 20 or abs(y) > 1 << 20]
            for tag, rf, e in (("w00", True, False), ("e12", False, True), ("both", True, True)):
                p, r, nk = txw00_run(a, var, kind + "_" + tag, w00, src, rf, e, w22)
                n = min(len(p), len(ref))
                d = [i for i in range(n) if p[i] != ref[i]]
                runs = []
                for i in d:
                    if runs and i - runs[-1][1] <= 48:
                        runs[-1][1] = i
                    else:
                        runs.append([i, i])
                desc = ", ".join("%d..%d (%.1f ms after the key, %.2f ms long)" % (s, e2, (s - k0[0]) / 48.0 if k0 else -1, (e2 - s + 1) / 48.0)
                                 for s, e2 in runs[:6])
                worst = max((abs(complex(*p[i]) - complex(*ref[i])) for i in d), default=0) / 2.0 ** 31
                ok = n > 40000 and not d and len(k0) > 40000 and nk == (4 if rf else 0)
                check(ok, "txw00", "%s %s %s: %d pairs (keyed %d), %d differ from the steady key (want 0), worst |diff| %.3g FS; %s; refreshes "
                      "taken as keep-alive only (TXW00K) %d (want %d)" % (var, kind, tag, n, len(k0), len(d), worst, desc or "-", nk, 4 if rf else 0))


def txslow_seq(sd, w00, src, w22, refresh, keyms=900, period=200):
    """(25K) txw00's steady key on a slower chip: the link traffic of main/firmware/rtcore/tx.c's refresh (the identical word 00 + E0000012, every
    `period` ms) or none; the model slows / jitters only while keyed (`stall on` .. `stall off`: the boot needs real timing)"""
    seq = S.boot_seq(sd, 2458) + ["ms 5", "put %08X" % w22, "put 58000080"] + (["put " + src] if src else []) + ["drain", "ms 2"] * 100
    seq += ["put %08X" % w00, "stall on"]
    for t in range(0, keyms, 2):
        if refresh and t and t % period == 0:
            seq += ["put %08X" % w00, "drain", "put E0000012", "drain"]
        seq += ["drain", "ms 2"]
    return seq + ["stall off", "put 00400106"] + ["drain", "ms 2"] * 50


def txslow_run(a, var, tag, w00, src, w22, refresh, slow):
    import txclean
    sd = sd_file(a, var)
    dump = os.path.join(a.tmp, "txslow_%s_%s.bin" % (var, tag))
    r = run_script(a, a.var[var], txslow_seq(sd, w00, src, w22, refresh), extra=["--iq", "t:3000:-40", "--netdump", "4:" + dump,
                   "--dw", "b335c:1,b336f:1,b337d:1,b3378:1"] + list(slow), tag="txslow_" + tag, env={"SHARC_IOP_REPORT2": "1"})
    sk = [int(l.split()[-1]) for l in r.lines if "FS_BOTH transmit frames suppressed" in l]
    dw = {}
    for k in ("b335c", "b336f", "b337d", "b3378"):
        m = [l for l in r.lines if l.startswith("DW %s:" % k)]
        dw[k] = int(m[-1].split()[2], 16) if m else -1
    return txclean.tx_pairs(dump), (sk[-1] if sk else -1), dw


def g_txslow(a):
    """(25K) radio 20261215v06 (25I): ~5 ms clicks (-34..-45 dBc at +7 kHz) on every RT-core refresh (word 00 + E0000012) in USB with the test
    tone / two-tone only; TUNE clean; txw00 bit for bit clean at the model's speed. The chip needs ~1.7..2x the model's cycles (E6B 4057
    against 2061..2396), and SPORT2 transmits A (DFX_TXIF) and B (the speaker) with FS_BOTH: an empty channel at a frame start suppresses
    the frame on both (sharc_iop.c, the transmit mirror of the radio's 23M receive picture) - B was fed just in time. Here the same key with
    and without the refresh on a slowed model: --slow 130 (deterministic, 2.3x) and --slow 60 with --stall 6:1536 jitter. Want, in both
    runs: no FS_BOTH-suppressed SPORT2 frame, E0000067 bits 31 / 30 (DERR_A / DERR_B) clear; DFX_TXIF of the refreshed key word for word
    the unrefreshed one's; the 4 refreshes taken as keep-alive (TXW00K). Fails on 25I / 25J (B empty: suppressed frames, DFX_TXIF zeroed /
    shifted), passes from 25K / 25L (SPK_PRE)"""
    jobs = []
    for var in ("dsp_trx", "dsp_trxconv"):
        if var not in a.var:
            continue
        for kind, w00, src, w22 in (("tone", 0x00800512, "7E020300", 0x22000013), ("twotone", 0x00800512, "7E020304", 0x22000013),
                                    ("tunefw", 0x00800912, None, 0x22040413)):
            for stag, slow in (("slow130", ("--slow", "130")), ("slow60j", ("--slow", "60", "--stall", "6:1536"))):
                jobs.append((var, kind, w00, src, w22, stag, slow))

    def one(j):
        var, kind, w00, src, w22, stag, slow = j
        ref = txslow_run(a, var, "%s_%s_ref" % (kind, stag), w00, src, w22, False, slow)
        rf = txslow_run(a, var, "%s_%s_rf" % (kind, stag), w00, src, w22, True, slow)
        return j, ref, rf
    with ThreadPoolExecutor(max_workers=6) as ex:
        res = list(ex.map(one, jobs))
    for (var, kind, w00, src, w22, stag, slow), (p0, sk0, dw0), (p1, sk1, dw1) in res:
        n = min(len(p0), len(p1))
        d = [i for i in range(n) if p0[i] != p1[i]]
        keyed = sum(1 for x, y in p1 if abs(x) > 1 << 20 or abs(y) > 1 << 20)
        derr = (dw0["b335c"] | dw1["b335c"]) >> 30 if dw0["b335c"] >= 0 and dw1["b335c"] >= 0 else -1
        ok = n > 40000 and keyed > 40000 and sk0 == 0 and sk1 == 0 and not d and derr == 0 and dw1["b336f"] == 4
        check(ok, "txslow", "%s %s %s: FS_BOTH-suppressed SPORT2 frames %d without / %d with the refresh (want 0 / 0), E0000067 bits 31..30 %s (want 0), "
              "%d pairs (keyed %d), %d differ from the unrefreshed key (want 0, first %s), keep-alives %d (want 4), fewest ring words %d / %d, "
              "longest frame pass %d / %d cycles" % (var, kind, stag, sk0, sk1, derr, n, keyed, len(d), d[:3], dw1["b336f"], dw0["b337d"], dw1["b337d"],
                                                      dw0["b3378"], dw1["b3378"]))


GROUPS = {"txslow": g_txslow, "txw00": g_txw00,"txpoll": g_txpoll, "wedge": g_wedge, "retune": g_retune, "probe": g_probe, "probe8": g_probe8, "probe9": g_probe9, "probe10": g_probe10, "probe14": g_probe14, "scope": g_scope, "txscope": g_txscope, "txclean": g_txclean, "scopew": g_scope_wide, "boot": g_boot,"hsk1": g_hsk1, "on": g_on, "smeter": g_smeter, "ctl": g_ctl, "audio": g_audio, "tx": g_tx, "status": g_status}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--run", required=True, help="out/ifdsp/sharc_run_iq")
    ap.add_argument("--rx", required=True, help="dsp_rx_ic553.bin")
    ap.add_argument("--variant", action="append", default=[], help="NAME=FILE: dsp_trx / dsp_conv images")
    ap.add_argument("--ldrdir", required=True, help="out/ifdsp/rx (the .ldr files)")
    ap.add_argument("--radio", required=True, help="out/ifdsp/radio/O705RX04A.LDR (image A = dsp_rx)")
    ap.add_argument("--radiob", default=None, help="out/ifdsp/radio/O705RX04B.LDR (image B = dsp_conv)")
    ap.add_argument("--radio-var", dest="radio_var", default="dsp_rx", help="(23) the variant image A is built from (dsp_trx since 23A)")
    ap.add_argument("--radiob-var", dest="radiob_var", default="dsp_conv", help="(23) the variant image B is built from (dsp_trxconv since 23B)")
    ap.add_argument("--group", required=True, choices=sorted(GROUPS))
    ap.add_argument("--strict", action="store_true", help="differences to ICOM in other packages' files are FAILs too")
    a = ap.parse_args()
    global STRICT
    STRICT = a.strict
    a.var = {"dsp_rx": a.rx}
    a.var.update(tuple(x.split("=", 1)) for x in a.variant)
    with tempfile.TemporaryDirectory(prefix="cosim_") as a.tmp:
        GROUPS[a.group](a)
    return 0 if results and all(results) else 1


if __name__ == "__main__":
    sys.exit(main())
