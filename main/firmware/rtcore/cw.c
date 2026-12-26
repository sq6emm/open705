/* open705 product firmware - CW keyer practice in the RT-core (M1.5; docs/CW_KEYER.md; main/diag/m_cw.c's sampling and side tone).
 * KEY jack (SM p88 / p80 / p85): tip = dot / straight key on AN4 (P1_12, SKYS), ring = dash on AN5 (P1_13, DSHK); the stock
 * reader's levels (cw_line_class). The keyer core is diag's cw_keyer.c, unchanged (main/firmware/rtcore/cw_keyer.c). The application sets the
 * keyer and switches practice with SET_CW; the RT-core samples the jack at most once a millisecond (every pass and every bounded
 * wait: bg_poll), keys the side tone from the main loop only (never inside a link transfer) and reports the key and the decoded
 * characters with EV_CW.
 * Side tone: the IF-DSP's own (word 00 bit 21) only when the running program reported 7E 00 capability bit 7, else the beep
 * oscillator (word 44 tt 00 00); level = words 50 / 52 x level / 100 while practice runs (rx.c); never while the transmitter
 * holds the IF-DSP (then the key words of the transmission carry bit 21).
 * TRANSMIT (v12, M2): nothing here sends a transmit word. While the transmitter is armed in CW / CW-R (tx.c cw_tx(1)) the keyer
 * also runs without practice and every change of its output is queued with its microsecond time (cw_edge_*); tx.c alone turns
 * the queue into key words of a keyed transmission (tx_cw_pump), with the element timing kept. */
#include "rt.h"
#include "cw_keyer.h"
#include "tx.h"

#define ADC    0xE8005800u
#define ADCSR  (ADC + 0x60)
#define STBCR3 0xFCFE0420u
#define STBCR6 0xFCFE042Cu
static void rmw16(uint32_t a, uint16_t clr, uint16_t set) { REG16(a) = (uint16_t)((REG16(a) & (uint16_t)~clr) | set); }
static void adc_open(void)                  /* main/diag/t_adc.c */
{
    REG8(STBCR3) = REG8(STBCR3) & (uint8_t)~0x02u; (void)REG8(STBCR3);
    REG8(STBCR6) = REG8(STBCR6) & (uint8_t)~0x80u; (void)REG8(STBCR6);
    rmw16(GPIO_PFC(1), 0xFF00, 0); rmw16(GPIO_PFCE(1), 0xFF00, 0); rmw16(GPIO_PFCAE(1), 0xFF00, 0);
    rmw16(GPIO_PMC(1), 0, 0xFF00);                          /* P1_8..15 = AN0..7 */
}
static int adc_read(int ch)                 /* 10-bit value, -1 = the conversion did not finish */
{
    uint32_t t0 = ccnt_read(), cap = 200000, irq = irq_save(); int v;       /* M2: the transmitter samples the A/D converter from its interrupt */
    REG16(ADCSR) = (uint16_t)(0x2000u | (2u << 6) | (unsigned)ch);
    while (!(REG16(ADCSR) & 0x8000u)) if (ccnt_read() - t0 > CPU_HZ / 100 || !cap--) { REG16(ADCSR) = 0; irq_restore(irq); return -1; }
    REG16(ADCSR) = REG16(ADCSR) & 0x7FFFu;
    v = REG16(ADC + 2u * (unsigned)ch) >> 6;
    irq_restore(irq);
    return v;
}
/* 20261225: AN6 (MUDL, the HM-243 keys, mickey.c) sampled in the 1 kHz interrupt every 5 ms, after the KEY jack (as cw_irq: a
 * conversion of the interrupt never meets one of the main loop - those mask the interrupts). Not from the main loop: 200 main-loop
 * conversions a second with the interrupts masked held the tick back (fw-input keys_touch: a scope tap's touch samples were lost).
 * mickey_an6_start() opens the converter once (main loop); mickey_an6_n() = the count of samples taken, mickey_an6_get(k) = sample k
 * (1-based) with its time, while it is among the last AN6_RING (20261226: every sample, not the last one only - a main loop slowed to
 * 40-50 ms passes, e.g. drawing a message, saw a 100 ms press too late and lost it: fw-mic ab_functions on 20261226v03). */
