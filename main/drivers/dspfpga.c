/* open705 driver - FPGA (IC521) configuration and IF-DSP (SHARC IC202) boot, the IC553 read, the DV-DSP (C5517) start, and the
 * hardware side of module m_boot (passive serial from RAM, SHARC boot from RAM, discovery / debug read-out, A7 / A8 / AA words).
 * Milestone M1.2 (docs/M1_SPLIT_PLAN.md 1): this unit = main/diag/t_dsp.c without its tests + main/diag/m_ifdsp_glue.h +
 * main/diag/m_audio_glue.h + main/diag/m_boot_glue.h, moved here unchanged (one compilation unit, as before: the bit-banged loops
 * mb_dclk_byte / mb_fpga_ram and the SHARC boot loops ifdsp_stream / mb_sharc_ram stay static here, so their code is what it was).
 * The tests of group dsp (fpgaid, fpga, ifdsp, dvdsp, beep) stay in main/diag/t_dsp.c and use what dspfpga.h exports.
 * Hooks the image provides (diag: m_boot.c): m_boot_keep_end(), mb_tx_pair().
 *
 * The sequences are the verified probe code, compiled in unchanged:
 *   main/probes/dsp_common/dspfpga.h   RSPI4 + IC553 read-only (opcodes 03 / 9F only), FPGA Passive Serial
 *                                 (stock FUN_2011d1d4), RSPI3 boot-select word (FUN_20119520)
 *   main/probes/dsp_boot/main.c        C5517 start (FUN_2011d328)                              - by inclusion
 *                                 below, its probe_main renamed and unused, as main/probes/audio_common/boot.h does
 *   main/probes/audio_common/dsplink.c IF-DSP command link + the receive-only word guard dl_allowed()  (main/drivers/dsp_link_inc.c)
 *   main/probes/audio_common/aud.c     aud_clock_check(): the 48 kHz word clock of the audio link      (main/drivers/dsp_aud_inc.c)
 * Three things are this file's own, each where the probe code is narrower than what stock does (found when the
 * tests met the QEMU machine, whose DSP side runs Icom's programs and whose models follow the stock sequences;
 * emu/diag/dsprig.py has both boards):
 *   dsp_source()    an image source is recognised by the content READ returns, not by the JEDEC id (stock never
 *                   sends RDID to IC553); the id is test `fpgaid` only
 *   ifdsp_stream()  the SHARC boot loop of the probe (FUN_2011d3e0), with HSK1 watched during an HSK0 pause as
 *                   stock's main loop does
 *   dl_settle() / dl_word() / dl_ident()   a reply that is waiting (HSK0 high) is read before a word is sent, as
 *                   stock's link state machine does (FUN_20118e68), instead of giving up with "busy"
 * Time: only pr_ms() / pr_delay_us() / pr_delay_ms() here; the included probe code measures with pr_cycles()
 * (dsplink.c gaps and time-outs, aud.c FRM window), i.e. all of it rests on ccnt_read() / ms_now() / delay_us().
 * Description, service-manual pages and what is an assumption: docs/DSP_FPGA_BOOT.md, docs/RX_CONTROL.md.
 *
 * Rails: the callers hold PWRS (diag: every test of group dsp has TF_PWRS, so the runner raises PWRS with the stock idle
 * pin set - main/probes/common/rails.c: nCONFIG, DRESD, DRESDD, DSP_PD, SCTXS, TRAS, RESL low; DMSTB / DPSTB inputs - and the
 * watchdog guard). The probes' own df_rails_on() / df_rails_off() are not used (they would switch PWRS under the runner);
 * dsp_begin() / dsp_end() do what those do around the rail: input buffers of this subsystem on, and at the
 * end - on every path - RSPI0/3/4 off, FPGA and both DSPs back in reset, the pins back at the idle set.
 *
 * Never: an IC553 opcode other than READ / RDID; a word to the IF-DSP that does not pass dl_allowed()
 * (no transmit bit, no keying, no TX audio level); SCTXS, TRAS, ESTA, RESL, DMSTB, DPSTB are not touched
 * here at all; nothing is sent to the sub-CPU. No ICOM code is booted from IC553 unless the image is built with -DICOM_CODE
 * (the emulation build; dsp_source()). */
#include "diag.h"
#include "probe.h"
#include "rails.h"

/* the SD-log lines of the probe's dv_boot() carry what the result line needs (the version text, why no
 * frame came): they go to the log as always and the last one is kept here */
static char cap_dv[100];
static int pfx(const char *s, const char *p) { while (*p) if (*s++ != *p++) return 0; return 1; }
static void keep(char *d, const char *s) { int i = 0; for (; s[i] && i < 99; i++) d[i] = s[i]; d[i] = 0; }
static void dsp_sdlog(const char *fmt, ...)
{
    char b[164]; va_list ap;
    va_start(ap, fmt); vsnprintf_(b, 160, fmt, ap); va_end(ap);
    log_printf("%s", b);
    if (pfx(b, "dv: ") && !pfx(b, "dv: boot select")) keep(cap_dv, b + 4);
}
#define pr_sdlog              dsp_sdlog
#define probe_main            dspboot_unused_main
#define probe_name            dspboot_unused_name
#define probe_default_seconds dspboot_unused_seconds
#include "../probes/dsp_boot/main.c"
#undef probe_main
#undef probe_name
#undef probe_default_seconds
#undef pr_sdlog
#include "dsplink.h"
#include "aud.h"
#include "dspfpga.h"                    /* (main/drivers/dspfpga.h: this unit's exported side; the probe header above is ../probes/dsp_common/dspfpga.h) */

#define REG_DV       0x000000u      /* C5517 boot tables */
#define REG_SHARC    0x040000u      /* SHARC program */
#define REG_DATA     0x080000u      /* DSP data (read by the running SHARC) */
#define REG_FPGA     0x180000u      /* FPGA bitstream */

/* ---- boot sources (module m_boot: `fpga load` / `dsp load`; code in the m_boot part at the end of this file).
 * len 0 = IC553, ICOM's images: the state after every start of this image - nothing here is kept over a reset.
 * Both stores are in .bss (not in the free RAM the audio module and the RAM test use). ---- */
static uint32_t mb_fpga_store[(16u + MB_FPGA_MAX) / 4u];       /* (MB_FPGA_MAX = DF_BITSTREAM_MAX unless the build makes it smaller) */           /* a struct df_img: magic, len, crc, flags, data */
#define MB_FPGA ((struct df_img *)(void *)mb_fpga_store)
static uint8_t mb_dsp_data[SHARC_BYTES];
static uint32_t mb_dsp_len, mb_dsp_crc;
static int mb_fpga_ram(struct df_cfg *c);
static const char *mb_cfg_why;
static int mb_sharc_ram(struct shb *b);
/* `dsp load ... keep` (m_boot.c): an own program that was accepted by the SHARC but did not come up is left RUNNING for
 * `dsp pins` / `dsp word`; whatever starts the DSP / FPGA frame again (dsp_begin) ends that state first */
static int mb_kept;
static int mb_dcdc_on;              /* `fpga dcdc` set a word other than a7000000 in our running design (dsp_quiet = FPGA reset clears it) */

static const uint8_t pibc_port[5] = { 1, 2, 3, 4, 7 };
static uint16_t pibc_was[5];
static char tag[9];                 /* version tag of the IC553 region read last */

/* ---- common frame of every test of group dsp and of every session (receiver, audio, m_boot) ---- */
static void dsp_quiet(void)         /* RSPI modules off, FPGA and both DSPs in reset, the RBT wires inputs: the idle set again */
{
    df_rspi_off(RSPI4); df_rspi_off(RSPI3); df_rspi_off(RSPI0);
    psr(2, P2_RBT_CFG, 0);
    mb_dcdc_on = 0;                                                 /* (nCONFIG low: our design's DC-DC word is gone, static low again) */
    psr(7, P7_DRESD | P7_DSP_PD, 0);
    psr(4, P4_DRESDD, 0); rmw16(GPIO_PM(4), P4_DRESDD, 0);          /* C5517 reset driven low again */
    rmw16(GPIO_PM(4), 0, 0xFu);
}
int dsp_begin(struct tctx *c, int *st)
{
    cap_dv[0] = 0; tag[0] = 0;
    if (mb_kept) m_boot_keep_end("another job starts the IF-DSP / FPGA");   /* reset, rails reference given back */
    if (!rails_pwrs_is_on()) { *st = t_fail(c, "PWRS is not on (runner did not raise the rails)"); return 0; }
    dsp_quiet();                                                    /* (left-overs of a test that ended in a fault) */
    for (int i = 0; i < 5; i++) pibc_was[i] = REG16(GPIO_PIBC(pibc_port[i]));
    df_port_in(2, DF_P2_IN, 1); df_port_in(3, DF_P3_IN, 1); df_port_in(4, DF_P4_IN, 1); df_port_in(7, DF_P7_IN, 1);
    rmw16(GPIO_PIBC(1), 0, P1_SCEN);
    pr_delay_ms(30);                                                /* as df_rails_on(): stock waits 30 ms before it uses the rails */
    return 1;
}
void dsp_end(void)
{
    dsp_quiet();
    pr_delay_us(1000);
    for (int i = 0; i < 5; i++) REG16(GPIO_PIBC(pibc_port[i])) = pibc_was[i];
}

/* ---- IC553 is judged by what READ returns, never by its id (the id is test `fpgaid` alone): stock itself never
 * sends RDID to this part (boot FUN_2011cf84 and the updater FUN_2006a218.. use 03 / 05 / 06 and the write
 * opcodes only), so a board - or an emulator model written from the stock sequences - can serve READ and
 * still give no id. A region is a source when its first 16 bytes are neither ff.. (erased; also what a bus
 * with no part on it reads, pull-up R586) nor 00.. (MISO held low). */
static const uint32_t reg_start[4] = { REG_DV, REG_SHARC, REG_DATA, REG_FPGA };
static int ic553_head(uint32_t addr, uint8_t *h)      /* 0 content, 1 ff.., 2 00.., -1 RSPI4 does not shift */
{
    int ff = 1, zz = 1;
    for (int i = 0; i < 16; i++) h[i] = 0xFF;           /* (a read cut short by the test's time limit leaves the rest) */
    df_flash_stuck = 1;                                 /* (cleared by df_flash_read once the command frame went out) */
    df_flash_read(addr, h, 16, 0, 0);
    if (df_flash_stuck) return -1;
    for (int i = 0; i < 16; i++) { if (h[i] != 0xFF) ff = 0; if (h[i]) zz = 0; }
    return ff ? 1 : zz ? 2 : 0;
}
static void tag_of(char *t, const uint8_t *h) { for (int i = 0; i < 8; i++) t[i] = (h[i] >= 0x20 && h[i] < 0x7F) ? (char)h[i] : '.'; t[8] = 0; }
/* regions (of the four) whose head has content; *blank = what the others read (1 ff, 2 00), -1 = RSPI4 stuck */
int ic553_regions(int *blank, char *t_sharc, char *t_fpga)
{
    uint8_t h[16]; int n = 0, k;
    *blank = 0;
    for (int r = 0; r < 4; r++) {
        if ((k = ic553_head(reg_start[r], h)) < 0) return -1;
        if (k) { *blank = k; continue; }
        n++;
        if (r == 1 && t_sharc) tag_of(t_sharc, h);
        if (r == 3 && t_fpga) tag_of(t_fpga, h);
    }
    return n;
}

