/* open705 - WLAN module, part 1: SimpleLink host protocol for the CC3120 (transport, device, WLAN, NetCfg,
 * sockets, DNS). Written from the protocol facts in M_WLAN.md (stock firmware usage, the QEMU device model,
 * TI's published host-driver interface); no vendor code. Pins, RSPI1 set-up and the power sequence are those of
 * the stock firmware (FUN_20251824, FUN_2024ee5c, FUN_2024eec8), as in t_radio.c.
 *
 * Wire format (SPI, short sync words):
 *   host -> NWP : 21 43 34 12 | opcode u16 | len u16 | descriptor + payload, zero-padded to a multiple of 4
 *   NWP -> host : WI_IRQ high; host writes 65 87 78 56 and clocks: sync word (BA DC CD AB, tolerant match)
 *                 | opcode u16 | len u16 | TxPoolCnt u8, DevStatus u8, 6 more bytes | payload (len - 8 bytes)
 * A command with a response is answered by opcode & 0x7FFF; everything else is an event (wl_event()).
 * Polled and single-threaded: whoever waits pumps the module's messages. Never run on a radio. */
#include "diag.h"
#include "m_wlan.h"

struct wl_info wl;

/* ---- pins and RSPI1 (same register use as t_radio.c, which keeps its copies static) ---- */
#define STBCR10 0xFCFE043Cu
#define SP(o) (0xE800D000u + (o))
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
static int irq_level(void) { return (REG16(GPIO_PPR(2)) >> 5) & 1; }
static void spi_open(void)
{
    const uint16_t m = 0x00F0;                          /* P4_4..7, function 2 */
    REG8(STBCR10) = REG8(STBCR10) & (uint8_t)~0x40u; (void)REG8(STBCR10);
    rmw16(GPIO_PFC(4), m, m); rmw16(GPIO_PFCE(4), m, 0); rmw16(GPIO_PFCAE(4), m, 0);
    rmw16(GPIO_PBDC(4), m, 0); rmw16(GPIO_PIPC(4), 0, m); rmw16(GPIO_PMC(4), 0, m);
    REG8(SP(0x00)) = 0x00; REG8(SP(0x00)) = 0x08;       /* SPCR: master, disabled */
    REG8(SP(0x02)) = 0x20; REG8(SP(0x0A)) = 1; REG8(SP(0x0B)) = 0x20;   /* SPPCR, SPBR (16 Mbit/s), SPDCR byte access */
    REG8(SP(0x0C)) = 0; REG8(SP(0x0D)) = 0; REG8(SP(0x0E)) = 0; REG8(SP(0x08)) = 0;
    REG16(SP(0x10)) = 0x0700;                           /* SPCMD0: 8 bit, mode 0, MSB first */
    REG8(SP(0x20)) = 0xF0; REG8(SP(0x20)) = 0x30;       /* SPBFCR: reset both buffers, then trigger levels */
    REG8(SP(0x01)) = 0;
    REG8(SP(0x00)) = 0x48;                              /* SPE | MSTR */
}
static void spi_close(void)
{
    const uint16_t m = 0x00F0;
    REG8(SP(0x00)) = 0x00;
    rmw16(GPIO_PMC(4), m, 0); rmw16(GPIO_PIPC(4), m, 0); rmw16(GPIO_PM(4), 0, m);
    rmw16(GPIO_PFC(4), m, 0); rmw16(GPIO_PFCE(4), m, 0); rmw16(GPIO_PFCAE(4), m, 0);
    REG8(STBCR10) = REG8(STBCR10) | 0x40u; (void)REG8(STBCR10);
}
/* exchange n bytes (tx 0 = clock out FF, rx 0 = discard); up to 8 at a time through the transmit buffer */
static int spi_x(const uint8_t *tx, uint8_t *rx, int n)
{
    while (n > 0) {
        int k = n > 8 ? 8 : n;
        uint32_t t0 = ms_now();
        for (int i = 0; i < k; i++) REG8(SP(0x04)) = tx ? tx[i] : 0xFF;
        while ((int)(REG16(SP(0x22)) & 0x3Fu) < k) { if (ms_now() - t0 > 20) return WL_E_SPI; }    /* SPBFDR: bytes received */
        for (int i = 0; i < k; i++) { uint8_t v = REG8(SP(0x04)); if (rx) rx[i] = v; }
        if (tx) tx += k;
        if (rx) rx += k;
        n -= k;
    }
    return 0;
}

/* ---- little helpers ---- */
static uint16_t g16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t g32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t g32be(const uint8_t *p) { return (uint32_t)p[3] | (uint32_t)p[2] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[0] << 24; }
static void p16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void p32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
int wlan_ap_max_sta = 1;                /* AP option 0x13; stock value 1 (`wlan ap max <n>`, ap_max_sta= in the profile file) */
static int st16(const uint8_t *p) { return (int16_t)g16(p); }
static int quick(void) { return (boot_flags & BF_QUICK) != 0; }

const char *wlan_errstr(int e)
{
    switch (e) {
    case WL_E_TIMEOUT: return "no answer from the module in time";
    case WL_E_SPI:     return "RSPI1 transfer did not complete";
    case WL_E_SYNC:    return "WI_IRQ high but no valid message";
    case WL_E_STATE:   return "not possible in this state";
    case WL_E_PARAM:   return "bad parameter";
    case WL_E_ABORT:   return "aborted";
    case WL_E_DEVICE:  return "module error (wlan off, then wlan on)";
    case WL_E_AGAIN:   return "nothing received in time";
    case WL_E_NOIRQ:   return "no WI_IRQ (P2_5) after power-up: module silent";
    case WL_E_TXPOOL:  return "the module's transmit pool stayed empty";
    case WL_E_BUSY:    return "driver busy";
    case WL_E_CLOSED:  return "socket closed";
    case WL_E_REFUSED: return "the access point ended the connection";
    case -111: return "connection refused";
    case -161: return "no DNS answer";
    case -98:  return "address in use";
    case -13:  return "permission denied";
    case -9:   return "bad socket";
    case -10:  return "no free socket";
    }
    return "";
}

int wlan_parse_ip(const char *s, uint32_t *ip)
{
    uint32_t v = 0; int parts = 0;
    for (;;) {
        uint32_t o = 0; int d = 0;
        while (*s >= '0' && *s <= '9') { o = o * 10 + (uint32_t)(*s++ - '0'); if (++d > 3) return 0; }
        if (!d || o > 255) return 0;
        v = v << 8 | o; parts++;
        if (*s == '.' && parts < 4) { s++; continue; }
        break;
    }
    if (*s || parts != 4) return 0;
    *ip = v;
    return 1;
}

