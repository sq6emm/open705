#!/bin/sh
# open705 - the RADE feasibility harness (docs/FREEDV_RADE.md), Docker only; nothing runs on the host.
#   tools/rade/arm.sh build [1|2]        build the A9 image of RADE V1 / V2 + the Opus vocoders (svc705-tools:1)
#   tools/rade/arm.sh run [args]         run tools/rade/arm/run.py (Unicorn) on the reference vectors
# RADE_DIR = the directory with rade_c/ (upstream checkout), opus/opus-1.6.1/ (the release tarball, SHA-256 checked by
# tools/rade/fetch.sh), ref/ (host reference vectors) and build-arm/ (output). Default /data/claude/rade-open705.
set -e
cd "$(dirname "$0")/../.."
R="${RADE_DIR:-/data/claude/rade-open705}"
mkdir -p "$R/build-arm"
DK="docker run --rm --label owner=claude --user $(id -u):$(id -g) -e HOME=/tmp -v $PWD:/work:ro -v $R/rade_c:/rade:ro \
    -v $R/opus/opus-1.6.1:/opus:ro -v $R/ref:/ref:ro -v $R/build-arm:/out -w /work"
case "$1" in
build) V="${2:-1}"; shift; shift || true
       $DK --name open705-rade-build$V svc705-tools:1 make -s -C tools/rade/arm RADE=/rade OPUS=/opus B=/out/v$V V=$V -j16 "$@" ;;
build8m) # 20261225: RADE V2 with the int8 decoder / encoder (src-int8: the float copies left out) and the mini-FARGAN ($R/mini)
       $DK -v $R/src-int8/rade_c:/rade8:ro -v $R/mini:/mini:ro --name open705-rade-build8m svc705-tools:1 \
           make -s -C tools/rade/arm RADE=/rade8 OPUS=/opus MINI=/mini B=/out/v2_8m V=2 -j16 ;;
decode) shift; # decode <image tag> <in.iq> <out.s16> <out_feat.f32>, paths inside $R (mounted at /r)
       $DK -v $R:/r --name open705-rade-dec-$$ svc705-tools:1 python3 -u tools/rade/arm/decode.py /out/$1 /r/$2 /r/$3 /r/$4 ;;
run)   shift; $DK --name open705-rade-run svc705-tools:1 python3 -u tools/rade/arm/run.py "$@" ;;
*)     echo "usage: $0 build [1|2] | build8m | run [args] | decode <tag> <in.iq> <out.s16> <out.f32>"; exit 2 ;;
esac
