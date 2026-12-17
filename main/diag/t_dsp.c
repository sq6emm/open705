/* open705 diagnostic firmware - group dsp: IC553 (FPGA / DSP flash) id, FPGA configuration, IF-DSP
 * (SHARC) boot + identity, DV-DSP (C5517) version frame, beep through the IF-DSP.
 *
 * The tests only. Since M1.2 (docs/M1_SPLIT_PLAN.md 1) the bring-up they run - the verified probe code (IC553 read,
 * FPGA passive serial, SHARC boot loop, C5517 start), dsp_begin / dsp_end and the link helpers - is main/drivers/dspfpga.c
 * (one unit, unchanged), reached through main/drivers/dspfpga.h; the command link itself is main/drivers/dsp_link_inc.c, aud_clock_check()
 * main/drivers/dsp_aud_inc.c. Description, service-manual pages and what is an assumption: docs/DSP_FPGA_BOOT.md, docs/RX_CONTROL.md.
 *
 * Rails: every test has TF_PWRS, so the runner raises PWRS with the stock idle pin set (main/probes/common/rails.c:
 * nCONFIG, DRESD, DRESDD, DSP_PD, SCTXS, TRAS, RESL low; DMSTB / DPSTB inputs) and the watchdog guard;
 * dsp_begin() / dsp_end() frame each test: at the end - on every path - RSPI0/3/4 off, FPGA and both DSPs back in reset,
 * the pins back at the idle set. Each test brings up what it needs itself (FPGA, then the one DSP it is about), so any
 * order works.
 *
 * Never: an IC553 opcode other than READ / RDID; a word to the IF-DSP that does not pass dl_allowed()
 * (no transmit bit, no keying, no TX audio level); SCTXS, TRAS, ESTA, RESL, DMSTB, DPSTB are not touched
 * here at all; nothing is sent to the sub-CPU. */
#include "diag.h"
#include "dsplink.h"
#include "aud.h"
#include "dspfpga.h"                /* main/drivers/dspfpga.h */

#define IC553_ID     0x9D6015u      /* IS25LP016D */
#define BEEP_TONE    0x32u          /* word 44 byte 2: the tone of the stock power-on beep (trace 44320000) */
#define BEEP_LEVEL   0x20u          /* word 50 byte 2: beep level; stock 0x80 */

/* ---- 1. IC553 JEDEC id: PWRS only, FPGA held in reset (the updater FUN_2006a218 talks to it that way).
 * Without an id the region heads are read to tell a dead bus from a part that serves READ but no RDID. The
 * second is still a FAIL: every IS25LP016D answers 9F, so the part fitted is not the one of the schematic
 * (or it is an emulator's flash model without RDID - stock never asks). The radio would work with it, and so
 * do the other tests of this group: they take their sources by content (dsp_source). ---- */
int t_fpgaid(struct tctx *c)
{
    char ts[9] = "-", tf[9] = "-"; uint32_t id; int st, n = 0, blank = 0;
    if (!dsp_begin(c, &st)) return st;
    id = dspf_ic553_id();
    if (!id || id == 0xFFFFFFu) n = ic553_regions(&blank, ts, tf);
    dsp_end();
    if (id == IC553_ID) return t_pass(c, "IC553 JEDEC %06x = IS25LP016D on RSPI4 (PWRS on, FPGA in reset)", id);
    if (id && id != 0xFFFFFFu) return t_fail(c, "IC553 JEDEC %06x is not the IS25LP016D (%06x)", id, IC553_ID);
    if (n < 0) return t_fail(c, "RSPI4 stopped shifting while reading IC553 (JEDEC %06x)", id);
    if (!n) return t_fail(c, "IC553 does not answer on RSPI4: JEDEC %06x, READ %s (rail 3R3V / bus?)", id, blank == 2 ? "00.." : "ff..");
    /* READ serves every region but RDID gets no answer: a real IS25LP016D always answers 9F, the QEMU model of IC553
     * has no RDID. The flash does its job (stock never sends 9F), the part number is not proven: WARN, not PASS. */
    if (n == 4) return t_warn(c, "IC553 READ ok (4/4, tags %s %s); RDID 9f unanswered (%06x): emulator model limit?", ts, tf, id);
    return t_fail(c, "IC553 answers READ (%d/4 regions, tags %s %s) but not RDID 9f: JEDEC %06x", n, ts, tf, id);
}

