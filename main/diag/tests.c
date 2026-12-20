/* open705 diagnostic firmware - the test list, in the priority order of docs/HW_INVENTORY.md section 5.
 * evid: SCH = service manual, RE = stock firmware analysis, HW = seen on a radio, EMU = emulation only. */
#include "diag.h"
#define T(n) int n(struct tctx *c)
T(t_ram); T(t_qspi); T(t_sd); T(t_usb); T(t_clock); T(t_wdt); T(t_eeprom); T(t_lcd); T(t_touch); T(t_light); T(t_leds); T(t_pwrkey);
T(t_supply); T(t_adc); T(t_rtc); T(t_charger); T(t_usbdet); T(t_accel); T(t_subid); T(t_subbl); T(t_subana); T(t_subspk); T(t_rails);
T(t_keys); T(t_knobs); T(t_jacks); T(t_plllock); T(t_gps); T(t_wlan); T(t_bt);
#define ROWS_PROTO
#include "t_dsp_rows.h"
#include "t_rf_rows.h"
#include "t_subdiag_rows.h"
#include "m_bt_rows.h"
#include "m_dvdsp_rows.h"
#include "m_ifdsp_rows.h"
#include "m_wlan_rows.h"
#include "m_gps_rows.h"
#include "m_ntp_rows.h"
#include "m_power_rows.h"
#include "m_audio_rows.h"
#include "m_cw_rows.h"
#undef ROWS_PROTO

const struct test tests[] = {
    /* name        group    what                                   fn        limit flags  evidence */
    { "clock",    "core",  "clock / timer cross-check",            t_clock,    5, 0,     "RE (clock tree), manual; EMU" },
    { "wdt",      "core",  "watchdog interval (no reset)",         t_wdt,      5, 0,     "manual, RE (keys); EMU" },
    { "ram",      "core",  "RAM pattern test",                     t_ram,    120, 0,     "CF sec.3; EMU" },
    { "qspi",     "core",  "QSPI flash id / SR / CRC (read-only)", t_qspi,    60, 0,     "SCH p85, RE, dump HW" },
    { "eeprom",   "i2c",   "EEPROM scan 50..53 (read-only)",       t_eeprom,  10, 0,     "SCH, RE; polled RIIC0 EMU only" },
    { "sd",       "core",  "SD identify + file write/read-back",   t_sd,      60, 0,     "SCH p85, RE; EMU" },
    { "usb",      "core",  "USB0 device state",                    t_usb,     10, 0,     "SCH p87, RE; EMU" },
    { "lcd",      "ui",    "LCD colour bars",                      t_lcd,     10, TF_LCD, "RE (VDC5 sequence); EMU" },
    { "touch",    "ui",    "touch controller raw read",            t_touch,    5, 0,     "SCH, RE; EMU" },
    { "light",    "ui",    "light sensor (AN0)",                   t_light,    5, 0,     "SCH, RE; EMU" },
    { "leds",     "ui",    "three LEDs one by one",                t_leds,    10, 0,     "SCH, RE; EMU" },
    { "pwrkey",   "ui",    "POWER key level",                      t_pwrkey,   5, 0,     "SCH, RE; EMU" },
    { "supply",   "adc",   "supply sense pins + BTVIN",            t_supply,   5, 0,     "SCH, RE; EMU" },
    { "adc",      "adc",   "main ADC AN0..AN7",                    t_adc,      5, 0,     "SCH, RE; EMU" },
    { "rtc",      "i2c",   "RTC read + 1 Hz IRQ0",                 t_rtc,     10, 0,     "SCH, RE; polled RIIC1 EMU only" },
    { "charger",  "i2c",   "charger IDs (read-only)",              t_charger, 10, 0,     "SCH, RE; polled RIIC1 EMU only" },
    { "usbdet",   "i2c",   "USB charger detector presence",        t_usbdet,  10, 0,     "SCH; id value unknown; EMU" },
    { "accel",    "i2c",   "accelerometer KX123 + DRDY/IRQ4",      t_accel,   10, 0,     "SCH; bare-metal on QEMU" },
    { "subid",    "sub",   "sub-CPU identity",                     t_subid,    5, 0,     "RE (both firmwares); EMU" },
    { "subbl",    "sub",   "backlight ramp",                       t_subbl,   10, 0,     "RE; EMU" },
    { "subana",   "sub",   "sub-CPU analog values",                t_subana,   5, 0,     "RE; EMU" },
    { "subspk",   "sub",   "external speaker detect",              t_subspk,   5, 0,     "RE; EMU" },
    { "rails",    "rails", "rail switches + PWRS read-back",       t_rails,   10, 0,     "SCH, RE (idle pin set); EMU" },
    { "keys",     "panel", "key ladders + key bitmap",             t_keys,    10, TF_PWRS, "RE; EMU" },
    { "knobs",    "panel", "encoders + main dial",                 t_knobs,   10, TF_PWRS, "SCH, RE; EMU" },
    { "jacks",    "rf",    "tuner / SEND / KEY / mic inputs",      t_jacks,    5, 0,     "SCH, RE; EMU" },
    { "plllock",  "rf",    "PLL lock line (read only)",            t_plllock,  5, 0,     "SCH, RE; EMU" },
    { "gps",      "radio", "GPS power-up, version, NMEA",          t_gps,     15, 0,     "RE, QEMU model; EMU" },
    { "wlan",     "radio", "WLAN CC3120 power-up + version",       t_wlan,    10, 0,     "RE, QEMU model; EMU" },
    { "bt",       "radio", "Bluetooth power-up + version",         t_bt,      10, 0,     "RE, QEMU model; EMU" },
#include "t_dsp_rows.h"
#include "t_rf_rows.h"
#include "t_subdiag_rows.h"
#include "m_bt_rows.h"
#include "m_dvdsp_rows.h"
#include "m_ifdsp_rows.h"
#include "m_wlan_rows.h"
#include "m_gps_rows.h"
#include "m_ntp_rows.h"
#include "m_power_rows.h"
#include "m_audio_rows.h"
#include "m_cw_rows.h"
};
const int n_tests = sizeof tests / sizeof tests[0];
struct result results[sizeof tests / sizeof tests[0]];

const char *const unknown_list[] = {
    "fan / thermal actuator (no evidence in any source)",
    "fuel gauge IC, BAT_TX P8_12 / BAT_RX P8_13 (never enabled by stock, no part documented)",
    "HIZS P10_4 (polarity and effect on the charger path not understood: left untouched)",
    "PSVS P7_3 function (stock level copied together with PWRS, not traced)",
    "SCEN P1_7 real function",
    "MD_BOOT2 P7_0 strap",
    "USB_INT P5_10 of the charger detector (never read by stock)",
    "reference trim REFV P8_14: set up as stock whenever PWRS rises (m_ref.c, cal +0x118); its effect needs a frequency counter (`ref`)",
    "USB audio codec PCM2901 (host-side function, analogue only; no main-CPU access)",
};
const int n_unknown = sizeof unknown_list / sizeof unknown_list[0];
