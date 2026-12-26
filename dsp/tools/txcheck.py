#!/usr/bin/env python3
"""Transmit-path checks of the IF-DSP program (src/tx.inc, variant dsp_trx) in the standalone runner (no radio).

    txcheck.py --group GROUP [--image IMG] [--rximage IMG] [--run RUNNER] [-v]       (run in rza1h-dev, see check.sh)

Method (as rxcheck.py): one run of sharc_run_iq per case. The runner boots the image (HLE), its model of the main CPU's
link sends firmware-main's start-up words and then the timed words of the case (--tcmd MS:HEX, model time; the start-up
list is over after about 166 ms), synthetic sources go into the receive nets (--netin 7:... = IC251 SDTO, the microphone,
R slot; 0:... = IC301 SDTO, USB MOD, R slot; 11:... = DCR_PLAY from the CPU, L / R), and the transmit IF (net 4 = SPORT2 A
= DFX_TXIF, slot 0 = I, slot 1 = Q [I 12e4ac -> b2991 / b2995]) and the speaker (net 5) are dumped (--netdump). z = I + jQ is
analysed in Python (Hann-windowed single-bin DFTs, an FFT for spectra). Units: 0.70087 = 0.70795 x 0.99 is ICOM's full drive
(src/tx.inc head); a mic tone of amplitude a (fraction of the ADC range) at mic gain g gives a single side band of amplitude
a x 4 x 0.70087 x g / 128 [I 128ecb, 12e53c] (limited to 0.999 x 0.70087). Every case boots afresh, so every first transmission
has ICOM's 490-block hold-off (40.8 ms of exact zero) before the 22 ms ramp (word 00 bit 4): windows start later than before.

Groups (one summary line each in check.sh):
  ssb      USB and LSB: unwanted side band and carrier suppression, pass band per TX bandwidth setting (word 22 bits 3..0)
  cw       keyed carrier (word 00 bit 16, ICOM's linear rise / fall steps), key-click spectrum, side tone to TONE_ST (word 43 / 50 / 22)
  am       carrier level, modulation depth
  fm       peak deviation of FM and FM-N from the IQ phase, ICOM's pre-emphasis, constant envelope 0.37733
  keying   word 00 bit 4 ramp (22 ms up, 3.5 / 8 ms down, AM 182 ms), hold-off after a word 22 change, bits 23 + 22 together, TXFS drop,
           CW rise / fall tables, side-tone envelope tables, class-0 bits 25 / 15, TONE_ST
  ctcss    CTCSS encoder: tone table of word 61, level 0.1 / 0.1397, bit 20, in FM / FM-N / SSB
  vox      VOX detector (class-0 bit 5) from the microphone, anti-VOX (bit 4) from the speaker, thresholds of word 57
  data     7E 02 01 (CPU audio into the modulator) and 7E 02 02 (CPU baseband IQ): transparency, limiter, mm / xx words
  alc      output against mic gain and input level, never above full drive, compressor and the class-2 meter
  switch   RX -> TX -> RX: envelope on net 4, ramps from / to exactly zero, no burst, speaker, FLAG lines, status class
  safety   dsp_rx (TX_ENABLE = 0): transmit words change nothing (pin log, IOP report, net 4, speaker)
  txbw     (23U) the SSB low pass after the limiter (7E 06): mask for 2400 / 2100 Hz (alone and in the chain), LSB, over-drive without
           splatter and without the after-modulator ceiling limiter acting (E5F)
  blank    (23U) the start-of-key microphone blank: a key-up step never reaches the limiter, E5D after the blank, the RF zero for 50 / 100 ms
  limiter  (23S) the microphone DC block and the peak limiter into the modulator: DC -> no carrier, full-scale sine -> no clipping, THD,
           the debug words E59..5C, the 7E 02 03 test tone bit for bit as 23Q
  budget   instructions per frame in every transmit mode
  gate     (23W) codec headroom + make-up (x 2.0 after the codec, +12 dB mic amp), the noise gate (7E 07, default on at -50 dBFS, -15 dB,
           1 ms / 50 ms), the mic-release mute (7E 07 bit 1), no clipping and no fixed-point overflow at any make-up / mic gain
  eq       (23W) transmit equalizer (7E 08) and receive equalizer (7E 09): flat = bit-exact bypass, response vs the RBJ design at
           +-10 dB, +10 dB on every band still limited (E5F 1.0), SSB mask with the high shelf +10 dB, the USB AF (digi) path untouched
  cessb    (27E, GitHub issue 12) Controlled Envelope SSB (src/cessb.inc, 7E 0E mm dd): |z| never above the SSB ceiling under stress (two-tone,
           speech bursts, a whistle +10 dB, the key-up transient after the blank) with tx_alc idle (E5F 1.0); talk power on the real speech
           fixture (hts1a) >= +3 dB at the same ceiling; splatter / opposite side band; a steady tone without a gain limit cycle; CESSB off and
           every non-voice path (USB-D, 7E 02 01 / 03, CW, AM, FM) bit for bit; the look-ahead latency; changes while keyed; readbacks E7F..E81
Mic stimuli on net 7 (SPORT3 B, the codec's SDTO) are given at the level AFTER the 23W make-up (= the 23U codec scale): run() injects
them MKUP (6.02 dB) lower, as the codec at +12 dB delivers them; run(..., mic_raw=True) injects the raw level.
Exit 1 when a check fails."""
import argparse
import cmath
import math
import os
import re
import struct
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
TREE = os.path.dirname(HERE)
OUT = os.path.join(os.path.dirname(TREE), "out", "ifdsp")
FS = 48000.0
RXA_MIX = 3.0 * (0.03 * 51 / 255.0 + 1.8 * (51 / 255.0) ** 3) * 0.99   # speaker mixer gain at word 50 AF byte 0x33, route 1 (dsp_rx.asm, package rxa)
FULL = 0.70087                                    # full drive in units of the 24-bit word range: 0.70795 [I 12e53c] x 0.99 [I 125973]
SHIFT = 2500                                       # window_of() start offset: the first transmission of a run has the hold-off (1960 frames) + 22 ms ramp
EXTRA_S = 0.07                                     # every run is this much longer so that the shifted windows still fit
CWK = 0.37733 * FULL                               # CW / FM envelope [I 12ee02, 12ee75: 0x3ec18937]
SSB_LIM = CWK                                      # (23) SSB / data limiter ceiling: PEP = the CW carrier (coordinator 2026-12-09); AM keeps 0.999 x FULL
# (23S) microphone conditioning (src/tx.inc HPX1 / AGENV): a one-pole DC block on the microphone (-3 dB at 100 Hz) and a peak limiter
# into the modulator for the mic mix (7E 02 00 xx): |audio| <= T = -3 dB of the mode's full scale (SSB: of the PEP ceiling 0.37733)
HP_A = math.exp(-2 * math.pi * 100.0 / FS)
HP_G = (1 + HP_A) / 2
LIM_T = 0.70795                                    # AM / FM: audio peak into the modulator (AM m = 0.71, FM 0.71 x the rated deviation)
LIM_T_SSB = 0.63096 * 0.37733                      # SSB: audio peak (= |z| / FULL of a single tone); (23U) -4 dB of the PEP ceiling (23S: 0.70795, -3 dB)
MKUP = 2.0                                         # (23W) digital make-up after the codec (IC251 02 = 04, +12 dB): mic stimuli are rescaled by it in run()
LIM_Z_SSB = LIM_T_SSB * FULL                       # = 0.18722: a single tone's |z| at the limiter's target


def hp1(f):
    """|H(f)| of the DC block: (1 + a) / 2 (1 - z^-1) / (1 - a z^-1)"""
    z1 = cmath.exp(-2j * math.pi * f / FS)
    return abs(HP_G * (1 - z1) / (1 - HP_A * z1))
RUNNER = os.path.join(OUT, "sharc_run_iq")
IMAGE = os.path.join(OUT, "rx", "dsp_trx_ic553.bin")
RXIMAGE = os.path.join(OUT, "rx", "dsp_rx_ic553.bin")
BUDGET_MAX = 2500                                  # instructions per transmit frame; the core has 5120 cycles per frame
COUNT = {"pass": 0, "fail": 0}
VERBOSE = False


def check(ok, name, detail):
    COUNT["pass" if ok else "fail"] += 1
    print("%s %s: %s" % ("PASS" if ok else "FAIL", name, detail))
    sys.stdout.flush()
    return ok


def pmap(fn, items):
    with ThreadPoolExecutor(max_workers=max(1, min(8, os.cpu_count() or 1))) as ex:
        return list(ex.map(fn, items))


# ---------------------------------------------------------------------------------------------
# firmware-main's words (dsp_mock.md 9.1; the layout is that of main/diag/m_ifdsp.c / M_IFDSP.md)
# ---------------------------------------------------------------------------------------------
def w22(code, tbw=0x13):
    """word 22: TX mode byte, RX mode byte, bits 5..4 = 01 and TX bandwidth (13 = WIDE 100..2900, 19 = MID 300..2700)"""
    return 0x22000000 | code << 16 | code << 8 | tbw


def w58(mic=0x80, usb=0):
    return 0x58000000 | usb << 16 | mic


