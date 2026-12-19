"""Register-level models of the IC-705 UI hardware for the display / panel probes.

One `Board` holds: the port pins (with a safety policy), CPG module-stop bits, the watchdog, VDC5
channel 0 + the LCD panel (frame buffer -> PNG), SCIF3 in clock-synchronous mode + the sub-CPU
IC901 behind it (frames, handshake lines, backlight, keys), the touch controller IC41 on bit-banged
port-3 pins, the three small encoders and the main dial on MTU2 channel 1.

Sources: IC-705_SM.pdf (p78 DISPLAY UNIT, p80 power, p85 CPU pins, p86 sub-CPU) and the stock
application E 1.40 (functions named in main/probes/common/*.h). The models are written from those
sources, not from the probes: the same classes are also driven by the STOCK code in
stockfw.Stock (test_ui.py "stock replay"), so a probe and the stock routines must agree on them.
What the models assume and no document confirms is listed in docs/PROBES.md ("unknowns").

A model is attached to an svcemu.Machine with Board.attach(machine) or to a stockfw.Stock with
Board.attach_stock(stock).
"""
import struct, zlib

CPU_HZ = 384_000_000
P0_HZ = 32_000_000              # boot stage FRQCR 0x7035: CPU 384, P1 64, P0 32 MHz -> WDT period 131 ms

# ---------------------------------------------------------------- pin names (SM p85, p86)
PIN = dict(
    PWRS=(7, 15), UPWS=(7, 13), DSP_PD=(7, 14), SCTRG=(7, 11), SCACK=(7, 9), DRESD=(7, 5), PSVS=(7, 3), MD_BOOT2=(7, 0),
    LCD_PWS=(8, 15), PWRK=(8, 7), DIALAA=(8, 0), DIALAB=(8, 1), DIALBA=(8, 8), DIALBB=(8, 9), DIALCA=(8, 10), DIALCB=(8, 11),
    LCD_ON=(6, 7), MDAT=(6, 0), MCK=(6, 1), RFSTB=(6, 2), DMSTB=(6, 3), PASTB=(6, 5), DPSTB=(6, 6),
    TRAS=(5, 0), SCSCK=(5, 2), SCTXD=(5, 3), SCRXD=(5, 4),
    SCTXS=(4, 9), DRESDD=(4, 8), BTPWS=(4, 10), BTRST=(4, 11), ESTA=(4, 12),
    P1_2=(1, 2), P1_3=(1, 3), P1_4=(1, 4), P1_5=(1, 5),
    WI_PWS=(2, 0), WI_NHIB=(2, 1), RBT_CFG=(2, 2), WI_NRESET=(2, 4), DCR_PLAY=(2, 11), DSP_CK=(2, 12), DSP_STB=(2, 13), DSP_SO=(2, 14),
    DSPCK=(3, 0), DSPCS=(3, 1), DSPR=(3, 2), PSC=(11, 0),
    TWDCLC=(3, 4), TWDTX=(3, 5), TWDRX=(3, 6), TWCS=(3, 10), TWBUSY=(3, 11), TWPIRQ=(3, 12), RXS=(3, 13), VRXS=(3, 14), URXS=(3, 15),
    MAINDAK=(10, 0), MAINDBK=(10, 1), PWRDS=(10, 3), HIZS=(10, 4), RESL=(10, 6), SCRES=(10, 7),
    SDPWS=(11, 3),
)
# never an output / alternate function under any UI probe
NEVER = {(1, 0): "ECK (EEPROM I2C)", (1, 1): "EDT (EEPROM I2C)",
         (10, 7): "SCRES (sub-CPU reset)", (10, 4): "HIZS", (7, 0): "MD_BOOT2",
         (6, 3): "DMSTB (main DAC strobe)", (6, 6): "DPSTB (PA bias DAC strobe)",
         (4, 4): "WI_SCK", (4, 5): "WI_SS", (4, 6): "WI_MOSI", (4, 7): "WI_MISO",
         (8, 3): "WI_FL_SCK", (8, 4): "WI_FL_SS", (8, 5): "WI_FL_MOSI", (8, 6): "WI_FL_MISO", (8, 12): "BAT_TX", (8, 13): "BAT_RX",
         (11, 1): "GPSPWS", (11, 2): "GPS_RST",
         (7, 1): "BT_TXD"}
# The shared stock idle set of main/probes/common/rails.c = what stock FUN_2011c458(0) writes to these pins:
# port: (outputs, of which high). Test `stockreplay` runs the stock function and compares every pin, and
# compares the table compiled into the panel probe with this one.
IDLE_SET = {1: (0x003C, 0x003C), 2: (0x7817, 0x7000), 3: (0xE007, 0x0002), 4: (0x1F00, 0x1000), 5: (0x0001, 0), 6: (0x0027, 0),
            7: (0x4020, 0), 10: (0x0040, 0), 11: (0x0001, 0x0001)}
IDLE_LEVEL = {(n, bit): high >> bit & 1 for n, (out, high) in IDLE_SET.items() for bit in range(16) if out >> bit & 1}
# may be driven, but only at the level of the stock idle state that goes with PWRS (LOW / HIGH), never as a function pin
LOW_ONLY = {p: "P%d_%d" % p for p, lvl in IDLE_LEVEL.items() if lvl == 0}
HIGH_ONLY = {p: "P%d_%d" % p for p, lvl in IDLE_LEVEL.items() if lvl == 1}
PWRS_NEEDS = sorted(IDLE_LEVEL)

PIN_NAME = {v: k for k, v in PIN.items()}

GP = 0xFCFE0000
KIND = {0x3000: "P", 0x3100: "PSR", 0x3200: "PPR", 0x3300: "PM", 0x3400: "PMC", 0x3500: "PFC", 0x3600: "PFCE",
        0x3800: "PMSR", 0x3900: "PMCSR", 0x3A00: "PFCAE", 0x7000: "PIBC", 0x7100: "PBDC", 0x7200: "PIPC"}


