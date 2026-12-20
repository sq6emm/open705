/* open705 product firmware - the DV-DSP (IC602, TMS320C5517) as a coprocessor, phase 1 (owner 2026-12-19; docs/DVDSP.md).
 *
 * Our own program (dsp-dv/dvapp.py -> main/firmware/images/O705DV13.BIN, built in) is booted through the FPGA's DV boot buffer
 * (fpga/rtl/dvboot.v, image OWN21E; OWN21D in 20261219v02): the C5517's boot ROM reads the RBT_*_DV SPI like a serial flash (straps SPI boot, SM p84) and
 * the FPGA answers from a RAM this file fills over RSPI3 (words AD / AE (AB / AC before OWN22A), sent through the receive link's flow control, rx.c
 * rx_fpga_word). IC553 is never connected to the C5517 in OWN21D / OWN21E, so ICOM's DV program (IC553 region 0) cannot run.
 *
 * Default (power-on, every receiver start, `dvdsp off`, any failure): DRESDD (P4_8) driven LOW = C5517 in reset, DSP_PD (P7_14)
 * low, RSPI0 off, the FPGA buffer not serving. Nothing here starts the DSP by itself.
 *
 * Link (docs/DVDSP.md 4): RSPI0 master (P2_12..15 = DSP_CK / DSP_STB / DSP_SO / DSP_SI, the C5517's McSPI slave), frames
 *   A5 type seq lenlo lenhi payload crclo crchi, CRC-16/CCITT-FALSE over type..payload, payload <= 4096.
 *   RDY = DSP_DEMP (P3_7): the DSP waits in its command loop -> a request may be clocked in, in one burst.
 *   REQ = DSP_REQ (P3_8): the reply is ready -> 5 header bytes, then len + 2 more, FF clocked out.
 *   DSP_PD high for 20 us: abort (the DSP drops a half frame) / wake-up from SLEEP (INT0 on the falling edge).
 *
 * Console (`dvdsp ...`, console.c): on [Mbit/s] [noverify] | off | diag | status | ping | bench [bytes] [n] | busy <ms> | sleep | wake |
 *   clock 98|122 | rate 1|2|4|8|10 (8 = the default and the proven maximum; 10 = 10.67 Mbit/s, a bounded test only). */
#include "rt.h"
#include "tx.h"
#include "images.h"
#include "bootimg.h"                        /* img_crc, struct img_allow */
#include "dspfpga.h"                        /* mb_dbg_read: the FPGA debug words (20261219v04) */
extern const struct img_allow fw_allow_fpga[];  /* images.c: the FPGA of this release (TX_BUILD: OWN21E, with the DV boot buffer) */

#ifndef REG8
#define REG8(a)  (*(volatile uint8_t  *)(a))
#define REG16(a) (*(volatile uint16_t *)(a))
#define REG32(a) (*(volatile uint32_t *)(a))
#endif
#define GP_P(n)     (0xFCFE3000u + 4u * (n))
#define GP_PSR(n)   (0xFCFE3100u + 4u * (n))
#define GP_PPR(n)   (0xFCFE3200u + 4u * (n))
#define GP_PM(n)    (0xFCFE3300u + 4u * (n))
#define GP_PMC(n)   (0xFCFE3400u + 4u * (n))
#define GP_PFC(n)   (0xFCFE3500u + 4u * (n))
#define GP_PFCE(n)  (0xFCFE3600u + 4u * (n))
#define GP_PFCAE(n) (0xFCFE3A00u + 4u * (n))
#define GP_PIBC(n)  (0xFCFE7000u + 4u * (n))
#define GP_PBDC(n)  (0xFCFE7100u + 4u * (n))
#define GP_PIPC(n)  (0xFCFE7200u + 4u * (n))
#define STBCR10     0xFCFE043Cu                 /* bit 7 = RSPI0 module stop */
#define R0          0xE800C800u                 /* RSPI0 */
#define R0_SPCR     REG8(R0 + 0x00)
#define R0_SSLP     REG8(R0 + 0x01)
#define R0_SPPCR    REG8(R0 + 0x02)
#define R0_SPDR     REG8(R0 + 0x04)
#define R0_SPSCR    REG8(R0 + 0x08)
#define R0_SPBR     REG8(R0 + 0x0A)
#define R0_SPDCR    REG8(R0 + 0x0B)
#define R0_SPCKD    REG8(R0 + 0x0C)
#define R0_SSLND    REG8(R0 + 0x0D)
#define R0_SPND     REG8(R0 + 0x0E)
#define R0_SPCMD0   REG16(R0 + 0x10)
#define R0_SPBFCR   REG8(R0 + 0x20)
#define R0_SPBFDR   REG16(R0 + 0x22)
#define P2_LINK     0xF000u                     /* P2_12..15 RSPCK0 / SSL00 / MOSI0 / MISO0 (alternative 2), SM p85 */
#define P3_RDY      (1u << 7)                   /* DSP_DEMP = C5517 GP17: our RDY */
#define P3_REQ      (1u << 8)                   /* DSP_REQ  = C5517 GP15 */
#define P4_DRESDD   (1u << 8)                   /* C5517 RESET via R632; input = R631 releases it */
#define P7_PD       (1u << 14)                  /* DSP_PD = C5517 INT0 + GP16 */

#define SOF 0xA5u
#define SYNC2 0x5Au                             /* (program 1.3: replies A5 5A ...) */
#define SYNC_SKIP 6u
#define DV_MAXPAY 4096u
enum { T_HELLO = 1, T_ECHO, T_BUSY, T_TIME, T_SLEEP, T_CLOCK, T_ERR = 0x7F };
enum { DV_OFF, DV_UP, DV_BUSY, DV_SLEEP, DV_FAIL };
static const char *const st_name[] = { "off (C5517 held in reset)", "up", "busy (BUSY running)", "asleep (IDLE until DSP_PD)", "failed (C5517 held in reset)" };

