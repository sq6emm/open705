# module JS8 (docs/MODULES.md): the JS8 decoder core (main/digi/src/modes/js8dec.c + js8msg.c, its tables js8_tab.h) and the digi
# library's maths it uses (digi_math.c, digi_fft.c). The library's glue digi_js8.c stays resident (period engine) and calls the core through
# digi_js8_core(). Paths from main/firmware; flags as the digi library (softfp + NEON).
MOD_js8_SRCS   := ../modules/js8/js8_mod.c ../digi/src/modes/js8dec.c ../digi/src/modes/js8msg.c ../digi/src/core/digi_math.c ../digi/src/core/digi_fft.c
MOD_js8_CFLAGS := $(DIGIBASE) $(DIGIOWNW) -isystem ../digi/tools/arm_compat -I../digi/include -I../digi/src/core -I../digi/src/modes -I../modules/js8
