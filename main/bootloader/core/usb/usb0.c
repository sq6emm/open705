/* open705 bootloader - USB0 function driver + CDC-ACM console transport (con_* of include/con.h).
 *
 * Polled, no interrupts (the GIC line of USBI0, id 73, is never enabled). Full speed: the path is
 * micro-USB J -> MAX14656 IC1251 (data switch) -> TUSB2046 IC1221 hub (USB 1.1, port 2) -> CPU
 * DP0/DM0 (SM PDF p87, MAIN UNIT 8/8), so HSE is left clear exactly as the stock driver does.
 *
 * Hardware facts used (see docs in main/bootloader/core/usb/README.md):
 *  - UPWS = P7_13 high switches USB3R3V (hub IC1221 + codec). Without it the hub is dead and the PC
 *    sees nothing. Bit 15 of the same port is PWRS: only bit 13 is touched (PSR7 masked write).
 *  - VBUS0 at the CPU = drain of Q1221 (N-FET, gate = hub PWRON2, active low) with pull-up R1225:
 *    VBUS0 goes HIGH when the PC has configured the hub and switched port 2 power on (PWRON2 low).
 *    So VBSTS = 1 means "host is there"; the D+ pull-up (DPRPU) is then switched on (as stock).
 *  - clock: 48 MHz on USB_X1 (UCKSEL = 0, reset value, preserved), internal PLL UPLLE = 1.
 *
 * Register sequence = stock FUN_20245bd4 (see usb0.h for the function map).
 * Control transfers are driven from the level of INTSTS0.CTSQ/VALID on every poll (no edge can be
 * lost in polled mode). SET_ADDRESS is executed by the controller itself. */
#include "svc.h"
#include "usb0.h"

#define EP0_MAX   64
#define BULK_MAX  64
#define PIPE_OUT  1         /* EP1 OUT bulk  (host -> monitor) */
#define PIPE_IN   2         /* EP2 IN  bulk  (monitor -> host) */
#define PIPE_INT  6         /* EP3 IN  interrupt (CDC notifications, never used) */

#define RXQ 2048u
#define TXQ 4096u
static uint8_t rxq[RXQ], txq[TXQ];
static uint32_t rx_w, rx_r, tx_w, tx_r;
static struct usb_stat st;
static uint8_t in_poll, tx_dead, need_zlp, rx_seen, cfg_value, vbus_seen;
static uint8_t last_ctsq, ep0_stall;
static uint32_t t_init;
static int setup_logs = 40;
void (*con_sink)(const void *p, int n);

/* ---- descriptors ---- */
static const uint8_t dev_desc[18] = {
    18, 1, 0x00, 0x02, 0x02, 0x00, 0x00, EP0_MAX,
    0x09, 0x12, 0x05, 0x07,     /* 1209:0705 (pid.codes VID, private/unpublished PID) */
    0x00, 0x01, 1, 2, 3, 1
};
static const uint8_t cfg_desc[67] = {
    9, 2, 67, 0, 2, 1, 0, 0xC0, 50,
    9, 4, 0, 0, 1, 0x02, 0x02, 0x00, 0,                 /* CDC communication interface, ACM, no protocol */
    5, 0x24, 0x00, 0x10, 0x01,                          /* header 1.10 */
    5, 0x24, 0x01, 0x00, 1,                             /* call management: none, data if 1 */
    4, 0x24, 0x02, 0x02,                                /* ACM: line coding + control line state */
    5, 0x24, 0x06, 0, 1,                                /* union 0 -> 1 */
    7, 5, 0x83, 0x03, 16, 0, 16,                        /* EP3 IN interrupt */
    9, 4, 1, 0, 2, 0x0A, 0x00, 0x00, 0,                 /* CDC data interface */
    7, 5, 0x01, 0x02, BULK_MAX, 0, 0,                   /* EP1 OUT bulk */
    7, 5, 0x82, 0x02, BULK_MAX, 0, 0,                   /* EP2 IN bulk */
};
static const char *const strs[] = { "open705", "IC-705 bootloader console", "O705BL" };
static uint8_t line_coding[7] = { 0x00, 0xC2, 0x01, 0x00, 0, 0, 8 };   /* 115200 8N1 (ignored) */

/* ---- EP0 state ---- */
static struct { uint8_t bm, req; uint16_t val, idx, len; } su;
static uint8_t ep0_buf[EP0_MAX];
static const uint8_t *ep0_in;
static uint16_t ep0_in_left, ep0_out_got;
static uint8_t ep0_in_zlp, ep0_in_active, ep0_out_active;

