/* open705 product firmware - USB0 composite device: TWO CDC ACM functions with interface association descriptors (milestone M4
 * WP-A, docs/M4_PLAN.md "USB decision"). A fork of main/diag/lib/usb0.c (that file and main/bootloader/core/usb/usb0.c stay as they are: the service
 * image and the bootloader keep their single CDC function). Same hardware facts, same register sequence, same polled control
 * state machine and FIFO access widths as usb0.c (see its header); what differs:
 *
 *   device      class EF/02/01 (miscellaneous, IAD), bcdDevice 0x0200 (1209:0705 is shared with the bootloader: 0x0100 there)
 *   function 0  interfaces 0/1 = the service console (console.c through con_*, usbcon.c): EP3 IN interrupt (pipe 6),
 *               EP1 OUT bulk (pipe 1), EP2 IN bulk (pipe 2) - exactly the endpoints of the single-function device
 *   function 1  interfaces 2/3 = the data port (CI-V / framed API, extport.c): EP6 IN interrupt (pipe 7), EP4 OUT bulk (pipe 3),
 *               EP5 IN bulk (pipe 4)
 *   EP0         the 141-byte configuration descriptor in three packets; CDC class requests routed by wIndex (interface 0/1 ->
 *               function 0, 2/3 -> function 1): line coding and DTR / RTS per function
 *
 * Function 0 keeps usb0.c's semantics (con_connected = configured and (DTR or data seen) and not dead; con_write waits up to
 * 500 ms for room). Function 1 never blocks: usbcdc_write queues what fits; its session = configured and DTR high. Pipe buffers:
 * 64-byte single buffers, buffer numbers 8 / 16 (function 0, as usb0.c) and 24 / 32 (function 1); interrupt pipes 6 / 7 own
 * their fixed buffers 4 / 5. */
#include "../../diag/lib/svc.h"
#include "usb0.h"
#include "ext.h"

#define EP0_MAX   64
#define BULK_MAX  64
#define NFN       2

struct fn {
    uint8_t *rxq, *txq;
    uint32_t rxn, txn;                                  /* queue sizes (powers of two) */
    uint32_t rx_w, rx_r, tx_w, tx_r;
    uint8_t pipe_out, pipe_in, pipe_int, buf_out, buf_in;
    uint8_t ep_out, ep_in, ep_int;
    uint8_t dtr, rts, rx_seen, tx_dead, need_zlp;
    uint8_t line_coding[7];
    uint32_t rx_bytes, tx_bytes, tx_drop;
};
static uint8_t rxq0[2048], txq0[4096], rxq1[4096], txq1[4096];
static struct fn F[NFN] = {
    { rxq0, txq0, sizeof rxq0, sizeof txq0, 0, 0, 0, 0, 1, 2, 6, 8, 16, 1, 2, 3, 0, 0, 0, 0, 0, { 0x00, 0xC2, 0x01, 0x00, 0, 0, 8 }, 0, 0, 0 },
    { rxq1, txq1, sizeof rxq1, sizeof txq1, 0, 0, 0, 0, 3, 4, 7, 24, 32, 4, 5, 6, 0, 0, 0, 0, 0, { 0x00, 0xC2, 0x01, 0x00, 0, 0, 8 }, 0, 0, 0 },
};
#define TXQ (sizeof txq0)                               /* (usbcon.c con_space: function 0's queue) */
static struct usb_stat st;
static uint8_t in_poll, cfg_value, vbus_seen;
static uint8_t last_ctsq, ep0_stall, su_fn;
static uint32_t t_init;
static int setup_logs = 60;
void (*con_sink)(const void *p, int n);

