/* open705 module m_lftime - host harness: the firmware's own decoder sources (main/diag/m_lftime_ecz*.c, m_lftime_dcf.c,
 * m_lftime_sintab.c) built natively, fed with 8 kHz 16-bit mono samples as the firmware gets them from the audio
 * stream (sets of 400). Used by emu/diag/test_m_lftime.py (tests host_* / ref_*).
 *   lft_host eczas file.raw      raw s16le, 8 kHz
 *   lft_host dcf77 file.raw
 *   lft_host dcfbits             stdin: lines of 59 characters 0 1 2 (+ optional " soft" 0..255 for all) -> decode
 *   lft_host eczbits N3 TZ FLAGS the 96 bits of a frame by the core's own frame_build()
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "m_lftime_ecz.h"
#include "m_lftime_dcf.h"

void ecz_yield(void) { }

static const char *TK[] = { "ACCEPT", "SYNC", "STEP", "CAND", "REJECT" };
static const char *KIND[] = { "?", "FRAME", "CONF", "BAD", "IMPL", "NOTTIME" };

static int run_eczas(FILE *f)
{
    static ecz_rx_t e;
    int16_t x[400];
    size_t n;
    long long total = 0;
    int synced = 0;
    uint32_t sec = 0, us = 0;
    ecz_rx_init(&e);
    while ((n = fread(x, 2, 400, f)) > 0) {
        struct ecz_event ev;
        ecz_rx_samples(&e, x, (uint32_t)n);
        total += (long long)n;
        while (ecz_rx_work(&e, &ev)) {
            printf("EV t=%.4f kind=%s tk=%s N=%u snr=%d rs=%d chase=%d corr=%.2f tz=%d ls=%d lss=%d tzc=%d sk=%d\n", (double)ev.tick / FCY_HZ,
                   KIND[ev.kind], ev.kind == ECZ_EV_FRAME || ev.kind == ECZ_EV_CONFIRMED ? TK[ev.tk] : "-", ev.fi.n3, ev.fi.snr_db,
                   ev.fi.rs_fixed, ev.fi.chase_flips, ev.corr_q10 / 1024.0, ev.fi.tz, ev.fi.ls, ev.fi.lss, ev.fi.tzc, ev.fi.sk);
            if (!synced && e.tk.synced) { synced = 1; printf("SYNC t=%.4f\n", (double)total / 8000.0); }
        }
    }
    {
        int ok = tk_time(&e.tk, ecz_rx_now(&e), &sec, &us);
        printf("END samples=%lld synced=%d utc=%u usec=%u ok=%u bad=%u conf=%u impl=%u rej=%u nottime=%u steps=%u cn0=%d level=%d pll=%d f=%.2f\n",
               total, ok, sec, us, e.n_ok, e.n_bad, e.n_conf, e.n_implausible, e.n_rejected, e.n_not_time, e.tk.n_steps,
               ecz_rx_cn0_db(&e), ecz_rx_level_db(&e), (int)e.dsp.pll_state, dsp_carrier_centihz(&e.dsp) / 100.0);
    }
    return 0;
}

static int run_dcf(FILE *f)
{
    static dcf_rx_t d;
    int16_t x[400];
    size_t n;
    long long total = 0;
    uint32_t sec = 0, us = 0;
    dcf_rx_init(&d);
    while ((n = fread(x, 2, 400, f)) > 0) {
        int ev;
        dcf_rx_samples(&d, x, (uint32_t)n);
        total += (long long)n;
        ev = dcf_rx_events(&d);
        if (ev & 8) printf("MARK t=%.3f edge=%d depth=%d\n", (double)total / 8000.0, (int)d.edge, dcf_rx_depth_pct(&d));
        if (ev & 1) printf("MIN t=%.3f utc=%u cest=%d a1=%d a2=%d fixed=%d local=%02d-%02d-%02d %02d:%02d wd=%d\n", (double)total / 8000.0, d.last.utc,
                           d.last.cest, d.last.a1, d.last.a2, d.last.fixed, d.last.year, d.last.mon, d.last.day, d.last.hour, d.last.min, d.last.wday);
        if (ev & 2) printf("MINBAD t=%.3f err=%d (%s)\n", (double)total / 8000.0, d.last_err, dcf_errtext(d.last_err));
        if (ev & 4) printf("SYNC t=%.3f utc=%u steps=%u\n", (double)total / 8000.0, d.anchor.utc, d.n_steps);
    }
    {
        int ok = dcf_rx_time(&d, total, &sec, &us);
        printf("END samples=%lld synced=%d utc=%u usec=%u ok=%u bad=%u confirmed=%u rej=%u steps=%u leap=%u nodip=%u secs=%u depth=%d level=%d cn0=%d a2=%d cest=%d\n",
               total, ok, sec, us, d.n_ok, d.n_bad, d.n_confirmed, d.n_rejected, d.n_steps, d.n_leap, d.n_nodip, d.nsec,
               dcf_rx_depth_pct(&d), dcf_rx_level_db(&d), dcf_rx_cn0_db(&d), d.anchor.a2, d.anchor.cest);
    }
    return 0;
}

static int run_dcfbits(void)
{
    char line[256];
    while (fgets(line, sizeof line, stdin)) {
        uint8_t v[59], soft[59];
        struct dcf_time t;
        int k, r, s = 255;
        if (strlen(line) < 59) continue;
        for (k = 0; k < 59; k++) v[k] = (uint8_t)(line[k] - '0');
        if (line[59] == ' ' && line[60] >= '0' && line[60] <= '9') s = atoi(line + 60);
        for (k = 0; k < 59; k++) soft[k] = (uint8_t)s;
        /* " w<k>=<soft>" entries override single bits */
        { char *p = line + 59; while ((p = strstr(p, " w")) != 0) { int kk = atoi(p + 2); char *q = strchr(p, '='); if (q && kk >= 0 && kk < 59) soft[kk] = (uint8_t)atoi(q + 1); p += 2; } }
        memset(&t, 0, sizeof t);
        r = dcf_decode_minute(v, soft, &t);
        printf("R %d utc=%u cest=%d a1=%d a2=%d fixed=%d\n", r, t.utc, t.cest, t.a1, t.a2, t.fixed);
    }
    return 0;
}

int main(int argc, char **argv)
{
    FILE *f;
    if (argc >= 2 && !strcmp(argv[1], "dcfbits")) return run_dcfbits();
    if (argc >= 5 && !strcmp(argv[1], "eczbits")) {
        uint8_t bits[FRAME_BITS];
        int k;
        frame_build((uint32_t)strtoul(argv[2], 0, 0), (uint8_t)atoi(argv[3]), (uint8_t)strtoul(argv[4], 0, 0), bits);
        for (k = 0; k < FRAME_BITS; k++) putchar('0' + bits[k]);
        putchar('\n');
        return 0;
    }
    if (argc < 3) { fprintf(stderr, "usage: lft_host eczas|dcf77 file.raw | dcfbits | eczbits N3 TZ FLAGS\n"); return 2; }
    f = fopen(argv[2], "rb");
    if (!f) { perror(argv[2]); return 2; }
    return !strcmp(argv[1], "eczas") ? run_eczas(f) : run_dcf(f);
}
