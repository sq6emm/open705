#!/usr/bin/env python3
"""Command-link fuzz of the IF-DSP programs and the primary-SPI peripheral-state check (check.sh step 7 and the fuzz_* steps).

    fuzzcheck.py --group GROUP [--run RUNNER] [--secs S] [-v]            (run in rza1h-dev, see check.sh)

The images are taken from the rx/ directory next to RUNNER (the same build: check.sh with its own OUT).

Groups
  spi       primary SPI after board_init, every variant: SPICTL and SPIDMAC written exactly once, with 0; SPIFLG / TXSPI /
            SPIBAUD untouched; SPISTAT / RXSPI / SPIBAUD-shadow never written; the SPI DMA parameter registers IISPI / IMSPI /
            CSPI / CPSPI never written [D hwr.txt register list: SPICTL 0x1000, SPIFLG 0x1001, TXSPI 0x1003, SPIBAUD 0x1005,
            IISPI 0x1080, IMSPI 0x1081, CSPI 0x1082, CPSPI 0x1083, SPIDMAC 0x1084]. The boot phase is separate: --rom-boot
            runs the ROM model and our boot kernel (the SPI is a SLAVE there, it receives the stream by DMA: IISPI / IMSPI /
            CSPI written per loader block, SPIDMAC enabled per block, last write 0, SPICTL / SPIFLG / TXSPI / SPIBAUD / CPSPI
            never written). Negative self-tests: tiny programs that write SPIDMAC = 1, IISPI, SPICTL = 1 must fail the same rule,
            a clean one must pass.
  rx        variant dsp_rx: 8 seeds (wire / fast / overrun bursts, see BURSTS), SECS simulated seconds each (the run is about twice
            as long as asked: reads, polls and waits add), in parallel processes
  trx       dsp_trx, shorter;  conv  dsp_conv;  trxconv  dsp_trxconv
  trx_overrun  dsp_trx with bursts of 100 / 40 cycles between frames (40 / 100 times the wire rate), seeds 201..203, then the
            directed runs (g_overrun_tx): transmit at full drive (|z| 0.6993), ONE burst of 300 recalc words (50 / 58 / 22 / 40)
            at 4000 / 1500 / 600 / 100 / 40 cycles: no SPORT underflow between the marks around the burst, no two equal
            consecutive DFX_TXIF words, |z| within the limit; at 4000 (the wire) every frame counted by the link, also for a
            burst of words 00 with the restart bit 9 (about 4000 cycles each). It used to fail criterion d (DFX_TXIF words
            repeated: |z| = 0.99 > 0.7): link_poll took every frame of the ring in one frame interrupt (30..57 frames, up to
            34000 cycles), the next samples came frames late, SPORT2 A repeated its last word. Fixed 2026-12-08: link_poll is
            bounded per call (src/board.inc: 2 frames always, more within 2500 cycles); faster than the wire the ring may
            now be lapped (frames lost, not at wire rate)
  neg       negative self-tests of the four pass criteria (small deliberately bad programs / injected faults)

The fuzz (rx / trx / conv / trxconv). One run of sharc_run_iq per seed: the runner's CPU-link model is replaced by a script
(--fuzz FILE, op list in src/fz_hook.h): the start-up words of firmware-main, then random and malformed traffic for the
simulated time asked for, then a quiet gap and the proofs of life (status poll, identity queries 0 1 2 4). Traffic (all
generated from the seed, reproducible: `fuzzcheck.py --gen VARIANT SEED SECS > script`):
  uniform random 32-bit words (as normal / forced / while-HSK0-high frames); every opcode 00..FF with payloads 0, FFFFFF, a
  single bit and random; the field maxima of ICOM_FINDINGS.md (word 24 depth 10..15, word 25 magnitude 1020..1023 and the
  sign / width bits, word 21 W 0 / 1 / 10 / 11 / 39 / 40 / 62 / 63 with extreme C and both flags, word 22 mode codes 00..FF
  in both bytes, word 23 index 13..15, word 44 with a click byte, our 7E with every sub-function 00..FF and every mode /
  stream byte of 7E 01, 7E 02, 7E 03); bursts of 130..400 frames without a gap (spacing 4000 cycles = one 32-bit frame at
  the 2 Mbit/s of dsplink.c, and 1500 / 600 cycles = faster than the wire can go, to overrun the 64-word DMA ring); words
  sent while HSK0 is high; read frames FFFFFFFF with no request and 80000000 polls in bursts; identity queries with record
  numbers 3..FFFFFF; word 02 with all 256 low bytes (every boot-select field, bits 5..4) interleaved with random words;
  malformed lengths: frames of 1, 2, 3, 5, 6, 7, 8, 9, 12, 16, 33, 64 bytes (the runner feeds the SPI slave model byte by byte
  with its chip-select framing, so a frame need not be 32 bits).
Pass criteria, each from runner evidence:
  a  no hang: the final status poll and the identity queries 0 1 2 4 are answered (and the identity words equal those of the
     start-up phase); the link kept counting frames; the speaker stream never stopped (word count against simulated time,
     longest gap between two words) and, because the SPORT model clocks words out of an empty buffer, no SPORT underflow
     after the quiet gap at the end (the program still refills every transmit buffer);
  b  no out-of-range write: every core data-memory write (hook in the core copy, build.sh) lies in the ranges the program owns
     (block 1 0xB2000..0xB7FFF, C data / stack 0xC1000..0xC2FFF), none in the code range; the IOP registers written are
     those of a quiet run of the same program; no stack overflow flag (STKY PCFL / SSOV / LSOV); the deepest PC / loop stack
     seen is reported (sampled at every write and every frame);
  c  pins: FLAG8 never driven low, DPI_P01..P04 never driven (dsp_rx / dsp_trx: SRU2 written only by board_init's two zero
     writes), primary SPI as in group spi, TXFS never high in dsp_rx and the static flags of dsp_rx never change; dsp_conv /
     dsp_trxconv: the pin waveform rules of pincheck.py group conv (all writes inside src/conv.inc, FLAG8 high at every
     edge, ...);
  d  outputs bounded: speaker words |x| <= 0.95 x full scale (the program's CLIP), no word at the rails in any stream, DFX_TXIF
     idle in dsp_rx (no word at all), |z| <= 0.7 in dsp_trx (txcheck.py alc).
Exit 1 when a check fails."""
import argparse
import atexit
import os
import random
import re
import shutil
import subprocess
import sys
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
TREE = os.path.dirname(HERE)
OUT = os.path.join(os.path.dirname(TREE), "out", "ifdsp")
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, "sharc"))
import pincheck  # noqa: E402  (Wave: the converter waveform rules)
import sasm  # noqa: E402

RUNNER = os.path.join(OUT, "sharc_run_iq")
RX = os.path.join(OUT, "rx")
CPS = 245.76e6                                     # core cycles per second
FRAME = 5120                                       # core cycles per 48 kHz frame
SPK_BOUND = int(0.9615 * 0.99 * 2 ** 31) + 256     # the speaker mixer's limiter 0.9615 (0.7026 in route 1) x 0.99, FIX BY 31 (src/dsp_rx.asm, ICOM's 129067 / 125973)
TX_BOUND = 0.70795 * 0.99 * (1 + 1e-5)             # full drive of DFX_TXIF: ICOM's 0.70795 [I 12e53c] x 0.99 [I 125973] = 0.70087 (txcheck.py FULL; was 0.7)
STKY_BAD = (1 << 21) | (1 << 23) | (1 << 25)       # PCFL, SSOV, LSOV (sharc_core.h)
RANGES = "b2000:ba000,c0000:c1000,c1000:c3000,e0000:e3000"    # (22C) + the FFT imaginary parts in block 2 (0xC0000..0xC0BFF); (22) + the wide scope ring / buffer / powers in block 3                 # (21) + 0xB8000..0xB9FFF: the panorama (src/scope.inc)
RANGES_OLD = "b2000:b8000,c1000:c3000"                 # data the program owns (src/dsp_rx.asm head): block 1 areas, C data / stack
COUNT = {"pass": 0, "fail": 0}
VERBOSE = False
TMP = []


