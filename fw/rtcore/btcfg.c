/* open705 product firmware - the Bluetooth settings (M4, docs/M4_PLAN.md WP-C "BT stretch", docs/API.md 17). Owner decision D1:
 * every setting lives in the MENU, i.e. in the settings store (EEPROM block S, eepcfg.c) - \OPEN705\BT.TXT is gone.
 *
 *   bt=0|1           MENU > Bluetooth > Bluetooth: the only switch; 0 (default) = the module is never powered (console
 *                    `bt on|off` still switches it for this power-up, RAM only)
 *   btname=<text>    1..16 printable ASCII: the module's local name (sent as 13 only when the module's differs); empty = its own
 *   btpin=<digits>   1..16 digits: answer to a legacy PIN pairing request (type 0); NEVER logged or printed (SETTINGS_GET
 *                    answers "btpin=***"). Without it such a request is refused.
 *   btctrl=0|1       1: the BT session may take the control lease (LEASE ctrl=1 / CI-V set commands); default 0 = read only
 *   btptt=0|1        1: CI-V 1C 00 01 may key the transmitter (needs btctrl=1); default 0
 *   btstat           read only, not stored: the live state for MENU > Bluetooth > Status
 * 20261216v05, MENU > Bluetooth > Headset (docs/BT_HEADSET_PLAN.md 8; stored in block S like the others):
 *   bthsauto=0|1     connect the last headset when the module starts (default 1)
 *   bthsaf=0|1|2     headset audio: off / headset only (default) / headset + speaker
 *   bthslvl=0..100   the headset's receive level in % (default 40; word 52 byte 0 with headset only)
 *   bthsmic=0..30    (20261216v07) the headset mic gain in dB (default 20): the IF-DSP's BT MOD gain, extension word 7E 0A 00 gg (25Q,
 *                    ifdsp/CONTRACT.md 7.1; radio v06: the Shokz headset at -41 dBFS RMS, far too quiet at x 1.0)
 *   bthsptt=0..3     headset PTT: off / auto (default: level - the module latches BTPTT itself, radio 2026-12-16) / level / one-touch
 *   bthstot=10..600  the hard time-out of a headset key in s (default 180; the shorter of it and txtimeout applies)
 *   bthsidle=0..60   audio link (SCO) off after this many s without activity (default 0 = never)
 *   actions (not stored): bthsscan=1 (search), bthspick=<n> (pair + connect search result n), bthsconn=1 (connect the paired / last
 *   headset), bthsdisc=1 (disconnect); read only: bthsstat, bthsscan (busy / count / why), bthsscan<n> ("name,address")
 * A SETTINGS_PUT of one of them is checked here (bad value: ERANGE, nothing stored), stored, loaded again and applied at once
 * (btsvc_apply). */
#include "rt.h"
#include "bt.h"

struct bt_cfg bt_cfg;

static void wipe(void *p, int n) { volatile uint8_t *v = p; while (n-- > 0) *v++ = 0; }
static int keyis(const char *kv, const char *k, const char **v)
{
    int i = 0;
    while (k[i] && kv[i] == k[i]) i++;
    if (k[i] || kv[i] != '=') return 0;
    *v = kv + i + 1;
    return 1;
}
static int chars(const char *v, int lo, int hi, char c0, char c1)
{
    int n = 0;
    for (; v[n]; n++) if (v[n] < c0 || v[n] > c1) return 0;
    return n >= lo && n <= hi;
}
static int bit(const char *v) { return (v[0] == '0' || v[0] == '1') && !v[1]; }
static int num(const char *v, int lo, int hi)    /* 20261216v05: a decimal lo..hi, -1 = not */
{
    int x = 0, n = 0;
    for (; *v; v++, n++) { if (*v < '0' || *v > '9' || n > 4) return -1; x = x * 10 + (*v - '0'); }
    return n && x >= lo && x <= hi ? x : -1;
}

int btcfg_check(const char *kv)
{
    const char *v;
    if (kv[0] != 'b' || kv[1] != 't') return 0;
    if (keyis(kv, "bt", &v) || keyis(kv, "btctrl", &v) || keyis(kv, "btptt", &v)) return bit(v) ? 1 : -O705_ERANGE;
    if (keyis(kv, "btname", &v)) return chars(v, 0, BT_NAME_MAX, 0x20, 0x7E) ? 1 : -O705_ERANGE;
    if (keyis(kv, "btpin", &v)) return chars(v, 0, BT_PIN_MAX, '0', '9') ? 1 : -O705_ERANGE;
    if (keyis(kv, "btstat", &v)) return -O705_EDENIED;
    if (keyis(kv, "bthsauto", &v)) return bit(v) ? 1 : -O705_ERANGE;                  /* 20261216v05: the headset */
    if (keyis(kv, "bthsaf", &v)) return num(v, 0, 2) >= 0 ? 1 : -O705_ERANGE;
    if (keyis(kv, "bthslvl", &v)) return num(v, 0, 100) >= 0 ? 1 : -O705_ERANGE;
    if (keyis(kv, "bthsmic", &v)) return num(v, 0, 30) >= 0 ? 1 : -O705_ERANGE;    /* 20261216v07 */
    if (keyis(kv, "bthsptt", &v)) return num(v, 0, 3) >= 0 ? 1 : -O705_ERANGE;
    if (keyis(kv, "bthstot", &v)) return num(v, 10, 600) >= 0 ? 1 : -O705_ERANGE;
    if (keyis(kv, "bthsidle", &v)) return num(v, 0, 60) >= 0 ? 1 : -O705_ERANGE;
    if (keyis(kv, "bthsscan", &v) || keyis(kv, "bthsconn", &v) || keyis(kv, "bthsdisc", &v)) return streq(v, "1") ? 2 : -O705_ERANGE;   /* actions */
    if (keyis(kv, "bthspick", &v)) return num(v, 0, 9) >= 0 ? 2 : -O705_ERANGE;
    if (keyis(kv, "bthsstat", &v) || (kv[2] == 'h' && kv[3] == 's' && kv[4] == 's' && kv[5] == 'c' && kv[6] == 'a' && kv[7] == 'n')) return -O705_EDENIED;
    return 0;
}

