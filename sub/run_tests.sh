#!/bin/sh
# Build the sub-CPU firmware and run its tests in the tools container (no QEMU involved).
#   subcpu/run_tests.sh            build + all suites, one after another
#   subcpu/run_tests.sh test_boot  build + one suite
# The top-level ../test_all.sh runs the same suites in parallel, each in its own container.
set -e
cd "$(dirname "$0")"
./dk.sh sub-build make all
if [ $# -gt 0 ]; then
    ./dk.sh sub-test sh -c "cd emu && python3 -u -m unittest -v $*"
else
    rc=0
    for t in test_boot test_stub test_diagfw test_operate test_stock_compare test_subprog test_update_cycle test_tools test_safety test_subbl; do
        echo "== $t"
        ./dk.sh sub-test sh -c "cd emu && python3 -u -m unittest $t > /tmp/o 2>&1; rc=\$?; grep -v 'Exception ignored' /tmp/o | tail -4; exit \$rc" || rc=1
    done
    exit $rc
fi
