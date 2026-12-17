/* open705 - module POWER, core: sensing, charger BQ25703A with ICOM's own limits, charge state machine,
 * battery estimate, events, power-off / charge-while-off / low-battery shutdown, backlight power save.
 * Every number marked "stock" is read out of ICOM's main firmware 705E 1.40 (function / table address given);
 * see M_POWER.md for the derivation, the confidence of each item and the open questions.
 *
 * Rules of this file:
 *  - nothing is written to the charger unless the manager was switched on (`power charge on`, the CHARGE
 *    button of page POWER, or a start after a wake by a supply source that the manager itself armed);
 *  - every charger write passes power_charger_write_allowed() inside i2c_write(): ICOM's register values only;
 *  - HIZS (P10_4), BAT_TX / BAT_RX (P8_12 / P8_13) and PSVS are never driven here;
 *  - the background part of power_poll() reads pins and AN7 only; the sub-CPU and the I2C bus are used while
 *    the manager is on, page POWER is shown, in charge-while-off, or for a `power` command. */
#include "diag.h"
#include "i2c.h"
#include "lcd.h"
#include "subcpu.h"
#include "sub_diag.h"
#include "touch.h"
#include "m_power.h"
#include "m_ntp.h"                      /* m_time_shutdown() */

void adc_open(void); int adc_read(int ch);
void plat_reset(void);
extern int key_ev_short, key_ev_long, diag_led_mode;

struct pw_status pw;
char pw_last_event[48];

/* ---- stock constants -------------------------------------------------------------------------------- */
#define BQ          0x6B
#define VCHG_STOCK  0x20C0u     /* MaxChargeVoltage 8384 mV (FUN_20019e40 / FUN_2001a084) */
#define VSYSMIN     0x1800u     /* MinSystemVoltage 6144 mV */
#define ADC_EN      0x5Fu       /* own: stock 0x0D (IDCHG, ICHG, VBAT) + VBUS, IIN, VSYS - measurement only */
#define AN7_NONE    0x216u      /* FUN_2000b770: below = no pack */
#define AN7_PACK    0x28Bu      /* at or above = pack; also the end of the 64 mA phase (FUN_2000c154: > 0x28a) */
#define AN7_FULL    0x36Fu      /* FUN_2000d5b0: full and below this -> charge again; = 100 % of the level table */
#define AN7_LOW     0x2ABu      /* FUN_2000c9b4 / FUN_2000d448: low battery */
#define AN7_LOW_END 0x30Au      /* FUN_2000d448: low-battery flag released above */
#define VBAT_FULL   8320u       /* FUN_2000c1d8: charger ADC VBAT > 0x207f mV ... */
#define ICHG_FULL   64u         /* ... and charge current < 0x41 mA = full */
#define WAKE_ALL    0x2418u     /* DSSSR: P3_9 /VBUS 2000, P8_7 POWER 0400, P5_9 BTDET 0010, P7_8 DCIN 0008 (FUN_20078278) */
#define WAKE_KEY    0x0400u
static void sense_sub(void);
/* module RADIO's Vd meter: the sub-CPU's analog values (VIN ...) once, also while the manager / page is not active (read only) */
void power_sense_now(void) { if (ui_sub_ok) sense_sub(); }
#define BL_FULL     pw_bl_full                 /* module RADIO's backlight setting (menu): what the power save comes back to */
int pw_bl_full = 60;
#define BL_DIM      10

/* table 0x202d7cf2, 6 sources x 0x32 bytes: [+2] input current, [+4] current of the first phase, [+6] its time
 * limit, then three blocks of 0xe bytes {current, 4 time limits by start voltage, low-power bit, ADC period} */
struct pw_prof { uint16_t ichg, tmo[4]; uint8_t lwpwr; };
struct pw_tab { uint16_t iin, ipre, tpre; struct pw_prof p[3]; };       /* p[]: PW_PROF_OPERATE, _OFF, _MID */
static const struct pw_tab stock[6] = {
    {  500, 64,  0, { {  64, {    0,    0,    0,    0 }, 0 }, { 192, {    0,    0,    0,   0 }, 1 }, { 128, {    0,    0,    0,   0 }, 1 } } },
    {  500, 64, 10, { {  64, { 7200, 5400, 3600, 1800 }, 0 }, { 192, { 2520, 1890, 1260, 630 }, 0 }, { 128, { 3720, 2760, 1800, 900 }, 0 } } },
    { 1000, 64, 10, { {  64, { 7200, 5400, 3600, 1800 }, 0 }, { 448, { 1200,  900,  600, 300 }, 0 }, { 384, { 1380, 1020,  660, 360 }, 0 } } },
    { 1500, 64, 10, { { 192, { 2520, 1890, 1260,  630 }, 0 }, { 704, {  840,  630,  420, 210 }, 0 }, { 640, {  900,  660,  450, 240 }, 0 } } },
    { 2000, 64, 10, { { 192, { 2520, 1890, 1260,  630 }, 0 }, { 960, {  660,  480,  330, 180 }, 0 }, { 896, {  720,  540,  360, 180 }, 0 } } },
    { 2800, 64, 10, { { 192, { 2520, 1890, 1260,  630 }, 0 }, { 960, {  660,  480,  330, 180 }, 0 }, { 960, {  660,  480,  330, 180 }, 0 } } },
};
static const uint8_t usb_class_tab[16] = { 0, 1, 3, 3, 1, 2, 4, 1, 0, 0, 0, 0, 4, 0, 0, 0 };    /* 0x202da1d8, index = STATUS_1 & 15 */
static const uint16_t level_tab[2][11] = {                                                      /* 0x202d7e20, 0x202d7e38 */
    { 0, 0, 785, 799, 809, 815, 822, 834, 848, 862, 879 },
    { 0, 0, 736, 749, 762, 782, 800, 818, 835, 855, 879 },
};

const char *pw_src_name(int s) { static const char *const n[] = { "none", "USB1", "USB2", "USB3", "USB4", "DC" }; return n[s < 6 ? s : 0]; }
const char *pw_chg_name(int c) { static const char *const n[] = { "IDLE", "WAIT", "PRE", "FAST", "FULL", "TIMEOUT" }; return n[c < 6 ? c : 0]; }
void pw_hold_text(char *b, int cap)
{
    static const char *const n[] = { "nosrc", "nobat", "hot", "cold", "notemp", "vin", "sense", "chip", "chgok", "usbin" };
    int k = 0;
    b[0] = 0;
    for (int i = 0; i < 10; i++) if (pw.hold >> i & 1) k += snprintf_(b + k, cap - k, "%s%s", k ? "," : "", n[i]);
    if (!k) snprintf_(b, cap, "-");
}