/* ---- sockets: state kept per module socket number ---- */
#define WL_RXMAX 1400
struct wsock {
    uint8_t used, type, dead, eof, rx_have;
    uint8_t recv_pending, rx_ready, acc_pending, acc_done, conn_done, close_done;
    int16_t conn_status, acc_sd, tx_err; int rx_err;
    uint16_t rx_len, rx_pos, acc_port, from_port;
    uint32_t acc_ip, from_ip;
    uint8_t sdb;                        /* 20261224: the socket byte the module gave (the handle; it goes back in every command) */
    uint8_t rx[WL_RXMAX];
};
/* 20261224 (radio: -30003 at the first socket): the module's socket byte is an index in bits 0..3 and more in bits 4..7 - TI's host
 * driver keeps the whole byte as the descriptor, sends it back in every command and finds its own state by sd & BSD_SOCKET_ID_MASK
 * (0x0F; socket.h, driver.c _SlDrvMsgRead / _SlFindAndSetActiveObj). Here the same: socks[] by the index, the byte kept in sdb;
 * a handle is believed only with the byte it was given as, an event is matched by the index (as TI). */
#define SK_IX(b) ((b) & (WL_NSOCK - 1))
static struct wsock socks[WL_NSOCK];
static struct wsock *sk_get(int sd) { return sd >= 0 && sd <= 0xFF && socks[SK_IX(sd)].used && socks[SK_IX(sd)].sdb == (uint8_t)sd ? &socks[SK_IX(sd)] : 0; }
static struct wsock *sk_ev(int b) { return socks[SK_IX(b)].used ? &socks[SK_IX(b)] : 0; }       /* the module's byte in an event */
static struct wsock *sk_new(int b, int type)    /* a socket the module has just made: 0 = a byte this side cannot take */
{
    struct wsock *k = &socks[SK_IX(b)];
    if (b < 0 || b > 0xFF || k->used) return 0;
    memset(k, 0, sizeof *k);
    k->used = 1; k->type = (uint8_t)type; k->sdb = (uint8_t)b;
    return k;
}
int wsock_count(void) { int n = 0; for (int i = 0; i < WL_NSOCK; i++) n += socks[i].used; return n; }
static void socks_dead(void) { for (int i = 0; i < WL_NSOCK; i++) if (socks[i].used) socks[i].dead = 1; }

/* ---- transport ---- */
static uint8_t rxm[1600], txm[1600];
static uint8_t in_drv, in_bg;
static uint8_t init_seen, stop_seen, dns_done;
static int32_t init_status;
static int dns_status;
static uint32_t dns_ip;
static uint16_t exp_op;                 /* response opcode a command waits for (0 = none) */
static uint8_t *exp_buf, exp_done;
static int exp_max, exp_len;

static void link_lost(int reason)
{
    wl.connected = wl.ip_ok = 0; wl.disc_reason = (uint8_t)reason; wl.disc_seen = 1;
    socks_dead();
}
static void sta_set(const uint8_t *mac, uint32_t ip, int add)
{
    int free_ = -1;
    for (int i = 0; i < WL_MAX_STA; i++) {
        if (wl.sta[i].used && !memcmp(wl.sta[i].mac, mac, 6)) {
            if (add < 0) wl.sta[i].used = 0; else if (add > 1) wl.sta[i].ip = ip;
            goto count;
        }
        if (!wl.sta[i].used && free_ < 0) free_ = i;
    }
    if (add > 0 && free_ >= 0) { wl.sta[free_].used = 1; memcpy(wl.sta[free_].mac, mac, 6); wl.sta[free_].ip = add > 1 ? ip : 0; }
count:
    wl.n_sta = 0;
    for (int i = 0; i < WL_MAX_STA; i++) wl.n_sta = (uint8_t)(wl.n_sta + wl.sta[i].used);
}

/* a message that is not the response somebody waits for */
static void wl_event(uint16_t op, const uint8_t *p, int n)
{
    struct wsock *k;
    switch (op) {
    case 0x0008:                        /* InitComplete {i32 Status, ChipId, MoreData} */
        if (n >= 4) { init_status = (int32_t)g32(p); init_seen = 1; }
        return;
    case 0x0073: stop_seen = 1; return;                 /* sl_Stop finished */
    case 0x0063: return;                                /* dummy: only carries TxPoolCnt */
    case 0x000C: case 0x0085:                           /* device abort / fatal error */
        wl.fatal = 1; wl.why_off = "the module reported a fatal error";
        log_printf("wlan: module event %04x (fatal), %d bytes", op, n);
        return;
    case 0x0880:                        /* connected {SsidLen, Ssid[32], Bssid[6], pad} */
        if (n >= 39) {
            int l = p[0] > 32 ? 32 : p[0];
            for (int i = 0; i < l; i++) wl.ssid[i] = (p[1 + i] >= 0x20 && p[1 + i] < 0x7F) ? (char)p[1 + i] : '?';   /* display copy */
            wl.ssid[l] = 0; memcpy(wl.bssid, p + 33, 6);
            wl.connected = 1; wl.disc_seen = 0;
        }
        return;
    case 0x0881:                        /* disconnected {SsidLen, Ssid[32], Bssid[6], ReasonCode} */
        link_lost(n >= 40 ? p[39] : 0);
        return;
    case 0x1825:                        /* IPv4 acquired {Ip, Gateway, Dns} */
        if (n >= 12) { wl.ip = g32(p); wl.gw = g32(p + 4); wl.dns = g32(p + 8); wl.ip_ok = 1; }
        return;
    case 0x082E: if (n >= 6) { sta_set(p, 0, 1); log_printf("wlan: station %02x:%02x:%02x:%02x:%02x:%02x joined", p[0], p[1], p[2], p[3], p[4], p[5]); } return;      /* AP: station added {Mac[6]} */
    case 0x082F: if (n >= 6) { sta_set(p, 0, -1); log_printf("wlan: station %02x:%02x:%02x:%02x:%02x:%02x left", p[0], p[1], p[2], p[3], p[4], p[5]); } return;       /* AP: station removed */
    case 0x182C: if (n >= 10) { sta_set(p + 4, g32(p), 2);                  /* AP: DHCP leased {Ip, Mac[6]} */
                                log_printf("wlan: station %02x:%02x:%02x:%02x:%02x:%02x has address %u.%u.%u.%u", p[4], p[5], p[6], p[7], p[8], p[9], p[3], p[2], p[1], p[0]); } return;
    case 0x182D: if (n >= 10) sta_set(p + 4, 0, 2); return;                /* AP: DHCP released */
    case 0x1820:                        /* DNS answer {i16 Status, pad, u32 Ip} */
        if (n >= 8) { dns_status = st16(p); dns_ip = g32(p + 4); dns_done = 1; }
        return;
    case 0x1006:                        /* connect finished {i16 Status, Sd} */
        if (n >= 4 && (k = sk_ev(p[2]))) { k->conn_status = (int16_t)st16(p); k->conn_done = 1; return; }
        break;
    case 0x1003:                        /* accept {i16 new Sd or error, Sd, Family, Port (net), pad, Addr (net)} */
        if (n >= 12 && (k = sk_ev(p[2]))) {
            k->acc_sd = (int16_t)st16(p); k->acc_port = (uint16_t)(p[4] << 8 | p[5]); k->acc_ip = g32be(p + 8);
            k->acc_pending = 0; k->acc_done = 1;
            return;
        }
        break;
    case 0x100A: case 0x100B: {         /* recv / recvfrom {i16 StatusOrLen, Sd, Family [, Port, pad, Addr]} + data */
        int hl = op == 0x100A ? 4 : 12, st;
        if (n < 4 || !(k = sk_ev(p[2]))) break;
        st = st16(p);
        k->recv_pending = 0; k->rx_ready = 1;
        if (st > 0 || (st == 0 && k->type == WL_UDP)) {
            int l = st > n - hl ? n - hl : st;
            if (l > WL_RXMAX) l = WL_RXMAX;
            if (l <= 0 && st > 0) { k->rx_err = WL_E_SYNC; return; }      /* length without data: not "closed" */
            if (l < 0) l = 0;
            memcpy(k->rx, p + hl, (size_t)l); k->rx_len = (uint16_t)l; k->rx_pos = 0; k->rx_have = 1;
            if (op == 0x100B && n >= 12) { k->from_port = (uint16_t)(p[4] << 8 | p[5]); k->from_ip = g32be(p + 8); }
        } else if (st == 0) k->eof = 1;
        else if (st != -11) k->rx_err = st;    /* -11 = EAGAIN: a receive time-out, ask again */
        return;
    }
    case 0x100E:                        /* transmit failed {i16 Status, Sd} */
        if (n >= 4 && (k = sk_ev(p[2]))) { k->tx_err = (int16_t)st16(p); return; }
        break;
    case 0x1010:                        /* socket closed {i16 Status, Sd} */
        if (n >= 4) { socks[SK_IX(p[2])].close_done = 1; return; }
        break;
    }
    wl.n_unknown++;
}

