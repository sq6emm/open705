/* open705 diagnostic firmware - LCD page INPUTS (0.5): the front panel live, without a console.
 * Shown while ui_page == ui_inputs_page(): panel key bitmap + names and the four key ladders (sub-CPU, the
 * requests `watch keys` uses), POWER key, the three small encoders (quadrature counts since the page was
 * entered) and the main dial (MTU2 channel 1, count since entry), touch position, and the jacks (the pins
 * and ADC channels of test `jacks`; read only).
 * The ladders and encoders hang on the switched 3R3V: PWRS is taken (rails_get: stock idle pin set +
 * watchdog guard, exactly as test `knobs` and `watch`) when the page is entered and given back when it is
 * left. A console command, RE-RUN ALL and the SUB-CPU buttons suspend the page for their duration
 * (inputs_suspend), so every test sees the rails as it expects them; the main loop resumes the page.
 * Nothing here is routed to transmit; no pin is driven that the tests `knobs` / `jacks` do not drive. */
#include "diag.h"
#include "lcd.h"
#include "subcpu.h"

int  sub_ladders(unsigned v[4]);
int  sub_keys(unsigned *word);
void knobs_open(void); void knobs_close(void); unsigned knobs_enc(void); int knobs_dial(void);
void adc_open(void); int adc_read(int ch);

#define NROW 13
char inp_text[NROW][LCD_COLS + 1];           /* what is on the LCD rows 1..13 (read by the emulation tests) */
int inp_active, inp_keys, inp_enc[3], inp_dial, inp_tx, inp_ty, inp_pen;
unsigned inp_lad[4];
static uint8_t have_rail, have_sub, prev_enc, fresh;
static int dial0, sub_err_n;
static uint32_t t_slow, t_fast;
static uint16_t pibc1, pibc4, pibc5;

static void put(int row, uint16_t fg, const char *fmt, ...)
{
    char b[LCD_COLS + 1]; va_list ap;
    va_start(ap, fmt); vsnprintf_(b, sizeof b, fmt, ap); va_end(ap);
    if (!fresh && streq(b, inp_text[row])) return;              /* only changed rows are drawn: no flicker */
    snprintf_(inp_text[row], sizeof inp_text[row], "%s", b);
    if (ui_lcd_ok && !ui_hold) lcd_printf(0, 1 + row, fg, C_BLACK, "%s", b);
}

/* quadrature of the three small encoders; called from bg_poll as well, so that waits (sub-CPU answers,
 * LCD text) do not lose edges */
void inputs_sample(void)
{
    static const int8_t q[16] = { 0, 1, -1, 0, -1, 0, 0, 1, 1, 0, 0, -1, 0, -1, 1, 0 };
    unsigned e;
    if (!inp_active || !have_rail) return;
    e = knobs_enc();
    if (e == prev_enc) return;
    for (int i = 0; i < 3; i++) inp_enc[i] += q[((prev_enc >> 2 * i & 3) << 2) | (e >> 2 * i & 3)];
    prev_enc = (uint8_t)e;
}

static void enter(void)
{
    memset(inp_enc, 0, sizeof inp_enc);
    have_sub = ui_sub_ok != 0; sub_err_n = 0;
    have_rail = rails_get() != 0;
    if (have_rail) {
        if (have_sub) sub_key_thresholds();
        knobs_open();
        prev_enc = (uint8_t)knobs_enc(); dial0 = knobs_dial();
    }
    pibc1 = REG16(GPIO_PIBC(1)); pibc4 = REG16(GPIO_PIBC(4)); pibc5 = REG16(GPIO_PIBC(5));     /* jack inputs as test `jacks` */
    REG16(GPIO_PIBC(1)) = pibc1 | 0x0040u; REG16(GPIO_PIBC(4)) = pibc4 | 0x2000u; REG16(GPIO_PIBC(5)) = pibc5 | 0x0022u;
    adc_open();
    inp_active = 1; fresh = 1; t_slow = t_fast = 0;
    log_printf("inputs: page shown, PWRS %s", have_rail ? "on" : "REFUSED by the interlock");
}

