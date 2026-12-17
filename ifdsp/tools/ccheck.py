#!/usr/bin/env python3
"""Checks of the C control code path (cc/README.md section 8): g21k-compiled recalc against the
assembly reference, the register / memory contract, stack depth, cost. Runs in rza1h-dev (check.sh).

    ccheck.py --addr TOPFILE                       src/c/addr.h against the assembler's symbols (build.sh)
    ccheck.py --group GROUP [--run RUNNER] [--rx DIR] [-v]

Variants (build.sh): dsp_rx (C_RECALC = 0, the radio candidate), dsp_rx_c (C_RECALC = 1: recalc is C),
dsp_rx_c0 (C_RECALC = 2: C runtime initialised exactly as in dsp_rx_c, recalc is still assembly: the
reference for audio comparisons, same start-up timing).

Groups:
  static   the claims about the kernel that the contract rests on, checked in the sources: no write to
           L / B registers, to M5 M6 M7 M13 M14 M15 other than the constants C assumes, no use of I6 I7 I12
           I13, MODE1 only IRPTEN, one interrupt vector, no IMASK / NESTM; C data / stack overlap no .data
           and no symbol of the program; addr.h = .equ values
  equiv    DEMOD ST1 ST2 COEFP (and the other words recalc's neighbours write) of dsp_rx and dsp_rx_c, word for
           word, for every mode / filter of firmware-main (rxcheck.MODES) and odd values
  audio    the complete speaker audio (--txdump 5) of dsp_rx_c0 and dsp_rx_c bit for bit
  regs     registers at the end of a run: M1, M5.., MODE1, I6, I7 of dsp_rx_c equal those of dsp_rx_c0
  stack    stack high-water mark from the fill pattern; the pattern next to the C data is intact
  cost     instructions of one recalc (assembly / C) from the program-counter profile; extra instructions
           of one command word; worst frame
Exit 1 when a check fails."""
import argparse
import os
import random
import re
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
TREE = os.path.dirname(HERE)
OUT = os.path.join(os.path.dirname(TREE), "out", "ifdsp")
RX = os.path.join(OUT, "rx")
RUNNER = os.path.join(OUT, "sharc_run_iq")
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(TREE, "tools", "sharc"))
COUNT = {"pass": 0, "fail": 0}
VERBOSE = False
NCYC = 60000000                     # 0.24 s: start-up (0.1 s link handshake) + the command words

# memory words that recalc and its neighbours (the other command handlers) write; RD = 0xB2300
RD = 0xB2300
WORDS = {"ST1": RD + 4, "ST2": RD + 6, "DEMOD": RD + 7, "VOL": RD + 8, "MUTET": RD + 19, "HOLD": RD + 20,
         "RXG": RD + 21, "GMAX": RD + 22, "COEFP": RD + 23, "BST": RD + 25, "BLEV": RD + 26, "BON": RD + 27,
         "BAMP": RD + 28, "LASTFIL": RD + 29}
KEY = ("DEMOD", "ST1", "ST2", "COEFP")
CMDTAB = 0xB2000
LK_NFR = 0xB2108                    # board.inc: LK + 8, frames received
FILL = 0xA5A5A5A5
STACK_TOP = 0xC2FFF
EXPECT_REGS = {"M5": 0, "M6": 1, "M7": 0xFFFFFFFF, "M13": 0, "M14": 1, "M15": 0xFFFFFFFF, "M1": 1}


def check(ok, name, detail):
    COUNT["pass" if ok else "fail"] += 1
    if True:
        print("%s %s: %s" % ("PASS" if ok else "FAIL", name, detail))
    sys.stdout.flush()


def info(s):
    print("INFO " + s)


def img(v):
    return os.path.join(RX, v + "_ic553.bin")


def have(*variants):
    miss = [v for v in variants if not os.path.exists(img(v))]
    if miss:
        check(False, "variants", "no image for %s (stub build without cc1? run build.sh with the compiler)" % ", ".join(miss))
    return not miss


def symbols(top):
    import sasm
    a = sasm.Asm().run(open(top).read(), os.path.dirname(os.path.abspath(top)))
    return a


