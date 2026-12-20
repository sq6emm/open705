#!/bin/sh
# Instruction counts of the DVB-S receiver on the emulated Cortex-A9 (Unicorn in svc705-tools:1): generates a capture
# on the host build (gcc:13), decodes it there, runs the target image over the same capture and compares the packets.
#   tools/icount.sh <fs> <symrate> <rate 0..4> <8|16> <Es/N0 dB> <packets> <warm-up pairs>
# Needs tools/host.sh (gen_capture) and tools/arm.sh first.  Output: one report on stdout; files in out/datv/.
D=$(cd "$(dirname "$0")/.." && pwd)
OUT=$(cd "$D/../../out/datv" && pwd)
FS=$1; RS=$2; RATE=$3; BITS=$4; ESN0=$5; PK=$6; WARM=$7
CAP=cap_${RS}_${FS}_r${RATE}_s${BITS}.raw
mkdir -p "$OUT/cap"
G=$(docker run --rm --network none --name "o705-bw-datv-gen${NAME:-$$}" --label owner=claude --user "$(id -u):$(id -g)" \
    -v "$D:/w:ro" -v "$OUT:/o" -w /w gcc:13 /o/host/gen_capture /o/cap/$CAP $FS $RS $RATE $BITS $ESN0 $PK) || exit 1
echo "host: $G"
H=$(echo "$G" | sed -n 's/.*hash=\([0-9a-f]*\).*/\1/p')
exec docker run --rm --network none --name "o705-bw-datv-icount${NAME:-$$}" --label owner=claude --user "$(id -u):$(id -g)" -e HOME=/tmp -e ICOUNT_PCS="$PCS" \
    -v "$D:/w:ro" -v "$OUT:/o" -w /w svc705-tools:1 python3 -I tools/icount.py /o/arm/datv_check.bin /o/arm/datv_check.sym /o/cap/$CAP $BITS $FS $RS $RATE $WARM $H
