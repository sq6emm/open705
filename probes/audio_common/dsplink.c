/* open705 probes - IF-DSP command link + receive word set (see dsplink.h, docs/RX_CONTROL.md) */
#include "dsplink.h"

#define RSPI3      0xE800E000u
#define SPCR       REG8(RSPI3 + 0x00)
#define SSLP       REG8(RSPI3 + 0x01)
#define SPPCR      REG8(RSPI3 + 0x02)
#define SPSR       REG8(RSPI3 + 0x03)
#define SPDR8      REG8(RSPI3 + 0x04)
#define SPSCR      REG8(RSPI3 + 0x08)
#define SPBR       REG8(RSPI3 + 0x0A)
#define SPDCR      REG8(RSPI3 + 0x0B)
#define SPCKD      REG8(RSPI3 + 0x0C)
#define SSLND      REG8(RSPI3 + 0x0D)
#define SPND       REG8(RSPI3 + 0x0E)
#define SPCMD0     REG16(RSPI3 + 0x10)
#define SPBFCR     REG8(RSPI3 + 0x20)
#define SPBFDR     REG16(RSPI3 + 0x22)
#define STBCR10    REG8(0xFCFE043Cu)
#define US(n)      ((n) * 384u)

uint32_t dl_sent, dl_refused;
static uint8_t pibc7_was;

static void dl_rmw16(uint32_t a, uint16_t clr, uint16_t set) { REG16(a) = (uint16_t)((REG16(a) & ~clr) | set); }
static void gap(uint32_t us) { uint32_t t0 = pr_cycles(); while (pr_cycles() - t0 < US(us)) { } }

int dl_hsk0(void) { return (REG16(GPIO_PPR(7)) >> 6) & 1u; }

void dl_init(void)
{
    STBCR10 = (uint8_t)(STBCR10 & ~0x10u); (void)STBCR10;                  /* RSPI3 clock */
    pibc7_was = (uint8_t)((REG16(GPIO_PIBC(7)) >> 6) & 1u);
    dl_rmw16(GPIO_PIBC(7), 0, 0x0040);                                        /* HSK0 readable (stock port set-up: PIBC7 = 0x17D0) */
    dl_rmw16(GPIO_PBDC(3), 0x000F, 0);                                        /* stock FUN_20119304 from here on */
    dl_rmw16(GPIO_PFC(3), 0, 0x000F); dl_rmw16(GPIO_PFCE(3), 0, 0x000F); dl_rmw16(GPIO_PFCAE(3), 0, 0x000F);
    dl_rmw16(GPIO_PIPC(3), 0, 0x000F); dl_rmw16(GPIO_PMC(3), 0, 0x000F);
    SPCR = 0; SPCR = 0x08;                                                 /* master */
    SPPCR = 0x20; SPBR = 1; SPDCR = 0x20;                                  /* P1 64 MHz / (2 * 2 * 8) = 2 Mbit/s, byte access */
    SPCKD = 0; SSLND = 0; SPND = 0; SPSCR = 0;
    SPCMD0 = 0xE70C; SPSCR = 0;                                            /* 8 bit, MSB first, mode 0, divide by 8 */
    SPBFCR = 0xF2; SPBFCR = 0x32;                                          /* FIFOs reset; receive trigger 4 bytes */
    SSLP = 0;
    SPCR = 0x08;
}

void dl_off(void)
{
    SPCR = 0x08; SPCR = 0;
    dl_rmw16(GPIO_PMC(3), 0x000F, 0); dl_rmw16(GPIO_PIPC(3), 0x000F, 0);
    if (!pibc7_was) dl_rmw16(GPIO_PIBC(7), 0x0040, 0);
    STBCR10 = (uint8_t)(STBCR10 | 0x10u); (void)STBCR10;
}

/* four bytes out, four in. differs from stock: SPCR = 0x48 instead of 0xE8 (no interrupt enables),
 * the receive count is polled. */
static int xfer(uint32_t tx, uint32_t *rx)
{
    uint32_t t0, v = 0;
    SPCR = 0x48;
    SPDR8 = (uint8_t)(tx >> 24); SPDR8 = (uint8_t)(tx >> 16); SPDR8 = (uint8_t)(tx >> 8); SPDR8 = (uint8_t)tx;
    t0 = pr_cycles();
    while ((SPBFDR & 0x3Fu) < 4u)
        if (pr_cycles() - t0 > US(2000)) { SPCR = 0x08; SPBFCR = 0xF2; SPBFCR = 0x32; return DL_E_SHIFT; }
    for (int i = 0; i < 4; i++) v = (v << 8) | SPDR8;
    SPCR = 0x08;
    if (rx) *rx = v;
    return DL_OK;
}

