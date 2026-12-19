#!/bin/sh
# The FreeDV reference comparison, all of it (docs/FREEDV.md "Reference comparison"). Docker only; nothing runs on the host.
#   main/codec2/tools/ref.sh            build upstream codec2 1.3.0 + our port (host, o705-c2ref:1), make the 29 cases, run them on
#                                       the host variants and on the emulated A9 (svc705-tools:1, Unicorn), compare everything
#   ARM=0 main/codec2/tools/ref.sh      host variants only (a minute instead of ten)
# Exit 0 = every case passes (sys and arm IDENTICAL to upstream bit for bit: modem samples, speech samples, every freedv_rx call's
# sync / SNR / bit errors / clock / foff line, BER / coded BER / PER, the received text; tlm likewise). Report:
# build/c2ref/ref_report.txt, CPU / memory of the target: build/c2ref/arm_perf.txt.
set -e
cd "$(dirname "$0")/../../.."
P="${DK_PREFIX:-o705-c2}"
docker image inspect o705-c2ref:1 >/dev/null 2>&1 || docker build -q -t o705-c2ref:1 --label owner=claude tools/codec2ref >/dev/null
C2="docker run --rm --name $P-ref --label owner=claude --user $(id -u):$(id -g) -e HOME=/tmp -v $PWD:/work -w /work o705-c2ref:1"
$C2 sh main/codec2/test/ref_build.sh
$C2 sh main/codec2/test/ref_cases.sh
V="sys tlm"
if [ "${ARM:-1}" != 0 ]; then
    DK_PREFIX=$P scripts/dk.sh arm-build make -s -C main/codec2/test/arm -j8
    rm -f build/c2ref/cases/*/arm.*
    DK_PREFIX=$P scripts/dk.sh arm-run python3 -u main/codec2/test/arm/arm_run.py
    V="$V arm"
fi
$C2 sh main/codec2/test/ref_cmp.sh $V
