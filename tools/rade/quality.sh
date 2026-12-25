#!/bin/sh
# open705 - RADE V2 speech quality: our receiver (the target's own code on the emulated A9: int8 decoder + the mini-FARGAN of ezDV
# PR #62) against rade_c's reference receiver, over simulated HF channels (docs/FREEDV_RADE.md phase 2, section 11.4). Docker only.
#   tools/rade/quality.sh            all conditions; results in $RADE_DIR/q/quality.txt
# Needs in $RADE_DIR (default /data/claude/rade-open705): build-host/ (rade_c 9d7a950 host build, float weights = the reference
# receiver; its lpcnet_demo = Opus's full FARGAN), loss/all.s16 + loss/feat_in.f32 (tools/rade/loss.sh: wav/all.wav, the speech of
# upstream's verification procedure, 49.8 s at 16 kHz), build-arm/v2_8m and v2_8 (tools/rade/arm.sh build8m / the int8 build with
# the full FARGAN), radae/ (loss.py), images o705-c2ref:1, o705-radeloss:1, o705-radeq:1 (+ pesq, pystoi).
# Chain: all.s16 -> LPCNet features (feat_in) -> rade_tx_iq --v2 (float = what a FreeDV station sends) -> tools/rade/channel.py ->
#   A  rade_rx_iq --v2 (float decoder) -> lpcnet_demo -fargan-synthesis (full FARGAN)      = the reference decoder (host)
#   B  A9 harness v2_8m: rade_rx_v2 int8 decoder -> mini-FARGAN (NEON)                    = ours
#   C  A9 harness v2_8 : rade_rx_v2 int8 decoder -> full FARGAN (NEON)                    = ours with Opus's FARGAN (the vocoder's share)
# Scores (tools/rade/qscore.py): PESQ-WB, STOI, ESTOI of A / B / C against the original speech, and of B against A; radae's
# feature loss (loss.py --clip_start 100 --clip_end 300) of A and B.
set -e
cd "$(dirname "$0")/../.."
R="${RADE_DIR:-/data/claude/rade-open705}"
Q="$R/q"; mkdir -p "$Q"
DK="docker run --rm --label owner=claude --user $(id -u):$(id -g) -e HOME=/tmp -v $R:/r -v $PWD/tools/rade:/t:ro -w /r/q"
HOST="$DK o705-c2ref:1 sh -c"
CONDS="${CONDS:-awgn:clean awgn:6 awgn:3 awgn:0 awgn:-2 mpg:6 mpp:10 mpp:6 mpp:3 mpd:10}"
if [ -z "$SCORE_ONLY" ]; then                         # (SCORE_ONLY=1: only the scores, on the files of an earlier run)
$HOST "LD_LIBRARY_PATH=../build-host/src ../build-host/src/rade_tx_iq --v2 < ../loss/feat_in.f32 > tx2.iq 2>/dev/null"
cp "$R/loss/all.s16" "$Q/orig.s16"
# the vocoder alone, on the clean features
$HOST "../build-host/src/lpcnet_demo -fargan-synthesis ../loss/feat_in.f32 voc_A.s16 2>/dev/null"
tools/rade/arm.sh decode v2_8m q/../loss/feat_in.f32 q/voc_B.s16 q/voc_B.f32 >/dev/null
tools/rade/arm.sh decode v2_8 q/../loss/feat_in.f32 q/voc_C.s16 q/voc_C.f32 >/dev/null
fi
one() {   # one channel condition: kind:snr
  k=${1%%:*}; s=${1#*:}; c="$k$s"
  $DK --name open705-rq-ch-$c o705-radeloss:1 python3 -I /t/channel.py tx2.iq ch_$c.iq $s $k 7 >/dev/null
  $HOST "LD_LIBRARY_PATH=../build-host/src ../build-host/src/rade_rx_iq --v2 -v 0 < ch_$c.iq > featA_$c.f32 2>/dev/null; \
         ../build-host/src/lpcnet_demo -fargan-synthesis featA_$c.f32 A_$c.s16 2>/dev/null"
  tools/rade/arm.sh decode v2_8m q/ch_$c.iq q/B_$c.s16 q/featB_$c.f32 > "$Q/log_B_$c.txt"
  tools/rade/arm.sh decode v2_8 q/ch_$c.iq q/C_$c.s16 q/featC_$c.f32 > "$Q/log_C_$c.txt"
}
if [ -z "$SCORE_ONLY" ]; then for c in $CONDS; do one $c & done; wait; fi
S="$DK o705-radeq:1 python3 -I /t/qscore.py"
L="$DK -e PYTHONPATH=/r/radae o705-radeloss:1 python3 /r/radae/loss.py"
{
  echo "vocoder alone (clean features): A full FARGAN host | B mini-FARGAN A9 | C full FARGAN A9"
  for d in A B C; do echo "  voc $d $($S orig.s16 voc_$d.s16 1 1)"; done
  for c in $CONDS; do
    k=${c%%:*}; s=${c#*:}; n="$k$s"
    echo "$k SNR3k $s:"
    for d in A B C; do echo "  $d vs speech $($S orig.s16 ${d}_$n.s16)"; done
    echo "  B vs A      $($S A_$n.s16 B_$n.s16)"
    echo "  loss A $($L ../loss/feat_in.f32 featA_$n.f32 --clip_start 100 --clip_end 300 2>&1 | tail -n 1)   loss B $($L ../loss/feat_in.f32 featB_$n.f32 --clip_start 100 --clip_end 300 2>&1 | tail -n 1)"
    echo "  $(tail -n 1 "$Q/log_B_$n.txt" 2>/dev/null)"
  done
} | tee "$Q/quality.txt"
