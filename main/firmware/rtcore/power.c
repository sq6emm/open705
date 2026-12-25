/* open705 product firmware - power: the wake decision at start, the supply readings, the gated charge manager (BQ25703A) and the
 * power-off into deep standby.
 *
 * 1. Wake (PRODUCT_FW_PLAN 4.1 step 3; main/diag/M_POWER.md 6, main/diag/m_power.c power_init()): DSFR is read once and its flags cleared;
 *    woken by DC / USB / pack and not by the POWER key = a charge-only start (main.c -> power_charge_only(): charging while off, 4. below;
 *    nothing else started).
 *
 * 2. The charge manager, ported from main/diag/m_power.c (owner decision 2026-12-16: port the charge manager). Same state machine
 *    (IDLE / WAIT / PRE / FAST / FULL / TIMEOUT + the chip fault), same guards, and ONLY ICOM's register values (stock 705E 1.40,
 *    main/diag/M_POWER.md, the function / table addresses below) - nothing new is written to the charger:
 *     - it starts by itself once confirm() has returned (boot_confirmed(), as the EEPROM commits and utc.c: no RIIC access before),
 *       when a supply (DC jack, or USB once the MAX14656 classed it) and a pack are there (profile radio on; charging while off: profile
 *       off, 4.); the console `charger off` stops it (charge inhibited, the charger left alone from then on, no charging while off
 *       either, RAM only), `charger on` again;
 *     - guards (each one keeps the charge off, diag holds()): no source, no pack (BTVIN AN7 below count 0x28B and no BTSENC),
 *       temperature hot / cold / not fed / no fresh sub-CPU report (below), DC outside ICOM's VIN window, BTVIN against BTSENC
 *       (sense), the charger not answering with id 40/78, CHG_OK low with a source; three failed writes in a row or five losses of
 *       its settings = chip fault (the manager stops writing); the time limits of ICOM's table (first phase 10 min, then the table
 *       by source / profile / start voltage); full = VBAT >= 8320 mV with ICHG <= 64 mA (charger ADC), again below count 879;
 *     - the gate: main/drivers/i2c.c i2c_write() asks power_charger_write_allowed() for every write to 0x6B; it says yes ONLY inside the
 *       manager's own write step (P.gate, set around that single i2c_write call) AND for one of ICOM's values (diag's table) -
 *       stricter than diag, where the console's `power poke` could write ICOM's values while the manager ran;
 *     - TEMPERATURE PATH (docs/STATUS.md 2026-12-08: "the temperature path (TEMP / TEMP_PWS) differs - check before any charging
 *       relies on it"; resolved the same evening, re-checked in the service manual p86 for this port): H3R3V - R948 NTC - node -
 *       R949 100k - Q921 (gate TEMP_PWS = the sub-CPU's PB2, R947 100k pull-down) - GND; node - R951 1k - TEMP (sub-CPU PA5).
 *       Unfed (TEMP_PWS low) = the node at H3R3V = FULL SCALE 1023 - never a temperature; fed: the value RISES with the
 *       temperature (low = cold, high = hot; diag's verified labels). TEMP_PWS is the sub-CPU's command byte 02 bit 2, the same
 *       byte as the RX LED (bit 0) and the transmitter's TX LED (bit 1): hmi.c keeps bit 2 in every byte-02 frame the product sends
 *       once the manager asked for it (hmi_temp_pws), the transmitter's own frames carry it while keyed (FC 02 06 FE). A report
 *       with TEMP >= 1020 = unfed: fed again and asked again, never judged; no report for 10 s = no temperature = no charge;
 *     - the CHARGE LED (BATTDS, P10_5: SM p85 pin N20, net to the front unit p78) is a CPU output (stock FUN_200613c0, diag
 *       leds()): on while PRE / FAST, 1 Hz on a chip fault, released (input) when the manager is off;
 *     - NON-BLOCKING: the charger is on RIIC1 (SM p94 SDA / SCL = nets RTC_SDA / RTC_SCL -> p85 P1_3 / P1_2 = RIIC1, the bus of the
 *       RTC and the MAX14656); the EEPROM settings store is on RIIC0 (eepcfg.c) - another channel, no shared state but the
 *       per-channel bits of STBCR9 / port 1. Every pass does at most ONE I2C transaction (a manager cycle every 500 ms = id, status,
 *       ADC, settings 00..07, 08..0F, decide, the writes one register a pass, the ADC start) or one sub-CPU step (request, report),
 *       each opened and closed in its pass: utc.c's RTC read (RIIC1, its own pass) never meets it. pw_poll_us_max = the longest pass.
 *
 * 3. Power-off (power_off(): POWER held 2 s, POWER_OFF, console `poweroff`, low battery, auto power-off). The operating state is flushed,
 *    the receiver stopped, safe_state(); then, as diag's power_off(why, 0):
 *     - a supply (DC, or USB classed or still being classed) + a pack + the manager not switched off by `charger off` + the pack not FULL /
 *       TIMEOUT, no chip fault and no hold that a wait cannot clear (vin / sense / chip / chgok) = CHARGING WHILE OFF (4.);
 *     - otherwise deep standby (v08, main/diag/m_power.c deep_standby): the charger left INHIBITED first (ChargeOption0 bit 0, ICOM's image
 *       for "not charging", profile off), every port-mode pin an input, DSSSR / DSESR / DSFR, STBCR1 = STBY | DEEP, WFI.
 *    Wake sources (DSSSR, falling edges in DSESR; stock FUN_20078278 / diag arm 2418 = /VBUS 2000, POWER 0400, BTDET 0010, DCIN 0008):
 *    the POWER key always; DCIN only when the DC jack is NOT powered at the entry, /VBUS only when no USB supply is there, BTDET only
 *    when no pack is fitted and a supply is (a line already low at the entry is not armed: no wake again at once, whatever the edge
 *    logic does); `charger off` = the POWER key only. So: off on the pack alone -> plugging DC / USB in wakes the radio to charge; off
 *    with the pack full and DC still there -> only POWER (and USB) wake it: no periodic re-check (diag / stock have no timer wake
 *    either; ICOM's "again below count 879" happens at the next start). A low-battery power-off is one with no supply: DC / USB armed,
 *    the charge-only start after such a wake charges, and with the supply gone it is back in standby within ~2 s (no loop: nothing
 *    present re-arms a wake).
 *
 * 4. CHARGING WHILE OFF (20261225, owner: "after switching off with the POWER key the radio does not charge the battery... and it
 *    should"; main/diag/m_power.c charge_off_enter / charge_off_poll; entered by power_off() as above, or by a charge-only start):
 *    the radio is off - backlight 0 (sub-CPU), touch / LCD / LCD rail off, power LED off, receiver / PWRS / transmitter off (safe_state),
 *    every port-mode pin released as in deep standby EXCEPT the sub-CPU link (SCTXD P5_3, SCTRG P7_11: the TEMP report) and the CHARGE
 *    LED (BATTDS P10_5) - the board's pull-downs drop the LCD, USB hub, SD, WLAN / BT / GPS, audio rails. Only power_poll() runs (its
 *    own loop: the watchdog fed, confirm() for a charge-only start, the hang detector's pass count): the manager on ICOM's OFF profile
 *    (table 0x202d7cf2 block 2 = the "off" column of main/diag/M_POWER.md 4: DC 960 mA, USB1..4 192 / 448 / 704 / 960 mA, the off time
 *    limits; a charge in progress at the power-off starts again on that profile so its limits are the off ones), every guard and the gate
 *    unchanged - no temperature report = no charge; the CHARGE LED as when on. It ends in deep standby (3.) when: the supply is removed
 *    (or the USB source is not usable), the pack is gone, FULL, TIMEOUT, a hold that waiting cannot clear (vin / sense / chip / chgok,
 *    1 s), a chip fault (after 30 s of the LED's 1 Hz). hot / cold / no temperature = WAIT, it stays (as diag). POWER: the key that
 *    switched off is ignored until released; then a press shorter than 2 s = the radio starts (charger inhibited, DSFR flags cleared,
 *    watchdog reset = the normal start through the bootloader); held 2 s = off (charger inhibited, deep standby). */
#include "rt.h"
#include "subcpu.h"
#include "i2c.h"
#include "tx.h"
#include "lcd.h"
#include "touch.h"

void bg_poll(void);
void plat_reset(void);
extern int panel_off;

/* ---------------------------------------------------------------- wake */
uint16_t wake_flags;
static uint8_t co;                          /* 20261225: charging while off (4.): the radio is off, only the charge manager runs */
static uint8_t user_off;                    /* console `charger off`: no charging while off either (RAM) */
#define WAKE_DC   0x0008u                   /* DSSSR / DSFR bits (stock FUN_20078278, main/diag/M_POWER.md 2) */
#define WAKE_PACK 0x0010u
#define WAKE_USB  0x2000u