/* ---- 2. FPGA: nCONFIG pulse, nSTATUS, bitstream from IC553 0x180008, CONF_DONE; then reset again ---- */
int t_fpga(struct tctx *c)
{
    struct dspf_cfg cfg; int st, back;
    if (!dsp_begin(c, &st)) return st;
    if (!dspf_fpga(c, &st, &cfg, 0)) { dsp_end(); return st; }
    dspf_fpga_reset();                                              /* nCONFIG low: CONF_DONE has to fall */
    back = dspf_conf_done_low(100);
    dsp_end();
    if (!back) return t_fail(c, "configured after %u bytes, but CONF_DONE stays high with nCONFIG low", cfg.clocked);
    return t_pass(c, "CONF_DONE after %u bytes, crc %08x, tag %s, %u ms; nCONFIG low -> 0", cfg.clocked, cfg.crc, dspf_tag(), cfg.t_ms);
}

/* ---- 3. IF-DSP: SHARC boot stream from IC553 0x40008 with HSK0 / HSK1, then the six identity words ---- */
int t_ifdsp(struct tctx *c)
{
    struct shb b; uint32_t v[6] = { 0 }; char p[5], f[5], d[5]; int st, r = DL_OK, n = 0;
    if (!dsp_begin(c, &st)) return st;
    if (!dsp_ifboot(c, &st, &b)) { if (mb_fpga_src()) mb_dbg_twice(pr_printf); dsp_end(); return st; }   /* (why the SHARC did not start) */
    dl_init();
    for (n = 0; n < 6 && !test_expired(); n++) {                    /* record 0 DSP program, 1 FPGA, 2 DSP data; two halves each */
        if ((r = dl_ident((unsigned)n >> 1, (unsigned)n & 1u, &v[n])) != DL_OK) break;
        bg_poll();
    }
    dl_off();
    if (mb_fpga_src()) mb_dbg_twice(pr_printf);                     /* our own bitstream: its debug block before nCONFIG goes low */
    dsp_end();
    if (n < 6) return t_fail(c, "IF-DSP started (HSK1 high) but identity word %d of 6: %s", n + 1, r == DL_OK ? "time over" : dl_why(r));
    ver3(p, v[0]); ver3(f, v[2]); ver3(d, v[4]);
    return t_pass(c, "IF-DSP runs: program %s, FPGA %s, data %s (6/6 identity words, 0x%x boot bytes)", p, f, d, b.count);
}

/* ---- 4. DV-DSP: boot select 3, DRESDD released (input), DSP_PD low, version request on RSPI0 ---- */
int t_dvdsp(struct tctx *c)
{
    struct dspf_cfg cfg; int st, ok; char *dv;
    if (!dsp_begin(c, &st)) return st;
    if (!dspf_dv_source(c, &st) || !dspf_fpga(c, &st, &cfg, 1)) { dsp_end(); return st; }
    dspf_rspi3_setup();
    ok = dspf_dv_boot();
    dsp_end();
    dv = dspf_dv_text();
    dv[88] = 0;
    if (ok) return t_pass(c, "%s", dv[0] ? dv : "version frame received");
    if (dv[0]) return t_fail(c, "C5517: %s", dv);
    return t_fail(c, "C5517: boot select word / RSPI0 does not shift: see log");
}