/* the region at `addr` holds something to load: 1; else *st = SKIP (nothing to load from) / FAIL (bus) */
static int dsp_source(struct tctx *c, int *st, uint32_t addr, const char *what)
{
#ifndef ICOM_CODE
    /* owner 2026-12-09: no ICOM code is run - the radio-shipped image boots nothing from IC553 (only our images from the
     * card: `fpga load` / `dsp load`, RADIO.CFG fpga= / dsp=). The emulation builds define ICOM_CODE (models of ICOM's images). */
    (void)addr;
    *st = t_skip(c, "ICOM's %s in IC553 is not run by this image (owner's rule; own images: fpga= / dsp= in RADIO.CFG)", what);
    return 0;
#else
    uint8_t h[16]; int k = ic553_head(addr, h), blank, n;
    if (k < 0) { *st = t_fail(c, "RSPI4 stopped shifting while reading IC553 %06x", addr); return 0; }
    tag_of(tag, h);
    if (k == 0) {
        if (addr != REG_DV || (h[0] == 0x09 && h[1] == 0xAA)) return 1;
        *st = t_skip(c, "IC553 %06x reads %02x%02x, not the C5517 boot table mark 09aa: no %s to load", addr, h[0], h[1], what);
        return 0;                                       /* (the C5517 boot ROM takes nothing else: it would retry for ever) */
    }
    if ((n = ic553_regions(&blank, 0, 0)) < 0) { *st = t_fail(c, "RSPI4 stopped shifting while reading IC553"); return 0; }
    if (n) *st = t_skip(c, "IC553 region %06x is %s: no %s to load", addr, k == 1 ? "erased (ff..)" : "blank (00..)", what);
    else *st = t_skip(c, "IC553 does not answer READ (every region reads %s): no %s source", k == 1 ? "ff.." : "00..", what);
    return 0;
#endif
}

/* the stock FPGA configuration; 0 = not configured, *st set */
static int dsp_fpga(struct tctx *c, int *st, struct df_cfg *cfg, int for_dsp)
{
    if (MB_FPGA->len) {                                 /* boot source = the image `fpga load` put into RAM */
        keep(tag, "sd-file");
        if (mb_fpga_ram(cfg)) return 1;
        *st = t_fail(c, "%sbitstream from RAM: %s (%u bytes clocked)", for_dsp ? "FPGA: " : "", mb_cfg_why, cfg->clocked);
        return 0;
    } else {
        if (!dsp_source(c, st, REG_FPGA, "FPGA bitstream")) return 0;
        if (df_fpga_config_flash(cfg)) return 1;
    }
    if (cfg->nstatus_fell) *st = t_fail(c, "%sbitstream rejected: nSTATUS fell after %u bytes (tag %s)", for_dsp ? "FPGA: " : "", cfg->clocked, tag);
    else if (!cfg->clocked) *st = t_fail(c, "%snCONFIG / nSTATUS handshake failed (nSTATUS %u CONF_DONE %u): see log", for_dsp ? "FPGA: " : "",
                                         pin(2, P2_RBT_ST), pin(2, P2_RBT_BT));
    else *st = t_fail(c, "%sno CONF_DONE after %u bytes (crc %08x, nSTATUS %u)", for_dsp ? "FPGA: " : "", cfg->clocked, cfg->crc, pin(2, P2_RBT_ST));
    return 0;
}

/* ---- SHARC boot: stock FUN_2011d3e0 with its two handlers (SPRI4 0x2011d378, HSK0 pin interrupt 0x2011d35c),
 * polled. This is sharc_boot() of main/probes/dsp_boot with ONE difference, which is why it is repeated here: in stock
 * the handlers only stop and resume the clocking on HSK0, while the MAIN LOOP watches HSK1 all the time and ends
 * the transfer when it goes low. The probe waits for HSK0 alone during a pause, so a program that takes HSK0 low
 * (its "no reply" level) before it takes HSK1 low would hang that wait for 2 s and be reported as a stalled boot.
 * Here a pause ends on HSK0 high (go on, one word that is not counted, as 0x2011d35c) or on HSK1 low (boot taken).
 * Bounds as in the probe: SHARC_MAX_MS in all, SHARC_BYTES counted + SHARC_MAX_PAUSES uncounted words, 2 s per pause. */
/* (struct shb, the result of a boot: dspfpga.h) */
static int hsk_wait(uint32_t ms)                    /* 1 = HSK0 high again, 2 = HSK1 low, 0 = neither within ms / test time over */
{
    uint32_t t0 = pr_ms(), last = t0, now, p7;
    for (;;) {
        p7 = REG16(GPIO_PPR(7));
        if (!(p7 & P7_HSK1)) return 2;
        if (p7 & P7_HSK0) return 1;
        now = pr_ms();
        if (now - t0 >= ms) return 0;
        if (now != last) { last = now; if (pr_poll() != PR_RUN) return 0; }
    }
}
static int ifdsp_stream(struct shb *b)
{
    uint32_t t0, done = 0, hsk1_low = 0, p7, it = 0; int k;
    if (mb_dsp_len) return mb_sharc_ram(b);             /* boot source = the stream `dsp load` put into RAM */
    b->count = b->ms = b->paused = 0; b->accepted = 0; b->why = "RSPI3 does not shift (boot select word)";
    if (!df_mux(1, 1)) return 0;
    pr_delay_us(1000);
    df_rspi4_setup(1);
    SPDR32(RSPI4) = 0x03000000u | SHARC_ADDR;
    SPCR(RSPI4) = 0x48;
    if (!df_wait_rx(RSPI4, 1)) { df_rspi4_end(); df_rspi_off(RSPI4); b->why = "RSPI4 does not shift"; return 0; }
    psr(7, P7_DRESD, P7_DRESD);                     /* SHARC out of reset */
    pr_delay_us(500);
    while (RX_COUNT(RSPI4)) (void)SPDR32(RSPI4);
    pr_printf("sharc: reset released, HSK0=%u HSK1=%u; clocking the boot stream", pin(7, P7_HSK0), pin(7, P7_HSK1));
    t0 = pr_ms();
    b->why = "RSPI4 stopped shifting";
    SPDR32(RSPI4) = 0xFFFFFFFFu;
    for (;;) {
        if (!df_wait_rx(RSPI4, 1)) break;
        (void)SPDR32(RSPI4);
        if ((++it & 0xFFu) == 0) {                  /* every 256 words: watchdog, time limit of the test, total time */
            if (pr_poll() != PR_RUN) { b->why = "test time over"; break; }
            if (pr_ms() - t0 >= SHARC_MAX_MS) { b->why = "no end of the stream within 10 s"; break; }
        }
        p7 = REG16(GPIO_PPR(7));
        if (!(p7 & P7_HSK1)) { hsk1_low = 1; break; }
        if (!(p7 & P7_HSK0)) {
            if (++b->paused > SHARC_MAX_PAUSES) { b->why = "too many HSK0 pauses"; break; }
            if ((k = hsk_wait(2000)) == 2) { hsk1_low = 1; break; }
            if (!k) { b->why = pr_quit() ? "test time over" : "HSK0 stayed low for 2 s (HSK1 high)"; break; }
            SPDR32(RSPI4) = 0xFFFFFFFFu;
            continue;
        }
        if (b->count >= SHARC_BYTES) { done = 1; break; }
        b->count += 4;
        SPDR32(RSPI4) = 0xFFFFFFFFu;
    }
    if (done && !hsk1_low) hsk1_low = (uint32_t)df_wait_pin(7, P7_HSK1, 0, 500);
    df_rspi4_end();
    df_rspi_off(RSPI4);
    b->ms = pr_ms() - t0;
    pr_printf("sharc: %x bytes clocked in %u ms, %u HSK0 pauses, %s, HSK1 %s", b->count, b->ms, b->paused,
              done ? "stream complete" : "stream NOT complete", hsk1_low ? "went low (boot accepted)" : "stayed high");
    if (!done && !hsk1_low) return 0;
    if (!b->count) { b->why = "HSK1 was low before a word was clocked (no boot)"; return 0; }
    if (pr_quit()) { b->why = "test time over"; return 0; }
    if (!df_mux(2, 1)) { b->why = "RSPI3 does not shift (boot select 2)"; return 0; }
    if (!df_wait_pin(7, P7_HSK1, 1, 2000)) { b->why = "HSK1 not high within 2 s of boot select 2"; return 0; }
    pr_printf("sharc: HSK1 high after boot select 2 (HSK0=%u)", pin(7, P7_HSK0));
    return 1;
}

/* FPGA + SHARC (the C5517 stays in reset); 0 = not running, *st set */
int dsp_ifboot(struct tctx *c, int *st, struct shb *b)
{
    struct df_cfg cfg;
    if (!mb_dsp_len && !dsp_source(c, st, REG_SHARC, "IF-DSP program")) return 0;
    if (!dsp_fpga(c, st, &cfg, 1)) return 0;
    df_rspi3_setup();
    if (ifdsp_stream(b)) { pr_delay_ms(50); return 1; }             /* 50 ms: main/probes/audio_common/boot.h */
    *st = t_fail(c, "IF-DSP boot: %s, 0x%x bytes, %u pauses", b->why, b->count, b->paused);
    return 0;
}

/* ---- the command link. Stock sends a word only while HSK0 is low and READS whenever it is high (FUN_20118e68
 * state 1 -> the read path), so a reply nobody asked this code for never blocks a word: the answer to a poll
 * 80000000 (a class-1 status word from the running program), words queued at the program's start. dl_send() of
 * the probes gives up with DL_E_BUSY instead; hence: read what is waiting before a word or a block of words, and
 * once more after a moment (an answer becomes ready some tens of us after the word that caused it). */
static void dl_drain(void)
{
    uint32_t v = 0;
    for (int i = 0; i < 16 && dl_hsk0(); i++) { if (dl_poll(&v) != DL_OK) break; pr_printf("ifdsp: reply word %08x", v); }
}
void dl_settle(void) { dl_drain(); pr_delay_us(300); dl_drain(); }
int dl_word(uint32_t w)                      /* dl_send, a waiting reply read first */
{
    int r = DL_E_BUSY;
    for (int i = 0; i < 3 && r == DL_E_BUSY; i++) { dl_drain(); r = dl_send(w); }
    return r;
}
int dl_ident(unsigned rec, unsigned half, uint32_t *v)
{
    int r = DL_E_BUSY;
    dl_settle();
    for (int i = 0; i < 3 && r == DL_E_BUSY; i++) { dl_drain(); r = dl_identity(rec, half, v); }
    return r;
}
const char *dl_why(int r) { return r == DL_E_BUSY ? "HSK0 stays high" : r == DL_E_SHIFT ? "RSPI3 does not shift" : r == DL_E_REFUSED ? "refused by the guard" : "no reply"; }
void ver3(char *o, uint32_t v)                               /* F0333036 -> "3.06" (stock FUN_2011955c) */
{
    char a = (char)(v >> 16), b = (char)(v >> 8), d = (char)v;
    o[0] = a >= 0x20 && a < 0x7F ? a : '?'; o[1] = '.'; o[2] = b >= 0x20 && b < 0x7F ? b : '?'; o[3] = d >= 0x20 && d < 0x7F ? d : '?'; o[4] = 0;
}

/* ==================================================================== receiver bring-up (was main/diag/m_ifdsp_glue.h) */
/* module m_ifdsp - the two entry points the receiver (main/diag/m_ifdsp.c) needs from the bring-up above
 * (FPGA configuration + SHARC boot).
 * The receiver may stay on across console commands while other tests of group dsp run in between (they reset
 * FPGA and DSP and save / restore PIBC themselves): the port set of BEFORE the receiver is kept here. */
static uint16_t mif_pibc[5];
int mif_bringup(struct tctx *c, int *st, uint32_t *boot_bytes)
{
    struct shb b;
    if (!dsp_begin(c, st)) return 0;
    for (int i = 0; i < 5; i++) mif_pibc[i] = pibc_was[i];
    if (!dsp_ifboot(c, st, &b)) { dsp_end(); return 0; }
    if (boot_bytes) *boot_bytes = b.count;
    return 1;
}
void mif_teardown(void)
{
    for (int i = 0; i < 5; i++) pibc_was[i] = mif_pibc[i];
    dsp_end();
}

