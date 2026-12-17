#!/bin/sh
# The sub-CPU firmware embedded in the diagnostics (diag/sub_diag_image.bin, used by `subflash diag`) must be
# the image subcpu/ builds. Also checked: the copies of the sub-CPU programmer the diagnostics compile
# (drv/subprog*.{c,h} <- subcpu/subprog/; moved from diag/ to drv/ in M0) and of the Python models / tools the diag tests use.
#   tools/sync_sub_image.sh            build subcpu/ (Docker), compare; exit 1 on any difference
#   tools/sync_sub_image.sh --update   build subcpu/, then copy the image and the stub blob into diag/ + drv/
#                                      (afterwards ./build_diag.sh: the diagnostics get a new build id)
# Everything after the host's `docker run` happens inside the tools container (copy, compare, the sed that
# undoes renames, md5sum): nothing but docker runs on the host.
set -e
cd "$(dirname "$0")/.."
if [ -z "${SYNC_IN_CONTAINER:-}" ]; then
    subcpu/dk.sh sub-build make -s all > out/subcpu_build.log 2>&1 || { cat out/subcpu_build.log; exit 1; }
    exec subcpu/dk.sh sub-sync sh -c "cd /work && SYNC_IN_CONTAINER=1 sh tools/sync_sub_image.sh $*"
fi
if [ "${1:-}" = "--update" ]; then
    cp subcpu/out/open705_sub_diag.bin diag/sub_diag_image.bin
    cp subcpu/subprog/subprog_stub_blob.h drv/subprog_stub_blob.h
    cp subcpu/emu/stm32l0.py subcpu/emu/host.py emu/diag/subemu/
    echo "updated diag/sub_diag_image.bin, drv/subprog_stub_blob.h, emu/diag/subemu/{stm32l0,host}.py - now run ./build_diag.sh"
fi
rc=0
same() { if cmp -s "$1" "$2"; then echo "PASS same  $1 = $2"; else echo "FAIL differ $1 / $2"; rc=1; fi; }
same subcpu/out/open705_sub_diag.bin       diag/sub_diag_image.bin
same subcpu/subprog/subprog_stub_blob.h    drv/subprog_stub_blob.h
same subcpu/subprog/subprog.c              drv/subprog.c
same subcpu/subprog/subprog.h              drv/subprog.h
same subcpu/subprog/subprog_hal_rza1.c     drv/subprog_hal_rza1.c
same subcpu/emu/stm32l0.py                 emu/diag/subemu/stm32l0.py
same subcpu/emu/host.py                    emu/diag/subemu/host.py
same subcpu/tools/bin2c.py                 tools/bin2c.py
same subcpu/tools/dat_aux.py               tools/dat_aux.py
# drv/subprog_dat.c and drv/subprog_md5.{c,h} are subcpu/subprog/{subprog_dat.c,md5.c,md5.h} with renamed
# identifiers (ring -> lz_ring, md5.h -> subprog_md5.h): compared after undoing the renames
T=$(mktemp); trap 'rm -f "$T"' EXIT; sed -e 's/lz_ring/ring/g' -e 's/subprog_md5\.h/md5.h/' drv/subprog_dat.c > "$T"; same subcpu/subprog/subprog_dat.c "$T"
sed -e 's/subprog_md5\.h/md5.h/' drv/subprog_md5.c > "$T"; same subcpu/subprog/md5.c "$T"
same subcpu/subprog/md5.h drv/subprog_md5.h
md5sum subcpu/out/open705_sub_diag.bin diag/sub_diag_image.bin
echo "TOTAL sub-image-sync: $([ $rc = 0 ] && echo 12/12 || echo 'not all of 12') passed"
exit $rc
