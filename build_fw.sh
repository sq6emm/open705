#!/bin/sh
# Build the product firmware (firmware-main, fw/) + pack out/fw/OPEN705_<version>.FWM (Docker, tools container).
#   ./build_fw.sh                       version 20261217v01 (FW_VERSION=YYYYMMDDvNN ./build_fw.sh for another)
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
cd "$(dirname "$0")"
VER="${FW_VERSION:-20261217v01}"
case "$VER" in [0-9][0-9][0-9][0-9][0-9][0-9][0-9][0-9]v[0-9][0-9]) ;; *) echo "FW_VERSION must be YYYYMMDDvNN, got '$VER'"; exit 2 ;; esac
ID=$(cat $(find fw drv digi/include digi/src diag/m_wlan.c diag/m_wlan.h diag/lib/usb0.c diag/m_bt.c diag/m_bt.h svc/util.c svc/sdhi.c svc/diskio.c svc/fatfs svc/svc.h svc/hw.h svc/include probes/common/lcd.c probes/common/lcd.h \
        probes/common/lcd_seq.h probes/common/probe.h probes/common/subcpu.h probes/common/rails.c probes/common/rails.h \
        probes/dsp_common probes/audio_common probes/dsp_boot probes/panel tools/fwmpack.py tools/lay2c.py tools/fontgen.py tools/fonttool fonts -type f ! -path '*/__pycache__/*' | LC_ALL=C sort) \
     | sha256sum | cut -c1-12)
# BUILD_ID_OVERRIDE=<id>: build with this id instead (proof that a change moved files but not code: same id = same image bytes)
ID="${BUILD_ID_OVERRIDE:-$ID}"
B=build/fw; OUT="out/fw/OPEN705_$VER.FWM"
BE=build/fw_eepw; OUTE="out/fw/OPEN705_${VER}_EEPW_EMU_NOT_FOR_RADIO.FWM"
mkdir -p "$B" "$BE" out/fw build/fonts_fw
# the UI fonts (M1.5): Nunito (OFL, fonts/nunito) rasterized to 4-bit alpha by FreeType in its own container (as build_diag.sh)
docker image inspect o705-fonttool:1 >/dev/null 2>&1 || docker build -q -t o705-fonttool:1 --label owner=claude tools/fonttool >/dev/null
docker run --rm --name "${DK_PREFIX:-o705-fw}-fonts-$$" --label owner=claude --user "$(id -u):$(id -g)" -v "$PWD:/work" -w /work o705-fonttool:1 \
  python3 fw/ui/fontgen_fw.py fonts/nunito/Nunito-wght.ttf build/fonts_fw/ui_fonts.h
DK_PREFIX="${DK_PREFIX:-o705-fw}" ./dk.sh fw-build sh -c "make -s -C fw clean B=../$B && make -s -C fw -j8 B=../$B BUILD_ID=$ID FW_VERSION=$VER EEP_WRITE_ENABLE=1 && python3 tools/fwmpack.py $B/fw.bin $OUT --version 'fw $VER $ID' && \
  make -s -C fw clean B=../$BE && make -s -C fw -j8 B=../$BE BUILD_ID=$ID FW_VERSION=$VER EEP_WRITE_ENABLE=1 && python3 tools/fwmpack.py $BE/fw.bin $OUTE --version 'fwEEPW $VER $ID'"
cp "$OUT" out/open705_fw.fwm
cp "$OUTE" out/open705_fw_eepw.fwm
echo "source id $ID (radio image: $OUT, EEP_WRITE_ENABLE=1 (owner 2026-12-16: settings block S written); emulator-only: $OUTE)"