/* PID -> NAK like stock (write 0, then wait for PBUSY to clear if the pipe was in BUF) */
static void pid_nak(unsigned ctr)
{
    uint16_t v = U16(ctr);
    U16(ctr) = 0;
    if ((v & 3u) == PID_BUF)
        for (int i = 0; i < 2000 && (U16(ctr) & 0x20u); i++) { }
}

static int fifo_sel(unsigned selreg, uint16_t v)
{
    U16(selreg) = v;
    for (int i = 0; i < 100; i++)                                     /* stock: up to 100 read-backs */
        if ((U16(selreg) & 0x2Fu) == (v & 0x2Fu)) return 0;
    return -1;
}

/* FIFO write exactly like stock FUN_20246964 / FUN_2024639c: 32-bit words, then the tail through
 * the upper byte lanes (1: byte @+3; 2: word @+2; 3: word @+2 then byte @+1). */
static void fifo_write(unsigned fifo, const uint8_t *p, unsigned n)
{
    uint32_t w;
    for (; n >= 4; n -= 4, p += 4) { memcpy(&w, p, 4); U32(fifo) = w; }
    if (n == 1) U8(fifo + 3) = p[0];
    else if (n >= 2) {
        *(volatile uint16_t *)(USB0_BASE + fifo + 2) = (uint16_t)(p[0] | p[1] << 8);
        if (n == 3) U8(fifo + 1) = p[2];
    }
}
/* FIFO read like stock FUN_20246718: 32-bit reads, the tail taken from one more 32-bit read */
static void fifo_read(unsigned fifo, uint8_t *p, unsigned n)
{
    uint32_t w;
    for (; n >= 4; n -= 4, p += 4) { w = U32(fifo); memcpy(p, &w, 4); }
    if (n) { w = U32(fifo); for (unsigned i = 0; i < n; i++) p[i] = (uint8_t)(w >> (8 * i)); }
}

static void pipes_off(void)
{
    fifo_sel(D0FIFOSEL, FIFO_MBW32);
    fifo_sel(D1FIFOSEL, FIFO_MBW32);
    for (int p = 1; p <= 9; p++) pid_nak(PIPECTR(p));
    st.configured = 0; st.dtr = 0; rx_seen = 0; need_zlp = 0; tx_dead = 0;
}

static void pipe_cfg(int pipe, uint16_t cfg, uint16_t buf, uint16_t maxp)
{
    pid_nak(PIPECTR(pipe));
    U16(PIPESEL) = (uint16_t)pipe;
    U16(PIPECFG) = cfg;
    U16(PIPEBUF) = buf;
    U16(PIPEMAXP) = maxp;
    U16(PIPEPERI) = 0;
    U16(PIPESEL) = 0;
    U16(PIPECTR(pipe)) = 0x0200;        /* ACLRM: clear the pipe buffer */
    U16(PIPECTR(pipe)) = 0;
    U16(PIPECTR(pipe)) = 0x0100;        /* SQCLR: DATA0 */
}

static void pipes_on(void)
{
    pipes_off();
    /* single-buffer, non-continuous 64-byte pipes (a console wants every packet at once; the stock
     * CI-V/audio pipes use DBLB|CNTMD with 512/1024-byte buffers - not suitable for RSP packets) */
    pipe_cfg(PIPE_OUT, 0x4000 | 1, 8, BULK_MAX);            /* bulk OUT, EP1, buffer 8 */
    pipe_cfg(PIPE_IN,  0x4010 | 2, 16, BULK_MAX);           /* bulk IN,  EP2, buffer 16 */
    pipe_cfg(PIPE_INT, 0x8010 | 3, 4, 16);                  /* int IN,   EP3, buffer 4 (stock value) */
    U16(BRDYSTS) = 0; U16(BEMPSTS) = 0; U16(NRDYSTS) = 0;
    U16(BRDYENB) = 1u << PIPE_OUT;
    U16(PIPECTR(PIPE_OUT)) = PID_BUF;
    U16(PIPECTR(PIPE_IN)) = PID_BUF;
    st.configured = 1;
}

/* ---- control transfers ---- */
static void ep0_reply(const uint8_t *p, unsigned n)
{
    if (n > su.len) n = su.len;
    ep0_in = p; ep0_in_left = (uint16_t)n;
    ep0_in_zlp = (n < su.len) && (n % EP0_MAX) == 0;
    ep0_in_active = 1;
}

