#!/bin/sh
# Host builds of the benchmark harnesses (gcc:13 container): out/cwnn/cw_classic, out/cwnn/cw_nn
set -e
cd "$(dirname "$0")/../../.."
mkdir -p out/cwnn
exec docker run --rm --name o705cwnn-build --label owner=claude --user "$(id -u):$(id -g)" -v "$PWD:/w" -w /w gcc:13 sh -c '
D=main/digi; F="-O2 -std=gnu11 -fno-math-errno -ffp-contract=off -I$D/include -I$D/src/core -I$D/src/modes -I$D/src/owner -I$D/src/owner/ft8"
gcc $F -w -static -o out/cwnn/cw_classic tools/cwnn/bench/cw_classic.c $D/src/core/digi_fft.c $D/src/core/digi_math.c $D/src/core/digi_mem.c $D/src/core/digi_fe.c $D/src/modes/digi_cw.c $D/src/modes/digi_cw_tx.c -lm
if [ -f main/modules/cwnn/cwnn.c ]; then
  gcc $F -Wall -Wextra -Imain/modules/cwnn -Imain/firmware/dg -DCWNN_HOST -static -o out/cwnn/cw_nn tools/cwnn/bench/cw_nn.c main/modules/cwnn/cwnn.c main/modules/cwnn/cwnn_net.c main/modules/cwnn/cwnn_w.c main/firmware/dg/cwnn_rows.c -lm
fi
ls -la out/cwnn'
