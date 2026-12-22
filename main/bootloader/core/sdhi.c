/* open705 bootloader - polled SDHI channel 0 driver (SDHC/SDXC and SDSC memory cards, 4-bit, default speed).
 *
 * Register use follows the stock firmware's driver ("RENESAS RZ/A1 SD Driver Ver4.0x" + Icom
 * device layer 0x20125be4..), see docs/HW_FACTS.md: 16-bit registers, 32-bit SD_BUF0, SD_CMD
 * encodings, SD_STOP/SD_SECCNT multi-block with controller auto-CMD12, alt-function 2 pin mux
 * on port 11 (PFC=1, PFCE=0, PFCAE=0, PIPC=1), STBCR12 = 0xF0, SDPWS via PSR11.
 * Differences from stock (deliberate): polled instead of interrupt driven, PIO only, no CMD6
 * high-speed switch (stays at P1/4 = 16 MHz), clock left running between commands. */
#include "svc.h"

#define SDHI        0xE804E000u
#define SD_CMD      REG16(SDHI + 0x00)
#define SD_ARG0     REG16(SDHI + 0x04)
#define SD_ARG1     REG16(SDHI + 0x06)
#define SD_STOP     REG16(SDHI + 0x08)
#define SD_SECCNT   REG16(SDHI + 0x0A)
#define SD_RESP(n)  REG16(SDHI + 0x0C + 2 * (n))
#define SD_RESP32   REG32(SDHI + 0x0C)
#define SD_INFO1    REG16(SDHI + 0x1C)
#define SD_INFO2    REG16(SDHI + 0x1E)
#define SD_INFO1_MASK REG16(SDHI + 0x20)
#define SD_INFO2_MASK REG16(SDHI + 0x22)
#define SD_CLK_CTRL REG16(SDHI + 0x24)
#define SD_SIZE     REG16(SDHI + 0x26)
#define SD_OPTION   REG16(SDHI + 0x28)
#define SD_BUF0     REG32(SDHI + 0x30)
#define SDIO_MODE   REG16(SDHI + 0x34)
#define SDIO_INFO1  REG16(SDHI + 0x36)
#define SDIO_INFO1_MASK REG16(SDHI + 0x38)
#define CC_EXT_MODE REG16(SDHI + 0xD8)
#define SOFT_RST    REG16(SDHI + 0xE0)
#define EXT_SWAP    REG16(SDHI + 0xF0)
#define STBCR12     REG8(0xFCFE0444u)

#define I1_RESP 0x0001
#define I1_ACC  0x0004
#define I1_REM  0x0008          /* SD_CD removal   (latched, write 0 to clear) */
#define I1_INS  0x0010          /* SD_CD insertion (latched, write 0 to clear) */
#define I1_CD   0x0020          /* SD_CD state: 1 = card present */
#define I2_ERR  0x807F
#define I2_BRE  0x0100
#define I2_BWE  0x0200
#define I2_SCLKDIVEN 0x2000
#define I2_CBSY 0x4000

int sd_ready, sd_err_step;
#if SDHI_FAST                        /* (v89: product firmware only - the bootloader's image stays byte for byte what it was) */
uint32_t sd_clk_khz;                 /* SD clock after sd_init: 16000 (default speed) or 32000 (high speed) */
static void high_speed(void);
/* v90 (radio, v89: a watchdog reset during a 32 MiB `sd put2` - no feed for 87 ms, PCs in ms_now): a card may stay busy (programming,
 * DAT0 low) up to 250 ms (SDHC) / 500 ms (SDXC) after a write, and these waits poll for up to 1..3 s. The firmware's watchdog (~126 ms)
 * is fed from inside every SD wait, as delay_ms / delay_us do (rtcore/plat.c); the waits stay bounded by their own time-outs, and
 * wdt_feed itself stops feeding when the 1 kHz tick stands (the hang detector). The bootloader runs no watchdog: no feed there. */
void wdt_feed(void);
#define SD_FEED() wdt_feed()
#else
#define SD_FEED() ((void)0)
#endif
static int sd_hw_on;                 /* SDHI module clock on: the registers may be read */
uint32_t sd_err_info;
static uint32_t rca, hc, nsect;

static int fail(int step) { sd_err_step = step; sd_err_info = (uint32_t)SD_INFO2 << 16 | SD_INFO1; return -step; }

static void rmw16(uint32_t reg, uint16_t mask, uint16_t val)
{
    REG16(reg) = (uint16_t)((REG16(reg) & ~mask) | val);
}

