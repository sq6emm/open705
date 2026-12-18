#!/usr/bin/env python3
"""Test signals of the own stream decoders (main/firmware/dg/dgx*.c): RTTY, NAVTEX, ACARS, PSK31, SSTV. Pure Python (no numpy),
deterministic (seeded): the suite emu/fw/test_fw_digi.py builds them at run time, nothing binary is stored.

    scripts/dk.sh gen python3 emu/fw/dgxgen.py wav <kind> <out.wav> [snr_db]     a test signal as a WAV file (8 kS/s audio; acars:
                                                                                 the AM envelope) - for the reference decoders
                                                                                 (minimodem / multimon-ng in a container)
Audio signals are 8 kS/s s16 (the front end's output: USB, 0 .. 4 kHz above the dial); the suite turns them into the IF-DSP's
12 kS/s IQ with digigen.iq12. ACARS is generated as 12 kS/s IQ directly (AM: carrier at 0 Hz = the dial).
SNR: signal power / noise power in 2500 Hz (the WSJT-X convention of the DIGI list)."""
import math, random, struct, sys

FS = 8000

# ---------------------------------------------------------------- noise / scaling
def add_noise(x, snr_db, seed, fs=FS, peak=None):
    """x: float samples (signal power p_s measured over the whole x where |x| > 0); white Gaussian noise for snr_db in 2500 Hz"""
    r = random.Random(seed)
    ps = sum(v * v for v in x) / max(1, sum(1 for v in x if v != 0.0))
    pn = ps / (10 ** (snr_db / 10.0)) * (fs / 2.0) / 2500.0     # noise power over the whole band (0 .. fs/2)
    sd = math.sqrt(pn)
    return [v + r.gauss(0.0, sd) for v in x]

def to_s16(x, rms=3000.0):
    p = math.sqrt(sum(v * v for v in x) / max(1, len(x)))
    k = rms / p if p > 0 else 1.0
    return [max(-32767, min(32767, int(round(v * k)))) for v in x]

# ---------------------------------------------------------------- RTTY (ITA2)
LTRS = "\x00E\nA SIU\rDRJNFCKTZLWHYPQOBG\x01MXV\x02"            # \x01 = FIGS, \x02 = LTRS
FIGS = "\x003\n- '87\r$4\x07,!:(5+)2#6019?&\x01./=\x02"
def ita2(text):
    """text -> 5-bit codes with LTRS / FIGS shifts (LTRS first; after a space the receiver unshifts, so letters re-announce nothing
    but figures after a space get FIGS again)"""
    out = [31, 31]; figs = False
    for ch in text.upper():
        if ch == "\n": out += [8, 2]; continue
        if ch == " ": out.append(4); figs = False; continue
        if ch in LTRS and ch not in "\x00\x01\x02":
            if figs: out.append(31); figs = False
            out.append(LTRS.index(ch))
        elif ch in FIGS and ch not in "\x00\x01\x02\x07":
            if not figs: out.append(27); figs = True
            out.append(FIGS.index(ch))
    return out

def fsk_audio(bits_per_symbol, baud, f_mark, f_space, lead_s, tail_s, seed):
    """bits (1 = mark), continuous phase; lead / tail: mark (idle) seconds"""
    r = random.Random(seed); ph = r.random() * 2 * math.pi
    x = []; t = 0.0; spb = FS / baud; acc = 0.0
    seq = [1] * int(lead_s * baud) + bits_per_symbol + [1] * int(tail_s * baud)
    for b in seq:
        acc += spb; n = int(acc); acc -= n
        w = 2 * math.pi * (f_mark if b else f_space) / FS
        for _ in range(n): x.append(math.sin(ph)); ph += w
    return x

def rtty_bits(text, stop=1.5, baud=45.45):
    """async frames as a bit list at 2x the baud rate (half bits, so 1.5 stop bits are exact): returned as (bits, rate)"""
    hb = []
    for c in ita2(text):
        hb += [0, 0]
        for i in range(5): v = (c >> i) & 1; hb += [v, v]
        hb += [1] * int(round(stop * 2))
    return hb, baud * 2

def rtty(text, baud=45.45, shift=170.0, fc=1500.0, snr_db=10.0, seed=1, rev=False, lead_s=1.5, tail_s=1.0):
    hb, rate = rtty_bits(text, baud=baud)
    fm, fs_ = (fc + shift / 2, fc - shift / 2) if not rev else (fc - shift / 2, fc + shift / 2)
    x = fsk_audio(hb, rate, fm, fs_, lead_s, tail_s, seed)
    pad = [0.0] * int(FS * 0.5)
    x = pad + x + pad
    y = add_noise([v if i >= len(pad) and i < len(x) - len(pad) else 0.0 for i, v in enumerate(x)], snr_db, seed + 1000)
    return to_s16(y)

# ---------------------------------------------------------------- NAVTEX / SITOR-B (CCIR 476, ITU-R M.625 mode B, M.540)
CCIR = {0x17: "J", 0x1B: "F!", 0x1D: "C:", 0x1E: "K(", 0x27: "W2", 0x2B: "Y6", 0x2D: "P0", 0x2E: "Q1", 0x35: "G&", 0x39: "M.",
        0x3A: "X/", 0x3C: "V=", 0x47: "A-", 0x4B: "S'", 0x4D: "I8", 0x4E: "U7", 0x53: "D", 0x55: "R4", 0x56: "E3", 0x59: "N,",
        0x63: "Z+", 0x65: "L)", 0x69: "H", 0x71: "O9", 0x72: "B?", 0x74: "T5"}
