/* open705 bootloader - the menu.
 *
 * Shown whenever the bootloader does not hand over to firmware-main. Three ways to use it, all of
 * which run the SAME command through cmd_action() (and every selection is logged):
 *   touch screen   large buttons; the touch controller IC41 is read with the code of the panel probe
 *                  (main/probes/panel/touch.c: bit-banged on port 3, stock DEFAULT calibration - the per-radio
 *                  values in the EEPROM are not read, so the buttons are large and far apart, and the
 *                  dangerous YES is not where the button that opened the question was)
 *   POWER key      short press (< 0.8 s) = next item; hold >= 1.5 s (LED goes dark) and release = select;
 *                  hold >= 6 s (LED flickers) and release = reboot
 *   USB console / \OPEN705\CMD.TXT:  `menu` (list), `menu <n>`, `menu next`, `menu select`, `menu yes`, `menu no`
 *                  - or simply the item's own command
 * Works without the screen (sub-CPU silent = no backlight): the LED shows the selected item as
 * N flashes + pause, "confirm?" as long-on, and the result as the status code. */
#include "svc.h"
#include "../../probes/panel/touch.c"

struct item { const char *label, *cmd, *what; int confirm; };
static const struct item items[] = {
    {"Start firmware",   "boot force",                             "start firmware-main", 0},
    {"Install open705",  "recovery",                               "install the open705 firmware package \\recovery.dat (the bootloader stays)", 0},
    {"Restore ICOM",     "restoreicom /recovery.dat YES-RESTORE-ICOM", "put ICOM's firmware back from \\recovery.dat (REMOVES open705: bootloader + firmware-main)", 1},
    {"Check recovery",   "recovery dryrun",                        "verify \\recovery.dat, write nothing", 0},
    {"Info",             "info",                                   "status", 0},
    {"Reboot",           "reboot",                                 "restart the radio", 0},
};
#define NITEM ((int)(sizeof items / sizeof items[0]))

int menu_active;
extern int last_op_failed;
void boot_screen(const char *next);

static int sel, confirm = -1, key_ignore, nav_led;
static uint32_t confirm_t, nav_t, down_t;
static int key_was;
enum { V_MENU, V_CONFIRM, V_RESULT };
static int view;

/* ---- output of the last action, for the screen ---- */
#define OUT_LINES 22
#define OUT_COLS  79
static char out[OUT_LINES][OUT_COLS + 1];
static int out_n;
void (*oprintf_hook)(const char *line);
static void out_hook(const char *line)
{
    if (out_n == OUT_LINES) { memmove(out[0], out[1], sizeof out[0] * (OUT_LINES - 1)); out_n--; }
    snprintf_(out[out_n++], OUT_COLS + 1, "%s", line);
}

/* ---- screen (bootloader 0.5: the palette and type of docs/ui_proposal/README.md, Nunito 14 / 19 px) ---- */
#define BTN_W 228
#define BTN_H 50
#define NO_X  40                /* confirm dialog: NO lies over the button that opened it, YES does not */
#define YES_X 260
#define YN_Y  130
#define YN_W  180
#define YN_H  70
static void btn_xy(int i, int *x, int *y) { *x = 8 + (i & 1) * 236; *y = 72 + (i >> 1) * 58; }
/* a rounded tile; selected = accent frame + accent text on the dark amber fill (never colour alone: the frame) */
static void tile(int x, int y, int w, int h, int hot, uint16_t fill)
{
    if (hot) { disp_rrect(x, y, w, h, UI_ACC); disp_rrect(x + 2, y + 2, w - 4, h - 4, UI_SELBG); }
    else disp_rrect(x, y, w, h, fill);
}
static void menu_button(int i, int hot)
{
    int x, y;
    char n[4];
    uint16_t bg = hot ? UI_SELBG : UI_SURF;
    btn_xy(i, &x, &y);
    tile(x, y, BTN_W, BTN_H, hot, UI_SURF);
    snprintf_(n, sizeof n, "%d", i + 1);
    disp_utext(BF_BIG, x + 16, y + 32, hot ? UI_ACC : UI_DIM, bg, n);
    disp_utext(BF_BIG, x + 40, y + 32, hot ? UI_ACC : UI_TEXT, bg, items[i].label);
}
static void yn_button(int x, const char *label, int hot, uint16_t fill, uint16_t fg)
{
    tile(x, YN_Y, YN_W, YN_H, hot, fill);
    disp_utext(BF_BIG, x + (YN_W - disp_uwidth(BF_BIG, label)) / 2, YN_Y + 42, fg, hot ? UI_SELBG : fill, label);
}
static const char *rec_short(void)
{
    int k = recovery_kind();
    return k == REC_FWM ? "open705 package" : k == REC_ICOM ? "ICOM firmware" : k == REC_UNKNOWN ? "unknown file" : "none";
}