/* stock per-pin sequence (FUN_20125c28 / init device function): alt function 2, PIPC = 1 */
static void pinmux(unsigned pin, int bidir)
{
    uint16_t b = (uint16_t)(1u << pin);
    rmw16(GPIO_PIBC(11), b, 0);
    rmw16(GPIO_PBDC(11), b, 0);
    rmw16(GPIO_PM(11), b, b);
    rmw16(GPIO_PMC(11), b, 0);
    rmw16(GPIO_PIPC(11), b, 0);
    rmw16(GPIO_PBDC(11), b, bidir ? b : 0);
    rmw16(GPIO_PFC(11), b, b);
    rmw16(GPIO_PFCE(11), b, 0);
    rmw16(GPIO_PFCAE(11), b, 0);
    rmw16(GPIO_PIPC(11), b, b);
    rmw16(GPIO_PMC(11), b, b);
}

static int wait_info1(uint16_t bit, uint32_t ms)
{
    uint32_t t0 = ms_now(), cap = ms * 20000u + 20000u;
    for (;;) {
        if (SD_INFO2 & I2_ERR) return -1;
        if (SD_INFO1 & bit) { SD_INFO1 = (uint16_t)~bit; return 0; }
        if (ms_now() - t0 > ms || !cap--) return -2;
        if (!(cap & 0xFFu)) SD_FEED();
    }
}
static int wait_info2(uint16_t bit, uint32_t ms)
{
    uint32_t t0 = ms_now(), cap = ms * 20000u + 20000u;
    for (;;) {
        uint16_t s = SD_INFO2;
        if (s & I2_ERR) return -1;
        if (s & bit) { SD_INFO2 = (uint16_t)~bit; return 0; }
        if (ms_now() - t0 > ms || !cap--) return -2;
        if (!(cap & 0xFFu)) SD_FEED();
    }
}
static void clear_err(void) { uint16_t e = SD_INFO2 & I2_ERR; SD_INFO2 = (uint16_t)~e; }

static int cmd(uint16_t c, uint32_t arg, uint32_t ms)
{
    uint32_t cap = 10000;
    SD_ARG0 = (uint16_t)arg; SD_ARG1 = (uint16_t)(arg >> 16);
    while (!(SD_INFO2 & I2_SCLKDIVEN)) if (!cap--) return -3;
    SD_CMD = c;
    int r = wait_info1(I1_RESP, ms);
    if (r) { clear_err(); SD_INFO1 = (uint16_t)~I1_RESP; }
    return r;
}
static int cmd_r1(uint16_t c, uint32_t arg, uint32_t ms)
{
    if (cmd(c, arg, ms)) return -1;
    return (SD_RESP32 & 0xFDFFE008u) ? -1 : 0;
}
static int acmd(uint16_t c, uint32_t arg)
{
    if (cmd_r1(0x0037, rca << 16, 100)) return -1;
    return cmd_r1(c, arg, 100);
}
static int wait_tran(void)
{
    uint32_t t0 = ms_now();
    for (;;) {
        if (cmd(0x000D, rca << 16, 100) == 0 && (SD_RESP32 & 0x1E00u) == 0x0800u) return 0;
        if (ms_now() - t0 > 2000) return -1;
        SD_FEED();
    }
}

/* error recovery as in the stock read/write paths */
static void recover(void)
{
    clear_err();
    if (SD_INFO2 & I2_CBSY) {
        uint16_t opt, clk;
        SD_STOP = 1; wait_info1(I1_ACC, 1000);
        opt = SD_OPTION; clk = SD_CLK_CTRL;
        SOFT_RST = 6; SOFT_RST = 7; SD_STOP = 0;
        SD_OPTION = opt; SD_CLK_CTRL = clk;
    }
    SD_STOP = 1; SD_STOP = 0;
    clear_err(); SD_INFO1 = (uint16_t)~(I1_RESP | I1_ACC);
    if (cmd(0x000D, rca << 16, 100) || (SD_RESP32 & 0x1E00u) != 0x0800u) cmd(0x000C, rca << 16, 1000);
    clear_err();
}

