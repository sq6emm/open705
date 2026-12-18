#!/usr/bin/env python3
"""Checks of the receive features of src/rxfeat.inc (AGC, noise blanker, noise reduction, notches, FM / AM noise
detector and de-emphasis, S-meter extras, speaker route, CPU budget) in the standalone runner. Same method and
helpers as tools/rxcheck.py (one runner process per case, PASS / FAIL lines, exit 1 on failure):

    rxfcheck.py --group GROUP [--image IMG] [--run RUNNER] [-v]       (run in rza1h-dev, see check.sh)

Words are the ones firmware-main sends (main/diag/m_ifdsp.c build(): word 00 line 162, 23 line 170, 24 line 171, 25 w_notch
line 140, 46 line 180) plus our extension word 7E 03 (receive feature switches, src/rxfeat.inc head).

Groups (one summary line each in check.sh):
  agc      ICOM's loop A (ICOM_FINDINGS 8.1 .. 8.3) against a Python model of it: ICOM's table of 16 pairs, steady level over the
           input range, step responses (attack, 40 ms hang, release a / b), CW without hang, AM class, AGC off (base gain), word 00
           bit 9 restart (3 ms of silence), hold; start-up index
  rfgain   word 23 bits 15..8 = ICOM's step attenuator: steps law, the digital fall-back (0.5 dB per step in front of the AGC and the
           meter), capability bit 6 of the 7E 00 reply, state word; the hardware side is tools/pincheck.py group conv
  nb       word 24 (level law, width tables, depth table, average reset) + word 00 bit 14: impulses of the p: stimulus on a weak tone
           in noise, improvement in dB; a strong clean signal is not distorted
  nr       word 46 (share table, steps by mode / level) + word 00 bit 13: SNR gain of a tone in white noise at three levels
  notch    word 00 bit 12 (auto notch, LMS: depth, convergence, loss 300 Hz away) and bit 6 + word 25 (manual notch: magnitude
           clamp, only without the auto notch, depth, widths, loss 300 Hz away, USB and LSB sign rule)
  fm       de-emphasis (7E 03 bit 0) and ICOM's noise value (count of samples above 0.35 x 2.2 / 1.1) for FM and AM (on by default)
  misc     ADC-overload flag (class 9, bit 3), speaker route word 02 and AFOS (low until route 1: board_init no longer raises it)
  budget   instructions per frame of every feature alone and all together (limit 60 % of the 5120-cycle frame)
Exit 1 when a check fails."""
import argparse
import math
import os
import re
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import rxcheck as rc                                # noqa: E402  (the helpers and the words of firmware-main)
from rxcheck import (mode_words, w50, GATE_OPEN, HOLD_OPEN, tones, am_iq, fm_iq, amp, rms, db, thd, check, pmap, tail,
                     COUNT, FS)                     # noqa: E402

FRAME_CYCLES = 5120
BUDGET_PCT = 60.0                                   # total limit, % of the frame
AGC_T = (0.1, 0.2, 0.3, 0.5, 0.8, 1.2, 1.6, 2.0, 2.5, 3.0, 4.0, 5.0, 6.0)   # word 23 byte 0: M_IFDSP.md 4
AFOS = 0x4000000                                    # FLAGS value bit of FLAG13 (board.inc F_AFOS)


# ---------------------------------------------------------------------------------------------
# words
# ---------------------------------------------------------------------------------------------
def w00(agc=1, nb=0, nr=0, anf=0, mn=0):           # m_ifdsp.c build() line 162: base 00400006, bit 8 AGC on
    return 0x00400006 | agc << 8 | nb << 14 | nr << 13 | anf << 12 | mn << 6


def w23(rf=255, idx=7):
    return 0x23000000 | rf << 8 | idx


def w24(level=0x80, width=0x80, depth=7):           # 24 0d ww ll (menu default 24078080)
    return 0x24000000 | depth << 16 | width << 8 | level


def w25(sign, width, v):                            # 25: sign << 23 | width code << 16 | frequency / 5 Hz
    return 0x25000000 | sign << 23 | width << 16 | v


def w46(level):
    return 0x46000000 | level


def w7e(bits):                                      # our extension word: receive feature switches
    return 0x7E030000 | bits


X_DEEMP, X_ROUTE, X_AMNZ, X_OVF, X_NOISE = 1, 2, 4, 8, 16
USB = mode_words("USB", 2)
W27 = 0x27004A00                                    # word 27 byte 0x4A = RXG 1.0 (the CPU model's start-up sequence has 27003700 = -2.6 dB)
USB1 = USB + [W27]
LSB = mode_words("LSB", 2)
AF_T = rc.TEST_AF   # (rxb: 96 with the old AF law) AF level of these tests: ICOM's AGC (src/rxfeat.inc) puts a steady tone at 0.50 .. 0.63 before the AF law (the old one: 0.30), so AF 255
                # (law factor 2.93) clips at 0.95; AF 96 (0.53) leaves headroom for noise peaks and for +70 dB over the AGC knee (the earlier tests used 255)
GOPEN = [w50(AF_T), GATE_OPEN]


# ---------------------------------------------------------------------------------------------
# running
# ---------------------------------------------------------------------------------------------
def run2(iq, words, secs=0.5, extra=(), mem=False, image=None):
    """-> dict x (speaker L), rep (reply words), insns, frames, mem (address -> word, if asked)"""
    fd, dump = tempfile.mkstemp(prefix="rxf_", suffix=".raw")
    os.close(fd)
    memf = dump + ".mem"
    args = [rc.RUNNER, "--image", image or rc.IMAGE, "--cpu", "--cmds", ",".join("%08x" % w for w in words),
            "--txdump", "5:" + dump, "-n", str(int(245.76e6 * secs)), "-q"]
    if iq:
        args += ["--iq", iq]
    if mem:
        args += ["--dump", memf]
    args += list(extra)
    r = subprocess.run(args, capture_output=True, text=True)
    d = open(dump, "rb").read()
    os.unlink(dump)
    n = len(d) // 4
    w = struct.unpack("<%di" % n, d[:n * 4])
    out = {"x": [v / 2.0 ** 31 for v in w[0::2]], "out": r.stdout}
    out["rep"] = [int(m.group(1), 16) for m in re.finditer(r"hsk0=1 mosi ffffffff miso ([0-9a-f]{8})", r.stdout)]
    out["insns"] = int(re.search(r"INSNS=(\d+)", r.stdout).group(1)) if "INSNS=" in r.stdout else 0
    m = re.search(r"^  00462 r\d+\s+w(\d+)", r.stdout, re.M)
    out["frames"] = int(m.group(1)) // 2 if m else 0
    if mem:
        out["mem"] = {}
        if os.path.exists(memf):
            for ln in open(memf):
                a, v = ln.split()
                out["mem"][int(a, 16)] = int(v, 16)
            os.unlink(memf)
    return out


def per_frame(iq, words):
    a = run2(iq, words, 0.25)
    b = run2(iq, words, 0.5)
    return (b["insns"] - a["insns"]) / max(b["frames"] - a["frames"], 1)


def env_ms(x):
    """amplitude per millisecond (rms of 48 samples x sqrt 2) and the peak per millisecond"""
    e, p = [], []
    for i in range(0, len(x) - 47, 48):
        w = x[i:i + 48]
        e.append(math.sqrt(sum(v * v for v in w) / 48.0) * math.sqrt(2))
        p.append(max(abs(v) for v in w))
    return e, p


def mean(v):
    return sum(v) / max(len(v), 1)


def snr_db(x, f):
    """tone-to-rest ratio of x in dB: tone power at f against everything else"""
    pt = amp(x, f) ** 2 / 2
    return 10 * math.log10(pt / max(rms(x) ** 2 - pt, 1e-30))


# ---------------------------------------------------------------------------------------------
# group agc
# ---------------------------------------------------------------------------------------------
#
# ICOM's loop A as a reference model (the program under test must follow it; ICOM_FINDINGS 8.3, [I 124a8d .. 124b8f, 127cde ..]).
# One block = 4 frames. Constants: the 16 (a, b) pairs of ICOM's table DM 0xB2816 read from the data block that is copied into
# src/icom/, attack / smoothing / threshold of the two classes (block 0xB2848), the output factor 0.9448 [I 127cdb]. Only the
# BASE gain is our own calibration [G] (AGC threshold where the earlier AGC's knee was: a -90.3 dBFS tone with word 27 = 0x4A).
# ---------------------------------------------------------------------------------------------
ICOM_DIR = os.path.join(HERE, "..", "src", "icom")
THR, LIM, ATK, CSM = 0.14, (2.0, 1.0), (0.004, 0.0003), (1.0, 0.02)
KNEE_DBFS = -90.3
BASE_G = math.sqrt(2 * THR) / 10 ** (KNEE_DBFS / 20.0)
K_OUT = struct.unpack("<f", struct.pack("<I", 0x3F71DBEA))[0]            # 0.9448 [I 127cdb]


