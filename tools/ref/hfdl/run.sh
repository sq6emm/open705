#!/bin/sh
# tools/ref/hfdl/run.sh <dumphfdl-source-dir> <out-dir> <hfdlref args...>   (files given relative to <out-dir>)
SRC=$(cd "$1" && pwd); OUT=$(cd "$2" && pwd); shift 2
exec docker run --rm --name "o705-jtty-hfdl-run-$$" --label owner=claude --user "$(id -u):$(id -g)" \
  -v "$SRC:/d:ro" -v "$OUT:/o" -w /o o705-hfdlref:1 /o/hfdlref "$@"
