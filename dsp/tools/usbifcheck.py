#!/usr/bin/env python3
"""Exercise the USB 12 kHz IF path in the SHARC runner."""
import argparse
import math

import btcheck as B
import txcheck as T

SELECT = 0x7E0F0001
AF = 0x7E0F0000
W01 = B.W01_STOCK | B.B11 | B.B14 | B.B21


def run(image, offset=3000, select=SELECT, secs=0.5, extra=(), netin=(), iq_mode=0, stimulus=None):
    words = T.settings(T.M_USB) + [
        (T.T_SET, 0x51000064), (T.T_SET, B.w52(0, 0, 0x60)),
        (T.T_SET, W01), (T.T_SET + 1, T.W_RX),
        (220, 0x7E010000 | iq_mode << 8), (250, select),
    ] + list(extra)
    return T.run(words, netin, secs, image=image, dumps=(2, 5),
                 extra=["--iq", stimulus or "t:%g:-20" % offset])


def amp(samples, hz):
    return 2 * T.camp(samples[-8192:], hz)


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--image", required=True)
    p.add_argument("--baseimage", required=True)
    p.add_argument("--run", required=True)
    args = p.parse_args()
    T.RUNNER = args.run
    fail = 0

    def check(ok, text):
        nonlocal fail
        print("%s %s" % ("PASS" if ok else "FAIL", text), flush=True)
        fail += not ok

    levels = {}
    for hz in (-10000, -3000, 0, 3000, 10000, -12000, 12000):
        r = run(args.image, offset=hz)
        x = T.mono(r, 2, 1)
        a = amp(x, 12000 + hz)
        levels[hz] = a
        if abs(hz) < 12000:
            mirror = amp(x, 12000 - hz) if hz else 0
            check(len(x) > 16000 and a > 0.01 and (not hz or T.db(mirror / a) < -55),
                  "offset %+d Hz: amplitude %.6f, mirror %.1f dBc" %
                  (hz, a, T.db(mirror / a) if hz else -240))
        else:
            check(T.rms(x[-8192:]) < 0.00002,
                  "offset %+d Hz: stop-band RMS %.8f" % (hz, T.rms(x[-8192:])))
    check(max(abs(T.db(levels[f] / levels[0])) for f in (-10000, -3000, 3000, 10000)) < 0.1,
          "IF passband is flat to +/-10 kHz within 0.1 dB")

    for db in (-85, -60, -20, -3):
        x = T.mono(run(args.image, stimulus="t:3000:%d" % db), 2, 1)
        amplitude = amp(x, 15000)
        peak = max(abs(v) for v in x[-8192:])
        check(0.03 < amplitude < 0.4 and peak < 0.8,
              "input %d dBFS: output amplitude %.6f, peak %.6f" % (db, amplitude, peak))

    x = T.mono(run(args.image, stimulus="t:3000:-110"), 2, 1)
    amplitude = amp(x, 15000)
    check(0.01 < amplitude < 0.025, "weak input reaches bounded maximum gain: %.6f" % amplitude)

    x = T.mono(run(args.image, stimulus="fm:-85:1200:2500"), 2, 1)[-10000:]
    mixed = [v * (1, -1j, -1, 1j)[n % 4] for n, v in enumerate(x)]
    baseband = [sum(mixed[n-3:n+1]) / 4 for n in range(3, len(mixed))]
    discriminated = [math.atan2((b * a.conjugate()).imag, (b * a.conjugate()).real)
                     for a, b in zip(baseband, baseband[1:])]
    deviation = amp(discriminated, 1200) * 48000 / (2 * math.pi)
    check(abs(deviation - 2500) < 100, "weak FM tone deviation %.1f Hz (expected 2500)" % deviation)

    x = T.mono(run(args.image, stimulus="t:-3000:-60;t:3000:-72"), 2, 1)
    ratio = T.db(amp(x, 9000) / amp(x, 15000))
    check(abs(ratio - 12) < 0.5, "two-tone level difference %.2f dB (expected 12)" % ratio)

    stepped = run(args.image, secs=1.3,
                  stimulus="t:3000:-70;t:-3000:-50@400:500")
    sx = T.mono(stepped, 2, 1)
    peak = max(abs(v) for v in sx)
    weak_again = amp(sx, 15000)
    check(peak < 0.8 and weak_again > 0.03,
          "strong adjacent burst: peak %.6f, weak-tone recovery %.6f" % (peak, weak_again))

    base = run(args.baseimage, select=AF)
    ref = run(args.image, select=AF)
    speaker_match = B.cmp_nets(base.net[5][-20000:], ref.net[5][-20000:])
    check(base.net[2] == ref.net[2] and speaker_match[1],
          "AF default matches previous DSP on USB, Bluetooth and speaker (%s)" % speaker_match[0])

    active = run(args.image)
    check(abs(T.db(amp(T.mono(active, 5), 3000) / amp(T.mono(ref, 5), 3000))) < 0.1
          and abs(T.db(amp(T.mono(active, 2, 0), 3000) / amp(T.mono(ref, 2, 0), 3000))) < 0.1,
          "IF selection leaves speaker and Bluetooth audio unchanged")

    back = run(args.image, extra=[(350, AF)], secs=0.6)
    check(amp(T.mono(back, 2, 1), 3000) > 0.01
          and T.db(amp(T.mono(back, 2, 1), 15000)) < -70,
          "switching back restores USB AF")

    wfm_extra = [(240, T.w22(0x0F))]
    wfm_if = run(args.image, extra=wfm_extra, netin=[(9, "l:1000:-26")])
    wfm_af = run(args.image, select=AF, extra=wfm_extra, netin=[(9, "l:1000:-26")])
    a = amp(T.mono(wfm_if, 2, 1), 1000)
    b = amp(T.mono(wfm_af, 2, 1), 1000)
    check(a > 0.001 and b > 0.001 and abs(T.db(a / b)) < 0.1,
          "WFM falls back to USB AF with IF selected")

    tx = run(args.image, extra=[(350, T.W_TX)], secs=0.6)
    check(not any(tx.net[2][1::2][-4800:]), "USB IF is silent while transmitting")

    tone_words = [(T.T_SET, T.w22(T.M_CW)), (T.T_SET, T.w43(600)),
                  (T.T_SET, T.w50(0x80)), (T.T_SET, 0x51808064),
                  (T.T_SET, W01 | 0x8000), (T.T_SET + 1, T.W_RX),
                  (250, SELECT), (350, T.W_KEYDN)]
    tone_if = T.run(tone_words, [], 0.6, image=args.image, dumps=(2,))
    tone_af = T.run([(t, AF if w == SELECT else w) for t, w in tone_words],
                    [], 0.6, image=args.image, dumps=(2,))
    check(not any(tone_if.net[2][1::2][-4800:]) and T.rms(T.mono(tone_af, 2, 1)[-4800:]) > 0.001,
          "keyed side tone is suppressed only in USB IF mode")

    held = run(args.image, extra=[(350, W01 | 1), (450, W01)], secs=0.7)
    hx = T.mono(held, 2, 1)
    def frame(ms):
        return int(len(hx) - (held.cycles - ms * 245760.0) / 5120.0)
    check(T.rms(hx[frame(375):frame(425)]) < 0.000001
          and amp(hx, 15000) > 0.01,
          "IF is silent during hold and recovers after release")

    rapid = run(args.image, extra=[(300, AF), (310, SELECT), (320, AF), (330, SELECT)], secs=0.6)
    check(amp(T.mono(rapid, 2, 1), 15000) > 0.01,
          "IF recovers after rapid AF/IF switching")

    baseline = run(args.image, select=AF, secs=0.8, iq_mode=2)
    baseline_short = run(args.image, select=AF, secs=0.45, iq_mode=2)
    short = run(args.image, secs=0.45, iq_mode=2)
    long = run(args.image, secs=0.8, iq_mode=2)
    frames = (long.iop["00462"][1] - short.iop["00462"][1]) / 2
    per_frame = (long.insns - short.insns) / frames
    base_frames = (baseline.iop["00462"][1] - baseline_short.iop["00462"][1]) / 2
    base_per_frame = (baseline.insns - baseline_short.insns) / base_frames
    check(0 < per_frame < 2000 and 0 < per_frame - base_per_frame < 350,
          "IF with IQ mode 2 uses %.1f instructions/frame (+%.1f; limits 2000/+350)" %
          (per_frame, per_frame - base_per_frame))
    print("RESULT %s (%d failures)" % ("FAIL" if fail else "PASS", fail))
    return 1 if fail else 0


if __name__ == "__main__":
    raise SystemExit(main())