static void setup_decode(void)
{
    uint8_t type = su.bm & 0x60, rcpt = su.bm & 0x1F;
    ep0_stall = 0; ep0_in_active = 0; ep0_out_active = 0; ep0_out_got = 0;
    if (type == 0x00) {                                               /* standard */
        switch (su.req) {
        case 6: {                                                     /* GET_DESCRIPTOR */
            uint8_t dt = (uint8_t)(su.val >> 8), di = (uint8_t)su.val;
            if (dt == 1) { ep0_reply(dev_desc, sizeof dev_desc); return; }
            if (dt == 2) { ep0_reply(cfg_desc, sizeof cfg_desc); return; }
            if (dt == 3) {
                unsigned n = 0;
                if (di == 0) { ep0_buf[2] = 0x09; ep0_buf[3] = 0x04; n = 4; }
                else if (di <= 3) {
                    const char *s = strs[di - 1];
                    for (n = 2; *s && n < EP0_MAX - 1; s++) { ep0_buf[n++] = (uint8_t)*s; ep0_buf[n++] = 0; }
                } else break;
                ep0_buf[0] = (uint8_t)n; ep0_buf[1] = 3;
                ep0_reply(ep0_buf, n); return;
            }
            break;                                                    /* qualifier etc: stall (FS only) */
        }
        case 0: ep0_buf[0] = (rcpt == 0) ? 1 : 0; ep0_buf[1] = 0; ep0_reply(ep0_buf, 2); return;   /* GET_STATUS */
        case 8: ep0_buf[0] = cfg_value; ep0_reply(ep0_buf, 1); return;
        case 10: ep0_buf[0] = 0; ep0_reply(ep0_buf, 1); return;
        case 9:                                                       /* SET_CONFIGURATION */
            if (su.val > 1) break;
            cfg_value = (uint8_t)su.val;
            if (cfg_value) pipes_on(); else pipes_off();
            log_printf("usb: SET_CONFIGURATION %u -> %s", su.val, cfg_value ? "configured, CDC pipes up" : "unconfigured");
            return;
        case 5: return;                                               /* SET_ADDRESS (normally done by HW) */
        case 11: return;                                              /* SET_INTERFACE */
        case 1: case 3: return;                                       /* CLEAR/SET_FEATURE: accept */
        }
    } else if (type == 0x20) {                                        /* CDC class */
        switch (su.req) {
        case 0x20: if (su.len == 7) { ep0_out_active = 1; return; } break;      /* SET_LINE_CODING */
        case 0x21: ep0_reply(line_coding, 7); return;
        case 0x22:
            if (st.dtr != (su.val & 1)) log_printf("usb: DTR=%u (host %s the port)", su.val & 1, (su.val & 1) ? "opened" : "closed");
            st.dtr = su.val & 1;
            if (st.dtr) { tx_dead = 0; }
            return;
        case 0x23: return;                                            /* SEND_BREAK */
        }
    }
    ep0_stall = 1; st.n_stall++;
}

static void ep0_in_pump(void)
{
    unsigned n;
    if (!ep0_in_active) return;
    if (fifo_sel(CFIFOSEL, FIFO_MBW32 | FIFO_ISEL)) return;
    if (!(U16(CFIFOCTR) & FIFO_FRDY)) return;
    if (!ep0_in_left && !ep0_in_zlp) { ep0_in_active = 0; return; }
    n = ep0_in_left > EP0_MAX ? EP0_MAX : ep0_in_left;
    fifo_write(CFIFO, ep0_in, n);
    if (n < EP0_MAX) U16(CFIFOCTR) = FIFO_BVAL;                       /* short / zero-length packet */
    ep0_in += n; ep0_in_left = (uint16_t)(ep0_in_left - n);
    if (n < EP0_MAX) { ep0_in_zlp = 0; ep0_in_active = 0; }
}

static void ep0_out_pump(void)
{
    unsigned n;
    uint16_t c;
    if (!ep0_out_active) return;
    if (fifo_sel(CFIFOSEL, FIFO_MBW32)) return;
    c = U16(CFIFOCTR);
    if (!(c & FIFO_FRDY)) return;
    n = c & 0x0FFFu;
    if (n > sizeof ep0_buf - ep0_out_got) n = sizeof ep0_buf - ep0_out_got;
    if (n) fifo_read(CFIFO, ep0_buf + ep0_out_got, n); else U16(CFIFOCTR) = FIFO_BCLR;
    ep0_out_got = (uint16_t)(ep0_out_got + n);
    if (ep0_out_got >= su.len || n < EP0_MAX) {
        ep0_out_active = 0;
        if (su.req == 0x20 && ep0_out_got >= 7) memcpy(line_coding, ep0_buf, 7);
    }
}

