"""emu/dspfpga - register-level model of the FPGA / DSP side of the IC-705 main CPU.

What is modelled (sources: stock firmware 705E 1.40 sequences + service manual, docs/DSP_FPGA_BOOT.md):
  ports     P / PSR / PM / PMSR / PMC / PIBC of the pins that face the FPGA and the DSPs (a shadow
            register file replayed write by write, so that every pin edge is seen in order)
  rails     everything below is dead until PWRS (P7_15) is an output and high
  RSPI4     + IC553 (IS25LP016D, content = the 2 MiB DSP image decoded from the user's .dat):
            RDID / READ only, any other opcode is recorded as a violation
  FPGA      Cyclone 10 LP in Passive Serial: nCONFIG / nSTATUS / CONF_DONE, DCLK = RSPI4 clock,
            DATA0 = flash output (or the bit-banged P4_3); it accepts exactly the bitstream stored
            in IC553 (LSB first), anything else pulls nSTATUS low like a real CRC error
  RSPI3     the FPGA command port: boot-select word 02xxxxxx, identity request E000000x,
            poll 80000000, read clock FFFFFFFF; HSK0 = reply waiting
  SHARC     SPI-slave boot listener behind boot select 1 with the HSK0 flow control and HSK1
  C5517     released by DRESDD with boot select 3; RSPI0 framed version request / answer
  DMAC ch1  only what the stock FPGA loader uses (RSPI4 receive -> dummy byte, SPDCR.TXDMY)

Behaviour that is an ASSUMPTION of the model (no hardware trace exists yet) is marked [A] in the
code; the stock firmware and the probes are run against the same assumptions, which is what makes
their traces comparable.

The model is harness-independent: `Board.attach_machine(m)` plugs it into emu/svcemu.Machine (the
service image + a probe), emu/dspfpga/stock.py drives it from the stock firmware's own functions.
"""
import os, struct, sys, zlib
HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE); ROOT = os.path.dirname(EMU)
sys.path.insert(0, os.path.join(ROOT, "tools"))

CPU_HZ = 384000000
P1_HZ = 64000000            # RSPI bit rate = P1 / (2 * (SPBR + 1) * 2^BRDV)
REV = bytes(int("{:08b}".format(i)[::-1], 2) for i in range(256))

PINS = {    # net: (port, bit)   SM p85
    "P1_2": (1, 2), "P1_3": (1, 3), "P1_4": (1, 4), "P1_5": (1, 5), "SCEN": (1, 7),
    "WI_PWS": (2, 0), "WI_NHIB": (2, 1), "RBT_CFG": (2, 2), "RBT_ST": (2, 3), "WI_NRESET": (2, 4), "RBT_BT": (2, 7), "DCR_PLAY": (2, 11),
    "DSP_CK": (2, 12), "DSP_STB": (2, 13), "DSP_SO": (2, 14), "DSP_SI": (2, 15),
    "DSPCK": (3, 0), "DSPCS": (3, 1), "DSPR": (3, 2), "DSPX": (3, 3), "DSP_REQ": (3, 8), "RXS": (3, 13), "VRXS": (3, 14), "URXS": (3, 15),
    "RBT_CK": (4, 0), "RBT_CS": (4, 1), "RBT_DO": (4, 2), "RBT_DI": (4, 3), "DRESDD": (4, 8), "SCTXS": (4, 9), "BTPWS": (4, 10), "BTRST": (4, 11), "ESTA": (4, 12),
    "TRAS": (5, 0),
    "MDAT": (6, 0), "MCK": (6, 1), "RFSTB": (6, 2), "PASTB": (6, 5),
    "PSVS": (7, 3), "DRESD": (7, 5), "HSK0": (7, 6), "HSK1": (7, 7), "UPWS": (7, 13), "DSP_PD": (7, 14), "PWRS": (7, 15),
    "RESL": (10, 6),
    "PSC": (11, 0),
}
WATCH = ("PWRS", "RBT_CFG", "DRESD", "DRESDD", "DSP_PD", "SCTXS", "PSVS", "RXS", "VRXS", "URXS", "RESL")
# what must be true at the instant PWRS goes high: the stock power-on port state of these pins = the
# shared idle set of main/probes/common/rails.c. Test `idle_set` runs the stock port set-up FUN_2011c458 and
# compares every entry, and compares the table compiled into the probes with this one.
AT_POWER_ON = dict(P1_2=1, P1_3=1, P1_4=1, P1_5=1,
                   WI_PWS=0, WI_NHIB=0, RBT_CFG=0, WI_NRESET=0, DCR_PLAY=0, DSP_CK=1, DSP_STB=1, DSP_SO=1,
                   DSPCK=0, DSPCS=1, DSPR=0, RXS=0, VRXS=0, URXS=0,
                   DRESDD=0, SCTXS=0, BTPWS=0, BTRST=0, ESTA=1,
                   TRAS=0, MDAT=0, MCK=0, RFSTB=0, PASTB=0, DRESD=0, DSP_PD=0, RESL=0, PSC=1)
