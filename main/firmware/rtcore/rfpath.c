/* open705 product firmware - the RECEIVE path of the RF and PA units (band-pass / low-pass filters, latching relays,
 * pre-amplifier, attenuator, the tuned-filter D/A words) for every row of the stock band table: the RT-core port of the receive
 * parts of main/diag/rf_path.c (milestone M1.2), whose description, sources and confidence hold unchanged (main/diag/RF_PATH.md). Left
 * out here: the console (`band` / `bpf` / `lpf` / ...), the band-pass / low-pass overrides, the loan to the transmit module
 * and the save / restore of the time-signal module. Data (band rows, relay timing) are the re-derived stock values (owner
 * decision D2); no ICOM code runs.
 *
 * Receive only: every frame goes through rfb_rx_rf() / rfb_rx_pa() of main/drivers/rf_bus.c, which refuse TXIFS, HFTXFS and the HTX
 * set coil whatever was computed here; DMSTB is held high (MAIN DAC never selected) while RESL is high; the PA DAC IC131 gets
 * the stock receive words only (set-up, zero, VUT1V / VUT2V / TRAPV; FIDV / DIDV only ever 0). While the path is up it holds
 * one PWRS reference (rails_get). */
#include "rt.h"
#include "rails.h"
#include "rf_bus.h"
#include "drvenv/diag.h"
#include "rfpath.h"
#include "../../../sub/subfw/ifplan.h"      /* 20261219v13: TRAPV (the IF notch Q371, SM p.76) over the IF of the plan */

#define B_RX   0xE000u                  /* P3_13 RXS, P3_14 VRXS, P3_15 URXS */
#define B_DPSTB 0x0040u                 /* P6_6: select of IC131 (PA unit BH2226: FIDV DIDV VUT1V VUT2V TRAPV), low = selected */
enum { DA_VUT1V = 3, DA_VUT2V = 4, DA_TRAPV = 5 };
#define NROW   29
#define ROW_VU 25                       /* first row on the V/UHF path (stock: band index > 0x18) */
#define ROW_U  28

/* One row per row of the stock band table 0x20307A9C (0x18 bytes each), reduced to what receive sends:
 * lo = +0 (lower edge, Hz); lpf = bit number of +8 (0 = none); pin = +9 bits 4 (HF_VU relay: 1 = HF),
 * 1 (VRXS), 0 (URXS); rf1 = +0x11; rf2 = +0x10; rf2a = rf2 with bit 6 from +0x0F (attenuator on);
 * rf3 = +0x0E low 6 bits | +0x0C << 7 | +0x0D << 6; rf4 = +0x0B; pa0 = +0x13. */
static const struct row { uint32_t lo; uint8_t lpf, pin, rf1, rf2, rf2a, rf3, rf4, pa0; } rows[NROW] = {
    {     30000u, 1, 0x10, 0x0E, 0x54, 0x14, 0x48, 0x32, 0x40 },   /*  0 */
    {   1600000u, 1, 0x10, 0x46, 0x4C, 0x0C, 0x48, 0x32, 0x40 },   /*  1 */
    {   2000000u, 2, 0x10, 0x2A, 0x4C, 0x0C, 0x48, 0x32, 0x40 },   /*  2 */
    {   3400000u, 2, 0x10, 0x62, 0x4C, 0x0C, 0x48, 0x32, 0x40 },   /*  3 */
    {   4700000u, 3, 0x10, 0x62, 0x4C, 0x0C, 0x48, 0x32, 0x40 },   /*  4 */
    {   6000000u, 3, 0x10, 0x62, 0x4C, 0x0C, 0x48, 0x32, 0x40 },   /*  5 */
    {   6900000u, 3, 0x10, 0x1C, 0x4C, 0x0C, 0x48, 0x32, 0x40 },   /*  6 */
    {   7300001u, 4, 0x10, 0x1C, 0x4C, 0x0C, 0x48, 0x32, 0x40 },   /*  7 */
    {   8000000u, 4, 0x10, 0x1C, 0x4C, 0x0C, 0x48, 0x32, 0x40 },   /*  8 */
    {  11000000u, 4, 0x10, 0x1C, 0x4C, 0x0C, 0x48, 0x32, 0x40 },   /*  9 */
    {  13900000u, 4, 0x10, 0x54, 0x4C, 0x0C, 0x48, 0x32, 0x40 },   /* 10 */
    {  14350001u, 5, 0x10, 0x54, 0x4C, 0x0C, 0x48, 0x32, 0x40 },   /* 11 */
    {  15000000u, 5, 0x10, 0x54, 0x4C, 0x0C, 0x48, 0x32, 0x40 },   /* 12 */
    {  20000000u, 5, 0x10, 0x54, 0x4C, 0x0C, 0x48, 0x32, 0x40 },   /* 13 */
    {  20900000u, 5, 0x10, 0x38, 0x4C, 0x0C, 0x48, 0x32, 0x40 },   /* 14 */
    {  21450001u, 6, 0x10, 0x38, 0x4C, 0x0C, 0x48, 0x32, 0x40 },   /* 15 */
    {  22000000u, 6, 0x10, 0x38, 0x4C, 0x0C, 0x48, 0x32, 0x40 },   /* 16 */
    {  25000000u, 6, 0x10, 0x38, 0x4C, 0x0C, 0xA1, 0x51, 0x40 },   /* 17 */
    {  26000000u, 6, 0x10, 0x38, 0x4C, 0x0C, 0xA1, 0x51, 0x40 },   /* 18 */
    {  30000000u, 6, 0x10, 0x38, 0x4C, 0x0C, 0x21, 0x51, 0x40 },   /* 19 */
    {  33000000u, 7, 0x10, 0x38, 0x4C, 0x0C, 0x21, 0x51, 0x40 },   /* 20 */
    {  40000000u, 7, 0x10, 0xF0, 0x62, 0x22, 0x21, 0x41, 0x40 },   /* 21 */
    {  45000000u, 7, 0x10, 0xF0, 0x62, 0x22, 0x21, 0x41, 0x40 },   /* 22 */
    {  50000000u, 7, 0x10, 0xF0, 0x62, 0x22, 0x91, 0x41, 0x40 },   /* 23 */
    {  60000000u, 7, 0x10, 0xF0, 0x61, 0x21, 0x91, 0x41, 0x40 },   /* 24 */
    {  74800000u, 0, 0x02, 0xF0, 0x21, 0x21, 0x14, 0x4A, 0x80 },   /* 25 */
    { 108000000u, 0, 0x02, 0xF0, 0x21, 0x21, 0x14, 0x4A, 0x40 },   /* 26 */
    { 137000000u, 0, 0x02, 0xF0, 0x21, 0x21, 0x14, 0x4A, 0x40 },   /* 27 */
    { 400000000u, 0, 0x01, 0xF0, 0x21, 0x21, 0x12, 0x7A, 0x20 },   /* 28 */
};
#define TOP_HZ 470000000u               /* upper edge of row 28 (not in the table: the radio's coverage) */