/* ---- descriptors ---- */
static const uint8_t dev_desc[18] = {
    18, 1, 0x00, 0x02, 0xEF, 0x02, 0x01, EP0_MAX,
    0x09, 0x12, 0x05, 0x07,     /* 1209:0705 (pid.codes VID, private/unpublished PID) */
    0x00, 0x02, 1, 2, 3, 1      /* bcdDevice 2.00: the product firmware's composite device */
};
#define CDC_FN(ifc, ep_int, ep_out, ep_in, istr)                                                     \
    8, 0x0B, ifc, 2, 0x02, 0x02, 0x00, istr,               /* IAD: interfaces ifc, ifc+1, CDC ACM */ \
    9, 4, ifc, 0, 1, 0x02, 0x02, 0x00, istr,               /* CDC communication interface, ACM */   \
    5, 0x24, 0x00, 0x10, 0x01,                             /* header 1.10 */                        \
    5, 0x24, 0x01, 0x00, (ifc) + 1,                        /* call management: none, data if+1 */   \
    4, 0x24, 0x02, 0x02,                                   /* ACM: line coding + control line state */ \
    5, 0x24, 0x06, ifc, (ifc) + 1,                         /* union */                              \
    7, 5, 0x80 | (ep_int), 0x03, 16, 0, 16,                /* interrupt IN */                       \
    9, 4, (ifc) + 1, 0, 2, 0x0A, 0x00, 0x00, 0,            /* CDC data interface */                 \
    7, 5, (ep_out), 0x02, BULK_MAX, 0, 0,                  /* bulk OUT */                           \
    7, 5, 0x80 | (ep_in), 0x02, BULK_MAX, 0, 0             /* bulk IN */
#define CFG_LEN (9 + 2 * 66)
static const uint8_t cfg_desc[CFG_LEN] = {
    9, 2, CFG_LEN, 0, 4, 1, 0, 0xC0, 50,
    CDC_FN(0, 3, 1, 2, 4),
    CDC_FN(2, 6, 4, 5, 5),
};
_Static_assert(CFG_LEN == 141, "composite configuration descriptor");
static const char *const strs[] = { "open705", "IC-705 service monitor (SVC)", "SVC705", "open705 console", "open705 CI-V / API" };

