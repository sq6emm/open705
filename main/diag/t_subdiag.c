/* open705 diagnostic firmware - group subdiag: one test per diagnostic command of the open sub-CPU
 * firmware (identity "O705D1..", sub/subfw/diag.c): frames FD <cmd> <args> FE,
 * answered FD <cmd> <status> <data> FE, sent through sub_diag() (main/drivers/subcpu.c: only with an "O705"
 * identity read in this session). With ICOM's firmware in the sub-CPU every test here is SKIPPED.
 * The transmit gates (FD 20/21/22) are test `txgate` of the armed group tx (t_tx.c).
 * Multi-byte values in the answers are big-endian. */
#include "diag.h"
#include "subcpu.h"
#include "sub_diag.h"

static uint8_t rep[SUB_REPLY];
static char ident[13];

static unsigned be16(const uint8_t *p) { return (unsigned)p[0] << 8 | p[1]; }
static uint32_t be32(const uint8_t *p) { return (uint32_t)be16(p) << 16 | be16(p + 2); }

/* entry of every test: 0 = the open firmware answers, else the SKIP is in c */
static int sd_enter(struct tctx *c)
{
    int r;
    if (!ui_sub_ok) return t_skip(c, "sub-CPU link is not up");
    {                                       /* 0.4: always asked again: a subflash in this session changes it */
        ident[0] = 0;
        r = sub_read_ident(rep, ident, 300);
        if (r < 0) return t_skip(c, "identity request: %s", sub_err(r));
        if (r == 0) return t_skip(c, "no identity report from the sub-CPU within 300 ms");
    }
    if (sub_fw_open != 1)
        return t_skip(c, "sub-CPU runs %s firmware '%s': needs the open one (subflash diag)", streq(ident, SUB_IDENT_E140) ? "ICOM's" : "another", ident);
    return 0;
}

/* one command; -> number of data bytes, or -1 with the FAIL text in c */
static int fd(struct tctx *c, uint8_t cmd, const uint8_t *a, int na, uint8_t *d, int max, int want, uint32_t ms)
{
    uint8_t st = 0xFF;
    int k = sub_diag(cmd, a, na, d, max, &st, ms);
    if (k < 0) { t_fail(c, "FD %02x: %s", cmd, k == SUB_E_NOREQ ? "no answer from the sub-CPU" : sub_err(k)); return -1; }
    if (st) { t_fail(c, "FD %02x: status %02x (%s)", cmd, st, sub_diag_status(st)); return -1; }
    if (k < want) { t_fail(c, "FD %02x: %d data bytes, expected %d", cmd, k, want); return -1; }
    return k;
}

int t_sdident(struct tctx *c)
{
    uint8_t d[16];
    int st;
    if ((st = sd_enter(c)) != 0) return st;
    if (fd(c, SD_IDENT, 0, 0, d, sizeof d, 10, 300) < 0) return T_FAIL;
    if (memcmp(d, ident, 6) != 0) return t_fail(c, "FD 01 says '%c%c%c%c%c%c', the identity report says '%s'", d[0], d[1], d[2], d[3], d[4], d[5], ident);
    return t_pass(c, "FD 01: %c%c%c%c%c%c v%x.%02x, mode %u (%s), reset flags %02x; report identity %s", d[0], d[1], d[2], d[3], d[4], d[5], d[6], d[7], d[8],
                  d[8] == 2 ? "panel" : d[8] == 0 ? "operate" : "standby", d[9], ident);
}

int t_sdself(struct tctx *c)
{
    static const char *const nm[7] = { "clock", "RAM", "flash-CRC", "EEPROM", "VREFINT", "temp-sensor", "timers" };
    uint8_t d[32];
    unsigned res;
    int st;
    if ((st = sd_enter(c)) != 0) return st;
    if (fd(c, SD_SELFTEST, 0, 0, d, sizeof d, 26, 2000) < 0) return T_FAIL;
    res = be16(d);
    if ((res & 0x7F) != 0x7F) {
        char bad[64]; int k = 0;
        bad[0] = 0;
        for (int i = 0; i < 7; i++) if (!(res >> i & 1)) k += snprintf_(bad + k, (int)sizeof bad - k, " %s", nm[i]);
        return t_fail(c, "self-test %04x, failed:%s (crc %08x, VDDA %u mV, %d C, TIM21 %u)", res, bad, be32(d + 2), be16(d + 14), (int8_t)d[16], be16(d + 17));
    }
    return t_pass(c, "self-test %04x: crc %08x, VDDA %u mV, %d C, TIM21 %u/2000, EEPROM %08x, HSI trim %02x", res, be32(d + 2), be16(d + 14), (int8_t)d[16],
                  be16(d + 17), be32(d + 6), d[25]);
}

