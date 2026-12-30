/* open705 product firmware - the CI-V engine's hooks into the application (20261223v04, docs/CIV.md).
 *
 * The CI-V engine (rtcore/civ.c) answers from the RT-core's own state; a few stock commands and the open705 transverter extension
 * (command 7F) need what only the application has: its settings (tuning step, CW keyer, backlight, auto power off, split offset,
 * meter peak hold) and the transverter profiles / the active TRV band (app/xvtr.c). These hooks are that bridge, in the pattern of
 * app_state_save (rtcore/rt.h): weak defaults in civ.c answer "no" (the command gets FA), the application's strong definitions
 * (app/menu.c, app/xvtr.c) replace them. They run in the main loop (rtcore_poll -> ext_poll -> civ_rx), never in an interrupt; an
 * application change they make is sent to the RT-core with app_cmd as every other application change (queued, applied at the next
 * pass), stored like a MENU change (SETTINGS_PUT of the managed key).
 *
 * Command bytes of the transverter extension (one place, they may move after the Hamlib review): CIV_X_CMD and the CIV_X_* below. */
#ifndef CIVHOOK_H
#define CIVHOOK_H
#include <stdint.h>

/* ---- the open705 extension command (docs/CIV.md "open705 extension"): no Icom reference guide we have defines command 7F */
#define CIV_X_CMD       0x7Fu
#define CIV_X_IDENT     0x00u   /* read: "open705" + fw version (11 ASCII) + protocol version (BCD) + capability bits */
#define CIV_X_ACTIVE    0x01u   /* read / set: the active TRV band, 1 byte BCD 00 = none (the radio's own bands), 01..04 = profile 1..4 */
#define CIV_X_RF        0x02u   /* read / set: the TRV RF (displayed) frequency, 6 bytes LE BCD Hz; FA with no TRV band / outside */
#define CIV_X_FREQMODE  0x03u   /* read / set: "CI-V frequency on TRV" 00 = IF, 01 = RF (default; key civxvrf) */
#define CIV_X_FIELD     0x04u   /* 04 pp ff [data]: one field of profile pp (BCD 01..04), read without data, write with data */
#define CIV_X_PROFILE   0x05u   /* 05 pp: the whole profile record (read only) */
#define CIV_X_DGSTAT    0x10u   /* read: the decoder status (state, mode, sub, newest / oldest line seq, lines held, IQ sets lost, mode name) */
#define CIV_X_LINES     0x11u   /* 11 <since: 4 BCD> <max: 1 BCD 01..16>: one frame per decode line after since, then an end frame */
#define CIV_X_SPOTS     0x12u   /* 12 <since> <max>: the CW skimmer spots after since (as 11) */
#define CIV_X_RDS       0x13u   /* read: RDS (decoding, sync, PI, PS, RadioText) */
#define CIV_X_PROTO     0x01u   /* protocol version of the extension (BCD) */
#define CIV_X_CAPS      0x1Fu   /* bit 0 TRV profiles + bands, bit 1 RF / IF frequency switch, bit 2 6-byte frequencies >= 10 GHz, bit 3 CI-V transceive,
                                 * bit 4 the decodes (7F 10..13, key civdgpush) */
/* field numbers (ff) of CIV_X_FIELD */
enum { CIV_XF_NAME = 0, CIV_XF_IF, CIV_XF_RF, CIV_XF_LOERR, CIV_XF_TXD, CIV_XF_PWR, CIV_XF_VALID, CIV_XF_N };
#define CIV_XV_NAME 9           /* the name field: 9 ASCII bytes, space padded (MENU > Transverters > Name: up to 9 characters) */
#define CIV_XV_N    4           /* profiles */

/* one transverter profile as the application has it (app/ui.h struct xvtr + whether it is a band now) */
struct civ_xv { char name[10]; uint32_t if_khz, rf_khz; int32_t lo_err_hz; uint16_t txdelay_ms, pwr_mw; uint8_t valid; };

/* ---- the hooks (application side; weak "no" defaults in rtcore/civ.c) */
int     app_civ_key(const char *key, int put, int *v);   /* an application setting by its managed key (menu.c): put 0 = read *v,
                                                          * 1 = set *v (applied, stored as a MENU change); 0 ok, -1 no such key / refused */
int     app_civ_xv_get(int p, struct civ_xv *o);         /* profile p 0..3: 0 ok */
int     app_civ_xv_set(int p, int field, const struct civ_xv *v);   /* one field (CIV_XF_*) of profile p from v, checked as MENU checks
                                                          * it (range, IF != RF, characters): 0 taken (and stored), -1 refused */
int     app_civ_xv_active(void);                         /* the active TRV band's profile 0..3, -1 none */
int     app_civ_xv_activate(int p);                      /* p 0..3: that TRV band, -1: back to the radio's own bands; 0 ok, -1 refused */
int64_t app_civ_xv_offset(void);                         /* the active band's RF - IF (Hz, xvtr_offset_hz), 0 none */
int     app_civ_xv_rf_to_if(uint64_t rf, uint32_t *if_hz);   /* xvtr_rf_to_if: 0 ok, -1 no band / outside the radio */
/* Resolve without changing state; commit only after the RT-core accepts the IF and applies the TX limits. */
int     app_civ_xv_resolve(uint64_t rf, int region, int *profile, uint32_t *if_hz);
int     app_civ_xv_ready(void);
void    app_civ_xv_commit(int profile, uint32_t if_hz);
#endif
