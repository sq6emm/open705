/* open705 - host tests of the continuous decoders (main/firmware/dg/dec_*.c): generated signals of known content, clean and at
 * a hard SNR, noise only (no false lines). GPL-3.
 *     scripts/dk.sh dectest sh main/firmware/dg/test/run.sh [test-name-prefix ...]
 * Prints one line per test (PASS / FAIL + details); exit code = failures. `wav <name> <dir>`: write the test's signals as WAV
 * files (8 kS/s) for the reference decoders (tools/dec2ref). */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "dg_dec.h"
#include "gen.h"

static char got[16384]; static int ngot, nlines;
static float last_freq, last_snr;
static void collect(void *u, const char *t, float f, float snr, int q, int aux)
{
    (void)u; (void)q; (void)aux;
    int l = (int)strlen(t);
    if (ngot + l + 2 < (int)sizeof got) { if (ngot) got[ngot++] = ' '; memcpy(got + ngot, t, (size_t)l); ngot += l; got[ngot] = 0; }
    nlines++; last_freq = f; last_snr = snr;
    if (getenv("DEC_VERBOSE")) printf("    line f=%.1f snr=%.1f q=%d aux=%d: %s\n", f, snr, q, aux, t);
}
static const char *wavdir;

typedef uint32_t (*bytes_fn)(int);
typedef int (*init_fn)(void *, uint32_t, int, const struct dec_io *);
typedef void (*audio_fn)(void *, const int16_t *, uint32_t);
static double cpu_s;
/* run a decoder over an 8 kS/s signal (peak at 0.5 of full scale); the collected text in got */
static int run_audio(bytes_fn by, init_fn in, audio_fn au, int sub, const struct sig *s, const char *wavname)
{
    struct dec_io io = { collect, 0 };
    uint32_t n = by(sub); void *m; int16_t *pcm; clock_t c0;
    if (!n) return -1;
    m = aligned_alloc(8, (n + 7) & ~7u);
    if (in(m, n, sub, &io)) { free(m); return -2; }
    pcm = malloc(s->n * 2 + 2); sig_to_s16(s, pcm, 0.5);
    if (wavdir && wavname) { char p[512]; snprintf(p, sizeof p, "%s/%s.wav", wavdir, wavname); sig_write_wav(s, p, 0.5); }
    ngot = 0; got[0] = 0; nlines = 0;
    c0 = clock();
    for (size_t i = 0; i < s->n; i += 400) au(m, pcm + i, (uint32_t)(s->n - i < 400 ? s->n - i : 400));
    { int16_t z[400] = { 0 }; for (int k = 0; k < 80; k++) au(m, z, 400); }   /* 4 s of silence: the tail flushed */
    cpu_s = (double)(clock() - c0) / CLOCKS_PER_SEC;
    free(pcm); free(m);
    return 0;
}

/* character error rate: Levenshtein(got, want) / len(want), case folded, runs of spaces as one */
static void norm(const char *a, char *o, int cap, int upper)
{
    int n = 0, sp = 1;
    for (; *a && n < cap - 1; a++) {
        char c = *a == '\r' || *a == '\n' ? ' ' : *a;
        if (upper && c >= 'a' && c <= 'z') c -= 32;
        if (c == ' ') { if (sp) continue; sp = 1; } else sp = 0;
        o[n++] = c;
    }
    while (n && o[n - 1] == ' ') n--;
    o[n] = 0;
}
static int free_prefix;             /* 1: characters missing at the start (acquisition) cost nothing - counted in cer_lost instead */
static double cer_lost;
static double cer(const char *gotp, const char *want, int upper)
{
    static char a[16384], b[16384]; static int d[2][16384];
    int na, nb;
    norm(gotp, a, sizeof a, upper); norm(want, b, sizeof b, upper);
    na = (int)strlen(a); nb = (int)strlen(b);
    for (int j = 0; j <= nb; j++) d[0][j] = free_prefix ? 0 : j;
    cer_lost = nb ? 1.0 - (double)na / nb : 0;
    for (int i = 1; i <= na; i++) {
        int *c = d[i & 1], *p = d[(i - 1) & 1];
        c[0] = i;
        for (int j = 1; j <= nb; j++) { int v = p[j - 1] + (a[i - 1] != b[j - 1]); if (p[j] + 1 < v) v = p[j] + 1; if (c[j - 1] + 1 < v) v = c[j - 1] + 1; c[j] = v; }
    }
    return nb ? (double)d[na & 1][nb] / nb : (na ? 1.0 : 0.0);
}

