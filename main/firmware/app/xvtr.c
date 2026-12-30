/* open705 product firmware - transverter operation (20261218v30, owner 2026-12-18: "full transverter operation; transverters are additional
 * BANDS selectable with the BAND key").
 *
 * A profile (MENU > Transverters, menu.c: name, radio IF kHz, transverter RF kHz, LO error Hz, TX delay ms, power limit mW) is a BAND
 * when IF and RF are set, differ, and the IF is a frequency of the radio (xvtr_ok). Bands are BAND sheet tiles after the radio's 15
 * (indices XVTR_BAND0 + profile) and steps of MULTI on the sheet / band.next / band.prev; unused profiles are no bands.
 *
 * ACTIVE (one profile at a time, xvtr_act): the radio tunes the IF; everything the operator sees or types is the transverter RF:
 *     RF = IF dial + xvtr_offset_hz(),  xvtr_offset_hz = (RF - IF) x 1000 + LO error   (RF above IF: RF = IF + LO, the LO below RF)
 *                                       xvtr_offset_hz = (RF - IF) x 1000 - LO error   (RF below IF: RF = IF - LO, a low-side setup)
 * LO error = how far the transverter's real LO is ABOVE its nominal (RF - IF, or IF - RF), Hz: +150 = the LO runs 150 Hz high, so a
 * signal heard on the IF dial is 150 Hz higher on the RF (high side) / lower (low side). Conversions with the LO above the RF (sideband
 * inverting) are not supported. The display offset is rad_disp_off (radio.c rad_disp_hz: the home screen, the scope edges, the DIGI
 * header, the BAND tile); tuning steps move the IF (and so the RF) by the step; a typed frequency is the RF, converted to the IF and
 * refused when that is outside the radio (xvtr_rf_to_if). The TRV band keeps its own register (frequency = the IF dial, mode, filter).
 * Leaving: any normal band (rad_band_pick / rad_band_go) = xvtr_activate(-1): the offset 0, the radio's own band stack.
 *
 * Transmit (radio.c tx_why / tx_arm): allowed on an active TRV band, at most the power limit: the RF power % sent with TX_ARM =
 * min(MENU > RF power, limit_mw / 100) - the IC-705's power setting is % of 10 W (1 % = 100 mW nominal, the calibration's curve;
 * on the battery's 5 W the real power is lower still, never higher). A limit of 0 = TX inhibited (a new profile's default); below
 * XVTR_MIN_MW (100 mW = 1 %, the lowest step) = refused too: the radio cannot go lower. The TX delay goes to the RT-core as txdelayx
 * (0 or 10..500 ms, live; 0 when no TRV band is active). A transmission keyed by the RT-core itself (CI-V / USB / BT / WLAN PTT of a PC
 * program) is capped too: the RT-core applies txcapx (sent here with the band) at EVERY key-up, limit 0 = txcapx=block = refused
 * (fw-civ ptt_xvtr_cap / trv_ptt). CI-V reports RF by default; MENU > Transverters > CI-V frequency can select IF (key civxvrf).
 * The CI-V extension 7F reads / writes profiles and picks the band (app_civ_xv_* below, docs/CIV.md).
 *
 * Persistence: xvtr_active() / xvtr_activate() are the hooks for the radio state persistence (rstate, another change): store
 * xvtr_active() with the state, call xvtr_activate(p) after the profiles are loaded at start. */
#include "ui.h"
#include "civhook.h"                       /* 20261223v04: the CI-V extension 7F (api/civhook.h) */

int xvtr_act = -1, xvtr_txd_sent = -1;
static struct rad_vfo reg[4];              /* the TRV bands' registers (hz = the IF dial; 0 = never used) */
static uint32_t txd_seq; static int txd_refused_said;
int xvtr_cap_sent = -2;                    /* 20261219: the last txcapx sent (-2 never, -1 block, 0 none, 1..100 %) */
static uint32_t cap_seq; static int cap_refused_said;