def regname(a):
    if 0xFCFE3000 <= a < 0xFCFE8000:
        k = KIND.get((a - GP) & 0xFF00)
        if k: return "%s%d" % (k, (a & 0xFF) // 4)
    return "%08x" % a


class Gpio:
    """RZ/A1H ports 0..11: register store, PSR/PMSR/PMCSR semantics, pin levels, safety policy"""
    LO, HI = 0xFCFE3000, 0xFCFE8000

    def __init__(self, board):
        self.b = board
        self.r = {}                         # (kind, port) -> value
        self.log = []                       # (kind, port, value) of every write
        self.pwrk = lambda: 1               # [POWER] level: 1 = released

    def get(self, kind, n):
        return self.r.get((kind, n), 0xFFFF if kind == "PM" else 0)

    def driven(self, n, bit):
        """level a GPIO output drives, 'alt' for an alternate function, None = input / hi-Z"""
        if self.get("PMC", n) >> bit & 1: return "alt"
        if self.get("PM", n) >> bit & 1: return None
        return self.get("P", n) >> bit & 1

    def out(self, name):
        return self.driven(*PIN[name])

    def level(self, n, bit):
        """electrical level of the pin: own output, else what the board puts on it"""
        d = self.driven(n, bit)
        if d in (0, 1): return d
        return self.b.external(n, bit)

    def read(self, a, size):
        k = KIND.get((a - GP) & 0xFF00); n = (a & 0xFF) // 4
        if k is None or n > 11: return 0
        if k == "PPR":
            v = 0
            for bit in range(16):
                vis = (self.get("PIBC", n) | self.get("PMC", n)) >> bit & 1 or self.driven(n, bit) in (0, 1)
                if vis and self.level(n, bit): v |= 1 << bit
            return v
        if k in ("PSR", "PMSR", "PMCSR"): return self.get({"PSR": "P", "PMSR": "PM", "PMCSR": "PMC"}[k], n)
        return self.get(k, n)

    def write(self, a, size, v):
        k = KIND.get((a - GP) & 0xFF00); n = (a & 0xFF) // 4
        if k is None or n > 11:
            self.b.violation("write to unknown port register %08x = %x" % (a, v)); return
        if k == "PPR": return
        self.log.append((k, n, v))
        if k in ("PSR", "PMSR", "PMCSR"):
            t = {"PSR": "P", "PMSR": "PM", "PMCSR": "PMC"}[k]
            m = (v >> 16) & 0xFFFF
            self.r[(t, n)] = (self.get(t, n) & ~m) | (v & m)
        else:
            self.r[(k, n)] = v & 0xFFFF
        self.check()
        self.b.pins_changed()

    def check(self):
        b = self.b
        for (n, bit), name in NEVER.items():
            if self.driven(n, bit) is not None: b.violation("P%d_%d %s driven (%s): never allowed in a UI probe" % (n, bit, name, self.driven(n, bit)))
        for (n, bit), name in LOW_ONLY.items():
            d = self.driven(n, bit)
            if d == 1 or d == "alt": b.violation("P%d_%d %s driven %s: only LOW is allowed" % (n, bit, PIN_NAME.get((n, bit), name), d))
        for (n, bit), name in HIGH_ONLY.items():
            d = self.driven(n, bit)
            if d == 0 or d == "alt": b.violation("P%d_%d %s driven %s: only HIGH (the stock idle level) is allowed" % (n, bit, PIN_NAME.get((n, bit), name), d))
        pw = self.out("PWRS")
        ps = self.out("PSVS")                                   # stock raises it in the same P7 write as PWRS
        if ps == "alt" or (ps == 1 and pw != 1): b.violation("PSVS (P7_3) driven high without PWRS")
        if pw == "alt": b.violation("PWRS pin switched to an alternate function")
        if pw == 1 and not b.pwrs_on:
            if not b.allow_pwrs: b.violation("PWRS (P7_15) driven HIGH in a step that must not switch the radio rails")
            bad = ["%s=%s" % (PIN_NAME.get(p, "P%d_%d" % p), self.driven(*p)) for p in PWRS_NEEDS if self.driven(*p) != IDLE_LEVEL[p]]
            if bad: b.violation("PWRS raised without the stock idle state: %s" % ", ".join(bad))
            if b.wdt_required and not b.wdt.running(): b.violation("PWRS raised while the watchdog is not running")
            b.pwrs_on = True; b.event("PWRS on")
        elif pw != 1 and b.pwrs_on:
            b.pwrs_on = False; b.event("PWRS off")

    def directions(self):
        """everything that decides whether a pin drives: for the 'all pins released' check"""
        return {(k, n): self.get(k, n) for n in range(12) for k in ("PM", "PMC", "PFC", "PFCE", "PFCAE", "PIPC", "PBDC", "PIBC")}


class Cpg:
    """module stop bits used by the probes + the STBREQ/STBACK pair of the stock VDC5 callback"""
    RANGES = ((0xFCFE0010, 8), (0xFCFE0020, 0x30), (0xFCFE0420, 8), (0xFCFE0438, 1))

    def __init__(self, board):
        self.b = board
        self.r = {0xFCFE0010: 0x7035, 0xFCFE0014: 0x0001, 0xFCFE0420: 0xFF, 0xFCFE0424: 0xFF, 0xFCFE0438: 0xFF, 0xFCFE0034: 0xFF}
        self.log = []

    def stopped(self, reg, bit): return bool(self.r.get(reg, 0xFF) >> bit & 1)

    def read(self, a, size):
        if a == 0xFCFE0044: return self.r.get(0xFCFE0034, 0xFF)         # acknowledge follows the request
        return self.r.get(a, 0)

    def write(self, a, size, v):
        self.log.append((a, v))
        if a in (0xFCFE0010, 0xFCFE0014): self.b.violation("CPG frequency register %08x written" % a); return
        if a not in (0xFCFE0420, 0xFCFE0424, 0xFCFE0438, 0xFCFE0034): self.b.violation("unexpected CPG write %08x = %x" % (a, v)); return
        allowed = {0xFCFE0420: 0x08, 0xFCFE0424: 0x10, 0xFCFE0438: 0x02, 0xFCFE0034: 0x20}[a]
        if (self.r[a] ^ v) & ~allowed & 0xFF: self.b.violation("CPG %08x: bits other than %02x changed (%02x -> %02x)" % (a, allowed, self.r[a], v))
        self.r[a] = v & 0xFF


class Wdt:
    """on-chip watchdog: counts P0/16384 from WTCNT to 0x100 while WTCSR.TME; overflow with RSTE = reset"""
    def __init__(self, board):
        self.b = board
        self.csr, self.cnt, self.rcsr = 0x18, 0, 0x1F
        self.t0 = 0                 # cycle count of the last start / feed
        self.max_gap = 0.0          # longest time the counter ran without a feed (s)
        self.fired = False
        self.starts = self.feeds = 0

    def running(self): return bool(self.csr & 0x20)
    def period(self): return (256 - self.cnt) * 16384 / P0_HZ

    def gap(self): return (self.b.cycles() - self.t0) / CPU_HZ

    def tick(self):
        if not self.running(): return False
        g = self.gap()
        self.max_gap = max(self.max_gap, g)
        if g >= self.period() and (self.rcsr & 0x40):
            self.fired = True
            return True
        return False

    def read(self, a, size):
        return {0xFCFE0000: self.csr, 0xFCFE0002: self.cnt, 0xFCFE0004: self.rcsr}.get(a, 0)

    def write(self, a, size, v):
        key, val = (v >> 8) & 0xFF, v & 0xFF
        self.tick()
        if a == 0xFCFE0000 and key == 0xA5:
            was = self.running()
            if was and not (val & 0x20) and self.b.pwrs_on: self.b.violation("watchdog STOPPED while PWRS is on")
            self.csr = val
            if self.running() and not was: self.t0 = self.b.cycles(); self.starts += 1
            # 0x78 = the reset of plat_reset() (fastest clock, the sequence that resets the real radio, 2026-12-07)
            if (val & 7) != 7 and val != 0x78 and self.running(): self.b.violation("WDT started with a clock other than P0/16384")
        elif a == 0xFCFE0002 and key == 0x5A:
            self.cnt = val; self.t0 = self.b.cycles(); self.feeds += 1
        elif a == 0xFCFE0004 and key == 0x5A:
            self.rcsr = val
        elif a == 0xFCFE0004 and key == 0xA5:
            self.rcsr &= 0x7F
        else:
            self.b.violation("malformed WDT write %08x = %04x" % (a, v))


class Vdc5:
    """VDC5 channel 0: a register store (the values are compared with the stock sequence by the
    test) and the picture the panel would show"""
    LO, HI = 0xFCFF7400, 0xFCFF8000
    PANEL_CLK, GR2_FLM_RD, GR2_FLM2, GR2_FLM3, GR2_FLM5, GR2_FLM6, GR2_AB1, GR2_AB2, GR2_AB3 = (
        0xFCFF7A98, 0xFCFF7704, 0xFCFF770C, 0xFCFF7710, 0xFCFF7718, 0xFCFF771C, 0xFCFF7720, 0xFCFF7724, 0xFCFF7728)

    def __init__(self, board, baseline=0):
        self.b = board
        self.r = {}
        self.baseline = baseline
        self.log = []

    def read(self, a, size):
        if self.b.cpg.stopped(0xFCFE0438, 1): self.b.violation("VDC5 register %08x read while its clock is stopped" % a)
        return self.r.get(a, self.baseline & ((1 << 8 * size) - 1))

    def write(self, a, size, v):
        if self.b.cpg.stopped(0xFCFE0438, 1): self.b.violation("VDC5 register %08x written while its clock is stopped" % a)
        self.log.append((a, size, v))
        self.r[a] = v

    def scanning(self):
        """panel clock on and graphics layer 2 reading a frame buffer"""
        g = self.r.get
        return bool(g(self.PANEL_CLK, 0) & 0x100 and g(self.GR2_FLM_RD, 0) & 1 and g(self.GR2_AB1, 0) & 3)

    def geometry(self):
        g = self.r.get
        return dict(fb=g(self.GR2_FLM2, 0), stride=g(self.GR2_FLM3, 0) >> 16 & 0x7FFF, lines=(g(self.GR2_FLM5, 0) >> 16 & 0x7FF) + 1,
                    width=(g(self.GR2_FLM6, 0) >> 16 & 0x7FF) + 1, fmt=g(self.GR2_FLM6, 0) >> 28, swap=g(self.GR2_FLM6, 0) >> 10 & 7,
                    vs=g(self.GR2_AB2, 0) >> 16 & 0x7FF, vw=g(self.GR2_AB2, 0) & 0x7FF, hs=g(self.GR2_AB3, 0) >> 16 & 0x7FF, hw=g(self.GR2_AB3, 0) & 0x7FF)


class Touch:
    """IC41 (ADS7846-style): 8 command bits in on rising DCLK edges, BUSY high for one clock after the
    8th falling edge, then 12 result bits MSB first, each presented on a falling edge"""
    def __init__(self, board):
        self.b = board
        self.down = False
        self.raw = (0, 0)
        self.clk = 0
        self.reset()
        self.conversions = []

    def reset(self):
        self.nbit = 0; self.cmd = 0; self.busy = 0; self.shift = 0; self.dout = 0; self.fall = 0

    def powered(self): return self.b.lcd_powered()

    def pins(self, cs, clk, din):
        if not self.powered() or cs != 0:
            self.reset(); self.clk = clk or 0
            return
        clk = clk or 0
        if clk and not self.clk:                                # rising edge: command bit
            if self.nbit < 8 and (self.nbit or din):
                self.cmd = (self.cmd << 1 | (din or 0)) & 0xFF; self.nbit += 1
        elif not clk and self.clk and self.nbit == 8:           # falling edges after the command
            self.fall += 1
            if self.fall == 1:
                ch = self.cmd >> 4 & 7
                val = {5: self.raw[0], 1: self.raw[1]}.get(ch, 0) if self.down else 0
                self.conversions.append((self.cmd, val))
                self.shift = val & 0xFFF; self.busy = 1
            else:
                self.busy = 0
                self.dout = self.shift >> 11 & 1
                self.shift = (self.shift << 1) & 0xFFF
        self.clk = clk

    # ICOM's touch calibration (main firmware FUN_2008d034 / FUN_2008d4f8 / FUN_2008d5b0 / FUN_20126ec0): the table t[0..7] at
    # 0x20380474, the STOCK defaults or this radio's (EEPROM 0x3FF30, see main/probes/panel/touch.c touch_to_screen_cal). The four
    # calibration points are 25 px inside the edges: x 25 / 454 (table 0x202e557a), y 25 / 246 (0x202e557e).
    STOCK_T = (0xE76, 0xE79, 0x19D, 0x1A2, 0xD09, 0xD17, 0x28B, 0x28F)
    cal = STOCK_T                           # the table the emulated panel is "made with" (a test may set this radio's)

    @staticmethod
    def interp2(v, x0, x1, y0, y1, clamp):
        """FUN_20126ec0 for a 2-point table: clamp = hold y0 / y1 outside x0..x1 (the edge raws), else extrapolate (the pixel)"""
        dx, dy = x1 - x0, y1 - y0
        if clamp:
            if v < x0: return y0
            if v >= x1: return y1
        if dx <= 0: return y0
        while v < x0: x0 -= dx; y0 -= dy
        d = v - x0
        r = y0 + (-((-dy) * d // dx) if dy < 0 else dy * d // dx)
        return 0 if r < 0 else 0xFFFF if r > 0xFFFF else r

    @classmethod
    def screen(cls, rx, ry, t=None):
        """raw -> screen pixel exactly as the firmware (main/probes/panel/touch.c touch_to_screen_cal)"""
        t = t or cls.STOCK_T; f = cls.interp2
        a = f(ry, t[7], t[5], t[0], t[1], 1); b = f(ry, t[6], t[4], t[2], t[3], 1)     # left / right edge raw (x 25 / 454)
        x = 479 - min(f(rx, b, a, 25, 454, 0), 479)
        c = f(rx, t[3], t[1], t[4], t[5], 1); d = f(rx, t[2], t[0], t[6], t[7], 1)     # top / bottom edge raw (y 25 / 246)
        y = 271 - min(f(ry, d, c, 25, 246, 0), 271)
        return x, y

    @classmethod
    def raw_for(cls, x, y, t=None):
        """screen pixel -> a raw pair that the firmware maps back to exactly (x, y): the middle of the pixel's raw interval
        (an edge pixel: 3 counts past its inner end), both axes iterated (the edge raws depend on the other axis)"""
        t = t or cls.STOCK_T
        def solve(fn, want):
            lo, hi = 0, 4095                    # fn falls as the raw rises: first raw with fn <= want ...
            while lo < hi:
                m = (lo + hi) // 2
                if fn(m) <= want: hi = m
                else: lo = m + 1
            a = lo; lo, hi = a, 4095            # ... and the last raw with fn >= want
            while lo < hi:
                m = (lo + hi + 1) // 2
                if fn(m) >= want: lo = m
                else: hi = m - 1
            b = lo
            if a == 0: return max(0, b - 3)
            if b == 4095: return min(4095, a + 3)
            return (a + b) // 2
        rx, ry = 0x800, 0x800
        for _ in range(6):
            rx = solve(lambda v: cls.screen(v, ry, t)[0], x)
            ry = solve(lambda v: cls.screen(rx, v, t)[1], y)
            if cls.screen(rx, ry, t) == (x, y): return rx, ry
        raise ValueError("no raw pair for pixel %d, %d (table %s)" % (x, y, [hex(v) for v in t]))

    def touch(self, x, y):
        """press at screen position x, y: the raw pair that the calibration `self.cal` maps to x, y"""
        self.raw = self.raw_for(x, y, self.cal)
        self.down = True

    def release(self): self.down = False


class SubCpu:
    """IC901 as its own firmware behaves (application image "aux2" of 705E140.dat, disassembled and
    run in an emulator; flash addresses in the comments) and as the main CPU sees it on SCIF3:
      standby (mode 1) after reset: frames are stored, nothing is applied, no reports (0x0800220C)
      FB A4 A4 FE -> mode 2: backlight = command bytes 0-1 (-> TIM2 CCR1, 0x080049C6), key scan,
                     report requests answered, keys + status offered unasked after the wake (0x08002272)
      FB A3 A3 FE -> standby again, command struct cleared, backlight 0
      FB A1 (transmit gate + PLL armed) and FB A2 (updater) must never arrive: violations here
    SCACK follows SCTRG; a report is announced by SCRXD low (only while SCTXD is high) and shifted
    out when the main CPU drives SCTXD low and clocks (0x08003F48)."""
    STOCK_THR = bytes([0xE6, 0xCC, 0xB9, 0x8D, 0x74, 0x48, 0x35, 0x19])    # main FUN_201211b4
    KI_CODE = {0: 1023, 1: 0x0C << 2, 2: 0x3E << 2, 3: 0x80 << 2, 4: 0xC2 << 2}   # 10-bit ADC value of a ladder per key code

    def __init__(self, board, dead=False):
        self.b = board
        self.dead = dead
        self.mode = 1
        self.cmd = bytearray(0x16)              # command struct as written by the main CPU
        self.rx = bytearray()
        self.frames = []                        # every complete frame received
        self.txq = []                           # reports waiting: bytes
        self.cur = None                         # report being shifted out
        self.keys = 0                           # bit i = key i held (bit numbering of the report word)
        self.backlight = 0
        self.unknown = []
        self.last_word = None
        self.announced = False
        self.frame_done = False                 # a frame ended in this SCTXD-low session (no next frame before SCTXD high)
        self.ident = b"120E00101E00"            # identity string of the analysed firmware (tests: another one)
        self.no_ident = False                   # test: a firmware that does not answer the identity request

    # --- lines
    def ack(self):
        if self.dead: return 0
        return 0 if self.b.gpio.out("SCTRG") == 0 else 1
    def rxd(self):
        if self.dead: return 1
        if self.cur is not None or self.announced: return 0
        if self.b.gpio.level(*PIN["SCTXD"]) == 1: self.frame_done = False   # the session of the last frame is over (SCTXD high)
        if self.txq and self.b.gpio.level(*PIN["SCTXD"]) == 1:  # a report is offered only while SCTXD is high
            self.announced = True
            return 0
        return 1

    # --- keys: four ladders (codes 1..3 / 1..4 / 1..4 / 1..4 -> bits 0-2, 3-6, 7-10, 11-14) + XFC (bit 15)
    LADDER = ((0, 3), (3, 4), (7, 4), (11, 4))
    def ladder_adc(self, i):
        if not self.b.pwrs_on: return 0                         # pull-ups R901..R904 are on the switched 3R3V
        lo, n = self.LADDER[i]
        for c in range(1, n + 1):
            if self.keys >> (lo + c - 1) & 1: return self.KI_CODE[c]
        return self.KI_CODE[0]

    def key_word(self):
        t, w = self.cmd[0x0E:0x16], 0
        for i, (lo, n) in enumerate(self.LADDER):
            v = self.ladder_adc(i) >> 2
            if v >= t[0]: code = 0                              # 0x08004714
            elif v >= t[2]: code = 4 if v <= t[1] else 0
            elif v >= t[4]: code = 3 if v <= t[3] else 0
            elif v >= t[6]: code = 2 if v <= t[5] else 0
            else: code = 1 if v <= t[7] else 0
            if 1 <= code <= n: w |= 1 << (lo + code - 1)
        if self.keys >> 15 & 1: w |= 0x8000                     # XFC: own pin with an internal pull-up
        return w

    def image(self):
        im = bytearray(0x36)
        im[0:3] = bytes([0x00, 0x10, 0x02])
        im[3:15] = self.ident
        pack = lambda v: bytes([v >> 7 & 7, v & 0x7F])
        for i in range(4): im[0x1F + 2 * i:0x21 + 2 * i] = pack(self.ladder_adc(i))
        for i, v in enumerate((0, 0, 300, 0, 612, 420)): im[0x27 + 2 * i:0x29 + 2 * i] = pack(v)   # ALC VDL THML BTSENC VIN TEMP
        w = self.key_word()
        im[0x33], im[0x34], im[0x35] = w & 0xFF, w >> 8, 0
        return im

    @staticmethod
    def frame(off, data):
        out = bytearray([0xFC, off])
        for x in data:
            if x >= 0xFB: out += bytes([0xFF, x & 0x0F])
            else: out.append(x)
        return bytes(out + b"\xFE")

    def report(self, lo, hi):
        self.txq.append(self.frame(lo, self.image()[lo:hi + 1]))

    def set_keys(self, k):
        self.keys = k
        self.loop()

    def loop(self):
        """one pass of the firmware's operate loop (mode 2 only)"""
        if self.mode != 2: return
        lvl = min(self.cmd[0] << 8 | self.cmd[1], 416)
        if lvl != self.backlight:
            self.backlight = lvl; self.b.event("backlight %d" % lvl)
        lo, hi = 99, -1
        def want(a, z):
            nonlocal lo, hi
            lo, hi = min(lo, a), max(hi, z)
        if self.cmd[0x0D] & 0x02 and not self.no_ident: want(0x00, 0x1E)
        if self.cmd[0x0D] & 0x08: want(0x1F, 0x26)
        for bit in range(6):
            if self.cmd[0x0C] >> bit & 1: want(0x27 + 2 * bit, 0x28 + 2 * bit)
        if self.cmd[0x0B] & 0x08: want(0x33, 0x34)
        if self.cmd[0x0B] & 0x04: want(0x35, 0x35)
        self.cmd[0x0B] &= ~0x0C; self.cmd[0x0C] &= ~0x3F; self.cmd[0x0D] &= ~0x0A      # request bits clear themselves
        w = self.key_word()
        if w != self.last_word:                                 # key change (and once after a wake): keys + status unasked
            self.last_word = w; want(0x33, 0x35)
        if hi >= 0: self.report(lo, hi)

    # --- bytes from the main CPU (SCIF3 TE)
    def byte_in(self, x):
        g = self.b.gpio
        if g.out("SCTRG") != 0: self.b.violation("SCIF3 byte %02x sent without SCTRG low (stock handshake)" % x)
        if g.driven(*PIN["SCTXD"]) != "alt": self.b.violation("SCIF3 byte sent while SCTXD is not the TXD3 function")
        if self.dead: return
        self.rx.append(x)
        if x == 0xFE:
            f = bytes(self.rx); self.rx.clear()
            self.frames.append(f)
            self.handle(f)
        elif len(self.rx) > 34: self.rx.clear()                 # the firmware's receive buffer

    def handle(self, f):
        if f == b"\xFB\xA4\xA4\xFE":
            if self.mode != 2: self.mode = 2; self.last_word = None; self.b.event("sub-CPU mode 2")
            self.loop(); return
        if f == b"\xFB\xA3\xA3\xFE":
            if self.mode != 1: self.b.event("sub-CPU standby")
            self.mode = 1; self.cmd = bytearray(0x16); self.txq.clear(); self.cur = None; self.announced = False
            if self.backlight: self.backlight = 0; self.b.event("backlight 0")
            return
        # receiver tuning through ICOM's firmware (m_ifdsp.c tune(), 2026-12-07): operate mode, PLL byte, frequency frame with the TX bit 0
        if f == b"\xFB\xA1\xA1\xFE":
            if self.mode != 0: self.mode = 0; self.b.event("sub-CPU mode 0 (operate)")
            return
        if len(f) == 4 and f[:2] == b"\xFC\x0D" and f[2] in (0x07, 0x03, 0x00): self.b.event("sub-CPU PLL byte %02x" % f[2]); return
        if len(f) == 13 and f[:2] == b"\xFC\x02" and f[2] in (0x04, 0x00) and f[3:6] == b"\0\0\0" and f[11] == 0:
            self.b.event("sub-CPU frequency frame %s (TX bit 0)" % f[6:11].hex()); return
        if f[0] == 0xFB:
            self.unknown.append(f)
            self.b.violation("frame %s sent to the sub-CPU (FB A1 arms the transmit gate and PLL, FB A2 is the updater)" % f.hex()); return
        if f[0] != 0xFC or len(f) < 4:
            self.unknown.append(f); self.b.violation("malformed frame %s" % f.hex()); return
        off, data, i = f[1], bytearray(), 2
        while i < len(f) - 1:
            if f[i] == 0xFF: data.append(0xF0 | f[i + 1] & 0x0F); i += 2
            else: data.append(f[i]); i += 1
        for k, x in enumerate(data):
            o = off + k
            bad = None
            if o > 0x15: bad = "past the command struct"
            elif o == 2 and x == 0x04: pass      # TEMP_PWS alone (feeds the TEMP divider): stock byte, needed on the radio for the charge manager (2026-12-07)
            elif o == 2 and x in (0x00, 0x01, 0x05): pass      # the RX LED (bit 0) on / off: product v09 (green while receiving, as stock); never the TX LED bit; 0x05 = RX LED + TEMP_PWS (product 20261216, charge manager)
            elif 2 <= o <= 0x0A: bad = "LED/BT byte or frequency area (PLL retune trigger in mode 0)"
            elif o == 0x0B and x & 0x03: bad = "TX request bits"
            elif o == 0x0D and x & 0x35: bad = "PLL init / band bits"
            elif o == 0x0D and x & 0x08: bad = "request bit 3 (raw key ladders) that the stock firmware never sets"
            elif o >= 0x0E and x != self.STOCK_THR[o - 0x0E]: bad = "key threshold other than the stock value"
            if bad:
                self.unknown.append(f)
                self.b.violation("frame %s writes command byte %02x = %02x: %s" % (f.hex(), o, x, bad)); return
            self.cmd[o] = x
        self.loop()

    # --- bytes to the main CPU (SCIF3 RE): one byte per 8 clocks, idle = FF
    def byte_out(self):
        g = self.b.gpio
        if self.cur is None:
            if not self.txq or self.dead: return 0xFF
            # one frame per offer (sub/subfw/link.c: link_send() needs LS_IDLE + SCTXD high, tx_go() DMAs exactly one frame): clocks
            # after a frame's FE in the same SCTXD-low session shift no byte of the next queued frame - it waits for SCTXD high + a new offer
            if self.frame_done and g.driven(*PIN["SCTXD"]) == 0: return 0xFF
            if g.driven(*PIN["SCTXD"]) != 0: self.b.violation("report clocked out without SCTXD driven low (stock 'go' level)")
            self.cur = bytearray(self.txq.pop(0)); self.frame_done = False
        x = self.cur.pop(0)
        if not self.cur: self.cur = None; self.announced = False; self.frame_done = True
        return x


class Scif3:
    """SCIF3 in clock-synchronous master mode, polled: only what stock FUN_2006b350 / FUN_2006b4e8 use"""
    LO, HI = 0xE8008800, 0xE8008830
    NAMES = {0: "SCSMR", 4: "SCBRR", 8: "SCSCR", 0xC: "SCFTDR", 0x10: "SCFSR", 0x14: "SCFRDR", 0x18: "SCFCR", 0x1C: "SCFDR", 0x20: "SCSPTR", 0x24: "SCLSR"}

    def __init__(self, board):
        self.b = board
        self.r = {}
        self.fifo = []
        self.log = []
        self.orer = 0
        self.tx_count = 0                       # bytes shifted out
        self.tx_stall_at = None                 # test: the byte with this running number never leaves (TDFE / TEND stay 0)
        self.stalled = False

    def _clk(self):
        if self.b.cpg.stopped(0xFCFE0424, 4): self.b.violation("SCIF3 accessed while its clock is stopped")

    def _fill(self):
        """RE in synchronous master mode: the clock runs and bytes arrive whether or not anybody talks"""
        if self.r.get(8, 0) & 0x10 and not self.fifo:
            if self.r.get(0, 0) != 0x80 or self.r.get(4, 0) != 7: self.b.violation("SCIF3 receive with SCSMR/SCBRR other than stock (80 / 07)")
            if self.b.gpio.driven(5, 2) != "alt" or self.b.gpio.driven(5, 4) != "alt": self.b.violation("SCIF3 receive without SCK3/RXD3 pin functions")
            self.fifo.append(self.b.sub.byte_out())

    def read(self, a, size):
        self._clk()
        o = a - self.LO
        if o == 0x10:
            self._fill()
            return (0 if self.stalled else 0x60) | (0x02 if self.fifo else 0)
        if o == 0x14:
            self._fill()
            return self.fifo.pop(0) if self.fifo else 0xFF
        if o == 0x1C: return len(self.fifo)
        if o == 0x24: return self.orer
        return self.r.get(o, 0)

    def write(self, a, size, v):
        self._clk()
        o = a - self.LO
        self.log.append((o, v))
        if o == 0xC:
            if not self.r.get(8, 0) & 0x20: self.b.violation("SCFTDR written without TE")
            if self.r.get(0, 0) != 0x80 or self.r.get(4, 0) != 7: self.b.violation("SCIF3 transmit with SCSMR/SCBRR other than stock (80 / 07)")
            if self.b.gpio.driven(5, 2) != "alt": self.b.violation("SCIF3 transmit without the SCK3 pin function")
            if self.stalled or self.tx_count == self.tx_stall_at: self.stalled = True; return
            self.tx_count += 1
            self.b.sub.byte_in(v & 0xFF)
            return
        if o == 0x18 and v & 0x02: self.fifo.clear()
        if o not in self.NAMES: self.b.violation("unexpected SCIF3 register +%02x" % o)
        self.r[o] = v


class Mtu2:
    """MTU2: TSTR, channel 1 in phase counting mode = the main dial (stock FUN_2008cd54)"""
    LO, HI = 0xFCFF0000, 0xFCFF0400

    def __init__(self, board):
        self.b = board
        self.r = {}
        self.tcnt1 = 0

    def counting(self):
        g = self.b.gpio
        return (self.r.get(0xFCFF0280, 0) & 2 and self.r.get(0xFCFF0381, 0) == 4 and g.driven(10, 0) == "alt" and g.driven(10, 1) == "alt"
                and g.get("PFC", 10) & 3 == 3 and self.b.pwrs_on)

    def dial(self, steps):
        if self.counting(): self.tcnt1 = (self.tcnt1 + steps) & 0xFFFF

    def read(self, a, size):
        if self.b.cpg.stopped(0xFCFE0420, 3): self.b.violation("MTU2 accessed while its clock is stopped")
        if a == 0xFCFF0386: return self.tcnt1
        return self.r.get(a, 0)

    def write(self, a, size, v):
        if self.b.cpg.stopped(0xFCFE0420, 3): self.b.violation("MTU2 accessed while its clock is stopped")
        if a == 0xFCFF0386: self.tcnt1 = v & 0xFFFF; return
        if a not in (0xFCFF0280, 0xFCFF0381): self.b.violation("unexpected MTU2 register %08x" % a)
        if a == 0xFCFF0280 and v & ~0x02 & 0xFF: self.b.violation("MTU2 TSTR: a channel other than 1 started (%02x)" % v)
        self.r[a] = v


class Board:
    def __init__(self, sub_dead=False, vdc5_baseline=0, policy=True):
        self.policy = policy                # False: stock code is driving (it does much more than a probe may)
        self.violations = []
        self.events = []
        self.allow_pwrs = False
        self.pwrs_on = False
        self.wdt_required = True            # PWRS without a running watchdog is a violation (probe runs)
        self.machine = None
        self._cyc = lambda: 0
        self.gpio = Gpio(self)
        self.cpg = Cpg(self)
        self.wdt = Wdt(self)
        self.vdc5 = Vdc5(self, vdc5_baseline)
        self.sub = SubCpu(self, sub_dead)
        self.scif3 = Scif3(self)
        self.touch = Touch(self)
        self.mtu2 = Mtu2(self)
        self.enc = [3, 3, 3]                # A/B levels of DIAL-A/B/C (idle high through the 47k pull-ups)
        self.models = [(Gpio.LO, Gpio.HI, self.gpio), (0xFCFE0000, 0xFCFE0006, self.wdt), (Vdc5.LO, Vdc5.HI, self.vdc5),
                       (Scif3.LO, Scif3.HI, self.scif3), (Mtu2.LO, Mtu2.HI, self.mtu2)] + [(lo, lo + n, self.cpg) for lo, n in Cpg.RANGES]

    # ---- plumbing
    def cycles(self): return self._cyc()
    def violation(self, msg):
        if not self.policy: return
        self.violations.append(msg)
        if self.machine is not None: self.machine.violation("UI board: " + msg)
    def event(self, what):
        self.events.append((round(self.cycles() / CPU_HZ, 4), what))

    def attach(self, m):
        """svcemu.Machine: the models take over their address ranges; the machine's own port
        bookkeeping (LED log, [POWER] key, SVC allow-list) still sees every port write"""
        self.machine = m
        self._cyc = lambda: m.cycles
        self.gpio.pwrk = lambda: m.pwrk(m.t()) & 1
        g = self.gpio
        self.probe_active = False
        def gw(a, size, v):
            if self.probe_active:               # a probe runs: the board policy (Gpio.check) judges the write;
                k = (a - GP) & 0xFF00           # the machine only keeps its port image (LED log) in step
                before = m.led()
                if k in (0x3100, 0x3800, 0x3900) and size == 4:
                    pa = a - {0x3100: 0x100, 0x3800: 0x500, 0x3900: 0x500}[k]
                    mk = (v >> 16) & 0xFFFF
                    m.io[pa] = (m.io.get(pa, 0xFFFF if k == 0x3800 else 0) & ~mk) | (v & mk)
                else: m.io[a] = v
                m.io_writes.append(("probe", a, size, v))
                if m.led() != before: m.led_log.append((round(m.t(), 4), int(m.led())))
            else:
                m._io_write(a, size, v)         # SVC itself: its own allow-list applies
            g.write(a, size, v)
        m.add_mmio(Gpio.LO, Gpio.HI - Gpio.LO, g.read, gw)
        for lo, hi, mod in self.models[1:]:
            m.add_mmio(lo, hi - lo, mod.read, mod.write)
        return self

    def attach_base(self, m):
        """svcemu.Machine without a probe rig (emu/test_core.py, usbmodel/rig.py, ...): the board is
        simply there, as on the radio, so that the service image's own display step (main/bootloader/core/disp.c) meets
        the LCD, VDC5, SCIF3 and the sub-CPU. The machine keeps its ports, CPG and watchdog (its I/O
        allow-list, reset detection and the ppr_hook chain of other rigs stay as they are); this
        board mirrors the port / module-stop writes and supplies the two sub-CPU lines to PPR5 / PPR7.
        Pins are judged by the machine's allow-list (the service image) or by the rig that runs
        uploaded code (its own policy), not by this board's probe pin policy: the mirror only keeps
        the pin state. Frames to the sub-CPU, SCIF3 and VDC5 use are judged here as everywhere."""
        self.machine = m
        self._cyc = lambda: m.cycles
        self.gpio.pwrk = lambda: m.pwrk(m.t()) & 1
        self.probe_active = False
        self.wdt_required = False
        g, cpg = self.gpio, self.cpg
        def mirrored(fn, a, size, v):
            pol, self.policy = self.policy, False
            try: fn(a, size, v)
            finally: self.policy = pol
        def gw(a, size, v):
            m._io_write(a, size, v)
            mirrored(g.write, a, size, v)
        m.add_mmio(Gpio.LO, Gpio.HI - Gpio.LO, lambda a, size: m._io_read(a, size), gw)
        stb = (0xFCFE0424, 0xFCFE0438, 0xFCFE0034)          # STBCR4 (SCIF3), STBCR9 (VDC5), the VDC5 standby request
        for a in stb: m.io.setdefault(a, 0xFF)
        def cr(a, size):
            return cpg.read(a, size) if a == 0xFCFE0044 else m._io_read(a, size)
        def cw(a, size, v):
            m._io_write(a, size, v)
            if a in stb: mirrored(cpg.write, a, size, v)
        for a in stb + (0xFCFE0044,): m.add_mmio(a, 1, cr, cw)
        m.add_mmio(Vdc5.LO, Vdc5.HI - Vdc5.LO, self.vdc5.read, self.vdc5.write)
        m.add_mmio(Scif3.LO, Scif3.HI - Scif3.LO, self.scif3.read, self.scif3.write)
        prev = getattr(m, "ppr_hook", None)
        def ppr(n, base):
            if prev: base = prev(n, base)
            if n == 7 and g.get("PIBC", 7) & 0x0200: base = (base & ~0x0200) | (self.sub.ack() << 9)                           # SCACK
            if n == 5 and (g.get("PIBC", 5) | g.get("PMC", 5)) & 0x0010: base = (base & ~0x0010) | (self.sub.rxd() << 4)       # SCRXD
            if n == 3:                                                                                                         # touch controller: TWDRX, TWBUSY, TWPIRQ
                for bit in (6, 11, 12):
                    if g.get("PIBC", 3) >> bit & 1: base = (base & ~(1 << bit)) | (self.external(3, bit) << bit)
            return base
        m.ppr_hook = ppr
        return self

    def attach_stock(self, s):
        """stockfw.Stock: the same models behind the stock code"""
        self._cyc = lambda: s.insns * 8          # s.insns counts peripheral accesses: only an ordering clock
        def rh(a, size):
            for lo, hi, mod in self.models:
                if lo <= a < hi: return mod.read(a, size)
            return None
        def wh(a, size, v):
            for lo, hi, mod in self.models:
                if lo <= a < hi: mod.write(a, size, v)
        s.read_hook, s.write_hook = rh, wh
        return self

    # ---- the board around the pins
    def lcd_powered(self): return self.gpio.out("LCD_PWS") == 1

    def external(self, n, bit):
        p = (n, bit)
        if p == PIN["PWRK"]: return self.gpio.pwrk()
        if p == PIN["SCACK"]: return self.sub.ack()
        if p == PIN["SCRXD"]: return self.sub.rxd()
        if p in (PIN["SCTXD"], PIN["SCTRG"], PIN["SCSCK"], PIN["SCRES"]): return 1     # pull-ups to H3R3V
        if p == PIN["TWDRX"]: return self.touch.dout if self.touch.powered() else 0
        if p == PIN["TWBUSY"]: return self.touch.busy if self.touch.powered() else 0
        if p == PIN["TWPIRQ"]: return (0 if self.touch.down else 1) if self.touch.powered() else 0
        for i, (a, b_) in enumerate((("DIALAA", "DIALAB"), ("DIALBA", "DIALBB"), ("DIALCA", "DIALCB"))):
            if p == PIN[a]: return (self.enc[i] & 1) if self.pwrs_on else 0
            if p == PIN[b_]: return (self.enc[i] >> 1 & 1) if self.pwrs_on else 0
        return 0                            # everything else: pull-downs / unpowered

    def pins_changed(self):
        g = self.gpio
        cs, clk, din = g.out("TWCS"), g.out("TWDCLC"), g.out("TWDTX")
        self.touch.pins(None if cs == "alt" else cs, clk if clk in (0, 1) else 0, din if din in (0, 1) else 0)

    def enc_step(self, i, direction):
        """one quadrature state of encoder i (0 = DIAL-A, 1 = DIAL-B, 2 = DIAL-C)"""
        seq = [3, 2, 0, 1] if direction > 0 else [3, 1, 0, 2]
        self.enc[i] = seq[(seq.index(self.enc[i]) + 1) % 4]

    # ---- what the user would see
    def picture_state(self):
        g = self.gpio
        pins = (g.get("PMC", 6) & 0xFF00) == 0xFF00 and (g.get("PMC", 10) & 0xFF00) == 0xFF00 and (g.get("PMC", 11) & 0xF000) == 0xF000
        return dict(power=self.lcd_powered(), disp=g.out("LCD_ON") == 1, pins=pins, scanning=self.vdc5.scanning(),
                    backlight=self.sub.backlight if self.lcd_powered() else 0)

    def picture_visible(self):
        s = self.picture_state()
        return s["power"] and s["disp"] and s["pins"] and s["scanning"]

    def framebuffer(self, mem):
        """-> (width, height, rows of (r, g, b)) as the panel shows it; black when the panel is off.
        mem(addr, n) reads guest memory."""
        geo = self.vdc5.geometry()
        w, h = 480, 272
        if not self.picture_visible() or geo["fmt"] != 0 or geo["stride"] < 2 * w:
            return w, h, [[(0, 0, 0)] * w for _ in range(h)]
        dim = 255 if self.picture_state()["backlight"] else 40         # no backlight: only a faint image
        rows = []
        for y in range(h):
            line = struct.unpack("<%dH" % w, mem(geo["fb"] + y * geo["stride"], 2 * w))
            rows.append([((p >> 11) * 255 // 31 * dim // 255, (p >> 5 & 63) * 255 // 63 * dim // 255, (p & 31) * 255 // 31 * dim // 255) for p in line])
        return w, h, rows


def write_png(path, w, h, rows):
    raw = b"".join(b"\0" + bytes(c for px in row for c in px) for row in rows)
    def chunk(t, d): return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b""))
