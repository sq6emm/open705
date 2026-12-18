/* open705 bootloader - boot sequence and main loop.
 * Every step is logged BEFORE it starts (RAM ring; SD file once the card is up, synced per line),
 * no step is fatal, and a CPU fault inside a step skips that step (boot_jb). */
#include "svc.h"
#include "fatfs/ff.h"
#include "fsg.h"

void core_loop_extra(void);

static FATFS fs;
static char cmdbuf[4096];

#define STEP(name) (bg_poll(), log_printf("step: " name), boot_jb_armed = 1, svc_setjmp(boot_jb) == 0)
#define STEP_FAULT(name) log_printf("FAULT in step " name ": %s pc=%08x lr=%08x (skipped)", exc_name(panic_kind), panic_regs.pc, panic_regs.lr)

static void step_sd_mount(void);
/* card up + mounted. The SDHI soft reset in sd_init() latches "insertion" for a card that is simply there:
 * the card-detect events up to here are discarded, sd_poll() must only see what happens afterwards
 * (a card pulled meanwhile is still noticed: sd_ready without the card-detect level). */
static void step_sd(void)
{
    step_sd_mount();
    (void)sd_card_poll();
}
static void step_sd_mount(void)
{
    int r = sd_init();
    if (r) { log_printf("sd: init FAILED step %d (INFO2:INFO1 %08x)", -r, sd_err_info); return; }
    log_printf("sd: card ok, %u sectors (%u MiB)", sd_sectors(), sd_sectors() / 2048);
    FRESULT fr = f_mount(&fs, "", 1);
    if (fr != FR_OK) { log_printf("sd: FAT mount failed (%d) - card must be FAT32 (not exFAT)", fr); return; }
    sd_mounted = 1;
    log_sd_attach();
    if (fs_timed_out) { sd_mounted = 0; log_printf("sd: a filesystem operation exceeded %u s (corrupt FAT / dying card?) - continuing WITHOUT SD", FS_CALL_LIMIT_MS / 1000); return; }
    log_printf("sd: FAT mounted, log %s", log_sd_ok ? "\\OPEN705\\LOG.TXT open" : "file could NOT be opened");
}

/* The card was pulled or pushed in while the bootloader runs. Called from the main loop and before every
 * command that needs the card - never from inside a filesystem call. Removal (or any card-detect event:
 * the card may be another one) -> log file dropped, volume unmounted. Insertion -> 300 ms without a new
 * event (contact bounce), then the same steps as at the start. A card that fails to mount is not tried
 * again until it is pulled and pushed in. */
#define SD_SETTLE_MS 300
static int sd_want;
static uint32_t sd_ins_t;
void sd_poll(void)
{
    int ev = sd_card_poll();
    if ((ev & (SD_EV_REMOVED | SD_EV_INSERTED)) || (sd_ready && !(ev & SD_EV_PRESENT))) {
        if (sd_ready || sd_mounted) {
            log_sd_detach(); sd_gone();
            if (sd_mounted) { sd_mounted = 0; f_mount(0, "", 0); }
            log_printf("sd: card removed - unmounted");
            if (menu_active) menu_redraw();
        }
        sd_want = 0;
    }
    if (ev & SD_EV_INSERTED) { sd_want = 1; sd_ins_t = ms_now(); }
    if (sd_want && !(ev & SD_EV_PRESENT)) sd_want = 0;
    if (sd_want && ms_now() - sd_ins_t >= SD_SETTLE_MS) {
        sd_want = 0;
        log_printf("sd: card inserted - mounting");
        fs_timed_out = 0;                                /* a new card gets a new chance */
        step_sd();
        if (menu_active) menu_redraw();
    }
}
/* before a command that needs the card: a card that was just pushed in is mounted first */
int sd_poll_settle(void)
{
    uint32_t t0 = ms_now();
    sd_poll();
    while (sd_want && ms_now() - t0 < 1000) { bg_poll(); sd_poll(); }
    return sd_mounted;
}

