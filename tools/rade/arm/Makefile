# open705 - RADE feasibility harness for the Cortex-A9 (docs/FREEDV_RADE.md). Docker only (svc705-tools:1), via tools/rade/arm.sh:
#   make -C tools/rade/arm RADE=<rade_c checkout> OPUS=<opus-1.6.1 tree> B=<build dir> V=1|2
# Flags = the firmware's float set (main/firmware/Makefile DIGIBASE / main/codec2/codec2.mk): softfp + NEON, -O2, no FMA, no contraction.
CROSS ?= arm-none-eabi-
V     ?= 1
B     ?= /out/v$(V)
OPT   ?= -O2
C2DIR := ../../../main/codec2
D     := $(OPUS)/dnn
# 20261225 (phase 2): MINI=<dir of tools/rade/fargan_q8.py convert> = the mini-FARGAN of ezDV PR #62 instead of Opus's (its compiled-in
# arrays fargan_mini_data.c; its sizes header force-included everywhere, include guard FARGAN_DATA_H = Opus's header skipped)
MINI  ?=
FARGAN_DATA := $(if $(MINI),$(MINI)/fargan_mini_data.c,$(D)/fargan_data.c)
FLAGS := -mcpu=cortex-a9 -marm -mno-unaligned-access -g -ffreestanding -fno-tree-loop-distribute-patterns -ffunction-sections -fdata-sections \
         -mfpu=neon-vfpv3 -mfloat-abi=softfp $(OPT) -fbuiltin -fno-math-errno -ffp-contract=off -std=gnu11 -w \
         -isystem $(C2DIR)/port/include -I. -I$(C2DIR)/port -I$(OPUS)/include -I$(OPUS)/celt -I$(OPUS)/silk -I$(D) \
         -DHAVE_CONFIG_H -include config.h $(if $(MINI),-I$(MINI) -include $(MINI)/fargan_mini_data.h) $(if $(filter 2,$(V)),-DRADE_V2) $(EXTRA)
RSRC_1 := rade_tx.c rade_rx.c rade_enc.c rade_dec.c rade_ofdm.c rade_acq.c rade_dsp.c rade_bpf.c rade_enc_data.c rade_dec_data.c
RSRC_2 := rade_tx_v2.c rade_rx_v2.c rade_enc_v2.c rade_dec_v2.c rade_v2_ofdm.c rade_sync.c rade_dsp.c rade_bpf.c rade_enc_v2_data.c rade_dec_v2_data.c rade_sync_data.c
RSRC   := $(addprefix $(RADE)/src/,$(RSRC_$(V)) kiss_fft.c kiss_fftr.c)
OSRC   := $(B)/nnet_rade.c $(FARGAN_DATA) $(addprefix $(D)/,nnet_default.c parse_lpcnet_weights.c fargan.c lpcnet_enc.c lpcnet_tables.c pitchdnn.c pitchdnn_data.c burg.c freq.c) \
          $(addprefix $(OPUS)/celt/,kiss_fft.c mathops.c pitch.c celt_lpc.c entcode.c)
PSRC   := $(C2DIR)/port/c2_port.c $(sort $(wildcard $(C2DIR)/port/libm/*.c)) \
          $(addprefix $(C2DIR)/port/glibc/,s_sinf.c s_cosf.c s_sincosf_data.c e_exp10f.c e_log10f.c e_atan2f.c s_atanf.c e_acosf.c) extra.c harness.c
objname = $(B)/$(subst /,_,$(subst ..,,$(1))).o
ALL    := $(RSRC) $(OSRC) $(PSRC)
OBJS   := $(foreach s,$(ALL),$(call objname,$(s)))
KISSREN := -Dkiss_fft_alloc=rkiss_fft_alloc -Dkiss_fft=rkiss_fft -Dkiss_fft_stride=rkiss_fft_stride -Dkiss_fft_cleanup=rkiss_fft_cleanup \
           -Dkiss_fft_next_fast_size=rkiss_fft_next_fast_size -Dkiss_fftr_alloc=rkiss_fftr_alloc -Dkiss_fftr=rkiss_fftr -Dkiss_fftri=rkiss_fftri
xflags = $(if $(findstring port/libm/,$(1)),-I$(C2DIR)/port/libm) \
         $(if $(findstring port/glibc/,$(1)),-include $(C2DIR)/port/glibc/glibc_shim.h -I$(C2DIR)/port/glibc/inc -I$(C2DIR)/port/glibc) \
         $(if $(findstring $(RADE)/src/,$(1)),-iquote $(RADE)/src -I$(RADE)/src $(KISSREN),$(if $(findstring harness.c,$(1)),-I$(RADE)/src))
all: $(B)/rade_arm.bin
define rule
$(call objname,$(1)): $(1) config.h harness.c
	@mkdir -p $(B)
	@$(CROSS)gcc $(FLAGS) $(call xflags,$(1)) -c $(1) -o $(call objname,$(1))
endef
$(foreach s,$(ALL),$(eval $(call rule,$(s))))
$(B)/rade_arm.elf: $(OBJS) link.ld
	@$(CROSS)gcc $(FLAGS) -nostdlib -Wl,--gc-sections -Wl,-T,link.ld -Wl,-Map,$(B)/rade_arm.map -o $@ $(OBJS) -lgcc
	@if $(CROSS)nm -u $@ | grep -q .; then echo "UNDEFINED:"; $(CROSS)nm -u $@; exit 1; fi
$(B)/rade_arm.bin: $(B)/rade_arm.elf
	@$(CROSS)objcopy -O binary $< $@
	@$(CROSS)nm -n -S $< > $(B)/rade_arm.sym
	@$(CROSS)size -A $< | grep -E "text|data|bss|Total"
# rade_c's cmake/PatchOpus.cmake, the same edit: MAX_CONV_INPUTS_ALL 2048 in dnn/nnet.c (V1's conv5 takes 1408 inputs, V2's 1792;
# Opus 1.6.1 sizes the scratch for 1024). The upstream tree stays untouched (mounted read-only); the patched copy is built.
$(B)/nnet_rade.c: $(D)/nnet.c
	@mkdir -p $(B)
	@sed 's|^#define MAX_CONV_INPUTS_ALL .*|/* Raised for RADE (rade_c cmake/PatchOpus.cmake). */\n#define MAX_CONV_INPUTS_ALL 2048|' $< > $@
	@grep -q "MAX_CONV_INPUTS_ALL 2048" $@
