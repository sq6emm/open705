#!/bin/sh
# Real hamlib 4.6.2 (Docker image hamlib-new:1: rigctl -m 3085 = IC-705, the WSJT-X back end) against the emulated product firmware's
# CI-V port over TCP: fw-civ/rigctl_net (emu/fw/test_fw_civ.py) listens, rigctl joins its container's network. The sequence is the one
# of WSJT-X "Split Operation: Rig": 14.074 PKTUSB, split on with VFO B 14.076 PKTUSB, PTT on / off. Docker only, nothing on the host.
#   DK_PREFIX=o705split scripts/civ_rigctl_net.sh            (PORT=4532 by default; RIGCTL_CMDS=<file> for other rigctl commands)
cd "$(dirname "$0")/.." || exit 2
PORT="${PORT:-4532}"; N="${DK_PREFIX:-svc705}-t-rigctl-net"
mkdir -p out/fw_test; rm -f out/fw_test/rigctl_net_ready out/fw_test/rigctl462_out.txt out/fw_test/rigctl462_suite.txt
docker image inspect hamlib-new:1 >/dev/null 2>&1 || { echo "image hamlib-new:1 (rigctl 4.6.2) not found"; exit 2; }
docker run --rm --name "$N" --label owner=claude --label task=svc705 --user "$(id -u):$(id -g)" -e HOME=/tmp -e RIGCTL_NET="$PORT" \
    -v "$PWD:/work" -w /work "${DK_IMAGE:-svc705-tools:1}" python3 -u emu/fw/test_fw_civ.py rigctl_net > out/fw_test/rigctl462_suite.txt 2>&1 &
SUITE=$!
i=0; while [ ! -f out/fw_test/rigctl_net_ready ] && [ $i -lt 600 ]; do sleep 1; i=$((i + 1)); kill -0 $SUITE 2>/dev/null || break; done
[ -f out/fw_test/rigctl_net_ready ] || { echo "the suite did not start listening"; cat out/fw_test/rigctl462_suite.txt; exit 1; }
if [ -n "$RIGCTL_CMDS" ]; then CMDS=$(cat "$RIGCTL_CMDS"); else CMDS='F 14074000
M PKTUSB 0
S 1 VFOB
I 14076000
X PKTUSB 0
s
i
x
T 1
t
T 0
t
f
m'; fi
printf '%s\n' "$CMDS" | docker run --rm -i --name "$N-hl" --label owner=claude --network "container:$N" hamlib-new:1 \
    rigctl -m 3085 -r "127.0.0.1:$PORT" -s 115200 -vvv - > out/fw_test/rigctl462_out.txt 2> out/fw_test/rigctl462_dbg.txt
echo "rigctl exit $?"
wait $SUITE; rc=$?
cat out/fw_test/rigctl462_out.txt
cat out/fw_test/rigctl462_suite.txt | tail -3
exit $rc
