/* test_js8.c - JS8 decoder (src/modes/js8dec.c, js8msg.c, digi_js8.c).  Usage: test_js8 [name ...] (default: all).  Host only.
 * Reference values come from JS8Call itself (tools/ref/js8ref, JS8Call a7ff1be0 built in a container): Varicode::buildMessageFrames
 * frames, JS8::encode tones, DecodedText texts.  End-to-end: encoder -> continuous-phase 8-FSK -> AWGN -> the period engine, every
 * submode, a clean and a hard SNR.  `test_js8 captures` writes the capture files the reference decoder checks
 * (main/digi/tools/js8_xcheck.sh: /o/js8/<name>.s16 at 8 kS/s + <name>.txt with the expected frames). */
#include "th.h"
#include "js8dec.h"

static int only(int argc, char **argv, const char *name)
{
    if (argc < 2) return strcmp(name, "captures") && strcmp(name, "captures_dec") && strcmp(name, "sweep");
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], name)) return 1;
    return 0;
}

/* ---- reference vectors (js8ref) */
static const struct { const char *frame; int bits; int sub; const char *tones; } TONES[] = {
    { "3Yuh3RuNPSm8", 3, 0, "4256130242315646722545343513711613534256130034270530333702731346010373404256130" },
    { "3Yuh3RuNPSm8", 3, 1, "0623541242315646722545343513711613531502364034270530333702731346010373402506413" },
};
static const struct { const char *frame; int bits; const char *text; } TEXTS[] = {
    { "3Yuh3RuNPSm8", 3, "SQ6EMM: @ALLCALL CQ CQ CQ JO81 " }, { "3Yuh3RuNOSm8", 3, "SQ6EMM: @HB HEARTBEAT JO81 " },
    { "BYuh3RuNOSm8", 1, "SQ6EMM: " }, { "IrziZsEuu+JG", 2, "N0CALL SNR? " }, { "IrziZsEuu+N8", 0, "N0CALL  " },
    { "tYuMzodwMXfN", 0, "HELLO WORLD THIS IS A " }, { "vqZ+++++++++", 2, "TEST" }, { "UBXRtAVfQ6bV", 4, "HELLO WORLD THIS IS A " },
    { "dIF+++++++++", 6, "TEST" }, { "BYuh3SBPmSm8", 1, "SQ6EMM/P: " }, { "IrziZsEuu+be", 2, "N0CALL SNR -12 " },
};
#include "js8_vectors.inc"          /* more vectors written by main/digi/tools/js8_vectors.sh (optional: JS8_VEC_N 0 when absent) */

