/* open705 module DV-DSP - the host side of the link to IC602 (TMS320C5517, ICOM's D-STAR program from IC553
 * region 0): bring-up, the framed RSPI0 link, every request stock sends and every frame stock takes.
 * The vocoder, the GMSK modem, header FEC and slow-data scrambling on the air stay inside ICOM's DSP image;
 * nothing of it is reimplemented here. Protocol table, sources and confidence: main/diag/M_DVDSP.md.
 *
 * Stock functions this follows:
 *   FUN_2011d328  C5517 start: boot select 3 (RSPI3 word 02 00 00 30), P4_8 to input (R631 releases RESET),
 *                 DSP_PD low, then FUN_201fb8e8: wait for the version frame, else request 00 and wait again
 *   FUN_20200368  RSPI0 set-up (main/probes/dsp_boot/main.c rspi0_setup, repeated here: that file is a probe main)
 *   FUN_20201f4c  request scheduler: one frame [LEN][type][payload][FF], LEN = payload + 2
 *   FUN_201ffa44  while DSP_REQ is high: single FF bytes until a byte that is not FF (= LEN), then the rest
 *   FUN_201ffc0c  frame classifier, FUN_201ffe0c length check, FUN_20202128 dispatcher
 * Bring-up and shut-down around the rail are those of main/diag/t_dsp.c (dsp_begin / dsp_quiet / dsp_end), repeated
 * because they are static there. The IF-DSP stays in reset: nothing here needs it (see M_DVDSP.md, open questions).
 *
 * Never: a control block with a transmit bit outside terminal mode unless `tx-arm` was typed (dv_ctl_allowed);
 * SCTXS, TRAS, ESTA, RESL, DMSTB, DPSTB are not touched; no IC553 opcode other than READ; nothing to the
 * IF-DSP except the boot-select word; nothing to the sub-CPU. */
#include "diag.h"
#include "probe.h"
#include "rails.h"
#pragma GCC diagnostic ignored "-Wunused-function"
#include "../probes/dsp_common/dspfpga.h"
#include "m_dvdsp.h"

#define P3_DSP_DEMP B(7)
struct dv_state dv;
int dv_verbose;

static const uint8_t pibc_port[5] = { 1, 2, 3, 4, 7 };
static uint16_t pibc_was[5];
static int dv_is_open;
/* receive parser: frames may start under a request and run over several transfers */
static uint8_t rxb[48]; static int rx_len, rx_n;

static void dvlog(const char *fmt, ...)
{
    char b[164]; va_list ap;
    va_start(ap, fmt); vsnprintf_(b, 160, fmt, ap); va_end(ap);
    if (dv_verbose) dprintf("dv: %s", b); else log_printf("dv: %s", b);
}
static int hexs(char *s, int cap, const uint8_t *p, int n)
{
    int k = 0;
    for (int i = 0; i < n && k + 3 < cap; i++) k += snprintf_(s + k, cap - k, "%02x ", p[i]);
    if (k) s[--k] = 0; else s[0] = 0;
    return k;
}

