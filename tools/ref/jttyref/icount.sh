#!/bin/sh
# Instruction count of the JTTY receiver on the emulated Cortex-A9 (Unicorn, main/digi/tools/icount.py; svc705-tools:1).
#   tools/ref/jttyref/icount.sh <capture.s16 under out/digi>      e.g. jtty/emu_jtty_own.s16 (test_jtty emufix writes it)
# Image: tools/ref/jttyref/arm_jtty.c + jttydec.c, jttytbcc.c, jttymsg.c + main/digi/src/core (the VFP / NEON flags of
# main/digi/tools/perf_arm_build.sh).  ICOUNT_TOP=n: the n functions with the most instructions.
set -e
HERE=$(cd "$(dirname "$0")" && pwd); ROOT=$(cd "$HERE/../../.." && pwd); D="$ROOT/main/digi"; OUT="$ROOT/out/digi"
docker run --rm --network none --name o705-jtty-icount --label owner=claude --user "$(id -u):$(id -g)" -e HOME=/tmp -e ICOUNT_TOP="${ICOUNT_TOP:-8}" \
  -v "$D:/w:ro" -v "$HERE:/h:ro" -v "$OUT:/o" -w /w svc705-tools:1 sh -c '
  set -e; O=/o/arm_jtty; mkdir -p $O
  FL="-mcpu=cortex-a9 -marm -mno-unaligned-access -ffreestanding -fno-tree-loop-distribute-patterns -ffunction-sections -fdata-sections \
      -fno-math-errno -ffp-contract=off -std=gnu11 -isystem tools/arm_compat -Iinclude -Isrc/core -Isrc/modes -mfpu=neon-vfpv3 -mfloat-abi=softfp -O2 -fbuiltin"
  objs=""
  for f in src/core/digi_math.c src/core/digi_fft.c src/core/digi_libc.c src/owner/digi_util.c src/modes/jttydec.c src/modes/jttytbcc.c \
           src/modes/jttymsg.c /h/arm_jtty.c; do
    o=$O/$(basename $f .c).o; arm-none-eabi-gcc $FL -c $f -o $o; objs="$objs $o"; done
  arm-none-eabi-gcc $FL -nostdlib -Wl,--gc-sections -Wl,-T,test/arm/link.ld -o $O/jtty.elf $objs -lgcc
  if arm-none-eabi-nm -u $O/jtty.elf | grep -q .; then echo "UNDEFINED:"; arm-none-eabi-nm -u $O/jtty.elf; exit 1; fi
  arm-none-eabi-objcopy -O binary $O/jtty.elf $O/jtty.bin; arm-none-eabi-nm -n $O/jtty.elf > $O/jtty.sym
  python3 tools/icount.py $O/jtty.bin $O/jtty.sym link /o/'"$1 $2 $3"
