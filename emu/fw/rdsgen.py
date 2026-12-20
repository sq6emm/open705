"""RDS test signal for the product-firmware suites (20261218v33): what our FPGA OWN19T + the IF-DSP's stream mode 2 deliver in WFM,
the RDS subcarrier at complex baseband, 12 kS/s int32 pairs (I, Q). Own encoder (IEC 62106: check word = info x^10 mod
g(x), g = x^10 + x^8 + x^7 + x^5 + x^4 + x^3 + 1, plus the offset word), differential coding, bi-phase symbols smoothed by a
5-tap moving average, a fixed carrier phase. Pure Python (no numpy in the emulator container).

  pairs(station, seconds, amp=0.02, phase=0.9, seed=1, noise=0.0) -> [(i, q), ...]
  STATION: the default station (PI 3201, PTY 10, PS "OPEN705 ", a RadioText, CT 2026-12-18 21:45 UTC + 1 h)"""
import math
import random

OFS = {"A": 0x0FC, "B": 0x198, "C": 0x168, "Cp": 0x350, "D": 0x1B4}
STATION = dict(pi=0x3201, pty=10, tp=1, ps="OPEN705 ", rt="open705 WFM: RDS on the IC-705", ct=(61392, 21, 45, 2))


def check10(info):
    v = info << 10
    for b in range(25, 9, -1):
        if v >> b & 1:
            v ^= 0x5B9 << (b - 10)
    return v & 0x3FF


def block(info, ofs):
    return [(info << 10 | (check10(info) ^ OFS[ofs])) >> k & 1 for k in range(25, -1, -1)]


def cycle(st):
    pi, base = st["pi"], st["tp"] << 10 | st["pty"] << 5
    g = lambda b, c, d: block(pi, "A") + block(b, "B") + block(c, "C") + block(d, "D")
    bits = []
    for s in range(4):
        bits += g(base | s, 0xE0CD, ord(st["ps"][2 * s]) << 8 | ord(st["ps"][2 * s + 1]))
    t = (st["rt"] + "\r").ljust(4 * ((len(st["rt"]) + 4) // 4))
    for s in range(len(t) // 4):
        p = t[4 * s:4 * s + 4]
        bits += g(0x2000 | base | s, ord(p[0]) << 8 | ord(p[1]), ord(p[2]) << 8 | ord(p[3]))
    if st.get("ct"):
        mjd, h, m, off = st["ct"]
        bits += g(0x4000 | base | (mjd >> 15) & 3, (mjd & 0x7FFF) << 1 | (h >> 4) & 1, (h & 15) << 12 | m << 6 | off)
    return bits


def pairs(st=STATION, seconds=5.0, amp=0.02, phase=0.9, seed=1, noise=0.0):
    n = int(seconds * 12000)
    bits = []
    while len(bits) < n * 1187.5 / 12000 + 10:
        bits += cycle(st)
    x, e, last = [], 0, -1
    for i in range(n):
        tb = i * 1187.5 / 12000.0
        k = int(tb)
        while last < k:
            last += 1
            e ^= bits[last]
        x.append((1.0 if e else -1.0) * (1.0 if tb - k < 0.5 else -1.0))
    rng = random.Random(seed)
    c, s = amp * math.cos(phase) * 2 ** 31, amp * math.sin(phase) * 2 ** 31
    out = []
    for i in range(n):
        y = sum(x[max(0, i - j)] for j in range(5)) / 5.0
        ni = noise * rng.gauss(0, 1) * 2 ** 31 if noise else 0.0
        nq = noise * rng.gauss(0, 1) * 2 ** 31 if noise else 0.0
        out.append((int(round(y * c + ni)), int(round(y * s + nq))))
    return out
