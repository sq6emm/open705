"""Bit-accurate reference model of the IC521 open FPGA design (fpga/rtl).

Every function computes exactly what the RTL computes, sample by sample, with Python/numpy
integers. Constants mirror fpga/rtl/ic705_params.vh (checked by gen_tables.py, which writes
both the ROM files and a generated copy of the constants).

Arithmetic conventions (shared with the RTL):
  >>  is an arithmetic (floor) shift;  rnd(x, s) = (x + 2**(s-1)) >> s
  sat(x, w) clamps to a w-bit two's complement range
"""
import numpy as np

FS = 64_512_000            # ADC / system clock, Hz (X411 TCXO)
FRAME = 1344               # clk_sys per FRM (48 kHz)
BCLK_DIV = 21              # BCLK = 3.072 MHz = 64 fs: 2 x 32-bit I2S slots per frame
MCLK_MUL, MCLK_DIV = 4, 21 # MCLK = FS * 4 / 21 = 12.288 MHz = 256 fs (FPGA PLL)
MCLK = FS * MCLK_MUL // MCLK_DIV
# IF-DSP clock (ADSP-21478, PMCTL as Icom's program leaves it: PLLM 20, PLLD /2, INDIV 0)
SHARC_PLLM, SHARC_PLLD = 20, 2
SHARC_VCO = 2 * SHARC_PLLM * MCLK            # 491.52 MHz
SHARC_CCLK = SHARC_VCO // SHARC_PLLD         # 245.76 MHz

# NCO
NCO_PHASE_W = 32
NCO_LUT_AW = 10            # quarter-wave entries = 1024 -> 4096 per cycle
NCO_AMP = 130900           # peak of the 18-bit sin/cos
NCO_KPI = 51472            # round(2*pi * 2**13)

# hz -> phase increment
HZ2INC_K = round(2**56 / FS)

# chains: (cic R, cic register growth bits, fir taps, fir decimation, fir out shift, out width)
CIC_N = 5
RX = dict(R=168, G=37, NT=256, D=8, SH=11, OW=24)
SC = dict(R=21, G=22, N2=10, DMAX=320, W2=102, PRE=5, OW=24, NBURST=2048, PERIOD=1600)
WF = dict(R=42, G=27, NT=128, D=4, SH=19, OW=16)
WA = dict(NT=256, D=8, SH=11, OW=24)       # WFM audio FIR 384 kS/s -> 48 kS/s
# 20261218 (OWN19): the RDS subcarrier. The discriminator output (MPX, 384 kS/s) x exp(-j 2 pi 57/384 n) (57 / 384 = 19 / 128:
# a 128-entry cos / sin table stepped by 19), FIR 256 taps /8 (2.5 kHz pass, 8 kHz stop) x 2^(17 - SH) -> 48 kS/s complex,
# sent on DFR_RXIF instead of the receiver IQ while the demodulator byte (opcode 22 byte 2) is WFM 0x0F
RD = dict(NT=256, D=8, SH=9, OW=24, STEP=19, N=128, AMP=131071, MSH=17, MODE=0x0F)
DISC_K = 1311                              # audio18 = rnd(dphase24 * 1311, 16)
CORDIC_IT = 18
TX = dict(IN_SH=6, R=168, NT=256, L=8, FIR_SH=16, CIC_W=50, CIC_SH=30, DAC_W=12, DAC_SH=21)   # DAC_SH 21 (2026-12-15): +12.04 dB DAC level vs 23, 630 m drive (radio: SH4 equivalent = ICOM level)
SC_TRIG = 0x7FFFFF                         # scope link control values (both halves of a pair)
SC_FILL = 0x800000
SC_CLAMP = 0x7FFFFE
MIX_SH = 15
DW = 18                    # datapath width between blocks


def rnd(x, s):
    return (x + (1 << (s - 1))) >> s


def sat(x, w):
    lo, hi = -(1 << (w - 1)), (1 << (w - 1)) - 1
    return np.clip(x, lo, hi)