/* the sync word BA DC CD AB as a real module may send it: bit 7 of bytes 0, 1, 3 undefined on SPI, the low
 * three bits of byte 0 may carry a sequence number (bit 2 set) */
static int is_sync(const uint8_t *b)
{
    uint8_t b0 = b[0] & 0x7F;
    return (b0 == 0x3A || (b0 & 0x7C) == 0x3C) && (b[1] & 0x7F) == 0x5C && b[2] == 0xCD && (b[3] & 0x7F) == 0x2B;
}
/* 20261224 (owner): every transport / protocol error of the module is logged with what it is and what came from the module -
 * WI_IRQ now, the response awaited, the message / command counts and the bytes received - so one log from the radio says which
 * check failed. The first 20 since power-up, then every 50th (a module that keeps failing does not fill the log). */
static uint32_t tp_errs;
static void hexs(char *o, const uint8_t *p, int n)
{
    static const char d[] = "0123456789abcdef";
    int k = 0;
    for (int i = 0; i < n && i < 16; i++) { o[k++] = d[p[i] >> 4]; o[k++] = d[p[i] & 15]; o[k++] = ' '; }
    o[k ? k - 1 : 0] = 0;
}
static void tp_log(const char *what, int code, const uint8_t *a, int na, const uint8_t *b, int nb)
{
    char ha[16 * 3 + 1], hb[16 * 3 + 1];
    if (++tp_errs > 20u && tp_errs % 50u) return;
    hexs(ha, a, a ? na : 0); hexs(hb, b, b ? nb : 0);
    log_printf("wlan: transport error %u: %s (%d); WI_IRQ %d, awaited %04x, msgs %u, cmds %u; got [%s] [%s]", (unsigned)tp_errs, what, code,
               irq_level(), (unsigned)exp_op, (unsigned)wl.n_msg, (unsigned)wl.n_cmd, ha, hb);
}
/* 20261225 (radio, fw v06 log: 477 messages, then "no sync word in 1024 bytes after CNYS ... got [70 69 2e 67 70 69 2e 67 ..]" - the module
 * repeating the last word it sent, i.e. it had nothing to send, then the next command never answered): WI_IRQ stays high for a while
 * after a message has been clocked out. TI's host driver reads on the RISING EDGE only (_SlDrvRxIrqHandler), never on the level; a
 * CNYS while the module has nothing for us confuses it. So a high line counts as a new message only once it has been seen low since
 * the last read (here or in the middle of that read), or when it has stayed high for IRQ_STALE_MS (a low pulse missed by the polling). */