static int fails, runs;
static void report(const char *name, int pass, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));
#include <stdarg.h>
static void report(const char *name, int pass, const char *fmt, ...)
{
    va_list ap; runs++; if (!pass) fails++;
    printf("%s %-28s ", pass ? "PASS" : "FAIL", name);
    va_start(ap, fmt); vprintf(fmt, ap); va_end(ap);
    printf("\n"); fflush(stdout);
}

/* ================================================================ Olivia / Contestia */
static const char *OLI_NAMES[5] = { "8-250", "16-500", "32-1000", "8-500", "16-1000" };
static const char *TXT = "CQ CQ CQ DE SQ6EMM SQ6EMM JO81LC PSE K\r\nTHE QUICK BROWN FOX JUMPS OVER THE LAZY DOG 0123456789\r\n";
static void t_olivia_one(int sub, double snr, double off, double max_cer, const char *tag)
{
    struct sig s; char name[64], wn[64]; double r, c;
    sig_init(&s, 8000); sig_silence(&s, 1.3);
    {   size_t a = s.n; gen_olivia(&s, sub, TXT, 1500.0 + off, 11u + (uint32_t)sub); r = sig_rms(&s, a, s.n); }
    sig_silence(&s, 2.0);
    if (snr < 90) sig_awgn(&s, r, snr, 5u + (uint32_t)sub);
    snprintf(name, sizeof name, "%s_%s_%s", sub & 0x10 ? "contestia" : "olivia", OLI_NAMES[sub & 7], tag);
    snprintf(wn, sizeof wn, "%s", name);
    run_audio(olivia_bytes, olivia_init, olivia_audio, sub, &s, wn);
    c = cer(got, TXT, 1);
    report(name, c <= max_cer && (snr < 90 || fabs(last_freq - 1500.0 - off) < 20.0), "cer %.3f (max %.2f) lines %d f %.1f snr %.1f cpu %.1f%% of real time | %.60s",
           c, max_cer, nlines, last_freq, last_snr, 100.0 * cpu_s / (s.n / 8000.0 + 4.0), got);
    sig_free(&s);
}
static void t_olivia(void)
{
    for (int k = 0; k < 5; k++) t_olivia_one(k, 99, 37.0, 0.02, "clean");
    for (int k = 0; k < 5; k++) t_olivia_one(0x10 | k, 99, -45.0, 0.02, "clean");
    /* hard: below the noise in 2500 Hz (fldigi's published thresholds: 8/250 about -10 dB, 32/1000 about -13 dB) */
    t_olivia_one(0, -9.0, 10.0, 0.05, "snr-9");
    t_olivia_one(2, -12.0, -20.0, 0.05, "snr-12");
    t_olivia_one(1, -10.0, 0.0, 0.05, "snr-10");
    t_olivia_one(0x10, -7.0, 0.0, 0.08, "snr-7");
}
static void t_olivia_noise(void)
{
    for (int k = 0; k < 5; k++) {
        struct sig s; char name[64];
        sig_init(&s, 8000); sig_silence(&s, 120.0); sig_awgn(&s, 0.1, 0.0, 99u + (uint32_t)k);
        run_audio(olivia_bytes, olivia_init, olivia_audio, k | (k == 4 ? 0x10 : 0), &s, 0);
        snprintf(name, sizeof name, "olivia_noise_%s%s", OLI_NAMES[k], k == 4 ? "_contestia" : "");
        report(name, ngot <= 3, "%d chars in 120 s of noise: '%.40s'", ngot, got);
        sig_free(&s);
    }
}

