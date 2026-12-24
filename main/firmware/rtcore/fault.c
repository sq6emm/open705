/* open705 product firmware - CPU faults. Every exception ends here (start.S exc_common -> fault_c): a record in the
 * no-init area (shown on the next start's home screen), safe_state(), then a watchdog reset into the bootloader.
 * Before confirm() that start counts as failed (3 in a row: bootloader menu); after it the radio simply restarts.
 * No resume, no skipping of steps (diag does that for its tests; the product must not run on in an unknown state). */
#include "rt.h"

struct regs exc_regs;
const char *volatile fw_step = "entry";
static const char *const names[] = { "?", "undefined instruction", "svc", "prefetch abort", "data abort", "reserved", "irq", "fiq", "main loop hang", "1 kHz interrupt stopped", "watchdog fed without the 1 kHz interrupt", "watchdog reset (no feed)" };
const char *exc_name(int kind) { return (kind >= 1 && kind <= 11) ? names[kind] : names[0]; }

int fault_dg_recover(struct regs *r, int kind);     /* M3: below */
int fault_rade_recover(struct regs *r, int kind);   /* 20261224: the RADE speed test, below */
int fault_fdv_recover(struct regs *r, int kind);    /* 20261218: FreeDV, below */
int mod_fault_recover(struct regs *r, int kind);    /* 20261219: rtcore/mod.c (a guarded call into a module) */
int mod_fault_note(uint32_t pc, uint32_t lr);
void fault_c(struct regs *r, int kind)
{
    if (mod_fault_recover(r, kind)) return;                         /* 20261219: a module's init / fini / test call faulted: the module only */
    mod_fault_note(r->pc, r->lr);                                   /* 20261219: inside a loaded module: it is dropped (no fini) at the next mod_poll */
    if (fault_dg_recover(r, kind)) return;                         /* M3: a fault of the decoders only (never returns when taken) */
    if (fault_rade_recover(r, kind)) return;                        /* 20261224: the RADE speed test only (never returns when taken) */
    if (fault_fdv_recover(r, kind)) return;                         /* 20261218: a fault of FreeDV only (never returns when taken) */
    volatile struct fw_crumb *c = FW_CRUMB;
    c->magic = FW_CRUMB_MAGIC; c->kind = (uint32_t)kind; c->pc = r->pc; c->lr = r->lr;
    c->addr = kind == EXC_DABT ? read_dfar() : kind == EXC_PABT ? read_ifar() : 0;
    c->step = (uint32_t)fw_step;
    safe_state();
    log_printf("FAULT %s pc=%08x lr=%08x addr=%08x in step %s: watchdog reset", exc_name(kind), r->pc, r->lr, c->addr, fw_step);
    plat_reset();
}

/* M3 (docs/M3_PLAN.md WP1, dg.h dg_in_poll): a CPU fault INSIDE the decoders (dg_poll running in SVC mode, the faulting mode SVC -
 * not the 1 kHz IRQ) is theirs alone: the library state is forgotten (dg_fault: re-initialised 0.5 s later) and the main loop goes on
 * from dg_poll's caller. Any other fault keeps the rule above (safe state, record, reset). Counted in dg_faults, logged. */
#include "dg.h"
int  svc_setjmp(uint32_t *jb);
void svc_longjmp(uint32_t *jb, int v);
static uint32_t dg_jb[12];
uint32_t dg_faults, dg_fault_pc;
void dg_poll_guarded(void)
{
    if (svc_setjmp(dg_jb)) { dg_in_poll = 0; return; }             /* (back from a decoder fault) */
    dg_poll();
}
int fault_dg_recover(struct regs *r, int kind)
{
    if (!dg_in_poll || (r->cpsr & 0x1Fu) != 0x13u || (kind != EXC_DABT && kind != EXC_PABT && kind != EXC_UNDEF)) return 0;
    dg_faults++; dg_fault_pc = r->pc;
    dg_in_poll = 0;
    log_printf("FAULT in the decoders (dg_poll): %s pc=%08x addr=%08x - decoder state dropped, main loop continues (%u)", exc_name(kind), r->pc,
               kind == EXC_DABT ? read_dfar() : kind == EXC_PABT ? read_ifar() : 0u, dg_faults);
    dg_fault();
    svc_longjmp(dg_jb, 1);
    return 1;                                                       /* (not reached) */
}

/* 20261218: the same for FreeDV (main/firmware/fdv, docs/FREEDV.md): a CPU fault or a failed codec2 assertion (fdv.c on_fail: a trap)
 * inside fdv_poll drops the FreeDV engine only (fdv_fault: re-opened 0.5 s later); the main loop goes on from fdv_poll_guarded's caller. */
#include "fdv.h"
static uint32_t fdv_jb[12];
uint32_t fdv_faults, fdv_fault_pc;
void fdv_poll_guarded(void)
{
    if (svc_setjmp(fdv_jb)) { fdv_in_poll = 0; return; }           /* (back from a FreeDV fault) */
    fdv_poll();
}
int fault_fdv_recover(struct regs *r, int kind)
{
    if (!fdv_in_poll || (r->cpsr & 0x1Fu) != 0x13u || (kind != EXC_DABT && kind != EXC_PABT && kind != EXC_UNDEF)) return 0;
    fdv_faults++; fdv_fault_pc = r->pc;
    fdv_in_poll = 0;
    log_printf("FAULT in FreeDV (fdv_poll): %s pc=%08x addr=%08x - the engine dropped, main loop continues (%u)", exc_name(kind), r->pc,
               kind == EXC_DABT ? read_dfar() : kind == EXC_PABT ? read_ifar() : 0u, fdv_faults);
    fdv_fault();
    svc_longjmp(fdv_jb, 1);
    return 1;                                                       /* (not reached) */
}

/* 20261224: the same for the RADE speed test (main/firmware/fdv/rade.c, docs/RADE.md): a fault inside it ends the test only */
#include "rade.h"
static uint32_t rade_jb[12];
void rade_poll_guarded(void)
{
    if (svc_setjmp(rade_jb)) { rade_in_poll = 0; return; }
    rade_poll();
}
int fault_rade_recover(struct regs *r, int kind)
{
    if (!rade_in_poll || (r->cpsr & 0x1Fu) != 0x13u || (kind != EXC_DABT && kind != EXC_PABT && kind != EXC_UNDEF)) return 0;
    rade_in_poll = 0;
    log_printf("FAULT in the RADE speed test: %s pc=%08x lr=%08x - the test ends, main loop continues", exc_name(kind), r->pc, r->lr);
    rade_fault();
    svc_longjmp(rade_jb, 1);
    return 1;                                                       /* (not reached) */
}
