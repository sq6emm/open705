#!/usr/bin/env python3
"""SHARC (ADSP-214xx) disassembler for the ISA and VISA instruction set, in the syntax of the
ADI Programming Reference (rev 2.4, ch. 9-12) and of tools/sharc/sasm.py.

The decode mirrors exec() in qemu-machine/src/sharc_core.c field by field: an instruction is the
48-bit opcode MSB-aligned (a VISA parcel pair / triple sits in bits 47..16 / 47..0), which is what
the core's sharc_fetch() and the debugger's `code` command (QOM /machine/dspdbg) return together
with the length. MAME's disassembler (tools/sharc/mame_dasm) knows only the 2106x ISA, whose
UREG / type 3 / type 5 encodings differ from the 214xx ones, and no VISA.

    dis(op, length, pc)        -> text   (length in PC units: 1 for ISA, 1..3 parcels for VISA)
    sdis.py prog.bin [--from ADDR] [-n N]   an SHT1 file of sasm.py (its 48-bit code records)
    sdis.py --op 0x0f0000001234          one 48-bit ISA word
"""
import argparse
import struct
import sys

COND = ["EQ", "LT", "LE", "AC", "AV", "MV", "MS", "SV", "SZ", "FLAG0_IN", "FLAG1_IN", "FLAG2_IN",
        "FLAG3_IN", "TF", "BM", "NOT LCE", "NE", "GE", "GT", "NOT AC", "NOT AV", "NOT MV", "NOT MS",
        "NOT SV", "NOT SZ", "NOT FLAG0_IN", "NOT FLAG1_IN", "NOT FLAG2_IN", "NOT FLAG3_IN",
        "NOT TF", "NBM", "TRUE"]
TERM = COND[:15] + ["LCE"] + COND[16:31] + ["FOREVER"]
SYS6 = ["FADDR", "DADDR", "?62", "PC", "PCSTK", "PCSTKP", "LADDR", "CURLCNTR", "LCNTR", "EMUCLK",
        "EMUCLK2", "PX", "PX1", "PX2", "TPERIOD", "TCOUNT"]
SYS7 = ["USTAT1", "USTAT2", "MODE1", "MMASK", "MODE2", "FLAGS", "ASTATX", "ASTATY", "STKYX",
        "STKYY", "IRPTL", "IMASK", "IMASKP", "LIRPTL", "USTAT3", "USTAT4"]

ALU = {0x01: "{n} = {x} + {y}", 0x02: "{n} = {x} - {y}", 0x05: "{n} = {x} + {y} + CI",
       0x06: "{n} = {x} - {y} + CI - 1", 0x09: "{n} = ({x} + {y})/2", 0x0A: "COMP({x}, {y})",
       0x0B: "COMPU({x}, {y})", 0x25: "{n} = {x} + CI", 0x26: "{n} = {x} + CI - 1",
       0x29: "{n} = {x} + 1", 0x2A: "{n} = {x} - 1", 0x22: "{n} = -{x}", 0x30: "{n} = ABS {x}",
       0x21: "{n} = PASS {x}", 0x40: "{n} = {x} AND {y}", 0x41: "{n} = {x} OR {y}",
       0x42: "{n} = {x} XOR {y}", 0x43: "{n} = NOT {x}", 0x61: "{n} = MIN({x}, {y})",
       0x62: "{n} = MAX({x}, {y})", 0x63: "{n} = CLIP {x} BY {y}"}
FALU = {0x81: "{N} = {X} + {Y}", 0x82: "{N} = {X} - {Y}", 0x91: "{N} = ABS ({X} + {Y})",
        0x92: "{N} = ABS ({X} - {Y})", 0x89: "{N} = ({X} + {Y})/2", 0x8A: "COMP({X}, {Y})",
        0xA2: "{N} = -{X}", 0xB0: "{N} = ABS {X}", 0xA1: "{N} = PASS {X}", 0xA5: "{N} = RND {X}",
        0xBD: "{N} = SCALB {X} BY {y}", 0xAD: "{n} = MANT {X}", 0xC1: "{n} = LOGB {X}",
        0xC9: "{n} = FIX {X}", 0xCD: "{n} = TRUNC {X}", 0xD9: "{n} = FIX {X} BY {y}",
        0xDD: "{n} = TRUNC {X} BY {y}", 0xCA: "{N} = FLOAT {x}", 0xDA: "{N} = FLOAT {x} BY {y}",
        0xC4: "{N} = RECIPS {X}", 0xC5: "{N} = RSQRTS {X}", 0xE0: "{N} = {X} COPYSIGN {Y}",
        0xE1: "{N} = MIN({X}, {Y})", 0xE2: "{N} = MAX({X}, {Y})", 0xE3: "{N} = CLIP {X} BY {Y}"}