/* ---- D-STAR helpers (JARL STD 6.0a: P_FCS p.28 / Ap2.1, scrambler Ap1.1; values as in qemu dstar.c) ---- */
uint16_t dv_crc(const uint8_t *p, int n)
{
    uint16_t c = 0xFFFF;
    while (n--) { c ^= *p++; for (int i = 0; i < 8; i++) c = (c & 1) ? (uint16_t)((c >> 1) ^ 0x8408) : (uint16_t)(c >> 1); }
    return (uint16_t)~c;
}
static void fld(uint8_t *d, const char *s, int n) { int i = 0; for (; s && s[i] && i < n; i++) d[i] = (uint8_t)s[i]; for (; i < n; i++) d[i] = ' '; }
void dv_header(uint8_t *h, uint8_t f1, const char *rpt2, const char *rpt1, const char *ur, const char *my, const char *sfx)
{
    h[0] = f1; h[1] = 0; h[2] = 0;
    fld(h + 3, rpt2, 8); fld(h + 11, rpt1, 8); fld(h + 19, ur, 8); fld(h + 27, my, 8); fld(h + 35, sfx, 4);
}
int dv_header_ok(const uint8_t *h) { uint16_t c = dv_crc(h, DV_HDR); return h[39] == (c & 0xFF) && h[40] == (c >> 8); }
void dv_scramble3(uint8_t *d, const uint8_t *s) { d[0] = s[0] ^ 0x70; d[1] = s[1] ^ 0x4F; d[2] = s[2] ^ 0x93; }
void dv_field(char *o, const uint8_t *f, int n)
{
    int k = n;
    while (k && (f[k - 1] == ' ' || !f[k - 1])) k--;
    for (int i = 0; i < k; i++) o[i] = (f[i] >= 0x20 && f[i] < 0x7F) ? (char)f[i] : '.';
    o[k] = 0;
}
/* the slow-data blocks as stock's FUN_20205698 reads them: 4n = message characters 5n..5n+4, 3n = n data bytes */
int dv_message(char *out)
{
    int got = 0;
    for (int i = 0; i < 20; i++) out[i] = ' ';
    out[20] = 0;
    for (int i = 0; i < dv.n_slow && i < DV_SLOW_MAX; i++) {
        const uint8_t *b = dv.slow[i];
        if ((b[0] & 0xFC) != 0x40) continue;
        for (int k = 0; k < 5; k++) out[5 * (b[0] & 3) + k] = (b[1 + k] >= 0x20 && b[1 + k] < 0x7F) ? (char)b[1 + k] : '.';
        got |= 1 << (b[0] & 3);
    }
    return got;                                     /* bit n = block 4n seen; 0x0F = complete */
}
int dv_data(uint8_t *out, int cap)
{
    int n = 0;
    for (int i = 0; i < dv.n_slow && i < DV_SLOW_MAX; i++) {
        const uint8_t *b = dv.slow[i];
        if ((b[0] & 0xF0) != 0x30) continue;
        for (int k = 0; k < (b[0] & 0x0F) && k < 5 && n < cap; k++) out[n++] = b[1 + k];
    }
    return n;
}

