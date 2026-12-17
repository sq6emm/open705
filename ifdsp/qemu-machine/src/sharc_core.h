/*
 * ADSP-2147x SHARC core (programmer's model) -- host-independent C interpreter.
 *
 * Used by the QEMU device sharc.c (IC-705 IF-DSP IC202, ADSP-21478) and by the
 * standalone test runner tools/sharc/sharc_run.c. No QEMU headers here.
 *
 * Instruction encodings: ADI "SHARC Processor Programming Reference" rev 2.4
 * (ADSP-2136x/2137x/214xx), chapters 9-12 and appendix A/B. Compute semantics
 * cross-checked against MAME's adsp2106x core (BSD-3-Clause, Ville Linde).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef SHARC_CORE_H
#define SHARC_CORE_H

#include <stdint.h>
#include <stdbool.h>

/* QEMU compiles with -fzero-call-used-regs=used-gpr (hardening): every function return clears the
 * call-clobbered registers it used. The SHARC model's functions (sharc_core.c, sharc_iop.c, the
 * translated blocks) opt out per function, as c55x_core.c does (C55_FAST): `#pragma GCC optimize`
 * cannot turn this option off. -DSH_FAST= keeps QEMU's setting. */
#ifndef SH_FAST
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 11
#define SH_FAST __attribute__((zero_call_used_regs("skip")))
#else
#define SH_FAST
#endif
#endif

/* ---- memory map (ADSP-2147x) ------------------------------------------ */
#define SHARC_NBLK          4
#define SHARC_BLK_SHORTS    0x40000u    /* 16-bit columns per block (512 KiB) */
#define SHARC_IOP_END       0x40000u    /* 0x00000..0x3FFFF IOP registers */
#define SHARC_LW_BASE       0x40000u    /* long word  0x40000 + n*0x10000 */
#define SHARC_NW_BASE       0x80000u    /* normal/48  0x80000 + n*0x20000 */
#define SHARC_SW_BASE       0x100000u   /* short word 0x100000 + n*0x40000 */
#define SHARC_EXT_BASE      0x200000u
#define SHARC_IVT_RAM       0x8C000u    /* 48-bit address of the RAM IVT (block 0) */

/* ---- MODE1 -------------------------------------------------------------- */
#define M1_BR8      (1u << 0)
#define M1_BR0      (1u << 1)
#define M1_SRCU     (1u << 2)
#define M1_SRD1H    (1u << 3)
#define M1_SRD1L    (1u << 4)
#define M1_SRD2H    (1u << 5)
#define M1_SRD2L    (1u << 6)
#define M1_SRRFH    (1u << 7)
#define M1_SRRFL    (1u << 10)
#define M1_NESTM    (1u << 11)
#define M1_IRPTEN   (1u << 12)
#define M1_ALUSAT   (1u << 13)
#define M1_SSE      (1u << 14)
#define M1_TRUNC    (1u << 15)
#define M1_RND32    (1u << 16)
#define M1_PEYEN    (1u << 21)
#define M1_BDCST9   (1u << 22)
#define M1_BDCST1   (1u << 23)
#define M1_CBUFEN   (1u << 24)

#define M2_IRQ0E    (1u << 0)
#define M2_IRQ1E    (1u << 1)
#define M2_IRQ2E    (1u << 2)
#define M2_TIMEN    (1u << 5)
#define M2_U64MAE   (1u << 21)

/* ---- ASTAT -------------------------------------------------------------- */
#define AS_AZ   (1u << 0)
#define AS_AV   (1u << 1)
#define AS_AN   (1u << 2)
#define AS_AC   (1u << 3)
#define AS_AS   (1u << 4)
#define AS_AI   (1u << 5)
#define AS_MN   (1u << 6)
#define AS_MV   (1u << 7)
#define AS_MU   (1u << 8)
#define AS_MI   (1u << 9)
#define AS_AF   (1u << 10)
#define AS_SV   (1u << 11)
#define AS_SZ   (1u << 12)
#define AS_SS   (1u << 13)
#define AS_SF   (1u << 14)
#define AS_BTF  (1u << 18)

