# open705 - how the vendored RADE code (main/rade: rade_c + the Opus 1.6.1 vocoders, main/rade/PROVENANCE.md) is built for the target.
# Paths from main/firmware (included by main/modules/radeb/module.mk). Flags: the firmware's float set (main/firmware/Makefile DIGIBASE,
# main/codec2/codec2.mk): softfp + NEON (dnn/vec.h picks vec_neon.h), -O2, VFPv3 (no FMA), -ffp-contract=off, -w (upstream code as it
# is); the codec2 port's freestanding headers, libm and run-time (main/codec2/port); USE_WEIGHTS_FILE = no compiled-in weight tables
# (the benchmark builds its arrays from the shapes in main/rade/gen).
RADE_DIR   := ../rade
C2P        := ../codec2/port
RADE_FLAGS := -mcpu=cortex-a9 -marm -mno-unaligned-access -g -ffreestanding -fno-tree-loop-distribute-patterns -ffunction-sections -fdata-sections \
              -mfpu=neon-vfpv3 -mfloat-abi=softfp -O2 -fbuiltin -fno-math-errno -ffp-contract=off -std=gnu11 -w \
              -isystem $(C2P)/include -I$(RADE_DIR)/port -I$(C2P) -I$(RADE_DIR)/opus/include -I$(RADE_DIR)/opus/celt -I$(RADE_DIR)/opus/dnn \
              -I$(RADE_DIR)/rade_c/src -I$(RADE_DIR)/gen -DHAVE_CONFIG_H -include $(RADE_DIR)/port/config.h -DUSE_WEIGHTS_FILE
RADE_SRCS  := $(addprefix $(RADE_DIR)/rade_c/src/,rade_acq.c rade_bpf.c rade_dec.c rade_dec_v2.c rade_dsp.c rade_enc.c rade_enc_v2.c rade_ofdm.c) \
              $(addprefix $(RADE_DIR)/opus/dnn/,burg.c fargan.c freq.c lpcnet_enc.c lpcnet_tables.c nnet.c nnet_default.c parse_lpcnet_weights.c pitchdnn.c) \
              $(addprefix $(RADE_DIR)/opus/celt/,celt_lpc.c entcode.c kiss_fft.c mathops.c pitch.c) \
              $(addprefix $(RADE_DIR)/gen/,fargan_shapes.c pitchdnn_shapes.c radedec_shapes.c radeenc_shapes.c radedec_v2_shapes.c radeenc_v2_shapes.c) \
              $(RADE_DIR)/port/rade_rt.c $(C2P)/c2_port.c $(sort $(wildcard $(C2P)/libm/*.c)) \
              $(addprefix $(C2P)/glibc/,s_sinf.c s_cosf.c s_sincosf_data.c e_exp10f.c e_log10f.c e_atan2f.c s_atanf.c e_acosf.c)
RADE_FILEFLAGS = $(if $(findstring port/libm/,$<),-I$(C2P)/libm) \
                 $(if $(findstring port/glibc/,$<),-include $(C2P)/glibc/glibc_shim.h -I$(C2P)/glibc/inc -I$(C2P)/glibc)
