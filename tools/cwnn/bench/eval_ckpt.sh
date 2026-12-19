#!/bin/sh
# Export a checkpoint into the firmware's weights (main/modules/cwnn/cwnn_w.c), build the host reader and score it on
# EMMdecoder's comparison set:   tools/cwnn/bench/eval_ckpt.sh RUN_DIR/student.pt NAME [cw_nn args...]
#   RUNS=/data/claude/open705-cwnn/runs  CMP=/data/claude/open705-cwnn/compare  EMM=/data/claude/EMMdecoder
set -e
cd "$(dirname "$0")/../../.."
CK="$1"; NAME="$2"; shift 2
RUNS="${RUNS:-/data/claude/open705-cwnn/runs}"; CMP="${CMP:-/data/claude/open705-cwnn/compare}"; EMM="${EMM:-/data/claude/EMMdecoder}"
D="docker run --rm --label owner=claude --user $(id -u):$(id -g) -e HOME=/tmp"
$D --name o705cwnn-export -v "$PWD:/w" -v "$RUNS:/runs" -w /w/tools/cwnn open705-cwnn-torch:1 \
   python export.py "/runs/${CK#$RUNS/}" /w/main/modules/cwnn/cwnn_w.c "/runs/$(dirname "${CK#$RUNS/}")/testvec.bin"
sh tools/cwnn/bench/build.sh >/dev/null
$D --name o705cwnn-vec -v "$PWD:/w:ro" -v "$RUNS:/runs:ro" gcc:13 /w/out/cwnn/cw_nn --vec "/runs/$(dirname "${CK#$RUNS/}")/testvec.bin"
$D --name o705cwnn-bench -v "$PWD:/w:ro" -v "$EMM:/emm:ro" -v "$CMP:/cmp" open705-cwnn-torch:1 \
   python -I /w/tools/cwnn/bench/run_bench.py /w/out/cwnn/cw_nn "$NAME" /emm/out/compare /cmp 8 "$@"
$D --name o705cwnn-score -v "$EMM:/emm:ro" -v "$CMP:/cmp" open705-cwnn-torch:1 python -I /emm/tools/compare/score.py /cmp
