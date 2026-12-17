#!/usr/bin/env python3
"""Instruction-level tests for the SHARC core (qemu-machine/src/sharc_core.c), run through
tools/sharc/sharc_run --prog. Programs are hand-encoded with the field layouts of the ADI
SHARC Processor Programming Reference rev 2.4, ch. 10 (ISA 48-bit) and the VISA 16/32-bit
forms; expected results follow ch. 11 (compute semantics/flags).

usage: test_core.py [path/to/sharc_run]     (exit 1 on failure)
"""
import os
import struct
import subprocess
import sys
import tempfile

RUN = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), "sharc_run")
ISA_BASE = 0x8C000          # 48-bit block-0 RAM (ISA)
VISA_BASE = 0x124000 + 0x1000  # short-word block-0 RAM (VISA)

# ---- encoders ----------------------------------------------------------------------------
TRUE = 31


def ureg_r(n): return n
def ureg_i(n): return 0x10 | n
def ureg_m(n): return 0x20 | n
def ureg_l(n): return 0x30 | n
def ureg_b(n): return 0x40 | n
MODE1, ASTATX = 0x72, 0x76


def t17(ureg, data):          # ureg = data32
    return (0x0F << 40) | (ureg << 32) | (data & 0xFFFFFFFF)


def t2(cf, cond=TRUE):        # IF cond compute
    return (0x01 << 40) | (cond << 33) | cf


def alu(op, rn, rx, ry=0):    # single-function ALU compute field
    return (op << 12) | (rn << 8) | (rx << 4) | ry


def mul(op, rn, rx, ry):
    return (1 << 20) | (op << 12) | (rn << 8) | (rx << 4) | ry


def shf(op, rn, rx, ry):
    return (2 << 20) | (op << 12) | (rn << 8) | (rx << 4) | ry


def t12(count, end_rel):      # LCNTR = count, DO (PC, rel) UNTIL LCE
    return (0x0C << 40) | ((count & 0xFFFF) << 24) | (end_rel & 0xFFFFFF)


def t8_rel(rel, call=False, cond=TRUE, db=False):
    return (0x07 << 40) | (int(call) << 39) | (cond << 33) | (int(db) << 26) | (rel & 0xFFFFFF)


def t11_rts(cond=TRUE, db=False):
    return (0x0A << 40) | (cond << 33) | (int(db) << 26)


def t1_post(dmi, dmm, dreg, write, cf=0):
    """compute, DM(Ia,Mb) <-> dreg; PM side reading R15 into R15 from I8/M8 (idle)"""
    return (1 << 45) | (int(write) << 44) | (dmi << 41) | (dmm << 38) | (dreg << 33) | \
        (0 << 30) | (0 << 27) | (15 << 23) | cf


def t3(ii, mm, ureg, write, post=True, g=0, cond=TRUE, lw=0):
    return (2 << 45) | (int(post) << 44) | (ii << 41) | (mm << 38) | (cond << 33) | (g << 32) | \
        (int(write) << 31) | (lw << 30) | (ureg << 23)


def t18(bop, sreg, data):      # BIT SET/CLR/TGL/TST/XOR sreg data
    return (0x14 << 40) | (bop << 37) | ((sreg & 15) << 32) | data


IDLE = (0x00 << 40) | (1 << 39)
NOP = 0

# ---- harness ---------------------------------------------------------------------------------


def build(isa=None, visa=None, data=None, entry=None):
    recs = []
    if isa:
        recs.append((48, ISA_BASE, b"".join(struct.pack("<Q", w)[:6] for w in isa)))
    if visa:
        recs.append((16, VISA_BASE, b"".join(struct.pack("<H", p) for p in visa)))
    for addr, words in (data or {}).items():
        recs.append((32, addr, b"".join(struct.pack("<I", w & 0xFFFFFFFF) for w in words)))
    out = b"SHT1" + struct.pack("<I", entry if entry is not None else (ISA_BASE if isa else VISA_BASE))
    for kind, addr, payload in recs:
        n = len(payload) // {48: 6, 16: 2, 32: 4}[kind]
        out += struct.pack("<III", kind, addr, n) + payload
    return out


def run(prog, n=10000):
    with tempfile.NamedTemporaryFile(suffix=".bin", delete=False) as f:
        f.write(prog)
        fn = f.name
    try:
        out = subprocess.run([RUN, "--prog", fn, "-n", str(n), "-q"], capture_output=True, text=True).stdout
    finally:
        os.unlink(fn)
    regs = {}
    for tok in out.split():
        if "=" in tok:
            k, v = tok.split("=", 1)
            try:
                regs[k] = int(v, 16)
            except ValueError:
                pass
    return regs


fails = 0


