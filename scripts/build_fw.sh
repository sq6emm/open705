#!/bin/sh
# Build the product firmware (firmware-main, main/firmware/) + pack out/fw/OPEN705_<version>.FWM (Docker, tools container).
#   scripts/build_fw.sh                       version 20261217v01 (FW_VERSION=YYYYMMDDvNN scripts/build_fw.sh for another)
# Version scheme (owner decision D5, docs/PRODUCT_FW_PLAN.md 11): YYYYMMDDvNN. The .fwm header's version text is
# "fw <version> <id>", id = the 12-hex hash of every source that goes into the image (as build_diag.sh): identical
# sources = identical image. Always a clean build (the id is compiled in).
#
# Two images from the same sources:
#   out/fw/OPEN705_<version>.FWM                         EEP_WRITE_ENABLE=1 since 20261216v03 (owner 2026-12-16): settings block S written (was 0: RAM-only,
#                                                        built-in defaults). The ONLY image that may go to the radio.
#   out/fw/OPEN705_<version>_EEPW_EMU_NOT_FOR_RADIO.FWM  EEP_WRITE_ENABLE=1 (version text "fwEEPW <version> <id>"): the settings store writes
#                                                        block S - for the emulator suites (fw-settings) until the coordinator
#                                                        enables EEPROM writes. Never installed on the radio.
set -e
cd "$(dirname "$0")/.."
VER="${FW_VERSION:-20261217v01}"
case "$VER" in [0-9][0-9][0-9][0-9][0-9][0-9][0-9][0-9]v[0-9][0-9]) ;; *) echo "FW_VERSION must be YYYYMMDDvNN, got '$VER'"; exit 2 ;; esac
ID=$(cat $(find main/firmware main/common main/modules main/datv/dvbs.h main/datv/dvbs_rx.c main/datv/dvbs_fec.c main/datv/ts.c main/datv/ts.h main/h264 main/rade main/installer/inflate.c main/bootloader/core/sha256.c tools/mkmod.py main/drivers main/digi/include main/digi/src main/codec2/src main/codec2/gen main/codec2/port main/codec2/codec2.mk main/codec2/SOURCES main/diag/m_wlan.c main/diag/m_wlan.h main/diag/lib/usb0.c main/diag/m_bt.c main/diag/m_bt.h main/diag/m_gps_nmea.c main/diag/m_gps.h main/bootloader/core/util.c main/bootloader/core/sdhi.c main/bootloader/core/diskio.c main/bootloader/core/fatfs main/bootloader/core/svc.h main/bootloader/core/hw.h main/bootloader/core/include main/probes/common/lcd.c main/probes/common/lcd.h \
        main/probes/common/lcd_seq.h main/probes/common/probe.h main/probes/common/subcpu.h main/probes/common/rails.c main/probes/common/rails.h \
        main/probes/dsp_common main/probes/audio_common main/probes/dsp_boot main/probes/panel sub/subfw/ifplan.h tools/fwmpack.py tools/lay2c.py tools/fontgen.py tools/fonttool fonts -type f ! -path '*/__pycache__/*' | LC_ALL=C sort) \
     | sha256sum | cut -c1-12)
# BUILD_ID_OVERRIDE=<id>: build with this id instead (proof that a change moved files but not code: same id = same image bytes)
ID="${BUILD_ID_OVERRIDE:-$ID}"
B=build/fw; OUT="out/fw/OPEN705_$VER.FWM"
BE=build/fw_eepw; OUTE="out/fw/OPEN705_${VER}_EEPW_EMU_NOT_FOR_RADIO.FWM"
mkdir -p "$B" "$BE" out/fw build/fonts_fw
# the UI fonts (M1.5): Nunito (OFL, main/fonts/nunito) rasterized to 4-bit alpha by FreeType in its own container (as build_diag.sh)
docker image inspect o705-fonttool:1 >/dev/null 2>&1 || docker build -q -t o705-fonttool:1 --label owner=claude tools/fonttool >/dev/null
docker run --rm --name "${DK_PREFIX:-o705-fw}-fonts-$$" --label owner=claude --user "$(id -u):$(id -g)" -v "$PWD:/work" -w /work o705-fonttool:1 \
  python3 main/firmware/ui/fontgen_fw.py main/fonts/nunito/Nunito-wght.ttf build/fonts_fw/ui_fonts.h
DK_PREFIX="${DK_PREFIX:-o705-fw}" scripts/dk.sh fw-build sh -c "make -s -C main/firmware clean B=../../$B && make -s -C main/firmware -j8 B=../../$B BUILD_ID=$ID FW_VERSION=$VER EEP_WRITE_ENABLE=1 && python3 tools/fwmpack.py $B/fw_full.bin $OUT --version 'fw $VER $ID' && \
  make -s -C main/firmware clean B=../../$BE && make -s -C main/firmware -j8 B=../../$BE BUILD_ID=$ID FW_VERSION=$VER EEP_WRITE_ENABLE=1 && python3 tools/fwmpack.py $BE/fw_full.bin $OUTE --version 'fwEEPW $VER $ID'"
cp "$OUT" out/open705_fw.fwm
cp "$OUTE" out/open705_fw_eepw.fwm
echo "source id $ID (radio image: $OUT, EEP_WRITE_ENABLE=1 (owner 2026-12-16: settings block S written); emulator-only: $OUTE)"
