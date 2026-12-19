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

# ---------------------------------------------------------------- ACARS (ARINC 618 air-ground character protocol, VHF AM-MSK 2400 bit/s)
def odd(c):
    c &= 0x7F
    return c | (0 if bin(c).count("1") % 2 else 0x80)

def crc_kermit(data, crc=0):
    """CRC-16/CCITT reflected (poly 0x8408), init 0: the ACARS block check sequence (acarsdec's update_crc)"""
    for b in data:
        crc ^= b
        for _ in range(8): crc = (crc >> 1) ^ 0x8408 if crc & 1 else crc >> 1
    return crc

def acars_frame(mode="2", reg=".D-AIRA", label="H1", bid="3", msn="M12A", flight="LH1234", text="", ack="\x15", etx=0x03):
    """the bytes on the air: pre-key (16 x 0xFF), '+' '*', SYN SYN, SOH, the block (odd parity), ETX, BCS (LSB first), DEL.
    Downlink (bid a digit): MSN 4 + flight 6 after STX; uplink (bid a letter): the text only"""
    blk = [ord(c) for c in mode + reg + ack + label + bid]
    if text or msn: blk += [0x02] + [ord(c) for c in (msn + flight if bid.isdigit() else "") + text]
    blk += [etx]
    blk = [odd(c) for c in blk]
    crc = crc_kermit(blk)
    return [0xFF] * 16 + [odd(0x2B), odd(0x2A), odd(0x16), odd(0x16), odd(0x01)] + blk + [crc & 0xFF, crc >> 8, odd(0x7F)]

def msk_audio(bits, fs=12000, rate=2400, fc=1800.0, seed=1):
    """MSK as offset QPSK with half-sine pulses (the way acarsdec demodulates it): data bit k -> symbol a_k = +-1 with the sign pattern
    + + - - (period 4), even k on I, odd k on Q, pulse 2 bits long; audio = I cos(wc t) - Q sin(wc t) (continuous phase,
    tones fc +- rate / 4 = 1200 / 2400 Hz)"""
    sps = fs / rate; n = int(len(bits) * sps + 2 * sps); x = [0.0] * n
    r = random.Random(seed); ph0 = r.random() * 2 * math.pi
    for k, b in enumerate(bits):
        a = (1.0 if b else -1.0) * (-1.0 if k & 2 else 1.0)
        t0 = k * sps
        for i in range(int(t0), min(n, int(t0 + 2 * sps) + 1)):
            u = (i - t0) / (2 * sps)
            if 0.0 <= u < 1.0:
                p = math.sin(math.pi * u) * a
                w = 2 * math.pi * fc * i / fs + ph0
                x[i] += p * (math.cos(w) if k % 2 == 0 else -math.sin(w))
    return x

def acars_iq(frames, snr_db=20.0, seed=5, doppler=250.0, m=0.5, gap_s=0.6, lead_s=0.5, fs=12000):
    """12 kS/s complex IQ pairs (int): AM carrier at `doppler` Hz from the dial, MSK audio of each frame (bits LSB first) at modulation
    depth m, gaps of carrier-off silence; noise: snr_db = MSK audio power / envelope noise in 2500 Hz"""
    r = random.Random(seed)
    audio_parts = []
    for f in frames:
        bits = [(b >> i) & 1 for b in f for i in range(8)]
        audio_parts.append(msk_audio(bits, fs, seed=r.randrange(1 << 30)))
    pa = sum(v * v for a in audio_parts for v in a) / max(1, sum(len(a) for a in audio_parts))
    # envelope noise in 2500 Hz = the in-phase noise (half the complex noise power) over 2500 of 6000 Hz
    sig = m * m * 1.0                                            # the MSK audio power after scaling to amplitude m
    pn_c = sig / (10 ** (snr_db / 10.0)) * 2.0 * 6000.0 / 2500.0     # complex noise power over the 12 kHz
    sd = math.sqrt(pn_c / 2.0)
    out = []; ph = r.random() * 2 * math.pi; w = 2 * math.pi * doppler / fs
    def emit(env, on):
        nonlocal ph
        for e in env:
            c = (1.0 + e) if on else 0.0
            out.append((c * math.cos(ph) + r.gauss(0, sd), c * math.sin(ph) + r.gauss(0, sd))); ph += w
    emit([0.0] * int(lead_s * fs), False)
    for a in audio_parts:
        k = m / math.sqrt(pa) if pa > 0 else 0.0
        emit([0.0] * int(0.05 * fs), True)                       # carrier up before the pre-key
        emit([v * k for v in a], True)
        emit([0.0] * int(gap_s * fs), False)
    sc = 2.0e7                                                   # (int32 IQ of the IF-DSP: a strong VHF signal, well inside 2^31)
    return [(int(round(i * sc)), int(round(q * sc))) for i, q in out]