def check(name, regs, **exp):
    global fails
    bad = {k: (regs.get(k), v) for k, v in exp.items() if regs.get(k) != v}
    if bad:
        fails += 1
        print("FAIL %-28s %s" % (name, " ".join("%s=%s want %08x" % (k, "%08x" % g if g is not None else None, w)
                                                 for k, (g, w) in bad.items())))
    else:
        print("ok   %s" % name)


# ---- tests -----------------------------------------------------------------------------------
# ALU fixed add with carry/overflow flags (PGR 11-2): 0x7fffffff + 1 -> AV, AN; 0xffffffff + 1 -> AZ, AC
r = run(build(isa=[t17(0, 0x7FFFFFFF), t17(1, 1), t2(alu(0x01, 2, 0, 1)), IDLE]))
check("add overflow AV|AN", r, R2=0x80000000, ASTATX=0x6)
r = run(build(isa=[t17(0, 0xFFFFFFFF), t17(1, 1), t2(alu(0x01, 2, 0, 1)), IDLE]))
check("add carry AZ|AC", r, R2=0, ASTATX=0x9)
# ALUSAT: saturate positive overflow to 0x7fffffff
r = run(build(isa=[t18(0, MODE1, 1 << 13), t17(0, 0x7FFFFFFF), t17(1, 1), t2(alu(0x01, 2, 0, 1)), IDLE]))
check("add saturate", r, R2=0x7FFFFFFF)
# subtract borrow: 1 - 2 -> AN, no AC
r = run(build(isa=[t17(0, 1), t17(1, 2), t2(alu(0x02, 2, 0, 1)), IDLE]))
check("sub negative", r, R2=0xFFFFFFFF, ASTATX=0x4)
# COMP + conditional: R3 = 5 if R0 < R1 (LT)
r = run(build(isa=[t17(0, 3), t17(1, 7), t17(3, 0), t17(4, 5), t2(alu(0x0A, 0, 0, 1)),
                   t2(alu(0x21, 3, 4), cond=1), IDLE]))
check("comp + IF LT", r, R3=5)
# float: 1.5 + 2.25 = 3.75, * 2 = 7.5, FIX -> 8 (round to nearest even of 7.5)
f = lambda x: struct.unpack("<I", struct.pack("<f", x))[0]
r = run(build(isa=[t17(0, f(1.5)), t17(1, f(2.25)), t2(alu(0x81, 2, 0, 1)), t17(3, f(2.0)),
                   t2(mul(0x30, 4, 2, 3)), t2(alu(0xC9, 5, 4)), IDLE]))
check("float add/mul/fix", r, R2=f(3.75), R4=f(7.5), R5=8)
# multiplier SSI: -3 * 7 = -21; MRF accumulate (SSI): MRF = MRF + R0*R1 twice -> 42
r = run(build(isa=[t17(0, 0xFFFFFFFD), t17(1, 7), t2(mul(0x70, 2, 0, 1)), t17(0, 3),
                   t2(mul(0xB4, 0, 0, 1)), t2(mul(0xB4, 0, 0, 1)), t2(mul(0x00 | 0x08 - 0x08, 5, 0, 0)), IDLE]))
check("mul SSI + MRF accumulate", r, R2=0xFFFFFFEB, R5=42)
# shifter: LSHIFT 1 BY 4 = 16; ASHIFT -16 BY -2 = -4; FEXT
r = run(build(isa=[t17(0, 1), t17(1, 4), t2(shf(0x00, 2, 0, 1)), t17(3, 0xFFFFFFF0), t17(4, 0xFFFFFFFE),
                   t2(shf(0x04, 5, 3, 4)), IDLE]))
check("lshift/ashift", r, R2=16, R5=0xFFFFFFFC)
# DO loop: LCNTR = 10, R0 += 1 each pass (2-instruction body)
r = run(build(isa=[t17(0, 0), t17(1, 1), t12(10, 2), t2(alu(0x01, 0, 0, 1)), t2(alu(0x01, 2, 2, 1)), IDLE]))
check("do loop 10x", r, R0=10, R2=10)
# circular buffer: B0=0xC0000 L0=3 M0=1, 5 post-modify reads -> I0 wraps to B0+2
r = run(build(isa=[t18(0, MODE1, 1 << 24), t17(ureg_b(0), 0xC0000), t17(ureg_l(0), 3), t17(ureg_m(0), 1),
                   t1_post(0, 0, 2, False), t1_post(0, 0, 2, False), t1_post(0, 0, 2, False),
                   t1_post(0, 0, 2, False), t1_post(0, 0, 2, False), IDLE],
              data={0xC0000: [11, 22, 33]}))
check("circular buffer", r, I0=0xC0002, R2=22)
# CALL / RTS (PC-relative), delayed branch executes both delay slots
r = run(build(isa=[t17(0, 0), t8_rel(4, call=True), t17(1, 1), IDLE, NOP,
                   t11_rts(db=True), t17(0, 7), t17(2, 9), IDLE]))