int xvtr_ok(int p)
{
    const struct xvtr *x;
    if (p < 0 || p > 3) return 0;
    x = &ui_xv[p];
    return x->if_khz && x->rf_khz && x->if_khz != x->rf_khz && x->if_khz <= MIF_F_MAX / 1000u && x->if_khz * 1000u >= MIF_F_MIN && o705_rx_ok(x->if_khz * 1000u);   /* (20261219: an IF the radio receives) */
}
int xvtr_active(void) { return xvtr_act; }
int64_t xvtr_offset_hz(int p)
{
    const struct xvtr *x;
    if (p < 0 || p > 3) return 0;
    x = &ui_xv[p];
    return ((int64_t)x->rf_khz - (int64_t)x->if_khz) * 1000 + (x->rf_khz > x->if_khz ? x->lo_err_hz : -x->lo_err_hz);
}
int xvtr_txdelay_ms(void) { return xvtr_act >= 0 ? ui_xv[xvtr_act].txdelay_ms : 0; }
struct rad_vfo *xvtr_reg(int p) { return &reg[p & 3]; }
int xvtr_band_cur(void) { return xvtr_act >= 0 ? XVTR_BAND0 + xvtr_act : rad_band; }
int xvtr_sheet_next(int from, int dir)
{
    int b = from;
    for (int k = 0; k < XVTR_NSHEET; k++) {
        b = (b + (dir < 0 ? -1 : 1) + XVTR_NSHEET) % XVTR_NSHEET;
        if (b < XVTR_BAND0 || xvtr_ok(b - XVTR_BAND0)) return b;
    }
    return from;
}
int xvtr_rf_to_if(uint64_t rf, uint32_t *if_hz)
{
    int64_t v;
    if (xvtr_act < 0) return -1;
    v = (int64_t)rf - xvtr_offset_hz(xvtr_act);
    if (v < (int64_t)MIF_F_MIN || v > (int64_t)MIF_F_MAX || !o705_rx_ok((uint32_t)v)) return -1;
    *if_hz = (uint32_t)v;
    return 0;
}
static void txd_put(int ms)                 /* SETTINGS_PUT txdelayx (the RT-core's, live) */
{
    char kv[O705_SETTING_MAX];
    if (ms == xvtr_txd_sent) return;
    memset(kv, 0, sizeof kv); snprintf_(kv, (int)sizeof kv, "txdelayx=%d", ms);
    app_cmd(O705_MSG_SETTINGS_PUT, kv, sizeof kv, &txd_seq);
    xvtr_txd_sent = ms;
}
static int cap_of(int p)                   /* the profile's power limit as the RT-core's cap: % of 10 W (1 % = 100 mW, rounded down); 0 mW (or < 100 mW) = block */
{
    int c = ui_xv[p].pwr_mw / 100;
    return c < 1 ? -1 : c > 100 ? 100 : c;
}
static void cap_put(int v)                 /* SETTINGS_PUT txcapx (the RT-core's, live): every key-up from any source (CI-V / USB / BT too) is capped */
{
    char kv[O705_SETTING_MAX];
    if (v == xvtr_cap_sent) return;
    memset(kv, 0, sizeof kv);
    if (v < 0) snprintf_(kv, (int)sizeof kv, "txcapx=block"); else snprintf_(kv, (int)sizeof kv, "txcapx=%d", v);
    app_cmd(O705_MSG_SETTINGS_PUT, kv, sizeof kv, &cap_seq);
    xvtr_cap_sent = v;
}
void xvtr_cap_sync(void) { if (xvtr_act >= 0) cap_put(cap_of(xvtr_act)); }   /* (every key-up of the application: the cap of the profile as it is now) */
void xvtr_ack(uint32_t seq, int status)
{
    if (cap_seq && seq == cap_seq && status != O705_OK && !cap_refused_said) { cap_refused_said = 1; log_printf("xvtr: txcapx refused (status %d): this RT-core has no transverter power cap", status); }
    if (!txd_seq || seq != txd_seq || status == O705_OK) return;
    if (!txd_refused_said) { txd_refused_said = 1; log_printf("xvtr: txdelayx refused (status %d): this RT-core has no transverter TX delay", status); }
}
void xvtr_activate(int p)
{
    struct rad_vfo r;
    if (p < 0) {
        if (xvtr_act < 0) return;
        log_printf("xvtr: TRV %s left", ui_xv[xvtr_act].name);
        xvtr_act = -1; rad_disp_off = 0; txd_put(0); cap_put(0);
        rad_tx_power_changed();
        rad_ui_mark();
        return;
    }
    if (!xvtr_ok(p)) return;
    xvtr_act = p; rad_disp_off = xvtr_offset_hz(p);
    r = reg[p];
    if (!r.hz) { r.hz = ui_xv[p].if_khz * 1000u; r.mode = MIF_USB; r.fil = (uint8_t)rad_fil; }   /* (first use: the RF of the profile, USB) */
    rad_goto_vfo(&r);                       /* (its note_band stores into reg[p]: xvtr_act is set) */
    txd_put(ui_xv[p].txdelay_ms); cap_put(cap_of(p));
    rad_tx_power_changed();
    log_printf("xvtr: TRV %s active: IF %u Hz, offset %d kHz", ui_xv[p].name, rad_hz, (int)(rad_disp_off / 1000));
}   /* (20261222v94, owner: no message on the screen at a band change; the log line above stays) */
/* v37 (the merge with the state persistence): the TRV band of the restored state, on the dial the radio already has (the IF) -
 * no retune, its register = that dial. 0 = active, -1 = the profile is no band (not loaded yet / not configured) */
