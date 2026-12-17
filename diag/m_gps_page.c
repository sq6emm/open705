/* open705 - module GPS/GNSS: LCD page GPS (the page after INPUTS; NEXT PAGE / POWER short / console `gps page`).
 * Live: fix state, UTC, position, locator, altitude, speed / course, satellites used / in view with one signal
 * bar per satellite (green = used for the fix), RTC / track log / power save state.
 * The page starts the receiver when it is off (stock start-up sequence, hot start) and stops it again when
 * the page is left - unless the receiver was started from the console or a track log is open.
 * No switched rail is needed: PWRS stays off, SD writes go on. Only changed rows are drawn. */
#include "diag.h"
#include "lcd.h"
#include "m_gps.h"

#define NROW 13
#define NBAR 20
#define BAR_Y 144                               /* LCD text rows 9..11 */
#define BAR_H 48
char gpg_text[NROW][LCD_COLS + 1];              /* what is on the LCD rows 1..13 (read by the emulation tests) */
uint8_t gpg_bar[NBAR];                          /* bar heights in pixels, 0 = no bar */
int gpg_active;
static uint8_t fresh, started, tried, failed, bar_used[NBAR];
static uint32_t t_try, t_draw;

int ui_inputs_page(void);
int ui_gps_page(void) { return ui_inputs_page() + 1; }

static void put(int row, uint16_t fg, const char *fmt, ...)
{
    char b[LCD_COLS + 1]; va_list ap;
    va_start(ap, fmt); vsnprintf_(b, sizeof b, fmt, ap); va_end(ap);
    if (!fresh && streq(b, gpg_text[row])) return;
    snprintf_(gpg_text[row], sizeof gpg_text[row], "%s", b);
    if (ui_lcd_ok && !ui_hold) lcd_printf(0, 1 + row, fg, C_BLACK, "%s", b);
}

static void fmt_pos(char *b, int cap, int32_t e7, char p, char n)
{
    uint32_t a = e7 < 0 ? 0u - (uint32_t)e7 : (uint32_t)e7;
    snprintf_(b, cap, "%u.%06u %c", a / 10000000u, a % 10000000u / 10u, e7 < 0 ? n : p);
}

static void bars(void)
{
    uint8_t idx[NBAR]; int n = 0; char prn[LCD_COLS + 1], sys[LCD_COLS + 1];
    for (int pass = 0; pass < 2; pass++)        /* satellites used for the fix first */
        for (int i = 0; i < gps.n_sat && n < NBAR; i++) if (gps_sat_used(&gps.sat[i]) == !pass) idx[n++] = (uint8_t)i;
    memset(prn, ' ', LCD_COLS); memset(sys, ' ', LCD_COLS); prn[LCD_COLS] = sys[LCD_COLS] = 0;
    for (int i = 0; i < NBAR; i++) {
        int h = 0, used = 0;
        if (i < n) {
            const struct gps_sat *s = &gps.sat[idx[i]];
            used = gps_sat_used(s);
            if (s->snr != 255 && s->snr) { h = s->snr * BAR_H / 50; if (h < 2) h = 2; if (h > BAR_H) h = BAR_H; }
            prn[2 * i] = (char)('0' + s->prn / 10 % 10); prn[2 * i + 1] = (char)('0' + s->prn % 10);
            sys[2 * i] = gps_sys_letter[s->sys];
        }
        if (fresh || h != gpg_bar[i] || used != bar_used[i]) {
            gpg_bar[i] = (uint8_t)h; bar_used[i] = (uint8_t)used;
            if (ui_lcd_ok && !ui_hold) {
                lcd_rect(24 * i, BAR_Y, 24, BAR_H, C_BLACK);
                if (h) lcd_rect(24 * i + 2, BAR_Y + BAR_H - h, 20, h, used ? C_GREEN : RGB(200, 200, 0));
            }
        }
    }
    put(11, C_WHITE, "%s", prn);
    put(12, C_GREY, "%s", sys);
}

