"""DSP / FPGA / audio side of the board for the diagnostic firmware's group `dsp`:

    s = Session(flags=3, setup=dsprig.setup)

attaches the board model of emu/dspfpga (IC553 on RSPI4, the FPGA in Passive Serial, the boot-select /
identity port on RSPI3, the SHARC boot listener with HSK0 / HSK1, the C5517 on RSPI0) and the audio
clock + IF-DSP word bookkeeping of emu/audiomodel to the diag rig's DBoard. Nothing of those packages
is changed: their classes are imported and
  - the dspfpga board gets its port writes replayed from the machine's write log (as its own
    attach_machine() does), reads STBCR10 from the diag rig's CPG model, takes time from the machine and
    reports its violations to the machine (so Session.problems() shows them),
  - its input pins are served through DBoard.ext,
  - thin subclasses add the switches the tests need (a part absent / dead).

Handles on s.board:
  dspfpga   the dspfpga.Board (trace, words, other_words, rails, mux, ...)
  ic553     IC553 model         .present = False: nothing answers; .ID; .img = other content; .cmds
  fpga      FPGA model          .dead = True: nSTATUS never rises
  sharc     SHARC boot model    .need / .scenario (see emu/dspfpga); .mute = True: runs but answers nothing
  dvdsp     C5517 model         .dead = True: no boot, no version frame
  ifdsp     audiomodel.ifdsp.IfDsp fed with every command word that reaches the running IF-DSP
            (.words, .p = latest word per opcode, .errors, .forbid)
  audio     audiomodel.hw.AudioSide: BCLK / FRM on P2_8 / P2_9 while the SHARC runs
  audio_clocks = False: the DSP runs but gives no word clock
  beeps     [dict(tone, level, gate, route, t_on, t_off)] one entry per beep the command words produced
fine_time(s) makes the session's virtual time fine enough for the firmware's FRM edge count (test `beep`).

Second configuration, `make_setup(qemu=True)` / `setup_qemu`: the same board, with the parts behaving as the
project's QEMU machine models them in its default set-up (live_view.py build_launch(): RZA1H_IFDSP=sharc with the
IC553 image, RZA1H_DVDSP=c55). Written from the QEMU sources (<qemu7300>/qemu-machine/src, called
Q: below) - what differs from the models above:
  IC553   QIc553    READ 03 / 0B and RDSR 05 only, NO RDID: any other opcode leaves SO high   (Q:sharc.c 2231-2260)
                    .present = False = no image loaded: RSPI4 reads 00 (fake_fpga_xfer)        (Q:rspi2.c 1456-1462)
  FPGA    QFpga     nSTATUS = nCONFIG; CONF_DONE once 348812 bytes were clocked on RSPI4 with nCONFIG high: the
                    bytes are counted, not parsed, a damaged stream configures too          (Q:rz_a1h.c 209, 412-459)
  SHARC   QSharc    Icom's program behind ADI's boot kernel: HSK0 / HSK1 LOW in reset, high (pull-ups) from the
                    release; 384 words by the boot ROM, then the kernel paces with HSK0 and may be up to 5 words
                    behind; the program drives HSK1 low some 10000 words after the kernel is done, raises it after
                    boot select 2; replies are ready W = 50 us after the word that asked; a poll 80000000 is
                    answered with a class-1 status word; identity b-halves f0313132 / f0313031 / f0313030
                    (Q:sharc.c 1629-1647, 2263-2271, 2445-2453, 2483, 2510; rz_a1h.c 2092-2103; sharc_iop.c 1226-1232;
                    705-qemu/docs/research/sharc_core.md 92-96, 792-803)
  C5517   QDv       Icom's DV program: the boot ROM reads the flash only in FPGA route 3 (else it retries), the
                    program announces itself with the version frame 16 00 "1.11-000" "1.41-000" 00 00 00 00 FF
                    about 0.35 s after the release (DSP_REQ high) and answers the identify request with the same
                    frame; MISO idles ff; no gating by DSP_PD or the rails
                    (Q:c55x.c 243-262, 304, 858-934; 705-qemu/docs/research/dv_dsp.md 45-52, 79-82, 88-118, board9700.md 580)
  RBT     port-driven RBT_CK edges reach no FPGA (it counts RSPI4 bytes only), and P4_3 = RBT_DI has no pull: as
          an input it reads LOW (bootrig.attach(qemu=True); Q:rz_a1h.c 419-430, gpio.c 149-165, 714-716) - what
          `fpga load` / `dsp load` of a file meet on the live emulator (test_m_boot.py q_live)
  FRM     P2_9 is a free-running square wave of 96 kHz (SSIF_FRAME_HZ, the IC-7300's rate) whatever the DSP does;
          BCLK P2_8 is not clocked                                                           (Q:gpio.c 670-693, 712)
          s.board.frm_hz = 48000 gives the rate the 705's link has (Q:ssif.c 93, sharc_iop.c 392).
Marked [Aq] in the code: a number the QEMU sources do not give (they follow from Icom's program running there).
"""
import os, sys
HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE); ROOT = os.path.dirname(EMU)
for p in (EMU, HERE):
    if p not in sys.path: sys.path.insert(0, p)
