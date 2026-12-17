#!/usr/bin/env python3
"""Checks of src/wfm.inc: the second FPGA stream DFR_WFM (SPORT4 B), ICOM's ADC-overload rule, WFM audio and the
WFM S-meter, in the standalone runner. Same method and helpers as tools/rxcheck.py (one runner process per case,
PASS / FAIL lines, exit 1 on failure):

    wfmcheck.py --group GROUP [--image IMG] [--run RUNNER] [--baseimage IMG] [-v]       (run in rza1h-dev, see check.sh)

The FPGA side channels (low bytes of the receive words) come from the stimulus kinds sb: / lv: / lw: of src/iq_hook.h;
the audio of DFR_WFM (net 9 = SPORT4 B) from its real-tone kinds (l: = L slot = slot 0, r: = R slot = slot 1).

Groups (one summary line each in check.sh):
  audio    WFM (RX mode 0F): slot 0 of DFR_WFM goes through ICOM's three filters (DM b4c18 / b4c3c / b4c04, 128877) and x 2
           into the audio tail: amplitude against a float model of the filter chain at 5 frequencies, slot 1 ignored, the IF
           samples are not demodulated, word 00 NB / NR / notch bits skipped, hold mutes, other modes ignore DFR_WFM
  ovf      ADC overload (class 9, bit 31) = low byte 0xFF of DFR_WFM slot 0 (ICOM 1257d7, 1272db): only 0xFF, not in hold,
           not during the first 0x18 blocks after receive on (word 00 bit 22 rising), latched per 7 blocks; the old
           threshold rule on the IF (7E 03 bit 3) is gone
  smeter   WFM S-meter law (ICOM 12be01): level number from the low byte of DFR_RXIF slot 0 (nibble protocol), word 27
           byte, word 00 bit 7, clamp, hold, class bits 27..26; slot 1 and other modes ignore the side channel
  robust   B channel absent (image built without SPEN_B): the A stream (USB audio, frame rate, replies) is unchanged and the
           program does not hang
  budget   instructions per frame in USB / AM / FM / WFM (limit rxcheck BUDGET_MAX); with --baseimage also the increase
Exit 1 when a check fails."""
import argparse
import math
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import rxcheck as rc                                # noqa: E402  (the helpers and the words of firmware-main)
from rxcheck import (mode_words, w50, GATE_OPEN, HOLD_OPEN, tones, amp, rms, db, check, pmap, tail, COUNT, FS)  # noqa: E402

TREE = rc.TREE
OUT = rc.OUT
NET_WFM = 9                                         # DFR_WFM = SPORT4 B = 4 * 2 + 1
NET_RXIF = 8
WFM = mode_words("WFM", 1)                          # [22 00 0F 0F 13]
USB = mode_words("USB", 2)
BASEIMAGE = None
# debug words of src/wfm.inc (WF = 0xB7800)
WF = 0xB7800
WF_NOVF, WF_BLKN, WF_L, WF_LAT, WF_OVF, WF_MUTE = WF + 9, WF + 10, WF + 2, WF + 7, WF + 8, WF + 4
VOL = 0xB2308                                       # DM(VOL), the AF law factor of dsp_rx.asm

# ICOM's WFM filter chain: DM b4c18 (4 sections, gain), b4c3c (2 sections), b4c04 (1 section): bit patterns read from
# extracted blocks (local RE notes, not published; 123_INIT_L32_0b4bfc.bin 127_INIT_L32_0b4bfc.bin: b4bfc..b4c4f). One section =
# k0 k1 k2 k3 (DF II: w = x + k0 s0 + k1 s1, y = w + k2 s0 + k3 s1, s0' = s1, s1' = w; 128877)
def f32(h):
    return struct.unpack("<f", struct.pack("<I", h))[0]


CHAIN = [  # (gain bits, [(k0, k1, k2, k3) bits])
    (0x3d8ac2f9, [(0xbf5e0901, 0xbf692a2f, 0x3f800000, 0x3fc06699), (0xbf197069, 0xbf32a9ba, 0x3f800000, 0x3fce6951),
                  (0xbe969927, 0xbecfef9e, 0x3f800000, 0x3ffc961c), (0xbd2ed159, 0xbe1b66f2, 0x3f800000, 0x3fe6e52e)]),
    (0x3f761660, [(0xbf7faa58, 0x3fffd4b7, 0x3f800000, 0xbfffffef), (0xbf7dcf50, 0x3ffee68e, 0x3f800000, 0xc0000000)]),
    (0x3e201cb4, [(0x80000000, 0x3f2ff1a6, 0x00000000, 0x3f800000)]),
]


