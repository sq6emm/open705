#!/usr/bin/env python3
"""Receive-side checks of an IF-DSP program in the standalone runner (no QEMU, no radio).

    rxcheck.py --group GROUP [--image IMG] [--run RUNNER] [-v]       (run in rza1h-dev, see check.sh)

Method (as tools/sharc/examples/demod_check.py, extended): sharc_run_iq boots IMG (HLE), its model of
the main CPU's link sends firmware-main's command words (--cmds appended to the built-in 14.1 MHz USB
start-up sequence), a synthetic receive IF (--iq: tones, AM, FM) goes into DFR_RXIF, the speaker net
DAX_DET1 L is recorded (--txdump 5) and the class-1 status replies are read from the CPU log. Every
case is one run of 0.5 s model time; the last 0.2 s are analysed (Hann-windowed single-bin DFT).

Groups (one summary line each in check.sh):
  modes    every mode / filter code firmware-main can send (main/diag/m_ifdsp.c table MD, line 56-67, and
           build() line 158; main/diag/M_IFDSP.md section 4, word 22 and 20/21) selects the right demodulator
  demod    AM and FM: tone frequency, level law, distortion, independence of the carrier level
  gate     word 01: AF gate bit 11 and receiver hold bit 0 (audio, S-meter and noise reply)
  levels   words 50 / 51 / 52 / 44 (AF level law, beep and side-tone bytes), 23 (RF gain), 27 (RX total gain)
  filters  pass band from words 20 / 21: pass band, -3 dB edge and stop band against swept tones
  smeter   class-1 reply: 10-bit level against input level, word 27, hold; no reply class other than 1 / F
  budget   instructions per 48 kHz frame (limit in BUDGET_MAX)
Exit 1 when a check fails."""
import argparse
import math
import os
import re
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
TREE = os.path.dirname(HERE)                       # dsp/
OUT = os.path.join(os.path.dirname(TREE), "out", "ifdsp")
FS = 48000.0
NRUN = int(245.76e6 * 0.5)
BUDGET_MAX = 1100                                  # instructions per frame; the core has 5120 cycles per frame (21: 1000 -> 1100 = 21 %: polled link, USB AF, speaker queue, panorama hooks)
VERBOSE = False
RUNNER = os.path.join(OUT, "sharc_run_iq")
IMAGE = os.path.join(OUT, "rx", "dsp_rx_ic553.bin")
COUNT = {"pass": 0, "fail": 0}


# ---------------------------------------------------------------------------------------------
# firmware-main's words (copied from main/diag/m_ifdsp.c, the lines are cited)
# ---------------------------------------------------------------------------------------------
def w22(code):                                     # build(), line 169: 0x22000013 | code << 16 | code << 8
    return 0x22000013 | code << 16 | code << 8