static void ctrl_poll(uint16_t is0)
{
    uint8_t ctsq = is0 & 7u;
    if (is0 & 0x0008u) {                                              /* VALID: a SETUP packet arrived */
        uint16_t rq;
        U16(INTSTS0) = 0xF800u;                                       /* clear VALID only */
        rq = U16(USBREQ);
        su.bm = (uint8_t)rq; su.req = (uint8_t)(rq >> 8);
        su.val = U16(USBVAL); su.idx = U16(USBINDX); su.len = U16(USBLENG);
        st.n_setup++;
        setup_decode();
        if (setup_logs > 0) {
            setup_logs--;
            log_printf("usb: SETUP %02x %02x val %04x idx %04x len %u%s", su.bm, su.req, su.val, su.idx, su.len, ep0_stall ? " -> STALL" : "");
        }
        last_ctsq = 0;
    }
    if (ctsq != last_ctsq) {
        last_ctsq = ctsq;
        if (ep0_stall && ctsq >= 1 && ctsq <= 5) { U16(DCPCTR) = PID_STALL; return; }
        switch (ctsq) {
        case 1:                                                       /* control read, data stage */
            fifo_sel(CFIFOSEL, FIFO_MBW32 | FIFO_ISEL);
            U16(CFIFOCTR) = FIFO_BCLR;
            ep0_in_pump();
            U16(DCPCTR) = 0x0080u | PID_BUF;                          /* SQSET (DATA1) + BUF, stock 0x81 */
            break;
        case 3:                                                       /* control write, data stage */
            fifo_sel(CFIFOSEL, FIFO_MBW32);
            U16(CFIFOCTR) = FIFO_BCLR;
            U16(DCPCTR) = 0x0080u | PID_BUF;
            break;
        case 4:                                                       /* write status: the host may get here */
            ep0_out_pump();                                           /* before the data was read: read it now */
            /* fall through */
        case 2: case 5:                                               /* status stage: let it complete */
            U16(DCPCTR) = PID_BUF;
            U16(DCPCTR) = 0x0004u | PID_BUF;                          /* CCPL */
            break;
        case 6:                                                       /* sequence error */
            U16(DCPCTR) = PID_STALL;
            break;
        }
    }
    if (ctsq == 1) ep0_in_pump();
    if (ctsq == 3) ep0_out_pump();
}

/* ---- bulk pipes ---- */
static void rx_pump(void)
{
    uint16_t c;
    unsigned n;
    uint8_t tmp[BULK_MAX];
    if (!st.configured || RXQ - (rx_w - rx_r) < BULK_MAX) return;
    if (fifo_sel(D0FIFOSEL, FIFO_MBW32 | PIPE_OUT)) return;
    c = U16(D0FIFOCTR);
    if (!(c & FIFO_FRDY)) return;
    n = c & 0x0FFFu;
    if (n == 0 || n > BULK_MAX) { U16(D0FIFOCTR) = FIFO_BCLR; return; }
    fifo_read(D0FIFO, tmp, n);
    for (unsigned i = 0; i < n; i++) rxq[rx_w++ % RXQ] = tmp[i];
    st.rx_bytes += n; rx_seen = 1; tx_dead = 0;
}

static void tx_pump(void)
{
    unsigned n, have = tx_w - tx_r;
    uint8_t tmp[BULK_MAX];
    if (!st.configured || (!have && !need_zlp)) return;
    if (fifo_sel(D1FIFOSEL, FIFO_MBW32 | PIPE_IN)) return;
    if (!(U16(D1FIFOCTR) & FIFO_FRDY)) return;
    n = have > BULK_MAX ? BULK_MAX : have;
    for (unsigned i = 0; i < n; i++) tmp[i] = txq[tx_r++ % TXQ];
    fifo_write(D1FIFO, tmp, n);
    if (n < BULK_MAX) U16(D1FIFOCTR) = FIFO_BVAL;
    need_zlp = (n == BULK_MAX) && (tx_w == tx_r);
    st.tx_bytes += n;
}

