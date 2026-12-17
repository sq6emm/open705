#!/bin/sh
# Offset tolerance and multi-signal runs (inside gcc:13); results in out/digi/tolerance.txt
D=$(cd "$(dirname "$0")/.." && pwd)
NAME=tol "$D/tools/host.sh" sh -c '
S=/o/host/sweep_pm
run() { echo "$1 $2=$3 $(env $2=$3 $S $1 $4 $5 7 2>/dev/null | cut -d" " -f3-5)"; }
{
echo "# time offset (s) at fixed SNR, 40 trials each"
for dt in -2.5 -2 -1.5 -1 0 1 1.5 2 2.5 3; do echo "ft8 -15 $dt"; echo "wspr -26 $dt"; echo "jt4a -20 $dt"; echo "pi4 -19 $dt"; done | xargs -P 24 -L 1 sh -c "echo \"\$0 snr=\$1 SWEEP_DT=\$2 \$(SWEEP_DT=\$2 $S \$0 \$1 40 7 2>/dev/null | cut -d\" \" -f3-5)\"" | sort -k1,1 -k3.10g
echo "# tone-0 frequency (Hz) at fixed SNR, 40 trials each (default search bands)"
for f in 100 200 300 1000 2000 2800 3000 3200; do echo "ft8 -15 $f"; done | xargs -P 24 -L 1 sh -c "echo \"\$0 snr=\$1 SWEEP_F=\$2 \$(SWEEP_F=\$2 $S \$0 \$1 40 7 2>/dev/null | cut -d\" \" -f3-5)\"" | sort -k3.9g
for f in 1380 1400 1450 1500 1550 1590 1610; do echo "wspr -26 $f"; done | xargs -P 24 -L 1 sh -c "echo \"\$0 snr=\$1 SWEEP_F=\$2 \$(SWEEP_F=\$2 $S \$0 \$1 40 7 2>/dev/null | cut -d\" \" -f3-5)\"" | sort -k3.9g
for f in 550 600 700 1000 1300 1400 1450; do echo "jt4a -20 $f"; done | xargs -P 24 -L 1 sh -c "echo \"\$0 snr=\$1 SWEEP_F=\$2 \$(SWEEP_F=\$2 $S \$0 \$1 40 7 2>/dev/null | cut -d\" \" -f3-5)\"" | sort -k3.9g
for f in 350 400 500 683 900 960 1000; do echo "pi4 -19 $f"; done | xargs -P 24 -L 1 sh -c "echo \"\$0 snr=\$1 SWEEP_F=\$2 \$(SWEEP_F=\$2 $S \$0 \$1 40 7 2>/dev/null | cut -d\" \" -f3-5)\"" | sort -k3.9g
echo "# FT8 scenes: N signals per period, SNR uniform in -16 .. -1 dB, dt +-0.5 s, 20 periods each (ok/trials count signals)"
for n in 5 10 20 30 40; do echo "$n"; done | xargs -P 24 -L 1 sh -c "echo \"ft8 NSIG=\$0 \$(SWEEP_NSIG=\$0 $S ft8 -16 20 7 2>/dev/null | cut -d\" \" -f3-5,7)\"" | sort -t= -k2g
echo "# inputs: FT8 at -19 dB, 200 trials each"
for i in real12 real48 iq12 real8; do echo $i; done | xargs -P 4 -L 1 sh -c "$S ft8 -19 200 3 \$0 2>/dev/null"
} > /o/tolerance.txt; cat /o/tolerance.txt'