int dl_allowed(uint32_t w)
{
    static const uint8_t ok[] = { 0x00, 0x01, 0x02, 0x11, 0x13, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x27, 0x40, 0x41, 0x42, 0x43,
                                  0x44, 0x45, 0x46, 0x50, 0x51, 0x52, 0x57, 0x58, 0x59, 0x61, 0x62, 0x71, 0xE0 };
    uint32_t op = w >> 24, i;
    for (i = 0; i < sizeof ok && ok[i] != op; i++) { }
    if (i == sizeof ok) return 0;
    if (op == 0x00 && (w & 0x00998418u)) return 0;                         /* TX 23, bits 20 / 19, CW key 16, FSK key 15, routing 10, TX modulation 4, tone key 3 */
    if (op == 0x22) {                                                      /* byte 2 = TRANSMIT mode: only "same as receive", receive modes of this file */
        uint32_t txm = (w >> 16) & 0xFFu, rxm = (w >> 8) & 0xFFu, lo = w & 0xFFu;
        if (txm != rxm || !(rxm <= 0x03u || rxm == 0x0Au) || (lo != 0x00u && lo != 0x13u)) return 0;
    }
    if (op == 0x40 && w != 0x4007BDEFu) return 0;                          /* only the stock default (meaning not traced) */
    if (op == 0x02 && (w & 0xB0u) != 0xA0u) return 0;                      /* FPGA boot-select field must stay "run" */
    if ((op == 0x58 || op == 0x59) && (w & 0x00FFFFFFu)) return 0;         /* TX audio levels / monitor */
    if (op == 0xE0 && (w & 0x00FFFFF8u)) return 0;
    return 1;
}

int dl_send(uint32_t w)
{
    uint32_t t0 = pr_cycles(); int r;
    if (!dl_allowed(w)) { dl_refused++; pr_printf("dsp link: word %08x REFUSED (not a receive word)", w); return DL_E_REFUSED; }
    while (dl_hsk0())                                                      /* stock never writes while the DSP holds a reply */
        if (pr_cycles() - t0 > US(2000)) return DL_E_BUSY;
    gap(5);
    r = xfer(w, 0);
    gap(30);                                                               /* stock: 0x3C0 timer counts before the next word */
    if (r == DL_OK) dl_sent++;
    return r;
}

int dl_poll(uint32_t *reply)
{
    uint32_t t0; int r;
    if (!dl_hsk0()) {
        gap(5);
        if ((r = xfer(0x80000000u, 0)) != DL_OK) return r;
        t0 = pr_cycles();
        while (!dl_hsk0())
            if (pr_cycles() - t0 > US(500)) return DL_E_NOREPLY;           /* stock gives up after about 167 us */
    }
    gap(5);
    r = xfer(0xFFFFFFFFu, reply);
    gap(dl_hsk0() ? 160 : 5);
    return r;
}

int dl_identity(unsigned rec, unsigned half, uint32_t *reply)
{
    uint32_t v = 0; int r = dl_send(0xE0000000u | (rec & 3u) << 1 | (half & 1u));
    if (r != DL_OK) return r;
    for (int i = 0; i < 18; i++) {                                         /* stock FUN_201195b0: 18 reads */
        if (dl_poll(&v) == DL_OK && (v >> 28) == 0xFu) { if (reply) *reply = v; return DL_OK; }
        pr_wdt_feed();
    }
    return DL_E_NOREPLY;
}

/* ------------------------------------------------------------------ receive word set
 * V = verbatim from the stock boot trace (blank settings: 14.100 MHz USB FIL2), D = derived from the
 * stock builder 0x20119cc8. */
static const uint32_t rx_defaults[] = {     /* V: the block stock sends once after the DSP started */
    0x00000000, 0x01000200, 0x020000A0, 0x11000000, 0x13000000, 0x20000000, 0x22000000, 0x2300FF00, 0x24000000,
    0x25000000, 0x27000000, 0x4007BDEF, 0x41000000, 0x42000000, 0x43000000, 0x44000000, 0x45000000, 0x46000000,
    0x50000000, 0x51000000, 0x52000000, 0x57000000, 0x58000000, 0x59000000, 0x61000000, 0x62000000, 0x71000000,
    0x020001A0, 0x01000201, 0x01001201 };

static const struct { const char *name; uint32_t w02, w11, w20, w22; } rx_modes[] = {
    { "?", 0, 0, 0, 0 },
    { "USB", 0x020001A4, 0x11000000, 0x2082986C, 0x22000013 },    /* all V */
    { "LSB", 0x020001A4, 0x11000000, 0x20C2986C, 0x22010113 },    /* D: mode code 01, "normal sideband" bit 22 */
    { "CW",  0x020001A6, 0x11000258, 0x20C29C22, 0x22020213 },    /* D, filter word LOW confidence: 350..850 Hz, pitch 600 */
    { "AM",  0x020001A5, 0x11000000, 0x20819078, 0x220A0A13 },    /* D, filter word LOW confidence: +-3 kHz */
};

