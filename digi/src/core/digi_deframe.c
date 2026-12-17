/* SPDX-License-Identifier: MIT
 * digi_deframe.c - receiver for the IF-DSP's IQ stream (ifdsp/CONTRACT.md section 6, format version 1): finds the
 * format and the phase of the 32-bit words, follows the sequence numbers / frame counters and delivers int32 pairs
 * I, Q for digi_fe_run32().  Written new for open705 (the contract's rx12() / tools/iqcheck.py were the model).
 *
 * The words of a call are read as one stream: the words held from the call before (at most DIGI_DFR_HOLD - 1),
 * then w[].  A decision is taken only when every word it looks at is there; otherwise the rest is held.  Nothing
 * that a decision changes is written before the call knows it will take the unit (a stop in front of a pair leaves
 * the state as it was), so the result does not depend on how the stream is cut into calls.
 */
#include <string.h>
#include "digi_deframe.h"

#define EV_TIME  (DIGI_DFR_EV_RESTART | DIGI_DFR_EV_FORMAT)
#define GAP2_MAX (8u * 0x7FFFu)       /* words: a mode 2 search longer than this cannot be counted from the sequence */
#define GAP1_MAX (2u * 255u)          /* words: the same for the 8-bit counter of modes 1 / 3 */

/* ------------------------------------------------------------------ replies of the command link */

int digi_dfr_parse_cap(uint32_t w, digi_dfr_cap_t *c)
{
    digi_dfr_cap_t r = { 0, 0, 0, 0 };
    int ok = (w >> 16) == 0xFE4Fu;
    if (ok) {
        r.version = (uint8_t)(w >> 8); r.caps = (uint8_t)w;
        r.iq = (uint8_t)((w >> 2) & 1u); r.known_version = r.version == 1;
    }
    if (c) *c = r;
    return ok;
}

int digi_dfr_parse_query(uint32_t w, digi_dfr_query_t *q)
{
    static const uint32_t FS[4] = { 0, 48000, 12000, 48000 };
    digi_dfr_query_t r = { 0, 0, 0, 0, 0 };
    uint32_t m = (w >> 8) & 0xFu, s = (w >> 4) & 0xFu;
    int ok = (w >> 16) == 0xFE49u && m <= 3 && s <= 2;
    if (ok) { r.version = (uint8_t)((w >> 12) & 0xFu); r.mode = (uint8_t)m; r.stream = (uint8_t)s; r.modes = (uint8_t)(w & 0xFu); r.fs = FS[m]; }
    if (q) *q = r;
    return ok;
}

/* ------------------------------------------------------------------ word access */

typedef struct {
    const uint32_t *h, *w;
    uint32_t nh, total, sh;            /* sh = 8: DIGI_DFR_F_RJ24 */
} src_t;

static inline uint32_t W(const src_t *s, uint32_t i) { return (i < s->nh ? s->h[i] : s->w[i - s->nh]) << s->sh; }

/* mode 2 */
static inline int g_marks(const src_t *s, uint32_t p) { return (W(s, p) >> 24) == 0xA5u && (W(s, p + 1) >> 24) == 0x5Au; }
static inline uint16_t g_seq(const src_t *s, uint32_t p) { return (uint16_t)(W(s, p) >> 8); }
/* every defined field: HDR bits 7..0 = 0; INFO version 1, mode 2, flag bits 15..10 = 0, bits 7..0 = 0; words 4..7 = 0 */
static int g_fields(const src_t *s, uint32_t p)
{
    if ((W(s, p) & 0xFFu) || (W(s, p + 1) & 0x00FFFCFFu) != 0x00120000u) return 0;
    for (uint32_t k = 4; k < 8; k++) if (W(s, p + k)) return 0;
    return 1;
}
static int g_ok(const src_t *s, uint32_t p, int lax) { return g_marks(s, p) && (lax || g_fields(s, p)); }

/* modes 1 / 3: frame (a, b) = (Q | n, I | ~n(7..2) | TX | kind) */
static inline int f_tag(uint32_t a, uint32_t b) { return ((b ^ ~a) & 0xFCu) == 0; }

