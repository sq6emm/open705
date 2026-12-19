#!/bin/sh
# Host build + run of the staged HFDL receiver (dec_hfdl.c) tests in gcc:13 (main/digi/tools/host.sh, out/digi/host_hfdl).
#   main/digi/src/xstage/hf/build_hfdl.sh [test names ...]      (hfdl_xcheck_gen: the files for tools/ref/hfdl/xcheck.sh)
set -e
D=$(cd "$(dirname "$0")/../../.." && pwd)
NAME=hfdl "$D/tools/host.sh" sh -c "make -s -j8 O=/o/host_hfdl AGENT_PAT='digi_ft8' /o/host_hfdl/libdigi.a /o/host_hfdl/obj/th.o && \
  gcc -O2 -g -std=gnu11 -fno-math-errno -ffp-contract=off -Wall -Wextra -Wshadow -Wno-unused-parameter -Wno-unused-function \
      -Iinclude -Isrc/core -Itest -Isrc/xstage/hf \
      src/xstage/hf/test_hfdl.c src/xstage/hf/dec_hfdl.c \
      /o/host_hfdl/obj/th.o /o/host_hfdl/libdigi.a -lm -o /o/host_hfdl/test_hfdl && /o/host_hfdl/test_hfdl $*"
