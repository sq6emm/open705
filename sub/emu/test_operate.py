"""Operate functions of the open sub firmware, version 2.00 (subfw/PROTOCOL.md):
  - identity / version,
  - PLL (LMX2571) and FPGA tuning word on the stock frames `FC 0D` bit 0 and `FC 06` frequency in mode 0:
    the SAME serial words as ICOM's application sends for the same frames (both run on the model),
  - FD 15 TUNE, FD 34 OP_STATUS, FD 35 AUTO_REPORT,
  - the continuous transmit gate FD 30 TX_HOLD / FD 31 TX_ALIVE / FD 33 TX_STATUS / FD 22 TX_OFF."""
import struct, unittest
from common import *
from test_diagfw import Rig, IMAGE, unpack10
import ifplan as P

HOLD = (0x30, ord('T'), ord('X'), ord('H'), ord('D'))
R_NONE, R_OFF, R_ALIVE, R_SCTXS, R_MODE, R_REQ, R_THM, R_HOT, R_SUPPLY, R_CAP, R_TEST = range(11)


def bcd(hz):
    d = '%010d' % hz
    return [int(d[i], 16) << 4 | int(d[i + 1], 16) for i in range(0, 10, 2)]


def pll_tap(s):
    words, bits = [], []

    def ck(lv):
        if lv and not s.wire('C', 11):
            bits.append(s.wire('C', 10))

    def le(lv):
        if lv and bits:
            words.append(int(''.join(map(str, bits)), 2))
        bits.clear()
    s.watch('C', 9, ck)
    s.watch('C', 11, le)
    return words


def fp_words(s):
    out = [int.from_bytes(bytes(b for b, stb, cfg in s.fp_bytes[i:i + 4]), 'big') for i in range(0, len(s.fp_bytes) - 3, 4)]
    del s.fp_bytes[:]
    return out


def take(words):
    w = list(words)
    del words[:]
    return w


class Op(Rig):
    """rig in a run mode with the PLL lines tapped"""
    def __init__(self, image=IMAGE, code=0xA1, sctxs=0):
        Rig.__init__(self, image)
        self.words = pll_tap(self.sub)
        for b in (6, 7, 8):
            self.sub.watch('C', b)
        self.sub.set_pin('B', 6, sctxs)
        if code:
            self.run(code)

    def pll_init(self, d=0x03):
        self.send(0xFC, 0x0D, d)
        self.l.us(12000)
        self.drain(5)
        return take(self.words)

    def freq(self, hz, tx=0, wait_us=12000):
        self.send(0xFC, 0x02, 0x04, 0, 0, 0, *bcd(hz), tx)
        self.l.us(wait_us)
        return take(self.words), fp_words(self.sub)

    def sctxs(self, lv, us=3000):
        self.sub.set_pin('B', 6, lv)
        self.l.us(us)

    def gate_edges(self, bit=6):
        return [(c, lv) for c, p, b, lv in self.sub.pinlog if p == 'C' and b == bit]

    def ready(self, hz=14100000):
        """mode 0, PLL started, frequency with the TX bit: everything FD 30 asks for"""
        self.pll_init()
        self.freq(hz, 0)
        self.freq(hz, 1)

    def alive(self):
        st, d = self.diag(0x31)
        return st, d

    def status(self):
        st, d = self.diag(0x33)
        assert st == 0
        return dict(gate=d[0], kind=d[1], reason=d[2], left=struct.unpack('>H', d[3:5])[0], secs=struct.unpack('>H', d[5:7])[0],
                    sctxs=d[7], drops=d[8])


SCRIPT = [(14100000, 0), (28500000, 0), (28500100, 0), (29500000, 0), (50100000, 0), (51100000, 0), (70200000, 0),
          (74799999, 0), (74800000, 0), (118000000, 0), (145000000, 0), (145000000, 1), (145000000, 0), (146000000, 0),
          (199999999, 0), (300000000, 0), (400000000, 0), (430500000, 0), (433000000, 0), (438500000, 0), (470000000, 0),
          (24999999, 0), (25000000, 0), (7074010, 0), (145000000, 1), (30000, 0)]


def tuning(image):
    r = Op(image)
    out = {'init': r.pll_init()}
    for hz, tx in SCRIPT:
        w, fp = r.freq(hz, tx)
        out[(hz, tx)] = (w, [x for x in fp if x])           # ICOM's application sends a word 0 before the first one
    out['CE'] = r.sub.wire('C', 12)
    out['gates'] = r.gate_edges() + r.gate_edges(7) + r.gate_edges(8)
    out['fault'] = r.sub.fault
    return out


class Version(unittest.TestCase):
    def test_identity_says_version_2_12(self):
        r = Rig()
        self.assertIn(b'open705 sub diag O705D1 v2.12, ram ok', bytes(r.sub.console))
        r.run(0xA4)
        img = r.report(0x0D, 0x02)
        self.assertEqual(bytes(img[i] for i in range(3, 15)), b'O705D1212D01')
        st, d = r.diag(1)
        self.assertEqual((st, d[:6], d[6:8]), (0, b'O705D1', b'\x02\x12'))
        self.assertIn(b'D2.12-O7', IMAGE)


class StockTuning(unittest.TestCase):
    maxDiff = None

    def test_same_pll_and_fpga_words_as_icoms_application(self):
        a, b = tuning(STOCK), tuning(IMAGE)
        self.assertEqual(len(a['init']), 47)
        self.assertEqual(a['init'][-2:], [0x170304, 0x001042])                  # started, then powered down
        self.assertEqual(a[(145000000, 1)], ([0x170344, 0x000042, 0x168A68, 0x143022, 0x124968, 0x000043], [25162000]))
        self.assertEqual(a[(430500000, 0)][1], [25662000])
        self.assertTrue(any(w >> 16 == 0x15 for w in a[(430500000, 0)][0]))     # the special 430 MHz entry changes R21
        for k in a:
            self.assertEqual(a[k], b[k], k)
        self.assertEqual(b['gates'], [])


def parity_run(image, steps):
    """the same stock frames to an image in mode 0 (SCTXS low): PLL and FPGA words after each step"""
    r = Op(image)
    out = []
    for frame in steps:
        r.send(0xFC, *frame)
        r.l.us(12000)
        r.drain(5)
        out.append((frame, take(r.words), [x for x in fp_words(r.sub) if x]))
    out.append(('gates', r.gate_edges() + r.gate_edges(7) + r.gate_edges(8), r.sub.fault))
    return out


F7074 = bcd(7074000)
F145 = bcd(145000000)


