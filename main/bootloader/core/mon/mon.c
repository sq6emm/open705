/* open705 bootloader - debug monitor: human console, guarded memory access, binary block transfer,
 * load-and-run, fault recovery. Transport = con_* (USB CDC). GDB remote protocol: gdb.c.
 *
 * Fault model (mon_fault is called by the core's exception entry with the full context):
 *   probe armed  -> a monitor memory access hit a bad address: the access returns -1
 *   run armed    -> the debuggee (uploaded code / gdb program, SYS mode) stopped: mon_run() returns
 *   otherwise    -> the monitor or a core command itself crashed: log + report, SVC stack is reset
 *                   and the main loop is re-entered (mon_recover). The USB link survives all three.
 */
#include "mon.h"
#include "usb/usb0.h"

#define MAXCMD 48
#define LINE   200

struct fault_info mon_last_fault;
struct regs dbg;
int mon_unlocked;
int mon_brk = 1;                            /* break-in by host activity while uploaded code runs */

static struct { const char *name, *help; mon_cmd_fn fn; } reg[MAXCMD];
static int nreg;
static char line[LINE];
static int llen;
static uint32_t probe_jb[12], run_jb[12];
static volatile int probe_armed, run_armed;
static volatile int mon_panics, recovering;
static struct fault_info panic_info;
static uint32_t panic_lr;

extern char __stack_svc[];
void con_fault_reset(void);
void core_loop_extra(void) __attribute__((weak));
void gdb_fault_abort(void);

/* ---------------- output ---------------- */
void mprintf(const char *fmt, ...)
{
    char b[200];
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf_(b, sizeof b - 2, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof b - 3) n = (int)sizeof b - 3;
    b[n++] = '\r'; b[n++] = '\n';
    con_write(b, n);
}
/* strings that do not come from this file (command names/help of the core, user input) are written
 * directly, never through a %s of the shared formatter (main/bootloader/core/util.c vsnprintf_ does not terminate
 * when a %s argument overflows the buffer) */
static void mputs(const char *s) { if (s) con_write(s, (int)strlen(s)); }
static void prompt(void) { if (!gdb_active) con_write("svc> ", 5); }

/* ---------------- faults ---------------- */
static void mon_recover(void) __attribute__((noreturn));

void mon_fault(void *ctx, int kind)
{
    struct regs *r = ctx;
    mon_last_fault.kind = kind; mon_last_fault.pc = r->pc; mon_last_fault.cpsr = r->cpsr;
    mon_last_fault.dfar = read_dfar(); mon_last_fault.dfsr = read_dfsr();
    mon_last_fault.ifar = read_ifar(); mon_last_fault.ifsr = read_ifsr();
    if (kind == EXC_IRQ) {                          /* only source: USB activity while the debuggee runs */
        usb0_brk_ack();
        if (!run_armed) return;                     /* stray: masked at the source now, resume */
    }
    if (probe_armed) { probe_armed = 0; svc_longjmp(probe_jb, kind); }
    if (run_armed)   { run_armed = 0; dbg = *r; svc_longjmp(run_jb, kind); }
    /* the monitor / a core command crashed: restart the loop on a fresh SVC stack */
    panic_info = mon_last_fault; panic_lr = r->lr; mon_panics++;
    {
        static uint32_t jb[12];
        memset(jb, 0, sizeof jb);
        jb[0] = 0xD3;                               /* SVC mode, IRQ/FIQ masked, ARM */
        jb[9] = (uint32_t)__stack_svc;
        jb[10] = (uint32_t)mon_recover;
        svc_longjmp(jb, 1);
    }
}

