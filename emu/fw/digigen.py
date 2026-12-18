#!/usr/bin/env python3
"""Fixtures of the decoder suite fw-digi (emu/fw/test_fw_digi.py; docs/M3_PLAN.md WP3). Owner: agent M3-C.

    docker run --rm --user $(id -u):$(id -g) -v "$PWD":/w -w /w gcc:13 python3 emu/fw/digigen.py [name ...]

Runs in gcc:13 (host compiler): builds the host digi library (out/m3c/host), generates one capture per fixture with
main/digi/test/gen_capture.c (8 kS/s real s16, one capture window as the period decoder takes it), decodes it with
main/digi/test/cap_dec.c (the host reference = what test_ft8 & co. see) and writes
    emu/fw/fixtures/<name>.s16.gz          the capture (gzip, little-endian s16)
    emu/fw/fixtures/fixtures.json          per fixture: mode, sub, period / capture / pre ms, the host decodes
The suite turns a capture into the IF-DSP's stream mode-2 words at 12 kS/s itself (stream(), below; pure Python, the same
code here and there): audio -> analytic signal (127-tap Hilbert FIR) -> every second sample at 4 kS/s complex, zero-stuffed
x 3 to 12 kS/s. The positive band 0 .. 4 kHz of the IQ is then exactly the audio (USB, IQ centre = dial, digi front end
centre 0); the images land at negative frequencies and above 4.1 kHz, which the front end rejects by >= 78 dB."""
import gzip, json, math, os, struct, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(os.path.dirname(HERE))
FIX = os.path.join(HERE, "fixtures")

# name: (gen_capture kind, snr, nsig, seed, cap_dec mode, cap_dec submode, dg mode, dg sub, period_ms, capture_ms, pre_ms)
FIXTURES = {
    "ft8a":    ("ft8", -12, 10, 1, "ft8", 0, 1, 0, 15000, 14600, 0),
    "ft8b":    ("ft8", -15, 8, 7, "ft8", 0, 1, 0, 15000, 14600, 0),
    "ft4":     ("ft4", -10, 6, 3, "ft4", 0, 2, 0, 7500, 6600, 0),
    "wspr":    ("wspr", -22, 2, 1, "wspr", 0, 3, 0, 120000, 116000, 0),
    "jt4a":    ("jt4a", -16, 1, 1, "jt4", 0, 4, 0, 60000, 53000, 0),
    "pi4":     ("pi4", -14, 1, 1, "pi4", 0, 5, 0, 60000, 28000, 1000),
    "q65_15a": ("q65_15a", -14, 1, 1, "q65", 0, 6, 0x10, 15000, 14900, 0),
    # dg sub = (period << 4) | submode (period 0 = 60 s, 1 = 15 s, 2 = 30 s): the DIGI screen's Q65 choices (app/dgview.c)
    "q65_30a": ("q65_30a", -14, 1, 1, "q65", 0, 6, 0x20, 30000, 29200, 0),
    "q65_60a": ("q65_60a", -14, 1, 1, "q65", 0, 6, 0x00, 60000, 55200, 0),
    "q65_60d": ("q65_60d", -16, 1, 1, "q65", 0, 6, 0x03, 60000, 55200, 0),
    "cw":      ("cw2", 3, 2, 1, "cw", 0, 7, 0, 60000, 60000, 0),      # gen_capture2 cw: 20 wpm at 700 Hz, 30 wpm at 1500 Hz
}
# Q65-15A, one fixture per 77-bit message type (i3.n3) of the q65 test set (main/digi/test/test_q65.c V77, payloads from WSJT-X
# packjt77): the 77 bits are modulated directly (the library's encoder packs standard messages only); the suite plays them
# in consecutive periods
Q65_MSGS = ["hex:0000002675F629114448", "hex:09BDE3506149DC1FAA08", "hex:02B42AC06149DC1FAA08", "hex:B79DF02BE86CA9713590",
            "hex:56B001A3A311CAA00460", "hex:09BDE350C293B8325240", "hex:E7086DC95C6521F816C0", "hex:E7086DC95C6521781700",
            "hex:06149DC04DEF1A980358", "hex:C8B87B17F403A6B87268", "hex:2468ACF13579BDE02540", "hex:63EDCEE2A4AE07F50000",
            "hex:09BDE3550CCB00000180"]
