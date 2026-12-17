/* open705 diagnostic firmware - group tx: transmit-side tests. Never part of `run all`; the runner and
 * the console refuse them unless `tx-arm I-AM-ON-A-DUMMY-LOAD-OR-EMULATOR` was typed (fw.c, main.c).
 *
 * Only what the notes document is done; where they stop, the test stops and says so in its result.
 * Sources: docs/HW_INVENTORY.md section 4 (sub-CPU protocol, TXS conditions), 705-qemu
 * docs/research/tx_jacks.md 1.2 / 1.4 / 2 / 4, vu_tx.md 2 (sequencer, FUN_2012269c), pin_map.md 6
 * (stock frames at TX start), docs/RX_CONTROL.md 5.2 (RESL / DAC select order), DSP_FPGA_BOOT.md 4.
 *
 * The stock key-up, and how far each step is documented:
 *   a  sub-CPU in mode 0 (FB A1 A1 FE), command byte 0x0D = 03 (PLL init + identity)   documented [RE]
 *   b  RF/PA chains zeroed with RESL low, RESL high, DMSTB / DPSTB high at once,
 *      all 16 DAC channels = 0 (FUN_2011f254, FUN_2011f58c, FUN_2011f398)              documented [RE, M]
 *   c  TX request to the sub-CPU: FC 02 04 00 00 00 <5 BCD frequency bytes> 01 FE,
 *      then FC 02 06 FE (TX LED)                              documented (frames captured at 145 MHz)
 *   d  TX enable byte, command offset 0x1A, non-zero            the BYTE is documented (sub-CPU routine
 *      0x080035AC reads it); the stock FRAME that writes it was never captured ("no frame for
 *      cmd+0x1a in the window"). Sent here as FC 1A 01 FE - an assumption, named in the txreq result.
 *   e  sequencer: RXS low (state 1), >= 7 ticks of 500 us, one-shot of 0x20 MTU2 counts,
 *      PSR3 then PSR4: SCTXS high (state 2)                                             documented [RE]
 *   f  TRAS (SEND jack output, keys external amplifiers)       NOT documented (driver not traced) - never driven
 *   g  RF chain to transmit (HFTXFS, pre-amplifier off)         NOT documented (no frame bytes)
 *   h  HTX set coil of the PA chain                             NOT documented (coil time unclear) - and on
 *                                                              the inventory's "never" list
 *   i  bias FIDV / DIDV, drive POCV / DRIV                      values come from calibration data; only the
 *                                                              10 W pair is in the notes. Left at 0.
 *   j  IF-DSP carrier (control word 00 bits 21 / 23)            NOT available: this image does not run the
 *                                                              IF-DSP, and no word sequence for transmit is documented
 * So `txcarrier` ends after step e: the sub-CPU is asked for TXS with every DAC at zero, the T/R relay
 * in receive and no RF source. No carrier is produced. That is the limit of the notes, not a choice.
 * Un-key: the stock frames for un-key were not captured. tx_all_off() uses frames of the same shape
 * with all TX state zero, then FB A4 A4 FE.
 *
 * tx_all_off() is the one way out, on every path (return, failure, time limit, Ctrl-C, CPU fault).
 * It may be called at any time, also when no tx test ran: then it only writes SCTXS / TRAS / RESL
 * low into their output latches and makes DMSTB / DPSTB inputs, which is what they already are.
 * The runner's fault path (fault_c -> safe_state() in fw.c) cannot be edited from here, so every test
 * body runs under tx_guard(), which puts its own recovery point in front of the runner's: a fault
 * lands here first, tx_all_off() runs, then the fault goes on to the runner unchanged. */
#include "diag.h"
#include "subcpu.h"
#include "rails.h"
#include "rf_bus.h"
#include "sub_diag.h"
#include "m_tx.h"

#define B_SCTXS 0x0200u                 /* P4_9 */
#define B_TRAS  0x0001u                 /* P5_0 */
#define B_RX    0xE000u                 /* P3_13 RXS, P3_14 VRXS, P3_15 URXS */
#define B_RXS   0x2000u
#define B_RESL  0x0040u                 /* P10_6 */
#define B_DMSTB 0x0008u                 /* P6_3 */
#define B_DPSTB 0x0040u                 /* P6_6 */
#define B_DSTB  (B_DMSTB | B_DPSTB)
#define B_BUS   0x0027u                 /* MDAT, MCK, RFSTB, PASTB */
#define BL_LEVEL 60                     /* the level ui.c and subbl leave */
#define THML_LO 7u                      /* stock TX-inhibit window of the PA thermistor value (tx_jacks.md 1.1) */
#define THML_HI 982u

