/* open705 diagnostic firmware - start-up sequence, console, main loop.
 * Every start-up step is logged before it runs and a CPU fault inside a step skips that step. */
#include "diag.h"
#include "sub_diag.h"
#include "m_bt.h"
#include "m_wlan.h"                     /* module WLAN: `wlan ...` */
#include "m_gps.h"
#include "m_ntp.h"                      /* time module: `ntp ...`, `time ...` */
#include "m_power.h"
#include "m_tx.h"
#include "m_audio.h"
#include "m_lftime.h"                   /* module m_lftime: DCF77 / e-CzasPL time sources, `lftime ...` */
#include "m_ifdsp.h"                    /* mif_is_on / mif_stop: the POWER key ends the receiver before power-off */
#include "m_boot.h"                     /* `dsp load ... keep`: ended before other lines, its time limit */
#include "m_radio.h"                    /* module RADIO: the operator application (M_RADIO.md) */
#include "m_cw.h"                       /* module m_cw: KEY jack, keyer, practice side tone (docs/CW_KEYER.md) */

int crumb_read(void);
void watch_cmd(const char *what);
void log_dump(void);
extern int log_verbose;
extern volatile int main_jb_armed, panic_count;
volatile int main_loop_running;     /* read by the emulation harness */
extern uint32_t main_jb[12];
extern struct regs panic_regs;
extern int panic_kind;
extern int key_ev_short, key_ev_long, diag_led_mode;
#define TX_PHRASE "I-AM-ON-A-DUMMY-LOAD-OR-EMULATOR"

#define STEP(name) (bg_poll(), log_printf("step: " name), main_jb_armed = 1, svc_setjmp(main_jb) == 0)
#define STEP_FAULT(name) log_printf("FAULT in step " name ": %s pc=%08x lr=%08x (skipped)", exc_name(panic_kind), panic_regs.pc, panic_regs.lr)

static void step_sd(void)
{
    sd_use();                               /* out.c: init, card-detect base level, mount, output files; logs each step */
}

/* The ONE place where this image tells the bootloader that it started ("boot confirmed"), called once the
 * console is up. The bootloader's contract for this is not final: today nothing is required, so this only
 * logs. When the contract is known (e.g. a flag in RAM, a register, a watchdog kick) it goes here. */
void diag_confirm_boot(void)
{
    boot_confirm_run();                     /* bootconf.c: bootloader 0.2 service block at r1, confirm() */
}