#define IRQ_STALE_MS 10u
static uint8_t irq_armed = 1;
static uint32_t irq_t_end;
static int msg_waiting(void)
{
    if (!irq_level()) { irq_armed = 1; return 0; }
    return irq_armed || ms_now() - irq_t_end >= IRQ_STALE_MS;
}
/* read one message (WI_IRQ is high) and route it; 0 or an error */
static int wl_read1(void)
{
    static const uint8_t cnys[4] = { 0x65, 0x87, 0x78, 0x56 };
    uint8_t w[4] = { 0, 0, 0, 0 }, h[4], tail[4], first[16];
    int i, len, r, skew, nf = 0;
    uint16_t op;
    if ((r = spi_x(cnys, 0, 4)) != 0) { tp_log("CNYS not sent", r, 0, 0, 0, 0); return r; }
    for (i = 0; i < 4096; i++) {
        w[0] = w[1]; w[1] = w[2]; w[2] = w[3];
        if ((r = spi_x(0, &w[3], 1)) != 0) { tp_log("transfer stopped looking for the sync word", r, first, nf, 0, 0); return r; }
        if (nf < 16) first[nf++] = w[3];
        if (i >= 3 && is_sync(w)) break;
    }
    if (i >= 4096) { tp_log("no sync word in 4096 bytes after CNYS (first 16, last 4)", WL_E_SYNC, first, nf, w, 4); return WL_E_SYNC; }
    /* 20261224 (radio: -30003 after the first name lookup, then no command answered until the module was given up): the module sends
     * whole 32-bit words. When the sync word starts `skew` bytes after a word boundary (it was not ready at once), the message ends
     * 4 - skew bytes before the end of its last word and those must be clocked out too (TI driver.c _SlDrvRxHdrRead *pAlignSize,
     * read by _SlDrvMsgRead after the payload); left behind, they came out at the next CNYS, which the module then did not see. */
    skew = (i - 3) & 3;
    /* the sync word may come again and again before the header. 20261225 (radio, fw v05 log: "the sync word more than 5 times ... got
     * [be dc cd ab]"): a real module repeats it, with its sequence number, until its message is ready - TI's _SlDrvRxHdrRead reads
     * repeats with no limit ("6. Scan for Double pattern"); here up to 256 words (1 kB, as the scan for the first one) */
    for (i = 0; ; i++) {
        if ((r = spi_x(0, h, 4)) != 0) { tp_log("transfer stopped in the header", r, first, nf, 0, 0); return r; }
        if (!is_sync(h)) break;
        if (i >= 255) { tp_log("the sync word more than 256 times", WL_E_SYNC, first, nf, h, 4); return WL_E_SYNC; }
    }
    op = g16(h); len = g16(h + 2);
    if (!irq_level()) irq_armed = 1;                   /* (down while the message is clocked out: the next high is a new one) */
    if (len < 8 || ((len + 3) & ~3) > (int)sizeof rxm) { tp_log("bad message length (bytes before + sync, header)", len, first, nf, h, 4); return WL_E_SYNC; }
    /* the length is the real one, the module pads the message to 4 bytes on the wire and waits for the host to clock the
     * pad out (TI _SL_PROTOCOL_ALIGN_SIZE); reading only len bytes left it mid-message and the next command was lost
     * (radio 2026-12-16: the 6-byte MAC answer at power-up, then no answer to any command) */
    if ((r = spi_x(0, rxm, (len + 3) & ~3)) != 0) { tp_log("transfer stopped in the payload (header)", r, h, 4, 0, 0); return r; }
    if (skew && (r = spi_x(0, tail, 4 - skew)) != 0) return r;     /* (the rest of the last word: see above) */
    wl.txpool = rxm[0];
    wl.n_msg++;
    if (exp_op && op == exp_op) {
        int n = len - 8;
        exp_len = n;
        if (n > exp_max) n = exp_max;
        if (n > 0 && exp_buf) memcpy(exp_buf, rxm + 8, (size_t)n);
        exp_op = 0; exp_done = 1;
    } else wl_event(op, rxm + 8, len - 8);
    return 0;
}
static int wl_read(void)                                /* one message; afterwards a high WI_IRQ counts only as msg_waiting() says */
{
    int r;
    irq_armed = 0;
    r = wl_read1();
    irq_t_end = ms_now();
    return r;
}
/* pump messages until *flag is set; ms = time limit; abortable = Ctrl-C / test time ends the wait */
static int wl_pump(const uint8_t *flag, uint32_t ms, int abortable)
{
    uint32_t t0 = ms_now(), k = 0;
    for (;;) {
        if (flag && *flag) return 0;
        if (msg_waiting() && ms_now() - t0 < ms + 100u) {         /* a module that never stops talking does not hold the CPU */
            int r = wl_read();
            if (r) return r;
            if ((++k & 7u) == 0) bg_poll();
            continue;
        }
        if (wl.fatal) return WL_E_DEVICE;
        if (ms_now() - t0 >= ms) return flag ? WL_E_TIMEOUT : 0;
        if (abortable && test_expired()) return WL_E_ABORT;
        bg_poll();
    }
}
/* send a command; rop != 0: wait for that response and copy its payload -> payload length */
static int wl_cmd(uint16_t op, const void *desc, int dlen, const void *pay, int plen, uint8_t *resp, int rmax, uint32_t ms)
{
    int n = dlen + plen, tot = (n + 3) & ~3, r;
    if (!wl.up) return WL_E_STATE;
    if (wl.fatal) return WL_E_DEVICE;
    if (tot + 8 > (int)sizeof txm) return WL_E_PARAM;
    txm[0] = 0x21; txm[1] = 0x43; txm[2] = 0x34; txm[3] = 0x12;
    p16(txm + 4, op); p16(txm + 6, (uint32_t)tot);
    if (dlen) memcpy(txm + 8, desc, (size_t)dlen);
    if (plen) memcpy(txm + 8 + dlen, pay, (size_t)plen);
    memset(txm + 8 + n, 0, (size_t)(tot - n));
    if (resp) { exp_op = op & 0x7FFF; exp_buf = resp; exp_max = rmax; exp_done = 0; exp_len = 0; memset(resp, 0, (size_t)rmax); }
    if ((r = spi_x(txm, 0, tot + 8)) != 0) { exp_op = 0; return r; }
    wl.n_cmd++;
    if (!resp) return 0;
    r = wl_pump(&exp_done, ms, 0);
    if (r) { uint8_t o[2] = { (uint8_t)op, (uint8_t)(op >> 8) }; tp_log(r == WL_E_TIMEOUT ? "no answer to the command (opcode)" : "the answer to the command not read (opcode)", r, o, 2, 0, 0); }
    exp_op = 0;
    if (r == WL_E_TIMEOUT) { wl.fatal = 1; wl.why_off = "the module stopped answering"; }
    return r ? r : exp_len > rmax ? rmax : exp_len;     /* never more than what was copied */
}
/* command whose response starts with an i16 status -> that status (<= 0 as the module gave it) or an error */
static int wl_basic(uint16_t op, const void *desc, int dlen, uint8_t *resp, int rmax)
{
    uint8_t loc[8];
    int r;
    if (!resp) { resp = loc; rmax = sizeof loc; }
    r = wl_cmd(op, desc, dlen, 0, 0, resp, rmax, 5000);
    if (r < 0) return r;
    if (r < 2) { uint8_t o[2] = { (uint8_t)op, (uint8_t)(op >> 8) }; tp_log("answer shorter than its status (opcode, answer)", r, o, 2, resp, r); return WL_E_SYNC; }
    return st16(resp);
}
/* Get: {u16 Status, u16 Id, u16 Option, u16 Len} -> same header + data; returns the data length, *opt = option returned */
static int wl_get(uint16_t op, int id, int *opt, uint8_t *data, int len)
{
    uint8_t d[8], r[8 + 64];
    int n, l;
    if (len > 64) return WL_E_PARAM;
    p16(d, 0); p16(d + 2, (uint32_t)id); p16(d + 4, (uint32_t)(opt ? *opt : 0)); p16(d + 6, (uint32_t)len);
    n = wl_cmd(op, d, 8, 0, 0, r, sizeof r, 5000);
    if (n < 0) return n;
    if (n < 8) return WL_E_SYNC;
    if (st16(r) < 0) return st16(r);
    l = g16(r + 6);
    if (l > n - 8) l = n - 8;
    if (l > len) l = len;
    memcpy(data, r + 8, (size_t)l);
    if (opt) *opt = g16(r + 4);
    return l;
}
static int wl_set(uint16_t op, int id, int opt, const void *val, int len)
{
    uint8_t d[8 + 72];
    if (len > 72) return WL_E_PARAM;
    p16(d, 0); p16(d + 2, (uint32_t)id); p16(d + 4, (uint32_t)opt); p16(d + 6, (uint32_t)len);
    memcpy(d + 8, val, (size_t)len);
    return wl_basic(op, d, 8 + len, 0, 0);
}

