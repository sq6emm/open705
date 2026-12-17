/* open705 probe: dsp_boot - FPGA configuration, then the stock boot of both DSPs and the first
 * handshake on the main-CPU links, everything printed.
 *
 *   go 0x20100000 <step> <seconds> <options> <skip>
 *   step 0  read-only pin report, nothing switched.                                        (default)
 *   step 1  rails on (word PWRS) -> IC553 ID + headers -> (word DSP) -> FPGA configuration from IC553
 *           -> C5517: boot select 3, reset released, version request on RSPI0
 *           -> SHARC: boot select 1, reset released, 0x40000 bytes of IC553 from 0x40008 clocked with
 *              the HSK0 flow control, boot select 2, wait for HSK1
 *           -> IF-DSP identity words on RSPI3 (DSP program / FPGA / DSP data versions)
 *           -> hold until a key / the time limit -> both DSPs and the FPGA back to reset, rails off.
 *   step 9  clean-up only: FPGA/DSP resets asserted, PWRS off, all pins of this probe back to inputs.
 *   options bit 0 (no watchdog): REFUSED by step 1 (bad00002) - PWRS is never on without the watchdog;
 *           bit 1: skip the hold phase; bits 8..23: time limit in seconds counted from the last typed
 *           word (default 90, at most 600).
 *   skip    bit 0: no C5517; bit 1: no SHARC (refused unless options bit 1 = no hold phase is set too);
 *           bit 2: no identity words.
 *   While PWRS is on: SD-log lines are kept in RAM and written after the rails are off, console lines
 *   never block (common/probe.c); every wait is bounded and polls q / [POWER] / the time limit.
 *
 * Nothing is written to IC553 / flash / EEPROM; no parameter, mode or frequency word is sent to the
 * IF-DSP (only the boot-select word 02xxxxxx, the poll word 80000000, the identity request E000000x and
 * FFFFFFFF read clocks), nothing at all to the sub-CPU. Stock: FUN_2011d328, FUN_2011d3e0 (+ ISRs
 * 0x2011d378 / 0x2011d35c), FUN_20119520, FUN_201195b0, FUN_20200368 (docs/DSP_FPGA_BOOT.md). */
#include "../dsp_common/dspfpga.h"

const char probe_name[] = "dsp_boot";
const uint32_t probe_default_seconds = 90;

/* ---- C5517 (DV DSP): it loads itself from IC553 through the FPGA once select 3 is set and its
 * reset is released (stock FUN_2011d328 -> FUN_20200534: P4_8 to input, DSP_PD low). ---- */
static void rspi0_setup(void)                   /* stock FUN_20200368, polled */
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
static int rspi0_xfer(const uint8_t *tx, uint8_t *rx, int n)   /* one SSL assertion */
{
    int i = 0;
    SPCR(RSPI0) = 0x48;
    while (i < n) {
        int k = n - i > 8 ? 8 : n - i;
        for (int j = 0; j < k; j++) SPDR8(RSPI0) = tx ? tx[i + j] : 0xFF;
        if (!df_wait_rx(RSPI0, (uint32_t)k)) { SPCR(RSPI0) = 0x08; return 0; }
        for (int j = 0; j < k; j++) rx[i + j] = SPDR8(RSPI0);
        i += k;
    }
    SPCR(RSPI0) = 0x08;
    return 1;
}
static void hex_line(const char *tag, const uint8_t *b, int n)
{
    char s[3 * 32 + 1]; int k = 0;
    for (int i = 0; i < n && i < 32; i++) k += pr_snprintf(s + k, (int)sizeof s - k, "%02x ", b[i]);
    s[k] = 0;
    pr_printf("%s %s", tag, s);
}
/* frame = LEN type payload.. FF, LEN = index of the FF; the version answer is type 0, LEN 0x16, with
 * the DV DSP version text at payload[8..11] (stock FUN_201ffc0c case 0 / FUN_20202128) */
