#!/bin/sh
# Instruction counts of an image built by tools/perf_arm.sh (pattern of icount.sh).
#   tools/perf_icount.sh <dir under out/digi> <job> <capture name in out/digi/cap | -> [frames] [submode] [budget]
#   TOP=n   number of functions listed in top= (default 6; the profiling builds use 24)
D=$(cd "$(dirname "$0")/.." && pwd)
OUT=$(cd "$D/../../out/digi" && pwd)
V=$1; J=$2; C=$3; shift 3
[ "$C" = - ] || C=/o/cap/$C
exec docker run --rm --network none --name "o705-digi-perf-ic${NAME:-$$}" --label owner=claude --user "$(id -u):$(id -g)" -e HOME=/tmp \
    -e ICOUNT_TOP="${TOP:-6}" -v "$D:/w:ro" -v "$OUT:/o" -w /w svc705-tools:1 python3 tools/icount.py /o/$V/digi_check.bin /o/$V/digi_check.sym "$J" "$C" "$@"