/* ---- public: poll ---- */
static void vbus_update(uint16_t is0)
{
    static uint8_t cand;
    static uint32_t cand_t;
    uint8_t vb = (is0 & 0x0080u) != 0;
    if (vb != cand) { cand = vb; cand_t = ms_now(); }                 /* VBSTS must be stable for 10 ms */
    if (cand != st.vbus && ms_now() - cand_t < 10u) vb = st.vbus;
    if (vb != st.vbus) {
        st.vbus = vb;
        log_printf("usb: VBUS0 %s (INTSTS0 %04x)", vb ? "present: host has powered hub port 2" : "gone", is0);
        if (!vb && !st.forced) { U16(SYSCFG0) = U16(SYSCFG0) & (uint16_t)~0x0010u; st.pullup = 0; pipes_off(); cfg_value = 0; }
    }
    if (vb && !st.pullup) {
        U16(SYSCFG0) = U16(SYSCFG0) | 0x0010u;                        /* DPRPU, stock FUN_20245bd4 tail */
        st.pullup = 1;
        log_printf("usb: D+ pull-up on (SYSCFG0 %04x)", U16(SYSCFG0));
    }
    /* VBUS0 never seen within 4 s of init: tell the log what the controller sees, then pull D+ up anyway - if only
     * the VBUS0 sense path is the problem (Q1221/R1225), the link still comes up. */
    if (vb) { vbus_seen = 1; st.forced = 0; }                         /* the sense path works after all */
    if (!vb && !vbus_seen && !st.pullup && ms_now() - t_init > 4000u) {
        log_printf("usb: no VBUS0 after 4 s (INTSTS0 %04x SYSSTS0 %04x SYSCFG0 %04x) - forcing D+ pull-up",
                   is0, U16(SYSSTS0), U16(SYSCFG0));
        U16(SYSCFG0) = U16(SYSCFG0) | 0x0010u;
        st.pullup = 1; st.forced = 1;
    }
}

void con_poll(void)
{
    uint16_t is0;
    if (!st.up || in_poll) return;
    in_poll = 1;
    is0 = U16(INTSTS0);
    if (is0 & 0x8000u) U16(INTSTS0) = 0x7808u;                        /* VBINT (stock mask values) */
    vbus_update(is0);
    if (is0 & 0x4000u) U16(INTSTS0) = 0xB808u;                        /* RESM */
    if (is0 & 0x1000u) {                                              /* DVST: device state changed */
        uint8_t dvsq = (is0 >> 4) & 7u;
        U16(INTSTS0) = 0xE808u;
        if (dvsq == 1) {                                              /* default state = bus reset */
            st.n_reset++;
            st.speed = U16(DVSTCTR0) & 7u;
            pipes_off(); cfg_value = 0; last_ctsq = 0; ep0_in_active = ep0_out_active = 0;
            U16(DCPCTR) = 0x0100u;                                    /* stock: SQCLR, DCPCFG 0, DCPMAXP, 0 */
            U16(DCPCFG) = 0;
            U16(DCPMAXP) = EP0_MAX;
            U16(DCPCTR) = 0;
            if (st.n_reset <= 8) log_printf("usb: bus reset #%u, RHST %u (%s)", st.n_reset, st.speed,
                                            st.speed == 2 ? "full speed" : st.speed == 3 ? "high speed" : "?");
        }
        if (dvsq != st.addr_state && setup_logs > 0) log_printf("usb: device state DVSQ %u", dvsq);
        st.addr_state = dvsq;
    }
    if (is0 & 0x0800u) U16(INTSTS0) = 0xF008u;                        /* CTRT */
    ctrl_poll(is0);
    rx_pump();
    tx_pump();
    in_poll = 0;
}

/* 0.7 (2026-12-19): the USB side from a known state, however the bootloader was entered. Until 0.6 con_init() relied on the
 * reset having cleared the controller and on the hub having been unpowered long enough; after the firmware's `bootmenu` (a
 * watchdog reset with the device attached) the PC twice never saw the bootloader's console until the cable was replugged.
 * Now, before the normal init:
 *   - module clock on, every USB event off, EP0 and every pipe NAK, status cleared, D+ pull-up off, controller off (USBE,
 *     UPLLE, SUSPM) - whatever an earlier stage (firmware-main, a debugger, our own reset) left in the registers;
 *   - if the device was still attached at entry (DPRPU set, or USB3R3V driven on): D+ off with the hub still powered for
 *     BL_USB_DETACH_MS, so the hub reports the disconnect and the PC drops the old device first;
 *   - then UPWS driven low (USB3R3V off) until BL_USB_RAIL_OFF_MS after the start of the bootloader (the rail has been off
 *     since the reset, which makes P7_13 an input with pull-down R1199) - and in any case BL_USB_RAIL_MIN_MS: the hub and the
 *     codec start from a power-on reset, the PC sees a new hub and then a new device, never a stale one. */