/* ---- EP0 state ---- */
static struct { uint8_t bm, req; uint16_t val, idx, len; } su;
static uint8_t ep0_buf[EP0_MAX];
static const uint8_t *ep0_in;
static uint16_t ep0_in_left, ep0_out_got;
static uint8_t ep0_in_zlp, ep0_in_active, ep0_out_active;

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
    for (int i = 0; i < 100; i++)
        if ((U16(selreg) & 0x2Fu) == (v & 0x2Fu)) return 0;
    return -1;
}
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
    st.configured = 0; st.dtr = 0;
    for (int f = 0; f < NFN; f++) { F[f].dtr = 0; F[f].rts = 0; F[f].rx_seen = 0; F[f].need_zlp = 0; F[f].tx_dead = 0; }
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
    U16(PIPECTR(pipe)) = 0x0200;
    U16(PIPECTR(pipe)) = 0;
    U16(PIPECTR(pipe)) = 0x0100;
}
static void pipes_on(void)
{
    uint16_t brdy = 0;
    pipes_off();
    for (int f = 0; f < NFN; f++) {
        struct fn *x = &F[f];
        pipe_cfg(x->pipe_out, (uint16_t)(0x4000 | x->ep_out), x->buf_out, BULK_MAX);     /* bulk OUT */
        pipe_cfg(x->pipe_in, (uint16_t)(0x4010 | x->ep_in), x->buf_in, BULK_MAX);        /* bulk IN */
        pipe_cfg(x->pipe_int, (uint16_t)(0x8010 | x->ep_int), (uint16_t)(x->pipe_int - 2), 16);   /* interrupt IN (fixed buffer) */
        brdy |= (uint16_t)(1u << x->pipe_out);
    }
    U16(BRDYSTS) = 0; U16(BEMPSTS) = 0; U16(NRDYSTS) = 0;
    U16(BRDYENB) = brdy;
    for (int f = 0; f < NFN; f++) { U16(PIPECTR(F[f].pipe_out)) = PID_BUF; U16(PIPECTR(F[f].pipe_in)) = PID_BUF; }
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
    if (type == 0x00) {
        switch (su.req) {
        case 6: {
            uint8_t dt = (uint8_t)(su.val >> 8), di = (uint8_t)su.val;
            if (dt == 1) { ep0_reply(dev_desc, sizeof dev_desc); return; }
            if (dt == 2) { ep0_reply(cfg_desc, sizeof cfg_desc); return; }
            if (dt == 3) {
                unsigned n = 0;
                if (di == 0) { ep0_buf[2] = 0x09; ep0_buf[3] = 0x04; n = 4; }
                else if (di <= sizeof strs / sizeof strs[0]) {
                    const char *s = strs[di - 1];
                    for (n = 2; *s && n < EP0_MAX - 1; s++) { ep0_buf[n++] = (uint8_t)*s; ep0_buf[n++] = 0; }
                } else break;
                ep0_buf[0] = (uint8_t)n; ep0_buf[1] = 3;
                ep0_reply(ep0_buf, n); return;
            }
            break;
        }
        case 0: ep0_buf[0] = (rcpt == 0) ? 1 : 0; ep0_buf[1] = 0; ep0_reply(ep0_buf, 2); return;
        case 8: ep0_buf[0] = cfg_value; ep0_reply(ep0_buf, 1); return;
        case 10: ep0_buf[0] = 0; ep0_reply(ep0_buf, 1); return;
        case 9:
            if (su.val > 1) break;
            cfg_value = (uint8_t)su.val;
            if (cfg_value) pipes_on(); else pipes_off();
            log_printf("usb: SET_CONFIGURATION %u -> %s", su.val, cfg_value ? "configured, 2 CDC functions up" : "unconfigured");
            return;
        case 5: return;
        case 11: return;
        case 1: case 3: return;
        }
    } else if (type == 0x20 && (su.idx & 0xFFu) < 2u * NFN) {                       /* CDC class: interface -> function */
        struct fn *x = &F[(su.idx & 0xFFu) / 2u];
        su_fn = (uint8_t)((su.idx & 0xFFu) / 2u);
        switch (su.req) {
        case 0x20: if (su.len == 7) { ep0_out_active = 1; return; } break;
        case 0x21: ep0_reply(x->line_coding, 7); return;
        case 0x22:
            if (x->dtr != (su.val & 1)) log_printf("usb: function %u DTR=%u (host %s the port)", su_fn, su.val & 1, (su.val & 1) ? "opened" : "closed");
            if (x->dtr && !(su.val & 1)) x->rx_seen = 0;   /* (v27: the port closed - a later byte opens the session again) */
            x->dtr = su.val & 1; x->rts = (su.val >> 1) & 1;
            if (su_fn == 0) st.dtr = x->dtr;
            if (x->dtr) x->tx_dead = 0;
            return;
        case 0x23: return;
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
    if (n < EP0_MAX) U16(CFIFOCTR) = FIFO_BVAL;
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
        if (su.req == 0x20 && ep0_out_got >= 7) memcpy(F[su_fn].line_coding, ep0_buf, 7);
    }
}
static void ctrl_poll(uint16_t is0)
{
    uint8_t ctsq = is0 & 7u;
    if (is0 & 0x0008u) {
        uint16_t rq;
        U16(INTSTS0) = 0xF800u;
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
        case 1:
            fifo_sel(CFIFOSEL, FIFO_MBW32 | FIFO_ISEL);
            U16(CFIFOCTR) = FIFO_BCLR;
            ep0_in_pump();
            U16(DCPCTR) = 0x0080u | PID_BUF;
            break;
        case 3:
            fifo_sel(CFIFOSEL, FIFO_MBW32);
            U16(CFIFOCTR) = FIFO_BCLR;
            U16(DCPCTR) = 0x0080u | PID_BUF;
            break;
        case 4:
            ep0_out_pump();
            /* fall through */
        case 2: case 5:
            U16(DCPCTR) = PID_BUF;
            U16(DCPCTR) = 0x0004u | PID_BUF;
            break;
        case 6:
            U16(DCPCTR) = PID_STALL;
            break;
        }
    }
    if (ctsq == 1) ep0_in_pump();
    if (ctsq == 3) ep0_out_pump();
}

