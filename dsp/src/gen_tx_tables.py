#!/usr/bin/env python3
"""Tables for the transmit path (src/tx.inc), written as sasm.py data (tx_tables.inc). Usage: gen_tx_tables.py OUT.inc

  TXSIN    sin(2 pi k / 1024), k = 0..1281 (1024 + 257 for cos = sin(k + 256) and the interpolation neighbour)
  TXBQ     audio band-pass sets: 20 sets (high pass x 4: 100 / 200 / 300 / 500 Hz = low cut code 0..3, low pass x 5:
           2500 / 2700 / 2800 / 2900 / 3000 Hz = high cut code 0..3 + the FM edge), set = hp * 5 + lp, each 4 biquads
           (b0 b1 b2 a1 a2; high pass 4th order Butterworth = 2 sections, low pass the same), 20 words per set
  TXSHAPE  raised-cosine edge 0.5 - 0.5 cos(pi n / 192), n = 0..192 (192 frames = 4 ms; exactly 0.0 and 1.0 at the ends)
  TXAPC    all-pass coefficients of the polyphase Hilbert pair (5 for the I path, 5 for the Q path)
  TXGMAX   speech compressor maximum gain for level 0..15 (word 40 bits 23..20): 10^(level / 10), i.e. 2 dB per step
           = 10^(2 level / 20); level 0 is "off" (the program does not use the entry)
  TXFMHP   ICOM's transmit audio high pass (4 sections, 0 dB above ~80 Hz, -50 dB at 50 Hz), data of ICOM's DM 0xB8CDA / 0xB8CEB
           [I 12e610 -> object b8a56], converted to the b0 b1 b2 a1 a2 form of bq4 (ICOM: H = g (1 + c3 z^-1 + c2 z^-2) /
           (1 - c1 z^-1 - c0 z^-2) per section, four words c0 c1 c2 c3 each; the gain is put into the first section)
  TXFMPE   ICOM's FM transmit filter = 6 dB / octave pre-emphasis, 0 dB at 1 kHz, +8.6 dB at 3 kHz, steep low pass at 3.7 kHz
           (3 sections + a pass-through one), data of DM 0xB8CEE / 0xB8CFB [I 12e7ed (TX codes 0B / 0C) -> object b8a60]
  TXCTCSS  CTCSS tone table of word 61 bits 23..16 (52 entries, index 51 = 1750 Hz): phase step per 12 kHz sample in half
           turns, f = value x 6000 Hz [I 12f403: min(index, 0x33) -> b92bc table -> b92fd; generator 12f64f]
  TXCWRF   CW envelope step per sample [I 12edcf: b8d88 + 4 x (word 13 >= 0xB69E0) + word 22 bits 5..4] (8 words), then the
           fall steps [I b8d90 + word 22 bits 5..4] (4 words)
  TXSTRISE side tone envelope step per 8 kHz sample [I 12a53b..12a572: b450c + word 22 bits 5..4]: 2 / 4 / 6 / 8 ms
  TXLAW    256 entries, word 58 byte 2: v < 100: 10^(0.02 v - 2), v >= 100: 10^(0.01 v - 1) [I 128dd8, 130b6b]
  TXLPF    (23U) SSB transmit low pass AFTER the 23S limiter (src/tx.inc tr_lpf): 2 sets of 4 sections (b0 b1 b2 a1 a2, the bq4 form),
           set 0 = upper edge 2400 Hz, set 1 = 2100 Hz. Each a 7th-order elliptic (Cauer) low pass, 0.2 dB pass-band ripple, 60 dB
           stop band, designed here in closed form (Orfanidis, "Lecture notes on elliptic filter design": Landen descending
           transformations for cd / sn, the degree equation for k at N = 7) and mapped by the bilinear transform with the edge pre-warped;
           sections ordered by rising pole Q, the real pole first, each unity at DC (odd order: the pass-band peak is 0 dB exactly, so
           the filter never raises a level the limiter has set). The generator stops unless the float32 coefficients meet the mask:
           pass band 0..edge within 0 / -0.25 dB, <= -40 dB at 3.0 kHz, <= -50 dB from 3.5 kHz to 24 kHz.
  TXCSH    (27E) the CESSB gain window of src/cessb.inc: CS_K = 16 Hann taps sin^2(pi (s + 0.5) / 16), normalized so that their float32
           sum is at most 1.0 (the CESSB bound needs it), at 0xB3EA0
The Hilbert pair is the closed-form elliptic half-band design of the polyphase IIR kind (Valenzuela / Constantinides,
as used by the HIIR library: nome q from the transition width, coefficient index c: a_c = (1 - x) / (1 + x) with
x = sqrt((1 - w^2 k)(1 - w^2 / k)) / (1 + w^2), w = q^(1/4) sum (-1)^m q^(m(m+1)) sin((2m+1) c pi / N) /
(1/2 + sum (-1)^m q^(m^2) cos(2 m c pi / N))), N = 2 n + 1 = 21. The half-band low pass A0(z^2) + z^-1 A1(z^2) becomes an analytic
filter pair when z^-2 is replaced by -z^-2 (a modulation by fs / 4): I = A0'(x), Q = z^-1 A1'(x), each section
y[n] = a (v[n] + y[n-2]) - v[n-2], n = 10 coefficients, even indices to the I path, odd to the Q path. The residual
(unwanted side band) is checked here, at generation time: the generator stops when it is worse than 55 dB between
60 Hz and 8 kHz."""
import cmath
import math
import sys

