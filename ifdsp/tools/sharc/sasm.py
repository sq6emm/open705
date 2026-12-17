#!/usr/bin/env python3
"""Minimal SHARC (ADSP-214xx) assembler for bare-metal test programs: 48-bit ISA instructions
in the forms below, data words, labels; output = the SHT1 load file of tools/sharc/sharc_run
(--prog). Encodings: ADI "SHARC Processor Programming Reference" rev 2.4, ch. 9/10 (instruction
types), ch. 11/12 (compute opcodes), table B-2 (vectors); cross-checked against the decoder in
qemu-machine/src/sharc_core.c (exec()) and the hand encoders of tools/sharc/test_core.py.

    sasm.py prog.asm -o prog.bin [--list]

Syntax (case-insensitive; one statement per line, ';' optional; comments '#' or '//'):
  .org ADDR             next instructions at the 48-bit (normal word) address ADDR
                        (default 0x8C100: block 0 RAM after the interrupt vector table)
  .entry LABEL|ADDR     start address (default: first .org)
  .equ NAME, EXPR       constant
  .data ADDR            following .word go to 32-bit normal-word memory from ADDR
  .word E[, E...]       data words
  .vector N, LABEL      'JUMP LABEL' in IVT slot N (0x8C000 + 4 N), e.g. N = 13 for P2I
  .check NAME, SLOT, EXPECT[, MASK] [@ SOURCE]
                        test expectation (tools/sharc/sharc_hw.py): DM(0xC0000 + SLOT) & MASK
                        must equal EXPECT; SOURCE = evidence tag (HWR, PGR, SM, AK4951, ..)
                        and reference, printed with the check
  .checkrange NAME, SLOT, LO, HI [@ SOURCE]   LO <= DM(0xC0000 + SLOT) <= HI (unsigned)
  .checktx NAME, NET, INDEX, EXPECT [@ SOURCE]
                        the INDEX-th (< 8) word the board net NET (Icom slot sp*2+ch) received
  .checkak NAME, WINDOW, PIN, STAT, LO, HI [@ SOURCE]
                        LO <= STAT <= HI (floats) of an AK4951 output pin (HPL HPR P19 P20) over
                        a sharc_run --akwin window (STAT n rms mean min max, volts)
  .run ARGS             extra sharc_run arguments (-n CYCLES, --wait, --at, --feed, --ak, --ain,
                        --akwin)
  .op EXPR              a raw 48-bit instruction word at the current address
  .half ADDR, P0, ...   16-bit parcels from short-word address ADDR (VISA code, short data)
  .visa ADDR            next instructions are VISA code at short-word address ADDR, each in its
                        48-bit form (three parcels; not types 6 / 10 / 16); .org ends it
  label:                labels (alone or before a statement)

Instructions (cond = EQ LT LE AC AV MV MS SV SZ FLAG0_IN..FLAG3_IN TF BM LCE NE GE GT NOT AC
NOT AV NOT MV NOT MS NOT SV NOT SZ NOT FLAG0_IN..NOT FLAG3_IN NOT TF NBM TRUE FOREVER;
ureg = R0-15 S0-15 I0-15 M0-15 L0-15 B0-15 FADDR DADDR PCSTK PCSTKP LADDR CURLCNTR LCNTR EMUCLK
EMUCLK2 PX PX1 PX2 TPERIOD TCOUNT USTAT1-4 MODE1 MMASK MODE2 FLAGS ASTATX ASTATY STKYX STKYY
IRPTL IMASK IMASKP LIRPTL):
  NOP | IDLE                                          (type 22 / sub 0)
  ureg = EXPR                                         (type 17)
  ureg = ureg2                                        (type 5)
  ureg = DM(EXPR) | DM(EXPR) = ureg  (also PM)        (type 14, absolute address)
  ureg = DM(Ia, Mb) | DM(Ia, Mb) = ureg               (type 3, post-modify; DM(Mb, Ia) pre-modify)
  ureg = DM(EXPR, Ia) | DM(EXPR, Ia) = ureg           (type 15a, Ia + EXPR, no update)
  DM(Ia, Mb) = EXPR                                   (type 16a)
  [IF cond] compute                                   (type 2), compute =
      Rn = Rx + Ry | Rx - Ry | Rx + Ry + CI | Rx AND Ry | Rx OR Ry | Rx XOR Ry | Rx + 1 | Rx - 1
      Rn = PASS Rx | NOT Rx | -Rx | ABS Rx | MIN(Rx, Ry) | MAX(Rx, Ry) | COMP(Rx, Ry)
      Rn = LSHIFT Rx BY Ry | ASHIFT Rx BY Ry | Rn = FIX Fx | Fn = FLOAT Rx
      Fn = Fx + Fy | Fx - Fy | Fx * Fy | Rn = Rx * Ry (SSI)
  [IF cond] JUMP|CALL target [(DB)]                   (type 8, absolute 24-bit)
  [IF cond] RTS|RTI [(DB)]                            (type 11)
  LCNTR = EXPR, DO label UNTIL LCE                    (type 12)
  DO label UNTIL cond                                 (type 13)
  BIT SET|CLR|TGL|TST|XOR sreg EXPR                   (type 18, sreg = USTATx MODE1 ... LIRPTL)
  MODIFY(Ia, EXPR)                                    (type 19)
  Id = MODIFY|BITREV(Is, EXPR) | Id = MODIFY(Is, Mb)  (type 19 / type 7, ADSP-214xx forms)
  moves with a (LW) suffix: DM(EXPR) = R0 (LW), R0 = DM(Ia, Mb) (LW)   (type 14 / 3 forced long word)
  (2026-11-23, for tools/sharc/examples:)
  Fn = 1.5 | -2.5e-3                                  (type 17 with the IEEE single bits)
  Fn = FLOAT Rx BY Ry | Rn = FIX|TRUNC Fx BY Ry | Fn = SCALB Fx BY Ry | Fn = RECIPS|RSQRTS Fx
  Fn = ABS Fx | -Fx | MIN(Fx, Fy) | MAX(Fx, Fy) | CLIP Fx BY Fy | (Fx + Fy)/2 | LOGB / MANT Fx
  Rn = Rx * Ry (SSF) | (SSFR) | (UUI), Rn = ROT Rx BY Ry, Rn = CLIP Rx BY Ry
  Rn = LSHIFT|ASHIFT|ROT|BSET|BCLR|BTGL Rx BY imm, BTST Rx BY imm, Rn = FEXT|FDEP Rx BY b:l  (6a)
  Fm = Fx * Fy, Fa = Fx +|- Fy                        (multifunction, Fx F0-3 / F4-7 x F8-11 / F12-15)
  compute, ureg = DM|PM(Ia, Mb) | DM|PM(Ia, Mb) = ureg   (type 3 with a compute, also IF cond)
  [compute,] Rx = DM(Ia, Mb), Ry = PM(Ic, Md)          (type 1: DAG1 + DAG2, either direction)
  .float F[, F...]      32-bit float data words (after .data)
  .include "file"       text include, relative to the including file
Expressions: Python integer syntax with the defined names (labels, .equ), + - * | & << >> ~.
"""
import argparse
import os
import re
import struct
import sys

