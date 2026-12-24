/* open705 product firmware (firmware-main) - boot sequence and main loop only (PRODUCT_FW_PLAN 1.1, 4.1).
 *
 *  1 start.S        stacks, vectors, bss, IRQ/FIQ off (MMU map: M3)
 *  2 plat           time base, LED, watchdog on (fed by the main loop and every bounded wait)
 *  3 power          DSFR: woken by a supply source and not by the key -> charge-only screen, nothing else started
 *  4 hmi            LCD + backlight; API rings; splash "open705 <release>" with a progress line
 *  5 sd + settings  card mounted (read only); settings store (EEPROM block S, eepcfg.c)
 *  6 main loop      rtcore_poll() (commands, events, receiver) + app_poll() (events, screen); the splash stays
 *  7 confirm()      once, after 2 s of main-loop life, independent of the RF chain
 *  8 RF bring-up    the application sends RX_START when it sees confirm()'s result (EV_BOOT): an RF failure is an error
 *                   on the screen, never a failed start
 *  9 home screen    drawn by app_poll() once the receiver reports RUNNING / HELD, or failed, or after APP_SPLASH_MAX_MS
 *                   (home.c): the operator never sees the radio screen before the receiver is up, and is never stuck on the splash
 * The only console is the small USB CDC service console (console.c); no automatic test run. The application reaches the
 * RT-core only through the rings (api.h). */
#include "rtcore/rt.h"
#include "app/app.h"
#include "rtcore/tx.h"
#include "rtcore/wlan.h"                     /* M4: wlancfg_load (MENU > WLAN) */
#include "rtcore/bt.h"                       /* M4: btcfg_load (MENU > Bluetooth) */
#include "dg/dg.h"

volatile int main_loop_running;             /* read by the emulation rig: the main loop has started */
uint32_t main_loop_t0;
uint32_t app_poll_us, app_poll_us_max;       /* v09: one pass of the application (its drawing), microseconds (console `scope ui`, tests) */
uint32_t main_pass_us_max;                  /* 20261219: the longest whole main-loop pass, microseconds (tests write 0 to start a measurement) */

static void loop_pass(void)
{
    rtcore_poll();
    { uint32_t c0 = rt_prof_begin(RT_P_CONFIRM);
      boot_confirm_poll(ms_now() - main_loop_t0);
      mmu_after_confirm();                  /* M3: MMU flat map + D-cache once confirm() has returned (rtcore/mmu.c; MMU=0 build: never) */
      rt_prof_end(RT_P_CONFIRM, c0); }
}

void fw_entry(uint32_t r0)
{
    int charge_only;
    boot_flags = r0;
    fw_step = "plat";
    timebase_init();
    wdt_start();
    led_init();
    tick_init();                            /* M2 (TX_BUILD=1): the 1 kHz interrupt of the transmit interlocks */
    log_printf("open705 %s (%s), r0=%x r1=%08x", FW_VERSION, FW_BUILD_ID, r0, boot_r1);
    rt_fault_take();
    boot_block_read();                      /* read only; confirm() comes from the main loop */

    fw_step = "power";
    charge_only = power_wake_read();

    fw_step = "hmi";
    hmi_init();
    settings_defaults();
    rtcore_init();
    console_init();
    app_init();

    if (charge_only) {
        fw_step = "charge-only";
        log_printf("power: woken by %s, not by the key: charge-only start (nothing started; the charge manager does not run in a charge-only start)", power_wake_name());
        app_charge_screen(power_wake_name());
        main_loop_t0 = ms_now(); main_loop_running = 1;
        for (;;) { loop_pass(); app_charge_poll(); }
    }

    app_splash("SD card ...");
    rtcore_poll();
    fw_step = "sd";
    sd_mount();
    fw_step = "settings";
    eepcfg_init();
    wlancfg_load();                                     /* M4: MENU > WLAN / Bluetooth from the settings store (no card files) */
    btcfg_load();
    { extern void utc_cfg_load(void); utc_cfg_load(); }   /* 20261218: MENU > Time (timesrc / gpson / ntpsrv) */
    { extern void spot_cfg_load(void); spot_cfg_load(); } /* 20261218: MENU > Spots (mycall / mygrid / pskrep / wsprnet) */
    tx_send_load();                                     /* 20261218v29: MENU > Receiver SEND output / input / TX delay (rtcore/tx.c) */
    tx_mic_load();                                      /* 20261219v15: the MIC gain slots per mode and source (rtcore/tx.c) */
    { extern void ref_cfg_load(void); ref_cfg_load(); } /* 20261220v78: the user trim of the reference (reftrim, rtcore/ref.c) */
    app_splash(eepcfg_active() ? "settings: EEPROM block" : "settings: built-in defaults");
    rtcore_boot_event();
    rtcore_poll();

    fw_step = "main loop";
    app_splash("confirming the start ...");             /* (owner 2026-12-15: the splash stays until the receiver runs, app_poll) */
    log_printf("main loop: running, splash until the receiver runs (RX starts after confirm, home screen then)");
    main_loop_t0 = ms_now(); main_loop_running = 1;              /* (after the line: the rig stops at the flag) */
    for (;;) {
        uint32_t pass_c0 = ccnt_read();
        loop_pass();
        { extern int app_paused; if (!app_paused) { uint32_t p0 = rt_prof_begin(RT_P_APP), c0 = ccnt_read(); app_poll(); app_poll_us = (ccnt_read() - c0) / (CPU_HZ / 1000000u); if (app_poll_us > app_poll_us_max) app_poll_us_max = app_poll_us; rt_prof_end(RT_P_APP, p0); } }
        tx_ka_hook();                       /* 20261216v01: the FD 31 keep-alive if due between the long participants (keyed only; tx.c) */
        tx_send_hook();                     /* 20261218v29: a key-up whose TX delay (SEND jack) is over (tx.c) */
        { extern void dg_poll_guarded(void); uint32_t p0 = rt_prof_begin(RT_P_DG); dg_poll_guarded(); rt_prof_end(RT_P_DG, p0); }   /* M3: the decoders (a CPU fault inside them: rtcore/fault.c drops their state only); (main/firmware/dg, softfp + NEON): IQ ring -> digi, step(budget), results */
        { extern void fdv_poll_guarded(void); uint32_t p0 = rt_prof_begin(RT_P_DG); fdv_poll_guarded(); rt_prof_end(RT_P_DG, p0); }   /* 20261218: FreeDV (main/firmware/fdv: IQ ring -> engine -> rtcore/apath.h; its faults drop it only) */
        { extern void rade_poll_guarded(void); uint32_t p0 = rt_prof_begin(RT_P_DG); rade_poll_guarded(); rt_prof_end(RT_P_DG, p0); }   /* 20261224: the RADE speed test (main/firmware/fdv/rade.c) */
        { extern void mod_poll(void); mod_poll(); }  /* 20261219: the module manager (rtcore/mod.c): a sliced load, faulted modules dropped (docs/MODULES.md) */
        tx_ka_hook(); tx_send_hook();
        { uint32_t us = (ccnt_read() - pass_c0) / (CPU_HZ / 1000000u); if (us > main_pass_us_max) main_pass_us_max = us; }   /* 20261219: the longest main-loop pass (tests: the DATV player must not stall it) */
    }
}
