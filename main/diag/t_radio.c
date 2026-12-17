/* open705 diagnostic firmware - group radio: GPS (SCIF2), WLAN CC3120 (RSPI1), Bluetooth HRM1016 (SCIF4).
 * Power-up order, pin functions, baud divisors and commands: stock firmware analysis (GPS state machine,
 * FUN_2024ee5c / FUN_20251824 for the CC3120, 0x20010b10.. for Bluetooth) and the QEMU device models.
 * Each module is powered only for its test and powered down afterwards. Nothing here enables a radio:
 * no WLAN connect / scan, no Bluetooth `01 01` radio enable; the WLAN module's own flash pins (P8_3..6)
 * are never touched. Emulation-level evidence only (never run on a radio). */
#include "diag.h"
#include "m_wlan.h"

static const char *strstr_(const char *h, const char *n)
{
    for (; *h; h++) { int i = 0; while (n[i] && h[i] == n[i]) i++; if (!n[i]) return h; }
    return 0;
}
static void strncpy_(char *d, const char *s, size_t n) { while (n-- && (*d++ = *s++)) { } }
static void rmw16(uint32_t a, uint16_t clr, uint16_t set) { REG16(a) = (uint16_t)((REG16(a) & (uint16_t)~clr) | set); }
static void pin_out(int port, int bit, int v)       /* latch first, then direction */
{
    REG32(GPIO_PSR(port)) = (0x10000u << bit) | (v ? 1u << bit : 0u);
    rmw16(GPIO_PMC(port), (uint16_t)(1u << bit), 0);
    rmw16(GPIO_PM(port), (uint16_t)(1u << bit), 0);
}
static void pin_in(int port, int bit)
{
    rmw16(GPIO_PMC(port), (uint16_t)(1u << bit), 0);
    rmw16(GPIO_PM(port), 0, (uint16_t)(1u << bit));
    rmw16(GPIO_PIBC(port), 0, (uint16_t)(1u << bit));
}
static int pin_get(int port, int bit) { return (REG16(GPIO_PPR(port)) >> bit) & 1; }
/* alternate function fn (1..8) on the pins in mask; output buffer left to the peripheral (PIPC) */
static void pin_fn(int port, uint16_t mask, int fn)
{
    fn--;
    rmw16(GPIO_PFC(port), mask, (fn & 1) ? mask : 0); rmw16(GPIO_PFCE(port), mask, (fn & 2) ? mask : 0); rmw16(GPIO_PFCAE(port), mask, (fn & 4) ? mask : 0);
    rmw16(GPIO_PBDC(port), mask, 0); rmw16(GPIO_PIPC(port), 0, mask); rmw16(GPIO_PMC(port), 0, mask);
}
static void pin_port(int port, uint16_t mask)       /* back to port mode, input */
{
    rmw16(GPIO_PMC(port), mask, 0); rmw16(GPIO_PIPC(port), mask, 0); rmw16(GPIO_PM(port), 0, mask);
    rmw16(GPIO_PFC(port), mask, 0); rmw16(GPIO_PFCE(port), mask, 0); rmw16(GPIO_PFCAE(port), mask, 0);
}