def wrap(x, w):
    """Reduce int64 array/ints modulo 2**w into the signed range."""
    m = (1 << w) - 1
    x = np.asarray(x, dtype=np.int64) & m
    return np.where(x >= (1 << (w - 1)), x - (1 << w), x)


# ------------------------------------------------------------------ NCO
def nco_table():
    k = np.arange(1 << NCO_LUT_AW)
    return np.round(NCO_AMP * np.sin(2 * np.pi * (k + 0.5) / (4 << NCO_LUT_AW))).astype(np.int64)


_TAB = nco_table()


def _sin_coarse(m):
    """m: 12-bit phase index (array). Value of sin at (m + 0.5) * 2pi/4096."""
    q = (m >> NCO_LUT_AW) & 3
    k = m & ((1 << NCO_LUT_AW) - 1)
    mir = (q & 1) == 1
    v = _TAB[np.where(mir, (1 << NCO_LUT_AW) - 1 - k, k)]
    return np.where(q >= 2, -v, v)


def nco_from_phase(ph):
    """ph: uint32 phases (int64 array). Returns (cos, sin) 18-bit, bit-exact with nco.v."""
    ph = np.asarray(ph, dtype=np.int64) & 0xFFFFFFFF
    m = ph >> 20                                  # 12 bits
    frac = (ph >> 10) & 0x3FF
    d = frac - 512                                # -512..511
    s0 = _sin_coarse(m)
    c0 = _sin_coarse((m + (1 << NCO_LUT_AW)) & 0xFFF)
    ts = (c0 * d) >> 10                           # for sin: + delta*cos
    tc = (s0 * d) >> 10                           # for cos: - delta*sin
    s = s0 + rnd(ts * NCO_KPI, 25)
    c = c0 - rnd(tc * NCO_KPI, 25)
    return c, s


def nco(inc, n, ph0=0):
    ph = (ph0 + np.arange(n, dtype=np.int64) * (inc & 0xFFFFFFFF)) & 0xFFFFFFFF
    return nco_from_phase(ph)


def hz2inc(f):
    """Signed Hz -> 32-bit phase increment, as hz2inc.v (round half up of f*K/2^24)."""
    p = abs(int(f)) * HZ2INC_K
    r = (p + (1 << 23)) >> 24
    if f < 0:
        r = -r
    return r & 0xFFFFFFFF


# ------------------------------------------------------------------ CIC
def cic_dec(x, R, G):
    """x: 18-bit samples. Returns the R-decimated output rnd(acc, G), 18-bit (no saturation
    needed: the gain R^5/2^G <= 1)."""
    W = DW + G
    y = np.asarray(x, dtype=np.int64)
    for _ in range(CIC_N):
        y = np.cumsum(y)                          # int64 wraps mod 2^64 like the RTL mod 2^W
    y = y[R - 1::R]
    for _ in range(CIC_N):
        y = y - np.concatenate(([0], y[:-1]))
    y = wrap(y, W)
    return rnd(y, G)


def cic_int(x, R, W, SH):
    """Interpolating CIC: combs at the low rate, zero-stuff, integrators at the high rate."""
    y = np.asarray(x, dtype=np.int64)
    for _ in range(CIC_N):
        y = y - np.concatenate(([0], y[:-1]))
    u = np.zeros(len(y) * R, dtype=np.int64)
    u[::R] = y
    for _ in range(CIC_N):
        u = np.cumsum(u)
    u = wrap(u, W)
    return u >> SH


# ------------------------------------------------------------------ FIR
def fir_dec(x, h, D, SH, OW):
    """y[m] = sum_k h[k] x[mD + D-1 - k], x[<0] = 0; rnd >> SH, saturate to OW bits."""
    x = np.asarray(x, dtype=np.int64)
    h = np.asarray(h, dtype=np.int64)
    full = np.convolve(x, h)[:len(x)]
    y = full[D - 1::D]
    return sat(rnd(y, SH), OW)