/* -> 0 ok: idr[5] / odr[5] of ports A B C D H */
static int gpio_snap(struct tctx *c, unsigned idr[5], unsigned odr[5])
{
    uint8_t d[24];
    if (fd(c, SD_GPIO, 0, 0, d, sizeof d, 20, 300) < 0) return -1;
    for (int i = 0; i < 5; i++) { idr[i] = be16(d + 2 * i); odr[i] = be16(d + 10 + 2 * i); }
    return 0;
}

int t_sdgpio(struct tctx *c)
{
    unsigned i[5], o[5];
    int st;
    if ((st = sd_enter(c)) != 0) return st;
    if (gpio_snap(c, i, o)) return T_FAIL;
    if ((i[2] & 0x01C0) || (o[2] & 0x01C0)) return t_fail(c, "transmit gates PC6..8 not low: port C IDR %04x ODR %04x", i[2], o[2]);
    if (!(i[2] & 0x2000)) return t_fail(c, "SCTRG (PC13) reads low while the main CPU holds it high: port C IDR %04x", i[2]);
    if (!(i[1] & 0x0080)) return t_fail(c, "SCACK (PB7) reads low while idle: port B IDR %04x", i[1]);
    return t_pass(c, "IDR A %04x B %04x C %04x D %04x H %04x ODR A %04x B %04x C %04x; gates low, SCTRG/SCACK high", i[0], i[1], i[2], i[3], i[4], o[0], o[1], o[2]);
}

int t_sdled(struct tctx *c)
{
    static const uint8_t a[3] = { 3, 15, 2 };               /* both LEDs, half period 150 ms, 2 toggles: RX 150 ms, TX 150 ms, off */
    unsigned i[5], o[5], s1, s2, s3;
    uint8_t d[4];
    int st;
    if ((st = sd_enter(c)) != 0) return st;
    if (fd(c, SD_LED, a, 3, d, sizeof d, 0, 300) < 0) return T_FAIL;
    wait_ms(40);
    if (gpio_snap(c, i, o)) return T_FAIL;
    s1 = o[0] & 0x1800;
    wait_ms(170);
    if (gpio_snap(c, i, o)) return T_FAIL;
    s2 = o[0] & 0x1800;
    wait_ms(190);
    if (gpio_snap(c, i, o)) return T_FAIL;
    s3 = o[0] & 0x1800;
    if (s1 != 0x0800 || s2 != 0x1000 || s3 != 0)
        return t_fail(c, "PA11 (RX LED) / PA12 (TX LED) latch: %04x %04x %04x, expected 0800 1000 0000", s1, s2, s3);
    return t_pass(c, "RX LED 150 ms, TX LED 150 ms, both off: PA11 / PA12 followed (visual check)");
}

int t_sdadc(struct tctx *c)
{
    static const uint8_t ch[12] = { 0, 1, 14, 15, 4, 5, 6, 7, 8, 9, 17, 18 };   /* KI0..3, VIN TEMP ALC BTSENC VDL THML, VREFINT, temperature */
    unsigned v[12];
    uint8_t d[4];
    int st;
    if ((st = sd_enter(c)) != 0) return st;
    for (int i = 0; i < 12; i++) {
        if (fd(c, SD_ADC, &ch[i], 1, d, sizeof d, 2, 300) < 0) return T_FAIL;
        v[i] = be16(d);
        if (v[i] > 4095) return t_fail(c, "ADC channel %u: no conversion (value %04x)", ch[i], v[i]);
    }
    if (v[10] < 1000 || v[10] > 2300) return t_fail(c, "VREFINT (channel 17) raw %u: outside 1000..2300 (VDDA 2.2..5 V?)", v[10]);
    return t_pass(c, "KI %u %u %u %u IN4-9 %u %u %u %u %u %u VREF %u TS %u (12 bit; KI low: PWRS off)", v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8],
                  v[9], v[10], v[11]);
}

int t_sdee(struct tctx *c)
{
    static const uint8_t wr[1] = { 1 };                     /* self-test flag bit 0: do the EEPROM write test */
    uint8_t d[32];
    uint32_t w0, w1;
    unsigned res;
    int st;
    if ((st = sd_enter(c)) != 0) return st;
    if (fd(c, SD_EEPROM, 0, 0, d, sizeof d, 4, 300) < 0) return T_FAIL;
    w0 = be32(d);
    if (w0 != 0 && (w0 >> 16) != 0x0705) return t_pass(c, "EEPROM word %08x is not this firmware's counter: read only, not written", w0);
    if (fd(c, SD_SELFTEST, wr, 1, d, sizeof d, 26, 2000) < 0) return T_FAIL;
    res = be16(d);
    if (fd(c, SD_EEPROM, 0, 0, d, sizeof d, 4, 300) < 0) return T_FAIL;
    w1 = be32(d);
    if (!(res & 0x8000) || !(res & 8) || w1 != (0x07050000u | ((w0 + 1) & 0xFFFF)))
        return t_fail(c, "EEPROM counter %08x -> %08x after the write test (self-test %04x)", w0, w1, res);
    return t_pass(c, "EEPROM counter %08x -> %08x: one word written at 0x08080000 and read back", w0, w1);
}