def icom_tab():
    d = open(os.path.join(ICOM_DIR, "015_INIT_L32_0b2816.bin"), "rb").read()
    v = struct.unpack("<32f", d)
    return [(v[2 * i], v[2 * i + 1]) for i in range(16)]


def f32(v):
    return struct.unpack("<f", struct.pack("<I", v))[0]


def agc_model(amp_fn, n, idx=7, cls=0, hang=480, on=True, rfg=1.0):
    """per-frame output amplitude (before the AF law) of ICOM's loop A for an input amplitude amp_fn(frame)"""
    tab = icom_tab()
    a, b = tab[idx]
    sa, sb = tab[15]
    s = d = sqp = 0.0
    hc = 100
    g = BASE_G
    step = 0.0
    out = []
    for k in range(n):
        x = amp_fn(k) * rfg
        xd = amp_fn(k - 24) * rfg
        out.append(xd * g * K_OUT)
        sq = 0.5 * (x * g) ** 2                         # the real IF's square: mean of x^2 = A^2 / 2 (rxf_upw), e = sq[n-1] + sq[n] = A^2
        e = sq + sqp
        sqp = sq
        d += (e - d) * CSM[cls]
        g += step
        if k % 4 == 3:
            if not on:
                s = d = sqp = 0.0
            else:
                t = max(0.0, d * 0.5 - THR)
                if s < t:
                    s += ATK[cls] * min(t - s, LIM[cls])
                    hc = 0
                else:
                    r = s - t
                    if hc < hang:
                        hc += 1
                        s -= r * sa + sb
                    else:
                        s -= r * a + b
                    s = max(s, 0.0)
            step = (BASE_G * 10 ** (-60 * s) - g) / 4
    return out


def ms_means(v):
    return [sum(v[i:i + 48]) / 48.0 for i in range(0, len(v) - 47, 48)]


def vol_of(r):
    return rc.mixgain(AF_T)                         # ICOM's speaker mixer at the test level: fixed factor x law B x 0.99 (gate open, below the limiter)


def dbf(x):
    return 20 * math.log10(max(x, 1e-12))


def agc_step(job):
    """+50 dB step up and down of a tone (USB FIL2, or CW), measured against ICOM's loop A model; (max deviation in dB around the
    down step, around the up step, loud level, hang measured: ms until the output has recovered by 3 dB)"""
    idx, mode, tone, lo, hi, hang = job
    t_up, loud = 700, 400
    t_dn = t_up + loud
    tail_ms = {0: 450, 2: 900}.get(idx, 600)
    secs = (t_dn + tail_ms) / 1000.0 + 0.3
    iq = "t:%g:%g@0:%d;t:%g:%g@%d:%d;t:%g:%g@%d:99999999" % (tone, lo, t_up, tone, hi, t_up, t_dn, tone, lo, t_dn)
    r = run2(iq, mode + [w50(AF_T), GATE_OPEN] + [w23(255, idx), w00(1)], secs, mem=True)
    e, _ = env_ms(r["x"])
    vol = vol_of(r)
    ea = 10 ** (lo / 20.0)
    ha = 10 ** (hi / 20.0)

    def amp_fn(k):
        t = k / 48.0
        return ha if t_up <= t < t_dn else (ea if t >= 0 else 0.0)
    em = [v * vol for v in ms_means(agc_model(amp_fn, int(secs * 48000), idx=idx, hang=hang))]
    e_loud = mean(e[t_up + 150:t_dn - 30])
    k_s = next((k for k in range(t_dn - 40, len(e)) if e[k] < 0.3 * e_loud), None)
    k_m = next((k for k in range(t_dn - 40, len(em)) if em[k] < 0.3 * e_loud), None)
    if k_s is None or k_m is None:
        return None
    # (the 1 ms bins that contain a step edge are left out: the filter's group delay moves the edge by a fraction of a bin)
    sk = 3 if hang else 12                           # CW: the narrow filter (300 .. 1500 Hz) rings for ~10 ms
    dn = [abs(dbf(e[k_s + j]) - dbf(em[k_m + j])) for j in list(range(-30, -2)) + list(range(sk, tail_ms - 40))
          if em[k_m + j] > 0.003 * e_loud and k_s + j < len(e) and k_m + j < len(em)]
    off = k_s - k_m
    up = [abs(dbf(e[k + off]) - dbf(em[k])) for k in range(t_up + sk, t_up + 40) if em[k] > 0.003 * e_loud]
    th = next((j for j in range(sk, tail_ms - 40) if e[k_s + j] > e[k_s + sk] * 10 ** (3 / 20.0)), None)
    thm = next((j for j in range(sk, tail_ms - 40) if em[k_m + j] > em[k_m + sk] * 10 ** (3 / 20.0)), None)
    return dict(dn=max(dn), up=max(up), loud=e_loud, hang_ms=th, hang_model=thm, off=off)