extern const uint8_t img_dvdsp[], img_dvdsp_end[];
#if TX_BUILD
#define DV_IMG_CRC 0xB9F8ED31u                  /* O705DV13.BIN (MANIFEST): CRC-32 / length checked before every load */
#define DV_IMG_LEN 2874u
#endif

static struct {
    int state, rate;                            /* rate: Mbit/s of RSPI0 (default 8) */
    uint8_t seq, req_level;
    char why[96], version[25];
    uint32_t loads, boots, frames, crc_err, link_err, aborts, boot_ms, clock;
    uint32_t bench_bytes, bench_us, bench_n, bench_bad, ping_us;
    uint32_t busy_t0, busy_ms, busy_cycles, busy_macs, busy_res, busy_done, busy_t_ms;
    uint32_t fpga_words;
    uint32_t retries;                           /* requests repeated after a link / CRC error (radio run 4) */
    uint32_t stale;                             /* stale bytes before A5 5A in the last reply (1 = the McSPI latency) */
    int noverify;                               /* `dvdsp on noverify`: release without the FPGA buffer check (diagnosis only) */
} D = { .rate = 8 };
static uint8_t buf[DV_MAXPAY + 8], pay[DV_MAXPAY];
void (*dvdsp_pump)(void);                       /* console.c: serves the USB / WLAN console while `dvdsp on` runs (20261219v08) */
static char last_on[2048];                      /* the answer of the last `dvdsp on` (`dvdsp last`; each line also in the RAM log) */

/* ------------------------------------------------------------------ pins */
static void psr(unsigned port, uint32_t mask, uint32_t val) { REG32(GP_PSR(port)) = (mask << 16) | (val & mask); }
static void rmw(uint32_t a, uint32_t clr, uint32_t set) { REG16(a) = (uint16_t)((REG16(a) & ~clr) | set); }
static int pin(unsigned port, uint32_t m) { return (REG16(GP_PPR(port)) & m) ? 1 : 0; }
static int rdy(void) { return pin(3, P3_RDY); }
static int req(void) { return pin(3, P3_REQ); }
static void hold_reset(void) { psr(4, P4_DRESDD, 0); rmw(GP_PM(4), P4_DRESDD, 0); rmw(GP_PMC(4), P4_DRESDD, 0); }
static int reset_held(void) { return !(REG16(GP_PM(4)) & P4_DRESDD) && !(REG16(GP_P(4)) & P4_DRESDD); }
static void release_reset(void) { rmw(GP_PIBC(4), 0, P4_DRESDD); rmw(GP_PM(4), 0, P4_DRESDD); }   /* stock PMSR4 0x01000100 */
static void pd(int level) { psr(7, P7_PD, level ? P7_PD : 0); }
static void inputs(void)                        /* DSP_DEMP, DSP_REQ: inputs with their buffers (100k pull-downs, SM p84) */
{
    rmw(GP_PMC(3), P3_RDY | P3_REQ, 0); rmw(GP_PIPC(3), P3_RDY | P3_REQ, 0); rmw(GP_PBDC(3), P3_RDY | P3_REQ, 0);
    rmw(GP_PM(3), 0, P3_RDY | P3_REQ); rmw(GP_PIBC(3), 0, P3_RDY | P3_REQ);
}
static void us_wait(uint32_t us) { uint32_t t0 = rt_us_now(); while (rt_us_now() - t0 < us) { } }

/* ------------------------------------------------------------------ RSPI0 (stock FUN_20200368 with our bit rate) */
static void link_setup(void)
{
    /* bit rate = P1 64 MHz / (2 (SPBR + 1) 2^BRDV): 16 / 8 / 4 / 2 Mbit/s with BRDV 0, 1 Mbit/s = stock (SPBR 3, BRDV 3) */
    /* radio run 4: 8 Mbit/s clean, 16 Mbit/s gave CRC errors; 10 = SPBR 2 = 10.67 Mbit/s is the only step between them (test only) */
    uint8_t spbr = D.rate >= 10 ? 2 : D.rate >= 8 ? 3 : D.rate >= 4 ? 7 : D.rate >= 2 ? 15 : 3;
    uint16_t brdv = D.rate >= 2 ? 0 : 3;
    rmw(GP_PBDC(2), P2_LINK, 0); rmw(GP_PFC(2), 0, P2_LINK); rmw(GP_PFCE(2), P2_LINK, 0); rmw(GP_PFCAE(2), P2_LINK, 0);
    rmw(GP_PIPC(2), 0, P2_LINK); rmw(GP_PMC(2), 0, P2_LINK);
    REG8(STBCR10) &= (uint8_t)~0x80u; (void)REG8(STBCR10);
    R0_SPCR = 0; R0_SPCR = 0x08; R0_SPPCR = 0x20; R0_SPBR = spbr; R0_SPDCR = 0x20;
    R0_SPCKD = 0; R0_SSLND = 0; R0_SPND = 0; R0_SPSCR = 0;
    R0_SPCMD0 = (uint16_t)(0xE780u | brdv << 2);          /* stock 0xE78C: 8 bits, MSB first, SSLKP, CPOL = CPHA = 0 */
    R0_SPBFCR = 0xF0; R0_SPBFCR = 0x30; R0_SSLP = 0;
    R0_SPCR = 0x08;
}
static void link_off(void)
{
    if (REG8(STBCR10) & 0x80u) return;
    R0_SPCR = 0;
    rmw(GP_PMC(2), P2_LINK, 0); rmw(GP_PBDC(2), P2_LINK, 0); rmw(GP_PFC(2), P2_LINK, 0); rmw(GP_PFCE(2), P2_LINK, 0);
    rmw(GP_PFCAE(2), P2_LINK, 0); rmw(GP_PIPC(2), P2_LINK, 0);
    REG8(STBCR10) |= 0x80u; (void)REG8(STBCR10);
}
/* n bytes out, n bytes in (in may be 0: dropped; out 0: FF), one SSL assertion, 8 at a time through the FIFO */
static int xfer_k(const uint8_t *out, uint8_t *in, uint32_t n, int keep)     /* keep: SSL stays asserted (SSLKP) for the next part */
{
    uint32_t i = 0;
    R0_SPCR = 0x48;
    while (i < n) {
        uint32_t k = n - i > 8u ? 8u : n - i, guard = 400000u;
        for (uint32_t j = 0; j < k; j++) R0_SPDR = out ? out[i + j] : 0xFFu;
        while ((R0_SPBFDR & 0x3Fu) < k) if (!--guard) { R0_SPCR = 0x08; return 0; }
        for (uint32_t j = 0; j < k; j++) { uint8_t v = R0_SPDR; if (in) in[i + j] = v; }
        i += k;
        if (!(i & 0x3FFu)) wdt_feed();
    }
    if (!keep) R0_SPCR = 0x08;
    return 1;
}
static int xfer(const uint8_t *out, uint8_t *in, uint32_t n) { return xfer_k(out, in, n, 0); }

