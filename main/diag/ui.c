/* open705 diagnostic firmware - screen: title, paged result table, status line, two touch buttons.
 * LCD = main/probes/common/lcd.c (stock VDC5 sequence), backlight = stock sub-CPU firmware in mode 2
 * (FB A4 A4 FE, FC 00 00 LL FE: allow-listed frames only), touch = main/probes/panel/touch.c. */
#include "diag.h"
#include "lcd.h"
#include "subcpu.h"
#include "touch.h"
#include "sub_diag.h"
#include "m_gps.h"
#include "m_power.h"
#include "m_tx.h"
#include "m_audio.h"
#include "m_radio.h"

int ui_lcd_ok, ui_sub_ok, ui_page, ui_hold, ui_req_rerun;
extern int key_ev_short, key_ev_long;
#define ROWS_PAGE 13
#define BL_LEVEL 60
static char status[LCD_COLS + 1];

static uint16_t st_colour(int st)
{
    return st == T_PASS ? C_GREEN : st == T_FAIL ? C_RED : st == T_SKIP ? C_YELLOW : st == T_WARN ? RGB(255, 140, 0) : C_GREY;
}

static void draw_buttons(void)
{
    lcd_rect(0, 240, 238, 32, RGB(0, 0, 160)); lcd_rect(242, 240, 238, 32, RGB(0, 0, 160));
    lcd_text(5, 15, C_WHITE, RGB(0, 0, 160), "RE-RUN ALL");
    lcd_text(25, 15, C_WHITE, RGB(0, 0, 160), "NEXT PAGE");
}

int ui_inputs_page(void);
int ui_sub_page(void) { return (n_tests + ROWS_PAGE - 1) / ROWS_PAGE; }      /* the page after the result table: SUB-CPU (subflash.c) */

int ui_inputs_page(void) { return ui_sub_page() + 1; }                     /* INPUTS (inputs.c) */
/* Page numbers. The NEXT PAGE cycle: result pages 0.., SUB-CPU, INPUTS, GPS (ui_gps_page() = INPUTS + 1, m_gps_page.c), then page 0.
 * Outside the cycle, each with a number of its own: POWER = INPUTS + 2 (`power page`, m_power_ui.c), TX = INPUTS + 3 (`tx page`,
 * m_tx.c), AUDIO = INPUTS + 4 (`audio on` / `page audio`, m_audio_page.c), RADIO = INPUTS + 5 (`radio on` / `page radio`, m_radio.c).
 * NEXT PAGE on any of them leads to page 0. */
static int ui_out_of_cycle(int p) { return p == ui_power_page() || p == m_tx_page() || p == ui_audio_page() || p == ui_radio_page(); }

void ui_redraw(void)
{
    int pages = ui_gps_page() + 1;
    if (power_page_redraw()) return;
    if (!ui_lcd_ok || ui_hold) return;
    if (ui_page >= pages && !ui_out_of_cycle(ui_page)) ui_page = 0; /* pages TX, POWER, AUDIO: outside the NEXT PAGE cycle, entered by their commands */
    if (ui_page != ui_radio_page())
        lcd_printf(0, 0, C_WHITE, RGB(0, 0, 160), "Open705 diag %s p%d/%d %s%s", DIAG_VERSION, ui_page + 1, pages, bl_text[0] ? "BL " : "", bl_text);
    if (ui_page == m_tx_page()) {
        for (int i = 1; i <= ROWS_PAGE; i++) lcd_printf(0, i, C_WHITE, C_BLACK, "");
        m_tx_draw();                        /* m_tx_poll (main loop) fills the rows */
        lcd_printf(0, 14, C_CYAN, C_BLACK, "%s", status);
        draw_buttons();
        return;
    }
    if (ui_page == ui_radio_page()) {       /* the operator page owns the whole screen: no title, status line or diag buttons */
        m_radio_page_draw();                /* m_radio_poll (main loop) draws it */
        return;
    }
    if (ui_page == ui_audio_page()) {
        for (int i = 1; i <= ROWS_PAGE; i++) lcd_printf(0, i, C_WHITE, C_BLACK, "");
        m_audio_page_draw();                /* m_audio_page_poll (main loop) fills the rows */
        lcd_printf(0, 14, C_CYAN, C_BLACK, "%s", status);
        draw_buttons();
        return;
    }
    if (ui_page == ui_inputs_page()) {
        for (int i = 1; i <= ROWS_PAGE; i++) lcd_printf(0, i, C_WHITE, C_BLACK, "");
        inputs_draw();                      /* inputs_poll (main loop) fills the rows */
        lcd_printf(0, 14, C_CYAN, C_BLACK, "%s", status);
        draw_buttons();
        return;
    }
    if (ui_page == ui_gps_page()) { for (int i = 1; i <= ROWS_PAGE; i++) lcd_printf(0, i, C_WHITE, C_BLACK, ""); m_gps_page_draw(); lcd_printf(0, 14, C_CYAN, C_BLACK, "%s", status); draw_buttons(); return; }
    if (ui_page == ui_sub_page()) {
        subflash_page_draw();
        lcd_printf(0, 14, C_CYAN, C_BLACK, "%s", status);
        draw_buttons();
        return;
    }
    for (int i = 0; i < ROWS_PAGE; i++) {
        int idx = ui_page * ROWS_PAGE + i;
        if (idx >= n_tests) { lcd_printf(0, 1 + i, C_WHITE, C_BLACK, ""); continue; }
        const struct result *r = &results[idx];
        lcd_printf(0, 1 + i, C_WHITE, C_BLACK, "%02d %-10s", idx + 1, tests[idx].name);
        lcd_printf(14, 1 + i, st_colour(r->ran ? r->st : T_NOTRUN), C_BLACK, "%-4s", r->ran ? st_name(r->st) : "-");
        lcd_printf(19, 1 + i, C_WHITE, C_BLACK, "%s", r->ran ? r->msg : tests[idx].what);
    }
    lcd_printf(0, 14, C_CYAN, C_BLACK, "%s", status);
    draw_buttons();
}

