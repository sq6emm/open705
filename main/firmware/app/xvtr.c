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
 * (0 or 10..500 ms, live; 0 when no TRV band is active). Limits: a transmission keyed by the RT-core itself (CI-V / USB PTT of a PC
 * program) uses the RT-core's own power setting, not this cap; CI-V reports the radio's own (IF) frequency.
 *
 * Persistence: xvtr_active() / xvtr_activate() are the hooks for the radio state persistence (rstate, another change): store
 * xvtr_active() with the state, call xvtr_activate(p) after the profiles are loaded at start. */
#include "ui.h"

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
