#!/usr/bin/env python3
"""open705 DV-DSP phase-1 program for the TMS320C5517 (IC602): our own code, nothing of ICOM's.

Built with the project's own table-driven C55x assembler (tools/c55x/c55asm.py, rows of TI SWPU067 Table 6-1).
Only instruction rows that ICOM's TI-compiled DV program uses (and that the C55x model therefore executed on real
compiler output, /data/claude/q705-c55-tools/c55x/app_ops.txt) are used here; `ROWS_USED` lists them and the build
fails on any other row. The disassembly of the result by the model's own decoder is part of the build
(out/dvapp.lst) and is checked against the intended syntax (`--check`).

What the program does (protocol: docs/DVDSP.md section 4):
  - start: stack, status bits, pin mux (EBSR), clocks (McSPI + timer 1 on), GPIO (GP15 = DSP_REQ, GP17 = RDY
    on the DSP_DEMP net, both low), PLL 12.288 MHz / 3 x 59.96 / 2 = 122.8 MHz (ICOM's values), timer 1 free running at SYSCLK / 2,
    McSPI slave channel 0 exactly as ICOM's program sets it up (8-bit words, mode 3, CS active low), RDY high
  - command loop: frames A5 type seq lenlo lenhi payload crclo crchi (CRC-16/CCITT-FALSE over type..payload):
      01 HELLO  -> 81: version text, max payload, clock mode, timer, counters
      02 ECHO   -> 82: the payload unchanged
      03 BUSY   -> 83: n x (RPT k: MAC) then the timer ticks before / after and the MAC result
      04 TIME   -> 84: timer 1 ticks (SYSCLK / 2) and the clock mode
      05 SLEEP  -> 85, then IDLE (CPU + ports idle, peripheral clocks gated) until INT0 (DSP_PD falling edge)
      06 CLOCK  -> 86: PLL to 98.304 (1) or 122.8 MHz (2)
      7F error  <- a frame with a bad CRC / length / unknown type
  - DSP_PD high while waiting for a byte = link abort: RDY low until DSP_PD is low again, the frame is dropped.

    python3 dsp-dv/dvapp.py [--out DIR]       -> DIR/dvapp.bin (09AA boot image), DIR/dvapp.json (symbols, sizes)
"""
import argparse, json, os, struct, sys
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "tools", "c55x"))
import c55asm
from c55asm import Asm, ind, k23, port, find_row, boot_image

VERSION = b"open705-dv 1.3 20261219"     # (24 bytes max, NUL padded in HELLO; 1.3: replies start A5 5A (McSPI slave one-word latency); 1.2: 122.8 MHz, CLKSTOP, start signature)
MAXPAY = 4096

# ---- registers (FDDD / FSSS numbers) and conditions
AC0, AC1, AC2, AC3, T0, T1, T2, T3 = range(8)
AR0, AR1, AR2, AR3, AR4, AR5, AR6, AR7 = range(8, 16)
def EQ0(r): return (0 << 4) | r
def NE0(r): return (1 << 4) | r
def GT0(r): return (4 << 4) | r
TC1, NTC1 = 0x64, 0x74

# ---- memory (word addresses in DARAM, byte addresses for code in SARAM)
CODE = 0x10000                          # vectors (IVPD = 0x100), then the program
V = 0x0100                              # variables
(V_TYPE, V_SEQ, V_LEN, V_CRC, V_OKL, V_OKH, V_ECRC, V_EOTH, V_CLK, V_PTYPE, V_PLEN, V_PSRC, V_T0L, V_T0H,
 V_T1L, V_T1H, V_LENL, V_LENH, V_RCRC, V_R0, V_R1, V_BOOT) = range(V, V + 22)
CRCTAB = 0x0200                         # 256 words
RXBUF = 0x1000                          # MAXPAY words, one byte per word
TXBUF = 0x2400                          # reply payloads built here (HELLO, BUSY, ...)
SP_TOP, SSP_TOP = 0x7C00, 0x7E00

# ---- C5517 I/O registers ([TRM] SPRUH16B; McSPI values as ICOM's program writes them, RE data)
EBSR, PCGCR1, PCGCR2, PSRCR, PRCR = 0x1C00, 0x1C02, 0x1C03, 0x1C04, 0x1C05
IODIR1, IODIR2, IOIN1, IOIN2, IOOUT1, IOOUT2 = 0x1C06, 0x1C07, 0x1C08, 0x1C09, 0x1C0A, 0x1C0B
CCR2, PMR, PICR, PCR, PODCR = 0x1C1F, 0x1C20, 0x1C21, 0x1C22, 0x1C23
CLKSTOP1, CLKSTOP2 = 0x1C3A, 0x1C3B
ICR = 0x0001
T1CR, T1PRD1, T1PRD2, T1CNT1, T1CNT2, T1INSR = 0x1850, 0x1852, 0x1853, 0x1854, 0x1855, 0x1856
MS_SYSCONFIG, MS_SYSSTATUS, MS_IRQSTATUSL, MS_IRQSTATUSU, MS_IRQENL, MS_IRQENU, MS_WAKEUP, MS_MODULCTRL = \
    0x3510, 0x3514, 0x3518, 0x3519, 0x351C, 0x351D, 0x3520, 0x3528