int power_wake_read(void)
{
    uint16_t d = REG16(DSFR);
    wake_flags = d & WAKE_ALL;
    if (d & 0x7FFFu) REG16(DSFR) = d & 0x8000u;                 /* flags: cleared by writing 0 after reading 1 */
    log_printf("power: start %s (DSFR %04x)", wake_flags ? "after a wake from deep standby" : "from reset / power-on", d);
    return wake_flags && !(wake_flags & WAKE_KEY);
}

const char *power_wake_name(void)
{
    return (wake_flags & 0x0400u) ? "POWER" : (wake_flags & 0x0008u) ? "DC" : (wake_flags & 0x2000u) ? "USB" : (wake_flags & 0x0010u) ? "pack" : "cold";
}

/* ---------------------------------------------------------------- ICOM's values (stock 705E 1.40, main/diag/m_power.c, main/diag/M_POWER.md) */
#define BQ          0x6B
#define VCHG_STOCK  0x20C0u     /* MaxChargeVoltage 8384 mV (FUN_20019e40 / FUN_2001a084) */
#define VSYSMIN     0x1800u     /* MinSystemVoltage 6144 mV */
#define ADC_EN      0x5Fu       /* diag: stock 0x0D (IDCHG, ICHG, VBAT) + VBUS, IIN, VSYS - measurement only */
#define AN7_NONE    0x216u      /* FUN_2000b770: below = no pack */
#define AN7_PACK    0x28Bu      /* at or above = pack; also the end of the 64 mA phase (FUN_2000c154: > 0x28a) */
#define AN7_FULL    0x36Fu      /* FUN_2000d5b0: full and below this -> charge again; = 100 % of the level table */
#define AN7_LOW     0x2ABu      /* FUN_2000c9b4 / FUN_2000d448: low battery (6.14 V; the warning + power-off of lowbat_step) */
#define AN7_LOW_END 0x30Au      /* FUN_2000d448: low battery over above this (6.99 V) */
#define VIN8_HI     0xD2u       /* FUN_2000c6cc: DC valid up to this 8-bit VIN count (15.86 V); above = HI VOLTAGE (warning only) */
#define VBAT_FULL   8320u       /* FUN_2000c1d8: charger ADC VBAT > 0x207f mV ... */
#define ICHG_FULL   64u         /* ... and charge current < 0x41 mA = full */
#define TEMP_UNFED(v) ((v) >= 1020u)                            /* the divider not fed reads full scale (SM p86) */

/* table 0x202d7cf2, 6 sources x 0x32 bytes: [+2] input current, [+4] current of the first phase, [+6] its time limit (min), then
 * three blocks {current, 4 time limits (min) by start voltage, low-power bit} for the profiles radio on / charge while off / mid */
struct pw_prof { uint16_t ichg, tmo[4]; uint8_t lwpwr; };
struct pw_tab { uint16_t iin, ipre, tpre; struct pw_prof p[3]; };
static const struct pw_tab stock[6] = {
    {  500, 64,  0, { {  64, {    0,    0,    0,    0 }, 0 }, { 192, {    0,    0,    0,   0 }, 1 }, { 128, {    0,    0,    0,   0 }, 1 } } },
    {  500, 64, 10, { {  64, { 7200, 5400, 3600, 1800 }, 0 }, { 192, { 2520, 1890, 1260, 630 }, 0 }, { 128, { 3720, 2760, 1800, 900 }, 0 } } },
    { 1000, 64, 10, { {  64, { 7200, 5400, 3600, 1800 }, 0 }, { 448, { 1200,  900,  600, 300 }, 0 }, { 384, { 1380, 1020,  660, 360 }, 0 } } },
    { 1500, 64, 10, { { 192, { 2520, 1890, 1260,  630 }, 0 }, { 704, {  840,  630,  420, 210 }, 0 }, { 640, {  900,  660,  450, 240 }, 0 } } },
    { 2000, 64, 10, { { 192, { 2520, 1890, 1260,  630 }, 0 }, { 960, {  660,  480,  330, 180 }, 0 }, { 896, {  720,  540,  360, 180 }, 0 } } },
    { 2800, 64, 10, { { 192, { 2520, 1890, 1260,  630 }, 0 }, { 960, {  660,  480,  330, 180 }, 0 }, { 960, {  660,  480,  330, 180 }, 0 } } },
};
static const uint8_t usb_class_tab[16] = { 0, 1, 3, 3, 1, 2, 4, 1, 0, 0, 0, 0, 4, 0, 0, 0 };    /* 0x202da1d8, index = STATUS_1 & 15 */
static const uint16_t level_tab[11] = { 0, 0, 785, 799, 809, 815, 822, 834, 848, 862, 879 };  /* 0x202d7e20 (BP-272) */
static const uint8_t chg_reg[] = { 0x00, 0x02, 0x04, 0x0A, 0x0C, 0x0E, 0x30, 0x32, 0x34, 0x36, 0x38, 0x3A };   /* order of FUN_20019da0 */
#define NREG ((int)sizeof chg_reg)

enum { CHG_IDLE = 0, CHG_WAIT, CHG_PRE, CHG_FAST, CHG_FULL, CHG_TIMEOUT };     /* stock power struct +0x39 */
enum { SRC_NONE = 0, SRC_USB1, SRC_USB2, SRC_USB3, SRC_USB4, SRC_DC };
enum { BAT_NONE = 0, BAT_LOW, BAT_PACK };
enum { PROF_OPERATE = 0, PROF_OFF, PROF_MID };
enum { OP_IDLE = 0, OP_ID, OP_ST, OP_ADC, OP_LO0, OP_LO8, OP_DECIDE, OP_WRITE, OP_ADCST, OP_END };
#define SUB_FRESH_MS 10000u     /* own: no sub-CPU report for this long = no temperature = no charge */

static struct {
    uint8_t sensed, dc, vbus, btdet, chg_ok, prochot;
    uint8_t src, usb_class, usb_done, usb_st, usb_try, src_prev, bat_prev;
    uint16_t an7, bat_mv; uint8_t bat_type, bat_level, bat_pct;
    uint8_t sub_ok, sub_fail, temp_fault, vin_ok, temp_fed;
    uint16_t vin, temp, bts, vdl, thml;
    uint8_t chip_ok, id[2]; uint16_t chg_status, vbus_mv, vbat_mv, vsys_mv, ichg_ma, idchg_ma, iin_ma;
    uint8_t mgr_on, stopping, auto_done, profile, chg, chip_fault, chip_errs, lost_n, adc_fresh, shadow_ok, force, gate;
    uint16_t hold, ichg_set, vchg_set, iin_set, chg_min, limit_min, tick_extra;
    uint16_t shadow[NREG], want[NREG]; uint8_t low_reg[16], rd[16];
    uint8_t op, wi, ev_due;
    uint32_t usb_t, t_sub_ok, min_ms, t_step, t_adc, t_verify, t_cycle;
    uint8_t low, hiv;                       /* 20261221: low battery (O705_PWF_LOWBAT), DC above ICOM's window (O705_PWF_HIVOLT) */
    uint32_t t_low;                         /* the low-battery clock's start (restarted while transmitting, as stock) */
} P = { .src_prev = 0xFF, .bat_prev = 0xFF };
uint32_t pw_lowbat_ms = 30000u;             /* 20261221: the low-battery power-off delay (stock: 300 ticks of 100 ms); 0 = warn only (`charger lowbat off`, RAM) */
uint32_t pw_cycles, pw_poll_us_max, pw_sub_us_max, pw_mgr_us_max, pw_writes, pw_denied;      /* tests / console: manager cycles, the longest power_poll() pass */

static int charging(void) { return P.chg == CHG_PRE || P.chg == CHG_FAST; }
static const char *src_name(int s) { static const char *const n[] = { "none", "USB1", "USB2", "USB3", "USB4", "DC" }; return n[s < 6 ? s : 0]; }
static const char *chg_name(int c) { static const char *const n[] = { "IDLE", "WAIT", "PRE", "FAST", "FULL", "TIMEOUT" }; return n[c < 6 ? c : 0]; }
static void hold_text(char *b, int cap)
{
    static const char *const n[] = { "nosrc", "nobat", "hot", "cold", "notemp", "vin", "sense", "chip", "chgok", "usbin" };
    int k = 0;
    b[0] = 0;
    for (int i = 0; i < 10; i++) if (P.hold >> i & 1) k += snprintf_(b + k, cap - k, "%s%s", k ? "," : "", n[i]);
    if (!k) snprintf_(b, cap, "-");
}