def group_agc():
    USB = USB1
    tab = icom_tab()
    # the table itself: the 32 values of ICOM's block, in the data memory of the program
    r = run2(tones((1000, -60)), USB + GOPEN + [w23(255, 2), w00(1)], 0.3, mem=True)
    got = [f32(r["mem"].get(0xB4100 + i, 0)) for i in range(32)]
    want = [v for p in tab for v in p]
    check(got == want and abs(want[0] - 4.1e-4) < 1e-8 and abs(want[31] - 1.5e-7) < 1e-12, "agc",
          "table AGCAB (DM 0xB4100) holds ICOM's 16 pairs (a, b) of DM 0xB2816: first %.1e / %.1e, last %.1e / %.1e" % (got[0], got[1], got[30], got[31]))
    # start-up value before any word 23 [I 124ecf]: index 2 (the CPU's words have not arrived 20 ms after the start)
    r = run2(None, [w50(AF_T)], 0.08, mem=True)
    a0, b0 = f32(r["mem"].get(0xB4200 + 9, 0)), f32(r["mem"].get(0xB4200 + 10, 0))
    check(abs(a0 - tab[2][0]) < 1e-12 and abs(b0 - tab[2][1]) < 1e-12, "agc", "before any word 23: a = %.2e, b = %.2e (index 2 of the table: %.2e, %.2e) [I 124ecf]" % (a0, b0, tab[2][0], tab[2][1]))
    # word 23 bits 3..0 select the pair (16 indices, bits 7..4 ignored)
    idxs = (0, 7, 13, 15)
    for i, r in zip(idxs, pmap(lambda i: run2(None, USB + [w23(255, i | 0x30)], 0.3, mem=True), idxs)):
        a1, b1 = f32(r["mem"].get(0xB4200 + 9, 0)), f32(r["mem"].get(0xB4200 + 10, 0))
        check(abs(a1 - tab[i][0]) < 1e-12 and abs(b1 - tab[i][1]) < 1e-12, "agc", "word 23 index %d (bits 7..4 = 3 ignored): a = %.2e, b = %.2e = table" % (i, a1, b1))

    # steady level against the model (ICOM: e / 2 = 0.14 + state, output about 0.50 above the knee, rising slowly with the level)
    levels = (-100, -95, -90, -85, -80, -70, -60, -50, -40, -30, -20)
    runs = pmap(lambda L: run2(tones((1000, L)), USB + [w50(AF_T), GATE_OPEN] + [w23(255, 2), w00(1)], 0.7, mem=True), levels)
    a = [amp(tail(r["x"]), 1000) / vol_of(r) for r in runs]
    ms = [sum(agc_model(lambda k, L=L: 10 ** (L / 20.0), 30000, idx=2)[-4800:]) / 4800 for L in levels]
    dev = max(abs(dbf(x) - dbf(y)) for x, y in zip(a, ms))
    check(dev <= 0.6, "agc", "steady 1 kHz tone -100..-20 dBFS: output before the AF law %s; model of ICOM's loop %s; worst difference %.2f dB (<= 0.6)" % (
        " ".join("%.3f" % v for v in a), " ".join("%.3f" % v for v in ms), dev))
    i90, i20 = levels.index(-90), levels.index(-20)
    check(0.46 <= a[i90 + 1] <= 0.56 and a[i20] / a[i90 + 1] <= 1.30 and abs(a[0] / (10 ** (-100 / 20.0) * BASE_G * K_OUT) - 1) < 0.07, "agc",
          "level contract: knee at %.1f dBFS (-100 dBFS: %.3f = gain x input, below the threshold), +5 dB over the knee %.3f (ICOM: about 0.50), +70 dB %.3f (%+.1f dB)" % (
              KNEE_DBFS, a[0], a[i90 + 1], a[i20], dbf(a[i20] / a[i90 + 1])))

    # step responses: attack (output never above the settled level: look-ahead of 24 samples), hang (40 ms), release (a, b of the index)
    jobs = [(0, USB, 1000, -100, -50, 480), (2, USB, 1000, -100, -50, 480), (0, mode_words("CW", 1) + [W27], 0, -100, -50, 0)]
    res = pmap(agc_step, jobs)
    for job, s in zip(jobs, res):
        idx, mode, tone, lo, hi, hang = job
        name = "%s, index %d" % ("CW (no hang)" if hang == 0 else "USB", idx)
        if s is None:
            check(False, "agc", "%s: no step response found" % name)
            continue
        T = 1.0 / (12000 * tab[idx][0])
        check(s["dn"] <= 2.0 and s["up"] <= 2.0, "agc", "%s, %d dB step down / up (%d / %d dBFS tone): output against ICOM's loop A model within %.2f dB after the "
              "down step (release a = %.1e, b = %.1e per block, exponential part %.2f s) and %.2f dB around the up step (both <= 2.0)" % (
                  name, hi - lo, hi, lo, s["dn"], tab[idx][0], tab[idx][1], T, s["up"]))
    s_ssb, s_cw = res[0], res[2]
    ok = all(s["hang_ms"] is not None and s["hang_model"] is not None and abs(s["hang_ms"] - s["hang_model"]) <= 3 for s in (s_ssb, s_cw))
    # (20) -20 (was -25): the -6 dB CW classes are narrower, their group delay adds ~2 ms to the CW recovery
    check(ok and s_ssb["hang_ms"] >= 40 and s_cw["hang_ms"] <= s_ssb["hang_ms"] - 20, "agc",
          "hang: USB, index 0: the output has recovered by 3 dB %s ms after the down step (model %s; ICOM: a fixed 40 ms of near-hold, then the release), "
          "CW %s ms (model %s; no hang: 0 blocks, mode codes 02 / 03) [I 126714]" % (s_ssb["hang_ms"], s_ssb["hang_model"], s_cw["hang_ms"], s_cw["hang_model"]))

    # AM: class 1 (detector smoothing 0.02, attack 0.0003 x min(.., 1.0)): the carrier's steady level against the model
    amw = mode_words("AM", 1) + [W27, w50(AF_T), GATE_OPEN]
    lv = (-100, -80, -60, -40)
    runs = pmap(lambda L: run2(am_iq(L, 1000, 0.5), amw + [w23(255, 2), w00(1)], 0.8, mem=True), lv)
    got = [amp(tail(r["x"]), 1000) / vol_of(r) for r in runs]

    def am_amp(L):
        return lambda k: 10 ** (L / 20.0) * (1 + 0.5 * math.cos(2 * math.pi * 1000 * k / FS))
    mod = []
    for L in lv:
        o = agc_model(am_amp(L), 38400, idx=2, cls=1)[-9600:]
        mod.append((max(o) - min(o)) / 2)                       # the audio is the AC part of the output (m x carrier x gain x 0.9448)
    dev = max(abs(dbf(x) - dbf(y)) for x, y in zip(got, mod))
    check(dev <= 1.2, "agc", "AM 50 %% at 1 kHz, carrier %s dBFS: audio %s, model of class 1 %s: worst difference %.2f dB (<= 1.2)" % (
        lv, " ".join("%.3f" % v for v in got), " ".join("%.3f" % v for v in mod), dev))

    # AGC off (word 00 bit 8 = 0): the base gain, linear [I 124ab1]
    offl = (-120, -110, -100, -95)
    runs = pmap(lambda L: run2(tones((1000, L)), USB + [w50(AF_T), GATE_OPEN] + [w23(255, 0), w00(0)], 0.7, mem=True), offl)
    a = [amp(tail(r["x"]), 1000) / vol_of(r) for r in runs]
    want = [10 ** (L / 20.0) * BASE_G * K_OUT for L in offl]
    dev = max(abs(dbf(x) - dbf(y)) for x, y in zip(a, want))
    check(dev <= 0.5, "agc", "AGC off: tones %s dBFS give %s before the AF law, want input x base gain x 0.9448 = %s (worst %.2f dB <= 0.5)" % (
        offl, " ".join("%.4f" % v for v in a), " ".join("%.4f" % v for v in want), dev))
    strong = tail(run2(tones((1000, -60)), USB + [w50(AF_T), GATE_OPEN] + [w23(255, 0), w00(0)], 0.7)["x"])
    check(max(abs(v) for v in strong) >= 0.99 * rc.limit(1), "agc", "AGC off, a -60 dBFS tone clips at ICOM's speaker limiter (peak %.3f, limit %.3f): the gain stays fixed" % (max(abs(v) for v in strong), rc.limit(1)))

    # word 00 bit 9 (one-shot restart): 36 blocks (3 ms) of silence, then the AGC starts from state 0 = the base gain [I 1263cb .. 124f01]
    iq = "t:1000:-50"
    r = run2(iq, USB + [w50(AF_T), GATE_OPEN] + [w23(255, 7), w00(1)], 0.9, mem=True, extra=["--tcmd", "500:%08x" % (w00(1) | 0x200)])
    e, p = env_ms(r["x"])
    e_ref = mean(e[300:400])
    # the gap: from the first ms that leaves the settled level until three ms in a row are back within 10 %. In between the input is zero
    # (3 ms) and everything that could come out amplified by the base gain is cleared (the delay line, the filters); then the AGC
    # starts from state 0 and, thanks to the look-ahead, without a burst
    k1 = next((k for k in range(420, len(e)) if abs(e[k] - e_ref) > 0.15 * e_ref), None)
    k2 = next((k for k in range(k1 + 1, len(e) - 3) if all(abs(e[k + i] - e_ref) <= 0.1 * e_ref for i in range(3))), None) if k1 else None
    dur = (k2 - k1) if k2 else None
    quiet = min(e[k1:k2]) if k2 else 1.0
    burst = max(p[k1:k2 + 3]) if k2 else 9.9
    check(dur is not None and 3 <= dur <= 8 and quiet < 0.02 * e_ref and burst <= 1.25 * max(p[300:400]), "agc",
          "word 00 bit 9: the output is silent for %s ms (ICOM: 36 blocks = 3 ms of zeroed input), quietest ms %.4f against the settled %.3f, "
          "then the AGC restarts from state 0 without a burst: peak %.2f against the settled %.2f" % (dur, quiet, e_ref, burst, max(p[300:400])))
    # and the state: after the restart the AGC is at its steady state again (the restart cleared it, the loop found it again)
    s_r = f32(r["mem"].get(0xB4200, 0))
    check(0.02 < s_r < 0.06, "agc", "after the restart the state is %.4f again (steady state of a -50 dBFS tone: about 0.033)" % s_r)
    # hold (word 01 bit 0) zeroes the state unless word 00 bit 7 is set [I 124abc, 124bc0]
    hs = pmap(lambda w00x: run2(iq, USB + [w50(AF_T), GATE_OPEN] + [w23(255, 7), w00x, HOLD_OPEN], 0.7, mem=True), (w00(1), w00(1) | 0x80))
    s_h = [f32(r["mem"].get(0xB4200, 0)) for r in hs]
    check(s_h[0] == 0.0 and s_h[1] > 0.01, "agc", "hold: AGC state %.4f with the hold bit, %.4f when word 00 bit 7 makes hold ineffective" % (s_h[0], s_h[1]))


