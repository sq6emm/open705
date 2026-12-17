/* SPDX-License-Identifier: MIT
 * digi_cw_tx.c - Morse table and keyer: text -> PARIS timed key events (optional Farnsworth) -> raised-cosine
 * envelope / audio at any sample rate.  No libm, no allocation.
 */
#include "digi_cw.h"
#include "digi_math.h"

/* ---------------------------------------------------------------------------------------------- table */
static const struct { char c; const char *pat; const char *out; } MT[] = {
    { 'A', ".-", "A" }, { 'B', "-...", "B" }, { 'C', "-.-.", "C" }, { 'D', "-..", "D" }, { 'E', ".", "E" },
    { 'F', "..-.", "F" }, { 'G', "--.", "G" }, { 'H', "....", "H" }, { 'I', "..", "I" }, { 'J', ".---", "J" },
    { 'K', "-.-", "K" }, { 'L', ".-..", "L" }, { 'M', "--", "M" }, { 'N', "-.", "N" }, { 'O', "---", "O" },
    { 'P', ".--.", "P" }, { 'Q', "--.-", "Q" }, { 'R', ".-.", "R" }, { 'S', "...", "S" }, { 'T', "-", "T" },
    { 'U', "..-", "U" }, { 'V', "...-", "V" }, { 'W', ".--", "W" }, { 'X', "-..-", "X" }, { 'Y', "-.--", "Y" },
    { 'Z', "--..", "Z" },
    { '0', "-----", "0" }, { '1', ".----", "1" }, { '2', "..---", "2" }, { '3', "...--", "3" }, { '4', "....-", "4" },
    { '5', ".....", "5" }, { '6', "-....", "6" }, { '7', "--...", "7" }, { '8', "---..", "8" }, { '9', "----.", "9" },
    { '.', ".-.-.-", "." }, { ',', "--..--", "," }, { '?', "..--..", "?" }, { '\'', ".----.", "'" },
    { '!', "-.-.--", "!" }, { '/', "-..-.", "/" }, { '(', "-.--.", "(" }, { ')', "-.--.-", ")" },
    { '&', ".-...", "<AS>" }, { ':', "---...", ":" }, { ';', "-.-.-.", ";" }, { '=', "-...-", "=" },
    { '+', ".-.-.", "<AR>" }, { '-', "-....-", "-" }, { '_', "..--.-", "_" }, { '"', ".-..-.", "\"" },
    { '$', "...-.-", "<SK>" }, { '@', ".--.-.", "@" },
    { 1,   "...---...", "<SOS>" },
};
#define NMT (sizeof MT / sizeof MT[0])

static uint32_t pat_code(const char *p)
{
    uint32_t c = 1;
    for (; *p; p++) c = (c << 1) | (*p == '-');
    return c;
}

int digi_cw_pattern(char c, char *out)
{
    if (c >= 'a' && c <= 'z') c = (char)(c - 32);
    for (unsigned i = 0; i < NMT; i++)
        if (MT[i].c == c) {
            int n = 0;
            for (; MT[i].pat[n]; n++) out[n] = MT[i].pat[n];
            out[n] = 0;
            return n;
        }
    out[0] = 0;
    return 0;
}

const char *digi_cw_char(uint32_t code)
{
    if (code < 2 || code >= 1024u) return 0;
    for (unsigned i = 0; i < NMT; i++) if (pat_code(MT[i].pat) == code) return MT[i].out;
    return 0;
}

/* ------------------------------------------------------------------------------------------------ keyer */
static int tok(const char *s, const char *w)
{
    int i = 0;
    for (; w[i]; i++) { char c = s[i]; if (c >= 'a' && c <= 'z') c = (char)(c - 32); if (c != w[i]) return 0; }
    return i;
}

