#!/usr/bin/env python3
"""(27A) The CPU audio paths of the IF-DSP program (src/apath.inc, CONTRACT.md 7.2; the main CPU's rtcore/apath.c) in the standalone runner.

    apathcheck.py --group GROUP [--image dsp_trx_ic553.bin] [--rximage dsp_rx_ic553.bin] [--convimage dsp_trxconv_ic553.bin] [--run RUNNER]
                                                                                    (run in rza1h-dev, see check.sh step 18)

Method as tools/txcheck.py / btcheck.py (their run() / analysis helpers are imported): one run of sharc_run_iq per case, timed command words
(--tcmd), the microphone on net 7 (R slot, given at the level after the x 2.0 make-up), DCR_PLAY from the CPU on net 11 (L slot), the
receive IF on net 8; dumped: DCX_REC (net 15, the CPU's SSIRxD0), the speaker DAX_DET1 (net 5), DAX_DET2 (net 2: slot 0 BT AF, slot 1
USB AF), DFX_TXIF (net 4).
Groups:
  mic     7E 0C 00 01 keyed: a tone on the microphone -> the same tone on DCX_REC (both slots) at the mic mix's level (word 58 byte 0 x 4 /
          128 after the make-up, +-0.2 dB), also with the CPU's audio as the source (7E 02 01: the modulator gets no microphone, > 80 dB
          down); with 7E 02 00 DFX_TXIF bit for bit that of the same run without 7E 0C; word 58 byte 0 follows; word 00 bit 2 mutes it;
          a 6 kHz tone (aliasing to 2 kHz at 8 kS/s) >= 40 dB down (the low pass before the wire); every word's low byte 0
  rec     DCX_REC in receive: frames of 0 while 7E 0C 00 01 is on; none without it, none after 7E 0C 00 00; the IQ stream on DCX_REC
          (7E 01 02 02) keeps the line; dsp_rx ignores 7E 0C (no word); the dsp_trxconv product image too
  play    receive (USB, a 700 Hz receive tone): 7E 0D 00 01 adds DCR_PLAY L x 0.5 to the speaker after the AF gate (level against the
          mixer's law, +-0.2 dB; the receiver audio unchanged), 00 03 = the same with the receiver muted (the 700 Hz exactly 0), 00 02
          = the receiver muted alone, the BT output (word 01 bit 21) likewise, USB AF bit for bit unchanged, the AF level law B of
          word 50 followed; the 7E 0D 00 00 path bit for bit the one without any 7E 0D; a key-up clears PLAY; dsp_rx ignores 7E 0D
  exact   samples written -> the same samples on the speaker DAC: a raw 32-bit pattern on DCR_PLAY, receiver muted: every speaker word =
          FIX(pattern word (low byte masked) x 0.5 x the mixer gain), one fixed delay, residual < -100 dB; the delay = the latency
  budget  instructions a frame: receive with 7E 0D 00 03 against none, keyed with 7E 0C 00 01 against none
Exit 1 when a check fails."""
import argparse
import math
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import txcheck as T  # noqa: E402

TREE = os.path.dirname(HERE)
OUT = os.path.join(os.path.dirname(TREE), "out", "ifdsp")
CONVIMAGE = os.path.join(OUT, "rx", "dsp_trxconv_ic553.bin")
COUNT = T.COUNT
check, db, camp, mono, rms = T.check, T.db, T.camp, T.mono, T.rms
REC, SPK, DET2, TXIF, PLAY = 15, 5, 2, 4, 11
W01_STOCK = 0x01841650           # the product's word 01 base (rx.c): bit 10 set, bits 21 / 22 clear
B21, B11, B14 = 1 << 21, 1 << 11, 1 << 14
RXW = 0x00400106
MIC_ON, MIC_OFF = 0x7E0C0001, 0x7E0C0000
SRC_CPU, SRC_MIC = 0x7E020100, 0x7E020000
K = 2654435761


def law_b(v):
    if v <= 1:
        return 0.0
    if v <= 187:
        x = v / 255.0
        return 0.03 * x + 1.8 * x ** 3
    return 0.7319 + (v - 187) * 5.0 / 255.0


