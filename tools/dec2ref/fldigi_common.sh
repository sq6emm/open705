#!/bin/bash
# open705 dec2ref: shared set-up for fldigi_decode.sh / fldigi_encode.sh (sourced, not run).
# Starts a private PulseAudio (two null sinks), Xvfb and a headless fldigi with
# XML-RPC on 127.0.0.1:${FLDIGI_PORT:-7362}. Everything lives in a temp HOME that
# is removed on exit. Set DEC2REF_DEBUG=1 to keep the temp dir and print logs.
#   sink "rx": WAV is played into it, fldigi records from rx.monitor
#   sink "tx": fldigi plays into it, parecord records tx.monitor

set -u
FLDIGI_PORT=${FLDIGI_PORT:-7362}
D2R_TMP=$(mktemp -d /tmp/dec2ref.XXXXXX)
export HOME=$D2R_TMP/home XDG_RUNTIME_DIR=$D2R_TMP/run
mkdir -p "$HOME/.fldigi" "$XDG_RUNTIME_DIR" && chmod 700 "$XDG_RUNTIME_DIR"
D2R_PIDS=()

d2r_log() { [ "${DEC2REF_DEBUG:-0}" = 1 ] && echo "[dec2ref] $*" >&2; return 0; }
d2r_die() { echo "error: $*" >&2; exit 1; }
rpc() { fldigi_rpc --port "$FLDIGI_PORT" "$@"; }

d2r_cleanup() {
    fldigi_rpc --port "$FLDIGI_PORT" fldigi.terminate i:0 >/dev/null 2>&1
    sleep 0.3
    for p in "${D2R_PIDS[@]}"; do kill "$p" 2>/dev/null; done
    pulseaudio --kill >/dev/null 2>&1
    if [ "${DEC2REF_DEBUG:-0}" = 1 ]; then
        echo "[dec2ref] kept $D2R_TMP" >&2
        tail -n 30 "$D2R_TMP"/*.log >&2 2>/dev/null
    else
        rm -rf "$D2R_TMP"
    fi
}
trap d2r_cleanup EXIT
trap 'exit 130' INT TERM

d2r_seed_config() {
    # fldigi only shows its first-run wizard when fldigi_def.xml is missing.
    # AUDIOIO 2 = PulseAudio. Squelch and AFC off, no RSID, no rig control.
    cat >"$HOME/.fldigi/fldigi_def.xml" <<'EOF'
<?xml version="1.0" encoding="UTF-8"?>
<FLDIGI_DEFS>
<FLDIGI_VERSION>4.1.23</FLDIGI_VERSION>
<MYCALL>N0CALL</MYCALL>
<AUDIOIO>2</AUDIOIO>
<PULSESERVER></PULSESERVER>
<SQUELCH>0</SQUELCH>
<AFCSWITCH>0</AFCSWITCH>
<RSIDRX>0</RSIDRX>
<RSIDTX>0</RSIDTX>
<STARTATSWEETSPOT>0</STARTATSWEETSPOT>
<CHKUSEHAMLIBIS>0</CHKUSEHAMLIBIS>
<CHKUSERIGCATIS>0</CHKUSERIGCATIS>
<CHKUSEXMLRPCIS>0</CHKUSEXMLRPCIS>
<CHECKFORUPDATES>0</CHECKFORUPDATES>
<CONFIRMEXIT>0</CONFIRMEXIT>
<SAVECONFIG>0</SAVECONFIG>
<TX_TIMEOUT>0</TX_TIMEOUT>
</FLDIGI_DEFS>
EOF
}

d2r_start_pulse() {
    cat >"$D2R_TMP/pa.pa" <<'EOF'
load-module module-native-protocol-unix
load-module module-null-sink sink_name=rx rate=48000 channels=1
load-module module-null-sink sink_name=tx rate=48000 channels=1
set-default-sink tx
set-default-source rx.monitor
EOF
    pulseaudio -n -F "$D2R_TMP/pa.pa" --daemonize=yes --exit-idle-time=-1 \
        --log-level=error --log-target=file:"$D2R_TMP/pulse.log" >/dev/null 2>&1 \
        || d2r_die "pulseaudio failed (see $D2R_TMP/pulse.log)"
    for _ in $(seq 50); do pactl info >/dev/null 2>&1 && return 0; sleep 0.1; done
    d2r_die "pulseaudio not reachable"
}

d2r_start_fldigi() {
    local disp=$((90 + RANDOM % 100))
    Xvfb ":$disp" -screen 0 1280x900x24 -nolisten tcp >"$D2R_TMP/xvfb.log" 2>&1 &
    D2R_PIDS+=($!)
    export DISPLAY=":$disp"
    for _ in $(seq 50); do [ -e "/tmp/.X11-unix/X$disp" ] && break; sleep 0.1; done
    d2r_seed_config
    PULSE_SINK=tx PULSE_SOURCE=rx.monitor \
        fldigi --xmlrpc-server-address 127.0.0.1 --xmlrpc-server-port "$FLDIGI_PORT" \
        >"$D2R_TMP/fldigi.log" 2>&1 &
    D2R_PIDS+=($!)
    rpc --wait 30 fldigi.version >/dev/null || d2r_die "fldigi XML-RPC not up"
    d2r_log "fldigi $(rpc fldigi.version) up on :$FLDIGI_PORT DISPLAY=$DISPLAY"
}

# d2r_modem_name NAME: map OLIVIA-8-250 / CONTESTIA-16-1000 style names to
# fldigi XML-RPC names (OLIVIA-8/250, Cont-16/1K); other names pass through.
d2r_modem_name() {
    local n=${1^^}
    if [[ $n =~ ^(OLIVIA|CONTESTIA|CONT)[-_]([0-9]+)[-_/]([0-9]+K?)$ ]]; then
        local f=${BASH_REMATCH[1]} t=${BASH_REMATCH[2]} b=${BASH_REMATCH[3]}
        case $b in 1000) b=1K;; 2000) b=2K;; esac
        [ "$f" = OLIVIA ] && echo "OLIVIA-$t/$b" || echo "Cont-$t/$b"
    else
        echo "$1"
    fi
}

# d2r_set_modem NAME [CARRIER_HZ]
d2r_set_modem() {
    local name carrier=${2:-}
    name=$(d2r_modem_name "$1")
    rpc modem.set_by_name "$name" >/dev/null
    local got; got=$(rpc modem.get_name)
    [ "$got" = "$name" ] || d2r_die "fldigi has no modem '$name' (current: '$got'); list: fldigi_rpc modem.get_names"
    [ -n "$carrier" ] && rpc modem.set_carrier "i:$carrier" >/dev/null
    rpc main.set_afc b:0 >/dev/null
    rpc main.set_squelch b:0 >/dev/null
    rpc main.set_rsid b:0 >/dev/null 2>&1
    d2r_log "modem $(rpc modem.get_name) carrier $(rpc modem.get_carrier) Hz"
}