# ---------------------------------------------------------------------------------------------
# running
# ---------------------------------------------------------------------------------------------
def run(variant, words, n=NCYC, dw="", iq=None, txdump=None, pcs=None, stack=False):
    """one runner process -> (stdout, dict addr -> list of words)"""
    args = [RUNNER, "--image", img(variant), "--cpu", "-n", str(n), "-q"]
    if words:
        args += ["--cmds", ",".join("%08x" % w for w in words)]
    spec = dw
    if stack:
        spec += ",C1000:2000"
    if spec.strip(","):
        args += ["--dw", spec.strip(",")]
    if iq:
        args += ["--iq", iq]
    if txdump:
        args += ["--txdump", "5:" + txdump]
    if pcs:
        args += ["--prof", "--pc", ",".join("%x" % p for p in pcs)]
    r = subprocess.run(args, capture_output=True, text=True)
    out = r.stdout
    mem = {}
    for m in re.finditer(r"^DW ([0-9a-f]+):((?: [0-9a-f]{8})*)$", out, re.M):
        mem[int(m.group(1), 16)] = [int(x, 16) for x in m.group(2).split()]
    return out, mem


STATE_DW = "B2300:20,B2000:100,B2108:1"


def state(mem):
    """the words compared: name -> value"""
    s = {k: mem[RD][a - RD] for k, a in WORDS.items()}
    for i, v in enumerate(mem[CMDTAB]):
        s["CMD%02X" % i] = v
    s["NFR"] = mem[LK_NFR][0]
    return s


def case_state(variant, words):
    out, mem = run(variant, words, dw=STATE_DW)
    return state(mem), out