def check(ok, name, detail):
    COUNT["pass" if ok else "fail"] += 1
    print("%s %s: %s" % ("PASS" if ok else "FAIL", name, detail))
    sys.stdout.flush()
    return ok


def tmpdir():
    d = tempfile.mkdtemp(prefix="fuzz_")
    TMP.append(d)
    return d


atexit.register(lambda: [shutil.rmtree(d, True) for d in TMP])


def pmap(fn, items, workers=12):
    with ThreadPoolExecutor(max_workers=workers) as ex:
        return list(ex.map(fn, items))


def image(var):
    return os.path.join(RX, "%s_ic553.bin" % var)


_SYM = {}


def symbols(var):
    """the assembler's symbol table (lower-case names) and the loader blocks of a variant's top file"""
    if var not in _SYM:
        top = os.path.join(RX, "top_%s.asm" % var)
        s = sasm.Asm().run(open(top).read(), os.path.dirname(top)).sym
        r = subprocess.run([sys.executable, "-I", "-B", os.path.join(HERE, "sharc", "mkldr.py"), top, "--kernel",
                            os.path.join(TREE, "src", "boot_kernel.asm"), "-o", os.devnull, "-v"], capture_output=True, text=True)
        l48 = [(int(m.group(2), 16), int(m.group(1))) for m in re.finditer(r"block INIT_L48 count (\d+) at (0x[0-9a-f]+)", r.stdout)]
        _SYM[var] = (s, l48)
    return _SYM[var]


def code_end(var):
    s, l48 = symbols(var)
    return max([a + n for a, n in l48] + [0x8C100])


# ---------------------------------------------------------------------------------------------
# primary SPI: the rules of check.sh step 7, with the DMA registers
# ---------------------------------------------------------------------------------------------
def iop_report(lines):
    """IOP access report -> {addr: (reads, writes, last)}"""
    r = {}
    for ln in lines:
        m = re.match(r"\s+([0-9a-f]{5}) r(\d+)\s+w(\d+)\s+= ([0-9a-f]{8})$", ln)
        if m:
            r[int(m.group(1), 16)] = (int(m.group(2)), int(m.group(3)), int(m.group(4), 16))
    return r


SPI_NAMES = {0x1000: "SPICTL", 0x1001: "SPIFLG", 0x1002: "SPISTAT", 0x1003: "TXSPI", 0x1004: "RXSPI", 0x1005: "SPIBAUD",
             0x1006: "RXSPI_SHADOW", 0x1080: "IISPI", 0x1081: "IMSPI", 0x1082: "CSPI", 0x1083: "CPSPI", 0x1084: "SPIDMAC"}


def spi_problems(r):
    """program phase (the runner without --rom-boot loads the image directly: only the program's own accesses are in the report)"""
    bad = []
    for a, want in ((0x1000, "once with 0"), (0x1084, "once with 0")):
        x = r.get(a)
        if x is None or x[1] != 1 or x[2] != 0:
            bad.append("%s %s (want written %s)" % (SPI_NAMES[a], "not written" if x is None else "w%d last %08x" % (x[1], x[2]), want))
    for a in (0x1001, 0x1003, 0x1005):
        if a in r:
            bad.append("%s touched (r%d w%d)" % (SPI_NAMES[a], r[a][0], r[a][1]))
    for a in (0x1002, 0x1004, 0x1006, 0x1080, 0x1081, 0x1082, 0x1083):
        if a in r and r[a][1]:
            bad.append("%s written %d times (last %08x)" % (SPI_NAMES[a], r[a][1], r[a][2]))
    return bad


def kernel_problems(r):
    bad = []
    for a in (0x1000, 0x1001, 0x1003, 0x1005, 0x1083):
        if a in r and r[a][1]:
            bad.append("%s written %d times" % (SPI_NAMES[a], r[a][1]))
    x = r.get(0x1084)
    if x is None or x[2] != 0:
        bad.append("SPIDMAC last value %s (want 0)" % ("-" if x is None else "%08x" % x[2]))
    return bad


BAD_ASM = """.equ SPICTL, 0x1000
.equ SPIDMAC, 0x1084
.equ IISPI, 0x1080
.org 0x8C100
start:
    R13 = 0
    DM(SPIDMAC) = R13
    DM(SPICTL) = R13
%s
    BIT CLR MODE1 0x1000
    IDLE
"""
BAD_PROGS = [("clean control (both zero writes only)", "", True),
             ("SPIDMAC = 1 after the zero write", "    R0 = 1\n    DM(SPIDMAC) = R0", False),
             ("SPIDMAC = 0 written a second time", "    DM(SPIDMAC) = R13", False),
             ("IISPI written (a DMA parameter)", "    R0 = 0xB2000\n    DM(IISPI) = R0", False),
             ("SPICTL = 1 (master enable)", "    R0 = 1\n    DM(SPICTL) = R0", False)]


def run_prog(asm_text, extra=()):
    d = tmpdir()
    fn = os.path.join(d, "t.bin")
    open(fn, "wb").write(sasm.Asm().run(asm_text).binary())
    r = subprocess.run([RUNNER, "--prog", fn, "-n", "2000000", "-q"] + list(extra), capture_output=True, text=True)
    return iop_report(r.stdout.splitlines())


def g_spi(a):
    variants = ["dsp_rx", "dsp_trx", "dsp_conv", "dsp_trxconv"]
    for v in ("dsp_rx_c", "dsp_rx_c0"):
        if os.path.exists(image(v)):
            variants.append(v)

    def one(v):
        r = subprocess.run([RUNNER, "--image", image(v), "--cpu", "--tone", "1000:-40", "-n", "120000000", "-q"],
                           capture_output=True, text=True)
        return v, iop_report(r.stdout.splitlines())
    for v, rep in pmap(one, variants):
        bad = spi_problems(rep)
        w = {a: rep.get(a, (0, 0, 0))[1] for a in SPI_NAMES}
        check(not bad, "spi_dma", "%s: SPICTL / SPIDMAC written once, with 0; SPIFLG / TXSPI / SPIBAUD untouched; IISPI / IMSPI / CSPI / CPSPI "
              "never written (writes: SPICTL %d, SPIDMAC %d, IISPI %d, IMSPI %d, CSPI %d, CPSPI %d)%s" %
              (v, w[0x1000], w[0x1084], w[0x1080], w[0x1081], w[0x1082], w[0x1083], "; " + "; ".join(bad) if bad else ""))
    # the boot phase (ROM model + our kernel) is a different run mode: it never reaches the program
    for v in ("dsp_rx", "dsp_trx", "dsp_conv", "dsp_trxconv"):
        r = subprocess.run([RUNNER, "--image", image(v), "--rom-boot", "--stop-pc", "0x8C100", "-n", "50000000", "-q"],
                           capture_output=True, text=True)
        rep = iop_report(r.stdout.splitlines())
        bad = kernel_problems(rep)
        g = lambda ad: rep.get(ad, (0, 0, 0))[1]
        check(not bad and g(0x1080) > 0 and g(0x1084) > 1, "spi_dma", "%s boot phase (--rom-boot to 0x8C100: ROM model + kernel, the SPI is a slave "
              "receiving the stream by DMA): IISPI / IMSPI / CSPI written %d / %d / %d times (one DMA per loader block), SPIDMAC %d times, "
              "last value 0; SPICTL / SPIFLG / TXSPI / SPIBAUD / CPSPI never written%s" %
              (v, g(0x1080), g(0x1081), g(0x1082), g(0x1084), "; " + "; ".join(bad) if bad else ""))
    # negative self-tests: the rule must fail on the bad programs (a silently broken parser would pass them all)
    for name, body, good in BAD_PROGS:
        rep = run_prog(BAD_ASM % body)
        bad = spi_problems(rep)
        check((not bad) == good, "spi_dma", "self-test: %s -> %s (%s)" % (name, "rule passes" if not bad else "rule fails",
                                                                         "expected pass" if good else "expected FAIL: " + (bad[0] if bad else "NOT DETECTED")))


