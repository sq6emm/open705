/* test_deframe.c - the IF-DSP IQ-stream deframer (digi_deframe.h, ifdsp/CONTRACT.md 6): replies, lock at every start,
 * I / Q order and exact values, sequence loss / repeats / wrap, slipped and added words, SETTLING, TX, strict / lax
 * validation, RJ24, modes 1 / 3 (counter, tags, bad_max, TAG_ONLY), format change, the modes mask, block-size
 * invariance, lost_audio, garbage, a randomized fuzz, and end to end into digi_fe_run32 (tones, FT8).
 * Usage: test_deframe [unit] [e2e]   (default: both) */
#include "th.h"
#include "digi_deframe.h"

#define FS32 2147483648.0
#define EV_TIME (DIGI_DFR_EV_RESTART | DIGI_DFR_EV_FORMAT)

/* ------------------------------------------------------------------ stream builder */

typedef struct { uint32_t *w; uint32_t n, cap; } sb_t;
static void sb_put(sb_t *b, uint32_t v)
{
    if (b->n == b->cap) { b->cap = b->cap ? 2 * b->cap : 4096; b->w = realloc(b->w, sizeof *b->w * b->cap); }
    b->w[b->n++] = v;
}
static void sb_free(sb_t *b) { free(b->w); b->w = 0; b->n = b->cap = 0; }

/* mode 2 data of group sequence k: top byte never A5 / 5A, the low byte used too (32-bit samples) */
static uint32_t dI(uint32_t k) { return 0x10000000u | (k & 0xFFFFu) << 8 | ((k * 37u) & 0xFFu); }
static uint32_t dQ(uint32_t k) { return 0xE0000000u | (k & 0xFFFFu) << 8 | ((k * 11u + 5u) & 0xFFu); }
#define FL_TX  1u
#define FL_SET 2u
static void g2v(sb_t *b, uint16_t seq, uint32_t fl, uint32_t i, uint32_t q)
{
    sb_put(b, 0xA5000000u | (uint32_t)seq << 8);
    sb_put(b, 0x5A000000u | 1u << 20 | 2u << 16 | (fl & 0xFFu) << 8);
    sb_put(b, q); sb_put(b, i);
    for (int k = 0; k < 4; k++) sb_put(b, 0);
}
static void g2(sb_t *b, uint16_t seq, uint32_t fl) { g2v(b, seq, fl, dI(seq), dQ(seq)); }

/* modes 1 / 3: 24-bit samples of frame index k (16 bits of k in Q) */
static uint32_t q24(uint32_t k) { return 0x300000u | (k & 0xFFFFu); }
static uint32_t i24(uint32_t k) { return (k * 3u + 0x812345u) & 0xFFFFFFu; }
static void f13v(sb_t *b, uint8_t n, int kind, int tx, uint32_t i, uint32_t q)
{
    sb_put(b, (q & 0xFFFFFFu) << 8 | n);
    sb_put(b, (i & 0xFFFFFFu) << 8 | ((uint32_t)~n & 0xFCu) | (uint32_t)tx << 1 | (uint32_t)kind);
}
static void f13(sb_t *b, uint32_t k, int kind, int tx) { f13v(b, (uint8_t)k, kind, tx, i24(k), q24(k)); }

static uint32_t rnd32(th_rng_t *r) { return (uint32_t)(th_uniform(r) * 4294967296.0); }
static uint32_t rndn(th_rng_t *r, uint32_t n) { return (uint32_t)(th_uniform(r) * n); }

/* ------------------------------------------------------------------ collector: run a stream through the deframer */

typedef struct {
    int32_t *iq; uint32_t *lost; uint8_t *ev, *mode;
    uint32_t n, cap, tail_lost, calls, errs, sumlost, evor;
    digi_dfr_stats_t st;
    digi_dfr_t d;
} col_t;

static void col_free(col_t *c) { free(c->iq); free(c->lost); free(c->ev); free(c->mode); memset(c, 0, sizeof *c); }

static void err(col_t *c, const char *what, uint32_t a, uint32_t b)
{
    if (c->errs++ < 5) printf("  invariant: %s (%u, %u)\n", what, a, b);
}

/* blkmax 0: the whole stream in one block; maxf 0: max_frames = nwords / 2 + 12 (and then every call must take all) */
static void run(col_t *c, const digi_dfr_cfg_t *cfg, const uint32_t *w, uint32_t n, uint32_t blkmax, uint32_t maxf, uint64_t seed)
{
    th_rng_t r; th_seed(&r, seed);
    memset(c, 0, sizeof *c);
    digi_dfr_init(&c->d, cfg);
    uint32_t i = 0;
    while (i < n) {
        uint32_t off = blkmax ? 1u + rndn(&r, blkmax) : n - i;
        if (off > n - i) off = n - i;
        while (off) {
            uint32_t mf = maxf ? maxf : off / 2u + 12u;
            int32_t *buf = malloc(sizeof *buf * 2u * (mf + 8u));
            for (uint32_t k = 2u * mf; k < 2u * (mf + 8u); k++) buf[k] = 0x5A5A5A5A;
            digi_dfr_out_t o;
            uint32_t t = digi_dfr_feed(&c->d, w + i, off, buf, mf, &o);
            c->calls++;
            if (t > off) err(c, "returned more than offered", t, off);
            for (uint32_t k = 2u * mf; k < 2u * (mf + 8u); k++) if (buf[k] != 0x5A5A5A5A) { err(c, "wrote past max_frames", k, mf); break; }
            if (o.nframes > mf) err(c, "nframes > max_frames", o.nframes, mf);
            if (!maxf && o.nframes == mf && t < off) err(c, "filled up with max_frames >= nwords/2+12", o.nframes, mf);
            if (t < off && !o.nframes && !o.lost) err(c, "stopped without a pair or a loss", t, off);
            if ((o.events & EV_TIME) && !o.nframes) err(c, "restart / format event without pairs", o.events, 0);
            if ((o.lost != 0) != ((o.events & DIGI_DFR_EV_LOST) != 0)) err(c, "EV_LOST vs lost", o.lost, o.events);
            if ((o.nframes || o.lost) && (o.mode < 1 || o.mode > 3)) err(c, "mode", o.mode, o.nframes);
            if (o.fs != (o.mode == 2 ? 12000u : o.mode ? 48000u : 0u)) err(c, "fs", o.fs, o.mode);
            if (t < off && !o.nframes && !o.lost) err(c, "stopped without delivering", t, off);
            c->evor |= o.events; c->sumlost += o.lost;
            if (o.nframes) {
                if (c->n + o.nframes > c->cap) {
                    c->cap = (c->n + o.nframes) * 2u + 1024u;
                    c->iq = realloc(c->iq, sizeof *c->iq * 2u * c->cap); c->lost = realloc(c->lost, sizeof *c->lost * c->cap);
                    c->ev = realloc(c->ev, c->cap); c->mode = realloc(c->mode, c->cap);
                }
                memcpy(c->iq + 2u * c->n, buf, sizeof *buf * 2u * o.nframes);
                for (uint32_t k = 0; k < o.nframes; k++) {
                    c->lost[c->n + k] = k ? 0 : c->tail_lost + o.lost;
                    c->ev[c->n + k] = k ? 0 : (uint8_t)(o.events & EV_TIME);
                    c->mode[c->n + k] = o.mode;
                }
                c->n += o.nframes; c->tail_lost = 0;
            } else c->tail_lost += o.lost;
            free(buf);
            i += t; off -= t;
            if (c->calls > 50u * n + 1000u) { err(c, "no progress", i, n); return; }
        }
    }
    c->st = c->d.stats;
    if (c->st.frames != c->n) err(c, "stats.frames vs pairs", c->st.frames, c->n);
    if (c->st.lost != c->sumlost) err(c, "stats.lost vs sum of out.lost", c->st.lost, c->sumlost);
}