int sd_init(void)
{
    uint16_t csd[8];
    int v2 = 0, i;
    sd_ready = 0; rca = 0;

    STBCR12 = 0xF0; (void)STBCR12;                       /* module clock on (stock value) */
    sd_hw_on = 1;
    pinmux(4, 0); pinmux(5, 0);                          /* CD, WP as SDHI function pins */
    pinmux(7, 1); pinmux(8, 0); pinmux(9, 1);            /* D0, CLK, CMD (1-bit phase) */
    /* card power: P11_3 = SDPWS high. Stock: power-on port config FUN_2011c458 writes PM11 = 0x0EF0
     * (P11_0..3 outputs) and P11 = 0x0001, standby FUN_2011c158 writes PM11 = 0x0EFD (P11_3 input),
     * the SD init writes PSR11 = 0x00080008. Output + high here is the stock running state. */
    rmw16(GPIO_PMC(11), SDPWS_BIT, 0);
    REG32(GPIO_PSR(11)) = 0x00080008u;
    rmw16(GPIO_PM(11), SDPWS_BIT, 0);
    delay_ms(50);

    SD_INFO1_MASK = 0x031D; SD_INFO2_MASK = 0x8B7F; SDIO_INFO1_MASK = 0xC007; SDIO_MODE = 0;
    SD_INFO1 = SD_INFO1 & 0xFFFA; SD_INFO2 = 0; SDIO_INFO1 = 0;
    SOFT_RST = 6; SOFT_RST = 7;
    SD_OPTION = 0x00BE; EXT_SWAP = 0;
    SD_OPTION = (SD_OPTION & 0xFFF0) | 8;

    log_printf("sd: card-detect %s (SD_INFO1=%04x)", (SD_INFO1 & I1_CD) ? "present" : "ABSENT", SD_INFO1);
    SD_OPTION = SD_OPTION | 0x8000;                      /* 1-bit bus */
    SD_CLK_CTRL = 0x0140;                                /* P1/256 = 250 kHz identification clock */
    delay_ms(2);
    SD_INFO1 = SD_INFO1 & 0xFFF8; SD_INFO2 = 0; CC_EXT_MODE = CC_EXT_MODE & (uint16_t)~2u; EXT_SWAP = 0;

    for (i = 0; i < 3; i++) { SD_ARG0 = 0; SD_ARG1 = 0; SD_CMD = 0x0000; if (wait_info1(I1_RESP, 100) == 0) break; clear_err(); }
    if (i == 3) return fail(1);
    if (cmd(0x0408, 0x1AA, 100) == 0 && (SD_RESP(1) & 0xF000) == 0 && (SD_RESP(0) & 0xFF) == 0xAA) v2 = 1;
    else { SD_ARG0 = 0; SD_ARG1 = 0; SD_CMD = 0x0000; wait_info1(I1_RESP, 100); clear_err(); }
    for (i = 0; i < 400; i++) {
        if (cmd(0x0037, 0, 100)) return fail(2);
        if (cmd(0x0069, 0x00100000u | (v2 ? 0x40000000u : 0), 100)) return fail(3);
        if (SD_RESP(1) & 0x8000) break;
        delay_ms(5);
    }
    if (i == 400) return fail(4);
    if (cmd(0x0002, 0, 100)) return fail(5);
    for (i = 0; i < 3 && !rca; i++) { if (cmd(0x0003, 0, 100)) return fail(6); rca = SD_RESP(1); }
    if (!rca) return fail(6);
    if (cmd(0x0009, rca << 16, 100)) return fail(7);
    for (i = 0; i < 8; i++) csd[i] = SD_RESP(i);
    /* R2 lands as CSD[127:8] in RESP7..RESP0 (the CRC byte is dropped) */
    {
        uint8_t b[16];
        /* b[0] = CSD[127:120] ... b[14] = CSD[15:8]; RESP7 holds only bits 127..120 in its low byte */
        b[0] = (uint8_t)csd[7];
        for (i = 1; i < 15; i++) b[i] = (i & 1) ? (uint8_t)(csd[7 - (i + 1) / 2] >> 8) : (uint8_t)csd[7 - i / 2];
        hc = (b[0] >> 6) == 1;
        if (hc) {
            uint32_t c_size = ((uint32_t)(b[7] & 0x3F) << 16) | ((uint32_t)b[8] << 8) | b[9];
            nsect = (c_size + 1) * 1024u;
        } else {
            uint32_t bl = b[5] & 0xF;
            uint32_t c_size = ((uint32_t)(b[6] & 3) << 10) | ((uint32_t)b[7] << 2) | (b[8] >> 6);
            uint32_t mult = ((uint32_t)(b[9] & 3) << 1) | (b[10] >> 7);
            nsect = ((c_size + 1) << (mult + 2)) << (bl - 9);
        }
    }
    if (hc && !v2) return fail(8);
    SD_CLK_CTRL = 0x0101;                                /* P1/4 = 16 MHz, default speed */
    if (cmd_r1(0x0007, rca << 16, 1000)) return fail(9);
    if (cmd_r1(0x0010, 0x200, 100)) return fail(10);
    if (acmd(0x0046, 2)) return fail(11);                /* ACMD6: 4-bit bus */
    pinmux(6, 1); pinmux(7, 1); pinmux(8, 0); pinmux(9, 1); pinmux(10, 1); pinmux(11, 1);
    SD_OPTION = SD_OPTION & 0x7FFF;
    acmd(0x006A, 0);                                     /* ACMD42: disconnect DAT3 pull-up (as stock) */
    clear_err();
    SD_SIZE = 0x0200;
    sd_ready = 1;
#if SDHI_FAST
    sd_clk_khz = 16000;
    if (v2) high_speed();
#endif
    return 0;
}