/* ---- STKY --------------------------------------------------------------- */
#define ST_AUS  (1u << 0)
#define ST_AVS  (1u << 1)
#define ST_AOS  (1u << 2)
#define ST_AIS  (1u << 5)
#define ST_MOS  (1u << 6)
#define ST_MVS  (1u << 7)
#define ST_MUS  (1u << 8)
#define ST_MIS  (1u << 9)
#define ST_CB7S (1u << 17)
#define ST_CB15S (1u << 18)
#define ST_IIRA (1u << 19)
#define ST_U64MA (1u << 20)
#define ST_PCFL (1u << 21)
#define ST_PCEM (1u << 22)
#define ST_SSOV (1u << 23)
#define ST_SSEM (1u << 24)
#define ST_LSOV (1u << 25)
#define ST_LSEM (1u << 26)

/* ---- interrupt numbers = IVT slot = priority (0 highest) --------------- */
enum {
    SH_INT_EMUI = 0, SH_INT_RSTI, SH_INT_IICDI, SH_INT_SOVFI, SH_INT_TMZHI,
    SH_INT_SPERRI, SH_INT_BKPI, SH_INT_RES7, SH_INT_IRQ2, SH_INT_IRQ1,
    SH_INT_IRQ0, SH_INT_P0, SH_INT_P1, SH_INT_P2, SH_INT_P3, SH_INT_P4,
    SH_INT_P5, SH_INT_P6, SH_INT_P7, SH_INT_P8, SH_INT_P9, SH_INT_P10,
    SH_INT_P11, SH_INT_P12, SH_INT_P13, SH_INT_P14, SH_INT_P15, SH_INT_P16,
    SH_INT_P17, SH_INT_P18, SH_INT_CB7, SH_INT_CB15, SH_INT_TMZLI,
    SH_INT_FIXI, SH_INT_FLTOI, SH_INT_FLTUI, SH_INT_FLTII, SH_INT_EMULI,
    SH_INT_SFT0, SH_INT_SFT1, SH_INT_SFT2, SH_INT_SFT3,
    SH_NUM_INT
};

typedef struct SharcCore SharcCore;

/* IOP register access (addresses 0x00000..0x3FFFF). */
typedef uint32_t (*sharc_iop_rd_fn)(void *opaque, uint32_t addr);
typedef void (*sharc_iop_wr_fn)(void *opaque, uint32_t addr, uint32_t val);
/* trace hook for unknown/illegal things (fmt like printf) */
typedef void (*sharc_log_fn)(void *opaque, const char *msg);

struct SharcCore {
    /* register files: [0] = PEx (R), [1] = PEy (S); active and alternate sets */
    uint32_t r[2][16];
    uint32_t r_alt[2][16];
    /* multiplier result registers, 80 bit: lo 64 + hi 16 (MR2) */
    uint64_t mrf[2], mrb[2];
    uint16_t mrf2[2], mrb2[2];
    uint64_t px;            /* 48 bit */

    /* DAGs: index 0..7 DAG1, 8..15 DAG2 */
    uint32_t i[16], m[16], l[16], b[16];
    uint32_t i_alt[16], m_alt[16], l_alt[16], b_alt[16];

    uint32_t mode1, mode2, mmask, flags;
    /* FLAGS pin model (open705, 2026-12-08; see flags_write in sharc_core.c): flags_pins = 1 applies the silicon rules,
     * flags_ext = the level of every flag pin while the DSP does not drive it (board pulls; value-bit positions 2n) */
    uint32_t flags_ext;
    bool flags_pins;
    /* SYSCTL IIVT = 0 (set by the IOP): the vector table is in the internal ROM; the ROM's vectors are not modelled, an
     * interrupt taken then runs none of the program's code (counted in ivt_rom_ints; see the dispatch in sharc_core.c) */
    bool ivt_rom;
    uint64_t ivt_rom_ints;
    uint32_t astat[2], stky[2];
    uint32_t irptl, imask, imaskp, lirptl;
    uint32_t ustat[4];
    uint32_t tperiod, tcount;
    uint32_t faddr, daddr;