FS = 48000.0
SIN_ADDR, BQ_ADDR, SHAPE_ADDR, APC_ADDR, GMAX_ADDR = 0xB3400, 0xB3A00, 0xB3C00, 0xB3D00, 0xB3D20
FMHP_ADDR, FMPE_ADDR, CTCSS_ADDR, CWRF_ADDR, STRISE_ADDR, LAW_ADDR = 0xB3E00, 0xB3E14, 0xB3E40, 0xB3E80, 0xB3E90, 0xB3F00
LPF_ADDR = 0xB3D30                # (23U) 40 words (free between TXGMAX 0xB3D20..2F and TXFMHP 0xB3E00)
CSH_ADDR = 0xB3EA0                # (27E) CESSB gain window, CS_K words (free between TXSTRISE 0xB3E90..93 and TXLAW 0xB3F00)
CS_K = 16                         # (27E) = src/cessb.inc CS_K: gain points per window (one point per CS_B = 8 frames)
LPF_EDGES = [2400, 2100]          # set 0, set 1
LPF_N, LPF_AP, LPF_AS = 7, 0.2, 60.0
# (23W) equalizer sections, 21 gains (-10..+10 dB, index = gain + 10) x 5 words (b0 b1 b2 a1 a2) each; free words 0xB3140..0xB32FF
EQ_ADDR = {"TXEQLS": 0xB3140, "TXEQPK": 0xB31B0, "TXEQHS": 0xB3220, "RXEQHS": 0xB3290}
EQ_DEF = {"TXEQLS": ("ls", 200.0), "TXEQPK": ("pk", 1000.0), "TXEQHS": ("hs", 2000.0), "RXEQHS": ("hs", 2500.0)}
EQ_Q = 1.0
HP = [100, 200, 300, 500]
LP = [2500, 2700, 2800, 2900, 3000]
NAP = 10                          # all-pass coefficients (5 + 5)
TBW = 0.002                       # transition width as a fraction of fs: the Hilbert pair works from about 50 Hz up
EDGE = 192                        # raised-cosine edge length in frames (4 ms at 48 kHz)


def ap_coefs(n, tbw):
    k = math.tan((1 - tbw * 2) * math.pi / 4) ** 2
    kk = (1 - k * k) ** 0.25
    e = 0.5 * (1 - kk) / (1 + kk)
    e4 = e ** 4
    q = e * (1 + e4 * (2 + e4 * (15 + 150 * e4)))
    order = n * 2 + 1
    out = []
    for idx in range(n):
        c = idx + 1
        num, i, j = 0.0, 0, 1
        while True:
            t = q ** (i * (i + 1)) * math.sin((i * 2 + 1) * c * math.pi / order) * j
            num += t
            j, i = -j, i + 1
            if abs(t) <= 1e-100:
                break
        num *= q ** 0.25
        den, i, j = 0.0, 1, -1
        while True:
            t = q ** (i * i) * math.cos(i * 2 * c * math.pi / order) * j
            den += t
            j, i = -j, i + 1
            if abs(t) <= 1e-100:
                break
        den += 0.5
        ww = num / den
        wwsq = ww * ww
        x = math.sqrt((1 - wwsq * k) * (1 - wwsq / k)) / (1 + wwsq)
        out.append((1 - x) / (1 + x))
    return out


