/* open705 product firmware - the application's start and event loop (M1.5): boot splash, charge-only screen, the command queue in
 * front of the command ring, the event dispatcher, and the start of the receiver after confirm() (PRODUCT_FW_PLAN 4.1 steps 7-8).
 * Everything it shows comes from events, everything it changes goes out as a command; the screens are the layout UI (ui.h). */
#include "ui.h"
#include "map.h"                                   /* 20261218: APRS (aprs.c) */

struct app_model app_m = { .rx_status = -1 };
int app_home_shown;

/* ---- the command queue: a pass may want more commands than the ring has slots (16; the menu's commit alone is 35) */
#define NQ 112                              /* (M4: + 14 WLAN / Bluetooth keys asked for at start; 20261219 v58: + 8 PMR / FM tone keys - 96 dropped the last 5, the operating state among them) */
static struct { uint16_t type, n; uint32_t *seq_out; uint8_t p[O705_PAYLOAD_MAX]; } q[NQ];
static int q_head, q_n;
uint32_t app_cmd_drops, app_cmd_sent;
int app_cmd(uint16_t type, const void *payload, uint16_t n, uint32_t *seq_out)
{
    int i;
    if (n > O705_PAYLOAD_MAX) return -1;
    if (q_n == NQ) { app_cmd_drops++; log_printf("app: command queue full: %04x dropped", type); return -1; }
    i = (q_head + q_n) % NQ;
    q[i].type = type; q[i].n = n; q[i].seq_out = seq_out;
    if (seq_out) *seq_out = 0;
    for (uint16_t k = 0; k < n; k++) q[i].p[k] = ((const uint8_t *)payload)[k];
    q_n++;
    app_cmd_flush();
    return 0;
}
void app_cmd_flush(void)
{
    while (q_n) {
        uint32_t s = api_cmd(q[q_head].type, q[q_head].p, q[q_head].n);
        if (!s) return;                                             /* ring full: the rest after the RT-core's next pass */
        if (q[q_head].seq_out) *q[q_head].seq_out = s;
        app_cmd_sent++;
        q_head = (q_head + 1) % NQ; q_n--;
    }
}

/* ---- start screens (drawn with the UI's fonts into the canvas, shown with LCD_FLIP) */
static const char *release(void)                           /* "YYYYMMDDvNN" out of "fw YYYYMMDDvNN <id>" */
{
    static char r[16];
    int i = 0;
    if (!app_m.have_hello) return "";
    for (const char *p = app_m.build + 3; *p && *p != ' ' && i < 15; p++) r[i++] = *p;
    r[i] = 0;
    return r;
}
static void ensure_ui(void) { if (!ui_scr[0].n) ui_load(); }
void settings_defaults(void) { }            /* (the application's defaults are its variables' initial values: radio.c, view.c, menu.c) */

void app_init(void)
{
    struct o705_hello h = { O705API_VERSION, 0, "app" };
    app_cmd(O705_MSG_HELLO, &h, sizeof h, 0);               /* (the settings are asked for at the first EV_BOOT: the store is read by then) */
    app_cmd(O705_MSG_CAPS_GET, 0, 0, 0);
}
/* The splash = the start screen shared with the bootloader (20261220v77, owner request 2026-12-20; layout spec tools/splashgen.py,
 * main/common/splash.h): rows 0..149 logo "open705" + project link + accent rule, drawn ONLY by splash_draw_region() - the
 * bootloader's boot screen draws the same region with the same function, so the operator sees one picture from power-on until the
 * receiver runs (emu/splash/test_splash.py: the region of both emulator screenshots pixel-identical). Below it, in the shared
 * palette and in the fonts the bootloader's info lines use (F_BIG / F_LABEL = its BF_BIG / BF_LABEL): the firmware line in the
 * bootloader's form ("firmware" + the .fwm header's version text) and the progress line. Independent of the theme (ui_pal). */