/* ------------------------------------------------------------------ frames */
static uint16_t crc16(uint16_t c, const uint8_t *p, uint32_t n)
{
    while (n--) { c ^= (uint16_t)(*p++ << 8); for (int i = 0; i < 8; i++) c = (c & 0x8000u) ? (uint16_t)((c << 1) ^ 0x1021u) : (uint16_t)(c << 1); }
    return c;
}
static int wait_pin(int (*f)(void), int level, uint32_t ms)
{
    uint32_t t0 = ms_now();
    while (f() != level) { if (ms_now() - t0 >= ms) return 0; wdt_feed(); }
    return 1;
}
static void abort_link(void) { pd(1); us_wait(20); pd(0); D.aborts++; }
static int send_req(uint8_t type, const uint8_t *p, uint32_t n)
{
    uint16_t c;
    if (!wait_pin(rdy, 1, 50)) { snprintf_(D.why, sizeof D.why, "RDY low: the DSP is not in its command loop"); return 0; }
    D.seq++;
    buf[0] = SOF; buf[1] = type; buf[2] = D.seq; buf[3] = (uint8_t)n; buf[4] = (uint8_t)(n >> 8);
    for (uint32_t i = 0; i < n; i++) buf[5 + i] = p[i];
    c = crc16(0xFFFFu, buf + 1, n + 4u);
    buf[5 + n] = (uint8_t)c; buf[6 + n] = (uint8_t)(c >> 8);
    if (!xfer(buf, 0, n + 7u)) { snprintf_(D.why, sizeof D.why, "RSPI0 does not shift"); return 0; }
    return 1;
}
/* the reply: REQ high within ms, header, payload, CRC. Returns the payload length, -1 = failure (D.why) */
static int get_reply(uint8_t *type, uint8_t *p, uint32_t ms)
{
    uint8_t h[5], t[2], seen[8], b = 0, prev = 0;
    uint32_t n, k = 0;
    if (!wait_pin(req, 1, ms)) { snprintf_(D.why, sizeof D.why, "no reply within %u ms (DSP_REQ low)", ms); return -1; }
    /* program 1.3: the reply starts A5 5A after stale bytes - the C5517's McSPI slave shifts out what its shift register took at
     * the end of the previous word, so the first byte clocked is old (radio run 3: "00 a5 81 03 28"); at most SYNC_SKIP of them */
    for (;;) {
        if (!xfer_k(0, &b, 1, 1)) { snprintf_(D.why, sizeof D.why, "RSPI0 does not shift"); return -1; }   /* (one SSL assertion for the whole reply) */
        if (k < sizeof seen) seen[k] = b;
        k++;
        if (k >= 2 && prev == SOF && b == SYNC2) break;
        prev = b;
        if (k >= SYNC_SKIP + 2u) {
            snprintf_(D.why, sizeof D.why, "no reply sync A5 5A in %02x %02x %02x %02x %02x %02x %02x %02x",
                      seen[0], seen[1], seen[2], seen[3], seen[4], seen[5], seen[6], seen[7]);
            R0_SPCR = 0x08; return -1;
        }
    }
    D.stale = k - 2u;
    h[0] = SOF;
    if (!xfer_k(0, h + 1, 4, 1)) { R0_SPCR = 0x08; snprintf_(D.why, sizeof D.why, "RSPI0 does not shift"); return -1; }
    n = h[3] | (uint32_t)h[4] << 8;
    if (n > DV_MAXPAY) { R0_SPCR = 0x08; snprintf_(D.why, sizeof D.why, "bad reply header %02x %02x %02x %02x", h[1], h[2], h[3], h[4]); return -1; }
    if (!xfer_k(0, p, n, 1) || !xfer(0, t, 2)) { R0_SPCR = 0x08; snprintf_(D.why, sizeof D.why, "RSPI0 does not shift"); return -1; }
    if (crc16(crc16(0xFFFFu, h + 1, 4), p, n) != (uint16_t)(t[0] | t[1] << 8)) { D.crc_err++; snprintf_(D.why, sizeof D.why, "reply CRC wrong"); return -1; }
    if (h[2] != D.seq) { snprintf_(D.why, sizeof D.why, "reply sequence %u, sent %u", h[2], D.seq); return -1; }
    *type = h[1];
    D.frames++;
    return (int)n;
}
/* one request + its reply of type | 80; on a link failure: abort pulse (the DSP drops a half frame) */
static int call1(uint8_t type, const uint8_t *p, uint32_t n, uint8_t *r, uint32_t ms)
{
    uint8_t rt;
    int k;
    if (!send_req(type, p, n) || (k = get_reply(&rt, r, ms)) < 0) { D.link_err++; abort_link(); return -1; }
    if (rt != (uint8_t)(type | 0x80u)) {
        if (rt == T_ERR && k >= 1) snprintf_(D.why, sizeof D.why, "DSP error %u to request %02x", r[0], type);
        else snprintf_(D.why, sizeof D.why, "reply type %02x to request %02x", rt, type);
        D.link_err++;
        return -1;
    }
    return k;
}
/* radio run 4: a damaged byte on the wire (CRC in either direction) costs one retry, not the operation; only requests that may be
 * repeated (not SLEEP: the DSP may already sleep) - up to 2 more times, after the abort pulse that resynchronises the DSP */