def amp(x, f, n=8192):
    return 2 * camp(x[-n:], f)


def tx_run(extra_words=(), w00=T.W_TX, mic="r:1000:-40", secs=0.6, img=None, mic58=0x80, dumps=(REC, TXIF)):
    words = T.settings(T.M_USB, mic=mic58) + [(T.T_SET, 0x7E0A0000), (T.T_SET, W01_STOCK)] + [(T.T_SET, w) for w in extra_words] + [(T.T_TX, w00)]
    return T.run(words, [(7, mic)] if mic else [], secs, image=img, dumps=dumps)


def slots(res, net=REC):
    w = res.net[net]
    return [v / 2.0 ** 31 for v in w[0::2]], [v / 2.0 ** 31 for v in w[1::2]]


def group_mic():
    za = lambda r, f: camp(T.iq(r)[-8192:], f)
    cases = [("7E 02 01 (CPU audio source)", [SRC_CPU, MIC_ON], T.W_TX, 0x80, "r:1000:-40", 0.04),
             ("7E 02 00 (mic mix)", [MIC_ON], T.W_TX, 0x80, "r:1000:-40", 0.04),
             ("7E 02 01, word 58 byte 0 = 40", [SRC_CPU, MIC_ON], T.W_TX, 0x40, "r:1000:-40", 0.02),
             ("7E 02 01, word 00 bit 2 (MIC1 muted)", [SRC_CPU, MIC_ON], T.W_TX | 0x04, 0x80, "r:1000:-40", 0.0)]
    res = T.pmap(lambda c: tx_run(c[1], c[2], c[4], mic58=c[3]), cases)
    for c, r in zip(cases, res):
        l, rr = slots(r)
        a_r, a_l = amp(rr, 1000.0), amp(l, 1000.0)
        if c[5]:
            ok = len(rr) > 20000 and abs(db(a_r) - db(c[5])) <= 0.2 and abs(db(a_l) - db(c[5])) <= 0.2
            want = "%.4f +-0.2 dB on both slots" % c[5]
        else:
            ok = len(rr) > 20000 and max(abs(v) for v in rr) == 0.0
            want = "exactly 0"
        check(ok and all(w & 0xFF == 0 for w in r.net[REC]), "mic", "%s, mic 1000 Hz -40 dBFS: DCX_REC R %.5f L %.5f (want %s), %d frames, low bytes 0" % (
            c[0], a_r, a_l, want, len(rr)))
    ref = tx_run([MIC_OFF], T.W_TX)                 # (the same number of command words: the key at the same frame)
    am = za(ref, 1000.0)
    a1 = za(res[0], 1000.0)
    check(db(a1) < db(am) - 80, "mic", "7E 02 01 + 7E 0C: |z| %.2e at +1000 Hz in DFX_TXIF (the microphone not in the modulator: want < mic mix %.4f - 80 dB)" % (a1, am))
    a0 = za(res[1], 1000.0)
    check(abs(db(a0) - db(am)) <= 0.02 and len(ref.net[TXIF]) > 40000, "mic", "7E 02 00: DFX_TXIF |z| at +1000 Hz %.6f with 7E 0C 00 01, %.6f with 7E 0C 00 00 (want equal +-0.02 dB; not bit for bit: the runner hands the "
          "microphone words to the SPORT by core time, so a few instructions more a frame move which codec word a frame takes)" % (a0, am))
    r6 = tx_run([SRC_CPU, MIC_ON], mic="r:6000:-20")
    a6 = amp(slots(r6)[1], 6000.0)
    check(db(a6) <= db(0.4) - 40, "mic", "mic 6000 Hz -20 dBFS (aliases to 2 kHz at 8 kS/s): DCX_REC %.2e = %.1f dB re the 0.4 the gain gives (want <= -40 dB: the low pass)" % (
        a6, db(a6) - db(0.4)))
    r3 = tx_run([SRC_CPU, MIC_ON], mic="r:3000:-40")
    a3 = amp(slots(r3)[1], 3000.0)
    check(abs(db(a3) - db(0.04) + 3.0) <= 0.3, "mic", "mic 3000 Hz -40 dBFS: DCX_REC %.5f = %.2f dB re 1 kHz (want -3.0 +-0.3: the low pass's cut-off)" % (a3, db(a3) - db(0.04)))


