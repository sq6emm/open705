/* open705 diagnostic firmware - test runner: time bound, fault capture (main/bootloader/core/fault mechanism),
 * rail hold, breadcrumb of the running test, result table and report. */
#include "diag.h"
#include "rails.h"

struct regs exc_regs, panic_regs;
int panic_kind;
volatile int panic_count, test_jb_armed, main_jb_armed;
uint32_t test_jb[12], main_jb[12];
int tx_armed, run_counter, pwrs_refs;
static uint32_t t_deadline;
static int t_running = -1;
void con_fault_reset(void);
void out_fault_reset(void);
void diag_poll_unlock(void);
extern int key_ev_short, key_ev_long, diag_led_mode;

const char *exc_name(int k)
{
    static const char *n[] = {"?", "undef", "svc", "pabt", "dabt", "rsvd", "irq", "fiq"};
    return n[k >= 1 && k <= 7 ? k : 0];
}
const char *st_name(int st)
{
    static const char *n[] = {"-", "PASS", "FAIL", "SKIP", "UNKNOWN", "WARN"};
    return n[st >= 0 && st <= 5 ? st : 0];
}

/* ---- breadcrumb: survives a watchdog reset (on-chip RAM keeps its content); read at start ---- */
#define CRUMB ((volatile uint32_t *)0x209EFFE0u)
#define CRUMB_MAGIC 0x0D1A6C0Bu
static void crumb_set(int idx) { CRUMB[1] = (uint32_t)idx; CRUMB[2] = ~(uint32_t)idx; CRUMB[0] = CRUMB_MAGIC; }
static void crumb_clear(void) { CRUMB[0] = 0; }
int crumb_read(void)                         /* -1 = none, else the test index that never came back */
{
    int idx = -1;
    if (CRUMB[0] == CRUMB_MAGIC && CRUMB[1] == ~CRUMB[2] && CRUMB[1] < (uint32_t)n_tests) idx = (int)CRUMB[1];
    crumb_clear();
    return idx;
}

/* ---- rails ---- */
void tx_all_off(void);
void m_tx_abort(void);
void safe_state(void)
{
    tx_all_off();                            /* transmitter off first (t_tx.c; safe at any time) */
    rfp_fault_reset();                       /* receive path (rf_path.c): RESL low, selects released, RXS low; state = idle */
    m_tx_abort();                            /* transmit module (m_tx.c): pins low, its state = off */
    if (rails_pwrs_is_on() || pwrs_refs) { rails_pwrs_off(); }
    pwrs_refs = 0;
    wdt_guard(0);
    qspi_force_xip();
    periph_all_off();                        /* modules a test may have left powered: GPS, WLAN, Bluetooth */
    ui_hold = 0;
}
int rails_get(void)
{
    if (pwrs_refs == 0) {
        if (!rails_pwrs_on()) { wdt_guard(0); return 0; }
        pwrs_refs = 1;
        log_printf("rails: PWRS on (stock idle pin set, watchdog guard running)");
        wait_ms(60);                         /* regulators settle; nothing documented asks for more */
        { void diag_ref_rails_on(void); diag_ref_rails_on(); }   /* 20261220v77: REFV trim as stock (m_ref.c; released by rails_pwrs_off) */
        return 1;
    }
    pwrs_refs++;
    return 1;
}
void rails_put(void)
{
    if (pwrs_refs <= 0) return;
    if (--pwrs_refs == 0) {
        rails_pwrs_off();
        wdt_guard(0);
        log_printf("rails: PWRS off, pins released");
    }
}

/* ---- exceptions ---- */
void fault_c(struct regs *r, int kind)
{
    panic_regs = *r; panic_kind = kind; panic_count++;
    safe_state();                            /* rails off first, whatever was running */
    con_fault_reset(); out_fault_reset(); diag_poll_unlock();
    in_disk_io = 0;
    if (test_jb_armed) { test_jb_armed = 0; svc_longjmp(test_jb, kind); }
    if (main_jb_armed) svc_longjmp(main_jb, kind);
    for (;;) led_set(1);                     /* fault before any recovery point: solid LED */
}

/* ---- results ---- */
static int vres(struct tctx *c, int st, const char *fmt, va_list ap) { vsnprintf_(c->msg, sizeof c->msg, fmt, ap); return st; }
int t_pass(struct tctx *c, const char *fmt, ...) { va_list ap; va_start(ap, fmt); vres(c, T_PASS, fmt, ap); va_end(ap); return T_PASS; }
int t_fail(struct tctx *c, const char *fmt, ...) { va_list ap; va_start(ap, fmt); vres(c, T_FAIL, fmt, ap); va_end(ap); return T_FAIL; }
int t_warn(struct tctx *c, const char *fmt, ...) { va_list ap; va_start(ap, fmt); vres(c, T_WARN, fmt, ap); va_end(ap); return T_WARN; }
int t_skip(struct tctx *c, const char *fmt, ...) { va_list ap; va_start(ap, fmt); vres(c, T_SKIP, fmt, ap); va_end(ap); return T_SKIP; }

int test_expired(void)
{
    if (t_running < 0) return abort_req();
    return abort_req() || (int32_t)(ms_now() - t_deadline) >= 0;
}

int test_find(const char *name)
{
    for (int i = 0; i < n_tests; i++) if (streq(tests[i].name, name)) return i;
    return -1;
}

static void result_line(int idx)
{
    const struct test *t = &tests[idx]; const struct result *r = &results[idx];
    rprintf("[%02d] %-10s %-4s %s (%u ms)", idx + 1, t->name, st_name(r->st), r->msg, r->ms);
}

