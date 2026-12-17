#!/usr/bin/env python3
"""Checks of the IQ stream to the main CPU (src/iqout.inc, CONTRACT_IQ.md) in the standalone runner.

    iqcheck.py --group GROUP [--image IMG] [--run RUNNER] [-v]       (run in rza1h-dev, see check.sh)

Method (as tools/rxcheck.py): sharc_run_iq boots IMG, its model of the main CPU's link sends firmware-main's
start-up words, then our extension word 7E 01 mm xx (--cmds right after them, or --tcmd MS:HEX at a model time),
a synthetic receive IF (--iq) goes into DFR_RXIF and every word the DSP puts on the three CPU streams
(--netdump 13 = DCX_FMT, 12 = DCX_LAN, 15 = DCX_REC) and on the speaker net (5 = DAX_DET1) is captured. The
receiver in this file (Rx12, Rx48) is the reference implementation of the CPU-side algorithm of CONTRACT_IQ.md:
the checks run the captured words through it, so the documented synchronisation is what is tested.

Groups (one summary line each in check.sh):
  link     capability bit 2 of 7E 00, query form 7E 01 FF xx (version, mode, stream), invalid words ignored
  m1       mode 1, 48 kS/s raw: words equal the FPGA's words, tones at +-7 kHz (level, image), tags, no loss
  m2       mode 2, 12 kS/s: tones, pass-band ripple, alias rejection, image, group delay / time stamp, framing
  m3       mode 3, the channel-filtered complex signal u
  sync     CPU receiver: start at any word, lost words, repeated group, 16-bit sequence wrap
  switch   mode changes at run time (--tcmd), stream choice, idle in mode 0 on all three nets
  speaker  the speaker audio (net 5) is bit-identical with and without the stream, in every mode
  budget   instructions per 48 kHz frame added by each mode (limit in BUDGET_MAX)
Exit 1 when a check fails."""
import argparse
import math
import os
import re
import struct
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
TREE = os.path.dirname(HERE)                       # ifdsp/
OUT = os.path.join(os.path.dirname(TREE), "out", "ifdsp")
FS = 48000.0
RUNNER = os.path.join(OUT, "sharc_run_iq")
IMAGE = os.path.join(OUT, "rx", "dsp_rx_ic553.bin")
VERBOSE = False
COUNT = {"pass": 0, "fail": 0}
BUDGET_MAX = 1280                                  # instructions per frame, whole program, any mode: 25 % of the 5120 core cycles of a frame (was 700, a round number; raised 2026-12-08 when the DFR_WFM stream and ICOM's laws were merged)
NTAP = 81                                          # FIR length of mode 2 (gen_iq_tables.py)
SETTLE = 20                                        # groups flagged "settling" after a mode 2 start
FMT, LAN, REC = 13, 12, 15                         # board net numbers of the three streams


def word(mm, xx=0):
    return 0x7E010000 | (mm & 0xFF) << 8 | (xx & 0xFF)