/* ---- for the transmit module (main/diag/m_tx.c): the IF-DSP booted with the command link open / everything off again ---- */
int m_tx_dsp_boot(struct tctx *c)
{
    struct shb b; uint32_t id = 0; int st = T_FAIL;
    /* boot sources from the SD card (module m_boot, RAM) only as an allow-listed TRANSMIT pair (08M, m_boot.c tx_pairs: our
     * FPGA + our IF-DSP together); a mixed or receive-only set is refused here as well as in m_tx start() */
    if ((MB_FPGA->len || mb_dsp_len) && !mb_tx_pair(0, 0))
        return t_fail(c, MB_FPGA->len && mb_dsp_len ? "the SD-card images are not an allow-listed TX pair"
                         : MB_FPGA->len ? "a bitstream from the SD card is the FPGA boot source: `fpga load icom` first"
                         : "a program from the SD card is the IF-DSP boot source: `dsp load icom` first");
    if (!dsp_begin(c, &st)) return st;
    if (!dsp_ifboot(c, &st, &b)) { dsp_end(); return st; }
    dl_init();
    if (dl_ident(0, 0, &id) != DL_OK) { dl_off(); dsp_end(); return t_fail(c, "IF-DSP started but gives no identity answer"); }
    dl_settle();
    return 0;
}
void m_tx_dsp_quit(void) { dl_off(); dsp_end(); }

/* ==================================================================== audio session (was main/diag/m_audio_glue.h) */
/* module AUDIO - what main/diag/m_audio_dsp.c needs from the bring-up and link helpers above for a session of its OWN, i.e.
 * when the receiver (main/diag/m_ifdsp.c) is not on. One copy of pibc_was[] (the saved port set) for every session. */
int maud_boot(char *why, int cap, uint32_t *id)     /* 0 ok; 1 rails / idle set; 2 no DSP image (skip); 3 boot failed; 4 no identity */
{
    static struct tctx c;
    struct shb b; int st = T_FAIL, r;
    c.msg[0] = 0;
    if (!dsp_begin(&c, &st)) { snprintf_(why, cap, "%s", c.msg); return 1; }
    if (!dsp_ifboot(&c, &st, &b)) { dsp_end(); snprintf_(why, cap, "%s", c.msg); return st == T_SKIP ? 2 : 3; }
    dl_init(); dl_sent = dl_refused = 0;
    if ((r = dl_ident(0, 0, id)) != DL_OK) {
        dl_off(); dsp_end();
        snprintf_(why, cap, "IF-DSP started but gives no identity answer (%s)", dl_why(r));
        return 4;
    }
    dl_settle();
    return 0;
}
int  maud_word(uint32_t w) { return dl_word(w); }   /* dl_send (receive-only guard), a waiting reply read first */
void maud_settle(void) { dl_settle(); }
const char *maud_why(int r) { return dl_why(r); }
void maud_ver(char *o, uint32_t id) { ver3(o, id); }
void maud_quit(void) { dl_off(); dsp_end(); }       /* link closed, FPGA and DSPs back in reset, idle pin set */
void maud_quiet(void) { dl_off(); dsp_quiet(); }    /* after a CPU fault (the rails are off already) */

/* ==================================================================== module m_boot hardware side (was main/diag/m_boot_glue.h) */
/* module m_boot - the hardware side of `ic553 backup`, `fpga load`, `dsp load`, `fpga disc` (commands, files and
 * guards: main/diag/m_boot.c; description: main/diag/M_BOOT.md). It uses the verified bring-up above (dsp_begin / dsp_end, dsp_fpga, dsp_ifboot, the IC553 read of the probes).
 *
 * IC553 is only READ here, as everywhere in this image: opcodes 03 / 9F through df_flash_begin(), which refuses
 * every other one. There is no write-enable, program or erase opcode in this file, and none can be made from it:
 * the one place where the flash is selected without a READ is mb_sharc_ram(), and there its data input SI = RBT_DO
 * is held LOW for the whole time, so the only opcode it can decode is 00 (see there).
 *
 * Wiring this file relies on, read from the service manual (PDF page, region in points for tools/smview.sh crop):
 *   p83 740 600 260 170   IC553 pin 5 SI = RBT_DO, pin 6 SCK = RBT_CK, WP# and HOLD# on 3R3V; pin 1 CE# and
 *                         pin 2 SO are drawn as unnamed stubs (taken as RBT_CS / RBT_DI: the only nets left of the bus)
 *   p83 735 150 230 135   IC521 H2 DATA0 = RBT_DI, H1 DCLK = RBT_CK, F4 nSTATUS = RBT_ST, H5 nCONFIG = RBT_CFG,
 *                         all without a series resistor
 *   p85 500 410 130 62    CPU P20 P4_0 = RBT_CK, P22 P4_1 = RBT_CS, P21 P4_2 = RBT_DO, N22 P4_3 = RBT_DI, K20 P4_8 = DRESDD
 *   p85 500 262 130 100   CPU F21 P2_2 = RBT_CFG, G20 P2_3 = RBT_ST, C22 P2_7 = RBT_BT, C21 P2_9 = FRM (R735 22R),
 *                         AB6 P3_0 = DSPCK (R704), AA7 P3_1 = DSPCS (R705), Y7 P3_2 = DSPR (R706), AA6 P3_3 = DSPX
 *   p85 (word list)       P7_5 = DRESD;   p81 880 465 270 100: R325 47k pulls DRESD up (fpga/M2_DISCOVERY.md 1.2)
 * Not in the drawing, assumptions [A] that only the radio can settle:
 *   - that ICOM's FPGA in boot select 1 passes RBT_CK / RBT_DI on to the SHARC when the CPU drives them as port
 *     pins exactly as it does for RSPI4 (the same wires; fpga/SPEC.md 5 takes RBT_CS_IF = RBT_CS there, which is
 *     why RBT_CS is held low during the stream, as stock's SSL is);
 *   - IS25LP016D: opcode 00 is no instruction and leaves SO high-impedance (data sheet, recalled, not checked);
 *     mb_sharc_ram() therefore LOOKS at RBT_DI before it drives it. */

/* ---- boot sources ---- */
int mb_fpga_src(void) { return MB_FPGA->len != 0; }
int mb_dsp_src(void) { return mb_dsp_len != 0; }
uint8_t *mb_fpga_buf(void) { return MB_FPGA->data; }
uint8_t *mb_dsp_buf(void) { return mb_dsp_data; }
uint32_t mb_crc(uint32_t crc, const uint8_t *p, uint32_t n) { return df_crc(crc, p, n); }      /* running state: start and end with ~ */
void mb_fpga_set(uint32_t len, uint32_t crc)        /* len 0 = IC553 region 3 (ICOM's bitstream) again */
{
    extern uint32_t mb_dbg_version_seen;
    if (!len || crc != MB_FPGA->crc) mb_dbg_version_seen = 0;               /* the VERSION seen by `fpga dbg` belongs to that bitstream */
    MB_FPGA->magic = len ? DF_IMG_MAGIC : 0; MB_FPGA->len = len; MB_FPGA->crc = crc; MB_FPGA->flags = 0;    /* flags 0: plain .rbf, LSB first */
}
void mb_dsp_set(uint32_t len, uint32_t crc) { mb_dsp_len = len; mb_dsp_crc = crc; }
uint32_t mb_fpga_crc(void) { return MB_FPGA->crc; }
uint32_t mb_dsp_crc_now(void) { return mb_dsp_crc; }
uint32_t mb_fpga_length(void) { return MB_FPGA->len; }
uint32_t mb_dsp_length(void) { return mb_dsp_len; }

/* ---- FPGA from the image in RAM, passive serial bit-banged: DCLK = P4_0, DATA0 = P4_3 as port outputs, IC553
 * deselected by RBT_CS high for the whole time (its SO is then high-impedance), RBT_DO high. The pin use is the
 * probe's df_fpga_config_ram(); the sequence follows the device data (fpga/DATASHEET_CHECK.md 5.2, Cyclone 10 LP
 * data sheet table 40 for the 1.0 V core, handbook 6.1.2.1 / 6.3.2):
 *   - nCONFIG has been low since before PWRS rose (idle set) and for more than 10 ms after (rails_get 60 ms +
 *     dsp_begin 30 ms): power-on reset is over, 1R8V (MSEL2) is up
 *   - nCONFIG low pulse 100 us (>= 500 ns); nSTATUS and CONF_DONE must then read low
 *   - nCONFIG high; nSTATUS must be high within 1 ms (device: 230 us at most) - else ABORT before any DCLK
 *   - first DCLK edge 300 us after nSTATUS was seen high (>= 230 us after nCONFIG high, >= 2 us after nSTATUS high)
 *   - DCLK: every level is written twice, so the data is on the pin for one whole register write before the rising
 *     edge (set-up 8 ns) and DCLK is high / low for at least one write each (>= 6.4 ns, <= 66 MHz) [A: a port
 *     write takes longer than 8 ns; the port block hangs on the 33 MHz peripheral bus]; LSB of each byte first
 *   - nSTATUS low at any check (every 64 bytes and after the last byte) = the device rejected the data: ABORT
 *   - all bytes sent and CONF_DONE still low after MB_TAIL more ff bytes: ABORT (handbook: "the external device
 *     must reconfigure"; a low nSTATUS pulse may be too short to be seen by polling). The tail is LARGE on purpose:
 *     a file holds the used length of the stream (trailing ff stripped, as `ic553 extract` writes it), but the device
 *     takes more. Radio 2026-12-08 (out/radio2/fpga_ram.txt): ICOM's FPGA_I.RBF has 348812 bytes; the stock path from
 *     IC553 saw CONF_DONE after 348888 bytes (8-byte chunks), so the part needs 348881 .. 348888, i.e. 69 .. 76 bytes
 *     past the file; a tail of 64 failed ("348876 bytes clocked"). ff is exactly what IC553 supplies behind the used
 *     length (the region is erased there), so the tail is the stock stream, not an invention. 4096 bytes = 50 x the
 *     need seen; a few ms of extra clocking when a stream never finishes
 *   - after CONF_DONE: DF_POST_CLOCKS more bytes of clock (>= 2 falling edges start the initialisation), DATA0
 *     released; then 100 ms as stock waits (>= 650 us tCD2UM) before anything uses the design
 * The image CRC is checked again before the first clock. */