static void fault_line(const char *who, const struct fault_info *f, uint32_t lr)
{
    char b[180];
    int n = snprintf_(b, sizeof b, "FAULT %s in %s: pc=%08x cpsr=%08x lr=%08x", exc_name(f->kind), who, f->pc, f->cpsr, lr);
    if (f->kind == EXC_DABT) snprintf_(b + n, (int)sizeof b - n, " DFAR=%08x DFSR=%08x", f->dfar, f->dfsr);
    if (f->kind == EXC_PABT) snprintf_(b + n, (int)sizeof b - n, " IFAR=%08x IFSR=%08x", f->ifar, f->ifsr);
    log_printf("%s", b);
    mprintf("%s", b);
}

static void mon_recover(void)
{
    con_sink = 0;
    con_fault_reset();
    llen = 0;
    panic_count++;
    if (recovering++) {
        /* a second fault while reporting the first one (e.g. the log/SD path is what crashes):
         * no more reporting, just keep the link and the loop alive */
    } else if (gdb_active) {
        log_printf("FAULT %s in monitor (gdb request): pc=%08x lr=%08x DFAR=%08x DFSR=%08x IFAR=%08x IFSR=%08x", exc_name(panic_info.kind),
                   panic_info.pc, panic_lr, panic_info.dfar, panic_info.dfsr, panic_info.ifar, panic_info.ifsr);
        gdb_fault_abort();
    } else {
        con_write("\r\n", 2);
        fault_line("monitor", &panic_info, panic_lr);
        mprintf("monitor recovered (stack reset, main loop restarted); USB link kept");
    }
    recovering = 0;
    prompt();
    for (;;) {
        bg_poll();
        mon_poll();
        if (core_loop_extra) core_loop_extra();
    }
}

/* ---------------- guarded memory ---------------- */
static int pick_width(uint32_t addr, uint32_t len, int width)
{
    if (width == 1 || width == 2 || width == 4) return width;
    if (len == 4 && !(addr & 3)) return 4;
    if (len == 2 && !(addr & 1)) return 2;
    return 1;
}

int mon_mem_read(uint32_t addr, void *buf, uint32_t len, int width)
{
    volatile uint32_t i = 0;
    uint8_t *b = buf;
    width = pick_width(addr, len, width);
    if (svc_setjmp(probe_jb)) return -1;
    probe_armed = 1;
    for (; i + (uint32_t)width <= len; i += (uint32_t)width) {
        if (width == 4)      { uint32_t v = REG32(addr + i); memcpy(b + i, &v, 4); }
        else if (width == 2) { uint16_t v = REG16(addr + i); memcpy(b + i, &v, 2); }
        else                 b[i] = REG8(addr + i);
    }
    for (; i < len; i++) b[i] = REG8(addr + i);
    probe_armed = 0;
    return 0;
}

int mon_mem_write(uint32_t addr, const void *buf, uint32_t len, int width)
{
    volatile uint32_t i = 0;
    const uint8_t *b = buf;
    if (!addr_write_allowed(addr, len, mon_unlocked)) return -2;
    width = pick_width(addr, len, width);
    if (svc_setjmp(probe_jb)) return -1;
    probe_armed = 1;
    for (; i + (uint32_t)width <= len; i += (uint32_t)width) {
        if (width == 4)      { uint32_t v; memcpy(&v, b + i, 4); REG32(addr + i) = v; }
        else if (width == 2) { uint16_t v; memcpy(&v, b + i, 2); REG16(addr + i) = v; }
        else                 REG8(addr + i) = b[i];
    }
    for (; i < len; i++) REG8(addr + i) = b[i];
    probe_armed = 0;
    return 0;
}

/* ---------------- debuggee ---------------- */
void mon_dbg_reset(void)
{
    memset(&dbg, 0, sizeof dbg);
    dbg.sp = USER_STACK;
    dbg.lr = (uint32_t)user_return;
    dbg.pc = USER_BASE;
    dbg.cpsr = 0xDF;
}

