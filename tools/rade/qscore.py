#!/usr/bin/env python3
"""open705 - objective speech scores for the RADE V2 quality check (docs/FREEDV_RADE.md phase 2). Docker only (o705-radeq:1:
o705-radeloss:1 + pesq 0.0.4 + pystoi 0.4.1).
    qscore.py <reference.s16> <decoded.s16> [skip_s] [tail_s]
Both int16 16 kS/s mono. The decoded file is aligned to the reference by cross-correlation (the decoder's delay, up to 2 s), then
from skip_s on (default 3 s: the receiver's acquisition), up to tail_s before the end (default 1 s), in 6 s segments, each aligned
again within +-0.3 s (the receiver's time base moves at a resync); the scores are the means over the segments.
Prints one line: delay_ms PESQ-WB (ITU-T P.862.2, MOS-LQO) STOI (Taal et al. 2011) and ESTOI (Jensen and Taal 2016)."""
import sys
import numpy as np
from pesq import pesq
from pystoi import stoi

FS = 16000


def load(p):
    return np.fromfile(p, dtype=np.int16).astype(np.float64) / 32768.0


def delay(ref, x, maxlag=2 * FS):
    """lag of x behind ref (samples), from the cross-correlation of 20 s from 3 s on"""
    a = ref[3 * FS:23 * FS]; b = x[3 * FS:23 * FS + maxlag]
    n = 1 << int(np.ceil(np.log2(len(a) + len(b))))
    c = np.fft.irfft(np.fft.rfft(b, n) * np.conj(np.fft.rfft(a, n)), n)
    c = np.concatenate([c[-maxlag:], c[:maxlag + 1]])
    return int(np.argmax(c)) - maxlag


def seg_lag(r, x, a, n, around, w=int(0.3 * FS)):
    """the lag of x behind r for the segment r[a:a+n], searched within +-w of `around`"""
    lo = max(0, a + around - w); hi = min(len(x), a + around + w + n)
    if hi - lo < n: return around
    seg, y = r[a:a + n], x[lo:hi]
    m = 1 << int(np.ceil(np.log2(len(seg) + len(y))))
    c = np.fft.irfft(np.fft.rfft(y, m) * np.conj(np.fft.rfft(seg, m)), m)[:len(y) - n + 1]
    return lo - a + int(np.argmax(c))


def main():
    """segmental: 6 s segments from skip_s on, each aligned on its own (the receiver's output time base moves at a resync or a
    timing step; one global lag would misalign the rest of the file), scores averaged over the segments"""
    ref, x = load(sys.argv[1]), load(sys.argv[2])
    skip = float(sys.argv[3]) if len(sys.argv) > 3 else 3.0; tail = float(sys.argv[4]) if len(sys.argv) > 4 else 1.0
    d = delay(ref, x)
    L = int(6 * FS); a = int(skip * FS); end = min(len(ref), len(x) - d if d > 0 else len(x)) - int(tail * FS)
    P, S, E, lags = [], [], [], []
    lag = d
    while a + L <= end:
        lag = seg_lag(ref, x, a, L, lag)
        if a + lag < 0 or a + lag + L > len(x): a += L; continue
        r, y = ref[a:a + L], x[a + lag:a + lag + L]
        try: P.append(pesq(FS, r, y, "wb"))
        except Exception: pass
        S.append(stoi(r, y, FS, extended=False)); E.append(stoi(r, y, FS, extended=True)); lags.append(lag)
        a += L
    print("delay_ms %.1f..%.1f pesq_wb %.3f stoi %.3f estoi %.3f segments %d" %
          (min(lags) * 1000.0 / FS, max(lags) * 1000.0 / FS, float(np.mean(P)) if P else float("nan"), float(np.mean(S)), float(np.mean(E)), len(S)))


if __name__ == "__main__":
    main()