int btcfg_get(char *kv, int cap)
{
    if (streq(kv, "btpin")) { snprintf_(kv, cap, "btpin=%s", bt_cfg.has_pin ? "***" : ""); return 1; }
    if (streq(kv, "btstat")) { int n = snprintf_(kv, cap, "btstat="); btsvc_stat(kv + n, cap - n); return 1; }
    if (kv[0] == 'b' && kv[1] == 't' && kv[2] == 'h' && kv[3] == 's') {                             /* 20261216v05: bthsstat / bthsscan / bthsscan<n> */
        char k[24]; int n = 0;
        while (kv[n] && n < 23) { k[n] = kv[n]; n++; }
        k[n] = 0;
        if (n < 23 && !kv[n]) { int m = snprintf_(kv, cap, "%s=", k); if (btsvc_hs_get(k, kv + m, cap - m) >= 0) return 1; kv[0] = 0; for (int i = 0; i < n; i++) kv[i] = k[i]; kv[n] = 0; }
    }
    return 0;
}

static const char *value(struct o705_setting *s, const char *k)
{
    int n = 0;
    memset(s, 0, sizeof *s);
    while (k[n] && n < 31) { s->kv[n] = k[n]; n++; }
    eepcfg_get(s);
    return s->kv + n + 1;
}

void btcfg_load(void)
{
    struct bt_cfg *c = &bt_cfg;
    struct o705_setting s;
    const char *v;
    uint32_t gen = c->gen;
    wipe(c->pin, sizeof c->pin);
    memset(c, 0, sizeof *c);
    c->gen = gen + 1; c->loaded = 1;
    v = value(&s, "bt"); c->bt_on = streq(v, "1");
    v = value(&s, "btname"); if (chars(v, 1, BT_NAME_MAX, 0x20, 0x7E)) memcpy(c->name, v, strlen(v) + 1);
    v = value(&s, "btpin"); if (chars(v, 1, BT_PIN_MAX, '0', '9')) { memcpy(c->pin, v, strlen(v) + 1); c->has_pin = 1; }
    wipe(&s, sizeof s);
    v = value(&s, "btctrl"); c->ctrl = streq(v, "1");
    v = value(&s, "btptt"); c->civ_ptt = streq(v, "1") && c->ctrl;     /* PTT by CI-V needs the control policy */
    v = value(&s, "bthsauto"); c->hs_auto = !streq(v, "0");                          /* 20261216v05: the headset (defaults when not stored) */
    v = value(&s, "bthsaf"); { int x = num(v, 0, 2); c->hs_route = (uint8_t)(x < 0 ? 1 : x); }
    v = value(&s, "bthslvl"); { int x = num(v, 0, 100); c->hs_lvl = (uint8_t)(x < 0 ? 40 : x); }
    v = value(&s, "bthsmic"); { int x = num(v, 0, 30); c->hs_mic = (uint8_t)(x < 0 ? BT_HS_MIC_DEF : x); }     /* 20261216v07 */
    v = value(&s, "bthsptt"); { int x = num(v, 0, 3); c->hs_ptt = (uint8_t)(x < 0 ? 1 : x); }
    v = value(&s, "bthstot"); { int x = num(v, 10, 600); c->hs_tot = (uint16_t)(x < 0 ? 180 : x); }
    v = value(&s, "bthsidle"); { int x = num(v, 0, 60); c->hs_idle = (uint8_t)(x < 0 ? 0 : x); }
    log_printf("bt: settings: bt=%u, name '%s', pin %s, control %u, CI-V PTT %u", c->bt_on, c->name[0] ? c->name : "(module's)",
               c->has_pin ? "***" : "none", c->ctrl, c->civ_ptt);
    log_printf("bt: headset settings: auto-connect %u, audio %s, level %u %%, mic gain %u dB, PTT %s, time-out %u s, audio off after %u s", c->hs_auto,
               c->hs_route == 1 ? "headset only" : c->hs_route == 2 ? "headset + speaker" : "off", c->hs_lvl, c->hs_mic,
               c->hs_ptt == 0 ? "off" : c->hs_ptt == 1 ? "auto" : c->hs_ptt == 2 ? "level" : "one-touch", c->hs_tot, c->hs_idle);
}
