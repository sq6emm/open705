#!/bin/sh
# Build the instruction-count image of the neural CW reader (svc705-tools:1): out/cwnn/arm/cwnn_arm.{bin,sym,map}
# with the firmware's dg flags (main/firmware/Makefile DIGIBASE: softfp + NEON, -O2).
set -e
cd "$(dirname "$0")/../../.."
mkdir -p out/cwnn/arm
exec docker run --rm --network none --name o705cwnn-armbuild --label owner=claude --user "$(id -u):$(id -g)" -e HOME=/tmp -v "$PWD:/w" -w /w svc705-tools:1 sh -c '
O=out/cwnn/arm
FL="-mcpu=cortex-a9 -marm -mno-unaligned-access -g -ffreestanding -fno-tree-loop-distribute-patterns -ffunction-sections -fdata-sections \
 -mfpu=neon-vfpv3 -mfloat-abi=softfp -O2 -fbuiltin -fno-math-errno -ffp-contract=off -std=gnu11 -Wall -Wextra -Wshadow \
 -isystem main/digi/tools/arm_compat -Imain/digi/include -Imain/modules/cwnn"
for f in main/modules/cwnn/cwnn.c main/modules/cwnn/cwnn_net.c main/modules/cwnn/cwnn_w.c tools/cwnn/arm/arm_main.c main/digi/src/modes/digi_cw.c main/digi/src/modes/digi_cw_tx.c main/digi/src/core/digi_fft.c main/digi/src/core/digi_math.c; do
  arm-none-eabi-gcc $FL -Imain/digi/src/core -Imain/digi/src/modes -Imain/digi/src/owner -c $f -o $O/$(basename $f .c).o
done
arm-none-eabi-gcc $FL -nostdlib -Wl,--gc-sections -Wl,-T,main/digi/test/arm/link.ld -Wl,-Map,$O/cwnn_arm.map -o $O/cwnn_arm.elf $O/arm_main.o $O/cwnn.o $O/cwnn_net.o $O/cwnn_w.o $O/digi_cw.o $O/digi_cw_tx.o $O/digi_fft.o $O/digi_math.o -lgcc
if arm-none-eabi-nm -u $O/cwnn_arm.elf | grep -q .; then echo "UNDEFINED:"; arm-none-eabi-nm -u $O/cwnn_arm.elf; exit 1; fi
arm-none-eabi-objcopy -O binary $O/cwnn_arm.elf $O/cwnn_arm.bin
arm-none-eabi-nm -n $O/cwnn_arm.elf > $O/cwnn_arm.sym
arm-none-eabi-size -A $O/cwnn_arm.elf | grep -E "^\.(text|data|bss|arena)"
arm-none-eabi-size $O/cwnn.o $O/cwnn_net.o $O/cwnn_w.o'
