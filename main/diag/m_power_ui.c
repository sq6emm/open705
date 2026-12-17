/* open705 - module POWER: LCD page POWER and the three read-only tests of group m_power (see M_POWER.md).
 * The page has the number after INPUTS but is outside the NEXT PAGE cycle: `power page` shows it, NEXT PAGE leaves it. Rows 1..11 are live (2 Hz), rows 12/13 hold two touch buttons:
 * left = charge manager on/off, right = power off (a second touch within 4 s confirms). */
#include "diag.h"
#include "i2c.h"
#include "lcd.h"
#include "m_power.h"

#define PW_ROWS 11
char pw_text[PW_ROWS][LCD_COLS + 1];        /* what the page shows (read by the emulation tests) */
char pw_btn[LCD_COLS + 1];
int  pw_page_no;
static char shown[PW_ROWS][LCD_COLS + 1], btn_shown[LCD_COLS + 1];
static uint8_t force;
static uint32_t ask_t;

int ui_power_page(void) { return pw_page_no = ui_inputs_page() + 2; }    /* a number of its own (GPS is INPUTS + 1): outside the NEXT PAGE cycle */
int pw_page_shown(void) { return ui_lcd_ok && ui_page == ui_power_page() && pw.state != PW_ST_OFF; }

static void buttons(void)
{
    uint16_t c1 = pw.mgr_on ? RGB(0, 110, 0) : RGB(70, 70, 70), c2 = ask_t ? RGB(200, 0, 0) : RGB(120, 0, 0);
    if (!ui_lcd_ok || ui_hold) return;
    lcd_rect(0, 194, 238, 28, c1); lcd_rect(242, 194, 238, 28, c2);
    lcd_text(2, 12, C_WHITE, c1, pw.mgr_on ? "CHARGE: ON (stop)" : "CHARGE: OFF (start)");
    lcd_text(21, 12, C_WHITE, c2, pw.state == PW_ST_CHARGE_OFF ? "radio off: POWER 2s" : ask_t ? "touch again = OFF" : "POWER OFF");
}

static void fill(void)
{
    static const char *const bat[] = { "none", "low", "pack" };
    char hb[40];
    int r = 0;
#define ROW(...) snprintf_(pw_text[r++], LCD_COLS + 1, __VA_ARGS__)
    ROW("source   %-4s dc=%d usb=%d class=%d%s", pw_src_name(pw.src), pw.dc, pw.vbus, pw.usb_class, pw.vbus && !pw.usb_done ? "?" : "");
    ROW("battery  %u.%02u V AN7 %u %s L%u %u%%", (pw.bat_mv + 5u) / 1000u, ((pw.bat_mv + 5u) % 1000u) / 10u, pw.an7, bat[pw.bat_type], pw.bat_level, pw.bat_pct);
    if (!pw.mgr_on) ROW("charge   manager off (chip untouched)");
    else ROW("charge   %s %u mA %u mV in %u mA", pw_chg_name(pw.chg), pw.ichg_set, pw.vchg_set, pw.iin_set);
    pw_hold_text(hb, sizeof hb);
    ROW("hold     %s  t %u/%u min", hb, pw.chg_min, pw.limit_min);
    if (pw.chip_ok) {
        ROW("charger  %02x/%02x st %04x OK %d PROCHOT %d", pw.id[0], pw.id[1], pw.chg_status, pw.chg_ok, pw.prochot);
        ROW("VBUS %u VBAT %u VSYS %u mV", pw.vbus_mv, pw.vbat_mv, pw.vsys_mv);
        ROW("ICHG %u IDCHG %u IIN %u mA", pw.ichg_ma, pw.idchg_ma, pw.iin_ma);
    } else { ROW("charger  no answer with id 40/78"); ROW("VBUS -"); ROW("ICHG -"); }
    if (pw.sub_ok) ROW("DC in    %u.%02u V  temp raw %u %s", pw.vin_mv / 1000u, (pw.vin_mv % 1000u) / 10u, pw.temp, (pw.hold & PW_H_HOT) ? "HOT" : (pw.hold & PW_H_COLD) ? "COLD" : "ok");
    else ROW("DC in    n/a (no sub-CPU values)");
    ROW("state    %s%s  USB_INT %d", pw.state == PW_ST_CHARGE_OFF ? "RADIO OFF, charging" : "on", pw.low ? "  LOW BATTERY" : "", pw.usb_int);
    ROW("event    %s", pw_last_event);
    ROW("%s", pw.save_on ? "power save: backlight dims when idle" : "");
#undef ROW
    snprintf_(pw_btn, sizeof pw_btn, "%s | %s", pw.mgr_on ? "CHARGE ON" : "CHARGE OFF", ask_t ? "touch again = OFF" : "POWER OFF");
}

