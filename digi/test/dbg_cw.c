/* dbg_cw.c - developer tool: per-channel timeline of one scene or recording (build the library with -DCW_DEBUG for the
 * element log on stderr).
 *   dbg_cw SNR WPM [key=value ...]     keys: f0 seed jitter ratio qsb qsbhz farns wpm2 chg drift driftt spread chirp
 *                                            fstep fstept cgap wgap bug every text=... wide=0
 *   dbg_cw file.wav [every_s] */
#include "cw_common.h"

int main(int argc, char **argv)
{
    int16_t *x; uint32_t n; double every = 2.0; int wide = 1;
    if (argc > 1 && strstr(argv[1], ".wav")) {
        uint32_t rate; int16_t *w = th_wav_read(argv[1], &rate, &n);
        if (!w) return 1;
        x = cw_to_8k(w, n, rate, &n);
        if (argc > 2) every = atof(argv[2]);
    } else {
        cw_sig_t g; memset(&g, 0, sizeof g);
        g.snr_db = argc > 1 ? atof(argv[1]) : -6; g.wpm = argc > 2 ? atof(argv[2]) : 20;
        g.f0 = 1620; g.t0 = 0.5; g.ratio = 3;
        int seed = 1; const char *text = "VVV VVV DE SP6ABC CQ TEST 599 K CQ CQ DE SP6ABC SP6ABC K";
        for (int i = 3; i < argc; i++) {
            const char *a = argv[i], *v = strchr(a, '=');
            if (!v) continue;
            v++;
#define K(name, field) if (!strncmp(a, name "=", strlen(name) + 1)) field = atof(v)
            K("f0", g.f0); K("jitter", g.jitter); K("ratio", g.ratio); K("qsb", g.qsb_db); K("qsbhz", g.qsb_hz); K("farns", g.farns);
            K("wpm2", g.wpm2); K("chg", g.t_change); K("drift", g.drift); K("driftt", g.drift_t); K("spread", g.spread_hz);
            K("chirp", g.chirp_hz); K("fstep", g.fstep_hz); K("fstept", g.fstep_t); K("cgap", g.cgap); K("wgap", g.wgap);
            K("every", every);
            if (!strncmp(a, "bug=", 4)) g.bug = atoi(v);
            if (!strncmp(a, "seed=", 5)) seed = atoi(v);
            if (!strncmp(a, "wide=", 5)) wide = atoi(v);
            if (!strncmp(a, "text=", 5)) text = v;
        }
        th_rng_t r; th_scene_t s; th_seed(&r, (uint64_t)seed);
        th_scene_init(&s, 8000, 90, 0, 1000);
        cw_synth(&s, &r, text, &g); th_scene_noise(&s, &r);
        x = th_scene_s16(&s, 0); n = s.n;
    }
    digi_cw_t *d = calloc(1, sizeof *d); void *a = aligned_alloc(64, (DIGI_CW_ARENA_BYTES + 127u) & ~63u);
    digi_cw_cfg_t c; memset(&c, 0, sizeof c);
    cw_log_t *L = calloc(1, sizeof *L);
    c.on_result = cw_on_result; c.user = L; c.f_lo = 150; c.f_hi = 3000;
    if (!wide) c.flags |= DIGI_CW_NO_WIDE;
    digi_cw_init(d, &c, a, DIGI_CW_ARENA_BYTES);
    uint32_t ev = (uint32_t)(every * 8000 / 128) * 128;
    for (uint32_t i = 0; i + 128 <= n; i += 128) {
        digi_cw_feed(d, x + i, 128); digi_cw_step(d, 1);
        if (ev && i % ev == 0)
            for (int q = 0; q < (int)DIGI_CW_MAXSIG; q++) {
                digi_cw_chan_t *h = &d->ch[q];
                if (!h->state) continue;
                printf("t=%5.1f c%d st=%d w=%d f=%.1f fd=%+.1f nel=%u d=%.1f m %.1f %.1f g %.1f %.1f wrel %.1f fit=%.3f N=%.0f sd=%.0f S=%.0f low=%u snr=%.1f ch=%u bwh=%.0f R=%.2f\n",
                       i / 8000.0, q, h->state, h->wide, h->f, h->fd * 500.0f, h->nel, h->d, h->m1, h->m3, h->g1, h->g3, h->wrel, h->fit, h->N, h->nsd, h->S,
                       h->low_score_n, h->snr_db, h->nchars, h->bwh, (h->Pn - h->En) / (h->Pw - h->Ew + 1e-9f));
            }
    }
    digi_cw_flush(d);
    for (int k = 0; k < L->ns; k++) printf("stream %d f %.0f wpm %.0f: '%s'\n", k, L->freq[k], L->wpm[k], L->text[k]);
    printf("drops %u locks %u wide spawns %u wide locks %u\n", d->drops, d->locks, d->wide_spawns, d->wide_locks);
    return 0;
}