static int call(uint8_t type, const uint8_t *p, uint32_t n, uint8_t *r, uint32_t ms)
{
    int k = call1(type, p, n, r, ms);
    for (int i = 0; i < 2 && k < 0 && type != T_SLEEP; i++) {
        if (!strncmp(D.why, "DSP error ", 10) && r[0] != 1) break;     /* DSP error code 1 = bad request CRC: retry; length / type errors: no */
        D.retries++;
        k = call1(type, p, n, r, ms);
    }
    return k;
}
static uint32_t le32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/* ------------------------------------------------------------------ on / off */
static void stop(const char *why, int fail)
{
    hold_reset(); pd(0); link_off();
    if (rx_running()) { if (rx_fpga_word(0xAD000000u) != 0) log_printf("dvdsp: FPGA buffer serve-off word not sent"); }
    D.state = fail ? DV_FAIL : DV_OFF;
    if (fail) snprintf_(D.why, sizeof D.why, "%s", why);
    log_printf("dvdsp: %s: C5517 held in reset%s%s", fail ? "FAILED" : "off", fail ? ": " : "", fail ? why : "");
}
static int hello(void)
{
    int k = call(T_HELLO, 0, 0, pay, 50);
    if (k < 40) return 0;
    for (int i = 0; i < 24; i++) D.version[i] = (char)pay[i];
    D.version[24] = 0;
    D.clock = pay[26] | (uint32_t)pay[27] << 8;
    return 1;
}

/* ------------------------------------------------------------------ FPGA boot-buffer read-out (OWN21E debug words 50..59, dbg_port.v)
 * through main/drivers/dspfpga.c mb_dbg_read (the A9 frames of `fpga dbg`: DSPCK / DSPCS / DSPR bit-banged, FRM borrowed for
 * the frame - the frame clocks stand still for it, about a millisecond). 1 = read, 0 = not possible (why in D.why). */
#define DVB_VERSION 0x46441708u                 /* OWN22A (OWN21E 46441608 until 20261219v04) */
static uint32_t dbgw[MB_DBG_W];
static int fpga_read(void)
{
    char why[120];
    if (!mb_dbg_read(dbgw, 0, why, sizeof why)) { snprintf_(D.why, sizeof D.why, "FPGA read-out: %s", why); return 0; }
    if (dbgw[1] != DVB_VERSION) { snprintf_(D.why, sizeof D.why, "FPGA read-out: VERSION %08x, not OWN22A (%08x)", dbgw[1], DVB_VERSION); return 0; }
    return 1;
}
static int fpga_show(char *o, int cap)          /* the DV boot words, decoded; dbgw[] read before */
{
    const uint32_t *w = dbgw;
    int n = 0;
    n += snprintf_(o + n, cap - n, "dvdsp fpga: VERSION %08x, route %u, MCLK rises %u (word 14), RSPI3 words committed %u\n", w[1], w[4] & 3u, w[14], w[4] >> 16);
    n += snprintf_(o + n, cap - n, "dvdsp fpga: buffer: %u bytes written, byte sum %04x, address sum %04x; serving %u (AD bit %u, route 3 %u)\n",
                   w[56] >> 16, w[56] & 0xFFFFu, w[51] & 0xFFFFu, w[57] >> 31, w[57] >> 29 & 1u, w[57] >> 30 & 1u);
    n += snprintf_(o + n, cap - n, "dvdsp fpga: C5517 boot SPI: RBT_CK_DV rises %u, RBT_CS_DV falls %u, frames >= 8 clocks %u, last command %02x\n",
                   w[59], w[55] >> 16, w[55] & 0xFFFFu, w[57] >> 16 & 0xFFu);
    n += snprintf_(o + n, cap - n, "dvdsp fpga: frame headers (command + 24-bit address): first %08x second %08x last %08x; bytes sent %u, last READ address %06x\n",
                   w[54], w[53], w[52], w[50], w[58] & 0xFFFFFFu);
    return n;
}
/* the start signature of our program on DSP_REQ (dsp-dv/dvapp.py 1.2), watched from the reset release on: HIGH = entered, LOW =
 * PLL lock wait, HIGH = alive at the PLL clock, then LOW + RDY = command loop; a bounded wait that runs out blinks a code (N pulses
 * and a gap, for ever): 1 code self-check, 2 PRCR reset, 3 McSPI reset. GP15 has its internal pull-down at reset and R675 100k to
 * GND (SM p84): REQ high is always driven by the C5517. */
