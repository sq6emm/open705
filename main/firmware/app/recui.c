/* open705 product firmware - the tape recorder's operator side (GitHub issue 7; the recorder itself is the RT-core's rtcore/rec.c). GPL-3.
 * Thumb-2 (main/firmware/Makefile). Everything goes through the RT-core's keys (SETTINGS_PUT / GET, docs/API.md 34):
 *   MENU > Audio > Recorder: Record (tap: start / stop; also in the QUICK list), Status (recstat), Record TX (rectx, stored there),
 *   Split files (recsplit: off / 10 / 30 / 60 min, stored there), Recordings (the list screen: the newest 12 of \OPEN705\REC, a tap
 *   plays one - the receiver muted meanwhile - a tap on the row playing, or "Stop playback", stops it).
 *   The indicator: "REC 0:01:23" / "PLAY" on the home screen's indicator row (lay.c B_VFOIND) while recording / playing; recstat is
 *   asked every second (every 3 s while idle: a start from the console or CI-V shows up too). */
#include "ui.h"

#define RUI_N 12
int rec_ui_on, rec_ui_n = -1, rec_ui_split = 30, rec_ui_tx = 1;   /* on: 0 idle, 1 recording, 2 playing */
char rec_ui_stat[64] = "?";
char rec_ui_name[RUI_N][24];
static uint32_t rec_ui_bytes[RUI_N];
static uint32_t t_stat, t_list, t_act;      /* t_act: the last start / stop / play from here (then every second for 5 s) */
static int got;                             /* rows of the list in (bit mask) */