/* ================================================================ MFSK16 / MFSK32 */
static void t_mfsk_one(int sub, double snr, double off, double max_cer, const char *tag)
{
    struct sig s; char name[64]; double r, c;
    sig_init(&s, 8000); sig_silence(&s, getenv("DEC_PRE") ? atof(getenv("DEC_PRE")) : 0.7);
    {   size_t a = s.n; gen_mfsk(&s, sub, TXT, 1500.0 + off); r = sig_rms(&s, a, s.n); }
    sig_silence(&s, 1.0);
    if (snr < 90) sig_awgn(&s, r, snr, 77u + (uint32_t)sub);
    snprintf(name, sizeof name, "mfsk%d_%s", sub ? 32 : 16, tag);
    run_audio(mfsk_bytes, mfsk_init, mfsk_audio, sub, &s, name);
    free_prefix = 1; c = cer(got, TXT, 0); free_prefix = 0;
    if (cer_lost > 0.12) c = 1.0;           /* (at most ~10 characters lost while acquiring) */
    report(name, c <= max_cer && fabs(last_freq - 1500.0 - off) < 8.0, "cer %.3f (max %.2f) lines %d f %.1f snr %.1f cpu %.1f%% | %.60s",
           c, max_cer, nlines, last_freq, last_snr, 100.0 * cpu_s / (s.n / 8000.0 + 4.0), got);
    sig_free(&s);
}
static void t_mfsk(void)
{
    if (getenv("DEC_ONE")) { int sb = 0; double sn = 99, of = 0; sscanf(getenv("DEC_ONE"), "%d,%lf,%lf", &sb, &sn, &of); t_mfsk_one(sb, sn, of, 0.05, "one"); return; }
    /* (the first characters go while the hypothesis settles and the squelch holds: up to 5 % of this text) */
    t_mfsk_one(0, 99, 0.0, 0.05, "clean");
    t_mfsk_one(1, 99, 0.0, 0.05, "clean");
    t_mfsk_one(0, 99, 63.3, 0.05, "clean_off63");
    t_mfsk_one(1, 99, -121.7, 0.05, "clean_off-122");
    t_mfsk_one(0, -10.0, 17.0, 0.03, "snr-10");
    if (getenv("DEC_SWEEP")) for (int k = -14; k <= -4; k += 2) { char tg[16]; snprintf(tg, sizeof tg, "sweep%d", k); t_mfsk_one(0, k, 17.0, 0.05, tg); t_mfsk_one(1, k, 17.0, 0.05, tg); }
    t_mfsk_one(1, -8.0, -30.0, 0.03, "snr-8");
}
static void t_mfsk_noise(void)
{
    for (int k = 0; k < 2; k++) {
        struct sig s; char name[64];
        sig_init(&s, 8000); sig_silence(&s, 120.0); sig_awgn(&s, 0.1, 0.0, 199u + (uint32_t)k);
        run_audio(mfsk_bytes, mfsk_init, mfsk_audio, k, &s, 0);
        snprintf(name, sizeof name, "mfsk%d_noise", k ? 32 : 16);
        report(name, ngot <= 3, "%d chars in 120 s of noise: '%.40s'", ngot, got);
        sig_free(&s);
    }
}