/* ---- touch screen ---- */
static int touch_on, t_wait, t_n, t_x, t_y;
static uint32_t t_guard;
void menu_touch_off(void) { if (touch_on) { touch_close(); touch_on = 0; } }
static void touch_start(void)
{
    if (touch_on || !menu_active || !disp_is_on()) return;
    touch_open(); touch_on = 1; t_wait = 1; t_n = 0;
}
static int inside(int x, int y, int bx, int by, int w, int h) { return x >= bx && x < bx + w && y >= by && y < by + h; }

void menu_redraw(void)
{
    char b[80];
    if (!disp_is_on()) return;
    touch_start();
    if (!menu_active) { boot_screen(""); return; }
    disp_rect(0, 0, 480, 272, UI_BG);
    if (view == V_CONFIRM && confirm >= 0) {
        disp_ucentre(BF_BIG, 40, UI_ALARM, UI_BG, "Restore ICOM firmware?");
        disp_ucentre(BF_LABEL, 72, UI_TEXT, UI_BG, "This replaces the open705 bootloader and firmware");
        disp_ucentre(BF_LABEL, 92, UI_TEXT, UI_BG, "with ICOM's firmware from \\recovery.dat on the card.");
        disp_ucentre(BF_LABEL, 112, UI_DIM, UI_BG, "Keep the power on until the radio restarts.");
        yn_button(NO_X, "NO", 1, UI_SURF, UI_ACC);
        yn_button(YES_X, "YES", 0, UI_ALARM, UI_BG);
        disp_ucentre(BF_LABEL, 262, UI_DIM, UI_BG, "POWER: press = NO, hold = YES");
        return;
    }
    if (view == V_RESULT) {
        for (int i = 0; i < out_n; i++) disp_text(4, 4 + i * 11, 1, !strncmp(out[i], "ERR", 3) ? UI_ALARM : !strncmp(out[i], "OK", 2) ? UI_ACC : UI_TEXT, out[i]);
        disp_ucentre(BF_LABEL, 264, UI_DIM, UI_BG, "tap = back to the menu, POWER = next item");
        return;
    }
    disp_utext(BF_BIG, 12, 28, UI_TEXT, UI_BG, "open705");
    disp_utext(BF_LABEL, 468 - disp_uwidth(BF_LABEL, BL_VERSION_STR), 28, UI_DIM, UI_BG, BL_VERSION_STR);
    if (last_op_failed) disp_utext(BF_LABEL, 12, 54, UI_ALARM, UI_BG, "The last operation failed - see 5 Info.");
    else {
        snprintf_(b, sizeof b, "firmware %s", fwm_state_text());
        disp_utext(BF_LABEL, 12, 54, fwm_state == FWM_OK ? UI_DIM : UI_ALARM, UI_BG, b);
        snprintf_(b, sizeof b, "recovery.dat: %s", rec_short());
        disp_utext(BF_LABEL, 468 - disp_uwidth(BF_LABEL, b), 54, UI_DIM, UI_BG, b);
    }
    disp_rect(12, 63, 456, 1, UI_LINE);
    for (int i = 0; i < NITEM; i++) menu_button(i, i == sel);
    disp_ucentre(BF_LABEL, 262, UI_DIM, UI_BG, "tap a button, or POWER: press = next, hold = select");
}

