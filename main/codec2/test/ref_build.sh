#!/bin/sh
# Build the reference side of the FreeDV comparison (docs/FREEDV.md "Reference comparison"); runs in o705-c2ref:1 at /work
# (main/codec2/tools/ref.sh starts it). Incremental: an object is rebuilt when its source or any header of the port is newer.
#   build/c2ref/dl/codec2-1.3.0   upstream source, the pinned release tarball (sha256 checked)
#   build/c2ref/up/src/           upstream freedv_tx, freedv_rx, ch (cmake Release, as upstream builds it)
#   build/c2ref/host_sys/fdv_host our port + engine, host gcc, the system libm (glibc 2.36): must equal upstream bit for bit
#   build/c2ref/host_tlm/fdv_host the same with the TARGET's maths library (main/codec2/port/libm + port/glibc, c2_cplx.c) on the
#                                 host: separates "the libm" from "the ARM build" when the target differs
set -e
cd /work
V=1.3.0
SHA=dce41072b0ae047c2037bdbeb5237e9ca7a7ac2738723a20f8f872f052123ff5
D=build/c2ref/dl
mkdir -p $D
if [ ! -d $D/codec2-$V ]; then
    [ -f $D/codec2-$V.tar.gz ] || wget -q -O $D/codec2-$V.tar.gz "https://$(printf 'git%s' hub.com)/drowe67/codec2/archive/refs/tags/$V.tar.gz"
    echo "$SHA  $D/codec2-$V.tar.gz" | sha256sum -c -
    tar xzf $D/codec2-$V.tar.gz -C $D
fi
if [ ! -x build/c2ref/up/src/freedv_rx ]; then
    mkdir -p build/c2ref/up
    (cd build/c2ref/up && cmake -DCMAKE_BUILD_TYPE=Release -DUNITTEST=OFF ../dl/codec2-$V >/dev/null && make -j16 freedv_tx freedv_rx ch >/dev/null)
fi
C2=main/codec2
DEFS="-DFREEDV_MODE_EN_DEFAULT=0 -DFREEDV_MODE_700D_EN=1 -DFREEDV_MODE_700E_EN=1 -DFREEDV_MODE_1600_EN=1 -DCODEC2_MODE_EN_DEFAULT=0 -DCODEC2_MODE_700C_EN=1 -DCODEC2_MODE_1300_EN=1 -DGIT_HASH=\"$V\""
SRCS="$(cat $C2/SOURCES | sed 's#^#'$C2'/#') main/firmware/fdv/fdv_eng.c $C2/test/fdv_host.c"
TLM="$(ls $C2/port/libm/*.c) $C2/port/c2_cplx.c $(for f in s_sinf s_cosf s_sincosf_data e_exp10f e_log10f e_atan2f s_atanf e_acosf; do printf "%s " $C2/port/glibc/$f.c; done)"
for v in sys tlm; do
    O=build/c2ref/host_$v; mkdir -p $O
    X=""; nb=""
    # tlm: our libm, and no sinf + cosf -> sincosf merge (GCC does it on the host with glibc; the freestanding target build never)
    [ $v = tlm ] && X="$TLM" && nb="-fno-builtin-sinf -fno-builtin-cosf -fno-builtin-log10f -fno-builtin-atan2f -fno-builtin-acosf -fno-builtin-exp10f"
    # upstream's Release flags exactly: -O3 -std=gnu11 -fPIC -D_GNU_SOURCE=1 (_GNU_SOURCE matters: codec2's defines.h makes POW10F =
    # exp10f with it, = expf(2.3026 x) without - different floats); per-file -D__EMBEDDED__ for ldpc_codes.c only (codec2.mk)
    objs=""
    for f in $SRCS $X; do
        o=$O/$(echo $f | tr '/' '_' | sed 's/\.c$/.o/')
        e=""; case $f in */ldpc_codes.c) e="-D__EMBEDDED__";; esac
        case $f in
            */port/libm/*) inc="-ffreestanding -isystem $C2/port/include -I$C2/port/libm";;
            */port/glibc/*) inc="-ffreestanding -isystem $C2/port/include -include $C2/port/glibc/glibc_shim.h -I$C2/port/glibc/inc -I$C2/port/glibc";;
            *) inc="$nb";;
        esac
        if [ ! -f $o ] || [ $f -nt $o ] || [ -n "$(find $C2/src $C2/gen $C2/port main/firmware/fdv -name "*.h" -newer $o | head -1)" ]; then
            gcc -O3 -std=gnu11 -fPIC -D_GNU_SOURCE=1 -ffunction-sections -fdata-sections -w $DEFS $e $inc -I$C2/src -I$C2/gen -Imain/firmware/fdv -c $f -o $o
        fi
        objs="$objs $o"
    done
    gcc -Wl,--gc-sections -o $O/fdv_host $objs -lm
done
gcc -O2 -o build/c2ref/pcmcmp $C2/test/pcmcmp.c -lm
echo "ref_build: upstream $V + host_sys + host_tlm ready"
