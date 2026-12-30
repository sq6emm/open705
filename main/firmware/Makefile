# open705 product firmware (firmware-main at 0x20100000). Run via scripts/build_fw.sh (Docker).
# Shared sources, compiled unchanged: ../drivers (drivers moved out of main/diag/ in M0), main/bootloader/core/{util,sdhi,diskio}.c + main/bootloader/core/fatfs
# (the bootloader's own files: main/bootloader/core/ is never edited - its build id), main/probes/common/lcd.c.
# Layers (docs/PRODUCT_FW_PLAN.md 1.1): rtcore/ = the only code that touches hardware, app/ = operator application,
# api/ = o705api.h + the in-chip rings (ring.c, api.c). `boundary` fails the build when app/ reaches past api/.
CROSS ?= arm-none-eabi-
B     ?= ../../build/fw
BUILD_ID ?= unknown
FW_VERSION ?= 20261213v18
# EEP_WRITE_ENABLE = 1: the settings store writes block S of the EEPROM (only when the coordinator enables it; emulator builds)
EEP_WRITE_ENABLE ?= 0
# TX_BUILD = 1: the transmitter (M2, rtcore/tx.c + the 1 kHz tick) and the transmit pair OWN18T + 25S (25Q until 20261217v03; 25S from 20261217v09, 25O until 20261216v06, 25M until 20261216v04, 25K until 20261216v01, 25I until 20261215v06, 25G until 20261215v05, 25E until 20261215v03, 25C until 20261215v02, 25A until 20261215v01, 23Y until v22, 23W until v21, 23U until v20, 23S until v19, 23Q until v18, 23O until v17, 23K until v15, 23J until v11) built in; 0 = M1 behaviour
TX_BUILD ?= 1
TOP   := main.c
RT    := rtcore/plat.c rtcore/log.c rtcore/boot.c rtcore/fault.c rtcore/power.c rtcore/hmi.c rtcore/sd.c rtcore/sdput.c rtcore/prshim.c rtcore/rtcore.c rtcore/rx.c rtcore/rfpath.c rtcore/cal.c rtcore/images.c rtcore/drvglue.c rtcore/eepcfg.c rtcore/console.c rtcore/usbcon.c rtcore/panel.c rtcore/cw.c rtcore/cw_keyer.c rtcore/tx.c rtcore/tx_tab.c rtcore/tick.c rtcore/dvdsp.c rtcore/ref.c rtcore/mickey.c
APP   := app/home.c app/gfx.c app/fmt.c app/aa.c app/font.c app/meter.c app/lay.c app/view.c app/input.c app/menu.c app/radio.c
API   := api/ring.c api/api.c
DRV   := ../drivers/refosc.c ../drivers/subcpu.c ../drivers/dspfpga.c ../drivers/ifdsp.c ../drivers/bootimg.c ../drivers/rf_bus.c ../drivers/i2c.c ../drivers/dsp_link_inc.c ../drivers/dsp_aud_inc.c
SVC   := ../bootloader/core/util.c ../bootloader/core/sdhi.c ../bootloader/core/diskio.c ../bootloader/core/fatfs/ff.c ../bootloader/core/fatfs/ffunicode.c ../bootloader/core/sha256.c ../installer/inflate.c
PRB   := ../probes/common/lcd.c ../probes/common/rails.c ../probes/panel/touch.c
# M3 (docs/M3_PLAN.md WP0): IQ stream, UTC, MMU (soft-float rtcore); main/firmware/dg glue + main/digi/ library built softfp + NEON (rules at the end)
RT    += rtcore/iq.c rtcore/iqw.c rtcore/datv.c rtcore/utc.c rtcore/mmu.c
# 20261219 (docs/DATV_VIDEO.md): the DATV picture player + the deflate decoder of the video module (main/h264/h264.mk: the module, the coroutine)
RT    += rtcore/vplay.c   # (20261220: the decoder is module H264 - its own deflate unpacker rtcore/inflate.c is gone: the module manager unpacks it)
APP   += app/dgview.c app/timesync.c app/xvtr.c app/cwview.c app/pmr.c app/datvview.c   # (20261219: pmr.c the PMR446 screen, FM tones; cwview.c the CW skimmer rows; 20261220: datvview.c DATV)
# M4 (docs/M4_PLAN.md, rtcore/ext.h): external API sessions + lease + TX ownership, CI-V engine (the USB composite: usbcon.c / usbcdc.c)
RT    += rtcore/extport.c rtcore/civ.c rtcore/usbcdc.c
# API 0.9 (20261218): split, RIT / dTX, XFC - the VFO pair beside the receiver (docs/API.md 19)
RT    += rtcore/vfo.c
# M4 WP-C: WLAN station + TCP port (rtcore/wlan.h; wlan_inc.c includes main/diag/m_wlan.c), settings MENU > WLAN (wlancfg.c, settings store)
RT    += rtcore/wlan_inc.c rtcore/wlansvc.c rtcore/wlancfg.c
# M4 BT: Bluetooth SPP data link = one CI-V session (rtcore/bt.h; bt_inc.c includes main/diag/m_bt.c), settings MENU > Bluetooth (btcfg.c, settings store)
RT    += rtcore/bt_inc.c rtcore/btsvc.c rtcore/btcfg.c
# 20261218: UTC sources - the GPS receiver (gps_inc.c includes main/diag/m_gps_nmea.c), the NTP client over the WLAN station (ntp.c); rtcore/utc.c is the selector
RT    += rtcore/gps_inc.c rtcore/ntp.c
# 20261220: the accelerometer KX123 (the MOTION / LEVEL screen; non-blocking RIIC2)
RT    += rtcore/accel.c
# 20261218: the spot reporter - the radio's own decodes to PSKReporter (UDP) and WSPRnet (HTTP) over the WLAN station
RT    += rtcore/spot.c rtcore/rbn.c rtcore/tone.c          # (20261219: rbn.c the RBN telnet port of the CW skimmer, docs/RBN.md)
# 20261224: the online update from GitHub Releases over the WLAN station (TLS by the CC3120, pinned roots ota_ca.inc; docs/OTA.md)
RT    += rtcore/ota.c
# 20261225 (issue #8): the memory channels (RAM + \OPEN705\MEMORY.CSV, CHIRP columns; CI-V 08 / 09 / 0A / 0B / 1A 00)
RT    += rtcore/memch.c
# 20261218: the pictures of the image decoders (SSTV, WEFAX) to the SD card (O705_MSG_IMG_SAVE)
RT    += rtcore/imgsave.c
# 20261219: the module manager (docs/MODULES.md): loadable modules from the module directory in the flash (main/modules)
RT    += rtcore/mod.c
# 20261219v12: the transmit sample stream (CPU samples -> DCR_PLAY -> the IF-DSP modulator; the APRS branch 15f22c8) + the CPU audio paths of
# rtcore/apath.h (FreeDV: microphone -> CPU over DCX_REC, CPU -> speaker over DCR_PLAY in receive; IF-DSP 27A words 7E 0C / 7E 0D)
RT    += rtcore/txa.c rtcore/apath.c
# 20261225 (GitHub issue 7): the tape recorder - RX / TX audio to \OPEN705\REC\*.WAV, playback (rtcore/rec.c; MENU > Audio > Recorder: app/recui.c)
RT    += rtcore/rec.c
APP   += app/recui.c
# 20261218: FreeDV (docs/FREEDV.md): the screen app/fdview.c, the glue main/firmware/fdv; the engine + codec2 are module FDV
APP   += app/fdview.c
# 20261220: the MOTION / LEVEL screen (the accelerometer) and the GPS screen (sky plot, SNR bars, fix)
APP   += app/motion.c app/gnssview.c
APP   += app/idle.c                                  # 20261222v94: auto power-off + backlight timer (docs/STATUS.md)
# 20261222v96: the METER screen (the analog moving-needle meter, ui/METER.LAY)
APP   += app/ameter.c
APP   += app/fmrep.c                                 # 20261225 (issue #8): MENU > Receiver > FM / repeater / memories
# 20261218: APRS / D-PRS / the offline maps (app/aprs*.c, app/map.c; dg/aprs*.c, dg/dstar.c)
APP   += app/aprs.c app/aprsview.c app/map.c
DGOBJS := $(B)/dg/dg.o $(B)/dg/dg_time.o $(B)/dg/dg_console.o $(B)/dg/dg_selftest.o $(B)/dg/dg_lf.o
# 20261219: the CW skimmer's resident glue (rows, the cheap classic channels); the neural reader itself is module CWNN
DGOBJS += $(B)/dg/cwnn_rows.o $(B)/dg/cwnn_skim.o
DGOBJS += $(B)/dg/aprs_modem.o $(B)/dg/aprs_parse.o $(B)/dg/aprs_db.o $(B)/dg/aprs_dg.o $(B)/dg/dstar.o   # (20261218: APRS / D-PRS)
# 20261218: the continuous text / data decoders (dg/dg_dec.c + dg/dec_*.c; host tests dg/test/run.sh)
DGOBJS += $(B)/dg/dg_dec.o $(B)/dg/dg_dec_util.o $(patsubst dg/%.c,$(B)/dg/%.o,$(wildcard dg/dec_*.c))
# 20261218: the own stream decoders of the DIGI screen (dg/dgx.h: RTTY, NAVTEX, ACARS, PSK31, SSTV)
DGOBJS += $(B)/dg/dgx.o $(B)/dg/dgx_fsk.o $(B)/dg/dgx_rtty.o $(B)/dg/dgx_navtex.o $(B)/dg/dgx_acars.o $(B)/dg/dgx_psk.o $(B)/dg/dgx_img.o $(B)/dg/dgx_sstv.o $(B)/dg/dgx_wefax.o
DATV_OBJS := $(B)/datv/ts.o     # main/datv: the transport-stream demultiplexer (vplay.c, datv.c); the DVB-S receiver is module DVBS since 20261220 (main/modules/dvbs)
# 20261219 (docs/DATV_VIDEO.md): the coroutine the DATV decoder runs in (VCORO_OBJS); the decoder itself is module H264 since 20261220 (main/modules/h264)
.DEFAULT_GOAL := all
H264_DIR := ../h264
include ../h264/h264.mk
DGOBJS += $(B)/dg/dg_rds.o     # 20261218v33: the RDS decoder (WFM)
FDVOBJS := $(B)/fdv/fdv.o $(B)/fdv/fdvbench.o             # (20261224: fdvbench.c = `fdv bench rade`, docs/FREEDV_RADE.md)
SRCS  := $(TOP) $(RT) $(APP) $(API) $(DRV) $(SVC) $(PRB)
OBJS  := $(B)/start.o $(B)/imgdata.o $(B)/mod_manifest.o $(patsubst %.c,$(B)/%.o,$(notdir $(SRCS)))
VPATH := . rtcore app api ../drivers ../bootloader/core ../bootloader/core/fatfs ../probes/common ../probes/panel ../installer
CFLAGS := -mcpu=cortex-a9 -marm -mfloat-abi=soft -mno-unaligned-access -Os -g -ffreestanding -fno-builtin -fno-tree-loop-distribute-patterns \
          -ffunction-sections -fdata-sections -Wall -Wextra -Wshadow -Werror=implicit-function-declaration -Werror=incompatible-pointer-types \
          -I. -Irtcore -Irtcore/drvenv -Iapp -Iapi -I../common -I../drivers -I../probes/dsp_common -I../probes/audio_common -I../bootloader/core/include -I../bootloader/core -I../bootloader/core/usb -I../probes/common -I../probes/panel -I../modules/include -I$(B) -I../../build/fonts_fw \
          -DFW_VERSION='"$(FW_VERSION)"' -DFW_BUILD_ID='"$(BUILD_ID)"' -DEEP_WRITE_ENABLE=$(EEP_WRITE_ENABLE) -DTX_BUILD=$(TX_BUILD) \
          -DFF_USE_FASTSEEK=1 -DSDHI_FAST=1
