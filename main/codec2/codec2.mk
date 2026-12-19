# open705 - how the codec2 port (main/codec2, docs/FREEDV.md) is built for the target. Included by main/firmware/Makefile; the
# harness build (test/arm/build.sh) reads the same variables with `make -f codec2.mk print-...`. Set C2DIR before including.
# Flags: the firmware's softfp + NEON set of main/digi (INTEGRATION.md 1: VFPv3-D32 + NEON, never vfpv4 / fma, -ffp-contract=off)
# + -fcx-limited-range (complex multiply / divide inline: the nofp libgcc's __mulsc3 would be soft-float) + -w (upstream code
# as it is). Modes: FreeDV 700D, 700E, 1600 only (codec2 700C + 1300); every other mode compiled out by upstream's own switches.
# ldpc_codes.c alone gets -D__EMBEDDED__: upstream's table of the two short 700D / 700E codes instead of all twelve (nothing
# else in that file depends on it; the rest is built WITHOUT __EMBEDDED__, which would cut the LDPC iterations to 10).
C2_VERSION := 1.3.0
C2_DEFS  := -DFREEDV_MODE_EN_DEFAULT=0 -DFREEDV_MODE_700D_EN=1 -DFREEDV_MODE_700E_EN=1 -DFREEDV_MODE_1600_EN=1 \
            -DCODEC2_MODE_EN_DEFAULT=0 -DCODEC2_MODE_700C_EN=1 -DCODEC2_MODE_1300_EN=1 -DGIT_HASH='"$(C2_VERSION)"' -D_GNU_SOURCE=1
C2_FLAGS := -mcpu=cortex-a9 -marm -mno-unaligned-access -g -ffreestanding -fno-tree-loop-distribute-patterns -ffunction-sections -fdata-sections \
            -mfpu=neon-vfpv3 -mfloat-abi=softfp -O2 -fbuiltin -fno-math-errno -ffp-contract=off -fcx-limited-range -std=gnu11 -w \
            -isystem $(C2DIR)/port/include -I$(C2DIR)/src -I$(C2DIR)/gen -I$(C2DIR)/port $(C2_DEFS)
C2_SRCS  := $(addprefix $(C2DIR)/,$(shell cat $(C2DIR)/SOURCES)) $(C2DIR)/port/c2_port.c $(C2DIR)/port/c2_cplx.c $(sort $(wildcard $(C2DIR)/port/libm/*.c)) \
            $(addprefix $(C2DIR)/port/glibc/,s_sinf.c s_cosf.c s_sincosf_data.c e_exp10f.c e_log10f.c e_atan2f.c s_atanf.c e_acosf.c)
C2_FILEFLAGS = $(if $(findstring ldpc_codes.c,$<),-D__EMBEDDED__) $(if $(findstring port/libm/,$<),-I$(C2DIR)/port/libm) \
               $(if $(findstring port/glibc/,$<),-include $(C2DIR)/port/glibc/glibc_shim.h -I$(C2DIR)/port/glibc/inc -I$(C2DIR)/port/glibc)
print-%:
	@echo '$($*)'