#include "splash.h"                         /* main/common (the Makefile allows it in app/: data + drawing into the canvas, no registers) */
#include "rade.h"
_Static_assert(O705_LCD_W == SPLASH_W && O705_LCD_H == SPLASH_H, "the shared start screen is 480 x 272");
#ifndef FW_VERSION
#define FW_VERSION "unversioned"
#endif
#ifndef FW_BUILD_ID
#define FW_BUILD_ID "unknown"
#endif
static char splash_said[41];                /* the splash's progress line as shown (tests read it) */
void app_splash(const char *step)
{
    static int drawn;
    static const char fwline[] = "firmware fw " FW_VERSION " " FW_BUILD_ID;
    ensure_ui();
    if (step != splash_said) snprintf_(splash_said, sizeof splash_said, "%s", step);
    if (!drawn) splash_draw_region(gfx_fb);
    gfx_rect(0, SPLASH_REGION_H, LCD_W, LCD_H - SPLASH_REGION_H, SPLASH_BG);
    uf_text(F_BIG, (LCD_W - uf_width(F_BIG, fwline)) / 2, SPLASH_STATUS_BASE, SPLASH_TEXT, SPLASH_BG, fwline);
    uf_text(F_LABEL, (LCD_W - uf_width(F_LABEL, splash_said)) / 2, SPLASH_STEP_BASE, SPLASH_ACC, SPLASH_BG, splash_said);
    if (!drawn) gfx_present(0, 0, LCD_W, LCD_H);
    else gfx_present(0, SPLASH_REGION_H, LCD_W, LCD_H - SPLASH_REGION_H);
    drawn = 1;
    app_cmd_flush(); gfx_flush();
}
void app_charge_screen(const char *wake)
{
    char l[64];
    ensure_ui();
    app_m.charge = 1;
    gfx_fill(ui_pal[K_BG]);
    uf_text(F_BIG, 12, 30, ui_pal[K_ACCENT], UF_BLEND, "open705 - charge-only start");
    snprintf_(l, sizeof l, "Woken by %s (not by POWER).", wake);
    uf_text(F_LABEL, 12, 70, ui_pal[K_TEXT], UF_BLEND, l);
    uf_text(F_LABEL, 12, 100, ui_pal[K_DIM], UF_BLEND, "Charging while off is not in this build: nothing is switched on.");
    uf_text(F_LABEL, 12, 140, ui_pal[K_TEXT], UF_BLEND, "Hold POWER 2 s to start the radio.");
    gfx_present(0, 0, LCD_W, LCD_H);
    app_cmd_flush(); gfx_flush();
}
void app_home_draw(void)
{
    ensure_ui();
    ui_go(ui_home);
    rad_ui_fresh();
    rad_ui_draw(ms_now());
    app_home_shown = 1;
    app_cmd_flush(); gfx_flush();
}

/* ---- the start (owner 2026-12-15): the splash stays, with its progress line, until the receiver is up; then the home screen.
 * The home screen comes after: the receiver RUNNING / HELD (EV_STATE), or its start failed (RX_START refused, EV_STATE FAILED),
 * or APP_SPLASH_MAX_MS of main-loop life without either (the operator is never left on the splash). Every message said meanwhile
 * (rad_say) is the splash's progress line and stays the home screen's message line for its 5 s from the moment it is shown. While
 * the splash is up only the POWER key acts (hold = power off); panel keys, knobs and touches have nothing visible to act on. */