/* ------------------------------------------------------------------ search */

static int lock2(const src_t *s, uint32_t p, int lax)
{
    uint16_t q = g_seq(s, p);
    return g_ok(s, p, lax) && g_ok(s, p + 8, lax) && g_ok(s, p + 16, lax) &&
           g_seq(s, p + 8) == (uint16_t)(q + 1u) && g_seq(s, p + 16) == (uint16_t)(q + 2u);
}

/* 8 frames with a valid tag, one kind, the counter counting up: 0 or the format 1 / 3 */
static int lock13(const src_t *s, uint32_t p)
{
    uint32_t a0 = W(s, p), k0 = W(s, p + 1) & 1u;
    for (uint32_t k = 0; k < 8; k++) {
        uint32_t a = W(s, p + 2 * k), b = W(s, p + 2 * k + 1);
        if (!f_tag(a, b) || (b & 1u) != k0 || ((a - a0 - k) & 0xFFu)) return 0;
    }
    return k0 ? 3 : 1;
}

/* ------------------------------------------------------------------ one unit (group / frame) while locked */

enum { A_MORE, A_UNLOCK, A_BAD, A_REPEAT, A_IGNORE, A_SKIP, A_DROP, A_DELIVER };

typedef struct {
    uint8_t  act, fmt, tx, settling, restart, hdr_err;
    uint16_t seq;
    uint32_t words, lost;
    int32_t  i, q;
} unit_t;

static int accepted(const digi_dfr_t *d, uint32_t fmt) { return !d->cfg.modes || ((d->cfg.modes >> (fmt - 1u)) & 1u); }

/* the start of the sequence arithmetic shared by both formats: 1 = the step can be counted from `last` */
static int countable(const digi_dfr_t *d, uint32_t fmt, unit_t *u)
{
    uint32_t lim = fmt == 2 ? GAP2_MAX : GAP1_MAX;
    if (d->have_last && d->last_kind == fmt && !(d->relock && ((d->cfg.flags & DIGI_DFR_F_RELOCK_FRESH) || d->since >= lim))) return 1;
    u->restart = d->mode != 0;         /* the very first pairs have no time before them to lose */
    return 0;
}

/* what happens to a good pair: skipped (SETTLING), dropped (TX), delivered (TX: zeroed unless TX_PASS) */
static void finish(const digi_dfr_t *d, unit_t *u, int32_t i, int32_t q)
{
    if (u->settling && !(d->cfg.flags & DIGI_DFR_F_KEEP_SETTLING)) { u->act = A_SKIP; return; }
    if (u->tx && (d->cfg.flags & DIGI_DFR_F_TX_DROP)) { u->act = A_DROP; u->lost++; return; }
    u->act = A_DELIVER;
    if (u->tx && !(d->cfg.flags & DIGI_DFR_F_TX_PASS)) i = q = 0;
    u->i = i; u->q = q;
}

static void eval2(const digi_dfr_t *d, const src_t *s, uint32_t p, unit_t *u)
{
    if (s->total - p < 8) { u->act = A_MORE; return; }
    if (!g_marks(s, p)) { u->act = A_UNLOCK; return; }
    if (!(d->cfg.flags & DIGI_DFR_F_LAX) && !g_fields(s, p)) { u->act = A_UNLOCK; u->hdr_err = 1; return; }
    uint32_t info = W(s, p + 1);
    u->fmt = 2; u->words = 8; u->seq = g_seq(s, p);
    u->tx = (uint8_t)((info >> 8) & 1u); u->settling = (uint8_t)((info >> 9) & 1u);
    if (!accepted(d, 2)) { u->act = A_IGNORE; return; }
    if (countable(d, 2, u)) {
        uint16_t dq = (uint16_t)(u->seq - d->last);
        if (!(d->cfg.flags & DIGI_DFR_F_NO_RESTART) && u->settling && u->seq < 20 && dq != 1) u->restart = 1;
        else if (dq == 0 || dq >= 0x8000u) {
            if (!d->relock) { u->act = A_REPEAT; return; }
            u->restart = 1;                /* the first group after a search lies behind the last: cannot be counted */
        } else u->lost = dq - 1u;
    }
    finish(d, u, (int32_t)W(s, p + 3), (int32_t)W(s, p + 2));
}

