# module FDV (docs/MODULES.md, docs/FREEDV.md): the codec2 port (main/codec2/codec2.mk: sources, flags, per-file flags) + the engine.
# Paths from main/firmware; included after codec2.mk.
MOD_fdv_SRCS      := $(C2_SRCS) ../modules/fdv/fdv_eng.c ../modules/fdv/fdv_mod.c
MOD_fdv_CFLAGS    := $(C2_FLAGS) -I../modules/fdv
MOD_fdv_FILEFLAGS  = $(C2_FILEFLAGS)
