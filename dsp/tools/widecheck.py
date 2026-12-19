#!/usr/bin/env python3
"""Checks of the wide IQ pass-through (src/wide.inc, docs/BANDWIDTH.md) in the standalone runner.

    widecheck.py [--image IMG] [--trx IMG] [--run RUNNER]            (run in rza1h-dev, see check.sh step 17)

The FPGA's wide IQ words on DFR_SCIF (net 6) / DFR_WFM (net 9) must appear unchanged, in order and without a gap,
on DCX_LAN (net 12) / DCX_FMT (net 13) once the word 7E 57 0m oo was sent, and the CPU's words on DCR_PLAY (net 11)
on DFX_TXIF (net 4) after 7E 58 A5 3C; 7E 57 00 / any other 7E 58 word give the pins back to the SPORTs. The stimulus is the raw
pattern c:SEED of src/iq_hook.h (word k = (k + SEED) x 2654435761, all 32 bits), so every bit is compared.
  rx1     7E 57 01: DCX_LAN repeats DFR_SCIF; DCX_FMT stays with the SPORT; the acknowledge FE 57 01 01
  rx3     7E 57 03: both lines; 7E 57 00: both back, and the 12 kS/s IQ stream (7E 01 02 00) then runs on DCX_FMT
  quiet   without 7E 57 nothing of DFR_SCIF / DFR_WFM reaches the CPU nets; no acknowledge without bit 6
  audio   the speaker audio and the status replies are the same with and without the wide stream (mode 3:
          SPORT4 B is fed zero words, the samples on DFR_WFM are not read as ICOM's overload side channel)
  budget  instructions per frame added while the wide stream runs
  tx      (dsp_trx) 7E 58 A5 3C: DFX_TXIF repeats DCR_PLAY; any other 7E 58 word: back to the program's own transmit words;
          without the key nothing switches; dsp_rx ignores 7E 58
Exit 1 when a check fails."""
import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import iqcheck as Q

SCIF, WFM, PLAY, TXIF, LAN, FMT, SPK = 6, 9, 11, 4, 12, 13, 5
K = 2654435761


def pat(seed, k):
    return ((k + seed) * K) & 0xFFFFFFFF


def run_of(words, seed, limit=200000):
    """longest run of consecutive pattern words in `words`: (start index, first k, length); (None, None, 0) when none"""
    inv = pow(K, -1, 1 << 32)
    best = (None, None, 0)
    i = 0
    while i < len(words):
        k = (words[i] * inv - seed) & 0xFFFFFFFF
        if k < limit:
            n = 1
            while i + n < len(words) and words[i + n] == pat(seed, k + n):
                n += 1
            if n > best[2]:
                best = (i, k, n)
            i += n
        else:
            i += 1
    return best


def stim(*nets):
    out = []
    for n, seed in nets:
        out += ["--netin", "%d:c:%d" % (n, seed)]
    return out


def group_rx(trx=False):
    secs = 1.0
    # rx1
    r = Q.run(iq="t:1000:-20", tcmd="300:7e570140", secs=secs, nets=(LAN, FMT), extra=stim((SCIF, 1000), (WFM, 5000)))
    i, k, n = run_of(r["nets"][LAN], 1000)
    exp = int((secs - 0.31) * 96000)
    Q.check(n >= exp and i is not None and i + n >= len(r["nets"][LAN]) - 2, "rx1 DCX_LAN repeats DFR_SCIF",
            "%d consecutive pattern words from word k = %s to the end of the run (>= %d wanted)" % (n, k, exp))
    Q.check(run_of(r["nets"][FMT], 5000)[2] == 0, "rx1 DCX_FMT is not switched", "%d words on the net, none of DFR_WFM" % len(r["nets"][FMT]))
    Q.check(0xFE570101 in r["replies"], "rx1 acknowledge", "FE570101 among %d replies" % len(r["replies"]))
    # rx3, then off, then the 12 kS/s stream
    r = Q.run(iq="t:1000:-20", tcmd="300:7e570340,700:7e570040,720:7e010200", secs=secs, nets=(LAN, FMT), extra=stim((SCIF, 1000), (WFM, 5000)))
    for net, seed, name in ((LAN, 1000, "DCX_LAN repeats DFR_SCIF"), (FMT, 5000, "DCX_FMT repeats DFR_WFM")):
        i, k, n = run_of(r["nets"][net], seed)
        exp = int(0.39 * 96000)
        Q.check(exp <= n <= int(0.41 * 96000), "rx3 " + name, "%d consecutive pattern words (0.4 s = 38400), then none" % n)
    Q.check(0xFE570301 in r["replies"] and 0xFE570001 in r["replies"], "rx3 acknowledges", "FE570301 and FE570001")
    w = r["nets"][FMT]
    i, k, n = run_of(w, 5000)
    tail = w[i + n:] if i is not None else []
    hdr = sum(1 for p in range(len(tail) - 1) if tail[p] >> 24 == 0xA5 and tail[p + 1] >> 24 == 0x5A)
    Q.check(hdr > 2000, "rx3 after 7E 57 00 the 12 kS/s IQ stream runs on DCX_FMT", "%d group headers in %d words" % (hdr, len(tail)))
    # quiet
    r = Q.run(iq="t:1000:-20", tcmd="300:7e570300,500:7e570000", secs=0.6, nets=(LAN, FMT), extra=stim((SCIF, 1000), (WFM, 5000)))
    r0 = Q.run(iq="t:1000:-20", secs=0.6, nets=(LAN, FMT), extra=stim((SCIF, 1000), (WFM, 5000)))
    Q.check(run_of(r0["nets"][LAN], 1000)[2] == 0 and run_of(r0["nets"][FMT], 5000)[2] == 0, "quiet without 7E 57",
            "no DFR_SCIF / DFR_WFM word on DCX_LAN (%d words) / DCX_FMT (%d words)" % (len(r0["nets"][LAN]), len(r0["nets"][FMT])))
    Q.check(not any(x >> 16 == 0xFE57 for x in r["replies"]) and run_of(r["nets"][LAN], 1000)[2] > 15000, "quiet no acknowledge without bit 6",
            "the stream ran (%d words), %d replies, none FE57" % (run_of(r["nets"][LAN], 1000)[2], len(r["replies"])))