class StockParity(unittest.TestCase):
    """command bytes ICOM's application acts on in mode 0 beyond the frequency (sub/PARITY.md items 1..4):
    the open firmware must send the same PLL and FPGA words (ICOM's extra zero word after a start is filtered)"""
    maxDiff = None

    def same(self, steps):
        a, b = parity_run(STOCK, steps), parity_run(IMAGE, steps)
        for x, y in zip(a, b):
            self.assertEqual(x, y)
        self.assertEqual(a[-1][1], [])                                          # no gate opened (SCTXS low)

    def test_offset_bytes_03_to_05_shift_the_tuning_word(self):
        self.same([(0x0D, 0x01), (0x02, 0x04, 0x01, 0x12, 0x34, *F7074, 0),       # receive offset +1234 Hz
                   (0x03, 0x05),                                                # subtract
                   (0x03, 0x02),                                                # transmit-only offset: none in receive
                   (0x0B, 0x01),                                                # TX bit: now applied (no gate: SCTXS low)
                   (0x0B, 0x00), (0x04, 0x00, 0x99), (0x03, 0x00),
                   (0x02, 0x04, 0x01, 0x05, 0x00, *F145, 0)])

    def test_pll_start_bit_is_one_shot(self):
        self.same([(0x0D, 0x01), (0x02, 0x04, 0, 0, 0, *F145, 0), (0x0D, 0x01), (0x0D, 0x01),
                   (0x02, 0x04, 0, 0, 0, *F145, 0), (0x0D, 0x02)])

    def test_power_down_bit_2(self):
        self.same([(0x0D, 0x01), (0x02, 0x04, 0, 0, 0, *F145, 0), (0x0D, 0x04), (0x0D, 0x00), (0x0D, 0x04),
                   (0x02, 0x04, 0, 0, 0, *F7074, 0), (0x0D, 0x00)])

    def test_frequency_before_the_first_start(self):
        self.same([(0x02, 0x04, 0, 0, 0, *F145, 0), (0x0D, 0x01), (0x02, 0x04, 0, 0, 0, *F7074, 0), (0x0D, 0x01)])

    def test_rewrite_and_resend_bits_4_and_5(self):
        self.same([(0x0D, 0x01), (0x02, 0x04, 0, 0, 0, *F145, 0), (0x0D, 0x10), (0x0D, 0x20),
                   (0x02, 0x04, 0, 0, 0, *F7074, 0), (0x0D, 0x10), (0x0D, 0x20)])


RX_BANDS = (475000, 1900000, 3600000, 7074000, 14100000, 28500000, 50100000, 145000000, 433000000)
SUB_DRIVEN = {'A': 0xFBF3, 'B': 0xFF0F, 'C': 0xFFFF, 'D': 0xFFFF, 'H': 0x0003}   # without PA2/PA3 (USART2 console, CP901
#    jig only, p86 crop 60,220), the link pins PB4..PB7 and PA10 FP_STB (a pulse: test_strobe_pulse_as_long_as_icoms)


def line_states(s):
    """every pin the sub-CPU drives: (port, output mask, levels, AF mask) - the receive path's view of the sub-CPU"""
    out = []
    for p, base in (('A', 0x50000000), ('B', 0x50000400), ('C', 0x50000800), ('D', 0x50000C00), ('H', 0x50001C00)):
        m, o = s.reg.get(base, 0), s.reg.get(base + 0x14, 0)
        outm = sum(1 << i for i in range(16) if (m >> 2 * i) & 3 == 1) & SUB_DRIVEN[p]
        afm = sum(1 << i for i in range(16) if (m >> 2 * i) & 3 == 2) & SUB_DRIVEN[p]
        out.append((p, outm, o & outm, afm))
    return out


def rx_lines(image, fd15=False):
    """receive only (TX bit 0, SCTXS low): the stock operate path the main firmware uses with ICOM's sub firmware
    (A1, FC 0D 07|03, frequency frame), or the open firmware's FD 15 in mode 2"""
    r = Op(image, code=0xA4 if fd15 else 0xA1)
    out = {}
    if fd15:
        r.send(0xFC, 0x02, 0x04)                                    # as the frequency frames' byte 02 (TEMP_PWS)
    if not fd15:
        r.pll_init(0x07)
    for hz in RX_BANDS:
        if fd15:
            st, d = r.diag(0x15, *struct.pack('>I', hz))
            assert st == 0, st
            r.l.us(12000)
            fp = [x for x in fp_words(r.sub) if x]
        else:
            r.send(0xFC, 0x0D, 0x07 if hz < 25000000 else 0x03)
            r.l.us(12000)
            w, fp = r.freq(hz, 0)
            fp = [x for x in fp if x]
        out[hz] = (line_states(r.sub), fp[-1:], r.gates())
    return out


class ReceiveLines(unittest.TestCase):
    """radio 2026-12-08: nothing received with the open sub firmware. Every line the sub-CPU drives must be in
    the same state as under ICOM's application for receive on HF, 50, 145 and 433 MHz (the RF front end itself -
    TXIFS RXIFS LOF*S TRAPS ... shift registers IC152..IC156 - is loaded by the MAIN CPU over RFSTB / MCK / MDAT:
    p85 -> J161 -> p89, not by the sub-CPU)"""
    maxDiff = None

    def test_same_lines_as_icom_in_operate_mode(self):
        a, b = rx_lines(STOCK), rx_lines(IMAGE)
        for hz in RX_BANDS:
            self.assertEqual(a[hz], b[hz], hz)
            self.assertEqual(a[hz][2], (0, 0, 0))

    def test_strobe_pulse_as_long_as_icoms(self):
        """FP_STB (PA10): ICOM raises it in the USART1 TC interrupt and lowers it at the next pass of its main loop
        (0x0800289A / 0x08002834): tens of us. The open firmware 2.00 gave 2 us - the only difference on the sub-CPU's
        lines found for the 'receiver hears nothing' report (radio 2026-12-08); a slow FPGA-side sampler would miss it"""
        for img in (STOCK, IMAGE):
            r = Op(img)
            r.sub.watch('A', 10)
            r.pll_init(0x07)
            del r.sub.pinlog[:]
            r.freq(7074000, 0, wait_us=50000)
            e = [(c, lv) for c, p, b, lv in r.sub.pinlog if (p, b) == ('A', 10)]
            highs = [(e[i + 1][0] - e[i][0]) / 16 for i in range(len(e) - 1) if e[i][1] == 1 and e[i + 1][1] == 0]
            self.assertTrue(highs, e)
            self.assertTrue(all(20 <= h <= 2000 for h in highs), (img is STOCK, highs))
            self.assertEqual(r.sub.wire('A', 10), 0)

    def test_fd15_in_panel_mode_gives_the_same_lines(self):
        a, b = rx_lines(STOCK), rx_lines(IMAGE, fd15=True)
        for hz in RX_BANDS:
            self.assertEqual(a[hz], b[hz], hz)


def icom_restart_words(f0, f1):
    """ICOM's application as the main firmware drives it (m_ifdsp ICOM path, the path that locks on the radio): the PLL
    restarted (FC 0D 03) with f1 known after f0 -> the PLL words of that restart"""
    r = Op(STOCK)
    for fr in ((0x0D, 0x07 if f0 < 25000000 else 0x03), (0x02, 0x04, 0, 0, 0, *bcd(f0), 0), (0x02, 0x04, 0, 0, 0, *bcd(f1), 0)):
        r.send(0xFC, *fr)
        r.l.us(15000)
    take(r.words)
    r.send(0xFC, 0x0D, 0x03)
    r.l.us(15000)
    return take(r.words)