static int dv_find_version(const uint8_t *b, int n, char ver[5])
{
    for (int i = 0; i + 0x16 < n; i++)
        if (b[i] == 0x16 && b[i + 1] == 0x00 && b[i + 0x16] == 0xFF) { for (int k = 0; k < 4; k++) ver[k] = (char)b[i + 2 + 8 + k]; ver[4] = 0; return 1; }
    return 0;
}
static int dv_boot(void)
{
    static const uint8_t req[4] = { 0x03, 0x00, 0x00, 0xFF };   /* stock version request (FUN_20201ef0) */
    uint8_t rx[64]; char ver[5];
    uint32_t t0;
    if (!df_mux(3, 0)) return 0;
    pr_delay_us(1000);
    rmw16(GPIO_PIBC(4), 0, P4_DRESDD);          /* (input buffer, to see the level) */
    rmw16(GPIO_PM(4), 0, P4_DRESDD);            /* stock PMSR4 = 0x01000100: pin to input, the pull-up releases the reset */
    psr(7, P7_DSP_PD, 0);
    pr_sdlog("dv: boot select 3, DRESDD released (reads %u), DSP_PD low", pin(4, P4_DRESDD));
    rspi0_setup();
    t0 = pr_ms();
    for (int n = 0; pr_ms() - t0 < 4000u && pr_poll() == PR_RUN; n++) {
        if (!rspi0_xfer(req, rx, 4)) { pr_printf("dv: RSPI0 does not shift"); return 0; }
        if (n < 3) hex_line("dv: under the request:", rx, 4);
        pr_delay_ms(20);
        if (!rspi0_xfer(0, rx, 48)) return 0;
        if (n < 3 || dv_find_version(rx, 48, ver)) { hex_line("dv: read:", rx, 32); hex_line("dv:      ", rx + 32, 16); }
        if (dv_find_version(rx, 48, ver)) {
            pr_sdlog("dv: version frame after %u ms: DV DSP \"%s\" (stock expects 1.41), DSP_REQ=%u", pr_ms() - t0, ver, pin(3, P3_DSP_REQ));
            return 1;
        }
        pr_delay_ms(100);
    }
    pr_sdlog("dv: no version frame within 4 s (DSP_REQ=%u) - see the raw reads above", pin(3, P3_DSP_REQ));
    return 0;
}

/* ---- SHARC (IF-DSP): SPI-slave boot. The CPU clocks IC553 (READ from 0x40008, 32-bit frames) and the
 * SHARC listens to the flash output behind the FPGA; HSK0 high = send the next word (stock SPRI4
 * handler 0x2011d378, resumed by the pin interrupt 521 = TINT105 = P7_6). ---- */
#define SHARC_ADDR  0x040008u
#define SHARC_BYTES 0x40000u
/* Bounds of the boot loop. Stock has none (it is interrupt driven and its caller gives up on a timer);
 * a polled loop needs them: a SHARC that keeps HSK0 low after every word would otherwise be clocked
 * for ever with the rails on. The whole stream is 0x10000 words = 0.13 s of wire time at 16 Mbit/s. */