import dspfpga, bootrig
from audiomodel import hw, ifdsp
from unicorn.arm_const import UC_ARM_REG_PC

CPU_HZ = dspfpga.CPU_HZ
STBCR10 = 0xFCFE043C
INPUTS = ("RBT_ST", "RBT_BT", "SCEN", "HSK0", "HSK1", "DSP_REQ", "DRESDD", "RBT_CK", "RBT_CS", "RBT_DO", "RBT_DI")
# bits of command word 00 that ask for transmit / keying, and the TX audio words (docs/RX_CONTROL.md 4.1)
FORBID = [(0x00, 0x00998418, "word 00 transmit / keying / TX modulation bits"), (0x58, 0x00FFFFFF, "TX audio level"),
          (0x59, 0x00FFFFFF, "TX monitor level")]
_img = None


def image():
    """the genuine IC553 content: decoded from inputs/705E140.dat (or a dump given as IC553_IMAGE)"""
    global _img
    if _img is None:
        p = os.environ.get("IC553_IMAGE")
        _img = open(p, "rb").read() if p else dspfpga.dsp_image()
    return _img


class DIc553(dspfpga.Ic553):
    present = True
    def byte(self, mosi):
        if not self.present:                        # no part on the bus: SO floats, R586 pulls it high
            if self.n == 0: self.op = mosi; self.addr0 = None
            self.n += 1
            return None
        return dspfpga.Ic553.byte(self, mosi)


class DFpga(dspfpga.Fpga):
    dead = False
    def set_nconfig(self, level):
        dspfpga.Fpga.set_nconfig(self, level)
        if self.dead: self.nstatus = 0


class DSharc(dspfpga.Sharc):
    mute = False
    def word(self, w):
        if not self.mute: dspfpga.Sharc.word(self, w)


class DDv(dspfpga.Dv):
    dead = False
    def release(self):
        dspfpga.Dv.release(self)
        if self.dead: self.state = "dead"


# ---------------------------------------------------------------- the QEMU machine's models (see the module text)
Q_FRM_HZ = 96000                                    # Q:gpio.c 674 SSIF_FRAME_HZ
Q_W = 50e-6                                         # Q:sharc.c 26-27, 2362 (and c55x.c 24): CPU -> DSP latency W


class QIc553(DIc553):
    """Q:sharc.c 2231-2260 rza1h_ic553_byte(): st 0 command (03 / 0B -> address, 05 -> status, anything else -> 5 =
    SO stays high), 1..3 address, 7 the dummy byte of 0B, 4 data, 6 status 00. Chip select = SPCR.SPE (rspi2.c 1879)."""
    def byte(self, mosi):
        n = self.n; self.n += 1
        if n == 0:
            self.op = mosi; self.addr0 = None
            if mosi not in (0x03, 0x0B, 0x9F, 0x05): self.b.violation("IC553: opcode %02x (only READ/RDID/RDSR are allowed)" % mosi)
        if not self.present: return 0x00            # no image: the 7300 FPGA mock answers on RSPI4, 00 for every byte
        if n == 0: return None
        if self.op in (0x03, 0x0B):
            if n <= 3:
                self.addr = (self.addr << 8) | mosi
                if n == 3: self.addr0 = self.addr
                return None
            if self.op == 0x0B and n == 4: return None
            v = self.img[self.addr % len(self.img)]; self.addr = (self.addr + 1) & 0x1FFFFF; self.out += 1
            return v
        if self.op == 0x05: self.out += 1; return 0
        return None                                 # RDID 9F and every other opcode: no answer

    def deselect(self):
        if self.sel and self.op is not None: self.cmds.append((self.op, self.addr0 if self.op in (0x03, 0x0B) else None, self.out))
        self.sel = False


