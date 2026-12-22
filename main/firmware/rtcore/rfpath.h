/* open705 product firmware - the receive path of the RF / PA units (rfpath.c, the RT-core port of main/diag/rf_path.c's receive
 * parts) and the calibration block it reads (cal.c). */
#ifndef RFPATH_H
#define RFPATH_H
#include <stdint.h>
enum { RFP_T_FAIL = -1, RFP_T_SAME = 0, RFP_T_ROW = 1, RFP_T_LENT = 2 };
int  rfp_dac_refresh(void);              /* 20261219v13: the tuned-filter D/A words again (TRAPV after the IF plan became known); RFP_T_* */
int  rfp_tune(uint32_t hz);             /* the band row of hz (frames + relays) only on a row change, else the tuned-filter D/A words; RFP_T_* */
int  rfp_band(int row);                 /* the stock receive frames of band-table row 0..28; 0 ok */
int  rfp_off(void);                     /* idle: chains zero, RESL low, selects released, PWRS reference given back; 1 = was on */
void rfp_fault_reset(void);             /* safe_state(): pins only (the rails are dropped by the caller) */
int  rfp_active(void);
int  rfp_row(void);                     /* band-table row of the selection, -1 = none / off */
int  rfp_row_of(uint32_t hz);
int  rfp_preamp(void);                  /* 0 off, 1, 2 */
int  rfp_att(void);
int  rfp_set_preamp(int k);             /* 0 ok, -1 = path not up / failed (rfp_error) */
int  rfp_set_att(int on);
void rfp_lend(void);                    /* M2: the transmitter has the path (rfp_tune does nothing) */
int  rfp_resume(void);                  /* M2: the selection sent again after transmit; 0 ok */
const char *rfp_error(void);
void rfp_ovr_clear(void);               /* 20261222v95: the RAM-only receive-word override of `rf ovr` off again (TX enable, a row change does it too) */
int  rfp_ovr_console(const char *a, char *o, int cap);   /* console `rf ovr ...` */
void rfp_decode(char *o, int size);     /* the selection, one line (log) */

/* cal.c: the radio's calibration block (EEPROM logical 0x3FD00, 0x194 bytes), READ ONLY; the stock defaults when it is not
 * readable / not plausible. The tuned-filter voltages of the receive path come from it. */
#define CAL_SIZE 0x194u
const uint8_t *cal_get(void);
int cal_from_eeprom(void);              /* 1 = this radio's block is used */
int cal_drive_default(int g);           /* 20261220v68: 1 = cal group g's drive bytes = ICOM's ROM default (never aligned) */
int cal_bias_default(int g);            /* 20261220v68: 1 = cal group g's PA bias FIDV / DIDV = ICOM's ROM default (never aligned) */
int cal_po_default(int g);              /* 20261220v80: 1 = cal group g's Po points (+0x1A + 14 g) = ICOM's ROM default */
int cal_curve_default(int g);           /* 20261220v80: 1 = cal group g's power curve (+0x5E + 8 g) = ICOM's ROM default */
const uint8_t *cal_rom(void);          /* 20261220v68: ICOM's ROM default block (`tx cal`) */
const uint16_t *cal_touch(void);        /* the touch table t[8] (main/probes/panel/touch.c touch_to_screen_cal): this radio's or the stock one */
int cal_touch_from_eeprom(void);        /* 1 = this radio's touch table is used */
#endif
