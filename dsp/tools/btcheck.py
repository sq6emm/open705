#!/usr/bin/env python3
"""Bluetooth headset audio of the IF-DSP program (25O / 25P; docs/BT_HEADSET_PLAN.md 8 step 1, CONTRACT.md 7.1) in the standalone runner.

    btcheck.py --group GROUP [--image dsp_trx_ic553.bin] [--rximage dsp_rx_ic553.bin] [--run RUNNER] [--ref25n O705RX25N.LDR]
               [--ref25m O705RX25M.LDR] [--convimage dsp_trxconv_ic553.bin]                     (run in rza1h-dev, see check.sh)

The module IC1131 is analogue only and sits on the LEFT I2S channel of codec IC301 [SM p81, p87]: BT AF = DAX_DET2 (SPORT1 A, net 2)
slot 0 (L), BT MOD = IC301 SDTO = SPORT0 A (net 0) slot 0 (L). Method as tools/txcheck.py (its run() / analysis helpers are imported):
one run of sharc_run_iq per case, timed command words (--tcmd), BT MOD as a stimulus on the L slot of net 0 (--netin 0:l:HZ:DB), the
microphone on net 7 (R slot, given at the level after the x 2.0 make-up), DAX_DET2 / DFX_TXIF / the speaker dumped (--netdump 2 / 4 / 5).
Note: the runner's CPU model sends ICOM fw 1.40's start-up words, among them 01000201 / 01001201 (word 01 bit 10 CLEAR: BT MOD in the mix,
as in ICOM's program); a case that wants the stock product state sends word 01 = 01841650 (bit 10 set) itself.

Groups (one summary line each in check.sh):
  rxout  slot 0: silent while word 01 bits 21 / 22 are clear; bit 21 = the receive audio x 4.11 x law B of word 52 byte 0 (against the
         speaker's 3.0 x law B of word 50 byte 0 x 0.99, and against the law for three bytes), clipped at 0.999, 10 ms rise / 5 ms fall to
         exactly 0; USB AF (slot 1) and the speaker bit for bit unchanged by bit 21; dsp_rx (TX_ENABLE = 0) has the output too
  tones  bit 22: the beep (word 44) x 2.1 x word 52 byte 2 / 255, the side tone (word 00 bit 21) x 6.0 x trunc(0.7 x word 52 byte 1) / 255,
         both x 4.11 x law B; bit 22 clear = no tone on slot 0
  txmix  BT MOD into the transmit mix: word 01 bit 10 set = not in DFX_TXIF; clear = in it at the microphone's level (both x 1.0 after the
         make-up); word 00 bit 5 = BT MOD replaces MIC1 (bit 10 ignored, not doubled); word 00 bit 2 mutes MIC1 only
  vox    word 00 bit 5: the VOX detector (class-0 bit 5) runs on BT MOD; without bit 5 BT MOD does not trip it
  dbg    readbacks over the link: E000006E (peak since the last read), E000006F (mean square ~0.5 s), E0000070 (SPORT0 A on, BTON,
         BTSEL, words read); SPORT0 A off in receive while BT MOD is out of the mix
  gain   (25Q / 25R) 7E 0A 00 gg: BT MOD x gg dB (0..30, larger = 30, default +20) after its DC block, before the mix and on the VOX detector's
         BT input; MIC1 never scaled; clip safe (the limiter / ALC chain); readbacks E0000071 (80000000 | the gain dB in effect), E0000072 (the BT term's
         mean square at the mix = E6F x gain^2); dsp_rx ignores the word. The other groups send 7E 0A 00 00 (0 dB = 25O's x 1.0)
  same   stock bits (word 01 bits 21 / 22 / word 00 bit 5 clear, bit 10 set): DAX_DET2, the speaker and DFX_TXIF bit for bit those of the
         delivered 25N (dsp_trx) - with a BT MOD signal present - and 25M (dsp_trxconv) in receive
Exit 1 when a check fails."""
import argparse
import math
import os
import re
import shutil
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import txcheck as T  # noqa: E402

TREE = os.path.dirname(HERE)
OUT = os.path.join(os.path.dirname(TREE), "out", "ifdsp")
REF25N = os.path.join(OUT, "radio", "O705RX25N.LDR")
REF25M = os.path.join(OUT, "radio", "O705RX25M.LDR")
CONVIMAGE = os.path.join(OUT, "rx", "dsp_trxconv_ic553.bin")
COUNT = T.COUNT
check, db, camp, mono, iq, rms = T.check, T.db, T.camp, T.mono, T.iq, T.rms

W01_STOCK = 0x01841650           # the product's word 01 base (main/firmware/rtcore/rx.c): bit 10 set (BT MOD muted), bits 21 / 22 clear, gate bit 11 clear
B21, B22, B10, B11, B14 = 1 << 21, 1 << 22, 1 << 10, 1 << 11, 1 << 14
RXW = 0x00400106                 # receive word 00 (AGC on)
BT = 0xB3390                     # src/tx.inc BTD block
BT_DW = "%x:19" % BT
FIX52 = 4.11                     # the word-52 mixer's fixed factor [I 12922c object 2]


def law_b(v):
    """ICOM's level law B (words 50 / 52 byte 0) [I 12fd3f]"""
    if v <= 1:
        return 0.0
    if v <= 187:
        x = v / 255.0
        return 0.03 * x + 1.8 * x ** 3
    return 0.7319 + (v - 187) * 5.0 / 255.0


def w52(beep, side, af):
    return 0x52000000 | beep << 16 | side << 8 | af


def amp(x, f, n=4096):
    """amplitude of a real tone at f over the last n samples"""
    return 2 * camp(x[-n:], f)