/* ---- actions ---- */
static void led_nav(void)
{
    nav_t = ms_now(); nav_led = 1;
    if (confirm >= 0) led_mode(LM_CONFIRM, 0); else led_mode(LM_ITEM, sel + 1);
}
static void run_item(int i)
{
    int r;
    confirm = -1;
    out_n = 0; oprintf_hook = out_hook;
    log_printf("menu: item %d selected: %s", i + 1, items[i].what);
    if (disp_is_on()) { disp_rect(0, 242, 480, 30, UI_BG); disp_ucentre(BF_BIG, 264, UI_ACC, UI_BG, "working ..."); }
    r = cmd_action(items[i].cmd);
    oprintf_hook = 0;
    last_op_failed = r != 0;
    view = V_RESULT;
    key_ignore = 1;
    led_mode(LM_CODE, 0); nav_led = 0;
    menu_redraw();
}
static void activate(int i)
{
    sel = i;
    if (items[i].confirm) {
        confirm = i; confirm_t = ms_now(); view = V_CONFIRM;
        t_guard = confirm_t + 700u;                 /* the touch that opened the question cannot answer it */
        log_printf("menu: item %d (%s) needs a confirmation: `menu yes` / hold POWER 1.5 s / touch YES; anything else cancels", i + 1, items[i].label);
        led_nav(); menu_redraw();
        return;
    }
    run_item(i);
}
static void answer(int yes)
{
    int i = confirm;
    if (i < 0) return;
    confirm = -1; view = V_MENU;
    if (yes) { log_printf("menu: confirmed"); run_item(i); return; }
    log_printf("menu: cancelled - nothing done");
    led_nav(); menu_redraw();
}
static void next(void)
{
    if (view == V_RESULT) view = V_MENU;            /* the result page goes away, and the press counts */
    if (confirm >= 0) { answer(0); return; }
    sel = (sel + 1) % NITEM;
    log_printf("menu: item %d: %s", sel + 1, items[sel].label);
    led_nav(); menu_redraw();
}
static void select_(void)
{
    if (view == V_RESULT) view = V_MENU;
    if (confirm >= 0) { answer(1); return; }
    activate(sel);
}

void menu_enter(const char *why)
{
    menu_active = 1; view = V_MENU; confirm = -1;
    key_ignore = 1;                                 /* a press that is still down belongs to whatever came before */
    led_mode(LM_CODE, 0);
    log_printf("menu: staying in the bootloader (%s). Items: 1 Start firmware-main, 2 Install open705 firmware (recovery.dat), 3 Restore ICOM (recovery.dat, removes open705), 4 Check recovery.dat, 5 Info, 6 Reboot", why);
    log_printf("menu: POWER short press = next item, hold 1.5 s = select, hold 6 s = reboot; console: menu <n>");
    menu_redraw();
}

static void touch_hit(int x, int y)
{
    if (view == V_RESULT) { log_printf("menu: touch at %d,%d: back to the menu", x, y); view = V_MENU; menu_redraw(); return; }
    if (view == V_CONFIRM) {
        if (inside(x, y, YES_X, YN_Y, YN_W, YN_H)) { log_printf("menu: touch at %d,%d: YES", x, y); answer(1); }
        else if (inside(x, y, NO_X, YN_Y, YN_W, YN_H)) { log_printf("menu: touch at %d,%d: NO", x, y); answer(0); }
        return;
    }
    for (int i = 0; i < NITEM; i++) {
        int bx, by;
        btn_xy(i, &bx, &by);
        if (inside(x, y, bx, by, BTN_W, BTN_H)) { log_printf("menu: touch at %d,%d: item %d", x, y, i + 1); activate(i); return; }
    }
}

/* one sample per 10 ms tick; a touch counts when 3 samples in a row lie within 12 pixels, and only once
 * until the pen is lifted */