all: boundary imgcheck $(B)/fw.bin $(B)/fw_full.bin vfpcheck sizecheck
# static layer check (PRODUCT_FW_PLAN 2.4): app/ includes only api/ headers and its own, and uses no register macros
boundary:
	@bad=$$(grep -nE '^[[:space:]]*#[[:space:]]*include' app/*.c app/*.h | grep -vE '"(app\.h|ui\.h|api\.h|o705api\.h|ui_fonts\.h|ui_builtin\.h|dg\.h|fdv\.h|aprs\.h|dstar\.h|map\.h|splash\.h|civhook\.h)"|<std(int|arg)\.h>'; \
	        grep -nE '\bREG(8|16|32)\b|0xFC[0-9A-Fa-f]{6}|0xE8[0-9A-Fa-f]{6}' app/*.c app/*.h); \
	 if [ -n "$$bad" ]; then echo "boundary: app/ reaches past main/firmware/api:"; echo "$$bad"; exit 1; fi
# Thumb-2 (about 20-30 % less code than ARM for the same C) for main-loop-only code, so the image stays under the 90 % IMAGE guard of
# sizecheck: 20261224v02 rtcore/ota.c (CI-V + OTA merge); 20261225 the MENU, the console, CI-V, the WLAN / BT services and the spot reporter
# (#6 RADE V2, #9 and the WLAN fixes merged). None has asm or VFP code; ARM <-> Thumb calls interwork either way (BL/BLX, ARMv7),
# asm labels carry .type %function (start.S). Real-time code (rx / tx / iq / DSP / drivers) stays -marm. The emulator rig enters
# Thumb functions in Thumb state (build/fw/fw.thumb, emu/fw/test_fw_boot.py).
# Issue #8 adds the VFO pair, the PMR screen, the memory channels and MENU > Receiver > FM / repeater / memories (main loop only).
# 20261226: + radio.c (the application's radio model) and mickey.c (the HM-243 keys; its 1 kHz part is in cw.c, ARM): the CESSB merge (issue 12) put
# the image 2 KB over the 90 % guard.
# The application home loop and transverter code also use Thumb to retain headroom for CI-V transverter selection.
THUMB_SRCS := ota.c menu.c console.c civ.c wlansvc.c btsvc.c spot.c vfo.c pmr.c memch.c fmrep.c rec.c recui.c radio.c mickey.c xvtr.c home.c
$(B)/%.o: %.c $(wildcard *.h rtcore/*.h app/*.h api/*.h ../drivers/*.h ../common/*.h)
	@mkdir -p $(B)
	@echo CC $< $(if $(filter $(notdir $<),$(THUMB_SRCS)),"(thumb)"); $(CROSS)gcc $(CFLAGS) $(if $(filter $(notdir $<),$(THUMB_SRCS)),-mthumb) $(if $(findstring fatfs,$<),-Wno-unused-parameter) -c $< -o $@
$(B)/start.o: start.S
	@mkdir -p $(B)
	@echo AS $<; $(CROSS)gcc $(CFLAGS) -c $< -o $@
$(B)/fw.elf: $(OBJS) $(DGOBJS) $(FDVOBJS) $(DATV_OBJS) $(VCORO_OBJS) $(B)/libdigi.a link.ld
	@echo LD $@; $(CROSS)gcc $(CFLAGS) -nostdlib -Wl,--gc-sections -Wl,-T,link.ld -Wl,-Map,$(B)/fw.map -o $@ $(OBJS) $(DGOBJS) $(FDVOBJS) $(DATV_OBJS) $(VCORO_OBJS) $(B)/libdigi.a -lgcc
$(B)/fw.bin: $(B)/fw.elf
	$(CROSS)objcopy -O binary $< $@
	$(CROSS)size $<
	$(CROSS)nm -n $< > $(B)/fw.sym
	@# the Thumb-2 functions with their odd ELF value (nm clears bit 0): the emulator rig enters them in Thumb state (emu/fw/test_fw_boot.py)
	$(CROSS)readelf -sW $< | grep ' FUNC ' | sed -n 's/^ *[0-9]*: \([0-9a-f]*[13579bdf]\) .* \([^ ]*\)$$/\1 \2/p' > $(B)/fw.thumb
clean:
	rm -rf $(B)
.PHONY: all boundary clean
# the built-in images (main/firmware/images/images.S): every file must match its MANIFEST line (bytes, CRC-32, md5) or the build stops
imgcheck:
	@python3 images/imgcheck.py
$(B)/imgdata.o: images/images.S images/OWN18.RBF images/O705RX24D.LDR images/OWN22AT.RBF images/O705RX27E.LDR images/O705DV13.BIN
	@mkdir -p $(B)
	@echo AS $<; $(CROSS)gcc $(CFLAGS) -c $< -o $@
.PHONY: imgcheck
# M1.5: the built-in layouts / themes (main/firmware/ui/*.LAY, *.PAL -> ui_builtin.h, tools/lay2c.py) and the Nunito fonts (build/fonts/ui_fonts.h,
# made by build_fw.sh in the o705-fonttool container with tools/fontgen.py, as build_diag.sh does)
$(B)/ui_builtin.h: $(wildcard ui/*.LAY ui/*.PAL) ../../tools/lay2c.py
	@mkdir -p $(B)
	@echo GEN $@; python3 ../../tools/lay2c.py $(sort $(wildcard ui/*.LAY ui/*.PAL)) > $@
$(B)/lay.o: $(B)/ui_builtin.h
$(B)/font.o: ../../build/fonts_fw/ui_fonts.h
# ---- M3 (docs/M3_PLAN.md WP0): the main/digi/ library and the main/firmware/dg glue, softfp + NEON (main/digi/INTEGRATION.md 1: VFPv3-D32 + NEON of the
# A9, never vfpv4 / fma; softfp = the same calling convention as the soft-float objects; the link line keeps the nofp libgcc).
# Nothing reachable from the 1 kHz IRQ (tick.o) or tx.o may contain a VFP / NEON instruction: `vfpcheck` fails the build.
# MMU = 0: the MMU / D-cache stay off (rtcore/mmu.c never switches them on) - the fallback build
MMU ?= 1
CFLAGS += -Idg -Ifdv -DMMU_ENABLE=$(MMU)
# 20261219v07: the FPGA image store of main/drivers/dspfpga.c sized for this firmware's own images (OWN22AT 396 896 bytes; stock streams 512 KiB):
# -64 KiB BSS (BSS was 90.3 % with the merged features)
CFLAGS += -DMB_FPGA_MAX=0x70000u
DIGIBASE := -mcpu=cortex-a9 -marm -mno-unaligned-access -g -ffreestanding -fno-tree-loop-distribute-patterns -ffunction-sections -fdata-sections \
          -mfpu=neon-vfpv3 -mfloat-abi=softfp -O2 -fbuiltin -fno-math-errno -ffp-contract=off -std=gnu11 \
          -Wall -Wextra -Wshadow -Werror=implicit-function-declaration -Werror=incompatible-pointer-types -Wno-unused-function -Wno-unused-parameter
DIGIFLAGS := $(DIGIBASE) -isystem ../digi/tools/arm_compat -I../digi/include -I../digi/src/core -I../digi/src/owner -I../digi/src/owner/ft8 -I../digi/src/modes -Dto_upper=digi_ft8_to_upper -DDIGI_CORE_IN_MODULES
DIGIOWNW := -Wno-sign-compare -Wno-shadow -Wno-missing-field-initializers -Wno-unused-variable -Wno-unused-but-set-variable -Wno-type-limits -Wno-extra -Wno-misleading-indentation -Wno-parentheses
DGFLAGS := $(DIGIBASE) -isystem ../digi/tools/arm_compat -Idg -Iapi -I../digi/include -I../modules/include -I../modules/cwnn -I../modules/js8 -I../modules/jtty -I../digi/src/modes
DIGI_CORE := $(patsubst ../digi/src/core/%.c,$(B)/digi/core/%.o,$(wildcard ../digi/src/core/*.c))
# 20261219: the JS8 and JTTY decoder cores are modules (main/modules/js8, jtty; docs/MODULES.md): not in the resident library
DIGI_INMOD := js8dec.c js8msg.c jttydec.c jttytbcc.c jttymsg.c
DIGI_MODE := $(patsubst ../digi/src/modes/%.c,$(B)/digi/modes/%.o,$(filter-out $(addprefix ../digi/src/modes/,$(DIGI_INMOD)),$(wildcard ../digi/src/modes/*.c)))
DIGI_OWN  := $(patsubst ../digi/src/owner/%.c,$(B)/digi/owner/%.o,$(wildcard ../digi/src/owner/*.c))
DIGI_FT8  := $(patsubst ../digi/src/owner/ft8/ft8/%.c,$(B)/digi/ft8/%.o,$(wildcard ../digi/src/owner/ft8/ft8/*.c)) $(B)/digi/ft8/ft8_port.o
DIGI_OBJS := $(DIGI_CORE) $(DIGI_MODE) $(DIGI_OWN) $(DIGI_FT8)
$(DIGI_CORE): $(B)/digi/core/%.o: ../digi/src/core/%.c
	@mkdir -p $(dir $@); echo CC $<; $(CROSS)gcc $(DIGIFLAGS) -c $< -o $@
$(DIGI_MODE): $(B)/digi/modes/%.o: ../digi/src/modes/%.c
	@mkdir -p $(dir $@); echo CC $<; $(CROSS)gcc $(DIGIFLAGS) -c $< -o $@
$(DIGI_OWN): $(B)/digi/owner/%.o: ../digi/src/owner/%.c
	@mkdir -p $(dir $@); echo CC $<; $(CROSS)gcc $(DIGIFLAGS) $(DIGIOWNW) -c $< -o $@
$(B)/digi/ft8/%.o: ../digi/src/owner/ft8/ft8/%.c
	@mkdir -p $(dir $@); echo CC $<; $(CROSS)gcc $(DIGIFLAGS) $(DIGIOWNW) -include ../digi/src/owner/ft8/ft8_port.h -c $< -o $@
$(B)/digi/ft8/ft8_port.o: ../digi/src/owner/ft8/ft8_port.c
	@mkdir -p $(dir $@); echo CC $<; $(CROSS)gcc $(DIGIFLAGS) $(DIGIOWNW) -include ../digi/src/owner/ft8/ft8_port.h -c $< -o $@
# main/datv: the DVB-S receiver (rtcore/datv.c feeds it from the wide IQ stream), built like the digi library (NEON, softfp)
$(DATV_OBJS): $(B)/datv/%.o: ../datv/%.c ../datv/dvbs.h ../datv/ts.h
	@mkdir -p $(dir $@); echo CC $<; $(CROSS)gcc $(DIGIBASE) -isystem ../digi/tools/arm_compat -I../datv -c $< -o $@
$(B)/libdigi.a: $(DIGI_OBJS)
	@rm -f $@; $(CROSS)ar rcs $@ $^
$(DGOBJS): $(B)/dg/%.o: dg/%.c $(wildcard dg/*.h api/*.h ../digi/include/*.h)
	@mkdir -p $(dir $@); echo CC $<; $(CROSS)gcc $(DGFLAGS) -c $< -o $@
# main/firmware/dg includes only api/ + main/digi/ headers and its own (dg.h, dg_priv.h); app/ may include dg.h (boundary rule above)
dgboundary:
	@bad=$$(grep -nE '^[[:space:]]*#[[:space:]]*include' dg/*.c dg/*.h | grep -vE '"(dg\.h|dg_priv\.h|dg_dec\.h|dgx\.h|api\.h|o705api\.h|ring\.h|digi[a-z0-9_]*\.h|cwnn[a-z_]*\.h|mod\.h|js8_mod\.h|jtty_mod\.h|aprs\.h|dstar\.h)"|<(stdint|stdarg|stddef|string|arm_neon)\.h>'; \
	        grep -nE '\bREG(8|16|32)\b|0xFC[0-9A-Fa-f]{6}|0xE8[0-9A-Fa-f]{6}' dg/*.c dg/*.h); \
	 if [ -n "$$bad" ]; then echo "boundary: main/firmware/dg reaches past api/ + main/digi/:"; echo "$$bad"; exit 1; fi
boundary: dgboundary
# no VFP / NEON instruction in the objects reachable from the 1 kHz IRQ and the transmitter (they are -mfloat-abi=soft; this
# catches a softfp object or inline asm slipping in), and none at all in the linked IRQ entry irq_c
vfpcheck: $(B)/fw.elf
	@bad=$$($(CROSS)objdump -d $(B)/tick.o $(B)/tx.o $(B)/tx_tab.o | grep -E '^[[:space:]]+[0-9a-f]+:[[:space:]]+[0-9a-f]{8}[[:space:]]+v[a-z0-9]+' | head -5); \
	 if [ -n "$$bad" ]; then echo "vfpcheck: VFP/NEON instruction in tick.o / tx.o:"; echo "$$bad"; exit 1; fi; \
	 echo "vfpcheck: tick.o tx.o tx_tab.o VFP-free"
# IMAGE and BSS must keep 10 % headroom (docs/M3_PLAN.md WP1); the arena must hold the library .bss + 1.5 MiB of decoder arena
sizecheck: $(B)/fw.elf $(B)/fw_full.bin
	@python3 ../../tools/mkmod.py info $(B)/fw_full.bin | sed 's/^/sizecheck: /'
	@echo "sizecheck: firmware-main payload $$(wc -c < $(B)/fw_full.bin) bytes (resident + module directory) of at most 9306112 (the bootloader's RAM copy ends below 0x209E0000)"
	@$(CROSS)nm -t d $(B)/fw.elf | awk '{ s[$$3] = $$1 + 0 } END { img = s["__image_end"] - 537919488; bss = s["__bss_end"] - 540016640; ar = s["__dg_arena_end"] - s["__dg_arena_start"]; \
	  fb = s["__fastbss_end"] - s["__fastbss_start"]; ff = s["__fastfb_end"] - s["__fastfb_start"]; rg = s["__rings_end"] - 542113792; head = 540016640 - s["__image_end"]; \
	  printf "sizecheck: IMAGE %d of 2097152 (%.0f %%), BSS %d of 2097152 (%.0f %%), decoder arena %d bytes\n", img, img * 100 / 2097152, bss, bss * 100 / 2097152, ar; \
	  printf "sizecheck: IMG link headroom %d bytes (code + data up to 0x20300000); UI cached buffers (MiB 0x205, own sections): .fastbss %d of 131072 bytes, .fastfb %d of 262144 bytes; rings %d of 393216 bytes\n", head, fb, ff, rg; \
	  if (img > 1887436 || bss > 1887436 || ar < 1572864) { print "sizecheck: FAILED (IMAGE / BSS over 90 %, or the arena under 1.5 MiB)"; exit 1 } }'
.PHONY: dgboundary vfpcheck sizecheck
# ---- 20261218: FreeDV (docs/FREEDV.md). The codec2 port (main/codec2, flags and sources in main/codec2/codec2.mk: the softfp + NEON set
# above, -O2) and the engine are the loadable module FDV since 20261219 (main/modules/fdv, docs/MODULES.md); the glue main/firmware/fdv
# stays resident, built the same way as main/firmware/dg (main loop only, never reachable from tick.o / tx.o: vfpcheck above still holds).
# fdvboundary: fdv.c includes only api/, rtcore/apath.h, the engine's and the module's headers, digi and the port's c2_port.h.
C2DIR := ../codec2
include ../codec2/codec2.mk
FDVFLAGS := $(DIGIBASE) -isystem ../codec2/port/include -Ifdv -I../modules/fdv -I../modules/radeb -I../modules/include -Iapi -Irtcore -I../digi/include -I../codec2/src -I../codec2/gen -I../codec2/port $(C2_DEFS)
$(FDVOBJS): $(B)/fdv/%.o: fdv/%.c $(wildcard fdv/*.h api/*.h rtcore/apath.h ../digi/include/*.h ../codec2/src/*.h ../codec2/port/*.h)
	@mkdir -p $(dir $@); echo CC $<; $(CROSS)gcc $(FDVFLAGS) $(if $(filter fdv/fdvbench.c,$<),-mthumb) -c $< -o $@
fdvboundary:
	@bad=$$(grep -nE '^[[:space:]]*#[[:space:]]*include' fdv/fdv.c fdv/fdv.h fdv/fdvbench.c | grep -vE '"(fdv\.h|fdv_eng\.h|api\.h|o705api\.h|apath\.h|digi\.h|digi_deframe\.h|c2_port\.h|fdv_mod\.h|mod\.h|radeb_mod\.h)"|<(stdint|string)\.h>'; \
	        grep -nE '\bREG(8|16|32)\b|0xFC[0-9A-Fa-f]{6}|0xE8[0-9A-Fa-f]{6}' fdv/*.c fdv/*.h); \
	 if [ -n "$$bad" ]; then echo "boundary: main/firmware/fdv reaches past api/ + apath.h + the engine:"; echo "$$bad"; exit 1; fi
boundary: fdvboundary
.PHONY: fdvboundary
# ---- 20261219: the loadable modules (docs/MODULES.md, main/modules/MODULES): built before the image links (its manifest is in it)
include ../modules/modules.mk