# pins a probe may change, per port (anything else in a port register is a violation).
# PROBE_MASK: every pin of the FPGA / DSP / audio side (default policy, also used by emu/audiomodel);
# OWN_MASK: exactly the pins main/probes/fpga_cfg and main/probes/dsp_boot use (policy of emu/dspfpga/rig.py).
PROBE_MASK = {1: 0x00BC, 2: 0xFFFF, 3: 0xFDFF, 4: 0x3F8F, 5: 0x0001, 6: 0x0027, 7: 0xC0E8, 10: 0x0040, 11: 0x0001}
OWN_MASK = {1: 0x00BC, 2: 0xF89F, 3: 0xE10F, 4: 0x1F0F, 5: 0x0001, 6: 0x0027, 7: 0xC0E8, 10: 0x0040, 11: 0x0001}


BY_PORT = {}
for _n, (_p, _b) in PINS.items(): BY_PORT.setdefault(_p, []).append((_n, _b))


def dsp_image(dat=None):
    """the 2 MiB image the stock updater writes to IC553, decoded from the official .dat"""
    from icom_rza1_decode import autokey_decode, lzss_decompress
    dat = dat or os.path.join(ROOT, "inputs", "705E140.dat")
    raw = open(dat, "rb").read()
    f = lambda o: struct.unpack_from("<I", raw, o)[0]
    assert raw[:4] == b"D\0wU" and f(0x38) == 0x9C0000, "IC-705 container expected"
    p = 100 + f(0x38) + 16 + f(0x44) + f(0x4C) + 16
    n, size = f(0x54), f(0x58)
    cipher = raw[p:p + n]
    import hashlib
    assert hashlib.md5(cipher).digest() == raw[p + n:p + n + 16], "DSP part MD5"
    iv = ((cipher[0] ^ 255) - 0x4B) & 255
    stream = autokey_decode(cipher, 0x64, 0x19, iv)[0]
    img = lzss_decompress(stream, size)[0]
    assert len(img) == 0x200000
    return bytes(img)


def bitstream_of(img):
    """(offset in IC553, bytes as stored) of the FPGA bitstream without the 8-byte version tag"""
    r3 = img[0x180000:0x200000]
    used = len(r3.rstrip(b"\xff"))
    return 0x180008, r3[8:used]


class Ic553:
    ID = (0x9D, 0x60, 0x15)                     # ISSI IS25LP016D

    def __init__(self, board, image):
        self.b, self.img = board, bytes(image)
        self.sel = False
        self.cmds = []                          # (opcode, address, data bytes clocked out)

    def select(self):
        self.sel = True; self.n = 0; self.op = None; self.addr = 0; self.out = 0

    def deselect(self):
        if self.sel and self.op is not None: self.cmds.append((self.op, self.addr0 if self.op == 3 else None, self.out))
        self.sel = False

    def byte(self, mosi):
        """one byte while selected -> byte on SO (None = high impedance)"""
        n = self.n; self.n += 1
        if n == 0:
            self.op = mosi; self.addr0 = None
            if mosi not in (0x03, 0x9F, 0x05): self.b.violation("IC553: opcode %02x (only READ/RDID/RDSR are allowed)" % mosi)
            return None
        if self.op == 0x9F: self.out += 1; return self.ID[(n - 1) % 3]
        if self.op == 0x05: self.out += 1; return 0
        if self.op == 0x03:
            if n <= 3:
                self.addr = (self.addr << 8) | mosi
                if n == 3: self.addr0 = self.addr
                return None
            v = self.img[self.addr & 0x1FFFFF]; self.addr += 1; self.out += 1
            return v
        return None


