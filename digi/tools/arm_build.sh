#!/bin/sh
# runs inside svc705-tools:1 (see arm.sh)
set -e
COMMON="-mcpu=cortex-a9 -marm -mno-unaligned-access -g -ffreestanding -fno-tree-loop-distribute-patterns -ffunction-sections -fdata-sections \
 -Wall -Wextra -Wshadow -Werror=implicit-function-declaration -Werror=incompatible-pointer-types -Wno-unused-function -Wno-unused-parameter \
 -fno-math-errno -ffp-contract=off -std=gnu11 -isystem tools/arm_compat -Iinclude -Isrc/core -Isrc/owner -Isrc/owner/ft8 -Isrc/modes"
case "$DIGI_MODES" in *ft4*|"") ;; *) COMMON="$COMMON -DDIGI_NO_FT4";; esac
OWNW="-Wno-sign-compare -Wno-shadow -Wno-missing-field-initializers -Wno-unused-variable -Wno-unused-but-set-variable -Wno-type-limits -Wno-extra -Wno-misleading-indentation -Wno-parentheses"
build() {
    v=$1; shift; FL="$COMMON $*"; O=/o/arm_$v; mkdir -p $O/obj
    objs=""
    for f in src/core/*.c ${DIGI_MODES:-src/modes/*.c} src/owner/*.c; do
        o=$O/obj/$(basename $f .c).o
        case $f in src/owner/*) w="$OWNW";; *) w="";; esac
        arm-none-eabi-gcc $FL $w -c $f -o $o; objs="$objs $o"
    done
    for f in src/owner/ft8/ft8/*.c src/owner/ft8/ft8_port.c; do
        o=$O/obj/v_$(basename $f .c).o
        arm-none-eabi-gcc $FL $OWNW -include src/owner/ft8/ft8_port.h -c $f -o $o; objs="$objs $o"
    done
    arm-none-eabi-ar rcs $O/libdigi.a.tmp $objs && mv -f $O/libdigi.a.tmp $O/libdigi.a
    arm-none-eabi-gcc $FL -c test/arm/arm_main.c -o $O/arm_main.o
    arm-none-eabi-gcc $FL -nostdlib -Wl,--gc-sections -Wl,-T,test/arm/link.ld -Wl,-Map,$O/digi_check.map -o $O/digi_check.elf $O/arm_main.o $O/libdigi.a -lgcc
    if arm-none-eabi-nm -u $O/digi_check.elf | grep -q .; then echo "UNDEFINED SYMBOLS:"; arm-none-eabi-nm -u $O/digi_check.elf; exit 1; fi
    arm-none-eabi-objcopy -O binary $O/digi_check.elf $O/digi_check.bin
    arm-none-eabi-nm -n $O/digi_check.elf > $O/digi_check.sym
    {
        echo "== variant $v: $*"
        echo "-- linked check image (all public entry points referenced, --gc-sections)"
        arm-none-eabi-size -A $O/digi_check.elf | grep -E '^\.(text|rodata|data|bss)|^Total' || true
        echo "-- per object (text data bss)"
        ( cd $O/obj && arm-none-eabi-size *.o | sort -k1 -n -r )
        echo "-- library total"
        arm-none-eabi-size -t $O/libdigi.a | tail -1
    } > $O/size.txt
    head -8 $O/size.txt; tail -1 $O/size.txt
}
case "$1" in
fw|all)  build fw  -mfloat-abi=soft -Os -fno-builtin ;;
esac
case "$1" in
vfp|all) build vfp -mfpu=neon-vfpv3 -mfloat-abi=softfp -O2 -fbuiltin ;;
esac