MS_CH0CONFL, MS_CH0CONFU, MS_CH0STAT, MS_CH0CTRL, MS_CH0TX, MS_CH0RX = 0x352C, 0x352D, 0x3530, 0x3534, 0x3538, 0x353C
# MMRs (data addresses)
IER0, IFR0, ST2, SP, SSP, SPH, IVPD, IVPH = 0x00, 0x01, 0x4B, 0x18, 0x4C, 0x4E, 0x49, 0x4A

EBSR_VAL = 0x163F       # PPMODE 1 (SPI on the RBT_*_DV balls, GP12..17), SP1MODE 1 (McSPI), SP0MODE 2 (GP5..0, inputs:
                        # the I2S0 balls FRM / BCLK / DDR_DVO / DDX_DVI stay undriven), A20..A15 GPIO (inputs)
PCG1_RUN = 0x7FFF & ~((1 << 9) | (1 << 12))     # McSPI (9) and timer 1 (12) clocked, everything else gated
PCG2_RUN = 0x00FF & ~(1 << 7)                   # McSPI bridge clock (PCGCR2 bit 7)
REQ_BIT, RDY_BIT, PD_BIT = 0x8000, 0x0002, 0x0001   # GP15 in IOOUT1; GP17 in IOOUT2; GP16 in IOIN2
CLK_MODES = {1: (0x0002, 0x2F00, 98304000), 2: (0x0002, 0x3AF6, 122800000)}   # (PICR, PMR) -> SYSCLK; 2 = ICOM's values [RE]

ROWS_USED = set()


class P(Asm):
    """the instruction subset of this program (each method = one verified row)"""
    def o(self, spec, smem=None, qual=b"", **f):
        r = find_row(spec)
        ROWS_USED.add(r)
        if not hasattr(self, "emits"): self.emits = []
        self.emits.append((self.pc, r, dict((k, v) for k, v in f.items() if not isinstance(v, str))))
        return self.op(spec, smem, qual, **f)
    def movk(self, k, d): return self.o("MOV K16, dst", K=k & 0xFFFF, FDDD=d)
    def ld(self, sm, d): return self.o("MOV Smem, dst", sm, FDDD=d)
    def st(self, s, sm): return self.o("MOV src, Smem", sm, FSSS=s)
    def stk(self, k, sm): return self.o("MOV K16, Smem", sm, K=k & 0xFFFF)
    def mov(self, s, d): return self.o("MOV src, dst", FSSS=s, FDDD=d)
    def add(self, s, d): return self.o("ADD [src,] dst", FSSS=s, FDDD=d)
    def sub(self, s, d): return self.o("SUB [src,] dst", FSSS=s, FDDD=d)
    def xor(self, s, d): return self.o("XOR src, dst", FSSS=s, FDDD=d)
    def or_(self, s, d): return self.o("OR src, dst", FSSS=s, FDDD=d)
    def addk(self, k, s, d): return self.o("ADD K16, [src,] dst", K=k & 0xFFFF, FSSS=s, FDDD=d)
    def andk(self, k, s, d): return self.o("AND k16, src, dst", k=k & 0xFFFF, FSSS=s, FDDD=d)
    def ork(self, k, s, d): return self.o("OR k16, src, dst", k=k & 0xFFFF, FSSS=s, FDDD=d)
    def inc(self, d, k=1): return self.o("ADD k4, dst", k=k, FDDD=d)
    def dec(self, d, k=1): return self.o("SUB k4, dst", k=k, FDDD=d)
    def sftl(self, s, sh, d):           # ACd = ACs <<(logical) sh, -32..31
        return self.o("SFTL ACx, #SHIFTW[, ACy]", SHIFTW=sh & 0x3F, D=d, S=s << 1)   # (c55asm counts the S of SHIFTW)
    def b(self, lab): return self.o("B L16", L=lab)
    def bcc(self, lab, cc): return self.o("BCC L16, cond", L=lab, C=cc)
    def call(self, lab): return self.o("CALL L16", L=lab)
    def ret(self): return self.o("RET")
    def reti(self): return self.o("RETI")
    def nop(self): return self.o("NOP")
    def idle(self): return self.o("IDLE")
    def bset1(self, k): return self.o("BSET k4, ST1_55", k=k)
    def bclr1(self, k): return self.o("BCLR k4, ST1_55", k=k)
    def amar(self, a, xar): return self.o("AMAR Smem, XAdst", k23(a), XDDD=xar)
    def rpt(self, k): return self.o("RPT k16", k=k)
    def mac(self, acx, tx, acy): return self.o("MAC[R] ACx, Tx, ACy[, ACy]", D=acy, S=acx, s=tx)
    # composites
    def iord(self, a, d): return self.ld(port(a), d)
    def iowr(self, s, a): return self.st(s, port(a))
    def iowk(self, k, a): return self.stk(k, port(a))
    def vrd(self, a, d): return self.ld(k23(a), d)
    def vwr(self, s, a): return self.st(s, k23(a))
    def vwk(self, k, a): return self.stk(k, k23(a))


