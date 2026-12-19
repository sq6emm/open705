#!/bin/sh
# Fixtures of the FreeDV suite fw-fdv (emu/fw/test_fw_fdv.py; docs/FREEDV.md), made with UPSTREAM codec2 1.3.0 (freedv_tx / freedv_rx
# built by main/codec2/test/ref_build.sh from the pinned tarball). Runs in o705-c2ref:1:
#   docker run --rm --label owner=claude --user $(id -u):$(id -g) -v "$PWD":/work -w /work o705-c2ref:1 sh emu/fw/fdvgen.sh
# emu/fw/fixtures/fdv/
#   speech.s16.gz        hts1a.raw of codec2 (3 s, 8 kS/s, LGPL-2.1 with codec2): the microphone of the TX tests
#   tx_<mode>.s16.gz     freedv_tx <mode> speech (700D / 700E: --clip 1, the TX BPF on - what the firmware sends; text "cq cq cq
#                        hello world\r", upstream's): the modem samples the firmware must hand to apath_tx_write, bit for bit;
#                        also the RX tests' signal
#   rx_<mode>.s16.gz     freedv_rx <mode> of tx_<mode>: the speech the firmware must hand to apath_rx_play (once in sync)
#   tf_<mode>.s16.gz     freedv_tx --testframes (same options): the BER tests' signal
#   fdv.json             per mode: samples, received text, upstream's sync frames and BER lines
set -e
cd /work
sh main/codec2/test/ref_build.sh >/dev/null
U=build/c2ref/up/src
R=build/c2ref/dl/codec2-1.3.0/raw/hts1a.raw
O=emu/fw/fixtures/fdv
T=build/c2ref/fdvgen; mkdir -p $O $T
gzip -9 -n -c $R > $O/speech.s16.gz
J="{"
for m in 700D 700E 1600; do
    c=1; [ $m = 1600 ] && c=0
    $U/freedv_tx $m $R $T/tx.raw --clip $c --txbpf 1 2>/dev/null
    $U/freedv_rx $m $T/tx.raw $T/rx.raw -v --txtrx $T/t.txt 2>$T/rx.log
    $U/freedv_tx $m $R $T/tf.raw --testframes --clip $c --txbpf 1 2>/dev/null
    $U/freedv_rx $m $T/tf.raw /dev/null --testframes 2>$T/tf.log || true
    gzip -9 -n -c $T/tx.raw > $O/tx_$m.s16.gz; gzip -9 -n -c $T/rx.raw > $O/rx_$m.s16.gz; gzip -9 -n -c $T/tf.raw > $O/tf_$m.s16.gz
    txt=$(tr -d '\r\n"\\' < $T/t.txt)
    sync=$(grep -c 'sync: 1' $T/rx.log || true)
    ber=$(grep '^BER' $T/tf.log | sed 's/  */ /g'); cber=$(grep '^Coded BER' $T/tf.log | sed 's/  */ /g' || true)
    [ "$J" = "{" ] || J="$J,"
    J="$J
  \"$m\": {\"clip\": $c, \"tx_samples\": $(($(wc -c < $T/tx.raw) / 2)), \"rx_samples\": $(($(wc -c < $T/rx.raw) / 2)), \"text\": \"$txt\", \"sync_frames\": $sync, \"frames\": $(grep -c '^frame:' $T/rx.log), \"ber\": \"$ber\", \"coded_ber\": \"$cber\"}"
done
printf '%s\n}\n' "$J" > $O/fdv.json
cat $O/fdv.json
ls -l $O
