#!/usr/bin/env python3
"""g21k2sasm.py: assembler output of g21k's cc1 (GCC 2.3.3 for the ADSP-21k, ADI a21000 syntax)
-> source for tools/sharc/sasm.py (ADSP-214xx encodings).

    g21k2sasm.py mod.s [mod2.s ...] -o out.asm --dm 0xC1000 [--map out.map] [--sasm DIR]

Why a source translation and not ADI's asm21k/ld21k: the 2106x and 214xx share the instruction
SET but not all ENCODINGS (universal-register codes of the system registers, type 3/5 layouts),
so a 2106x object file is not 21478 code; and the result here is plain sasm text that can be
.include'd next to hand-written kernels, sharing labels, with no linker and no ADI-origin tool.

What it does:
  * segments: code (/pm seg_pmco) is emitted in place (the including file sets .org); data
    (/dm seg_dmda) is laid out from --dm upwards: every .var becomes '.equ name, ADDR' plus
    '.data ADDR' / '.word ...' (zero-filled when uninitialised: sasm has no bss, and the C rule
    "statics start at 0" is then true without start-up code).
  * names: C names keep their leading underscore; '$' in compiler labels is replaced; symbols that
    are not .global get a module suffix (statics of two modules may share a name). sasm is
    case-insensitive: two C names that differ only in case collide (reported as an error).
  * instructions: rewritten to sasm's spelling where sasm has the form; the forms it lacks are
    emitted as raw words (.op) built here from the same bit layouts sasm.py / sharc_core.c use:
      JUMP (Md, Ic) [(DB)]                 type 9 (indirect, used for returns and switch tables)
      compute, ureg = ureg / IF c ureg=ureg  type 5 with a compute field / a condition
      compute, dreg = DM(imm6, Ia) (and the store)  type 4
      compute, MODIFY(Ia, Mb)              type 7
      Rn = Rx - Ry + CI - 1, Rn = Rx + CI, Rn = Rx + CI - 1   (64-bit arithmetic helpers)
      MRF/Rn multiply-accumulate forms, MRF = 0, Rn = MRxF, MRxF = Rn
      Ra = Rx + Ry, Rs = Rx - Ry           dual add/subtract (fixed and float)
      Rn = FEXT Rx BY b:l (SE)             type 6a, shifter opcode 0x12 (sign-extended field)
    Anything else stops the run with the offending statement (no silent guess).
SPDX-License-Identifier: GPL-2.0-or-later
"""
import argparse
import os
import re
import sys

TOK = re.compile(r"\s*(0x[0-9a-fA-F]+|\d+\.\d*(?:[eE][-+]?\d+)?|\d+|[A-Za-z_.$][\w$.]*|[=+\-*,():/\[\]<>&|~^])")
IGNORE = (".file", ".gcc_compiled", ".def", ".val", ".scl", ".endef", ".type", ".line", ".size",
          ".dim", ".tag", ".ln", ".bf", ".ef", ".bb", ".eb", ".endseg", ".newpage", ".extern",
          ".global")


class ConvError(Exception):
    pass


def tokens(s):
    out, p = [], 0
    s = s.strip()
    while p < len(s):
        m = TOK.match(s, p)
        if not m:
            raise ConvError("cannot tokenise: %r" % s[p:])
        out.append(m.group(1))
        p = m.end()
    return out


def join(toks):
    """tokens -> the spacing sasm's patterns expect ('r0 = r4 * r0 (uui)', 'comp (r2, r4)')"""
    s = " ".join(toks)
    s = s.replace("( ", "(").replace(" )", ")").replace(" ,", ",")
    s = re.sub(r"(=|by|,|\() - (?=\S)", r"\1 -", s)        # unary minus
    s = s.replace(") / 2", ")/2").replace(" : ", ":")
    return s


def split_top(toks, sep=","):
    parts, depth, cur = [], 0, []
    for t in toks:
        depth += (t == "(") - (t == ")")
        if t == sep and depth == 0:
            parts.append(cur)
            cur = []
        else:
            cur.append(t)
    parts.append(cur)
    return parts


