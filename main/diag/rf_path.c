/* open705 diagnostic firmware 0.6 - RECEIVE path control: band-pass filter, low-pass filter relays,
 * pre-amplifier, attenuator, for every row of the stock band table. Bit map, sources and confidence:
 * main/diag/RF_PATH.md. Console: band, bpf, lpf, preamp, att, rfpath, rfoff; test `bands` (group rf).
 *
 * Receive only. This file has no transmit function: it never touches SCTXS / TRAS, sends nothing to
 * the sub-CPU, never selects the MAIN unit's DAC IC111 (POCV / DRIV / ICCV: DMSTB is held high for as long as RESL
 * is high), and every frame goes through rfb_rx_rf() / rfb_rx_pa() of rf_bus.c, which refuse TXIFS,
 * HFTXFS and the HTX set coil whatever was computed here.
 * The PA unit's DAC IC131 gets the RECEIVE words of the stock firmware and nothing else (rx_dac(), RF_PATH.md 5a): the
 * stock set-up words, zero on all eight channels, then VUT1V / VUT2V (the two varactor voltages of the V/UHF tuned
 * band-pass filter: at 0 V the filter is far off tune and the V/UHF receiver is deaf) and TRAPV (IF trap). The PA bias
 * channels FIDV / DIDV of the same chip are only ever written with 0: dac131() refuses any other value for them.
 * The transmit module (m_tx.c) can BORROW the path while it is up (rfp_lend / rfp_resume at the end of the
 * path section, M_TX.md 14): this file then moves the low-pass / HF_VU relays to the positions the transmit
 * band needs (its own receive pulses), leaves the bus open and keeps its selection; after transmit it sends
 * its own receive state again (pins, RF frame, PA byte 0, relays) - still only through rfb_rx_*().
 *
 * Sequence, taken from the stock firmware (705E 1.40) routine by routine; the emulation tests run those
 * routines and compare frame by frame (emu/diag/stockrf.py, test_rf.py):
 *  path up (first command after idle), stock power-on order
 *    1  both chains zero with RESL low                                  FUN_2011f254
 *    2  DMSTB / DPSTB high, RESL high                                    FUN_2011f58c (pins; stock raises RESL first,
 *                                                                        see rf_bus.c; its DAC words are not sent)
 *    3  PA `02 55 55` = every relay reset coil, 30 ms, `00 00 00`        FUN_2011f2fc
 *  band
 *    4  RXS = 1, VRXS / URXS from table byte +9 bits 1 / 0               FUN_2012269c
 *    5  RF frame, PA frame (static bits) - each only if it changed       FUN_2011b1a4, FUN_2011f78c, FUN_2011f620
 *    6  relays: reset coil of the old low-pass relay (and the HF_VU coil, if the path changes) at once,
 *       set coil of the new one 4 ms later; a low-pass coil is released 11.5 ms after it was energised,
 *       the HF_VU coil after 31.5 ms                                     FUN_2011e9e8, FUN_2011c03c / bc58 / bd58
 *       (stock counts 0.5 ms ticks: 8, 23 and 63 of them; its main loop adds up to one pass to each)
 *  rfoff: RXS / VRXS / URXS low, both chains zero (no coil: the latching relays stay where they are),
 *         RESL low, selects released, PWRS given back = the idle state of 0.5.
 * While the path is up this file holds one PWRS reference (rails_get: stock idle pin set + watchdog
 * guard), so the selection stays until rfoff; a test run, RE-RUN ALL, reboot and a fault end it. */
#include "diag.h"
#include "rails.h"
#include "rf_bus.h"
#include "m_ifdsp.h"                    /* mif_set_preamp(): the IF-DSP's RX total gain follows the pre-amplifier */
#include "m_tx.h"                       /* mtx_cal_default[]: the stock default calibration block (m_tx_tab.c, generated from the stock image) */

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

/* `bpf` names -> a row that uses that filter (its select bits are taken from there) */
static const struct { const char *name; uint8_t row; } bpfs[] = {
    { "B0", 0 }, { "B1", 1 }, { "B2", 2 }, { "B3", 3 }, { "B4", 6 }, { "B5", 10 }, { "B6", 14 }, { "B7", 21 }, { "B8", 24 },
    { "vuf1", 25 }, { "vhf", 26 }, { "vuf2", 26 }, { "uhf", 28 }, { "vuf3", 28 },
};
#define BPF_M1 0xFEu                    /* RF byte 1: B7_8S, HSS0..2, NHSS0..2 */
#define BPF_M2 0x3Fu                    /* RF byte 2: HSSOE, B0S, B1_6S, B0_6S, B7S, B8S */
#define VUF_M  0xE0u                    /* PA byte 0: VUF1S, VUF2S, VUF3S */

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