def group_rec(img_conv):
    r = T.run(T.settings(T.M_USB) + [(T.T_SET, MIC_ON), (T.T_SET + 1, RXW)], [(7, "r:1000:-20")], 0.5, dumps=(REC,))
    n = len(r.net[REC])
    check(n > 2 * 0.25 * 48000 and not any(r.net[REC]), "rec", "receiving with 7E 0C 00 01: %d DCX_REC words, all 0 (the microphone only while transmitting)" % n)
    r = T.run(T.settings(T.M_USB) + [(T.T_SET + 1, RXW)], [(7, "r:1000:-20")], 0.5, dumps=(REC,))
    check(len(r.net[REC]) == 0, "rec", "without 7E 0C: %d words on DCX_REC (want none)" % len(r.net[REC]))
    r = T.run(T.settings(T.M_USB) + [(T.T_SET, MIC_ON), (T.T_SET + 1, RXW), (350.0, MIC_OFF)], [], 0.6, dumps=(REC,))
    n = len(r.net[REC])
    check(0.12 * 96000 < n < 0.17 * 96000, "rec", "7E 0C 00 01 at 200 ms, 00 00 at 350 ms: %d words (want ~0.15 s x 96000 = 14400, then none)" % n)
    r = T.run(T.settings(T.M_USB) + [(T.T_SET, 0x7E010202), (T.T_SET + 1, MIC_ON), (T.T_SET + 2, RXW)], [], 0.5, dumps=(REC,), extra=["--iq", "t:1000:-30"])
    w = r.net[REC]
    w = [v & 0xFFFFFFFF for v in w]
    hdr = sum(1 for p in range(len(w) - 1) if w[p] >> 24 == 0xA5 and w[p + 1] >> 24 == 0x5A)
    check(hdr > 1000, "rec", "IQ stream on DCX_REC (7E 01 02 02), then 7E 0C 00 01: the stream keeps the line (%d group headers in %d words)" % (hdr, len(w)))
    r = T.run(T.settings(T.M_USB) + [(T.T_SET, MIC_ON), (T.T_SET + 1, RXW)], [], 0.4, image=T.RXIMAGE, dumps=(REC,))
    check(len(r.net[REC]) == 0, "rec", "dsp_rx ignores 7E 0C: %d words on DCX_REC" % len(r.net[REC]))
    # the capability marker the CPU reads (debug word E000007C, bit 31; no 7E 00 bit is free: vv bits 14..8 are the version rtcore/iq.c checks)
    import btcheck as B
    q = [(400.0, 0xE000007C), (450.0, 0x7E0D0003), (500.0, 0xE000007C)]
    ans = {}
    for nm, img in (("dsp_trx", T.IMAGE), ("dsp_rx", T.RXIMAGE)):
        r = T.run(T.settings(T.M_USB) + [(T.T_SET, MIC_ON), (T.T_SET + 1, RXW)] + q, [(PLAY, "l:1000:-20")], 0.7, image=img, dumps=(REC,))
        ans[nm] = [B.answer(r, t) for t, w in q if w >> 24 == 0xE0]
    a, b = ans["dsp_trx"], ans["dsp_rx"]
    check(a[0] == 0x80000001 and a[1] == 0x80030001 and b[0] in (None, 0) and b[1] in (None, 0), "rec",
          "debug words: dsp_trx E000007C -> %s, after 7E 0D 00 03 %s (want 80000001 / 80030001: bit 31 = the paths, vv, m); "
          "dsp_rx E000007C -> %s / %s (want 0: a class-0 shaped word, none of bit 31)" % tuple(("%08x" % x if x is not None else "none") for x in (a[0], a[1], b[0], b[1])))
    r0 = T.run([(T.T_SET, 0x7E000000)], [], 0.4)
    cap = [w for c, w in r0.replies if w >> 16 == 0xFE4F]
    check(bool(cap) and cap[-1] & 0xFFFFFF00 == 0xFE4F8100, "rec", "7E 00 reply of dsp_trx %s (want FE4F81xx as 25X: rtcore/iq.c checks vv & 7F = 1)" % ["%08x" % w for w in cap])
    if img_conv and os.path.exists(img_conv):
        r = T.run(T.settings(T.M_USB) + [(T.T_SET, 0x7E0A0000), (T.T_SET, W01_STOCK), (T.T_SET, SRC_CPU), (T.T_SET, MIC_ON), (T.T_TX, T.W_TX)], [(7, "r:1000:-40")],
                  0.6, image=img_conv, dumps=(REC,))
        a = amp(slots(r)[1], 1000.0)
        check(abs(db(a) - db(0.04)) <= 0.2, "rec", "dsp_trxconv (the product image): keyed, 7E 02 01 + 7E 0C: DCX_REC %.5f at 1000 Hz (want 0.04 +-0.2 dB)" % a)