class Conv:
    def __init__(self, sasm, dm_base):
        self.sasm = sasm
        self.A = sasm.Asm()
        self.A.pass_no = 1
        self.dp = dm_base
        self.dm_base = dm_base
        self.out = []
        self.map = []
        self.seen = {}
        self.uid = 0

    # ---- names -----------------------------------------------------------------------------
    def name(self, n):
        g = self.rename.get(n)
        if g is not None:
            return g
        return n.replace("$", "_").lower()

    def scan_names(self, stmts, mod):
        """defined symbols; the non-global ones get a module suffix"""
        glob, defs = set(), []
        for seg, labels, toks in stmts:
            defs += labels
            if toks and toks[0] == ".global":
                glob.add(toks[1])
            if toks and toks[0] == ".var":
                defs.append(toks[1])
        self.rename = {}
        for d in defs:
            base = d.replace("$", "_").lower()
            new = base if d in glob else "%s__%s" % (base, mod)
            if self.seen.get(new, d) != d or (d in self.rename):
                raise ConvError("symbol %s defined twice (sasm is case-insensitive)" % d)
            self.seen[new] = d
            self.rename[d] = new

    def expr(self, toks):
        return join([self.name(t) if re.match(r"[A-Za-z_$]", t) else t for t in toks])

    # ---- helpers on sasm -------------------------------------------------------------------
    def is_ureg(self, toks):
        return len(toks) == 1 and self.sasm.ureg(toks[0]) is not None

    def is_mem(self, toks):
        return len(toks) > 1 and toks[0].lower() in ("dm", "pm") and toks[1] == "("

    def compute(self, toks):
        """23-bit compute field: sasm's encoder first, then the forms it lacks"""
        s = join(toks)
        try:
            return self.A.compute(s)
        except self.sasm.AsmError:
            pass
        T = re.sub(r"\s+", " ", s.upper())
        R = r"R(\d+)"
        m = re.fullmatch(R + " = " + R + " - " + R + r" \+ CI - 1", T)
        if m:
            n, x, y = map(int, m.groups())
            return (0x06 << 12) | (n << 8) | (x << 4) | y
        m = re.fullmatch(R + " = " + R + r" \+ CI( - 1)?", T)
        if m:
            return ((0x26 if m.group(3) else 0x25) << 12) | (int(m.group(1)) << 8) | (int(m.group(2)) << 4)
        # multiplier: Rn|MRF|MRB = [MRF|MRB +|-] Rx * Ry (mod)      (PGR ch. 11, sdis.py mul())
        m = re.fullmatch(r"(R\d+|MRF|MRB) = (?:(MRF|MRB|R\d+) ([+-]) )?" + R + r" \* " + R +
                         r" ?\(([SU])([SU])([IF])(R?)\)", T)
        if m:
            dst, acc, sign, x, y, xs, ys, fr, rnd = m.groups()
            if acc and not acc.startswith("MR"):
                raise ConvError("multiply-accumulate needs MRF/MRB as the accumulator: %s" % s)
            mod = ((ys == "S") << 5) | ((xs == "S") << 4) | ((fr == "F") << 3) | (rnd == "R")
            if acc is None:
                d = 0 if dst.startswith("R") else (3 if dst == "MRB" else 2)
                hi2 = 1
            else:
                b = acc == "MRB"
                if dst.startswith("MR") and dst != acc:
                    raise ConvError("accumulator mismatch: %s" % s)
                d = (2 if dst.startswith("MR") else 0) | b
                hi2 = 2 if sign == "+" else 3
            n = int(dst[1:]) if dst.startswith("R") else 0
            op = (hi2 << 6) | mod | (d << 1)
            return (1 << 20) | (op << 12) | (n << 8) | (int(x) << 4) | int(y)
        m = re.fullmatch(r"(MRF|MRB) = 0", T)
        if m:
            return (1 << 20) | ((0x16 if m.group(1) == "MRB" else 0x14) << 12)
        MR = {"MR0F": 0, "MR1F": 1, "MR2F": 2, "MR0B": 4, "MR1B": 5, "MR2B": 6}
        m = re.fullmatch(R + r" = (MR[012][FB])", T)
        if m:
            return 0x400000 | (0 << 16) | (MR[m.group(2)] << 12) | (int(m.group(1)) << 8)
        m = re.fullmatch(r"(MR[012][FB]) = " + R, T)
        if m:
            return 0x400000 | (1 << 16) | (MR[m.group(1)] << 12) | (int(m.group(2)) << 8)
        raise ConvError("compute form not supported: %s" % s)

    def dual(self, a, b):
        """Ra = Rx + Ry, Rs = Rx - Ry (multifunction opcode 0x07 fixed / 0x0F float)"""
        A, B = join(a).upper(), join(b).upper()
        m1 = re.fullmatch(r"([RF])(\d+) = [RF](\d+) \+ [RF](\d+)", A)
        m2 = re.fullmatch(r"([RF])(\d+) = [RF](\d+) - [RF](\d+)", B)
        if not (m1 and m2 and m1.group(3, 4) == m2.group(3, 4) and m1.group(1) == m2.group(1)):
            return None
        op = 0x0F if m1.group(1) == "F" else 0x07
        return 0x400000 | (op << 16) | (int(m2.group(2)) << 12) | (int(m1.group(2)) << 8) | \
            (int(m1.group(3)) << 4) | int(m1.group(4))

    def op(self, w, comment):
        self.emit(".op 0x%012X" % w, comment)

    def emit(self, text, comment=""):
        self.out.append("    %-44s%s" % (text, ("# " + comment) if comment else ""))

    # ---- one instruction -------------------------------------------------------------------
    def insn(self, toks, raw):
        low = [t.lower() for t in toks]
        cond, ctext = 31, ""
        if low[0] == "if":
            n = 3 if low[1] == "not" else 2
            cname = " ".join(low[1:n]).upper()
            if cname not in self.sasm.COND:
                raise ConvError("unknown condition %s" % cname)
            cond, ctext = self.sasm.COND[cname], "IF %s " % cname
            toks, low = toks[n:], low[n:]
        if low == ["nop"]:
            return self.emit("NOP")
        if low[0] in ("jump", "call"):
            db = low[-3:] == ["(", "db", ")"]
            body = toks[1:-3] if db else toks[1:]
            if body[0] != "(" or body[-1] != ")":
                raise ConvError("jump form")
            a, b = split_top(body[1:-1])
            if a[0].lower() == "pc":
                return self.emit("%s%s %s%s" % (ctext, low[0].upper(), self.expr(b), " (DB)" if db else ""))
            mi = [self.sasm.ureg(a[0]), self.sasm.ureg(b[0])]
            md, ic = (mi[0], mi[1]) if mi[0] >> 4 == 2 else (mi[1], mi[0])
            if md >> 4 != 2 or ic >> 4 != 1 or (md & 15) < 8 or (ic & 15) < 8:
                raise ConvError("indirect jump needs (M8-15, I8-15)")
            w = (0x08 << 40) | (int(low[0] == "call") << 39) | (cond << 33) | \
                (((ic & 15) - 8) << 30) | (((md & 15) - 8) << 27) | (int(db) << 26)
            return self.op(w, raw)
        if low[0] == "lcntr":
            # lcntr = N|reg, do LABEL-1 | (pc, K) until lce
            i = low.index("do")
            cnt, tgt = toks[2:i - 1] if low[i - 1] == "," else toks[2:i], toks[i + 1:low.index("until")]
            self.uid += 1
            end = "cc_le_%d" % self.uid
            if tgt[0] == "(":
                here = "cc_do_%d" % self.uid
                self.out.append("%s:" % here)
                self.emit(".equ %s, %s + %s" % (end, here, self.expr(split_top(tgt[1:-1])[1])))
            else:
                self.emit(".equ %s, %s" % (end, self.expr(tgt)))
            return self.emit("LCNTR = %s, DO %s UNTIL LCE" % (self.expr(cnt), end), raw)
        if low[0] == "modify":
            a, b = split_top(toks[2:-1])
            if self.is_ureg(b):
                return self.emit("%s = MODIFY(%s, %s)" % (a[0], a[0], b[0]), raw)
            return self.emit("MODIFY(%s, %s)" % (a[0], self.expr(b)))
        if low[0] == "bit":
            return self.emit("BIT %s %s %s" % (low[1].upper(), low[2].upper(), self.expr(toks[3:])))
        parts = split_top(toks)
        moves, regmoves, comps, mods = [], [], [], []
        for p in parts:
            if p[0].lower() == "modify":
                mods.append(split_top(p[2:-1]))
                continue
            if "=" in p:
                k = p.index("=")
                lhs, rhs = p[:k], p[k + 1:]
                if self.is_mem(lhs) or self.is_mem(rhs):
                    moves.append((lhs, rhs))
                    continue
                if self.is_ureg(lhs) and self.is_ureg(rhs):
                    regmoves.append((lhs[0], rhs[0]))
                    continue
            comps.append(p)
        if len(parts) == 1 and moves:
            if cond != 31:
                raise ConvError("conditional memory move")
            return self.emit(self.expr(parts[0]))
        if len(parts) == 1 and regmoves and cond == 31:
            return self.emit("%s = %s" % regmoves[0])
        if len(parts) == 1 and comps:
            p = parts[0]
            k = p.index("=") if "=" in p else -1
            if k == 1 and self.is_ureg(p[:1]) and \
                    all(t.startswith("_") for t in p[2:] if re.match(r"[A-Za-z$.]", t)):
                if cond != 31:
                    raise ConvError("conditional load of an immediate")
                return self.emit("%s = %s" % (p[0], self.expr(p[2:])))      # immediate / address
            m = re.fullmatch(r"R(\d+) = FEXT R(\d+) BY (\d+):(\d+) \(SE\)", join(p).upper())
            if m:                                                      # type 6a, FEXT (SE): sasm lacks it
                n, x, bit, ln = map(int, m.groups())
                data = (bit & 0x3F) | ((ln & 0x3F) << 6)
                return self.op((0x02 << 40) | (cond << 33) | (((data >> 8) & 0xF) << 27) | (0x12 << 16) |
                               ((data & 0xFF) << 8) | (n << 4) | x, raw)
            try:
                if self.A.shift_imm(join(p), cond) is not None:       # type 6a: shift by a constant
                    return self.emit(ctext + join(p))
            except self.sasm.AsmError:
                pass
            cf = self.compute(p)
            if self.own(p):
                return self.op((0x01 << 40) | (cond << 33) | cf, raw)
            return self.emit(ctext + join(p))
        # combinations
        if len(comps) == 2:
            cf = self.dual(comps[0], comps[1])
            if cf is None:
                cf = self.dual(comps[1], comps[0])
            if cf is None:
                try:
                    cf = self.A.multifunction([join(c) for c in comps])
                except self.sasm.AsmError as e:
                    raise ConvError("multifunction form not supported (%s)" % e)
        elif len(comps) == 1:
            cf = self.compute(comps[0])
        elif not comps:
            cf = 0
        else:
            raise ConvError("too many computes")
        if mods:
            # type 7: compute, MODIFY(Ia, Mb)
            ii, mm = self.sasm.ureg(mods[0][0][0]), self.sasm.ureg(mods[0][1][0])
            if len(mods) > 1 or moves or regmoves or ii is None or mm is None or ii >> 4 != 1 or \
                    mm >> 4 != 2 or ((ii ^ mm) & 8):
                raise ConvError("compute with MODIFY: needs (Ia, Mb) of one DAG and nothing else")
            return self.op((0x04 << 40) | (((ii >> 3) & 1) << 38) | (cond << 33) | ((ii & 7) << 30) |
                           ((mm & 7) << 27) | cf, raw)
        if not regmoves and not moves:
            return self.op((0x01 << 40) | (cond << 33) | cf, raw)
        if len(regmoves) == 1 and not moves:
            dst, src = self.sasm.ureg(regmoves[0][0]), self.sasm.ureg(regmoves[0][1])
            w = (3 << 45) | (1 << 44) | ((src >> 2) << 38) | (cond << 33) | ((src & 3) << 31) | (dst << 23) | cf
            return self.op(w, raw)
        if len(moves) == 1 and not regmoves:
            lhs, rhs = moves[0]
            wr = self.is_mem(lhs)
            mem, reg = (lhs, rhs) if wr else (rhs, lhs)
            a, b = split_top(mem[2:-1]) if len(split_top(mem[2:-1])) == 2 else (None, None)
            if a is None or not self.is_ureg(reg):
                raise ConvError("compute with this memory move")
            ua, ub = self.sasm.ureg(a[0]) if len(a) == 1 else None, self.sasm.ureg(b[0]) if len(b) == 1 else None
            if ua is not None and ub is not None:
                if len(comps) > 1 or self.own(comps[0]) or cond != 31:
                    # type 3 with our compute field: assemble the move with sasm, add the field
                    w = self.A.insn(join(lhs) + " = " + join(rhs), 0)
                    return self.op((w & ~(31 << 33)) | (cond << 33) | cf, raw)
                return self.emit(", ".join(join(p) for p in parts), "")
            # type 4: compute, dreg <-> DM(imm6, Ia)
            ii = ub & 15
            r = self.sasm.ureg(reg[0])
            imm = int(eval(join(a), {"__builtins__": {}}, {}))
            if ub >> 4 != 1 or r >> 4 != 0 or not -32 <= imm <= 31:
                raise ConvError("compute with DM(imm, Ia): needs a data register and -32..31")
            w = (3 << 45) | ((ii & 7) << 41) | ((ii >> 3) << 40) | (int(wr) << 39) | (cond << 33) | \
                ((imm & 63) << 27) | ((r & 15) << 23) | cf
            return self.op(w, raw)
        raise ConvError("combination not supported")

    def own(self, p):
        """True when sasm cannot assemble the compute itself"""
        try:
            self.A.compute(join(p))
            return False
        except self.sasm.AsmError:
            return True

    # ---- data --------------------------------------------------------------------------------
    def var(self, toks, seg, raw):
        if seg != "dm":
            raise ConvError("data in a PM segment is not supported (48-bit words): %s" % raw)
        name, rest = toks[1], toks[2:]
        size = 1
        if rest and rest[0] == "[":
            k = rest.index("]")
            size = int(eval(join(rest[1:k]))) if k > 1 else None
            rest = rest[k + 1:]
        vals = []
        if rest and rest[0] == "=":
            vals = [self.expr(v) for v in split_top(rest[1:])]
        if size is None:
            size = len(vals)
        if len(vals) > size:
            raise ConvError("too many initialisers: %s" % raw)
        n = self.name(name)
        self.emit(".equ %s, 0x%X" % (n, self.dp))
        self.emit(".data 0x%X" % self.dp)
        for k in range(0, len(vals), 8):
            self.emit(".word " + ", ".join(vals[k:k + 8]))
        if size > len(vals):
            self.emit(".zero %d" % (size - len(vals)))
        self.map.append((n, self.dp, size))
        self.dp += size

    # ---- a module ------------------------------------------------------------------------------
    def module(self, path):
        mod = re.sub(r"\W", "_", os.path.splitext(os.path.basename(path))[0]).lower()
        text = "\n".join(line.split("!", 1)[0] for line in open(path).read().splitlines())
        stmts, seg = [], None
        for raw in text.split(";"):
            raw = raw.strip()
            labels = []
            while True:
                m = re.match(r"([A-Za-z_.$][\w$.]*)\s*:\s*", raw)
                if not m:
                    break
                labels.append(m.group(1))
                raw = raw[m.end():]
            m = re.match(r"\.segment\s*/(pm|dm)\s+(\S+)", raw, re.I)
            if m:
                seg = m.group(1).lower()
                raw = ""
            if raw.split(None, 1)[:1] and raw.split(None, 1)[0].lower() in IGNORE and \
                    not raw.lower().startswith(".global"):
                raw = ""
            stmts.append((seg, labels, tokens(raw) if raw else [], raw))
        self.scan_names([(s, l, t) for s, l, t, _ in stmts], mod)
        self.out.append("# ---- module %s (from %s) ----" % (mod, os.path.basename(path)))
        for seg, labels, toks, raw in stmts:
            for lab in labels:
                if seg != "pm":
                    raise ConvError("label %s outside a PM segment" % lab)
                self.out.append("%s:" % self.name(lab))
            if not toks:
                continue
            d = toks[0].lower()
            try:
                if d == ".var":
                    self.var(toks, seg, raw)
                elif d in IGNORE:
                    continue
                elif d.startswith("."):
                    raise ConvError("directive not supported")
                else:
                    if seg != "pm":
                        raise ConvError("instruction outside a PM segment")
                    self.insn([self.name(t) if ("$" in t or t in self.rename) else t for t in toks],
                              re.sub(r"\s+", " ", raw))
            except ConvError as e:
                raise ConvError("%s: '%s': %s" % (path, re.sub(r"\s+", " ", raw), e))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("src", nargs="+")
    ap.add_argument("-o", "--out", required=True)
    ap.add_argument("--dm", required=True, help="first DM address for C data (e.g. 0xC1000)")
    ap.add_argument("--map")
    ap.add_argument("--sasm", default=os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                                   "..", "tools", "sharc"))
    a = ap.parse_args()
    sys.path.insert(0, a.sasm)
    import sasm
    c = Conv(sasm, int(a.dm, 0))
    try:
        for s in a.src:
            c.module(s)
    except ConvError as e:
        sys.exit("g21k2sasm: %s" % e)
    c.out.append(".equ cc_dm_end, 0x%X" % c.dp)
    open(a.out, "w").write("\n".join(c.out) + "\n")
    if a.map:
        open(a.map, "w").write("".join("%s 0x%X %d\n" % m for m in c.map))
    print("g21k2sasm: %d lines, DM 0x%X..0x%X (%d words)" % (len(c.out), c.dm_base, c.dp - 1, c.dp - c.dm_base))


if __name__ == "__main__":
    main()