int digi_cw_tx_start(digi_cw_tx_t *t, const digi_cw_txcfg_t *cfg, const char *text)
{
    if (!t || !text) return DIGI_ERR_ARG;
    digi_cw_txcfg_t c;
    if (cfg) c = *cfg; else { c.wpm = 0; c.farns_wpm = 0; c.rise_ms = 0; c.tone_hz = 0; c.fs = 0; }
    if (c.wpm == 0.0f) c.wpm = 20.0f;
    if (c.rise_ms == 0.0f) c.rise_ms = 5.0f;
    if (c.tone_hz == 0.0f) c.tone_hz = 700.0f;
    if (c.fs == 0.0f) c.fs = 8000.0f;
    if (!(c.wpm >= 5.0f && c.wpm <= 60.0f) || !(c.rise_ms >= 0.0f && c.rise_ms <= 50.0f) || !(c.fs >= 1000.0f && c.fs <= 1.0e7f) || !(c.tone_hz > 0.0f && c.tone_hz < c.fs * 0.5f))
        return DIGI_ERR_ARG;
    if (c.farns_wpm < 0.0f || (c.farns_wpm > 0.0f && c.farns_wpm < 1.0f)) return DIGI_ERR_ARG;
    uint8_t *z = (uint8_t *)t;
    for (uint32_t i = 0; i < sizeof *t; i++) z[i] = 0;
    t->cfg = c;
    uint32_t n = 0;
    for (const char *s = text; *s; ) {
        char o = 0; int adv = 1;
        if (*s == '<') {
            int k;
            if ((k = tok(s, "<AR>"))) { o = '+'; adv = k; }
            else if ((k = tok(s, "<SK>"))) { o = '$'; adv = k; }
            else if ((k = tok(s, "<BT>"))) { o = '='; adv = k; }
            else if ((k = tok(s, "<KN>"))) { o = '('; adv = k; }
            else if ((k = tok(s, "<AS>"))) { o = '&'; adv = k; }
            else if ((k = tok(s, "<SOS>"))) { o = 1; adv = k; }
        }
        if (!o) {
            char ch = *s;
            if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 32);
            char tmp[12];
            if (ch == ' ' || digi_cw_pattern(ch, tmp)) o = ch;
        }
        s += adv;
        if (!o) continue;
        if (n >= DIGI_CW_TX_MAXTEXT) return DIGI_ERR_ARG;
        t->text[n++] = o;
    }
    t->text[n] = 0; t->len = n;
    t->dot_s = 1.2f / c.wpm;
    t->sp_s = t->dot_s;
    if (c.farns_wpm > 0.0f && c.farns_wpm < c.wpm)       /* PARIS = 31 dot units of characters + 19 spacing units */
        t->sp_s = (60.0f / c.farns_wpm - 31.0f * t->dot_s) / 19.0f;
    double rs = (double)c.rise_ms * 1e-3 * (double)c.fs;
    double lim = 0.9 * (double)t->dot_s * (double)c.fs;
    t->rs = rs > lim ? lim : rs;
    {   /* the envelope's sample counter is 32 bits: refuse a text that would run past it (review finding: fs 1 MHz,
         * Farnsworth 1 wpm, a long text wrapped it and the envelope never ended) */
        digi_cw_tx_t c2 = *t;
        int key; float sec; double tot = 0.0;
        while (digi_cw_tx_next(&c2, &key, &sec)) tot += sec;
        if (!((tot + 1.0) * (double)c.fs < 4.0e9)) { t->len = 0; t->text[0] = 0; return DIGI_ERR_ARG; }
    }
    return 0;
}

int digi_cw_tx_next(digi_cw_tx_t *t, int *key_on, float *seconds)
{
    for (;;) {
        if (t->state == 3) return 0;
        if (t->state == 1) {
            if (t->lead) { t->lead = 0; *key_on = 0; *seconds = t->lead_units * t->sp_s; t->t_cum += *seconds; return 1; }
            if (t->intra) { t->intra = 0; *key_on = 0; *seconds = t->dot_s; t->t_cum += *seconds; return 1; }
            uint8_t dash = t->pat[t->ie++];
            if (t->ie >= t->npat) t->state = 2; else t->intra = 1;
            *key_on = 1; *seconds = dash ? 3.0f * t->dot_s : t->dot_s;
            t->t_cum += *seconds;
            return 1;
        }
        int spaces = 0, found = 0;
        char pat[12];
        while (t->pos < t->len) {
            char c = t->text[t->pos++];
            if (c == ' ') { spaces = 1; continue; }
            int l = digi_cw_pattern(c, pat);
            if (l <= 0 || l > 11) continue;
            t->npat = (uint8_t)l;
            for (int i = 0; i < l; i++) t->pat[i] = (uint8_t)(pat[i] == '-');
            found = 1;
            break;
        }
        if (!found) { t->state = 3; return 0; }
        t->ie = 0; t->intra = 0;
        if (t->state == 2) { t->lead = 1; t->lead_units = spaces ? 7.0f : 3.0f; }
        t->state = 1;
    }
}