    /* sequencer */
    uint32_t pc;            /* address of the instruction being executed */
    uint32_t npc;           /* next sequential / branch address */
    uint32_t pcstk[30];
    int pcsp;               /* number of entries */
    uint32_t lstk_addr[6];  /* loop end address */
    uint8_t lstk_term[6];   /* termination code */
    uint32_t lstk_cnt[6];   /* saved CURLCNTR of outer loops */
    int lsp;
    uint32_t lend;          /* lstk_addr of the top loop, 0xFFFFFFFF with an empty loop stack */
    uint32_t curlcntr, lcntr;
    uint32_t sstk[15][3];   /* ASTATx, ASTATy, MODE1 */
    int ssp;
    uint8_t int_pushed_sts[SH_NUM_INT];
    /* delayed branch */
    int db_slots;           /* instructions left before the branch is taken */
    uint32_t db_target;
    bool db_rti;            /* pending delayed RTI bookkeeping */
    bool idle;
    /* IDLE in the first delay slot of a branch: the second slot was already fetched (pipeline);
     * it runs as it was then, even if memory changed while idle (ADI's boot kernel overwrites its
     * own last routine with the application's IVT this way) */
    uint8_t imdw;           /* SYSCTL.IMDW0..3 (bits 9..12): blocks with 40-bit normal-word data */
    /* arithmetic (non-LCE) DO loops on the loop stack: the core single-steps and keeps the last
     * four ASTATx/y values, the termination test uses the flags after the instruction three
     * before the loop's last one (pipeline, PGR "Arithmetic Loops", "Short Arithmetic Based Loops") */
    int arith_loops;
    unsigned ast_hp;
    uint32_t ast_hist[2][4];
    /* a SYSCTL write takes effect after the instruction (effect latency: the boot kernel's RSTI
     * patch restores SYSCTL and does a 40-bit store in the same instruction) */
    bool imdw_pend;
    uint8_t imdw_next;
    bool idle_slot_ok;
    uint32_t idle_slot_pc;
    uint64_t idle_slot_op;
    int idle_slot_len;
    bool halted;            /* fatal decode error: stop */
    bool irq_dirty;         /* IRPTL/IMASK/IMASKP/LIRPTL/MODE1/MODE2 changed: re-test interrupts */
    bool aot_killed;        /* a translated block was disabled by a write since its entry */
    uint32_t bitfifo, bitfifo_hi; /* 64-bit bit FIFO (BFFWRP etc) */
    int bff_wp;

    /* latched external interrupt lines (IRQ0-2 level) */
    uint64_t int_pending_ext;

    /* memory */
    uint16_t *blk[SHARC_NBLK];
    uint32_t sysctl;

    /* host hooks */
    void *opaque;
    sharc_iop_rd_fn iop_read;
    sharc_iop_wr_fn iop_write;
    sharc_log_fn log;
    void (*flags_wr)(void *opaque, uint32_t flags);