/* ---- bulk pipes (D0FIFO: the OUT pipes, D1FIFO: the IN pipes, re-selected per function) ---- */
static void rx_pump(struct fn *x)
{
    uint16_t c;
    unsigned n;
    uint8_t tmp[BULK_MAX];
    if (!st.configured || x->rxn - (x->rx_w - x->rx_r) < BULK_MAX) return;
    if (fifo_sel(D0FIFOSEL, (uint16_t)(FIFO_MBW32 | x->pipe_out))) return;
    c = U16(D0FIFOCTR);
    if (!(c & FIFO_FRDY)) return;
    n = c & 0x0FFFu;
    if (n == 0 || n > BULK_MAX) { U16(D0FIFOCTR) = FIFO_BCLR; return; }
    fifo_read(D0FIFO, tmp, n);
    for (unsigned i = 0; i < n; i++) x->rxq[x->rx_w++ & (x->rxn - 1)] = tmp[i];
    x->rx_bytes += n; x->rx_seen = 1; x->tx_dead = 0;
    if (x == &F[0]) st.rx_bytes += n;
}
static void tx_pump(struct fn *x)
{
    unsigned n, have = x->tx_w - x->tx_r;
    uint8_t tmp[BULK_MAX];
    if (!st.configured || (!have && !x->need_zlp)) return;
    if (fifo_sel(D1FIFOSEL, (uint16_t)(FIFO_MBW32 | x->pipe_in))) return;
    if (!(U16(D1FIFOCTR) & FIFO_FRDY)) return;
    n = have > BULK_MAX ? BULK_MAX : have;
    for (unsigned i = 0; i < n; i++) tmp[i] = x->txq[x->tx_r++ & (x->txn - 1)];
    fifo_write(D1FIFO, tmp, n);
    if (n < BULK_MAX) U16(D1FIFOCTR) = FIFO_BVAL;
    x->need_zlp = (n == BULK_MAX) && (x->tx_w == x->tx_r);
    x->tx_bytes += n;
    if (x == &F[0]) st.tx_bytes += n;
}

