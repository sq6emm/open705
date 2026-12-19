#!/bin/sh
# Instruction count of the staged HFDL receiver on the emulated Cortex-A9 (Unicorn, main/digi/tools/icount.py; svc705-tools:1).
#   tools/ref/hfdl/icount.sh        (first: main/digi/src/xstage/hf/build_hfdl.sh hfdl_cpu, which writes out/digi/host_hfdl/hfdl_cpu.s16)
# Image: tools/ref/hfdl/arm_hfdl.c + dec_hfdl.c + main/digi/src/core (the VFP flags of main/digi/tools/perf_arm_build.sh).
set -e
HERE=$(cd "$(dirname "$0")" && pwd); ROOT=$(cd "$HERE/../../.." && pwd); D="$ROOT/main/digi"; OUT="$ROOT/out/digi"
docker run --rm --network none --name o705-jtty-hfdl-icount --label owner=claude --user "$(id -u):$(id -g)" -e HOME=/tmp \
  -v "$D:/w:ro" -v "$HERE:/h:ro" -v "$OUT:/o" -w /w svc705-tools:1 sh -c '
  set -e; O=/o/host_hfdl/arm; mkdir -p $O
  FL="-mcpu=cortex-a9 -marm -mno-unaligned-access -ffreestanding -fno-tree-loop-distribute-patterns -ffunction-sections -fdata-sections \
      -fno-math-errno -ffp-contract=off -std=gnu11 -isystem tools/arm_compat -Iinclude -Isrc/core -mfpu=neon-vfpv3 -mfloat-abi=softfp -O2 -fbuiltin"
  objs=""
  for f in src/core/digi_math.c src/core/digi_libc.c src/owner/digi_util.c src/xstage/hf/dec_hfdl.c /h/arm_hfdl.c; do
    o=$O/$(basename $f .c).o; arm-none-eabi-gcc $FL -c $f -o $o; objs="$objs $o"; done
  arm-none-eabi-gcc $FL -nostdlib -Wl,--gc-sections -Wl,-T,test/arm/link.ld -o $O/hfdl.elf $objs -lgcc
  if arm-none-eabi-nm -u $O/hfdl.elf | grep -q .; then echo "UNDEFINED:"; arm-none-eabi-nm -u $O/hfdl.elf; exit 1; fi
  arm-none-eabi-objcopy -O binary $O/hfdl.elf $O/hfdl.bin; arm-none-eabi-nm -n $O/hfdl.elf > $O/hfdl.sym
  python3 tools/icount.py $O/hfdl.bin $O/hfdl.sym link /o/host_hfdl/hfdl_cpu.s16'