#define SIG_N 12
static struct { uint32_t n, t_ms[SIG_N]; uint8_t lv[SIG_N]; int ever_high, last; } SG;
static int wait_ready(uint32_t ms)              /* 1 = RDY high; the REQ edges seen until then are in SG */
{
    uint32_t t0 = ms_now();
    memset(&SG, 0, sizeof SG);
    SG.last = req();
    if (SG.last) { SG.ever_high = 1; SG.t_ms[0] = 0; SG.lv[0] = 1; SG.n = 1; }
    for (;;) {
        int v = req();
        if (rdy()) return 1;
        if (v != SG.last) {
            SG.last = v; if (v) SG.ever_high = 1;
            if (SG.n < SIG_N) { SG.t_ms[SG.n] = ms_now() - t0; SG.lv[SG.n] = (uint8_t)v; }
            SG.n++;
        }
        if (ms_now() - t0 >= ms) return 0;
        wdt_feed();
        if (dvdsp_pump && !((ms_now() - t0) & 7u)) dvdsp_pump();     /* (the console keeps its USB / WLAN link served) */
    }
}
/* a blink code in the next 100 ms: pulses (high) are as long as the lows between them inside a burst; a low longer than 4 x the
 * shortest pulse ends a burst. Returns the pulses of the first complete burst; 0 = no pulses, -1 = toggling without such gaps */