static struct {
    uint8_t on;                         /* outputs enabled, one PWRS reference held */
    int8_t row, bpf;                    /* -1 = no band selected / the band's own filter; bpf = row to take the select bits from */
    uint8_t pre, att, pa_set;           /* pa_set: `preamp` / `att` typed while no band is selected */
    uint8_t rf[5], pa0;                 /* what the chains hold (PA bytes 1, 2 are zero between pulses) */
    uint8_t lpf, hfvu;                  /* relay positions: low-pass 1..7 or 0; 1 = HF, 0 = V/UHF */
    uint8_t pins;                       /* bit 0 RXS, 1 VRXS, 2 URXS */
    uint32_t hz;                        /* frequency of the selection (`band <MHz>`; `band <row>`: the row's lower edge), 0 = none */
    uint8_t dac[3], dac_set, dac_force;            /* VUT1V, VUT2V, TRAPV as IC131 holds them; dac_set: written since the path came up */
    uint8_t lent, own_lpf, own_hfvu;    /* the path is with the transmit module; relay positions of the selection to come back to */
    char pulses[72];                    /* coil pulses of the last command */
} st = { .row = -1, .bpf = -1 };
static uint8_t last_lpf, last_hfvu, last_known;
static char perr[80];

const char *rfp_error(void) { return perr; }
int rfp_active(void) { return st.on; }

static void fail(const char *what)
{
    snprintf_(perr, sizeof perr, "%s: %s", what, rfb_error());
}

/* 20261222v95 (owner-approved RECEIVE-ONLY experiment on the 4 m front end): a RAM-only override of the receive words of the CURRENT HF row
 * (console `rf ovr`, below). Only words that some HF row of the stock table already uses in that field are accepted, the low-pass is 1..7,
 * the PA / drive words are not touched. Cleared by a row change, TX enable, `rf ovr off`, a reboot. Never while TX is enabled or keyed. */
static struct { uint8_t on, row, lpf, rf1, rf2, rf2a, rf3, rf4; } ovr;

/* ---- frames from the selection ---- */
static void compose(uint8_t rf[5], uint8_t *pa0)
{
    const struct row *r = st.row >= 0 ? &rows[st.row] : 0;
    int hf = st.row < ROW_VU;
    memset(rf, 0, 5); *pa0 = 0;
    if (r) { rf[1] = r->rf1; rf[2] = (st.att && hf) ? r->rf2a : r->rf2; rf[3] = r->rf3; rf[4] = r->rf4; *pa0 = r->pa0; }
    if (r && ovr.on && ovr.row == st.row) { rf[1] = ovr.rf1; rf[2] = (st.att && hf) ? ovr.rf2a : ovr.rf2; rf[3] = ovr.rf3; rf[4] = ovr.rf4; }
    if (r || st.pa_set) {               /* stock FUN_2011f78c, table 0x2030C088 */
        if (hf) {
            rf[0] = (uint8_t)((st.pre == 1 ? 0xC0u : st.pre == 2 ? 0xA0u : 0u) | (st.att ? 0x10u : 0u));    /* HPREONS + HPRE1S / HPRE2S, HATONS */
            rf[1] |= st.pre ? 0u : 1u;                                                                      /* HPREOFS */
        } else {
            rf[0] = 0x10; rf[1] |= 1;                                                                       /* HATONS always, HPREOFS */
            if (st.pre) *pa0 |= st.row >= ROW_U ? 0x08u : 0x10u;                                            /* UPRES / VPRES */
        }
    }
}

/* ---- receive D/A words: IC131 on the PA unit (stock FUN_2011f58c set-up, FUN_2011f398 zero, FUN_200d3c7c values) ----
 * One BH2226 word = 12 bits while DPSTB is low: address A0..A3 (LSB first), then D7..D0 (stock encoder FUN_2011ec88).
 * Only what the stock firmware sends in RECEIVE is let through: address 9 / 12 / 15 = the set-up words `009 FFC FFF`,
 * 0 for any channel, a value for channels 3..5 (VUT1V, VUT2V, TRAPV). FIDV / DIDV (channels 1, 2: PA bias) stay 0. */