#if SDHI_FAST
/* 20261221v89 (product firmware only, -DSDHI_FAST=1; the bootloader keeps default speed): SD high-speed mode, SD_CLK = P1/2 = 32 MHz.
 * Hardware (SM p.85, MAIN UNIT 7/8): microSD J831 with DAT0..3 / CMD / CLK all wired to SDHI0 (P11_6..11), 22 R series R846..R852, 100k
 * pull-ups R840..R844, TVS RCLAMP1521P D832..D838, card supply SD3R3V = H3R3V switched by Q802 (SDPWS): 3.3 V signalling only, so SDR25
 * (high speed, up to 50 MHz) is the ceiling - no UHS-I (1.8 V). P1 = 64 MHz (docs/HW_FACTS.md) and the SD_CLK_CTRL divider goes down to
 * /2 (DIV = 0x00; Linux runs r7s72100 SDHI with MMC_CAP_SD_HIGHSPEED the same way) = 32 MHz, over the 25 MHz of default speed: the card is
 * switched to high speed first (CMD6 function group 1 = 1). Steps, each with a way back:
 *   CMD6 mode 0 (check): the card must list function 1 in group 1 - else stay at 16 MHz;
 *   CMD6 mode 1 (switch): the status must report function 1 selected - else stay at 16 MHz;
 *   sector 0 read at 16 MHz, again at 32 MHz: both reads must work and agree - else back to 16 MHz (a card in high-speed mode is fine
 *   at 16 MHz), logged. */
static uint8_t sw_st[64], v_a[512], v_b[512];
static int cmd6(uint32_t arg)
{
    int r = -1;
    if (wait_tran()) return -1;
    SD_SIZE = 64;
    if (cmd_r1(0x1C06, arg, 100) == 0 && wait_info2(I2_BRE, 100) == 0) {    /* CMD6 SWITCH_FUNC: R1, 64-byte read (extended command mode) */
        for (int i = 0; i < 16; i++) { uint32_t w = SD_BUF0; memcpy(sw_st + 4 * i, &w, 4); }
        r = wait_info1(I1_ACC, 100);
    }
    SD_SIZE = 0x0200;
    if (r) recover();
    return r;
}
static void sd_clk(uint16_t v)
{
    uint32_t cap = 10000;
    while (!(SD_INFO2 & I2_SCLKDIVEN) && cap--) { }
    SD_CLK_CTRL = v & 0x00FF;                            /* SCLKEN off, then the new divider on */
    SD_CLK_CTRL = v;
}
static void high_speed(void)
{
    const char *why = 0;
    if (cmd6(0x00FFFFF1u)) why = "CMD6 check failed";
    else if (!(sw_st[13] & 0x02)) why = "card has no high-speed function";
    else if (cmd6(0x80FFFFF1u)) why = "CMD6 switch failed";
    else if ((sw_st[16] & 0x0F) != 1) why = "card did not switch";
    if (why) { log_printf("sd: default speed, 16 MHz (%s)", why); return; }
    delay_ms(1);
    if (sd_read(0, v_a, 1)) { log_printf("sd: high-speed mode, but a read at 16 MHz failed: 16 MHz kept"); return; }
    sd_clk(0x0100);                                      /* P1/2 = 32 MHz */
    if (sd_read(0, v_b, 1) || memcmp(v_a, v_b, 512)) {
        sd_clk(0x0101); recover();
        log_printf("sd: 32 MHz read check FAILED: back to 16 MHz");
        return;
    }
    sd_clk_khz = 32000;
    log_printf("sd: high-speed mode, SD clock 32 MHz (P1/2), 4-bit");
}
#endif

uint32_t sd_sectors(void) { return nsect; }

