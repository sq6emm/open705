/* open705 probes - getting the FPGA and the DSPs running for an audio / rx probe.
 *
 * main/probes/dsp_boot switches everything off again when it returns (its rule: rails never stay on
 * without a probe polling the keys and the watchdog). An audio probe that needs the IF-DSP therefore
 * runs the same boot itself, in the same `go`: this header compiles main/probes/dsp_boot/main.c into the
 * probe (its probe_main / probe_name renamed and unused) and calls its steps in its order:
 *   rails on (pins at stock power-on levels first) -> IC553 check -> FPGA configuration from IC553
 *   -> RSPI3 -> C5517 boot -> SHARC boot (boot select 1, stream, boot select 2, HSK1)
 * with the same two typed confirmations (PWRS, DSP). aud_shutdown() = its df_rails_off().
 * As there: refused without the hardware watchdog; while PWRS is on nothing goes to the SD card
 * (lines are written after the rails are off) and every wait is bounded.
 * Everything about those steps (pins, rails, safety) is documented with that probe
 * (docs/DSP_FPGA_BOOT.md, main/probes/dsp_common/dspfpga.h); nothing is added to them here.
 * Include this file in exactly one C file of the probe (main.c). */
#ifndef AUD_BOOT_H
#define AUD_BOOT_H
#define probe_main            dspboot_unused_main
#define probe_name            dspboot_unused_name
#define probe_default_seconds dspboot_unused_seconds
#include "../dsp_boot/main.c"
#undef probe_main
#undef probe_name
#undef probe_default_seconds

/* PR_OK = FPGA configured and the IF-DSP started by this call (rails are on: aud_shutdown() is due);
 * anything else = refused / failed, everything is off again (PR_E_ARG: started without the watchdog,
 * PR_E_NOCONF: a word was not typed, PR_E_HW: a step failed).
 * Time limit: it cannot run out while the user reads and types (restarted before each question, each
 * word has its own 60 s); after the last word it is restarted with the limit asked for on the command
 * line (a1, or the probe's default; at most PR_PWRS_MAX_S), so boot + work always get the whole of it. */
static uint32_t aud_boot(void)
{
    struct df_cfg c;
    int ok;
    if (!pr_wdt_enabled()) {
        pr_printf("The FPGA / DSPs are not running and this run was started without the watchdog (options bit 0):");
        pr_printf("the boot switches PWRS and is refused. Start again without that option.");
        return PR_E_ARG;
    }
    pr_printf("The FPGA / DSPs are not running. This probe can start them the way probes/dsp_boot does:");
    pr_printf("PWRS rails on with all TX lines held inactive, FPGA configuration and DSP boot from IC553 (read only).");
    pr_printf("Dummy load or no antenna recommended. Type PWRS + Enter to go on.");
    pr_seconds_left(120);
    if (!pr_confirm("PWRS", 60)) return PR_E_NOCONF;
    pr_seconds_left(120);
    if (!df_rails_on()) { df_rails_off(); return PR_E_HW; }
    ok = df_flash_check(0);
    if (ok) {
        pr_printf("Next: FPGA configuration and DSP boot (stock sequences, stock images from IC553). Type DSP + Enter.");
        pr_seconds_left(120);
        if (!pr_confirm("DSP", 60)) { df_rails_off(); return PR_E_NOCONF; }
    }
    pr_seconds_left(pr_limit_s());              /* (capped at PR_PWRS_MAX_S while PWRS is on) */
    if (ok) {
        ok = df_fpga_config_flash(&c);
        pr_sdlog("fpga: CONF_DONE=%u after %u bytes in %u ms%s", (uint32_t)c.done, c.clocked, c.t_ms, c.nstatus_fell ? ", nSTATUS FELL" : "");
    }
    if (ok) {
        df_rspi3_setup();
        if (!dv_boot()) pr_printf("C5517 (DV DSP) did not answer - not needed for the audio link, going on");
        ok = !pr_quit() && sharc_boot() == 1;
        if (!ok) pr_printf("IF-DSP (SHARC) did not start");
    }
    if (!ok || pr_quit()) { df_rails_off(); return PR_E_HW; }
    pr_delay_ms(50);                            /* let the DSP start its clocks before the caller looks for FRM */
    return PR_OK;
}
static void aud_shutdown(void) { df_rails_off(); }
#endif
