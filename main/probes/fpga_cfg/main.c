/* open705 probe: fpga_cfg - IC553 (DSP/FPGA flash) read-only check and FPGA configuration.
 *
 *   go 0x20100000 <step> <seconds> <options> <a3>
 *   step 0  read-only pin report. Nothing is switched, no rail, no confirmation.          (default)
 *   step 1  switched rails on (confirmation word PWRS), IC553 read-only check: JEDEC ID, the four
 *           region headers, CRC-32 + used length of each region; rails off.
 *   step 2  step 1 without the full CRCs, then - after the second confirmation word FPGA - the stock
 *           Passive Serial configuration from IC553 (0x180008); reports nSTATUS / CONF_DONE; holds
 *           the configured FPGA until a key or the time limit; FPGA back to reset, rails off.
 *   step 3  as step 2, bitstream taken from a RAM image at <a3> (default 0x20800000) and bit-banged
 *           (tools: main/probes/dsp_common/dspprobe.py mkimg; upload with svc705.py put).
 *   step 9  clean-up only: FPGA/DSP resets asserted, PWRS off, all pins of this probe back to inputs.
 *   options bit 0 (no watchdog): REFUSED by steps 1-3 (bad00002) - PWRS is never on without the
 *           watchdog; bit 1: skip the hold phase; bits 8..23: time limit in seconds counted from the
 *           last typed word (default 60, at most 600; <seconds> of the common runtime only covers the
 *           time before the first word).
 *   While PWRS is on nothing is written to the SD log (lines are kept in RAM and written after the
 *   rails are off) and console output never blocks (common/probe.c).
 *
 * Never written: IC553, main flash, EEPROMs. Rails switched: PWRS only (docs/DSP_FPGA_BOOT.md).
 * Sequences: stock 705E 1.40 FUN_2011c458 / FUN_2011d1d4 / FUN_2011cdec / FUN_2011cf84 / FUN_2011d128. */
#include "../dsp_common/dspfpga.h"

const char probe_name[] = "fpga_cfg";
const uint32_t probe_default_seconds = 60;

static void hold(const char *what)
{
    uint32_t last = 0;
    pr_printf("holding %s - q / ESC or the time limit ends the probe (rails go off)", what);
    while (pr_poll() == PR_RUN) {
        if (pr_ms() - last >= 2000u) { last = pr_ms(); df_report("hold"); }
        pr_delay_us(500);
    }
}

uint32_t probe_main(uint32_t a0, uint32_t a2, uint32_t a3)
{
    struct df_cfg c;
    uint32_t r = PR_OK, limit = (a2 >> 8) & 0xFFFFu;
    if (!limit) limit = probe_default_seconds;
    df_report("before");
    if (a0 == 0) { pr_printf("step 0: report only, nothing switched (steps: 1 = IC553 check, 2 = + FPGA from IC553, 3 = + FPGA from RAM)"); return PR_OK; }
    if (a0 == 9) { df_rails_off(); df_report("after"); return PR_OK; }      /* clean-up only: everything off / input */
    if (a0 > 3) { pr_printf("unknown step %u", a0); return PR_E_ARG; }
    if (a2 & 1u) { pr_printf("step %u switches PWRS: it does not run without the hardware watchdog (options bit 0)", a0); return PR_E_ARG; }
    if (limit > PR_PWRS_MAX_S) limit = PR_PWRS_MAX_S;
    pr_printf("step %u switches the PWRS rails (5R3V, 5VA, 3R3V, 1R8V, 1R2V, FPGA 1R0V/2R5V, PA-unit 5 V) with all", a0);
    pr_printf("TX lines held inactive. Dummy load or no antenna recommended. Type PWRS + Enter to go on.");
    pr_seconds_left(120);                       /* the time limit must not run out while the user reads and types */
    if (!pr_confirm("PWRS", 60)) return PR_E_NOCONF;
    pr_seconds_left(limit);
    if (!df_rails_on()) { df_rails_off(); return PR_E_HW; }
    df_report("rails on");
    if (!df_flash_check(a0 == 1)) r = PR_E_HW;
    if (r == PR_OK && a0 >= 2 && !pr_quit()) {
        pr_printf("IC553 answers. Next: FPGA configuration from %s. Type FPGA + Enter to go on.", a0 == 2 ? "IC553 (stock sequence)" : "the RAM image (bit-bang)");
        pr_seconds_left(120);
        if (!pr_confirm("FPGA", 60)) r = PR_E_NOCONF;
        else {
            pr_seconds_left(limit);
            int ok = a0 == 2 ? df_fpga_config_flash(&c) : df_fpga_config_ram((const struct df_img *)(a3 ? a3 : 0x20800000u), &c);
            pr_sdlog("fpga: CONF_DONE=%u after %u bytes in %u ms, crc32 %08x%s", (uint32_t)c.done, c.clocked, c.t_ms, c.crc,
                     c.nstatus_fell ? ", nSTATUS FELL (bitstream rejected)" : "");
            df_report("after config");
            if (!ok) r = PR_E_HW;
            else if (!(a2 & 2u)) hold("the configured FPGA");
        }
    }
    df_report("before rails off");
    df_rails_off();
    df_report("after");
    return r;
}