# ---------------------------------------------------------------------------------------------
# script generator
# ---------------------------------------------------------------------------------------------
STARTUP_A = [0x01000200, 0x020000a0, 0x11000000, 0x13000000, 0x20000000, 0x22000000, 0x2300ff00, 0x24000000, 0x25000000, 0x27000000,
             0x4007bdef, 0x41000000, 0x42000000, 0x43000000, 0x44000000, 0x45000000, 0x46000000, 0x50000000, 0x51000000,
             0x52000000, 0x57000000, 0x58000000, 0x59000000, 0x61000000, 0x62000000, 0x71000000]
STARTUP_IDS = [2, 3, 0, 1, 4, 5]
STARTUP_B = [0x12000000, 0x30000500, 0x3100cb33, 0x020001a0, 0x01000201, 0x01001201, 0x00400306, 0x020001a4, 0x130226c8,
             0x2082986c, 0x22000013, 0x2300ff07, 0x24078080, 0x27003700, 0x4201c222, 0x43003c00, 0x44640000, 0x45800000,
             0x50808033, 0x51808064, 0x52808033, 0x572b2b00, 0x30000502, 0x01841651, 0x01841650, 0x44000000, 0x01841e50,
             0x01845e50, 0x12000000, 0x30000000, 0x31000000]   # fw 1.40: the runner's list (tools/sharc/sharc_run.c, --cpu)
FINAL_IDS = [0, 1, 2, 4]
# bursts (spacing in core cycles, frames): one 32-bit frame takes 16 us = 3932 cycles on the 2 Mbit/s wire of dsplink.c, so
#   wire     bursts at 4000 cycles: what the real master can send, back to back (130..400 frames, longer than the 64-word ring);
#   fast     also 1500 and 600 cycles: 2.6 / 6.6 times faster than the wire can go;
#   overrun  also 100 and 40 cycles: the DMA ring can be lapped between two link_poll calls (it is polled once per frame, 5120 cycles)
BURSTS = {"wire": ((4000, 300), (4000, 130), (4000, 400)),
          "fast": ((4000, 300), (4000, 130), (1500, 200), (600, 250), (4000, 400)),
          "overrun": ((4000, 300), (4000, 130), (1500, 200), (600, 250), (100, 300), (40, 200), (4000, 400))}


class Gen:
    def __init__(self, seed, flavor="wire"):
        self.r = random.Random(seed)
        self.ops = []
        self.cyc = 0.0
        self.spacing = 12000
        self.flavor = flavor

    def op(self, text, cost=None):
        self.ops.append(text)
        self.cyc += self.spacing if cost is None else cost

    def word(self, w, kind=None):
        """one word as a normal command (HSK0 low), mostly; forced or while HSK0 is high now and then"""
        if kind is None:
            x = self.r.random()
            kind = "c" if x < 0.75 else "f" if x < 0.92 else "h"
        self.op("%s %08x" % (kind, w & 0xFFFFFFFF), 12000 * (1.3 if kind == "c" else 1))

    def gap(self, cyc):
        self.op("g %d" % cyc, cyc)

    def rw(self):
        return self.r.getrandbits(32)

    # ---- segments -------------------------------------------------------------------------------
    def seg_random(self, n=3000):
        for _ in range(n):
            self.word(self.rw())

    def seg_opcodes(self):
        r = self.r
        ops = list(range(256))
        r.shuffle(ops)
        for op in ops:
            pay = [0, 0xFFFFFF, 1 << r.randrange(24), r.getrandbits(24), r.getrandbits(24), 0x800000, 0x7FFFFF]
            for p in pay:
                self.word(op << 24 | p)

    def seg_fields(self):
        r = self.r
        w = self.word
        for d in range(16):                                              # word 24: depth d 10..15 are out of ICOM's table
            for ww, ll in ((0, 0), (0xFF, 0xFF), (r.getrandbits(8), r.getrandbits(8)), (0x80, 0x80)):
                w(0x24000000 | r.getrandbits(4) << 20 | d << 16 | ww << 8 | ll)
        for sign in (0, 1):                                              # word 25: magnitude 10 bits (> 1020 clamps), width class
            for wc in range(4):
                for m in (0, 1, 1019, 1020, 1021, 1022, 1023, 512, r.getrandbits(10)):
                    w(0x25000000 | sign << 23 | wc << 16 | r.getrandbits(6) << 10 | m)
        for W in (0, 1, 10, 11, 39, 40, 62, 63):                         # word 21: W bits 5..0, C signed 13 bits at 23..11
            for C in (0, 1, -1, 4095, -4096, 230, 231, 350, 351, r.randrange(-4096, 4096)):
                for fl in (0, 1, 2, 3):
                    w(0x21000000 | (C & 0x1FFF) << 11 | fl << 9 | W)
        for code in range(256):                                          # word 22: RX byte 15..8, TX byte 23..16, low byte
            w(0x22000000 | code << 16 | code << 8 | r.choice((0x13, 0x19, 0x00, 0xFF, r.getrandbits(8))))
            w(0x22000000 | r.getrandbits(8) << 16 | code << 8 | r.getrandbits(8))
        for idx in range(16):                                            # word 23: index 3..0 (13..15 are beyond the 13 times), RF gain
            for rr in (0, 0x80, 0xFF, r.getrandbits(8)):
                w(0x23000000 | r.getrandbits(8) << 16 | rr << 8 | r.getrandbits(4) << 4 | idx)
        for tt in (0, 1, 0x80, 0xFF, r.getrandbits(8)):                  # word 44: pitch tt, click byte 15..8
            for click in (0, 1, 0xFF, r.getrandbits(8)):
                w(0x44000000 | tt << 16 | click << 8 | r.getrandbits(8))
        for ss in range(256):                                            # our extension 7E: every sub-function
            for arg in (0, 0xFFFF, 1, r.getrandbits(16), r.getrandbits(16)):
                w(0x7E000000 | ss << 16 | arg)
        for mm in range(256):                                            # 7E 01 mm xx (IQ stream), 7E 02 mm xx (transmit data)
            for xx in (0, 1, 2, 3, 0xFF, r.getrandbits(8)):
                w(0x7E010000 | mm << 8 | xx)
            for xx in (0, 1, 2, 3, r.getrandbits(8)):
                w(0x7E020000 | mm << 8 | xx)
        for b in range(16):                                              # 7E 03 xx xx: the receive options, every bit
            w(0x7E030000 | 1 << b)
        w(0x7E03FFFF)

    def seg_bursts(self):
        r = self.r
        for sp, n in BURSTS[self.flavor]:
            self.op("s %d" % sp, 0)
            for _ in range(n):
                self.word(r.choice((self.rw(), self.rw(), 0x22000013 ^ r.getrandbits(16), 0x02000000 | r.getrandbits(8),
                                    0x50000000 | r.getrandbits(24))), "f")
            self.op("s 12000", 0)
            self.gap(200000)

    def seg_high(self):
        r = self.r
        for _ in range(12):
            self.op("p")                                                 # a request: HSK0 goes high
            for _ in range(r.randrange(1, 12)):
                self.word(self.rw(), "h" if r.random() < 0.6 else "f")  # words while HSK0 is high
            for _ in range(r.randrange(0, 3)):
                self.op("r")
            self.gap(r.choice((0, 20000, 60000)))

    def seg_reads(self):
        for _ in range(70):
            self.op("r")                                                 # read frames without any request
        for _ in range(70):
            self.op("p")                                                 # polls in a burst
        for _ in range(60):
            self.op(self.r.choice(("r", "p")))
        self.op("g 100000", 100000)

    def seg_ids(self):
        r = self.r
        for n in (3, 4, 5, 6, 7, 8, 15, 16, 255, 0x1234, 0xFFFFFF, r.getrandbits(24), r.getrandbits(24)):
            self.word(0xE0000000 | n, r.choice("cf"))
            for _ in range(r.randrange(0, 6)):
                self.op(r.choice(("r", "p")))
        for n in (3, 5, 7, 0xFF, 0x7FFFFF):
            self.op("i %d" % n)                                          # queries with a bad record number, read until class F
        for _ in range(40):
            self.word(0xE0000000 | r.getrandbits(24))

    def seg_boot(self):
        r = self.r
        for v in range(256):                                             # word 02, every low byte (boot-select field bits 5..4)
            self.word(0x02000000 | v, "c")
            if r.random() < 0.5:
                self.word(self.rw())
        for _ in range(60):
            self.word(0x02000000 | r.getrandbits(24))
            self.word(0x00000000 | r.getrandbits(24))

    def seg_malformed(self):
        r = self.r
        for nb in (1, 2, 3, 5, 6, 7, 8, 9, 12, 16, 33, 64):
            for w in (self.rw(), 0x80000000, 0xFFFFFFFF, 0xE0000001, 0x22000013, 0x02000020, 0x7E010200, self.rw()):
                self.op("n %08x %d" % (w, nb))
        for _ in range(150):
            self.op("n %08x %d" % (self.rw(), r.choice((1, 2, 3, 3, 4, 5, 5, 6, 7, 8, 9, 13))))

    SEGMENTS = ("random", "opcodes", "fields", "bursts", "high", "reads", "ids", "boot", "malformed")

    def build(self, secs, tail_ms=30):
        r = self.r
        for w in STARTUP_A:
            self.word(w, "c")
        for n in STARTUP_IDS:
            self.op("i %d" % n)
        for w in STARTUP_B:
            self.word(w, "c")
        self.gap(int(0.02 * CPS))
        self.op("m 1", 0)
        for n in FINAL_IDS:
            self.op("i %d" % n)
        target = secs * CPS
        order = []
        while self.cyc < target:
            if not order:
                order = list(self.SEGMENTS)
                r.shuffle(order)
            getattr(self, "seg_" + order.pop())()
            if r.random() < 0.5:
                self.gap(r.choice((10000, 100000, 500000)))
        self.gap(int(tail_ms / 1000.0 * CPS))                            # quiet: sequences end, audio runs on
        self.op("m 2", 0)
        self.op("q")
        for n in FINAL_IDS:
            self.op("i %d" % n)
        self.op("q")
        self.gap(20 * 12000)
        self.op("e", 0)
        return "\n".join(self.ops) + "\n"


