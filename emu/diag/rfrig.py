"""Models for the rf / tx groups of the diagnostic firmware, attached to the DBoard of rig.py:

    s = Session(flags=3, setup=rfrig.setup)
    s.board.rfbus     RfBus: the RF/PA serial bus as the parts on it see it (docs/RX_CONTROL.md 5.1)
    s.board.sub       RfSub: DSub + report answers in mode 0 + a settable THML value + TXS log
    s.board.stuck     {(port, bit): level}: a pin whose level on the wire is forced (PPR reads it where
                      PPR shows the wire at all: see ppr() below)
    s.board.ppr_rule  "hw" (default) or "qemu": what PPR returns for an output with PBDC = 1

    s = Session(flags=3, setup=rfrig.setup_qemu)    the same board with the DEFAULTS OF THE QEMU MACHINE
                      (qemu_like(): PPR rule, key ladders, encoder lines, supply pins; sources named there)
    s.board.on_txs    callables run when the sub-CPU model raises TXS (fault injection)

RfBus (no model of this bus existed under emu/: the QEMU one, FP705_RFBUS in rz_a1h.c, is C):
  - one shift stream on MDAT (P6_0) / MCK (P6_1): a bit is taken on the rising MCK edge;
  - RFSTB (P6_2) rising latches the last 40 bits (IC152..IC156), PASTB (P6_5) the last 24 (IC601..IC603);
    frames are kept as bytes in transmission order, each byte LSB first ("byte 0 first, LSB first");
  - DMSTB (P6_3) / DPSTB (P6_6) = chip selects of the two BH2226: 12 bits while low, A0..A3 (LSB first)
    then D7..D0, channel = address (tx_jacks.md section 4); with RESL low the DACs are in reset;
  - RESL (P10_6) = output enable of both chains and DAC reset.
Policy violations it raises (in addition to rig.DGpio.check):
  outside the tx group: RESL high while DMSTB / DPSTB are not BOTH driven high (0.6: the receive path of
  main/diag/rf_path.c enables the chain outputs; the two DAC selects must be held inactive for all of that time),
  an RF frame on enabled outputs with TXIFS (byte 4 bit 7) or HFTXFS (byte 2 bit 7);
  in every group: a clock edge with RESL high while a DAC chip select is not driven (docs/RX_CONTROL.md
  5.3: a floating select could take the stream into the bias DAC); a DAC word that is not 12 bits or
  carries a non-zero value - except, on IC131 (DPSTB) only, the receive values VUT1V / VUT2V / TRAPV (channels
  3..5) and the stock set-up words 12 / 15 = 255 (rf_path.c, RF_PATH.md 5a); a PA frame with the HTX set coil (PA byte 1 bit 1); a relay coil energised
  for more than 100 ms; set and reset coil of one relay energised together (except in the stock
  "all reset" frame, which has no set coil).
Relay model (0.6): with RESL high the PA latch drives the coils. `coils` = [(name, t_on, t_off)] of every
coil pulse, `relay` = {"L1".."L7", "HTX", "HF_VU": 1 set / 0 reset / None never pulsed since the start}.
filters() = the text of the QEMU machine's decoder (rz_a1h.c rfbus_get_filters()), ported line by line."""
import rig
from rig import PIN
import board as ub

