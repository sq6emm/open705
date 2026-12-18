#!/bin/bash
# fldigi_encode - generate a reference modem WAV with fldigi as the transmitter.
#
# Usage: fldigi_encode [-r RATE] [-p PRE_S] [-q POST_S] MODEM TEXT OUT.wav [CARRIER_HZ]
#   MODEM   fldigi modem name: OLIVIA-8-250, CONTESTIA-16-500 (mapped to fldigi's
#           OLIVIA-8/250, Cont-16/500), MFSK16, MFSK32, BPSK31, THOR16, ...
#           (full list: fldigi_rpc modem.get_names while fldigi runs)
#   TEXT    text to send (fldigi TX macros such as ^r are appended internally)
#   OUT.wav mono 16-bit WAV, RATE Hz (default 8000; any rate PulseAudio can do)
#   CARRIER_HZ  audio centre frequency (default 1500)
#   -p/-q   seconds of silence recorded before key-up / after un-key (default 1 / 1)
#
# fldigi runs headless (Xvfb) in a private PulseAudio; its TX audio goes into the
# null sink "tx" and parecord captures tx.monitor. The run is real time: the WAV
# is as long as the transmission (Olivia-8-250 is ~1.5 chars/s).
# Olivia/Contestia: end TEXT with a few spaces - the last FEC block before the
# ^r un-key was seen garbled (CONTESTIA-8-250 at 8 kHz) when the text ends hard.
#
# Examples (host, a directory with WAVs mounted at /work):
#   docker run --rm --user $(id -u):$(id -g) --label owner=claude -v $PWD:/work \
#     o705-dec2ref:1 fldigi_encode OLIVIA-8-250 "CQ DE N0CALL" oli.wav 1500
#   docker run --rm ... o705-dec2ref:1 fldigi_encode -r 48000 MFSK32 "TEST 123" mfsk32.wav
set -u
. /opt/dec2ref/fldigi_common.sh

RATE=8000 PRE=1 POST=1
while getopts "r:p:q:" o; do
    case $o in r) RATE=$OPTARG;; p) PRE=$OPTARG;; q) POST=$OPTARG;; *) exit 2;; esac
done
shift $((OPTIND - 1))
[ $# -ge 3 ] || { sed -n '2,20p' "$0" | sed 's/^# \{0,1\}//' >&2; exit 2; }
MODEM=$1 TEXT=$2 OUT=$3 CARRIER=${4:-1500}

d2r_start_pulse
d2r_start_fldigi
d2r_set_modem "$MODEM" "$CARRIER"
rpc text.clear_tx >/dev/null
sleep 0.5

parecord -d tx.monitor --rate="$RATE" --channels=1 --format=s16le --file-format=wav "$OUT" &
REC=$!
D2R_PIDS+=($REC)
sleep "$PRE"
rpc text.add_tx "$TEXT^r" >/dev/null
rpc main.tx >/dev/null
t0=$(date +%s)
# wait for key-up, then for fldigi to drop back to RX after the ^r macro
for _ in $(seq 100); do [ "$(rpc main.get_trx_state)" = TX ] && break; sleep 0.1; done
while [ "$(rpc main.get_trx_state)" = TX ]; do
    sleep 0.2
    [ $(( $(date +%s) - t0 )) -gt "${DEC2REF_MAX_TX:-900}" ] && { rpc main.abort >/dev/null; d2r_die "TX did not end"; }
done
sleep "$POST"
kill -INT "$REC"; wait "$REC" 2>/dev/null
d2r_log "TX took $(( $(date +%s) - t0 )) s"
soxi "$OUT" 2>/dev/null | grep -E "Sample Rate|Duration" >&2
