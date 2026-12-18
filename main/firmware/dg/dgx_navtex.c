/* open705 product firmware - NAVTEX / SITOR-B receiver (dgx.h). GPL-3.0-or-later, own implementation.
 *
 * Signal (ITU-R M.476 / M.625 collective B mode = SITOR-B, ITU-R M.540 NAVTEX): FSK 100 Bd, 170 Hz shift (dgx_fsk.c; mark = B = 1
 * the upper tone), synchronous 7-bit characters of the CCIR 476 constant-ratio code (4 B + 3 Y: 35 valid codes), sent LSB first.
 * FEC by time diversity: every character twice, in the DX position and 5 character slots (35 bits) later in the RX position, the
 * slots alternating DX / RX. Phasing: DX = phasing signal 1 (0x66, "RPT"), RX = phasing signal 2 (0x0F, alpha).
 * Receiver:
 *   bit clock   a decision a sample (2 kS/s, 20 a bit): a digital PLL on the zero crossings of the decision (they belong half
 *               way between two bit instants), bit = sign at the instant;
 *   alignment   for each of the 7 bit offsets the share of valid (4 of 7) and of inverted-valid (3 of 7: the tones the other way
 *               round) 7-bit windows (exponential, ~40 slots): the best offset is the character alignment, inversion if that is
 *               better; the DX / RX parity of the slots from how often a slot repeats the one 5 slots before;
 *   FEC         a character = its DX copy if valid, else its RX copy, else an error ('*' on the line).
 * NAVTEX layer (sub 0): ZCZC B1B2B3B4 opens a message (B1 transmitter, B2 subject, B3B4 number) - a header line "ZCZC SA42
 * <subject>"; its text follows line by line; NNNN closes it ("NNNN SA42 <chars> ch <errors> err"). The message list (32 entries,
 * console `digi msgs`) keeps every id; a repeat of an id received with under 4 % errors is not shown again (B3B4 = 00, the
 * important ones, always). Sub 1 (SITOR-B, any frequency): the text only. */
#include <stdint.h>
#include <string.h>
#include "dgx.h"

#define FS       DGX_FSK_FS
#define MODE_ID  0x41
#define C_ALPHA  0x0Fu
#define C_BETA   0x33u
#define C_FIGS   0x36u
#define C_LTRS   0x5Au
#define C_RPT    0x66u
#define C_C32    0x6Au

static const struct { uint8_t code; char l, f; } tab[] = {
    { 0x17, 'J', 0 },   { 0x1B, 'F', '!' }, { 0x1D, 'C', ':' }, { 0x1E, 'K', '(' }, { 0x27, 'W', '2' }, { 0x2B, 'Y', '6' },
    { 0x2D, 'P', '0' }, { 0x2E, 'Q', '1' }, { 0x35, 'G', '&' }, { 0x39, 'M', '.' }, { 0x3A, 'X', '/' }, { 0x3C, 'V', '=' },
    { 0x47, 'A', '-' }, { 0x4B, 'S', '\'' }, { 0x4D, 'I', '8' }, { 0x4E, 'U', '7' }, { 0x53, 'D', '$' }, { 0x55, 'R', '4' },
    { 0x56, 'E', '3' }, { 0x59, 'N', ',' }, { 0x5C, ' ', ' ' }, { 0x63, 'Z', '+' }, { 0x65, 'L', ')' }, { 0x69, 'H', '#' },
    { 0x6C, '\n', '\n' }, { 0x71, 'O', '9' }, { 0x72, 'B', '?' }, { 0x74, 'T', '5' }, { 0x78, '\r', '\r' },
};   /* + the controls alpha 0F, beta 33, FIGS 36, LTRS 5A, RPT 66, char32 6A (figures: J = bell, D = WRU as '$', H = pound as '#') */

static int weight7(uint32_t c) { c &= 0x7Fu; c = c - ((c >> 1) & 0x55u); c = (c & 0x33u) + ((c >> 2) & 0x33u); return (int)((c + (c >> 4)) & 0x0Fu); }
static int valid(uint32_t c) { return weight7(c) == 4; }