/* ---- frames from the DSP ---- */
static int frame_len(uint8_t type)                  /* payload length stock accepts (FUN_201ffe0c; the DSP's own table at word fe89) */
{
    switch (type) {
    case DVF_VERSION: return 20; case DVF_STATUS: return 2; case DVF_RXHDR: return 42; case DVF_06: return 2;
    case DVF_SLOW: return 7; case DVF_09: return 3; case DVF_EOT: return 2; case DVF_41: return 6; case DVF_VOICE: return 14;
    case DVF_ACK71: return 1; case DVF_R73: return 1; case DVF_OWNHDR: return 42; case DVF_ACK78: return 1;
    }
    return -1;
}
static void frame(uint8_t type, const uint8_t *p, int n)
{
    char s[150]; int want = frame_len(type);
    dv.n_frames++;
    if (dv_verbose || (type != DVF_SLOW && type != DVF_VOICE && type != DVF_ACK71)) { hexs(s, sizeof s, p, n); dvlog("<- %02x %s", type, s); }
    if (want < 0) { dv.n_unknown++; dv.last_unknown = type; return; }
    if (want != n) { dv.n_badlen++; return; }
    switch (type) {
    case DVF_VERSION:
        memcpy(dv.ver_shown, p, 8); dv.ver_shown[8] = 0; memcpy(dv.ver_tag, p + 8, 8); dv.ver_tag[8] = 0;
        memcpy(dv.ver_flags, p + 16, 4); dv.alive = 1; dv.n_ver++; break;
    case DVF_STATUS: dv.status[0] = p[0]; dv.status[1] = p[1]; dv.n_status++; if (p[0] & DVS_SYNC) dv.n_sync++; break;
    case DVF_RXHDR:  memcpy(dv.rxhdr, p, 42); dv.n_rxhdr++; break;
    case DVF_OWNHDR: memcpy(dv.ownhdr, p, 42); dv.n_ownhdr++; break;
    case DVF_SLOW:   if (dv.n_slow < DV_SLOW_MAX) memcpy(dv.slow[dv.n_slow], p, 7); dv.n_slow++; break;
    case DVF_VOICE:  if (dv.n_rec < DV_REC_MAX) memcpy(dv.rec[dv.n_rec], p, 14); dv.n_rec++; break;
    case DVF_EOT:    dv.eot[0] = p[0]; dv.eot[1] = p[1]; dv.n_eot++; break;
    case DVF_06:     memcpy(dv.b06, p, 2); dv.n_06++; break;
    case DVF_09:     memcpy(dv.b09, p, 3); dv.n_09++; break;
    case DVF_41:     memcpy(dv.b41, p, 6); dv.n_41++; break;
    case DVF_ACK71:  if (dv.n_ack71 && p[0] != (uint8_t)(dv.ack71 + 1)) dv.ack_miss++; dv.ack71 = p[0]; dv.n_ack71++; break;
    case DVF_ACK78:  dv.ack78 = p[0]; dv.n_ack78++; break;
    case DVF_R73:    dv.r73 = p[0]; dv.n_r73++; break;
    }
}
static void rx_byte(uint8_t b)
{
    if (!rx_len) {
        if (b == 0xFF) return;                      /* idle line */
        if (b < 2 || b > 0x2D) {
            /* radio 2026-12-07: every boot of the DV-DSP puts one stray byte on the line before its version frame.
             * Up to 2 such bytes before the first good frame are noted, not counted as framing errors. */
            if (!dv.n_frames && dv.n_boot < 2) { dv.n_boot++; dv.boot_byte = b; } else dv.n_bad++;
            return;
        }
        rx_len = b; rx_n = 0; return;
    }
    rxb[rx_n++] = b;                                /* type, payload, FF: rx_len bytes after LEN */
    if (rx_n < rx_len) return;
    if (rxb[rx_len - 1] == 0xFF) frame(rxb[0], rxb + 1, rx_len - 2); else dv.n_bad++;
    rx_len = 0;
}

/* ---- RSPI0 (stock FUN_20200368, polled) ---- */
static void rspi0_setup(void)
{
    rmw16(GPIO_PBDC(2), 0xF000, 0); rmw16(GPIO_PFC(2), 0, 0xF000);
    rmw16(GPIO_PFCE(2), 0xF000, 0); rmw16(GPIO_PFCAE(2), 0xF000, 0);    /* alternative 2 = RSPCK0 / SSL00 / MOSI0 / MISO0 */
    rmw16(GPIO_PIPC(2), 0, 0xF000); rmw16(GPIO_PMC(2), 0, 0xF000);
    REG8(STBCR10) &= (uint8_t)~B(7); (void)REG8(STBCR10);
    SPCR(RSPI0) = 0; SPCR(RSPI0) = 0x08; SPPCR(RSPI0) = 0x20; SPBR(RSPI0) = 3; SPDCR(RSPI0) = 0x20;
    SPCKD(RSPI0) = 0; SSLND(RSPI0) = 0; SPND(RSPI0) = 0; SPSCR(RSPI0) = 0;
    SPCMD0(RSPI0) = 0xE78C; SPSCR(RSPI0) = 0;
    SPBFCR(RSPI0) = 0xF0; SPBFCR(RSPI0) = 0x30; SSLP(RSPI0) = 0;
    SPCR(RSPI0) = 0x08;
}
static int rspi0_xfer(const uint8_t *tx, int n)     /* one SSL assertion; every byte read goes to the frame parser */
{
    int i = 0;
    SPCR(RSPI0) = 0x48;
    while (i < n) {
        int k = n - i > 8 ? 8 : n - i;
        for (int j = 0; j < k; j++) SPDR8(RSPI0) = tx ? tx[i + j] : 0xFF;
        if (!df_wait_rx(RSPI0, (uint32_t)k)) { SPCR(RSPI0) = 0x08; return 0; }
        for (int j = 0; j < k; j++) rx_byte(SPDR8(RSPI0));
        i += k;
    }
    SPCR(RSPI0) = 0x08;
    return 1;
}
int dv_req(void)  { return (int)pin(3, P3_DSP_REQ); }
int dv_demp(void) { return (int)pin(3, P3_DSP_DEMP); }
void dv_pd(int level) { psr(7, P7_DSP_PD, level ? P7_DSP_PD : 0); dvlog("DSP_PD %d", level ? 1 : 0); }

