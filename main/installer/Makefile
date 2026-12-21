# open705 release installer (firmware-main role). Built by tools/build_release.sh (Docker, svc705-tools image):
#   make -C main/installer B=../../build/inst BUNDLE=../../build/inst/bundle.bin INST_VERSION=<YYYYMMDDvNN> BUILD_ID=<id> [STAGE1=1]
# STAGE1=1: the step-1 installer of the two-step install (package A; bundle = BOOTLDR + NOTICE, PKG_F_STAGE1; main.c stage1())
# Shared sources compiled unchanged: main/bootloader/core/{util,sdhi,diskio,sha256,flash}.c + main/bootloader/core/fatfs (the bootloader's own files),
# main/drivers/{subcpu,subprog,subprog_hal_rza1}.c (sub-CPU link + updater), main/probes/common/lcd.c, main/firmware/start.S (TX_BUILD=0),
# main/firmware/rtcore/prshim.c (probe runtime for lcd.c / subcpu.c).
CROSS ?= arm-none-eabi-
B     ?= ../../build/inst
BUNDLE ?= $(B)/bundle.bin
INST_VERSION ?= unversioned
BUILD_ID ?= unknown
SRCS  := main.c policy.c ../bootloader/core/util.c ../bootloader/core/sdhi.c ../bootloader/core/diskio.c ../bootloader/core/sha256.c ../bootloader/core/flash.c ../bootloader/core/fatfs/ff.c ../bootloader/core/fatfs/ffunicode.c \
         ../drivers/subcpu.c ../drivers/subprog.c ../drivers/subprog_hal_rza1.c ../probes/common/lcd.c ../firmware/rtcore/prshim.c
OBJS  := $(B)/start.o $(B)/bundle.o $(patsubst %.c,$(B)/%.o,$(notdir $(SRCS)))
VPATH := . ../bootloader/core ../bootloader/core/fatfs ../drivers ../probes/common ../firmware ../firmware/rtcore
CFLAGS := -mcpu=cortex-a9 -marm -mfloat-abi=soft -mno-unaligned-access -Os -g -ffreestanding -fno-builtin -fno-tree-loop-distribute-patterns \
          -ffunction-sections -fdata-sections -Wall -Wextra -Wshadow -Werror=implicit-function-declaration -Werror=incompatible-pointer-types \
          -I. -I../drivers -I../bootloader/core/include -I../bootloader/core -I../bootloader/core/usb -I../probes/common -DTX_BUILD=0 \
          -DINST_VERSION='"$(INST_VERSION)"' -DINST_BUILD_ID='"$(BUILD_ID)"' $(if $(filter 1,$(STAGE1)),-DINST_STAGE1)
all: $(B)/inst.bin
$(B)/%.o: %.c $(wildcard *.h ../drivers/*.h)
	@mkdir -p $(B)
	@echo CC $<; $(CROSS)gcc $(CFLAGS) $(if $(findstring fatfs,$<),-Wno-unused-parameter) -c $< -o $@
$(B)/start.o: ../firmware/start.S
	@mkdir -p $(B)
	@echo AS $<; $(CROSS)gcc $(CFLAGS) -c $< -o $@
$(B)/bundle.o: bundle.S $(BUNDLE)
	@mkdir -p $(B)
	@echo AS $<; $(CROSS)gcc $(CFLAGS) -DBUNDLE_FILE='"$(abspath $(BUNDLE))"' -c $< -o $@
$(B)/inst.elf: $(OBJS) link.ld
	@echo LD $@; $(CROSS)gcc $(CFLAGS) -nostdlib -Wl,--gc-sections -Wl,-T,link.ld -Wl,-Map,$(B)/inst.map -o $@ $(OBJS) -lgcc
$(B)/inst.bin: $(B)/inst.elf
	$(CROSS)objcopy -O binary $< $@
	$(CROSS)size $<
	$(CROSS)nm -n $< > $(B)/inst.sym
clean:
	rm -rf $(B)
.PHONY: all clean