static int dac131(unsigned addr, unsigned val)
{
    uint8_t w[2] = { (uint8_t)(addr & 0x0Fu), 0 };
    int r;
    if (!rfb_outputs_are_on()) return RFB_E_STATE;
    if (val && !(addr >= DA_VUT1V && addr <= DA_TRAPV) && !((addr == 12u || addr == 15u) && val == 255u)) return RFB_E_DENIED;
    for (int i = 0; i < 8; i++) if (val >> (7 - i) & 1u) w[(4 + i) >> 3] |= (uint8_t)(1u << ((4 + i) & 7));
    REG32(GPIO_PSR(6)) = (uint32_t)B_DPSTB << 16;
    delay_us(2);
    r = rfb_bits(w, 12);
    REG32(GPIO_PSR(6)) = ((uint32_t)B_DPSTB << 16) | B_DPSTB;
    delay_us(2);
    return r;
}
static int dac131_init(void)            /* path up: set-up words, then every channel 0 (as stock at power-on) */
{
    static const uint8_t su[3][2] = { { 9, 0 }, { 12, 255 }, { 15, 255 } };
    int r = RFB_OK;
    for (int i = 0; i < 3 && r == RFB_OK; i++) r = dac131(su[i][0], su[i][1]);
    for (unsigned ch = 1; ch <= 8u && r == RFB_OK; ch++) r = dac131(ch, 0);
    memset(st.dac, 0, sizeof st.dac); st.dac_set = 0;
    return r;
}
/* stock FUN_20126ec0: piecewise-linear interpolation over n points, extrapolating outside (as m_tx.c itp() with lo = hi = 0) */
static unsigned rx_itp(unsigned x, const uint16_t *xs, const uint8_t *c, int first, int step, int n)
{
    int i = 0, x0, dx, y0, dy, v;
    unsigned d;
    while (i < n && x >= xs[i]) i++;
    if (i == n) i = n - 1; else if (i == 0) i = 1;
    x0 = xs[i - 1]; dx = (xs[i] - xs[i - 1]) & 0xFFFF; y0 = c[first + step * (i - 1)]; dy = c[first + step * i] - y0;
    if (dx == 0) return (unsigned)y0;
    while ((int)x < x0) { x0 -= dx; y0 -= dy; }
    d = (x - (unsigned)x0) & 0xFFFFu;
    v = dy < 0 ? y0 - (int)(((unsigned)(-dy) & 0xFFFFu) * d / (unsigned)dx) : y0 + (int)(((unsigned)dy & 0xFFFFu) * d / (unsigned)dx);
    return (unsigned)(v < 0 ? 0 : v) & 0xFFu;
}
/* the receive values of FUN_200d3c7c from the stock default calibration block: VUT1V / VUT2V on the V/UHF rows (+0x17A.. five
 * VHF points, VUT2V parked at 255 below 108 MHz; +0x184.. three UHF points), 255 / 255 elsewhere; TRAPV on rows 17-18 and
 * 23-24 (+0x18A..0x18C over the position of the IF in its window: stock 1 MHz - f mod 1 MHz = IF - 38.35 MHz), else 255 */
static void rx_dac_vals(uint32_t hz, uint8_t v[3])
{
    static const uint16_t ax_v[5] = { 1147, 1376, 1651, 2230, 3048 }, ax_u[3] = { 6106, 6637, 7168 }, ax_t[3] = { 0, 31250, 62500 };   /* Hz >> 16 */
    const uint8_t *c = cal_get();           /* this radio's block (read only), the stock defaults when the EEPROM gives none */
    unsigned f16 = hz >> 16;
    v[0] = v[1] = v[2] = 255;
    if (hz >= rows[ROW_U].lo) { v[0] = (uint8_t)rx_itp(f16, ax_u, c, 0x184, 2, 3); v[1] = (uint8_t)rx_itp(f16, ax_u, c, 0x185, 2, 3); }
    else if (hz >= rows[ROW_VU].lo) {
        v[0] = (uint8_t)rx_itp(f16, ax_v, c, 0x17A, 2, 5);
        if (hz >= 0x066FF300u) v[1] = (uint8_t)rx_itp(f16, ax_v + 2, c, 0x17F, 2, 3);
    }
    if ((hz >= rows[17].lo && hz < rows[19].lo) || (hz >= rows[23].lo && hz < rows[25].lo))
        v[2] = (uint8_t)rx_itp(((ifp_if(hz, rx_if_plan()) - IFP_IF_LOW) & 0xFFFFFu) >> 4, ax_t, c, 0x18C, -1, 3);   /* IF - 38.35 MHz (stock: 1 MHz - f mod 1 MHz) */
}
static int rx_dac(int force)            /* the values of the selection; a word only when the value changes (force: all three, after a loan) */
{
    uint8_t v[3];
    int r = RFB_OK;
    if (!st.hz) return RFB_OK;                                  /* no band selected: the channels stay 0 */
    rx_dac_vals(st.hz, v);
    for (int k = 0; k < 3 && r == RFB_OK; k++)
        if (force || !st.dac_set || v[k] != st.dac[k]) { r = dac131((unsigned)(DA_VUT1V + k), v[k]); if (r == RFB_OK) st.dac[k] = v[k]; }
    if (r == RFB_OK) st.dac_set = 1;
    return r;
}