#define SHARC_MAX_MS     10000u         /* total time from the first word */
#define SHARC_MAX_PAUSES 0x4000u        /* words clocked after an HSK0 pause, i.e. not counted (stock ISR 0x2011d35c) */
static int sharc_boot(void)
{
    uint32_t count = 0, t0, paused = 0, done = 0, hsk1_low = 0, p7, it = 0;
    const char *why = "RSPI4 stopped shifting";
    if (!df_mux(1, 1)) return 0;
    pr_delay_us(1000);
    df_rspi4_setup(1);
    SPDR32(RSPI4) = 0x03000000u | SHARC_ADDR;
    SPCR(RSPI4) = 0x48;
    if (!df_wait_rx(RSPI4, 1)) { df_rspi4_end(); pr_printf("sharc: RSPI4 does not shift"); return 0; }
    psr(7, P7_DRESD, P7_DRESD);                 /* SHARC out of reset */
    pr_delay_us(500);
    while (RX_COUNT(RSPI4)) (void)SPDR32(RSPI4);
    pr_printf("sharc: reset released, HSK0=%u HSK1=%u; clocking the boot stream", pin(7, P7_HSK0), pin(7, P7_HSK1));
    t0 = pr_ms();
    SPDR32(RSPI4) = 0xFFFFFFFFu;
    for (;;) {                                  /* every path: at most SHARC_MAX_MS, SHARC_BYTES counted + SHARC_MAX_PAUSES uncounted words */
        if (!df_wait_rx(RSPI4, 1)) break;
        (void)SPDR32(RSPI4);
        if ((++it & 0xFFu) == 0) {              /* every 256 words, counted or not: keys / [POWER] / time limit (feeds the watchdog), total time */
            if (pr_poll() != PR_RUN) { why = "ended by key / [POWER] / time limit"; break; }
            if (pr_ms() - t0 >= SHARC_MAX_MS) { why = "no end of the stream within 10 s"; break; }
        }
        p7 = REG16(GPIO_PPR(7));
        if (!(p7 & P7_HSK1)) { hsk1_low = 1; break; }           /* stock main loop: HSK1 low ends the transfer */
        if (!(p7 & P7_HSK0)) {                                  /* SHARC busy: wait (stock: pin interrupt 521), */
            if (++paused > SHARC_MAX_PAUSES) { why = "too many HSK0 pauses"; break; }
            if (!df_wait_pin(7, P7_HSK0, 1, 2000)) { why = pr_quit() ? "ended by key / [POWER] / time limit" : "HSK0 stayed low for 2 s"; break; }
            SPDR32(RSPI4) = 0xFFFFFFFFu;                        /* then one more word that is not counted (0x2011d35c) */
            continue;
        }
        if (count >= SHARC_BYTES) { done = 1; break; }
        count += 4;
        SPDR32(RSPI4) = 0xFFFFFFFFu;
    }
    if (done && !hsk1_low) hsk1_low = (uint32_t)df_wait_pin(7, P7_HSK1, 0, 500);
    df_rspi4_end();
    df_rspi_off(RSPI4);
    pr_sdlog("sharc: %x bytes clocked in %u ms, %u HSK0 pauses, %s, HSK1 %s", count, pr_ms() - t0, paused,
             done ? "stream complete" : "stream NOT complete", hsk1_low ? "went low (boot accepted)" : "stayed high");
    if (!done && !hsk1_low) { pr_sdlog("sharc: boot loop stopped: %s", why); return 0; }
    if (!count) { pr_sdlog("sharc: HSK1 was low before a single word was clocked - not a boot, IF-DSP not started"); return 0; }
    if (pr_quit()) return 0;
    if (!df_mux(2, 1)) return 0;
    if (!df_wait_pin(7, P7_HSK1, 1, 2000)) { pr_sdlog("sharc: HSK1 did not return high after boot select 2 - IF-DSP not running"); return 0; }
    pr_sdlog("sharc: HSK1 high after boot select 2 = stock's \"IF-DSP started\" condition (HSK0=%u)", pin(7, P7_HSK0));
    return 1;
}

/* ---- IF-DSP link: identity words (stock FUN_201195b0, reply class F, up to 18 reads) ---- */
static int ifdsp_read(uint32_t *v)              /* stock queue entry type 2 */
{
    if (!pin(7, P7_HSK0)) {
        if (!df_rspi3_word(0x80000000u, 0)) return 0;
        if (!df_wait_pin(7, P7_HSK0, 1, 20)) return 0;
    }
    return df_rspi3_word(0xFFFFFFFFu, v);
}
static int ifdsp_identity(void)
{
    static const char *const name[3] = { "DSP program", "FPGA", "DSP data" };
    uint32_t v;
    int got = 0;
    for (int i = 0; i < 16 && pin(7, P7_HSK0); i++) if (ifdsp_read(&v)) pr_printf("ifdsp: unsolicited word %08x", v);
    for (uint32_t rec = 0; rec < 3; rec++) for (uint32_t half = 0; half < 2; half++) {
        uint32_t w = 0xE0000000u | rec << 1 | half;
        int ok = 0;
        if (pr_poll() != PR_RUN) return got;
        if (!df_rspi3_word(w, 0)) return got;
        pr_delay_us(2000);
        for (int n = 0; n < 18 && !ok; n++) {
            if (ifdsp_read(&v)) {
                if ((v >> 28) == 0xF) ok = 1;
                else pr_printf("ifdsp: word %08x (class %x) while waiting for the identity", v, v >> 28);
            }
            pr_delay_us(2000);
        }
        if (ok) { got++; pr_sdlog("ifdsp: %08x -> %08x  %s %s = \"%c.%c%c\" +%u", w, v, name[rec], half ? "(b)" : "(a)", (int)((v >> 16) & 0xFF), (int)((v >> 8) & 0xFF), (int)(v & 0xFF), (v >> 24) & 0xF); }
        else pr_sdlog("ifdsp: %08x -> no identity reply (HSK0=%u)", w, pin(7, P7_HSK0));
    }
    return got;
}