static double ramp(double u)      /* raised cosine, u in [-0.5, 0.5] around the edge */
{
    u += 0.5;
    if (u <= 0.0) return 0.0;
    if (u >= 1.0) return 1.0;
    return 0.5 - 0.5 * (double)dm_cosf((float)(DM_PI * u));
}

static int fetch_mark(digi_cw_tx_t *t, double *b0, double *b1)
{
    int key; float sec;
    for (;;) {
        double s0 = t->t_cum;
        if (!digi_cw_tx_next(t, &key, &sec)) return 0;
        if (key) {
            double fs = (double)t->cfg.fs;
            *b0 = s0 * fs + 0.5 * t->rs;
            *b1 = t->t_cum * fs + 0.5 * t->rs;
            return 1;
        }
    }
}

static double mark_env(double b0, double b1, double rs, double x)
{
    if (rs <= 0.0) return (x >= b0 && x < b1) ? 1.0 : 0.0;
    return ramp((x - b0) / rs) * ramp((b1 - x) / rs);
}

uint32_t digi_cw_tx_envelope(digi_cw_tx_t *t, float *env, uint32_t n)
{
    if (!t->env_started) {
        t->env_started = 1;
        t->have_cur = (uint8_t)fetch_mark(t, &t->b0, &t->b1);
        t->have_nxt = t->have_cur ? (uint8_t)fetch_mark(t, &t->nb0, &t->nb1) : 0;
    }
    uint32_t k = 0;
    while (k < n) {
        double x = (double)t->n;
        while (t->have_cur && x > t->b1 + 0.5 * t->rs) {
            t->b0 = t->nb0; t->b1 = t->nb1; t->have_cur = t->have_nxt;
            t->have_nxt = t->have_cur ? (uint8_t)fetch_mark(t, &t->nb0, &t->nb1) : 0;
        }
        if (!t->have_cur) break;
        double e = mark_env(t->b0, t->b1, t->rs, x);
        if (t->have_nxt) { double e2 = mark_env(t->nb0, t->nb1, t->rs, x); if (e2 > e) e = e2; }
        env[k++] = (float)e;
        t->n++;
    }
    return k;
}

uint32_t digi_cw_tx_audio(digi_cw_tx_t *t, int16_t *out, uint32_t n, float level)
{
    if (level == 0.0f) level = 16000.0f;
    float e[128];
    uint32_t done = 0;
    uint32_t inc = (uint32_t)((double)t->cfg.tone_hz / (double)t->cfg.fs * 4294967296.0);
    while (done < n) {
        uint32_t m = n - done < 128 ? n - done : 128;
        m = digi_cw_tx_envelope(t, e, m);
        if (!m) break;
        for (uint32_t i = 0; i < m; i++) {
            float s, c;
            t->ph += inc;
            dm_sincos_u32(t->ph, &s, &c);
            float v = level * e[i] * s;                  /* clamped before the conversion (fuzz finding: level near */
            out[done + i] = v >= 32767.0f ? 32767 : v <= -32768.0f ? -32768 : v != v ? 0      /* full scale, NaN) */
                          : (int16_t)(v >= 0.0f ? v + 0.5f : v - 0.5f);
        }
        done += m;
    }
    return done;
}

float digi_cw_tx_duration(const digi_cw_txcfg_t *cfg, const char *text)
{
    digi_cw_tx_t t;
    if (digi_cw_tx_start(&t, cfg, text)) return 0.0f;
    int key; float sec; double tot = 0;
    while (digi_cw_tx_next(&t, &key, &sec)) tot += sec;
    return (float)(tot + t.rs / (double)t.cfg.fs);
}