/* ---- power ---- */
static void state_down(void)
{
    wl.up = wl.connected = wl.ip_ok = wl.n_sta = 0;
    memset(wl.sta, 0, sizeof wl.sta);
    memset(socks, 0, sizeof socks);
    exp_op = 0;
    wlan_con_reset();
}
static void power_off(void)
{
    pin_out(2, 1, 0); pin_out(2, 4, 0);                 /* nHIB low, nRESET low, then the supply (stock FUN_2024eec8) */
    { uint32_t t0 = ms_now(), d = quick() ? 5u : 200u; while (ms_now() - t0 < d) bg_poll(); }
    pin_out(2, 0, 0);
    spi_close();
    pin_in(2, 0); pin_in(2, 1); pin_in(2, 4);
    state_down();
}
static void wait_plain(uint32_t ms) { uint32_t t0 = ms_now(); while (ms_now() - t0 < ms) bg_poll(); }
/* the fault path (periph_all_off) or the old `wlan` test took the supply away behind the driver's back */
static int power_check(void)
{
    if (!wl.up) return 0;
    if ((REG16(GPIO_P(2)) & 0x0003u) == 0x0003u && !(REG16(GPIO_PM(2)) & 0x0003u)) return 0;
    spi_close();
    pin_in(2, 0); pin_in(2, 1); pin_in(2, 4);
    state_down();
    wl.why_off = "power to the module was switched off outside the driver (fault path)";
    log_printf("wlan: %s", wl.why_off);
    return 1;
}
static int wait_init(uint32_t irq_ms)
{
    uint32_t t0 = ms_now();
    int r;
    init_seen = 0;
    while (!irq_level()) { if (ms_now() - t0 >= irq_ms) return WL_E_NOIRQ; bg_poll(); }
    if ((r = wl_pump(&init_seen, 2000, 0)) != 0) return r;
    log_printf("wlan: InitComplete %08x after %u ms", (uint32_t)init_status, (unsigned)(ms_now() - t0));
    switch ((uint32_t)init_status) {                    /* INIT_STA_OK / INIT_AP_OK / INIT_P2P_OK; the others are *_ERR */
    case 0x11111111u: wl.role = WL_ROLE_STA; return 0;
    case 0x33333333u: wl.role = WL_ROLE_AP; return 0;
    case 0x55555555u: wl.role = WL_ROLE_P2P; return 0;
    }
    log_printf("wlan: InitComplete status %08x", (uint32_t)init_status);
    return WL_E_DEVICE;
}
static int x_start(void)
{
    int r, opt;
    if (wl.up) return 0;
    memset(&wl, 0, sizeof wl);
    memset(socks, 0, sizeof socks);
    pin_in(2, 5);
    spi_open();
    pin_out(2, 4, 0); pin_out(2, 1, 0); pin_out(2, 0, 1);       /* reset low, hibernate, supply on */
    wait_plain(5);
    pin_out(2, 4, 1);
    wait_plain(25);
    pin_out(2, 1, 1);                                           /* nHIB high: the network processor boots */
    wl.up = 1;
    r = wait_init(3000);                                        /* stock waits a fixed 1350 ms */
    if (!r) { opt = 12; r = wl_get(0x8466, 1, &opt, wl.ver, 20); if (r >= 0 && r < 16) r = WL_E_SYNC; }     /* sl_DeviceGet: version */
    if (r >= 0) { opt = 0; r = wl_get(0x8433, 2, &opt, wl.mac, 6); }                                         /* sl_NetCfgGet: MAC */
    if (r < 0) { power_off(); wl.fatal = 0; return r; }
    return 0;
}
static int stop_cmd(void)
{
    uint8_t d[4] = { 100, 0, 0, 0 }, rs[4];                     /* sl_Stop {u16 Timeout ms, pad} */
    int r;
    if (wl.fatal) return WL_E_DEVICE;
    stop_seen = 0;
    { uint32_t t0 = ms_now();
    r = wl_cmd(0x8473, d, 4, 0, 0, rs, 4, 2000);
    if (r >= 0) wl_pump(&stop_seen, 1000, 0);                   /* the "stopped" event; its absence is not an error */
    log_printf("wlan: sl_Stop: %d, status %d, stopped event %s after %u ms", r, r >= 2 ? st16(rs) : 0, stop_seen ? "seen" : "NOT seen", (unsigned)(ms_now() - t0)); }
    return r < 0 ? r : 0;
}
static int x_stop(void)
{
    int r = 0;
    if (!wl.up) return 0;
    r = stop_cmd();
    power_off();
    wl.fatal = 0;
    return r == WL_E_DEVICE ? 0 : r;
}
/* restart as ICOM's firmware does it (sl_Stop(0) FUN_202521ec + sl_Start FUN_20251f30): NO stop command, nHIB low 10 ms
 * (sl_DeviceDisable FUN_20251e98), again 10 ms in sl_Start, nHIB high, 50 ms (FUN_20251e84), InitComplete. On the radio
 * (2026-12-16) a restart after the stop command came back in the old role: sl_WlanSetMode did not take effect. */
static int x_restart(void)
{
    if (!wl.up) return WL_E_STATE;
    pin_out(2, 1, 0);                                           /* hibernate */
    wait_plain(20);
    wl.connected = wl.ip_ok = wl.n_sta = 0;
    memset(wl.sta, 0, sizeof wl.sta);
    memset(socks, 0, sizeof socks);
    wlan_con_reset();
    pin_out(2, 1, 1);
    return wait_init(3000);
}

