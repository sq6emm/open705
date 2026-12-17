/* open705 - host-side driver of the Bluetooth module HRM1016 (IC1131, Icom firmware on a Qualcomm/CSR SoC) on SCIF4.
 * Protocol, sequences and their sources: M_BT.md. Everything marked [stock] replicates what ICOM's main firmware 1.40
 * does (request builders 0x20016140..0x20016df8, event parser 0x20014c3c.., state tables 0x202d8d2c); where the
 * meaning of a frame is not known the stock sequence is replicated and the comment says "replicated from stock".
 * Emulation-level evidence only (Unicorn harness model = port of the QEMU model); never run on a radio.
 *
 * Polled, no interrupts: m_bt_poll() runs from bg_poll() and owns SCIF4 only while this driver powered the module
 * (BTPWS and BTRST still driven high by us); if anything else takes the supply away (the old `bt` test, the PWRS idle
 * pin set of the rails, the fault path) the driver notices at the next poll and goes to "off" without touching SCIF4. */
#include "diag.h"
#include "m_bt.h"

/* ---- pins: BTPWS P4_10, BTRST P4_11 (low = reset), BT_TXD P7_1 / BT_RXD P7_2 (function 4), CPU_DEMP P5_7 (out,
 * high = CPU ready for data), BT_DEMP P5_8 (in, high = module ready for data), BTPTT P5_6 (in, headset PTT) ---- */
static void rmw16(uint32_t a, uint16_t clr, uint16_t set) { REG16(a) = (uint16_t)((REG16(a) & (uint16_t)~clr) | set); }
static void pin_out(int port, int bit, int v)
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
static int pin_drives_high(int port, int bit)
{
    uint16_t m = (uint16_t)(1u << bit);
    return !(REG16(GPIO_PM(port)) & m) && !(REG16(GPIO_PMC(port)) & m) && (REG16(GPIO_P(port)) & m);
}
static void pin_fn(int port, uint16_t mask, int fn)
{
    fn--;
    rmw16(GPIO_PFC(port), mask, (fn & 1) ? mask : 0); rmw16(GPIO_PFCE(port), mask, (fn & 2) ? mask : 0); rmw16(GPIO_PFCAE(port), mask, (fn & 4) ? mask : 0);
    rmw16(GPIO_PBDC(port), mask, 0); rmw16(GPIO_PIPC(port), 0, mask); rmw16(GPIO_PMC(port), 0, mask);
}
static void pin_port(int port, uint16_t mask)
{
    rmw16(GPIO_PMC(port), mask, 0); rmw16(GPIO_PIPC(port), mask, 0); rmw16(GPIO_PM(port), 0, mask);
    rmw16(GPIO_PFC(port), mask, 0); rmw16(GPIO_PFCE(port), mask, 0); rmw16(GPIO_PFCAE(port), mask, 0);
}

/* ---- SCIF4, asynchronous 8N1, polled (same order and divisor as t_radio.c, which follows the stock driver) ---- */
#define STBCR4 0xFCFE0424u
#define SC(o)  (0xE8009000u + (o))
static void uart_open(void)
{
    REG8(STBCR4) = REG8(STBCR4) & (uint8_t)~0x08u; (void)REG8(STBCR4);
    REG16(SC(0x08)) = 0;
    REG16(SC(0x18)) = 0x0006;
    (void)REG16(SC(0x10)); REG16(SC(0x10)) = 0;
    (void)REG16(SC(0x24)); REG16(SC(0x24)) = 0;
    REG16(SC(0x00)) = 0;
    REG16(SC(0x28)) = 0;
    REG8(SC(0x04)) = 25;
    delay_us(200);
    REG16(SC(0x18)) = 0x0030;
    REG16(SC(0x08)) = 0x0030;
}
static void uart_close(void)
{
    REG16(SC(0x08)) = 0;
    REG8(STBCR4) = REG8(STBCR4) | 0x08u; (void)REG8(STBCR4);
}
static int uart_put(const uint8_t *s, int n)
{
    for (int i = 0; i < n; i++) {
        uint32_t t0 = ms_now();
        while (!(REG16(SC(0x10)) & 0x0020u)) { if (ms_now() - t0 > 20) return -1; }
        REG8(SC(0x0C)) = s[i];
        REG16(SC(0x10)) = (uint16_t)~0x0060u;
    }
    return 0;
}
static int uart_get(uint8_t *buf, int max)
{
    int n = 0, k = REG16(SC(0x1C)) & 0x1F;
    while (k-- && n < max) buf[n++] = REG8(SC(0x14));
    if (n) REG16(SC(0x10)) = (uint16_t)~0x0003u;
    if (REG16(SC(0x24)) & 1u) REG16(SC(0x24)) = 0;
    return n;
}

/* ---- state ---- */
#define MAXDEV 8            /* stock keeps 8 list records (module: 7 pairings) */
#define MAXFOUND 10         /* stock keeps 10 search results */
struct dev { uint8_t used, type, bd[6], cod[3], f[3], ext; char name[17]; };
static struct {
    uint8_t up, radio, mon, rawmon, con, datalink, discoverable, searching;
    uint8_t ready_code, asked_settings;
    char info[17], name[17];
    uint8_t bd[6], cod[3];
    uint8_t hs_set[3];                  /* 18 / 09 / 0A / 24: Icom headset settings [stock: three menu values] */
    uint8_t ser_mode, ser_flags;        /* serial port function as last sent [stock 0x20380081 / 0x20380080 bits 6-7] */
    struct dev list[MAXDEV]; uint8_t list_n, list_done;
    struct dev found[MAXFOUND]; uint8_t found_n;
    uint8_t last_ok[2], last_bd[2][6];
    uint8_t hs_conn, hs_bd[6], data_conn, data_bd[6];
    uint8_t auth_pending, auth_type, auth_bd[6]; char auth_key[8];
    uint32_t rx_frames, tx_frames, rx_data, con_dropped;
} bt;
static uint8_t want_a = 0xFF, want_b = 0xFF, got_cmd, got[0x94];
static int got_n, got_flag;