int run_one(int idx)
{
    const struct test *t = &tests[idx];
    struct result *r = &results[idx];
    static struct tctx c;                    /* static: must survive the longjmp */
    volatile int st = T_FAIL;
    volatile int held = 0;
    uint32_t t0 = ms_now();
    int k;
    c.msg[0] = 0;
    rfp_off();                               /* a `band` selection ends before any test: every test starts from the idle state */
    if ((t->flags & TF_TX) && !tx_armed) {
        st = T_SKIP; snprintf_(c.msg, sizeof c.msg, "transmit tests are not armed (tx-arm ...)");
        goto done;
    }
    ui_status("running %s ...", t->name);
    diag_led_mode = 1;
    abort_clear();
    t_deadline = ms_now() + (uint32_t)t->limit_s * 1000u;
    t_running = idx;
    crumb_set(idx);
    if (t->flags & TF_PWRS) {
        if (!rails_get()) { st = T_FAIL; snprintf_(c.msg, sizeof c.msg, "PWRS refused by the rail interlock (SCTXS not low?)"); goto end; }
        held = 1;
    }
    test_jb_armed = 1;
    k = svc_setjmp(test_jb);
    if (k == 0) {
        st = t->fn(&c);
        if (st == T_PASS && abort_req()) { st = T_FAIL; snprintf_(c.msg, sizeof c.msg, "aborted from the console"); }
    } else {
        st = T_FAIL; held = 0;               /* safe_state() already dropped the rails */
        { void audio_fault_reset(void); audio_fault_reset(); }      /* module AUDIO: a session the test had open is gone (no-op without one) */
        snprintf_(c.msg, sizeof c.msg, "fault: %s pc=%08x lr=%08x addr=%08x", exc_name(panic_kind), panic_regs.pc, panic_regs.lr,
                  panic_kind == EXC_DABT ? read_dfar() : panic_kind == EXC_PABT ? read_ifar() : 0);
    }
    test_jb_armed = 0;
    if (held) rails_put();
end:
    crumb_clear();
    t_running = -1;
    diag_led_mode = 0;
done:
    r->st = (uint8_t)st; r->ran = 1; r->ms = ms_now() - t0;
    memcpy(r->msg, c.msg, sizeof r->msg); r->msg[sizeof r->msg - 1] = 0;
    result_line(idx);
    if (t->flags & TF_LCD) ui_redraw(); else ui_redraw();
    ui_status("%s: %s", t->name, st_name(st));
    diag_poll();
    return st;
}

static void run_set(const char *group, int all)
{
    int np = 0, nf = 0, ns = 0, nw = 0, hold = 0;
    uint32_t t0 = ms_now();
    run_counter++;
    rfp_off();
    rprintf("==== open705 diagnostics %s: run %d (%s) ====", DIAG_VERSION, run_counter, all ? "all" : group);
    for (int i = 0; i < n_tests; i++) {
        const struct test *t = &tests[i];
        int st, nxt;
        if (all ? (t->flags & (TF_TX | TF_NOAUTO)) != 0 : !streq(t->group, group)) continue;
        if ((t->flags & TF_PWRS) && !hold && rails_get()) hold = 1;     /* one rail cycle for a run of PWRS tests */
        st = run_one(i);
        if (st == T_PASS) np++; else if (st == T_FAIL) nf++; else if (st == T_WARN) nw++; else ns++;
        for (nxt = i + 1; nxt < n_tests; nxt++)
            if (all ? !(tests[nxt].flags & (TF_TX | TF_NOAUTO)) : streq(tests[nxt].group, group)) break;
        if (hold && pwrs_refs == 0) hold = 0;                           /* a fault dropped the rails */
        if (hold && (nxt >= n_tests || !(tests[nxt].flags & TF_PWRS))) { rails_put(); hold = 0; }
        if (abort_req()) { rprintf("run aborted from the console"); break; }
    }
    if (hold) rails_put();
    abort_clear();
    rprintf("==== run %d done: %d PASS, %d FAIL, %d SKIP, %d WARN, %u ms ====", run_counter, np, nf, ns, nw, ms_now() - t0);
    if (all) for (int i = 0; i < n_unknown; i++) rprintf("[--] %s: UNKNOWN - not tested", unknown_list[i]);
    ui_status("run %d: %d PASS %d FAIL %d SKIP %d WARN", run_counter, np, nf, ns, nw);
}
void run_all(void) { run_set("", 1); }
void run_group(const char *group) { run_set(group, 0); }

void report_print(void)
{
    int np = 0, nf = 0, ns = 0, nn = 0, nw = 0;
    rprintf("==== open705 diagnostics %s: report ====", DIAG_VERSION);
    for (int i = 0; i < n_tests; i++) {
        const struct result *r = &results[i];
        if (!r->ran) { rprintf("[%02d] %-10s -    not run%s", i + 1, tests[i].name, (tests[i].flags & TF_TX) ? " (group tx)" : ""); nn++; continue; }
        result_line(i);
        if (r->st == T_PASS) np++; else if (r->st == T_FAIL) nf++; else if (r->st == T_WARN) nw++; else ns++;
    }
    for (int i = 0; i < n_unknown; i++) rprintf("[--] %s: UNKNOWN - not tested", unknown_list[i]);
    if (bl_text[0]) rprintf("bootloader: %s, boot confirm result %d", bl_text, bl_confirm_result);
    rprintf("==== %d PASS, %d FAIL, %d SKIP, %d WARN, %d not run, %d UNKNOWN ====", np, nf, ns, nw, nn, n_unknown);
}
