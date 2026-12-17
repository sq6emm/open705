# open705 release installer (firmware-main role). Built by tools/build_release.sh (Docker, svc705-tools image):
#   make -C inst B=../build/inst BUNDLE=../build/inst/bundle.bin INST_VERSION=<YYYYMMDDvNN> BUILD_ID=<id>
# Shared sources compiled unchanged: svc/{util,sdhi,diskio,sha256,flash}.c + svc/fatfs (the bootloader's own files),
# drv/{subcpu,subprog,subprog_hal_rza1}.c (sub-CPU link + updater), probes/common/lcd.c, fw/start.S (TX_BUILD=0),
# fw/rtcore/prshim.c (probe runtime for lcd.c / subcpu.c).
CROSS ?= arm-none-eabi-
B     ?= ../build/inst
BUNDLE ?= $(B)/bundle.bin
INST_VERSION ?= unversioned
BUILD_ID ?= unknown
SRCS  := main.c policy.c ../svc/util.c ../svc/sdhi.c ../svc/diskio.c ../svc/sha256.c ../svc/flash.c ../svc/fatfs/ff.c ../svc/fatfs/ffunicode.c \
         ../drv/subcpu.c ../drv/subprog.c ../drv/subprog_hal_rza1.c ../probes/common/lcd.c ../fw/rtcore/prshim.c
OBJS  := $(B)/start.o $(B)/bundle.o $(patsubst %.c,$(B)/%.o,$(notdir $(SRCS)))
VPATH := . ../svc ../svc/fatfs ../drv ../probes/common ../fw ../fw/rtcore
CFLAGS := -mcpu=cortex-a9 -marm -mfloat-abi=soft -mno-unaligned-access -Os -g -ffreestanding -fno-builtin -fno-tree-loop-distribute-patterns \
          -ffunction-sections -fdata-sections -Wall -Wextra -Wshadow -Werror=implicit-function-declaration -Werror=incompatible-pointer-types \
          -I. -I../drv -I../svc/include -I../svc -I../svc/usb -I../probes/common -DTX_BUILD=0 \
          -DINST_VERSION='"$(INST_VERSION)"' -DINST_BUILD_ID='"$(BUILD_ID)"'
all: $(B)/inst.bin
$(B)/%.o: %.c $(wildcard *.h ../drv/*.h)
	@mkdir -p $(B)
	@echo CC $<; $(CROSS)gcc $(CFLAGS) $(if $(findstring fatfs,$<),-Wno-unused-parameter) -c $< -o $@
$(B)/start.o: ../fw/start.S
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