#define MB_TAIL 4096u                   /* ff bytes after the file before "CONF_DONE still low" (see above: radio needs 69..76) */
const char *mb_fpga_why(void) { return mb_cfg_why; }
static void mb_dclk_byte(uint32_t v)
{
    const uint32_t ck = P4_RBT_CK, d0 = P4_RBT_DI;
    for (int i = 0; i < 8; i++) {
        uint32_t lo = ((ck | d0) << 16) | ((v >> i) & 1u ? d0 : 0), hi = (ck << 16) | ck;
        REG32(GPIO_PSR(4)) = lo; REG32(GPIO_PSR(4)) = lo;
        REG32(GPIO_PSR(4)) = hi; REG32(GPIO_PSR(4)) = hi;
    }
}
static int mb_fpga_ram(struct df_cfg *c)
{
    const struct df_img *im = MB_FPGA; uint32_t t0 = pr_ms(), n = 0, crc = 0xFFFFFFFFu;
    const uint32_t ck = P4_RBT_CK, d0 = P4_RBT_DI;
    pr_memset(c, 0, sizeof *c);
    mb_cfg_why = "no bitstream image in RAM";
    if (im->magic != DF_IMG_MAGIC || im->len < 0x1000u || im->len > MB_FPGA_MAX) return 0;
    for (n = 0; n < im->len; n += 0x1000u) { crc = df_crc(crc, im->data + n, im->len - n < 0x1000u ? im->len - n : 0x1000u); pr_wdt_feed(); }
    mb_cfg_why = "bitstream image in RAM changed (CRC)";
    if (~crc != im->crc) return 0;
    c->crc = im->crc;
    psr(2, P2_RBT_CFG, 0);
    pr_delay_us(100);
    mb_cfg_why = "nSTATUS / CONF_DONE not low with nCONFIG low";
    if (pin(2, P2_RBT_ST) || pin(2, P2_RBT_BT)) return 0;
    rmw16(GPIO_PMC(4), 0xFu, 0);
    psr(4, P4_RBT_CS | P4_RBT_DO | ck | d0, P4_RBT_CS | P4_RBT_DO);
    rmw16(GPIO_PM(4), P4_RBT_CS | P4_RBT_DO | ck | d0, 0);                      /* CE# high first: the flash stays off the DATA0 line */
    psr(2, P2_RBT_CFG, P2_RBT_CFG);
    mb_cfg_why = "nSTATUS not high within 1 ms of nCONFIG high";
    for (n = 0; n < 20u && !pin(2, P2_RBT_ST); n++) pr_delay_us(50);
    if (!pin(2, P2_RBT_ST)) { n = 0; goto out; }                                /* (no DCLK was given: 0 bytes clocked) */
    n = 0;
    pr_delay_us(300);
    mb_cfg_why = "all bytes sent, CONF_DONE still low";
    for (n = 0; n < im->len + MB_TAIL; n++) {
        mb_dclk_byte(n < im->len ? im->data[n] : 0xFFu);
        if (REG16(GPIO_PPR(2)) & P2_RBT_BT) { c->done = 1; c->clocked = n + 1u; break; }
        if ((n & 0x3Fu) == 0x3Fu || n + 1u == im->len) {
            pr_wdt_feed();
            if (!(REG16(GPIO_PPR(2)) & P2_RBT_ST)) { c->nstatus_fell = 1; mb_cfg_why = "nSTATUS fell: the device rejected the data"; break; }
            if ((n & 0x1FFFu) == 0x1FFFu && pr_poll() != PR_RUN) { mb_cfg_why = "aborted"; break; }
        }
    }
    if (!c->done && !c->nstatus_fell && !(REG16(GPIO_PPR(2)) & P2_RBT_ST)) { c->nstatus_fell = 1; mb_cfg_why = "nSTATUS fell: the device rejected the data"; }
    if (c->done) {
        rmw16(GPIO_PM(4), 0, d0);                                               /* DATA0 released (R584 holds it high) */
        for (uint32_t i = 0; i < DF_POST_CLOCKS; i++) { mb_dclk_byte(0xFFu); if ((i & 0x3Fu) == 0) pr_wdt_feed(); }
    }
out:
    psr(4, ck, 0);
    rmw16(GPIO_PM(4), 0, P4_RBT_CS | P4_RBT_DO | ck | d0);                      /* the four RBT pins inputs again: R583..R586 hold them */
    if (!c->done) { if (!c->clocked) c->clocked = n; df_fpga_reset(); }
    c->t_ms = pr_ms() - t0;
    if (c->done) pr_delay_ms(100);
    return c->done;
}

/* ---- SHARC boot stream from RAM, bit-banged on the wires RSPI4 uses for it: stock FUN_2011d3e0 as ifdsp_stream()
 * above has it (same bounds, same HSK0 / HSK1 rules), with the data taken from mb_dsp_data instead of the flash.
 * Stock: READ 03 04 00 08 with SSL low, the SHARC listens to the flash output. Here: RBT_CS low (the SHARC's
 * select behind the FPGA [A]), which also selects IC553 - so RBT_DO (its SI) is driven LOW and stays low: the
 * flash decodes opcode 00, no instruction, and keeps SO high-impedance [A, data sheet]; whatever follows on SI is
 * all zeroes too, so no write-enable (06) or any other opcode can ever be formed. Before RBT_DI is driven the 32
 * clocks stock spends on the command are given with RBT_DI as an INPUT and the line is read at every clock:
 * with nobody driving it R584 holds it high; one low sample = something drives DATA0 -> nothing is driven, the
 * boot is given up. Words after the end of the file are ff, what the erased flash behind ICOM's stream gives. */
static void mb_bb_byte(uint32_t v)
{
    const uint32_t ck = P4_RBT_CK, d0 = P4_RBT_DI;
    for (int i = 7; i >= 0; i--) {
        REG32(GPIO_PSR(4)) = ((ck | d0) << 16) | ((v >> i) & 1u ? d0 : 0);     /* clock low + data, MSB first as the flash sends it */
        REG32(GPIO_PSR(4)) = (ck << 16) | ck;                                   /* rising edge: sampled */
    }
}
static void mb_bb_release(void)
{
    psr(4, P4_RBT_CK, 0);
    rmw16(GPIO_PM(4), 0, P4_RBT_DI);                                            /* data line first */
    psr(4, P4_RBT_CS, P4_RBT_CS);                                               /* IC553 (and the SHARC's select) deselected */
    rmw16(GPIO_PM(4), 0, 0xFu);                                                 /* the four RBT pins inputs again (pull-ups R583..R586) */
}
static int mb_sharc_ram(struct shb *b)
{
    uint32_t t0, pos = 0, hsk1_low = 0, done = 0, p7, it = 0, low = 0; int k;
    b->count = b->ms = b->paused = 0; b->accepted = 0; b->why = "boot image in RAM changed (CRC)";
    if (~df_crc(0xFFFFFFFFu, mb_dsp_data, mb_dsp_len) != mb_dsp_crc) return 0;
    b->why = "RSPI3 does not shift (boot select word)";
    if (!df_mux(1, 1)) return 0;
    pr_delay_us(1000);
    rmw16(GPIO_PMC(4), 0xFu, 0);
    psr(4, 0xFu, P4_RBT_CS);                                                    /* CS high, DO low, CK low, (DI latch low, still an input) */
    rmw16(GPIO_PM(4), P4_RBT_CS | P4_RBT_DO | P4_RBT_CK, 0);
    rmw16(GPIO_PIBC(4), 0, P4_RBT_DI);
    psr(4, P4_RBT_CS, 0);                                                       /* selected: IC553 sees SI low = opcode 00 */
    for (int i = 0; i < 32; i++) {
        psr(4, P4_RBT_CK, P4_RBT_CK);
        if (!pin(4, P4_RBT_DI)) low++;
        psr(4, P4_RBT_CK, 0);
    }
    if (low) {
        mb_bb_release();
        pr_printf("sharc: RBT_DI read low at %u of 32 clocks with IC553 selected and SI low: the line is driven - not used", low);
        b->why = "RBT_DI is driven by another part (IC553 answers opcode 00?): stream not sent";
        return 0;
    }
    psr(4, P4_RBT_DI, 0); rmw16(GPIO_PM(4), P4_RBT_DI, 0);                      /* now the CPU drives the data line */
    psr(7, P7_DRESD, P7_DRESD);                                                 /* SHARC out of reset */
    pr_delay_us(500);
    pr_printf("sharc: reset released, HSK0=%u HSK1=%u; clocking the boot stream from RAM (%u bytes, crc %08x)", pin(7, P7_HSK0), pin(7, P7_HSK1), mb_dsp_len, mb_dsp_crc);
    t0 = pr_ms();
    b->why = "no end of the stream within 10 s";
    for (;;) {
        for (int i = 0; i < 4; i++, pos++) mb_bb_byte(pos < mb_dsp_len ? mb_dsp_data[pos] : 0xFFu);
        if ((++it & 0xFFu) == 0) {
            if (pr_poll() != PR_RUN) { b->why = "test time over"; break; }
            if (pr_ms() - t0 >= SHARC_MAX_MS) break;
        }
        p7 = REG16(GPIO_PPR(7));
        if (!(p7 & P7_HSK1)) { hsk1_low = 1; break; }
        if (!(p7 & P7_HSK0)) {
            if (++b->paused > SHARC_MAX_PAUSES) { b->why = "too many HSK0 pauses"; break; }
            if ((k = hsk_wait(2000)) == 2) { hsk1_low = 1; break; }
            if (!k) { b->why = pr_quit() ? "test time over" : "HSK0 stayed low for 2 s (HSK1 high)"; break; }
            continue;                                                           /* (stock: the word after a pause is not counted) */
        }
        if (b->count >= SHARC_BYTES) { done = 1; break; }
        b->count += 4;
    }
    if (done && !hsk1_low) hsk1_low = (uint32_t)df_wait_pin(7, P7_HSK1, 0, 500);
    mb_bb_release();
    b->ms = pr_ms() - t0;
    pr_printf("sharc: %x bytes clocked from RAM in %u ms, %u HSK0 pauses, %s, HSK1 %s", b->count, b->ms, b->paused,
              done ? "stream complete" : "stream NOT complete", hsk1_low ? "went low (boot accepted)" : "stayed high");
    if (!done && !hsk1_low) return 0;
    if (!b->count) { b->why = "HSK1 was low before a word was clocked (no boot)"; return 0; }
    b->accepted = hsk1_low != 0;                                                /* from here on a failure leaves a program that was taken */
    if (pr_quit()) { b->why = "test time over"; return 0; }
    if (!df_mux(2, 1)) { b->why = "RSPI3 does not shift (boot select 2)"; return 0; }
    if (!df_wait_pin(7, P7_HSK1, 1, 2000)) { b->why = "HSK1 not high within 2 s of boot select 2"; return 0; }
    pr_printf("sharc: HSK1 high after boot select 2 (HSK0=%u)", pin(7, P7_HSK0));
    return 1;
}

/* ---- a session of this module: PWRS taken, the group's frame (inputs on, FPGA and both DSPs in reset) ---- */
static struct tctx mb_c;
static int mb_open(char *why, int cap)
{
    int st = T_FAIL;
    mb_c.msg[0] = 0;
    if (!rails_get()) { snprintf_(why, cap, "PWRS refused by the rail interlock (SCTXS not low?)"); return 0; }
    if (!dsp_begin(&mb_c, &st)) { rails_put(); snprintf_(why, cap, "%s", mb_c.msg); return 0; }
    return 1;
}
static void mb_close(void) { dsp_end(); rails_put(); }
void mb_fault_quiet(void)
{
    dsp_quiet();
    rmw16(GPIO_PM(3), 0, P3_DSPCK | P3_DSPCS | P3_DSPR);                        /* the read-out pins of `fpga disc`: inputs, nothing driven */
    rmw16(GPIO_PMC(3), P3_DSPCK | P3_DSPCS | P3_DSPR, 0);                       /* into an FPGA without supply */
}
         /* after a CPU fault inside a command of this module (rails are off already) */

/* ---- ic553 backup: the whole flash into RAM, twice (the second pass only for its CRC). FPGA held in reset by
 * nCONFIG low (all its pins released: p83, RBT_CFG has R582 to ground), both DSPs in reset: nobody else can be
 * on the bus. 0 ok; 1 rails; 2 FPGA not in reset; 3 bus dead / RSPI4 stuck; 4 the two passes differ; 5 aborted */
