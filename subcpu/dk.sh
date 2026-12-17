#!/bin/sh
# Run a command in the tools container for the sub-CPU firmware. Usage: subcpu/dk.sh <task> <command...>
# Mounts the open705 tree (rw, work directory = subcpu/). The build needs nothing else. Some TESTS also compare against
# reference data that is not part of this repository; each is mounted only when given (tests that need it are skipped):
#   /in/705E140.dat   the official ICOM firmware file           <- ../inputs/705E140.dat (if present)
#   /in/sub_stock.bin a dump of the stock sub-CPU flash          <- $SUB_STOCK_BIN
#   /in/dec           the decoded official firmware (aux1 ...)   <- $SUB_DEC_DIR
T="$1"; shift
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
MNT=""
[ -n "$SUB_STOCK_BIN" ] && [ -e "$SUB_STOCK_BIN" ] && MNT="$MNT -v $SUB_STOCK_BIN:/in/sub_stock.bin:ro"
[ -n "$SUB_DEC_DIR" ] && [ -e "$SUB_DEC_DIR" ] && MNT="$MNT -v $SUB_DEC_DIR:/in/dec:ro"
[ -e "$ROOT/inputs/705E140.dat" ] && MNT="$MNT -v $ROOT/inputs/705E140.dat:/in/705E140.dat:ro"
exec docker run --rm --network none --name "${DK_PREFIX:-open705sub}-$T" --label owner=claude \
  --user "$(id -u):$(id -g)" -e HOME=/tmp -e PYTHONDONTWRITEBYTECODE=1 \
  -v "$ROOT:/work" $MNT \
  -w /work/subcpu "${DK_IMAGE:-svc705-tools:1}" "$@"