static int same(const col_t *a, const col_t *b)
{
    return a->n == b->n && a->tail_lost == b->tail_lost && !memcmp(&a->st, &b->st, sizeof a->st) &&
           (!a->n || (!memcmp(a->iq, b->iq, sizeof *a->iq * 2u * a->n) && !memcmp(a->lost, b->lost, sizeof *a->lost * a->n) &&
                      !memcmp(a->ev, b->ev, a->n) && !memcmp(a->mode, b->mode, a->n)));
}

/* sequence of the pair from its value (-1: not a value of the generator) */
static int32_t dec2(const int32_t *p) { uint32_t k = ((uint32_t)p[0] >> 8) & 0xFFFFu; return (uint32_t)p[0] == dI(k) && (uint32_t)p[1] == dQ(k) ? (int32_t)k : -1; }
static int32_t dec13(const int32_t *p) { uint32_t k = ((uint32_t)p[1] >> 8) & 0xFFFFu; return (uint32_t)p[1] == q24(k) << 8 && (uint32_t)p[0] == i24(k) << 8 ? (int32_t)k : -1; }

/* every pair is the one its position says: index = pairs + lost since the last time reset (RESTART / FORMAT) */
static int quiet;
static uint32_t chk_seq(const col_t *c, int32_t (*dec)(const int32_t *))
{
    uint32_t bad = quiet ? 3 : 0, cnt = 0, base = 0;
    for (uint32_t i = 0; i < c->n; i++) {
        int32_t k = dec(c->iq + 2u * i);
        cnt += c->lost[i];
        if (k < 0) { if (bad++ < 3) printf("  pair %u: not a generated value (%08x %08x)\n", i, (unsigned)c->iq[2 * i], (unsigned)c->iq[2 * i + 1]); }
        else if (i == 0 || (c->ev[i] & EV_TIME)) base = (uint32_t)k - cnt;
        else if ((uint32_t)k != ((base + cnt) & 0xFFFFu)) { if (bad++ < 3) printf("  pair %u: index %d, expected %u\n", i, k, (base + cnt) & 0xFFFFu); }
        cnt++;
    }
    return quiet ? bad - 3 : bad;
}

/* ------------------------------------------------------------------ unit tests */

static void t_replies(void)
{
    digi_dfr_cap_t c; digi_dfr_query_t q;
    CHECK(DIGI_DFR_CMD_MODE(2, 0) == 0x7E010200u && DIGI_DFR_CMD_MODE(1, DIGI_DFR_STREAM_LAN) == 0x7E010101u, "mode word macro");
    CHECK(digi_dfr_parse_cap(0xFE4F0105u, &c) == 1 && c.version == 1 && c.caps == 0x05 && c.iq == 1 && c.known_version == 1, "FE4F0105");
    CHECK(digi_dfr_parse_cap(0xFE4F0165u, &c) == 1 && c.version == 1 && c.caps == 0x65 && c.iq == 1 && c.known_version == 1, "FE4F0165");
    CHECK(digi_dfr_parse_cap(0xFE4F0167u, &c) == 1 && c.iq == 1, "FE4F0167 (dsp_trx)");
    CHECK(digi_dfr_parse_cap(0xFE4F012Du, &c) == 1 && c.iq == 1 && c.caps == 0x2D, "FE4F012D (dsp_conv)");
    CHECK(digi_dfr_parse_cap(0xFE4F0101u, &c) == 1 && c.iq == 0, "no IQ bit");
    CHECK(digi_dfr_parse_cap(0xFE4F0204u, &c) == 1 && c.iq == 1 && c.known_version == 0 && c.version == 2, "unknown version");
    static const uint32_t no[] = { 0, 0xFFFFFFFFu, 0x7E000000u, 0xFE491217u, 0xFF4F0105u, 0xFE4E0105u, 0x4F01FE05u, 0x0105FE4Fu };
    for (unsigned i = 0; i < sizeof no / sizeof no[0]; i++) {
        memset(&c, 0xFF, sizeof c);
        CHECK(digi_dfr_parse_cap(no[i], &c) == 0 && !c.version && !c.caps && !c.iq && !c.known_version, "not a cap reply %08x", no[i]);
    }
    CHECK(digi_dfr_parse_cap(0xFE4F0105u, 0) == 1 && digi_dfr_parse_query(0xFE491217u, 0) == 1, "null out");
    CHECK(digi_dfr_parse_query(0xFE491217u, &q) == 1 && q.version == 1 && q.mode == 2 && q.stream == 1 && q.modes == 7 && q.fs == 12000, "FE491217");
    CHECK(digi_dfr_parse_query(0xFE491007u, &q) == 1 && q.mode == 0 && q.stream == 0 && q.fs == 0, "FE491007 (off)");
    CHECK(digi_dfr_parse_query(0xFE491127u, &q) == 1 && q.mode == 1 && q.stream == 2 && q.fs == 48000, "FE491127");
    CHECK(digi_dfr_parse_query(0xFE491307u, &q) == 1 && q.mode == 3 && q.fs == 48000, "FE491307");
    static const uint32_t nq[] = { 0xFE491407u, 0xFE491037u, 0xFE4F0105u, 0, 0xFE48120 };
    for (unsigned i = 0; i < sizeof nq / sizeof nq[0]; i++) {
        memset(&q, 0xFF, sizeof q);
        CHECK(digi_dfr_parse_query(nq[i], &q) == 0 && !q.mode && !q.fs && !q.version && !q.modes, "not a query reply %08x", nq[i]);
    }
}

/* mode 2: lock from every start word, behind 0 .. 2 zero frames; exact I / Q (I first) */
static void t_lock2(void)
{
    enum { NG = 40 };
    sb_t s = { 0 };
    for (int g = 0; g < NG; g++) g2(&s, (uint16_t)(100 + g), 0);
    int okall = 1;
    for (uint32_t off = 0; off < 16; off++)
        for (uint32_t z = 0; z <= 5; z++) {
            sb_t in = { 0 };
            for (uint32_t k = 0; k < z; k++) sb_put(&in, 0);
            for (uint32_t k = off; k < s.n; k++) sb_put(&in, s.w[k]);
            col_t c; run(&c, 0, in.w, in.n, 0, 0, 1);
            uint32_t g0 = (off + 7) / 8, ok = c.errs == 0 && c.n == NG - g0 && c.st.locks == 1 && c.st.lost == 0 && c.st.skipped_words == z + g0 * 8 - off;
            for (uint32_t i = 0; ok && i < c.n; i++) ok = (uint32_t)c.iq[2 * i] == dI(100 + g0 + i) && (uint32_t)c.iq[2 * i + 1] == dQ(100 + g0 + i) && c.mode[i] == 2;
            ok = ok && !(c.evor & (EV_TIME | DIGI_DFR_EV_LOST | DIGI_DFR_EV_UNLOCK)) && (c.evor & DIGI_DFR_EV_LOCK);
            if (!ok) { okall = 0; printf("  lock2 off %u zeros %u: n %u locks %u skipped %u\n", off, z, c.n, c.st.locks, c.st.skipped_words); }
            col_free(&c); sb_free(&in);
        }
    CHECK(okall, "mode 2 lock at every offset 0..15 behind 0..5 zero words, exact I, Q");
    {   /* I, Q of the full range, negative too */
        sb_t t = { 0 };
        for (int g = 0; g < 4; g++) g2v(&t, (uint16_t)g, 0, g & 1 ? 0x80000000u : 0x7FFFFFFFu, g & 1 ? 0x00000001u : 0xFFFFFF00u);
        col_t c; run(&c, 0, t.w, t.n, 0, 0, 1);
        CHECK(c.n == 4 && c.iq[0] == 0x7FFFFFFF && c.iq[1] == (int32_t)0xFFFFFF00u && c.iq[2] == (int32_t)0x80000000u && c.iq[3] == 1, "full-range values, I first");
        col_free(&c); sb_free(&t);
    }
    sb_free(&s);
}

static uint32_t lost_at(const col_t *c, uint32_t pair) { return pair < c->n ? c->lost[pair] : 0xFFFFFFFFu; }

