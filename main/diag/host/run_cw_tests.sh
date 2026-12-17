#!/bin/sh
# Host unit tests of the CW keyer core (main/diag/cw_keyer.c) in Docker (official gcc:13 image; nothing installed on the host).
#   main/diag/host/run_cw_tests.sh
cd "$(dirname "$0")/../../.." || exit 2
mkdir -p build/cw_host
exec docker run --rm --name "o705-cw-hosttest-$$" --label owner=claude --network none --user "$(id -u):$(id -g)" \
  -v "$PWD:/work" -w /work gcc:13 sh -c \
  "gcc -std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined -o build/cw_host/cw_keyer_test main/diag/host/cw_keyer_test.c main/diag/cw_keyer.c && build/cw_host/cw_keyer_test"