# ---------------------------------------------------------------------------------------------
# group rfgain: word 23 bits 15..8 = ICOM's step attenuator; dsp_rx without it: the digital fall-back, reported
# ---------------------------------------------------------------------------------------------
RFG_STATE = 0xB4021                                  # rxfeat.inc: bit 0 = digital fall-back, bit 1 = hardware attenuator driven, 15..8 steps


def rf_steps(rr):
    """trunc((255 - rr) x 0.48235) in single precision [I 124a31 .. 124a3e]"""
    return int(f32(struct.unpack("<I", struct.pack("<f", f32(0x3EF6F6F9) * float(255 - rr)))[0]))


def cap_of(rep):
    c = [r for r in rep if r >> 24 == 0xFE and (r >> 16) & 0xFF == 0x4F]
    return c[-1] if c else None


def group_rfgain():
    USB = USB1
    rrs = (255, 254, 200, 128, 100, 1, 0)
    runs = pmap(lambda rr: run2(None, USB + [w23(rr, 2)], 0.3, mem=True), rrs)
    got = [(r["mem"].get(RFG_STATE, 0) >> 8) & 0xFF for r in runs]
    want = [rf_steps(rr) for rr in rrs]
    check(got == want and want[0] == 0 and want[-1] == 123, "rfgain",
          "word 23 byte 1 = rr -> step attenuator steps = trunc((255 - rr) x 0.48235) = 0..123 [I 124a31]: rr %s -> %s (state word RFG_STATE 0x%X)" % (rrs, got, RFG_STATE))
    check(all(r["mem"].get(RFG_STATE, 0) & 1 for r in runs), "rfgain", "dsp_rx: the state word says digital fall-back (bit 0) for every setting")
    # the digital fall-back: 0.5 dB per step in front of the AGC; AGC off, so the attenuation is directly visible
    sel = (255, 200, 150, 100)
    runs = pmap(lambda rr: run2(tones((1000, -90)), USB + [w50(AF_T), GATE_OPEN] + [w23(rr, 0), w00(0)], 0.7, mem=True), sel)
    a = [amp(tail(r["x"]), 1000) / vol_of(r) for r in runs]
    d = [dbf(a[i] / a[0]) + 0.5 * rf_steps(sel[i]) for i in range(len(sel))]
    check(max(abs(v) for v in d) <= 0.25, "rfgain", "AGC off, -90 dBFS tone: output at RF gain %s = %s: attenuation %s dB against 0.5 dB x steps %s (differences %s, <= 0.25)" % (
        sel, " ".join("%.4f" % v for v in a), " ".join("%.2f" % -dbf(a[i] / a[0]) for i in range(len(sel))), [rf_steps(r) for r in sel],
        " ".join("%+.2f" % v for v in d)))
    # AGC on: above the knee the AGC makes up for the attenuation, below it the output follows the RF gain
    hi = pmap(lambda rr: amp(tail(run2(tones((1000, -50)), USB + [w50(AF_T), GATE_OPEN] + [w23(rr, 2), w00(1)], 0.7)["x"]), 1000), (255, 200))
    lo = pmap(lambda rr: amp(tail(run2(tones((1000, -105)), USB + [w50(AF_T), GATE_OPEN] + [w23(rr, 2), w00(1)], 0.7)["x"]), 1000), (255, 200))
    check(abs(dbf(hi[1] / hi[0])) <= 0.5 and abs(dbf(lo[1] / lo[0]) + 0.5 * rf_steps(200)) <= 0.3, "rfgain",
          "AGC on, RF gain 255 -> 200 (%d steps = %.1f dB): -50 dBFS tone %+.2f dB (AGC compensates, <= 0.5), -105 dBFS tone %+.2f dB (below the knee, follows: %.1f +- 0.3)" % (
              rf_steps(200), 0.5 * rf_steps(200), dbf(hi[1] / hi[0]), dbf(lo[1] / lo[0]), -0.5 * rf_steps(200)))
    # the S-meter reads the attenuated signal (ICOM: only the automatic part of the attenuation is compensated, not the RF gain)

    def field(rr):
        rep = run2(tones((1000, -60)), USB + [w50(AF_T), GATE_OPEN] + [w23(rr, 2), w00(1)], 0.6)["rep"]
        f = [(r >> 16) & 0x3FF for r in rep if r >> 28 in (1, 9)]
        return mean(f[-20:])
    f0, f1 = pmap(field, (255, 200))
    check(abs((f0 - f1) - 5.08 * 0.5 * rf_steps(200)) <= 12, "rfgain", "S-meter field of a -60 dBFS tone: %.0f at RF gain 255, %.0f at 200: %.0f steps lower (5.08 steps per dB x %.1f dB = %.0f, +- 12)" % (
        f0, f1, f0 - f1, 0.5 * rf_steps(200), 5.08 * 0.5 * rf_steps(200)))
    # the capability bit 6 of the 7E 00 reply: RF gain is the digital fall-back (dsp_rx), not in dsp_conv (attenuator driven)
    rx = run2(None, [0x7E000000], 0.5)["rep"]
    cv = run2(None, [0x7E000000], 0.5, image=os.path.join(os.path.dirname(rc.IMAGE), "dsp_conv_ic553.bin"))["rep"]
    check(cap_of(rx) is not None and cap_of(rx) & 0x40 and cap_of(cv) is not None and not cap_of(cv) & 0x40, "rfgain",
          "7E 00 reply: dsp_rx %s (bit 6 = RF gain is the digital fall-back), dsp_conv %s (bit 6 clear: step attenuator driven)" % (
              "%08x" % cap_of(rx) if cap_of(rx) else None, "%08x" % cap_of(cv) if cap_of(cv) else None))
    # dsp_conv: no digital attenuation (the hardware does it), the state word says so
    r = run2(tones((1000, -90)), USB + [w50(AF_T), GATE_OPEN] + [w23(200, 0), w00(0)], 0.5, mem=True, image=os.path.join(os.path.dirname(rc.IMAGE), "dsp_conv_ic553.bin"))
    st = r["mem"].get(RFG_STATE, 0)
    check(st & 3 == 2 and (st >> 8) & 0xFF == rf_steps(200), "rfgain", "dsp_conv: state word %08x: hardware attenuator driven (bit 1), steps %d, no digital fall-back (bit 0 clear)" % (st, (st >> 8) & 0xFF))


# ---------------------------------------------------------------------------------------------
# group nb
# ---------------------------------------------------------------------------------------------
def nb_run(on, iq, depth=7, level=0x80, width=0x80, secs=1.4):
    # the AGC is fast (index 0): the impulses before word 00 arrives (the first 0.2 s) pinned it, it must have recovered
    words = USB + GOPEN + [w23(255, 0), w24(level, width, depth), w00(1, nb=on)]
    return tail(run2(iq, words, secs)["x"], 14400)


NB_AVG_A, NB_K_A, NB_W_A, NB_G_A, NB_T_A = 0xB400D, 0xB400E, 0xB4010, 0xB4011, 0xB4234         # rxfeat.inc
NR_MIX_A, LMS_NR_MU, LMS_ANF_MU, F_MNE_A, MN_B1_A = 0xB401A, 0xB4037, 0xB4047, 0xB4020, 0xB4015


def mem1(words, secs=0.3, iq=None):
    return run2(iq, USB + GOPEN + words, secs, mem=True)["mem"]