enum { D_SUB = 1, D_PINS = 2, D_DAC = 4 };
enum { OFF_E_SUB = 1, OFF_E_DAC = 2 };
static uint8_t tx_running, tx_dirty, in_off;
int tx_off_err;                         /* what the last tx_all_off() could not do (OFF_E_*) */
static int tx_off_sub;                  /* its sub-CPU link error */
static uint8_t rep[SUB_REPLY];
static char ident[13];

/* ---- frames (the ONLY transmit-side frames this image can send) ---- */
static const uint8_t F_A1[]   = { 0xFB, 0xA1, 0xA1, 0xFE };                       /* mode 0 */
static const uint8_t F_PLL[]  = { 0xFC, 0x0D, 0x03, 0xFE };                       /* stock value of byte 0x0D (FUN_201211b4: |= 3) */
static const uint8_t F_PLL0[] = { 0xFC, 0x0D, 0x00, 0xFE };
static const uint8_t F_TXON[] = { 0xFC, 0x02, 0x04, 0x00, 0x00, 0x00, 0x00, 0x14, 0x10, 0x00, 0x00, 0x01, 0xFE };   /* 14.100 MHz, TX request bit 0 */
static const uint8_t F_LED[]  = { 0xFC, 0x02, 0x06, 0xFE };                       /* byte 2: TX LED + TEMP_PWS */
static const uint8_t F_EN[]   = { 0xFC, 0x1A, 0x01, 0xFE };                       /* TX enable byte: frame assumed (see d above) */
static const uint8_t F_EN0[]  = { 0xFC, 0x1A, 0x00, 0xFE };
static const uint8_t F_ZERO[] = { 0xFC, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFE };   /* bytes 2..0x0B = 0: LED, flags, frequency, TX bits */
static const struct { const uint8_t *f; uint8_t n; } tx_frames[] = {
    { F_A1, sizeof F_A1 }, { F_PLL, sizeof F_PLL }, { F_PLL0, sizeof F_PLL0 }, { F_TXON, sizeof F_TXON },
    { F_LED, sizeof F_LED }, { F_EN, sizeof F_EN }, { F_EN0, sizeof F_EN0 }, { F_ZERO, sizeof F_ZERO },
};

/* allow-list hook of main/drivers/subcpu.c: a transmit-side frame passes only while a tx test is running
 * (tx_running: set at test entry, cleared at the end of tx_all_off()) AND the console armed it */
int diag_tx_frame_ok(const uint8_t *f, int n)
{
    if (m_tx_frame_ok(f, n)) return 1;                      /* frames of the transmit module (m_tx.c), armed + active only */
    if (!tx_running || !tx_armed) return 0;
    if (f[0] == 0xFD) return n >= 3 && f[1] >= SD_TX_ARM && f[1] <= SD_TX_OFF;     /* open sub firmware: TX_ARM / TX_KEY / TX_OFF (test txgate) */
    for (unsigned i = 0; i < sizeof tx_frames / sizeof tx_frames[0]; i++) {
        int k = 0;
        if (n != tx_frames[i].n) continue;
        while (k < n && f[k] == tx_frames[i].f[k]) k++;
        if (k == n) return 1;
    }
    return 0;
}

/* ---- DACs: the only word this image can send is "channel = 0" ---- */
static int dac_zero(uint16_t cs, int ch)                    /* ch 1..8 = address; 12 bits: A0..A3, then D7..D0 = 0 */
{
    uint8_t w[2] = { (uint8_t)(ch & 0x0F), 0 };
    int r;
    REG32(GPIO_PSR(6)) = (uint32_t)cs << 16;                /* chip select low */
    delay_us(2);
    r = rfb_bits(w, 12);
    REG32(GPIO_PSR(6)) = ((uint32_t)cs << 16) | cs;         /* high: the word is taken */
    delay_us(2);
    return r;
}
static int dac_zero_all(void)                               /* stock FUN_2011f398: all 16 channels to 0 */
{
    int r = RFB_OK;
    for (int ch = 1; ch <= 8; ch++) {
        if (dac_zero(B_DMSTB, ch) != RFB_OK) r = RFB_E_LINE;
        if (dac_zero(B_DPSTB, ch) != RFB_OK) r = RFB_E_LINE;
    }
    return r;
}

