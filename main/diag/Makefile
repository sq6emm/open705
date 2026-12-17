# open705 diagnostic firmware (firmware-main at 0x20100000). Run via scripts/build_diag.sh (Docker).
# Reused UNCHANGED from the tree (the bootloader's own sources, never edited for this image):
# main/bootloader/core/{util,sha256,sdhi,diskio}.c, main/bootloader/core/fatfs, main/bootloader/core/{hw,fsg}.h, main/bootloader/core/include, main/bootloader/core/usb/usb0.h,
# main/probes/common/{lcd,rails}.c, main/probes/panel/touch.c, and the probe headers.
# Diagnostics' own variants of two service-image files live in lib/ (see lib/README.md): lib/svc.h (the
# declarations this image is written against) and lib/usb0.c (USB console, by inclusion in con_inc.c).
# -Ilib comes first, so "svc.h" in the diag sources and in the probe sources is lib/svc.h.
# Hardware drivers shared with the product firmware live in ../drivers (moved there from main/diag/ in milestone M0,
# docs/PRODUCT_FW_PLAN.md 1.2). They are compiled here exactly as before: same flags, same include order
# (-I../drivers right after -Ilib, ../drivers right after . in VPATH: main/drivers/subcpu.c wins over main/probes/common/subcpu.c),
# and the object list is sorted by file name across main/diag/ and main/drivers/, so the link order is the one of the
# single-directory tree (proof: build_diag.sh with forced ids gives the same md5 before and after the move).
CROSS ?= arm-none-eabi-
B     ?= ../../build/diag
BUILD_ID ?= unknown
OWN   := $(sort $(notdir $(wildcard *.c ../drivers/*.c)))
SVC   := ../bootloader/core/util.c ../bootloader/core/sha256.c ../bootloader/core/sdhi.c ../bootloader/core/diskio.c ../bootloader/core/fatfs/ff.c ../bootloader/core/fatfs/ffunicode.c
PRB   := ../probes/common/lcd.c ../probes/common/rails.c ../probes/panel/touch.c
SRCS  := $(OWN) $(SVC) $(PRB)
OBJS  := $(patsubst %.c,$(B)/%.o,$(notdir $(SRCS))) $(B)/start.o
VPATH := . ../drivers ../bootloader/core ../bootloader/core/fatfs ../probes/common ../probes/panel
CFLAGS := -mcpu=cortex-a9 -marm -mfloat-abi=soft -mno-unaligned-access -Os -g -ffreestanding -fno-builtin -fno-tree-loop-distribute-patterns \
          -ffunction-sections -fdata-sections -Wall -Wextra -Wshadow -Werror=implicit-function-declaration -Werror=incompatible-pointer-types \
          -I. -Ilib -I../drivers -I../bootloader/core/include -I../bootloader/core -I../bootloader/core/usb -I../probes/common -I../probes/panel -I../probes/dsp_common -I../probes/audio_common \
          -Wno-builtin-macro-redefined -D__DATE__='"src"' -D__TIME__='"$(BUILD_ID)"' -I$(B) -I../../build/fonts $(DIAG_DEFS)
# DIAG_DEFS: -DICOM_CODE for the emulation build (build_diag.sh default); empty for the radio-shipped image (DIAG_SHIP=1)
all: $(B)/diag.bin
# the open sub-CPU diagnostic firmware (sub flash 0x2000..0xFFFF), embedded for `subflash diag`: C array from the checked-in binary
$(B)/sub_diag_image.h: sub_diag_image.bin ../../tools/bin2c.py
	@mkdir -p $(B)
	@echo GEN $@; python3 ../../tools/bin2c.py sub_diag_image.bin sub_diag_image > $@
# the built-in UI layouts and themes (0.8I, docs/UI_LAYOUT_FORMAT.md): the same text files the SD card may carry, as C strings
$(B)/ui_builtin.h: $(wildcard ui/*.LAY ui/*.PAL) ../../tools/lay2c.py
	@mkdir -p $(B)
	@echo GEN $@; python3 ../../tools/lay2c.py $(sort $(wildcard ui/*.LAY ui/*.PAL)) > $@
$(B)/%.o: %.c $(wildcard *.h lib/* ../drivers/*.h) $(B)/sub_diag_image.h $(B)/ui_builtin.h
	@mkdir -p $(B)
	@echo CC $<; $(CROSS)gcc $(CFLAGS) $(if $(findstring fatfs,$<),-Wno-unused-parameter) -c $< -o $@
$(B)/start.o: start.S
	@mkdir -p $(B)
	@echo AS $<; $(CROSS)gcc $(CFLAGS) -c $< -o $@
$(B)/diag.elf: $(OBJS) link.ld
	@echo LD $@; $(CROSS)gcc $(CFLAGS) -nostdlib -Wl,--gc-sections -Wl,-T,link.ld -Wl,-Map,$(B)/diag.map -o $@ $(OBJS) -lgcc
$(B)/diag.bin: $(B)/diag.elf
	$(CROSS)objcopy -O binary $< $@
	$(CROSS)size $<
	$(CROSS)nm -n $< > $(B)/diag.sym
clean:
	rm -rf $(B)
