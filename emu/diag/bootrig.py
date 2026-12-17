"""Models for module m_boot (main/diag/m_boot.c, m_boot_glue.h), attached by dsprig.make_setup() to every session:

  bit-banged RBT bus   RBT_CS driven low as a PORT pin selects IC553 without RSPI4. The flash model takes the 8 bits on
                       its SI (RBT_DO) as the opcode: `ic553.gpio_ops` gets it; anything but 00 is a violation, and so
                       is a CPU that drives RBT_DI before the opcode is in or an SI that does not stay low afterwards.
                       After opcode 00 the flash keeps SO released ([A], data sheet) - `ic553.nop_drives = True` makes
                       it pull SO low instead (test: the firmware must notice before it drives the line). Bits the CPU
                       then puts on RBT_DI reach the SHARC boot listener when the FPGA runs ICOM's design in boot
                       select 1, MSB first (the order the flash sends).
  several bitstreams   BFpga accepts every stream in `fpga.streams` {name: .rbf bytes}; `fpga.design` = the one loaded.
                       Only "icom" gives the stock FPGA functions (RSPI3 words, boot router).
  discovery read-out   Disc: the SPI slave of fpga/rtl_m2 on DSPCK / DSPCS / DSPR with the answer on FRM, as
                       fpga/M2_DISCOVERY.md 5 specifies it; constants and the channel map come from fpga/model/m2_map.py
                       (imported, never changed). Active only while the design loaded is "disc". `Disc.drop` makes the
                       FPGA lose its configuration in the middle of a run (CONF_DONE or nSTATUS low; tests disc_lost_*).
  passive-serial time  every configuration with a bit-banged DCLK is timed against fpga/DATASHEET_CHECK.md 5.2 (DS Table 40):
                       nCONFIG low >= 10 ms after PWRS and >= 500 ns, first DCLK >= 230 us after nCONFIG high and >= 2 us
                       after nSTATUS high, >= 2 DCLK falling edges after CONF_DONE and >= 650 us from CONF_DONE to the first
                       use (read-out frame / RSPI3 word). A miss is a violation (every test fails on it); the measured
                       values are in fb.ps_timing["log"]. Time = the machine's cycle count without the rig's per-chunk
                       steps (= the firmware's own timed waits only, a lower bound of real time): a deleted wait shows as 0.
                       `fpga.nstatus_delay` (s): nSTATUS rises that long after nCONFIG (default 0; real part <= 230 us).
"""
import os, sys
HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.append(os.path.join(ROOT, "fpga", "model"))
import dspfpga
import m2_map as M

RBF_HEAD = b"\xff" * 32 + bytes([0x6A, 0xF7, 0xF7, 0xF7, 0xF7, 0xF7, 0xF7])
DISC_RBF = os.path.join(ROOT, "out", "fpga", "qbuild_disc", "quartus", "output_files", "ic705_disc.rbf")


def make_rbf(seed, size=0x10400):
    """a file that passes the firmware's .rbf check and is no real bitstream (deterministic content)"""
    import random
    r = random.Random(seed)
    return RBF_HEAD + bytes(r.randrange(256) for _ in range(size - len(RBF_HEAD) - 1)) + b"\x5a"