/* ---- pins ---- */
static int pins_set(unsigned want)      /* bit 0 RXS, 1 VRXS, 2 URXS; three writes in the stock order, each read back */
{
    int r = 0;
    REG16(GPIO_PBDC(3)) = REG16(GPIO_PBDC(3)) | B_RX;
    for (int i = 0; i < 3; i++) {
        uint16_t m = (uint16_t)(0x2000u << i), w = (want >> i & 1) ? m : 0, lat, pin;
        REG32(GPIO_PSR(3)) = ((uint32_t)m << 16) | w;
        delay_us(5);
        lat = REG16(GPIO_P(3)) & m; pin = REG16(GPIO_PPR(3)) & m;
        if (lat != w || (pin != w && (rfb_rb || pin)) || (REG16(GPIO_PM(3)) & m)) {
            if (!r) snprintf_(perr, sizeof perr, "%s (P3_%d) driven %d reads %d (latch %d)", i == 0 ? "RXS" : i == 1 ? "VRXS" : "URXS", 13 + i, w != 0, pin != 0, lat != 0);
            r = -1;
        }
    }
    REG16(GPIO_PBDC(3)) = REG16(GPIO_PBDC(3)) & (uint16_t)~B_RX;
    if (!r) st.pins = (uint8_t)want;
    return r;
}

/* ---- relays ---- */
static void coil(uint8_t f[3], int relay, int set)       /* relay 1..7 = L1..L7 (set = in circuit); 9 = HF_VU (set = HF) */
{
    if (relay == 9) { f[0] |= set ? 0x04u : 0x02u; return; }
    if (relay <= 4) f[2] |= (uint8_t)((set ? 0x80u : 0x40u) >> (2 * (relay - 1)));
    else f[1] |= (uint8_t)((set ? 0x80u : 0x40u) >> (2 * (relay - 5)));
}

static uint32_t us_since(uint32_t c0) { return (ccnt_read() - c0) / (CPU_HZ / 1000000u); }
static void wait_until(uint32_t c0, uint32_t us) { while (us_since(c0) < us) delay_us(us - us_since(c0) > 200u ? 100u : 20u); }

#define T_SET   4000u                   /* stock: 8 ticks of 0.5 ms between "old out" and "new in" */
#define T_LPF  11500u                   /* stock: coil off once its counter exceeds 0x16 = 23 ticks */
#define T_HFVU 31500u                   /* stock: 0x3E = 63 ticks */
static int relays(int lpf, int hfvu)
{
    int rst = (st.lpf && st.lpf != lpf) ? st.lpf : 0, set = (lpf && lpf != st.lpf) ? lpf : 0, hv = hfvu != st.hfvu;
    uint8_t f[3];
    uint32_t c0, t_set = 0;
    int r = RFB_OK, n = 0;
    st.pulses[0] = 0;
    if (!rst && !set && !hv) return 0;
    /* times count from the strobe that energises a coil; the frame that releases it takes its own time on
     * top (72 pin writes), so a pulse is never shorter than the stock figure */
    c0 = ccnt_read();
    if (rst || hv) {
        f[0] = st.pa0; f[1] = f[2] = 0;
        if (hv) coil(f, 9, hfvu);
        if (rst) coil(f, rst, 0);
        r = rfb_rx_pa(f);
        c0 = ccnt_read();
    }
    if (r == RFB_OK && set) {
        wait_until(c0, T_SET);
        f[0] = st.pa0; f[1] = f[2] = 0;
        if (hv) coil(f, 9, hfvu);
        if (rst) coil(f, rst, 0);
        coil(f, set, 1);
        r = rfb_rx_pa(f);
        t_set = us_since(c0);
    }
    if (r == RFB_OK && rst) {                                   /* old relay's reset coil off */
        wait_until(c0, T_LPF);
        f[0] = st.pa0; f[1] = f[2] = 0;
        if (hv) coil(f, 9, hfvu);
        if (set) coil(f, set, 1);
        r = rfb_rx_pa(f);
        n += snprintf_(st.pulses + n, (int)sizeof st.pulses - n, "L%dRS %u.%u ms ", rst, us_since(c0) / 1000u, us_since(c0) / 100u % 10u);
    }
    if (r == RFB_OK && set) {                                   /* new relay's set coil off */
        wait_until(c0, t_set + T_LPF);
        f[0] = st.pa0; f[1] = f[2] = 0;
        if (hv) coil(f, 9, hfvu);
        r = rfb_rx_pa(f);
        n += snprintf_(st.pulses + n, (int)sizeof st.pulses - n, "L%dSS %u.%u ms ", set, (us_since(c0) - t_set) / 1000u, (us_since(c0) - t_set) / 100u % 10u);
    }
    if (r == RFB_OK && hv) {
        wait_until(c0, T_HFVU);
        f[0] = st.pa0; f[1] = f[2] = 0;
        r = rfb_rx_pa(f);
        n += snprintf_(st.pulses + n, (int)sizeof st.pulses - n, "HF_VU%s %u.%u ms", hfvu ? "SS" : "RS", us_since(c0) / 1000u, us_since(c0) / 100u % 10u);
    }
    if (r != RFB_OK) {                                          /* a line failed with a coil possibly on: the caller drops RESL = every output off */
        fail("relay pulse");
        return -1;
    }
    st.lpf = (uint8_t)lpf; st.hfvu = (uint8_t)hfvu;
    last_lpf = st.lpf; last_hfvu = st.hfvu; last_known = 1;
    return 0;
}