class TuneLock(unittest.TestCase):
    """radio 2026-12-08 (sub 2.10, DIAG06W): no lock (UNLK low) from 25 MHz up with FD 15; with ICOM's sub it locks. On
    the radio ICOM's PLL is restarted (RESET, start-up set, LO registers, FCAL) and never goes through the power-down /
    power-up pair; 2.10's FD 15 went from powered down (R0 1042) to R23 0344 + R0 0042 + LO + FCAL. 2.11: FD 15 restarts the
    PLL like ICOM whenever it is down (or not started) from 25 MHz up"""
    maxDiff = None

    def fd15(self, r, hz):
        st, d = r.diag(0x15, *struct.pack('>I', hz))
        self.assertEqual(st, 0)
        r.l.us(5000)
        return take(r.words)

    def test_up_from_hf_is_icoms_restart(self):
        for f1 in (28072500, 50311500, 144172500, 432172500):
            r = Op(IMAGE, code=0xA4)
            self.fd15(r, 7074000)
            w, ref = self.fd15(r, f1), icom_restart_words(7074000, f1)
            self.assertEqual(w[1:], ref[1:], f1)
            self.assertTrue(w[0] >> 16 == 0 and w[0] & 0x2000, hex(w[0]))           # RESET (R0 | 2000)

    def test_first_tune_is_icoms_restart(self):
        r = Op(IMAGE, code=0xA4)
        w = self.fd15(r, 28072500)
        ref = icom_restart_words(28072500, 28072500)
        k = w.index(0x003042)                                                 # primed first (PowerUpSequence)
        self.assertEqual(w[k + 1:], ref[1:])                                  # then ICOM's restart from powered down
        self.assertEqual((w[0], w[1:k - 2], w[k - 2:k]), (0x002000, ref[1:], [0x170304, 0x001042]))

    def test_retune_while_up_is_incremental_as_icom(self):
        r = Op(IMAGE, code=0xA4)
        self.fd15(r, 28072500)
        self.assertEqual(self.fd15(r, 144172500), [0x168A68, 0x143022, 0x121A88, 0x000043])


US = 16                                                    # emulator cycles per microsecond (16 MHz, one instruction a cycle)


class PllTap:
    """the PLL lines with the cycle of each latch strobe and of each chip-enable edge"""
    def __init__(self, s):
        self.s, self.words, self.ce, bits = s, [], [], []

        def ck(lv):
            if lv and not s.wire('C', 11):
                bits.append(s.wire('C', 10))

        def le(lv):
            if lv and bits:
                self.words.append((s.cycles, int(''.join(map(str, bits)), 2)))
            bits.clear()
        s.watch('C', 9, ck)
        s.watch('C', 11, le)
        s.watch('C', 12, lambda lv: self.ce.append((s.cycles, lv)))


