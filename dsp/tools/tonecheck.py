#!/usr/bin/env python3
"""Checks of the tone module (src/tone.inc) in the standalone runner: the FM receiver's class-A status word and the capability bit.

    tonecheck.py [--group GROUP] [--image dsp_rx_ic553.bin] [--trximage dsp_trx_ic553.bin] [--run RUNNER]      (run in rza1h-dev, see check.sh)

What ICOM does (src/tone.inc head; ICOM_FINDINGS.md 10.5): every 24 blocks = 96 frames the FM demodulator publishes
min(|v| x 765.11, 255) in bits 7..0 of the class-A word 0xA00000vv and counts it up; v = the demodulator's instantaneous frequency
in rad / sample (765.11 = 48000 / (2 pi x 9.98): one count = 10 Hz). The module writes the same word into DM(LK_CLA) (0xB210B) and its counter
into DM(LK_CLASEQ) (0xB210C); sending it to the CPU is the link package's job, so the checks read both words with the runner's --dw option.

Groups (one summary line each in check.sh):
  classa   a complex tone at a fixed offset on DFR_RXIF in FM: the word = 0xA0000000 | |offset| / 10 Hz (clipped at 255), the counter runs
           once per 96 frames; no word in SSB / AM; both variants (dsp_rx: the radio candidate, and dsp_trx)
  cap      the reply to 7E 00 carries capability bit 5 (tone module) in both variants
  tsql     (25Y / 25Z) the receive tone squelch 7E 0B, CTCSS: the selected tone (67.0 / 88.5 / 250.3 / 254.1 Hz, 300 - 500 Hz deviation, with a
           1 kHz voice tone at 3 kHz deviation, also 1 kHz off the dial) opens the speaker within OPEN_MS and closes it within CLOSE_MS after
           it went; adjacent tones, voice only, noise, a tone below the level floor stay closed (tones less than ~2 Hz apart - ICOM's extra
           150.0 Hz next to 151.4 Hz - are NOT told apart: 0.4 s windows; the EIA / PMR tones are 2.3 Hz apart or more); class-A bits 8 / 9; 7E 0B 00 00 = the audio
           bit for bit as without the word; USB unchanged
  dcs      the same for DCS (normal / inverted words generated with src/tx.inc's Golay form): the right code opens, the other polarity,
           another code, CTCSS, voice, noise stay closed
  tsqlbudget  instructions per frame added in FM-N (off / CTCSS / DCS)
(The hook leaves F0 unchanged: the speaker audio of dsp_rx in FM / USB / AM is bit-identical to the build before this module, checked once by hand
against the previous image, 51026 words each.)
Exit 1 when a check fails."""
import argparse
import math
import os
import re
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
TREE = os.path.dirname(HERE)
OUT = os.path.join(os.path.dirname(TREE), "out", "ifdsp")
RUNNER = os.path.join(OUT, "sharc_run_iq")
IMAGE = os.path.join(OUT, "rx", "dsp_rx_ic553.bin")
TRXIMAGE = os.path.join(OUT, "rx", "dsp_trx_ic553.bin")
CLA, CLASEQ = 0xB210B, 0xB210C
COUNT = {"pass": 0, "fail": 0}


def check(ok, name, detail):
    COUNT["pass" if ok else "fail"] += 1
    print("%s %s: %s" % ("PASS" if ok else "FAIL", name, detail))
    sys.stdout.flush()
    return ok


def run(words, iq, secs, image, dw=("%x:2" % CLA,)):
    args = [RUNNER, "--image", image, "--cpu", "-n", str(int(245.76e6 * secs)), "-q", "--iq", iq,
            "--tcmd", ",".join("%g:%08x" % w for w in words), "--dw", ",".join(dw)]
    r = subprocess.run(args, capture_output=True, text=True)
    dws = {int(m.group(1), 16): [int(x, 16) for x in m.group(2).split()] for m in re.finditer(r"^DW ([0-9a-f]+):((?: [0-9a-f]{8})+)", r.stdout, re.M)}
    caps = [int(m.group(1), 16) for m in re.finditer(r"CPU\s+\d+ hsk0=1 mosi ffffffff miso (fe[0-9a-f]{6})", r.stdout)]
    m = re.search(r"CYCLES=(\d+)", r.stdout)
    return dws, caps, int(m.group(1)) if m else 0