int mon_run(void)
{
    int k;
    /* uploaded code (probes, gdb programs) starts from the state it was written for: LCD off, sub-CPU in standby */
    if (disp_is_on()) disp_off("uploaded code starts - `display on` brings it back");
    /* always SYS mode (the monitor is in SVC mode: separate sp/lr bank), IRQ/FIQ masked, keep flags + T */
    dbg.cpsr = (dbg.cpsr & 0xFE0FFC20u) | 0xDFu;      /* keep NZCVQ, IT, GE, T */
    if (dbg.pc & 1u) { dbg.pc &= ~1u; dbg.cpsr |= 0x20u; }
    if (!(dbg.cpsr & 0x20u)) dbg.pc &= ~3u;
    con_flush(200);
    if (mon_brk) {                                  /* host activity must be able to stop a runaway debuggee */
        if (usb0_brk_arm()) return EXC_IRQ;
        dbg.cpsr &= ~0x80u;                         /* IRQ open for the debuggee only */
    }
    k = svc_setjmp(run_jb);
    if (k == 0) {
        exc_regs = dbg;
        icache_flush();
        run_armed = 1;
        exc_resume();
    }
    usb0_brk_disarm();
    return k;
}

int mon_is_bkpt(uint32_t pc, uint32_t cpsr)
{
    uint32_t w = 0; uint16_t h = 0;
    if (cpsr & 0x20u) return mon_mem_read(pc, &h, 2, 1) == 0 && h == BKPT_THUMB;
    return mon_mem_read(pc, &w, 4, 1) == 0 && w == BKPT_ARM;
}

static void show_regs(void)
{
    mprintf("r0=%08x r1=%08x r2=%08x r3=%08x r4=%08x r5=%08x r6=%08x r7=%08x", dbg.r[0], dbg.r[1], dbg.r[2], dbg.r[3], dbg.r[4], dbg.r[5], dbg.r[6], dbg.r[7]);
    mprintf("r8=%08x r9=%08x r10=%08x r11=%08x r12=%08x sp=%08x lr=%08x pc=%08x", dbg.r[8], dbg.r[9], dbg.r[10], dbg.r[11], dbg.r[12], dbg.sp, dbg.lr, dbg.pc);
    mprintf("cpsr=%08x (%s)  last fault: %s pc=%08x DFAR=%08x DFSR=%08x IFAR=%08x IFSR=%08x", dbg.cpsr, (dbg.cpsr & 0x20) ? "thumb" : "arm",
            exc_name(mon_last_fault.kind), mon_last_fault.pc, mon_last_fault.dfar, mon_last_fault.dfsr, mon_last_fault.ifar, mon_last_fault.ifsr);
}

static void report_stop(int k)
{
    if (k == EXC_SVC && dbg.pc == (uint32_t)user_return) { mprintf("=RET r0=%08x r1=%08x", dbg.r[0], dbg.r[1]); return; }
    if (k == EXC_UNDEF && mon_is_bkpt(dbg.pc, dbg.cpsr)) { mprintf("=STOP breakpoint pc=%08x", dbg.pc); return; }
    if (k == EXC_IRQ) { mprintf("=STOP interrupted by the host (key / USB event) at pc=%08x; `cont` resumes", dbg.pc); return; }
    {
        struct fault_info f = mon_last_fault;
        f.kind = k; f.pc = dbg.pc; f.cpsr = dbg.cpsr;
        fault_line("uploaded code", &f, dbg.lr);
        mprintf("=STOP %s pc=%08x (monitor alive; `regs` shows the context)", exc_name(k), dbg.pc);
    }
}

/* ---------------- built-in commands ---------------- */
static int width_of(const char *cmd, int def)
{
    const char *d = strchr(cmd, '.');
    if (!d) return def;
    return d[1] == 'b' ? 1 : d[1] == 'w' ? 2 : 4;
}