class QFpga(DFpga):
    """Q:rz_a1h.c 400-470: nSTATUS = power && nCONFIG; every RSPI4 byte with nCONFIG high counts (rspi2.c 1453-1455),
    CONF_DONE at FPGA_BITSTREAM_BYTES; nCONFIG low or PWRS off clears. The design runs at once (no clocks after)."""
    BYTES = 348812                                  # Q:rz_a1h.c 209
    def ps_byte(self, rbf):
        if not (self.b.rails and self.nconfig and self.nstatus) or self.conf_done: return
        self.clocks += 1
        if self.clocks >= self.BYTES:
            self.conf_done = 1; self.user = True
            self.b.ev("fpga", "CONF_DONE after %d bytes" % self.clocks); self.b.ev("fpga", "user mode")


class QSharc(DSharc):
    """Icom's IF-DSP program on the SHARC core model, SPI-slave boot through ADI's kernel (Q:sharc.c 8-25)."""
    ROM_WORDS = 384                                 # Q:sharc_iop.c 1226: the boot ROM's receive DMA (the kernel)
    FIFO = 5                                        # Q:sharc_iop.c 1229-1232, sharc.c 1631: words taken while the kernel is busy
    PACE_EVERY = 0x100                              # [Aq] the kernel drops HSK0 per block; block sizes are the image's
    pace_s = 60e-6                                  # [Aq]
    init_s = 0.022                                  # [Aq] kernel done at 36092 words, HSK1 low when the stock CPU had clocked 47104 (sharc_core.md 800-802)
    run_s = 0.020                                   # [Aq] boot select 2 -> region 2 read -> HSK1 high
    hsk0_early = False                              # test: the program drives HSK0 low (no reply) BEFORE it drives HSK1 low
    poll_word = 0x10000000                          # class-1 status word, the answer to 80000000 (sharc_core.md 96)
    unsolicited = ()                                # test: reply words waiting when the program starts
    polls = 0                                       # polls answered since the session began (not cleared by a reset)
    ID = {0: 0xF0333036, 1: 0xF0313132, 2: 0xF0333030, 3: 0xF0313031, 4: 0xF0333030, 5: 0xF0313030}   # sharc_core.md 94-96

    @property
    def replies(self):
        self._tick()
        now = self.b.now()
        while self.pending and self.pending[0][0] <= now: self._ready.append(self.pending.pop(0)[1])
        return self._ready
    @replies.setter
    def replies(self, v): self._ready = list(v); self.pending = []

    def reset(self):
        dspfpga.Sharc.reset(self)
        self.t_done = self.t_run = None; self.late = 0

    def release(self):                              # Q:rz_a1h.c 2092-2098: DRESD && PWRS, nothing else
        self.state = "boot"; self.b.ev("sharc", "reset released: boot ROM waits on the SPI slave")

    def boot_byte(self, v, addr):                   # (RbtBus calls this in boot select 1 only: Q:sharc.c 2263)
        if self.state != "boot": return
        now = self.b.now()
        if self.n == 0: self.first_addr = addr
        self.n += 1; self.crc = dspfpga.zlib.crc32(bytes([v]), self.crc)
        if self.n % 4 == 0:
            self.words_in += 1
            if now < self.pause_until:
                self.late += 1
                if self.late > self.FIFO: self.b.violation("SHARC: %d boot words clocked while HSK0 is low (the kernel's receive buffer holds %d)" % (self.late, self.FIFO))
            else: self.late = 0
            if self.scenario == "slow": self.pause_until = now + self.pause_s
            elif self.words_in >= self.ROM_WORDS and self.words_in % self.PACE_EVERY == 0: self.pause_until = now + self.pace_s
        if self.n >= self.need:
            self.state = "init"; self.t_done = now
            self.b.ev("sharc", "boot stream accepted: %d bytes from %06x, crc32 %08x" % (self.n, self.first_addr, self.crc))

    def _tick(self):
        now = self.b.now()
        if self.state == "init" and now >= self.t_done + self.init_s:
            self.state = "loaded"; self.b.ev("sharc", "program started (HSK1 low)")
            self.select_changed()
        if self.state == "starting" and now >= self.t_run:
            self.state = "running"; self.b.ev("sharc", "running (HSK1 high)")
            self.pending = [(now, w) for w in self.unsolicited]

    def select_changed(self):
        if self.state == "loaded" and self.b.mux == 2: self.state = "starting"; self.t_run = self.b.now() + self.run_s

    def hsk0(self):                                 # FLAG2; low while the core does not run (Q:sharc.c 2483, 2510)
        self._tick()
        if self.state == "boot": return 0 if self.b.now() < self.pause_until else 1
        if self.state == "init": return 0 if self.hsk0_early else 1
        if self.state == "running": return 1 if self.replies else 0
        return 0

    def hsk1(self):                                 # FLAG1 (Q:rz_a1h.c 2074-2079, 2101-2103)
        self._tick()
        return 1 if self.state in ("boot", "init", "running") else 0

    def word(self, w):
        self._tick()
        if self.state != "running" or self.mute: return
        if w >> 24 == 0xE0: self.queue_id(self.ID.get(w & 7, 0xF0000000))     # (08P: answered with the next poll, dspfpga.Sharc)

    def poll(self):                                 # 80000000: the program builds its reply block and raises HSK0:
        self._tick()                                # a queued class-F word first (identity / 7E answer), then the status word
        if self.state != "running" or self.mute: return
        if self.idq: self.pending.append((self.b.now() + Q_W, self.idq.pop(0)))
        if self.poll_word is None: return
        self.polls += 1
        self.pending.append((self.b.now() + Q_W, self.poll_word))