/* ---- events ----------------------------------------------------------------------------------------- */
#define NEV 24
static struct { uint32_t ms; char t[64]; } ev[NEV];
static int ev_w, ev_n;
void power_event(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt); vsnprintf_(ev[ev_w].t, sizeof ev[ev_w].t, fmt, ap); va_end(ap);
    ev[ev_w].ms = ms_now();
    snprintf_(pw_last_event, sizeof pw_last_event, "%s", ev[ev_w].t);
    log_printf("power: %s", ev[ev_w].t);
    ev_w = (ev_w + 1) % NEV; if (ev_n < NEV) ev_n++;
}
static void events_print(void)
{
    for (int i = 0; i < ev_n; i++) { int k = (ev_w - ev_n + i + NEV) % NEV; dprintf("power: [%u ms] %s", ev[k].ms, ev[k].t); }
    if (!ev_n) dprintf("power: no events");
}

/* ---- sensing ---------------------------------------------------------------------------------------- */
static uint8_t temp_fault, vin_ok, sub_fail, usb_st, usb_try, src_prev = 0xFF, bat_prev = 0xFF;
static uint32_t usb_t;

static void sense_pins(void)
{
    /* input buffers: DCIN P7_8, BTDET P5_9, /VBUS P3_9, CHG_OK P9_0, PROCHOT P9_1 (as test `supply`) and USB_INT P5_10 */
    REG16(GPIO_PIBC(7)) = REG16(GPIO_PIBC(7)) | 0x0100u; REG16(GPIO_PIBC(5)) = REG16(GPIO_PIBC(5)) | 0x0600u;
    REG16(GPIO_PIBC(3)) = REG16(GPIO_PIBC(3)) | 0x0200u; REG16(GPIO_PIBC(9)) = REG16(GPIO_PIBC(9)) | 0x0003u;
    pw.dc = !(REG16(GPIO_PPR(7)) & 0x0100u); pw.btdet = !(REG16(GPIO_PPR(5)) & 0x0200u); pw.vbus = !(REG16(GPIO_PPR(3)) & 0x0200u);
    pw.chg_ok = REG16(GPIO_PPR(9)) & 1; pw.prochot = (REG16(GPIO_PPR(9)) >> 1) & 1; pw.usb_int = (REG16(GPIO_PPR(5)) >> 10) & 1;
}

static void sense_battery(void)
{
    const uint16_t *t = level_tab[pw.pack_sel ? 1 : 0];
    int v; unsigned raw, lvl = 0, pct = 0;
    adc_open();
    v = adc_read(7);
    if (v < 0) return;
    raw = pw.an7 = (uint16_t)v;
    pw.bat_mv = (uint16_t)(raw * 8986u / 1000u);                /* FUN_2000df34: 8.986 mV per count */
    /* FUN_2000b770 (+ FUN_2000c8f0: the sub-CPU's sense value >= 0x4d forces "pack") */
    pw.bat_type = raw < AN7_NONE ? PW_BAT_NONE : raw < AN7_PACK ? PW_BAT_LOW : PW_BAT_PACK;
    if (pw.sub_ok && (pw.bts >> 2) >= 0x4Du) pw.bat_type = PW_BAT_PACK;
    if (pw.bat_type == PW_BAT_PACK) {
        for (lvl = 10; lvl > 1 && t[lvl] > raw; lvl--) { }      /* FUN_2000ccb0: level 1..10 */
        if (raw >= t[10]) pct = 100;
        else if (lvl >= 2) pct = lvl * 10u + 10u * (raw - t[lvl]) / (unsigned)(t[lvl + 1] - t[lvl]);
        else if (raw > AN7_LOW) pct = (raw - AN7_LOW) * 20u / (t[2] - AN7_LOW);
    }
    pw.bat_level = (uint8_t)lvl; pw.bat_pct = (uint8_t)pct;
    if (pw.bat_type != bat_prev) {
        static const char *const n[] = { "none", "low", "pack" };
        if (bat_prev != 0xFF) power_event("battery: %s (AN7 %u = %u mV)", n[pw.bat_type], raw, pw.bat_mv);
        bat_prev = pw.bat_type;
    }
}

/* sub-CPU (mode 2): one analog report = ALC VDL THML BTSENC VIN TEMP (10 bit). ICOM's firmware and the open one answer the
 * same request (FC 0C 3F) with the same report, and both feed the TEMP divider only while command byte 02 bit 2 is set
 * (TEMP_PWS, PB2) - a byte that the transmit module's last frame, FB A3 (standby) and a sub-CPU reset all clear.
 * Divider (service manual p86, crop x420..680 y560..700 pt): H3R3V - R948 NTC - node - R949 100k - Q921 (gate TEMP_PWS,
 * R947 100k pull-down) - GND; node - R951 1k - TEMP (PA5). Not fed = Q921 open = the node at H3R3V: TEMP reads FULL
 * SCALE (1023), never 0 (radio 2026-12-08 with the open firmware: temp_raw=1023 after `run all` - the byte had been
 * cleared and the old "0 = not fed" test never fed it again). The NTC is on the supply side: the value RISES with the
 * temperature (about 705 at room temperature on the radio, ICOM's firmware). So: FC 02 04 at the first read, and again
 * whenever a report shows full scale (then that report is not used: temperature "unfed", no charge). Open firmware:
 * always; ICOM's firmware: only for the charge manager (its TEMP limits). Not sent while the transmit module is active
 * (the byte is its own then). */