/* ---- the way out ---- */
void tx_all_off(void)
{
    int r = SUB_OK, r2;
    REG32(GPIO_PSR(4)) = (uint32_t)B_SCTXS << 16;           /* SCTXS low: no TX request - first, always */
    REG32(GPIO_PSR(5)) = (uint32_t)B_TRAS << 16;            /* TRAS low */
    if (in_off || (!tx_running && !tx_dirty)) {             /* nothing of ours is on, or we were interrupted in here: the pins only */
        REG32(GPIO_PSR(10)) = (uint32_t)B_RESL << 16;
        REG16(GPIO_PM(6)) = REG16(GPIO_PM(6)) | B_DSTB;
        return;
    }
    in_off = 1;
    tx_off_err = 0; tx_off_sub = SUB_OK;
    /* DACs to zero by words while they still listen (stock un-key leaves DRIV at 0), then RESL low =
     * both DACs in reset and both chains' outputs off, then the selects released */
    if ((tx_dirty & D_DAC) && rails_pwrs_is_on() && (REG16(GPIO_P(10)) & B_RESL) && !(REG16(GPIO_PM(6)) & B_DSTB)) {
        if (dac_zero_all() != RFB_OK) tx_off_err |= OFF_E_DAC;
    }
    REG32(GPIO_PSR(10)) = (uint32_t)B_RESL << 16;
    REG16(GPIO_PM(6)) = REG16(GPIO_PM(6)) | B_DSTB;
    REG32(GPIO_PSR(6)) = (uint32_t)B_DSTB << 16;
    rfb_close();
    REG32(GPIO_PSR(3)) = (uint32_t)B_RX << 16;              /* RXS / VRXS / URXS low: the idle set */
    /* sub-CPU: TX state out of the command struct, then mode 2. A4 is sent even if a clearing frame failed. */
    if (tx_dirty & D_SUB) {
        int r0 = SUB_OK;
        if (sub_fw_open == 1) {                             /* open sub firmware: gates off by its own command (FD 22) first */
            uint8_t d[4], st;
            r0 = sub_diag(SD_TX_OFF, 0, 0, d, sizeof d, &st, 200);
            if (r0 >= 0 || r0 == SUB_E_NOREQ) r0 = SUB_OK;  /* sent; FB A4 below drops the gates as well */
        }
        r = sub_tx(F_ZERO, sizeof F_ZERO);
        if (r == SUB_OK) r = sub_tx(F_EN0, sizeof F_EN0);
        if (r == SUB_OK) r = sub_tx(F_PLL0, sizeof F_PLL0);
        if (r == SUB_OK) r = r0;
        r2 = sub_wake();
        if (r2 == SUB_OK) sub_backlight(BL_LEVEL);          /* whether mode 0 -> 2 keeps the level is not known: say it again */
        if (r != SUB_OK || r2 != SUB_OK) {
            tx_off_err |= OFF_E_SUB; tx_off_sub = r != SUB_OK ? r : r2;
            log_printf("tx_all_off: sub-CPU frames NOT confirmed (clear: %s; FB A4: %s). SCTXS is low: no TXS without it. Power-cycle the radio.", sub_err(r), sub_err(r2));
        }
    }
    log_printf("tx_all_off: SCTXS low, TRAS low, RESL low, DAC selects released, RXS low%s%s", (tx_dirty & D_SUB) ? ", sub-CPU cleared + mode 2" : "",
               tx_off_err ? " - WITH ERRORS" : "");
    tx_running = 0; tx_dirty = 0; in_off = 0;
}