static void cmd_help(void)
{
    dprintf("commands:");
    dprintf("  list                 tests with group, evidence and last result");
    dprintf("  run all              every test except group tx");
    dprintf("  run <name>|<group>   one test, or one group (core ui i2c adc sub subdiag rails panel radio dsp rf tx); ends `band` (rfoff)");
    dprintf("  report               result table (also to \\DIAG\\REPORT.TXT)");
    dprintf("  watch keys|touch|adc|accel|gps|knobs   live view (any key ends it)");
    dprintf("  band <MHz>|<row>     receive path: stock RX frames of that band (7.074, 145.5; 0..28 = table row); stays until rfoff");
    dprintf("  bpf B0..B8|vhf|uhf | lpf L1..L7|none | preamp off|1|2 | att on|off   one change on top; rfpath = show; rfoff = idle");
    dprintf("  tx-arm " TX_PHRASE "   allow `run tx` / `run <tx test>`; tx-disarm");
    dprintf("  tx on | off | power <0..100> | freq <Hz> | timeout <s> | status | calc <Hz> <%%> | cal | page   transmit (needs tx-arm; M_TX.md)");
    dprintf("  subflash check | diag <word> | icom <file.dat> <word>   sub-CPU firmware (type subflash for the usage)");
    dprintf("  bt <subcommand>      Bluetooth module driver (type bt for the list; M_BT.md)");
    dprintf("  wlan on|off|status|scan|connect|ap|dns|tcp|udp|listen|http|console ...   WLAN module (type wlan for the usage)");
    dprintf("  gps on|off|status|sats|loc|rtc|log|page ...   GPS receiver driver (type gps for the usage)");
    dprintf("  power status | charge on|off | off | page ...            power module (type power help for the usage)");
    dprintf("  ntp status|server|sync|query|auto|offset ... | time source|status|sources|stats|tracking ...   time: GPS / NTP / chrony-style (type ntp, time; M_NTP.md)");
    dprintf("  audio <subcommand>   audio path: tone / WAV play, record, volume, mute, meters (type audio for the list; M_AUDIO.md)");
    dprintf("  screenshot [<file>] | usb | info      the picture the LCD controller shows: BMP to the SD card / over this console (tools/screenshot705.py); alias shot (SHOT.md)");
    dprintf("  lftime <subcommand>  time signals DCF77 77.5 kHz / e-CzasPL 225 kHz: start, stop, status, sync = set the RTC (type lftime; M_LFTIME.md)");
    dprintf("  ic553 backup|extract | fpga load|disc|status ... | dsp load|status ...   IC553 -> SD card (read only); FPGA / IF-DSP booted from SD files (type the word; M_BOOT.md)");
    dprintf("  radio on [Hz|MHz] [mode] | off | status | cfg | freq | band | mode | fil | step | af | mute | unmute | pre | att   operator application RADIO: LCD page, dial, bands (receive only; type radio; M_RADIO.md)");
    dprintf("  cw on|off|status|text|adc|save|load | mode|wpm|weight|ratio|reverse|mem|debounce|pitch|level|echo|boot ...   KEY jack keyer, PRACTICE side tone only (type cw; docs/CW_KEYER.md)");
    dprintf("  touch log on|off   raw touch at 25 Hz: pen, x y, raw X Y, z1 z2 if the controller answers (else \"no Z\")");
    dprintf("  ui list | reload | check <file> | export | screen <NAME> | theme <NAME>   RADIO's screens from layout files (docs/UI_LAYOUT_FORMAT.md)");
    dprintf("  ref [duty 0..511 | off | stock]   the TCXO trim REFV (P8_14 PWM1G): set up as stock whenever PWRS rises, from the calibration block (RAM only)");
    dprintf("  page [inputs|audio|radio|<n>] | log | logv on|off | ver | reboot (watchdog reset -> bootloader)");
}

static void cmd_list(void)
{
    for (int i = 0; i < n_tests; i++) {
        const struct test *t = &tests[i];
        dprintf("[%02d] %-10s %-6s %-4s %s  {%s}%s", i + 1, t->name, t->group, results[i].ran ? st_name(results[i].st) : "-", t->what, t->evid,
                (t->flags & TF_TX) ? " [tx: needs tx-arm]" : (t->flags & TF_PWRS) ? " [PWRS]" : "");
    }
    for (int i = 0; i < n_unknown; i++) dprintf("[--] %s: UNKNOWN - not tested", unknown_list[i]);
}