/* ---- events (console `charger events`; every one also in the log as "power: ...") */
#define NEV 16
static struct { uint32_t ms; char t[72]; } ev[NEV];
static int ev_w, ev_n;
static void event(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt); vsnprintf_(ev[ev_w].t, (int)sizeof ev[ev_w].t, fmt, ap); va_end(ap);
    ev[ev_w].ms = ms_now();
    log_printf("power: %s", ev[ev_w].t);
    ev_w = (ev_w + 1) % NEV; if (ev_n < NEV) ev_n++;
    P.ev_due = 1;
}

/* ---------------------------------------------------------------- sensing (pins, BTVIN, USB class) - after confirm() only */
static void sense_pins(void)
{
    /* input buffers: DCIN P7_8, BTDET P5_9, /VBUS P3_9, CHG_OK P9_0, PROCHOT P9_1 (diag sense_pins) */
    REG16(GPIO_PIBC(7)) = REG16(GPIO_PIBC(7)) | 0x0100u; REG16(GPIO_PIBC(5)) = REG16(GPIO_PIBC(5)) | 0x0200u;
    REG16(GPIO_PIBC(3)) = REG16(GPIO_PIBC(3)) | 0x0200u; REG16(GPIO_PIBC(9)) = REG16(GPIO_PIBC(9)) | 0x0003u;
    P.dc = !(REG16(GPIO_PPR(7)) & 0x0100u); P.btdet = !(REG16(GPIO_PPR(5)) & 0x0200u); P.vbus = !(REG16(GPIO_PPR(3)) & 0x0200u);
    P.chg_ok = REG16(GPIO_PPR(9)) & 1; P.prochot = (REG16(GPIO_PPR(9)) >> 1) & 1;
}

#define ADC    0xE8005800u
#define ADCSR  (ADC + 0x60)
#define STBCR3 0xFCFE0420u
#define STBCR6 0xFCFE042Cu
static void rmw16(uint32_t a, uint16_t clr, uint16_t set) { REG16(a) = (uint16_t)((REG16(a) & (uint16_t)~clr) | set); }
static int an7_read(void)                   /* BTVIN (AN7, P1_15), 10 bit; as cw.c adc_read (main/diag/t_adc.c): the 1 kHz interrupt samples the
                                             * converter as well (KEY jack, transmitter), so with the interrupt masked; -1 = no conversion */
{
    uint32_t irq = irq_save(), t0 = ccnt_read(), cap = 200000; int v;
    REG8(STBCR3) = REG8(STBCR3) & (uint8_t)~0x02u; (void)REG8(STBCR3);
    REG8(STBCR6) = REG8(STBCR6) & (uint8_t)~0x80u; (void)REG8(STBCR6);
    rmw16(GPIO_PFC(1), 0xFF00, 0); rmw16(GPIO_PFCE(1), 0xFF00, 0); rmw16(GPIO_PFCAE(1), 0xFF00, 0);
    rmw16(GPIO_PMC(1), 0, 0xFF00);                              /* P1_8..15 = AN0..7 (the same set-up as cw.c) */
    REG16(ADCSR) = (uint16_t)(0x2000u | (2u << 6) | 7u);
    while (!(REG16(ADCSR) & 0x8000u)) if (ccnt_read() - t0 > CPU_HZ / 100 || !cap--) { REG16(ADCSR) = 0; irq_restore(irq); return -1; }
    REG16(ADCSR) = REG16(ADCSR) & 0x7FFFu;
    v = REG16(ADC + 2u * 7u) >> 6;
    irq_restore(irq);
    return v;
}
static void sense_battery(void)
{
    int v = an7_read(); unsigned raw, lvl = 0, pct = 0;
    if (v < 0) return;
    raw = P.an7 = (uint16_t)v;
    P.bat_mv = (uint16_t)(raw * 8986u / 1000u);                 /* FUN_2000df34: 8.986 mV per count */
    /* FUN_2000b770 (+ FUN_2000c8f0: the sub-CPU's sense value >= 0x4d forces "pack") */
    P.bat_type = raw < AN7_NONE ? BAT_NONE : raw < AN7_PACK ? BAT_LOW : BAT_PACK;
    if (P.sub_ok && (P.bts >> 2) >= 0x4Du) P.bat_type = BAT_PACK;
    if (P.bat_type == BAT_PACK) {
        for (lvl = 10; lvl > 1 && level_tab[lvl] > raw; lvl--) { }      /* FUN_2000ccb0: level 1..10 */
        if (raw >= level_tab[10]) pct = 100;
        else if (lvl >= 2) pct = lvl * 10u + 10u * (raw - level_tab[lvl]) / (unsigned)(level_tab[lvl + 1] - level_tab[lvl]);
        else if (raw > AN7_LOW) pct = (raw - AN7_LOW) * 20u / (level_tab[2] - AN7_LOW);
    }
    P.bat_level = (uint8_t)lvl; P.bat_pct = (uint8_t)pct;
    P.sensed = 1;
    if (P.bat_type != P.bat_prev) {
        static const char *const n[] = { "none", "low", "pack" };
        if (P.bat_prev != 0xFF) event("battery: %s (AN7 %u = %u mV)", n[P.bat_type], raw, P.bat_mv);
        P.bat_prev = P.bat_type;
    }
}

/* USB charger detector MAX14656 (RIIC1 0x35), read only, timing and decision of FUN_2001a344 (diag sense_usb): one read a pass */
static int max_rd(uint8_t reg, uint8_t *v) { int r; i2c_open(1); r = i2c_read(1, 0x35, reg, 1, v, 1); i2c_close(1); return r; }
static int sense_usb(uint32_t t)            /* 1 = it used the bus in this pass */
{
    uint8_t v = 0xFF;
    if (!P.vbus) { if (P.usb_st) { P.usb_st = 0; P.usb_class = 0; P.usb_done = 0; } return 0; }
    switch (P.usb_st) {
    case 0: P.usb_st = 1; P.usb_t = t; P.usb_try = 0; P.usb_done = 0; P.usb_class = 0; return 0;
    case 1: if (t - P.usb_t > 1500) { max_rd(0x01, &v); P.usb_st = 2; P.usb_t = t; return 1; } return 0;     /* first read of INT_1 */
    case 2:
        if (t - P.usb_t <= 1000) return 0;
        if (max_rd(0x01, &v) == I2C_OK && (v & 0x61u) == 0) { P.usb_st = 4; return 1; }                 /* STATUS_1 in the next pass */
        if (++P.usb_try > 2) { P.usb_st = 3; P.usb_done = 1; P.usb_class = 0; event("USB source: detector not ready (INT_1 %02x): class 0", v); }
        else P.usb_t = t;
        return 1;
    case 4:
        v = 0;
        if (max_rd(0x03, &v) == I2C_OK) P.usb_class = usb_class_tab[v & 15u];
        P.usb_st = 3; P.usb_done = 1;
        event("USB source: STATUS_1 %02x -> class %u (%s)", v, P.usb_class, P.usb_class ? src_name(P.usb_class) : "not usable");
        return 1;
    default: return 0;
    }
}

static void chg_state(int s, const char *why)
{
    if (P.chg == s) return;
    event("charge %s -> %s (%s)", chg_name(P.chg), chg_name(s), why);
    P.chg = (uint8_t)s;
    if (s == CHG_PRE || s == CHG_FAST) { P.chg_min = 0; P.min_ms = 0; P.tick_extra = 0; }
}

static void source_update(void)
{
    P.src = P.dc ? SRC_DC : (P.vbus && P.usb_done) ? P.usb_class : SRC_NONE;
    if (P.src != P.src_prev) {
        if (P.src_prev != 0xFF) event("source: %s -> %s", src_name(P.src_prev), src_name(P.src));
        P.src_prev = P.src;
        if (P.mgr_on && P.chg != CHG_IDLE) chg_state(CHG_IDLE, "source changed");
    }
}

