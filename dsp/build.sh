#!/bin/sh
# Build the IF-DSP programs and the standalone runner. Runs INSIDE the container (see docker.sh):
#   ./docker.sh build sh build.sh
# Output: tools/sharc/examples/build/ (tables, .ldr, region-1 files, 2 MiB emulator images; the
# place demod_check.py expects) and /work/out/ifdsp/ (sharc_run, copies of .ldr and _r1.bin).
# Own program (src/dsp_rx.asm): out/ifdsp/rx/ (tables, .ldr, region-1 file, emulator image) and the
# runner with the synthetic receive IF, out/ifdsp/sharc_run_iq (patched COPY of sharc_run.c).
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${OUT:-$HERE/../out/ifdsp}
EX=$HERE/tools/sharc/examples
PY="python3 -I -B"
# our own boot kernel (src/boot_kernel.asm: the copied one + SYSCTL before the first FLAGS write, so
# that HSK0 really is on the DATA2 ball) for every program; the copy under tools/ stays as it is
KERNEL=$HERE/src/boot_kernel.asm
mkdir -p "$OUT" "$EX/build" "$OUT/rx"
cd "$EX"
$PY gen_tables.py build/radio_tables.inc
for p in dsp_min dsp_radio; do
    $PY ../mkldr.py "$p.asm" --kernel "$KERNEL" -o "build/$p.ldr" -v
    $PY "$HERE/tools/mkic553.py" "build/$p.ldr" --r1 "build/${p}_r1.bin" --image "build/${p}_ic553.bin"
    cp "build/$p.ldr" "build/${p}_r1.bin" "$OUT/"
done
# the standalone runner: SHARC core + IOP + AK4951 model, no translated blocks of ICOM's program
SRC=$HERE/qemu-machine/src
gcc -O2 -w -DSHARC_NO_AOT -I"$SRC" -o "$OUT/sharc_run" "$HERE/tools/sharc/sharc_run.c" \
    "$SRC/sharc_core.c" "$SRC/sharc_iop.c" "$SRC/ak4951.c" -lm
echo "built $OUT/sharc_run"
# the same runner with stimulus / capture options (src/iq_hook.h: --iq, --netin, --netdump, --tcmd) and
# --pinlog (FLAGS changes, src/pin_hook.h): a patched copy, the original is not touched
sed -e 's|^#include <ucontext.h>$|&\n#include "iq_hook.h"\n#include "pin_hook.h"\n#include "fz_hook.h"|' \
    -e 's|^    akb_flags(&akb, flags);$|    pin_flags(flags);\n    if (ak_on) akb_flags(\&akb, flags);|' \
    -e 's|^    uint32_t entry = 0;$|    stim_cycles = \&c->cycles;\n    if (pin_log) { pin_core = c; pin_iop = \&iop; pin_wr_hook(c); iop.host.flags_changed = run_flags_changed; }\n    fz_init(c);\n&|' \
    -e 's|^    static unsigned slot_n\[16\];$|    { uint32_t v_; if (stim_rx(sp * 2 + ch, \&v_)) { *w = v_; return true; } }\n&|' \
    -e 's|^    if (i == txdump_net && txdump_f) fwrite(&w, 4, 1, txdump_f);$|&\n    stim_tx(i, w);|' \
    -e 's|^                else if (!hsk0) {$|                else if (!hsk0 \&\& !id_wait \&\& ci >= ncmds \&\& tcmd_due(c->cycles, \&mosi)) { }\n&|' \
    -e 's|^                else if (!hsk0 \&\& !id_wait \&\& ci < ncmds) {$|                else if (!hsk0 \&\& !id_wait \&\& pcmd_due(c->cycles, \&mosi)) { }\n&|' \
    -e 's|^    dump_regs(c);$|    stim_report();\n    fz_report(c);\n&|' \
    -e 's|^           (unsigned long long)c->insns, c->unimpl_count);$|           (unsigned long long)(c->insns - idle_insns(c)), c->unimpl_count);|' \
    -e 's|^    struct timespec t0, t1;$|    if (cosim_file) { cosim_main(c, \&iop, cosim_file); n = 0; }\n&|' \
    -e 's|^            if (cpu \&\& c->cycles >= next_frame) {$|            if (fz_on \&\& c->cycles >= next_frame) fz_frame(c, \&iop, \&next_frame);\n            else if (cpu \&\& !fz_on \&\& c->cycles >= next_frame) {|' \
    -e 's|^        while (done < n \&\& !c->halted) {$|        while (done < n \&\& !c->halted \&\& !fz_end) {|' \
    -e 's|^        else { fprintf(stderr, "bad arg %s\\n", argv\[a\]); return 2; }$|        else if (!strcmp(argv[a], "--cosim")) cosim_file = argv[++a];\n        else if (!strcmp(argv[a], "--iq")) iq_parse(argv[++a]);\n        else if (!strcmp(argv[a], "--netin")) netin_parse(argv[++a]);\n        else if (!strcmp(argv[a], "--netdump")) netdump_parse(argv[++a]);\n        else if (!strcmp(argv[a], "--tcmd")) tcmd_parse(argv[++a]);\n        else if (!strcmp(argv[a], "--pinlog")) pin_log = 1;\n        else if (!strcmp(argv[a], "--pinsum")) pin_log = pin_sum = 1;\n        else if (!strcmp(argv[a], "--fuzz")) fz_parse(argv[++a]);\n        else if (!strcmp(argv[a], "--fzmem")) fz_range_parse(argv[++a]);\n        else if (!strcmp(argv[a], "--fzcode")) fz_code_parse(argv[++a]);\n        else if (!strcmp(argv[a], "--fzdump")) fz_dump_parse(argv[++a]);\n        else if (!strcmp(argv[a], "--pincmd")) pcmd_parse(argv[++a]);\n&|' \
    "$HERE/tools/sharc/sharc_run.c" > "$OUT/sharc_run_iq.c"