#define TEMP_UNFED(v) ((v) >= 1020u)
extern int mtx_state;
static uint8_t temp_pws, id_try;        /* open firmware: 1 = FC 02 04 sent; identity requests without an answer */
static int ana_once(uint8_t *rep)                              /* one request, one report: 1 = taken */
{
    uint32_t t0; int n, got = 0;
    for (int i = 0; i < 6; i++) if (sub_rx(rep, 3000, 0, 0, 0) == 0) break;
    if (sub_request_analog() == SUB_OK) {
        t0 = ms_now();
        while (ms_now() - t0 < 300 && !got) {
            n = sub_rx(rep, 2000, 0, 0, 0);
            if (n > 0 && sub_last_offset <= SUB_R_ANALOG && sub_last_offset + n > SUB_R_ANALOG + 11) got = 1;
            else if (n < 0 && n != SUB_E_NOFRAME) break;
            bg_poll();
        }
    }
    return got;
}
static void temp_feed(void)                                     /* TEMP_PWS on, 50 ms: the sub-CPU's loop + the divider's RC (C921/C922 behind
                                                                 * R951, the NTC || 100k: several ms - p86) to within 1 count */
{
    static const uint8_t f_pws[4] = { 0xFC, 0x02, 0x04, 0xFE };
    uint32_t t0 = ms_now();
    if (sub_tx(f_pws, 4) != SUB_OK) return;
    temp_pws = 1;
    while (ms_now() - t0 < 50) bg_poll();
}
static void sense_sub(void)
{
    static uint8_t rep[SUB_REPLY];
    int got, open;
    if (!ui_sub_ok || sub_link_dead()) { pw.sub_ok = 0; temp_pws = 0; return; }
    if (sub_fw_open < 0 && !mtx_state && id_try < 3) {          /* which firmware: not asked in this session yet */
        char id[13];
        id_try++;
        if (sub_read_ident(rep, id, 300) == 1) id_try = 0;
    }
    open = sub_fw_open == 1;
    if (!temp_pws && !mtx_state && (open || pw.mgr_on)) temp_feed();
    got = ana_once(rep);
    if (got && TEMP_UNFED(sub_val(rep, 0x31)) && !mtx_state && (open || pw.mgr_on)) {   /* the byte was cleared: feed, ask again */
        temp_feed();
        got = ana_once(rep);
    }
    if (!got) { if (sub_fail < 3 && ++sub_fail >= 3) { pw.sub_ok = 0; power_event("sub-CPU analog values: no answer"); } return; }
    sub_fail = 0; pw.sub_ok = 1;
    pw.vdl = (uint16_t)sub_val(rep, 0x29); pw.thml = (uint16_t)sub_val(rep, 0x2B); pw.bts = (uint16_t)sub_val(rep, 0x2D);
    pw.vin = (uint16_t)sub_val(rep, 0x2F); pw.temp = (uint16_t)sub_val(rep, 0x31);
    pw.vin_mv = (uint16_t)(pw.vin * 18876u / 1000u);            /* 330k / 68k divider, 3.3 V, 10 bit (stock FUN_2000dee4: 75.7 mV per count / 4) */
    {   /* FUN_2000bbcc: stop below 0x58 or above 0xe7 (8-bit value), back inside 0x69..0xde */
        unsigned t8 = pw.temp >> 2, u = pw.vin >> 2;
        if (TEMP_UNFED(pw.temp)) {                              /* no value: never judged as a temperature */
            temp_pws = 0;
            if (temp_fault != 3) { temp_fault = 3; power_event("temperature: divider not fed (raw %u)", pw.temp); }
        }
        else if (temp_fault) { if (t8 >= 0x69u && t8 <= 0xDEu) { temp_fault = 0; power_event("temperature back in range (raw %u)", pw.temp); } }
        else if (t8 < 0x58u) { temp_fault = 1; power_event("temperature limit: cold (raw %u)", pw.temp); }
        else if (t8 > 0xE7u) { temp_fault = 2; power_event("temperature limit: hot (raw %u)", pw.temp); }
        if (temp_fault == 3 && !TEMP_UNFED(pw.temp)) temp_fault = (t8 < 0x58u) ? 1 : (t8 > 0xE7u) ? 2 : 0;
        /* FUN_2000c6cc: DC valid inside 0x84..0xd2 (9.97 .. 15.86 V), lost below 0x7a or above 0xd2 */
        if (!vin_ok) { if (u >= 0x84u && u <= 0xD2u) vin_ok = 1; }
        else if (u < 0x7Au || u > 0xD2u) vin_ok = 0;
    }
}

/* USB charger detector MAX14656, read only, timing and decision of FUN_2001a344 */
static int max_rd(uint8_t reg, uint8_t *v) { int r; i2c_open(1); r = i2c_read(1, 0x35, reg, 1, v, 1); i2c_close(1); return r; }
static void sense_usb(void)
{
    uint8_t v = 0xFF; uint32_t t = ms_now();
    if (!pw.vbus) { if (usb_st) { usb_st = 0; pw.usb_class = 0; pw.usb_done = 0; } return; }
    switch (usb_st) {
    case 0: usb_st = 1; usb_t = t; usb_try = 0; pw.usb_done = 0; pw.usb_class = 0; break;
    case 1: if (t - usb_t > 1500) { max_rd(0x01, &v); usb_st = 2; usb_t = t; } break;             /* first read of INT_1 */
    case 2:
        if (t - usb_t <= 1000) break;
        if (max_rd(0x01, &v) == I2C_OK && (v & 0x61u) == 0) {
            v = 0;
            if (max_rd(0x03, &v) == I2C_OK) pw.usb_class = usb_class_tab[v & 15u];
            usb_st = 3; pw.usb_done = 1;
            power_event("USB source: STATUS_1 %02x -> class %u (%s)", v, pw.usb_class, pw.usb_class ? pw_src_name(pw.usb_class) : "not usable");
        } else if (++usb_try > 2) { usb_st = 3; pw.usb_done = 1; pw.usb_class = 0; power_event("USB source: detector not ready (INT_1 %02x): class 0", v); }
        else usb_t = t;
        break;
    default: break;
    }
}

/* ---- charger ---------------------------------------------------------------------------------------- */
static const uint8_t chg_reg[] = { 0x00, 0x02, 0x04, 0x0A, 0x0C, 0x0E, 0x30, 0x32, 0x34, 0x36, 0x38, 0x3A };   /* order of FUN_20019da0 */
#define NREG ((int)sizeof chg_reg)
static uint16_t shadow[NREG];
static uint8_t shadow_ok, gate_open, chip_fault, chip_errs, lost_n, adc_fresh;
static uint8_t low_reg[16];
static uint32_t t_adc, t_verify, min_ms, t_step;
static uint16_t tick_extra;

/* the gate of i2c_write(): manager on and one of ICOM's values, else the write is refused */
int power_charger_write_allowed(uint8_t reg, const uint8_t *buf, int n)
{
    unsigned v;
    if (!gate_open || n != 2) return 0;
    v = buf[0] | (unsigned)buf[1] << 8;
    switch (reg) {
    case 0x00: return (buf[0] == 0x0E || buf[0] == 0x0F) && (buf[1] == 0x06 || buf[1] == 0x86);
    case 0x02: return v <= 960u && !(v & 0x3Fu);                /* highest current of table 0x202d7cf2 */
    case 0x04: return v == VCHG_STOCK;
    case 0x0A: return v == 0;
    case 0x0C: return v == VSYSMIN;
    case 0x0E: return buf[0] == 0 && buf[1] * 50u <= 2800u;     /* highest input current of the table (DC) */
    case 0x30: return v == 0x0210u;
    case 0x32: return v == 0x02B7u;
    case 0x34: return v == 0;                                   /* EN_HIZ never */
    case 0x36: return v == 0x4A54u;
    case 0x38: return v == 0x190Cu;
    case 0x3A: return buf[0] == ADC_EN && (buf[1] == 0x20 || buf[1] == 0x60);
    default:   return 0;
    }
}

