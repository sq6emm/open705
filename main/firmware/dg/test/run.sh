#!/bin/sh
# Host tests of the continuous decoders (main/firmware/dg/dec_*.c), in a container with a host compiler:
#   DK_IMAGE=gcc:13 scripts/dk.sh dectest sh main/firmware/dg/test/run.sh [wav <dir>] [test-prefix ...]
set -e
D=$(cd "$(dirname "$0")" && pwd)
O=${DEC_OUT:-/tmp/dectest}
mkdir -p "$O"
gcc -O2 -g -std=gnu11 -fno-math-errno -Wall -Wextra -Wshadow -Wno-unused-parameter -I"$D/.." -I"$D" \
    "$D"/../dg_dec_util.c "$D"/../dec_*.c "$D"/gen*.c "$D"/test_dec.c -lm -o "$O/test_dec"
exec "$O/test_dec" "$@"