/* ---- helpers ---- */
static const char *bds(const uint8_t *bd)       /* two rotating buffers: usable twice in one printf */
{
    static char b[2][18]; static int k;
    char *o = b[k ^= 1];
    snprintf_(o, 18, "%02x:%02x:%02x:%02x:%02x:%02x", bd[0], bd[1], bd[2], bd[3], bd[4], bd[5]);
    for (int i = 0; o[i]; i++) o[i] = to_upper(o[i]);
    return o;
}
static const char *cods(const uint8_t *cod)     /* class of device, most significant byte first (little endian on the wire) */
{
    static char b[2][8]; static int k;
    char *o = b[k ^= 1];
    snprintf_(o, 8, "%02x%02x%02x", cod[2], cod[1], cod[0]);
    for (int i = 0; o[i]; i++) o[i] = to_upper(o[i]);
    return o;
}
static int hexn(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }
static int parse_bd(const char *s, uint8_t *bd)
{
    for (int i = 0; i < 6; i++) {
        int h = hexn(s[0]), l = h < 0 ? -1 : hexn(s[1]);
        if (l < 0) return 0;
        bd[i] = (uint8_t)(h * 16 + l); s += 2;
        if (i < 5) { if (*s != ':') return 0; s++; }
    }
    return *s == 0;
}
static void hexline(char *o, int cap, const uint8_t *p, int n)
{
    int k = 0;
    for (int i = 0; i < n && k < cap - 4; i++) k += snprintf_(o + k, cap - k, "%s%02x", i ? " " : "", p[i]);
    if (!n) o[0] = 0;
}
static int esc_put(uint8_t *o, const uint8_t *p, int n)     /* [stock FUN_20016278] bytes >= FA -> FF 0x */
{
    int k = 0;
    for (int i = 0; i < n; i++) { if (p[i] >= 0xFA) { o[k++] = 0xFF; o[k++] = p[i] & 0x0F; } else o[k++] = p[i]; }
    return k;
}
static int unesc(uint8_t *o, const uint8_t *p, int avail, int n)    /* [stock FUN_20014b98] -> bytes consumed, -1 short */
{
    int i = 0;
    for (int k = 0; k < n; k++) {
        if (i >= avail) return -1;
        if (p[i] == 0xFF && i + 1 < avail && p[i + 1] >= 0x0A && p[i + 1] <= 0x0F) { o[k] = (uint8_t)(p[i + 1] + 0xF0); i += 2; }
        else o[k] = p[i++];
    }
    return i;
}
static void name_put(char *o, const uint8_t *p, int n)      /* <= 16 raw bytes; non-ASCII shown as '_' [stock FUN_2001024c], trailing blanks cut */
{
    int k = 0;
    if (n > 16) n = 16;
    for (; k < n; k++) o[k] = (p[k] >= 0x20 && p[k] < 0x7F) ? (char)p[k] : '_';
    while (k && o[k - 1] == ' ') k--;
    o[k] = 0;
}
/* [stock FUN_200114f8] list kind: 0 Icom headset ("ICOM BT-" name), 1 other headset, 2 data device, 3 / 4 = wire types 2 / 3 */
static int dev_kind(const struct dev *d)
{
    if (d->type == 3) return 4;
    if (d->type == 2) return 3;
    if (d->type == 0) return memcmp(d->name, "ICOM BT-", 8) ? 1 : 0;
    return 2;
}
static const char *kind_name(int k) { static const char *n[] = { "headset (Icom)", "headset", "data", "type-2", "type-3" }; return n[k]; }

/* ---- transmit ---- */
static void mon_line(const char *dir, const uint8_t *f, int n)
{
    char h[150];
    hexline(h, sizeof h, f, n > 46 ? 46 : n);
    dprintf("bt%s fe %s%s fd", dir, h, n > 46 ? " .." : "");
}
static int bt_tx(uint8_t cmd, const uint8_t *p, int n)      /* FE F1 cmd payload FD (payload already escaped where needed) */
{
    uint8_t f[0x98];
    if (!bt.up || n > 0x90) return -1;
    f[0] = 0xFE; f[1] = 0xF1; f[2] = cmd;
    memcpy(f + 3, p, (size_t)n);
    f[3 + n] = 0xFD;
    if (bt.mon || bt.rawmon) mon_line(">", f + 1, n + 2);
    bt.tx_frames++;
    return uart_put(f, n + 4);
}
static int bt_tx_data(const uint8_t *p, int n)              /* FE FE payload FD to the connected data device [stock FUN_20016098] */
{
    uint8_t f[0x88]; uint32_t t0 = ms_now();
    if (!bt.up || !bt.datalink || n < 1 || n > 0x80) return -1;
    while (!pin_get(5, 8)) { if (ms_now() - t0 > 50) return -2; }   /* [stock] data only while BT_DEMP is high */
    f[0] = 0xFE; f[1] = 0xFE;
    memcpy(f + 2, p, (size_t)n);
    f[2 + n] = 0xFD;
    return uart_put(f, n + 3);
}

/* ---- console over the serial channel ---- */
#define CONQ 8192u
static char conq[CONQ];
static uint32_t conq_w, conq_r;
static char cinq[160];
static uint8_t cin_w, cin_r, cin_last;
void m_bt_con_out(const char *s, uint32_t n)
{
    if (!bt.con || !bt.datalink) return;
    while (n--) {
        if (conq_w - conq_r >= CONQ) { conq_r++; bt.con_dropped++; }
        conq[conq_w++ % CONQ] = *s++;
    }
}
int m_bt_con_getc(void) { return cin_r == cin_w ? -1 : (uint8_t)cinq[cin_r++ % sizeof cinq]; }
static void cin_put(uint8_t c)
{
    if (c == '\n' && cin_last == '\r') { cin_last = c; return; }
    cin_last = c;
    if (c == '\n') c = '\r';
    if ((c >= 0x20 && c < 0x7F) || c == '\r' || c == 8 || c == 0x7F) { if ((uint8_t)(cin_w - cin_r) < sizeof cinq - 1) cinq[cin_w++ % sizeof cinq] = (char)c; }
}
static void con_drain(void)
{
    uint8_t f[48]; int n = 0;
    if (conq_w == conq_r) return;
    if (!bt.con || !bt.datalink) { conq_r = conq_w; return; }
    if (!pin_get(5, 8)) return;
    while (n < (int)sizeof f && conq_r + (uint32_t)n != conq_w) { uint8_t c = (uint8_t)conq[(conq_r + (uint32_t)n) % CONQ]; f[n++] = c >= 0xFA ? '?' : c; }
    if (bt_tx_data(f, n) == 0) conq_r += (uint32_t)n;
}