uint32_t probe_main(uint32_t a0, uint32_t a2, uint32_t a3)
{
    struct df_cfg c;
    uint32_t r = PR_OK, last = 0, limit = (a2 >> 8) & 0xFFFFu;
    int dv = -1, sh = -1, id = -1;
    if (!limit) limit = probe_default_seconds;
    df_report("before");
    if (a0 == 0) { pr_printf("step 0: report only, nothing switched (step 1 = FPGA + DSP boot)"); return PR_OK; }
    if (a0 == 9) { df_rails_off(); df_report("after"); return PR_OK; }      /* clean-up only: everything off / input */
    if (a0 != 1) { pr_printf("unknown step %u", a0); return PR_E_ARG; }
    if (a2 & 1u) { pr_printf("step 1 switches PWRS: it does not run without the hardware watchdog (options bit 0)"); return PR_E_ARG; }
    if (limit > PR_PWRS_MAX_S) limit = PR_PWRS_MAX_S;
    if ((a3 & 2u) && !(a2 & 2u)) {              /* a configured FPGA without the IF-DSP is not a state to stay in */
        pr_printf("skip bit 1 (no SHARC) needs options bit 1 (no hold phase): refused, nothing switched");
        return PR_E_ARG;
    }
    pr_printf("step 1 switches the PWRS rails (5R3V, 5VA, 3R3V, 1R8V, 1R2V, FPGA 1R0V/2R5V, PA-unit 5 V) with all");
    pr_printf("TX lines held inactive. Dummy load or no antenna recommended. Type PWRS + Enter to go on.");
    pr_seconds_left(120);                       /* the time limit must not run out while the user reads and types */
    if (!pr_confirm("PWRS", 60)) return PR_E_NOCONF;
    pr_seconds_left(limit);
    if (!df_rails_on()) { df_rails_off(); return PR_E_HW; }
    df_report("rails on");
    if (!df_flash_check(0)) r = PR_E_HW;
    if (r == PR_OK) {
        pr_printf("Next: FPGA configuration and DSP boot (stock sequences, stock images from IC553). Type DSP + Enter.");
        pr_seconds_left(120);
        if (!pr_confirm("DSP", 60)) r = PR_E_NOCONF;
        pr_seconds_left(limit);
    }
    if (r == PR_OK) {
        int ok = df_fpga_config_flash(&c);
        pr_sdlog("fpga: CONF_DONE=%u after %u bytes in %u ms, crc32 %08x%s", (uint32_t)c.done, c.clocked, c.t_ms, c.crc,
                 c.nstatus_fell ? ", nSTATUS FELL (bitstream rejected)" : "");
        df_report("after config");
        if (!ok) r = PR_E_HW;
    }
    if (r == PR_OK) {
        df_rspi3_setup();
        if (!(a3 & 1u) && !pr_quit()) { dv = dv_boot(); df_report("after C5517"); }
        if (!(a3 & 2u) && !pr_quit()) { sh = sharc_boot(); df_report("after SHARC"); }
        if (!(a3 & 4u) && sh == 1 && !pr_quit()) id = ifdsp_identity();
        pr_sdlog("summary: FPGA configured, C5517 %s, SHARC %s, identity words %d/6", dv < 0 ? "skipped" : dv ? "answered" : "NO ANSWER",
                 sh < 0 ? "skipped" : sh ? "started" : "NOT started", id < 0 ? 0 : id);
        if (dv == 0 || sh == 0 || (id >= 0 && id < 6)) r = PR_E_HW;
        if (!(a2 & 2u)) {
            pr_printf("holding the running FPGA/DSPs - q / ESC or the time limit ends the probe (rails go off)");
            while (pr_poll() == PR_RUN) {
                if (pr_ms() - last >= 2000u) { last = pr_ms(); df_report("hold"); }
                pr_delay_us(500);
            }
        }
    }
    df_report("before rails off");
    df_rails_off();
    df_report("after");
    return r;
}