#define APP_SPLASH_MAX_MS 20000u
int app_home_why;                           /* why the home screen came: 0 not yet, 1 receiver running, 2 start failed, 3 timeout (tests) */
uint32_t app_home_ms;                       /* ms of main-loop life when the home screen came (tests, log) */
static void splash_poll(void)
{
    static uint32_t t0; static int t0_set;   /* (the first pass of the main loop: the application sees no main.c symbol) */
    uint32_t t = ms_now(), up;
    if (!t0_set) { t0 = t; t0_set = 1; }
    up = t - t0;
    int why = rad_on ? 1
            : (app_m.rx_status > 0 || (app_m.have_state && app_m.st.rx == O705_RX_FAILED)) ? 2
            : up >= APP_SPLASH_MAX_MS ? 3 : 0;
    if (why == 3) rad_say("receiver not running after %u s", APP_SPLASH_MAX_MS / 1000u);
    if (!why) {
        if (rad_msg[0] && !streq(rad_msg, splash_said)) app_splash(rad_msg);
        return;
    }
    if (rad_msg[0]) rad_msg_t = t;           /* (the last message: on the home screen for its 5 s) */
    app_home_why = why; app_home_ms = up;
    /* (the line before the drawing: app_home_shown turns 1 inside app_home_draw, ahead of its flush - whoever sees the flag sees
     * the line too) */
    log_printf("app: home screen shown, %s (%u ms after main-loop start)", why == 1 ? "receiver running" : why == 2 ? "receiver start failed" : "receiver start timed out", up);
    app_home_draw();
}

/* ---- events */
static int rx_want;                         /* 20261218v25: the receiver to start once the operating state is read (rad_state_wait) */
static void start_rx(void)
{
    if (!app_home_shown) app_splash("receiver starting ...");   /* (its LCD_FLIP ahead of RX_START: shown before the start blocks) */
    rad_ui_start();
}
static void event(const uint8_t *m, int n)
{
    const struct o705_hdr *h = (const struct o705_hdr *)(const void *)m;
    const void *p = m + sizeof *h;
    int pn = n - (int)sizeof *h;
    app_m.events++;
    switch (h->type) {
    case O705_MSG_ACK:
        if (pn >= (int)sizeof(struct o705_ack)) { const struct o705_ack *a = p; app_m.acks++; radio_ack(a->seq, a->status, a->detail); }
        break;
    case O705_EV_HELLO:
        if (pn >= (int)sizeof(struct o705_hello)) {
            const struct o705_hello *e = p;
            for (int i = 0; i < 32; i++) app_m.build[i] = e->build[i];
            app_m.build[32] = 0; app_m.have_hello = 1;
            log_printf("app: RT-core %s, API %d.%d", app_m.build, e->api_version >> 8, e->api_version & 255);
            (void)release;
        }
        break;
    case O705_EV_CAPS:
        if (pn >= (int)sizeof(struct o705_caps)) { app_m.caps = *(const struct o705_caps *)p; app_m.have_caps = 1; radio_caps_event(&app_m.caps); }
        break;
    case O705_EV_BOOT:
        if (pn >= (int)sizeof(struct o705_boot)) {
            int was = app_m.have_boot ? app_m.boot.confirm_result : -100;
            app_m.boot = *(const struct o705_boot *)p; app_m.have_boot = 1; app_m.boots++;
            if (app_m.boots == 1) set_request_all();
            /* PRODUCT_FW_PLAN 4.1 steps 7-8: the RF bring-up starts after confirm(), so a failing RF chain never counts as a failed start */
            if (was == -100 && app_m.boot.confirm_result != -100 && !app_m.charge && !app_m.rx_seq) rx_want = 1;   /* (20261218v25: app_poll starts it once the stored state is in) */
        }
        break;
    case O705_EV_STATE:
        if (pn >= (int)sizeof(struct o705_state)) {
            app_m.st = *(const struct o705_state *)p; app_m.have_state = 1;
            if (pn >= (int)(sizeof(struct o705_state) + sizeof(struct o705_state_lv))) radio_levels_event((const struct o705_state_lv *)(p + sizeof(struct o705_state)));   /* 20261220 v70 */
            radio_state_event(&app_m.st);
        }
        break;
    case O705_EV_METER:
        if (pn >= (int)sizeof(struct o705_meter)) { app_m.mt = *(const struct o705_meter *)p; app_m.have_meter = 1; radio_meter_event(&app_m.mt); }
        break;
    case O705_EV_TX_STATE:                                          /* v12 */
        if (pn >= (int)sizeof(struct o705_tx_state)) radio_tx_event(p);
        break;
    case O705_EV_POWER:
        if (pn >= (int)sizeof(struct o705_power)) { app_m.pw = *(const struct o705_power *)p; app_m.have_power = 1; radio_power_event(&app_m.pw); }
        break;
    case O705_EV_FAULT:
        if (pn >= (int)sizeof(struct o705_fault)) {
            app_m.fault = *(const struct o705_fault *)p; app_m.have_fault = 1;
            if (app_m.fault.code == O705_FAULT_RX_RESTART) { static const char *const w[] = { "", "no scope frame", "IF-DSP reply flood", "scope word refused", "console" }; rad_say("RX restarted (%s)", app_m.fault.addr < 5 ? w[app_m.fault.addr] : "?"); }
            else rad_say("last start ended in fault %u", app_m.fault.code);
        }
        break;
    case O705_EV_SETTING:
        if (pn >= (int)sizeof(struct o705_setting)) { struct o705_setting s = *(const struct o705_setting *)p; s.kv[O705_SETTING_MAX - 1] = 0; set_load_key(s.kv); }
        break;
    case O705_EV_KEY:
        if (pn >= (int)sizeof(struct o705_key)) {
            const struct o705_key *k = p;
            app_m.keys++;
            if (app_m.charge) { if (k->code == O705_KEY_POWER && k->action == O705_KEY_HOLD) app_cmd(O705_MSG_REBOOT_BL, 0, 0, 0); }   /* charge-only: POWER held 2 s = start */
            else if (app_home_shown || k->code == O705_KEY_POWER) { if (!app_home_shown || !idle_key(k)) ui_key_event(k); }   /* (the splash: POWER only; 20261222v94: idle.c - the key that woke a dimmed screen only wakes it) */
        }
        break;
    case O705_EV_KNOB:
        if (pn >= (int)sizeof(struct o705_knob) && !app_m.charge && app_home_shown) { app_m.knobs++; if (!idle_knob(p)) ui_knob_event(p); }
        break;
    case O705_EV_TOUCH:
        if (pn >= (int)sizeof(struct o705_touch) && !app_m.charge && app_home_shown) { app_m.touches++; if (!idle_touch(p)) ui_touch_event(p); }
        break;
    case O705_EV_CW:
        if (pn >= (int)sizeof(struct o705_cw_ev)) { idle_cw(); ui_cw_event(p); }
        break;
    case O705_EV_GPS:                                               /* 20261218 (API 0.9 addition): my position (APRS, the map) */
        if (pn >= (int)sizeof(struct o705_gps)) aprs_gps_event(p);
        break;
    case O705_EV_STREAM_XRUN:
        break;                                                      /* (the scope draws the newest frame anyway) */
    }
}

