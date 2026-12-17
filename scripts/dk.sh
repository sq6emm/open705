#!/bin/sh
# Run a command in the svc705 tools container (Docker only; nothing runs on the host).
#   scripts/dk.sh <task-name> <command...>      container name = ${DK_PREFIX:-svc705}-<task-name>
# The tree mounted at /work is the repository this script belongs to, scripts/.. (on the build host the local checkout; in CI the checkout).
T="$1"; shift
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
exec docker run --rm --name "${DK_PREFIX:-svc705}-$T" --label owner=claude --label task=svc705 \
  --user "$(id -u):$(id -g)" -e HOME=/tmp -v "$ROOT:/work" -w /work "${DK_IMAGE:-svc705-tools:1}" "$@"