static void step_flash(void)
{
    struct att a;
    if (fl_probe(&flash_id, &flash_sr)) log_printf("flash: probe error (%s)", fl_err);
    log_printf("flash: id %06x %s, sr %02x", flash_id, flash_id == 0x9D6018u ? "IS25LP128 ok" : "UNEXPECTED (writes disabled)", flash_sr);
    fwm_check(0); att_read(&a);
    log_printf("firmware-main: %s (%s)", fwm_state_text(), fwm_why);
    if (a.usable) log_printf("boot attempts: %u counted, %u unconfirmed in a row", a.n, a.streak);
    else log_printf("boot attempts: state block 0x%06x not in the expected form - not counted", STATE_OFF);
}

/* LED code in the menu (flashes per 2 s): 1 = ok, firmware-main valid; 2 = no SD card / no log;
 * 3 = flash id unexpected (no writes); 4 = firmware-main missing or invalid; 5 = firmware-main did
 * not confirm 3 starts in a row; 6 = the last operation failed */
int last_op_failed;
int led_status_code(void)
{
    struct att a;
    if (flash_id != 0x9D6018u) return 3;
    if (last_op_failed) return 6;
    if (fwm_state != FWM_OK) return 4;
    att_read(&a);
    if (a.usable && a.streak >= FWM_MAX_UNCONFIRMED) return 5;
    return log_sd_ok ? 1 : 2;
}

static const char *status_text(char *b, int cap, uint16_t *col)
{
    struct att a;
    att_read(&a);
    *col = UI_TEXT;
    if (fwm_state == FWM_OK && a.usable && a.streak >= FWM_MAX_UNCONFIRMED) { *col = UI_ALARM; snprintf_(b, cap, "firmware %s did not start 3 times", fwm_version); }
    else if (fwm_state == FWM_OK) snprintf_(b, cap, "firmware %s", fwm_version);
    else { *col = UI_ALARM; snprintf_(b, cap, "firmware %s", fwm_state_text()); }
    return b;
}

void boot_screen(const char *next)
{
    char b[64]; uint16_t col;
    if (!disp_lcd_on()) return;
    disp_boot_screen(status_text(b, sizeof b, &col), col, next);
}

/* Screen (disp.c). Never needed by anything else; switches on the card:
 *   \OPEN705\NODISPLAY     (any content) -> the step does nothing
 *   \OPEN705\DISPLAY.TRY   written before the LCD is powered, deleted when the step is through. Found
 *                       at boot = the last attempt did not end (reset / hang / fault while the
 *                       display came up): the step is skipped until the file is deleted or
 *                       `display on` succeeds. Without a card there is no such guard. */
static void step_display(void)
{
    static FIL f;
    int guard = 0;
    if (!disp_boot_enable) { log_printf("display: disabled for this start"); return; }
    if (sd_mounted) {
        if (f_stat("/OPEN705/NODISPLAY", 0) == FR_OK) { log_printf("display: \\OPEN705\\NODISPLAY found - display stays off (`display on` starts it)"); return; }
        if (f_stat("/OPEN705/DISPLAY.TRY", 0) == FR_OK) {
            log_printf("display: \\OPEN705\\DISPLAY.TRY found - the last display start did not finish: skipped (delete the file or use `display on`)");
            return;
        }
        if (f_open(&f, "/OPEN705/DISPLAY.TRY", FA_WRITE | FA_CREATE_ALWAYS) == FR_OK) guard = f_close(&f) == FR_OK;
    }
    disp_on(DISP_LEVEL_DEFAULT);
    boot_screen("starting ...");
    if (guard) f_unlink("/OPEN705/DISPLAY.TRY");
}