def build(nw=0):
    """nw = code words incl. the correction word (second pass); the program sums them at start: 0 = intact"""
    a = P(org=CODE)
    # ---------------- interrupt vectors (IVPD = IVPH = 0x100): 24-bit ISR address in bytes 1..3 of each 8-byte slot
    vec_at = len(a.code)
    a.raw(bytes(256))
    # ---------------- start
    a.label("start")
    a.bset1(11)                         # INTM: no interrupts
    a.bclr1(5); a.bclr1(6); a.bclr1(9); a.bclr1(10); a.bclr1(14)   # C54CM, FRCT, SATD, M40, CPL off (C55x mode, DP addressing unused)
    a.vwk(0x0000, ST2)                  # ST2: every ARn / CDP linear, ARMS = 0 (DSP addressing modes)
    a.vwk(0x0000, SPH); a.vwk(SP_TOP, SP); a.vwk(SSP_TOP, SSP)
    a.vwk(0x0100, IVPD); a.vwk(0x0100, IVPH)
    a.vwk(0x0000, IER0); a.vwk(0xFFFF, IFR0)
    for x in range(8): a.amar(0, 8 + x)   # XAR0..7 = 0 (all data in page 0)
    # pins: outputs low first, then the directions; EBSR while the peripherals are still gated (as the ROM left them)
    # start signature on DSP_REQ for the CPU (docs/DVDSP.md 4a, 1.2): HIGH from the first instructions (entered); LOW during the
    # 4 ms PLL lock wait; HIGH again right after the switch to the PLL (alive at the new clock); LOW + RDY high in the command
    # loop. Every bounded wait that runs out ends in a blink code (N pulses, a gap, for ever): 1 code self-check failed,
    # 2 peripheral reset (PRCR) did not end, 3 McSPI soft reset did not end (SYSSTATUS.RESETDONE).
    a.iowk(REQ_BIT, IOOUT1); a.iowk(0x0000, IOOUT2)
    a.iowk(REQ_BIT, IODIR1); a.iowk(RDY_BIT, IODIR2)
    # self-check: the 16-bit sum of every code word (vectors .. correction word) is 0; else blink code 1
    a.movk(CODE >> 1, AR2); a.movk(nw, AR4); a.movk(0, T0)
    a.label("ck_loop"); a.ld(ind(AR2 - 8, 1), T1); a.add(T1, T0); a.dec(AR4); a.bcc("ck_loop", NE0(AR4))
    a.bcc("ck_ok", EQ0(T0))
    a.movk(1, T0); a.b("blink")
    a.label("ck_ok")
    a.iowk(EBSR_VAL, EBSR)
    # clocks on as ICOM's program does it [RE 017f11..017f21]: PCGCR1, PCGCR2, then CLKSTOP1 / CLKSTOP2 = 0 (no clock-stop
    # request left over from the boot ROM, which idles every peripheral before it jumps here; a pending McSPI stop request
    # would keep its soft reset from ending)
    a.iowk(PCG1_RUN, PCGCR1); a.iowk(PCG2_RUN, PCGCR2)
    a.iowk(0x0000, CLKSTOP1); a.iowk(0x0000, CLKSTOP2)
    a.iowk(0x0020, PSRCR); a.iowk(0x0020, PRCR)          # PG3 reset (McSPI) after the pin-mux change ([TRM] 1.7.3.1)
    a.movk(20000, AR5)
    a.label("w_prcr"); a.iord(PRCR, T0); a.andk(0x0020, T0, T0); a.bcc("prcr_ok", EQ0(T0))
    a.dec(AR5); a.bcc("w_prcr", NE0(AR5)); a.movk(2, T0); a.b("blink")
    a.label("prcr_ok")
    # zero the variables
    a.movk(V, AR2); a.movk(0, T0); a.movk(31, T1)
    a.label("z_var"); a.st(T0, ind(AR2 - 8, 1)); a.dec(T1); a.bcc("z_var", NE0(T1))
    a.vwk(1, V_BOOT)
    a.movk(2, T0); a.call("set_clock")
    a.vwk(0, V_BOOT)
    a.movk(2, AR4)                      # REQ stays high ~1 ms at the PLL clock (2 x 60000 cycles): visible to the CPU
    a.label("alive_w"); a.rpt(59998); a.nop(); a.dec(AR4); a.bcc("alive_w", NE0(AR4))
    a.call("timer_start")
    # McSPI slave, channel 0 (values of ICOM's own init, RE data): soft reset, wake-up enable, slave, CONF U 01 / L 03C3
    # (DPE0 = 1: no transmit on line 0; IS = 0: receive on line 0; WL 8 bits; EPOL; POL = PHA = 1), no interrupts
    a.iowk(0x0017, MS_SYSCONFIG)
    a.movk(20000, AR5)
    a.label("w_msrst"); a.iord(MS_SYSSTATUS, T0); a.andk(1, T0, T0); a.bcc("msrst_ok", NE0(T0))
    a.dec(AR5); a.bcc("w_msrst", NE0(AR5)); a.movk(3, T0); a.b("blink")
    a.label("msrst_ok")
    a.iowk(0x0001, MS_WAKEUP); a.iowk(0x0004, MS_MODULCTRL)
    a.iowk(0x0001, MS_CH0CONFU); a.iowk(0x03C3, MS_CH0CONFL)
    a.iowk(0x777F, MS_IRQSTATUSL); a.iowk(0x0002, MS_IRQSTATUSU)
    a.iowk(0x0000, MS_IRQENL); a.iowk(0x0000, MS_IRQENU)
    a.iowk(0x0001, MS_CH0CTRL)
    # ---------------- command loop
    a.label("idle_loop")
    a.iowk(0x0000, IOOUT1)              # REQ low
    a.iowk(RDY_BIT, IOOUT2)             # RDY high: a request may come
    a.label("rx_sof")
    a.call("getb"); a.addk(-0xA5, T0, T1); a.bcc("rx_sof", NE0(T1))
    a.call("getb"); a.vwr(T0, V_TYPE)
    a.call("getb"); a.vwr(T0, V_SEQ)
    a.call("getb"); a.vwr(T0, V_LENL); a.mov(T0, T2)
    a.call("getb"); a.vwr(T0, V_LENH)
    a.mov(T0, AC0); a.sftl(AC0, 8, AC0); a.andk(0xFF00, AC0, T1); a.or_(T2, T1)   # T1 = len
    a.vwr(T1, V_LEN)
    # length check on the high byte: len > MAXPAY (0x1000) <=> lenhi > 0x10, or lenhi == 0x10 and lenlo != 0
    a.o("MOV k4, dst", k=0, FDDD=T2)
    a.vrd(V_LENH, T3); a.addk(-(MAXPAY >> 8), T3, T3); a.bcc("len_big", GT0(T3)); a.bcc("len_fit", NE0(T3))
    a.vrd(V_LENL, T3); a.bcc("len_fit", EQ0(T3))
    a.label("len_big")
    a.movk(MAXPAY, T1); a.movk(2, T2)   # too long: keep reading MAXPAY bytes (the CRC then fails), error 2
    a.label("len_fit")
    a.vwr(T2, V_RCRC)                   # (pending error code: 0 none, 2 length)
    a.movk(RXBUF, AR2)
    a.bcc("rx_crc", EQ0(T1))
    a.mov(T1, AR4)
    a.label("rx_pay"); a.call("getb"); a.st(T0, ind(AR2 - 8, 1)); a.dec(AR4); a.bcc("rx_pay", NE0(AR4))
    a.label("rx_crc")
    a.vwr(T1, V_PLEN)                   # bytes actually stored
    a.call("getb"); a.mov(T0, T2)
    a.call("getb"); a.mov(T0, AC0); a.sftl(AC0, 8, AC0); a.andk(0xFF00, AC0, T1); a.or_(T2, T1)
    a.vwr(T1, V_CRC)
    a.iowk(0x0000, IOOUT2)              # RDY low: busy with this frame
    # CRC over type, seq, len (2), payload
    a.movk(0xFFFF, T2)
    for v in (V_TYPE, V_SEQ, V_LENL, V_LENH):
        a.vrd(v, T1); a.call("crc_b")
    a.vrd(V_PLEN, AR4); a.movk(RXBUF, AR2)
    a.bcc("crc_done", EQ0(AR4))
    a.label("crc_pay"); a.ld(ind(AR2 - 8, 1), T1); a.call("crc_b"); a.dec(AR4); a.bcc("crc_pay", NE0(AR4))
    a.label("crc_done")
    a.vrd(V_RCRC, T0); a.bcc("error_other", NE0(T0))       # length error first (its CRC cannot be right)
    a.vrd(V_CRC, T1); a.xor(T2, T1); a.bcc("crc_good", EQ0(T1))
    a.vrd(V_ECRC, T0); a.inc(T0); a.vwr(T0, V_ECRC)
    a.movk(1, T0); a.b("error")
    a.label("crc_good")
    a.vrd(V_OKL, T0); a.inc(T0); a.vwr(T0, V_OKL); a.bcc("ok_nc", NE0(T0))
    a.vrd(V_OKH, T0); a.inc(T0); a.vwr(T0, V_OKH)
    a.label("ok_nc")
    # dispatch
    a.vrd(V_TYPE, T0)
    for t, lab in ((1, "c_hello"), (2, "c_echo"), (3, "c_busy"), (4, "c_time"), (5, "c_sleep"), (6, "c_clock")):
        a.addk(-t, T0, T1); a.bcc(lab, EQ0(T1))
    a.movk(3, T0); a.b("error_other")
    # ---- errors: T0 = code
    a.label("error_other")
    a.vrd(V_EOTH, T1); a.inc(T1); a.vwr(T1, V_EOTH)
    a.label("error")
    a.movk(TXBUF, AR2)
    a.st(T0, ind(AR2 - 8, 1))
    a.vrd(V_TYPE, T0); a.st(T0, ind(AR2 - 8, 1))
    a.vrd(V_LENL, T0); a.st(T0, ind(AR2 - 8, 1))
    a.vrd(V_LENH, T0); a.st(T0, ind(AR2 - 8, 1))
    a.movk(0x7F, T0); a.vwr(T0, V_PTYPE); a.movk(4, T0); a.vwr(T0, V_PLEN); a.movk(TXBUF, T0); a.vwr(T0, V_PSRC)
    a.call("send"); a.b("idle_loop")
    # ---- 01 HELLO
    a.label("c_hello")
    a.movk(TXBUF, AR2)
    vb = VERSION.ljust(24, b"\0")
    for ch in vb: a.stk(ch, ind(AR2 - 8, 1))
    a.movk(MAXPAY, T0); a.call("put16")
    a.vrd(V_CLK, T0); a.call("put16")
    a.call("timer_read"); a.mov(T2, T0); a.call("put16"); a.mov(T3, T0); a.call("put16")
    a.vrd(V_OKL, T0); a.call("put16"); a.vrd(V_OKH, T0); a.call("put16")
    a.vrd(V_ECRC, T0); a.call("put16"); a.vrd(V_EOTH, T0); a.call("put16")
    a.movk(40, T0); a.b("reply_tx")
    # ---- 02 ECHO
    a.label("c_echo")
    a.movk(0x82, T0); a.vwr(T0, V_PTYPE); a.movk(RXBUF, T0); a.vwr(T0, V_PSRC)
    a.call("send"); a.b("idle_loop")
    # ---- 03 BUSY: payload n (u16), k (u16): n x (RPT k-1: MAC AC1 * T1 + AC0 -> AC0)
    a.label("c_busy")
    a.movk(RXBUF, AR2); a.call("get16"); a.mov(T0, AR4)     # n
    a.call("get16"); a.mov(T0, AR5)                         # k
    a.call("timer_read"); a.vwr(T2, V_T0L); a.vwr(T3, V_T0H)
    a.movk(0, T0); a.mov(T0, AC0); a.movk(0x1234, T0); a.mov(T0, AC1); a.sftl(AC1, 16, AC1)   # AC1(31..16) = 1234
    a.movk(0x0101, T1)
    a.mov(AR5, T0); a.dec(T0); a.mov(T0, AR6)
    a.bcc("busy_done", EQ0(AR4))
    a.bcc("busy_done", EQ0(AR5))
    a.label("busy_outer")
    a.o("MOV TAx, CSR", FSSS=AR6)                           # CSR = k - 1
    a.o("RPT CSR")
    a.mac(AC1, T1, AC0)
    a.dec(AR4); a.bcc("busy_outer", NE0(AR4))
    a.label("busy_done")
    a.mov(AC0, T0); a.vwr(T0, V_R0); a.sftl(AC0, -16, AC2); a.mov(AC2, T0); a.vwr(T0, V_R1)   # (put16 uses AC0)
    a.call("timer_read"); a.vwr(T2, V_T1L); a.vwr(T3, V_T1H)
    a.movk(TXBUF, AR2)
    for v in (V_T0L, V_T0H, V_T1L, V_T1H): a.vrd(v, T0); a.call("put16")
    a.vrd(V_R0, T0); a.call("put16")
    a.vrd(V_R1, T0); a.call("put16")
    a.movk(12, T0); a.b("reply_tx")
    # ---- 04 TIME
    a.label("c_time")
    a.movk(TXBUF, AR2)
    a.call("timer_read"); a.mov(T2, T0); a.call("put16"); a.mov(T3, T0); a.call("put16")
    a.vrd(V_CLK, T0); a.call("put16")
    a.movk(6, T0); a.b("reply_tx")
    # ---- 05 SLEEP: answer, then IDLE until INT0 (DSP_PD falling edge)
    a.label("c_sleep")
    a.movk(0, T0); a.vwr(T0, V_PLEN); a.movk(0x85, T0); a.vwr(T0, V_PTYPE); a.movk(TXBUF, T0); a.vwr(T0, V_PSRC)
    a.call("send")
    a.iowk(0x0000, IOOUT1); a.iowk(0x0000, IOOUT2)          # REQ, RDY low
    a.iowk(0x7FFF, PCGCR1); a.iowk(0x00FF, PCGCR2)          # every peripheral clock gated (timer 1 holds its count)
    a.iowk(0x03EF, ICR)                                     # CPU, DPORT, XPORT, MPORT, IPORT, HWA idle; IDLECFG 0111
    a.vwk(0x0004, IFR0); a.vwk(0x0004, IER0)                # INT0 only
    a.bclr1(11)
    a.idle()
    a.bset1(11)
    a.vwk(0x0000, IER0); a.vwk(0xFFFF, IFR0)
    a.iowk(PCG1_RUN, PCGCR1); a.iowk(PCG2_RUN, PCGCR2)
    a.b("idle_loop")
    # ---- 06 CLOCK: payload mode (u16)
    a.label("c_clock")
    a.movk(RXBUF, AR2); a.call("get16")
    a.addk(-1, T0, T1); a.bcc("clk_ok", EQ0(T1))
    a.addk(-2, T0, T1); a.bcc("clk_ok", EQ0(T1))
    a.movk(4, T0); a.b("error_other")
    a.label("clk_ok")
    a.call("set_clock"); a.call("timer_start")
    a.movk(TXBUF, AR2); a.vrd(V_CLK, T0); a.call("put16")
    a.movk(2, T0); a.b("reply_tx")
    # ---- reply with the payload in TXBUF: T0 = length, type = request type | 80
    a.label("reply_tx")
    a.vwr(T0, V_PLEN); a.vrd(V_TYPE, T0); a.ork(0x80, T0, T0); a.vwr(T0, V_PTYPE)
    a.movk(TXBUF, T0); a.vwr(T0, V_PSRC)
    a.call("send"); a.b("idle_loop")

    # ================= subroutines
    # getb: T0 = next received byte; DSP_PD high = link abort (never returns: back to the command loop)
    a.label("getb")
    a.label("gb_loop")
    a.iord(IOIN2, T0); a.andk(PD_BIT, T0, T0); a.bcc("link_abort", NE0(T0))
    a.iord(MS_CH0STAT, T0); a.andk(0x0001, T0, T0); a.bcc("gb_loop", EQ0(T0))
    a.iord(MS_CH0RX, T0); a.andk(0x00FF, T0, T0)
    a.ret()
    a.label("link_abort")
    a.vwk(SP_TOP, SP); a.vwk(SSP_TOP, SSP)                  # (left from inside a call: drop the frames of the stack)
    a.iowk(0x0000, IOOUT1); a.iowk(0x0000, IOOUT2)
    a.label("la_wait"); a.iord(IOIN2, T0); a.andk(PD_BIT, T0, T0); a.bcc("la_wait", NE0(T0))
    a.iord(MS_CH0STAT, T0); a.andk(1, T0, T0); a.bcc("la_clean", EQ0(T0)); a.iord(MS_CH0RX, T0)
    a.label("la_clean")
    a.b("idle_loop")
    # crc_b: T2 = CRC-16/CCITT (poly 1021) updated with the byte T1; uses AC0, T3, AR3
    a.label("crc_b")
    a.mov(T2, AC0); a.sftl(AC0, -8, AC0); a.andk(0x00FF, AC0, T3); a.xor(T1, T3); a.andk(0x00FF, T3, T3)
    a.movk(CRCTAB, AR3); a.add(T3, AR3); a.ld(ind(AR3 - 8, 0), T3)
    a.mov(T2, AC0); a.sftl(AC0, 8, AC0); a.andk(0xFF00, AC0, T2); a.xor(T3, T2)
    a.ret()
    # put16: T0 as two bytes (low first) at *AR2+
    a.label("put16")
    a.andk(0x00FF, T0, T1); a.st(T1, ind(AR2 - 8, 1))
    a.mov(T0, AC0); a.sftl(AC0, -8, AC0); a.andk(0x00FF, AC0, T1); a.st(T1, ind(AR2 - 8, 1))
    a.ret()
    # get16: T0 = two bytes (low first) from *AR2+
    a.label("get16")
    a.ld(ind(AR2 - 8, 1), T1); a.ld(ind(AR2 - 8, 1), T0)
    a.mov(T0, AC0); a.sftl(AC0, 8, AC0); a.andk(0xFF00, AC0, T0); a.or_(T1, T0)
    a.ret()
    # timer_read: T3:T2 = ticks of timer 1 since its start (count-down from FFFFFFFF, inverted); uses T0
    a.label("timer_read")
    a.iord(T1CNT2, T3); a.iord(T1CNT1, T2); a.iord(T1CNT2, T0); a.sub(T3, T0); a.bcc("tr_same", EQ0(T0))
    a.iord(T1CNT2, T3); a.iord(T1CNT1, T2)
    a.label("tr_same")
    a.o("XOR k16, src, dst", k=0xFFFF, FSSS=T2, FDDD=T2); a.o("XOR k16, src, dst", k=0xFFFF, FSSS=T3, FDDD=T3)
    a.ret()
    # timer_start: timer 1 free running, SYSCLK / 2, period FFFFFFFF, auto-reload, no interrupt
    a.label("timer_start")
    a.iowk(0x0000, T1CR); a.iowk(0x0000, T1INSR)
    a.iowk(0xFFFF, T1PRD1); a.iowk(0xFFFF, T1PRD2)
    a.iowk(0x8003, T1CR)
    a.ret()
    # set_clock: T0 = mode (1 = 98.304 MHz, 2 = 122.8 MHz = ICOM's own setting) from CLKIN 12.288 MHz, in ICOM's order
    # [RE 0183e8..01843a, values PICR 2 / PMR 3AF6 at 0x1ff2c]: bypass (CCR2 0), 4 cycles, PLLBYP cleared, PLLRST alone
    # (PCR 4000, powered), PMR, PICR, PODCR 0, PCR 0, ~50 000 cycles in bypass (4 ms lock time, [TRM] 1.4.3.2.5), PLL mode.
    # 1.0 / 1.1 ran 196.608 MHz: above the 175 MHz limit of a 1.3 V core (sprs727 5.2: 175 MHz at 1.3 V, 200 MHz needs 1.4 V; DV1R3V = 1.3 V) - radio run 2 hung
    # in the set-up. Both modes now keep the VCO in 125..625 MHz with PLLIN 4.096 MHz (1.7..6.79 MHz).
    a.label("set_clock")
    a.vwr(T0, V_CLK)
    a.iowk(0x0000, CCR2)
    a.nop(); a.nop(); a.nop(); a.nop()
    a.iord(PCR, T1); a.andk(0x7FFF, T1, T1); a.iowr(T1, PCR)
    a.iowk(0x4000, PCR)                 # PLLRST, powered, not bypassed
    a.addk(-1, T0, T1); a.bcc("sc_m2", NE0(T1))
    a.iowk(CLK_MODES[1][1], PMR); a.b("sc_m")
    a.label("sc_m2")
    a.iowk(CLK_MODES[2][1], PMR)
    a.label("sc_m")
    a.iowk(CLK_MODES[2][0], PICR); a.iowk(0x0000, PODCR)    # RD /3: PLLIN 4.096 MHz; OD 1, OD2 /2
    a.iowk(0x0000, PCR)
    a.vrd(V_BOOT, T1); a.bcc("sc_nm1", EQ0(T1)); a.iowk(0x0000, IOOUT1)     # (start-up: REQ low during the lock wait)
    a.label("sc_nm1")
    a.movk(25, AR4)                     # 25 x 2000 cycles = 50000 cycles = 4.07 ms at 12.288 MHz (bypass)
    a.label("sc_wait"); a.rpt(1998); a.nop(); a.dec(AR4); a.bcc("sc_wait", NE0(AR4))
    a.iowk(0x0001, CCR2)
    a.vrd(V_BOOT, T1); a.bcc("sc_nm2", EQ0(T1)); a.iowk(REQ_BIT, IOOUT1)    # (start-up: REQ high = alive at the PLL clock)
    a.label("sc_nm2")
    a.ret()
    # blink: T0 = code N (never returns): N pulses on REQ (1000 cycles high, 1000 low), then 20000 cycles low, for ever;
    # RDY low. 12.288 MHz: 163 us pulse period, 1.7 ms gap; at the PLL clock 10x faster - the CPU decodes by the gaps.
    a.label("blink")
    a.iowk(0x0000, IOOUT2); a.mov(T0, AR6)
    a.label("bl_burst"); a.mov(AR6, AR7)
    a.label("bl_pulse")
    a.iowk(REQ_BIT, IOOUT1); a.rpt(998); a.nop(); a.iowk(0x0000, IOOUT1); a.rpt(998); a.nop()
    a.dec(AR7); a.bcc("bl_pulse", NE0(AR7))
    a.movk(10, AR7)
    a.label("bl_gap"); a.rpt(1998); a.nop(); a.dec(AR7); a.bcc("bl_gap", NE0(AR7))
    a.b("bl_burst")
    # send: frame A5, V_PTYPE, V_SEQ, len (V_PLEN), payload from V_PSRC, CRC. Preloads A5, raises REQ, feeds each
    # byte when the transmit register is empty; received bytes are read and dropped; REQ low after the last byte left
    a.label("send")
    a.movk(0xFFFF, T2)
    a.vrd(V_PTYPE, T1); a.call("crc_b"); a.vrd(V_SEQ, T1); a.call("crc_b")
    a.vrd(V_PLEN, T1); a.andk(0x00FF, T1, T1); a.call("crc_b")
    a.vrd(V_PLEN, T0); a.mov(T0, AC0); a.sftl(AC0, -8, AC0); a.andk(0x00FF, AC0, T1); a.call("crc_b")
    a.vrd(V_PLEN, AR4); a.vrd(V_PSRC, AR2)
    a.bcc("sc_crc_d", EQ0(AR4))
    a.label("s_crc"); a.ld(ind(AR2 - 8, 1), T1); a.call("crc_b"); a.dec(AR4); a.bcc("s_crc", NE0(AR4))
    a.label("sc_crc_d")
    a.vwr(T2, V_CRC)
    # reply sync A5 5A (1.3): the McSPI slave sends what its shift register took at the END of the previous word, so the first
    # byte the CPU clocks is stale (radio run 3: "00 a5 81 03 28"); the CPU scans for A5 5A (a stale A5 cannot fake both)
    a.iowk(0x00A5, MS_CH0TX)            # first byte waiting in the transmit register
    a.iowk(REQ_BIT, IOOUT1)             # REQ high: the reply is ready
    a.movk(0x5A, T0); a.call("putb")
    a.vrd(V_PTYPE, T0); a.call("putb"); a.vrd(V_SEQ, T0); a.call("putb")
    a.vrd(V_PLEN, T0); a.andk(0x00FF, T0, T0); a.call("putb")
    a.vrd(V_PLEN, T0); a.mov(T0, AC0); a.sftl(AC0, -8, AC0); a.andk(0x00FF, AC0, T0); a.call("putb")
    a.vrd(V_PLEN, AR4); a.vrd(V_PSRC, AR2)
    a.bcc("s_pay_d", EQ0(AR4))
    a.label("s_pay"); a.ld(ind(AR2 - 8, 1), T0); a.call("putb"); a.dec(AR4); a.bcc("s_pay", NE0(AR4))
    a.label("s_pay_d")
    a.vrd(V_CRC, T0); a.andk(0x00FF, T0, T0); a.call("putb")
    a.vrd(V_CRC, T0); a.mov(T0, AC0); a.sftl(AC0, -8, AC0); a.andk(0x00FF, AC0, T0); a.call("putb")
    a.call("tx_wait")                   # the last byte has left the transmit register
    a.iowk(0x0000, IOOUT1)              # REQ low
    a.ret()
    # putb: wait for an empty transmit register (dropping received bytes), then T0 into it; DSP_PD high = abort
    a.label("putb")
    a.call("tx_wait"); a.iowr(T0, MS_CH0TX)
    a.ret()
    a.label("tx_wait")
    a.iord(IOIN2, T1); a.andk(PD_BIT, T1, T1); a.bcc("link_abort", NE0(T1))
    a.iord(MS_CH0STAT, T1); a.andk(0x0001, T1, T3); a.bcc("tw_norx", EQ0(T3)); a.iord(MS_CH0RX, T3)
    a.label("tw_norx")
    a.andk(0x0002, T1, T1); a.bcc("tx_wait", EQ0(T1))
    a.ret()
    # ISRs
    a.label("isr_int0"); a.reti()
    a.label("isr_trap"); a.b("isr_trap")
    a.label("code_end")                 # (then the self-check correction word)

    code = a.resolve()
    vec = bytearray(256)
    for n in range(32):
        tgt = a.labels["start"] if n == 0 else a.labels["isr_int0"] if n == 2 else a.labels["isr_trap"]
        vec[8 * n + 1:8 * n + 4] = tgt.to_bytes(3, "big")
    code = bytes(vec) + code[256:]
    if len(code) & 1: code += b"\x20"           # (NOP byte: whole words)
    s = sum(struct.unpack(">%dH" % (len(code) // 2), code)) & 0xFFFF
    code += struct.pack(">H", (-s) & 0xFFFF)   # correction word: the sum of all code words is 0
    a.code = bytearray(code)
    # data: CRC table
    tab = []
    for i in range(256):
        c = i << 8
        for _ in range(8): c = ((c << 1) ^ 0x1021) & 0xFFFF if c & 0x8000 else (c << 1) & 0xFFFF
        tab.append(c)
    d = Asm(org=CRCTAB * 2); d.raw(struct.pack(">256H", *tab))
    # register-configuration count 1 (one delay entry): SPRABP1A Table 3 gives 1 .. 65535 as the valid range and ICOM's IC553
    # table has 9 entries; a count of 0 (our 1.0 image) may be read as 65536 by the ROM (radio 2026-12-19: no boot)
    img = boot_image([a, d], entry=a.labels["start"], regs=[(0xFFFF, 0x0010)])
    return img, a, d


def crc16(b, c=0xFFFF):
    for x in b:
        c ^= x << 8
        for _ in range(8): c = ((c << 1) ^ 0x1021) & 0xFFFF if c & 0x8000 else (c << 1) & 0xFFFF
    return c


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=os.path.join(os.path.dirname(HERE), "build", "dvdsp"))
    o = ap.parse_args()
    img, a, d = build()
    img, a, d = build(len(a.code) // 2)          # second pass: the self-check knows the length
    os.makedirs(o.out, exist_ok=True)
    open(os.path.join(o.out, "dvapp.bin"), "wb").write(img)
    import zlib
    info = dict(version=VERSION.decode(), bytes=len(img), crc32="%08x" % zlib.crc32(img), entry="%06x" % a.labels["start"],
                code_bytes=len(a.code), labels={k: "%06x" % v for k, v in sorted(a.labels.items(), key=lambda kv: kv[1])},
                rows=sorted(c55asm.ROWS[r][1] for r in ROWS_USED),
                emits=[["%06x" % pc, c55asm.ROWS[r][1], f] for pc, r, f in a.emits])
    json.dump(info, open(os.path.join(o.out, "dvapp.json"), "w"), indent=1)
    print("dvapp.bin %d bytes, crc32 %s, entry %s, code %d bytes" % (len(img), info["crc32"], info["entry"], len(a.code)))
