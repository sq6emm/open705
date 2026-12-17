#!/bin/sh
# Cross-compile the library for the target with the firmware's toolchain image (svc705-tools:1, arm-none-eabi-gcc
# 12.2, no C library) and report sizes.   tools/arm.sh [fw|vfp|all]
#   fw : exactly the flags of main/diag/Makefile (soft float, -Os, -fno-builtin): proves the sources build as firmware
#        objects.  Too slow to use (no FPU instructions).
#   vfp: what the library should be built with: the same, but -O2 -mfpu=neon-vfpv3 -mfloat-abi=softfp (softfp is
#        link-compatible with the firmware's soft-float objects; the firmware must enable the FPU first).
# Each variant: libdigi.a, a link check against a freestanding main that references every public entry point
# (-nostdlib, libgcc only: no undefined symbols allowed), size report in out/digi/arm_<variant>/size.txt.
D=$(cd "$(dirname "$0")/.." && pwd)
OUT=$(cd "$D/../../out/digi" && pwd)
V=${1:-all}
exec docker run --rm --name "o705-digi-arm${NAME:-}" --label owner=claude --user "$(id -u):$(id -g)" -e HOME=/tmp \
    -e DIGI_MODES="$DIGI_MODES" -v "$D:/w:ro" -v "$OUT:/o" -w /w svc705-tools:1 sh tools/arm_build.sh "$V"