for k in 'stim_rx(sp' '"--iq"' 'iq_hook.h' 'pin_flags(flags)' '"--pinlog"' 'pin_core = c' 'stim_tx(i, w)' 'tcmd_due(c->cycles' 'pin_wr_hook(c)' 'pcmd_due(c->cycles' '"--pincmd"' 'stim_report();' 'stim_cycles = ' \
         'fz_hook.h' 'fz_init(c);' 'fz_report(c);' 'fz_frame(c, &iop, &next_frame)' '!fz_end' '"--fuzz"' '"--fzmem"' '"--fzcode"' '"--fzdump"' '"--pinsum"' \
         '"--cosim"' 'cosim_main(c, &iop, cosim_file)' 'idle_insns(c)'; do
    grep -qF "$k" "$OUT/sharc_run_iq.c" || { echo "build.sh: runner patch '$k' did not apply"; exit 1; }
done
# the core copy for the same runner: every core write of the program passes sharc_wr_hook (src/fz_hook.h: --fzmem, the
# data-memory write audit of tools/fuzzcheck.py); the DMA path is marked (fz_dma) so that the hook sees only the core's writes
sed -e 's|^uint32_t sharc_watch_lo, sharc_watch_hi;$|&\nvoid (*sharc_wr_hook)(SharcCore *, uint32_t, int);\nint fz_dma;|' \
    -e '/^SH_FAST void sharc_mem_write16(SharcCore \*c, uint32_t sa, uint16_t v)$/{n;s|^{$|{\n    if (sharc_wr_hook) sharc_wr_hook(c, sa, 16);|}' \
    -e '/^SH_FAST void sharc_mem_write32(SharcCore \*c, uint32_t a, uint32_t v)$/{n;s|^{$|{\n    if (sharc_wr_hook) sharc_wr_hook(c, a, 32);|}' \
    -e '/^SH_FAST void sharc_mem_write48(SharcCore \*c, uint32_t a, uint64_t v)$/{n;s|^{$|{\n    if (sharc_wr_hook) sharc_wr_hook(c, a, 48);|}' \
    -e '/^SH_FAST static void mem_write64(SharcCore \*c, uint32_t a, uint64_t v)$/{n;s|^{$|{\n    if (sharc_wr_hook) sharc_wr_hook(c, a, 64);|}' \
    -e '/^SH_FAST void sharc_dma_write32(SharcCore \*c, uint32_t a, uint32_t v)$/,/^}$/s|^    sharc_mem_write32(c, a, v);$|    fz_dma = 1; sharc_mem_write32(c, a, v); fz_dma = 0;|' \
    "$SRC/sharc_core.c" > "$OUT/sharc_core_fz.c"
n=$(grep -c 'sharc_wr_hook' "$OUT/sharc_core_fz.c")
[ "$n" = 5 ] && grep -qF 'fz_dma = 1; sharc_mem_write32' "$OUT/sharc_core_fz.c" || { echo "build.sh: core patch (write hook) did not apply ($n of 5 sharc_wr_hook lines)"; exit 1; }
gcc -O2 -w -DSHARC_NO_AOT -I"$SRC" -I"$HERE/src" -I"$HERE/tools/sharc" -o "$OUT/sharc_run_iq" "$OUT/sharc_run_iq.c" \
    "$OUT/sharc_core_fz.c" "$SRC/sharc_iop.c" "$SRC/ak4951.c" -lm