class Fpga:
    def __init__(self, board, image):
        """image = what this FPGA accepts (the genuine IC553 content), independent of what the flash model holds"""
        self.b = board
        off, stored = bitstream_of(image)
        self.expected = bytes(REV[x] for x in stored).lstrip(b"\xff")   # .rbf order, preamble stripped
        self.power_off()

    def power_off(self):
        self.nconfig = 0; self.nstatus = 0; self.conf_done = 0; self.user = False
        self.pos = 0; self.synced = False; self.clocks = 0; self.post = 0; self.bits = []; self.error = False

    def set_nconfig(self, level):
        if not self.b.rails: return
        if not level:
            was = self.conf_done
            self.power_off()                    # reconfiguration: everything behind the FPGA loses its clock
            if was: self.b.ev("fpga", "reset by nCONFIG")
            self.b.sharc.reset(); self.b.dv.reset(); self.b.mux = 0
        else:
            self.nconfig = 1; self.nstatus = 1  # [A] nSTATUS released at once (real part: <= 230 us)
        self.b.ev("fpga", "nSTATUS=%d" % self.nstatus)

    def ps_byte(self, rbf):
        """one byte clocked into DATA0, already in .rbf bit order (first bit on the wire = bit 0)"""
        if not (self.b.rails and self.nconfig and self.nstatus): return
        if self.conf_done:
            self.post += 8
            if not self.user and self.post >= 2: self.user = True; self.b.ev("fpga", "user mode")
            return
        self.clocks += 1
        if not self.synced:
            if rbf == 0xFF: return
            self.synced = True
        if self.pos >= len(self.expected): return
        if rbf != self.expected[self.pos]:
            self.nstatus = 0; self.error = True
            self.b.ev("fpga", "ERROR at stream byte %d: got %02x, bitstream has %02x -> nSTATUS low" % (self.pos, rbf, self.expected[self.pos]))
            return
        self.pos += 1
        if self.pos == len(self.expected):
            self.conf_done = 1
            self.b.ev("fpga", "CONF_DONE after %d bytes" % self.clocks)

    def ps_bit(self, level):
        self.bits.append(level & 1)
        if len(self.bits) == 8:
            v = sum(b << i for i, b in enumerate(self.bits)); self.bits = []
            self.ps_byte(v)