int t_sdinputs(struct tctx *c)
{
    uint8_t d[32];
    unsigned v[10], kw;
    int st;
    if ((st = sd_enter(c)) != 0) return st;
    wait_ms(40);                                            /* the ladders are scanned every 4 ms; PWRS has just come up */
    if (fd(c, SD_INPUTS, 0, 0, d, sizeof d, 24, 300) < 0) return T_FAIL;
    for (int i = 0; i < 10; i++) v[i] = be16(d + 2 * i);
    kw = be16(d + 20);
    if (!kw && (v[0] < 3600 || v[1] < 3600 || v[2] < 3600 || v[3] < 3600))
        return t_fail(c, "ladders %u %u %u %u with PWRS on and no key decoded: expected ~4095 (pull-ups on 3R3V)", v[0], v[1], v[2], v[3]);
    return t_pass(c, "KI %u %u %u %u keys %04x XFC %u SPK %u IN4-9 %u %u %u %u %u %u", v[0], v[1], v[2], v[3], kw,
                  d[22] >> 7, d[23] & 1, v[4], v[5], v[6], v[7], v[8], v[9]);
}

static int body_pll(struct tctx *c)
{
    static const uint8_t r0[3] = { 0x00, 0x00, 0x43 };      /* register 0 = 0x0043: the last word of the stock start-up set, once more */
    unsigned i[5], o[5], pc;
    uint8_t d[4];
    int n;
    if (fd(c, SD_PLL_INIT, 0, 0, d, sizeof d, 1, 1000) < 0) return T_FAIL;
    n = d[0];
    if (n != 46) return t_fail(c, "PLL init reports %d register writes, expected 46 (stock start-up set)", n);
    if (fd(c, SD_PLL_WRITE, r0, 3, d, sizeof d, 2, 300) < 0) return T_FAIL;
    pc = be16(d);
    if ((pc & 0x1E00) != 0x1800) return t_fail(c, "after a register write port C reads %04x: expected PLCE + PLSTB high, PCK + PDAT low", pc);
    if (fd(c, SD_PLL_OFF, 0, 0, d, sizeof d, 0, 300) < 0) return T_FAIL;
    if (gpio_snap(c, i, o)) return T_FAIL;
    if (i[2] & 0x1E00) return t_fail(c, "after PLL off port C reads %04x: PCK / PDAT / PLSTB / PLCE not all low", i[2]);
    return t_pass(c, "46 PLL writes (stock set): PLCE/PLSTB high, PCK/PDAT low (%04x); off: all low (%04x)", pc, i[2]);
}
int t_sdpll(struct tctx *c)
{
    uint8_t d[4], s;
    int st;
    if ((st = sd_enter(c)) != 0) return st;
    st = body_pll(c);
    if (st != T_PASS) sub_diag(SD_PLL_OFF, 0, 0, d, sizeof d, &s, 300);      /* chip enable low on every path */
    return st;
}

int t_sdfpga(struct tctx *c)
{
    static const uint32_t f[2] = { 14100000u, 145000000u };
    uint8_t a[4], d[8];
    uint32_t w[2];
    int st;
    if ((st = sd_enter(c)) != 0) return st;
    a[0] = 0x12; a[1] = 0x34; a[2] = 0x56; a[3] = 0x78;
    if (fd(c, SD_FPGA_WORD, a, 4, d, sizeof d, 4, 300) < 0) return T_FAIL;
    if (be32(d) != 0x12345678u) return t_fail(c, "FD 13: word 12345678 answered as %08x", be32(d));
    for (int i = 0; i < 2; i++) {
        uint32_t want = f[i] >= 25000000u ? f[i] % 1000000u + 25162000u : f[i];        /* stock rule (sub firmware 0x0800247A) */
        a[0] = (uint8_t)(f[i] >> 24); a[1] = (uint8_t)(f[i] >> 16); a[2] = (uint8_t)(f[i] >> 8); a[3] = (uint8_t)f[i];
        if (fd(c, SD_FPGA_FREQ, a, 4, d, sizeof d, 4, 300) < 0) return T_FAIL;
        w[i] = be32(d);
        if (w[i] != want) return t_fail(c, "FD 14: %u Hz gives word %08x, expected %08x", f[i], w[i], want);
    }
    return t_pass(c, "word 12345678 sent; 14.1 MHz -> %08x, 145 MHz -> %08x (stock rule); effect not checked", w[0], w[1]);
}