static const struct { char b2; const char *s; } subj[] = {
    { 'A', "navigational warning" }, { 'B', "meteorological warning" }, { 'C', "ice report" }, { 'D', "search and rescue / piracy" },
    { 'E', "weather forecast" }, { 'F', "pilot service" }, { 'G', "AIS" }, { 'H', "LORAN" }, { 'J', "SATNAV" },
    { 'K', "other navaid" }, { 'L', "navigational warning (2)" }, { 'T', "test" }, { 'V', "special service" }, { 'W', "special service" },
    { 'X', "special service" }, { 'Y', "special service" }, { 'Z', "no message on hand" },
};
const char *dgx_navtex_subject(char b2)
{
    uint32_t i;
    for (i = 0; i < sizeof subj / sizeof subj[0]; i++) if (subj[i].b2 == b2) return subj[i].s;
    return "?";
}

static void line(dgx_navtex_t *d, const char *t)
{
    dgx_text_flush(&d->tx, d->on_result, d->user, MODE_ID);
    dgx_emit(d->on_result, d->user, MODE_ID, t, d->f.fc, d->f.snr_db, 0, 0);
}
static void out_char(dgx_navtex_t *d, char c)
{
    if (d->skip) return;
    d->tx.freq = d->f.fc; d->tx.snr = d->f.snr_db;
    dgx_text_put(&d->tx, c, d->on_result, d->user, MODE_ID);
}
static dgx_nav_msg_t *find(dgx_navtex_t *d, const char *id)
{
    uint32_t i;
    for (i = 0; i < d->nlist && i < DGX_NAV_MSGS; i++) if (!memcmp(d->list[i].id, id, 4)) return &d->list[i];
    return 0;
}
static int msg_id(const dgx_navtex_t *d, char id[5])   /* B1B2B3B4 of the header: 1 = four characters */
{
    uint32_t i, k = 0;
    for (i = 0; i < d->hdr_n && k < 4u; i++) if (d->hdr[i] != ' ') id[k++] = d->hdr[i];
    id[k] = 0;
    return k == 4u;
}
static void hdr_done(dgx_navtex_t *d)            /* "ZCZC" + " B1B2B3B4" received */
{
    char t[44], id[5];
    dgx_nav_msg_t *m;
    if (!msg_id(d, id)) { d->in_msg = 0; return; }
    d->m_chars = d->m_errs = 0;
    m = find(d, id);
    d->skip = m && m->good && !(id[2] == '0' && id[3] == '0');
    if (m) { m->seen++; d->repeats++; }
    else {                                       /* a new entry (the oldest goes) */
        if (d->nlist >= DGX_NAV_MSGS) memmove(&d->list[0], &d->list[1], (DGX_NAV_MSGS - 1u) * sizeof d->list[0]);
        m = &d->list[d->nlist < DGX_NAV_MSGS ? d->nlist++ : DGX_NAV_MSGS - 1u];
        memset(m, 0, sizeof *m); memcpy(m->id, id, 5); m->seen = 1;
    }
    m->t = d->t;
    d->msgs++;
    dgx_fmt(t, sizeof t, "ZCZC %s %s%s", id, dgx_navtex_subject(id[1]), d->skip ? " (repeat)" : "");
    line(d, t);
}
static void msg_end(dgx_navtex_t *d)
{
    char t[44], id[5];
    dgx_nav_msg_t *m = msg_id(d, id) ? find(d, id) : 0;
    if (!d->skip) {
        if (m) { m->chars = d->m_chars; m->errs = d->m_errs; m->good = (uint32_t)d->m_errs * 25u < (uint32_t)d->m_chars; }
        dgx_fmt(t, sizeof t, "NNNN %s %u ch %u err", id, (unsigned)d->m_chars, (unsigned)d->m_errs);
        line(d, t);
    } else dgx_text_flush(&d->tx, d->on_result, d->user, MODE_ID);
    d->in_msg = 0; d->skip = 0;
}

