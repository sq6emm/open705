/* sweep_dvbs.c - measured Es/N0 thresholds of the DVB-S receiver (host): per case and code rate the lowest Es/N0
 * (0.25 dB steps) from which the transport stream is error free (no wrong, no uncorrectable packet, >= 2000 packets
 * delivered of 2400 sent) and stays so for the next 0.5 dB.  Carrier offset 5 % of the symbol rate, clock 20 ppm.
 * GPL-3.0-or-later.   sweep_dvbs [packets]  */
#include "thd.h"

int main(int argc, char **argv)
{
    uint32_t npk = argc > 1 ? (uint32_t)atoi(argv[1]) : 2400;
    static const struct { const char *name; double fs, rs; int bits; } C[2] = {
        { "125 kS/s @ 192 kS/s s16", 192000, 125000, 16 }, { "250 kS/s @ 384 kS/s s8", 384000, 250000, 8 } };
    static const double theory[5] = { 4.15, 5.89, 6.91, 7.86, 8.48 };   /* EN 300 421 table 5 Eb/N0 (4.5 5.0 5.5 6.0 6.4 dB) + 10 log10(2 R 188/204) */
    static const char *rn[5] = { "1/2", "2/3", "3/4", "5/6", "7/8" };
    for (int c = 0; c < 2; c++)
        for (int rate = 0; rate < 5; rate++) {
            double thr = -1; int okrun = 0; char line[512] = ""; double acq = 0;
            for (double e = theory[rate] - 4.0; e < theory[rate] + 4.01; e += 0.25) {
                chan_t ch = { C[c].fs, C[c].rs, (dvbs_rate_t)rate, npk, e, 0.05, 20, C[c].bits, C[c].bits == 8 ? 25 : 2500, 0, (uint64_t)(100 + c * 10 + rate) };
                run_t o = chan_run(&ch, (dvbs_rate_t)rate, 4800);
                int ok = o.c.started && !o.c.bad && !o.c.uncorr && o.c.good >= npk - 400;
                snprintf(line + strlen(line), sizeof line - strlen(line), " %.2f:%s", e, ok ? "ok" : o.c.started ? "err" : "-");
                if (ok) { if (!okrun) { thr = e; acq = o.c.sym_at_first / C[c].rs; } if (++okrun == 3) break; } else okrun = 0;
            }
            printf("%s rate %s: error free from Es/N0 %.2f dB (EN 300 421 figure %.2f dB, margin %+.2f dB), first packet after %.3f s  [%s ]\n",
                   C[c].name, rn[rate], thr, theory[rate], theory[rate] - thr, acq, line);
            fflush(stdout);
        }
    return 0;
}
