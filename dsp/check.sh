#!/bin/sh
# Offline checks of the IF-DSP tool chain and programs. Runs INSIDE the container, after build.sh:
#   ./docker.sh check sh check.sh
# Each step prints its own PASS/FAIL lines; the last lines are a summary "CHECK <step> PASS|FAIL".
# Log: /work/out/ifdsp/check.log. Exit 1 if any step failed. Nothing is hidden: a failing step
# does not stop the others.
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${OUT:-$HERE/../out/ifdsp}
R=$OUT/sharc_run
EX=$HERE/tools/sharc/examples
PY="python3 -I -B"
LOG=$OUT/check.log
SUM=""
bad=0
step() { # name, status
    if [ "$2" = 0 ]; then SUM="$SUM
CHECK $1 PASS"; else SUM="$SUM
CHECK $1 FAIL"; bad=1; fi
}
{
echo "== 1 sasm -> sdis -> sasm round trip (hwtest programs + examples + boot kernel)"
$PY "$HERE/tools/sharc/sdis_check.py"; step roundtrip $?

RX=$OUT/rx
img() { case $1 in dsp_rx|dsp_trx|dsp_conv|dsp_trxconv|dsp_probe|dsp_probe8|dsp_probe9|dsp_probe10|dsp_probe14|dsp_probe15|dsp_probe17|dsp_rx_c|dsp_rx_c0) echo "$RX/$1_ic553.bin";; *) echo "$EX/build/$1_ic553.bin";; esac; }
ldr() { case $1 in dsp_rx|dsp_trx|dsp_trxconv) echo "$RX/$1.ldr";; *) echo "$EX/build/$1.ldr";; esac; }

echo "== 2 ROM boot (modelled SPI-slave boot ROM + our boot kernel) to the entry 0x8C100"
for p in dsp_min dsp_radio dsp_rx dsp_trx; do
    n=$(($(wc -c < "$(ldr $p)") / 4))
    o=$("$R" --image "$(img $p)" --rom-boot --stop-pc 0x8C100 -n 50000000 -q)
    echo "$o" | grep -E '^stop: pc|^spi slave'
    echo "$o" | grep -q '^stop: pc 08c100 ' && \
        echo "$o" | grep -q "^spi slave: $n words, $n by DMA, 0 overflows, 0 lost"
    s=$?
    echo "$( [ $s = 0 ] && echo PASS || echo FAIL ) $p: entry reached, all $n stream words by DMA, none lost"
    step "romboot_$p" $s
done