def env_ms(x):
    """per-millisecond peak of |x|"""
    return [max(abs(v) for v in x[k:k + 48]) for k in range(0, len(x) - 47, 48)]


def dwf(res, k):
    import struct
    return struct.unpack("<f", struct.pack("<I", res.dw[BT][k]))[0]


def stim_first(res, net):
    m = re.search(r"STIM net %d first word at cycle (\d+)" % net, res.out)
    return int(m.group(1)) if m else None


# ---------------------------------------------------------------------------------------------
# rxout
# ---------------------------------------------------------------------------------------------
def rx_run(w01, b52, img=None, tcmd=(), secs=0.5, iqs="t:1000:-40", af=0x33):
    words = [(T.T_SET, T.w22(T.M_USB)), (T.T_SET, T.w50(0, beep=0, af=af)), (T.T_SET, 0x51000064), (T.T_SET, b52), (T.T_SET, w01),
             (T.T_SET + 1, RXW)] + list(tcmd)
    return T.run(words, [], secs, image=img, dumps=(2, 5), extra=["--iq", iqs] if iqs else [])


def group_rxout():
    for nm, img in (("dsp_trx", T.IMAGE), ("dsp_rx", T.RXIMAGE)):
        # bits 21 / 22 clear (stock base, also with the speaker gate and USB AF on): slot 0 is exactly 0 in every frame
        res = rx_run(W01_STOCK | B11 | B14, w52(0x80, 0x80, 0x80), img)
        l0 = res.net[2][0::2]
        check(len(l0) > 20000 and not any(l0) and rms(mono(res, 2, 1)[-4096:]) > 1e-4, "rxout", "%s: word 01 = %08X (bits 21 / 22 clear), word 52 = 52808080, "
              "receive tone present: DAX_DET2 slot 0 all zero (%d words), USB AF slot 1 rms %.1f dBFS" % (nm, W01_STOCK | B11 | B14, len(l0), db(rms(mono(res, 2, 1)[-4096:]))))
    # bit 21: level against the speaker and against law B of word 52 byte 0
    lev = {}
    for b in (0x33, 0x60, 0x80):
        res = rx_run(W01_STOCK | B11 | B21, w52(0, 0, b))
        bt, spk = amp(mono(res, 2, 0), 1000.0), amp(mono(res, 5), 1000.0)
        lev[b] = (bt, spk)
    bt, spk = lev[0x33]
    want = spk * FIX52 * law_b(0x33) / (3.0 * law_b(0x33) * 0.99)
    check(abs(db(bt) - db(want)) <= 0.2 and bt > 1e-3, "rxout", "word 01 bit 21, word 52 byte 0 = word 50 byte 0 = 33: slot 0 %.5f at 1000 Hz, speaker %.5f "
          "(want speaker x 4.11 / (3.0 x 0.99) = %.5f +-0.2 dB: same law B, fixed factor 4.11 [I 12922c object 2] against the speaker's 3.0 (route 1) x 0.99)" % (bt, spk, want))
    ok = all(abs(db(lev[b][0] / lev[0x33][0]) - db(law_b(b) / law_b(0x33))) <= 0.2 for b in (0x60, 0x80))
    check(ok and all(abs(db(lev[b][1] / spk)) < 0.05 for b in lev), "rxout", "slot 0 against word 52 byte 0 = 33 / 60 / 80: %s dB (want law B: %s dB +-0.2), speaker unchanged" % (
        " / ".join("%.2f" % db(lev[b][0] / lev[0x33][0]) for b in (0x33, 0x60, 0x80)), " / ".join("%.2f" % db(law_b(b) / law_b(0x33)) for b in (0x33, 0x60, 0x80))))
    for b in (0x00, 0x01):
        res = rx_run(W01_STOCK | B11 | B21, w52(0x80, 0x80, b))
        check(not any(res.net[2][0::2][-9600:]), "rxout", "word 52 byte 0 = %02X (law B 0): slot 0 zero in the last 200 ms with bit 21 set" % b)
    # clip: byte 0 = FF -> 0.5 x 4.11 x 2.065 >> 1
    res = rx_run(W01_STOCK | B21, w52(0, 0, 0xFF), iqs="t:1000:-30")
    l0 = mono(res, 2, 0)[-4800:]
    mx = max(abs(v) for v in l0)
    check(0.99 <= mx <= 0.999 * 1.0000001 and all(w & 0xFF == 0 for w in res.net[2][0::2]), "rxout", "word 52 byte 0 = FF, a strong signal: slot 0 peak %.5f "
          "(want clipped at 0.999), low byte of every word 0" % mx)
    # ramp: bit 21 set at 300 ms, cleared at 400 ms
    res = rx_run(W01_STOCK, w52(0, 0, 0x60), tcmd=[(300.0, W01_STOCK | B21), (400.0, W01_STOCK)], secs=0.5)
    e = env_ms(mono(res, 2, 0))
    on = [i for i, v in enumerate(e) if v > 0]
    top = max(e)
    if on:
        i0 = on[0]
        i10 = next(i for i in range(i0, len(e)) if e[i] >= 0.1 * top)
        i90 = next(i for i in range(i0, len(e)) if e[i] >= 0.9 * top)
        last90 = max(i for i, v in enumerate(e) if v >= 0.9 * top)
        rise, fall = i90 - i10, on[-1] - last90
        z_after = not any(res.net[2][0::2][(on[-1] + 2) * 48:])
        dur = on[-1] - i0
    else:
        rise = fall = dur = -1
        z_after = False
    check(6 <= rise <= 10 and 3 <= fall <= 7 and z_after and 98 <= dur <= 108, "rxout", "bit 21 set at 300 ms, cleared at 400 ms: 10-90 %% rise %d ms (want ~8: +1/480 per "
          "frame [I 128ff9]), fall %d ms (want ~5: -1/240 per frame), on for %d ms (want ~100 + 5), exactly 0 after the fall: %s" % (rise, fall, dur, z_after))
    # bit 21 does not touch USB AF (slot 1) or the speaker
    A = rx_run(W01_STOCK | B11 | B14, w52(0x80, 0x80, 0x60))
    B = rx_run(W01_STOCK | B11 | B14 | B21 | B22, w52(0x80, 0x80, 0x60))
    check(A.net[2][1::2] == B.net[2][1::2] and A.net[5] == B.net[5] and any(B.net[2][0::2]), "rxout", "word 01 bits 21 / 22 set: USB AF (slot 1, %d words) and the "
          "speaker (%d words) bit for bit as with them clear; slot 0 carries audio" % (len(A.net[2]) // 2, len(A.net[5])))


# ---------------------------------------------------------------------------------------------
# tones
# ---------------------------------------------------------------------------------------------
def group_tones():
    for nm, img in (("dsp_trx", T.IMAGE), ("dsp_rx", T.RXIMAGE)):
        # beep: word 44 = 1000 Hz continuous from 300 ms, no receive signal
        for bb, aa in ((0x80, 0x40), (0x40, 0x60)):
            res = rx_run(W01_STOCK | B22, w52(bb, 0, aa), img, tcmd=[(300.0, 0x44640000)], iqs=None)
            got = amp(mono(res, 2, 0), 1000.0)
            want = 2.1 * bb / 255.0 * FIX52 * law_b(aa)
            check(abs(db(got) - db(want)) <= 0.2, "tones", "%s: word 01 bit 22, beep 1000 Hz (word 44 = 44640000), word 52 = %08X: slot 0 %.5f (want 2.1 x %02X / 255 "
                  "x 4.11 x law B(%02X) = %.5f +-0.2 dB) [I 12a49a, 12a595]" % (nm, w52(bb, 0, aa), got, bb, aa, want))
        res = rx_run(W01_STOCK | B11 | B12_TONES, w52(0x80, 0x80, 0x40), img, tcmd=[(T.T_SET + 2, T.w50(0, beep=0x80, af=0x33)), (300.0, 0x44640000)], iqs=None)
        check(not any(res.net[2][0::2]) and amp(mono(res, 5), 1000.0) > 1e-4, "tones", "%s: bit 22 clear (bit 12 set: the beep is on the speaker, %.4f): slot 0 all zero" % (
            nm, amp(mono(res, 5), 1000.0)))
        # side tone: CW, word 43 = 600 Hz, word 00 bit 21 in receive (as txcheck stone)
        ss, aa = 0x20, 0x40
        words = [(T.T_SET, T.w22(T.M_CW)), (T.T_SET, T.w43(600)), (T.T_SET, T.w50(0x20, beep=0, af=0x33)), (T.T_SET, w52(0, ss, aa)), (T.T_SET, W01_STOCK | B22),
                 (T.T_SET + 1, RXW), (250.0, RXW | 1 << 21)]
        res = T.run(words, [], 0.45, image=img, dumps=(2, 5))
        got = amp(mono(res, 2, 0), 600.0)
        want = T.trunc7(ss) * FIX52 * law_b(aa)
        check(abs(db(got) - db(want)) <= 0.3, "tones", "%s: word 01 bit 22, side tone (word 00 bit 21, 600 Hz), word 52 = %08X: slot 0 %.5f (want 6 x trunc(0.7 x %02X) / 255 "
              "x 4.11 x law B(%02X) = %.5f +-0.3 dB) [I 12a7f0.. vector 2]" % (nm, w52(0, ss, aa), got, ss, aa, want))
        words[4] = (T.T_SET, W01_STOCK)
        res = T.run(words, [], 0.45, image=img, dumps=(2, 5))
        check(not any(res.net[2][0::2]), "tones", "%s: the same side tone with bit 22 clear: slot 0 all zero" % nm)


B12_TONES = 1 << 12


# ---------------------------------------------------------------------------------------------
# txmix
# ---------------------------------------------------------------------------------------------
def tx_run(w00, w01, mic=None, bt=None, secs=0.5, img=None):
    ni = ([(7, mic)] if mic else []) + ([(0, bt)] if bt else [])
    return T.run(T.settings(T.M_USB) + [(T.T_SET, 0x7E0A0000), (T.T_SET, w01), (T.T_TX, w00)], ni, secs, image=img, dumps=(4,))   # (25Q: 0 dB, the x 1.0 of 25O)


def group_txmix():
    za = lambda r, f: camp(iq(r)[-8192:], f)
    ref = tx_run(T.W_TX, W01_STOCK, mic="r:1000:-40")
    am = za(ref, 1000.0)
    want = 0.01 * 4 * T.FULL
    check(abs(db(am) - db(want)) <= 0.5, "txmix", "reference: MIC1 1000 Hz at -40 dBFS (after the make-up), word 58 byte 0 = 80, USB: |z| %.5f at +1000 Hz (want 0.01 x 4 "
          "x 0.70087 = %.5f +-0.5 dB)" % (am, want))
    cases = [
        ("word 01 bit 10 set (stock), BT MOD 1000 Hz -40 dBFS alone", T.W_TX, W01_STOCK, None, "l:1000:-40", "off"),
        ("word 01 bit 10 clear, BT MOD alone", T.W_TX, W01_STOCK & ~B10, None, "l:1000:-40", "on"),
        ("word 00 bit 5, word 01 bit 10 set, BT MOD alone", T.W_TX | 0x20, W01_STOCK, None, "l:1000:-40", "on"),
        ("word 00 bit 5, word 01 bit 10 clear (not doubled), BT MOD alone", T.W_TX | 0x20, W01_STOCK & ~B10, None, "l:1000:-40", "on"),
        ("word 00 bit 2 (MIC1 muted), word 01 bit 10 clear, BT MOD alone", T.W_TX | 0x04, W01_STOCK & ~B10, None, "l:1000:-40", "on"),
        ("word 00 bit 2, word 01 bit 10 set, BT MOD alone", T.W_TX | 0x04, W01_STOCK, None, "l:1000:-40", "off"),
    ]

    def one(c):
        return tx_run(c[1], c[2], mic=c[3], bt=c[4])
    res = T.pmap(one, cases)
    for c, r in zip(cases, res):
        a = za(r, 1000.0)
        if c[5] == "on":
            ok = abs(db(a) - db(am)) <= 0.2
            txt = "want the reference's %.5f +-0.2 dB" % am
        else:
            ok = db(a) < db(am) - 80
            txt = "want < reference - 80 dB"
        check(ok, "txmix", "%s: |z| %.6f at +1000 Hz (%s)" % (c[0], a, txt))
    # bit 5 already in receive (SPORT0 A running before the key; tx_begin writes SPCTL0 again), then keyed with bit 5, unkeyed, keyed again
    r = T.run(T.settings(T.M_USB) + [(T.T_SET, 0x7E0A0000), (T.T_SET, W01_STOCK), (T.T_SET + 1, RXW | 0x20), (260.0, T.W_TX | 0x20), (420.0, RXW | 0x20), (470.0, T.W_TX | 0x20)],
              [(0, "l:1000:-40")], 0.85, dumps=(4,), extra=["--dw", BT_DW])
    a = za(r, 1000.0)
    check(abs(db(a) - db(am)) <= 0.2 and r.dw[BT][15] == 1, "txmix", "word 00 bit 5 in receive from 201 ms (SPORT0 A on), keyed 260..420 ms and again from 470 ms "
          "with bit 5: |z| %.6f at +1000 Hz in the second key (want the reference's %.5f +-0.2 dB)" % (a, am))
    # MIC1 out of the mix with bit 5 / bit 2; in it with bit 10 clear alone (both sum)
    cases = [
        ("word 00 bit 5: MIC1 700 Hz + BT MOD 1000 Hz", T.W_TX | 0x20, W01_STOCK, "r:700:-40", "l:1000:-40", (0, 1)),
        ("word 00 bit 2 + word 01 bit 10 clear: MIC1 700 Hz + BT MOD 1000 Hz", T.W_TX | 0x04, W01_STOCK & ~B10, "r:700:-40", "l:1000:-40", (0, 1)),
        ("word 01 bit 10 clear: MIC1 700 Hz + BT MOD 1000 Hz (both)", T.W_TX, W01_STOCK & ~B10, "r:700:-40", "l:1000:-40", (1, 1)),
        ("stock (bit 10 set): MIC1 700 Hz + BT MOD 1000 Hz", T.W_TX, W01_STOCK, "r:700:-40", "l:1000:-40", (1, 0)),
    ]
    res = T.pmap(one, cases)
    for c, r in zip(cases, res):
        a7, a10 = za(r, 700.0), za(r, 1000.0)
        ok = all((abs(db(a) - db(am)) <= 0.5) if w else (db(a) < db(am) - 80) for a, w in zip((a7, a10), c[5]))
        check(ok, "txmix", "%s: |z| %.6f at +700 Hz (MIC1 %s), %.6f at +1000 Hz (BT MOD %s)" % (c[0], a7, "in" if c[5][0] else "out", a10, "in" if c[5][1] else "out"))


# ---------------------------------------------------------------------------------------------
# vox
# ---------------------------------------------------------------------------------------------
def group_vox():
    W_RXV = 0x00400302
    att, rel = T.vox_thr(0x40)
    h = T.vox_h(1000.0)
    d = lambda a: 20 * math.log10(a)
    a_on, a_off = 1.3 * att / h, 0.7 * att / h

    def vox(w00, w01, bt=None, mic=None):
        ni = ([(0, "l:1000:%g" % d(bt))] if bt else []) + ([(7, "r:1000:%g" % d(mic))] if mic else [])
        res = T.run_dw([(T.T_SET, 0x7E0A0000), (T.T_SET, w00), (T.T_SET, w01), (T.T_SET, 0x57400000)], ni, 0.9)   # (25Q: 0 dB)
        return T.cl0(res)
    cases = [(W_RXV | 0x20, W01_STOCK, a_on, None, 1, "word 00 bit 5, BT MOD at 1.3 x the attack threshold"),
             (W_RXV | 0x20, W01_STOCK, a_off, None, 0, "word 00 bit 5, BT MOD at 0.7 x"),
             (W_RXV, W01_STOCK & ~B10, a_on, None, 0, "bit 5 clear (word 01 bit 10 clear), BT MOD at 1.3 x: the detector stays on MIC1"),
             (W_RXV | 0x20, W01_STOCK, None, a_on, 0, "word 00 bit 5, MIC1 at 1.3 x, BT MOD silent: MIC1 is not the source"),
             (W_RXV | 0x24, W01_STOCK, a_on, None, 1, "word 00 bits 5 + 2, BT MOD at 1.3 x: bit 2 mutes MIC1 only")]
    res = T.pmap(lambda c: vox(c[0], c[1], c[2], c[3]), cases)
    for c, r in zip(cases, res):
        check(bool(r >> 5 & 1) == bool(c[4]), "vox", "%s: class-0 word %08X, bit 5 %s (want %s)" % (c[5], r, r >> 5 & 1, c[4]))


# ---------------------------------------------------------------------------------------------
# dbg
# ---------------------------------------------------------------------------------------------
def answer(res, t_ms):
    """the first reply word after the query at t_ms (model time) that is not a status word (class 1 / 2) or a class-0 word"""
    c0 = t_ms * 245760
    for cyc, w in res.replies:
        if cyc > c0 and w >> 28 not in (0, 1, 2):
            return w
    return None


def group_dbg():
    import struct
    fb = lambda w: struct.unpack("<f", struct.pack("<I", w))[0] if w is not None else float("nan")
    secs = 1.6
    tq = [(1400.0, 0xE0000070), (1500.0, 0xE000006E), (1520.0, 0xE000006F), (1540.0, 0xE0000070), (1560.0, 0xE000006E)]
    words = [(T.T_SET, W01_STOCK), (T.T_SET + 1, RXW | 0x20)] + tq
    res = T.run(words, [(0, "l:1000:-20")], secs, dumps=(4,), extra=["--dw", BT_DW])
    s0 = stim_first(res, 0)
    st0, pk, ms, st, pk2 = [answer(res, t) for t, _ in tq]
    el = (1520.0 * 245760 - (s0 or 0)) / 245.76e6
    want_ms = 0.005 * (1 - math.exp(-el / 0.5))
    check(pk is not None and abs(fb(pk) - 0.1) < 0.002, "dbg", "receive, word 00 bit 5 (word 01 = %08X), BT MOD 1000 Hz at -20 dBFS: E000006E -> %s = %.5f (want the peak 0.1)" % (
        W01_STOCK, "%08x" % pk if pk is not None else "none", fb(pk)))
    check(ms is not None and abs(fb(ms) / want_ms - 1) < 0.05, "dbg", "E000006F -> %s = %.6f (want the mean square 0.005 x (1 - exp(-%.3f s / 0.5 s)) = %.6f +-5 %%; "
          "SPORT0 A from %.1f ms)" % ("%08x" % ms if ms is not None else "none", fb(ms), el, want_ms, (s0 or 0) / 245760.0))
    dn = ((st or 0) & 0x1FFFFFFF) - ((st0 or 0) & 0x1FFFFFFF)
    check(st is not None and st0 is not None and st >> 29 == 0b111 and abs(dn - 140 * 48) <= 48, "dbg", "E0000070 at 1400 / 1540 ms -> %s / %s: bits 31..29 = SPORT0 A on, "
          "BTON, BTSEL; %d words in between (want one per frame: 6720 +-48)" % ("%08x" % st0 if st0 is not None else "none", "%08x" % st if st is not None else "none", dn))
    check(pk2 is not None and abs(fb(pk2) - 0.1) < 0.002, "dbg", "E000006E again 60 ms later: %.5f (the read restarted it; the tone is still there)" % fb(pk2))
    # receive without bit 5 (stock word 01, and word 01 bit 10 clear = ICOM's start-up state): SPORT0 A stays off, nothing is read
    for w01 in (W01_STOCK, W01_STOCK & ~B10):
        res = T.run([(T.T_SET, w01), (T.T_SET + 1, RXW)], [(0, "l:1000:-20")], 0.6, dumps=(4,), extra=["--dw", BT_DW])
        spctl0 = res.iop.get("00c00")
        check(res.dw[BT][14] == 0 and (spctl0 is None or spctl0[2] == 0) and stim_first(res, 0) is None, "dbg", "receive, word 00 bit 5 clear, word 01 = %08X (BTON %d): BT MOD words read %d, SPCTL0 "
              "%s, net 0 never fetched (want 0 words, SPCTL0 never set: SPORT0 A off in receive as before 25O)" % (w01, res.dw[BT][16], res.dw[BT][14], "last written %08x" % spctl0[2] if spctl0 else "never written"))
    # bit 5 set, then cleared again: SPORT0 A on, then off
    res = T.run([(T.T_SET, W01_STOCK), (T.T_SET + 1, RXW | 0x20), (300.0, RXW)], [(0, "l:1000:-20")], 0.5, dumps=(4,), extra=["--dw", BT_DW])
    spctl0 = res.iop.get("00c00")
    n = res.dw[BT][14]
    check(spctl0 is not None and spctl0[2] == 0 and 90 * 48 <= n <= 105 * 48, "dbg", "word 00 bit 5 from 201 to 300 ms in receive: %d BT MOD words (want ~99 ms x 48), SPCTL0 "
          "last written %s (want 0)" % (n, "%08x" % spctl0[2] if spctl0 else "never"))
    # transmitting with word 01 bit 10 clear (BT MOD in the mix; tx_begin turns SPORT0 A on, as before): the words are counted, the peak word works
    res = T.run(T.settings(T.M_USB) + [(T.T_SET, W01_STOCK & ~B10), (T.T_TX, T.W_TX), (450.0, 0xE000006E)], [(0, "l:1000:-20")], 0.5, dumps=(4,), extra=["--dw", BT_DW])
    pk = answer(res, 450.0)
    check(pk is not None and abs(fb(pk) - 0.1) < 0.002 and res.dw[BT][14] > 9000, "dbg", "transmitting, word 01 bit 10 clear (BT MOD in the mix): E000006E %.5f (want 0.1), "
          "%d BT MOD words read" % (fb(pk), res.dw[BT][14]))


# ---------------------------------------------------------------------------------------------
# gain (25Q / 25R): 7E 0A 00 gg = the BT MOD gain in dB, after its DC block, before the mix (and on the VOX detector's BT input)
# ---------------------------------------------------------------------------------------------
def w7e0a(gg):
    return 0x7E0A0000 | (gg & 0xFF)


def group_gain():
    import struct
    fb = lambda w: struct.unpack("<f", struct.pack("<I", w))[0] if w is not None else float("nan")
    za = lambda r, f: camp(iq(r)[-8192:], f)
    ref = tx_run(T.W_TX, W01_STOCK, mic="r:1000:-40")
    am = za(ref, 1000.0)

    def run_bt(gw, w00, w01, mic=None, bt=None, secs=0.5):
        ni = ([(7, mic)] if mic else []) + ([(0, bt)] if bt else [])
        pre = [(T.T_SET, gw)] if gw is not None else []
        return T.run(T.settings(T.M_USB) + pre + [(T.T_SET, w01), (T.T_TX, w00)], ni, secs, dumps=(4,))
    # BT MOD alone (word 00 bit 5) at -40 - g dBFS with gain g: the reference's level (MIC1 at -40 dBFS after the make-up)
    cases = [("no 7E 0A (default +20 dB)", None, -60.0), ("7E 0A 00 00 (0 dB)", w7e0a(0), -40.0), ("7E 0A 00 0A (+10 dB)", w7e0a(10), -50.0),
             ("7E 0A 00 13 (+19 dB, 1 dB steps)", w7e0a(19), -59.0), ("7E 0A 00 1E (+30 dB)", w7e0a(30), -70.0),
             ("7E 0A 00 40 (larger than 30: +30 dB)", w7e0a(0x40), -70.0), ("7E 0A 00 FF (+30 dB)", w7e0a(0xFF), -70.0)]
    res = T.pmap(lambda c: run_bt(c[1], T.W_TX | 0x20, W01_STOCK, bt="l:1000:%g" % c[2]), cases)
    for c, r in zip(cases, res):
        a = za(r, 1000.0)
        check(abs(db(a) - db(am)) <= 0.2, "gain", "%s, word 00 bit 5, BT MOD 1000 Hz at %g dBFS: |z| %.6f at +1000 Hz (want the reference's %.5f +-0.2 dB: "
              "MIC1 at -40 dBFS)" % (c[0], c[2], a, am))
    # MIC1 is never scaled: +30 dB with BT MOD in the mix (word 01 bit 10 clear, BT silent) and with it out (stock)
    cases = [("+30 dB, word 01 bit 10 clear (BTON), MIC1 700 Hz -40 dBFS, no BT MOD", w7e0a(30), T.W_TX, W01_STOCK & ~B10),
             ("+30 dB, stock word 01 (BT MOD out), MIC1 700 Hz -40 dBFS", w7e0a(30), T.W_TX, W01_STOCK),
             ("default +20 dB, word 01 bit 10 clear, MIC1 700 Hz -40 dBFS, no BT MOD", None, T.W_TX, W01_STOCK & ~B10)]
    res = T.pmap(lambda c: run_bt(c[1], c[2], c[3], mic="r:700:-40"), cases)
    for c, r in zip(cases, res):
        a = za(r, 700.0)
        check(abs(db(a) - db(am)) <= 0.2, "gain", "%s: |z| %.6f at +700 Hz (want the reference's %.5f +-0.2 dB: MIC1 not scaled)" % (c[0], a, am))
    # clip safe: BT MOD at -6 dBFS with +30 dB: the limiter / ALC chain holds the SSB ceiling, nothing blows up
    r = run_bt(w7e0a(30), T.W_TX | 0x20, W01_STOCK, bt="l:1000:-6")
    z = iq(r)[-9600:]
    mx = max(abs(v) for v in z) if z else float("nan")
    check(z and mx <= T.SSB_LIM * 1.02 and mx > 0.5 * T.SSB_LIM, "gain", "BT MOD 1000 Hz at -6 dBFS x +30 dB (= +24 dBFS into the chain): largest |z| %.5f in the last "
          "200 ms (want <= the SSB ceiling %.5f + 2 %%, and the chain driven: > half of it)" % (mx, T.SSB_LIM))
    # VOX on BT MOD (word 00 bit 5) sees the gain: the default +20 dB trips at 1.3 x the attack threshold / 10, not at 0.7 x / 10
    W_RXV = 0x00400302
    att, rel = T.vox_thr(0x40)
    h = T.vox_h(1000.0)
    d = lambda x: 20 * math.log10(x)
    vcases = [(None, 1.3 * att / h / 10, 1, "default +20 dB, BT MOD at 1.3 x the attack threshold - 20 dB"),
              (None, 0.7 * att / h / 10, 0, "default +20 dB, BT MOD at 0.7 x the attack threshold - 20 dB"),
              (w7e0a(0), 0.7 * att / h, 0, "0 dB, BT MOD at 0.7 x the attack threshold")]
    vres = T.pmap(lambda c: T.cl0(T.run_dw(([(T.T_SET, c[0])] if c[0] is not None else []) + [(T.T_SET, W_RXV | 0x20), (T.T_SET, W01_STOCK), (T.T_SET, 0x57400000)],
                                           [(0, "l:1000:%g" % d(c[1]))], 0.9)), vcases)
    for c, r in zip(vcases, vres):
        check(bool(r >> 5 & 1) == bool(c[2]), "gain", "VOX, word 00 bit 5, %s: class-0 word %08X, bit 5 %s (want %s)" % (c[3], r, r >> 5 & 1, c[2]))
    # readbacks: E0000071 = 80000000 | gg (the gain in effect; bit 31: an image with the gain), E0000072 = the BT term's mean square at the mix (E6F x gain^2): the radio's
    # measured headset level (RMS -41 dBFS = a sine of peak -38 dBFS) reads about -21 dBFS with the default
    tq = [(1500.0, 0xE0000071), (1520.0, 0xE000006F), (1540.0, 0xE0000072), (1560.0, w7e0a(7)), (1580.0, 0xE0000071), (1600.0, 0xE0000072), (1620.0, 0xE000006F)]
    words = [(T.T_SET, W01_STOCK), (T.T_SET + 1, RXW | 0x20)] + tq
    r = T.run(words, [(0, "l:1000:%g" % (-41.0 + 3.0103))], 1.7, dumps=(4,))
    g0, ms, mx0, g7, mx7, ms7 = [answer(r, t) for t, w in tq if w != w7e0a(7)]
    s0 = stim_first(r, 0)
    el = (1520.0 * 245760 - (s0 or 0)) / 245.76e6
    want_ms = 10 ** (-4.1) * (1 - math.exp(-el / 0.5))
    check(g0 == 0x80000014, "gain", "E0000071 with no 7E 0A -> %s (want 80000014: bit 31 + 20 dB, the default)" % ("%08x" % g0 if g0 is not None else "none"))
    check(ms is not None and abs(fb(ms) / want_ms - 1) < 0.05, "gain", "E000006F, BT MOD sine at RMS -41 dBFS -> %.4e (want %.4e +-5 %%: the settling mean square)" % (fb(ms), want_ms))
    rdb = 10 * math.log10(fb(mx0)) if mx0 and fb(mx0) > 0 else float("nan")
    check(mx0 is not None and abs(fb(mx0) / (fb(ms) * 100.0) - 1) < 0.02 and abs(rdb - 10 * math.log10(want_ms * 100.0)) < 0.3, "gain",
          "E0000072 -> %.4e = RMS %.2f dBFS at the mix (want E6F x 100 +-2 %%: -41 dBFS + 20 dB = about -21 dBFS once settled)" % (fb(mx0), rdb))
    check(g7 == 0x80000007 and mx7 is not None and ms7 is not None and abs(fb(mx7) / (fb(ms7) * 10 ** 0.7) - 1) < 0.03, "gain",
          "after 7E 0A 00 07: E0000071 -> %s (want 80000007), E0000072 / E000006F = %.3f (want 10^0.7 = 5.012 +-3 %%)" % (
              "%08x" % g7 if g7 is not None else "none", fb(mx7) / fb(ms7) if ms7 and fb(ms7) else float("nan")))
    # dsp_rx (TX_ENABLE = 0) takes no 7E 0A: E0000071 reads the default, E0000072 0
    r = T.run([(T.T_SET, W01_STOCK), (T.T_SET + 1, RXW | 0x20), (300.0, w7e0a(3)), (320.0, 0xE0000071), (340.0, 0xE0000072)], [(0, "l:1000:-20")], 0.4, image=T.RXIMAGE, dumps=(5,))
    a1, a2 = answer(r, 320.0), answer(r, 340.0)
    check(a1 == 0x80000014 and (a2 is None or fb(a2) == 0.0), "gain", "dsp_rx: 7E 0A 00 03 ignored: E0000071 -> %s (want 80000014), E0000072 -> %s (want 0: no BT MOD read; a 0 reply reads as a class-0 word, i.e. none)" % (
        "%08x" % a1 if a1 is not None else "none", "%08x" % a2 if a2 is not None else "none"))


# ---------------------------------------------------------------------------------------------
# same
# ---------------------------------------------------------------------------------------------
def ic553_of(radio_file, d):
    """a 2 MiB runner image (tools/mkic553.py layout) from a delivered SD-card file (IC553 bytes from 0x040008, no tag)"""
    b = open(radio_file, "rb").read()
    img = b"\xff" * 0x40000 + b"00010000" + b
    img += b"\xff" * (0x200000 - len(img))
    p = os.path.join(d, os.path.basename(radio_file) + "_ic553.bin")
    open(p, "wb").write(img)
    return p


def cmp_nets(a, b, step=2, maxf=3):
    """'equal' (bit for bit), 'equal, shifted k frames' (the same words, the stream starting k frames later / earlier: the frame in which
    a command word is taken depends on the program's length), or 'DIFFERS'"""
    if a == b:
        return "equal", True
    n = min(len(a), len(b))
    if a[:n] == b[:n] and abs(len(a) - len(b)) <= maxf * step:
        return "equal for %d words, then %d frame(s) %s (the last word taken a frame later / earlier)" % (n, abs(len(a) - len(b)) // step, "longer" if len(b) > len(a) else "shorter"), True
    for k in range(1, maxf + 1):
        s = k * step
        n = min(len(a), len(b)) - s
        if n > 0.9 * len(a) and a[s:s + n] == b[:n]:
            return "equal, %d frame(s) earlier" % k, True
        if n > 0.9 * len(a) and a[:n] == b[s:s + n]:
            return "equal, %d frame(s) later" % k, True
    return "DIFFERS", False


def group_same():
    """receive: DAX_DET2 and the speaker bit for bit (a whole-stream shift of k frames reported as such). transmit: with the internal test
    tone (7E 02 03 00: no input sampled) DFX_TXIF bit for bit; with codec inputs the levels (the newest-word rule of tx_rdmic makes the
    sampled sequence depend on where in the frame the inputs are read, i.e. on the program's length: not comparable bit for bit)."""
    d = tempfile.mkdtemp(prefix="bt_same_")
    try:
        old_n = ic553_of(REF25N, d)
        rxw = [(T.T_SET, T.w22(T.M_USB)), (T.T_SET, T.w50(0x20, af=0x40)), (T.T_SET, 0x51808064), (T.T_SET, 0x52808033), (T.T_SET, W01_STOCK | B11 | B14 | B12_TONES),
               (T.T_SET + 1, RXW), (300.0, 0x44640000), (320.0, 0x44000000)]
        bt_ni = [(0, "l:1500:-20;r:2000:-30"), (7, "r:700:-30")]
        spec = {"rx": (rxw, [(0, "l:1000:-20")], ["--iq", "t:1000:-40"], (2, 5)),
                "tt": (T.settings(T.M_USB) + [(T.T_SET, 0x52808033), (T.T_SET, W01_STOCK), (T.T_SET, 0x7E020300), (T.T_TX, T.W_TX)], bt_ni, [], (2, 4, 5)),
                "tt0": (T.settings(T.M_USB) + [(T.T_SET, 0x7E020300), (T.T_TX, T.W_TX)], bt_ni, [], (4, 5)),
                "tx": (T.settings(T.M_USB, usb=0x64) + [(T.T_SET, 0x52808033), (T.T_SET, W01_STOCK), (T.T_TX, 0x00800510)], bt_ni, [], (2, 4, 5))}
        txt = {"rx": "receive, USB tone, beep 300..320 ms, stock word 01 + gate + USB AF + tones, word 52 = 52808033, BT MOD present",
               "tt": "transmit, the 7E 02 03 test tone, stock word 01, BT MOD / USB MOD / MIC1 signals present",
               "tt0": "transmit, the 7E 02 03 test tone, the runner's start-up word 01 (bit 10 CLEAR until its later 01845E50)",
               "tx": "transmit MIC1 700 Hz + USB MOD 2000 Hz (word 58 byte 2 = 64), BT MOD 1500 Hz on the L slot, stock word 01"}
        pairs = [(old_n, T.IMAGE, k, "25N against 25P's sources (dsp_trx)") for k in ("rx", "tt", "tt0", "tx")]
        if os.path.exists(REF25M):
            old_m = ic553_of(REF25M, d)
            pairs += [(old_m, CONVIMAGE, k, "25M against 25O's sources (dsp_trxconv)") for k in ("rx", "tt", "tx")]

        def run1(img, kind):
            w, ni, ex, du = spec[kind]
            return T.run(w, ni, 0.6, image=img, dumps=du, extra=ex)
        res = T.pmap(lambda p: (run1(p[0], p[2]), run1(p[1], p[2])), pairs)
        for p, (a, b) in zip(pairs, res):
            if p[2] == "tx":
                za, zb = iq(a)[-8192:], iq(b)[-8192:]
                lv = [(f, camp(za, f), camp(zb, f)) for f in (700.0, 2000.0, 1500.0)]
                ok = all(abs(db(x) - db(y)) <= 0.05 for f, x, y in lv[:2]) and max(lv[2][1], lv[2][2]) < 1e-4 * lv[0][1]
                check(ok, "same", "%s: %s: |z| old / new at +700 Hz %.5f / %.5f, +2000 Hz %.5f / %.5f (want equal +-0.05 dB), +1500 Hz (BT MOD) %.1e / %.1e (want none: < -80 dB re the 700 Hz tone, window leakage)" % (
                    txt["tx"], p[3], lv[0][1], lv[0][2], lv[1][1], lv[1][2], lv[2][1], lv[2][2]))
                continue
            cm = {n: cmp_nets(a.net[n], b.net[n]) for n in a.net}
            ln = {n: len(a.net[n]) for n in a.net}
            sig = any(a.net[4]) if 4 in a.net else any(a.net[5])
            check(all(v[1] for v in cm.values()) and all(ln.values()) and sig, "same", "%s: %s: %s" % (
                txt[p[2]], p[3], ", ".join("net %d %s (%d words)" % (n, cm[n][0], ln[n]) for n in sorted(cm))))
    finally:
        shutil.rmtree(d, ignore_errors=True)


GROUPS = {"rxout": group_rxout, "tones": group_tones, "txmix": group_txmix, "vox": group_vox, "dbg": group_dbg, "gain": group_gain, "same": group_same}


def main():
    global REF25N, REF25M, CONVIMAGE
    ap = argparse.ArgumentParser()
    ap.add_argument("--group", required=True, choices=list(GROUPS) + ["all"])
    ap.add_argument("--image")
    ap.add_argument("--rximage")
    ap.add_argument("--convimage")
    ap.add_argument("--run")
    ap.add_argument("--ref25n")
    ap.add_argument("--ref25m")
    a = ap.parse_args()
    if a.image:
        T.IMAGE = a.image
    if a.rximage:
        T.RXIMAGE = a.rximage
    if a.convimage:
        CONVIMAGE = a.convimage
    if a.run:
        T.RUNNER = a.run
    if a.ref25n:
        REF25N = a.ref25n
    if a.ref25m:
        REF25M = a.ref25m
    groups = list(GROUPS) if a.group == "all" else [a.group]
    rc = 0
    for g in groups:
        COUNT["pass"] = COUNT["fail"] = 0
        GROUPS[g]()
        print("RESULT %s %s (%d pass, %d fail)" % (g, "PASS" if not COUNT["fail"] else "FAIL", COUNT["pass"], COUNT["fail"]))
        rc |= 1 if COUNT["fail"] else 0
    sys.exit(rc)


if __name__ == "__main__":
    main()
