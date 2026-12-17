#!/bin/sh
# smview.sh - look at the IC-705 service manual schematic (read-only), in Docker (image q705-tools-poppler:1).
#   smview.sh words <page>                     word list with positions (points; page is A3 1190 x 842 pt)
#   smview.sh crop  <page> <x> <y> <w> <h> [dpi]   PNG crop of a region given in points (default 330 dpi) -> prints the file path
# Schematic pages (PDF page numbers): 76 block diagram, 77-79 front/connect, 80 MAIN 1/8 power, 81-82 IF-DSP, 83 FPGA, 84 DV-DSP,
# 85 main CPU, 86 sub-CPU / connect, 87 USB / Bluetooth, 90 PLL (LMX2571), 93 PA, 95 filters. Verify, do not trust this list blindly.
SM=${SM:?set SM to your copy of the IC-705 service manual PDF}
OUT=${SMOUT:-$(cd "$(dirname "$0")/.." && pwd)/out/sm}
mkdir -p "$OUT"
run() { docker run --rm --label owner=claude --network none --user "$(id -u):$(id -g)" -v "$(dirname "$SM")":/m:ro -v "$OUT":/o q705-tools-poppler:1 "$@"; }
case "$1" in
words) run sh -c "pdftotext -f $2 -l $2 -bbox /m/$(basename "$SM") /o/p$2.html && awk '
  /<word / { x = \$0; sub(/.*xMin=\"/, \"\", x); sub(/\".*/, \"\", x)
             y = \$0; sub(/.*yMin=\"/, \"\", y); sub(/\".*/, \"\", y)
             s = \$0; sub(/^[^>]*>/, \"\", s); sub(/<.*/, \"\", s)
             printf \"%7.1f %7.1f %s\\n\", x, y, s }' /o/p$2.html" ;;
crop) d=${7:-330}; n="p$2_$3_$4_$5_$6_$d"
  run sh -c "pdftoppm -f $2 -l $2 -r $d -x $(( $3 * d / 72 )) -y $(( $4 * d / 72 )) -W $(( $5 * d / 72 )) -H $(( $6 * d / 72 )) -png /m/$(basename "$SM") /o/$n" && ls "$OUT"/$n*.png ;;
*) sed -n 2,6p "$0" ;;
esac
