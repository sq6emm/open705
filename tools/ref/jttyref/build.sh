#!/bin/sh
# The WSJT-X JTTY reference tools for the open705 JTTY decoder tests (Docker only; not part of any build).
#   tools/ref/jttyref/build.sh <wsjtx-source-dir> <out-dir>     image o705-jttyref:1, binaries <out-dir>/sjtty, <out-dir>/rjtty
#   tools/ref/jttyref/run.sh <out-dir> <sjtty|rjtty> <args...>   (run in the current directory, mounted at /w)
# Source: WSJT-X v3.2.0-rc1 (GPL-3), tag v3.2.0-rc1 = commit 567ad29ce6abf3d4a44f181cdbc7ceba0d73e5f4 (github.com/WSJTX/wsjtx).
# Its lib/jtty encoder (sjtty: pack_jtty, tbcc_encode, gen_jttywave, noise) and decoder (rjtty: jtty_mdecode_step, the TBCC list
# decoder, unpack_jtty) are compiled unchanged with the few lib/ helpers they call; the sources are read-only, objects go to <out-dir>.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
SRC=$(cd "$1" && pwd)
mkdir -p "$2"; OUT=$(cd "$2" && pwd)
docker build -q --label owner=claude -t o705-jttyref:1 - < "$HERE/Dockerfile" >/dev/null
docker run --rm --name o705-jtty-ref-build --label owner=claude --user "$(id -u):$(id -g)" -v "$SRC:/src:ro" -v "$OUT:/o" -w /o o705-jttyref:1 sh -c '
  set -e
  L=/src/lib; J=$L/jtty
  FF="gfortran -O2 -fno-range-check -ffree-line-length-none -fallow-argument-mismatch -I$L -J/o -c"
  $FF $L/fftw3mod.f90 -o fftw3mod.o
  $FF $L/77bit/packjt77_schema.f90 -o pk_schema.o
  $FF $L/77bit/packjt77_grammar.f90 -o pk_grammar.o
  $FF $L/77bit/packjt77.f90 -o packjt77.o
  $FF $L/wavhdr.f90 -o wavhdr.o
  for f in jtty_tbcc_code_profile tbcc jtty_fec_mod jtty_source_codec jtty_mod jtty_tbcc_list_decoder jtty_tbcc_decoder \
           jtty_payload_correlators jtty_mdecode subtract_jtty gen_jttywave gen_syncwave jtty_peakup ana64a rjtty_sub; do
    $FF $J/$f.f90 -o $f.o; done
  for f in four2a twkfreq db gfsk_pulse chkcall; do $FF $L/$f.f90 -o $f.o; done
  $FF $L/ft8/watterson.f90 -o watterson.o
  gcc -O2 -c $L/gran.c -o gran.o
  OBJ="fftw3mod.o pk_schema.o pk_grammar.o packjt77.o wavhdr.o jtty_tbcc_code_profile.o tbcc.o jtty_fec_mod.o jtty_source_codec.o jtty_mod.o
       jtty_tbcc_list_decoder.o jtty_tbcc_decoder.o jtty_payload_correlators.o jtty_mdecode.o subtract_jtty.o gen_jttywave.o gen_syncwave.o
       jtty_peakup.o ana64a.o rjtty_sub.o four2a.o twkfreq.o db.o gfsk_pulse.o chkcall.o watterson.o gran.o"
  $FF $J/sjtty.f90 -o sjtty_main.o && gfortran -o sjtty sjtty_main.o $OBJ -lfftw3f
  $FF $J/rjtty.f90 -o rjtty_main.o && gfortran -o rjtty rjtty_main.o $OBJ -lfftw3f
'
echo "jttyref: $OUT/sjtty $OUT/rjtty"