for _i, _m in enumerate(Q65_MSGS):
    FIXTURES["q65m%02d" % _i] = ("q65msg:" + _m, -12, 1, 100 + _i, "q65", 0, 6, 0x10, 15000, 14900, 0)
DG_MODE = {1: "ft8", 2: "ft4", 3: "wspr", 4: "jt4", 5: "pi4", 6: "q65", 7: "cw"}

# ---- the stream (shared with the suite) ---------------------------------------------------------------------------
NH = 127
_H = None
def hilbert():
    global _H
    if _H is None:
        c = NH // 2; h = []
        for n in range(NH):
            m = n - c
            w = 0.42 - 0.5 * math.cos(2 * math.pi * n / (NH - 1)) + 0.08 * math.cos(4 * math.pi * n / (NH - 1))
            h.append(0.0 if m % 2 == 0 else 2.0 / (math.pi * m) * w)
        _H = [(n, h[n]) for n in range(NH) if h[n] != 0.0]
    return _H

def iq12(audio, scale=3 * 4096):
    """8 kS/s real s16 (a list; treated as periodic) -> 12 kS/s int32 pairs [(I, Q), ...] (len * 3 / 2 pairs)"""
    h = hilbert(); n = len(audio); c = NH // 2; out = []
    for k in range(0, n, 2):
        re = audio[(k - c) % n]
        im = 0.0
        for j, hj in h: im += hj * audio[(k - j) % n]
        i_ = int(round(re * scale)); q_ = int(round(im * scale))
        out.append((i_, q_)); out.append((0, 0)); out.append((0, 0))
    return out

def words(pairs, seq0, flags=0):
    """mode-2 groups (IF-DSP CONTRACT 6.3.2): A5|seq16|00, 5A|v1|mode2|flags|00, Q, I, 0, 0, 0, 0 -> bytes (LE uint32)"""
    b = bytearray(); s = seq0
    for i_, q_ in pairs:
        b += struct.pack("<IIii4I", 0xA5000000 | (s & 0xFFFF) << 8, 0x5A120000 | (flags & 0xFF) << 8, q_, i_, 0, 0, 0, 0)
        s += 1
    return bytes(b), s

def period_audio(cap, period_ms, capture_ms, pre_ms):
    """one period of 8 kS/s audio, boundary at index 0: the capture window [-pre, capture - pre) holds the capture, the rest
    is filled from the capture's first samples (outside every window: only the level matters)"""
    P = period_ms * 8; C = min(len(cap), capture_ms * 8); pre = pre_ms * 8
    a = [0] * P
    for p in range(P):
        k = (p + pre) % P                                   # position inside the window, from its opening
        a[p] = cap[k] if k < C else cap[(k - C) % C]
    return a

