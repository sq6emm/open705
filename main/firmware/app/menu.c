/* open705 product firmware (from diag m_settings.c 0.8J-0.8L, M1.5) - the settings menu: groups -> items -> value editors (touch + MULTI), every setting
 * stored in \OPEN705\RADIO.CFG and written back by the menu atomically: RADIO.TMP written and read back, the old file renamed to
 * RADIO.BAK, RADIO.TMP renamed to RADIO.CFG. Lines the menu does not manage (comments, freq=, dsp= of a hand edit, unknown keys)
 * are kept as they are; a managed key gets its line replaced in place (later duplicates dropped), new ones are appended.
 * Screens: MENU (group tiles), GROUP (the items of a group: the list widget), EDIT (one value: big -/+ keys, MULTI turns,
 * MULTI push = OK, CANCEL = the value before). Values apply at once (the receiver shows the effect); CANCEL restores.
 * v12: Receiver > TX enable (the RT-core's txenable: RAM only, off at every power-on, never stored here), RF power (txpower), TX time-out
 * (txtimeout, RT-core, RAM), Transmit (state, read only); CW keyer > Break-in (cwbkin). The transverters' TX inhibit stays fixed.
 * v15: Receiver > Mic gain (micgain, stored; sent to the RT-core as txmicgain = word 58 byte 0, 50 % = 0x80; v19 default 25 % = 0x40).
 * 20261219v15: Mic gain per mode (SSB / AM / FM) and source (the mic / the BT headset): the RT-core owns and stores the slots (micssb ..
 *   micbtfm); the row is named after the current one (rad_mic_label, the RT-core's txmicslot) and txmicgain sets it.
 * v19: the "630 m TX" item (25 % cap) is gone: TX at any frequency, outside the standard bands only a warning (radio.c).
 * v20: Receiver > TX bandwidth (ssbbw, stored; 2.1 / 2.4 kHz, default 2.4: sent to the RT-core as txbw = the IF-DSP 23U SSB low pass, 7E 06).
 * 20261225 (GitHub issue 12): Receiver > CESSB (cessb, stored; on by default since 20261227, can be switched off) and CESSB level (cessblvl, stored; 1..12 dB,
 *   default 6) right after TX bandwidth: sent to the RT-core as txcessb / txcessbl = the IF-DSP 27E Controlled Envelope SSB, 7E 0E (voice USB / LSB).
 * v21: the Equalizer group (11th tile): TX EQ on/off + low 200 Hz / mid 1 kHz / high 2 kHz, RX EQ on/off + low 200 Hz / mid 1 kHz / high
 * 2.5 kHz (-10..+10 dB, 1 dB steps; default off, 0 dB), Mic noise gate (default on). Stored as eqtx / eqtxl / eqtxm / eqtxh / eqrx /
 * eqrxl / eqrxm / eqrxh / micgate; sent to the RT-core as txeq / rxeq "on,L,M,H" and txgate (IF-DSP 23W 7E 08 / 7E 09 / 7E 07).
 * M4 (owner decision D1: every setting in the MENU, no file on the card): the WLAN group (WLAN on/off, SSID, Password, Security, TCP
 * port, TCP control, CI-V PTT, Status) and the Bluetooth group (Bluetooth on/off, Name, PIN, Control, CI-V PTT, Status). Their keys
 * (wlan / wlanssid / wlanpass / wlansec / wlanport / wlanctrl / wlanptt, bt / btname / btpin / btctrl / btptt) belong to the RT-core:
 * a change is sent with SETTINGS_PUT at OK (or when the menu is left) and the RT-core stores it and applies it at once (join again /
 * off / new port / new policy). The password and the PIN are never read back (SETTINGS_GET answers "***"): the editor starts empty
 * and shows them masked; Status rows = SETTINGS_GET wlanstat / btstat every second while the group is shown. The text editor
 * takes up to 63 characters of the printable ASCII set (the XVTR name keeps its 9-character set without ',').
 * 20261218v30 (owner 2026-12-18): MENU > Transverters - a profile is the radio IF + the transverter RF (kHz; LO derived), LO error,
 * TX delay (0 or 10..500 ms) and power limit (mW); every number typed on the keyboard (K_NUM: the digits page with the current value, OK
 * checks int_info's range - refused: the message, the keyboard stays). Stored as xvtr1..4 = "v2,name,if,rf,loerr,txdelay,pwr" (set_xvtr_parse
 * also takes the old "name,rflo,rfhi,if,loerr,pwr"); xvtr.c runs the configured profiles as bands.
 * 20261218v29: Receiver > SEND output / SEND input / TX delay HF / 50 MHz / 144 MHz / 430 MHz (the RT-core's stored keys sendout / sendin /
 * txdelayhf / txdelay50 / txdelay144 / txdelay430, sent at OK as the WLAN keys: the [ALC/SEND] jack, docs/API.md 24). */
#include "ui.h"
#include "map.h"                                   /* 20261218: MENU > APRS (aprs.c) */
#include "civhook.h"                              /* 20261223v04: app_civ_key (api/civhook.h) */

int *rad_cfg_int(const char *k);            /* m_radio.c: start values without a live variable */
void m_ui_cmd(char *arg);
char *rad_cfg_img(int fpga, uint32_t **crc);

int set_grp, set_dirty;
struct xvtr ui_xv[4];
int ui_xv_cur;

enum { K_ENUM, K_INT, K_BOOL, K_ACT, K_RO, K_STR, K_IMG, K_NUM };   /* (20261218v30: K_NUM = a number typed on the keyboard, int_info's range) */
enum { G_DISPLAY, G_AUDIO, G_RX, G_SCOPE, G_METERS, G_BANDS, G_XVTR, G_CAL, G_SYSTEM, G_DIAG, G_EQ, G_WLAN, G_BT, G_TIME, G_SPOT, G_APRS, G_N, G_QUICK = G_N, G_BTHS, G_OTA, G_FMR, G_REC, G_RECL, G_HIDE = 250 };   /* (20261225: G_FMR = MENU > Receiver > FM / repeater / memories, no tile; fmrep.c) */   /* (20261224: G_OTA = MENU > System > Firmware update, no tile) */   /* (20261216v05: G_BTHS = MENU > Bluetooth > Headset, no tile: the Headset row of Bluetooth opens it) */   /* (v24: G_QUICK = the QUICK list, no MENU tile; G_HIDE = items of no group) */
static const char *const grp_name[G_N] = { "Display", "Audio", "Receiver", "Scope", "Meters", "Bands / Stacks", "Transverters", "Calibration",
                                           "System", "CW keyer", "Equalizer", "WLAN", "Bluetooth", "Time", "Spots", "APRS" };   /* (20261218: Time, Spots) */
#define MENU_CAL_ROWS 64                                            /* 20261220: the S-meter rows MENU > Calibration lists (= rtcore/rx.c SM_ROWS_MAX) */
enum { I_BL, I_THEME, I_HOME, I_UISET, I_KEYS, I_AA,
       I_AFSTART, I_MUTESTART, I_AFLIMIT, I_USBAF, I_BOOTMUTE,
       I_AGC, I_STEP, I_MSTEP, I_DIAL, I_PRE, I_ATT, I_NB, I_NR, I_VFO, I_VFOCOPY, I_RX, I_TX, I_AUTO, I_RUNALL, I_PRIME, I_RESTART,
       I_SCOPE, I_SCOPEAUTO, I_3D, I_WFMAP, I_RANGE, I_WFSPEED, I_3DSPEED, I_ACC, I_SMOOTH, I_SPAN, I_REF, I_RATE, I_EDGE,
       I_MSEL, I_MSTYLE, I_MDYN, I_MRATE, I_PEP, I_DBM,
       I_BANDSEL, I_FINP, I_STACK,                                  /* I_STACK + band: read-only */
       I_XPROF = I_STACK + RAD_NBAND, I_XNAME, I_XIF, I_XRF, I_XLO, I_XERR, I_XTXD, I_XPWR, I_XTX, I_XSCREEN,   /* (20261218v30: IF + RF, no RF range; TX delay) */
       I_CALSRC, I_CAL,                                             /* I_CAL + row: read-only */
       I_TIMEH = I_CAL + MENU_CAL_ROWS, I_TIMEM, I_FW, I_DSPRUN, I_DSPIMG, I_FPGAIMG, I_SAVE,
       I_DIAGPG, I_TLOG, I_UIRELOAD, I_UIEXPORT, I_UIERR,
       I_CWPRAC, I_CWMODE, I_CWWPM, I_CWWT, I_CWRATIO, I_CWREV, I_CWPITCH, I_CWLVL, I_CWTONE, I_BOOTMENU, I_RESTORE, I_APIV, I_WIDESPAN, I_3DROWS, I_3DDEPTH, I_3DAMP,
       I_TXEN, I_TXPWR, I_TXTMO, I_CWBKIN, I_MICG, I_TXBW,
       I_EQTXON, I_EQTXL, I_EQTXM, I_EQTXH, I_EQRXON, I_EQRXL, I_EQRXM, I_EQRXH, I_MGATE, I_FIL,
       I_WLON, I_WLSSID, I_WLPASS, I_WLSEC, I_WLPORT, I_WLCTRL, I_WLPTT, I_WLSTAT, I_WLSCAN, I_WLAPSSID, I_WLAPPASS, I_WLAPSEC, I_WLAPCH, I_BTON, I_BTNAME, I_BTPIN, I_BTCTRL, I_BTPTT, I_BTSTAT,
       I_BTHS, I_HSSCAN, I_HSCONN, I_HSDISC, I_HSAUTO, I_HSAF, I_HSLVL, I_HSMIC, I_HSPTT, I_HSTOT, I_HSIDLE, I_HSSTAT,
       I_TMSRC, I_TMGPS, I_TMNTP, I_TMNTPSYNC, I_TMDCF, I_TMECZ, I_TMSTAT, I_TMSGPS, I_TMSNTP, I_TMSDCF, I_TMSECZ,
       I_SPCALL, I_SPGRID, I_SPPSK, I_SPWSPR, I_SPLOC, I_SPSTAT,        /* 20261218: MENU > Spots */
       I_SPLIT, I_QSPLIT, I_SPLITOFS, I_RIT, I_DTX, I_RITHZ, I_SENDOUT, I_SENDIN, I_TXDHF, I_TXD50, I_TXD144, I_TXD430, I_TXAIR, I_TXREG, I_TXPMR, I_FMTM, I_FMTONE, I_FMDCS, I_FMDCSP, I_DATV, I_MOTION, I_GPSSCR, I_APO, I_BLT, I_MPEAK, I_POCORR, I_CIVADDR, I_CIVTRV, I_CIVECHO, I_CIVDGPUSH, I_BTECHO, I_CIVXVRF, I_APRS0, I_APRS_END = I_APRS0 + 32, I_OTA, I_OTACHK, I_OTAREL, I_OTAVAR, I_OTAGET, I_OTASTAT, I_FMR, I_FM0, I_FM_END = I_FM0 + 24, I_RECG, I_REC, I_RECSTAT, I_RECTX, I_RECSPLIT, I_RECLIST, I_RECSTOP, I_RECF0, I_RECF_END = I_RECF0 + 12, I_MICUD, I_MICA, I_MICB, I_CESSB, I_CESSBL, I_BTPAIR, I_NITEMS };   /* (20261225: HM-243 keys; issue 12: CESSB, CESSB level) */   /* (20261225: FM / repeater / memories, fmrep.c) */   /* (20261224: the online update) */   /* (20261218: MENU > APRS, aprs.c)   /* (20261218v29: the SEND jack, TX delay) */   /* (20261218: MENU > Time; split, RIT / dTX) */   /* (20261216v05: the headset) */   /* (M4: WLAN, Bluetooth; v04: WLAN mode, scan, access point) */