#define AN6_RING 64u                        /* 320 ms of samples */
static volatile int an6_on;
static volatile uint32_t an6_n;
static volatile int16_t an6_rv[AN6_RING];
static volatile uint32_t an6_rt[AN6_RING];
void mickey_an6_start(void) { if (!an6_on) { uint32_t j = irq_save(); adc_open(); irq_restore(j); an6_on = 1; } }
uint32_t mickey_an6_n(void) { return an6_n; }
int mickey_an6_get(uint32_t k, uint32_t *t)  /* sample k (an6_n - AN6_RING < k <= an6_n), -2 = no longer kept; *t = its tick_ms */
{
    uint32_t j = irq_save(); int v = -2;
    if (k && an6_n - k < AN6_RING) { v = an6_rv[k % AN6_RING]; *t = an6_rt[k % AN6_RING]; }
    irq_restore(j); return v;
}
static int adc_irq(int ch);
void mickey_irq(uint32_t now_ms)            /* tick.c, every millisecond */
{
    if (!an6_on || now_ms % 5u) return;
    uint32_t k = an6_n + 1u;
    an6_rv[k % AN6_RING] = (int16_t)adc_irq(6); an6_rt[k % AN6_RING] = now_ms; an6_n = k;
}

#define NQ 64                               /* key edges queued for the transmitter (power of two) */
static struct {
    int on, tx, adc_ok, in_sample;
    struct cw_cfg c; uint16_t pitch; uint8_t level;
    struct cw_keyer k; struct cw_dec d;
    uint32_t last_cyc, frac, us, t_s, samples, conv_err;
    int tip, ring;
    volatile uint8_t key, ch;               /* keyer output, last decoded character (sampling side) */
    uint8_t tone, sent_key;                 /* what the IF-DSP was told / what EV_CW said */
    uint32_t words, word_err;
    /* v12: key edges for tx.c - written by the sampler (the 1 kHz interrupt when the tick runs), taken by the main loop */
    volatile uint32_t q_t[NQ]; volatile uint8_t q_k[NQ], q_last; volatile uint32_t q_head, q_tail, q_drops;
    /* 20261217v09: practice side-tone latency = keyer edge (sampler) -> the tone word sent by the main loop (cw_poll), in microseconds
     * of cw_us(): the owner found the keyer "weak" in practice, where the main loop - not the 1 kHz interrupt - keys the tone */
    volatile uint32_t edge_us;
    uint32_t lat_n, lat_sum, lat_max, lat_gt5, lat_gt20;
} C = { .c = { CW_IAMBIC_B, 20, 50, 30, 0, 1, 1, 2 }, .pitch = 600, .level = 60 };
uint32_t cw_samples(void) { return C.samples; }
uint32_t cw_q_drops;

static uint32_t us_now(void)
{
    uint32_t c = ccnt_read(), d = c - C.last_cyc;
    C.last_cyc = c;
    C.frac += d % (CPU_HZ / 1000000u); C.us += d / (CPU_HZ / 1000000u);
    if (C.frac >= CPU_HZ / 1000000u) { C.frac -= CPU_HZ / 1000000u; C.us++; }
    return C.us;
}
static int level_of(int cls, int prev) { return cls == CWL_CLOSED ? 1 : cls == CWL_OPEN ? 0 : prev; }
/* v12: with the 1 kHz tick (TX_BUILD=1) the jack is sampled in the interrupt (docs/CW_KEYER.md 2): element timing to the millisecond
 * whatever the main loop does (a key-up of the transmitter, a 3D frame); the clock is then tick_ms x 1000. Without the tick: as M1.5. */