/* sequence: loss d - 1, repeats (0 and >= 0x8000) dropped, wrap at 0xFFFF */
static void t_seq(void)
{
    static const uint16_t sq[] = { 10, 11, 12, 13, 15, 15, 14, 16, 20, 21, 0x8020, 22, 0x7000, 0xE000, 0xFFFD, 0xFFFE, 0xFFFF, 0, 1, 3, 4 };
    sb_t s = { 0 };
    for (unsigned k = 0; k < sizeof sq / sizeof sq[0]; k++) g2(&s, sq[k], 0);
    col_t c; run(&c, 0, s.w, s.n, 0, 0, 1);
    /* delivered: all but the second 15, 14 (step 0xFFFF) and 0x8020 (step 0x800B) */
    static const uint16_t want[] = { 10, 11, 12, 13, 15, 16, 20, 21, 22, 0x7000, 0xE000, 0xFFFD, 0xFFFE, 0xFFFF, 0, 1, 3, 4 };
    static const uint32_t wl[] = { 0, 0, 0, 0, 1, 0, 3, 0, 0, 0x7000 - 23, 0xE000 - 0x7001, 0xFFFD - 0xE001, 0, 0, 0, 0, 1, 0 };
    uint32_t sl = 0; for (unsigned i = 0; i < 18; i++) sl += wl[i];
    int ok = c.n == 18 && c.errs == 0;
    for (unsigned i = 0; ok && i < 18; i++) ok = dec2(c.iq + 2 * i) == want[i] && c.lost[i] == wl[i];
    CHECK(ok, "sequence: lost d-1, repeats dropped, wrap (n %u)", c.n);
    CHECK(c.st.repeats == 3 && c.st.lost == sl && c.st.restarts == 0 && c.st.sync_losses == 0, "repeats %u lost %u", c.st.repeats, c.st.lost);
    col_free(&c); sb_free(&s);
    /* every call that has a loss starts with it: with max_frames 1 the lost pairs sit on the right pair */
    sb_t t = { 0 };
    for (unsigned k = 0; k < sizeof sq / sizeof sq[0]; k++) g2(&t, sq[k], 0);
    col_t a, b; run(&a, 0, t.w, t.n, 0, 0, 1); run(&b, 0, t.w, t.n, 3, 1, 7);
    CHECK(same(&a, &b) && b.errs == 0, "sequence: one block = 3-word blocks with max_frames 1");
    col_free(&a); col_free(&b); sb_free(&t);
}

/* a word slipped or added inside group 20: unlock, relock, the loss counted from the sequence (or RELOCK_FRESH) */
static void t_slip(void)
{
    enum { NG = 60, G = 20 };
    int okd = 1, okf = 1;
    for (int add = 0; add < 2; add++)
        for (uint32_t k = 0; k < 8; k++) {
            sb_t s = { 0 }, in = { 0 };
            for (int g = 0; g < NG; g++) g2(&s, (uint16_t)(0x100 + g), 0);
            for (uint32_t i = 0; i < s.n; i++) {
                if (i == G * 8 + k) { if (add) sb_put(&in, 0); else continue; }
                sb_put(&in, s.w[i]);
            }
            col_t c; run(&c, 0, in.w, in.n, 0, 0, 1);
            uint32_t bad = chk_seq(&c, dec2);
            /* group 20 itself is broken: any word lost (strict: a lost word 4..7 pulls the next HDR into word 7), an added
             * word between HDR and INFO or in front of the samples; an added word in front of HDR or among 4..7 breaks only 21 */
            int lostg = !add || (k >= 1 && k <= 3);
            if (!(c.errs == 0 && bad == 0 && c.st.locks == 2 && c.st.sync_losses == 1 && c.n + c.st.lost == NG && c.st.lost == (uint32_t)lostg && c.st.restarts == 0 &&
                  (!lostg || lost_at(&c, G) == 1))) {
                okd = 0; printf("  slip add %d word %u: n %u lost %u locks %u unl %u bad %u\n", add, k, c.n, c.st.lost, c.st.locks, c.st.sync_losses, bad);
            }
            col_free(&c);
            digi_dfr_cfg_t cf = { DIGI_DFR_F_RELOCK_FRESH, 0, 0 };
            run(&c, &cf, in.w, in.n, 0, 0, 1);
            bad = chk_seq(&c, dec2);
            if (!(c.errs == 0 && bad == 0 && c.st.sync_losses == 1 && c.st.restarts == 1 && c.st.lost == 0 && c.n == NG - (uint32_t)lostg && (c.evor & DIGI_DFR_EV_RESTART))) {
                okf = 0; printf("  slip fresh add %d word %u: n %u lost %u restarts %u\n", add, k, c.n, c.st.lost, c.st.restarts);
            }
            col_free(&c); sb_free(&s); sb_free(&in);
        }
    CHECK(okd, "slipped / added word: unlock, relock, loss from the sequence");
    CHECK(okf, "slipped / added word with RELOCK_FRESH: restart, no loss counted");
    {   /* a long search (more words than the 16-bit sequence counts) is a restart, not a loss */
        sb_t s = { 0 };
        for (int g = 0; g < 10; g++) g2(&s, (uint16_t)g, 0);
        for (uint32_t i = 0; i < 8u * 0x7FFFu + 5u; i++) sb_put(&s, 0);
        for (int g = 0; g < 10; g++) g2(&s, (uint16_t)(g + 30), 0);
        col_t c; run(&c, 0, s.w, s.n, 0, 0, 1);
        CHECK(c.n == 20 && c.st.lost == 0 && c.st.restarts == 1 && (c.ev[10] & DIGI_DFR_EV_RESTART), "gap beyond the sequence: restart (n %u lost %u)", c.n, c.st.lost);
        col_free(&c); sb_free(&s);
    }
}

static void t_settling(void)
{
    sb_t s = { 0 };
    for (int g = 0; g < 40; g++) g2(&s, (uint16_t)g, g < 20 ? FL_SET : 0);
    col_t c; run(&c, 0, s.w, s.n, 0, 0, 1);
    CHECK(c.n == 20 && dec2(c.iq) == 20 && c.st.settling == 20 && c.st.lost == 0 && !(c.evor & EV_TIME), "SETTLING skipped (n %u)", c.n);
    col_free(&c);
    digi_dfr_cfg_t k = { DIGI_DFR_F_KEEP_SETTLING, 0, 0 };
    run(&c, &k, s.w, s.n, 0, 0, 1);
    CHECK(c.n == 40 && dec2(c.iq) == 0 && c.st.settling == 20, "SETTLING kept (n %u settling %u)", c.n, c.st.settling);
    col_free(&c); sb_free(&s);
    /* a restart of the stream in the middle (a mode word): RESTART on the first pair after it */
    for (int g = 0; g < 50; g++) g2(&s, (uint16_t)(1000 + g), 0);
    for (int g = 0; g < 30; g++) g2(&s, (uint16_t)g, g < 20 ? FL_SET : 0);
    run(&c, 0, s.w, s.n, 0, 0, 1);
    CHECK(c.n == 60 && c.st.restarts == 1 && (c.ev[50] & DIGI_DFR_EV_RESTART) && dec2(c.iq + 100) == 20 && c.st.lost == 0 && c.st.repeats == 0, "restart seen (n %u restarts %u)", c.n, c.st.restarts);
    col_free(&c);
    col_t b; run(&b, 0, s.w, s.n, 2, 1, 3);
    run(&c, 0, s.w, s.n, 0, 0, 1);
    CHECK(same(&c, &b), "restart: event on the same pair with 2-word blocks, max_frames 1");
    col_free(&b); col_free(&c);
    digi_dfr_cfg_t nr = { DIGI_DFR_F_NO_RESTART, 0, 0 };
    run(&c, &nr, s.w, s.n, 0, 0, 1);
    CHECK(c.n == 50 && c.st.repeats == 30 && c.st.restarts == 0, "NO_RESTART: the sequence rule alone (n %u repeats %u)", c.n, c.st.repeats);
    col_free(&c); sb_free(&s);
}