def BFpga(base):
    class _BFpga(base):
        design = None
        stall = False
        nstatus_delay = 0.0                             # test: tCF2ST1, nSTATUS high this long after nCONFIG high
        t_rise = 0.0
        tail = 0                                        # test: bytes the device takes after the end of a known stream before
                                                        # CONF_DONE. Radio 2026-12-08 (out/radio2/fpga_ram.txt): ICOM's 348812-byte
                                                        # used length needs 348881..348888 bytes (CONF_DONE seen at 348888 in 8-byte
                                                        # chunks from IC553), i.e. 69..76 more; the stock path sends the region's ff
        tail_left = None
        def __init__(self, board, image):
            base.__init__(self, board, image)
            self.streams = {"icom": self.expected}
        def add(self, name, rbf): self.streams[name] = bytes(rbf).lstrip(b"\xff")
        def power_off(self):
            base.power_off(self); self.design = None; self.cand = None; self.tail_left = None
        def set_nconfig(self, level):
            base.set_nconfig(self, level)
            if level and self.b.rails: self.t_rise = self.b.now()
        def nstatus_now(self):
            """nSTATUS as the pin shows it: held low for nstatus_delay after nCONFIG high"""
            if self.nstatus and self.nstatus_delay and self.b.now() < self.t_rise + self.nstatus_delay: return 0
            return self.nstatus
        def ps_byte(self, rbf):
            if not (self.b.rails and self.nconfig and self.nstatus_now()): return
            if self.conf_done:
                self.post += 8
                if self.post >= 2 and not self.user and self.design == "icom": self.user = True; self.b.ev("fpga", "user mode")
                return
            self.clocks += 1
            if self.stall: return                       # test: a device that takes the data and never finishes
            if self.tail_left is not None:              # the stream is in, the device still takes `tail` bytes (ff from IC553)
                self.tail_left -= 1
                if self.tail_left <= 0: self._done(self.tail_design)
                return
            if not self.synced:
                if rbf == 0xFF: return
                self.synced = True; self.cand = dict(self.streams)
            alive = {k: v for k, v in self.cand.items() if self.pos < len(v) and v[self.pos] == rbf}
            if not alive:
                self.nstatus = 0; self.error = True
                self.b.ev("fpga", "ERROR at stream byte %d: got %02x, no known bitstream has it -> nSTATUS low" % (self.pos, rbf))
                return
            self.cand = alive; self.pos += 1
            done = [k for k, v in alive.items() if len(v) == self.pos]
            if done:
                if self.tail: self.tail_left = self.tail; self.tail_design = done[0]; return
                self._done(done[0])
        def _done(self, name):
            self.tail_left = None
            self.conf_done = 1; self.design = name
            self.b.ev("fpga", "CONF_DONE after %d bytes" % self.clocks); self.b.ev("fpga", "design %s" % self.design)
    return _BFpga