static void touch_poll(uint32_t t)
{
    uint16_t rx, ry; int x, y;
    if (!touch_on) return;
    if (!touch_pen()) { t_n = 0; if (t_wait) { t_wait = 0; if ((int32_t)(t_guard - t) < 150) t_guard = t + 150u; } return; }
    if (t_wait || (int32_t)(t - t_guard) < 0) return;
    if (touch_read(&rx, &ry)) { t_n = 0; return; }
    touch_to_screen(rx, ry, &x, &y);
    if (t_n && (x - t_x > 12 || t_x - x > 12 || y - t_y > 12 || t_y - y > 12)) t_n = 0;
    t_x = x; t_y = y;
    if (++t_n < 3) return;
    t_n = 0; t_wait = 1;
    touch_hit(x, y);
}

/* POWER key in the menu. Sampled here only (main loop), so nothing can be selected while an operation runs. */
void menu_poll(void)
{
    static uint32_t last;
    uint32_t t = ms_now();
    int key;
    if (!menu_active || op_inhibit || t - last < 10) return;
    key = pwrk_pressed();
    if (t - last > 250 && key) key_ignore = 1;      /* the main loop was busy (a command ran): a press that began meanwhile is not a menu action */
    last = t;
    touch_poll(t);
    if (key_ignore) { if (!key) { key_ignore = 0; key_was = 0; } led_key_override = -1; return; }
    if (key && !key_was) { down_t = t; key_was = 1; }
    if (key) {
        uint32_t d = t - down_t;
        led_key_override = d >= 6000 ? (int)((t / 50) & 1) : d >= 1500 ? 0 : 1;
    } else if (key_was) {
        uint32_t d = t - down_t;
        key_was = 0; led_key_override = -1; key_long_fired = 0;
        if (d >= 6000) { log_printf("menu: POWER held 6 s: reboot"); cmd_action("reboot"); }
        else if (d >= 1500) select_();
        else if (d < 800) next();
        else log_printf("menu: POWER press of %u ms ignored (short < 800 ms = next, hold >= 1500 ms = select)", d);
    }
    t = ms_now();                                   /* an action above may have taken long */
    if (confirm >= 0 && (int32_t)(t - confirm_t) > 20000) { log_printf("menu: no confirmation within 20 s"); answer(0); }
    if (nav_led && confirm < 0 && (int32_t)(t - nav_t) > 30000) { nav_led = 0; led_mode(LM_CODE, 0); }
}

/* `menu` | `menu <n>` | `menu next` | `menu select` | `menu yes` | `menu no` */
int menu_cmd(int argc, char **argv)
{
    uint32_t n;
    if (!menu_active) { oprintf("ERR the menu is not active (the bootloader is still starting)"); return -1; }
    if (argc == 1) {
        for (int i = 0; i < NITEM; i++) oprintf("%c %d %-18s %s   [%s]", i == sel ? '>' : ' ', i + 1, items[i].label, items[i].what, items[i].cmd);
        if (confirm >= 0) oprintf("waiting for the confirmation of item %d: menu yes | menu no", confirm + 1);
        oprintf("OK");
        return 0;
    }
    if (argc != 2) { oprintf("ERR menu | menu <1..%d> | next | select | yes | no", NITEM); return -1; }
    if (streq(argv[1], "next")) { next(); oprintf("OK item %d %s", sel + 1, items[sel].label); return 0; }
    if (streq(argv[1], "yes")) { if (confirm < 0) { oprintf("ERR nothing is waiting for a confirmation"); return -1; } answer(1); return last_op_failed ? -1 : 0; }
    if (streq(argv[1], "no")) { if (confirm < 0) { oprintf("ERR nothing is waiting for a confirmation"); return -1; } answer(0); oprintf("OK cancelled"); return 0; }
    if (streq(argv[1], "select")) n = (uint32_t)sel + 1;
    else if (parse_u32(argv[1], &n) || n < 1 || n > (uint32_t)NITEM) { oprintf("ERR menu | menu <1..%d> | next | select | yes | no", NITEM); return -1; }
    if (view == V_RESULT) view = V_MENU;
    if (confirm >= 0) { confirm = -1; view = V_MENU; }
    activate((int)n - 1);
    if (confirm >= 0) { oprintf("OK item %d %s: confirm with `menu yes` (cancel: `menu no`)", confirm + 1, items[confirm].label); return 0; }
    return last_op_failed ? -1 : 0;
}
