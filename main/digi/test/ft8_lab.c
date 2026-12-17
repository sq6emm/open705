/* ft8_lab.c - FT8 decoder laboratory (test-only): loss per stage with known signal parameters, OSD statistics for
 * the false-decode guard, knob overrides.  It compiles the decoder source itself with FT8_LAB (instrumentation
 * hooks that do not exist in the library build) instead of using the copy in libdigi.a.
 *
 *   ft8_lab stage <snr> <trials> <seed> [knob=value ...]
 *       per trial one line: candidate rank of the true signal, waterfall / fine sync results, hard errors,
 *       which stage decodes (normal run, true candidate forced, exact time+frequency given)
 *   ft8_lab osd <snr|noise> <trials> <seed> [knob=value ...]
 *       one line per OSD attempt: metric set, hard errors, distance, sync ratio, CRC, class, is-the-true-codeword
 *   ft8_lab run <snr|noise> <trials> <seed> [knob=value ...]
 *       like sweep_pm (ok / trials / false), with the knob overrides; FALSE lines on stderr
 * knobs: prof=<n> and any field of ft8_knobs_t by name (see set_knob), nsig=<n> span=<dB> for multi-signal scenes.
 */
#include "th.h"
#include "ft8/decode.h"
#include "ft8/message.h"
#include "ft8/encode.h"
#include "ft8/constants.h"

#define FT8_LAB 1
static int lab_genie;                  /* 0 normal, 1 only the true candidate, 2 exact time / frequency given */
static float lab_f0, lab_t0;
static void lab_ev(void *c, int ev, int a, int b, float x, float y, const void *p);
static int lab_cands(void *c, const ftx_waterfall_t *wf, int b_lo, ftx_candidate_t *cand, int nc);
#define LAB(ev, a, b, x, y, p) lab_ev((void *)c, ev, a, b, x, y, (const void *)(p))
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wshadow"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wtype-limits"
#pragma GCC diagnostic ignored "-Wparentheses"
#pragma GCC diagnostic ignored "-Wmisleading-indentation"
#include "../src/owner/ft8dec.c"

/* ---- truth of the current trial */
static uint8_t true_cw[FTX_LDPC_N];
static double true_f, true_t;          /* Hz, samples */
static int have_true;

/* ---- per-trial record */
static struct {
    int nc, rank, cand_is_true;        /* candidates, rank of the best true candidate (-1 none), current candidate is true */
    int wf_ns, wf_bp, wf_he;           /* waterfall: hard sync count, BP ok, hard errors of its LLRs */
    int fine_done, fine_ns, fine_lock; float fine_R, fine_df, fine_dt;
    int he[NSET], bp_ok[NSET], osd_ok[NSET], osd_nh[NSET]; float osd_dm[NSET];
    int nfine_noise; int nosd;
    int dec_how;
} R;
static int mode_osd, mode_sync;
static float cur_R; static int cur_ns, wf_he_tmp = -1;
static const char *tag = "";

static int hard_err(const float *llr) { int n = 0; for (int i = 0; i < FTX_LDPC_N; i++) if ((llr[i] > 0) != true_cw[i]) n++; return n; }
static int is_true(const uint8_t *plain) { return have_true && !memcmp(plain, true_cw, FTX_LDPC_N); }

static int cand_true(const ctx_t *c, int b_lo, const ftx_candidate_t *cd)
{
    if (!have_true) return 0;
    double f = ((double)(b_lo + cd->freq_offset) + cd->freq_sub / 2.0) * c->df;
    double t = c->s0 + ((double)cd->time_offset - 1.0 + cd->time_sub / 2.0) * c->block;
    return fabs(f - true_f) <= 3.2 && fabs(t - true_t) <= 660.0;
}