static int cmd_ran, cmd_failed;
/* \OPEN705\CMD.TXT: executed once. `boot`/`reboot`/`reset` are only recorded while the file runs; the
 * hand-over or the reset is done AFTER the file was retired (renamed, or at least deleted).
 * If it can be neither renamed nor deleted (write-protected / damaged card) the pending boot and
 * reset are dropped, so a file that cannot be retired can never cause a reboot loop.
 * A line `nonce <id>` makes the file run-once by content: "nonce <id> consumed" is written to
 * LOG.TXT when the file completes WITHOUT error, and a file whose nonce is already there is not
 * executed. A file interrupted by a POWER exit or a power cut is not retired and runs again. */
static void step_cmdfile(void)
{
    static FIL f; UINT br; int err = 0, n = 0, retired;
    char nonce[40]; nonce[0] = 0;
    if (!sd_mounted) return;
    if (f_open(&f, "/OPEN705/CMD.TXT", FA_READ) != FR_OK) { log_printf("cmd: no \\OPEN705\\CMD.TXT"); return; }
    if (f_read(&f, cmdbuf, sizeof cmdbuf - 1, &br) != FR_OK) br = 0;
    f_close(&f);
    cmdbuf[br] = 0;
    for (char *p = cmdbuf; *p; p++)                       /* find a nonce line */
        if ((p == cmdbuf || p[-1] == '\n' || p[-1] == '\r') && !strncmp(p, "nonce ", 6)) {
            int k = 0; p += 6;
            while (*p > ' ' && k < (int)sizeof nonce - 1) nonce[k++] = *p++;
            nonce[k] = 0; break;
        }
    if (nonce[0]) {
        char needle[64];
        snprintf_(needle, sizeof needle, "nonce %s consumed", nonce);
        if (log_contains(needle)) {
            log_printf("cmd: \\OPEN705\\CMD.TXT with nonce %s was already executed - NOT run again", nonce);
            f_unlink("/OPEN705/CMD.ERR");
            if (f_rename("/OPEN705/CMD.TXT", "/OPEN705/CMD.ERR") != FR_OK) f_unlink("/OPEN705/CMD.TXT");
            return;
        }
    }
    log_printf("cmd: executing \\OPEN705\\CMD.TXT (%u bytes)", br);
    led_code(-1);
    pending_boot = 0; pending_reset = 0;
    for (char *p = cmdbuf; *p && !err; ) {
        char *e = p;
        while (*e && *e != '\n' && *e != '\r') e++;
        char save = *e; *e = 0;
        while (*p == ' ' || *p == '\t') p++;
        if (*p && *p != '#') {
            log_printf("cmd[%d]: %s", ++n, p);
            if (cmd_line(p, SINK_LOG) < 0) { err = 1; log_printf("cmd[%d]: FAILED - remaining commands skipped", n); }
        }
        *e = save; p = e;
        while (*p == '\n' || *p == '\r') p++;
    }
    if (nonce[0] && !err) log_printf("cmd: nonce %s consumed", nonce);     /* a failed file may be fixed and retried */
    f_unlink(err ? "/OPEN705/CMD.ERR" : "/OPEN705/CMD.DONE");
    retired = f_rename("/OPEN705/CMD.TXT", err ? "/OPEN705/CMD.ERR" : "/OPEN705/CMD.DONE") == FR_OK;
    if (!retired) {
        log_printf("cmd: rename failed - deleting CMD.TXT");
        retired = f_unlink("/OPEN705/CMD.TXT") == FR_OK;
    }
    log_printf("cmd: done (%d commands, %s) -> %s", n, err ? "ERROR" : "ok", !retired ? "COULD NOT BE RETIRED" : err ? "CMD.ERR" : "CMD.DONE");
    cmd_ran = 1; cmd_failed = err;
    if (!retired && (pending_boot || pending_reset)) {
        log_printf("cmd: CMD.TXT can be neither renamed nor deleted: pending boot/reset NOT executed (no reboot loop)");
        pending_boot = 0; pending_reset = 0;
    }
    if (pending_reset && !err) { log_printf("cmd: resetting now"); delay_ms(50); plat_reset(); }
    if (err) pending_boot = 0;
    pending_reset = 0;
}