class QFpgaCmd(dspfpga.FpgaCmd):
    """RSPI3 as the QEMU machine has it: the same word framing; the poll word reaches the DSP program"""
    def xfer(self, bits, v):
        n = len(self.b.words)
        out = dspfpga.FpgaCmd.xfer(self, bits, v)
        # (08P: the poll word reaches sharc.poll() in dspfpga.FpgaCmd.xfer itself)
        return out


class QDv(DDv):
    """Icom's DV program on the C5517 model (Q:c55x.c 8-16)."""
    BOOT_S = 0.35                                   # [Aq] route 3 boot at 3.47 s, version frame at 3.82 s (board9700.md 580; loader after 201 ms: c55x_status.md 158)
    FRAME = bytes([0x16, 0x00]) + b"1.11-000" + b"1.41-000" + bytes(4) + b"\xff"     # dv_dsp.md 88-118

    def reset(self): dspfpga.Dv.reset(self); self.t_boot = None

    def release(self):                              # Q:c55x.c 858-882: DRESDD only (R631 pull-up); DSP_PD is its INT0, no gate
        self.state = "rom"; self.t_boot = None
        self.b.ev("dv", "reset released: boot ROM")

    def _tick(self):
        if self.state != "rom" or self.dead: return
        fl = self.b.flash
        ok = self.b.fpga.user and self.b.mux == 3 and getattr(fl, "present", True) and fl.img[0:2] == b"\x09\xaa"   # Q:c55x.c 243-246: flash only in route 3; 09AA or retry
        if not ok: self.t_boot = None; return
        if self.t_boot is None: self.t_boot = self.b.now(); self.b.ev("dv", "boots from IC553 (route 3)")
        elif self.b.now() - self.t_boot >= self.BOOT_S:
            self.state = "run"; self.tx = bytearray(self.FRAME)
            self.b.ev("dv", "version frame announced")

    def xfer(self, bits, v):
        self._tick()
        out = 0xFF                                  # Q:c55x.c 919: ff unless the program runs
        if self.state == "run":
            if self.tx: out = self.tx.pop(0)
            self.rx.append(v & 0xFF)
            if len(self.rx) >= 4 and self.rx[-4] == 0x03 and self.rx[-3] == 0x00 and self.rx[-1] == 0xFF:
                self.tx += self.FRAME; self.b.ev("dv", "version request")
        return out

    def req(self): self._tick(); return 1 if self.tx else 0