def model(x):
    """ICOM's three filters in float64, x 2 (12bdd9)"""
    secs = []
    for g, ss in CHAIN:
        for i, s in enumerate(ss):
            secs.append((f32(g) if i == 0 else 1.0, [f32(v) for v in s]))
    st = [[0.0, 0.0] for _ in secs]
    y = []
    for v in x:
        for (g, k), s in zip(secs, st):
            v *= g
            w = v + k[0] * s[0] + k[1] * s[1]
            o = w + k[2] * s[0] + k[3] * s[1]
            s[0], s[1] = s[1], w
            v = o
        y.append(2.0 * v)
    return y


def gain(f, n=9600):
    """steady-state amplitude gain (incl. x 2) of the model at f Hz"""
    x = [math.cos(2 * math.pi * f * i / FS) for i in range(n + 4800)]
    return amp(model(x)[4800:], f)


def w27(byte):                                      # c_rxg: 27 00 gg 00
    return 0x27000000 | byte << 8


def w00(bit22=1, bit7=0):                           # m_ifdsp.c build() word 00 base 00400006 (bit 22 = receive on)
    return 0x00000006 | bit22 << 22 | bit7 << 7 | 1 << 8


# ---------------------------------------------------------------------------------------------
def run(words, iq=None, netin=(), secs=0.5, image=None, mem=False, tcmd=None, extra=()):
    """-> dict x (speaker L), rep (reply words), insns, frames, mem, out"""
    fd, dump = tempfile.mkstemp(prefix="wfm_", suffix=".raw")
    os.close(fd)
    memf = dump + ".mem"
    args = [rc.RUNNER, "--image", image or rc.IMAGE, "--cpu", "--cmds", ",".join("%08x" % w for w in words),
            "--txdump", "5:" + dump, "-n", str(int(245.76e6 * secs)), "-q"]
    if iq:
        args += ["--iq", iq]
    for n, spec in netin:
        args += ["--netin", "%d:%s" % (n, spec)]
    if tcmd:
        args += ["--tcmd", tcmd]
    if mem:
        args += ["--dump", memf]
    args += list(extra)
    r = subprocess.run(args, capture_output=True, text=True)
    d = open(dump, "rb").read()
    os.unlink(dump)
    n = len(d) // 4
    w = struct.unpack("<%di" % n, d[:n * 4])
    o = {"x": [v / 2.0 ** 31 for v in w[0::2]], "out": r.stdout + r.stderr}
    o["rep"] = [int(m.group(1), 16) for m in re.finditer(r"hsk0=1 mosi ffffffff miso ([0-9a-f]{8})", r.stdout)]
    o["insns"] = int(re.search(r"INSNS=(\d+)", r.stdout).group(1)) if "INSNS=" in r.stdout else 0
    m = re.search(r"^  00462 r\d+\s+w(\d+)", r.stdout, re.M)
    o["frames"] = int(m.group(1)) // 2 if m else 0
    o["rc"] = r.returncode
    o["mem"] = {}
    if mem and os.path.exists(memf):
        for ln in open(memf):
            a, v = ln.split()
            o["mem"][int(a, 16)] = int(v, 16)
        os.unlink(memf)
    return o


def fl(mem, a):
    return f32(mem[a])


def classes(rep):
    return [r >> 28 for r in rep if (r >> 28) in (1, 9)]


def fields(rep):
    return [(r >> 16) & 0x3FF for r in rep if (r >> 28) in (1, 9)]