static int lab_cands(void *cv, const ftx_waterfall_t *wf, int b_lo, ftx_candidate_t *cand, int nc)
{
    ctx_t *c = cv;
    (void)wf;
    if (c->nsig == 0 && R.nc == 0) {
        R.nc = nc; R.rank = -1;
        for (int i = 0; i < nc && R.rank < 0; i++) if (cand_true(c, b_lo, &cand[i])) R.rank = i;
    }
    if (lab_genie && have_true) {
        double fg = true_f / (c->df / 2) - 2.0 * b_lo, tg = true_t / (c->block / 2.0) + 2.0;
        int fi = (int)floor(fg + 0.5), ti = (int)floor(tg + 0.5);
        cand[0].score = 20; cand[0].freq_offset = (int16_t)(fi >> 1); cand[0].freq_sub = (uint8_t)(fi & 1);
        cand[0].time_offset = (int16_t)(ti >> 1); cand[0].time_sub = (uint8_t)(ti & 1);
        return 1;
    }
    return nc;
}

static void lab_ev(void *cv, int ev, int a, int b, float x, float y, const void *p)
{
    ctx_t *c = cv;
    switch (ev) {
    case 1: wf_he_tmp = have_true ? hard_err(p) : -1; break;
    case 2: {
        const ftx_candidate_t *cd = p;
        R.cand_is_true = have_true && fabs(x - true_f) <= 3.2 && fabs(y - true_t) <= 660.0;
        if (R.cand_is_true && R.wf_ns < 0) { R.wf_ns = dbg_ns; R.wf_bp = a; R.wf_he = wf_he_tmp; }
        wf_he_tmp = -1;
        (void)cd;
        break; }
    case 8: {
        const fsync_t *fs = p;
        cur_R = fs->R; cur_ns = fs->nsync;
        if (mode_sync) printf("SYNC %s R=%.2f ns=%d true=%d\n", tag, fs->R, fs->nsync, R.cand_is_true);
        if (R.cand_is_true && !R.fine_done) {
            R.fine_done = 1; R.fine_ns = fs->nsync; R.fine_R = fs->R; R.fine_df = fs->f0 - (float)true_f; R.fine_dt = (fs->t0 - (float)true_t) / 8.0f;
            R.fine_lock = fabsf(R.fine_df) < 0.6f && fabsf(R.fine_dt) < 8.0f;
        } else if (!R.cand_is_true) R.nfine_noise++;
        break; }
    case 3:
        if (R.cand_is_true) { if (R.he[a] < 0) R.he[a] = hard_err(c->fw->llr[a]); if (b && is_true(p)) R.bp_ok[a] = 1; }
        break;
    case 4:
        R.nosd++;
        if (R.cand_is_true) { if (b && is_true(p)) R.osd_ok[a] = 1; if (R.osd_nh[a] < 0) { R.osd_nh[a] = (int)x; R.osd_dm[a] = y; } }
        if (mode_osd) {
            float sa = 0, mxl = 0; int he0 = 0;
            for (int i = 0; i < FTX_LDPC_N; i++) { float v = fabsf(c->fw->llr[a][i]); sa += v; if (v > mxl) mxl = v; }
            (void)he0;
            printf("OSD %s set=%d nh=%d dm=%.2f sa=%.1f d2=%.2f R=%.2f ns=%d crc=%d true=%d candtrue=%d\n", tag, a, (int)x, y, sa, c->osd_d2 > 1e30f ? -1.0f : c->osd_d2, cur_R, cur_ns, b, is_true(p), R.cand_is_true);
        }
        break;
    case 5:
        if (mode_osd) printf("OSDCRC %s set=%d class=%d score=%.3f lim=%.3f true=%d\n", tag, a, b, x, y, is_true(p));
        break;
    case 9: if (R.dec_how < 0 || !R.cand_is_true) { if (R.cand_is_true) R.dec_how = a; } break;
    default: break;
    }
}