static void t_tones(void)
{
    for (unsigned v = 0; v < sizeof TONES / sizeof TONES[0]; v++) {
        uint8_t m[87], t[79]; char s[80];
        CHECK(js8_pack87(TONES[v].frame, TONES[v].bits, m) == 0, "pack %s", TONES[v].frame);
        js8_tones(m, js8_subs[TONES[v].sub].costas, t);
        for (int i = 0; i < 79; i++) s[i] = (char)('0' + t[i]);
        s[79] = 0;
        CHECK(!strcmp(s, TONES[v].tones), "tones %s sub %d:\n  got  %s\n  want %s", TONES[v].frame, TONES[v].sub, s, TONES[v].tones);
    }
    for (int v = 0; v < JS8_VEC_N; v++) {
        uint8_t m[87], t[79]; char s[80];
        js8_pack87(JS8_VEC[v].frame, JS8_VEC[v].bits, m);
        js8_tones(m, JS8_VEC[v].costas, t);
        for (int i = 0; i < 79; i++) s[i] = (char)('0' + t[i]);
        s[79] = 0;
        CHECK(!strcmp(s, JS8_VEC[v].tones), "vector %d tones %s", v, JS8_VEC[v].frame);
    }
}
/* got == want, where a '#' in got (a JSC word beyond the JS8_JSC_N kept in the image) stands for one word of want; counts them */
static int jsc_match(const char *g, const char *w, int *n_hash)
{
    while (*g && *w) {
        if (*g == '#') { (*n_hash)++; g++; if (*w == ' ') return 0; while (*w && *w != ' ' && *w != *g) w++; continue; }
        if (*g++ != *w++) return 0;
    }
    return !*g && !*w;
}
static void t_texts(void)
{
    char o[64]; int nh = 0;
    for (unsigned v = 0; v < sizeof TEXTS / sizeof TEXTS[0]; v++) {
        js8_unpack_text(TEXTS[v].frame, TEXTS[v].bits, o, sizeof o);
        CHECK(!strcmp(o, TEXTS[v].text), "text %s %d: got '%s' want '%s'", TEXTS[v].frame, TEXTS[v].bits, o, TEXTS[v].text);
    }
    for (int v = 0; v < JS8_VEC_N; v++) {
        js8_unpack_text(JS8_VEC[v].frame, JS8_VEC[v].bits, o, sizeof o);
        CHECK(jsc_match(o, JS8_VEC[v].text, &nh), "vector %d text %s %d: got '%s' want '%s'", v, JS8_VEC[v].frame, JS8_VEC[v].bits, o, JS8_VEC[v].text);
    }
    printf("  texts: %d JSC words beyond the table ('#')\n", nh);
    CHECK(nh <= 3, "%d words shown as '#'", nh);
}
static void t_crc(void)
{
    uint8_t m[87], b; char f[13];
    js8_pack87("3Yuh3RuNPSm8", 3, m);
    CHECK(js8_unpack87(m, f, &b) == 1 && !strcmp(f, "3Yuh3RuNPSm8") && b == 3, "unpack87 '%s' %d", f, b);
    m[10] ^= 1;
    CHECK(js8_unpack87(m, f, &b) == 0, "a flipped bit passes the CRC");
    CHECK(js8_pack87("3Yuh3RuN PSm", 3, m) == -1, "a blank is not in the alphabet");
}
static void t_bp(void)
{
    th_rng_t r; th_seed(&r, 5);
    for (int trial = 0; trial < 20; trial++) {
        uint8_t m[87], t[79], cw[174], d[87]; float llr[174]; char f[13], fr[13]; uint8_t b;
        for (int i = 0; i < 12; i++) fr[i] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz-+"[(int)(th_uniform(&r) * 64)];
        fr[12] = 0;
        js8_pack87(fr, trial & 7, m);
        js8_tones(m, 1, t);
        for (int j = 0, k = 0; j < 79; j++) {
            if (j < 7 || (j >= 36 && j < 43) || j >= 72) continue;
            cw[k++] = t[j] >> 2 & 1; cw[k++] = t[j] >> 1 & 1; cw[k++] = t[j] & 1;
        }
        for (int i = 0; i < 174; i++) llr[i] = (cw[i] ? -2.0f : 2.0f) + 1.3f * (float)th_gauss(&r);    /* Eb/N0 about 3.8 dB */
        int e = js8_bp(llr, 30, d);
        CHECK(e == 0 && js8_unpack87(d, f, &b) && !strcmp(f, fr) && b == (trial & 7), "bp trial %d: %d errors left", trial, e);
    }
}