/* ---- WLAN ---- */
static int x_ip_get(void)
{
    uint8_t d[16];
    int opt = 0, r = wl_get(0x8433, wl.role == WL_ROLE_AP ? 8 : 7, &opt, d, 16);    /* SL_NETCFG_IPV4_AP/STA_ADDR_MODE */
    if (r < 0) return r;
    if (r < 16) return WL_E_SYNC;
    wl.ip = g32(d); wl.mask = g32(d + 4); wl.gw = g32(d + 8); wl.dns = g32(d + 12);
    wl.dhcp = wl.role == WL_ROLE_STA && opt != 0;
    return 0;
}
static int scan_policy(int on)
{
    uint8_t d[8] = { 0x20, 0, (uint8_t)(on ? 1 : 0), (uint8_t)(on ? 4 : 0), 10, 0, 0, 0 };   /* SL_WLAN_POLICY_SCAN, interval 10 s */
    return wl_basic(0x8C86, d, on ? 8 : 4, 0, 0);
}
static int x_scan(struct wl_net *list, int max, uint32_t wait)
{
    static uint8_t r[4 + 44 * 20];
    uint32_t t0 = ms_now();
    int n = 0, e;
    if (!wl.up) return WL_E_STATE;
    if (wl.role != WL_ROLE_STA) return WL_E_STATE;
    if (max > 20) max = 20;
    if ((e = scan_policy(1)) < 0) return e;
    for (;;) {                                          /* the list is empty or "try again" while the module scans */
        uint8_t d[4] = { 0, (uint8_t)max, 0, 0 };       /* sl_WlanGetNetworkList {Index, Count} */
        e = wl_cmd(0x8C8C, d, 4, 0, 0, r, sizeof r, 5000);
        if (e < 0) break;
        n = e >= 4 ? st16(r) : 0;
        if (n > (e - 4) / 44) n = (e - 4) / 44;
        if (n > max) n = max;                           /* the count is the module's word: never beyond the buffers */
        if (n > 0 || ms_now() - t0 >= wait) { e = 0; break; }
        if ((e = wl_pump(0, 300, 1)) < 0) break;
    }
    scan_policy(0);
    if (e < 0) return e;
    if (n < 0) n = 0;
    for (int i = 0; i < n; i++) {                       /* {Ssid[32], Bssid[6], SsidLen, Rssi, SecurityInfo u16, Channel, pad} */
        const uint8_t *p = r + 4 + 44 * i;
        int l = p[38] > 32 ? 32 : p[38];
        memcpy(list[i].ssid, p, (size_t)l); list[i].ssid[l] = 0;
        memcpy(list[i].bssid, p + 32, 6);
        list[i].rssi = (int8_t)p[39]; list[i].secinfo = g16(p + 40); list[i].channel = p[42];
        list[i].sec = (uint8_t)((list[i].secinfo >> 8) & 7);    /* bitmap: 1 WEP, 2 WPA, 4 WPA2 */
    }
    return n;
}
static int x_disconnect(void)
{
    uint8_t rs[4];
    int was = wl.connected, r;
    if (!wl.up) return WL_E_STATE;
    r = wl_cmd(0x8C81, 0, 0, 0, 0, rs, 4, 5000);        /* status 1 = was not connected */
    if (r < 0) return r;
    if (was) { wl.disc_seen = 0; wl_pump(&wl.disc_seen, 1000, 0); }
    wl.connected = wl.ip_ok = 0; wl.disc_seen = 0;
    socks_dead();
    return 0;
}
static int x_connect(const char *ssid, const char *pass, int sec, uint32_t wait)
{
    uint8_t d[9 + 32 + 64];
    int sl = (int)strlen(ssid), kl = pass ? (int)strlen(pass) : 0, r;
    uint32_t t0;
    if (!wl.up || wl.role != WL_ROLE_STA) return WL_E_STATE;
    if (sl < 1 || sl > 32 || kl > 64 || (sec != WL_SEC_OPEN && kl < 1)) return WL_E_PARAM;
    if (sec == WL_SEC_OPEN) kl = 0;
    if (wl.connected && (r = x_disconnect()) < 0) return r;
    memset(d, 0, sizeof d);                             /* sl_WlanConnect {SecType, SsidLen, Bssid[6], PasswordLen} + ssid + key */
    d[0] = (uint8_t)sec; d[1] = (uint8_t)sl; d[8] = (uint8_t)kl;
    memcpy(d + 9, ssid, (size_t)sl);
    if (kl) memcpy(d + 9 + sl, pass, (size_t)kl);
    wl.disc_seen = 0; wl.ip_ok = 0;
    r = wl_basic(0x8C80, d, 9 + sl + kl, 0, 0);
    memset(d, 0, sizeof d); memset(txm, 0, sizeof txm);          /* the key does not stay in RAM */
    if (r < 0) return r;
    t0 = ms_now();
    for (;;) {
        if (wl.ip_ok) break;
        if (wl.disc_seen) return WL_E_REFUSED;
        if (ms_now() - t0 >= wait) { r = WL_E_TIMEOUT; break; }
        if ((r = wl_pump(0, 20, 1)) < 0) break;
    }
    if (!wl.ip_ok) { x_disconnect(); return r < 0 ? r : WL_E_TIMEOUT; }      /* the module would keep trying */
    return x_ip_get();
}
static int x_ap_start(const char *ssid, const char *pass, int channel)
{
    int sl = (int)strlen(ssid), kl = pass ? (int)strlen(pass) : 0, r;
    uint8_t v[4] = { 0, 0, 0, 0 };
    if (!wl.up) return WL_E_STATE;
    if (sl < 1 || sl > 32 || (kl && (kl < 8 || kl > 63)) || channel < 0 || channel > 13) return WL_E_PARAM;
    for (int k = 0; wl.role != WL_ROLE_AP; k++) {             /* as stock: SetMode(2), restart, until the module comes up as AP */
        if (k >= 3) return WL_E_DEVICE;
        v[0] = WL_ROLE_AP; r = wl_basic(0x8CB4, v, 4, 0, 0); log_printf("wlan: sl_WlanSetMode(AP): %d", r);   /* sl_WlanSetMode */
        if (r < 0) return r;
        if ((r = x_restart()) < 0) return r;
        log_printf("wlan: after the role restart: role %d", wl.role);
    }
    /* sl_WlanSet, SL_WLAN_CFG_AP_ID 0: SSID 0, CHANNEL 3, HIDDEN_SSID 4, SECURITY_TYPE 6, PASSWORD 7 (stock FUN_2024f34c) */
    if ((r = wl_set(0x8CB5, 0, 0, ssid, sl)) < 0) return r;
    v[0] = kl ? WL_SEC_WPA2 : WL_SEC_OPEN;
    if ((r = wl_set(0x8CB5, 0, 6, v, 1)) < 0) return r;
    if (kl && (r = wl_set(0x8CB5, 0, 7, pass, kl)) < 0) return r;
    memset(txm, 0, sizeof txm);
    v[0] = 0;
    if ((r = wl_set(0x8CB5, 0, 4, v, 1)) < 0) return r;
    if (channel) { v[0] = (uint8_t)channel; if ((r = wl_set(0x8CB5, 0, 3, v, 1)) < 0) return r; }
    /* as ICOM's firmware sets its access point up (FUN_2024f34c / FUN_2024f0dc; M_WLAN.md "Access point as stock"):
     * DHCP server pool .10 - .19 with a 4096 s lease, station ageing 60 s, maximum stations (stock 1), AP TX power 0,
     * address 192.168.59.1 / 24 with itself as gateway and name server. All of it takes effect at the restart below. */
    {
        uint8_t b[16];
        p32(b, 4096); p32(b + 4, (WL_AP_IP & 0xFFFFFF00u) | 10u); p32(b + 8, (WL_AP_IP & 0xFFFFFF00u) | 0x13u);
        if ((r = wl_set(0x9C0B, 2, 0, b, 12)) < 0) return r;            /* sl_NetAppSet, DHCP server (app 2), basic option 0 {lease, first, last} */
        p16(b, 60);
        if ((r = wl_set(0x8CB5, 0, 0x1A, b, 2)) < 0) return r;          /* AP option 0x1A, u16 60: station ageing time */
        v[0] = (uint8_t)(wlan_ap_max_sta >= 1 && wlan_ap_max_sta <= WL_MAX_STA ? wlan_ap_max_sta : 1);
        if ((r = wl_set(0x8CB5, 0, 0x13, v, 1)) < 0) return r;          /* AP option 0x13: maximum stations (stock writes 1) */
        v[0] = 0;
        if ((r = wl_set(0x8CB5, 1, 0x0B, v, 1)) < 0) return r;          /* general option 0x0B: AP TX power, 0 = full */
        p32(b, WL_AP_IP); p32(b + 4, 0xFFFFFF00u); p32(b + 8, WL_AP_IP); p32(b + 12, WL_AP_IP);
        if ((r = wl_set(0x8432, 8, 4, b, 16)) < 0) return r;            /* sl_NetCfgSet, AP address (id 8, option 4) {ip, mask, gateway, dns} */
    }
    if ((r = x_restart()) < 0) return r;
    if (wl.role != WL_ROLE_AP) return WL_E_DEVICE;
    if ((r = wl_pump(&wl.ip_ok, 5000, 1)) < 0) return r;        /* the AP reports its own address when it is up */
    return x_ip_get();
}
static int x_sta_role(void)
{
    uint8_t v[4] = { WL_ROLE_STA, 0, 0, 0 };
    int r;
    if (!wl.up) return WL_E_STATE;
    if (wl.role == WL_ROLE_STA) return 0;
    for (int k = 0; wl.role != WL_ROLE_STA; k++) {
        if (k >= 3) return WL_E_DEVICE;
        if ((r = wl_basic(0x8CB4, v, 4, 0, 0)) < 0) return r;
        if ((r = x_restart()) < 0) return r;
    }
    return 0;
}

