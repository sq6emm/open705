"""Reference model of the first-LO plans of the open sub firmware (subfw/ifplan.h, subfw/op.c), used by the sub tests
(against the real image on the STM32 model) and by the emulator's sub-CPU models (emu/diag/test_m_ifdsp.py, emu/fw).

From 25 MHz up the receiver is a superhet: RF - mixer (first LO, LMX2571) - IF window 38.35..39.35 MHz (SM p.76: HPF
fc = 38.35 MHz, BPF 38.85 MHz, LPF fc = 39.35 MHz) - ADC at FS = 64.512 MS/s (second Nyquist zone). IF = LO - f; the
FPGA's tuning word is FS - IF = f + FS - LO (the same word drives the receive DDC and the transmit DUC).

plan 0 (stock, ICOM's application): LO = floor(f / 1 MHz) x 1 MHz + 39.35 MHz, register sets of ICOM's table. The IF is
  anywhere in the window: 39.35 MHz (its edge) on a whole MHz, 38.35 MHz (the other edge) just below it.
plan 1 (centred, 2.12): LO = round(f / 100 kHz) x 100 kHz + 38.85 MHz (+- 50 kHz when that LO would put an integer-
  boundary or a 1/2, 1/4, 1/8 fractional spur of the LMX2571 close to the carrier), so the IF is 38.85 MHz +- 50 kHz
  (+- 100 kHz with the spur shift). The LO is a multiple of 50 kHz: with the stock N step (fPD x prescaler =
  129.024 MHz, DEN 64512: 2 kHz at the VCO) it is exact, so the word stays exact and the transmit frequency too.
  Output divider: ICOM's LO ranges, two limits lowered (DIVS) so that the VCO stays inside 4300..5376 MHz (LMX2571
  data sheet SNAS654A, Electrical Characteristics, fVCO) over the whole receive range."""

FS = 64512000
F_DIRECT = 25000000
IF_CENTRE = 38850000
IF_LO_EDGE, IF_HI_EDGE = 38350000, 39350000
STOCK_IF_LO = 39350000
GRID = 100000
PLL_N_STEP = 129024000                  # fPD x prescaler of the default register set (stock PLL_FPD)
VCO_MIN, VCO_MAX = 4300000000, 5376000000
# the centred plan's output dividers: ICOM's LO ranges (so the VCO stays where ICOM runs it) with three upper limits
# lowered (67.35 -> 67.25, 135.35 -> 134.45, 439.35 -> 300 MHz) so that no LO of the 50 kHz grid takes the VCO above
# 5376 MHz (ICOM's 439.35 belongs to its LO for 400.000 MHz; ours is 438.85); one register set (a 4, r 8, b 2,
# DEN 64512: ICOM's default) for all - ICOM's two special sets belong to its LOs 469.35 / 477.35 MHz
DIVS = ((67250000, 16, 4, 5, 1), (77350000, 16, 4, 4, 0), (90350000, 8, 3, 7, 3), (108300000, 8, 3, 6, 2),
        (134450000, 8, 3, 5, 1), (154350000, 8, 3, 4, 0), (179350000, 4, 2, 7, 3), (215350000, 4, 2, 6, 2),
        (300000000, 4, 2, 5, 1), (0xFFFFFFFF, 2, 1, 5, 1))         # (upper LO limit, CHDIV2, its code, CHDIV1, its code)
SHIFTS = (0, 50000, -50000)
IBS_MIN, FRAC_MIN = 50000, 30000        # Hz at the LO: q = 1 (integer boundary) / q = 2, 4, 8