def fir_int(x, h, L, SH, OW):
    """Zero-stuff by L then filter; y[n] = sum_j h[p + L j] x[m - j], n = mL + p."""
    x = np.asarray(x, dtype=np.int64)
    u = np.zeros(len(x) * L, dtype=np.int64)
    u[::L] = x
    y = np.convolve(u, np.asarray(h, dtype=np.int64))[:len(u)]
    return sat(rnd(y, SH), OW)


# ------------------------------------------------------------------ chains
def mixer_down(x, c, s):
    x = np.asarray(x, dtype=np.int64)
    i = rnd(x * c, MIX_SH)
    q = rnd(-x * s, MIX_SH)
    return i, q


def ddc(x, inc, cfg, h):
    c, s = nco(inc, len(x))
    i, q = mixer_down(x, c, s)
    i = cic_dec(i, cfg['R'], cfg['G'])
    q = cic_dec(q, cfg['R'], cfg['G'])
    return fir_dec(i, h, cfg['D'], cfg['SH'], cfg['OW']), fir_dec(q, h, cfg['D'], cfg['SH'], cfg['OW'])


def duc(i24, q24, inc, h):
    """48 kS/s 24-bit IQ -> 12-bit DAC words (two's complement) at fs. The input is x4
    (sat18(in >> 4)): |z| = 0.25 of the link's full scale is Icom's full drive."""
    i = sat(np.asarray(i24, dtype=np.int64) >> TX['IN_SH'], DW)
    q = sat(np.asarray(q24, dtype=np.int64) >> TX['IN_SH'], DW)
    i = fir_int(i, h, TX['L'], TX['FIR_SH'], DW)
    q = fir_int(q, h, TX['L'], TX['FIR_SH'], DW)
    i = cic_int(i, TX['R'], TX['CIC_W'], TX['CIC_SH'])
    q = cic_int(q, TX['R'], TX['CIC_W'], TX['CIC_SH'])
    c, s = nco(inc, len(i))
    return sat(rnd(i * c - q * s, TX['DAC_SH']), TX['DAC_W'])


# ------------------------------------------------------------------ FP link
def fplink_bits(word):
    """USART1 sync, LSB first per byte, bytes big-endian. Returns the 32 data bits in wire order."""
    b = word.to_bytes(4, 'big')
    return [(byte >> j) & 1 for byte in b for j in range(8)]


def fplink_decode(bits):
    if len(bits) != 32:
        return None
    w = 0
    for i in range(4):
        byte = sum(bits[8 * i + j] << j for j in range(8))
        w = (w << 8) | byte
    return w