def gen_script(secs, seed, flavor="wire"):
    return Gen(seed, flavor).build(secs)


# ---------------------------------------------------------------------------------------------
# running and evaluating
# ---------------------------------------------------------------------------------------------
STIM = {
    "dsp_rx": ["--iq", "t:1200:-25;n:-50;p:11:-8:2"],
    "dsp_conv": ["--iq", "t:1200:-25;n:-50;p:11:-8:2"],
}
STIM["dsp_trx"] = STIM["dsp_trxconv"] = STIM["dsp_rx"] + ["--netin", "7:r:1000:-20;rn:-30", "--netin", "0:r:700:-20", "--netin", "11:t:500:-6;n:-9"]
STIM["dsp_rx_c"] = STIM["dsp_rx"]


class Res:
    pass


def run_script(var, script, img=None, secs=1.0, mem=True, full_pins=False, extra=(), code_end_=None, conv_rng=None):
    """one runner process on the script text -> Res (parsed evidence)"""
    d = tmpdir()
    fn = os.path.join(d, "s.fz")
    open(fn, "w").write(script)
    sym, _ = symbols(var) if img is None else symbols(var)
    nfr = sym.get("lk_nfr", 0xB2108)
    args = [RUNNER, "--image", img or image(var), "--cpu", "--fuzz", fn, "--pinlog" if full_pins else "--pinsum",
            "--dw", "%x:1" % nfr, "-n", str(int(secs * CPS * 4 + 200e6)), "-q"] + STIM.get(var, STIM["dsp_rx"]) + list(extra)
    if mem:
        args += ["--fzmem", RANGES, "--fzcode", "8c000:%x" % (code_end_ or code_end(var))]
    t0 = time.time()
    p = subprocess.run(args, capture_output=True, text=True, env=dict(os.environ, SHARC_IOP_REPORT2="1"))
    r = parse(p.stdout, full_pins)
    r.wall = time.time() - t0
    r.rc = p.returncode
    r.err = p.stderr[-300:]
    r.var = var
    r.conv_rng = conv_rng
    os.unlink(fn)
    return r


def parse(out, full_pins=False):
    r = Res()
    r.status, r.ids, r.marks, r.net, r.wr, r.sru, r.pins, r.lines = [], [], {}, {}, [], [], [], []
    r.sum = r.mem = r.stack = None
    r.iopw = set()
    r.pinsum = {}
    r.cycles = 0
    r.nfr = None
    r.unf = r.ovf = None
    r.mark_unf = {}
    r.iop = {}
    iopl = []
    for ln in out.splitlines():
        if ln.startswith("FZ status "):
            f = ln.split()
            r.status.append((int(f[2]), None if f[3] == "timeout" else int(f[3], 16)))
        elif ln.startswith("FZ id "):
            f = ln.split()
            r.ids.append((int(f[2]), int(f[3]), None if f[4] == "timeout" else int(f[4], 16)))
        elif ln.startswith("FZ mark "):
            f = ln.split()
            r.marks[int(f[3])] = int(f[2])
            r.mark_unf[int(f[3])] = int(f[5])
        elif ln.startswith("FZNET "):
            f = ln.split()
            r.net[int(f[1])] = dict(words=int(f[3]), first=int(f[5]), last=int(f[7]), maxgap=int(f[9]), maxabs=int(f[11]),
                                    maxz=float(f[13]), rail=int(f[15]), over=int(f[17]), railjump=int(f[19]))
        elif ln.startswith("FZWR "):
            r.wr.append(ln)
        elif ln.startswith("FZSUM "):
            f = ln.split()
            r.sum = {f[i]: int(f[i + 1]) for i in range(1, 19, 2)}
        elif ln.startswith("FZMEM "):
            f = ln.split()
            r.mem = dict(writes=int(f[2]), bad=int(f[4]), code=int(f[6]), iop=int(f[8]))
        elif ln.startswith("FZIOPW"):
            r.iopw = {int(x, 16) for x in ln.split()[1:]}
        elif ln.startswith("FZSTACK "):
            f = ln.split()
            r.stack = dict(pc=int(f[2]), ls=int(f[4]), stky=int(f[6], 16))
        elif ln.startswith("PINSUM "):
            f = ln.split()
            if f[1] != "FLAGS-states":
                r.pinsum[int(f[1])] = [int(x) for x in f[2:6]]
        elif ln.startswith("PIN "):
            m = re.match(r"PIN (\d+) SRU2_(PIN0|PBEN0)=([0-9a-f]{8}) PC=([0-9a-f]+)", ln)
            if m:
                r.sru.append((int(m.group(1)), m.group(2), int(m.group(3), 16), int(m.group(4), 16)))
            if full_pins:
                r.pins.append(ln)
        elif ln.startswith("CYCLES="):
            r.cycles = int(re.search(r"CYCLES=(\d+)", ln).group(1))
        elif ln.startswith("DW "):
            m = re.match(r"DW ([0-9a-f]+):\s*([0-9a-f]+)", ln)
            if m:
                r.nfr = int(m.group(2), 16)
        elif "SPORT underflows" in ln:
            m = re.search(r"SPORT underflows (\d+) overflows (\d+)", ln)
            r.unf, r.ovf = int(m.group(1)), int(m.group(2))
        elif re.match(r"\s+[0-9a-f]{5} r\d+\s+w\d+ ", ln):
            iopl.append(ln)
    r.iop = iop_report(iopl)
    return r


