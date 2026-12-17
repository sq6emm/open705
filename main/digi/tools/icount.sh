#!/bin/sh
# Instruction counts on the emulated A9 (Unicorn in svc705-tools:1).  Needs tools/arm.sh vfp and the captures
# written by gen_capture (tools/host.sh).   tools/icount.sh <job> <capture name in out/digi/cap | -> [frames] [submode]
D=$(cd "$(dirname "$0")/.." && pwd)
OUT=$(cd "$D/../../out/digi" && pwd)
V=${VARIANT:-vfp}
J=$1; C=$2; shift 2
[ "$C" = - ] || C=/o/cap/$C
exec docker run --rm --name "o705-digi-icount${NAME:-}" --label owner=claude --user "$(id -u):$(id -g)" -e HOME=/tmp \
    -v "$D:/w:ro" -v "$OUT:/o" -w /w svc705-tools:1 python3 tools/icount.py /o/arm_$V/digi_check.bin /o/arm_$V/digi_check.sym "$J" "$C" "$@"
