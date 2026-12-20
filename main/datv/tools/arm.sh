#!/bin/sh
# Cross-compile main/datv for the target with the firmware's toolchain image (svc705-tools:1, arm-none-eabi-gcc, no C
# library), link check and size report -> out/datv/arm/.   tools/arm.sh        (EXTRA="-D..." for experiments)
D=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "$D/../../out/datv"
OUT=$(cd "$D/../../out/datv" && pwd)
exec docker run --rm --network none --name "o705-bw-datv-arm${NAME:-}" --label owner=claude --user "$(id -u):$(id -g)" -e HOME=/tmp \
    -e EXTRA="$EXTRA" -v "$D:/w:ro" -v "$OUT:/o" -w /w svc705-tools:1 sh tools/arm_build.sh