# ---------------------------------------------------------------------------------------------
# group audio
# ---------------------------------------------------------------------------------------------
def group_audio():
    base = WFM + [w50(255), GATE_OPEN]
    freqs = (60, 300, 1000, 5000, 12000)

    def one(f):
        r = run(base, netin=[(NET_WFM, "l:%d:-26" % f)], mem=True)
        return f, amp(tail(r["x"]), f), fl(r["mem"], VOL), r
    res = pmap(one, freqs)
    for f, a, vol, r in res:
        # speaker mixer of dsp_rx.asm (ICOM's object 0): fixed factor 3.0 (route 1 of the start-up words) x law B (VOL) x 0.99
        want = 10 ** (-26 / 20.0) * gain(f) * vol * 3.0 * 0.99
        check(abs(db(a) - db(want)) <= 0.4 and a > 1e-3, "audio",
              "WFM slot 0 tone %5d Hz -26 dBFS: speaker %.4f, ICOM filters x 2 x AF law %.4f (%+.2f dB, want +- 0.4)" % (f, a, want, db(a) - db(want)))
    # no audio: nothing on DFR_WFM (the IF samples are not demodulated), slot 1 of DFR_WFM is ignored
    r = run(base, iq="am:-30:1000:0.5;t:2000:-30")
    check(db(rms(tail(r["x"]))) <= -80, "audio", "WFM with a strong IF (AM + tone) and nothing on DFR_WFM: speaker %.1f dBFS (want <= -80)" % db(rms(tail(r["x"]))))
    r = run(base, netin=[(NET_WFM, "r:1000:-20")])
    check(db(rms(tail(r["x"]))) <= -80, "audio", "tone on slot 1 of DFR_WFM only: speaker %.1f dBFS (want <= -80)" % db(rms(tail(r["x"]))))
    r = run(base, iq="t:1500:-30", netin=[(NET_WFM, "l:3000:-26")])
    x = tail(r["x"])
    check(amp(x, 3000) > 0.02 and db(amp(x, 1500)) <= -70, "audio", "IF tone 1500 Hz + DFR_WFM tone 3000 Hz: speaker has 3000 Hz %.4f, 1500 Hz %.1f dBFS (want <= -70)" % (amp(x, 3000), db(amp(x, 1500))))
    # AGC / NB / NR / notch bits of word 00 do not touch WFM
    ref = amp(tail(run(base, netin=[(NET_WFM, "l:1000:-26")])["x"]), 1000)
    w_all = 0x00400006 | 1 << 8 | 1 << 14 | 1 << 13 | 1 << 12 | 1 << 6
    for text, ws in (("NB + NR + auto notch + manual notch on", [0x24078080, 0x2501012C, w_all]), ("AGC off", [0x00400006])):
        a = amp(tail(run(base + ws, netin=[(NET_WFM, "l:1000:-26")])["x"]), 1000)
        check(abs(db(a) - db(ref)) <= 0.2, "audio", "WFM tone 1000 Hz, word 00 %s: %+.2f dB from the plain case (want +- 0.2)" % (text, db(a) - db(ref)))
    # hold mutes, the AF gate keeps working
    r = run(WFM + [w50(255), GATE_OPEN, 0x01841651], netin=[(NET_WFM, "l:1000:-26")])
    check(db(rms(tail(r["x"]))) <= -80, "audio", "WFM with hold (word 01 bit 0): speaker %.1f dBFS (want <= -80)" % db(rms(tail(r["x"]))))
    # other modes ignore DFR_WFM
    for name in ("USB", "AM", "FM"):
        words = mode_words(name, 1 if name != "USB" else 2) + [w50(255), GATE_OPEN]
        iq = {"USB": "t:1000:-40", "AM": "am:-40:1000:0.5", "FM": "fm:-40:1000:5000"}[name]
        a0 = amp(tail(run(words, iq=iq)["x"]), 1000)
        x1 = tail(run(words, iq=iq, netin=[(NET_WFM, "l:2345:-10;sb:0x55")])["x"])
        a1 = amp(x1, 1000)
        check(abs(db(a1) - db(a0)) <= 0.1 and db(amp(x1, 2345)) <= -75, "audio",
              "%s with a loud tone on DFR_WFM: audio %+.2f dB from the case without (want +- 0.1), 2345 Hz at %.1f dBFS (want <= -75)" % (name, db(a1) - db(a0), db(amp(x1, 2345))))