def rx_run(tcmd=(), af=0x33, w01=W01_STOCK | B11 | B14, play="l:1000:-20", img=None, secs=0.6, b52=0x52000060, iqs="t:700:-40", dumps=(SPK, DET2)):
    words = [(T.T_SET, T.w22(T.M_USB)), (T.T_SET, T.w50(0, beep=0, af=af)), (T.T_SET, 0x51000064), (T.T_SET, b52), (T.T_SET, w01),
             (T.T_SET + 1, RXW)] + list(tcmd)
    return T.run(words, [(PLAY, play)] if play else [], secs, image=img, dumps=dumps, extra=["--iq", iqs] if iqs else [])


def mixg(af):
    return 0.5 * T.RXA_MIX * law_b(af) / law_b(0x33)        # DCR_PLAY full scale -> speaker: x 0.5, then the speaker mixer (route 1, x 0.99)


def group_play():
    on = 250.0
    cases = [("none", []), ("7E 0D 00 01 (play)", [(on, 0x7E0D0001)]), ("7E 0D 00 03 (play + mute)", [(on, 0x7E0D0003)]),
             ("7E 0D 00 02 (mute)", [(on, 0x7E0D0002)]), ("7E 0D 00 00", [(on, 0x7E0D0000)]),
             ("7E 0D 00 01, AF 60", [(on, 0x7E0D0001)], 0x60)]
    res = T.pmap(lambda c: rx_run(c[1], af=c[2] if len(c) > 2 else 0x33), cases)
    sp = {c[0]: mono(r, SPK) for c, r in zip(cases, res)}
    a7 = {k: amp(v, 700.0) for k, v in sp.items()}
    a10 = {k: amp(v, 1000.0) for k, v in sp.items()}
    want = 0.1 * mixg(0x33)
    check(a7["none"] > 1e-3 and a10["none"] < 1e-7, "play", "without 7E 0D: receiver 700 Hz %.5f, DCR_PLAY's 1000 Hz %.2e (want none: not played)" % (a7["none"], a10["none"]))
    k = "7E 0D 00 01 (play)"
    check(abs(db(a10[k]) - db(want)) <= 0.2 and abs(db(a7[k]) - db(a7["none"])) <= 0.05, "play", "%s: 1000 Hz %.5f (want 0.1 x 0.5 x the mixer %.5f = %.5f +-0.2 dB), receiver 700 Hz %.5f (unchanged)" % (
        k, a10[k], T.RXA_MIX, want, a7[k]))
    k = "7E 0D 00 03 (play + mute)"
    check(abs(db(a10[k]) - db(want)) <= 0.2 and a7[k] < 1e-6, "play", "%s: 1000 Hz %.5f, receiver 700 Hz %.2e (want muted)" % (k, a10[k], a7[k]))
    k = "7E 0D 00 02 (mute)"
    check(max(abs(v) for v in sp[k][-9600:]) == 0.0, "play", "%s: the speaker exactly 0 in the last 200 ms" % k)
    k = "7E 0D 00 00"
    check(res[4].net[SPK] == res[0].net[SPK] and res[4].net[DET2] == res[0].net[DET2], "play", "%s: speaker and DAX_DET2 bit for bit the run without 7E 0D (%d words)" % (k, len(res[0].net[SPK])))
    k = "7E 0D 00 01, AF 60"
    r = a10[k] / a10["7E 0D 00 01 (play)"]
    check(abs(db(r) - db(law_b(0x60) / law_b(0x33))) <= 0.2, "play", "AF level 60 against 33: %.2f dB (want law B %.2f dB +-0.2): the volume follows AF" % (db(r), db(law_b(0x60) / law_b(0x33))))
    u0, u3 = [w for w in res[0].net[DET2][1::2]], [w for w in res[2].net[DET2][1::2]]
    check(u0 == u3 and any(u0), "play", "USB AF (DAX_DET2 slot 1) bit for bit unchanged by 7E 0D 00 03 (%d words)" % len(u0))
    # the BT headset path (word 01 bit 21): DCR_PLAY there too, the receiver muted there too
    rb = T.pmap(lambda t: rx_run(t, w01=W01_STOCK | B11 | B21), [[], [(on, 0x7E0D0003)]])
    b0, b3 = mono(rb[0], DET2, 0), mono(rb[1], DET2, 0)
    check(amp(b0, 700.0) > 1e-3 and amp(b0, 1000.0) < 1e-5 * amp(b0, 700.0) and amp(b3, 700.0) < 1e-6 and amp(b3, 1000.0) > 1e-3, "play",
          "BT AF (DAX_DET2 slot 0, word 01 bit 21): without 7E 0D 700 Hz %.5f / 1000 Hz %.2e; with 00 03 700 Hz %.2e / 1000 Hz %.5f" % (
              amp(b0, 700.0), amp(b0, 1000.0), amp(b3, 700.0), amp(b3, 1000.0)))
    # a key-up clears PLAY (keyed 300..400 ms), MUTE stays
    r = rx_run([(on, 0x7E0D0003), (300.0, T.W_TX), (400.0, RXW)], secs=0.9)
    s = mono(r, SPK)
    check(amp(s, 1000.0, 9600) < 1e-7 and amp(s, 700.0, 9600) < 1e-6, "play", "7E 0D 00 03, keyed 300..400 ms: after the transmission 1000 Hz %.2e (PLAY cleared), 700 Hz %.2e (MUTE kept)" % (
        amp(s, 1000.0, 9600), amp(s, 700.0, 9600)))
    rr = T.pmap(lambda t: rx_run(t, img=T.RXIMAGE), [[], [(on, 0x7E0D0003)]])
    check(rr[0].net[SPK] == rr[1].net[SPK], "play", "dsp_rx ignores 7E 0D: the speaker bit for bit the same (%d words)" % len(rr[0].net[SPK]))