/* ---- events ---- */
static void links_clear(void) { bt.hs_conn = bt.data_conn = bt.datalink = 0; bt.con = 0; conq_r = conq_w; }
static void ev_dev(struct dev *d, const uint8_t *p, int n, int has_flags)   /* [type] bd6 cod3 [f1 f2 f3] ign ext name */
{
    int i = 0, k;
    memset(d, 0, sizeof *d);
    if (has_flags == 1) d->type = p[i++];
    if ((k = unesc(d->bd, p + i, n - i, 6)) < 0) return;
    i += k;
    if ((k = unesc(d->cod, p + i, n - i, 3)) < 0) return;
    i += k;
    if (has_flags == 1) { if (n - i < 3) return; d->f[0] = p[i]; d->f[1] = p[i + 1]; d->f[2] = p[i + 2]; i += 3; }
    if (has_flags != 2) { if (n - i < 2) return; d->ext = p[i + 1]; i += 2; }      /* [stock] one ignored byte, one stored byte */
    name_put(d->name, p + i, n - i);
    d->used = 1;
}
static void on_event(uint8_t cmd, const uint8_t *p, int n)
{
    uint8_t bd[6]; int k; char h[100];
    switch (cmd) {
    case 0x15:
        bt.ready_code = n ? p[0] : 0;
        if (want_a != 0x15 && want_b != 0x15) {             /* not during bt up: the module restarted by itself, nothing of the session is left */
            bt.radio = 0; bt.discoverable = 0; bt.auth_pending = 0; links_clear();
            dprintf("bt: event module restarted (15 %02x): radio off, links gone - bt down / bt up to set it up again", bt.ready_code);
        }
        break;
    case 0x18: bt.asked_settings = 1; break;
    case 0x01: break;
    case 0x02:                                              /* search result: bd6 cod3 name */
        if (bt.found_n < MAXFOUND) {
            struct dev *d = &bt.found[bt.found_n];
            ev_dev(d, p, n, 2);
            if (d->used) { bt.found_n++; dprintf("bt: found %d %s class %s '%s'", bt.found_n, bds(d->bd), cods(d->cod), d->name); }
        }
        break;
    case 0x03: bt.searching = 0; break;
    case 0x05: {                                            /* pairing result: result f3 bd6 cod3 ign ext name */
        struct dev d;
        bt.auth_pending = 0;
        if (n < 2) break;
        ev_dev(&d, p + 2, n - 2, 0);
        if (p[0] == 0) dprintf("bt: paired %s '%s'", bds(d.bd), d.name);
        else dprintf("bt: pairing failed (%02x %02x)%s%s", p[0], p[1], d.used ? " with " : "", d.used ? bds(d.bd) : "");
        break; }
    case 0x06:                                              /* auth request: bd6 type passkey(<= 6 digits) */
        if ((k = unesc(bt.auth_bd, p, n, 6)) < 0 || n - k < 1) break;
        bt.auth_type = p[k]; bt.auth_pending = 1;
        name_put(bt.auth_key, p + k + 1, n - k - 1 > 6 ? 6 : n - k - 1);
        if (bt.auth_type == 0) dprintf("bt: auth request from %s type 0 (PIN) - answer: bt pin <digits> | bt reject", bds(bt.auth_bd));
        else dprintf("bt: auth request from %s type %d (%s) passkey %s - answer: bt accept | bt reject", bds(bt.auth_bd), bt.auth_type,
                     bt.auth_type == 1 ? "confirm" : "shown on the device", bt.auth_key);
        break;
    case 0x0C:                                              /* paired list: idx n type bd6 cod3 hfp hsp x ign ext name | 00 00 */
        if (n < 2) break;
        if (n == 2) { bt.list_n = 0; bt.list_done = 1; memset(bt.list, 0, sizeof bt.list); break; }
        if (p[0] >= 1 && p[0] <= MAXDEV) ev_dev(&bt.list[p[0] - 1], p + 2, n - 2, 1);
        bt.list_n = p[1] > MAXDEV ? MAXDEV : p[1];
        if (p[0] >= p[1]) bt.list_done = 1;                 /* [stock FUN_200114f8] the record whose index equals the count is the last */
        break;
    case 0x0E: break;
    case 0x0F: name_put(bt.info, p, n); break;              /* 16 bytes, starts with the module firmware version */
    case 0x12:                                              /* local: bd6 cod3(raw) ign ext name */
        if ((k = unesc(bt.bd, p, n, 6)) < 0 || n - k < 5) break;
        memcpy(bt.cod, p + k, 3);
        name_put(bt.name, p + k + 5, n - k - 5);
        break;
    case 0x16:                                              /* connected: bd6 type (0 headset, 2 data [QEMU]) */
        if ((k = unesc(bd, p, n, 6)) < 0) break;
        if (n > k && p[k] != 0) { bt.data_conn = 1; memcpy(bt.data_bd, bd, 6); } else { bt.hs_conn = 1; memcpy(bt.hs_bd, bd, 6); }
        dprintf("bt: event connected %s (%s)", bds(bd), n > k && p[k] != 0 ? "data" : "headset");
        break;
    case 0x17:                                              /* disconnected: bd6 type reason */
        if ((k = unesc(bd, p, n, 6)) < 0) break;
        if (bt.data_conn && !memcmp(bd, bt.data_bd, 6)) bt.data_conn = 0;
        if (bt.hs_conn && !memcmp(bd, bt.hs_bd, 6)) bt.hs_conn = 0;
        dprintf("bt: event disconnected %s reason %02x", bds(bd), n > k + 1 ? p[k + 1] : 0);
        break;
    case 0x1F: bt.datalink = 1; dprintf("bt: event data link up%s", bt.con ? " (console on)" : ""); break;
    case 0x20:
        if (bt.con) { bt.con = 0; conq_r = conq_w; }
        bt.datalink = 0; dprintf("bt: event data link down"); break;
    case 0x19:                                              /* bd6 value: stock keeps it for an Icom headset only (battery state? inferred) */
        if ((k = unesc(bd, p, n, 6)) >= 0) dprintf("bt: event headset status %s %02x (19)", bds(bd), n > k ? p[k] : 0);
        break;
    case 0x1E: case 0x21: case 0x22:                        /* bd6 value - seen on the radio 2026-12-16 with a Shokz OpenComm2 (HFP):
                                                             * 21 = speaker gain 0..15 (AT+VGS, 0d after the connect), 22 = mic gain
                                                             * (AT+VGM: 09, 00 = the headset's mic-mute button), 1E = the PTT latch
                                                             * of the module's one-touch (00 on, 01 off; BTPTT high in between). Only a
                                                             * connected HFP headset sends them: a lost 16 is made up for here */
        if ((k = unesc(bd, p, n, 6)) < 0) break;
        if (!bt.hs_conn) { bt.hs_conn = 1; memcpy(bt.hs_bd, bd, 6); dprintf("bt: event %02x from %s: headset connected (16 not seen)", cmd, bds(bd)); }
        dprintf("bt: event %s %s %02x (%02x)", cmd == 0x21 ? "headset speaker gain" : cmd == 0x22 ? "headset mic gain" : "headset PTT latch", bds(bd), n > k ? p[k] : 0, cmd);
        break;
    case 0x28: bt.discoverable = n ? p[0] : 0; break;
    case 0x82:                                             /* serial data in DV-data mode [stock: 4 x 60 byte ring, CPU_DEMP low while full] */
        hexline(h, sizeof h, p, n > 30 ? 30 : n); dprintf("bt: dv data %s", h); break;
    case 0x00: case 0x07: case 0x08: case 0x0D: case 0x10: case 0x13: case 0x1A: case 0x1B: case 0x27: break;
    default:
        hexline(h, sizeof h, p, n > 30 ? 30 : n); dprintf("bt: event %02x %s", cmd, h); break;
    }
    if ((cmd == want_a || cmd == want_b) && !got_flag) { got_cmd = cmd; got_n = n; memcpy(got, p, (size_t)n); got_flag = 1; }
}
static void on_data(const uint8_t *p, int n)                /* FE [FE] .. FD that is not a module frame: from the data device */
{
    char h[100];
    bt.rx_data++;
    if (p[0] == 0xEE) { hexline(h, sizeof h, p, n > 30 ? 30 : n); dprintf("bt: frame EE %s (stock forwards these to its channel 2; meaning unknown)", h); return; }
    if (bt.con && bt.datalink) {
        for (int i = 0; i < n; i++) cin_put(p[i]);
        if (p[n - 1] != '\r' && p[n - 1] != '\n') cin_put('\r');
        return;
    }
    hexline(h, sizeof h, p, n > 30 ? 30 : n);
    dprintf("bt: data %s%s", h, n > 30 ? " .." : "");
}
/* receiver [stock FUN_20015a74]: FE (re)starts a frame, FD ends it, at most 0x92 bytes in between */
static uint8_t rxb[0x94];
static int rx_n = -1;
static void rx_byte(uint8_t b)
{
    if (b == 0xFE) { rx_n = 0; return; }
    if (rx_n < 0) { if (bt.con && bt.datalink) cin_put(b); return; }       /* outside a frame: plain console typing (not stock) */
    if (b == 0xFD) {
        int n = rx_n; rx_n = -1;
        if (n >= 2 && rxb[0] == 0xF1) {
            bt.rx_frames++;
            if (bt.mon || bt.rawmon) mon_line("<", rxb, n);
            on_event(rxb[1], rxb + 2, n - 2);
        } else if (n >= 1 && rxb[0] != 0xF1) on_data(rxb, n);
        return;
    }
    if (rx_n < 0x92) rxb[rx_n++] = b; else rx_n = -1;
}
static void pins_release(void)
{
    pin_in(5, 7);
}
void m_bt_poll(void)
{
    static uint8_t busy;
    uint8_t b[16]; int k;
    if (!bt.up || busy) return;
    busy = 1;
    if (!pin_drives_high(4, 10) || !pin_drives_high(4, 11) || (REG8(STBCR4) & 0x08u)) {
        bt.up = 0; bt.radio = 0; links_clear(); rx_n = -1;
        pins_release();
        dprintf("bt: module power removed by another function (test / rails / fault path) - driver off");
        busy = 0; return;
    }
    for (int round = 0; round < 4 && (k = uart_get(b, sizeof b)) > 0; round++)
        for (int i = 0; i < k; i++) rx_byte(b[i]);
    con_drain();
    busy = 0;
}