/* What happens after the boot steps (docs/BOOTLOADER.md "Boot flow"):
 *   POWER held since the reset:  < 3 s = normal start;  >= 3 s (LED 10 Hz) = menu;
 *                                >= 10 s (LED 2.5 Hz) = \recovery.dat: a firmware-main package is installed
 *                                at once; an ICOM file only after POWER is released and pressed again within
 *                                5 s (LED long-on while it waits)
 *   normal start:  firmware-main valid and not 3 x unconfirmed -> hand-over
 *                  missing / invalid and \recovery.dat is a firmware-main package -> installed, then hand-over
 *   everything else -> menu */
static void boot_decide(void)
{
    int forced = 0, rec = 0;
    struct att a;
    if (key_boot_hold > 0) {
        log_printf("POWER is held since the start: release before 3 s = normal start, 3 s = menu, 10 s = recovery.dat");
        while (key_boot_hold > 0) {
            uint32_t t = ms_now();
            bg_poll();
            if (t >= 3000 && !forced) { forced = 1; led_key_override = -1; led_mode(LM_FAST, 0); log_printf("POWER held 3 s: menu forced (LED 10 Hz)"); boot_screen("opening the menu"); }
            if (t >= 10000 && !rec) { rec = 1; led_mode(LM_REC, 0); log_printf("POWER held 10 s: recovery.dat requested (LED 2.5 Hz) - release POWER"); boot_screen("release POWER: recovery.dat"); }
            if (t >= 60000) { log_printf("POWER still down after 60 s (stuck key?) - menu"); rec = 0; break; }
        }
        led_mode(LM_CODE, 0);
    }
    led_key_override = -1;
    if (rec) {
        int k = recovery_kind();
        log_printf("recovery (POWER 10 s): \\recovery.dat: %s", recovery_kind_text(k));
        if (k == REC_FWM) {
            boot_screen("installing recovery.dat ...");
            last_op_failed = cmd_action("recovery") != 0;
            if (!last_op_failed) cmd_action("boot");
        } else if (k == REC_ICOM) {
            uint32_t t0 = ms_now();
            int again = 0;
            log_printf("recovery: ICOM file - press POWER again within 5 s to REPLACE the bootloader and firmware-main by ICOM's firmware");
            boot_screen("ICOM file: press POWER again to restore ICOM");
            led_mode(LM_CONFIRM, 0);
            while (ms_now() - t0 < 5000 && !again) { bg_poll(); if (pwrk_pressed()) again = 1; }
            led_mode(LM_CODE, 0);
            if (again) { boot_screen("restoring ICOM - keep the power on"); last_op_failed = cmd_action("recovery YES-RESTORE-ICOM") != 0; }
            else log_printf("recovery: not confirmed - nothing written");
        } else last_op_failed = 1;
        menu_enter("recovery by POWER key");
        return;
    }
    if (forced) { menu_enter("POWER held 3 s"); return; }
    if (cmd_ran && cmd_failed) { last_op_failed = 1; menu_enter("the command file failed"); return; }
    if (cmd_ran && cmd_stay) { pending_boot = 0; menu_enter("asked by \\OPEN705\\CMD.TXT"); return; }
    if (pending_boot) { int f = pending_boot == 2; pending_boot = 0; cmd_action(f ? "boot force" : "boot"); menu_enter("firmware-main was not started"); return; }
    fwm_check(0); att_read(&a);
    if (fwm_state != FWM_OK && recovery_kind() == REC_FWM) {
        log_printf("firmware-main %s and \\recovery.dat is a firmware-main package: installing it", fwm_state_text());
        boot_screen("installing recovery.dat ...");
        last_op_failed = cmd_action("recovery") != 0;
    }
    if (fwm_state != FWM_OK) { menu_enter(fwm_state == FWM_MISSING ? "firmware-main missing" : "firmware-main invalid"); return; }
    if (a.usable && a.streak >= FWM_MAX_UNCONFIRMED) { menu_enter("firmware-main did not confirm 3 starts"); return; }
    boot_screen("starting ...");
    cmd_action("boot");
    menu_enter("firmware-main was not started");
}