def group_nb():
    # ICOM's word 24 [I 126ca0 -> 129742, 129786..129794, 1297b3..129815]: level law, width tables, depth table, average reset
    def law(ll):
        return (255 - ll) * (4.0 / 255) + 3.0
    lv = (0, 128, 255)
    ms = pmap(lambda ll: mem1([w24(ll, 0x80, 7)]), lv)
    got = [f32(m.get(NB_K_A, 0)) for m in ms]
    check(all(abs(g - law(ll)) < 1e-3 for g, ll in zip(got, lv)) and abs(got[0] - 7.0) < 1e-3 and abs(got[2] - 3.0) < 1e-3, "nb",
          "level byte 0 / 128 / 255 -> threshold factor %s = (255 - ll) x 4/255 + 3.0 (7.0 .. 3.0) [I 12975c]" % " ".join("%.3f" % g for g in got))
    wws = (0, 0x40, 0x80, 0xC0, 255)
    ms = pmap(lambda ww: mem1([w24(0x80, ww, 7)]), wws)
    p = [10 ** (ww / 128.0 - 1) for ww in wws]
    wl = [m.get(NB_W_A, 0) for m in ms]
    tt = [f32(m.get(NB_T_A, 0)) for m in ms]
    check(wl == [int(5 * x + 2) for x in p] and wl[0] == 2 and wl[2] == 7 and wl[4] == 51 and all(abs(t - 2 / (1 + 96 * x)) < 1e-5 for t, x in zip(tt, p)), "nb",
          "width byte 0 / 64 / 128 / 192 / 255: blank length %s = trunc(5 p + 2), averaging coefficient %s = 2 / (1 + 96 p), p = 10^(ww / 128 - 1) [I 1297ef..129815]" % (
              wl, " ".join("%.4f" % t for t in tt)))
    ds = (0, 1, 4, 8, 9)
    ms = pmap(lambda d: mem1([w24(0x80, 0x80, d)]), ds)
    gl = [f32(m.get(NB_G_A, 0)) for m in ms]
    want = [10 ** (-(d + 1) / 2.0) for d in ds[:-1]] + [0.0]
    check(all(abs(a - b) <= 1e-4 * max(b, 1e-3) + 1e-9 for a, b in zip(gl, want)), "nb", "depth 0 / 1 / 4 / 8 / 9: gain during the blanking %s = -10 dB x (d + 1), 9 = full blanking (0) [I 129742]" % " ".join("%.3g" % g for g in gl))
    m = mem1([w24(0x80, 0x80, 4), 0x24000000 | 12 << 16 | 0x8080])
    check(abs(f32(m.get(NB_G_A, 0)) - 10 ** (-2.5)) <= 1e-6, "nb", "depth 12 (> 9) is ignored: the gain stays at the last valid depth (%.3g)" % f32(m.get(NB_G_A, 0)))
    m = mem1([w24(), w00(1, nb=1)])
    check(f32(m.get(NB_AVG_A, 0x3F800000)) == 0.0 and NB_AVG_A in m or f32(m.get(NB_AVG_A, 0x3F800000)) == 0.0, "nb",
          "word 00 bit 14 changing resets the running average to 0 (no input: stays 0): %g [I 1298fc..129904]" % f32(m.get(NB_AVG_A, 0x3F800000)))

    # weak tone (-70 dBFS) + noise (-75 dBFS rms over 48 kHz) + 200 impulses per second of -20 dBFS on I
    iq = tones((1000, -70)) + ";n:-75;p:5:-20"
    off, on = pmap(lambda o: nb_run(o, iq), (0, 1))
    s0, s1 = snr_db(off, 1000), snr_db(on, 1000)
    s_ref = s0
    check(s1 - s0 >= 10, "nb", "impulses 200/s at -20 dBFS on a -70 dBFS tone in noise: tone-to-rest %.1f dB without, %.1f dB with NB: +%.1f dB (>= 10)" % (s0, s1, s1 - s0))
    # the same, 3 samples wide
    iq3 = tones((1000, -70)) + ";n:-75;p:5:-20:3"
    off, on = pmap(lambda o: nb_run(o, iq3), (0, 1))
    s0, s1 = snr_db(off, 1000), snr_db(on, 1000)
    check(s1 - s0 >= 10, "nb", "same, impulses 3 samples wide: %.1f dB without, %.1f dB with NB: +%.1f dB (>= 10)" % (s0, s1, s1 - s0))
    # depth 0 = -10 dB (ICOM: the blanked samples are multiplied by 0.316), 9 = full blanking: the improvement grows with the depth
    x0, x9 = pmap(lambda d: nb_run(1, iq, depth=d), (0, 9))
    i0, i9 = snr_db(x0, 1000) - s_ref, snr_db(x9, 1000) - s_ref
    check(i0 >= 3 and i9 >= i0 + 5, "nb", "depth 0 (-10 dB): improvement %+.1f dB (>= 3), depth 9 (full blanking) %+.1f dB (>= depth 0 + 5)" % (i0, i9))
    # a strong clean signal: -30 dBFS tone, no impulses: level and distortion unchanged
    iqc = tones((1000, -30))
    off, on = pmap(lambda o: nb_run(o, iqc), (0, 1))
    check(abs(db(amp(on, 1000)) - db(amp(off, 1000))) <= 0.3, "nb", "clean -30 dBFS tone: level %.3f with NB, %.3f without (%+.2f dB, want +- 0.3)" % (
        amp(on, 1000), amp(off, 1000), db(amp(on, 1000)) - db(amp(off, 1000))))
    check(thd(on, 1000) <= thd(off, 1000) + 0.005, "nb", "clean tone: distortion + noise %.2f %% with NB, %.2f %% without (+0.5 %% at most)" % (100 * thd(on, 1000), 100 * thd(off, 1000)))
    # a strong signal in noise (two tones + noise at -50 dBFS): not blanked (tone ratio unchanged within 1 dB)
    iqs = tones((1000, -30), (1700, -34)) + ";n:-60"
    off, on = pmap(lambda o: nb_run(o, iqs), (0, 1))
    d = snr_db(on, 1000) - snr_db(off, 1000)
    check(abs(d) <= 1.0, "nb", "strong two-tone signal in noise: tone-to-rest %+.2f dB with NB (want +- 1)" % d)
    # off by default: the word 24 alone does nothing
    r = tail(run2(iq, USB + GOPEN + [w23(255, 0), w24(255, 255, 15), w00(1)], 1.4)["x"], 14400)
    check(abs(snr_db(r, 1000) - s_ref) <= 1.0, "nb", "word 24 without word 00 bit 14: no effect")


# ---------------------------------------------------------------------------------------------
# group nr
# ---------------------------------------------------------------------------------------------
def nr_run(on, level, tone_db, noise_db, secs=1.0, f=1000):
    iq = ("t:%g:%g;" % (f, tone_db) if tone_db is not None else "") + "n:%g" % noise_db
    words = USB + GOPEN + [w23(255, 2), w46(level), w00(1, nr=on)]
    return tail(run2(iq, words, secs)["x"], 19200)


