/* open705 - CW keyer core: straight key, bug, iambic A / B, ultimatic, paddle reverse, weight, ratio, dot / dash memory.
 * See cw_keyer.h for the timing rules and docs/CW_KEYER.md section 3 for the definitions of the modes.
 *
 * Iambic, as implemented here (one definition, tested in main/diag/host/cw_keyer_test.c):
 *  - From idle, the first closed paddle starts its element at once (both in the same sample: dot first).
 *  - The paddles are watched during the whole element period (mark + the space after it). The OPPOSITE element is
 *    latched for "next" when its paddle
 *      * is newly closed (open -> closed) during the period and that element's memory is on (modes A and B), or
 *      * is closed at any time during the period (mode B only: the squeeze that was released still gives one more
 *        opposite element - Curtis mode B).
 *  - At the end of the space: latched opposite -> opposite; else both closed -> opposite (alternation); else the
 *    paddle that is closed; else idle.
 *  So in mode A a squeeze released during an element ends after that element; in mode B one opposite element follows.
 * Ultimatic (John Kaye, W6SRY, QST 1953 / 1955): each paddle contact promises one element of its own type, in the
 * order the contacts happened; with nothing promised, the element just sent repeats while its paddle stays closed.
 * Bug: the dot paddle gives automatic dots, the dash paddle keys by hand (no timing). Straight: the tip line only. */
#include "cw_keyer.h"

int cw_line_class(int v)
{
    if (v < 0) return CWL_UNDEF;
    if (v < 373) return CWL_CLOSED;
    if (v >= 920) return CWL_OPEN;
    if (v >= 412 && v <= 514) return CWL_PAD1;
    if (v >= 576 && v <= 669) return CWL_PAD2;
    if (v >= 700 && v <= 781) return CWL_PAD3;
    if (v >= 809 && v <= 880) return CWL_PAD4;
    return CWL_UNDEF;
}

void cw_cfg_default(struct cw_cfg *c)
{
    c->mode = CW_IAMBIC_B; c->wpm = 20; c->weight = 50; c->ratio = 30; c->reverse = 0;
    c->dot_mem = 1; c->dash_mem = 1; c->debounce_ms = 2;
}
int cw_cfg_check(const struct cw_cfg *c)
{
    if (c->mode >= CW_NMODES) return -1;
    if (c->wpm < CW_WPM_MIN || c->wpm > CW_WPM_MAX) return -2;
    if (c->weight < CW_WEIGHT_MIN || c->weight > CW_WEIGHT_MAX) return -3;
    if (c->ratio < CW_RATIO_MIN || c->ratio > CW_RATIO_MAX) return -4;
    if (c->reverse > 1 || c->dot_mem > 1 || c->dash_mem > 1) return -5;
    if (c->debounce_ms > CW_DEBOUNCE_MAX) return -6;
    return 0;
}
const char *cw_mode_name(int m)
{
    static const char *const n[CW_NMODES] = { "straight", "bug", "iambic-a", "iambic-b", "ultimatic" };
    return m >= 0 && m < CW_NMODES ? n[m] : "?";
}
uint32_t cw_unit_us(const struct cw_cfg *c) { return 1200000u / (c->wpm ? c->wpm : 20u); }
static uint32_t dot_mark(const struct cw_cfg *c) { return cw_unit_us(c) * c->weight / 50u; }
uint32_t cw_space_us(const struct cw_cfg *c) { return 2u * cw_unit_us(c) - dot_mark(c); }
uint32_t cw_mark_us(const struct cw_cfg *c, int el)
{
    uint32_t u = cw_unit_us(c);
    return el == CW_DOT ? dot_mark(c) : u * c->ratio / 10u + dot_mark(c) - u;
}

void cw_init(struct cw_keyer *k, const struct cw_cfg *c)
{
    uint8_t *p = (uint8_t *)k;
    for (unsigned i = 0; i < sizeof *k; i++) p[i] = 0;
    k->c = *c;
    if (cw_cfg_check(&k->c)) cw_cfg_default(&k->c);
}

/* debounce one physical line: a change counts once the raw level held debounce_ms */
static void debounce(struct cw_keyer *k, int i, int closed, uint32_t now)
{
    uint8_t v = closed ? 1 : 0;
    if (!k->started) { k->raw[i] = k->st[i] = v; k->t_raw[i] = now; k->blocked[i] = v; return; }  /* closed at start: blocked */
    if (v != k->raw[i]) { k->raw[i] = v; k->t_raw[i] = now; }
    if (k->raw[i] != k->st[i] && now - k->t_raw[i] >= (uint32_t)k->c.debounce_ms * 1000u) {
        k->st[i] = k->raw[i]; k->edges++;
        if (!k->st[i]) k->blocked[i] = 0;               /* seen open once: the line counts from now on */
    }
}
void cw_paddles(const struct cw_keyer *k, int *dot, int *dash)
{
    int t = k->st[0] && !k->blocked[0], r = k->st[1] && !k->blocked[1];
    if (k->c.reverse && k->c.mode != CW_STRAIGHT) { int x = t; t = r; r = x; }
    *dot = t; *dash = k->c.mode == CW_STRAIGHT ? 0 : r;
}