static int blink_code(uint32_t *edges)
{
    static uint32_t te[800];                       /* edge times; te[0] is a rising edge */
    uint32_t t0 = rt_us_now(), n = 0, nr = 0, hmin = 0xFFFFFFFFu;
    int last = req();
    while (rt_us_now() - t0 < 100000u) {
        int v = req();
        if (v != last) {
            last = v;
            if (v) nr++;
            if ((n || v) && n < 800u) te[n++] = rt_us_now();
        }
        if (!(n & 15u)) wdt_feed();
    }
    *edges = nr;
    if (nr < 2) return 0;
    for (uint32_t i = 0; i + 1 < n; i += 2) if (te[i + 1] - te[i] < hmin) hmin = te[i + 1] - te[i];   /* high widths */
    {
        int have = 0, cnt = 0;
        for (uint32_t i = 0; i + 2 < n; i += 2) {   /* pulse i: high te[i]..te[i+1], then low te[i+1]..te[i+2] */
            cnt++;
            if (te[i + 2] - te[i + 1] > 4u * hmin + 2u) {
                if (have) return cnt;
                have = 1; cnt = 0;
            }
        }
    }
    return -1;
}
static int sig_text(char *o, int cap)
{
    uint32_t e; int code = blink_code(&e), n = 0;
    static const char *const what[4] = { "", "code self-check FAILED (the code in the C5517 is not the image)",
        "the peripheral reset (PRCR PG3) did not end", "the McSPI soft reset did not end (SYSSTATUS.RESETDONE; clocks / CLKSTOP)" };
    n += snprintf_(o + n, cap - n, "dvdsp: REQ after the reset release:");
    if (!SG.n) n += snprintf_(o + n, cap - n, " never high");
    for (uint32_t i = 0; i < SG.n && i < SIG_N; i++) n += snprintf_(o + n, cap - n, " %s@%ums", SG.lv[i] ? "H" : "L", SG.t_ms[i]);
    if (SG.n > SIG_N) n += snprintf_(o + n, cap - n, " ... (%u changes)", SG.n);
    n += snprintf_(o + n, cap - n, "; now %d, %u rising edges in 100 ms\n", req(), e);
    if (code > 0 && code <= 3) return n + snprintf_(o + n, cap - n, "dvdsp: blink code %d: %s\n", code, what[code]);
    if (code != 0) return n + snprintf_(o + n, cap - n, "dvdsp: REQ toggles without the code gaps (code %d)\n", code);
    if (!SG.ever_high) return n + snprintf_(o + n, cap - n, "dvdsp: our program never started (REQ never high): see the FPGA words - did the C5517 read the buffer?\n");
    if (SG.n == 1 && req()) return n + snprintf_(o + n, cap - n, "dvdsp: entered, stuck before the PLL lock wait (pin / clock set-up)\n");
    if (SG.n == 2 && !req()) return n + snprintf_(o + n, cap - n, "dvdsp: entered, REQ low since the PLL lock wait: died at the switch to the PLL (CCR2 SYSCLKSEL)\n");
    if (SG.n >= 3 && req()) return n + snprintf_(o + n, cap - n, "dvdsp: alive at the PLL clock, stuck after it (timer 1 / McSPI set-up)\n");
    return n + snprintf_(o + n, cap - n, "dvdsp: pattern not one of the program's stages\n");
}
static int dv_on(char *o, int cap)
{
    uint32_t n = (uint32_t)(img_dvdsp_end - img_dvdsp), t0, c, sum = 0, asum = 0;
    int k = 0;
    if (D.state == DV_UP || D.state == DV_BUSY || D.state == DV_SLEEP) return snprintf_(o, cap, "dvdsp: already %s", st_name[D.state]);
#if !TX_BUILD
    (void)n; (void)t0; (void)c; (void)sum; (void)asum; (void)k;
    return snprintf_(o, cap, "dvdsp: not in this build (TX_BUILD=0: FPGA OWN18 has no DV boot buffer)");
#else
    if (!rx_running()) return snprintf_(o, cap, "dvdsp: the receiver is not running (the DSP's clock MCLK and its boot buffer are in the FPGA)");
    if (tx_rx_busy()) return snprintf_(o, cap, "dvdsp: the transmitter holds the IF-DSP link");
    if (img_fpga_crc_seen != fw_allow_fpga[0].crc) return snprintf_(o, cap, "dvdsp: the running FPGA %08x is not OWN22AT", img_fpga_crc_seen);
    c = img_crc(img_dvdsp, n, wdt_feed);
    if (n != DV_IMG_LEN || c != DV_IMG_CRC || img_dvdsp[0] != 0x09u || img_dvdsp[1] != 0xAAu)
        return snprintf_(o, cap, "dvdsp: built-in DSP image %u bytes crc32 %08x is not O705DV13 (%u, %08x): not loaded", n, c, DV_IMG_LEN, DV_IMG_CRC);
    hold_reset(); pd(0);
    us_wait(100);
    /* the FPGA buffer: counters cleared, not serving; one AE word per byte (its own address: a repeated word is harmless) */
    D.fpga_words = 0;
    if (rx_fpga_word(0xAD020000u) != 0) { stop("FPGA word AD not sent", 1); return snprintf_(o, cap, "dvdsp: %s", D.why); }
    for (uint32_t i = 0; i < n; i++) {
        if (rx_fpga_word(0xAE000000u | i << 8 | img_dvdsp[i]) != 0) { stop("FPGA word AE not sent", 1); return snprintf_(o, cap, "dvdsp: %s", D.why); }
        sum += img_dvdsp[i]; asum += i;
        wdt_feed();
        D.fpga_words++;
        if (dvdsp_pump && !(i & 63u)) dvdsp_pump();
    }
    /* never release the reset onto a buffer that is not exactly the image: the FPGA's own count and sums */
    if (!D.noverify) {
        if (!fpga_read()) { char w[96]; snprintf_(w, sizeof w, "%s", D.why); stop(w, 1); return snprintf_(o, cap, "dvdsp: FAILED (nothing released): %s", D.why); }
        if (dbgw[56] >> 16 != n || (dbgw[56] & 0xFFFFu) != (sum & 0xFFFFu) || (dbgw[51] & 0xFFFFu) != (asum & 0xFFFFu)) {
            snprintf_(D.why, sizeof D.why, "FPGA buffer check: %u bytes / sum %04x / address sum %04x, want %u / %04x / %04x",
                      dbgw[56] >> 16, dbgw[56] & 0xFFFFu, dbgw[51] & 0xFFFFu, n, sum & 0xFFFFu, asum & 0xFFFFu);
            { char w[96]; snprintf_(w, sizeof w, "%s", D.why); stop(w, 1); }
            return snprintf_(o, cap, "dvdsp: FAILED (C5517 kept in reset): %s", D.why);
        }
    }
    if (rx_fpga_word(0xAD010000u) != 0) { stop("FPGA serve word not sent", 1); return snprintf_(o, cap, "dvdsp: %s", D.why); }
    D.loads++;
    inputs(); link_setup();
    release_reset();
    t0 = ms_now();
    D.state = DV_FAIL;                          /* until the HELLO answer */
    if (!wait_ready(1500)) {
        snprintf_(D.why, sizeof D.why, "no RDY within 1.5 s of the reset release (%u REQ changes)", SG.n);
        k = snprintf_(o, cap, "dvdsp: FAILED: %s\n", D.why);
        k += sig_text(o + k, cap - k);
        if (fpga_read()) k += fpga_show(o + k, cap - k); else k += snprintf_(o + k, cap - k, "dvdsp: %s\n", D.why);
        { char w[96]; snprintf_(w, sizeof w, "no RDY (%u REQ changes, REQ %d)", SG.n, SG.last); stop(w, 1); }
        return k;
    }
    D.boot_ms = ms_now() - t0;
    if (rx_fpga_word(0xAD000000u) != 0) log_printf("dvdsp: serve-off word not sent");       /* RBT_DI_DV released again */
    if (!hello()) { char w[96]; snprintf_(w, sizeof w, "HELLO: %s", D.why); stop(w, 1); return snprintf_(o, cap, "dvdsp: FAILED: %s", D.why); }
    D.boots++;
    D.state = DV_UP;
    log_printf("dvdsp: up: '%s' after %u ms, link %d Mbit/s, %u FPGA words", D.version, D.boot_ms, D.rate, D.fpga_words);
    k = snprintf_(o, cap, "dvdsp: up: '%s', boot %u ms (reset release -> RDY), image %u bytes crc32 %08x in %u FPGA words%s, link %d Mbit/s\ndvdsp: REQ start signature:",
                  D.version, D.boot_ms, n, c, D.fpga_words, D.noverify ? " (NOT verified)" : " (verified in the FPGA)", D.rate);
    for (uint32_t i = 0; i < SG.n && i < SIG_N; i++) k += snprintf_(o + k, cap - k, " %s@%ums", SG.lv[i] ? "H" : "L", SG.t_ms[i]);
    return k + snprintf_(o + k, cap - k, " (expect H, L 4 ms later, H, then RDY)");
#endif
}
/* `dvdsp diag`: the pins, the FPGA words twice (100 ms apart: MCLK and RBT_CK_DV counting?) */
static int dv_diag(char *o, int cap)
{
    int n = 0;
    uint32_t m0, s0;
    n += snprintf_(o + n, cap - n, "dvdsp diag: state %s; DRESDD %s, DSP_PD %d, RDY(DEMP) %d, REQ %d; FPGA image crc32 %08x\n", st_name[D.state],
                   reset_held() ? "driven low" : "released", pin(7, P7_PD), rdy(), req(), img_fpga_crc_seen);
    if (!rx_running()) return n + snprintf_(o + n, cap - n, "dvdsp diag: the receiver is not running: no FPGA read-out\n");
    if (!fpga_read()) return n + snprintf_(o + n, cap - n, "dvdsp diag: %s\n", D.why);
    m0 = dbgw[14]; s0 = dbgw[59];
    n += fpga_show(o + n, cap - n);
    { uint32_t t0 = ms_now(); while (ms_now() - t0 < 100u) wdt_feed(); }
    if (fpga_read()) n += snprintf_(o + n, cap - n, "dvdsp diag: in 100 ms: MCLK +%u (12.288 MHz = +1228800), RBT_CK_DV +%u\n", dbgw[14] - m0, dbgw[59] - s0);
    return n;
}