static void t_tx(void)
{
    sb_t s = { 0 };
    for (int g = 0; g < 30; g++) g2(&s, (uint16_t)g, g >= 10 && g < 15 ? FL_TX : 0);
    col_t c; run(&c, 0, s.w, s.n, 0, 0, 1);
    int z = 1; for (int i = 10; i < 15; i++) z = z && c.iq[2 * i] == 0 && c.iq[2 * i + 1] == 0;
    CHECK(c.n == 30 && z && dec2(c.iq + 30) == 15 && c.st.tx_frames == 5 && (c.evor & DIGI_DFR_EV_TX) && c.st.lost == 0, "TX default: zeros");
    col_free(&c);
    digi_dfr_cfg_t p = { DIGI_DFR_F_TX_PASS, 0, 0 };
    run(&c, &p, s.w, s.n, 0, 0, 1);
    CHECK(c.n == 30 && chk_seq(&c, dec2) == 0 && c.st.tx_frames == 5, "TX_PASS: as received");
    col_free(&c);
    digi_dfr_cfg_t d = { DIGI_DFR_F_TX_DROP, 0, 0 };
    run(&c, &d, s.w, s.n, 0, 0, 1);
    CHECK(c.n == 25 && c.st.lost == 5 && lost_at(&c, 10) == 5 && dec2(c.iq + 20) == 15 && chk_seq(&c, dec2) == 0 && c.st.tx_frames == 5, "TX_DROP: counted as lost");
    col_free(&c);
    col_t b; run(&b, &d, s.w, s.n, 5, 2, 9); run(&c, &d, s.w, s.n, 0, 0, 1);
    CHECK(same(&b, &c), "TX_DROP: same with 5-word blocks, max_frames 2");
    col_free(&b); col_free(&c); sb_free(&s);
    /* modes 1 / 3: R bit 1 */
    for (int k = 0; k < 40; k++) f13(&s, (uint32_t)k, 0, k >= 20 && k < 23);
    run(&c, 0, s.w, s.n, 0, 0, 1);
    CHECK(c.n == 40 && c.iq[40] == 0 && c.iq[45] == 0 && dec13(c.iq + 46) == 23 && c.st.tx_frames == 3, "mode 1 TX: zeros");
    col_free(&c); sb_free(&s);
}

static void t_lax(void)
{
    sb_t s = { 0 };
    for (int g = 0; g < 30; g++) { g2(&s, (uint16_t)g, 0); s.w[s.n - 2] = 1; }     /* word 6 not zero */
    col_t c; run(&c, 0, s.w, s.n, 0, 0, 1);
    CHECK(c.n == 0 && c.st.locks == 0, "strict: no lock on groups with a reserved word set");
    col_free(&c);
    digi_dfr_cfg_t l = { DIGI_DFR_F_LAX, 0, 0 };
    run(&c, &l, s.w, s.n, 0, 0, 1);
    CHECK(c.n == 30 && chk_seq(&c, dec2) == 0, "LAX: delivered (n %u)", c.n);
    col_free(&c); sb_free(&s);
    /* one group with a bad field: strict ends the lock (hdr_errors), LAX passes it */
    static const struct { uint32_t word, val; const char *what; } bf[] = {
        { 1, 0x5A220000u, "INFO version 2" }, { 1, 0x5A130000u, "INFO mode 3" }, { 1, 0x5A120400u, "flag bit 10" },
        { 1, 0x5A120001u, "INFO low byte" }, { 0, 0xA5001401u, "HDR low byte" }, { 4, 7u, "word 4" }, { 7, 0x100u, "word 7" } };
    for (unsigned t = 0; t < sizeof bf / sizeof bf[0]; t++) {
        for (int g = 0; g < 60; g++) g2(&s, (uint16_t)g, 0);
        s.w[20 * 8 + bf[t].word] = bf[t].val;
        run(&c, 0, s.w, s.n, 0, 0, 1);
        CHECK(c.st.hdr_errors == 1 && c.st.sync_losses == 1 && c.n == 59 && c.st.lost == 1 && chk_seq(&c, dec2) == 0, "strict, %s: hdr_errors %u n %u", bf[t].what, c.st.hdr_errors, c.n);
        col_free(&c);
        run(&c, &l, s.w, s.n, 0, 0, 1);
        CHECK(c.st.hdr_errors == 0 && c.st.sync_losses == 0 && c.n == 60, "LAX, %s: n %u", bf[t].what, c.n);
        col_free(&c); sb_free(&s);
    }
}

static void t_rj24(void)
{
    sb_t s = { 0 };
    for (int g = 0; g < 30; g++) g2(&s, (uint16_t)(g + 7), 0);
    for (uint32_t i = 0; i < s.n; i++) s.w[i] >>= 8;              /* a 24-bit receiver: bits 23..0 */
    digi_dfr_cfg_t rj = { DIGI_DFR_F_RJ24, 0, 0 };
    col_t c; run(&c, &rj, s.w + 3, s.n - 3, 0, 0, 1);
    int ok = c.n == 29;
    for (uint32_t i = 0; ok && i < c.n; i++) ok = (uint32_t)c.iq[2 * i] == (dI(8 + i) & ~0xFFu) && (uint32_t)c.iq[2 * i + 1] == (dQ(8 + i) & ~0xFFu);
    CHECK(ok, "RJ24: 24-bit words shifted, lock and values (n %u)", c.n);
    col_free(&c);
    run(&c, 0, s.w, s.n, 0, 0, 1);
    CHECK(c.n == 0 && c.st.locks == 0, "right-justified words without RJ24: no lock");
    col_free(&c); sb_free(&s);
    for (int k = 0; k < 100; k++) f13(&s, (uint32_t)k, 0, 0);
    for (uint32_t i = 0; i < s.n; i++) s.w[i] >>= 8;
    run(&c, &rj, s.w, s.n, 0, 0, 1);
    CHECK(c.n == 0 && c.st.locks == 0, "RJ24: modes 1 / 3 are not searched");
    col_free(&c); sb_free(&s);
}

