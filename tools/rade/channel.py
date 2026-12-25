#!/usr/bin/env python3
"""open705 - HF channel for RADE modem files (complex float32 IQ at 8 kS/s), docs/FREEDV_RADE.md phase 2 quality check. Docker only.
    channel.py <in.iq> <out.iq> <snr3k_dB|clean> [awgn|mpg|mpp|mpd] [seed]
AWGN as tools/rade/awgn.py (SNR = signal power over the noise power in 3000 Hz, FreeDV's convention; the signal power measured on
the transmitted signal, so a fading channel's average power is the same). Multipath: the two-path Watterson model of codec2's `ch`
tool / ITU-R F.1487 - two independent Rayleigh paths of equal mean power (0.5 each), the second delayed; each path's complex gain is
Gaussian noise shaped by a Gaussian Doppler spectrum whose two-sided spread (2 sigma) is the given figure:
    mpg  good      0.1 Hz spread, 0.5 ms delay
    mpp  poor      1.0 Hz spread, 2.0 ms delay       (codec2 ch --mpp; FreeDV's usual "MPP" test)
    mpd  disturbed 2.0 Hz spread, 4.0 ms delay
Seeded: the same input, condition and seed give the same output."""
import sys
import numpy as np

FS = 8000.0
MP = {"mpg": (0.1, 0.5e-3), "mpp": (1.0, 2.0e-3), "mpd": (2.0, 4.0e-3)}


def fading(n, spread, rng):
    """complex path gain at FS, unit mean power: white complex noise at a low rate, Gaussian Doppler filter, interpolated"""
    fl = max(20.0 * spread, 10.0)                        # the gain's own sample rate (Hz), well above the spread
    m = int(np.ceil(n / FS * fl)) + 64
    w = rng.standard_normal(m) + 1j * rng.standard_normal(m)
    f = np.fft.fftfreq(m, 1.0 / fl)
    sig = spread / 2.0                                   # 2 sigma = spread
    h = np.exp(-0.5 * (f / sig) ** 2)
    g = np.fft.ifft(np.fft.fft(w) * h)
    g /= np.sqrt(np.mean(np.abs(g) ** 2))
    t = np.arange(n) / FS * fl
    return np.interp(t, np.arange(m), g.real) + 1j * np.interp(t, np.arange(m), g.imag)


def main():
    a = sys.argv[1:]
    x = np.fromfile(a[0], dtype=np.complex64).astype(np.complex128)
    snr = a[2]; kind = a[3] if len(a) > 3 else "awgn"; seed = int(a[4]) if len(a) > 4 else 1
    rng = np.random.default_rng(seed)
    act = x[np.abs(x) > 1e-6]
    S = float(np.mean(np.abs(act) ** 2))
    y = x.copy()
    if kind in MP:
        spread, dly = MP[kind]
        d = int(round(dly * FS))
        g1, g2 = fading(len(x), spread, rng), fading(len(x), spread, rng)
        x2 = np.concatenate([np.zeros(d), x[:len(x) - d]])
        y = np.sqrt(0.5) * (g1 * x + g2 * x2)
    elif kind != "awgn":
        raise SystemExit("channel: unknown kind " + kind)
    if snr != "clean":
        N0 = S / (10 ** (float(snr) / 10.0)) / 3000.0
        var = N0 * FS
        y = y + (rng.standard_normal(len(y)) + 1j * rng.standard_normal(len(y))) * np.sqrt(var / 2.0)
    y.astype(np.complex64).tofile(a[1])
    print("channel %s %s seed %d: S %.4f, %d samples" % (kind, snr, seed, S, len(y)))


if __name__ == "__main__":
    main()