void ui_status(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt); vsnprintf_(status, sizeof status, fmt, ap); va_end(ap);
    if (ui_lcd_ok && !ui_hold && ui_page != ui_radio_page()) lcd_printf(0, 14, C_CYAN, C_BLACK, "%s", status);
}

void ui_next_page(void) { ui_page++; if (ui_page > ui_gps_page()) ui_page = 0; ui_redraw(); }   /* GPS is the last page of the cycle; from POWER / TX / AUDIO: page 0 */

int ui_init(void)
{
    int r;
    lcd_power(1);
    delay_ms(20);
    r = lcd_start();
    if (r) { log_printf("ui: LCD start failed at step %d (VDC5 acknowledge timeout)", r); lcd_power(0); return -1; }
    ui_lcd_ok = 1;
    lcd_fill(C_BLACK);
    touch_open();
    sub_open();
    r = sub_wake();
    if (r == SUB_OK) r = sub_backlight(BL_LEVEL);
    ui_sub_ok = r == SUB_OK;
    log_printf("ui: LCD running, touch pins set, sub-CPU mode 2 + backlight %d: %s", BL_LEVEL, sub_err(r));
    ui_redraw();
    return 0;
}

static uint8_t was_down;
void ui_touch_swallow(void) { was_down = 1; }       /* the touch that ended a watch view is not a button press */

/* touch buttons (bottom strip: RE-RUN ALL | NEXT PAGE) + POWER key: short = next page, held 2 s = power off (main.c
 * power_key_long; in charge-while-off m_power's own rule: held 2 s = on) */
void ui_poll(void)
{
    static uint32_t last;
    uint32_t t = ms_now();
    if (key_ev_short) {                     /* (RADIO page: the key's print is POWER only - a short press does not leave the page) */
        key_ev_short = 0;
        if (ui_page == ui_radio_page()) { void rad_say(const char *fmt, ...); rad_say("POWER: hold to switch off"); }
        else ui_next_page();
    }
    if (key_ev_long && pw.state == PW_ST_RUN) { void power_key_long(void); key_ev_long = 0; power_key_long(); }
    if (!ui_lcd_ok || t - last < 40) return;
    last = t;
    if (touch_pen()) {
        uint16_t rx, ry; int x, y, live = ui_page == ui_inputs_page() && inp_active, radio = ui_page == ui_radio_page();
        if (was_down && !live && !radio) return;
        if (touch_read(&rx, &ry)) return;
        touch_to_screen(rx, ry, &x, &y);
        if (live && y < 236) inputs_touch(x, y, 1);             /* page INPUTS: the position follows the pen */
        if (was_down) { if (radio) m_radio_move(x, y); return; }   /* the operator page: every 40 ms sample of a stroke (drag gestures) */
        was_down = 1;
        if (ui_page == ui_radio_page()) m_radio_touch(x, y);     /* the operator page: every touch is its own (no RE-RUN ALL there) */
        else if (y >= 236) { if (x < 240) ui_req_rerun = 1; else ui_next_page(); }
        else if (power_page_touch(x, y)) { }
        else if (ui_page == ui_sub_page()) subflash_page_touch(x, y);
        else if (ui_page == ui_audio_page()) m_audio_page_touch(x, y);
    } else { if (was_down && ui_page == ui_radio_page()) m_radio_release(); was_down = 0; inputs_touch(0, 0, 0); }
}
