/* open705 product firmware - auto power-off and backlight timer (20261222v94, owner request 2026-12-22).
 *
 * Two stored settings, both OFF by default (nothing changes for anyone who does not choose them), MENU > System > Auto power off and
 * MENU > Display > Backlight timer:
 *   apo      0 (OFF) | 30 | 60 | 90 | 120 minutes - ICOM's own list (SET > Function > Auto Power OFF: the strings 30min / 60min / 90min / 120min
 *            of the stock menu table, main/diag RE notes strings_xref 0x2035868c..0x20358684; stock has no 15 min step there)
 *   bltimer  0 (OFF) | 15 | 30 | 60 | 180 | 300 seconds of no operator activity, then the LCD backlight dims to level 1 (the lowest the sub-CPU
 *            takes: level 0 would be dark); the level before comes back (rad_bl) at the first activity
 * Keys "apo" (short code Ap) and "bltimer" (Bb), stored like the other menu keys (compact text, the default omitted: eepcfg_keys.h).
 *
 * ACTIVITY, the one rule for both timers (decided here, 20261222v94):
 *   - every panel key edge, POWER, the three PTT inputs (mic, headset, SEND jack), every knob delta, every touch sample, every CW paddle
 *     event: operator activity (restarts both timers and wakes a dimmed screen);
 *   - a transmission (rad_tx_st armed or on, from EV_TX_STATE - the PTT of the screen, the CAT / API, a decoder's TX, CW break-in all
 *     end up there): activity for both timers (a dimmed screen is lit for it);
 *   - a client that CHANGES the radio's state (CI-V / the API / the console: frequency, mode, filter, MUTE, P.AMP, ATT, NB, NR, AGC, the
 *     VFO bits, AF / RF / SQL as EV_STATE reports them): activity for the POWER-OFF timer only (a rack radio under CAT control must not
 *     switch itself off, but it should not light its screen either); a client that only reads (polling, SETTINGS_GET) is nothing;
 *   - while an APRS / D-PRS beacon is configured to go out by itself (MENU > APRS on, TX on, interval or smart beaconing) or a frame is
 *     queued: the radio is busy, never switched off by the timer (it counts from the moment the beacon is switched off). The screen
 *     still dims.
 * WAKE: the first key / touch / knob turn on a dimmed screen lights it and does NOT act (it is swallowed up to its release; a knob turn
 * 400 ms): the operator sees nothing while it is dark, so the first touch must not press a button he cannot see. Exceptions that always
 * act: the PTT keys (mic, headset, SEND - a transmission is never delayed by a dark screen), the CW paddle, POWER held 2 s (power off).
 * The timers start with the home screen (the splash / start screen is never dimmed, the charge-only screen neither).
 *
 * POWER-OFF: 60 s before the end the screen is lit and the message line counts down "Auto power off in 60 s - touch to cancel" (any
 * activity cancels it, and then the timer starts again from that moment); at the end the SAME path as the POWER key held 2 s:
 * O705_MSG_POWER_OFF -> the RT-core's power_off() (operating state + settings flushed, a transmission given back first, deep standby).
 * Never while transmitting (above). No beep: the API's BEEP is not implemented in this firmware (o705api.h, h_notimpl). */
#include "ui.h"
#include "map.h"

#define IDLE_DIM_LEVEL   1                  /* the backlight level of a dimmed screen (rad_backlight: 1..100) */
#define IDLE_WARN_MS     60000u             /* the warning lead */
#define IDLE_KNOB_EAT_MS 400u               /* a knob turned this long after the wake is part of the wake gesture */

int idle_apo_min, idle_bl_s;                /* the stored settings (menu.c: apo / bltimer) */
static int ovr_apo_s, ovr_bl_s;             /* console `idle apo|bl <s>`: RAM-only overrides in seconds (bench test), 0 = none */
uint32_t idle_t_act, idle_t_busy;           /* ms_now() of the last operator activity / of the last moment the radio was busy (TX, beacon) */
int idle_dimmed, idle_warn;                 /* the screen is dimmed / the power-off warning is showing */
uint32_t idle_eaten, idle_poweroffs;        /* wake events swallowed / power-off requests sent (tests) */
static uint32_t t_say, t_knob_eat;
static uint8_t knob_eat;                    /* a knob turn woke the screen at t_knob_eat (v97: was "t_knob_eat = now | 1", which made now - t = -1 on an even ms: the waking turn tuned) */
static uint16_t eat_keys;                   /* panel keys whose press woke the screen (their HOLD / RELEASE do nothing) */
static uint8_t eat_touch, touch_dn, started, off_sent;

