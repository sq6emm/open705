#!/usr/bin/env python3
"""Round trip sasm.py -> sdis.py -> sasm.py over the bare-metal test programs and the examples:
every 48-bit word the assembler wrote is disassembled, and the text assembled again must give
the same word (only for the forms sasm.py has; the rest is listed as "no asm"). Exit 1 on a
mismatch. Run in the rza1h-dev container:  python3 -I tools/sharc/sdis_check.py [-v]"""
import glob
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import sasm  # noqa: E402
import sdis  # noqa: E402

verbose = "-v" in sys.argv
files = sorted(glob.glob(os.path.join(HERE, "hwtest", "*.asm")) +
               glob.glob(os.path.join(HERE, "examples", "*.asm")))
total = same = noasm = bad = 0
for fn in files:
    asm = sasm.Asm().run(open(fn).read(), os.path.dirname(fn))
    for addr in sorted(asm.code):
        w = asm.code[addr]
        t = sdis.dis(w, 1, addr)
        total += 1
        a2 = sasm.Asm()
        a2.pass_no = 2
        try:
            w2 = a2.insn(t.replace("(PC, ", "(PC,").split(" = 0x")[0] if "(PC," in t else t, addr)
        except Exception:
            noasm += 1
            if verbose:
                print("no asm  %s %06x %012x  %s" % (os.path.basename(fn), addr, w, t))
            continue
        if w2 == w:
            same += 1
        else:
            bad += 1
            print("MISMATCH %s %06x %012x -> %s -> %012x" % (os.path.basename(fn), addr, w, t, w2))
print("words %d, round trip %d, not assemblable by sasm %d, mismatches %d" % (total, same, noasm, bad))
print("RESULT %s" % ("PASS" if bad == 0 else "FAIL"))
sys.exit(1 if bad else 0)
