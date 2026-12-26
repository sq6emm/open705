/* open705 product firmware - the HM-243 microphone keys [A] [B] [UP] [DN] (20261225, owner: "add the A, B, UP and DOWN keys").
 * The keys are a resistor ladder on MUDL = AN6 (P1_14; SM p18 "Key input signal from HM-243", p77 MUDL; docs/HW_INVENTORY.md): one
 * level per key, the open line near full scale. Sampled by the 1 kHz interrupt every MK_PERIOD ms (cw.c mickey_irq, after the KEY
 * jack) into a ring of 64 (cw.c); the main loop takes EVERY new sample with its time (mickey_an6_get) and decides here, by the
 * samples' times (20261226: a slow main-loop pass no longer loses a short press).
 *   - A level held MK_DEB ms in one key's window = PRESS (EV_KEY O705_KEY_MICUP / MICDN / MICA / MICB), any other class held MK_DEB
 *     ms = RELEASE of the key (and PRESS of the next one if it is a key's window).
 *   - UP / DN held: HOLD after MK_REP0 ms, then every 20 ms (micud=1 fast, 50 steps/s, default) or 40 ms (micud=0 slow, 25 steps/s);
 *     the application tunes one step per PRESS and per HOLD. A / B: one HOLD at O705_KEY_HOLD_MS.
 *   - Nothing is sent while the transmitter holds the radio (tx_rx_busy) or the mic PTT is pressed (the ladder shares the mic cable);
 *     a key that is down at that moment is swallowed until it is released.
 *   - A line that reads a key at power-on is ignored until it was seen open (as the mic PTT, tx.c).
 *   - `mic` (console): the line, the key, the levels held MK_PLAT ms since `mic clear` (plateaus: the measurement of a microphone's
 *     ladder; the A / B windows are set from such a measurement on the owner's HM-243).
 * The UP / DN windows are the stock reader's (RE, docs/HW_INVENTORY.md: 312-397 UP, 509-597 DN). */
#include "rt.h"
#include "mstamp.h"                     /* ms_stamp_of (no timestamp in the future) */
#include "tx.h"

void mickey_an6_start(void);            /* cw.c: AN6 sampled in the 1 kHz interrupt every 5 ms */
uint32_t mickey_an6_n(void);
int mickey_an6_get(uint32_t k, uint32_t *t);
int eepcfg_get(struct o705_setting *s);
extern uint8_t tx_dbg_mic;              /* tx.c: bit 0 = mic PTT pressed, bit 1 = the line was seen released (the PTT counts) */

#define MK_CH     6                     /* AN6 = MUDL */
#define MK_PERIOD 5u                    /* ms between samples */
#define MK_DEB    30u                   /* ms a class must hold */
#define MK_REP0   500u                  /* UP / DN: first repeat */
#define MK_PLAT   50u                   /* ms a level must hold to be listed as a plateau */
#define MK_NPLAT  12

#define MK_OPEN   900                   /* a level at or above = the open line (no key) */
#define MK_REPMAX 100u                  /* UP / DN: the most steps one HOLD carries (o705_key.rsv; 2 s at the fast rate: a pass held up by an EEPROM commit, ~0.5 s, loses none) */
/* classes: NONE = the open line; a key; OTHER = a level that is neither (between the windows, a key's edge, the converter not yet
 * powered): it ends a key (RELEASE) but is not the open line (a key down at power-on stays ignored) */