enum { I_CHG = I_NITEMS + 1 };                                 /* 20261216: MENU > System "Charger" (read only; an id past I_NITEMS, it[] has room) */
#define NET_ID(id) (((id) >= I_CIVADDR && (id) <= I_CIVXVRF) || ((id) >= I_WLON && (id) <= I_HSSTAT) || ((id) >= I_TMSRC && (id) <= I_SPSTAT) || ((id) >= I_SENDOUT && (id) <= I_TXREG))   /* (20261218v29: + the SEND jack keys, txair) */   /* (20261218: + MENU > Time and MENU > Spots, the RT-core's keys too) */   /* (v21: the Equalizer group; v24: I_FIL = FIL1..3 for the MULTI pop-up, in no group) */
#define EQ_K(id) ((id) >= I_EQRXON)                                 /* v21: 0 TX, 1 RX */
#define EQ_B(id) (((id) - I_EQTXL) % 4)                             /* v21: band of I_EQTXL..H / I_EQRXL..H (0 low, 1 mid, 2 high) */   /* (v12: transmit; v15: mic gain; v17 had I_TX630, the 630 m cap: gone in v19; v20: TX bandwidth) */
struct item { uint8_t g, kind; uint16_t id; const char *name, *key; };
static struct item it[I_NITEMS]; static int n_it;
static void add(int g, int kind, int id, const char *name, const char *key) { if (n_it < I_NITEMS) { it[n_it].g = (uint8_t)g; it[n_it].kind = (uint8_t)kind; it[n_it].id = (uint16_t)id; it[n_it].name = name; it[n_it].key = key; n_it++; } }
static const char *const band_label[RAD_NBAND] = { "630m", "160m", "80m", "60m", "40m", "30m", "20m", "17m", "15m", "12m", "10m", "6m", "4m", "2m", "70cm" };
static char cal_name[MENU_CAL_ROWS][12];   /* (20261220: up to 64 S-meter rows) */
static void build(void)
{
    if (n_it) return;
    /* M1.5 (product): the diag items that need a file system, the console or ICOM's chain (layout set, autostart, tests at
     * power-on, ADC priming, image files, touch log, diagnostic pages, RTC) are not here; CW keyer and System items are new */
    add(G_DISPLAY, K_ENUM, I_BL, "Backlight", "bl"); add(G_DISPLAY, K_ENUM, I_THEME, "Theme", "theme"); add(G_DISPLAY, K_ENUM, I_HOME, "Home screen", "home");
    add(G_DISPLAY, K_BOOL, I_AA, "Anti-aliasing", "aa");
    add(G_DISPLAY, K_ACT, I_MOTION, "Motion / level screen", 0); add(G_DISPLAY, K_ACT, I_GPSSCR, "GPS screen", 0);   /* 20261220: motion.c, gnssview.c */
    add(G_DISPLAY, K_ENUM, I_BLT, "Backlight timer", "bltimer");   /* 20261222v94 (owner): OFF | 15 s .. 5 min of no operator activity, then the backlight dims (idle.c) */
    add(G_AUDIO, K_INT, I_AFSTART, "AF at start", "af"); add(G_AUDIO, K_BOOL, I_MUTESTART, "Muted at start", "mute");
    add(G_AUDIO, K_ENUM, I_AFLIMIT, "AF limit", "aflimit");
    add(G_AUDIO, K_BOOL, I_BOOTMUTE, "Start muted", "bootmute");    /* the night rule: on = after power-on AF 0 + MUTE (off by default since 20261215v06) */
    add(G_AUDIO, K_ACT, I_RECG, "Recorder", 0);                     /* 20261225 (issue 7): MENU > Audio > Recorder (app/recui.c, the RT-core's rtcore/rec.c) */
    add(G_REC, K_ACT, I_REC, "Record", 0); add(G_REC, K_RO, I_RECSTAT, "Status", 0);
    add(G_REC, K_BOOL, I_RECTX, "Record TX", 0); add(G_REC, K_ENUM, I_RECSPLIT, "Split files", 0); add(G_REC, K_ACT, I_RECLIST, "Recordings", 0);
    add(G_RECL, K_ACT, I_RECSTOP, "Stop playback", 0);
    for (int r = 0; r < 12; r++) add(G_RECL, K_ACT, I_RECF0 + r, rec_ui_name[r], 0);
    add(G_RX, K_ENUM, I_AGC, "AGC", "agc"); add(G_RX, K_ENUM, I_STEP, "Tuning step", "step"); add(G_RX, K_ENUM, I_MSTEP, "MULTI step", "mstep"); add(G_RX, K_ENUM, I_DIAL, "Dial speed", "dialdiv");
    add(G_RX, K_ENUM, I_MICUD, "Mic UP/DN speed", "micud"); add(G_RX, K_ENUM, I_MICA, "Mic key A", "mica"); add(G_RX, K_ENUM, I_MICB, "Mic key B", "micb");   /* 20261225: the HM-243 keys (rtcore/mickey.c) */
    add(G_RX, K_BOOL, I_PRE, "P.AMP", 0); add(G_RX, K_BOOL, I_ATT, "ATT", 0); add(G_RX, K_BOOL, I_NB, "NB", 0); add(G_RX, K_BOOL, I_NR, "NR", 0);
    add(G_RX, K_ACT, I_VFO, "VFO A <-> B", 0); add(G_RX, K_ACT, I_VFOCOPY, "A = B", 0); add(G_RX, K_ACT, I_RX, "Receiver", 0);
    add(G_RX, K_BOOL, I_SPLIT, "SPLIT", 0); add(G_RX, K_ACT, I_QSPLIT, "Quick split", 0); add(G_RX, K_INT, I_SPLITOFS, "SPLIT offset", "splitofs");   /* 20261218 */
    add(G_RX, K_BOOL, I_RIT, "RIT", 0); add(G_RX, K_BOOL, I_DTX, "dTX", 0); add(G_RX, K_INT, I_RITHZ, "RIT / dTX shift", 0);
    add(G_RX, K_BOOL, I_TXEN, "TX enable", 0);                     /* v12: the RT-core's txenable - RAM only, off at every power-on */
    add(G_RX, K_ENUM, I_FMTM, "FM tone mode", "fmtmode"); add(G_RX, K_ENUM, I_FMTONE, "FM tone", "fmtone");   /* 20261218: FM TONE / TSQL / DTCS (pmr.c); 20261219 (coordinator): in Receiver, no 17th MENU group */
    add(G_RX, K_ENUM, I_FMDCS, "DTCS code", "fmdcs"); add(G_RX, K_ENUM, I_FMDCSP, "DTCS polarity", "fmdcsp");             /* 20261218: the RT-core's txpmr (RAM) - stored here; off = PMR446 blocked (docs/PMR.md) */
    for (int k = 0; k < fmr_m_n() && k < I_FM_END - I_FM0; k++) add(G_FMR, fmr_m_kind(k), I_FM0 + k, fmr_m_name(k), 0);
    add(G_RX, K_INT, I_TXPWR, "RF power", "txpower"); add(G_RX, K_INT, I_MICG, rad_mic_label, 0);   /* (20261219v15: named after the RT-core's current slot, stored there) */ add(G_RX, K_ENUM, I_TXBW, "TX bandwidth", "ssbbw");   /* (v15: Mic gain; v20: SSB TX 2.1 / 2.4 kHz) */ add(G_RX, K_BOOL, I_CESSB, "CESSB", "cessb"); add(G_RX, K_INT, I_CESSBL, "CESSB level", "cessblvl");   /* 20261225 (issue 12): CESSB on / off (default on since 20261227) and its level 1..12 dB (IF-DSP 27E 7E 0E; voice USB / LSB only) */
    add(G_RX, K_ENUM, I_TXTMO, "TX time-out", 0);
    add(G_RX, K_BOOL, I_TXAIR, "Airband TX", 0);                  /* 20261218v29 (owner): the RT-core's stored txair - 108..137 MHz transmit unlocked (default locked) */
    add(G_RX, K_ENUM, I_TXREG, "Band plan", 0);                   /* 20261222v93 (owner): the RT-core's stored region - which amateur bands the out-of-band TX warning uses (IARU R1 default, R2, R3, Japan - the default on a J radio) */
    add(G_RX, K_BOOL, I_TXPMR, "PMR446 TX", "pmrtx");             /* 20261218: the RT-core's txpmr (RAM) - stored here; off = PMR446 blocked (docs/PMR.md); 20261219: next to the airband gate */
    add(G_RX, K_BOOL, I_SENDOUT, "SEND output", 0); add(G_RX, K_BOOL, I_SENDIN, "SEND input", 0);   /* 20261218v29: the [ALC/SEND] jack (the RT-core's sendout / sendin) */
    add(G_RX, K_ENUM, I_TXDHF, "TX delay HF", 0); add(G_RX, K_ENUM, I_TXD50, "TX delay 50 MHz", 0);    /* 20261218v29: txdelayhf .. txdelay430 (stock TX DELAY) */
    add(G_RX, K_ENUM, I_TXD144, "TX delay 144 MHz", 0); add(G_RX, K_ENUM, I_TXD430, "TX delay 430 MHz", 0);
    add(G_RX, K_RO, I_TX, "Transmit", 0);
    add(G_RX, K_ACT, I_DATV, "DATV (digital TV) screen", 0);   /* 20261219: DVB-S RB-TV with pictures (datvview.c, docs/DATV_VIDEO.md) */
    add(G_RX, K_ACT, I_FMR, "FM / repeater / memories", 0);    /* 20261225 (issue #8): duplex, FM squelch, tone scan, memory channels (fmrep.c); last: the rows above keep their places */
    add(G_SCOPE, K_BOOL, I_SCOPE, "Scope", 0); add(G_SCOPE, K_BOOL, I_SCOPEAUTO, "Start with the receiver", "scopeauto"); add(G_SCOPE, K_ENUM, I_3D, "Waterfall", "scope3d");
    add(G_SCOPE, K_ENUM, I_WFMAP, "Colour map", "wfmap"); add(G_SCOPE, K_ENUM, I_RANGE, "Display range", "range");
    add(G_SCOPE, K_ENUM, I_WFSPEED, "Speed (2D)", "wfspeed"); add(G_SCOPE, K_ENUM, I_3DSPEED, "Speed (3D)", "speed3d");
    add(G_SCOPE, K_ENUM, I_ACC, "History line", "scopeacc"); add(G_SCOPE, K_ENUM, I_SMOOTH, "Trace smoothing", "smooth"); add(G_SCOPE, K_ENUM, I_SPAN, "Span", 0);
    add(G_SCOPE, K_INT, I_REF, "REF offset", 0); add(G_SCOPE, K_ENUM, I_RATE, "Frame rate", 0);
    add(G_SCOPE, K_ENUM, I_3DROWS, "3D rows", "rows3d"); add(G_SCOPE, K_ENUM, I_3DDEPTH, "3D depth", "depth3d"); add(G_SCOPE, K_ENUM, I_3DAMP, "3D height", "amp3d");
    add(G_METERS, K_ENUM, I_MSEL, "Meter shown", 0); add(G_METERS, K_ENUM, I_MSTYLE, "Style", "meterstyle"); add(G_METERS, K_ENUM, I_MDYN, "Movement", "meterdyn");
    add(G_METERS, K_BOOL, I_PEP, "Po peak (PEP)", "pep"); add(G_METERS, K_BOOL, I_DBM, "S-meter dBm", "smeterdbm");
    add(G_METERS, K_BOOL, I_MPEAK, "Peak needle (METER)", "meterpeak");   /* 20261222v96: the METER screen's ghost needle (also: hold on the meter) */
    add(G_METERS, K_BOOL, I_POCORR, "Po bench correction", "pocorr");   /* 20261228 (issue 16): the Po meter correction table of one radio (txpocorr), off by default */
    add(G_BANDS, K_ACT, I_BANDSEL, "Band select", 0); add(G_BANDS, K_ACT, I_FINP, "Frequency entry", 0);
    for (int b = 0; b < RAD_NBAND; b++) add(G_BANDS, K_RO, I_STACK + b, band_label[b], 0);
    /* 20261218v30 (owner 2026-12-18): a profile = the radio IF + the transverter RF it stands for (LO derived), typed on the keyboard */
    add(G_XVTR, K_ENUM, I_XPROF, "Profile", 0); add(G_XVTR, K_STR, I_XNAME, "Name", "xvtr"); add(G_XVTR, K_NUM, I_XIF, "Radio IF (kHz)", "xvtr");
    add(G_XVTR, K_NUM, I_XRF, "Transverter RF (kHz)", "xvtr"); add(G_XVTR, K_RO, I_XLO, "LO (kHz)", 0); add(G_XVTR, K_NUM, I_XERR, "LO error (Hz)", "xvtr");
    add(G_XVTR, K_NUM, I_XTXD, "TX delay (ms)", "xvtr"); add(G_XVTR, K_NUM, I_XPWR, "Power limit (mW)", "xvtr"); add(G_XVTR, K_RO, I_XTX, "Transmit", 0);
    add(G_XVTR, K_ACT, I_XSCREEN, "Profile screen", 0);
    add(G_XVTR, K_ENUM, I_CIVXVRF, "CI-V frequency", 0);         /* 20261223v04: the RT-core's civxvrf - what CI-V reports on a TRV band (IF / RF) */
    add(G_CAL, K_RO, I_CALSRC, "S-meter table", 0);
    for (int r = 0; r < smeter_cal_rows() && r < MENU_CAL_ROWS; r++) {
        uint32_t hi; int off, pre, pre2, att;
        smeter_cal_get(r, &hi, &off, &pre, &pre2, &att);
        if (hi == 0xFFFFFFFFu) snprintf_(cal_name[r], sizeof cal_name[r], "above");
        else if (hi < 1000000u) snprintf_(cal_name[r], sizeof cal_name[r], "<= %u kHz", hi / 1000u);
        else if (hi % 1000000u) snprintf_(cal_name[r], sizeof cal_name[r], "<= %u.%u MHz", hi / 1000000u, hi / 100000u % 10u);
        else snprintf_(cal_name[r], sizeof cal_name[r], "<= %u MHz", hi / 1000000u);
        add(G_CAL, K_RO, I_CAL + r, cal_name[r], 0);
    }
    add(G_SYSTEM, K_RO, I_FW, "Firmware", 0); add(G_SYSTEM, K_RO, I_APIV, "API", 0); add(G_SYSTEM, K_RO, I_DSPRUN, "IF-DSP running", 0);
    add(G_SYSTEM, K_ACT, I_SAVE, "Keep settings", 0); add(G_SYSTEM, K_ACT, I_BOOTMENU, "Boot menu (restart)", 0);
    add(G_SYSTEM, K_RO, I_RESTORE, "Restore ICOM", 0); add(G_SYSTEM, K_ACT, I_UIRELOAD, "Reload layouts", 0); add(G_SYSTEM, K_RO, I_UIERR, "Layout errors", 0);
    add(G_SYSTEM, K_RO, I_CHG, "Charger", 0);                      /* 20261216: the charge manager's state (EV_POWER, radio.c) */
    add(G_SYSTEM, K_ENUM, I_APO, "Auto power off", "apo");         /* 20261222v94 (owner): OFF | 30 | 60 | 90 | 120 min of no operator activity (ICOM's list; idle.c) */
    add(G_SYSTEM, K_INT, I_CIVADDR, "CI-V address", 0); add(G_SYSTEM, K_BOOL, I_CIVTRV, "CI-V transceive", 0);   /* 20261223v04: the RT-core's civaddr / civtrv / civecho (stock SET > Connectors > CI-V) */
    add(G_SYSTEM, K_BOOL, I_CIVECHO, "CI-V USB echo back", 0); add(G_SYSTEM, K_BOOL, I_CIVDGPUSH, "CI-V decode push", 0);   /* (civdgpush: new decode lines sent unsolicited, 7F 11) */
    add(G_SYSTEM, K_ACT, I_OTA, "Firmware update", 0);            /* 20261224: MENU > System > Firmware update (rtcore/ota.c: the GitHub releases, docs/OTA.md) */
    add(G_OTA, K_ACT, I_OTACHK, "Check for releases", 0); add(G_OTA, K_ENUM, I_OTAREL, "Release", 0); add(G_OTA, K_ENUM, I_OTAVAR, "Package", 0);
    add(G_OTA, K_ENUM, I_OTAGET, "Install", 0); add(G_OTA, K_RO, I_OTASTAT, "Status", 0);
    add(G_DIAG, K_BOOL, I_CWPRAC, "Practice (side tone)", "cwprac"); add(G_DIAG, K_ENUM, I_CWMODE, "Keyer mode", "cwmode");
    add(G_DIAG, K_INT, I_CWWPM, "Speed (wpm)", "cwwpm"); add(G_DIAG, K_INT, I_CWWT, "Weight", "cwweight"); add(G_DIAG, K_INT, I_CWRATIO, "Dot / dash ratio", "cwratio");
    add(G_DIAG, K_BOOL, I_CWREV, "Paddle reverse", "cwrev"); add(G_DIAG, K_INT, I_CWPITCH, "Pitch (Hz)", "cwpitch"); add(G_DIAG, K_INT, I_CWLVL, "Level (%)", "cwlevel");
    add(G_DIAG, K_INT, I_CWBKIN, "Break-in (semi)", "cwbkin");    /* v12: 0 = off (PTT only), else the delay x 10 ms */
    add(G_DIAG, K_RO, I_CWTONE, "Side tone by", 0);
    add(G_EQ, K_BOOL, I_EQTXON, "TX EQ (mic)", "eqtx"); add(G_EQ, K_INT, I_EQTXL, "TX low 200 Hz", "eqtxl");   /* v21 */
    add(G_EQ, K_INT, I_EQTXM, "TX mid 1 kHz", "eqtxm"); add(G_EQ, K_INT, I_EQTXH, "TX high 2 kHz", "eqtxh");
    add(G_EQ, K_BOOL, I_MGATE, "Mic noise gate", "micgate");
    add(G_EQ, K_BOOL, I_EQRXON, "RX EQ (speaker)", "eqrx"); add(G_EQ, K_INT, I_EQRXL, "RX low 200 Hz", "eqrxl");
    add(G_EQ, K_INT, I_EQRXM, "RX mid 1 kHz", "eqrxm"); add(G_EQ, K_INT, I_EQRXH, "RX high 2.5 kHz", "eqrxh");
    add(G_HIDE, K_ENUM, I_FIL, "Filter", 0);
    /* M4: the keys of these are the RT-core's (net_put below), not the managed list: no key here. v04: Mode (off / station /
     * access point) first, then the rows of the mode only (wl_shown), the TCP rows in both, Status last */
    add(G_WLAN, K_ENUM, I_WLON, "Mode", 0); add(G_WLAN, K_ENUM, I_WLSCAN, "Search networks", 0);
    add(G_WLAN, K_STR, I_WLSSID, "SSID", 0); add(G_WLAN, K_STR, I_WLPASS, "Password", 0); add(G_WLAN, K_ENUM, I_WLSEC, "Security", 0);
    add(G_WLAN, K_STR, I_WLAPSSID, "AP SSID", 0); add(G_WLAN, K_STR, I_WLAPPASS, "AP password", 0); add(G_WLAN, K_ENUM, I_WLAPSEC, "AP security", 0);
    add(G_WLAN, K_INT, I_WLAPCH, "AP channel", 0);
    add(G_WLAN, K_INT, I_WLPORT, "TCP port", 0);     /* (owner 2026-12-18: no "TCP control" row, always on) */
    add(G_WLAN, K_BOOL, I_WLPTT, "CI-V PTT", 0); add(G_WLAN, K_RO, I_WLSTAT, "Status", 0);
    add(G_BT, K_BOOL, I_BTON, "Bluetooth", 0); add(G_BT, K_STR, I_BTNAME, "Name", 0); add(G_BT, K_STR, I_BTPIN, "PIN", 0);
    add(G_BT, K_BOOL, I_BTCTRL, "Control", 0); add(G_BT, K_BOOL, I_BTPTT, "CI-V PTT", 0); add(G_BT, K_RO, I_BTSTAT, "Status", 0);                       /* v24: the MULTI pop-up's FIL1..3 (the mode's filter, as the FIL key) */
    add(G_BT, K_ACT, I_BTHS, "Headset", 0);                        /* 20261216v05: MENU > Bluetooth > Headset (the RT-core's bths* keys) */
    add(G_BT, K_BOOL, I_BTECHO, "CI-V echo back", 0);               /* 20261223v04: the RT-core's btecho (stock Data Device Set > Serialport Function: CI-V Echo Back ON / OFF); last, after Headset */
    add(G_BT, K_ACT, I_BTPAIR, "Pairing (120 s)", 0);              /* 20261224: the pairing window (as the console's `bt discoverable`); last: the rows before keep their places */
    add(G_BTHS, K_ENUM, I_HSSCAN, "Search", 0); add(G_BTHS, K_ACT, I_HSCONN, "Connect", 0); add(G_BTHS, K_ACT, I_HSDISC, "Disconnect", 0);
    add(G_BTHS, K_BOOL, I_HSAUTO, "Auto connect", 0); add(G_BTHS, K_ENUM, I_HSAF, "Audio", 0); add(G_BTHS, K_INT, I_HSLVL, "AF level", 0);
    add(G_BTHS, K_INT, I_HSMIC, "Mic gain (dB)", 0);                /* 20261216v07: bthsmic, the IF-DSP's BT MOD gain (7E 0A) */
    add(G_BTHS, K_ENUM, I_HSPTT, "PTT", 0); add(G_BTHS, K_ENUM, I_HSTOT, "PTT time-out", 0); add(G_BTHS, K_ENUM, I_HSIDLE, "Audio off after", 0);
    add(G_BTHS, K_RO, I_HSSTAT, "Status", 0);
    /* 20261218: MENU > Time - the RT-core's keys timesrc / gpson / ntpsrv (stored there, applied at once), the actions, one status
     * row per source (SETTINGS_GET timestat / timegps / timentp / timedcf / timeecz every second while the group is shown) */
    add(G_TIME, K_ENUM, I_TMSRC, "Source", 0); add(G_TIME, K_RO, I_TMSTAT, "Time now", 0);
    add(G_TIME, K_BOOL, I_TMGPS, "GPS receiver", 0); add(G_TIME, K_RO, I_TMSGPS, "GPS", 0);
    add(G_TIME, K_STR, I_TMNTP, "NTP server", 0); add(G_TIME, K_ACT, I_TMNTPSYNC, "NTP: sync now", 0); add(G_TIME, K_RO, I_TMSNTP, "NTP", 0);
    add(G_TIME, K_ACT, I_TMDCF, "DCF77: sync now", 0); add(G_TIME, K_RO, I_TMSDCF, "DCF77", 0);
    add(G_TIME, K_ACT, I_TMECZ, "e-CzasPL: sync now", 0); add(G_TIME, K_RO, I_TMSECZ, "e-CzasPL", 0);
    add(G_TIME, K_ACT, I_GPSSCR, "GPS screen", 0);                 /* 20261220 (gnssview.c; also MENU > Display) */
    /* 20261218: MENU > Spots - the RT-core's keys mycall / mygrid / pskrep / wsprnet (rtcore/spot.c: the decodes to PSKReporter and
     * WSPRnet over the WLAN station), the status row = SETTINGS_GET spotstat every second while the group is shown */
    add(G_SPOT, K_STR, I_SPCALL, "My call", 0); add(G_SPOT, K_STR, I_SPGRID, "My locator", 0); add(G_SPOT, K_RO, I_SPLOC, "Locator in use", 0);   /* (owner: auto = GPS) */
    add(G_SPOT, K_BOOL, I_SPPSK, "PSKReporter", 0); add(G_SPOT, K_BOOL, I_SPWSPR, "WSPRnet (WSPR)", 0); add(G_SPOT, K_RO, I_SPSTAT, "Status", 0);
    for (int k = 0; k < aprs_m_n() && k < 32; k++) add(G_APRS, aprs_m_kind(k), I_APRS0 + k, aprs_m_name(k), 0);   /* 20261218: MENU > APRS (aprs.c: keys aprs*, dprs*) */
}
/* v24: the QUICK list (the GROUP screen with set_grp = G_QUICK) and the MULTI pop-up's lists: item ids, looked up in it[] */
static const uint16_t quick_ids[] = { I_TXPWR, I_MICG, I_TXBW, I_MGATE, I_EQTXON, I_EQRXON, I_AGC, I_SPAN, I_REF, I_TXEN, I_SPLIT, I_QSPLIT, I_REC };   /* (20261225: + Record, the recorder) */   /* (20261218: + SPLIT, Quick split) */
static const uint16_t mp_home[] = { I_TXPWR, I_MICG, I_FIL, I_AGC }, mp_scope[] = { I_SPAN, I_REF, I_3D };
static int k_of(int id) { for (int k = 0; k < n_it; k++) if (it[k].id == id) return k; return -1; }
static int num(const char *s, int lo, int hi, int *v);           /* (below: a decimal in lo..hi) */

/* ---------------------------------------------------------------- M4: WLAN / Bluetooth (the RT-core's keys) */
int rad_wl_on, rad_wl_sec = 2, rad_wl_port = 50705, rad_wl_ctrl, rad_wl_ptt, rad_wl_haspass;   /* (the defaults of main/firmware/rtcore/wlancfg.c; v04: rad_wl_on = the mode 0 / 1 / 2) */
int rad_wl_apsec = 1, rad_wl_apch = 6, rad_wl_aphaspass;            /* v04: the access point (apsec 0 open, 1 WPA2) */
int rad_bt_on, rad_bt_ctrl, rad_bt_ptt, rad_bt_haspin;
int rad_hs_auto = 1, rad_hs_af = 1, rad_hs_lvl = 40, rad_hs_mic = 20, rad_hs_pttm = 1, rad_hs_tot = 180, rad_hs_idle;   /* (20261216v07: rad_hs_mic) */   /* 20261216v05: the headset (defaults of btcfg.c) */
char rad_hs_stat[64] = "?";
char rad_wl_ssid[33], rad_wl_apssid[33], rad_bt_name[17], rad_wl_stat[64] = "?", rad_bt_stat[64] = "?";
uint32_t net_puts;                                                  /* (tests) SETTINGS_PUT of WLAN / Bluetooth keys sent */
static const char *const k_sec[3] = { "open", "wep", "wpa2" };
/* 20261218: MENU > Time (defaults of rtcore/utc.c: auto, GPS receiver off, pool.ntp.org) */
int rad_tm_src, rad_tm_gps;
char rad_tm_ntp[49], rad_tm_stat[5][64] = { "?", "?", "?", "?", "?" };
static const char *const k_tmsrc[6] = { "auto", "gps", "ntp", "dcf77", "eczas", "rtc" }, *const l_tmsrc[6] = { "Auto (best)", "GPS only", "NTP only", "DCF77 only", "e-CzasPL only", "RTC only" };
static const char *const tm_keys[5] = { "timestat", "timegps", "timentp", "timedcf", "timeecz" };
int ts_start(int kind); void ts_stop(void); int ts_active(void); void ts_poll(uint32_t now); int ts_text(int kind, char *o, int cap);   /* timesync.c */
/* 20261218: MENU > Spots (defaults of rtcore/spot.c: no call, no locator, both services off) */
int rad_sp_psk, rad_sp_wspr;
char rad_sp_call[13], rad_sp_grid[7], rad_sp_stat[64] = "?", rad_sp_loc[64] = "?";   /* (rad_sp_grid "" = auto: the GPS fix) */
/* 20261218v29: the SEND jack (defaults of rtcore/tx.c: output on, input on, TX delay OFF in every band group) */
int rad_send_out = 1, rad_send_in = 1, rad_txd[4];
int rad_civ_addr = 0xA4, rad_civ_trv = 1, rad_civ_echo, rad_bt_echo, rad_civ_xvrf, rad_civ_dgpush;   /* 20261223v04: the defaults of rtcore/civ.c (civaddr / civtrv / civecho / btecho / civxvrf) */
static struct { const char *key; int *v; int sent; } net_int[] = {      /* sent = the value the RT-core has (loaded / last PUT) */
    { "wlan", &rad_wl_on, 0 }, { "wlansec", &rad_wl_sec, 2 }, { "wlanport", &rad_wl_port, 50705 }, { "wlanctrl", &rad_wl_ctrl, 0 },
    { "wlanptt", &rad_wl_ptt, 0 }, { "wlanapsec", &rad_wl_apsec, 1 }, { "wlanapch", &rad_wl_apch, 6 },
    { "bt", &rad_bt_on, 0 }, { "btctrl", &rad_bt_ctrl, 0 }, { "btptt", &rad_bt_ptt, 0 },
    { "bthsauto", &rad_hs_auto, 1 }, { "bthsaf", &rad_hs_af, 1 }, { "bthslvl", &rad_hs_lvl, 40 }, { "bthsmic", &rad_hs_mic, 20 }, { "bthsptt", &rad_hs_pttm, 1 },   /* 20261216v05 */
    { "bthstot", &rad_hs_tot, 180 }, { "bthsidle", &rad_hs_idle, 0 },
    { "timesrc", &rad_tm_src, 0 }, { "gpson", &rad_tm_gps, 0 },     /* (20261218) */
    { "pskrep", &rad_sp_psk, 0 }, { "wsprnet", &rad_sp_wspr, 0 },  /* (20261218: MENU > Spots) */
    { "sendout", &rad_send_out, 1 }, { "sendin", &rad_send_in, 1 }, { "txdelayhf", &rad_txd[0], 0 }, { "txdelay50", &rad_txd[1], 0 },
    { "txdelay144", &rad_txd[2], 0 }, { "txdelay430", &rad_txd[3], 0 }, { "txair", &rad_tx_air, 0 }, { "region", &rad_tx_reg, 1 },
    { "civaddr", &rad_civ_addr, 0xA4 }, { "civtrv", &rad_civ_trv, 1 }, { "civecho", &rad_civ_echo, 0 }, { "btecho", &rad_bt_echo, 0 }, { "civxvrf", &rad_civ_xvrf, 0 }, { "civdgpush", &rad_civ_dgpush, 0 } };   /* (20261223v04: CI-V) */   /* (20261218v29: the SEND jack, the airband unlock) */
static uint32_t net_stat_t;
static void net_cmd(int put, const char *k, const char *v)
{
    char kv[O705_SETTING_MAX];
    memset(kv, 0, sizeof kv);
    if (put) snprintf_(kv, (int)sizeof kv, "%s=%s", k, v); else snprintf_(kv, (int)sizeof kv, "%s", k);
    app_cmd(put ? O705_MSG_SETTINGS_PUT : O705_MSG_SETTINGS_GET, kv, sizeof kv, 0);
    memset(kv, 0, sizeof kv);                                       /* (a password: no copy left on the stack) */
}
static int bt_stat_has(const char *w)                               /* 20261224: btstat contains w (MENU > Bluetooth > Pairing) */
{
    for (const char *h = rad_bt_stat; *h; h++) { const char *a = h, *b = w; while (*b && *a == *b) { a++; b++; } if (!*b) return 1; }
    return 0;
}
#define bt_pairing_on() bt_stat_has("pairing on")
#define bt_ready() (bt_stat_has("ready") || bt_stat_has("link from"))   /* (btsvc_stat: READY with or without a data link) */
static void net_put(const char *k, const char *v)                  /* one key to the RT-core (stored + applied there) */
{
    net_cmd(1, k, v);
    net_puts++; net_stat_t = 0;                                     /* (the status again soon) */
}
static void net_sent(int *v) { for (unsigned i = 0; i < sizeof net_int / sizeof net_int[0]; i++) if (net_int[i].v == v) net_int[i].sent = *v; }
static void net_flush(void)                                         /* every changed on/off / choice / number: SETTINGS_PUT */
{
    for (unsigned i = 0; i < sizeof net_int / sizeof net_int[0]; i++) {
        char v[12];
        if (*net_int[i].v == net_int[i].sent) continue;
        if (net_int[i].v == &rad_wl_sec) snprintf_(v, sizeof v, "%s", k_sec[rad_wl_sec % 3]);
        else if (net_int[i].v == &rad_wl_apsec) snprintf_(v, sizeof v, "%s", rad_wl_apsec ? "wpa2" : "open");
        else if (net_int[i].v == &rad_tm_src) snprintf_(v, sizeof v, "%s", k_tmsrc[rad_tm_src % 6]);    /* (20261218) */
        else snprintf_(v, sizeof v, "%d", *net_int[i].v);
        net_put(net_int[i].key, v);
        net_int[i].sent = *net_int[i].v;
    }
}
/* v04: MENU > WLAN > Search networks - the RT-core scans (SETTINGS_PUT wlanscan=1); SETTINGS_GET wlanscan every 0.5 s while the
 * list is shown ("busy" / the count / why not), then wlanscan0.. ("rssi,open|wep|wpa2,ssid", strongest first); a pick sets the
 * network (wlansec, then the password editor for a secured one, wlanssid last: the RT-core joins once its profile is complete) */
#define SCAN_N 12
static struct { char ssid[33]; int rssi, sec; } scan_net[SCAN_N];
static int scan_st, scan_n, scan_got, scan_mask;                    /* st: 0 none, 1 searching, 2 the entries asked, 3 done, 4 refused / failed */
static char scan_why[40], pick_ssid[33]; static int pick_sec, pick_on;
static uint32_t scan_t;
static int scan_rows(void) { return scan_st == 3 && scan_n > 0 ? scan_n : 1; }
static void scan_label(int i, char *o, int cap)
{
    if (scan_st == 3 && scan_n > 0 && i >= 0 && i < scan_n)
        snprintf_(o, cap, "%s %d dBm %s", scan_net[i].ssid, scan_net[i].rssi, scan_net[i].sec == 0 ? "open" : scan_net[i].sec == 1 ? "WEP" : "WPA2");
    else if (scan_st == 3) snprintf_(o, cap, "no networks found");
    else if (scan_st == 4) snprintf_(o, cap, "%s", scan_why);
    else snprintf_(o, cap, "searching ...");
}
static void scan_start(void) { scan_st = 1; scan_n = scan_got = 0; scan_mask = 0; scan_t = 0; net_cmd(1, "wlanscan", "1"); }
static int scan_load(const char *k, const char *v)                 /* EV_SETTING wlanscan / wlanscan<n>: 1 = taken */
{
    int i = 0;
    if (k[0] != 'w' || k[1] != 'l' || k[2] != 'a' || k[3] != 'n' || k[4] != 's' || k[5] != 'c' || k[6] != 'a' || k[7] != 'n') return 0;
    if (!k[8]) {
        if (scan_st != 1) return 1;
        if (streq(v, "busy") || !v[0]) return 1;
        if (v[0] >= '0' && v[0] <= '9') {
            for (const char *q = v; *q >= '0' && *q <= '9'; q++) i = i * 10 + (*q - '0');
            scan_n = i > SCAN_N ? SCAN_N : i; scan_got = 0; scan_mask = 0;
            if (!scan_n) scan_st = 3;
            else { scan_st = 2; for (int j = 0; j < scan_n; j++) { char kk[16]; snprintf_(kk, sizeof kk, "wlanscan%d", j); net_cmd(0, kk, 0); } }
        } else { scan_st = 4; snprintf_(scan_why, sizeof scan_why, "%s", v); }
        rad_ui_mark();
        return 1;
    }
    for (const char *q = k + 8; *q; q++) { if (*q < '0' || *q > '9') return 1; i = i * 10 + (*q - '0'); }
    if (scan_st != 2 || i >= scan_n || (scan_mask >> i & 1)) return 1;
    {   /* "rssi,sec,ssid" */
        int r = 0, neg = 0; const char *q = v;
        if (*q == '-') { neg = 1; q++; }
        while (*q >= '0' && *q <= '9') r = r * 10 + (*q++ - '0');
        if (*q++ != ',') return 1;
        scan_net[i].rssi = neg ? -r : r;
        scan_net[i].sec = q[0] == 'o' ? 0 : q[0] == 'w' && q[2] == 'p' ? 1 : 2;      /* open / wep / wpa2 */
        while (*q && *q != ',') q++;
        if (*q == ',') q++;
        snprintf_(scan_net[i].ssid, sizeof scan_net[i].ssid, "%s", q);
    }
    scan_mask |= 1 << i;
    if (++scan_got >= scan_n) { scan_st = 3; rad_ui_mark(); }
    return 1;
}
/* 20261216v05: MENU > Bluetooth > Headset > Search - as the WLAN scan: SETTINGS_PUT bthsscan=1 (the RT-core sends 02 00), SETTINGS_GET
 * bthsscan every 0.5 s while the list is shown ("busy" / the count / why not), then bthsscan0.. ("name,address"); a pick + OK =
 * SETTINGS_PUT bthspick=<n> (the RT-core pairs it and connects it with HFP, HSP as the fall-back) */