/* ---- end to end */
static uint8_t *arena;
static th_results_t res;
static void mk_msg(digi_txmsg_t *t, const char *frame, int bits, int sub)
{
    uint8_t m[87];
    memset(t, 0, sizeof *t);
    js8_pack87(frame, bits, m);
    js8_tones(m, js8_subs[sub].costas, t->tones);
    t->mode = DIGI_JS8; t->ntones = 8; t->nsym = 79;
    t->sym_s = js8_subs[sub].nsps / 8000.0; t->df_hz = 8000.0 / js8_subs[sub].nsps; t->bt = 0.0f; t->ramp_s = 0.0f;
    t->period_ms = js8_subs[sub].period_ms; t->start_ms = js8_subs[sub].start_ms;
}
typedef struct { const char *frame; int bits; double f0, dt, snr; } sig_t;
static void scene(th_scene_t *s, int sub, const sig_t *sg, int n, uint64_t seed)
{
    th_rng_t r; th_seed(&r, seed);
    th_scene_init(s, 8000.0, js8_subs[sub].period_ms / 1000.0, 0, 2000.0);
    for (int i = 0; i < n; i++) {
        digi_txmsg_t t; mk_msg(&t, sg[i].frame, sg[i].bits, sub);
        th_scene_add(s, &t, sg[i].f0, js8_subs[sub].start_ms / 1000.0 + sg[i].dt, sg[i].snr);
    }
    th_scene_noise(s, &r);
}
static double run(int sub, const sig_t *sg, int n, uint64_t seed)
{
    th_scene_t s; digi_pdec_t d; digi_pcfg_t c;
    double t0;
    memset(&c, 0, sizeof c); c.submode = sub; c.on_result = th_collect; c.user = &res;
    free(arena); arena = aligned_alloc(64, DIGI_JS8_ARENA_REC);
    res.n = 0;
    int rc = digi_js8_init(&d, &c, arena, DIGI_JS8_ARENA_REC);
    CHECK(rc == 0, "js8 init sub %d rc %d", sub, rc);
    if (rc) return 0;
    scene(&s, sub, sg, n, seed);
    t0 = th_now();
    th_run(&s, DIGI_IN_REAL_8K, 0, &d, 20000, 1);
    th_scene_free(&s);
    return th_now() - t0;
}
static const sig_t SIGS[3] = {
    { "3Yuh3RuNPSm8", 3, 1000.0, 0.0, -10.0 },      /* SQ6EMM: @ALLCALL CQ CQ CQ JO81 */
    { "IrziZsEuu+be", 2, 1530.0, 0.4, -12.0 },      /* N0CALL SNR -12 */
    { "UBXRtAVfQ6bV", 4, 2210.0, -0.3, -8.0 },      /* HELLO WORLD THIS IS A (fast data) */
};
static const char *const WANT[3] = { "SQ6EMM: @ALLCALL CQ CQ CQ JO81", "N0CALL SNR -12", "HELLO WORLD THIS IS A" };
static void show(void)
{
    for (int i = 0; i < res.n; i++)
        printf("  '%s' snr %+.1f f %.1f dt %+.2f q %d aux %d\n", res.r[i].text, res.r[i].snr_db, res.r[i].freq_hz, res.r[i].dt_s, res.r[i].quality, (int)res.r[i].aux);
}
static void t_e2e(void)
{
    for (int sub = 0; sub < JS8_NSUB; sub++) {
        double sec = run(sub, SIGS, 3, 11 + sub);
        printf("  %s: %d decodes, %.2f s host\n", js8_subs[sub].name, res.n, sec);
        show();
        for (int k = 0; k < 3; k++) {
            int i = th_find(&res, WANT[k]);
            CHECK(i >= 0, "%s: '%s' not decoded", js8_subs[sub].name, WANT[k]);
            if (i < 0) continue;
            CHECK(fabs(res.r[i].freq_hz - SIGS[k].f0) < 0.3 * 8000.0 / js8_subs[sub].nsps + 0.01, "%s: freq %.2f want %.1f", js8_subs[sub].name, res.r[i].freq_hz, SIGS[k].f0);
            CHECK(fabs(res.r[i].dt_s - SIGS[k].dt) < 0.3 * js8_subs[sub].nsps / 8000.0 + 0.01, "%s: dt %.2f want %.2f", js8_subs[sub].name, res.r[i].dt_s, SIGS[k].dt);
            CHECK(fabs(res.r[i].snr_db - SIGS[k].snr) < 3.0, "%s: snr %.1f want %.1f", js8_subs[sub].name, res.r[i].snr_db, SIGS[k].snr);
            CHECK(res.r[i].aux == SIGS[k].bits && res.r[i].flags == sub, "%s: aux %d flags %d", js8_subs[sub].name, (int)res.r[i].aux, res.r[i].flags);
        }
        CHECK(res.n == 3, "%s: %d decodes (no false ones expected)", js8_subs[sub].name, res.n);
    }
}
/* hard SNR (2500 Hz): 8 of 10 seeds at Normal -16, Fast -14, Turbo -12, Slow -20 dB.  50 % points (sweep): Normal -18.6, Fast
 * -16.5, Turbo -13.5, Slow -22; JS8Call a7ff1be0 on the same captures (js8_xcheck.sh): about 1 dB better on Normal / Slow, the
 * same on Fast / Turbo (JS8Call's published -24 / -22 / -20 / -28 dB are Eb/N0 figures, not decode rates). */