echo "built $OUT/sharc_run_iq"
# our own program (src/dsp_rx.asm + modules): tables, then one loader stream / region-1 file / emulator image
# per VARIANT. A variant is a generated top file that sets the build flags and includes the tables and the
# source (sasm.py has no conditional assembly: the flags are constants tested at run time).
#   dsp_rx    receive only: transmit words ignored, converter set-up off. The candidate for a radio.
#   dsp_trx   transmit path enabled: radio image 23A (since 23; before: simulation only).
#   dsp_conv  dsp_rx with the bit-banged converter set-up enabled = radio image B (O705RX03B, RADIO_TEST.md: only after A,
#             emulator first, first upload with the owner present).
#   dsp_trxconv  dsp_trx + dsp_conv: radio image 23B (receive needs B's converter set-up; also pincheck group conv).
variant() { # name TX_ENABLE CONV_ENABLE C_RECALC
    t="$OUT/rx/top_$1.asm"
    {
        echo "# generated by build.sh: variant $1"
        echo ".equ TX_ENABLE, $2"
        echo ".equ CONV_ENABLE, $3"
        echo ".equ C_RECALC, $4"
        echo ".equ PROBE, ${5:-0}"
        echo '.include "rx_tables.inc"'
        for f in "$OUT"/rx/*_tables.inc; do
            [ "$(basename "$f")" = rx_tables.inc ] || echo ".include \"$(basename "$f")\""
        done
        echo ".include \"$HERE/src/dsp_rx.asm\""
        # C: variants with C_RECALC = 0 (dsp_rx, the radio candidate, dsp_trx, dsp_conv) get the stub, no compiled C
        if [ "$4" = 0 ]; then echo ".include \"$HERE/src/c/cc_stub.asm\""; else echo '.include "c_code.inc"'; fi
    } > "$t"
    $PY "$HERE/tools/sharc/mkldr.py" "$t" --kernel "$KERNEL" -o "$OUT/rx/$1.ldr" -v
    $PY "$HERE/tools/mkic553.py" "$OUT/rx/$1.ldr" --r1 "$OUT/rx/$1_r1.bin" --image "$OUT/rx/$1_ic553.bin"
}
# one command per line: under `set -e` a failing generator must stop the build (in an `a && b` list it would not,
# and the old table file would be assembled)
for t in rx iq rxf tx; do
    $PY "$HERE/src/gen_${t}_tables.py" "$OUT/rx/${t}_tables.inc.tmp" || exit 1
    mv "$OUT/rx/${t}_tables.inc.tmp" "$OUT/rx/${t}_tables.inc" || exit 1
done
sh "$HERE/cc/ccbuild.sh" "$HERE" "$OUT"          # src/c/*.c -> $OUT/rx/c_code.inc (stub without cc1)
variant dsp_rx 0 0 0
variant dsp_trx 1 0 0
variant dsp_conv 0 1 0
variant dsp_trxconv 1 1 0
variant dsp_probe 0 0 0 1   # dsp_rx + PROBE = 1: HSK0 = heartbeat + one edge per SPIB byte (06P's behaviour; simulation only now)
variant dsp_probe17 0 0 0 7 # dsp_rx + PROBE = 7: the A image + a post-mortem link report on HSK1 (radio image O705RX17P)
variant dsp_probe15 0 0 0 6 # dsp_rx + PROBE = 6: 15A + stage pulses + main-loop heartbeat on HSK0 (radio image O705RX15P)
variant dsp_probe14 0 0 0 5 # dsp_rx + PROBE = 5: 13P report + interrupts one at a time (radio image O705RX14P)
variant dsp_probe10 0 0 0 4 # dsp_rx + PROBE = 4: stage pulses + slow serial report from registers, no interrupt (radio image O705RX10P)
variant dsp_probe9 0 0 0 3  # dsp_rx + PROBE = 3: stage pulses + polled status frames, interrupts only on request (radio image O705RX09P)
variant dsp_probe8 0 0 0 2  # dsp_rx + PROBE = 2: HSK0 = start-up stage pulses + status frames (radio image O705RX08P, diagnostics)
if [ -f "$OUT/rx/c_present" ]; then
    variant dsp_rx_c 0 0 1      # dsp_rx with the C version of recalc. SIMULATION ONLY (cc/README.md section 8)
    variant dsp_rx_c0 0 0 2     # dsp_rx, assembly recalc, C runtime initialised: reference for tools/ccheck.py
    $PY "$HERE/tools/ccheck.py" --addr "$OUT/rx/top_dsp_rx_c.asm" || exit 1   # src/c/addr.h against the .equ values
else
    echo "build.sh: no g21k cc1: variant dsp_rx_c skipped"
fi
# the SD-card files for the radio test (RADIO_TEST.md), in IC553 byte order, no tag; size and CRC-32 as firmware-main's
# `dsp load` prints them (tools/mkradio.py), plus the SHA-256 of the file:
#   O705RX06A.LDR = variant dsp_rx   (converter routine disabled: nothing on RBT_DO_IF / RBT_CK_IF)
#   O705RX06B.LDR = variant dsp_conv (identical sources; CONV_ENABLE = 1: ICOM's converter words, bit-banged, SPI never enabled)
# 06 = 05 + the CPU link with 8-bit SPIB words as ICOM (DSPCS goes high after every byte; radio: 05A never took 020000A0).
# 04 / 05 stay in radio/ untouched (tested on the radio; tools/cosim.py replays their radio lines).
# 07A / 07B = 06 + the probe hooks (inactive, PROBE = 0) + CP without the PCI bit; O705RX06P = the probe (PROBE = 1).
# (The radio-tested 06A da6a3d39 was overwritten by a rebuild on 2026-12-08 night; its file name is no longer produced.)
# 04 = 03 + the FLAGS rules of the silicon (HSK1 low by a value write; radio 2026-12-08: 03A failed with HSK1 high).
# 05 = 04 + rbt_cs drives FLAG8 only if its pin reads high (review 2026-12-08, MEDIUM 1).
# Older names are moved to radio/stale/ so that only the current pair can be picked up (03A stays there: tools/cosim.py
# replays the radio's observation of it on the model). 04A / 04B are NOT touched by this script (on the radio in test).
mkdir -p "$OUT/radio/stale"
for f in "$OUT"/radio/O705RX0[0-3]*; do
    [ -e "$f" ] && { mv "$f" "$OUT/radio/stale/" || exit 1; }
done
# 08A / 08B / 08P (2026-12-08 night, after 06P: no HSK0 edge after HSK1 low) = 07 + ICOM's core start-up (kernel: IMASK / IRPTL
# cleared, register snapshot KSNAP, no bare PMCTL write, cache flushed before the vector table; program: core_init, pll_init).
# O705RX06P (radio-tested, crc 4d902de0) and O705RX07A / 07B are NOT written any more: they stay in radio/ as they are.
# 09A / 09B / 09P (after 08P on the radio: dead at MODE1 IRPTEN) = 08 + stage pulses 6..8 + the 09P probe; 08A / 08B / 08P stay.
# 10P (after 09P: per-pass HSK0 toggles) = the 09 sources + PROBE = 4; 09A / 09B / 09P stay as they are (10A / 10B only for check.sh; not for the radio).
# 11A / 11B / 11P (after 10P on the radio: DM(base, Ix) with a small Ix fails; probe loops with a CALL at the loop end):
# every DM(base, Ix) became MODIFY(Ix, base) / NOP / NOP / DM(0, Ix) / MODIFY(Ix, -base); 10A / 10B / 10P stay as they are.
# 12A / 12B / 12P (after 11P: no SPIB byte reached the ring): SPIB receive arm exactly as ICOM (SPIDMACB 0x82, TCB CP full
# address); 12P reports the SPIB registers. 11A / 11B / 11P stay as they are.
# 13A / 13B / 13P (after 12P: the SPIB chained DMA never started): the first ring block written into IISPIB / IMSPIB / CSPIB
# before CP and the enable, as ICOM. 12A / 12B / 12P stay as they are.
# 14A / 14B / 14P (after 13A died at MODE1 IRPTEN, 13P's polled link worked): receive images without any interrupt (polled
# main loop, as ICOM); 14P tests the interrupt mechanism step by step. 13A / 13B / 13P stay as they are.
# 15A / 15B / 15P (after 14A: start-up complete, then 020000A0 never taken): the speaker SPORT write only into a buffer
# with room (no core hang); 15P = 15A + main-loop heartbeat. 14A / 14B / 14P stay as they are.
# 16A / 16B / 16P (after 15A: identity word 4 of 6 lost): link byte gap 1 ms, reply timeout 20 ms. 15* stay as they are.
# 17P (after 16A: identity word 4 of 6, loop alive): 16A + link counters + post-mortem report on HSK1. 17A / 17B = 16A + the
# counters (no behaviour change). 16* stay as they are.
# 18A / 18B (after 17A: link OK, no receive signal): 17 + debug words through the identity query (E00000kk, kk >= 6).
# 19A / 19B (after 18B received on the radio): + USB AF on DAX_DET2 slot 1 (SPORT1 A, IC301), word 01 bit 14 / word 51.
# 20A / 20B (radio 2026-12-09: filters wider than stock): 38 filter classes by -6 dB half width (src/gen_rx_tables.py).
# 21A / 21B: + the panorama frames (src/scope.inc, docs/UI_DESIGN.md 4). 20A / 20B stay as they are.
# 21C / 21D = 21A / 21B with the panorama's bin table moved off the group table (radio: left-edge spikes from frame 2 on).
# 22A / 22B = 21C / 21D + the wide scope (span codes 4..8, FPGA OWN15 scope link, src/scope.inc). 21C / 21D stay as they are.
# 22C / 22D = 22A / 22B with the panorama's window / FFT / power / bin steps rewritten for speed (hardware loops, parallel moves,
# split-complex buffer; the frames and the audio are bit for bit those of 22A / 22B). 22A / 22B stay as they are.
# 23A / 23B = 22C / 22D with the TRANSMIT path on (TX_ENABLE = 1: variants dsp_trx / dsp_trxconv; owner decision 2026-12-09: own
# code transmits, into the 50 W 30 dB load only) + the 1.0 s refresh time-out of word 00 (src/tx.inc). 22C / 22D stay as they are
# (this loop no longer writes them: tx.inc is part of every variant, so a rebuilt 22C would not be the delivered file).
# 23C / 23D = 23A / 23B + the scope frame is ANNOUNCED (HSK0 high, SPI still receiving) and goes out at the CPU's first read:
# a command word racing the frame start is no longer lost (radio 2026-12-09: receiver held after retunes). 23A / 23B stay.
# 23E / 23F = 23C / 23D + the CW side tone in RECEIVE in every variant (word 00 bit 21, docs/CW_KEYER.md 4.2; capability bit 7 of
# the 7E 00 reply; USB AF gets it through the word-51 mixer, word 01 bit 15). 23C / 23D stay.
# 24A / 24B = the RECEIVE-ONLY images (TX_ENABLE = 0: dsp_rx / dsp_conv, as 22B) from the same sources as 23E / 23F (frame
# announcement + side tone in receive). The radio runs 24B for receive; 23F only for transmit tests. 23E / 23F are written again
# from the same sources (byte for byte the delivered files, checked by their CRCs in RADIO_TEST.md).
# 23G / 23H = 23E / 23F + word 7E 05 00 LL (0..60 dB on every transmit output after the modulators; 7E 00 reply bit 15). 24A / 24B and
# 23E / 23F stay as delivered (tx.inc is assembled into every variant, so rebuilt 24A / 24B would differ from the delivered files).
# 24C / 24D (receive only) and 23I / 23J (transmit) = 24A / 24B and 23G / 23H with the panorama's window / FFT / power / bin steps of
# 22A / 22B again (radio 2026-12-10: 24B sent every bin as 0xFF; the 22C steps are kept in src/scope_fft22c.inc, not included) and
# without the TXSPIB write of the frame announcement (the lost-word fix stays). 24A / 24B and 23G / 23H stay as delivered.
# 23K (dsp_trxconv: the TX test image, with B's converter set-up) / 23L (dsp_trx) = 23J / 23I + SPORT2 configured as ICOM (both channels
# off, then both enables), a progress-based watchdog (23J's backlog test fired on a working SPORT that started late) and key-time
# debug words E0000013..1B. 24C / 24D and 23I / 23J stay as delivered.
# 23M (dsp_trxconv, test this) / 23N (dsp_trx) = 23K / 23L + the transmit inputs read with absolute IOP addresses (no DAG access to
# IOP registers), microphone / codec debug words E000001C..4A, and the DEBUG source 7E 02 03 xx (internal 1 kHz tone).
# 23O (dsp_trxconv, test this) / 23P (dsp_trx) = 23M / 23N + SPORT3 A drained every frame while the wide scope does not read it (with
# FS_BOTH a full A buffer stopped B: radio 23M, 2 microphone words in all), readbacks E000004B..4D, the raw TWI result in the log.
# 23Q (dsp_trxconv, test this) / 23R (dsp_trx) = 23O / 23P + the microphone codec IC251 in mono ADC mode (00 = C2 / C6: the microphone
# RIN1 in both SDTO slots; radio 23O: IN_MIC 0.999999 with nobody at it), the R slot chosen by word number, the low byte masked as
# stock (AND FFFFFF00), readbacks E000004E..58 (the last 8 raw RXSP3B words, IN_MIC mean / mean square, word count).
# 23S (dsp_trxconv, product v19) / 23T (dsp_trx) = 23Q / 23R + the microphone DC block (one pole, 100 Hz) in front of ICOM's mix and a
# peak limiter / AGC into the modulator (-3 dB of the mode's full scale, instant attack, 10 ms hold, 300 ms release; mic mix only, the
# 7E 02 03 test tone bit for bit as 23Q), readbacks E0000059..5C. 23Q / 23R stay as delivered (radio-tested, v18).
# 23U (dsp_trxconv, product v20) / 23V (dsp_trx) = 23S / 23T + a 7th-order elliptic SSB low pass AFTER the limiter (2400 Hz default, 2100 Hz
# or off by the extension word 7E 06 mm bb), a start-of-key microphone blank (50 ms default, mm x 10 ms, then a 10 ms rise), the codec's
# mic amp 3 dB lower (IC251 02 = 06: +18 dB), readbacks E000005D..5F. 23S / 23T stay as delivered (radio-tested, v19).
# 23W (dsp_trxconv, product v21) / 23X (dsp_trx) = 23U / 23V + the codec's mic amp another 6 dB lower (IC251 02 = 04: +12 dB) with a x 2.0
# digital make-up, a noise gate on the mic term (7E 07 tt ff, default on at -50 dBFS, -15 dB), a mic-release mute (7E 07 bit 1, sent by
# the fw at the mic PTT release), a 3-band transmit equalizer (7E 08) and a 3-band receive equalizer on the speaker audio (7E 09),
# readbacks E0000060..63. 23U / 23V stay as delivered (radio-tested, v20).
# 23Y (dsp_trxconv, product v22) / 23Z (dsp_trx) = 23W / 23X + an ADAPTIVE start-of-key mic blank (7E 06 mm bit 7, default: until the codec input
# settled, 20..250 ms; the limiter and the DC block from rest at its end), the panorama fed by the transmit output while transmitting
# (frame flag bit 3), no frame announced while an answer waits, the equalizer words in effect start as 0 / 0 / 0 dB off, readbacks
# E0000064..66. 23W / 23X stay as delivered (radio-tested, v21).
# 25A (dsp_trxconv, product v23) / 25B (dsp_trx) = 23Y / 23Z + the transmit panorama at most one slice per transmit frame, right after the
# frame's DFX_TXIF words (radio v22: -42 dBc floor with it on); the slack watch E0000067; the transmit monitor on the wide spans too (its
# 48 kHz spectrum placed on the wide axis); the wide spans' 240 bins over the usable span (100 / 250 / 500 / 1000 / 2000 kHz, was fs);
# the RF ramp-down 8 ms S-shaped, the mic-release mute 8 ms S-shaped; a two-tone test source (7E 02 03 04: 700 + 1900 Hz). 23Y / 23Z
# stay as delivered (radio-tested, v22; out/ifdsp/radio/O705RX23Y.LDR restored from main/firmware/images after a rebuild of the v23 sources).
# 25C (dsp_trxconv, product 20261215v02) / 25D (dsp_trx) = 25A / 25B + a 20 ms delay line on the mic term in front of the mic-release mute
# (radio v01: a release thump of ~0.1 W PEP, the click modulated before the mute word arrived; the fw now sends that word from its 1 kHz
# interrupt). 25A / 25B stay as delivered (radio-tested, v23 .. 20261215v01).
# 25E (dsp_trxconv, product 20261215v03) / 25F (dsp_trx) = 25C / 25D + the PTT-step mute (tx_pstep: a 10 Hz low pass of the raw mic re its slow DC over
# 0.03 FS mutes the delayed mic term like the fw's word; radio v02: the thump still -27 dBc, the word late behind HSK0 / the UI), readback
# E0000068. 25C / 25D stay as delivered (radio-tested, 20261215v02).
# 25G (dsp_trxconv, product 20261215v04) / 25H (dsp_trx) = 25E / 25F + SPORT2 A slack: a 16-word ring with 2 extra zero frames queued at every key
# (+41.7 us), tq_flush also at the start of every frame, after the link poll and after the panorama slice (radio v03: broadband spikes
# ~15/s keyed, E0000067 DERR_A: the frame's words reached the 2-word hardware buffer after the SPORT needed them on the slower chip),
# the main-loop PHASE and the slack / pass-length watch E0000069..6C. 25E / 25F stay as delivered (radio-tested, 20261215v03).
# 25I (dsp_trxconv, product 20261215v06) / 25J (dsp_trx) = 25G / 25H + the word-00 refresh as a pure keep-alive: a word 00 equal to the last one
# with no latched stop (TXTO / TXERR) only restarts the 1.0 s refresh time-out (no tx_raise FLAGS write, no tx_recalc; count TXW00K
# 0xB336F). Radio 20261215v05: a ~5 ms click (-37 dBc at +7 kHz) at every RT-core refresh (word 00 + E0000012, dsp_ms); cosim txw00:
# DFX_TXIF bit for bit the steady key's with and without the refresh, in 25G as well. 25G / 25H stay as delivered (radio-tested, v04 / v05).
# 25K (dsp_trxconv, product 20261216v01) / 25L (dsp_trx) = 25I / 25J + SPORT2 B (the speaker) with A's slack: radio v06 (25I) still clicked
# (~5 ms, -34..-45 dBc at +7 kHz) on every link reply in voice keys (USB tone / two-tone), TUNE clean. SPORT2 runs A (DFX_TXIF) and B with
# FS_BOTH; B was fed just in time at the end of every sample() - after a link reply the chip let it run empty, and an empty channel
# suppresses the whole SPORT2 frame (DFX_TXIF sends 0). Now one zero frame into B's buffer and SPK_PRE in its queue at the key, spk_flush
# at tx_run / after the slice, E0000067 bit 30 = DERR_B (src/tx.inc SPK_PRE; model: sharc_iop.c FS_BOTH transmit coupling, sharc_run
# --slow, cosim group txslow). 25I / 25J stay as delivered (radio-tested, 20261215v06).
# 25M (dsp_trxconv, product 20261216v02) / 25N (dsp_trx) = 25K / 25L + the IQ stream (src/iqout.inc) through a 32-word queue: radio
# 2026-12-15 (25K, CPU 20261216v01f, mode 1 tags): every other frame lost and the frame between junk - two frames handled back to back
# wrote 4 words into SPORT6 B's 2-word buffer (BHD: the last entry overwritten, [L(n), R(n+1)] sent, then an empty buffer). Now
# iq_put / iq_flush (buffer filled only while DXS says not full; iq_flush beside spk_flush in the main loop and after the panorama
# slice) and IQ_PRE = 3 zero frames of slack at every stream start. 25K stays as delivered (radio-tested, 20261216v01; restored from
# main/firmware/images after this build had rewritten it); the delivered 25L was overwritten by this build (rebuilt copy in out/ifdsp/radio/stale).
# 25O (dsp_trxconv, the product image) / 25P (dsp_trx) = 25M / 25N + the Bluetooth headset audio (docs/BT_HEADSET_PLAN.md 8 step 1, CONTRACT.md 7.1):
# DAX_DET2 slot 0 = ICOM's word-52 mixer (word 01 bit 21 gate, bit 22 tones, word 52 law B x 4.11; board.inc bt_out), BT MOD (SPORT0 A L)
# in the mic mix x (word 01 bit 10 ? 0 : 1), word 00 bit 5 = BT MOD replaces MIC1 (mix and VOX), SPORT0 A on in
# receive while word 00 bit 5 is set, readbacks E000006E..70; with the stock bits (21 / 22 / 5 clear, 10 set) the outputs are those of 25M / 25N (tools/btcheck.py
# group same). 25M / 25N stay as delivered (this loop no longer writes them; 25M = main/firmware/images/O705RX25M.LDR).
# 25Q (dsp_trxconv, the product image, product 20261216v07) / 25R (dsp_trx) = 25O / 25P + the BT MOD gain (radio 20261216v06: the Shokz headset
# at IC301 LIN1 only ~ -41 dBFS RMS, no usable modulation even at word 58 = FF): 7E 0A 00 gg = gg dB (0..30, default 20) on BT MOD after its
# DC block, before the mix and on the VOX detector's BT input, never MIC1; readbacks E0000071 (80000000 | gg), E0000072 (the BT term's
# mean square at the mix = E6F x gain^2) (CONTRACT.md 7.1, tools/btcheck.py group gain). 25O / 25P stay as delivered (radio-tested,
# 20261216v05 / v06; 25O = main/firmware/images/O705RX25O.LDR).
# 25S (dsp_trxconv, the product image, product 20261217v08) / 25T (dsp_trx) = 25Q / 25R + the speaker queue flushed at the start of every
# frame (src/dsp_rx.asm isr_r). Radio 20261217v03 (25Q): SPORT2 B ran empty ~110 times a second in receive (SPCTL2 DERR_B set,
# E000000B +110/s, steady): the CW side tone rasped; 25S on the radio (20261217v05, its first form): 0 a second; receive only since 20261217v07 (cosim txpoll); from 20261217v08 also the FM / DV channel filters 8th-order Bessel instead of
# Butterworth at the same -6 dB points (gen_rx_tables.py BQF; owner: FM rasps; model THD of a 1 kHz tone FIL2 2.5 kHz dev 5.5 % -> < 1 %). 25Q / 25R stay
# as delivered (radio-tested, 20261216v07 .. 20261217v03; 25Q = main/firmware/images/O705RX25Q.LDR, rebuilt bit for bit from these sources without the isr_r flush).
# 25U (dsp_trxconv, the product image) / 25V (dsp_trx) = 25S / 25T + the other board variant (2026-12-18, a friend's IC-705 silent on v0.3):
# board_init reads the codec straps FLAG11 / FLAG12 before driving them and programs ICOM's 0x18 codec lists where one reads low
# (src/board.inc TITAB1 / TITAB2 / TITABS, BRDV, debug word E0000073; tools/pincheck.py group audio18). 25S / 25T stay as delivered
# (release v0.3; 25S = main/firmware/images/O705RX25S.LDR).
# 25Y (dsp_trxconv, the product image) / 25Z (dsp_trx) = 25U / 25V + the receive tone squelch (PMR446 / FM repeaters, 2026-12-18): extension
# word 7E 0B hh ll (kind CTCSS / DCS normal / DCS inverted + the tone index of TXCTCSS or the 9-bit DCS code) - in FM the speaker and the
# headset receive gates open only on the selected CTCSS tone (two staggered 0.4 s Goertzel windows at 1500 Hz) or DCS word (134.4 bit/s
# DPLL, the word twice within 0.4 s); class-A bits 8 / 9 = active / matched (src/tone.inc, CONTRACT.md 7, tools/tonecheck.py groups tsql,
# dcs, tsqlbudget). Kind 0 (the default) = 25U / 25V's audio bit for bit. 25U / 25V stay as delivered (25U = main/firmware/images/O705RX25U.LDR).
# 25W (dsp_trxconv, the product image) / 25X (dsp_trx) = 25U / 25V + src/wide.inc (the wide IQ routes 7E 57 / 7E 58, docs/BANDWIDTH.md; the wide
# branch built them under the names 25U / 25V) + the receive tone squelch above (25Y / 25Z on the PMR446 branch): the ONE IF-DSP program of
# the 20261219v06 session firmware (FPGA OWN22AT). 7E 0B reaches tn_cmd through wd_cmd (ext_cmd: one jump for both).
# 27A (dsp_trxconv, the product image) / 27B (dsp_trx) = 25W / 25X + src/apath.inc: the two CPU audio paths (CONTRACT.md 7.2) - 7E 0C 00 0m the
# microphone term (after the mic gain, low-passed at 3 kHz) on DCX_REC (SPORT7 B) while keyed, 7E 0D 00 vv DCR_PLAY L (SPORT5 B) into the speaker /
# phones / BT audio in receive with the demodulator muted by bit 1; capability bit 14 of the 7E 00 reply; debug words E000007C..7E. With both words
# off the outputs are those of 25W / 25X (tools/apathcheck.py, check.sh step 18). 25W / 25X stay as delivered (25W = main/firmware/images/O705RX25W.LDR).
# 27C (dsp_trxconv, the product image) / 27D (dsp_trx) = 27A / 27B + the RECORDER (GitHub issue 7, the main CPU's rtcore/rec.c): 7E 0C 00 0m bit 1
# puts the receive audio before the AF law (receiving) / the modulation sum (keyed) on DCX_REC through the class-33 low pass (-3 dB 4.5 kHz, for
# 12 kS/s); capability E000007C bit 30 (CONTRACT.md 7.2, tools/apathcheck.py group recorder). 27A / 27B stay as delivered (27A =
# main/firmware/images/O705RX27A.LDR): with bit 1 clear the outputs are those of 27A / 27B.
# 27M (dsp_trxconv) / 27N (dsp_trx) = 27I / 27J + SPORT1 output queue.
# 27I (dsp_trxconv) / 27J (dsp_trx) = 27G / 27H + broadband IF gain.
# 27G / 27H = 27E / 27F + USB IF output.
# 27E / 27F = 27C / 27D + src/cessb.inc: CESSB (GitHub issue 12) - 7E 0E mm dd, a look-ahead (136 frames)
# windowed gain on the Hilbert modulator's complex baseband that keeps |z| at the SSB ceiling while the 23S limiter in front is relaxed by the
# level (voice USB / LSB with the microphone mix only; off by default); readbacks E000007F..81 (CONTRACT.md 7.3, tools/txcheck.py group cessb).
# 27C / 27D stay as delivered (27C = main/firmware/images/O705RX27C.LDR): with CESSB off the outputs are those of 27C / 27D bit for bit.
for v in 27M:dsp_trxconv 27N:dsp_trx; do
    n=O705RX${v%%:*}
    # (no pipe: a pipe's status is that of its last command, a failing mkradio.py would leave the old file and exit 0)
    $PY "$HERE/tools/mkradio.py" "$OUT/rx/${v#*:}.ldr" -o "$OUT/radio/$n.LDR.tmp" > "$OUT/radio/$n.txt.tmp" || exit 1
    h=$(sha256sum "$OUT/radio/$n.LDR.tmp") || exit 1
    echo "sha256 ${h%% *}  $n.LDR" >> "$OUT/radio/$n.txt.tmp" || exit 1
    mv "$OUT/radio/$n.LDR.tmp" "$OUT/radio/$n.LDR" || exit 1
    mv "$OUT/radio/$n.txt.tmp" "$OUT/radio/$n.txt" || exit 1
    cat "$OUT/radio/$n.txt"
done