static int c_md(int argc, char **argv)
{
    uint32_t a, n = 0, v;
    int w = width_of(argv[0], 4), per = 16 / w;
    char b[100];
    if (argc < 2 || parse_u32(argv[1], &a)) { mprintf("usage: md[.b|.w|.l] <addr> [count]"); return -1; }
    if (argc > 2 && parse_u32(argv[2], &n)) return -1;
    if (!n) n = 64 / (uint32_t)w;
    a &= ~(uint32_t)(w - 1);
    while (n) {
        int p = snprintf_(b, sizeof b, "%08x:", a);
        for (int i = 0; i < per && n; i++, n--, a += (uint32_t)w) {
            v = 0;
            if (mon_mem_read(a, &v, (uint32_t)w, w)) {
                b[p] = 0; mprintf("%s", b);
                mprintf("ERR fault reading %08x (DFAR=%08x DFSR=%08x)", a, mon_last_fault.dfar, mon_last_fault.dfsr);
                return -1;
            }
            p += snprintf_(b + p, (int)sizeof b - p, w == 1 ? " %02x" : w == 2 ? " %04x" : " %08x", v);
        }
        mprintf("%s", b);
        bg_poll();
    }
    return 0;
}

static int wr_err(int r, uint32_t a)
{
    if (r == -2) mprintf("ERR write to %08x refused by policy%s", a, mon_unlocked ? "" : " (protected range: `unlock <token>` first; flash window: never)");
    else if (r) mprintf("ERR fault writing %08x (DFAR=%08x DFSR=%08x)", a, mon_last_fault.dfar, mon_last_fault.dfsr);
    return r;
}

static int c_mw(int argc, char **argv)
{
    uint32_t a, v, n = 1;
    int w = width_of(argv[0], 4), r;
    if (argc < 3 || parse_u32(argv[1], &a) || parse_u32(argv[2], &v) || (argc > 3 && parse_u32(argv[3], &n))) {
        mprintf("usage: mw[.b|.w|.l] <addr> <value> [count]   mf[.b|.w|.l] <addr> <bytes> <value>"); return -1;
    }
    if (argv[0][1] == 'f') { uint32_t t = v; v = n; n = t / (uint32_t)w; }      /* mf addr len value */
    for (; n; n--, a += (uint32_t)w) {
        if ((r = mon_mem_write(a, &v, (uint32_t)w, w)) != 0) return wr_err(r, a);
        if (!(n & 0xFFF)) bg_poll();
    }
    return 0;
}

static int c_regs(int argc, char **argv)
{
    static const char *const names[] = { "r0", "r1", "r2", "r3", "r4", "r5", "r6", "r7", "r8", "r9", "r10", "r11", "r12", "sp", "lr", "pc", "cpsr" };
    uint32_t v;
    if (argc == 3 && !parse_u32(argv[2], &v)) {
        for (int i = 0; i < 17; i++) if (streq(argv[1], names[i])) { ((uint32_t *)&dbg)[i] = v; return 0; }
        mprintf("ERR no such register"); return -1;
    }
    show_regs();
    return 0;
}

static int c_go(int argc, char **argv)
{
    uint32_t a, v;
    if (argc < 2 || parse_u32(argv[1], &a)) { mprintf("usage: go <addr> [r0 r1 r2 r3]  (odd addr = Thumb; returns with bx lr)"); return -1; }
    mon_dbg_reset();
    for (int i = 0; i < 4 && i + 2 < argc; i++) if (!parse_u32(argv[i + 2], &v)) dbg.r[i] = v;
    dbg.pc = a;
    log_printf("mon: go %08x", a);
    report_stop(mon_run());
    return 0;
}

static int c_cont(int argc, char **argv)
{
    (void)argc;
    int k = argv[0][0] == 's' ? mon_step() : mon_run();
    if (k < 0) { mprintf("ERR cannot step here (successor not writable RAM)"); return -1; }
    if (k == 0) mprintf("=STEP pc=%08x", dbg.pc); else report_stop(k);
    if (argv[0][0] == 's') show_regs();
    return 0;
}