/* everything reads off? -> 0, else the reason in c */
static int off_check(struct tctx *c)
{
    uint16_t pin;
    REG16(GPIO_PBDC(4)) = REG16(GPIO_PBDC(4)) | B_SCTXS;
    delay_us(5);
    pin = REG16(GPIO_PPR(4)) & B_SCTXS;
    REG16(GPIO_PBDC(4)) = REG16(GPIO_PBDC(4)) & (uint16_t)~B_SCTXS;
    if (pin || (REG16(GPIO_P(4)) & B_SCTXS)) { t_fail(c, "un-key: SCTXS (P4_9) still reads high (pin %d latch %d)", pin != 0, (REG16(GPIO_P(4)) & B_SCTXS) != 0); return -1; }
    if (REG16(GPIO_P(5)) & B_TRAS) { t_fail(c, "un-key: TRAS (P5_0) latch is high"); return -1; }
    if (REG16(GPIO_P(10)) & B_RESL) { t_fail(c, "un-key: RESL (P10_6) latch is high"); return -1; }
    if ((REG16(GPIO_PM(6)) & B_DSTB) != B_DSTB) { t_fail(c, "un-key: DMSTB / DPSTB still driven (PM6 %04x)", REG16(GPIO_PM(6))); return -1; }
    if (tx_off_err & OFF_E_SUB) { t_fail(c, "un-key frames failed (SCTXS is low): %s", sub_err(tx_off_sub)); return -1; }
    if (tx_off_err & OFF_E_DAC) { t_fail(c, "un-key: DAC zero words failed, RESL low = DACs in reset; %s", rfb_error()); return -1; }
    return 0;
}

/* run a test body with tx_all_off() guaranteed afterwards, also after a CPU fault inside it */
static int tx_guard(struct tctx *c, int (*body)(struct tctx *))
{
    static uint32_t outer[12];
    volatile int st = T_FAIL;
    int k;
    memcpy(outer, test_jb, sizeof outer);
    tx_running = 1;
    k = svc_setjmp(test_jb);
    if (k != 0) {                                           /* fault_c came here: safe_state() has dropped the rails already */
        memcpy(test_jb, outer, sizeof outer);
        test_jb_armed = 1;                                  /* a second fault in here goes straight to the runner */
        tx_all_off();
        test_jb_armed = 0;
        svc_longjmp(test_jb, k);                            /* on to the runner, which reports the fault */
    }
    st = body(c);
    memcpy(test_jb, outer, sizeof outer);
    tx_all_off();
    if (off_check(c)) st = T_FAIL;
    return st;
}

/* ---- common steps ---- */
static int ident_wait(uint32_t ms)                          /* a report that covers the identity, bounded */
{
    uint32_t t0 = ms_now();
    while (ms_now() - t0 < ms && !test_expired()) {
        int n = sub_rx(rep, 2000, 0, 0, 0);
        if (n > 0 && sub_last_offset <= SUB_R_IDENT && sub_last_offset + n >= SUB_R_IDENT + 12) {
            for (int i = 0; i < 12; i++) ident[i] = (char)rep[SUB_R_IDENT + i];
            ident[12] = 0;
            return 1;
        }
        bg_poll();
    }
    return 0;
}

/* entry conditions of every tx test; 0 = go */
static int tx_enter(struct tctx *c)
{
    int r;
    if (!tx_armed) return t_skip(c, "transmit tests are not armed (tx-arm ...)");
    if (!ui_sub_ok) return t_skip(c, "sub-CPU link is not up: nothing sent, nothing driven");
    if (!rails_pwrs_is_on()) return t_fail(c, "PWRS is off");
    rfb_pin_rb();                                           /* can PPR show a driven output here? (rf_bus.c) */
    r = sub_read_ident(rep, ident, 300);
    if (r < 0) return t_skip(c, "sub-CPU link: %s (nothing driven)", sub_err(r));
    if (r == 0) return t_skip(c, "sub-CPU gives no identity within 300 ms: nothing driven");
    if (!streq(ident, SUB_IDENT_E140)) return t_skip(c, "sub-CPU firmware '%s' is not the analysed one (%s)", ident, SUB_IDENT_E140);
    return 0;
}