echo "== 3 CPU link (model of ICOM fw 1.40's RSPI3 master): identity replies, class F"
for p in dsp_min dsp_radio dsp_rx dsp_trx; do
    # dsp_min / dsp_radio (examples, ic705_dsp.inc, NOT for a radio) keep 32-bit SPIB words: they run with DSPCS held over a whole
    # word (SHARC_SPIB_CS_WORD=1); dsp_rx runs with DSPCS high after every byte, as the radio's RSPI3 does (sharc_iop.c)
    cw=0; case $p in dsp_rx|dsp_trx) ;; *) cw=1;; esac
    o=$(SHARC_SPIB_CS_WORD=$cw "$R" --image "$(img $p)" --cpu -n 60000000 -q | grep '^CPU ')
    s=0
    for q in e0000000:f0333036 e0000001:f0303031 e0000002:f0333030 e0000004:f0333030; do
        cmd=${q%:*}; want=${q#*:}
        got=$(echo "$o" | awk -v c="$cmd" '$5 == c {f = 1; next} f && $5 == "ffffffff" && $7 ~ /^f/ {print $7; exit}')
        if [ "$got" = "$want" ]; then echo "PASS $p: query $cmd -> $got"; else
            echo "FAIL $p: query $cmd -> '$got' want $want"; s=1; fi
    done
    step "identity_$p" $s
done

echo "== 4 dsp_radio demodulators (tone on DFR_RXIF -> speaker net DAX_DET1 L)"
SHARC_SPIB_CS_WORD=1 $PY "$EX/demod_check.py" --run "$R"; step demod $?     # dsp_radio: example, 32-bit SPIB words (see step 3)

echo "== 5 bare-metal peripheral programs (tools/sharc/hwtest/t_*.asm) on the model"
$PY "$HERE/tools/sharc/sharc_hw.py" --run "$R"; step hwtest $?

echo "== 6 instruction-level tests of the core (hand-encoded ISA / VISA)"
$PY "$HERE/tools/sharc/test_core.py" "$R"; step core $?

echo "== 7 safety: the primary SPI (pins that the FPGA can route to flash IC553) is never a master"
# IOP access report of a 0.5 s run with the CPU model (no --rom-boot: the runner loads the image, so only the program's own
# accesses are in the report): SPICTL (0x1000) may only ever be written with 0, and SPIFLG (0x1001), TXSPI (0x1003), SPIBAUD
# (0x1005) must not be touched at all. The SPI DMA registers (SPIDMAC 0x1084, IISPI / IMSPI / CSPI / CPSPI 0x1080..0x1083, HWR
# register list) are checked by tools/fuzzcheck.py --group spi below, with the boot phase and negative self-tests.
CV=""; [ -f "$RX/c_present" ] && CV="dsp_rx_c dsp_rx_c0"
for p in dsp_min dsp_radio dsp_rx dsp_trx dsp_conv dsp_trxconv dsp_probe dsp_probe8 dsp_probe9 dsp_probe10 dsp_probe14 dsp_probe15 dsp_probe17 $CV; do
    o=$("$R" --image "$(img $p)" --cpu --tone 1000:-40 -n 120000000 -q | grep -E '^  0100[0-9a-f] ')
    echo "$o"
    s=0
    echo "$o" | grep -qE '^  01000 r[0-9]+ +w1 += 00000000$' || s=1
    echo "$o" | grep -qE '^  0100[135] ' && s=1
    echo "$( [ $s = 0 ] && echo PASS || echo FAIL ) $p: SPICTL written once, with 0; SPIFLG / TXSPI / SPIBAUD untouched"
    step "spi_master_off_$p" $s
done
$PY "$HERE/tools/fuzzcheck.py" --group spi --run "$OUT/sharc_run_iq"; step spi_dma $?

echo "== 8 dsp_rx (src/dsp_rx.asm): receive command words of firmware-main, one run of the runner per case (tools/rxcheck.py)"
for g in modes demod gate levels filters smeter budget scope; do
    $PY "$HERE/tools/rxcheck.py" --group $g --run "$OUT/sharc_run_iq" --image "$RX/dsp_rx_ic553.bin"; step rx_$g $?
done

echo "== 8b dsp_rx receive features (src/rxfeat.inc): AGC, noise blanker, noise reduction, notches, FM / AM noise detector, route, budget (tools/rxfcheck.py)"
for g in agc rfgain nb nr notch fm misc budget; do
    $PY "$HERE/tools/rxfcheck.py" --group $g --run "$OUT/sharc_run_iq" --image "$RX/dsp_rx_ic553.bin"; step rxf_$g $?
done

echo "== 8c dsp_rx second FPGA stream DFR_WFM (SPORT4 B, src/wfm.inc): WFM audio, ICOM's ADC-overload rule, WFM S-meter, B absent, budget (tools/wfmcheck.py)"
for g in audio ovf smeter robust budget; do
    $PY "$HERE/tools/wfmcheck.py" --group $g --run "$OUT/sharc_run_iq" --image "$RX/dsp_rx_ic553.bin"; step wfm_$g $?
done

echo "== 8d RDS in WFM (FPGA OWN19: the RDS baseband on DFR_RXIF): own RDS encoder -> DFR_RXIF -> WFM + IQ stream mode 2 -> main/digi RDS decoder; budget (tools/rdscheck.py)"
for g in decode budget; do
    $PY "$HERE/tools/rdscheck.py" --group $g --run "$OUT/sharc_run_iq" --image "$RX/dsp_rx_ic553.bin"; step rds_$g $?
done

echo "== 9 dsp_rx pin state after init, as the runner sees it (tools/pincheck.py; SCHEMATIC_AUDIT.md items 1-4); dsp_trx / dsp_conv / dsp_trxconv where it applies; group conv = the converter routine waveform"
VAR="--variant dsp_trx=$RX/dsp_trx_ic553.bin --variant dsp_conv=$RX/dsp_conv_ic553.bin --variant dsp_trxconv=$RX/dsp_trxconv_ic553.bin"
for g in kernel static flags handover audio audio18 conv; do
    if [ $g = kernel ]; then X="--image dsp_min=$EX/build/dsp_min_ic553.bin --image dsp_radio=$EX/build/dsp_radio_ic553.bin"; else X=""; fi
    $PY "$HERE/tools/pincheck.py" --group $g --run "$OUT/sharc_run_iq" --rx "$RX/dsp_rx_ic553.bin" $VAR $X; step pin_$g $?
done

echo "== 10 C control code (g21k compiler, src/c/): recalc in C against the assembly reference (tools/ccheck.py), rxcheck groups on dsp_rx_c, compiler self-test"
if [ -f "$RX/c_present" ]; then
    for g in static equiv audio regs stack cost; do
        $PY "$HERE/tools/ccheck.py" --group $g --run "$OUT/sharc_run_iq"; step cc_$g $?
    done
    for g in modes demod gate levels filters smeter budget; do
        $PY "$HERE/tools/rxcheck.py" --group $g --run "$OUT/sharc_run_iq" --image "$RX/dsp_rx_c_ic553.bin"; step rxc_$g $?
    done
    CCB=${CC_BIN:-/work/out/ifdsp/cc/bin}; [ -x "$CCB/cc1" ] || CCB=$OUT/cc/bin
    OUT=$OUT/cc CCBIN=$CCB sh "$HERE/cc/run.sh"; step cc_selftest $?
else
    echo "SKIP step 10: build.sh found no g21k cc1 (stub c_code.inc), there is no variant dsp_rx_c"
fi

echo "== 11 IQ stream to the main CPU (src/iqout.inc, tools/iqcheck.py; format: CONTRACT.md section 6)"
for g in link m1 m2 m3 sync switch speaker budget; do
    $PY "$HERE/tools/iqcheck.py" --group $g --run "$OUT/sharc_run_iq" --image "$RX/dsp_rx_ic553.bin"; step iq_$g $?
done

echo "== 12 dsp_trx transmit path (src/tx.inc, (27E) src/cessb.inc; radio images 23A / 23B): transmit only while word 00 bit 23 (not 22) is refreshed; dsp_rx safety (TX_ENABLE = 0): tools/txcheck.py"
for g in ssb cw am fm data alc keying ctcss vox switch safety stone att mic limiter txbw blank gate eq budget v23 v02 v03 cessb; do
    $PY "$HERE/tools/txcheck.py" --group $g --run "$OUT/sharc_run_iq" --image "$RX/dsp_trx_ic553.bin" --rximage "$RX/dsp_rx_ic553.bin"; step tx_$g $?
done

echo "== 13 co-simulation of firmware-main's link (tools/cosim.py + tools/cosim_seq.py: the exact command sequences of main/diag/ and main/probes/ with the CPU's timing rules, against our program; the dsp load boot, HSK1 order, status reply blocks)"
for g in boot probe8 probe9 probe10 probe14 scope txscope txclean txpoll txw00 txslow scopew retune wedge hsk1 on smeter ctl audio tx status; do
    $PY "$HERE/tools/cosim.py" --group $g --run "$OUT/sharc_run_iq" --rx "$RX/dsp_rx_ic553.bin" --variant dsp_trx="$RX/dsp_trx_ic553.bin" \
        --variant dsp_probe="$RX/dsp_probe_ic553.bin" --variant dsp_probe8="$RX/dsp_probe8_ic553.bin" --variant dsp_probe9="$RX/dsp_probe9_ic553.bin" --variant dsp_probe10="$RX/dsp_probe10_ic553.bin" --variant dsp_probe14="$RX/dsp_probe14_ic553.bin" \
        --variant dsp_conv="$RX/dsp_conv_ic553.bin" --variant dsp_trxconv="$RX/dsp_trxconv_ic553.bin" --ldrdir "$RX" \
        --radio "$OUT/radio/O705RX27F.LDR" --radiob "$OUT/radio/O705RX27E.LDR" --radio-var dsp_trx --radiob-var dsp_trxconv; step cosim_$g $?
done

echo "== 14 command-link fuzz (tools/fuzzcheck.py, src/fz_hook.h): random and malformed words / lengths over the CPU link, simulated minutes per variant"
# One runner process per seed, the CPU model replaced by a generated script (--fuzz); criteria a no hang, b no out-of-range write
# (core write hook), c pins, d outputs bounded, each read from runner evidence. fuzz_neg = negative self-tests of the four criteria.
# trx_overrun: dsp_trx with bursts of 100 / 40 cycles between frames (40..100 times the wire rate) and the directed bursts while
# transmitting at full drive (no SPORT underflow, no repeated DFX_TXIF word; none lost at wire rate): link_poll is bounded per call.
for g in rx trx trx_overrun conv trxconv neg; do
    $PY "$HERE/tools/fuzzcheck.py" --group $g --run "$OUT/sharc_run_iq"; step fuzz_$g $?
done

echo "== 15 tone module (src/tone.inc): FM class-A word (ICOM 12b76f..12b79d), capability bit 5 of the 7E 00 reply; (25Y / 25Z) the receive tone squelch 7E 0B: CTCSS, DCS, budget (tools/tonecheck.py)"
for g in classa cap tsql dcs tsqlbudget; do
    $PY "$HERE/tools/tonecheck.py" --group $g --run "$OUT/sharc_run_iq" --image "$RX/dsp_rx_ic553.bin" --trximage "$RX/dsp_trx_ic553.bin"; step tone_$g $?
done

echo "== 16 Bluetooth headset audio (25O / 25P; 25Q / 25R: the BT MOD gain 7E 0A): DAX_DET2 slot 0 = the word-52 mixer, BT MOD (SPORT0 A L) in the transmit mix, VOX, readbacks, stock bits = 25N / 25M (tools/btcheck.py)"
for g in rxout tones txmix vox dbg gain same; do
    $PY "$HERE/tools/btcheck.py" --group $g --run "$OUT/sharc_run_iq" --image "$RX/dsp_trx_ic553.bin" --rximage "$RX/dsp_rx_ic553.bin" \
        --convimage "$RX/dsp_trxconv_ic553.bin" --ref25n "$OUT/radio/O705RX25N.LDR" --ref25m "$OUT/radio/O705RX25M.LDR"; step bt_$g $?
done

echo "== 17 wide IQ pass-through (src/wide.inc, docs/BANDWIDTH.md): words AB / AC route DFR_SCIF / DFR_WFM to DCX_LAN / DCX_FMT and DCR_PLAY to DFX_TXIF pin to pin (tools/widecheck.py)"
$PY "$HERE/tools/widecheck.py" --run "$OUT/sharc_run_iq" --image "$RX/dsp_rx_ic553.bin" --trx "$RX/dsp_trx_ic553.bin"; step wide $?

echo "== 18 (27A) the CPU audio paths (src/apath.inc, CONTRACT.md 7.2): 7E 0C microphone -> DCX_REC, 7E 0D DCR_PLAY -> speaker / phones / BT, the receiver muted (tools/apathcheck.py)"
for g in mic rec play exact budget recorder; do
    $PY "$HERE/tools/apathcheck.py" --group $g --run "$OUT/sharc_run_iq" --image "$RX/dsp_trx_ic553.bin" --rximage "$RX/dsp_rx_ic553.bin" \
        --convimage "$RX/dsp_trxconv_ic553.bin"; step apath_$g $?
done

echo "$SUM"
} 2>&1 | tee "$LOG"
grep -q '^CHECK .* FAIL' "$LOG" && exit 1
exit 0
