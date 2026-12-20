# module DVBS (docs/MODULES.md 7, docs/DATV_VIDEO.md): the DVB-S receiver main/datv/dvbs_rx.c + dvbs_fec.c (NEON, softfp, freestanding:
# its own sine / arctangent / logarithm), built with the digi library's flags as before (20261220: it was resident until v65).
# Paths from main/firmware; DIGIBASE comes from the firmware Makefile.
MOD_dvbs_SRCS   := ../datv/dvbs_rx.c ../datv/dvbs_fec.c ../modules/dvbs/dvbs_mod.c
MOD_dvbs_CFLAGS := $(DIGIBASE) -isystem ../digi/tools/arm_compat -I../datv -I../modules/dvbs