static void eval13(const digi_dfr_t *d, const src_t *s, uint32_t p, unit_t *u)
{
    uint32_t kind = d->locked == 3, avail = s->total - p;
    if (avail < 2) { u->act = A_MORE; return; }
    uint32_t a = W(s, p), b = W(s, p + 1), n = a & 0xFFu;
    u->words = 2;
    if (!f_tag(a, b) || (b & 1u) != kind) { u->act = A_BAD; return; }
    if (!(d->cfg.flags & DIGI_DFR_F_TAG_ONLY) &&
        !(d->have_last && d->last_kind == d->locked && !d->relock && n == ((d->last + 1u) & 0xFFu))) {
        if (avail < 4) { u->act = A_MORE; return; }        /* a step is believed when the next frame confirms it */
        uint32_t a2 = W(s, p + 2), b2 = W(s, p + 3);
        if (!f_tag(a2, b2) || (b2 & 1u) != kind || ((a2 - a - 1u) & 0xFFu)) { u->act = A_BAD; return; }
    }
    u->fmt = d->locked; u->seq = (uint16_t)n; u->tx = (uint8_t)((b >> 1) & 1u);
    if (!accepted(d, u->fmt)) { u->act = A_IGNORE; return; }
    if (countable(d, u->fmt, u)) {
        uint32_t dn = (n - d->last) & 0xFFu;
        if (dn == 0) {
            if (!d->relock) { u->act = A_REPEAT; return; }
            u->restart = 1;
        } else u->lost = dn - 1u;
    }
    finish(d, u, (int32_t)(b & ~0xFFu), (int32_t)(a & ~0xFFu));
}

/* ------------------------------------------------------------------ the call */

void digi_dfr_init(digi_dfr_t *d, const digi_dfr_cfg_t *cfg)
{
    memset(d, 0, sizeof *d);
    if (cfg) d->cfg = *cfg;
}

void digi_dfr_reset(digi_dfr_t *d)
{
    d->nhold = 0; d->locked = 0; d->have_last = 0; d->bad = 0; d->relock = 0; d->since = 0;
}

static void unlock(digi_dfr_t *d, digi_dfr_out_t *r)
{
    d->locked = 0; d->bad = 0; d->stats.sync_losses++; r->events |= DIGI_DFR_EV_UNLOCK;
}

static void since_add(digi_dfr_t *d, uint32_t n) { d->since = d->since > 0xFFFFFFFFu - n ? 0xFFFFFFFFu : d->since + n; }