SHIFT = {0x00: "{n} = LSHIFT {x} BY {b}", 0x08: "{n} = {n} OR LSHIFT {x} BY {b}",
         0x01: "{n} = ASHIFT {x} BY {b}", 0x09: "{n} = {n} OR ASHIFT {x} BY {b}",
         0x02: "{n} = ROT {x} BY {b}", 0x30: "{n} = BSET {x} BY {b}", 0x31: "{n} = BCLR {x} BY {b}",
         0x32: "{n} = BTGL {x} BY {b}", 0x33: "BTST {x} BY {b}", 0x10: "{n} = FEXT {x} BY {f}",
         0x12: "{n} = FEXT {x} BY {f} (SE)", 0x11: "{n} = FDEP {x} BY {f}",
         0x13: "{n} = FDEP {x} BY {f} (SE)", 0x19: "{n} = {n} OR FDEP {x} BY {f}",
         0x1B: "{n} = {n} OR FDEP {x} BY {f} (SE)", 0x20: "{n} = EXP {x}", 0x21: "{n} = EXP {x} (EX)",
         0x22: "{n} = LEFTZ {x}", 0x23: "{n} = LEFTO {x}", 0x24: "{n} = FPACK {X}",
         0x25: "{N} = FUNPACK {x}", 0x1F: "BFFWRP = {b}", 0x1C: "{n} = BFFWRP",
         0x1D: "BITDEP {x} BY {b}", 0x14: "{n} = BITEXT {b}", 0x16: "{n} = BITEXT {b} (NU)"}
MRREG = ["MR0F", "MR1F", "MR2F", "?", "MR0B", "MR1B", "MR2B", "?"]


def bits(x, hi, lo):
    return (x >> lo) & ((1 << (hi - lo + 1)) - 1)


def sext(v, n):
    return v - (1 << n) if v & (1 << (n - 1)) else v


def ureg(code):
    g, n = (code >> 4) & 7, code & 15
    if g < 6:
        return "RIMLBS"[g] + str(n)
    return SYS6[n] if g == 6 else SYS7[n]


def hx(v):
    v &= 0xFFFFFFFF
    return "0x%X" % v if v > 9 else str(v)


def shx(v):
    return "-" + hx(-v) if v < 0 else hx(v)


def mulmod(op):
    ys, xs, frac, rnd = (op >> 5) & 1, (op >> 4) & 1, (op >> 3) & 1, op & 1
    return "(%s%s%s%s)" % ("S" if xs else "U", "S" if ys else "U", "F" if frac else "I",
                           "R" if rnd else "")


def mul(op, n, x, y):
    R = lambda k: "R%d" % k     # noqa: E731
    if op == 0x30:
        return "F%d = F%d * F%d" % (n, x, y)
    hi2 = op >> 6
    if hi2 == 0:
        mr = "MRB" if op & 2 else "MRF"
        if op == 0x14:
            return "MRF = 0"
        if op == 0x16:
            return "MRB = 0"
        md = "(%sF)" % ("S" if op & 1 else "U") if op & 8 else "(%sI)" % ("S" if op & 1 else "U")
        if op >> 4 == 0:
            return ("%s = SAT %s %s" % (mr, mr, md)) if op & 4 else "%s = SAT %s %s" % (R(n), mr, md)
        if op >> 4 == 1 and op & 8:
            return ("%s = RND %s %s" % (mr, mr, md)) if op & 4 else "%s = RND %s %s" % (R(n), mr, md)
        return ".mul 0x%02X" % op
    d = (op >> 1) & 3
    m = mulmod(op)
    prod = "%s * %s %s" % (R(x), R(y), m)
    if hi2 == 1:
        return "%s = %s" % (R(n) if d == 0 else ("MRB" if d == 3 else "MRF"), prod)
    acc = "MRB" if d & 1 else "MRF"
    rhs = "%s %s %s" % (acc, "+" if hi2 == 2 else "-", prod)
    return "%s = %s" % (R(n) if d < 2 else acc, rhs)