# ---------------------------------------------------------------------------------------------
# group ovf
# ---------------------------------------------------------------------------------------------
def group_ovf():
    usb = USB + [w50(255), GATE_OPEN]

    def has9(r):
        return 9 in classes(r["rep"])
    # 0xFF only
    for byte, want in ((0xFF, True), (0xFE, False), (0x80, False), (0x00, False)):
        r = run(usb + [w00()], netin=[(NET_WFM, "sb:%d" % byte)], secs=0.4)
        check(has9(r) == want and len(classes(r["rep"])) > 5, "ovf", "low byte of DFR_WFM slot 0 = 0x%02X: class 9 %s (want %s; %d class-1/9 replies)" % (
            byte, "yes" if has9(r) else "no", "yes" if want else "no", len(classes(r["rep"]))))
    # the old rule (IF threshold 0.9 FS, 7E 03 bit 3) is gone
    r = run(usb + [w00(), 0x7E030008], iq="t:1000:-0.3", secs=0.4)
    check(not has9(r), "ovf", "IF tone -0.3 dBFS with 7E 03 bit 3 (old rule): class 9 %s (want no)" % ("yes" if has9(r) else "no"))
    # slot 1 low byte and a byte on DFR_RXIF are not the indication
    r = run(usb + [w00()], netin=[(NET_RXIF, "sb:255")], secs=0.4)
    check(not has9(r), "ovf", "0xFF in the low byte of DFR_RXIF slot 0: class 9 %s (want no)" % ("yes" if has9(r) else "no"))
    # timeline: on from 250 to 350 ms of stream time (the DSP starts its stream about 38 ms into the model time, the CPU
    # link sends the start-up words, i.e. the receive-on edge, before 250 ms): replies 1.. 9.. 1..
    r = run(usb + [w00()], netin=[(NET_WFM, "sb:255@250:350")], secs=0.7)
    c = classes(r["rep"])
    runs = [c[0]] + [c[i] for i in range(1, len(c)) if c[i] != c[i - 1]] if c else []
    check(runs == [1, 9, 1], "ovf", "overload 250..350 ms: reply classes in order %s (want 1 9 1), %d replies, %d of class 9" % (
        runs, len(c), c.count(9)))
    # the class-9 word carries the S-meter field too, class nibble 9 = bit 31 | class 1
    r = run(usb + [w00()], iq="t:1000:-40", netin=[(NET_WFM, "sb:255")], secs=0.4)
    f9 = [x for x in r["rep"] if x >> 28 == 9]
    check(bool(f9) and all(((x >> 16) & 0x3FF) > 100 for x in f9[-4:]), "ovf", "class 9 words carry the S-meter field (%d words, last field %s)" % (len(f9), (f9[-1] >> 16) & 0x3FF if f9 else "-"))
    # hold (word 01 bit 0): no detection
    r = run(usb + [w00(), 0x01841E51], netin=[(NET_WFM, "sb:255@250:1000")], secs=0.5, mem=True)
    ctl = run(usb + [w00(), 0x01841E50], netin=[(NET_WFM, "sb:255@250:1000")], secs=0.5, mem=True)
    check(not has9(r) and r["mem"].get(WF_NOVF, 1) == 0 and has9(ctl) and ctl["mem"].get(WF_NOVF, 0) > 100, "ovf",
          "0xFF from 250 ms while the receiver is held: class 9 %s, detections %s; same without hold: class 9 %s, detections %s (want no, 0, yes, > 100)" % (
              "yes" if has9(r) else "no", r["mem"].get(WF_NOVF), "yes" if has9(ctl) else "no", ctl["mem"].get(WF_NOVF)))
    # start mute: the first 0x18 blocks (= 96 frames) after word 00 bit 22 rises are not tested. Counters since receive on: detections = blocks - 0x18
    for text, ws in (("one rising edge", [w00()]), ("edge, a second word with bit 22 still set", [w00(), w00(1, 1)]),
                     ("off, then on again", [w00(), w00(0), w00()])):
        r = run(usb + ws, netin=[(NET_WFM, "sb:255")], secs=0.3, mem=True)
        n, b = r["mem"].get(WF_NOVF, -1), r["mem"].get(WF_BLKN, -1)
        check(b > 100 and n == b - 0x18, "ovf", "%s: %d blocks since receive on, %d detections (want blocks - 24 = %d)" % (text, b, n, b - 0x18))
    # published every 7 blocks: with a constant overload the latch is set at the end of every window
    r = run(usb + [w00()], netin=[(NET_WFM, "sb:255")], secs=0.3, mem=True)
    check(r["mem"].get(WF_OVF) == 0x80000000, "ovf", "constant overload: published word %08X (want 80000000)" % r["mem"].get(WF_OVF, 0))