class Words(list):
    """the board's list of command words (other than boot select / identity / poll / read): every
    append is also given to the IF-DSP word model and to the beep bookkeeping"""
    def __init__(self, board, clock):
        list.__init__(self); self.b, self.clock = board, clock
    def append(self, w):
        list.append(self, w)
        b, d = self.b, self.b.ifdsp
        if b.dspfpga.sharc.state != "running": return           # nobody listens
        d.booted = True
        d.frame_end(w, 0)
        if w >> 24 == 0x44:
            tone = (w >> 16) & 0xFF
            if b.beeps and b.beeps[-1]["t_off"] is None: b.beeps[-1]["t_off"] = self.clock.t()
            if tone:
                w02 = [x for x in b.dspfpga.words if x >> 24 == 0x02]        # (word 02 is taken by the FPGA: boot select + audio route)
                b.beeps.append(dict(tone=tone, level=(d.p.get(0x50, 0) >> 16) & 0xFF, gate=bool(d.p.get(0x01, 0) & 0x800),
                                    route=(w02[-1] >> 8) & 3 if w02 else 0, t_on=self.clock.t(), t_off=None))


def make_setup(img=None, qemu=False):
    """setup function for rig.Session; img = content of IC553 (default: the genuine image); qemu = the parts as the
    QEMU machine models them (module text)"""
    def setup(s):
        m, b = s.m, s.board
        genuine = image()
        fb = dspfpga.Board(img if img is not None else genuine, None, fpga_ref=genuine)
        if qemu:
            fb.flash = QIc553(fb, fb.image); fb.fpga = QFpga(fb, genuine); fb.sharc = QSharc(fb, fb.image, None); fb.dv = QDv(fb)
            fb.rspi3.dev = QFpgaCmd(fb)
        else:
            fb.flash = DIc553(fb, fb.image); fb.fpga = bootrig.BFpga(DFpga)(fb, genuine); fb.sharc = DSharc(fb, fb.image, None); fb.dv = DDv(fb)
        fb.rspi0.dev = fb.dv
        fb.now = m.t
        def advance(sec): m.cycles += int(sec * CPU_HZ)
        fb.advance = advance
        fb.pc = lambda: m.uc.reg_read(UC_ARM_REG_PC)
        def violation(msg):
            if b.tx_allowed and msg.startswith("SCTXS"): return     # group tx, armed: the DBoard policy governs SCTXS
            fb.violations.append(msg); m.violation("dsp board: " + msg)
        fb.violation = violation
        reg0 = fb.reg
        fb.reg = lambda a: b.cpg.r.get(a, 0xFF) if a == STBCR10 else reg0(a)     # the module-stop register lives in the rig's CPG
        idx = [0]
        def sync():
            w = m.io_writes
            while idx[0] < len(w):
                ph, a, size, v = w[idx[0]]; idx[0] += 1
                if 0xFCFE3000 <= a < 0xFCFE7400: fb.port_write(a, size, v)
            if idx[0] > 200000: del w[:idx[0]]; idx[0] = 0  # (this replay is the log's only reader in a diag session; a bit-banged
                                                            #  bitstream makes millions of port writes: the log would take gigabytes)
        fb.sync = sync
        b.pin_hooks.append(sync)
        b.fast_p4 = sync
        for r in (fb.rspi0, fb.rspi3, fb.rspi4): b.add(r.base, r.base + 0x100, r)
        def inp(name):
            def f():
                sync()
                return fb.ext(name)
            return f
        for name in INPUTS: b.ext[dspfpga.PINS[name]] = inp(name)

        class Clock:
            t = staticmethod(m.t)
        side = hw.AudioSide(Clock)
        b.audio_clocks = True
        def audio(level):
            def f():
                sync()
                run = fb.rails and fb.sharc.state == "running" and b.audio_clocks
                if run and not side.running: side.start()
                if not run and side.running: side.stop()
                return level()
            return f
        def frm():
            m.cycles += 96                              # a port read costs time (0.25 us), as in emu/audiomodel/rig.py
            return side.frm_level()
        b.qemu = qemu; b.frm_hz = Q_FRM_HZ
        def qfrm():                                     # Q:gpio.c 675-693: a square wave on the virtual clock, nothing gates it
            m.cycles += 96
            return int(m.t() * 2 * b.frm_hz) & 1 if b.audio_clocks else 0
        b.ext[(2, 9)] = qfrm if qemu else audio(frm)
        b.ext[(2, 8)] = (lambda: 0) if qemu else audio(side.bclk_level)
        b.ext[(2, 10)] = lambda: 0

        b.dspfpga, b.ic553, b.fpga, b.sharc, b.dvdsp, b.audio = fb, fb.flash, fb.fpga, fb.sharc, fb.dv, side
        b.ifdsp = ifdsp.IfDsp(Clock, side); b.ifdsp.forbid = list(FORBID)
        b.beeps = []
        fb.other_words = Words(b, Clock)
        bootrig.attach(fb, b, qemu, m)                   # module m_boot: bit-banged RBT bus, discovery read-out (bootrig.py)
    return setup