COND = {"EQ": 0, "LT": 1, "LE": 2, "AC": 3, "AV": 4, "MV": 5, "MS": 6, "SV": 7, "SZ": 8,
        "FLAG0_IN": 9, "FLAG1_IN": 10, "FLAG2_IN": 11, "FLAG3_IN": 12, "TF": 13, "BM": 14,
        "NOT LCE": 15, "LCE": 15, "NE": 16, "GE": 17, "GT": 18, "NOT AC": 19, "NOT AV": 20,
        "NOT MV": 21, "NOT MS": 22, "NOT SV": 23, "NOT SZ": 24, "NOT FLAG0_IN": 25,
        "NOT FLAG1_IN": 26, "NOT FLAG2_IN": 27, "NOT FLAG3_IN": 28, "NOT TF": 29, "NBM": 30,
        "TRUE": 31, "FOREVER": 31}
# DO UNTIL termination codes: LCE is 15 there (PGR 4, "Loop termination")
SYS6 = {"FADDR": 0, "DADDR": 1, "PC": 3, "PCSTK": 4, "PCSTKP": 5, "LADDR": 6, "CURLCNTR": 7,
        "LCNTR": 8, "EMUCLK": 9, "EMUCLK2": 10, "PX": 11, "PX1": 12, "PX2": 13, "TPERIOD": 14,
        "TCOUNT": 15}
SYS7 = {"USTAT1": 0, "USTAT2": 1, "MODE1": 2, "MMASK": 3, "MODE2": 4, "FLAGS": 5, "ASTATX": 6,
        "ASTATY": 7, "STKYX": 8, "STKYY": 9, "IRPTL": 10, "IMASK": 11, "IMASKP": 12, "LIRPTL": 13,
        "USTAT3": 14, "USTAT4": 15, "ASTAT": 6, "STKY": 8}
GROUP = {"R": 0, "F": 0, "I": 1, "M": 2, "L": 3, "B": 4, "S": 5}
BIT_OP = {"SET": 0, "CLR": 1, "TGL": 2, "TST": 4, "XOR": 5}


class AsmError(Exception):
    pass


# a float literal: digits with a decimal point and / or an exponent (1.5, -0.25, 3e-6, 1.0e3)
FLOAT_RE = re.compile(r"[-+]?(\d+\.\d*|\.\d+|\d+(?=[eE]))([eE][-+]?\d+)?")


def fbits(s):
    """IEEE single-precision bits of a float literal"""
    return struct.unpack("<I", struct.pack("<f", float(s.strip())))[0]