check("call/rts (db)", r, R0=7, R1=1, R2=9)
# SIMD: PEYEN, S1 = 5 via type 17 broadcast to complementary, R2 = R1 + R1 in both PEs
r = run(build(isa=[t18(0, MODE1, 1 << 21), t17(1, 5), t2(alu(0x01, 2, 1, 1)), IDLE]))
check("SIMD compute", r, R2=10, S2=10)
# VISA: type 17b (R0 = 0x1234), 2c short compute R0 = R0 + R0, 2b compute, idle (22c)
visa = [0x0F80, 0x1234,                       # 17b R0 = 0x1234 (32-bit)
        0xC000 | (0 << 8) | (0 << 4) | 0,      # 2c  R0 = R0 + R0
        0x0F81, 0x0003,                        # 17b R1 = 3
        0xC000 | (0x1 << 8) | (0 << 4) | 1,    # 2c  R0 = R0 - R1
        0x0080 | 0x01, ]                       # 22c IDLE (000 00000 IDL ... bit32=1)
visa[-1] = 0x0081
r = run(build(visa=visa))
check("VISA 17b/2c/22c", r, R0=0x2465, R1=3)
# interrupts: SFT0I via IRPTL write, vector at 0x8C000 + 4*38 sets R5 and RTI
ivt = [NOP] * 0x100
ivt[4 * 38] = t17(5, 0x55)
ivt[4 * 38 + 1] = (0x0B << 40) | (TRUE << 33)     # RTI
prog = ivt + [t18(0, MODE1, 1 << 12), t17(0x7B, 1 << 28 | 3), t18(0, 0x7A, 1 << 28), NOP, t17(6, 0x66), IDLE]
r = run(build(isa=prog, entry=ISA_BASE + 0x100))
check("software interrupt + RTI", r, R5=0x55, R6=0x66)

# type 5b swap R1 <-> S5 in SIMD: only the two named registers change (no implicit S1 <-> R5;
# ADI's cfft at 0x1310a1 relies on it)
def t5_swap(dr, cdr, cond=TRUE):
    return (3 << 45) | (1 << 44) | (1 << 43) | (cdr << 38) | (cond << 33) | (dr << 23)
def t5_ureg(dst, src, cond=TRUE):
    return (3 << 45) | (1 << 44) | ((src >> 2) << 38) | (cond << 33) | ((src & 3) << 31) | (dst << 23)
r = run(build(isa=[t17(1, 0x11), t17(0x51, 0x11), t17(5, 0x99), t17(0x55, 0x55), t18(0, MODE1, 1 << 21),
                   t5_swap(1, 5), IDLE]))
check("SIMD swap R1<->S5", r, R1=0x55, S5=0x11, R5=0x99, S1=0x11)
# LADDR write restores the termination code (CCES dispatcher: PUSH LOOP, LADDR = saved value)
r = run(build(isa=[(0x17 << 40) | (1 << 39), t17(0x66, (15 << 27) | 0x8C010), t5_ureg(0, 0x66), IDLE]))
check("LADDR write keeps term", r, R0=(15 << 27) | 0x8C010)

# LCNTR = 0: the loop runs 2^32 times (PGR 4): after N passes CURLCNTR = 2^32 - N, the code after
# the loop is not reached (the old model skipped the body)
r = run(build(isa=[t17(0, 0), t17(1, 1), t17(5, 0), t12(0, 1), t2(alu(0x01, 0, 0, 1)), t17(5, 0x55), IDLE]),
        n=400)
ok = r.get("R0", 0) > 2 and r.get("R5") == 0 and (r.get("R0", 0) + r.get("CURLCNTR", 1)) % (1 << 32) == 0
check("LCNTR=0 loops 2^32 times", {"ok": int(ok)}, ok=1)
# long-word pairs (PGR 6-9, tables 2-3 / 6-1): the explicit register <-> the even word, its
# neighbour <-> the odd one; R15 (LW) loads R15 = even, R14 = odd
r = run(build(isa=[t17(ureg_i(0), 0xC0010), t17(ureg_m(0), 0), t3(0, 0, 15, False, lw=1), IDLE],
              data={0xC0010: [0x111, 0x222]}))
check("LW load R15: R15 even, R14 odd", r, R15=0x111, R14=0x222)
# DAG registers pair too: DM(I4,M4) = I0 (LW) stores I0 and I1 (ADI context save)
r = run(build(isa=[t17(ureg_i(4), 0xC0020), t17(ureg_m(4), 0), t17(ureg_i(0), 0xAAA), t17(ureg_i(1), 0xBBB),
                   t3(4, 4, ureg_i(0), True, lw=1), t3(4, 4, 2, False, lw=1), IDLE]))