uint32_t cw_us(void) { return tick_on ? tick_ms * 1000u : us_now(); }
static void q_push(uint32_t t, int key)
{
    if (C.q_head - C.q_tail >= NQ) { C.q_drops++; cw_q_drops++; return; }
    C.q_t[C.q_head & (NQ - 1)] = t; C.q_k[C.q_head & (NQ - 1)] = (uint8_t)key; C.q_head = C.q_head + 1u;
}
int cw_edge_peek(uint32_t *t_us, int *key)
{
    uint32_t h = C.q_head, tl = C.q_tail;
    if (h == tl) return 0;
    *t_us = C.q_t[tl & (NQ - 1)]; *key = C.q_k[tl & (NQ - 1)];
    return 1;
}
void cw_edge_pop(void) { if (C.q_head != C.q_tail) C.q_tail = C.q_tail + 1u; }
void cw_edge_flush(void) { uint32_t i = irq_save(); C.q_tail = C.q_head; C.q_last = C.key; irq_restore(i); }
int cw_key_now(void) { return C.key; }
static void step(uint32_t now, int a4, int a5)
{
    int key, ch;
    C.samples++;
    if (a4 < 0 || a5 < 0) C.conv_err++;
    C.tip = level_of(cw_line_class(a4), C.tip); C.ring = level_of(cw_line_class(a5), C.ring);
    key = cw_step(&C.k, now, C.tip, C.ring);
    if (key != C.key) C.edge_us = now;
    C.key = (uint8_t)key;
    if (C.tx && key != C.q_last) { q_push(now, key); C.q_last = (uint8_t)key; }
    ch = cw_dec_feed(&C.d, cw_unit_us(&C.k.c), now, key);
    if (ch) C.ch = (uint8_t)ch;
}
static int adc_irq(int ch)                  /* one conversion, bounded without the time base (interrupt context, as tx.c) */
{
    REG16(ADCSR) = (uint16_t)(0x2000u | (2u << 6) | (unsigned)ch);
    for (int n = 0; n < 4000; n++) if (REG16(ADCSR) & 0x8000u) { REG16(ADCSR) = REG16(ADCSR) & 0x7FFFu; return REG16(ADC + 2u * (unsigned)ch) >> 6; }
    REG16(ADCSR) = 0;
    return -1;
}
void cw_irq(uint32_t now_ms)                /* tick.c, every millisecond */
{
    if (!(C.on || C.tx) || !C.adc_ok || C.in_sample) return;
    { int a4 = adc_irq(4), a5 = adc_irq(5); step(now_ms * 1000u, a4, a5); }
}
void cw_sample(void)                        /* without the tick: rtcore_poll + bg_poll + api_sample(), at most once a millisecond */
{
    uint32_t now;
    if (tick_on || !(C.on || C.tx) || C.in_sample) return;
    C.in_sample = 1;
    now = us_now();
    if (now - C.t_s >= 1000u) { C.t_s = now; step(now, adc_read(4), adc_read(5)); }
    C.in_sample = 0;
}
static void tone(int on)
{
    int r = rx_cw_tone(on, C.pitch);
    if (r == 0) { C.words++; C.tone = (uint8_t)on; } else { C.word_err++; C.tone = 0; }
}
void cw_poll(void)                          /* main loop: side tone words, EV_CW */
{
    struct o705_cw_ev e;
    if (!(C.on || C.tx)) return;
    cw_sample();
    if (C.on && C.key != C.tone && rx_running() && !tx_rx_busy()) {               /* (v12: never while the transmitter holds the IF-DSP) */
        uint32_t lat = cw_us() - C.edge_us;
        tone(C.key);
        C.lat_n++; C.lat_sum += lat; if (lat > C.lat_max) C.lat_max = lat;
        if (lat > 5000u) C.lat_gt5++;
        if (lat > 20000u) C.lat_gt20++;
    }
    if (C.key != C.sent_key || C.ch) {
        e.key = C.key; e.ch = C.ch; e.practice = (uint8_t)C.on; e.tone = (uint8_t)(C.tone ? (rx_cw_stone() ? 2 : 1) : 0);
        if (rt_event(O705_EV_CW, &e, sizeof e)) { C.sent_key = C.key; C.ch = 0; }
    }
}
static void keyer_start(void)               /* the keyer from rest: lines blocked until seen open (cw_init), no edge queued */
{
    uint32_t i;
    if (!C.adc_ok) { uint32_t j = irq_save(); adc_open(); irq_restore(j); }
    i = irq_save();
    us_now();
    memset(&C.k, 0, sizeof C.k);
    cw_init(&C.k, &C.c);
    cw_dec_init(&C.d, cw_us());
    C.t_s = us_now() - 1000u; C.samples = 0; C.tip = C.ring = 0; C.key = 0; C.tone = 0; C.sent_key = 0; C.ch = 0;
    C.q_tail = C.q_head; C.q_last = 0;
    C.edge_us = cw_us(); C.lat_n = C.lat_sum = C.lat_max = C.lat_gt5 = C.lat_gt20 = 0;
    C.adc_ok = 1;
    irq_restore(i);
}
static void keyer_cfg(void) { uint32_t i = irq_save(); cw_init(&C.k, &C.c); irq_restore(i); }
static void practice(int on)
{
    if (on == C.on) { if (on) keyer_cfg(); return; }
    if (on) {
        if (!C.tx) keyer_start();
        C.on = 1;
        rx_cw_level(C.level);
        log_printf("cw: practice on (%s %u wpm, side tone %s)%s", cw_mode_name(C.c.mode), C.c.wpm, rx_cw_stone() ? "of the IF-DSP" : "by the beep", C.tx ? " - armed for CW transmit" : "");
    } else {
        C.on = 0;
        if (C.tone && rx_running() && !tx_rx_busy()) tone(0);
        C.tone = 0;
        if (!C.tx) C.key = 0;
        rx_cw_level(100);
        log_printf("cw: practice off");
    }
}
void cw_tx(int on)                          /* tx.c: armed in CW / CW-R (1), not (0) */
{
    on = on != 0;
    if (on == C.tx) return;
    if (on && !C.on) keyer_start();
    { uint32_t i = irq_save(); C.tx = on; C.q_tail = C.q_head; C.q_last = C.key; irq_restore(i); }
    if (!on && !C.on) C.key = 0;
    log_printf("cw: keyer %s for CW transmit", on ? "running" : "no longer running");
}
int cw_set(const struct o705_cw *s)         /* SET_CW: an O705_* status */
{
    struct cw_cfg c;
    if (s->reverse > 1 || s->dot_mem > 1 || s->dash_mem > 1) return O705_EINVAL;
    c.mode = s->mode; c.wpm = s->wpm; c.weight = s->weight; c.ratio = s->ratio; c.reverse = s->reverse;
    c.dot_mem = s->dot_mem; c.dash_mem = s->dash_mem; c.debounce_ms = s->debounce_ms;
    if (cw_cfg_check(&c) || s->practice > 1 || s->level_pct > 100 || s->pitch_hz < 300 || s->pitch_hz > 900) return O705_EINVAL;
    C.c = c; C.pitch = (uint16_t)(s->pitch_hz / 10u * 10u); C.level = s->level_pct;
    if (C.on && C.tone && rx_running() && !tx_rx_busy()) tone(0);
    if (C.tx && !C.on) keyer_cfg();                          /* (the transmit keyer takes the new settings) */
    practice(s->practice);
    if (C.on) rx_cw_level(C.level);
    return O705_OK;
}
int cw_on(void) { return C.on; }
void cw_safe(void) { C.on = 0; C.tx = 0; C.in_sample = 0; C.q_tail = C.q_head; }

