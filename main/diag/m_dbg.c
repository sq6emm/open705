/* open705 diagnostic firmware - hardware debug aids for the first sessions on a real radio.
 *   peek <addr> [n] [1|2|4]                 read memory / registers (n items, default 1 x 4 bytes); never writes
 *   i2c stat <ch>                           RIIC registers of the channel + the last timeout (step, flags)
 *   i2c lines <ch>                          SDA / SCL levels as the RIIC sees them
 *   i2c probe <ch> <addr>                   START + address + STOP
 *   i2c scan <ch>                           probe 0x08..0x77
 *   i2c rd <ch> <addr> <reg> <n> [reglen]   read n bytes (reglen 1 or 2 pointer bytes)
 *   i2c rate <ch> <mr1> <brl> <brh>         bus rate used from now on (default 0x18 19 16)
 *   i2c unstick <ch>                        up to 9 extra SCL clocks (ICCR1.CLO) while SDA is held low
 * Steps of `i2c stat`: 1 STOP, 2 TDRE before a byte, 3 TEND/NACK after a byte, 4 bus busy before START, 5 START,
 * 6 repeated START, 7 address|R, 8 data byte, 9 last data byte, 10 STOP after a read. */
#include "diag.h"
#include "i2c.h"
#include "fatfs/ff.h"
#include "fsg.h"

/* blmenu: make the bootloader stay in its menu after the next restart, without anybody holding POWER. The
 * bootloader runs \\OPEN705\\CMD.TXT once; a file whose command fails keeps it in the menu (and is retired as
 * CMD.ERR). The caller types `reboot` afterwards. */
int m_dbg_blmenu(void)
{
    static FIL f;
    static const char txt[] = "stay-in-the-menu\r\n";
    UINT w = 0;
    int fr;
    if (sd_use()) { dprintf("blmenu: no SD card"); return -1; }
    f_mkdir("/OPEN705");
    fr = f_open(&f, "/OPEN705/CMD.TXT", FA_WRITE | FA_CREATE_ALWAYS);
    if (fr == FR_OK) { fr = f_write(&f, txt, sizeof txt - 1, &w); if (f_close(&f) != FR_OK && fr == FR_OK) fr = -1; }
    if (fr != FR_OK || w != sizeof txt - 1) { dprintf("blmenu: \\OPEN705\\CMD.TXT could not be written (%d)", fr); return -1; }
    dprintf("blmenu: \\OPEN705\\CMD.TXT written - after `reboot` the bootloader stays in its menu (USB console)");
    return 0;
}

#define RB(ch)  (0xFCFEE000u + 0x400u * (uint32_t)(ch))
#define R8(ch, o) REG8(RB(ch) + (o))

static char *tok(char **p)
{
    char *s = *p, *t;
    while (*s == ' ') s++;
    t = s;
    while (*s && *s != ' ') s++;
    if (*s) *s++ = 0;
    *p = s;
    return t;
}
static int num(char **p, uint32_t *v) { char *t = tok(p); return *t ? parse_u32(t, v) : -1; }

/* a 32-bit WORD / address typed at the console: hex always, `0x` optional, upper or lower case, 1..8 digits (radio
 * 2026-12-08: `dsp word 22001300` went out as 014fb694 through the decimal-first parse_u32). 0 ok, -1 not a hex word */
int parse_hex32(const char *s, uint32_t *v)
{
    uint32_t r = 0; int n = 0;
    if (!s) return -1;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
    for (; *s; s++, n++) {
        unsigned d = *s >= '0' && *s <= '9' ? (unsigned)(*s - '0') : *s >= 'a' && *s <= 'f' ? (unsigned)(*s - 'a' + 10)
                   : *s >= 'A' && *s <= 'F' ? (unsigned)(*s - 'A' + 10) : 99u;
        if (d > 15u || n >= 8) return -1;
        r = r << 4 | d;
    }
    if (!n) return -1;
    *v = r; return 0;
}