# ------------------------------------------------------------------ band scope
def sc_decimation(span_khz):
    """D = trunc(1536 / span_kHz) as the CPU sends it in opcode 0x31 (and the DSP recomputes)."""
    return max(1, int(1536 // max(1, span_khz)))


def sc_fs(d):
    return 3_072_000.0 / d


def sc_shift(d):
    """Shift of the CIC10 = round(10 log2 D) (ROM sc_shift.hex; the CPU sends this + 18 in 0x31
    bits 15..9 and the DSP corrects the residual)."""
    return int(np.floor(10 * np.log2(max(1, d)) + 0.5))


def cic_var(xi, xq, d, sh, N=10, PRE=5):
    """Order-N CIC, decimation d, out = clamp(rnd(y * 2^PRE, sh), +-0x7FFFFE). Exact integers
    (Python objects): the RTL's W-bit wrap-around arithmetic gives the same result."""
    out = []
    for x in (xi, xq):
        y = np.array([int(v) for v in x], dtype=object)
        for _ in range(N):
            y = np.cumsum(y)
        y = y[d - 1::d]
        for _ in range(N):
            y = y - np.concatenate((np.array([0], dtype=object), y[:-1]))
        r = np.array([rnd_big(int(v) << PRE, sh) for v in y], dtype=np.int64)
        out.append(np.clip(r, -SC_CLAMP, SC_CLAMP))
    return out[0], out[1]


def rnd_big(x, s):
    return x if s == 0 else (x + (1 << (s - 1))) >> s


def scope_ddc(x, inc, d):
    """ADC -> NCO mix -> CIC5 /21 -> CIC10 /d -> 24-bit (I, Q) at 3.072 MHz / d."""
    c, s = nco(inc, len(x))
    i, q = mixer_down(x, c, s)
    i = cic_dec(i, SC['R'], SC['G'])
    q = cic_dec(q, SC['R'], SC['G'])
    dd = min(max(d, 1), SC['DMAX'])
    return cic_var(i, q, dd, sc_shift(dd), SC['N2'], SC['PRE'])


def sc_pack(pairs):
    """Two (x = Q, y = I) 24-bit pairs -> (SP3A L, SP3A R, SP4B R) words of one frame."""
    (x0, y0), (x1, y1) = pairs
    m = 0xFFFFFF
    x0, y0, x1, y1 = x0 & m, y0 & m, x1 & m, y1 & m
    return ((x0 << 8) | (y1 >> 16), (y0 << 8) | ((y1 >> 8) & 0xFF), (x1 << 8) | (y1 & 0xFF))


def sc_unpack(w3l, w3r, w4r):
    """Inverse of sc_pack: the two pairs as Icom's FUN_sw_0012c055 reads them (unsigned 24-bit)."""
    x0, y0, x1 = w3l >> 8, w3r >> 8, w4r >> 8
    y1 = ((w3l & 0xFF) << 16) | ((w3r & 0xFF) << 8) | (w4r & 0xFF)
    return (x0, y0), (x1, y1)


# ------------------------------------------------------------------ wide FM
def _atan_tab():
    return [int(np.floor(np.arctan(2.0 ** -k) / (2 * np.pi) * 2 ** 24 + 0.5)) for k in range(CORDIC_IT)]


ATAN = _atan_tab()


def cordic(wi, wq):
    """Vectoring CORDIC as fm_disc.v: 16-bit (I, Q) -> (phase 24-bit unsigned, x magnitude)."""
    xi = np.asarray(wi, dtype=np.int64) << 2
    yi = np.asarray(wq, dtype=np.int64) << 2
    neg = xi < 0
    x = np.where(neg, np.where(yi >= 0, yi, -yi), xi)
    y = np.where(neg, np.where(yi >= 0, -xi, xi), yi)
    ph = np.where(neg, np.where(yi >= 0, 0x400000, 0xC00000), 0).astype(np.int64)
    for k in range(CORDIC_IT):
        up = y >= 0
        xs, ys = x >> k, y >> k
        x, y = np.where(up, x + ys, x - ys), np.where(up, y - xs, y + xs)
        ph = np.where(up, ph + ATAN[k], ph - ATAN[k]) & 0xFFFFFF
    return ph, x


def fm_disc(wi, wq):
    ph, x = cordic(wi, wq)
    prev = np.concatenate(([0], ph[:-1]))
    dph = wrap(ph - prev, 24)
    a = sat(rnd(dph * DISC_K, 16), DW)
    return a, x >> 2


def level8(m24):
    m = np.maximum(np.asarray(m24, dtype=np.int64), 0)
    out = np.zeros(len(m), dtype=np.int64)
    for n, v in enumerate(m):
        v = int(v)
        if v == 0:
            continue
        p = v.bit_length() - 1
        f = (v >> (p - 4)) & 15 if p >= 4 else (v << (4 - p)) & 15
        out[n] = min(255, max(0, 16 * p + f - 112))
    return out


def wfm_rx(x, inc, h_wf, h_wa):
    """ADC -> WFM DDC (384 kS/s) -> discriminator -> FIR /8 -> (audio24, level24, level8) at 48 kHz."""
    wi, wq = ddc(x, inc, WF, h_wf)
    a, m = fm_disc(wi, wq)
    a24 = fir_dec(a, h_wa, WA['D'], WA['SH'], WA['OW'])
    m24 = fir_dec(m, h_wa, WA['D'], WA['SH'], WA['OW'])
    mu = np.maximum(m24, 0)
    return a24, mu, level8(mu)


def rds_lut():
    """cos table (rds_lut.hex); the sine is the same table 32 entries back (wfm_rx.v reads both from one ROM)."""
    k = np.arange(RD['N'])
    c = np.round(RD['AMP'] * np.cos(2 * np.pi * k / RD['N'])).astype(np.int64)
    return c, c[(k - RD['N'] // 4) % RD['N']]


def rds_mix(a):
    """MPX (18 bit, 384 kS/s) x exp(-j 2 pi 19 n / 128) -> (i, q) 18 bit; n = 0 at the first discriminator output."""
    a = np.asarray(a, dtype=np.int64)
    c, sn = rds_lut()
    k = (RD['STEP'] * np.arange(len(a))) % RD['N']
    return rnd(a * c[k], RD['MSH']), rnd(-a * sn[k], RD['MSH'])


def wfm_rds(x, inc, h_wf, h_rd):
    """ADC -> WFM DDC -> discriminator -> RDS mixer -> FIR /8 -> (i24, q24) at 48 kS/s: the RDS baseband (57 kHz at 0 Hz)."""
    wi, wq = ddc(x, inc, WF, h_wf)
    a, _ = fm_disc(wi, wq)
    i, q = rds_mix(a)
    return fir_dec(i, h_rd, RD['D'], RD['SH'], RD['OW']), fir_dec(q, h_rd, RD['D'], RD['SH'], RD['OW'])


# ------------------------------------------------------------------ RXIF status nibbles
def status_bytes(word24, n=7):
    """The low byte of DFR_RXIF L over one 7-frame cycle: index 0..5 = nibbles MSB first, 0xF0."""
    return [(k << 4) | ((word24 >> (20 - 4 * k)) & 15) for k in range(6)] + [0xF0]


def status_assemble(bytes_):
    """What Icom's loop at 0x12581b does with the bytes: returns the list of published words."""
    w, pub = 0, []
    for b in bytes_:
        idx, nib = (b >> 4) & 15, b & 15
        if idx >= 6:
            pub.append(w)
        else:
            sh = 20 - 4 * idx
            w = (w & ~(15 << sh)) | (nib << sh)
    return pub


# ------------------------------------------------------------------ wide IQ (docs/BANDWIDTH.md)
# Receive: the scope DDC at d = 16 / 8 / 4 (192 / 384 / 768 kS/s), then a compensating FIR /2
# (coef_wb.hex) -> 96 / 192 / 384 kS/s; gain 2^g, rounded and saturated to 16 or 8 bits; 2 / 4 / 8
# samples per 48 kHz frame on DFR_SCIF (line A) and, for modes 2 / 3, DFR_WFM (line B).
WB = dict(NT=96, D=2, SH=11, OW=24, IN_SH=5, PRE=32)
WB_MODES = {1: dict(d=16, n=2, bits=16, lines=1, fs=96_000),
            2: dict(d=8, n=4, bits=16, lines=2, fs=192_000),
            3: dict(d=4, n=8, bits=8, lines=2, fs=384_000)}
WB_MARK = 0x705AA500           # marker word L = WB_MARK | mode << 4 | line, R = ~L (after PRE zero frames)
# Transmit: 4 samples of 8 + 8 bits per frame on DFX_TXIF (192 kS/s), x gain / 128, FIR x4
# (coef_wt.hex) -> 768 kS/s, CIC5 x84, mixer.
WT = dict(NT=192, L=4, FIR_SH=16, R=84, CIC_SH=26, IN_SH=3, fs=192_000)


def wide_gain(y24, gain, bits):
    """24-bit FIR output -> 16- or 8-bit sample: sat(rnd(y * 2^gain, 24 - bits))."""
    v = np.asarray(y24, dtype=np.int64) << gain
    return sat(rnd(v, 24 - bits), bits)


def wide_fir(si24, sq24, h, gain, bits):
    """scope DDC output (24-bit) -> 18-bit -> FIR /2 -> gain -> (i, q) samples."""
    xi = sat(rnd(np.asarray(si24, dtype=np.int64), WB['IN_SH']), DW)
    xq = sat(rnd(np.asarray(sq24, dtype=np.int64), WB['IN_SH']), DW)
    yi = fir_dec(xi, h, WB['D'], WB['SH'], WB['OW'])
    yq = fir_dec(xq, h, WB['D'], WB['SH'], WB['OW'])
    return wide_gain(yi, gain, bits), wide_gain(yq, gain, bits)


def wide_rx(x, inc, mode, gain, h):
    """ADC samples -> the wide IQ sample stream of `mode` (integers, I and Q)."""
    c = WB_MODES[mode]
    si, sq = scope_ddc(x, inc, c['d'])
    return wide_fir(si, sq, h, gain, c['bits'])


def wide_word16(i, q):
    return ((int(q) & 0xFFFF) << 16) | (int(i) & 0xFFFF)


def wide_word8(i0, q0, i1, q1):
    return ((int(q1) & 0xFF) << 24) | ((int(i1) & 0xFF) << 16) | ((int(q0) & 0xFF) << 8) | (int(i0) & 0xFF)


def wide_pack(i, q, mode):
    """Samples -> list of frames [AL, AR(, BL, BR)]. 16 bit: one word {Q, I} per sample; 8 bit: one word
    {Q1, I1, Q0, I0} per two samples, so the little-endian memory image of a line's words is I, Q, I, Q ..."""
    c = WB_MODES[mode]
    n, out = c['n'], []
    for f in range(len(i) // n):
        k = f * n
        if c['bits'] == 16:
            out.append([wide_word16(i[k + j], q[k + j]) for j in range(n)])
        else:
            out.append([wide_word8(i[k + j], q[k + j], i[k + j + 1], q[k + j + 1]) for j in range(0, n, 2)])
    return out


def wide_unpack(frames, mode):
    """Inverse of wide_pack: frames of words (AL, AR, BL, BR; only the first 2 x lines are used) -> (i, q)."""
    c = WB_MODES[mode]
    i, q = [], []

    def sx(v, b):
        return v - (1 << b) if v & (1 << (b - 1)) else v
    for fr in frames:
        for w in fr[:2 * c['lines']]:
            w = int(w)
            if c['bits'] == 16:
                i.append(sx(w & 0xFFFF, 16))
                q.append(sx(w >> 16, 16))
            else:
                i += [sx(w & 0xFF, 8), sx((w >> 16) & 0xFF, 8)]
                q += [sx((w >> 8) & 0xFF, 8), sx(w >> 24, 8)]
    return np.array(i, dtype=np.int64), np.array(q, dtype=np.int64)


def wide_mark(mode, line):
    w = WB_MARK | (mode << 4) | line
    return w, w ^ 0xFFFFFFFF


def wide_tx_words(i8, q8):
    """192 kS/s 8-bit samples -> DFX_TXIF frames (L, R): the packing of an 8-bit receive line."""
    return [(wide_word8(i8[k], q8[k], i8[k + 1], q8[k + 1]), wide_word8(i8[k + 2], q8[k + 2], i8[k + 3], q8[k + 3]))
            for k in range(0, len(i8) - 3, 4)]


def duc_wide(i8, q8, gain, inc, h):
    """192 kS/s 8-bit IQ -> 12-bit DAC words: x18 = sat18(s8 * gain * 2^IN_SH), FIR x4, CIC5 x84, mixer."""
    i = sat((np.asarray(i8, dtype=np.int64) * gain) << WT['IN_SH'], DW)
    q = sat((np.asarray(q8, dtype=np.int64) * gain) << WT['IN_SH'], DW)
    i = fir_int(i, h, WT['L'], WT['FIR_SH'], DW)
    q = fir_int(q, h, WT['L'], WT['FIR_SH'], DW)
    i = cic_int(i, WT['R'], TX['CIC_W'], WT['CIC_SH'])
    q = cic_int(q, WT['R'], TX['CIC_W'], WT['CIC_SH'])
    c, s = nco(inc, len(i))
    return sat(rnd(i * c - q * s, TX['DAC_SH']), TX['DAC_W'])
