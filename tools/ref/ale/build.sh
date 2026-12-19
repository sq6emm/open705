#!/bin/sh
# The gr-ale reference for the open705 ALE 2G decoder cross-check (Docker only; not part of any build).
#   tools/ref/ale/build.sh <gr-ale-source-dir>        binary <out>/grale_ref (default out dir: out/ref_ale)
#   tools/ref/ale/run.sh <args...>                    grale_ref dec <f.s16> | tones <hex>... | enc <out.s16> <hex>...
# Source: gr-ale (GPL-3-or-later, Milen Rangelov; based on LinuxALE by Charles Brain / Ilkka Toivanen), github.com/gat3way/gr-ale
# commit e1dfcd9210d70028ead73d8e8c8a104acac27a6f (2016-07-14).  lib/decode_ff_impl.cc is compiled unchanged with grale_ref.cc;
# GNU Radio is replaced by the stub headers in stub/ (the block only needs general_work()).
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
SRC=$(cd "$1" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
mkdir -p "$ROOT/out/ref_ale"
docker run --rm --name "${DK_PREFIX:-o705}-ale-ref-build" --label owner=claude --user "$(id -u):$(id -g)" \
  -v "$SRC:/src:ro" -v "$HERE:/h:ro" -v "$ROOT/out/ref_ale:/o" -w /o gcc:13 \
  g++ -O2 -w -I/h/stub -I/src/include -I/src/lib /h/grale_ref.cc -o /o/grale_ref
echo "built $ROOT/out/ref_ale/grale_ref"
