#!/bin/sh
# ARM cross build into a private output directory (pattern of arm.sh; svc705-tools:1, no network).
#   tools/perf_arm.sh <dir under out/digi> <fw|vfp> [extra cc flags ...]
# e.g. tools/perf_arm.sh arm_vfp_perf vfp              NEON kernels
#      tools/perf_arm.sh arm_vfp_perf_c vfp -DDIGI_NO_NEON   plain-C kernels
#      tools/perf_arm.sh arm_fw_perf fw                the firmware's soft-float flags (build check)
# Instruction counts of such a build: VARIANT=<dir without the arm_ prefix> tools/icount.sh <job> <capture>
D=$(cd "$(dirname "$0")/.." && pwd)
OUT=$(cd "$D/../../out/digi" && pwd)
exec docker run --rm --network none --name "o705-digi-perf-arm${NAME:-}" --label owner=claude --user "$(id -u):$(id -g)" -e HOME=/tmp \
    -v "$D:/w:ro" -v "$OUT:/o" -w /w svc705-tools:1 sh tools/perf_arm_build.sh "$@"