class PowerUpSequence(unittest.TestCase):
    """2026-12-21 (radio: the first lock after boot on 50..70 MHz sometimes fails, main v84 lock_watch works around it):
    the LMX2571 start follows TI SNAS654A 7.5.1 (p.15) with margin - CE HIGH, >= 100 us for the internal LDOs (here
    PLL_CE_SETTLE_US 2000 us; 2.12 had 200), R0 with RESET=1, R60 .. R1 in descending order, R0 with FCAL_EN = 1 LAST; and
    7.6.31 (p.34): >= 100 us between leaving power-down and the R0 with FCAL_EN. Times measured in emulator cycles (one per
    instruction: the chip runs the same delay loop about 1.7 x slower, so the radio's waits are longer).

    2026-12-21 later (radio, sub 2.12 rebuilt with the timing above, out/radio2/pll_reboot_2026-12-21.txt): 15 of 15 warm
    boots at 50.1 / 60 / 70.2 MHz still did not lock at the first FD 15 and locked at once after main's relock (FD 15 7.074 MHz,
    FD 15 f). On the emulator the two sequences differ in ONE word: the RESET word, R0 2000 (first start: shadow 0) against
    R0 3042 (after the power-down R23 0304 / R0 1042 of the HF visit). ICOM's own sub never starts that way either (at boot
    FC 0D 03 without a frequency: RESET 2000, the set, R23 0304 / R0 1042 = powered down; StockParity). Fix: the first FD 15
    from 25 MHz up after the chip enable PRIMES the PLL - it sends the boot words 2.12 sent, waits PLL_PRIME_US, powers down
    (R23 0304, R0 1042) and then sends the restart words of the HF visit (RESET 3042 ...): word for word the sequence that
    locked 15 of 15 times on the radio, without main's 300 ms timeout (2.12 rebuilt again: version unchanged)."""

    def first_tune(self, hz, plan=None):
        r = Rig()
        r.run(0xA4)
        t = PllTap(r.sub)
        args = struct.pack('>I', hz) + (bytes([plan]) if plan is not None else b'')
        st, d = r.diag(0x15, *args)
        self.assertEqual(st, 0)
        r.l.us(5000)
        return r, t, d

    def restart_after_hf(self, hz, plan=None):
        """the words of the radio's relock: boot, FD 15 7.074 MHz, then FD 15 hz (the restart from powered down)"""
        r = Rig()
        r.run(0xA4)
        t = PllTap(r.sub)
        self.assertEqual(r.diag(0x15, *struct.pack('>I', 7074000))[0], 0)
        r.l.us(5000)
        del t.words[:]
        args = struct.pack('>I', hz) + (bytes([plan]) if plan is not None else b'')
        self.assertEqual(r.diag(0x15, *args)[0], 0)
        r.l.us(5000)
        return [x for c, x in t.words]

    def check_start(self, w, hz, reset_word):
        """one start: R0 RESET first, R60 .. R1 descending, only the LO registers, R0 0043 (FCAL_EN) last"""
        regs = [x >> 16 for c, x in w]
        self.assertEqual((regs[0], w[0][1]), (0, reset_word), hz)
        tab = regs[1:45]
        self.assertEqual(tab, sorted(tab, reverse=True), hz)
        self.assertEqual((tab[0], tab[-1], len(set(tab))), (60, 1, 44), hz)
        self.assertNotIn(0, regs[1:-1], hz)
        self.assertEqual(w[-1][1], 0x000043, hz)
        self.assertTrue(all(17 <= x <= 22 for x in regs[45:-1]), regs)
        self.assertGreaterEqual((w[1][0] - w[0][0]) / US, 150, hz)                # RESET -> start-up set (PLL_RESET_US)
        self.assertGreaterEqual((w[-1][0] - w[44][0]) / US, 150, hz)              # start-up set -> FCAL (PLL_SET_US)

    def check_sequence(self, t, hz, plan=None):
        self.assertEqual([lv for c, lv in t.ce], [1], hz)                         # chip enable once, never dropped
        ce = t.ce[0][0]
        w = t.words
        resets = [i for i, (c, x) in enumerate(w) if x >> 16 == 0 and x & 0x2000]
        self.assertEqual(len(resets), 2, (hz, [hex(x) for c, x in w]))           # the priming start, then the restart
        k = resets[1]
        prime, down, start = w[:k - 2], w[k - 2:k], w[k:]
        self.check_start(prime, hz, 0x002000)                                     # the boot words of 2.12 (shadow 0)
        self.assertEqual([x for c, x in down], [0x170304, 0x001042], hz)          # powered down as the HF visit does
        self.assertGreaterEqual((down[0][0] - prime[-1][0]) / US, 1000, hz)       # FCAL -> power-down (PLL_PRIME_US)
        self.check_start(start, hz, 0x003042)                                     # the restart of the HF visit
        self.assertEqual([x for c, x in start], self.restart_after_hf(hz, plan), hz)   # word for word
        self.assertEqual([x for c, x in prime][1:], [x for c, x in start][1:], hz)     # the same set and LO words both times
        # times are taken at the latch strobe that ends a word; a word takes < 30 us to clock out, so CE -> start of
        # the RESET word >= its strobe - CE - 30 us
        gap_us = (w[0][0] - ce) / US - 30
        self.assertGreaterEqual(gap_us, 1500, 'CE -> RESET %.0f us' % gap_us)    # >= 15 x the data sheet's 100 us

    def test_first_tune_after_boot_follows_the_data_sheet(self):
        for hz, plan in ((50100000, 1), (60000000, 1), (70200000, 1), (145000000, None), (28072500, None)):
            r, t, d = self.first_tune(hz, plan)
            self.check_sequence(t, hz, plan)
            self.assertEqual((d[8] & 0x0F, d[9]), (0x0F, len(t.words)), hz)       # flags: on, started, changed, PRIMED (bit 3)

    def test_first_tune_below_25_mhz_is_not_primed(self):
        """FD 15 on HF first: ICOM's start, left powered down (R23 0304, R0 1042); the next FD 15 from 25 MHz up is the
        restart of the HF visit (RESET 3042) - no priming: it is already the sequence that locks"""
        r, t, d = self.first_tune(7074000)
        w = [x for c, x in t.words]
        self.assertEqual((w[0], w[-2:], len(w), d[8] & 8), (0x002000, [0x170304, 0x001042], 47, 0))
        del t.words[:]
        st, d = r.diag(0x15, *struct.pack('>I', 50100000), 1)
        r.l.us(5000)
        w = [x for c, x in t.words]
        self.assertEqual((st, w[0], [x for x in w if x >> 16 == 0 and x & 0x2000], d[8] & 8), (0, 0x003042, [0x003042], 0))

    def test_retune_and_relock_are_not_primed_again(self):
        """only the first start after the chip enable: a retune stays incremental, main's relock (7.074 MHz, f) is the plain
        restart; a stop of the run mode (chip disabled) primes again at the next first FD 15"""
        r, t, d = self.first_tune(70200000, 1)
        del t.words[:]
        r.diag(0x15, *struct.pack('>I', 50100000), 1); r.l.us(5000)
        self.assertEqual([x >> 16 for c, x in t.words][-1], 0)
        self.assertNotIn(True, [bool(x >> 16 == 0 and x & 0x2000) for c, x in t.words])
        del t.words[:]
        r.diag(0x15, *struct.pack('>I', 7074000), 1); r.l.us(5000)
        r.diag(0x15, *struct.pack('>I', 70200000), 1); r.l.us(5000)
        self.assertEqual([x for c, x in t.words if x >> 16 == 0 and x & 0x2000], [0x003042])
        r.mode(0xA3); r.l.us(8000)
        r.run(0xA4)
        del t.words[:], t.ce[:]
        st, d = r.diag(0x15, *struct.pack('>I', 70200000), 1); r.l.us(5000)
        self.assertEqual(([x for c, x in t.words if x >> 16 == 0 and x & 0x2000], d[8] & 8), ([0x002000, 0x003042], 8))

    def test_main_restart_with_the_sub_running(self):
        """2026-12-21 radio (sub 81ce9749 = 5cd7eb1, out/radio2/pll_reboot_prime_2026-12-21.txt): a main-CPU reboot without FB A3
        leaves the sub running (H3R3V) - mode, PLL state, chip enable high - while PWRS (the TCXO, OSCin) went off. Main's start
        sends FB A4 again (same mode: nothing reset here) and its first FD 15 on the same frequency wrote NO PLL word: no calibration
        on the returned reference, 15 of 15 relocks. Main now sends FD 12 PLL_OFF before the first FD 15 of a link (rtcore/rx.c
        pll_fresh): chip enable low, the PLL state AND the R0 shadow forgotten (as op_reset at a run-mode stop), so the next FD 15 is
        word for word the start of a freshly reset sub - the one that locked on the radio (RESET 2000 ..., then RESET 3042 ...)"""
        r, t, d = self.first_tune(70200000, 1)
        fresh = [x for c, x in t.words]
        r.send(0xFB, 0xA4, 0xA4)                                                  # main restarted: mode 2 again
        r.l.us(15000)
        del t.words[:], t.ce[:]
        st, d = r.diag(0x15, *struct.pack('>I', 70200000), 1)
        r.l.us(5000)
        self.assertEqual((st, t.words, d[8] & 8), (0, [], 0))                     # the radio's case: nothing written, nothing primed
        self.assertEqual(r.diag(0x12)[0], 0)                                      # FD 12 PLL_OFF
        r.l.us(2000)
        self.assertEqual([lv for c, lv in t.ce], [0], 'chip enable low')
        del t.words[:], t.ce[:]
        st, d = r.diag(0x15, *struct.pack('>I', 70200000), 1)
        r.l.us(5000)
        self.assertEqual((st, d[8] & 8), (0, 8), 'primed')
        self.check_sequence(t, 70200000, 1)                                       # CE once, RESET 2000 ... 1042, RESET 3042 ... 0043
        self.assertEqual([x for c, x in t.words], fresh)                          # the very words of a freshly reset sub

    def test_restart_after_hf_has_the_same_order_and_ce_stays_up(self):
        r, t, d = self.first_tune(7074000)
        self.assertEqual(r.sub.wire('C', 12), 1)                                  # (the PLL is started, then powered down)
        del t.words[:], t.ce[:]
        st, d = r.diag(0x15, *struct.pack('>I', 50100000), 1)
        self.assertEqual(st, 0)
        r.l.us(5000)
        self.assertEqual(t.ce, [])                                                # CE already high: no second LDO wait
        regs = [x >> 16 for c, x in t.words]
        self.assertEqual((regs[0], t.words[0][1] & 0x3000, t.words[-1][1]), (0, 0x3000, 0x000043))
        self.assertEqual(regs[1:45], sorted(regs[1:45], reverse=True))

    def test_power_down_exit_waits_before_fcal(self):
        """stock frames: FC 0D 03 starts the PLL and powers it down (no frequency yet); a frequency from 25 MHz up then
        powers it up (R23 0344, R0 0042 = POWERDOWN 0) and calibrates (R0 0043); 2.12 had only the changed LO register words in between (4 LO words + FCAL: 144 us emulated, strobe to strobe)"""
        r = Op()
        t = PllTap(r.sub)
        r.pll_init()
        del t.words[:]
        r.freq(145000000)
        w = [(c, x) for c, x in t.words]
        self.assertEqual([x for c, x in w][:2], [0x170344, 0x000042])
        self.assertEqual(w[-1][1], 0x000043)
        gap = (w[-1][0] - w[1][0]) / US - (len(w) - 2) * 30                       # minus the LO words and the FCAL word
        self.assertGreaterEqual(gap, 150, 'POWERDOWN 0 -> FCAL %.0f us besides the LO words' % gap)


