#!/bin/sh
# Build the optional reference link (ICOM's DV-DSP program on the C55x model) as a static binary:
#   build/m_dvdsp_ref/c55link     used by emu/diag/test_m_dvdsp.py (tests ref_*; skipped when it is missing)
# Reads the C55x model sources of the project's QEMU machine (read-only); nothing is installed on the host.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"; ROOT="$(cd "$HERE/../../.." && pwd)"
Q="${Q705_SRC:?set Q705_SRC to the C55x model sources of the QEMU machine (optional reference link)}"
mkdir -p "$ROOT/build/m_dvdsp_ref"
docker run --rm --name "${DK_PREFIX:-o705dvdsp}-c55link" --label owner=claude --user "$(id -u):$(id -g)" \
  -v "$Q:/q:ro" -v "$HERE:/src:ro" -v "$ROOT/build/m_dvdsp_ref:/out" -w /out python:3.12 \
  gcc -O2 -static -I/q -o c55link /src/c55link.c /q/c55x_core.c /q/c55x_dec.c /q/c55x_periph.c -lm
ls -la "$ROOT/build/m_dvdsp_ref/c55link"