/* ---- path up / down ---- */
static void drop(void)                  /* pins and state to idle; no frame */
{
    REG32(GPIO_PSR(3)) = (uint32_t)B_RX << 16;
    rfb_outputs_off();
    rfb_close();
    st.pins = 0;
    memset(st.rf, 0, 5); st.pa0 = 0;
    st.row = -1; st.bpf = -1; st.pre = st.att = st.pa_set = 0;
    st.hz = 0; memset(st.dac, 0, sizeof st.dac); st.dac_set = 0;  /* (RESL low = both DACs in reset) */
}

static int up(void)
{
    static const uint8_t pa_rst[3] = { 0x02, 0x55, 0x55 }, z3[3] = { 0, 0, 0 };
    int r;
    perr[0] = 0;
    if (st.on) {
        if (rfb_reopen() == RFB_OK) return 0;
        fail("receive path");                                   /* somebody changed the pins under us: back to idle */
        drop(); st.on = 0; rails_put();
        return -1;
    }
    if (!rails_get()) { snprintf_(perr, sizeof perr, "PWRS refused by the rail interlock (SCTXS not low?)"); return -1; }
    r = rfb_open();
    if (r == RFB_OK) r = rfb_idle();                            /* 1: both chains zero, RESL low */
    if (r == RFB_OK) r = rfb_outputs_on();                      /* 2 */
    if (r == RFB_OK) {                                          /* 3: every relay reset coil for 30 ms */
        uint32_t c0 = ccnt_read();
        r = rfb_rx_pa(pa_rst);
        wait_until(c0, 30000u);
        if (rfb_rx_pa(z3) != RFB_OK && r == RFB_OK) r = RFB_E_LINE;
    }
    if (r == RFB_OK) r = dac131_init();                         /* IC131: set-up words, all channels 0 */
    if (r != RFB_OK) {
        fail("receive path not enabled");
        drop(); rails_put();
        return -1;
    }
    st.on = 1; st.lpf = 0; st.hfvu = 0;                         /* every relay reset: no low-pass filter, HF_VU on the V/UHF side */
    last_lpf = 0; last_hfvu = 0; last_known = 1;
    memset(st.rf, 0, 5); st.pa0 = 0;
    return 0;
}

static int apply(int lpf, int hfvu, unsigned pins)
{
    uint8_t rf[5], pa[3] = { 0, 0, 0 };
    int r = RFB_OK;
    compose(rf, &pa[0]);
    if (pins_set(pins)) goto bad;
    if (memcmp(rf, st.rf, 5)) { r = rfb_rx_rf(rf); if (r == RFB_OK) memcpy(st.rf, rf, 5); }
    if (r == RFB_OK && pa[0] != st.pa0) { r = rfb_rx_pa(pa); if (r == RFB_OK) st.pa0 = pa[0]; }
    if (r == RFB_OK) r = rx_dac(st.dac_force);                  /* VUT1V / VUT2V / TRAPV: stock sends them right after the frames */
    st.dac_force = 0;
    if (r != RFB_OK) { fail("frame"); goto bad; }
    if (relays(lpf, hfvu)) goto bad;
    rfb_close();
    return 0;
bad:
    drop(); st.on = 0; rails_put();
    log_printf("rf path: FAILED (%s) - RESL low, selects released, PWRS reference given back", perr);
    return -1;
}

int rfp_off(void)                        /* 0 = was already idle, 1 = switched off */
{
    static const uint8_t z5[5] = { 0, 0, 0, 0, 0 }, z3[3] = { 0, 0, 0 };
    if (!st.on) return 0;
    st.lent = 0;
    REG32(GPIO_PSR(3)) = (uint32_t)B_RX << 16;                  /* RXS / VRXS / URXS low */
    if (rfb_reopen() == RFB_OK) { rfb_rx_rf(z5); rfb_rx_pa(z3); }
    drop();
    st.on = 0;
    rails_put();
    log_printf("rf path: off (chains zero, RESL low, DAC selects released, RXS/VRXS/URXS low)");
    return 1;
}

int rfp_row(void) { return st.on ? st.row : -1; }
int rfp_preamp(void) { return st.on ? st.pre : 0; }
int rfp_att(void) { return st.on ? st.att : 0; }
static int set_pre(int k) { if (up()) return -1; st.pre = (uint8_t)k; st.pa_set = 1; return apply(st.lpf, st.hfvu, st.pins); }
static int set_att(int k) { if (up()) return -1; st.att = (uint8_t)k; st.pa_set = 1; return apply(st.lpf, st.hfvu, st.pins); }
/* module RADIO: pre-amplifier / attenuator of the path that is up (as `preamp` / `att`, without console lines); the IF-DSP's
 * RX total gain (word 27) follows the pre-amplifier as with `preamp`. 0 ok, -1 = path not up / lent / failed (rfp_error) */
int rfp_set_preamp(int k)
{
    int r;
    if (k < 0 || k > 2 || !st.on || st.lent) return -1;
    r = set_pre(k);
    /* (the IF-DSP's RX total gain, word 27, follows in rx.c) */
    return r;
}
int rfp_set_att(int on) { return !st.on || st.lent ? -1 : set_att(on != 0); }