#define BL_USB_DETACH_MS   400u
#define BL_USB_RAIL_OFF_MS 300u
#define BL_USB_RAIL_MIN_MS  10u
static void usb_known_state(void)
{
    uint16_t s0, sm, ie;
    uint32_t t0, off;
    int rail_on = !(REG16(GPIO_PMC(UPWS_PORT)) & UPWS_BIT) && !(REG16(GPIO_PM(UPWS_PORT)) & UPWS_BIT) && (REG16(GPIO_P(UPWS_PORT)) & UPWS_BIT);
    uint8_t stb = REG8(CPG_STBCR7);
    REG8(CPG_STBCR7) = (uint8_t)(stb & 0xFDu);                        /* registers are only reachable with the clock on */
    (void)REG8(CPG_STBCR7);
    s0 = U16(SYSCFG0); sm = U16(SUSPMODE); ie = U16(INTENB0);
    U16(INTENB0) = 0; U16(INTENB1) = 0;
    U16(BRDYENB) = 0; U16(NRDYENB) = 0; U16(BEMPENB) = 0;
    if (s0 & 0x0001u) {                                               /* controller was running: EP0 and the pipes NAK */
        U16(DCPCTR) = PID_NAK;
        for (int p = 1; p <= 9; p++) U16(PIPECTR(p)) = PID_NAK;
    }
    U16(SYSCFG0) = (uint16_t)(s0 & ~0x0010u);                         /* DPRPU off */
    t0 = ms_now();
    if (rail_on && (s0 & 0x0010u)) {                                  /* attached at entry: the hub (powered) reports the disconnect */
        while (ms_now() - t0 < BL_USB_DETACH_MS) { }
    }
    U16(SYSCFG0) = (uint16_t)(s0 & 0x0004u);                          /* USBE, UPLLE off (UCKSEL kept) */
    U16(SUSPMODE) = 0;
    U16(DVSTCTR0) = 0;
    U16(INTSTS0) = 0; U16(INTSTS1) = 0;
    U16(BRDYSTS) = 0; U16(NRDYSTS) = 0; U16(BEMPSTS) = 0;
    if (REG16(GPIO_PMC(UPWS_PORT)) & UPWS_BIT) REG16(GPIO_PMC(UPWS_PORT)) = REG16(GPIO_PMC(UPWS_PORT)) & (uint16_t)~UPWS_BIT;
    REG32(GPIO_PSR(UPWS_PORT)) = (uint32_t)UPWS_BIT << 16;            /* UPWS driven low: USB3R3V off */
    REG16(GPIO_PM(UPWS_PORT)) = REG16(GPIO_PM(UPWS_PORT)) & (uint16_t)~UPWS_BIT;
    off = ms_now();
    {
        uint32_t need = BL_USB_RAIL_MIN_MS;
        if (rail_on) need = BL_USB_RAIL_OFF_MS;                       /* on at entry: the full time from now */
        else if (off < BL_USB_RAIL_OFF_MS && BL_USB_RAIL_OFF_MS - off > need) need = BL_USB_RAIL_OFF_MS - off;
        while (ms_now() - off < need) { }
    }
    log_printf("usb: entry state SYSCFG0 %04x SUSPMODE %04x INTENB0 %04x STBCR7 %02x, USB3R3V %s -> D+ pull-up off %u ms, USB3R3V off %u ms (since the start: %u ms)",
               s0, sm, ie, stb, rail_on ? "ON" : "off", ms_now() - t0, ms_now() - off, ms_now());
}