/* step a: mode 0, PLL init + identity; the identity report is the proof that the sub-CPU runs in mode 0 */
static int sub_mode0(struct tctx *c)
{
    int r;
    tx_dirty |= D_SUB;
    if ((r = sub_tx(F_A1, sizeof F_A1)) != SUB_OK) return t_fail(c, "step 1, FB A1 A1 FE (mode 0): %s", sub_err(r));
    for (int i = 0; i < 10; i++) delay_us(1000);            /* re-initialisation after a mode frame */
    for (int i = 0; i < 6; i++) if (sub_rx(rep, 3000, 0, 0, 0) == 0) break;
    if ((r = sub_tx(F_PLL, sizeof F_PLL)) != SUB_OK) return t_fail(c, "step 1, FC 0D 03 FE (PLL init + identity): %s", sub_err(r));
    if (!ident_wait(300)) return t_fail(c, "step 1: no identity report in mode 0 within 300 ms (SCACK %d SCRXD %d)", sub_ack(), sub_rxd());
    if (!streq(ident, SUB_IDENT_E140)) return t_fail(c, "step 1: identity in mode 0 reads '%s'", ident);
    return 0;
}

/* steps c + d: frequency + TX request bit, TX LED, TX enable byte */
static int sub_txreq(struct tctx *c, int step)
{
    int r;
    if ((r = sub_tx(F_TXON, sizeof F_TXON)) != SUB_OK) return t_fail(c, "step %d, frequency + TX request frame: %s", step, sub_err(r));
    if ((r = sub_tx(F_LED, sizeof F_LED)) != SUB_OK) return t_fail(c, "step %d, FC 02 06 FE (TX LED): %s", step, sub_err(r));
    if ((r = sub_tx(F_EN, sizeof F_EN)) != SUB_OK) return t_fail(c, "step %d, FC 1A 01 FE (TX enable byte): %s", step, sub_err(r));
    return 0;
}

static int pin_level(int port, uint16_t bit) { return rfb_wire(port, bit); }    /* level on the wire of an output (rf_bus.c: PPR with PBDC) */

__attribute__((noinline)) int tx_hold_poll(void)            /* one pass of every hold loop; 1 = end now */
{
    bg_poll();
    delay_us(200);
    return test_expired();
}
static int hold(uint32_t ms, uint32_t *held)                /* 1 = aborted */
{
    uint32_t t0 = ms_now();
    int ab = 0;
    while (ms_now() - t0 < ms && !(ab = tx_hold_poll())) { }
    *held = ms_now() - t0;
    return ab;
}

/* step e, key down: receive state shown first, then the stock order and times of FUN_2012269c */
static int key_down(struct tctx *c, int step)
{
    int quick = (boot_flags & BF_QUICK) != 0;
    tx_dirty |= D_PINS;
    REG32(GPIO_PSR(3)) = ((uint32_t)B_RX << 16) | B_RXS;    /* sequencer state 0: RXS high (stock P3 = 0x2402 in receive) */
    if (wait_ms(quick ? 2 : 20)) return t_fail(c, "step %d: aborted before key-down", step);
    if (!pin_level(3, B_RXS)) return t_fail(c, "step %d: RXS (P3_13) does not read high in receive", step);
    REG32(GPIO_PSR(3)) = (uint32_t)B_RX << 16;              /* state 1 (table 0x2030c0a8: 80): neither RX nor TX */
    delay_us(3500);                                         /* >= 7 ticks of 500 us (FUN_2010a5ac) */
    if (test_expired()) return t_fail(c, "step %d: aborted before key-down", step);
    if (pin_level(4, B_SCTXS) || pin_level(3, B_RXS)) return t_fail(c, "step %d: RXS / SCTXS not low before key-down", step);
    delay_us(2);                                            /* FUN_20006188(0x20): one-shot of 0x20 MTU2 channel 0 counts */
    REG32(GPIO_PSR(3)) = (uint32_t)B_RX << 16;              /* stock writes PSR3, then PSR4 */
    REG32(GPIO_PSR(4)) = ((uint32_t)B_SCTXS << 16) | B_SCTXS;   /* state 2 (b0): SCTXS high = TX request to the sub-CPU */
    if (!pin_level(4, B_SCTXS)) return t_fail(c, "step %d: SCTXS (P4_9) driven high does not read high", step);
    return 0;
}
/* key up in the stock order (one pass of FUN_2012269c: PSR3, then PSR4); tx_all_off() follows in tx_guard() */
static void key_up(void)
{
    REG32(GPIO_PSR(3)) = ((uint32_t)B_RX << 16) | B_RXS;
    REG32(GPIO_PSR(4)) = (uint32_t)B_SCTXS << 16;
}