static void draw(void)
{
    char a[24], b[24], c[40]; uint32_t now = ms_now(); const char *why = gps_time_invalid(now);
    if (gpsd_state == GPSD_OFF) put(0, C_RED, "GPS receiver off%s%s", gpsd_user_off ? " (gps off)" : gpsd_note[0] ? ": " : "", gpsd_user_off ? "" : gpsd_note);
    else if (gpsd_state == GPSD_SLEEP) put(0, C_YELLOW, "GPS sleeping (power save)");
    else if (gpsd_nodata) put(0, C_RED, "GPS NO DATA from the receiver");
    else if (gps.pos_valid) put(0, C_GREEN, "GPS %s FIX  %s  ver %s", gps_fix_name(), gpsd_state == GPSD_RUN ? "running" : "stopped", gpsd_version);
    else put(0, C_YELLOW, "GPS NO FIX  %s  ver %s", gpsd_state == GPSD_RUN ? "searching" : "stopped", gpsd_version);
    if (gps.have_tod && gps.have_date) put(1, why ? C_YELLOW : C_WHITE, "UTC %04d-%02d-%02d %02d:%02d:%02d %s", gps.year, gps.mon, gps.day, gps.hh, gps.mm, gps.ss, why ? "not valid" : "valid");
    else if (gps.have_tod) put(1, C_YELLOW, "UTC ----/--/-- %02d:%02d:%02d not valid", gps.hh, gps.mm, gps.ss);
    else put(1, C_GREY, "UTC --");
    if (gps.pos_valid) {
        fmt_pos(a, sizeof a, gps.lat_e7, 'N', 'S'); fmt_pos(b, sizeof b, gps.lon_e7, 'E', 'W'); gps_locator(gps.lat_e7, gps.lon_e7, c);
        put(2, C_WHITE, "Lat %s  Lon %s", a, b);
        if (gps.alt_valid) put(3, C_CYAN, "Loc %s  Alt %s%d.%d m", c, gps.alt_dm < 0 ? "-" : "", (gps.alt_dm < 0 ? -gps.alt_dm : gps.alt_dm) / 10, (gps.alt_dm < 0 ? -gps.alt_dm : gps.alt_dm) % 10);
        else put(3, C_CYAN, "Loc %s  Alt --", c);
    } else { put(2, C_GREY, "Lat --  Lon --"); put(3, C_GREY, "Loc --  Alt --"); }
    if (gps.sog_valid) put(4, C_WHITE, "Spd %u.%u kn %u.%u km/h  Crs %u.%u", gps.speed_ckn / 100u, gps.speed_ckn / 10u % 10u, gps.speed_ckmh / 100u, gps.speed_ckmh / 10u % 10u,
                           gps.course_cdeg / 100u, gps.course_cdeg / 10u % 10u);
    else put(4, C_GREY, "Spd --  Crs --");
    if (gps.hdop == GPS_NONE16) put(5, C_WHITE, "Sat %d used / %d in view  HDOP --", gps.used_gga, gps.n_sat);
    else put(5, C_WHITE, "Sat %d used / %d in view  HDOP %u.%u", gps.used_gga, gps.n_sat, gps.hdop / 100u, gps.hdop / 10u % 10u);
    put(6, C_GREY, "RTC auto %s  Log %s", gps_rtc_auto ? "on" : "off", m_gps_log_active() ? "on" : "off");
    put(7, C_GREY, "%s", m_gps_psave_text(c, sizeof c));
    bars();
    fresh = 0;
}

void m_gps_page_draw(void) { fresh = 1; }       /* ui_redraw: the whole page again at the next poll */

void m_gps_page_poll(void)
{
    uint32_t t = ms_now();
    int want = ui_lcd_ok && !ui_hold && ui_page == ui_gps_page();
    if (!want) {
        if (!gpg_active) return;
        gpg_active = 0;
        if (started && gpsd_state != GPSD_OFF && !m_gps_log_active()) {
            if (gpsd_state == GPSD_SLEEP) gpsd_state = GPSD_OFF; else m_gps_stop_off(0);
            log_printf("gps: page left, receiver off");
        }
        return;
    }
    if (!gpg_active) { gpg_active = 1; fresh = 1; started = 0; tried = 0; failed = 0; gpsd_user_off = 0; }
    if (gpsd_state == GPSD_OFF && !gpsd_user_off && (!tried || t - t_try >= (failed ? 15000u : 1000u))) {
        tried = 1;
        put(0, C_YELLOW, "GPS starting the receiver ...");
        failed = m_gps_start(GPS_START_HOT, 0) != 0;
        if (!failed) started = 1;
        t_try = ms_now(); fresh = 1;
    }
    if (fresh || t - t_draw >= 250u) { t_draw = t; draw(); }
}