enum { MKC_NONE = 0, MKC_UP, MKC_DN, MKC_A, MKC_B, MKC_N, MKC_OTHER = MKC_N };
static const char *const mk_name[MKC_N + 1] = { "none", "UP", "DN", "A", "B", "-" };
static int is_key(int c) { return c > MKC_NONE && c < MKC_N; }
static const uint16_t mk_code[MKC_N] = { 0, O705_KEY_MICUP, O705_KEY_MICDN, O705_KEY_MICA, O705_KEY_MICB };
/* the windows (inclusive, 10-bit A/D units); lo = hi = 0: the key is not known yet */
static const struct { uint16_t lo, hi; } mk_win[MKC_N] = {
    { 0, 0 },
    { 312, 397 },                       /* UP (stock reader) */
    { 509, 597 },                       /* DN (stock reader) */
    { 159, 249 },                       /* A: 204 on the owner's HM-243 (20261226, `mic`), +-45 as UP / DN */
    { 48, 138 },                        /* B: 93 on the owner's HM-243 (20261226) */
};
uint32_t mk_lvl_a = (159 + 249) / 2, mk_lvl_b = (48 + 138) / 2;     /* the middles of the A / B windows (tests; 0 = not known) */
uint32_t mk_events, mk_drops, mk_tx_test, mk_steps;   /* (mk_steps: UP / DN steps sent, PRESS + the HOLDs' rsv) */                   /* (mk_tx_test: the tests' stand-in for a keyed transmitter) */

static struct {
    int loaded, fast, seen_open, swallow;
    uint32_t t_s;                       /* last sample */
    int raw, cand, cur;                 /* last value, the class being debounced, the class acted on */
    uint32_t cand_t, next_t;            /* when cand began; the next HOLD */
    int held;                           /* A / B: HOLD sent */
    int pv; uint32_t pv_t; int pv_done; /* plateau: its value, start, listed */
    struct { uint16_t v, lo, hi, n; uint8_t cls; } plat[MK_NPLAT];
    int np;
} K = { .fast = 1, .cur = -1, .cand = -1 }   /* (-1: not sampled yet - the first class held is a transition: an open line sets seen_open) */;

static int classify(int v)
{
    if (v >= MK_OPEN) return MKC_NONE;
    for (int c = 1; c < MKC_N; c++) if (mk_win[c].hi && v >= mk_win[c].lo && v <= mk_win[c].hi) return c;
    return MKC_OTHER;
}
static void send_n(int cls, int action, unsigned steps)     /* steps: UP / DN HOLD = the repeats due (the main loop can be slower than one) */
{
    struct o705_key e = { mk_code[cls], (uint8_t)action, (uint8_t)steps };
    if (rt_event(O705_EV_KEY, &e, sizeof e)) mk_events++; else mk_drops++;
}
static void send(int cls, int action)
{
    struct o705_key e = { mk_code[cls], (uint8_t)action, 0 };
    if (rt_event(O705_EV_KEY, &e, sizeof e)) mk_events++; else mk_drops++;
}
static int tx_busy(void) { return tx_rx_busy() || mk_tx_test || (tx_dbg_mic & 3u) == 3u; }   /* (PTT pressed AND seen released since power-on: a PTT tx.c ignores does not block the keys) */
static uint32_t rep_ms(void) { return K.fast ? 20u : 40u; }