# ---------------------------------------------------------------------------------------------
# group smeter
# ---------------------------------------------------------------------------------------------
def want_field(level24, byte, bit7=0):
    x = byte * (level24 / 2.0 ** 24 + 1e-7) + 1e-10
    v = max(103.68 * math.log10(x) + 363.575, 0.0)
    v = int(v)
    if bit7:
        v = max(v - 10, 0)
    return min(v, 1023)


def last_field(r, n=6):
    f = fields(r["rep"])
    return sum(f[-n:]) / len(f[-n:]) if f else None


def group_smeter():
    words = WFM + [w50(255), GATE_OPEN]
    cases = []
    for lv in (0x000300, 0x00ABCD, 0x123456, 0x400000, 0x80F00F, 0xFFFFFF):
        cases.append((lv, 0x4A, 0))
    cases += [(0x123456, 0x37, 0), (0x123456, 0xFF, 0), (0x123456, 0x4A, 1), (0x00ABCD, 0x01, 0)]

    def one(c):
        lv, byte, b7 = c
        ws = words + [w27(byte), w00(1, b7)]
        r = run(ws, netin=[(NET_RXIF, "lv:%.10f" % (lv / 2.0 ** 24))], secs=0.4)
        return c, last_field(r), r
    for c, f, r in pmap(one, cases):
        lv, byte, b7 = c
        w = want_field(lv, byte, b7)
        ok = f is not None and w - 1.0 <= f <= w + 1.0              # TRUNC of the exact law, our log2 is good to 0.033 steps
        check(ok, "smeter", "WFM level number 0x%06X, word 27 byte 0x%02X, word 00 bit 7 = %d: field %s (ICOM law %d)" % (lv, byte, b7, "%.1f" % f if f is not None else "-", w))
    # clamp at 0
    r = run(words + [w27(0x4A)], secs=0.4)
    f = last_field(r)
    check(f == 0, "smeter", "no level channel (level number 0): field %s (want 0)" % f)
    # nibble protocol: index 6 / 7 latch, a stream without latch never updates
    for p, want in ((0, True), (1, True), (2, False)):
        r = run(words + [w27(0x4A)], netin=[(NET_RXIF, "lv:0.25:%d" % p)], secs=0.4)
        f = last_field(r)
        w = want_field(0x400000, 0x4A)
        ok = (f is not None and w - 1.0 <= f <= w + 1.0) if want else f == 0
        check(ok, "smeter", "level protocol P=%d (%s): field %s (want %s)" % (p, "0..7" if p == 0 else "0..5, 7" if p == 1 else "0..5, no latch", f, w if want else 0))
    # level changes follow (latched numbers only)
    r = run(words + [w27(0x4A)], netin=[(NET_RXIF, "lv:0.01@0:200;lv:0.5@200:1000")], secs=0.6)
    f = fields(r["rep"])
    lo, hi = want_field(int(0.01 * 2 ** 24), 0x4A), want_field(int(0.5 * 2 ** 24), 0x4A)
    # (the first replies still carry the boot mode: the IF power; the level 0.01 lasts to 200 ms of stream time, the replies
    # start about 120 ms into it)
    check(len(f) > 300 and abs(f[100] - lo) <= 2 and abs(f[-1] - hi) <= 2, "smeter",
          "level 0.01 then 0.5: field %s early (want %d), %s last (want %d)" % (f[100] if len(f) > 100 else "-", lo, f[-1] if f else "-", hi))
    # the second slot's low byte is not read
    r = run(words + [w27(0x4A)], netin=[(NET_RXIF, "lw:0.25")], secs=0.4)
    check(last_field(r) == 0, "smeter", "level channel on slot 1 only: field %s (want 0)" % last_field(r))
    r = run(words + [w27(0x4A)], netin=[(NET_RXIF, "lv:0.25;lw:0.0625")], secs=0.4)
    f, w = last_field(r), want_field(0x400000, 0x4A)
    check(f is not None and w - 1.0 <= f <= w + 1.0, "smeter", "level on slot 0 (0.25) and a different one on slot 1: field %s (want %d)" % (f, w))
    # hold: 0; class bits 27..26 = 11 (ICOM mode entry 126910), class 1
    r = run(WFM + [w50(255), 0x01841E51, w27(0x4A)], netin=[(NET_RXIF, "lv:0.25")], secs=0.4)
    ok = all(x == 0x10000000 | 0x0C000000 for x in r["rep"][-4:] if x >> 28 == 1) and bool([x for x in r["rep"] if x >> 28 == 1])
    check(ok, "smeter", "WFM held: field 0, mode class 11: %s" % ["%08X" % x for x in r["rep"][-2:]])
    r = run(words + [w27(0x4A)], netin=[(NET_RXIF, "lv:0.25")], secs=0.4)
    cl = {(x >> 26) & 3 for x in r["rep"][-8:] if x >> 28 in (1, 9)}
    check(cl == {3}, "smeter", "WFM: status bits 27..26 = %s (want 11)" % sorted(cl))
    # other modes: the level channel changes nothing, the S-meter is the IF power as before
    def usb_f(lvspec):
        return last_field(run(USB + [w50(255), GATE_OPEN], iq="t:1000:-60", netin=[(NET_RXIF, lvspec)] if lvspec else [], secs=0.4))
    a, b = usb_f(None), usb_f("lv:0.5")
    check(a is not None and a == b and a > 100, "smeter", "USB: field %s without / %s with the level channel (want equal, > 100)" % (a, b))


