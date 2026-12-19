/* open705 product firmware - the CW decodes as one row per signal (dg.h dg_cwrow; owner 2026-12-19: CW Skimmer style).
 *
 * Fed with every CW line (dg.c put_line, either engine): the line joins the row whose audio frequency is within ROW_HZ of
 * its own (the row follows the signal's drift) or opens a row; with all DG_CWROWS taken, the least recently heard one goes.
 * A row keeps the newest DG_CWTEXT - 1 characters (older ones scroll out; the console `digi rows` prints them). Rows not
 * heard for dg_cw_drop_ms are left out (and freed) by dg_cw_rows; the view dims rows silent for dg_cw_dim_ms.
 * Main loop only (put_line runs in dg_poll, the readers in the UI / console passes). */
#include <stdint.h>
#include <string.h>
#ifdef CWNN_HOST                                /* (the host benchmark, tools/cwnn/bench/cw_nn.c: its clock, no UTC) */
#include "dg.h"
uint32_t api_time_ms(void);
#else
#include "dg_priv.h"
#include "api.h"
#endif

#define ROW_HZ 60
uint32_t dg_cw_dim_ms = 30000u, dg_cw_drop_ms = 120000u;
uint8_t  dg_cw_nst = 2;                         /* the neural reader's stations (dg.c lib_init) */
static struct dg_cwrow cwr_rows[DG_CWROWS];
static uint8_t cwr_used[DG_CWROWS];
static uint32_t next_id = 1;

/* ---- spots (dg.h dg_cwspot) */
#define SPOT_WORDS  8u                          /* the call twice within this many words after the keyword */
#define SPOT_HZ     300u
#define DEDUP_N     48u
uint32_t dg_cw_spot_ms = 600000u, dg_cw_spots_made, dg_cw_spots_dup;
char dg_cw_mycall[12];
static struct { char cur[12]; uint8_t ncur; char w[SPOT_WORDS][12]; uint8_t nw; int8_t kw_left; char kw[8]; } rsp[DG_CWROWS];
static struct dg_cwspot spots[DG_CWSPOTS];
static uint32_t spot_seq;
static struct { char call[12]; uint32_t rf, ms; } dedup[DEDUP_N];
static uint32_t dedup_n;

static int isL(char c) { return c >= 'A' && c <= 'Z'; }
static int isD(char c) { return c >= '0' && c <= '9'; }
static int s_eq(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }
static int call_rest(const char *p)             /* (cwnn.c is_call, EMM words.py CALL) digit, 1-4 letters, optional /suffix */
{
    int n = 0;
    if (!isD(*p)) return 0;
    p++;
    while (isL(*p) && n < 5) { p++; n++; }
    if (n < 1 || n > 4) return 0;
    if (!*p) return 1;
    if (*p != '/') return 0;
    p++; n = 0;
    while ((isL(*p) || isD(*p)) && n < 4) { p++; n++; }
    return n >= 1 && n <= 3 && !*p;
}
static int is_call(const char *w)
{
    int n = 0;
    while (w[n]) n++;
    if (n < 4 || n > 10) return 0;
    if (w[0] >= 'A' && w[0] <= 'R' && w[1] >= 'A' && w[1] <= 'R' && isD(w[2]) && isD(w[3]) && (n == 4 || n == 6)) return 0;   /* (a locator) */
    return (isL(w[0]) && call_rest(w + 1)) || (isL(w[0]) && isL(w[1]) && call_rest(w + 2)) || (isL(w[0]) && isD(w[1]) && call_rest(w + 2)) ||
           (isD(w[0]) && isL(w[1]) && call_rest(w + 2));
}
static int is_kw(const char *w)
{
    static const char *const kw[] = { "CQ", "TEST", "FD", "SS", "NA", "UP", "NCDXF", "BEACON" };
    uint32_t k;
    for (k = 0; k < sizeof kw / sizeof kw[0]; k++) if (s_eq(w, kw[k])) return (int)k + 1;
    return 0;
}

static void spot_make(const struct dg_cwrow *r, const char *call, const char *kw)
{
    uint32_t now = api_time_ms(), k, i;
    struct dg_cwspot *s;
    if (!r->rf_hz || (dg_cw_mycall[0] && s_eq(call, dg_cw_mycall))) return;
    for (k = 0; k < dedup_n && k < DEDUP_N; k++)
        if (s_eq(dedup[k].call, call) && now - dedup[k].ms < dg_cw_spot_ms &&
            (dedup[k].rf > r->rf_hz ? dedup[k].rf - r->rf_hz : r->rf_hz - dedup[k].rf) <= SPOT_HZ) { dg_cw_spots_dup++; return; }
    k = dedup_n++ % DEDUP_N;
    for (i = 0; call[i] && i < 11u; i++) dedup[k].call[i] = call[i];
    dedup[k].call[i] = 0; dedup[k].rf = r->rf_hz; dedup[k].ms = now;
    s = &spots[spot_seq % DG_CWSPOTS];
    memset(s, 0, sizeof *s);
    s->seq = ++spot_seq; s->rf_hz = r->rf_hz; s->hz = r->hz; s->snr = r->snr; s->wpm = r->wpm;
    for (i = 0; call[i] && i < 11u; i++) s->call[i] = call[i];
    for (i = 0; kw[i] && i < 7u; i++) s->kw[i] = kw[i];
#ifndef CWNN_HOST
    { struct o705_utc u; if (api_utc_get(&u)) s->utc_s = u.unix_s; }
#endif
    dg_cw_spots_made++;
}