static int chg_wr(uint8_t reg, uint16_t v)
{
    uint8_t b[2] = { (uint8_t)v, (uint8_t)(v >> 8) };
    int r = i2c_write(1, BQ, reg, b, 2);
    if (r) { if (chip_errs < 255) chip_errs++; log_printf("power: charger write %02x = %04x: %s", reg, v, i2c_err(r)); }
    else chip_errs = 0;
    return r;
}

/* ids, status, ADC bytes and the setting registers 00h..0Fh; bus opened by the caller */
/* 0.8L, module RADIO's supply readout: only what the hardware measures (docs/STATUS.md 2026-12-09, SM p94 / p93 / p86):
 * IIN = the BQ25703A input current (10 mOhm shunt R10 || R11, 50 mA steps), valid only while the gated charge manager starts the
 * charger's ADC (no write of its own here) and a DC / USB source is there; IDCHG on the battery alone (256 mA steps, coarse);
 * Vd = VDL, the PA supply HV: R901 330k / R903 68k -> VDP (SM p93) -> the sub-CPU's PB0 (SM p86), the same divider and ADC as VIN
 * (R946 330k / R952 68k, 18.876 mV a count) */
int power_iin_ma(void) { return pw.mgr_on && adc_fresh && pw.chip_ok && (pw.dc || pw.vbus) ? (int)pw.iin_ma : -1; }
int power_ibat_ma(void) { return pw.mgr_on && adc_fresh && pw.chip_ok && !pw.dc && !pw.vbus ? (int)pw.idchg_ma : -1; }
int power_vd_mv(void) { return pw.sub_ok && pw.vdl ? (int)((uint32_t)pw.vdl * 18876u / 1000u) : -1; }
static void chip_read(void)
{
    uint8_t st[2], adc[8];
    int r = i2c_read(1, BQ, 0x2E, 1, pw.id, 2);
    if (!r) r = i2c_read(1, BQ, 0x20, 1, st, 2);
    if (!r) r = i2c_read(1, BQ, 0x26, 1, adc, 8);
    if (!r) r = i2c_read(1, BQ, 0x00, 1, low_reg, 16);
    pw.chip_ok = !r && pw.id[0] == 0x40 && pw.id[1] == 0x78;
    if (!pw.chip_ok) return;
    pw.chg_status = (uint16_t)(st[0] | st[1] << 8);
    pw.vbus_mv = adc[1] ? (uint16_t)(3200u + 64u * adc[1]) : 0; pw.idchg_ma = (uint16_t)((adc[2] & 0x7Fu) * 256u);
    pw.ichg_ma = (uint16_t)((adc[3] & 0x7Fu) * 64u); pw.iin_ma = (uint16_t)(adc[5] * 50u);
    pw.vbat_mv = adc[6] ? (uint16_t)(2880u + 64u * adc[6]) : 0; pw.vsys_mv = adc[7] ? (uint16_t)(2880u + 64u * adc[7]) : 0;
    pw.ichg_set = (uint16_t)((low_reg[2] | low_reg[3] << 8) & 0x1FC0u); pw.vchg_set = (uint16_t)((low_reg[4] | low_reg[5] << 8) & 0x7FF0u);
    pw.iin_set = (uint16_t)((low_reg[15] & 0x7Fu) * 50u);
}

static int charging(void) { return pw.chg == PW_CHG_PRE || pw.chg == PW_CHG_FAST; }

/* the register image for the present state (FUN_20019e40 + FUN_2001a084), written where it differs */
static void chg_program(int force)
{
    const struct pw_tab *t = &stock[pw.src];
    const struct pw_prof *p = &t->p[pw.profile];
    uint16_t want[NREG];
    unsigned ichg = pw.chg == PW_CHG_FAST ? p->ichg : pw.chg == PW_CHG_PRE ? t->ipre : 192u;     /* 192 = the value of FUN_20019e40 */
    want[0] = (uint16_t)(0x060Eu | (charging() ? 0u : 1u) | (p->lwpwr ? 0x8000u : 0u));          /* CHRG_INHIBIT, EN_LWPWR; PWM_FREQ as initialised */
    want[1] = (uint16_t)ichg; want[2] = VCHG_STOCK; want[3] = 0; want[4] = VSYSMIN; want[5] = (uint16_t)((t->iin / 50u) << 8);
    want[6] = 0x0210; want[7] = 0x02B7; want[8] = 0; want[9] = 0x4A54; want[10] = 0x190C; want[11] = (uint16_t)(0x2000u | ADC_EN);
    for (int i = 0; i < NREG; i++) {
        if (!force && shadow_ok && shadow[i] == want[i]) continue;
        if (chg_wr(chg_reg[i], want[i]) == I2C_OK) shadow[i] = want[i];
        else { shadow_ok = 0; return; }
    }
    shadow_ok = 1;
}

static void chg_state(int s, const char *why)
{
    if (pw.chg == s) return;
    power_event("charge %s -> %s (%s)", pw_chg_name(pw.chg), pw_chg_name(s), why);
    pw.chg = (uint8_t)s;
    if (s == PW_CHG_PRE || s == PW_CHG_FAST) { pw.chg_min = 0; min_ms = 0; tick_extra = 0; }
}

static void holds(void)
{
    unsigned h = 0;
    if (!pw.src) h |= PW_H_NOSRC;
    if (pw.bat_type != PW_BAT_PACK) h |= PW_H_NOBAT;
    if (!pw.sub_ok) h |= PW_H_NOTEMP;
    else {
        unsigned est = pw.bts * 9615u / 10000u;                 /* FUN_2000bf5c: AN7 against the sub-CPU's BTSENC */
        if (temp_fault == 1) h |= PW_H_COLD;                   /* NTC on the supply side (p86): low value = cold */
        if (temp_fault == 2) h |= PW_H_HOT;
        if (temp_fault == 3) h |= PW_H_NOTEMP;
        if (pw.src == PW_SRC_DC && !vin_ok) h |= PW_H_VIN;
        if (est < pw.an7 ? pw.an7 - est >= 0x69u : est - pw.an7 >= 0x1BDu) h |= PW_H_SENSE;
    }
    if (!pw.chip_ok || chip_fault) h |= PW_H_CHIP;
    if (pw.src && !pw.chg_ok) h |= PW_H_CHGOK;
    if (!pw.usbin && pw.src >= PW_SRC_USB1 && pw.src <= PW_SRC_USB4 && con_connected()) h |= PW_H_USBIN;
    pw.hold = (uint16_t)h;
}

