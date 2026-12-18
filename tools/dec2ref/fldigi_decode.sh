#!/bin/bash
# fldigi_decode - decode a WAV file with fldigi (reference decoder for open705).
#
# Usage: fldigi_decode [-c CARRIER_HZ] [-t TAIL_S] [-a] MODEM FILE.wav [SECONDS]
#   MODEM    fldigi modem name: OLIVIA-8-250, CONTESTIA-16-500 (mapped to fldigi's
#            OLIVIA-8/250, Cont-16/500), MFSK16, MFSK32, BPSK31, THOR16, RTTY, ...
#   FILE.wav any WAV/rate sox and PulseAudio read (8000, 12000, 48000 Hz ... mono or
#            stereo); it is played in real time into the null sink fldigi listens on
#   SECONDS  play at most this many seconds of the file (default: all of it)
#   -c HZ    audio centre frequency (default 1500)
#   -t S     seconds to keep listening after the file ends, for decoder latency
#            (default 4; Olivia/Contestia: 4 FEC blocks + 2 = 4*64*tones/bw + 2,
#            e.g. 10 s for OLIVIA-8-250 - a shorter tail loses the last chars)
#   -a       leave AFC on (default off; squelch always off)
# Prints the received text on stdout (nothing else); diagnostics go to stderr.
# DEC2REF_DEBUG=1 keeps the temp dir and shows fldigi/pulse logs.
#
# Examples (host, a directory with WAVs mounted at /work):
#   docker run --rm --user $(id -u):$(id -g) --label owner=claude -v $PWD:/work \
#     o705-dec2ref:1 fldigi_decode OLIVIA-8-250 oli.wav
#   docker run --rm ... o705-dec2ref:1 fldigi_decode -c 1000 MFSK32 m32.wav 30
#   docker run --rm ... o705-dec2ref:1 fldigi_decode CONTESTIA-16-500 c.wav
set -u
. /opt/dec2ref/fldigi_common.sh

CARRIER=1500 TAIL= AFC=0
while getopts "c:t:a" o; do
    case $o in c) CARRIER=$OPTARG;; t) TAIL=$OPTARG;; a) AFC=1;; *) exit 2;; esac
done
shift $((OPTIND - 1))
[ $# -ge 2 ] || { sed -n '2,22p' "$0" | sed 's/^# \{0,1\}//' >&2; exit 2; }
MODEM=$1 WAV=$2 SECS=${3:-}
if [ -z "$TAIL" ]; then
    TAIL=4
    if [[ $(d2r_modem_name "$MODEM") =~ ^(OLIVIA|Cont)-([0-9]+)/([0-9]+)(K?)$ ]]; then
        bw=${BASH_REMATCH[3]}; [ -n "${BASH_REMATCH[4]}" ] && bw=$((bw * 1000))
        TAIL=$(( 4 * 64 * BASH_REMATCH[2] / bw + 2 ))
    fi
fi
[ -r "$WAV" ] || d2r_die "cannot read $WAV"

d2r_start_pulse
d2r_start_fldigi
d2r_set_modem "$MODEM" "$CARRIER"
[ "$AFC" = 1 ] && rpc main.set_afc b:1 >/dev/null
sleep 0.5
rpc text.clear_rx >/dev/null

# sox converts any input (rate, channels, format) to what paplay streams raw
TRIM=(); [ -n "$SECS" ] && TRIM=(trim 0 "$SECS")
sox -q "$WAV" -t raw -r 48000 -c 1 -e signed -b 16 - "${TRIM[@]}" \
    | paplay -d rx --raw --rate=48000 --channels=1 --format=s16le \
    || d2r_die "playback failed"
sleep "$TAIL"

n=$(rpc text.get_rx_length)
[ "${n:-0}" -gt 0 ] && rpc text.get_rx i:0 "i:$n"
echo