/* ---- 5. beep: the DSP's own beep generator (word 44) on the internal speaker route.
 * Order as in the stock boot trace: identity, default block + receive operate block + AF gate open
 * (rx_start() of the probes, AF volume 0: no receiver noise), then beep level (word 50 byte 2), beep on
 * (44320000), beep off (44000000, as stock sends it), mute (gate closed, levels 0). Read-back the link
 * offers: every word shifted with HSK0 low, the 48 kHz word clock of the audio link, the identity
 * answer afterwards. Whether it is audible cannot be read back (codec and amplifier are behind the DSP). */
int t_beep(struct tctx *c)
{
    struct shb b; struct aud_clk ck; uint32_t id = 0, id2 = 0, ms = (boot_flags & BF_QUICK) ? 30u : 150u;
    int st, r, r2, frm = 0, on = 0;
    if (!dsp_begin(c, &st)) return st;
    if (!dsp_ifboot(c, &st, &b)) { dsp_end(); return st; }
    dl_init(); dl_sent = dl_refused = 0;
    if ((r = dl_ident(0, 0, &id)) != DL_OK) {
        dl_off(); dsp_end();
        return t_fail(c, "IF-DSP started but gives no identity answer (%s): no beep sent", dl_why(r));
    }
    dl_settle();                                                    /* (rx_start sends its words with dl_send: nothing may be waiting) */
    r = rx_start(RX_USB, 7074000u, 0, 0);                           /* receive words only, AF volume 0, gate open */
    if (r == DL_OK) r = dl_word(0x50000000u | BEEP_LEVEL << 16);    /* beep level, side tone 0, AF volume 0 */
    if (r == DL_OK) { on = 1; r = dl_word(0x44000000u | BEEP_TONE << 16); }
    if (r == DL_OK) {
        frm = aud_clock_check(&ck, 20);                             /* while it sounds: is the audio link clocked? */
        pr_delay_ms(ms - 20u);
    }
    r2 = on ? dl_word(0x44000000u) : DL_OK;                         /* beep off */
    dl_settle();
    if (rx_mute() != DL_OK && r2 == DL_OK) r2 = DL_E_BUSY;          /* AF gate closed, beep / side tone / volume 0 - on every path */
    if (r == DL_OK && r2 == DL_OK) r2 = dl_ident(0, 0, &id2);
    dl_off();
    dsp_end();
    if (dl_refused) return t_fail(c, "word guard refused %u word(s) of the beep sequence: see log", dl_refused);
    if (r != DL_OK) return t_fail(c, "IF-DSP link stopped after %u words (%s); beep off + mute sent", dl_sent, dl_why(r));
    if (r2 != DL_OK) return t_fail(c, "beep sent, but beep-off / mute / identity afterwards failed (%s), %u words", dl_why(r2), dl_sent);
    if (!frm && ck.frm_hz < AUD_FS / 10u) return t_fail(c, "beep words sent (%u), but no 48 kHz word clock on the audio link: FRM %u Hz", dl_sent, ck.frm_hz);
    /* everything on the link worked and the frame line carries a steady clock at exactly twice the rate: the QEMU machine
     * clocks P2_9 at a fixed 96 kHz. On the radio this would be a real fault of the audio clocking: WARN, not PASS. */
    if (!frm && ck.frm_hz > AUD_FS * 2u - AUD_FS / 25u && ck.frm_hz < AUD_FS * 2u + AUD_FS / 25u)
        return t_warn(c, "beep sent (%u words ok, identity %08x); FRM %u Hz = 2 x 48 kHz: emulator model limit?", dl_sent, id2, ck.frm_hz);
    if (!frm) return t_fail(c, "beep words sent (%u), but the audio word clock is not 48 kHz (+-2 %%): FRM %u Hz", dl_sent, ck.frm_hz);
    return t_pass(c, "beep tone 0x%02x level 0x%02x, %u ms: %u words accepted, FRM %u Hz, identity %08x after", BEEP_TONE, BEEP_LEVEL, ms, dl_sent, ck.frm_hz, id2);
}