static void source_update(void)
{
    pw.src = pw.dc ? PW_SRC_DC : (pw.vbus && pw.usb_done) ? pw.usb_class : PW_SRC_NONE;
    if (pw.src != src_prev) {
        if (src_prev != 0xFF) power_event("source: %s -> %s", pw_src_name(src_prev), pw_src_name(pw.src));
        src_prev = pw.src;
        if (pw.mgr_on && pw.chg != PW_CHG_IDLE) chg_state(PW_CHG_IDLE, "source changed");
    }
}

/* one step of the manager: decide, program, measure. Bus opened here. */
static void chg_step(void)
{
    const struct pw_tab *t;
    uint32_t now = ms_now();
    char hb[48];
    i2c_open(1);
    chip_read();
    holds();
    if (!pw.chip_ok) { i2c_close(1); if (charging()) chg_state(PW_CHG_WAIT, "charger does not answer with id 40/78"); return; }
    t = &stock[pw.src];
    if (charging()) {                                           /* stock counts periods of 600 ticks */
        min_ms += now - t_step;
        pw.chg_min = (uint16_t)(min_ms / 60000u + tick_extra);
    }
    t_step = now;
    if (pw.hold) {
        pw_hold_text(hb, sizeof hb);
        if (charging()) chg_state(PW_CHG_WAIT, hb);
        else if (pw.chg != PW_CHG_IDLE && (pw.hold & (PW_H_NOSRC | PW_H_NOBAT))) chg_state(PW_CHG_IDLE, hb);
    } else switch (pw.chg) {
    case PW_CHG_IDLE: case PW_CHG_WAIT: {
        int band = pw.an7 < 0x338u ? 0 : pw.an7 < 0x35Au ? 1 : pw.an7 < 0x37Bu ? 2 : 3;          /* FUN_2000be34 */
        pw.limit_min = t->p[pw.profile].tmo[band];
        chg_state(PW_CHG_PRE, "conditions met"); adc_fresh = 0;
        break; }
    case PW_CHG_PRE:
        if (pw.an7 >= AN7_PACK) chg_state(PW_CHG_FAST, "pack above 5.85 V");
        else if (pw.chg_min >= t->tpre) chg_state(PW_CHG_TIMEOUT, "first phase took longer than ICOM's limit");
        break;
    case PW_CHG_FAST:
        if (pw.chg_min >= 1 && adc_fresh && pw.vbat_mv >= VBAT_FULL && pw.ichg_ma <= ICHG_FULL) chg_state(PW_CHG_FULL, "8.32 V reached, current below 65 mA");
        else if (pw.limit_min && pw.chg_min >= pw.limit_min) chg_state(PW_CHG_TIMEOUT, "ICOM's time limit");
        break;
    case PW_CHG_FULL:
        if (pw.an7 < AN7_FULL) chg_state(PW_CHG_IDLE, "pack below count 879");
        break;
    default: break;
    }
    if (pw.chg == PW_CHG_PRE && !pw.hold && pw.an7 >= AN7_PACK) chg_state(PW_CHG_FAST, "pack above 5.85 V");
    if (chip_errs >= 3 && !chip_fault) { chip_fault = 1; power_event("charger: three writes in a row failed - manager stops"); }
    /* FUN_2001a1c0: read-back of 0Ah / 0Eh; a charger that lost them gets the whole set again */
    if (shadow_ok && now - t_verify >= 5000) {
        t_verify = now;
        if ((low_reg[10] | low_reg[11] << 8) != shadow[3] || (low_reg[14] | low_reg[15] << 8) != shadow[5]) {
            power_event("charger lost its settings: programmed again (%u)", ++lost_n);
            shadow_ok = 0;
            if (lost_n >= 5) { chip_fault = 1; power_event("charger keeps losing its settings - manager stops"); }
        }
    }
    if (!chip_fault) {
        chg_program(!shadow_ok);
        if (now - t_adc >= (pw.profile == PW_PROF_OPERATE ? 500u : 5000u) || !adc_fresh) {       /* table +0x14: 500 / 5000 */
            if (t_adc) adc_fresh = 1;                           /* the conversion started last time is what chip_read() saw */
            t_adc = now ? now : 1;
            chg_wr(0x3A, (uint16_t)(0x6000u | ADC_EN));         /* ADC_START, one shot */
        }
    }
    i2c_close(1);
}

static void leds(void)
{
    static uint8_t driven;
    int on;
    if (!pw.mgr_on) { if (driven) { REG16(GPIO_PM(10)) = REG16(GPIO_PM(10)) | 0x0020u; driven = 0; } return; }
    on = charging() || (chip_fault && ((ms_now() / 500u) & 1u));       /* FUN_200613c0: on while charging, 1 Hz on a charger fault */
    REG16(GPIO_P(10)) = on ? (REG16(GPIO_P(10)) | 0x0020u) : (REG16(GPIO_P(10)) & (uint16_t)~0x0020u);
    REG16(GPIO_PM(10)) = REG16(GPIO_PM(10)) & (uint16_t)~0x0020u;
    driven = 1;
}

static void manager(int on, const char *who)
{
    if (on == pw.mgr_on) return;
    if (on) {
        pw.mgr_on = 1; gate_open = 1; shadow_ok = 0; chip_fault = 0; chip_errs = 0; lost_n = 0; adc_fresh = 0; t_adc = 0;
        pw.chg = PW_CHG_IDLE; t_step = t_verify = ms_now();
        power_event("manager on (%s): ICOM's limits, profile %s", who, pw.profile == PW_PROF_OFF ? "off" : pw.profile == PW_PROF_MID ? "mid" : "operate");
    } else {
        if (charging()) chg_state(PW_CHG_IDLE, "manager off");
        pw.chg = PW_CHG_IDLE;
        i2c_open(1); chip_read();
        if (pw.chip_ok) chg_program(0);                         /* charge inhibited; the rest stays as programmed */
        i2c_close(1);
        pw.mgr_on = 0; gate_open = 0;
        power_event("manager off (%s): charge inhibited, charger left alone from now on", who);
        leds();
    }
}

void power_refresh(int full)
{
    sense_pins();
    if (full) sense_sub();
    sense_battery();
    source_update();
    if (full && !pw.mgr_on) { i2c_open(1); chip_read(); i2c_close(1); holds(); }
    else if (full) chg_step();
}

/* ---- power-off -------------------------------------------------------------------------------------- */
static uint32_t off_t, bl_t, bl_time = 10000, low_t, low_delay = 30000, act_t, save_ms = 60000;
static uint8_t bl_on = 1, dimmed, swallow;

static void backlight(int lvl) { if (ui_sub_ok && !sub_link_dead()) sub_backlight(lvl); }       /* both sub firmwares: FC 00 */
static void flush_console(int n) { for (int i = 0; i < n; i++) { diag_poll(); delay_us(1000); } }

