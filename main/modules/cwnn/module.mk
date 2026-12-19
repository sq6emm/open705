# module CWNN (docs/MODULES.md): the neural CW reader. Paths from main/firmware; flags as the digi library (softfp + NEON).
MOD_cwnn_SRCS   := ../modules/cwnn/cwnn_mod.c ../modules/cwnn/cwnn.c ../modules/cwnn/cwnn_net.c ../modules/cwnn/cwnn_w.c
MOD_cwnn_CFLAGS := $(DIGIBASE) $(DIGIOWNW) -isystem ../digi/tools/arm_compat -I../digi/include -I../modules/cwnn