int xvtr_resume(int p)
{
    struct rad_vfo cur = { rad_hz, (uint8_t)rad_mode, (uint8_t)rad_fil };
    if (!xvtr_ok(p)) return -1;
    xvtr_act = p; rad_disp_off = xvtr_offset_hz(p); reg[p] = cur;
    txd_put(ui_xv[p].txdelay_ms); cap_put(cap_of(p));
    rad_tx_power_changed();
    log_printf("xvtr: TRV %s resumed from the stored state: IF %u Hz", ui_xv[p].name, rad_hz);
    rad_ui_mark();
    return 0;
}
void xvtr_sync(void)
{
    if (xvtr_act < 0) return;
    if (!xvtr_ok(xvtr_act)) { xvtr_activate(-1); return; }   /* (the profile is no band any more: the dial stays, shown as it is) */
    rad_disp_off = xvtr_offset_hz(xvtr_act);
    txd_put(ui_xv[xvtr_act].txdelay_ms); cap_put(cap_of(xvtr_act));
    rad_tx_power_changed();
    rad_ui_mark();
}
const char *xvtr_tx_refusal(void)
{
    static char m[40];
    const struct xvtr *x;
    if (xvtr_act < 0) return 0;
    x = &ui_xv[xvtr_act];
    if (!x->pwr_mw) { snprintf_(m, sizeof m, "TRV %s: power limit 0 = TX inhibited", x->name); return m; }
    if (x->pwr_mw < XVTR_MIN_MW) { snprintf_(m, sizeof m, "TRV %s: %u mW < minimum %u mW", x->name, x->pwr_mw, XVTR_MIN_MW); return m; }
    return 0;
}
int xvtr_tx_pct(int pct)
{
    int cap;
    if (xvtr_act < 0) return pct;
    cap = ui_xv[xvtr_act].pwr_mw / 100;     /* (% of 10 W: 1 % = 100 mW, rounded down - never above the limit) */
    return pct < cap ? pct : cap;
}

/* 20261223v04 (api/civhook.h): the transverter profiles and bands for the CI-V extension 7F (docs/CIV.md). A field is checked as MENU >
 * Transverters checks it (menu.c int_info / set_edit_ok: IF 0..470000 kHz, RF 0..300000000 kHz, IF != RF, LO error -99999..99999 Hz,
 * TX delay 0 or 10..500 ms, power limit 0..10000 mW, the name's characters), then the active band follows (xvtr_sync) and the profile is
 * stored like a MENU change (set_put_key). A band is picked / left as with the BAND sheet (rad_band_pick: the register of the band left
 * is kept; leaving = the radio's own band stack). */
int app_civ_xv_get(int p, struct civ_xv *o)
{
    if (p < 0 || p > 3) return -1;
    memset(o, 0, sizeof *o);
    memcpy(o->name, ui_xv[p].name, sizeof o->name); o->name[sizeof o->name - 1] = 0;
    o->if_khz = ui_xv[p].if_khz; o->rf_khz = ui_xv[p].rf_khz; o->lo_err_hz = ui_xv[p].lo_err_hz;
    o->txdelay_ms = ui_xv[p].txdelay_ms; o->pwr_mw = ui_xv[p].pwr_mw; o->valid = (uint8_t)xvtr_ok(p);
    return 0;
}
int app_civ_xv_set(int p, int field, const struct civ_xv *v)
{
    static const char ok_ch[] = " ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-/.";   /* (menu.c cs_xvtr) */
    struct xvtr *x;
    char key[6] = "xvtr1";
    if (p < 0 || p > 3) return -1;
    x = &ui_xv[p];
    switch (field) {
    case CIV_XF_NAME:
        for (int i = 0; v->name[i]; i++) { int f = 0; for (const char *c = ok_ch; *c; c++) if (*c == v->name[i]) f = 1; if (!f) return -1; }
        snprintf_(x->name, sizeof x->name, "%s", v->name); break;
    case CIV_XF_IF: if (v->if_khz > 470000u || (v->if_khz && v->if_khz == x->rf_khz)) return -1; x->if_khz = v->if_khz; break;
    case CIV_XF_RF: if (v->rf_khz > 300000000u || (v->rf_khz && v->rf_khz == x->if_khz)) return -1; x->rf_khz = v->rf_khz; break;
    case CIV_XF_LOERR: if (v->lo_err_hz < -99999 || v->lo_err_hz > 99999) return -1; x->lo_err_hz = v->lo_err_hz; break;
    case CIV_XF_TXD: if (v->txdelay_ms > 500u || (v->txdelay_ms && v->txdelay_ms < 10u)) return -1; x->txdelay_ms = v->txdelay_ms; break;
    case CIV_XF_PWR: if (v->pwr_mw > 10000u) return -1; x->pwr_mw = v->pwr_mw; break;
    default: return -1;
    }
    xvtr_sync();
    key[4] = (char)('1' + p); set_put_key(key);
    log_printf("xvtr: CI-V: profile %d field %d set", p + 1, field);
    rad_ui_mark();
    return 0;
}
int app_civ_xv_active(void) { return xvtr_act; }
int app_civ_xv_activate(int p)
{
    if (p >= 0) { if (!xvtr_ok(p) || !rad_on) return -1; rad_band_pick(XVTR_BAND0 + p); return xvtr_act == p ? 0 : -1; }
    if (xvtr_act < 0) return 0;
    if (!rad_on) return -1;
    rad_band_pick(rad_band);                /* (the radio's own band last used: its register) */
    return xvtr_act < 0 ? 0 : -1;
}
int64_t app_civ_xv_offset(void) { return xvtr_act >= 0 ? xvtr_offset_hz(xvtr_act) : 0; }
int app_civ_xv_rf_to_if(uint64_t rf, uint32_t *if_hz) { return xvtr_rf_to_if(rf, if_hz); }

