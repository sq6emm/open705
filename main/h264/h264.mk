# main/h264/h264.mk - the H.264 decoder library (libh264.a): the vendored FFmpeg subset (main/h264/ffmpeg, SOURCES.txt) + the own
# glue (vdec.c, vlibc.c, vstubs.c, vcoro.S). Included by main/firmware/Makefile; H264_DIR = path of main/h264 from there, B = build dir.
# Built like the digi library: ARM, softfp + NEON, the firmware's soft-float objects call it through plain integer arguments.
H264_DIR  ?= ../h264
H264_FF   := $(H264_DIR)/ffmpeg
H264_LIST := $(shell cat $(H264_DIR)/SOURCES.txt)
H264_ARCH := -mcpu=cortex-a9 -marm -mno-unaligned-access -mfpu=neon-vfpv3 -mfloat-abi=softfp -mfp16-format=ieee -ffreestanding \
             -ffunction-sections -fdata-sections -fno-tree-loop-distribute-patterns -g
H264_INC  := -isystem $(H264_DIR)/compat -I$(H264_FF) -I$(H264_DIR)
# FFmpeg's own flags (configure, CONFIG_SMALL off): the hot files -O2, the rest -Os; warnings of the vendored code off
H264_FFCF := $(H264_ARCH) $(H264_INC) -std=c17 -DHAVE_AV_CONFIG_H -D_ISOC11_SOURCE -fomit-frame-pointer -fno-math-errno -fno-signed-zeros \
             -fno-tree-vectorize -w
H264_HOT  := libavcodec/h264_cabac.c libavcodec/h264_cavlc.c libavcodec/h264_mb.c libavcodec/h264_loopfilter.c libavcodec/h264_slice.c \
             libavcodec/cabac.c libavcodec/h264_direct.c libavcodec/h264dsp.c libavcodec/h264qpel.c libavcodec/h264pred.c libavcodec/h264chroma.c \
             libavcodec/h264idct.c libavcodec/videodsp.c libavcodec/startcode.c libavcodec/error_resilience.c
H264_OWNCF := $(H264_ARCH) -isystem $(H264_DIR)/compat -isystem $(H264_FF) -I$(H264_DIR) -std=gnu11 -O2 -Wall -Wextra -Wno-unused-parameter -DHAVE_AV_CONFIG_H
H264_FFOBJ := $(patsubst %,$(B)/h264/ff/%.o,$(basename $(H264_LIST)))
H264_OWN   := vdec vlibc vstubs vcoro vswitch
H264_OWNOBJ := $(patsubst %,$(B)/h264/%.o,$(H264_OWN))
H264_LIB   := $(B)/libh264.a

$(B)/h264/ff/%.o: $(H264_FF)/%.c
	@mkdir -p $(dir $@); echo CC $<; $(CROSS)gcc $(H264_FFCF) $(if $(filter $*.c,$(H264_HOT)),-O2,-Os) -c $< -o $@
$(B)/h264/ff/%.o: $(H264_FF)/%.S
	@mkdir -p $(dir $@); echo AS $<; $(CROSS)gcc $(H264_FFCF) -c $< -o $@
$(B)/h264/%.o: $(H264_DIR)/%.c $(wildcard $(H264_DIR)/*.h)
	@mkdir -p $(dir $@); echo CC $<; $(CROSS)gcc $(H264_OWNCF) -c $< -o $@
$(B)/h264/%.o: $(H264_DIR)/%.S
	@mkdir -p $(dir $@); echo AS $<; $(CROSS)gcc $(H264_OWNCF) -c $< -o $@
$(H264_LIB): $(H264_FFOBJ) $(H264_OWNOBJ)
	@rm -f $@; $(CROSS)ar rcs $@ $^
