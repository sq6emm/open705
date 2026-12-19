#!/bin/sh
# tools/ref/ale/run.sh <grale_ref args...>   (file paths relative to the repository root, mounted at /w)
ROOT=$(cd "$(dirname "$0")/../../.." && pwd)
exec docker run --rm --name "${DK_PREFIX:-o705}-ale-ref-$$" --label owner=claude --user "$(id -u):$(id -g)" -v "$ROOT:/w" -w /w gcc:13 \
  /w/out/ref_ale/grale_ref "$@"
