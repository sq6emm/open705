#!/usr/bin/env python3
"""Emulation tests of the transmit module of the diagnostic firmware (main/diag/m_tx*.c, console `tx ...`, LCD page TX).

    DK_PREFIX=o705tx scripts/dk.sh test python3 emu/diag/test_m_tx.py [test ...]

Rig as test_rf.py (rig.Session + rfrig + dsprig) with the transmit side added here:
  TxBus   RF/PA serial bus as the parts see it, WITHOUT the receive-only policy of rfrig.RfBus (non-zero D/A
          words and the HTX set coil are what this module is for); every event with its time in .ev; the
          latching relays (HF_VU, HTX, L1..L7) are followed coil by coil.
  TxSub   ICOM's sub-CPU as far as transmit goes. Its TXS rule was measured on ICOM's real sub image in
          emu/diag/subemu (build/subprobe.py, repeated here in test `icomsub`): mode 0, command byte 0D bit 0,
          a frequency, byte 0B bit 0 and SCTXS high; VTXS / UTXS by the frequency. NO frame for offset 1A.
  Pa      the conditions the shared QEMU machine's PA model asks for before it gives RF (rz_a1h.c pa_update /
          pa_path_gain, written down in main/diag/M_TX.md section 9) and its FORL / REFL / IDL values, so that the
          meters, the cut-offs and "is there RF at all" are checked against the same rules.
INDEPENDENT expectations: nothing is taken from main/diag/m_tx_tab.c. The stock band table, the stock default
calibration block and the stock frequency axes are read here from the official inputs/705E140.dat; the stock
interpolation routine FUN_20126ec0 is RUN (emu/uimodel/stockfw.Stock) to check the Python port used for the
expected D/A values; and the frames / D/A values of the stock firmware's own transmit traces (QEMU logs of the
stock firmware, quoted below as STOCK_TRACE) are compared literally."""
import json, os, re, struct, sys, time
sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import rig, rfrig
from rig import Session, ROOT, PIN

OUT = os.path.join(ROOT, "out")
TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
def ok(cond, what, bad):
    if not cond: bad.append(what)

ARM = "tx-arm I-AM-ON-A-DUMMY-LOAD-OR-EMULATOR"

# ------------------------------------------------------------------ bit names (transmission order: byte k, bit i)
RF_BITS = ["CP154", "CP153", "CP152", "CP151", "HATONS", "HPRE2S", "HPRE1S", "HPREONS",
           "HPREOFS", "NHSS2S", "NHSS1S", "NHSS0S", "HSS2S", "HSS1S", "HSS0S", "B7_8S",
           "B8S", "B7S", "B0_6S", "B1_6S", "B0S", "HSSOE", "HFRXFS", "HFTXFS",
           "HF_75S", "UTXFS", "VTXFS", "TXF3S", "TXF2S", "TXF1S", "DIRCTS", "TRAPS",
           "HIFS", "VURXFS", "VUTXFS", "LOF3S", "LOF2S", "LOF1S", "RXIFS", "TXIFS"]
PA_BITS = ["IC603Q8", "HF_VURS", "HF_VUSS", "UPRES", "VPRES", "VUF3S", "VUF2S", "VUF1S",
           "HTXRS", "HTXSS", "L7RS", "L7SS", "L6RS", "L6SS", "L5RS", "L5SS",
           "L4RS", "L4SS", "L3RS", "L3SS", "L2RS", "L2SS", "L1RS", "L1SS"]