uint32_t digi_dfr_feed(digi_dfr_t *d, const uint32_t *w, uint32_t nwords, int32_t *iq, uint32_t max_frames, digi_dfr_out_t *o)
{
    digi_dfr_out_t r;
    src_t s;
    uint32_t pos = 0, nf = 0, bad_max = d->cfg.bad_max ? d->cfg.bad_max : 4u, taken;
    int lax = (d->cfg.flags & DIGI_DFR_F_LAX) != 0, rj = (d->cfg.flags & DIGI_DFR_F_RJ24) != 0, stop = 0;

    memset(&r, 0, sizeof r);
    if (!w) nwords = 0;
    s.h = d->hold; s.nh = d->nhold; s.w = w; s.total = d->nhold + nwords; s.sh = rj ? 8u : 0u;

    for (;;) {
        if (!d->locked) {
            if (s.total - pos < 24) break;                   /* a lock looks at 24 words */
            int f = lock2(&s, pos, lax) ? 2 : rj ? 0 : lock13(&s, pos);
            if (f) {
                d->locked = (uint8_t)f; d->relock = 1; d->bad = 0;
                d->stats.locks++; r.events |= DIGI_DFR_EV_LOCK;
            } else { pos++; d->stats.skipped_words++; since_add(d, 1); }
            continue;
        }
        unit_t u;
        memset(&u, 0, sizeof u);
        if (d->locked == 2) eval2(d, &s, pos, &u); else eval13(d, &s, pos, &u);
        if (u.act == A_MORE) break;
        if (u.act == A_UNLOCK) {                             /* not consumed: the search starts on this word */
            if (u.hdr_err) d->stats.hdr_errors++;
            unlock(d, &r);
            continue;
        }
        if (u.act == A_BAD) {
            d->stats.tag_errors++; since_add(d, 2); pos += 2;
            if (++d->bad >= bad_max) unlock(d, &r);
            continue;
        }

        /* a good unit: is there room for it in this call? */
        int deliver = u.act == A_DELIVER;
        uint32_t ev = u.restart ? DIGI_DFR_EV_RESTART : 0u;
        if (deliver && d->mode && u.fmt != d->mode) ev |= DIGI_DFR_EV_FORMAT;
        if (u.lost || deliver) {
            if (r.mode && r.mode != u.fmt) stop = 1;
            else if (nf && (u.lost || (deliver && ((ev | d->pend_ev) & EV_TIME)))) stop = 1;
            else if (deliver && nf >= max_frames) stop = 1;
            if (stop) break;
        }

        /* take it */
        pos += u.words; d->since = 0; d->relock = 0; d->bad = 0;
        if (u.act != A_REPEAT) { d->last = u.seq; d->have_last = 1; d->last_kind = u.fmt; }
        if (u.restart) d->stats.restarts++;
        d->pend_ev |= (uint8_t)ev;
        if (u.lost) { r.lost += u.lost; d->stats.lost += u.lost; r.mode = u.fmt; }
        switch (u.act) {
        case A_REPEAT: d->stats.repeats++; break;
        case A_IGNORE: d->stats.ignored++; break;
        case A_SKIP:   d->stats.settling++; if (u.tx) d->stats.tx_frames++; break;
        case A_DROP:   d->stats.tx_frames++; r.events |= DIGI_DFR_EV_TX; break;
        default:
            if (u.settling) d->stats.settling++;
            if (u.tx) { d->stats.tx_frames++; r.events |= DIGI_DFR_EV_TX; }
            if (ev & DIGI_DFR_EV_FORMAT) d->stats.format_changes++;
            r.events |= d->pend_ev; d->pend_ev = 0;
            d->mode = u.fmt; r.mode = u.fmt; r.seq = u.seq;
            iq[2 * nf] = u.i; iq[2 * nf + 1] = u.q; nf++;
            d->stats.frames++;
            break;
        }
    }

    /* the words left: held (end of the block) or given back (a stop) */
    if (stop) {
        if (pos < s.nh) { memmove(d->hold, d->hold + pos, (s.nh - pos) * sizeof d->hold[0]); d->nhold = (uint8_t)(s.nh - pos); taken = 0; }
        else { d->nhold = 0; taken = pos - s.nh; }
    } else {
        uint32_t rest = s.total - pos;                       /* < 24 = DIGI_DFR_HOLD */
        if (pos < s.nh) {
            memmove(d->hold, d->hold + pos, (s.nh - pos) * sizeof d->hold[0]);
            if (nwords) memcpy(d->hold + (s.nh - pos), w, nwords * sizeof w[0]);
        } else if (rest) memcpy(d->hold, w + (pos - s.nh), rest * sizeof w[0]);
        d->nhold = (uint8_t)rest; taken = nwords;
    }

    if (r.lost) r.events |= DIGI_DFR_EV_LOST;
    r.nframes = nf;
    r.fs = r.mode == 2 ? 12000u : r.mode ? 48000u : 0u;
    if (o) *o = r;
    return taken;
}

uint32_t digi_dfr_lost_audio(digi_dfr_t *d, const digi_dfr_out_t *o)
{
    if (o->events & DIGI_DFR_EV_FORMAT) d->rem = 0;
    if (!o->lost || !o->mode) return 0;
    uint32_t k = o->mode == 2 ? 4u : 1u;                     /* sixths of an 8 kS/s sample per pair */
    uint32_t t = d->rem + (o->lost % 6u) * k;                /* lost * k / 6 without 32-bit overflow */
    d->rem = (uint16_t)(t % 6u);
    return (o->lost / 6u) * k + t / 6u;
}