static int c_crc(int argc, char **argv)
{
    uint32_t a, n, crc = 0;
    uint8_t b[256];
    if (argc < 3 || parse_u32(argv[1], &a) || parse_u32(argv[2], &n)) { mprintf("usage: crc <addr> <len>"); return -1; }
    for (uint32_t k; n; n -= k, a += k) {
        k = n > sizeof b ? sizeof b : n;
        if (mon_mem_read(a, b, k, 1)) { mprintf("=ERR fault reading %08x", a); return -1; }
        crc = crc32_upd(crc, b, k);
        if (!(a & 0xFFFF)) bg_poll();
    }
    mprintf("=CRC %08x", crc);
    return 0;
}

/* rb <addr> <len>: "=RB <len> <crc32>" CR LF, <len> raw bytes, CR LF "=OK" */
static int c_rb(int argc, char **argv)
{
    uint32_t a, n, crc = 0, x, k;
    uint8_t b[256];
    if (argc < 3 || parse_u32(argv[1], &a) || parse_u32(argv[2], &n) || n > 0x100000u) { mprintf("=ERR usage: rb <addr> <len<=0x100000>"); return -1; }
    for (x = 0; x < n; x += k) {
        k = n - x > sizeof b ? sizeof b : n - x;
        if (mon_mem_read(a + x, b, k, 1)) { mprintf("=ERR fault reading %08x", a + x); return -1; }
        crc = crc32_upd(crc, b, k);
    }
    mprintf("=RB %u %08x", n, crc);
    for (x = 0; x < n; x += k) {
        k = n - x > sizeof b ? sizeof b : n - x;
        if (mon_mem_read(a + x, b, k, 1)) memset(b, 0, k);
        con_write(b, (int)k);
        bg_poll();
    }
    mprintf("");
    mprintf("=OK");
    return 0;
}

/* wb <addr> <len> <crc32>: answers "=WB go", then takes <len> raw bytes, answers "=OK <crc>" / "=ERR .." */
static int c_wb(int argc, char **argv)
{
    uint32_t a, n, want, crc = 0, x = 0, t0, bad = 0, badaddr = 0;
    int r, werr = 0;
    uint8_t b[256];
    if (argc < 4 || parse_u32(argv[1], &a) || parse_u32(argv[2], &n) || parse_u32(argv[3], &want)) { mprintf("=ERR usage: wb <addr> <len> <crc32>"); return -1; }
    if (!addr_write_allowed(a, n, mon_unlocked)) { mprintf("=ERR refused by write policy"); return -1; }
    mprintf("=WB go");
    t0 = ms_now();
    while (x < n) {
        uint32_t k = n - x > sizeof b ? sizeof b : n - x;
        int got = con_read(b, (int)k);
        if (got <= 0) {
            bg_poll();
            if (ms_now() - t0 > 3000u) { mprintf("=ERR timeout after %u of %u bytes", x, n); return -1; }
            continue;
        }
        t0 = ms_now();
        crc = crc32_upd(crc, b, (uint32_t)got);
        if (!bad && (r = mon_mem_write(a + x, b, (uint32_t)got, 1)) != 0) { bad = 1; werr = r; badaddr = a + x; }
        x += (uint32_t)got;
    }
    icache_flush();
    if (bad) { mprintf("=ERR %s at %08x", werr == -2 ? "refused" : "fault", badaddr); return -1; }
    if (crc != want) { mprintf("=ERR crc %08x != %08x (data was written)", crc, want); return -1; }
    mprintf("=OK %08x", crc);
    return 0;
}

static int c_unlock(int argc, char **argv)
{
    if (argv[0][0] == 'l') { mon_unlocked = 0; mprintf("locked"); return 0; }
    if (argc < 2 || !sec_token_ok(argv[1])) { mprintf("ERR wrong token (the core command `token` prints it)"); return -1; }
    mon_unlocked = 1;
    log_printf("mon: session unlocked for protected-range writes");
    mprintf("unlocked: protected peripheral/monitor ranges are writable (flash window stays refused)");
    return 0;
}