class Tuning(unittest.TestCase):
    def test_frequency_before_pll_start_is_applied_at_the_start(self):
        r = Op()
        self.assertEqual(r.freq(145000000), ([], []))
        w = r.pll_init()
        self.assertEqual(len(w), 45 + 4)                                       # stays up (ICOM 0x08002F54: StockParity)
        self.assertEqual(w[45:], [0x168A68, 0x143022, 0x124968, 0x000043])
        self.assertEqual(fp_words(r.sub), [25162000])

    def test_no_tuning_from_stock_frames_in_panel_mode(self):
        r = Op(code=0xA4)
        self.assertEqual(r.pll_init(), [])
        self.assertEqual(r.freq(145000000), ([], []))
        self.assertEqual(r.sub.wire('C', 12), 0)

    def test_same_frame_again_writes_nothing(self):
        r = Op()
        r.pll_init()
        r.freq(433000000)
        self.assertEqual(r.freq(433000000), ([], []))
        self.assertEqual(r.freq(433000000, 1), ([], [25162000]))                # TX bit: the tuning word again (as stock)
        self.assertEqual(len(r.pll_init()), 45 + 4)                             # bit 0 is one-shot: a restart (ICOM)

    def test_bad_bcd_is_ignored(self):
        r = Op()
        r.pll_init()
        r.freq(145000000)
        r.send(0xFC, 0x06, 0x01, 0x4A, 0x00, 0x00, 0x00)
        r.l.us(12000)
        self.assertEqual((take(r.words), fp_words(r.sub)), ([], []))
        st, d = r.diag(0x34)
        self.assertEqual(struct.unpack('>I', d[3:7])[0], 145000000)

    def test_standby_powers_the_pll_down_and_a_new_start_is_needed(self):
        r = Op()
        r.pll_init()
        r.freq(145000000)
        self.assertEqual(r.sub.wire('C', 12), 1)
        r.mode(0xA3)
        r.l.us(8000)
        self.assertEqual((r.sub.wire('C', 12), r.sub.wire('C', 11)), (0, 0))
        r.run(0xA1)
        take(r.words)
        self.assertEqual(r.freq(145000000), ([], []))
        self.assertEqual(len(r.pll_init()), 45 + 4)

    def test_op_status(self):
        r = Op()
        st, d = r.diag(0x34)
        self.assertEqual((st, len(d), d[0], d[1], struct.unpack('>I', d[3:7])[0]), (0, 24, 0, 0, 0))
        r.pll_init()
        r.freq(433000000, 1)
        st, d = r.diag(0x34)
        mode, flags, band, hz, lo, word, r22, r20, r18, n = struct.unpack(">BBBIIIHHHH", d[:23])
        self.assertEqual((mode, flags, band, hz, lo, word), (0, 0x0F, 2, 433000000, 472350000, 25162000))
        self.assertEqual((r22, r20, r18, n), (0x8568, 0x3024, 0x9996, 47 + 6))
        r.freq(14100000)
        st, d = r.diag(0x34)
        self.assertEqual((d[1], d[2], struct.unpack('>I', d[7:11])[0], struct.unpack('>I', d[11:15])[0]), (0x09, 0, 0, 14100000))

    def test_raw_register_write_makes_the_next_tune_write_all_six(self):
        r = Op()
        r.pll_init()
        r.freq(145000000)
        self.assertEqual(r.diag(0x11, 20, 0x30, 0x55)[0], 0)
        take(r.words)
        w, fp = r.freq(146000000)
        self.assertEqual(w, [0x168A68, 0x150204, 0x143022, 0x13FC00, 0x127848, 0x110000, 0x000043])


class Tune(unittest.TestCase):
    def test_tune_in_panel_mode_starts_the_pll_and_tunes(self):
        r = Op(code=0xA4)
        st, d = r.diag(0x15, *struct.pack('>I', 145000000))
        word, lo, flags, n = struct.unpack('>IIBB', d)
        self.assertEqual((st, word, lo, flags, n), (0, 25162000, 184350000, 0x0F, 49 + 2 + 49))   # bit 3: primed
        w = take(r.words)
        self.assertEqual(len(w), 100)                                           # primed (PowerUpSequence), then the restart
        self.assertEqual(w[45:51], [0x168A68, 0x143022, 0x124968, 0x000043, 0x170304, 0x001042])
        self.assertEqual(w[96:], [0x168A68, 0x143022, 0x124968, 0x000043])     # 2.11: restart, stays up (TuneLock)
        self.assertEqual(fp_words(r.sub), [25162000])
        st, d = r.diag(0x15, *struct.pack('>I', 145012500))                     # inside the same MHz: only the tuning word
        self.assertEqual((st, struct.unpack('>IIBB', d)), (0, (25174500, 184350000, 0x01, 0)))
        self.assertEqual((take(r.words), fp_words(r.sub)), ([], [25174500]))
        st, d = r.diag(0x15, *struct.pack('>I', 7074000))                       # below 25 MHz: PLL powered down, word = frequency
        self.assertEqual((st, struct.unpack('>IIBB', d)), (0, (7074000, 0, 0x04, 2)))
        self.assertEqual((take(r.words), fp_words(r.sub)), ([0x170304, 0x001042], [7074000]))
        self.assertEqual(r.gate_edges(), [])

    def test_tune_arguments_and_modes(self):
        r = Op(code=0)
        self.assertEqual(r.diag(0x15, 0, 0, 0, 1)[0], 0xE2)                     # standby
        r.run(0xA1)
        self.assertEqual(r.diag(0x15, 0, 0, 1)[0], 0xE1)
        self.assertEqual(r.diag(0x15, *struct.pack('>I', 29999))[0], 0xE1)
        self.assertEqual(r.diag(0x15, *struct.pack('>I', 470000001))[0], 0xE1)
        self.assertEqual(r.diag(0x15, *struct.pack('>I', 470000000))[0], 0)

    def test_tune_is_refused_while_a_gate_is_open_or_enabled(self):
        r = Op()
        r.ready()
        self.assertEqual(r.diag(*HOLD)[0], 0)
        self.assertEqual(r.diag(0x15, *struct.pack('>I', 145000000))[0], 0xE3)
        self.assertEqual(take(r.words), [])


START_SET = {22: 0x9168, 21: 0x0204, 20: 0x3027, 19: 0xFC00, 18: 0xE2B0, 17: 0x0000}