ACARS_MSGS = [dict(mode="2", reg=".D-AIRA", label="H1", bid="3", msn="M12A", flight="LH1234", text="#DFB POS N51089E017021,FL370,0912/LDZA"),
              dict(mode="2", reg=".SP-LWA", label="5Z", bid="4", msn="M03B", flight="LO0381", text="/WRO OK\r\nGATE 12 ETA 1045"),
              dict(mode="2", reg=".G-EUPT", label="_\x7f", bid="A", msn="", flight="", text="", ack="A")]   # (an uplink ack / general response: no text)

# ---------------------------------------------------------------- PSK31 / 63 / 125 (G3PLX varicode, ASCII 0..127; source: the published table)
VARICODE = ("1010101011 1011011011 1011101101 1101110111 1011101011 1101011111 1011101111 1011111101 1011111111 11101111 11101 1101101111 "
            "1011011101 11111 1101110101 1110101011 1011110111 1011110101 1110101101 1110101111 1101011011 1101101011 1101101101 1101010111 "
            "1101111011 1101111101 1110110111 1101010101 1101011101 1110111011 1011111011 1101111111 1 111111111 101011111 111110101 "
            "111011011 1011010101 1010111011 101111111 11111011 11110111 101101111 111011111 1110101 110101 1010111 110101111 10110111 "
            "10111101 11101101 11111111 101110111 101011011 101101011 110101101 110101011 110110111 11110101 110111101 111101101 1010101 "
            "111010111 1010101111 1010111101 1111101 11101011 10101101 10110101 1110111 11011011 11111101 101010101 1111111 111111101 "
            "101111101 11010111 10111011 11011101 10101011 11010101 111011101 10101111 1101111 1101101 101010111 110110101 101011101 "
            "101110101 101111011 1010101101 111110111 111101111 111111011 1010111111 101101101 1011011111 1011 1011111 101111 101101 11 "
            "111101 1011011 101011 1101 111101011 10111111 11011 111011 1111 111 111111 110111111 10101 10111 101 110111 1111011 1101011 "
            "11011111 1011101 111010101 1010110111 110111011 1010110101 1011010111 1110110101").split()
assert len(VARICODE) == 128

def psk_bits(text, pre_s=1.0, post_s=0.6, baud=31.25):
    """idle reversals (0s), the text (each code + "00"), then carrier (1s)"""
    b = [0] * int(pre_s * baud)
    for ch in text:
        b += [int(c) for c in VARICODE[ord(ch) & 0x7F]] + [0, 0]
    return b + [0] * 8 + [1] * int(post_s * baud)

def psk(text, baud=31.25, fc=1000.0, snr_db=10.0, seed=9, df=0.0):
    """BPSK, a 0 = a reversal with the raised-cosine crossing over the symbol; df: a frequency error (Hz) of the transmitter"""
    r = random.Random(seed); ph = r.random() * 2 * math.pi
    bits = psk_bits(text, baud=baud); sps = FS / baud
    x = []; a_prev = 1.0; acc = 0.0
    for b in bits:
        a = a_prev if b else -a_prev
        acc += sps; n = int(acc); acc -= n
        for i in range(n):
            u = i / n
            amp = a_prev * (1 + math.cos(math.pi * u)) / 2 + a * (1 - math.cos(math.pi * u)) / 2
            x.append(amp * math.cos(ph)); ph += 2 * math.pi * (fc + df) / FS
        a_prev = a
    pad = [0.0] * int(FS * 0.5)
    return to_s16(add_noise(pad + x + pad, snr_db, seed + 1000))

PSK_TEXT = "cq cq de SQ6EMM SQ6EMM pse k\nThe quick brown fox jumps over the lazy dog 0123456789 73! QRZ?\n"