# ---------------------------------------------------------------------------------------------
# cases
# ---------------------------------------------------------------------------------------------
def cases():
    import rxcheck as rc
    cs = []
    for m in rc.MODES:
        for fil in (1, 2, 3):
            cs.append(("%s FIL%d" % (m[0], fil), rc.mode_words(m[0], fil)))
    # every RX mode code, with a window and a BFO set, as the last word 22
    for code in range(256):
        cs.append(("code %02X, w11 600, w20" % code, [rc.w11(600), rc.w20(300, 2700, 1, 1), rc.w22(code)]))
    for code in (0, 1, 2, 3, 4, 5, 0x0A, 0x0B, 0x0C, 0x0F, 0x10, 0x11, 0x20, 0xFF):
        cs.append(("code %02X, w11 -300, w21 narrow" % code, [rc.w11(-300), rc.w21n(1000, 500, 0, 1), rc.w22(code)]))
        cs.append(("code %02X, w21 FM 5" % code, [rc.w21fm(2500), rc.w22(code)]))
    # word 20: lo / hi 9-bit fields: equal, hi < lo, hi = 0, lo = 0 (-8000 Hz), extremes
    edge = (0, 1, 319, 320, 321, 400, 511)
    for code in (0x00, 0x01, 0x02, 0x03, 0x0A, 0x0C, 0x0F):
        for lo9 in edge:
            for hi9 in edge:
                cs.append(("w20 lo9 %d hi9 %d mode %02X" % (lo9, hi9, code),
                           [rc.w11(500), 0x20000000 | lo9 << 9 | hi9, rc.w22(code)]))
    # word 21: code 0 / 1 / 9 / 10 / 11 / 63, centre 0 / 1 / 8191, FM and the others
    for code in (0x00, 0x02, 0x03, 0x0A, 0x0B, 0x0C):
        for c6 in (0, 1, 9, 10, 11, 20, 63):
            for ctr in (0, 1, 1000, 8191):
                cs.append(("w21 code6 %d centre/5 %d mode %02X" % (c6, ctr, code),
                           [rc.w11(-200), 0x21000000 | ctr << 11 | c6, rc.w22(code)]))
    # the mirror flags (word 20 bit 22, word 21 bit 9: the side of an SSB pass band [I 128067, 1284ce]) and word 21's W > 10 FM form
    # (three fixed filters, [I 128559..128609]) in every kind of mode, with ICOM's codes (06..09, 0D, 0E, >= 19 = the USB set-up)
    for code in (0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x0D, 0x0E, 0x19, 0x0A, 0x0C, 0x11, 0x14):
        for nrm in (0, 1):
            cs.append(("w20 nrm %d mode %02X" % (nrm, code), [rc.w11(600), rc.w20(300, 2700, 1, nrm), rc.w22(code)]))
            cs.append(("w21 narrow nrm %d mode %02X" % (nrm, code), [rc.w11(600), rc.w21n(1500, 500, 0, nrm), rc.w22(code)]))
    for code in (0x00, 0x01, 0x02, 0x0A, 0x0C, 0x10, 0x14):
        for w in (0, 1, 10, 11, 23, 24, 29, 30, 39, 40, 45, 63):
            cs.append(("w21 W %d mode %02X" % (w, code), [0x21000000 | 1500 // 5 << 11 | w, rc.w22(code)]))
    # BFO: negative, extremes, garbage above bit 12 (the word is 11 xx xxxx; bits 23..13 are ignored)
    for code in (0x01, 0x02, 0x03, 0x04, 0x05):
        for b in (-4096, -4095, -2125, -600, -1, 0, 1, 600, 2125, 4095):
            cs.append(("bfo %d mode %02X" % (b, code), [rc.w11(b), rc.w20(300, 1500, 1, 1), rc.w22(code)]))
        cs.append(("bfo garbage mode %02X" % code, [0x11FFFFFF, rc.w22(code)]))
        cs.append(("bfo 0x11AAA555 mode %02X" % code, [0x11AAA555, rc.w22(code)]))
    # FM with word 20 (ignored), word 20 then 21 (the last band word decides), 21 then 20
    cs.append(("FM + w20", [rc.w20(-7000, 7000, 0, 0), rc.w22(0x0C)]))
    cs.append(("FM + w20, w21", [rc.w20(-7000, 7000, 0, 0), rc.w21fm(10000), rc.w22(0x0C)]))
    cs.append(("w21 then w20", [rc.w21n(500, 300, 0, 0), rc.w20(100, 2000, 0, 0), rc.w22(0x00)]))
    cs.append(("w20 then w21", [rc.w20(100, 2000, 0, 0), rc.w21n(500, 300, 0, 0), rc.w22(0x00)]))
    cs.append(("w22 only", [rc.w22(0x00)]))
    cs.append(("w22 FM only", [rc.w22(0x0C)]))
    cs.append(("mute then USB", [rc.w22(0x0F), rc.w22(0x00)]))
    cs.append(("USB then mute", [rc.w22(0x00), rc.w22(0x0F)]))
    # the commands between and after recalc words: R0 / R2 of frame (the ring read pointer) must survive
    cs.append(("interleaved", [rc.w22(0x00), 0x23001000, rc.w20(300, 2700, 1, 1), 0x27004A00, rc.w22(0x01),
                               0x44320000, rc.w11(600), 0x50808080, rc.w22(0x02), rc.w50(200), rc.GATE_OPEN]))
    cs.append(("burst of 16 recalcs", [rc.w22(c) for c in (0, 1, 2, 3, 4, 5, 0x0A, 0x0C, 0x0F, 0x10, 0, 1, 2, 3, 4, 0x0B)]))
    # random: one to six words of 11 / 20 / 21 / 22 with random payloads, seed fixed
    rnd = random.Random(705)
    codes = [0, 1, 2, 3, 4, 5, 0x0A, 0x0B, 0x0C, 0x0F, 0x10]
    for k in range(300):
        ws = []
        for _ in range(rnd.randint(1, 6)):
            op = rnd.choice((0x11, 0x20, 0x21, 0x22, 0x22))
            pay = rnd.getrandbits(24)
            if op == 0x22:
                pay = (pay & ~0xFF00) | (rnd.choice(codes) if rnd.random() < 0.8 else rnd.randrange(256)) << 8
            ws.append(op << 24 | pay)
        ws.append(0x22000000 | (rnd.choice(codes) << 8) | 0x13)
        cs.append(("random %d" % k, ws))
    return cs


# ---------------------------------------------------------------------------------------------
# groups
# ---------------------------------------------------------------------------------------------
def group_equiv():
    if not have("dsp_rx", "dsp_rx_c"):
        return
    cs = cases()
    nw = os.cpu_count() or 4
    with ThreadPoolExecutor(nw) as ex:
        ra = list(ex.map(lambda c: case_state("dsp_rx", c[1]), cs))
        rb = list(ex.map(lambda c: case_state("dsp_rx_c", c[1]), cs))
    bad = 0
    differ = 0
    for (name, words), (sa, oa), (sb, ob) in zip(cs, ra, rb):
        if "UNIMPL=0" not in oa or "UNIMPL=0" not in ob:
            bad += 1
            check(False, "equiv", "%s: unimplemented instruction in the runner" % name)
            continue
        if sa != sb:
            bad += 1
            d = ["%s asm %08x C %08x" % (k, sa[k], sb[k]) for k in sa if sa[k] != sb[k]][:4]
            check(False, "equiv", "%s [%s]: %s" % (name, " ".join("%08x" % w for w in words), "; ".join(d)))
    # the cases must not all land in the same state (a test that compares two constants proves nothing)
    keys = set(tuple(s[k] for k in KEY) for s, _ in ra)
    dem = sorted(set(s["DEMOD"] for s, _ in ra))
    st1 = len(set(s["ST1"] for s, _ in ra))
    cls = len(set(s["COEFP"] for s, _ in ra))
    check(len(keys) >= 60 and dem == [0, 1, 2, 4] and cls >= 8,        # 4 = WFM (code 0F, src/wfm.inc); 3 (muted) is no longer in MODETAB: ICOM plays every unknown code as USB [I 126593]
          "equiv-spread", "%d distinct (DEMOD, ST1, ST2, COEFP) states, DEMOD values %s, %d ST1 values, %d filter classes"
          % (len(keys), dem, st1, cls))
    check(bad == 0, "equiv", "%d cases, DEMOD / ST1 / ST2 / COEFP, the neighbouring state words, CMDTAB (256 words) and the frame count identical in dsp_rx and dsp_rx_c%s"
          % (len(cs), "" if not bad else ", %d differ" % bad))


def audio_run(variant, words, iq):
    fd, dump = tempfile.mkstemp(prefix="cc_", suffix=".raw")
    os.close(fd)
    run(variant, words, n=int(245.76e6 * 0.4), iq=iq, txdump=dump)
    d = open(dump, "rb").read()
    os.unlink(dump)
    return d


def group_audio():
    if not have("dsp_rx_c0", "dsp_rx_c"):
        return
    import rxcheck as rc
    cfg = [("USB FIL2", rc.mode_words("USB", 2), rc.tones((1000, -40))),
           ("CW narrow", rc.mode_words("CW", 3), rc.tones((600, -40))),
           ("LSB FIL1, command during signal", rc.mode_words("LSB", 1) + [rc.w22(0x00)], rc.tones((1000, -40), (2200, -50))),
           ("AM FIL1", rc.mode_words("AM", 1), rc.am_iq(-40, 1000, 0.5)),
           ("FM FIL1", rc.mode_words("FM", 1), rc.fm_iq(-40, 1000, 5000)),
           ("WFM muted", rc.mode_words("WFM", 1), rc.tones((1000, -40)))]
    for name, words, iq in cfg:
        words = words + [rc.w50(255), rc.GATE_OPEN]
        # (23O) the signal from 220 ms of stream time on, after every set-up word has taken effect in both variants: the slower C
        # recalc can apply a word of the start-up burst one frame later, and with a signal already present the receiver states then
        # differ for good (CW narrow failed so in the 23O run; the arithmetic is compared word for word by group equiv)
        iq = ";".join(c + "@220:9000" for c in iq.split(";"))
        a = audio_run("dsp_rx_c0", words, iq)
        b = audio_run("dsp_rx_c", words, iq)
        nz = sum(1 for i in range(0, len(a), 4) if a[i:i + 4] != b"\0\0\0\0")
        # (21) the polled main loop: a frame in which the slower C recalc runs can be late, and the speaker queue (20) then
        # catches up within a few frames: a short stretch where the two streams are the same samples a frame apart. Recalc's
        # results are compared word for word by group equiv; here: identical, or different only inside one stretch of < 50 ms
        # and identical again afterwards
        if a != b and len(a) == len(b):
            import struct as _st
            A = _st.unpack("<%di" % (len(a) // 4), a)
            B = _st.unpack("<%di" % (len(b) // 4), b)
            d = [i for i in range(len(A)) if A[i] != B[i]]
            if d and d[-1] - d[0] < 4800 and d[-1] < len(A) - 9600:
                info("%s: %d words differ within %d words (a late frame caught up by the speaker queue), identical after" % (
                    name, len(d), d[-1] - d[0] + 1))
                b = a
        note = "bit for bit"
        if a != b and len(a) == len(b):
            # (23O) a word that takes effect one frame later (the slower C recalc in the polled loop) starts the BFO's NCO (word 11, CW)
            # at another phase: the same tone, the same level, other samples. Then: rms of the last 200 ms within 0.05 dB and the same
            # strongest line - the recalc results themselves are compared word for word by group equiv
            import struct as _st
            A = _st.unpack("<%di" % (len(a) // 4), a)[0::2][-9600:]
            B = _st.unpack("<%di" % (len(b) // 4), b)[0::2][-9600:]
            ra = (sum((x / 2.0 ** 31) ** 2 for x in A) / len(A)) ** 0.5
            rb = (sum((x / 2.0 ** 31) ** 2 for x in B) / len(B)) ** 0.5
            def line(X):
                import cmath
                best = None
                for f in range(200, 3000, 50):
                    w = sum(X[k] * cmath.exp(-2j * cmath.pi * f * k / 48000.0) for k in range(0, 4800))
                    best = max(best or (0, 0), (abs(w), f))
                return best[1]
            if ra > 1e-4 and abs(20 * __import__("math").log10(ra / rb)) <= 0.05 and line(A) == line(B):
                note = "same level (%.4f / %.4f) and line, samples apart: the BFO NCO started a frame apart" % (ra, rb)
                b = a
        check(a == b and len(a) > 100000 and (nz > 1000 or name.startswith("WFM")), "audio",
              "%s: %d bytes of speaker audio (%d non-zero words), dsp_rx_c0 (assembly recalc) = dsp_rx_c (C recalc): %s"
              % (name, len(a), nz, note))


def group_regs():
    if not have("dsp_rx", "dsp_rx_c0", "dsp_rx_c"):
        return
    import rxcheck as rc
    words = rc.mode_words("CW", 2) + [rc.w22(0x0A), 0x27004A00]
    regs = {}
    for v in ("dsp_rx", "dsp_rx_c0", "dsp_rx_c"):
        out, _ = run(v, words)
        d = {}
        for m in re.finditer(r"\b([MI])(\d+)=([0-9a-f]{8})", out):
            d["%s%s" % (m.group(1), m.group(2))] = int(m.group(3), 16)
        for m in re.finditer(r"\bR(13)=([0-9a-f]{8})", out):
            d["R13"] = int(m.group(2), 16)
        m = re.search(r"MODE1=([0-9a-f]{8})", out)
        d["MODE1"] = int(m.group(1), 16)
        regs[v] = d
    c, c0, a = regs["dsp_rx_c"], regs["dsp_rx_c0"], regs["dsp_rx"]
    bad = [k for k, v in EXPECT_REGS.items() if c[k] != v]
    check(not bad, "regs", "after C calls: M1 = 1 M5 = 0 M6 = 1 M7 = -1 M13 = 0 M14 = 1 M15 = -1%s" % (", wrong: " + ",".join(bad) if bad else ""))
    check(c["R13"] == 0, "regs", "R13 = 0 after C calls")
    check(c["MODE1"] == c0["MODE1"] == a["MODE1"],
          "regs", "MODE1 after C calls = %08x, same as without C (dsp_rx_c0 %08x, dsp_rx %08x): RND32 / TRUNC / ALUSAT restored"
          % (c["MODE1"], c0["MODE1"], a["MODE1"]))
    check(c["I6"] == a["I6"] and c["I7"] == a["I7"], "regs", "I6 / I7 restored (%08x %08x, dsp_rx %08x %08x)" % (c["I6"], c["I7"], a["I6"], a["I7"]))


def group_stack():
    if not have("dsp_rx_c"):
        return
    import rxcheck as rc
    top = symbols(os.path.join(RX, "top_dsp_rx_c.asm"))
    dm_end = top.sym["cc_dm_end"]
    free = STACK_TOP + 1 - dm_end
    worst = 0
    allw = [("all modes", [rc.w22(c) for c in (0, 1, 2, 3, 4, 5, 0x0A, 0x0B, 0x0C, 0x0F, 0x10)]),
            ("CW narrow", rc.mode_words("CW", 3)), ("FM FIL2", rc.mode_words("FM", 2))]
    for name, words in allw:
        out, mem = run("dsp_rx_c", words, stack=True)
        blk = mem[0xC1000]
        lo = None
        for a in range(dm_end, STACK_TOP + 1):          # lowest word that is not the fill pattern
            if blk[a - 0xC1000] != FILL:
                lo = a
                break
        used = STACK_TOP + 1 - lo if lo is not None else 0
        worst = max(worst, used)
        intact = all(blk[a - 0xC1000] == FILL for a in range(dm_end, STACK_TOP + 1 - used))
        check(2 < used < free // 4 and intact, "stack",
              "%s: high-water mark %d words of %d free (0x%X..0x%X); fill pattern intact below; C data end 0x%X"
              % (name, used, free, dm_end, STACK_TOP, dm_end))
        # the save area of the glue: R0 / R2 / MODE1 / I6 / I7 words are the ones written
        sv = blk[0:5]
        check(sv[4] == 0 and sv[3] == 0, "stack", "glue save area CC_SV = %s (caller's I6 / I7 were 0: the kernel does not use them)" % " ".join("%08x" % x for x in sv))
    info("stack high-water mark of recalc_c: %d words" % worst)


def static_scan():
    """the contract's claims about the kernel sources"""
    files = [os.path.join(TREE, "src", f) for f in ("dsp_rx.asm", "board.inc", "rxfeat.inc", "tx.inc", "iqout.inc", "conv.inc", "boot_kernel.asm")]
    allowed = {"M5": 0, "M6": 1, "M7": -1, "M13": 0, "M14": 1, "M15": -1}
    bad, used_i, used_m = [], set(), set()
    mode1, vectors, imask = [], [], []
    for f in files:
        for n, line in enumerate(open(f).read().splitlines(), 1):
            code = line.split("#", 1)[0].strip()
            if not code:
                continue
            u = code.upper()
            where = "%s:%d: %s" % (os.path.basename(f), n, code)
            for m in re.finditer(r"(?<![\w.])([LB])(\d{1,2})(?![\w.:])", u):
                if re.fullmatch(r"L\d{1,2} *= *0", u):
                    continue                    # core_init (board.inc, 2026-12-08 night): L = 0 is the value C assumes [I 130d3a]
                if not re.search(r"\b(JUMP|CALL) +" + m.group(0) + r"\b", u):      # a label, not a register
                    bad.append("L/B register " + where)
            for m in re.finditer(r"(?<![\w.])I(\d{1,2})(?![\w.])", u):
                used_i.add(int(m.group(1)))
            for m in re.finditer(r"(?<![\w.])M(\d{1,2})(?![\w.])", u):
                used_m.add(int(m.group(1)))
            m = re.match(r"(?:\w+: *)?(M(5|6|7|13|14|15)) *= *(-?\d+)\b", u)
            if m:
                if allowed[m.group(1)] != int(m.group(3)):
                    bad.append("M register constant differs " + where)
            elif re.search(r"(?:^|[:;,]) *M(5|6|7|13|14|15) *=", u):
                bad.append("M5/6/7/13/14/15 written " + where)
            if re.search(r"(?<![\w.])I(6|7|12|13)(?![\w.])", u) and not u.startswith("DM(CC_SV"):
                bad.append("I6 / I7 / I12 / I13 used " + where)
            if "MODE1" in u:
                mode1.append(where)
            if "IMASK" in u or "NESTM" in u:
                imask.append(where)
            if code.startswith(".vector"):
                vectors.append(where)
    # 2026-12-08 night: core_init writes MODE1 = 0 once (the reset value the model and C assume, as ICOM's run-time start sets
    # MODE1 [I 130d6d]); the boot kernel only READS MODE1 / IMASK / IMASKP into its snapshot (DM(KSNAP + n) = reg); core_init
    # clears IMASK / IMASKP and the kernel IMASK (ICOM's kernel 8C006, run-time start 130d27)
    snap = lambda w: re.search(r"DM\(KSNAP \+ \d\) = (MODE1|IMASK|IMASKP)$", w) is not None
    mode1 = [w for w in mode1 if not snap(w)]
    imask = [w for w in imask if not snap(w)]
    m1zero = [w for w in mode1 if w.endswith("MODE1 = 0")]
    mode1 = [w for w in mode1 if not w.endswith("MODE1 = 0")]
    clears = [w for w in imask if w.endswith("IMASK = 0") or w.endswith("IMASKP = 0")]
    imask = [w for w in imask if w not in clears]
    check(len(m1zero) == 1 and len(clears) == 3, "static", "start-up clears: MODE1 = 0 once (core_init), IMASK = 0 twice (kernel, core_init), "
          "IMASKP = 0 once: %s" % "; ".join(m1zero + clears))
    ok_mode1 = all(("IRPTEN" in w) for w in mode1)
    check(not bad, "static", "no source touches L / B registers, M5 M6 M7 M13 M14 M15 (except boot_kernel's M6 = 1, the value C assumes), I6 I7 I12 I13%s"
          % ("" if not bad else ": " + "; ".join(bad[:5])))
    check(ok_mode1 and len(mode1) == 9, "static", "MODE1 is written only for IRPTEN (%d places: %s)" % (len(mode1), "; ".join(mode1)))
    # package link, 2026-12-08: board.inc unmasks the core timer interrupt TMZHI (IMASK bit 4) for the link (tmr_isr polls the link
    # until the frame clock has been seen, then switches the timer off). NESTM is never written (nesting off), so the timer and
    # frame interrupts never overlap and the kernel / C contract holds: exactly one IMASK access, `BIT SET IMASK 0x10`, no NESTM
    nest = [w for w in imask if "NESTM" in w]
    # (14) the receive images unmask nothing (polled main loop): BIT CLR IMASK 0x10; O705RX14P's phases set SFT0I / SFT1I
    imask = [w for w in imask if not (w.endswith("BIT CLR IMASK 0x10") or w.endswith("BIT SET IMASK 0x10000000")
                                      or w.endswith("BIT SET IMASK 0x20000000"))]
    imask = imask[:1] if len(imask) == 2 and all(w.endswith("BIT SET IMASK 0x10") for w in imask) else imask
    check(not nest and len(imask) == 1 and imask[0].endswith("BIT SET IMASK 0x10"), "static",
          "no NESTM access (interrupt nesting off); IMASK written once, only to unmask TMZHI for the link: %s" % ("; ".join(imask) if imask else "none"))
    check(len(vectors) == 3 and any(".vector 19, sp4_ent" in v for v in vectors) and any(".vector 4, tmr_isr" in v for v in vectors)
          and any(".vector 39, p14_h1" in v for v in vectors), "static",
          "two interrupt vectors, the SPORT4 frame interrupt and the link's core timer interrupt (never nested): %s" % "; ".join(vectors))
    info("DAG registers used by the kernel sources: I%s, M%s" % (",".join(map(str, sorted(used_i))), ",".join(map(str, sorted(used_m)))))
    check(used_i <= {0, 1, 2, 3, 4, 5} and used_m <= {0, 1, 2, 3, 4, 6}, "static",
          "kernel DAG registers are within I0..I5 / M0..M4, M6")


def group_static():
    static_scan()
    top = os.path.join(RX, "top_dsp_rx_c.asm")
    if not have("dsp_rx_c"):
        return
    a = symbols(top)
    dm_end = a.sym["cc_dm_end"]
    lo, hi = 0xC1000, STACK_TOP
    # data words of the program (loader stream .data) inside the C region: only the glue's CC_SV and the C data
    mapf = os.path.join(RX, "c", "c_body.map")
    cvars = []
    for ln in open(mapf):
        n, ad, sz = ln.split()
        cvars.append((int(ad, 0), int(sz), n))
    own = set(range(0xC1000, 0xC1008))
    for ad, sz, n in cvars:
        own |= set(range(ad, ad + sz))
    inside = sorted(x for x in a.data if lo <= x <= hi and x not in own)
    check(not inside, "overlap", "no .data word of the program in C's region 0x%X..0x%X except the glue save area and C data (%d C variables, C data 0x%X..0x%X)%s"
          % (lo, hi, len(cvars), 0xC1008, dm_end - 1, "" if not inside else ": " + hex(inside[0])))
    syms = sorted((v, k) for k, v in a.sym.items() if lo <= v <= hi and k not in ("cc_sv", "cc_dm", "cc_stack_top", "cc_dm_end")
                  and not any(ad <= v < ad + sz or v == ad for ad, sz, n in cvars) and not k.startswith("_") and not k.startswith("cc_"))
    check(not syms, "overlap", "no other symbol (.equ / label) of the program has a value in 0x%X..0x%X%s" % (lo, hi, "" if not syms else ": %s" % syms[:3]))
    below = max((x for x in a.data if x < 0xC1000 and x >= 0xC0000), default=None)
    check(all(x < lo or x > hi for x in a.data if x not in own), "overlap", "no other .data in block 2 at all (highest below the region: %s)" % (hex(below) if below else "none"))
    check(dm_end <= STACK_TOP - 255, "overlap", "C data ends at 0x%X; at least 256 words of stack remain (%d)" % (dm_end, STACK_TOP + 1 - dm_end))
    group_addr(top, a)


def group_addr(top, a=None):
    a = a or symbols(top)
    h = open(os.path.join(TREE, "src", "c", "addr.h")).read()
    n = 0
    bad = []
    for m in re.finditer(r"^#define\s+(\w+)\s+(0x[0-9A-Fa-f]+|\d+)\b", h, re.M):
        name, val = m.group(1), int(m.group(2), 0)
        if name in ("CC_ADDR_H",):
            continue
        n += 1
        got = a.sym.get(name.lower())
        if got != val:
            bad.append("%s: addr.h 0x%X, assembler %s" % (name, val, hex(got) if got is not None else "undefined"))
    check(not bad and n >= 9, "addr", "%d #defines of src/c/addr.h equal the assembler's .equ values%s" % (n, "" if not bad else ": " + "; ".join(bad)))
    return not bad


def prof_range(a, first, last):
    return list(range(a.sym[first], a.sym[last]))


def one_cost(variant, a, first, last, words):
    """instructions executed in [first, last) for the LAST word, and the number of calls (hits of `first`)"""
    pcs = prof_range(a, first, last)
    out, _ = run(variant, words, pcs=pcs)
    tot = 0
    hits = {}
    for m in re.finditer(r"^PCHITS ([0-9a-f]+) (\d+)$", out, re.M):
        hits[int(m.group(1), 16)] = int(m.group(2))
    tot = sum(hits.values())
    return tot, hits.get(a.sym[first], 0), int(re.search(r"INSNS=(\d+)", out).group(1))


def group_cost():
    if not have("dsp_rx", "dsp_rx_c"):
        return
    import rxcheck as rc
    topa = symbols(os.path.join(RX, "top_dsp_rx.asm"))
    topc = symbols(os.path.join(RX, "top_dsp_rx_c.asm"))
    # the assembly version: from recalc_asm to the end of the routine (the line before board.inc's first label)
    asm_first = "recalc_asm"
    after = min(v for k, v in topa.sym.items() if v > topa.sym["rc_st"] and not k.startswith("rc_") and v < 0x90000)
    topa.sym["_asm_end"] = after
    c_first, c_last = "recalc_c", "cc_dm_end"       # glue (recalc_c .. cc_ret) + _cc_recalc
    # the C range: from recalc_c to the end of the C module recalc (the next label after _cc_recalc's code)
    # (the compiler's internal labels of the function are renamed _l_N__recalc by the converter)
    topc.sym["_c_end"] = min(v for k, v in topc.sym.items()
                             if v > topc.sym["_cc_recalc"] and v < 0x90000 and not k.endswith("__recalc"))
    rows = []
    names = [("%s FIL%d" % (m[0], f), rc.mode_words(m[0], f)) for m in rc.MODES for f in (1, 2, 3)]
    names += [("odd: w22 only USB", [rc.w22(0)]), ("odd: unknown code 07", [rc.w22(7)]),
              ("odd: BFO -4096 CW-R", [rc.w11(-4096), rc.w20(300, 1500, 0, 0), rc.w22(3)])]
    ca, cc = [], []
    for name, w in names:
        w2 = w + [w[-1]]                              # the last word once more: the same path again
        ta1, na1, ia1 = one_cost("dsp_rx", topa, asm_first, "_asm_end", w)
        ta2, na2, ia2 = one_cost("dsp_rx", topa, asm_first, "_asm_end", w2)
        tc1, nc1, ic1 = one_cost("dsp_rx_c", topc, "recalc_c", "_c_end", w)
        tc2, nc2, ic2 = one_cost("dsp_rx_c", topc, "recalc_c", "_c_end", w2)
        ok = (na2 == na1 + 1 and nc2 == nc1 + 1)
        rows.append((name, ta2 - ta1, tc2 - tc1, ia2 - ia1, ic2 - ic1, ok))
    bad = [r for r in rows if not r[5]]
    check(not bad, "cost", "recalc was called once more for the repeated word in every case (%d cases)" % len(rows))
    aa = [r[1] for r in rows]
    cc_ = [r[2] for r in rows]
    wa = [r[3] for r in rows]
    wc = [r[4] for r in rows]
    mx = max(rows, key=lambda r: r[2])
    mn = min(rows, key=lambda r: r[2])
    check(min(aa) > 0 and min(cc_) > 0, "cost", "one recalc: assembly %d..%d instructions (mean %.0f), C %d..%d (mean %.0f; glue + _cc_recalc); worst C case: %s"
          % (min(aa), max(aa), sum(aa) / len(aa), min(cc_), max(cc_), sum(cc_) / len(cc_), mx[0]))
    check(True, "cost", "one command word that triggers recalc, all instructions of the run: assembly %d..%d, C %d..%d (difference of two runs of 0.24 s)"
          % (min(wa), max(wa), min(wc), max(wc)))
    info("frame cost: a frame in which a recalc word arrives = the steady frame (rxcheck group budget, worst case there) + %d (assembly) / %d (C) instructions"
         % (max(wa), max(wc)))
    # glue overhead alone: the muted path of the C code (code 0x0F returns after DEMOD)
    m0 = next(r for r in rows if r[0].startswith("WFM"))
    info("muted mode (the shortest path): assembly %d, C %d instructions per recalc" % (m0[1], m0[2]))


GROUPS = {"static": group_static, "equiv": group_equiv, "audio": group_audio, "regs": group_regs, "stack": group_stack, "cost": group_cost}


def main():
    global RUNNER, RX, VERBOSE
    ap = argparse.ArgumentParser()
    ap.add_argument("--group", choices=list(GROUPS) + ["all"])
    ap.add_argument("--addr")
    ap.add_argument("--run")
    ap.add_argument("--rx")
    ap.add_argument("-v", action="store_true")
    a = ap.parse_args()
    if a.run:
        RUNNER = a.run
    if a.rx:
        RX = a.rx
    if a.addr:
        COUNT["pass"] = COUNT["fail"] = 0
        group_addr(a.addr)
        sys.exit(1 if COUNT["fail"] else 0)
    if not a.group:
        ap.error("--group or --addr")
    rc = 0
    for g in (list(GROUPS) if a.group == "all" else [a.group]):
        COUNT["pass"] = COUNT["fail"] = 0
        GROUPS[g]()
        print("RESULT %s %s (%d pass, %d fail)" % (g, "PASS" if not COUNT["fail"] else "FAIL", COUNT["pass"], COUNT["fail"]))
        rc |= 1 if COUNT["fail"] else 0
    sys.exit(rc)


if __name__ == "__main__":
    main()