class IfPlan(unittest.TestCase):
    """2.12: FD 15 with a fifth byte 1 tunes with the centred IF plan (subfw/ifplan.h, reference emu/ifplan.py): the IF of
    the tuned frequency at 38.85 MHz +- 100 kHz, the middle of the 38.35..39.35 MHz window (SM p.76), instead of anywhere
    in it (on its edge for a whole MHz). The plan stays for the stock frames (the transmitter's frames) until the next FD 15;
    FD 15 with four bytes (or the fifth byte 0) = ICOM's plan, and ICOM's main CPU never sends FD 15: stock behaviour."""
    maxDiff = None
    WANT = (89800000, 90000000, 95800000, 96000000, 97700000, 145500000, 437000000, 28074000, 50313000, 70154000, 144174000,
            432174000, 25000000, 29999999, 67199999, 74800000, 95849999, 95850000, 199999999, 400000000, 430000000, 438000000,
            469999999, 470000000)

    def setUp(self):
        self.regs = dict(START_SET)

    def tune(self, r, hz, *plan, st_want=0):
        st, d = r.diag(0x15, *struct.pack('>I', hz), *plan)
        self.assertEqual(st, st_want, hz)
        if st: return None
        r.l.us(5000)
        word, lo, flags, n = struct.unpack('>IIBB', d)
        w = take(r.words)
        for x in w:
            if 17 <= x >> 16 <= 22: self.regs[x >> 16] = x & 0xFFFF
        return word, lo, w, fp_words(r.sub)

    def shadow(self): return [self.regs[k] for k in (22, 21, 20, 19, 18, 17)]

    def check(self, hz, word, lo, fp):
        from fractions import Fraction
        self.assertEqual((lo, word, fp), (P.lo(hz, 1), P.word(hz, 1), [P.word(hz, 1)]), hz)
        self.assertLessEqual(abs(lo - hz - P.IF_CENTRE), 100000, hz)            # IF in 38.75..38.95 MHz
        self.assertEqual(lo - (P.FS - word), hz)                                 # f = LO - IF exactly (receive and transmit)
        self.assertEqual(self.shadow(), P.registers(lo, 1), hz)
        d2, _, d1, _ = P.divider(lo)
        self.assertEqual(P.lo_of_registers(self.shadow(), (d2, d1, 4, 8, 2)), Fraction(lo), hz)   # the LMX2571 gives exactly that LO
        self.assertTrue(P.VCO_MIN <= lo * d1 * d2 <= P.VCO_MAX, hz)

    def test_centred_lo_word_and_registers(self):
        r = Op(code=0xA4)
        shifted = [f for f in range(144000000, 146000000, 10000) if P.lo(f, 1) != (f + 50000) // 100000 * 100000 + P.IF_CENTRE][:4]
        self.assertTrue(shifted)
        for hz in self.WANT + tuple(shifted):
            word, lo, w, fp = self.tune(r, hz, 1)
            self.check(hz, word, lo, fp)
        st, d = r.diag(0x34)
        self.assertEqual((len(d), d[23]), (24, 1))                              # FD 34 byte 23: the plan

    def test_named_frequencies(self):
        """the stations / signals of the report: IF before (stock) and now"""
        for hz, stock_if, centred_if in ((90000000, 39350000, 38850000), (96000000, 39350000, 38850000), (97700000, 38650000, 38850000),
                                         (145500000, 38850000, 38850000), (437000000, 39350000, 38850000), (89800000, 38550000, 38900000)):
            self.assertEqual((P.if_hz(hz, 0), P.if_hz(hz, 1)), (stock_if, centred_if), hz)

    def test_retune_inside_the_lo_step_is_word_only(self):
        r = Op(code=0xA4)
        self.tune(r, 145500000, 1)
        for hz in (145520000, 145549999, 145450000):
            word, lo, w, fp = self.tune(r, hz, 1)
            self.assertEqual((w, lo, fp), ([], 184350000, [hz + P.FS - 184350000]), hz)
        word, lo, w, fp = self.tune(r, 145550000, 1)                             # the next 100 kHz step: new LO, FCAL
        self.check(145550000, word, lo, fp)
        self.assertEqual(w[-1], 0x000043)

    def test_plan_0_four_bytes_and_bad_plan(self):
        r = Op(code=0xA4)
        word, lo, w, fp = self.tune(r, 90000000, 1)
        self.assertEqual(lo, 128850000)
        word, lo, w, fp = self.tune(r, 90000000, 0)
        self.assertEqual((word, lo, fp), (25162000, 129350000, [25162000]))
        self.tune(r, 90000000, 1)
        word, lo, w, fp = self.tune(r, 90000000)                                 # four bytes: ICOM's plan (old main CPU firmware)
        self.assertEqual((word, lo), (25162000, 129350000))
        st, d = r.diag(0x34)
        self.assertEqual(d[23], 0)
        self.tune(r, 90000000, 2, st_want=0xE1)
        self.tune(r, 7074000, 1)                                                 # below 25 MHz: direct sampling, no LO
        self.assertEqual(self.tune(r, 7074000, 1)[:2], (7074000, 0))

    def test_plan_stays_for_the_stock_frames_and_the_transmit_frequency_is_exact(self):
        r = Op()                                                                 # mode 0 (FB A1), as the transmitter's key-up
        r.pll_init()
        r.freq(145000000)
        self.tune(r, 437000000, 1)                                               # the receiver's tune
        for hz, tx in ((437000000, 0), (437000000, 1), (437600000, 1), (145012500, 1), (29600000, 1)):
            r.freq(hz, tx)
            st, d = r.diag(0x34)
            lo, word = struct.unpack('>II', d[7:15])
            self.assertEqual((lo, word, d[23]), (P.lo(hz, 1), P.word(hz, 1), 1), hz)
            self.assertEqual(lo - (P.FS - word), hz)
        r.send(0xFC, 0x0D, 0x03)                                                 # the key-up's PLL start: restart, then the same LO
        r.l.us(15000)
        take(r.words)
        st, d = r.diag(0x34)
        self.assertEqual(struct.unpack('>II', d[7:15]), (P.lo(29600000, 1), P.word(29600000, 1)))
        self.tune(r, 437000000)                                                  # FD 15 with four bytes: ICOM's plan again
        r.freq(437600000, 1)
        st, d = r.diag(0x34)
        self.assertEqual(struct.unpack('>II', d[7:15]) + (d[23],), (476350000, 25762000, 0))

    def test_model_over_the_receive_range(self):
        """emu/ifplan.py alone, every 10 kHz of 25..200 and 400..470 MHz: VCO inside the data sheet's 4300..5376 MHz, IF
        within 100 kHz of 38.85 MHz, no integer-boundary spur closer than 50 kHz and no 1/2, 1/4, 1/8 one closer than 30 kHz
        to the carrier (ICOM's application moved its LO only for two such cases: 430 MHz (1/8, 25 kHz) and 438 MHz (integer,
        39 kHz), stock 0x080029F8), the LO on the 50 kHz grid (exact with the 2 kHz VCO step)"""
        for a, b in ((25000000, 200000000), (400000000, 470000001)):
            for hz in range(a, b, 10000):
                lo = P.lo(hz, 1)
                self.assertTrue(P.VCO_MIN <= P.vco(hz, 1) <= P.VCO_MAX, hz)
                self.assertLessEqual(abs(lo - hz - P.IF_CENTRE), 100000, hz)
                self.assertTrue(P.spur_ok(lo), hz)
                self.assertEqual(lo % 50000, 0, hz)
                self.assertEqual(P.word(hz, 0), hz % 1000000 + 25162000)        # (the stock rule, as before)


class AutoReport(unittest.TestCase):
    def test_analog_report_every_100_ms(self):
        r = Op(code=0xA4)
        r.send(0xFC, 0x02, 0x04)                                                # TEMP_PWS
        self.assertEqual(r.diag(0x35, 10, 0x3F), (0, bytes([10, 0x3F])))
        got = []
        t0 = r.sub.cycles
        while r.sub.cycles - t0 < 16000 * 1000:
            f = r.recv(20)
            if f:
                got.append((r.sub.cycles, f))
        self.assertTrue(9 <= len(got) <= 11, len(got))
        for c, (kind, p) in got:
            self.assertEqual((kind, p[0], len(p)), (0xFC, 0x27, 13))
        p = got[-1][1][1]
        self.assertEqual([unpack10(p[1 + 2 * i], p[2 + 2 * i]) for i in range(6)], [100 >> 2, 1500 >> 2, 1200 >> 2, 2000 >> 2, 2927 >> 2, 3723 >> 2])
        gaps = [(got[i + 1][0] - got[i][0]) / 16000 for i in range(len(got) - 1)]
        for g in gaps:
            self.assertAlmostEqual(g, 100, delta=25)
        self.assertEqual(r.diag(0x35, 0, 0), (0, bytes([0, 0])))
        self.assertEqual(r.drain(150), [])

    def test_arguments_and_end_in_standby(self):
        r = Op(code=0)
        self.assertEqual(r.diag(0x35, 10, 0x3F)[0], 0xE2)
        r.run(0xA1)
        self.assertEqual(r.diag(0x35, 1, 0x3F)[0], 0xE1)                        # shortest period 20 ms
        self.assertEqual(r.diag(0x35, 10, 0x40)[0], 0xE1)
        self.assertEqual(r.diag(0x35, 10)[0], 0xE1)
        self.assertEqual(r.diag(0x35, 5, 0x02), (0, bytes([5, 0x02])))
        k, p = r.recv(80)
        self.assertEqual((k, p[0], len(p)), (0xFC, 0x29, 3))
        r.mode(0xA3)
        r.l.us(8000)
        r.run(0xA1)
        self.assertEqual(r.drain(150), [])


class Hold(unittest.TestCase):
    def test_refusals(self):
        r = Op(code=0xA4, sctxs=1)
        self.assertEqual(r.diag(*HOLD)[0], 0xE2)                                # not mode 0
        r = Op(sctxs=1)
        self.assertEqual(r.diag(0x30, ord('T'), ord('X'), ord('O'), ord('N'))[0], 0xE1)
        self.assertEqual(r.diag(0x30)[0], 0xE1)
        self.assertEqual(r.diag(*HOLD, 0, 0)[0], 0xE1)                          # limit 0 s
        self.assertEqual(r.diag(*HOLD, 0x02, 0x95)[0], 0xE1)                    # limit 661 s
        self.assertEqual(r.diag(*HOLD), (0xE3, b'\x01'))                        # PLL not started (FC 0D bit 0)
        r.pll_init()
        self.assertEqual(r.diag(*HOLD), (0xE3, b'\x02'))                        # no frequency
        r.freq(14100000, 0)
        self.assertEqual(r.diag(*HOLD), (0xE3, b'\x03'))                        # TX bit not set
        r.freq(14100000, 1)
        self.assertEqual(r.alive(), (0xE3, bytes([0, 0])))                      # keep-alive without a hold
        self.assertEqual(r.gate_edges(), [])
        self.assertEqual(r.gates(), (0, 0, 0))
        st, d = r.diag(*HOLD)
        self.assertEqual((st, d), (0, bytes([0, 1])))                           # band 0, gates it will raise: TXS

    def test_stock_frames_and_sctxs_alone_never_open_the_gates(self):
        r = Op(sctxs=1)
        r.ready(145000000)
        r.send(0xFC, 0x02, 0x06)
        r.l.us(300000)
        self.assertEqual(r.gate_edges() + r.gate_edges(7), [])

    def test_gate_opens_when_sctxs_rises_and_follows_the_band(self):
        for hz, want, band in ((14100000, (1, 0, 0), 0), (50100000, (1, 0, 0), 0), (145000000, (1, 1, 0), 1), (433000000, (1, 0, 1), 2)):
            r = Op()
            r.ready(hz)
            st, d = r.diag(*HOLD)
            self.assertEqual((st, d[0], d[1]), (0, band, want[0] | want[1] << 1 | want[2] << 2), hz)
            r.l.us(20000)
            self.assertEqual(r.gates(), (0, 0, 0))                              # enabled, SCTXS still low
            c0 = r.sub.cycles
            r.sctxs(1)
            self.assertEqual(r.gates(), want, hz)
            self.assertLessEqual((r.gate_edges()[0][0] - c0) / 16000, 2.0)      # within 2 ms of SCTXS
            s = r.status()
            self.assertEqual((s['gate'], s['kind'], s['sctxs']), (want[0] | want[1] << 1 | want[2] << 2, 2, 1))

    def test_held_for_three_seconds_by_keep_alives(self):
        r = Op()
        r.ready(145000000)
        self.assertEqual(r.diag(*HOLD)[0], 0)
        r.sctxs(1)
        t0 = r.sub.cycles
        n = 0
        while r.sub.cycles - t0 < 3 * 16000000:
            t = r.sub.cycles
            st, d = r.alive()
            self.assertEqual((st, d[0], d[1]), (0, 3, 0))
            n += 1
            r.l.us(max(0, 100000 - (r.sub.cycles - t) // 16))
        self.assertGreaterEqual(n, 29)
        self.assertEqual(r.gates(), (1, 1, 0))
        self.assertEqual(r.gate_edges(), [(r.gate_edges()[0][0], 1)])           # one rise, never dropped
        self.assertEqual([lv for c, lv in r.gate_edges(7)], [1])
        s = r.status()
        self.assertEqual((s['reason'], s['secs'], s['drops']), (0, 3, 0))
        # analog values in the keep-alive answer: ALC VDL THML BTSENC VIN TEMP (10 bit), then seconds held
        self.assertEqual(struct.unpack('>6H', d[2:14]), (100 >> 2, 1500 >> 2, 1200 >> 2, 2000 >> 2, 2927 >> 2, 3723 >> 2))
        self.assertIn(struct.unpack('>H', d[14:16])[0], (2, 3))                 # the last keep-alive was sent just before 3 s

    def test_keep_alive_loss_closes_after_250_ms_and_stays_closed(self):
        r = Op()
        r.ready()
        r.diag(*HOLD)
        r.sctxs(1)
        self.assertEqual(r.alive()[0], 0)
        t = r.sub.cycles
        r.l.us(400000)
        self.assertEqual(r.gates(), (0, 0, 0))
        off = [c for c, lv in r.gate_edges() if lv == 0]
        self.assertEqual(len(off), 1)
        self.assertTrue(235 <= (off[0] - t) / 16000 <= 252, (off[0] - t) / 16000)
        self.assertEqual(r.alive(), (0xE3, bytes([0, R_ALIVE])))                # a late keep-alive does not reopen
        r.sctxs(0)
        r.sctxs(1)
        r.l.us(20000)
        self.assertEqual(r.gates(), (0, 0, 0))
        s = r.status()
        self.assertEqual((s['gate'], s['kind'], s['reason'], s['drops']), (0, 0, R_ALIVE, 1))

    def test_enabled_hold_expires_without_keep_alives_before_sctxs(self):
        r = Op()
        r.ready()
        r.diag(*HOLD)
        r.l.us(300000)
        r.sctxs(1, 20000)
        self.assertEqual(r.gate_edges(), [])
        self.assertEqual(r.status()['reason'], R_ALIVE)

    def test_sctxs_low_closes_at_once_and_ends_the_hold(self):
        r = Op()
        r.ready(433000000)
        r.diag(*HOLD)
        r.sctxs(1)
        self.assertEqual(r.gates(), (1, 0, 1))
        c0 = r.sub.cycles
        r.sctxs(0)
        self.assertEqual(r.gates(), (0, 0, 0))
        self.assertLessEqual(([c for c, lv in r.gate_edges() if lv == 0][0] - c0) / 16000, 2.0)
        r.sctxs(1, 20000)
        self.assertEqual(r.gates(), (0, 0, 0))
        self.assertEqual(r.alive(), (0xE3, bytes([0, R_SCTXS])))

    def test_explicit_off(self):
        r = Op()
        r.ready()
        r.diag(*HOLD)
        r.sctxs(1)
        st, d = r.diag(0x22)
        self.assertEqual((st, d[0]), (0, 1))
        self.assertEqual(r.gates(), (0, 0, 0))
        self.assertEqual(r.status()['reason'], R_OFF)
        r.l.us(20000)
        self.assertEqual(r.gates(), (0, 0, 0))

    def test_tx_bit_cleared_or_frequency_changed_closes(self):
        for frame in ((14100000, 0), (14200000, 1)):
            r = Op()
            r.ready()
            r.diag(*HOLD)
            r.sctxs(1)
            self.assertEqual(r.gates(), (1, 0, 0))
            r.freq(*frame, wait_us=3000)
            self.assertEqual(r.gates(), (0, 0, 0), frame)
            self.assertEqual(r.status()['reason'], R_REQ)
            r.freq(14100000, 1)
            r.l.us(20000)
            self.assertEqual(r.gates(), (0, 0, 0))

    def test_mode_change_and_reset_close(self):
        for code in (0xA4, 0xA3, 0xA2):
            r = Op()
            r.ready()
            r.diag(*HOLD)
            r.sctxs(1)
            self.assertEqual(r.gates(), (1, 0, 0))
            r.mode(code)
            r.l.us(2500)
            self.assertEqual(r.gates(), (0, 0, 0), hex(code))
        r = Op()
        r.ready()
        r.diag(*HOLD)
        r.sctxs(1)
        r.l.reset_pulse()
        self.assertEqual(r.gates(), (0, 0, 0))
        r.l.us(30000)
        r.run(0xA1)
        self.assertEqual(r.gates(), (0, 0, 0))
        self.assertEqual(r.status()['kind'], 0)

    def test_thermistor_temperature_and_supply_limits(self):
        for ch, val, cause, reason in ((9, 4000, 4, R_THM), (9, 20, 4, R_THM), (9, 2400, 5, R_HOT), (8, 1036, 6, R_SUPPLY)):
            r = Op()
            r.ready()
            keep = r.sub.adc[ch]
            r.sub.adc[ch] = val
            self.assertEqual(r.diag(*HOLD), (0xE3, bytes([cause])), (ch, val))
            r.sub.adc[ch] = keep
            self.assertEqual(r.diag(*HOLD)[0], 0)
            r.sctxs(1)
            self.assertEqual(r.alive()[0], 0)
            r.sub.adc[ch] = val
            st, d = r.alive()
            self.assertEqual((st, d[0], d[1]), (0xE3, 0, reason), (ch, val))
            self.assertEqual(r.gates(), (0, 0, 0))
            r.sub.adc[ch] = keep
            self.assertEqual(r.alive()[0], 0xE3)
        r = Op()                                                                # just inside the limits
        r.ready()
        r.sub.adc[9], r.sub.adc[8] = 2388, 1040                                 # THML 597, VDL 260
        self.assertEqual(r.diag(*HOLD)[0], 0)

    def test_time_limit(self):
        r = Op()
        r.ready()
        self.assertEqual(r.diag(*HOLD, 0, 1)[0], 0)                             # at most 1 s
        r.sctxs(1)
        t0 = r.sub.cycles
        while r.sub.cycles - t0 < 16000 * 1300:
            r.alive()
            r.l.us(80000)
        off = [c for c, lv in r.gate_edges() if lv == 0]
        self.assertEqual(len(off), 1)
        self.assertAlmostEqual((off[0] - t0) / 16000, 1000, delta=30)
        self.assertEqual(r.status()['reason'], R_CAP)

    def test_hold_and_test_gate_exclude_each_other(self):
        r = Op(sctxs=1)
        r.ready()
        self.assertEqual(r.diag(0x20, ord('T'), ord('X'), ord('O'), ord('N'))[0], 0)
        self.assertEqual(r.diag(0x21, 0, 50), (0, b'\x00'))
        self.assertEqual(r.diag(*HOLD), (0xE3, b'\x07'))
        r.l.us(520000)
        self.assertEqual(r.gates(), (0, 0, 0))
        self.assertEqual(r.status()['reason'], R_TEST)
        r.sctxs(0)
        self.assertEqual(r.diag(*HOLD)[0], 0)
        self.assertEqual(r.diag(0x20, ord('T'), ord('X'), ord('O'), ord('N'))[0], 0)
        self.assertEqual(r.diag(0x21, 0, 50), (0xE3, b'\x03'))
        self.assertEqual(r.gate_edges()[-1][1], 0)

    def test_console_shows_the_gate(self):
        r = Op()
        r.ready(145000000)
        r.diag(*HOLD)
        r.sctxs(1)
        r.sub.console_in += list(b'ot')
        r.alive()
        r.l.us(100000)
        r.alive()
        r.l.us(100000)
        out = bytes(r.sub.console).decode()
        self.assertIn('op 145000000 Hz tx 1 band 1 lo 184350000 word 25162000 pll on', out)
        self.assertIn('tx hold: gates 3', out)


if __name__ == '__main__':
    unittest.main(verbosity=2)