/* ---- sockets ---- */
static void addr_put(uint8_t *d, int sd, uint32_t ip, uint16_t port)   /* _SocketAddrIPv4Command_t; port / address in network order */
{
    memset(d, 0, 12);
    d[2] = (uint8_t)sd; d[3] = 0x20;                    /* family SL_AF_INET in the high nibble */
    d[4] = (uint8_t)(port >> 8); d[5] = (uint8_t)port;
    d[8] = (uint8_t)(ip >> 24); d[9] = (uint8_t)(ip >> 16); d[10] = (uint8_t)(ip >> 8); d[11] = (uint8_t)ip;
}
static int x_open(int type)
{
    uint8_t d[4] = { 2, (uint8_t)type, 0, 0 }, rs[4];           /* sl_Socket {Domain, Type, Protocol, pad} */
    int r = wl_basic(0x9401, d, 4, rs, 4), sd;
    if (r < 0) return r;
    sd = rs[2];
    if (!sk_new(sd, type)) { struct wsock *o = &socks[SK_IX(sd)]; uint8_t s[4] = { o->used, o->dead, o->sdb, o->type }; tp_log("socket byte not taken: index in use (answer; slot used, dead, byte, type)", sd, rs, 4, s, 4); return WL_E_SYNC; }
    return sd;
}
static int x_close(int sd)
{
    struct wsock *k = sk_get(sd);
    uint8_t d[4] = { (uint8_t)sd, 0, 0, 0 };
    int r;
    if (!k) return WL_E_CLOSED;
    k->close_done = 0;
    r = wl_basic(0x9402, d, 4, 0, 0);
    if (r == 0) wl_pump(&k->close_done, 500, 0);        /* "closed" event of newer service packs; not required */
    k->used = 0;
    return r == -9 ? 0 : r;                             /* the module had dropped it already (link loss) */
}
static struct wsock *sk_live(int sd, int *e)
{
    struct wsock *k = sk_get(sd);
    *e = !wl.up ? WL_E_STATE : !k || k->dead ? WL_E_CLOSED : 0;
    return *e ? 0 : k;
}
static int x_bind(int sd, uint16_t port)
{
    uint8_t d[12]; int e;
    if (!sk_live(sd, &e)) return e;
    addr_put(d, sd, 0, port);
    return wl_basic(0x9404, d, 12, 0, 0);
}
static int x_tcp_connect(int sd, uint32_t ip, uint16_t port, uint32_t wait)
{
    uint8_t d[12]; int e;
    struct wsock *k = sk_live(sd, &e);
    if (!k) return e;
    if (k->type != WL_TCP) return WL_E_PARAM;
    addr_put(d, sd, ip, port);
    k->conn_done = 0;
    if ((e = wl_basic(0x9406, d, 12, 0, 0)) < 0) return e;
    if ((e = wl_pump(&k->conn_done, wait, 1)) < 0) return e;
    return k->conn_status;
}
static int x_listen(int sd, int backlog)
{
    uint8_t d[4] = { (uint8_t)sd, (uint8_t)backlog, 0, 0 }; int e;
    if (!sk_live(sd, &e)) return e;
    return wl_basic(0x9405, d, 4, 0, 0);
}
static int x_accept(int sd, uint32_t *ip, uint16_t *port, uint32_t wait)
{
    int e, n;
    struct wsock *k = sk_live(sd, &e);
    if (!k) return e;
    if (!k->acc_pending && !k->acc_done) {
        uint8_t d[4] = { (uint8_t)sd, 2, 0, 0 };        /* sl_Accept {Sd, Family, pad} */
        if ((e = wl_basic(0x9403, d, 4, 0, 0)) < 0) return e;
        k->acc_pending = 1;
    }
    if (!k->acc_done) {
        if (!wait) return WL_E_AGAIN;
        e = wl_pump(&k->acc_done, wait, 1);
        if (e == WL_E_TIMEOUT) return WL_E_AGAIN;
        if (e < 0) return e;
    }
    k->acc_done = 0;
    n = k->acc_sd;
    if (n < 0) return n;
    if (!sk_new(n, WL_TCP)) { struct wsock *o = &socks[SK_IX(n & 0xFF)]; uint8_t s[4] = { o->used, o->dead, o->sdb, o->type }; tp_log("accepted socket not taken: index in use (slot used, dead, byte, type)", n, s, 4, 0, 0); return WL_E_SYNC; }
    if (ip) *ip = k->acc_ip;
    if (port) *port = k->acc_port;
    return n;
}
/* flow control: the module counts its free transmit buffers in every message header. With one or none left
 * nothing is sent; a cheap Get brings a fresh count. */