/* dbg safestate | wdtreset | wdtreset2 : the parts of `reboot`, one at a time (the radio hung in it on 2026-12-07) */
void m_dbg_cmd(char *arg)
{
    char *sub = tok(&arg);
    if (streq(sub, "safestate")) { dprintf("dbg: safe_state() ..."); for (int i = 0; i < 100; i++) { bg_poll(); delay_us(1000); } safe_state(); dprintf("dbg: safe_state() returned"); }
    else if (streq(sub, "wdtreset")) { dprintf("dbg: plat_reset() (stock sequence) ..."); for (int i = 0; i < 100; i++) { bg_poll(); delay_us(1000); } plat_reset(); }
    else if (streq(sub, "wdtreset2")) {
        dprintf("dbg: watchdog reset, sequence of the Linux r7s72100 restart handler ...");
        for (int i = 0; i < 100; i++) { bg_poll(); delay_us(1000); }
        (void)REG8(0xFCFE0004u);                /* WRCSR must be read once before it is written */
        REG16(0xFCFE0004u) = 0xA500;            /* clear WOVF */
        REG16(0xFCFE0004u) = 0x5A5F;            /* reset enable */
        REG16(0xFCFE0002u) = 0x5A00;            /* counter 0 */
        REG16(0xFCFE0000u) = 0xA578;            /* start, fastest clock */
        for (uint32_t i = 0; i < 20000; i++) delay_us(1000);
        dprintf("dbg: NO RESET after 20 s: WTCSR %02x WTCNT %02x WRCSR %02x", REG8(0xFCFE0000u), REG8(0xFCFE0002u), REG8(0xFCFE0004u));
    }
    else if (streq(sub, "wait")) {              /* a stand-in for a long blocking job (subflash, ic553, dsp load): touches nothing */
        uint32_t ms = 0;
        if (num(&arg, &ms) || ms > 60000u) { dprintf("dbg wait <ms 0..60000>"); return; }
        for (uint32_t i = 0; i < ms; i++) { bg_poll(); delay_us(1000); }
        dprintf("dbg: waited %u ms", ms);
    }
    else dprintf("dbg safestate | wdtreset | wdtreset2 | wait <ms>");
}

void m_dbg_peek_cmd(char *arg)
{
    uint32_t a, n = 1, w = 4;
    if (parse_hex32(tok(&arg), &a)) { dprintf("peek <addr, hex> [n] [1|2|4]"); return; }
    if (!num(&arg, &n)) num(&arg, &w);
    if (n < 1 || n > 64 || (w != 1 && w != 2 && w != 4)) { dprintf("peek: n 1..64, width 1, 2 or 4"); return; }
    for (uint32_t i = 0; i < n; i++, a += w)
    {
        if (w == 1) dprintf("peek %08x = %02x", a, REG8(a));
        else if (w == 2) dprintf("peek %08x = %04x", a, REG16(a));
        else dprintf("peek %08x = %08x", a, REG32(a));
    }
}

static void stat(int ch)
{
    dprintf("i2c %d: CR1 %02x CR2 %02x MR1 %02x MR2 %02x MR3 %02x FER %02x SER %02x IER %02x SR1 %02x SR2 %02x BRL %02x BRH %02x",
            ch, R8(ch, 0x00), R8(ch, 0x04), R8(ch, 0x08), R8(ch, 0x0C), R8(ch, 0x10), R8(ch, 0x14), R8(ch, 0x18), R8(ch, 0x1C),
            R8(ch, 0x20), R8(ch, 0x24), R8(ch, 0x34), R8(ch, 0x38));
    dprintf("i2c %d: request-only mode %d, rate MR1 %02x BRL %u BRH %u; STBCR9 %02x; P1 %04x PM1 %04x PMC1 %04x PPR1 %04x", ch, i2c_req_mode(ch),
            i2c_cfg[ch][0], i2c_cfg[ch][1], i2c_cfg[ch][2], REG8(0xFCFE0438u), REG16(GPIO_P(1)), REG16(GPIO_PM(1)), REG16(GPIO_PMC(1)), REG16(GPIO_PPR(1)));
    dprintf("i2c last timeout: #%u ch %u step %u SR1 %02x SR2 %02x CR1 %02x CR2 %02x MR3 %02x req %u; extra clocks by recover(): %u", i2c_dbg.n, i2c_dbg.ch, i2c_dbg.step,
            i2c_dbg.sr1, i2c_dbg.sr2, i2c_dbg.cr1, i2c_dbg.cr2, i2c_dbg.mr3, i2c_dbg.req, i2c_dbg.unstuck);
}