/* ---- request / reply ---- */
static int bt_wait2(uint8_t a, uint8_t b, uint32_t ms)      /* -> 1 when event a or b arrived (got_cmd, got, got_n) */
{
    uint32_t t0 = ms_now();
    want_a = a; want_b = b;
    while (!got_flag && bt.up && ms_now() - t0 < ms && !test_expired()) { bg_poll(); delay_us(100); }
    want_a = want_b = 0xFF;
    return got_flag;
}
static void bt_expect(uint8_t a, uint8_t b) { got_flag = 0; got_n = 0; want_a = a; want_b = b; }
static int bt_req(uint8_t cmd, const uint8_t *p, int n, uint32_t ms)   /* request and its reply event of the same number */
{
    bt_expect(cmd, 0xFF);
    if (bt_tx(cmd, p, n)) { want_a = 0xFF; return 0; }
    return bt_wait2(cmd, 0xFF, ms);
}
static int bt_req_bd(uint8_t cmd, const uint8_t *head, int hn, const uint8_t *bd, const uint8_t *tail, int tn, uint32_t ms)
{
    uint8_t p[32]; int n = 0;
    for (int i = 0; i < hn; i++) p[n++] = head[i];
    n += esc_put(p + n, bd, 6);
    for (int i = 0; i < tn; i++) p[n++] = tail[i];
    return bt_req(cmd, p, n, ms);
}
#define T_REPLY 500u        /* stock: 125 ticks */

static int bt_list(void)
{
    uint32_t t0 = ms_now();
    bt.list_done = 0; bt.list_n = 0; memset(bt.list, 0, sizeof bt.list);
    if (bt_tx(0x0C, 0, 0)) return 0;
    while (!bt.list_done && bt.up && ms_now() - t0 < T_REPLY && !test_expired()) { bg_poll(); delay_us(100); }
    return bt.list_done;
}
static void bt_last(void)
{
    for (uint8_t t = 0; t < 2; t++) {
        bt.last_ok[t] = 0;
        if (bt_req(0x0E, &t, 1, T_REPLY) && got_n >= 2 && got[0] == 0 && unesc(bt.last_bd[t], got + 2, got_n - 2, 6) > 0) bt.last_ok[t] = 1;
    }
}
static void bt_local(void)
{
    bt_req(0x12, 0, 0, T_REPLY);
}
static void hs_send(void)
{
    uint8_t p[4] = { bt.hs_set[0], bt.hs_set[1], bt.hs_set[2], 0 };     /* [stock FUN_20010c24] three settings, fourth byte 0 */
    bt_tx(0x18, p, 4);
}

/* power-up [stock states 0..12]: BTRST low, BTPWS high, 4 ticks, SCIF4, BTRST high; wait 15, wait 18, answer 18 with the
 * settings; 0F; 12; 0E 00; 0E 01; 0C. The radio enable (state 14, 01 01) is NOT part of this: `bt on`.
 * Not replicated: the sub-CPU output bits 3 / 4 (BT_TEST / BTHOP) that stock changes around the supply (see M_BT.md). */
