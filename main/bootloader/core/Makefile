# open705 bootloader - build (arm-none-eabi-gcc, bare metal, no libc). Run via scripts/build.sh (Docker, remote host).
CROSS ?= arm-none-eabi-
B     ?= ../../../build
SRCS  := $(wildcard *.c) $(wildcard usb/*.c) $(wildcard mon/*.c) fatfs/ff.c fatfs/ffunicode.c
# probe sources compiled into the image by disp.c (LCD bring-up, sub-CPU link) and menu.c (touch controller): one copy for probes and image
SHARED := $(addprefix ../../probes/common/,lcd.c lcd.h lcd_seq.h subcpu.c subcpu.h probe.h) ../../probes/panel/touch.c ../../probes/panel/touch.h
ASMS  := $(wildcard *.S) $(wildcard usb/*.S) $(wildcard mon/*.S)
OBJS  := $(patsubst %.c,$(B)/%.o,$(SRCS)) $(patsubst %.S,$(B)/%.o,$(ASMS))
CFLAGS := -mcpu=cortex-a9 -marm -mfloat-abi=soft -mno-unaligned-access -Os -g -ffreestanding -fno-builtin \
          -ffunction-sections -fdata-sections -Wall -Wextra -Wshadow -Werror=implicit-function-declaration -Werror=incompatible-pointer-types \
          -Iinclude -I. -I../../probes/common -DBL_VERSION_WORD=0x00000500 \
          -Wno-builtin-macro-redefined -D__DATE__='"src"' -D__TIME__='"$(BUILD_ID)"' -DBL_BUILD_FULL='"$(BUILD_ID_FULL)"'
# reproducible builds: the "build date" strings are replaced by a hash of the sources (set by build.sh)
BUILD_ID ?= unknown
BUILD_ID_FULL ?= $(BUILD_ID)
FATFS_CFLAGS := -Wno-unused-parameter

all: $(B)/svc.bin
$(B)/%.o: %.c $(wildcard *.h include/*.h fatfs/*.h) $(SHARED)
	@mkdir -p $(dir $@)
	@echo CC $<; $(CROSS)gcc $(CFLAGS) $(if $(findstring fatfs/,$<),$(FATFS_CFLAGS)) -c $< -o $@
$(B)/%.o: %.S $(B)/icom_hdr.bin
	@mkdir -p $(dir $@)
	@echo AS $<; $(CROSS)gcc $(CFLAGS) -I$(B) -Wa,-I$(B) -c $< -o $@
# the confirm routine is copied to another RAM address at the hand-over: one function, no calls, no data
$(B)/blsvc.o: blsvc.c
	@mkdir -p $(dir $@)
	@echo CC $< "(position independent)"; $(CROSS)gcc $(CFLAGS) -fno-jump-tables -fno-tree-loop-distribute-patterns -c $< -o $@
	@test -z "`$(CROSS)nm -u $@`" || { echo "blsvc.o: undefined symbols"; $(CROSS)nm -u $@; rm -f $@; exit 1; }
	@test -z "`$(CROSS)size -A $@ | grep -E '^\.(data|bss|rodata)' | awk '$$2 != 0'`" || { echo "blsvc.o: has data"; rm -f $@; exit 1; }
$(B)/svc.elf: $(OBJS) link.ld
	@echo LD $@; $(CROSS)gcc $(CFLAGS) -nostdlib -Wl,--gc-sections -Wl,-T,link.ld -Wl,-Map,$(B)/svc.map -o $@ $(OBJS) -lgcc
$(B)/svc.bin: $(B)/svc.elf
	$(CROSS)objcopy -O binary $< $@
	$(CROSS)size $<
	$(CROSS)nm -n $< > $(B)/svc.sym
clean:
	rm -rf $(B)
