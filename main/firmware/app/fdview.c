/* open705 product firmware - the FreeDV screen (docs/FREEDV.md "Operating"): the digital-voice mode of main/firmware/fdv (fdv.h) on
 * the operator UI. Layout ui/FDV.LAY: a header (the submode, the dial, sync / state, TX), the received text (FreeDV's text channel),
 * the status lines (SNR, BER or frames, squelch, frequency offset, CPU), the keys BACK MODE SUB SQL TEST MENU.
 * Entry: the 12th tile of the MODE sheet ("FreeDV", MODE.LAY) or `tap=screen:FDV` in any layout. Entering sets USB and starts FreeDV
 * on the last submode (700D the first time); the header label / SUB key = the next submode (700D -> 700E -> 1600); SQL tapped =
 * squelch on / off, held = its threshold +1 dB (-5 .. +10 dB, then round); TEST = test frames (the BER line) on / off. The TX key of
 * the header is SCOPE's (the normal transmit path: txenable, TX_ARM / PTT through the RT-core's gates); while the RT-core reports
 * TX ON the glue sends FreeDV (fdvw_poll -> fdv_tx). Leaving to a home screen / SCOPE / DIGI stops FreeDV; the overlays (MENU,
 * the MODE sheet, ...) keep it running. A mode other than USB set from an overlay stops it too. */
#include "app.h"
#include "ui.h"
#include "fdv.h"

static int mode_cur;                        /* the submode: 0 700D (FreeDV's HF default), 1 700E, 2 1600, 3 RADE V2 (fdv.h FDV_RADE2) */
static int last_tx = -1;
uint32_t fdvw_starts;                       /* (tests) */
extern char rad_sp_call[13];                /* menu.c: MENU > Spots "mycall" */
static const char *const mname[FDV_MODES] = { "700D", "700E", "1600", "RADE V2" };

static void tx_text(void)                   /* the text channel: "<CALL> open705", or "open705" without a call */
{
    char t[32];
    if (rad_sp_call[0]) snprintf_(t, sizeof t, "%s open705", rad_sp_call); else snprintf_(t, sizeof t, "open705");
    fdv_set_text(t);
}
static void start(void)
{
    if (rad_mode != MIF_USB) rad_mode_set(MIF_USB);
    tx_text();
    { extern int dgv_running; dgv_running = 0; }  /* (fdv_start stops a running decoder: the DIGI screen starts it again when it is shown) */
    if (fdv_start(mode_cur)) rad_say("FreeDV %s: not started", mname[mode_cur]);
    else fdvw_starts++;
    last_tx = -1;
}
int fdvw_running(void) { return fdv_running(); }

void fdvw_screen(int from, int to)
{
    if (to == SC_FDV) { if (!fdv_running()) start(); return; }
    if (from == SC_FDV || fdv_running())
        if (fdv_running() && (ui_is_home(to) || to == SC_SCOPE || to == SC_DIGI)) fdv_stop();
}

void fdvw_poll(void)
{
    int tx;
    if (!fdv_running()) return;
    tx = rad_tx_st == 2;
    if (tx != last_tx) { fdv_tx(tx); last_tx = tx; }
    if (rad_mode != MIF_USB && !tx) { fdv_stop(); rad_say("FreeDV off (not USB)"); }
}

int fdvw_action(int a, int arg)
{
    struct fdv_status s;
    (void)a;
    switch (arg) {
    case 0:                                 /* the MODE sheet's FreeDV tile: the sheet closed, the FDV screen */
        if (ui_sheet(ui_cur)) ui_action(A_BACK, 0, 0);
        ui_go(SC_FDV);
        return 1;
    case 1:                                 /* the next submode */
        mode_cur = (mode_cur + 1) % FDV_MODES;
        if (fdv_running()) start();
        return 1;
    case 2: fdv_status(&s); fdv_set_squelch(!s.squelch, s.squelch_db10); return 1;
    case 3: fdv_status(&s); fdv_set_squelch(1, s.squelch_db10 >= 100 ? -50 : (s.squelch_db10 / 10 + 1) * 10); return 1;
    case 4: fdv_status(&s); fdv_set_testframes(!s.testframes); return 1;
    default: return 0;
    }
}

static void db10(char *o, int cap, const char *what, int v)   /* "SNR -2.5 dB" (snprintf_ has no floats) */
{
    snprintf_(o, cap, "%s %s%d.%d dB", what, v < 0 ? "-" : "", (v < 0 ? -v : v) / 10, (v < 0 ? -v : v) % 10);
}

int fdvw_bind(int b, int arg, char *o, int cap)
{
    struct fdv_status s;
    (void)b;
    fdv_status(&s);
    if (s.state != FDV_ST_OFF) mode_cur = s.mode;
    switch (arg) {
    case 0: snprintf_(o, cap, "FDV %s", mname[mode_cur]); return s.state != FDV_ST_OFF;
    case 1: snprintf_(o, cap, "%u.%03u.%02u USB", rad_hz / 1000000u, rad_hz / 1000u % 1000u, rad_hz % 1000u / 10u); return 0;
    case 2:
        if (s.state == FDV_ST_TX) { snprintf_(o, cap, "TX %u frames", s.tx_frames); return 2; }
        if (s.state == FDV_ST_RX) { snprintf_(o, cap, s.sync ? "SYNC" : "no sync"); return s.sync ? 2 : 0; }
        snprintf_(o, cap, s.state == FDV_ST_WAIT_IQ ? "waiting for RX" : s.state == FDV_ST_FAULT ? "fault - restarting" : "off");
        return 0;
    case 3: if (s.sync) db10(o, cap, "SNR", s.snr_db10); else snprintf_(o, cap, "SNR --"); return s.sync;
    case 4:
        if (s.testframes) snprintf_(o, cap, "BER %u.%02u %% (%u of %u bits)", s.ber_ppm / 10000u, s.ber_ppm / 100u % 100u, s.errs, s.bits);
        else snprintf_(o, cap, "frames %u  sync %u  FEC failed %u", s.frames, s.sync_frames, s.bad_frames);
        return 0;
    case 5: snprintf_(o, cap, "%s", s.text[0] ? s.text : s.mode == FDV_RADE2 ? "(RADE V2: no text channel)" : "(no text yet)"); return s.text[0] != 0;
    case 6: if (s.squelch) db10(o, cap, "SQL", s.squelch_db10); else snprintf_(o, cap, "SQL off"); return s.squelch;
    case 7: snprintf_(o, cap, "TX text: %s", s.tx_text); return 0;
    case 8: snprintf_(o, cap, "CPU rx %u.%u ms / tx %u.%u ms a frame", s.rx_us_avg / 1000u, s.rx_us_avg / 100u % 10u, s.tx_us_avg / 1000u, s.tx_us_avg / 100u % 10u); return 0;
    case 9: snprintf_(o, cap, "FreeDV|%s", mname[mode_cur]); return s.state != FDV_ST_OFF;     /* the MODE sheet tile: 1 = in use */
    case 10: { int f = s.foff_hz10; snprintf_(o, cap, "foff %s%d.%d Hz", f < 0 ? "-" : "+", (f < 0 ? -f : f) / 10, (f < 0 ? -f : f) % 10); return 0; }
    case 11: snprintf_(o, cap, s.testframes ? "TEST on" : "TEST"); return s.testframes;
    case 12: snprintf_(o, cap, "%s", mname[mode_cur]); return 0;
    case 13: snprintf_(o, cap, s.squelch ? "SQL" : "SQL off"); return s.squelch;
    default: o[0] = 0; return 0;
    }
}
