# main/h264/h264.mk - the DATV video module (vdm.h) and its firmware side. Included by main/firmware/Makefile with H264_DIR = path of
# main/h264 from there, B = the build directory, CROSS = the toolchain prefix.
#   $(VDM_OBJ)    vdmdata.o: the module, linked at VDM_BASE (vdm.ld), compressed (tools/zpack.py), as data in the firmware image
#   $(VCORO_OBJS) vcoro.o vswitch.o: the coroutine the firmware runs the decoder in
# Module = the vendored FFmpeg subset (ffmpeg/, SOURCES.txt) + vdec.c vdraw.c vlibc.c vlibc_str.c vstubs.c vdm_entry.c, ARM softfp + NEON
# like the digi library; it links on its own (-nostdlib, libgcc only) and calls nothing in the firmware.
H264_DIR  ?= ../h264
H264_FF   := $(H264_DIR)/ffmpeg
H264_LIST := $(shell cat $(H264_DIR)/SOURCES.txt)
H264_ARCH := -mcpu=cortex-a9 -marm -mno-unaligned-access -mfpu=neon-vfpv3 -mfloat-abi=softfp -mfp16-format=ieee -ffreestanding \
             -ffunction-sections -fdata-sections -fno-tree-loop-distribute-patterns -g
H264_INC  := -isystem $(H264_DIR)/compat -I$(H264_FF) -I$(H264_DIR)
# FFmpeg's own flags (as its configure sets them): the decoding hot path -O2, the rest -Os; the vendored code's warnings off
H264_FFCF := $(H264_ARCH) $(H264_INC) -std=c17 -DHAVE_AV_CONFIG_H -D_ISOC11_SOURCE -fomit-frame-pointer -fno-math-errno -fno-signed-zeros \
             -fno-tree-vectorize -w -MMD -MP
H264_HOT  := libavcodec/h264_cabac.c libavcodec/h264_cavlc.c libavcodec/h264_mb.c libavcodec/h264_loopfilter.c libavcodec/h264_slice.c \
             libavcodec/cabac.c libavcodec/h264_direct.c libavcodec/h264dsp.c libavcodec/h264qpel.c libavcodec/h264pred.c libavcodec/h264chroma.c \
             libavcodec/h264idct.c libavcodec/videodsp.c libavcodec/startcode.c libavcodec/error_resilience.c libavcodec/h264_refs.c
H264_OWNCF := $(H264_ARCH) -isystem $(H264_DIR)/compat -isystem $(H264_FF) -I$(H264_DIR) -std=gnu11 -O2 -Wall -Wextra -Wno-unused-parameter -DHAVE_AV_CONFIG_H -MMD -MP
H264_FFOBJ := $(patsubst %,$(B)/h264/ff/%.o,$(basename $(H264_LIST)))
VDM_OWNOBJ := $(patsubst %,$(B)/h264/%.o,vdm_entry vdec vdraw vlibc vlibc_str vstubs)
VCORO_OBJS := $(B)/h264/vcoro.o $(B)/h264/vswitch.o
VDM_OBJ    := $(B)/h264/vdmdata.o

$(B)/h264/ff/%.o: $(H264_FF)/%.c
	@mkdir -p $(dir $@); echo CC $<; $(CROSS)gcc $(H264_FFCF) $(if $(filter $*.c,$(H264_HOT)),-O2,-Os) -c $< -o $@
$(B)/h264/ff/%.o: $(H264_FF)/%.S
	@mkdir -p $(dir $@); echo AS $<; $(CROSS)gcc $(H264_FFCF) -c $< -o $@
$(B)/h264/%.o: $(H264_DIR)/%.c $(wildcard $(H264_DIR)/*.h)
	@mkdir -p $(dir $@); echo CC $<; $(CROSS)gcc $(H264_OWNCF) -c $< -o $@
$(B)/h264/vswitch.o: $(H264_DIR)/vswitch.S
	@mkdir -p $(dir $@); echo AS $<; $(CROSS)gcc $(H264_OWNCF) -c $< -o $@
$(B)/h264/vdm.elf: $(H264_FFOBJ) $(VDM_OWNOBJ) $(H264_DIR)/vdm.ld
	@echo LD $@; $(CROSS)gcc $(H264_ARCH) -nostdlib -Wl,--gc-sections -Wl,-T,$(H264_DIR)/vdm.ld -Wl,-Map,$(B)/h264/vdm.map -o $@ \
	  $(VDM_OWNOBJ) -Wl,--start-group $(H264_FFOBJ) -Wl,--end-group -lgcc
	@if $(CROSS)readelf -S $@ | grep -q init_array; then echo "vdm: constructors are not run by the loader"; exit 1; fi
$(B)/h264/vdm.bin: $(B)/h264/vdm.elf
	@$(CROSS)objcopy -O binary -j .head -j .text -j .ARM.exidx -j .data $< $@
	@$(CROSS)size $<
$(B)/h264/vdm.z: $(B)/h264/vdm.bin $(H264_DIR)/tools/zpack.py
	@python3 $(H264_DIR)/tools/zpack.py $< $@
$(VDM_OBJ): $(H264_DIR)/vdmdata.S $(B)/h264/vdm.z
	@echo AS $<; $(CROSS)gcc $(H264_OWNCF) -I$(B)/h264 -c $< -o $@
-include $(H264_FFOBJ:.o=.d) $(VDM_OWNOBJ:.o=.d) $(VCORO_OBJS:.o=.d)