check("LW store I0 saves I0 and I1", r, R2=0xAAA, R3=0xBBB)
# multiplier flags (PGR table 3-5 / ch. 11): MRF = R0 * R1 (SSI) out of the 32-bit format sets MV
# and MOS; SAT clears MV; a fractional underflow sets MU but not the sticky MUS
AS_MV, AS_MU, ST_MOS, ST_MUS = 0x80, 0x100, 0x40, 0x100
r = run(build(isa=[t17(0, 0x10000), t17(1, 0x10000), t2(mul(0x74, 0, 0, 1)), IDLE]))
check("MRF = Rx*Ry overflow: MV, MOS", {"mv": int(bool(r.get("ASTATX", 0) & AS_MV)),
                                        "mos": int(bool(r.get("STKYX", 0) & ST_MOS))}, mv=1, mos=1)
r = run(build(isa=[t17(0, 0x10000), t17(1, 0x10000), t2(mul(0x74, 0, 0, 1)), t2(mul(0x01, 5, 0, 0)), IDLE]))
check("Rn = SAT MRF: saturates, MV cleared", {"r5": r.get("R5", 0), "mv": int(bool(r.get("ASTATX", 0) & AS_MV))},
      r5=0x7FFFFFFF, mv=0)
r = run(build(isa=[t17(0, 1), t17(1, 1), t2(mul(0x78, 2, 0, 1)), IDLE]))
check("fractional underflow: MU, no MUS", {"mu": int(bool(r.get("ASTATX", 0) & AS_MU)),
                                           "mus": int(bool(r.get("STKYX", 0) & ST_MUS))}, mu=1, mus=0)

# IOP (HWR): reset values from appendix B; a chained SPORT DMA starts when the chain pointer is
# written (HWR 3, "Starting Chain Loading"), here after SPCTL0 enabled it with CPSP0A = 0
def t14(ureg, addr, write=False):     # ureg <-> DM(addr32)
    return ((0x10 | int(write)) << 40) | (ureg << 32) | (addr & 0xFFFFFFFF)
r = run(build(isa=[t14(0, 0x1000), t14(1, 0x2430), t14(2, 0x24B9), IDLE]))
check("IOP reset: SPICTL, SRU_CLK0, DAI_PIN_STAT", r, R0=0x400, R1=0x252630C2, R2=0x000FFFFF)
SPCTL_A = 1 | (1 << 18) | (1 << 19) | (1 << 25)          # SPEN_A, SDEN_A, SCHEN_A, transmit
r = run(build(isa=[t17(0, SPCTL_A), t14(0, 0xC00, True), t17(1, 0xC0103), t14(1, 0xC43, True),
                   t14(4, 0xC40), t14(5, 0xC42), IDLE],
              data={0xC0100: [0, 16, 1, 0xC0200]}))     # TCB: next CP, count, modify, index (at CP)
check("chained SPORT DMA starts on the CP write", {"ii": r.get("R4", 0) & ~0xF, "c": int(r.get("R5", 0) > 0)},
      ii=0xC0200, c=1)

# SIMD implicit transfers (PGR tables 4-40..4-44, types 17 / 18 on 9-62 / 9-66)
PEYEN = 1 << 21
# R1 = PX (uncomplemented source): S1 gets the same value (table 4-43)
r = run(build(isa=[t17(0x6B, 0x12345678), t18(0, MODE1, PEYEN), t5_ureg(1, 0x6B), IDLE]))
check("SIMD R1 = PX: S1 gets PX too", r, R1=0x12345678, S1=0x12345678)
# IF EQ R4 <-> S6 with AZx = 1, AZy = 0: R4 <- S6 (PEx), S6 not loaded (PEy) (table 4-40)
r = run(build(isa=[t17(0, 5), t17(1, 5), t17(0x50, 5), t17(0x51, 7), t17(4, 0x44), t17(0x56, 0x66),
                   t18(0, MODE1, PEYEN), t2(alu(0x02, 2, 0, 1)), t5_swap(4, 6, cond=0), IDLE]))
check("SIMD conditional swap per PE", r, R4=0x66, S6=0x66)
# ASTATx = data in SIMD also writes ASTATy (type 17); BIT SET ASTATx also sets ASTATy (type 18)
r = run(build(isa=[t18(0, MODE1, PEYEN), t17(ASTATX, 0x40000), IDLE]))
check("SIMD type 17 ASTATx -> ASTATy", r, ASTATX=0x40000, ASTATY=0x40000)
r = run(build(isa=[t18(0, MODE1, PEYEN), t18(0, ASTATX, 0x40000), IDLE]))
check("SIMD BIT SET ASTATx -> ASTATy", r, ASTATX=0x40000, ASTATY=0x40000)

print("%d failure(s)" % fails)
sys.exit(1 if fails else 0)
