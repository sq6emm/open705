#!/bin/sh
# Build the diagnostic firmware (firmware-main, main/diag/) + pack out/open705_diag.fwm (Docker, tools container).
#   scripts/build_diag.sh
# Always a clean build: the build id is compiled into the image (__TIME__), and make does not know when it
# changes - objects left from an earlier id would give an image whose inner id differs from its header.
# Shared code comes from the bootloader's tree unchanged (main/bootloader/core/, main/probes/); the two files the diagnostics keep
# in their own variant are main/diag/lib/svc.h and main/diag/lib/usb0.c (main/diag/lib/README.md).
#
# Reproducing an image with given ids (proof that a source move changed nothing but the id), e.g. the 0.6
# image verified on the shared emulator on 2026-12-06 (md5 378c42e2d6150ef7a8947016c5624c9a):
#   DIAG_PAYLOAD_ID=773cbf28725a DIAG_VERSION_ID=89932dcc292d DIAG_OUT=out/open705_diag_ref.fwm scripts/build_diag.sh
# (builds in build/diag_ref, leaves build/diag and out/open705_diag.fwm alone)
#
# 08M, the owner's rule "no ICOM code is run" (2026-12-09): the image FOR THE RADIO is built with
#   DIAG_SHIP=1 scripts/build_diag.sh      -> build/diag_ship, out/open705_diag_ship.fwm, WITHOUT -DICOM_CODE
# (nothing is booted from IC553, ICOM's images from the card are refused, `tx chain icom` does not exist). The default build
# (build/diag, out/open705_diag.fwm) is the EMULATION build with -DICOM_CODE: the rigs model ICOM's images and the
# stock-sequence tests run on it. It is never installed on the radio.
set -e
cd "$(dirname "$0")/.."
# build id = hash of every source that goes into the image -> identical sources = identical image
ID=$(cat $(find main/diag main/drivers main/bootloader/core/util.c main/bootloader/core/sha256.c main/bootloader/core/sdhi.c main/bootloader/core/diskio.c main/bootloader/core/fatfs main/bootloader/core/usb/usb0.h main/bootloader/core/include main/bootloader/core/hw.h main/bootloader/core/fsg.h main/probes/common main/probes/panel main/probes/dsp_common main/probes/audio_common main/probes/dsp_boot tools/bin2c.py tools/lay2c.py tools/fontgen.py tools/fonttool fonts -type f ! -path '*/__pycache__/*' | LC_ALL=C sort) | sha256sum | cut -c1-12)
# BUILD_ID_OVERRIDE=<id>: build with this id instead (DIAG_PAYLOAD_ID / DIAG_VERSION_ID below still win)
ID="${BUILD_ID_OVERRIDE:-$ID}"
PID="${DIAG_PAYLOAD_ID:-$ID}"; VID="${DIAG_VERSION_ID:-$ID}"; OUT="${DIAG_OUT:-out/open705_diag.fwm}"
B=build/diag; [ "$PID$VID$OUT" = "$ID${ID}out/open705_diag.fwm" ] || B=build/diag_ref
DEFS="-DICOM_CODE"
if [ -n "$DIAG_SHIP" ]; then DEFS=""; B=build/diag_ship; OUT="${DIAG_OUT:-out/open705_diag_ship.fwm}"; fi
mkdir -p "$B" out build/fonts
# the RADIO screens' fonts (0.8K): Nunito (OFL, main/fonts/nunito) rasterized to 4-bit alpha by FreeType in its own container
docker image inspect o705-fonttool:1 >/dev/null 2>&1 || docker build -q -t o705-fonttool:1 --label owner=claude tools/fonttool >/dev/null
docker run --rm --name "${DK_PREFIX:-svc705}-fonts-$$" --label owner=claude --user "$(id -u):$(id -g)" -v "$PWD:/work" -w /work o705-fonttool:1 \
  python3 tools/fontgen.py main/fonts/nunito/Nunito-wght.ttf build/fonts/ui_fonts.h
scripts/dk.sh diag-build sh -c "make -s -C main/diag clean B=../../$B && make -s -C main/diag -j8 B=../../$B BUILD_ID=$PID DIAG_DEFS='$DEFS' && python3 tools/fwmpack.py $B/diag.bin $OUT --version 'diag 0.8 $VID'"
echo "source id $ID ($([ -n "$DIAG_SHIP" ] && echo "SHIPPING build, no ICOM code: $OUT" || echo "emulation build with -DICOM_CODE: never for the radio"))"