def group_nr():
    # ICOM's word 46 [I 126fff -> 129999, 1299ae..129a3e]: bits 3..0 -> share of the unprocessed signal; the step of the adaptive filter by the
    # RX mode (CW / RTTY: 0.08, else 0.16) [I 129c46..129c77] and by the level (12, 13: 0.25; 14, 15: 0.35)
    sh = [1.0, 0.75, 0.625, 0.5, 0.375, 0.25, 0.1875, 0.125, 0.0625, 0, 0, 0, 0, 0, 0, 0]
    lv = tuple(range(16))
    ms = pmap(lambda l: mem1([w46(l | 0x30), w00(1, nr=1)]), lv)
    got = [f32(m.get(NR_MIX_A, 0)) for m in ms]
    check(all(abs(g - (1 - s)) < 1e-6 for g, s in zip(got, sh)), "nr", "word 46 bits 3..0 (bits 7..4 ignored): share of the enhanced signal %s = 1 - ICOM's unprocessed share 1 / 0.75 / 0.625 / .. / 0.0625 / 0" % " ".join("%.4g" % g for g in got))
    mus = [f32(m.get(LMS_NR_MU, 0)) for m in ms]
    k_nr = 0.125                                        # [G] our 48-tap filter against ICOM's 8 / 32 taps (src/rxfeat.inc xf_nrmu)
    want = [0.16 * k_nr] * 12 + [0.25 * k_nr, 0.25 * k_nr, 0.35 * k_nr, 0.35 * k_nr]
    check(all(abs(a - b) < 1e-6 for a, b in zip(mus, want)), "nr", "USB: step of the NR filter by level 0..15 = %s = %.3f x ICOM's 0.16 / 0.25 (from 12) / 0.35 (from 14)" % (" ".join("%.4f" % v for v in mus), k_nr))
    cw = mode_words("CW", 1)
    ms = pmap(lambda l: run2(None, cw + GOPEN + [w46(l), w00(1, nr=1)], 0.3, mem=True)["mem"], (0, 8, 13))
    mus = [f32(m.get(LMS_NR_MU, 0)) for m in ms]
    check(all(abs(a - b) < 1e-6 for a, b in zip(mus, (0.08 * k_nr, 0.08 * k_nr, 0.25 * k_nr))), "nr", "CW (RX code 02): step %s for levels 0 / 8 / 13 = %.3f x ICOM's 0.08 / 0.08 / 0.25" % (" ".join("%.4f" % v for v in mus), k_nr))
    m = mem1([w00(1, anf=1)])
    check(abs(f32(m.get(LMS_ANF_MU, 0)) - 0.05 * 0.4) < 1e-6, "nr", "auto notch alone: step %.4f = 0.4 x ICOM's 0.05 [I 129c02..129c23; factor 0.4 for our 64 taps, G]" % f32(m.get(LMS_ANF_MU, 0)))
    cases = [(-106, -90), (-100, -90), (-94, -90)]     # tone, noise (rms over 48 kHz; in the 2.4 kHz pass band 13 dB less): 30 dB lower than the earlier tests, below the AGC knee (ICOM's AGC acts on noise peaks: pumping)
    jobs = [(tone, noise, on, lv) for tone, noise in cases for on, lv in ((0, 0), (1, 8), (1, 15))]
    xs = dict(zip(jobs, pmap(lambda j: nr_run(j[2], j[3], j[0], j[1]), jobs)))
    for tone, noise in cases:
        x0 = xs[(tone, noise, 0, 0)]
        s0 = snr_db(x0, 1000)
        for lv, want in ((8, 3.0), (15, 3.0)):               # level 15: ICOM's step is 2.2 x larger (0.35 against 0.16): faster, noisier
            x1 = xs[(tone, noise, 1, lv)]
            s1 = snr_db(x1, 1000)
            loss = db(amp(x1, 1000)) - db(amp(x0, 1000))
            check(s1 - s0 >= want and loss >= -2.5, "nr", "tone %d dBFS, noise %d dBFS (in-band SNR %.1f dB), level %d: SNR %.1f -> %.1f dB (+%.1f, want >= %.0f), tone level %+.1f dB (>= -2.5)" % (
                tone, noise, s0 + 0, lv, s0, s1, s1 - s0, want, loss))
    # strong clean tone: level loss and distortion
    iq = tones((1000, -40))
    words = USB + GOPEN + [w23(255, 2), w46(15)]
    off = tail(run2(iq, words + [w00(1)], 0.7)["x"])
    on = tail(run2(iq, words + [w00(1, nr=1)], 0.7)["x"])
    check(db(amp(on, 1000)) - db(amp(off, 1000)) >= -1.0 and thd(on, 1000) <= 0.03, "nr", "clean tone, level 15: %+.2f dB (>= -1), distortion + noise %.2f %% (<= 3)" % (
        db(amp(on, 1000)) - db(amp(off, 1000)), 100 * thd(on, 1000)))
    # noise only: the noise is reduced (a gate-like effect is what NR is for)
    n0, n1 = pmap(lambda o: nr_run(o, 15, None, -90), (0, 1))
    check(db(rms(n1)) - db(rms(n0)) <= -3, "nr", "noise only, level 15: %+.1f dB (<= -3)" % (db(rms(n1)) - db(rms(n0))))
    # default off: word 46 alone does nothing
    a = tail(run2(tones((1000, -100)) + ";n:-90", USB + GOPEN + [w23(255, 2), w46(15), w00(1)], 1.0)["x"], 19200)
    check(abs(snr_db(a, 1000) - snr_db(xs[(-100, -90, 0, 0)], 1000)) <= 0.5, "nr", "word 46 without word 00 bit 13: no effect")