def split_top(s):
    """split at the commas outside parentheses"""
    parts, depth, cur = [], 0, ""
    for ch in s:
        depth += (ch == "(") - (ch == ")")
        if ch == "," and depth == 0:
            parts.append(cur.strip())
            cur = ""
        else:
            cur += ch
    parts.append(cur.strip())
    return parts


def ureg(name):
    n = name.strip().upper()
    if n in SYS6:
        return 0x60 | SYS6[n]
    if n in SYS7:
        return 0x70 | SYS7[n]
    m = re.fullmatch(r"([RFIMLBS])(\d+)", n)
    if m and int(m.group(2)) < 16:
        return (GROUP[m.group(1)] << 4) | int(m.group(2))
    return None


def dreg(name):
    m = re.fullmatch(r"[RF](\d+)", name.strip().upper())
    if not m or int(m.group(1)) > 15:
        raise AsmError("not a data register: %s" % name)
    return int(m.group(1))


def dag(name):
    m = re.fullmatch(r"([IM])(\d+)", name.strip().upper())
    if not m or int(m.group(2)) > 15:
        raise AsmError("not a DAG register: %s" % name)
    return m.group(1), int(m.group(2))


class Asm:
    def __init__(self):
        self.sym = {}
        self.code = {}          # 48-bit address -> word
        self.data = {}          # 32-bit address -> word
        self.checks = []
        self.entry = None
        self.first_org = None

    def ev(self, e):
        e = e.strip().lower()
        try:
            return int(eval(e, {"__builtins__": {}}, dict(self.sym))) & 0xFFFFFFFF
        except NameError as x:
            if self.pass_no == 1:
                return 0
            raise AsmError("undefined: %s" % x)
        except Exception as x:
            raise AsmError("bad expression '%s': %s" % (e, x))

    def isnum(self, e):
        try:
            eval(e.strip().lower(), {"__builtins__": {}}, dict(self.sym))
            return True
        except Exception:
            return False

    def compute(self, s):
        """single-function compute field (23 bits), PGR ch. 11/12 opcode tables"""
        t = re.sub(r"\s+", " ", s.strip().upper())
        m = re.fullmatch(r"COMP ?\((R\d+), ?(R\d+)\)", t)
        if m:
            return (0x0A << 12) | (dreg(m.group(1)) << 4) | dreg(m.group(2))
        m = re.fullmatch(r"COMP ?\((F\d+), ?(F\d+)\)", t)
        if m:
            return (0x8A << 12) | (dreg(m.group(1)) << 4) | dreg(m.group(2))
        m = re.fullmatch(r"([RF]\d+) = (.*)", t)
        if not m:
            raise AsmError("bad compute: %s" % s)
        rn, rhs = m.group(1), m.group(2)
        n = dreg(rn)
        isf = rn.startswith("F")
        pats = [
            (r"(R\d+) \+ (R\d+) \+ CI", 0, 0x05), (r"(R\d+) \+ (R\d+)", 0, 0x01),
            (r"(R\d+) - (R\d+)", 0, 0x02), (r"(R\d+) AND (R\d+)", 0, 0x40),
            (r"(R\d+) OR (R\d+)", 0, 0x41), (r"(R\d+) XOR (R\d+)", 0, 0x42),
            (r"MIN ?\((R\d+), ?(R\d+)\)", 0, 0x61), (r"MAX ?\((R\d+), ?(R\d+)\)", 0, 0x62),
            (r"(F\d+) \+ (F\d+)", 0, 0x81), (r"(F\d+) - (F\d+)", 0, 0x82),
            (r"(F\d+) \* (F\d+)", 1, 0x30), (r"(R\d+) \* (R\d+) \(SSI\)", 1, 0x70),
            (r"LSHIFT (R\d+) BY (R\d+)", 2, 0x00), (r"ASHIFT (R\d+) BY (R\d+)", 2, 0x04),
            # 2026-11-23 (DSP examples): float conversions with a scale, float MIN / MAX / CLIP,
            # averages, fractional multiplies (PGR ch. 11/12 opcode tables, sharc_core.c alu_op /
            # mul_op), checked by tools/sharc/sdis_check.py round trips
            (r"FLOAT (R\d+) BY (R\d+)", 0, 0xDA), (r"FIX (F\d+) BY (R\d+)", 0, 0xD9),
            (r"TRUNC (F\d+) BY (R\d+)", 0, 0xDD), (r"SCALB (F\d+) BY (R\d+)", 0, 0xBD),
            (r"MIN ?\((F\d+), ?(F\d+)\)", 0, 0xE1), (r"MAX ?\((F\d+), ?(F\d+)\)", 0, 0xE2),
            (r"CLIP (F\d+) BY (F\d+)", 0, 0xE3), (r"CLIP (R\d+) BY (R\d+)", 0, 0x63),
            (r"(F\d+) COPYSIGN (F\d+)", 0, 0xE0), (r"\((R\d+) \+ (R\d+)\)/2", 0, 0x09),
            (r"\((F\d+) \+ (F\d+)\)/2", 0, 0x89), (r"ABS \((F\d+) \+ (F\d+)\)", 0, 0x91),
            (r"ABS \((F\d+) - (F\d+)\)", 0, 0x92), (r"ROT (R\d+) BY (R\d+)", 2, 0x08),
            (r"(R\d+) \* (R\d+) \(SSF\)", 1, 0x78), (r"(R\d+) \* (R\d+) \(SSFR\)", 1, 0x79),
            (r"(R\d+) \* (R\d+) \(UUI\)", 1, 0x40),
        ]
        for p, cu, op in pats:
            mm = re.fullmatch(p, rhs)
            if mm:
                return (cu << 20) | (op << 12) | (n << 8) | (dreg(mm.group(1)) << 4) | dreg(mm.group(2))
        pats1 = [(r"(R\d+) \+ 1", 0x29), (r"(R\d+) - 1", 0x2A), (r"PASS (R\d+)", 0x21),
                 (r"NOT (R\d+)", 0x43), (r"-(R\d+)", 0x22), (r"ABS (R\d+)", 0x30),
                 (r"FIX (F\d+)", 0xC9), (r"FLOAT (R\d+)", 0xCA), (r"PASS (F\d+)", 0xA1),
                 (r"ABS (F\d+)", 0xB0), (r"-(F\d+)", 0xA2), (r"RECIPS (F\d+)", 0xC4),
                 (r"RSQRTS (F\d+)", 0xC5), (r"LOGB (F\d+)", 0xC1), (r"MANT (F\d+)", 0xAD),
                 (r"TRUNC (F\d+)", 0xCD), (r"RND (F\d+)", 0xA5)]
        for p, op in pats1:
            mm = re.fullmatch(p, rhs)
            if mm:
                return (op << 12) | (n << 8) | (dreg(mm.group(1)) << 4)
        raise AsmError("unsupported compute: %s" % s)

    def mem_operand(self, t):
        """DM(...) / PM(...) -> (g, kind, a, b): kind 'abs' (a = addr), 'post' / 'pre'
        (a = I, b = M), 'imm' (a = I, b = offset)"""
        m = re.fullmatch(r"(DM|PM)\s*\((.*)\)", t.strip(), re.I)
        if not m:
            return None
        g = 1 if m.group(1).upper() == "PM" else 0
        parts = [x.strip() for x in m.group(2).split(",")]
        if len(parts) == 1:
            return g, "abs", self.ev(parts[0]), None
        a, b = parts
        ra, rb = ureg(a), ureg(b)
        if ra is not None and ra >> 4 == 1 and rb is not None and rb >> 4 == 2:
            return g, "post", ra & 15, rb & 15
        if ra is not None and ra >> 4 == 2 and rb is not None and rb >> 4 == 1:
            return g, "pre", rb & 15, ra & 15
        if rb is not None and rb >> 4 == 1:
            return g, "imm", rb & 15, self.ev(a)
        raise AsmError("bad memory operand %s" % t)

    def move(self, mem, reg, write):
        g, kind, a, b = mem
        lw = 0
        m = re.fullmatch(r"(.*?)\s*\(LW\)", reg.strip(), re.I)    # added back by insn()
        if m:
            reg, lw = m.group(1), 1
            if kind not in ("abs", "post", "pre"):
                raise AsmError("(LW) only with DM(addr) / DM(Ia, Mb) / DM(Mb, Ia)")
        u = ureg(reg)
        if u is None:
            if kind in ("post", "pre") and write:
                ii, mm = a, b
                if (ii >> 3) != (mm >> 3):
                    raise AsmError("I and M from different DAGs")
                return (4 << 45) | (1 << 44) | ((ii & 7) << 41) | ((mm & 7) << 38) | \
                    ((ii >> 3) << 37) | self.ev(reg)
            raise AsmError("bad register %s" % reg)
        d = int(write)
        if kind == "abs":
            return ((0x10 | (g << 1) | d) << 40) | (lw << 39) | (u << 32) | a
        if kind in ("post", "pre"):
            ii, mm = a, b
            if (ii >> 3) != (mm >> 3):
                raise AsmError("I and M from different DAGs")
            post = int(kind == "post")
            # type 3: G selects DAG2 (I8-15/M8-15); PM vs DM follows the DAG
            return (2 << 45) | (post << 44) | ((ii & 7) << 41) | ((mm & 7) << 38) | (31 << 33) | \
                ((ii >> 3) << 32) | (d << 31) | (lw << 30) | (u << 23)
        if kind == "imm":
            ii = a
            return (5 << 45) | ((ii >> 3) << 44) | ((ii & 7) << 41) | (d << 40) | (u << 32) | (b & 0xFFFFFFFF)
        raise AsmError("bad move")

    def multifunction(self, parts):
        """two computes in one instruction: Fm = Fxm * Fym, Fa = Fxa +|- Fya (PGR multifunction
        opcodes 0x18 / 0x19; Fxm R0-3, Fym R4-7, Fxa R8-11, Fya R12-15)"""
        a = [re.sub(r"\s+", " ", p.strip().upper()) for p in parts]
        mm = re.fullmatch(r"F(\d+) = F(\d+) \* F(\d+)", a[0])
        ma = re.fullmatch(r"F(\d+) = F(\d+) ([+-]) F(\d+)", a[1])
        if not (mm and ma):
            raise AsmError("multifunction: only 'Fm = Fx * Fy, Fa = Fx +|- Fy': %s" % ", ".join(parts))
        fm, xm, ym = (int(x) for x in mm.groups())
        fa, xa, ya = int(ma.group(1)), int(ma.group(2)), int(ma.group(4))
        if not (xm < 4 and 4 <= ym < 8 and 8 <= xa < 12 and 12 <= ya < 16 and fm < 16 and fa < 16):
            raise AsmError("multifunction registers: Fxm F0-3, Fym F4-7, Fxa F8-11, Fya F12-15")
        mo = 0x18 if ma.group(3) == "+" else 0x19
        return 0x400000 | (mo << 16) | (fm << 12) | (fa << 8) | (xm << 6) | ((ym - 4) << 4) | \
            ((xa - 8) << 2) | (ya - 12)

    def shift_imm(self, t, cond):
        """Rn = LSHIFT|ASHIFT|ROT|BSET|BCLR|BTGL Rx BY <imm>, BTST Rx BY <imm>,
        Rn = FEXT|FDEP Rx BY bit:len (type 6a, PGR "Shifter Immediate")"""
        T = t.upper()
        m = re.fullmatch(r"(?:(R\d+) = )?(LSHIFT|ASHIFT|ROT|BSET|BCLR|BTGL|BTST|FEXT|FDEP) (R\d+) BY (.+)", T)
        if not m or re.fullmatch(r"R\d+", m.group(4).strip()):
            return None
        sop = {"LSHIFT": 0, "ASHIFT": 1, "ROT": 2, "BSET": 0x30, "BCLR": 0x31, "BTGL": 0x32,
               "BTST": 0x33, "FEXT": 0x10, "FDEP": 0x11}[m.group(2)]
        if (m.group(1) is None) != (sop == 0x33):
            raise AsmError("bad shift: %s" % t)
        arg = t[len(t) - len(m.group(4)):]
        if sop in (0x10, 0x11):
            b, ln = arg.split(":")
            data = (self.ev(b) & 0x3F) | ((self.ev(ln) & 0x3F) << 6)
        else:
            data = self.ev(arg) & 0xFF
        n = dreg(m.group(1)) if m.group(1) else 0
        return (0x02 << 40) | (cond << 33) | (((data >> 8) & 0xF) << 27) | (sop << 16) | \
            ((data & 0xFF) << 8) | (n << 4) | dreg(m.group(3))

    def parallel(self, parts, cond):
        """compute(s) with one or two memory moves in one instruction: type 1 (a DM move on
        DAG1 and a PM move on DAG2, data registers, post-modify), type 3 (one move, any ureg)
        or a compute only (type 2)"""
        moves, comps = [], []
        for p in parts:
            lhs, _, rhs = p.partition("=")
            mem_l, mem_r = self.mem_operand(lhs), self.mem_operand(rhs)
            if mem_l or mem_r:
                moves.append((mem_l or mem_r, (rhs if mem_l else lhs).strip(), bool(mem_l)))
            else:
                comps.append(p)
        if len(comps) > 2 or len(moves) > 2:
            raise AsmError("too many parts: %s" % ", ".join(parts))
        cf = 0
        if len(comps) == 1:
            cf = self.compute(comps[0])
        elif len(comps) == 2:
            cf = self.multifunction(comps)
        if not moves:
            return (0x01 << 40) | (cond << 33) | cf
        if len(moves) == 1:
            (g, kind, a, b), reg, wr = moves[0]
            if kind not in ("post", "pre") or ureg(reg) is None:
                raise AsmError("a compute goes with a register move DM|PM(Ia, Mb) / (Mb, Ia)")
            # type 3: the condition (bits 37..33) and the compute field (22..0)
            return (self.move((g, kind, a, b), reg, wr) & ~(31 << 33)) | (cond << 33) | cf
        if cond != 31:
            raise AsmError("type 1 (two moves) has no condition")
        dm = [x for x in moves if x[0][0] == 0]
        pm = [x for x in moves if x[0][0] == 1]
        if len(dm) != 1 or len(pm) != 1:
            raise AsmError("two moves: one DM(Ia, Mb) (I0-7) and one PM(Ic, Md) (I8-15)")
        (_, dk, di, dmm), dr, dwr = dm[0]
        (_, pk, pi, pmm), pr, pwr = pm[0]
        if dk != "post" or pk != "post" or di > 7 or dmm > 7 or pi < 8 or pmm < 8:
            raise AsmError("type 1: DM(I0-7, M0-7) and PM(I8-15, M8-15), post-modify")
        return (1 << 45) | (int(dwr) << 44) | (di << 41) | (dmm << 38) | (int(pwr) << 37) | \
            (dreg(dr) << 33) | ((pi - 8) << 30) | ((pmm - 8) << 27) | (dreg(pr) << 23) | cf

    def insn(self, s, pc):
        t = re.sub(r"\s+", " ", s.strip())
        T = t.upper()
        if T == "NOP":
            return 0
        if T == "IDLE":
            return 1 << 39
        if T == "FLUSH CACHE":                  # type 20, bit 33 [D PGR 4-86; I ICOM 130d1f 170200000000]
            return 0x170200000000
        cond = 31
        m = re.match(r"IF (NOT \w+|\w+) (.*)", T)
        if m and m.group(1) in COND:
            cond = COND[m.group(1)]
            t = t[len(m.group(0)) - len(m.group(2)):]
            T = t.upper()
        w = self.shift_imm(t, cond)
        if w is not None:
            return w
        parts = split_top(t)
        if len(parts) > 1 and not T.startswith("LCNTR"):
            return self.parallel(parts, cond)
        m = re.fullmatch(r"(JUMP|CALL) (.*?)( \(DB\))?", T)
        if m:
            tgt = self.ev(t[len(m.group(1)) + 1:len(t) - (5 if m.group(3) else 0)])
            return (0x06 << 40) | (int(m.group(1) == "CALL") << 39) | (cond << 33) | \
                (int(bool(m.group(3))) << 26) | (tgt & 0xFFFFFF)
        m = re.fullmatch(r"(RTS|RTI)( \(DB\))?", T)
        if m:
            return ((0x0A if m.group(1) == "RTS" else 0x0B) << 40) | (cond << 33) | (int(bool(m.group(2))) << 26)
        if cond != 31:
            return (0x01 << 40) | (cond << 33) | self.compute(t)
        m = re.fullmatch(r"LCNTR = (.*), DO (\w+) UNTIL LCE", T)
        if m and ureg(m.group(1)) is not None:
            # LCNTR = ureg, DO addr UNTIL LCE (type 12, ureg form)
            end = self.ev(m.group(2).lower())
            return (0x0D << 40) | (ureg(m.group(1)) << 32) | ((end - pc) & 0xFFFFFF)
        if m:
            cnt = self.ev(t[8:t.upper().index(", DO")])
            end = self.ev(m.group(2).lower() if m.group(2).lower() in self.sym else m.group(2))
            return (0x0C << 40) | ((cnt & 0xFFFF) << 24) | ((end - pc) & 0xFFFFFF)
        m = re.fullmatch(r"DO (\w+) UNTIL (NOT \w+|\w+)", T)
        if m:
            end = self.ev(m.group(1).lower())
            return (0x0E << 40) | (COND[m.group(2)] << 33) | ((end - pc) & 0xFFFFFF)
        m = re.fullmatch(r"BIT (SET|CLR|TGL|TST|XOR) (\w+) (.*)", T)
        if m:
            sr = SYS7.get(m.group(2))
            if sr is None:
                raise AsmError("BIT needs a system register: %s" % m.group(2))
            data = self.ev(t[len("BIT ") + len(m.group(1)) + 1 + len(m.group(2)) + 1:])
            return (0x14 << 40) | (BIT_OP[m.group(1)] << 37) | (sr << 32) | data
        m = re.fullmatch(r"MODIFY ?\((I\d+), ?(.*)\)", T)
        if m:
            _, ii = dag(m.group(1))
            return (0x16 << 40) | ((ii >> 3) << 38) | ((ii & 7) << 32) | self.ev(t[t.index(",") + 1:-1])
        # enhanced forms (ADSP-214xx): Id = MODIFY|BITREV(Is, data32) type 19 (bit 39 = BITREV,
        # bits 37-35 = Id XOR Is), Id = MODIFY(Is, Mb) type 7 (bits 26-24 = Id XOR Is, no compute)
        m = re.fullmatch(r"(I\d+) = (MODIFY|BITREV) ?\((I\d+), ?(.*)\)", T)
        if m:
            _, idd = dag(m.group(1))
            _, iis = dag(m.group(3))
            if (idd >> 3) != (iis >> 3):
                raise AsmError("Id and Is from different DAGs")
            arg = t[t.rindex(",") + 1:-1].strip()
            if ureg(arg) is not None and ureg(arg) >> 4 == 2 and m.group(2) == "MODIFY":
                mm = ureg(arg) & 15
                if (mm >> 3) != (iis >> 3):
                    raise AsmError("Is and Mb from different DAGs")
                return (0x04 << 40) | ((iis >> 3) << 38) | (31 << 33) | ((iis & 7) << 30) | \
                    ((mm & 7) << 27) | (((idd ^ iis) & 7) << 24)
            return (0x16 << 40) | (int(m.group(2) == "BITREV") << 39) | ((iis >> 3) << 38) | \
                (((idd ^ iis) & 7) << 35) | ((iis & 7) << 32) | self.ev(arg)
        if "=" in t:
            lws = ""
            m = re.fullmatch(r"(.*?)\s*\(LW\)", t, re.I)
            if m:
                t, lws = m.group(1), " (LW)"
            lhs, rhs = [x.strip() for x in t.split("=", 1)]
            mem = self.mem_operand(lhs)
            if mem:
                return self.move(mem, rhs + lws, True)
            mem = self.mem_operand(rhs)
            if mem:
                return self.move(mem, lhs + lws, False)
            if lws:
                raise AsmError("(LW) needs a memory operand")
            dst = ureg(lhs)
            src = ureg(rhs)
            if dst is not None and src is not None:
                return (3 << 45) | (1 << 44) | ((src >> 2) << 38) | (31 << 33) | ((src & 3) << 31) | (dst << 23)
            try:
                return (0x01 << 40) | (31 << 33) | self.compute(t)
            except AsmError:
                pass
            if dst is not None:
                if FLOAT_RE.fullmatch(rhs.strip()):
                    return (0x0F << 40) | (dst << 32) | fbits(rhs)     # Fn = 0.25 (IEEE single)
                return (0x0F << 40) | (dst << 32) | self.ev(rhs)
        if T.startswith("COMP"):
            return (0x01 << 40) | (31 << 33) | self.compute(t)
        raise AsmError("cannot assemble: %s" % s)

    def expand(self, text, base, depth=0):
        """.include "file" (relative to the including file)"""
        out = []
        for raw in text.splitlines():
            m = re.match(r'\s*\.include\s+"([^"]+)"', raw)
            if not m:
                out.append(raw)
                continue
            if depth > 8:
                raise AsmError(".include nested too deep")
            fn = os.path.join(base, m.group(1))
            out += self.expand(open(fn).read(), os.path.dirname(fn), depth + 1).splitlines()
        return "\n".join(out)

    def run(self, text, base="."):
        text = self.expand(text, base)
        for self.pass_no in (1, 2):
            pc = 0x8C100
            self.visa = False
            dp = None
            self.code, self.data, self.checks, self.runargs = {}, {}, [], []
            self.half = {}
            stmts = []
            for lineno, raw in enumerate(text.splitlines(), 1):
                body = re.split(r"#|//", raw, 1)[0]
                parts = [body] if body.strip().startswith(".") else body.split(";")
                stmts += [(lineno, raw, p) for p in parts]
            for lineno, raw, part in stmts:
                line = part.strip()
                if not line:
                    continue
                try:
                    while True:
                        m = re.match(r"([A-Za-z_]\w*):\s*", line)
                        if not m or line.upper().startswith(("DM(", "PM(")):
                            break
                        if self.pass_no == 1:
                            self.sym[m.group(1).lower()] = pc
                        line = line[m.end():]
                    if not line:
                        continue
                    low = line.lower()
                    if low.startswith(".visa"):
                        # VISA code at short-word address ADDR: each instruction in its 48-bit
                        # form as three parcels (p0 = bits 47..32 at the lowest address)
                        pc = self.ev(line[5:])
                        self.visa = True
                    elif low.startswith(".org"):
                        pc = self.ev(line[4:])
                        self.visa = False
                        if self.first_org is None:
                            self.first_org = pc
                        dp = None
                    elif low.startswith(".entry"):
                        self.entry = self.ev(line[6:].lower())
                    elif low.startswith(".equ"):
                        n, e = line[4:].split(",", 1)
                        self.sym[n.strip().lower()] = self.ev(e)
                    elif low.startswith(".data"):
                        dp = self.ev(line[5:])
                    elif low.startswith(".word"):
                        for e in line[5:].split(","):
                            self.data[dp] = self.ev(e)
                            dp += 1
                    elif low.startswith(".zero"):
                        for _ in range(self.ev(line[5:])):
                            self.data[dp] = 0
                            dp += 1
                    elif low.startswith(".float"):
                        for e in line[6:].split(","):
                            if not FLOAT_RE.fullmatch(e.strip()) and not re.fullmatch(r"[-+]?\d+", e.strip()):
                                raise AsmError("not a float: %s" % e)
                            self.data[dp] = fbits(e)
                            dp += 1
                    elif low.startswith(".vector"):
                        n, lab = line[7:].split(",", 1)
                        slot = 0x8C000 + 4 * self.ev(n)
                        self.code[slot] = (0x06 << 40) | (31 << 33) | (self.ev(lab.lower()) & 0xFFFFFF)
                    elif low.startswith(".op"):
                        # raw 48-bit instruction word (forms the syntax does not cover)
                        self.emit(pc, self.ev(line[3:]) | (self.ev("(" + line[3:] + ") >> 32") << 32))
                        pc += 2 if self.visa else 0
                        pc += 1
                    elif low.startswith(".half"):
                        # .half ADDR, P0, P1, ...: 16-bit parcels at short-word addresses (VISA code)
                        f = [x.strip() for x in line[5:].split(",")]
                        a = self.ev(f[0])
                        for k, e in enumerate(f[1:]):
                            self.half[a + k] = self.ev(e) & 0xFFFF
                    elif low.startswith(".run"):
                        if self.pass_no == 2:
                            self.runargs += line[4:].split()
                    elif low.startswith(".checkak"):
                        # .checkak NAME, WINDOW, PIN, STAT, LO, HI: codec output statistics of a
                        # sharc_run --akwin window (volts; PIN HPL HPR P19 P20, STAT n rms mean min max)
                        body, _, src = line[len(".checkak"):].partition("@")
                        f = [x.strip() for x in body.rsplit(",", 5)]
                        self.checks.append(("ak", f[0], f[1], f[2].upper(), f[3].lower(), float(f[4]),
                                            float(f[5]), src.strip()))
                    elif low.startswith(".checktx") or low.startswith(".checkrange"):
                        kind = "tx" if low.startswith(".checktx") else "range"
                        body, _, src = line[len(".check" + kind):].partition("@")
                        f = [x.strip() for x in body.rsplit(",", 3)]
                        self.checks.append((kind, f[0], self.ev(f[1]), self.ev(f[2]), self.ev(f[3]), src.strip()))
                    elif low.startswith(".check"):
                        body, _, src = line[6:].partition("@")
                        f = [x.strip() for x in body.rsplit(",", 3)]
                        # the name may hold commas: SLOT, EXPECT[, MASK] are the numeric tail
                        if len(f) < 4 or not self.isnum(f[1]):
                            f = [x.strip() for x in body.rsplit(",", 2)]
                        name = f[0]
                        slot, exp = self.ev(f[1]), self.ev(f[2])
                        mask = self.ev(f[3]) if len(f) > 3 else 0xFFFFFFFF
                        self.checks.append(("mem", name, slot, exp, mask, src.strip()))
                    else:
                        # identifiers inside expressions are matched case-insensitively
                        w = self.insn(line, pc)
                        self.emit(pc, w)
                        pc += 2 if self.visa else 0
                        pc += 1
                except AsmError as e:
                    raise AsmError("line %d: %s: %s" % (lineno, raw.strip(), e))
        return self

    def emit(self, pc, w):
        """an instruction word at pc: a 48-bit ISA word, or (.visa) three parcels from short-word
        address pc, MSB first (the 48-bit VISA form; sharc_core.c visa_len gives 3 for the forms
        above except type 6 / 10 / 16, whose VISA encodings differ)"""
        if self.visa:
            for k in range(3):
                self.half[pc + k] = (w >> (32 - 16 * k)) & 0xFFFF
        else:
            self.code[pc] = w

    def binary(self):
        out = b"SHT1"
        entry = self.entry if self.entry is not None else (self.first_org or 0x8C100)
        out += struct.pack("<I", entry)
        # code in runs of consecutive addresses
        for addrs, kind, pack in ((sorted(self.code), 48, lambda w: struct.pack("<Q", w)[:6]),
                                  (sorted(self.data), 32, lambda w: struct.pack("<I", w)),
                                  (sorted(self.half), 16, lambda w: struct.pack("<H", w))):
            src = {48: self.code, 32: self.data, 16: self.half}[kind]
            i = 0
            while i < len(addrs):
                j = i
                while j + 1 < len(addrs) and addrs[j + 1] == addrs[j] + 1:
                    j += 1
                payload = b"".join(pack(src[a]) for a in addrs[i:j + 1])
                out += struct.pack("<III", kind, addrs[i], j - i + 1) + payload
                i = j + 1
        return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("src")
    ap.add_argument("-o", "--out")
    ap.add_argument("--list", action="store_true")
    a = ap.parse_args()
    asm = Asm().run(open(a.src).read(), os.path.dirname(os.path.abspath(a.src)))
    if a.list:
        for addr in sorted(asm.code):
            print("%06x %012x" % (addr, asm.code[addr]))
    if a.out:
        open(a.out, "wb").write(asm.binary())


if __name__ == "__main__":
    try:
        main()
    except AsmError as e:
        sys.exit("sasm: %s" % e)
