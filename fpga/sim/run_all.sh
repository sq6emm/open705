#!/bin/sh
# All IC521 tests (run inside the q705fpga-dev container, e.g. via rsim.sh): table/param check,
# units (FP link, hz2inc, NCO), DDCs, scope + WFM chains, DUC, top level (70 checks of the full design),
# the DC-DC sync outputs (test_dcsync.py: divider, modes, range guarantee),
# then the M2 discovery top (test_disc.py, Icarus, its own sources in rtl_m2/).
# Logs, Verilator builds and vectors go to $IC705_SIM_OUT (default: this directory).
cd "$(dirname "$0")"
OUT=${IC705_SIM_OUT:-.}
mkdir -p "$OUT"
rc=0
python3 ../model/gen_tables.py --check || rc=1
python3 ../model/gen_m2.py --check || rc=1
for t in test_units.py test_adcfifo.py test_ddc.py test_chains.py test_duc.py test_top.py test_scope_wide.py test_own16.py test_wide.py test_link.py test_dvboot.py test_dcsync.py test_rds.py test_disc.py; do
  echo "== $t"
  python3 $t > "$OUT/$t.log" 2>&1 || rc=1
  grep -E '^(PASS|FAIL|----)' "$OUT/$t.log"
done
exit $rc