int mb_ic553_read(uint8_t *buf, struct mb_bk *r, char *why, int cap)
{
    uint8_t h[16]; int rc = 0, k, n = 0;
    memset(r, 0, sizeof *r);
    if (!mb_open(why, cap)) return 1;
    if (pin(2, P2_RBT_CFG) || pin(2, P2_RBT_BT)) { rc = 2; snprintf_(why, cap, "FPGA is not held in reset (nCONFIG %u CONF_DONE %u): bus not free", pin(2, P2_RBT_CFG), pin(2, P2_RBT_BT)); goto out; }
    r->jedec = df_flash_id();
    for (int i = 0; i < 4; i++) {
        if ((k = ic553_head(reg_start[i], h)) < 0) { rc = 3; snprintf_(why, cap, "RSPI4 stopped shifting while reading IC553"); goto out; }
        if (k) { r->blank = k; r->tag[i][0] = '-'; r->tag[i][1] = 0; } else { n++; tag_of(r->tag[i], h); }
    }
    if (!n) { rc = 3; snprintf_(why, cap, "IC553 does not answer READ (every region reads %s; JEDEC %06x)", r->blank == 1 ? "ff.." : "00..", r->jedec); goto out; }
    r->crc = ~df_flash_read(0, buf, 0x200000u, 0xFFFFFFFFu, &r->used);
    if (df_flash_stuck) { rc = 3; snprintf_(why, cap, "RSPI4 stopped shifting during the read"); goto out; }
    if (pr_quit()) { rc = 5; snprintf_(why, cap, "aborted from the console"); goto out; }
    r->crc2 = ~df_flash_read(0, 0, 0x200000u, 0xFFFFFFFFu, 0);
    if (df_flash_stuck || pr_quit()) { rc = df_flash_stuck ? 3 : 5; snprintf_(why, cap, "second pass: %s", df_flash_stuck ? "RSPI4 stopped shifting" : "aborted from the console"); goto out; }
    if (r->crc != r->crc2) { rc = 4; snprintf_(why, cap, "two reads differ: crc32 %08x, then %08x - no file written", r->crc, r->crc2); }
out:
    mb_close();
    return rc;
}

/* ---- trial of a boot source right after `fpga load` / `dsp load`: what the tests `fpga` / `ifdsp` do ---- */
int mb_fpga_trial(char *msg, int cap)
{
    struct df_cfg cfg; int st = T_FAIL, back;
    if (!mb_open(msg, cap)) return 0;
    if (!dsp_fpga(&mb_c, &st, &cfg, 0)) { mb_close(); snprintf_(msg, cap, "%s", mb_c.msg); return 0; }
    df_fpga_reset();
    back = df_wait_pin(2, P2_RBT_BT, 0, 100);
    mb_close();
    if (!back) { snprintf_(msg, cap, "configured after %u bytes, but CONF_DONE stays high with nCONFIG low", cfg.clocked); return 0; }
    snprintf_(msg, cap, "CONF_DONE after %u bytes, %u ms; nCONFIG low -> 0", cfg.clocked, cfg.t_ms);
    return 1;
}
/* keep: a failure AFTER the SHARC took the stream (HSK1 went low) leaves it running - DRESD high, FPGA configured, the
 * boot-select word 2 sent, PWRS + watchdog guard held - for `dsp pins` / `dsp word`; MB_KEPT is returned. Everything else
 * (success, a failure before the boot was taken) ends as before: FPGA and DSP in reset, rails off. */
uint32_t mb_keep_ms = 600000u;                      /* the longest a kept program runs (m_boot_poll); a variable for the emulator test */
static uint32_t mb_kept_t0;
int mb_dsp_kept(void) { return mb_kept; }
uint32_t mb_kept_ms(void) { return mb_kept ? pr_ms() - mb_kept_t0 : 0; }
static int mb_keep_now(void) { mb_kept = 1; mb_kept_t0 = pr_ms(); return MB_KEPT; }
void mb_keep_close(void)                            /* reset + rails reference given back (the rails may be gone already: a fault) */
{
    if (!mb_kept) return;
    mb_kept = 0;
    if (rails_pwrs_is_on()) mb_close(); else dsp_quiet();
}
int mb_dsp_trial(char *msg, int cap, int keep)
{
    struct shb b = { 0 }; uint32_t v[6] = { 0 }; char p[5], f[5], d[5]; int st = T_FAIL, r = DL_OK, n;
    if (!mb_open(msg, cap)) return 0;
    if (!dsp_ifboot(&mb_c, &st, &b)) {
        snprintf_(msg, cap, "%s", mb_c.msg);
        if (keep && b.accepted) return mb_keep_now();
        mb_close(); return 0;
    }
    dl_init();
    for (n = 0; n < 6 && !pr_quit(); n++) {
        if ((r = dl_ident((unsigned)n >> 1, (unsigned)n & 1u, &v[n])) != DL_OK) break;
        bg_poll();
    }
    dl_off();
    if (n < 6) {
        snprintf_(msg, cap, "program started (HSK1 high, 0x%x boot bytes) but identity word %d of 6: %s", b.count, n + 1, r == DL_OK ? "aborted" : dl_why(r));
        if (keep) return mb_keep_now();
        mb_close(); return 0;
    }
    mb_close();
    ver3(p, v[0]); ver3(f, v[2]); ver3(d, v[4]);
    snprintf_(msg, cap, "IF-DSP runs: program %s, FPGA %s, data %s (0x%x boot bytes, %u pauses)", p, f, d, b.count, b.paused);
    return 1;
}

/* ---- fpga disc: the read-out port of the listen-only discovery bitstream (fpga/M2_DISCOVERY.md 5), bit-banged:
 * SPI mode 0, MSB first, DSPCK = P3_0 (idle low), DSPCS = P3_1 (idle high), DSPR = P3_2 as port outputs, the
 * answer on FRM = P2_9, a port INPUT for the whole time (never SSIWS0, never an output: M2_DISCOVERY 2.6).
 * RSPI3 is never enabled while that bitstream is loaded and no frame starts with anything but a7 (except the one
 * deliberate wrong-magic frame, 5a, whose answer must be ffffffff). Both DSP resets are DRIVEN low throughout
 * (DRESD has R325 47k to 3R3V: an input would release the SHARC) and checked on the port registers first. ---- */
#define DISC_MAGIC   0xA7u
#define DISC_ID      0x705D15C1u
#define DISC_VERSION_FIX 0x4D320040u     /* "M2" .. 0x40 channels; the revision byte changes with every build of the bitstream:
                                          * the caller may give the whole word it expects (fpga/model/m2_map.py VERSION) */
static void disc_byte(uint32_t v)
{
    for (int i = 7; i >= 0; i--) {
        REG32(GPIO_PSR(3)) = ((P3_DSPCK | P3_DSPR) << 16) | ((v >> i) & 1u ? P3_DSPR : 0);
        REG32(GPIO_PSR(3)) = (P3_DSPCK << 16) | P3_DSPCK;
    }
}
static uint32_t disc_word_in(void)                  /* FRM changes on falling edges: sampled before each rising edge */
{
    uint32_t v = 0;
    for (int i = 0; i < 32; i++) {
        REG32(GPIO_PSR(3)) = (P3_DSPCK << 16);
        v = (v << 1) | pin(2, B(9));
        REG32(GPIO_PSR(3)) = (P3_DSPCK << 16) | P3_DSPCK;
    }
    return v;
}
static void disc_word_out(uint32_t w) { disc_byte(w >> 24); disc_byte(w >> 16); disc_byte(w >> 8); disc_byte(w); }
static void disc_frame(uint32_t magic, uint32_t addr, int write, uint32_t *w, int n)
{
    psr(3, P3_DSPCS, 0);
    disc_byte(magic); disc_byte((write ? 0x80u : 0u) | (addr & 0x7Fu));
    for (int i = 0; i < n; i++) { if (write) disc_word_out(w[i]); else w[i] = disc_word_in(); }
    psr(3, P3_DSPCK | P3_DSPR, 0);
    psr(3, P3_DSPCS, P3_DSPCS);
}
static uint32_t disc_rd(uint32_t addr) { uint32_t v = 0; disc_frame(DISC_MAGIC, addr, 0, &v, 1); return v; }
static void disc_wr(uint32_t addr, uint32_t v) { disc_frame(DISC_MAGIC, addr, 1, &v, 1); }
/* the design is still configured: CONF_DONE (P2_7) and nSTATUS (P2_3) both high. Read before every LEVEL poll, at
 * every step of a gate and while it is open. Either one low = the FPGA lost (or never kept) its configuration: from
 * then on DSPCK / DSPCS / DSPR would go into whatever the FPGA is now, so no further frame is sent.
 * phase: 1 after configuration, 2 LEVEL polls, 3 gate 100 ms, 4 gate 1 s (stored in the result block). */
static const char *const disc_phase[5] = { "", "after configuration", "LEVEL poll", "in the 100 ms gate", "in the 1 s gate" };
static int disc_alive(struct mb_disc *d, uint32_t phase, char *why, int cap)
{
    uint16_t p2 = REG16(GPIO_PPR(2));
    uint32_t cd = (p2 & P2_RBT_BT) != 0, ns = (p2 & P2_RBT_ST) != 0;
    if (cd && ns) return 1;
    d->lost = (cd ? 0u : 1u) | (ns ? 0u : 2u); d->lost_phase = phase;
    if (phase == 2) snprintf_(why, cap, "%s fell before LEVEL poll %u of %u: the FPGA lost its configuration - no further frames",
                              !cd && !ns ? "CONF_DONE and nSTATUS" : !cd ? "CONF_DONE" : "nSTATUS", d->polls + 1u, DISC_POLLS);
    else snprintf_(why, cap, "%s fell %s: the FPGA lost its configuration - no further frames",
                   !cd && !ns ? "CONF_DONE and nSTATUS" : !cd ? "CONF_DONE" : "nSTATUS", disc_phase[phase < 5u ? phase : 0u]);
    log_printf("disc: %s", why);
    return 0;
}
/* one gate; 0 = the configuration was lost (why set, nothing more sent) */
static int disc_gate(struct mb_disc *d, uint32_t phase, uint32_t ms, uint32_t *cnt, uint32_t *corr, uint32_t *status, uint32_t *gms, char *why, int cap)
{
    uint32_t t0, t1;
    if (!disc_alive(d, phase, why, cap)) return 0;
    disc_wr(2, 2); disc_wr(2, 0);                   /* CLR with the gate closed, then released */
    if (!disc_alive(d, phase, why, cap)) return 0;
    disc_wr(2, 1); t0 = pr_ms();
    while (pr_ms() - t0 < ms) {
        pr_wdt_feed();
        if (!disc_alive(d, phase, why, cap)) return 0;
        if (pr_ms() - t0 >= ms / 2u && status) { *status = disc_rd(3); status = 0; }
        bg_poll();
    }
    if (!disc_alive(d, phase, why, cap)) return 0;
    disc_wr(2, 0); t1 = pr_ms();
    if (!disc_alive(d, phase, why, cap)) return 0;
    disc_frame(DISC_MAGIC, 0x40, 0, cnt, 64);
    if (!disc_alive(d, phase, why, cap)) return 0;
    disc_frame(DISC_MAGIC, 0x08, 0, corr, 4);
    *gms = t1 - t0;
    return disc_alive(d, phase, why, cap);          /* (counters read while it was lost are not trusted either) */
}

/* Is the image in RAM ICOM's bitstream as THIS radio's IC553 holds it? Region 3 is read at run time (READ only, FPGA
 * held in reset by nCONFIG, both DSPs in reset: the session of mb_disc_run) and compared bit-reversed (.rbf order) with
 * the file. 1 = one is a prefix of the other (the file is ICOM's stream, or ICOM's stream with bytes behind it, or its
 * start: any of them would configure ICOM's design or a broken part of it); 0 = they differ inside both; -1 = region 3
 * cannot be read (erased, 00.., RSPI4 stuck, FPGA not in reset, aborted) - then ICOM's bitstream could not be put back
 * either. Reads 4 KiB at a time and stops at the first difference inside region 3's used length. */