def compute(cf):
    """23-bit compute field -> text ('' = none)"""
    if cf == 0:
        return ""
    if cf & 0x400000:
        mo = (cf >> 16) & 0x3F
        fm, fa = (cf >> 12) & 15, (cf >> 8) & 15
        xm, ym, xa, ya = (cf >> 6) & 3, ((cf >> 4) & 3) + 4, ((cf >> 2) & 3) + 8, (cf & 3) + 12
        if mo in (0, 1):
            ai, rk = (cf >> 12) & 15, (cf >> 8) & 15
            return ("R%d = %s" % (rk, MRREG[ai & 7])) if mo == 0 else "%s = R%d" % (MRREG[ai & 7], rk)
        if mo >= 0x20:
            fs = (cf >> 16) & 15
            if mo >= 0x30:
                return "F%d = F%d * F%d, F%d = F%d + F%d, F%d = F%d - F%d" % (
                    fm, xm, ym, fa, xa, ya, fs, xa, ya)
            return "R%d = R%d * R%d (SSFR), R%d = R%d + R%d, R%d = R%d - R%d" % (
                fm, xm, ym, fa, xa, ya, fs, xa, ya)
        if mo >= 0x18:
            alu = {0x18: "F%d = F%d + F%d", 0x19: "F%d = F%d - F%d", 0x1A: "F%d = FLOAT R%d BY R%d",
                   0x1B: "R%d = FIX F%d BY R%d", 0x1C: "F%d = (F%d + F%d)/2", 0x1D: "F%d = ABS F%d",
                   0x1E: "F%d = MAX(F%d, F%d)", 0x1F: "F%d = MIN(F%d, F%d)"}[mo]
            a = alu % ((fa, xa) if mo == 0x1D else (fa, xa, ya))
            return "F%d = F%d * F%d, %s" % (fm, xm, ym, a)
        if mo & 3 == 3 or not 1 <= mo >> 2 <= 5:
            return ".compute 0x%06X" % cf
        alu = ["R%d = R%d + R%d", "R%d = R%d - R%d", "R%d = (R%d + R%d)/2"][mo & 3] % (fa, xa, ya)
        mp = {1: "R%d = R%d * R%d (SSFR)" % (fm, xm, ym), 2: "MRF = MRF + R%d * R%d (SSF)" % (xm, ym),
              3: "R%d = MRF + R%d * R%d (SSFR)" % (fm, xm, ym), 4: "MRF = MRF - R%d * R%d (SSF)" % (xm, ym),
              5: "R%d = MRF - R%d * R%d (SSFR)" % (fm, xm, ym)}[mo >> 2]
        return "%s, %s" % (mp, alu)
    cu, op = (cf >> 20) & 3, (cf >> 12) & 0xFF
    n, x, y = (cf >> 8) & 15, (cf >> 4) & 15, cf & 15
    if cu == 0:
        hi = (cf >> 16) & 15
        if hi in (7, 15):
            p = "F" if cf & 0x80000 else "R"
            rs, ra = (cf >> 12) & 15, (cf >> 8) & 15
            return "%s%d = %s%d + %s%d, %s%d = %s%d - %s%d" % (p, ra, p, x, p, y, p, rs, p, x, p, y)
        f = dict(n="R%d" % n, x="R%d" % x, y="R%d" % y, N="F%d" % n, X="F%d" % x, Y="F%d" % y)
        if op in ALU:
            return ALU[op].format(**f)
        if op in FALU:
            return FALU[op].format(**f)
        return ".alu 0x%02X R%d R%d R%d" % (op, n, x, y)
    if cu == 1:
        return mul(op, n, x, y)
    if cu == 2:
        t = SHIFT.get(op >> 2)
        if t is None:
            return ".shift 0x%02X R%d R%d R%d" % (op >> 2, n, x, y)
        return t.format(n="R%d" % n, x="R%d" % x, N="F%d" % n, X="F%d" % x, b="R%d" % y, f="R%d" % y)
    return ""