/* ---- v08: the console's `cw` line and `cw on|off` (practice with the current keyer settings) */
extern uint32_t rx_cw_last;
int cw_describe(char *o, int cap)
{
    return snprintf_(o, cap, "practice %s%s, %s %u wpm weight %u ratio %u%s, pitch %u Hz level %u %%; jack tip %d ring %d (samples %u, conv err %u); key %d, "
                     "marks %u dots %u dashes %u edges %u; tone %s via %s, words %u err %u, last %08x",
                     C.on ? "ON" : "off", C.tx ? " (keyer armed for CW transmit)" : "", cw_mode_name(C.c.mode), C.c.wpm, C.c.weight, C.c.ratio, C.c.reverse ? " reversed" : "", C.pitch, C.level,
                     C.tip, C.ring, C.samples, C.conv_err, C.key, C.k.marks, C.k.dots, C.k.dashes, C.k.edges, C.tone ? "ON" : "off",
                     rx_cw_stone() ? "the IF-DSP side tone (word 00 bit 21, level words 50 / 52)" : "the beep (word 44)", C.words, C.word_err, rx_cw_last);
}
int cw_lat_describe(char *o, int cap)       /* 20261217v09: the practice tone latency (a second console line: the first is full) */
{
    return snprintf_(o, cap, "practice tone latency (keyer edge -> tone word): %u edges, mean %u us, max %u us, over 5 ms %u, over 20 ms %u",
                     C.lat_n, C.lat_n ? C.lat_sum / C.lat_n : 0u, C.lat_max, C.lat_gt5, C.lat_gt20);
}
void cw_practice(int on) { practice(on); }
