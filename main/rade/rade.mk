# open705 - how the vendored RADE code (main/rade: rade_c + the Opus 1.6.1 vocoders, main/rade/PROVENANCE.md) is built for the target.
# Paths from main/firmware (included by main/modules/radeb/module.mk). Flags: the firmware's float set (main/firmware/Makefile DIGIBASE,
# main/codec2/codec2.mk): softfp + NEON (dnn/vec.h picks vec_neon.h), -O2, VFPv3 (no FMA), -ffp-contract=off, -w (upstream code as it
# is); the codec2 port's freestanding headers, libm and run-time (main/codec2/port); USE_WEIGHTS_FILE = no compiled-in weight tables
# (the benchmark builds its arrays from the shapes in main/rade/gen).
# 20261225 (phase 2): + the V2 receiver / transmitter (rade_rx_v2.c, rade_tx_v2.c, rade_v2_ofdm.c, rade_sync.c) and the mini-FARGAN
# (main/rade/mini). rade_c's V2 receiver / transmitter take their weights from the compiled-in tables radedecv2_arrays / radesync_arrays /
# radeencv2_arrays; with -D they read through pointers the caller sets (port/rade_rt.c o705_*_w) - upstream's files stay unchanged.
RADE_DIR   := ../rade
C2P        := ../codec2/port
RADE_WDEFS := -Dradedecv2_arrays='(*o705_radedecv2_w)' -Dradesync_arrays='(*o705_radesync_w)' -Dradeencv2_arrays='(*o705_radeencv2_w)'
RADE_FLAGS := -mcpu=cortex-a9 -marm -mno-unaligned-access -g -ffreestanding -fno-tree-loop-distribute-patterns -ffunction-sections -fdata-sections \
              -mfpu=neon-vfpv3 -mfloat-abi=softfp -O2 -fbuiltin -fno-math-errno -ffp-contract=off -std=gnu11 -w \
              -isystem $(C2P)/include -I$(RADE_DIR)/port -I$(C2P) -I$(RADE_DIR)/opus/include -I$(RADE_DIR)/opus/celt -I$(RADE_DIR)/opus/dnn \
              -I$(RADE_DIR)/rade_c/src -I$(RADE_DIR)/gen -I$(RADE_DIR)/mini -DHAVE_CONFIG_H -include $(RADE_DIR)/port/config.h -DUSE_WEIGHTS_FILE \
              $(RADE_WDEFS)
RADE_SRCS  := $(addprefix $(RADE_DIR)/rade_c/src/,rade_acq.c rade_bpf.c rade_dec.c rade_dec_v2.c rade_dsp.c rade_enc.c rade_enc_v2.c rade_ofdm.c \
                rade_rx_v2.c rade_tx_v2.c rade_v2_ofdm.c rade_sync.c) \
              $(addprefix $(RADE_DIR)/opus/dnn/,burg.c fargan.c freq.c lpcnet_enc.c lpcnet_tables.c nnet.c nnet_default.c parse_lpcnet_weights.c pitchdnn.c) \
              $(addprefix $(RADE_DIR)/opus/celt/,celt_lpc.c entcode.c kiss_fft.c mathops.c pitch.c) \
              $(addprefix $(RADE_DIR)/gen/,fargan_shapes.c pitchdnn_shapes.c radedec_shapes.c radeenc_shapes.c radedec_v2_shapes.c radeenc_v2_shapes.c radesync_shapes.c) \
              $(RADE_DIR)/mini/fargan_mini.c $(RADE_DIR)/mini/fargan_mini_blob.S \
              $(RADE_DIR)/port/rade_rt.c $(C2P)/c2_port.c $(sort $(wildcard $(C2P)/libm/*.c)) \
              $(addprefix $(C2P)/glibc/,s_sinf.c s_cosf.c s_sincosf_data.c e_exp10f.c e_log10f.c e_atan2f.c s_atanf.c e_acosf.c)
RADE_FILEFLAGS = $(if $(findstring port/libm/,$<),-I$(C2P)/libm) \
                 $(if $(findstring port/glibc/,$<),-include $(C2P)/glibc/glibc_shim.h -I$(C2P)/glibc/inc -I$(C2P)/glibc)
# 20261225 (phase 2): the product's RADE V2 (module RADE, main/modules/rade): the V2 receiver / transmitter, the mini-FARGAN, the LPCNet
# feature analysis with its pitch DNN, the network layers; no V1, no full FARGAN, no shape tables beyond the init functions they carry
RADE2_SRCS := $(addprefix $(RADE_DIR)/rade_c/src/,rade_bpf.c rade_dec_v2.c rade_dsp.c rade_enc_v2.c rade_rx_v2.c rade_tx_v2.c rade_v2_ofdm.c rade_sync.c) \
              $(addprefix $(RADE_DIR)/opus/dnn/,burg.c freq.c lpcnet_enc.c lpcnet_tables.c nnet.c nnet_default.c parse_lpcnet_weights.c pitchdnn.c) \
              $(addprefix $(RADE_DIR)/opus/celt/,celt_lpc.c entcode.c kiss_fft.c mathops.c pitch.c) \
              $(addprefix $(RADE_DIR)/gen/,pitchdnn_shapes.c radedec_v2_shapes.c radeenc_v2_shapes.c radesync_shapes.c) \
              $(RADE_DIR)/mini/fargan_mini.c $(RADE_DIR)/mini/fargan_mini_blob.S \
              $(RADE_DIR)/port/rade_rt.c $(C2P)/c2_port.c $(sort $(wildcard $(C2P)/libm/*.c)) \
              $(addprefix $(C2P)/glibc/,s_sinf.c s_cosf.c s_sincosf_data.c e_exp10f.c e_log10f.c e_atan2f.c s_atanf.c e_acosf.c)
