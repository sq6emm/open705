# module RADEB (docs/FREEDV_RADE.md, docs/MODULES.md): the RADE cost benchmark for the radio - the vendored rade_c + Opus vocoders
# (main/rade/rade.mk: sources, flags) + radeb.c. Paths from main/firmware.
include ../rade/rade.mk
MOD_radeb_SRCS      := $(RADE_SRCS) ../modules/radeb/radeb.c
MOD_radeb_CFLAGS    := $(RADE_FLAGS) -I../modules/radeb
MOD_radeb_FILEFLAGS  = $(RADE_FILEFLAGS)