void dv_poll(void)
{
    if (!dv_is_open) return;
    for (int i = 0; i < 64; i++) {
        if (rx_len) { if (!rspi0_xfer(0, rx_len - rx_n)) return; continue; }
        if (!dv_req()) return;
        for (int k = 0; k < 10 && !rx_len; k++) if (!rspi0_xfer(0, 1)) return;     /* stock: up to 10 single FF bytes */
        if (!rx_len) return;                        /* REQ high but only FF: try again at the next poll */
    }
}
void dv_idle(uint32_t ms)
{
    uint32_t t0 = pr_ms();
    do { dv_poll(); bg_poll(); pr_delay_us(200); } while (pr_ms() - t0 < ms && !test_expired());
}
int dv_wait(const uint16_t *counter, uint16_t at_least, uint32_t ms)
{
    uint32_t t0 = pr_ms();
    for (;;) {
        dv_poll();
        if (*counter >= at_least) return 1;
        if (pr_ms() - t0 >= ms || test_expired()) return 0;
        bg_poll(); pr_delay_us(100);
    }
}

int dv_ctl_allowed(const uint8_t *p)
{
    if (!(p[0] & (DVC0_TX | DVC0_PTT))) return 1;
    return (p[3] & DVC3_TERMINAL) || tx_armed;      /* terminal mode: stock does not key the transmitter (voice goes to the gateway) */
}
int dv_send(uint8_t type, const uint8_t *p, int n)
{
    uint8_t f[48]; char s[150];
    if (!dv_is_open || n < 0 || n > 0x2B) return -1;
    if (type == DVQ_CTL && (n != 6 || !dv_ctl_allowed(p))) {
        dv.n_refused++; dvlog("REFUSED: control block with a transmit bit outside terminal mode (tx-arm not given)");
        return -1;
    }
    f[0] = (uint8_t)(n + 2); f[1] = type;
    for (int i = 0; i < n; i++) f[2 + i] = p[i];
    f[2 + n] = 0xFF;
    dv_poll();                                      /* (a frame in progress is finished first: requests are not interleaved) */
    if (dv_verbose || (type != DVQ_NETVOICE && type != DVQ_TXSLOW)) { hexs(s, sizeof s, p, n); dvlog("-> %02x %s", type, s); }
    if (!rspi0_xfer(f, n + 3)) return 0;
    if (type == DVQ_CTL) memcpy(dv.ctl, p, 6);
    dv.n_sent++;
    return 1;
}
int dv_ctl(uint8_t b0, uint8_t b1, uint8_t b2, uint8_t b3, uint8_t b4, uint8_t b5)
{
    uint8_t p[6] = { b0, b1, b2, b3, b4, b5 };
    return dv_send(DVQ_CTL, p, 6);
}
int dv_cfg_stock(void)                              /* replicated from stock (sent on entering DV; meaning not known) */
{
    static const uint8_t c30[16] = { 0x60, 0x00, 0x00, 0x00, 0x2A, 0xF8, 0x00, 0x0A, 0x00, 0x50, 0x00, 0x50, 0x00, 0x00, 0x00, 0x01 };
    static const uint8_t c31[10] = { 0x02, 0x78, 0x00, 0x01, 0x00, 0x03, 0x00, 0x05, 0x00, 0x02 };
    if (dv_send(DVQ_CFG30, c30, 16) != 1) return 0;
    dv_idle(2);
    return dv_send(DVQ_CFG31, c31, 10) == 1;
}
int dv_ident(void)
{
    uint8_t z = 0; uint16_t n = dv.n_ver;
    if (dv_send(DVQ_IDENT, &z, 1) != 1) return 0;
    return dv_wait(&dv.n_ver, (uint16_t)(n + 1), 2000);
}

