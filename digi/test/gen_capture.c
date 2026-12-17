/* gen_capture.c - writes raw s16 captures for the instruction-count runs on the emulated target (tools/icount.sh).
 *   gen_capture <kind> <out.raw> [snr_db] [nsig] [seed]
 * kinds: ft8, wspr, jt4a..jt4g, pi4 (8 kS/s real, one period as the decoder captures it), in12 (12 kS/s real, 10 s),
 *        iq12 (12 kS/s I/Q, 10 s), in48 (48 kS/s real, 10 s), wf (8 kS/s, 10 s), q65_<period><a..e> (8 kS/s real,
 *        e.g. q65_60d).  nsig = 0: noise only. */
#include "th.h"

int main(int argc, char **argv)
{
    if (argc < 3) { fprintf(stderr, "usage: gen_capture kind out.raw [snr] [nsig] [seed]\n"); return 2; }
    const char *kind = argv[1];
    double snr = argc > 3 ? atof(argv[3]) : -10.0;
    int nsig = argc > 4 ? atoi(argv[4]) : 1;
    th_rng_t r; th_seed(&r, argc > 5 ? strtoull(argv[5], 0, 10) : 1);
    th_scene_t s; digi_txmsg_t m; uint32_t n = 0; int16_t *x;
    static const char *ft8_msgs[] = { "CQ SP6ABC JO81", "SP6ABC DL1XYZ -07", "DL1XYZ SP6ABC RR73", "CQ DX K1ABC FN42", "K1ABC SQ6EMM R-15", "SQ6EMM K1ABC 73",
                                      "TNX BOB 73 GL", "CQ TEST OK2KKW JO60", "G4XYZ/P SP9QRP KO00", "SR6LEG SQ6EMM JO81" };
    if (!strcmp(kind, "ft8")) {
        th_scene_init(&s, 8000, 14.6, 0, 1500.0);
        for (int i = 0; i < nsig; i++) {
            char msg[40];
            if (i < 10) snprintf(msg, sizeof msg, "%s", ft8_msgs[i]); else snprintf(msg, sizeof msg, "CQ SP%dABC JO%02d", i % 10, i);
            if (digi_tx_ft8(&m, msg)) { fprintf(stderr, "encode '%s' failed\n", msg); return 1; }
            th_scene_add(&s, &m, 300.0 + 2400.0 * (i + 0.37) / nsig, 0.5 + (th_uniform(&r) - 0.5) * 0.6, snr + (nsig > 1 ? th_uniform(&r) * 12.0 : 0.0));
        }
    } else if (!strcmp(kind, "ft4")) {
        th_scene_init(&s, 8000, 6.6, 0, 1500.0);
        for (int i = 0; i < nsig; i++) {
            char msg[40];
            if (i < 6) snprintf(msg, sizeof msg, "%s", ft8_msgs[i]); else snprintf(msg, sizeof msg, "CQ SP%dABC JO%02d", i % 10, i);
            if (digi_tx_ft4(&m, msg)) { fprintf(stderr, "encode '%s' failed\n", msg); return 1; }
            th_scene_add(&s, &m, 300.0 + 2400.0 * (i + 0.37) / nsig, 0.5 + (th_uniform(&r) - 0.5) * 0.4, snr + (nsig > 1 ? th_uniform(&r) * 12.0 : 0.0));
        }
    } else if (!strcmp(kind, "wspr")) {
        th_scene_init(&s, 8000, 116.0, 0, 1500.0);
        for (int i = 0; i < nsig; i++) { digi_tx_wspr(&m, i ? "K1ABC FN42 37" : "SP6ABC JO81 30"); th_scene_add(&s, &m, 1500.0 - 60.0 + 40.0 * i - 1.5 * m.df_hz, 1.0 + 0.2, snr); }
    } else if (!strncmp(kind, "jt4", 3)) {
        th_scene_init(&s, 8000, 53.0, 0, 1500.0);
        if (nsig) { digi_tx_jt4(&m, "SR6LEG JO81", kind[3] ? kind[3] - 'a' : 0); th_scene_add(&s, &m, 1000.0, 1.0 + 0.2, snr); }
    } else if (!strcmp(kind, "pi4")) {
        th_scene_init(&s, 8000, 28.0, 0, 1500.0);
        if (nsig) { digi_tx_pi4(&m, "SR6LEG"); th_scene_add(&s, &m, 682.8125 + 20.0, 1.0 + 0.2, snr); }
    } else if (!strncmp(kind, "q65_", 4) && strlen(kind) == 7) {      /* q65_60d, q65_15a, ...: one period as the decoder captures it */
        int per = (kind[4] - '0') * 10 + (kind[5] - '0');
        th_scene_init(&s, 8000, per == 15 ? 14.9 : per == 30 ? 29.2 : 55.2, 0, 1500.0);
        if (nsig) {
            if (digi_tx_q65(&m, "SP6ABC SR6LEG -15", per, kind[6] - 'a')) { fprintf(stderr, "encode failed\n"); return 1; }
            th_scene_add(&s, &m, 1012.0, (per == 60 ? 1.0 : 0.5) + 0.2, snr);
        }
    } else if (!strcmp(kind, "in12") || !strcmp(kind, "wf")) { th_scene_init(&s, !strcmp(kind, "wf") ? 8000 : 12000, 10.0, 0, 1500.0); th_scene_add_tone(&s, 1000.0, 3000.0, 0, 10.0); }
    else if (!strcmp(kind, "iq12")) { th_scene_init(&s, 12000, 10.0, 1, 1500.0); th_scene_add_tone(&s, 300.0, 3000.0, 0, 10.0); }
    else if (!strcmp(kind, "in48")) { th_scene_init(&s, 48000, 10.0, 0, 1500.0); th_scene_add_tone(&s, 1000.0, 3000.0, 0, 10.0); }
    else { fprintf(stderr, "unknown kind\n"); return 2; }
    th_scene_noise(&s, &r);
    x = th_scene_s16(&s, 0);
    n = s.n * (s.iq ? 2u : 1u);
    FILE *f = fopen(argv[2], "wb");
    if (!f || fwrite(x, 2, n, f) != n) { fprintf(stderr, "write failed\n"); return 1; }
    fclose(f);
    printf("%s: %u samples\n", argv[2], n);
    if (!strcmp(kind, "in12") || !strcmp(kind, "iq12") || !strcmp(kind, "in48")) {       /* reference for the target's front end */
        uint32_t no; double e = 0;
        int16_t *o = th_fe(&s, !strcmp(kind, "in12") ? DIGI_IN_REAL_12K : !strcmp(kind, "iq12") ? DIGI_IN_IQ_12K : DIGI_IN_REAL_48K, 0, &no);
        for (uint32_t i = 0; i < no; i++) e += (double)o[i] * o[i];
        printf("%s: host fe_mean_square=%.6g (%u outputs)\n", kind, e / no, no);
    }
    return 0;
}