def shift_imm(op):
    data = ((op >> 8) & 0xFF) | (((op >> 27) & 0xF) << 8)
    sop, n, x = (op >> 16) & 0x3F, (op >> 4) & 15, op & 15
    t = SHIFT.get(sop)
    if t is None:
        return ".shift 0x%02X" % sop
    b = shx(sext(data & 0xFF, 8)) if sop in (0, 1, 2, 8, 9) else hx(data & 0xFF)
    if sop in (0x14, 0x16, 0x1D):
        b = hx(data)
    if sop == 0x1F:
        b = hx(data & 0x7F)
    return t.format(n="R%d" % n, x="R%d" % x, N="F%d" % n, X="F%d" % x, b=b,
                    f="%d:%d" % (data & 0x3F, (data >> 6) & 0x3F))


def cond_pfx(cond):
    return "" if cond == 31 else "IF %s " % COND[cond]


def join(*parts):
    return ", ".join(p for p in parts if p)


def mem(g, a, b, post=True):
    return "%s(%s, %s)" % ("PM" if g else "DM", a, b) if post else "%s(%s, %s)" % ("PM" if g else "DM", b, a)


def move(memtxt, reg, d, lw=False):
    s = ("%s = %s" % (memtxt, reg)) if d else ("%s = %s" % (reg, memtxt))
    return s + (" (LW)" if lw else "")


