# open705 bootloader - start code (vectors + XIP part + RAM part). Run via scripts/build.sh (Docker).
CROSS ?= arm-none-eabi-
B     ?= ../../../build/boot
CFLAGS := -mcpu=cortex-a9 -marm -mfloat-abi=soft -mno-unaligned-access -Os -g -ffreestanding -fno-builtin \
          -fno-tree-loop-distribute-patterns -ffunction-sections -fdata-sections -Wall -Wextra -Wshadow -Werror -I.
OBJS  := $(B)/start.o $(B)/cpu.o $(B)/stage.o

all: $(B)/../boot.bin
$(B)/%.o: %.c blhdr.h cp15.h
	@mkdir -p $(B)
	@echo CC $<; $(CROSS)gcc $(CFLAGS) -c $< -o $@
$(B)/%.o: %.S blhdr.h
	@mkdir -p $(B)
	@echo AS $<; $(CROSS)gcc $(CFLAGS) -c $< -o $@
$(B)/boot.elf: $(OBJS) link.ld
	@echo LD $@; $(CROSS)gcc $(CFLAGS) -nostdlib -Wl,--gc-sections -Wl,--build-id=none -Wl,-T,link.ld -Wl,-Map,$(B)/boot.map -o $@ $(OBJS) -lgcc
$(B)/../boot.bin: $(B)/boot.elf
	$(CROSS)objcopy -O binary --gap-fill 0xff $< $@
	$(CROSS)size $<
	$(CROSS)nm -n $< > $(B)/../boot.sym
