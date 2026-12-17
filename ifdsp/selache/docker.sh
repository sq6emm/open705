#!/bin/sh
# Run a command in a throw-away container (nothing is installed on the host).
#   ./docker.sh <task> <command...>
# IMG defaults to open705-selache:1 (rust slim, see Dockerfile); IMG=rza1h-dev:latest for the
# python / gcc / sharc_run steps. Only the repository is mounted; no network unless NET=bridge.
set -e
TASK=$1; shift
exec docker run --rm --name "open705-selache-$TASK" --label owner=claude --network "${NET:-none}" \
    --user "$(id -u):$(id -g)" -e HOME=/tmp --tmpfs /tmp:exec \
    -e CARGO_HOME=/work/out/ifdsp/selache/cargo-home \
    -e CARGO_TARGET_DIR=/work/out/ifdsp/selache/target \
    -v "$(cd "$(dirname "$0")/../.." && pwd)":/work -w /work/ifdsp/selache "${IMG:-open705-selache:1}" "$@"