/* ---- txreq: the TX request to the sub-CPU, SCTXS held low the whole time (so TXS cannot rise) ---- */
static int body_txreq(struct tctx *c)
{
    uint32_t h, ms = (boot_flags & BF_QUICK) ? 20 : 200;
    int st;
    if ((st = tx_enter(c)) != 0) return st;
    if (sub_mode0(c)) return T_FAIL;                                            /* step 1 */
    if (sub_txreq(c, 2)) return T_FAIL;                                         /* step 2 */
    if (hold(ms, &h)) return t_fail(c, "aborted (Ctrl-C / time limit) after the request frames; cleared");
    if (pin_level(4, B_SCTXS)) return t_fail(c, "SCTXS (P4_9) reads high although this test never drives it high");
    return t_pass(c, "mode 0 ok; 14.1 MHz + TX bit sent, SCTXS low; 1A=01 by assumed frame (not documented in stock)");
}
int t_txreq(struct tctx *c) { return tx_guard(c, body_txreq); }

/* ---- txseq: the T/R pins of the main CPU; the sub-CPU stays in mode 2 (no TX gate), nothing is sent to it ---- */
static int body_txseq(struct tctx *c)
{
    uint32_t h, ms = (boot_flags & BF_QUICK) ? 10 : 100;
    int st, ab;
    if ((st = tx_enter(c)) != 0) return st;
    if (key_down(c, 2)) return T_FAIL;                                          /* steps 1 (RX), 2 (RXS low, 3.5 ms), 3 (SCTXS high) */
    ab = hold(ms, &h);
    key_up();
    if (ab) return t_fail(c, "aborted (Ctrl-C / time limit) with SCTXS high after %u ms; un-keyed", h);
    wait_ms((boot_flags & BF_QUICK) ? 2 : 20);
    if (pin_level(4, B_SCTXS) || !pin_level(3, B_RXS)) return t_fail(c, "after key-up: SCTXS %d RXS %d (expected 0 / 1)", pin_level(4, B_SCTXS), pin_level(3, B_RXS));
    return t_pass(c, "RXS 0, 3.5 ms, SCTXS 1 %u ms (%s), RX; not documented: TRAS, stopped after step 3", ms, rfb_rb ? "pin ok" : "latch; pin n/a");
}
int t_txseq(struct tctx *c) { return tx_guard(c, body_txseq); }

/* ---- txcarrier: the documented part of the stock key-up, all of it; ends where the notes end (no RF) ---- */
static int body_txcarrier(struct tctx *c)
{
    uint32_t h, ms = (boot_flags & BF_QUICK) ? 30 : 300;
    unsigned thml;
    int st, r, ab;
    if ((st = tx_enter(c)) != 0) return st;
    /* the stock TX inhibit that can be checked here: PA thermistor value outside 7..982 (still in mode 2) */
    for (int i = 0; i < 6; i++) if (sub_rx(rep, 3000, 0, 0, 0) == 0) break;
    if ((r = sub_request_analog()) != SUB_OK) return t_fail(c, "analog request: %s (not keyed)", sub_err(r));
    for (h = ms_now(), r = 0; ms_now() - h < 300 && !test_expired(); bg_poll()) {
        int n = sub_rx(rep, 2000, 0, 0, 0);
        if (n > 0 && sub_last_offset <= 0x2B && sub_last_offset + n > 0x2C) { r = 1; break; }
    }
    if (!r) return t_fail(c, "no analog report within 300 ms: THML unknown (not keyed)");
    thml = sub_val(rep, 0x2B);
    if (thml < THML_LO || thml > THML_HI) return t_fail(c, "THML %u outside the stock TX window %u..%u (PA thermistor): not keyed", thml, THML_LO, THML_HI);
    if (sub_mode0(c)) return T_FAIL;                                            /* step 1 */
    /* step 2: chains zero with RESL low, RESL high, both DAC selects high at once, 16 channels = 0 */
    if (rfb_open() != RFB_OK || rfb_idle() != RFB_OK) return t_fail(c, "step 2: %s", rfb_error());
    tx_dirty |= D_DAC;
    REG32(GPIO_PSR(6)) = ((uint32_t)B_DSTB << 16) | B_DSTB;                     /* latch only: the pins are still inputs */
    REG32(GPIO_PSR(10)) = ((uint32_t)B_RESL << 16) | B_RESL;                    /* stock: PSR10 = 0x00400040 */
    REG16(GPIO_PM(6)) = REG16(GPIO_PM(6)) & (uint16_t)~B_DSTB;                  /* stock FUN_2011f58c: selects high before any further shifting */
    delay_us(10);
    if (dac_zero_all() != RFB_OK) return t_fail(c, "step 2, DAC zero words: %s", rfb_error());
    if (sub_txreq(c, 3)) return T_FAIL;                                         /* step 3 */
    if (key_down(c, 4)) return T_FAIL;                                          /* steps 4 (RXS low, 3.5 ms) and 5 (SCTXS high) */
    dprintf("txcarrier: keyed - TX requested (SCTXS high, sub-CPU frames sent), all DACs 0, no RF source; holding %u ms", ms);
    ab = hold(ms, &h);
    key_up();
    if (ab) return t_fail(c, "aborted (Ctrl-C / time limit) while keyed, after %u ms; un-keyed", h);
    return t_pass(c, "TX requested %u ms, 14.1 MHz, DACs 0: no RF; not documented: stopped after step 5 (RF/PA/DSP)", h);
}
int t_txcarrier(struct tctx *c) { return tx_guard(c, body_txcarrier); }