#define HSCAN_N 10
static struct { char name[17], bd[18]; } hs_net[HSCAN_N];
static int hs_scan_st, hs_scan_n, hs_scan_got, hs_scan_mask;       /* st: 0 none, 1 searching, 2 the entries asked, 3 done, 4 refused */
static char hs_scan_why[40];
static uint32_t hs_scan_t;
static int hs_scan_rows(void) { return hs_scan_st == 3 && hs_scan_n > 0 ? hs_scan_n : 1; }
static void hs_scan_label(int i, char *o, int cap)
{
    if (hs_scan_st == 3 && hs_scan_n > 0 && i >= 0 && i < hs_scan_n) snprintf_(o, cap, "%s  %s", hs_net[i].name, hs_net[i].bd);
    else if (hs_scan_st == 3) snprintf_(o, cap, "no headsets found");
    else if (hs_scan_st == 4) snprintf_(o, cap, "%s", hs_scan_why);
    else snprintf_(o, cap, "searching ... (headset in pairing mode)");
}
static void hs_scan_start(void) { hs_scan_st = 1; hs_scan_n = hs_scan_got = 0; hs_scan_mask = 0; hs_scan_t = 0; net_cmd(1, "bthsscan", "1"); }
static int hs_scan_load(const char *k, const char *v)              /* EV_SETTING bthsscan / bthsscan<n>: 1 = taken */
{
    int i = 0;
    if (k[0] != 'b' || k[1] != 't' || k[2] != 'h' || k[3] != 's' || k[4] != 's' || k[5] != 'c' || k[6] != 'a' || k[7] != 'n') return 0;
    if (!k[8]) {
        if (hs_scan_st != 1) return 1;
        if (streq(v, "busy") || !v[0]) return 1;
        if (v[0] >= '0' && v[0] <= '9') {
            for (const char *q = v; *q >= '0' && *q <= '9'; q++) i = i * 10 + (*q - '0');
            hs_scan_n = i > HSCAN_N ? HSCAN_N : i; hs_scan_got = 0; hs_scan_mask = 0;
            if (!hs_scan_n) hs_scan_st = 3;
            else { hs_scan_st = 2; for (int j = 0; j < hs_scan_n; j++) { char kk[16]; snprintf_(kk, sizeof kk, "bthsscan%d", j); net_cmd(0, kk, 0); } }
        } else { hs_scan_st = 4; snprintf_(hs_scan_why, sizeof hs_scan_why, "%s", v); }
        rad_ui_mark();
        return 1;
    }
    for (const char *q = k + 8; *q; q++) { if (*q < '0' || *q > '9') return 1; i = i * 10 + (*q - '0'); }
    if (hs_scan_st != 2 || i >= hs_scan_n || (hs_scan_mask >> i & 1)) return 1;
    {   /* "name,address" (the name may hold a comma: the address is the last 17 characters) */
        int L = (int)strlen(v), nl = L > 18 ? L - 18 : 0;
        if (nl > 16) nl = 16;
        memcpy(hs_net[i].name, v, (size_t)nl); hs_net[i].name[nl] = 0;
        snprintf_(hs_net[i].bd, sizeof hs_net[i].bd, "%s", L >= 17 ? v + L - 17 : "");
    }
    hs_scan_mask |= 1 << i;
    if (++hs_scan_got >= hs_scan_n) { hs_scan_st = 3; rad_ui_mark(); }
    return 1;
}
/* 20261224: MENU > System > Firmware update (rtcore/ota.c, docs/OTA.md) - the RT-core's keys, none stored: otacheck=1 reads the GitHub
 * release list; SETTINGS_GET otalist ("busy" / the count / why not) and otastat every second while the group is shown, then otarel0..
 * ("tag,fw,date,flags,update bytes,bootloader bytes,bl x.y"; flags I installed, N newer, O older, P pre-release, X no package for this
 * radio, B a package with the bootloader); a pick = otapick=<n> at once, Package = otavar=upd|bl (upd after every pick), Install = a
 * confirmation list (Cancel first) and otaget=1 at OK. The RT-core restarts into the bootloader once the package is verified. */
static int choosing(void);
#define OTA_N 10
static struct { char tag[24], fw[12], fl[8], bl[6]; uint32_t sz, blsz; } ota_rel[OTA_N];
static int ota_n, ota_st, ota_got, ota_pick = -1, ota_var;         /* st: 0 none, 1 busy, 2 the entries asked, 3 in, 4 failed */
static char ota_stat[64] = "?", ota_why[48];
static int ota_rows(void) { return ota_st == 3 && ota_n > 0 ? ota_n : 1; }
static int ota_fl(int i, char c) { for (const char *q = ota_rel[i].fl; *q; q++) if (*q == c) return 1; return 0; }
static int ota_notes(int i, char *o, int cap)                       /* the confirmation's note rows (i < 0: their count) */
{
    const char *t[6]; int n = 0, p = ota_pick;
    if (p < 0 || p >= ota_n) return 0;
    if (ota_var) { t[n++] = "WARNING: rewrites the bootloader too"; t[n++] = "(power cut = flash programmer needed)"; }
    if (ota_fl(p, 'O')) t[n++] = "WARNING: older than installed (downgrade)";
    if (ota_fl(p, 'P')) t[n++] = "WARNING: a pre-release (nightly) build";
    if (ota_fl(p, 'I')) t[n++] = "note: this version is installed already";
    t[n++] = "SHA-256 checked, then the radio restarts";
    if (i >= 0 && i < n && o) snprintf_(o, cap, "%s", t[i]);
    return n;
}
static void ota_label(int id, int v, char *o, int cap)
{
    int p = ota_pick >= 0 && ota_pick < ota_n && ota_st == 3 ? ota_pick : -1;
    if (id == I_OTAREL) {
        if (ota_st == 3 && v >= 0 && v < ota_n) {
            if (ota_fl(v, 'X')) { snprintf_(o, cap, "%s - no package for this radio", ota_rel[v].tag); return; }
            snprintf_(o, cap, "%s %s %s%s", ota_rel[v].tag, ota_rel[v].fw, ota_fl(v, 'I') ? "installed" : ota_fl(v, 'N') ? "newer" : "older", ota_fl(v, 'P') ? ", pre-release" : "");
        } else if (!choosing() && p < 0) snprintf_(o, cap, "%s", ota_st == 3 ? "pick one" : ota_st == 1 || ota_st == 2 ? "reading ..." : ota_st == 4 ? ota_why : "Check for releases first");
        else snprintf_(o, cap, "%s", ota_st == 1 || ota_st == 2 ? "reading the list ..." : ota_st == 4 ? ota_why : "no list: Check for releases first");
        return;
    }
    if (id == I_OTAVAR) {
        if (v == 0) snprintf_(o, cap, "Update (no bootloader)");
        else snprintf_(o, cap, "Update with bootloader %s", p >= 0 && ota_rel[p].bl[0] ? ota_rel[p].bl : "(none here)");
        return;
    }
    if (v == 0 || p < 0) { snprintf_(o, cap, "%s", v == 0 ? "Cancel" : "pick a release first"); return; }
    if (v >= 2) { ota_notes(v - 2, o, cap); return; }
    snprintf_(o, cap, "Install %s %s, %u kB", ota_rel[p].tag, ota_var ? "+ bootloader" : "Update", (ota_var ? ota_rel[p].blsz : ota_rel[p].sz) / 1024u);
}
static void ota_say(void)                                           /* the warning of the confirmation (the message line: 40 characters) */
{
    int p = ota_pick;
    if (p < 0 || p >= ota_n) return;
    if (ota_var) rad_say("WARNING: rewrites the bootloader too!");
    else if (ota_fl(p, 'O')) rad_say("WARNING: older firmware (downgrade)");
    else if (ota_fl(p, 'P')) rad_say("WARNING: a pre-release (nightly) build");
    else if (ota_fl(p, 'I')) rad_say("this version is installed already");
    else rad_say("verified, then the radio restarts");
}
static int ota_load(const char *k, const char *v)                  /* EV_SETTING otalist / otarel<n> / otastat / otapick / otavar: 1 = taken */
{
    int i = 0;
    if (k[0] != 'o' || k[1] != 't' || k[2] != 'a') return 0;
    if (streq(k, "otastat")) { if (!streq(ota_stat, v)) { snprintf_(ota_stat, sizeof ota_stat, "%s", v); rad_ui_mark(); } return 1; }
    if (streq(k, "otapick")) { int neg = v[0] == '-'; for (const char *q = v + neg; *q >= '0' && *q <= '9'; q++) i = i * 10 + (*q - '0'); ota_pick = neg ? -1 : i; return 1; }
    if (streq(k, "otavar")) { ota_var = streq(v, "bl"); return 1; }
    if (streq(k, "otalist")) {
        if (streq(v, "busy")) { if (ota_st != 1) { ota_st = 1; ota_n = 0; ota_pick = -1; ota_var = 0; rad_ui_mark(); } return 1; }
        if (!v[0]) return 1;
        if (v[0] >= '0' && v[0] <= '9') {
            for (const char *q = v; *q >= '0' && *q <= '9'; q++) i = i * 10 + (*q - '0');
            if (ota_st == 2 || ota_st == 3) return 1;                   /* (asked / in already: a new Check makes it "busy" first) */
            ota_n = i > OTA_N ? OTA_N : i; ota_got = 0;
            if (!ota_n) { ota_st = 3; rad_ui_mark(); return 1; }
            ota_st = 2;
            for (int j = 0; j < ota_n; j++) { char kk[12]; snprintf_(kk, sizeof kk, "otarel%d", j); net_cmd(0, kk, 0); }
        } else if (ota_st != 4 || !streq(ota_why, v)) { ota_st = 4; snprintf_(ota_why, sizeof ota_why, "%s", v); rad_ui_mark(); }
        return 1;
    }
    if (k[3] == 'r' && k[4] == 'e' && k[5] == 'l') {
        const char *q = v; char *f[7]; char b[96]; int n = 0;
        for (const char *d = k + 6; *d; d++) { if (*d < '0' || *d > '9') return 1; i = i * 10 + (*d - '0'); }
        if (ota_st != 2 || i >= ota_n || (ota_got >> i & 1) || !v[0]) return 1;
        snprintf_(b, sizeof b, "%s", q);
        f[n++] = b;
        for (char *c = b; *c && n < 7; c++) if (*c == ',') { *c = 0; f[n++] = c + 1; }
        if (n < 7) return 1;
        snprintf_(ota_rel[i].tag, sizeof ota_rel[i].tag, "%s", f[0]); snprintf_(ota_rel[i].fw, sizeof ota_rel[i].fw, "%s", f[1]);
        snprintf_(ota_rel[i].fl, sizeof ota_rel[i].fl, "%s", f[3]);
        ota_rel[i].sz = 0; for (const char *d = f[4]; *d >= '0' && *d <= '9'; d++) ota_rel[i].sz = ota_rel[i].sz * 10u + (uint32_t)(*d - '0');
        ota_rel[i].blsz = 0; for (const char *d = f[5]; *d >= '0' && *d <= '9'; d++) ota_rel[i].blsz = ota_rel[i].blsz * 10u + (uint32_t)(*d - '0');
        snprintf_(ota_rel[i].bl, sizeof ota_rel[i].bl, "%s", ota_fl(i, 'B') ? f[6] : "");
        ota_got |= 1 << i;
        int got = 0; for (unsigned m = (unsigned)ota_got; m; m &= m - 1u) got++;   /* (no __builtin_popcount: app/ links no libgcc helper, fw-api boundary) */
        if (got >= ota_n) { ota_st = 3; rad_ui_mark(); }
        return 1;
    }
    return 1;
}
static int net_load(const char *k, const char *v)                  /* EV_SETTING of a WLAN / Bluetooth key: 1 = taken */
{
    int x = 0;
    if (ota_load(k, v)) return 1;                                   /* 20261224 */
    if (rec_ui_load(k, v)) return 1;                                /* 20261225: recstat / reclist / recfile<n> / recsplit / rectx */
    if (streq(k, "wlanstat") || streq(k, "btstat")) { char *d = k[0] == 'w' ? rad_wl_stat : rad_bt_stat; if (!streq(d, v)) { snprintf_(d, 64, "%s", v); rad_ui_mark(); } return 1; }
    if (streq(k, "bthsstat")) { if (!streq(rad_hs_stat, v)) { snprintf_(rad_hs_stat, sizeof rad_hs_stat, "%s", v); rad_ui_mark(); } return 1; }   /* 20261216v05 */
    if (hs_scan_load(k, v)) return 1;
    if (scan_load(k, v)) return 1;
    if (streq(k, "wlanssid")) { snprintf_(rad_wl_ssid, sizeof rad_wl_ssid, "%s", v); return 1; }
    if (streq(k, "wlanapssid")) { snprintf_(rad_wl_apssid, sizeof rad_wl_apssid, "%s", v); return 1; }
    if (streq(k, "btname")) { snprintf_(rad_bt_name, sizeof rad_bt_name, "%s", v); return 1; }
    if (streq(k, "wlanpass")) { rad_wl_haspass = v[0] != 0; return 1; }       /* ("***": the RT-core never gives it out) */
    if (streq(k, "wlanappass")) { rad_wl_aphaspass = v[0] != 0; return 1; }
    if (streq(k, "btpin")) { rad_bt_haspin = v[0] != 0; return 1; }
    if (streq(k, "ntpsrv")) { snprintf_(rad_tm_ntp, sizeof rad_tm_ntp, "%s", v); return 1; }   /* (20261218: "" = the default pool.ntp.org) */
    if (streq(k, "mycall")) { snprintf_(rad_sp_call, sizeof rad_sp_call, "%s", v); return 1; }  /* (20261218: MENU > Spots) */
    if (streq(k, "mygrid")) { snprintf_(rad_sp_grid, sizeof rad_sp_grid, "%s", streq(v, "auto") ? "" : v); return 1; }   /* ("auto" / "": from GPS) */
    if (streq(k, "spotloc")) { if (!streq(rad_sp_loc, v)) { snprintf_(rad_sp_loc, sizeof rad_sp_loc, "%s", v); rad_ui_mark(); } return 1; }
    if (streq(k, "spotstat")) { if (!streq(rad_sp_stat, v)) { snprintf_(rad_sp_stat, sizeof rad_sp_stat, "%s", v); rad_ui_mark(); } return 1; }
    for (int i = 0; i < 5; i++) if (streq(k, tm_keys[i])) { if (!streq(rad_tm_stat[i], v)) { snprintf_(rad_tm_stat[i], sizeof rad_tm_stat[i], "%s", v); rad_ui_mark(); } return 1; }
    for (unsigned i = 0; i < sizeof net_int / sizeof net_int[0]; i++) {
        if (!streq(k, net_int[i].key)) continue;
        if (!v[0]) return 1;                                        /* (not stored: the default stays) */
        if (net_int[i].v == &rad_wl_sec) { for (x = 0; x < 3 && !streq(v, k_sec[x]); x++) { } if (x == 3) return 1; }
        else if (net_int[i].v == &rad_wl_apsec) { if (streq(v, "open")) x = 0; else if (streq(v, "wpa2")) x = 1; else return 1; }
        else if (net_int[i].v == &rad_tm_src) { for (x = 0; x < 6 && !streq(v, k_tmsrc[x]); x++) { } if (x == 6) return 1; }   /* (20261218) */
        else { for (const char *q = v; *q; q++) { if (*q < '0' || *q > '9') return 1; x = x * 10 + (*q - '0'); if (x > 65535) return 1; } }
        *net_int[i].v = net_int[i].sent = x;
        return 1;
    }
    return 0;
}
static const char *const net_keys[] = { "wlan", "wlanssid", "wlanpass", "wlansec", "wlanport", "wlanctrl", "wlanptt", "wlanapssid", "wlanappass", "wlanapsec",
                                        "wlanapch", "bt", "btname", "btpin", "btctrl", "btptt", "wlanstat", "btstat",
                                        "bthsauto", "bthsaf", "bthslvl", "bthsmic", "bthsptt", "bthstot", "bthsidle", "timesrc", "gpson", "ntpsrv",
                                        "mycall", "mygrid", "pskrep", "wsprnet", "sendout", "sendin", "txdelayhf", "txdelay50", "txdelay144", "txdelay430", "txair", "region",
                                        "civaddr", "civtrv", "civecho", "btecho", "civxvrf", "civdgpush" };   /* (20261223v04: CI-V) */   /* (20261216v05: the headset; 20261218: MENU > Time, MENU > Spots; 20261218v29: the SEND jack) */
static int choosing(void);
static int e_k = -1;
static int kbd_ret = -1;                    /* 20261222v94: the screen (SC_GROUP / SC_XVTR) the open keyboard returns to, -1 = the back stack decides */
void set_poll(uint32_t t)                   /* (app_poll) the Status row of the group shown: SETTINGS_GET every second; the scan list */
{
    ts_poll(t);                                                     /* 20261218: a running long-wave sync (timesync.c) */
    fmr_menu_poll(t, set_grp == G_FMR && (ui_cur == SC_GROUP || choosing()));   /* 20261225: the memory status every second */
    rec_ui_poll(t, ui_cur == SC_GROUP && set_grp == G_RECL);        /* 20261225: the recorder's state (the indicator), its list */
    if (ui_cur == SC_GROUP && set_grp == G_TIME) {                  /* 20261218: MENU > Time - the five status rows every second */
        if (net_stat_t && t - net_stat_t < 1000u) return;
        net_stat_t = ms_stamp_of(t);
        for (int i = 0; i < 5; i++) net_cmd(0, tm_keys[i], 0);
        return;
    }
    if (ui_cur == SC_GROUP && set_grp == G_SPOT) {                  /* 20261218: MENU > Spots - the status row every second */
        if (net_stat_t && t - net_stat_t < 1000u) return;
        net_stat_t = ms_stamp_of(t);
        net_cmd(0, "spotloc", 0); net_cmd(0, "spotstat", 0);
        return;
    }
    if (set_grp == G_OTA && (ui_cur == SC_GROUP || (choosing() && it[e_k].id == I_OTAREL))) {   /* 20261224: Firmware update - the state every second */
        if (net_stat_t && t - net_stat_t < 1000u) return;
        net_stat_t = ms_stamp_of(t);
        net_cmd(0, "otastat", 0); net_cmd(0, "otalist", 0); net_cmd(0, "otapick", 0); net_cmd(0, "otavar", 0);
        return;
    }
    if (choosing() && it[e_k].id == I_WLSCAN) {                     /* v04: the scan's state every 0.5 s until the list is in */
        if (scan_st == 1 && (!scan_t || t - scan_t >= 500u)) { scan_t = ms_stamp_of(t); net_cmd(0, "wlanscan", 0); }
        return;
    }
    if (choosing() && it[e_k].id == I_HSSCAN) {                     /* 20261216v05: the headset search the same way */
        if (hs_scan_st == 1 && (!hs_scan_t || t - hs_scan_t >= 500u)) { hs_scan_t = ms_stamp_of(t); net_cmd(0, "bthsscan", 0); }
        return;
    }
    if (ui_cur != SC_GROUP || (set_grp != G_WLAN && set_grp != G_BT && set_grp != G_BTHS)) return;
    if (net_stat_t && t - net_stat_t < 1000u) return;
    net_stat_t = ms_stamp_of(t);
    net_cmd(0, set_grp == G_WLAN ? "wlanstat" : set_grp == G_BTHS ? "bthsstat" : "btstat", 0);
}
static int wl_shown(int k)                  /* v04: MENU > WLAN shows the rows of the mode only */
{
    if (it[k].g == G_RECL && it[k].id >= I_RECF0) return (int)(it[k].id - I_RECF0) < rec_ui_n;   /* 20261225: the recordings listed */
    if (it[k].g != G_WLAN) return 1;
    switch (it[k].id) {
    case I_WLON: case I_WLSTAT: return 1;
    case I_WLSCAN: case I_WLSSID: case I_WLPASS: case I_WLSEC: return rad_wl_on == 1;
    case I_WLAPSSID: case I_WLAPPASS: case I_WLAPSEC: case I_WLAPCH: return rad_wl_on == 2;
    default: return rad_wl_on != 0;                                 /* TCP port / control / CI-V PTT */
    }
}

/* ---------------------------------------------------------------- values: enum tables, ranges, get / set */
static const int v_hstot[] = { 30, 60, 120, 180, 300, 600 }, v_hsidle[] = { 0, 1, 2, 3, 5, 10, 30, 60 };   /* 20261216v05: headset PTT time-out / audio off after (s) */
static const int v_txd[] = { 0, 10, 15, 20, 25, 30 };              /* 20261218v29: TX delay (ms; 0 = OFF), stock IC-705 */
static const int v_apo[] = { 0, 30, 60, 90, 120 }, v_blt[] = { 0, 15, 30, 60, 180, 300 };   /* 20261222v94: auto power off (min; ICOM's list) / backlight timer (s); 0 = OFF */
static const int v_bl[] = { 5, 10, 20, 40, 60, 100 }, v_afl[] = { 32, 64, 128, 255 }, v_step[] = { 10, 100, 1000, 10000, 100000, 1000000 }, v_mstep[] = { 0, 1000, 5000, 10000, 100000 },
                 v_dial[] = { 1, 2, 4, 8 }, v_edge[] = { -1, 0, 4, 8, 16, 32 }, v_mrate[] = { 0, 2, 4, 8, 10 }, v_tmo[] = { 30, 60, 120, 180, 300, 600 };