static void deep_standby(const char *why)
{
    uint16_t wake = pw.mgr_on ? WAKE_ALL : WAKE_KEY, d;
    m_time_shutdown();                  /* chrony-style client: RTC from the disciplined clock, drift file (no-op otherwise) */
    power_event("off: %s", why);
    dprintf("power: off (%s) - deep standby; wake: POWER key%s", why, pw.mgr_on ? ", DC, USB, battery pack" : "");
    flush_console(300);
    inputs_suspend();
    safe_state();                                               /* transmitter, PWRS, watchdog, GPS / WLAN / BT */
    if (pw.mgr_on) {                                            /* no source: inhibit + low power, the stock no-source value 860F */
        sense_pins(); sense_usb(); source_update();
        if (charging()) chg_state(PW_CHG_IDLE, "power off");
        pw.chg = PW_CHG_IDLE; pw.profile = PW_PROF_OFF;
        i2c_open(1); chip_read(); if (pw.chip_ok && !chip_fault) chg_program(0); i2c_close(1);
    }
    gate_open = 0;
    pw.state = PW_ST_OFF;
    ui_hold = 1;
    if (ui_sub_ok && !sub_link_dead()) { sub_backlight(0); sub_standby(); }
    sub_close();
    if (ui_lcd_ok) { touch_close(); lcd_stop(); }
    lcd_power(0); ui_lcd_ok = 0;
    sd_drop();
    diag_led_mode = 3; led_set(0);
    flush_console(50);
    /* deep standby keeps every pin as it is (IOKEEP): every output of this firmware becomes an input = the state
     * after reset, the board's pull-downs hold UPWS / SDPWS / LCD_PWS / PWRS ... off */
    for (unsigned n = 1; n <= 11; n++) REG16(GPIO_PM(n)) = REG16(GPIO_PM(n)) | (uint16_t)~REG16(GPIO_PMC(n));     /* port-mode pins only; alternate functions (boot flash, bus) stay */
    /* FUN_20078278: DSCTR, cancel sources, falling edges, flags cleared, STBCR1 = STBY | DEEP, WFI */
    REG8(0xFCFF1802u) = REG8(0xFCFF1802u) & 0x3Fu;
    REG16(0xFCFF1804u) = wake;
    REG16(0xFCFF1806u) = REG16(0xFCFF1806u) & (uint16_t)~WAKE_ALL;
    d = REG16(DSFR); REG16(DSFR) = d & 0x8000u;
    REG8(0xFCFE0020u) = REG8(0xFCFE0020u) | 0x80u;
    REG8(0xFCFE0020u) = REG8(0xFCFE0020u) | 0x40u;
    (void)REG8(0xFCFE0020u);
    for (;;) __asm__ volatile("wfi");
}

static void charge_off_enter(const char *why)
{
    inputs_suspend();
    safe_state();
    pw.state = PW_ST_CHARGE_OFF; pw.profile = PW_PROF_OFF;
    off_t = bl_t = ms_now(); bl_on = 1; dimmed = 0;
    diag_led_mode = 3; led_set(0);
    power_page_show();
    power_event("charge while off (%s): display dark after %u s, POWER 2 s = on", why, bl_time / 1000u);
}

void power_off(const char *why, int deep)
{
    if (!deep && pw.mgr_on) {
        power_refresh(1);
        if (pw.src && pw.bat_type == PW_BAT_PACK && pw.chg != PW_CHG_FULL && pw.chg != PW_CHG_TIMEOUT) {
            if (pw.state != PW_ST_CHARGE_OFF) charge_off_enter(why);
            dprintf("power: radio off, charging goes on (source %s) - POWER 2 s or `power on` = on", pw_src_name(pw.src));
            return;
        }
    }
    deep_standby(why);
}

static void power_on_again(void)
{
    power_event("on: restart through the bootloader");
    dprintf("power: on - restart (watchdog reset -> bootloader)");
    flush_console(300);
    safe_state();
    plat_reset();
}

static void charge_off_poll(uint32_t now)
{
    static uint32_t gone_t;
    if (key_ev_long) { key_ev_long = 0; power_on_again(); }
    if (key_ev_short) { key_ev_short = 0; bl_on = 1; bl_t = now; backlight(BL_FULL); }
    if (bl_on && now - bl_t >= bl_time) { bl_on = 0; backlight(0); }
    if (now - off_t < 4000) { gone_t = 0; return; }             /* first readings (USB detection takes 2.7 s) */
    if ((!pw.src && !(pw.vbus && !pw.usb_done)) || pw.bat_type != PW_BAT_PACK || pw.chg == PW_CHG_FULL || pw.chg == PW_CHG_TIMEOUT) {
        if (!gone_t) gone_t = now ? now : 1;
        else if (now - gone_t >= 2000)
            deep_standby(!pw.src ? "charge while off: source gone" : pw.chg == PW_CHG_FULL ? "charge while off: pack full" : "charge while off: ended");
    } else gone_t = 0;
}

/* ---- start ------------------------------------------------------------------------------------------ */
static uint8_t boot_charge;
static const char *wake_name(void)
{
    return (pw.wake & 0x0400u) ? "POWER" : (pw.wake & 0x0008u) ? "DC" : (pw.wake & 0x2000u) ? "USB" : (pw.wake & 0x0010u) ? "pack" : "cold";
}
int power_boot_charge_only(void) { return boot_charge; }

void power_init(void)
{
    uint16_t d = REG16(DSFR);
    pw.usbin = 1; pw.lowbat_on = 1;
    pw.wake = d & WAKE_ALL;
    if (d & 0x7FFFu) REG16(DSFR) = d & 0x8000u;                 /* flags: cleared by writing 0 after reading 1 */
    (void)ui_power_page();
    power_event("start: %s (DSFR %04x)", pw.wake ? "wake from deep standby" : "reset / power-on", d);
    act_t = ms_now();
    sense_pins(); sense_battery();
    /* woken by a supply source, not by the key: only a power-off with the manager on arms those sources, so
     * this is "charge while off" as in stock (FUN_2007bb10 path 3) - no automatic test run */
    if (pw.wake && !(pw.wake & WAKE_KEY)) {
        boot_charge = 1;
        manager(1, "wake by a supply source");
        charge_off_enter(wake_name());
    }
}