    /* statistics */
    uint64_t cycles;
    uint64_t insns;
#define SHARC_HAS_AOT_STATS 1
    uint64_t aot_entries, aot_insns, aot_short;   /* translated blocks: entries, instructions, budget refusals */
    uint32_t last_bad_pc;
    unsigned unimpl_count;
    /* predecoded instructions (sharc_core.c), one per PC in 0x80000..0x1FFFFF; an entry is
     * valid while its gen == dec_gen; memory writes invalidate the entries that read the
     * written parcels (codemap: per 64 shorts, "some entry read these") */
    struct SharcDec *dec;
    uint32_t dec_gen;
    uint8_t *codemap;
    uint32_t *dec_list;     /* indices of the entries decoded since the last flush */
    uint32_t dec_nlist, dec_caplist;
    uint32_t *prof;         /* optional per-PC execution counts (index = PC < 0x200000) */
#define SHARC_HAS_PROF_SIMD 1
    uint32_t *prof_simd;    /* optional: the same, only the executions with MODE1.PEYEN set */
#define SHARC_HAS_IOP_HOOKS 1
    void (*tmr_expired)(void *opaque);  /* optional: the core timer reached zero (TMREXP pin) */
    bool stop_req;          /* end the current sharc_core_run slice early (set with irq_dirty): a
                             * peripheral event inside the slice, or (thread mode) a waiting CPU
                             * from another thread (sharc.c sh_kick); only cuts the run */
    /* fields added after the translated blocks were generated go here: sharc_aot.inc holds byte
     * offsets of the register files (SharcDec.roff) */
    bool fpi_noaot;         /* IMASK enables FIXI / FLTOI / FLTUI / FLTII: no translated blocks */
    bool lat_pend;          /* anomaly 15000010: an enhanced MODIFY / BITREV result waits one instruction */
    uint8_t lat_reg;
    uint32_t lat_val, lat_old;
    bool lat_data;          /* stepping that next instruction: ureg reads of I[lat_reg] see lat_old */
#define SHARC_HAS_ANOM 1
    /* anomaly 15000005: core cycle of the last DMA access to each block / to any address */
    uint64_t dma_cyc[SHARC_NBLK];
    uint64_t dma_cyc_any;
    /* anomaly 15000023: the instruction after a VISA indirect DAG2 delayed branch is stepped
     * with its three-column DM accesses suppressed (a23_dm while it runs) */
    bool a23_pend, a23_dm;
    int a23_n;
    uint32_t a23_addr[6];   /* the slot's failing DM-bus accesses (core addresses) */
    /* anomaly 15000024 (sharc_core.c "VISA fetch write FIFO") */
    struct SharcA24 *a24;   /* NULL until the first write into decoded VISA code */
    uint8_t *codemap_real;  /* the decode map; c->codemap points to it, or to an all-ones map
                             * while the write FIFO is tracked (every write leaves its fast path) */
    bool a24_on;            /* full tracking: the core steps (a pending write a VISA fetch can see) */
    bool a24_lazy;          /* lazy tracking of block a24_lb (the core executes there) */
    uint8_t a24_lb;
    bool ext_write;         /* debugger / loader write in progress: not a core or DMA write */
    bool aot_run;           /* a translated block is running (its c->cycles may lag) */
    /* how often each modelled anomaly acted: 0 = 15000005, 1 = 15000023, 2 = 15000024 stale
     * fetches, 3 = 15000024 FIFO arms */
    uint64_t anom_cnt[4];
};

void sharc_core_init(SharcCore *c);
void sharc_core_free(SharcCore *c);
void sharc_core_reset(SharcCore *c, uint32_t start_pc);
/* Run up to n instructions (cycles). Returns cycles consumed. Stops early on IDLE. */
uint64_t sharc_core_run(SharcCore *c, uint64_t n);
/* single instruction */
void sharc_core_step(SharcCore *c);
/* raise a latched interrupt (IRPTL/LIRPTL bit for interrupt number n) */
void sharc_core_raise(SharcCore *c, int n);
bool sharc_core_irq_pending(SharcCore *c);

/* memory access as the core sees it (word address, data width from map) */
uint32_t sharc_mem_read32(SharcCore *c, uint32_t addr);
void sharc_mem_write32(SharcCore *c, uint32_t addr, uint32_t v);
uint64_t sharc_mem_read48(SharcCore *c, uint32_t addr);
void sharc_mem_write48(SharcCore *c, uint32_t addr, uint64_t v);
uint16_t sharc_mem_read16(SharcCore *c, uint32_t saddr);
void sharc_mem_write16(SharcCore *c, uint32_t saddr, uint16_t v);
/* the same for the IOP's DMA (sharc_iop.c): marks the block as accessed by DMA in this core
 * cycle (anomalies 15000005, 15000024) */