/* ---- SCIFn as an asynchronous UART, polled (init order of the stock firmware / tools/baremetal/board.c) ---- */
#define STBCR4 0xFCFE0424u
#define SC(ch, o) (0xE8007000u + 0x800u * (uint32_t)(ch) + (o))
static void uart_open(int ch, uint8_t brr)
{
    REG8(STBCR4) = REG8(STBCR4) & (uint8_t)~(0x80u >> ch); (void)REG8(STBCR4);
    REG16(SC(ch, 0x08)) = 0;                            /* SCSCR: TE, RE off */
    REG16(SC(ch, 0x18)) = 0x0006;                       /* SCFCR: both FIFOs reset */
    (void)REG16(SC(ch, 0x10)); REG16(SC(ch, 0x10)) = 0; /* SCFSR: clear ER, BRK, DR, RDF */
    (void)REG16(SC(ch, 0x24)); REG16(SC(ch, 0x24)) = 0; /* SCLSR: ORER */
    REG16(SC(ch, 0x00)) = 0;                            /* SCSMR: async 8N1, P1/1 */
    REG16(SC(ch, 0x28)) = 0;                            /* SCEMR */
    REG8(SC(ch, 0x04)) = brr;
    delay_us(200);
    REG16(SC(ch, 0x18)) = 0x0030;                       /* RTRG 1, TTRG 0 */
    REG16(SC(ch, 0x08)) = 0x0030;                       /* TE | RE */
}
static void uart_close(int ch)
{
    REG16(SC(ch, 0x08)) = 0;
    REG8(STBCR4) = REG8(STBCR4) | (uint8_t)(0x80u >> ch); (void)REG8(STBCR4);
}
static int uart_put(int ch, const uint8_t *s, int n)   /* 0 ok, -1 transmitter stuck */
{
    for (int i = 0; i < n; i++) {
        uint32_t t0 = ms_now();
        while (!(REG16(SC(ch, 0x10)) & 0x0020u)) { if (ms_now() - t0 > 20) return -1; }
        REG8(SC(ch, 0x0C)) = s[i];
        REG16(SC(ch, 0x10)) = (uint16_t)~0x0060u;
    }
    return 0;
}
static int uart_get(int ch, uint8_t *buf, int max)     /* drains the receive FIFO */
{
    int n = 0, k = REG16(SC(ch, 0x1C)) & 0x1F;
    while (k-- && n < max) buf[n++] = REG8(SC(ch, 0x14));
    if (n) REG16(SC(ch, 0x10)) = (uint16_t)~0x0003u;
    if (REG16(SC(ch, 0x24)) & 1u) REG16(SC(ch, 0x24)) = 0;
    return n;
}

/* ---- GPS: GPSPWS P11_1, GPS_RST P11_2 (low = reset), PSC P11_0, SCIF2 on P4_14/15 function 7, 115200 ---- */
static char gline[100];
static int glen;
void m_gps_yield(void);
void gps_on(void)
{
    m_gps_yield();
    pin_out(11, 2, 0); pin_out(11, 0, 1); pin_out(11, 1, 1);
    wait_ms(10);
    pin_out(11, 2, 1);
    pin_fn(4, 0xC000, 7);
    uart_open(2, 16);
    glen = 0;
}
void gps_off(void)
{
    uart_close(2);
    pin_port(4, 0xC000);
    pin_out(11, 2, 0); pin_out(11, 1, 0); pin_out(11, 0, 0);
    pin_in(11, 2); pin_in(11, 1); pin_in(11, 0);
}
/* next complete line (without CR LF) within ms; 0 = none */
const char *gps_line(uint32_t ms)
{
    uint32_t t0 = ms_now();
    uint8_t b[16];
    static uint8_t pend[64]; static int pn, pi;
    for (;;) {
        while (pi < pn) {
            char ch = (char)pend[pi++];
            if (ch == '\n') { gline[glen] = 0; glen = 0; return gline; }
            if (ch != '\r' && glen < (int)sizeof gline - 1) gline[glen++] = ch;
        }
        pi = 0; pn = uart_get(2, b, sizeof b);
        for (int i = 0; i < pn; i++) pend[i] = b[i];
        if (!pn) { if (ms_now() - t0 >= ms || test_expired()) return 0; bg_poll(); }
    }
}
int gps_cmd(const char *cmd, char *data, int dmax, uint32_t ms)    /* 1 = "[..] Done" seen; a data line before it is copied */
{
    char b[40]; const char *l; uint32_t t0 = ms_now();
    int n = snprintf_(b, sizeof b, "@%s\r\n", cmd);
    if (data) data[0] = 0;
    if (uart_put(2, (const uint8_t *)b, n)) return 0;
    while (ms_now() - t0 < ms && (l = gps_line(ms - (ms_now() - t0))) != 0) {
        if (l[0] == '[') return strstr_(l, "Done") != 0;
        if (data && l[0] != '$') { strncpy_(data, l, (size_t)dmax - 1); data[dmax - 1] = 0; }
    }
    return 0;
}
int t_gps(struct tctx *c)
{
    char ver[24]; const char *l; int ok, nmea = 0, bad = 0; uint32_t t0, quick = boot_flags & BF_QUICK;
    gps_on();
    wait_ms(quick ? 20 : 600);                          /* stock waits 550 ticks before the first command */
    ok = gps_cmd("GSTP", 0, 0, 1000);
    if (!ok) { wait_ms(500); ok = gps_cmd("GSTP", 0, 0, 1000); }
    if (!ok) { gps_off(); return t_fail(c, "no reply to @GSTP on SCIF2 after power-up: module silent"); }
    if (!gps_cmd("GVI", ver, sizeof ver, 1000) || !ver[0]) { gps_off(); return t_fail(c, "@GSTP ok but no version line to @GVI"); }
    if (!gps_cmd("GSOP 1 1000 0", 0, 0, 1000) || !gps_cmd("GSP", 0, 0, 1000)) { gps_off(); return t_fail(c, "version %s, but @GSOP / @GSP not acknowledged", ver); }
    t0 = ms_now();
    /* 8 s: after a power-up the real module needs more than 2.5 s for its first sentence (radio, 2026-12-07) */
    while (ms_now() - t0 < 8000 && (l = gps_line(8000 - (ms_now() - t0))) != 0) {
        if (l[0] != '$') continue;
        {   /* NMEA checksum */
            uint8_t x = 0; int i = 1, h = 0;
            while (l[i] && l[i] != '*') x ^= (uint8_t)l[i++];
            if (l[i] == '*') { for (int k = 1; k <= 2; k++) { char d = l[i + k]; h = h * 16 + (d >= 'A' ? (d & 0xDF) - 'A' + 10 : d - '0'); } }
            if (l[i] == '*' && h == x) nmea++; else bad++;
        }
        if (nmea >= 9) break;
    }
    gps_cmd("GSTP", 0, 0, 500);
    gps_off();
    if (!nmea) return t_fail(c, "version %s, positioning started, but no valid NMEA sentence in 8 s (%d bad)", ver, bad);
    return t_pass(c, "version %s, %d NMEA sentences with good checksum in %u ms (%d bad), powered down", ver, nmea, ms_now() - t0, bad);
}