C_ALPHA, C_BETA, C_FIGS, C_LTRS, C_RPT, C_SP, C_LF, C_CR = 0x0F, 0x33, 0x36, 0x5A, 0x66, 0x5C, 0x6C, 0x78

def ccir_codes(text):
    """text -> CCIR 476 codes with LTRS / FIGS shifts (space, CR, LF in both cases)"""
    L = {v[0]: k for k, v in CCIR.items()}; Fg = {v[1]: k for k, v in CCIR.items() if len(v) > 1}
    out = [C_LTRS]; figs = False
    for ch in text.upper():
        if ch == " ": out.append(C_SP)
        elif ch == "\r": out.append(C_CR)
        elif ch == "\n": out.append(C_LF)
        elif ch in L:
            if figs: out.append(C_LTRS); figs = False
            out.append(L[ch])
        elif ch in Fg:
            if not figs: out.append(C_FIGS); figs = True
            out.append(Fg[ch])
    return out

def sitor_b_bits(segments):
    """segments: [("phasing", seconds) | ("text", str) | ("idle", seconds)] -> the bit stream (1 = B = mark), DX / RX interleaved,
    the RX copy 5 slots after the DX copy, LSB first"""
    chars = []                                                   # the DX stream, one entry a character slot pair
    for kind, v in segments:
        if kind == "text": chars += [("c", c) for c in ccir_codes(v)]
        else: chars += [("p" if kind == "phasing" else "i", None)] * int(v * 100 / 14)
    slots = []
    for s in range(2 * len(chars) + 6):
        if s % 2 == 0:                                           # DX
            k = s // 2
            if k >= len(chars) or chars[k][0] == "p": slots.append(C_RPT)
            elif chars[k][0] == "i": slots.append(C_ALPHA)
            else: slots.append(chars[k][1])
        else:                                                    # RX: the character of DX slot s - 5
            k = (s - 5) // 2
            if k < 0 or k >= len(chars) or chars[k][0] != "c": slots.append(C_ALPHA)
            else: slots.append(chars[k][1])
    bits = []
    for c in slots: bits += [(c >> i) & 1 for i in range(7)]
    return bits

NAVTEX_MSGS = [("SA42", "NAVAREA I 123/26\r\nGERMAN BIGHT.\r\nWRECK 54-10.5N 007-20.3E.\r\n"),
               ("SE07", "FORECAST GERMAN BIGHT\r\nSW 4 TO 5. SEA 2M.\r\n")]
def navtex_segments(msgs=None, repeat_first=True):
    msgs = msgs or NAVTEX_MSGS
    seq = [("phasing", 6.0)]
    order = [msgs[0], msgs[0], msgs[1]] if repeat_first else list(msgs)
    for i, (mid, body) in enumerate(order):
        seq += [("text", "ZCZC %s\r\n%sNNNN\r\n" % (mid, body)), ("phasing", 1.5 if i < len(order) - 1 else 0.5)]
    return seq + [("idle", 1.0)]

def navtex(fc=1700.0, snr_db=10.0, seed=3, rev=False, msgs=None, repeat_first=True):
    bits = sitor_b_bits(navtex_segments(msgs, repeat_first))
    fm, fs_ = (fc + 85.0, fc - 85.0) if not rev else (fc - 85.0, fc + 85.0)
    x = fsk_audio(bits, 100.0, fm, fs_, 0.0, 0.0, seed)
    pad = [0.0] * int(FS * 0.5)
    y = add_noise(pad + x + pad, snr_db, seed + 1000)
    return to_s16(y)

# ---------------------------------------------------------------- WAV
def write_wav(path, s16, rate=FS):
    with open(path, "wb") as f:
        n = len(s16) * 2
        f.write(b"RIFF" + struct.pack("<I", 36 + n) + b"WAVEfmt " + struct.pack("<IHHIIHH", 16, 1, 1, rate, rate * 2, 2, 16) + b"data" + struct.pack("<I", n))
        f.write(struct.pack("<%dh" % len(s16), *s16))

RTTY_TEXT = "RYRYRY CQ CQ CQ DE SQ6EMM SQ6EMM PSE K\nTHE QUICK BROWN FOX JUMPS OVER THE LAZY DOG 1234567890 73 DE SQ6EMM/P\n"

if __name__ == "__main__":
    if len(sys.argv) >= 4 and sys.argv[1] == "wav":
        kind, out = sys.argv[2], sys.argv[3]; snr = float(sys.argv[4]) if len(sys.argv) > 4 else 20.0
        if kind == "rtty": write_wav(out, rtty(RTTY_TEXT, snr_db=snr))
        elif kind == "rtty50w": write_wav(out, rtty(RTTY_TEXT, baud=50, shift=850, snr_db=snr))
        elif kind == "rtty75": write_wav(out, rtty(RTTY_TEXT, baud=75, shift=170, fc=2210, snr_db=snr))
        elif kind == "navtex": write_wav(out, navtex(snr_db=snr))
        elif kind == "navtexr": write_wav(out, navtex(snr_db=snr, rev=True))
        else: sys.exit("kind?")
        print("wrote", out)
    else:
        print(__doc__)