static void events(void)
{
    uint8_t m[O705_MSG_MAX]; int n, k = 0;
    while (k++ < 64 && (n = api_event(m, sizeof m)) > 0) event(m, n);
}
void app_charge_poll(void) { events(); app_cmd_flush(); }
void app_poll(void)
{
    events();
    if (!rad_state_wait() && rx_want) { rx_want = 0; if (!app_m.rx_seq) start_rx(); }   /* 20261218v25: on the restored state (radio.c) */
    if (!app_home_shown) splash_poll();
    if (app_home_shown) { static uint32_t rade_seen; if (rade_seq != rade_seen) { rade_seen = rade_seq; rad_ui_mark(); } }   /* 20261224: MENU > System, the RADE rows */
    if (app_home_shown) { idle_poll(ms_now()); rad_ui_poll(ms_now()); set_poll(ms_now()); fdvw_poll(); pmr_poll(ms_now()); motion_poll(ms_now()); gnssv_poll(ms_now()); }   /* (20261220: the MOTION / GPS screens) */   /* (20261218: + the PMR scan)   /* (20261218: fdvw_poll - FreeDV's TX state, fdview.c) */
    aprs_poll(ms_now());                                            /* 20261218: APRS / D-PRS (aprs.c) */
    app_cmd_flush();
    gfx_flush();
}