/* Bounds are for profile selection, not transmit authorization. Region bits: R1, R2, R3, Japan. */
static int xvtr_same_band(uint64_t a, uint64_t b, int region)
{
    static const struct { uint64_t lo, hi; unsigned regions; } bands[] = {
        { 222000000ull, 225000000ull, 2 }, { 902000000ull, 928000000ull, 2 },
        { 1240000000ull, 1300000000ull, 15 },
        { 2300000000ull, 2450000000ull, 13 },
        { 2300000000ull, 2310000000ull, 2 }, { 2390000000ull, 2450000000ull, 2 },
        { 3300000000ull, 3500000000ull, 3 }, { 5650000000ull, 5925000000ull, 15 },
        { 10000000000ull, 10500000000ull, 15 }, { 24000000000ull, 24250000000ull, 15 },
        { 47000000000ull, 47200000000ull, 15 }, { 75500000000ull, 81000000000ull, 15 },
        { 119980000000ull, 120020000000ull, 15 }, { 142000000000ull, 149000000000ull, 15 },
        { 241000000000ull, 250000000000ull, 15 }
    };
    if (a <= 470000000u && b <= 470000000u) {
        int band = rad_ham_of((uint32_t)a, region);
        if (band >= 0 && band == rad_ham_of((uint32_t)b, region)) return 1;
    }
    for (unsigned i = 0; i < sizeof bands / sizeof bands[0]; i++)
        if ((bands[i].regions & (1u << (region - 1))) && a >= bands[i].lo && a <= bands[i].hi && b >= bands[i].lo && b <= bands[i].hi) return 1;
    return 0;
}
int app_civ_xv_resolve(uint64_t rf, int region, int *profile, uint32_t *if_hz)
{
    int found = -1;
    int64_t hz = 0;
    if (region < 1 || region > O705_REGION_MAX) return -1;
    for (int p = 0; p < CIV_XV_N; p++) {
        int64_t v;
        if (!xvtr_ok(p) || !xvtr_same_band(rf, (uint64_t)ui_xv[p].rf_khz * 1000u, region)) continue;
        v = (int64_t)rf - xvtr_offset_hz(p);
        if (v < MIF_F_MIN || v > MIF_F_MAX || !o705_rx_ok((uint32_t)v)) return -1;
        if (found >= 0) return -1;
        found = p; hz = v;
    }
    if (found < 0) {
        if (rf <= MIF_F_MAX && o705_rx_ok((uint32_t)rf)) { *profile = -1; *if_hz = (uint32_t)rf; return 0; }
        if (xvtr_act < 0 || xvtr_rf_to_if(rf, if_hz)) return -1;
        *profile = xvtr_act; return 0;
    }
    *profile = found; *if_hz = (uint32_t)hz;
    return 0;
}
void app_civ_xv_commit(int profile, uint32_t if_hz)
{
    rad_civ_xv_commit(profile, if_hz);
    xvtr_txd_sent = profile >= 0 ? ui_xv[profile].txdelay_ms : 0;
    xvtr_cap_sent = profile >= 0 ? cap_of(profile) : 0;
}