void mickey_cfg(const char *v) { K.fast = !(v && v[0] == '0'); }      /* micud=0 slow, else fast */
static void load(void)
{
    struct o705_setting s;
    memset(&s, 0, sizeof s); memcpy(s.kv, "micud", 6);
    if (eepcfg_get(&s) == O705_OK && s.kv[5] == '=') mickey_cfg(s.kv + 6);
    K.loaded = 1;
}
static void plateau(uint32_t now, int v)
{
    int d = v - K.pv;
    if (d < -6 || d > 6) { K.pv = v; K.pv_t = now; K.pv_done = 0; return; }
    if (K.pv_done || now - K.pv_t < MK_PLAT || v >= MK_OPEN) return;       /* (the open line is not listed) */
    K.pv_done = 1;
    for (int i = 0; i < K.np; i++) {
        int e = K.plat[i].v - v;
        if (e >= -12 && e <= 12) {
            if (v < K.plat[i].lo) K.plat[i].lo = (uint16_t)v;
            if (v > K.plat[i].hi) K.plat[i].hi = (uint16_t)v;
            K.plat[i].n++;
            return;
        }
    }
    if (K.np < MK_NPLAT) { K.plat[K.np].v = K.plat[K.np].lo = K.plat[K.np].hi = (uint16_t)v; K.plat[K.np].n = 1; K.plat[K.np].cls = (uint8_t)classify(v); K.np++; }
}
static void step(uint32_t now, int v);
void mickey_poll(void)                  /* main loop: every sample the interrupt took since the last pass, in order */
{
    uint32_t n, k, t;
    int v;
    if (!K.loaded) { load(); mickey_an6_start(); }
    n = mickey_an6_n();
    if (n == K.t_s) return;
    k = n - K.t_s > 64u ? n - 63u : K.t_s + 1u;     /* (more than the ring holds: the oldest are gone) */
    for (; k != n + 1u; k++) if ((v = mickey_an6_get(k, &t)) != -2) step(t, v);
    K.t_s = n;
}
static void step(uint32_t now, int v)
{
    int c;
    if (v < 0) return;
    K.raw = v;
    plateau(now, v);
    c = classify(v);
    if (c != K.cand) { K.cand = c; K.cand_t = now; }
    if (now - K.cand_t >= MK_DEB && K.cand != K.cur) {
        if (is_key(K.cur) && !K.swallow) send(K.cur, O705_KEY_RELEASE);
        K.cur = K.cand; K.swallow = 0; K.held = 0;
        if (K.cur == MKC_NONE) K.seen_open = 1;
        else if (!is_key(K.cur)) { }
        else if (!K.seen_open || tx_busy()) K.swallow = 1;
        else { send(K.cur, O705_KEY_PRESS); if (K.cur <= MKC_DN) mk_steps++; K.next_t = now + (K.cur <= MKC_DN ? MK_REP0 : O705_KEY_HOLD_MS); }
    }
    if (!is_key(K.cur) || K.swallow) return;
    if (tx_busy()) { send(K.cur, O705_KEY_RELEASE); K.swallow = 1; return; }       /* (keyed meanwhile: the key ends here) */
    if ((int32_t)(now - K.next_t) >= 0) {
        if (K.cur <= MKC_DN) {
            uint32_t r = rep_ms(), due = (now - K.next_t) / r + 1u;
            if (due > MK_REPMAX) { due = MK_REPMAX; K.next_t = now + r; } else K.next_t += due * r;
            send_n(K.cur, O705_KEY_HOLD, due); mk_steps += due;
        }
        else if (!K.held) { send(K.cur, O705_KEY_HOLD); K.held = 1; }
    }
}
int mickey_console(const char *a, char *o, int cap)
{
    int n;
    if (a && a[0] == 'c' && a[1] == 'l' && a[2] == 'e' && a[3] == 'a' && a[4] == 'r' && !a[5]) { K.np = 0; K.pv_done = 1; return snprintf_(o, cap, "mic: plateaus cleared"); }
    n = snprintf_(o, cap, "mic: line %d (AN6 MUDL), key %s%s, events %u (dropped %u), UP/DN speed %s%s\n", K.raw, mk_name[is_key(K.cur) ? K.cur : 0],
                  K.swallow ? " (ignored)" : "", mk_events, mk_drops, K.fast ? "fast" : "slow", K.seen_open ? "" : ", line not yet seen open");
    n += snprintf_(o + n, cap - n, "mic: windows UP %u-%u DN %u-%u A %u-%u B %u-%u (0-0 = not known; A at %u, B at %u)\n", mk_win[1].lo, mk_win[1].hi,
                   mk_win[2].lo, mk_win[2].hi, mk_win[3].lo, mk_win[3].hi, mk_win[4].lo, mk_win[4].hi, mk_lvl_a, mk_lvl_b);
    n += snprintf_(o + n, cap - n, "mic: levels held %u ms since `mic clear` (value, min-max, times, key):", MK_PLAT);
    for (int i = 0; i < K.np && n < cap - 48; i++)
        n += snprintf_(o + n, cap - n, "\nmic:  %u (%u-%u) x%u %s", K.plat[i].v, K.plat[i].lo, K.plat[i].hi, K.plat[i].n, mk_name[K.plat[i].cls]);
    if (!K.np) n += snprintf_(o + n, cap - n, " none");
    return n;
}