static uint8_t mb_rev8(uint8_t v) { v = (uint8_t)((v >> 4) | (v << 4)); v = (uint8_t)(((v & 0xCC) >> 2) | ((v & 0x33) << 2)); return (uint8_t)(((v & 0xAA) >> 1) | ((v & 0x55) << 1)); }
static int mb_is_ic553_fpga(uint32_t *used_out)
{
    static uint8_t blk[0x1000];
    const uint8_t *f = MB_FPGA->data; const uint32_t len = MB_FPGA->len, end = 0x80000u - 8u;
    uint32_t used = 0, diff = 0xFFFFFFFFu; uint8_t h[16];
    *used_out = 0;
    if (pin(2, P2_RBT_CFG) || pin(2, P2_RBT_BT)) return -1;                     /* the FPGA must be off the bus */
    if (ic553_head(REG_FPGA, h)) return -1;                                     /* ff.. / 00.. / stuck */
    for (uint32_t o = 0; o < end; o += sizeof blk) {
        uint32_t n = end - o < sizeof blk ? end - o : (uint32_t)sizeof blk;     /* (0x7FFF8: every block a multiple of 4) */
        df_flash_stuck = 1;
        df_flash_read(REG_FPGA + 8u + o, blk, n, 0, 0);
        if (df_flash_stuck || pr_quit()) return -1;
        for (uint32_t i = 0; i < n; i++) {
            uint32_t p = o + i;
            if (blk[i] != 0xFFu) used = p + 1u;
            if (diff == 0xFFFFFFFFu && p < len && mb_rev8(blk[i]) != f[p]) diff = p;
        }
        if (diff != 0xFFFFFFFFu && used > diff) { *used_out = used; return 0; }     /* differs inside ICOM's stream */
        pr_wdt_feed();
    }
    *used_out = used;
    if (!used) return -1;
    return diff >= (used < len ? used : len);
}

/* 0 = the read-out ran (d filled, restore result in d); 1 rails; 2 resets not held; 3 configuration failed;
 * 4 link proof failed (no further frames were sent); 5 the configuration was lost during the read-out (no further
 * frames); 6 refused before anything was loaded: the file is IC553's own bitstream, or region 3 cannot be read.
 * ICOM's bitstream is loaded from IC553 again on EVERY path after the first nCONFIG pulse (3, 4, 5, 0), checked by
 * CONF_DONE, and the FPGA then goes back to reset with the idle pin set. */
int mb_disc_run(struct mb_disc *d, uint32_t want_version, char *why, int cap)
{
    struct df_cfg cfg; uint16_t pm3, pmc3, p3, pm2, pmc2, pibc2; int rc = 0, st = T_FAIL, k; uint32_t used = 0;
    if (!mb_open(why, cap)) return 1;
    psr(7, P7_DRESD, 0); rmw16(GPIO_PM(7), P7_DRESD, 0);                        /* both DSP resets driven low, whatever they were */
    psr(4, P4_DRESDD, 0); rmw16(GPIO_PM(4), P4_DRESDD, 0); rmw16(GPIO_PMC(4), P4_DRESDD, 0);
    if ((REG16(GPIO_PM(7)) & P7_DRESD) || (REG16(GPIO_P(7)) & P7_DRESD) || (REG16(GPIO_PM(4)) & P4_DRESDD) || (REG16(GPIO_P(4)) & P4_DRESDD) ||
        (REG16(GPIO_PMC(7)) & P7_DRESD)) {
        mb_close(); snprintf_(why, cap, "DRESD / DRESDD are not driven low (PM7 %04x P7 %04x PM4 %04x P4 %04x): nothing loaded", REG16(GPIO_PM(7)), REG16(GPIO_P(7)), REG16(GPIO_PM(4)), REG16(GPIO_P(4)));
        return 2;
    }
    if ((k = mb_is_ic553_fpga(&used)) != 0) {                                   /* P3_0..2 are ICOM's live command port in its design */
        mb_close();
        if (k > 0) snprintf_(why, cap, "this file is the bitstream in IC553 region 3 (ICOM's: %u bytes used there, %u in the file): frames on P3_0..2 would be commands to it; nothing loaded", used, MB_FPGA->len);
        else snprintf_(why, cap, "IC553 region 3 cannot be read (erased, bus dead, aborted): no comparison with ICOM's bitstream and no way back to it; nothing loaded");
        return 6;
    }
    pm3 = REG16(GPIO_PM(3)); pmc3 = REG16(GPIO_PMC(3)); p3 = REG16(GPIO_P(3));
    pm2 = REG16(GPIO_PM(2)); pmc2 = REG16(GPIO_PMC(2)); pibc2 = REG16(GPIO_PIBC(2));
    if (!mb_fpga_ram(&cfg)) {
        d->conf_done = 0; d->clocked = cfg.clocked; d->cfg_ms = cfg.t_ms; d->nstatus_fell = (uint32_t)cfg.nstatus_fell;
        snprintf_(why, cap, "%s (%u bytes clocked)", mb_cfg_why, cfg.clocked);
        rc = 3; goto restore;
    }
    d->conf_done = 1; d->clocked = cfg.clocked; d->cfg_ms = cfg.t_ms;
    /* read-out pins: P2_9 a port input with its buffer on; P3_0..2 port outputs CK low, CS high, R low; P3_3 input */
    rmw16(GPIO_PMC(2), B(9), 0); rmw16(GPIO_PM(2), 0, B(9)); rmw16(GPIO_PIBC(2), 0, B(9));
    rmw16(GPIO_PMC(3), 0xFu, 0);
    psr(3, P3_DSPCK | P3_DSPCS | P3_DSPR, P3_DSPCS);
    rmw16(GPIO_PM(3), P3_DSPCK | P3_DSPCS | P3_DSPR, P3_DSPX);
    pr_delay_us(200);
    if (!disc_alive(d, 1, why, cap)) { rc = 5; goto restore; }
    /* link proof: ID three times, VERSION, SCRATCH / NSCRATCH, a frame with a wrong first byte */
    for (int i = 0; i < 3; i++) d->id[i] = disc_rd(0);
    if (d->id[0] != DISC_ID || d->id[1] != DISC_ID || d->id[2] != DISC_ID) {
        snprintf_(why, cap, "ID word %08x %08x %08x, not %08x: unknown design - no further frames", d->id[0], d->id[1], d->id[2], DISC_ID);
        rc = 4; goto restore;
    }
    d->version = disc_rd(1);
    if (want_version ? d->version != want_version : (d->version & 0xFFFF00FFu) != DISC_VERSION_FIX) {
        if (want_version) snprintf_(why, cap, "VERSION %08x, not %08x - no further frames", d->version, want_version);
        else snprintf_(why, cap, "VERSION %08x is not 4d32xx40 (\"M2\", 64 channels) - no further frames", d->version);
        rc = 4; goto restore;
    }
    if (!disc_alive(d, 1, why, cap)) { rc = 5; goto restore; }                  /* (before the one WRITE of the proof) */
    disc_wr(4, 0x5AA5C33Cu); d->scratch = disc_rd(4); d->nscratch = disc_rd(5);
    if (!disc_alive(d, 1, why, cap)) { rc = 5; goto restore; }
    disc_frame(0x5Au, 0, 0, &d->badmagic, 1);
    if (d->scratch != 0x5AA5C33Cu || d->nscratch != ~0x5AA5C33Cu || d->badmagic != 0xFFFFFFFFu) {
        snprintf_(why, cap, "scratch test: wrote 5aa5c33c, read %08x / %08x; wrong-magic frame read %08x - no further frames", d->scratch, d->nscratch, d->badmagic);
        rc = 4; goto restore;
    }
    d->link_ok = 1;
    for (uint32_t i = 0; i < DISC_POLLS && !pr_quit(); i++) {                   /* irregular intervals: 50 us + i mod 7 x 13 us */
        if (!disc_alive(d, 2, why, cap)) { rc = 5; goto restore; }
        disc_frame(DISC_MAGIC, 6, 0, d->level[i], 2); d->polls = i + 1;
        pr_delay_us(50u + (i % 7u) * 13u); pr_wdt_feed();
    }
    if (!disc_gate(d, 3, 100, d->cnt[0], d->corr[0], &d->status_gate, &d->gate_ms[0], why, cap) ||
        !disc_gate(d, 4, 1000, d->cnt[1], d->corr[1], 0, &d->gate_ms[1], why, cap)) rc = 5;
restore:
    df_fpga_reset();                                                            /* nCONFIG low: every FPGA ball released at once */
    REG16(GPIO_P(3)) = (uint16_t)((REG16(GPIO_P(3)) & ~0x7u) | (p3 & 0x7u));    /* the read-out pins as the idle set had them */
    REG16(GPIO_PM(3)) = (uint16_t)((REG16(GPIO_PM(3)) & ~0xFu) | (pm3 & 0xFu));
    REG16(GPIO_PMC(3)) = (uint16_t)((REG16(GPIO_PMC(3)) & ~0xFu) | (pmc3 & 0xFu));
    REG16(GPIO_PM(2)) = (uint16_t)((REG16(GPIO_PM(2)) & ~B(9)) | (pm2 & B(9)));
    REG16(GPIO_PMC(2)) = (uint16_t)((REG16(GPIO_PMC(2)) & ~B(9)) | (pmc2 & B(9)));
    REG16(GPIO_PIBC(2)) = (uint16_t)((REG16(GPIO_PIBC(2)) & ~B(9)) | (pibc2 & B(9)));
    mb_fpga_set(0, 0);                                                          /* the source is IC553 again, whatever it was */
    pr_delay_ms(2);
    if (dsp_fpga(&mb_c, &st, &cfg, 0)) { d->restore_done = 1; d->restore_clocked = cfg.clocked; d->restore_crc = cfg.crc; }
    else { d->restore_done = 0; d->restore_clocked = cfg.clocked; log_printf("disc: restore from IC553 FAILED: %s", mb_c.msg); }
    df_fpga_reset();
    mb_close();
    return rc;
}

/* ---- dsp pins / dsp word: what the SHARC does with HSK0 (P7_6) and HSK1 (P7_7), read only. One sample of both pins
 * about every 10 us (port read + 10 us wait; the watchdog fed every ms), edges stored with their time. ---- */
static uint32_t mb_us(uint32_t c0) { return (pr_cycles() - c0) / 384u; }
uint32_t mb_hsk_sample(uint32_t us, struct mb_edge *e, uint32_t max, uint32_t *n_all, uint8_t *start, uint32_t *samples)
{
    uint16_t was = REG16(GPIO_PIBC(7));
    uint32_t c0, now, n = 0, k = 0, last_ms = 0, next;
    uint8_t lv, prev;
    rmw16(GPIO_PIBC(7), 0, P7_HSK0 | P7_HSK1);                                  /* input buffers on (reading only) */
    c0 = pr_cycles(); next = c0;
    prev = (uint8_t)((REG16(GPIO_PPR(7)) >> 6) & 3u);
    *start = prev;
    for (;;) {                                                                  /* paced by the cycle counter: one sample per 10 us
                                                                                 * (radio, read + pr_delay_us(10): 15 us) */
        now = mb_us(c0);
        if (now >= us) break;
        lv = (uint8_t)((REG16(GPIO_PPR(7)) >> 6) & 3u); k++;
        if (lv != prev) { if (n < max) { e[n].t_us = now; e[n].lv = lv; } n++; prev = lv; }
        if (now / 1000u != last_ms) { last_ms = now / 1000u; pr_wdt_feed(); }
        next += 3840u;                                                          /* 10 us at 384 MHz */
        while ((int32_t)(pr_cycles() - next) < 0) { }
    }
    REG16(GPIO_PIBC(7)) = was;
    *n_all = n; *samples = k;
    return now;
}
/* one word on RSPI3 exactly as df_mux() sends the boot-select words (df_rspi3_setup, four 8-bit frames, SPCMD0 0xE70C),
 * no HSK0 wait; only while a program is kept running (the guard on the word is the caller's, m_boot.c). 1 = shifted */