def group_audio():
    a = Q.run(iq="t:1000:-20", secs=0.9, nets=(SPK,), extra=stim((SCIF, 1000), (WFM, 5000)))
    b = Q.run(iq="t:1000:-20", tcmd="300:7e570300", secs=0.9, nets=(SPK,), extra=stim((SCIF, 1000), (WFM, 5000)))
    n = min(len(a["nets"][SPK]), len(b["nets"][SPK]))
    Q.check(n > 60000 and a["nets"][SPK][:n] == b["nets"][SPK][:n], "audio speaker words identical with the wide stream on", "%d words" % n)
    Q.check(a["replies"] == b["replies"], "audio status replies identical (no overload flag from the samples on DFR_WFM)", "%d replies" % len(a["replies"]))
    per = lambda r: r["insns"] / max(1, r["frames"])
    Q.check(per(b) - per(a) < 24, "budget instructions per frame", "%.1f without, %.1f with the wide stream (mode 3)" % (per(a), per(b)))


def group_tx(image):
    rx_image = Q.IMAGE
    Q.IMAGE = image
    r = Q.run(tcmd="300:7e58a53c,700:7e580000", secs=1.0, nets=(TXIF,), extra=stim((PLAY, 77)))
    i, k, n = run_of(r["nets"][TXIF], 77)
    Q.check(int(0.39 * 96000) <= n <= int(0.41 * 96000), "tx DFX_TXIF repeats DCR_PLAY between 7E 58 A5 3C and 7E 58 00", "%d consecutive pattern words (0.4 s = 38400)" % n)
    Q.check(0xFE571001 in r["replies"] and 0xFE570001 in r["replies"], "tx acknowledges", "FE571001 and FE570001")
    r = Q.run(tcmd="300:7e58003c,400:7e58003d,500:7e5800c3", secs=0.8, nets=(TXIF,), extra=stim((PLAY, 77)))
    Q.check(run_of(r["nets"][TXIF], 77)[2] == 0 and 0xFE571001 not in r["replies"], "tx 7E 58 without the key A5 3C does not switch",
            "%d words on DFX_TXIF, none of DCR_PLAY" % len(r["nets"][TXIF]))
    Q.IMAGE = rx_image
    r = Q.run(tcmd="300:7e58a53c", secs=0.6, nets=(TXIF,), extra=stim((PLAY, 77)))
    Q.check(not r["nets"][TXIF] and not any(x >> 16 == 0xFE57 for x in r["replies"]), "tx the receive-only program ignores 7E 58",
            "%d words on DFX_TXIF, no acknowledge" % len(r["nets"][TXIF]))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--image")
    ap.add_argument("--trx")
    ap.add_argument("--run")
    a = ap.parse_args()
    if a.image:
        Q.IMAGE = a.image
    if a.run:
        Q.RUNNER = a.run
    group_rx()
    group_audio()
    if a.trx:
        group_tx(a.trx)
    print("widecheck: %d passed, %d failed" % (Q.COUNT["pass"], Q.COUNT["fail"]))
    sys.exit(1 if Q.COUNT["fail"] else 0)


if __name__ == "__main__":
    main()