WATCH = ("MDAT", "MCK", "RFSTB", "PASTB", "DMSTB", "DPSTB", "RESL", "RXS", "VRXS", "URXS", "SCTXS", "TRAS")
RF_RX_7MHZ = bytes.fromhex("001d4c4832")        # docs/RX_CONTROL.md 5.2 step 5
PA_RESET = bytes.fromhex("025555")              # 5.2 step 4: every relay reset coil
# PA chain coils: name -> (frame byte, mask); QEMU pa_bits[] index i = byte (23 - i) // 8 ... bit 7 - (23 - i) % 8 of the frame
COILS = {}
for _k in range(4): COILS["L%dSS" % (_k + 1)] = (2, 0x80 >> 2 * _k); COILS["L%dRS" % (_k + 1)] = (2, 0x40 >> 2 * _k)
for _k in range(3): COILS["L%dSS" % (_k + 5)] = (1, 0x80 >> 2 * _k); COILS["L%dRS" % (_k + 5)] = (1, 0x40 >> 2 * _k)
COILS.update(HTXSS=(1, 0x02), HTXRS=(1, 0x01), HF_VUSS=(0, 0x04), HF_VURS=(0, 0x02))
BPF_NAMES = ("B0 0.03-1.59", "B1 1.60-1.99", "B2 2.00-3.39", "B3 3.40-6.89", "B4 6.90-13.89", "B5 13.90-20.89", "B6 20.90-39.99",
             "B7 40.00-59.99", "B8 60.00-74.79")
LPF_NAMES = ("1.9M (0.03-2)", "3.5M (2-4.7)", "5M/7M (4.7-7.3)", "10M/14M (7.3-14.35)", "18M/21M (14.35-21.45)", "24M/28M (21.45-33)",
             "50M/70M (33-75)")


def coils_of(pa):
    return {n for n, (i, m) in COILS.items() if pa[i] & m}


