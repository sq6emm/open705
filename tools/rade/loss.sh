#!/bin/sh
# open705 - RADE loss test of the float (upstream default) and the int8 (Opus-quantised layers) weight variants (docs/FREEDV_RADE.md
# section "Memory"). Docker only. Upstream's own procedure (rade_c README "Verifying RADE Integration"): wav/all.wav -> lpcnet_demo
# -features -> rade_tx_iq [--v2] -> (channel) -> rade_rx_iq [--v2] -> radae loss.py --clip_start 100 --clip_end 300.
#   tools/rade/loss.sh                     V1 and V2, float and int8, clean and AWGN at +3 / 0 / -2 dB SNR3k
# Needs in $RADE_DIR (default /data/claude/rade-open705): build-host/ (upstream rade_c, cmake Release), build-host-int8/ (the same
# sources with the data files' "#undef DISABLE_DEBUG_FLOAT" removed = only the int8 copies of the quantised layers), radae/ (at
# rade_c's RADAE_REF), image o705-radeloss:1 (open705-cwnn-torch:1 + matplotlib). Results: $RADE_DIR/loss/loss.txt
set -e
cd "$(dirname "$0")/../.."
R="${RADE_DIR:-/data/claude/rade-open705}"
mkdir -p "$R/loss"
C="docker run --rm --label owner=claude --user $(id -u):$(id -g) -e HOME=/tmp -v $R:/r -v $PWD/tools/rade:/t:ro -w /r/loss"
$C --name open705-rade-loss-feat o705-c2ref:1 sh -c '../build-host/src/lpcnet_demo -features ../rade_c/wav/all.wav.s16 feat_in.f32 2>/dev/null || {
  tail -c +45 ../rade_c/wav/all.wav > all.s16 && ../build-host/src/lpcnet_demo -features all.s16 feat_in.f32; }'
for v in 1 2; do
  o=""; [ $v = 2 ] && o=--v2
  $C --name open705-rade-loss-tx o705-c2ref:1 sh -c "LD_LIBRARY_PATH=../build-host/src ../build-host/src/rade_tx_iq $o < feat_in.f32 > tx$v.iq 2>/dev/null"
  $C --name open705-rade-loss-tx8 o705-c2ref:1 sh -c "LD_LIBRARY_PATH=../build-host-int8/src ../build-host-int8/src/rade_tx_iq $o < feat_in.f32 > tx$v.int8.iq 2>/dev/null"
  for snr in clean 0; do
    if [ $snr = clean ]; then cp "$R/loss/tx$v.int8.iq" "$R/loss/ch$v.$snr.t8.iq"
    else $C --name open705-rade-loss-ch o705-radeloss:1 python3 -I /t/awgn.py tx$v.int8.iq ch$v.$snr.t8.iq $snr 7 >/dev/null; fi
    $C --name open705-rade-loss-rx o705-c2ref:1 sh -c "LD_LIBRARY_PATH=../build-host-int8/src ../build-host-int8/src/rade_rx_iq $o -v 0 < ch$v.$snr.t8.iq > rx$v.$snr.t8.f32 2>/dev/null"
    l=$($C --name open705-rade-loss-py -e PYTHONPATH=/r/radae o705-radeloss:1 python3 /r/radae/loss.py feat_in.f32 rx$v.$snr.t8.f32 --clip_start 100 --clip_end 300 2>&1 | tail -n 1)
    echo "V$v int8 TX + int8 RX SNR3k $snr: $l" | tee -a "$R/loss/loss.txt.new"
  done
  for snr in clean 3 0 -2; do
    if [ $snr = clean ]; then cp "$R/loss/tx$v.iq" "$R/loss/ch$v.$snr.iq"
    else $C --name open705-rade-loss-ch o705-radeloss:1 python3 -I /t/awgn.py tx$v.iq ch$v.$snr.iq $snr 7 >/dev/null; fi
    for w in float int8; do
      b=build-host; [ $w = int8 ] && b=build-host-int8
      $C --name open705-rade-loss-rx o705-c2ref:1 sh -c "LD_LIBRARY_PATH=../$b/src ../$b/src/rade_rx_iq $o -v 0 < ch$v.$snr.iq > rx$v.$snr.$w.f32 2>/dev/null"
      l=$($C --name open705-rade-loss-py -e PYTHONPATH=/r/radae o705-radeloss:1 python3 /r/radae/loss.py feat_in.f32 rx$v.$snr.$w.f32 --clip_start 100 --clip_end 300 2>&1 | tail -n 1)
      echo "V$v $w SNR3k $snr: $l" | tee -a "$R/loss/loss.txt.new"
    done
  done
done
mv "$R/loss/loss.txt.new" "$R/loss/loss.txt"
