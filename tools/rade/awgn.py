#!/usr/bin/env python3
"""Add complex white Gaussian noise to a RADE modem file (complex float32 IQ at 8 kS/s) at a given SNR in 3 kHz, the way
FreeDV quotes SNR (signal power over the noise power in 3000 Hz). Seeded: the same file and SNR give the same noise.
    awgn.py <in.iq> <out.iq> <snr3k_dB> [seed]        (Docker only: tools/rade/loss.sh)"""
import sys
import numpy as np

x = np.fromfile(sys.argv[1], dtype=np.complex64)
snr = float(sys.argv[3]); seed = int(sys.argv[4]) if len(sys.argv) > 4 else 1
act = x[np.abs(x) > 1e-6]                       # (the trailing zero frame of rade_tx_iq does not count as signal)
S = float(np.mean(np.abs(act) ** 2))
N0 = S / (10 ** (snr / 10.0)) / 3000.0          # noise density: S / N0 / 3000 Hz = SNR3k
var = N0 * 8000.0                               # per complex sample at Fs 8000
rng = np.random.default_rng(seed)
n = (rng.standard_normal(len(x)) + 1j * rng.standard_normal(len(x))) * np.sqrt(var / 2.0)
(x + n.astype(np.complex64)).astype(np.complex64).tofile(sys.argv[2])
print("awgn: S %.4f, SNR3k %.1f dB, noise var %.5f per sample, %d samples" % (S, snr, var, len(x)))