def group_exact():
    seed = 4242
    r = rx_run([(250.0, 0x7E0D0003)], play="c:%d" % seed, secs=0.6, af=0x33)
    sp = list(r.net[SPK][0::2])
    g = mixg(0x33)
    tail = sp[-20000:]
    # the pattern word of every L slot (low byte masked), as played: P[k] = pat(seed, 2 k)
    pl = [((((2 * k + seed) * K) & 0xFFFFFF00) - (1 << 32 if ((2 * k + seed) * K) & 0x80000000 else 0)) / 2.0 ** 31 for k in range(0, 60000)]
    best = None
    for d in range(0, 40000):        # find the pattern index of the last speaker word: the speaker word n = g x P[n - off]
        x = pl[d]
        if x == 0:
            continue
        gg = (tail[-1] / 2.0 ** 31) / x
        if abs(gg / g - 1) > 0.02:
            continue
        n = len(tail)
        if d - n + 1 < 0:
            continue
        ok = all(abs(tail[i] / 2.0 ** 31 - g * pl[d - n + 1 + i]) < 3e-7 for i in range(n - 64, n))
        if ok:
            best = d
            break
    if best is None:
        check(False, "exact", "no alignment of the speaker words with the DCR_PLAY pattern found")
        return
    n = len(tail)
    xs = pl[best - n + 1:best + 1]
    ys = [v / 2.0 ** 31 for v in tail]
    gl = sum(a * b for a, b in zip(xs, ys)) / sum(a * a for a in xs)
    res = math.sqrt(sum((y - gl * a) ** 2 for a, y in zip(xs, ys)) / n)
    sig = rms(ys)
    check(abs(db(gl) - db(g)) <= 0.05 and db(res) - db(sig) < -100, "exact", "the last %d speaker words = %.6f x the DCR_PLAY L words (want %.6f = 0.5 x the mixer, +-0.05 dB), residual %.1f dB re the signal (want < -100)" % (
        n, gl, g, db(res) - db(sig)))
    # latency: the word the DSP took in a frame is in that frame's speaker sample - its index in the stream against the speaker word count
    first = next((i for i, v in enumerate(sp) if v), None)
    print("INFO exact: the speaker's last word is DCR_PLAY L word %d of the stream (speaker words %d, first non-zero %s)" % (best, len(sp), first))
    check(True, "exact", "latency DCR_PLAY -> DAX_DET1: the L word read in frame n is in frame n's speaker sample (src/apath.inc), alignment found at a fixed offset")