/* ================================================================ DSC */
typedef void (*iq_fn)(void *, const int32_t *, uint32_t);
static int run_iq(bytes_fn by, init_fn in, iq_fn fn, int sub, const struct iqsig *q)
{
    struct dec_io io = { collect, 0 };
    uint32_t n = by(sub); void *m; int32_t *b; clock_t c0;
    m = aligned_alloc(8, (n + 7) & ~7u);
    if (in(m, n, sub, &io)) { free(m); return -2; }
    b = malloc(q->n * 8 + 8); iq_to_i32(q, b, 2.0e8);
    ngot = 0; got[0] = 0; nlines = 0; c0 = clock();
    for (size_t i = 0; i < q->n; i += 600) fn(m, b + 2 * i, (uint32_t)(q->n - i < 600 ? q->n - i : 600));
    cpu_s = (double)(clock() - c0) / CLOCKS_PER_SEC;
    free(b); free(m);
    return 0;
}
/* MMSI 261234560 = 26 12 34 56 00; position 0 51 07 016 58 (NE, 51-07N 016-58E); time 12:34; nature 105 sinking; F3E (100) */
static const int DSC_DISTRESS[] = { 26, 12, 34, 56, 0, 105, 5, 10, 70, 16, 58, 12, 34, 100 };
static const int DSC_INDIV[] = { 0, 21, 91, 0, 0, 100, 21, 12, 34, 56, 70, 100, 126 };   /* to 002191000, routine, fm 211234567, F3E/G3E */
static const int DSC_ALL[] = { 108, 26, 12, 34, 56, 0, 100, 126 };                         /* all ships, safety, fm 261234560 */
static void t_dsc_hf(int fmt, const int *c, int nc, int eos, double snr, double off, const char *want, const char *tag)
{
    static uint8_t bits[4096]; struct sig s; char name[64]; double r; size_t a; int nb;
    nb = gen_dsc_bits(bits, (int)sizeof bits, fmt, c, nc, eos, 200);
    sig_init(&s, 8000); sig_silence(&s, 0.5); a = s.n;
    gen_fsk(&s, bits, nb, 100.0, 1615.0 + off, 1785.0 + off);   /* Y = 1 the lower tone */
    r = sig_rms(&s, a, s.n); sig_silence(&s, 0.5);
    if (snr < 90) sig_awgn(&s, r, snr, 321u + (uint32_t)fmt);
    snprintf(name, sizeof name, "dsc_hf_%s", tag);
    run_audio(dsc_bytes, dsc_init, dsc_audio, 0, &s, name);
    report(name, strstr(got, want) != 0 && !strstr(got, "ECC!"), "%d bits, lines %d cpu %.2f%% | %s", nb, nlines, 100.0 * cpu_s / (s.n / 8000.0 + 4), got);
    sig_free(&s);
}
static void t_dsc_vhf(int fmt, const int *c, int nc, int eos, double cnr, double off, const char *want, const char *tag)
{
    static uint8_t bits[4096]; struct sig s; struct iqsig q; char name[64]; int nb;
    nb = gen_dsc_bits(bits, (int)sizeof bits, fmt, c, nc, eos, 20);
    sig_init(&s, 12000); sig_silence(&s, 0.2);
    gen_fsk(&s, bits, nb, 1200.0, 1300.0, 2100.0);              /* Y = 1 = 1300 Hz */
    sig_silence(&s, 0.2);
    iq_init(&q); iq_silence(&q, 0.1); gen_fm(&q, &s, 2400.0, off); iq_silence(&q, 0.1);
    if (cnr < 90) iq_awgn(&q, cnr, 12000.0, 77u + (uint32_t)fmt);
    snprintf(name, sizeof name, "dsc_vhf_%s", tag);
    run_iq(dsc_bytes, dsc_init, dsc_iq, 1, &q);
    report(name, strstr(got, want) != 0 && !strstr(got, "ECC!"), "%d bits, lines %d cpu %.2f%% | %s", nb, nlines, 100.0 * cpu_s / (q.n / 12000.0), got);
    sig_free(&s); iq_free(&q);
}
static void t_dsc(void)
{
    const char *d1 = "DISTRESS fm 261234560 SINKING 51-07N 016-58E 12:34Z TP";
    t_dsc_hf(112, DSC_DISTRESS, 14, 127, 99, 0, d1, "distress_clean");
    t_dsc_hf(120, DSC_INDIV, 13, 117, 99, 7, "INDIV 002191000 RTN fm 211234567 F3E/G3E ACK RQ", "indiv_clean");
    if (getenv("DEC_SWEEP")) for (int k = 12; k >= -9; k -= 3) { char tg[24]; snprintf(tg, sizeof tg, "sweep%d", k); t_dsc_hf(112, DSC_DISTRESS, 14, 127, k, -8, d1, tg); t_dsc_vhf(112, DSC_DISTRESS, 14, 127, k, 100, d1, tg); }
    t_dsc_hf(112, DSC_DISTRESS, 14, 127, -3.0, -8, d1, "distress_snr-3");
    t_dsc_hf(116, DSC_ALL, 8, 127, 0.0, 5, "ALL SHIPS SAFETY fm 261234560 F3E/G3E EOS", "allships_snr0");
    t_dsc_vhf(112, DSC_DISTRESS, 14, 127, 99, 0, d1, "distress_clean");
    t_dsc_vhf(116, DSC_ALL, 8, 127, 12.0, 350.0, "ALL SHIPS SAFETY fm 261234560 F3E/G3E EOS", "allships_cnr12_off350");
    t_dsc_vhf(120, DSC_INDIV, 13, 117, 10.0, -500.0, "INDIV 002191000 RTN fm 211234567 F3E/G3E ACK RQ", "indiv_cnr10");
    {   struct sig s; sig_init(&s, 8000); sig_silence(&s, 120.0); sig_awgn(&s, 0.1, 0.0, 9);
        run_audio(dsc_bytes, dsc_init, dsc_audio, 0, &s, 0);
        report("dsc_hf_noise", nlines == 0, "%d lines in 120 s of noise: %.60s", nlines, got); sig_free(&s); }
}