/* ---- knob overrides */
static int g_prof = 0, g_nsig = 1; static double g_span = 15.0; static const char *g_my, *g_dx; static int g_tomy;
static void set_knob(const char *kv)
{
    char k[32]; double v; const char *e = strchr(kv, '=');
    if (!e || e - kv >= (int)sizeof k) { fprintf(stderr, "bad knob %s\n", kv); exit(2); }
    memcpy(k, kv, (size_t)(e - kv)); k[e - kv] = 0; v = atof(e + 1);
    ft8_knobs_t *q = &ft8_knobs[g_prof];
#define K(name) if (!strcmp(k, #name)) { q->name = (__typeof__(q->name))v; return; }
    if (!strcmp(k, "prof")) { g_prof = (int)v; return; }
    if (!strcmp(k, "nsig")) { g_nsig = (int)v; return; }
    if (!strcmp(k, "span")) { g_span = v; return; }
    if (!strcmp(k, "my")) { g_my = e + 1; return; }
    if (!strcmp(k, "dx")) { g_dx = e + 1; return; }
    if (!strcmp(k, "tomy")) { g_tomy = (int)v; return; }
    if (!strcmp(k, "tosd")) { ft8_tune.osd = (int)v; return; }           /* legacy profile: OSD off (0) / on (2) */
    K(max_cand) K(min_score) K(passes) K(wfbp) K(fine_max) K(rmin) K(nsync_min) K(met) K(scale) K(sets) K(iters) K(osd_sets) K(osd_ord) K(osd_nt)
    K(osd_rmin) K(g_plain) K(g_odd) K(g_known) K(ap_sets) K(g_ap) K(fcoh)
    fprintf(stderr, "unknown knob %s\n", k); exit(2);
}

static const char *msgs[] = { "CQ SP6ABC JO81", "SP6ABC DL1XYZ -07", "DL1XYZ SP6ABC RR73", "CQ DX K1ABC FN42", "K1ABC SQ6EMM R-15",
                              "SQ6EMM K1ABC 73", "TNX BOB 73 GL", "CQ TEST OK2KKW JO60", "G4XYZ/P SP9QRP KO00", "SR6LEG SQ6EMM JO81" };
static const char *msgs_my[] = { "SQ6EMM K1ABC FN42", "SQ6EMM K1ABC -12", "SQ6EMM K1ABC R-09", "SQ6EMM K1ABC RR73", "SQ6EMM K1ABC 73", "SQ6EMM DL1XYZ JO62", "CQ K1ABC FN42", "SQ6EMM OK2KKW -17" };

static int mem_read(void *ctx, uint32_t start, float *out, uint32_t n)
{
    const int16_t *x = ctx;
    for (uint32_t i = 0; i < n; i++) out[i] = (float)x[start + i] * (1.0f / 32768.0f);
    return (int)n;
}

static void set_truth(const char *text)
{
    ftx_message_t m; uint8_t tones[79];
    uint8_t inv[8];                                                 /* tone -> 3 bits (inverse of kFT8_Gray_map) */
    for (int j = 0; j < 8; j++) inv[kFT8_Gray_map[j]] = (uint8_t)j;
    ftx_message_init(&m);
    if (ftx_message_encode(&m, 0, text) != FTX_MESSAGE_RC_OK) { fprintf(stderr, "encode %s\n", text); exit(2); }
    ft8_encode(m.payload, tones);
    for (int k = 0; k < 58; k++) { int v = inv[tones[k + (k < 29 ? 7 : 14)]]; true_cw[3 * k] = (uint8_t)(v >> 2); true_cw[3 * k + 1] = (uint8_t)((v >> 1) & 1); true_cw[3 * k + 2] = (uint8_t)(v & 1); }
    for (int j = 0; j < 8; j++) if (kFT8_Gray_map[inv[j]] != j) { fprintf(stderr, "gray map\n"); exit(2); }
    have_true = 1;
}