static const char *bt_up(void)
{
    static char err[96];
    if (bt.up) return 0;
    memset(&bt.list, 0, sizeof bt.list); bt.list_n = 0; bt.found_n = 0; bt.radio = 0; bt.discoverable = 0; bt.auth_pending = 0;
    bt.ser_mode = 0; bt.ser_flags = 0; bt.info[0] = bt.name[0] = 0; bt.asked_settings = 0;
    links_clear(); rx_n = -1; cin_r = cin_w;
    pin_in(5, 8); pin_in(5, 6);
    pin_out(4, 11, 0); pin_out(4, 10, 1);
    wait_ms(4);
    pin_fn(7, 0x0006, 4);
    uart_open();
    pin_out(5, 7, 1);                                       /* CPU_DEMP high = ready for data [stock 0x2001509c] */
    bt.up = 1;
    bt_expect(0x15, 0xFF);
    pin_out(4, 11, 1);
    if (!bt_wait2(0x15, 0xFF, 1000)) {
        int demp = bt.up ? pin_get(5, 8) : 0;
        if (bt.up) { bt.up = 0; uart_close(); }
        pin_port(7, 0x0006); pin_out(4, 11, 0); pin_out(4, 10, 0); pin_in(4, 11); pin_in(4, 10); pins_release();
        snprintf_(err, sizeof err, "no start-up frame FE F1 15 on SCIF4 within 1 s (BT_DEMP %d): module silent", demp);
        return err;
    }
    for (uint32_t t0 = ms_now(); !bt.asked_settings && ms_now() - t0 < 300 && bt.up; ) { bg_poll(); delay_us(100); }
    if (bt.asked_settings) hs_send();                       /* [stock] on a time-out the settings are not sent */
    if (!bt_req(0x0F, 0, 0, T_REPLY)) { snprintf_(err, sizeof err, "module started (15), no answer to the info request 0F"); return err; }
    bt_local();
    bt_last();
    bt_list();
    return 0;
}
/* power-down [stock states 17..19]: 00, wait for its reply (250 ticks), BTPWS low, BTRST low, SCIF4 off */
static int bt_down(void)
{
    int answered = 0;
    if (!bt.up) return -1;
    answered = bt_req(0x00, 0, 0, T_REPLY);
    if (bt.up) { bt.up = 0; uart_close(); }
    pin_port(7, 0x0006);
    pin_out(4, 10, 0); pin_out(4, 11, 0);
    pin_in(4, 11); pin_in(4, 10);
    pins_release();
    bt.radio = 0; links_clear(); rx_n = -1;
    return answered;
}
static int bt_radio(int on)
{
    uint8_t v = (uint8_t)on;
    if (!bt_req(0x01, &v, 1, T_REPLY)) return -1;
    bt.radio = (uint8_t)on;
    if (!on) bt.discoverable = 0;
    return got_n ? got[0] : 0;
}