uint32_t sharc_dma_read32(SharcCore *c, uint32_t addr);
void sharc_dma_write32(SharcCore *c, uint32_t addr, uint32_t v);
/* the mark alone (an accelerator moving a whole buffer in one cycle marks its ends once) */
void sharc_dma_mark(SharcCore *c, uint32_t addr);
/* invalidate decode cache (after DMA / loader writes into code) */
void sharc_core_flush_dcache(SharcCore *c);

/* instruction fetch: returns MSB-aligned 48-bit opcode and length (PC units) */
uint64_t sharc_fetch(SharcCore *c, uint32_t pc, int *len);

/* ureg access, for debuggers/tests (7-bit code) */
uint32_t sharc_get_ureg(SharcCore *c, int code);
void sharc_set_ureg(SharcCore *c, int code, uint32_t v);

/* offline tool: write translated hot blocks (sharc_aot.inc) from per-PC counts (c->prof) */
#include <stdio.h>
int sharc_core_aot_gen(SharcCore *c, const uint32_t *prof, double cover, int maxlen, FILE *f);
/* dev report: the profile outside the translated blocks, by handler / compute function */
void sharc_core_tail_mix(SharcCore *c, const uint32_t *prof, FILE *f);

/* boot helper: parse an ADI LDR-like block stream (IC-705 region 1 format) */
int sharc_boot_blocks(SharcCore *c, const uint32_t *w, unsigned nwords, uint32_t *entry);

/* ---- debugger (sharc.c QOM /machine/dspdbg, sharc_run) -----------------------------------
 * sharc_core_run_dbg() is a second run loop, used only while a debugger is attached (halted,
 * breakpoints, watchpoints or a step pending): one instruction at a time through
 * sharc_core_step(), with the PC breakpoints tested before an instruction executes and the
 * data accesses of the instruction (its effective addresses, computed from the registers as
 * exec() would) tested against the watchpoints. Results are those of sharc_core_run (the step
 * is the reference the fast path follows); only the speed differs. sharc_core_run itself has
 * no debugger test. Watchpoints cover core accesses (DMA is not seen). */
#define SHARC_DBG_NBP 16
#define SHARC_DBG_NWP 8
enum { SHARC_DBG_NONE, SHARC_DBG_BP, SHARC_DBG_WATCH, SHARC_DBG_STEP };
#define SHARC_WP_R 1
#define SHARC_WP_W 2
typedef struct {
    uint32_t addr, len;     /* as given: any core address (IOP, LW, NW, SW), len in its units */
    uint32_t lo, hi;        /* normalised: global short range [lo, hi) or IOP [lo, hi) | 1<<31 */
    int rw;                 /* SHARC_WP_R | SHARC_WP_W */
} SharcWatch;
typedef struct {
    const uint32_t *bp;
    int nbp;
    const SharcWatch *wp;
    int nwp;
    uint64_t step;          /* > 0: stop once this many instructions have executed */
    bool skip;              /* resume: the breakpoint at skip_pc does not hit before an insn ran */
    uint32_t skip_pc;
    /* result */
    int reason;             /* SHARC_DBG_* */
    uint32_t hit_pc, hit_addr;
    int hit_rw, hit_wp;
} SharcDbg;
uint64_t sharc_core_run_dbg(SharcCore *c, uint64_t n, SharcDbg *g);
/* a watchpoint's normalised range (fills lo / hi from addr / len) */
void sharc_watch_norm(SharcWatch *w);
/* the data accesses the instruction at c->pc would make now: up to max entries of
 * (address as the instruction forms it, normalised lo/hi, SHARC_WP_R / _W) */
typedef struct {
    uint32_t addr, lo, hi;
    int rw;
} SharcAccess;
int sharc_core_accesses(SharcCore *c, SharcAccess *a, int max);

#endif