# ---------------------------------------------------------------------------------------------
# group robust
# ---------------------------------------------------------------------------------------------
def build_variant(old, new, tag):
    """image of dsp_rx with one text replacement in src/wfm.inc (a private copy of src/ in /tmp) -> path or None"""
    tmp = tempfile.mkdtemp(prefix="wfmv_")
    src = os.path.join(tmp, "src")
    shutil.copytree(os.path.join(TREE, "src"), src)
    p = os.path.join(src, "wfm.inc")
    if not os.path.exists(p):
        return None
    t = open(p).read()
    if old not in t:
        return None
    open(p, "w").write(t.replace(old, new))
    for f in os.listdir(os.path.join(OUT, "rx")):
        if f.endswith("_tables.inc"):
            shutil.copy(os.path.join(OUT, "rx", f), tmp)
    top = os.path.join(tmp, "top.asm")
    with open(top, "w") as f:
        f.write(".equ TX_ENABLE, 0\n.equ CONV_ENABLE, 0\n.equ C_RECALC, 0\n.equ PROBE, 0\n")
        for t in sorted(os.listdir(tmp)):
            if t.endswith("_tables.inc"):
                f.write('.include "%s"\n' % t)
        f.write('.include "%s"\n.include "%s"\n' % (os.path.join(src, "dsp_rx.asm"), os.path.join(src, "c", "cc_stub.asm")))
    ldr, r1, img = [os.path.join(tmp, n) for n in ("x.ldr", "x_r1.bin", "x_ic553.bin")]
    sh = os.path.join(TREE, "tools", "sharc")
    subprocess.run([sys.executable, "-I", "-B", os.path.join(sh, "mkldr.py"), top, "--kernel", os.path.join(src, "boot_kernel.asm"), "-o", ldr],
                   check=True, capture_output=True)
    subprocess.run([sys.executable, "-I", "-B", os.path.join(TREE, "tools", "mkic553.py"), ldr, "--r1", r1, "--image", img],
                   check=True, capture_output=True)
    return img