void rfp_fault_reset(void)               /* safe_state(): pins only, the rails are dropped by the caller */
{
    REG32(GPIO_PSR(3)) = (uint32_t)B_RX << 16;
    rfb_outputs_off();
    st.lent = 0;
    st.on = 0; st.pins = 0; st.row = -1; st.bpf = -1; st.pre = st.att = st.pa_set = 0;
    memset(st.rf, 0, 5); st.pa0 = 0;
    st.hz = 0; memset(st.dac, 0, sizeof st.dac); st.dac_set = st.dac_force = 0;
}

int rfp_row_of(uint32_t hz)
{
    int i = 0;
    while (i + 1 < NROW && rows[i + 1].lo <= hz) i++;
    return i;
}

static int band_hz(int row, uint32_t hz)  /* the stock receive frames of one row, pre-amplifier and attenuator off; hz = the frequency inside it */
{
    const struct row *r;
    if (row < 0 || row >= NROW) return -1;
    if (up()) return -1;
    r = &rows[row];
    ovr.on = 0;                                                 /* 20261222v95: a row selection is the stock one */
    st.row = (int8_t)row; st.bpf = -1; st.pre = st.att = st.pa_set = 0;
    st.hz = hz;
    return apply(r->lpf, (r->pin & 0x10) != 0, 1u | (r->pin & 2u) | ((r->pin & 1u) << 2));
}

/* ---- 20261222v95: `rf ovr` (RAM only, receive only) ---- */
int tx_enabled(void); int tx_rx_busy(void);
static int ovr_apply(int lpf)
{
    const struct row *r = &rows[st.row];
    if (up()) return -1;
    return apply(lpf, (r->pin & 0x10) != 0, 1u | (r->pin & 2u) | ((r->pin & 1u) << 2));
}
void rfp_ovr_clear(void)                /* TX enable, `rf ovr off`: the row's stock words and low-pass again */
{
    if (!ovr.on) return;
    ovr.on = 0;
    if (st.on && !st.lent && st.row >= 0 && st.row < ROW_VU) ovr_apply(rows[st.row].lpf);
    log_printf("rf: override cleared, row %d stock words", st.row);
}
static int hexw(const char **p, unsigned *v)
{
    const char *s = *p; unsigned x = 0, n = 0;
    while (*s == ' ') s++;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
    for (; (*s >= '0' && *s <= '9') || (*s >= 'a' && *s <= 'f') || (*s >= 'A' && *s <= 'F'); s++, n++) x = x * 16 + (unsigned)(*s <= '9' ? *s - '0' : (*s | 0x20) - 'a' + 10);
    if (!n || n > 2 || (*s && *s != ' ')) return -1;
    *v = x; *p = s; return 0;
}
static int known(int field, unsigned v)  /* v is the value of this field in some HF row of the stock table */
{
    for (int i = 0; i < ROW_VU; i++) {
        unsigned w = field == 1 ? rows[i].rf1 : field == 2 ? rows[i].rf2 : field == 3 ? rows[i].rf2a : field == 4 ? rows[i].rf3 : rows[i].rf4;
        if (w == v) return 1;
    }
    return 0;
}
int rfp_ovr_console(const char *a, char *o, int cap)
{
    unsigned w[6]; int n = 0;
    while (*a == ' ') a++;
    if (!*a) {
        if (ovr.on) return snprintf_(o, cap, "rf: override ON for row %d: lpf L%u rf1 %02x rf2 %02x rf2a %02x rf3 %02x rf4 %02x (stock row: lpf L%u rf1 %02x rf2 %02x rf2a %02x rf3 %02x rf4 %02x)", ovr.row, ovr.lpf, ovr.rf1, ovr.rf2, ovr.rf2a, ovr.rf3, ovr.rf4,
                                      rows[ovr.row].lpf, rows[ovr.row].rf1, rows[ovr.row].rf2, rows[ovr.row].rf2a, rows[ovr.row].rf3, rows[ovr.row].rf4);
        return snprintf_(o, cap, "rf: no override (row %d); usage: rf ovr off | row <0..24> | lpf <1..7> | <lpf> <rf1> <rf2> <rf2a> <rf3> <rf4> (hex words of the stock HF rows; RAM only, receive only)", st.on ? st.row : -1);
    }
    if (a[0] != 'o' || a[1] != 'v' || a[2] != 'r' || (a[3] && a[3] != ' ')) return snprintf_(o, cap, "rf: usage: rf ovr [off | row <0..24> | lpf <1..7> | <lpf> <rf1> <rf2> <rf2a> <rf3> <rf4>]");
    a += 3; while (*a == ' ') a++;
    if (!*a) return rfp_ovr_console("", o, cap);
    if (a[0] == 'o' && a[1] == 'f' && a[2] == 'f') { rfp_ovr_clear(); return snprintf_(o, cap, "rf: override off"); }
    if (tx_enabled()) return snprintf_(o, cap, "rf: override refused: TX is enabled (tx enable off first; receive only)");
    if (tx_rx_busy()) return snprintf_(o, cap, "rf: override refused: the transmitter holds the path");
    if (!st.on || st.lent || st.row < 0 || st.row >= ROW_VU) return snprintf_(o, cap, "rf: override refused: no HF receive row selected (row %d)", st.on ? st.row : -1);
    {
        const struct row *r = &rows[st.row];
        unsigned lpf = r->lpf, rf1 = r->rf1, rf2 = r->rf2, rf2a = r->rf2a, rf3 = r->rf3, rf4 = r->rf4;
        if (a[0] == 'r' && a[1] == 'o' && a[2] == 'w') {
            unsigned k = 0; const char *p = a + 3; int d = 0;
            while (*p == ' ') p++;
            for (; *p >= '0' && *p <= '9'; p++, d++) k = k * 10 + (unsigned)(*p - '0');
            if (!d || *p || k >= ROW_VU) return snprintf_(o, cap, "rf: usage: rf ovr row <0..24>");
            lpf = rows[k].lpf; rf1 = rows[k].rf1; rf2 = rows[k].rf2; rf2a = rows[k].rf2a; rf3 = rows[k].rf3; rf4 = rows[k].rf4;
        } else if (a[0] == 'l' && a[1] == 'p' && a[2] == 'f') {
            const char *p = a + 3; if (hexw(&p, &lpf)) return snprintf_(o, cap, "rf: usage: rf ovr lpf <1..7>");
            if (lpf < 1 || lpf > 7) return snprintf_(o, cap, "rf: lpf 1..7 only");
        } else {
            const char *p = a;
            while (n < 6 && !hexw(&p, &w[n])) n++;
            if (n != 6) return snprintf_(o, cap, "rf: usage: rf ovr <lpf> <rf1> <rf2> <rf2a> <rf3> <rf4> (six hex words)");
            lpf = w[0]; rf1 = w[1]; rf2 = w[2]; rf2a = w[3]; rf3 = w[4]; rf4 = w[5];
            if (lpf < 1 || lpf > 7) return snprintf_(o, cap, "rf: lpf 1..7 only");
            if (!known(1, rf1) || !known(2, rf2) || !known(3, rf2a) || !known(4, rf3) || !known(5, rf4)) return snprintf_(o, cap, "rf: refused: a word that no HF row of the stock table uses in that field");
        }
        ovr.row = (uint8_t)st.row; ovr.lpf = (uint8_t)lpf; ovr.rf1 = (uint8_t)rf1; ovr.rf2 = (uint8_t)rf2; ovr.rf2a = (uint8_t)rf2a; ovr.rf3 = (uint8_t)rf3; ovr.rf4 = (uint8_t)rf4; ovr.on = 1;
        if (ovr_apply((int)lpf)) { ovr.on = 0; return snprintf_(o, cap, "rf: override FAILED (%s)", perr); }
        log_printf("rf: override row %d lpf L%u rf %02x %02x %02x %02x (RAM only, receive only)", st.row, lpf, rf1, rf2, rf3, rf4);
        return snprintf_(o, cap, "rf: override ON for row %d: lpf L%u rf1 %02x rf2 %02x rf2a %02x rf3 %02x rf4 %02x (RAM only; cleared by a row change, TX enable, `rf ovr off`, a reboot)", st.row, lpf, rf1, rf2, rf2a, rf3, rf4);
    }
}