def hilbert_suppression(c0, c1, f):
    """unwanted / wanted side band in dB of I + jQ at audio frequency f (float32 coefficients)"""
    w = 2 * math.pi * f / FS
    z = cmath.exp(-1j * w)
    z2 = -z * z
    p0 = p1 = 1.0
    for a in c0:
        p0 *= (a + z2) / (1 + a * z2)
    for a in c1:
        p1 *= (a + z2) / (1 + a * z2)
    r = z * p1 / p0
    return 20 * math.log10(max(abs(1 - 1j * r), 1e-12) / abs(1 + 1j * r))


def f32(x):
    import struct
    return struct.unpack("<f", struct.pack("<f", x))[0]


# ICOM's data words (DM 0xB8CDA..., read from the initialised blocks of the program, bit patterns of float32)
ICOM_HP = [0xbf7ef54d, 0x3fff777d, 0x3f800000, 0xbfffff15, 0xbf7b018e, 0x3ffd7bea, 0x3f800000, 0xbfffffd6,
           0xbf7ef54d, 0x3fff777d, 0x3f800000, 0xbfffff15, 0xbf7b018e, 0x3ffd7bea, 0x3f800000, 0xbfffffd6]
ICOM_HP_GAIN = 0x3f771f25
ICOM_FM = [0xbf61573b, 0x3fd76fed, 0xbf800000, 0x27300000, 0xbf313adb, 0x3fcba45d, 0x3f800000, 0xbf2bc8fc,
           0xbec62ae9, 0x3fa3956a, 0x3f800000, 0x3e6ec74c]
ICOM_FM_GAIN = 0x3b3d0e2d
ICOM_CTCSS = [0x3c36f465, 0x3c3d3c36, 0x3c4455be, 0x3c4b295f, 0x3c5242e6, 0x3c59a256, 0x3c6147ae, 0x3c6932ed, 0x3c71a9fc,
              0x3c79db23, 0x3c816f00, 0x3c84fbc4, 0x3c888889, 0x3c8d4fdf, 0x3c925d1e, 0x3c976a5c, 0x3c9cbd82, 0x3ca2339c,
              0x3ca7ef9e, 0x3cadce93, 0x3cb3f371, 0x3cba5e35, 0x3cc0ebee, 0x3cc79c9b, 0x3ccccccd, 0x3cceb623, 0x3cd5f29f,
              0x3cda2e26, 0x3cdd7502, 0x3ce1f671, 0x3ce53d4e, 0x3ce9e1b1, 0x3ced4b81, 0x3cf212d7, 0x3cf59f9b, 0x3cfa89e6,
              0x3cfe399e, 0x3d01a36e, 0x3d039e3e, 0x3d063657, 0x3d083127, 0x3d0aec34, 0x3d0cf87e, 0x3d0fd67f, 0x3d14e3bd,
              0x3d1a13ef, 0x3d1c6620, 0x3d1f788f, 0x3d25119d, 0x3d2adf19, 0x3d2d7732, 0x3e955555]
ICOM_CW_RISE = [0x3b7966a0, 0x3b3b0cf7, 0x3af966a0, 0x3abb0cf7, 0x3b26446b, 0x3b15a3fa, 0x3af966a0, 0x3abb0cf7]
ICOM_CW_FALL = [0x3c2aaaaa, 0x3baaaaaa, 0x3b638e39, 0x3b2aaaaa]
ICOM_ST_RISE = [0x3d800000, 0x3d000000, 0x3caaaaab, 0x3c800000]


def bits(w):
    import struct
    return struct.unpack("<f", struct.pack("<I", w))[0]


def icom_sections(words, gain, n):
    """ICOM section list (c0 c1 c2 c3) x n, gain -> bq4 sets of 4 sections (b0 b1 b2 a1 a2); a pass-through section pads"""
    out = []
    for i in range(n):
        c0, c1, c2, c3 = [bits(w) for w in words[4 * i:4 * i + 4]]
        g = bits(gain) if i == 0 else 1.0
        out += [g, g * c3, g * c2, -c1, -c0]
    while len(out) < 20:
        out += [1.0, 0.0, 0.0, 0.0, 0.0]
    return out


def biquad(kind, fc, q):
    """RBJ cookbook (bilinear transform, pre-warped), a0 = 1: b0 b1 b2 a1 a2"""
    w = 2 * math.pi * fc / FS
    cw, sw = math.cos(w), math.sin(w)
    al = sw / (2 * q)
    a0 = 1 + al
    if kind == "lp":
        b0, b1, b2 = (1 - cw) / 2, 1 - cw, (1 - cw) / 2
    else:
        b0, b1, b2 = (1 + cw) / 2, -(1 + cw), (1 + cw) / 2
    return [b0 / a0, b1 / a0, b2 / a0, -2 * cw / a0, (1 - al) / a0]