static void t_mode13(void)
{
    enum { N = 200 };
    int okall = 1;
    for (int kind = 0; kind < 2; kind++)
        for (uint32_t off = 0; off < 4; off++)
            for (uint32_t z = 0; z < 4; z++) {
                sb_t s = { 0 }, in = { 0 };
                for (uint32_t k = 0; k < N; k++) f13(&s, 250 + k, kind, 0);     /* counter wraps 255 -> 0 */
                for (uint32_t k = 0; k < z; k++) sb_put(&in, 0);
                for (uint32_t k = off; k < s.n; k++) sb_put(&in, s.w[k]);
                col_t c; run(&c, 0, in.w, in.n, 0, 0, 1);
                uint32_t g0 = (off + 1) / 2;
                int ok = c.errs == 0 && c.n == N - g0 && c.st.locks == 1 && c.st.lost == 0 && c.st.tag_errors == 0 && c.st.skipped_words == z + 2 * g0 - off;
                for (uint32_t i = 0; ok && i < c.n; i++) ok = dec13(c.iq + 2 * i) == (int32_t)(250 + g0 + i) && c.mode[i] == (kind ? 3 : 1);
                if (!ok) { okall = 0; printf("  mode %d off %u z %u: n %u locks %u lost %u\n", kind ? 3 : 1, off, z, c.n, c.st.locks, c.st.lost); }
                col_free(&c); sb_free(&s); sb_free(&in);
            }
    CHECK(okall, "modes 1 / 3: lock at every offset, counter wrap, tags masked, I first");

    sb_t s = { 0 };
    col_t c;
    /* lost frames counted from the counter */
    for (uint32_t k = 0; k < N; k++) if (k < 50 || k > 52) f13(&s, k, 0, 0);
    run(&c, 0, s.w, s.n, 0, 0, 1);
    CHECK(c.n == N - 3 && c.st.lost == 3 && lost_at(&c, 50) == 3 && chk_seq(&c, dec13) == 0, "mode 1: 3 lost frames");
    col_free(&c); sb_free(&s);
    /* tag errors: 1 .. 3 do not end the lock (default bad_max 4), 4 do; bad_max 6 */
    static const struct { uint32_t nb; uint8_t bmax; uint32_t unl; } tb[] = { { 1, 0, 0 }, { 3, 0, 0 }, { 4, 0, 1 }, { 5, 6, 0 }, { 6, 6, 1 }, { 2, 2, 1 } };
    for (unsigned t = 0; t < sizeof tb / sizeof tb[0]; t++) {
        for (uint32_t k = 0; k < N; k++) f13(&s, k, 1, 0);
        for (uint32_t k = 0; k < tb[t].nb; k++) s.w[2 * (60 + k) + 1] ^= 0x04u;
        digi_dfr_cfg_t cf = { 0, 0, tb[t].bmax };
        run(&c, &cf, s.w, s.n, 0, 0, 1);
        CHECK(c.st.tag_errors == tb[t].nb && c.st.sync_losses == tb[t].unl && c.st.locks == 1 + tb[t].unl && c.n + c.st.lost == N && c.st.lost == tb[t].nb &&
              chk_seq(&c, dec13) == 0, "mode 3: %u tag errors, bad_max %u: unlocks %u tag_errors %u n %u lost %u", tb[t].nb, tb[t].bmax, c.st.sync_losses, c.st.tag_errors, c.n, c.st.lost);
        col_free(&c); sb_free(&s);
    }
    /* one word lost (an L word): default unlocks and relocks, values stay exact; TAG_ONLY keeps the lock on misaligned pairs */
    for (uint32_t k = 0; k < N; k++) f13(&s, k, 0, 0);
    memmove(s.w + 100, s.w + 101, sizeof *s.w * (s.n - 101)); s.n--;
    run(&c, 0, s.w, s.n, 0, 0, 1);
    CHECK(c.st.sync_losses == 1 && c.st.locks == 2 && chk_seq(&c, dec13) == 0 && c.n + c.st.lost == N && c.st.tag_errors == 4, "mode 1 slip: unlock, relock, exact (n %u lost %u tag %u)", c.n, c.st.lost, c.st.tag_errors);
    col_free(&c);
    digi_dfr_cfg_t to = { DIGI_DFR_F_TAG_ONLY, 0, 0 };
    run(&c, &to, s.w, s.n, 0, 0, 1);
    quiet = 1; uint32_t bad = chk_seq(&c, dec13); quiet = 0;
    CHECK(c.st.sync_losses == 0 && bad > 0, "TAG_ONLY after a slip: lock kept on misaligned pairs (bad pairs %u, unlocks %u)", bad, c.st.sync_losses);
    col_free(&c); sb_free(&s);
    /* TAG_ONLY: a gap is believed without the next frame; default: the gap frame waits for its successor */
    for (uint32_t k = 0; k < 22; k++) f13(&s, k < 20 ? k : k + 5, 0, 0);     /* 0 .. 19, 25, 26 */
    run(&c, &to, s.w, s.n - 2, 0, 0, 1);
    CHECK(c.n == 21 && c.st.lost == 5, "TAG_ONLY: gap taken at once (n %u)", c.n);
    col_free(&c);
    run(&c, 0, s.w, s.n, 0, 0, 1);
    CHECK(c.n == 22 && c.st.lost == 5 && lost_at(&c, 20) == 5 && chk_seq(&c, dec13) == 0, "default: gap confirmed by the next frame");
    col_free(&c);
    { digi_dfr_t d; digi_dfr_out_t o; int32_t iq[64];
      digi_dfr_init(&d, 0);
      uint32_t t = digi_dfr_feed(&d, s.w, s.n - 2, iq, 32, &o);           /* the gap frame is the last one: held */
      CHECK(t == s.n - 2 && o.nframes == 20 && d.nhold == 2, "default: unconfirmed gap frame held (n %u hold %u)", o.nframes, d.nhold);
      t = digi_dfr_feed(&d, s.w + s.n - 2, 2, iq, 32, &o);
      CHECK(t == 2 && o.nframes == 2 && o.lost == 5 && (o.events & DIGI_DFR_EV_LOST) && dec13(iq) == 25, "default: confirmed in the next call"); }
    sb_free(&s);
    /* a repeated frame is dropped */
    for (uint32_t k = 0; k < 30; k++) { f13(&s, k, 0, 0); if (k == 15) f13(&s, k, 0, 0); }
    run(&c, 0, s.w, s.n, 0, 0, 1);
    CHECK(c.n == 30 && c.st.repeats == 1 && c.st.lost == 0 && chk_seq(&c, dec13) == 0, "mode 1: repeated frame dropped");
    col_free(&c); sb_free(&s);
}

/* format change 2 -> 1 -> 3; the modes mask */
static void t_format(void)
{
    sb_t s = { 0 };
    for (int g = 0; g < 40; g++) g2(&s, (uint16_t)(500 + g), 0);
    for (uint32_t k = 0; k < 100; k++) f13(&s, k, 0, 0);
    for (uint32_t k = 0; k < 50; k++) f13(&s, 1000 + k, 1, 0);
    col_t c; run(&c, 0, s.w, s.n, 0, 0, 1);
    /* 1 -> 3: the kind bit differs, so the first 4 mode 3 frames are tag errors (bad_max) before the new lock */
    int ok = c.n == 186 && c.st.format_changes == 2 && (c.ev[40] & DIGI_DFR_EV_FORMAT) && (c.ev[140] & DIGI_DFR_EV_FORMAT) && c.st.lost == 0 && c.st.sync_losses == 2;
    for (uint32_t i = 0; ok && i < c.n; i++) {
        int m = i < 40 ? 2 : i < 140 ? 1 : 3;
        ok = c.mode[i] == m && (m == 2 ? dec2(c.iq + 2 * i) == (int32_t)(500 + i) : dec13(c.iq + 2 * i) == (int32_t)(m == 1 ? i - 40 : 1004 + i - 140));
        if (i != 40 && i != 140 && c.ev[i]) ok = 0;
    }
    CHECK(ok, "format change 2 -> 1 -> 3 reported with EV_FORMAT, one format per call (n %u changes %u)", c.n, c.st.format_changes);
    col_free(&c);
    col_t b; run(&b, 0, s.w, s.n, 0, 7, 1); run(&c, 0, s.w, s.n, 0, 0, 1);
    CHECK(same(&b, &c), "format change: the same with max_frames 7");
    col_free(&b); col_free(&c);
    /* modes mask: mode 2 only - mode 1 / 3 frames are ignored; back to mode 2 is a restart, not a format change */
    for (int g = 0; g < 30; g++) g2(&s, (uint16_t)g, 0);
    digi_dfr_cfg_t m2 = { 0, 2, 0 };
    run(&c, &m2, s.w, s.n, 0, 0, 1);
    CHECK(c.n == 69 && c.st.ignored == 146 && c.st.format_changes == 0 && (c.ev[40] & DIGI_DFR_EV_RESTART) && !(c.evor & DIGI_DFR_EV_FORMAT) && c.st.restarts == 1,
          "modes = mode 2: frames ignored (n %u ignored %u)", c.n, c.st.ignored);
    col_free(&c);
    digi_dfr_cfg_t m1 = { 0, 1, 0 };
    run(&c, &m1, s.w, s.n, 0, 0, 1);
    CHECK(c.n == 100 && c.st.ignored == 40 + 46 + 29 && c.mode[0] == 1 && !(c.evor & EV_TIME), "modes = mode 1 (n %u ignored %u)", c.n, c.st.ignored);
    col_free(&c); sb_free(&s);
}