def dis(op, length=1, pc=0):
    """one instruction: op = 48-bit MSB-aligned opcode, length in PC units, pc its address"""
    visa = 0x100000 <= pc < 0x200000
    top3 = (op >> 45) & 7
    cf = op & 0x7FFFFF
    if visa and length == 2 and ((op >> 16) & 0x7F) == 0x3F:
        cf = 0
    comp = compute(cf)
    rel = lambda v: "0x%X" % ((pc + v) & 0xFFFFFF)     # noqa: E731
    if top3 == 1:
        dmd, dmi, dmm, pmd = bits(op, 44, 44), bits(op, 43, 41), bits(op, 40, 38), bits(op, 37, 37)
        dmr, pmi, pmm, pmr = bits(op, 36, 33), bits(op, 32, 30) + 8, bits(op, 29, 27) + 8, bits(op, 26, 23)
        return join(comp, move("DM(I%d, M%d)" % (dmi, dmm), "R%d" % dmr, dmd),
                    move("PM(I%d, M%d)" % (pmi, pmm), "R%d" % pmr, pmd))
    if top3 == 2:
        u, ii, mm, cond = bits(op, 44, 44), bits(op, 43, 41), bits(op, 40, 38), bits(op, 37, 33)
        g, d, lw, ur = bits(op, 32, 32), bits(op, 31, 31), bits(op, 30, 30), bits(op, 29, 23)
        if g:
            ii += 8
            mm += 8
        return cond_pfx(cond) + join(comp, move(mem(g, "I%d" % ii, "M%d" % mm, u), ureg(ur), d, lw))
    if top3 == 3:
        if not bits(op, 44, 44):
            ii, g, d, u, cond = bits(op, 43, 41), bits(op, 40, 40), bits(op, 39, 39), bits(op, 38, 38), bits(op, 37, 33)
            data = sext(bits(op, 32, 27), 6)
            if g:
                ii += 8
            return cond_pfx(cond) + join(comp, move(mem(g, "I%d" % ii, shx(data), u), "R%d" % bits(op, 26, 23), d))
        cond = bits(op, 37, 33)
        if not bits(op, 43, 43):
            src = (bits(op, 42, 38) << 2) | bits(op, 32, 31)
            return cond_pfx(cond) + join(comp, "%s = %s" % (ureg(bits(op, 29, 23)), ureg(src)))
        return cond_pfx(cond) + join(comp, "R%d <-> S%d" % (bits(op, 26, 23), bits(op, 41, 38)))
    if top3 == 4:
        if not bits(op, 44, 44):
            ii, mm, cond, g, d = bits(op, 43, 41), bits(op, 40, 38), bits(op, 37, 33), bits(op, 32, 32), bits(op, 31, 31)
            if g:
                ii += 8
                mm += 8
            return cond_pfx(cond) + join(shift_imm(op), move(mem(g, "I%d" % ii, "M%d" % mm), "R%d" % bits(op, 26, 23), d))
        if visa and bits(op, 36, 36):
            return move("DM(I%d, M%d)" % (bits(op, 43, 41), bits(op, 40, 38)), "R%d" % bits(op, 35, 32), bits(op, 37, 37))
        if visa and bits(op, 36, 34) == 2:
            ii = bits(op, 43, 41) + (8 if bits(op, 37, 37) else 0)
            return move(mem(bits(op, 37, 37), "I%d" % ii, shx(sext(bits(op, 22, 16), 7)), False),
                        ureg(bits(op, 29, 23)), bits(op, 40, 40), bits(op, 39, 39))
        ii, mm, g = bits(op, 43, 41), bits(op, 40, 38), bits(op, 37, 37)
        data = sext(bits(op, 31, 16), 16) if visa and bits(op, 36, 34) == 1 else op & 0xFFFFFFFF
        if g:
            ii += 8
            mm += 8
        return "%s = %s" % (mem(g, "I%d" % ii, "M%d" % mm), shx(data) if data < 0 else hx(data))
    if top3 == 5:
        g, ii = bits(op, 44, 44), bits(op, 43, 41) + (8 if bits(op, 44, 44) else 0)
        return move(mem(g, "I%d" % ii, shx(sext(op & 0xFFFFFFFF, 32)), False), ureg(bits(op, 38, 32)),
                    bits(op, 40, 40), bits(op, 39, 39))
    if top3 == 6 and visa and not bits(op, 44, 44):
        sc = bits(op, 43, 32)
        o, n, x = (sc >> 8) & 15, (sc >> 4) & 15, sc & 15
        t = ["R{n} = R{n} + R{x}", "R{n} = R{n} - R{x}", "R{n} = PASS R{x}", "COMP(R{n}, R{x})",
             "R{n} = NOT R{x}", "R{n} = R{x} + 1", "R{n} = R{x} - 1", "R{n} = R{n} * R{x} (SSI)",
             "F{n} = F{n} + F{x}", "F{n} = F{n} - F{x}", "F{n} = FLOAT R{x}", "COMP(F{n}, F{x})",
             "R{n} = R{n} AND R{x}", "R{n} = R{n} OR R{x}", "R{n} = R{n} XOR R{x}", "F{n} = F{n} * F{x}"][o]
        return t.format(n=n, x=x)
    if top3 in (6, 7):
        d, dmi, dmm, cond = bits(op, 44, 44), bits(op, 43, 41), bits(op, 40, 38), bits(op, 37, 33)
        tgt = "(M%d, I%d)" % (bits(op, 29, 27) + 8, bits(op, 32, 30) + 8) if top3 == 6 else \
            "(PC, %s) = %s" % (shx(sext(bits(op, 32, 27), 6)), rel(sext(bits(op, 32, 27), 6)))
        return "IF %s JUMP %s, ELSE %s" % (COND[cond], tgt, join(comp, move(
            "DM(I%d, M%d)" % (dmi, dmm), "R%d" % bits(op, 26, 23), d)))
    sub = (op >> 40) & 0x1F
    if 0x10 <= sub <= 0x13:
        g, d, lw, ur = bits(op, 41, 41), bits(op, 40, 40), bits(op, 39, 39), bits(op, 38, 32)
        return move("%s(%s)" % ("PM" if g else "DM", hx(op & 0xFFFFFFFF)), ureg(ur), d, lw)
    if sub == 0:
        if bits(op, 39, 39):
            return "IDLE"
        return "EMUIDLE" if bits(op, 38, 38) else "NOP"
    if sub == 1:
        if visa and bits(op, 39, 39):
            return compute(bits(op, 38, 16)) or "NOP"
        cond = bits(op, 37, 33)
        return cond_pfx(cond) + (comp or "NOP")
    if sub == 2:
        return cond_pfx(bits(op, 37, 33)) + shift_imm(op)
    if sub == 4:
        g, cond, is_, mm, idis = bits(op, 38, 38), bits(op, 37, 33), bits(op, 32, 30), bits(op, 29, 27), bits(op, 26, 24)
        if g:
            is_ += 8
            mm += 8
        idr = (is_ & 8) | ((is_ ^ idis) & 7)
        m = "MODIFY(I%d, M%d)" % (is_, mm) if idr == is_ else "I%d = MODIFY(I%d, M%d)" % (idr, is_, mm)
        return cond_pfx(cond) + join(comp, m)
    if sub in (6, 7, 8, 9):
        b, a, cond, j = bits(op, 39, 39), bits(op, 38, 38), bits(op, 37, 33), bits(op, 26, 26)
        ci = bits(op, 24, 24)
        if sub == 6:
            tgt = "0x%X" % bits(op, 23, 0)
        elif sub == 7:
            tgt = rel(sext(bits(op, 23, 0), 24))
        elif sub == 8:
            tgt = "(M%d, I%d)" % (bits(op, 29, 27) + 8, bits(op, 32, 30) + 8)
        else:
            tgt = "(PC, %s) = %s" % (shx(sext(bits(op, 32, 27), 6)), rel(sext(bits(op, 32, 27), 6)))
        mods = [m for m, on in (("DB", j), ("LA", a), ("CI", ci)) if on]
        s = cond_pfx(cond) + ("CALL " if b else "JUMP ") + tgt + (" (%s)" % ", ".join(mods) if mods else "")
        if sub in (8, 9) and comp:
            e = 0 if visa and length == 2 else bits(op, 25, 25)
            s += (", ELSE " if e else ", ") + comp
        return s
    if sub in (0xA, 0xB):
        if visa and bits(op, 39, 39) and length == 1:
            j, cond, lr, e, c2 = bits(op, 38, 38), bits(op, 37, 33), bits(op, 32, 32), 0, ""
        else:
            cond, j, e, lr, c2 = bits(op, 37, 33), bits(op, 26, 26), bits(op, 25, 25), bits(op, 24, 24), comp
        mods = [m for m, on in (("DB", j), ("LR", lr)) if on]
        s = cond_pfx(cond) + ("RTS" if sub == 0xA else "RTI") + (" (%s)" % ", ".join(mods) if mods else "")
        if c2:
            s += (", ELSE " if e else ", ") + c2
        return s
    if sub in (0xC, 0xD):
        cnt = hx(bits(op, 39, 24)) if sub == 0xC else ureg(bits(op, 38, 32))
        return "LCNTR = %s, DO %s UNTIL LCE" % (cnt, rel(sext(bits(op, 23, 0), 24)))
    if sub == 0xE:
        return "DO %s UNTIL %s" % (rel(sext(bits(op, 23, 0), 24)), TERM[bits(op, 37, 33)])
    if sub == 0xF:
        ur = bits(op, 38, 32)
        data = sext(bits(op, 31, 16), 16) if visa and bits(op, 39, 39) else op & 0xFFFFFFFF
        if data >= 0xFFFF0000:
            data -= 1 << 32                     # small negative constants as such
        return "%s = %s" % (ureg(ur), shx(data) if data < 0 else hx(data))
    if sub == 0x14:
        bop = bits(op, 39, 37)
        name = {0: "SET", 1: "CLR", 2: "TGL", 4: "TST", 5: "XOR"}.get(bop, "?%d" % bop)
        return "BIT %s %s %s" % (name, SYS7[bits(op, 35, 32)], hx(op & 0xFFFFFFFF))
    if sub == 0x16:
        br, g, idis, is_ = bits(op, 39, 39), bits(op, 38, 38), bits(op, 37, 35), bits(op, 34, 32)
        if g:
            is_ += 8
        idr = (is_ & 8) | ((is_ ^ idis) & 7)
        f = "%s(I%d, %s)" % ("BITREV" if br else "MODIFY", is_, shx(sext(op & 0xFFFFFFFF, 32)))
        return f if idr == is_ else "I%d = %s" % (idr, f)
    if sub == 0x17:
        p = [n for b, n in ((39, "PUSH LOOP"), (38, "POP LOOP"), (37, "PUSH STS"), (36, "POP STS"),
                            (35, "PUSH PCSTK"), (34, "POP PCSTK"), (33, "FLUSH CACHE")) if bits(op, b, b)]
        return ", ".join(p) or "NOP"
    if sub == 0x18:
        t = rel(sext(bits(op, 23, 0), 24)) if bits(op, 38, 38) else "0x%X" % bits(op, 23, 0)
        return "CJUMP %s (DB)" % t
    if sub == 0x19:
        return "RFRAME"
    return ".op 0x%012X" % op