static void bl_cmd(int level)
{
    struct o705_set_u8 v = { (uint8_t)level, { 0, 0, 0 } };
    app_cmd(O705_MSG_BACKLIGHT, &v, sizeof v, 0);
}
static void wake(void)
{
    if (!idle_dimmed) return;
    idle_dimmed = 0;
    bl_cmd(rad_bl);
    log_printf("idle: backlight back to %d %%", rad_bl);
}
void idle_bl_lit(void) { idle_dimmed = 0; }  /* rad_backlight() just sent a lit level: nothing dimmed any more */
static int starts(const char *s, const char *p) { while (*p) if (*s++ != *p++) return 0; return 1; }
static void cancel_warn(void)
{
    if (!idle_warn) return;
    idle_warn = 0;
    if (starts(rad_msg, "Auto power off in ")) { rad_msg[0] = 0; rad_ui_mark(); }
    log_printf("idle: auto power off cancelled");
}
static void note(void)                      /* operator activity */
{
    idle_t_act = ms_now();
    cancel_warn();
}
void idle_note_remote(void)                 /* a client changed the radio's state: the power-off timer only */
{
    if (!started) return;
    idle_t_busy = ms_now();
    cancel_warn();
}

int idle_key(const struct o705_key *k)      /* 1 = the event woke a dimmed screen: swallow it */
{
    int ptt = k->code == O705_KEY_MICPTT || k->code == O705_KEY_BTPTT || k->code == O705_KEY_SEND;
    int panel = k->code >= O705_KEY_PANEL && k->code < O705_KEY_PANEL + 16u;
    uint16_t m = panel ? (uint16_t)(1u << (k->code - O705_KEY_PANEL)) : 0;
    int swallow = 0;
    if (!started) return 0;
    if (panel && (eat_keys & m)) {          /* the rest of a press that woke the screen */
        if (k->action == O705_KEY_RELEASE) eat_keys &= (uint16_t)~m;
        idle_eaten++; note();
        return 1;
    }
    if (idle_dimmed) {
        if (!ptt && !(k->code == O705_KEY_POWER && k->action == O705_KEY_HOLD)) {
            swallow = 1; idle_eaten++;
            if (panel && k->action != O705_KEY_RELEASE) eat_keys |= m;
        }
        wake();
    }
    note();
    return swallow;
}
int idle_touch(const struct o705_touch *e)  /* 1 = swallow */
{
    if (!started) return 0;
    if (e->down) {
        if (!touch_dn) {                    /* the first sample of a touch */
            touch_dn = 1;
            if (idle_dimmed) { eat_touch = 1; wake(); }
        }
        note();
        if (eat_touch) { idle_eaten++; return 1; }
        return 0;
    }
    touch_dn = 0;
    if (eat_touch) { eat_touch = 0; idle_eaten++; note(); return 1; }
    note();
    return 0;
}
int idle_knob(const struct o705_knob *k)    /* 1 = swallow */
{
    uint32_t now = ms_now();
    (void)k;
    if (!started) return 0;
    if (idle_dimmed) { t_knob_eat = now; knob_eat = 1; wake(); }
    note();
    if (knob_eat && now - t_knob_eat < IDLE_KNOB_EAT_MS) { idle_eaten++; return 1; }
    knob_eat = 0;
    return 0;
}
void idle_cw(void) { if (started) { if (idle_dimmed) wake(); note(); } }   /* a paddle always keys: wake, never swallow */

int aprs_beacon_armed(void); int aprs_txa_busy(void);   /* aprs.c */
static int busy_now(void) { return aprs_beacon_armed() || aprs_txa_busy(); }

static uint32_t apo_limit_ms(void) { return ovr_apo_s ? (uint32_t)ovr_apo_s * 1000u : (uint32_t)idle_apo_min * 60000u; }
static uint32_t bl_limit_ms(void) { return ovr_bl_s ? (uint32_t)ovr_bl_s * 1000u : (uint32_t)idle_bl_s * 1000u; }