/* ---------------------------------------------------------------- the sub-CPU's analog report (in steps) and TEMP_PWS */
uint16_t pw_vin_mv = O705_NA16, pw_vd_mv = O705_NA16;
uint32_t power_reports;
enum { SA_IDLE = 0, SA_SETTLE, SA_WAIT };
static uint8_t sa, sa_refed; static uint32_t t_sa, t_feed, t_req;
static int tx_owns_b02(void) { return tx_rx_busy() || tx_sub_txbit(); }   /* byte 02 is the transmitter's while it runs (FC 02 06 FE carries bit 2) */
static void feed(uint32_t t)
{
    if (hmi_temp_pws(1) == 0) { P.temp_fed = 1; t_feed = t; sa = SA_SETTLE; }       /* 50 ms: the sub-CPU's loop + the divider's RC (diag temp_feed) */
    else sa = SA_IDLE;
}
static void sub_miss(uint32_t t)            /* no report this time (another reader of the link may have taken it): again in 250 ms; three in a row = no values */
{
    sa = SA_IDLE; t_sa = t - 1750u;
    if (P.sub_fail < 3 && ++P.sub_fail >= 3) { P.sub_ok = 0; pw_vin_mv = pw_vd_mv = O705_NA16; P.ev_due = 1; event("sub-CPU analog values: no answer"); }
}
static void ask(uint32_t t)
{
    static uint8_t rep[SUB_REPLY];
    for (int i = 0; i < 2; i++) if (sub_rx(rep, 100, 0, 0, 0) == 0) break;     /* reports on offer first (one request = one report in flight; a later pass takes more) */
    if (sub_request_analog() == SUB_OK) { sa = SA_WAIT; t_req = t; }
    else sub_miss(t);
}
static void take(const uint8_t *rep, uint32_t t)
{
    unsigned t8, u;
    P.vdl = (uint16_t)sub_val(rep, 0x29); P.thml = (uint16_t)sub_val(rep, 0x2B); P.bts = (uint16_t)sub_val(rep, 0x2D);
    P.vin = (uint16_t)sub_val(rep, 0x2F); P.temp = (uint16_t)sub_val(rep, 0x31);
    pw_vd_mv = (uint16_t)(P.vdl * 18876u / 1000u);             /* 330k / 68k dividers, 3.3 V, 10 bit (stock FUN_2000dee4) */
    pw_vin_mv = (uint16_t)(P.vin * 18876u / 1000u);
    power_reports++; P.sub_fail = 0; P.sub_ok = 1; P.t_sub_ok = t; P.ev_due = 1;
    t8 = P.temp >> 2; u = P.vin >> 2;
    /* FUN_2000bbcc: stop below 0x58 or above 0xe7 (8-bit value), back inside 0x69..0xde (diag sense_sub, labels as the divider) */
    if (TEMP_UNFED(P.temp)) {                                   /* no value: never judged as a temperature */
        P.temp_fed = 0;
        if (P.temp_fault != 3) { P.temp_fault = 3; if (P.mgr_on) event("temperature: divider not fed (raw %u)", P.temp); }
    }
    else if (P.temp_fault == 3) { P.temp_fault = (t8 < 0x58u) ? 1 : (t8 > 0xE7u) ? 2 : 0; if (P.mgr_on) event("temperature: divider fed (raw %u)", P.temp); }
    else if (P.temp_fault) { if (t8 >= 0x69u && t8 <= 0xDEu) { P.temp_fault = 0; event("temperature back in range (raw %u)", P.temp); } }
    else if (t8 < 0x58u) { P.temp_fault = 1; event("temperature limit: cold (raw %u)", P.temp); }
    else if (t8 > 0xE7u) { P.temp_fault = 2; event("temperature limit: hot (raw %u)", P.temp); }
    /* FUN_2000c6cc: DC valid inside 0x84..0xd2 (9.97 .. 15.86 V), lost below 0x7a or above 0xd2 */
    if (!P.vin_ok) { if (u >= 0x84u && u <= 0xD2u) P.vin_ok = 1; }
    else if (u < 0x7Au || u > 0xD2u) P.vin_ok = 0;
    /* 20261221 HI VOLTAGE (ICOM 1.41 shows it on this radio): above the same upper end of ICOM's DC window - a warning (screen + log), no
     * shutdown; over again at or below it (the window's re-entry, 0x84..0xD2) */
    if (!P.hiv && u > VIN8_HI) { P.hiv = 1; event("HI VOLTAGE: DC %u mV above ICOM's 15.86 V (VIN %u)", pw_vin_mv, P.vin); }
    else if (P.hiv && u <= VIN8_HI) { P.hiv = 0; event("HI VOLTAGE over: DC input %u mV", pw_vin_mv); }
}
/* panel.c reads the link too (its key requests drop the reports that come first): a report it reads while we wait for ours is ours */
void power_sub_seen(const uint8_t *rep, int n)
{
    if (sa == SA_WAIT && n > 0 && sub_last_offset <= SUB_R_ANALOG && sub_last_offset + n > SUB_R_ANALOG + 11) { take(rep, ms_now()); sa = SA_IDLE; }
}
static void sub_step(uint32_t t)
{
    static uint8_t rep[SUB_REPLY];
    if (!hmi_sub_ok || sub_link_dead() || panel_off) { sa = SA_IDLE; if (P.sub_ok && sub_link_dead()) P.sub_ok = 0; return; }
    switch (sa) {
    case SA_IDLE:
        if (t - t_sa < 2000u) return;
        t_sa = t; sa_refed = 0;
        if (P.mgr_on && !P.temp_fed && !tx_owns_b02()) feed(t); else ask(t);
        return;
    case SA_SETTLE:
        if (t - t_feed >= 50u) ask(t);
        return;
    default: {                                                  /* SA_WAIT: one look a pass (200 us), at most 300 ms */
        int n = sub_rx(rep, 200, 0, 0, 0);
        if (n > 0 && sub_last_offset <= SUB_R_ANALOG && sub_last_offset + n > SUB_R_ANALOG + 11) {
            take(rep, t);
            sa = SA_IDLE;
            if (!P.temp_fed && P.mgr_on && !sa_refed && !tx_owns_b02()) { sa_refed = 1; feed(t); }   /* the byte was cleared: feed, ask again */
            return;
        }
        if ((n < 0 && n != SUB_E_NOFRAME) || t - t_req >= 300u) {
            sub_miss(t);
        }
        return; }
    }
}
static int sub_fresh(void) { return P.sub_ok && ms_now() - P.t_sub_ok < SUB_FRESH_MS; }

/* ---------------------------------------------------------------- the charger */
/* the gate of i2c_write() (main/drivers/i2c.c): only inside the manager's own write step, and one of ICOM's values (diag's table) */
int power_charger_write_allowed(uint8_t reg, const uint8_t *buf, int n)
{
    unsigned v;
    if (!P.gate || !P.mgr_on || n != 2) { pw_denied++; return 0; }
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
    default:   pw_denied++; return 0;
    }
}
static int chg_wr(uint8_t reg, uint16_t v)                      /* one register, bus opened and closed here */
{
    uint8_t b[2] = { (uint8_t)v, (uint8_t)(v >> 8) };
    int r;
    i2c_open(1);
    P.gate = 1; r = i2c_write(1, BQ, reg, b, 2); P.gate = 0;
    i2c_close(1);
    if (r) { if (P.chip_errs < 255) P.chip_errs++; log_printf("power: charger write %02x = %04x: %s", reg, v, i2c_err(r)); }
    else { P.chip_errs = 0; pw_writes++; }
    return r;
}
static int chg_rd(uint8_t reg, uint8_t *b, int n) { int r; i2c_open(1); r = i2c_read(1, BQ, reg, 1, b, n); i2c_close(1); return r; }

static void holds(void)
{
    unsigned h = 0;
    if (!P.src) h |= 0x0001u;                                   /* nosrc */
    if (P.bat_type != BAT_PACK) h |= 0x0002u;                   /* nobat */
    if (!sub_fresh()) h |= 0x0010u;                             /* notemp: no (fresh) sub-CPU report */
    else {
        unsigned est = P.bts * 9615u / 10000u;                  /* FUN_2000bf5c: AN7 against the sub-CPU's BTSENC */
        if (P.temp_fault == 1) h |= 0x0008u;                    /* cold (NTC on the supply side, SM p86: low value = cold) */
        if (P.temp_fault == 2) h |= 0x0004u;                    /* hot */
        if (P.temp_fault == 3) h |= 0x0010u;                    /* notemp: divider not fed */
        if (P.src == SRC_DC && !P.vin_ok) h |= 0x0020u;         /* vin */
        if (est < P.an7 ? P.an7 - est >= 0x69u : est - P.an7 >= 0x1BDu) h |= 0x0040u;  /* sense */
    }
    if (!P.chip_ok || P.chip_fault) h |= 0x0080u;               /* chip */
    if (P.src && !P.chg_ok) h |= 0x0100u;                       /* chgok */
    P.hold = (uint16_t)h;
}