class Disc:
    """read-out port of the discovery bitstream"""
    def __init__(self, fb):
        self.fb = fb
        self.id, self.version = M.ID_WORD, M.VERSION
        self.rates = {12: 64512000.0, 21: 64512000.0, M.CH_OSC: 80e6}      # Hz per channel: DCO, TCXO copy, oscillator
        self.high = set(i for i, v in M.EXPECT_LEVEL.items() if v == "high")
        self.level_fn = None                    # (poll index) -> 64-bit level word; default: self.high + clocks toggling
        self.stuck_miso = None                  # test: FRM held at this level by somebody else
        self.frames = []                        # (magic, addr, write, [words])
        self.records = []                       # our design: per frame the 4-byte records the SHARC would take from DSPR
        self.misaligned = []                    # our design: frames whose clock count is not a multiple of 32 (SHARC records shifted)
        self.mosi = []
        self.drop = None                        # test: ("poll", n, line) at the n-th LEVEL poll, ("gate", g, s, line) s seconds into
                                                # the g-th open gate (1 = first); line "conf_done" / "nstatus" goes low then
        self.t_drop = None; self.gates = 0; self.level_polls = 0
        self.reset()
    def _drop(self, line):
        f = self.fb.fpga
        setattr(f, line, 0); self.t_drop = self.fb.now(); self.drop = None
        self.fb.ev("fpga", "%s low (test: configuration lost)" % ("CONF_DONE" if line == "conf_done" else "nSTATUS"))
    def tick(self):
        d = self.drop
        if d and d[0] == "gate" and self.ctrl & 1 and self.gates == d[1] and self.t_open is not None and self.fb.now() - self.t_open >= d[2]:
            self._drop(d[3])
    def reset(self):
        self.ctrl = 0; self.scratch = 0; self.cnt = [0] * 64; self.corr = [0] * 4; self.t_open = None
        self.cs = 1; self.miso = None; self.polls = 0; self.latched = 0
    def active(self): return self.fb.rails and self.fb.fpga.conf_done and getattr(self.fb.fpga, "design", None) in ("disc", "own")   # (the QEMU-like FPGA model knows one design)
    # our full design ("own"): only its debug block A9 (fpga/SPEC.md 4.5, rtl/dbg_port.v): 16 read-only words; FRM is
    # driven only inside an A9 frame (outside it the frame clock - the rig's own FRM - is seen)
    DBG_MAGIC = 0xA9
    dbg = [0x705DF0D1, 0x46440308, 0, 0x020000A0, (12 << 16) | 2, 0, (40 << 16) | 1280, (1 << 28) | (1 << 25) | (5 << 22) | 0x3F0005,
           0x40000 * 8, (1 << 16) | 1, 0x03040008, 0x000000A5, 0x0000000A, 0x00000010, 12288000, (1 << 13) | (1 << 10) | 2,
           0x006BF0D0, (25 << 16) | 1, 0x1C1AC083, 64512000, (1200 << 16) | (0x10000 - 1300), (2 << 16) | 3, 64512000, 48000,
           40000, 39000, 0xFFFF38, 0x000123, 0x12003456, (1 << 31) | 70740, 7074000, (1 << 30) | 0x0102]
    # revision 4 (VERSION 46440408, SPEC 4.5 sixth pass): words 32..40 and the raw ADC snapshot 64..95 (64 samples, word
    # 64 + j = {sample 2j, sample 2j + 1}); an older VERSION in dbg[1] answers 0 there, as the older dbg_port.v did
    dbg_ext = [(0x0FF0 << 16) | 0xFF38, (0x7FFF << 16) | 0x0001, (1 << 31) | (1 << 29) | 123, 48000, 0x12345600, 0x00ABCD00,
               500000, 400000, (7 << 16) | 3,
               # revision 10 (VERSION 46440a08): 41 DFR_RXIF frames without / with two+ samples, 42 balls J2 J1 N1 P2 P1 [31:27] +
               # SCS_ADC falling edges [23:16] + bits clocked with SCS_ADC low [15:0], 43 last 24-bit ADC SPI word
               (5 << 16) | 2, (0b10110 << 27) | (6 << 16) | 144, 0x000F12] + \
              [0x000818, 0x00143C, 0x00FF01] + [0] * 13 + [(1 << 8) | 3]
    # revision 11 (VERSION 46440b08): 44..59 the DSP's 24-bit ADC SPI words in order (23..8 R/W + address, 7..0 data), 60 [15:8]
    # replays done, [4:0] words captured
    raw = [(i * 37 - 1000) & 0xFFFF for i in range(64)]
    def ext(self): return self.dbg[1] >= 0x46440408
    def own(self): return getattr(self.fb.fpga, "design", None) == "own"
    def magic(self): return self.DBG_MAGIC if self.own() else M.MAGIC
    def levels(self):
        if self.level_fn: return self.level_fn(self.polls)
        v = sum(1 << i for i in self.high)
        for ch, hz in self.rates.items():
            if hz and (self.polls + ch) & 1: v |= 1 << ch
        return v
    def rd(self, a):
        if self.own():
            if a < 32: return self.dbg[a]
            if not self.ext(): return 0
            if a < (61 if self.dbg[1] >= 0x46440B08 else 44 if self.dbg[1] >= 0x46440A08 else 41): return self.dbg_ext[a - 32]
            if 64 <= a < 96: return (self.raw[2 * (a - 64)] << 16) | self.raw[2 * (a - 64) + 1]
            return 0
        if a == M.REG_ID: return self.id
        if a == M.REG_VERSION: return self.version
        if a == M.REG_CTRL: return self.ctrl
        if a == M.REG_STATUS: return (self.ctrl & 3) | ((self.ctrl & 1) << 2 if self.rates.get(M.CH_OSC) else 0)
        if a == M.REG_SCRATCH: return self.scratch
        if a == M.REG_NSCRATCH: return ~self.scratch & 0xFFFFFFFF
        if a == M.REG_LEVEL0: return self.latched & 0xFFFFFFFF
        if a == M.REG_LEVEL1: return self.latched >> 32
        if M.REG_C_OSC <= a <= M.REG_C_X: return self.corr[a - M.REG_C_OSC]
        if a >= M.REG_CNT: return self.cnt[a - M.REG_CNT] & 0xFFFFFFFF
        return 0
    def wr(self, a, w):
        if a == M.REG_SCRATCH: self.scratch = w
        elif a == M.REG_CTRL:
            now = self.fb.now()
            if w & 1 and not self.ctrl & 1: self.t_open = now; self.gates += 1
            if not w & 1 and self.ctrl & 1 and self.t_open is not None:
                dt = now - self.t_open
                for ch, hz in self.rates.items(): self.cnt[ch] += int(hz * dt)
                self.corr[0] += int(self.rates.get(M.CH_OSC, 0) * dt)
            if w & 2 and not w & 1: self.cnt = [0] * 64; self.corr = [0] * 4
            self.ctrl = w & 0x013F3F03
    def edge(self, n, old, new):
        fb = self.fb
        if not self.active(): self.miso = None; self.cs = 1; return
        if n == "DSPCS":
            if new == 0:
                self.cs = 0; self.bits = 0; self.b0 = self.b1 = 0; self.valid = False; self.w = 0; self.nw = 0; self.words = []; self.write = 0; self.addr = 0
                self.mosi = []
            elif self.cs == 0:
                self.cs = 1; self.miso = None
                self.frames.append((self.b0, self.b1 & 0x7F, self.write, self.words))
                if self.own():                  # the same wires go to the SHARC (SM p81): it takes 4-byte records - a frame
                    by = [int("".join(map(str, self.mosi[i:i + 8])), 2) for i in range(0, len(self.mosi) - 7, 8)]   # of our design must keep
                    rec = [bytes(by[i:i + 4]).hex() for i in range(0, len(by), 4)]                                 # them aligned (DIAG06Z)
                    self.records.append(rec)
                    if self.bits % 32:
                        self.misaligned.append((hex(self.b0), self.b1, self.bits))
                        self.fb.violation("A9 frame of %d clocks (not a multiple of 32): the SHARC's command records are shifted for good" % self.bits)
                    elif self.valid and any(r != "a9000000" for r in rec[1:]):
                        self.fb.violation("A9 frame: DSPR records after the header %s, not a9000000 (the SHARC takes them as commands)" % rec[1:4])
            return
        if self.cs: return
        if new == 1:                            # rising DSPCK: DSPR sampled
            r = fb.pin_out("DSPR") or 0
            self.mosi.append(r)
            self.bits += 1
            if self.bits <= 8:
                self.b0 = (self.b0 << 1) | r
                if self.bits == 8: self.valid = self.b0 == self.magic()
            elif self.bits <= 16:
                self.b1 = (self.b1 << 1) | r
                if self.bits == 16:
                    self.write = self.b1 >> 7; self.addr = self.b1 & 0x7F
                    self.latched = self.levels(); self.polls += 1
                    d = self.drop
                    if self.valid and not self.write and self.addr == M.REG_LEVEL0:
                        self.level_polls += 1
                        if d and d[0] == "poll" and self.level_polls >= d[1]: self._drop(d[2])
            elif self.valid and self.write and not self.own():      # (dbg_port.v: no write frames)
                self.w = (self.w << 1) | r; self.nw += 1
                if self.nw == 32:
                    self.wr(self.addr, self.w); self.words.append(self.w); self.addr = (self.addr + 1) & 0x7F; self.w = 0; self.nw = 0
        elif new == 0 and self.valid and not self.write and self.bits >= 16:
            k = (self.bits - 16) % 32
            if k == 0: self.cur = self.rd(self.addr); self.words.append(self.cur); self.addr = (self.addr + 1) & 0x7F
            self.miso = (self.cur >> (31 - k)) & 1
    def frm(self):
        """level on FRM as the CPU sees it; None = this design does not own the line now"""
        if not self.active(): return None
        if self.stuck_miso is not None: return self.stuck_miso
        if self.own(): return None if (self.cs or self.miso is None or not self.valid or self.write) else self.miso
        return 1 if self.miso is None else self.miso