uint32_t boot_arg[2];
int bl_started;

void svc_main(void)
{
    bl_started = boot_arg[0] == 0x4F373035u && boot_arg[1] == XIP_BASE + 0x400u && !memcmp((const void *)boot_arg[1], "OPEN705B", 8);
    led_init();
    key_tick();
    if (key_boot_hold > 0) led_key_override = 1;    /* POWER down at the start: LED solid until it is released or 3 s are over */
    sec_init();
    log_printf("==== open705 %s build %s ====", BL_VERSION_STR, __TIME__);
    log_printf("entry ok: vectors/stacks/bss set, I-cache on, MMU+D-cache off, DSFR=%04x WRCSR=%02x", REG16(DSFR), REG8(WDT_WRCSR));
    if (bl_started) log_printf("started by the start code in flash block 0: %s", (const char *)(boot_arg[1] + 0x20u));
    else log_printf("NOT started by the bootloader's own start code (r0 %08x)", boot_arg[0]);

    if (STEP("sd")) step_sd(); else STEP_FAULT("sd");
    if (STEP("flash")) step_flash(); else STEP_FAULT("flash");
    if (STEP("console (usb)")) { int r = con_init(); log_printf("con: init %s (%d)", r ? "FAILED" : "ok", r); } else STEP_FAULT("console");
    if (STEP("register commands")) cmd_register_all(); else STEP_FAULT("register");
    if (STEP("display")) step_display();
    else {                                  /* fault while the display came up: all of it off again, in two guarded stages */
        STEP_FAULT("display");
        if (STEP("display off")) disp_off("fault in the display step");
        else {
            STEP_FAULT("display off");
            if (STEP("LCD power off")) disp_force_off(); else STEP_FAULT("LCD power off");
        }
    }
    if (STEP("command file")) step_cmdfile(); else STEP_FAULT("command file");
    if (STEP("start")) boot_decide(); else { STEP_FAULT("start"); if (STEP("menu")) menu_enter("fault in the start step"); else STEP_FAULT("menu"); }
    boot_jb_armed = 0;

    led_code(led_status_code());
    log_printf("main loop: menu; LED code %d; idle limit %u min", led_cur_code, idle_limit_min);
    idle_touch();
    main_loop_running = 1;
    for (;;) {
        bg_poll();
        mon_poll();
        core_loop_extra();
    }
}

/* Core work of the main loop besides bg_poll(). Also called by the monitor's own loop after it
 * recovered from a fault (main/bootloader/core/mon/mon.c): the menu (POWER key, touch), the display link, the LED code.
 * Idle timeout: nobody has the console open, no command and no key for idle_limit_min minutes ->
 * restart, which starts firmware-main (a forgotten radio must not sit in the menu until the battery is
 * flat). Only when firmware-main is valid and confirmed its last starts; otherwise nothing happens. */
void core_loop_extra(void)
{
    static uint32_t last;
    uint32_t t = ms_now();
    if (con_connected()) idle_touch();
    disp_poll();
    sd_poll();
    menu_poll();
    t = ms_now();                                   /* a menu action may have taken long */
    if (t - last >= 500) { last = t; led_code(led_status_code()); }
    if (idle_limit_min && !op_inhibit && (int32_t)(t - idle_since_ms) > (int32_t)(idle_limit_min * 60000u)) {
        idle_touch();
        struct att at;
        att_read(&at);
        if (fwm_check(0) == FWM_OK && !(at.usable && at.streak >= FWM_MAX_UNCONFIRMED)) { log_printf("idle timeout: restarting (firmware-main will be started)"); plat_reset(); }
        log_printf("idle timeout: firmware-main cannot be started - staying in the menu, idle timeout off"); idle_limit_min = 0;
    }
}