/* ---- WLAN CC3120: WI_PWS P2_0, WI_NHIB P2_1, WI_NRESET P2_4, WI_IRQ P2_5 (in), RSPI1 on P4_4..7 function 2 ---- */
#define STBCR10 0xFCFE043Cu
#define SP(o) (0xE800D000u + (o))
static void wl_spi_open(void)
{
    REG8(STBCR10) = REG8(STBCR10) & (uint8_t)~0x40u; (void)REG8(STBCR10);
    pin_fn(4, 0x00F0, 2);
    REG8(SP(0x00)) = 0x00; REG8(SP(0x00)) = 0x08;       /* SPCR: master, disabled */
    REG8(SP(0x02)) = 0x20; REG8(SP(0x0A)) = 1; REG8(SP(0x0B)) = 0x20;   /* SPPCR, SPBR (16 Mbit/s), SPDCR byte access */
    REG8(SP(0x0C)) = 0; REG8(SP(0x0D)) = 0; REG8(SP(0x0E)) = 0; REG8(SP(0x08)) = 0;
    REG16(SP(0x10)) = 0x0700;                           /* SPCMD0: 8 bit, mode 0, MSB first */
    REG8(SP(0x20)) = 0xF0; REG8(SP(0x20)) = 0x30;       /* SPBFCR: reset both buffers, then trigger levels */
    REG8(SP(0x01)) = 0;
    REG8(SP(0x00)) = 0x48;                              /* SPE | MSTR */
}
static int wl_xfer(const uint8_t *tx, uint8_t *rx, int n)      /* tx 0 = clock out FF; 0 ok, -1 timeout */
{
    for (int i = 0; i < n; i++) {
        uint32_t t0 = ms_now();
        REG8(SP(0x04)) = tx ? tx[i] : 0xFF;
        while (!(REG8(SP(0x03)) & 0x80u)) { if (ms_now() - t0 > 20) return -1; }
        { uint8_t v = REG8(SP(0x04)); if (rx) rx[i] = v; }
    }
    return 0;
}
static void wl_off(void)
{
    pin_out(2, 1, 0); pin_out(2, 4, 0);                 /* nHIB low, nRESET low, then supply off (stock FUN_2024eec8) */
    wait_ms((boot_flags & BF_QUICK) ? 5 : 200);
    pin_out(2, 0, 0);
    REG8(SP(0x00)) = 0x00;
    pin_port(4, 0x00F0);
    pin_in(2, 0); pin_in(2, 1); pin_in(2, 4);
    REG8(STBCR10) = REG8(STBCR10) | 0x40u; (void)REG8(STBCR10);
}
static int wl_wait_irq(uint32_t ms)
{
    uint32_t t0 = ms_now();
    while (!pin_get(2, 5)) { if (ms_now() - t0 >= ms || test_expired()) return 0; bg_poll(); }
    return 1;
}
/* one message of the module: 8-byte header (sync BA DC CD AB, opcode, length) + body; -> body length, <0 error */
static int wl_read_msg(uint16_t *op, uint8_t *body, int max)
{
    static const uint8_t cnys[4] = { 0x65, 0x87, 0x78, 0x56 };
    uint8_t h[8], w[4] = { 0, 0, 0, 0 }; int len, i;
    if (wl_xfer(cnys, 0, 4)) return -1;
    /* the sync word as the real module sends it (m_wlan.c is_sync; radio 2026-12-07: the exact match never hit):
     * bit 7 of bytes 0, 1, 3 undefined, the low bits of byte 0 may carry a sequence number; it may come twice */
#define WL_SYNC(b) ((((b)[0] & 0x7F) == 0x3A || ((b)[0] & 0x7C) == 0x3C) && ((b)[1] & 0x7F) == 0x5C && (b)[2] == 0xCD && ((b)[3] & 0x7F) == 0x2B)
    for (i = 0; i < 1024; i++) {
        w[0] = w[1]; w[1] = w[2]; w[2] = w[3];
        if (wl_xfer(0, &w[3], 1)) return -1;
        if (i >= 3 && WL_SYNC(w)) break;
    }
    if (i >= 1024) return -2;
    for (i = 0; ; i++) {
        if (wl_xfer(0, h, 4)) return -1;
        if (!WL_SYNC(h)) break;
        if (i >= 4) return -2;
    }
    *op = (uint16_t)(h[0] | h[1] << 8); len = h[2] | h[3] << 8;
    if (len > max) return -3;
    if (wl_xfer(0, body, len)) return -1;
    return len;
}
int t_wlan(struct tctx *c)
{
    static const uint8_t getver[16] = { 0x21, 0x43, 0x34, 0x12, 0x66, 0x84, 0x08, 0x00, 0x00, 0x00, 0x01, 0x00, 0x0C, 0x00, 0x14, 0x00 };
    uint8_t b[64]; uint16_t op = 0; int n, quick = boot_flags & BF_QUICK;
    if (wlan_active()) return t_skip(c, "the WLAN driver has the module powered (wlan off first)");     /* module WLAN */
    pin_in(2, 5);
    wl_spi_open();
    pin_out(2, 4, 0); pin_out(2, 1, 0); pin_out(2, 0, 1);       /* reset low, hibernate, supply on */
    wait_ms(5);
    pin_out(2, 4, 1);
    wait_ms(25);
    pin_out(2, 1, 1);                                           /* nHIB high: the network processor boots */
    if (!wl_wait_irq(quick ? 300 : 1500)) { wl_off(); return t_fail(c, "no WI_IRQ (P2_5) within %d ms of power-up: module silent", quick ? 300 : 1500); }
    n = wl_read_msg(&op, b, sizeof b);
    if (n < 0) { wl_off(); return t_fail(c, "WI_IRQ high but no message on RSPI1 (%s)", n == -1 ? "SPI timeout" : n == -2 ? "no sync word" : "length"); }
    if (op != 0x0008) { wl_off(); return t_fail(c, "first message opcode %04x, expected 0008 (init complete)", op); }
    if (wl_xfer(getver, 0, 16) || !wl_wait_irq(500)) { wl_off(); return t_fail(c, "init complete ok, no answer to the version request in 500 ms"); }
    n = wl_read_msg(&op, b, sizeof b);
    wl_off();
    if (n < 36 || op != 0x0466) return t_fail(c, "version reply: opcode %04x length %d (expected 0466, 36)", op, n);
    /* body: 8 status + {status, id, option, len} + 20 bytes; stock compares bytes 4..15 of those 20 */
    return t_pass(c, "init complete, version %u.%u.%u.%u / %u.%u.%u.%u / %u.%u.%u.%u, powered down", b[20], b[21], b[22], b[23],
                  b[24], b[25], b[26], b[27], b[28], b[29], b[30], b[31]);
}