/* ---- console commands ---- */
static char *word(char **s)                                 /* next blank-separated word, 0 at the end */
{
    char *w = *s;
    while (*w == ' ') w++;
    if (!*w) { *s = w; return 0; }
    char *e = w;
    while (*e && *e != ' ') e++;
    if (*e) *e++ = 0;
    while (*e == ' ') e++;
    *s = e;
    return w;
}
static int onoff(const char *w) { return !w ? -1 : streq(w, "on") || streq(w, "1") ? 1 : streq(w, "off") || streq(w, "0") ? 0 : -1; }
static void usage(void)
{
    dprintf("usage: bt up | bt down | bt status | bt info          power-up (stock boot sequence, radio stays off) / 00 + power off");
    dprintf("       bt on | bt off                                 radio enable 01 01 / disable 01 00");
    dprintf("       bt name [text<=16] | bt discoverable on|off    local name 13 + 12 / pairing reception 28");
    dprintf("       bt search headset|data | bt search stop        inquiry 02 (results 02, end 03) / 04");
    dprintf("       bt pair <n|bd> | bt accept | bt reject | bt pin <digits>    05 / 06 answers to an auth request");
    dprintf("       bt list | bt last | bt delete <n|bd>           paired devices 0C / last devices 0E / 0D");
    dprintf("       bt connect <n|bd> [hfp|hsp|spp] | bt disconnect <n|bd>      07 / 08");
    dprintf("       bt send <text> | bt console on|off             FE FE text FD to the data device / this console over the serial channel");
    dprintf("       bt audio on|off | bt hs [powersave|onetouch|pttbeep on|off | send] | bt txstate 0|1    1A 1B / 09 0A 24 18 / 35");
    dprintf("       bt serial civ|echo|dv | bt dv <text>           serial port function 80 83 84 85 / DV data 81 (replicated from stock)");
    dprintf("       bt init FORGET-PAIRINGS | bt raw <hex..> | bt mon on|off        01 00 + 10 / any FE F1 <hex> FD / frame trace");
}
static void show_status(void)
{
    if (!bt.up) { dprintf("bt: off (bt up powers the module)"); return; }
    dprintf("bt: up, radio %s%s, version '%s', name '%s'", bt.radio ? "on" : "off", bt.discoverable ? ", pairing reception on" : "", bt.info, bt.name);
    dprintf("bt: headset %s, PTT %d; data %s, link %s, console %s", bt.hs_conn ? bds(bt.hs_bd) : "none", pin_get(5, 6),
            bt.data_conn ? bds(bt.data_bd) : "none", bt.datalink ? "up" : "down", bt.con ? (bt.datalink ? "on" : "waiting") : "off");
}
static void show_list(void)
{
    if (!bt.list_n) { dprintf("bt: no paired devices"); return; }
    for (int i = 0; i < bt.list_n; i++) {
        const struct dev *d = &bt.list[i];
        if (!d->used) continue;
        dprintf("bt: paired %d/%d %s %s class %s hfp %d hsp %d '%s'%s%s", i + 1, bt.list_n, kind_name(dev_kind(d)), bds(d->bd), cods(d->cod),
                d->f[0], d->f[1], d->name, bt.hs_conn && !memcmp(d->bd, bt.hs_bd, 6) ? " [connected]" : "", bt.data_conn && !memcmp(d->bd, bt.data_bd, 6) ? " [connected]" : "");
    }
}
static void show_last(void)
{
    dprintf("bt: last headset %s, last data device %s", bt.last_ok[0] ? bds(bt.last_bd[0]) : "none", bt.last_ok[1] ? bds(bt.last_bd[1]) : "none");
}
static struct dev *pick(struct dev *tab, int n, const char *w)      /* list index (1..) or address */
{
    uint8_t bd[6];
    if (!w) return 0;
    if (w[0] >= '1' && w[0] <= '9' && !w[1]) { int i = w[0] - '1'; return i < n && tab[i].used ? &tab[i] : 0; }
    if (!parse_bd(w, bd)) return 0;
    for (int i = 0; i < n; i++) if (tab[i].used && !memcmp(tab[i].bd, bd, 6)) return &tab[i];
    return 0;
}
static void auth_answer(uint8_t rej, const char *pin)
{
    uint8_t p[20]; int n = 1;
    if (!bt.auth_pending) { dprintf("bt: no auth request is waiting"); return; }
    p[0] = rej;
    if (pin) { int l = (int)strlen(pin); if (l > 16) l = 16; memcpy(p + 1, pin, (size_t)l); n += l; }
    bt.auth_pending = 0;
    bt_expect(0x05, 0xFF);
    bt_tx(0x06, p, n);                                      /* [stock FUN_20016c04] 06 answer [pin, raw] */
    if (!bt_wait2(0x05, 0xFF, 45000)) { dprintf("bt: no pairing result (05) within 45 s"); return; }
    if (got_n && got[0] == 0) bt_list();
}
static void cmd_search(char *w)
{
    uint8_t t; uint32_t t0;
    if (w && streq(w, "stop")) { bt_tx(0x04, 0, 0); dprintf("bt: search cancel 04 sent"); return; }
    if (!w || (!streq(w, "headset") && !streq(w, "data"))) { dprintf("bt: search headset | data | stop"); return; }
    t = streq(w, "data");
    bt.found_n = 0; bt.searching = 1;
    bt_expect(0x03, 0xFF);
    bt_tx(0x02, &t, 1);                                     /* [stock] 02 00 headsets, 02 01 data devices; ends with 03 (stock waits 20000 ticks) */
    t0 = ms_now();
    while (!got_flag && bt.up && ms_now() - t0 < 45000 && !test_expired()) { bg_poll(); delay_us(100); }
    if (!got_flag && bt.up) { bt_expect(0x03, 0xFF); bt_tx(0x04, 0, 0); bt_wait2(0x03, 0xFF, T_REPLY); dprintf("bt: search cancelled (04)"); }
    want_a = 0xFF; bt.searching = 0;
    dprintf("bt: search ended (%02x), %d found", got_flag && got_n ? got[0] : 0xFF, bt.found_n);
}
static void cmd_pair(char *w)
{
    struct dev *d = pick(bt.found, bt.found_n, w);
    uint8_t p[20]; int n;
    if (!d) { dprintf("bt: pair <n|address> of a search result (bt search headset|data first)"); return; }
    n = esc_put(p, d->bd, 6); n += esc_put(p + n, d->cod, 3);
    bt.auth_pending = 0;
    bt_expect(0x05, 0x06);
    bt_tx(0x05, p, n);                                      /* [stock FUN_20016ca0] 05 bd6 cod3; stock waits 22500 ticks */
    if (!bt_wait2(0x05, 0x06, 45000)) { dprintf("bt: no answer to the pairing request within 45 s"); return; }
    if (got_cmd == 0x05) { if (got_n && got[0] == 0) bt_list(); return; }
    if (bt.auth_type == 2) {                                /* [stock state 30] passkey notification: answered 06 00 */
        dprintf("bt: passkey notification accepted (06 00), as stock does");
        auth_answer(0, 0);
    }
}
static void cmd_connect(char *w, char *prof, int connect)
{
    struct dev *d;
    uint8_t h[2], tail = 3; int kind;
    if (!bt.list_n) bt_list();
    d = pick(bt.list, bt.list_n, w);
    if (!d) { dprintf("bt: %s <n|address> of a paired device - not paired (bt list)", connect ? "connect" : "disconnect"); return; }
    kind = dev_kind(d);
    if (connect) {
        /* [stock FUN_2000f8f4] profile byte: kind 4 -> 4, data -> 2, else HFP 0 if the list says so, else HSP 1, else 2; last byte 3 (1 for auto-connect) */
        h[0] = kind == 4 ? 4 : kind == 2 ? 2 : d->f[0] ? 0 : d->f[1] ? 1 : 2;
        if (prof) { if (streq(prof, "hfp")) h[0] = 0; else if (streq(prof, "hsp")) h[0] = 1; else if (streq(prof, "spp")) h[0] = 2; else { dprintf("bt: profile hfp | hsp | spp"); return; } }
        if (!bt_req_bd(0x07, h, 1, d->bd, &tail, 1, 20000)) { dprintf("bt: no connect result (07) within 20 s"); return; }
        dprintf("bt: connect result %02x %02x (%s, profile byte %d)", got[0], got_n > 1 ? got[1] : 0, got[0] ? "failed" : "ok", h[0]);
        if (got[0] == 0) {                                  /* the link events follow the result */
            uint32_t t0 = ms_now();
            while (bt.up && ms_now() - t0 < 1500 && !(kind >= 2 ? bt.datalink : bt.hs_conn) && !test_expired()) { bg_poll(); delay_us(100); }
        }
    } else {
        /* [stock FUN_2000f9a0] 08 00 x bd6: x = 3 for kind 4, 1 for a data device, 0 for a headset */
        h[0] = 0; h[1] = kind == 4 ? 3 : kind == 2 ? 1 : 0;
        if (!bt_req_bd(0x08, h, 2, d->bd, 0, 0, 20000)) { dprintf("bt: no disconnect result (08) within 20 s"); return; }
        dprintf("bt: disconnect result %02x (%s)", got[0], got[0] ? "failed" : "ok");
        if (got[0] == 0) {
            uint32_t t0 = ms_now();
            while (bt.up && ms_now() - t0 < 1500 && (kind >= 2 ? (bt.datalink || bt.data_conn) : bt.hs_conn) && !test_expired()) { bg_poll(); delay_us(100); }
        }
    }
}
static void cmd_serial(char *w)
{
    uint8_t m, v;
    if (!w) { dprintf("bt: serial port function: %s (bt serial civ|echo|dv)", bt.ser_mode == 2 ? "DV data" : bt.ser_mode ? "CI-V (echo back on)" : "CI-V"); return; }
    if (streq(w, "civ")) m = 0; else if (streq(w, "echo")) m = 1; else if (streq(w, "dv")) m = 2; else { dprintf("bt: serial civ | echo | dv"); return; }
    /* replicated from stock FUN_20012024 (frame meanings inferred: 80 = serial mode, 83 / 84 = buffer resets, 85 = echo back) */
    if (m == 2) { v = 0; bt_tx(0x80, &v, 1); bt_tx(0x83, 0, 0); bt_tx(0x84, 0, 0); }
    else {
        if (bt.ser_mode > 1) { v = 1; bt_tx(0x80, &v, 1); }
        if ((bt.ser_flags & 0xC0) && m == 0) { v = 0; bt_tx(0x85, &v, 1); }
        else if ((bt.ser_flags >> 6) != 1 && m == 1) { v = 1; bt_tx(0x85, &v, 1); }
        bt.ser_flags = (uint8_t)((bt.ser_flags & 0x3F) | (m == 1 ? 0x40 : 0));
    }
    bt.ser_mode = m;
    dprintf("bt: serial port function %s sent (replicated from stock)", w);
}
static void cmd_raw(char *s)
{
    uint8_t p[64]; int n = 0; uint32_t t0;
    while (*s) {
        int h, l;
        if (*s == ' ') { s++; continue; }
        h = hexn(s[0]); l = h < 0 ? -1 : hexn(s[1]);
        if (l < 0 || n >= (int)sizeof p) { dprintf("bt: raw <hex bytes>: command byte and payload as they go between FE F1 and FD"); return; }
        p[n++] = (uint8_t)(h * 16 + l); s += 2;
    }
    if (!n) { dprintf("bt: raw <hex bytes>"); return; }
    bt.rawmon = 1;
    bt_tx(p[0], p + 1, n - 1);
    for (t0 = ms_now(); bt.up && ms_now() - t0 < 700 && !test_expired(); ) { bg_poll(); delay_us(100); }
    bt.rawmon = 0;
}