static void exec_line(char *line)
{
    char *arg = line;
    while (*arg && *arg != ' ') arg++;
    if (*arg) { *arg++ = 0; while (*arg == ' ') arg++; }
    for (char *e = arg + strlen(arg); e > arg && (e[-1] == ' ' || e[-1] == '\r' || e[-1] == '\n'); ) *--e = 0;
    if (!*line) return;
    if (streq(line, "help") || streq(line, "?")) cmd_help();
    else if (streq(line, "list")) cmd_list();
    else if (streq(line, "report")) report_print();
    else if (streq(line, "run")) {
        int i;
        if (streq(arg, "all")) run_all();
        else if ((i = test_find(arg)) >= 0) {
            if ((tests[i].flags & TF_TX) && !tx_armed) dprintf("refused: %s is a transmit test; type: tx-arm " TX_PHRASE, arg);
            else run_one(i);
        } else {
            int found = 0;
            for (i = 0; i < n_tests; i++) if (streq(tests[i].group, arg)) found = 1;
            if (!found) dprintf("no test or group '%s' (see list)", arg);
            else if (streq(arg, "tx") && !tx_armed) dprintf("refused: group tx is not armed; type: tx-arm " TX_PHRASE);
            else run_group(arg);
        }
    }
    else if (rfp_cmd(line, arg)) { }
    else if (streq(line, "watch")) watch_cmd(arg);
    else if (streq(line, "ref")) { void m_ref_cmd(char *a); m_ref_cmd(arg); }    /* 20261220v78: the TCXO trim REFV (m_ref.c) */
    else if (streq(line, "tx")) m_tx_cmd(arg);
    else if (streq(line, "tx-arm")) {
        if (streq(arg, TX_PHRASE)) { tx_armed = 1; rprintf("TX ARMED from the console: group tx may run (transmitter on a dummy load or emulator, as typed)"); }
        else dprintf("refused: type exactly: tx-arm " TX_PHRASE);
    }
    else if (streq(line, "subflash")) { rfp_off(); subflash_cmd(arg); }     /* the sub-CPU updater starts from the idle state, like a test */
    else if (streq(line, "dv")) { void dv_cmd(char *a); dv_cmd(arg); }      /* module DV-DSP (m_dvdsp_t.c) */
    else if (streq(line, "ifdsp")) { void ifdsp_cmd(char *a); ifdsp_cmd(arg); }    /* module m_ifdsp (m_ifdsp.c) */
    else if (streq(line, "wlan")) wlan_cmd(arg);            /* module WLAN (m_wlan_cmd.c) */
    else if (streq(line, "gps")) m_gps_cmd(arg);
    else if (streq(line, "i2c")) { void m_dbg_i2c_cmd(char *a); m_dbg_i2c_cmd(arg); }      /* hardware debug aids (m_dbg.c) */
    else if (streq(line, "dbg")) { void m_dbg_cmd(char *a); m_dbg_cmd(arg); }
    else if (streq(line, "blmenu")) { int m_dbg_blmenu(void); m_dbg_blmenu(); }
    else if (streq(line, "peek")) { void m_dbg_peek_cmd(char *a); m_dbg_peek_cmd(arg); }
    else if (streq(line, "screenshot") || streq(line, "shot")) m_shot_cmd(arg);     /* the picture on the LCD over the console (m_shot.c) */
    else if (streq(line, "ntp")) m_ntp_cmd(arg);              /* time module (m_ntp.c) */
    else if (streq(line, "time")) m_time_cmd(arg);            /* chrony-style client (m_ntp_chrony.c) */
    else if (streq(line, "audio")) m_audio_cmd(arg);          /* module AUDIO (m_audio_cmd.c) */
    else if (streq(line, "lftime")) m_lftime_cmd(arg);        /* module m_lftime (m_lftime.c) */
    else if (streq(line, "radio")) m_radio_cmd(arg);          /* module RADIO (m_radio.c) */
    else if (streq(line, "cw")) m_cw_cmd(arg);                /* module m_cw (m_cw.c): keyer, practice side tone */
    else if (streq(line, "ui")) { void m_ui_cmd(char *a); m_ui_cmd(arg); }      /* RADIO's layouts and themes (m_ui_lay.c) */
    else if (streq(line, "touch")) { void m_touch_cmd(char *a); m_touch_cmd(arg); }   /* raw touch log at 25 Hz (m_touchlog.c) */
    else if (streq(line, "power")) power_cmd(arg);
    else if (streq(line, "ic553")) { void m_boot_ic553_cmd(char *a); m_boot_ic553_cmd(arg); }      /* module m_boot (m_boot.c): IC553 backup / extract */
    else if (streq(line, "fpga")) { void m_boot_fpga_cmd(char *a); m_boot_fpga_cmd(arg); }         /* FPGA boot source from the SD card, discovery read-out */
    else if (streq(line, "dsp")) { void m_boot_dsp_cmd(char *a); m_boot_dsp_cmd(arg); }            /* IF-DSP boot source from the SD card */
    else if (streq(line, "tx-disarm")) { tx_armed = 0; rprintf("tx disarmed"); }
    else if (streq(line, "page")) {
        if (streq(arg, "inputs")) { ui_page = ui_inputs_page(); ui_redraw(); }
        else if (streq(arg, "audio")) { ui_page = ui_audio_page(); ui_redraw(); }
        else if (streq(arg, "radio")) { ui_page = ui_radio_page(); ui_redraw(); }
        else if (*arg >= '1' && *arg <= '9') { ui_page = (*arg - '1') % (ui_gps_page() + 1); ui_redraw(); }    /* the pages of the NEXT PAGE cycle */
        else ui_next_page();
    }
    else if (streq(line, "bt")) m_bt_cmd(arg);                 /* m_bt.c: Bluetooth module driver */
    else if (streq(line, "log")) log_dump();
    else if (streq(line, "logv")) { log_verbose = streq(arg, "on"); dprintf("log lines on the console: %s", log_verbose ? "on" : "off"); }
    else if (streq(line, "ver") || streq(line, "version")) {
        dprintf("open705 diagnostics %s, built %s, load 0x%08x, flags %x", DIAG_VERSION, __DATE__ " " __TIME__, DIAG_LOAD, boot_flags);
#ifdef ICOM_CODE
        dprintf("build: EMULATION (ICOM code paths compiled in: -DICOM_CODE) - not for the radio");
#else
        dprintf("build: radio (no ICOM code: nothing booted from IC553, ICOM's images refused)");
#endif
    }
    else if (streq(line, "reboot") || streq(line, "bootmenu")) {   /* 20261220: `bootmenu` = blmenu + reboot; both detach USB first (con_detach, lib/usb0.c) */
        void con_detach(void); int m_dbg_blmenu(void);
        if (line[0] == 'b' && m_dbg_blmenu() != 0) { dprintf("bootmenu: FAILED (CMD.TXT not written): no restart"); return; }
        rfp_off(); m_time_shutdown();
        dprintf(line[0] == 'b' ? "bootmenu: USB detach, watchdog reset -> the bootloader stays in its menu" : "USB detach, watchdog reset -> bootloader");
        for (int i = 0; i < 300; i++) { bg_poll(); delay_us(1000); }
        safe_state(); con_detach(); plat_reset();
    }
    else dprintf("unknown command '%s' (help)", line);
}