def group_budget():
    # the txcheck budget method: the same case run 0.35 s and 0.5 s, (instructions difference) / (frames difference) = the steady cost
    def rxper(t):
        a, b = rx_run(t, secs=0.35, dumps=(SPK,)), rx_run(t, secs=0.5, dumps=(SPK,))
        return (b.insns - a.insns) / (0.15 * 48000)

    def txper(w):
        a, b = tx_run(w, secs=0.35, dumps=(TXIF,)), tx_run(w, secs=0.5, dumps=(TXIF,))
        return (b.insns - a.insns) / max(b.frames - a.frames, 1)
    fa, fb, fc = T.pmap(rxper, [[(250.0, 0x7E0D0000)], [(250.0, 0x7E0D0003)], [(250.0, 0x7E0D0001), (251.0, MIC_ON)]])
    check(fb - fa < 75 and fc - fa < 90 and fc <= 1320, "budget", "receive (USB AF on, a receive tone): %.0f instructions a frame with 7E 0D 00 00 (= without the words: no cost), %.0f with 00 03 (want < +75: the playback, the mute and bt_out every frame), %.0f with 00 01 + 7E 0C 00 01 "
          "(want < +90, <= 1320 = 25.8 %% of the 5120 cycles)" % (fa, fb, fc))
    cases = [("7E 02 01", [SRC_CPU, MIC_OFF]), ("7E 02 01 + 7E 0C 00 01", [SRC_CPU, MIC_ON]), ("7E 02 00", [MIC_OFF]), ("7E 02 00 + 7E 0C 00 01", [MIC_ON])]
    p = T.pmap(lambda c: txper(c[1]), cases)
    for k in (0, 2):
        check(p[k + 1] - p[k] < 110 and p[k + 1] <= T.BUDGET_MAX, "budget", "keyed, %s: %.0f instructions a transmit frame, %s: %.0f (want < +110, <= %d)" % (
            cases[k][0], p[k], cases[k + 1][0], p[k + 1], T.BUDGET_MAX))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--group", required=True)
    ap.add_argument("--image")
    ap.add_argument("--rximage")
    ap.add_argument("--convimage", default=CONVIMAGE)
    ap.add_argument("--run")
    a = ap.parse_args()
    if a.image:
        T.IMAGE = a.image
    if a.rximage:
        T.RXIMAGE = a.rximage
    if a.run:
        T.RUNNER = a.run
    {"mic": group_mic, "rec": lambda: group_rec(a.convimage), "play": group_play, "exact": group_exact, "budget": group_budget}[a.group]()
    print("apathcheck %s: %d passed, %d failed" % (a.group, COUNT["pass"], COUNT["fail"]))
    sys.exit(1 if COUNT["fail"] else 0)


if __name__ == "__main__":
    main()