def load(name):
    raw = gzip.open(os.path.join(FIX, name + ".s16.gz"), "rb").read()
    return list(struct.unpack("<%dh" % (len(raw) // 2), raw))

def meta():
    return json.load(open(os.path.join(FIX, "fixtures.json")))

# ---- generation (gcc:13) -
Q65_DEC = r'''/* written by emu/fw/digigen.py: cap_dec for Q65 (period, submode) - same output format */
#include "th.h"
static th_results_t res;
int main(int argc, char **argv)
{
    static int16_t x[1 << 20];
    FILE *f = fopen(argv[1], "rb"); uint32_t n = (uint32_t)fread(x, 2, sizeof x / 2, f); fclose(f);
    digi_pcfg_t c = { .period_s = atoi(argv[2]), .submode = atoi(argv[3]), .on_result = th_collect, .user = &res };
    static digi_pdec_t d; uint32_t bytes = DIGI_Q65_ARENA_REC; uint8_t *arena = aligned_alloc(64, bytes);
    int rc = digi_q65_init(&d, &c, arena, bytes);
    if (rc) { fprintf(stderr, "init %d\n", rc); return 2; }
    digi_pdec_feed(&d, x, n); digi_pdec_flush(&d);
    while (digi_pdec_step(&d, 0x7fffffff) == DIGI_BUSY) { }
    for (int i = 0; i < res.n; i++) printf("%s|%+.1f|%.2f|%+.3f\n", res.r[i].text, (double)res.r[i].snr_db, (double)res.r[i].freq_hz, (double)res.r[i].dt_s);
    printf("rc=%d results=%d polls=%u\n", d.stats.last_rc, res.n, d.stats.last_polls);
    return 0;
}
'''
CW_DEC = r'''/* written by emu/fw/digigen.py: the CW stream decoder over a capture (defaults, as main/firmware/dg): text|snr|freq|wpm per result */
#include "th.h"
#include "digi_cw.h"
static th_results_t res;
int main(int argc, char **argv)
{
    static int16_t x[1 << 20];
    FILE *f = fopen(argv[1], "rb"); uint32_t n = (uint32_t)fread(x, 2, sizeof x / 2, f); fclose(f);
    static digi_cw_t d; static uint8_t arena[DIGI_CW_ARENA_BYTES] __attribute__((aligned(8)));
    digi_cw_cfg_t c; memset(&c, 0, sizeof c); c.on_result = th_collect; c.user = &res;
    if (digi_cw_init(&d, &c, arena, sizeof arena)) return 2;
    for (uint32_t i = 0; i < n; i += 400) { digi_cw_feed(&d, x + i, n - i < 400 ? n - i : 400); while (digi_cw_step(&d, 4) == DIGI_BUSY) { } }
    digi_cw_flush(&d);
    for (int i = 0; i < res.n; i++) printf("%s|%+.1f|%.2f|%+.3f\n", res.r[i].text, (double)res.r[i].snr_db, (double)res.r[i].freq_hz, (double)res.r[i].aux);
    printf("results=%d\n", res.n);
    return 0;
}
'''
Q65_GEN = r'''/* written by emu/fw/digigen.py: one Q65 signal with a given message: q65_gen out.raw period sub snr seed "message" */
#include "th.h"
#include "q65dec.h"
int main(int argc, char **argv)
{
    int per = atoi(argv[2]), sub = atoi(argv[3]); double snr = atof(argv[4]);
    th_rng_t r; th_seed(&r, strtoull(argv[5], 0, 10));
    th_scene_t s; digi_txmsg_t m;
    th_scene_init(&s, 8000, per == 15 ? 14.9 : per == 30 ? 29.2 : 55.2, 0, 1500.0);
    if (!strncmp(argv[6], "hex:", 4)) {          /* 77 bits -> 13 user symbols + CRC-12 -> QRA (65) -> data tones; sync from a template */
        uint8_t pay[10] = { 0 }, x[15], y[65], crc[2];
        const char *h = argv[6] + 4;
        for (int i = 0; i < 20; i++) { int v = h[i] <= '9' ? h[i] - '0' : h[i] - 'A' + 10; pay[i / 2] |= (uint8_t)(i & 1 ? v : v << 4); }
        pay[9] &= 0xF8u;
        memset(x, 0, sizeof x);
        for (int i = 0; i < 77; i++) if ((pay[i >> 3] >> (7 - (i & 7))) & 1u) x[i / 6] |= (uint8_t)(1u << (5 - i % 6));
        q65_crc12(x, crc); x[13] = crc[0]; x[14] = crc[1];
        q65_qra_encode(x, y);
        if (digi_tx_q65(&m, "CQ SP6ABC JO81", per, sub)) return 1;
        for (int i = 0, k = 0; i < m.nsym; i++) if (m.tones[i]) { m.tones[i] = (uint8_t)(y[q65_intr_row(k)] + 1); k++; }
    } else if (digi_tx_q65(&m, argv[6], per, sub)) { fprintf(stderr, "encode '%s' failed\n", argv[6]); return 1; }
    th_scene_add(&s, &m, 1012.0, (per == 60 ? 1.0 : 0.5) + 0.2, snr);
    th_scene_noise(&s, &r);
    int16_t *x = th_scene_s16(&s, 0);
    FILE *f = fopen(argv[1], "wb"); fwrite(x, 2, s.n, f); fclose(f);
    return 0;
}
'''

def sh(cmd, **kw):
    r = subprocess.run(cmd, shell=True, capture_output=True, text=True, **kw)
    if r.returncode: sys.exit("FAILED %s\n%s%s" % (cmd, r.stdout, r.stderr))
    return r.stdout

def main(names):
    O = os.path.join(ROOT, "out", "m3c", "host"); os.makedirs(O, exist_ok=True); os.makedirs(FIX, exist_ok=True)
    sh("make -s -j16 -C %s O=%s %s/libdigi.a" % (os.path.join(ROOT, "main", "digi"), O, O))
    open(os.path.join(O, "q65_dec.c"), "w").write(Q65_DEC); open(os.path.join(O, "q65_gen.c"), "w").write(Q65_GEN); open(os.path.join(O, "cw_dec.c"), "w").write(CW_DEC)
    for t, src in (("gen_capture", "main/digi/test/gen_capture.c"), ("cap_dec", "main/digi/test/cap_dec.c"), ("q65_dec", os.path.join(O, "q65_dec.c")), ("q65_gen", os.path.join(O, "q65_gen.c")), ("cw_dec", os.path.join(O, "cw_dec.c")), ("gen_capture2", "main/digi/test/gen_capture2.c")):
        sh("gcc -O2 -std=gnu11 -fno-math-errno -ffp-contract=off -I main/digi/include -I main/digi/src/core -I main/digi/src/modes -I main/digi/test %s main/digi/test/th.c %s/libdigi.a -lm -o %s/%s"
           % (src, O, O, t), cwd=ROOT)
    m = {}
    p = os.path.join(FIX, "fixtures.json")
    if os.path.exists(p): m = json.load(open(p))
    for n in names or FIXTURES:
        kind, snr, nsig, seed, cm, csub, dm, dsub, per, capms, pre = FIXTURES[n]
        raw = os.path.join(O, n + ".raw")
        if kind.startswith("q65msg:"):
            r = subprocess.run("%s/q65_gen %s 15 0 %s %s \"%s\"" % (O, raw, snr, seed, kind[7:]), shell=True, capture_output=True, text=True)
            if r.returncode:                                # the Q65 encoder does not take every 77-bit type
                print("%-8s skipped: %s" % (n, r.stderr.strip())); m.pop(n, None); continue
        elif kind == "cw2": sh("%s/gen_capture2 cw %s" % (O, raw))
        else: sh("%s/gen_capture %s %s %s %s %s" % (O, kind, raw, snr, nsig, seed))
        if cm == "cw": out = sh("%s/cw_dec %s" % (O, raw))
        elif cm == "q65": out = sh("%s/q65_dec %s %d %d" % (O, raw, {0: 60, 1: 15, 2: 30}[dsub >> 4], dsub & 7))
        else: out = sh("%s/cap_dec %s %s %s" % (O, cm, raw, csub))
        res = []
        for line in out.splitlines():
            f = line.split("|")
            if len(f) == 4: res.append(dict(text=f[0], snr=float(f[1]), freq=float(f[2]), dt=float(f[3])))
        data = open(raw, "rb").read()
        with gzip.open(os.path.join(FIX, n + ".s16.gz"), "wb", 9) as g: g.write(data)
        m[n] = dict(gen="gen_capture %s %s %s %s" % (kind, snr, nsig, seed), mode=dm, sub=dsub, period_ms=per, capture_ms=capms, pre_ms=pre,
                    samples=len(data) // 2, host=res, host_tail=out.splitlines()[-1] if out else "")
        print("%-8s %6d samples, %d host decodes %s" % (n, len(data) // 2, len(res), m[n]["host_tail"]))
    json.dump(m, open(p, "w"), indent=1, sort_keys=True)

if __name__ == "__main__":
    main(sys.argv[1:])