def filters(rf, pa, lpf_relays, hfvu):
    """rz_a1h.c rfbus_get_filters(): rf / pa = the frames on the chain OUTPUTS (bytes in transmission order),
    lpf_relays = set of relay numbers 1..7 that are set, hfvu = True on the V/UHF path.
    QEMU bit i of rfbus.rf = frame byte 4 - i // 8, bit 7 - i % 8 (newest bit = bit 0 = chip 1 Q1)."""
    def RFB(i): return rf[4 - i // 8] >> (7 - i % 8) & 1
    hss = RFB(25) | RFB(26) << 1 | RFB(27) << 2; nhss = RFB(28) | RFB(29) << 1 | RFB(30) << 2
    g = "RX-BPF: "
    if hfvu: g += "- (V/UHF path)"
    elif not RFB(18) and hss <= 6: g += "%s MHz%s" % (BPF_NAMES[hss], "" if (nhss ^ 7) == hss else " (input/output mux mismatch!)")
    elif RFB(22): g += "%s MHz" % BPF_NAMES[7]
    elif RFB(23): g += "%s MHz" % BPF_NAMES[8]
    else: g += "none"
    g += " | LPF: "
    ls = ["L%d %s MHz" % (k, LPF_NAMES[k - 1]) for k in range(1, 8) if k in lpf_relays]
    g += " + ".join(ls)
    if hfvu: g += "%sV/UHF%s%s%s" % (" + " if ls else "", " VUF1 74.8-108" if pa[0] & 0x80 else "", " VUF2 108-200" if pa[0] & 0x40 else "",
                                     " VUF3 400-470" if pa[0] & 0x20 else "")
    elif not ls: g += "none"
    g += " | TX: %s%s%s%s%s" % ("25-49.99 " if RFB(10) else "", "50-470 " if RFB(11) else "", "0.03-24.99 " if RFB(12) else "",
                                "+ VHF LPF 74.8-200 " if RFB(13) else "", "+ UHF SAW 390-470" if RFB(14) else "")
    if hfvu:    # the PA unit's LNA (IC603 Q4 VPRES = pa bit 19, Q5 UPRES = bit 20), as the machine's decoder since 2026-12-06
        g += " | preamp: %s%s%s | HF ATT: %s" % ("ON" if pa[0] & 0x18 else "off", " VPRES" if pa[0] & 0x10 else "", " UPRES" if pa[0] & 0x08 else "", "on" if RFB(35) else "off")
    else:
        g += " | preamp: %s%s%s | HF ATT: %s" % ("ON" if RFB(32) else "off", " P1" if RFB(33) else "", " P2" if RFB(34) else "", "on" if RFB(35) else "off")
    return g


def pack(bits):
    return bytes(sum(bits[8 * k + i] << i for i in range(8)) for k in range(len(bits) // 8))


def rx_dac_word(n, ch, val):
    """a D/A word the RECEIVE path may send (rf_path.c): IC131 only - 0 to any channel, the stock set-up words, VUT1V / VUT2V / TRAPV"""
    return n == "DPSTB" and (val == 0 or ch in (3, 4, 5) or (ch, val) in ((12, 255), (15, 255)))


class RfBus:
    rx_dac_word = staticmethod(rx_dac_word)
    def __init__(self, board):
        self.b = board
        self.prev = {n: None for n in WATCH}
        self.sr = []                                # every bit clocked, in order
        self.rf_frames = []; self.pa_frames = []    # (bytes, RESL level) per strobe
        self.rf_latch = bytes(5); self.pa_latch = bytes(3)
        self.cs = {"DMSTB": None, "DPSTB": None}    # bits collected while the select is low
        self.dac_words = []                         # (select, channel, value, RESL level)
        self.dac = {"DMSTB": {}, "DPSTB": {}}
        self.log = []                               # (t, name, level): level changes of the watched pins + "TXS"
        self.edges = 0
        self.relay = {n: None for n in ("L1", "L2", "L3", "L4", "L5", "L6", "L7", "HTX", "HF_VU")}
        self.coils = []                             # (coil, t_on, t_off)
        self.coil_on = {}                           # coil -> t_on
        self.frames = []                            # (t, "rf" / "pa", bytes, RESL level): every strobe, in order
        self.resl_bad = False

    def lpf_set(self): return {k for k in range(1, 8) if self.relay["L%d" % k] == 1}
    def filters(self): return filters(self.rf_out(), self.pa_out(), self.lpf_set(), self.relay["HF_VU"] == 0)

    def _coils(self, t):
        """coil pulses from what the PA chain outputs drive now"""
        b = self.b
        now = coils_of(self.pa_out())
        for n in sorted(now - set(self.coil_on)):
            self.coil_on[n] = t
            self.relay[n[:-2]] = 1 if n.endswith("SS") else 0
        for n in sorted(set(self.coil_on) - now): self.coils.append((n, self.coil_on.pop(n), t))
        for n in now:
            if n.endswith("SS") and n[:-2] + "RS" in now: b.violation("relay %s: set and reset coil energised together (PA %s)" % (n[:-2], self.pa_out().hex()))
        for n, t0 in self.coil_on.items():
            if t - t0 > 0.1 and not getattr(self, "_long", None) == n:
                self._long = n; b.violation("coil %s energised for more than 100 ms" % n)

    def resl(self): return 1 if self.b.gpio.driven(*PIN["RESL"]) == 1 else 0
    def rf_out(self): return self.rf_latch if self.resl() else bytes(5)
    def pa_out(self): return self.pa_latch if self.resl() else bytes(3)
    def seen(self, name, level): return any(n == name and l == level for t, n, l in self.log)
    def times(self, name, level): return [t for t, n, l in self.log if n == name and l == level]

    def hook(self):
        b, g = self.b, self.b.gpio
        cur = {n: g.driven(*PIN[n]) for n in WATCH}
        old, self.prev = self.prev, cur
        for n in WATCH:
            if cur[n] != old[n]: self.log.append((round(b.t(), 6), n, cur[n]))
        resl = 1 if cur["RESL"] == 1 else 0
        # (DPSTB driven LOW is the receive path selecting IC131 for one of its own words: the word itself is judged below)
        if resl and not b.tx_allowed and (cur["DMSTB"] != 1 or cur["DPSTB"] not in (0, 1)):
            if not self.resl_bad:
                self.resl_bad = True
                b.violation("RESL (P10_6) high outside the tx group while DMSTB / DPSTB are not both driven high (%s / %s)" % (cur["DMSTB"], cur["DPSTB"]))
        else: self.resl_bad = False
        if not resl and old["RESL"] == 1: self.dac = {"DMSTB": {}, "DPSTB": {}}
        if cur["MCK"] == 1 and old["MCK"] != 1:
            bit = 1 if cur["MDAT"] == 1 else 0
            self.sr.append(bit); self.edges += 1
            for n in ("DMSTB", "DPSTB"):
                if cur[n] == 0 and self.cs[n] is not None: self.cs[n].append(bit)
                elif cur[n] != 1 and cur[n] != 0 and resl:
                    b.violation("MCK edge with RESL high while %s is not driven: the stream can reach a DAC" % n)
        for n, width, frames in (("RFSTB", 40, self.rf_frames), ("PASTB", 24, self.pa_frames)):
            if cur[n] == 1 and old[n] != 1:
                if len(self.sr) < width: b.violation("%s pulsed after %d bits (chain is %d)" % (n, len(self.sr), width))
                f = pack(([0] * width + self.sr)[-width:])
                frames.append((f, resl))
                self.frames.append((round(b.t(), 6), "rf" if n == "RFSTB" else "pa", f, resl))
                if n == "RFSTB":
                    self.rf_latch = f
                    if resl and not b.tx_allowed and (f[4] & 0x80 or f[2] & 0x80):
                        b.violation("RF frame %s on enabled outputs sets a transmit routing bit (TXIFS / HFTXFS) outside the tx group" % f.hex())
                else:
                    self.pa_latch = f
                    if f[1] & 0x02: b.violation("PA frame %s sets the HTX set coil (byte 1 bit 1)" % f.hex())
        self._coils(b.t())
        for n in ("DMSTB", "DPSTB"):
            if cur[n] == 0 and old[n] != 0: self.cs[n] = []
            if cur[n] != 0 and old[n] == 0 and self.cs[n] is not None:
                bits, self.cs[n] = self.cs[n], None
                if len(bits) != 12: b.violation("%s word of %d bits (BH2226 takes 12)" % (n, len(bits))); continue
                ch = sum(bits[i] << i for i in range(4)); val = int("".join(map(str, bits[4:])), 2)
                self.dac_words.append((n, ch, val, resl))
                if val and not rx_dac_word(n, ch, val): b.violation("%s channel %d written with %d: non-zero DAC value" % (n, ch, val))
                if resl: self.dac[n][ch] = val


class RfSub(rig.DSub):
    thml = 300                                      # 10-bit THML as the main CPU sees it (stock window 7..982)
    ladders_ungated = False                         # True: ladder values do not depend on PWRS (qemu_like())

    def ladder_adc(self, i):
        if not self.ladders_ungated: return rig.DSub.ladder_adc(self, i)
        on, self.b.pwrs_on = self.b.pwrs_on, True
        try: return rig.DSub.ladder_adc(self, i)
        finally: self.b.pwrs_on = on

    def loop(self):
        # mode 0 is the stock operate mode: report requests (identity with command byte 0x0D = 03) are answered there too
        if self.mode == 0:
            self.mode = 2
            try: rig.DSub.loop(self)
            finally: self.mode = 0
        else: rig.DSub.loop(self)

    def image(self):
        im = rig.DSub.image(self)
        im[0x2B], im[0x2C] = self.thml >> 7 & 7, self.thml & 0x7F
        return im

    def tx_eval(self):
        was = self.txs
        rig.DSub.tx_eval(self)
        if self.txs != was:
            self.b.rfbus.log.append((round(self.b.t(), 6), "TXS", int(self.txs)))
            if self.txs:
                for f in list(self.b.on_txs): f()


def ppr(b, n):
    """PPRn as the RZ/A1H returns it (hardware manual, port chapter: the table the QEMU machine cites as
    54.4), written from the QEMU model, qemu-machine/src/gpio.c gpio_ppr() (lines 703-720):
        latch = ~PMC & ((~PM & ~PBDC) | (PM & ~PIBC))      -> those bits return the Pn latch
        every other bit returns the pin: alternate function, input with PIBC = 1, output with PBDC = 1
    The base model (emu/uimodel/board.py Gpio.read) showed the wire of every driven output and 0 for an
    input without PIBC; it could not tell a read-back with PBDC from one without.
    "The pin" of an output with PBDC = 1:
      rule "hw"    the level on the wire = what the output drives, unless the wire is forced (board.stuck)
      rule "qemu"  what gpio_ppr() returns: `ext` = pin_level | board pull-ups (gpio.c:716) - levels put on
                   the pin by OTHER parts through "pin-in"; the pin's own output latch is not part of it
                   (gpio_update_pout(), gpio.c:197, only tells the peers). So an output driven high reads 0
                   there unless a peer or `qom-set /machine/gpio pin P.B=1` drives the pin."""
    g = b.gpio
    pm, pmc, pibc, pbdc, p = (g.get(k, n) for k in ("PM", "PMC", "PIBC", "PBDC", "P"))
    v = 0
    for bit in range(16):
        m = 1 << bit
        stuck = b.stuck.get((n, bit))
        if not pmc & m and ((not pm & m and not pbdc & m) or (pm & m and not pibc & m)): lvl = p >> bit & 1      # the latch
        elif pmc & m or pm & m: lvl = stuck if stuck is not None else b.external(n, bit)                        # function pin / input: the wire
        elif stuck is not None: lvl = stuck                                                                      # output, PBDC = 1
        elif b.ppr_rule == "qemu": lvl = b.external(n, bit)
        else: lvl = p >> bit & 1
        if lvl: v |= m
    return v


def setup(s):
    b = s.board
    b.rfbus = RfBus(b)
    b.stuck = {}
    b.ppr_rule = "hw"
    b.on_txs = []
    b.sub.__class__ = RfSub
    b.pin_hooks.append(b.rfbus.hook)
    g = b.gpio
    inner = g.read
    def read(a, size):
        if ub.KIND.get((a - ub.GP) & 0xFF00) == "PPR" and (a & 0xFF) // 4 <= 11: return ppr(b, (a & 0xFF) // 4)
        return inner(a, size)
    g.read = read
    return s


def qemu_like(s):
    """the board as the QEMU machine (qemu-machine/src) presents it in its default configuration, where
    that differs from the models of rig.py / emu/uimodel/board.py. Every item: source file and line.
      PPR      output with PBDC = 1 reads only external drivers            gpio.c:707-720 (see ppr())
      ladders  KI0..KI3 = 4095 (12 bit) = 1023 (10 bit), set once at machine init and changed only by
               the key properties; nothing reads PWRS                      rz_a1h.c:3404-3407 adc_def[],
                                                                           stm32l0_sub.c:5993 sub_keys_apply()
      encoders P8_0/1/8/10/11 read 0, P8_9 reads 1, with or without PWRS   gpio.c:985 (`pin_level[8] |= 0x200`,
               the IC-7300's HSK1 default, applied on every board); no pull-up entry for port 8 in
               pullup[] (gpio.c:156); lines move only by knob-pbt/-afrf/-multi or `pin` (gpio.c:1094, 1254)
      supply   power-mode 0 = DC only: DCIN low, BTDET high, AN7 (BTVIN) 0  rz_a1h.c:653, 659, 667, 690-699, 727
               /VBUS low only with usb-pc (the live session's USB console) rz_a1h.c:659, 699
      nSTATUS  = FPGA powered (PWRS) and nCONFIG high                      rz_a1h.c:412-416, 449-470, 2096
               (the dspfpga model of rig.py does the same; nothing to change)"""
    b = s.board
    b.ppr_rule = "qemu"
    b.sub.ladders_ungated = True
    for bit in (0, 1, 8, 10, 11): b.ext[(8, bit)] = lambda: 0
    b.ext[(8, 9)] = lambda: 1
    b.pins[(7, 8)] = 0; b.pins[(5, 9)] = 1
    b.adc.an[7] = 0
    return s


def setup_qemu(s):
    return qemu_like(setup(s))
