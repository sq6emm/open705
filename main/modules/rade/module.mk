# module RADE (docs/RADE.md): the RADE V2 receiver + FARGAN (main/rade: vendored, BSD), the NEON weight kernel, the math of main/codec2/port.
RADE_DIR := ../rade
RADE_LM  := $(C2DIR)/port
MOD_rade_SRCS   := ../modules/rade/rade_mod.c ../modules/rade/rade_rt.c ../modules/rade/nnet_q8.c ../modules/rade/q8_layers_rx.c \
                   $(RADE_DIR)/opus_dnn/dnn/fargan.c $(RADE_DIR)/opus_dnn/dnn/nnet.c \
                   $(addprefix $(RADE_DIR)/rade_v2/,rade_bpf.c rade_dec_v2.c rade_dsp.c rade_rx_v2.c rade_sync.c rade_v2_ofdm.c) \
                   $(C2DIR)/src/kiss_fft.c $(sort $(wildcard $(RADE_LM)/libm/*.c)) \
                   $(addprefix $(RADE_LM)/glibc/,s_sinf.c s_cosf.c s_sincosf_data.c e_exp10f.c e_log10f.c e_atan2f.c s_atanf.c e_acosf.c)
MOD_rade_CFLAGS := -mcpu=cortex-a9 -marm -mno-unaligned-access -g -ffreestanding -fno-tree-loop-distribute-patterns -ffunction-sections -fdata-sections \
                   -mfpu=neon-vfpv3 -mfloat-abi=softfp -O3 -fbuiltin -fno-math-errno -ffp-contract=off -fcx-limited-range -std=gnu11 -w \
                   -isystem $(C2DIR)/port/include -I../modules/rade -DHAVE_CONFIG_H -fsingle-precision-constant
# the libm files as in codec2.mk; everything else: fast-math (NEON for the float loops) and the RADE include paths
MOD_rade_FILEFLAGS = $(if $(findstring port/,$<),$(if $(findstring port/libm/,$<),-I$(RADE_LM)/libm,-include $(RADE_LM)/glibc/glibc_shim.h -I$(RADE_LM)/glibc/inc -I$(RADE_LM)/glibc) -fno-single-precision-constant,\
                   -ffast-math -fno-finite-math-only $(if $(findstring opus_dnn/,$<)$(findstring nnet_q8,$<),,-I$(RADE_DIR)/rade_v2) \
                   -I$(RADE_DIR)/opus_dnn -I$(RADE_DIR)/opus_dnn/include -I$(RADE_DIR)/opus_dnn/celt -I$(RADE_DIR)/opus_dnn/dnn -I$(RADE_DIR)/opus -I$(RADE_DIR)/opus/celt)