static uint32_t cur_w01 = 0x01841651u;
static int tx_seq(const uint32_t *w, unsigned n, int dry)
{
    for (unsigned i = 0; i < n; i++) {
        if (dry) { pr_printf("  would send %08x%s", w[i], dl_allowed(w[i]) ? "" : "  <- REFUSED by the guard"); continue; }
        int r = dl_send(w[i]);
        if (r != DL_OK) { pr_printf("dsp link: word %08x failed (%d, HSK0=%d)", w[i], r, dl_hsk0()); return r; }
        pr_wdt_feed();
    }
    return DL_OK;
}

const char *rx_mode_name(int mode) { return rx_modes[mode >= RX_USB && mode <= RX_AM ? mode : 0].name; }
uint32_t rx_word_freq(uint32_t hz) { return 0x13000000u | ((hz / 100u) & 0x00FFFFFFu); }

int rx_start(int mode, uint32_t hz, uint32_t af, int dry)
{
    uint32_t op[20]; unsigned n = 0; int r;
    if (mode < RX_USB || mode > RX_AM || hz < RX_F_MIN || hz > RX_F_MAX || af > RX_AF_MAX) return DL_E_REFUSED;
    op[n++] = 0x00400306u;                  /* V  RX operate (bit 22), AGC on (8), one-shot re-init (9); bit 23 (TX) clear. Stock clears bit 9
                                             *    in its own state after sending and does NOT send the word again (trace): neither does the probe */
    op[n++] = rx_modes[mode].w02;           /*    speaker route 1, below 25 MHz (bit 2), mode class bits */
    if (rx_modes[mode].w11 != 0x11000000u) op[n++] = rx_modes[mode].w11;   /* carrier offset (CW pitch); stock sends a word only when it differs from the default block */
    op[n++] = rx_word_freq(hz);             /* D  dial frequency / 100 Hz */
    op[n++] = rx_modes[mode].w20;           /*    passband edges */
    op[n++] = rx_modes[mode].w22;           /*    mode codes */
    op[n++] = 0x2300FF07u;                  /* V  RF gain max, AGC time constant 7 (MID) */
    op[n++] = 0x24078080u;                  /* V  NB parameters (NB itself off) */
    op[n++] = 0x4201C222u;                  /* V  RTTY mark/shift defaults */
    op[n++] = 0x43003C00u;                  /* V  CW pitch 600 Hz */
    op[n++] = 0x44000000u;                  /* D  no beep (stock sends 44320000 here = power-on beep, and 44000000 after the gate is open) */
    op[n++] = 0x45800000u;                  /* V  speech idle */
    op[n++] = 0x50000000u | af;             /* D  beep 0, side tone 0, AF volume (stock 50808033) */
    op[n++] = 0x51808064u;                  /* V */
    op[n++] = 0x52000000u | af;             /* D  second output set, same volume */
    op[n++] = 0x572B2B00u;                  /* V */
    op[n++] = 0x01841651u;                  /* V  mute/hold bit 0 set */
    op[n++] = 0x01841650u;                  /* V */
    op[n++] = 0x01841E50u;                  /* V  AF gate open (bit 11) */
    pr_printf("%s %u Hz, AF volume %u/255: %u words%s", rx_modes[mode].name, hz, af, (unsigned)(sizeof rx_defaults / 4u) + n, dry ? " (dry run)" : "");
    if ((r = tx_seq(rx_defaults, sizeof rx_defaults / 4u, dry)) != DL_OK) return r;
    if ((r = tx_seq(op, n, dry)) != DL_OK) return r;
    cur_w01 = 0x01841E50u;
    return DL_OK;
}

int rx_retune(uint32_t hz)
{
    uint32_t w[3]; int r;
    if (hz < RX_F_MIN || hz > RX_F_MAX) return DL_E_REFUSED;
    w[0] = cur_w01 | 1u; w[1] = rx_word_freq(hz); w[2] = cur_w01;          /* stock pulses the hold bit around a change */
    r = tx_seq(w, 3, 0);
    return r;
}

int rx_volume(uint32_t af)
{
    uint32_t w[2] = { 0x50000000u | af, 0x52000000u | af };
    if (af > RX_AF_MAX) return DL_E_REFUSED;
    return tx_seq(w, 2, 0);
}

int rx_mute(void)
{
    uint32_t w[3] = { 0x01841651u, 0x50000000u, 0x52000000u };
    cur_w01 = 0x01841651u;
    return tx_seq(w, 3, 0);
}

int rx_unmute(uint32_t af)
{
    uint32_t w[3] = { 0x50000000u | af, 0x52000000u | af, 0x01841E50u };
    int r;
    if (af > RX_AF_MAX) return DL_E_REFUSED;
    r = tx_seq(w, 3, 0);
    if (r == DL_OK) cur_w01 = 0x01841E50u;  /* later retunes pulse the hold bit around THIS value (gate open) */
    return r;
}
