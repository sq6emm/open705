#!/usr/bin/env python3
"""Check the DV-DSP program's disassembly (build/dvdsp/dvapp.lst, made by the C55x model's decoder) against what
dsp-dv/dvapp.py meant to emit (dvapp.json "emits"):
  1. no undecodable byte in the code section;
  2. at every address the program emitted an instruction, the decoder sees exactly that row (syntax);
  3. every row used is one that ICOM's TI-compiled DV program uses as well, i.e. an encoding the model has executed
     on real compiler output (counts = uses in that program's linear disassembly, RE statistics, no code).
    python3 dsp-dv/tools/lstcheck.py dvapp.lst dvapp.json"""
import json, sys

VERIFIED = {        # row syntax: uses in ICOM's DV application (705-qemu tools/c55x/app_ops.txt)
    "MOV Smem, dst": 2167, "AMAR Smem, XAdst": 1964, "MOV k4, dst": 1495, "MOV src, dst": 1218, "MOV src, Smem": 1050,
    "MOV K16, dst": 740, "RET": 582, "ADD [src,] dst": 548, "CALL L16": 382, "SUB [src,] dst": 304,
    "ADD K16, [src,] dst": 297, "ADD k4, dst": 226, "BCC L16, cond": 217, "BCLR k4, ST1_55": 204, "BSET k4, ST1_55": 179,
    "SUB k4, dst": 135, "MOV K16, Smem": 130, "AND k16, src, dst": 130, "NOP": 107, "B L16": 102,
    "SFTL ACx, #SHIFTW[, ACy]": 99, "RPT CSR": 53, "OR k16, src, dst": 52, "MOV TAx, CSR": 50, "OR src, dst": 36,
    "XOR src, dst": 20, "MAC[R] ACx, Tx, ACy[, ACy]": 13, "RPT k16": 10, "RETI": 7, "XOR k16, src, dst": 4, "IDLE": 2,
}


def main(lst, js):
    info = json.load(open(js))
    at = {}
    bad = []
    end = int(info["labels"].get("code_end", "ffffff"), 16)
    for ln in open(lst):
        p = ln.rstrip("\n").split("  ")
        if len(p) >= 3 and len(p[0]) == 6:
            try: a = int(p[0], 16)
            except ValueError: continue
            text = "  ".join(p[2:]).strip()
            at[a] = text
            if "(invalid)" in ln and a < end: bad.append("undecodable byte at %06x" % a)
    for pc, syn, f in info["emits"]:
        t = at.get(int(pc, 16))
        if t is None: bad.append("%s: emitted %r, no instruction starts there" % (pc, syn))
        elif not t.startswith(syn): bad.append("%s: emitted %r, decoded %r" % (pc, syn, t))
    for syn in info["rows"]:
        if syn not in VERIFIED: bad.append("row %r is not one ICOM's compiled program uses (unverified encoding)" % syn)
    for b in bad: print("LSTCHECK FAIL", b)
    print("LSTCHECK %s: %d instructions, %d rows" % ("PASS" if not bad else "FAIL", len(info["emits"]), len(info["rows"])))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1], sys.argv[2]))