/* a stream with a bit of everything */
static void mixed(sb_t *s, th_rng_t *r)
{
    for (int k = 0; k < 5; k++) sb_put(s, 0);
    for (int g = 0; g < 100; g++) {
        if (g >= 60 && g <= 62) continue;
        g2(s, (uint16_t)g, (g < 20 ? FL_SET : 0) | (g >= 50 && g <= 52 ? FL_TX : 0));
        if (g == 70) g2(s, (uint16_t)g, 0);
        if (g == 80) { s->n--; s->w[s->n - 5] = 0; }                       /* a word lost */
        if (g == 90) sb_put(s, rnd32(r));                                  /* a word added */
    }
    for (int g = 0; g < 30; g++) g2(s, (uint16_t)g, g < 20 ? FL_SET : 0);
    for (int k = 0; k < 37; k++) sb_put(s, rnd32(r));
    for (uint32_t k = 0; k < 300; k++) {
        if (k >= 100 && k <= 102) continue;
        f13(s, k, 0, k >= 120 && k < 125);
        if (k == 150) s->w[s->n - 1] ^= 0x10u;
        if (k == 200) f13(s, k, 0, 0);
        if (k == 250) { s->w[s->n - 2] = s->w[s->n - 1]; s->n--; }       /* an L word lost */
    }
    for (int k = 0; k < 3; k++) sb_put(s, 0);
    for (uint32_t k = 0; k < 100; k++) f13(s, 7000 + k, 1, k % 17 == 3);
    for (int g = 0; g < 40; g++) g2(s, (uint16_t)(0xFFF0 + g), 0);
}

static void t_blocks(void)
{
    th_rng_t r; th_seed(&r, 77);
    sb_t s = { 0 }; mixed(&s, &r);
    static const digi_dfr_cfg_t cfgs[] = {
        { 0, 0, 0 }, { DIGI_DFR_F_LAX, 0, 0 }, { DIGI_DFR_F_RELOCK_FRESH, 0, 0 }, { DIGI_DFR_F_KEEP_SETTLING | DIGI_DFR_F_TX_PASS, 0, 0 },
        { DIGI_DFR_F_TX_DROP | DIGI_DFR_F_NO_RESTART, 0, 0 }, { DIGI_DFR_F_TAG_ONLY, 0, 0 }, { 0, 2, 0 }, { 0, 5, 2 } };
    static const uint32_t bm[] = { 1, 2, 5, 17, 300, 5000 }, mf[] = { 0, 1, 2, 7 };
    for (unsigned k = 0; k < sizeof cfgs / sizeof cfgs[0]; k++) {
        col_t ref; run(&ref, &cfgs[k], s.w, s.n, 0, 0, 1);
        int ok = ref.errs == 0 && ref.n > 100, nr = 0;
        for (unsigned b = 0; b < sizeof bm / sizeof bm[0]; b++)
            for (unsigned m = 0; m < sizeof mf / sizeof mf[0]; m++) {
                col_t c; run(&c, &cfgs[k], s.w, s.n, bm[b], mf[m], 1000 + 10 * b + m);
                if (!same(&ref, &c) || c.errs) { ok = 0; if (nr++ < 3) printf("  cfg %u blocks 1..%u max_frames %u: n %u / %u errs %u\n", k, bm[b], mf[m], c.n, ref.n, c.errs); }
                col_free(&c);
            }
        CHECK(ok, "block-size invariance, cfg %u (flags %04x modes %u): %u pairs, %u lost, %u locks, %u restarts, %u format changes", k, cfgs[k].flags, cfgs[k].modes,
              ref.n, ref.st.lost, ref.st.locks, ref.st.restarts, ref.st.format_changes);
        col_free(&ref);
    }
    sb_free(&s);
    /* RJ24 */
    for (int g = 0; g < 200; g++) if (g % 37 != 5) g2(&s, (uint16_t)(g + g / 16 * 3), 0);
    s.w[600] = 0x12345678u;
    for (uint32_t i = 0; i < s.n; i++) s.w[i] >>= 8;
    digi_dfr_cfg_t rj = { DIGI_DFR_F_RJ24, 0, 0 };
    col_t ref, c; run(&ref, &rj, s.w, s.n, 0, 0, 1);
    int ok = ref.n > 100;
    for (unsigned b = 0; b < 4; b++) { run(&c, &rj, s.w, s.n, bm[b], b, 5 + b); ok = ok && same(&ref, &c) && !c.errs; col_free(&c); }
    CHECK(ok, "block-size invariance, RJ24");
    col_free(&ref); sb_free(&s);
}

static void t_lost_audio(void)
{
    digi_dfr_t d; digi_dfr_init(&d, 0);
    digi_dfr_out_t o = { 0 };
    o.mode = 2; o.lost = 1; o.events = DIGI_DFR_EV_LOST;
    uint32_t a = digi_dfr_lost_audio(&d, &o), b = digi_dfr_lost_audio(&d, &o);
    o.lost = 2; uint32_t e = digi_dfr_lost_audio(&d, &o);
    CHECK(a == 0 && b == 1 && e == 1 && d.rem == 4, "mode 2: 1, 1, 2 lost -> %u %u %u audio (rem %u)", a, b, e, d.rem);
    o.lost = 3; a = digi_dfr_lost_audio(&d, &o);                            /* 4 + 12 = 16 sixths */
    CHECK(a == 2 && d.rem == 4, "mode 2: 3 lost -> %u", a);
    o.mode = 1; o.lost = 5; o.events = DIGI_DFR_EV_LOST | DIGI_DFR_EV_FORMAT;
    a = digi_dfr_lost_audio(&d, &o);
    CHECK(a == 0 && d.rem == 5, "format change clears the remainder; mode 1: 5 lost -> %u (rem %u)", a, d.rem);
    o.events = DIGI_DFR_EV_LOST; o.lost = 1; a = digi_dfr_lost_audio(&d, &o);
    CHECK(a == 1 && d.rem == 0, "mode 1: remainder carried");
    o.lost = 0; o.mode = 3; CHECK(digi_dfr_lost_audio(&d, &o) == 0 && d.rem == 0, "nothing lost");
    o.lost = 7; a = digi_dfr_lost_audio(&d, &o); CHECK(a == 1 && d.rem == 1, "mode 3: 7 -> 1");
    o.mode = 0; o.lost = 7; CHECK(digi_dfr_lost_audio(&d, &o) == 0 && d.rem == 1, "mode 0: nothing");
    d.rem = 0; o.mode = 2; o.lost = 0xFFFFFFFFu; a = digi_dfr_lost_audio(&d, &o);
    uint64_t t = (uint64_t)0xFFFFFFFFu * 4u;
    CHECK(a == (uint32_t)(t / 6) && d.rem == t % 6, "no overflow: %u", a);
    /* sum over a run = total * 4 / 6 exactly (rounded down) */
    th_rng_t r; th_seed(&r, 3); uint64_t tot = 0, aud = 0; d.rem = 0; o.mode = 2; o.events = 0;
    for (int i = 0; i < 10000; i++) { o.lost = rndn(&r, 50); tot += o.lost; aud += digi_dfr_lost_audio(&d, &o); }
    CHECK(aud == tot * 4 / 6 && d.rem == tot * 4 % 6, "mode 2 running sum");
}

