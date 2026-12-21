#!/bin/sh
# Host build + run of the installer policy tests (emu/inst/test_policy.c) under ASan/UBSan, in the gcc:13 container:
#   scripts/test_all.sh rel-policy        (or: docker run --rm -v $PWD:/work -w /work gcc:13 sh emu/inst/run_policy.sh)
# The newest build/release/<ver>/bundle.bin, if there is one, is checked and fuzzed as well.
set -e
O=${TMPDIR:-/tmp}/o705_inst_policy
mkdir -p "$O"
gcc -std=gnu11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    -Iemu/inst/hoststub -Imain/installer -Imain/drivers -o "$O/test_policy" emu/inst/test_policy.c main/installer/policy.c main/drivers/subprog.c emu/inst/hoststub/sha256_host.c -lz
BUNDLE=$(ls -d build/release/*/bundle.bin build/release/*/JA/bundle.bin 2>/dev/null | sort | tail -1)     # (since the J family: build/release/<ver>/<EU|JA>/)
exec "$O/test_policy" $BUNDLE