# ---------------------------------------------------------------- SSTV (the published mode timings; VIS)
# segments: (kind, channel, ms); kinds S sync 1200 Hz, P porch 1500 Hz, X scan, E Robot separator (1500 R-Y / 2300 B-Y follows),
# Q Robot 72 separators (1500 before R-Y, 2300 before B-Y)
SSTV_MODES = {
    "M1": (44, 320, 256, 1, False, 0.0, [("S", 0, 4.862), ("P", 0, 0.572), ("X", 1, 146.432), ("P", 0, 0.572), ("X", 2, 146.432), ("P", 0, 0.572), ("X", 0, 146.432), ("P", 0, 0.572)]),
    "M2": (40, 320, 256, 1, False, 0.0, [("S", 0, 4.862), ("P", 0, 0.572), ("X", 1, 73.216), ("P", 0, 0.572), ("X", 2, 73.216), ("P", 0, 0.572), ("X", 0, 73.216), ("P", 0, 0.572)]),
    "S1": (60, 320, 256, 1, False, 9.0, [("P", 0, 1.5), ("X", 1, 138.24), ("P", 0, 1.5), ("X", 2, 138.24), ("S", 0, 9.0), ("P", 0, 1.5), ("X", 0, 138.24)]),
    "S2": (56, 320, 256, 1, False, 9.0, [("P", 0, 1.5), ("X", 1, 88.064), ("P", 0, 1.5), ("X", 2, 88.064), ("S", 0, 9.0), ("P", 0, 1.5), ("X", 0, 88.064)]),
    "R36": (8, 320, 240, 1, True, 0.0, [("S", 0, 9.0), ("P", 0, 3.0), ("X", 0, 88.0), ("E", 0, 4.5), ("P", 0, 1.5), ("X", 1, 44.0)]),
    "R72": (12, 320, 240, 1, True, 0.0, [("S", 0, 9.0), ("P", 0, 3.0), ("X", 0, 138.0), ("Q", 1, 4.5), ("P", 0, 1.5), ("X", 1, 69.0), ("Q", 2, 4.5), ("P", 0, 1.5), ("X", 2, 69.0)]),
    "PD90": (99, 320, 256, 2, True, 0.0, [("S", 0, 20.0), ("P", 0, 2.08), ("X", 0, 170.24), ("X", 1, 170.24), ("X", 2, 170.24), ("X", 3, 170.24)]),
    "PD120": (95, 640, 496, 2, True, 0.0, [("S", 0, 20.0), ("P", 0, 2.08), ("X", 0, 121.6), ("X", 1, 121.6), ("X", 2, 121.6), ("X", 3, 121.6)]),
}

