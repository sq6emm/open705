#!/bin/sh
# open705 - APRS / D-PRS host tests and the reference decoder (scripts/test_all.sh suites fw-aprs-host, fw-aprs-ref). Docker only.
#   sh emu/fw/aprs_host/run.sh host   main/firmware/dg/aprs_*.c + dstar.c built for the host (gcc:13) and run: emu/fw/aprs_host/test_aprs_host.c
#   sh emu/fw/aprs_host/run.sh ref    the firmware modulator's beacon (out/aprs_host/aprs_tx.s16, written by `host`) and, when present, the
#                                     emulator's transmit wire (out/fw_test/aprs_emu_tx.s16, written by fw-aprs/tx_beacon) decoded by
#                                     multimon-ng (GPL-2+, the o705-decref image) - each must give the expected frame
cd "$(dirname "$0")/../../.." || exit 2
O="${APRS_OUT:-out/aprs_host}"; mkdir -p "$O"
P="${DK_PREFIX:-o705}"
case "${1:-host}" in
host)
    docker run --rm --name "$P-aprs-host-$$" --label owner=claude --user "$(id -u):$(id -g)" -v "$PWD:/w" -w /w gcc:13 sh -c \
      "gcc -O2 -Wall -Wextra -Imain/firmware/dg -o $O/test_aprs_host emu/fw/aprs_host/test_aprs_host.c main/firmware/dg/aprs_modem.c main/firmware/dg/aprs_parse.c main/firmware/dg/aprs_db.c main/firmware/dg/dstar.c -lm && $O/test_aprs_host $O" ;;
ref)
    docker image inspect o705-decref:1 >/dev/null 2>&1 || { echo "o705-decref:1 missing (multimon-ng + sox image)"; exit 2; }
    [ -f "$O/aprs_tx.s16" ] || { echo "$O/aprs_tx.s16 missing: run the host suite first"; exit 2; }
    rc=0
    docker run --rm --name "$P-aprs-ref-$$" --label owner=claude --user "$(id -u):$(id -g)" -v "$PWD:/w" -w /w o705-decref:1 sh -c \
      "sox -t raw -r 48000 -e signed -b 16 -c 1 $O/aprs_tx.s16 -t raw -r 22050 -e signed -b 16 -c 1 $O/r.raw && multimon-ng -q -t raw -a AFSK1200 $O/r.raw" > "$O/ref_host.txt" 2>&1
    if grep -q "fm SQ6EMM-9 to APZ705-0 via WIDE1-1,WIDE2-1" "$O/ref_host.txt" && grep -q "open705 reference" "$O/ref_host.txt"; then echo "ok ref_host (multimon-ng decodes the firmware modulator)"; else echo "FAIL ref_host: $(cat $O/ref_host.txt)"; rc=1; fi
    if [ -f out/fw_test/aprs_emu_tx.s16 ]; then
        docker run --rm --name "$P-aprs-ref2-$$" --label owner=claude --user "$(id -u):$(id -g)" -v "$PWD:/w" -w /w o705-decref:1 \
          multimon-ng -q -t raw -a AFSK1200 out/fw_test/aprs_emu_tx.s16 > "$O/ref_emu.txt" 2>&1
        if grep -q "fm SQ6EMM-9 to APZ705-0 via WIDE1-1,WIDE2-1" "$O/ref_emu.txt" && grep -q "=5106.12N/01702.28E>open705" "$O/ref_emu.txt"; then echo "ok ref_emu (multimon-ng decodes the emulator's DCR_PLAY wire)"; else echo "FAIL ref_emu: $(cat $O/ref_emu.txt)"; rc=1; fi
    else echo "note: out/fw_test/aprs_emu_tx.s16 missing (fw-aprs/tx_beacon not run): ref_emu skipped"; fi
    echo "TOTAL fw-aprs-ref: rc $rc"; exit $rc ;;
esac
