#!/bin/sh
# Cross-check of the open705 keyboard-mode decoders against fldigi (tools/dec2ref, image o705-dec2ref:1), both directions:
#   1. our generators (main/firmware/dg/test/gen.c) -> WAV -> fldigi decodes
#   2. fldigi transmits -> WAV -> our decoders (test_dec decwav)
# Run from the repository root (host shell; everything in containers):  tools/dec2ref/xcheck_text.sh [outdir]
# Results: <outdir>/xcheck.txt (one block per case). Real time: about 10 minutes, cases in parallel.
set -u
O=${1:-out/dec2}
mkdir -p "$O/wav" "$O/ref"
R="docker run --rm --user $(id -u):$(id -g) --label owner=claude -v $PWD:/work -w /work"
DK_PREFIX=o705-dec2 DK_IMAGE=gcc:13 scripts/dk.sh xc-gen sh main/firmware/dg/test/run.sh wav "$O/wav" olivia mfsk >/dev/null
TXT="CQ CQ DE SQ6EMM SQ6EMM JO81LC PSE K   "
dec() {   # name modem carrier file
    $R --name "o705-dec2-xd-$1" o705-dec2ref:1 fldigi_decode -c "$3" "$2" "$4" > "$O/ref/$1.fldigi.txt" 2>/dev/null
}
enc() {   # name modem carrier
    $R --name "o705-dec2-xe-$1" o705-dec2ref:1 fldigi_encode "$2" "$TXT" "$O/ref/$1.wav" "$3" >/dev/null 2>&1
}
dec oli8 OLIVIA-8-250 1537 "$O/wav/olivia_8-250_clean.wav" &
dec oli8n OLIVIA-8-250 1510 "$O/wav/olivia_8-250_snr-9.wav" &
dec oli32 OLIVIA-32-1000 1537 "$O/wav/olivia_32-1000_clean.wav" &
dec con16 CONTESTIA-16-500 1455 "$O/wav/contestia_16-500_clean.wav" &
dec m16 MFSK16 1500 "$O/wav/mfsk16_clean.wav" &
dec m16n MFSK16 1517 "$O/wav/mfsk16_snr-8.wav" &
dec m32 MFSK32 1500 "$O/wav/mfsk32_clean.wav" &
enc e_oli8 OLIVIA-8-250 1500 &
enc e_oli16k OLIVIA-16-1000 1600 &
enc e_con8 CONTESTIA-8-250 1450 &
enc e_con32k CONTESTIA-32-1000 1500 &
enc e_m16 MFSK16 1530 &
enc e_m32 MFSK32 1480 &
wait
DK_PREFIX=o705-dec2 DK_IMAGE=gcc:13 scripts/dk.sh xc-dec sh -c "
  sh main/firmware/dg/test/run.sh decwav olivia 0 $O/ref/e_oli8.wav;
  sh main/firmware/dg/test/run.sh decwav olivia 4 $O/ref/e_oli16k.wav;
  sh main/firmware/dg/test/run.sh decwav olivia 16 $O/ref/e_con8.wav;
  sh main/firmware/dg/test/run.sh decwav olivia 18 $O/ref/e_con32k.wav;
  sh main/firmware/dg/test/run.sh decwav mfsk 0 $O/ref/e_m16.wav;
  sh main/firmware/dg/test/run.sh decwav mfsk 1 $O/ref/e_m32.wav" > "$O/ref/ours.txt" 2>&1
{ for f in "$O"/ref/*.fldigi.txt; do echo "== fldigi decodes our $(basename "$f" .fldigi.txt):"; tr '\r' '\n' < "$f" | tr -s '\n' | head -8; done
  echo "== our decoders on fldigi's transmissions (sent: '$TXT'):"; cat "$O/ref/ours.txt"; } > "$O/xcheck.txt"
cat "$O/xcheck.txt"