static const char *const l_theme[] = { "DAY", "NIGHT", "PHOSPHOR", "AMBER" }, *const k_theme[] = { "day", "night", "phosphor", "amber" };
static const char *const l_home[] = { "MAIN", "ANALOG", "DUAL", "METER" }, *const k_home[] = { "main", "analog", "dual", "meter" };   /* (20261222v95: + METER) */
static const char *const l_uiset[] = { "built-in only", "SD card first" }, *const k_uiset[] = { "builtin", "sd" };
static const char *const l_agc[] = { "OFF", "FAST", "MID", "SLOW" }, *const k_agc[] = { "off", "fast", "mid", "slow" };
static const char *const l_3d[] = { "2D", "3D" }, *const l_rate[] = { "10 /s", "20 /s", "30 /s" };
static const char *const l_msel[MT_N] = { "S", "Po", "SWR", "ALC", "COMP", "Id", "Vin", "Vd (PA supply)", "Iin" }, *const l_style[] = { "BAR", "NEEDLE" }, *const k_style[] = { "bar", "needle" };
static const char *const k_dyn[] = { "fast", "analog", "slow" };
static const int v_rows3d[6] = { 32, 48, 64, 96, 128, 192 }, v_depth3d[4] = { 50, 60, 70, 80 }, v_amp3d[4] = { 30, 40, 50, 60 };
extern int rad_3d_rows, rad_3d_depth, rad_3d_amp;
static int idx_of(const int *t, int n, int v) { for (int i = 0; i < n; i++) if (t[i] == v) return i; return 0; }
#define N(a) (int)(sizeof a / sizeof a[0])
/* images on the card: [0] = ICOM's (IC553), then *.LDR / *.RBF found in \DIAG and \OPEN705 (or the configured file) */
static char img_path[2][10][40]; static int img_n[2] = { 1, 1 };
static void img_scan(int fpga) { img_n[fpga] = 1; }        /* (M1.5: the images are built in; no file system in main/firmware/app) */
static int img_cur(int fpga) { uint32_t *c; char *cur = rad_cfg_img(fpga, &c); for (int i = 0; i < img_n[fpga]; i++) if (streq(img_path[fpga][i], cur)) return i; return 0; }
#define APRS_ID(id) ((id) >= I_APRS0 && (id) < I_APRS_END)
#define FMR_ID(id) ((id) >= I_FM0 && (id) < I_FM_END)                 /* 20261225: MENU > Receiver > FM / repeater / memories (fmrep.c) */
static void enum_info(int id, int *n)
{
    if (APRS_ID(id)) { *n = aprs_m_enum_n(id - I_APRS0); return; }   /* 20261218 */
    if (FMR_ID(id)) { *n = fmr_m_enum_n(id - I_FM0); return; }     /* 20261225 */
    switch (id) {
    case I_BL: *n = N(v_bl); break;
    case I_APO: *n = N(v_apo); break;                               /* 20261222v94 */
    case I_BLT: *n = N(v_blt); break;
    case I_THEME: *n = 4; break;
    case I_HOME: *n = 4; break;
    case I_UISET: case I_3D: case I_MSTYLE: *n = 2; break;
    case I_FIL: *n = 3; break;                                      /* v24: FIL1..3 */
    case I_AFLIMIT: *n = N(v_afl); break;
    case I_AGC: *n = 4; break;
    case I_STEP: *n = N(v_step); break;
    case I_MSTEP: *n = N(v_mstep); break;
    case I_DIAL: *n = N(v_dial); break;
    case I_MICUD: *n = 2; break;
    case I_MICA: case I_MICB: *n = RAD_MICFN_N; break;
    case I_SPAN: *n = RAD_NSPAN; break;                             /* (the value: the zoom level, 0 = 2 MHz .. 8 = 6 kHz) */
    case I_WFSPEED: case I_3DSPEED: *n = 6; break;
    case I_SMOOTH: *n = 5; break;
    case I_WFMAP: *n = 3; break;
    case I_RANGE: *n = 4; break;
    case I_RATE: *n = 3; break;
    case I_EDGE: *n = N(v_edge); break;
    case I_MSEL: *n = MT_N; break;
    case I_MDYN: *n = MDYN_N; break;
    case I_MRATE: *n = N(v_mrate); break;
    case I_XPROF: *n = 4; break;
    case I_CIVXVRF: *n = 2; break;                                   /* 20261223v04: IF / RF */
    case I_CWMODE: *n = 5; break;
    case I_TXTMO: *n = N(v_tmo); break;
    case I_3DROWS: *n = N(v_rows3d); break;                       /* 20261219v11: up to 192 (owner: density in depth) */
    case I_3DDEPTH: case I_3DAMP: *n = 4; break;
    case I_DSPIMG: *n = img_n[0]; break;
    case I_WLSEC: *n = 3; break;
    case I_WLON: *n = 3; break;                                     /* v04: off / station / access point */
    case I_TMSRC: *n = 6; break;                                    /* 20261218: auto / gps / ntp / dcf77 / eczas / rtc */
    case I_WLAPSEC: *n = 2; break;
    case I_WLSCAN: *n = scan_rows(); break;
    case I_OTAREL: *n = ota_rows(); break;                        /* 20261224: the release list (MENU > System > Firmware update) */
    case I_OTAVAR: *n = 2; break;
    case I_RECSPLIT: *n = 4; break;                                 /* 20261225: off / 10 / 30 / 60 min */
    case I_OTAGET: *n = 2 + ota_notes(-1, 0, 0); break;              /* 20261224: Cancel, Install, then the notes / warnings (rows that install nothing) */
    case I_HSSCAN: *n = hs_scan_rows(); break;                     /* 20261216v05 */
    case I_HSAF: *n = 3; break;
    case I_HSPTT: *n = 4; break;
    case I_HSTOT: *n = N(v_hstot); break;
    case I_TXDHF: case I_TXD50: case I_TXD144: case I_TXD430: *n = N(v_txd); break;   /* 20261218v29 */
    case I_TXREG: *n = 4; break;                                    /* 20261222v93: IARU R1 / R2 / R3; 2026-12-22: + Japan */
    case I_HSIDLE: *n = N(v_hsidle); break;
    case I_FPGAIMG: *n = img_n[1]; break;
    case I_FMTM: case I_FMTONE: case I_FMDCS: case I_FMDCSP: *n = rad_fmt_n(id - I_FMTM); break;   /* 20261218 */
    default: *n = 2; break;
    }
}
static void int_info(int id, int *lo, int *hi, int *digits)        /* digits > 0: edited digit by digit (cursor) */
{
    *digits = 0;
    if (FMR_ID(id)) { fmr_m_range(id - I_FM0, lo, hi); return; }  /* 20261225: the offsets (kHz) */
    switch (id) {
    case I_AFSTART: *lo = 0; *hi = 255; break;
    case I_CIVADDR: *lo = 1; *hi = 0xDF; break;                     /* 20261223v04: 01h..DFh (stock) */
    case I_REF: *lo = -30; *hi = 30; break;
    case I_TIMEH: *lo = 0; *hi = 23; break;
    case I_TIMEM: *lo = 0; *hi = 59; break;
    case I_XRF: *lo = 0; *hi = 300000000; break;                    /* kHz: up to 300 GHz (20261218v30: K_NUM, typed) */
    case I_XIF: *lo = 0; *hi = 470000; break;                       /* (0 = the profile unused) */
    case I_XERR: *lo = -99999; *hi = 99999; break;
    case I_XTXD: *lo = 0; *hi = 500; break;                         /* ms: 0 off, else 10..500 (set_edit_ok refuses 1..9) */
    case I_XPWR: *lo = 0; *hi = 10000; break;
    case I_WLPORT: *lo = 1; *hi = 65535; *digits = 5; break;
    case I_WLAPCH: *lo = 1; *hi = 13; break;
    case I_HSLVL: *lo = 0; *hi = 100; break;                       /* 20261216v05 */
    case I_HSMIC: *lo = 0; *hi = 30; break;                        /* 20261216v07 */
    case I_CWWPM: *lo = 5; *hi = 50; break;
    case I_CWWT: *lo = 25; *hi = 75; break;
    case I_CWRATIO: *lo = 28; *hi = 45; break;
    case I_CWPITCH: *lo = 300; *hi = 900; break;
    case I_CWLVL: *lo = 0; *hi = 100; break;
    case I_TXPWR: case I_MICG: *lo = 0; *hi = 100; break;
    case I_CESSBL: *lo = 1; *hi = 12; break;                        /* 20261225 (issue 12): dB */
    case I_SPLITOFS: *lo = -9999; *hi = 9999; break;                /* 20261218: kHz (stock -9.999..+9.999 MHz) */
    case I_RITHZ: *lo = -9999; *hi = 9999; break;                   /* Hz */
    case I_CWBKIN: *lo = 0; *hi = 100; break;
    case I_EQTXL: case I_EQTXM: case I_EQTXH: case I_EQRXL: case I_EQRXM: case I_EQRXH: *lo = -10; *hi = 10; break;   /* v21: dB */
    default: *lo = 0; *hi = 1; break;
    }
}
static uint32_t utc_now(int *ok) { uint32_t e = 0; *ok = !m_gps_rtc_read(&e); return e - (uint32_t)(m_gps_tz() * 60); }
static int get(int id)
{
    int ok;
    if (APRS_ID(id)) return aprs_m_get(id - I_APRS0);             /* 20261218 */
    if (FMR_ID(id)) return fmr_m_get(id - I_FM0);                 /* 20261225 */
    switch (id) {
    case I_BL: return idx_of(v_bl, N(v_bl), rad_bl);
    case I_APO: return idx_of(v_apo, N(v_apo), idle_apo_min);       /* 20261222v94 */
    case I_BLT: return idx_of(v_blt, N(v_blt), idle_bl_s);
    case I_THEME: return rad_theme;
    case I_HOME: return ui_home == SC_ANALOG ? 1 : ui_home == SC_DUAL ? 2 : ui_home == SC_METER ? 3 : 0;
    case I_UISET: return rad_uiset;
    case I_KEYS: return rad_keys_on;
    case I_AA: return rad_aa;
    case I_AFSTART: return *rad_cfg_int("af");
    case I_MUTESTART: return *rad_cfg_int("mute");
    case I_BOOTMUTE: return rad_bootmute;
    case I_AFLIMIT: return idx_of(v_afl, N(v_afl), rad_aflimit);
    case I_USBAF: return mif_usb_af_get() != 0;
    case I_AGC: return rad_agc & 3;
    case I_STEP: return idx_of(v_step, N(v_step), rad_step);
    case I_MSTEP: return idx_of(v_mstep, N(v_mstep), rad_mstep);
    case I_DIAL: return idx_of(v_dial, N(v_dial), rad_dialdiv);
    case I_MICUD: return rad_micud != 0;
    case I_MICA: return rad_mica;
    case I_MICB: return rad_micb;
    case I_PRE: return rfp_preamp() != 0;
    case I_ATT: return rfp_att() != 0;
    case I_NB: return rad_nb;
    case I_NR: return rad_nr;
    case I_AUTO: case I_RUNALL: case I_PRIME: case I_RESTART: return *rad_cfg_int(id == I_AUTO ? "autostart" : id == I_RUNALL ? "runall" : id == I_PRIME ? "adcprime" : "restart");
    case I_SCOPE: return rad_scope;
    case I_SCOPEAUTO: return rad_scopeauto;
    case I_WFSPEED: return rad_wf_speed;
    case I_WFMAP: return rad_wfmap;
    case I_RANGE: return rad_scope_range;
    case I_3DSPEED: return rad_3d_speed;
    case I_ACC: return rad_scope_acc;
    case I_SMOOTH: return rad_scope_smooth;
    case I_3D: return rad_scope3d;
    case I_SPAN: return rad_zoom_level(rad_span);
    case I_REF: return rad_scope_ref;
    case I_FIL: return (rad_fil >= 1 && rad_fil <= 3 ? rad_fil : 2) - 1;
    case I_RATE: return rad_scope_rate - 1;
    case I_EDGE: return idx_of(v_edge, N(v_edge), rad_scope_clip);
    case I_MSEL: return rad_meter_sel;
    case I_MSTYLE: return rad_meter_style;
    case I_MDYN: return rad_meter_dyn;
    case I_MRATE: return idx_of(v_mrate, N(v_mrate), rad_meter_hz);
    case I_PEP: return rad_pep;
    case I_DBM: return rad_dbm;
    case I_MPEAK: return am_peak_on;
    case I_POCORR: return rad_pocorr;                               /* 20261228 (issue 16) */
    case I_XPROF: return ui_xv_cur;
    case I_XRF: return (int)ui_xv[ui_xv_cur].rf_khz;
    case I_XIF: return (int)ui_xv[ui_xv_cur].if_khz;
    case I_XERR: return ui_xv[ui_xv_cur].lo_err_hz;
    case I_XTXD: return ui_xv[ui_xv_cur].txdelay_ms;
    case I_XPWR: return ui_xv[ui_xv_cur].pwr_mw;
    case I_TIMEH: return (int)(utc_now(&ok) / 3600u % 24u);
    case I_TIMEM: return (int)(utc_now(&ok) / 60u % 60u);
    case I_DSPIMG: return img_cur(0);
    case I_FPGAIMG: return img_cur(1);
    case I_TLOG: return touch_log_on;
    case I_CWPRAC: return app_cwset.practice;
    case I_WIDESPAN: return rad_widespan;
    case I_3DROWS: return idx_of(v_rows3d, N(v_rows3d), rad_3d_rows);
    case I_3DDEPTH: return idx_of(v_depth3d, 4, rad_3d_depth);
    case I_3DAMP: return idx_of(v_amp3d, 4, rad_3d_amp);
    case I_CWMODE: return app_cwset.mode;
    case I_CWWPM: return app_cwset.wpm;
    case I_CWWT: return app_cwset.weight;
    case I_CWRATIO: return app_cwset.ratio;
    case I_CWREV: return app_cwset.reverse;
    case I_CWPITCH: return app_cwset.pitch;
    case I_CWLVL: return app_cwset.level;
    case I_TXEN: return rad_tx_en;
    case I_TXPMR: return rad_txpmr;                                 /* 20261218 */
    case I_FMTM: return rad_fmt_mode;
    case I_FMTONE: return rad_fmt_ct;
    case I_FMDCS: return rad_fmt_dcs;
    case I_FMDCSP: return rad_fmt_inv;
    case I_TXPWR: return rad_tx_pct;
    case I_SPLIT: return rad_split;                                 /* 20261218 */
    case I_SPLITOFS: return rad_qsplit_khz;
    case I_RIT: return rad_rit;
    case I_DTX: return rad_dtx;
    case I_RITHZ: return rad_rit_hz;
    case I_MICG: return rad_mic_gain;
    case I_TXBW: return rad_tx_bw == 2100 ? 0 : 1;
    case I_CESSB: return rad_cessb;                                 /* 20261225 (issue 12) */
    case I_CESSBL: return rad_cessb_lvl;
    case I_TXTMO: return idx_of(v_tmo, N(v_tmo), rad_tx_tmo);
    case I_CWBKIN: return rad_bkin;
    case I_EQTXON: case I_EQRXON: return rad_eq_on[EQ_K(id)];      /* v21 */
    case I_EQTXL: case I_EQTXM: case I_EQTXH: case I_EQRXL: case I_EQRXM: case I_EQRXH: return rad_eq[EQ_K(id)][EQ_B(id)];
    case I_MGATE: return rad_gate;
    case I_WLON: return rad_wl_on;
    case I_TMSRC: return rad_tm_src % 6;                            /* 20261218 */
    case I_TMGPS: return rad_tm_gps;
    case I_SPPSK: return rad_sp_psk;                                /* 20261218: MENU > Spots */
    case I_SPWSPR: return rad_sp_wspr;
    case I_WLAPSEC: return rad_wl_apsec;
    case I_WLAPCH: return rad_wl_apch;
    case I_WLSCAN: return -1;
    case I_OTAREL: return ota_pick; case I_OTAVAR: return ota_var; case I_OTAGET: return 0;   /* 20261224 */
    case I_WLSEC: return rad_wl_sec;
    case I_WLPORT: return rad_wl_port;
    case I_WLCTRL: return rad_wl_ctrl;
    case I_WLPTT: return rad_wl_ptt;
    case I_BTON: return rad_bt_on;
    case I_BTCTRL: return rad_bt_ctrl;
    case I_BTPTT: return rad_bt_ptt;
    case I_HSSCAN: return -1;                                       /* 20261216v05: the headset */
    case I_HSAUTO: return rad_hs_auto;
    case I_HSAF: return rad_hs_af;
    case I_HSLVL: return rad_hs_lvl;
    case I_HSMIC: return rad_hs_mic;
    case I_HSPTT: return rad_hs_pttm;
    case I_HSTOT: return idx_of(v_hstot, N(v_hstot), rad_hs_tot);
    case I_SENDOUT: return rad_send_out;                            /* 20261218v29: the SEND jack */
    case I_SENDIN: return rad_send_in;
    case I_TXAIR: return rad_tx_air;                                /* 20261218v29 */
    case I_RECTX: return rec_ui_tx; case I_RECSPLIT: return rec_ui_split >= 60 ? 3 : rec_ui_split >= 30 ? 2 : rec_ui_split >= 10 ? 1 : 0;   /* 20261225 */
    case I_CIVADDR: return rad_civ_addr; case I_CIVTRV: return rad_civ_trv; case I_CIVECHO: return rad_civ_echo;   /* 20261223v04 */
    case I_BTECHO: return rad_bt_echo; case I_CIVXVRF: return rad_civ_xvrf; case I_CIVDGPUSH: return rad_civ_dgpush;
    case I_TXREG: return rad_tx_reg >= 1 && rad_tx_reg <= O705_REGION_MAX ? rad_tx_reg - 1 : 0;   /* 20261222v93 (+ 4 Japan) */
    case I_TXDHF: case I_TXD50: case I_TXD144: case I_TXD430: return idx_of(v_txd, N(v_txd), rad_txd[id - I_TXDHF]);
    case I_HSIDLE: return idx_of(v_hsidle, N(v_hsidle), rad_hs_idle);
    default: return 0;
    }
}
static void rtc_set(int h, int m)           /* UTC hour / minute: the date and the time zone kept, seconds 0 */
{
    int ok; uint32_t u = utc_now(&ok), r;
    if (!ok) u = 0;
    u = u - u % 86400u + (uint32_t)h * 3600u + (uint32_t)m * 60u;
    r = (uint32_t)m_gps_rtc_write(u + (uint32_t)(m_gps_tz() * 60), 0xAA);
    rad_say(r ? "RTC not written (%d)" : "RTC set to %02d:%02d UTC", r ? (int)r : h, m);
}
static int stored(int id) { for (int i = 0; i < n_it; i++) if (it[i].id == id) return it[i].key != 0; return 0; }
static void put(int id, int v)
{
    int was_night = rad_night;
    if (APRS_ID(id)) { aprs_m_put(id - I_APRS0, v); return; }     /* 20261218 (stored by aprs.c) */
    if (FMR_ID(id)) { fmr_m_put(id - I_FM0, v); return; }       /* 20261225 (stored by fmrep.c) */
    switch (id) {
    case I_BL: rad_backlight(v_bl[v]); break;
    case I_APO: idle_apo_min = v_apo[(v < 0 ? 0 : v) % N(v_apo)]; break;   /* 20261222v94: stored at the menu's commit (key apo) */
    case I_BLT: idle_bl_s = v_blt[(v < 0 ? 0 : v) % N(v_blt)]; break;      /* (key bltimer) */
    case I_THEME: ui_theme_set(v); if (rad_night != was_night) rad_backlight(rad_night ? 10 : 60); break;
    case I_HOME: ui_home = v == 1 ? SC_ANALOG : v == 2 ? SC_DUAL : v == 3 ? SC_METER : SC_MAIN; break;
    case I_UISET: rad_uiset = v; ui_load(); break;
    case I_KEYS: rad_keys_on = v; break;
    case I_AA: rad_aa = v; rad_ui_fresh(); break;
    case I_AFSTART: *rad_cfg_int("af") = v; break;
    case I_MUTESTART: *rad_cfg_int("mute") = v; break;
    case I_BOOTMUTE: rad_bootmute = v; break;
    case I_AFLIMIT: rad_aflimit = v_afl[v]; if (rad_af > rad_aflimit) rad_set_af(rad_aflimit); break;
    case I_USBAF: mif_usb_af(v); break;
    case I_AGC: if (rad_on) { for (int k = 0; k < 4 && (rad_agc & 3) != v; k++) rad_agc_next(); } else rad_agc = v; break;
    case I_STEP: rad_step = v_step[v]; break;
    case I_MSTEP: rad_mstep = v_mstep[v]; break;
    case I_DIAL: rad_dialdiv = v_dial[v]; break;
    case I_MICUD: rad_micud = v != 0; break;
    case I_MICA: rad_mica = v; break;
    case I_MICB: rad_micb = v; break;
    case I_PRE: if (rad_on && (rfp_preamp() != 0) != v) rad_pre_toggle(); break;
    case I_ATT: if (rad_on && (rfp_att() != 0) != v) rad_att_toggle(); break;
    case I_NB: if (rad_on && rad_nb != v) rad_nb_toggle(); break;
    case I_NR: if (rad_on && rad_nr != v) rad_nr_toggle(); break;
    case I_AUTO: case I_RUNALL: case I_PRIME: case I_RESTART: *rad_cfg_int(id == I_AUTO ? "autostart" : id == I_RUNALL ? "runall" : id == I_PRIME ? "adcprime" : "restart") = v; break;
    case I_SCOPE: if (rad_on && rad_scope != v) rad_scope_set(v); break;
    case I_SCOPEAUTO: rad_scopeauto = v; break;
    case I_WFSPEED: rad_wf_speed = v; break;
    case I_WFMAP: rad_wfmap = v; rad_ui_fresh(); break;
    case I_RANGE: rad_scope_range = v; break;
    case I_3DSPEED: rad_3d_speed = v; break;
    case I_ACC: rad_scope_acc = v; break;
    case I_SMOOTH: rad_scope_smooth = v; break;
    case I_3D: rad_scope3d = v; break;
    case I_SPAN: rad_span = rad_span_of_level(v); if (rad_scope) mif_scope(rad_scope_rate, rad_span, 1); break;   /* (> 25 MHz: from 250 kHz) */
    case I_REF: rad_scope_ref = v; break;
    case I_FIL: for (int k = 0; k < 3 && rad_fil != v + 1 && rad_on; k++) rad_fil_next(); break;   /* (v24: refused while transmitting, as the FIL key) */
    case I_RATE: rad_scope_rate = v + 1; if (rad_scope) mif_scope(rad_scope_rate, rad_span, 1); break;
    case I_EDGE: rad_scope_clip = v_edge[v]; break;
    case I_MSEL: rad_meter_sel = v; rad_view_meter_reset(); break;
    case I_MSTYLE: rad_meter_style = v; rad_view_meter_reset(); break;
    case I_MDYN: rad_meter_dyn = v; break;
    case I_MRATE: rad_meter_hz = v_mrate[v]; break;
    case I_PEP: rad_pep = v; break;
    case I_DBM: rad_dbm = v; break;
    case I_MPEAK: am_peak_on = v != 0; rad_view_meter_reset(); break;
    case I_POCORR: rad_tx_pocorr(v != 0); break;                    /* 20261228 (issue 16) */
    case I_XPROF: ui_xv_cur = v; break;
    case I_XRF: ui_xv[ui_xv_cur].rf_khz = (uint32_t)v; xvtr_sync(); break;   /* (20261218v30: an active TRV band follows its profile) */
    case I_XIF: ui_xv[ui_xv_cur].if_khz = (uint32_t)v; xvtr_sync(); break;
    case I_XERR: ui_xv[ui_xv_cur].lo_err_hz = v; xvtr_sync(); break;
    case I_XTXD: ui_xv[ui_xv_cur].txdelay_ms = (uint16_t)v; xvtr_sync(); break;
    case I_XPWR: ui_xv[ui_xv_cur].pwr_mw = (uint16_t)v; xvtr_sync(); break;
    case I_TIMEH: { int ok; rtc_set(v, (int)(utc_now(&ok) / 60u % 60u)); } break;
    case I_TIMEM: { int ok; rtc_set((int)(utc_now(&ok) / 3600u % 24u), v); } break;
    case I_DSPIMG: case I_FPGAIMG: {
        int f = id == I_FPGAIMG; uint32_t *crc; char *p = rad_cfg_img(f, &crc);
        snprintf_(p, 64, "%s", img_path[f][v]); *crc = 0;
        break; }
    case I_TLOG: touch_log_on = v; break;
    case I_CWPRAC: app_cwset.practice = (uint8_t)v; cw_send(); break;
    case I_3DROWS: rad_3d_rows = v_rows3d[v >= 0 && v < N(v_rows3d) ? v : 2]; break;
    case I_3DDEPTH: rad_3d_depth = v_depth3d[v & 3]; break;
    case I_3DAMP: rad_3d_amp = v_amp3d[v & 3]; break;
    case I_WIDESPAN: { char kv[O705_SETTING_MAX]; memset(kv, 0, sizeof kv); rad_widespan = v; snprintf_(kv, (int)sizeof kv, "widespan=%d", v); app_cmd(O705_MSG_SETTINGS_PUT, kv, sizeof kv, 0); if (!rad_span_ok(rad_span)) { rad_span = 0; if (rad_scope) mif_scope(rad_scope_rate, rad_span, 1); } } break;
    case I_CWMODE: app_cwset.mode = (uint8_t)v; cw_send(); break;
    case I_CWWPM: app_cwset.wpm = (uint8_t)v; cw_send(); break;
    case I_CWWT: app_cwset.weight = (uint8_t)v; cw_send(); break;
    case I_CWRATIO: app_cwset.ratio = (uint8_t)v; cw_send(); break;
    case I_CWREV: app_cwset.reverse = (uint8_t)v; cw_send(); break;
    case I_CWPITCH: app_cwset.pitch = (uint16_t)v; cw_send(); break;
    case I_CWLVL: app_cwset.level = (uint8_t)v; cw_send(); break;
    case I_TXEN: rad_tx_enable(v); break;
    case I_TXPMR: rad_txpmr_set(v); break;                          /* 20261218 */
    case I_FMTM: rad_fmt_mode = v & 3; rad_fmt_apply(); break;
    case I_FMTONE: rad_fmt_ct = v; rad_fmt_apply(); break;
    case I_FMDCS: rad_fmt_dcs = v; rad_fmt_apply(); break;
    case I_FMDCSP: rad_fmt_inv = v != 0; rad_fmt_apply(); break;
    case I_TXPWR: rad_tx_pct = v; rad_tx_power_changed(); break;
    case I_SPLIT: if (rad_split != (v != 0)) rad_split_set(v); break;   /* 20261218 */
    case I_SPLITOFS: rad_qsplit_khz = v < -9999 ? -9999 : v > 9999 ? 9999 : v; break;
    case I_RIT: if (rad_rit != (v != 0)) rad_rit_set(v); break;
    case I_DTX: if (rad_dtx != (v != 0)) rad_dtx_set(v); break;
    case I_RITHZ: rad_shift_set(v); break;
    case I_MICG: rad_tx_micgain(v); break;
    case I_TXBW: rad_tx_ssbbw(v ? 2400 : 2100); break;
    case I_CESSB: rad_tx_cessb(v != 0, rad_cessb_lvl); break;      /* 20261225 (issue 12) */
    case I_CESSBL: rad_tx_cessb(rad_cessb, v); break;
    case I_TXTMO: rad_tx_timeout(v_tmo[v % N(v_tmo)]); break;
    case I_CWBKIN: rad_bkin = v; break;
    case I_EQTXON: case I_EQRXON: rad_eq_on[EQ_K(id)] = v != 0; rad_eq_send(EQ_K(id)); break;     /* v21 */
    case I_EQTXL: case I_EQTXM: case I_EQTXH: case I_EQRXL: case I_EQRXM: case I_EQRXH: rad_eq[EQ_K(id)][EQ_B(id)] = v; rad_eq_send(EQ_K(id)); break;
    case I_MGATE: rad_tx_gate(v); break;
    case I_TMSRC: rad_tm_src = v >= 0 && v < 6 ? v : 0; break;      /* 20261218: sent at OK (net_flush) */
    case I_TMGPS: rad_tm_gps = v != 0; break;
    case I_SPPSK: rad_sp_psk = v != 0; break;                       /* 20261218: sent at OK (net_flush) */
    case I_SPWSPR: rad_sp_wspr = v != 0; break;
    case I_WLON: rad_wl_on = v >= 0 && v <= 2 ? v : 0; break;      /* M4: sent at OK / when the menu is left (net_flush); v04: 0 off, 1 station, 2 AP */
    case I_WLAPSEC: rad_wl_apsec = v != 0; break;
    case I_WLAPCH: rad_wl_apch = v; break;
    case I_WLSCAN: return;
    case I_OTAREL: if (v >= 0 && v < ota_n) { char b[6]; snprintf_(b, sizeof b, "%d", v); ota_pick = v; ota_var = 0; net_put("otapick", b); } return;   /* 20261224: RAM in the RT-core */
    case I_OTAVAR: if (v == 0 || (v == 1 && ota_pick >= 0 && ota_rel[ota_pick].bl[0])) { ota_var = v; net_put("otavar", v ? "bl" : "upd"); } return;
    case I_OTAGET: return;                                          /* (only at OK: set_edit_ok) */
    case I_WLSEC: rad_wl_sec = v % 3; break;
    case I_WLPORT: rad_wl_port = v; break;
    case I_WLCTRL: rad_wl_ctrl = v != 0; break;
    case I_WLPTT: rad_wl_ptt = v != 0; break;
    case I_BTON: rad_bt_on = v != 0; break;
    case I_BTCTRL: rad_bt_ctrl = v != 0; break;
    case I_BTPTT: rad_bt_ptt = v != 0; break;
    case I_HSSCAN: return;                                          /* 20261216v05: the headset (sent at OK / when the menu is left: net_flush) */
    case I_HSAUTO: rad_hs_auto = v != 0; break;
    case I_HSAF: rad_hs_af = v >= 0 && v <= 2 ? v : 1; break;
    case I_HSLVL: rad_hs_lvl = v < 0 ? 0 : v > 100 ? 100 : v; break;
    case I_HSMIC: rad_hs_mic = v < 0 ? 0 : v > 30 ? 30 : v; break;
    case I_HSPTT: rad_hs_pttm = v >= 0 && v <= 3 ? v : 1; break;
    case I_HSTOT: rad_hs_tot = v_hstot[v % N(v_hstot)]; break;
    case I_SENDOUT: rad_send_out = v != 0; break;                   /* 20261218v29: sent at OK (net_flush) */
    case I_SENDIN: rad_send_in = v != 0; break;
    case I_TXAIR: rad_tx_air = v != 0; break;                       /* 20261218v29: sent at OK (net_flush) */
    case I_RECTX: rec_ui_set(rec_ui_split, v != 0); break;          /* 20261225: the RT-core stores rectx / recsplit at once */
    case I_RECSPLIT: { static const uint8_t m_[4] = { 0, 10, 30, 60 }; rec_ui_set(m_[v & 3], rec_ui_tx); } break;
    case I_CIVADDR: rad_civ_addr = v >= 1 && v <= 0xDF ? v : 0xA4; break; case I_CIVTRV: rad_civ_trv = v != 0; break;   /* 20261223v04: sent at OK (net_flush) */
    case I_CIVECHO: rad_civ_echo = v != 0; break; case I_BTECHO: rad_bt_echo = v != 0; break; case I_CIVXVRF: rad_civ_xvrf = v != 0; break; case I_CIVDGPUSH: rad_civ_dgpush = v != 0; break;
    case I_TXREG: rad_tx_reg = v >= 0 && v < O705_REGION_MAX ? v + 1 : 1; break;   /* 20261222v93: sent at OK (net_flush); v 3 = Japan */
    case I_TXDHF: case I_TXD50: case I_TXD144: case I_TXD430: rad_txd[id - I_TXDHF] = v_txd[(v < 0 ? 0 : v) % N(v_txd)]; break;
    case I_HSIDLE: rad_hs_idle = v_hsidle[v % N(v_hsidle)]; break;
    default: return;
    }
    if (stored(id) || NET_ID(id)) set_dirty = 1;
    rad_ui_mark();
}
static void label(int id, int v, char *o, int cap)                /* the text of value v */
{
    char t[24];
    if (APRS_ID(id)) { aprs_m_label(id - I_APRS0, v, o, cap); return; }   /* 20261218 */
    if (FMR_ID(id)) { fmr_m_label(id - I_FM0, v, o, cap); return; }   /* 20261225 */
    switch (id) {
    case I_BL: snprintf_(o, cap, "%d %%", v_bl[v % N(v_bl)]); return;
    case I_APO: { int m_ = v_apo[(v < 0 ? 0 : v) % N(v_apo)]; if (m_) snprintf_(o, cap, "%d min", m_); else snprintf_(o, cap, "OFF"); } return;   /* 20261222v94 */
    case I_BLT: { int s_ = v_blt[(v < 0 ? 0 : v) % N(v_blt)]; if (!s_) snprintf_(o, cap, "OFF"); else if (s_ < 60) snprintf_(o, cap, "%d s", s_); else snprintf_(o, cap, "%d min", s_ / 60); } return;
    case I_THEME: snprintf_(o, cap, "%s", l_theme[v & 3]); return;
    case I_HOME: snprintf_(o, cap, "%s", l_home[v % 4]); return;
    case I_UISET: snprintf_(o, cap, "%s", l_uiset[v & 1]); return;
    case I_AFLIMIT: snprintf_(o, cap, "%d", v_afl[v % N(v_afl)]); return;
    case I_AGC: snprintf_(o, cap, "%s", l_agc[v & 3]); return;
    case I_STEP: snprintf_(o, cap, "%s", rad_step_text(v_step[v % N(v_step)])); return;
    case I_MSTEP: if (v_mstep[v % N(v_mstep)]) snprintf_(o, cap, "%s", rad_step_text(v_mstep[v % N(v_mstep)])); else snprintf_(o, cap, "Auto (10x step)"); return;
    case I_DIAL: snprintf_(o, cap, "1/%d", v_dial[v % N(v_dial)]); return;
    case I_MICUD: snprintf_(o, cap, "%s", v ? "Fast" : "Slow"); return;
    case I_MICA: case I_MICB: snprintf_(o, cap, "%s", rad_mic_fn_name[v % RAD_MICFN_N]); return;
    case I_3D: snprintf_(o, cap, "%s", l_3d[v & 1]); return;
    case I_SPAN: snprintf_(o, cap, "%s", rad_span_text(rad_span_of_level(v))); return;
    case I_WFSPEED: case I_3DSPEED: snprintf_(o, cap, "%s lines", rad_speed_text(v)); return;
    case I_WFMAP: snprintf_(o, cap, "%s", v == 0 ? "classic (strength)" : v == 1 ? "mono" : "theme"); return;
    case I_RANGE: { static const int r[4] = { 30, 45, 60, 75 }; snprintf_(o, cap, "%d dB", r[v & 3]); } return;
    case I_ACC: snprintf_(o, cap, "%s", v ? "peak hold" : "average"); return;
    case I_SMOOTH: if (v) snprintf_(o, cap, "1/%d a frame", 1 << v); else snprintf_(o, cap, "off"); return;
    case I_RATE: snprintf_(o, cap, "%s", l_rate[v % 3]); return;
    case I_EDGE: if (v_edge[v % N(v_edge)] < 0) snprintf_(o, cap, "auto"); else snprintf_(o, cap, "%d bins", v_edge[v % N(v_edge)]); return;
    case I_MSEL: snprintf_(o, cap, "%s", l_msel[v % MT_N]); return;
    case I_MSTYLE: snprintf_(o, cap, "%s", l_style[v & 1]); return;
    case I_MDYN: snprintf_(o, cap, "%s", mdyn_name[v % MDYN_N]); return;
    case I_MRATE: snprintf_(o, cap, "%d /s", v_mrate[v % N(v_mrate)]); return;
    case I_XPROF: snprintf_(o, cap, "%d  %s", v + 1, ui_xv[v & 3].name); return;
    case I_REF: snprintf_(o, cap, "%s%d dB", v > 0 ? "+" : "", v); return;
    case I_FIL: { int was = rad_fil; rad_fil = v + 1; int w = rad_fil_hz(); rad_fil = was; snprintf_(o, cap, "FIL%d %d.%dk", v + 1, w / 1000, w % 1000 / 100); } return;
    case I_TIMEH: case I_TIMEM: snprintf_(o, cap, "%02d", v); return;
    case I_DSPIMG: case I_FPGAIMG: { int f = id == I_FPGAIMG; snprintf_(o, cap, "%s", v == 0 ? "ICOM (IC553)" : img_path[f][v % 10]); return; }
    case I_XRF: case I_XIF: snprintf_(t, sizeof t, "%d", v); snprintf_(o, cap, "%s kHz", t); return;
    case I_XERR: snprintf_(o, cap, "%d Hz", v); return;
    case I_XTXD: if (v) snprintf_(o, cap, "%d ms", v); else snprintf_(o, cap, "0 (off)"); return;
    case I_XPWR: if (v) snprintf_(o, cap, "%d mW", v); else snprintf_(o, cap, "0 (TX inhibited)"); return;
    case I_AFSTART: snprintf_(o, cap, "%d", v); return;
    case I_CWMODE: { static const char *const m[5] = { "straight", "bug", "iambic A", "iambic B", "ultimatic" }; snprintf_(o, cap, "%s", m[(unsigned)v < 5 ? v : 3]); } return;
    case I_CWWPM: snprintf_(o, cap, "%d wpm", v); return;
    case I_3DROWS: snprintf_(o, cap, "%d lines", v_rows3d[v >= 0 && v < N(v_rows3d) ? v : 2]); return;
    case I_3DDEPTH: case I_3DAMP: snprintf_(o, cap, "%d %%", id == I_3DDEPTH ? v_depth3d[v & 3] : v_amp3d[v & 3]); return;
    case I_CWWT: snprintf_(o, cap, "%d (50 = 1:1)", v); return;
    case I_CWRATIO: snprintf_(o, cap, "1:1:%d.%d", v / 10, v % 10); return;
    case I_CWPITCH: snprintf_(o, cap, "%d Hz", v); return;
    case I_CWLVL: case I_TXPWR: case I_MICG: snprintf_(o, cap, "%d %%", v); return;
    case I_SPLITOFS: snprintf_(o, cap, "%s%d kHz", v > 0 ? "+" : "", v); return;   /* 20261218 */
    case I_RITHZ: snprintf_(o, cap, "%s%d Hz", v > 0 ? "+" : "", v); return;
    case I_SPLIT: snprintf_(o, cap, "%s", v ? "ON (TX on the other VFO)" : "off"); return;
    case I_TXTMO: snprintf_(o, cap, "%d s", v_tmo[v % N(v_tmo)]); return;
    case I_TXBW: snprintf_(o, cap, "%s", v ? "2.4 kHz (SSB)" : "2.1 kHz (SSB)"); return;
    case I_CESSBL: snprintf_(o, cap, "%d dB", v); return;          /* 20261225 (issue 12) */
    case I_CWBKIN: if (v) snprintf_(o, cap, "%d ms", 10 * v); else snprintf_(o, cap, "off (PTT only)"); return;
    case I_EQTXL: case I_EQTXM: case I_EQTXH: case I_EQRXL: case I_EQRXM: case I_EQRXH: snprintf_(o, cap, "%s%d dB", v > 0 ? "+" : "", v); return;   /* v21 */
    case I_WLSEC: snprintf_(o, cap, "%s", v == 0 ? "open" : v == 1 ? "WEP" : "WPA / WPA2"); return;
    case I_WLON: snprintf_(o, cap, "%s", v == 2 ? "access point" : v == 1 ? "station" : "off"); return;
    case I_TMSRC: snprintf_(o, cap, "%s", l_tmsrc[v >= 0 && v < 6 ? v : 0]); return;   /* 20261218 */
    case I_WLAPSEC: snprintf_(o, cap, "%s", v ? "WPA2" : "open"); return;
    case I_WLAPCH: snprintf_(o, cap, "%d", v); return;
    case I_WLSCAN: scan_label(v, o, cap); return;
    case I_OTAREL: case I_OTAVAR: case I_OTAGET: ota_label(id, v, o, cap); return;   /* 20261224 */
    case I_HSSCAN: hs_scan_label(v, o, cap); return;               /* 20261216v05 */
    case I_HSAF: snprintf_(o, cap, "%s", v == 1 ? "headset only" : v == 2 ? "headset + speaker" : "off (speaker)"); return;
    case I_HSLVL: snprintf_(o, cap, "%d %%", v); return;
    case I_HSMIC: snprintf_(o, cap, "%d", v); return;
    case I_HSPTT: snprintf_(o, cap, "%s", v == 0 ? "off" : v == 1 ? "auto (follow line)" : v == 2 ? "level (hold)" : "one-touch"); return;
    case I_HSTOT: snprintf_(o, cap, "%d s", v_hstot[v % N(v_hstot)]); return;
    case I_TXDHF: case I_TXD50: case I_TXD144: case I_TXD430: { int d_ = v_txd[(v < 0 ? 0 : v) % N(v_txd)]; if (d_) snprintf_(o, cap, "%d ms", d_); else snprintf_(o, cap, "OFF"); } return;   /* 20261218v29 */
    case I_TXAIR: snprintf_(o, cap, "%s", v ? "UNLOCKED (108-137 MHz)" : "locked"); return;   /* 20261218v29 */
    case I_RECTX: snprintf_(o, cap, "%s", v ? "on (RX + TX)" : "off (RX only)"); return;   /* 20261225 */
    case I_RECSPLIT: if (v) snprintf_(o, cap, "every %d min", v == 1 ? 10 : v == 2 ? 30 : 60); else snprintf_(o, cap, "off (one file)"); return;
    case I_CIVADDR: snprintf_(o, cap, "%02Xh", v & 0xFF); return;   /* 20261223v04 */
    case I_CIVXVRF: snprintf_(o, cap, "%s", v ? "RF (transverter)" : "IF (radio dial)"); return;
    case I_TXREG: snprintf_(o, cap, "%s", v == 1 ? "IARU R2 (Americas)" : v == 2 ? "IARU R3 (Asia, Pacific)" : v == 3 ? "Japan" : "IARU R1 (Europe, Africa)"); return;   /* 20261222v93; 2026-12-22: Japan (the default under a J-keyed bootloader) */
    case I_HSIDLE: { int s_ = v_hsidle[v % N(v_hsidle)]; if (s_) snprintf_(o, cap, "%d s", s_); else snprintf_(o, cap, "off"); } return;
    case I_TXPMR: snprintf_(o, cap, "%s", v ? "UNLOCKED 0.5 W - not legal in EU" : "blocked (RX only)"); return;   /* 20261218 */
    case I_FMTM: case I_FMTONE: case I_FMDCS: case I_FMDCSP: rad_fmt_label(id - I_FMTM, v, o, cap); return;
    case I_WLPORT: snprintf_(o, cap, "%d", v); return;
    case I_WLCTRL: case I_BTCTRL: snprintf_(o, cap, "%s", v ? "allowed (lease)" : "read only"); return;
    case I_WLPTT: case I_BTPTT: snprintf_(o, cap, "%s", v ? "allowed (needs control)" : "off"); return;
    default: snprintf_(o, cap, "%s", v ? "on" : "off"); return;
    }
}
static void ro_text(int id, char *o, int cap)
{
    if (APRS_ID(id)) { aprs_m_ro(id - I_APRS0, o, cap); return; }  /* 20261218 */
    if (FMR_ID(id)) { fmr_m_ro(id - I_FM0, o, cap); return; }     /* 20261225 */
    if (id >= I_STACK && id < I_STACK + RAD_NBAND) {                /* the band's three stack registers */
        int b = id - I_STACK, n = 0;
        for (int r = 0; r < RAD_NSTACK; r++) {
            const struct rad_vfo *v = &rad_stack[b][r];
            uint32_t f = v->hz ? v->hz : rad_bands[b].def;
            n += snprintf_(o + n, cap - n, "%s%u.%03u %s", r ? " / " : "", f / 1000000u, f / 1000u % 1000u, rad_mname[v->hz ? v->mode : rad_bands[b].mode]);
        }
        return;
    }
    if (id >= I_CAL && id < I_CAL + MENU_CAL_ROWS) {
        uint32_t hi; int off, pre, pre2, att;
        if (smeter_cal_get(id - I_CAL, &hi, &off, &pre, &pre2, &att)) { o[0] = 0; return; }
        snprintf_(o, cap, "%s%d.%d P1 %s%d.%d P2 %s%d.%d ATT %d.%d", off < 0 ? "-" : "", (off < 0 ? -off : off) / 10, (off < 0 ? -off : off) % 10,
                  pre < 0 ? "-" : "+", (pre < 0 ? -pre : pre) / 10, (pre < 0 ? -pre : pre) % 10,
                  pre2 < 0 ? "-" : "+", (pre2 < 0 ? -pre2 : pre2) / 10, (pre2 < 0 ? -pre2 : pre2) % 10, att / 10, att % 10);
        return;
    }
    switch (id) {
    case I_TX: rad_tx_state_text(o, cap); return;
    case I_XLO: {                                                   /* 20261218v30: derived, RF - IF (IF - RF: a low-side LO) */
        const struct xvtr *x = &ui_xv[ui_xv_cur];
        if (!x->if_khz || !x->rf_khz || x->if_khz == x->rf_khz) snprintf_(o, cap, "- (set IF and RF)");
        else if (x->rf_khz > x->if_khz) snprintf_(o, cap, "%u kHz (RF - IF)", x->rf_khz - x->if_khz);
        else snprintf_(o, cap, "%u kHz (IF - RF)", x->if_khz - x->rf_khz);
        return; }
    case I_XTX: {                                                   /* 20261218v30: TX on an active TRV band, capped by the power limit */
        const struct xvtr *x = &ui_xv[ui_xv_cur];
        if (!x->pwr_mw) snprintf_(o, cap, "inhibited (power limit 0)");
        else if (x->pwr_mw < XVTR_MIN_MW) snprintf_(o, cap, "inhibited (limit < %d mW)", XVTR_MIN_MW);
        else snprintf_(o, cap, "allowed, at most %u mW", x->pwr_mw / 100u * 100u);
        return; }
    case I_CALSRC: snprintf_(o, cap, "IARU R1, docs/SMETER_CAL.md (read only)"); return;
    case I_FW: snprintf_(o, cap, "%s", app_m.have_hello ? app_m.build : "?"); return;
    case I_APIV: snprintf_(o, cap, "%d.%d (RT-core %d.%d)", O705API_VERSION_MAJOR, O705API_VERSION_MINOR, app_m.caps.api_version >> 8, app_m.caps.api_version & 255); return;
    case I_CWTONE: snprintf_(o, cap, "%s", !app_cwset.practice ? "- (practice off)" : rad_stone_cap ? "IF-DSP side tone" : "beep (no DSP side tone)"); return;
    case I_RESTORE: snprintf_(o, cap, "POWER off; hold POWER at power-on: boot menu"); return;
    case I_DSPRUN: ui_bind_text(B_DSP_OWN, 0, o, cap); return;
    case I_UIERR: snprintf_(o, cap, "%s", ui_err[0] ? ui_err : "none"); return;
    case I_WLSTAT: snprintf_(o, cap, "%s", rad_wl_stat); return;
    case I_OTASTAT: snprintf_(o, cap, "%s", ota_stat); return;       /* 20261224 */
    case I_RECSTAT: snprintf_(o, cap, "%s", rec_ui_stat); return;    /* 20261225 */
    case I_BTSTAT: snprintf_(o, cap, "%s", rad_bt_stat); return;
    case I_HSSTAT: snprintf_(o, cap, "%s", rad_hs_stat); return;   /* 20261216v05 */
    case I_TMSTAT: case I_TMSGPS: case I_TMSNTP: snprintf_(o, cap, "%s", rad_tm_stat[id == I_TMSTAT ? 0 : id == I_TMSGPS ? 1 : 2]); return;   /* 20261218 */
    case I_TMSDCF: case I_TMSECZ: if (!ts_text(id == I_TMSDCF ? 1 : 2, o, cap)) snprintf_(o, cap, "%s", rad_tm_stat[id == I_TMSDCF ? 3 : 4]); return;
    case I_CHG: rad_charger_text(o, cap); return;                  /* 20261216 */
    case I_SPSTAT: snprintf_(o, cap, "%s", rad_sp_stat); return;   /* 20261218 */
    case I_SPLOC: snprintf_(o, cap, "%s", rad_sp_loc); return;
    default: o[0] = 0; return;
    }
}