static char lbuf[128];
static int llen;
static volatile int in_cmd;
static void prompt(void) { con_raw("diag> ", 6); }

/* ---- POWER key held 2 s = power off (owner's request 2026-12-08; short press = next page, RE-RUN ALL stays on the touch
 * button and `run all`). Only from the main loop: a press made while a job blocked it (a console command such as
 * `subflash`, `ic553`, `fpga` / `dsp load`, or a watch view) is REFUSED with a console line; a test run is asked to end
 * (as Ctrl-C) and the radio goes off after it. Receive, audio, time-signal decoding and transmit are ended the normal
 * way first; then m_power's power_off(): charge-while-off when a source charges the pack, else deep standby. */
extern const char *volatile diag_job;
extern volatile int diag_job_abortable;
extern char key_long_job[40];
extern int key_long_abort;
static char job_name[40];
static void job_begin(const char *what, int abortable) { diag_job_abortable = abortable; diag_job = what; }
static void job_end(void) { diag_job = 0; diag_job_abortable = 0; }
static void run_all_job(const char *what) { m_boot_before_cmd("run all"); job_begin(what, 1); run_all(); job_end(); }

void power_key_long(void)
{
    if (key_long_job[0] && !key_long_abort) {
        dprintf("power: POWER key held while %s ran: NOT switched off (never in the middle of a job) - hold POWER 2 s again", key_long_job);
        ui_status("POWER held during a job: not off - hold it again");
        key_long_job[0] = 0;
        return;
    }
    if (key_long_abort) dprintf("power: POWER key held 2 s during %s: run ended, switching off", key_long_job);
    else dprintf("power: POWER key held 2 s - switching off");
    key_long_job[0] = 0; key_long_abort = 0; abort_clear();
    inputs_suspend();
    m_radio_end("power off");               /* module RADIO: receiver off the normal way */
    m_boot_before_cmd("power off");         /* a program kept by `dsp load ... keep`: reset, rails off */
    m_lftime_before_cmd("power off");       /* time-signal decoding ended, receiver given back */
    m_audio_before_cmd("power off");        /* audio session closed */
    m_tx_before_cmd("power off");           /* transmit ended the normal way (it never stays on through this) */
    if (mif_is_on()) mif_stop();            /* receiver: muted, DSP + FPGA in reset, rails given back */
    rfp_off();                              /* RF front end idle */
    power_off("POWER key", 0);              /* does not return in deep standby; charge-while-off: the main loop goes on in that state */
}

