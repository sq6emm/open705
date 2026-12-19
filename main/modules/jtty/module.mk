# module JTTY (docs/MODULES.md): the JTTY receiver core (main/digi/src/modes/jttydec.c, jttytbcc.c, jttymsg.c) and the digi library's
# maths it uses. The library's glue digi_jtty.c stays resident (period engine) and calls the core through digi_jtty_core().
MOD_jtty_SRCS   := ../modules/jtty/jtty_mod.c ../digi/src/modes/jttydec.c ../digi/src/modes/jttytbcc.c ../digi/src/modes/jttymsg.c ../digi/src/core/digi_math.c ../digi/src/core/digi_fft.c
MOD_jtty_CFLAGS := $(DIGIBASE) $(DIGIOWNW) -isystem ../digi/tools/arm_compat -I../digi/include -I../digi/src/core -I../digi/src/modes -I../modules/jtty