int con_init(void)
{
    uint16_t v;
    memset(&st, 0, sizeof st);
    usb_known_state();                                                /* 0.7 */
    /* 1. USB3R3V rail for the hub: UPWS = P7_13 high, only bit 13 is touched (bit 15 = PWRS!) */
    if (REG16(GPIO_PMC(UPWS_PORT)) & UPWS_BIT) REG16(GPIO_PMC(UPWS_PORT)) = REG16(GPIO_PMC(UPWS_PORT)) & (uint16_t)~UPWS_BIT;
    REG32(GPIO_PSR(UPWS_PORT)) = ((uint32_t)UPWS_BIT << 16) | UPWS_BIT;
    REG16(GPIO_PM(UPWS_PORT)) = REG16(GPIO_PM(UPWS_PORT)) & (uint16_t)~UPWS_BIT;
    log_printf("usb: UPWS(P7_13)=1 -> USB3R3V on; P7 %04x PM7 %04x PMC7 %04x", REG16(GPIO_P(UPWS_PORT)), REG16(GPIO_PM(UPWS_PORT)), REG16(GPIO_PMC(UPWS_PORT)));
    /* 2. module clock: STBCR7 bit 1 (MSTP71) = 0 */
    v = REG8(CPG_STBCR7);
    REG8(CPG_STBCR7) = (uint8_t)(v & 0xFDu);
    (void)REG8(CPG_STBCR7);                                           /* dummy read */
    log_printf("usb: STBCR7 %02x -> %02x (USB0 clock on)", v, REG8(CPG_STBCR7));
    v = U16(SYSCFG0);
    log_printf("usb: SYSCFG0 %04x SUSPMODE %04x INTSTS0 %04x before init", v, U16(SUSPMODE), U16(INTSTS0));
    if (v & 0x0040u) { log_printf("usb: DCFM set (host mode?) - clearing"); U16(SYSCFG0) = v & (uint16_t)~0x0040u; }
    /* 3. stock FUN_20245bd4 */
    U16(BUSWAIT) = 3;
    U16(D0FBCFG) = 0;
    U16(D1FBCFG) = 0;
    v = U16(SYSCFG0);
    if (v & 1u) U16(SYSCFG0) = v & 0xFFFEu;                            /* USBE off */
    if (U16(SUSPMODE) & 0x4000u) {                                    /* controller was running: quiesce */
        U16(DVSTCTR0) = 0; U16(INTENB0) = 0; U16(INTENB1) = 0;
        U16(INTSTS0) = (uint16_t)(~U16(INTSTS0) & 0xF808u);
        U16(INTSTS1) = (uint16_t)(~U16(INTSTS1) & 0xD870u);
        U16(BRDYENB) = 0; U16(NRDYENB) = 0; U16(BEMPENB) = 0;
        U16(BRDYSTS) = (uint16_t)~U16(BRDYSTS); U16(NRDYSTS) = (uint16_t)~U16(NRDYSTS); U16(BEMPSTS) = (uint16_t)~U16(BEMPSTS);
    }
    U16(SUSPMODE) = 0;
    v = U16(SYSCFG0) & 4u;                                            /* keep UCKSEL (0 = 48 MHz USB_X1) */
    U16(SYSCFG0) = v | 2u;                                            /* UPLLE */
    delay_ms(2);                                                      /* stock: 1 tick; PLL lock */
    U16(SYSCFG0) = v | 2u;
    U16(SUSPMODE) = 0x4000u;                                          /* SUSPM: leave suspend */
    U16(SYSCFG0) = U16(SYSCFG0) | 1u;                                 /* USBE */
    U16(DVSTCTR0) = 0;
    U16(INTENB0) = 0; U16(INTENB1) = 0;
    U16(BRDYENB) = 0; U16(NRDYENB) = 0; U16(BEMPENB) = 0;
    U16(SOFCFG) = 0;
    U16(DCPCFG) = 0; U16(DCPMAXP) = EP0_MAX;
    /* Status is polled, but the event enables the driver depends on are set as in stock (INTENB0
     * shadow 0xDF00 there; here VBSE | DVSE | CTRE | BRDYE, BRDY for the console OUT pipe), so the
     * controller is in the same state the stock firmware proves to work. The CPU never sees the
     * request: GIC source 73 stays disabled, except while uploaded code runs (usb0_brk_arm). */
    U16(BRDYENB) = 1u << PIPE_OUT;
    U16(INTENB0) = 0x9900u;
    rx_w = rx_r = tx_w = tx_r = 0;
    last_ctsq = 0; cfg_value = 0; vbus_seen = 0;
    v = U16(SYSCFG0);
    log_printf("usb: controller on: SYSCFG0 %04x SUSPMODE %04x INTSTS0 %04x SYSSTS0 %04x", v, U16(SUSPMODE), U16(INTSTS0), U16(SYSSTS0));
    if ((v & 3u) != 3u) { log_printf("usb: SYSCFG0 did not take USBE|UPLLE - controller not clocked?"); return -2; }
    t_init = ms_now();
    st.up = 1;
    con_poll();
    return 0;
}

/* Detach and switch the USB side off (before the hand-over to firmware-main): D+ pull-up off, events off,
 * controller disabled, module clock stopped, USB3R3V (UPWS) off - the reverse of con_init(). */
void con_shutdown(void)
{
    if (st.up) {
        con_flush(200);
        U16(SYSCFG0) = U16(SYSCFG0) & (uint16_t)~0x0010u;              /* DPRPU off: the host sees a disconnect */
        delay_ms(5);
        U16(INTENB0) = 0; U16(BRDYENB) = 0;
        pipes_off();
        U16(SYSCFG0) = U16(SYSCFG0) & (uint16_t)~0x0001u;              /* USBE off */
        U16(SUSPMODE) = 0;
        U16(SYSCFG0) = U16(SYSCFG0) & (uint16_t)~0x0002u;              /* UPLLE off */
    }
    memset(&st, 0, sizeof st);
    REG8(CPG_STBCR7) = (uint8_t)(REG8(CPG_STBCR7) | 0x02u);            /* module clock off */
    (void)REG8(CPG_STBCR7);
    REG32(GPIO_PSR(UPWS_PORT)) = (uint32_t)UPWS_BIT << 16;             /* UPWS low: USB3R3V off */
}