def group_robust():
    img = build_variant("WF_SPENB, 0x01000000", "WF_SPENB, 0", "nob")
    check(img is not None, "robust", "image without SPEN_B built from a copy of src/ (constant WF_SPENB of src/wfm.inc)")
    if img is None:
        return
    usb = USB + [w50(255), GATE_OPEN]
    a = run(usb, iq="t:1000:-40", secs=0.5, mem=True)
    b = run(usb, iq="t:1000:-40", secs=0.5, image=img, mem=True)
    aa, ab = amp(tail(a["x"]), 1000), amp(tail(b["x"]), 1000)
    check(abs(db(aa) - db(ab)) <= 0.05 and aa > 0.01, "robust", "USB tone: speaker %.4f with B enabled, %.4f with B off (%+.3f dB, want +- 0.05)" % (aa, ab, db(aa) - db(ab)))
    check(abs(a["frames"] - b["frames"]) <= 2 and a["frames"] > 20000, "robust", "frames sent to the speaker: %d with B, %d without (want equal +- 2, > 20000)" % (a["frames"], b["frames"]))
    check(len(a["rep"]) > 10 and abs(len(a["rep"]) - len(b["rep"])) <= 2, "robust", "link replies: %d with B, %d without (the CPU link keeps polling)" % (len(a["rep"]), len(b["rep"])))
    # B off: WFM audio is silent, no overload, S-meter from the level channel still works, nothing hangs
    c = run(WFM + [w50(255), GATE_OPEN, w27(0x4A), w00()], netin=[(NET_WFM, "l:1000:-20;sb:255"), (NET_RXIF, "lv:0.25")], image=img, secs=0.5, mem=True)
    check(db(rms(tail(c["x"]))) <= -80 and c["frames"] > 20000 and 9 not in classes(c["rep"]), "robust",
          "B off, WFM: speaker %.1f dBFS (silent), %d frames, class 9 %s (want no), B word 0x%08X" % (db(rms(tail(c["x"]))), c["frames"], "yes" if 9 in classes(c["rep"]) else "no", c["mem"].get(WF, 0)))
    f = last_field(c)
    w = want_field(0x400000, 0x4A)
    check(f is not None and w - 1.0 <= f <= w + 1.0, "robust", "B off, WFM: S-meter field %s (want %d)" % (f, w))
    # one interrupt entry per frame: the frame count at the speaker is the SPORT4 A rate (48 kHz) with B read as well
    secs = 0.5
    check(a["frames"] >= 0.8 * 48000 * secs, "robust", "A frame rate with B read: %d frames in %.1f s (>= %d)" % (a["frames"], secs, 0.8 * 48000 * secs))


# ---------------------------------------------------------------------------------------------
# group budget
# ---------------------------------------------------------------------------------------------
def per_frame(image, words, iq, netin=()):
    a = run(words, iq=iq, netin=netin, secs=0.25, image=image)
    b = run(words, iq=iq, netin=netin, secs=0.5, image=image)
    return (b["insns"] - a["insns"]) / max(b["frames"] - a["frames"], 1)


def group_budget():
    cfg = [("USB FIL2", mode_words("USB", 2), "t:1000:-40", ()), ("AM FIL1", mode_words("AM", 1), "am:-40:1000:0.5", ()),
           ("FM FIL1", mode_words("FM", 1), "fm:-40:1000:5000", ()), ("WFM", WFM, "t:1000:-40", ((NET_WFM, "l:1000:-26"), (NET_RXIF, "lv:0.25")))]

    def one(c):
        name, w, iq, ni = c
        words = w + [w50(255), GATE_OPEN]
        return name, per_frame(None, words, iq, ni), (per_frame(BASEIMAGE, words, iq, ni) if BASEIMAGE else None)
    for name, per, base in pmap(one, cfg):
        # baseline = the program without src/wfm.inc (WFM there: muted). Added cost in the other modes: the B read in the
        # ISR (2 per frame) + wfm_frame without the filters; limit 80 instructions
        extra = "" if base is None else ", baseline %.1f, added %.1f" % (base, per - base)
        check(per <= rc.BUDGET_MAX and (base is None or name == "WFM" or per - base <= 80), "budget",
              "%s: %.1f instructions per frame (limit %d%s)" % (name, per, rc.BUDGET_MAX, extra))


GROUPS = {"audio": group_audio, "ovf": group_ovf, "smeter": group_smeter, "robust": group_robust, "budget": group_budget}


def main():
    global BASEIMAGE
    ap = argparse.ArgumentParser()
    ap.add_argument("--group", required=True, choices=list(GROUPS) + ["all"])
    ap.add_argument("--image")
    ap.add_argument("--run")
    ap.add_argument("--baseimage")
    ap.add_argument("-v", action="store_true")
    a = ap.parse_args()
    if a.image:
        rc.IMAGE = a.image
    if a.run:
        rc.RUNNER = a.run
    BASEIMAGE = a.baseimage
    groups = list(GROUPS) if a.group == "all" else [a.group]
    code = 0
    for g in groups:
        COUNT["pass"] = COUNT["fail"] = 0
        GROUPS[g]()
        print("RESULT %s %s (%d pass, %d fail)" % (g, "PASS" if not COUNT["fail"] else "FAIL", COUNT["pass"], COUNT["fail"]))
        code |= 1 if COUNT["fail"] else 0
    sys.exit(code)


if __name__ == "__main__":
    main()
