# module RADE (docs/FREEDV_RADE.md section 12, docs/MODULES.md): FreeDV RADE V2 for the FreeDV mode - the vendored rade_c V2 receiver /
# transmitter + the mini-FARGAN + the LPCNet analysis (main/rade/rade.mk RADE2_SRCS) + the engine rade_eng.c (the FDV export table).
# Its small weights are in the image (rade_w.S: frame sync, pitch DNN; the mini-FARGAN in fargan_mini_blob.S); the decoder's and the
# encoder's (1.9 / 1.2 MB, more than the module arena) are data entries of the module directory, RADEDEC / RADEENC, that the engine
# copies into the decoder arena itself and checks against the SHA-256 compiled in (rade_wsha.h, made from the same files).
# Paths from main/firmware.
MOD_rade_SRCS      := $(RADE2_SRCS) ../modules/rade/rade_eng.c ../modules/rade/rade_w.S ../bootloader/core/sha256.c
MOD_rade_CFLAGS    := $(RADE_FLAGS) -I../modules/rade -I../modules/fdv -I../codec2/port -I../bootloader/core -I../bootloader/core/include -I$(B)/mod/rade
MOD_rade_FILEFLAGS  = $(RADE_FILEFLAGS)
MOD_rade_DATA      := RADEDEC=../rade/weights/radedec_v2.bin RADEENC=../rade/weights/radeenc_v2.bin
$(B)/mod/rade/rade_wsha.h: ../rade/weights/radedec_v2.bin ../rade/weights/radeenc_v2.bin ../../tools/mkmod.py
	@mkdir -p $(dir $@); python3 ../../tools/mkmod.py sha-h $@ $(MOD_rade_DATA)
$(B)/mod/rade/modules/rade/rade_eng.o: $(B)/mod/rade/rade_wsha.h