int rfp_band(int row) { return row < 0 || row >= NROW ? -1 : band_hz(row, rows[row].lo); }     /* (a row without a frequency: its lower edge) */

/* for the receiver (m_ifdsp.c `ifdsp on` / `ifdsp freq`): the band row of hz selected exactly as `band <MHz>` does, but only
 * when the row changes - a retune inside the row lets only the tuned-filter D/A words follow (no RF / PA frame, no relay
 * pulse; pre-amplifier, attenuator, `bpf` / `lpf` overrides stay). Receive only, as everything in this file.
 * RFP_T_SAME = same row (D/A words where they changed), RFP_T_ROW = row selected (pre-amplifier / attenuator off, as `band`),
 * RFP_T_LENT = the transmit module has the path: nothing done, RFP_T_FAIL = failed (path back at idle, rfp_error()). */
int rfp_tune(uint32_t hz)
{
    int row, r;
    if (st.lent) return RFP_T_LENT;
    if (hz < rows[0].lo) hz = rows[0].lo;
    if (hz > TOP_HZ) hz = TOP_HZ;
    row = rfp_row_of(hz);
    if (!st.on || st.row != row) return band_hz(row, hz) ? RFP_T_FAIL : RFP_T_ROW;
    if (hz == st.hz) return RFP_T_SAME;
    if (up()) return RFP_T_FAIL;
    st.hz = hz;
    r = rx_dac(0);
    if (r != RFB_OK) {
        fail("tuned-filter D/A");
        drop(); st.on = 0; rails_put();
        log_printf("rf path: FAILED (%s) - RESL low, selects released, PWRS reference given back", perr);
        return RFP_T_FAIL;
    }
    rfb_close();
    return RFP_T_SAME;
}

/* 20261219v13: the tuned-filter D/A words again for the frequency of the selection (TRAPV follows the IF of the sub-CPU's LO plan,
 * known only after the first tune); only changed values are written. RFP_T_SAME, RFP_T_LENT, RFP_T_FAIL */
int rfp_dac_refresh(void)
{
    int r;
    if (st.lent) return RFP_T_LENT;
    if (!st.on || !st.hz) return RFP_T_SAME;
    if (up()) return RFP_T_FAIL;
    r = rx_dac(0);
    if (r != RFB_OK) {
        fail("tuned-filter D/A");
        drop(); st.on = 0; rails_put();
        log_printf("rf path: FAILED (%s) - RESL low, selects released, PWRS reference given back", perr);
        return RFP_T_FAIL;
    }
    rfb_close();
    return RFP_T_SAME;
}