static void image(void)                                         /* the register image for the present state (FUN_20019e40 + FUN_2001a084) */
{
    const struct pw_tab *t = &stock[P.src];
    const struct pw_prof *p = &t->p[P.profile];
    unsigned ichg = P.chg == CHG_FAST ? p->ichg : P.chg == CHG_PRE ? t->ipre : 192u;    /* 192 = the value of FUN_20019e40 */
    P.want[0] = (uint16_t)(0x060Eu | (charging() ? 0u : 1u) | (p->lwpwr ? 0x8000u : 0u));     /* CHRG_INHIBIT, EN_LWPWR */
    P.want[1] = (uint16_t)ichg; P.want[2] = VCHG_STOCK; P.want[3] = 0; P.want[4] = VSYSMIN; P.want[5] = (uint16_t)((t->iin / 50u) << 8);
    P.want[6] = 0x0210; P.want[7] = 0x02B7; P.want[8] = 0; P.want[9] = 0x4A54; P.want[10] = 0x190C; P.want[11] = (uint16_t)(0x2000u | ADC_EN);
}

static void parse(void)                                         /* ids, status, ADC bytes, 00h..0Fh (diag chip_read) */
{
    const uint8_t *st = P.rd, *adc = P.rd + 2;
    P.chg_status = (uint16_t)(st[0] | st[1] << 8);
    P.vbus_mv = adc[1] ? (uint16_t)(3200u + 64u * adc[1]) : 0; P.idchg_ma = (uint16_t)((adc[2] & 0x7Fu) * 256u);
    P.ichg_ma = (uint16_t)((adc[3] & 0x7Fu) * 64u); P.iin_ma = (uint16_t)(adc[5] * 50u);
    P.vbat_mv = adc[6] ? (uint16_t)(2880u + 64u * adc[6]) : 0; P.vsys_mv = adc[7] ? (uint16_t)(2880u + 64u * adc[7]) : 0;
    P.ichg_set = (uint16_t)((P.low_reg[2] | P.low_reg[3] << 8) & 0x1FC0u); P.vchg_set = (uint16_t)((P.low_reg[4] | P.low_reg[5] << 8) & 0x7FF0u);
    P.iin_set = (uint16_t)((P.low_reg[15] & 0x7Fu) * 50u);
}

static void decide(uint32_t now)                                /* diag chg_step after chip_read: decide, then the writes */
{
    const struct pw_tab *t;
    char hb[48];
    holds();
    if (!P.chip_ok) { if (charging()) chg_state(CHG_WAIT, "charger does not answer with id 40/78"); P.op = OP_END; return; }
    t = &stock[P.src];
    if (charging()) {                                           /* stock counts periods of 600 ticks */
        P.min_ms += now - P.t_step;
        P.chg_min = (uint16_t)(P.min_ms / 60000u + P.tick_extra);
    }
    P.t_step = now;
    if (P.stopping) { if (P.chg != CHG_IDLE) chg_state(CHG_IDLE, "manager off"); }
    else if (P.hold) {
        hold_text(hb, sizeof hb);
        if (charging()) chg_state(CHG_WAIT, hb);
        else if (P.chg != CHG_IDLE && (P.hold & 0x0003u)) chg_state(CHG_IDLE, hb);
    } else switch (P.chg) {
    case CHG_IDLE: case CHG_WAIT: {
        int band = P.an7 < 0x338u ? 0 : P.an7 < 0x35Au ? 1 : P.an7 < 0x37Bu ? 2 : 3;      /* FUN_2000be34 */
        P.limit_min = t->p[P.profile].tmo[band];
        chg_state(CHG_PRE, "conditions met"); P.adc_fresh = 0;
        break; }
    case CHG_PRE:
        if (P.an7 >= AN7_PACK) chg_state(CHG_FAST, "pack above 5.85 V");
        else if (P.chg_min >= t->tpre) chg_state(CHG_TIMEOUT, "first phase took longer than ICOM's limit");
        break;
    case CHG_FAST:
        if (P.chg_min >= 1 && P.adc_fresh && P.vbat_mv >= VBAT_FULL && P.ichg_ma <= ICHG_FULL) chg_state(CHG_FULL, "8.32 V reached, current below 65 mA");
        else if (P.limit_min && P.chg_min >= P.limit_min) chg_state(CHG_TIMEOUT, "ICOM's time limit");
        break;
    case CHG_FULL:
        if (P.an7 < AN7_FULL) chg_state(CHG_IDLE, "pack below count 879");
        break;
    default: break;
    }
    if (!P.stopping && P.chg == CHG_PRE && !P.hold && P.an7 >= AN7_PACK) chg_state(CHG_FAST, "pack above 5.85 V");
    if (P.chip_errs >= 3 && !P.chip_fault) { P.chip_fault = 1; event("charger: three writes in a row failed - manager stops writing"); }
    /* FUN_2001a1c0: read-back of 0Ah / 0Eh; a charger that lost them gets the whole set again */
    if (P.shadow_ok && now - P.t_verify >= 5000u) {
        P.t_verify = now;
        if ((P.low_reg[10] | P.low_reg[11] << 8) != P.shadow[3] || (P.low_reg[14] | P.low_reg[15] << 8) != P.shadow[5]) {
            event("charger lost its settings: programmed again (%u)", ++P.lost_n);
            P.shadow_ok = 0;
            if (P.lost_n >= 5) { P.chip_fault = 1; event("charger keeps losing its settings - manager stops writing"); }
        }
    }
    if (P.chip_fault) { P.op = OP_END; return; }
    image(); P.force = !P.shadow_ok; P.wi = 0; P.op = OP_WRITE;
}

/* one step of the manager's cycle: at most one I2C transaction */
static void mgr_step(uint32_t now)
{
    int r;
    switch (P.op) {
    case OP_IDLE:
        if (!P.mgr_on || now - P.t_cycle < 500u) return;
        P.t_cycle = now; P.op = OP_ID; return;              /* (the first transaction in the next pass) */
    case OP_ID:
        r = chg_rd(0x2E, P.id, 2);
        P.chip_ok = !r && P.id[0] == 0x40 && P.id[1] == 0x78;
        P.op = P.chip_ok ? OP_ST : OP_DECIDE; return;
    case OP_ST:  if (chg_rd(0x20, P.rd, 2)) { P.chip_ok = 0; P.op = OP_DECIDE; } else P.op = OP_ADC; return;
    case OP_ADC: if (chg_rd(0x26, P.rd + 2, 8)) { P.chip_ok = 0; P.op = OP_DECIDE; } else P.op = OP_LO0; return;
    case OP_LO0: if (chg_rd(0x00, P.low_reg, 8)) { P.chip_ok = 0; P.op = OP_DECIDE; } else P.op = OP_LO8; return;
    case OP_LO8: if (chg_rd(0x08, P.low_reg + 8, 8)) { P.chip_ok = 0; P.op = OP_DECIDE; return; }
                 parse(); P.op = OP_DECIDE; return;
    case OP_DECIDE: decide(now); return;
    case OP_WRITE:
        while (P.wi < NREG && !P.force && P.shadow_ok && P.shadow[P.wi] == P.want[P.wi]) P.wi++;
        if (P.wi >= NREG) { P.shadow_ok = 1; P.op = OP_ADCST; return; }
        if (chg_wr(chg_reg[P.wi], P.want[P.wi]) == I2C_OK) { P.shadow[P.wi] = P.want[P.wi]; P.wi++; }
        else { P.shadow_ok = 0; P.op = OP_ADCST; }
        return;
    case OP_ADCST:
        P.op = OP_END;
        if (P.stopping || P.chip_fault) return;
        if (P.t_cycle - P.t_adc >= (P.profile == PROF_OPERATE ? 500u : 5000u) || !P.adc_fresh) {       /* table +0x14: 500 / 5000 */
            if (P.t_adc) P.adc_fresh = 1;                       /* the conversion started last time is what the reads saw */
            P.t_adc = P.t_cycle ? P.t_cycle : 1;
            (void)chg_wr(0x3A, (uint16_t)(0x6000u | ADC_EN));   /* ADC_START, one shot */
        }
        return;
    default:                                                    /* OP_END */
        P.op = OP_IDLE; pw_cycles++; P.ev_due = 1;
        if (P.stopping) {
            P.stopping = 0; P.mgr_on = 0; P.adc_fresh = 0;
            event("manager off: charge inhibited, the charger left alone from now on");
        }
        return;
    }
}

static void manager_on(const char *who, int profile)
{
    if (P.mgr_on) { P.stopping = 0; return; }
    P.mgr_on = 1; P.stopping = 0; P.shadow_ok = 0; P.chip_fault = 0; P.chip_errs = 0; P.lost_n = 0; P.adc_fresh = 0; P.t_adc = 0;
    P.chg = CHG_IDLE; P.profile = (uint8_t)profile; P.t_step = P.t_verify = ms_now(); P.temp_fed = 0; P.op = OP_IDLE; P.t_cycle = ms_now() - 500u;
    event("manager on (%s): ICOM's limits, profile %s", who, profile == PROF_OFF ? "off (charging while off)" : "radio on");
}