static void reset_R(void)
{
    memset(&R, 0, sizeof R);
    R.rank = -1; R.wf_ns = R.wf_he = -1; R.dec_how = -1;
    for (int s = 0; s < NSET; s++) R.he[s] = R.osd_nh[s] = -1;
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "cls")) {            /* plausibility class of the messages on stdin (one per line) */
        static const char *nm[4] = { "bad", "odd", "plain", "known" };
        static ft8_state_t st0;
        char line[128]; int n[5] = { 0, 0, 0, 0, 0 };
        while (fgets(line, sizeof line, stdin)) {
            ftx_message_t m; size_t L = strlen(line);
            while (L && (line[L - 1] == '\n' || line[L - 1] == '\r')) line[--L] = 0;
            if (!L) continue;
            ftx_message_init(&m);
            if (ftx_message_encode(&m, 0, line) != FTX_MESSAGE_RC_OK) { printf("%-28s not encodable by ft8_lib (R + grid, hash or odd free text)\n", line); n[4]++; continue; }
            int k = ft8_msg_class(m.payload, &st0);
            printf("%-28s %s\n", line, nm[k]); n[k]++;
        }
        printf("classes: bad %d, odd %d, plain %d, known %d, not encodable %d\n", n[0], n[1], n[2], n[3], n[4]);
        return 0;
    }
    if (argc < 5) { fprintf(stderr, "usage: ft8_lab stage|osd|run snr|noise trials seed [knob=value ...]\n"); return 2; }
    const char *what = argv[1];
    int noise_only = !strcmp(argv[2], "noise");
    double snr = noise_only ? -99 : atof(argv[2]);
    int trials = atoi(argv[3]);
    uint64_t seed = strtoull(argv[4], 0, 10);
    for (int i = 5; i < argc; i++) set_knob(argv[i]);
    setvbuf(stdout, 0, _IOLBF, 0);
    mode_osd = !strcmp(what, "osd");
    mode_sync = !strcmp(what, "sync");
    int stage = !strcmp(what, "stage");
    th_rng_t r; th_seed(&r, seed * 1000003u + (uint64_t)(int64_t)(snr * 10.0));
    static ft8_result_t out[64];
    void *work = aligned_alloc(64, 512 * 1024);
    int ok = 0, nfalse = 0, ntot = 0;
    char tagbuf[32]; snprintf(tagbuf, sizeof tagbuf, "snr=%s", argv[2]); tag = tagbuf;
    for (int t = 0; t < trials; t++) {
        th_scene_t s; digi_txmsg_t m;
        static char multi[64][40];
        th_scene_init(&s, 8000, 14.6, 0, 2000.0);
        const char *msg = g_tomy ? msgs_my[(int)(th_uniform(&r) * 8)] : msgs[(int)(th_uniform(&r) * 10)];
        double f0 = 300.0 + th_uniform(&r) * 2400.0, dt = (th_uniform(&r) - 0.5) * 0.6;
        have_true = 0;
        if (g_nsig > 1) {
            for (int k = 0; k < g_nsig; k++) {
                static const char *fmt[4] = { "CQ SP%dA%c%c JO81", "DL1XYZ SP%dB%c%c -%02d", "K1ABC SQ%dC%c%c R-%02d", "SP6ABC OK%dD%c%c 73" };
                int q = (int)(th_uniform(&r) * 4), dg = 1 + (int)(th_uniform(&r) * 9), rp = 1 + (int)(th_uniform(&r) * 20);
                char a = (char)('A' + k % 26), b = (char)('A' + (int)(th_uniform(&r) * 26));
                if (q == 1 || q == 2) snprintf(multi[k], sizeof multi[k], fmt[q], dg, a, b, rp); else snprintf(multi[k], sizeof multi[k], fmt[q], dg, a, b);
                digi_tx_ft8(&m, multi[k]);
                th_scene_add(&s, &m, 300.0 + (k + th_uniform(&r) * 0.8) * (2400.0 / g_nsig), 0.5 + (th_uniform(&r) - 0.5) * 1.0, snr + th_uniform(&r) * g_span);
            }
        } else if (!noise_only) {
            digi_tx_ft8(&m, msg);
            th_scene_add(&s, &m, f0, 0.5 + dt, snr);
            set_truth(msg); true_f = f0; true_t = floor((0.5 + dt) * 8000.0 + 0.5);
        }
        th_scene_noise(&s, &r);
        int16_t *x = th_scene_s16(&s, 0), *y = malloc(sizeof(int16_t) * s.n);
        dsrc_t src = { y, mem_read, s.n, 8000 };
        ft8_ext_t ext = { y, g_prof, g_my, g_dx };
        int n = 0, got[3] = { 0, 0, 0 }, how[3] = { -1, -1, -1 };
        typeof(R) R0;
        for (int g = 0; g < (stage ? 3 : 1); g++) {
            memcpy(y, x, sizeof(int16_t) * s.n);
            lab_genie = g; lab_f0 = (float)true_f; lab_t0 = (float)true_t;
            reset_R();
            n = ft8_decode_ex(&src, 200, 3000, 0.5f, out, 64, work, 512 * 1024, 0, 0, &ext);
            for (int i = 0; i < n; i++) if (!strcmp(out[i].msg, msg)) got[g] = 1;
            how[g] = R.dec_how;
            if (g == 0) {
                R0 = R;
                if (g_nsig > 1) {
                    for (int k = 0; k < g_nsig; k++) { ntot++; for (int i = 0; i < n; i++) if (!strcmp(out[i].msg, multi[k])) { ok++; break; } }
                    for (int i = 0; i < n; i++) { int hit = 0; for (int k = 0; k < g_nsig; k++) if (!strcmp(out[i].msg, multi[k])) hit = 1;
                        if (!hit) { nfalse++; fprintf(stderr, "FALSE lab multi snr=%g: '%s'\n", snr, out[i].msg); } }
                } else {
                    ntot++; ok += got[0];
                    for (int i = 0; i < n; i++) if (noise_only || strcmp(out[i].msg, msg)) { nfalse++; fprintf(stderr, "FALSE lab snr=%s: '%s' (sent '%s') snr %.1f\n", argv[2], out[i].msg, noise_only ? "" : msg, out[i].snr_db); }
                }
            }
        }
        lab_genie = 0;
        if (stage)
            printf("T snr=%g dec=%d nc=%d rank=%d wfns=%d wfbp=%d wfhe=%d fine=%d lock=%d R=%.2f ns=%d df=%.2f dtms=%.1f he0=%d he1=%d he2=%d bp0=%d bp1=%d bp2=%d bp3=%d osd0=%d osd1=%d osd2=%d nh0=%d how=%d "
                   "g1dec=%d g1how=%d g1R=%.2f g1lock=%d g2dec=%d g2how=%d g2he0=%d g2he1=%d g2he2=%d g2bp0=%d g2bp1=%d g2bp2=%d g2bp3=%d g2osd0=%d g2osd1=%d g2osd2=%d g2R=%.2f g2ns=%d nfn=%d nosd=%d\n",
                   snr, got[0], R0.nc, R0.rank, R0.wf_ns, R0.wf_bp, R0.wf_he, R0.fine_done, R0.fine_lock, R0.fine_R, R0.fine_ns, R0.fine_df, R0.fine_dt,
                   R0.he[0], R0.he[1], R0.he[2], R0.bp_ok[0], R0.bp_ok[1], R0.bp_ok[2], R0.bp_ok[3], R0.osd_ok[0], R0.osd_ok[1], R0.osd_ok[2], R0.osd_nh[0], how[0],
                   got[1], how[1], 0.0, 0, got[2], how[2], R.he[0], R.he[1], R.he[2], R.bp_ok[0], R.bp_ok[1], R.bp_ok[2], R.bp_ok[3], R.osd_ok[0], R.osd_ok[1], R.osd_ok[2], R.fine_R, R.fine_ns, R0.nfine_noise, R0.nosd);
        free(x); free(y); th_scene_free(&s);
    }
    printf("lab %s snr=%s ok=%d trials=%d false=%d\n", what, argv[2], ok, ntot, nfalse);
    free(work);
    return 0;
}