def w20(lo, hi, soft, nrm):                        # w_filter(), line 131 (edges)
    return 0x20000000 | soft << 23 | nrm << 22 | (((lo + 8000) // 25) & 0x1FF) << 9 | ((hi // 25) & 0x1FF)


def w21n(centre, width, soft, nrm):                # w_filter(), line 135 (narrow)
    return 0x21000000 | ((centre // 5) & 0x1FFF) << 11 | soft << 10 | nrm << 9 | ((width // 50) & 0x3F)


def w21fm(width):                                  # w_filter(), line 137 (FM)
    return 0x21000000 | (((width - 500) // 500 + 10) & 0x3F)


def w11(hz):                                       # build(), line 163: BFO, 13 bit signed
    return 0x11000000 | (hz & 0x1FFF)


def af_chan(af):                                   # af_chan(), line 112: beep / side-tone bytes against AF
    x = (96, 128, 160, 192, 224, 255)
    y = (0x80, 0x65, 0x41, 0x2F, 0x2B, 0x28)
    if af <= x[0]:
        return y[0]
    for i in range(1, 6):
        if af <= x[i]:
            return y[i - 1] + int((y[i] - y[i - 1]) * (af - x[i - 1]) / (x[i] - x[i - 1]))
    return y[5]


def w50(af, ch=None):                              # build(), line 181
    ch = af_chan(af) if ch is None else ch
    return 0x50000000 | ch << 16 | ch << 8 | af


GATE_OPEN, GATE_CLOSED, HOLD_OPEN, HOLD_CLOSED = 0x01841E50, 0x01841650, 0x01841E51, 0x01841651   # gate_word(), M_IFDSP 4 word 01

# mode table of m_ifdsp.c lines 56-67: (name, code, normal side, filters FIL1..3 as (form, a, b), pitch / mark BFO)
SSB_F = ((1, 0, 3000), (1, 300, 2700), (1, 600, 2400))
CW_F = ((1, 300, 1500), (2, 600, 500), (2, 600, 250))
RTTY_F = ((1, 1000, 3400), (2, 2210, 500), (2, 2210, 250))
AM_F = ((1, -4500, 4500), (1, -3000, 3000), (1, -1500, 1500))
FM_F = ((3, 15000, 0), (3, 10000, 0), (3, 7000, 0))
MODES = [  # name, code (FIL1), cls, normal, soft, filters, bfo
    ("LSB", 0x01, "lsb", 1, 1, SSB_F, 0), ("USB", 0x00, "usb", 0, 1, SSB_F, 0),
    ("CW", 0x02, "cw", 1, 0, CW_F, 600), ("CW-R", 0x03, "cwr", 0, 0, CW_F, -600),
    ("RTTY", 0x04, "lsb", 1, 0, RTTY_F, 2125), ("RTTY-R", 0x05, "usb", 0, 0, RTTY_F, -(2125 + 170)),
    ("AM", 0x0A, "am", 0, 0, AM_F, 0), ("FM", 0x0C, "fm", 0, 0, FM_F, 0),
    ("WFM", 0x0F, "mute", 0, 0, ((0, 0, 0),) * 3, 0), ("DV", 0x10, "fm", 0, 0, FM_F, 0),
]


def mode_words(name, fil):
    """the words firmware-main sends for a mode and filter (build(): 22, 20 / 21, 11)"""
    m = next(x for x in MODES if x[0] == name)
    _, code, cls, nrm, soft, flt, bfo = m
    if name == "FM" and fil != 1:
        code = 0x0B                                 # build(), line 158
    words = [w11(bfo)] if cls in ("cw", "cwr", "lsb", "usb") else []
    form, a, b = flt[fil - 1]
    if form == 1:
        words.append(w20(a, b, soft, nrm))
    elif form == 2:
        words.append(w21n(a, b, 0, nrm))
    elif form == 3:
        words.append(w21fm(a))
    words.append(w22(code))
    return words


def window(name, fil):
    """audio centre c and half width h in Hz of the filter firmware-main asks for"""
    m = next(x for x in MODES if x[0] == name)
    form, a, b = m[5][fil - 1]
    if form == 1:
        return (a + b) / 2.0, (b - a) / 2.0
    if form == 2:
        return float(a), b / 2.0
    return 0.0, a / 2.0 if form == 3 else 0.0


# ---------------------------------------------------------------------------------------------
# running and measuring
# ---------------------------------------------------------------------------------------------
def run(iq, words, secs=0.5, prof=False, extra=()):
    """-> (audio L as floats, class-1 / other reply words, insns, tx frames). One run of the runner."""
    fd, dump = tempfile.mkstemp(prefix="rx_", suffix=".raw")
    os.close(fd)
    args = [RUNNER, "--image", IMAGE, "--cpu", "--cmds", ",".join("%08x" % w for w in words),
            "--txdump", "5:" + dump, "-n", str(int(245.76e6 * secs)), "-q"]
    if iq:
        args += ["--iq", iq]
    args += list(extra)
    r = subprocess.run(args, capture_output=True, text=True)
    d = open(dump, "rb").read()
    os.unlink(dump)
    n = len(d) // 4
    import struct
    w = struct.unpack("<%di" % n, d[:n * 4])
    x = [v / 2.0 ** 31 for v in w[0::2]]
    replies = [int(m.group(1), 16) for m in re.finditer(r"hsk0=1 mosi ffffffff miso ([0-9a-f]{8})", r.stdout)]
    insns = int(re.search(r"INSNS=(\d+)", r.stdout).group(1)) if "INSNS=" in r.stdout else 0
    m = re.search(r"^  00462 r\d+\s+w(\d+)", r.stdout, re.M)
    frames = int(m.group(1)) // 2 if m else 0
    return x, replies, insns, frames


def run_t(iq, words, tcmd, secs=0.5, dw=None):
    """like run(), with timed words tcmd = [(model ms, word)] (--tcmd, after every start-up word). -> (audio, replies, t_frame,
    dws) where t_frame(ms) = index of the audio frame at model time ms (the frame clock starts at the first receive word)
    and dws = {address: value} of the --dw words at the end"""
    fd, dump = tempfile.mkstemp(prefix="rx_", suffix=".raw")
    os.close(fd)
    args = [RUNNER, "--image", IMAGE, "--cpu", "--txdump", "5:" + dump, "-n", str(int(245.76e6 * secs)), "-q"]
    if words:
        args += ["--cmds", ",".join("%08x" % w for w in words)]
    if tcmd:
        args += ["--tcmd", ",".join("%g:%08x" % t for t in tcmd)]
    if iq:
        args += ["--iq", iq]
    if dw:
        args += ["--dw", ",".join("%x:1" % a for a in dw)]
    r = subprocess.run(args, capture_output=True, text=True)
    d = open(dump, "rb").read()
    os.unlink(dump)
    import struct
    n = len(d) // 4
    x = [v / 2.0 ** 31 for v in struct.unpack("<%di" % n, d[:n * 4])[0::2]]
    replies = [int(m.group(1), 16) for m in re.finditer(r"hsk0=1 mosi ffffffff miso ([0-9a-f]{8})", r.stdout)]
    c_end = int(245.76e6 * secs)                       # the run stops after -n cycles: the last frame is the end of the run, 5120 cycles per frame
    m = re.search(r"^CYCLES=(\d+)", r.stdout, re.M)   # the runner's real end (time base): a start-up in PLL bypass (pll_init, slow
    if m:                                              # CCLK, the core held) ends the run later than -n alone says (2026-12-08 night)
        c_end = int(m.group(1))
    dws = {int(m.group(1), 16): int(m.group(2), 16) for m in re.finditer(r"^DW ([0-9a-f]+): ([0-9a-f]{8})", r.stdout, re.M)}
    return x, replies, (lambda ms: int(len(x) - (c_end - ms * 245760.0) / 5120.0)), dws


def envelope(x, i0, i1, w=48):
    """max |x| per window of w frames over x[i0:i1] -> list of (frame index, level)"""
    return [(i + w // 2, max(abs(v) for v in x[i:i + w])) for i in range(i0, i1, 6)]


def first_above(env, level):
    return next((i for i, v in env if v >= level), None)


def tail(x, n=9600):
    return x[-n:]


def amp(x, hz):
    """amplitude (peak) of the sinusoid at hz, Hann-windowed single-bin DFT"""
    n = len(x)
    w = 2 * math.pi * hz / FS
    cr, ci = math.cos(w), -math.sin(w)
    zr, zi = 1.0, 0.0
    sr = si = sw = 0.0
    k = 2 * math.pi / n
    for i, v in enumerate(x):
        h = 0.5 - 0.5 * math.cos(k * i)
        sr += v * h * zr
        si += v * h * zi
        sw += h
        zr, zi = zr * cr - zi * ci, zr * ci + zi * cr
    return 2 * math.hypot(sr, si) / sw


def rms(x):
    return math.sqrt(sum(v * v for v in x) / max(len(x), 1))


def db(v):
    return 20 * math.log10(max(v, 1e-12))


TEST_AF = 128                                      # AF byte of the level / demodulator tests: 0.7285 x A, below ICOM's limiter
OUT_SCALE = 0.99                                   # the output conversion x 0.99 x 2^31 [I 125973..1259ea]
W02_ROUTE1, W02_ROUTE0 = 0x020001A4, 0x020000A4    # word 02 bits 9..8 = 1 (speaker amplifier, the stock set-up) / 0
RD = 0xB2300                                       # the state block of dsp_rx.asm (.equ RD); words read with --dw at the end of a run
RXON, LK_CL0 = RD + 37, 0xB210A                    # receiver-on flag (word 00 bit 22); LK + 10 = class-0 status word (board.inc)


def law_b(v):
    """ICOM's level law B of word 50 byte 0 [I 12fd3f]: 0 for v <= 1, 0.03 x + 1.8 x^3 up to 187, then linear"""
    if v <= 1:
        return 0.0
    if v <= 187:
        x = v / 255.0
        return 0.03 * x + 1.8 * x ** 3
    return 0.7319 + (v - 187) * 5.0 / 255.0


def mixgain(af, route=1):
    """gain of ICOM's speaker mixer for a signal of amplitude 1 in front of it: fixed factor x law B x 0.99 [I 12922c, 129291..12929f]"""
    return (3.0 if route == 1 else 4.11) * law_b(af) * OUT_SCALE


def limit(route=1):
    return (0.7026 if route == 1 else 0.9615) * OUT_SCALE          # [I 129078..129086]; the second limit +-0.999 is never reached


def a_in():
    """amplitude of a steady -40 dBFS USB tone in front of the mixer (measured through the mixer at TEST_AF, route 1);
    ICOM's contract is 0.50 peak [I 127cdb]; the program of before the AGC change of package rxb delivers 0.30"""
    x = tail(run(tones((1000, -40)), mode_words("USB", 2) + [w50(TEST_AF), GATE_OPEN])[0])
    return amp(x, 1000) / mixgain(TEST_AF)


def thd(x, hz):
    """share of the power that is not at hz (distortion + noise), 0..1"""
    r = rms(x)
    if r < 1e-9:
        return 1.0
    a = amp(x, hz)
    return max(0.0, 1.0 - (a * a / 2) / (r * r))


def field(replies, n=8):
    """10-bit level of the last n class-1 / class-9 replies (mean), noise byte of the last noise word"""
    c1 = [r for r in replies if (r >> 28) in (1, 9)]
    if not c1:
        return None
    last = c1[-n:]
    return sum((r >> 16) & 0x3FF for r in last) / len(last)


def check(ok, name, detail):
    COUNT["pass" if ok else "fail"] += 1
    print("%s %s: %s" % ("PASS" if ok else "FAIL", name, detail))
    sys.stdout.flush()
    return ok


def pmap(fn, items):
    with ThreadPoolExecutor(max_workers=max(1, min(8, os.cpu_count() or 1))) as ex:
        return list(ex.map(fn, items))


# ---------------------------------------------------------------------------------------------
# stimuli
# ---------------------------------------------------------------------------------------------
def tones(*tl):
    return ";".join("t:%g:%g" % t for t in tl)


def am_iq(db_, fm, m, off=0):
    return "am:%g:%g:%g:%g" % (db_, fm, m, off)


def fm_iq(db_, fm, dev, off=0):
    return "fm:%g:%g:%g:%g" % (db_, fm, dev, off)


# ---------------------------------------------------------------------------------------------
# group modes
# ---------------------------------------------------------------------------------------------
def classify(name, fil, cls):
    """one mode / filter: the words of firmware-main, the stimuli of its class, the verdict"""
    words = mode_words(name, fil) + [w50(TEST_AF), GATE_OPEN]
    c, h = window(name, fil)
    res = []
    if cls in ("usb", "lsb"):
        # a tone at +c (passes in USB), a tone at -(c - 0.4 h) (passes in LSB): audio c and c - 0.4 h
        f2 = c - 0.4 * h
        x, rep, _, _ = run(tones((c, -40), (-f2, -40)), words)
        x = tail(x)
        a1, a2 = db(amp(x, c)), db(amp(x, f2))
        want, other = (a1, a2) if cls == "usb" else (a2, a1)
        ok = want - other >= 25 and want >= -30
        res.append((ok, "%s FIL%d (code %02X) sideband %s: wanted tone %.1f dBFS, other %.1f dBFS (>= 25 dB apart)" % (
            name, fil, w22_code(words), cls.upper(), want, other)))
    elif cls in ("cw", "cwr"):
        p = 600
        d = 0.4 * h
        x, rep, _, _ = run(tones((d, -40)), words)
        x = tail(x)
        f_cw, f_cwr = p + d, p - d
        want, other = (f_cw, f_cwr) if cls == "cw" else (f_cwr, f_cw)
        aw, ao = db(amp(x, want)), db(amp(x, other))
        ok = aw - ao >= 25 and aw >= -30
        res.append((ok, "%s FIL%d (code %02X): tone at %+.0f Hz -> %.0f Hz %.1f dBFS, mirror %.0f Hz %.1f dBFS" % (
            name, fil, w22_code(words), d, want, aw, other, ao)))
    elif cls in ("am", "fm", "mute"):
        fmod = 500
        xa, rep, _, _ = run(am_iq(-40, fmod, 0.5), words)
        xf, _, _, _ = run(fm_iq(-40, fmod, 400), words)
        xa, xf = tail(xa), tail(xf)
        la, lf = db(amp(xa, fmod)), db(amp(xf, fmod))
        ra, rf = db(rms(xa)), db(rms(xf))
        if cls == "am":
            ok = la >= -30 and lf <= la - 20
        elif cls == "fm":
            ok = lf >= -40 and la <= lf - 20
        else:
            ok = ra <= -80 and rf <= -80
        res.append((ok, "%s FIL%d (code %02X) %s: AM stimulus %.1f dBFS, FM stimulus %.1f dBFS at %d Hz (rms %.1f / %.1f)" % (
            name, fil, w22_code(words), cls.upper(), la, lf, fmod, ra, rf)))
    res.append(class_check(rep, w22_code(words), "%s FIL%d" % (name, fil)))
    return res


def mode_class(code):
    """bits 27..26 of the class-1 word for an RX mode code [I table of ICOM_FINDINGS 1: 126683.. 12694e, 126593]: 00 SSB / CW,
    01 RTTY, 10 AM / FM / DV, 11 WFM; the USB set-up (06..09, 0D, 0E, >= 19) is 00"""
    if code in (4, 5):
        return 1
    if code in (0x0A, 0x0B, 0x0C, 0x10) or 0x11 <= code <= 0x18:
        return 2
    return 3 if code == 0x0F else 0


def class_check(rep, code, what):
    """the last class-1 / class-9 reply of a run carries the mode class of word 22 in bits 27..26 in every mode"""
    c1 = [r for r in rep if (r >> 28) in (1, 9)]
    got = (c1[-1] >> 26) & 3 if c1 else -1
    return (got == mode_class(code), "%s (code %02X): status word bits 27..26 = %d (want %d)" % (what, code, got, mode_class(code)))


def code_job(code):
    """RX codes that firmware-main never sends: ICOM's table. USB set-up: a tone above the dial passes, one below is rejected
    (and not muted); 11..13 AM class, 14..18 FM class, 0F muted (package wfm)"""
    words = [w22(code), w50(TEST_AF), GATE_OPEN]
    cls = mode_class(code)
    xp, rep, _, _ = run(tones((1000, -40), (-700, -40)), words)       # (the AGC lifts a lone rejected tone: both at once)
    xa = tail(run(am_iq(-40, 500, 0.5), words)[0])
    xf = tail(run(fm_iq(-40, 500, 400), words)[0])
    xp = tail(xp)
    out = []
    if code == 0x0F:
        out.append((db(rms(xa)) <= -80 and db(rms(xf)) <= -80, "code %02X (WFM): muted (%.1f / %.1f dBFS rms)" % (code, db(rms(xa)), db(rms(xf)))))
    elif cls == 2 and code in (0x11, 0x12, 0x13):
        la, lf = db(amp(xa, 500)), db(amp(xf, 500))
        out.append((la >= -30 and lf <= la - 20, "code %02X: AM class: AM stimulus %.1f dBFS, FM stimulus %.1f dBFS" % (code, la, lf)))
    elif cls == 2:
        la, lf = db(amp(xa, 500)), db(amp(xf, 500))
        out.append((lf >= -40 and la <= lf - 20, "code %02X: FM class: FM stimulus %.1f dBFS, AM stimulus %.1f dBFS" % (code, lf, la)))
    else:
        lp, ln = db(amp(xp, 1000)), db(amp(xp, 700))
        out.append((lp >= -30 and ln <= lp - 25, "code %02X: USB set-up (not muted, not FM): tone +1000 Hz -> %.1f dBFS at 1000 Hz, tone -700 Hz -> %.1f dBFS at 700 Hz" % (code, lp, ln)))
    out.append(class_check(rep, code, "code %02X" % code))
    return out


def w22_code(words):
    for w in words:
        if w >> 24 == 0x22:
            return (w >> 8) & 0xFF
    return -1


def group_modes():
    jobs = []
    for name, code, cls, nrm, soft, flt, bfo in MODES:
        for fil in (1, 2, 3):
            if name == "WFM" and fil > 1:
                continue
            jobs.append((name, fil, cls))
    # codes firmware-main never sends: ICOM's receive set-ups [I 126593, 1269b3, 126abe]: 06..09, 0D, 0E, >= 19 = the USB set-up
    # (0D is NOT FM on receive), 11..13 AM class, 14..18 FM class
    for code in (0x06, 0x07, 0x08, 0x09, 0x0D, 0x0E, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x7F, 0xFF):
        jobs.append(("code%02X" % code, code, "unmapped"))

    def one(j):
        name, fil, cls = j
        if cls == "unmapped":
            return code_job(fil)
        return classify(name, fil, cls)

    for res in pmap(one, jobs):
        for ok, text in res:
            check(ok, "modes", text)


# ---------------------------------------------------------------------------------------------
# group demod (AM / FM)
# ---------------------------------------------------------------------------------------------
def group_demod():
    am_words = mode_words("AM", 1) + [w50(TEST_AF), GATE_OPEN]
    fm_words = mode_words("FM", 1) + [w50(TEST_AF), GATE_OPEN]
    cases = {
        "am50": (am_iq(-40, 1000, 0.5), am_words), "am25": (am_iq(-40, 1000, 0.25), am_words),
        "am50_lo": (am_iq(-70, 1000, 0.5), am_words), "am50_off": (am_iq(-40, 1000, 0.5, 500), am_words),
        "fm5": (fm_iq(-40, 1000, 5000), fm_words), "fm25": (fm_iq(-40, 1000, 2500), fm_words),
        "fm5_lo": (fm_iq(-80, 1000, 5000), fm_words), "fm5_off": (fm_iq(-40, 1000, 5000, 500), fm_words),
    }
    keys = list(cases)
    xs = dict(zip(keys, pmap(lambda k: tail(run(*cases[k])[0]), keys)))
    a = {k: amp(xs[k], 1000) for k in keys}
    # the audio in front of ICOM's speaker mixer is 0.50 for a full-scale modulation / 5 kHz deviation [G: ICOM's AM / FM levels were
    # not read; 0.50 = ICOM's AGC output level for SSB, 0.53 x 0.9448, I 127cdb]; the speaker shows it x mixer gain at TEST_AF
    gm = mixgain(TEST_AF)
    nominal = 0.50 * gm
    check(abs(db(a["am50"]) - db(0.5 * nominal)) <= 1.5, "demod", "AM m=0.5, 1 kHz: %.3f amplitude (want %.3f +- 1.5 dB: 0.5 x 0.50 x mixer gain %.3f)" % (a["am50"], 0.5 * nominal, gm))
    check(abs(db(a["am25"]) - db(a["am50"]) + 6.02) <= 1.0, "demod", "AM m=0.25 is %.1f dB below m=0.5 (want 6.0 +- 1)" % (db(a["am50"]) - db(a["am25"])))
    check(abs(db(a["am50_lo"]) - db(a["am50"])) <= 1.5, "demod", "AM carrier -70 dBFS vs -40: %.1f dB apart (want <= 1.5: ICOM's AGC level rises 0.5 -> 0.63 over 100 dB)" % (db(a["am50_lo"]) - db(a["am50"])))
    check(abs(db(a["am50_off"]) - db(a["am50"])) <= 1.0, "demod", "AM carrier 500 Hz off tune: %.1f dB apart (want <= 1)" % (db(a["am50_off"]) - db(a["am50"])))
    for k in ("am50", "am25", "am50_off"):
        t = thd(xs[k], 1000)
        check(t <= 0.03, "demod", "AM %s distortion + noise %.1f %% (want <= 3 %%)" % (k, 100 * t))
    fm_nom = nominal                                # FM is not AGC'd: 5 kHz deviation = 0.30 into rxf_fm (noise detector scale) x 5 / 3 = 0.50 at the mixer [G] (dsp_rx.asm s_fm)
    check(abs(db(a["fm5"]) - db(fm_nom)) <= 1.5, "demod", "FM dev 5 kHz, 1 kHz: %.3f amplitude (want %.3f +- 1.5 dB)" % (a["fm5"], fm_nom))
    check(abs(db(a["fm5"]) - db(a["fm25"]) - 6.02) <= 1.0, "demod", "FM dev 2.5 kHz is %.1f dB below 5 kHz (want 6.0 +- 1)" % (db(a["fm5"]) - db(a["fm25"])))
    check(abs(db(a["fm5_lo"]) - db(a["fm5"])) <= 1.0, "demod", "FM carrier -80 dBFS vs -40: %.1f dB apart (want <= 1)" % (db(a["fm5_lo"]) - db(a["fm5"])))
    check(abs(db(a["fm5_off"]) - db(a["fm5"])) <= 1.0, "demod", "FM carrier 500 Hz off tune: %.1f dB apart (want <= 1)" % (db(a["fm5_off"]) - db(a["fm5"])))
    for k in ("fm5", "fm25", "fm5_off"):
        t = thd(xs[k], 1000)
        check(t <= 0.03, "demod", "FM %s distortion + noise %.1f %% (want <= 3 %%)" % (k, 100 * t))
    # SSB / CW still work through the generalised path (the cases of demod_check.py, with firmware-main's words)
    for name, fil, d, want in (("USB", 2, 1000, 1000), ("USB", 2, 1700, 1700), ("LSB", 2, -1200, 1200), ("LSB", 2, -500, 500),
                               ("CW", 1, 0, 600), ("CW", 1, 200, 800), ("CW-R", 1, 0, 600), ("CW-R", 1, 200, 400)):
        x = tail(run(tones((d, -40)), mode_words(name, fil) + [w50(TEST_AF), GATE_OPEN])[0])
        a1 = amp(x, want)
        check(abs(db(a1) - db(rms(x) * math.sqrt(2))) <= 0.5 and 0.2 <= a1 / gm <= 0.6, "demod",
              "%s FIL%d tone %+d Hz -> %d Hz, amplitude %.3f = %.2f x mixer gain (%.0f %% of the power)" % (name, fil, d, want, a1, a1 / gm, 100 * (a1 * a1 / 2) / max(rms(x) ** 2, 1e-30)))
    # item 5: the low 8 bits of every FPGA input word are side channels [I 1257ab..12580f]: a toggling low byte of 2^-24 on the
    # I and Q words (y:HZ) must not reach the audio (with the full AGC gain it would be audible at about -60 dBFS)
    words = mode_words("USB", 2) + [w50(TEST_AF), GATE_OPEN]
    xs_ = tail(run(tones((-3000, -100)) + ";y:1000", words)[0])
    xr_ = tail(run(tones((-3000, -100)), words)[0])
    check(db(rms(xs_)) <= db(rms(xr_)) + 3 and db(amp(xs_, 1000)) <= -90, "demod",
          "side-channel low byte toggling at 1 kHz (no signal): audio %.1f dBFS rms, 1 kHz line %.1f dBFS (reference without it %.1f rms; want 1 kHz <= -90)" % (db(rms(xs_)), db(amp(xs_, 1000)), db(rms(xr_))))


# ---------------------------------------------------------------------------------------------
# group gate (word 01)
# ---------------------------------------------------------------------------------------------
def group_gate():
    base = mode_words("USB", 2) + [w50(TEST_AF)]
    iq = tones((1000, -40))
    cases = [("open (01841E50)", [GATE_OPEN], "audio"), ("closed (01841650)", [GATE_CLOSED], "silent"),
             ("hold, gate open (01841E51)", [HOLD_OPEN], "held"), ("hold, gate closed (01841651)", [HOLD_CLOSED], "held"),
             ("hold then release (..51, ..50)", [HOLD_OPEN, GATE_OPEN], "audio"),
             ("gate closed then open", [GATE_CLOSED, GATE_OPEN], "audio"), ("open then closed", [GATE_OPEN, GATE_CLOSED], "silent"),
             ("stock set-up word 01001201 (hold bit 0 set)", [0x01001201], "held"),
             ("stock set-up word 01000201 (hold bit 0 set)", [0x01000201], "held"),
             ("default word 01000200 (gate closed, no hold)", [0x01000200], "silent")]

    def one(c):
        x, rep, _, _ = run(iq, base + c[1])
        return tail(x), field(rep)
    for (name, words, want), (x, f) in zip(cases, pmap(one, cases)):
        lv = db(rms(x))
        if want == "audio":
            ok = lv >= -25 and f is not None and f > 100
            txt = "audio %.1f dBFS rms (>= -25), S-meter field %.0f (> 100)" % (lv, f or -1)
        elif want == "silent":
            ok = lv <= -90 and f is not None and f > 100
            txt = "audio %.1f dBFS rms (<= -90), S-meter field %.0f (> 100: the meter keeps measuring)" % (lv, f or -1)
        else:
            ok = lv <= -90 and f == 0
            txt = "audio %.1f dBFS rms (<= -90), S-meter field %.0f (want 0)" % (lv, f if f is not None else -1)
        check(ok, "gate", "%s: %s" % (name, txt))
    # hold: noise byte 0 in FM (class-1 noise word, bits 27..26 = 2, byte 0 = noise)
    fmw = mode_words("FM", 1) + [w50(TEST_AF)]
    for name, extra, want in (("FM, no signal, gate open", [GATE_OPEN], 81), ("FM, hold", [HOLD_OPEN], 0)):
        _, rep, _, _ = run("n:-40" if want else None, fmw + extra)       # no signal = receiver noise (ICOM's noise value counts samples above 0.35: silence reads 0)
        nz = [r for r in rep if (r >> 28) in (1, 9) and (r >> 26) & 3 == 2]
        last = nz[-1] & 0xFF if nz else -1
        ok = bool(nz) and (last >= 60 if want else last == 0)
        check(ok, "gate", "%s: noise byte %d (%s)" % (name, last, "pure noise >= 60" if want else "must be 0"))
    gate_ramps(base, iq)
    hold_release(base, iq)
    receive_off(base, iq)


def gate_ramps(base, iq):
    """AF gate [I 128ff9, 1292a5]: the ramp variable rises 1/120 per 4-frame block (10 ms from 0 to 1) and falls 1/60 per block
    (5 ms) down to -0.5, the output is 0 while it is <= 0: a gate closed for long opens after 5 ms of silence, then 10 ms of ramp.
    Closed at T_C, opened at T_O (model ms); the audio is a steady SSB tone, so its envelope IS the ramp."""
    T_C, T_O = 250.0, 300.0
    x, _, tf, _ = run_t(iq, base + [GATE_OPEN], [(T_C, GATE_CLOSED), (T_O, GATE_OPEN)], secs=0.5)
    ic, io = tf(T_C), tf(T_O)
    final = max(abs(v) for v in x[ic - 2000:ic - 200])
    ec = envelope(x, ic - 100, ic + 1200)
    eo = envelope(x, io - 100, io + 1500)
    c90 = next(i for i, v in ec if v < 0.9 * final)
    c10 = next(i for i, v in ec if v < 0.1 * final)
    o01 = first_above(eo, 0.01 * final)
    o10 = first_above(eo, 0.1 * final)
    o90 = first_above(eo, 0.9 * final)
    fall, rise, dead = (c10 - c90) / 48.0, (o90 - o10) / 48.0, (o01 - io) / 48.0
    check(3.9 <= fall <= 4.7, "gate", "gate closing: 90 -> 10 %% of the level in %.2f ms (ICOM: -1/60 per block, 5 ms to 0, 80 %% of it = 4.0 ms; the 1 ms window adds 0.3; want 3.9..4.7)" % fall)
    check(7.0 <= rise <= 9.2, "gate", "gate opening: 10 -> 90 %% of the level in %.2f ms (ICOM: +1/120 per block, 10 ms, 80 %% of it = 8.0 ms; want 7.0..9.2)" % rise)
    check(4.2 <= dead <= 6.3, "gate", "gate opening after 50 ms closed: first audio %.2f ms after the word (the ramp variable sits at -0.5: 5 ms of silence; want 4.2..6.3)" % dead)


def hold_release(base, iq):
    """receiver hold (word 01 bit 0) [I 12b09c, 12b209, 12b0ce..12b0ed, 1263c0]: the receiver INPUT is zero while held; after the release 10 ms
    of silence, then a 10 ms linear fade-in (19 ms to 90 %); with word 00 bit 7 set the hold has no effect / the release is immediate.
    The gate stays open (bit 11 set in both words), so the envelope is the fade."""
    T_H, T_R = 250.0, 300.0
    W7, W7_OFF = 0x00400386, 0x00400306                   # word 00 with bit 7 (hold ineffective, unmute ramp immediate) / without (stock 00400306)
    x, rep, tf, _ = run_t(iq, base + [GATE_OPEN], [(T_H, HOLD_OPEN), (T_R, GATE_OPEN)], secs=0.5)
    ih, ir = tf(T_H), tf(T_R)
    final = max(abs(v) for v in x[ih - 2000:ih - 200])
    held = max(abs(v) for v in x[ih + 480:ir - 48])
    er = envelope(x, ir - 50, ir + 1500)
    r02, r90 = first_above(er, 0.02 * final), first_above(er, 0.9 * final)
    t02, t90 = (r02 - ir) / 48.0, (r90 - ir) / 48.0
    check(held <= 1e-3 * final, "gate", "hold: the audio is zero (%.1e of the final level)" % (held / final))
    # the fade-in is on the receiver INPUT [I b4911]; the hold zeroed the AGC state [I 124abc], so ICOM's loop A starts from the base gain
    # and reaches the settled level before the 10 ms ramp ends (with the old fixed-level AGC: 19 ms)
    check(9.4 <= t02 <= 11.6 and t02 + 1.0 <= t90 <= 21.0, "gate", "hold release: first audio (2 %%) %.2f ms after the word (10 ms of silence), 90 %% after %.2f ms (10 ms input fade-in, AGC from the base gain); want 9.4..11.6 / first + 1..21" % (t02, t90))
    # bit 7: the hold does not stop the receiver
    x, rep, tf, _ = run_t(iq, [W7] + base + [GATE_OPEN], [(T_H, HOLD_OPEN), (T_R, GATE_OPEN)], secs=0.5)
    ih = tf(T_H)
    seg = x[ih + 480:tf(T_R) - 48]
    f = field(rep)
    check(max(abs(v) for v in seg) >= 0.9 * final and f is not None and f > 100, "gate",
          "word 00 bit 7 set: the hold does not stop the receiver (level %.2f of the final, S-meter field %.0f)" % (max(abs(v) for v in seg) / final, f or -1))
    # hold on, then word 00 with bit 7 (still held): the receiver resumes at once (unmute ramp step 1.0)
    x, rep, tf, _ = run_t(iq, base + [GATE_OPEN], [(T_H, HOLD_OPEN), (T_R, W7)], secs=0.5)
    ir = tf(T_R)
    er = envelope(x, ir - 50, ir + 600)
    r90 = first_above(er, 0.9 * final)
    check(r90 is not None and (r90 - ir) / 48.0 <= 6.0, "gate", "hold, then word 00 bit 7: audio back at 90 %% after %.2f ms (<= 6 ms = filter and AGC look-ahead delay: no 10 + 10 ms fade-in)" % (((r90 or 10 ** 6) - ir) / 48.0))


def receive_off(base, iq):
    """word 00 bit 22 = 0: receive off, the receive chain outputs zeros [I 12aeb0]; the default (word 00000000, [I 12606a]) is off"""
    T_OFF, T_ON = 250.0, 300.0
    x, _, tf, _ = run_t(iq, base + [GATE_OPEN], [(T_OFF, 0x00000306), (T_ON, 0x00400306)], secs=0.5)
    io, ion = tf(T_OFF), tf(T_ON)
    final = max(abs(v) for v in x[io - 2000:io - 200])
    off = max(abs(v) for v in x[io + 48:ion - 48])
    back = max(abs(v) for v in x[-2000:])
    check(off <= 1e-6 and back >= 0.9 * final, "gate", "word 00 bit 22 = 0: the speaker audio is exactly zero (max %.1e); receive on again: %.2f of the final level" % (off, back / final))
    # nothing has been sent when the receiver starts (the CPU's words begin after the 0.1 s handshake): ICOM's default word 00 is
    # 00000000 [I 12606a] = receiver off (the speaker stays silent anyway: the stock list starts with the gate closed)
    _, _, _, dw0 = run_t(iq, [], [], secs=0.07, dw=[RXON])
    _, _, _, dw1 = run_t(iq, [], [], secs=0.4, dw=[RXON])
    check(dw0.get(RXON) == 0 and dw1.get(RXON) == 1, "gate", "receiver-on flag (DM %05X): %s before the first word 00 (want 0), %s after the stock list's 00400306 (want 1)" % (RXON, dw0.get(RXON), dw1.get(RXON)))


# ---------------------------------------------------------------------------------------------
# group levels (words 50 / 51 / 52 / 44, 23, 27)
# ---------------------------------------------------------------------------------------------
AF_POINTS = ((16, 0.0034), (32, 0.0108), (64, 0.053), (96, 0.158), (128, 0.358), (160, 0.683), (192, 0.836), (224, 0.870), (255, 0.879))


def group_levels():
    base = mode_words("USB", 2)
    iq = tones((1000, -40))
    afs = [0, 1, 2, 8, 16, 32, 48, 64, 80, 96, 128, 160, 187, 188, 192, 224, 255]
    # ICOM's speaker mixer [I 12922c, 1290c4, 12fd3f, 129067]: audio x fixed factor (3.0 route 1, else 4.11) x law B x 0.99, limited at
    # +-0.7026 (route 1) / +-0.9615; the input level A of the mixer is measured (0.50 = ICOM's contract, 0.30 before package rxb's AGC)
    runs = pmap(lambda t: tail(run(iq, base + [W02_ROUTE1 if t[1] == 1 else W02_ROUTE0, w50(t[0]), GATE_OPEN])[0]), [(af, r) for r in (1, 0) for af in afs])
    A = amp(runs[afs.index(TEST_AF)], 1000) / mixgain(TEST_AF)
    check(0.47 <= A <= 0.64, "levels", "audio level in front of the speaker mixer (measured at AF %d, route 1, tone 50 dB above the AGC knee): %.3f (ICOM's loop A: 0.50 at the knee .. 0.63 at +100 dB)" % (TEST_AF, A))
    for route, off in ((1, 0), (0, len(afs))):
        for af, x in zip(afs, runs[off:off + len(afs)]):
            lim = limit(route)
            model = A * mixgain(af, route)
            pk = max(abs(v) for v in x)
            if af <= 1:
                check(pk == 0.0 or db(pk) <= -100, "levels", "route %d AF %3d (law B = 0): silent (%.1f dBFS peak)" % (route, af, db(pk)))
            elif model <= 0.9 * lim:
                got = amp(x, 1000)
                check(abs(db(got) - db(model)) <= 1.0, "levels", "route %d AF %3d: amplitude %.4f, ICOM's mixer %.4f (%.3f x %.3f x law B %.4f x 0.99; %+.1f dB, want +- 1)" % (
                    route, af, got, model, A, 3.0 if route == 1 else 4.11, law_b(af), db(got) - db(model)))
            elif model >= 1.1 * lim:
                check(abs(pk / lim - 1) <= 0.01, "levels", "route %d AF %3d: limited at %.4f (peak %.4f; want ICOM's +-%.4f x 0.99 +- 1 %%)" % (route, af, lim, pk, lim / OUT_SCALE))
    lv = [amp(x, 1000) for x in runs[:len(afs)]]
    check(all(lv[i] < lv[i + 1] for i in range(1, 11)), "levels", "AF level rises strictly with the setting (AF 1..160): " + " ".join("%.4f" % v for v in lv[1:12]))
    # the measured ICOM law (dsp_mock.md 8.2, route 1, S9 beat): 1.47 x law B for AF 16..160; ours is A x 3.0 x law B x 0.99 = (A / 0.50) x 1.485
    # x law B; the shape (relative to AF 128) must agree within 1.5 dB, the absolute level through the contract level A (reported)
    k128 = amp(runs[afs.index(128)], 1000) / law_b(128)
    for af, want in AF_POINTS[:6]:
        got = amp(runs[afs.index(af)], 1000)
        check(abs(db(want / law_b(af)) - db(1.47)) <= 1.0 and abs(db(got / law_b(af)) - db(k128)) <= 1.0, "levels",
              "AF %3d: ICOM's measured %.4f = %.3f x law B (want 1.47 +- 1 dB); ours %.4f = %.3f x law B (same at every AF +- 1 dB; ICOM's 1.47 at 0.49 in, ours at %.3f)" % (
                  af, want, want / law_b(af), got, got / law_b(af), A))
    # words 50 bytes 2 / 1 (beep, side tone), 51, 52 do not change the receiver audio
    ref = amp(tail(run(iq, base + [w50(128), GATE_OPEN])[0]), 1000)
    for text, words in (("50 bytes 2 / 1 = 28 / 28 against 80 / 80", [w50(128, 0x28)]), ("50 bytes 2 / 1 = FF / FF", [w50(128, 0xFF)]),
                        ("word 51 = 51808064 -> 51000000", [0x51000000, w50(128)]), ("word 52 = 52000000", [0x52000000, w50(128)]),
                        ("word 52 = 52808033", [0x52808033, w50(128)])):
        got = amp(tail(run(iq, base + words + [GATE_OPEN])[0]), 1000)
        check(abs(db(got) - db(ref)) <= 0.3, "levels", "%s: speaker audio %.1f dB from the reference (want 0 +- 0.3)" % (text, db(got) - db(ref)))
    beep_tests(base)
    x = tail(run(None, base + [w50(255, 0x80), GATE_OPEN, 0x44640000, 0x44000000])[0])
    check(db(rms(x)) <= -100, "levels", "beep off (44000000): silent (%.1f dBFS)" % db(rms(x)))
    # RF gain (word 23 byte 1) and RX total gain (word 27 byte 1) on a weak signal: below the AGC's knee the audio follows them
    weak = tones((1000, -100))
    rfs = (255, 192, 128, 64, 0)
    xs = pmap(lambda rr: tail(run(weak, base + [0x23000007 | rr << 8, w50(TEST_AF), GATE_OPEN])[0]), rfs)
    a = [amp(x, 1000) for x in xs]
    check(all(a[i] > a[i + 1] for i in range(len(a) - 1)), "levels", "RF gain 255/192/128/64/0 on a -100 dBFS tone: audio falls monotonically: " + " ".join("%.5f" % v for v in a))
    for rr, v in zip(rfs, a):
        want = -60.0 * (255 - rr) / 255.0                  # own law: 60 dB over the travel (CONTRACT.md section 4)
        tol = 2.0 if rr == 0 else 1.5                      # (20) RF gain 0: the 1 kHz tone is -160 dBFS there, at the arithmetic floor
        check(abs(db(v) - db(a[0]) - want) <= tol, "levels", "RF gain %3d: %.1f dB against full (law %.1f dB, want +- %.1f)" % (rr, db(v) - db(a[0]), want, tol))
    gs = (0x4A, 0x37, 0x25, 0x12, 0x00)
    xs = pmap(lambda g: tail(run(weak, base + [0x27000000 | g << 8, w50(TEST_AF), GATE_OPEN])[0]), gs)
    a = [amp(x, 1000) for x in xs]
    check(all(a[i] > a[i + 1] for i in range(len(a) - 1)), "levels", "RX total gain 4A/37/25/12/00 on a -100 dBFS tone: audio falls monotonically: " + " ".join("%.5f" % v for v in a))
    for g, v in zip(gs[:-1], a):
        want = 20 * math.log10(g / 74.0)
        check(abs(db(v) - db(a[0]) - want) <= 1.0, "levels", "RX total gain %02X: %.1f dB against 4A (linear factor: %.1f dB, want +- 1)" % (g, db(v) - db(a[0]), want))
    check(db(rms(xs[-1])) <= -100, "levels", "RX total gain 00 is deaf (%.1f dBFS)" % db(rms(xs[-1])))


def beep_tests(base):
    """beep and tone vector of ICOM's speaker mixer [I 12a595, 12a49a, 126dd7, 12fb0f, 12fb7e, 12a5b3, 1292b1]: beep = 2.1 x sine (pitch word 44
    bits 23..16 x 10 Hz) x word 50 byte 2 / 255, added BEFORE the fixed factor and law B of the AF byte (so AF <= 1 = no beep), switched by
    word 01 bit 12 (not by the gate bit 11, not by hold); tt = 0 fades out in 1.25 ms, a non-zero byte 1 of word 44 makes a 2 ms click;
    class-0 bit 6 = beep running (DM LK_CL0)"""
    g = lambda af: mixgain(af)                                    # route 1 (the stock word 02)
    for tt in (0x64, 0x32):
        for af, bb in ((96, 0x80), (96, 0x40), (96, 0x28), (64, 0x80), (128, 0x28)):
            x = tail(run(None, base + [w50(af, bb), GATE_CLOSED, 0x44000000 | tt << 16])[0])
            f = tt * 10.0
            a = amp(x, f)
            want = 2.1 * bb / 255.0 * g(af)
            check(abs(db(a) - db(want)) <= 1.0 and thd(x, f) <= 0.02, "levels",
                  "beep 44%02X0000, AF %3d, level byte %02X: %.0f Hz amplitude %.3f (want 2.1 x %.3f x mixer gain %.3f = %.3f +- 1 dB), distortion %.1f %%" % (
                      tt, af, bb, f, a, bb / 255.0, g(af), want, 100 * thd(x, f)))
    for af in (0, 1):
        x = tail(run(None, base + [w50(af, 0xFF), GATE_CLOSED, 0x44640000])[0])
        check(db(rms(x)) <= -100, "levels", "beep at AF %d (law B = 0): no beep (%.1f dBFS)" % (af, db(rms(x))))
    for text, gw, want in (("word 01 bit 12 clear (01840E50, gate open): no tone", 0x01840E50, False), ("bit 12 set, gate closed (01841650)", GATE_CLOSED, True),
                           ("bit 12 set, gate open", GATE_OPEN, True), ("bit 12 set, hold (01841651): tones continue", HOLD_CLOSED, True)):
        x = tail(run(None, base + [w50(96, 0x80), gw, 0x44640000])[0])
        a = amp(x, 1000)
        check((a >= 0.9 * 2.1 * 0.502 * g(96)) == want and (want or db(rms(x)) <= -100), "levels", "beep with %s: 1 kHz amplitude %.3f (%s)" % (text, a, "present" if want else "silent"))
    # time behaviour at the word 44 that ends the beep (tt = 0) and a click (byte 1 != 0)
    T0 = 250.0
    x, _, tf, _ = run_t(None, base + [w50(96, 0x80), GATE_CLOSED, 0x44640000], [(T0, 0x44000000)], secs=0.45)
    i0 = tf(T0)
    env = envelope(x, i0 - 100, i0 + 400, 24)
    pk = max(v for i, v in env if i < i0)
    t = (next((i for i, v in env if i > i0 and v < 0.01 * pk), i0 - 48) - i0) / 48.0
    check(1.0 <= t <= 2.1, "levels", "beep off by tt = 0 (44000000): faded out to 1 %% after %.2f ms (0.1 per 8 kHz sample = 1.25 ms [I 12fb0f]; the 0.5 ms window adds; want 1.0..2.1, the old program 0.5)" % t)
    x, _, tf, _ = run_t(None, base + [w50(96, 0x80), GATE_CLOSED], [(T0, 0x44648000)], secs=0.45)
    i0 = tf(T0)
    env = envelope(x, i0 - 100, i0 + 600, 24)
    on = [i for i, v in env if i >= i0 and v > 0.01 * 0.34]
    e_end = next((i for i, v in env if on and i > min(on) and v < 0.01 * 0.34), None)
    t_end = (e_end - min(on)) / 48.0 if e_end is not None else 99.0
    check(2.6 <= t_end <= 4.0, "levels", "click 44648000: sounds for %.2f ms (2 ms timer [I 12fb0b, 126ddc: 16 samples of 0.0625] + 1.25 ms fade; want 2.6..4.0)" % t_end)
    # class-0 bit 6 [I 12a5b3]: the beep oscillator is running
    for text, words, want in (("beep on (44640000)", [0x44640000], 1), ("beep on, then off (44000000)", [0x44640000, 0x44000000], 0),
                              ("click (44648000), ended", [0x44648000], 0), ("no beep", [], 0)):
        _, _, _, dws = run_t(None, base + [w50(96, 0x80), GATE_CLOSED] + words, [], secs=0.4, dw=[LK_CL0])
        v = dws.get(LK_CL0, -1)
        check(v >= 0 and (v >> 6) & 1 == want, "levels", "class-0 word (DM %05X) with %s: %08X, bit 6 = %d (want %d)" % (LK_CL0, text, v, (v >> 6) & 1, want))


# ---------------------------------------------------------------------------------------------
# group filters
# ---------------------------------------------------------------------------------------------
def audio_to_iq(name, f, cls, db_):
    """component of the receive IF whose audio frequency is f in this mode"""
    if cls == "usb":
        return (f, db_)
    if cls == "lsb":
        return (-f, db_)
    if cls == "cw":
        return (f - 600, db_)
    return (600 - f, db_)                                 # CW-R


def filter_case(name, fil):
    m = next(x for x in MODES if x[0] == name)
    cls = m[2]
    c, h = window(name, fil)
    words = mode_words(name, fil) + [w50(TEST_AF), GATE_OPEN]
    pb = [c + k * h for k in (-0.8, -0.4, 0.0, 0.4, 0.8)]
    sb = [c + k * h for k in (-3.0, -1.9, 1.9, 3.0)]
    pb = [f for f in pb if f >= 40]
    sb = [f for f in sb if f >= 40]
    ref_f = c
    out = []
    for f in pb + [c + h] + sb:
        inband = "pb" if f in pb else ("edge" if f == c + h else "sb")
        lp = -12.0 if inband != "sb" else 20.0
        if abs(f - ref_f) < 1:
            iq = tones(audio_to_iq(name, ref_f, cls, -40))
            x = tail(run(iq, words)[0])
            out.append((f, 0.0, inband))
            continue
        iq = tones(audio_to_iq(name, ref_f, cls, -40), audio_to_iq(name, f, cls, -40 + lp))
        x = tail(run(iq, words)[0])
        out.append((f, db(amp(x, f)) - db(amp(x, ref_f)) - lp, inband))
    return out


def filter_case_am(name, fil):
    c, h = window(name, fil)
    words = mode_words(name, fil) + [w50(TEST_AF), GATE_OPEN]
    out = []
    ref_f = 100.0
    for f in (0.4 * h, 0.8 * h, 1.0 * h, 1.9 * h, 3.0 * h):
        inband = "pb" if f < h * 0.9 else ("edge" if f == h else "sb")
        lp = -20.0 if inband != "sb" else -8.0
        x = tail(run(tones((0, -40), (ref_f, -20 - 40), (f, -40 + lp)), words)[0])
        # reference sideband at -60 dBFS, probe at lp; response = (probe / ref amplitude) / (their input ratio)
        out.append((f, db(amp(x, f)) - db(amp(x, ref_f)) - (lp + 20), inband))
    return out


def filter_case_fm(name, fil):
    c, h = window(name, fil)
    words = mode_words(name, fil) + [w50(TEST_AF), GATE_OPEN]
    out = []
    ref_f = 1000.0                                  # (25S) 1 kHz: FM audio has a 300 Hz high-pass now (dsp_rx.asm s_fm); 300 Hz read -3 dB
    for f in (0.4 * h, 0.8 * h, 1.0 * h, 1.9 * h, 2.6 * h):
        inband = "pb" if f < h * 0.9 else ("edge" if f == h else "sb")
        lp = -20.0 if inband != "sb" else -8.0
        x = tail(run(tones((0, -40), (ref_f, -60), (f, -40 + lp)), words)[0])
        # the discriminator turns a sideband into a tone of amplitude ~ sin(w / 2) of its offset
        k = math.sin(math.pi * f / FS) / math.sin(math.pi * ref_f / FS)
        out.append((f, db(amp(x, f)) - db(amp(x, ref_f)) - (lp + 20) - db(k), inband))
    return out


def group_filters():
    cases = [(n, f) for n in ("USB", "LSB", "CW", "CW-R", "RTTY") for f in (1, 2, 3)]
    cases += [("AM", f) for f in (1, 2, 3)] + [("FM", f) for f in (1, 2, 3)]

    def one(c):
        name, fil = c
        if name == "AM":
            return filter_case_am(name, fil)
        if name == "FM":
            return filter_case_fm(name, fil)
        return filter_case(name, fil)
    for (name, fil), res in zip(cases, pmap(one, cases)):
        c, h = window(name, fil)
        bad = []
        # (20) SSB / CW / RTTY: the pass band word gives the -6 dB width (stock filter widths are -6 dB widths); AM / FM keep -3 dB
        elo, ehi = (-4.5, -1.5) if name in ("AM", "FM") else (-7.5, -4.5)
        for f, hdb, inband in res:
            if inband == "pb":
                if not (-3.5 <= hdb <= 1.5):
                    bad.append("%.0f Hz %+.1f dB" % (f, hdb))
            elif inband == "edge":
                if not (elo <= hdb <= ehi):
                    bad.append("edge %.0f Hz %+.1f dB" % (f, hdb))
            else:
                # (25S) FM / DV run 8th-order Bessel classes (src/gen_rx_tables.py BQF: the Butterworth distorted FM): the same -6 dB
                # points, a gentler skirt - at 1.9 x the half width <= -20 dB (Bessel -21..-34 dB), from 2.6 x on <= -40 dB as the rest
                lim = -20 if (name == "FM" and f < 2.2 * h) else -40
                if not hdb <= lim:
                    bad.append("%.0f Hz %+.1f dB" % (f, hdb))
        flt = "centre %.0f Hz, half width %.0f Hz" % (c, h)
        check(not bad, "filters", "%s FIL%d (%s): pass band -3.5..+1.5 dB, edge %.1f..%.1f dB, stop band %s; %s" % (
            name, fil, flt, elo, ehi, "<= -20 dB at 1.9 x, <= -40 dB at 2.6 x the half width (Bessel)" if name == "FM" else "<= -40 dB", ("outside: " + ", ".join(bad)) if bad else "swept " + " ".join("%.0f:%+.0f" % (f, d) for f, d, _ in res)))
    passband_words()


def passband_words():
    """pass band words as ICOM reads them (ICOM_FINDINGS section 2)"""
    # sideband = the mirror flag of the last pass band word, not the mode code: ICOM's USB and LSB set-ups are the same code
    # [I 126683 / 1266c3: identical], the filter is mirrored by word 20 bit 22 [I 128067, 1280bb] / word 21 bit 9 [I 1284ce]
    gate = [w50(TEST_AF), GATE_OPEN]
    jobs = []
    for code, nrm, want in ((0x00, 1, "lsb"), (0x01, 0, "usb"), (0x00, 0, "usb"), (0x01, 1, "lsb")):
        jobs.append(("word 20 (300..2700 Hz) bit 22 = %d in RX code %02X" % (nrm, code), [w20(300, 2700, 1, nrm), w22(code)] + gate, want))
    for code, nrm, want in ((0x00, 1, "lsb"), (0x01, 0, "usb")):
        jobs.append(("word 21 (centre 1500 Hz, 500 Hz wide) bit 9 = %d in RX code %02X" % (nrm, code), [w21n(1500, 500, 0, nrm), w22(code)] + gate, want))

    def side(j):
        # two tones at once (the AGC lifts a lone rejected tone): audio 1300 Hz on the wanted side, 1700 Hz on the mirror side
        text, words, want = j
        s = 1 if want == "usb" else -1
        x = tail(run(tones((s * 1300, -40), (-s * 1700, -40)), words)[0])
        return text, db(amp(x, 1300)), db(amp(x, 1700)), want
    for text, a, b, want in pmap(side, jobs):
        check(a >= -30 and a - b >= 25, "filters", "%s: %s pass band, wanted tone (1300 Hz) %.1f dBFS, mirror (1700 Hz) %.1f dBFS (>= 25 dB apart)" % (text, want.upper(), a, b))
    # word 21 with W > 10 = ICOM's three fixed FM filters [I 128559..128609]: W <= 23 -> 7 kHz, 24..29 -> 10 kHz, >= 30 -> 15 kHz wide
    # (half width 3500 / 5000 / 7500), whatever W is; the check is a probe tone inside the wider half width and one outside the narrower
    cases = ((11, 3000.0, True), (11, 4200.0, False), (23, 3200.0, True), (24, 4800.0, True), (24, 5600.0, False),
             (29, 4800.0, True), (30, 7000.0, True), (39, 7000.0, True), (45, 7000.0, True), (63, 7000.0, True))

    def fmw(c):
        w, f, inside = c
        words = [0x21000000 | w, w22(0x0C), w50(TEST_AF), GATE_OPEN]
        x = tail(run(tones((0, -40), (1000, -60), (f, -50)), words)[0])     # (25S) reference 1 kHz: the FM audio high-pass at 300 Hz
        k = math.sin(math.pi * f / FS) / math.sin(math.pi * 1000.0 / FS)
        return c, db(amp(x, f)) - db(amp(x, 1000.0)) - 10 - db(k)
    for (w, f, inside), r in pmap(fmw, cases):
        # (25S) Bessel classes: a tone at 0.91..0.96 x the half width is -3.7..-4.1 dB down, and 1.12 x is -5.8 dB (the -6 dB point of the
        # 10 kHz filter is 5700 Hz as before): inside -4.5..+1.5, outside <= -5 (it still tells the 7 / 10 / 15 kHz filters apart)
        ok = (-4.5 <= r <= 1.5) if inside else (r <= -5)
        check(ok, "filters", "FM, word 21 W = %d: tone at %d Hz %+.1f dB (%s; want %s)" % (w, f, r, "inside the half width %d Hz" % (3500 if w <= 23 else 5000 if w <= 29 else 7500) if inside else "outside the half width", "-4.5..+1.5" if inside else "<= -5"))
    # (25S) FM distortion (owner 2026-12-17 "FM rasps"): a 1 kHz tone through FIL1 at 5 kHz and FIL2 at 2.5 kHz deviation, share of
    # the power not at 1 kHz (thd). Butterworth classes gave 0.0039 / 0.0030 (6 % / 5.5 % THD), the Bessel classes < 0.0002.
    def fmd(c):
        fil, dev = c
        x = tail(run(fm_iq(-40, 1000, dev), mode_words("FM", fil) + [w50(TEST_AF), GATE_OPEN], secs=0.4)[0])
        return c, thd(x, 1000)
    for (fil, dev), t in pmap(fmd, [(1, 5000), (2, 2500), (3, 1500)]):
        check(t <= 0.001, "filters", "FM FIL%d, 1 kHz tone at %.1f kHz deviation: %.5f of the power off 1 kHz (THD %.1f %%; want <= 0.001 = 3.2 %%)" % (
            fil, dev / 1000.0, t, 100 * t ** 0.5))


# ---------------------------------------------------------------------------------------------
# group smeter
# ---------------------------------------------------------------------------------------------
S9_FIELD, S9_DBFS, SLOPE = 253.0, -62.2, 5.184    # slope: 103.68 steps per decade of amplitude / 20 dB [I 124cca, 124ce5]; anchor [G] our calibration


def group_smeter():
    G4A = 0x27004A00                              # HF, PRE OFF: the stock default row (M_IFDSP 4, word 27)
    base = mode_words("USB", 2) + [w50(TEST_AF), G4A, GATE_OPEN]
    levels = list(range(-110, -9, 10))
    res = pmap(lambda L: run(tones((1000, L)), base), levels)
    f = [field(r[1]) for r in res]
    check(all(v is not None for v in f), "smeter", "class-1 replies present at every level")
    if any(v is None for v in f):
        return
    check(all(f[i] < f[i + 1] for i in range(len(f) - 1)), "smeter", "field rises with every 10 dB step over %d dB: %s" % (levels[-1] - levels[0], " ".join("%.0f" % v for v in f)))
    pts = [(L, v) for L, v in zip(levels, f) if 20 < v < 1000]
    n = len(pts)
    mx, my = sum(p[0] for p in pts) / n, sum(p[1] for p in pts) / n
    slope = sum((p[0] - mx) * (p[1] - my) for p in pts) / sum((p[0] - mx) ** 2 for p in pts)
    check(abs(slope - SLOPE) <= 0.05, "smeter", "slope %.3f steps per dB over %d points (ICOM: 103.68 per decade of amplitude = %.3f +- 0.05 [I 124ca4..124ce8, 124cca])" % (slope, n, SLOPE))
    at_s9 = my + slope * (S9_DBFS - mx)
    check(abs(at_s9 - S9_FIELD) <= 4, "smeter", "S9 (%.1f dBFS) reads %.1f (documented %.0f +- 4)" % (S9_DBFS, at_s9, S9_FIELD))
    # linearity: every point within 3 steps of the line
    dev = max(abs(v - (my + slope * (L - mx))) for L, v in pts)
    check(dev <= 3, "smeter", "largest deviation from the line %.1f steps (<= 3)" % dev)
    # RX total gain: factor before the meter, unity at 0x4A
    L = -60
    out = {}
    for g in (0x4A, 0x37, 0x25, 0x00):
        out[g] = field(run(tones((1000, L)), base + [0x27000000 | g << 8, GATE_OPEN])[1])
    for g in (0x37, 0x25):
        want = SLOPE * 20 * math.log10(g / 74.0)
        check(abs(out[g] - out[0x4A] - want) <= 3, "smeter", "word 27 = %02X: field %.0f against %.0f for 4A (%+.1f, factor law %+.1f, want +- 3)" % (g, out[g], out[0x4A], out[g] - out[0x4A], want))
    check(out[0x00] == 0, "smeter", "word 27 = 00 (deaf): field %.0f (want 0)" % out[0x00])
    # hold: level 0 whatever the signal; released: back
    h1 = field(run(tones((1000, L)), base + [HOLD_OPEN])[1])
    h2 = field(run(tones((1000, L)), base + [HOLD_OPEN, GATE_OPEN])[1])
    check(h1 == 0 and abs(h2 - out[0x4A]) <= 3, "smeter", "hold: field %.0f (want 0); released: %.0f (want %.0f)" % (h1, h2, out[0x4A]))
    # word 00 bit 8 = AGC off: the field is forced to 0 [I 124d35..124d55]; bit 7: minus 10 [I 1249fa..124a09], and the hold does not zero it
    W_AGC_OFF, W_B7 = 0x00400206, 0x00400386
    a_off = field(run(tones((1000, L)), base + [W_AGC_OFF])[1])
    a_b7 = field(run(tones((1000, L)), base + [W_B7])[1])
    a_b7h = field(run(tones((1000, L)), base + [W_B7, HOLD_OPEN])[1])
    check(a_off == 0, "smeter", "word 00 bit 8 = 0 (AGC off): field %.0f (want 0)" % a_off)
    check(abs(a_b7 - (out[0x4A] - 10)) <= 1.5, "smeter", "word 00 bit 7 set: field %.0f (want %.0f - 10 = %.0f)" % (a_b7, out[0x4A], out[0x4A] - 10))
    check(abs(a_b7h - (out[0x4A] - 10)) <= 1.5, "smeter", "word 00 bit 7 set and hold: the meter stays live, field %.0f (want %.0f)" % (a_b7h, out[0x4A] - 10))
    # bit 7 floors the field at 0 (weak signal)
    a_lo = field(run(tones((1000, -109.5)), base + [W_B7])[1])
    a_lo0 = field(run(tones((1000, -109.5)), base)[1])
    check(a_lo == 0 and a_lo0 >= 3, "smeter", "-109.5 dBFS: field %.0f; with word 00 bit 7 set: %.0f (floor 0)" % (a_lo0, a_lo))
    # the other demodulators read the same level of the same carrier
    ref = field(run(tones((0, L)), mode_words("AM", 1) + [w50(TEST_AF), G4A, GATE_OPEN])[1])
    fmr = field(run(tones((0, L)), mode_words("FM", 1) + [w50(TEST_AF), G4A, GATE_OPEN])[1])
    check(abs(ref - out[0x4A]) <= 8 and abs(fmr - out[0x4A]) <= 8, "smeter", "carrier at %d dBFS: USB tone %.0f, AM %.0f, FM %.0f (want within 8)" % (L, out[0x4A], ref, fmr))
    # only reply classes 1 (9), F and 0 reach the CPU; class 0 only when its content changed (the start-up beep sets and
    # clears bit 6 [I 12a5b3, 125c9d]: at most a few words), as ICOM's reply block does
    bad = [r for r in res[0][1] if (r >> 28) not in (0, 1, 9, 0xF)]
    c0 = [r for r in res[0][1] if (r >> 28) == 0]
    check(not bad and len(c0) <= 4 and all(not (r & ~0x40) for r in c0), "smeter",
          "reply classes seen: only 1 / 9 / F and class 0 on a change (%d other words, %d class-0 words)" % (len(bad), len(c0)))


# ---------------------------------------------------------------------------------------------
# group budget
# ---------------------------------------------------------------------------------------------
def group_budget():
    cfg = [("USB FIL2", mode_words("USB", 2), tones((1000, -40))), ("CW narrow", mode_words("CW", 3), tones((100, -40))),
           ("AM FIL1", mode_words("AM", 1), am_iq(-40, 1000, 0.5)), ("FM FIL1", mode_words("FM", 1), fm_iq(-40, 1000, 5000)),
           ("WFM (muted)", mode_words("WFM", 1), None)]
    worst = 0
    for name, w, iq in cfg:
        words = w + [w50(TEST_AF), GATE_OPEN]
        a = run(iq, words, secs=0.25)
        b = run(iq, words, secs=0.5)
        per = (b[2] - a[2]) / max(b[3] - a[3], 1)
        worst = max(worst, per)
        check(per <= BUDGET_MAX, "budget", "%s: %.0f instructions per frame (limit %d; frame = 5120 core cycles)" % (name, per, BUDGET_MAX))
    print("INFO worst case %.0f instructions per frame = %.1f %% of the 5120 cycles" % (worst, worst / 51.2))


def group_scope():
    """(21) the panorama (src/scope.inc) leaves the receiver alone: speaker audio bit for bit equal with the scope off / on (20
    frames/s, span 48 kHz and 6 kHz, average 4), and the frame load stays inside the budget"""
    words = mode_words("USB", 2) + [w50(TEST_AF), GATE_OPEN]
    iq = tones((1000, -40), (7000, -60))
    a = run(iq, words, secs=0.4)
    for sc in (0x6C020004, 0x6C030304):
        b = run(iq, words + [sc], secs=0.4)
        check(a[0] == b[0] and len(a[0]) > 10000, "scope", "speaker audio with %08x equals the audio without the scope (%d samples, %d differ)" % (
            sc, len(a[0]), sum(1 for x, y in zip(a[0], b[0]) if x != y)))
    w = words + [0x6C030004]
    r1 = run(iq, w, secs=0.25)
    r2 = run(iq, w, secs=0.5)
    per = (r2[2] - r1[2]) / max(r2[3] - r1[3], 1)
    # (22) the wide scope (span 8, 2048-point FFT, 30 frames/s) on the modelled FPGA scope link: audio unchanged, load
    sc = ["--netin", "6:sc:-900000:-60:6451200", "--netin", "9:sc:-900000:-60:6451200"]
    a2 = run(iq, words, secs=0.4, extra=sc)
    b2 = run(iq, words + [0x6C030800], secs=0.4, extra=sc)
    check(a2[0] == b2[0] and len(a2[0]) > 10000, "scope", "speaker audio with the wide scope 6c030800 equals the audio without it "
          "(%d samples, %d differ)" % (len(a2[0]), sum(1 for x, y in zip(a2[0], b2[0]) if x != y)))
    w1 = run(iq, words + [0x6C030800], secs=0.25, extra=sc)
    w2 = run(iq, words + [0x6C030800], secs=0.5, extra=sc)
    perw = (w2[2] - w1[2]) / max(w2[3] - w1[3], 1)
    o1 = run(iq, words, secs=0.25, extra=sc)
    o2 = run(iq, words, secs=0.5, extra=sc)
    per0 = (o2[2] - o1[2]) / max(o2[3] - o1[3], 1)
    check(perw <= 1800, "scope", "USB FIL2 with the WIDE scope at 30 frames/s: %.0f instructions per frame on average (limit 1800 = 35 %%; "
          "without a scope %.0f: the wide scope costs %.0f = %.1f %% of the core)" % (perw, per0, perw - per0, (perw - per0) / 51.2))
    check(per <= 1600, "scope", "USB FIL2 with the scope at 30 frames/s: %.0f instructions per frame on average (limit 1600 = 31 %% of the frame: the receive path + the FFT slices)" % per)


GROUPS = {"scope": group_scope, "modes": group_modes, "demod": group_demod, "gate": group_gate, "levels": group_levels,
          "filters": group_filters, "smeter": group_smeter, "budget": group_budget}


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