static int c_usb(int argc, char **argv)
{
    struct usb_stat s;
    (void)argc; (void)argv;
    usb0_stat(&s);
    mprintf("usb: up %u vbus %u pullup %u%s dvsq %u configured %u dtr %u speed %u", s.up, s.vbus, s.pullup, s.forced ? " (forced)" : "", s.addr_state, s.configured, s.dtr, s.speed);
    mprintf("usb: SYSCFG0 %04x INTSTS0 %04x DVSTCTR0 %04x resets %u setups %u stalls %u rx %u tx %u txdrop %u", s.syscfg, s.intsts0, s.dvstctr, s.n_reset, s.n_setup, s.n_stall, s.rx_bytes, s.tx_bytes, s.tx_drop);
    return 0;
}

static int c_ver(int argc, char **argv)
{
    (void)argc; (void)argv;
    mprintf("%s monitor (built %s %s); user RAM %08x-%08x, stack top %08x; panics %d; %s",
            BL_VERSION_STR, __DATE__, __TIME__, USER_BASE, USER_END, USER_STACK, mon_panics, mon_unlocked ? "unlocked" : "locked");
    /* full build id = SHA-256 over the sha256sum list of every image source (scripts/build.sh); the 12-digit id above is its prefix */
    mprintf("build id %s", BL_BUILD_FULL);
    return 0;
}

static int c_gdb(int argc, char **argv)
{
    (void)argc; (void)argv;
    mprintf("GDB remote mode (also entered automatically on '$'); Ctrl-D or `detach` returns to the console");
    gdb_enter();
    return 0;
}

static int c_brk(int argc, char **argv)
{
    if (argc > 1) mon_brk = streq(argv[1], "on");
    mprintf("break-in by host activity while code runs: %s", mon_brk ? "on (USB interrupt, id 73, only while the debuggee runs)" : "off (a runaway debuggee needs a power cycle)");
    return 0;
}

static int c_fault(int argc, char **argv)
{
    if (argc > 1 && streq(argv[1], "undef")) __asm__ volatile(".word 0xE7F000F0");
    else if (argc > 1 && streq(argv[1], "dabt")) REG32(0xFFFFFF00u) = 0;        /* unguarded on purpose */
    else mprintf("usage: fault dabt|undef  - crash the monitor itself on purpose (recovery test)");
    return 0;
}

static int c_help(int argc, char **argv);
static const struct { const char *name, *help; mon_cmd_fn fn; } builtin[] = {
    { "help",   "this list", c_help },
    { "?",      0, c_help },
    { "ver",    "monitor version, RAM layout, lock state", c_ver },
    { "usb",    "USB0 link status and counters", c_usb },
    { "md",     "md[.b|.w|.l] <addr> [count]             dump memory (guarded)", c_md },
    { "md.b", 0, c_md }, { "md.w", 0, c_md }, { "md.l", 0, c_md },
    { "mw",     "mw[.b|.w|.l] <addr> <value> [count]     write memory (policy + guard)", c_mw },
    { "mw.b", 0, c_mw }, { "mw.w", 0, c_mw }, { "mw.l", 0, c_mw },
    { "mf",     "mf[.b|.w|.l] <addr> <bytes> <value>     fill memory", c_mw },
    { "mf.b", 0, c_mw }, { "mf.w", 0, c_mw }, { "mf.l", 0, c_mw },
    { "regs",   "regs | regs <name> <value>              debuggee registers + last fault", c_regs },
    { "go",     "go <addr> [r0..r3]                      call code in RAM, returns to the monitor", c_go },
    { "cont",   "continue the stopped debuggee", c_cont },
    { "step",   "single-step the debuggee (temporary breakpoint)", c_cont },
    { "crc",    "crc <addr> <len>                        CRC-32 of memory", c_crc },
    { "rb",     "rb <addr> <len>                         binary read with CRC (tools/gdbtool)", c_rb },
    { "wb",     "wb <addr> <len> <crc32>                 binary write with CRC (tools/gdbtool)", c_wb },
    { "unlock", "unlock <token>                          allow writes to protected ranges", c_unlock },
    { "lock",   "re-lock protected ranges", c_unlock },
    { "gdb",    "switch to GDB remote protocol (auto on '$')", c_gdb },
    { "brk",    "brk [on|off]                            break-in (Ctrl-C / any key) while code runs", c_brk },
    { "fault",  "fault dabt|undef                        crash the monitor on purpose (recovery test)", c_fault },
};
#define NBUILTIN ((int)(sizeof builtin / sizeof builtin[0]))