void idle_poll(uint32_t now)                /* app_poll, once the home screen is up */
{
    uint32_t bl = bl_limit_ms(), lim = apo_limit_ms(), base, idle;
    if (!started) { started = 1; idle_t_act = idle_t_busy = now; return; }
    if (off_sent) return;
    if (rad_tx_st != 0) {                   /* transmitting / armed: activity for both, the screen lit */
        idle_t_act = idle_t_busy = now;
        wake(); cancel_warn();
    } else if (busy_now()) idle_t_busy = now;
    if (!bl) wake();                        /* the timer switched off while dimmed (console `idle off`) */
    else if (!idle_dimmed && !idle_warn && now - idle_t_act >= bl) {
        idle_dimmed = 1; bl_cmd(IDLE_DIM_LEVEL);
        log_printf("idle: backlight dimmed after %u s without operator activity", bl / 1000u);
    }
    if (!lim) { cancel_warn(); return; }
    base = (int32_t)(idle_t_busy - idle_t_act) > 0 ? idle_t_busy : idle_t_act;
    idle = now - base;
    if (idle >= lim) {
        off_sent = 1; idle_poweroffs++;
        if (ovr_apo_s) log_printf("idle: auto power off after %d s without operator activity (console override)", ovr_apo_s);
        else log_printf("idle: auto power off after %d min without operator activity", idle_apo_min);
        rad_say("Auto power off");
        app_cmd(O705_MSG_POWER_OFF, 0, 0, 0);
        return;
    }
    if (lim - idle <= IDLE_WARN_MS) {
        if (!idle_warn) { idle_warn = 1; t_say = 0; wake(); log_printf("idle: auto power off in %u s unless the operator acts", (lim - idle + 999u) / 1000u); }
        if (!t_say || now - t_say >= 1000u) {
            t_say = ms_stamp_of(now);
            snprintf_(rad_msg, sizeof rad_msg, "Auto power off in %u s - touch to cancel", (lim - idle + 999u) / 1000u);
            rad_msg_t = now; rad_ui_mark();
        }
    } else cancel_warn();
}

static int num(const char *s, int hi)       /* digits only, 1..hi: the value, else -1 */
{
    int x = 0, n = 0;
    if (!*s) return -1;
    for (; *s; s++) { if (*s < '0' || *s > '9' || ++n > 6) return -1; x = x * 10 + (*s - '0'); }
    return x <= hi ? x : -1;
}
static int word(const char *a, const char *w)    /* a starts with the word w, then end or space */
{
    int n = (int)strlen(w);
    return starts(a, w) && (a[n] == 0 || a[n] == ' ');
}
int idle_console(const char *a, char *o, int cap)   /* console `idle [bl <s> | apo <s> | off | wake]` */
{
    int x;
    while (*a == ' ') a++;
    if (word(a, "bl") && (x = num(a + 2 + (a[2] == ' '), 86400)) >= 0) { ovr_bl_s = x; if (!x) wake(); return snprintf_(o, cap, x ? "idle: backlight timer %d s (console override, RAM only)" : "idle: backlight timer override cleared", x); }
    if (word(a, "apo") && (x = num(a + 3 + (a[3] == ' '), 86400)) >= 0) { ovr_apo_s = x; if (!x) cancel_warn(); off_sent = 0; return snprintf_(o, cap, x ? "idle: auto power off %d s (console override, RAM only)" : "idle: auto power off override cleared", x); }
    if (word(a, "off")) { ovr_bl_s = ovr_apo_s = 0; cancel_warn(); return snprintf_(o, cap, "idle: overrides cleared"); }
    if (word(a, "wake")) { wake(); note(); return snprintf_(o, cap, "idle: awake (the operator activity stamp renewed)"); }
    if (*a) return snprintf_(o, cap, "idle: usage: idle [bl|apo <s>|off|wake]");
    {
        char p[40], b[40]; uint32_t now = ms_now();
        if (ovr_apo_s) snprintf_(p, sizeof p, "%d s (console override, RAM only)", ovr_apo_s); else if (idle_apo_min) snprintf_(p, sizeof p, "%d min", idle_apo_min); else snprintf_(p, sizeof p, "off");
        if (ovr_bl_s) snprintf_(b, sizeof b, "%d s (console override, RAM only)", ovr_bl_s); else if (idle_bl_s) snprintf_(b, sizeof b, "%d s", idle_bl_s); else snprintf_(b, sizeof b, "off");
        return snprintf_(o, cap, "idle: auto power off %s, backlight timer %s; operator idle %u s, screen %s%s, power-off requests %u, wake events swallowed %u",
                         p, b, started ? (now - idle_t_act) / 1000u : 0u, idle_dimmed ? "dimmed" : "lit", idle_warn ? ", warning showing" : "", idle_poweroffs, idle_eaten);
    }
}