def eq_section(kind, f0, gdb):
    """(23W) RBJ cookbook equalizer section, a0 = 1: b0 b1 b2 a1 a2. ls / hs = shelf with S = 1 (f0 = the half-gain point),
    pk = peaking with Q = EQ_Q (f0 = the centre, full gain there). 0 dB = exactly the identity section (1, 0, 0, 0, 0)."""
    if gdb == 0:
        return [1.0, 0.0, 0.0, 0.0, 0.0]
    A = 10 ** (gdb / 40.0)
    w = 2 * math.pi * f0 / FS
    cw, sw = math.cos(w), math.sin(w)
    if kind == "pk":
        al = sw / (2 * EQ_Q)
        b0, b1, b2, a0, a1, a2 = 1 + al * A, -2 * cw, 1 - al * A, 1 + al / A, -2 * cw, 1 - al / A
    else:
        al = sw / 2 * math.sqrt(2.0)                # S = 1
        sa = 2 * math.sqrt(A) * al
        if kind == "ls":
            b0, b1, b2 = A * ((A + 1) - (A - 1) * cw + sa), 2 * A * ((A - 1) - (A + 1) * cw), A * ((A + 1) - (A - 1) * cw - sa)
            a0, a1, a2 = (A + 1) + (A - 1) * cw + sa, -2 * ((A - 1) + (A + 1) * cw), (A + 1) + (A - 1) * cw - sa
        else:
            b0, b1, b2 = A * ((A + 1) + (A - 1) * cw + sa), -2 * A * ((A - 1) + (A + 1) * cw), A * ((A + 1) + (A - 1) * cw - sa)
            a0, a1, a2 = (A + 1) - (A - 1) * cw + sa, 2 * ((A - 1) - (A + 1) * cw), (A + 1) - (A - 1) * cw - sa
    return [b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0]


def sec_db(s, f):
    z = cmath.exp(-2j * math.pi * f / FS)
    return 20 * math.log10(abs((s[0] + s[1] * z + s[2] * z * z) / (1 + s[3] * z + s[4] * z * z)))


# ---- (23U) elliptic low pass (closed form, Orfanidis; no library) ----------------------------------------------------------------
def landen(k, m=8):
    """descending Landen moduli k_1 .. k_m of k"""
    v = []
    for _ in range(m):
        k = (k / (1 + math.sqrt(1 - k * k))) ** 2
        v.append(k)
    return v


def cde(u, k):
    """cd(u K, k) for complex u"""
    w = cmath.cos(u * math.pi / 2)
    for x in reversed(landen(k)):
        w = (1 + x) * w / (1 + x * w * w)
    return w


def sne(u, k):
    """sn(u K, k) for complex u"""
    w = cmath.sin(u * math.pi / 2)
    for x in reversed(landen(k)):
        w = (1 + x) * w / (1 + x * w * w)
    return w


def asne(w, k):
    """u with sn(u K, k) = w (complex)"""
    v = landen(k)
    for n in range(len(v)):
        v1 = k if n == 0 else v[n - 1]
        w = w / (1 + cmath.sqrt(1 - w * w * v1 * v1)) * 2 / (1 + v[n])
    return 2 / math.pi * cmath.asin(w)