class BitBang:
    """IC553 and the SHARC's boot input on the RBT wires driven as port pins"""
    def __init__(self, fb):
        self.fb = fb; self.sel = False; self.streamed = bytearray()
    def select(self):
        self.sel = True; self.n = 0; self.op = 0; self.acc = 0; self.nacc = 0; self.si_bad = False
    def deselect(self): self.sel = False
    def nop(self): return self.sel and self.n >= 8 and self.op == 0
    def clock(self):
        fb = self.fb; fl = fb.flash
        si = fb.pin_out("RBT_DO"); si = 1 if si is None else si
        di = fb.pin_out("RBT_DI")
        if self.n < 8:
            self.op = (self.op << 1) | si; self.n += 1
            if di is not None: fb.violation("RBT_DI driven by the CPU while IC553 is selected and has not taken its opcode")
            if self.n == 8:
                fl.gpio_ops.append(self.op)
                if self.op != 0: fb.violation("IC553: bit-banged opcode %02x (only 00 = no instruction may be formed)" % self.op)
            return
        self.n += 1
        if si and not self.si_bad: self.si_bad = True; fb.violation("IC553 SI (RBT_DO) not held low while the flash is selected for the RAM boot")
        if di is None: return
        if getattr(fl, "nop_drives", False): fb.violation("RBT_DI driven by the CPU against IC553's output"); return
        self.acc = (self.acc << 1) | di; self.nacc += 1
        if self.nacc == 8:
            self.streamed.append(self.acc)
            if fb.fpga.user and fb.mux == 1: fb.sharc.boot_byte(self.acc, len(self.streamed) - 1)
            self.acc = 0; self.nacc = 0