/* ================================================================ POCSAG */
static const struct pmsg PMSG[3] = { { 1234567, 0, "0123456789", 0 }, { 2050001, 3, "HELLO FROM OPEN705: POCSAG ALPHA TEST 73", 1 }, { 123, 2, "", 0 } };
static void t_pocsag_one(int baud, double cnr, double off, int low, const char *tag)
{
    static uint8_t bits[16384]; struct sig s; struct iqsig q; char name[64]; int nb, okk;
    nb = gen_pocsag_bits(bits, (int)sizeof bits, PMSG, 3);
    sig_init(&s, 12000); sig_silence(&s, 0.1); gen_nrz(&s, bits, nb, baud, low); sig_silence(&s, 0.1);
    iq_init(&q); iq_silence(&q, 0.2); gen_fm(&q, &s, 4500.0, off); iq_silence(&q, 0.2);
    if (cnr < 90) iq_awgn(&q, cnr, 12000.0, 55u + (uint32_t)baud);
    snprintf(name, sizeof name, "pocsag%d_%s", baud, tag);
    if (wavdir) {                                            /* the discriminator audio for multimon-ng (22050 Hz) */
        struct sig w; char p[512]; sig_init(&w, 22050); sig_silence(&w, 0.2); gen_nrz(&w, bits, nb, baud, low); sig_silence(&w, 0.2);
        snprintf(p, sizeof p, "%s/%s.wav", wavdir, name); sig_write_wav(&w, p, 0.7); sig_free(&w);
    }
    run_iq(pocsag_bytes, pocsag_init, pocsag_iq, 0, &q);
    { char *w = got, *r = got; for (; *r; r++) if (*r != ' ') *w++ = *r; *w = 0; }   /* (lines joined: compared without spaces) */
    okk = strstr(got, "1234567F0N:0123456789") && strstr(got, "2050001F3A:HELLOFROMOPEN705:POCSAGALPHATEST73")
          && strstr(got, "123F2TONE") && !strstr(got, "?");
    report(name, okk, "%d bits, lines %d cpu %.2f%% | %s", nb, nlines, 100.0 * cpu_s / (q.n / 12000.0), got);
    sig_free(&s); iq_free(&q);
}
static void t_pocsag(void)
{
    t_pocsag_one(512, 99, 0, 1, "clean");
    t_pocsag_one(1200, 99, 0, 1, "clean");
    t_pocsag_one(2400, 99, 0, 1, "clean");
    t_pocsag_one(1200, 99, 300, 0, "inverted_off300");
    t_pocsag_one(512, 10, -400, 1, "cnr10");
    t_pocsag_one(1200, 12, 200, 1, "cnr12");
    t_pocsag_one(2400, 14, 0, 0, "cnr14_inv");
    {   struct iqsig q; iq_init(&q); iq_silence(&q, 60.0); iq_awgn(&q, -10.0, 12000.0, 5);
        run_iq(pocsag_bytes, pocsag_init, pocsag_iq, 0, &q);
        report("pocsag_noise", nlines == 0, "%d lines in 60 s of noise: %.60s", nlines, got); iq_free(&q); }
}

