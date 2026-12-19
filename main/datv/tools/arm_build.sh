#!/bin/sh
# runs inside svc705-tools:1 (see arm.sh): the library with the flags main/firmware/Makefile uses for the digital-mode
# code (DIGIBASE: Cortex-A9, -O2, NEON / VFPv3, softfp), a link check without any C library, sizes.
set -e
FL="-mcpu=cortex-a9 -marm -mno-unaligned-access -g -ffreestanding -fno-tree-loop-distribute-patterns -ffunction-sections -fdata-sections \
 -mfpu=neon-vfpv3 -mfloat-abi=softfp -O2 -fbuiltin -fno-math-errno -ffp-contract=off -std=gnu11 \
 -Wall -Wextra -Wshadow -Werror=implicit-function-declaration -Werror=incompatible-pointer-types -Wno-unused-function -Wno-unused-parameter -I. $EXTRA"
O=/o/arm; mkdir -p $O
objs=""
for f in dvbs_fec.c dvbs_rx.c dvbs_tx.c; do
    arm-none-eabi-gcc $FL -c $f -o $O/$(basename $f .c).o; objs="$objs $O/$(basename $f .c).o"
done
arm-none-eabi-gcc $FL -c test/arm/arm_main.c -o $O/arm_main.o
arm-none-eabi-gcc $FL -nostdlib -Wl,--gc-sections -Wl,-T,test/arm/link.ld -Wl,-Map,$O/datv_check.map -o $O/datv_check.elf $O/arm_main.o $objs -lgcc
if arm-none-eabi-nm -u $O/datv_check.elf | grep -q .; then echo "UNDEFINED SYMBOLS:"; arm-none-eabi-nm -u $O/datv_check.elf; exit 1; fi
arm-none-eabi-objcopy -O binary $O/datv_check.elf $O/datv_check.bin
arm-none-eabi-nm -n $O/datv_check.elf > $O/datv_check.sym
{
    echo "-- linked check image"
    arm-none-eabi-size -A $O/datv_check.elf | grep -E '^\.(text|rodata|data|bss|arena)|^Total' || true
    echo "-- per object (text data bss)"
    arm-none-eabi-size $objs
    echo "-- instances"
    arm-none-eabi-nm -S --size-sort $O/datv_check.elf | grep -E ' (rx|tx|gf_exp|gf_log|prbs_tab|vit_xy|vit_mx|vit_my|rs_gen|tabs_ready)$' || true
} > $O/size.txt
cat $O/size.txt
