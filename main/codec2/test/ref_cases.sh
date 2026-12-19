#!/bin/sh
# The FreeDV reference cases (docs/FREEDV.md "Reference comparison"): makes every case's input and upstream's answer with
# upstream codec2 1.3.0 (freedv_tx / freedv_rx / ch) and runs the host variants of our port on the same input.
# Runs in o705-c2ref:1 at /work after ref_build.sh.   main/codec2/test/ref_cases.sh [variant ...]   (default: sys tlm)
#   build/c2ref/cases/<case>/in.raw           the input (speech for tx_*, modem samples for rx_*)
#   build/c2ref/cases/<case>/up.{out,log,txt} upstream: output samples, stderr, received text
#   build/c2ref/cases/<case>/<variant>.*      the same from build/c2ref/host_<variant>/fdv_host (arm.* come from arm_run.py)
#   build/c2ref/cases/LIST                    name dir mode options (one case a line; arm_run.py reads it)
set -e
cd /work/build/c2ref
UP=up/src
RAW=dl/codec2-1.3.0/raw
SPEECH=$RAW/ve9qrp_10s.raw                   # 10 s of male speech, upstream's own test file (LGPL-2.1 with codec2)
C=cases; mkdir -p $C
VARS="${*:-sys tlm}"
# hard = the channel noise where the mode is near its limit (survey of 2026-12-18: 700D No -17 = -0.9 dB SNR3k, coded BER 0.4 %;
# 700E No -20 = +0.9 dB, coded BER 5.7 %; 1600 No -20 = -0.4 dB, BER 12 %); mid = 6 dB better; off = mid + 20 Hz frequency offset;
# noise = no signal at all (10 s of the hard noise alone: the demodulator searches for ever - its worst CPU case)
hard() { case $1 in 700D) echo -17;; 700E) echo -20;; 1600) echo -20;; esac; }
: > $C/LIST
add() { echo "$1 $2 $3 $4" >> $C/LIST; mkdir -p $C/$1; }
for m in 700D 700E 1600; do
    h=$(hard $m); mid=$((h - 6))
    # ---- TX: speech -> modem samples
    add tx_${m}_speech tx $m -;          cp $SPEECH $C/tx_${m}_speech/in.raw
    add tx_${m}_tf tx $m --testframes;   cp $SPEECH $C/tx_${m}_tf/in.raw
    if [ $m != 1600 ]; then add tx_${m}_clip tx $m "--clip 1"; cp $SPEECH $C/tx_${m}_clip/in.raw; fi
    for t in $(awk -v m=$m '$2 == "tx" && $3 == m { print $1 }' $C/LIST); do
        o=$(awk -v t=$t '$1 == t { $1 = $2 = $3 = ""; print }' $C/LIST | sed 's/^ *-$//')
        $UP/freedv_tx $m $C/$t/in.raw $C/$t/up.out $o 2>$C/$t/up.log
    done
    # ---- RX: modem samples (clean, through ch) -> speech, sync, BER, text
    add rx_${m}_clean rx $m -;              cp $C/tx_${m}_speech/up.out $C/rx_${m}_clean/in.raw
    add rx_${m}_hard rx $m -;               $UP/ch $C/tx_${m}_speech/up.out $C/rx_${m}_hard/in.raw --No $h 2>/dev/null
    add rx_${m}_tfclean rx $m --testframes; cp $C/tx_${m}_tf/up.out $C/rx_${m}_tfclean/in.raw
    add rx_${m}_tfmid rx $m --testframes;   $UP/ch $C/tx_${m}_tf/up.out $C/rx_${m}_tfmid/in.raw --No $mid 2>/dev/null
    add rx_${m}_tfhard rx $m --testframes;  $UP/ch $C/tx_${m}_tf/up.out $C/rx_${m}_tfhard/in.raw --No $h 2>/dev/null
    add rx_${m}_tfoff rx $m --testframes;   $UP/ch $C/tx_${m}_tf/up.out $C/rx_${m}_tfoff/in.raw --No $mid -f 20 2>/dev/null
    add rx_${m}_noise rx $m -;              head -c 160000 /dev/zero > $C/zero.raw; $UP/ch $C/zero.raw $C/rx_${m}_noise/in.raw --No $h 2>/dev/null
    for t in $(awk -v m=$m '$2 == "rx" && $3 == m { print $1 }' $C/LIST); do
        o=$(awk -v t=$t '$1 == t { $1 = $2 = $3 = ""; print }' $C/LIST | sed 's/^ *-$//')
        $UP/freedv_rx $m $C/$t/in.raw $C/$t/up.out $o -v --txtrx $C/$t/up.txt 2>$C/$t/up.log || true
    done
done
# ---- our host variants on the same inputs
while read t d m o; do
    [ "$o" = - ] && o=""
    for v in $VARS; do
        if [ $d = tx ]; then host_$v/fdv_host tx $m $C/$t/in.raw $C/$t/$v.out $o 2>$C/$t/$v.log
        else host_$v/fdv_host rx $m $C/$t/in.raw $C/$t/$v.out $o -v --txtrx $C/$t/$v.txt 2>$C/$t/$v.log; fi
    done
done < $C/LIST
echo "ref_cases: $(wc -l < $C/LIST) cases, variants: $VARS"
