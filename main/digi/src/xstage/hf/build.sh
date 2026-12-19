#!/bin/sh
# Host build + run of the HF group-3 stream decoders (SELCAL, ALE: src/modes/dec_selcal.c, dec_ale.c since 20261219; HFDL staged here) in gcc:13 (main/digi/tools/host.sh, out/digi/host_hf).
#   main/digi/src/xstage/hf/build.sh [test names ...]
set -e
D=$(cd "$(dirname "$0")/../../.." && pwd)
NAME=hf "$D/tools/host.sh" sh -c "make -s -j8 O=/o/host_hf AGENT_PAT='digi_ft8' /o/host_hf/libdigi.a /o/host_hf/obj/th.o && \
  gcc -O2 -g -std=gnu11 -fno-math-errno -ffp-contract=off -Wall -Wextra -Wshadow -Wno-unused-parameter -Wno-unused-function \
      -Iinclude -Isrc/core -Itest -Isrc/xstage/hf \
      src/xstage/hf/test_hf.c src/modes/dec_selcal.c src/modes/dec_ale.c src/xstage/hf/dec_hfdl.c \
      /o/host_hf/obj/th.o /o/host_hf/libdigi.a -lm -o /o/host_hf/test_hf && /o/host_hf/test_hf $*"
