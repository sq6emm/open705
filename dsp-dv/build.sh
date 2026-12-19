#!/bin/sh
# Build the DV-DSP phase-1 program and its simulator, in Docker only (nothing on the host):
#   build/dvdsp/dvapp.bin    09AA boot image of our C5517 program (dsp-dv/dvapp.py, own assembler)
#   build/dvdsp/dvapp.json   size, CRC-32, labels, the instruction rows used
#   build/dvdsp/dvapp.lst    disassembly of the image by the C55x model's own decoder
#   build/dvdsp/dvsim        static runner: our program on the C55x core + C5517 model (dsp-dv/sim/dvsim.c)
# and checks that main/firmware/images/O705DV10.BIN (the copy the firmware embeds) is byte-identical to the build.
#   dsp-dv/build.sh [--install]     --install: copy the fresh image to main/firmware/images/O705DV10.BIN
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"; ROOT="$(cd "$HERE/.." && pwd)"
mkdir -p "$ROOT/build/dvdsp"
docker run --rm --name "${DK_PREFIX:-o705dv}-build" --label owner=claude --user "$(id -u):$(id -g)" -e HOME=/tmp \
  -e PYTHONDONTWRITEBYTECODE=1 -v "$ROOT:/work" -w /work gcc:13 sh -c '
    set -e
    python3 -I dsp-dv/dvapp.py --out build/dvdsp
    gcc -O2 -static -Wall -Idsp-dv/qemu-machine/src -o build/dvdsp/dvsim dsp-dv/sim/dvsim.c \
        dsp-dv/qemu-machine/src/c55x_core.c dsp-dv/qemu-machine/src/c55x_dec.c dsp-dv/qemu-machine/src/c55x_periph.c -lm
    build/dvdsp/dvsim --dis build/dvdsp/dvapp.bin > build/dvdsp/dvapp.lst
    python3 -I dsp-dv/tools/lstcheck.py build/dvdsp/dvapp.lst build/dvdsp/dvapp.json'
if [ "$1" = "--install" ]; then cp "$ROOT/build/dvdsp/dvapp.bin" "$ROOT/main/firmware/images/O705DV10.BIN"; fi
if [ -f "$ROOT/main/firmware/images/O705DV10.BIN" ]; then
  cmp "$ROOT/build/dvdsp/dvapp.bin" "$ROOT/main/firmware/images/O705DV10.BIN" && echo "O705DV10.BIN = build (reproducible)" \
    || { echo "main/firmware/images/O705DV10.BIN differs from the build (dsp-dv/build.sh --install)"; exit 1; }
fi