/* one decoded character (0 = an error) */
static void put_char(dgx_navtex_t *d, uint32_t code, int ok)
{
    char c = '*';
    uint32_t i;
    if (ok) {
        if (code == C_ALPHA || code == C_BETA || code == C_RPT || code == C_C32) return;
        if (code == C_FIGS) { d->figs = 1; return; }
        if (code == C_LTRS) { d->figs = 0; return; }
        c = 0;
        for (i = 0; i < sizeof tab / sizeof tab[0]; i++) if (tab[i].code == code) { c = d->figs ? tab[i].f : tab[i].l; break; }
        if (!c) return;
    }
    d->chars++; d->errs += !ok;
    if (d->sitor) { out_char(d, c); return; }
    /* the NAVTEX framing on the character stream */
    memmove(d->last4, d->last4 + 1, 3); d->last4[3] = c;
    if (d->in_msg == 1) {                            /* the header after ZCZC: up to the end of the line */
        if (c == '\r' || c == '\n') { if (d->hdr_n) { d->in_msg = 2; hdr_done(d); } return; }
        if (d->hdr_n < sizeof d->hdr) d->hdr[d->hdr_n++] = c;
        if (d->hdr_n >= 5u && d->hdr[0] == ' ') { d->in_msg = 2; hdr_done(d); }
        return;
    }
    if (!memcmp(d->last4, "ZCZC", 4)) {
        if (d->in_msg == 2) msg_end(d);                  /* (a message without NNNN) */
        d->tx.n = d->tx.n >= 3u ? d->tx.n - 3u : 0u;     /* "ZCZ" already on the line */
        dgx_text_flush(&d->tx, d->on_result, d->user, MODE_ID);
        d->in_msg = 1; d->hdr_n = 0;
        return;
    }
    if (d->in_msg == 2) {
        d->m_chars++; d->m_errs += !ok;
        if (!memcmp(d->last4, "NNNN", 4)) {
            d->tx.n = d->tx.n >= 3u ? d->tx.n - 3u : 0u;
            msg_end(d);
            return;
        }
    }
    out_char(d, c);
}

static void slot_in(dgx_navtex_t *d, uint32_t code)
{
    uint32_t s = d->ns, p;
    d->slot[s % 16u] = (uint8_t)code;
    d->ns++;
    if (s < 5u) return;
    p = s & 1u;                                       /* slot s repeats slot s - 5: s is an RX slot */
    if (code == C_RPT) d->par[p ^ 1u] += 0.05f * (1.0f - d->par[p ^ 1u]);   /* (phasing signal 1 is a DX slot: the parity before the text) */
    else d->par[p] += 0.05f * ((d->slot[(s - 5u) % 16u] == code && valid(code) ? 1.0f : 0.0f) - d->par[p]);
    if (d->par[p] > d->par[p ^ 1u] && d->par[p] > 0.2f) {
        uint32_t dx = d->slot[(s - 5u) % 16u];
        if (valid(dx)) put_char(d, dx, 1);
        else if (valid(code)) put_char(d, code, 1);
        else put_char(d, 0, 0);
    }
}