/* ---- main loop -------------------------------------------------------------------------------------- */
int pw_page_shown(void);
static uint8_t auto_done;               /* the automatic manager start happened, or the console decided */
void power_poll(void)
{
    static uint32_t t_pins, t_bat, t_sub, t_mgr;
    uint32_t now = ms_now();
    static uint8_t busy, dead;
    int active = pw.mgr_on || pw_page_shown() || pw.state == PW_ST_CHARGE_OFF;

    /* a CPU fault in here ends in the main loop's fault handler and comes back without `busy` cleared: stop, do not fault again every pass */
    if (dead) return;
    if (busy) { dead = 1; busy = 0; power_event("CPU fault inside power_poll: background sensing and the manager stopped"); if (pw.mgr_on) manager(0, "fault"); return; }
    busy = 1;

    /* [own] automatic start (user's request 2026-12-07; on the radio ICOM leaves the charger inhibited - ChargeOption0 860F -
     * and without the manager the pack is not charged): once per session, when a source and a pack are present and the
     * manager was not touched from the console. Runs from the main loop only, so not during the start-up tests.
     * Not in a quick boot (BF_QUICK: test harness). `power charge off` keeps it off. */
    if (!auto_done && !pw.mgr_on && pw.state != PW_ST_CHARGE_OFF && !(boot_flags & BF_QUICK) && now > 3000u
        && (pw.dc || pw.vbus) && pw.bat_type == PW_BAT_PACK) { auto_done = 1; manager(1, "automatic: source and pack present"); }
    if (pw.state == PW_ST_CHARGE_OFF) charge_off_poll(now);
    else {
        if (key_ev_long && ui_page == ui_power_page()) { key_ev_long = 0; busy = 0; power_off("POWER key held on page POWER", 0); return; }
        if (pw.save_on) {                                       /* backlight power save */
            int key = pwrk_pressed();
            if (key || (ui_lcd_ok && touch_pen())) {
                act_t = now;
                if (dimmed) { dimmed = 0; backlight(BL_FULL); if (key) swallow = 1; else ui_touch_swallow(); }
            } else if (!dimmed && now - act_t >= save_ms) { dimmed = 1; backlight(BL_DIM); power_event("power save: backlight %d", BL_DIM); }
            if (swallow && !key) { if (key_ev_short) { key_ev_short = 0; swallow = 0; } else if (now - act_t > 300) swallow = 0; }
        }
    }
    if (now - t_pins >= 250) { t_pins = now; sense_pins(); source_update(); }
    if (now - t_bat >= 1000) {
        t_bat = now; sense_battery();
        /* FUN_2000c9b4 / FUN_2000ca3c: on the pack alone and below count 683; released above 778 or with a source */
        if (!pw.dc && !pw.vbus && pw.bat_type != PW_BAT_NONE && pw.an7 < AN7_LOW) {
            if (!pw.low) { pw.low = 1; low_t = now; power_event("low battery: AN7 %u = %u mV%s", pw.an7, pw.bat_mv, pw.lowbat_on ? "" : " (shutdown switched off)"); }
            else if (pw.lowbat_on && now - low_t >= low_delay && pw.state != PW_ST_OFF) deep_standby("low battery");
        } else if (pw.low && (pw.dc || pw.vbus || pw.an7 > AN7_LOW_END)) { pw.low = 0; power_event("low battery: over"); }
        else if (pw.low) low_t = now;
    }
    if (active) {
        sense_usb();
        if (now - t_sub >= 2000) { t_sub = now; sense_sub(); }
        if (now - t_mgr >= 500) {
            t_mgr = now;
            if (pw.mgr_on) chg_step();
            else { i2c_open(1); chip_read(); i2c_close(1); holds(); }
        }
    }
    leds();
    power_page_poll();
    busy = 0;
}

/* ---- console ---------------------------------------------------------------------------------------- */
static int hexw(const char *s, unsigned *v)
{
    unsigned r = 0; int n = 0;
    for (; *s; s++, n++) {
        int c = *s, h = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (h < 0 || n >= 4) return -1;
        r = r << 4 | (unsigned)h;
    }
    if (!n) return -1;
    *v = r; return 0;
}
static int decw(const char *s, unsigned *v) { uint32_t x; if (parse_u32(s, &x) || x > 100000u) return -1; *v = (unsigned)x; return 0; }

static void status_print(void)
{
    char hb[48];
    power_refresh(1);
    pw_hold_text(hb, sizeof hb);
    dprintf("power: state=%s wake=%s manager=%s profile=%s", pw.state == PW_ST_RUN ? "RUN" : "CHARGE-OFF", wake_name(), pw.mgr_on ? "on" : "off",
            pw.profile == PW_PROF_OFF ? "off" : pw.profile == PW_PROF_MID ? "mid" : "operate");
    dprintf("power: source=%s dc=%d vbus=%d usbclass=%d%s btdet=%d chg_ok=%d prochot=%d usb_int=%d", pw_src_name(pw.src), pw.dc, pw.vbus, pw.usb_class,
            pw.vbus && !pw.usb_done ? "(detecting)" : "", pw.btdet, pw.chg_ok, pw.prochot, pw.usb_int);
    dprintf("power: bat=%s an7=%u bat_mv=%u level=%u pct=%u pack=%s lowbat=%s%s", pw.bat_type == PW_BAT_PACK ? "pack" : pw.bat_type == PW_BAT_LOW ? "low" : "none",
            pw.an7, pw.bat_mv, pw.bat_level, pw.bat_pct, pw.pack_sel ? "BP-307" : "BP-272", pw.low ? "LOW" : "ok", charging() ? " (charging: reads high)" : "");
    if (pw.sub_ok) dprintf("power: sub=ok vin=%u vin_mv=%u temp=%s temp_raw=%u bts=%u vdl=%u thml=%u", pw.vin, pw.vin_mv, temp_fault == 1 ? "cold" : temp_fault == 2 ? "hot" : temp_fault == 3 ? "unfed" : "ok",
                           pw.temp, pw.bts, pw.vdl, pw.thml);
    else dprintf("power: sub=n/a temp=n/a (no analog report from the sub-CPU: no temperature, no charge)");
    if (pw.chip_ok) dprintf("power: chip=%02x/%02x status=%04x vbus_mv=%u vbat_mv=%u vsys_mv=%u ichg_ma=%u idchg_ma=%u iin_ma=%u opt0=%02x%02x", pw.id[0], pw.id[1], pw.chg_status,
                            pw.vbus_mv, pw.vbat_mv, pw.vsys_mv, pw.ichg_ma, pw.idchg_ma, pw.iin_ma, low_reg[1], low_reg[0]);
    else dprintf("power: chip=n/a (BQ25703A @6B does not answer with id 40/78)");
    dprintf("power: charge=%s hold=%s ichg_set=%u vchg_set=%u iin_set=%u min=%u limit_min=%u inhibit=%d", pw.mgr_on ? pw_chg_name(pw.chg) : "unmanaged", hb, pw.ichg_set, pw.vchg_set,
            pw.iin_set, pw.chg_min, pw.limit_min, low_reg[0] & 1);
}