/* ---- Bluetooth HRM1016: BTPWS P4_10, BTRST P4_11 (low = reset), SCIF4 on P7_1/P7_2 function 4, 76800 ---- */
static int bt_frame(uint8_t *f, int max, uint32_t ms)          /* -> length of `FE F1 .. FD` content (cmd + payload), 0 = none */
{
    uint32_t t0 = ms_now(); uint8_t b[16]; int st = 0, n = 0;
    for (;;) {
        int k = uart_get(4, b, sizeof b);
        for (int i = 0; i < k; i++) {
            if (st == 0) st = b[i] == 0xFE;
            else if (st == 1) { st = b[i] == 0xF1 ? 2 : b[i] == 0xFE; n = 0; }
            else if (b[i] == 0xFD) return n;
            else if (n < max) f[n++] = b[i];
        }
        if (!k) { if (ms_now() - t0 >= ms || test_expired()) return 0; bg_poll(); }
    }
}
static void bt_off(void)
{
    uart_close(4);
    pin_port(7, 0x0006);
    pin_out(4, 11, 0); pin_out(4, 10, 0);
    pin_in(4, 11); pin_in(4, 10);
}
int t_bt(struct tctx *c)
{
    static const uint8_t ask[4] = { 0xFE, 0xF1, 0x0F, 0xFD };
    uint8_t f[40]; int n, up = 0, quick = boot_flags & BF_QUICK; uint32_t t0;
    pin_in(5, 8);
    pin_out(4, 11, 0); pin_out(4, 10, 1);
    wait_ms(4);
    pin_fn(7, 0x0006, 4);
    uart_open(4, 25);
    pin_out(4, 11, 1);
    t0 = ms_now();
    while (ms_now() - t0 < (quick ? 400u : 1000u) && !up) { n = bt_frame(f, sizeof f, 100); if (n >= 1 && f[0] == 0x15) up = 1; }
    if (!up) { int demp = pin_get(5, 8); bt_off(); return t_fail(c, "no start-up frame FE F1 15 on SCIF4 within 1 s (BT_DEMP %d): module silent", demp); }
    if (uart_put(4, ask, 4)) { bt_off(); return t_fail(c, "SCIF4 transmitter stuck"); }
    n = 0; t0 = ms_now();
    while (ms_now() - t0 < 300) { n = bt_frame(f, sizeof f - 1, 300); if (n >= 1 && f[0] == 0x0F) break; n = 0; }
    bt_off();
    if (n < 2) return t_fail(c, "module started (frame 15), no answer to the version request 0F in 300 ms");
    f[n] = 0;
    for (int i = n - 1; i > 0 && f[i] == ' '; i--) f[i] = 0;
    return t_pass(c, "start-up frame seen after %s, version '%s', powered down (radio never enabled)", "reset", (const char *)f + 1);
}

/* fault path (safe_state): whatever a test left powered goes off; pins that are not outputs are not touched */
void periph_all_off(void)
{
    static const uint8_t pins[][2] = { { 11, 1 }, { 11, 0 }, { 2, 1 }, { 2, 0 }, { 4, 10 } };
    extern int diag_led_mode;
    for (unsigned i = 0; i < sizeof pins / sizeof pins[0]; i++) {
        uint16_t m = (uint16_t)(1u << pins[i][1]);
        if (!(REG16(GPIO_PM(pins[i][0])) & m) && !(REG16(GPIO_PMC(pins[i][0])) & m)) REG32(GPIO_PSR(pins[i][0])) = (uint32_t)m << 16;
    }
    if (diag_led_mode == 3) diag_led_mode = 1;
}
