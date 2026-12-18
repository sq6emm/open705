#!/usr/bin/env python3
"""Fixtures of the time-source suite fw-time (emu/fw/test_fw_time.py, 20261218): synthetic long-wave IQ for the firmware's DCF77 / e-CzasPL
decoders (main/firmware/dg/dg_lf.c).

    docker run --rm --user $(id -u):$(id -g) -v "$PWD":/w -w /w gcc:13 python3 emu/fw/lftgen.py

Runs in gcc:13 (host compiler): builds the host digi library (out/m3c/host, as emu/fw/digigen.py), then main/digi/test/lft_gen.h (the
library's own test generator, independent of the decoders: DCF77 AM marks + phase code, e-CzasPL frames from the owner's codec) writes
12 kS/s s16 IQ pairs (I, Q) with the carrier OFFSET_HZ above the IQ centre, and the host decoder of the same library runs over it
(the reference: the first confirmed fix, its UTC second and the pair it began at). Written:
    emu/fw/fixtures/lf_<kind>.s16.gz   the IQ (gzip, little-endian s16 I, Q)
    emu/fw/fixtures/lf.json            per fixture: t0 (UTC of pair 0, seconds since 2000, fractional), seconds, C/N0, the host fix
Pair j of a fixture is the signal at UTC t0 + j / 12000 (lft_gen.h: ppm 0)."""
import gzip, json, os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(os.path.dirname(HERE))
FIX = os.path.join(HERE, "fixtures")
OFFSET_HZ = 100.0
# kind: (lft_gen kind 0 e-CzasPL / 1 DCF77, seconds, C/N0 dB-Hz (> 200 = no noise), seed)
LF = {"eczas": (0, 30, 300.0, 5), "dcf77": (1, 190, 300.0, 7)}
T0 = "2026-12-18 05:59:20.25"            # UTC of pair 0 (both): DCF77 confirms with the minutes 06:00 / 06:01 / 06:02

GEN = r'''/* written by emu/fw/lftgen.py: lf_gen <kind 0 eczas / 1 dcf77> <seconds> <cn0> <seed> <out.raw>: 12 kS/s s16 IQ, carrier +%OFF% Hz;
 * then the host decoder over it: the first confirmed fix as "fix utc_s sample frac accuracy_us" */
#include "th.h"
#include "digi_lftime.h"
#include "lft_gen.h"
static digi_lf_fix_t first; static int have;
static void on_fix(void *u, const digi_lf_fix_t *f) { (void)u; if (f->confirmed && !have) { first = *f; have = 1; } }
int main(int argc, char **argv)
{
    int kind = atoi(argv[1]); double secs = atof(argv[2]), cn0 = atof(argv[3]);
    uint32_t n = (uint32_t)(secs * 12000.0);
    double t0 = (double)digi_lf_days2000(2026, 12, 18) * 86400.0 + 5 * 3600 + 59 * 60 + 20.25;
    lftgen_t g; int16_t *x = malloc(4u * n);
    lftgen_init(&g, kind, 12000.0, cn0, %OFF%, t0, strtoull(argv[4], 0, 10));
    lftgen_block(&g, x, n);
    FILE *f = fopen(argv[5], "wb"); fwrite(x, 4, n, f); fclose(f);
    digi_lf_cfg_t c; memset(&c, 0, sizeof c); c.offset_hz = %OFF%; c.fs_in = 12000; c.on_fix = on_fix;
    static digi_dcf77_t d; static digi_eczas_t e;
    if (kind ? digi_dcf77_init(&d, &c) : digi_eczas_init(&e, &c)) return 2;
    for (uint32_t i = 0; i < n; i += 600) {
        uint32_t k = n - i < 600 ? n - i : 600;
        if (kind) { digi_dcf77_feed(&d, x + 2 * i, k); while (digi_dcf77_step(&d, 4) == DIGI_BUSY) { } }
        else { digi_eczas_feed(&e, x + 2 * i, k); while (digi_eczas_step(&e, 4) == DIGI_BUSY) { } }
    }
    printf("t0 %.3f\n", t0);
    if (have) printf("fix %u %llu %.4f %.1f\n", first.utc_s, (unsigned long long)first.sample, (double)first.frac, (double)first.accuracy_us);
    else printf("nofix\n");
    return 0;
}
'''

def sh(cmd, **kw):
    r = subprocess.run(cmd, shell=True, capture_output=True, text=True, **kw)
    if r.returncode: sys.exit("FAILED %s\n%s%s" % (cmd, r.stdout, r.stderr))
    return r.stdout

def main():
    O = os.path.join(ROOT, "out", "m3c", "host"); os.makedirs(O, exist_ok=True); os.makedirs(FIX, exist_ok=True)
    sh("make -s -j16 -C %s O=%s %s/libdigi.a" % (os.path.join(ROOT, "main", "digi"), O, O))
    open(os.path.join(O, "lf_gen.c"), "w").write(GEN.replace("%OFF%", "%.1f" % OFFSET_HZ))
    sh("gcc -O2 -std=gnu11 -fno-math-errno -ffp-contract=off -I main/digi/include -I main/digi/src/core -I main/digi/src/modes -I main/digi/test %s/lf_gen.c main/digi/test/th.c %s/libdigi.a -lm -o %s/lf_gen"
       % (O, O, O), cwd=ROOT)
    meta = {}
    for name, (kind, secs, cn0, seed) in LF.items():
        raw = os.path.join(O, "lf_%s.raw" % name)
        out = sh("%s/lf_gen %d %d %s %d %s" % (O, kind, secs, cn0, seed, raw))
        t0 = float(out.split("t0 ")[1].split()[0])
        fx = None
        for line in out.splitlines():
            if line.startswith("fix "):
                f = line.split(); fx = dict(utc_s=int(f[1]), sample=int(f[2]), frac=float(f[3]), accuracy_us=float(f[4]))
        data = open(raw, "rb").read()
        with gzip.open(os.path.join(FIX, "lf_%s.s16.gz" % name), "wb", 9) as g: g.write(data)
        meta[name] = dict(kind=name, t0=t0, seconds=secs, cn0=cn0, seed=seed, offset_hz=OFFSET_HZ, pairs=len(data) // 4, host_fix=fx, t0_text=T0)
        print("%-6s %d pairs, %d bytes gz, host fix %s" % (name, len(data) // 4, os.path.getsize(os.path.join(FIX, "lf_%s.s16.gz" % name)), fx))
    json.dump(meta, open(os.path.join(FIX, "lf.json"), "w"), indent=1, sort_keys=True)

if __name__ == "__main__":
    main()