static int c_help(int argc, char **argv)
{
    (void)argc; (void)argv;
    mprintf("-- monitor --");
    for (int i = 0; i < NBUILTIN; i++) if (builtin[i].help) mprintf("  %s  %s", builtin[i].name, builtin[i].help);
    mprintf("-- bootloader commands --");
    for (int i = 0; i < nreg; i++) { mputs("  "); mputs(reg[i].name); mputs("  "); mputs(reg[i].help); mputs("\r\n"); }
    return 0;
}

int mon_register(const char *name, const char *help, mon_cmd_fn fn)
{
    if (!name || !fn) return -1;
    for (int i = 0; i < nreg; i++) if (streq(reg[i].name, name)) { reg[i].help = help; reg[i].fn = fn; return 0; }
    if (nreg >= MAXCMD) return -1;
    reg[nreg].name = name; reg[nreg].help = help; reg[nreg].fn = fn; nreg++;
    return 0;
}

int mon_exec(char *l)
{
    char *argv[12];
    int argc = 0;
    while (*l && argc < 12) {
        while (*l == ' ' || *l == '\t') l++;
        if (!*l) break;
        argv[argc++] = l;
        while (*l && *l != ' ' && *l != '\t') l++;
        if (*l) *l++ = 0;
    }
    if (!argc) return 0;
    for (int i = 0; i < nreg; i++) if (streq(argv[0], reg[i].name)) return reg[i].fn(argc, argv);
    for (int i = 0; i < NBUILTIN; i++) if (streq(argv[0], builtin[i].name)) return builtin[i].fn(argc, argv);
    if (strlen(argv[0]) > 40) argv[0][40] = 0;
    mputs("ERR unknown command '"); mputs(argv[0]); mputs("' (help)\r\n");
    return -1;
}

/* ---------------- console input ---------------- */
static void mon_byte(uint8_t c)
{
    if (gdb_active) { gdb_rx(c); if (!gdb_active) { con_write("\r\n", 2); prompt(); } return; }
    if (llen == 0 && (c == '$' || c == '+' || c == 0x03)) {              /* gdb is talking */
        if (c == '$') { gdb_enter(); gdb_rx(c); }
        return;
    }
    if (c == '\r' || c == '\n') {
        if (c == '\n' && llen == 0) return;                               /* LF of CR LF / empty */
        con_write("\r\n", 2);
        line[llen] = 0; llen = 0;
        mon_exec(line);
        prompt();
        return;
    }
    if (c == 0x08 || c == 0x7F) { if (llen) { llen--; con_write("\b \b", 3); } return; }
    if (c == 0x15) { llen = 0; con_write("\r\n", 2); prompt(); return; }  /* Ctrl-U */
    if (c < 0x20 || c > 0x7E) return;
    if (llen < LINE - 1) { line[llen++] = (char)c; con_write(&c, 1); }
}

void mon_poll(void)
{
    uint8_t c;
    static uint8_t inited;
    if (!inited) { inited = 1; mon_dbg_reset(); }
    for (int i = 0; i < 512 && con_read(&c, 1) == 1; i++) mon_byte(c);
}
