/* open705 - module POWER (m_power.c, m_power_ui.c; documentation: M_POWER.md).
 * Supply sensing, charger BQ25703A with ICOM's own limits, battery estimate, power-off (deep standby),
 * charge-while-off, low-battery shutdown, backlight power save, LCD page POWER, console `power ...`. */
#ifndef M_POWER_H
#define M_POWER_H
#include <stdint.h>

enum { PW_SRC_NONE = 0, PW_SRC_USB1, PW_SRC_USB2, PW_SRC_USB3, PW_SRC_USB4, PW_SRC_DC };      /* stock power struct +5 / +6 */
enum { PW_CHG_IDLE = 0, PW_CHG_WAIT, PW_CHG_PRE, PW_CHG_FAST, PW_CHG_FULL, PW_CHG_TIMEOUT };  /* stock power struct +0x39 */
enum { PW_BAT_NONE = 0, PW_BAT_LOW, PW_BAT_PACK };                                            /* stock power struct +0x34 */
enum { PW_PROF_OPERATE = 0, PW_PROF_OFF, PW_PROF_MID };     /* stock +9 = 1 (radio on), 0 (charge while off), 2 */
enum { PW_ST_RUN = 0, PW_ST_CHARGE_OFF, PW_ST_OFF };
/* reasons that keep the charge off (bit mask) */
#define PW_H_NOSRC   0x0001u    /* no usable source */
#define PW_H_NOBAT   0x0002u    /* no pack / pack below 5.85 V without the sub-CPU's sense value */
#define PW_H_HOT     0x0004u
#define PW_H_COLD    0x0008u
#define PW_H_NOTEMP  0x0010u    /* no temperature reading (sub-CPU link down / other sub firmware) */
#define PW_H_VIN     0x0020u    /* DC outside ICOM's window */
#define PW_H_SENSE   0x0040u    /* BTVIN and BTSENC disagree */
#define PW_H_CHIP    0x0080u    /* charger does not answer / wrong id / keeps losing its registers */
#define PW_H_CHGOK   0x0100u    /* CHG_OK low although a source is there */
#define PW_H_USBIN   0x0200u    /* USB data port and `power usbin off` */

struct pw_status {
    uint8_t  state, mgr_on, profile, pack_sel, usbin, lowbat_on, save_on;
    uint8_t  dc, vbus, btdet, chg_ok, prochot, usb_int;         /* pins, 1 = present / high as named */
    uint8_t  src, usb_class, usb_done;
    uint16_t an7, bat_mv; uint8_t bat_type, bat_level, bat_pct, bat_icon, low;
    uint8_t  sub_ok; uint16_t vin, temp, bts, vdl, thml, vin_mv;
    uint8_t  chip_ok, id[2]; uint16_t chg_status, vbus_mv, vbat_mv, vsys_mv, ichg_ma, idchg_ma, iin_ma;
    uint8_t  chg; uint16_t hold, ichg_set, vchg_set, iin_set, chg_min, limit_min;
    uint16_t wake;                                              /* DSFR at start (flags 0x2418) */
};
extern struct pw_status pw;
int  power_iin_ma(void);                    /* 0.8L: the charger's input current, 50 mA steps; -1 = not valid (no source / ADC not started) */
int  power_ibat_ma(void);                   /* battery discharge current on the battery alone, 256 mA steps; -1 = not valid */
int  power_vd_mv(void);                     /* VDL = the PA supply (SM p93 / p86); -1 = no sub-CPU reading */
void power_sense_now(void);                    /* the sub-CPU's analog values once (VIN for module RADIO's Vd meter) */

void power_init(void);                      /* after the console and the LCD are up: wake reason, charge-only start */
int  power_boot_charge_only(void);          /* 1 = woken by a supply source: no automatic test run */
void power_poll(void);                      /* main loop, top level only */
void power_cmd(char *arg);                  /* console `power ...` */
void power_off(const char *why, int deep);  /* deep = 0: charge-while-off if that applies; does not return when it switches off */
void power_event(const char *fmt, ...);
int  power_charger_write_allowed(uint8_t reg, const uint8_t *buf, int n);     /* the gate inside i2c_write() */
void power_refresh(int full);               /* read everything now (full: sub-CPU values + charger) */
/* LCD page POWER (m_power_ui.c) */
int  ui_power_page(void);
void power_page_show(void);                 /* the page is outside the NEXT PAGE cycle: shown only by this */
int  power_page_redraw(void);               /* ui_redraw(): 1 = this page was drawn */
int  power_page_touch(int x, int y);        /* ui_poll(): 1 = the touch was on this page */
void power_page_poll(void);
const char *pw_src_name(int s);
const char *pw_chg_name(int c);
void pw_hold_text(char *b, int cap);
extern char pw_last_event[48];
#endif