void con_fault_reset(void) { in_poll = 0; }     /* a fault unwound out of con_poll(): unlock it */

int con_connected(void) { return st.up && st.configured && (st.dtr || rx_seen) && !tx_dead; }

int con_read(void *buf, int max)
{
    int n = 0;
    uint8_t *b = buf;
    if (rx_w == rx_r) con_poll();
    while (n < max && rx_r != rx_w) b[n++] = rxq[rx_r++ % RXQ];
    return n;
}

int con_write(const void *buf, int n)
{
    const uint8_t *b = buf;
    uint32_t t0;
    if (con_sink) { con_sink(buf, n); return n; }
    if (!con_connected()) { st.tx_drop += (uint32_t)n; return n; }
    t0 = ms_now();
    for (int i = 0; i < n; ) {
        if (tx_w - tx_r < TXQ) { txq[tx_w++ % TXQ] = b[i++]; continue; }
        if (in_poll) tx_pump(); else con_poll();
        if (tx_w - tx_r < TXQ) { t0 = ms_now(); continue; }
        if (!st.configured || ms_now() - t0 > 500u) {                 /* host is not reading: never hang */
            tx_dead = 1; tx_r = tx_w; st.tx_drop += (uint32_t)(n - i);
            return n;
        }
    }
    if (in_poll) tx_pump(); else con_poll();
    return n;
}

void con_flush(uint32_t timeout_ms)
{
    uint32_t t0 = ms_now();
    while ((tx_w != tx_r || need_zlp) && st.configured && ms_now() - t0 < timeout_ms) con_poll();
}

/* ---- break-in while uploaded code runs (the only use of an interrupt in the bootloader) ----
 * While the debuggee runs nobody polls USB. So for that time only, the controller's interrupt
 * (USBI0, GIC id 73) is let through for: data on the console OUT pipe (gdb's Ctrl-C, any key), SETUP
 * packets, bus reset / state change, VBUS change. The IRQ vector ends in mon_fault(EXC_IRQ), which
 * calls usb0_brk_ack() and stops the debuggee. The monitor itself always runs with IRQ masked.
 * GIC values = stock: priority 0x10 + ICDISER2 bit 9 (FUN_20245bd4), ICCICR.0, ICCBPR 3, ICCPMR FF,
 * ICDDCR.0 (FUN_201248d8 / FUN_201246d4), EOI at ICCEOIR (stock IRQ entry 0x20005264). */
#define GICD 0xE8201000u
#define GICC 0xE8202000u
static uint8_t brk_armed, gic_ready;

int usb0_brk_arm(void)
{
    if (!st.up || !st.configured) return 0;
    con_poll();
    U16(BRDYSTS) = (uint16_t)~(1u << PIPE_OUT);
    if (fifo_sel(D0FIFOSEL, FIFO_MBW32 | PIPE_OUT) == 0 && (U16(D0FIFOCTR) & FIFO_FRDY)) return 1;   /* host already talking */
    if (!gic_ready) {
        gic_ready = 1;
        REG32(GICD) = REG32(GICD) & ~1u;
        for (unsigned i = 0; i < 19; i++) REG32(GICD + 0x180 + 4 * i) = 0xFFFFFFFFu;                 /* all sources off */
        REG32(GICD + 0x448) = (REG32(GICD + 0x448) & 0xFFFF00FFu) | 0x1000u;                         /* id 73 priority 0x10 */
        REG8(GICD + 0x800 + 73) = 1;                                                                 /* target CPU0 */
        REG32(GICD + 0xC10) = (REG32(GICD + 0xC10) & ~(3u << 18)) | (1u << 18);                      /* id 73 level */
        REG32(GICD) = REG32(GICD) | 1u;
        REG32(GICC + 8) = 3;
        REG32(GICC + 4) = 0xFF;
        REG32(GICC) = REG32(GICC) | 1u;
    }
    REG32(GICD + 0x108) = 0x200u;                                     /* ICDISER2: enable id 73 */
    brk_armed = 1;
    return 0;
}

void usb0_brk_disarm(void)
{
    if (!st.up || !gic_ready) return;
    REG32(GICD + 0x188) = 0x200u;                                     /* ICDICER2: source off again */
    brk_armed = 0;
}

void usb0_brk_ack(void)                                               /* from the IRQ exception */
{
    uint32_t iar = REG32(GICC + 0x0C);
    usb0_brk_disarm();
    REG32(GICC + 0x10) = iar;
}

void usb0_stat(struct usb_stat *s)
{
    *s = st;
    if (st.up) { s->syscfg = U16(SYSCFG0); s->intsts0 = U16(INTSTS0); s->dvstctr = U16(DVSTCTR0); }
}