static void rails_print(void)
{
    static const struct { const char *n; uint8_t port, bit; const char *what; } r[] = {
        { "PWRS", 7, 15, "switched rails 5V/3R3V/1R2V.. (RF, PA bias, FPGA, DSPs)" }, { "PSVS", 7, 3, "DSP/FPGA power save, stock: high together with PWRS" },
        { "UPWS", 7, 13, "USB3R3V: hub + codec" }, { "SDPWS", 11, 3, "SD card" }, { "LCD_PWS", 8, 15, "LCD3R3V" }, { "LCD_ON", 6, 7, "panel on" },
        { "GPSPWS", 11, 1, "GPS" }, { "WI_PWS", 2, 0, "WLAN" }, { "BTPWS", 4, 10, "Bluetooth" },
        { "HIZS", 10, 4, "USB VBUS switch to the charger; high = USB input cut (stock: PC port + setting off). Never driven here" },
    };
    for (unsigned i = 0; i < sizeof r / sizeof r[0]; i++) {
        unsigned b = 1u << r[i].bit;
        const char *s = (REG16(GPIO_PMC(r[i].port)) & b) ? "alt" : (REG16(GPIO_PM(r[i].port)) & b) ? "input (off by pull-down)" : (REG16(GPIO_P(r[i].port)) & b) ? "HIGH" : "low";
        dprintf("power: rail %-8s P%d_%d %s - %s", r[i].n, r[i].port, r[i].bit, s, r[i].what);
    }
    dprintf("power: watchdog guard %s (runs whenever PWRS is on)", wdt_guard_on() ? "on" : "off");
}

void power_cmd(char *arg)
{
    char *w[4] = { "", "", "", "" };
    unsigned v = 0, v2 = 0;
    int n = 0;
    for (char *p = arg; *p && n < 4; ) {
        while (*p == ' ') p++;
        if (!*p) break;
        w[n++] = p;
        while (*p && *p != ' ') p++;
        if (*p) *p++ = 0;
    }
    act_t = ms_now();
    if (dimmed) { dimmed = 0; backlight(BL_FULL); }
    if (!n || streq(w[0], "status")) status_print();
    else if (streq(w[0], "events")) events_print();
    else if (streq(w[0], "rails")) rails_print();
    else if (streq(w[0], "page")) { power_page_show(); }
    else if (streq(w[0], "charge")) {
        auto_done = 1;
        if (streq(w[1], "on")) { manager(1, "console"); dprintf("power: charge manager on"); }
        else if (streq(w[1], "off")) { manager(0, "console"); dprintf("power: charge manager off, charge inhibited"); }
        else if (streq(w[1], "profile") && (streq(w[2], "operate") || streq(w[2], "off") || streq(w[2], "mid"))) {
            pw.profile = streq(w[2], "off") ? PW_PROF_OFF : streq(w[2], "mid") ? PW_PROF_MID : PW_PROF_OPERATE;
            if (charging()) { int band = pw.an7 < 0x338u ? 0 : pw.an7 < 0x35Au ? 1 : pw.an7 < 0x37Bu ? 2 : 3; pw.limit_min = stock[pw.src].p[pw.profile].tmo[band]; }
            power_event("profile %s", w[2]); dprintf("power: profile %s", w[2]);
        } else dprintf("power: charge on | off | profile operate|off|mid");
    }
    else if (streq(w[0], "pack") && (streq(w[1], "bp272") || streq(w[1], "bp307"))) { pw.pack_sel = streq(w[1], "bp307"); dprintf("power: level table %s", pw.pack_sel ? "BP-307" : "BP-272"); }
    else if (streq(w[0], "usbin") && (streq(w[1], "on") || streq(w[1], "off"))) { pw.usbin = streq(w[1], "on"); dprintf("power: charging from a USB data port %s", w[1]); }
    else if (streq(w[0], "lowbat")) {
        if (streq(w[1], "on") || streq(w[1], "off")) pw.lowbat_on = streq(w[1], "on");
        else if (!decw(w[1], &v) && v >= 1 && v <= 600) { pw.lowbat_on = 1; low_delay = v * 1000u; }
        else { dprintf("power: lowbat on | off | <seconds 1..600>"); return; }
        dprintf("power: low-battery shutdown %s, after %u s below count 683 (6.14 V) on the pack alone", pw.lowbat_on ? "on" : "off", low_delay / 1000u);
    }
    else if (streq(w[0], "save")) {
        if (streq(w[1], "on")) { pw.save_on = 1; if (!decw(w[2], &v) && v >= 1 && v <= 3600) save_ms = v * 1000u; }
        else if (streq(w[1], "off")) pw.save_on = 0;
        else { dprintf("power: save on [seconds] | off"); return; }
        dprintf("power: backlight power save %s (idle %u s -> level %d)", pw.save_on ? "on" : "off", save_ms / 1000u, BL_DIM);
    }
    else if (streq(w[0], "dim") && !decw(w[1], &v) && v <= 100) { backlight((int)v); dprintf("power: backlight %u", v); }
    else if (streq(w[0], "bltime") && !decw(w[1], &v) && v >= 1 && v <= 600) { bl_time = v * 1000u; bl_t = ms_now(); dprintf("power: charge-while-off display time %u s", v); }
    else if (streq(w[0], "off")) power_off("console", streq(w[1], "deep"));
    else if (streq(w[0], "on")) { if (pw.state == PW_ST_CHARGE_OFF) power_on_again(); else dprintf("power: the radio is on"); }
    else if (streq(w[0], "tick") && !decw(w[1], &v)) {          /* emulation aid: the charge clock v minutes ahead */
        tick_extra = (uint16_t)(tick_extra + v); pw.chg_min = (uint16_t)(pw.chg_min + v); dprintf("power: charge clock +%u min", v);
    }
    else if (streq(w[0], "poke") && !hexw(w[1], &v) && !hexw(w[2], &v2) && v < 0x40) {           /* shows the gate; cannot pass a value that is not ICOM's */
        uint8_t b[2] = { (uint8_t)v2, (uint8_t)(v2 >> 8) };
        int r;
        i2c_open(1); r = i2c_write(1, BQ, (uint8_t)v, b, 2); i2c_close(1);
        if (r == I2C_DENIED) dprintf("power: refused - %s", pw.mgr_on ? "not one of ICOM's values for this register" : "the charge manager is off");
        else dprintf("power: %02x = %04x %s", v, v2, r ? i2c_err(r) : "written");
    }
    else {
        dprintf("power status | events | rails | page            what is measured; LCD page POWER");
        dprintf("power charge on|off | charge profile operate|off|mid   charger with ICOM's values (default: off = untouched)");
        dprintf("power off [deep] | on                          off = deep standby, or charge-while-off with the manager on + a source");
        dprintf("power pack bp272|bp307 | usbin on|off | lowbat on|off|<s> | save on [s]|off | dim <0..100> | bltime <s>");
    }
}