def test_picture(W, H):
    """the reference picture: 8 colour bars (top third), a grey ramp (middle third), a colour checkerboard (bottom); rows of RGB"""
    bars = [(255, 255, 255), (255, 255, 0), (0, 255, 255), (0, 255, 0), (255, 0, 255), (255, 0, 0), (0, 0, 255), (0, 0, 0)]
    img = []
    for y in range(H):
        row = []
        for x in range(W):
            if y < H // 3: row.append(bars[x * 8 // W])
            elif y < 2 * H // 3: v = x * 255 // (W - 1); row.append((v, v, v))
            else:
                c = ((x * 8 // W) + ((y - 2 * H // 3) * 4 // (H - 2 * H // 3))) % 2
                row.append((230, 120, 40) if c else (40, 90, 200))
        img.append(row)
    return img

def ycc(r, g, b):
    y = 0.299 * r + 0.587 * g + 0.114 * b
    return y, 128 + 0.713 * (r - y), 128 + 0.564 * (b - y)       # Y, Cr (R-Y), Cb (B-Y): the inverse of the decoder's conversion

def sstv_freqs(mode, img=None):
    """[(freq Hz, ms), ...] of a whole transmission: VIS + picture"""
    vis, W, H, rpl, yc, pre, segs = SSTV_MODES[mode]
    img = img or test_picture(W, H)
    out = [(1900, 300), (1200, 10), (1900, 300), (1200, 30)]
    par = 0
    for i in range(7):
        b = (vis >> i) & 1; par ^= b; out.append((1100 if b else 1300, 30))
    out += [(1100 if par else 1300, 30), (1200, 30)]
    if pre: out.append((1200, pre))
    lum = lambda v: 1500 + 800 * max(0.0, min(255.0, v)) / 255.0
    for line in range(H // rpl):
        rows = [img[line * rpl + k] for k in range(rpl)]
        chan = {}
        if not yc:
            for c in range(3): chan[c] = [px[c] for px in rows[0]]
        else:
            y0 = [ycc(*px) for px in rows[0]]; y1 = [ycc(*px) for px in rows[-1]]
            chan[0] = [v[0] for v in y0]; chan[3] = [v[0] for v in y1]
            chan[1] = [(a[1] + b[1]) / 2 for a, b in zip(y0, y1)]; chan[2] = [(a[2] + b[2]) / 2 for a, b in zip(y0, y1)]
            if mode == "R36" and line % 2: chan[1] = chan[2]       # Robot 36: odd lines carry B-Y
        for kind, ch, ms in segs:
            if kind == "S": out.append((1200, ms))
            elif kind == "P": out.append((1500, ms))
            elif kind == "E": out.append((2300 if line % 2 else 1500, ms))
            elif kind == "Q": out.append((1500 if ch == 1 else 2300, ms))
            else:
                px = chan[ch]; dt = ms / W
                for v in px: out.append((lum(v), dt))
    return out, img

def fm_iq(freqs, snr_db=30.0, seed=7, fs=12000, lead_s=0.5, tail_s=1.0, clock_ppm=0.0, conj=False):
    """continuous-phase tones as 12 kS/s IQ (the analytic signal: the tone above the dial; conj: below it, LSB), complex noise for
    snr_db in 2500 Hz; clock_ppm: the transmitter's clock error (all durations x (1 + ppm 1e-6))"""
    r = random.Random(seed)
    pn = 1.0 / (10 ** (snr_db / 10.0)) * fs / 2500.0
    sd = math.sqrt(pn / 2.0)
    out = []; ph = r.random() * 2 * math.pi; t = 0.0; n = 0
    def noise_only(k):
        for _ in range(k): out.append((r.gauss(0, sd), r.gauss(0, sd)))
    noise_only(int(lead_s * fs))
    k = 1.0 + clock_ppm * 1e-6
    for f, ms in freqs:
        t += ms * k / 1000.0 * fs
        w = 2 * math.pi * f / fs
        while n < t:
            q = math.sin(ph)
            out.append((math.cos(ph) + r.gauss(0, sd), (-q if conj else q) + r.gauss(0, sd))); ph += w; n += 1
    noise_only(int(tail_s * fs))
    sc = 3.0e6
    return [(int(i * sc), int(q * sc)) for i, q in out]

# ---------------------------------------------------------------- WEFAX (120 lines a minute, IOC 576; APT start 300 Hz, phasing, stop 450 Hz)
def wefax_chart(W=904, lines=160):
    """the reference chart (luminance 0..1 per pixel, W a line): a white frame, a grid every 100 pixels / 40 lines, a ramp band,
    a dark disc"""
    out = []
    for y in range(lines):
        row = []
        for x in range(W):
            v = 1.0
            if x % 100 < 3 or y % 40 < 2: v = 0.0
            if 60 <= y < 90: v = x / (W - 1)
            if (x - 600) ** 2 + (y - 120) ** 2 < 30 ** 2: v = 0.1
            if x < 6 or x >= W - 6: v = 0.0
            row.append(v)
        out.append(row)
    return out

def wefax_freqs(chart, start_s=5.0, phasing_lines=30, stop_s=5.0, ioc_tone=300.0):
    """[(freq, ms), ...]: start tone (black / white at ioc_tone), phasing lines (5 % white at the line start), the chart (each row is
    sent as one line at the full IOC 576 resolution: 1809 pixels), the stop tone (450 Hz), 3 s black"""
    out = []
    half = 1000.0 / ioc_tone / 2
    for i in range(int(start_s * ioc_tone * 2)): out.append((2300 if i % 2 == 0 else 1500, half))
    for _ in range(phasing_lines): out += [(2300, 25.0), (1500, 475.0)]
    for row in chart:
        W = len(row); dt = 500.0 / 1809
        for k in range(1809): v = row[k * W // 1809]; out.append((1500 + 800 * v, dt))
    half = 1000.0 / 450.0 / 2
    for i in range(int(stop_s * 900)): out.append((2300 if i % 2 == 0 else 1500, half))
    out.append((1500, 3000.0))
    return out

# ---------------------------------------------------------------- WAV
def write_wav_iq(path, pairs, rate=12000, div=1000):
    """IQ pairs (int32) as a stereo 16-bit WAV (I, Q), divided by div"""
    s = []
    for i, q in pairs: s += [max(-32767, min(32767, i // div)), max(-32767, min(32767, q // div))]
    with open(path, "wb") as f:
        n = len(s) * 2
        f.write(b"RIFF" + struct.pack("<I", 36 + n) + b"WAVEfmt " + struct.pack("<IHHIIHH", 16, 1, 2, rate, rate * 4, 4, 16) + b"data" + struct.pack("<I", n))
        f.write(struct.pack("<%dh" % len(s), *s))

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
        elif kind == "psk": write_wav(out, psk(PSK_TEXT, snr_db=snr, df=3.0))
        elif kind == "psk63": write_wav(out, psk(PSK_TEXT, baud=62.5, fc=1700, snr_db=snr))
        elif kind == "psk125": write_wav(out, psk(PSK_TEXT, baud=125.0, fc=1200, snr_db=snr))
        elif kind == "acars":
            p = acars_iq([acars_frame(**m) for m in ACARS_MSGS], snr_db=snr)
            write_wav_iq(out, p)
        else: sys.exit("kind?")
        print("wrote", out)
    else:
        print(__doc__)
