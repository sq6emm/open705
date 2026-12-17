/* open705 diagnostic firmware - module AUDIO: LCD page AUDIO (number INPUTS + 4, its own; not in the
 * NEXT PAGE cycle - that one ends at GPS: entered by `audio on` / `page audio`, NEXT PAGE leaves it for page 1).
 * While it is shown an audio session is open (PWRS on, IF-DSP running, SSIF0 stream): live levels of
 * DCX_REC (L = receive audio before AF gain, R = second stream), what is being played, volume / mute /
 * route, the speaker plug. Five touch buttons: VOL- VOL+ MUTE TONE BEEP.
 * Same rules as page INPUTS: the session is opened when the page is entered and closed when it is left;
 * a console command other than `audio ...`, RE-RUN ALL and a fault close it (m_audio_suspend), the main
 * loop opens it again. If the session cannot be opened the page says why and does not try again until it
 * is entered anew - except when the reason was the transmit module being on: then it is opened as soon as
 * transmit is off. Only changed rows are drawn. */
#include "diag.h"
#include "lcd.h"
#include "m_audio.h"
#include "m_tx.h"

#define NROW 13
#define BTN_ROW 11                          /* text rows 11..12 of the page = LCD rows 12..13: y 192..223 */
char aud_text[NROW][LCD_COLS + 1];          /* what is on LCD rows 1..13 (read by the emulation tests) */
int aud_pg_active, aud_pg_failed;
int aud_tx_was;                             /* the transmit module was on when the console line now running arrived (m_audio_cmd refuses) */
static uint8_t failed_tx;
static uint8_t fresh, req, tone_on;
static int spk = -1;
static uint32_t t_draw, t_spk;
static struct audio_levels lv;

int ui_audio_page(void) { return ui_inputs_page() + 4; }    /* GPS + 1, POWER + 2, TX + 3: ui.c */

static void put(int row, uint16_t fg, const char *fmt, ...)
{
    char b[LCD_COLS + 1]; va_list ap;
    va_start(ap, fmt); vsnprintf_(b, sizeof b, fmt, ap); va_end(ap);
    if (!fresh && streq(b, aud_text[row])) return;
    snprintf_(aud_text[row], sizeof aud_text[row], "%s", b);
    if (ui_lcd_ok && !ui_hold) lcd_printf(0, 1 + row, fg, C_BLACK, "%s", b);
}

static void buttons(void)
{
    static const char *const name[5] = { "VOL-", "VOL+", "MUTE", "TONE", "BEEP" };
    if (!ui_lcd_ok || ui_hold) return;
    for (int i = 0; i < 5; i++) {
        uint16_t bg = (i == 2 && aud_muted) ? RGB(160, 0, 0) : RGB(0, 90, 0);
        lcd_rect(i * 96 + 2, (1 + BTN_ROW) * 16, 92, 30, bg);
        lcd_text(i * 8 + 2, 1 + BTN_ROW, C_WHITE, bg, name[i]);
    }
}

static void bar(char *o, int db10)          /* 28 cells for -60..0 dBFS */
{
    int n = db10 <= -600 ? 0 : (db10 + 600) * 28 / 600;
    if (n > 28) n = 28;
    for (int i = 0; i < 28; i++) o[i] = i < n ? '#' : '.';
    o[28] = 0;
}

static void db_text(char *o, int cap, int db10)
{
    if (db10 <= -999) snprintf_(o, cap, "-inf");
    else snprintf_(o, cap, "%s%d.%d", db10 < 0 ? "-" : "", (db10 < 0 ? -db10 : db10) / 10, (db10 < 0 ? -db10 : db10) % 10);
}