static void draw(void)
{
    if (!ui_lcd_ok || ui_hold) return;
    for (int i = 0; i < PW_ROWS; i++) {
        if (!force && streq(shown[i], pw_text[i])) continue;
        lcd_printf(0, 1 + i, i == 2 ? C_YELLOW : C_WHITE, C_BLACK, "%s", pw_text[i]);
        snprintf_(shown[i], sizeof shown[i], "%s", pw_text[i]);
    }
    if (force || !streq(btn_shown, pw_btn)) { buttons(); snprintf_(btn_shown, sizeof btn_shown, "%s", pw_btn); }
    force = 0;
}

void power_page_show(void) { ui_page = ui_power_page(); ui_redraw(); }

int power_page_redraw(void)
{
    if (ui_page != ui_power_page()) return 0;                  /* (the number is this page's alone: NEXT PAGE never lands here) */
    if (!ui_lcd_ok || ui_hold) return 1;
    lcd_printf(0, 0, C_WHITE, RGB(0, 0, 160), "open705 diag %s  POWER", DIAG_VERSION);
    lcd_printf(0, 12, C_WHITE, C_BLACK, ""); lcd_printf(0, 13, C_WHITE, C_BLACK, "");
    lcd_printf(0, 14, C_CYAN, C_BLACK, "POWER: live. POWER key 2 s here = off");
    lcd_rect(0, 240, 238, 32, RGB(0, 0, 160)); lcd_rect(242, 240, 238, 32, RGB(0, 0, 160));
    lcd_text(5, 15, C_WHITE, RGB(0, 0, 160), "RE-RUN ALL"); lcd_text(25, 15, C_WHITE, RGB(0, 0, 160), "NEXT PAGE");
    force = 1; fill(); draw();
    return 1;
}

void power_page_poll(void)
{
    static uint32_t last;
    uint32_t now = ms_now();
    if (ask_t && now - ask_t >= 4000) ask_t = 0;
    if (ui_page != ui_power_page()) return;
    if (now - last < 500) return;
    last = now;
    fill(); draw();
}

int power_page_touch(int x, int y)
{
    if (ui_page != ui_power_page()) return 0;
    if (y < 190 || y >= 236) return 1;
    if (pw.state == PW_ST_CHARGE_OFF) return 1;                 /* radio off: only the POWER key acts */
    if (x < 240) { char a[12]; snprintf_(a, sizeof a, pw.mgr_on ? "charge off" : "charge on"); power_cmd(a); }
    else if (ask_t) { ask_t = 0; power_off("touch", 0); }
    else { ask_t = ms_now(); if (!ask_t) ask_t = 1; }
    fill(); draw();
    return 1;
}

/* ---- tests, group m_power: read-only, part of `run all` ---- */
int t_pwsense(struct tctx *c)
{
    power_refresh(0);
    if (!pw.an7 && pw.btdet) return t_fail(c, "BTVIN (AN7) reads 0 with the pack-detect pin active");
    return t_pass(c, "DC %d VBUS %d BTDET %d CHG_OK %d AN7 %u = %u mV (%s)", pw.dc, pw.vbus, pw.btdet, pw.chg_ok, pw.an7, pw.bat_mv,
                  pw.bat_type == PW_BAT_PACK ? "pack" : pw.bat_type == PW_BAT_LOW ? "low" : "no pack");
}

int t_pwchip(struct tctx *c)
{
    uint8_t id[2] = { 0, 0 }, st[2] = { 0, 0 }, adc[8];
    int r;
    i2c_open(1);
    r = i2c_read(1, 0x6B, 0x2E, 1, id, 2);
    if (!r) r = i2c_read(1, 0x6B, 0x20, 1, st, 2);
    if (!r) r = i2c_read(1, 0x6B, 0x26, 1, adc, 8);
    i2c_close(1);
    if (r) return t_fail(c, "BQ25703A @6B: %s", i2c_err(r));
    if (id[0] != 0x40 || id[1] != 0x78) return t_fail(c, "id %02x/%02x, expected 40/78", id[0], id[1]);
    return t_pass(c, "id 40/78 status %02x%02x VBUS %u VBAT %u mV", st[1], st[0], adc[1] ? 3200u + 64u * adc[1] : 0u, adc[6] ? 2880u + 64u * adc[6] : 0u);
}

int t_pwusbint(struct tctx *c)
{
    uint8_t s1 = 0;
    int r;
    power_refresh(0);
    i2c_open(1); r = i2c_read(1, 0x35, 0x03, 1, &s1, 1); i2c_close(1);
    if (r) return t_fail(c, "MAX14656 @35: %s", i2c_err(r));
    return t_pass(c, "USB_INT (P5_10) %s, STATUS_1 %02x, /VBUS %s", pw.usb_int ? "high = idle" : "low = pending", s1, pw.vbus ? "present" : "absent");
}
