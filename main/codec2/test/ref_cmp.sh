#!/bin/sh
# Compare our variants with upstream on every reference case (docs/FREEDV.md "Reference comparison"). o705-c2ref:1 at /work.
#   main/codec2/test/ref_cmp.sh [variant ...]        (default: sys tlm, + arm when its outputs exist)
# Per case and variant one line: the output samples (pcmcmp), the per-frame log (sync, nin, SNR, bit errors, clock, foff of every
# freedv_rx call), the summary (frames, speech samples, BER / coded BER / PER), the received text.
# Verdict: sys (host build, system libm) must be IDENTICAL in everything (exit 1 otherwise). tlm (the target's libm on the host)
# and arm (the target build under Unicorn) are "SAME RESULT" when the summary and the text are identical (sync and BER exactly
# upstream's) - their speech / modem samples may differ by rounding of the maths library, reported as differ / maxdiff / snr.
cd /work/build/c2ref
C=cases
VARS="${*:-sys tlm}"
[ $# -eq 0 ] && [ -f $C/rx_700D_clean/arm.log ] && VARS="$VARS arm"
R=ref_report.txt
rc=0
: > $R
filt_frames() { grep '^frame:' "$1" 2>/dev/null; }
filt_sum() { grep -E '^(frames decoded|BER|Coded BER|Coded PER)' "$1" 2>/dev/null; }
while read t d m o; do
    for v in $VARS; do
        [ -f $C/$t/$v.out ] || { echo "$t $v MISSING" | tee -a $R; rc=1; continue; }
        s=$(./pcmcmp $C/$t/up.out $C/$t/$v.out | sed 's/^samples [0-9]* [0-9]* //')
        same_pcm=0; ./pcmcmp $C/$t/up.out $C/$t/$v.out >/dev/null && same_pcm=1
        if [ $d = tx ]; then
            line="$t $v modem: $s"
            ok=$same_pcm; res=$([ $ok = 1 ] && echo IDENTICAL || echo DIFFER)
        else
            nf=$(filt_frames $C/$t/up.log | wc -l)
            fd=$(filt_frames $C/$t/up.log > /tmp/a.$$; filt_frames $C/$t/$v.log > /tmp/b.$$; diff /tmp/a.$$ /tmp/b.$$ | grep -c '^<' || true)
            filt_sum $C/$t/up.log > /tmp/a.$$; filt_sum $C/$t/$v.log > /tmp/b.$$
            sm=$(cmp -s /tmp/a.$$ /tmp/b.$$ && echo same || echo DIFF)
            tx=$(cmp -s $C/$t/up.txt $C/$t/$v.txt && echo same || echo DIFF)
            sum=$(grep -E '^(BER|Coded BER)' $C/$t/up.log | sed 's/  */ /g' | tr '\n' ' ')
            line="$t $v speech: $s | frame lines $nf, differing $fd | summary $sm | text $tx | upstream: $sum"
            if [ $same_pcm = 1 ] && [ $fd = 0 ] && [ $sm = same ] && [ $tx = same ]; then res=IDENTICAL
            elif [ $sm = same ] && [ $tx = same ]; then res="SAME RESULT"
            else res=DIFFER; fi
        fi
        echo "$res: $line" | tee -a $R
        if [ $v = sys ] && [ "$res" != IDENTICAL ]; then rc=1; fi
        if [ $v != sys ] && [ "$res" = DIFFER ] && [ $d = rx ]; then rc=1; fi
    done
done < $C/LIST
rm -f /tmp/a.$$ /tmp/b.$$
echo "TOTAL $(grep -c '^IDENTICAL' $R) identical, $(grep -c '^SAME RESULT' $R) same result, $(grep -c '^DIFFER' $R) differ, $(grep -c MISSING $R) missing (report $PWD/$R)"
exit $rc
