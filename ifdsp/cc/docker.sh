#!/bin/sh
# Run a command in a throw-away container (nothing is installed on the host).
#   ./docker.sh <task> <command...>
# Image open705-g21k:1 (i386 Debian 12 + gcc/make/bison/gperf; see Dockerfile) for the compiler
# build; set IMG=rza1h-dev:latest for the python / sharc_run steps (run.sh does that itself).
# Mounts: the repository at /work, the g21k clone (G21K_SRC, a local checkout) read-only at /g21k. No network.
set -e
TASK=$1; shift
exec docker run --rm --name "open705-g21k-$TASK" --label owner=claude --network none \
    --user "$(id -u):$(id -g)" -e HOME=/tmp --tmpfs /tmp:exec \
    -v "$(cd "$(dirname "$0")/../.." && pwd)":/work -v "${G21K_SRC:?set G21K_SRC to the g21k checkout}":/g21k:ro \
    -w /work/ifdsp/cc "${IMG:-open705-g21k:1}" "$@"