/* ---- bring-up / shut-down (as main/diag/t_dsp.c) ---- */
static void quiet(void)
{
    df_rspi_off(RSPI4); df_rspi_off(RSPI3); df_rspi_off(RSPI0);
    psr(2, P2_RBT_CFG, 0);
    psr(7, P7_DRESD | P7_DSP_PD, 0);
    psr(4, P4_DRESDD, 0); rmw16(GPIO_PM(4), P4_DRESDD, 0);          /* C5517 reset driven low again */
    rmw16(GPIO_PM(4), 0, 0xFu);
}
void dv_close(void)
{
    dv_is_open = 0;
    quiet();
    pr_delay_us(1000);
    for (int i = 0; i < 5; i++) REG16(GPIO_PIBC(pibc_port[i])) = pibc_was[i];
}
int dv_open(const char **why)
{
    static char msg[90];
    struct df_cfg cfg; uint8_t h[16];
    *why = msg; msg[0] = 0;
    memset(&dv, 0, sizeof dv); rx_len = rx_n = 0;
    if (!rails_pwrs_is_on()) { *why = "PWRS is not on"; return 1; }
    quiet();
    for (int i = 0; i < 5; i++) pibc_was[i] = REG16(GPIO_PIBC(pibc_port[i]));
    df_port_in(2, DF_P2_IN, 1); df_port_in(3, DF_P3_IN | P3_DSP_DEMP, 1); df_port_in(4, DF_P4_IN, 1); df_port_in(7, DF_P7_IN, 1);
    rmw16(GPIO_PIBC(1), 0, P1_SCEN);
    pr_delay_ms(30);
    for (int i = 0; i < 16; i++) h[i] = 0xFF;
    df_flash_stuck = 1; df_flash_read(0, h, 16, 0, 0);
    if (df_flash_stuck) { *why = "RSPI4 stopped shifting while reading IC553"; goto bad; }
    if (h[0] != 0x09 || h[1] != 0xAA) { snprintf_(msg, sizeof msg, "IC553 000000 reads %02x%02x, not the C5517 boot table 09aa", h[0], h[1]); goto bad; }
#ifndef ICOM_CODE
    snprintf_(msg, sizeof msg, "ICOM's FPGA / DV program in IC553: ICOM code is not run by this image (owner's rule)"); goto bad;
#endif
    if (!df_fpga_config_flash(&cfg)) { snprintf_(msg, sizeof msg, "FPGA not configured (%u bytes, nSTATUS %u)", cfg.clocked, pin(2, P2_RBT_ST)); goto bad; }
    df_rspi3_setup();
    if (!df_mux(3, 0)) { *why = "RSPI3 does not shift (boot select 3)"; goto bad; }
    pr_delay_us(1000);
    rmw16(GPIO_PIBC(4), 0, P4_DRESDD);
    rmw16(GPIO_PM(4), 0, P4_DRESDD);                /* stock PMSR4 = 0x01000100: input, R631 releases the reset */
    psr(7, P7_DSP_PD, 0);
    rspi0_setup();
    dv_is_open = 1;
    dvlog("boot select 3, DRESDD released (reads %u), DSP_PD low", pin(4, P4_DRESDD));
    if (!dv_wait(&dv.n_ver, 1, 2000)) {             /* stock: the DSP announces itself; if not, ask once */
        if (test_expired()) { *why = "time over"; goto bad; }
        dvlog("no version frame within 2 s (DSP_REQ=%u): identify request", dv_req());
        if (!dv_ident()) { snprintf_(msg, sizeof msg, "no version frame (DSP_REQ=%u, %u bad bytes)", dv_req(), dv.n_bad); goto bad; }
    }
    dv_idle(5);                                     /* the status frame that follows the version */
    return 0;
bad:
    dv_close();
    return 1;
}