/* random words: never a lock, never a pair */
static void t_garbage(void)
{
    th_rng_t r; th_seed(&r, 99);
    enum { N = 400000 };
    uint32_t *w = malloc(sizeof *w * N);
    for (uint32_t i = 0; i < N; i++) w[i] = rnd32(&r);
    for (uint32_t i = 0; i < N; i += 997) { w[i] = 0xA5000000u | (w[i] & 0xFFFF00u); if (i + 1 < N) w[i + 1] = 0x5A120000u; }   /* lone markers */
    static const digi_dfr_cfg_t cf[] = { { 0, 0, 0 }, { DIGI_DFR_F_LAX, 0, 0 }, { DIGI_DFR_F_RJ24 | DIGI_DFR_F_LAX, 0, 0 }, { DIGI_DFR_F_TAG_ONLY, 0, 1 } };
    for (unsigned k = 0; k < 4; k++) {
        col_t c; run(&c, &cf[k], w, N, k ? 4000 : 1, k, 11 + k);
        CHECK(c.n == 0 && c.st.locks == 0 && c.errs == 0 && c.st.skipped_words >= N - 24, "garbage cfg %u: pairs %u locks %u", k, c.n, c.st.locks);
        col_free(&c);
    }
    free(w);
    {   /* argument corners */
        digi_dfr_t d; digi_dfr_out_t o; int32_t iq[2];
        digi_dfr_init(&d, 0);
        CHECK(digi_dfr_feed(&d, 0, 0, iq, 1, &o) == 0 && o.nframes == 0 && o.events == 0, "empty call");
        sb_t s = { 0 }; for (int g = 0; g < 5; g++) g2(&s, (uint16_t)g, 0);
        uint32_t t = digi_dfr_feed(&d, s.w, s.n, 0, 0, &o);
        CHECK(t == 0 && o.nframes == 0 && d.locked == 2 && (o.events & DIGI_DFR_EV_LOCK), "max_frames 0: stops in front of the first pair (took %u)", t);
        t = digi_dfr_feed(&d, s.w + t, s.n - t, iq, 1, 0);
        CHECK(t == 8 && iq[0] == (int32_t)dI(0), "null out pointer");
        digi_dfr_reset(&d);
        CHECK(d.locked == 0 && d.nhold == 0 && d.stats.frames == 1, "reset keeps stats");
        sb_free(&s);
    }
}

/* randomized: a mode 2 / mode 1 stream with group / frame loss, repeats, slipped and added words, bursts */
static void t_fuzz(void)
{
    th_rng_t r; th_seed(&r, 2026);
    uint32_t fails = 0, inv = 0, iters = 0, pairs = 0, unl = 0, rst = 0;
    for (int it = 0; it < 600; it++, iters++) {
        sb_t s = { 0 };
        int m13 = it & 1, ng = 200 + (int)rndn(&r, 600);
        uint32_t k = rnd32(&r) & 0xFFFFu;
        digi_dfr_cfg_t cf = { 0, 0, 0 };
        if (rndn(&r, 3) == 0) cf.flags |= DIGI_DFR_F_RELOCK_FRESH;
        if (rndn(&r, 4) == 0) cf.bad_max = (uint8_t)(1 + rndn(&r, 6));
        for (int g = 0; g < ng; g++, k++) {
            uint32_t op = rndn(&r, 1000);
            if (op < 15) { k += rndn(&r, 20); }                          /* lost units */
            /* Mode 1 / 3 limit of the format: when n = 0x7F, R(n) carries the tag that L(n+1) would carry (~0x7F & 0xFC =
             * 0x80), so a frame (R(n), R(n+1)) after a word added and a word lost close together passes the tag check and
             * is confirmed by frame n+2.  The value check below would see it: no slips near n = 0x7F. */
            if (m13 && ((k - 0x70u) & 0xFFu) < 0x20u) op = 1000;
            if (m13) {
                f13(&s, k, 0, 0);
                if (op >= 15 && op < 25) f13(&s, k, 0, 0);               /* repeat */
                else if (op >= 25 && op < 30) { s.w[s.n - 2] = s.w[s.n - 1]; s.n--; }   /* L word lost */
                else if (op >= 30 && op < 35) sb_put(&s, s.w[s.n - 1]);  /* a word twice */
                else if (op >= 35 && op < 40) { sb_put(&s, 0); sb_put(&s, 0); }          /* a zero frame */
            } else {
                g2(&s, (uint16_t)k, 0);
                if (op >= 15 && op < 25) g2(&s, (uint16_t)k, 0);
                else if (op >= 25 && op < 35) { uint32_t p = s.n - 1 - rndn(&r, 8); memmove(s.w + p, s.w + p + 1, sizeof *s.w * (s.n - p - 1)); s.n--; }
                else if (op >= 35 && op < 45) { uint32_t p = s.n - rndn(&r, 8); sb_put(&s, 0); memmove(s.w + p + 1, s.w + p, sizeof *s.w * (s.n - p - 1)); s.w[p] = rnd32(&r); }
                else if (op >= 45 && op < 50) { uint32_t nb = 1 + rndn(&r, 60); while (nb--) sb_put(&s, rnd32(&r)); }
                else if (op >= 50 && op < 55) { uint32_t nb = 1 + rndn(&r, 30); while (nb--) sb_put(&s, 0); }
            }
        }
        col_t a, b;
        run(&a, &cf, s.w, s.n, 0, 0, 1);
        run(&b, &cf, s.w, s.n, 1 + rndn(&r, 64), rndn(&r, 2) ? 0 : 1 + rndn(&r, 9), rnd32(&r));
        uint32_t bad = chk_seq(&a, m13 ? dec13 : dec2);
        if (a.errs || b.errs) inv++;
        if (bad || !same(&a, &b) || a.errs || b.errs || a.n < (uint32_t)ng / 2) {
            if (fails++ < 5) printf("  fuzz %d (mode %d flags %x bad_max %u): bad %u same %d errs %u/%u n %u of %d\n", it, m13 ? 1 : 2, cf.flags, cf.bad_max, bad, same(&a, &b), a.errs, b.errs, a.n, ng);
        }
        pairs += a.n; unl += a.st.sync_losses; rst += a.st.restarts;
        col_free(&a); col_free(&b); sb_free(&s);
    }
    printf("  fuzz: %u streams, %u pairs, %u unlocks, %u restarts\n", iters, pairs, unl, rst);
    CHECK(fails == 0 && inv == 0, "fuzz: %u streams failed (%u with broken invariants)", fails, inv);
    /* lax / tag-only / garbage-heavy: only the invariants and the block invariance */
    fails = 0;
    for (int it = 0; it < 300; it++) {
        sb_t s = { 0 };
        uint32_t k = rnd32(&r);
        static const uint16_t fl[] = { DIGI_DFR_F_LAX, DIGI_DFR_F_TAG_ONLY, DIGI_DFR_F_LAX | DIGI_DFR_F_KEEP_SETTLING | DIGI_DFR_F_TX_DROP, DIGI_DFR_F_RJ24 | DIGI_DFR_F_NO_RESTART };
        digi_dfr_cfg_t cf = { fl[it & 3], (uint8_t)rndn(&r, 8), (uint8_t)rndn(&r, 5) };
        for (int seg = 0; seg < 6; seg++) {
            uint32_t ty = rndn(&r, 4), n = 20 + rndn(&r, 200);
            for (uint32_t u = 0; u < n; u++, k++) {
                if (ty == 0) g2(&s, (uint16_t)k, rndn(&r, 10) == 0 ? rndn(&r, 4) : 0);
                else if (ty == 1) f13(&s, k, (int)(seg & 1), rndn(&r, 20) == 0);
                else if (ty == 2) sb_put(&s, rnd32(&r));
                else { g2(&s, (uint16_t)k, 0); s.w[s.n - 1 - rndn(&r, 8)] ^= 1u << rndn(&r, 32); }
                if (rndn(&r, 50) == 0 && s.n) s.n--;
            }
        }
        col_t a, b;
        run(&a, &cf, s.w, s.n, 0, 0, 1);
        run(&b, &cf, s.w, s.n, 1 + rndn(&r, 40), rndn(&r, 2) ? 0 : 1 + rndn(&r, 5), rnd32(&r));
        if (!same(&a, &b) || a.errs || b.errs) { if (fails++ < 5) printf("  fuzz2 %d: same %d errs %u/%u\n", it, same(&a, &b), a.errs, b.errs); }
        col_free(&a); col_free(&b); sb_free(&s);
    }
    CHECK(fails == 0, "fuzz (lax, tag-only, RJ24, mixed formats): %u failed", fails);
}

/* ------------------------------------------------------------------ end to end */

static double tone_amp(const int16_t *x, uint32_t n, double f, uint32_t a)
{
    double sr = 0, si = 0; uint32_t m = 0;
    for (uint32_t i = a; i + 500 < n; i++, m++) { double p = 2 * M_PI * f * i / 8000.0; sr += x[i] * cos(p); si -= x[i] * sin(p); }
    return 2.0 * hypot(sr, si) / (m ? m : 1);
}
static int32_t sat32(double v) { v = floor(v + 0.5); return v > 2147483647.0 ? 2147483647 : v < -2147483648.0 ? (int32_t)(-2147483647 - 1) : (int32_t)v; }