/* ---- txgate: the transmit gates of the OPEN sub-CPU firmware (FD 20 TX_ARM, FD 21 TX_KEY, FD 22 TX_OFF) ----
 * Its rules (open705_sub subfw/diag.c): TX_KEY needs a TX_ARM not older than 5 s, mode 0 (FB A1) and
 * SCTXS high; the gates fall when the time is over, when SCTXS falls, on a mode change and on TX_OFF.
 * Checked through the firmware's own GPIO snapshot (FD 03, port C bits 6..8 = TXS / VTXS / UTXS).
 * RESL stays low the whole time (RF / PA chain outputs off, both DACs in reset): no drive, no RF.
 * tx_all_off() sends FD 22, clears the command struct and returns to mode 2 on every path. */
static int gates(struct tctx *c, unsigned *pc)
{
    uint8_t d[24], st = 0xFF;
    int k = sub_diag(SD_GPIO, 0, 0, d, sizeof d, &st, 300);
    if (k < 20 || st) { t_fail(c, "GPIO snapshot (FD 03): %s", k < 0 ? sub_err(k) : sub_diag_status(st)); return -1; }
    *pc = ((unsigned)d[4] << 8 | d[5]) & 0x01C0u;
    return 0;
}
static int body_txgate(struct tctx *c)
{
    static const uint8_t arm[4] = { 'T', 'X', 'O', 'N' }, key[2] = { 0, 20 };      /* band 0 (HF/50: TXS only), 200 ms */
    uint8_t d[8], st;
    unsigned pc, left;
    int k;
    if (!tx_armed) return t_skip(c, "transmit tests are not armed (tx-arm ...)");
    if (!ui_sub_ok) return t_skip(c, "sub-CPU link is not up: nothing sent, nothing driven");
    if (!rails_pwrs_is_on()) return t_fail(c, "PWRS is off");
    rfb_pin_rb();
    k = sub_read_ident(rep, ident, 300);
    if (k <= 0) return t_skip(c, "sub-CPU gives no identity (%s): nothing driven", k < 0 ? sub_err(k) : "silence");
    if (sub_fw_open != 1) return t_skip(c, "sub-CPU runs '%s', not the open diagnostic firmware (FD 20/21/22 are its commands)", ident);
    tx_dirty |= D_SUB;
    if ((k = sub_tx(F_A1, sizeof F_A1)) != SUB_OK) return t_fail(c, "step 1, FB A1 A1 FE (mode 0): %s", sub_err(k));
    for (int i = 0; i < 10; i++) delay_us(1000);
    for (int i = 0; i < 6; i++) if (sub_rx(rep, 3000, 0, 0, 0) == 0) break;
    /* step 2: key without arm, then armed with SCTXS low: both refused, gates stay low */
    st = 0xFF; k = sub_diag(SD_TX_KEY, key, 2, d, sizeof d, &st, 300);
    if (k < 0) return t_fail(c, "step 2, FD 21 (unarmed): %s", sub_err(k));
    if (st != 0xE3 || k < 1 || d[0] != 1) return t_fail(c, "step 2: TX_KEY without TX_ARM not refused (status %02x, reason %u)", st, k > 0 ? d[0] : 0);
    st = 0xFF; k = sub_diag(SD_TX_ARM, arm, 4, d, sizeof d, &st, 300);
    if (k < 0 || st) return t_fail(c, "step 2, FD 20 (arm): %s", k < 0 ? sub_err(k) : sub_diag_status(st));
    st = 0xFF; k = sub_diag(SD_TX_KEY, key, 2, d, sizeof d, &st, 300);
    if (k < 0) return t_fail(c, "step 2, FD 21 (SCTXS low): %s", sub_err(k));
    if (st != 0xE3 || k < 1 || d[0] != 2) return t_fail(c, "step 2: TX_KEY with SCTXS low not refused (status %02x, reason %u)", st, k > 0 ? d[0] : 0);
    if (gates(c, &pc)) return T_FAIL;
    if (pc) return t_fail(c, "step 2: gates not low after two refusals (port C %04x)", pc);
    /* steps 3..5: arm, RXS low, SCTXS high, key: TXS high; SCTXS low: the gate falls on its own */
    st = 0xFF; k = sub_diag(SD_TX_ARM, arm, 4, d, sizeof d, &st, 300);
    if (k < 0 || st) return t_fail(c, "step 3, FD 20 (arm): %s", k < 0 ? sub_err(k) : sub_diag_status(st));
    if (key_down(c, 4)) return T_FAIL;
    st = 0xFF; k = sub_diag(SD_TX_KEY, key, 2, d, sizeof d, &st, 300);
    if (k < 0 || st) { key_up(); return t_fail(c, "step 5, FD 21 with arm + SCTXS high: %s", k < 0 ? sub_err(k) : sub_diag_status(st)); }
    if (gates(c, &pc)) { key_up(); return T_FAIL; }
    if (pc != 0x0040) { key_up(); return t_fail(c, "step 5: gates read %04x after TX_KEY band 0, expected TXS only (0040)", pc); }
    key_up();                                               /* SCTXS low */
    wait_ms(5);
    if (gates(c, &pc)) return T_FAIL;
    if (pc) return t_fail(c, "step 6: gates still %04x with SCTXS low", pc);
    /* steps 7..8: once more, ended by TX_OFF while SCTXS is still high */
    st = 0xFF; k = sub_diag(SD_TX_ARM, arm, 4, d, sizeof d, &st, 300);
    if (k < 0 || st) return t_fail(c, "step 7, FD 20 (arm): %s", k < 0 ? sub_err(k) : sub_diag_status(st));
    if (key_down(c, 7)) return T_FAIL;
    st = 0xFF; k = sub_diag(SD_TX_KEY, key, 2, d, sizeof d, &st, 300);
    if (k < 0 || st) { key_up(); return t_fail(c, "step 7, FD 21: %s", k < 0 ? sub_err(k) : sub_diag_status(st)); }
    st = 0xFF; k = sub_diag(SD_TX_OFF, 0, 0, d, sizeof d, &st, 300);
    if (k < 3 || st) { key_up(); return t_fail(c, "step 8, FD 22 (TX_OFF): %s", k < 0 ? sub_err(k) : sub_diag_status(st)); }
    left = (unsigned)d[1] << 8 | d[2];
    pc = 0xFFFF;
    if (d[0] != 1 || gates(c, &pc) || pc) { key_up(); return t_fail(c, "step 8: TX_OFF reports state %u, gates %04x (expected 1, then 0000)", d[0], pc); }
    key_up();
    return t_pass(c, "unarmed/SCTXS-low refused; TXS on; off by SCTXS low and FD 22 (%u ms left); RESL low: no RF", left);
}
int t_txgate(struct tctx *c) { return tx_guard(c, body_txgate); }