/* ================================================================ AX.25 1200 */
static void t_ax25_one(double cnr, double off, const char *tag, const char *want1)
{
    static uint8_t tn[8192]; struct sig s; struct iqsig q; char name[64]; int nt;
    const char *info = "!5107.00N/01658.00E-open705 AX.25 test, satellite telemetry style payload 0123456789";
    nt = gen_ax25_tones(tn, (int)sizeof tn, "SQ6EMM-7", "APRS", "WIDE1-1,WIDE2-1", info, 30);
    sig_init(&s, 12000); sig_silence(&s, 0.1); gen_fsk(&s, tn, nt, 1200.0, 1200.0, 2200.0); sig_silence(&s, 0.1);
    if (wavdir) {                                            /* the AFSK audio for direwolf atest (48 kHz) */
        struct sig w; char p[512]; sig_init(&w, 48000); sig_silence(&w, 0.2); gen_fsk(&w, tn, nt, 1200.0, 1200.0, 2200.0); sig_silence(&w, 0.2);
        snprintf(p, sizeof p, "%s/ax25_%s.wav", wavdir, tag); sig_write_wav(&w, p, 0.7); sig_free(&w);
    }
    iq_init(&q); iq_silence(&q, 0.5); gen_fm(&q, &s, 3000.0, off); iq_silence(&q, 0.3);
    if (cnr < 90) iq_awgn(&q, cnr, 12000.0, 61u);
    snprintf(name, sizeof name, "ax25_%s", tag);
    run_iq(ax25_bytes, ax25_init, ax25_iq, 0, &q);
    {   const char *d = strstr(got, "df"); int df = d ? atoi(d + 2) : 99999; char ns[16384]; int k = 0;
        for (const char *r = got; *r && k < (int)sizeof ns - 1; r++) if (*r != ' ') ns[k++] = *r;   /* (lines joined: no spaces) */
        ns[k] = 0;
        report(name, strstr(got, want1) && fabs(df - off) < 60 && strstr(ns, "open705AX.25test,satellitetelemetrystylepayload0123456789"),
               "%d tones, lines %d cpu %.2f%% df %d (true %.0f) | %s", nt, nlines, 100.0 * cpu_s / (q.n / 12000.0), df, off, got); }
    sig_free(&s); iq_free(&q);
}
static void t_ax25(void)
{
    t_ax25_one(99, 0, "clean", "SQ6EMM-7>APRS,WIDE1-1,WIDE2-1: df");
    t_ax25_one(99, 1500, "doppler1500", "SQ6EMM-7>APRS,WIDE1-1,WIDE2-1: df+");
    t_ax25_one(12, -900, "cnr12_doppler-900", "SQ6EMM-7>APRS,WIDE1-1,WIDE2-1: df-");
    {   struct iqsig q; iq_init(&q); iq_silence(&q, 60.0); iq_awgn(&q, -10.0, 12000.0, 6);
        run_iq(ax25_bytes, ax25_init, ax25_iq, 0, &q);
        report("ax25_noise", nlines == 0, "%d lines in 60 s of noise: %.60s", nlines, got); iq_free(&q); }
}

static const struct { const char *name; void (*fn)(void); } TESTS[] = {
    { "ax25", t_ax25 },
    { "pocsag", t_pocsag },
    { "dsc", t_dsc },
    { "olivia", t_olivia }, { "olivia_noise", t_olivia_noise }, { "mfsk", t_mfsk }, { "mfsk_noise", t_mfsk_noise },
};
/* `decwav <decoder> <sub> <file.wav>`: decode a mono 16-bit WAV (8000 Hz, or 48000 Hz taken every 6th sample after a
 * crude low pass) - signals from the reference transmitters (tools/dec2ref fldigi_encode) */
static int decwav(const char *dec, int sub, const char *path)
{
    FILE *f = fopen(path, "rb"); uint8_t h[44]; struct sig s; uint32_t fs; int16_t v;
    if (!f || fread(h, 1, 44, f) != 44) { printf("cannot read %s\n", path); return 2; }
    fs = h[24] | h[25] << 8 | h[26] << 16 | (uint32_t)h[27] << 24;
    if (memcmp(h, "RIFF", 4)) { fs = 8000; fseek(f, 0, SEEK_SET); }   /* (raw s16 at 8 kS/s: e.g. the emulator's DEC_CAPTURE) */
    if (!strcmp(dec, "ax25")) {                              /* AFSK audio (48 kHz) -> 12 kS/s -> FM I/Q (3 kHz deviation) -> ax25_iq */
        struct iqsig q; double acc = 0, pk = 1e-9; int k = 0;
        sig_init(&s, 12000);
        while (fread(&v, 2, 1, f) == 1) { acc += v; if (++k == (int)(fs / 12000)) { sig_push(&s, (float)(acc / k)); acc = 0; k = 0; } }
        fclose(f);
        for (size_t i = 0; i < s.n; i++) if (fabs(s.x[i]) > pk) pk = fabs(s.x[i]);
        for (size_t i = 0; i < s.n; i++) s.x[i] /= (float)pk;
        iq_init(&q); iq_silence(&q, 0.3); gen_fm(&q, &s, 3000.0, 400.0); iq_silence(&q, 0.3);
        run_iq(ax25_bytes, ax25_init, ax25_iq, 0, &q);
        printf("ax25 (%u Hz, %.1f s): lines %d | %s\n", fs, s.n / 12000.0, nlines, got);
        sig_free(&s); iq_free(&q);
        return 0;
    }
    sig_init(&s, 8000);
    {   double acc = 0; int k = 0;
        while (fread(&v, 2, 1, f) == 1) {
            if (fs == 8000) { sig_push(&s, v); continue; }
            acc += v; if (++k == (int)(fs / 8000)) { sig_push(&s, (float)(acc / k)); acc = 0; k = 0; }
        } }
    fclose(f);
    if (!strcmp(dec, "olivia")) run_audio(olivia_bytes, olivia_init, olivia_audio, sub, &s, 0);
    else if (!strcmp(dec, "mfsk")) run_audio(mfsk_bytes, mfsk_init, mfsk_audio, sub, &s, 0);
    else { printf("unknown decoder %s\n", dec); return 2; }
    printf("%s sub %d (%u Hz, %.1f s): lines %d f %.1f snr %.1f | %s\n", dec, sub, fs, s.n / 8000.0, nlines, last_freq, last_snr, got);
    sig_free(&s);
    return 0;
}
/* `fix <dir>`: the emulator suite's fixtures (emu/fw/test_fw_dec.py): <dir>/<name>.s16 (8 kS/s mono, little-endian, peak 0.5
 * of full scale) + one line per fixture on stdout: name|dg mode|sub|expected text */