/* ---- frames from the selection ---- */
static void compose(uint8_t rf[5], uint8_t *pa0)
{
    const struct row *r = st.row >= 0 ? &rows[st.row] : 0;
    int hf = st.row < ROW_VU;
    memset(rf, 0, 5); *pa0 = 0;
    if (r) { rf[1] = r->rf1; rf[2] = (st.att && hf) ? r->rf2a : r->rf2; rf[3] = r->rf3; rf[4] = r->rf4; *pa0 = r->pa0; }
    if (r || st.pa_set) {               /* stock FUN_2011f78c, table 0x2030C088 */
        if (hf) {
            rf[0] = (uint8_t)((st.pre == 1 ? 0xC0u : st.pre == 2 ? 0xA0u : 0u) | (st.att ? 0x10u : 0u));    /* HPREONS + HPRE1S / HPRE2S, HATONS */
            rf[1] |= st.pre ? 0u : 1u;                                                                      /* HPREOFS */
        } else {
            rf[0] = 0x10; rf[1] |= 1;                                                                       /* HATONS always, HPREOFS */
            if (st.pre) *pa0 |= st.row >= ROW_U ? 0x08u : 0x10u;                                            /* UPRES / VPRES */
        }
    }
    if (st.bpf >= 0) {
        const struct row *b = &rows[st.bpf];
        rf[1] = (uint8_t)((rf[1] & ~BPF_M1) | (b->rf1 & BPF_M1));
        rf[2] = (uint8_t)((rf[2] & ~BPF_M2) | (b->rf2 & BPF_M2));
        *pa0 = (uint8_t)((*pa0 & ~VUF_M) | (b->pa0 & VUF_M));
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
 * 23-24 (+0x18A..0x18C over the position inside the MHz), else 255 */
static void rx_dac_vals(uint32_t hz, uint8_t v[3])
{
    static const uint16_t ax_v[5] = { 1147, 1376, 1651, 2230, 3048 }, ax_u[3] = { 6106, 6637, 7168 }, ax_t[3] = { 0, 31250, 62500 };   /* Hz >> 16 */
    const uint8_t *c = mtx_cal_get();       /* this radio's block, stock defaults only when the EEPROM gives none */
    unsigned f16 = hz >> 16;
    v[0] = v[1] = v[2] = 255;
    if (hz >= rows[ROW_U].lo) { v[0] = (uint8_t)rx_itp(f16, ax_u, c, 0x184, 2, 3); v[1] = (uint8_t)rx_itp(f16, ax_u, c, 0x185, 2, 3); }
    else if (hz >= rows[ROW_VU].lo) {
        v[0] = (uint8_t)rx_itp(f16, ax_v, c, 0x17A, 2, 5);
        if (hz >= 0x066FF300u) v[1] = (uint8_t)rx_itp(f16, ax_v + 2, c, 0x17F, 2, 3);
    }
    if ((hz >= rows[17].lo && hz < rows[19].lo) || (hz >= rows[23].lo && hz < rows[25].lo))
        v[2] = (uint8_t)rx_itp(((1000000u - hz % 1000000u) & 0xFFFFFu) >> 4, ax_t, c, 0x18C, -1, 3);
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

/* ---- the path lent to the transmit module (m_tx.c) and taken back ----
 * rfp_lend(): the path is up. The relays go to lpf (1..7, 0 = none) / hfvu (1 = HF) if they are elsewhere - with the
 * pulses of relays() above, i.e. old reset coil, 4 ms, new set coil -, then the bus stays OPEN for the borrower, which
 * gets what the chains hold (o: RF frame 5 bytes, PA byte 0). The selection of this file (row, band-pass, pre-amplifier,
 * attenuator, pins, relay positions) is kept. 0 ok; -1 = not up / a line failed (then the path is back at idle).
 * rfp_resume(): the borrower is done and says what the chains hold now; the selection is sent again where it differs
 * (pins always), the relays go back, the bus is closed. 0 ok, 1 = nothing was lent, -1 = failed: path at idle. */
int rfp_lend(int lpf, int hfvu, uint8_t rf[5], uint8_t *pa0)
{
    char keep[sizeof st.pulses];
    if (!st.on || st.lent) return -1;
    if (up()) return -1;                                         /* (the bus again; fails if somebody changed the pins) */
    st.own_lpf = st.lpf; st.own_hfvu = st.hfvu;
    memcpy(keep, st.pulses, sizeof keep);
    if (relays(lpf, hfvu)) {
        drop(); st.on = 0; rails_put();
        log_printf("rf path: FAILED (%s) - RESL low, selects released, PWRS reference given back", perr);
        return -1;
    }
    memcpy(st.pulses, keep, sizeof keep);
    memcpy(rf, st.rf, 5); *pa0 = st.pa0;
    st.lent = 1;
    return 0;
}
int rfp_lent_moved(void) { return st.lent && (st.own_lpf != st.lpf || st.own_hfvu != st.hfvu); }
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
    if (!r && mif_is_on()) mif_set_preamp(k != 0);
    return r;
}
int rfp_set_att(int on) { return !st.on || st.lent ? -1 : set_att(on != 0); }
int rfp_resume(const uint8_t rf[5], uint8_t pa0)
{
    char keep[sizeof st.pulses];
    int moved;
    if (!st.lent) return 1;
    st.lent = 0;
    perr[0] = 0;
    if (!st.on || rfb_reopen() != RFB_OK) {
        if (st.on) { fail("receive path after transmit"); drop(); st.on = 0; rails_put(); }
        return -1;
    }
    memcpy(st.rf, rf, 5); st.pa0 = pa0;                          /* what the chains hold now */
    moved = st.own_lpf != st.lpf || st.own_hfvu != st.hfvu;
    st.dac_force = 1;                                           /* the borrower wrote the D/A channels: the receive values again, all three */
    memcpy(keep, st.pulses, sizeof keep);
    if (apply(st.own_lpf, st.own_hfvu, st.pins)) return -1;
    if (!moved) memcpy(st.pulses, keep, sizeof keep);           /* no relay was pulsed: `rfpath` keeps showing the last real pulses */
    return 0;
}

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
    st.row = (int8_t)row; st.bpf = -1; st.pre = st.att = st.pa_set = 0;
    st.hz = hz;
    return apply(r->lpf, (r->pin & 0x10) != 0, 1u | (r->pin & 2u) | ((r->pin & 1u) << 2));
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

/* for the time-signal module (m_lftime.c): the whole selection (band row and frequency, band-pass override, pre-amplifier,
 * attenuator, low-pass, HF / V-UHF side, RXS pins) taken and put back */
int rfp_save(uint8_t buf[RFP_SAVE])                  /* 1 = a path is up: saved; 0 = idle (or with the transmit module) */
{
    if (!st.on || st.lent) return 0;
    buf[0] = (uint8_t)st.row; buf[1] = (uint8_t)st.bpf; buf[2] = st.pre; buf[3] = st.att; buf[4] = st.pa_set; buf[5] = st.lpf; buf[6] = st.hfvu; buf[7] = st.pins;
    memcpy(buf + 8, &st.hz, 4);
    return 1;
}
int rfp_restore(const uint8_t buf[RFP_SAVE])         /* 0 ok */
{
    if (up()) return -1;
    st.row = (int8_t)buf[0]; st.bpf = (int8_t)buf[1]; st.pre = buf[2]; st.att = buf[3]; st.pa_set = buf[4];
    memcpy(&st.hz, buf + 8, 4);
    return apply(buf[5], buf[6], buf[7]);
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

void rfp_print(void)
{
    char d[200];
    if (!st.on) {
        dprintf("rf path: idle - both chains zero, RESL 0 (outputs off), DAC selects released, RXS 0 VRXS 0 URXS 0, PWRS not held");
        if (last_known) dprintf("latching relays keep their position: low-pass %s%c, HF_VU on the %s side (last pulses of this session)",
                                last_lpf ? "L" : "none", last_lpf ? '0' + last_lpf : ' ', last_hfvu ? "HF" : "V/UHF");
        else dprintf("latching relays: position not known (not pulsed in this session)");
        return;
    }
    if (st.row >= 0) {
        uint32_t lo = rows[st.row].lo, hi = st.row + 1 < NROW ? rows[st.row + 1].lo - 1u : TOP_HZ;
        dprintf("band row %d: %u.%06u - %u.%06u MHz%s%s", st.row, lo / 1000000u, lo % 1000000u, hi / 1000000u, hi % 1000000u,
                st.bpf >= 0 ? ", band-pass select changed by `bpf`" : "", st.lpf != rows[st.row].lpf ? ", low-pass changed by `lpf`" : "");
    } else dprintf("no band selected: individual settings on an all-zero RF frame");
    dprintf("RF %02x %02x %02x %02x %02x  PA %02x 00 00  RXS %d VRXS %d URXS %d  RESL %d (outputs on), DMSTB/DPSTB held high",
            st.rf[0], st.rf[1], st.rf[2], st.rf[3], st.rf[4], st.pa0, st.pins & 1, st.pins >> 1 & 1, st.pins >> 2 & 1, rfb_outputs_are_on());
    dprintf("relays: low-pass %s%c, HF_VU on the %s side; pre-amplifier %s, attenuator %s; last coil pulses: %s", st.lpf ? "L" : "none", st.lpf ? '0' + st.lpf : ' ',
            st.hfvu ? "HF" : "V/UHF", st.pre == 1 ? "1" : st.pre == 2 ? "2" : "off", st.att ? "on" : "off", st.pulses[0] ? st.pulses : "none");
    if (st.dac_set) dprintf("tuned filters (IC131 D/A, stock receive values for %u.%06u MHz): VUT1V %u VUT2V %u TRAPV %u; FIDV / DIDV 0, IC111 not written",
                            st.hz / 1000000u, st.hz % 1000000u, st.dac[0], st.dac[1], st.dac[2]);
    else dprintf("tuned filters (IC131 D/A): all channels 0 (no band selected)");
    rfp_decode(d, sizeof d);
    dprintf("%s", d);
}

/* ---- console ---- */
static int parse_hz(const char *a, uint32_t *hz)             /* "7.074" / "145" / "0.1357" MHz */
{
    uint32_t mhz = 0, frac = 0, scale = 100000u;
    int dig = 0;
    while (*a >= '0' && *a <= '9') { if (mhz < 100000u) mhz = mhz * 10u + (uint32_t)(*a - '0'); a++; dig++; }
    if (*a == '.' || *a == ',') {
        a++;
        while (*a >= '0' && *a <= '9') { frac += (uint32_t)(*a - '0') * scale; scale /= 10u; a++; dig++; }
    }
    if (!dig || *a) return -1;
    *hz = mhz > 4000u ? 4000000000u : mhz * 1000000u + frac;
    return 0;
}

static int has_dot(const char *a) { while (*a) { if (*a == '.' || *a == ',') return 1; a++; } return 0; }

static void report(int r)
{
    if (r) dprintf("FAILED: %s - receive path back to idle (rfoff state)", perr);
    else rfp_print();
}

/* The pre-amplifier changes the level at the IF: the stock firmware gives the IF-DSP another RX total gain byte (word 27)
 * together with the RF frame (HF 4A -> 37, 25-75 MHz 38 -> 31, VHF 72 -> 37, UHF 68 -> 41), so the S-meter keeps its
 * calibration. Done here when the receiver (m_ifdsp.c) is on; when it is started later it asks rfp_preamp(). */
static void gain_follows(void)
{
    int r;
    if (!mif_is_on()) return;
    r = mif_set_preamp(rfp_preamp() != 0);
    if (r == MIF_OK) dprintf("IF-DSP: RX total gain (word 27) set for pre-amplifier %s", rfp_preamp() ? "on" : "off");
    else dprintf("IF-DSP: RX total gain (word 27) NOT changed (receiver busy / lent to transmit): `ifdsp pre %d` later", rfp_preamp() != 0);
}

int rfp_cmd(const char *cmd, const char *arg)                 /* 1 = the command was one of ours */
{
    if (streq(cmd, "rfpath")) { rfp_print(); return 1; }
    if (streq(cmd, "rfoff")) {
        if (!rfp_off()) dprintf("receive path was already off");
        rfp_print();
        gain_follows();
        return 1;
    }
    if (streq(cmd, "band")) {
        uint32_t hz;
        int row;
        if (parse_hz(arg, &hz)) { dprintf("usage: band <MHz, with a decimal point: 7.074 14.2 145.5> | band <row 0..28> | rfoff"); return 1; }
        if (!has_dot(arg) && hz <= 28000000u) row = (int)(hz / 1000000u);                      /* a plain number up to 28 is a table row */
        else {
            row = rfp_row_of(hz);
            if (hz < rows[0].lo || hz > TOP_HZ) dprintf("%u.%06u MHz is outside 0.03 - 470 MHz: nearest row used", hz / 1000000u, hz % 1000000u);
        }
        if (!has_dot(arg) && hz <= 28000000u) dprintf("band %s = table row %d (for a frequency type a decimal point: band %s.0)", arg, row, arg);
        if (has_dot(arg) || hz > 28000000u) {                                                  /* a frequency: the tuned filters follow it inside the row */
            uint32_t top = row + 1 < NROW ? rows[row + 1].lo - 1u : TOP_HZ;
            report(band_hz(row, hz < rows[row].lo ? rows[row].lo : hz > top ? top : hz));
        } else report(rfp_band(row));
        gain_follows();
        return 1;
    }
    if (streq(cmd, "bpf")) {
        int k = -1;
        for (unsigned i = 0; i < sizeof bpfs / sizeof bpfs[0]; i++) if (streq(arg, bpfs[i].name)) k = bpfs[i].row;
        if (k < 0) { dprintf("usage: bpf B0..B8 | vhf | uhf | vuf1 | vuf2 | vuf3   (select bits of the band-pass / V-UHF filter only)"); return 1; }
        if (up()) { report(-1); return 1; }
        st.bpf = (st.row >= 0 && rows[st.row].rf1 == rows[k].rf1 && rows[st.row].rf2 == rows[k].rf2 && rows[st.row].pa0 == rows[k].pa0) ? -1 : (int8_t)k;
        report(apply(st.lpf, st.hfvu, st.pins));
        return 1;
    }
    if (streq(cmd, "lpf")) {
        int k = streq(arg, "none") ? 0 : (arg[0] == 'L' && arg[1] >= '1' && arg[1] <= '7' && !arg[2]) ? arg[1] - '0' : -1;
        if (k < 0) { dprintf("usage: lpf L1..L7 | none   (latching relays: old one reset, 4 ms, new one set)"); return 1; }
        if (up()) { report(-1); return 1; }
        report(apply(k, st.hfvu, st.pins));
        return 1;
    }
    if (streq(cmd, "preamp")) {
        int k = streq(arg, "off") || streq(arg, "0") ? 0 : streq(arg, "1") ? 1 : streq(arg, "2") ? 2 : -1;
        if (k < 0) { dprintf("usage: preamp off | 1 | 2   (V/UHF rows have one pre-amplifier: 1 and 2 are the same there)"); return 1; }
        report(set_pre(k));
        gain_follows();
        return 1;
    }
    if (streq(cmd, "att")) {
        int k = streq(arg, "on") ? 1 : streq(arg, "off") ? 0 : -1;
        if (k < 0) { dprintf("usage: att on | off   (HF attenuator; on the V/UHF rows stock keeps HATONS set whatever the setting)"); return 1; }
        report(set_att(k));
        return 1;
    }
    return 0;
}

/* ---- test `bands` (group rf) ----
 * All 29 rows in table order, each with the stock frames and relay pulses, then rfoff. What can be
 * verified from the CPU: every edge of MDAT / MCK / RFSTB / PASTB on the pin (rf_bus.c), DMSTB / DPSTB
 * and RESL high on the pin before / after the outputs are enabled, RXS / VRXS / URXS on the pin, and
 * that the state after every row is the one asked for. There is NO line back from the shift registers
 * or the relays to the CPU (no QS read-back, no relay sense in the schematic notes): whether a filter
 * is really in circuit is not something this test can see. */
int t_bands(struct tctx *c)
{
    int row;
    rfp_off();
    for (row = 0; row < NROW; row++) {
        const struct row *r = &rows[row];
        if (rfp_band(row)) return t_fail(c, "row %d: %s", row, perr);
        if (!rfb_outputs_are_on() || st.pins != (1u | (r->pin & 2u) | ((r->pin & 1u) << 2)) || st.lpf != r->lpf || st.hfvu != ((r->pin & 0x10) != 0)) {
            rfp_off();
            return t_fail(c, "row %d: state after the frames is not the row's (RESL/selects %d, pins %x, lpf %d)", row, rfb_outputs_are_on(), st.pins, st.lpf);
        }
        if (test_expired()) { rfp_off(); return t_fail(c, "aborted at row %d (Ctrl-C / time limit); receive path off", row); }
    }
    rfp_off();
    if (rfb_outputs_are_on() || (REG16(GPIO_P(3)) & B_RX)) return t_fail(c, "rfoff left RESL / RXS high");
    return t_pass(c, "29 rows: stock RX frames + relay pulses, RESL high, selects held; rfoff; %s",
                  rfb_rb ? "pin read-back ok" : "latch ok, pins n/a");
}