# ---------------------------------------------------------------------------------------------
# running
# ---------------------------------------------------------------------------------------------
def run(iq=None, cmds=(), tcmd="", secs=0.8, nets=(FMT,), extra=()):
    """-> dict: nets {net: [uint32]}, replies [uint32], insns, frames (SPORT2B frame count), stdout"""
    files = {}
    args = [RUNNER, "--image", IMAGE, "--cpu", "-n", str(int(245.76e6 * secs)), "-q"]
    if cmds:
        args += ["--cmds", ",".join("%08x" % w for w in cmds)]
    if tcmd:
        args += ["--tcmd", tcmd]
    if iq:
        args += ["--iq", iq]
    for n in nets:
        fd, p = tempfile.mkstemp(prefix="iq_", suffix=".raw")
        os.close(fd)
        files[n] = p
        args += ["--netdump", "%d:%s" % (n, p)]
    args += list(extra)
    r = subprocess.run(args, capture_output=True, text=True)
    res = {"nets": {}, "stdout": r.stdout}
    for n, p in files.items():
        d = open(p, "rb").read()
        os.unlink(p)
        res["nets"][n] = list(struct.unpack("<%dI" % (len(d) // 4), d[:len(d) // 4 * 4]))
    res["replies"] = [int(m.group(1), 16) for m in re.finditer(r"hsk0=1 mosi ffffffff miso ([0-9a-f]{8})", r.stdout)]
    res["insns"] = int(re.search(r"INSNS=(\d+)", r.stdout).group(1)) if "INSNS=" in r.stdout else 0
    m = re.search(r"^  00462 r\d+\s+w(\d+)", r.stdout, re.M)
    res["frames"] = int(m.group(1)) // 2 if m else 0
    return res


def check(ok, name, detail):
    COUNT["pass" if ok else "fail"] += 1
    print("%s %s: %s" % ("PASS" if ok else "FAIL", name, detail))
    sys.stdout.flush()
    return ok


def pmap(fn, items):
    with ThreadPoolExecutor(max_workers=max(1, min(8, os.cpu_count() or 1))) as ex:
        return list(ex.map(fn, items))


def db(v):
    return 20 * math.log10(max(v, 1e-15))


def s32(w):
    return w - (1 << 32) if w & 0x80000000 else w


# ---------------------------------------------------------------------------------------------
# the CPU-side receivers (reference implementation of CONTRACT_IQ.md section 6)
# ---------------------------------------------------------------------------------------------
class Rx48:
    """modes 1 and 3: one frame = L (Q) and R (I), low byte = tag. words = the slot sequence as received,
    start = index of the first word the receiver looks at (may be an R slot). Returns (samples, events):
    samples = list of (n, kind, tx, I, Q) with I, Q as floats (full scale 1.0), events = list of strings."""

    @staticmethod
    def ok(a, b):                                   # a = slot holding the sequence byte, b = the other one
        return ((b & 0xFF) >> 2) == ((~a & 0xFF) >> 2)

    def decode(self, words, start=0, once=False):
        out, ev = [], []
        # lock: the first word position (any alignment) from which 8 consecutive frames pass the tag check and count up
        al = None
        for a in range(0, 64):
            i = start + a
            good = 0
            for k in range(8):
                if i + 2 * k + 2 >= len(words):
                    break
                p, q, p2 = words[i + 2 * k], words[i + 2 * k + 1], words[i + 2 * k + 2]
                if self.ok(p, q) and ((p2 & 0xFF) == (((p & 0xFF) + 1) & 0xFF)):
                    good += 1
            if good == 8:
                al = a
                break
        if al is None:
            return out, ["no lock"]
        last = None
        i = start + al
        bad = 0
        self.end = len(words)
        while i + 1 < len(words):
            a, b = words[i], words[i + 1]
            n = a & 0xFF
            if not self.ok(a, b):
                bad += 1
                if bad == 4 and once:
                    self.end = i - 6
                    ev.append("lock lost at word %d" % self.end)
                    break
                ev.append("tag error at word %d" % i)
            else:
                bad = 0
                if last is not None and n != ((last + 1) & 0xFF):
                    ev.append("gap %d at word %d" % (((n - last - 1) & 0xFF), i))
                last = n
                out.append((n, b & 1, (b >> 1) & 1, s32(b & 0xFFFFFF00) / 2.0 ** 31, s32(a & 0xFFFFFF00) / 2.0 ** 31, i))
            i += 2
        return out, ev


class Rx12:
    """mode 2: groups of 8 words: HDR 0xA5 seq16, INFO 0x5A vm ff, Q, I, 0, 0, 0, 0. Lock = three groups with
    the markers at stride 8 and consecutive sequence numbers, at any word offset."""

    @staticmethod
    def hdr_at(w, p):
        return p + 7 < len(w) and (w[p] >> 24) == 0xA5 and (w[p + 1] >> 24) == 0x5A

    def decode(self, words, start=0, once=False):
        """once: stop at the first loss of lock (self.end = word after the last good group).
        -> (samples, events): samples = (seq, flags, mode, I, Q); events = 'lock at word p', 'lost N groups after seq',
        'repeat seq', 'lock lost at word p'"""
        out, ev = [], []
        self.end = len(words)
        p = start
        locked = False
        last = None
        while p + 7 < len(words):
            if not locked:
                ok = False
                if self.hdr_at(words, p):
                    s0 = (words[p] >> 8) & 0xFFFF
                    ok = all(self.hdr_at(words, p + 8 * k) and ((words[p + 8 * k] >> 8) & 0xFFFF) == ((s0 + k) & 0xFFFF)
                             for k in (1, 2))
                    ok = ok and self.hdr_at(words, p)
                if not ok:
                    p += 1
                    continue
                locked = True
                ev.append("lock at word %d" % p)
                last = None
            if not self.hdr_at(words, p):
                ev.append("lock lost at word %d" % p)
                if once:
                    self.end = p
                    return out, ev
                locked = False
                p += 1
                continue
            seq = (words[p] >> 8) & 0xFFFF
            info = words[p + 1]
            if last is not None:
                d = (seq - last) & 0xFFFF
                if d == 0 or d >= 0x8000:
                    ev.append("repeat seq %d" % seq)
                    p += 8
                    continue
                if d != 1:
                    ev.append("lost %d groups after seq %d" % (d - 1, last))
            last = seq
            out.append((seq, (info >> 8) & 0xFF, (info >> 16) & 0xF, s32(words[p + 3]) / 2.0 ** 31, s32(words[p + 2]) / 2.0 ** 31,
                        tuple(words[p + 4:p + 8]), p))
            p += 8
        return out, ev


# ---------------------------------------------------------------------------------------------
# measurements on complex sample lists
# ---------------------------------------------------------------------------------------------
def cdft(z, f, fs):
    """complex amplitude of the component at f Hz (Hann-windowed single bin), z = list of complex"""
    n = len(z)
    if n < 2:
        return 0j
    w = 2 * math.pi * f / fs
    c, s = math.cos(w), -math.sin(w)
    zr, zi = 1.0, 0.0
    acc = 0j
    sw = 0.0
    k = 2 * math.pi / n
    for i, v in enumerate(z):
        h = 0.5 - 0.5 * math.cos(k * i)
        acc += v * h * complex(zr, zi)
        sw += h
        zr, zi = zr * c - zi * s, zr * s + zi * c
    return acc / sw


def tone_iq(off, dbfs):
    return "t:%g:%g" % (off, dbfs)


def m2_samples(res, net=FMT):
    """decode the captured mode 2 stream; -> list of complex (I + jQ), flags list, events"""
    smp, ev = Rx12().decode(res["nets"][net])
    return smp, ev


def tail_c(smp, n):
    s = [complex(x[3], x[4]) for x in smp if not (x[1] & 2)]       # settled samples only
    return s[-n:]


# ---------------------------------------------------------------------------------------------
# group link
# ---------------------------------------------------------------------------------------------
def group_link():
    # extension query: capability bits 0 (receive features), 2 (IQ_CAP), 5 (tone module, src/tone.inc) and 6 (RF gain is the digital
    # fall-back: dsp_rx does not drive the step attenuator), version 1: FE 4F 01 65 for the receive-only variant
    r = run(cmds=[0x7E000000], secs=0.6)
    want = 0xFE4F01E5                               # (23E) + bit 7: the CW side tone in receive
    check(want in r["replies"], "link", "7E 00 -> %08x (version 1, capabilities 0b1100101 = receive features + IQ stream + tone module + RF gain digital fall-back); replies %s" %
          (want, ["%08x" % x for x in r["replies"] if x >> 28 == 15][-3:]))
    # IQ query before any enable: FE 49 vm sc : version 1, mode 0, stream 0, modes 1 .. 3 available
    r = run(cmds=[word(0xFF)], secs=0.6)
    check(0xFE491007 in r["replies"], "link", "7E 01 FF 00 (off) -> FE491007; replies %s" %
          ["%08x" % x for x in r["replies"] if x >> 28 == 15])
    # after enabling mode 2 on stream 1 (DCX_LAN)
    r = run(cmds=[word(2, 1), word(0xFF)], secs=0.6)
    check(0xFE491217 in r["replies"], "link", "mode 2 stream 1, then query -> FE491217; replies %s" %
          ["%08x" % x for x in r["replies"] if x >> 28 == 15])
    # invalid mode / stream are ignored: the state stays mode 1 stream 2
    r = run(cmds=[word(1, 2), word(4, 0), word(2, 3), word(0x80, 0), word(0xFF)], secs=0.6)
    check(0xFE491127 in r["replies"], "link", "words 7E 01 04 00 / 02 03 / 80 00 ignored; query -> FE491127; replies %s" %
          ["%08x" % x for x in r["replies"] if x >> 28 == 15])
    # not answered unasked: no class F word without a query
    base = run(cmds=[], secs=0.6)["replies"]
    r = run(cmds=[word(2, 0)], secs=0.6)
    # (the word itself takes one of the CPU model's poll slots: the reply list is the same but for at most two words at its end)
    n = min(len(base), len(r["replies"]))
    check(r["replies"][:n] == base[:n] and abs(len(base) - len(r["replies"])) <= 2 and len(base) > 0, "link",
          "setting a mode produces no reply word (%d replies, %d without the word, equal over the common length)" % (len(r["replies"]), len(base)))


# ---------------------------------------------------------------------------------------------
# group m1
# ---------------------------------------------------------------------------------------------
TONE_K0 = 6789.37                                   # Hz: no period within the run, so a frame index is unique


def stim_words(off, dbfs, k):
    """(Q word, I word) that src/iq_hook.h hands the DSP at stimulus frame k for a lone complex tone"""
    a = 10 ** (dbfs / 20)
    ph = 2 * math.pi * off * (k / 48000.0)
    out = []
    for v in (a * math.sin(ph), a * math.cos(ph)):
        v = min(0.9999999, max(-1.0, v))
        out.append(int(v * 2147483648.0) & 0xFFFFFF00)
    return tuple(out)


def find_k0(w, off=TONE_K0, dbfs=-20):
    """stimulus frame index of stream frame 0 of a mode 1 capture (the model sends one zero frame before the first
    word the DSP writes: it is skipped), or None"""
    j0 = next((j for j in range(0, min(len(w) // 2, 8)) if (w[2 * j], w[2 * j + 1]) != (0, 0)), None)
    if j0 is None or len(w) < 1000:
        return None
    first = (w[2 * j0] & 0xFFFFFF00, w[2 * j0 + 1] & 0xFFFFFF00)
    for k in range(0, 60000):
        if stim_words(off, dbfs, k) == first:
            if all(stim_words(off, dbfs, k + j) == (w[2 * (j0 + j)] & 0xFFFFFF00, w[2 * (j0 + j) + 1] & 0xFFFFFF00) for j in range(1, 300)):
                return k - j0
    return None


def m1_case(off):
    r = run(iq=tone_iq(off, -20), cmds=[word(1)], secs=0.7)
    w = r["nets"][FMT]
    s, ev = Rx48().decode(w)
    return off, w, s, ev, r


def group_m1():
    res = pmap(m1_case, [7000, -7000, 23500, -23500, 100, TONE_K0])
    for off, w, s, ev, r in res:
        z = [complex(x[3], x[4]) for x in s][-9600:]
        a = cdft(z, off, FS)
        im = cdft(z, -off, FS)
        e = db(abs(a)) - (-20)
        check(len(s) > 20000 and abs(e) < 0.02, "m1", "tone %+g Hz at -20 dBFS: level error %+.4f dB (%d frames)" % (off, e, len(s)))
        check(db(abs(a)) - db(abs(im)) > 100, "m1", "tone %+g Hz: image at %+g Hz is %.1f dB below" % (off, -off, db(abs(a)) - db(abs(im))))
        check(not ev, "m1", "tone %+g Hz: no tag error / gap in %d frames %s" % (off, len(s), ev[:2]))
        check(all(x[1] == 0 and x[2] == 0 for x in s), "m1", "tone %+g Hz: kind = raw, no TX flag in any frame" % off)
        check(bool(s) and s[0][5] <= 2 + 2 * 3 and s[0][5] % 2 == 0 and len(w) % 2 == 0, "m1", "tone %+g Hz: first tagged frame on an even word (index %s; the model sends one zero frame first, 25M: + IQ_PRE = 3 queued zero frames)" % (off, s[0][5] if s else None))
    # the words are the FPGA's words: top 24 bits equal to the stimulus words, bit for bit
    w = [r for o, r, s, e, rr in res if o == TONE_K0][0]
    k0 = find_k0(w)
    check(k0 is not None, "m1", "stream frame j carries the stimulus frame k0 + j bit for bit over 300 frames (k0 = %s, frame 0 = the model's zero frame)" % k0)
    exact = k0 is not None and all(stim_words(TONE_K0, -20, k0 + j) == (w[2 * j] & 0xFFFFFF00, w[2 * j + 1] & 0xFFFFFF00) for j in range(1 + 3, 20000))   # (25M: frames 1..3 = the IQ_PRE zero frames)
    check(exact, "m1", "...and for the first 20000 frames (L = Q word, R = I word, low byte = tag only)")


# ---------------------------------------------------------------------------------------------
# group m2
# ---------------------------------------------------------------------------------------------
def m2_case(off, dbfs=-20, secs=0.8):
    r = run(iq=tone_iq(off, dbfs), cmds=[word(2)], secs=secs)
    smp, ev = m2_samples(r)
    return off, smp, ev, r


def group_m2():
    freqs = [0, 500, -500, 1000, 2000, -2000, 3000, -3000, 4000, -4000, 4500, -4500]
    res = pmap(m2_case, freqs)
    gains = []
    for off, smp, ev, r in res:
        z = tail_c(smp, 4800)
        a = cdft(z, off, 12000.0)
        e = db(abs(a)) - (-20)
        gains.append(e)
        check(len(z) == 4800 and abs(e) < 0.1, "m2", "pass band %+d Hz at -20 dBFS: gain %+.4f dB (limit +-0.1; ripple spec +-0.25)" % (off, e))
        if off:
            im = cdft(z, -off, 12000.0)
            check(db(abs(im)) - db(abs(a)) < -90, "m2", "tone %+d Hz: image %.1f dB below (limit 90)" % (off, db(abs(a)) - db(abs(im))))
    check(max(gains) - min(gains) < 0.5, "m2", "pass band +-4.5 kHz: ripple %.4f dB peak to peak (limit 0.5)" % (max(gains) - min(gains)))
    # alias rejection: tones in the stop bands (7.5 .. 16.5 kHz and 19.5 .. 24 kHz, both signs), -6 dBFS
    al = [7600, -7600, 8000, 9000, -11000, 11900, 12100, 12000, 14000, -16000, 16400, -16400, 19600, -19600, 22000, 23900, -23900, 6500]
    res = pmap(lambda f: m2_case(f, -6, 0.6), al)
    worst = 0.0
    for off, smp, ev, r in res:
        z = tail_c(smp, 3000)
        fa = ((off + 6000) % 12000) - 6000              # frequency after decimation
        if off in (7600, -7600, 6500):
            pass
        a = abs(cdft(z, fa, 12000.0))
        rej = -6 - db(a)
        if off == 6500:
            check(rej > 10, "m2", "tone +6500 Hz (transition band, aliases to -5500, outside the pass band): %.1f dB down (information)" % rej)
            continue
        worst = max(worst, -rej)
        check(rej > 70 and len(z) == 3000, "m2", "alias tone %+d Hz -> %+d Hz: rejection %.1f dB (limit 70)" % (off, fa, rej))
    # group delay and time stamp
    timestamp_check()


def timestamp_check():
    """mode 1 run: stimulus frame k0 of stream frame 0. Mode 2 run (same command time): a sample whose HDR word is in
    stream frame J describes the signal at stimulus frame J + k0 - 40 (CONTRACT_IQ.md 3.5)"""
    r1 = run(iq=tone_iq(TONE_K0, -20), cmds=[word(1)], secs=0.5)
    k0 = find_k0(r1["nets"][FMT])
    for off in (100, 3000):
        r = run(iq=tone_iq(off, -20), cmds=[word(2)], secs=0.8)
        smp, ev = Rx12().decode(r["nets"][FMT])
        sel = [x for x in smp if not (x[1] & 2)][-2000:]
        acc = 0j
        for x in sel:
            ts = ((x[6] // 2) + (k0 or 0) - 40) / FS
            acc += complex(x[3], x[4]) * complex(math.cos(-2 * math.pi * off * ts), math.sin(-2 * math.pi * off * ts))
        ph = math.atan2(acc.imag, acc.real)             # 0 when the model is exact
        dframes = ph / (2 * math.pi * off) * FS
        check(k0 is not None and abs(dframes) < 0.25, "m2", "time stamp: tone %d Hz, sample time = stream frame of its HDR + k0 - 40: residual %+.3f frames (limit 0.25; k0 = %s)" %
              (off, dframes, k0))


# ---------------------------------------------------------------------------------------------
# group m3
# ---------------------------------------------------------------------------------------------
def m3_case(off, dbfs=-20):
    r = run(iq=tone_iq(off, dbfs), cmds=[word(3)], secs=0.7)
    s, ev = Rx48().decode(r["nets"][FMT])
    return off, s, ev


def butter8(f, fc):
    return 1.0 / math.sqrt(1 + (f / fc) ** 16)


def group_m3():
    group_m3_muted()
    # default receiver of the start-up words: USB, word 20 = 300 .. 2700 Hz: window centre 1500 Hz, half width 1200 -> class 1200 Hz:
    # u = x shifted by -1500 Hz, 8th-order Butterworth, cut-off 1200
    cases = [(2000, 500), (3000, 1500), (3500, 2000), (-1000, -2500), (1500, 0), (4500, 3000)]
    res = pmap(lambda c: m3_case(c[0]), cases)
    for (off, s, ev), (_, fu) in zip(res, cases):
        z = [complex(x[3], x[4]) for x in s][-9600:]
        a = cdft(z, fu, FS)
        want = db(butter8(abs(fu), 1200.0 / 3 ** (1.0 / 16))) - 20     # (20) class by -6 dB half width 1200: fc = 1200 / 3^(1/16)
        e = db(abs(a)) - want
        check(len(s) > 20000 and abs(e) < (0.6 if want > -60 else 1.5), "m3", "tone %+d Hz -> u at %+d Hz: %.2f dB, Butterworth 8 / 1120 Hz (-6 dB at 1200) says %.2f (error %+.2f dB)" % (off, fu, db(abs(a)), want, e))
        if fu:
            im = cdft(z, -fu, FS)
            check(db(abs(a)) - db(abs(im)) > 90 or abs(fu) >= 2500, "m3", "tone %+d Hz: image %.1f dB below" % (off, db(abs(a)) - db(abs(im))))
        check(all(x[1] == 1 for x in s) and not ev, "m3", "tone %+d Hz: kind = u in every frame, no gap %s" % (off, ev[:2]))


def group_m3_muted():
    # mode 3 goes on while the receiver is muted (code 0D: the receiver's own mixer does not run; 0F = WFM is no longer
    # muted, it plays DFR_WFM, src/wfm.inc): u is computed from our own copies
    r = run(iq=tone_iq(2000, -20), cmds=[0x22000013 | 0x0D << 16 | 0x0D << 8, word(3)], secs=0.7)
    s, ev = Rx48().decode(r["nets"][FMT])
    z = [complex(x[3], x[4]) for x in s][-9600:]
    a = cdft(z, 500, FS)
    check(len(s) > 20000 and abs(db(abs(a)) + 20) < 0.6 and not ev, "m3", "receiver muted (code 0D): u still carries the +2000 Hz tone at +500 Hz, %.2f dB (%d frames)" % (db(abs(a)), len(s)))


# ---------------------------------------------------------------------------------------------
# group sync (the receiver, on captured and damaged data)
# ---------------------------------------------------------------------------------------------
def group_sync():
    r = run(iq=tone_iq(2500, -20), cmds=[word(2)], secs=0.8)
    w = r["nets"][FMT]
    smp, ev = Rx12().decode(w)
    n = len(smp)
    seqs = [x[0] for x in smp]
    check(n > 2000 and all(((b - a) & 0xFFFF) == 1 for a, b in zip(seqs, seqs[1:])) and ev == ["lock at word %d" % smp[0][6]] or
          (n > 2000 and len(ev) == 1 and ev[0].startswith("lock")), "sync", "%d groups, sequence +1 every group, one lock event" % n)
    check(all(x[5] == (0, 0, 0, 0) for x in smp), "sync", "words 4 .. 7 of every group are zero")
    check(all(x[2] == 2 for x in smp), "sync", "INFO word: mode 2, version 1 (%s)" % set((w[x[6] + 1] >> 20) & 0xF for x in smp))
    check(all((w[x[6] + 1] >> 20) & 0xF == 1 for x in smp), "sync", "INFO word version nibble = 1 in every group")
    # settling flag: only the first SETTLE groups
    fl = [(x[1] >> 1) & 1 for x in smp]
    first_clear = fl.index(0) if 0 in fl else -1
    check(first_clear == SETTLE and not any(fl[first_clear:]) and all(fl[:first_clear]), "sync", "SETTLING flag set on the first %d groups only (%d seen)" % (SETTLE, first_clear))
    # start at every word offset 0 .. 15
    ok = True
    for off in range(16):
        s2, e2 = Rx12().decode(w, start=off)
        ok &= len(s2) >= n - 3 and s2[-1][0] == smp[-1][0]
    check(ok, "sync", "the receiver locks from any of the first 16 start words and ends on the same sequence number")
    # a missing group, a missing word, a repeated group, a missing slot pair
    p = smp[100][6]
    d1 = w[:p] + w[p + 8:]
    s3, e3 = Rx12().decode(d1)
    check(any(e.startswith("lost 1 groups") for e in e3) and len(s3) == n - 1, "sync", "one group removed -> 'lost 1 groups' reported (%s)" % e3[:3])
    d2 = w[:p + 3] + w[p + 4:]
    s4, e4 = Rx12().decode(d2)
    check(any(e.startswith("lock lost") for e in e4) and sum(1 for e in e4 if e.startswith("lock at")) == 2 and s4[-1][0] == smp[-1][0],
          "sync", "one word removed -> lock lost, relocked, %d samples lost (%s)" % (n - len(s4), e4[:4]))
    d3 = w[:p + 8] + w[p:p + 8] + w[p + 8:]
    s5, e5 = Rx12().decode(d3)
    check(any(e.startswith("repeat") for e in e5) and len(s5) == n, "sync", "one group repeated -> 'repeat' reported and the sample dropped (%s)" % e5[:3])
    d4 = w[:p] + w[p + 24:]
    s6, e6 = Rx12().decode(d4)
    check(any(e.startswith("lost 3 groups") for e in e6), "sync", "three groups removed -> 'lost 3 groups' (%s)" % e6[:3])
    # mode 1: start at an R slot, lost frame
    r1 = run(iq=tone_iq(2500, -20), cmds=[word(1)], secs=0.5)
    w1 = r1["nets"][FMT]
    a, ev1 = Rx48().decode(w1, start=1)
    b, ev0 = Rx48().decode(w1, start=0)
    check(len(a) >= len(b) - 1 and not ev1 and a[-1][0] == b[-1][0], "sync", "mode 1: a receiver that starts on an R slot finds the frame alignment (%d / %d frames)" % (len(a), len(b)))
    d5 = w1[:2000] + w1[2002:]
    c, ev5 = Rx48().decode(d5)
    check(any(e.startswith("gap 1") for e in ev5), "sync", "mode 1: one frame removed -> 'gap 1' (%s)" % ev5[:2])
    # the 16-bit sequence number wraps after 65536 groups = 5.46 s: a run of 12 s must wrap twice without a gap
    rl = run(iq=tone_iq(2500, -20), cmds=[word(2)], secs=12.0)
    sl, el = Rx12().decode(rl["nets"][FMT])
    sq = [x[0] for x in sl]
    wraps = sum(1 for a_, b_ in zip(sq, sq[1:]) if b_ < a_)
    check(wraps == 2 and all(((b_ - a_) & 0xFFFF) == 1 for a_, b_ in zip(sq, sq[1:])) and len(el) == 1, "sync",
          "12 s run: %d groups, the 16-bit sequence (period 5.46 s) wrapped %d times without a gap (%s)" % (len(sl), wraps, el[:2]))


# ---------------------------------------------------------------------------------------------
# group switch
# ---------------------------------------------------------------------------------------------
def group_switch():
    # mode 0 (default): all three streams carry nothing
    r = run(iq=tone_iq(1000, -20), nets=(FMT, LAN, REC), secs=0.6)
    check(all(len(r["nets"][n]) == 0 for n in (FMT, LAN, REC)), "switch", "mode 0: no word on DCX_FMT / DCX_LAN / DCX_REC (%s)" %
          [len(r["nets"][n]) for n in (FMT, LAN, REC)])
    r = run(iq=tone_iq(1000, -20), cmds=[word(0)], nets=(FMT, LAN, REC), secs=0.6)
    check(all(len(r["nets"][n]) == 0 for n in (FMT, LAN, REC)), "switch", "explicit mode 0 word: still nothing")
    # stream choice
    for xx, net in ((0, FMT), (1, LAN), (2, REC)):
        r = run(iq=tone_iq(1000, -20), cmds=[word(2, xx)], nets=(FMT, LAN, REC), secs=0.6)
        smp, ev = Rx12().decode(r["nets"][net])
        others = [len(r["nets"][n]) for n in (FMT, LAN, REC) if n != net]
        check(len(smp) > 1000 and others == [0, 0], "switch", "mode 2 on stream %d (net %d): %d groups, the other two nets empty" % (xx, net, len(smp)))
    # run-time sequence: 1 -> 2 -> 3 -> 0 -> 2 (words of 150 ms each), on DCX_FMT
    t0 = 300
    tc = ",".join("%d:%08x" % (t0 + 150 * i, word(m)) for i, m in enumerate([1, 2, 3, 0, 2]))
    r = run(iq=tone_iq(2000, -20), cmds=[], tcmd=tc, secs=1.2)
    w = r["nets"][FMT]
    # segments: the receiver keeps no state across modes, so cut by format: mode 1 / 3 frames have tags, mode 2 has headers
    # sizes: each segment has about 150 ms = 7200 frames (mode 0 segment: nothing)
    n_words = len(w)
    expect = (150 * 48 * 2) * 4 + 0                  # 4 segments on (1, 2, 3 and the last 2: shorter, to the end)
    check(n_words > 0, "switch", "run-time sequence 1 -> 2 -> 3 -> 0 -> 2: %d words captured" % n_words)
    # decode the first segment as mode 1 (frames), find its end by the first tag error, then the mode 2 group stream, etc.
    r48, r12 = Rx48(), Rx12()
    seg1, ev1 = r48.decode(w, once=True)
    n1 = len(seg1)
    check(6800 < n1 < 7400 and all(x[1] == 0 for x in seg1), "switch", "segment 1 (mode 1): %d frames in 150 ms (7200 expected), kind raw" % n1)
    seg2, ev2 = r12.decode(w, start=r48.end, once=True)
    n2 = len(seg2)
    check(1750 < n2 < 1850 and all(x[2] == 2 for x in seg2), "switch", "segment 2 (mode 2): %d groups in 150 ms (1800 expected)" % n2)
    seg3, ev3 = r48.decode(w, start=r12.end, once=True)
    n3 = len(seg3)
    check(6800 < n3 < 7400 and all(x[1] == 1 for x in seg3), "switch", "segment 3 (mode 3): %d frames in 150 ms (7200 expected), kind u" % n3)
    seg5, ev5 = r12.decode(w, start=r48.end)
    check(3400 < len(seg5) < 3700 and seg5[0][0] == 0 and (seg5[0][1] & 2), "switch", "segment 5 (mode 2 again after mode 0): %d groups in 300 ms (3600 expected), sequence restarts at 0, SETTLING set" % len(seg5))
    total = r48.end - 0
    gap = seg5[0][6] - r48.end if seg5 else -1
    check(0 <= gap <= 8 and abs(n_words - (seg5[0][6] + 8 * len(seg5))) < 16, "switch",
          "the segments follow each other with no words in the mode 0 stretch (150 ms = 14400 words): gap %d words, %d words in all" % (gap, n_words))
    z2 = [complex(x[3], x[4]) for x in seg2 if not (x[1] & 2)]
    # stream switch at run time: 2 on FMT, then 2 on REC: the first stream stops
    tc = "300:%08x,500:%08x" % (word(2, 0), word(2, 2))
    r = run(iq=tone_iq(1000, -20), tcmd=tc, nets=(FMT, LAN, REC), secs=0.8)
    a, _ = Rx12().decode(r["nets"][FMT])
    b, _ = Rx12().decode(r["nets"][REC])
    check(1500 < len(a) < 2700 and len(b) > 1000 and not r["nets"][LAN], "switch", "stream change FMT -> REC at run time: %d groups on FMT, %d on REC, LAN empty" % (len(a), len(b)))
    # tone survives the mode changes with the right frequency in each segment
    a2 = cdft(z2[-1000:], 2000, 12000.0)
    check(abs(db(abs(a2)) + 20) < 0.1, "switch", "segment 2: +2 kHz tone at %.3f dB (want -20)" % db(abs(a2)))


# ---------------------------------------------------------------------------------------------
# group speaker
# ---------------------------------------------------------------------------------------------
def group_speaker():
    iq = "t:1700:-50;n:-60"
    b0 = run(iq=iq, cmds=[word(0)], nets=(5,), secs=0.8)
    base = b0["nets"][5]
    def one(c):
        r = run(iq=iq, cmds=[word(c[0], c[1])], nets=(5, FMT, LAN, REC), secs=0.8)
        return c, r
    cases = [(1, 0), (2, 0), (3, 0), (2, 1), (2, 2)]
    for c, r in pmap(one, cases):
        sp = r["nets"][5]
        on = sum(len(r["nets"][n]) for n in (FMT, LAN, REC))
        sm = [x for x in r["replies"] if x >> 28 in (1, 9)]
        sm0 = [x for x in b0["replies"] if x >> 28 in (1, 9)]
        # (15) polled main loop: a reply block is built at the poll after the CPU's word, which an IQ stream's frame work can shift
        # by one pass; while the meter still settles (first 300 words) that may give the neighbouring 10 ms value: at most 2 such
        # words, level field within 16 steps
        dif = [(i, a, b) for i, (a, b) in enumerate(zip(sm, sm0)) if a != b]
        ok = len(sm) == len(sm0) and len(dif) <= 2 and all(i < 300 and abs(((a >> 16) & 0x3FF) - ((b >> 16) & 0x3FF)) <= 16 for i, a, b in dif)
        check(ok and len(sm) > 10, "speaker", "mode %d stream %d: the S-meter replies to the CPU are identical (%d words; %d settling-time "
              "neighbours %s)" % (c[0], c[1], len(sm), len(dif), " ".join("%d:%08x/%08x" % d for d in dif[:2])))
        check(len(sp) == len(base) and sp == base and on > 1000, "speaker", "mode %d stream %d: speaker net 5 identical (%d words, %d differ) with %d words on the CPU streams" %
              (c[0], c[1], len(sp), sum(1 for a, b in zip(sp, base) if a != b), on))
    check(max(abs(s32(x)) for x in base) > 10 ** 6, "speaker", "the compared speaker audio is not silence (peak %.3f of full scale)" % (max(abs(s32(x)) for x in base) / 2 ** 31))


# ---------------------------------------------------------------------------------------------
# group budget
# ---------------------------------------------------------------------------------------------
def group_budget():
    iq = "t:1700:-50"
    per = {}
    for m in (0, 1, 2, 3):
        cmds = [word(m)]
        a = run(iq=iq, cmds=cmds, secs=0.4)
        b = run(iq=iq, cmds=cmds, secs=0.8)
        per[m] = (b["insns"] - a["insns"]) / max(b["frames"] - a["frames"], 1)
    for m in (1, 2, 3):
        check(per[m] <= BUDGET_MAX, "budget", "mode %d: %.1f instructions per frame in total, %+.1f against mode 0 (limit %d; frame = 5120 cycles)" %
              (m, per[m], per[m] - per[0], BUDGET_MAX))
    check(per[0] <= BUDGET_MAX, "budget", "mode 0: %.1f instructions per frame (the idle hook included)" % per[0])
    print("INFO instructions per frame: mode 0 %.1f, mode 1 %.1f, mode 2 %.1f, mode 3 %.1f = %.1f %% / %.1f %% / %.1f %% / %.1f %% of 5120" %
          (per[0], per[1], per[2], per[3], per[0] / 51.2, per[1] / 51.2, per[2] / 51.2, per[3] / 51.2))


GROUPS = {"link": group_link, "m1": group_m1, "m2": group_m2, "m3": group_m3, "sync": group_sync,
          "switch": group_switch, "speaker": group_speaker, "budget": group_budget}


def main():
    global RUNNER, IMAGE, VERBOSE
    ap = argparse.ArgumentParser()
    ap.add_argument("--group", required=True, choices=list(GROUPS) + ["all"])
    ap.add_argument("--image")
    ap.add_argument("--run")
    ap.add_argument("-v", action="store_true")
    a = ap.parse_args()
    if a.image:
        IMAGE = a.image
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