int mb_word(uint32_t w)
{
    if (!mb_kept) return 0;
    df_rspi3_setup();
    return df_rspi3_word(w, 0);
}
int mb_read_reply(uint32_t *v)                      /* HSK0 high = a reply waits: fetched by clocking ffffffff (dl_poll's read) */
{
    if (!mb_kept || !pin(7, P7_HSK0)) return 0;
    return df_rspi3_word(0xFFFFFFFFu, v) ? 1 : -1;
}

/* ---- fpga dbg: the debug block of OUR FPGA design (fpga/SPEC.md 4.5, fpga/rtl/dbg_port.v), read with the framing of the
 * discovery read-out above (disc_frame, magic A9): DSPCK / DSPCS / DSPR = P3_0..2 port outputs, FRM = P2_9 a port input,
 * RSPI3 off for the frame. Only while our own bitstream is the FPGA's source AND configured now (CONF_DONE, nSTATUS
 * high, PWRS on): ICOM's design has no read-out, and P3_0..2 are its command port. The pins (and RSPI3 / SSIF0's FRM)
 * are put back exactly as they were, so a running receiver goes on. Reads only: the address byte has bit 7 clear. */
#define DBG_MAGIC 0xA9u
#define DBG_ID    0x705DF0D1u
/* DIAG06Z: DSPCK / DSPCS / DSPR also reach the IF-DSP (IC202 DPI_P05 / P06 / P08, SM p81), and ICOM's program 3.06 takes
 * whatever comes there as 4-byte command records. A plain A9 frame (16 + 32 n clocks = 4 n + 2 bytes) shifted its record
 * alignment for good and its data phase gave it 00000000 records (word 00 with the receive bit cleared: radio, the audio
 * stayed dead after one `fpga dbg`). So every A9 frame here is padded to a multiple of 32 clocks (16 more after the data)
 * and DSPR carries, after the header `a9 aa`, the bytes `00 00` and then `a9 00 00 00` records: the DSP sees `a9 aa 00 00`,
 * `a9000000`, ... = an opcode it does not act on. Our design ignores DSPR after the header (dbg_port.v). Reading only. */
static void dbg_frame(uint32_t addr, uint32_t *w, int n)
{
    uint32_t total = 16u + 32u * (uint32_t)n + 16u, v = 0;
    psr(3, P3_DSPCS, 0);
    disc_byte(DBG_MAGIC); disc_byte(addr & 0x7Fu);
    for (uint32_t j = 16; j < total; j++) {
        uint32_t k = j >> 3, byte = (k & 3u) == 0 ? DBG_MAGIC : 0u, bit = byte >> (7u - (j & 7u)) & 1u;
        REG32(GPIO_PSR(3)) = ((P3_DSPCK | P3_DSPR) << 16) | (bit ? P3_DSPR : 0);     /* CK low, the record bit on DSPR */
        if (j < 16u + 32u * (uint32_t)n) {
            v = (v << 1) | pin(2, B(9));                                         /* FRM, valid while DSPCK is low */
            if (((j - 16u) & 31u) == 31u) { w[(j - 16u) >> 5] = v; v = 0; }
        }
        REG32(GPIO_PSR(3)) = (P3_DSPCK << 16) | P3_DSPCK;
    }
    psr(3, P3_DSPCK | P3_DSPR, 0);
    psr(3, P3_DSPCS, P3_DSPCS);
}
int mb_dbg_read(uint32_t w[MB_DBG_W], uint32_t *raw, char *why, int cap)
{
    uint16_t pm3, pmc3, p3, pm2, pmc2, pibc2; uint8_t spcr = 0; int rspi3_on = !(REG8(STBCR10) & B(4)), ext = 0;     /* module clock running */
    memset(w, 0, MB_DBG_W * 4u);
    if (!mb_fpga_src()) { snprintf_(why, cap, "the FPGA boot source is ICOM's bitstream (IC553): its design has no debug read-out (`fpga load <own .rbf>`)"); return 0; }
    if (!rails_pwrs_is_on() || !pin(2, P2_RBT_BT) || !pin(2, P2_RBT_ST)) {
        snprintf_(why, cap, "the FPGA is not configured now (PWRS %u, CONF_DONE %u, nSTATUS %u): start the receiver on it first (`ifdsp on`)",
                  rails_pwrs_is_on() ? 1u : 0u, pin(2, P2_RBT_BT), pin(2, P2_RBT_ST));
        return 0;
    }
    pm3 = REG16(GPIO_PM(3)); pmc3 = REG16(GPIO_PMC(3)); p3 = REG16(GPIO_P(3));
    pm2 = REG16(GPIO_PM(2)); pmc2 = REG16(GPIO_PMC(2)); pibc2 = REG16(GPIO_PIBC(2));
    if (rspi3_on) { spcr = SPCR(RSPI3); SPCR(RSPI3) = 0; }                      /* RSPI3 off (its registers only while it has a clock) */
    rmw16(GPIO_PMC(2), B(9), 0); rmw16(GPIO_PM(2), 0, B(9)); rmw16(GPIO_PIBC(2), 0, B(9));     /* FRM: port input */
    psr(3, P3_DSPCK | P3_DSPCS | P3_DSPR, P3_DSPCS);
    rmw16(GPIO_PM(3), P3_DSPCK | P3_DSPCS | P3_DSPR, P3_DSPX);                  /* CK low, CS high, R low as outputs; DSPX an input */
    rmw16(GPIO_PMC(3), 0xFu, 0);
    pr_delay_us(20);
    dbg_frame(0, w, MB_DBG_N);                                                  /* (aligned for the SHARC: see dbg_frame) */
    if (w[0] == DBG_ID && w[1] >= MB_DBG_V4) {                                  /* revision 4 on: words 32..40, the raw snapshot 64..95 */
        ext = 1;                                                                /* (an older bitstream is never asked for 32+) */
        dbg_frame(32, w + 32, w[1] >= MB_DBG_V11 ? 29 : w[1] >= MB_DBG_V10 ? 12 : 9);   /* 32..60 / 32..43 / 32..40 by revision (A9 padding as 06Z) */
        if (raw) dbg_frame(64, raw, 32);
    }
    psr(3, 0xFu, p3 & 0xFu);                                                   /* back: latch, direction, function, RSPI3 */
    REG16(GPIO_PM(3)) = pm3; REG16(GPIO_PMC(3)) = pmc3;
    REG16(GPIO_PIBC(2)) = pibc2; REG16(GPIO_PM(2)) = pm2; REG16(GPIO_PMC(2)) = pmc2;
    if (rspi3_on) SPCR(RSPI3) = spcr;
    if (w[0] != DBG_ID) { snprintf_(why, cap, "ID word %08x, not %08x: not our design's debug block (or no answer on FRM)", w[0], DBG_ID); return 0; }
    return ext ? 2 : 1;
}
/* the 16 words decoded (fpga/SPEC.md 4.5 table) */
void mb_dbg_show(const uint32_t *w, void (*pf)(const char *, ...))
{
    static const char *const route[4] = { "none", "SHARC boot", "run", "DV boot" };
    static const char *const rel[8] = { "none", "end of FINAL_INIT", "RBT_CS released", "unknown tag", "COUNT", "word limit", "?6", "?7" };
    static const char *const ph[8] = { "command", "kernel", "header", "header", "header", "payload", "?6", "?7" };
    uint32_t f = w[7], l = w[15];
    pf("fpga dbg: ID %08x VERSION %08x DC-DC %08x; last command word %08x", w[0], w[1], w[2], w[3]);
    pf("fpga dbg: route %u (%s), %u words committed, TX bit %u, 02 flag %u; %u dropped word frames, adc_opt %02x, A8 options %02x",
       w[4] & 3u, route[w[4] & 3u], w[4] >> 16, w[4] >> 4 & 1u, w[4] >> 3 & 1u, w[5] >> 16, w[5] >> 8 & 0xFFu, w[5] & 0xFFu);
    pf("fpga dbg: DSPCS falling %u, DSPCK rises with DSPCS low %u", w[6] >> 16, w[6] & 0xFFFFu);
    pf("fpga dbg: route-1 follower: %u entries, release reason %u (%s), phase %u (%s), RBT_CS seen low %u, SPI_DS_I asserted %u, last word %u,",
       f >> 28, f >> 25 & 7u, rel[f >> 25 & 7u], f >> 22 & 7u, ph[f >> 22 & 7u], f >> 21 & 1u, f >> 20 & 1u, f >> 19 & 1u);
    pf("fpga dbg:   released %u, FINAL_INIT reached %u, A8 bit 0 %u, %u words seen (incl. the command)", f >> 18 & 1u, f >> 17 & 1u, f >> 16 & 1u, f & 0xFFFFu);
    pf("fpga dbg: RBT_CK rises with RBT_CS low %u; RBT_CS falling %u rising %u (route 1)", w[8], w[9] >> 16, w[9] & 0xFFFFu);
    pf("fpga dbg: CPU command on RBT_DO %08x (expect 03040008; RAM boot 00000000); first stream word %08x (ICOM 3.06: 000000a5)", w[10], w[11]);
    pf("fpga dbg: last loader header TAG %08x COUNT %08x; MCLK rises %u", w[12], w[13], w[14]);
    pf("fpga dbg: live: PLL locked %u, IF side driven %u, flash side driven %u, RBT_CS %u RBT_CK %u RBT_DI %u HSK0 %u PSVS %u SCS_ADC %u DSPCS %u DSPCK %u DSPR %u, route %u",
       l >> 13 & 1u, l >> 12 & 1u, l >> 11 & 1u, l >> 10 & 1u, l >> 9 & 1u, l >> 8 & 1u, l >> 7 & 1u, l >> 6 & 1u, l >> 5 & 1u, l >> 4 & 1u, l >> 3 & 1u, l >> 2 & 1u, l & 3u);
    /* words 16..31 (SPEC 4.5, second half): FP link, NCO, ADC, DCO, DDC, WFM, dial, tuning */
    pf("fpga dbg: FP link: last word %08x (%u Hz), %u good / %u bad frames; NCO increment %08x; tuning in use %u Hz",
       w[16], w[16] & 0x3FFFFFFFu, w[17] >> 16, w[17] & 0xFFFFu, w[18], w[30]);
    pf("fpga dbg: ADC: %u samples, max %d min %d, %u FIFO re-syncs, %u samples with OR; DCO periods %u",
       w[19], (int)(int16_t)(w[20] >> 16), (int)(int16_t)w[20], w[21] >> 16, w[21] & 0xFFFFu, w[22]);
    pf("fpga dbg: DDC: %u outputs, peak |I| %u |Q| %u, last I %d Q %d",
       w[23], w[24] & 0xFFFFFFu, w[25] & 0xFFFFFFu, (int)(w[26] << 8) >> 8, (int)(w[27] << 8) >> 8);
    pf("fpga dbg: WFM level byte %02x word %06x; HF_FILS %u, dial %u00 Hz (word 13); tuned from word 13 %u, FP frame seen %u, demodulator %02x, scope D %02x",
       w[28] >> 24, w[28] & 0xFFFFFFu, w[29] >> 31, w[29] & 0xFFFFFFu, w[31] >> 31, w[31] >> 30 & 1u, w[31] >> 8 & 0xFFu, w[31] & 0xFFu);
}
/* twice (counters can tear by one), both printed when they differ */
static void mb_dbg_show_ext(const uint32_t *w, const uint32_t *raw, void (*pf)(const char *, ...))     /* revision 4: 32..40, 64..95 */
{
    char l[100]; int k;
    pf("fpga dbg: raw: toggled %04x, last sample %d; seen 1 %04x, always 1 %04x", w[32] >> 16, (int)(int16_t)w[32], w[33] >> 16, w[33] & 0xFFFFu);
    pf("fpga dbg: ADC format %s (%s), decided %u, %u of 4096 with D15 != D14", (w[34] >> 31) ? "offset binary" : "two's complement",
       (w[34] >> 30 & 1u) ? "manual" : "automatic", w[34] >> 29 & 1u, w[34] & 0x1FFFu);
    pf("fpga dbg: DFR_RXIF: %u frames sent, last L %08x R %08x, peak |I| %u |Q| %u", w[35], w[36], w[37], w[38] & 0xFFFFFFu, w[39] & 0xFFFFFFu);
    pf("fpga dbg: A9 reads %u, frame holds %u", w[40] >> 16, w[40] & 0xFFFFu);
    if (w[1] >= MB_DBG_V10) {                                                   /* revision 10: ADC SPI monitor (SCS_ADC) */
        pf("fpga dbg: DFR_RXIF frames without a new sample %u, with two or more %u", w[41] >> 16, w[41] & 0xFFFFu);
        pf("fpga dbg: balls J2 %u J1 %u N1 %u P2 %u P1 %u; SCS_ADC falling edges %u, bits clocked with SCS_ADC low %u",
           w[42] >> 31 & 1u, w[42] >> 30 & 1u, w[42] >> 29 & 1u, w[42] >> 28 & 1u, w[42] >> 27 & 1u, w[42] >> 16 & 0xFFu, w[42] & 0xFFFFu);
        pf("fpga dbg: last ADC SPI word from the DSP %06x", w[43] & 0xFFFFFFu);
    }
    if (w[1] >= MB_DBG_V11) {                                                   /* revision 11: the DSP's ADC SPI words in order (bits 23..8 R/W + address, 7..0 data) */
        /* words 44..59 come in the one A9 frame at 32 (29 words, 32..60, padded to whole 4-byte records as every frame) */
        unsigned n = w[60] & 0x1Fu;
        pf("fpga dbg: ADC SPI capture: %u words captured, %u replays done (words 44..59 read in the frame at 32)", n, w[60] >> 8 & 0xFFu);
        if (n > 16u) pf("fpga dbg: (count %u > 16: only the first 16 are kept by the FPGA)", n);
        for (unsigned i = 0; i < 16u && i < n; i++) {                           /* AD9266 3-wire: 23 R/W, 22..21 W1 W0, 20..8 address, 7..0 data */
            uint32_t x = w[44 + i] & 0xFFFFFFu;
            pf("fpga dbg: adc[%u] = %06x (reg 0x%03x = 0x%02x, %s)", i, x, x >> 8 & 0x1FFFu, x & 0xFFu, x >> 23 ? "R" : "W");
        }
    }
    if (!raw) return;
    pf("fpga dbg: raw ADC snapshot (64 samples, oldest first):");
    for (int i = 0; i < 64; i += 8) {                                           /* word 64 + j = {sample 2j, sample 2j + 1} */
        k = 0; l[0] = 0;
        for (int j = i; j < i + 8; j++) k += snprintf_(l + k, (int)sizeof l - k, " %d", (int)(int16_t)(j & 1 ? raw[j >> 1] : raw[j >> 1] >> 16));
        pf("fpga dbg: %2d:%s", i, l);
    }
}
void mb_dbg_twice(void (*pf)(const char *, ...))
{
    static uint32_t a[MB_DBG_W], b[MB_DBG_W], raw[32]; char why[140]; int r, n;
    if (!(r = mb_dbg_read(a, raw, why, sizeof why))) { pf("fpga dbg: not read: %s", why); return; }
    mb_dbg_show(a, pf);
    if (r == 2) mb_dbg_show_ext(a, raw, pf);
    else pf("fpga dbg: VERSION %08x is older than %08x: words 32.. not read (older bitstream)", a[1], MB_DBG_V4);
    if (!(n = mb_dbg_read(b, 0, why, sizeof why))) { pf("fpga dbg: second read failed: %s", why); return; }   /* (the snapshot from the first read only) */
    mb_dbg_version_seen = a[1];
    for (int i = 0; i < (r == 2 ? (a[1] >= MB_DBG_V11 ? 61 : a[1] >= MB_DBG_V10 ? 44 : 41) : (int)MB_DBG_N); i++) if (a[i] != b[i]) pf("fpga dbg: second read: word %d %08x -> %08x", i, a[i], b[i]);
}