static void draw(void)
{
    extern uint32_t aud_rx_halves, aud_xruns;
    char b[30], d[10];
    int was_fresh = fresh;
    if (aud_pg_failed) {
        put(0, C_RED, "AUDIO: no session");
        put(2, C_YELLOW, "%s", audio_why);
        put(3, C_YELLOW, "%s", strlen(audio_why) > LCD_COLS ? audio_why + LCD_COLS : "");
        put(5, C_WHITE, "leave the page and come back to retry");
        fresh = 0;
        return;
    }
    put(0, audio_stream_ok() ? C_GREEN : C_RED, "AUDIO live  IF-DSP %s  %u fr/s", aud_dsp_ver, audio_frame_rate());
    put(1, C_WHITE, "vol %u/255  mute %s  route %u", aud_vol, aud_muted ? "ON" : "off", aud_route);
    put(2, C_WHITE, "speaker plug %s", spk < 0 ? "? (sub-CPU link)" : spk ? "IN" : "out");
    put(3, C_YELLOW, "%s", audio_shared() ? "receiver on (ifdsp): its session and settings" : "");
    db_text(d, sizeof d, lv.rx_l.db10); bar(b, lv.rx_l.db10);
    put(4, C_WHITE, "RX L %s dBFS pk %u ~%u Hz", d, lv.rx_l.peak, lv.rx_l.hz);
    put(5, C_GREEN, "L %s", b);
    db_text(d, sizeof d, lv.rx_r.db10); bar(b, lv.rx_r.db10);
    put(6, C_WHITE, "RX R %s dBFS pk %u", d, lv.rx_r.peak);
    put(7, C_GREEN, "R %s", b);
    if (audio_play_busy()) put(8, C_YELLOW, "PLAY tone, %u ms left, pk %u", audio_play_left() / 8u, lv.tx.peak);
    else put(8, C_WHITE, "PLAY idle (console: audio tone / play)");
    put(9, audio_stream_ok() ? C_WHITE : C_RED, "stream %u sets, %u missed%s", aud_rx_halves, aud_xruns, audio_stream_ok() ? "" : " STOPPED");
    if (was_fresh) buttons();
    fresh = 0;
}

static void enter(void)
{
    int r = audio_open();
    fresh = 1; t_draw = 0; t_spk = 0; req = 0; tone_on = 0;
    memset(&lv, 0, sizeof lv); lv.rx_l.db10 = lv.rx_r.db10 = -999;
    failed_tx = r == AUD_E_TX;
    if (r != AUD_OK) { aud_pg_failed = 1; log_printf("audio page: no session (%s): %s", audio_err(r), audio_why); return; }
    aud_pg_active = 1;
    spk = audio_extspk();
    audio_levels_take(&lv);
    log_printf("audio page: shown, session open");
}

void m_audio_suspend(void)
{
    aud_pg_active = 0;
    audio_force_close();
}

void m_audio_before_cmd(const char *line)
{
    static const char a[] = "audio";
    int i = 0;
    aud_tx_was = m_tx_active();             /* (called before m_tx_before_cmd, which ends transmit for every line but `tx ...`) */
    { int m_lftime_holds(const char *l); if (m_lftime_holds(line)) return; }   /* module m_lftime decodes on this session: `lftime ...` lines leave it open */
    while (i < 5 && line[i] == a[i]) i++;
    if (i == 5 && (line[5] == 0 || line[5] == ' ')) return;     /* `audio ...` works inside the open session */
    m_audio_suspend();
}

void m_audio_page_fault(void) { aud_pg_active = 0; aud_pg_failed = 0; audio_fault_reset(); }

void m_audio_page_draw(void) { fresh = 1; }

void m_audio_page_touch(int x, int y)
{
    int b = x / 96;
    if (y < (1 + BTN_ROW) * 16 || y >= (3 + BTN_ROW) * 16 || b > 4) return;
    req = (uint8_t)(b + 1);
}

void m_audio_page_poll(void)
{
    uint32_t t = ms_now();
    int want = ui_lcd_ok && !ui_hold && ui_page == ui_audio_page();
    if (!want) {
        if (aud_pg_active) { aud_pg_active = 0; audio_close(); log_printf("audio page: left"); }
        aud_pg_failed = 0;
        return;
    }
    if (aud_pg_active && !audio_is_open()) aud_pg_active = 0;   /* a file command closed it: open again */
    if (aud_pg_failed && failed_tx && !m_tx_active()) aud_pg_failed = 0;    /* transmit is over: try again */
    if (!aud_pg_active && !aud_pg_failed) enter();
    if (aud_pg_active && req) {
        int k = req; req = 0;
        if (k == 1) audio_set_volume(aud_vol >= 16u ? aud_vol - 16u : 0u);
        else if (k == 2) audio_set_volume(aud_vol + 16u > 255u ? 255u : aud_vol + 16u);
        else if (k == 3) audio_set_mute(!aud_muted);
        else if (k == 4 && !audio_play_busy()) {
            uint32_t n = audio_tone_render((int16_t *)AUDIO_PLAY_BASE, AUDIO_PLAY_MAX, 1000, 1000, AUDIO_TONE_LEVEL);
            if (n) audio_play_start((int16_t *)AUDIO_PLAY_BASE, n);
        }
        else if (k == 5) audio_beep(1000, 100);
        fresh = 1;
    }
    if (aud_pg_active && t - t_spk >= 1000u) { spk = audio_extspk(); t_spk = ms_now(); }
    if (fresh || t - t_draw >= 250u) {
        t_draw = t;
        if (aud_pg_active) audio_levels_take(&lv);
        draw();
    }
}
