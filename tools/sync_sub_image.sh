#!/bin/sh
# The sub-CPU firmware embedded in the diagnostics (main/diag/sub_diag_image.bin, used by `subflash diag`) must be
# the image sub/ builds. Also checked: the copies of the sub-CPU programmer the diagnostics compile
# (main/drivers/subprog*.{c,h} <- sub/subprog/; moved from main/diag/ to main/drivers/ in M0) and of the Python models / tools the diag tests use.
#   tools/sync_sub_image.sh            build sub/ (Docker), compare; exit 1 on any difference
#   tools/sync_sub_image.sh --update   build sub/, then copy the image and the stub blob into main/diag/ + main/drivers/
#                                      (afterwards scripts/build_diag.sh: the diagnostics get a new build id)
# Everything after the host's `docker run` happens inside the tools container (copy, compare, the sed that
# undoes renames, md5sum): nothing but docker runs on the host.
set -e
cd "$(dirname "$0")/.."
if [ -z "${SYNC_IN_CONTAINER:-}" ]; then
    sub/dk.sh sub-build make -s all > out/subcpu_build.log 2>&1 || { cat out/subcpu_build.log; exit 1; }
    exec sub/dk.sh sub-sync sh -c "cd /work && SYNC_IN_CONTAINER=1 sh tools/sync_sub_image.sh $*"
fi
if [ "${1:-}" = "--update" ]; then
    cp sub/out/open705_sub_diag.bin main/diag/sub_diag_image.bin
    cp sub/subprog/subprog_stub_blob.h main/drivers/subprog_stub_blob.h
    cp sub/emu/stm32l0.py sub/emu/host.py emu/diag/subemu/
    echo "updated main/diag/sub_diag_image.bin, main/drivers/subprog_stub_blob.h, emu/diag/subemu/{stm32l0,host}.py - now run scripts/build_diag.sh"
fi
rc=0
same() { if cmp -s "$1" "$2"; then echo "PASS same  $1 = $2"; else echo "FAIL differ $1 / $2"; rc=1; fi; }
same sub/out/open705_sub_diag.bin       main/diag/sub_diag_image.bin
same sub/subprog/subprog_stub_blob.h    main/drivers/subprog_stub_blob.h
same sub/subprog/subprog.c              main/drivers/subprog.c
same sub/subprog/subprog.h              main/drivers/subprog.h
same sub/subprog/subprog_hal_rza1.c     main/drivers/subprog_hal_rza1.c
same sub/emu/stm32l0.py                 emu/diag/subemu/stm32l0.py
same sub/emu/host.py                    emu/diag/subemu/host.py
same sub/tools/bin2c.py                 tools/bin2c.py
same sub/tools/dat_aux.py               tools/dat_aux.py
# main/drivers/subprog_dat.c and main/drivers/subprog_md5.{c,h} are sub/subprog/{subprog_dat.c,md5.c,md5.h} with renamed
# identifiers (ring -> lz_ring, md5.h -> subprog_md5.h): compared after undoing the renames
T=$(mktemp); trap 'rm -f "$T"' EXIT; sed -e 's/lz_ring/ring/g' -e 's/subprog_md5\.h/md5.h/' main/drivers/subprog_dat.c > "$T"; same sub/subprog/subprog_dat.c "$T"
sed -e 's/subprog_md5\.h/md5.h/' main/drivers/subprog_md5.c > "$T"; same sub/subprog/md5.c "$T"
same sub/subprog/md5.h main/drivers/subprog_md5.h
md5sum sub/out/open705_sub_diag.bin main/diag/sub_diag_image.bin
echo "TOTAL sub-image-sync: $([ $rc = 0 ] && echo 12/12 || echo 'not all of 12') passed"
exit $rc