static void spot_word(int k, const struct dg_cwrow *r, const char *w)
{
    uint32_t i, n = 0;
    if (is_kw(w)) {                             /* a keyword (again): the window starts here */
        for (i = 0; w[i] && i < 7u; i++) rsp[k].kw[i] = w[i];
        rsp[k].kw[i] = 0; rsp[k].kw_left = SPOT_WORDS; rsp[k].nw = 0;
        return;
    }
    if (rsp[k].kw_left <= 0) return;
    rsp[k].kw_left--;
    if (!is_call(w)) return;
    for (i = 0; i < rsp[k].nw; i++) n += s_eq(rsp[k].w[i], w);
    if (rsp[k].nw < SPOT_WORDS) { for (i = 0; w[i] && i < 11u; i++) rsp[k].w[rsp[k].nw][i] = w[i]; rsp[k].w[rsp[k].nw][i] = 0; rsp[k].nw++; }
    if (n + 1u >= 2u) { spot_make(r, w, rsp[k].kw); rsp[k].kw_left = 0; }
}

static void spot_text(int k, const struct dg_cwrow *r, const char *t, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++) {
        char c = t[i];
        if (c == ' ') {
            if (rsp[k].ncur) { rsp[k].cur[rsp[k].ncur] = 0; spot_word(k, r, rsp[k].cur); rsp[k].ncur = 0; }
        } else if (rsp[k].ncur < 11u) rsp[k].cur[rsp[k].ncur++] = c;
    }
}

int dg_cw_spots(struct dg_cwspot *out, int max, uint32_t since_seq)
{
    uint32_t first = spot_seq > DG_CWSPOTS ? spot_seq - DG_CWSPOTS + 1u : 1u, s;
    int n = 0;
    if (since_seq + 1u > first) first = since_seq + 1u;
    for (s = first; s <= spot_seq && n < max; s++) out[n++] = spots[(s - 1u) % DG_CWSPOTS];
    return n;
}

void dg_cw_rows_put(const struct dg_line *l, int wpm)
{
    uint32_t now = api_time_ms(), n = 0, i;
    int best = -1, bd = 0, k;
    struct dg_cwrow *r;
    for (k = 0; k < (int)DG_CWROWS; k++) {
        int d = (int)cwr_rows[k].hz - (int)l->audio_hz;
        if (d < 0) d = -d;
        if (cwr_used[k] && d < ROW_HZ && (best < 0 || d < bd)) { best = k; bd = d; }
    }
    if (best < 0) {                             /* a new row: a free one, else the least recently heard */
        for (k = 0; k < (int)DG_CWROWS; k++) if (!cwr_used[k]) { best = k; break; }
        if (best < 0) { best = 0; for (k = 1; k < (int)DG_CWROWS; k++) if (now - cwr_rows[k].last_ms > now - cwr_rows[best].last_ms) best = k; }
        memset(&cwr_rows[best], 0, sizeof cwr_rows[best]);
        cwr_rows[best].id = next_id++; cwr_rows[best].first_ms = now; cwr_used[best] = 1;
        memset(&rsp[best], 0, sizeof rsp[best]);
        if (!next_id) next_id = 1;
    }
    r = &cwr_rows[best];
    r->hz = l->audio_hz; r->snr = (int8_t)(l->snr < -99 ? -99 : l->snr > 99 ? 99 : l->snr); r->rf_hz = l->rf_hz; r->last_ms = now;
    if (wpm > 0 && wpm < 100) r->wpm = (uint8_t)wpm;
    while (l->text[n] && n < sizeof l->text) n++;
    if (r->len + n >= DG_CWTEXT) {              /* scroll: drop the oldest characters */
        uint32_t drop = r->len + n - (DG_CWTEXT - 1u);
        memmove(r->text, r->text + drop, r->len - drop);
        r->len = (uint16_t)(r->len - drop);
    }
    for (i = 0; i < n; i++) r->text[r->len + i] = l->text[i];
    r->len = (uint16_t)(r->len + n); r->text[r->len] = 0;
    r->chars += n;
    spot_text(best, r, l->text, n);
}

int dg_cw_rows(const struct dg_cwrow **out, int max)
{
    uint32_t now = api_time_ms();
    int n = 0, k, i;
    for (k = 0; k < (int)DG_CWROWS; k++) {
        if (!cwr_used[k]) continue;
        if (now - cwr_rows[k].last_ms > dg_cw_drop_ms) { cwr_used[k] = 0; continue; }
        if (n < max) {                          /* insertion by audio frequency */
            for (i = n; i > 0 && out[i - 1]->hz > cwr_rows[k].hz; i--) out[i] = out[i - 1];
            out[i] = &cwr_rows[k]; n++;
        }
    }
    return n;
}

void dg_cw_rows_clear(void) { memset(cwr_used, 0, sizeof cwr_used); }

void dg_cw_rows_shift(int32_t dhz)
{
    int k;
    for (k = 0; k < (int)DG_CWROWS; k++) if (cwr_used[k]) { int32_t h = (int32_t)cwr_rows[k].hz - dhz; cwr_rows[k].hz = (uint16_t)(h < 0 ? 0 : h > 65535 ? 65535 : h); }
}

#ifndef CWNN_HOST
void dg_cw_stations(int n)
{
    if (n < 1) n = 1;
    if (n > (int)CWNN_MAXST) n = (int)CWNN_MAXST;
    if (dg_cw_nst == (uint8_t)n) return;
    dg_cw_nst = (uint8_t)n;
    if (dg_g.mode == DG_CW && dg_g.sub != DG_CW_CLASSIC) dg_start(DG_CW, dg_g.sub);
}
int dg_cw_stations_max(void) { return dg_cw_nst; }
#endif
