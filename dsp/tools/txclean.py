"""(v23) helpers for cosim.py g_txclean: the transmit output DFX_TXIF (net 4) of dsp_trx with the panorama on vs off."""
import math
import struct


def tx_pairs(path):
    """net-4 dump (int32 LE, L = Q first, then R = I) -> [(I, Q)]"""
    b = open(path, "rb").read()
    w = struct.unpack("<%di" % (len(b) // 4), b)
    return [(w[k + 1], w[k]) for k in range(0, len(w) - 1, 2)]


def active(p, thr=1 << 20):
    """the keyed part: first to last pair with |I| or |Q| above thr"""
    k = [i for i, (a, b) in enumerate(p) if abs(a) > thr or abs(b) > thr]
    return p[k[0]:k[-1] + 1] if k else []


def residual_db(p, f0=1000.0, fs=48000.0, sign=1.0):
    """least-squares complex tone at f0 over the middle half -> (tone dBFS, residual rms dBc, worst residual sample dBc)"""
    n = len(p)
    if n < 2000:
        return None
    seg = p[n // 4: 3 * n // 4]
    z = [complex(i, q) / 2.0 ** 31 for i, q in seg]
    w = [complex(math.cos(2 * math.pi * f0 * k / fs), sign * math.sin(2 * math.pi * f0 * k / fs)) for k in range(len(z))]
    c = sum(x * y.conjugate() for x, y in zip(z, w)) / len(z)
    e = [x - c * y for x, y in zip(z, w)]
    a = abs(c)
    if a == 0:
        return None
    rms = math.sqrt(sum(abs(x) ** 2 for x in e) / len(e))
    pk = max(abs(x) for x in e)
    return 20 * math.log10(a), 20 * math.log10(max(rms, 1e-15) / a), 20 * math.log10(max(pk, 1e-15) / a)


def tone_db(p, f, fs=48000.0):
    """level (dBFS) of the complex component at f Hz (single-bin DFT, Hann window) over the middle half"""
    n = len(p)
    seg = p[n // 4: 3 * n // 4]
    N = len(seg)
    s = 0j
    for k, (i, q) in enumerate(seg):
        h = 0.5 - 0.5 * math.cos(2 * math.pi * k / (N - 1))
        s += complex(i, q) / 2.0 ** 31 * h * complex(math.cos(2 * math.pi * f * k / fs), -math.sin(2 * math.pi * f * k / fs))
    return 20 * math.log10(max(abs(s) / (N * 0.5), 1e-15))