static void vbus_update(uint16_t is0)
{
    static uint8_t cand;
    static uint32_t cand_t;
    uint8_t vb = (is0 & 0x0080u) != 0;
    if (vb != cand) { cand = vb; cand_t = ms_now(); }
    if (cand != st.vbus && ms_now() - cand_t < 10u) vb = st.vbus;
    if (vb != st.vbus) {
        st.vbus = vb;
        log_printf("usb: VBUS0 %s (INTSTS0 %04x)", vb ? "present: host has powered hub port 2" : "gone", is0);
        if (!vb && !st.forced) { U16(SYSCFG0) = U16(SYSCFG0) & (uint16_t)~0x0010u; st.pullup = 0; pipes_off(); cfg_value = 0; }
    }
    if (vb && !st.pullup) {
        U16(SYSCFG0) = U16(SYSCFG0) | 0x0010u;
        st.pullup = 1;
        log_printf("usb: D+ pull-up on (SYSCFG0 %04x)", U16(SYSCFG0));
    }
    if (vb) { vbus_seen = 1; st.forced = 0; }
    if (!vb && !vbus_seen && !st.pullup && ms_now() - t_init > 4000u) {
        log_printf("usb: no VBUS0 after 4 s (INTSTS0 %04x SYSSTS0 %04x SYSCFG0 %04x) - forcing D+ pull-up", is0, U16(SYSSTS0), U16(SYSCFG0));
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
    if (is0 & 0x8000u) U16(INTSTS0) = 0x7808u;
    vbus_update(is0);
    if (is0 & 0x4000u) U16(INTSTS0) = 0xB808u;
    if (is0 & 0x1000u) {
        uint8_t dvsq = (is0 >> 4) & 7u;
        U16(INTSTS0) = 0xE808u;
        if (dvsq == 1) {
            st.n_reset++;
            st.speed = U16(DVSTCTR0) & 7u;
            pipes_off(); cfg_value = 0; last_ctsq = 0; ep0_in_active = ep0_out_active = 0;
            U16(DCPCTR) = 0x0100u;
            U16(DCPCFG) = 0;
            U16(DCPMAXP) = EP0_MAX;
            U16(DCPCTR) = 0;
            if (st.n_reset <= 8) log_printf("usb: bus reset #%u, RHST %u (%s)", st.n_reset, st.speed,
                                            st.speed == 2 ? "full speed" : st.speed == 3 ? "high speed" : "?");
        }
        if (dvsq != st.addr_state && setup_logs > 0) log_printf("usb: device state DVSQ %u", dvsq);
        st.addr_state = dvsq;
    }
    if (is0 & 0x0800u) U16(INTSTS0) = 0xF008u;
    ctrl_poll(is0);
    for (int f = 0; f < NFN; f++) { rx_pump(&F[f]); tx_pump(&F[f]); }
    in_poll = 0;
}

int con_init(void)
{
    uint16_t v;
    memset(&st, 0, sizeof st);
    if (REG16(GPIO_PMC(UPWS_PORT)) & UPWS_BIT) REG16(GPIO_PMC(UPWS_PORT)) = REG16(GPIO_PMC(UPWS_PORT)) & (uint16_t)~UPWS_BIT;
    REG32(GPIO_PSR(UPWS_PORT)) = ((uint32_t)UPWS_BIT << 16) | UPWS_BIT;
    REG16(GPIO_PM(UPWS_PORT)) = REG16(GPIO_PM(UPWS_PORT)) & (uint16_t)~UPWS_BIT;
    log_printf("usb: UPWS(P7_13)=1 -> USB3R3V on; P7 %04x PM7 %04x PMC7 %04x", REG16(GPIO_P(UPWS_PORT)), REG16(GPIO_PM(UPWS_PORT)), REG16(GPIO_PMC(UPWS_PORT)));
    v = REG8(CPG_STBCR7);
    REG8(CPG_STBCR7) = (uint8_t)(v & 0xFDu);
    (void)REG8(CPG_STBCR7);
    log_printf("usb: STBCR7 %02x -> %02x (USB0 clock on)", v, REG8(CPG_STBCR7));
    v = U16(SYSCFG0);
    log_printf("usb: SYSCFG0 %04x SUSPMODE %04x INTSTS0 %04x before init", v, U16(SUSPMODE), U16(INTSTS0));
    if (v & 0x0040u) { log_printf("usb: DCFM set (host mode?) - clearing"); U16(SYSCFG0) = v & (uint16_t)~0x0040u; }
    U16(BUSWAIT) = 3;
    U16(D0FBCFG) = 0;
    U16(D1FBCFG) = 0;
    v = U16(SYSCFG0);
    if (v & 1u) U16(SYSCFG0) = v & 0xFFFEu;
    if (U16(SUSPMODE) & 0x4000u) {
        U16(DVSTCTR0) = 0; U16(INTENB0) = 0; U16(INTENB1) = 0;
        U16(INTSTS0) = (uint16_t)(~U16(INTSTS0) & 0xF808u);
        U16(INTSTS1) = (uint16_t)(~U16(INTSTS1) & 0xD870u);
        U16(BRDYENB) = 0; U16(NRDYENB) = 0; U16(BEMPENB) = 0;
        U16(BRDYSTS) = (uint16_t)~U16(BRDYSTS); U16(NRDYSTS) = (uint16_t)~U16(NRDYSTS); U16(BEMPSTS) = (uint16_t)~U16(BEMPSTS);
    }
    U16(SUSPMODE) = 0;
    v = U16(SYSCFG0) & 4u;
    U16(SYSCFG0) = v | 2u;
    delay_ms(2);
    U16(SYSCFG0) = v | 2u;
    U16(SUSPMODE) = 0x4000u;
    U16(SYSCFG0) = U16(SYSCFG0) | 1u;
    U16(DVSTCTR0) = 0;
    U16(INTENB0) = 0; U16(INTENB1) = 0;
    U16(BRDYENB) = 0; U16(NRDYENB) = 0; U16(BEMPENB) = 0;
    U16(SOFCFG) = 0;
    U16(DCPCFG) = 0; U16(DCPMAXP) = EP0_MAX;
    U16(BRDYENB) = (uint16_t)(1u << F[0].pipe_out | 1u << F[1].pipe_out);
    U16(INTENB0) = 0x9900u;
    for (int f = 0; f < NFN; f++) F[f].rx_w = F[f].rx_r = F[f].tx_w = F[f].tx_r = 0;
    last_ctsq = 0; cfg_value = 0; vbus_seen = 0;
    v = U16(SYSCFG0);
    log_printf("usb: controller on (composite: 2 CDC ACM): SYSCFG0 %04x SUSPMODE %04x INTSTS0 %04x SYSSTS0 %04x", v, U16(SUSPMODE), U16(INTSTS0), U16(SYSSTS0));
    if ((v & 3u) != 3u) { log_printf("usb: SYSCFG0 did not take USBE|UPLLE - controller not clocked?"); return -2; }
    t_init = ms_now();
    st.up = 1;
    con_poll();
    return 0;
}

void con_fault_reset(void) { in_poll = 0; }

/* 20261219v16: the USB detach before every reset of our own (plat.c plat_reset: `bootmenu`, `reboot`, a fault). Until v57 the
 * firmware reset with the device attached: D+ pull-up on, the TUSB2046 hub powered and configured. What the PC saw then depended
 * on things nobody controls - how fast USB3R3V (hub + codec, UPWS P7_13, its pull-down R1199 once the reset makes the pin an
 * input) decays until the bootloader drives UPWS high again ~0.2 s after the reset (bootloader 0.6), and whether the hub's
 * status-change pipe reported the port in time. Twice on 2026-12-19 (v54 / v55, `bootmenu` of tools/bench/m.sh fwinst) the
 * bootloader's console never appeared until the cable was replugged. Now the detach is deterministic:
 *   1. every USB event off, every pipe NAK, D+ pull-up (DPRPU) off - the hub stays powered, so its port 2 reports the
 *      disconnect to the PC: USB_DETACH_PULLUP_MS covers the hub's status-change poll (bInterval up to 255 ms) plus the PC's
 *      100 ms connect debounce - the firmware's device is gone on the PC before anything else happens;
 *   2. controller off (USBE, UPLLE), module clock stopped, UPWS low: USB3R3V off for USB_DETACH_RAIL_MS before the reset
 *      (plus the bootloader's own time until it powers the hub again): the hub and the codec start from a power-on reset.
 * The console is closed for good here (st.up = 0: con_poll cannot pull D+ up again, con_write drops). */
#define USB_DETACH_PULLUP_MS 400u
#define USB_DETACH_RAIL_MS   300u
uint32_t usb_detach_t[3];                                   /* ms_now() of: D+ off, USB3R3V off, done (logged below) */
void con_detach(void)
{
    int clocked = !(REG8(CPG_STBCR7) & 0x02u);
    uint16_t vb0 = 0, vb1 = 0;
    st.up = 0;                                              /* first: nothing below may re-enable the pull-up through con_poll */
    if (clocked) {
        vb0 = U16(INTSTS0) & 0x0080u;
        U16(INTENB0) = 0; U16(INTENB1) = 0;
        U16(BRDYENB) = 0; U16(NRDYENB) = 0; U16(BEMPENB) = 0;
        pipes_off();
        U16(DCPCTR) = 0;                                    /* EP0 NAK */
        U16(SYSCFG0) = U16(SYSCFG0) & (uint16_t)~0x0010u;   /* DPRPU off: the hub sees port 2 disconnect */
    }
    st.pullup = 0; st.configured = 0; cfg_value = 0;
    usb_detach_t[0] = ms_now();
    delay_ms(USB_DETACH_PULLUP_MS);                         /* (feeds the watchdog) */
    if (clocked) {
        vb1 = U16(INTSTS0) & 0x0080u;
        U16(SYSCFG0) = U16(SYSCFG0) & (uint16_t)~0x0001u;   /* USBE off */
        U16(SUSPMODE) = 0;
        U16(SYSCFG0) = U16(SYSCFG0) & (uint16_t)~0x0002u;   /* UPLLE off */
        REG8(CPG_STBCR7) = (uint8_t)(REG8(CPG_STBCR7) | 0x02u);   /* module clock off (no USB0 access after this line) */
        (void)REG8(CPG_STBCR7);
    }
    if (REG16(GPIO_PMC(UPWS_PORT)) & UPWS_BIT) REG16(GPIO_PMC(UPWS_PORT)) = REG16(GPIO_PMC(UPWS_PORT)) & (uint16_t)~UPWS_BIT;
    REG32(GPIO_PSR(UPWS_PORT)) = (uint32_t)UPWS_BIT << 16;  /* UPWS low (driven): USB3R3V off */
    REG16(GPIO_PM(UPWS_PORT)) = REG16(GPIO_PM(UPWS_PORT)) & (uint16_t)~UPWS_BIT;
    usb_detach_t[1] = ms_now();
    delay_ms(USB_DETACH_RAIL_MS);
    usb_detach_t[2] = ms_now();
    log_printf("usb: detached for the reset: D+ pull-up off %u ms (hub powered; VBUS0 %u -> %u), then USB3R3V off %u ms%s",
               usb_detach_t[1] - usb_detach_t[0], vb0 != 0, vb1 != 0, usb_detach_t[2] - usb_detach_t[1], clocked ? "" : " (USB0 was not clocked)");
}

/* ---- function 0: the console's con_* (usb0.c semantics) */
int con_connected(void) { return st.up && st.configured && (F[0].dtr || F[0].rx_seen) && !F[0].tx_dead; }
int con_read(void *buf, int max)
{
    int n = 0;
    uint8_t *b = buf;
    struct fn *x = &F[0];
    if (x->rx_w == x->rx_r) con_poll();
    while (n < max && x->rx_r != x->rx_w) b[n++] = x->rxq[x->rx_r++ & (x->rxn - 1)];
    return n;
}
int con_write(const void *buf, int n)
{
    const uint8_t *b = buf;
    struct fn *x = &F[0];
    uint32_t t0;
    if (con_sink) { con_sink(buf, n); return n; }
    if (!con_connected()) { st.tx_drop += (uint32_t)n; return n; }
    t0 = ms_now();
    for (int i = 0; i < n; ) {
        if (x->tx_w - x->tx_r < x->txn) { x->txq[x->tx_w++ & (x->txn - 1)] = b[i++]; continue; }
        if (in_poll) tx_pump(x); else con_poll();
        if (x->tx_w - x->tx_r < x->txn) { t0 = ms_now(); continue; }
        if (!st.configured || ms_now() - t0 > 500u) {
            x->tx_dead = 1; x->tx_r = x->tx_w; st.tx_drop += (uint32_t)(n - i);
            return n;
        }
    }
    if (in_poll) tx_pump(x); else con_poll();
    return n;
}
void con_flush(uint32_t timeout_ms)
{
    uint32_t t0 = ms_now();
    struct fn *x = &F[0];
    while ((x->tx_w != x->tx_r || x->need_zlp) && st.configured && ms_now() - t0 < timeout_ms) con_poll();
}
int con_space(void) { return (int)(F[0].txn - (F[0].tx_w - F[0].tx_r)); }
void usb0_stat(struct usb_stat *s)
{
    *s = st;
    if (st.up) { s->syscfg = U16(SYSCFG0); s->intsts0 = U16(INTSTS0); s->dvstctr = U16(DVSTCTR0); }
}

/* ---- either function, never blocking (ext.h) */
int usbcdc_configured(void) { return st.up && st.configured; }
int usbcdc_dtr(int fn) { return fn >= 0 && fn < NFN && usbcdc_configured() && F[fn].dtr; }
int usbcdc_rts(int fn) { return fn >= 0 && fn < NFN && usbcdc_configured() && F[fn].rts; }
/* v27 (a tester's WSJT-X got no CI-V answer): the data port's session = DTR high OR a byte received, as function 0 - stock ICOM
 * answers CI-V whatever DTR is, and WSJT-X / hamlib often hold DTR low ("Force Control Lines", DTR / RTS used for PTT) */
int usbcdc_connected(int fn) { return fn == 0 ? con_connected() : fn > 0 && fn < NFN && usbcdc_configured() && (F[fn].dtr || F[fn].rx_seen); }
int usbcdc_read(int fn, void *buf, int max)
{
    int n = 0; uint8_t *b = buf; struct fn *x;
    if (fn < 0 || fn >= NFN) return 0;
    x = &F[fn];
    if (x->rx_w == x->rx_r) con_poll();
    while (n < max && x->rx_r != x->rx_w) b[n++] = x->rxq[x->rx_r++ & (x->rxn - 1)];
    return n;
}
int usbcdc_space(int fn)
{
    if (fn < 0 || fn >= NFN || !usbcdc_configured()) return 0;
    return (int)(F[fn].txn - (F[fn].tx_w - F[fn].tx_r));
}
int usbcdc_write(int fn, const void *buf, int n)
{
    const uint8_t *b = buf; struct fn *x; int k = 0;
    if (fn < 0 || fn >= NFN) return 0;
    x = &F[fn];
    if (!usbcdc_configured()) { x->tx_drop += (uint32_t)n; return 0; }
    while (k < n && x->tx_w - x->tx_r < x->txn) x->txq[x->tx_w++ & (x->txn - 1)] = b[k++];
    if (in_poll) tx_pump(x); else con_poll();
    return k;
}
void usbcdc_stats(int fn, uint32_t *rx, uint32_t *tx, uint32_t *drop)
{
    if (fn < 0 || fn >= NFN) return;
    *rx = F[fn].rx_bytes; *tx = F[fn].tx_bytes; *drop = F[fn].tx_drop;
}