void m_bt_cmd(char *arg)
{
    char *w = word(&arg), *a;
    int v;
    abort_clear();
    if (!w || streq(w, "help")) { usage(); return; }
    if (streq(w, "status")) { show_status(); return; }
    if (streq(w, "mon")) { v = onoff(word(&arg)); if (v < 0) dprintf("bt: mon on|off"); else { bt.mon = (uint8_t)v; dprintf("bt: frame trace %s", v ? "on" : "off"); } return; }
    if (streq(w, "up")) {
        const char *e;
        if (bt.up) { dprintf("bt: already up"); show_status(); return; }
        e = bt_up();
        if (e) { dprintf("bt: %s", e); return; }
        dprintf("bt: module up (ready %02x%s), version '%s', address %s, class %s, name '%s'", bt.ready_code, bt.asked_settings ? ", settings sent" : "",
                bt.info, bds(bt.bd), cods(bt.cod), bt.name);
        show_last();
        dprintf("bt: paired %d; radio off (bt on enables it)", bt.list_n);
        return;
    }
    if (!bt.up) { dprintf("bt: the module is off (bt up)"); return; }
    if (streq(w, "down")) { v = bt_down(); dprintf("bt: powered down (00 %s), BTPWS and BTRST low", v > 0 ? "answered" : "NOT answered"); }
    else if (streq(w, "on") || streq(w, "off")) {
        int on = streq(w, "on");
        v = bt_radio(on);
        if (v < 0) dprintf("bt: no answer to 01 %02x", on); else dprintf("bt: radio %s (01 %02x answered %02x)", on ? "on" : "off", on, v);
    }
    else if (streq(w, "info")) {
        bt_req(0x0F, 0, 0, T_REPLY); bt_local();
        dprintf("bt: module info '%s', address %s, class %s, name '%s'", bt.info, bds(bt.bd), cods(bt.cod), bt.name);
        dprintf("bt: BT_DEMP %d, BTPTT %d, frames rx %u tx %u, data frames rx %u, console bytes dropped %u", pin_get(5, 8), pin_get(5, 6), bt.rx_frames, bt.tx_frames, bt.rx_data, bt.con_dropped);
        show_status();
    }
    else if (streq(w, "name")) {
        while (*arg == ' ') arg++;
        if (*arg) {
            int l = (int)strlen(arg);
            if (l > 16) { dprintf("bt: name refused: at most 16 characters"); return; }
            if (!bt_req(0x13, (const uint8_t *)arg, l, T_REPLY)) { dprintf("bt: no answer to 13"); return; }   /* [stock] 13 name (raw), then 12 */
        }
        bt_local();
        dprintf("bt: name '%s', address %s", bt.name, bds(bt.bd));
    }
    else if (streq(w, "discoverable")) {
        uint8_t b;
        v = onoff(word(&arg));
        if (v < 0) { dprintf("bt: discoverable on|off"); return; }
        b = (uint8_t)v;
        if (!bt_req(0x28, &b, 1, T_REPLY)) { dprintf("bt: no answer to 28 %02x", b); return; }               /* [stock] <<Pairing Reception>> */
        dprintf("bt: pairing reception %s (28 answered %02x)%s", got_n && got[0] ? "on" : "off", got_n ? got[0] : 0, v && !bt.radio ? " - radio is off" : "");
    }
    else if (streq(w, "search")) cmd_search(word(&arg));
    else if (streq(w, "pair")) cmd_pair(word(&arg));
    else if (streq(w, "accept")) { auth_answer(0, 0); }
    else if (streq(w, "reject")) { auth_answer(1, bt.auth_type == 0 ? "0" : 0); }                            /* [stock] PIN refusal carries "0" */
    else if (streq(w, "pin")) { a = word(&arg); if (!a) dprintf("bt: pin <digits>"); else auth_answer(0, a); }
    else if (streq(w, "list")) { if (!bt_list()) dprintf("bt: no complete answer to 0C"); show_list(); }
    else if (streq(w, "last")) { bt_last(); show_last(); }
    else if (streq(w, "delete")) {
        struct dev *d;
        if (!bt.list_n) bt_list();
        d = pick(bt.list, bt.list_n, word(&arg));
        if (!d) { dprintf("bt: delete <n|address> of a paired device (bt list)"); return; }
        if (!bt_req_bd(0x0D, 0, 0, d->bd, 0, 0, T_REPLY)) { dprintf("bt: no answer to 0D"); return; }
        dprintf("bt: %s %s (0D answered %02x)", got[0] ? "NOT deleted" : "deleted", bds(d->bd), got[0]);
        bt_list();
    }
    else if (streq(w, "connect")) { a = word(&arg); cmd_connect(a, word(&arg), 1); }
    else if (streq(w, "disconnect")) cmd_connect(word(&arg), 0, 0);
    else if (streq(w, "send")) {
        int l;
        while (*arg == ' ') arg++;
        l = (int)strlen(arg);
        if (!bt.datalink) { dprintf("bt: no data link (bt connect <data device>)"); return; }
        if (l < 1 || l > 0x80) { dprintf("bt: send <text>, 1..128 characters"); return; }
        v = bt_tx_data((const uint8_t *)arg, l);
        dprintf(v ? "bt: not sent (%d: BT_DEMP low)" : "bt: sent %d bytes as FE FE .. FD", v ? v : l);
    }
    else if (streq(w, "console")) {
        v = onoff(word(&arg));
        if (v < 0) { dprintf("bt: console on|off"); return; }
        if (!v) { dprintf("bt: console off"); bt.con = 0; conq_r = conq_w; return; }
        bt.con = 1;
        dprintf("bt: console on%s: lines from the data device run as commands, console text goes out as FE FE <text> FD", bt.datalink ? "" : " (waiting for a data link)");
    }
    else if (streq(w, "audio")) {
        uint8_t c;
        v = onoff(word(&arg));
        if (v < 0) { dprintf("bt: audio on|off"); return; }
        if (!bt.hs_conn) { dprintf("bt: no headset connected"); return; }
        c = v ? 0x1A : 0x1B;                                /* replicated from stock: 1A before audio is needed, 1B for power save (meaning inferred) */
        if (!bt_req_bd(c, 0, 0, bt.hs_bd, 0, 0, 2000)) { dprintf("bt: no answer to %s", v ? "1A" : "1B"); return; }
        dprintf("bt: headset audio link %s: %s answered %02x", v ? "on" : "off (power save)", v ? "1A" : "1B", got_n ? got[0] : 0);
    }
    else if (streq(w, "hs")) {
        static const char *const nm[3] = { "powersave", "onetouch", "pttbeep" };
        static const uint8_t cmdn[3] = { 0x09, 0x0A, 0x24 };
        a = word(&arg);
        if (a && streq(a, "send")) { hs_send(); dprintf("bt: 18 %02x %02x %02x 00 sent", bt.hs_set[0], bt.hs_set[1], bt.hs_set[2]); return; }
        for (int i = 0; a && i < 3; i++) if (streq(a, nm[i])) {
            v = onoff(word(&arg));
            if (v < 0) break;
            bt.hs_set[i] = (uint8_t)v;
            bt_tx(cmdn[i], &bt.hs_set[i], 1);               /* [stock FUN_20011f38..] one frame per changed setting, no reply awaited */
            dprintf("bt: %02x %02x sent (%s; setting names inferred from the menu order)", cmdn[i], v, nm[i]);
            return;
        }
        dprintf("bt: hs powersave %d onetouch %d pttbeep %d (bt hs <name> on|off, bt hs send)", bt.hs_set[0], bt.hs_set[1], bt.hs_set[2]);
    }
    else if (streq(w, "txstate")) {
        uint8_t b;
        v = onoff(word(&arg));
        if (v < 0) { dprintf("bt: txstate 0|1"); return; }
        b = (uint8_t)v; bt_tx(0x35, &b, 1);                 /* replicated from stock FUN_20012ad0 (sent when its transmit / audio state changes) */
        dprintf("bt: 35 %02x sent (replicated from stock)", b);
    }
    else if (streq(w, "serial")) cmd_serial(word(&arg));
    else if (streq(w, "dv")) {
        uint8_t p[0x90]; int l;
        while (*arg == ' ') arg++;
        l = (int)strlen(arg);
        if (l < 1 || l > 30) { dprintf("bt: dv <text>, 1..30 characters"); return; }
        if (!pin_get(5, 8)) { dprintf("bt: BT_DEMP low, not sent"); return; }
        bt_tx(0x81, p, esc_put(p, (const uint8_t *)arg, l));        /* [stock FUN_200162e0] 81 + escaped data, only with BT_DEMP high */
        dprintf("bt: 81 + %d bytes sent (DV data, replicated from stock)", l);
    }
    else if (streq(w, "init")) {
        a = word(&arg);
        if (!a || !streq(a, "FORGET-PAIRINGS")) { dprintf("bt: this erases every pairing in the module; type: bt init FORGET-PAIRINGS"); return; }
        bt_radio(0);                                        /* [stock states 0x44 / 0x45] 01 00, then 10 */
        if (!bt_req(0x10, 0, 0, 2000)) { dprintf("bt: no answer to 10"); return; }
        dprintf("bt: initialized (10 answered %02x %02x), radio off", got_n ? got[0] : 0, got_n > 1 ? got[1] : 0);
        links_clear(); bt_last(); bt_list();
    }
    else if (streq(w, "raw")) cmd_raw(arg);
    else { dprintf("bt: unknown subcommand '%s'", w); usage(); }
}