static void bit_in(dgx_navtex_t *d, int b)
{
    uint32_t a, w, best = 0, i;
    float bv = 0.0f;
    d->sh = (d->sh >> 1) | ((uint32_t)b << 31);      /* LSB first: the oldest bit of a code is its bit 0 */
    d->nbits++;
    if (d->nbits < 7u) return;
    w = d->sh >> 25;                                  /* the last 7 bits */
    a = d->nbits % 7u;
    d->vs[a] += 0.025f * ((weight7(w) == 4 ? 1.0f : 0.0f) - d->vs[a]);
    d->vi[a] += 0.025f * ((weight7(w) == 3 ? 1.0f : 0.0f) - d->vi[a]);
    for (i = 0; i < 7u; i++) {
        float v = d->vs[i] > d->vi[i] ? d->vs[i] : d->vi[i];
        if (v > bv) { bv = v; best = i; }
    }
    if (!d->synced) {
        if (bv > 0.6f && d->nbits > 7u * 20u) { d->synced = 1; d->align = best; d->inv = d->vi[best] > d->vs[best]; d->ns = 0; d->par[0] = d->par[1] = 0.0f; }
        else return;
    } else if (bv < 0.35f) {                          /* lost */
        d->synced = 0;
        dgx_text_flush(&d->tx, d->on_result, d->user, MODE_ID);
        return;
    } else if (best != d->align && bv > (d->vs[d->align] > d->vi[d->align] ? d->vs[d->align] : d->vi[d->align]) + 0.25f) {
        d->align = best; d->inv = d->vi[best] > d->vs[best]; d->ns = 0;   /* a better alignment (a bit slip) */
    }
    if (a == d->align) slot_in(d, d->inv ? (~w & 0x7Fu) : w);
}

static void on_v(void *ctx, float v)
{
    dgx_navtex_t *d = ctx;
    float L = FS / 100.0f;
    if (v == 0.0f) { d->pv = 0.0f; return; }
    d->ph += 1.0f;
    if ((v > 0.0f) != (d->pv > 0.0f) && d->pv != 0.0f) {   /* a crossing belongs half way between two bit instants */
        float e = d->ph - 0.5f * L;
        if (e > 0.25f * L) e = 0.25f * L;
        if (e < -0.25f * L) e = -0.25f * L;
        d->ph -= 0.15f * e;
    }
    d->pv = v;
    if (d->ph >= L) { d->ph -= L; bit_in(d, v > 0.0f); }
}
static void on_lock(void *ctx) { dgx_navtex_t *d = ctx; d->synced = 0; d->nbits = 0; memset(d->vs, 0, sizeof d->vs); memset(d->vi, 0, sizeof d->vi); }
static void on_unlock(void *ctx)
{
    dgx_navtex_t *d = ctx;
    if (d->in_msg == 2) msg_end(d);
    d->in_msg = 0; d->synced = 0;
    dgx_text_flush(&d->tx, d->on_result, d->user, MODE_ID);
}

int dgx_navtex_init(dgx_navtex_t *d, int sub, digi_result_fn fn, void *user)
{
    if (sub & ~0x09) return DIGI_ERR_ARG;
    memset(d, 0, sizeof *d);
    dgx_fsk_init(&d->f, 100.0f, 170.0f, (sub & DGX_RTTY_REV) != 0);
    d->f.on_v = on_v; d->f.on_lock = on_lock; d->f.on_unlock = on_unlock; d->f.ctx = d;
    d->sitor = (sub & 1) != 0;
    d->on_result = fn; d->user = user;
    d->tx.aux = 10000;
    return 0;
}

void dgx_navtex_feed(dgx_navtex_t *d, const int16_t *x, uint32_t n)
{
    dgx_fsk_feed(&d->f, x, n);
    d->t += n;
    dgx_text_tick(&d->tx, n, 24000u, d->on_result, d->user, MODE_ID);   /* (3 s) */
}

int dgx_navtex_list(const dgx_navtex_t *d, char *o, int cap)
{
    int n = 0;
    uint32_t i;
    if (cap <= 0) return 0;
    o[0] = 0;
    for (i = d->nlist; i-- > 0 && n < cap - 1;) {
        const dgx_nav_msg_t *m = &d->list[i];
        n += dgx_fmt(o + n, cap - n, "%s%s %s: %u ch %u err, seen %u, %u s ago", n ? "\n" : "", m->id, dgx_navtex_subject(m->id[1]),
                     (unsigned)m->chars, (unsigned)m->errs, (unsigned)m->seen, (unsigned)((d->t - m->t) / 8000u));
    }
    return n;
}