setup = make_setup()
setup_qemu = make_setup(qemu=True)


def fine_time(s, chunk=200):
    """for a session whose firmware test counts edges of the 48 kHz word clock: the cycle counter moves 0.25 us
    per read (as in emu/audiomodel/rig.py) and the chunks are short (200 instructions). Until v85 this was what made the
    rig's per-chunk instruction time come in steps of chunk * 8 cycles (4 us) instead of 42 us, shorter than half a period of
    FRM (10.4 us); since v86 the instruction time is counted per instruction (svcemu.Machine), the short chunks are kept"""
    s.m.ccnt_step = 96
    inner = s.m.run
    def run(until=None, **kw):
        kw["chunk"] = min(kw.get("chunk", chunk), chunk)
        return inner(until=until, **kw)
    s.m.run = run


def idle_problems(s):
    """what must hold after every test of the group: rails off, every pin of the DSP / FPGA side an
    input again, the three RSPI modules stopped, FPGA and DSPs unpowered, IC553 only read"""
    fb = s.board.dspfpga; fb.sync(); bad = []
    drv = [n for n in dspfpga.PINS if n not in ("UPWS", "P1_2", "P1_3", "P1_4", "P1_5") and fb.pin_out(n) is not None]
    if drv: bad.append("pins still driven: %s" % drv)
    for port, mask, name in ((4, 0x000F, "RSPI4"), (3, 0x000F, "RSPI3"), (2, 0xF000, "RSPI0")):
        if s.board.gpio.get("PMC", port) & mask: bad.append("%s pins left in alternate function" % name)
    if (fb.reg(STBCR10) & 0x98) != 0x98: bad.append("RSPI module clocks left on: STBCR10 %02x" % fb.reg(STBCR10))
    if fb.rails: bad.append("dsp board still powered")
    if fb.fpga.conf_done or fb.sharc.state != "reset" or fb.dv.state != "reset": bad.append("FPGA / DSP not in reset: %s %s %s" % (fb.fpga.conf_done, fb.sharc.state, fb.dv.state))
    ops = sorted(set(c[0] for c in fb.flash.cmds))
    if any(o not in (0x03, 0x9F) for o in ops): bad.append("IC553 opcodes %s" % ops)
    if fb.violations: bad.append("dsp board violations: %s" % fb.violations[:3])
    if s.board.ifdsp.errors: bad.append("IF-DSP word errors: %s" % s.board.ifdsp.errors[:3])
    if any(e[1] == "SCTXS 1" for e in fb.trace if e[0] == "pin"): bad.append("SCTXS was driven high")
    return bad