# ---------------------------------------------------------------------------------------------
# group notch
# ---------------------------------------------------------------------------------------------
def group_notch():
    # ICOM's word 25 [I 126cb6 -> 129597, 1296dd..129704]: magnitude = bits 9..0 clamped at 1020; the notch runs only with word 00 bit 6 = 1 and bit 12 = 0
    m1020, m1023 = pmap(lambda v: mem1([w25(0, 1, v)]), (1020, 1023))
    check(m1020.get(MN_B1_A, 0) == m1023.get(MN_B1_A, 1) and m1020.get(MN_B1_A, 0) != 0, "notch",
          "word 25 magnitude 1023 acts as 1020 (5100 Hz; coefficient b1 %08x for both) [I 1295c7]" % m1020.get(MN_B1_A, 0))
    a, b, c = pmap(lambda w: mem1([w25(0, 1, 300), w]).get(F_MNE_A, 0), (w00(1, mn=1), w00(1, mn=1, anf=1), w00(1, mn=0)))
    check((a, b, c) == (1, 0, 0), "notch", "manual notch effective (word 00 bit 6) = %d; with the auto notch on as well (bit 12) = %d, bit 6 clear = %d: the manual notch runs only while bit 12 = 0" % (a, b, c))
    # --- manual notch, USB: pos 128 = 1500 Hz = word 2501012c (width 1)
    base = USB + GOPEN + [w23(255, 2)]

    def mn(f, on, word=0x2501012C, mode=USB, sgn=1, secs=0.7):
        w = mode + GOPEN + [w23(255, 2), word, w00(1, mn=on)]
        return amp(tail(run2(tones((sgn * f, -40)), w, secs)["x"]), f)
    fs = (1500, 1800, 1200, 1000, 2000)
    res = pmap(lambda f: (mn(f, 0), mn(f, 1)), fs)
    d = {f: db(b / a) for f, (a, b) in zip(fs, res)}
    check(d[1500] <= -40, "notch", "manual notch USB 1500 Hz (2501012C): carrier at 1500 Hz %.1f dB (<= -40)" % d[1500])
    check(d[1800] >= -0.5 and d[1200] >= -0.5, "notch", "manual notch: 300 Hz away %+.2f / %+.2f dB (>= -0.5); 500 Hz away %+.2f / %+.2f dB" % (d[1800], d[1200], d[1000], d[2000]))
    # widths: -3 dB at +-B/2 (code 0 NAR 40 Hz, 1 MID 80 Hz, 2 WIDE 160 Hz)
    for code, B in ((0, 40), (1, 80), (2, 160)):
        word = 0x25000000 | code << 16 | 0x12C
        offs = (B // 2, B * 2)
        r = pmap(lambda o: (mn(1500 + o, 0, word), mn(1500 + o, 1, word)), offs)
        dd = [db(b / a) for a, b in r]
        check(-5.0 <= dd[0] <= -1.5 and dd[1] >= -1.0, "notch", "width code %d (%d Hz): at +-%d Hz %.1f dB (-5..-1.5), at +-%d Hz %.1f dB (>= -1)" % (code, B, offs[0], dd[0], offs[1], dd[1]))
    # frequency steps of 5 Hz: pos 64 = 220 Hz is below the audio band; a tone at 900 Hz = v 180 = 0x0B4
    a, b = mn(900, 0, 0x250100B4), mn(900, 1, 0x250100B4)
    check(db(b / a) <= -40, "notch", "word 250100B4 = 900 Hz: carrier %.1f dB (<= -40)" % db(b / a))
    # LSB: the sign bit is the normal-side flag: 25 81 012C is +1500 Hz; IF tone at -1500 Hz is audio 1500 Hz
    a, b = mn(1500, 0, 0x2581012C, LSB, -1), mn(1500, 1, 0x2581012C, LSB, -1)
    check(db(b / a) <= -40, "notch", "LSB, word 2581012C: carrier %.1f dB (<= -40)" % db(b / a))
    # a word for a negative frequency (USB, position 0: 258100D0) places no notch in the audio band
    a, b = mn(1500, 0, 0x258100D0), mn(1500, 1, 0x258100D0)
    check(abs(db(b / a)) <= 0.3, "notch", "word 258100D0 (-1040 Hz): 1500 Hz tone %+.2f dB (no notch in the band)" % db(b / a))
    # --- auto notch
    noise = ";n:-90"
    off, on = pmap(lambda o: tail(run2(tones((1200, -50)) + noise, USB + GOPEN + [w23(255, 2), w00(1, anf=o)], 1.2)["x"], 9600), (0, 1))
    check(db(amp(on, 1200) / amp(off, 1200)) <= -25, "notch", "auto notch: steady 1200 Hz carrier %.1f dB (<= -25)" % db(amp(on, 1200) / amp(off, 1200)))
    # convergence: the carrier appears at 800 ms
    r = run2("t:1200:-50@800:99999999" + noise, USB + GOPEN + [w23(255, 2), w00(1, anf=1)], 2.0)
    e = []
    x = r["x"]
    for i in range(0, len(x) - 239, 240):               # 5 ms windows
        w = x[i:i + 240]
        e.append(math.sqrt(sum(v * v for v in w) / 240) * math.sqrt(2))
    k0 = next((k for k in range(100, len(e)) if e[k] > 0.1), None)
    if k0 is None:
        check(False, "notch", "auto notch convergence: no carrier onset found")
    else:
        e_max = max(e[k0:k0 + 4])
        k1 = next((k for k in range(k0, len(e)) if e[k] < e_max / 10), None)
        t = (k1 - k0) * 5 if k1 is not None else None
        check(t is not None and t <= 150, "notch", "auto notch convergence: carrier -20 dB after %s ms (<= 150), start %.3f" % (t, e_max))
    # an LMS predictor removes every steady tone: a second carrier 300 Hz away (-20 dB) is notched too (INFO); what must pass is
    # everything that is not a steady tone (the noise-only check below)
    two = tones((1200, -50), (1500, -70)) + noise
    on2 = tail(run2(two, USB + GOPEN + [w23(255, 2), w00(1, anf=1)], 1.5)["x"], 9600)
    off2 = tail(run2(two, USB + GOPEN + [w23(255, 2), w00(1, anf=0)], 1.5)["x"], 9600)
    print("INFO auto notch: a steady second carrier 300 Hz away (-20 dB) is notched too: %+.1f dB; first carrier %.1f dB" % (db(amp(on2, 1500) / amp(off2, 1500)), db(amp(on2, 1200) / amp(off2, 1200))))
    # speech-like broadband noise + weak tone is not mangled: noise only, level change small
    n0, n1 = pmap(lambda o: tail(run2("n:-90", USB + GOPEN + [w23(255, 2), w00(1, anf=o)], 1.0)["x"], 9600), (0, 1))
    check(abs(db(rms(n1) / rms(n0))) <= 1.0, "notch", "auto notch on noise only: level %+.2f dB (want +- 1)" % db(rms(n1) / rms(n0)))
    # off by default: word 25 and nothing else
    a = amp(tail(run2(tones((1500, -40)), base + [0x2501012C, w00(1)], 0.7)["x"]), 1500)
    b = amp(tail(run2(tones((1500, -40)), base + [w00(1)], 0.7)["x"]), 1500)
    check(abs(db(a / b)) <= 0.1, "notch", "word 25 without word 00 bit 6: no effect")


# ---------------------------------------------------------------------------------------------
# group fm
# ---------------------------------------------------------------------------------------------
def noise_bytes(rep):
    return [r & 0xFF for r in rep if (r >> 28) in (1, 9) and (r >> 26) & 3 == 2]


def noise_mean(rep, n=30):
    b = noise_bytes(rep)[-n:]
    return mean(b) if b else -1


def group_fm():
    fmw = mode_words("FM", 1) + GOPEN
    # --- de-emphasis (7E 03 bit 0): 750 us one-pole, unity gain at 1 kHz (rxfeat.inc, [G])
    tau = 750e-6
    want = {f: -10 * math.log10((1 + (2 * math.pi * f * tau) ** 2) / (1 + (2 * math.pi * 1000 * tau) ** 2)) for f in (300, 1000, 3000)}

    def resp(f, on):
        return amp(tail(run2(fm_iq(-40, f, 2000), fmw + ([w7e(X_DEEMP)] if on else []), 0.5)["x"]), f)
    r0 = pmap(lambda f: resp(f, 0), (300, 1000, 3000))
    r1 = pmap(lambda f: resp(f, 1), (300, 1000, 3000))
    for f, a, b in zip((300, 1000, 3000), r0, r1):
        rel0 = db(a) - db(r0[1])
        rel1 = db(b) - db(r1[1])
        # (25S) the FM audio has a 300 Hz high-pass (dsp_rx.asm s_fm, -3 dB at 300 Hz) with or without the de-emphasis: "flat" means
        # within 1 dB of that high-pass, and the de-emphasis is judged by its own effect, rel1 - rel0
        hp = -10 * math.log10(1 + (300.0 / f) ** 4)
        check(abs(rel0 - hp) <= 1.0 and abs(rel1 - rel0 - want[f]) <= 1.5, "fm", "FM 2 kHz deviation, %d Hz: %+.1f dB without (300 Hz high-pass %+.1f); de-emphasis %+.1f dB (750 us: %+.1f +- 1.5)" % (f, rel0, hp, rel1 - rel0, want[f]))
    check(abs(db(r1[1]) - db(r0[1])) <= 0.5, "fm", "de-emphasis keeps 1 kHz: %.3f against %.3f" % (r1[1], r0[1]))

    # --- noise value as ICOM's [I 12b95b .. 12b9d2]: of the last 96 samples the number whose high-passed demodulator output exceeds
    # 0.35, x 2.2 in FM-class modes (x 1.1 otherwise), truncated. The high pass (3 kHz, 2nd order) and the scale of our discriminator
    # (0.30 at 5 kHz deviation) are [G]: ICOM's filter b4a9d and scale are not known. Noise n: at -40 dBFS (rms over 48 kHz).
    fm_set = {int(2.2 * k) for k in range(97)}
    for fil, name, bw, pmin in ((1, "FIL1 15 kHz", 15.0, 80), (2, "FIL2 10 kHz", 10.0, 15), (3, "FIL3 7 kHz", 7.0, 8)):
        words = mode_words("FM", fil) + GOPEN
        nb_in = -40 - 10 * math.log10(48.0 / bw)          # noise in the IF window, dBFS
        carr = list(range(-60, -19, 5))
        jobs = [None] + carr
        runs = pmap(lambda c: run2(("t:0:%d;" % c if c is not None else "") + "n:-40", words, 0.6)["rep"], jobs)
        res = [noise_mean(r) for r in runs]
        pure, curve = res[0], res[1:]
        cnr = [c - nb_in for c in carr]
        allb = [b for r in runs for b in noise_bytes(r)]
        check(pure >= pmin and bool(allb) and all(b in fm_set for b in allb) and max(allb) <= 211, "fm",
              "FM %s: pure noise reads %.1f (>= %d); every byte is trunc(2.2 k), k = 0..96 (%d bytes, max %d)" % (name, pure, pmin, len(allb), max(allb) if allb else -1))
        hi = [v for c, v in zip(cnr, curve) if c >= 15]
        check(curve[0] >= 0.5 * pure and all(v <= 2 for v in hi) and curve[0] > hi[0] + 5, "fm", "FM %s: the count falls with the carrier (carrier - noise in the IF window -> noise byte): %s" % (
            name, " ".join("%+.0f:%.0f" % (c, v) for c, v in zip(cnr, curve))))
    # no signal at all: no sample exceeds 0.35: 0
    r = run2(None, fmw, 0.5)
    check(noise_mean(r["rep"]) == 0 and bool(noise_bytes(r["rep"])), "fm", "no input signal: noise byte %.0f (the discriminator output is 0)" % noise_mean(r["rep"]))
    # modulated carrier, 1 kHz at 3 kHz deviation, +25 dB: quiet
    r = run2(fm_iq(-25, 1000, 3000) + ";n:-45", mode_words("FM", 1) + GOPEN, 0.6)
    check(noise_mean(r["rep"]) <= 3, "fm", "FM 1 kHz / 3 kHz deviation, carrier 20 dB above the noise: noise byte %.1f (<= 3)" % noise_mean(r["rep"]))
    # --- AM has noise words too (ICOM: x 1.1): on by default (7E 03 bit 2), off with the bit clear
    amw = mode_words("AM", 1) + GOPEN
    r = run2("t:0:-40;n:-70", amw + [w7e(X_NOISE)], 0.5)
    # (the class bits 10 are in every AM status word [I 126683..12681d]; without the measurement the noise byte and the sequence byte are 0)
    c1 = [x for x in r["rep"] if (x >> 28) in (1, 9)]
    check(bool(c1) and not any(x & 0xFFFF for x in c1[-20:]), "fm", "AM, 7E 03 with bit 2 clear: no noise measurement (noise byte and sequence 0 in every word)")
    r = run2("t:0:-40;n:-70", amw, 0.5)
    # every AM status word carries the mode class 10 (ICOM: class bits in every mode [I 126683.. 12681d]; firmware-main reads the noise byte
    # of such a word, m_ifdsp.c reply())
    c1 = [x for x in r["rep"] if (x >> 28) in (1, 9)]
    check(bool(c1) and all((x >> 26) & 3 == 2 for x in c1[-20:]), "fm", "AM: every status word carries the mode class 10")
    check(bool(noise_bytes(r["rep"])), "fm", "AM, default: noise-sample words are sent (%d)" % len(noise_bytes(r["rep"])))
    am_set = {int(1.1 * k) for k in range(97)}
    for fil in (1, 2):
        words = mode_words("AM", fil) + GOPEN
        # a weak carrier with noise at the audio's full level: the AGC brings the noise up to its own level: some counts; strong carrier: none
        jobs = [None, -70, -50, -30]
        runs = pmap(lambda c: run2(("t:0:%d;" % c if c is not None else "") + "n:-60", words, 0.6)["rep"], jobs)
        res = [noise_mean(r) for r in runs]
        allb = [b for r in runs for b in noise_bytes(r)]
        check(bool(allb) and all(b in am_set for b in allb) and max(allb) <= 105 and res[-1] <= res[0] + 0.5, "fm",
              "AM FIL%d noise value: every byte is trunc(1.1 k), k = 0..96 (%d bytes, max %d); no carrier / -70 / -50 / -30 dBFS in noise -60: %s" % (
                  fil, len(allb), max(allb) if allb else -1, " ".join("%.1f" % v for v in res)))


# ---------------------------------------------------------------------------------------------
# group misc: OVF, route
# ---------------------------------------------------------------------------------------------
def group_misc():
    def classes(r):
        return {x >> 28 for x in r["rep"]}
    for flag, name in ((0, "off"), (X_OVF, "on")):
        hot = run2(tones((1000, -0.3)), USB + GOPEN + ([w7e(flag)] if flag else []), 0.4)
        cool = run2(tones((1000, -6)), USB + GOPEN + ([w7e(flag)] if flag else []), 0.4)
        h9, c9 = 9 in classes(hot), 9 in classes(cool)
        # ICOM's rule (src/wfm.inc: low byte 0xFF of DFR_WFM slot 0, tools/wfmcheck.py group ovf) replaced the old IF threshold:
        # the IF level never raises class 9, with or without the 7E 03 bit 3
        check(not h9 and not c9, "misc", "ADC overload, 7E 03 bit 3 %s: -0.3 dBFS IF tone gives class 9 %s, -6 dBFS tone %s (want no: not an IF rule any more)" % (
            name, "yes" if h9 else "no", "yes" if c9 else "no"))
    # route: word 02 bits 9..8 and AFOS (FLAG13), with --pinlog

    def afos(words, secs=0.3):
        out = run2(None, USB + GOPEN + words, secs, extra=["--pinlog"])["out"]
        ev = [(int(m.group(1), 16) >> 26) & 1 for m in re.finditer(r"^PIN \d+ FLAGS=([0-9a-f]+)", out, re.M)]
        return [b for i, b in enumerate(ev) if i == 0 or b != ev[i - 1]]           # the AFOS transitions
    base = afos([])
    # ICOM's default word 02 is 02000000 = route 0 = amplifier shut down: AFOS is low from board_init on and rises only with the
    # CPU's own route 1 word (the model's start-up sequence has 020001A0) [I 126274 .. 127b34]; no 7E 03 word needed any more
    check(base == [0, 1], "misc", "AFOS (FLAG13) is low from the start and goes high once, with the start-up sequence's word 02 route 1 (transitions %s)" % base)
    early = afos([], 0.09)
    check(early == [0], "misc", "after the codec set-up and before any word 02 (90 ms) AFOS is still low (board_init no longer raises it): transitions %s" % early)
    ro = afos([0x020002A0, 0x020001A0, 0x020003A0, 0x020000A0, 0x020001A0])
    check(ro[len(base):] == [0, 1, 0, 1] and ro[:len(base)] == base, "misc",
          "route 2 / 1 / 3 / 0 / 1 gives AFOS low / high / low / (low) / high with no 7E 03 word (ICOM 0x126274: only route 1 raises it); transitions %s" % ro)
    ro = afos([w7e(0), 0x020002A0, 0x020001A0])
    check(ro[len(base):] == [0, 1], "misc", "7E 03 bit 1 clear has no effect on the route word: transitions %s" % ro)


# ---------------------------------------------------------------------------------------------
# group budget
# ---------------------------------------------------------------------------------------------
def group_budget():
    imp = tones((1000, -50)) + ";n:-70;p:5:-30"
    cases = []
    base_am = mode_words("AM", 1) + GOPEN
    base_usb = USB + GOPEN
    am_iq_ = am_iq(-40, 1000, 0.5)
    feat = [("AGC", [w00(1)]), ("NB", [w24(), w00(0, nb=1)]), ("NR", [w46(15), w00(0, nr=1)]), ("auto notch", [w00(0, anf=1)]),
            ("manual notch", [0x2501012C, w00(0, mn=1)]), ("ADC overload", [w7e(X_OVF), w00(0)])]
    ref = {}
    for tag, base, iq in (("AM", base_am, am_iq_), ("USB", base_usb, imp)):
        ref[tag] = per_frame(iq, base + [w23(255, 7), w00(0)])
    results = {}
    jobs = []
    for tag, base, iq in (("AM", base_am, am_iq_), ("USB", base_usb, imp)):
        for name, w in feat:
            jobs.append((tag, base, iq, name, w))
        jobs.append((tag, base, iq, "all", [w23(255, 7), w24(), w46(15), 0x2501012C, w7e(X_OVF), w00(1, 1, 1, 1, 1)]))
    fmb = mode_words("FM", 1) + GOPEN
    fmi = fm_iq(-40, 1000, 3000) + ";n:-45"
    ref["FM"] = per_frame(fmi, fmb + [w7e(0), w00(0)])
    for name, w in (("de-emphasis", [w7e(X_DEEMP)]), ("noise detector", [w7e(X_NOISE)]), ("FM extras together", [w7e(X_DEEMP | X_NOISE | X_OVF)])):
        jobs.append(("FM", fmb, fmi, name, w + [w00(0)]))
    jobs.append(("FM", fmb, fmi, "all", [w7e(X_DEEMP | X_NOISE | X_OVF), w24(), w46(15), 0x2501012C, w00(1, 1, 1, 1, 1)]))
    jobs.append(("AM", base_am, am_iq_, "AM noise word", [w7e(X_AMNZ | X_NOISE), w00(0)]))
    vals = pmap(lambda j: per_frame(j[2], j[1] + j[4]), jobs)
    worst = 0.0
    for j, v in zip(jobs, vals):
        tag, name = j[0], j[3]
        d = v - ref[tag]
        results[(tag, name)] = (v, d)
        if name == "all":
            worst = max(worst, v)
        print("INFO %-4s %-20s %7.0f insns/frame  %+7.0f against %.0f  (%.1f %% of the frame, feature %.1f %%)" % (tag, name, v, d, ref[tag], v / FRAME_CYCLES * 100, d / FRAME_CYCLES * 100))
    for tag in ("AM", "USB", "FM"):
        v, d = results[(tag, "all")]
        check(v <= FRAME_CYCLES * BUDGET_PCT / 100, "budget", "%s with every feature on: %.0f instructions per frame = %.1f %% of %d cycles (limit %.0f %%)" % (
            tag, v, v / FRAME_CYCLES * 100, FRAME_CYCLES, BUDGET_PCT))
    print("INFO worst all-features case %.0f instructions per frame = %.1f %% of the frame" % (worst, worst / FRAME_CYCLES * 100))


GROUPS = {"agc": group_agc, "rfgain": group_rfgain, "nb": group_nb, "nr": group_nr, "notch": group_notch, "fm": group_fm, "misc": group_misc, "budget": group_budget}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--group", choices=list(GROUPS) + ["all"])
    ap.add_argument("--image")
    ap.add_argument("--run")
    ap.add_argument("-v", action="store_true")
    a = ap.parse_args()
    if a.image:
        rc.IMAGE = a.image
    if a.run:
        rc.RUNNER = a.run
    if not a.group:
        ap.error("--group")
    rcode = 0
    for g in (list(GROUPS) if a.group == "all" else [a.group]):
        COUNT["pass"] = COUNT["fail"] = 0
        GROUPS[g]()
        print("RESULT %s %s (%d pass, %d fail)" % (g, "PASS" if not COUNT["fail"] else "FAIL", COUNT["pass"], COUNT["fail"]))
        rcode |= 1 if COUNT["fail"] else 0
    sys.exit(rcode)


if __name__ == "__main__":
    main()