static void fix_one(const char *dir, const char *name, int mode, int sub, struct sig *s, const char *text)
{
    char p[512]; FILE *f; int16_t *b = malloc(s->n * 2 + 2);
    snprintf(p, sizeof p, "%s/%s.s16", dir, name);
    sig_to_s16(s, b, 0.5);
    f = fopen(p, "wb"); fwrite(b, 2, s->n, f); fclose(f); free(b);
    printf("%s|%d|%d|%s\n", name, mode, sub, text);
}
static int fixtures(const char *dir)
{
    static const char *T = "CQ DE SQ6EMM SQ6EMM K";
    struct sig s; double r; size_t a;
    sig_init(&s, 8000); sig_silence(&s, 1.0); a = s.n; gen_olivia(&s, 0, T, 1500.0 + 22.0, 3); r = sig_rms(&s, a, s.n);
    sig_silence(&s, 1.0); sig_awgn(&s, r, -6.0, 41); fix_one(dir, "olivia_8-250", 8, 0, &s, T); sig_free(&s);
    sig_init(&s, 8000); sig_silence(&s, 1.0); gen_olivia(&s, 0x11, T, 1500.0 - 60.0, 4); sig_silence(&s, 1.0);
    fix_one(dir, "contestia_16-500", 9, 1, &s, T); sig_free(&s);
    sig_init(&s, 8000); sig_silence(&s, 1.0); a = s.n; gen_mfsk(&s, 0, "\r\n" "CQ CQ CQ DE SQ6EMM SQ6EMM K\r\n", 1500.0 + 31.0); r = sig_rms(&s, a, s.n);
    sig_silence(&s, 1.0); sig_awgn(&s, r, -4.0, 43); fix_one(dir, "mfsk16", 10, 0, &s, "CQ DE SQ6EMM SQ6EMM K"); sig_free(&s);
    {   static uint8_t bits[4096]; int nb = gen_dsc_bits(bits, (int)sizeof bits, 112, DSC_DISTRESS, 14, 127, 200);
        sig_init(&s, 8000); sig_silence(&s, 0.5); a = s.n; gen_fsk(&s, bits, nb, 100.0, 1615.0 + 4, 1785.0 + 4); r = sig_rms(&s, a, s.n);
        sig_silence(&s, 0.5); sig_awgn(&s, r, 0.0, 47);
        fix_one(dir, "dsc_hf", 11, 0, &s, "DISTRESS fm 261234560 SINKING 51-07N 016-58E 12:34Z TP"); sig_free(&s); }
    {   static uint8_t bits[4096]; struct iqsig q; char p[512]; FILE *f; int16_t *b;
        int nb = gen_dsc_bits(bits, (int)sizeof bits, 120, DSC_INDIV, 13, 117, 20);
        sig_init(&s, 12000); sig_silence(&s, 0.2); gen_fsk(&s, bits, nb, 1200.0, 1300.0, 2100.0); sig_silence(&s, 0.2);
        iq_init(&q); iq_silence(&q, 0.3); gen_fm(&q, &s, 2400.0, 220.0); iq_silence(&q, 0.3); iq_awgn(&q, 14.0, 12000.0, 49);
        b = malloc(q.n * 4 + 4);
        for (size_t i = 0; i < 2 * q.n; i++) { double v = q.x[i] * 8000.0; b[i] = (int16_t)(v > 32767 ? 32767 : v < -32767 ? -32767 : v); }
        snprintf(p, sizeof p, "%s/dsc_vhf.iq16", dir); f = fopen(p, "wb"); fwrite(b, 4, q.n, f); fclose(f); free(b);
        printf("dsc_vhf|11|1|INDIV 002191000 RTN fm 211234567 F3E/G3E ACK RQ|iq\n");
        sig_free(&s); iq_free(&q); }
    {   static uint8_t bits[16384]; struct iqsig q; char p[512]; FILE *f; int16_t *b;
        int nb = gen_pocsag_bits(bits, (int)sizeof bits, PMSG, 2);
        sig_init(&s, 12000); sig_silence(&s, 0.1); gen_nrz(&s, bits, nb, 1200, 1); sig_silence(&s, 0.1);
        iq_init(&q); iq_silence(&q, 0.3); gen_fm(&q, &s, 4500.0, -150.0); iq_silence(&q, 0.3); iq_awgn(&q, 14.0, 12000.0, 51);
        b = malloc(q.n * 4 + 4);
        for (size_t i = 0; i < 2 * q.n; i++) { double v = q.x[i] * 8000.0; b[i] = (int16_t)(v > 32767 ? 32767 : v < -32767 ? -32767 : v); }
        snprintf(p, sizeof p, "%s/pocsag1200.iq16", dir); f = fopen(p, "wb"); fwrite(b, 4, q.n, f); fclose(f); free(b);
        printf("pocsag1200|12|0|2050001 F3 A: HELLO FROM OPEN705|iq\n");
        sig_free(&s); iq_free(&q); }
    {   static uint8_t tn[8192]; struct iqsig q; char p[512]; FILE *f; int16_t *b;
        int nt = gen_ax25_tones(tn, (int)sizeof tn, "SQ6EMM-7", "APRS", "WIDE1-1", ">open705 satellite AX.25 test", 30);
        sig_init(&s, 12000); sig_silence(&s, 0.1); gen_fsk(&s, tn, nt, 1200.0, 1200.0, 2200.0); sig_silence(&s, 0.1);
        iq_init(&q); iq_silence(&q, 0.4); gen_fm(&q, &s, 3000.0, 1200.0); iq_silence(&q, 0.3); iq_awgn(&q, 15.0, 12000.0, 53);
        b = malloc(q.n * 4 + 4);
        for (size_t i = 0; i < 2 * q.n; i++) { double v = q.x[i] * 8000.0; b[i] = (int16_t)(v > 32767 ? 32767 : v < -32767 ? -32767 : v); }
        snprintf(p, sizeof p, "%s/ax25.iq16", dir); f = fopen(p, "wb"); fwrite(b, 4, q.n, f); fclose(f); free(b);
        printf("ax25|13|0|SQ6EMM-7>APRS,WIDE1-1: df+1|iq\n");
        sig_free(&s); iq_free(&q); }
    return 0;
}
static void dbg(const char *fmt, ...) { va_list ap; va_start(ap, fmt); printf("    dbg "); vprintf(fmt, ap); printf("\n"); va_end(ap); }
int main(int argc, char **argv)
{
    int a = 1;
    if (getenv("DEC_DEBUG")) dd_debug = dbg;
    if (argc > 2 && !strcmp(argv[1], "fix")) return fixtures(argv[2]);
    if (argc > 3 && !strcmp(argv[1], "decwav")) return decwav(argv[2], (int)strtol(argv[3], 0, 0), argv[4]);
    if (argc > 2 && !strcmp(argv[1], "wav")) { wavdir = argv[2]; a = 3; }
    for (size_t i = 0; i < sizeof TESTS / sizeof TESTS[0]; i++) {
        int want = a >= argc;
        for (int k = a; k < argc; k++) if (!strncmp(TESTS[i].name, argv[k], strlen(argv[k]))) want = 1;
        if (want) TESTS[i].fn();
    }
    printf("%d tests, %d failed\n", runs, fails);
    return fails;
}