/* one command line with every hook a typed line gets (module RADIO's autostart types `radio on ...` through this) */
static void hooks_and_exec(char *l)
{
    m_radio_before_cmd(l);              /* module RADIO: a line that is not its own (or read only) ends it first - `run ...` never starts with it on */
    if (!m_shot_line(l)) {              /* `screenshot ...` only reads: the page on the LCD and what runs behind it (INPUTS page,
                                         * time-signal decoding, audio session) stay as they are; transmit ends as for every line */
        inputs_suspend();               /* LCD page INPUTS gives PWRS back for the command; the main loop resumes it */
        m_boot_before_cmd(l);           /* module m_boot: a program kept by `dsp load ... keep` ends before any other line */
        m_lftime_before_cmd(l);         /* module m_lftime, BEFORE module AUDIO: any line but `lftime ...` ends its decoding, receiver given back */
        m_audio_before_cmd(l);          /* module AUDIO, BEFORE the transmit module's hook: it notes whether transmit was on when the
                                         * line arrived (audio then refuses); any line but `audio ...` closes the audio session */
    }
    m_tx_before_cmd(l);                 /* transmit module: any console line but `tx ...` ends transmit first */
    {
        char w[21]; int n = 0;
        while (l[n] && l[n] != ' ' && n < 20) { w[n] = l[n]; n++; }
        w[n] = 0;
        snprintf_(job_name, sizeof job_name, "console command `%s`", w);
        job_begin(job_name, streq(w, "run"));                   /* `run ...` = a test run: a long press ends it */
    }
    exec_line(l);
    job_end();
}
void diag_exec(const char *line)
{
    static char b[128];
    snprintf_(b, sizeof b, "%s", line);
    log_printf("exec: %s", b);
    hooks_and_exec(b);
}

static void console_poll(void)
{
    int c;
    while ((c = con_getc()) >= 0) {
        if (c == '\r' || c == '\n') {
            con_raw("\r\n", 2);
            lbuf[llen] = 0; llen = 0;
            in_cmd = 1;
            hooks_and_exec(lbuf);
            in_cmd = 0;
            for (int i = 0; i < 50; i++) bg_poll();
            dprintf("=DONE");
            for (int i = 0; i < 50; i++) bg_poll();
            prompt();
        } else if (c == 8 || c == 127) { if (llen) { llen--; con_raw("\b \b", 3); } }
        else if (c >= 0x20 && llen < (int)sizeof lbuf - 1) { char e = (char)c; lbuf[llen++] = e; con_raw(&e, 1); }
    }
}