def visa_len(p0, p1):
    """length in parcels of the VISA instruction whose first parcels are p0, p1 (as
    sharc_core.c visa_len)"""
    top3, top8, mark32 = p0 >> 13, p0 >> 8, (p1 & 0x7F) == 0x3F
    if top3 in (1, 2, 3):
        return 2 if mark32 else 3
    if top3 == 4:
        if not (p0 >> 12) & 1:
            return 3
        if (p0 >> 4) & 1:
            return 1
        return 2 if (p0 >> 2) & 7 in (1, 2) else 3
    if top3 in (5, 7):
        return 3
    if top3 == 6:
        return 3 if (p0 >> 12) & 1 else 1
    if top8 == 0x00:
        return 1 if p0 & 1 else 3
    if top8 in (0x01, 0x0F):
        return 2 if (p0 >> 7) & 1 else 3
    if top8 in (0x04, 0x08, 0x09):
        return 2 if mark32 else 3
    if top8 in (0x0A, 0x0B):
        return 1 if (p0 >> 7) & 1 else 3
    if top8 == 0x19:
        return 1 if p0 & 1 else 3
    return 3


def visa_walk(parcels, base, start, end):
    """[(pc, len, op)] of the VISA instructions from short address `start` up to `end`, from the
    parcel list `parcels` that starts at `base`"""
    out, pc = [], start
    while pc < end and pc - base + 1 < len(parcels):
        k = pc - base
        p0, p1 = parcels[k], parcels[k + 1]
        n = visa_len(p0, p1)
        p2 = parcels[k + 2] if k + 2 < len(parcels) else 0
        op = (p0 << 32) | ((p1 << 16) if n >= 2 else 0) | (p2 if n >= 3 else 0)
        out.append((pc, n, op))
        pc += n
    return out