static int tx_room(void)
{
    uint8_t m[6]; int opt = 0, r;
    if (wl.txpool > 1) return 0;
    for (int i = 0; i < 8; i++) {
        if ((r = wl_get(0x8433, 2, &opt, m, 6)) < 0) return r;
        if (wl.txpool > 1) return 0;
        if ((r = wl_pump(0, 250, 1)) < 0) return r;
    }
    return WL_E_TXPOOL;
}
static int x_sendto(int sd, const void *p, int n, uint32_t ip, uint16_t port, int to)
{
    const uint8_t *s = p;
    int e, done = 0;
    struct wsock *k = sk_live(sd, &e);
    if (!k) return e;
    if (n < 0 || (k->type == WL_UDP && (n > WL_RXMAX || !to)) || (k->type == WL_TCP && to)) return WL_E_PARAM;
    if (k->tx_err) { e = k->tx_err; k->tx_err = 0; return e; }
    while (done < n) {
        uint8_t d[12];
        int c = n - done > WL_RXMAX ? WL_RXMAX : n - done;
        if ((e = tx_room()) < 0) return e;
        addr_put(d, sd, ip, port);
        p16(d, (uint32_t)c);                            /* {u16 Len, Sd, FamilyAndFlags [, Port, pad, Addr]} + data; no response */
        if (!to) d[3] = 0;
        if ((e = wl_cmd(to ? 0x940D : 0x940C, d, to ? 12 : 4, s + done, c, 0, 0, 0)) < 0) return e;
        if (wl.txpool) wl.txpool--;
        done += c;
    }
    return n;
}
static int x_recvfrom(int sd, void *p, int max, uint32_t *ip, uint16_t *port, uint32_t wait, int from)
{
    int e;
    uint32_t t0 = ms_now(), el;
    struct wsock *k = sk_get(sd);
    if (!wl.up) return WL_E_STATE;
    if (!k) return WL_E_CLOSED;
    for (;;) {
        if (k->rx_have) {                               /* TCP: the rest stays for the next call; UDP: one datagram per call */
            int n = k->rx_len - k->rx_pos;
            if (n > max) n = max;
            memcpy(p, k->rx + k->rx_pos, (size_t)n);
            k->rx_pos = (uint16_t)(k->rx_pos + n);
            if (k->type == WL_UDP || k->rx_pos >= k->rx_len) k->rx_have = 0;
            if (ip) *ip = k->from_ip;
            if (port) *port = k->from_port;
            return n;
        }
        if (k->eof) return 0;
        if (k->rx_err) { e = k->rx_err; k->rx_err = 0; return e; }
        if (k->dead) return WL_E_CLOSED;
        k->rx_ready = 0;
        if (!k->recv_pending) {
            uint8_t d[4] = { 0, 0, (uint8_t)sd, (uint8_t)(from ? 0x20 : 0) };
            p16(d, WL_RXMAX);                           /* sl_Recv / sl_RecvFrom {u16 max, Sd, FamilyAndFlags}; answered by an event */
            if ((e = wl_cmd(from ? 0x940B : 0x940A, d, 4, 0, 0, 0, 0, 0)) < 0) return e;
            k->recv_pending = 1;
        }
        if (!wait) {
            if (msg_waiting() && (e = wl_read()) < 0) return e;
            if (!k->rx_ready) return WL_E_AGAIN;
            continue;
        }
        if ((el = ms_now() - t0) >= wait) return WL_E_AGAIN;      /* one limit for the whole call */
        e = wl_pump(&k->rx_ready, wait - el, 1);
        if (e == WL_E_TIMEOUT) return WL_E_AGAIN;
        if (e < 0) return e;
    }
}
static int x_dns(const char *name, uint32_t *ip, uint32_t wait)
{
    uint8_t d[4 + 128];
    int l = (int)strlen(name), r;
    if (wlan_parse_ip(name, ip)) return 0;
    if (!wl.up || !wl.ip_ok) return WL_E_STATE;
    if (l < 1 || l > 127) return WL_E_PARAM;
    p16(d, (uint32_t)l); d[2] = 2; d[3] = 0;            /* sl_NetAppDnsGetHostByName {u16 Len, Family, pad} + name */
    memcpy(d + 4, name, (size_t)l);
    dns_done = 0;
    if ((r = wl_basic(0x9C20, d, 4 + l, 0, 0)) < 0) return r;
    if ((r = wl_pump(&dns_done, wait, 1)) < 0) return r;
    if (dns_status < 0) return dns_status;
    if (!dns_ip) return -161;
    *ip = dns_ip;
    return 0;
}

/* ---- public entry points: one caller at a time (the background service never runs inside a call) ---- */
#define API(call) do { int r_; if (in_drv) return WL_E_BUSY; in_drv = 1; power_check(); r_ = (call); in_drv = 0; return r_; } while (0)
int wlan_start(void) { API(x_start()); }
int wlan_stop(void) { API(x_stop()); }
int wlan_restart(void) { API(x_restart()); }
int wlan_scan(struct wl_net *list, int max, uint32_t wait_ms) { API(x_scan(list, max, wait_ms)); }
int wlan_connect(const char *ssid, const char *pass, int sec, uint32_t wait_ms) { API(x_connect(ssid, pass, sec, wait_ms)); }
int wlan_disconnect(void) { API(x_disconnect()); }
int wlan_ip_get(void) { API(wl.up ? x_ip_get() : WL_E_STATE); }
int wlan_ap_start(const char *ssid, const char *pass, int channel) { API(x_ap_start(ssid, pass, channel)); }
int wlan_sta_role(void) { API(x_sta_role()); }
int wsock_open(int type) { API(wl.up ? x_open(type) : WL_E_STATE); }
int wsock_close(int sd) { API(x_close(sd)); }
int wsock_bind(int sd, uint16_t port) { API(x_bind(sd, port)); }
int wsock_connect(int sd, uint32_t ip, uint16_t port, uint32_t wait_ms) { API(x_tcp_connect(sd, ip, port, wait_ms)); }
int wsock_listen(int sd, int backlog) { API(x_listen(sd, backlog)); }
int wsock_accept(int sd, uint32_t *ip, uint16_t *port, uint32_t wait_ms) { API(x_accept(sd, ip, port, wait_ms)); }
int wsock_send(int sd, const void *p, int n) { API(x_sendto(sd, p, n, 0, 0, 0)); }
int wsock_sendto(int sd, const void *p, int n, uint32_t ip, uint16_t port) { API(x_sendto(sd, p, n, ip, port, 1)); }
int wsock_recv(int sd, void *p, int max, uint32_t wait_ms) { API(x_recvfrom(sd, p, max, 0, 0, wait_ms, 0)); }
int wsock_recvfrom(int sd, void *p, int max, uint32_t *ip, uint16_t *port, uint32_t wait_ms) { API(x_recvfrom(sd, p, max, ip, port, wait_ms, 1)); }
int wlan_dns(const char *name, uint32_t *ip, uint32_t wait_ms) { API(x_dns(name, ip, wait_ms)); }
int wlan_cfg_get(uint16_t op, int id, int *opt, uint8_t *data, int len) { API(wl.up ? wl_get(op, id, opt, data, len) : WL_E_STATE); }
int wlan_active(void) { if (!in_drv) power_check(); return wl.up; }
void wlan_toplevel(void) { in_drv = 0; in_bg = 0; power_check(); }      /* console command / test entry: a fault may have left the flags set */

/* background service, from bg_poll(): one pending message per call, then the console service */
void wlan_bg(void)
{
    static uint32_t since;
    if (in_bg && ms_now() - since > 10000u) in_bg = in_drv = 0;        /* a fault threw the CPU out of the service: start again */
    if (!wl.up || in_drv || in_bg) return;
    in_bg = 1; since = ms_now();
    if (!power_check() && !wl.fatal) {
        if (msg_waiting()) { in_drv = 1; wl_read(); in_drv = 0; }
        wlan_con_step();
    }
    in_bg = 0;
}