/* scene -> wire stream: mode 2 (12 kS/s, int32) or mode 1 (48 kS/s, 24 bit + tags) */
static void scene_stream(const th_scene_t *sc, double k, int mode1, sb_t *s, uint16_t seq0)
{
    for (int z = 0; z < 3; z++) sb_put(s, 0);
    for (uint32_t i = 0; i < sc->n; i++) {
        uint32_t I = (uint32_t)sat32(sc->x[2 * i] * k), Q = (uint32_t)sat32(sc->x[2 * i + 1] * k);
        if (mode1) f13v(s, (uint8_t)(seq0 + i), 0, 0, (uint32_t)sat32(sc->x[2 * i] * k / 256.0), (uint32_t)sat32(sc->x[2 * i + 1] * k / 256.0));
        else g2v(s, (uint16_t)(seq0 + i), 0, I, Q);
    }
}

static int16_t *fe_out(const col_t *c, digi_in_t in, const digi_fe32_cfg_t *cfg, uint32_t *no, digi_fe_t *fe)
{
    digi_fe_init32(fe, in, cfg);
    int16_t *o = malloc(sizeof *o * (digi_fe_max_out(fe, c->n) + 64));
    uint32_t n = 0, blk = 600;
    for (uint32_t i = 0; i < c->n; i += blk) n += digi_fe_run32(fe, c->iq + 2u * i, c->n - i < blk ? c->n - i : blk, o + n);
    *no = n;
    return o;
}

static void t_e2e_tone(void)
{
    static const struct { int m1; double fs, f; digi_in_t in; const char *name; } cs[] = {
        { 0, 12000, 700, DIGI_IN_IQ32_12K, "mode 2 -> IQ32_12K" }, { 1, 48000, 1900, DIGI_IN_IQ32_48K, "mode 1 -> IQ32_48K" } };
    for (int k = 0; k < 2; k++) {
        th_scene_t sc; sb_t s = { 0 };
        th_scene_init(&sc, cs[k].fs, 2.0, 1, 0);
        th_scene_add_tone(&sc, cs[k].f, 0.25, 0, 2.0);
        scene_stream(&sc, FS32, cs[k].m1, &s, 0xFF00);
        col_t c; run(&c, 0, s.w + 5, s.n - 5, 97, 33, 4);                    /* a cut start, odd blocks, small max_frames */
        CHECK(c.errs == 0 && c.n + 3 >= sc.n && c.st.lost == 0 && c.st.locks == 1, "%s: %u of %u pairs", cs[k].name, c.n, sc.n);
        digi_fe32_cfg_t fc = { 0.0f, 0.0f, 0, DIGI_AGC_FIXED, 0 }; digi_fe_t fe; uint32_t no;
        int16_t *o = fe_out(&c, cs[k].in, &fc, &no, &fe);
        double want = 0.25 * 32768.0, got = tone_amp(o, no, cs[k].f, 2000), img = tone_amp(o, no, 3500.0, 2000);
        printf("  e2e %s: tone %.1f (want %.1f, %+.4f dB), elsewhere %.2f, %u audio samples\n", cs[k].name, got, want, 20 * log10(got / want), img, no);
        CHECK(fabs(20 * log10(got / want)) < 0.05 && img < 2.0 && fe.clipped == 0, "%s: tone level %.1f want %.1f", cs[k].name, got, want);
        /* I / Q swapped would put the tone on the other side (-f, outside the audio band) */
        for (uint32_t i = 0; i < c.n; i++) { int32_t t = c.iq[2 * i]; c.iq[2 * i] = c.iq[2 * i + 1]; c.iq[2 * i + 1] = t; }
        free(o); o = fe_out(&c, cs[k].in, &fc, &no, &fe);
        CHECK(tone_amp(o, no, cs[k].f, 2000) < 0.01 * want, "%s: swapped I / Q loses the tone (side band sense)", cs[k].name);
        free(o); col_free(&c); sb_free(&s); th_scene_free(&sc);
    }
}

static void t_e2e_ft8(void)
{
    uint8_t *arena = aligned_alloc(64, DIGI_FT8_ARENA_REC);
    int ok = 0;
    for (int t = 0; t < 4; t++) {
        digi_txmsg_t m; th_rng_t r; th_results_t res; th_scene_t sc; sb_t s = { 0 };
        digi_tx_ft8(&m, "CQ SP6ABC JO81");
        th_scene_init(&sc, 12000.0, 15.0, 1, 1.0); th_seed(&r, 900 + t);
        th_scene_add(&sc, &m, 800.0 + 211.0 * t, 0.5, -16.0);
        th_scene_noise(&sc, &r);
        scene_stream(&sc, FS32 * pow(10.0, -60.0 / 20.0), 0, &s, (uint16_t)(t * 20000));
        if (t & 1) {                                                         /* a slipped word and a few lost groups */
            memmove(s.w + 400001, s.w + 400002, sizeof *s.w * (s.n - 400002)); s.n--;
            memmove(s.w + 800000, s.w + 800040, sizeof *s.w * (s.n - 800040)); s.n -= 40;
        }
        col_t c; run(&c, 0, s.w, s.n, 4000, 0, 5);
        digi_pdec_t d; digi_fe_t fe; digi_pcfg_t pc = { .on_result = th_collect, .user = &res };
        res.n = 0;
        digi_ft8_init(&d, &pc, arena, DIGI_FT8_ARENA_REC);
        digi_fe32_cfg_t fc = { 0.0f, 0.0f, 0, DIGI_AGC_AUTO, 0 };
        digi_fe_init32(&fe, DIGI_IN_IQ32_12K, &fc);
        int16_t o[700];
        for (uint32_t i = 0; i < c.n; i += 600) {
            uint32_t no = digi_fe_run32(&fe, c.iq + 2u * i, c.n - i < 600 ? c.n - i : 600, o);
            digi_pdec_feed(&d, o, no);
            digi_pdec_step(&d, 8);
        }
        while (digi_pdec_step(&d, 1000) == DIGI_BUSY) { }
        int i = th_find(&res, "CQ SP6ABC JO81");
        printf("  e2e ft8 trial %d: pairs %u lost %u unlocks %u -> %s", t, c.n, c.st.lost, c.st.sync_losses, i >= 0 ? "decoded" : "not decoded");
        if (i >= 0) printf(" at %.1f Hz, SNR %.1f dB", res.r[i].freq_hz, res.r[i].snr_db);
        printf("\n");
        ok += i >= 0 && fabs(res.r[i].freq_hz - (800.0 + 211.0 * t)) < 5.0;
        CHECK(c.errs == 0 && (t & 1 ? c.st.sync_losses == 1 && c.st.lost == 5 + 1 : c.st.lost == 0), "ft8 trial %d stream: lost %u", t, c.st.lost);
        col_free(&c); sb_free(&s); th_scene_free(&sc);
    }
    CHECK(ok == 4, "FT8 at -16 dB through the deframer and the 32-bit front end: %d of 4", ok);
    free(arena);
}

int main(int argc, char **argv)
{
    int unit = argc < 2, e2e = argc < 2;
    for (int i = 1; i < argc; i++) { if (!strcmp(argv[i], "unit")) unit = 1; if (!strcmp(argv[i], "e2e")) e2e = 1; }
    printf("digi_dfr_t: %u bytes\n", (unsigned)sizeof(digi_dfr_t));
    if (unit) { t_replies(); t_lock2(); t_seq(); t_slip(); t_settling(); t_tx(); t_lax(); t_rj24(); t_mode13(); t_format(); t_blocks(); t_lost_audio(); t_garbage(); t_fuzz(); }
    if (e2e) { t_e2e_tone(); t_e2e_ft8(); }
    return th_summary("test_deframe");
}
