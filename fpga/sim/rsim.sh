#!/bin/sh
# Run a command in the simulation container (local Docker, image q705fpga-dev:1), e.g.
#   fpga/sim/rsim.sh sim/run_all.sh
#   fpga/sim/rsim.sh "cd sim && python3 test_ddc.py"
# The open705 project directory is mounted at /work, the command runs in /work/fpga.
# Generated files (Verilator builds, vectors, logs) go to out/fpga/sim/, not into the source tree.
# OPEN705_TAG names the container (default sim). No ssh, no network.
set -e
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
TAG=${OPEN705_TAG:-sim}
mkdir -p "$ROOT/out/fpga/sim"
exec docker run --rm --network none --name "open705-fpga-$TAG" --label owner=claude \
  --user "$(id -u):$(id -g)" -v "$ROOT:/work" -w /work/fpga \
  -e HOME=/tmp -e PYTHONDONTWRITEBYTECODE=1 -e IC705_SIM_OUT=/work/out/fpga/sim \
  q705fpga-dev:1 sh -c "$1"