static void leds(uint32_t now)                                  /* CHARGE LED, BATTDS P10_5 (FUN_200613c0, diag leds) */
{
    static uint8_t driven;
    int on;
    if (!P.mgr_on) { if (driven) { REG16(GPIO_PM(10)) = REG16(GPIO_PM(10)) | 0x0020u; driven = 0; } return; }
    on = charging() || (P.chip_fault && ((now / 500u) & 1u));  /* on while charging, 1 Hz on a charger fault */
    REG16(GPIO_P(10)) = on ? (REG16(GPIO_P(10)) | 0x0020u) : (REG16(GPIO_P(10)) & (uint16_t)~0x0020u);
    REG16(GPIO_PM(10)) = REG16(GPIO_PM(10)) & (uint16_t)~0x0020u;
    driven = 1;
}

/* the readings as the API gives them (O705_NA16 = not valid) */
static int iin_valid(void) { return P.mgr_on && P.adc_fresh && P.chip_ok && (P.dc || P.vbus); }
static int ibat_valid(void) { return P.mgr_on && P.adc_fresh && P.chip_ok && !P.dc && !P.vbus; }
static void ev_power(void)
{
    struct o705_power p;
    memset(&p, 0, sizeof p);
    p.source = P.sensed ? P.src : 0; p.pack = P.sensed ? P.bat_type : 0;
    p.level_pct = P.sensed && P.bat_type == BAT_PACK ? P.bat_pct : 0xFF;
    p.charge = !P.mgr_on ? O705_CHG_OFF : P.chip_fault ? O705_CHG_FAULT : (uint8_t)(O705_CHG_IDLE + P.chg);
    p.vin_mv = pw_vin_mv; p.vd_mv = pw_vd_mv;
    p.iin_ma = iin_valid() ? P.iin_ma : O705_NA16;
    p.ibat_ma = ibat_valid() ? P.idchg_ma : O705_NA16;
    p.ichg_ma = iin_valid() && charging() ? P.ichg_ma : O705_NA16;
    p.ichg_set_ma = P.mgr_on && charging() ? (uint16_t)P.want[1] : 0;
    p.pack_mv = P.sensed ? P.bat_mv : O705_NA16;
    p.vbat_mv = P.mgr_on && P.adc_fresh && P.chip_ok && P.vbat_mv ? P.vbat_mv : O705_NA16;
    p.temp_raw = sub_fresh() ? P.temp : O705_NA16;
    p.hold = P.mgr_on ? P.hold : 0; p.chg_min = P.chg_min; p.limit_min = P.limit_min;
    p.temp_state = sub_fresh() ? P.temp_fault : 0xFF;
    p.flags = (uint8_t)((P.low ? O705_PWF_LOWBAT : 0u) | (P.hiv ? O705_PWF_HIVOLT : 0u));
    p.lowbat_s = 0xFF;
    if (P.low && pw_lowbat_ms) { uint32_t el = ms_now() - P.t_low; p.lowbat_s = (uint8_t)(el >= pw_lowbat_ms ? 0u : (pw_lowbat_ms - el + 999u) / 1000u); }
    rt_event(O705_EV_POWER, &p, sizeof p);
}

/* 20261221 low battery, as stock FUN_2000c9b4 / FUN_2000d448 / FUN_2000ca3c (main/diag/M_POWER.md 3): on the pack alone (no DC jack, no
 * USB VBUS) and BTVIN below count 0x2AB (6.14 V) = LOW BATTERY (EV_POWER flag, the screen's message, the log); 30 s of it = power-off
 * (power_off: the operating state saved first); the clock restarts while transmitting (stock: the counter is cleared in its TX states -
 * the pack sags under the PA); over above count 0x30A (6.99 V) or when a supply appears. A reading below count 0x216 (no pack: the
 * radio could not run from it) is never judged. Called once a second, after a fresh BTVIN. */
static void lowbat_step(uint32_t t)
{
    int alone = !P.dc && !P.vbus && P.bat_type != BAT_NONE;
    if (!P.low) {
        if (alone && P.an7 < AN7_LOW) {
            P.low = 1; P.t_low = t;
            if (pw_lowbat_ms) event("LOW BATTERY: %u mV (AN7 %u) on the pack alone - power-off in %u s", P.bat_mv, P.an7, pw_lowbat_ms / 1000u);
            else event("LOW BATTERY: %u mV (AN7 %u) on the pack alone (power-off switched off)", P.bat_mv, P.an7);
        }
        return;
    }
    if (!alone || P.an7 > AN7_LOW_END) { P.low = 0; event("low battery over (%s, %u mV)", alone ? "pack recovered" : "supply present", P.bat_mv); return; }
    if (tx_rx_busy()) P.t_low = t;
    if (pw_lowbat_ms && t - P.t_low >= pw_lowbat_ms) power_off("low battery");
}

void power_poll(void)
{
    static uint32_t t_pins, t_bat, t_ev;
    uint32_t t = ms_now(), u0 = rt_us_now(), us;
    int confirmed = boot_confirmed(), bus = 0;
    { uint32_t a0 = rt_us_now(), d; sub_step(t); d = rt_us_now() - a0; if (d > pw_sub_us_max) pw_sub_us_max = d; }   /* Vin / Vd / BTSENC / TEMP: every 2 s, in steps (also before confirm, as M1.5) */
    if (confirmed) {
        if (!P.sensed || t - t_pins >= 250u) { t_pins = t; sense_pins(); source_update(); }
        if (!P.sensed || t - t_bat >= 1000u) { t_bat = t; sense_battery(); if (!co) lowbat_step(t); }
        /* [diag, own] automatic start once per session: a source and a pack (charging while off starts it itself); `charger off` keeps it off */
        if (!P.auto_done && !P.mgr_on && !co && P.sensed && (P.dc || P.vbus) && P.bat_type == BAT_PACK) { P.auto_done = 1; manager_on("automatic: source and pack present", PROF_OPERATE); }
        if (P.op == OP_IDLE) bus = sense_usb(t);               /* (the detector between two manager cycles: one transaction a pass) */
        if (!bus) { uint32_t a0 = rt_us_now(), d; mgr_step(t); d = rt_us_now() - a0; if (d > pw_mgr_us_max) pw_mgr_us_max = d; }
        leds(t);
        if (P.ev_due || t - t_ev >= 1000u) { P.ev_due = 0; t_ev = t; ev_power(); }
    } else if (P.ev_due) { P.ev_due = 0; ev_power(); }          /* (before confirm: Vin / Vd after each report, as M1.5) */
    us = rt_us_now() - u0;
    if (us > pw_poll_us_max) pw_poll_us_max = us;
}

/* ---------------------------------------------------------------- console `charger`, status line */
int pw_on_pack(void) { return !P.dc && !P.vbus && P.bat_type != BAT_NONE; }
int pw_describe(char *o, int cap)
{
    char hb[48]; int n;
    static const char *const bat[] = { "none", "low", "pack" }, *const tn[] = { "ok", "cold", "hot", "unfed" };
    hold_text(hb, sizeof hb);
    n = snprintf_(o, cap, "charger: manager=%s state=%s hold=%s fault=%s src=%s dc=%d vbus=%d usbclass=%d%s chg_ok=%d prochot=%d pack=%s an7=%u pack_mv=%u level=%u pct=%u\n",
                  P.mgr_on ? (P.stopping ? "stopping" : "on") : "off", P.mgr_on ? chg_name(P.chg) : "OFF", P.mgr_on ? hb : "-", P.chip_fault ? "chip" : "-",
                  src_name(P.src), P.dc, P.vbus, P.usb_class, P.vbus && !P.usb_done ? "(detecting)" : "", P.chg_ok, P.prochot,
                  bat[P.bat_type < 3 ? P.bat_type : 0], P.an7, P.bat_mv, P.bat_level, P.bat_pct);
    if (P.chip_ok) n += snprintf_(o + n, cap - n, "charger: chip=%02x/%02x status=%04x vbus_mv=%u vbat_mv=%u vsys_mv=%u ichg_ma=%u idchg_ma=%u iin_ma=%s%u ichg_set=%u vchg_set=%u iin_set=%u opt0=%02x%02x inhibit=%d adc=%s\n",
                                  P.id[0], P.id[1], P.chg_status, P.vbus_mv, P.vbat_mv, P.vsys_mv, P.ichg_ma, P.idchg_ma, iin_valid() ? "" : "~", P.iin_ma,
                                  P.ichg_set, P.vchg_set, P.iin_set, P.low_reg[1], P.low_reg[0], P.low_reg[0] & 1, P.adc_fresh ? "fresh" : "not-started");
    else n += snprintf_(o + n, cap - n, "charger: chip=n/a (BQ25703A @6B on RIIC1 %s)\n", P.mgr_on ? "does not answer with id 40/78" : "not read: manager off");
    if (sub_fresh()) n += snprintf_(o + n, cap - n, "charger: temp=%s temp_raw=%u fed=%d vin_mv=%u vin_ok=%d bts=%u ",
                                    tn[P.temp_fault & 3], P.temp, P.temp_fed, pw_vin_mv, P.vin_ok, P.bts);
    else n += snprintf_(o + n, cap - n, "charger: temp=n/a (no fresh sub-CPU report: no charge) ");
    n += snprintf_(o + n, cap - n, "min=%u limit_min=%u profile=%s errs=%u lost=%u led=%d cycles=%u writes=%u denied=%u poll_us_max=%u sub_us_max=%u mgr_us_max=%u\n",
                   P.chg_min, P.limit_min, P.profile == PROF_OFF ? "off" : P.profile == PROF_MID ? "mid" : "operate", P.chip_errs, P.lost_n,
                   (REG16(GPIO_PM(10)) & 0x20u) ? -1 : (int)((REG16(GPIO_P(10)) >> 5) & 1u), pw_cycles, pw_writes, pw_denied, pw_poll_us_max, pw_sub_us_max, pw_mgr_us_max);
    n += snprintf_(o + n, cap - n, "charger: lowbat=%d lowbat_off_s=%u hivolt=%d\n", P.low, pw_lowbat_ms / 1000u, P.hiv);   /* 20261221 */
    if (ev_n) n += snprintf_(o + n, cap - n, "charger: last event: %s", ev[(ev_w + NEV - 1) % NEV].t);
    return n;
}