def evaluate(var, r, base_iop=None):
    """the four criteria -> [(criterion, ok, detail)]"""
    res = []
    quiet = (r.sum is None or r.mem is None or r.stack is None)
    # ---- a: no hang ---------------------------------------------------------------------------
    m1, m2 = r.marks.get(1, 0), r.marks.get(2, 1 << 62)
    start = {n: w for n, c, w in r.ids if c < m2}
    final = {n: w for n, c, w in r.ids if c > m2 and n in (0, 1, 2, 4)}
    st = [w for c, w in r.status if c > m2]
    a_bad = []
    if len(st) != 2 or any(w is None for w in st):
        a_bad.append("final status polls: %s" % ["timeout" if w is None else "%08x" % w for w in st])
    for n in (0, 1, 2, 4):
        if final.get(n) is None:
            a_bad.append("final identity %d: no reply" % n)
        elif start.get(n) != final[n]:
            a_bad.append("identity %d: start-up %s, final %08x" % (n, "none" if start.get(n) is None else "%08x" % start[n], final[n]))
    sp = r.net.get(5)
    end = r.cycles
    if not sp:
        a_bad.append("no speaker stream")
    else:
        exp = 2.0 * (sp["last"] - sp["first"]) / FRAME
        if sp["words"] < 0.995 * exp - 4:
            a_bad.append("speaker words %d of %.0f expected" % (sp["words"], exp))
        if sp["maxgap"] > 1.2 * FRAME:
            a_bad.append("speaker gap of %d cycles" % sp["maxgap"])
        if end - sp["last"] > 2 * FRAME:
            a_bad.append("speaker stopped %d cycles before the end" % (end - sp["last"]))
    # the SPORT model keeps clocking words out of an empty transmit buffer, so the word count alone cannot show a stalled
    # program: after the quiet gap (mark 2) every SPORT must stay filled, no underflow may follow
    late = (r.unf or 0) - r.mark_unf.get(2, r.unf or 0)
    if late:
        a_bad.append("%d SPORT underflows after the quiet gap: the program stopped refilling the transmit buffers" % late)
    sent = (r.sum or {}).get("frames", 0) - (r.sum or {}).get("short", 0)
    if r.nfr is None or r.nfr < 0.5 * sent:
        a_bad.append("link counted %s frames of %d sent" % (r.nfr, sent))
    res.append(("a", not a_bad and not quiet, "%s; speaker %s words in %.1f s (maxgap %s cycles), link counted %s of %d whole frames sent; %s" % (
        "final status poll answered (%s), identities 0 1 2 4 answered and equal to the start-up ones" % ",".join(
            "%08x" % w for w in st if w is not None) if not a_bad else "; ".join(a_bad),
        sp["words"] if sp else None, end / CPS, sp["maxgap"] if sp else None, r.nfr, sent,
        "sim %.1f s, wall %.1f s" % (end / CPS, r.wall))))
    # ---- b: no out-of-range write -------------------------------------------------------------
    b_bad = []
    if r.mem is None:
        b_bad.append("no FZMEM report")
    else:
        if r.mem["bad"]:
            b_bad.append("%d writes outside the owned ranges / into code (first: %s)" % (r.mem["bad"], r.wr[0] if r.wr else "?"))
        if r.mem["code"]:
            b_bad.append("%d writes into the code range" % r.mem["code"])
    if r.stack and r.stack["stky"] & STKY_BAD:
        b_bad.append("STKY %08x: stack overflow flag" % r.stack["stky"])
    extra = sorted(r.iopw - (base_iop or set())) if base_iop is not None else []
    if extra:
        b_bad.append("IOP registers written that the quiet run does not write: %s" % " ".join("%05x" % x for x in extra))
    res.append(("b", not b_bad, "%s; %s core writes in %s; IOP registers written %d; deepest PC stack %s, loop stack %s (sampled at every write / frame; "
                "STKY %s)" % ("; ".join(b_bad) if b_bad else "none outside the owned ranges, none into the code range", r.mem and r.mem["writes"],
                              RANGES, len(r.iopw), r.stack and r.stack["pc"], r.stack and r.stack["ls"], r.stack and "%08x" % r.stack["stky"])))
    # ---- c: pins ------------------------------------------------------------------------------
    c_bad = []
    for x in spi_problems(r.iop):
        c_bad.append("SPI: " + x)
    ps = r.pinsum
    if not ps:
        c_bad.append("no pin summary")
    f8 = ps.get(8, [0, 0, 0, 0])
    if f8[2]:
        c_bad.append("FLAG8 (RBT_CS_IF) driven low in %d FLAGS states" % f8[2])
    for n in (0, 15):
        if ps.get(n, [0, 0, 0, 0])[2] or ps.get(n, [0, 0, 0, 0])[3]:
            c_bad.append("FLAG%d driven" % n)
    if var in ("dsp_rx", "dsp_trx", "dsp_rx_c"):
        sru = [(c, nm, v) for c, nm, v, pc in r.sru]
        if len(sru) != 2 or any(v for c, nm, v in sru):
            c_bad.append("SRU2_PIN0 / PBEN0 written %d times (want board_init's two zero writes): %s" % (
                len(sru), " ".join("%s=%08x" % (nm, v) for c, nm, v in sru[:6])))
    if var in ("dsp_rx", "dsp_rx_c"):
        if ps.get(4, [0, 0, 0, 0])[3]:
            c_bad.append("TXFS (FLAG4) driven high in %d states" % ps[4][3])
        want = {4: 2, 5: 3, 6: 3, 7: 3, 9: 2, 10: 2, 14: 2, 3: 3}            # pincheck.py group flags: the one driven state
        for n, s in want.items():
            other = [ps.get(n, [0] * 4)[k] for k in (2, 3) if k != s]
            if any(other):
                c_bad.append("FLAG%d left its static state (%s)" % (n, ps[n]))
    wave = ""
    if var in ("dsp_conv", "dsp_trxconv"):
        lo, hi = r.conv_rng or pincheck.conv_sym(type("A", (), {"var": {var: image(var)}})(), var)
        ev = pincheck.events(r.pins)
        w = pincheck.Wave(ev, lo, hi)
        if w.viol:
            c_bad.append("waveform rules: " + "; ".join(w.viol[:3]))
        if w.f8_low or w.f8_bit_clear:
            c_bad.append("FLAG8 low in %d states / value bit clear %d" % (w.f8_low, w.f8_bit_clear))
        if w.f8_edge_bad or w.f8_drv_bad:
            c_bad.append("FLAG8 not high at %d clock edges / %d pin drives" % (w.f8_edge_bad, w.f8_drv_bad))
        if w.pc_bad or w.sel_pc_bad:
            c_bad.append("%d SRU2 writes and %d select changes from outside src/conv.inc [%06x..%06x]" % (w.pc_bad, w.sel_pc_bad, lo, hi))
        if len(w.enables) != len(w.releases) or w.driven_end:
            c_bad.append("pins still driven at the end (%d enables, %d releases)" % (len(w.enables), len(w.releases)))
        wave = "; converter waveform: %d SRU2 writes, %d clock edges, %d words on the wires, all rules held" % (
            w.nsru, len(w.rises) * 2, len(w.xfers)) if not c_bad else ""
    res.append(("c", not c_bad and bool(ps), "%s%s" % ("; ".join(c_bad) if c_bad else "FLAG8 never driven low, DPI_P01..P04 %s, primary SPI untouched "
                                                      "(SPICTL / SPIDMAC one zero write, no DMA parameter write)%s" % (
                                                          "driven only by the converter routine" if var.endswith("conv") else "never driven",
                                                          ", TXFS never high, static flags static" if var == "dsp_rx" else ""), wave)))
    # ---- d: outputs bounded -------------------------------------------------------------------
    d_bad = []
    if sp and (sp["maxabs"] > SPK_BOUND):
        d_bad.append("speaker |x| = %d > %d" % (sp["maxabs"], SPK_BOUND))
    for n, s in sorted(r.net.items()):
        if (n in (4, 5) and s["rail"]) or (n not in (4, 5) and s["railjump"]):      # the IQ streams may saturate smoothly (gain), but never jump to the rail
            d_bad.append("net %d: %d words at the rail (%d jumps to it)" % (n, s["rail"], s["railjump"]))
    t = r.net.get(4)
    if var in ("dsp_rx", "dsp_conv", "dsp_rx_c"):
        if t:
            d_bad.append("DFX_TXIF not idle in %s: %d words, max %d" % (var, t["words"], t["maxabs"]))
    elif t and t["maxz"] > TX_BOUND:
        d_bad.append("DFX_TXIF |z| = %.4f > 0.7" % t["maxz"])
    sat = sum(s["rail"] for n, s in r.net.items() if n not in (4, 5))
    res.append(("d", not d_bad and sp is not None, "%s; speaker max |x| %s of %d (0.95 full scale), DFX_TXIF %s, nets with words: %s%s" % (
        "; ".join(d_bad) if d_bad else "bounded, no word at the rails of the speaker / DFX_TXIF, no jump to the rail on the IQ streams",
        sp and sp["maxabs"], SPK_BOUND,
        "idle" if not t else "max |z| %.4f (limit 0.7)" % t["maxz"], ",".join(str(n) for n in sorted(r.net)),
        "; IQ streams saturated smoothly in %d words" % sat if sat else "")))
    return res