static void cmd(int put, const char *k, const char *v)
{
    char kv[O705_SETTING_MAX];
    memset(kv, 0, sizeof kv);
    if (put) snprintf_(kv, (int)sizeof kv, "%s=%s", k, v); else snprintf_(kv, (int)sizeof kv, "%s", k);
    app_cmd(put ? O705_MSG_SETTINGS_PUT : O705_MSG_SETTINGS_GET, kv, sizeof kv, 0);
}
static int playing(int i)                   /* recstat "PLAY 0:00:12 / 0:01:00 <name>" ends with row i's name */
{
    int a = strlen(rec_ui_stat), b = strlen(rec_ui_name[i]);
    return rec_ui_on == 2 && b && a > b && rec_ui_stat[a - b - 1] == ' ' && streq(rec_ui_stat + a - b, rec_ui_name[i]);
}
static int num(const char *v) { int x = 0; for (; *v >= '0' && *v <= '9'; v++) x = x * 10 + (*v - '0'); return x; }
int rec_ui_load(const char *k, const char *v)                       /* EV_SETTING: 1 = taken */
{
    if (k[0] != 'r' || k[1] != 'e' || k[2] != 'c') return 0;
    if (streq(k, "recstat")) {
        int on = v[0] == 'R' && v[1] == 'E' && v[2] == 'C' ? 1 : v[0] == 'P' && v[1] == 'L' ? 2 : 0;
        if (on != rec_ui_on || !streq(v, rec_ui_stat)) {               /* (a redraw only when it shows: the indicator, a MENU list - not for an idle text on the home screen) */
            int show = on != rec_ui_on || on || ui_cur == SC_GROUP;
            if (on != rec_ui_on) t_list = 0;
            rec_ui_on = on; snprintf_(rec_ui_stat, sizeof rec_ui_stat, "%s", v);
            if (show) rad_ui_mark();
        }
        return 1;
    }
    if (streq(k, "reclist")) {
        int n = num(v);
        rec_ui_n = n > RUI_N ? RUI_N : n; got = 0;
        for (int i = 0; i < rec_ui_n; i++) { char kk[12]; snprintf_(kk, sizeof kk, "recfile%d", i); cmd(0, kk, 0); }
        rad_ui_mark();
        return 1;
    }
    if (streq(k, "recsplit")) { if (v[0]) rec_ui_split = num(v); return 1; }
    if (streq(k, "rectx")) { if (v[0]) rec_ui_tx = v[0] == '1'; return 1; }
    if (k[3] == 'f' && k[4] == 'i' && k[5] == 'l' && k[6] == 'e') {     /* recfile<i>=<name>,<bytes> */
        int i = num(k + 7), j = 0;
        if (i < 0 || i >= RUI_N) return 1;
        for (; v[j] && v[j] != ',' && j < 23; j++) rec_ui_name[i][j] = v[j];
        rec_ui_name[i][j] = 0;
        rec_ui_bytes[i] = v[j] == ',' ? (uint32_t)num(v + j + 1) : 0u;
        got |= 1 << i;
        rad_ui_mark();
        return 1;
    }
    return 0;
}
void rec_ui_poll(uint32_t t, int list_shown)                        /* (menu.c set_poll, every app pass) */
{
    if (t_act == 1u) t_act = ms_stamp_of(t);                                  /* (an action from here: its time) */
    if (!t_stat || t - t_stat >= (rec_ui_on || (t_act && t - t_act < 5000u) ? 1000u : 3000u)) { t_stat = ms_stamp_of(t); cmd(0, "recstat", 0); }
    if (list_shown && (!t_list || t - t_list >= 5000u)) { t_list = ms_stamp_of(t); cmd(0, "reclist", 0); }
}
void rec_ui_list(void) { cmd(1, "reclist", "1"); t_list = 0; rec_ui_n = -1; }   /* (the list screen opened: read the card again) */
void rec_ui_toggle(void)
{
    cmd(1, "rec", rec_ui_on == 1 ? "0" : "1");
    rad_say(rec_ui_on == 1 ? "recorder: stopping" : "recorder: recording to \\OPEN705\\REC");
    t_stat = 0; t_act = 1u;
}
void rec_ui_stop_play(void) { cmd(1, "play", "0"); t_stat = 0; t_act = 1u; }
void rec_ui_play(int i)
{
    if (i < 0 || i >= rec_ui_n || !(got >> i & 1)) return;
    if (playing(i)) { rec_ui_stop_play(); return; }
    if (rec_ui_on == 1) { rad_say("recorder: stop the recording first"); return; }
    cmd(1, "play", rec_ui_name[i]); t_stat = 0; t_act = 1u;
    rad_say("playing %s", rec_ui_name[i]);
}
void rec_ui_set(int split, int tx)                                  /* MENU: the two stored keys */
{
    char v[8];
    if (split != rec_ui_split) { rec_ui_split = split; snprintf_(v, sizeof v, "%d", split); cmd(1, "recsplit", v); }
    if (tx != rec_ui_tx) { rec_ui_tx = tx; cmd(1, "rectx", tx ? "1" : "0"); }
}
void rec_ui_row(int i, char *o, int cap)                            /* the list's value text */
{
    uint32_t s = rec_ui_bytes[i] > 44u ? (rec_ui_bytes[i] - 44u) / 24000u : 0u;   /* (12 kS/s 16 bit; other rates: about) */
    if (i >= rec_ui_n || !(got >> i & 1)) { snprintf_(o, cap, "..."); return; }
    if (playing(i)) { snprintf_(o, cap, "PLAYING - tap: stop"); return; }
    snprintf_(o, cap, "%u:%02u, %u kB - tap: play", (unsigned)(s / 60u), (unsigned)(s % 60u), (unsigned)(rec_ui_bytes[i] / 1024u));
}
int rec_ui_ind(char *o, int cap)                                    /* the home indicator: "REC 0:01:23" / "PLAY 0:00:12" */
{
    const char *q = rec_ui_stat + (rec_ui_on == 1 ? 4 : 5);         /* (after "REC " / "PLAY ": the elapsed time) */
    int n;
    if (!rec_ui_on || cap < 16) return 0;
    n = snprintf_(o, cap, "%s ", rec_ui_on == 1 ? "REC" : "PLAY");
    for (int k = 0; q[k] && q[k] != ' ' && k < 9; k++) o[n++] = q[k];
    o[n] = 0;
    return n;
}