static int dec(const char *s, unsigned *v) { unsigned r = 0; int k = 0; for (; *s >= '0' && *s <= '9' && k < 6; s++, k++) r = r * 10u + (unsigned)(*s - '0'); if (!k || *s) return -1; *v = r; return 0; }
int pw_console(const char *a, char *o, int cap)
{
    unsigned v;
    o[0] = 0;
    if (!a[0] || streq(a, "status")) return pw_describe(o, cap);
    if (streq(a, "events")) {
        int n = 0;
        for (int i = 0; i < ev_n && n < cap; i++) { int k = (ev_w - ev_n + i + NEV) % NEV; n += snprintf_(o + n, cap - n, "charger: [%u ms] %s\n", ev[k].ms, ev[k].t); }
        if (!ev_n) n = snprintf_(o, cap, "charger: no events");
        return n;
    }
    if (streq(a, "on")) {
        P.auto_done = 1; user_off = 0;
        manager_on("console", co ? PROF_OFF : PROF_OPERATE); return snprintf_(o, cap, "charger: manager on (ICOM's values; it charges when every guard allows)");
    }
    if (streq(a, "off")) {
        P.auto_done = 1; user_off = 1;
        if (!P.mgr_on) return snprintf_(o, cap, "charger: manager already off");
        P.stopping = 1;
        return snprintf_(o, cap, "charger: manager stops: charge inhibited at its next cycle, then the charger is left alone (RAM only; `charger on` or a restart)");
    }
    if (a[0] == 't' && a[1] == 'i' && a[2] == 'c' && a[3] == 'k' && a[4] == ' ' && !dec(a + 5, &v)) {     /* emulation aid: the charge clock v minutes ahead */
        P.tick_extra = (uint16_t)(P.tick_extra + v); P.chg_min = (uint16_t)(P.chg_min + v);
        return snprintf_(o, cap, "charger: charge clock +%u min (min=%u limit_min=%u)", v, P.chg_min, P.limit_min);
    }
    if (a[0] == 'l' && a[1] == 'o' && a[2] == 'w' && a[3] == 'b' && a[4] == 'a' && a[5] == 't' && a[6] == ' ') {   /* 20261221: the low-battery power-off (RAM) */
        if (streq(a + 7, "off")) pw_lowbat_ms = 0;
        else if (streq(a + 7, "on")) pw_lowbat_ms = 30000u;
        else if (!dec(a + 7, &v) && v >= 1 && v <= 600) pw_lowbat_ms = v * 1000u;
        else return snprintf_(o, cap, "usage: charger lowbat on | off | <seconds 1..600>");
        return pw_lowbat_ms ? snprintf_(o, cap, "charger: low-battery power-off after %u s below 6.14 V on the pack alone (RAM)", pw_lowbat_ms / 1000u)
                            : snprintf_(o, cap, "charger: low-battery power-off OFF - warning only (RAM; the pack can be deep-discharged)");
    }
    return snprintf_(o, cap, "usage: charger [status] | events | on | off | tick <min> | lowbat on|off|<s>   (BQ25703A charge manager, ICOM's values)");
}

/* ---------------------------------------------------------------- deep standby */
static void inhibit_now(void)                                   /* power-off: ICOM's "not charging" image, profile off, written at once */
{
    uint8_t id[2];
    if (!P.mgr_on) return;
    if (!boot_confirmed()) { P.mgr_on = 0; return; }            /* (no RIIC before confirm(): nothing was written to the charger yet) */
    if (charging()) chg_state(CHG_IDLE, "power off");
    P.chg = CHG_IDLE; P.profile = PROF_OFF; P.stopping = 0;
    if (!chg_rd(0x2E, id, 2) && id[0] == 0x40 && id[1] == 0x78 && !P.chip_fault) {
        image();
        for (int i = 0; i < NREG; i++) {
            if (P.shadow_ok && P.shadow[i] == P.want[i]) continue;
            if (chg_wr(chg_reg[i], P.want[i]) == I2C_OK) P.shadow[i] = P.want[i]; else break;
        }
    }
    P.mgr_on = 0;
    log_printf("power: charger left inhibited (ChargeOption0 %04x)", P.want[0]);
}

/* 20261225: the wake sources for the deep standby now (3. above): the POWER key; each supply line / BTDET only while it is inactive */
static uint16_t wake_arm(void)
{
    uint16_t w = WAKE_KEY;
    if (user_off) return w;
    sense_pins();
    if (!P.dc) w |= WAKE_DC;
    if (!P.vbus) w |= WAKE_USB;
    if (!P.btdet && (P.dc || P.vbus)) w |= WAKE_PACK;
    return w;
}
static const char *wake_text(uint16_t w)
{
    static char b[32];
    snprintf_(b, sizeof b, "POWER key%s%s%s", (w & WAKE_DC) ? ", DC" : "", (w & WAKE_USB) ? ", USB" : "", (w & WAKE_PACK) ? ", pack" : "");
    return b;
}

/* ---- v08: power off = deep standby (main/diag/m_power.c deep_standby). Order as diag: the log line, (20261218v25) the operating state
 * flushed to the settings store, the receiver stopped the normal way,
 * safe_state (receive path idle, PWRS off, LED off), the charger inhibited (20261216, manager on), the watchdog stopped (it would reset
 * the radio out of standby), the sub-CPU's backlight 0 + standby frame, SCIF3 / touch / LCD off, every port-mode output back to an
 * input (IOKEEP keeps the pins as they are in deep standby; the board's pull-downs hold UPWS / SDPWS / LCD_PWS / PWRS off; the CHARGE
 * LED dark), then DSCTR / DSSSR / DSESR / DSFR and STBCR1 = STBY | DEEP, WFI (stock FUN_20078278). Wake: wake_arm() (20261225). */
int rx_command(uint16_t type, const uint8_t *p, uint16_t n, int *detail);
uint32_t power_off_requests;
static void wdt_stop(void) { REG16(WDT_WTCSR) = 0xA55F; REG16(WDT_WRCSR) = 0x5A1F; }
/* 20261221v85 (owner, field test: a frequency set by the console `freq` or CI-V 05 / 06 was gone after a restart, even 40 s later): the
 * state is a LAZY key (RAM at once, committed 10 min after the first change or at power-off) and only power_off() put + flushed it -
 * the console's `reboot` / `bootmenu` and the API's REBOOT_BL reset without it, so whatever was set since the last commit was lost
 * (a knob change followed by a POWER-key power-off was kept). Now every reset of our own runs this first. */