/* ---- fpga opt: our FPGA's option word A8 00 00 0o (fpga/SPEC.md 4.5) on RSPI3, sent the way the receiver's link sends a
 * word (dsplink.c dl_send: RSPI3 as dl_init left it - 8-bit frames, SPCMD0 e70c -, HSK0 low first, 5 us idle before,
 * 30 us after: >= 2.6 us of idle on both sides, the FPGA's strict commit). NOT through the receive guard and no
 * exception to it: this path takes the A8 command byte with option bits 0..3 and nothing else (caller: m_boot.c, which
 * also wants our own bitstream and a running receiver). 1 sent; -1 not our bitstream; -2 not an A8 word; -3 HSK0 stays
 * high (a reply waits); -4 RSPI3 did not shift */
int mb_opt_send(uint32_t w)
{
    uint32_t t0 = pr_ms();
    if (!mb_fpga_src()) return -1;
    if ((w & ~MB_OPT_BITS) != 0xA8000000u) return -2;                           /* A8 00 cc oo, defined bits only (SPEC 4.5, revision 4) */
    while (pin(7, P7_HSK0)) if (pr_ms() - t0 >= 2u) return -3;
    pr_delay_us(5);
    if (!df_rspi3_word(w, 0)) return -4;
    pr_delay_us(30);
    return 1;
}

/* ---- fpga dcdc: one A7 word to OUR design's DC-DC sync outputs (fpga/rtl/dcsync.v; SM p80: DCCLK1_P -> IC2 / IC3 ADP2370,
 * DCCLK1_N -> IC1 TPS62110, DCCLK2_P -> IC41 TPS62300; dcsync.v / p83: DCCLK2_N -> IC501 / IC502 TPS62300). Three exact
 * words, each a documented mode of every part (fpga/DATASHEET_CHECK.md rows 8..10): a7000000 all static low (automatic
 * PWM / power save, the board's own state), a7aa0000 all static high (forced PWM), a7553615 all clocks: DCCLK1 = 64.512 MHz
 * / 54 = 1.195 MHz (TPS62110 0.8 .. 1.4 MHz, ADP2370 with FSEL high 0.8 .. 1.6 MHz, duty ~50 %), DCCLK2 = / 21 = 3.072 MHz
 * (TPS62300 2.65 .. 3.35 MHz). Same way out as `fpga opt` (mb_opt_send), its own check; the receive guard is not widened.
 * 1 sent; -1 not our bitstream; -2 not one of the three; -3 HSK0 stays high; -4 RSPI3 did not shift */
uint32_t mb_dbg_version_seen;
int mb_adcreplay_send(unsigned k, int test)
{
    uint32_t t0 = pr_ms();
    if (!mb_fpga_src() || k > 5u) return -1;
    while (pin(7, P7_HSK0)) if (pr_ms() - t0 >= 2u) return -3;
    pr_delay_us(5);
    if (!df_rspi3_word(0xA8800000u | (test ? 0x00400000u : 0u) | k << 16, 0)) return -4;
    pr_delay_us(30);
    return 1;
}
/* a7553815: DCCLK1 = 64.512 MHz / 56 = 1.152 MHz, DCCLK2 / 21 = 3.072 MHz - OWN18 / OWN18T's reset default (fpga/DATASHEET_CHECK.md
 * items 9..10: TPS62110 0.8 .. 1.4 MHz, ADP2370 0.8 .. 1.6 MHz, TPS62300 2.65 .. 3.35 MHz) */
int mb_dcdc_ok(uint32_t w) { return w == 0xA7000000u || w == 0xA7AA0000u || w == 0xA7553615u || w == 0xA7553815u; }
/* FPGA OWN17 / OWN17T / OWN18 / OWN18T (618af177 the diag's allow-listed build and 1b367ea5 the firmware's; 20261220: 618af177 was missing - diag-m_boot own18_allow / fpga_dcdc) / OWN19T (20261218v33) / OWN22AT (20261219v07) set the ADC up themselves (no ICOM priming) */
int mb_fpga_sets_adc(void)
{
    uint32_t c = mb_fpga_crc();
    return mb_fpga_src() && (c == 0x694B048Fu || c == 0xB8AD1A72u || c == 0x047E888Du || c == 0x618AF177u || c == 0x1B367EA5u || c == 0xDE6D816Bu || c == 0x9565D86Du);
}
/* the A7 word the running own image starts with: OWN18 / OWN18T / OWN19T a7553815 (clocks from reset), older own images a7553615 */
uint32_t mb_dcdc_default(void)
{
    uint32_t c = mb_fpga_crc();
    return c == 0x047E888Du || c == 0x618AF177u || c == 0x1B367EA5u || c == 0xDE6D816Bu || c == 0x9565D86Du ? 0xA7553815u : 0xA7553615u;
}
int mb_dcdc_send(uint32_t w)
{
    uint32_t t0 = pr_ms();
    if (!mb_fpga_src()) return -1;
    if (!mb_dcdc_ok(w)) return -2;
    while (pin(7, P7_HSK0)) if (pr_ms() - t0 >= 2u) return -3;
    pr_delay_us(5);
    if (!df_rspi3_word(w, 0)) return -4;
    pr_delay_us(30);
    mb_dcdc_on = w != mb_dcdc_default();
    return 1;
}
/* `ifdsp off` (m_ifdsp.c mif_stop, link still up): a word other than the image's default is taken back first - with the
 * default (a7553815 OWN18/18T, a7553615 the others), never a7000000 (static low = power save gave 478 Hz sidebands); 1 = sent */
int mb_dcdc_restore(void)
{
    if (!mb_dcdc_on || !mb_fpga_src()) { mb_dcdc_on = 0; return 0; }
    return mb_dcdc_send(mb_dcdc_default()) == 1;
}
/* 08M `fpga aa`: our FPGA's DAC sample-order word (the FPGA agent's DAC-order test): AA002000 forward, AA006000 reversed -
 * two exact words, the same way out as A7. 1 sent; -1 not our bitstream; -2 not one of the two; -3 HSK0 high; -4 no shift */
int mb_aa_send(uint32_t w)
{
    uint32_t t0 = pr_ms();
    if (!mb_fpga_src()) return -1;
    if (w != 0xAA002000u && w != 0xAA006000u) return -2;
    while (pin(7, P7_HSK0)) if (pr_ms() - t0 >= 2u) return -3;
    pr_delay_us(5);
    if (!df_rspi3_word(w, 0)) return -4;
    pr_delay_us(30);
    return 1;
}

/* ==================================================================== for the tests of group dsp (main/diag/t_dsp.c)
 * The probe library's helpers are static (main/probes/dsp_common/dspfpga.h, main/probes/dsp_boot/main.c, not edited): reached through
 * these. Nothing here is used by the bring-up above. */
int dspf_fpga(struct tctx *c, int *st, struct dspf_cfg *o, int for_dsp)
{
    struct df_cfg cfg; int ok = dsp_fpga(c, st, &cfg, for_dsp);
    o->clocked = cfg.clocked; o->crc = cfg.crc; o->t_ms = cfg.t_ms;
    return ok;
}
int dspf_dv_source(struct tctx *c, int *st) { return dsp_source(c, st, REG_DV, "DV-DSP boot table"); }
uint32_t dspf_ic553_id(void) { return df_flash_id(); }
void dspf_fpga_reset(void) { df_fpga_reset(); }
int dspf_conf_done_low(uint32_t ms) { return df_wait_pin(2, P2_RBT_BT, 0, ms); }
void dspf_rspi3_setup(void) { df_rspi3_setup(); }
int dspf_dv_boot(void) { return dv_boot(); }
char *dspf_dv_text(void) { return cap_dv; }
const char *dspf_tag(void) { return tag; }