static int xfer(uint32_t lba, uint8_t *buf, uint32_t n, int wr)
{
    uint32_t a = hc ? lba : lba << 9;
    uint16_t rdy = wr ? I2_BWE : I2_BRE;
    SD_SIZE = 0x0200;
#if SDHI_FAST
    if (wr && wait_tran()) return -20;                  /* (v89 firmware: every write ends in tran (below), every read leaves the card in tran: a read needs no CMD13) */
#else
    if (wait_tran()) return -20;
#endif
    if (n == 1) { SD_STOP = 0; if (cmd_r1(wr ? 0x0018 : 0x0011, a, 100)) return -21; }
    else {
        if (wr && acmd(0x0057, n)) return -22;           /* ACMD23 pre-erase count, as stock */
        SD_STOP = 0x0100; SD_SECCNT = (uint16_t)n;       /* controller issues CMD12 itself */
        if (cmd_r1(wr ? 0x0019 : 0x0012, a, 100)) return -23;
    }
    for (uint32_t b = 0; b < n; b++) {
        if (wait_info2(rdy, 1000)) return -24;
        if (((uintptr_t)buf & 3) == 0) {
            uint32_t *w = (uint32_t *)(void *)buf;
            if (wr) for (int i = 0; i < 128; i++) SD_BUF0 = w[i];
            else    for (int i = 0; i < 128; i++) w[i] = SD_BUF0;
        } else {
            for (int i = 0; i < 128; i++) {
                uint32_t v;
                if (wr) { memcpy(&v, buf + 4 * i, 4); SD_BUF0 = v; }
                else    { v = SD_BUF0; memcpy(buf + 4 * i, &v, 4); }
            }
        }
        buf += 512;
    }
    if (wait_info1(I1_ACC, wr ? 3000 : 1000)) return -25;
#if SDHI_FAST
    if (wr && wait_tran()) return -26;                  /* (v89 firmware: after a read the card is back in tran by itself; the next command's wait_tran checks) */
#else
    if (wait_tran()) return -26;
#endif
    return 0;
}

static int rw(uint32_t lba, uint8_t *buf, uint32_t count, int wr)
{
    if (!sd_ready) return -1;
    while (count) {
        uint32_t n = count < 3 ? 1 : (count > 256 ? 256 : count);    /* stock: single-block commands below 3 blocks */
        int r = xfer(lba, buf, n, wr);
        if (r) {
            sd_err_step = -r; sd_err_info = (uint32_t)SD_INFO2 << 16 | SD_INFO1;
            recover();
            r = xfer(lba, buf, n, wr);                   /* one retry after recovery */
            if (r) { recover(); return r; }
        }
        lba += n; buf += n * 512; count -= n;
    }
    return 0;
}
int sd_read(uint32_t lba, uint8_t *buf, uint32_t count) { return rw(lba, buf, count, 0); }
int sd_write(uint32_t lba, const uint8_t *buf, uint32_t count) { return rw(lba, (uint8_t *)(uintptr_t)buf, count, 1); }

/* Card-detect since the last call: SD_EV_REMOVED / SD_EV_INSERTED (the latched SD_INFO1 events, cleared
 * here) and SD_EV_PRESENT (the SD_CD level now). 0 while the SDHI is off. */
int sd_card_poll(void)
{
    uint16_t v;
    if (!sd_hw_on) return 0;
    v = SD_INFO1;
    if (v & (I1_REM | I1_INS)) SD_INFO1 = (uint16_t)~(I1_REM | I1_INS);
    return ((v & I1_REM) ? SD_EV_REMOVED : 0) | ((v & I1_INS) ? SD_EV_INSERTED : 0) | ((v & I1_CD) ? SD_EV_PRESENT : 0);
}
/* the card is gone: no more transfers until sd_init() */
void sd_gone(void) { sd_ready = 0; nsect = 0; }

/* card rail off and the SDHI pins released: the stock standby state (FUN_2011c158: P11_3 an input) */
void sd_off(void)
{
    sd_ready = 0; sd_hw_on = 0;
    rmw16(GPIO_PMC(11), 0x0FF0, 0);                      /* SD pins: port mode ... */
    rmw16(GPIO_PM(11), 0x0FF8, 0x0FF8);                  /* ... inputs, SDPWS (P11_3) too: the rail switches off */
    rmw16(GPIO_PIPC(11), 0x0FF0, 0);
    STBCR12 = 0xFF; (void)STBCR12;                       /* module clock off (reset value) */
}