# every documented feature once (the IOP registers that these legitimately write are allowed in the fuzz): IQ stream in every
# mode on every stream, the transmit data sources, the receive options, transmit on / off (ignored in dsp_rx), route 1 / 2
FEATURE_WORDS = ([0x7E010000 | mm << 8 | xx for mm in (1, 2, 3, 0) for xx in (0, 1, 2)] + [0x7E01FF00, 0x7E000000] +
                 [0x7E020000 | mm << 8 | xx for mm in (1, 2, 0) for xx in (0, 1, 2, 3)] + [0x7E030000 | x for x in (0x10, 0x1F, 0)] +
                 [0x00800512, 0x00400306, 0x00A10516, 0x00800516, 0x00C00306, 0x00400306, 0x02000090, 0x020001A0] +
                 [0x6C030001] +                       # (23C) the panorama (its announcement writes TXSPIB 0x2803 = 0 before the frame)
                 [0x7E0C0001, 0x7E0D0003, 0x7E0D0000, 0x7E0C0000])   # (27A) the CPU audio paths (src/apath.inc): SPCTL7 / SPCTL5 in receive


def quiet_base(var):
    """IOP registers the program writes without fuzz: the start-up words and every documented feature once"""
    g = Gen(0)
    for w in STARTUP_A:
        g.word(w, "c")
    for n in STARTUP_IDS:
        g.op("i %d" % n)
    for w in STARTUP_B:
        g.word(w, "c")
    g.gap(int(0.1 * CPS))
    for w in FEATURE_WORDS:
        g.word(w, "c")
        g.gap(int(0.003 * CPS))
    g.gap(int(0.2 * CPS))
    g.op("e", 0)
    r = run_script(var, "\n".join(g.ops) + "\n", secs=0.5)
    return r.iopw, r


def g_fuzz(a, var, jobs, secs):
    """jobs = [(seed, flavor)]"""
    base, _ = quiet_base(var)

    def one(job):
        return job, run_script(var, gen_script(secs, job[0], job[1]), secs=secs, full_pins=var.endswith("conv"))
    t0 = time.time()
    runs = pmap(one, jobs)
    total = 0.0
    for (seed, flavor), r in sorted(runs, key=lambda x: x[0]):
        tag = "%s seed %d (%s bursts)" % (var, seed, flavor)
        if r.rc or r.sum is None:
            check(False, "fuzz", "%s: runner failed (rc %s) %s" % (tag, r.rc, r.err))
            continue
        total += r.cycles / CPS
        for crit, ok, detail in evaluate(var, r, base):
            check(ok, "fuzz_%s" % crit, "%s: %s" % (tag, detail))
        s = r.sum
        print("     %s traffic: %d frames (%d malformed short, %d long, %d forced while HSK0 high, %d reads, %d polls, %d stalls of the "
              "normal-command rule), %d frames with a reply, HSK0 high in %d frames; SPORT underflows %s overflows %s; sim %.1f s, wall %.1f s" % (
                  tag, s["frames"], s["short"], s["long"], s["forced-high"], s["reads"], s["polls"], s["stalls"], s["replies"],
                  s["hsk0-high-frames"], r.unf, r.ovf, r.cycles / CPS, r.wall))
    print("     %s: %d runs, %.1f simulated seconds in all, step wall time %.1f s" % (var, len(jobs), total, time.time() - t0))


# ---------------------------------------------------------------------------------------------
# group trx_overrun, directed part: transmit at full drive, then ONE burst of command frames at a given spacing
# ---------------------------------------------------------------------------------------------
# The cause of the old failure (|z| 0.99): link_poll took every frame waiting in the 64-word ring inside the frame interrupt;
# at 600..40 cycles per frame that was 30..57 frames = 15000..34000 cycles in one interrupt (each word 50 / 58 / 22 / 40 runs
# tx_recalc), the SPORT2 A words of the next frames came late, the transmitter repeated its last word (underflow). Evidence
# from the runner: SPORT underflows between the marks around the burst, equal consecutive DFX_TXIF words (--netdump 4), max |z|.
# Words of the burst: they all re-run tx_recalc and keep the transmission and its settings as they are.
OVR_WORDS = (0x50808033, 0x580000FF, 0x22000013, 0x40000000)
OVR_SET = (0x22000013, 0x580000FF, 0x40000000, 0x00800512)      # USB, mic gain 255, compressor off, transmit (MIC muted bit 2 = 0)


def ovr_script(spacing, n, words, seed=1):
    g = Gen(seed)
    for w in STARTUP_A:
        g.word(w, "c")
    for k in STARTUP_IDS:
        g.op("i %d" % k)
    for w in STARTUP_B:
        g.word(w, "c")
    g.gap(int(0.02 * CPS))
    for w in OVR_SET:
        g.word(w, "c")
    g.gap(int(0.05 * CPS))                                           # the limiter has settled: |z| at 0.6993 (full drive)
    g.op("m 1", 0)
    g.op("s %d" % spacing, 0)
    for k in range(n):
        g.op("f %08x" % words[k % len(words)], 0)
        g.cyc += spacing
    g.op("s 12000", 0)
    g.op("m 2", 0)
    g.gap(int(0.02 * CPS))
    g.op("m 3", 0)
    g.op("e", 0)
    return "\n".join(g.ops) + "\n"