/* ---- firmware tests (group m_bt) ---- */
int t_m_btinfo(struct tctx *c);
int t_m_btradio(struct tctx *c);
int t_m_btinfo(struct tctx *c)
{
    int was = bt.up, down = 1;
    const char *e = bt_up();
    if (e) return t_fail(c, "%s", e);
    if (was) { if (!bt_req(0x0F, 0, 0, T_REPLY)) return t_fail(c, "driver up, no answer to 0F"); bt_local(); bt_list(); }
    if (!bt.info[0] || !bt.name[0]) { if (!was) bt_down(); return t_fail(c, "info '%s' / name '%s': 0F or 12 not answered", bt.info, bt.name); }
    if (!was) down = bt_down();
    if (!was && down <= 0) return t_fail(c, "version '%s' read, power-down request 00 not answered", bt.info);
    return t_pass(c, "version '%s', %s '%s', paired %d, %s", bt.info, bds(bt.bd), bt.name, bt.list_n,
                  was ? "driver left up" : "off, radio never enabled");
}
int t_m_btradio(struct tctx *c)
{
    int was = bt.up, had_radio = bt.radio, r1, r0 = 0, p1, p0; uint8_t b;
    const char *e = bt_up();
    if (e) return t_fail(c, "%s", e);
    r1 = bt_radio(1);
    b = 1; p1 = bt_req(0x28, &b, 1, T_REPLY) && got_n && got[0] == 1;
    b = 0; p0 = bt_req(0x28, &b, 1, T_REPLY) && got_n && got[0] == 0;
    if (!had_radio) r0 = bt_radio(0);
    if (!was) bt_down();
    if (r1 != 0) return t_fail(c, "radio enable 01 01: %s", r1 < 0 ? "no answer" : "refused");
    if (!p1 || !p0) return t_fail(c, "radio on, pairing reception 28 01 / 28 00 not echoed (%d %d)", p1, p0);
    if (r0 != 0) return t_fail(c, "radio disable 01 00: %s", r0 < 0 ? "no answer" : "refused");
    return t_pass(c, "01 01 -> 00, pairing reception 28 on / off echoed, %s, %s", had_radio ? "radio left on" : "01 00 -> 00", was ? "driver left up" : "powered down");
}