class Sharc:
    """IF-DSP ADSP-21478 in SPI-slave boot behind the FPGA. [A]: needs `need` stream bytes, then
    pulls HSK1 low; HSK1 returns high after boot select 2; HSK0 low = do not clock (boot) / no
    reply waiting (run)."""
    PAUSE_EVERY = 0x3000                        # words; exercises the flow-control path of loader and probe
    # test scenarios (None = the default above):
    #   "twice": HSK0 reads low twice after EVERY word (a SHARC that never lets the loader count a word)
    #   "slow":  HSK0 stays low for `pause_s` seconds after every word
    scenario = None
    pause_s = 0.4

    def __init__(self, board, image, need=None):
        self.b, self.img = board, image
        used = len(image[0x40000:0x80000].rstrip(b"\xff"))
        self.need = need if need is not None else ((used - 8 + 3) & ~3)
        self.reset()

    def reset(self):
        self.state = "reset"; self.n = 0; self.crc = 0; self.pause = 0; self.replies = []; self.run_delay = 0; self.first_addr = None
        self.idq = []                           # class-F words queued (identity / 7E answers): out only with the next poll (08P)
        self.pause_until = 0.0; self.words_in = 0

    def release(self):
        if self.b.fpga.user and self.b.mux == 1: self.state = "boot"; self.b.ev("sharc", "reset released in boot select 1")
        else: self.state = "dead"; self.b.ev("sharc", "reset released WITHOUT boot select 1 / FPGA: no boot")

    def boot_byte(self, v, addr):
        if self.state != "boot": return
        if self.n == 0: self.first_addr = addr
        if self.n % 4 == 0 and (self.pause or self.b.now() < self.pause_until): self.b.violation("SHARC: boot word clocked while HSK0 is low (flow control ignored)")
        self.n += 1; self.crc = zlib.crc32(bytes([v]), self.crc)
        if self.n % 4 == 0:
            self.words_in += 1
            if self.scenario == "twice": self.pause = 2
            elif self.scenario == "slow": self.pause_until = self.b.now() + self.pause_s
            elif (self.n // 4) % self.PAUSE_EVERY == 0: self.pause = 3
        if self.n >= self.need:
            self.state = "loaded"; self.pause = 0
            self.b.ev("sharc", "boot stream accepted: %d bytes from %06x, crc32 %08x" % (self.n, self.first_addr, self.crc))

    def select_changed(self):
        if self.state == "loaded" and self.b.mux == 2: self.state = "starting"; self.run_delay = 2

    def hsk0(self):
        if self.state == "boot":
            if self.b.now() < self.pause_until: return 0
            if self.pause: self.pause -= 1; return 0
            return 1
        if self.state == "running": return 1 if self.replies else 0
        return 1                                # [A] pulled up while the DSP does not drive it

    def hsk1(self):
        if self.state == "loaded": return 0
        if self.state == "starting":
            if self.run_delay: self.run_delay -= 1; return 0
            self.state = "running"; self.b.ev("sharc", "running (HSK1 high)")
        return 1

    # 08P, as the DSP does it (dsp/src/board.inc f_id / f_req; ICOM's program the same, [I 1259fd, 125c85]): an identity request
    # (and our program's 7E query) only QUEUES its class-F answer, with no HSK0 of its own; the answer is the first word of the
    # reply block of the next poll 80000000. Before 08P the model raised HSK0 at once, which hid a CPU that never polled.
    def queue_id(self, v):
        if self.state == "running": self.idq = [v]           # (one LK_IDWORD: a newer answer replaces an older one)
    def poll(self):
        if self.state == "running" and self.idq: self.replies.append(self.idq.pop(0))
    def word(self, w):
        if self.state != "running": return
        if w >> 24 == 0xE0:                     # identity: record = bits 2..1, half = bit 0
            rec = (w >> 1) & 3
            self.queue_id({0: 0xF0333036, 1: 0xF0333030, 2: 0xF0333030}.get(rec, 0xF0000000))   # "3.06" / "3.00" / "3.00"


class Dv:
    """DV DSP C5517: [A] boots from IC553 by itself when its reset is released with boot select 3
    and DSP_PD low; answers the stock version request frame 03 00 xx FF on RSPI0."""
    def __init__(self, board): self.b = board; self.reset()

    def reset(self): self.state = "reset"; self.rx = bytearray(); self.tx = bytearray(); self.sel = False

    def release(self):
        ok = self.b.fpga.user and self.b.mux == 3 and self.b.pin_out("DSP_PD") == 0
        self.state = "run" if ok else "dead"
        self.b.ev("dv", "reset released " + ("in boot select 3: boots from IC553" if ok else "WITHOUT boot select 3 / DSP_PD low: no boot"))

    def select(self): self.sel = True; self.rx = bytearray()
    def deselect(self): self.sel = False

    def xfer(self, bits, v):
        out = 0xFF
        if self.state == "run":
            if self.tx: out = self.tx.pop(0)
            self.rx.append(v & 0xFF)
            if len(self.rx) >= 4 and self.rx[-4] == 0x03 and self.rx[-3] == 0x00 and self.rx[-1] == 0xFF:
                payload = bytearray(20); payload[8:12] = b"1.41"; payload[12:16] = b"1.11"
                self.tx = bytearray([0x16, 0x00]) + payload + b"\xff"
                self.b.ev("dv", "version request")
        return out

    def req(self): return 1 if self.tx else 0


class Rspi:
    def __init__(self, board, name, base, dev, port, pins, stb_bit, alt):
        self.b, self.name, self.base, self.dev, self.port, self.pins, self.stb, self.alt = board, name, base, dev, port, pins, stb_bit, alt
        self.r = {}; self.tx = []; self.rx = []; self.sel = False; self.cfg_seen = None

    def g(self, off): return self.r.get(off, 0)
    def frame_bits(self):
        spb = (self.g(0x10) >> 8) & 0xF
        return 32 if spb in (2, 3) else 16 if spb == 0xF else 8
    def access(self): return 4 if (self.g(0x0B) & 0x60) == 0x60 else 2 if (self.g(0x0B) & 0x60) == 0x40 else 1
    def enabled(self): return (self.g(0) & 0x48) == 0x48
    def bitrate(self): return P1_HZ / (2 * (self.g(0x0A) + 1) * (1 << ((self.g(0x10) >> 2) & 3)))

    def _mux_ok(self):
        b = self.b
        pmc = b.reg(0xFCFE3400 + 4 * self.port) & self.pins
        pfc = b.reg(0xFCFE3500 + 4 * self.port) & self.pins, b.reg(0xFCFE3600 + 4 * self.port) & self.pins, b.reg(0xFCFE3A00 + 4 * self.port) & self.pins
        want = tuple(self.pins if (self.alt - 1) >> i & 1 else 0 for i in range(3))
        return pmc == self.pins and pfc == want

    def _run(self):
        while self.enabled() and self.tx:
            v = self.tx.pop(0)
            bits = self.frame_bits()
            if not self.sel:
                if not self._mux_ok(): self.b.violation("%s enabled without its pin function (PMC/PFC of port %d)" % (self.name, self.port))
                cfg = (self.g(0x0A), self.g(0x10) & 0x0F8F, self.g(0x0B) & 0x60, self.g(0x02))
                if cfg != self.cfg_seen: self.cfg_seen = cfg; self.b.ev(self.name, "config SPBR=%d SPCMD0=%04x SPDCR=%02x SPPCR=%02x" % cfg)
                self.dev.select(); self.sel = True
            rx = self.dev.xfer(bits, v)
            self.b.advance(bits / self.bitrate())
            if len(self.rx) * (bits // 8) >= 32: self.b.violation("%s receive FIFO overrun" % self.name)
            else: self.rx.append(rx)
            if not self.g(0x10) & 0x80: self.dev.deselect(); self.sel = False   # no SSLKP: SSL negated per frame

    def dummy_frame(self):
        """SPDCR.TXDMY: the master clocks by itself while the receive FIFO has room"""
        if self.enabled() and (self.g(0x0B) & 0x80) and not self.tx and len(self.rx) < 8:
            self.tx.append((1 << self.frame_bits()) - 1); self._run(); return True
        return False

    def read(self, a, size):
        self.b.sync()
        off = a - self.base
        if self.b.reg(0xFCFE043C) & self.stb: self.b.violation("%s read while its module clock is stopped" % self.name); return 0
        if off == 4:
            if size != self.access(): self.b.violation("%s SPDR read size %d, SPDCR says %d" % (self.name, size, self.access()))
            return self.rx.pop(0) if self.rx else 0
        if off == 3: return (0x80 if self.rx else 0) | (0x60 if not self.tx else 0)
        if off == 0x22: return (min(len(self.tx), 8) << 8) | min(len(self.rx) * (self.frame_bits() // 8), 32)
        return self.g(off)

    def write(self, a, size, v):
        self.b.sync()
        off = a - self.base
        if self.b.reg(0xFCFE043C) & self.stb: self.b.violation("%s written while its module clock is stopped" % self.name); return
        if off == 4:
            if size != self.access(): self.b.violation("%s SPDR write size %d, SPDCR says %d" % (self.name, size, self.access()))
            if len(self.tx) * (self.frame_bits() // 8) >= 8: self.b.violation("%s transmit FIFO overrun" % self.name)
            self.tx.append(v); self._run(); return
        self.r[off] = v
        if off == 0:
            if not self.enabled():
                if self.sel: self.dev.deselect(); self.sel = False
            else: self._run()
        elif off == 0x20:
            if v & 0x80: self.tx = []
            if v & 0x40: self.rx = []


class RbtBus:
    """RSPI4 wires: RBT_CK = IC553 SCK + FPGA DCLK, RBT_CS = CE#, RBT_DO = SI, RBT_DI = SO + DATA0
    (+ the SHARC's boot input behind the FPGA)"""
    def __init__(self, board): self.b = board
    def select(self):
        self.mosi = bytearray(); self.count = 0; self.bits = 8
        if self.b.rails: self.b.flash.select()
    def deselect(self):
        fl = self.b.flash
        if fl.sel:
            fl.deselect()
            self.b.ev("rbt", "IC553 %s, %d data bytes, %d-bit frames" % (bytes(self.mosi[:4]).hex(), fl.out, self.bits))
    def xfer(self, bits, v):
        b = self.b; out = 0; self.bits = bits
        for i in range(bits // 8):
            m = (v >> (bits - 8 - 8 * i)) & 0xFF
            if len(self.mosi) < 4:
                self.mosi.append(m)
                if len(self.mosi) == 4 and b.flash.sel:
                    r = b.rspi4
                    b.ev("rbtcmd", "IC553 %s in %d-bit frames, SPBR=%d SPCMD0=%04x SPDCR=%02x SPPCR=%02x, nCONFIG=%d" % (bytes(self.mosi).hex(), bits, r.g(0x0A), r.g(0x10) & 0x0F8F, r.g(0x0B) & 0x60, r.g(0x02), b.fpga.nconfig))
            if not b.rails: so = 0x00           # pull-ups R583..R586 hang on the switched 3R3V
            else:
                addr = b.flash.addr if b.flash.sel else None
                so = b.flash.byte(m) if b.flash.sel else None
                data = so is not None
                if so is None: so = 0xFF
                b.fpga.ps_byte(REV[so])         # DATA0 sees SO, first bit on the wire = bit 7 of the stored byte
                if data and b.flash.op == 3 and b.fpga.user and b.mux == 1: b.sharc.boot_byte(so, addr)
            out = (out << 8) | so
        return out


class FpgaCmd:
    """RSPI3 wires into the configured FPGA: 32-bit words as four 8-bit frames"""
    def __init__(self, board): self.b = board; self.acc = []; self.cur = None
    def select(self): pass
    def deselect(self): pass
    def xfer(self, bits, v):
        b = self.b
        if not (b.rails and b.fpga.user): self.acc = []; return 0
        if not self.acc: self.cur = b.sharc.replies[0] if (b.sharc.state == "running" and b.sharc.replies) else 0
        out = (self.cur >> (24 - 8 * len(self.acc))) & 0xFF
        self.acc.append(v & 0xFF)
        if len(self.acc) == 4:
            w = int.from_bytes(bytes(self.acc), "big"); self.acc = []
            b.words.append(w)
            if w >> 24 == 0x02:
                b.mux = (w >> 4) & 3
                b.ev("rspi3", "boot select word %08x -> select %d flag %d" % (w, b.mux, (w >> 7) & 1))
                b.sharc.select_changed()
            elif w == 0xFFFFFFFF:
                if b.sharc.state == "running" and b.sharc.replies: b.ev("rspi3", "read FFFFFFFF -> %08x" % b.sharc.replies.pop(0))
            elif w == 0x80000000: b.sharc.poll()           # (08P: a queued identity answer goes out now)
            elif w >> 24 == 0xE0: b.ev("rspi3", "identity request %08x" % w); b.sharc.word(w)
            else: b.ev("rspi3", "word %08x" % w); b.other_words.append(w)
        return out


class Board:
    def __init__(self, image=None, sharc_need=None, fpga_ref=None):
        self.image = image if image is not None else dsp_image()
        self.trace = []; self.violations = []; self.words = []; self.other_words = []
        self.sh = {}                            # shadow port registers
        self.rails = False; self.mux = 0
        self.time = 0.0
        self.flash = Ic553(self, self.image)
        self.fpga = Fpga(self, fpga_ref if fpga_ref is not None else self.image)
        self.sharc = Sharc(self, self.image, sharc_need)
        self.dv = Dv(self)
        self.rspi4 = Rspi(self, "rspi4", 0xE800E800, RbtBus(self), 4, 0x000F, 0x08, 7)
        self.rspi3 = Rspi(self, "rspi3", 0xE800E000, FpgaCmd(self), 3, 0x000F, 0x10, 8)
        self.rspi0 = Rspi(self, "rspi0", 0xE800C800, self.dv, 2, 0xF000, 0x80, 2)
        self.sh[0xFCFE043C] = 0xFF
        self.sync = lambda: None
        self.advance = self._advance
        self.policy = None                      # set to PROBE_MASK to police port writes (probe runs)
        self.pc = lambda: 0
        self.max_rails_s = 0.0; self._rails_t0 = None
        self.sctxs_ext = 0                      # level on the SCTXS wire when the CPU does not win (0: R939 pull-down)
        self.sctxs_stuck = False                # test: the wire stays high although the CPU drives it low
        self.rails_log = []                     # (time on, time off)
        self.now = lambda: self.time

    def _advance(self, s): self.time += s
    def ev(self, kind, text): self.trace.append((kind, text))
    def violation(self, msg): self.violations.append("%s [pc=%08x]" % (msg, self.pc()))

    # ---- shadow port registers
    def reg(self, a):
        if a in self.sh: return self.sh[a]
        return 0xFFFF if 0xFCFE3300 <= a < 0xFCFE3400 else 0

    def pin_out(self, name):
        """level a port output drives, None = the pin is an input or belongs to a peripheral"""
        port, bit = PINS[name]
        if self.reg(0xFCFE3300 + 4 * port) >> bit & 1 or self.reg(0xFCFE3400 + 4 * port) >> bit & 1: return None
        return self.reg(0xFCFE3000 + 4 * port) >> bit & 1

    def port_write(self, a, size, v):
        port = (a & 0xFF) // 4
        kind = a & 0xFFFFFF00
        if kind == 0xFCFE3100 and size == 4:                    # PSRn
            m = (v >> 16) & 0xFFFF; a = 0xFCFE3000 + 4 * port
            v = (self.reg(a) & ~m) | (v & m)
        elif kind in (0xFCFE3800, 0xFCFE3900) and size == 4:    # PMSRn / PMCSRn
            m = (v >> 16) & 0xFFFF; a = (0xFCFE3300 if kind == 0xFCFE3800 else 0xFCFE3400) + 4 * port
            v = (self.reg(a) & ~m) | (v & m)
        kind = a & 0xFFFFFF00
        chg = (self.reg(a) ^ v) & 0xFFFF
        if kind in (0xFCFE3000, 0xFCFE3300, 0xFCFE3400, 0xFCFE3500, 0xFCFE3600, 0xFCFE3A00, 0xFCFE7000, 0xFCFE7100, 0xFCFE7200):
            if chg: self._police(port, chg, a)
        if kind not in (0xFCFE3000, 0xFCFE3300, 0xFCFE3400) or not chg:
            self.sh[a] = v; return
        hit = [n for n, bit in BY_PORT.get(port, ()) if chg >> bit & 1]         # pins whose level / direction may change
        before = [self.pin_out(n) for n in hit]
        self.sh[a] = v
        for n, old in zip(hit, before):
            now = self.pin_out(n)
            if now != old: self._edge(n, old, now)
        if self.rails and ("SCTXS" in hit or "PWRS" in hit) and self.pin_out("SCTXS") != 0:
            self.violation("SCTXS (TX request to the sub-CPU) is not driven low while PWRS is on")

    def _police(self, port, changed, a):
        if self.policy is None: return
        bad = changed & ~self.policy.get(port, 0)
        if bad: self.violation("port write outside the probe's pins: [%08x] bits %04x of port %d" % (a, bad, port))

    def _edge(self, n, old, new):
        if n in WATCH: self.ev("pin", "%s %s" % (n, "z" if new is None else new))
        if n == "PWRS":
            on = new == 1
            if on and not self.rails:
                bad = {k: self.pin_out(k) for k, want in AT_POWER_ON.items() if self.pin_out(k) != want}
                if bad and self.policy is not None: self.violation("PWRS switched on with pins not at their stock power-on level: %r" % bad)
                self.rails = True; self._rails_t0 = self.now()
                self.fpga.power_off(); self.sharc.reset(); self.dv.reset(); self.mux = 0
            elif not on and self.rails:
                self.rails = False
                self.max_rails_s = max(self.max_rails_s, self.now() - self._rails_t0)
                self.rails_log.append((self._rails_t0, self.now()))
                self.fpga.power_off(); self.sharc.reset(); self.dv.reset(); self.mux = 0
        elif n == "RBT_CFG": self.fpga.set_nconfig(1 if new == 1 else 0)
        elif n == "DRESD" and self.rails:
            if new == 1: self.sharc.release()
            else: self.sharc.reset()
        elif n == "DRESDD" and self.rails:
            if new == 0: self.dv.reset()
            elif self.dv.state == "reset": self.dv.release()     # input (pull-up) or driven high
        elif n == "RBT_CK" and new == 1 and old == 0:           # bit-banged DCLK rising edge
            d = self.pin_out("RBT_DI")
            if d is not None and self.pin_out("RBT_CS") != 1 and self.rails:
                self.violation("DATA0 driven by the CPU while IC553 is not held deselected (RBT_CS high)")
            if self.rails: self.fpga.ps_bit(1 if d is None else d)

    # ---- what the CPU reads on its inputs
    def ext(self, name):
        if not self.rails: return 0                             # (SCTXS: R939 is a pull-DOWN, SM p86)
        f = self.fpga
        if name == "RBT_ST": return f.nstatus
        if name == "RBT_BT": return f.conf_done
        if name == "SCEN": return 0 if f.user else 1            # [A] weak pull-up until the design drives it low
        if name == "HSK0": return self.sharc.hsk0()
        if name == "HSK1": return self.sharc.hsk1()
        if name == "DSP_REQ": return self.dv.req()
        if name in ("RBT_DI", "RBT_DO", "RBT_CK", "RBT_CS", "DRESDD"): return 1   # pull-ups on the switched 3R3V
        if name in ("P1_2", "P1_3", "P1_4", "P1_5", "PSC"): return 1               # [A] pulled up
        if name == "SCTXS": return self.sctxs_ext                                  # R939 pull-down (tests: a line stuck high)
        return 0

    def ppr(self, port, base):
        self.sync()
        v = base
        pibc = self.reg(0xFCFE7000 + 4 * port)
        for n, (p, bit) in PINS.items():
            if p != port: continue
            o = self.pin_out(n)
            if o is None:
                is_in = self.reg(0xFCFE3300 + 4 * port) >> bit & 1 and not self.reg(0xFCFE3400 + 4 * port) >> bit & 1
                lvl = self.ext(n) if (pibc >> bit & 1 or not is_in) else 0     # no input buffer = reads 0
            elif self.reg(0xFCFE7100 + 4 * port) >> bit & 1:                   # PBDC: bidirectional mode = PPR shows the wire
                lvl = 1 if (n == "SCTXS" and self.sctxs_stuck) else o
            else: lvl = o                                                      # plain output: PPR shows the latch
            v = (v & ~(1 << bit)) | (lvl << bit)
        return v

    # ---- svcemu.Machine glue (service image + probe)
    def attach_machine(self, m, police=True, policy=None):
        self.m = m
        if police: self.policy = policy or PROBE_MASK
        from unicorn.arm_const import UC_ARM_REG_PC
        self.pc = lambda: m.uc.reg_read(UC_ARM_REG_PC)
        self.now = m.t
        def adv(s): m.cycles += int(s * CPU_HZ)
        self.advance = adv
        for a, v in m.io.items():
            if 0xFCFE3000 <= a < 0xFCFE7400: self.sh[a] = v
        m.io[0xFCFE043C] = 0xFF
        self._idx = len(m.io_writes)
        self._from_probe = set()                # indices in m.io_writes of writes made by probe code
        pol = self.policy
        def sync():
            w = m.io_writes
            while self._idx < len(w):
                ph, a, size, v = w[self._idx]
                self.policy = pol if self._idx in self._from_probe else None   # the service image's own writes are its business
                self._idx += 1
                if 0xFCFE3000 <= a < 0xFCFE7400 or a == 0xFCFE043C: self.port_write(a, size, v)
            self.policy = pol
        self.sync = sync
        for r in (self.rspi0, self.rspi3, self.rspi4): m.add_mmio(r.base, 0x100, r.read, r.write)
        prev = getattr(m, "ppr_hook", None)
        def hook(n, base):
            if prev: base = prev(n, base)
            return self.ppr(n, base) if n in PROBE_MASK else base
        m.ppr_hook = hook
        # the service image's own allow-list knows nothing about probes: port registers a probe may
        # touch are let through here and policed by the model itself (PROBE_MASK, per pin)
        orig = m._io_write
        own = set()
        for p in PROBE_MASK:
            for k in (0xFCFE3000, 0xFCFE3100, 0xFCFE3300, 0xFCFE3400, 0xFCFE3500, 0xFCFE3600, 0xFCFE3A00, 0xFCFE7000, 0xFCFE7100, 0xFCFE7200): own.add(k + 4 * p)
        own.add(0xFCFE043C)
        self.wdt = dict(run=False, fed=0.0, gap=0.0, cnt=0, reset_at=None)
        # while PWRS is on a probe must not call the SD log of the service image (it can block with the watchdog stopped)
        from unicorn import UC_HOOK_CODE
        from unicorn.arm_const import UC_ARM_REG_LR
        self.sd_calls = 0
        lp = getattr(m, "syms", {}).get("log_printf")
        if lp:
            def on_log(uc, addr, size, ud):
                if 0x20100000 <= uc.reg_read(UC_ARM_REG_LR) < 0x20800000:
                    self.sd_calls += 1
                    self.sync()
                    if self.rails: self.violation("SVC log_printf (SD card) called by the probe while PWRS is on")
            m.uc.hook_add(UC_HOOK_CODE, on_log, begin=lp, end=lp)
        def io_write(a, size, v):
            if a in (0xFCFE0000, 0xFCFE0002, 0xFCFE0004) and self.probe_running():
                return self._wdt(a, v)                              # a probe's watchdog use (counted, not a reset)
            if self.probe_running(): self._from_probe.add(len(m.io_writes))
            if a in own and self.probe_running():
                ph = m.phase; m.phase = "probe"
                try: orig(a, size, v)
                finally: m.phase = ph
                self.sync()
                return
            orig(a, size, v)
        m._io_write = io_write
        return self

    def probe_running(self):
        return 0x20100000 <= self.pc() < 0x20800000 or getattr(self, "in_probe", False)

    def _wdt(self, a, v):
        w = self.wdt; t = self.now()
        if w["run"]: w["gap"] = max(w["gap"], t - w["fed"])
        if w["run"] and t - w["fed"] > 0.1258: self.violation("watchdog: %.0f ms without a feed (limit 125.8 ms) - the CPU would have been reset" % ((t - w["fed"]) * 1000))
        if a == 0xFCFE0000:
            run = (v & 0xFF00) == 0xA500 and bool(v & 0x20)
            self.sync()
            if w["run"] and not run and self.rails: self.violation("watchdog STOPPED while PWRS is on")
            w["run"] = run; w["fed"] = t
        elif a == 0xFCFE0002: w["fed"] = t; w["cnt"] += 1

    def wdt_check(self):
        """time-based: True once the running watchdog was not fed for a whole period (131.07 ms at P0/16384).
        The chip then resets: every port pin becomes an input - replayed here, so the rails drop in the model."""
        w = self.wdt
        if w["reset_at"] is not None: return True
        if not w["run"] or self.now() - w["fed"] < 256 * 16384 / 32e6: return False
        w["reset_at"] = self.now(); w["run"] = False
        self.sync()
        pol, self.policy = self.policy, None
        nv = len(self.violations)
        for port in [7] + sorted(PROBE_MASK):                   # (all pins at the same instant; PWRS first in this replay)
            self.port_write(0xFCFE3400 + 4 * port, 2, 0); self.port_write(0xFCFE3300 + 4 * port, 2, 0xFFFF)
        del self.violations[nv:]
        self.policy = pol
        self.ev("wdt", "watchdog reset: all pins inputs")
        return True