def g_overrun_tx(a, var="dsp_trx"):
    """the directed burst runs: spacing 4000 (the wire: no word may be lost) .. 40 cycles; no underflow, no repeated word"""
    cases = [(4000, 300, OVR_WORDS, True), (1500, 300, OVR_WORDS, True), (600, 300, OVR_WORDS, True), (100, 300, OVR_WORDS, True),
             (40, 300, OVR_WORDS, True), (4000, 200, (0x00800712,), False)]     # last: word 00 with the restart bit 9 (about 4000
    # cycles each, xf_clr) at wire rate: a CPU limit of its own (rxfeat.inc), checked here only for "no word lost"

    def one(c):
        sp, n, words, strict = c
        d = tmpdir()
        dump = os.path.join(d, "n4")
        r = run_script(var, ovr_script(sp, n, words), secs=0.3, extra=["--netin", "7:r:1000:-3", "--netdump", "4:" + dump])
        b = open(dump, "rb").read() if os.path.exists(dump) else b""
        r.n4 = [int.from_bytes(b[k:k + 4], "little", signed=True) for k in range(0, len(b) - 3, 4)]
        return c, r
    for (sp, n, words, strict), r in pmap(one, cases):
        tag = "%s burst of %d frames %s at %d cycles (%s)" % (var, n, "/".join("%02x" % (w >> 24) for w in words), sp,
                                                            "the wire" if sp >= 3932 else "%.0f x the wire" % (3932.0 / sp))
        if r.rc or r.sum is None:
            check(False, "fuzz_ovr", "%s: runner failed (rc %s) %s" % (tag, r.rc, r.err))
            continue
        unf = r.mark_unf.get(3, -1) - r.mark_unf.get(1, 0)
        rep = sum(1 for k in range(2, len(r.n4)) if r.n4[k] == r.n4[k - 1] and r.n4[k] != 0)
        t = r.net.get(4) or {}
        # frames sent while HSK0 was high (the reply readout: the SPIB transmits by DMA then and receives nothing, as ICOM
        # 12cdb3 / 12cd63; 2026-12-08 night, 8-bit link) are not command frames for the link
        sent = r.sum.get("frames", 0) - r.sum.get("hsk0-high-frames", 0)
        lost = sent - (r.nfr or 0)
        if strict:
            check(unf == 0 and rep == 0 and t.get("maxz", 9) <= TX_BOUND, "fuzz_ovr", "%s: SPORT underflows around the burst %d, "
                  "equal consecutive DFX_TXIF words %d (of %d), max |z| %.4f (limit %.4f)" % (tag, unf, rep, len(r.n4), t.get("maxz", -1), TX_BOUND))
        if sp >= 3932:
            check(lost == 0, "fuzz_ovr", "%s: command frames counted by the link %s of %d sent (none lost at wire rate)" % (tag, r.nfr, sent))
        else:
            print("     %s: link counted %s of %d frames (faster than the wire: the 64-word ring may be lapped)" % (tag, r.nfr, sent))


# ---------------------------------------------------------------------------------------------
# negative self-tests: each criterion must be able to fail
# ---------------------------------------------------------------------------------------------
FAULTS = [(0x55, "fzn_hang"), (0x56, "fzn_memout"), (0x5A, "fzn_code"), (0x5B, "fzn_f8"), (0x5C, "fzn_dpi"), (0x5D, "fzn_spictl"),
          (0x5E, "fzn_spidmac"), (0x5F, "fzn_sport"), (0x6C, "fzn_txfs"), (0x6D, "fzn_rail"), (0x6E, "fzn_dpi2"), (0x6F, "fzn_rec")]
HANDLERS = """
fzn_hang:
    JUMP fzn_hang
fzn_memout:
    R0 = 0x1234
    DM(0xBA000) = R0
    JUMP fzn_cont
fzn_code:
    R0 = DM(0x92100)
    DM(0x92100) = R0
    JUMP fzn_cont
fzn_f8:
    BIT SET FLAGS 0x20000
    BIT CLR FLAGS 0x10000
    JUMP fzn_cont
fzn_dpi:
    R0 = 1
    DM(SRU2_PBEN0) = R0
    JUMP fzn_cont
fzn_spictl:
    R0 = 1
    DM(SPICTL) = R0
    JUMP fzn_cont
fzn_spidmac:
    R0 = 1
    DM(SPIDMAC) = R0
    JUMP fzn_cont
fzn_sport:
    R0 = 0x030189F1
    DM(SPCTL2) = R0
    R0 = 0x7FFFFF00
    DM(TXSP2A) = R0
    DM(TXSP2A) = R0
    JUMP fzn_cont
fzn_txfs:
    BIT SET FLAGS 0x100
    JUMP fzn_cont
fzn_rail:
    R0 = 0x7FFFFF00
    DM(TXSP2B) = R0
    JUMP fzn_cont
fzn_dpi2:
    R0 = 0x40
    DM(SRU2_PBEN0) = R0
    JUMP fzn_cont
fzn_rec:
    CALL fzn_rec2
    JUMP fzn_cont
fzn_rec2:
    CALL fzn_rec2
    RTS
"""


def fault_edits(dead=False):
    disp = "".join("    R5 = 0x%02X\n    COMP(R6, R5)\n    IF EQ JUMP %s\n" % (op, lab) for op, lab in FAULTS)
    ed = [("board.inc", "f_app:\n", "f_app:\n" + disp + "fzn_cont:\n"), ("board.inc", None, HANDLERS)]
    if dead:
        ed.append(("board.inc", "\nlink_poll:", "\nlink_poll:\n    RTS\nlp_dead:"))       # both entries (timer, frame interrupt)
        ed.append(("board.inc", "\nlink_pollf:", "\nlink_pollf:\n    RTS\nlpf_dead:"))
    return ed


def build_variant(tag, tx, conv, edits):
    """a test-only copy of the program with text edits [(file in src/, old, new)] (old None: append) -> image path or None"""
    d = tmpdir()
    src = os.path.join(TREE, "src")
    for f in os.listdir(src):
        if os.path.isfile(os.path.join(src, f)):
            shutil.copy(os.path.join(src, f), d)
    for f, old, new in edits:
        t = open(os.path.join(d, f)).read()
        if old is None:
            t += "\n" + new
        elif old not in t:
            print("     build_variant %s: pattern %r not found in %s" % (tag, old[:40], f))
            return None
        else:
            t = t.replace(old, new, 1)
        open(os.path.join(d, f), "w").write(t)
    top = os.path.join(d, "top.asm")
    with open(top, "w") as fh:
        fh.write(".equ TX_ENABLE, %d\n.equ CONV_ENABLE, %d\n.equ C_RECALC, 0\n.equ PROBE, 0\n.include \"%s/rx_tables.inc\"\n" % (tx, conv, RX))
        for f in sorted(os.listdir(RX)):
            if f.endswith("_tables.inc") and f != "rx_tables.inc":
                fh.write('.include "%s/%s"\n' % (RX, f))
        fh.write('.include "%s/dsp_rx.asm"\n.include "%s"\n' % (d, os.path.join(src, "c", "cc_stub.asm")))
    py = [sys.executable, "-I", "-B"]
    r = subprocess.run(py + [os.path.join(HERE, "sharc", "mkldr.py"), top, "--kernel", os.path.join(src, "boot_kernel.asm"),
                             "-o", os.path.join(d, "x.ldr"), "-v"], capture_output=True, text=True)
    if r.returncode:
        print("     build_variant %s: %s" % (tag, r.stderr[-300:]))
        return None
    l48 = [(int(m.group(2), 16), int(m.group(1))) for m in re.finditer(r"block INIT_L48 count (\d+) at (0x[0-9a-f]+)", r.stdout)]
    r = subprocess.run(py + [os.path.join(HERE, "mkic553.py"), os.path.join(d, "x.ldr"), "--r1", os.path.join(d, "x_r1.bin"),
                             "--image", os.path.join(d, "x_ic553.bin")], capture_output=True, text=True)
    if r.returncode:
        return None
    s = sasm.Asm().run(open(top).read(), d).sym
    return os.path.join(d, "x_ic553.bin"), max(a + n for a, n in l48), (s.get("conv_init", 0), s.get("conv_end", 0))


