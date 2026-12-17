"""Shared helpers for the IC521 testbenches: build/run Verilator or Icarus, spectra, PASS/FAIL."""
import os
import subprocess
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
FPGA = os.path.dirname(HERE)
RTL = os.environ.get('IC705_RTL', os.path.join(FPGA, 'rtl'))   # IC705_RTL: run against another RTL copy (RED checks)
OUT = os.environ.get('IC705_SIM_OUT', HERE)   # generated files (default: next to the sources)
BUILD = os.path.join(OUT, 'build')
WORK = os.path.join(OUT, 'work')
sys.path.insert(0, os.path.join(FPGA, 'model'))
import ic705model as M  # noqa: E402,F401

RESULTS = []


def rtl_files():
    return sorted(os.path.join(RTL, f) for f in os.listdir(RTL) if f.endswith('.v'))


def build(tb, name=None, params=None, sim='verilator'):
    """Compile sim/<tb>.sv with all RTL. Returns the command to run it."""
    name = name or tb
    params = params or {}
    os.makedirs(BUILD, exist_ok=True)
    src = [os.path.join(HERE, tb + '.sv')] + rtl_files()
    if sim == 'verilator':
        mdir = os.path.join(BUILD, name)
        cmd = ['verilator', '--binary', '--timing', '-O3', '-Wno-fatal', '-Wno-lint', '-Wno-style',
               '-I' + RTL, '--top-module', tb, '--Mdir', mdir, '-o', name]
        cmd += ['-G%s=%s' % (k, v) for k, v in params.items()]
        cmd += src
        subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL)
        return [os.path.join(mdir, name)]
    out = os.path.join(BUILD, name + '.vvp')
    cmd = ['iverilog', '-g2012', '-I' + RTL, '-s', tb, '-o', out]
    cmd += ['-P%s.%s=%s' % (tb, k, v) for k, v in params.items()]
    cmd += src
    subprocess.run(cmd, check=True)
    return ['vvp', '-n', out]


def run(cmd, plusargs):
    """Run a built simulation in the RTL dir (so the $readmemh files resolve)."""
    args = cmd + ['+%s=%s' % (k, v) for k, v in plusargs.items()]
    r = subprocess.run(args, cwd=RTL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if r.returncode != 0:
        print(r.stdout)
        raise RuntimeError('simulation failed: %s' % ' '.join(args))
    return r.stdout


def work(name):
    os.makedirs(WORK, exist_ok=True)
    return os.path.join(WORK, name)


def write_col(path, *cols):
    with open(path, 'w') as f:
        for row in zip(*cols):
            f.write(' '.join(str(int(v)) for v in row) + '\n')


def read_cols(path):
    a = np.loadtxt(path, dtype=np.int64, ndmin=2)
    return a


def check(name, ok, detail=''):
    RESULTS.append((name, bool(ok), detail))
    print('%-4s %-46s %s' % ('PASS' if ok else 'FAIL', name, detail))
    return ok


def summary():
    n = len(RESULTS)
    bad = [r for r in RESULTS if not r[1]]
    print('---- %d checks, %d failed' % (n, len(bad)))
    return 1 if bad else 0


def spectrum_db(z, fs, kaiser=None):
    """Blackman-Harris windowed spectrum of a complex (or real) sequence, dB rel. a full-scale
    complex tone of amplitude 1. Returns (freqs, dB) fftshifted."""
    z = np.asarray(z, dtype=complex)
    n = len(z)
    w = np.kaiser(n, kaiser) if kaiser else _bh(n)
    X = np.fft.fftshift(np.fft.fft(z * w)) / np.sum(w)
    f = np.fft.fftshift(np.fft.fftfreq(n, 1 / fs))
    return f, 20 * np.log10(np.abs(X) + 1e-20)


def _bh(n):
    k = np.arange(n) / (n - 1)
    return (0.35875 - 0.48829 * np.cos(2 * np.pi * k) + 0.14128 * np.cos(4 * np.pi * k)
            - 0.01168 * np.cos(6 * np.pi * k))


def level_at(f, db, f0, bins=4):
    i = np.argmin(np.abs(f - f0))
    return db[max(0, i - bins):i + bins + 1].max()


def max_excluding(f, db, excl, bins=6):
    m = np.ones(len(f), bool)
    for f0 in excl:
        i = np.argmin(np.abs(f - f0))
        m[max(0, i - bins):i + bins + 1] = False
    return db[m].max()