def attach(fb, b, qemu=False, m=None):
    """fb = the dspfpga.Board of the session (models already in place), b = the rig's DBoard, m = the machine"""
    bb = BitBang(fb); disc = Disc(fb)
    fb.flash.gpio_ops = []
    fb.bitbang, fb.disc = bb, disc
    fb.gpio_dclk = 0
    fb.dspcs_falls = []                                 # times of every DSPCS falling edge (a read-out frame starts)

    # ---- passive-serial timing of the configurations with a bit-banged DCLK (fpga/DATASHEET_CHECK.md 5.2, DS Table 40).
    # Clock of these checks = the machine's time WITHOUT the steps the rig adds per chunk of 400 000 instructions (8.3 ms
    # each, rig.Session.run: m.chunk_cycles): only the waits the firmware times itself (timer reads) count. That is a
    # lower bound of the real time, so a wait the firmware leaves out shows as missing whatever the chunk boundaries do.
    def wnow():
        return (m.cycles - getattr(m, "chunk_cycles", 0)) / dspfpga.CPU_HZ if m is not None else fb.now()
    tm = fb.ps_timing = dict(cfg_fall=None, cfg_rise=None, first=None, cd=None, falls=0, used=True, t_on=None, st_seen=None, log=[])
    def ps_bad(msg): fb.violation("passive serial timing: " + msg)
    def t_pwrs():
        tm.update(cfg_fall=None, cfg_rise=None, first=None, cd=None, falls=0, used=True, t_on=wnow() if fb.rails else None, st_seen=None)
    def t_cfg(new):
        now = wnow()
        if new == 1:
            if fb.rails: tm.update(cfg_rise=now, first=None, cd=None, falls=0, used=True, st_seen=None)
            return
        if tm["cd"] is not None and not tm["used"] and tm["falls"] < 2:
            ps_bad("%d DCLK falling edges after CONF_DONE before nCONFIG went low (at least 2 start the initialisation)" % tm["falls"])
        tm.update(cfg_fall=now, cfg_rise=None, first=None, cd=None, used=True, st_seen=None)
    def t_st_read(level):                               # the firmware reads nSTATUS: the first high it sees after nCONFIG high
        if level and tm["cfg_rise"] is not None and tm["st_seen"] is None: tm["st_seen"] = wnow()
    def t_rise_dclk():                                  # after the model took the bit
        now = wnow()
        if tm["cfg_rise"] is not None and tm["first"] is None:
            tm["first"] = now
            rise, t_on = tm["cfg_rise"], tm["t_on"] if tm["t_on"] is not None else tm["cfg_rise"]
            low_from = max(x for x in (tm["cfg_fall"], t_on) if x is not None)
            # nSTATUS rose at the latest when the firmware first read it high (else: nCONFIG high + the model's delay)
            t_st = tm["st_seen"] if tm["st_seen"] is not None else rise + getattr(fb.fpga, "nstatus_delay", 0.0)
            rec = dict(after_pwrs=rise - t_on, low=rise - low_from, cf2ck=now - rise, st2ck=now - t_st)
            tm["log"].append(rec)
            if rec["after_pwrs"] < 10e-3: ps_bad("nCONFIG released %.0f us after PWRS (>= 10 ms: POR, 1R8V)" % (rec["after_pwrs"] * 1e6))
            if rec["low"] < 500e-9: ps_bad("nCONFIG low for %.0f ns before it rose (>= 500 ns, tCFG)" % (rec["low"] * 1e9))
            if rec["cf2ck"] < 230e-6: ps_bad("first DCLK %.0f us after nCONFIG high (>= 230 us, tCF2CK)" % (rec["cf2ck"] * 1e6))
            if rec["st2ck"] < 2e-6: ps_bad("first DCLK %.1f us after nSTATUS high (>= 2 us, tST2CK)" % (rec["st2ck"] * 1e6))
        if tm["first"] is not None and tm["cd"] is None and fb.fpga.conf_done:     # (CONF_DONE rose with this bit)
            tm.update(cd=now, falls=0, used=False)
    def t_fall_dclk():
        if tm["cd"] is not None and not tm["used"]: tm["falls"] += 1
    def t_use(what):
        if tm["cd"] is None or tm["used"]: return
        tm["used"] = True; now = wnow()
        rec = tm["log"][-1]; rec.update(cd2um=now - tm["cd"], falls=tm["falls"], use=what)
        if tm["falls"] < 2: ps_bad("%s with %d DCLK falling edges after CONF_DONE (at least 2 start the initialisation)" % (what, tm["falls"]))
        if now - tm["cd"] < 650e-6: ps_bad("%s %.0f us after CONF_DONE (>= 650 us, tCD2UM)" % (what, (now - tm["cd"]) * 1e6))
    rx3 = fb.rspi3.dev
    if hasattr(rx3, "xfer"):
        x3 = rx3.xfer
        def xfer3(bits, v):
            t_use("RSPI3 word"); return x3(bits, v)
        rx3.xfer = xfer3

    orig_edge = fb._edge
    def edge(n, old, new):
        if n == "RBT_CS":
            if new == 0 and fb.rails: bb.select()
            elif bb.sel: bb.deselect()
        elif n == "RBT_CK" and new == 1 and old == 0 and fb.rails and bb.sel:
            bb.clock(); return
        elif n == "RBT_CK" and new == 1 and old == 0 and fb.rails:
            fb.gpio_dclk += 1                           # bit-banged DCLK edges (passive serial from RAM)
            if not qemu: orig_edge(n, old, new)         # the QEMU machine's FPGA counts RSPI4 bytes only (Q:rz_a1h.c 419-430)
            t_rise_dclk(); return
        elif n == "RBT_CK" and new == 0 and old == 1 and fb.rails and not bb.sel:
            t_fall_dclk()
        elif n in ("DSPCK", "DSPCS"):
            if n == "DSPCS" and new == 0 and fb.rails:
                fb.dspcs_falls.append(fb.now()); t_use("read-out frame")
            disc.edge(n, old, new)
        elif n in ("PWRS", "RBT_CFG"):
            if n == "RBT_CFG": t_cfg(1 if new == 1 else 0)
            orig_edge(n, old, new); bb.sel = False
            if n == "PWRS": t_pwrs()
            if not disc.active(): disc.reset()
            return
        orig_edge(n, old, new)
    fb._edge = edge
    # passive serial / boot stream bit-banged on P4: millions of PSR4 writes that change only RBT_CK / RBT_DI while both
    # are port outputs. They take this short way (same effect as Board.port_write + _edge, without the per-pin scan).
    P4, PM4, PMC4, PSR4 = 0xFCFE3010, 0xFCFE3310, 0xFCFE3410, 0xFCFE3110
    orig_pw = fb.port_write
    def port_write(a, size, v):
        if a == PSR4 and size == 4:
            m = (v >> 16) & 0xFFFF
            if m and not m & ~0x9 and not (fb.reg(PM4) | fb.reg(PMC4)) & 0x9:
                cur = fb.sh.get(P4, 0); new = (cur & ~m) | (v & m)
                if new != cur:
                    fb.sh[P4] = new
                    if new & ~cur & 1 and fb.rails:
                        if bb.sel: bb.clock()
                        else:
                            fb.gpio_dclk += 1
                            if fb.pin_out("RBT_CS") != 1: fb.violation("DATA0 driven by the CPU while IC553 is not held deselected (RBT_CS high)")
                            if not qemu: fb.fpga.ps_bit(new >> 3 & 1)      # (QEMU: port-driven DCLK reaches no FPGA)
                            t_rise_dclk()
                    elif cur & ~new & 1 and fb.rails and not bb.sel: t_fall_dclk()
                return
        orig_pw(a, size, v)
    fb.port_write = port_write
    orig_ext = fb.ext
    def ext(name):
        if name in ("RBT_ST", "RBT_BT") and fb.rails:
            disc.tick()                                 # (a test's loss of configuration inside a gate)
            if name == "RBT_ST":
                v = fb.fpga.nstatus_now() if hasattr(fb.fpga, "nstatus_now") else fb.fpga.nstatus
                t_st_read(v); return v
        if name == "RBT_DI" and fb.rails and bb.nop() and getattr(fb.flash, "nop_drives", False): return 0
        if name == "RBT_DI" and qemu: return 0         # QEMU: P4_3 has no pull, an undriven input reads low (Q:gpio.c 149-165, 714-716)
        return orig_ext(name)
    fb.ext = ext
    frm0 = b.ext[(2, 9)]
    def frm():
        fb.sync()
        v = disc.frm()
        return frm0() if v is None else v
    b.ext[(2, 9)] = frm
    b.bitbang, b.disc = bb, disc
