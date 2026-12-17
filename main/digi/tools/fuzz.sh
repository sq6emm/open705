#!/bin/sh
# Sanitizer fuzz run of test/fuzz_all.c (agent rob).  One command:
#     sh tools/fuzz.sh [seconds per process = 150] [processes (seeds) per target = 8] [first seed = 1] [targets = all]
# Builds /o/host_rob_asan/fuzz_all with ASan + UBSan + float-cast-overflow in gcc:13, runs every target with
# <processes> different seeds, 8 processes at a time, and writes
#     out/digi/fuzz.txt            table: target, iterations, CPU seconds, checks, findings, sanitizer aborts
#     out/digi/fuzz_logs/<target>_<seed>.log / .status   (status: the iteration that was running when a process died)
# 150 s x 8 seeds = 20 CPU-minutes per target; 15 targets take about 40 minutes of wall time.
# Reproduce one iteration:  NAME=rob tools/host.sh /o/host_rob_asan/fuzz_all <target> <seed> 0 <iter> 1
if [ -z "$FUZZ_INNER" ]; then
    D=$(cd "$(dirname "$0")/.." && pwd)
    OUT=$(cd "$D/../../out/digi" && pwd)
    exec docker run --rm --network none --name "o705-digi-rob-fuzz${NAME:-}" --label owner=claude --user "$(id -u):$(id -g)" \
        -e FUZZ_INNER=1 -v "$D:/w:ro" -v "$OUT:/o" -w /w gcc:13 sh tools/fuzz.sh "$@"
fi
SECS=${1:-150}; NP=${2:-8}; S0=${3:-1}; TG=${4:-all}
O=/o/host_rob_asan; L=/o/fuzz_logs
EXTRA="-fsanitize=address,undefined,float-cast-overflow -fno-omit-frame-pointer -fno-sanitize-recover=undefined,float-cast-overflow"
make -s -j8 O=$O EXTRA="$EXTRA" $O/fuzz_all 2>&1 | grep -E "error|undefined reference" && { echo "build failed"; exit 1; }
[ -x $O/fuzz_all ] || { echo "no $O/fuzz_all"; exit 1; }
mkdir -p $L
[ "$TG" = all ] && { rm -f $L/*; TG=$($O/fuzz_all list); }
export ASAN_OPTIONS=detect_leaks=0:handle_abort=1 UBSAN_OPTIONS=print_stacktrace=1
START=$(date -u +%Y-%m-%dT%H:%M:%SZ)
# one process per (target, seed); when a sanitizer report ends it, it is started again behind the iteration that
# died, until its time is used up, so that one known defect does not hide the rest
cat > /tmp/fz_one.sh <<EOF
t=\$1; s=\$2; secs=$SECS; first=0; t0=\$(date +%s); log=$L/\${t}_\$s.log; st=$L/\${t}_\$s.status
: > \$log
while :; do
    left=\$((secs - (\$(date +%s) - t0)))
    [ \$left -le 0 ] && break
    FUZZ_STATUS=\$st $O/fuzz_all \$t \$s \$left \$first >> \$log 2>&1
    rc=\$?
    echo "EXIT \$rc" >> \$log
    [ \$rc -eq 0 ] && break
    [ \$rc -eq 10 ] && break          # finished, with findings of the harness
    it=\$(awk '{ print \$5 }' \$st)
    echo "ABORTED \$t seed \$s iter \$it after \$((it - first)) iterations" >> \$log
    first=\$((it + 1))
done
echo "CPU \$t \$(( \$(date +%s) - t0 ))" >> \$log
EOF
for t in $TG; do s=$S0; while [ $s -lt $((S0 + NP)) ]; do echo "$t $s"; s=$((s + 1)); done; done | xargs -P 8 -L 1 sh /tmp/fz_one.sh
END=$(date -u +%Y-%m-%dT%H:%M:%SZ)
{
    echo "# fuzz.txt - produced by main/digi/tools/fuzz.sh $SECS $NP $S0 (test/fuzz_all.c), $START .. $END UTC"
    echo "# gcc:13 ($(gcc -dumpfullversion)), $EXTRA"
    echo "# per target: $NP processes (seeds $S0..$((S0 + NP - 1))) x $SECS s wall each (cpu_s = their sum); 'aborts' = iterations ended by a"
    echo "# sanitizer report or a crash (the process is restarted behind that iteration); checks / findings: FZ() checks of the harness"
    echo "# sources at the time of the run (UTC mtime):"
    ls -l --time-style='+%Y-%m-%d %H:%M:%S' src/core/*.c src/modes/*.c src/owner/ft8dec.c src/owner/wsprdec.c src/owner/jt4dec.c src/owner/pi4dec.c test/fuzz_all.c | awk '{ printf "#   %s %s  %s\n", $6, $7, $8 }'
    echo
    printf "%-7s %10s %10s %14s %9s %7s %11s\n" target iterations cpu_s checks findings aborts max_iter_s
    for t in $($O/fuzz_all list); do
        ls $L/${t}_*.log >/dev/null 2>&1 || continue
        cat $L/${t}_*.log | awk -v t=$t '
            /^FUZZ /    { it += $6; ck += $10; fi += $12; if ($14 > mx) mx = $14 }
            /^ABORTED / { ab++; it += $8 }
            /^CPU /     { cpu += $3 }
            END { printf "%-7s %10.0f %10.0f %14.0f %9d %7d %11.2f\n", t, it, cpu, ck, fi, ab, mx }'
    done
    echo
    echo "## findings (first of each kind per target)"
    cat $L/*.log | grep "^FINDING" | sed 's/ iter [0-9]*:/ iter N:/; s/seed [0-9]*/seed S/' | sed 's/[0-9][0-9.e+-]*/#/g' | sort | uniq -c | sort -rn | head -60
    echo
    echo "## sanitizer reports by site (count, site, kind)"
    cat $L/*.log | grep "runtime error\|ERROR: AddressSanitizer\|SUMMARY: AddressSanitizer" | sed 's/0x[0-9a-f]*/ADDR/g; s/==[0-9]*==//; s/runtime error: [-0-9.e+naninf]* is outside the range/runtime error: <value> is outside the range/; s/left shift of negative value -[0-9]*/left shift of negative value/' |
        sort | uniq -c | sort -rn | cut -c1-240 | head -80
    echo
    echo "## one reproduction per site (target seed iteration; run: fuzz_all <target> <seed> 0 <iter> 1)"
    for f in $L/*.log; do
        awk -v f="$(basename $f .log)" '/runtime error|ERROR: AddressSanitizer/ { site = $1; if (site ~ /^==/) site = $0 } /^ABORTED / { if (site != "") print site "  ->  " $2 " " $4 " " $6; site = "" }' $f
    done | sed 's/0x[0-9a-f]*/ADDR/g; s/==[0-9]*==//' | sort -u -k1,1 | cut -c1-200 | head -60
} > /o/fuzz.txt
cat /o/fuzz.txt