/* leave / suspend: everything back as it was before the page (PWRS reference, encoder pins, input buffers) */
void inputs_suspend(void)
{
    if (!inp_active) return;
    inp_active = 0;
    REG16(GPIO_PIBC(1)) = pibc1; REG16(GPIO_PIBC(4)) = pibc4; REG16(GPIO_PIBC(5)) = pibc5;
    if (have_rail) { knobs_close(); rails_put(); have_rail = 0; }
    log_printf("inputs: page left");
}
/* after a CPU fault: safe_state() has switched the rails off and dropped every reference already */
void inputs_fault_reset(void) { inp_active = 0; have_rail = 0; }

void inputs_touch(int x, int y, int pen) { if (pen) { inp_tx = x; inp_ty = y; } inp_pen = pen; }

void inputs_draw(void) { fresh = 1; }          /* ui_redraw: the whole page again at the next poll */

static void draw(void)
{
    char names[32]; int n = 0, tcon, ekey, seni, ptt;
    put(0, have_rail ? C_GREEN : C_RED, "INPUTS live   PWRS %s", have_rail ? "on (off when left)" : "REFUSED (SCTXS?)");
    names[0] = 0;
    for (int k = 0; k < 16; k++) if (inp_keys >> k & 1) n += snprintf_(names + n, (int)sizeof names - n, " %s", sub_key_names[k]);
    if (!have_sub) put(2, C_YELLOW, "keys: sub-CPU link is not up");
    else if (sub_err_n > 2) put(2, C_YELLOW, "keys: sub-CPU does not answer");
    else put(2, inp_keys ? C_YELLOW : C_WHITE, "keys %04x%s", inp_keys, names);
    put(3, C_WHITE, "ladders %u %u %u %u", inp_lad[0], inp_lad[1], inp_lad[2], inp_lad[3]);
    put(4, pwrk_pressed() ? C_YELLOW : C_WHITE, "POWER %s  (short = next page)", pwrk_pressed() ? "down" : "up");
    put(6, C_WHITE, "enc A %d  B %d  C %d", inp_enc[0], inp_enc[1], inp_enc[2]);
    put(7, C_WHITE, "main dial %d", inp_dial);
    if (inp_pen) put(9, C_YELLOW, "touch x %d y %d down", inp_tx, inp_ty);
    else put(9, C_WHITE, "touch up (last x %d y %d)", inp_tx, inp_ty);
    tcon = (REG16(GPIO_PPR(1)) >> 6) & 1; ekey = (REG16(GPIO_PPR(4)) >> 13) & 1; seni = (REG16(GPIO_PPR(5)) >> 1) & 1; ptt = (REG16(GPIO_PPR(5)) >> 5) & 1;
    put(11, C_WHITE, "PTT %d SEND-in %d TCON %d EKEY %d", ptt, seni, tcon, ekey);
    put(12, C_WHITE, "key dot %d dash %d  mic U/D %d", adc_read(4) / 8 * 8, adc_read(5) / 8 * 8, adc_read(6) / 8 * 8);
    fresh = 0;
}

/* main loop: enters / leaves with the page, samples, redraws changed rows about 8 times a second */
void inputs_poll(void)
{
    uint32_t t = ms_now();
    int want = ui_lcd_ok && !ui_hold && ui_page == ui_inputs_page();
    if (!want) { inputs_suspend(); return; }
    if (!inp_active) enter();
    if (have_rail && !pwrs_refs) { have_rail = 0; fresh = 1; }  /* a fault handler dropped the rails */
    inputs_sample();
    if (have_rail) inp_dial = (int16_t)(knobs_dial() - dial0);
    if (have_rail && have_sub && t - t_slow >= 250) {           /* two sub-CPU requests: 4 times a second */
        unsigned v[4], w = 0;
        if (sub_ladders(v) == 0 && sub_keys(&w) == 0) { memcpy(inp_lad, v, sizeof v); inp_keys = (int)w; sub_err_n = 0; }
        else sub_err_n++;
        t_slow = ms_now();
    }
    if (fresh || t - t_fast >= 120) { t_fast = t; draw(); }
}