def w43(pitch):
    return 0x43000000 | (((pitch - 300) // 5) & 0x7F) << 8


def w50(side, beep=0x80, af=0x33):
    return 0x50000000 | beep << 16 | side << 8 | af


W_TX = 0x00800512                  # bit 23 TX; bit 1 USB MOD muted (MIC path), as dsp_mock.md 9.1
W_TX_USB = 0x00800514              # USB MOD path (MIC muted)
W_RX = 0x00400106                  # firmware-main's receive word (bit 8 AGC on); the start-up word 00400306 has the one-shot restart bit 9: 3 ms of silence [I 1263cb]
W_KEYDN, W_KEYUP = 0x00a10516, 0x00800516      # CW key down / up (dsp_mock.md 9.1: 00a10516 / 00800516)
T_SET, T_TX = 200.0, 215.0         # model time (ms): the set-up words, the TX word (after the start-up list)
M_USB, M_LSB, M_CW, M_CWR, M_RTTY, M_RTTYR, M_AM, M_FMN, M_FM, M_DV = 0, 1, 2, 3, 4, 5, 0x0A, 0x0B, 0x0C, 0x10


# ---------------------------------------------------------------------------------------------
# running
# ---------------------------------------------------------------------------------------------
class Res:
    pass


def mic_spec(spec, k=MKUP):
    """(23W) a net-7 stimulus given at the level after the make-up -> the codec word level (every ';' part: the last ':' field before
    an '@' is the level in dB)"""
    out = []
    for part in spec.split(";"):
        head, at, tail = part.partition("@")
        f = head.split(":")
        f[-1] = "%.6g" % (float(f[-1]) - 20 * math.log10(k))
        out.append(":".join(f) + at + tail)
    return ";".join(out)


def run(tcmd, netin=(), secs=0.5, image=None, dumps=(4, 5), pin=False, extra=(), env=None, mic_raw=False):
    """tcmd = [(ms, word)], netin = [(net, spec)] -> Res(net = {n: [int32]}, out = stdout, replies, insns, frames, pins)"""
    d = tempfile.mkdtemp(prefix="tx_")
    args = [RUNNER, "--image", image or IMAGE, "--cpu", "-n", str(int(245.76e6 * (secs + EXTRA_S))), "-q"]
    if tcmd:
        args += ["--tcmd", ",".join("%g:%08x" % (ms, w) for ms, w in tcmd)]
    for n, spec in netin:
        args += ["--netin", "%d:%s" % (n, mic_spec(spec) if n == 7 and not mic_raw else spec)]
    for n in dumps:
        args += ["--netdump", "%d:%s/n%d" % (n, d, n)]
    if pin:
        args += ["--pinlog"]
    args += list(extra)
    r = subprocess.run(args, capture_output=True, text=True, env=dict(os.environ, **env) if env else None)
    res = Res()
    res.out = r.stdout
    res.net = {}
    for n in dumps:
        p = "%s/n%d" % (d, n)
        b = open(p, "rb").read()
        os.unlink(p)
        res.net[n] = struct.unpack("<%di" % (len(b) // 4), b)
    os.rmdir(d)
    res.replies = [(int(m.group(1)), int(m.group(2), 16)) for m in re.finditer(r"CPU\s+(\d+) hsk0=1 mosi ffffffff miso ([0-9a-f]{8})", r.stdout)]
    m = re.search(r"INSNS=(\d+)", r.stdout)
    res.insns = int(m.group(1)) if m else 0
    m = re.search(r"CYCLES=(\d+)", r.stdout)
    res.cycles = int(m.group(1)) if m else 0
    m = re.search(r"SPORT2A tx words (\d+)", r.stdout)
    res.frames = int(m.group(1)) // 2 if m else 0
    res.pins = [(int(m.group(1)), int(m.group(2), 16)) for m in re.finditer(r"^PIN (\d+) FLAGS=([0-9a-f]+)", r.stdout, re.M)]
    # direction-write states (src/pin_hook.h PINDIR): (cycle, flags, len)
    res.dirs = [(int(m.group(1)), int(m.group(2), 16), int(m.group(3))) for m in
                re.finditer(r"^PINDIR (\d+) FLAGS=([0-9a-f]+) SYSCTL=[0-9a-f]+ PC=[0-9a-f]+ LEN=(\d+)", r.stdout, re.M)]
    res.iop = {m.group(1): (int(m.group(2)), int(m.group(3)), int(m.group(4), 16)) for m in
               re.finditer(r"^  ([0-9a-f]{5}) r(\d+)\s+w(\d+)\s+= ([0-9a-f]{8})", r.stdout, re.M)}
    res.dw = {int(m.group(1), 16): [int(x, 16) for x in m.group(2).split()] for m in
              re.finditer(r"^DW ([0-9a-f]+):((?: [0-9a-f]{8})+)", r.stdout, re.M)}
    return res


def iq(res, net=4):
    """z = I + jQ of a dumped transmit net: L (first word) = Q, R = I (23; fpga/SPEC.md 4.2: ICOM's program, USB = R + jL at +f)"""
    w = res.net[net]
    n = len(w) // 2
    return [complex(w[2 * k + 1], w[2 * k]) / 2.0 ** 31 for k in range(n)]


def mono(res, net=5, ch=0):
    return [v / 2.0 ** 31 for v in res.net[net][ch::2]]


def settings(code, tbw=0x13, mic=0x80, usb=0, extra=()):
    return [(T_SET, w22(code, tbw)), (T_SET, w58(mic, usb))] + [(T_SET, w) for w in extra]


# ---------------------------------------------------------------------------------------------
# analysis
# ---------------------------------------------------------------------------------------------
def camp(z, f, w=None):
    """amplitude of the complex exponential at f Hz (Hann window): a z = A exp(j 2 pi f n / fs) gives A"""
    n = len(z)
    if n == 0:
        return 0.0
    if w is None:
        w = [0.5 - 0.5 * math.cos(2 * math.pi * i / n) for i in range(n)]
    r = cmath.exp(-2j * math.pi * f / FS)
    p = 1.0 + 0j
    s = 0j
    for i in range(n):
        s += z[i] * w[i] * p
        p *= r
    return abs(s) / sum(w)


def camp_multi(z, fs_list):
    n = len(z)
    w = [0.5 - 0.5 * math.cos(2 * math.pi * i / n) for i in range(n)]
    return [camp(z, f, w) for f in fs_list]


def db(v):
    return 20 * math.log10(max(v, 1e-12))


def fft(x):
    n = len(x)
    if n == 1:
        return list(x)
    ev, od = fft(x[0::2]), fft(x[1::2])
    t = [cmath.exp(-2j * math.pi * k / n) * od[k] for k in range(n // 2)]
    return [ev[k] + t[k] for k in range(n // 2)] + [ev[k] - t[k] for k in range(n // 2)]


def window_of(z, start, n):
    return z[start + SHIFT:start + SHIFT + n]


def rms(x):
    return math.sqrt(sum(abs(v) ** 2 for v in x) / max(len(x), 1))


def tones_r(*tl):
    return ";".join("r:%g:%g" % t for t in tl)


def tx_on_frames(z):
    """frame index of the first non-zero word, or None"""
    for i, v in enumerate(z):
        if v != 0:
            return i
    return None


# ---------------------------------------------------------------------------------------------
# group ssb
# ---------------------------------------------------------------------------------------------
SSB_TONES = (350, 700, 1100, 1700, 2000, 2300)        # (23U: 2650 -> 2000: the 2400 Hz low pass after the limiter takes 2650 Hz down by ~20 dB)
TONE_DB = -40.0                                    # per tone (23S: was -36): 6 x 0.01 x 4 = 0.24 < the limiter target 0.267 (audio), so the levels stay linear
MIC_K = 4.0 * FULL                                 # a tone of amplitude a at mic gain 128: a x 4 [I 128ecb] x 0.70087


def ssb_case(mode, tbw=0x13, tones=SSB_TONES, secs=0.45):
    res = run(settings(mode, tbw) + [(T_TX, W_TX)], [(7, tones_r(*[(f, TONE_DB) for f in tones]))], secs)
    z = iq(res)
    return window_of(z, 3000, 8192)


def group_ssb():
    a = 10 ** (TONE_DB / 20) * MIC_K              # expected output amplitude of one tone at mic gain 128 (0.7 x a x 4.3478 / 0.7)
    cases = [("USB", M_USB), ("LSB", M_LSB)]
    zs = pmap(lambda c: ssb_case(c[1]), cases)
    for (name, mode), z in zip(cases, zs):
        sgn = 1 if mode == M_USB else -1
        want = camp_multi(z, [sgn * f for f in SSB_TONES])
        unw = camp_multi(z, [-sgn * f for f in SSB_TONES])
        sup = [db(w) - db(u) for w, u in zip(want, unw)]
        car = db(camp(z, 0.0)) - db(min(want))
        lvl = [db(w) - db(a * hp1(f) * lpf_h(f)) for w, f in zip(want, SSB_TONES)]   # (23S) x the DC block, (23U) x the 2400 Hz low pass (default)
        check(min(sup) >= 55, "ssb", "%s unwanted side band: suppression %s dB (want >= 55)" % (
            name, " ".join("%.1f" % s for s in sup)))
        check(car <= -60, "ssb", "%s carrier (0 Hz) %.1f dB below the weakest wanted tone (want <= -60)" % (name, car))
        check(all(abs(l) <= 0.15 for l in lvl[1:4]) and all(abs(l) <= 1.0 for l in lvl[4:5]), "ssb", "%s wanted tones %s dB against 0.70087 x 4 x mic x gain / 128 [I 128ecb, 12e53c] (want +-0.15 dB between 700 and 1700 Hz)" % (
            name, " ".join("%+.2f" % l for l in lvl)))
    # pass band against the TX bandwidth bits: (name, tbw, low cut, high cut) from dsp_mock.md 9.1
    bands = [("WIDE 13 (100..2900)", 0x13, 100, 2900), ("MID 19 (300..2700)", 0x19, 300, 2700),
             ("16 (200..2800)", 0x16, 200, 2800), ("1F (500..2900)", 0x1F, 500, 2900), ("10 (100..2500)", 0x10, 100, 2500)]
    probes = lambda lo, hi: [lo * 0.5, lo, lo * 2, 1000.0, (lo + hi) / 2.0, hi / 1.3, hi, hi * 1.3]
    for name, tbw, lo, hi in bands:
        fl = sorted(set(round(f) for f in probes(lo, hi)))
        res = run(settings(M_USB, tbw, extra=[w7e06(5, 0)]) + [(T_TX, W_TX)], [(7, tones_r(*[(f, -40) for f in fl]))], 0.45)   # (23U) the low pass off: ICOM's band pass alone
        z = window_of(iq(res), 3000, 8192)
        lv = [v / hp1(f) for v, f in zip(camp_multi(z, fl), fl)]     # (23S) the band pass alone: the DC block (one pole, 100 Hz) taken out
        ref = max(lv)
        rel = {f: db(v) - db(ref) for f, v in zip(fl, lv)}
        ok = True
        for f in fl:
            if f == round(lo) or f == round(hi):
                ok &= -5.0 <= rel[f] <= -1.0              # the edge: -3 dB (Butterworth)
            elif f < lo * 0.6 or f > hi * 1.25:
                ok &= rel[f] <= -9.0 if f > hi else rel[f] <= -12.0
            elif lo * 1.9 < f < hi / 1.25:
                ok &= rel[f] >= -1.5
        check(ok, "ssb", "TX bandwidth %s: levels against the strongest tone %s (edges -3 dB, 2 x low cut / inside >= -1.5, outside <= -12 low / -9 high)" % (
            name, " ".join("%d:%+.1f" % (f, rel[f]) for f in fl)))



# ---------------------------------------------------------------------------------------------
# group cw
# ---------------------------------------------------------------------------------------------
def keyed(words_extra, dots, t0=250.0, dot=25.0):
    """tcmd list: TX on, `dots` key-down / key-up pairs of `dot` ms starting at t0"""
    t = [(T_TX, W_TX if False else 0x00800516)]
    for k in range(dots):
        t.append((t0 + 2 * k * dot, W_KEYDN))
        t.append((t0 + (2 * k + 1) * dot, W_KEYUP))
    return t


def spectrum_split(z, f_edge):
    """share of the power at |f| > f_edge, against a steady full-drive carrier through the same window (dB), and the
    highest line outside against the carrier line (dB)"""
    n = len(z)
    w = [0.5 - 0.5 * math.cos(2 * math.pi * i / n) for i in range(n)]
    Z = fft([z[i] * w[i] for i in range(n)])
    ref = (FULL * sum(w)) ** 2                      # carrier line
    tot_ref = FULL ** 2 * sum(v * v for v in w) * n  # steady carrier, sum |Z|^2
    pw = 0.0
    top = 0.0
    for k in range(n):
        f = (k if k < n // 2 else k - n) * FS / n
        if abs(f) > f_edge:
            pw += abs(Z[k]) ** 2
            top = max(top, abs(Z[k]) ** 2)
    return 10 * math.log10(max(pw, 1e-30) / tot_ref), 10 * math.log10(max(top, 1e-30) / ref)


CLK = (-46.0, -54.0, -54.0, -64.0)                 # key-click limits: measured -50.6 / -58.7 / -58.2 / -69.5 dB (ICOM's 5.8 ms linear edges)


def trunc7(b):
    """ICOM's side-tone level: trunc(0.7 x byte) / 255 x 6.0 (float32 0.7) [I 12a7f0..12a805, 12a58f]"""
    import struct
    f07 = struct.unpack("<f", struct.pack("<f", 0.7))[0]
    return int(struct.unpack("<f", struct.pack("<f", b * f07))[0]) / 255.0 * 6.0


def group_cw():
    # word 22 = 22xx..13: bits 5..4 = 01: rise step 2.854e-3, fall step 5.208e-3 per sample (linear) [I b8d88 + 1, b8d90 + 1]
    res = run(settings(M_CW, extra=[w43(600), w50(0x20)]) + keyed([], 8), [], 0.75)
    z = iq(res)
    env = [abs(v) for v in z]
    # rise time of the first key-down: 10 % .. 90 % of the CW carrier level 0.37733 x 0.70087 [I 12ee02, 12e53c]
    t10 = next(i for i, v in enumerate(env) if v >= 0.1 * CWK)
    t90 = next(i for i, v in enumerate(env) if v >= 0.9 * CWK)
    rise = (t90 - t10) / 48.0
    want = 0.8 / 2.8541663e-3 / 48.0
    check(abs(rise - want) <= 0.05, "cw", "rise time 10..90 %% = %.2f ms (ICOM's linear step 2.854e-3 per sample: %.2f ms)" % (rise, want))
    t100 = next(i for i, v in enumerate(env) if v >= 0.998 * CWK)
    check(abs(env[t100 + 300] - CWK) <= 0.0003 and max(env) <= CWK * 1.0001, "cw", "carrier reaches %.5f (0.37733 x 0.70087 = %.5f [I 12ee02, 12e53c]), max %.5f" % (env[t100 + 300], CWK, max(env)))
    check(all(abs(v.imag) == 0.0 for v in z), "cw", "carrier on slot 0 (I) only, slot 1 (Q) = 0 at every frame: carrier at the dial frequency [I 12ee02]")
    # fall time of the first key-up: 90 % .. 10 %
    f90 = next(i for i in range(t100, len(env)) if env[i] < 0.9 * CWK)
    f10 = next(i for i in range(f90, len(env)) if env[i] < 0.1 * CWK)
    fall, wantf = (f10 - f90) / 48.0, 0.8 / 5.2083333e-3 / 48.0
    check(abs(fall - wantf) <= 0.05, "cw", "fall time 90..10 %% = %.2f ms (ICOM's step 5.208e-3 per sample: %.2f ms)" % (fall, wantf))
    # key up between dots: exactly zero
    ups = [i for i in range(t100 + 1000, len(env)) if env[i] == 0.0]
    check(len(ups) > 2000, "cw", "key up: %d frames of exact zero between the dots" % len(ups))
    # key-click spectrum: the 8 dots, 16384 frames from the first key-down
    seg = z[t10 - 100:t10 - 100 + 16384]
    p300, l300 = spectrum_split(seg, 300.0)
    p500, l500 = spectrum_split(seg, 500.0)
    check(p300 <= CLK[0] and l300 <= CLK[1], "cw", "key clicks at 25 ms dots, outside +-300 Hz: power %.1f dB, highest line %.1f dB against the carrier (ICOM's linear 5.8 ms edges; want <= %g / %g)" % (p300, l300, CLK[0], CLK[1]))
    check(p500 <= CLK[2] and l500 <= CLK[3], "cw", "key clicks at 25 ms dots, outside +-500 Hz: power %.1f dB, highest line %.1f dB against the carrier (want <= %g / %g)" % (p500, l500, CLK[2], CLK[3]))
    # side tone: word 43 pitch, word 50 byte 1 level, keyed by word 00 bit 21. tx.inc writes the sample to DM(TONE_ST); this copy's old
    # speaker mixer adds it to the speaker sample (net 5, no AF law, clip at 0.95): levels are kept below 0.6 here
    for pitch, side in ((600, 0x20), (700, 0x18), (500, 0x10)):
        res = run(settings(M_CW, extra=[w43(pitch), w50(side)]) + [(T_TX, 0x00800516), (250.0, W_KEYDN)], [], 0.6)
        x = mono(res, 5)
        j0 = next(i for i, v in enumerate(x) if abs(v) > 1e-3)
        seg = x[j0 + 3000:j0 + 3000 + 8192]
        pk = 2 * camp(seg, pitch)                   # a real sinusoid of amplitude A reads A / 2 at +f
        want = trunc7(side) * RXA_MIX                # the side tone goes through ICOM's speaker mixer: x 3.0 x law B(AF 0x33) x 0.99 (ICOM 129291, 12fd3f)
        fine = [pitch + d for d in (-6, -3, 0, 3, 6)]
        amps = camp_multi(seg, fine)
        check(abs(db(pk) - db(want)) <= 0.3 and amps[2] == max(amps), "cw", "side tone word 43 = %d Hz, word 50 byte 1 = %02X: %.4f at %d Hz (want 6.0 x trunc(0.7 x byte) / 255 = %.4f +- 0.3 dB [I 12a58f, 12a7f0]), peak at the pitch" % (pitch, side, pk, pitch, want))
    res = run(settings(M_CW, extra=[w43(600), w50(0x80)]) + [(T_TX, 0x00800516)], [], 0.4)
    x = mono(res, 5)
    check(rms(x[-4000:]) < 1e-5, "cw", "side tone silent while the key is up (rms %.1f dBFS)" % db(rms(x[-4000:])))
    # RTTY FSK: mark at 0 Hz, space one shift (word 42 = 4201C222: 2125 Hz / 170 Hz) below (RTTY) / above (RTTY-R)
    for mode, name, sgn in ((M_RTTY, "RTTY", -1), (M_RTTYR, "RTTY-R", 1)):
        res = run(settings(mode, extra=[0x4201C222]) + [(T_TX, 0x00800516), (260.0, 0x00808516), (320.0, 0x00800516)], [], 0.45)
        z = iq(res)
        i1 = next(i for i, v in enumerate(z) if abs(v) > 0.69 * CWK / 0.7)
        def inst(a, n=1500):
            seg = z[a:a + n]
            return sum(cmath.phase(seg[k + 1] * seg[k].conjugate()) for k in range(len(seg) - 1)) / (len(seg) - 1) * FS / (2 * math.pi)
        # find the space interval from the instantaneous frequency
        fr = [cmath.phase(z[k + 1] * z[k].conjugate()) * FS / (2 * math.pi) for k in range(len(z) - 1)]
        sp = [k for k, f in enumerate(fr) if abs(f - sgn * 170) < 5]
        mk = [k for k, f in enumerate(fr[i1 + 500:]) if abs(f) < 0.5]
        mag = [abs(v) for v in z[i1 + 300:]]
        check(len(sp) > 2000 and len(mk) > 2000 and min(mag) > 0.998 * CWK and max(mag) <= CWK * 1.0001, "rtty", "%s: mark at 0 Hz (%d frames), space at %+d Hz (%d frames), constant envelope %.4f..%.4f (want 0.37733 x %.5f = %.4f, ICOM 12efd5)" % (name, len(mk), sgn * 170, len(sp), min(mag), max(mag), FULL, CWK))


    # plain carriers: DV (code 10), the tune carrier (bit 21) in an audio mode, and a code the table does not know
    # (through the RF ramp of word 00 bit 4: 40.8 ms hold-off + 22 ms, AM 182 ms)
    cars = [("DV (code 10), bit 23 only", M_DV, 0x00800516, CWK, 4500, 0.4), ("USB + bit 21 (tune carrier)", M_USB, W_KEYDN, CWK, 4500, 0.4),
            ("AM + bit 21 (tune carrier at the AM carrier level)", M_AM, W_KEYDN, 0.5 * FULL, 11500, 0.65), ("mode code 07 (not a TX mode)", 7, 0x00800516, 0.0, 4500, 0.4)]
    for name, mode, word, want, w0, secs in cars:
        res = run(settings(mode) + [(T_TX, word)], tone_mic(-20), secs)
        z = iq(res)[w0:w0 + 3000]
        e = [abs(v) for v in z]
        mean = sum(e) / len(e)
        check(abs(mean - want) <= 0.003 and max(e) - min(e) < 1e-3 and all(abs(v.imag) < 1e-6 for v in z), "cw", "%s: carrier |z| = %.4f (want %.4f), I slot only, mic audio not transmitted" % (name, mean, want))


# ---------------------------------------------------------------------------------------------
# group am
# ---------------------------------------------------------------------------------------------
def tone_mic(a_db, f=1000):
    return [(7, tones_r((f, a_db)))]


def group_am():
    car = 0.5 * FULL                                # carrier 0.5 [I 12ecc2: b8d82 = 0.5] x 0.70087; the AM ramp (word 00 bit 4) rises by 1.145e-4 per
                                                    # sample [I 12e4d4]: 40.8 ms hold-off + 182 ms, so the windows start at frame 11500 here

    def case(a_db, secs=0.65):
        res = run(settings(M_AM) + [(T_TX, W_TX)], tone_mic(a_db) if a_db is not None else [], secs)
        return iq(res)[11500:11500 + 8192]
    cases = [None, -18.06, -24.08, -10.0]           # x = 4 a [I 128ecb]: a = 0.125 -> m = 0.5, a = 0.0625 -> m = 0.25
    zs = pmap(case, cases)
    c = [abs(v) for v in zs[0]]
    check(abs(sum(c) / len(c) - car) <= 0.0035 and max(c) - min(c) < 1e-3, "am", "carrier without modulation: |z| = %.4f (0.5 x 0.70087 = %.4f: 100 %% modulation peaks at full drive)" % (sum(c) / len(c), car))
    for a_db, z, m in ((-18.06, zs[1], 0.5), (-24.08, zs[2], 0.25)):
        e = [abs(v) for v in z]
        depth = (max(e) - min(e)) / (max(e) + min(e))
        s1 = camp(z, 1000.0)
        check(abs(depth - m) <= 0.02 and abs(sum(e) / len(e) - car) <= 0.004 and all(abs(v.imag) < 1e-6 for v in z), "am", "mic tone %.1f dBFS: depth %.3f (want %.2f), mean carrier %.4f, side band amplitude %.4f (m / 2 x %.4f = %.4f)" % (a_db, depth, m, sum(e) / len(e), s1, car, m / 2 * car))
    e = [abs(v) for v in zs[3]]
    dep = (max(e) - min(e)) / (max(e) + min(e))
    check(max(e) <= FULL and min(e) > 0.0 and abs(dep - LIM_T) <= 0.02, "am", "over-modulation (mic tone -10 dBFS, 4 x = 1.26): envelope %.4f .. %.5f, depth %.3f: (23S) the limiter caps m at %.3f, never negative, never above full drive" % (min(e), max(e), dep, LIM_T))


# ---------------------------------------------------------------------------------------------
# group fm
# ---------------------------------------------------------------------------------------------
def inst_freq(z):
    return [cmath.phase(z[k + 1] * z[k].conjugate()) * FS / (2 * math.pi) for k in range(len(z) - 1)]


# ICOM's transmit filters (data words of DM b8cda / b8ceb and b8cee / b8cfb: float32 bit patterns, sections c0 c1 c2 c3)
ICOM_HP = [0xbf7ef54d, 0x3fff777d, 0x3f800000, 0xbfffff15, 0xbf7b018e, 0x3ffd7bea, 0x3f800000, 0xbfffffd6,
           0xbf7ef54d, 0x3fff777d, 0x3f800000, 0xbfffff15, 0xbf7b018e, 0x3ffd7bea, 0x3f800000, 0xbfffffd6]
ICOM_FM = [0xbf61573b, 0x3fd76fed, 0xbf800000, 0x27300000, 0xbf313adb, 0x3fcba45d, 0x3f800000, 0xbf2bc8fc,
           0xbec62ae9, 0x3fa3956a, 0x3f800000, 0x3e6ec74c]


def fbits(w):
    return struct.unpack("<f", struct.pack("<I", w))[0]


def icom_resp(words, gain, f):
    """|H(f)| of ICOM's section list: g x product (1 + c3 z^-1 + c2 z^-2) / (1 - c1 z^-1 - c0 z^-2) at 48 kHz"""
    z1 = cmath.exp(-2j * math.pi * f / FS)
    h = fbits(gain)
    for i in range(0, len(words), 4):
        c0, c1, c2, c3 = [fbits(w) for w in words[i:i + 4]]
        h *= (1 + c3 * z1 + c2 * z1 ** 2) / (1 - c1 * z1 - c0 * z1 ** 2)
    return abs(h)


def group_fm():
    # x = 4 a [I 128ecb]; peak deviation = 5000 Hz x |x| (FM, codes 0C / 0D), 2500 Hz x |x| (FM-N, code 0B) [I 12ee75: 0x3e555553 / 0x3dd55553
    # half turns]; |x| is limited to 1 [G]. The envelope is 0.37733 x 0.70087 [I 12ee75: 0x3ec18937, 12e53c, 125973]
    # (23S) the limiter caps |x| at 0.70795 (-3 dB of the rated deviation): the -10 dBFS cases (x = 1.26) give 0.70795 x 5000 / 2500 Hz
    jobs = [(M_FM, -10.0, LIM_T * 5000.0, "FM"), (M_FMN, -10.0, LIM_T * 2500.0, "FM-N"), (M_FM, -18.06, 2500.0, "FM"), (M_FMN, -18.06, 1250.0, "FM-N")]

    def one(j):
        mode, a_db, want, name = j
        res = run(settings(mode) + [(T_TX, W_TX)], tone_mic(a_db), 0.45)
        z = window_of(iq(res), 3000, 8192)
        f = inst_freq(z)
        e = [abs(v) for v in z]
        return max(f), -min(f), min(e), max(e)
    for j, (pk, nk, emin, emax) in zip(jobs, pmap(one, jobs)):
        mode, a_db, want, name = j
        clipped = a_db > -15
        check(abs(pk - want) <= 0.03 * want and abs(nk - want) <= 0.03 * want and emin > 0.999 * CWK and emax <= CWK * 1.0001, "fm",
              "%s, mic tone %.1f dBFS (%s): peak deviation +%.0f / -%.0f Hz (want %.0f +- 3 %%), envelope %.5f .. %.5f (want %.5f)" % (
                  name, a_db, "limited (23S: 0.71 x the rated deviation)" if clipped else "half scale", pk, nk, want, emin, emax, CWK))
    # pre-emphasis: ICOM's two filter sets (4 sections high pass, 3 sections pre-emphasis), codes 0C and 0B; code 0D has no pre-emphasis [I 12e7ed]
    fl = (300, 1000, 2000, 3000, 3600)

    def devs(mode):
        def one_f(f):
            res = run(settings(mode) + [(T_TX, W_TX)], tone_mic(-28.5, f), 0.45)
            z = window_of(iq(res), 3000, 8192)
            return max(inst_freq(z))
        return pmap(one_f, fl)
    for mode, name, hp, pe in ((M_FM, "FM (0C)", 1, 1), (M_FMN, "FM-N (0B)", 1, 1), (0x0D, "code 0D", 1, 0)):
        d = devs(mode)
        got = [db(v) - db(d[1]) for v in d]
        exp = [db(hp1(f) * icom_resp(ICOM_HP, 0x3f771f25, f) * (icom_resp(ICOM_FM, 0x3b3d0e2d, f) if pe else 1.0)) - db(hp1(1000) * icom_resp(ICOM_HP, 0x3f771f25, 1000) * (icom_resp(ICOM_FM, 0x3b3d0e2d, 1000) if pe else 1.0)) for f in fl]   # (23S) x the DC block
        check(all(abs(g - e) <= 0.4 for g, e in zip(got, exp)), "fm", "%s: deviation of equal-level tones %s Hz relative to 1 kHz: %s dB (ICOM's filters: %s dB, +-0.4 dB; 6 dB / octave: 0 dB at 1 kHz, +8.6 dB at 3 kHz [I b8cee])" % (
            name, "/".join(str(f) for f in fl), " ".join("%+.1f" % g for g in got), " ".join("%+.1f" % e for e in exp)))



# ---------------------------------------------------------------------------------------------
# group data (7E 02 mm xx)
# ---------------------------------------------------------------------------------------------
def w7e02(mm, xx=0):
    return 0x7E020000 | mm << 8 | xx


def w7e06(mm, bb):
    """(23U) 7E 06 mm bb: start-of-key blank mm x 10 ms, SSB low pass bb (0x15 = 2100 Hz, 0 = off, else 2400 Hz)"""
    return 0x7E060000 | mm << 8 | bb


_LPF = {}


def lpf_secs(edge=2400):
    """(23U) the TXLPF sections the DSP uses (float32 values of out/ifdsp/rx/tx_tables.inc, block .data 0xB3D30): set 0 = 2400, 1 = 2100"""
    if not _LPF:
        vals, on = [], False
        for ln in open(os.path.join(os.path.dirname(IMAGE), "tx_tables.inc")):
            if ln.startswith(".data"):
                on = ln.split()[1].upper() == "0XB3D30"
                continue
            if on and ln.startswith(".float"):
                vals += [float(v) for v in ln[6:].split(",")]
        _LPF[2400] = [vals[5 * k:5 * k + 5] for k in range(4)]
        _LPF[2100] = [vals[20 + 5 * k:20 + 5 * k + 5] for k in range(4)]
    return _LPF[edge]


def lpf_h(f, edge=2400):
    """|H(f)| of the 23U SSB low pass (edge 2400 / 2100; 0 = off -> 1.0)"""
    if not edge:
        return 1.0
    z1 = cmath.exp(-2j * math.pi * f / FS)
    h = 1.0
    for b0, b1, b2, a1, a2 in lpf_secs(edge):
        h *= (b0 + b1 * z1 + b2 * z1 * z1) / (1 + a1 * z1 + a2 * z1 * z1)
    return abs(h)


def group_data():
    # mm = 1: DCR_PLAY L is audio for the modulator of the selected mode (USB here, WIDE pass band); MIC input must be ignored
    fl = (350, 700, 1100, 1700, 2300, 2650)
    a = 10 ** (-24 / 20)
    res = run(settings(M_USB, extra=[w7e02(1)]) + [(T_TX, W_TX)],
              [(11, ";".join("l:%g:-24" % f for f in fl)), (7, "r:1900:-20")], 0.45)
    z = window_of(iq(res), 3000, 8192)
    want = camp_multi(z, list(fl))
    unw = camp_multi(z, [-f for f in fl])
    mic = camp(z, 1900.0)
    # a real tone of amplitude a on L is a complex pair: the USB output carries a (0.7 a at the wire: full scale 1.0 = full drive 0.7)
    err = [db(w) - db(FULL * a) for w in want]
    check(all(abs(e) <= 0.2 for e in err[:4]) and all(-2.0 <= e <= 0.2 for e in err), "data", "CPU audio (7E020100, USB): wanted tones %s dB against 0.7 x input (transparency +-0.2 dB up to 1700 Hz, then the 2.9 kHz low pass of the WIDE setting: >= -2 dB at 2650 Hz)" % " ".join("%+.2f" % e for e in err))
    check(min(db(w) - db(u) for w, u in zip(want, unw)) >= 55 and db(mic) <= db(FULL * a) - 70, "data", "CPU audio: unwanted side band >= 55 dB down, MIC input ignored (1900 Hz at %.1f dB against a tone)" % (db(mic) - db(FULL * a)))
    # mm = 2: DCR_PLAY is baseband IQ, straight through limiter and ramp
    jobs = [(+800, -12), (-1500, -20), (+300, -9.0), (+3000, -10)]      # (23) below the SSB ceiling 0.2645 (= -8.46 dB of full drive)
    def iqcase(j, mm=2, xx=0):
        f, d = j
        res = run(settings(M_USB, extra=[w7e02(mm, xx)]) + [(T_TX, W_TX)], [(11, "t:%g:%g" % (f, d))], 0.45)
        return iq(res)
    zs = pmap(iqcase, jobs)
    for (f, d), z in zip(jobs, zs):
        w = window_of(z, 3000, 8192)
        got = camp(w, f)
        rest = rms([w[k] - got * cmath.exp(2j * math.pi * f * (k + 3000) / FS) * 0 for k in range(len(w))])
        other = max(camp(w, -f), camp(w, 0.0), camp(w, f + 1000), camp(w, f - 1000))
        ref = FULL * 10 ** (d / 20)
        check(abs(db(got) - db(ref)) <= 0.1 and db(other) <= db(got) - 70, "data", "CPU IQ (7E020200): complex tone %+d Hz at %.1f dBFS -> %.4f (want %.4f, %+.2f dB), nearest other line %.1f dB" % (f, d, got, ref, db(got) - db(ref), db(other) - db(got)))
    # limiter on the IQ path: complex Gaussian noise 0 dBFS rms (|z| up to 1.4) and a 3 dB over-range stimulus
    res = run(settings(M_USB, extra=[w7e02(2)]) + [(T_TX, W_TX)], [(11, "n:-3")], 0.4)
    z = iq(res)
    mx = max(abs(v) for v in z)
    check(mx <= SSB_LIM * 1.0001, "data", "CPU IQ, complex noise -3 dBFS rms (peaks above 1.0): max |z| = %.6f <= the SSB ceiling %.4f" % (mx, SSB_LIM))
    # xx bit 0 conjugates, bit 1 swaps the slots; together a quarter turn: +800 Hz comes out at -800, -800, +800
    for xx, want_f in ((0, 800), (1, -800), (2, -800), (3, 800)):
        w = window_of(iqcase((800, -12), 2, xx), 3000, 8192)
        a1, a2 = camp(w, 800), camp(w, -800)
        got = (800 if a1 > a2 else -800)
        check(got == want_f and min(a1, a2) < max(a1, a2) * 1e-3, "data", "7E0202%02X: +800 Hz tone out at %+d Hz (want %+d), image %.1f dB" % (xx, got, want_f, db(min(a1, a2)) - db(max(a1, a2))))
    # (23M) mm = 3: the DEBUG internal 1 kHz tone of 0.25 instead of every input: USB +1000 Hz at 0.25 x 0.70087, the mic ignored
    res = run(settings(M_USB, extra=[w7e02(3)]) + [(T_TX, W_TX)], [(7, "r:1500:-10")], 0.45)
    w = window_of(iq(res), 3000, 8192)
    a1, a2, am = camp(w, 1000.0), camp(w, -1000.0), camp(w, 1500.0)
    check(abs(db(a1) - db(0.25 * FULL)) <= 0.3 and db(a2) < db(a1) - 50 and db(am) < db(a1) - 60, "data", "7E020300 (DEBUG tone): +1000 Hz %.4f "
          "(want 0.25 x 0.70087 = %.4f), image %.1f dB, the mic tone (1500 Hz) %.1f dB" % (a1, 0.25 * FULL, db(a2) - db(a1), db(am) - db(a1)))
    # mm = 0 back after mm = 1: sources as the ICOM bits say (mic only here)
    res = run(settings(M_USB, extra=[w7e02(1), w7e02(0)]) + [(T_TX, W_TX)], [(11, "l:1000:-6"), (7, "r:1500:-30")], 0.45)
    w = window_of(iq(res), 3000, 8192)
    check(db(camp(w, 1500.0)) > db(camp(w, 1000.0)) + 40, "data", "7E020100 then 7E020000: MIC again (1500 Hz %.1f dB, CPU 1000 Hz %.1f dB)" % (db(camp(w, 1500.0)), db(camp(w, 1000.0))))
    # USB MOD path (SPORT0 A, R slot = MIC2 slot 1) with the level law of word 58 byte 2 [I 128dd8]: v < 100: 10^(0.02 v - 2), v >= 100: 10^(0.01 v - 1),
    # then x 4 [I 128ecb] and 0.70087; MIC muted by bit 2 (00800514)
    def usb_case(v, mic=0, extra=(), word=W_TX_USB, ni=None, secs=0.45):
        res = run(settings(M_USB, usb=v, mic=mic, extra=extra) + [(T_TX, word)], ni or [(0, "r:1000:-20"), (7, "r:1500:-20")], secs)
        return window_of(iq(res), 3000, 8192)
    for v in (0x55, 0x32, 0x46):                    # (23) outputs below the SSB ceiling; (23U) 5A -> 55: 0.252 is over the -4 dB limiter target 0.238
        law = 10 ** (0.02 * v - 2) if v < 100 else 10 ** (0.01 * v - 1)
        w = usb_case(v)
        got = camp(w, 1000.0)
        want = 0.1 * law * 4 * FULL
        check(abs(db(got) - db(want)) <= 0.3 and db(camp(w, 1500.0)) < db(got) - 60, "data", "USB MOD (IC301, word 58 byte 2 = %02X, 00800514): %.4f at 1000 Hz (want 0.1 x law %.3f x 4 x 0.70087 = %.4f +-0.3 dB), MIC muted (%.1f dB)" % (v, got, law, want, db(camp(w, 1500.0)) - db(got)))
    w = usb_case(0x64, word=0x00800512)                 # bit 1 = USB MOD muted, bit 2 clear: MIC only (mic gain byte 0 = 0 here)
    check(db(camp(w, 1000.0)) < -90, "data", "USB MOD muted by word 00 bit 1: 1000 Hz at %.1f dBFS" % db(camp(w, 1000.0)))
    # DCR_PLAY R (CPU audio, SPORT5 B slot 1) in the default mm = 0 mix: x byte 1 / 128 x byte 0 / 128 x 4 [I 128c30, 128ecb]
    res = run([(T_SET, w22(M_USB)), (T_SET, 0x58000000 | 0x80 << 8 | 0x40), (T_TX, W_TX_USB)], [(11, "r:1000:-20")], 0.45)
    w = window_of(iq(res), 3000, 8192)
    want = 0.1 * 1.0 * 0.5 * 4 * FULL
    check(abs(db(camp(w, 1000.0)) - db(want)) <= 0.3, "data", "DCR_PLAY R in the default mix, word 58 = 58008040: %.4f at 1000 Hz (want 0.1 x 128/128 x 64/128 x 4 x 0.70087 = %.4f +-0.3 dB)" % (camp(w, 1000.0), want))


# ---------------------------------------------------------------------------------------------
# group alc
# ---------------------------------------------------------------------------------------------
def tone_out(a_db, gain=0x80, secs=0.45, extra=(), mode=M_USB, f=1000.0):
    res = run(settings(mode, mic=gain, extra=list(extra)) + [(T_TX, W_TX)], tone_mic(a_db, f), secs)
    z = iq(res)
    return z


def group_alc():
    levels = [-40, -30, -20, -16, -13, -10, -6, -3]
    zs = pmap(lambda L: tone_out(L), levels)
    for L, z in zip(levels, zs):
        w = window_of(z, 3500, 8192)
        got = camp(w, 1000.0)
        want = 10 ** (L / 20) * MIC_K * hp1(1000.0)        # a x 4 [I 128ecb] x 0.70087 (x the DC block at 1 kHz, 23S)
        lim = LIM_Z_SSB                                    # (23S) the limiter's target: -3 dB of the SSB ceiling (was the ceiling itself)
        mx = max(abs(v) for v in z)
        sup = db(camp(w, -1000.0)) - db(got)
        if want <= 0.95 * lim:
            ok = abs(db(got) - db(want)) <= 0.15
        elif want >= 1.05 * lim:
            ok = abs(db(got) - db(lim)) <= 0.1
        else:
            ok = True
        check(ok and mx <= lim * 1.01 and mx < 0.98 * SSB_LIM, "alc", "mic tone %d dBFS, gain 128: out %.4f (limiter target %.4f; unlimited %.4f), max |z| over the run %.5f (<= the target + 1 %%: the SSB ceiling's limiter %.4f never acts), side band %.1f dB" % (L, got, lim, want, mx, SSB_LIM, sup))
    # gain law: tone -30 dBFS, gains 32..255
    gains = [0x20, 0x40, 0x80, 0xC0, 0xFF]
    zs = pmap(lambda g: tone_out(-30, g), gains)
    for g, z in zip(gains, zs):
        got = camp(window_of(z, 3500, 8192), 1000.0)
        want = min(10 ** (-30 / 20) * MIC_K * g / 128.0 * hp1(1000.0), LIM_Z_SSB)
        check(abs(db(got) - db(want)) <= 0.15, "alc", "mic gain %3d (word 58 byte 0), tone -30 dBFS: %.4f (law a x 4 x 0.70087 x g / 128 = %.4f, %+.2f dB [I 128c17, 128ecb])" % (g, got, want, db(got) - db(want)))
    # 20 dB over-drive: gain 255 and a -0.3 dBFS tone is 21.5 dB above full drive; also noise and two tones
    over = [("tone -0.3 dBFS, gain 255", tone_mic(-0.3), 0xFF), ("two tones -3 dBFS, gain 255", [(7, tones_r((700, -3), (1900, -3)))], 0xFF),
            ("white noise -10 dBFS rms, gain 255", [(7, "rn:-10")], 0xFF), ("tone -0.3 dBFS, gain 128, LSB", tone_mic(-0.3), 0x80)]
    def ov(c):
        name, ni, g = c
        mode = M_LSB if "LSB" in name else M_USB
        res = run(settings(mode, mic=g) + [(T_TX, W_TX)], ni, 0.55)
        return iq(res)
    for c, z in zip(over, pmap(ov, over)):
        mx = max(abs(v) for v in z)
        # (23S) the audio is limited to the target; the SSB envelope of several tones / noise may exceed the audio peak (Hilbert), the
        # ceiling's own limiter stays the hard bound
        check(mx <= SSB_LIM * 1.0001 and mx > 0.9 * LIM_Z_SSB, "alc", "over-drive %s: max |z| = %.6f (limiter target %.4f; never above the SSB ceiling 0.37733 x full drive = %.4f)" % (c[0], mx, LIM_Z_SSB, SSB_LIM))
    # steady over-driven tone: gain settles, clean tone
    z = ov(over[0])
    w = window_of(z, 6000, 8192)
    got = camp(w, 1000.0)
    spur = max(camp(w, f) for f in (-1000.0, 0.0, 2000.0, 3000.0, -2000.0, 500.0, 1500.0))
    check(abs(db(got) - db(LIM_Z_SSB)) <= 0.1 and db(spur) < db(got) - 40, "alc", "over-driven steady tone (21.5 dB): %.4f (the limiter target %.4f), highest harmonic / image of the probes %.1f dB" % (got, LIM_Z_SSB, db(spur) - db(got)))
    # speech compressor, word 40 bits 23..20: levelling and the class-2 meter
    def comp(level, a_db):
        w40 = 0x40000000 | level << 20 | 0x07BDEF
        res = run(settings(M_USB, extra=[w40]) + [(T_TX, W_TX)], tone_mic(a_db), 0.62)
        z = iq(res)
        got = camp(window_of(z, 9000, 8192), 1000.0)
        c2 = [w for _, w in res.replies if w >> 28 == 2]
        return got, (c2[-1] >> 16) & 0xFF if c2 else None
    quiet = -50.0
    off, m_off = comp(0, quiet)
    for lv in (3, 5, 10):
        g, meter = comp(lv, quiet)
        gain = db(g) - db(off)
        want = min(2.0 * lv, 20.0)
        wm = 51.17 * math.log2(10 ** (want / 20))
        check(abs(gain - want) <= 1.5 and meter is not None and abs(meter - wm) <= 10, "alc", "compressor level %d on a %.0f dBFS tone: +%.1f dB (2 dB per step: +%.0f), COMP meter (class 2, bits 23..16) %s (8.5 per dB: %.0f)" % (lv, quiet, gain, want, meter, wm))
    check(m_off == 0, "alc", "compressor off: COMP meter %s (want 0), class-2 words present" % m_off)
    outs = [comp(10, L)[0] for L in (-33, -30, -22)]
    check(all(abs(db(o) - db(min(0.55, LIM_Z_SSB))) <= 1.5 for o in outs), "alc", "compressor level 10 levels peaks: input -33 / -30 / -22 dBFS -> %s (peaks levelled to min(0.55, the 23S limiter target) +- 1.5 dB; the mic path is 4 x, not 6.2 x as before: -36 dBFS no longer reaches the 20 dB gain limit)" % " ".join("%.3f" % o for o in outs))


# ---------------------------------------------------------------------------------------------
# group switch
# ---------------------------------------------------------------------------------------------
FRAME_CYC = 5120.0
FL_TXFS, FL_THRU, FL_ATT = 0x100, 0x400, 0x100000


def edges(pins, mask, after=45e6):
    """[(cycle, level)] of the FLAGS bits in mask after the start-up: the level at `after`, then every change"""
    out = []
    last = None
    for c, f in pins:
        v = f & mask
        if c < after:
            last = v
            continue
        if not out:
            last = v if last is None else last
            out.append((after, last))
        if v != last:
            out.append((c, v))
            last = v
    return out


def group_switch():
    rxiq = ["--iq", "t:1000:-40"]
    words = settings(M_USB, extra=[w50(255, 0x80), 0x01841E50, 0x59000000, w7e06(0, 0x18)]) + [(250.0, W_TX), (350.0, W_RX)]   # (23U) no mic blank: ICOM's RF ramp is measured with the tone
    res = run(words, [(7, tones_r((1000, -30)))], 0.55, pin=True, extra=rxiq)
    z = iq(res)
    ed = {m: edges(res.pins, m) for m in (FL_TXFS, FL_THRU, FL_ATT)}
    txfs = [c for c, v in ed[FL_TXFS] if True]
    rise = next(c for c, v in ed[FL_TXFS] if v)
    fall = next(c for c, v in ed[FL_TXFS] if not v and c > rise)
    check(len(ed[FL_TXFS]) == 3 and ed[FL_TXFS][0][1] == 0 and len(ed[FL_THRU]) == 3 and ed[FL_THRU][0][1] != 0 and len(ed[FL_ATT]) == 1 and ed[FL_ATT][0][1] == 0,
          "switch", "FLAG lines after the start-up: TXFS low -> high -> low, RXTHRUS high -> low -> high, RXATTS low and unchanged (ICOM's word-00 handler [I 126391..126397]; %d / %d / %d entries)" % (len(ed[FL_TXFS]), len(ed[FL_THRU]), len(ed[FL_ATT])))
    thru_fall = next(c for c, v in ed[FL_THRU] if not v and c > 45e6)
    thru_rise = next(c for c, v in ed[FL_THRU] if v and c > thru_fall)
    check(abs(thru_fall - rise) < 3 * FRAME_CYC and abs(thru_rise - fall) < 3 * FRAME_CYC, "switch", "RXTHRUS falls with TXFS rising and rises with TXFS falling (within 3 frames)")
    # envelope of net 4
    n = len(z)
    f0 = rise / FRAME_CYC
    exp_frames = (fall - rise) / FRAME_CYC
    check(abs(n - exp_frames) <= 3, "switch", "net 4 carries words only while TXFS is high: %d frames, TXFS high for %.1f frames (bit 23 at %.0f ms .. %.0f ms)" % (n, exp_frames, rise / 245760.0, fall / 245760.0))
    env = [abs(v) for v in z]
    first = next(i for i, v in enumerate(env) if v > 0)
    pre = first
    last = max(i for i, v in enumerate(env) if v > 0)
    fin = max(env)
    t99 = next(i for i, v in enumerate(env) if v >= 0.99 * fin)
    # the first transmission after power-up: 490 blocks = 1960 frames of hold-off [I 12e50c, b8d02 = 0xFF at start], then the ramp of word 00 bit 4
    check(env[0] == 0.0 and 1900 <= pre <= 2100 and env[first] < 0.01 * fin, "switch", "up: %d frames (%.2f ms) of exact zero after TXFS (ICOM's hold-off of 490 blocks = 40.83 ms, bit 4 was set from the start), then the first word is %.5f of the final level %.4f" % (pre, pre / 48.0, env[first], fin))
    up_ms = (t99 - first) / 48.0
    # linear ramp, 9.47e-4 per sample [I 12e4d7: 0x3a783e10] = 1056 samples = 22.0 ms (+ the 16 frame look-ahead of the limiter)
    mid = abs(z[first + 528 + 16])
    check(21.0 <= up_ms <= 23.0 and abs(mid / fin - 0.5) < 0.03, "switch", "up: 0 -> 99 %% of the level in %.2f ms (ICOM: 22 ms linear), half way after 11 ms: %.3f of the final level" % (up_ms, mid / fin))
    seg = z[first:first + 600]
    steps = max(abs(seg[k + 1] - seg[k]) for k in range(len(seg) - 1))
    bound = (2 * math.pi * 1000.0 / FS + 0.02) * fin
    check(steps <= bound, "switch", "no burst on the way up: largest step %.5f <= %.5f (1 kHz tone slope + ramp slope)" % (steps, bound))
    # the transmission ends with bit 23 AND bit 4 dropped in one word (W_RX): ICOM's chain stops and zeroes the buffers [I 12e90a] at once
    zeros = n - 1 - last
    check(zeros <= 3 and all(v == 0 for v in z[last + 1:]), "switch", "down (word 00 with bits 23 and 4 cleared at once): the last non-zero word is %d frames before TXFS falls, then exact zero: no ramp, ICOM's buffers are zeroed [I 12e90a]" % zeros)
    # speaker
    x = mono(res, 5)
    c_first = res.cycles - len(x) * FRAME_CYC
    ci, cf = (rise - c_first) / FRAME_CYC, (fall - c_first) / FRAME_CYC
    pre_rx = rms(x[int(ci) - 2400:int(ci) - 200])
    during = rms(x[int(ci) + 480:int(cf) - 200])
    post = rms(x[int(cf) + 4800:int(cf) + 4800 + 4800])
    check(db(pre_rx) >= -40 and db(during) <= -90 and db(post) >= -40, "switch", "speaker: receiver audio %.1f dBFS before, %.1f dBFS during the transmission (monitor off: <= -90), %.1f dBFS after" % (db(pre_rx), db(during), db(post)))
    # AF gate restarts from 0 after the transmission (ramp, no click)
    j0 = next(i for i in range(int(cf) - 2, len(x)) if abs(x[i]) > 1e-4)
    top = max(abs(v) for v in x[int(cf) + 4800:int(cf) + 9600])
    j90 = next(i for i in range(j0, len(x)) if abs(x[i]) > 0.9 * top)
    check((j90 - j0) / 48.0 >= 1.5, "switch", "receiver audio returns with the AF gate ramp (ICOM's 10 ms): 90 %% after %.1f ms (>= 1.5 ms)" % ((j90 - j0) / 48.0))
    check(j0 - cf >= 90, "switch", "the receiver input stays zeroed for 24 blocks = 96 frames after TXFS falls [I 1258cd, b29b2 = 0x18]: first audio %.0f frames after the TXFS fall (>= 90)" % (j0 - cf))
    # status: class 2 during the transmission, class 1 outside
    cl = lambda lo, hi: sorted(set(w >> 28 for c, w in res.replies if lo <= c < hi))
    during_cls, before_cls, after_cls = cl(rise + 40 * FRAME_CYC * 10, fall - 10 * FRAME_CYC), cl(60e6, rise - FRAME_CYC), cl(fall + 4000 * FRAME_CYC / 10 * 1, fall + 20000 * FRAME_CYC)
    # (class 0 = the reply block's changed class-0 word in front of the main word, e.g. bit 15 TX envelope: ICOM's order [I 125c85])
    check([c for c in during_cls if c != 0] == [2] and 1 in before_cls and 2 not in before_cls and 1 in after_cls and 2 not in after_cls, "switch", "status classes in the replies: before %s, during %s, after %s (2 = TX meter)" % (before_cls, during_cls, after_cls))
    # a second transmission 1 ms after the release: no hold-off (word 22 unchanged), the ramp restarts from 0 within 2 frames of the new TXFS
    res = run(settings(M_USB, extra=[w7e06(0, 0x18)]) + [(250.0, W_TX), (300.0, W_RX), (301.0, W_TX), (360.0, W_RX)], [(7, tones_r((1000, -30)))], 0.45, pin=True)   # ((25E) 360: the 30 ms line + its rise inside the second key) (23U) no mic blank (txcheck blank covers it)
    z = iq(res)
    fin = max(abs(v) for v in z)
    e2 = [c for c, v in edges(res.pins, FL_TXFS)]
    n1 = int(round((e2[2] - e2[1]) / FRAME_CYC))        # frames of the first transmission: net 4 only runs while TXFS is high
    seg2 = z[n1:n1 + 2400]                              # ((25C) the mic delay line: 960 frames (25E: 1440) of 0 from the key, then a 5 ms rise)
    lead = next((i for i, v in enumerate(seg2) if v != 0), 9999)
    steps = max(abs(seg2[k + 1] - seg2[k]) for k in range(min(lead + 600, len(seg2) - 1)))   # ((25C) the start only: this short transmission ends at once, no ramp)
    mx = max(abs(v) for v in z)
    check(len(e2) == 5 and lead <= 24 + 1441 and abs(seg2[lead]) < 0.01 * fin and steps <= (2 * math.pi * 1000.0 / FS + 0.02) * fin and mx <= FULL, "switch",
          "TX off / on 1 ms apart: the second transmission starts %d frames after its TXFS (hold-off only after a word 22 change; (25E) + the 1440-frame mic delay line) at %.5f of the level, largest step %.5f <= %.5f, max |z| %.5f" % (
              lead, abs(seg2[lead]) / fin, steps, (2 * math.pi * 1000.0 / FS + 0.02) * fin, mx))
    # a tap shorter than the ramp hold-off: no RF at all
    res = run(settings(M_USB) + [(250.0, W_TX), (250.3, W_RX)], [(7, tones_r((1000, -30)))], 0.4, pin=True)
    z = iq(res)
    check(all(v == 0 for v in z) and len(ed) and len(edges(res.pins, FL_TXFS)) >= 3, "switch", "bit 23 for 0.3 ms (shorter than the hold-off): %d frames, all exactly zero; TXFS pulsed" % len(z))
    # key bit and other words without bit 23: nothing happens
    res = run(settings(M_CW, extra=[w7e02(2)]) + [(250.0, 0x00200516), (260.0, 0x00000516)], [(7, tones_r((1000, -30))), (11, "t:100:-6")], 0.4, pin=True)
    check(len(res.net[4]) == 0 and len(edges(res.pins, FL_TXFS)) == 1, "switch", "key bit, mode, 7E02 words and sources without bit 23: no word on net 4, TXFS never raised")
    # the extension query: capability bit 1 = transmit enabled
    res = run([(250.0, 0x7E000000)], [], 0.4)
    cap = [w for _, w in res.replies if w >> 24 == 0xFE]
    check(bool(cap) and cap[-1] & 2 and cap[-1] & 0x20, "switch", "7E000000 query on dsp_trx: reply %s (capability bit 1 = transmit, bit 5 = tone module)" % ("%08x" % cap[-1] if cap else "none"))


# ---------------------------------------------------------------------------------------------
# group safety (dsp_rx: TX_ENABLE = 0)
# ---------------------------------------------------------------------------------------------
TX_REGS = ("00460", "00c00", "00401", "00801", "00467", "00c61", "00867", "00464", "00466", "00461", "00463")


def rf_dir_bad(dirs, pins):
    """direction-write states (PINDIR) in which TXFS / RXATTS / RXTHRUS (FLAG4 / 10 / 5) are a NEW output HIGH (driven, value 1,
    enable not set before). The one allowed: board_init's start-up pair, i.e. the first state of the run that enables TXFS, at
    most 8 core cycles long, with no earlier FLAGS state (PIN or PINDIR) that already enabled one of the three ([D] PGR
    p.A-12: a new output starts at its pin level, internal pull-up = high; TXFS: R441 1 k + C441 1 nF = 1 us [C SM p82]).
    Every other such state = a FAIL (review 2026-12-08, LOW 1). Returns the list of offending (cycle, flags, len)."""
    lines = {FL_TXFS: "TXFS", FL_ATT: "RXATTS", FL_THRU: "RXTHRUS"}
    ev = sorted([(c, f, None) for c, f in pins] + list(dirs))
    bad, prev_oe, ever_oe = [], 0, 0
    for c, f, ln in ev:
        oe = sum(m for m in lines if f & (m << 1))
        if ln is not None:
            new_hi = [m for m in lines if f & (m << 1) and f & m and not prev_oe & m]
            first = ever_oe == 0 and f & (FL_TXFS << 1) and ln <= 8
            if new_hi and not first:
                bad.append((c, f, ln))
        prev_oe = oe
        ever_oe |= oe
    return bad


def rf_dir_selftest():
    """negative controls for rf_dir_bad: the start-up pair passes; a second state, a long one, or one after the enables fail"""
    init = (100, 0x7BFDFFFD, 1)
    ok = rf_dir_bad([init], [(101, 0x6AA9FEFD)]) == []
    late = rf_dir_bad([init, (5000, 0x6AA9FFFD, 1)], [(101, 0x6AA9FEFD), (4000, 0x6AA9FCFD)])
    longer = rf_dir_bad([(100, 0x7BFDFFFD, 9)], [(109, 0x6AA9FEFD)])
    after = rf_dir_bad([(200, 0x7BFDFFFD, 1)], [(100, 0x00000300), (150, 0x00000000), (201, 0x6AA9FEFD)])
    check(ok and late and longer and after, "safety", "PINDIR rule self-test: the start-up pair passes (%s); a later direction state "
          "with TXFS high (%d), a 9-cycle state (%d), and a state after an earlier enable (%d) are caught" % (ok, len(late), len(longer), len(after)))


def group_safety():
    rf_dir_selftest()
    safety_tx()                                    # (23) the transmit image: transmit only under the exact conditions
    # (dsp_rx below: the receive-only variant never transmits - kept as the negative test of the safety rules)
    # everything the transmit side reads: word 13 (CW rise table), 43 / 50 (side tone), 57 (VOX), 58 / 59, 61 (CTCSS), 40, 42, 7E 02; word 00 bits 23 / 21 / 20 / 16 / 4
    txw = settings(M_USB, extra=[w43(700), w50(0x80), 0x59000080, 0x4057BDEF, 0x4201C222, w7e02(2, 3), 0x130B69E0, 0x57400000, 0x610C0000]) + [
        (230.0, W_TX), (240.0, W_KEYDN), (250.0, 0x00b10512), (260.0, W_KEYUP), (280.0, 0x00808516), (300.0, W_RX), (320.0, W_TX)]
    # w22(M_USB) = 22000013 = the stock word: the RX mode is not touched
    rxiq = ["--iq", "t:1000:-40"]
    dws = ["--dw", "b210a:1,b231f:1,b3000:100,b3120:20"]        # LK_CL0, TONE_ST, TXD + 0 .. 0xFF, the VOX block
    src = [(7, tones_r((1000, -20))), (0, tones_r((700, -20))), (11, "t:300:-6")]
    # reference run: the SAME words with the transmit bits of word 00 (23 TX, 21 carrier / key, 20 CTCSS, 16 CW key) cleared, because the
    # receive features (src/rxfeat.inc) legitimately react to word 00 / 22 / 50 (AGC bits, envelope reset on word 22)
    # (23E: bit 21 is also the receive side tone in every variant now: it stays in the reference, group stone tests it)
    ref = [(t, w & ~0x00910000 if w >> 24 == 0x00 else w) for t, w in sorted(txw, key=lambda t: t[0])]
    A = run([(215.0, 0x7E000000)] + ref, src, 0.5, image=RXIMAGE, pin=True, extra=rxiq + dws)
    B = run([(215.0, 0x7E000000)] + sorted(txw, key=lambda t: t[0]), src, 0.5, image=RXIMAGE, pin=True, extra=rxiq + dws)
    # (23E) the receive side tone runs in dsp_rx too: its words in TXD (STST 17, STLEV 18, STSTEP 29, STLEVU 0x26, TONE_U 0x27, STPH 0x39,
    # STENV 0x3A), TONE_ST and LK_CL0 bit 25 may be non-zero; everything else of tx.inc must stay zero
    stw = {17, 18, 29, 0x26, 0x27, 0x39, 0x3A}
    zero_state = all(r.dw[0xB210A][0] & ~(1 << 25) == 0 and all(w == 0 for k, w in enumerate(r.dw[0xB3000][:0x100]) if k not in stw)
                     and all(w == 0 for w in r.dw[0xB3120]) for r in (A, B))
    check(zero_state, "safety", "dsp_rx: after the run (with and without transmit words, mic / USB MOD / CPU audio present) LK_CL0 = %08X / %08X (bit 25 "
          "= side tone allowed), TXD + 0..0xFF apart from the side tone's 7 words and the VOX block all zero: nothing else of tx.inc ran" % (
        B.dw[0xB210A][0], A.dw[0xB210A][0]))
    check(len(A.net[4]) == 0 and len(B.net[4]) == 0, "safety", "dsp_rx: no word on net 4 (DFX_TXIF) with or without transmit words (%d / %d words)" % (len(A.net[4]), len(B.net[4])))
    m = FL_TXFS | FL_THRU | FL_ATT
    seqA, seqB = [v for _, v in edges(A.pins, m, 0)], [v for _, v in edges(B.pins, m, 0)]
    # board_init's direction-write state (<= 8 cycles at the pin levels) is a PINDIR line, not PIN: checked here (rf_dir_bad) and
    # by pincheck.py flags
    for r, nm in ((A, "without"), (B, "with")):
        bad = rf_dir_bad(r.dirs, r.pins)
        check(not bad, "safety", "dsp_rx (%s transmit words): no direction-write state makes TXFS / RXATTS / RXTHRUS a new output high "
              "except board_init's start-up pair (%d PINDIR states; offending %s)" % (nm, len(r.dirs), " ".join("%d:%08x/%d" % x for x in bad) or "none"))
    # TXFS DRIVEN high (value and enable): with the FLAGS pin model an input reads its pin (internal pull-up = 1) before board_init
    check(seqA == seqB and not any(f & FL_TXFS and f & (FL_TXFS << 1) for _, f in B.pins), "safety", "dsp_rx: the RF switch lines (TXFS / RXTHRUS / RXATTS, FLAG4 / 5 / 10) in the pin log follow the same sequence %s with and without transmit words, TXFS never driven high (%d pin changes in the run with the words)" % (" ".join("%06x" % v for v in seqB), len(B.pins)))
    # (22) SPCTL3 (00401) is written once by dsp_rx to switch SPORT3 A on as a RECEIVER (DFR_SCIF, the FPGA's scope link): allowed when
    # that is its only write and the value has SPTRAN (bit 25) and SPEN_B (bit 24, the microphone side) clear
    sp3 = B.iop.get("00401")
    sp3_ok = sp3 is not None and sp3[1] == 1 and not (sp3[2] >> 24) & 3 and sp3[2] & 1
    bad = sorted(r for r in TX_REGS if r in B.iop and not (r == "00401" and sp3_ok))
    check(not bad, "safety", "dsp_rx: IOP report: no access to TXSP2A / TXSP2B-RX side, SPCTL0 / 5, RXSP0A / 3B / 5B, SPCTL3 only as the "
          "scope-link receiver (%s; SPCTL3 %s)" % (", ".join(bad) or "none", "w%d = %08x" % (sp3[1], sp3[2]) if sp3 else "untouched"))
    c2 = B.iop.get("00400")
    check(c2 is not None and c2[1] == 1 and c2[2] == 0x030189F0 and A.iop.get("00400") == c2, "safety", "dsp_rx: SPCTL2 written once, with 030189F0 (SPORT2 B only; SPEN_A never set)")
    a5, b5 = A.net[5], B.net[5]
    n = min(len(a5), len(b5))
    check(n > 20000 and a5[:n] == b5[:n], "safety", "dsp_rx: speaker net 5 bit-identical with the transmit bits of word 00 set and cleared (%d words, rms %.1f dBFS)" % (n, db(rms(mono(B, 5)[-9600:]))))
    cls = sorted(set(w >> 28 for _, w in B.replies))
    cap = [w for _, w in B.replies if w >> 24 == 0xFE]
    check(2 not in cls and bool(cap) and (cap[-1] & 0xFFFFFF0A) == 0xFE4F0100, "safety", "dsp_rx: reply classes %s (no class 2); 7E000000 query -> %s (capability bits 1 transmit and 3 converters clear)" % (cls, "%08x" % cap[-1] if cap else "none"))


def txfs_spans(pins, t_end_ms):
    """[(on_ms, off_ms)] of TXFS DRIVEN high (value and output enable) in the pin log (cycles / 245760 = ms)"""
    out, on = [], None
    for c, f in pins:
        hi = bool(f & FL_TXFS and f & (FL_TXFS << 1))
        if hi and on is None:
            on = c / 245760.0
        elif not hi and on is not None:
            out.append((on, c / 245760.0))
            on = None
    if on is not None:
        out.append((on, t_end_ms))
    return out


TX_REFRESH_MS = 1000.0                             # src/tx.inc TX_REFRESH = 48000 frames


def safety_tx():
    """(23) transmit ONLY under these conditions (dsp_trx = radio image 23A; 23B = the same + CONV_ENABLE): word 00 bit 23 = 1 AND
    bit 22 = 0, re-sent at least every TX_REFRESH (1.0 s); otherwise no DFX_TXIF word, TXFS never driven high, receiver bit-exact"""
    rtty = settings(M_RTTY, extra=[0x4201C222])            # the stock adjust-mode carrier: RTTY mark (M_TX.md 7)
    K1, K2, U1, U2 = 0x00800902, 0x00800912, 0x00800902, 0x00400902
    rxiq = ["--iq", "t:1000:-40"]
    # (a) never keyed: dsp_trx's speaker output equals dsp_rx's word for word, no DFX_TXIF word, TXFS never high
    sys.path.insert(0, HERE)
    import rxcheck as rc                           # rxcheck's audible USB set-up (AF level, gate open), as its groups use it
    # the signal starts at 350 ms of stream time, after every set-up word has taken effect in both images (whichever frame that was)
    for nm, rw, iqs in (("USB", rc.mode_words("USB", 2), "t:1000:-40@350:5000"), ("LSB", rc.mode_words("LSB", 2), "t:-1000:-40@350:5000"),
                        ("CW", rc.mode_words("CW", 2), "t:600:-40@350:5000")):
        # A command word takes effect in the frame in which the polled link reaches it; dsp_trx's extra work per frame (tx_sample) and
        # per word (tx_recalc) can move that by a frame, and with a signal present the receiver states then differ for good (seen in
        # CW / USB with words at the same instant). So: the words first, the signal after them; from then on the receive arithmetic
        # must be the same bit for bit.
        rxw = [(T_SET + 5.0 * k, w) for k, w in enumerate(rw + [rc.w50(rc.TEST_AF), rc.GATE_OPEN])] + [(240.0, U2)]
        A = run(rxw, [], 0.5, image=RXIMAGE, pin=True, extra=["--iq", iqs])
        B = run(rxw, [], 0.5, image=IMAGE, pin=True, extra=["--iq", iqs])
        n = min(len(A.net[5]), len(B.net[5]))
        check(n > 20000 and A.net[5][:n] == B.net[5][:n] and len(B.net[4]) == 0 and not txfs_spans(B.pins, 570) and rms(mono(B, 5)[-9600:]) > 1e-4, "safety",
              "dsp_trx not keyed, %s: speaker net 5 bit-identical to dsp_rx (%d words, rms %.1f dBFS), %d DFX_TXIF words, TXFS spans %s" % (
                  nm, n, db(rms(mono(B, 5)[-9600:])), len(B.net[4]), txfs_spans(B.pins, 570)))
    # (b) bits 23 and 22 together (ICOM raises TXFS for one block; we never do): nothing
    C = run(rtty + [(215.0, 0x00C00902), (219.0, 0x00C00912), (400.0, U2)], [], 0.5, pin=True)
    nz = sum(1 for v in C.net[4] if v)
    check(nz == 0 and not txfs_spans(C.pins, 570), "safety", "dsp_trx, word 00 with bits 23 AND 22 (00c00912): %d non-zero DFX_TXIF words, TXFS spans %s (want none)" % (nz, txfs_spans(C.pins, 570)))
    # (c) keyed and refreshed every 200 ms for 1.2 s: one continuous transmission, carrier on DFX_TXIF, TXFS only from key to un-key
    ref = [(219.0 + 200.0 * k, K2) for k in range(7)]
    D = run(rtty + [(215.0, K1)] + ref + [(1420.0, U1), (1425.0, U2)], [], 1.5, pin=True)
    sp = txfs_spans(D.pins, 1570)
    z = iq(D)
    lev = max(abs(v) for v in z) if z else 0
    st = [abs(v) for v in z[-20000:]] if z else []
    check(len(sp) == 1 and 214.5 <= sp[0][0] <= 216.5 and 1420.0 <= sp[0][1] <= 1427.0 and D.out.count("SPORT2A tx words") and abs(lev - CWK) < 0.002,
          "safety", "dsp_trx keyed (00800902 / 00800912, the stock RTTY-mark carrier) and refreshed every 200 ms: TXFS %s ms (key 215, un-key 1420 / 1425), "
          "%d DFX_TXIF frames, carrier |z| max %.4f of the word range (want ICOM's 0.37733 x %.5f = %.4f)" % (" ".join("%.2f..%.2f" % x for x in sp), len(z), lev, FULL, CWK))
    # (d) keyed, NOT refreshed: the DSP ends the transmission TX_REFRESH after the last word 00; other words (word 22, 58) do not
    # bring it back; a new word 00 does
    E = run(rtty + [(215.0, K1), (219.0, K2), (1300.0, w22(M_RTTY)), (1310.0, w58()), (1450.0, K2), (1500.0, U1), (1505.0, U2)], [], 1.6, pin=True,
            extra=["--dw", "b3030:2"])
    sp = txfs_spans(E.pins, 1670)
    first_off = sp[0][1] if sp else 0
    want_off = 219.0 + TX_REFRESH_MS
    second = [x for x in sp[1:] if 1449.0 <= x[0] <= 1452.0]
    nto = E.dw.get(0xB3030, [0, 0])
    check(len(sp) == 2 and want_off <= first_off <= want_off + 3.0 and second and second[0][1] <= 1507.0 and nto[1] == 1, "safety",
          "dsp_trx keyed and NOT refreshed: TXFS %s ms: the time-out drops it %.2f ms after the last word 00 (want %.0f .. %.0f); words 22 / 58 at "
          "1300 / 1310 ms leave it off; a new word 00 at 1450 keys again; TXTO / time-outs = %s" % (
              " ".join("%.2f..%.2f" % x for x in sp), first_off - 219.0, TX_REFRESH_MS, TX_REFRESH_MS + 3.0, nto))
    zz = iq(E)
    gap = [i for i, v in enumerate(zz) if v]
    # (23I) radio 2026-12-10 (23H + FPGA OWN18T): keyed, the DSP stopped answering the link. SPORT2 (DFX_TXIF) without SCLK / FS: a
    # write into its full transmit buffer holds the core for good (the runner, SR_SPORT_NOCLK, stops the core and prints CORE HANG;
    # 23H does that here). Now: the words wait in a queue that is written only where there is room, the transmission is left after
    # TQ_STUCK frames (TXERR = 1, TXFS low), the link answers all the time, and receive comes back after the un-key.
    F = run(rtty + [(215.0, K1), (219.0, K2), (400.0, K2), (600.0, K2), (650.0, 0x7E000000)], [], 0.75, pin=True,
            extra=["--dw", "b30cb:1,b30c9:1"], env={"SR_SPORT_NOCLK": "4"})
    hang = "CORE HANG" in F.out
    late = [w for c, w in F.replies if w >> 24 == 0xFE]
    sp = txfs_spans(F.pins, 820)
    err = F.dw.get(0xB30CB, [0])[0]
    check(not hang and late and err == 1 and sp and all(b <= 240.0 for a, b in sp), "safety",
          "SPORT2 without a clock (SR_SPORT_NOCLK=4), keyed 215 ms: %s; TXERR = %d (the transmission left by the watchdog), TXFS spans %s (want "
          "over by 240 ms), %d DFX_TXIF words dropped; the 7E 00 query at 650 ms answered %s" % (
              "CORE HANG" if hang else "no core hang", err, " ".join("%.2f..%.2f" % x for x in sp), F.dw.get(0xB30C9, [0])[0],
              "%08x" % late[-1] if late else "NO"))
    # (23K) radio 2026-12-13, 23J: TXERR after 10 ms on a SPORT2 that did shift (E0000012 01000001): if channel A starts a few frames
    # after its enable, the queue keeps a standing backlog of 4..6 words while 2 a frame go out; 23J's watchdog counted backlog, 23K
    # counts frames without a word out. Model: SR_SPORT_LATE=2:4 (SPORT2 A shifts nothing in its first 4 frames).
    H = run(rtty + [(215.0, K1), (219.0, K2), (420.0, K2), (620.0, U1), (625.0, U2)], [], 0.75, pin=True,
            extra=["--dw", "b30cb:1,b30cf:1,b30d5:1"], env={"SR_SPORT_LATE": "2:4"})
    zh = iq(H)
    lv = max(abs(v) for v in zh) if zh else 0
    sp = txfs_spans(H.pins, 820)
    check(H.dw.get(0xB30CB, [1])[0] == 0 and len(sp) == 1 and sp[0][1] >= 620.0 and abs(lv - CWK) < 0.002, "safety",
          "SPORT2 A starting 4 frames late (SR_SPORT_LATE=2:4): TXERR = %d, TXFS %s (key 215 .. un-key 620), carrier %.4f (want %.4f), "
          "words out in the first ms %d, largest backlog %d" % (H.dw.get(0xB30CB, [1])[0], " ".join("%.2f..%.2f" % x for x in sp), lv, CWK,
                                                                H.dw.get(0xB30CF, [0])[0], H.dw.get(0xB30D5, [0])[0]))
    G = run(rtty + [(215.0, K1), (219.0, K2), (400.0, U1), (405.0, U2)], [], 0.75, pin=True, extra=["--dw", "b30cb:1"], env={"SR_SPORT_NOCLK": "4"})
    c1 = [w for c, w in G.replies if w >> 28 in (1, 9)]
    check("CORE HANG" not in G.out and G.dw.get(0xB30CB, [1])[0] == 0 and len(c1) > 20 and not [x for x in txfs_spans(G.pins, 820) if x[1] > 240.0],
          "safety", "SPORT2 without a clock, keyed then un-keyed at 400 / 405 ms: TXERR cleared by the un-key, %d receive status words (class 1 / 9) "
          "in the run, TXFS spans %s" % (len(c1), " ".join("%.2f..%.2f" % x for x in txfs_spans(G.pins, 820))))
    check(bool(gap), "safety", "dsp_trx time-out run: %d non-zero DFX_TXIF frames in all (before the time-out and after the new key)" % len(gap))


# ---------------------------------------------------------------------------------------------
# group stone (23E): the side tone in RECEIVE, every variant (docs/CW_KEYER.md 4.2)
# ---------------------------------------------------------------------------------------------
def env_rise(x, fs=FS):
    """10 -> 90 % time (ms) of the envelope of a keyed tone (peak per 1 ms block: +-1 ms, and a 500 Hz tone peaks only every 1 ms)
    and its steady peak"""
    blk = [max(abs(v) for v in x[i:i + 48]) for i in range(0, len(x) - 48, 48)]
    pk = sorted(blk)[int(len(blk) * 0.9)]
    i10 = next(i for i, v in enumerate(blk) if v >= 0.1 * pk)
    i90 = next(i for i, v in enumerate(blk) if v >= 0.9 * pk)
    return (i90 - i10) * 1.0, pk


def group_stone():
    RXW = 0x00400106                                # receive word 00
    for img, nm in ((RXIMAGE, "dsp_rx (TX_ENABLE 0)"), (IMAGE, "dsp_trx (23E)")):
        # (a) pitch and level on the speaker, keyed by word 00 bit 21 with bit 23 clear; no transmit side effect
        for pitch, side, tb, rise in ((600, 0x20, 0x13, 4.0), (700, 0x18, 0x33, 8.0), (500, 0x40, 0x03, 2.0)):
            res = run(settings(M_CW, tbw=tb, extra=[w43(pitch), w50(side), 0x7E000000]) + [(240.0, RXW), (250.0, RXW | 1 << 21), (450.0, RXW)], [], 0.55,
                      image=img, pin=True)
            x = mono(res, 5)
            top = max(abs(v) for v in x)
            j0 = next(i for i, v in enumerate(x) if abs(v) > 0.5 * top and max(abs(y) for y in x[i + 2000:i + 2100]) > 0.5 * top)   # the keyed tone (not a short event before it)
            seg = x[j0 + 1500:j0 + 1500 + 4096]
            pk = 2 * camp(seg, pitch)
            want = trunc7(side) * RXA_MIX
            rt, _ = env_rise(x[j0 - 480:j0 + 2400])
            sp = txfs_spans(res.pins, 620)
            cap = [w for _, w in res.replies if w >> 24 == 0xFE]
            check(abs(db(pk) - db(want)) <= 0.3 and abs(rt - 0.8 * rise) <= 1.5 and len(res.net[4]) == 0 and not sp and cap and cap[-1] & 0x80,
                  "stone", "%s: word 00 bit 21 (bit 23 clear), word 43 = %d Hz, word 50 byte 1 = %02X, word 22 bits 5..4 = %d ms: %.4f at the pitch "
                  "(want %.4f), envelope 10-90 %% %.0f ms (want %.1f), %d DFX_TXIF words, TXFS spans %s, capability %s (bit 7 = side tone in receive)" % (
                      nm, pitch, side, rise, pk, want, rt, 0.8 * rise, len(res.net[4]), sp, "%08x" % cap[-1] if cap else "none"))
            tail = x[-4000:]
            check(rms(tail) < 1e-6, "stone", "%s: silent again after the key (rms %.1f dBFS)" % (nm, db(rms(tail))))
        # (b) USB AF (word-51 mixer): word 01 bit 15 switches the tone in, word 51 byte 1 = level, byte 0 = 0x64 (law 1.0 x 0.2265)
        w01 = 0x0184FE50
        res = run(settings(M_CW, extra=[w43(600), w50(0x20), 0x51002064, w01]) + [(250.0, RXW | 1 << 21)], [], 0.45, image=img, dumps=(2, 4, 5), pin=True)
        u = mono(res, 2, 1)
        seg = u[-6000:]
        pk = 2 * camp(seg, 600)
        want = trunc7(0x20) * 0.2265 * 0.99
        check(abs(db(pk) - db(want)) <= 0.5 and len(res.net[4]) == 0 and not txfs_spans(res.pins, 520), "stone",
              "%s: USB AF (DAX_DET2 slot 1) with word 01 bit 15, word 51 = 51002064: side tone %.4f at 600 Hz (want trunc(0.7 x 0x20) x 6 / 255 x "
              "0.2265 x 0.99 = %.4f), no transmit" % (nm, pk, want))
        # (c) not keyed = the receiver bit for bit: the same words with bit 21 never set, against bit 21 keyed 250..300 ms (the
        # envelope is back at exactly 0.0 by 320 ms; F0 + 0.0 = F0): speaker and USB AF equal from 380 ms on, with a signal present
        rxw = [(T_SET + 5.0 * k, w) for k, w in enumerate([w22(M_CW), w43(600), w50(0x20), 0x51002064, w01])]
        A = run(rxw + [(240.0, RXW)], [], 0.55, image=img, dumps=(2, 5), extra=["--iq", "t:600:-40"])
        B = run(rxw + [(240.0, RXW), (250.0, RXW | 1 << 21), (300.0, RXW)], [], 0.55, image=img, dumps=(2, 5), extra=["--iq", "t:600:-40"])
        n = 2 * 9600                                # the last 200 ms (L and R)
        same5, same2 = A.net[5][-n:] == B.net[5][-n:], A.net[2][-n:] == B.net[2][-n:]
        check(same5 and same2 and rms(mono(A, 5)[-9600:]) > 1e-4, "stone", "%s: not keyed = unchanged: speaker and USB AF of the last 200 ms bit for bit "
              "equal with and without an earlier key (speaker %s, USB %s, rms %.1f dBFS)" % (nm, same5, same2, db(rms(mono(A, 5)[-9600:]))))
    # (d) in the transmit image, bit 21 in RECEIVE never touches the transmit side (USB, CW, AM, FM receive modes)
    for mode in (M_USB, M_CW, M_AM, M_FM):
        res = run(settings(mode) + [(250.0, RXW | 1 << 21), (300.0, RXW), (320.0, RXW | 1 << 21)], tone_mic(-10), 0.45, pin=True)
        check(len(res.net[4]) == 0 and not txfs_spans(res.pins, 520), "stone", "dsp_trx, receive mode %02X, word 00 bit 21 keyed twice (bit 23 clear, a mic "
              "tone present): %d DFX_TXIF words, TXFS spans %s (want none)" % (mode, len(res.net[4]), txfs_spans(res.pins, 520)))


# ---------------------------------------------------------------------------------------------
# group att (23G): 7E 05 00 LL, LL dB of attenuation on every transmit output after the modulators (default 0)
# ---------------------------------------------------------------------------------------------
def group_att():
    rtty = settings(M_RTTY, extra=[0x4201C222])
    key = [(215.0, 0x00800902), (219.0, 0x00800912)]
    def steady(res):
        z = iq(res)
        return sum(abs(v) for v in z[-4000:]) / 4000.0, z
    # (a) the stock adjust-mode carrier at LL = 32 (and the clamp: LL = 0x63 = 60 dB), capability bit 15
    for ll, eff in ((32, 32), (12, 12), (0x63, 60)):
        res = run(rtty + [(T_SET, 0x7E050000 | ll), (T_SET, 0x7E000000)] + key, [], 0.45)
        lev, _ = steady(res)
        want = CWK * 10 ** (-eff / 20.0)
        cap = [w for _, w in res.replies if w >> 24 == 0xFE]
        check(abs(db(lev) - db(want)) <= 0.1 and cap and cap[-1] & 0x8000, "att", "7E0500%02X: RTTY-mark carrier |z| = %.6f (want 0.2645 x 10^(-%d / 20) = "
              "%.6f, %+.3f dB), 7E 00 reply %s (bit 15 = this attenuator)" % (ll, lev, eff, want, db(lev) - db(want), "%08x" % cap[-1] if cap else "none"))
    # (b) LL = 0 leaves every output bit for bit as without the word; LL = 20 scales SSB, CW, AM, FM by exactly -20 dB
    cases = [("USB, mic tone", settings(M_USB) + [(T_TX, W_TX)], tone_mic(-30)), ("CW keyed", settings(M_CW) + [(T_TX, 0x00800516), (230.0, W_KEYDN)], []),
             ("AM, mic tone", settings(M_AM) + [(T_TX, W_TX)], tone_mic(-30)), ("FM, mic tone", settings(M_FM) + [(T_TX, W_TX)], tone_mic(-30))]
    # Any extra word moves the frames in which the set-up takes effect against the mic stimulus (the link is polled), so "with" and
    # "without" a word are compared with the SAME word timing: A sends 7E050014 then 7E050000 (back to 0 dB), B sends 7E050000 twice:
    # DFX_TXIF bit for bit equal = 0 dB is the untouched path (TXATTON = 0: nothing multiplied). C: 7E050014 kept = -20 dB.
    for name, words, src in cases:
        A = run([(150.0, 0x7E050014), (160.0, 0x7E050000)] + words, src, 0.5)
        B = run([(150.0, 0x7E050000), (160.0, 0x7E050000)] + words, src, 0.5)
        C = run([(150.0, 0x7E050014), (160.0, 0x7E050014)] + words, src, 0.5)
        ra, rc_ = rms(iq(B)[-6000:]), rms(iq(C)[-6000:])
        check(A.net[4] == B.net[4] and len(A.net[4]) > 20000 and abs(db(rc_) - db(ra) + 20.0) <= 0.1, "att",
              "%s: 7E050014 then 7E050000 = 7E050000: DFX_TXIF bit for bit (%d words); 7E050014: %.3f dB against 0 dB (want -20.00 +- 0.1)" % (
                  name, len(A.net[4]), db(rc_) - db(ra)))
    # and the word absent altogether (no mic stimulus, so the set-up's frame is irrelevant): CW keyed, carrier only
    words = settings(M_CW) + [(T_TX, 0x00800516), (230.0, W_KEYDN)]
    A, B = run(words, [], 0.5), run([(150.0, 0x7E050000)] + words, [], 0.5)
    a4, b4 = A.net[4], B.net[4]                    # (the extra word shifts the keying by a frame or two: compared after aligning whole frames)
    sh = [k for k in range(-8, 9) if len(a4) > 21000 and len(b4) > 21000 and
          a4[len(a4) - 20000 - 2 * max(k, 0) - 20:len(a4) - 2 * max(k, 0) - 20] == b4[len(b4) - 20000 - 2 * max(-k, 0) - 20:len(b4) - 2 * max(-k, 0) - 20]]
    check(bool(sh), "att", "CW keyed: no 7E 05 word at all against 7E050000: DFX_TXIF bit for bit over the last 20000 words, aligned by %s frames "
          "(%d / %d words)" % (sh[:1], len(a4), len(b4)))


# ---------------------------------------------------------------------------------------------
# group budget
# ---------------------------------------------------------------------------------------------
def group_budget():
    cfg = [("USB, MIC", settings(M_USB) + [(T_TX, W_TX)], [(7, tones_r((1000, -26)))]),
           ("USB, MIC, compressor", settings(M_USB, extra=[0x4057BDEF]) + [(T_TX, W_TX)], [(7, tones_r((1000, -26)))]),
           ("LSB, MIC", settings(M_LSB) + [(T_TX, W_TX)], [(7, tones_r((1000, -26)))]),
           ("USB, over-driven (limiter working)", settings(M_USB, mic=0xFF) + [(T_TX, W_TX)], [(7, tones_r((1000, -3)))]),
           ("USB, MIC, gate + TX EQ +10/+10/+10 (23W)", settings(M_USB, extra=[0x7E08FFFF]) + [(T_TX, W_TX)], [(7, tones_r((1000, -26)))]),
           ("USB, over-driven, gate + TX EQ +10/+10/+10, RX EQ on (23W)", settings(M_USB, mic=0xFF, extra=[0x7E08FFFF, 0x7E09FFFF]) + [(T_TX, W_TX)], [(7, tones_r((1000, -3)))]),
           ("USB, MIC, panorama 30 frames/s 48 kHz on the transmit output (23Y)", settings(M_USB, extra=[0x6C030000]) + [(T_TX, W_TX)], [(7, tones_r((1000, -26)))]),
           ("USB, over-driven, gate + TX EQ +10, RX EQ, panorama 30 frames/s 6 kHz averaged (23Y)", settings(M_USB, mic=0xFF, extra=[0x7E08FFFF, 0x7E09FFFF, 0x6C030308]) + [(T_TX, W_TX)], [(7, tones_r((1000, -3)))]),
           ("USB, MIC, CESSB default level (27E)", settings(M_USB, extra=[w7e0e(1)]) + [(T_TX, W_TX)], [(7, tones_r((1000, -26)))]),
           ("USB, over-driven, CESSB 12 dB + gate + TX EQ +10, RX EQ, panorama 30 frames/s 6 kHz averaged (27E)", settings(M_USB, mic=0xFF, extra=[0x7E08FFFF, 0x7E09FFFF, 0x6C030308, w7e0e(1, 12)]) + [(T_TX, W_TX)], [(7, tones_r((1000, -3)))]),
           ("LSB, over-driven, CESSB 12 dB, panorama 30 frames/s 48 kHz (27E)", settings(M_LSB, mic=0xFF, extra=[0x6C030000, w7e0e(1, 12)]) + [(T_TX, W_TX)], [(7, tones_r((1000, -3)))]),
           ("CW keyed, side tone", settings(M_CW, extra=[w43(600), w50(0x40)]) + [(T_TX, 0x00800516), (230.0, W_KEYDN)], []),
           ("AM", settings(M_AM) + [(T_TX, W_TX)], [(7, tones_r((1000, -26)))]),
           ("FM", settings(M_FM) + [(T_TX, W_TX)], [(7, tones_r((1000, -26)))]),
           ("FM, CTCSS, side tone, VOX", settings(M_FM, extra=[0x610C0000, w43(600), w50(0x20)]) + [(T_TX, 0x00b00512), (230.0, 0x00b00512 | 1 << 21)], [(7, tones_r((1000, -26)))]),           ("RTTY FSK", settings(M_RTTY, extra=[0x4201C222]) + [(T_TX, 0x00808516)], []),
           ("data: CPU audio (7E020100)", settings(M_USB, extra=[w7e02(1)]) + [(T_TX, W_TX)], [(11, "l:1000:-6")]),
           ("data: CPU IQ (7E020200)", settings(M_USB, extra=[w7e02(2)]) + [(T_TX, W_TX)], [(11, "t:800:-6")]),
           ("receiving, TX_ENABLE = 1 (idle cost of tx_sample)", [], []),
           ("receiving, RX EQ +10/+10/+10 (23W)", [(T_SET, W_RX), (T_SET + 5.0, 0x7E09FFFF)], [])]
    worst = 0
    for name, w, ni in cfg:
        a = run(sorted(w, key=lambda t: t[0]), ni, 0.35, dumps=(4,))
        b = run(sorted(w, key=lambda t: t[0]), ni, 0.5, dumps=(4,))
        if name.startswith("receiving"):
            A = run(sorted(w, key=lambda t: t[0]), [], 0.30, dumps=(4,), extra=["--iq", "t:1000:-40"])
            B = run(sorted(w, key=lambda t: t[0]), [], 0.45, dumps=(4,), extra=["--iq", "t:1000:-40"])
            per = (B.insns - A.insns) / (0.15 * FS)
            rx = per
            check(per <= 1260, "budget", "%s: %.0f instructions per frame (the receive path of dsp_rx + USB AF + panorama hooks: limit 1260 = 24.6 %% of the frame; 1200 until 23U, + 50 for the 23W receive equalizer, owner request 2026-12-14, + 10 in 25S for the speaker queue flush at every frame start: radio 20261217v03 lost ~110 speaker frames a second without it; transmit frames may use 2500)" % (name, per))
            continue
        per = (b.insns - a.insns) / max(b.frames - a.frames, 1)
        worst = max(worst, per)
        check(per <= BUDGET_MAX, "budget", "%s: %.0f instructions per transmit frame = %.1f %% of the 5120 cycles (limit %d)" % (name, per, per / 51.2, BUDGET_MAX))
    print("INFO worst transmit case %.0f instructions per frame = %.1f %% of the 5120 cycles" % (worst, worst / 51.2))


# ---------------------------------------------------------------------------------------------
# ---------------------------------------------------------------------------------------------
# group keying
# ---------------------------------------------------------------------------------------------
LK_CL0_ADDR = 0xB210A                              # LK + 10: class-0 word (src/board.inc)
TONE_ST_ADDR = 0xB231F                             # RD + 31
CW_RISE = ((3.8055554e-3, 2.8541663e-3, 1.9027777e-3, 1.4270832e-3), (2.537037e-3, 2.2833333e-3, 1.9027777e-3, 1.4270832e-3))   # [I b8d88]
CW_FALL = (1.0416666e-2, 5.208333e-3, 3.4722222e-3, 2.6041665e-3)                                                              # [I b8d90]
ST_RISE = (0.0625, 0.03125, 0.020833334, 0.015625)                                                                             # [I b450c] per 8 kHz sample


def cl0(res):
    return res.dw[LK_CL0_ADDR][0]


def run_dw(tcmd, ni=(), secs=0.5, extra=(), **kw):
    return run(tcmd, ni, secs, extra=["--dw", "%x:1" % LK_CL0_ADDR] + list(extra), **kw)


def first_cross(env, level, start=0):
    return next(i for i in range(start, len(env)) if env[i] >= level)


def group_keying():
    # ---- A: the ramp follows word 00 bit 4 (not bit 23) [I 12e51f]: 22 ms up (9.47e-4 per sample), fast down once the hold-off is over (5.95e-3)
    W4 = 0x00800502                                 # bit 23 on, bit 4 off
    W4ON = 0x00800512
    res = run(settings(M_USB) + [(T_TX, W4), (300.0, W4ON), (400.0, W4), (440.0, W_RX)], [(7, tones_r((1000, -30)))], 0.55, pin=True)
    z = iq(res)
    env = [abs(v) for v in z]
    rise_c = next(c for c, v in edges(res.pins, FL_TXFS) if v)
    fin = max(env)
    i_on = first_cross(env, 0.01 * fin)
    exp_on = (300.0 - 215.0) * 48.0
    t1, t99 = first_cross(env, 0.01 * fin), first_cross(env, 0.99 * fin)
    i_nz = next(i for i, v in enumerate(z) if v != 0)
    check(abs(i_nz - exp_on) <= 150 and abs((t99 - t1) - 0.98 / 9.4696973e-4) <= 25, "keying",
          "bit 23 set, bit 4 clear: output exactly zero for %d frames (bit 4 arrives at about frame %.0f); then 1 -> 99 %% in %d frames (ICOM 0.98 / 9.47e-4 = %.0f, linear [I 12e4d7])" % (i_nz, exp_on, t99 - t1, 0.98 / 9.4696973e-4))
    j99 = max(i for i, v in enumerate(env) if v >= 0.99 * fin)
    j1 = next(i for i in range(j99, len(env)) if env[i] < 0.01 * fin)
    check(abs((j1 - j99) - smooth_frames(0.99, 0.01)) <= 6 and env[-1] == 0.0, "keying",
          "bit 4 cleared after the hold-off: 99 -> 1 %% in %d frames ((25A) always 2.6e-3 a frame, S-shaped: %.0f; ICOM 0.98 / 5.95e-3 = %.0f linear "
          "[I 12e52b: 0x3bc30c31])" % (j1 - j99, smooth_frames(0.99, 0.01), 0.98 / 5.9523809e-3))
    # ---- B: a change of word 22 bits 3..0 starts the 490-block hold-off: the ramp goes down at 2.6e-3, stays at 0, then rises again [I 12e4fb..12e50e]
    res = run(settings(M_USB) + [(T_TX, W_TX), (300.0, w22(M_USB, 0x19))], [(7, tones_r((1000, -30)))], 0.55)
    z = iq(res)
    env = [abs(v) for v in z]
    fin = max(env)
    i_hi = first_cross(env, 0.99 * fin, 3000)
    i_dn = next(i for i in range(i_hi, len(env)) if env[i] < 0.99 * fin * 0.98)
    i_lo = next(i for i in range(i_dn, len(env)) if env[i] < 0.01 * fin)
    i_up = first_cross(env, 0.01 * fin, i_lo)
    i_top = first_cross(env, 0.99 * fin, i_up)
    fall = (i_lo - i_dn)
    zero = i_up - i_lo
    check(abs(fall - smooth_frames(0.99 * 0.98, 0.01)) <= 12 and abs(zero - (1960 - 0.99 / 2.6041665e-3 + 0.01 / 2.6e-3)) <= 80 and abs((i_top - i_up) - 0.98 / 9.4696973e-4) <= 25, "keying",
          "word 22 bits 3..0 changed while bit 4 is set: down in %d frames (ICOM 2.6e-3 per sample: ~%.0f), zero for %d frames (hold-off 490 blocks = 1960 frames from the change), up again in %d frames (~%.0f)" % (
              fall, 0.97 / 2.6041665e-3, zero, i_top - i_up, 0.98 / 9.4696973e-4))
    # ---- C: AM ramp 1.145e-4 per sample [I 12e4d4]
    res = run(settings(M_AM) + [(T_TX, W_TX)], [], 0.55)
    env = [abs(v) for v in iq(res)]
    fin = max(env)
    t10, t90 = first_cross(env, 0.1 * fin), first_cross(env, 0.9 * fin)
    check(abs((t90 - t10) - 0.8 / 1.1448413e-4) <= 80 and abs(fin - 0.5 * FULL) < 0.002, "keying",
          "AM: 10 -> 90 %% of the carrier in %d frames = %.1f ms (ICOM 0.8 / 1.145e-4 = %.0f frames, 8.5 times slower than the other modes), carrier %.4f" % (t90 - t10, (t90 - t10) / 48.0, 0.8 / 1.1448413e-4, fin))
    # ---- D: CW rise / fall tables by word 22 bits 5..4 and word 13 [I 12edc6..12edde]
    def cw_case(idx, w13=None):
        ex = [w43(600), w50(0x10)] + ([0x13000000 | w13] if w13 is not None else [])
        res = run(settings(M_CW, tbw=0x03 | idx << 4, extra=ex) + [(T_TX, 0x00800516), (250.0, W_KEYDN), (300.0, W_KEYUP)], [], 0.4)
        e = [abs(v) for v in iq(res)]
        a10, a90 = first_cross(e, 0.1 * CWK), first_cross(e, 0.9 * CWK)
        b90 = next(i for i in range(a90, len(e)) if e[i] < 0.9 * CWK)
        b10 = next(i for i in range(b90, len(e)) if e[i] < 0.1 * CWK)
        return a90 - a10, b10 - b90
    cases = [(i, None) for i in range(4)] + [(i, 0xB69E0) for i in range(4)] + [(1, 0xB69DF)]
    out = pmap(lambda c: cw_case(*c), cases)
    ok, txt = True, []
    for (idx, w13), (r, f) in zip(cases, out):
        hi = 1 if (w13 is not None and w13 >= 0xB69E0) else 0
        wr, wf = 0.8 / CW_RISE[hi][idx], 0.8 / CW_FALL[idx]
        ok &= abs(r - wr) <= 3 and abs(f - wf) <= 3
        txt.append("%d%s: %d/%d (%.0f/%.0f)" % (idx, "h" if hi else "", r, f, wr, wf))
    check(ok, "keying", "CW 10..90 %% rise / fall in frames for word 22 bits 5..4 = 0..3 (h: word 13 >= 0xB69E0): %s (ICOM's tables b8d88 / b8d90)" % ", ".join(txt))
    # ---- E: which bit keys what: bit 16 = CW carrier [I 12edd2], bit 21 = side tone [I 12a543]; class-0 bits 15 / 25 [I 12ee5e, 12a560]
    cases = [("bits 21 + 16 down", 0x00a10516, 1, 1), ("bit 16 only", 0x00810516, 0, 1), ("bit 21 only", 0x00a00516, 1, 0), ("both up", 0x00800516, 0, 0)]
    for name, word, want_tone, want_car in cases:
        res = run_dw(settings(M_CW, extra=[w43(600), w50(0x10)]) + [(T_TX, 0x00800516), (250.0, word)], [], 0.4)
        e = [abs(v) for v in iq(res)]
        car = max(e[-2000:]) > 0.9 * CWK
        x = mono(res, 5)
        tone = max(abs(v) for v in x[-2000:]) > 0.3 * trunc7(0x10) * RXA_MIX     # the side tone behind ICOM's speaker mixer (AF byte 0x33): about 0.0026
        c = cl0(res)
        check(car == bool(want_car) and tone == bool(want_tone) and bool(c >> 15 & 1) == bool(want_car) and bool(c >> 25 & 1) == bool(want_tone), "keying",
              "%s (%08X): CW carrier %s, side tone %s, class-0 word %08X (bit 15 = TX envelope, bit 25 = side tone envelope)" % (name, word, "on" if car else "off", "on" if tone else "off", c))
    res = run_dw(settings(M_USB) + [(T_TX, W_TX), (300.0, W_RX)], [(7, tones_r((1000, -30)))], 0.45)
    c_end = cl0(res)
    res = run_dw(settings(M_USB) + [(T_TX, W_TX)], [(7, tones_r((1000, -30)))], 0.45)
    check(not (c_end >> 15 & 1) and (cl0(res) >> 15 & 1), "keying", "SSB: class-0 bit 15 set while the ramp is above 0 (%08X), clear after the end of the transmission (%08X) [I 12e574..12e580]" % (cl0(res), c_end))
    # ---- F: side-tone envelope tables [I 12a53b..12a572]: 2 / 4 / 6 / 8 ms rise (10..90 %: 0.8 of that) to TONE_ST
    def st_case(idx):
        res = run(settings(M_CW, tbw=0x03 | idx << 4, extra=[w43(900), w50(0x20)]) + [(T_TX, 0x00800516), (250.0, 0x00a00516)], [], 0.4)
        x = mono(res, 5)
        j0 = next(i for i in range(9000, len(x)) if abs(x[i]) > 1e-7)     # after the start-up beep (net 5 starts 1847 frames late: index 10153 = the key at 250 ms)
        pk = [max(abs(v) for v in x[max(j0, j0 + k - 26):j0 + k + 27]) for k in range(0, 900)]     # centred window: no lead / lag
        top = max(pk)
        return first_cross(pk, 0.99 * top) / 48.0
    r = pmap(st_case, range(4))
    want = [2.0 * k for k in (1, 2, 3, 4)]
    check(all(abs(a - b) <= 0.9 for a, b in zip(r, want)), "keying", "side tone rise to the final level for word 22 bits 5..4 = 0..3: %s ms (ICOM 1 / step = 16 / 32 / 48 / 64 samples of 8 kHz = %s ms, +-0.9 ms for the sine's own peaks)" % (
        " ".join("%.2f" % a for a in r), " ".join("%.1f" % b for b in want)))
    # ---- G: bits 23 and 22 together: ICOM's receive chain drops TXFS again; we never transmit [decision]
    res = run([(T_SET, w22(M_USB)), (T_TX, 0x00c00512)], [(7, tones_r((1000, -30)))], 0.4, pin=True)
    cls = sorted(set(w >> 28 for _, w in res.replies))
    check(len(res.net[4]) == 0 and len(edges(res.pins, FL_TXFS)) == 1 and 2 not in cls, "keying",
          "word 00 with bits 23 and 22 set: no word on net 4, TXFS never raised, no class-2 status (reply classes %s)" % cls)
    # ---- H: TXFS drops in the first frame with bit 22 set; with bit 22 clear it is held for 48 frames [G] and then dropped
    def fall_of(word):
        res = run([(T_SET, w22(M_USB)), (T_TX, W_TX), (300.0, word)], [(7, tones_r((1000, -30)))], 0.4, pin=True)
        e = edges(res.pins, FL_TXFS)
        return e[2][0] / FRAME_CYC if len(e) >= 3 else None
    fa, fb = fall_of(W_RX), fall_of(0x00000506)
    check(fa is not None and fb is not None and 44 <= fb - fa <= 50, "keying",
          "TXFS after the end of the transmission: with bit 22 set it falls at once; with bit 22 clear it is held %.1f frames longer (DROP_FRAMES = 48 [G]; ICOM waits for the receive chain [I 12d0d3])" % ((fb or 0) - (fa or 0)))


# ---------------------------------------------------------------------------------------------
# group ctcss
# ---------------------------------------------------------------------------------------------
def group_ctcss():
    def ct(mode, idx, bit20=True, mic=None, secs=0.45):
        w0 = 0x00800512 | (1 << 20 if bit20 else 0)
        res = run(settings(mode, extra=[0x61000000 | idx << 16]) + [(T_TX, w0)], mic or [], secs)
        return window_of(iq(res), 3000, 8192)
    # FM: tone only (no microphone): peak deviation 0.1 x 5000 = 500 Hz, FM-N 0.1397 x 2500 = 349 Hz [I 12f696 / 12f69c]; the frequency is table value x 6000 Hz
    # (entries 0, 12 and 51 of DM b92bc: 0.011166667, 0.016666668, 0.29166666 half turns per 12 kHz sample = 67.0, 100.0, 1750.0 Hz)
    for mode, name, dev in ((M_FM, "FM", 500.0), (M_FMN, "FM-N", 0.13970 * 2500.0)):
        for idx in (0, 12, 51):
            fq = (0.011166667, 0.016666668, 0.29166666)[(0, 12, 51).index(idx)] * 6000.0
            z = ct(mode, idx)
            fr = inst_freq(z)
            pk = max(fr)
            n = len(fr)
            # the tone frequency: the position of the strongest line of the instantaneous frequency (Hann-windowed single-bin DFT, 0.1 Hz grid +-1 Hz)
            best = max(((abs(sum(fr[k] * (0.5 - 0.5 * math.cos(2 * math.pi * k / n)) * cmath.exp(-2j * math.pi * f * k / FS) for k in range(0, n, 2))), f) for f in [fq + d * 0.25 for d in range(-8, 9)]))
            ok = abs(pk - dev) <= 0.04 * dev and abs(best[1] - fq) <= 0.6
            check(ok, "ctcss", "%s, word 61 index %d, bit 20: tone %.1f Hz (table %.1f Hz), peak deviation %.0f Hz (want %.0f = %.4f x %d Hz [I 12f64f, 12f403])" % (
                name, idx, best[1], fq, pk, dev, dev / (5000.0 if name == "FM" else 2500.0), 5000 if name == "FM" else 2500))
    z = ct(M_FM, 12, bit20=False)
    check(max(abs(v) for v in inst_freq(z)) < 2.0, "ctcss", "FM, bit 20 clear: no tone (peak deviation %.2f Hz)" % max(abs(v) for v in inst_freq(z)))
    # the level adds to the speech: FM with a 1 kHz tone at x = 0.5 and CTCSS: peak deviation = 2500 + 500 within 3 %
    z = ct(M_FM, 12, mic=tone_mic(-18.06))
    pk = max(inst_freq(z))
    check(abs(pk - 3000.0) <= 120.0, "ctcss", "FM, 1 kHz speech at half deviation plus CTCSS 100 Hz: peak deviation %.0f Hz (want about 2500 + 500, the tone is added to the audio [I 12ea91])" % pk)
    # DTCS (word 00 bit 19, code in word 61 bits 8..0, bit 9 = inverted) [I 12f420, 12f48a]: 23 bits LSB first, 12 data bits = 1 0 0 + the 9-bit code, Golay (23,12)
    # parity (x^11 + x^10 + x^6 + x^5 + x^4 + x^2 + 1) in bits 22..12, 356 frames per bit, bit 1 = -0.1, bit 0 = +0.1 of the audio scale, level 0.1 in FM and FM-N
    def dcs_word(code, inv):
        d = 0x800 | code
        r = d << 11
        for i in range(22, 10, -1):
            if r >> i & 1:
                r ^= 0xC75 << (i - 11)
        w = d | (r << 12)
        return w ^ 0x7FFFFF if inv else w

    def dcs_case(mode, code, inv, name):
        w61 = 0x61000000 | (0x200 if inv else 0) | code
        res = run(settings(mode, extra=[w61]) + [(T_TX, 0x00880512)], [], 0.6)
        z = iq(res)
        fr = inst_freq(z)
        bits = []
        for k in range(23):
            n = 8188 + 356 * k + 280 + 16
            bits.append(1 if fr[n] < 0 else 0)
        got = sum(b << k for k, b in enumerate(bits))
        pk = max(abs(f) for f in fr[8188 + 300:8188 + 300 + 8188])
        dev = 0.1 * (5000.0 if mode == M_FM else 2500.0)
        want = dcs_word(code, inv)
        check(got == want and abs(pk - dev) <= 0.05 * dev, "ctcss", "%s DTCS code %03o%s: bits sent (LSB first) %s = %06X (standard DCS word %06X), peak deviation %.0f Hz (want %.0f = 0.1 x %d Hz) [I 12f41d, 12f48a]" % (
            name, code, "I" if inv else "N", format(got, "023b"), got, want, pk, dev, 5000 if mode == M_FM else 2500))
    for mode, name, code, inv in ((M_FM, "FM", 0o023, False), (M_FM, "FM", 0o754, True), (M_FMN, "FM-N", 0o251, False)):
        dcs_case(mode, code, inv, name)
    # USB: the tone is audio: a line at +100 Hz of 0.1 x 0.70087, unwanted side band far down
    z = ct(M_USB, 12)
    a1, a2 = camp(z, 100.0), camp(z, -100.0)
    check(abs(db(a1) - db(0.1 * FULL)) <= 0.5 and db(a2) < db(a1) - 50, "ctcss", "USB, index 12, bit 20: line at +100 Hz %.4f (want 0.1 x 0.70087 = %.4f), image at -100 Hz %.1f dB" % (a1, 0.1 * FULL, db(a2) - db(a1)))


# ---------------------------------------------------------------------------------------------
# group vox
# ---------------------------------------------------------------------------------------------
def vox_h(f, rate=12000.0):
    z1 = cmath.exp(-2j * math.pi * f / rate)
    return abs(0.41720167 * (1 - z1) / (1 - 0.81704932 * z1) * (1 + z1) / (1 - 0.081584118 * z1))


def vox_thr(b2):
    c1, c2, c3, c4 = fbits(0x3a4309e9), fbits(0x3a8c4027), fbits(0x3c2a7798), fbits(0x3fd39a94)
    t = (b2 * c1 + c2) if b2 < 0xAB else (b2 * c3 - c4)
    t = min(t, 0.99999)
    return 1.65 * t, 1.485 * t


def group_vox():
    W_RXV = 0x00400302                              # word 00 with bit 2 clear: the microphone is not muted (the stock word 00400306 mutes it [I 128f43])
    def vox(b2, segs, secs=0.9, b1=0, extra=(), ni=()):
        w57 = 0x57000000 | b2 << 16 | b1 << 8
        ni = list(ni) + [(7, ";".join("r:1000:%g@%g:%g" % (db_, t0, t1) for db_, t0, t1 in segs))]
        res = run_dw([(T_SET, W_RXV), (T_SET, w57)] + list(extra), ni, secs)
        return cl0(res)
    att, rel = vox_thr(0x40)
    h = vox_h(1000.0)
    a_on, a_off, a_mid = 1.3 * att / h, 0.7 * att / h, 0.99 * att / h     # a_mid: sampled peaks 0.966..1 of this: between release and attack
    d = lambda a: 20 * math.log10(a)
    c_on = vox(0x40, [(d(a_on), 0, 900)])
    c_off = vox(0x40, [(d(a_off), 0, 900)])
    check(bool(c_on >> 5 & 1) and not (c_off >> 5 & 1), "vox", "word 57 byte 2 = 40: attack threshold 1.65 x %.4f = %.4f of the filtered microphone peak (filter gain at 1 kHz %.3f): tone at 1.3 x -> bit 5 set (%08X), at 0.7 x -> clear (%08X) [I 12f78c, 12f8d2]" % (att / 1.65, att, h, c_on, c_off))
    c_rel = vox(0x40, [(d(a_on), 0, 300)], secs=1.4)
    check(not (c_rel >> 5 & 1), "vox", "tone stops after 300 ms: bit 5 clear again after 1.1 s of silence (smoothed level 0.95 / 0.05 per window of 97 blocks, below the release threshold %.4f [I 12f8c3..12f912])" % rel)
    c_hys_on = vox(0x40, [(d(a_on), 0, 300), (d(a_mid), 300, 9000)], secs=1.5)
    c_hys_off = vox(0x40, [(d(a_mid), 0, 9000)], secs=1.5)
    check(bool(c_hys_on >> 5 & 1) and not (c_hys_off >> 5 & 1), "vox", "hysteresis: a level between release (%.4f) and attack (%.4f) keeps bit 5 set after a loud start (%08X) and does not set it from silence (%08X)" % (rel, att, c_hys_on, c_hys_off))
    c_ff = vox(0xFF, [(d(0.5), 0, 900)])
    check(not (c_ff >> 5 & 1), "vox", "word 57 byte 2 = FF forces bit 5 clear even with a loud microphone (%08X) [I 12f8e8: b9c93]" % c_ff)
    c_mute = vox(0x40, [(d(a_on), 0, 900)], extra=[(T_SET + 1, 0x00400306)])
    check(not (c_mute >> 5 & 1), "vox", "word 00 bit 2 set (microphone muted, the stock RX word 00400306): bit 5 stays clear (%08X) [I 128f43]" % c_mute)
    # anti-VOX: the speaker signal above 24 x threshold(byte 1) sets bit 4 [I 12f6c9..12f6f7]
    def avox(b1, loud=True, af=0x70, mic=None):
        res = run_dw([(T_SET, W_RXV), (T_SET, 0x57400000 | b1 << 8), (T_SET, 0x50000000 | af)], [(7, mic)] if mic else [], 0.7, extra=["--iq", "t:1000:-30" if loud else "t:1000:-120"])
        return cl0(res)
    c_a, c_b, c_c = avox(0), avox(0x80), avox(0, loud=False)
    check(bool(c_a >> 4 & 1) and not (c_b >> 4 & 1) and not (c_c >> 4 & 1), "vox", "anti-VOX, speaker peak 0.25 (AF byte 70): word 57 byte 1 = 00 (threshold 24 x 1.41e-3 = 0.034) -> bit 4 set (%08X), byte 1 = 80 (threshold 0.29) -> clear (%08X), silent speaker -> clear (%08X) [I 12f703, 12f6c9]" % (c_a, c_b, c_c))
    # byte 1 = FF: a tripped anti-VOX also clears bit 5 [I 12f6e3: b9c94]; byte 1 = FE: it does not. Speaker peak 0.61 (AF byte 99) > 0.52, microphone loud.
    mic = "r:1000:%g" % (20 * math.log10(1.5 * att / h))
    c_f, c_e = avox(0xFF, af=0x99, mic=mic), avox(0xFE, af=0x99, mic=mic)
    check(bool(c_f >> 4 & 1) and not (c_f >> 5 & 1) and bool(c_e >> 4 & 1) and bool(c_e >> 5 & 1), "vox", "anti-VOX tripped with a loud microphone: word 57 byte 1 = FF -> bit 4 set, bit 5 cleared (%08X); byte 1 = FE -> bit 4 set, bit 5 stays (%08X)" % (c_f, c_e))
    res = run_dw([(T_SET, W_RXV), (T_SET, 0x57400000)], [], 0.7)
    check(res.dw[LK_CL0_ADDR][0] == 0, "vox", "nothing at all: class-0 word %08X" % res.dw[LK_CL0_ADDR][0])


# ---------------------------------------------------------------------------------------------
# group mic (23Q): the microphone through the AK4951 model (IC251, RIN1, mic amp +18 dB since 23U, +21 dB before) instead of a stimulus on the SPORT3 B net
# ---------------------------------------------------------------------------------------------
MIC_MG = 10 ** (12 / 20.0)                          # (23W) 02 = 04: MGAIN +12 dB [AK4951 p.15, 3 dB steps] (23U: 02 = 06, +18 dB; 23Q / 23S: 02 = 07, +21 dB)


def mic_case(slip, lin1, image=None):
    """USB keyed, 1 kHz at -20 dBFS (after the mic amp) on RIN1, a DC of `lin1` on LIN1 (open, CP255: SM p.81; radio 23O read
    0.999999 there), optionally one SPORT3 B word lost after 4000 words (the L / R pairing slips) -> (z, dw)"""
    ext = ["--ain", "251:RIN1:1000:%g" % (0.1 / MIC_MG), "--dw", "b30e0:8,b30f1:2,b30d8:1"]
    if lin1:
        ext += ["--ain", "251:LIN1:0:%g" % lin1]
    env = {"SR_SPORT_SLIP": "3:1:4000"} if slip else None
    res = run(settings(M_USB) + [(T_TX, W_TX)], [], 1.5, image=image, extra=ext, env=env)    # 1.5 s: the 0.5 s means settle
    return window_of(iq(res), 3000, 8192), res.dw


def group_mic():
    ref = run(settings(M_USB) + [(T_TX, W_TX)], [(7, tones_r((1000, -20)))], 0.45)
    zr = window_of(iq(ref), 3000, 8192)
    r1 = camp(zr, 1000.0)
    cases = [("RIN1 only", False, 0.0), ("RIN1 + LIN1 at +FS DC", False, 0.99), ("RIN1 + LIN1 at +FS DC + one word lost", True, 0.99)]
    outs = pmap(lambda c: mic_case(c[1], c[2]), cases)
    for (name, slip, lin1), (z, dw) in zip(cases, outs):
        a = camp(z, 1000.0)
        car = db(camp(z, 0.0)) - db(a)
        lv = db(a) - db(r1)
        check(abs(lv) <= 0.5 and car <= -40, "mic", "%s: USB 1 kHz %+.2f dB against the SPORT3 B stimulus (want +-0.5), carrier %.1f dB below "
              "it (want <= -40)" % (name, lv, car))
        f = lambda w: struct.unpack("<f", struct.pack("<I", w))[0]
        raw = dw.get(0xb30e0, [])
        mean, ms = (f(dw[0xb30f1][0]), f(dw[0xb30f1][1])) if 0xb30f1 in dw else (9.9, 9.9)
        rms_want = 0.1 / math.sqrt(2)
        ok = abs(mean) < 0.01 and 0.9 * rms_want <= math.sqrt(max(ms, 0)) <= 1.03 * rms_want and len(raw) == 8
        # mono ADC: L and R slots carry the same RIN1 sample (adjacent words differ by little against the 0.1 FS tone)
        # (a lost word moves the pairs by one: either offset)
        sv = [(w ^ 0x80000000) - 0x80000000 for w in raw]
        ok &= any(all(abs(sv[k] - sv[k + 1]) < 0.02 * 2 ** 31 for k in range(o, 7, 2)) for o in (0, 1)) if len(raw) == 8 else False
        check(ok, "mic", "%s: IN_MIC mean %.4f, RMS %.4f (want 0, %.4f -10/+3 %%: the 0.5 s mean still settles), raw RXSP3B %s (L = R: mono ADC)" % (
            name, mean, math.sqrt(max(ms, 0)), rms_want, " ".join("%08x" % w for w in raw)))


# ---------------------------------------------------------------------------------------------
# group limiter (23S): the microphone DC block and the peak limiter into the modulator; the 7E 02 03 test tone unchanged
# ---------------------------------------------------------------------------------------------
# DW words (src/tx.inc): IN_MIC b304b, MICMEAN b30f1 (E56), MICMS b30f2 (E57), IN_MICH b30f4, HPMEAN b30f5 (E59), AGENV b30f6,
# AGG b30f8 (E5B), AGGMIN b30f9 (E5C), MODMS b30fa (E5A)
LIM_DW = ["--dw", "b30f1:2,b30f4:2,b30f8:3,b3111:2"]     # (23U) + MICPKB b3111 (E5D), ALCRMIN b3112 (E5F)
# 23Q's transmit IF with the internal test tone (7E 02 03 00), first 26000 words of net 4, sha256[:16], with and without a -0.5 dBFS
# 1500 Hz microphone tone: measured on 23Q (ifdsp build of 2026-12-13, O705RX23Q e695e681) before the 23S changes
TQ_SHIFT = 4                                       # (25G) the 2 extra zero frames (4 words) every key queues ahead of the first one: the stream is 23Q's from word 4 on
TONE_REF = {"USB": "7427bf419ba80f32", "LSB": "5a0166e7ce190e9c", "AM": "ed6435b1918dd129", "FM": "4ba94b379e0066f7"}


def fdw(dw, a, k=0):
    return struct.unpack("<f", struct.pack("<I", dw[a][k]))[0] if a in dw else float("nan")


def harm(z, f0, sgn=1, n=6):
    """(fundamental, THD) of z at sgn x f0 with the harmonics sgn x k f0, k = 2..n (Hann DFT)"""
    a = camp_multi(z, [sgn * k * f0 for k in range(1, n + 1)])
    return a[0], math.sqrt(sum(v * v for v in a[1:])) / max(a[0], 1e-12)


def group_limiter():
    import hashlib
    # 1. DC on the microphone (the radio's 0.0172 FS of v18, and 0.5 FS): no carrier, modulator input ~0 once settled
    def dc(c):
        mode, lvl = c
        res = run(settings(mode) + [(T_TX, W_TX)], [(7, "r:0:%g" % lvl)], 1.0, extra=LIM_DW, mic_raw=True)   # (23W) the raw codec DC
        return iq(res), res.dw
    dcs = [(M_USB, -35.3), (M_USB, -6.0), (M_LSB, -6.0), (M_AM, -6.0), (M_FM, -6.0)]
    for (mode, lvl), (z, dw) in zip(dcs, pmap(dc, dcs)):
        name = {M_USB: "USB", M_LSB: "LSB", M_AM: "AM", M_FM: "FM"}[mode]
        w = z[30000:30000 + 8192]
        dcv = 10 ** (lvl / 20)
        hp_mean, modms, mean = fdw(dw, 0xb30f4, 1), fdw(dw, 0xb30f8, 2), fdw(dw, 0xb30f1)
        if mode in (M_USB, M_LSB):
            mx = max(abs(v) for v in w)
            okz, zt = mx <= 1e-5, "max |z| %.2e (want <= 1e-5 = -100 dB of full drive: no carrier)" % mx
        elif mode == M_AM:
            e = [abs(v) for v in w]
            okz, zt = max(e) - min(e) < 1e-4 and abs(sum(e) / len(e) - 0.5 * FULL) <= 0.0035, "AM carrier |z| %.5f .. %.5f (want 0.5 x 0.70087, flat)" % (min(e), max(e))
        else:
            f = inst_freq(w)
            okz, zt = max(abs(v) for v in f) < 1.0, "FM frequency offset max %.3f Hz (want < 1 Hz)" % max(abs(v) for v in f)
        check(okz and abs(hp_mean) < 2e-3 * dcv + 1e-6 and modms < 1e-8 and 0.8 * dcv <= mean <= 1.02 * dcv, "limiter",
              "%s, DC %.4f FS on the microphone, gain 128: %s; E59 (mean after the DC block) %.2e, E5A (modulator input mean square) %.2e "
              "(want < 0.2 %% of the DC, ~0); E56 (raw mean, ~0.5 s: still settling) %.4f = the DC" % (name, dcv, zt, hp_mean, modms, mean))
    # 2. a full-scale sine (-0.1 dBFS = 0.989 FS, gain 128 = 4 x: 22 dB over the target; gain 255 too): no clipping anywhere, THD < -40 dB
    def fs(c):
        mode, g, f0 = c
        res = run(settings(mode, mic=g) + [(T_TX, W_TX)], [(7, "r:%g:-0.1" % f0)], 1.8, extra=LIM_DW)
        return iq(res), res.dw
    fss = [(M_USB, 0x80, 1000.0), (M_USB, 0xFF, 1000.0), (M_USB, 0x80, 300.0), (M_LSB, 0x80, 1000.0), (M_AM, 0x80, 1000.0), (M_FM, 0x80, 1000.0), (M_FMN, 0x80, 1000.0)]
    for (mode, g, f0), (z, dw) in zip(fss, pmap(fs, fss)):
        name = {M_USB: "USB", M_LSB: "LSB", M_AM: "AM", M_FM: "FM", M_FMN: "FM-N"}[mode]
        w = z[30000:30000 + 8192]
        gg, gmin, modms = fdw(dw, 0xb30f8), fdw(dw, 0xb30f8, 1), fdw(dw, 0xb30f8, 2)
        x_in = 10 ** (-0.1 / 20) * 4.0 * g / 128.0           # the audio peak without the limiter (the band pass ~0 dB at f0)
        if mode in (M_USB, M_LSB):
            a1, thd = harm(w, f0, 1 if mode == M_USB else -1)
            mx = max(abs(v) for v in z)
            lz = LIM_Z_SSB * lpf_h(f0)                   # (23U) the 2400 Hz low pass after the limiter (pass band 0 .. -0.2 dB)
            rmin = fdw(dw, 0xb3111, 1)
            ok = abs(db(a1) - db(lz)) <= 0.2 and mx < 0.98 * SSB_LIM and mx <= LIM_Z_SSB * 1.12 and rmin == 1.0
            txt = "tone %.4f (target %.4f x the low pass %.3f dB = %.4f), max |z| over the run %.5f (= %+.2f dB re the target: the low pass rings at the attack; < the SSB ceiling %.4f), E5F lowest ALC bound %.4f (want 1.0: the ceiling limiter never acts)" % (a1, LIM_Z_SSB, db(lpf_h(f0)), lz, mx, db(mx) - db(LIM_Z_SSB), SSB_LIM, rmin)
        elif mode == M_AM:
            env = [abs(v) / (0.5 * FULL) - 1.0 for v in w]           # = the limited audio x
            a1, thd = harm([complex(v) for v in env], f0)
            ok = abs(2 * a1 - LIM_T) <= 0.02 and min(abs(v) for v in w) > 0.1 * FULL and max(abs(v) for v in w) < FULL
            txt = "modulation depth %.3f (target %.3f), envelope %.4f .. %.4f (never 0, never above full drive)" % (2 * a1, LIM_T, min(abs(v) for v in w), max(abs(v) for v in w))
        else:
            dev = 5000.0 if mode == M_FM else 2500.0
            fr = inst_freq(w)
            a1, thd = harm([complex(v) for v in fr], f0)
            ok = abs(max(fr) - LIM_T * dev) <= 0.02 * LIM_T * dev and abs(-min(fr) - LIM_T * dev) <= 0.02 * LIM_T * dev
            txt = "peak deviation +%.0f / -%.0f Hz (target 0.708 x %.0f = %.0f)" % (max(fr), -min(fr), dev, LIM_T * dev)
        T = LIM_T_SSB if mode in (M_USB, M_LSB) else LIM_T
        ms_want = 0.5 * ((LIM_T_SSB / 0.37733 * lpf_h(f0)) ** 2 if mode in (M_USB, M_LSB) else 0.70795 ** 2)   # a sine with its peak at the target (SSB: -4 dB of the PEP ceiling, x the 23U low pass after it; AM / FM -3 dB of 1.0); the 0.5 s mean is 85..95 % settled here
        okw = abs(gg - T / (x_in * hp1(f0))) <= 0.05 * gg and gmin <= gg * 1.0001 and 0.80 * ms_want <= modms <= 1.02 * ms_want
        check(ok and thd < 10 ** (-40 / 20) and okw, "limiter", "%s %g Hz -0.1 dBFS, gain %d (%.1f dB over the target): %s; THD %.1f dB (want < -40); E5B gain %.4f = %.1f dB "
              "(want T / input %.4f), E5C lowest %.4f, E5A modulator input RMS %.2f dBFS re the mode's full scale (a sine peaking at the target: SSB -7.0, AM / FM -6.0 dBFS; the 0.5 s mean 85..95 %% settled)" % (
                  name, f0, g, db(x_in * hp1(f0) / T), txt, db(thd), gg, db(gg), T / (x_in * hp1(f0)), gmin, 10 * math.log10(max(modms, 1e-20))))
    # 3. below the target nothing changes: -30 dBFS at gain 128 = 0.126 < 0.267: E5B stays 1.0
    res = run(settings(M_USB) + [(T_TX, W_TX)], tone_mic(-30), 1.0, extra=LIM_DW)
    gmin = fdw(res.dw, 0xb30f8, 1)
    a1 = camp(iq(res)[30000:30000 + 8192], 1000.0)
    want = 10 ** (-30 / 20) * MIC_K * hp1(1000.0) * lpf_h(1000.0)          # (23U) x the 2400 Hz low pass
    check(gmin == 1.0 and abs(db(a1) - db(want)) <= 0.05, "limiter", "below the target (tone -30 dBFS, gain 128): E5C %.6f (want 1.0: never acted), tone %.5f (want %.5f)" % (gmin, a1, want))
    # 4. the test tone path (7E 02 03 00) bit for bit as 23Q, the microphone (also at -0.5 dBFS) ignored
    def tone(c):
        name, mode, mic = c
        res = run(settings(mode, extra=[w7e02(3)]) + [(T_TX, W_TX)], [(7, mic)] if mic else [], 0.45, dumps=(4,))
        w = res.net[4][TQ_SHIFT:TQ_SHIFT + 26000]
        return hashlib.sha256(struct.pack("<%di" % len(w), *w)).hexdigest()[:16], len(res.net[4])
    tc = [(n, m, mic) for n, m in (("USB", M_USB), ("LSB", M_LSB), ("AM", M_AM), ("FM", M_FM)) for mic in ("", "r:1500:-0.5")]
    for (name, mode, mic), (h, n) in zip(tc, pmap(tone, tc)):
        check(n >= 26000 and h == TONE_REF[name], "limiter", "test tone 7E020300 %s, microphone %s: DFX_TXIF words 0..25999 sha256 %s (23Q: %s)" % (
            name, mic or "silent", h, TONE_REF[name]))


# ---------------------------------------------------------------------------------------------
# group txbw (23U): the SSB low pass after the limiter (7E 06 mm bb), its mask, and over-drive without splatter or ceiling action
# ---------------------------------------------------------------------------------------------
BW_DW = ["--dw", "b30fb:4,b3111:2,b30f8:3"]          # TBSET TBHZ BLKZ BLKN, MICPKB ALCRMIN, AGG AGGMIN MODMS
BW_PASS = {2400: (300, 500, 800, 1200, 1600, 2000, 2250, 2400), 2100: (300, 500, 800, 1200, 1500, 1800, 1950, 2100)}
BW_STOP = (2700, 3000, 3500, 4000, 5000, 7000, 10000)


def spec_db(z, f_lo, f_hi, n=8192):
    """highest Hann-windowed FFT bin (dB re 1.0 full drive) of z[:n] with f_lo <= f < f_hi (signed Hz)"""
    w = [z[k] * (0.5 - 0.5 * math.cos(2 * math.pi * k / n)) for k in range(n)]
    X = fft(w)
    g = sum(0.5 - 0.5 * math.cos(2 * math.pi * k / n) for k in range(n))
    best = -400.0
    for k in range(n):
        f = (k if k < n // 2 else k - n) * FS / n
        if f_lo <= f < f_hi:
            best = max(best, db(abs(X[k]) / g))
    return best


def group_txbw():
    # 1. mask: tones at -48 dBFS each (sum 0.016 x 15 = 0.24 < the limiter target 0.267: linear), the low pass on (default / 7E 06 05 18 /
    #    05 15) against the same run with it off (7E 06 05 00): the ratio is the DSP's low pass alone
    sets = [("default (no 7E 06; 23Y: adaptive blank)", [], 2400), ("7E 06 05 18", [w7e06(5, 0x18)], 2400), ("7E 06 05 15", [w7e06(5, 0x15)], 2100), ("off: 7E 06 05 00", [w7e06(5, 0)], 0)]
    def mask(c):
        name, ex, edge = c
        fl = sorted(set(BW_PASS[edge or 2400] + BW_PASS[2100] + BW_STOP))
        res = run(settings(M_USB, extra=ex) + [(T_TX, W_TX)], [(7, tones_r(*[(f, -48) for f in fl]))], 0.45, extra=BW_DW)
        z = window_of(iq(res), 3000, 8192)
        return fl, camp_multi(z, fl), res.dw
    outs = pmap(mask, sets)
    off = dict(zip(outs[3][0], outs[3][1]))
    for (name, ex, edge), (fl, lv, dw) in zip(sets[:3], outs[:3]):
        rel = {f: db(v) - db(off[f]) for f, v in zip(fl, lv)}
        pb = [rel[f] for f in BW_PASS[edge]]
        dev = max(abs(rel[f] - db(lpf_h(f, edge))) for f in BW_PASS[edge])
        a30, a35 = rel[3000], max(rel[f] for f in BW_STOP if f >= 3500)
        hz = dw.get(0xb30fb, [0, 0, 0])
        ok = max(pb) <= 0.05 and min(pb) >= -0.3 and dev <= 0.05 and a30 <= -40.0 and a35 <= -50.0 and hz[1] == edge and hz[2] == (960 if not ex else 2400)    # (23Y default: adaptive, settled at the 20 ms minimum)
        check(ok, "txbw", "%s (%d Hz): the low pass alone (on / off): pass band %s dB (ripple %.2f dB, want 0 .. -0.3; design within %.3f dB), "
              "3.0 kHz %.1f dB (want <= -40), >= 3.5 kHz worst %.1f dB (want <= -50); stop band %s; E5E edge %d Hz, blank %d frames" % (
                  name, edge, " ".join("%d:%+.2f" % (f, rel[f]) for f in BW_PASS[edge]), -min(pb), dev, a30, a35,
                  " ".join("%d:%.0f" % (f, rel[f]) for f in BW_STOP), hz[1], hz[2]))
        # the whole SSB chain (word-22 band pass 100..2900 + DC block + low pass) against its own 1 kHz level
        ref = dict(zip(fl, lv))[1200]
        ch = {f: db(v) - db(ref) for f, v in zip(fl, lv)}
        ok = all(ch[f] >= -1.5 for f in BW_PASS[edge]) and ch[3000] <= -40.0 and max(ch[f] for f in BW_STOP if f >= 3500) <= -50.0
        check(ok, "txbw", "%s: the whole chain re 1200 Hz: %s (pass band >= -1.5 dB incl. ICOM's 2900 Hz band pass, 3 kHz <= -40, >= 3.5 kHz <= -50)" % (
            name, " ".join("%d:%+.1f" % (f, ch[f]) for f in fl)))
    # LSB mirrors it
    fl = sorted(set(BW_PASS[2400] + BW_STOP))
    res = run(settings(M_LSB) + [(T_TX, W_TX)], [(7, tones_r(*[(f, -48) for f in fl]))], 0.45)
    z = window_of(iq(res), 3000, 8192)
    lv = dict(zip(fl, camp_multi(z, [-f for f in fl])))
    ch = {f: db(lv[f]) - db(lv[1200]) for f in fl}
    check(ch[3000] <= -40.0 and max(ch[f] for f in BW_STOP if f >= 3500) <= -50.0 and min(ch[f] for f in BW_PASS[2400]) >= -1.5, "txbw",
          "LSB, default 2400 Hz: %s re 1200 Hz" % " ".join("%d:%+.1f" % (f, ch[f]) for f in fl))
    # 2. over-drive (the limiter working hard, then the low pass): no energy outside the mask, the after-modulator ceiling limiter never
    #    acts (E5F = 1.0), max |z| below the SSB ceiling. Whistle + its codec 2nd harmonic (radio v18/v19), a clipped-looking 400 Hz
    #    (odd harmonics), white-noise bursts with hard onsets at gain 255 (speech-like attacks)
    drv = [("whistle 1460 Hz -0.1 dBFS + 2920 Hz -10 dBFS, gain 128", 0x80, "r:1460:-0.1;r:2920:-10"),
           ("400 + 1200 + 2000 Hz (odd harmonics) at -1 / -10 / -14 dBFS, gain 255", 0xFF, "r:400:-1;r:1200:-10;r:2000:-14"),
           ("white-noise bursts -6 dBFS rms, 40 ms on / 60 ms off, gain 255", 0xFF, ";".join("rn:-6@%d:%d" % (t, t + 40) for t in range(150, 1300, 100)))]
    cases = [(n, g, s, ex, edge) for n, g, s in drv for ex, edge in (([], 2400), ([w7e06(5, 0x15)], 2100), ([w7e06(5, 0)], 0))]
    def od(c):
        name, g, s, ex, edge = c
        res = run(settings(M_USB, mic=g, extra=ex) + [(T_TX, W_TX)], [(7, s)], 1.2, extra=BW_DW)
        return iq(res), res.dw
    for (name, g, s, ex, edge), (z, dw) in zip(cases, pmap(od, cases)):
        w = z[24000:24000 + 8192]
        inb = spec_db(w, 150.0, float(edge or 2900))
        o30 = spec_db(w, 3000.0, 3500.0) - inb
        o35 = spec_db(w, 3500.0, 12000.0) - inb
        opp = spec_db(w, -12000.0, -150.0) - inb
        mx = max(abs(v) for v in z)
        rmin = fdw(dw, 0xb3111, 1)
        if edge:
            ok = o30 <= -40.0 and o35 <= -50.0 and rmin == 1.0 and mx < SSB_LIM
            check(ok, "txbw", "%s, low pass %d Hz: highest bin 3.0..3.5 kHz %.1f dB, 3.5..12 kHz %.1f dB re the highest in-band bin (want <= -40 / -50); "
                  "opposite side band %.1f dB; max |z| %.4f (%+.2f dB re the limiter target; the SSB ceiling %.4f), E5F lowest ALC bound %.4f (want 1.0)" % (
                      name, edge, o30, o35, opp, mx, db(mx) - db(LIM_Z_SSB), SSB_LIM, rmin))
        else:
            print("INFO txbw: %s, low pass OFF (23S behaviour): 3.0..3.5 kHz %.1f dB, 3.5..12 kHz %.1f dB re in band; max |z| %.4f, E5F %.4f" % (name, o30, o35, mx, rmin))


# ---------------------------------------------------------------------------------------------
# group blank (23U): the start-of-key microphone blank (7E 06 mm: mm x 10 ms, then a 10 ms rise), the after-blank peak E5D
# ---------------------------------------------------------------------------------------------
def stim0_ms(res):
    """model time (ms) of the first SPORT3 B (net 7) stimulus word: stream time = model time - this"""
    m = re.search(r"STIM net 7 first word at cycle (\d+)", res.out)
    return int(m.group(1)) / 245760.0 if m else float("nan")


BL_DW = "b3356:2"                                   # (23Y) BLPK (E65), BLUSED (E64)


def blank_used(dw):
    """(23Y) E64 = BLUSED -> (frames, adaptive, ended by the 250 ms maximum)"""
    v = dw.get(0xb3356, [0, 0])[1]
    return v & 0x3FFFFFFF, bool(v >> 30 & 1), bool(v >> 31 & 1)


def group_blank():
    cal = run(settings(M_USB) + [(T_TX, W_TX)], [(7, "r:1000:-30")], 0.3, dumps=(4,))
    s0 = stim0_ms(cal)
    k_st = T_TX - s0                                # the key word's model time in stream time (the DSP keys within ~1 ms of it)
    raw = lambda d: d - 20 * math.log10(MKUP)       # (23W) a level after the make-up -> the raw codec level
    dws = ["--dw", LIM_DW[1] + ",b30d9:1,b30fd:2," + BL_DW]
    # 1. a key-up transient: the microphone at +0.99 FS DC from power-up until 25 ms after the key (raw peak 0.99 in the first 300 ms, the
    #    DC block's step at its end), a -30 dBFS 1 kHz tone throughout (below the target). Fixed 50 ms blank (23U): the limiter never sees the
    #    step (E5C 1.0), E5D = the tone only, the tone at its full level right after the blank; 7E 06 00 18 (no blank, = 23S): E5C deep, the
    #    tone held down by the limiter's 300 ms release. (23Y) default = adaptive: the blank ends 10 ms after the step, the same result
    stim = "r:1000:%g;r:0:-0.09@0:%.1f" % (raw(-30), k_st + 25.0)   # (23W) raw codec levels: the tone -30 dBFS after the make-up
    def tr(c):
        name, ex, st = c
        res = run(settings(M_USB, extra=ex) + [(T_TX, W_TX)], [(7, st)], 0.75, extra=dws, mic_raw=True)   # (one --dw: the runner keeps the last)
        return iq(res), res.dw
    cs = [("fixed 50 ms (7E 06 05 18)", [w7e06(5, 0x18)], stim), ("7E 06 00 18 (no blank, as 23S)", [w7e06(0, 0x18)], stim),
          ("default: adaptive (7E 06 82 18)", [], stim)]
    (z1, d1), (z0, d0), (za, da) = pmap(tr, cs)
    want = 10 ** (-30 / 20) * MIC_K * hp1(1000.0) * lpf_h(1000.0)
    t0 = next(i for i, v in enumerate(z1) if v != 0)            # the first RF sample (after ICOM's 40.8 ms hold-off and with the 22 ms ramp)
    a1 = camp(z1[t0 + 2400:t0 + 2400 + 4096], 1000.0)          # 50..135 ms after the RF start (~90..175 ms after the key)
    a0 = camp(z0[t0 + 2400:t0 + 2400 + 4096], 1000.0)
    pk1, pkb1, gmin1, rmin1 = fdw(d1, 0xb30d9), fdw(d1, 0xb3111), fdw(d1, 0xb30f8, 1), fdw(d1, 0xb3111, 1)
    pk0, pkb0, gmin0 = fdw(d0, 0xb30d9), fdw(d0, 0xb3111), fdw(d0, 0xb30f8, 1)
    blk1 = d1.get(0xb30fd, [0, 0])
    n1, ad1, mx1 = blank_used(d1)
    ok = pk1 >= 0.95 and abs(pkb1 - 10 ** (-30 / 20) / MKUP) <= 0.002 and gmin1 == 1.0 and rmin1 == 1.0 and abs(db(a1) - db(want)) <= 0.3 and blk1 == [2400, 2880] \
        and (n1, ad1, mx1) == (2400, False, False)
    check(ok, "blank", "fixed 50 ms: key-up step (raw 0.99 FS until key + 25 ms): E1C %.4f (raw, since the key), E5D %.4f (after the blank; want the raw tone "
          "0.0158 = -30 dBFS after the make-up), E5C %.4f (want 1.0: the limiter never saw the step), E5F %.4f, tone 90..175 ms after the key %.5f (want %.5f), BLKZ / BLKN %s, "
          "E64 %d frames adaptive %s max %s (want 2400 False False)" % (pk1, pkb1, gmin1, rmin1, a1, want, blk1, n1, ad1, mx1))
    check(gmin0 < 0.2 and pk0 >= 0.95 and pkb0 >= 0.95 and db(a0) < db(want) - 6.0, "blank", "no blank (7E 06 00 18, the 23S behaviour) for contrast: E5C %.4f "
          "(the step reached the limiter: %.1f dB), E5D %.4f (no window: = E1C %.4f), tone held %.1f dB down by the release" % (gmin0, db(gmin0), pkb0, pk0, db(a0) - db(want)))
    ta = next(i for i, v in enumerate(za) if v != 0)
    aa = camp(za[ta + 2400:ta + 2400 + 4096], 1000.0)
    na, ada, mxa = blank_used(da)
    pkba, gmina, blpka = fdw(da, 0xb3111), fdw(da, 0xb30f8, 1), fdw(da, 0xb3356)
    blka = da.get(0xb30fd, [0, 0])
    check(ada and not mxa and 1440 <= na <= 2016 and blka[0] == na and abs(pkba - 10 ** (-30 / 20) / MKUP) <= 0.002 and gmina == 1.0 and abs(db(aa) - db(want)) <= 0.3,
          "blank", "(23Y) adaptive (default) on the same step: blank %d frames = %.1f ms (want 30..42 ms: the step ends at key + 25 ms, then 10 ms settled), "
          "adaptive %s, ended by the maximum %s, BLKZ %d; E65 (transient re the DC at the key) %.3f; E5D %.4f (the tone only), E5C %.4f (want 1.0), tone %.5f (want %.5f)" % (
              na, na / 48.0, ada, mxa, blka[0], blpka, pkba, gmina, aa, want))
    # 2. the blank in the RF: a second key (no hold-off any more) with the -30 dBFS tone running: the RF stays exactly zero until the blank
    #    ends, then rises; the zero run (TX 1's tail + TX 2's start) is longer by the blank: 50 ms fixed, 100 ms for 7E 06 0A xx, 0 for 00;
    #    (23Y) adaptive with a settled input from the key on: its minimum, 20 ms
    def two(c):
        name, ex = c
        res = run(settings(M_USB, extra=ex) + [(T_TX, W_TX), (450.0, W_RX), (550.0, W_TX)], [(7, "r:1000:-30")], 0.95, dumps=(4,), extra=["--dw", BL_DW])
        z = iq(res)
        nz = [i for i, v in enumerate(z) if v != 0]                # (after the first RF sample the longest run of exact zero words is the
        if len(nz) < 2:                                            # gap TX 1 -> TX 2: TX 1's zero tail + TX 2's blank)
            return -1, z, None, res.dw
        g, i1 = max((nz[k + 1] - nz[k], nz[k + 1]) for k in range(len(nz) - 1))
        return g, z, i1, res.dw
    bc = [("7E 06 00 18 (no blank)", [w7e06(0, 0x18)]), ("fixed 50 ms", [w7e06(5, 0x18)]), ("7E 06 0A 18 (100 ms)", [w7e06(10, 0x18)]), ("default (adaptive)", [])]
    rs = pmap(two, bc)
    g0, g5, g10, ga = rs[0][0], rs[1][0], rs[2][0], rs[3][0]
    nga = blank_used(rs[3][3])
    check(g0 > 0 and abs((g5 - g0) - 2400) <= 60 and abs((g10 - g0) - 4800) <= 60, "blank", "second key, RF zero run: no blank %d frames, fixed 50 ms %d (+%d, want +2400 "
          "= 50 ms), 100 ms %d (+%d, want +4800)" % (g0, g5, g5 - g0, g10, g10 - g0))
    check(abs((ga - g0) - 960) <= 60 and nga == (960, True, False), "blank", "(23Y) second key, adaptive, the input settled from the key on: zero run %d (+%d, want +960 "
          "= the 20 ms minimum), E64 %s" % (ga, ga - g0, nga))
    z5, i5 = rs[1][1], rs[1][2]
    a = camp(z5[i5 + 1500:i5 + 1500 + 4096], 1000.0) if i5 else 0.0
    rise = [abs(v) for v in z5[i5:i5 + 480]] if i5 else [0.0]
    check(abs(db(a) - db(want)) <= 0.3 and rise[0] < 0.05 * want and max(rise[:240]) <= 0.6 * want, "blank", "after the blank: the tone %.5f (want %.5f), the "
          "first sample %.2e and the first 5 ms <= %.5f (a 10 ms linear rise, not a step)" % (a, want, rise[0], max(rise[:240])))
    # 3. (23Y) a modelled mic-bias step with a LONG RC (the radio's console key: E5D 0.999 after a 50 ms blank with nobody at the microphone):
    #    raw = +12 dB (4 x full scale, the ADC clips) x exp(-t / 60 ms) from the key, a -26 dBFS (after the make-up) 1 kHz voice tone throughout.
    #    Adaptive: the blank lasts until the raw input is below -6 dBFS (+ 10 ms): 60 ms x ln(4 / 0.475) + 10 = ~138 ms; after it no clipping
    #    (E5D < 0.6), no limiter action (E5C 1.0: no pumping), the tone at its full level 20 ms after the blank. The fixed 50 ms blank on the
    #    same input: E5D = the clipped codec (the radio's 0.999). A time constant of 400 ms: the 250 ms maximum ends it (E64 bit 31)
    want26 = 10 ** (-26 / 20) * MIC_K * hp1(1000.0) * lpf_h(1000.0)
    def bias(c):
        name, ex, tau = c
        st = "r:1000:%g;e:12:%g@%.1f" % (raw(-26), tau, k_st)
        res = run(settings(M_USB, extra=ex) + [(T_TX, W_TX)], [(7, st)], 0.8, dumps=(4,), extra=dws, mic_raw=True)
        z = iq(res)
        t = next((i for i, v in enumerate(z) if v != 0), None)
        a = camp(z[t + 960:t + 960 + 4096], 1000.0) if t is not None else 0.0
        mx = max((abs(v) for v in z[t:]), default=0.0) if t is not None else 0.0
        return a, mx, res.dw
    bs = pmap(bias, [("adaptive, tau 60 ms", [], 60.0), ("fixed 50 ms, tau 60 ms", [w7e06(5, 0x18)], 60.0), ("adaptive, tau 400 ms", [], 400.0)])
    (aA, mA, dA), (aF, mF, dF), (aM, mM, dM) = bs
    nA, adA, mxA = blank_used(dA)
    pkbA, gminA, blpkA, rminA = fdw(dA, 0xb3111), fdw(dA, 0xb30f8, 1), fdw(dA, 0xb3356), fdw(dA, 0xb3111, 1)
    check(adA and not mxA and 6000 <= nA <= 7200 and pkbA < 0.6 and gminA >= 0.9999 and rminA == 1.0 and abs(db(aA) - db(want26)) <= 0.5 and mA <= LIM_Z_SSB * 1.05
          and blpkA >= 0.95, "blank", "(23Y) bias step 4 FS, tau 60 ms, adaptive: blank %d frames = %.1f ms (want 125..150 ms), E65 %.3f (the clipped step), E5D %.4f "
          "(after the blank; want < 0.6: no clipping), E5C %.4f (want 1.0: no limiter pumping), E5F %.4f, the tone 20..105 ms after the blank %.5f (want %.5f, +-0.5 dB), "
          "max |z| %.4f (<= the target %.4f)" % (nA, nA / 48.0, blpkA, pkbA, gminA, rminA, aA, want26, mA, LIM_Z_SSB))
    pkbF, gminF = fdw(dF, 0xb3111), fdw(dF, 0xb30f8, 1)
    check(pkbF >= 0.95, "blank", "(23Y) the same step with the fixed 50 ms blank (23U / 23W) for contrast: E5D %.4f (want >= 0.95: the codec still clipped after "
          "the blank, the radio's 0.999), E5C %.4f = %.1f dB" % (pkbF, gminF, db(gminF)))
    nM, adM, mxM = blank_used(dM)
    check(adM and mxM and nM == 12000 and mM <= SSB_LIM * 1.0001, "blank", "(23Y) bias step with tau 400 ms: ended by the 250 ms maximum: E64 %d frames, adaptive %s, "
          "maximum %s (want 12000 True True); max |z| %.4f (never above the SSB ceiling %.4f)" % (nM, adM, mxM, mM, SSB_LIM))
    # 4. (23Y) the first syllable: second key (no hold-off), no transient, the microphone silent from 60 ms before the key, a -26 dBFS tone from
    #    key + 30 ms (and up to 60 ms before it, so that TX 1 has RF with every blank): adaptive - the RF starts with the tone as without any
    #    blank (same zero run, same level 10..60 ms after its start); the
    #    fixed 200 ms blank (`tx blank 200`) clips it by ~170 ms
    k2 = 550.0 - s0
    st1 = "r:1000:%g@0:%.1f;r:1000:%g@%.1f:%.1f" % (raw(-26), k2 - 60.0, raw(-26), k2 + 30.0, k2 + 380.0)
    def syl(c):
        name, ex = c
        res = run(settings(M_USB, extra=ex) + [(T_TX, W_TX), (450.0, W_RX), (550.0, W_TX)], [(7, st1)], 0.95, dumps=(4,), extra=["--dw", BL_DW], mic_raw=True)
        z = iq(res)
        nz = [i for i, v in enumerate(z) if v != 0]
        if len(nz) < 2:
            return -1, 0.0, res.dw
        g, i1 = max((nz[k + 1] - nz[k], nz[k + 1]) for k in range(len(nz) - 1))
        return g, camp(z[i1 + 480:i1 + 480 + 2400], 1000.0), res.dw
    (gN, aN, dN), (gS, aS, dS), (gT, aT, dT) = pmap(syl, [("no blank", [w7e06(0, 0x18)]), ("adaptive", []), ("fixed 200 ms", [w7e06(20, 0x18)])])
    check(gN > 0 and abs(gS - gN) <= 48 and abs(db(aS) - db(aN)) <= 0.5 and abs(db(aS) - db(want26)) <= 0.5 and blank_used(dS) == (960, True, False)
          and (gT - gN) >= 8000, "blank", "(23Y) first syllable 30 ms after the key: adaptive zero run %d frames vs no blank %d (want equal +-1 ms), its level 10..60 ms "
          "after the start %.5f vs %.5f (want %.5f +-0.5 dB), E64 %s; fixed 200 ms: zero run %d (+%.0f ms: the syllable's start lost)" % (
              gS, gN, aS, aN, want26, blank_used(dS), gT, (gT - gN) / 48.0))






# ---------------------------------------------------------------------------------------------
# group gate (23W): codec headroom + make-up, noise gate, mic-release mute, no clipping / overflow
# ---------------------------------------------------------------------------------------------
# DW words (src/tx.inc): GTENV b3344 (E61), GTG b3345 (E60), GTW b3349 (E63), MICPKB b3111 (E5D), ALCRMIN b3112 (E5F), MICMS b30f2 (E57)
GT_DW = ["--dw", "b3344:2,b3349:1,b3111:2,b30f2:1,b30f9:1"]
GT_DEPTH = 10 ** (-15 / 20.0)


def w7e07(tt, ff):
    """(23W) 7E 07 tt ff: gate threshold -tt dBFS (0 = 50), ff bit 0 gate on, bit 1 mic-release mute"""
    return 0x7E070000 | (tt & 0xFF) << 8 | (ff & 0xFF)


def w7e08(on, lo, mid, hi, op=0x08):
    """(23W) 7E 08 (TX) / 7E 09 (RX) equalizer word: gains in dB -10..+10"""
    return 0x7E000000 | op << 16 | (on & 1) << 15 | (lo + 10) << 10 | (mid + 10) << 5 | (hi + 10)


def ssb_amp(ex, f, lvl, secs=0.6, mic=0x80, w0=0, n=8192, raw=False):
    """USB keyed with a mic tone f at lvl dBFS (after the make-up): the RF tone amplitude in a window from frame w0 after the first RF sample"""
    res = run(settings(M_USB, mic=mic, extra=ex) + [(T_TX, W_TX)], [(7, tones_r((f, lvl)))], secs, dumps=(4,), extra=GT_DW, mic_raw=raw)
    z = iq(res)
    t0 = next((i for i, v in enumerate(z) if v != 0), 0)
    return camp(z[t0 + w0:t0 + w0 + n], f), res


def group_gate():
    # 1. make-up: the codec model (IC251 at +12 dB from our register list) + x 2.0 gives the 23U drive (+18 dB, no make-up) within 0.05 dB;
    #    the raw codec word (E57) is 6 dB lower than 23U
    a_in = 10 ** (-40 / 20.0) / 10 ** (18 / 20.0)              # a mic-jack tone that 23U's codec (+18 dB) put at -40 dBFS
    res = run(settings(M_USB) + [(T_TX, W_TX)], [], 1.2, dumps=(4,), extra=["--ain", "251:RIN1:1000:%g" % a_in] + GT_DW)
    z = iq(res)
    t0 = next(i for i, v in enumerate(z) if v != 0)
    a = camp(z[t0 + 6000:t0 + 6000 + 8192], 1000.0)
    want = 10 ** (-40 / 20) * MIC_K * hp1(1000.0) * lpf_h(1000.0)
    e57 = math.sqrt(max(fdw(res.dw, 0xb30f2), 0))
    raw_want = a_in * MIC_MG / math.sqrt(2)
    check(abs(db(a) - db(want)) <= 0.5 and abs(db(e57) - db(raw_want)) <= 1.0, "gate", "make-up: mic jack tone that 23U's +18 dB codec made -40 dBFS: "
          "RF %.5f (want the 23U drive %.5f +- 0.5 dB, the codec model's own filters; %+.2f dB); raw E57 RMS %.1f dBFS (want %.1f +- 1 = 6 dB below 23U: the codec at +12 dB; 0.5 s mean)" % (
              a, want, db(a) - db(want), db(e57), db(raw_want)))
    # 2. no clipping and no fixed-point overflow: a full-scale codec word (raw -0.01 dBFS = 2.0 after the make-up) and full-scale raw noise,
    #    mic gain 255, the TX EQ at +10 dB on every band: |z| below the SSB ceiling, the ceiling limiter never acts (E5F 1.0), no DFX_TXIF
    #    word at the 24-bit end stops; AM / FM inside their full drive
    def over(c):
        name, mode, stim = c
        res = run(settings(mode, mic=0xFF, extra=[w7e08(1, 10, 10, 10)]) + [(T_TX, W_TX)], [(7, stim)], 0.8, dumps=(4,), extra=GT_DW, mic_raw=True)
        return iq(res), res.dw, max(abs(w) for w in res.net[4]) if res.net[4] else 0
    oc = [("USB tone 1 kHz raw -0.01 dBFS", M_USB, "r:1000:-0.01"), ("USB tone 300 Hz raw -0.01 dBFS", M_USB, "r:300:-0.01"),
          ("USB noise raw -3 dBFS rms", M_USB, "rn:-3"), ("LSB tone 2 kHz raw -0.01 dBFS", M_LSB, "r:2000:-0.01"),
          ("AM tone 1 kHz raw -0.01 dBFS", M_AM, "r:1000:-0.01"), ("FM tone 1 kHz raw -0.01 dBFS", M_FM, "r:1000:-0.01")]
    for (name, mode, stim), (z, dw, wmax) in zip(oc, pmap(over, oc)):
        zmax = max(abs(v) for v in z) if z else 0.0
        e5f = fdw(dw, 0xb3111, 1)
        fin = all(math.isfinite(v.real) and math.isfinite(v.imag) for v in z)
        lim = 0.37733 * FULL * 1.001 if mode in (M_USB, M_LSB) else 0.999 * FULL * 1.001
        ok = fin and zmax <= lim and wmax < 0x7FFFFF00 and (e5f == 1.0 or mode not in (M_USB, M_LSB))
        check(ok, "gate", "%s, mic gain 255, TX EQ +10/+10/+10: max |z| %.4f (want <= %.4f, the mode's ceiling), E5F %.4f (SSB: want 1.0, the "
              "ceiling limiter never acts), largest DFX_TXIF word %08x (want < 7fffff00: no wrap / saturation), finite %s" % (name, zmax, lim, e5f, wmax, fin))
    # 3. the gate on a silent mic: a 200 Hz hum at -60 dBFS (after the make-up) comes out 15 dB lower than with the gate off; E60 / E61
    hums = [("default (on, -50)", []), ("off (7E 07 32 00)", [w7e07(50, 0)]), ("on, -65 dBFS (7E 07 41 01)", [w7e07(65, 1)])]
    rs = pmap(lambda c: ssb_amp(c[1], 200.0, -60.0, 1.0, w0=24000), hums)
    (a_on, r_on), (a_off, r_off), (a_65, r_65) = rs
    g_on, env_on, w_on = fdw(r_on.dw, 0xb3344, 1), fdw(r_on.dw, 0xb3344), r_on.dw.get(0xb3349, [0])[0]
    check(abs(db(a_on) - db(a_off) + 15.0) <= 0.5 and abs(db(g_on) + 15.0) <= 0.2 and abs(db(env_on) + 60.0) <= 2.5 and w_on == 0x3201, "gate",
          "200 Hz hum -60 dBFS: gate on %.6f, off %.6f (%+.2f dB, want -15 +- 0.5); E60 %.4f (%+.2f dB), E61 %.1f dBFS (want -60 +- 2.5: a 20 ms peak decay), E63 %04x (want 3201)" % (
              a_on, a_off, db(a_on) - db(a_off), g_on, db(g_on), db(env_on), w_on))
    check(abs(db(a_65) - db(a_off)) <= 0.05 and fdw(r_65.dw, 0xb3344, 1) == 1.0, "gate", "threshold 7E 07 41 01 (-65 dBFS): the -60 dBFS hum passes "
          "(%+.3f dB against off, E60 %.4f)" % (db(a_65) - db(a_off), fdw(r_65.dw, 0xb3344, 1)))
    # 4. speech level: a -30 dBFS tone is not touched by the gate (on = off within 0.02 dB, E60 = 1.0); -45 dBFS with the threshold at
    #    -40 dBFS (7E 07 28 01) is taken down 15 dB
    sp = [("on", [], -30.0), ("off", [w7e07(50, 0)], -30.0), ("on -40", [w7e07(40, 1)], -45.0), ("off", [w7e07(40, 0)], -45.0)]
    rs = pmap(lambda c: ssb_amp(c[1], 1000.0, c[2], 0.6, w0=4800), sp)
    check(abs(db(rs[0][0]) - db(rs[1][0])) <= 0.02 and fdw(rs[0][1].dw, 0xb3344, 1) == 1.0, "gate", "-30 dBFS tone: gate on %.5f, off %.5f (%+.3f dB, want 0), E60 %.4f" % (
        rs[0][0], rs[1][0], db(rs[0][0]) - db(rs[1][0]), fdw(rs[0][1].dw, 0xb3344, 1)))
    check(abs(db(rs[2][0]) - db(rs[3][0]) + 15.0) <= 0.5, "gate", "-45 dBFS tone, threshold -40 dBFS: %+.2f dB against off (want -15 +- 0.5)" % (db(rs[2][0]) - db(rs[3][0])))
    # 5. timing: the hum alone, then a -30 dBFS tone from 300 ms (stream time): 10..60 ms after its onset the tone is at the gate-off level
    #    (opens in ~1 ms); the tone ends at 300 ms of a second run: 400 ms later E60 is at the depth (50 ms release), hysteresis keeps the
    #    gate open for a tone between the two thresholds (-53 dBFS after -30)
    cal = run(settings(M_USB) + [(T_TX, W_TX)], [(7, "r:1000:-30")], 0.3, dumps=(4,))
    s0 = stim0_ms(cal)
    def seq(c):
        name, ex, stim, secs = c
        res = run(settings(M_USB, extra=ex) + [(T_TX, W_TX)], [(7, stim)], secs, dumps=(4,), extra=GT_DW)
        return iq(res), res.dw
    t_on = 300.0
    sq = [("open", [], "r:200:-60;r:1000:-30@%g:9999" % t_on, 0.45), ("open, gate off", [w7e07(50, 0)], "r:200:-60;r:1000:-30@%g:9999" % t_on, 0.45),
          ("close", [], "r:200:-60;r:1000:-30@0:%g" % t_on, (t_on + s0) / 1000.0 + 0.4),
          ("hysteresis", [], "r:200:-60;r:1000:-30@0:%g;r:1000:-53@%g:9999" % (t_on, t_on), (t_on + s0) / 1000.0 + 0.4)]
    (zo, _), (zf, _), (_, dc), (_, dh) = pmap(seq, sq)
    i_on = int((t_on - (T_TX - s0)) * 48.0)                  # dump index of a stream time: net 4 starts at the key
    ao = camp(zo[i_on + 960:i_on + 960 + 2400], 1000.0)          # ((25E) +10 ms: the line is 30 ms)
    af = camp(zf[i_on + 960:i_on + 960 + 2400], 1000.0)
    check(af > 0 and abs(db(ao) - db(af)) <= 0.3, "gate", "opening: the tone 10..60 ms after its onset %.5f, gate off %.5f (%+.2f dB, want 0 +- 0.3)" % (
        ao, af, db(ao) - db(af) if af > 0 else -999))
    gc, gh = fdw(dc, 0xb3344, 1), fdw(dh, 0xb3344, 1)
    check(abs(db(gc) + 15.0) <= 0.3 and gh == 1.0, "gate", "closing: 400 ms after the tone ended E60 %.4f (%+.2f dB, want -15 +- 0.3); a -53 dBFS tone after it "
          "(between the thresholds): E60 %.4f (want 1.0: hysteresis)" % (gc, db(gc), gh))
    # 6. mic-release mute: keyed with a -30 dBFS tone; at 450 ms 7E 07 32 03 (the fw's raw PTT release), then a raw 0.99 FS DC step (the release
    #    step) from 470 ms on: the RF falls to <= -60 dB of the tone within 20 ms, E5D keeps the tone's raw peak; 7E 07 32 01 at 650 ms: back
    k_st = T_TX - s0
    stim = "r:1000:%g;r:0:-0.09@%g:%g" % (-30 - 20 * math.log10(MKUP), 470.0 - s0, 600.0 - s0)
    res = run(settings(M_USB) + [(T_TX, W_TX), (450.0, w7e07(50, 3)), (650.0, w7e07(50, 1))], [(7, stim)], 0.85, dumps=(4,), extra=GT_DW, mic_raw=True)
    z = iq(res)
    f = lambda ms: int((ms - T_TX) * 48.0)                   # dump index of a model time (net 4 starts at the key)
    a_b = camp(z[f(330):f(330) + 4096], 1000.0)
    m_pk = max(abs(v) for v in z[f(470):f(640)])
    a_a = camp(z[f(720):f(720) + 4096], 1000.0)
    pkb = fdw(res.dw, 0xb3111)
    check(a_b > 0 and db(m_pk) - db(a_b) <= -60 and abs(pkb - 10 ** (-30 / 20) / MKUP) <= 0.002 and abs(db(a_a) - db(a_b)) <= 0.5, "gate",
          "mic-release mute: tone %.5f before; while muted (with a raw 0.99 FS step) peak |z| %.2e (%.1f dB re the tone, want <= -60); E5D %.4f (want the "
          "raw tone 0.0158, not the step); after 7E 07 32 01 the tone %.5f (%+.2f dB)" % (a_b, m_pk, db(m_pk) - db(a_b) if a_b > 0 else 0, pkb, a_a,
                                                                                         db(a_a) - db(a_b) if a_b > 0 else 0))

    # 7. (23Y) gate check (radio v21: one `tx status` during a whistle showed the gate at -10.2 dB (E60) with the detector at -18 dBFS
    #    (E61)): a whistle (-30 dBFS after the make-up: 20 dB over the threshold, under the limiter target so that the limiter cannot
    #    differ) in two bursts with a 190 ms pause. While it sounds, the RF with the gate on
    #    equals the RF with the gate off in every 5 ms block (the gate never attenuates a loud signal: the detector is updated before the
    #    gain, the opening threshold is -50 dBFS, the open gain is exactly 1.0); a snapshot in the second burst: E60 = 1.0, E61 = the
    #    whistle; a snapshot 166 ms into the pause: the gate closing (E60 about -10 dB: the detector fell below -56 dBFS ~74 ms into the
    #    pause, then 50 ms closing) with the detector far below the threshold.
    #    So -10 dB beside -18 dBFS can only be two readings from different moments (the fw read E61 on every 2nd poll only, 200 ms apart)
    cal = run(settings(M_USB) + [(T_TX, W_TX)], [(7, "r:1000:-30")], 0.3, dumps=(4,))
    k = T_TX - stim0_ms(cal)
    wh = "r:1000:-30@%.1f:%.1f;r:1000:-30@%.1f:%.1f" % (k + 60.0, k + 210.0, k + 400.0, k + 550.0)
    def wrun(c):
        name, ex, end_ms = c
        res = run(settings(M_USB, extra=ex) + [(T_TX, W_TX)], [(7, wh)], (T_TX + end_ms) / 1000.0 - EXTRA_S, dumps=(4,), extra=GT_DW)
        return iq(res), res.dw
    (zon, don), (zoff, doff), (za, da), (zb, dbb) = pmap(wrun, [("gate on", [], 600.0), ("gate off", [w7e07(50, 0)], 600.0),
                                                                ("on, snapshot in the 2nd burst", [], 480.0), ("on, snapshot 166 ms into the pause", [], 376.0)])
    f = lambda ms: int(ms * 48.0)                              # dump index of a time after the key (net 4 starts at the key)
    worst, wat = 0.0, 0.0
    for lo, hi in ((100.0, 220.0), (440.0, 560.0)):           # (from 20 ms after each onset: the 1 ms opening + the filters' start; (25C) + the 20 ms mic delay line)
        for s in range(f(lo), f(hi) - 240, 240):
            a1, a0 = rms(zon[s:s + 240]), rms(zoff[s:s + 240])
            d = abs(db(a1) - db(a0)) if a0 > 0 else 99.0
            if d > worst: worst, wat = d, s / 48.0
    g_a, e_a = fdw(da, 0xb3344, 1), fdw(da, 0xb3344)
    g_b, e_b = fdw(dbb, 0xb3344, 1), fdw(dbb, 0xb3344)
    check(worst <= 0.05 and g_a == 1.0 and abs(db(e_a) + 30.0) <= 1.5 and -15.1 <= db(g_b) <= -3.0 and db(e_b) < -56.0, "gate",
          "(23Y) whistle -30 dBFS (20 dB over the threshold, 6 dB under the limiter target) in two bursts: gate on vs off in every 5 ms block while it sounds: worst %.3f dB at %.0f ms (want <= 0.05: never "
          "attenuated); in the 2nd burst E60 %.4f (want 1.0), E61 %.1f dBFS (want -30 +- 1.5); 166 ms into the pause E60 %.1f dB (closing, -15..-3), "
          "E61 %.1f dBFS (< -56: below the close threshold)" % (worst, wat, g_a, db(e_a), db(g_b), db(e_b)))



# ---------------------------------------------------------------------------------------------
# group eq (23W): transmit (7E 08) and receive (7E 09) equalizers
# ---------------------------------------------------------------------------------------------
EQ_KIND = {"ls": 200.0, "pk": 1000.0, "hs": 2000.0, "rhs": 2500.0}


def eq_db(kind, g, f):
    """the RBJ design (src/gen_tx_tables.py eq_section) in double precision"""
    if g == 0:
        return 0.0
    A = 10 ** (g / 40.0)
    f0 = EQ_KIND[kind]
    w = 2 * math.pi * f0 / FS
    cw, sw = math.cos(w), math.sin(w)
    if kind == "pk":
        al = sw / 2.0
        b, a = (1 + al * A, -2 * cw, 1 - al * A), (1 + al / A, -2 * cw, 1 - al / A)
    else:
        al = sw / 2 * math.sqrt(2.0)
        sa = 2 * math.sqrt(A) * al
        if kind == "ls":
            b = (A * ((A + 1) - (A - 1) * cw + sa), 2 * A * ((A - 1) - (A + 1) * cw), A * ((A + 1) - (A - 1) * cw - sa))
            a = ((A + 1) + (A - 1) * cw + sa, -2 * ((A - 1) + (A + 1) * cw), (A + 1) + (A - 1) * cw - sa)
        else:
            b = (A * ((A + 1) + (A - 1) * cw + sa), -2 * A * ((A - 1) + (A + 1) * cw), A * ((A + 1) + (A - 1) * cw - sa))
            a = ((A + 1) - (A - 1) * cw + sa, 2 * ((A - 1) - (A + 1) * cw), (A + 1) - (A - 1) * cw - sa)
    zz = cmath.exp(-2j * math.pi * f / FS)
    return 20 * math.log10(abs((b[0] + b[1] * zz + b[2] * zz * zz) / (a[0] + a[1] * zz + a[2] * zz * zz)))


RXW_EQ = 0x00400106
W_NOP = 0x7E050000                                 # 7E 05 00 00: 0 dB attenuation = no change (dsp_rx ignores it): the reference with as many link words
W01_USB = 0x0184FE50                               # word 01: gate open, USB AF on (bit 14) - as group stone


def rx_run(eqw, f, secs=0.55, img=None, dumps=(2, 5)):
    """receiving USB with an IF tone giving f Hz audio; eqw = a 7E 09 word or None -> res (speaker net 5, USB AF net 2)"""
    ws = [w22(M_USB), w50(0x20, af=0x20), 0x51002064, W01_USB] + ([eqw] if eqw is not None else [])
    tc = [(T_SET + 5.0 * k, w) for k, w in enumerate(ws)] + [(240.0, RXW_EQ)]
    return run(tc, [], secs, image=img, dumps=dumps, extra=["--iq", "t:%g:-40" % f, "--dw", "b3318:2,b3338:2"])


def group_eq():
    # 0. (23Y) the equalizer words in effect start as "off, 0 / 0 / 0 dB" (0x294A each) in both images, before any 7E 08 / 7E 09 (radio v21:
    #    `tx status` showed "RX off -10/-10/-10 dB": 23W started them at 0 = index 0 = -10 dB in every field, and the fw sends 7E 09 only when on)
    for img, nm in ((IMAGE, "dsp_trx"), (RXIMAGE, "dsp_rx")):
        res = run([], [], 0.3, image=img, dumps=(), extra=["--dw", "b3318:2,b3338:2"])
        t, r = res.dw.get(0xb3318, [9, 9]), res.dw.get(0xb3338, [9, 9])
        check(t == [0, 0x294A] and r == [0, 0x294A], "eq", "%s after the start: TX EQ run flag / word %s, RX EQ %s (want [0, 0x294a]: off, 0 / 0 / 0 dB = E62 294a294a)" % (
            nm, [hex(x) for x in t], [hex(x) for x in r]))
    # 1. TX bypass: flat (on, 0 / 0 / 0) and off with gains set = bit for bit the run without any 7E 08 word
    def tx_raw(ex):
        res = run(settings(M_USB, extra=ex) + [(T_TX, W_TX)], [(7, tones_r((300, -30), (1000, -30), (2000, -30)))], 0.45, dumps=(4,))
        return res.net[4]
    ref, flat, off = pmap(tx_raw, [[W_NOP], [w7e08(1, 0, 0, 0)], [w7e08(0, 10, -10, 10)]])   # (the same number of words: the link timing is equal)
    check(len(ref) > 20000 and ref == flat and ref == off, "eq", "TX EQ bypass: 7E 08 on 0/0/0 and 7E 08 off (gains +10/-10/+10) give DFX_TXIF bit for bit as "
          "a no-op word 7E 05 00 00 instead (%d words; flat %s, off %s)" % (len(ref), ref == flat, ref == off))
    # 2. TX response: one band at +-10 dB, the RF tone against the EQ off (the chain's own filters cancel), against the RBJ design (+-0.5 dB)
    cases = []
    for kind, idx, fl in (("ls", 0, (100.0, 200.0, 400.0)), ("pk", 1, (500.0, 1000.0, 2000.0)), ("hs", 2, (1000.0, 2000.0, 2300.0))):
        for g in (10, -10):
            gl = [0, 0, 0]
            gl[idx] = g
            for f in fl:
                cases.append((kind, g, f, [w7e08(1, *gl)]))
    fr_ = sorted(set(c[2] for c in cases))
    refs = dict(zip(fr_, pmap(lambda f: ssb_amp([], f, -40.0, 0.5, w0=4800)[0], fr_)))
    outs = pmap(lambda c: ssb_amp(c[3], c[2], -40.0, 0.5, w0=4800)[0], cases)
    for (kind, g, f, _), a in zip(cases, outs):
        got, want = db(a) - db(refs[f]), eq_db(kind, g, f)
        check(abs(got - want) <= 0.5, "eq", "TX EQ %s %+d dB at %.0f Hz: %+.2f dB against off (design %+.2f, want +-0.5)" % (
            {"ls": "low shelf 200 Hz", "pk": "peak 1 kHz", "hs": "high shelf 2 kHz"}[kind], g, f, got, want))
    # 3. TX +10 dB on every band, over-driven (noise and tones, gain 255): the limiter holds, E5F 1.0 (covered for tones in group gate too)
    res = run(settings(M_USB, mic=0xFF, extra=[w7e08(1, 10, 10, 10)]) + [(T_TX, W_TX)], [(7, "rn:-10")], 0.8, dumps=(4,), extra=GT_DW)
    z = iq(res)
    zmax = max(abs(v) for v in z)
    check(zmax <= 0.37733 * FULL and fdw(res.dw, 0xb3111, 1) == 1.0, "eq", "TX EQ +10/+10/+10, white noise -10 dBFS rms, gain 255: max |z| %.4f (want <= the SSB "
          "ceiling %.4f), E5F %.4f (want 1.0)" % (zmax, 0.37733 * FULL, fdw(res.dw, 0xb3111, 1)))
    # 4. SSB mask with the high shelf at +10 dB (and all +10): 3.0 kHz <= -40 dB, 3.5 kHz <= -50 dB re 1.2 kHz (equal mic tones, below the limiter)
    for nm, ex in (("high shelf +10", [w7e08(1, 0, 0, 10)]), ("all +10", [w7e08(1, 10, 10, 10)])):
        fl = (1200.0, 2400.0, 3000.0, 3500.0, 4000.0)
        av = pmap(lambda f: ssb_amp(ex, f, -50.0, 0.5, w0=4800)[0], fl)
        r = [db(v) - db(av[0]) for v in av]
        check(r[2] <= -40 and max(r[3:]) <= -50, "eq", "SSB mask with the TX EQ %s: re 1.2 kHz 2.4 kHz %+.1f, 3.0 kHz %+.1f (want <= -40), 3.5 / 4.0 kHz %+.1f / %+.1f dB "
              "(want <= -50)" % (nm, r[1], r[2], r[3], r[4]))
    # 5. the TX EQ never touches the 7E 02 03 test tone (sha256 as 23Q) nor the 7E 02 01 CPU audio (bit for bit with and without)
    import hashlib
    res = run(settings(M_USB, extra=[w7e02(3), w7e08(1, 10, -10, 10), w7e07(65, 1)]) + [(T_TX, W_TX)], [(7, "r:1500:-0.5")], 0.45, dumps=(4,))
    w = res.net[4][TQ_SHIFT:TQ_SHIFT + 26000]
    h = hashlib.sha256(struct.pack("<%di" % len(w), *w)).hexdigest()[:16]
    check(h == TONE_REF["USB"], "eq", "test tone 7E020300 with the TX EQ +10/-10/+10 and the gate at -65: sha256 %s (23Q: %s)" % (h, TONE_REF["USB"]))
    def cpu(ex):
        return run(settings(M_USB, extra=[w7e02(1)] + ex) + [(T_TX, W_TX)], [(11, "l:1000:-6"), (7, "r:1500:-30")], 0.45, dumps=(4,)).net[4]
    c0, c1 = pmap(cpu, [[W_NOP], [w7e08(1, 10, 10, 10)]])
    check(len(c0) > 20000 and c0 == c1, "eq", "7E 02 01 (CPU / WSJT audio): DFX_TXIF bit for bit with the TX EQ +10/+10/+10 and without (%d words)" % len(c0))
    # 6. RX bypass and the digi path: flat / off = no 7E 09 bit for bit (speaker and USB AF); +10/+10/+10: speaker changes, USB AF bit for bit
    for img, nm in ((RXIMAGE, "dsp_rx"), (IMAGE, "dsp_trx")):
        r0, rf, ro, r10 = pmap(lambda w: rx_run(w, 1000.0, img=img), [W_NOP, w7e08(1, 0, 0, 0, 9), w7e08(0, 10, 10, 10, 9), w7e08(1, 10, 10, 10, 9)])
        n = 2 * 9600
        sp = mono(r0, 5)[-9600:]
        check(rms(sp) > 1e-4 and r0.net[5][-n:] == rf.net[5][-n:] == ro.net[5][-n:] and r0.net[2][-n:] == rf.net[2][-n:], "eq",
              "%s RX EQ bypass: on 0/0/0 and off (+10/+10/+10 set) = the no-op 7E 05 00 00: speaker bit for bit (rms %.1f dBFS)" % (nm, db(rms(sp))))
        u0, u10 = r0.net[2][-n:], r10.net[2][-n:]
        s0_, s10 = camp(mono(r0, 5)[-8192:], 1000.0), camp(mono(r10, 5)[-8192:], 1000.0)
        check(u0 == u10 and rms(mono(r0, 2, 1)[-9600:]) > 1e-5 and abs(db(s10) - db(s0_) - sum(eq_db(k, 10, 1000.0) for k in ("ls", "pk", "rhs"))) <= 0.5, "eq", "%s RX EQ +10/+10/+10: USB AF (DAX_DET2, the digi / decoder "
              "path) bit for bit unchanged (%s), speaker at 1 kHz %+.2f dB (design %+.2f)" % (nm, u0 == u10, db(s10) - db(s0_), sum(eq_db(k, 10, 1000.0) for k in ("ls", "pk", "rhs"))))
    # 7. RX response: one band at +-10 dB against off, the RBJ design +-0.5 dB (high shelf 2.5 kHz)
    rc = []
    for kind, idx, fl in (("ls", 0, (200.0, 400.0)), ("pk", 1, (700.0, 1000.0, 1500.0)), ("rhs", 2, (2500.0, 2800.0))):
        for g in (10, -10):
            gl = [0, 0, 0]
            gl[idx] = g
            for f in fl:
                rc.append((kind, g, f, w7e08(1, gl[0], gl[1], gl[2], 9)))
    fr = sorted(set(c[2] for c in rc))
    rr = dict(zip(fr, pmap(lambda f: camp(mono(rx_run(None, f, img=RXIMAGE), 5)[-8192:], f), fr)))
    ro = pmap(lambda c: camp(mono(rx_run(c[3], c[2], img=RXIMAGE), 5)[-8192:], c[2]), rc)
    for (kind, g, f, _), a in zip(rc, ro):
        got, want = db(a) - db(rr[f]), eq_db(kind, g, f)
        check(abs(got - want) <= 0.5, "eq", "RX EQ %s %+d dB at %.0f Hz: speaker %+.2f dB against off (design %+.2f, want +-0.5)" % (
            {"ls": "low shelf 200 Hz", "pk": "peak 1 kHz", "rhs": "high shelf 2.5 kHz"}[kind], g, f, got, want))


# ---------------------------------------------------------------------------------------------
# group v23 (25A / 25B): two-tone test source, S-shaped RF ramp-down at the un-key, S-shaped mic-release mute
# ---------------------------------------------------------------------------------------------
def smooth_frames(hi, lo, step=2.6041665e-3):
    """frames between the S-shaped (smoothstep) fall crossing hi and crossing lo (fractions of the full level), at step per frame"""
    def inv(s):
        a, b = 0.0, 1.0
        for _ in range(60):
            m = (a + b) / 2
            if m * m * (3 - 2 * m) < s:
                a = m
            else:
                b = m
        return (a + b) / 2
    return (inv(hi) - inv(lo)) / step


def group_v23():
    # 1. two-tone (7E 02 03 04, fw `tx key <s> twotone`): 700 + 1900 Hz in USB (LSB: mirrored), each 0.125 x 0.70087 = -6.02 dB under the
    #    1 kHz tone (0.25): two lines of equal level, PEP = the single tone's, IMD3 (2 x 700 - 1900 = -500, 2 x 1900 - 700 = 3100) and the
    #    opposite side band negligible in the DSP output
    for mode, sg in ((M_USB, 1), (M_LSB, -1)):
        one = run(settings(mode) + [(T_SET, w7e02(3, 0)), (T_TX, W_TX)], [], 0.5, dumps=(4,))
        two = run(settings(mode) + [(T_SET, w7e02(3, 4)), (T_TX, W_TX)], [], 0.5, dumps=(4,))
        z1, z2 = iq(one)[-8192:], iq(two)[-8192:]
        a1 = camp(z1, sg * 1000.0)
        a7, a19, i3l, i3h, o7, o19 = camp_multi(z2, [sg * 700.0, sg * 1900.0, sg * -500.0, sg * 3100.0, -sg * 700.0, -sg * 1900.0])
        pep2, pep1 = max(abs(v) for v in z2), max(abs(v) for v in z1)
        imd = max(db(i3l), db(i3h)) - db(a7)
        opp = max(db(o7), db(o19)) - db(a7)
        check(abs(db(a7) - db(a1) + 6.02) <= 0.2 and abs(db(a19) - db(a7)) <= 0.2 and abs(db(pep2) - db(pep1)) <= 0.3 and imd <= -80 and opp <= -55,
              "v23", "%s two-tone: 700 Hz %.2f dB, 1900 Hz %.2f dB re the 1 kHz tone (want -6.02 +- 0.2 each), PEP %+.2f dB re the tone's (want 0 +- 0.3), "
              "IMD3 %.1f dBc (want <= -80), opposite side band %.1f dBc (want <= -55)" % (
                  "USB" if mode == M_USB else "LSB", db(a7) - db(a1), db(a19) - db(a1), db(pep2) - db(pep1), imd, opp))
    # 2. un-key: word 00 bit 4 cleared (the fw's 00800902) -> the RF falls S-shaped over 8 ms (smoothstep of the 2.6e-3 linear ramp): 99 -> 1 %
    #    in ~339 frames, the first / last 2 ms without a corner (the second difference of the envelope stays tiny), then exactly 0; the 1 kHz
    #    tone's spectrum during the fall: nothing above -60 dBc beyond +-3 kHz of the tone (radio v22: a "peak" at the un-key)
    W4 = 0x00800502
    res = run(settings(M_USB) + [(T_SET, w7e02(3, 0)), (T_TX, W_TX), (400.0, W4), (440.0, W_RX)], [], 0.5, dumps=(4,))
    z = iq(res)
    env = [abs(v) for v in z]
    fin = max(env)
    j99 = max(i for i, v in enumerate(env) if v >= 0.99 * fin)
    j1 = next(i for i in range(j99, len(env)) if env[i] < 0.01 * fin)
    want = smooth_frames(0.99, 0.01)
    k0 = max(i for i in range(j1) if env[i] >= 0.999 * fin and i < j99 + 50)
    d2 = max(abs(env[i + 1] - 2 * env[i] + env[i - 1]) for i in range(k0 - 200, j1 + 200)) / fin
    seg = z[j99 - 1024:j99 + 1024]
    sp = fft([v * (0.5 - 0.5 * math.cos(2 * math.pi * i / len(seg))) for i, v in enumerate(seg)])
    pk = max(abs(v) for v in sp)
    far = max(abs(sp[k]) for k in range(len(sp)) if abs(((k + len(sp) // 2) % len(sp) - len(sp) // 2) * FS / len(sp) - 1000.0) > 3000.0)
    check(abs((j1 - j99) - want) <= 6 and env[-1] == 0.0 and d2 <= 2e-4 and db(far) - db(pk) <= -60, "v23",
          "un-key ramp: 99 -> 1 %% in %d frames (smoothstep of 2.6e-3 a frame: %.0f; 23Z: 165 linear), largest second difference of the "
          "envelope %.1e of the level (smoothstep: 6 x 2.6e-3^2 = 4e-5 + the tone; the 23Z linear 3.5 ms fall: 6e-3 at its corners; want <= 2e-4), spectrum over the fall: %.1f dBc beyond +-3 kHz (want <= -60), "
          "then exact zero" % (j1 - j99, want, d2, db(far) - db(pk)))
    # 3. mic-release mute (7E 07 bit 1): an 8 ms S-shaped fall of the mic term (23W: 2 ms linear)
    s0 = 0.0
    res = run(settings(M_USB) + [(T_TX, W_TX), (400.0, w7e07(50, 3))], [(7, "r:1000:-30")], 0.5, dumps=(4,))
    z = iq(res)
    env = [abs(v) for v in z]
    base = sum(env[int(150 * 48):int(170 * 48)]) / (20 * 48)
    # (an SSB tone's |z| is constant: the envelope is the mute gain x the tone, through the 2400 Hz low pass: smoothed, so a loose window)
    j90 = next(i for i in range(int(170 * 48), len(env)) if env[i] < 0.9 * base)
    j10 = next(i for i in range(j90, len(env)) if env[i] < 0.1 * base)
    want = smooth_frames(0.9, 0.1)
    check(base > 0 and abs((j10 - j90) - want) <= 30 and max(env[j10 + 600:]) <= 1e-3 * base, "v23",
          "mic-release mute: 90 -> 10 %% in %d frames (smoothstep over 8 ms: %.0f; 23W: 77 linear over 2 ms), then <= -60 dB" % (j10 - j90, want))




# ---------------------------------------------------------------------------------------------
# group v02 (25C, product 20261215v02): the mic-release delay line, hot speech beyond +-3 kHz
# ---------------------------------------------------------------------------------------------
def speech_spec(t0=260, n=6, pk_db=-1.0):
    """a hot speech-like mic stimulus at the raw codec level (mic_raw): syllables of 80 ms every 120 ms, harmonics of a 120..220 Hz
    pitch with formant-like weights up to the 18th, a white-noise fricative burst at each onset; codec peaks about pk_db dBFS"""
    parts = []
    for s in range(n):
        a = t0 + s * 120
        f0 = 120 + 20 * s
        for h, w in ((1, 0), (2, -2), (3, -4), (4, -6), (5, -6), (6, -9), (8, -12), (10, -14), (14, -18), (18, -22)):
            parts.append("r:%g:%g@%d:%d" % (f0 * h, pk_db - 12 + w, a, a + 80))
        parts.append("rn:%g@%d:%d" % (pk_db - 20, a, a + 15))
    return ";".join(parts)


def far3k(z, j0, n=2048, edge=3000.0):
    """dB of the highest Hann-windowed bin beyond +-edge Hz of the carrier re the highest bin, over z[j0:j0+n]"""
    seg = z[j0:j0 + n]
    sp = fft([v * (0.5 - 0.5 * math.cos(2 * math.pi * i / n)) for i, v in enumerate(seg)])
    pk = max(abs(v) for v in sp)
    fr = [((k + n // 2) % n - n // 2) * FS / n for k in range(n)]
    far = max(abs(sp[k]) for k in range(n) if abs(fr[k]) > edge)
    return db(far) - db(pk) if pk > 0 else -200.0


def group_v02():
    # 1. hot speech (codec peaks -1 dBFS = 0.89 FS, as the radio's E5D 0.887): every 2048-frame window of the keyed part, the key-up
    #    included, <= -55 dBc beyond +-3 kHz (radio v01 owner speech: -40 dBc at +3..+6 kHz - not in the IF-DSP output, see STATUS v02)
    for pk in (-1.0, -6.0):
        res = run(settings(M_USB) + [(T_TX, W_TX)], [(7, speech_spec(pk_db=pk))], 1.2, dumps=(4,), mic_raw=True)
        z = iq(res)
        act = [i for i, v in enumerate(z) if abs(v) > 1e-4]
        ws = [(far3k(z, j), j) for j in range(act[0], act[-1] - 2048, 512)] if act else []
        worst = max(ws) if ws else (0.0, 0)
        mx = max(abs(v) for v in z)
        check(len(ws) >= 20 and worst[0] <= -55.0 and mx <= SSB_LIM + 1e-4, "v02",
              "hot speech (codec peaks %+.0f dBFS): %d windows, worst %.1f dBc beyond +-3 kHz at frame %d (want <= -55), max |z| %.4f (the SSB ceiling %.4f)" % (
                  pk, len(ws), worst[0], worst[1], mx, SSB_LIM))
    # 2. the mic-PTT release click (radio v01: ~0.1 W PEP thump at 10 %): a near full-scale decaying step on the mic (the PTT line's DC step
    #    through C252), the fw's 7E 07 bit-1 word L ms after it. Reference: no mute word -> the click goes out. With the word: <= -60 dB re the
    #    SSB ceiling (PEP) everywhere around the click, for L = 3 ms (the fw's interrupt) and L = 10 ms (the link busy: 20 ms line - 8 ms ramp)
    T0 = 420.0
    click = "e:-1:25@%g" % T0
    ref = run(settings(M_USB) + [(T_TX, W_TX)], [(7, click)], 0.75, dumps=(4,), mic_raw=True)
    off = stim0_ms(ref)
    zr = iq(ref)
    jc = next((i for i, v in enumerate(zr) if abs(v) > 0.01 * SSB_LIM), None)
    # (25E, product 20261215v03: without the word the PTT-step detector mutes the click too - group v03; here the whole output, the click
    #  being the only stimulus, with the word 3 / 10 ms after it)
    for L in (3.0, 10.0):
        res = run(settings(M_USB) + [(T_TX, W_TX), (T0 + off + L, w7e07(40, 3))], [(7, click)], 0.75, dumps=(4,), mic_raw=True)
        z = iq(res)
        mx = max(abs(v) for v in z) if z else 1.0
        check(db(mx) - db(SSB_LIM) <= -60.0, "v02",
              "release click, mute word %g ms after it: max |z| %.2e = %.1f dB re the SSB ceiling (want <= -60; the reference without the word %.1f dB)" % (
                  L, mx, db(mx) - db(SSB_LIM), db(max(abs(v) for v in zr)) - db(SSB_LIM)))
    # 3. the line's latency: a steady 1 kHz mic tone keyed; the mute word -> the output falls 20 ms + the 8 ms ramp later (not at once)
    res = run(settings(M_USB) + [(T_TX, W_TX), (400.0, w7e07(40, 3))], [(7, "r:1000:-30")], 0.5, dumps=(4,))
    z = iq(res)
    env = [abs(v) for v in z]
    base = sum(env[int(150 * 48):int(170 * 48)]) / (20 * 48)
    j90 = next((i for i in range(int(170 * 48), len(env)) if env[i] < 0.9 * base), None)
    check(base > 0 and j90 is not None and max(env[j90 + 1000:]) <= 1e-3 * base, "v02",
          "mic tone, mute word: falls through 90 %% at frame %s, then <= -60 dB (the 20 ms line in front of the 8 ms ramp)" % j90)


# ---------------------------------------------------------------------------------------------
# group v03 (25E, product 20261215v03): the PTT-step mute (tx_pstep) - the release thump muted by the DSP itself, the fw word late or absent
# ---------------------------------------------------------------------------------------------
PS_DW = "b3362:7"                                   # (25D) PSY PSM PSQ PSN PSPK PSDC PSY2


def ps_words(res):
    v = res.dw.get(0xb3362, [0] * 7)
    f = lambda b: struct.unpack("<f", struct.pack("<I", b & 0xFFFFFFFF))[0]
    return {"psm": v[1], "psn": v[3], "pspk": f(v[4])}


def group_v03():
    # 1. the release step (a decaying DC step through C252, tau 25 ms) with the fw's 7E 07 bit-1 word 50 / 100 / 200 ms after it or never
    #    (radio v02: the word came after the 20 ms line - HSK0 / a long UI draw): no output above -60 dB re the SSB ceiling anywhere
    #    (the click is the only stimulus); the detector tripped once
    T0 = 420.0
    for amp, L in ((-1.0, 50.0), (-1.0, 100.0), (-1.0, 200.0), (-1.0, None), (-14.0, None), (-20.0, None)):
        tc = settings(M_USB) + [(T_TX, W_TX)]
        if L is not None:
            off = stim0_ms(run(settings(M_USB) + [(T_TX, W_TX)], [(7, "e:%g:25@%g" % (amp, T0))], 0.3, dumps=(4,), mic_raw=True))
            tc = tc + [(T0 + off + L, w7e07(40, 3))]
        res = run(tc, [(7, "e:%g:25@%g" % (amp, T0))], 0.9, dumps=(4,), mic_raw=True, extra=["--dw", PS_DW])
        z = iq(res)
        mx = max(abs(v) for v in z) if z else 1.0
        p = ps_words(res)
        check(db(mx) - db(SSB_LIM) <= -60.0 and p["psn"] >= 1, "v03",
              "release step %+.0f dBFS, fw word %s: max |z| %.1f dB re the SSB ceiling (want <= -60), detector trips %d, peak %.3f" % (
                  amp, "never" if L is None else "%g ms after" % L, db(mx) - db(SSB_LIM), p["psn"], p["pspk"]))
    # 2. no false trip: hot speech (codec peaks -1 / -6 dBFS) with plosive-like 60 Hz pops (-20 dBFS, 12 ms) at every syllable onset, and a
    #    loud 100 Hz fundamental (-10 dBFS) for 300 ms: the detector never trips, the speech gets out (the v02 limits still hold)
    for pk in (-1.0, -6.0):
        pops = ";".join("r:60:-20@%d:%d" % (260 + s * 120, 272 + s * 120) for s in range(6))
        res = run(settings(M_USB) + [(T_TX, W_TX)], [(7, speech_spec(pk_db=pk) + ";" + pops)], 1.2, dumps=(4,), mic_raw=True, extra=["--dw", PS_DW])
        z = iq(res)
        p = ps_words(res)
        mx = max(abs(v) for v in z)
        check(p["psn"] == 0 and mx > 0.3 * SSB_LIM, "v03", "hot speech %+.0f dBFS + 60 Hz pops: detector trips %d (want 0), peak %.4f (threshold 0.015), max |z| %.4f (want > 0.3 x the ceiling %.4f)" % (
            pk, p["psn"], p["pspk"], mx, SSB_LIM))
    res = run(settings(M_USB) + [(T_TX, W_TX)], [(7, "r:100:-10@300:600")], 0.8, dumps=(4,), mic_raw=True, extra=["--dw", PS_DW])
    z = iq(res)
    p = ps_words(res)
    env = [abs(v) for v in z]
    check(p["psn"] == 0 and max(env) > 0.1 * SSB_LIM, "v03", "a 100 Hz fundamental at -10 dBFS for 300 ms: detector trips %d (want 0), peak %.4f, max |z| %.4f" % (p["psn"], p["pspk"], max(env)))
    # 3. after a trip on a lone step with the PTT still held, the mic term comes back (|y| < 0.015 for 100 ms): a 1 kHz tone 600 ms later is sent
    res = run(settings(M_USB) + [(T_TX, W_TX)], [(7, "e:-6:25@300;r:1000:-20@900:1100")], 1.2, dumps=(4,), mic_raw=True, extra=["--dw", PS_DW])
    z = iq(res)
    p = ps_words(res)
    check(p["psn"] == 1 and p["psm"] == 0 and max(abs(v) for v in z) > 0.1 * SSB_LIM, "v03", "a lone step, then a tone 600 ms later: trips %d, muted at the end %d, max |z| %.4f (the tone gets out)" % (
        p["psn"], p["psm"], max(abs(v) for v in z)))


# ---------------------------------------------------------------------------------------------
# group cessb (27E, GitHub issue 12): Controlled Envelope SSB - src/cessb.inc, 7E 0E mm dd
# ---------------------------------------------------------------------------------------------
CS_DW = ["--dw", "b39d0:20,b3111:2"]                 # (27E) the CESSB block CSD (cessb.inc), MICPKB ALCRMIN
CS_D = 136                                         # (27E) the look-ahead delay in frames = (CS_K + 1) x CS_B (cessb.inc)
CS_DEF = 6                                         # (27E) the default level (dB of drive over the -4 dB limiter target; 7E 0E 01 00 = 6)
SPEECH = os.path.join(os.path.dirname(TREE), "emu", "fw", "fixtures", "fdv", "speech.s16.gz")   # hts1a of codec2 (8 kS/s, 3 s, LGPL-2.1)
_SPEECH = {}


def w7e0e(on, lvl=0):
    """(27E) 7E 0E mm dd: mm bit 0 = CESSB on, dd = level in dB (0 = the default 6, larger than 12 = 12)"""
    return 0x7E0E0000 | (on & 0xFF) << 8 | (lvl & 0xFF)


def speech_file(rms_db=-20.0, lead=0.30, secs=2.4):
    """(27E) the real speech fixture (hts1a) as a raw codec stimulus for net 7 (file: float32 pairs, I = the R slot = the microphone):
    8 -> 48 kS/s (windowed-sinc interpolation, 0..3.6 kHz), `lead` s of silence first (the key, the hold-off, the blank), the first `secs`
    s of speech, scaled to rms_db dBFS RMS over the speech. Returns the path (one file per level, kept for the process)"""
    key = (rms_db, lead, secs)
    if key in _SPEECH:
        return _SPEECH[key]
    import gzip
    raw = gzip.open(SPEECH).read()
    x = list(struct.unpack("<%dh" % (len(raw) // 2), raw))[:int(secs * 8000)]
    L, N = 6, 144                                  # x 6, a 144-tap Blackman-windowed sinc low pass at 3.6 kHz (24 taps per phase)
    c, fc = (N - 1) / 2.0, 3600.0 / FS
    h = [L * 2 * fc * (math.sin(2 * math.pi * fc * (n - c)) / (2 * math.pi * fc * (n - c)) if n != c else 1.0)
         * (0.42 - 0.5 * math.cos(2 * math.pi * n / (N - 1)) + 0.08 * math.cos(4 * math.pi * n / (N - 1))) for n in range(N)]
    y = []
    for m in range(len(x) * L):
        acc = 0.0
        for n in range(m % L, N, L):               # y[m] = sum h[n] x[(m - n) / L] over the n with (m - n) a multiple of L
            k = (m - n) // L
            if 0 <= k < len(x):
                acc += h[n] * x[k]
        y.append(acc)
    r = math.sqrt(sum(v * v for v in y) / len(y))
    g = 10 ** (rms_db / 20) / r
    y = [0.0] * int(lead * FS) + [v * g for v in y]
    d = tempfile.mkdtemp(prefix="cs_")
    p = os.path.join(d, "speech_%g.f32" % rms_db)
    with open(p, "wb") as f:
        f.write(struct.pack("<%df" % (2 * len(y)), *[c for v in y for c in (v, 0.0)]))
    _SPEECH[key] = p
    return p


def welch(z, n=2048):
    """(27E) averaged Hann power spectrum of z (50 % overlap) -> [(f Hz signed, power)]"""
    w = [0.5 - 0.5 * math.cos(2 * math.pi * k / n) for k in range(n)]
    acc = [0.0] * n
    m = 0
    for j in range(0, len(z) - n + 1, n // 2):
        X = fft([z[j + k] * w[k] for k in range(n)])
        for k in range(n):
            acc[k] += abs(X[k]) ** 2
        m += 1
    return [((k if k < n // 2 else k - n) * FS / n, acc[k] / max(m, 1)) for k in range(n)]


def band_db(sp, lo, hi, ref):
    """(27E) power of the spectrum sp between lo <= f < hi (signed Hz) re ref, dB"""
    p = sum(v for f, v in sp if lo <= f < hi)
    return 10 * math.log10(max(p, 1e-30) / max(ref, 1e-30))


def cs_words(res):
    """(27E) the CESSB block (cessb.inc CSD) of a --dw dump"""
    v = res.dw.get(0xb39d0, [0] * 20)
    f = lambda b: struct.unpack("<f", struct.pack("<I", b & 0xFFFFFFFF))[0]
    return {"cf": v[0], "lv": v[1], "act": v[2], "lt": f(v[4]), "g": f(v[12]), "gmin": f(v[15]), "rmin": fdw(res.dw, 0xb3111, 1)}


def cs_speech(ex, mic=0x40, rms_db=-20.0, secs=2.4, word=W_TX, image=None, dumps=(4,)):
    """(27E) USB keyed at T_TX with the speech fixture on the microphone, extra set-up words ex -> (z, res)"""
    p = speech_file(rms_db, secs=secs)
    res = run(settings(M_USB, mic=mic, extra=ex) + [(T_TX, word)], [(7, "file:" + p)], 0.30 + secs, image=image, dumps=dumps, extra=CS_DW, mic_raw=True)
    return iq(res), res


def steady(z, t0=0.45, t1=None):
    """(27E) the steady keyed part: from t0 s of model time (after the hold-off, the ramp, the blank) to t1 (or the end - 60 ms)"""
    a = int(t0 * FS)
    b = int(t1 * FS) if t1 else len(z) - int(0.06 * FS)
    return z[a:b]


def group_cessb():
    # 1. PEAK CEILING under stress (CESSB on, the default level and the top level 12 dB): |z| of every emitted word <= the SSB ceiling
    #    ALCMX x FULL, and the after-modulator limiter tx_alc never acted (E5F ALCRMIN = 1.0: CESSB alone holds the envelope). Stimuli: a hot
    #    two-tone 700 + 1900 Hz on the microphone, high-crest speech bursts (speech_spec, codec peaks -1 dBFS), a whistle 10 dB over the
    #    nominal drive (gain 255), the key-up transient right after the adaptive blank (a decaying step at 25 ms), white-noise bursts
    T_BL = 260.0
    stress = [("two-tone 700 + 1900 Hz -3 dBFS each, gain 255", 0xFF, "r:700:-3;r:1900:-3", False),
              ("speech bursts, codec peaks -1 dBFS", 0x80, speech_spec(pk_db=-1.0), True),
              ("whistle 1460 Hz -0.1 dBFS + 2920 Hz -10 dBFS, gain 255 (+10 dB over nominal)", 0xFF, "r:1460:-0.1;r:2920:-10", False),
              ("key-up transient: step -1 dBFS tau 25 ms at the blank's end, then speech", 0x80, "e:-1:25@%g;" % T_BL + speech_spec(t0=300, pk_db=-6.0), True),
              ("white-noise bursts -6 dBFS rms, 40 ms on / 60 ms off, gain 255", 0xFF, ";".join("rn:-6@%d:%d" % (t, t + 40) for t in range(150, 1300, 100)), False)]
    cases = [(n, g, s, raw, lv) for n, g, s, raw in stress for lv in (0, 12)]
    def pk(c):
        name, g, s, raw, lv = c
        res = run(settings(M_USB, mic=g, extra=[w7e0e(1, lv)]) + [(T_TX, W_TX)], [(7, s)], 1.2, dumps=(4,), extra=CS_DW, mic_raw=raw)
        z = iq(res)
        return max(abs(v) for v in z), cs_words(res), sum(abs(v) ** 2 for v in steady(z)) / max(len(steady(z)), 1)
    for (name, g, s, raw, lv), (mx, w, ms) in zip(cases, pmap(pk, cases)):
        check(mx <= SSB_LIM and db(mx) - db(SSB_LIM) >= -1.0 and w["rmin"] == 1.0 and w["act"] == 1 and w["gmin"] < 1.0, "cessb",
              "peak ceiling, %s, level %d dB: max |z| %.5f = %+.3f dB re the SSB ceiling %.5f (want -1.0 .. 0: driven to the ceiling, never over it), E5F %.6f (want 1.0: tx_alc never acted), "
              "CESSB active %d, lowest gain %.3f = %.2f dB, mean power %.2f dB re the ceiling" % (
                  name, lv or CS_DEF, mx, db(mx) - db(SSB_LIM), SSB_LIM, w["rmin"], w["act"], w["gmin"], db(w["gmin"]), 10 * math.log10(max(ms, 1e-30)) - db(SSB_LIM)))
    # 2. TALK POWER at equal PEP (the key metric): the real speech fixture (hts1a, -20 dBFS RMS at the codec, mic gain 25 % = 0x40, the
    #    product's default) - mean |z|^2 of the steady keyed part with CESSB on against the default chain (no 7E 0E), both under the SAME
    #    ceiling. Want >= +3 dB at the default level; the levels 3 / 9 / 12 dB reported and rising; the peak-to-average ratio falls as much
    lv_list = [None, 3, CS_DEF, 9, 12]
    outs = pmap(lambda lv: cs_speech([] if lv is None else [w7e0e(1, lv)]), lv_list)
    zs = {lv: steady(z) for lv, (z, r) in zip(lv_list, outs)}
    pw = {lv: sum(abs(v) ** 2 for v in zz) / len(zz) for lv, zz in zs.items()}
    pkv = {lv: max(abs(v) for v in zz) for lv, zz in zs.items()}
    gain = {lv: 10 * math.log10(pw[lv] / pw[None]) for lv in lv_list}
    papr = {lv: db(pkv[lv]) - 10 * math.log10(pw[lv]) for lv in lv_list}
    for lv in lv_list[1:]:
        print("INFO cessb: speech fixture, level %2d dB: mean power %+.2f dB re the default chain, PEP %.5f (%+.2f dB re the ceiling), PAPR %.2f dB (default chain %.2f dB, PEP %+.2f dB)" % (
            lv, gain[lv], pkv[lv], db(pkv[lv]) - db(SSB_LIM), papr[lv], papr[None], db(pkv[None]) - db(SSB_LIM)))
    w0 = cs_words(outs[2][1])
    check(gain[CS_DEF] >= 3.0 and max(pkv.values()) <= SSB_LIM and w0["rmin"] == 1.0, "cessb",
          "talk power, speech fixture (hts1a, -20 dBFS RMS, mic gain 0x40): CESSB level %d dB %+.2f dB mean power re the default chain (want >= +3.0) at the same "
          "ceiling (PEP %+.2f / %+.2f dB re it, both <= 0), PAPR %.2f -> %.2f dB, E5F %.6f, lowest CESSB gain %.2f dB" % (
              CS_DEF, gain[CS_DEF], db(pkv[CS_DEF]) - db(SSB_LIM), db(pkv[None]) - db(SSB_LIM), papr[None], papr[CS_DEF], w0["rmin"], db(w0["gmin"])))
    check(gain[3] < gain[CS_DEF] < gain[9] < gain[12] and gain[3] > 0.5, "cessb", "talk power rises with the level: %s" % " ".join(
        "%d:%+.2f" % (lv, gain[lv]) for lv in lv_list[1:]))
    # 3. SPLATTER: the averaged spectrum (2048-point Hann, Welch) of the speech fixture keyed, CESSB at the default level and at 12 dB against
    #    the default chain: power beyond +-3 kHz of the carrier and in the opposite side band re the in-band power, and the worst single
    #    2048-frame window beyond +-3 kHz (far3k: the highest bin re the highest bin, as group v02)
    sp = {lv: welch(zs[lv]) for lv in (None, CS_DEF, 12)}
    for lv in (None, CS_DEF, 12):
        s_ = sp[lv]
        inb = sum(v for f, v in s_ if 150.0 <= f < 2400.0)
        o3 = band_db(s_, 3000.0, 24000.0, inb)
        o3n = band_db(s_, -24000.0, -3000.0, inb)
        o35 = band_db(s_, 3500.0, 24000.0, inb)
        opp = band_db(s_, -3000.0, -150.0, inb)
        e24 = band_db(s_, 2700.0, 3000.0, inb)
        z = zs[lv]
        worst = max(far3k(z, j) for j in range(0, len(z) - 2048, 1024))
        if lv is None:
            ref = (o3, o3n, opp, worst)
            print("INFO cessb: default chain, speech: beyond +3 kHz %.1f dB, beyond -3 kHz %.1f dB, opposite side band %.1f dB, 2.7..3.0 kHz %.1f dB re in band; worst window beyond +-3 kHz %.1f dBc" % (
                o3, o3n, opp, e24, worst))
            continue
        check(o3 <= -50.0 and o35 <= -55.0 and o3n <= -50.0 and opp <= -30.0 and worst <= -45.0, "cessb",
              "splatter, speech fixture, level %d dB: beyond +3 kHz %.1f dB (want <= -50; default chain %.1f), beyond +3.5 kHz %.1f dB (want <= -55), beyond -3 kHz %.1f dB "
              "(want <= -50; %.1f), opposite side band %.1f dB (want <= -30; %.1f), 2.7..3.0 kHz %.1f dB re in band; worst 2048-frame window beyond +-3 kHz %.1f dBc "
              "(want <= -45; default chain %.1f)" % (lv, o3, ref[0], o35, o3n, ref[1], opp, ref[2], e24, worst, ref[3]))
    # two-tone through the microphone, over-driven by 6 dB into CESSB: the intermodulation stays near the tones (3rd order at 300 / 2300 Hz is
    # in band), nothing beyond +-3 kHz above -50 dB re the tones, nothing in the opposite side band above -35 dB
    res = run(settings(M_USB, mic=0x40, extra=[w7e0e(1, CS_DEF)]) + [(T_TX, W_TX)], [(7, "r:700:-20;r:1900:-20")], 1.0, dumps=(4,), extra=CS_DW)
    z = steady(iq(res), 0.45, 0.95)
    s_ = welch(z)
    tone = max(v for f, v in s_ if 600 <= f < 2000)
    o3, opp = band_db(s_, 3000.0, 24000.0, tone), band_db(s_, -24000.0, -150.0, tone)
    check(o3 <= -50.0 and opp <= -35.0 and max(abs(v) for v in z) <= SSB_LIM, "cessb", "two-tone 700 + 1900 Hz, CESSB level %d dB: beyond +3 kHz %.1f dB (want <= -50), "
          "below -150 Hz %.1f dB (want <= -35) re one tone; max |z| %.5f" % (CS_DEF, o3, opp, max(abs(v) for v in z)))
    # 4. a STEADY tone over the ceiling: a constant gain (no limit cycle of the gain, it is feed-forward): over the last 350 ms the envelope as
    #    flat as the default chain's (whose ripple is the Hilbert pair's -55 dB residual side band: ~0.015 dB) within 0.005 dB, its highest spur
    #    within 1 dB of the default chain's, the CESSB gain below 1 (a constant gain: the ripple of a varying one would show)
    def tone_st(ex):
        res = run(settings(M_USB, mic=0x80, extra=ex) + [(T_TX, W_TX)], [(7, "r:1000:-6")], 1.0, dumps=(4,), extra=CS_DW)
        z = steady(iq(res), 0.6, 0.95)
        env = [abs(v) for v in z]
        s_ = welch(z)
        t1 = max(v for f, v in s_ if 900 <= f < 1100)
        return db(max(env)) - db(min(env)), max(10 * math.log10(max(v, 1e-30) / t1) for f, v in s_ if not 850 <= f < 1150), max(env), cs_words(res)
    (r0, s0, m0, _), (rip, spur, mx, w) = pmap(tone_st, [[w7e0e(0, 12)], [w7e0e(1, 12)]])
    check(rip <= r0 + 0.005 and spur <= s0 + 1.0 and mx <= SSB_LIM and w["g"] < 0.999, "cessb",
          "steady 1 kHz tone over the ceiling, level 12 dB: envelope ripple %.4f dB (default chain %.4f), highest spur %.1f dB re the tone (default chain %.1f), "
          "max |z| %.5f (%+.2f dB re the ceiling; default chain %+.2f), CESSB gain %.4f = %.2f dB (lowest since the key %.4f: the onset)" % (
              rip, r0, spur, s0, mx, db(mx) - db(SSB_LIM), db(m0) - db(SSB_LIM), w["g"], db(w["g"]), w["gmin"]))
    # 5. OFF / NOT VOICE = BIT FOR BIT: CESSB off (7E 0E 00 00) = no word at all; CESSB ON in every path it must not touch: USB-D (word 00 bit 1
    #    clear, USB MOD in the mix), 7E 02 01 (CPU audio), 7E 02 03 (the test tone: sha256 as 23Q), CW, AM, FM - DFX_TXIF bit for bit as without it
    sp_ = [(7, "file:" + speech_file(-20.0, secs=0.4))]
    paths = [("USB speech, 7E 0E 00 00", [w7e0e(0)], W_TX, sp_, M_USB, True),
             ("USB-D (USB MOD, word 00 bit 1 clear), CESSB on", [w7e0e(1, 12)], W_TX_USB, [(0, "r:1500:-6")], M_USB, False),
             ("7E 02 01 (CPU audio), CESSB on", [w7e02(1), w7e0e(1, 12)], W_TX, [(11, "l:1000:-6")], M_USB, False),
             ("CW keyed, CESSB on", [w43(600), w7e0e(1, 12)], 0x00a10516, [], M_CW, False),
             ("AM, CESSB on", [w7e0e(1, 12)], W_TX, [(7, "r:1000:-6")], M_AM, False),
             ("FM, CESSB on", [w7e0e(1, 12)], W_TX, [(7, "r:1000:-6")], M_FM, False),
             ("LSB-D-like: LSB, USB MOD, CESSB on", [w7e0e(1, 12)], W_TX_USB, [(0, "r:1500:-6")], M_LSB, False)]
    def pair(c):
        name, ex, word, ni, code, raw = c
        ex0 = [(w7e0e(0, w & 0xFF) if w & 0x100 else 0x7E050000) if w >> 16 == 0x7E0E else w for w in ex]   # a word at the same place (CESSB off / the no-op 7E 05 00 00): the link timing alike
        a = run(settings(code, mic=0x40, extra=ex) + [(T_TX, word)], ni, 0.7, dumps=(4,), mic_raw=raw)
        b = run(settings(code, mic=0x40, extra=ex0) + [(T_TX, word)], ni, 0.7, dumps=(4,), mic_raw=raw)
        return a.net[4], b.net[4]
    for (name, ex, word, ni, code, raw), (a, b) in zip(paths, pmap(pair, paths)):
        nz = sum(1 for v in a if v)
        check(len(a) > 40000 and a == b and nz > 1000, "cessb", "%s: DFX_TXIF bit for bit as without 7E 0E (%d words, %d non-zero)" % (name, len(a), nz))
    import hashlib
    res = run(settings(M_USB, extra=[w7e02(3), w7e0e(1, 12)]) + [(T_TX, W_TX)], [(7, "r:1500:-0.5")], 0.45, dumps=(4,))
    w = res.net[4][TQ_SHIFT:TQ_SHIFT + 26000]
    h = hashlib.sha256(struct.pack("<%di" % len(w), *w)).hexdigest()[:16]
    check(h == TONE_REF["USB"], "cessb", "test tone 7E 02 03 00 with CESSB on (level 12): sha256 %s (23Q: %s)" % (h, TONE_REF["USB"]))
    # 6. LATENCY: the look-ahead delay is CS_D frames (2.83 ms): a 1 kHz burst's onset with CESSB on CS_D frames after the one without
    def onset(ex):
        r = run(settings(M_USB, mic=0x40, extra=ex) + [(T_TX, W_TX)], [(7, "r:1000:-30@450:700")], 0.8, dumps=(4,))
        z = iq(r)
        pkk = max(abs(v) for v in z)
        return next(i for i, v in enumerate(z) if abs(v) > 0.5 * pkk), pkk
    (j0, p0), (j1, p1) = pmap(onset, [[w7e0e(0, CS_DEF)], [w7e0e(1, CS_DEF)]])
    check(j1 - j0 == CS_D and abs(db(p1) - db(p0)) < 0.01, "cessb", "latency: a 1 kHz burst below the ceiling reaches half its level at frame %d with CESSB, %d without: "
          "+%d frames = %.2f ms (want %d = %.2f ms), the same level (%+.3f dB: no gain reduction below the ceiling)" % (j1, j0, j1 - j0, (j1 - j0) / 48.0, CS_D, CS_D / 48.0, db(p1) - db(p0)))
    # 7. CHANGES WHILE KEYED: 7E 0E on sent while transmitting acts from the NEXT key (this over bit for bit as CESSB off); a level change while
    #    keyed (12 -> 3 dB) moves the drive smoothly (the limiter target slews, ~10 ms): no frame-to-frame step of the envelope above 2 % of the tone
    a = run(settings(M_USB, mic=0x40) + [(T_TX, W_TX), (500.0, w7e0e(1, 12))], sp_, 0.8, dumps=(4,), mic_raw=True)
    b = run(settings(M_USB, mic=0x40) + [(T_TX, W_TX), (500.0, w7e0e(0, 12))], sp_, 0.8, dumps=(4,), mic_raw=True)
    check(a.net[4] == b.net[4], "cessb", "7E 0E 01 0C sent while keyed: the running over bit for bit as CESSB off (%d words; it acts from the next key)" % len(a.net[4]))
    r = run(settings(M_USB, mic=0x80, extra=[w7e0e(1, 12)]) + [(T_TX, W_TX), (600.0, w7e0e(1, 3))], [(7, "r:1000:-12")], 0.9, dumps=(4,), extra=CS_DW)
    z = iq(r)
    env = [abs(v) for v in z[int(0.5 * FS):int(0.85 * FS)]]
    blk = [max(env[k:k + 48]) for k in range(0, len(env) - 48, 48)]
    step = max(abs(blk[k + 1] - blk[k]) for k in range(len(blk) - 1)) / max(blk)
    check(step <= 0.02 and max(env) <= SSB_LIM and cs_words(r)["lv"] == 3, "cessb", "level 12 -> 3 dB while keyed (steady tone): the largest 1 ms envelope step %.2f %% of the tone (want <= 2 %%), level now %d" % (
        100 * step, cs_words(r)["lv"]))
    # 8. READBACKS over the link: E000007F CESSB gain now, E0000080 the lowest since the key (float bits), E0000081 = 80000000 | active << 9 | on << 8 |
    #    level; dsp_rx (TX_ENABLE = 0) ignores 7E 0E and answers 0
    B_answer = lambda res, t_ms: next((w for cyc, w in res.replies if cyc > t_ms * 245760 and w >> 28 not in (0, 1, 2)), None)   # (btcheck.answer)
    q = [(900.0, 0xE000007F), (950.0, 0xE0000080), (1000.0, 0xE0000081)]
    ans = {}
    for nm, img in (("dsp_trx", IMAGE), ("dsp_rx", RXIMAGE)):
        r = run(settings(M_USB, mic=0xFF, extra=[w7e0e(1, 9)]) + [(T_TX, W_TX)] + q, [(7, "r:1000:-3")], 1.1, image=img, dumps=(4,))
        ans[nm] = [B_answer(r, t) for t, w in q]
    # 9. CESSB OFF = THE DELIVERED 27C BIT FOR BIT: main/firmware/images/O705RX27C.LDR (the product IF-DSP before CESSB, dsp_trxconv) turned
    #    back into a runner image, against this build's dsp_trxconv without any 7E 0E (the default: off) - DFX_TXIF of every path the same from its
    #    first non-zero word on (the boot stream is 1648 bytes longer: the end of the run cuts one frame earlier). AM / FM with the MICROPHONE are
    #    not in the list: the longer boot starts SPORT3 B (the codec) at another phase of the frame clock, so the microphone reaches the chain one
    #    frame later than the AM / FM carrier ramp (SP3BN: 2 words fewer) - the same samples, shifted against the carrier; their modulation path
    #    is checked with the test tone here and with CESSB on against off (group cessb 5) within this build
    d27 = tempfile.mkdtemp(prefix="cs27c_")
    radio = open(os.path.join(os.path.dirname(TREE), "main", "firmware", "images", "O705RX27C.LDR"), "rb").read()
    rev = bytes(int("{:08b}".format(i)[::-1], 2) for i in range(256))
    open(os.path.join(d27, "27c.ldr"), "wb").write(radio.translate(rev))   # (mkradio.py: every byte bit-reversed; its own inverse)
    subprocess.run([sys.executable, "-I", "-B", os.path.join(HERE, "mkic553.py"), os.path.join(d27, "27c.ldr"), "--r1", os.path.join(d27, "27c_r1.bin"),
                    "--image", os.path.join(d27, "27c_ic553.bin")], capture_output=True, check=True)
    img27, conv = os.path.join(d27, "27c_ic553.bin"), os.path.join(os.path.dirname(IMAGE), "dsp_trxconv_ic553.bin")
    sp2 = [(7, "file:" + speech_file(-20.0, secs=0.4))]
    same = [("USB speech", M_USB, W_TX, sp2, True, []), ("LSB speech", M_LSB, W_TX, sp2, True, []), ("USB hot speech bursts", M_USB, W_TX, [(7, speech_spec(pk_db=-1.0))], True, []),
            ("USB-D (USB MOD)", M_USB, W_TX_USB, [(0, "r:1500:-6")], False, []), ("AM test tone", M_AM, W_TX, [], False, [w7e02(3)]),
            ("FM test tone", M_FM, W_TX, [], False, [w7e02(3)]), ("CW keyed", M_CW, 0x00a10516, [], False, [w43(600)]),
            ("7E 02 01 CPU audio", M_USB, W_TX, [(11, "l:1000:-6")], False, [w7e02(1)]), ("7E 02 03 04 two-tone", M_USB, W_TX, [], False, [w7e02(3, 4)])]
    def vs27(c):
        name, code, word, ni, raw, ex = c
        a = run(settings(code, mic=0x40, extra=ex) + [(T_TX, word)], ni, 0.7, image=conv, dumps=(4,), mic_raw=raw)
        b = run(settings(code, mic=0x40, extra=ex) + [(T_TX, word)], ni, 0.7, image=img27, dumps=(4,), mic_raw=raw)
        a, b = a.net[4], b.net[4]
        fa, fb = next((i for i, v in enumerate(a) if v), 0), next((i for i, v in enumerate(b) if v), 0)
        n = min(len(a) - fa, len(b) - fb)
        return a[fa:fa + n], b[fb:fb + n], fa, fb
    for (name, code, word, ni, raw, ex), (a_, b_, fa, fb) in zip(same, pmap(vs27, same)):
        check(len(a_) > 30000 and a_ == b_ and sum(1 for v in a_ if v) > 1000 and fa == fb, "cessb",
              "CESSB off (no 7E 0E): %s, dsp_trxconv DFX_TXIF bit for bit as the delivered 27C (%d words from the first non-zero one, word %d / %d; first difference %s)" % (
                  name, len(a_), fa, fb, next((k for k in range(len(a_)) if a_[k] != b_[k]), "none")))
    fl = lambda v: struct.unpack("<f", struct.pack("<I", v))[0] if v is not None else float("nan")
    a, b = ans["dsp_trx"], ans["dsp_rx"]
    check(a[2] == 0x80000309 and 0.0 < fl(a[0]) < 0.9 and 0.0 < fl(a[1]) <= fl(a[0]) + 1e-6 and b[2] in (None, 0), "cessb",
          "debug words, dsp_trx keyed with 7E 0E 01 09 over the ceiling: E7F %s (gain now %.3f), E80 %s (lowest %.3f), E81 %s (want 80000309); dsp_rx E81 %s (want 0)" % tuple(
              [("%08x" % v if v is not None else "none") for v in a[:1]] + [fl(a[0])] + [("%08x" % a[1]) if a[1] is not None else "none", fl(a[1])] +
              [("%08x" % v if v is not None else "none") for v in (a[2], b[2])]))


GROUPS = {"cessb": group_cessb, "v03": group_v03, "v02": group_v02, "v23": group_v23, "gate": group_gate, "eq": group_eq, "txbw": group_txbw, "blank": group_blank, "limiter": group_limiter, "mic": group_mic, "att": group_att, "stone": group_stone, "ssb": group_ssb, "cw": group_cw, "am": group_am, "fm": group_fm, "data": group_data, "alc": group_alc, "keying": group_keying,
          "ctcss": group_ctcss, "vox": group_vox, "switch": group_switch, "safety": group_safety, "budget": group_budget}


def main():
    global RUNNER, IMAGE, RXIMAGE, VERBOSE
    ap = argparse.ArgumentParser()
    ap.add_argument("--group", required=True, choices=list(GROUPS) + ["all"])
    ap.add_argument("--image")
    ap.add_argument("--rximage")
    ap.add_argument("--run")
    ap.add_argument("-v", action="store_true")
    a = ap.parse_args()
    if a.image:
        IMAGE = a.image
    if a.rximage:
        RXIMAGE = a.rximage
    if a.run:
        RUNNER = a.run
    groups = list(GROUPS) if a.group == "all" else [a.group]
    rc = 0
    for g in groups:
        COUNT["pass"] = COUNT["fail"] = 0
        GROUPS[g]()
        print("RESULT %s %s (%d pass, %d fail)" % (g, "PASS" if not COUNT["fail"] else "FAIL", COUNT["pass"], COUNT["fail"]))
        rc |= 1 if COUNT["fail"] else 0
    sys.exit(rc)


if __name__ == "__main__":
    main()