/* ---- text ---- */
static const char *const bpf_names[9] = { "B0 0.03-1.59", "B1 1.60-1.99", "B2 2.00-3.39", "B3 3.40-6.89", "B4 6.90-13.89",
                                          "B5 13.90-20.89", "B6 20.90-39.99", "B7 40.00-59.99", "B8 60.00-74.79" };
static const char *const lpf_names[7] = { "1.9M (0.03-2)", "3.5M (2-4.7)", "5M/7M (4.7-7.3)", "10M/14M (7.3-14.35)",
                                          "18M/21M (14.35-21.45)", "24M/28M (21.45-33)", "50M/70M (33-75)" };
/* the selection in the words of the shared emulator's decoder (rz_a1h.c rfbus_get_filters()), from what the chains hold */
void rfp_decode(char *o, int size)
{
    const uint8_t *rf = st.rf;
    unsigned hss = (rf[1] >> 6 & 1) | (rf[1] >> 5 & 1) << 1 | (rf[1] >> 4 & 1) << 2;
    unsigned nhss = (rf[1] >> 3 & 1) | (rf[1] >> 2 & 1) << 1 | (rf[1] >> 1 & 1) << 2;
    int n = snprintf_(o, size, "RX-BPF: ");
    if (!st.hfvu) n += snprintf_(o + n, size - n, "- (V/UHF path)");
    else if (!(rf[2] & 0x20) && hss <= 6) n += snprintf_(o + n, size - n, "%s MHz%s", bpf_names[hss], (nhss ^ 7u) == hss ? "" : " (input/output mux mismatch!)");
    else if (rf[2] & 0x02) n += snprintf_(o + n, size - n, "%s MHz", bpf_names[7]);
    else if (rf[2] & 0x01) n += snprintf_(o + n, size - n, "%s MHz", bpf_names[8]);
    else n += snprintf_(o + n, size - n, "none");
    n += snprintf_(o + n, size - n, " | LPF: ");
    if (st.lpf) n += snprintf_(o + n, size - n, "L%d %s MHz", st.lpf, lpf_names[st.lpf - 1]);
    if (!st.hfvu) n += snprintf_(o + n, size - n, "%sV/UHF%s%s%s", st.lpf ? " + " : "", (st.pa0 & 0x80) ? " VUF1 74.8-108" : "",
                                 (st.pa0 & 0x40) ? " VUF2 108-200" : "", (st.pa0 & 0x20) ? " VUF3 400-470" : "");
    else if (!st.lpf) n += snprintf_(o + n, size - n, "none");
    n += snprintf_(o + n, size - n, " | TX: %s%s%s%s%s", (rf[3] & 0x20) ? "25-49.99 " : "", (rf[3] & 0x10) ? "50-470 " : "", (rf[3] & 0x08) ? "0.03-24.99 " : "",
                   (rf[3] & 0x04) ? "+ VHF LPF 74.8-200 " : "", (rf[3] & 0x02) ? "+ UHF SAW 390-470" : "");
    if (!st.hfvu)       /* V/UHF path: the pre-amplifier is the PA unit's LNA (VPRES / UPRES), not the RF unit's HF lines */
        snprintf_(o + n, size - n, " | preamp: %s%s%s | HF ATT: %s", (st.pa0 & 0x18) ? "ON" : "off", (st.pa0 & 0x10) ? " VPRES" : "", (st.pa0 & 0x08) ? " UPRES" : "",
                  (rf[0] & 0x10) ? "on" : "off");
    else
        snprintf_(o + n, size - n, " | preamp: %s%s%s | HF ATT: %s", (rf[0] & 0x80) ? "ON" : "off", (rf[0] & 0x40) ? " P1" : "", (rf[0] & 0x20) ? " P2" : "",
                  (rf[0] & 0x10) ? "on" : "off");
}

/* ---- M2: the loan to the transmitter (tx.c; main/diag/M_TX.md 14 rfp_lend / rfp_resume). While lent, rfp_tune() does nothing
 * (RFP_T_LENT); the transmitter uses the bus with the outputs enabled (RESL high, selects high) and the relays as the band row
 * of the receive frequency left them. rfp_resume(): pins, RF frame, PA byte 0 and the tuned-filter D/A words of the selection
 * sent again (the transmitter wrote zeros into both converters), the loan ended. */
void rfp_lend(void) { if (st.on) st.lent = 1; }
int rfp_resume(void)
{
    uint8_t rf[5], pa[3] = { 0, 0, 0 };
    int r;
    st.lent = 0;
    if (!st.on) return -1;
    if (rfb_reopen() != RFB_OK) { fail("receive path after transmit"); drop(); st.on = 0; rails_put(); return -1; }
    compose(rf, &pa[0]);
    r = pins_set(1u | ((st.row >= 0 && (rows[st.row].pin & 2u)) ? 2u : 0u) | ((st.row >= 0 && (rows[st.row].pin & 1u)) ? 4u : 0u));
    if (!r) r = rfb_rx_rf(rf);
    if (r == RFB_OK) { memcpy(st.rf, rf, 5); r = rfb_rx_pa(pa); }
    if (r == RFB_OK) { st.pa0 = pa[0]; r = rx_dac(1); }
    if (r != RFB_OK) { fail("receive path after transmit"); drop(); st.on = 0; rails_put(); return -1; }
    rfb_close();
    return 0;
}