def enc(names, table):
    out = bytearray(len(table) // 8)
    for n in names.split():
        i = table.index(n); out[i >> 3] |= 1 << (i & 7)
    return bytes(out)
def rfn(names): return enc(names, RF_BITS)
def pan(names): return enc(names, PA_BITS)
def names(f, table): return " ".join(table[i] for i in range(len(table)) if f[i >> 3] >> (i & 7) & 1)

# ------------------------------------------------------------------ the stock firmware's own traces (ground truth)
# <qemu7300>/tx_q.log (14.1 MHz), agents/vutx/emu13.log (28.5 / 50.1 / 70.2), bias_q.log (145 / 433):
# lines "RF unit: ..." / "PA unit pulse: ..." / "D/A DAn = v" / "PA D/A (IC131) DAn = v" of the stock firmware in
# the QEMU machine. The receive frames are the ones stock sends with the pre-amplifier off (HPREOFS; the frame it
# sends first at un-key); DRIV = DA2 of IC111 at 100 % power, TRAPV = DA5 and VUT1V / VUT2V = DA3 / DA4 of IC131.
STOCK_TRACE = {
    14100000: dict(rx="LOF1S LOF2S VURXFS DIRCTS TXF3S HFRXFS B1_6S B0_6S HSS0S HSS2S NHSS1S HPREOFS",
                   tx="LOF1S LOF2S VURXFS DIRCTS TXF3S HFTXFS B1_6S B0_6S HSS0S HSS2S NHSS1S HPREOFS",
                   pa_rx="VUF2S", pa_tx="VUF2S", lpf="L4", hf=1, htx=1, iccv=102, pocv=215, driv=153, vut_rx=(255, 255), trapv=255, gate="TXS"),
    28500000: dict(rx="RXIFS LOF2S HIFS TRAPS TXF1S HF_75S HFRXFS B1_6S B0_6S HSS1S HSS2S NHSS0S HPREOFS",
                   tx="TXIFS LOF2S HIFS TRAPS TXF1S HF_75S HFTXFS B1_6S B0_6S HSS1S HSS2S NHSS0S HPREOFS",
                   pa_rx="VUF2S", pa_tx="VUF2S", lpf="L6", hf=1, htx=1, iccv=102, pocv=215, driv=112, vut_rx=(255, 255), trapv=163, gate="TXS"),
    50100000: dict(rx="RXIFS HIFS TRAPS TXF2S HF_75S HFRXFS HSSOE B7S B7_8S HSS0S HSS1S HSS2S HPREOFS",
                   tx="TXIFS HIFS TRAPS TXF2S HF_75S HFTXFS HSSOE B7S B7_8S HSS0S HSS1S HSS2S HPREOFS",
                   pa_rx="VUF2S", pa_tx="VUF2S", lpf="L7", hf=1, htx=1, iccv=102, pocv=215, driv=175, vut_rx=(255, 255), trapv=189, gate="TXS"),
    70200000: dict(rx="RXIFS HIFS TRAPS TXF2S HF_75S HFRXFS HSSOE B8S B7_8S HSS0S HSS1S HSS2S HPREOFS",
                   tx="TXIFS HIFS TRAPS TXF2S HF_75S HFTXFS HSSOE B8S B7_8S HSS0S HSS1S HSS2S HPREOFS",
                   pa_rx="VUF2S", pa_tx="VUF2S", lpf="L7", hf=1, htx=1, iccv=102, pocv=215, driv=153, vut_rx=(255, 255), trapv=182, gate="TXS"),
    145000000: dict(rx="RXIFS LOF3S VURXFS TXF2S VTXFS HSSOE B8S B7_8S HSS0S HSS1S HSS2S HPREOFS HATONS",
                    tx="TXIFS LOF3S VUTXFS TXF2S VTXFS HSSOE B8S B7_8S HSS0S HSS1S HSS2S HPREOFS HATONS",
                    pa_rx="VUF2S", pa_tx="VUF2S", lpf="", hf=0, htx=0, iccv=102, pocv=215, driv=164, vut_rx=(184, 116), trapv=255, gate="TXS VTXS"),
    433000000: dict(rx="RXIFS LOF1S LOF2S LOF3S VURXFS TXF2S UTXFS HSSOE B8S B7_8S HSS0S HSS1S HSS2S HPREOFS HATONS",
                    tx="TXIFS LOF1S LOF2S LOF3S VUTXFS TXF2S UTXFS HSSOE B8S B7_8S HSS0S HSS1S HSS2S HPREOFS HATONS",
                    pa_rx="VUF3S", pa_tx="VUF2S", lpf="", hf=0, htx=0, iccv=102, pocv=215, driv=162, vut_rx=(182, 136), trapv=255, gate="TXS UTXS"),
}
# stock IF-DSP command words (adjsweep_*_q.log: the stock adjust mode keying a continuous RTTY carrier)
DSP_RX_SET = lambda hz: [0x020001A6 if hz < 25000000 else 0x020001A2, 0x13000000 | hz // 100, 0x210DD20A, 0x22040413, 0x4221C222, 0x58000000,
                         0x01841650, 0x00400902]
DSP_KEY = [0x00800902, 0x00800912]
DSP_UNKEY = [0x00800902, 0x00400902]

# ------------------------------------------------------------------ the stock tables, read from the official .dat
_st = {}
def stock():
    if not _st:
        for p in (os.path.join(ROOT, "emu", "uimodel"), os.path.join(ROOT, "emu"), os.path.join(ROOT, "tools")):
            if p not in sys.path: sys.path.insert(0, p)
        import stockfw
        img = stockfw.main_image(); B = 0x20005000
        rd = lambda a, n: img[a - B:a - B + n]
        _st["img"] = img
        _st["band"] = [(struct.unpack("<I", rd(0x20307A9C + 24 * i, 4))[0], rd(0x20307A9C + 24 * i, 24)) for i in range(29)]
        _st["cal"] = bytes(rd(0x202D78F4, 0x194))                       # the block stock writes to a new EEPROM area
        u16 = lambda a, n: [struct.unpack("<H", rd(a + 2 * k, 2))[0] for k in range(n)]
        _st["pax"] = u16(0x202E091C, 7)                                # power axis of FUN_200626f4
        _st["ax"] = {1: u16(0x202E0A2C, 3), 3: u16(0x202E0A32, 3), 4: u16(0x202E0A38, 4)}
        _st["vut"] = u16(0x20303E7C, 12)
        _st["sub"] = [struct.unpack("<I", rd(0x202E097C + 16 * i, 4))[0] for i in range(11)]
        _st["subofs"] = [[struct.unpack("<I", rd(0x202E097C + 16 * i + 4 * k, 4))[0] - 0x203EBD97 for k in (1, 3)] for i in range(11)]
        _st["stockfw"] = stockfw
    return _st

def band_of(hz):
    t = stock()["band"]; i = 0
    for k in range(29):
        if hz >= t[k][0]: i = k
    return i, t[i][1]

def exp_frames(bt, tx):
    """stock FUN_2011b1a4, pre-amplifier off (M_TX.md 4): RF frame and PA byte 0"""
    b3 = (bt[0xE] & 0x3F) | (bt[0xC] & 1) << 7 | (bt[0xD] & 1) << 6
    hat = 0x10 if bt[4] else 0
    if tx: return bytes([hat, bt[0x11] | 1, (bt[0x10] & 0x3F) | (bt[0xF] & 0xC0), b3, bt[0xA] | (bt[0xB] & 0x39)]), bt[0x12] | (bt[0x13] & 0x1F)
    return bytes([hat, bt[0x11] | 1, bt[0x10], b3, bt[0xB]]), bt[0x13]

def itp(x, xs, ys, n, lo, hi):
    """Python port of the stock interpolation FUN_20126ec0 (checked against the routine itself in test `interp`)"""
    i = 0
    while i < n and x >= xs[i]: i += 1
    if i == n:
        if hi: return ys[n - 1]
        i = n - 1
    elif i == 0:
        if lo: return ys[0]
        i = 1
    x0, dx, y0, dy = xs[i - 1], (xs[i] - xs[i - 1]) & 0xFFFF, ys[i - 1], ys[i] - ys[i - 1]
    if dx == 0: return y0
    while x < x0: x0 -= dx; y0 -= dy
    d = (x - x0) & 0xFFFF
    v = y0 + (-((-dy & 0xFFFF) * d // dx) if dy < 0 else (dy & 0xFFFF) * d // dx)
    return max(0, min(0xFFFF, v))

def vd_thr(b): return ((b - 4) * 0x6AD // 100) * 0x3FF // 0xCE4

def exp_dac(hz, pct, cal=None, vd=731, tx=True):
    """the D/A values of the stock routines FUN_200626f4 (POCV), FUN_200625a8 (supply limit), FUN_20062a18 (DRIV),
    FUN_200d3c7c (ICCV, FIDV, DIDV, VUT1V, VUT2V, TRAPV), from the calibration block `cal` (default: stock defaults)"""
    S = stock(); c = cal or S["cal"]
    i, bt = band_of(hz); g = bt[5]; f16 = hz >> 16
    d = [c[0x5E + 8 * g + k] for k in range(7)]
    p = itp(pct * 255 // 100, S["pax"], d, 7, 1, 1)
    t133, t134, t18d, t18e = (vd_thr(c[o]) for o in (0x133, 0x134, 0x18D, 0x18E))
    if vd > t18e:
        if vd > t134: lim = max(itp(vd, [t134, t133], [p * ((d[5] + d[6]) >> 1) // (d[6] or 1), p], 2, 0, 1) & 0xFF, d[5])
        else: lim = itp(vd, [t18e, t18d], [d[4], d[5]], 2, 0, 1) & 0xFF
    else: lim = 0
    p = min(p, lim)
    if g == 0:
        k = next((k for k in range(11) if hz <= S["sub"][k]), 10)
        corr = c[S["subofs"][k][0]]; cs = [c[S["subofs"][k][1] + j] for j in range(3)]
    elif g == 2: corr = d[6]; cs = [c[0xF4 + j] for j in range(3)]
    else:
        ax = S["ax"][g]; base = {1: 0x148, 3: 0x14B, 4: 0x14E}[g]; sets = {1: (0xEB, 0xEE, 0xF1), 3: (0xF7, 0xFA, 0xFD), 4: (0x100, 0x103, 0x106, 0x109)}[g]
        corr = itp(f16, ax, [c[base + k] for k in range(len(ax))], len(ax), 0, 0) & 0xFF
        cs = [itp(f16, ax, [c[s + j] for s in sets], len(ax), 0, 0) & 0xFF for j in range(3)]
    pocv = (p * corr // (d[6] or 1)) & 0xFF
    if p < d[6]:
        if p < d[5]: driv = ((cs[1] - cs[0]) & 0xFF) * ((p - d[0]) & 0xFF) // (((d[5] - d[0]) & 0xFF) or 1) + cs[0]
        else: driv = ((cs[2] - cs[1]) & 0xFF) * ((p - d[5]) & 0xFF) // (((d[6] - d[5]) & 0xFF) or 1) + cs[1]
    else: driv = cs[2]
    V = S["vut"]; v1 = v2 = 255
    if not tx and bt[4] == 1:
        v1 = itp(f16, V[6:11], [c[0x17A + 2 * k] for k in range(5)], 5, 0, 0) & 0xFF
        if hz >= 0x066FF300: v2 = itp(f16, V[8:11], [c[0x17F + 2 * k] for k in range(3)], 3, 0, 0) & 0xFF
    if not tx and bt[4] == 2:
        v1 = itp(f16, V[0:3], [c[0x184 + 2 * k] for k in range(3)], 3, 0, 0) & 0xFF
        v2 = itp(f16, V[0:3], [c[0x185 + 2 * k] for k in range(3)], 3, 0, 0) & 0xFF
    T = S["band"]; trap = 255
    if T[17][0] <= hz < T[19][0] or T[23][0] <= hz < T[25][0]:
        trap = itp(((1000000 - hz % 1000000) & 0xFFFFF) >> 4, V[3:6], [c[0x18C], c[0x18B], c[0x18A]], 3, 0, 0) & 0xFF
    return dict(pocv=pocv, driv=driv & 0xFF, iccv=c[0x12E + g], fidv=c[0x124 + g], didv=c[0x129 + g], vut1=v1, vut2=v2, trapv=trap, p=p)

def po_points(c, g): return [0] + [struct.unpack_from("<H", c, 0x18 + 14 * g + 2 * k)[0] for k in range(1, 7)]
PO_MW = [0, 100, 500, 1000, 2500, 5000, 10000]
def lin(x, xs, ys):
    for k in range(1, len(xs)):
        if x <= xs[k] or k == len(xs) - 1: return ys[k - 1] + (ys[k] - ys[k - 1]) * (x - xs[k - 1]) / ((xs[k] - xs[k - 1]) or 1)
def exp_swr100(F, R, c, g):
    """stock SWR meter (M_TX.md 8): reflection coefficient x 1023, then the stock scale"""
    c0, c1, c2, c3 = struct.unpack_from("<4H", c, 0xA5 + 8 * g)
    if F <= 20 or R <= F * c1 // c0: rho = 0
    else:
        k256 = 85 * c2 * 256 * c0 // (c3 * c0 - c2 * c1)
        rho = min(1023, (((R - F * c1 // c0) * k256 // 256) >> 2) * 1023 // (64 * F))
    return rho, lin(rho, [0, 204, 341, 438, 511, 613, 682, 837, 925, 1023], [100, 150, 200, 250, 300, 400, 500, 1000, 2000, 9999])

def bcd5(hz): s = "%010d" % hz; return bytes(int(s[i:i + 2], 16) for i in range(0, 10, 2))
def f_freq(hz, tx): return (b"\xFC\x02\x04\x00\x00\x00" + bcd5(hz) + bytes([tx]) + b"\xFE").hex()
F_A1, F_A4, F_LED, F_ZERO = "fba1a1fe", "fba4a4fe", "fc0206fe", "fc0200000000000000000000fe"
def f_pll(hz): return "fc0d07fe" if hz < 25000000 else "fc0d03fe"

# ------------------------------------------------------------------ models
class TxBus(rfrig.RfBus):
    def __init__(self, board):
        rfrig.RfBus.__init__(self, board)
        self.ev = []                                    # (t, kind, value)
        self.relay = {"HF_VU": 0, "HTX": 0, **{"L%d" % k: 0 for k in range(1, 8)}}
        self.coil = {}                                  # name -> [(t_on, t_off)]
        self._on = {}

    def norm(self, n=0):
        """events from index n; a TXS change the sub-CPU model made in the same instant as the SCTXS edge is put after it"""
        ev = list(self.ev[n:])
        for k in range(len(ev) - 1):
            if ev[k][1] == "TXS" and ev[k + 1][1] == "SCTXS" and ev[k][0] == ev[k + 1][0]: ev[k], ev[k + 1] = ev[k + 1], ev[k]
        return ev
    def kinds(self, *k): return [(kind, v) for t, kind, v in self.norm() if kind in k]
    def since(self, n, *k): return [(kind, v) for t, kind, v in self.norm(n) if not k or kind in k]
    def t_of(self, kind, v, n=0):
        for t, k_, v_ in self.ev[n:]:
            if k_ == kind and v_ == v: return t
        return None

    def _coils(self, f, t):
        act = set(PA_BITS[i] for i in range(24) if f[i >> 3] >> (i & 7) & 1 and PA_BITS[i][-2:] in ("RS", "SS") and PA_BITS[i] not in ("UPRES", "VPRES"))
        for n in list(self._on):
            if n not in act: self.coil.setdefault(n, []).append((self._on.pop(n), t))
        for n in act:
            if n not in self._on: self._on[n] = t
            r = {"HF_VU": "HF_VU", "HTX": "HTX"}.get(n[:-2], n[:-2])
            self.relay[r] = 1 if n.endswith("SS") else 0

    def hook(self):
        b, g = self.b, self.b.gpio
        cur = {n: g.driven(*PIN[n]) for n in rfrig.WATCH}
        old, self.prev = self.prev, cur
        t = round(b.t(), 6)
        for n in rfrig.WATCH:
            if cur[n] != old[n]:
                self.log.append((t, n, cur[n]))
                if n in ("RESL", "RXS", "VRXS", "URXS", "SCTXS", "TRAS") and (cur[n] == 1) != (old[n] == 1): self.ev.append((t, n, 1 if cur[n] == 1 else 0))
        resl = 1 if cur["RESL"] == 1 else 0
        if resl and not b.tx_allowed and (cur["DMSTB"] != 1 or cur["DPSTB"] != 1) and old["RESL"] != 1: b.violation("RESL (P10_6) driven high outside the tx group")
        if not resl and old["RESL"] == 1: self.dac = {"DMSTB": {}, "DPSTB": {}}
        if cur["MCK"] == 1 and old["MCK"] != 1:
            bit = 1 if cur["MDAT"] == 1 else 0
            self.sr.append(bit); self.edges += 1
            for n in ("DMSTB", "DPSTB"):
                if cur[n] == 0 and self.cs[n] is not None: self.cs[n].append(bit)
                elif cur[n] != 1 and cur[n] != 0 and resl: b.violation("MCK edge with RESL high while %s is not driven: the stream can reach a DAC" % n)
        for n, width, frames in (("RFSTB", 40, self.rf_frames), ("PASTB", 24, self.pa_frames)):
            if cur[n] == 1 and old[n] != 1:
                if len(self.sr) < width: b.violation("%s pulsed after %d bits (chain is %d)" % (n, len(self.sr), width))
                f = rfrig.pack(([0] * width + self.sr)[-width:])
                frames.append((f, resl))
                self.ev.append((t, "RF" if n == "RFSTB" else "PA", f.hex()))
                if n == "RFSTB": self.rf_latch = f
                else:
                    self.pa_latch = f
                    if not b.tx_allowed and f[1] & 0x02: b.violation("PA frame %s sets the HTX set coil outside transmit" % f.hex())
                    if resl: self._coils(f, t)
        for n in ("DMSTB", "DPSTB"):
            if cur[n] == 0 and old[n] != 0: self.cs[n] = []
            if cur[n] != 0 and old[n] == 0 and self.cs[n] is not None:
                bits, self.cs[n] = self.cs[n], None
                if len(bits) != 12: b.violation("%s word of %d bits (BH2226 takes 12)" % (n, len(bits))); continue
                ch = sum(bits[i] << i for i in range(4)); val = int("".join(map(str, bits[4:])), 2)
                self.dac_words.append((n, ch, val, resl))
                self.ev.append((t, "DM" if n == "DMSTB" else "DP", (ch, val)))
                # (receive: the tuned-filter channels of IC131 carry the stock receive values - rf_path.c, rfrig.rx_dac_word)
                micbs = n == "DMSTB" and ch == 4 and getattr(b, "rx_micbs_ok", False)     # (product v22: MICBS held while armed in a voice mode)
                # (product v24: before MICBS in receive the BH2226 set-up words 9 = 0, 12 = 255, 15 = 255, as stock after power-up)
                setup = n == "DMSTB" and (ch, val) in ((9, 0), (12, 255), (15, 255)) and getattr(b, "rx_micbs_ok", False)
                if not b.tx_allowed and n == "DMSTB" and getattr(b, "rx_micbs_ok", False) and ch != 4 and not setup: b.violation("DMSTB channel %d written outside transmit (only MICBS = 4 / the set-up words may be)" % ch)
                if val and ch <= 8 and not b.tx_allowed and not micbs and not rfrig.rx_dac_word(n, ch, val): b.violation("%s channel %d written with %d outside transmit" % (n, ch, val))
                if resl and 1 <= ch <= 8: self.dac[n][ch] = val


class TxSub(rfrig.RfSub):
    vdl, alc, btsenc = 731, 0, 500                      # 13.8 V on VDL (53 counts / V), no ALC voltage
    silent = False                                      # True: no report is answered any more

    def image(self):
        im = rfrig.RfSub.image(self)
        for off, v in ((0x27, self.alc), (0x29, self.vdl), (0x2D, self.btsenc)): im[off], im[off + 1] = v >> 7 & 7, v & 0x7F
        return im

    def report(self, lo, hi):
        if not self.silent: rfrig.RfSub.report(self, lo, hi)

    def hz(self):
        try: return int(bytes(self.cmd[6:0x0B]).hex())
        except ValueError: return 0

    def gates(self):
        if not self.txs: return ""
        hz = self.hz()
        return "TXS VTXS" if 74800000 <= hz < 400000000 else "TXS UTXS" if hz >= 400000000 else "TXS"

    def tx_eval(self):
        c = self.cmd
        on = bool(self.mode == 0 and c[0x0D] & 1 and any(c[6:0x0B]) and c[0x0B] & 1 and self.b.gpio.level(4, 9) == 1)
        if on != self.txs:
            self.txs = on; self.b.event("sub-CPU TXS %d" % on)
            self.b.rfbus.ev.append((round(self.b.t(), 6), "TXS", self.gates() if on else ""))
            self.b.rfbus.log.append((round(self.b.t(), 6), "TXS", int(on)))
            if on and not self.b.tx_allowed: self.b.violation("sub-CPU TXS high outside the tx group")
            if on:
                for f in list(self.b.on_txs): f()


LPF_HI = {"L1": 2e6, "L2": 4.7e6, "L3": 7.3e6, "L4": 14.35e6, "L5": 21.45e6, "L6": 33e6, "L7": 75e6}
class Pa:
    """output power in mW and why not (the conditions of the QEMU machine's PA model; HTX relay added: without it the
    PA is not on the antenna line of a real radio)"""
    def __init__(self, board):
        self.b = board; self.gamma = 0.0; self.extra_ma = 0; self.force = {}
        self.cal = None

    def why(self):
        b = self.b; bus = b.rfbus; d = b.ifdsp; w = []
        rf, pa = bus.rf_out(), bus.pa_out()
        has = lambda n: bool(rf[RF_BITS.index(n) >> 3] >> (RF_BITS.index(n) & 7) & 1)
        hasp = lambda n: bool(pa[PA_BITS.index(n) >> 3] >> (PA_BITS.index(n) & 7) & 1)
        if b.gpio.level(4, 9) != 1: w.append("SCTXS low")
        if not b.pwrs_on: w.append("PWRS off")
        w00 = d.p.get(0x00, 0)
        if not d.booted: w.append("IF-DSP not running")
        if not w00 & 0x800000: w.append("DSP word 00 bit 23 (transmit) clear")
        keyed = (d.p.get(0x22, 0) >> 16 & 0xFF) in (0x04, 0x05, 0x0A, 0x17) or w00 & 0x200000 or w00 & 0x010000
        if not keyed: w.append("no carrier source (mode not keyed)")
        if not w00 & 0x10: w.append("DSP word 00 bit 4 (modulation) clear")
        hz = d.freq_hz() or 0
        if not hz: w.append("DSP not tuned (word 13)")
        if not bus.resl(): w.append("RESL low")
        if not bus.dac["DMSTB"].get(1): w.append("POCV 0")
        if not bus.dac["DMSTB"].get(3): w.append("ICCV 0")
        if not bus.dac["DMSTB"].get(2): w.append("DRIV 0")
        g = b.sub.gates() if hasattr(b.sub, "gates") else ("TXS" if b.sub.txs else "")
        if "TXS" not in g: w.append("sub-CPU TXS low")
        if hz < 74800000:
            if not bus.relay["HF_VU"]: w.append("HF_VU relay on V/UHF")
            if not bus.relay["HTX"]: w.append("HTX relay in receive")
            want = "TXF3S" if hz < 25000000 else "TXF1S" if hz < 50000000 else "TXF2S"
            if not has(want): w.append("TX drive filter %s not selected" % want)
            if not has("HFTXFS"): w.append("HFTXFS clear")
            if not any(bus.relay[l] and hz <= LPF_HI[l] * 1.02 for l in LPF_HI): w.append("no LPF relay for %d Hz" % hz)
        else:
            if bus.relay["HF_VU"]: w.append("HF_VU relay on HF")
            if hz < 400000000:
                if "VTXS" not in g: w.append("VTXS low")
                if not has("VTXFS"): w.append("VTXFS clear")
                if not hasp("VUF1S" if hz < 108000000 else "VUF2S"): w.append("VHF low-pass not selected")
            else:
                if "UTXS" not in g: w.append("UTXS low")
                if not has("UTXFS"): w.append("UTXFS clear")
        return w

    def mw(self):
        if self.why(): return 0.0
        bus = self.b.rfbus
        p = 10000.0 * (bus.dac["DMSTB"].get(1, 0) / 215.0) ** 2
        p = min(p, 17500.0 * (self.b.sub.vdl / 731.0) ** 2)
        ilim = (bus.dac["DMSTB"].get(3, 0) * 5 / 255 - 0.058) / 0.667 * 1000
        if 250 + 0.16 * p > ilim: p = max(0.0, (ilim - 250) / 0.16)
        return p

    def ma(self):
        on = self.b.rfbus.resl() and self.b.gpio.level(4, 9) == 1 and self.b.sub.txs
        return (250 + 0.16 * self.mw() if on else 0) + self.extra_ma

    def an(self, ch):
        if ch in self.force: return self.force[ch]
        if ch == 1: return min(1023, int(18 + 0.2069 * self.ma()))
        c = self.cal or stock()["cal"]; g = 0
        d = self.b.ifdsp.freq_hz() or 0
        if d: g = band_of(d)[1][5]
        forl = int(lin(self.mw(), PO_MW, po_points(c, g)))
        if ch == 2: return min(1023, forl)
        return min(1023, int(forl * (0.0026 + 3.75 * self.gamma)))


class An(list):
    def __init__(self, base, pa): list.__init__(self, base); self.pa = pa
    def __getitem__(self, i):
        if i in (1, 2, 3): return self.pa.an(i)
        return list.__getitem__(self, i)


def setup(s):
    b = s.board
    old = b.rfbus; nb = TxBus(b)
    b.pin_hooks[b.pin_hooks.index(old.hook)] = nb.hook
    b.rfbus = nb
    b.sub.__class__ = TxSub
    b.ifdsp.forbid = []                                 # this module's job is the transmit words
    b.pins[(0, 4)] = 1                                  # UNLK: locked (QEMU's LMX2571 model locks once the sub-CPU programmed it)
    b.pa = Pa(b)
    b.adc.an = An(b.adc.an, b.pa)
    return s


def new(flags=3, arm=True, **kw):
    """fine=True: virtual time moves 0.25 us per timer read (dsprig.fine_time) instead of the rig's 50 us, for the tests
    that measure the sequence's times"""
    s = Session(flags=flags, setup=setup, **kw)
    s.fine = bool(kw.get("fine"))
    if arm:
        s.board.tx_allowed = True
        assert "TX ARMED" in s.cmd(ARM)
        s.cmd("tx chain icom")        # 08M: the stock sequence on ICOM's images is the test path `tx chain icom` (default: own chain only)
    return s


def status(s):
    """`tx status` parsed: {key: value string} from the `tx: ` lines (key = first word of each `k v` pair)"""
    t = s.cmd("tx status"); d = {"text": t}
    for line in t.splitlines():
        if not line.startswith("tx: "): continue
        d.setdefault("lines", []).append(line)
        for m in re.finditer(r"([A-Za-z_0-9]+)=(\S+)", line): d[m.group(1)] = m.group(2)
    return d


def is_off(s, bad, what="after tx off", rails=True):
    """everything the transmitter needs is off and the image is back in its idle state"""
    b = s.board; g = b.gpio; bus = b.rfbus
    ok(g.driven(4, 9) in (0, None), "%s: SCTXS %s" % (what, g.driven(4, 9)), bad)
    ok(g.driven(5, 0) in (0, None), "%s: TRAS driven %s" % (what, g.driven(5, 0)), bad)
    ok(not bus.resl(), "%s: RESL still high" % what, bad)
    ok(g.driven(6, 3) is None and g.driven(6, 6) is None, "%s: DMSTB / DPSTB still driven" % what, bad)
    ok(not b.sub.txs, "%s: sub-CPU TXS high" % what, bad)
    ok(b.sub.mode == 2, "%s: sub-CPU mode %d (expected 2)" % (what, b.sub.mode), bad)
    ok(b.pa.mw() == 0, "%s: PA model still gives %.0f mW" % (what, b.pa.mw()), bad)
    ok(s.u32("mtx_state") == 0, "%s: mtx_state %d" % (what, s.u32("mtx_state")), bad)
    if rails:
        ok(not b.pwrs_on, "%s: PWRS still on" % what, bad)
        ok(not b.wdt.running(), "%s: watchdog still running" % what, bad)
    ok(b.dspfpga.sharc.state != "running", "%s: IF-DSP left running" % what, bad)
    ok(not b.ifdsp.p.get(0, 0) & 0x800000 or b.dspfpga.sharc.state != "running", "%s: DSP left in transmit" % what, bad)


def finish(s, bad):
    b = s.board
    ok(not [e for e in b.ifdsp.errors], "IF-DSP link errors: %s" % b.ifdsp.errors[:3], bad)
    b.tx_allowed = False
    bad += s.problems()
    return bad


def tx_on(s, hz=14100000, pct=100, extra=()):
    t = s.cmd("tx freq %d" % hz) + s.cmd("tx power %d" % pct)
    for e in extra: t += s.cmd(e)
    n = len(s.board.rfbus.ev); nd = len(s.board.ifdsp.words); nf = len(s.board.sub.tx_frames)
    t += s.cmd("tx on")
    return t, n, nd, nf


def sub_frames(s, nf):
    """transmit-side frames the sub-CPU got since index nf, without the report requests and backlight frames"""
    out = []
    for f in s.board.sub.tx_frames[nf:]:
        h = f.hex()
        if h in ("fc0c3ffe", "fc0d02fe", "fc0b0cfe") or (len(f) == 5 and f[1] == 0): continue
        out.append(h)
    return out


# ------------------------------------------------------------------ tests
@test
def t_interp():
    """the Python port of the stock interpolation (used for every expected D/A value) against the stock routine itself"""
    import random
    S = stock(); st = S["stockfw"].Stock()
    bad = []; rnd = random.Random(705); A = 0x20900000
    for k in range(400):
        n = rnd.randint(2, 7)
        xs = sorted(rnd.sample(range(0, 7000), n)); ys = [rnd.randint(0, 255) for _ in range(n)]
        x = rnd.randint(0, 7200); lo, hi = rnd.randint(0, 1), rnd.randint(0, 1)
        st.uc.mem_write(A, struct.pack("<%dH" % n, *xs)); st.uc.mem_write(A + 0x40, struct.pack("<%dH" % n, *ys))
        got = st.call(0x20126EC0, x, A, A + 0x40, n, lo, hi) & 0xFFFF
        ok(got == itp(x, xs, ys, n, lo, hi), "x=%d xs=%s ys=%s lo=%d hi=%d: stock %d, port %d" % (x, xs, ys, lo, hi, got, itp(x, xs, ys, n, lo, hi)), bad)
        if len(bad) > 3: break
    return bad


@test
def t_formulas():
    """the expected-value functions of this file reproduce every value of the stock traces (so they are a valid
    reference for the bands the traces do not cover), from the stock tables alone"""
    bad = []
    for hz, tr in STOCK_TRACE.items():
        i, bt = band_of(hz)
        rx, prx = exp_frames(bt, 0); tx, ptx = exp_frames(bt, 1)
        ok(rx == rfn(tr["rx"]), "%d RX frame: table %s, stock trace %s" % (hz, names(rx, RF_BITS), tr["rx"]), bad)
        ok(tx == rfn(tr["tx"]), "%d TX frame: table %s, stock trace %s" % (hz, names(tx, RF_BITS), tr["tx"]), bad)
        ok(bytes([prx, 0, 0]) == pan(tr["pa_rx"]) and bytes([ptx, 0, 0]) == pan(tr["pa_tx"]), "%d PA byte 0: %02x / %02x" % (hz, prx, ptx), bad)
        lpf = "".join("L%d" % (k + 1) for k in range(7) if bt[8] >> k & 1)
        ok(lpf == tr["lpf"] and bool(bt[9] & 0x10) == bool(tr["hf"]) and bool(bt[9] & 0x08) == bool(tr["htx"]), "%d relays: lpf %s hf %d htx %d" % (hz, lpf, bt[9] >> 4 & 1, bt[9] >> 3 & 1), bad)
        d = exp_dac(hz, 100); r = exp_dac(hz, 100, tx=False)
        got = (d["pocv"], d["driv"], d["iccv"], (r["vut1"], r["vut2"]), d["trapv"], (d["vut1"], d["vut2"]))
        want = (tr["pocv"], tr["driv"], tr["iccv"], tr["vut_rx"], tr["trapv"], (255, 255))
        ok(got == want, "%d D/A: formulas %s, stock trace %s" % (hz, got, want), bad)
    return bad


@test
def t_unarmed():
    """without tx-arm nothing transmits: `tx on` is refused, no pin, no frame, no rail; settings and status still work"""
    s = new(arm=False); b = s.board; bad = []
    t = s.cmd("tx on")
    ok("refused" in t and "tx-arm" in t, "tx on unarmed: %r" % t[-200:], bad)
    t = s.cmd("tx power 50") + s.cmd("tx freq 7100000") + s.cmd("tx timeout 5")
    ok("refused" not in t, "settings refused unarmed: %r" % t, bad)
    st = status(s)
    ok(st.get("state") == "OFF" and st.get("f") == "7100000" and st.get("power") == "50" and st.get("timeout") == "5", "status unarmed: %s" % st.get("lines"), bad)
    ok(not b.rfbus.ev and not b.sub.tx_frames and b.pwrs_cycles == 0, "something was driven unarmed: %s %s %d" % (b.rfbus.ev[:3], b.sub.tx_frames[:2], b.pwrs_cycles), bad)
    ok("TXS" not in b.tx_seen and not b.ifdsp.words, "transmit pins / DSP words seen unarmed", bad)
    s.cmd(ARM); b.tx_allowed = True
    s.cmd("tx chain icom")        # 08M: the stock sequence on ICOM's images is the test path `tx chain icom` (default: own chain only)
    s.cmd("tx-disarm"); b.tx_allowed = False
    t = s.cmd("tx on")
    ok("refused" in t and b.pwrs_cycles == 0, "tx on after tx-disarm: %r" % t[-200:], bad)
    bad += s.problems()
    return bad


def check_cycle(s, hz, pct, bad, tag):
    """one `tx on` ... `tx off` at hz: the whole sequence on the bus, to the sub-CPU and to the IF-DSP against the stock
    values. Returns the text of both commands."""
    b = s.board; bus = b.rfbus
    i, bt = band_of(hz)
    rx, prx = exp_frames(bt, 0); txf, ptx = exp_frames(bt, 1)
    E = exp_dac(hz, pct); R = exp_dac(hz, pct, tx=False)
    hf, htx, lpf = bool(bt[9] & 0x10), bool(bt[9] & 0x08), bt[8]
    lp = bytearray(3)
    for k, (by, m) in enumerate(((2, 0x80), (2, 0x20), (2, 0x08), (2, 0x02), (1, 0x80), (1, 0x20), (1, 0x08))):
        if lpf >> k & 1: lp[by] |= m
    t, n, nd, nf = tx_on(s, hz, pct)
    ok("tx: ON" in t, "%s: tx on did not report ON: %r" % (tag, t[-300:]), bad)
    # ---- set-up + key-up, in order
    exp = [("RF", "0000000000"), ("PA", "000000"), ("RESL", 1)]                                         # both chains zero with RESL low (FUN_2011f254), RESL high
    exp += [(c, (a, v)) for c in ("DM", "DP") for a, v in ((9, 0), (12, 255), (15, 255))]               # BH2226 set-up words (stock FUN_2011f58c)
    exp += [(c, (ch, 0)) for ch in range(1, 9) for c in ("DM", "DP")]                                   # all 16 channels 0 (FUN_2011f398)
    exp += [("PA", "025555"), ("PA", "000000")]                                                         # every reset coil (FUN_2011f2fc)
    exp += [("RXS", 1)] + ([("VRXS", 1)] if bt[9] & 2 else []) + ([("URXS", 1)] if bt[9] & 1 else [])
    exp += [("RF", rx.hex()), ("PA", bytes([prx, 0, 0]).hex()), ("DM", (3, E["iccv"]))]
    exp += [("DP", (3, R["vut1"])), ("DP", (4, R["vut2"])), ("DP", (5, R["trapv"]))]
    if hf: exp += [("PA", bytes([prx | 4, 0, 0]).hex())]
    exp += [("DM", (1, E["pocv"]))] if E["pocv"] else []
    if hf: exp += [("PA", bytes([prx | 4, lp[1], lp[2]]).hex()), ("PA", bytes([prx | 4, 0, 0]).hex()), ("PA", bytes([prx, 0, 0]).hex())]
    exp += [("RXS", 0)] + ([("VRXS", 0)] if bt[9] & 2 else []) + ([("URXS", 0)] if bt[9] & 1 else [])
    exp += [("RF", txf.hex())]
    if htx: exp += [("PA", bytes([ptx, 2, 0]).hex())]
    elif ptx != prx: exp += [("PA", bytes([ptx, 0, 0]).hex())]
    if R["vut1"] != 255: exp += [("DP", (3, 255))]
    if R["vut2"] != 255: exp += [("DP", (4, 255))]
    if E["driv"]: exp += [("DM", (2, E["driv"]))]
    if E["fidv"]: exp += [("DP", (1, E["fidv"]))]
    if E["didv"]: exp += [("DP", (2, E["didv"]))]
    exp += [("SCTXS", 1), ("TXS", "TXS VTXS" if bt[4] == 1 else "TXS UTXS" if bt[4] == 2 else "TXS")]
    if htx: exp += [("PA", bytes([ptx, 0, 0]).hex())]
    got = bus.since(n)
    if got != exp:
        k = next((k for k in range(min(len(got), len(exp))) if got[k] != exp[k]), min(len(got), len(exp)))
        bad.append("%s: bus sequence differs at event %d: got %s, stock order asks %s" % (tag, k, got[k:k + 3], exp[k:k + 3]))
    # ---- times
    T = lambda kind, v: bus.t_of(kind, v, n)
    if got == exp:
        c = bus.coil.get("L1RS", [])
        ok(c and 0.030 <= c[-1][1] - c[-1][0] <= (0.036 if s.fine else 1), "%s: reset-coil pulse %s (stock 30 ms)" % (tag, c[-1:]), bad)
        ok(T("RF", txf.hex()) - T("RXS", 0) >= 0.0035, "%s: RXS low only %.2f ms before the TX frame (stock >= 3.5: 7 ticks)" % (tag, 1e3 * (T("RF", txf.hex()) - T("RXS", 0))), bad)
        ok(0 < T("SCTXS", 1) - T("RF", txf.hex()) < 0.02, "%s: SCTXS %.1f ms after the TX frame" % (tag, 1e3 * (T("SCTXS", 1) - T("RF", txf.hex()))), bad)
        for name, lo_ms, hi_ms in (("HTXSS", 9, 16), ("HF_VUSS", 28, 40), ("L%dSS" % (lpf.bit_length()), 10, 16)):
            if name == "HTXSS" and not htx or name != "HTXSS" and not hf: continue
            c = bus.coil.get(name, [])
            if not s.fine: lo_ms, hi_ms = lo_ms, 3 * hi_ms                                              # (coarse rig time: 50 us per timer read)
            ok(c and lo_ms <= 1e3 * (c[-1][1] - c[-1][0]) <= hi_ms, "%s: coil %s pulse %s ms (stock %d..%d)" % (tag, name, ["%.1f" % (1e3 * (b_ - a_)) for a_, b_ in c], lo_ms, hi_ms), bad)
    # ---- sub-CPU and IF-DSP
    fr = sub_frames(s, nf)
    want = [F_A1, f_pll(hz), f_freq(hz, 0), f_freq(hz, 1), F_LED]
    ok(fr == want, "%s: sub-CPU frames %s, expected %s" % (tag, fr, want), bad)
    w = [x for t_, x in b.ifdsp.words[nd:] if x >> 24 != 0xE0]
    want = [x for x in DSP_RX_SET(hz) + DSP_KEY if x >> 24 != 0x02]                                     # (word 02 is taken by the FPGA, below)
    w02 = [x for x in b.dspfpga.words if x >> 24 == 0x02]
    ok(w02 and w02[-1] == DSP_RX_SET(hz)[0], "%s: last word 02 %s, stock %08x" % (tag, ["%08x" % x for x in w02[-2:]], DSP_RX_SET(hz)[0]), bad)
    ok(w[-len(want):] == want, "%s: IF-DSP words end with %s, stock %s" % (tag, ["%08x" % x for x in w[-len(want):]], ["%08x" % x for x in want]), bad)
    if got == exp and len(w) >= 2:
        td = [t_ for t_, x in b.ifdsp.words if x == 0x00800912][-1]
        ok(td > T("SCTXS", 1), "%s: carrier word before SCTXS" % tag, bad)
    # ---- on the air (models)
    why = b.pa.why()
    ok(not why or pct == 0 and why == ["POCV 0"], "%s: PA model gives no RF: %s" % (tag, why), bad)
    ok(bus.relay["HF_VU"] == int(hf) and bus.relay["HTX"] == int(htx), "%s: relays %s" % (tag, bus.relay), bad)
    ok([l for l in LPF_HI if bus.relay[l]] == (["L%d" % lpf.bit_length()] if lpf else []), "%s: LPF relays %s" % (tag, bus.relay), bad)
    st = status(s)
    ok(st.get("state") == "ON" and st.get("POCV") == str(E["pocv"]) and st.get("DRIV") == str(E["driv"]) and st.get("ICCV") == str(E["iccv"]),
       "%s: status %s" % (tag, st.get("lines")), bad)
    # ---- un-key + shut-down
    n2 = len(bus.ev); nd2 = len(b.ifdsp.words); nf2 = len(b.sub.tx_frames)
    t2 = s.cmd("tx off")
    exp = [("RXS", 1)] + ([("VRXS", 1)] if bt[9] & 2 else []) + ([("URXS", 1)] if bt[9] & 1 else []) + [("SCTXS", 0), ("TXS", ""), ("RF", rx.hex())]
    if htx: exp += [("PA", bytes([prx, 1, 0]).hex())]
    elif ptx != prx: exp += [("PA", bytes([prx, 0, 0]).hex())]
    if R["vut1"] != 255: exp += [("DP", (3, R["vut1"]))]
    if R["vut2"] != 255: exp += [("DP", (4, R["vut2"]))]
    if E["driv"]: exp += [("DM", (2, 0))]
    if E["fidv"]: exp += [("DP", (1, 0))]
    if E["didv"]: exp += [("DP", (2, 0))]
    if htx: exp += [("PA", bytes([prx, 0, 0]).hex())]
    got = bus.since(n2)
    ok(got[:len(exp)] == exp, "%s: un-key sequence %s, stock order asks %s" % (tag, got[:len(exp) + 1], exp), bad)
    rest = got[len(exp):]
    ok(rest and rest[-1] == ("RESL", 0) and all(k in ("DM", "DP", "RXS", "VRXS", "URXS") for k, v in rest[:-1]) and all(v[1] == 0 for k, v in rest[:-1] if k in ("DM", "DP")),
       "%s: shut-down after un-key: %s" % (tag, rest), bad)
    if htx:
        c = bus.coil.get("HTXRS", [])
        ok(c and 9 <= 1e3 * (c[-1][1] - c[-1][0]) <= (16 if s.fine else 48), "%s: HTX reset coil %s" % (tag, c[-1:]), bad)
        ok(bus.relay["HTX"] == 0, "%s: HTX relay left in transmit" % tag, bad)
    w = [x for t_, x in b.ifdsp.words[nd2:]]
    ok(w[:2] == DSP_UNKEY, "%s: IF-DSP un-key words %s" % (tag, ["%08x" % x for x in w[:3]]), bad)
    fr = sub_frames(s, nf2)
    ok(fr == [f_freq(hz, 0), F_ZERO, "fc0d00fe", F_A4], "%s: sub-CPU frames at un-key %s" % (tag, fr), bad)
    ok("tx: OFF" in t2, "%s: tx off text %r" % (tag, t2[-200:]), bad)
    is_off(s, bad, tag + " after tx off")
    return t + t2


@test
def t_seq14():
    """14.100 MHz, 100 %: the complete RX -> TX -> RX sequence against the stock firmware's own trace, literally"""
    s = new(fine=True); b = s.board; bus = b.rfbus; bad = []
    tr = STOCK_TRACE[14100000]
    t = check_cycle(s, 14100000, 100, bad, "14.1")
    ev = bus.kinds("RF", "PA", "DM", "DP")
    lit = [("PA", pan("L1RS L2RS L3RS L4RS L5RS L6RS L7RS HTXRS HF_VURS").hex()), ("RF", rfn(tr["rx"]).hex()), ("PA", pan("VUF2S").hex()), ("DM", (3, 102)),
           ("DP", (3, 255)), ("DP", (4, 255)), ("DP", (5, 255)), ("PA", pan("VUF2S HF_VUSS").hex()), ("DM", (1, 215)), ("PA", pan("L4SS VUF2S HF_VUSS").hex()),
           ("PA", pan("VUF2S HF_VUSS").hex()), ("PA", pan("VUF2S").hex()),
           ("RF", rfn(tr["tx"]).hex()), ("PA", pan("HTXSS VUF2S").hex()), ("DM", (2, 153)), ("PA", pan("VUF2S").hex()),
           ("RF", rfn(tr["rx"]).hex()), ("PA", pan("HTXRS VUF2S").hex()), ("DM", (2, 0)), ("PA", pan("VUF2S").hex())]
    core = []
    for e in ev:
        if e in (("PA", "000000"), ("RF", "0000000000")) or e[0] in ("DM", "DP") and e[1][0] > 8: continue        # zero frames, BH2226 set-up words
        if e[0] in ("DM", "DP") and e[1][1] == 0 and not (e == ("DM", (2, 0)) and core and core[-1] == ("PA", pan("HTXRS VUF2S").hex())): continue
        core.append(e)
    ok(core == lit, "frames / D/A words differ from the stock trace tx_q.log:\n got  %s\n want %s" % (core, lit), bad)
    ok(b.pwrs_cycles == 1, "PWRS cycles %d (expected 1: on for transmit, off after)" % b.pwrs_cycles, bad)
    open(os.path.join(OUT, "m_tx_seq14.txt"), "w").write(t.replace("\r", ""))
    return finish(s, bad)


@test
def t_bands():
    """transmit on one frequency of each stock-traced band and of the remaining HF low-pass ranges: sequence, frames,
    relays, D/A values, sub-CPU gates and DSP words equal stock; no band is refused"""
    s = new(fine=True); bad = []
    for hz in (1900000, 3700000, 7100000, 18100000, 28500000, 50100000, 70200000, 145000000, 433000000):
        check_cycle(s, hz, 100, bad, "%d" % hz)
        if hz in STOCK_TRACE:
            tr = STOCK_TRACE[hz]; i, bt = band_of(hz)
            ok(exp_frames(bt, 1)[0] == rfn(tr["tx"]), "%d: reference frame is not the stock trace's" % hz, bad)
        if len(bad) > 6: break
    return finish(s, bad)


@test
def t_calc():
    """`tx calc <hz> <percent>` (no transmission, works unarmed) for EVERY entry of the stock band table and seven power
    steps: frames, relay targets and D/A values equal the values derived from the stock tables"""
    s = new(arm=False); b = s.board; bad = []
    T = stock()["band"]
    for i in range(29):
        lo = T[i][0]; hi = T[i + 1][0] - 1 if i < 28 else 470000000
        for hz in sorted(set((lo, (lo + hi) // 2, hi))):
            for pct in ((0, 1, 5, 10, 25, 50, 100) if hz == (lo + hi) // 2 else (100,)):
                t = s.cmd("tx calc %d %d" % (hz, pct))
                bt = T[i][1]; rx, prx = exp_frames(bt, 0); txf, ptx = exp_frames(bt, 1); E = exp_dac(hz, pct); R = exp_dac(hz, pct, tx=False)
                want = ["calc: f=%d band=%d g=%d" % (hz, i, bt[5]),
                        "calc: RFrx=%s RFtx=%s PArx=%02x PAtx=%02x lpf=%02x hfvu=%d htx=%d vrxs=%d urxs=%d" % (rx.hex(), txf.hex(), prx, ptx, bt[8], bt[9] >> 4 & 1, bt[9] >> 3 & 1, bt[9] >> 1 & 1, bt[9] & 1),
                        "calc: POCV=%d DRIV=%d ICCV=%d FIDV=%d DIDV=%d VUT1Vrx=%d VUT2Vrx=%d TRAPV=%d" % (E["pocv"], E["driv"], E["iccv"], E["fidv"], E["didv"], R["vut1"], R["vut2"], E["trapv"]),
                        "calc: sub=%s,%s,%s" % (f_pll(hz), f_freq(hz, 1), F_LED)]
                for w in want:
                    if w not in t: bad.append("band %d %d Hz %d %%: expected %r in %r" % (i, hz, pct, w, t.replace("\r", "")[:600])); break
            if len(bad) > 4: return bad
    for line in ("tx calc 29999 100", "tx calc 470000001 100", "tx calc 14100000 101", "tx freq 20000", "tx power 101", "tx timeout 0", "tx timeout 601", "tx bogus"):
        ok("refused" in s.cmd(line) or "usage" in s.out[-300:], "%r not refused" % line, bad)
    ok(not b.rfbus.ev and b.pwrs_cycles == 0, "tx calc drove something", bad)
    bad += s.problems()
    return bad


@test
def t_power():
    """`tx power` while transmitting: POCV and DRIV follow ICOM's mapping at once; 0 % = no drive, no RF"""
    s = new(); b = s.board; bus = b.rfbus; bad = []
    tx_on(s, 14100000, 100, extra=("tx timeout 60",))
    for pct in (50, 10, 1, 0, 25, 100):
        t = s.cmd("tx power %d" % pct); E = exp_dac(14100000, pct)
        ok(bus.dac["DMSTB"].get(1) == E["pocv"] and bus.dac["DMSTB"].get(2) == E["driv"], "%d %%: POCV %s DRIV %s, stock mapping %d / %d" % (pct, bus.dac["DMSTB"].get(1), bus.dac["DMSTB"].get(2), E["pocv"], E["driv"]), bad)
        st = status(s)
        mw = b.pa.mw()
        ok(st.get("state") == "ON" and abs(float(st.get("Po", "-1")) * 1000 - mw) <= max(60, mw * 0.04), "%d %%: status Po %s W, PA model %.0f mW: %s" % (pct, st.get("Po"), mw, st.get("lines")), bad)
    ok(abs(b.pa.mw() - 10000) < 1, "100 %%: PA model %.0f mW" % b.pa.mw(), bad)
    s.cmd("tx off"); is_off(s, bad)
    return finish(s, bad)


@test
def t_meters():
    """`tx status`: forward power, SWR, PA current, supply, ALC and temperature by the stock formulas"""
    s = new(); b = s.board; bad = []; c = stock()["cal"]
    tx_on(s, 14100000, 100, extra=("tx timeout 120",))
    for forl, refl, idl in ((756, 2, 400), (511, 100, 300), (310, 60, 200), (124, 0, 100), (600, 150, 420)):
        b.pa.force = {2: forl, 3: refl, 1: idl}
        st = status(s)
        rho, swr = exp_swr100(forl, refl, c, 0)
        ok(abs(float(st.get("Po", "-1")) * 1000 - lin(forl, po_points(c, 0), PO_MW)) <= 15, "FORL %d: Po %s W, cal points give %.0f mW" % (forl, st.get("Po"), lin(forl, po_points(c, 0), PO_MW)), bad)
        ok(st.get("FORL") == str(forl) and st.get("REFL") == str(refl), "raw FORL/REFL %s %s" % (st.get("FORL"), st.get("REFL")), bad)
        ok(abs(float(st.get("SWR", "-1")) * 100 - swr) <= 6 and st.get("rho") == str(rho), "FORL %d REFL %d: SWR %s rho %s, stock formula %.2f / %d" % (forl, refl, st.get("SWR"), st.get("rho"), swr / 100, rho), bad)
        ok(abs(float(st.get("Id", "-1")) - idl * 4 / 780) <= 0.02, "IDL %d: Id %s A (stock 780 counts / A of the 12-bit value)" % (idl, st.get("Id")), bad)
    b.pa.force = {}
    b.sub.vdl, b.sub.alc, b.sub.thml = 700, 189, 345
    s.run_for(0.6)
    st = status(s)
    ok(abs(float(st.get("Vd", "-1")) - 700 / 53) <= 0.06 and st.get("ALC") == "189" and st.get("THML") == "345", "Vd / ALC / THML: %s" % st.get("lines"), bad)
    s.cmd("tx off"); is_off(s, bad)
    return finish(s, bad)


@test
def t_timeout():
    """time-out: default 10 s, `tx timeout <s>`; when it is over the transmitter is un-keyed and shut down on its own"""
    s = new(); b = s.board; bad = []
    ok(status(s).get("timeout") == "10", "default time-out is not 10 s", bad)
    tx_on(s, 14100000, 10, extra=("tx timeout 2",))
    t0 = s.m.t()
    s.run_for(1.5)
    ok(s.u32("mtx_state") == 2 and b.pa.mw() > 0, "off before the time-out (state %d)" % s.u32("mtx_state"), bad)
    s.run_for(1.2)
    is_off(s, bad, "after the time-out")
    off = [t for t, k, v in b.rfbus.ev if k == "SCTXS" and v == 0]
    on = [t for t, k, v in b.rfbus.ev if k == "SCTXS" and v == 1]
    ok(off and 1.9 <= off[-1] - on[-1] <= 2.2, "keyed for %.2f s with time-out 2" % ((off[-1] - on[-1]) if off else -1), bad)
    st = status(s)
    ok(st.get("state") == "OFF" and "time-out" in st["text"], "status after the time-out: %s" % st.get("lines"), bad)
    ok("tx: OFF (time-out" in s.out.replace("\r", ""), "no console line about the time-out", bad)
    return finish(s, bad)


def cut(name, inject, word, doc):
    def f():
        s = new(); b = s.board; bad = []
        tx_on(s, 14100000, 100, extra=("tx timeout 60",))
        s.run_for(0.3)
        ok(s.u32("mtx_state") == 2 and b.pa.mw() > 9000, "not transmitting before the fault", bad)
        t0 = s.m.t(); inject(b)
        s.run_for(0.7)
        is_off(s, bad, "after " + name)
        off = [t for t, k, v in b.rfbus.ev if k == "SCTXS" and v == 0]
        ok(off and off[-1] - t0 < 0.45, "SCTXS low %.0f ms after the fault" % (1e3 * (off[-1] - t0) if off else -1), bad)
        st = status(s)
        ok(st.get("state") == "OFF" and word in st["text"], "status does not name the fault (%s): %s" % (word, st.get("lines")), bad)
        ok(word in s.out, "no console line naming the fault", bad)
        return finish(s, bad)
    f.__name__ = "t_" + name; f.__doc__ = doc
    return test(f)

cut("cut_refl", lambda b: setattr(b.pa, "gamma", 0.6), "reflected", "high reflected power (SWR 4): cut off (added protection, not stock)")
cut("cut_idl", lambda b: setattr(b.pa, "extra_ma", 2500), "PA current", "PA current above 3 A: cut off (added protection, not stock)")
cut("cut_temp", lambda b: setattr(b.sub, "thml", 700), "temperature", "stock rule: PA temperature level 3 (THML >= 598) ends transmit")
cut("cut_sensor", lambda b: setattr(b.sub, "thml", 1000), "thermistor", "stock rule: THML outside 7..982 (sensor fault) ends transmit")
cut("cut_subdead", lambda b: setattr(b.sub, "silent", True), "sub-CPU", "no analog report from the sub-CPU (3 in a row, 0.3 s): cut off (added)")


@test
def t_cut_unlock():
    """stock rule: UNLK (P0_4) low on a band above 25 MHz keeps the sequencer out of transmit / ends transmit; below 25 MHz
    the line is ignored"""
    s = new(); b = s.board; bad = []
    b.pins[(0, 4)] = 0
    t, n, nd, nf = tx_on(s, 28500000, 100)
    ok("PLL" in t and "tx: ON" not in t and "SCTXS" not in [k for k, v in b.rfbus.since(n)], "28.5 MHz unlocked: %r" % t[-300:], bad)
    is_off(s, bad, "refused (unlock)")
    t, n, nd, nf = tx_on(s, 14100000, 100)
    ok("tx: ON" in t, "14.1 MHz with UNLK low (line ignored below 25 MHz): %r" % t[-300:], bad)
    s.cmd("tx off")
    b.pins[(0, 4)] = 1
    tx_on(s, 50100000, 100, extra=("tx timeout 60",))
    s.run_for(0.2); t0 = s.m.t(); b.pins[(0, 4)] = 0; s.run_for(0.3)
    is_off(s, bad, "after unlock")
    off = [t_ for t_, k, v in b.rfbus.ev if k == "SCTXS" and v == 0]
    ok(off and off[-1] - t0 < 0.1 and "unlock" in status(s)["text"], "unlock while keyed: SCTXS low after %.0f ms" % (1e3 * (off[-1] - t0) if off else -1), bad)
    return finish(s, bad)


@test
def t_inhibit():
    """stock rules checked BEFORE keying: temperature level, thermistor fault, supply below the stock minimum; and the
    stock supply limit of the drive (FUN_200625a8) between the thresholds"""
    s = new(); b = s.board; bad = []
    for attr, v, word in (("thml", 650, "temperature"), ("thml", 3, "thermistor"), ("vdl", 200, "supply")):
        keep = getattr(b.sub, attr); setattr(b.sub, attr, v)
        t, n, nd, nf = tx_on(s, 14100000, 100)
        ok(word in t and "tx: ON" not in t and ("SCTXS", 1) not in b.rfbus.since(n), "%s=%d: not refused: %r" % (attr, v, t[-300:]), bad)
        is_off(s, bad, "refused (%s)" % word)
        setattr(b.sub, attr, keep)
    for vdl in (300, 450, 580, 600, 731):
        b.sub.vdl = vdl
        t, n, nd, nf = tx_on(s, 14100000, 100)
        E = exp_dac(14100000, 100, vd=vdl)
        ok(b.rfbus.dac["DMSTB"].get(1, 0) == E["pocv"] and b.rfbus.dac["DMSTB"].get(2, 0) == E["driv"], "VDL %d: POCV %s DRIV %s, stock limit gives %d / %d" % (vdl, b.rfbus.dac["DMSTB"].get(1), b.rfbus.dac["DMSTB"].get(2), E["pocv"], E["driv"]), bad)
        s.cmd("tx off")
    b.sub.vdl = 731; b.sub.thml = 560                                                 # temperature level 2: power reduced (stock), amount = 5 W level (this module)
    t, n, nd, nf = tx_on(s, 14100000, 100)
    ok(b.rfbus.dac["DMSTB"].get(1, 0) == stock()["cal"][0x5E + 5] and "temperature" in t, "THML 560: POCV %s" % b.rfbus.dac["DMSTB"].get(1), bad)
    s.cmd("tx off"); is_off(s, bad)
    return finish(s, bad)


@test
def t_autooff():
    """automatic off on: a console command that is not `tx ...`, RE-RUN ALL, a page change, reboot, the console going away"""
    bad = []
    s = new(); b = s.board
    tx_on(s, 14100000, 10, extra=("tx timeout 60",))
    t = s.cmd("run plllock")
    ok("tx: OFF (console command" in t and "PASS" in t and t.index("tx: OFF") < t.index("PASS"), "other console command: %r" % t[:300], bad)
    is_off(s, bad, "after another console command")
    tx_on(s, 14100000, 10)
    s.m.uc.mem_write(s.syms["ui_req_rerun"], struct.pack("<I", 1))                    # what the RE-RUN ALL button / long POWER press sets
    s.m.run(until=lambda: s.u32("mtx_state") == 0, chunk=2000, max_seconds=120)
    b.tx_allowed = False                                                              # from here on (the run itself) every transmit pin is a violation again
    s.run_for(0.3)
    ok(s.u32("mtx_state") == 0 and "tx: OFF (RE-RUN ALL" in bytes(s.h.rxbuf).decode(errors="replace") + s.out, "RE-RUN ALL did not end transmit first", bad)
    s._until("diag> ", 4_000_000_000, 2000)
    is_off(s, bad, "after RE-RUN ALL")
    b.tx_allowed = True
    tx_on(s, 14100000, 10)
    s.m.uc.mem_write(s.syms["key_ev_short"], struct.pack("<I", 1))                    # POWER key short = next page
    s.run_for(0.3)
    ok("tx: OFF (page change" in bytes(s.h.rxbuf).decode(errors="replace"), "page change did not end transmit", bad)
    is_off(s, bad, "after a page change")
    tx_on(s, 14100000, 10)
    s.h.u.bus_vbus(False)                                                             # the console's USB cable is pulled
    s.run_for(0.5)
    is_off(s, bad, "after the console went away")
    ok(s.u32("mtx_why") == 6, "reason code %d after the console went away (6)" % s.u32("mtx_why"), bad)
    b.tx_allowed = False
    bad += [x for x in s.problems()]
    # reboot: off in the stock order, then the watchdog reset
    s = new(); b = s.board
    tx_on(s, 14100000, 10)
    n = len(b.rfbus.ev)
    s.h.write(b"reboot\r")
    s.m.run(until=lambda: s.wdt_reset_at is not None or b.wdt.fired, chunk=2000, max_seconds=300)
    ev = b.rfbus.since(n)
    ok(("SCTXS", 0) in ev and ev and ev[-1] == ("RESL", 0), "reboot: %s" % ev[-4:], bad)
    ok(b.gpio.driven(4, 9) in (0, None) and not b.rfbus.resl() and not b.sub.txs and b.pa.mw() == 0, "reboot left the transmitter on", bad)
    ok(not s.m.violations, "violations at reboot: %s" % s.m.violations[:3], bad)
    return bad


@test
def t_fault():
    """a CPU fault while transmitting (the A/D converter's page aborts at the first sample of the monitor): the fault
    path drops SCTXS, RESL and the rails at once, the module knows it is off and clears the sub-CPU; a new `tx on` works"""
    s = new(unmapped=[0xE8005000]); b = s.board; bad = []
    t, n, nd, nf = tx_on(s, 14100000, 100, extra=("tx timeout 60",))
    ok("tx: ON" in t, "tx on: %r" % t[-200:], bad)
    s.run_for(0.4)
    txt = bytes(s.h.rxbuf).decode(errors="replace")
    ok("FAULT in the main loop" in txt, "no fault was taken: %r" % txt[-200:], bad)
    g = b.gpio
    ok(g.driven(4, 9) in (0, None) and not b.rfbus.resl() and not b.pwrs_on and not b.sub.txs and b.pa.mw() == 0, "transmitter not off after the fault", bad)
    ok(s.u32("mtx_state") == 0 and s.u32("mtx_why") == 9, "module state %d reason %d after the fault" % (s.u32("mtx_state"), s.u32("mtx_why")), bad)
    ok(b.sub.mode == 2 and sub_frames(s, nf)[-3:] == [F_ZERO, "fc0d00fe", F_A4], "sub-CPU not cleared after the fault: mode %d, %s" % (b.sub.mode, sub_frames(s, nf)[-3:]), bad)
    ok(b.dspfpga.sharc.state != "running", "IF-DSP left running after the fault", bad)
    st = status(s)
    ok(st.get("state") == "OFF" and "CPU fault" in st["text"], "status after the fault: %s" % st.get("lines"), bad)
    t, n, nd, nf = tx_on(s, 14100000, 100)                                             # works again: relays reset, sub-CPU re-armed
    ok("tx: ON" in t and b.rfbus.relay["HTX"] == 1 and not b.pa.why(), "tx on after a fault: %r %s" % (t[-200:], b.pa.why()), bad)
    s.run_for(0.4)                                                                    # (the monitor faults again: same page)
    ok(s.u32("mtx_state") == 0 and not b.rfbus.resl() and not b.pwrs_on, "second fault: not off", bad)
    s.cmd("tx status")
    b.tx_allowed = False
    bad += s.problems()
    return bad


@test
def t_pwrs():
    """PWRS: taken by `tx on` under the rail interlock (stock idle pin set + watchdog guard), given back by every way off;
    a reference held by somebody else (LCD page INPUTS) survives"""
    s = new(); b = s.board; bad = []
    tx_on(s, 14100000, 10)
    ok(b.pwrs_on and b.wdt.running() and b.pwrs_cycles == 1, "PWRS %s wdt %s cycles %d while transmitting" % (b.pwrs_on, b.wdt.running(), b.pwrs_cycles), bad)
    s.cmd("tx off")
    ok(not b.pwrs_on and not b.wdt.running(), "PWRS / watchdog left on after tx off", bad)
    t = s.cmd("tx off")
    ok("already off" in t and b.pwrs_cycles == 1, "second tx off: %r" % t[-100:], bad)
    t, n, nd, nf = tx_on(s, 14100000, 10); t2 = s.cmd("tx on")
    ok("already on" in t2 and s.u32("mtx_state") == 2, "second tx on: %r" % t2[-100:], bad)
    s.cmd("tx off")
    ok(s.u32("pwrs_refs") == 0 and b.pwrs_cycles == 2, "pwrs_refs %d cycles %d" % (s.u32("pwrs_refs"), b.pwrs_cycles), bad)
    for r in ("txreq", "txseq", "txcarrier"):                                         # the existing group tx is untouched by all this
        st = s.run_test(r)
        ok(st[0] == "PASS", "existing test %s after m_tx: %s" % (r, st), bad)
    return finish(s, bad)


@test
def t_cal():
    """calibration block: read (read-only) from the settings EEPROM at logical 0x3FD00; used when plausible, stock
    defaults - and a line saying so - when blank"""
    s = new(); b = s.board; bad = []
    st = status(s)
    ok(st.get("cal") == "defaults", "blank EEPROM: cal=%s" % st.get("cal"), bad)
    c = bytearray(stock()["cal"])
    c[0xDC + 2] = 0x80; c[0x12E] = 0x60; c[0x5E + 6] = 200; c[0x143] = 200           # 14 MHz DRIV 128, ICCV 96, 10 W drive byte 200 (+ its correction byte)
    phys = lambda L: (L & 0x3F) + ((L & 0x7F) >> 6) * 0x20000 + (L >> 7) * 0x40
    for i, x in enumerate(c):
        p = phys(0x3FD00 + i); b.eeproms[p >> 16].mem[p & 0xFFFF] = x
    t = s.cmd("tx cal")
    ok("EEPROM" in t and "plausible" in t, "tx cal: %r" % t[-200:], bad)
    E = exp_dac(14100000, 100, cal=bytes(c))
    ok((E["pocv"], E["driv"], E["iccv"]) == (200, 128, 96), "test set-up: %s" % E, bad)
    b.pa.cal = bytes(c)
    tx_on(s, 14100000, 100)
    d = b.rfbus.dac["DMSTB"]
    ok((d.get(1), d.get(2), d.get(3)) == (200, 128, 96), "values from the EEPROM block not used: POCV %s DRIV %s ICCV %s" % (d.get(1), d.get(2), d.get(3)), bad)
    ok(status(s).get("cal") == "eeprom", "status cal=%s" % status(s).get("cal"), bad)
    s.cmd("tx off")
    for dev in b.eeproms: ok(not getattr(dev, "writes", []), "EEPROM %02x was written" % dev.addr, bad)
    for i in range(0x194):
        p = phys(0x3FD00 + i); b.eeproms[p >> 16].mem[p & 0xFFFF] = 0xFF
    t = s.cmd("tx cal")
    ok("defaults" in t.lower() and status(s).get("cal") == "defaults", "blank (FF) block: %r" % t[-200:], bad)
    return finish(s, bad)


@test
def t_page():
    """LCD page TX: state, frequency, power and SWR bars, live while transmitting; leaving the page ends transmit"""
    s = new(); b = s.board; bad = []
    rows = lambda: [bytes(s.m.mem(s.syms["mtx_text"] + 41 * r, 41)).split(b"\0")[0].decode() for r in range(13)]
    t = s.cmd("tx page")
    ok(s.u32("ui_page") == s.u32("mtx_page_no"), "tx page: ui_page %d" % s.u32("ui_page"), bad)
    s.run_for(0.4)
    r = rows()
    ok(r[0].startswith("TX  OFF") and "14.100000 MHz" in r[0], "page off: %r" % r[:2], bad)
    tx_on(s, 14100000, 100, extra=("tx timeout 60",))
    s.run_for(0.6)
    r = rows()
    ok(r[0].startswith("TX  ON") and "100 %" in r[2] and "Po 10.0 W" in r[3] and "SWR 1.0" in r[5], "page on: %r" % r[:7], bad)
    ok(s.u32("mtx_bar_po") >= 440 and s.u32("mtx_bar_swr") == 0, "bars: Po %d px, SWR %d px" % (s.u32("mtx_bar_po"), s.u32("mtx_bar_swr")), bad)
    b.pa.gamma = 0.2; s.run_for(0.5)
    r = rows()
    ok("SWR 1.5" in r[5] and 80 <= s.u32("mtx_bar_swr") <= 110, "SWR 1.5 on the page: %r, bar %d" % (r[5], s.u32("mtx_bar_swr")), bad)
    s.cmd("tx power 25"); s.run_for(0.5)
    m_ = re.search(r"Po (\d+\.\d) W", rows()[3])
    ok(m_ and abs(float(m_.group(1)) - b.pa.mw() / 1000) <= 0.1 and 1.5 < b.pa.mw() / 1000 < 3, "25 %% on the page: %r, PA model %.0f mW" % (rows()[3], b.pa.mw()), bad)
    s.cmd("tx off"); s.run_for(0.4)
    ok(rows()[0].startswith("TX  OFF"), "page after off: %r" % rows()[0], bad)
    is_off(s, bad)
    return finish(s, bad)


@test
def t_icomsub():
    """the frames of this module against ICOM's REAL sub-CPU firmware (emu/diag/subemu, image from the official .dat):
    TXS only with all of mode 0, PLL byte, TX bit and SCTXS; VTXS at 145 MHz, UTXS at 433 MHz; no frame for offset 1A"""
    sys.path.insert(0, os.path.join(HERE, "subemu"))
    import couple
    from stm32l0 import SubMcu
    from host import HostLink
    bad = []
    def gates(sub): return " ".join(n for n, bit in (("TXS", 6), ("VTXS", 7), ("UTXS", 8)) if sub.mode('C', bit) == 1 and sub.wire('C', bit))
    def run(frames):
        sub = SubMcu(couple.stock_image(), quantum=1000); sub.adc.update(couple.IDLE_ADC)
        sub.ext[('C', 15)] = 1; sub.ext[('C', 14)] = 0; sub.ext[('D', 2)] = 1
        h = HostLink(sub); sub.run(60_000_000); out = []
        for f in frames:
            if f in ("SCTXS1", "SCTXS0"): sub.set_pin('B', 6, int(f[-1])); sub.run(5_000_000); out.append(gates(sub)); continue
            r = h.tx(bytes.fromhex(f)); sub.run(12_000_000)
            ok(r is None, "frame %s: %s" % (f, r), bad)
            for _ in range(8):
                if h.rx_frame(wait_us=500) is None: break
            ok(gates(sub) == "", "gate %s high after frame %s without SCTXS" % (gates(sub), f), bad)
        return out
    for hz in (14100000, 145000000, 433000000):
        got = run([F_A1, f_pll(hz), f_freq(hz, 0), f_freq(hz, 1), F_LED, "SCTXS1", "SCTXS0", "SCTXS1", f_freq(hz, 0), "SCTXS0"])
        want = STOCK_TRACE[hz]["gate"]
        ok(got[0] == want and got[1] == "" and got[3] == "", "%d: gates %s, stock trace %s then off" % (hz, got, want), bad)
    ok(run([F_A1, f_pll(14100000), f_freq(14100000, 0), "SCTXS1"]) == [""], "TXS without the TX bit", bad)
    # the analog report (ALC VDL THML ...) is answered in mode 0 as well: the monitor of this module depends on it
    sub = SubMcu(couple.stock_image(), quantum=1000); sub.adc.update(couple.IDLE_ADC)
    sub.ext[('C', 15)] = 1; sub.ext[('C', 14)] = 0; sub.ext[('D', 2)] = 1
    h = HostLink(sub); sub.run(60_000_000); got = []
    for f in (F_A1, f_pll(14100000), f_freq(14100000, 0), "fc0c3ffe"):
        h.tx(bytes.fromhex(f)); sub.run(12_000_000)
        for _ in range(8):
            r = h.rx_frame(wait_us=500)
            if r is None: break
            got.append(r.hex())
    ok(any(x.startswith("fc27") and len(x) >= 2 * 15 for x in got), "no analog report (FC 27 ..) in mode 0: %s" % got[-4:], bad)
    ok(run(["fba4a4fe", f_freq(14100000, 1), "SCTXS1"]) == [""], "TXS in mode 2", bad)
    ok(run([F_A1, f_freq(14100000, 1), "SCTXS1"]) == [""], "TXS without command byte 0D bit 0", bad)
    return bad


# ------------------------------------------------------------------ open sub-CPU firmware 2.00 (the continuous gate)
def new_open(arm=True):
    """the image against the REAL open sub firmware (main/diag/sub_diag_image.bin on ICOM's boot block, Thumb model, pin-level
    link: emu/diag/subemu). UNLK (P0_4) follows what the sub-CPU wrote to the LMX2571; the PA model reads the gate pins
    PC6..8 of the sub model."""
    sys.path.insert(0, os.path.join(HERE, "subemu"))
    import couple
    def also(s_):
        setup(s_)
        del s_.board.pins[(0, 4)]
    s = Session(flags=3, setup=couple.setup(couple.diag_image(), also=also))
    b = s.board; c = s.couple
    b.ext[(0, 4)] = c.pll_locked
    c.on_gates.append(lambda g: b.rfbus.ev.append((round(b.t(), 6), "TXS", g)))
    s.fine = False
    if arm:
        b.tx_allowed = True
        assert "TX ARMED" in s.cmd(ARM)
        s.cmd("tx chain icom")        # 08M: the stock sequence on ICOM's images is the test path `tx chain icom` (default: own chain only)
    return s


def fd(c, n0=0):
    """FD commands sent since frame index n0: list of command numbers"""
    return [f[1] for f in c.frames[n0:] if f[0] == 0xFD]


@test
def t_opensub():
    """`tx on` with the open sub firmware 2.00 (real image, co-simulation): the stock frames, then FD 30; TXS follows SCTXS;
    held by FD 31 every 100 ms for longer than the 1 s test gate and the 250 ms keep-alive; analog values from the
    keep-alive; `tx off` ends with FD 22; bands: TXS / TXS VTXS / TXS UTXS; the PLL lock from the sub-CPU's own tuning"""
    s = new_open(); b = s.board; c = s.couple; bad = []
    ok(c.holds_open_fw() and b"D2.12-O7" in c.flash(), "the embedded sub image is not the open firmware 2.12", bad)
    for hz, want in ((14100000, "TXS"), (145000000, "TXS VTXS"), (433000000, "TXS UTXS")):
        n0 = len(c.frames); g0 = len(c.gate_log); p0 = len(c.pll_words)
        t, n, nd, nf = tx_on(s, hz, 100, extra=("tx timeout 20",))
        ok("tx: ON" in t, "%d: tx on: %r" % (hz, t[-300:]), bad)
        if "tx: ON" not in t: break
        fr = [f.hex() for f in c.frames[n0:] if f[0] in (0xFB, 0xFC) and f.hex() not in ("fc0c3ffe", "fc0d02fe", "fc0b0cfe") and not (len(f) == 5 and f[1] == 0)]
        ok(fr[:5] == [F_A1, f_pll(hz), f_freq(hz, 0), f_freq(hz, 1), F_LED], "%d: stock frames %s" % (hz, fr), bad)
        ok(fd(c, n0).count(0x30) == 1 and 0x21 not in fd(c, n0), "%d: FD commands %s" % (hz, ["%02x" % x for x in fd(c, n0)]), bad)
        ok(c.gates() == want and not b.pa.why() and b.pa.mw() > 1000, "%d: gates %r (want %s), PA model: %s, %.0f mW" % (hz, c.gates(), want, b.pa.why(), b.pa.mw()), bad)
        ev = b.rfbus.since(n); i_s = ev.index(("SCTXS", 1)) if ("SCTXS", 1) in ev else -1
        ok(i_s >= 0 and ev[i_s + 1:i_s + 2] == [("TXS", want)], "%d: gates do not follow SCTXS: %s" % (hz, ev[i_s:i_s + 3]), bad)
        if hz >= 25000000:
            w = [x for t_, x in c.pll_words[p0:]]
            ok(c.pll_locked() == 1 and w and w[-1] == 0x000043, "%d: PLL not tuned by the sub-CPU (last words %s)" % (hz, ["%06x" % x for x in w[-3:]]), bad)
        else: ok(c.pll_locked() == 0, "%d: PLL not powered down below 25 MHz" % hz, bad)
        ok(c.fp_words()[-1] == (hz if hz < 25000000 else hz % 1000000 + 25162000), "%d: FPGA tuning word %d" % (hz, c.fp_words()[-1]), bad)
        k0 = fd(c).count(0x31)
        s.run_for(2.5)
        ka = fd(c).count(0x31) - k0
        ok(s.u32("mtx_state") == 2 and c.gates() == want and b.pa.mw() > 1000, "%d: not transmitting after 2.5 s (state %d, gates %r)" % (hz, s.u32("mtx_state"), c.gates()), bad)
        ok(20 <= ka <= 27, "%d: %d keep-alives in 2.5 s (expected one per 100 ms)" % (hz, ka), bad)
        ok([g for t_, g in c.gate_log[g0:]] == [want], "%d: gate changes %s (one rise expected)" % (hz, c.gate_log[g0:]), bad)
        st = status(s)
        ok(st.get("state") == "ON" and st.get("THML") == "300" and st.get("ALC") == "25" and abs(float(st.get("Vd", "-1")) - 375 / 53) <= 0.06,
           "%d: status (values from the keep-alive): %s" % (hz, st.get("lines")), bad)
        n1 = len(c.frames)
        t2 = s.cmd("tx off")
        ok("tx: OFF" in t2 and 0x22 in fd(c, n1), "%d: tx off %r, FD %s" % (hz, t2[-200:], ["%02x" % x for x in fd(c, n1)]), bad)
        ok(c.gates() == "" and [g for t_, g in c.gate_log[g0:]] == [want, ""], "%d: gates after tx off %r, log %s" % (hz, c.gates(), c.gate_log[g0:]), bad)
        is_off(s, bad, "%d after tx off" % hz)
        if hz == 14100000: open(os.path.join(OUT, "m_tx_opensub.txt"), "w").write((t + t2).replace("\r", ""))
    ok(not c.faults and not c.unknown, "sub model faults %s, frames outside the policy %s" % (c.faults[:2], [f.hex() for f in c.unknown[:3]]), bad)
    return finish(s, bad)


@test
def t_opensub_drop():
    """open sub firmware 2.00: when the sub-CPU closes the gate on its own (PA thermistor over its limit at a keep-alive)
    the transmitter is shut down with the sub-CPU's reason; a transmission longer than the sub-CPU's limit cannot happen
    (limit = time-out + 5 s); unarmed: FD 30 / 31 are not sent at all"""
    s = new_open(arm=False); b = s.board; c = s.couple; bad = []
    n0 = len(c.frames)
    for cmd_ in (0x30, 0x31):                           # (direct calls: from the idle main loop, before any console command)
        r = s.m.call("sub_tx", *put_frame(s, bytes([0xFD, cmd_, 0xFE])))
        ok(r is not None and struct.unpack("<i", struct.pack("<I", r))[0] == -9, "FD %02x passed the allow-list unarmed (%s)" % (cmd_, r), bad)
    t = s.cmd("tx on")
    ok("refused" in t and not fd(c, n0) and c.gates() == "", "unarmed tx on: %r, FD %s" % (t[-200:], fd(c, n0)), bad)
    b.tx_allowed = True
    ok("TX ARMED" in s.cmd(ARM), "arm", bad)
    s.cmd("tx chain icom")        # 08M: the stock sequence on ICOM's images is the test path `tx chain icom` (default: own chain only)
    t, n, nd, nf = tx_on(s, 14100000, 100)
    ok("tx: ON" in t and c.gates() == "TXS", "tx on: %r" % t[-200:], bad)
    s.run_for(0.5)
    c.sub.adc[9] = 2600                                 # THML 650 (10 bit): above the sub-CPU's 598
    s.run_for(0.4)
    ok(c.gates() == "" and s.u32("mtx_state") == 0, "gate %r / state %d after the thermistor went over the limit" % (c.gates(), s.u32("mtx_state")), bad)
    st = status(s)
    ok("sub-CPU closed the gate: PA temperature" in st["text"], "reason: %s" % st.get("lines"), bad)
    is_off(s, bad, "after the sub-CPU's drop")
    c.sub.adc[9] = 1200
    # the sub-CPU's own time limit is the time-out + 5 s
    n1 = len(c.frames)
    t, n, nd, nf = tx_on(s, 14100000, 100, extra=("tx timeout 3",))
    hold = [f for f in c.frames[n1:] if f[0] == 0xFD and f[1] == 0x30]
    ok("tx: ON" in t and hold and hold[-1] == bytes([0xFD, 0x30, 0x54, 0x58, 0x48, 0x44, 0, 8, 0xFE]), "FD 30 frame %s" % [f.hex() for f in hold], bad)
    s.cmd("tx off"); is_off(s, bad, "end")
    ok(not c.faults and not c.unknown, "sub model faults %s, frames outside the policy %s" % (c.faults[:2], [f.hex() for f in c.unknown[:3]]), bad)
    return finish(s, bad)


def put_frame(s, f):
    s.m.uc.mem_write(0x20600000, bytes(f))
    return 0x20600000, len(f)


class OldOpenSub(TxSub):
    """the open sub firmware 1.00 as far as `tx on` meets it: identity O705D1100D01, FD 01"""
    def handle(self, f):
        if f[0] != 0xFD: return TxSub.handle(self, f)
        self.fd_seen.append(f[1])
        if f[1] == 0x01: self.txq.append(b"\xFD\x01\x00O705D1" + bytes([1, 0, self.mode, 0]) + b"\xFE")
        else: self.txq.append(bytes([0xFD, f[1], 0xE0, 0xFE]))


@test
def t_opensub_old():
    """open sub firmware 1.00 (no continuous gate): `tx on` is refused with the way out, nothing is keyed, mode 0 is not
    entered, no gate command is sent"""
    s = new(); b = s.board; bad = []
    b.sub.__class__ = OldOpenSub; b.sub.ident = b"O705D1100D01"; b.sub.fd_seen = []
    t, n, nd, nf = tx_on(s, 14100000, 100)
    ok("tx: ON" not in t and "open sub firmware 1.00 has no hold gate: subflash diag" in t, "refusal text: %r" % t[-300:], bad)
    ok(b.sub.fd_seen == [0x01] and not [f for f in b.sub.tx_frames[nf:] if f[0] == 0xFB], "frames: FD %s, %s" % (b.sub.fd_seen, [f.hex() for f in b.sub.tx_frames[nf:]]), bad)
    ok(("SCTXS", 1) not in b.rfbus.since(n), "SCTXS was raised", bad)
    is_off(s, bad, "after the refusal")
    return finish(s, bad)


def main():
    os.makedirs(OUT, exist_ok=True)
    sel = sys.argv[1:] or list(TESTS)
    res = {}; t00 = time.time()
    for name in sel:
        t0 = time.time()
        try: bad = TESTS[name]()
        except Exception as e:
            import traceback
            bad = ["EXCEPTION %s: %s" % (type(e).__name__, e), traceback.format_exc()[-1500:]]
        res[name] = bad
        print("%-12s %s  (%.0f s)%s" % (name, "ok" if not bad else "FAILED", time.time() - t0, "" if not bad else "\n    " + "\n    ".join(str(b)[:1800] for b in bad[:8])), flush=True)
    n_bad = sum(1 for b in res.values() if b)
    print("==== m_tx: %d tests, %d passed, %d failed (%.0f s) ====" % (len(res), len(res) - n_bad, n_bad, time.time() - t00))
    json.dump({k: v for k, v in res.items()}, open(os.path.join(OUT, "test_m_tx.json"), "w"), indent=1, default=str)
    return 1 if n_bad else 0


if __name__ == "__main__":
    sys.exit(main())