def visa_around(parcels, base, pc, before=8):
    """resynchronise backwards: the earliest start in the window whose decode lands exactly on pc
    (VISA has no backward decode); returns the instruction list from there"""
    best = None
    for s in range(max(base, pc - 3 * before), pc + 1):
        seq = visa_walk(parcels, base, s, pc + 1)
        if any(p == pc for p, _, _ in seq):
            n_before = sum(1 for p, _, _ in seq if p < pc)
            if n_before <= before:
                best = s
                break
    return visa_walk(parcels, base, best if best is not None else pc, base + len(parcels) - 3)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("file", nargs="?")
    ap.add_argument("--op", help="one 48-bit ISA word")
    ap.add_argument("--from", dest="start", type=lambda s: int(s, 0))
    ap.add_argument("-n", type=int, default=1 << 30)
    a = ap.parse_args()
    if a.op:
        print(dis(int(a.op, 0), 1, 0x8C100))
        return
    d = open(a.file, "rb").read()
    if d[:4] != b"SHT1":
        sys.exit("sdis: not an SHT1 file of sasm.py")
    p, n = 8, 0
    while p + 12 <= len(d):
        kind, addr, cnt = struct.unpack_from("<III", d, p)
        p += 12
        size = {48: 6, 32: 4, 16: 2}[kind]
        if kind == 48:
            for k in range(cnt):
                w = int.from_bytes(d[p + 6 * k:p + 6 * k + 6], "little")
                if (a.start is None or addr + k >= a.start) and n < a.n:
                    print("%06x  %012x  %s" % (addr + k, w, dis(w, 1, addr + k)))
                    n += 1
        p += size * cnt


if __name__ == "__main__":
    main()
