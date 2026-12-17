#!/bin/sh
# Run a command for dsp/ in a throw-away container (nothing is installed on the host):
#   ./docker.sh <task> <command...>      e.g.  ./docker.sh build sh build.sh
#                                              ./docker.sh check sh check.sh
# Image: rza1h-dev:latest (already on this host; the image the 705-qemu tree builds its tools
# with: gcc 13 + python 3.12). Only the repository is mounted; no network.
set -e
TASK=$1; shift
exec docker run --rm --name "${DK_PREFIX:-open705-ifdsp}-$TASK" --label owner=claude --network none \
    --user "$(id -u):$(id -g)" -e HOME=/tmp --tmpfs /tmp:exec \
    -v "$(cd "$(dirname "$0")/.." && pwd)":/work -w /work/dsp rza1h-dev:latest "$@"