static void t_hard(void)
{
    static const double thr[JS8_NSUB] = { -20.0, -18.0, -16.0, -24.0 };   /* (+ 4 dB below) */
    for (int sub = 0; sub < JS8_NSUB; sub++) {
        int ok = 0;
        for (int k = 0; k < 10; k++) {
            sig_t s = { "3Yuh3RuNOSm8", 3, 800.0 + 37.0 * k, 0.1 * (k - 5), thr[sub] + 4.0 };
            run(sub, &s, 1, 100 + k);
            ok += th_find(&res, "SQ6EMM: @HB HEARTBEAT JO81") >= 0;
        }
        printf("  %s at %.0f dB: %d / 10\n", js8_subs[sub].name, thr[sub] + 4.0, ok);
        CHECK(ok >= 8, "%s: %d of 10 at %.0f dB", js8_subs[sub].name, ok, thr[sub] + 4.0);
    }
}
static void t_noise(void)                                   /* pure noise: no decode */
{
    for (int sub = 0; sub < JS8_NSUB; sub++) {
        for (int k = 0; k < 3; k++) { run(sub, 0, 0, 900 + k); CHECK(res.n == 0, "%s: %d decodes from noise", js8_subs[sub].name, res.n); if (res.n) show(); }
    }
}
static void t_sweep(void)                                   /* (not default) decode rate against SNR */
{
    for (int sub = 0; sub < JS8_NSUB; sub++)
        for (double snr = -30.0; snr <= -12.0; snr += 2.0) {
            int ok = 0;
            for (int k = 0; k < 20; k++) { sig_t s = { "3Yuh3RuNOSm8", 3, 700.0 + 61.0 * k, 0.05 * (k - 10), snr }; run(sub, &s, 1, 300 + k); ok += res.n > 0; }
            printf("sweep %s %+.0f dB: %d / 20\n", js8_subs[sub].name, snr, ok);
        }
}
/* the captures for the reference decoder (js8_xcheck.sh): one period each, s16 8 kS/s, + the expected texts */
/* clean (the e2e signals) and an SNR ladder per submode: three frames at snr, snr + 1, snr + 2 dB */
static const double LAD0[JS8_NSUB] = { -14.0, -12.0, -10.0, -16.0 };
#define NLAD 6
static void cap_name(char *o, int n, int sub, int k) { if (k < 0) snprintf(o, n, "js8_%s", js8_subs[sub].name); else snprintf(o, n, "js8_%s_%02d", js8_subs[sub].name, (int)-(LAD0[sub] - 3.0 * k)); }
static void t_captures(void)
{
    if (system("mkdir -p /o/js8")) return;
    for (int c = 0; c < JS8_NSUB * (NLAD + 1); c++) {
        th_scene_t s; sig_t sg[3]; char p[128], nm[40]; uint32_t clip; FILE *f;
        int sub = c / (NLAD + 1), k = c % (NLAD + 1) - 1;
        cap_name(nm, sizeof nm, sub, k);
        for (int j = 0; j < 3; j++) { sg[j] = SIGS[j]; if (k >= 0) sg[j].snr = LAD0[sub] - 3.0 * k + 1.0 * j; }
        scene(&s, sub, sg, 3, 50 + c);
        int16_t *x = th_scene_s16(&s, &clip);
        snprintf(p, sizeof p, "/o/js8/%s.s16", nm);
        f = fopen(p, "wb"); fwrite(x, 2, s.n, f); fclose(f);
        snprintf(p, sizeof p, "/o/js8/%s.txt", nm);
        f = fopen(p, "w");
        fprintf(f, "%d\n", sub == 3 ? 4 : sub);                 /* Varicode submode number of js8ref */
        for (int j = 0; j < 3; j++) fprintf(f, "%s %d %.1f %.2f %.1f\n", sg[j].frame, sg[j].bits, sg[j].f0, sg[j].dt, sg[j].snr);
        fclose(f);
        free(x); th_scene_free(&s);
    }
}
static void t_captures_dec(void)                            /* our decoder over the same files (js8_xcheck.sh compares) */
{
    for (int c = 0; c < JS8_NSUB * (NLAD + 1); c++) {
        int sub = c / (NLAD + 1), k = c % (NLAD + 1) - 1;
        char nm[40], p[128]; js8_result_t out[16]; uint32_t n; FILE *f;
        static int16_t x[30 * 8000]; static uint8_t work[DIGI_JS8_WORK_SLOW] __attribute__((aligned(8)));
        cap_name(nm, sizeof nm, sub, k);
        snprintf(p, sizeof p, "/o/js8/%s.s16", nm);
        if (!(f = fopen(p, "rb"))) continue;
        n = (uint32_t)fread(x, 2, sizeof x / 2, f); fclose(f);
        if (sub == JS8_SLOW && n > 28u * 8000u) n = 28u * 8000u;
        printf("CAP %s\n", nm);
        int r = js8_decode(sub, x, n, 200.0f, 3000.0f, out, 16, work, sizeof work, 0);
        for (int i = 0; i < r; i++) printf("DEC %s %.0f %.2f %.1f |%s|\n", out[i].frame, out[i].snr_db, out[i].dt_s, out[i].freq_hz, out[i].text);
    }
}

int main(int argc, char **argv)
{
    if (only(argc, argv, "tones")) t_tones();
    if (only(argc, argv, "texts")) t_texts();
    if (only(argc, argv, "crc")) t_crc();
    if (only(argc, argv, "bp")) t_bp();
    if (only(argc, argv, "e2e")) t_e2e();
    if (only(argc, argv, "noise")) t_noise();
    if (only(argc, argv, "hard")) t_hard();
    if (only(argc, argv, "sweep")) t_sweep();
    if (only(argc, argv, "captures")) t_captures();
    if (only(argc, argv, "captures_dec")) t_captures_dec();
    free(arena);
    return th_summary("test_js8");
}
