/* open705 - CW keyer core (KEY jack: tip = dot / straight key, ring = dash). Pure logic: no hardware, no clock of its
 * own, no globals. The caller samples the two jack lines (ideally on a 1 kHz tick) and calls cw_step() with the time in
 * microseconds; the return value is the key (1 = down). Element ends are absolute deadlines (no drift), so a late
 * sample shortens nothing that is already decided: a call that comes late processes every phase that has ended.
 * Used by main/diag/m_cw.c (practice mode, side tone only) and meant to move unchanged into main/firmware/rtcore (docs/CW_KEYER.md).
 * Timing: PARIS, dot unit u = 1 200 000 / wpm us; weight w (50 = standard): dot mark = u x w / 50, every space after an
 * element = 2u - dot mark; dash mark = u x ratio / 10 + (dot mark - u). */
#ifndef CW_KEYER_H
#define CW_KEYER_H
#include <stdint.h>

enum { CW_STRAIGHT, CW_BUG, CW_IAMBIC_A, CW_IAMBIC_B, CW_ULTIMATIC, CW_NMODES };
enum { CW_DOT = 0, CW_DASH = 1 };
#define CW_WPM_MIN      5
#define CW_WPM_MAX      50
#define CW_WEIGHT_MIN   25          /* % of a dot unit x 2: 50 = 1:1 mark / space */
#define CW_WEIGHT_MAX   75
#define CW_RATIO_MIN    28          /* dash : dot x 10 (ICOM's "Dot/Dash ratio" 1:1:2.8 .. 1:1:4.5) */
#define CW_RATIO_MAX    45
#define CW_DEBOUNCE_MAX 10          /* ms */

struct cw_cfg {
    uint8_t mode;                   /* CW_STRAIGHT .. CW_ULTIMATIC */
    uint8_t wpm;                    /* 5..50 */
    uint8_t weight;                 /* 25..75, 50 = standard */
    uint8_t ratio;                  /* 28..45 = 2.8..4.5 */
    uint8_t reverse;                /* paddle reverse: tip = dash, ring = dot (paddle modes only) */
    uint8_t dot_mem, dash_mem;      /* a paddle newly closed during the other element is remembered */
    uint8_t debounce_ms;            /* 0..10: a line change counts once it was stable this long */
};

/* ADC level of one KEY jack line (10 bit, RZ/A1H AN4 / AN5) -> class. Thresholds of the stock reader FUN_2008de40:
 * < 373 contact closed, >= 920 open; 412..514, 576..669, 700..781, 809..880 are the four levels of a resistor-ladder
 * keypad (stock: keyer memory buttons); everything else is undefined (between levels, e.g. a contact that is moving). */
enum { CWL_OPEN = 0, CWL_CLOSED = 1, CWL_PAD1, CWL_PAD2, CWL_PAD3, CWL_PAD4, CWL_UNDEF };
int cw_line_class(int adc);

struct cw_keyer {
    struct cw_cfg c;
    /* input: debounced line state (index = physical line: 0 tip, 1 ring) */
    uint8_t raw[2], st[2], blocked[2];
    uint32_t t_raw[2];
    uint8_t started;
    /* keyer */
    uint8_t phase;                  /* 0 idle, 1 mark, 2 space */
    uint8_t el, last;               /* element in progress / last one sent */
    uint8_t latch[2];               /* the element to send next (memory / mode B squeeze) */
    uint8_t mem[2], nmem;           /* ultimatic: elements already promised, in the order the paddles touched */
    uint8_t prev[2];                /* paddle state at the previous sample (new-press detection) */
    uint8_t key, manual;            /* output; bug mode: the dash paddle keys by hand */
    uint32_t t_end;                 /* end of the current phase, us */
    /* counters for status and tests */
    uint32_t marks, dots, dashes, edges, ignored;
};

void cw_cfg_default(struct cw_cfg *c);              /* iambic B, 20 wpm, weight 50, ratio 3.0, memories on, 2 ms debounce */
int  cw_cfg_check(const struct cw_cfg *c);          /* 0 = every field in range */
void cw_init(struct cw_keyer *k, const struct cw_cfg *c);   /* also re-arms the "closed at start" block of each line */
int  cw_step(struct cw_keyer *k, uint32_t now_us, int tip_closed, int ring_closed);   /* -> key 0 / 1 */
void cw_paddles(const struct cw_keyer *k, int *dot, int *dash);   /* debounced paddle state after reverse / blocks */
uint32_t cw_unit_us(const struct cw_cfg *c);
uint32_t cw_mark_us(const struct cw_cfg *c, int el);
uint32_t cw_space_us(const struct cw_cfg *c);
const char *cw_mode_name(int mode);

/* decoder of the key output itself (what is sent; the receive decoders are main/digi/'s): marks longer than 2 units are
 * dashes, a key-up of more than 2 units ends a character, more than 5 units a word. unit_us = the keyer's dot unit. */
struct cw_dec { uint32_t t_edge; uint8_t key, idx, len, space_due; };
void cw_dec_init(struct cw_dec *d, uint32_t now_us);
int  cw_dec_feed(struct cw_dec *d, uint32_t unit_us, uint32_t now_us, int key);   /* -> 0, a character ('*' = unknown), or ' ' */
#endif