void m_dbg_i2c_cmd(char *arg)
{
    char *sub = tok(&arg);
    uint32_t ch, a, reg, n, rl = 1;
    uint8_t buf[32];
    int r;
    if (!*sub || num(&arg, &ch) || ch > 3) { dprintf("i2c stat|lines|probe|scan|rd|rate|unstick <ch 0..3> ...  (m_dbg.c)"); return; }
    if (streq(sub, "stat")) { stat((int)ch); return; }
    if (streq(sub, "rate")) {
        uint32_t m, l, h;
        if (num(&arg, &m) || num(&arg, &l) || num(&arg, &h) || m > 0x78 || l > 31 || h > 31) { dprintf("i2c rate <ch> <mr1> <brl 0..31> <brh 0..31>"); return; }
        i2c_cfg[ch][0] = (uint8_t)m; i2c_cfg[ch][1] = (uint8_t)l; i2c_cfg[ch][2] = (uint8_t)h;
        dprintf("i2c %u: rate MR1 %02x BRL %u BRH %u from the next open", ch, m, l, h); return;
    }
    i2c_open((int)ch);
    if (streq(sub, "lines")) dprintf("i2c %u: CR1 %02x -> SDA %d SCL %d (as the RIIC sees them, lines released); CR2 %02x (BBSY %d)", ch, R8(ch, 0),
                                     R8(ch, 0) & 1, (R8(ch, 0) >> 1) & 1, R8(ch, 4), R8(ch, 4) >> 7);
    else if (streq(sub, "unstick")) {
        int k = 0;
        while (k < 9 && !(R8(ch, 0) & 1)) {
            uint32_t cap = 200000;
            R8(ch, 0) = (uint8_t)(R8(ch, 0) | 0x20);                /* CLO: one extra SCL clock */
            while ((R8(ch, 0) & 0x20) && cap--) { }
            k++;
        }
        dprintf("i2c %u: %d extra clocks, SDA %d SCL %d", ch, k, R8(ch, 0) & 1, (R8(ch, 0) >> 1) & 1);
    }
    else if (streq(sub, "probe") && !num(&arg, &a)) { r = i2c_probe((int)ch, (uint8_t)a); dprintf("i2c %u probe %02x: %s", ch, a, i2c_err(r)); }
    else if (streq(sub, "scan")) {
        char line[200]; int p = 0, tmo = 0, more = 0;
        for (a = 0x08; a < 0x78 && tmo < 3; a++) {
            r = i2c_probe((int)ch, (uint8_t)a);
            if (r == I2C_OK || r == I2C_TIMEOUT) {
                if (p > (int)sizeof line - 12) { more++; if (r == I2C_TIMEOUT) tmo++; continue; }       /* a bus with SDA stuck low ACKs all 112 addresses: 3 characters each do not fit */
                if (r == I2C_OK) p += snprintf_(line + p, (int)sizeof line - p, " %02x", a);
                else { tmo++; p += snprintf_(line + p, (int)sizeof line - p, " %02x:TMO", a); }
            }
        }
        line[p] = 0;
        dprintf("i2c %u scan: ACK from%s%s", ch, p ? line : " nobody", tmo >= 3 ? " (stopped after 3 timeouts)" : "");
        if (more) dprintf("i2c %u scan: ... and %d more (line full)", ch, more);
    }
    else if (streq(sub, "rd") && !num(&arg, &a) && !num(&arg, &reg) && !num(&arg, &n) && n >= 1 && n <= 32) {
        char hex[70];
        num(&arg, &rl);
        r = i2c_read((int)ch, (uint8_t)a, reg, rl == 2 ? 2 : 1, buf, (int)n);
        if (r) dprintf("i2c %u rd %02x reg %x: %s", ch, a, reg, i2c_err(r));
        else { bin2hex(buf, (int)n, hex); dprintf("i2c %u rd %02x reg %x: %s", ch, a, reg, hex); }
    }
    else dprintf("i2c: bad arguments");
    i2c_close((int)ch);
    if (i2c_dbg.n) dprintf("i2c last timeout: #%u ch %u step %u SR1 %02x SR2 %02x CR1 %02x CR2 %02x MR3 %02x req %u", i2c_dbg.n, i2c_dbg.ch, i2c_dbg.step,
                           i2c_dbg.sr1, i2c_dbg.sr2, i2c_dbg.cr1, i2c_dbg.cr2, i2c_dbg.mr3, i2c_dbg.req);
}