def ellip_lp(n, ap, ast, fp):
    """digital elliptic low pass of odd order n, pass-band ripple ap dB, stop band ast dB, pass-band edge fp Hz ->
    (sections [b0 b1 b2 a1 a2] (the real pole first, then by rising Q; each unity at DC), stop-band edge in Hz)"""
    ep = math.sqrt(10 ** (ap / 10) - 1)
    k1 = ep / math.sqrt(10 ** (ast / 10) - 1)
    k1p = math.sqrt(1 - k1 * k1)
    kp = k1p ** n                                     # degree equation: k for this n, k1 (the stop band then starts at wp / k)
    for i in range(1, n // 2 + 1):
        kp *= sne((2 * i - 1) / n, k1p).real ** 4
    k = math.sqrt(1 - kp * kp)
    wp = math.tan(math.pi * fp / FS)                  # pre-warped edge (bilinear s = (1 - z^-1) / (1 + z^-1))
    v0 = -1j * asne(1j / ep, k1) / n
    pairs = []
    for i in range(1, n // 2 + 1):
        ui = (2 * i - 1) / n
        pairs.append((wp * 1j / (k * cde(ui, k)), wp * 1j * cde(ui - 1j * v0, k)))
    bz = lambda s: (1 + s) / (1 - s)
    secs = []
    p0 = bz(wp * 1j * sne(1j * v0, k)).real           # the real pole (odd n): zero at z = -1
    g = (1 - p0) / 2.0
    secs.append([g, g, 0.0, -p0, 0.0])
    for z, p in sorted(pairs, key=lambda t: -t[1].real / abs(t[1]), reverse=True):   # damping zeta falling = Q rising
        zd, pd = bz(z), bz(p)
        b1, b2, a1, a2 = -2 * zd.real, abs(zd) ** 2, -2 * pd.real, abs(pd) ** 2
        g = (1 + a1 + a2) / (1 + b1 + b2)
        secs.append([g, g * b1, g * b2, a1, a2])
    return secs, math.atan(wp / k) * FS / math.pi


def lpf_db(secs, f):
    z1 = cmath.exp(-2j * math.pi * f / FS)
    h = 1.0
    for b0, b1, b2, a1, a2 in secs:
        h *= (b0 + b1 * z1 + b2 * z1 * z1) / (1 + a1 * z1 + a2 * z1 * z1)
    return 20 * math.log10(max(abs(h), 1e-15))


def main():
    out = sys.argv[1]
    lpf, lpf_txt = [], []
    for fe in LPF_EDGES:
        secs, fsb = ellip_lp(LPF_N, LPF_AP, LPF_AS, fe)
        secs = [[f32(c) for c in s] for s in secs]    # the mask is checked on the coefficients the DSP gets
        pb = [lpf_db(secs, f) for f in range(0, fe + 1, 5)]
        a30, sb = lpf_db(secs, 3000.0), max(lpf_db(secs, f) for f in range(3500, 24000, 5))
        if not (max(pb) <= 0.001 and min(pb) >= -0.25 and a30 <= -40.0 and sb <= -50.0):
            sys.exit("gen_tx_tables: low pass %d Hz misses the mask: pass band %.3f..%.3f dB, 3 kHz %.1f dB, >= 3.5 kHz %.1f dB" % (fe, min(pb), max(pb), a30, sb))
        lpf += [c for s in secs for c in s]
        lpf_txt.append("%d Hz: stop band from %.0f Hz, 3.0 kHz %.1f dB, >= 3.5 kHz %.1f dB, ripple %.2f dB" % (fe, fsb, a30, sb, -min(pb)))
    co = [f32(a) for a in ap_coefs(NAP, TBW)]
    c0, c1 = co[0::2], co[1::2]
    worst = max(hilbert_suppression(c0, c1, f) for f in [60 * 1.12 ** k for k in range(0, 40)] if f < 8000)
    if worst > -55:
        sys.exit("gen_tx_tables: Hilbert pair too poor (%.1f dB)" % worst)
    qs = [1 / (2 * math.cos(math.radians(22.5))), 1 / (2 * math.cos(math.radians(67.5)))]   # 4th order Butterworth
    L = ["# generated by src/gen_tx_tables.py: do not edit (Hilbert pair: worst unwanted side band %.1f dB, 60 Hz .. 8 kHz)" % worst,
         ".equ TXSIN, 0x%X" % SIN_ADDR, ".equ TXBQ, 0x%X" % BQ_ADDR, ".equ TXSHAPE, 0x%X" % SHAPE_ADDR,
         ".equ TXAPC, 0x%X" % APC_ADDR, ".equ TXGMAX, 0x%X" % GMAX_ADDR, ".equ TXEDGE, %d" % EDGE,
         ".equ TXFMHP, 0x%X" % FMHP_ADDR, ".equ TXFMPE, 0x%X" % FMPE_ADDR, ".equ TXCTCSS, 0x%X" % CTCSS_ADDR,
         ".equ TXCWRF, 0x%X" % CWRF_ADDR, ".equ TXSTRISE, 0x%X" % STRISE_ADDR, ".equ TXLAW, 0x%X" % LAW_ADDR,
         "# (23U) TXLPF: 7th-order elliptic low passes, set 0 / 1: " + "; ".join(lpf_txt),
         ".equ TXLPF, 0x%X" % LPF_ADDR, ".equ TXLPF21, 0x%X" % (LPF_ADDR + 20)]

    def block(addr, vals):
        L.append(".data 0x%X" % addr)
        for i in range(0, len(vals), 8):
            L.append(".float " + ", ".join(repr(f32(v)) if abs(v) > 1e-30 else "0.0" for v in vals[i:i + 8]))
    block(SIN_ADDR, [math.sin(2 * math.pi * k / 1024) if k % 512 else 0.0 for k in range(1282)])
    bq = []
    for hp in HP:
        for lp in LP:
            for q in qs:
                bq += biquad("hp", hp, q)
            for q in qs:
                bq += biquad("lp", lp, q)
    block(BQ_ADDR, bq)
    block(SHAPE_ADDR, [0.5 - 0.5 * math.cos(math.pi * n / EDGE) for n in range(EDGE + 1)])
    block(APC_ADDR, c0 + c1)
    block(GMAX_ADDR, [10 ** (lv / 10.0) for lv in range(16)])
    block(LPF_ADDR, lpf)
    block(FMHP_ADDR, icom_sections(ICOM_HP, ICOM_HP_GAIN, 4))
    block(FMPE_ADDR, icom_sections(ICOM_FM, ICOM_FM_GAIN, 3))
    block(CTCSS_ADDR, [bits(w) for w in ICOM_CTCSS])
    block(CWRF_ADDR, [bits(w) for w in ICOM_CW_RISE + ICOM_CW_FALL])
    block(STRISE_ADDR, [bits(w) for w in ICOM_ST_RISE])
    block(LAW_ADDR, [10 ** (0.02 * v - 2) if v < 100 else 10 ** (0.01 * v - 1) for v in range(256)])
    # (27E) CESSB: the smoothing window of the gain points (src/cessb.inc), Hann sin^2(pi (s + 0.5) / K), non-negative and summing to AT
    # MOST 1.0 in float32 (the CESSB bound |z| <= C needs sum <= 1: every point the window adds is already <= the block's own bound)
    h = [math.sin(math.pi * (s + 0.5) / CS_K) ** 2 for s in range(CS_K)]
    h = [f32(v / sum(h)) for v in h]
    while sum(h) > 1.0:
        h = [f32(v * (1.0 - 2.0 ** -23)) for v in h]
    if min(h) <= 0.0 or abs(sum(h) - 1.0) > 1e-5:
        sys.exit("gen_tx_tables: CESSB window sum %.9f" % sum(h))
    L.append("# (27E) TXCSH: CESSB gain window, %d Hann taps (sum %.9f)" % (CS_K, sum(h)))
    L[1:1] = [".equ TXCSH, 0x%X" % CSH_ADDR]
    block(CSH_ADDR, h)
    # (23W) equalizer tables: the generator stops unless every float32 section is stable and meets its design point
    L.append("# (23W) equalizer sections: 21 rows (index = gain dB + 10) of b0 b1 b2 a1 a2; ls / hs RBJ shelf S = 1 (f0 = half gain),"
             " pk RBJ peaking Q = %.1f; row 10 = identity" % EQ_Q)
    for name in ("TXEQLS", "TXEQPK", "TXEQHS", "RXEQHS"):
        kind, f0 = EQ_DEF[name]
        rows = []
        for g in range(-10, 11):
            s = [f32(c) for c in eq_section(kind, f0, g)]
            r1, r2 = (-s[3] + cmath.sqrt(s[3] * s[3] - 4 * s[4])) / 2, (-s[3] - cmath.sqrt(s[3] * s[3] - 4 * s[4])) / 2
            if max(abs(r1), abs(r2)) >= 0.9999:
                sys.exit("gen_tx_tables: %s %d dB unstable" % (name, g))
            if kind == "pk":
                chk = [(f0, g, 0.05)]
            elif kind == "ls":
                chk = [(f0, g / 2.0, 0.1), (10.0, g, 0.3)]
            else:
                chk = [(f0, g / 2.0, 0.1), (20000.0, g, 0.6)]
            for f, want, tol in chk:
                if abs(sec_db(s, f) - want) > tol:
                    sys.exit("gen_tx_tables: %s %d dB: %.3f dB at %.0f Hz, want %.2f" % (name, g, sec_db(s, f), f, want))
            rows += s
        L[1:1] = [".equ %s, 0x%X" % (name, EQ_ADDR[name])]
        block(EQ_ADDR[name], rows)
    open(out, "w").write("\n".join(L) + "\n")


main()