void fw_main(uint32_t r0)
{
    int crumb, tb;
    static uint8_t was_connected;
    boot_flags = r0;
    tb = timebase_init();
    led_init();
    crumb = crumb_read();
    log_printf("==== open705 diagnostics %s, built %s, flags %x ====", DIAG_VERSION, __DATE__ " " __TIME__, r0);
    log_printf("entry ok: FRQCR %04x FRQCR2 %04x WTCSR %02x WRCSR %02x", REG16(0xFCFE0010u), REG16(0xFCFE0014u), REG8(WDT_WTCSR), REG8(WDT_WRCSR));

    log_printf("time base: %s", tb ? "PMU cycle counter (OSTM1 does NOT count: delays assume 384 MHz)" : "OSTM1, 32 MHz");
    if (STEP("sd")) step_sd(); else STEP_FAULT("sd");
    if (STEP("console (usb)")) { int r = con_init(); log_printf("con: init %s (%d)", r ? "FAILED" : "ok", r); } else STEP_FAULT("console");
    diag_confirm_boot();
    if (STEP("lcd + sub-cpu + touch")) ui_init(); else STEP_FAULT("lcd");
    if (STEP("power")) power_init(); else STEP_FAULT("power");
    if (STEP("radio cfg")) m_radio_boot_cfg(); else STEP_FAULT("radio cfg");      /* \OPEN705\RADIO.CFG (PWRS off): autostart, runall */
    main_jb_armed = 0;

    rprintf("==== open705 diagnostics %s (firmware-main at 0x%08x) ====", DIAG_VERSION, DIAG_LOAD);
    if (crumb >= 0) {
        results[crumb].st = T_FAIL; results[crumb].ran = 1;
        snprintf_(results[crumb].msg, sizeof results[crumb].msg, "did not return: the chip was reset during this test");
        rprintf("[%02d] %-10s FAIL %s", crumb + 1, tests[crumb].name, results[crumb].msg);
        rprintf("automatic run skipped after that reset - type `run all` to run it again");
        ui_redraw();
    } else if (!(boot_flags & BF_NOAUTO) && !power_boot_charge_only()) {
        if (m_radio_cfg_runall()) {         /* RADIO.CFG runall=0: no automatic run (the operator wants the receiver at once) */
            main_jb_armed = 1;
            if (svc_setjmp(main_jb) == 0) run_all_job("the automatic test run");
            else rprintf("FAULT outside a test during the automatic run: %s pc=%08x lr=%08x", exc_name(panic_kind), panic_regs.pc, panic_regs.lr);
        }
        m_radio_autostart_arm();            /* RADIO.CFG autostart=1: RADIO starts in the main loop (not after a reset in a test, not charge-only) */
    }
    job_end();                              /* (a fault inside the automatic run left it set) */
    ui_status("ready: console `help`; POWER short=page, 2 s=OFF");
    dprintf("ready - type help");
    main_loop_running = 1;

    main_jb_armed = 1;
    if (svc_setjmp(main_jb) != 0) {
        rprintf("FAULT in the main loop: %s pc=%08x lr=%08x - continuing", exc_name(panic_kind), panic_regs.pc, panic_regs.lr);
        llen = 0; ui_hold = 0; job_end();
        inputs_fault_reset(); if (ui_page == ui_inputs_page()) ui_page = 0;
        m_audio_page_fault(); if (ui_page == ui_audio_page()) ui_page = 0;
        m_lftime_fault();
        m_radio_fault();
        m_cw_fault();
        { void m_boot_fault(void); m_boot_fault(); }
        if (in_cmd) { in_cmd = 0; dprintf("=DONE"); prompt(); }     /* the console command that faulted is over */
    }
    for (;;) {
        diag_poll();
        power_poll();
        ui_poll();
        { void m_touch_log_poll(void); m_touch_log_poll(); }   /* `touch log on`: 25 lines a second (m_touchlog.c) */
        m_tx_poll();                        /* transmit module: time-out, protections, automatic off, LCD page TX */
        { void m_ifdsp_poll(void); m_ifdsp_poll(); }                  /* receiver module: PLL lock supervision at 25 MHz and above (hold while unlocked) */
        if (con_connected() && !was_connected) { was_connected = 1; prompt(); }
        if (!con_connected()) was_connected = 0;
        console_poll();
        if (ui_req_rerun) { m_tx_poll(); ui_req_rerun = 0; inputs_suspend(); m_radio_end("RE-RUN ALL");    /* (a request made after this pass's m_tx_poll: transmit ends first) */ m_lftime_abort(); m_audio_suspend(); run_all_job("the test run (RE-RUN ALL)"); if (con_connected()) prompt(); }
        job_begin("subflash (LCD button)", 0); subflash_poll(); job_end();   /* LCD page SUB-CPU: what a button asked for */
        m_gps_poll();                       /* GPS driver, track log, LCD page GPS */
        m_ntp_poll();                       /* time module: automatic NTP queries, chrony-style engine */
        inputs_poll();                      /* LCD page INPUTS: live while shown (PWRS on), left = PWRS off */
        m_audio_page_poll();                /* LCD page AUDIO: live session while shown */
        m_radio_poll();                     /* module RADIO: page, dial / encoder / keys, S-meter, autostart (after inputs_poll: the encoder pins) */
        m_cw_poll();                        /* module m_cw: side-tone words (main loop only: never inside a link transfer), practice note */
        m_lftime_poll();                   /* module m_lftime: background decoding of a time signal */
        m_boot_poll();                      /* module m_boot: time limit of a program kept by `dsp load ... keep` */
    }
}
