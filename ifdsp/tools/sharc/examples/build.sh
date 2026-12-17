#!/bin/sh
# Build the example IF-DSP programs: sasm.py source -> .ldr boot stream (+ the 2 MiB IC553 image
# when the stock image is there). Run it where python3 is, i.e. in the rza1h-dev container:
#   docker run --rm --network none --user $(id -u):$(id -g) -v <emulator-tree>:/qm -w /qm \
#       rza1h-dev:latest sh tools/sharc/examples/build.sh
# Output in tools/sharc/examples/build/: dsp_min.ldr, dsp_radio.ldr (upload either in the live
# page's Firmware panel, IF-DSP row) and *_ic553.bin (the whole flash image, for
# RZA1H_IFDSP_IMAGE / tests). STOCK=<dsp.image.bin> sets the stock image (default: the tree's).
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
STOCK=${STOCK:-$HERE/../../../dsp.image.bin}
cd "$HERE"
mkdir -p build
python3 -I gen_tables.py build/radio_tables.inc
for p in dsp_min dsp_radio; do
    if [ -f "$STOCK" ]; then
        python3 -I ../mkldr.py "$p.asm" -o "build/$p.ldr" --image "$STOCK" "build/${p}_ic553.bin"
    else
        python3 -I ../mkldr.py "$p.asm" -o "build/$p.ldr"
    fi
done