void state_flush(void)
{
    rec_finish();                                   /* (issue 7) a recording closed first: the rest of its ring, its header */
    if (tx_rx_busy()) { int d1 = 0; tx_command(O705_MSG_TX_ABORT, 0, 0, &d1); }   /* (a commit never runs keyed) */
    app_state_save(eepcfg_lazy_put);
    eepcfg_flush(1000u);
}
static void deep_standby(void)                                  /* (the radio already stopped: safe_state) never returns */
{
    uint16_t d, wake;
    inhibit_now();
    wake = wake_arm();                                          /* (after the charger: the pins as they are now) */
    wdt_stop();
    if (hmi_sub_ok && !sub_link_dead()) { sub_backlight(0); sub_standby(); }
    sub_close();
    if (hmi_lcd_ok) { touch_close(); lcd_stop(); }
    lcd_power(0); hmi_lcd_ok = 0;
    led_set(0);
    for (unsigned n = 1; n <= 11; n++) REG16(GPIO_PM(n)) = REG16(GPIO_PM(n)) | (uint16_t)~REG16(GPIO_PMC(n));     /* port-mode pins only */
    REG8(0xFCFF1802u) = REG8(0xFCFF1802u) & 0x3Fu;
    REG16(0xFCFF1804u) = wake;
    REG16(0xFCFF1806u) = REG16(0xFCFF1806u) & (uint16_t)~WAKE_ALL;
    d = REG16(DSFR); REG16(DSFR) = d & 0x8000u;
    REG8(0xFCFE0020u) = REG8(0xFCFE0020u) | 0x80u;
    REG8(0xFCFE0020u) = REG8(0xFCFE0020u) | 0x40u;
    (void)REG8(0xFCFE0020u);
    for (;;) __asm__ volatile("wfi");
}

/* ---- 20261225: charging while off (4. above) */
#define HOLD_TRANSIENT 0x001Cu                  /* hot, cold, notemp: waiting can clear them (WAIT, stays); the rest of P.hold cannot */
static uint32_t co_cyc0, co_t_end, co_t_key;
static uint8_t co_key;                          /* 0 = the key still down from the power-off (ignored until released), 1 = up, 2 = pressed */
static int co_possible(void)                    /* power_off(): charge while off, or deep standby at once */
{
    if (user_off || !boot_confirmed() || !P.sensed) return 0;
    if (P.bat_type != BAT_PACK || P.chip_fault) return 0;
    if (!P.src && !(P.vbus && !P.usb_done)) return 0;
    if (P.mgr_on && (P.chg == CHG_FULL || P.chg == CHG_TIMEOUT || (P.hold & ~HOLD_TRANSIENT & ~0x0003u))) return 0;
    return 1;
}
static void co_stop(const char *why)
{
    log_printf("power: charging while off ends (%s) - deep standby; wake: %s", why, wake_text(wake_arm()));
    delay_ms(30);
    deep_standby();
}
static void co_restart(void)                    /* POWER pressed: the radio starts - the normal start through the bootloader */
{
    uint16_t d;
    log_printf("power: POWER pressed while charging off - restart into the normal start");
    inhibit_now();
    d = REG16(DSFR); if (d & 0x7FFFu) REG16(DSFR) = d & 0x8000u;      /* (no wake flag left: the next start is a normal one) */
    delay_ms(30);
    safe_state();
    plat_reset();
}
static const char *co_end(void)                 /* why charging while off is over (NULL = go on) */
{
    static char b[64];
    if (!boot_confirmed() || !P.sensed || !P.mgr_on || pw_cycles - co_cyc0 < 2u) return 0;       /* (a decision on the off profile first) */
    if (!P.dc && P.vbus && !P.usb_done) return 0;                       /* (the USB source still being classed) */
    if (!P.src) return (P.dc || P.vbus) ? "no usable supply" : "supply removed";
    if (P.bat_type != BAT_PACK) return "no pack";
    if (P.chg == CHG_FULL) return "pack full";
    if (P.chg == CHG_TIMEOUT) return "time limit";
    if (P.chip_fault) return "charger fault";
    if (P.hold & ~HOLD_TRANSIENT) { char hb[48]; hold_text(hb, sizeof hb); snprintf_(b, sizeof b, "cannot charge: %s", hb); return b; }
    return 0;
}
static void co_step(void)
{
    uint32_t t = ms_now();
    int k = pwrk_pressed();
    const char *why;
    if (co_key == 0) { if (!k) co_key = 1; }
    else if (co_key == 1) { if (k) { co_key = 2; co_t_key = t; } }
    else if (!k) { if (t - co_t_key >= 30u) co_restart(); co_key = 1; }  /* (shorter than 30 ms: a glitch) */
    else if (t - co_t_key >= 2000u) co_stop("POWER held 2 s");
    why = co_end();
    if (!why) { co_t_end = 0; return; }
    if (!co_t_end) co_t_end = t ? t : 1;
    if (t - co_t_end >= (P.chip_fault ? 30000u : 1000u)) co_stop(why);    /* (a chip fault: 30 s of the CHARGE LED's 1 Hz first) */
}
static void charge_off(void)                    /* never returns: deep standby or a restart */
{
    extern uint32_t main_loop_t0;
    co = 1;
    if (hmi_sub_ok && !sub_link_dead()) sub_backlight(0);
    if (hmi_lcd_ok) { touch_close(); lcd_stop(); }
    lcd_power(0); hmi_lcd_ok = 0;
    led_set(0);
    for (unsigned n = 1; n <= 11; n++) {        /* as deep_standby, but the sub-CPU link (TEMP) and the CHARGE LED stay */
        uint16_t keep = n == 5 ? 0x0008u : n == 7 ? 0x0800u : n == 10 ? 0x0020u : 0u;   /* SCTXD P5_3, SCTRG P7_11 (subcpu.c), BATTDS P10_5 */
        REG16(GPIO_PM(n)) = REG16(GPIO_PM(n)) | (uint16_t)(~REG16(GPIO_PMC(n)) & ~keep);
    }
    if (!user_off) {
        if (!P.mgr_on) manager_on("charging while off", PROF_OFF);
        else if (P.profile != PROF_OFF) {
            P.profile = PROF_OFF; P.stopping = 0;
            if (P.chg != CHG_IDLE) chg_state(CHG_IDLE, "radio off: a new charge on ICOM's off profile");
            event("profile off (charging while off)");
        }
        P.auto_done = 1;
    }
    co_cyc0 = pw_cycles; co_t_end = 0; co_key = pwrk_pressed() ? 0 : 1;
    for (;;) {
        rt_passes++;                            /* (the hang detector, tick.c) */
        wdt_feed();
        boot_confirm_poll(ms_now() - main_loop_t0);     /* (a charge-only start: confirm() after 2 s, as the main loop) */
        power_poll();
        co_step();
    }
}
void power_charge_only(void) { charge_off(); }  /* main.c: woken by a supply, not by the key */

void power_off(const char *why)
{
    int d0 = 0, c;
    power_off_requests++;
    { extern volatile uint8_t wdt_quiet; wdt_quiet = 1; }   /* (v21) no late-feed record (tick.c) */
    c = co_possible();
    if (c) log_printf("power: off (%s) - charging while off (source %s): display dark; POWER = start, POWER held 2 s = off", why, src_name(P.src));
    else log_printf("power: off (%s) - deep standby; wake: %s", why, wake_text(wake_arm()));
    delay_ms(30);                                               /* (the console line out first) */
    /* 20261218v25 (owner: "it should remember its state"): the operating state into the settings store before anything is switched
     * off - a transmission given back first (a commit never runs keyed), then the application's state now (app_state_save: even a
     * tune a moment ago), then every change not yet committed, synchronously (eepcfg_flush: bounded, the watchdog fed) */
    state_flush();
    rx_command(O705_MSG_RX_STOP, 0, 0, &d0);
    safe_state();
    if (c) charge_off();
    deep_standby();
}

/* 20261224: may a firmware update run now (rtcore/ota.c, docs/OTA.md)? A supply (DC jack or USB VBUS) = yes; on the pack alone only when
 * the reading is a pack at >= OTA_MIN_PCT and not LOW BATTERY (the bootloader and the installer then write the flash for about a minute:
 * a power-off in the middle leaves firmware-main to be installed again from \recovery.dat). 1 = yes, 0 = no with the reason in why. */
#define OTA_MIN_PCT 50u
int power_ota_ok(char *why, int cap)
{
    if (!P.sensed) { snprintf_(why, cap, "the supply is not known yet"); return 0; }
    if (P.dc || P.vbus) return 1;
    if (P.bat_type != BAT_PACK) { snprintf_(why, cap, "no battery pack and no supply"); return 0; }
    if (P.low || P.bat_pct < OTA_MIN_PCT) { snprintf_(why, cap, "battery %u %% (%u mV): connect the DC supply or charge to %u %% first", P.bat_pct, P.bat_mv, OTA_MIN_PCT); return 0; }
    return 1;
}