/* ------------------------------------------------------------------ main-loop poll: a BUSY reply, a receiver restart */
void dvdsp_poll(void)
{
    if (D.state == DV_OFF || D.state == DV_FAIL) return;
    if (reset_held()) {                         /* rx restart / safe state: the idle set drove DRESDD low */
        link_off(); D.state = DV_OFF; log_printf("dvdsp: the C5517 was put in reset (receiver restart / safe state)");
        return;
    }
    if (D.state == DV_BUSY && req()) {
        uint8_t rt;
        int k = get_reply(&rt, pay, 5);
        D.state = DV_UP;
        if (k == 12 && rt == (0x80u | T_BUSY)) {
            D.busy_cycles = 2u * (le32(pay + 4) - le32(pay)); D.busy_res = le32(pay + 8); D.busy_done++;
            D.busy_t_ms = ms_now() - D.busy_t0;
            log_printf("dvdsp: BUSY done: %u cycles (%u MACs) in %u ms", D.busy_cycles, D.busy_macs, D.busy_t_ms);
        } else { D.link_err++; abort_link(); log_printf("dvdsp: BUSY reply bad: %s", D.why); }
    }
}
int dvdsp_state(void) { return D.state; }

/* ------------------------------------------------------------------ console */
static int u32arg(const char *a, uint32_t *v) { uint32_t x = 0; int n = 0; while (*a == ' ') a++; while (*a >= '0' && *a <= '9') { x = x * 10u + (uint32_t)(*a++ - '0'); n++; } *v = x; return n; }
static const char *word2(const char *a) { while (*a == ' ') a++; while (*a && *a != ' ') a++; while (*a == ' ') a++; return a; }
int dvdsp_console(const char *a, char *o, int cap)
{
    int n = 0;
    uint32_t v = 0;
    if (a[0] == 'o' && a[1] == 'n' && (!a[2] || a[2] == ' ')) {
        if (u32arg(a + 2, &v) && (v == 1 || v == 2 || v == 4 || v == 8 || v == 10)) D.rate = (int)v;
        { const char *q = a + 2; D.noverify = 0; for (; *q; q++) if (q[0] == 'n' && q[1] == 'o' && q[2] == 'v') D.noverify = 1; }
        n = dv_on(o, cap);
        {   /* kept for `dvdsp last`, and every line into the RAM log (`log`): the answer survives a console that missed it */
            int i = 0; const char *s = o;
            for (; o[i] && i < (int)sizeof last_on - 1; i++) last_on[i] = o[i];
            last_on[i] = 0;
            for (const char *q = o; ; q++) if (*q == 0 || *q == 0x0A) {
                char l[200]; int m = (int)(q - s) < (int)sizeof l - 1 ? (int)(q - s) : (int)sizeof l - 1;
                for (int j = 0; j < m; j++) l[j] = s[j];
                l[m] = 0;
                if (m) log_printf("dvdsp on: %s", l);
                if (!*q) break;
                s = q + 1;
            }
        }
        return n;
    }
    if (streq(a, "diag")) return dv_diag(o, cap);
    if (streq(a, "last")) return snprintf_(o, cap, "%s", last_on[0] ? last_on : "dvdsp: no `dvdsp on` since the start");
    if (streq(a, "off")) { if (D.state == DV_OFF) { hold_reset(); return snprintf_(o, cap, "dvdsp: off (C5517 held in reset)"); } stop("console", 0); return snprintf_(o, cap, "dvdsp: off: C5517 held in reset, RSPI0 off, FPGA buffer not serving"); }
    if (a[0] == 'r' && a[1] == 'a' && a[2] == 't' && a[3] == 'e') {
        if (!u32arg(a + 4, &v) || !(v == 1 || v == 2 || v == 4 || v == 8 || v == 10)) return snprintf_(o, cap, "usage: dvdsp rate 1|2|4|8|10 (Mbit/s; 8 = proven on the radio, 10 = 10.67 test only; 16 gave CRC errors in radio run 4)");
        D.rate = (int)v;
        if (D.state == DV_UP) link_setup();
        return snprintf_(o, cap, "dvdsp: link %d Mbit/s", D.rate);
    }
    if (!a[0] || streq(a, "status")) {
        n += snprintf_(o + n, cap - n, "dvdsp: %s; DRESDD %s, DSP_PD %d, RDY(DEMP) %d, REQ %d; link %d Mbit/s\n", st_name[D.state],
                       reset_held() ? "driven low" : "released", pin(7, P7_PD), rdy(), req(), D.rate);
        n += snprintf_(o + n, cap - n, "dvdsp: program '%s', clock mode %u (%s MHz); loads %u, boots %u (last %u ms), frames %u, CRC errors %u, link errors %u, aborts %u, retries %u, stale bytes in the last reply %u\n",
                       D.version[0] ? D.version : "-", D.clock, D.clock == 1 ? "98.304" : D.clock == 2 ? "122.8" : "?", D.loads, D.boots, D.boot_ms,
                       D.frames, D.crc_err, D.link_err, D.aborts, D.retries, D.stale);
        n += snprintf_(o + n, cap - n, "dvdsp: ping %u us; bench %u x %u bytes in %u us (%u bad), %u kB/s each way; busy %u done: %u cycles, %u MACs, %u ms, result %08x\n",
                       D.ping_us, D.bench_n, D.bench_bytes, D.bench_us, D.bench_bad, D.bench_us ? (uint32_t)((uint64_t)D.bench_n * D.bench_bytes * 1000u / D.bench_us) : 0u,
                       D.busy_done, D.busy_cycles, D.busy_macs, D.busy_t_ms, D.busy_res);
        if (D.state == DV_FAIL || D.why[0]) n += snprintf_(o + n, cap - n, "dvdsp: last problem: %s\n", D.why[0] ? D.why : "-");
        return n;
    }
    if (D.state == DV_BUSY) return snprintf_(o, cap, "dvdsp: BUSY still running (%u ms so far)", ms_now() - D.busy_t0);
    if (streq(a, "wake")) {
        if (D.state != DV_SLEEP) return snprintf_(o, cap, "dvdsp: not asleep");
        pd(1); us_wait(20); pd(0);
        if (!wait_pin(rdy, 1, 20)) return snprintf_(o, cap, "dvdsp: no RDY after the DSP_PD pulse");
        D.state = DV_UP;
        return snprintf_(o, cap, "dvdsp: awake (INT0), RDY high");
    }
    if (D.state != DV_UP) return snprintf_(o, cap, "dvdsp: %s (dvdsp on)", st_name[D.state]);
    if (streq(a, "ping")) {
        uint32_t t0 = rt_us_now();
        if (!hello()) return snprintf_(o, cap, "dvdsp: ping FAILED: %s", D.why);
        D.ping_us = rt_us_now() - t0;
        return snprintf_(o, cap, "dvdsp: '%s' answered in %u us; DSP timer %u ticks (SYSCLK / 2), frames %u", D.version, D.ping_us, le32(pay + 28), le32(pay + 32));
    }
    if (a[0] == 'b' && a[1] == 'e' && a[2] == 'n' && a[3] == 'c' && a[4] == 'h') {
        uint32_t len = 4096, cnt = 4, bad = 0, t0, x = 0x705u;
        if (u32arg(a + 5, &v) && v >= 1 && v <= DV_MAXPAY) len = v;
        if (u32arg(word2(a + 5), &v) && v >= 1 && v <= 1000) cnt = v;
        t0 = rt_us_now();
        for (uint32_t r = 0; r < cnt; r++) {
            static uint8_t tx_p[DV_MAXPAY];
            for (uint32_t i = 0; i < len; i++) { x = x * 1103515245u + 12345u; tx_p[i] = (uint8_t)(x >> 16); }
            int k = call(T_ECHO, tx_p, len, pay, 50);
            if (k != (int)len) { bad++; continue; }
            for (uint32_t i = 0; i < len; i++) if (pay[i] != tx_p[i]) { bad++; break; }
            wdt_feed();
        }
        D.bench_us = rt_us_now() - t0; D.bench_n = cnt; D.bench_bytes = len; D.bench_bad = bad;
        return snprintf_(o, cap, "dvdsp: bench %u echoes of %u bytes: %u bad, %u us, %u kB/s each way (%u kB/s on the wire both ways), link %d Mbit/s",
                         cnt, len, bad, D.bench_us, (uint32_t)((uint64_t)cnt * len * 1000u / (D.bench_us ? D.bench_us : 1u)),
                         (uint32_t)((uint64_t)cnt * (2u * len + 14u) * 1000u / (D.bench_us ? D.bench_us : 1u)), D.rate);
    }
    if (a[0] == 'b' && a[1] == 'u' && a[2] == 's' && a[3] == 'y') {
        uint32_t ms, cyc, k = 60000u, nn;
        uint8_t p[4];
        if (!u32arg(a + 4, &ms) || !ms || ms > 20000u) return snprintf_(o, cap, "usage: dvdsp busy <ms 1..20000> (MAC loop; the reply is collected by the main loop: dvdsp status)");
        cyc = ms * (D.clock == 1 ? 98304u : 122800u);
        nn = (cyc + k - 1u) / k; if (nn > 65535u) nn = 65535u;
        if (cyc < k) { k = cyc; nn = 1; }
        p[0] = (uint8_t)nn; p[1] = (uint8_t)(nn >> 8); p[2] = (uint8_t)k; p[3] = (uint8_t)(k >> 8);
        if (!send_req(T_BUSY, p, 4)) { D.link_err++; abort_link(); return snprintf_(o, cap, "dvdsp: busy FAILED: %s", D.why); }
        D.busy_macs = nn * k; D.busy_t0 = ms_now(); D.busy_ms = ms; D.state = DV_BUSY;
        return snprintf_(o, cap, "dvdsp: BUSY started: %u x %u MACs (~%u ms at %s MHz); dvdsp status for the result", nn, k, ms, D.clock == 1 ? "98.304" : "122.8");
    }
    if (streq(a, "sleep")) {
        if (call(T_SLEEP, 0, 0, pay, 50) < 0) return snprintf_(o, cap, "dvdsp: sleep FAILED: %s", D.why);
        D.state = DV_SLEEP;
        return snprintf_(o, cap, "dvdsp: asleep: IDLE (CPU + ports idle, peripheral clocks gated); dvdsp wake = DSP_PD pulse (INT0)");
    }
    if (a[0] == 'c' && a[1] == 'l' && a[2] == 'o' && a[3] == 'c' && a[4] == 'k') {
        uint8_t p[2];
        if (!u32arg(a + 5, &v) || (v != 98 && v != 122)) return snprintf_(o, cap, "usage: dvdsp clock 98|122 (MHz: PLL 12.288 MHz / 3 x 48 / 2, or ICOM's 122.8 MHz)");
        p[0] = v == 98 ? 1 : 2; p[1] = 0;
        if (call(T_CLOCK, p, 2, pay, 50) < 2) return snprintf_(o, cap, "dvdsp: clock FAILED: %s", D.why);
        D.clock = pay[0];
        return snprintf_(o, cap, "dvdsp: SYSCLK %s MHz", D.clock == 1 ? "98.304" : "122.8");
    }
    return snprintf_(o, cap, "usage: dvdsp on [Mbit/s] [noverify] | last | off | diag | status | ping | bench [bytes] [n] | busy <ms> | sleep | wake | clock 98|122 | rate 1|2|4|8|10");
}