# ICOM's LO table (stock 0x080029F8): upper LO limit, CHDIV2, code, CHDIV1, code, a, r, b, DEN
STOCK_TAB = ((67350000, 16, 4, 5, 1, 4, 8, 2, 64512), (77350000, 16, 4, 4, 0, 4, 8, 2, 64512),
             (90350000, 8, 3, 7, 3, 4, 8, 2, 64512), (108300000, 8, 3, 6, 2, 4, 8, 2, 64512),
             (135350000, 8, 3, 5, 1, 4, 8, 2, 64512), (154350000, 8, 3, 4, 0, 4, 8, 2, 64512),
             (179350000, 4, 2, 7, 3, 4, 8, 2, 64512), (215350000, 4, 2, 6, 2, 4, 8, 2, 64512),
             (439350000, 4, 2, 5, 1, 4, 8, 2, 64512), (469350000, 2, 1, 5, 1, 4, 8, 2, 64512),
             (470350000, 2, 1, 5, 1, 5, 7, 2, 57344), (477350000, 2, 1, 5, 1, 4, 8, 2, 64512),
             (478350000, 2, 1, 5, 1, 4, 6, 1, 96768), (0xFFFFFFFF, 2, 1, 5, 1, 4, 8, 2, 64512))


def divider(lo):
    """(CHDIV2, code, CHDIV1, code) of the centred plan"""
    return next(e[1:] for e in DIVS if lo < e[0])


def spur_dist(lo):
    """{q: distance in Hz at the LO from the nearest k / q fraction of the N divider} for the centred plan's set"""
    e = divider(lo); d = e[0] * e[2]; r = lo * d % PLL_N_STEP; out = {}
    for q in (1, 2, 4, 8):
        st = PLL_N_STEP // q; x = r % st; out[q] = min(x, st - x) / d
    return out


def spur_ok(lo):
    s = spur_dist(lo)
    return s[1] >= IBS_MIN and all(s[q] >= FRAC_MIN for q in (2, 4, 8))


def lo_centred(hz):
    base = (hz + GRID // 2) // GRID * GRID + IF_CENTRE
    for s in SHIFTS:
        if spur_ok(base + s): return base + s
    return base


def lo_stock(hz): return hz - hz % 1000000 + STOCK_IF_LO


def lo(hz, plan):
    if hz < F_DIRECT: return 0
    return lo_centred(hz) if plan else lo_stock(hz)


def word(hz, plan):
    """the FPGA tuning word"""
    return hz if hz < F_DIRECT else hz + FS - lo(hz, plan)


def if_hz(hz, plan): return lo(hz, plan) - hz if hz >= F_DIRECT else 0


def vco(hz, plan):
    l = lo(hz, plan)
    if plan: e = divider(l); return l * e[0] * e[2]
    e = next(t for t in STOCK_TAB if l < t[0]); return l * e[1] * e[3]


def registers(l, plan):
    """R22 R21 R20 R19 R18 R17 for an LO (subfw/op.c lo_registers)"""
    if plan: d2, c2, d1, c1 = divider(l); a, r, b, den = 4, 8, 2, 64512
    else: _, d2, c2, d1, c1, a, r, b, den = next(t for t in STOCK_TAB if l < t[0])
    fpd = r * 129024000 // (a * b); x = l * d1 * d2; n = x // fpd
    num = ((x - n * fpd) * den // (fpd >> 2) + 2) >> 2
    return [0x8060 | (c2 << 10 & 0x1C00) | (c1 << 8 & 0x300) | (r & 0x1F), b << 8 | a, 0x3000 | (n & 0xFFF), den & 0xFFFF,
            num & 0xFFFF, (den >> 16 & 0xFF) << 8 | (num >> 16 & 0xFF)]


def lo_of_registers(rr, plan_div):
    """the LO the registers really give (N + NUM / DEN) x step / divider, as a fraction"""
    from fractions import Fraction
    d2, d1, a, r, b = plan_div
    fpd = Fraction(r * 129024000, a * b); den = rr[3] | (rr[5] >> 8) << 16; num = rr[4] | (rr[5] & 0xFF) << 16
    return ((rr[2] & 0xFFF) + Fraction(num, den)) * fpd / (d1 * d2)
