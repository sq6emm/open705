#!/bin/sh
# Decode-probability sweeps (inside gcc:13).   tools/sweep.sh <mode> <snr_from> <snr_to> <step> <trials_per_job> <jobs_per_point> [input] [parallel]
# e.g.  tools/sweep.sh ft8 -17 -24 -1 25 8      -> 200 trials per SNR point; result lines in out/digi/sweep_<mode>[_input].txt
D=$(cd "$(dirname "$0")/.." && pwd)
M=$1; A=$2; B=$3; S=$4; T=$5; J=$6; IN=${7:-real12}; P=${8:-24}
F=/o/sweep_${M}$( [ "$IN" = real12 ] || echo _$IN ).txt
NAME=sweep_$M$IN "$D/tools/host.sh" sh -c "
  for snr in \$(seq -- $A $S $B); do for j in \$(seq 1 $J); do echo \"\$snr \$j\"; done; done |
  xargs -P $P -L 1 sh -c '/o/host/sweep_pm $M \$0 $T \$1 $IN 2>>/o/sweep_false.txt' > /o/sweep_raw_$M$IN.txt
  awk '{ split(\$2,a,\"=\"); split(\$3,b,\"=\"); split(\$4,c,\"=\"); split(\$5,d,\"=\"); split(\$7,e,\"=\"); ok[a[2]]+=b[2]; n[a[2]]+=c[2]; f[a[2]]+=d[2]; ms[a[2]]+=e[2]; k[a[2]]++ }
       END { for (s in n) printf \"%s snr=%s ok=%d trials=%d p=%.3f false=%d ms_per_decode=%.0f\n\", \"$M\", s, ok[s], n[s], ok[s]/n[s], f[s], ms[s]/k[s] }' /o/sweep_raw_$M$IN.txt | sort -t= -k2 -g -r > $F
  cat $F"