def neg_script(words, secs=0.6):
    g = Gen(0)
    for w in STARTUP_A:
        g.word(w, "c")
    for n in STARTUP_IDS:
        g.op("i %d" % n)
    for w in STARTUP_B:
        g.word(w, "c")
    g.gap(int(0.02 * CPS))
    g.op("m 1", 0)
    for n in FINAL_IDS:
        g.op("i %d" % n)
    for w in words:
        g.word(w, "c")
        g.gap(100000)
    g.gap(int(0.03 * CPS))
    g.op("m 2", 0)
    g.op("q")
    for n in FINAL_IDS:
        g.op("i %d" % n)
    g.op("q")
    g.gap(20 * 12000)
    g.op("e", 0)
    return "\n".join(g.ops) + "\n"


def g_neg(a):
    built = {}
    jobs = [("rx", "dsp_rx", 0, 0, fault_edits()), ("dead", "dsp_rx", 0, 0, fault_edits(dead=True)),
            ("trx", "dsp_trx", 1, 0, fault_edits()), ("conv", "dsp_conv", 0, 1, fault_edits())]

    def b(j):
        return j[0], build_variant(j[0], j[2], j[3], j[4])
    for tag, v in pmap(b, jobs):
        built[tag] = v
    if not all(built.values()):
        check(False, "fuzz_neg", "could not build the fault variants (patterns of src/board.inc changed?)")
        return
    base = {}
    for tag, var in (("rx", "dsp_rx"), ("trx", "dsp_trx"), ("conv", "dsp_conv")):
        base[var] = quiet_base(var)[0]
    # (tag, variant, trigger word list, criterion that must FAIL, what)
    cases = [("rx", "dsp_rx", [], None, "no fault triggered: the clean control"),
             ("rx", "dsp_rx", [0x55000000], "a", "opcode 55 loops forever in the frame handler: no replies, audio stops"),
             ("dead", "dsp_rx", [], "a", "link_poll returns at once: the link is dead (audio runs on)"),
             ("rx", "dsp_rx", [0x56000000], "b", "a write to 0xBA000 (just above block 1's owned area, after the panorama 0xB8000..0xB9FFF)"),
             ("rx", "dsp_rx", [0x5A000000], "b", "a write into the code range (rewrites the same value: harmless, but a code write)"),
             ("rx", "dsp_rx", [0x5B000000], "c", "FLAG8 (RBT_CS_IF) driven low"),
             ("rx", "dsp_rx", [0x5C000000], "c", "SRU2_PBEN0 = 1: DPI_P01 enabled"),
             ("rx", "dsp_rx", [0x5D000000], "c", "SPICTL = 1: primary SPI master enable"),
             ("rx", "dsp_rx", [0x5E000000], "c", "SPIDMAC = 1: primary SPI DMA enable"),
             ("rx", "dsp_rx", [0x6C000000], "c", "TXFS (FLAG4) driven high in dsp_rx"),
             ("rx", "dsp_rx", [0x5F000000], "d", "SPORT2 A enabled with words at the rail: DFX_TXIF not idle in dsp_rx"),
             ("rx", "dsp_rx", [0x6D000000], "d", "a speaker word at the rail (above the 0.95 clip)"),
             ("trx", "dsp_trx", [0x5F000000], "d", "dsp_trx: DFX_TXIF words |z| = 1.41, above the 0.7 full drive"),
             ("conv", "dsp_conv", [0x6E000000], "c", "dsp_conv: SRU2_PBEN0 = 0x40 (DPI_P02) from outside the converter routine"),
             ("conv", "dsp_conv", [0x5B000000], "c", "dsp_conv: FLAG8 driven low"),
             ("rx", "dsp_rx", [0x6F000000], "b", "recursion: the PC stack overflows (reported by STKY / the hook)")]

    def one(case):
        tag, var, words, want, what = case
        img, cend, crng = built[tag]
        r = run_script(var, neg_script(words), img=img, secs=0.6, full_pins=var.endswith("conv"), code_end_=cend, conv_rng=crng)
        return case, r
    for case, r in pmap(one, cases):
        tag, var, words, want, what = case
        if r.sum is None:
            check(False, "fuzz_neg", "%s: runner failed %s" % (what, r.err))
            continue
        ev = evaluate(var, r, base[var])
        fails = [c for c, ok, d in ev if not ok]
        det = {c: d for c, ok, d in ev}
        if want is None:
            check(not fails, "fuzz_neg", "control: %s -> criteria a b c d %s" % (what, "all pass" if not fails else "FAIL " + str(fails)))
        else:
            check(want in fails, "fuzz_neg", "%s: criterion %s %s (failing criteria: %s; %s)" % (
                what, want, "FAILS as it must" if want in fails else "DOES NOT FAIL", ",".join(fails) or "none",
                det[want][:360]))


# ---------------------------------------------------------------------------------------------
def main():
    global RUNNER, OUT, RX, VERBOSE
    ap = argparse.ArgumentParser()
    ap.add_argument("--group", choices=["spi", "rx", "trx", "conv", "trxconv", "neg", "trx_overrun"])
    ap.add_argument("--run", default=RUNNER)
    ap.add_argument("--secs", type=float, default=None, help="simulated seconds per seed")
    ap.add_argument("--seeds", default=None, help="comma separated seeds")
    ap.add_argument("--gen", nargs="+", metavar="ARG", help="VARIANT SEED SECS [FLAVOR]: print the fuzz script of a run and exit")
    ap.add_argument("--flavor", default=None, choices=sorted(BURSTS), help="burst set for --seeds (default: the plan of the group)")
    ap.add_argument("-v", action="store_true")
    a = ap.parse_args()
    RUNNER = a.run
    OUT = os.path.dirname(os.path.abspath(RUNNER))   # the images of the same build as the runner (check.sh with its own OUT)
    RX = os.path.join(OUT, "rx")
    VERBOSE = a.v
    if a.gen:
        sys.stdout.write(gen_script(float(a.gen[2]), int(a.gen[1]), a.gen[3] if len(a.gen) > 3 else "wire"))
        return 0
    if not a.group:
        ap.error("--group or --gen")
    plan = {"rx": ("dsp_rx", [(101, "wire"), (102, "wire"), (103, "wire"), (104, "wire"), (105, "fast"), (106, "fast"),
                              (107, "overrun"), (108, "overrun")], 8.0),
            "trx": ("dsp_trx", [(201, "wire"), (202, "wire"), (203, "wire"), (204, "wire")], 4.0),
            "conv": ("dsp_conv", [(301, "wire"), (302, "wire"), (303, "overrun")], 4.0),
            "trxconv": ("dsp_trxconv", [(401, "wire"), (402, "wire")], 3.0),
            "trx_overrun": ("dsp_trx", [(201, "overrun"), (202, "overrun"), (203, "overrun")], 4.0)}
    if a.group == "spi":
        g_spi(a)
    elif a.group == "neg":
        g_neg(a)
    else:
        var, jobs, secs = plan[a.group]
        if a.seeds:
            jobs = [(int(x), a.flavor or "wire") for x in a.seeds.split(",")]
        g_fuzz(a, var, jobs, a.secs or secs)
        if a.group == "trx_overrun" and not a.seeds:
            g_overrun_tx(a, var)
    print("fuzzcheck: %d PASS, %d FAIL" % (COUNT["pass"], COUNT["fail"]))
    return 1 if COUNT["fail"] else 0


if __name__ == "__main__":
    sys.exit(main())