def w22(code):
    return 0x22000000 | code << 16 | code << 8 | 0x13


def expect(f):
    return min(int(abs(2 * math.pi * f / 48000.0) * 765.11), 255)


def group_classa():
    # the FM window is +-5 kHz (src/dsp_rx.asm); an offset f of the carrier gives a constant discriminator output
    offs = [0, 1000, -1000, 1500, -2000, 2400, 2550, 3000]
    for name, img in (("dsp_rx", IMAGE), ("dsp_trx", TRXIMAGE)):
        def one(f):
            return run([(200.0, w22(0x0C))], "t:%d:-30" % f, 0.5, img)
        with ThreadPoolExecutor(max_workers=max(1, min(8, os.cpu_count() or 1))) as ex:
            res = list(ex.map(one, offs))
        got = [r[0][CLA][0] for r in res]
        ok = all(g >> 8 == 0xA00000 and abs((g & 0xFF) - expect(f)) <= 1 for g, f in zip(got, offs))
        check(ok, "classa", "%s, FM 0C, complex tone at %s Hz: class-A word %s (want 0xA00000 + min(|f| / 10 Hz, 255) = %s +-1) [I 12b76f..12b79d: 765.11, 255, every 24 blocks]" % (
            name, "/".join(str(f) for f in offs), " ".join("%08X" % g for g in got), " ".join("%d" % expect(f) for f in offs)))
        # the counter: one word per 96 frames from the moment FM is selected (200 ms + the link's delay)
        seq = [r[0][CLA][1] for r in res]
        frames = [r[2] / 5120.0 for r in res]
        want = [(fr - 200.0 * 48.0) / 96.0 for fr in frames]
        check(all(abs(s - w) <= 12 for s, w in zip(seq, want)), "classa", "%s: counter LK_CLASEQ %s after %s frames (one per 96 frames since the mode word: %s +-12)" % (
            name, "/".join(str(s) for s in seq), "/".join("%.0f" % f for f in frames), "/".join("%.0f" % w for w in want)))
    # not in SSB or AM: the word stays at its initial value and the counter at 0
    for name, code, spec in (("USB", 0x00, "t:1000:-30"), ("AM", 0x0A, "am:-30:400:0.5"), ("CW", 0x02, "t:700:-30")):
        d, _, _ = run([(200.0, w22(code))], spec, 0.4, IMAGE)
        check(d[CLA] == [0xA0000000, 0], "classa", "%s: class-A word %08X, counter %d (only the FM demodulator writes it)" % (name, d[CLA][0], d[CLA][1]))


def group_cap():
    for name, img in (("dsp_rx", IMAGE), ("dsp_trx", TRXIMAGE)):
        _, caps, _ = run([(200.0, 0x7E000000)], "t:1000:-40", 0.4, img)
        check(bool(caps) and caps[-1] & 0x20 != 0 and (caps[-1] >> 16 & 0xFF) == 0x4F, "cap", "%s: 7E000000 -> %s (capability bit 5 = tone module present)" % (
            name, "%08X" % caps[-1] if caps else "no reply"))