/* ---------------------------------------------------------------- the list widget's view of a group */
static int item_of(int g, int i)
{
    if (g == G_QUICK) return i >= 0 && i < N(quick_ids) ? k_of(quick_ids[i]) : -1;      /* v24: the QUICK list */
    for (int k = 0, n = 0; k < n_it; k++) if (it[k].g == g && wl_shown(k) && n++ == i) return k;
    return -1;
}
int set_ngroups(void) { return G_N; }
/* the editor's state (below); the CHOICE screen's list = the choices of the item being edited (08L: enum / on-off / image) */
static int e_val, e_old, e_cur, g_page, g_sel; static char e_str[66], e_old_str[66];
/* the text editor (K_STR): the set a character steps through, the length, masked or not (M4: SSID 32, password 63, BT name 16,
 * PIN 16; the printable ASCII range; the XVTR name keeps its 9 characters without ',' - its stored line is comma-separated) */
static const char cs_xvtr[] = " ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-/.";   /* (20261222v94: lower case too, stored as typed) */
static const char cs_mhz[] = "0123456789.";                         /* 20261222v94: IF / RF: kHz digits, or MHz with a "." (144.2 = 144200 kHz) */
static const char cs_ascii[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789 -_.!@#$%&*+=/?,:;'\"()[]{}<>^~`|\\";
static const char cs_digits[] = "0123456789";
static const char cs_signed[] = "-0123456789";                      /* 20261218v30: LO error (Hz) */
static const char cs_host[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-";   /* 20261218: the NTP server */
static const char cs_call[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789/";       /* 20261218: My call (the keyboard gives capitals) */
static const char cs_grid[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";        /* 20261218: My locator (stored AA00aa by the RT-core) */
static int sp_call_ok(const char *c)        /* 20261218: the shape rtcore/spot.c spot_call_ok checks: 3..12 of A-Z 0-9 /, a digit, a letter last */
{
    int n = (int)strlen(c), d = 0;
    for (int i = 0; i < n; i++) if (c[i] >= '0' && c[i] <= '9') d = 1;
    return n >= 3 && n <= 12 && d && c[n - 1] != '/';
}
static int sp_grid_ok(const char *g)        /* AA00 / AA00AA (A-R, then A-X) */
{
    int n = (int)strlen(g);
    if (n != 4 && n != 6) return 0;
    if (g[0] < 'A' || g[0] > 'R' || g[1] < 'A' || g[1] > 'R' || g[2] < '0' || g[2] > '9' || g[3] < '0' || g[3] > '9') return 0;
    for (int i = 4; i < n; i++) if (!((g[i] >= 'A' && g[i] <= 'X') || (g[i] >= 'a' && g[i] <= 'x'))) return 0;
    return 1;
}
_Static_assert(sizeof cs_ascii - 1 == 95, "every printable ASCII character once");
static void str_info(int id, int *max, const char **cs, int *mask)
{
    *mask = 0;
    if (APRS_ID(id)) { aprs_m_str_info(id - I_APRS0, max, cs); return; }   /* 20261218 */
    if (FMR_ID(id)) { fmr_m_str_info(id - I_FM0, max, cs); return; }   /* 20261225 */
    switch (id) {
    case I_WLSSID: case I_WLAPSSID: *max = 32; *cs = cs_ascii; return;
    case I_WLAPPASS: *max = 63; *cs = cs_ascii; *mask = 1; return;
    case I_WLPASS: *max = 63; *cs = cs_ascii; *mask = 1; return;
    case I_BTNAME: *max = 16; *cs = cs_ascii; return;
    case I_BTPIN: *max = 16; *cs = cs_digits; *mask = 1; return;
    case I_TMNTP: *max = 48; *cs = cs_host; return;                 /* 20261218: a host name or an address */
    case I_SPCALL: *max = 12; *cs = cs_call; return;                /* 20261218: MENU > Spots */
    case I_SPGRID: *max = 6; *cs = cs_grid; return;
    case I_XIF: case I_XRF: *max = 12; *cs = cs_mhz; return;        /* 20261222v94 */
    case I_XTXD: case I_XPWR: *max = 9; *cs = cs_digits; return;   /* 20261218v30: K_NUM (the range: int_info) */
    case I_XERR: *max = 6; *cs = cs_signed; return;
    default: *max = 9; *cs = cs_xvtr; return;                       /* I_XNAME */
    }
}
static void str_shown(int id, char *o, int cap)                     /* the GROUP row: never the password / PIN */
{
    if (APRS_ID(id)) { aprs_m_str_get(id - I_APRS0, o, cap, 1); return; }   /* 20261218 */
    if (FMR_ID(id)) { fmr_m_str_get(id - I_FM0, o, cap, 1); return; }   /* 20261225 */
    switch (id) {
    case I_WLSSID: snprintf_(o, cap, "%s", rad_wl_ssid[0] ? rad_wl_ssid : "(none)"); return;
    case I_WLPASS: snprintf_(o, cap, "%s", rad_wl_haspass ? "***" : "(none)"); return;
    case I_WLAPSSID: snprintf_(o, cap, "%s", rad_wl_apssid[0] ? rad_wl_apssid : "IC-705"); return;
    case I_WLAPPASS: snprintf_(o, cap, "%s", rad_wl_aphaspass ? "***" : "(none)"); return;
    case I_BTNAME: snprintf_(o, cap, "%s", rad_bt_name[0] ? rad_bt_name : "(module's own)"); return;
    case I_BTPIN: snprintf_(o, cap, "%s", rad_bt_haspin ? "***" : "(none)"); return;
    case I_TMNTP: snprintf_(o, cap, "%s", rad_tm_ntp[0] ? rad_tm_ntp : "pool.ntp.org"); return;   /* 20261218 */
    case I_SPCALL: snprintf_(o, cap, "%s", rad_sp_call[0] ? rad_sp_call : "(not set)"); return;    /* 20261218 */
    case I_SPGRID: snprintf_(o, cap, "%s", rad_sp_grid[0] ? rad_sp_grid : "auto (GPS)"); return;
    default: snprintf_(o, cap, "%s", ui_xv[ui_xv_cur].name); return;
    }
}
static void str_trim(char *t) { int L = (int)strlen(t); while (L && t[L - 1] == ' ') t[--L] = 0; }

/* ---------------------------------------------------------------- 20261216v04: the on-screen keyboard of the text fields (KBD.LAY)
 * (owner: "wifi password should use KEYBOARD"). 26 character keys = slots of the page shown: letters (SHIFT: one capital; again or
 * held: caps lock; again: off), "123" and "#+=" (SHIFT switches between them): with SPACE every printable ASCII character (0x20..0x7E),
 * as SSIDs and WPA2 passphrases allow. A character outside the field's set (str_info: PIN digits only, XVTR name A-Z 0-9 space - / .)
 * is not taken; the XVTR name's letters are capitals. The text is e_str (wiped when the keyboard is left); a password / PIN is
 * shown "*" unless SHOW (then HIDE); the other fields have CLR there. OK = set_edit_ok (the limits; refused: the message, the
 * keyboard stays), CANCEL / EXIT = set_edit_cancel. */
static const char kbd_pages[3][27] = { "qwertyuiopasdfghjklzxcvbnm", "1234567890-/:;()$&@.,?!'\"_", "[]{}#%^*+=\\|~<>`$&@.,?!'\"_" };
static int kbd_pg, kbd_shift, kbd_show;     /* page 0 letters 1 "123" 2 "#+="; shift 0 off 1 one capital 2 caps lock; 1 = in clear */
static int kbd_num(void) { return e_k >= 0 && it[e_k].kind == K_NUM; }   /* 20261218v30: a number on the keyboard */
static int kbd_on(void) { return e_k >= 0 && (it[e_k].kind == K_STR || it[e_k].kind == K_NUM); }
static void kbd_open(int id) { int k = k_of(id); kbd_pg = id == I_BTPIN || (k >= 0 && it[k].kind == K_NUM); kbd_shift = 0; kbd_show = 0; }   /* (the PIN, a number: on the digits) */
static int kbd_mask(void) { int max, mask; const char *cs; if (e_k < 0) return 0; str_info(it[e_k].id, &max, &cs, &mask); return mask; }
static char kbd_char(int slot)
{
    char c;
    if (slot < 0 || slot >= 26) return 0;
    if (kbd_num()) {                                                /* 20261222v94 (owner): a number = a numeric keypad: digits, ".", "-" (LO error), nothing else */
        int id = it[e_k].id;
        return slot < 9 ? (char)('1' + slot) : slot == 9 ? '0' : slot == 10 && (id == I_XIF || id == I_XRF) ? '.' : slot == 11 && id == I_XERR ? '-' : 0;
    }
    c = kbd_pages[kbd_pg % 3][slot];
    if (c >= 'a' && c <= 'z' && (kbd_shift || it[e_k].id == I_SPCALL || it[e_k].id == I_SPGRID)) c = (char)(c - 'a' + 'A');   /* (20261218: call / locator in capitals; 20261222v94: the transverter name keeps the case typed - SHIFT / CAPS) */
    return c;
}
static void kbd_put(char c)
{
    int max, mask, L = (int)strlen(e_str); const char *cs, *p;
    str_info(it[e_k].id, &max, &cs, &mask);
    for (p = cs; *p && *p != c; p++) { }
    if (!*p) { rad_say("%s: %s only", it[e_k].name, it[e_k].id == I_XERR ? "digits and -" : it[e_k].id == I_BTPIN || kbd_num() ? "digits" : it[e_k].id == I_TMNTP ? "letters, digits, . -" : it[e_k].id == I_SPCALL ? "A-Z 0-9 /" : it[e_k].id == I_SPGRID ? "A-Z 0-9" : "A-Z a-z 0-9 space - / ."); return; }   /* (never the character: it may be a secret's) */
    if (L >= max || L >= (int)sizeof e_str - 1) { rad_say("%s: at most %d characters", it[e_k].name, max); return; }
    e_str[L] = c; e_str[L + 1] = 0;
    if (!kbd_pg && kbd_shift == 1) kbd_shift = 0;                   /* (one capital) */
}
int set_editing(void) { return e_k >= 0; }
int kbd_action(int a, int arg)
{
    if (!kbd_on()) return 0;                                       /* (20261218v30: + K_NUM) */
    switch (a) {
    case A_KBD_KEY: { char c = kbd_char(arg); if (c) kbd_put(c); break; }
    case A_KBD_SPACE: if (!kbd_num()) kbd_put(' '); break;
    case A_KBD_DEL: { int L = (int)strlen(e_str); if (L) e_str[L - 1] = 0; break; }
    case A_KBD_SHIFT: if (kbd_num()) break; if (kbd_pg) kbd_pg = kbd_pg == 1 ? 2 : 1; else kbd_shift = arg ? 2 : (kbd_shift + 1) % 3; break;   /* (arg 1: held = caps lock) */
    case A_KBD_PAGE: if (!kbd_num()) kbd_pg = kbd_pg ? 0 : 1; break;
    case A_KBD_SHOW:
        if (kbd_mask()) kbd_show = !kbd_show;
        else { volatile char *w = e_str; for (unsigned i = 0; i < sizeof e_str; i++) w[i] = 0; }   /* CLR */
        break;
    default: return 0;
    }
    rad_ui_mark();
    return 1;
}
int kbd_bind(int b, int arg, char *o, int cap)
{
    int max, mask, L = (int)strlen(e_str); const char *cs;
    o[0] = 0;
    if (!kbd_on() || cap < 4) return 0;
    str_info(it[e_k].id, &max, &cs, &mask);
    switch (b) {
    case B_KBD_KEY: o[0] = kbd_char(arg); o[1] = 0; return 0;
    case B_KBD_TEXT: {                                              /* the end of the text (what fits), "*" while masked, the cursor "_" */
        int from = L > 30 ? L - 29 : 0, n = 0;
        if (from) o[n++] = '<';
        for (int i = from; i < L && n < cap - 2; i++) o[n++] = mask && !kbd_show ? '*' : e_str[i];
        o[n++] = '_'; o[n] = 0;
        return 0; }
    case B_KBD_COUNT: snprintf_(o, cap, "%d/%d", L, max); return 0;
    case B_KBD_SHIFT: if (kbd_num()) return 0;                      /* 20261222v94: the numeric keypad has no shift / page */
                      snprintf_(o, cap, "%s", kbd_pg == 1 ? "#+=" : kbd_pg == 2 ? "123" : kbd_shift == 2 ? "CAPS" : "SHIFT"); return !kbd_pg && kbd_shift;
    case B_KBD_PAGE: if (kbd_num()) return 0;
                     snprintf_(o, cap, "%s", kbd_pg ? "ABC" : "123"); return 0;
    case B_KBD_SHOW: snprintf_(o, cap, "%s", !mask ? "CLR" : kbd_show ? "HIDE" : "SHOW"); return mask && kbd_show;
    default: return 0;
    }
}
static int choosing(void) { return ui_cur == SC_CHOICE && e_k >= 0; }
int rad_menu_cur(int i) { return choosing() && i == e_val; }
int rad_menu_count(void)
{
    int n = 0;
    build();
    if (choosing()) { enum_info(it[e_k].id, &n); return n; }
    if (set_grp == G_QUICK) return N(quick_ids);                     /* v24 */
    for (int k = 0; k < n_it; k++) n += it[k].g == set_grp && wl_shown(k);
    return n;
}
const char *rad_menu_item(int i)
{
    static char lb[48];
    int k;
    if (choosing()) { label(it[e_k].id, i, lb, sizeof lb); return lb; }
    k = item_of(set_grp, i);
    return k < 0 ? "" : it[k].name;
}
void rad_menu_val(int i, char *o, int cap)
{
    int k = item_of(set_grp, i);
    o[0] = 0;
    if (choosing()) return;                 /* (v08: the current value is marked by colour + bold, view.c) */
    if (k < 0) return;
    switch (it[k].kind) {
    case K_RO: ro_text(it[k].id, o, cap); return;
    case K_ACT: if (it[k].id == I_TMDCF || it[k].id == I_TMECZ) { int kd = it[k].id == I_TMDCF ? 1 : 2; snprintf_(o, cap, "%s", ts_active() == kd ? "receiving - tap: stop" : kd == 1 ? "tap: start (2-5 min)" : "tap: start (10 s - 2 min)"); return; }   /* 20261218 */
                if (it[k].id == I_TMNTPSYNC) { snprintf_(o, cap, "tap: request now"); return; }
                if (FMR_ID(it[k].id) && fmr_m_act_text(it[k].id - I_FM0, o, cap)) return;   /* 20261225: the tone scan */
                if (it[k].id == I_REC) { snprintf_(o, cap, "%s", rec_ui_on == 1 ? "RECORDING - tap: stop" : "tap: start"); return; }   /* 20261225 */
                if (it[k].id == I_RECSTOP) { snprintf_(o, cap, "%s", rec_ui_on == 2 ? "tap: stop" : "nothing playing"); return; }
                if (it[k].id >= I_RECF0 && it[k].id < I_RECF_END) { rec_ui_row(it[k].id - I_RECF0, o, cap); return; }
                if (it[k].id == I_BTPAIR) { snprintf_(o, cap, "%s", bt_pairing_on() ? "visible - tap: stop" : bt_ready() ? "tap: visible 120 s" : "needs Bluetooth ready"); return; }   /* 20261224 */
                snprintf_(o, cap, "%s", it[k].id == I_RX ? (rad_on ? "ON - tap: off" : "off - tap: on") : it[k].id == I_HSCONN ? "tap: paired / last headset" : it[k].id == I_HSDISC ? "tap" : it[k].id == I_OTACHK ? "tap: check now" : "open"); return;
    case K_STR: str_shown(it[k].id, o, cap); return;
    case K_INT: case K_NUM: case K_ENUM: case K_BOOL: case K_IMG:
        if (it[k].id == I_WLSCAN || it[k].id == I_HSSCAN) { snprintf_(o, cap, "tap: search"); return; }       /* v04 (20261216v05: the headset) */
        if (it[k].id == I_OTAGET) { snprintf_(o, cap, "%s", ota_pick >= 0 && ota_st == 3 ? "tap: confirm" : "pick a release first"); return; }   /* 20261224 */
        label(it[k].id, get(it[k].id), o, cap); return;
    }
}
void set_group_text(int g, char *o, int cap)
{
    static const char *const sum[G_N] = { "theme, light", "AF at start, limit", "AGC, step, dial", "2D/3D, span", "S, Po, style",
                                          "stacks, entry", "4 profiles", "S-meter table", "versions, boot", "practice, speed", "TX / RX, mic gate",
                                          "network, TCP port", "CI-V link, PIN", "GPS, NTP, DCF77", "PSKRep / WSPRnet", "D-PRS, beacon, map" };   /* (<= 18: a tile) */
    build();
    if (g == G_QUICK) { snprintf_(o, cap, "QUICK|common settings"); return; }   /* v24 */
    if (g == G_BTHS) { snprintf_(o, cap, "Bluetooth > Headset|HFP / HSP headset"); return; }   /* 20261216v05 */
    if (g == G_OTA) { snprintf_(o, cap, "System > Firmware update|GitHub releases"); return; }   /* 20261224 */
    if (g == G_FMR) { snprintf_(o, cap, "Receiver > FM / repeater|duplex, tones, memories"); return; }   /* 20261225 */
    if (g == G_REC) { snprintf_(o, cap, "Audio > Recorder|RX / TX audio to SD"); return; }   /* 20261225 */
    if (g == G_RECL) { snprintf_(o, cap, "Recorder > Recordings|tap: play / stop"); return; }
    snprintf_(o, cap, "%s|%s", g >= 0 && g < G_N ? grp_name[g] : "?", g >= 0 && g < G_N ? sum[g] : "");
}

/* ---------------------------------------------------------------- v24: QUICK and the MULTI pop-up */
void rad_quick_open(void)                   /* the QUICK key: the list of the common settings; QUICK again (or EXIT / BACK) leaves it */
{
    build();
    if (ui_cur == SC_GROUP && set_grp == G_QUICK) { ui_action(A_BACK, 0, 0); return; }
    set_grp = G_QUICK;
    ui_go(SC_GROUP);
    rad_sel = 0; rad_menu_page = 0;
    rad_ui_mark();
}
int rad_mpop; uint32_t rad_mpop_t, rad_mpop_opens, rad_mpop_closes, rad_mpop_timeouts, rad_mpop_resets;   /* (v02: counters for the console `app` line) */
static const uint16_t *mp_ids; static int mp_n, mp_sel;
int rad_mpop_rows(void) { return rad_mpop ? mp_n : 0; }
int rad_mpop_sel(void) { return mp_sel; }
void rad_mpop_row(int i, char *name, char *val, int cap)
{
    int k = i >= 0 && i < mp_n && mp_ids ? k_of(mp_ids[i]) : -1;
    name[0] = val[0] = 0;
    if (k < 0) return;
    snprintf_(name, cap, "%s%s", i == mp_sel ? "> " : "  ", it[k].name);
    label(it[k].id, get(it[k].id), val, cap);
}
static void mp_open(void)
{
    build();
    if (ui_cur == SC_SCOPE) { mp_ids = mp_scope; mp_n = N(mp_scope); } else { mp_ids = mp_home; mp_n = N(mp_home); }
    mp_sel = 0; rad_mpop = 1; rad_mpop_t = ms_stamp_of(ms_now()); rad_mpop_opens++;
    rad_ui_mark();
}
void rad_mpop_close(void)
{
    if (!rad_mpop) return;
    rad_mpop = 0; rad_mpop_closes++;
    if (set_dirty) {                                                /* kept like a menu change when the menu is left (ui_go) */
        char why[64];
        if (set_save(why, sizeof why)) rad_say("settings NOT kept: %s", why); else rad_say("settings saved");
    }
    rad_ui_mark();
}
void rad_mpop_push(void)                    /* MULTI push: open; then the next row; after the last row closed */
{
    if (!rad_mpop) { mp_open(); return; }
    rad_mpop_t = ms_stamp_of(ms_now()); rad_mpop_resets++;
    if (++mp_sel >= mp_n) rad_mpop_close(); else rad_ui_mark();
}
void rad_mpop_turn(int d)                   /* MULTI turn with the pop-up open: the selected row's value +- d (v02: a turn never opens it) */
{
    int k, id, v, lo, hi, dg;
    if (!rad_mpop || !d) return;            /* (v02: closed = the caller tunes; a zero turn is no activity) */
    rad_mpop_t = ms_stamp_of(ms_now()); rad_mpop_resets++;
    if ((k = mp_sel < mp_n ? k_of(mp_ids[mp_sel]) : -1) < 0) return;
    id = it[k].id; v = get(id) + d;
    if (it[k].kind == K_INT) { int_info(id, &lo, &hi, &dg); (void)dg; }
    else { lo = 0; enum_info(id, &hi); hi--; }
    v = v < lo ? lo : v > hi ? hi : v;
    if (v != get(id)) put(id, v);
    rad_ui_mark();
}

/* ---------------------------------------------------------------- the editor (the type from the item: range -> EDIT with - / +, enum /
 * on-off / image -> CHOICE: a list of the choices, text -> EDIT with a cursor) */
void rad_menu_do(int i, int dir)
{
    int k = item_of(set_grp, i), id;
    (void)dir;
    if (choosing()) {                                               /* CHOICE: this one (taken at once; CANCEL brings the old back) */
        int n; enum_info(it[e_k].id, &n);
        if (i < 0 || i >= n) return;
        e_val = i;
        if (it[e_k].kind == K_IMG) set_dirty = 1; else put(it[e_k].id, e_val);
        rad_ui_mark();
        return;
    }
    build();
    if (k < 0) return;
    id = it[k].id;
    switch (it[k].kind) {
    case K_RO: return;
    case K_ACT:
        switch (id) {
        case I_VFO: ui_action(A_VFO_SWAP, 0, 0); break;
        case I_VFOCOPY: ui_action(A_VFO_COPY, 0, 0); break;
        case I_QSPLIT: rad_quick_split(); break;                    /* 20261218 */
        case I_RX: ui_go(ui_home); if (rad_on) rad_ui_stop(); else rad_ui_start(); break;
        case I_BANDSEL: ui_go(SC_BAND); break;
        case I_FINP: ui_action(A_FREQ_ENTRY, 0, 0); break;
        case I_XSCREEN: ui_go(SC_XVTR); break;
        case I_DATV: ui_go(SC_DATV); break;                        /* 20261219 */
        case I_MOTION: ui_go(SC_MOTION); break;                    /* 20261220 */
        case I_GPSSCR: ui_go(SC_GPS); break;                       /* 20261220 */
        case I_SAVE: ui_action(A_CFG_SAVE, 0, 0); break;
        case I_BOOTMENU: app_cmd(O705_MSG_REBOOT_BL, 0, 0, 0); rad_say("restart into the boot menu ..."); break;
        case I_UIRELOAD: ui_load(); rad_say("layouts reloaded%s", ui_err[0] ? " (errors: see Layout errors)" : ""); break;
        case I_BTHS: set_grp = G_BTHS; rad_sel = 0; rad_menu_page = 0; net_stat_t = 0; break;     /* 20261216v05: MENU > Bluetooth > Headset */
        case I_OTA: set_grp = G_OTA; rad_sel = 0; rad_menu_page = 0; net_stat_t = 0; break;         /* 20261224: MENU > System > Firmware update */
        case I_FMR: set_grp = G_FMR; rad_sel = 0; rad_menu_page = 0; break;                          /* 20261225: MENU > Receiver > FM / repeater / memories */
        case I_RECG: set_grp = G_REC; rad_sel = 0; rad_menu_page = 0; net_cmd(0, "recsplit", 0); net_cmd(0, "rectx", 0); break;   /* 20261225: MENU > Audio > Recorder */
        case I_REC: rec_ui_toggle(); break;
        case I_RECLIST: set_grp = G_RECL; rad_sel = 0; rad_menu_page = 0; rec_ui_list(); break;
        case I_RECSTOP: rec_ui_stop_play(); break;
        case I_OTACHK: net_put("otacheck", "1"); ota_st = 1; ota_n = 0; ota_pick = -1; ota_var = 0; rad_say("reading the GitHub release list ..."); break;
        case I_BTPAIR: if (!bt_ready()) { rad_say("Bluetooth not ready - Bluetooth on, wait for Status: ready"); net_stat_t = 0; break; }   /* 20261224 */
                       { int on = !bt_pairing_on(); net_put("btdisc", on ? "1" : "0");
                         rad_say(on ? "Bluetooth: visible for pairing 120 s" : "Bluetooth: pairing off"); } break;
        case I_HSCONN: net_put("bthsconn", "1"); rad_say("headset: connecting"); break;
        case I_HSDISC: net_put("bthsdisc", "1"); rad_say("headset: disconnecting"); break;
        case I_TMNTPSYNC: net_put("ntpsync", "1"); rad_say("NTP: request sent (MENU > WLAN must be a joined station)"); break;   /* 20261218 */
        case I_TMDCF: case I_TMECZ: { int kd = id == I_TMDCF ? 1 : 2; if (ts_active() == kd) ts_stop(); else ts_start(kd); } break;
        default: if (APRS_ID(id)) aprs_m_act(id - I_APRS0); else if (FMR_ID(id)) fmr_m_act(id - I_FM0);   /* 20261218: MENU > APRS actions; 20261225: FM */
                 else if (id >= I_RECF0 && id < I_RECF_END) rec_ui_play(id - I_RECF0);   /* 20261225: a recording: play / stop */
                 break;
        }
        rad_ui_mark();
        return;
    case K_IMG: img_scan(id == I_FPGAIMG); break;
    default: break;
    }
    e_k = k; e_cur = 0; g_page = rad_menu_page; g_sel = rad_sel;
    kbd_ret = (it[k].kind == K_STR || it[k].kind == K_NUM) && (ui_cur == SC_GROUP || ui_cur == SC_XVTR) ? ui_cur : -1;   /* 20261222v94: where a keyboard was opened from (the owner's report: OK left to the MENU tiles) */
    if (it[k].kind == K_STR) {                                      /* (the password / PIN: an empty editor - typed anew) */
        snprintf_(e_str, sizeof e_str, "%s", id == I_WLSSID ? rad_wl_ssid : id == I_WLAPSSID ? (rad_wl_apssid[0] ? rad_wl_apssid : "IC-705") : id == I_BTNAME ? rad_bt_name : id == I_XNAME ? ui_xv[ui_xv_cur].name : id == I_TMNTP ? (rad_tm_ntp[0] ? rad_tm_ntp : "pool.ntp.org") : id == I_SPCALL ? rad_sp_call : id == I_SPGRID ? rad_sp_grid : "");
        if (APRS_ID(id)) aprs_m_str_get(id - I_APRS0, e_str, sizeof e_str, 0);   /* 20261218 */
        if (FMR_ID(id)) fmr_m_str_get(id - I_FM0, e_str, sizeof e_str, 0);   /* 20261225 */
        snprintf_(e_old_str, sizeof e_old_str, "%s", e_str);
        kbd_open(id);                                               /* v04: the keyboard (KBD.LAY) */
    }
    else if (it[k].kind == K_NUM) {                                 /* 20261218v30: the current value on the keyboard's digits page */
        e_val = e_old = get(id);
        snprintf_(e_str, sizeof e_str, "%d", e_val); snprintf_(e_old_str, sizeof e_old_str, "%s", e_str);
        kbd_open(id);
    }
    else if (id == I_WLSCAN) { scan_start(); ui_go(SC_CHOICE); e_val = e_old = -1; rad_sel = 0; rad_menu_page = 0; rad_ui_mark(); return; }   /* v04: the scan list */
    else if (id == I_HSSCAN) { hs_scan_start(); ui_go(SC_CHOICE); e_val = e_old = -1; rad_sel = 0; rad_menu_page = 0; rad_ui_mark(); return; }   /* 20261216v05: the headset list */
    else if (id == I_OTAGET && (ota_pick < 0 || ota_st != 3)) { e_k = -1; rad_say("pick a release first"); rad_ui_mark(); return; }   /* 20261224 */
    else e_val = e_old = get(id);
    if (id == I_OTAGET) ota_say();                                 /* 20261224: the confirmation's warning (the message line) */
    if (id == I_OTAREL && e_val < 0) { ui_go(SC_CHOICE); rad_sel = 0; rad_menu_page = 0; rad_ui_mark(); return; }   /* 20261224: nothing picked yet */
    if (it[k].kind == K_ENUM || it[k].kind == K_BOOL || it[k].kind == K_IMG) {   /* a list of the choices, the current one marked */
        ui_go(SC_CHOICE);
        rad_sel = e_val; rad_menu_page = e_val / 5;
    } else ui_go(it[k].kind == K_STR || it[k].kind == K_NUM ? SC_KBD : SC_EDIT);   /* (v04: text -> the keyboard; 20261218v30: a number too) */
}
static void back_to_group(void)             /* OK / CANCEL: the group list where it was */
{
    int ret = kbd_ret; kbd_ret = -1;
    ui_action(A_BACK, 0, 0);
    if (ret >= 0 && ui_cur != ret) ui_go(ret);                     /* 20261222v94: a keyboard returns to the screen it was opened from, whatever the back stack holds */
    if (ui_cur == SC_GROUP) { rad_menu_page = g_page; rad_sel = g_sel; rad_ui_mark(); }
}
void set_edit_step(int dir)
{
    int id, lo, hi, dg, n;
    if (e_k < 0) return;
    id = it[e_k].id;
    switch (it[e_k].kind) {
    case K_STR: case K_NUM: return;                                            /* (v04: text is typed on the keyboard, kbd_action) */
    case K_INT: {
        int64_t v;
        int_info(id, &lo, &hi, &dg);
        if (dg) { int64_t p = 1; for (int k = 0; k < dg - 1 - e_cur; k++) p *= 10; v = (int64_t)e_val + dir * p; }   /* the cursor's digit */
        else v = (int64_t)e_val + dir * (id == I_REF || id == I_TXPWR || id == I_MICG ? 5 : id == I_CWPITCH || id == I_RITHZ ? 10 : 1);
        if (v < lo) v = lo;
        if (v > hi) v = hi;
        e_val = (int)v; put(id, e_val);
        return; }
    case K_BOOL: e_val = !e_val; put(id, e_val); return;
    default:
        enum_info(id, &n);
        if (n < 1) return;
        e_val = (e_val + dir % n + n) % n;
        if (it[e_k].kind == K_IMG) { set_dirty = 1; rad_ui_mark(); return; }      /* (an image: taken at OK) */
        put(id, e_val);
        return;
    }
}
void set_edit_cursor(int dir)
{
    int lo, hi, dg;
    if (e_k < 0) return;
    if (it[e_k].kind == K_INT) { int_info(it[e_k].id, &lo, &hi, &dg); if (dg) { e_cur += dir; if (e_cur < 0) e_cur = 0; if (e_cur > dg - 1) e_cur = dg - 1; } }
    rad_ui_mark();
}
void set_edit_ok(void)
{
    if (e_k >= 0 && it[e_k].kind == K_IMG) {                        /* the image: CRC-checked now when the receiver is off */
        int f = it[e_k].id == I_FPGAIMG;
        put(it[e_k].id, e_val);
        if (!rad_on && e_val) {
            char why[96]; uint32_t *crc; char *p = rad_cfg_img(f, &crc);
            int ok = f ? m_boot_fpga_auto(p, 0, why, sizeof why) : m_boot_dsp_auto(p, 0, why, sizeof why);
            if (!ok) { put(it[e_k].id, e_old); rad_say("refused: %s", why); }
            else rad_say("%s checked (allow-list), used from the next start", p);
        } else if (e_val) rad_say("taken; checked by CRC at the next start");
    }
    if (e_k >= 0 && FMR_ID(it[e_k].id) && it[e_k].kind == K_ENUM) {     /* 20261225: a memory list: OK recalls / stores / deletes the row picked */
        int k_ = it[e_k].id - I_FM0, v_ = e_val;
        e_k = -1;
        back_to_group();
        fmr_m_ok(k_, v_);
        return;
    }
    if (e_k >= 0 && it[e_k].id == I_OTAGET) {                       /* 20261224: the confirmation - row 1 = install, anything else = nothing */
        int i = e_val;
        e_k = -1;
        back_to_group();
        if (i != 1 || ota_pick < 0) { rad_say("firmware update: cancelled"); return; }
        net_put("otaget", "1");
        rad_say("downloading %s - see Status", ota_rel[ota_pick].tag);
        return;
    }
    if (e_k >= 0 && it[e_k].id == I_HSSCAN) {                       /* 20261216v05: a headset picked: pair + connect (the RT-core) */
        int i = e_val; char v[8];
        e_k = -1;
        back_to_group();
        if (hs_scan_st != 3 || i < 0 || i >= hs_scan_n) return;
        snprintf_(v, sizeof v, "%d", i); net_put("bthspick", v);
        rad_say("pairing %s ...", hs_net[i].name);
        return;
    }
    if (e_k >= 0 && it[e_k].id == I_WLSCAN) {                       /* v04: a network picked from the scan */
        int i = e_val;
        e_k = -1;
        back_to_group();
        if (scan_st != 3 || i < 0 || i >= scan_n) return;
        if (!scan_net[i].sec) {                                     /* open: no password - set and joined at once */
            rad_wl_sec = 0; net_put("wlansec", "open"); net_sent(&rad_wl_sec);
            snprintf_(rad_wl_ssid, sizeof rad_wl_ssid, "%s", scan_net[i].ssid);
            net_put("wlanssid", rad_wl_ssid);
            rad_say("joining %s (open)", rad_wl_ssid);
            return;
        }
        snprintf_(pick_ssid, sizeof pick_ssid, "%s", scan_net[i].ssid); pick_sec = scan_net[i].sec; pick_on = 1;
        e_k = k_of(I_WLPASS); e_cur = 0; e_str[0] = e_old_str[0] = 0;   /* secured: the password keyboard next (OK sets all three) */
        kbd_open(I_WLPASS);
        ui_go(SC_KBD);
        rad_say("the password of %s", pick_ssid);
        return;
    }
    if (e_k >= 0 && it[e_k].kind == K_NUM) {                        /* 20261218v30: a number from the keyboard: refused = the message, the keyboard stays */
        int id = it[e_k].id, lo, hi, dg, v;
        int_info(id, &lo, &hi, &dg); (void)dg;
        if (id == I_XIF || id == I_XRF) {                           /* 20261222v94: a "." = MHz (144.2 = 144200 kHz, up to 3 decimals), else kHz as before */
            const char *dot = e_str; int ip = 0, fp = 0, nd = 0, bad_ = 0;
            while (*dot && *dot != '.') dot++;
            if (*dot == '.') {
                for (const char *q = e_str; q < dot; q++) { ip = ip * 10 + (*q - '0'); if (ip > 999999) bad_ = 1; }
                for (const char *q = dot + 1; *q; q++) { if (*q == '.' || ++nd > 3) { bad_ = 1; break; } fp = fp * 10 + (*q - '0'); }
                if (bad_ || dot == e_str) { rad_say("%s: 3 decimals at most", it[e_k].name); return; }
                while (nd < 3) { fp *= 10; nd++; }
                snprintf_(e_str, sizeof e_str, "%d", ip * 1000 + fp);
            }
        }
        if (!num(e_str, lo, hi, &v)) { rad_say("%s: %d..%d, not taken", it[e_k].name, lo, hi); return; }
        if (id == I_XTXD && v > 0 && v < 10) { rad_say("TX delay: 0 (off) or 10..500 ms, not taken"); return; }
        if ((id == I_XRF && v && v == (int)ui_xv[ui_xv_cur].if_khz) || (id == I_XIF && v && v == (int)ui_xv[ui_xv_cur].rf_khz)) { rad_say("RF and IF must differ, not taken"); return; }
        if (v != get(id)) put(id, v);
        { volatile char *w = e_str; for (unsigned i = 0; i < sizeof e_str; i++) w[i] = 0; }
    }
    if (e_k >= 0 && it[e_k].kind == K_STR) {                        /* M4: the text to the RT-core (stored + applied there); v04: from the keyboard */
        int id = it[e_k].id, L, sec = (pick_on ? pick_sec : rad_wl_sec) % 3;
        if (!kbd_mask()) str_trim(e_str);                           /* (a name / SSID: trailing spaces dropped as before; a password / PIN exactly as typed) */
        L = (int)strlen(e_str);
        if ((id == I_WLSSID || id == I_WLAPSSID) && L < 1) { rad_say("SSID: 1..32 chars, not taken"); return; }   /* refused: the keyboard stays */
        if (id == I_WLAPPASS && L && L < 8) { rad_say("AP password: 8..63 chars, not taken"); return; }
        if (id == I_WLPASS && sec == 2 && (pick_on || L) && L < 8) { rad_say("WLAN password: 8..63 chars (WPA2), not taken"); return; }
        if (APRS_ID(id)) { if (aprs_m_str_set(id - I_APRS0, e_str)) return; }   /* 20261218: MENU > APRS (refused: the keyboard stays) */
        else if (FMR_ID(id)) { if (fmr_m_str_set(id - I_FM0, e_str)) return; }   /* 20261225 */
        else if (id == I_XNAME) {                                   /* the transverter's name: in RADIO.CFG (set_save) */
            if (!streq(e_str, e_old_str)) { snprintf_(ui_xv[ui_xv_cur].name, sizeof ui_xv[0].name, "%s", e_str); set_dirty = 1; }
        } else if (id == I_TMNTP) {                                 /* 20261218: the NTP server (empty = the default pool.ntp.org) */
            if (!streq(e_str, e_old_str)) { snprintf_(rad_tm_ntp, sizeof rad_tm_ntp, "%s", e_str); net_put("ntpsrv", rad_tm_ntp); rad_say("NTP server: %s", e_str[0] ? e_str : "pool.ntp.org"); }
        } else if (id == I_SPCALL || id == I_SPGRID) {              /* 20261218: MENU > Spots (empty = not set: reporting off) */
            if (id == I_SPCALL && L && !sp_call_ok(e_str)) { rad_say("My call: 3..12 of A-Z 0-9 /, with a digit, not taken"); return; }
            if (id == I_SPGRID && L && !sp_grid_ok(e_str)) { rad_say("My locator: 4 or 6 characters (JO81LC) or empty = auto (GPS), not taken"); return; }
            if (!streq(e_str, e_old_str)) {
                char *d = id == I_SPCALL ? rad_sp_call : rad_sp_grid;
                snprintf_(d, id == I_SPCALL ? (int)sizeof rad_sp_call : (int)sizeof rad_sp_grid, "%s", e_str);
                net_put(id == I_SPCALL ? "mycall" : "mygrid", id == I_SPGRID && !L ? "auto" : d);   /* (owner: an empty locator = auto, from GPS) */
                if (id == I_SPGRID) rad_say("My locator: %s", L ? d : "auto (GPS)");
                if (id == I_SPGRID) for (int i = 4; i < L; i++) if (d[i] >= 'A' && d[i] <= 'Z') d[i] = (char)(d[i] - 'A' + 'a');   /* (as the RT-core stores it: AA00aa) */
            }
        } else if (id == I_WLPASS && pick_on) {                    /* v04: the scan's pick: security, password, SSID (last: the join) */
            pick_on = 0;
            rad_wl_sec = pick_sec % 3; net_put("wlansec", k_sec[rad_wl_sec]); net_sent(&rad_wl_sec);
            if (e_str[0]) { net_put("wlanpass", e_str); rad_wl_haspass = 1; }
            snprintf_(rad_wl_ssid, sizeof rad_wl_ssid, "%s", pick_ssid);
            net_put("wlanssid", rad_wl_ssid);
            rad_say("joining %s", rad_wl_ssid);
        } else if (id == I_WLAPPASS) {                              /* v04: WPA2 needs 8..63 characters (checked above; empty = unchanged) */
            if (L) { net_put("wlanappass", e_str); rad_wl_aphaspass = 1; rad_say("AP password set"); }
        } else if (id == I_WLPASS || id == I_BTPIN) {               /* (empty = unchanged: the old one is never shown) */
            if (e_str[0]) { net_put(id == I_WLPASS ? "wlanpass" : "btpin", e_str); if (id == I_WLPASS) rad_wl_haspass = 1; else rad_bt_haspin = 1; rad_say("%s set", id == I_WLPASS ? "WLAN password" : "Bluetooth PIN"); }
        } else if (!streq(e_str, e_old_str)) {
            char *d = id == I_WLSSID ? rad_wl_ssid : id == I_WLAPSSID ? rad_wl_apssid : rad_bt_name;
            snprintf_(d, id == I_BTNAME ? (int)sizeof rad_bt_name : (int)sizeof rad_wl_ssid, "%s", e_str);
            net_put(id == I_WLSSID ? "wlanssid" : id == I_WLAPSSID ? "wlanapssid" : "btname", d);
        }
        { volatile char *w = e_str; for (unsigned i = 0; i < sizeof e_str; i++) w[i] = 0; }
        kbd_show = 0;
    }
    if (e_k >= 0 && NET_ID(it[e_k].id)) net_flush();               /* M4: on/off, choice, port: applied at once */
    e_k = -1;
    back_to_group();
}
void set_edit_cancel(void)
{
    pick_on = 0;
    if (e_k >= 0) {
        if (it[e_k].kind == K_STR || it[e_k].kind == K_NUM) { volatile char *w = e_str; for (unsigned i = 0; i < sizeof e_str; i++) w[i] = 0; kbd_show = 0; }   /* (v04: nothing was stored while typing) */
        else if (it[e_k].kind != K_IMG && it[e_k].id != I_WLSCAN && e_val != e_old) put(it[e_k].id, e_old);
    }
    e_k = -1;
    back_to_group();
}
void set_edit_texts(char *name, char *val, char *help, int cap)
{
    int lo, hi, dg;
    name[0] = val[0] = help[0] = 0;
    if (e_k < 0) return;
    snprintf_(name, cap, "%s > %s", it[e_k].g < G_N ? grp_name[it[e_k].g] : it[e_k].g == G_BTHS ? "Headset" : it[e_k].g == G_OTA ? "Firmware update" : it[e_k].g == G_FMR ? "FM / repeater" : it[e_k].g == G_REC ? "Recorder" : "", it[e_k].name);   /* (20261224: the groups without a tile were read past grp_name[]) */
    switch (it[e_k].kind) {
    case K_STR: case K_NUM: kbd_bind(B_KBD_TEXT, 0, val, cap); kbd_bind(B_KBD_COUNT, 0, help, cap); return;   /* (v04: the keyboard's; masked unless SHOW) */
    case K_INT:
        int_info(it[e_k].id, &lo, &hi, &dg);
        label(it[e_k].id, e_val, val, cap);
        if (dg) snprintf_(help, cap, "digit %d of %d (< > move): %d .. %d", e_cur + 1, dg, lo, hi);
        else snprintf_(help, cap, "%d .. %d: MULTI or -/+, push = OK", lo, hi);
        return;
    default:
        label(it[e_k].id, e_val, val, cap);
        if (it[e_k].kind == K_IMG) snprintf_(help, cap, "CRC-checked against the allow-list (OK)");
        else snprintf_(help, cap, "MULTI or - / +; MULTI push = OK");
        return;
    }
}
void set_xvtr_open(int field)               /* XVTR screen rows (20261218v30): 0 name, 1 IF, 2 RF, 3 LO error, 4 TX delay, 5 power */
{
    static const int ids[6] = { I_XNAME, I_XIF, I_XRF, I_XERR, I_XTXD, I_XPWR };
    build();
    set_grp = G_XVTR;
    for (int i = 0; i < rad_menu_count(); i++) if (it[item_of(G_XVTR, i)].id == ids[field % 6]) { rad_menu_do(i, 1); return; }
}

/* ---------------------------------------------------------------- transverter profiles in RADIO.CFG */
void set_xvtr_reset(void)
{
    for (int i = 0; i < 4; i++) { memset(&ui_xv[i], 0, sizeof ui_xv[i]); snprintf_(ui_xv[i].name, sizeof ui_xv[i].name, "XVTR%d", i + 1); }   /* (unused: IF 0; power limit 0 = TX inhibited) */
}
static int field(const char **p, int32_t *v)
{
    int neg = **p == '-', any = 0; int64_t x = 0;
    if (neg) (*p)++;
    while (**p >= '0' && **p <= '9') { x = x * 10 + (**p - '0'); (*p)++; any = 1; if (x > 2000000000) return -1; }
    if (!any) return -1;
    if (**p == ',') (*p)++;
    *v = (int32_t)(neg ? -x : x);
    return 0;
}
int set_xvtr_parse(int n, const char *v)    /* 20261218v30: "v2,name,if,rf,loerr,txdelay,pwr"; the old "name,rflo,rfhi,if,loerr,pwr" (RF = rflo, no TX delay) */
{
    struct xvtr x; int32_t a[5]; int L = 0, v2 = v[0] == 'v' && v[1] == '2' && v[2] == ',';   /* (a name is capitals: never "v2") */
    if (n < 0 || n > 3) return -1;
    memset(&x, 0, sizeof x);
    if (v2) v += 3;
    while (*v && *v != ',' && L < 9) x.name[L++] = *v++;
    if (*v != ',') return -1;
    v++;
    for (int i = 0; i < 5; i++) if (field(&v, &a[i])) return -1;
    if (*v) return -1;
    if (v2) { x.if_khz = (uint32_t)a[0]; x.rf_khz = (uint32_t)a[1]; x.lo_err_hz = a[2]; x.txdelay_ms = (uint16_t)a[3]; x.pwr_mw = (uint16_t)a[4]; }
    else { x.rf_khz = (uint32_t)a[0]; x.if_khz = (uint32_t)a[2]; x.lo_err_hz = a[3]; x.pwr_mw = (uint16_t)a[4]; }   /* (a[1], the old "RF to": dropped) */
    if (a[0] < 0 || a[1] < 0 || (v2 && (a[0] > 470000 || a[1] > 300000000 || a[3] > 500 || (a[3] > 0 && a[3] < 10)))) return -1;
    if (a[v2 ? 2 : 3] < -99999 || a[v2 ? 2 : 3] > 99999 || a[4] < 0 || a[4] > 10000) return -1;
    ui_xv[n] = x;
    xvtr_sync();
    return 0;
}

/* ---------------------------------------------------------------- the settings store (M1.5, docs/API.md 6): every managed key goes
 * to the RT-core's store with SETTINGS_PUT when the menu is left with a change (or "Keep settings"); at start the application asks
 * for each with SETTINGS_GET. In this build the store is RAM only (EEP_WRITE_ENABLE=0): the values last until power-off. */
static const char *const managed[] = { "bl", "theme", "home", "aa", "bootmute", "af", "mute", "aflimit", "agc", "step", "mstep", "dialdiv",
                                       "scope3d", "scopeauto", "wfmap", "range", "wfspeed", "speed3d", "scopeacc", "smooth", "meterstyle", "meterdyn", "pep",
                                       "smeterdbm", "widespan", "rows3d", "depth3d", "amp3d", "xvtr1", "xvtr2", "xvtr3", "xvtr4", "cwprac", "cwmode", "cwwpm", "cwweight", "cwratio", "cwrev", "cwpitch", "cwlevel", "txpower", "cwbkin", "ssbbw", "cessb", "cessblvl",
                                       "eqtx", "eqtxl", "eqtxm", "eqtxh", "eqrx", "eqrxl", "eqrxm", "eqrxh", "micgate", "splitofs", "pmrtx", "fmtmode", "fmtone", "fmdcs", "fmdcsp", "apo", "bltimer", "meterpeak", "pocorr", "micud", "mica", "micb" };   /* (20261222v96: meterpeak) */   /* (20261218: PMR446 TX, FM tones; 20261222v94: auto power off, backlight timer) */   /* (v21: the Equalizer group; 20261218: splitofs) */
static const char *const eq_keys[8] = { "eqtx", "eqtxl", "eqtxm", "eqtxh", "eqrx", "eqrxl", "eqrxm", "eqrxh" };   /* v21: k = 4 x rx + 0 on / 1..3 band */
static int eq_key(const char *k) { for (int i = 0; i < 8; i++) if (streq(k, eq_keys[i])) return i; return -1; }
#define NMAN (int)(sizeof managed / sizeof managed[0])
static int line_of(int m, char *o, int cap)                         /* "key=value" of managed key m */
{
    const char *k = managed[m];
    if (k[0] == 'x' && k[1] == 'v') {
        const struct xvtr *x = &ui_xv[k[4] - '1'];
        return snprintf_(o, cap, "%s=v2,%s,%u,%u,%d,%u,%u", k, x->name, x->if_khz, x->rf_khz, x->lo_err_hz, x->txdelay_ms, x->pwr_mw);   /* (20261218v30: only the new format) */
    }
    if (streq(k, "theme")) return snprintf_(o, cap, "theme=%s", k_theme[rad_theme & 3]);
    if (streq(k, "home")) return snprintf_(o, cap, "home=%s", k_home[get(I_HOME)]);
    if (streq(k, "agc")) return snprintf_(o, cap, "agc=%s", k_agc[rad_agc & 3]);
    if (streq(k, "scopeacc")) return snprintf_(o, cap, "scopeacc=%s", rad_scope_acc ? "peak" : "avg");
    if (streq(k, "wfmap")) return snprintf_(o, cap, "wfmap=%s", rad_wfmap == 1 ? "mono" : rad_wfmap == 2 ? "theme" : "classic");
    if (streq(k, "range")) { static const int r[4] = { 30, 45, 60, 75 }; return snprintf_(o, cap, "range=%d", r[rad_scope_range & 3]); }
    if (streq(k, "meterstyle")) return snprintf_(o, cap, "meterstyle=%s", k_style[rad_meter_style & 1]);
    if (streq(k, "meterdyn")) return snprintf_(o, cap, "meterdyn=%s", k_dyn[rad_meter_dyn % 3]);
    if (eq_key(k) >= 0) { int e = eq_key(k); return snprintf_(o, cap, "%s=%d", k, e % 4 ? rad_eq[e / 4][e % 4 - 1] : rad_eq_on[e / 4]); }   /* v21 */
    if (streq(k, "micgate")) return snprintf_(o, cap, "micgate=%d", rad_gate);
    if (rad_fmt_line(k, o, cap)) return (int)strlen(o);            /* 20261218: fmtmode / fmtone / fmdcs / fmdcsp (pmr.c) */
    {
        int v = streq(k, "bl") ? rad_bl : streq(k, "aa") ? rad_aa : streq(k, "bootmute") ? rad_bootmute : streq(k, "aflimit") ? rad_aflimit
              : streq(k, "step") ? rad_step : streq(k, "mstep") ? rad_mstep : streq(k, "dialdiv") ? rad_dialdiv : streq(k, "scope3d") ? rad_scope3d : streq(k, "scopeauto") ? rad_scopeauto
              : streq(k, "wfspeed") ? rad_wf_speed : streq(k, "speed3d") ? rad_3d_speed : streq(k, "smooth") ? rad_scope_smooth : streq(k, "pep") ? rad_pep
              : streq(k, "smeterdbm") ? rad_dbm : streq(k, "widespan") ? rad_widespan : streq(k, "rows3d") ? rad_3d_rows : streq(k, "depth3d") ? rad_3d_depth : streq(k, "amp3d") ? rad_3d_amp : streq(k, "cwprac") ? app_cwset.practice : streq(k, "cwmode") ? app_cwset.mode : streq(k, "cwwpm") ? app_cwset.wpm
              : streq(k, "cwweight") ? app_cwset.weight : streq(k, "cwratio") ? app_cwset.ratio : streq(k, "cwrev") ? app_cwset.reverse
              : streq(k, "cwpitch") ? app_cwset.pitch : streq(k, "cwlevel") ? app_cwset.level : streq(k, "txpower") ? rad_tx_pct : streq(k, "cwbkin") ? rad_bkin : streq(k, "ssbbw") ? rad_tx_bw : streq(k, "cessb") ? rad_cessb : streq(k, "cessblvl") ? rad_cessb_lvl
              : streq(k, "splitofs") ? rad_qsplit_khz : streq(k, "pmrtx") ? rad_txpmr : streq(k, "apo") ? idle_apo_min : streq(k, "bltimer") ? idle_bl_s : streq(k, "meterpeak") ? am_peak_on : streq(k, "pocorr") ? rad_pocorr : streq(k, "micud") ? rad_micud : streq(k, "mica") ? rad_mica : streq(k, "micb") ? rad_micb :*rad_cfg_int(k);
        return snprintf_(o, cap, "%s=%d", k, v);
    }
}
int set_commits, set_save_count;
int set_commit(void)
{
    char kv[O705_SETTING_MAX];
    int bad = 0;
    build();
    for (int i = 0; i < NMAN; i++) {
        memset(kv, 0, sizeof kv);
        line_of(i, kv, (int)sizeof kv);
        if (app_cmd(O705_MSG_SETTINGS_PUT, kv, sizeof kv, 0)) bad++;
    }
    net_flush();                                                    /* M4: WLAN / Bluetooth changes not yet sent (menu left without OK) */
    set_commits++;
    if (!bad) set_dirty = 0;
    return bad ? -1 : 0;
}
int set_save(char *why, int cap)            /* (diag's name: the menu's "leave" and "Keep settings") */
{
    if (set_commit()) { snprintf_(why, cap, "command queue full"); return -1; }
    set_save_count++;
    return 0;
}
void set_request_all(void)
{
    struct o705_setting s;
    set_xvtr_reset();                                               /* 20261218v30: the profiles' defaults (XVTR1..4, unused) before the stored lines - it was never called: empty names */
    for (int i = 0; i < NMAN; i++) {
        memset(&s, 0, sizeof s);
        snprintf_(s.kv, (int)sizeof s.kv, "%s", managed[i]);
        app_cmd(O705_MSG_SETTINGS_GET, &s, sizeof s, 0);
    }
    for (unsigned i = 0; i < sizeof net_keys / sizeof net_keys[0]; i++) {     /* M4: the RT-core's WLAN / Bluetooth keys (shown in the menu) */
        memset(&s, 0, sizeof s);
        snprintf_(s.kv, (int)sizeof s.kv, "%s", net_keys[i]);
        app_cmd(O705_MSG_SETTINGS_GET, &s, sizeof s, 0);
    }
    aprs_request_keys();                                            /* 20261218: MENU > APRS */
    pmr_request();                                                  /* 20261218: pmrch / pmrtones / pmrsql */
    memset(&s, 0, sizeof s); snprintf_(s.kv, (int)sizeof s.kv, "txmicslot");   /* 20261219v15: the current MIC gain slot (later changes come by themselves) */
    app_cmd(O705_MSG_SETTINGS_GET, &s, sizeof s, 0);
    rad_state_request();                                            /* 20261218v25: the operating state last (its step / AF win over the keys above) */
}
static int num(const char *s, int lo, int hi, int *v)
{
    int x = 0, n = 0, neg = *s == '-';
    if (neg) s++;
    if (!*s) return 0;
    for (; *s; s++) { if (*s < '0' || *s > '9' || ++n > 9) return 0; x = x * 10 + (*s - '0'); }
    if (neg) x = -x;
    if (x < lo || x > hi) return 0;
    *v = x; return 1;
}
static int pick(const char *v, const char *const *t, int n) { for (int i = 0; i < n; i++) if (streq(v, t[i])) return i; return -1; }
int set_loaded;                             /* managed keys taken from the store at start (tests) */
void set_load_key(const char *kv)           /* "key=value" (EV_SETTING); "key=" = not stored: the default stays */
{
    char k[16]; const char *v; int n = 0, x;
    while (kv[n] && kv[n] != '=' && n < 15) { k[n] = kv[n]; n++; }
    k[n] = 0;
    if (kv[n] != '=') return;
    if (net_load(k, kv + n + 1)) return;                            /* M4 (an empty value counts there: "none") */
    if (streq(k, "vfo")) { rad_vfo_load(kv + n + 1); return; }      /* 20261218: the RT-core's VFO pair (not a stored key) */
    if (streq(k, "txmicslot")) { rad_mic_slot(kv + n + 1); return; }   /* 20261219v15: the RT-core's current MIC gain slot (radio.c) */
    if (rad_state_key(k, kv + n + 1)) return;                       /* 20261218v25: the operating state (rstate / rstk<band>, radio.c; empty = none stored) */
    if (fmr_load_key(k, kv + n + 1)) return;                        /* 20261225: dupdir / dupofs* / fmsqltype, mem<NN> / memgo / memstat (fmrep.c; empty values too) */
    if (!kv[n + 1]) return;
    v = kv + n + 1;
    set_loaded++;
    if (streq(k, "bl") && num(v, 1, 100, &x)) rad_backlight(x);
    else if (streq(k, "theme") && (x = pick(v, k_theme, 4)) >= 0) ui_theme_set(x);
    else if (streq(k, "home") && (x = pick(v, k_home, 4)) >= 0) { ui_home = x == 1 ? SC_ANALOG : x == 2 ? SC_DUAL : x == 3 ? SC_METER : SC_MAIN; if (ui_is_home(ui_cur)) ui_go(ui_home); }
    else if (streq(k, "aa") && num(v, 0, 1, &x)) { rad_aa = x; rad_ui_fresh(); }
    else if (streq(k, "bootmute") && num(v, 0, 1, &x)) rad_bootmute = x;
    else if ((streq(k, "af") && num(v, 0, 255, &x)) || (streq(k, "mute") && num(v, 0, 1, &x))) *rad_cfg_int(k) = x;
    else if (streq(k, "aflimit") && num(v, 1, 255, &x)) rad_aflimit = x;
    else if (streq(k, "agc") && ((x = pick(v, k_agc, 4)) >= 0 || num(v, 0, 3, &x))) rad_agc = x;     /* (names; M1 stored 0..3) */
    else if (streq(k, "step") && num(v, 10, 1000000, &x)) rad_step = x;
    else if (streq(k, "mstep") && num(v, 0, 100000, &x) && (x == 0 || x == 1000 || x == 5000 || x == 10000 || x == 100000)) rad_mstep = x;
    else if (streq(k, "dialdiv") && num(v, 1, 8, &x)) rad_dialdiv = x;
    else if (streq(k, "micud") && num(v, 0, 1, &x)) rad_micud = x;
    else if (streq(k, "mica") && num(v, 0, RAD_MICFN_N - 1, &x)) rad_mica = x;
    else if (streq(k, "micb") && num(v, 0, RAD_MICFN_N - 1, &x)) rad_micb = x;
    else if (streq(k, "scope3d") && num(v, 0, 1, &x)) rad_scope3d = x;
    else if (streq(k, "scopeauto") && num(v, 0, 1, &x)) rad_scopeauto = x;
    else if (streq(k, "wfmap") && (x = pick(v, (const char *const[]){ "classic", "mono", "theme" }, 3)) >= 0) rad_wfmap = x;
    else if (streq(k, "range") && (x = pick(v, (const char *const[]){ "30", "45", "60", "75" }, 4)) >= 0) rad_scope_range = x;
    else if (streq(k, "wfspeed") && num(v, 0, 5, &x)) rad_wf_speed = x;
    else if (streq(k, "speed3d") && num(v, 0, 5, &x)) rad_3d_speed = x;
    else if (streq(k, "scopeacc") && (x = pick(v, (const char *const[]){ "avg", "peak" }, 2)) >= 0) rad_scope_acc = x;
    else if (streq(k, "smooth") && num(v, 0, 4, &x)) rad_scope_smooth = x;
    else if (streq(k, "meterstyle") && (x = pick(v, k_style, 2)) >= 0) rad_meter_style = x;
    else if (streq(k, "meterdyn") && (x = pick(v, k_dyn, 3)) >= 0) rad_meter_dyn = x;
    else if (streq(k, "pep") && num(v, 0, 1, &x)) rad_pep = x;
    else if (streq(k, "meterpeak") && num(v, 0, 1, &x)) am_peak_on = x;   /* 20261222v96: the METER screen's ghost needle (default 0) */
    else if (streq(k, "pocorr") && num(v, 0, 1, &x)) rad_tx_pocorr(x);   /* 20261228 (issue 16): the Po bench correction (default 0) */
    else if (streq(k, "smeterdbm") && num(v, 0, 1, &x)) rad_dbm = x;
    else if (streq(k, "widespan") && num(v, 0, 1, &x)) rad_widespan = x;
    else if (streq(k, "rows3d") && num(v, 8, 192, &x)) rad_3d_rows = x;
    else if (streq(k, "depth3d") && num(v, 20, 90, &x)) rad_3d_depth = x;
    else if (streq(k, "amp3d") && num(v, 20, 90, &x)) rad_3d_amp = x;
    else if (k[0] == 'x' && k[1] == 'v' && k[2] == 't' && k[3] == 'r' && k[4] >= '1' && k[4] <= '4' && !k[5]) set_xvtr_parse(k[4] - '1', v);
    else if (streq(k, "cwprac") && num(v, 0, 1, &x)) { app_cwset.practice = (uint8_t)x; cw_send(); }
    else if (streq(k, "cwmode") && num(v, 0, 4, &x)) { app_cwset.mode = (uint8_t)x; cw_send(); }
    else if (streq(k, "cwwpm") && num(v, 5, 50, &x)) { app_cwset.wpm = (uint8_t)x; cw_send(); }
    else if (streq(k, "cwweight") && num(v, 25, 75, &x)) { app_cwset.weight = (uint8_t)x; cw_send(); }
    else if (streq(k, "cwratio") && num(v, 28, 45, &x)) { app_cwset.ratio = (uint8_t)x; cw_send(); }
    else if (streq(k, "cwrev") && num(v, 0, 1, &x)) { app_cwset.reverse = (uint8_t)x; cw_send(); }
    else if (streq(k, "cwpitch") && num(v, 300, 900, &x)) { app_cwset.pitch = (uint16_t)x; cw_send(); }
    else if (streq(k, "cwlevel") && num(v, 0, 100, &x)) { app_cwset.level = (uint8_t)x; cw_send(); }
    else if (streq(k, "txpower") && num(v, 0, 100, &x)) rad_tx_pct = x;          /* v12 */
    else if (streq(k, "cwbkin") && num(v, 0, 100, &x)) rad_bkin = x;
    /* (micgain, v15..20261219v14: no longer the application's - the RT-core reads it once as the default of its MIC gain slots) */
    else if (streq(k, "ssbbw") && num(v, 2100, 2400, &x)) rad_tx_ssbbw(x);     /* v20: 2100 | 2400 */
    else if (streq(k, "cessb") && num(v, 0, 1, &x)) rad_tx_cessb(x, rad_cessb_lvl);        /* 20261225 (issue 12): CESSB 0 | 1 */
    else if (streq(k, "cessblvl") && num(v, 1, 12, &x)) rad_tx_cessb(rad_cessb, x);      /* its level, dB */
    else if (eq_key(k) >= 0 && num(v, eq_key(k) % 4 ? -10 : 0, eq_key(k) % 4 ? 10 : 1, &x)) {   /* v21: eqtx / eqrx 0|1, the bands -10..+10 */
        int e = eq_key(k);
        if (e % 4) rad_eq[e / 4][e % 4 - 1] = x; else rad_eq_on[e / 4] = x;
        rad_eq_send(e / 4);
    }
    else if (streq(k, "micgate") && num(v, 0, 1, &x)) rad_tx_gate(x);
    else if (streq(k, "splitofs") && num(v, -9999, 9999, &x)) rad_qsplit_khz = x;   /* 20261218: the quick-split offset, kHz */
    else if (streq(k, "pmrtx") && num(v, 0, 1, &x)) rad_txpmr_set(x);   /* 20261218: PMR446 TX (default 0) */
    else if (streq(k, "apo") && num(v, 0, 120, &x) && (x == 0 || x == 30 || x == 60 || x == 90 || x == 120)) idle_apo_min = x;   /* 20261222v94: auto power off, minutes (default 0 = OFF) */
    else if (streq(k, "bltimer") && num(v, 0, 300, &x) && (x == 0 || x == 15 || x == 30 || x == 60 || x == 180 || x == 300)) idle_bl_s = x;   /* backlight timer, seconds (default 0 = OFF) */
    else if (pmr_load_key(k, v)) { }                                /* 20261218: pmrch / pmrtones / pmrsql, fmtmode / fmtone / fmdcs / fmdcsp */
    else if (!dgv_load_key(k, v) && !aprs_load_key(k, v)) set_loaded--;     /* 20261218: the DIGI screen's stored Q65 choice (dgq65) */
}
/* 20261223v04 (api/civhook.h): the CI-V engine's bridge to the managed keys - read = the value as stored (line_of), set = the same path as a
 * stored line at start (set_load_key: its checks; refused when the value read back differs), then SETTINGS_PUT of the key (stored like a
 * MENU change) */
static int man_idx(const char *k) { for (int i = 0; i < NMAN; i++) if (streq(k, managed[i])) return i; return -1; }
static int man_int(int m, int *v)
{
    char kv[O705_SETTING_MAX]; const char *p; int x = 0, neg = 0;
    line_of(m, kv, (int)sizeof kv);
    for (p = kv; *p && *p != '='; p++) { }
    if (*p++ != '=') return -1;
    if (*p == '-') { neg = 1; p++; }
    if (*p < '0' || *p > '9') return -1;
    while (*p >= '0' && *p <= '9') x = x * 10 + (*p++ - '0');
    if (*p) return -1;
    *v = neg ? -x : x;
    return 0;
}
void set_put_key(const char *k)                                     /* one managed key to the store (SETTINGS_PUT of its line) */
{
    char kv[O705_SETTING_MAX]; int m = man_idx(k);
    if (m < 0) return;
    memset(kv, 0, sizeof kv); line_of(m, kv, (int)sizeof kv);
    app_cmd(O705_MSG_SETTINGS_PUT, kv, sizeof kv, 0);
}
int app_civ_key(const char *k, int put, int *v)
{
    char kv[O705_SETTING_MAX]; int m = man_idx(k), now;
    { int r_ = fmr_civ_key(k, put, v); if (r_ != -2) return r_; }   /* 20261225: dupdir / dupofs (fmrep.c) */
    if (m < 0 || k[0] == 'x') return -1;                            /* (the TRV profiles: app_civ_xv_*) */
    if (streq(k, "txpower")) {
        if (!put) { *v = rad_tx_pct; return 0; }
        if (*v < 0 || *v > 100) return -1;
        memset(kv, 0, sizeof kv); snprintf_(kv, sizeof kv, "txpower=%d", *v);
        if (app_cmd(O705_MSG_SETTINGS_PUT, kv, sizeof kv, 0)) return -1;
        rad_tx_pct = *v; rad_ui_mark(); return 0;
    }
    if (streq(k, "fmdcsp")) {                                       /* (stored as n / i: 0 / 1 here) */
        if (!put) { *v = rad_fmt_inv; return 0; }
        if (*v < 0 || *v > 1) return -1;
        snprintf_(kv, (int)sizeof kv, "fmdcsp=%c", *v ? 'i' : 'n'); set_load_key(kv); set_put_key(k); rad_ui_mark(); return 0;
    }
    if (!put) return man_int(m, v);
    if ((streq(k, "bl") && v_bl[idx_of(v_bl, N(v_bl), *v)] != *v) || (streq(k, "step") && v_step[idx_of(v_step, N(v_step), *v)] != *v)) return -1;   /* (only what MENU can show) */
    if (streq(k, "fmdcs")) snprintf_(kv, (int)sizeof kv, "fmdcs=%03d", *v); else snprintf_(kv, (int)sizeof kv, "%s=%d", k, *v);   /* (DTCS: 3 octal digits) */
    set_load_key(kv);
    if (man_int(m, &now) || now != *v) return -1;
    set_put_key(k);
    rad_ui_mark();
    return 0;
}
int set_group_back(void)                    /* 20261216v05: BACK / EXIT on MENU > Bluetooth > Headset = MENU > Bluetooth (its Headset row): 1 = done */
{
    int n = 0, k = 0;
    if (ui_cur == SC_GROUP && (set_grp == G_OTA || set_grp == G_REC || set_grp == G_RECL)) {   /* 20261224: Firmware update -> MENU > System (its row); 20261225: Recorder -> Audio, Recordings -> Recorder */
        int g = set_grp == G_OTA ? G_SYSTEM : set_grp == G_REC ? G_AUDIO : G_REC, row = set_grp == G_OTA ? I_OTA : set_grp == G_REC ? I_RECG : I_RECLIST;
        set_grp = g;
        for (int j = 0; j < n_it; j++) if (it[j].g == g) { if (it[j].id == row) k = n; n++; }
        rad_sel = k; rad_menu_page = k / 5; net_stat_t = 0;
        rad_ui_mark();
        return 1;
    }
    if (ui_cur == SC_GROUP && set_grp == G_FMR) {                   /* 20261225: FM / repeater / memories -> MENU > Receiver (its row) */
        set_grp = G_RX;
        for (int j = 0; j < n_it; j++) if (it[j].g == G_RX) { if (it[j].id == I_FMR) k = n; n++; }
        rad_sel = k; rad_menu_page = k / 5;
        rad_ui_mark();
        return 1;
    }
    if (ui_cur != SC_GROUP || set_grp != G_BTHS) return 0;
    set_grp = G_BT;
    for (int j = 0; j < n_it; j++) if (it[j].g == G_BT && wl_shown(j)) { if (it[j].id == I_BTHS) k = n; n++; }
    rad_sel = k; rad_menu_page = k / 5; net_stat_t = 0;
    rad_ui_mark();
    return 1;
}