static void start(struct cw_keyer *k, int el, uint32_t t0)
{
    k->el = (uint8_t)el; k->phase = 1; k->key = 1; k->t_end = t0 + cw_mark_us(&k->c, el);
    k->latch[0] = k->latch[1] = 0;
    k->marks++; if (el == CW_DOT) k->dots++; else k->dashes++;
}
static int promised(struct cw_keyer *k, int el)         /* ultimatic: this type is already in the queue */
{
    return (k->nmem > 0 && k->mem[0] == el) || (k->nmem > 1 && k->mem[1] == el);
}
static void watch(struct cw_keyer *k, const int p[2])  /* the element period: latch the element that comes next */
{
    if (k->c.mode == CW_ULTIMATIC) {                    /* ultimatic: a closing paddle promises its element, one promise per type (Kaye's two memories) */
        if (p[CW_DOT] && !k->prev[CW_DOT] && !promised(k, CW_DOT)) k->mem[k->nmem++] = CW_DOT;
        if (p[CW_DASH] && !k->prev[CW_DASH] && !promised(k, CW_DASH)) k->mem[k->nmem++] = CW_DASH;
        return;
    }
    int o = !k->el, mem = o == CW_DOT ? k->c.dot_mem : k->c.dash_mem;
    if (p[o] && !k->prev[o] && mem) k->latch[o] = 1;
    if (p[o] && k->c.mode == CW_IAMBIC_B) k->latch[o] = 1;
}
static int next_el(struct cw_keyer *k, const int p[2])
{
    int o = !k->el;
    if (k->c.mode == CW_ULTIMATIC) {
        if (k->nmem) { int e = k->mem[0]; k->mem[0] = k->mem[1]; k->nmem--; return e; }
        if (p[0] && p[1]) return k->el;                     /* the element just sent repeats while its paddle is still closed */
        return p[0] ? CW_DOT : (p[1] ? CW_DASH : -1);      /* one paddle closed, the other released: keep the closed one */
    }
    if (k->c.mode == CW_BUG) return p[CW_DOT] ? CW_DOT : -1;
    if (k->latch[o]) return o;
    if (p[0] && p[1]) return o;
    if (p[k->el]) return k->el;
    if (p[o]) return o;
    return -1;
}

int cw_step(struct cw_keyer *k, uint32_t now, int tip, int ring)
{
    int p[2];
    debounce(k, 0, tip, now); debounce(k, 1, ring, now);
    k->started = 1;
    cw_paddles(k, &p[CW_DOT], &p[CW_DASH]);
    if (k->c.mode == CW_STRAIGHT) {
        if (p[CW_DOT] && !k->key) { k->marks++; }
        k->key = (uint8_t)p[CW_DOT]; k->phase = 0;
        k->prev[0] = (uint8_t)p[0]; k->prev[1] = (uint8_t)p[1];
        return k->key;
    }
    if (k->c.mode == CW_BUG) {
        if (p[CW_DASH] && !k->manual) k->marks++;
        k->manual = (uint8_t)p[CW_DASH];
    }
    for (int guard = 0; guard < 64; guard++) {         /* (a very late call: every phase that ended, in order) */
        if (k->phase == 0) {
            int e = k->c.mode == CW_BUG ? (p[CW_DOT] ? CW_DOT : -1) : p[CW_DOT] ? CW_DOT : p[CW_DASH] ? CW_DASH : -1;
            if (e >= 0) start(k, e, now);
            break;
        }
        if (k->c.mode != CW_BUG) watch(k, p);
        if ((int32_t)(now - k->t_end) < 0) break;
        if (k->phase == 1) { k->phase = 2; k->key = 0; k->t_end += cw_space_us(&k->c); continue; }
        {   /* end of the space */
            int e = next_el(k, p);
            k->last = k->el;
            if (e < 0) { k->phase = 0; break; }
            start(k, e, k->t_end);
        }
    }
    k->prev[0] = (uint8_t)p[0]; k->prev[1] = (uint8_t)p[1];
    k->key = (k->phase == 1 || k->manual) ? 1 : 0;
    return k->key;
}

/* ---- decoder of the sent key: binary tree index (root 1, dot = 2i, dash = 2i + 1), 6 elements at most */
static const char tree[65] = "  ETIANMSURWDKGOHVF*L*PJBXCYZQ**54*3***2***+***16=/*****7***8*90";
void cw_dec_init(struct cw_dec *d, uint32_t now) { d->t_edge = now; d->key = 0; d->idx = 1; d->len = 0; d->space_due = 0; }
int cw_dec_feed(struct cw_dec *d, uint32_t u, uint32_t now, int key)
{
    uint32_t dt = now - d->t_edge;
    if (key && !d->key) { d->key = 1; d->t_edge = now; return 0; }
    if (!key && d->key) {                                       /* a mark ended */
        d->key = 0; d->t_edge = now;
        if (d->len < 6) d->idx = (uint8_t)(2u * d->idx + (dt > 2u * u ? 1u : 0u));
        d->len++;
        return 0;
    }
    if (key || !u) return 0;
    if (d->len && dt > 2u * u) {                                /* character gap */
        int c = d->len <= 6 && d->idx < 64 ? tree[d->idx] : '*';
        d->idx = 1; d->len = 0; d->space_due = 1;
        return c;
    }
    if (d->space_due && dt > 5u * u) { d->space_due = 0; return ' '; }
    return 0;
}