# ---- (PMR, 25Y / 25Z) the receive tone squelch 7E 0B (src/tone.inc tn_cmd / tn_run, dsp_rx.asm s_neq tn_gate) -------------------------
# Signals: an FM-N carrier (word 22 code 0B, filter 21 of FIL2) at -30 dBFS, a 1 kHz "voice" tone at 3 kHz deviation (what the gate lets
# through or not: the speaker DAX_DET1 L is recorded), plus the CTCSS tone (f2:) or the DCS word (dcs:) in a window of stream time. The
# 7E 0B word goes at model time 50 ms, before the window. Times are read off the speaker's 10 ms envelope (frame index / 48 = stream ms).
FMN = [0x21000000 | ((10000 - 500) // 500 + 10), w22(0x0B), 0x50808080, 0x01841E50]      # FIL2 10 kHz, FM-N, AF 128, AF gate open (rxcheck GATE_OPEN)
ICOM_TONES = [67.0, 69.3, 71.9, 74.4, 77.0, 79.7, 82.5, 85.4, 88.5, 91.5, 94.8, 97.4, 100.0, 103.5, 107.2, 110.9, 114.8, 118.8, 123.0,
              127.3, 131.8, 136.5, 141.3, 146.2, 150.0, 151.4, 156.7, 159.8, 162.2, 165.5, 167.9, 171.3, 173.8, 177.3, 179.9, 183.5, 186.2,
              189.9, 192.8, 196.6, 199.5, 203.5, 206.5, 210.7, 218.1, 225.7, 229.1, 233.6, 241.8, 250.3, 254.1]   # word 61 / 7E 0B index 0..50
T_ON, T_OFF, T_END = 600, 1600, 2400            # the tone / code window (stream ms) and the run's length
OPEN_MS, CLOSE_MS = 700, 800                    # stated limits: open within, closed within (tone squelch; noise squelch not involved)
VOICE = (1000, 3000)


def w7e0b(kind, val):
    return 0x7E0B0000 | (kind & 0xF) << 12 | (val & 0x1FF)


def dcs_word(code):
    """the 23-bit DCS word of a 9-bit code (src/tx.inc: 12 data bits = 1 0 0 + code, Golay (23,12) parity 0xC75 in bits 22..12)"""
    d = (code & 0x1FF) | 0x800
    r = d
    for _ in range(11):
        if r & 0x800:
            r ^= 0xC75
        r += r
    if r & 0x800:
        r ^= 0xC75
    return ((r << 12) | d) & 0x7FFFFF


def oct_code(s):
    return int(s, 8)


def run_spk(iq, tcmd, secs, dw=()):
    """-> (speaker L floats, dws {addr: [values]}, insns, frames)"""
    import struct
    import tempfile
    fd, dump = tempfile.mkstemp(prefix="tn_", suffix=".raw")
    os.close(fd)
    args = [RUNNER, "--image", IMAGE, "--cpu", "-n", str(int(245.76e6 * secs)), "-q", "--cmds", ",".join("%08x" % w for w in FMN),
            "--txdump", "5:" + dump, "--iq", iq]
    if tcmd:
        args += ["--tcmd", ",".join("%g:%08x" % w for w in tcmd)]
    if dw:
        args += ["--dw", ",".join(dw)]
    r = subprocess.run(args, capture_output=True, text=True)
    d = open(dump, "rb").read()
    os.unlink(dump)
    n = len(d) // 4
    x = [v / 2.0 ** 31 for v in struct.unpack("<%di" % n, d[:n * 4])[0::2]]
    dws = {int(m.group(1), 16): [int(v, 16) for v in m.group(2).split()] for m in re.finditer(r"^DW ([0-9a-f]+):((?: [0-9a-f]{8})+)", r.stdout, re.M)}
    m = re.search(r"INSNS=(\d+)", r.stdout)
    f = re.search(r"^  00462 r\d+\s+w(\d+)", r.stdout, re.M)
    return x, dws, int(m.group(1)) if m else 0, int(f.group(1)) // 2 if f else 0


def env(x):
    """(stream ms, max |x|) over 10 ms windows every 5 ms"""
    return [((i + 240) / 48.0, max(abs(v) for v in x[i:i + 480])) for i in range(0, max(len(x) - 480, 0), 240)]


def sig_ctcss(f, dev, voice=True, off=0, t0=T_ON, t1=T_OFF):
    vf, vd = VOICE if voice else (0, 0)
    v = "fm:-30:%g:%g:%g" % (vf, vd, off) if voice else "t:%g:-30" % off
    return "%s@0:%d;f2:-30:%g:%g:%g:%g:%g@%d:%d;%s@%d:%d" % (v, t0, f, dev, vf, vd, off, t0, t1, v, t1, T_END + 100)


def sig_dcs(word, dev=600, voice=True):
    vf, vd = VOICE if voice else (0, 0)
    v = "fm:-30:%g:%g" % (vf, vd)
    return "%s@0:%d;dcs:-30:%d:%g:0:%g:%g@%d:%d;%s@%d:%d" % (v, T_ON, word, dev, vf, vd, T_ON, T_OFF, v, T_OFF, T_END + 100)


def times(x, ref, tw=50.0):
    """-> (open ms after T_ON or None, closed ms after T_OFF or None, max level before T_ON - 100 ms after the word, max level from T_OFF + CLOSE_MS)"""
    e = env(x)
    op = next((t - T_ON for t, v in e if t >= T_ON and v >= 0.5 * ref), None)
    cl = next((t - T_OFF for t, v in e if t >= T_OFF and v < 0.05 * ref), None)
    pre = max([v for t, v in e if tw + 100 <= t < T_ON] or [0])
    post = max([v for t, v in e if T_OFF + CLOSE_MS <= t] or [1.0])     # (1.0 = no audio there: a failure)
    return op, cl, pre, post


def ref_level():
    x, _, _, _ = run_spk("fm:-30:%g:%g" % VOICE, [], 0.6)
    return max(v for t, v in env(x) if t >= 300)


def group_tsql():
    ref = ref_level()
    print("INFO speaker reference (1 kHz at 3 kHz deviation, gate open, no tone squelch): peak %.4f" % ref)
    cases = [  # name, 7E 0B word, signal, expect open
        ("67.0 Hz (idx 0) tone 67.0 Hz 500 Hz dev + voice", w7e0b(1, 0), sig_ctcss(67.0, 500), True),
        ("67.0 Hz tone 67.0 Hz 300 Hz dev + voice", w7e0b(1, 0), sig_ctcss(67.0, 300), True),
        ("88.5 Hz (idx 8) tone 88.5 Hz 300 Hz dev + voice", w7e0b(1, 8), sig_ctcss(88.5, 300), True),
        ("250.3 Hz (idx 49) tone 250.3 Hz 300 Hz dev + voice", w7e0b(1, 49), sig_ctcss(250.3, 300), True),
        ("254.1 Hz (idx 50) tone 254.1 Hz 500 Hz dev + voice", w7e0b(1, 50), sig_ctcss(254.1, 500), True),
        ("97.4 Hz (idx 11) tone 97.4 Hz 500 Hz dev + voice, carrier 1 kHz off the dial", w7e0b(1, 11), sig_ctcss(97.4, 500, off=1000), True),
        ("67.0 Hz tone 67.0 Hz 500 Hz dev + voice, word at 250 ms (detector window phase)", w7e0b(1, 0), sig_ctcss(67.0, 500), True, 250.0),
        ("67.0 Hz the same, word at 300 ms", w7e0b(1, 0), sig_ctcss(67.0, 500), True, 300.0),
        ("67.0 Hz the same, word at 350 ms", w7e0b(1, 0), sig_ctcss(67.0, 500), True, 350.0),
        ("67.0 Hz: adjacent tone 69.3 Hz 500 Hz dev", w7e0b(1, 0), sig_ctcss(69.3, 500), False),
        ("67.0 Hz: tone 71.9 Hz 500 Hz dev", w7e0b(1, 0), sig_ctcss(71.9, 500), False),
        ("69.3 Hz (idx 1): tone 67.0 Hz 500 Hz dev", w7e0b(1, 1), sig_ctcss(67.0, 500), False),
        ("250.3 Hz: adjacent tone 254.1 Hz 500 Hz dev", w7e0b(1, 49), sig_ctcss(254.1, 500), False),
        ("162.2 Hz (idx 28): adjacent tone 159.8 Hz 500 Hz dev", w7e0b(1, 28), sig_ctcss(159.8, 500), False),
        ("159.8 Hz (idx 27): adjacent tone 162.2 Hz 500 Hz dev", w7e0b(1, 27), sig_ctcss(162.2, 500), False),
        ("67.0 Hz: voice only (no tone)", w7e0b(1, 0), sig_ctcss(67.0, 0), False),
        ("67.0 Hz: no carrier (noise)", w7e0b(1, 0), "n:-30", False),
        ("67.0 Hz: tone 67.0 Hz at 60 Hz dev (below the level floor)", w7e0b(1, 0), sig_ctcss(67.0, 60), False),
        ("index 51 (1750 Hz, not a CTCSS tone) = off", w7e0b(1, 51), sig_ctcss(67.0, 500), None),
    ]

    def one(c):
        return run_spk(c[2], [(c[4] if len(c) > 4 else 50.0, c[1])], (T_END + 150) / 1000.0)
    with ThreadPoolExecutor(max_workers=max(1, min(8, os.cpu_count() or 1))) as ex:
        res = list(ex.map(one, cases))
    worst_open = worst_close = 0
    for (name, w, sig, want, *tw), (x, _, _, _) in zip(cases, res):
        op, cl, pre, post = times(x, ref, *tw[:1])
        if want is None:            # off: the voice passes all the time
            e = [v for t, v in env(x) if t >= 150]
            check(min(e) >= 0.5 * ref, "tsql", "%s: word %08X: speaker never closed (lowest 10 ms peak %.4f)" % (name, w, min(e)))
        elif want:
            ok = op is not None and op <= OPEN_MS and cl is not None and cl <= CLOSE_MS and pre < 0.02 * ref and post < 0.02 * ref
            if op is not None:
                worst_open = max(worst_open, op)
            if cl is not None:
                worst_close = max(worst_close, cl)
            check(ok, "tsql", "%s: word %08X: closed before the tone (peak %.4f), open %s ms after the tone came (limit %d), closed %s ms after it went (limit %d), then %.4f" % (
                name, w, pre, "%.0f" % op if op is not None else "never", OPEN_MS, "%.0f" % cl if cl is not None else "never", CLOSE_MS, post))
        else:
            e = max([v for t, v in env(x) if t >= 150] or [1])
            check(e < 0.02 * ref, "tsql", "%s: word %08X: stays closed (speaker peak %.5f = %.1f %% of the open level)" % (name, w, e, 100 * e / ref))
    print("INFO CTCSS: worst open %.0f ms, worst close %.0f ms" % (worst_open, worst_close))
    # tone only (no voice): the class-A word reports the squelch active (bit 8) and matched (bit 9) while the tone is on; carrier only: not
    for name, sig, want in (("tone 67.0 Hz only", "f2:-30:67:500:0:0", 0x300), ("carrier only", "t:0:-30", 0x100)):
        _, d, _, _ = run_spk(sig, [(50.0, w7e0b(1, 0))], 1.2, dw=("%x:2" % CLA,))
        g = d.get(CLA, [0, 0])[0]
        check(g & 0xFFFFFF00 == 0xA0000000 | want, "tsql", "%s, 67.0 Hz selected: class-A word %08X (want bits 9..8 = %d%d: active%s)" % (
            name, g, want >> 9 & 1, want >> 8 & 1, ", matched" if want & 0x200 else ", not matched"))
    # kind 0: bit for bit the audio of an image without the word; and 7E 0B 0000 after a CTCSS setting = the gate as before
    a = run_spk(sig_ctcss(71.9, 500), [], 1.0)[0]
    b = run_spk(sig_ctcss(71.9, 500), [(50.0, w7e0b(0, 0))], 1.0)[0]
    check(a == b and len(a) > 20000, "tsql", "7E 0B 00 00 (off): speaker audio bit for bit the audio without any 7E 0B word (%d samples, %d differ)" % (
        len(a), sum(1 for p, q in zip(a, b) if p != q)))
    x = run_spk(sig_ctcss(71.9, 500), [(50.0, w7e0b(1, 0)), (300.0, w7e0b(0, 0))], 1.2)[0]
    e = [v for t, v in env(x) if t >= 400]
    check(min(e) >= 0.5 * ref, "tsql", "67.0 Hz then off at 300 ms: the voice passes again (lowest 10 ms peak from 400 ms %.4f)" % min(e))
    # not FM: the word changes nothing in USB
    words = [0x20000000 | 1 << 23 | (((300 + 8000) // 25) & 0x1FF) << 9 | ((2700 // 25) & 0x1FF), w22(0x00), 0x50808080, 0x01841E50]
    out = []
    for t in ([], [(50.0, w7e0b(1, 0))]):
        args = [RUNNER, "--image", IMAGE, "--cpu", "-n", str(int(245.76e6 * 0.5)), "-q", "--cmds", ",".join("%08x" % w for w in words), "--iq", "t:1000:-40"]
        if t:
            args += ["--tcmd", "50:%08x" % t[0][1]]
        import tempfile
        fd, dump = tempfile.mkstemp(prefix="tn_", suffix=".raw")
        os.close(fd)
        subprocess.run(args + ["--txdump", "5:" + dump], capture_output=True, text=True)
        out.append(open(dump, "rb").read())
        os.unlink(dump)
    check(out[0] == out[1] and len(out[0]) > 40000, "tsql", "USB: 7E 0B (CTCSS 67.0) leaves the speaker audio bit for bit unchanged (%d bytes)" % len(out[0]))


def group_dcs():
    ref = ref_level()
    c023, c025, c754 = dcs_word(oct_code("023")), dcs_word(oct_code("025")), dcs_word(oct_code("754"))
    print("INFO DCS words: 023 %06X, 025 %06X, 754 %06X (src/tx.inc's Golay (23,12) form)" % (c023, c025, c754))
    cases = [
        ("023 N: signal 023 N", w7e0b(2, oct_code("023")), sig_dcs(c023), True),
        ("754 N: signal 754 N", w7e0b(2, oct_code("754")), sig_dcs(c754), True),
        ("023 N: signal 023 N, word at 260 ms (bit clock phase)", w7e0b(2, oct_code("023")), sig_dcs(c023), True, 260.0),
        ("023 N: signal 023 N, word at 330 ms", w7e0b(2, oct_code("023")), sig_dcs(c023), True, 330.0),
        ("023 N: signal 023 N 400 Hz dev, no voice", w7e0b(2, oct_code("023")), sig_dcs(c023, 400, voice=False), "cla"),
        ("023 I: signal 023 I (inverted word)", w7e0b(3, oct_code("023")), sig_dcs(c023 ^ 0x7FFFFF), True),
        ("023 I: signal 023 N", w7e0b(3, oct_code("023")), sig_dcs(c023), False),
        ("023 N: signal 023 I", w7e0b(2, oct_code("023")), sig_dcs(c023 ^ 0x7FFFFF), False),
        ("025 N: signal 023 N", w7e0b(2, oct_code("025")), sig_dcs(c023), False),
        ("023 N: signal 025 N", w7e0b(2, oct_code("023")), sig_dcs(c025), False),
        ("023 N: voice only", w7e0b(2, oct_code("023")), sig_ctcss(67.0, 0), False),
        ("023 N: CTCSS 67.0 Hz 500 Hz dev", w7e0b(2, oct_code("023")), sig_ctcss(67.0, 500), False),
        ("023 N: no carrier (noise)", w7e0b(2, oct_code("023")), "n:-30", False),
    ]

    def one(c):
        return run_spk(c[2], [(c[4] if len(c) > 4 else 50.0, c[1])], (T_END + 150) / 1000.0, dw=("%x:2" % CLA,) if c[3] == "cla" else ())
    with ThreadPoolExecutor(max_workers=max(1, min(8, os.cpu_count() or 1))) as ex:
        res = list(ex.map(one, cases))
    worst_open = worst_close = 0
    for (name, w, sig, want, *tw), (x, d, _, _) in zip(cases, res):
        op, cl, pre, post = times(x, ref, *tw[:1])
        if want == "cla":           # no voice: the speaker says nothing; the class-A word at the end (after the window) and an extra run inside
            _, d2, _, _ = run_spk(sig, [(50.0, w)], (T_ON + 700) / 1000.0, dw=("%x:2" % CLA,))
            g_in, g_after = d2.get(CLA, [0])[0], d.get(CLA, [0])[0]
            check(g_in & 0xFFFFFF00 == 0xA0000300 and g_after & 0xFFFFFF00 == 0xA0000100, "dcs", "%s: word %08X: class-A %08X 700 ms into the code (want bits 9..8 = 11), %08X after it (want 01)" % (
                name, w, g_in, g_after))
        elif want:
            ok = op is not None and op <= OPEN_MS and cl is not None and cl <= CLOSE_MS and pre < 0.02 * ref and post < 0.02 * ref
            if op is not None:
                worst_open = max(worst_open, op)
            if cl is not None:
                worst_close = max(worst_close, cl)
            check(ok, "dcs", "%s: word %08X: closed before (peak %.4f), open %s ms after the code came (limit %d), closed %s ms after it went (limit %d), then %.4f" % (
                name, w, pre, "%.0f" % op if op is not None else "never", OPEN_MS, "%.0f" % cl if cl is not None else "never", CLOSE_MS, post))
        else:
            e = max([v for t, v in env(x) if t >= 150] or [1])
            check(e < 0.02 * ref, "dcs", "%s: word %08X: stays closed (speaker peak %.5f = %.1f %% of the open level)" % (name, w, e, 100 * e / ref))
    print("INFO DCS: worst open %.0f ms, worst close %.0f ms" % (worst_open, worst_close))


def group_tsqlbudget():
    """instructions per frame added by the tone squelch in FM-N (mean over 0.25 .. 1.0 s of model time)"""
    base = None
    worst = 0
    for name, w, sig in (("off", None, sig_ctcss(67.0, 500, t0=0)), ("CTCSS 67.0", w7e0b(1, 0), sig_ctcss(67.0, 500, t0=0)),
                         ("DCS 023 N", w7e0b(2, oct_code("023")), sig_dcs(dcs_word(oct_code("023"))))):
        t = [(50.0, w)] if w else []
        a = run_spk(sig, t, 0.25)
        b = run_spk(sig, t, 1.0)
        per = (b[2] - a[2]) / max(b[3] - a[3], 1)
        if base is None:
            base = per
        worst = max(worst, per - base)
        check(per <= 1100 and per - base <= 60, "tsqlbudget", "%s: %.1f instructions per frame in FM-N, %+.1f against the squelch off (limit +60; frame = 5120 cycles, rxcheck limit 1100)" % (
            name, per, per - base))
    print("INFO tone squelch: at most %+.1f instructions per frame on average" % worst)
GROUPS = {"classa": group_classa, "cap": group_cap, "tsql": group_tsql, "dcs": group_dcs, "tsqlbudget": group_tsqlbudget}


def main():
    global RUNNER, IMAGE, TRXIMAGE
    ap = argparse.ArgumentParser()
    ap.add_argument("--group", default="all", choices=list(GROUPS) + ["all"])
    ap.add_argument("--image")
    ap.add_argument("--trximage")
    ap.add_argument("--run")
    a = ap.parse_args()
    if a.image:
        IMAGE = a.image
    if a.trximage:
        TRXIMAGE = a.trximage
    if a.run:
        RUNNER = a.run
    rc = 0
    for g in ([a.group] if a.group != "all" else list(GROUPS)):
        COUNT["pass"] = COUNT["fail"] = 0
        GROUPS[g]()
        print("RESULT %s %s (%d pass, %d fail)" % (g, "PASS" if not COUNT["fail"] else "FAIL", COUNT["pass"], COUNT["fail"]))
        rc |= 1 if COUNT["fail"] else 0
    sys.exit(rc)


if __name__ == "__main__":
    main()
