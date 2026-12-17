/*
 * ADSP-2147x SHARC core interpreter (see sharc_core.h).
 *
 * Encodings: ADI SHARC Processor Programming Reference rev 2.4 (82-000500-01), ch. 10 (opcodes,
 * ISA 48-bit and VISA 16/32-bit forms), ch. 12 (compute fields), app. A/B (registers, IVT).
 * Compute semantics follow the PGR chapter 11; several corner cases (CACC, AC on subtract,
 * LT/LE with ALUSAT) were cross-checked against MAME's adsp2106x core
 * (src/devices/cpu/sharc, BSD-3-Clause, copyright-holders: Ville Linde). No MAME code is copied
 * verbatim; the structure of a few helpers follows it.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "sharc_core.h"
#include "sharc_seeds.h"
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <stdio.h>
#include <math.h>
#include <stddef.h>

/* GCC's cross-jumping merged the ~30 copies of the run loop's dispatch (threaded code) into 7
 * shared indirect jumps, so the next handler was predicted from far fewer sites; off for this
 * file (3-4 % less CPU time, standalone replay). SHARC_CROSSJUMP=1 keeps the compiler default. */
#if defined(__GNUC__) && !defined(__clang__) && !defined(SHARC_CROSSJUMP)
#pragma GCC optimize("no-crossjumping")
#endif
/* inlining of the small helpers the handlers and the blocks call (SH_AI_*, measured with
 * tools/sharc/sa_bench.sh): the normal-word memory paths and the move helpers inlined everywhere
 * gave -3.5 % CPU time on the replay (GCC had kept them as calls, with the register spills
 * around them); SH_AI_*= (empty) restores the compiler's choice */
#ifndef SH_AI_NW
#define SH_AI_NW __attribute__((always_inline))
#endif
#ifndef SH_AI_MV
#define SH_AI_MV __attribute__((always_inline))
#endif
#ifndef SH_AI_CC
#define SH_AI_CC
#endif
#ifndef SH_AI_BR
#define SH_AI_BR
#endif
/* SH_FAST (sharc_core.h): every function here, and the translated blocks of sharc_aot.inc (the
 * generator emits it), skip QEMU's -fzero-call-used-regs */

#define BIT(x, n)       (((x) >> (n)) & 1u)
#define BITS(x, hi, lo) ((uint32_t)(((x) >> (lo)) & ((1ull << ((hi) - (lo) + 1)) - 1)))

SH_FAST static inline int32_t sext(uint32_t v, int bits)
{
    return (int32_t)(v << (32 - bits)) >> (32 - bits);
}

static void slog(SharcCore *c, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
#include <stdarg.h>
SH_FAST static void slog(SharcCore *c, const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (c->log) {
        c->log(c->opaque, buf);
    } else {
        fprintf(stderr, "sharc: %s\n", buf);
    }
}

SH_FAST static void unimpl(SharcCore *c, uint64_t op, const char *what)
{
    c->unimpl_count++;
    if (c->unimpl_count < 200) {
        slog(c, "unimplemented %s op=%012llx pc=%06x", what, (unsigned long long)op, c->pc);
    }
}

/* ======================================================================= */
/* predecoded instructions                                                  */
/* ======================================================================= */

typedef struct SharcDec SharcDec;
typedef uint32_t (*SharcXfn)(SharcCore *c, const SharcDec *d);   /* returns the next PC */
struct SharcDec {
    SharcXfn fn;            /* handler */
    uint64_t op;            /* MSB-aligned 48-bit opcode */
    uint32_t gen;           /* valid when == c->dec_gen */
    uint32_t next;          /* pc + len */
    uint32_t cf;            /* compute field (0 = none) */
    int32_t imm;
    void *cfn;              /* predecoded compute (SharcCfn), NULL = none */
    uint8_t len, visa;
    uint8_t cop, crn, crx, cry;   /* compute op and registers */
    uint8_t f[8];           /* handler-specific fields */
    uint16_t roff, roff2;   /* byte offsets in SharcCore of plain registers (0 = not plain) */
    uint8_t hid;            /* handler number (threaded dispatch in sharc_core_run) */
    uint16_t aot;           /* 1 + index of a translated block starting here (sharc_aot.inc) */
    uint8_t pxm;            /* a form that can move PX to memory (anomaly 15000023 filter) */
};

static void aot_kill(SharcCore *c, uint32_t pc);
static uint16_t aot_lookup_verify(SharcCore *c, uint32_t pc);

#define DEC_BASE    0x80000u                /* ISA (normal word) PCs, then VISA (short) PCs */
#define DEC_N       (0x200000u - DEC_BASE)
#define CODEMAP_N   ((SHARC_NBLK * SHARC_BLK_SHORTS) >> 6)
/* codemap bits per 64 shorts: CM_CODE = a decoded entry read some of them; CM_NORAM = no SRAM
 * there (ROM / reserved). Every write path ends in code_written() / nw_write()'s codemap test,
 * so a write there leaves its fast path at the test it already has. */
#define CM_CODE     1u
#define CM_NORAM    2u
#define CM_VISA     4u      /* a VISA entry was decoded from some of them (anomaly 15000024) */
/* IMASK bits 23-26: FIXI, FLTOI, FLTUI, FLTII (PGR table A-12, int_loc 33..36) */
#define IMASK_FPI   (0xFu << 23)

/* ADSP-21478 internal memory, data sheet rev E table 4 (p.7), in 16-bit columns of a block
 * (global short offset o = block * 0x40000 + short): blocks 0 and 1 have SRAM at shorts
 * 0x24000-0x33FFF (normal words 0x92000-0x99FFF / 0xB2000-0xB9FFF), ROM (reserved on the
 * 21478, table 4 note 1) at 0x00000-0x1FFFF and reserved space around; blocks 2 and 3 have SRAM
 * at shorts 0x0000-0x7FFF (normal words 0xC0000-0xC3FFF / 0xE0000-0xE3FFF), the rest reserved.
 * The HWR / PGR define no response to a reserved or ROM access (PGR 7-3 / 7-10: the internal
 * space holds RAM, ROM and reserved space; the only illegal-access detection is IIRA for IOP
 * registers and U64MA, PGR 7-25), so the model raises nothing: writes have no effect and reads
 * return 0 (no ROM image; boot mode 011 is not modelled). The backing store of these columns is
 * kept zero: the fast read paths need no test. */
SH_FAST static inline bool sh_ram_short(uint32_t o)
{
    uint32_t s = o & 0x3FFFF;
    return (o >> 18) < 2 ? s - 0x24000u < 0x10000u : s < 0x8000u;
}

/* a write touched shorts [o, o + n) of a chunk without SRAM: undo it there */
SH_FAST static __attribute__((noinline, cold)) void noram_fix(SharcCore *c, uint32_t o, unsigned n)
{
    for (uint32_t q = o; q < o + n && q < SHARC_NBLK * SHARC_BLK_SHORTS; q++) {
        if (!sh_ram_short(q)) c->blk[0][q] = 0;
    }
}

/* ---- anomaly 15000024: writes to internal VISA code space (NR004019I rev I, p.14) ------------
 * "If the write was one of the two most recent writes to that block of internal memory, the
 * sequencer's VISA instruction fetch mechanism erroneously does not check the internal write FIFO
 * for uncompleted writes and will fetch the not updated data from the source memory." The write
 * leaves the FIFO after "at least 2 writes to a location in the same memory block" or "at least 2
 * cycles with no core, DMA, nor program sequencer accesses to that memory block".
 * Model: per block a FIFO of the two most recent core / DMA writes (A24W, the values written); a
 * VISA fetch (sharc_fetch: decode, block verification, accesses) of a parcel that a pending write
 * covers reads the committed value (shadow: the fetcher's view of every chunk a VISA entry was
 * decoded from, CM_VISA). A pending write commits when two newer writes to its block push it out
 * or when the block had two cycles without an access (last_acc: the core cycle of its last fetch,
 * data or DMA access; an instruction accesses its fetch block in all its cycles, branch stalls
 * included [G], and its data blocks in its first); the commit invalidates the decodes that read
 * its parcels, so the next fetch sees the new words. ISA (48-bit) fetches check the FIFO.
 * Tracking starts when a write lands in a 64-parcel chunk holding decoded VISA code (the
 * code-write slow path that every such write takes already) and ends when no pending write touches
 * such a chunk. Two ways to track:
 * - lazy (a24_lazy, block a24_lb): all pending code writes are in the block the core executes
 *   from, so that block is accessed in every cycle and cannot drain; only its writes count. They
 *   reach code_written_slow through a codemap with the block's chunks set (lazy map); the decodes
 *   of every other block are invalidated, so leaving the block (a decode there, dec_fill) or IDLE
 *   switches to full tracking. Translated blocks keep running (they are verified against the
 *   fetcher's view).
 * - full (a24_on): c->codemap is an all-ones map (every write of every path is pushed),
 *   sharc_core_run steps the core (a24_drain / a24_pre / a24_post: idle drains, the fetch block
 *   and the data accesses of each instruction, from the access decoder) and the decodes refuse
 *   translated blocks; back to lazy when the pending code writes are all in the block of the next
 *   instruction.
 * Not modelled: a write into memory from which no VISA instruction was decoded yet, fetched for
 * the first time while still pending (its old words are gone by the time the write path sees it;
 * the fast write paths would have to save them for every data write). A forced 64-bit write is one
 * write. */
typedef struct {
    uint32_t o;             /* first parcel (global short offset) */
    uint8_t n;              /* parcels written, 1..4 */
    bool code;              /* touches a CM_VISA chunk */
    uint16_t v[4];          /* the values written */
} A24W;

struct SharcA24 {
    A24W w[SHARC_NBLK][2];          /* pending writes per block, oldest first */
    uint8_t nw[SHARC_NBLK];
    uint64_t last_acc[SHARC_NBLK];  /* last core cycle with an access to the block */
    bool fix[SHARC_NBLK];           /* last_acc set inside a translated region: fixed at the next step */
    bool refused;                   /* a decode refused its translated block while tracking fully */
    uint16_t *shadow;               /* committed content of the CM_VISA chunks */
    uint8_t ones[CODEMAP_N];        /* full tracking: every write is slow */
    uint8_t lazy[CODEMAP_N];        /* lazy tracking: the real map, the lazy block's chunks set */
};

static void a24_inval(SharcCore *c, uint32_t o, unsigned n);

SH_FAST static struct SharcA24 *a24_get(SharcCore *c)
{
    if (!c->a24) {
        c->a24 = calloc(1, sizeof(struct SharcA24));
        c->a24->shadow = calloc((size_t)SHARC_NBLK * SHARC_BLK_SHORTS, sizeof(uint16_t));
        memset(c->a24->ones, CM_CODE, sizeof(c->a24->ones));
    }
    return c->a24;
}

/* commit the oldest pending write of block b to the fetcher's view */
SH_FAST static void a24_commit1(SharcCore *c, int b)
{
    struct SharcA24 *A = c->a24;
    A24W *e = &A->w[b][0];
    if (e->code) {
        for (unsigned q = 0; q < e->n; q++) {
            uint32_t p = e->o + q;
            if (c->codemap_real[p >> 6] & CM_VISA) A->shadow[p] = e->v[q];
        }
        a24_inval(c, e->o, e->n);
    }
    A->w[b][0] = A->w[b][1];
    A->nw[b]--;
}

/* full tracking: the block has had two cycles without any access before `now`: its FIFO drains */
SH_FAST static inline void a24_idle(SharcCore *c, int b, uint64_t now)
{
    struct SharcA24 *A = c->a24;
    if (A->nw[b] && !A->fix[b] && now > A->last_acc[b] + 2) {
        while (A->nw[b]) a24_commit1(c, b);
    }
}

/* the blocks with a pending write into a CM_VISA chunk (bit per block) */
SH_FAST static unsigned a24_code_blocks(struct SharcA24 *A)
{
    unsigned m = 0;
    for (int b = 0; b < SHARC_NBLK; b++) {
        for (int k = 0; k < A->nw[b]; k++) {
            if (A->w[b][k].code) m |= 1u << b;
        }
    }
    return m;
}

static inline int mem_block(uint32_t a);

/* SHARC_A24_LOG=1: the tracking transitions (development) */
static int a24_logn = -1;
#define A24_LOG(c, what) do { \
        if (a24_logn < 0) a24_logn = getenv("SHARC_A24_LOG") ? 0 : 1000000; \
        if (a24_logn < 200) { a24_logn++; slog((c), "a24: %s at pc %06x cycle %llu", (what), (c)->pc, \
                                               (unsigned long long)(c)->cycles); } \
    } while (0)

SH_FAST static void a24_stop(SharcCore *c)
{
    A24_LOG(c, "stop");
    struct SharcA24 *A = c->a24;
    memset(A->nw, 0, sizeof(A->nw));
    memset(A->fix, 0, sizeof(A->fix));
    c->a24_on = c->a24_lazy = false;
    c->codemap = c->codemap_real;
    if (A->refused) {
        A->refused = false;
        sharc_core_flush_dcache(c);     /* the decodes made meanwhile get their blocks back */
    }
}

/* to lazy tracking of block b (its pending writes stay; the other blocks hold no code write) */
SH_FAST static void a24_lazy_start(SharcCore *c, int b)
{
    A24_LOG(c, "lazy");
    struct SharcA24 *A = c->a24;
    for (int k = 0; k < SHARC_NBLK; k++) {
        if (k != b) A->nw[k] = 0;
        A->fix[k] = false;
    }
    c->a24_on = false;
    c->a24_lazy = true;
    c->a24_lb = (uint8_t)b;
    memcpy(A->lazy, c->codemap_real, CODEMAP_N);
    for (uint32_t k = (uint32_t)b * (SHARC_BLK_SHORTS >> 6); k < (uint32_t)(b + 1) * (SHARC_BLK_SHORTS >> 6); k++) {
        A->lazy[k] |= CM_CODE;
    }
    c->codemap = A->lazy;
    if (A->refused) {
        A->refused = false;
        sharc_core_flush_dcache(c);     /* everything decodes again (blocks back, others invalid) */
        return;
    }
    /* invalidate the decodes of the other blocks: executing there goes through dec_fill */
    for (uint32_t k = 0; k < c->dec_nlist; k++) {
        uint32_t idx = c->dec_list[k];
        if (mem_block(DEC_BASE + idx) != b) {
            c->dec[idx].gen = 0;
            c->dec[idx].hid = 0;
            c->dec[idx].aot = 0;
        }
    }
}

/* lazy -> full tracking at core cycle c->cycles: the lazy block was accessed up to the cycle before */
SH_FAST static __attribute__((noinline, cold)) void a24_full_start(SharcCore *c)
{
    A24_LOG(c, "full");
    struct SharcA24 *A = c->a24;
    c->a24_lazy = false;
    c->a24_on = true;
    c->codemap = A->ones;
    A->last_acc[c->a24_lb] = c->cycles ? c->cycles - 1 : 0;
    A->fix[c->a24_lb] = c->aot_run;     /* inside a region c->cycles lags: fixed at the next step */
    c->irq_dirty = true;                /* sharc_core_run steps from the next instruction */
    c->aot_killed = true;               /* a translated block stops after this instruction */
}

/* a core or DMA write of parcels [o, o + n) (memory already updated); visa: into a CM_VISA chunk */
SH_FAST static __attribute__((noinline, cold)) void a24_push(SharcCore *c, uint32_t o, unsigned n, bool visa)
{
    struct SharcA24 *A = a24_get(c);
    int b = o >> 18;
    uint64_t now = c->cycles;
    if (n > 4) n = 4;
    if (c->a24_lazy && b != c->a24_lb) {
        if (!visa) return;              /* untracked block, no code: not needed */
        a24_full_start(c);              /* code writes in two blocks */
        A->last_acc[b] = now;
    }
    bool arm = visa && !c->a24_on && !c->a24_lazy;
    if (c->a24_on) {
        a24_idle(c, b, now);
        A->last_acc[b] = now;
        A->fix[b] = c->aot_run;         /* a region does not keep c->cycles per instruction */
    }
    if (A->nw[b] == 2) a24_commit1(c, b);
    A24W *e = &A->w[b][A->nw[b]++];
    e->o = o;
    e->n = (uint8_t)n;
    e->code = visa;
    for (unsigned q = 0; q < n; q++) e->v[q] = c->blk[0][o + q];
    if (arm) {
        c->anom_cnt[3]++;
        if (getenv("SHARC_A24_LOG") && c->anom_cnt[3] < 50)
            slog(c, "a24: arm at write of parcels %06x+%u (pc %06x, cycle %llu)", SHARC_SW_BASE + o, n,
                 c->pc, (unsigned long long)now);
        for (int k = 0; k < SHARC_NBLK; k++) {
            if (k != b) A->nw[k] = 0;
        }
        if (mem_block(c->pc) == b && !c->idle) {
            /* the writing instruction (or, for DMA, the next one) runs in the block: lazy */
            a24_lazy_start(c, b);
        } else {
            c->a24_lazy = true;
            c->a24_lb = (uint8_t)b;
            a24_full_start(c);
            A->last_acc[b] = now;
            A->fix[b] = c->aot_run;
        }
    } else if (c->a24_lazy && !visa && !a24_code_blocks(A)) {
        a24_stop(c);                    /* the last code write was pushed out */
    }
}

/* a debugger / loader write: committed at once */
SH_FAST static __attribute__((noinline, cold)) void a24_ext(SharcCore *c, uint32_t o, unsigned n)
{
    for (unsigned q = 0; q < n; q++) {
        if (c->codemap_real[(o + q) >> 6] & CM_VISA) c->a24->shadow[o + q] = c->blk[0][o + q];
    }
}

/* the parcel a VISA fetch reads at global short offset p */
SH_FAST static uint16_t a24_parcel(SharcCore *c, uint32_t p)
{
    struct SharcA24 *A = c->a24;
    int b = p >> 18;
    for (int k = 0; k < A->nw[b]; k++) {
        const A24W *e = &A->w[b][k];
        if (e->code && p - e->o < e->n && (c->codemap_real[p >> 6] & CM_VISA)) return A->shadow[p];
    }
    return c->blk[0][p];
}

/* parcels [o, o + n) (global short offset, block * 0x40000 + short) were written */
SH_FAST static void code_written_slow(SharcCore *c, uint32_t o, unsigned n)
{
    uint32_t lo = o >= 2 ? o - 2 : 0, hi = o + n - 1;
    uint8_t *cm = c->codemap_real;
    if (!cm || hi >= SHARC_NBLK * SHARC_BLK_SHORTS) return;
    if ((cm[o >> 6] | cm[hi >> 6]) & CM_NORAM) noram_fix(c, o, n);
    else if (__builtin_expect(c->ext_write, 0)) {
        if (c->a24) a24_ext(c, o, n);
    } else if (c->a24_on || c->a24_lazy || ((cm[o >> 6] | cm[hi >> 6]) & CM_VISA)) {
        a24_push(c, o, n, ((cm[o >> 6] | cm[hi >> 6]) & CM_VISA) != 0);
    }
    if (!((cm[lo >> 6] | cm[hi >> 6]) & CM_CODE)) return;
    /* VISA entries starting up to two parcels before (they read three) */
    for (uint32_t q = lo; q <= hi; q++) {
        c->dec[(SHARC_SW_BASE - DEC_BASE) + q].gen = 0;
        c->dec[(SHARC_SW_BASE - DEC_BASE) + q].hid = 0;
        c->dec[(SHARC_SW_BASE - DEC_BASE) + q].aot = 0;
        aot_kill(c, SHARC_SW_BASE + q);
    }
    /* ISA entries: 48-bit word k of a block = parcels 3k..3k+2 */
    uint32_t b = o >> 18, s0 = o & 0x3FFFF, s1 = (o + n - 1) & 0x3FFFF;
    for (uint32_t k = s0 / 3; k <= s1 / 3 && k < 0x20000; k++) {
        c->dec[b * 0x20000 + k].gen = 0;
        c->dec[b * 0x20000 + k].hid = 0;
        c->dec[b * 0x20000 + k].aot = 0;
        aot_kill(c, DEC_BASE + b * 0x20000 + k);
    }
}

/* a pending write committed: the VISA entries that read its parcels decode again */
SH_FAST static void a24_inval(SharcCore *c, uint32_t o, unsigned n)
{
    uint32_t lo = o >= 2 ? o - 2 : 0, hi = o + n - 1;
    for (uint32_t q = lo; q <= hi; q++) {
        c->dec[(SHARC_SW_BASE - DEC_BASE) + q].gen = 0;
        c->dec[(SHARC_SW_BASE - DEC_BASE) + q].hid = 0;
        c->dec[(SHARC_SW_BASE - DEC_BASE) + q].aot = 0;
    }
}

SH_FAST static inline void code_written(SharcCore *c, uint32_t o, unsigned n)
{
    /* the entries that can read these parcels start in [o - 2, o + n - 1] */
    uint32_t lo = (o - 2) >> 6, hi = (o + n - 1) >> 6;
    if (__builtin_expect(o >= 2 && hi < CODEMAP_N && !c->codemap[lo] && !c->codemap[hi], 1)) return;
    code_written_slow(c, o, n);
}

/* ======================================================================= */
/* memory                                                                  */
/* ======================================================================= */

SH_FAST static inline uint16_t *sw_ptr(SharcCore *c, uint32_t sa)
{
    uint32_t o = sa - SHARC_SW_BASE;
    return &c->blk[(o >> 18) & 3][o & 0x3FFFF];
}

SH_FAST static inline uint16_t *nw_ptr(SharcCore *c, uint32_t a)
{
    /* blocks are contiguous (sharc_core_init): block (o >> 17) at 0x40000 shorts each, word
     * o & 0x1FFFF at short 2 * that, i.e. short 2 * (o & 0x7FFFF) from block 0 */
    uint32_t o = a - SHARC_NW_BASE;
    return &c->blk[0][(o & 0x7FFFF) * 2];
}

SH_FAST static inline uint16_t *lw_ptr(SharcCore *c, uint32_t a)
{
    uint32_t o = a - SHARC_LW_BASE;
    return &c->blk[(o >> 16) & 3][(o & 0xFFFF) * 4];
}

/* 48-bit word: three consecutive columns from 3*offset (ISA code at 48-bit 0x8C000 = short
 * 0x124000), the lowest column holding bits 15..0 and the highest bits 47..32. That is the
 * physical layout: 32-bit normal-word DMA into the 2-column alias (NW 0x92000 = short 0x124000)
 * followed by 48-bit fetches from the 3-column one gives [0x8C000] = W0 | (W1 & 0xFFFF) << 32,
 * [0x8C001] = W1 >> 16 | W2 << 16 (HWR "SPI Boot Packing", figure 24-4; PGR "Memory Address
 * Aliasing": boot via 32-bit NW DMA, fetch in 48-bit NW). The SPI-slave boot relies on it. (A
 * VISA fetch of the same shorts sees the parcels in the reverse order; the program never runs
 * ISA code through its short-word alias.) */
SH_FAST static inline uint16_t *w48_ptr(SharcCore *c, uint32_t a, bool *ok)
{
    uint32_t o = a - SHARC_NW_BASE;
    uint32_t s = (o & 0x1FFFF) * 3;
    if (s + 2 >= SHARC_BLK_SHORTS) {
        *ok = false;
        return NULL;
    }
    *ok = true;
    return &c->blk[(o >> 17) & 3][s];
}

enum { AC_IOP, AC_LW, AC_NW, AC_SW, AC_EXT };

SH_FAST static inline int addr_class(uint32_t a)
{
    if (a < SHARC_IOP_END) {
        return AC_IOP;
    }
    if (a < SHARC_NW_BASE) {
        return AC_LW;
    }
    if (a < SHARC_SW_BASE) {
        return AC_NW;
    }
    if (a < SHARC_EXT_BASE) {
        return AC_SW;
    }
    return AC_EXT;
}

SH_FAST uint16_t sharc_mem_read16(SharcCore *c, uint32_t sa)
{
    if (addr_class(sa) != AC_SW) {
        return 0;
    }
    return *sw_ptr(c, sa);
}

/* debug write watch on short-word addresses [sharc_watch_lo, sharc_watch_hi) */
uint32_t sharc_watch_lo, sharc_watch_hi;
bool sharc_watch_halt;
static unsigned watch_hits;

SH_FAST void sharc_mem_write16(SharcCore *c, uint32_t sa, uint16_t v)
{
    if (addr_class(sa) != AC_SW) {
        return;
    }
    if (sa >= sharc_watch_lo && sa < sharc_watch_hi && c->insns && watch_hits++ < 400) {
        if (sharc_watch_halt) c->halted = true;
        slog(c, "watch: write16 %06x = %04x at pc %06x I2 %x I3 %x I4 %x I5 %x I6 %x L2 %x B2 %x M1 %x (insn %llu)", sa, v, c->pc, c->i[2], c->i[3], c->i[4], c->i[5], c->i[6], c->l[2], c->b[2], c->mode1,
             (unsigned long long)c->insns);
    }
    *sw_ptr(c, sa) = v;
    code_written(c, sa - SHARC_SW_BASE, 1);
}

SH_FAST static void dcache_inval_nw(SharcCore *c, uint32_t a)
{
    /* normal word a = shorts 2a, 2a + 1 of its block */
    uint32_t o = a - SHARC_NW_BASE;
    code_written(c, ((o >> 17) & 3) * SHARC_BLK_SHORTS + (o & 0x1FFFF) * 2, 2);
}

SH_FAST static void lw_written(SharcCore *c, uint32_t a, unsigned n)
{
    uint32_t o = a - SHARC_LW_BASE;
    code_written(c, ((o >> 16) & 3) * SHARC_BLK_SHORTS + (o & 0xFFFF) * 4, n);
}

SH_FAST uint32_t sharc_mem_read32(SharcCore *c, uint32_t a)
{
    switch (addr_class(a)) {
    case AC_IOP:
        return c->iop_read ? c->iop_read(c->opaque, a) : 0;
    case AC_NW: {
        uint16_t *p = nw_ptr(c, a);
        return p[0] | ((uint32_t)p[1] << 16);
    }
    case AC_LW: {
        uint16_t *p = lw_ptr(c, a);
        return p[0] | ((uint32_t)p[1] << 16);
    }
    case AC_SW: {
        uint16_t v = *sw_ptr(c, a);
        if (c->mode1 & M1_SSE) {
            return (uint32_t)(int32_t)(int16_t)v;
        }
        return v;
    }
    default:
        return 0;
    }
}

SH_FAST void sharc_mem_write32(SharcCore *c, uint32_t a, uint32_t v)
{
    switch (addr_class(a)) {
    case AC_IOP:
        if (c->iop_write) {
            c->iop_write(c->opaque, a, v);
        }
        return;
    case AC_NW: {
        uint16_t *p = nw_ptr(c, a);
        if (2 * a >= sharc_watch_lo && 2 * a < sharc_watch_hi && c->insns && watch_hits++ < 400) {
            slog(c, "watch: write32 nw %05x = %08x at pc %06x", a, v, c->pc);
        }
        p[0] = v;
        p[1] = v >> 16;
        dcache_inval_nw(c, a);
        return;
    }
    case AC_LW: {
        uint16_t *p = lw_ptr(c, a);
        p[0] = v;
        p[1] = v >> 16;
        lw_written(c, a, 2);
        return;
    }
    case AC_SW:
        sharc_mem_write16(c, a, v);
        return;
    default:
        return;
    }
}

/* the memory block of a core address (-1: IOP / external) */
SH_FAST static inline int mem_block(uint32_t a)
{
    switch (addr_class(a)) {
    case AC_LW: return ((a - SHARC_LW_BASE) >> 16) & 3;
    case AC_NW: return ((a - SHARC_NW_BASE) >> 17) & 3;
    case AC_SW: return ((a - SHARC_SW_BASE) >> 18) & 3;
    default: return -1;
    }
}

/* the IOP's DMA moves words through these: the block's DMA cycle (anomaly 15000005) and, while
 * the VISA write FIFO is tracked, a block access (15000024; DMA writes are pushed by the write path) */
SH_FAST static void dma_mark(SharcCore *c, uint32_t a)
{
    int b = mem_block(a);
    c->dma_cyc_any = c->cycles;
    if (b < 0) return;
    c->dma_cyc[b] = c->cycles;
    if (__builtin_expect(c->a24_on, 0)) {
        a24_idle(c, b, c->cycles);
        c->a24->last_acc[b] = c->cycles;
    }
}

SH_FAST void sharc_dma_mark(SharcCore *c, uint32_t a)
{
    dma_mark(c, a);
}

SH_FAST uint32_t sharc_dma_read32(SharcCore *c, uint32_t a)
{
    dma_mark(c, a);
    return sharc_mem_read32(c, a);
}

SH_FAST void sharc_dma_write32(SharcCore *c, uint32_t a, uint32_t v)
{
    dma_mark(c, a);
    sharc_mem_write32(c, a, v);
}

/* a forced long word (LW) access to an odd normal-word address: with MODE2.U64MAE the core sets
 * STKYx.U64MA and latches IICDI (PGR 7-25 "Unaligned Forced Long Word Access", A-7 table A-2,
 * STKYx bit 20, table B-2); like IIRA, every such access raises it. The data moved stay the
 * aligned pair (the PGR does not define them). */
SH_FAST static __attribute__((noinline, cold)) void u64ma(SharcCore *c)
{
    if (c->mode2 & M2_U64MAE) {
        c->stky[0] |= ST_U64MA;
        sharc_core_raise(c, SH_INT_IICDI);
    }
}

SH_FAST static uint64_t mem_read64(SharcCore *c, uint32_t a)
{
    switch (addr_class(a)) {
    case AC_LW: {
        uint16_t *p = lw_ptr(c, a);
        return p[0] | ((uint64_t)p[1] << 16) | ((uint64_t)p[2] << 32) | ((uint64_t)p[3] << 48);
    }
    case AC_NW: {
        if (a & 1) u64ma(c);
        uint32_t e = a & ~1u;
        return sharc_mem_read32(c, e) | ((uint64_t)sharc_mem_read32(c, e + 1) << 32);
    }
    default:
        return sharc_mem_read32(c, a);
    }
}

SH_FAST static void mem_write64(SharcCore *c, uint32_t a, uint64_t v)
{
    switch (addr_class(a)) {
    case AC_LW: {
        uint16_t *p = lw_ptr(c, a);
        uint32_t s0 = SHARC_SW_BASE + ((a - SHARC_LW_BASE) >> 16) * SHARC_BLK_SHORTS + (a & 0xFFFF) * 4;
        if (s0 + 4 > sharc_watch_lo && s0 < sharc_watch_hi && c->insns && watch_hits++ < 400) {
            slog(c, "watch: write64 lw %05x = %016llx at pc %06x", a, (unsigned long long)v, c->pc);
        }
        p[0] = v; p[1] = v >> 16; p[2] = v >> 32; p[3] = v >> 48;
        lw_written(c, a, 4);
        return;
    }
    case AC_NW: {
        if (a & 1) u64ma(c);
        uint32_t e = a & ~1u;
        if (sharc_watch_hi) {
            sharc_mem_write32(c, e, v);
            sharc_mem_write32(c, e + 1, v >> 32);
            return;
        }
        /* one 64-bit write (four parcels; the write FIFO of anomaly 15000024 holds it once) */
        uint16_t *p = nw_ptr(c, e);
        uint32_t o = e - SHARC_NW_BASE;
        p[0] = v; p[1] = v >> 16; p[2] = v >> 32; p[3] = v >> 48;
        code_written(c, ((o >> 17) & 3) * SHARC_BLK_SHORTS + (o & 0x1FFFF) * 2, 4);
        return;
    }
    default:
        sharc_mem_write32(c, a, v);
    }
}

SH_FAST uint64_t sharc_mem_read48(SharcCore *c, uint32_t a)
{
    bool ok;
    if (addr_class(a) != AC_NW) {
        return sharc_mem_read32(c, a);
    }
    uint16_t *p = w48_ptr(c, a, &ok);
    if (!ok) {
        return 0;
    }
    return ((uint64_t)p[2] << 32) | ((uint64_t)p[1] << 16) | p[0];
}

SH_FAST void sharc_mem_write48(SharcCore *c, uint32_t a, uint64_t v)
{
    bool ok;
    if (addr_class(a) != AC_NW) {
        sharc_mem_write32(c, a, v);
        return;
    }
    uint16_t *p = w48_ptr(c, a, &ok);
    if (!ok) {
        return;
    }
    {
        uint32_t o = a - SHARC_NW_BASE;
        uint32_t s0 = SHARC_SW_BASE + (o >> 17) * SHARC_BLK_SHORTS + (o & 0x1FFFF) * 3;
        if (s0 + 3 > sharc_watch_lo && s0 < sharc_watch_hi && c->insns && watch_hits++ < 400) {
            slog(c, "watch: write48 %05x = %012llx at pc %06x", a, (unsigned long long)v, c->pc);
        }
    }
    p[2] = v >> 32; p[1] = v >> 16; p[0] = v;
    {
        uint32_t o = (a - SHARC_NW_BASE);
        code_written(c, ((o >> 17) & 3) * SHARC_BLK_SHORTS + (o & 0x1FFFF) * 3, 3);
    }
}

SH_FAST void sharc_core_flush_dcache(SharcCore *c)
{
    for (uint32_t k = 0; k < c->dec_nlist; k++) {
        c->dec[c->dec_list[k]].hid = 0;
        c->dec[c->dec_list[k]].aot = 0;
    }
    c->dec_nlist = 0;
    if (++c->dec_gen == 0) {
        memset(c->dec, 0, sizeof(SharcDec) * DEC_N);
        c->dec_gen = 1;
    }
}

/* FIXI / FLTOI / FLTUI / FLTII unmasked: a register-cached region could take such an interrupt only
 * at its next block boundary (its computes run in line), so no translated blocks while any of the
 * four is enabled (they are Icom's, which never enables them); the interpreter and the handler
 * blocks take it right after the instruction. Masked, a region latches IRPTL in the instruction
 * as the interpreter does. Only an IMASK write that changes "any enabled" flushes the decodes. */
SH_FAST static __attribute__((noinline, cold)) void fpi_gate(SharcCore *c)
{
    bool on = (c->imask & IMASK_FPI) != 0;
    if (on != c->fpi_noaot) {
        c->fpi_noaot = on;
        sharc_core_flush_dcache(c);
    }
}

/* ======================================================================= */
/* instruction fetch / VISA length decode                                  */
/* ======================================================================= */

SH_FAST static inline bool is_visa_pc(uint32_t pc)
{
    return pc >= SHARC_SW_BASE && pc < SHARC_EXT_BASE;
}

/* Length (in 16-bit parcels) of a VISA instruction from its first two parcels, MSB aligned. */
SH_FAST static int visa_len(uint32_t p0, uint32_t p1)
{
    uint32_t top3 = p0 >> 13;
    uint32_t top8 = p0 >> 8;
    bool mark32 = (p1 & 0x7F) == 0x3F;    /* bits 22..16 = 0111111: no compute */
    switch (top3) {
    case 1:                         /* 001: type 1a/1b */
    case 2:                         /* 010: type 3a/3b */
    case 3:                         /* 011: type 4a/4b, 5a/5b */
        return mark32 ? 2 : 3;
    case 4:                         /* 100 */
        if (!BIT(p0, 12)) {
            return 3;               /* type 6a */
        }
        /* 1001: 3c / 15b / 16b / 16a by bits 36..34 (= p0 bits 4..2) */
        if (BIT(p0, 4)) {
            return 1;               /* 3c */
        }
        switch ((p0 >> 2) & 7) {
        case 2: return 2;           /* 15b */
        case 1: return 2;           /* 16b */
        default: return 3;          /* 16a */
        }
    case 5:
        return 3;                   /* 15a */
    case 6:
        return BIT(p0, 12) ? 3 : 1; /* 1100: type 2c; 1101: (type 10a, ISA only) */
    case 7:
        return 3;                   /* type 10a pc-relative (ISA only) */
    case 0:
    default:
        switch (top8) {
        case 0x00:                  /* nop / idle */
            return BIT(p0, 0) ? 1 : 3;
        case 0x01:                  /* type 2a / 2b */
            return BIT(p0, 7) ? 2 : 3;
        case 0x04:                  /* 7a/7b */
        case 0x08: case 0x09:       /* 9a/9b */
            return mark32 ? 2 : 3;
        case 0x0A: case 0x0B:       /* 11a / 11c */
            return BIT(p0, 7) ? 1 : 3;
        case 0x0F:                  /* 17a / 17b */
            return BIT(p0, 7) ? 2 : 3;
        case 0x19:                  /* rframe / 25c */
            return BIT(p0, 0) ? 1 : 3;
        default:
            return 3;
        }
    }
}

SH_FAST uint64_t sharc_fetch(SharcCore *c, uint32_t pc, int *len)
{
    if (is_visa_pc(pc)) {
        uint32_t p0, p1, p2;
        if (__builtin_expect(c->a24_on | c->a24_lazy, 0) && pc + 2 < SHARC_EXT_BASE) {
            /* anomaly 15000024: pending writes are not seen */
            p0 = a24_parcel(c, pc - SHARC_SW_BASE);
            p1 = a24_parcel(c, pc + 1 - SHARC_SW_BASE);
            p2 = a24_parcel(c, pc + 2 - SHARC_SW_BASE);
        } else {
            p0 = sharc_mem_read16(c, pc);
            p1 = sharc_mem_read16(c, pc + 1);
            p2 = sharc_mem_read16(c, pc + 2);
        }
        int l = visa_len(p0, p1);
        uint64_t op = (uint64_t)p0 << 32;
        if (l >= 2) op |= (uint64_t)p1 << 16;
        if (l >= 3) op |= p2;
        *len = l;
        return op;
    }
    *len = 1;
    if (addr_class(pc) == AC_NW) {
        return sharc_mem_read48(c, pc);
    }
    return 0;
}

static const SharcDec *dec_get(SharcCore *c, uint32_t pc);

/* address of the instruction after `pc` */
SH_FAST static inline uint32_t next_insn(SharcCore *c, uint32_t pc)
{
    if (!is_visa_pc(pc)) {
        return pc + 1;
    }
    return dec_get(c, pc)->next;
}

/* ======================================================================= */
/* register file helpers                                                    */
/* ======================================================================= */

SH_FAST static void swap_regs(uint32_t *a, uint32_t *b, int n)
{
    for (int k = 0; k < n; k++) {
        uint32_t t = a[k];
        a[k] = b[k];
        b[k] = t;
    }
}

SH_FAST static void swap_dag(SharcCore *c, int base)
{
    swap_regs(&c->i[base], &c->i_alt[base], 4);
    swap_regs(&c->m[base], &c->m_alt[base], 4);
    swap_regs(&c->l[base], &c->l_alt[base], 4);
    swap_regs(&c->b[base], &c->b_alt[base], 4);
}

SH_FAST static void write_mode1(SharcCore *c, uint32_t v)
{
    uint32_t ch = c->mode1 ^ v;
    if (ch & M1_SRD1L) swap_dag(c, 0);
    if (ch & M1_SRD1H) swap_dag(c, 4);
    if (ch & M1_SRD2L) swap_dag(c, 8);
    if (ch & M1_SRD2H) swap_dag(c, 12);
    if (ch & M1_SRRFL) {
        swap_regs(&c->r[0][0], &c->r_alt[0][0], 8);
        swap_regs(&c->r[1][0], &c->r_alt[1][0], 8);
    }
    if (ch & M1_SRRFH) {
        swap_regs(&c->r[0][8], &c->r_alt[0][8], 8);
        swap_regs(&c->r[1][8], &c->r_alt[1][8], 8);
    }
    if (ch & M1_SRCU) {
        for (int pe = 0; pe < 2; pe++) {
            uint64_t t = c->mrf[pe]; c->mrf[pe] = c->mrb[pe]; c->mrb[pe] = t;
            uint16_t t2 = c->mrf2[pe]; c->mrf2[pe] = c->mrb2[pe]; c->mrb2[pe] = t2;
        }
    }
    c->mode1 = v;
    c->irq_dirty = true;
}

/* interrupt number <-> (register, bit) */
SH_FAST static inline void int_loc(int n, int *reg, int *bit)
{
    if (n <= 16) { *reg = 0; *bit = n; }
    else if (n <= 24) { *reg = 1; *bit = n - 17; }
    else if (n <= 27) { *reg = 0; *bit = n - 8; }
    else if (n <= 29) { *reg = 1; *bit = n - 20; }
    else { *reg = 0; *bit = n - 10; }
}

/* priority-ordered 42-bit vector from an IRPTL-layout word and a 10-bit LIRPTL field
 * (numbers 0..16 = IRPTL 0..16, 17..24 = L 0..7, 25..27 = IRPTL 17..19, 28..29 = L 8..9,
 *  30..41 = IRPTL 20..31; same mapping as int_loc) */
SH_FAST static inline uint64_t int_vec(uint32_t ir, uint32_t l10)
{
    return (uint64_t)(ir & 0x1FFFF) | ((uint64_t)(l10 & 0xFF) << 17) |
           ((uint64_t)((ir >> 17) & 7) << 25) | ((uint64_t)((l10 >> 8) & 3) << 28) |
           ((uint64_t)(ir >> 20) << 30);
}

SH_FAST static uint64_t int_latch_bits(SharcCore *c)
{
    return int_vec(c->irptl, c->lirptl & 0x3FF);
}

SH_FAST static uint64_t int_mask_bits(SharcCore *c)
{
    return int_vec(c->imask, (c->lirptl >> 10) & 0x3FF) | 3; /* EMUI, RSTI non-maskable */
}

SH_FAST static uint64_t int_ptr_bits(SharcCore *c)
{
    return int_vec(c->imaskp, (c->lirptl >> 20) & 0x3FF);
}

SH_FAST static void int_set(SharcCore *c, int which, int n, bool on)
{
    int r, b;
    int_loc(n, &r, &b);
    uint32_t *p;
    if (which == 0) { p = r == 0 ? &c->irptl : &c->lirptl; }
    else if (which == 1) { p = r == 0 ? &c->imask : &c->lirptl; if (r) b += 10; }
    else { p = r == 0 ? &c->imaskp : &c->lirptl; if (r) b += 20; }
    if (on) *p |= 1u << b; else *p &= ~(1u << b);
    c->irq_dirty = true;
}

SH_FAST void sharc_core_raise(SharcCore *c, int n)
{
    if (n >= 0 && n < SH_NUM_INT) {
        int_set(c, 0, n, true);
    }
}

/* O(1) "anything latched and unmasked" test (the per-number mapping is only built when true) */
SH_FAST static inline bool irq_maybe(SharcCore *c)
{
    return (c->irptl & (c->imask | 3)) != 0 || (c->lirptl & (c->lirptl >> 10) & 0x3FF) != 0;
}

SH_FAST bool sharc_core_irq_pending(SharcCore *c)
{
    return irq_maybe(c) && (int_latch_bits(c) & int_mask_bits(c)) != 0;
}

/* stacks */
SH_FAST static void push_pc(SharcCore *c, uint32_t v)
{
    if (c->pcsp >= 30) {
        c->stky[0] |= ST_PCFL;
        sharc_core_raise(c, SH_INT_SOVFI);
        slog(c, "PC stack overflow at %06x", c->pc);
        return;
    }
    c->pcstk[c->pcsp++] = v;
    c->stky[0] &= ~ST_PCEM;
    if (c->pcsp >= 29) {
        c->stky[0] |= ST_PCFL;                  /* PC stack full: SOVFI (PGR table B-2) */
        sharc_core_raise(c, SH_INT_SOVFI);
    }
}

SH_FAST static uint32_t pop_pc(SharcCore *c)
{
    if (c->pcsp <= 0) {
        c->stky[0] |= ST_PCEM;
        slog(c, "PC stack underflow at %06x", c->pc);
        return 0;
    }
    uint32_t v = c->pcstk[--c->pcsp];
    if (c->pcsp == 0) c->stky[0] |= ST_PCEM;
    c->stky[0] &= ~ST_PCFL;
    return v;
}

SH_FAST static inline uint32_t top_pc(SharcCore *c)
{
    return c->pcsp ? c->pcstk[c->pcsp - 1] : 0;
}

SH_FAST static void push_sts(SharcCore *c)
{
    if (c->ssp >= 15) {
        c->stky[0] |= ST_SSOV;
        sharc_core_raise(c, SH_INT_SOVFI);
        slog(c, "status stack overflow at %06x", c->pc);
        return;
    }
    c->sstk[c->ssp][0] = c->astat[0];
    c->sstk[c->ssp][1] = c->astat[1];
    c->sstk[c->ssp][2] = c->mode1;
    c->ssp++;
    c->stky[0] &= ~ST_SSEM;
    write_mode1(c, c->mode1 & ~c->mmask);
}

SH_FAST static void pop_sts(SharcCore *c)
{
    if (c->ssp <= 0) {
        c->stky[0] |= ST_SSEM;
        return;
    }
    c->ssp--;
    c->astat[0] = c->sstk[c->ssp][0];
    c->astat[1] = c->sstk[c->ssp][1];
    write_mode1(c, c->sstk[c->ssp][2]);
    if (c->ssp == 0) c->stky[0] |= ST_SSEM;
}

/* only the top loop's end is tested: the core single-steps with the ASTAT history while the
 * top of the loop stack is an arithmetic loop (not LCE, not FOREVER). Recomputed whenever the
 * loop stack or a termination code changes (push, pop, LADDR write: the CCES dispatcher's PUSH
 * LOOP enters term 0 and then restores the saved term through LADDR). */
SH_FAST static void arith_update(SharcCore *c)
{
    int t = c->lsp ? c->lstk_term[c->lsp - 1] : 15;
    bool on = t != 15 && t != 31;
    if (on && !c->arith_loops) {
        for (int k = 0; k < 4; k++) {          /* primed with the flags now */
            c->ast_hist[0][k] = c->astat[0];
            c->ast_hist[1][k] = c->astat[1];
        }
        c->irq_dirty = true;                    /* leave the fast path */
    }
    c->arith_loops = on;
}

SH_FAST static void push_loop(SharcCore *c, uint32_t end, int term)
{
    if (c->lsp >= 6) {
        c->stky[0] |= ST_LSOV;
        sharc_core_raise(c, SH_INT_SOVFI);
        slog(c, "loop stack overflow at %06x", c->pc);
        return;
    }
    if (c->lsp > 0) {
        c->lstk_cnt[c->lsp - 1] = c->curlcntr;
    }
    c->lstk_addr[c->lsp] = end;
    c->lstk_term[c->lsp] = term;
    c->lsp++;
    arith_update(c);
    c->lend = end;
    c->curlcntr = c->lcntr;
    c->stky[0] &= ~ST_LSEM;
}

SH_FAST static void pop_loop(SharcCore *c)
{
    if (c->lsp <= 0) {
        c->stky[0] |= ST_LSEM;
        return;
    }
    c->lsp--;
    arith_update(c);
    c->lend = c->lsp ? c->lstk_addr[c->lsp - 1] : 0xFFFFFFFF;
    c->lcntr = c->curlcntr;
    if (c->lsp > 0) {
        c->curlcntr = c->lstk_cnt[c->lsp - 1];
    } else {
        c->curlcntr = 0xFFFFFFFF;
        c->stky[0] |= ST_LSEM;
    }
}

/* ---- universal registers ------------------------------------------------ */

SH_FAST static uint32_t read_astat(SharcCore *c, int pe)
{
    uint32_t v = c->astat[pe] & ~AS_SF;
    if (c->bff_wp >= 32) v |= AS_SF;
    return v;
}

SH_FAST uint32_t sharc_get_ureg(SharcCore *c, int code)
{
    int g = (code >> 4) & 7, n = code & 15;
    switch (g) {
    case 0: return c->r[0][n];
    case 1:
        if (__builtin_expect(c->lat_data, 0) && n == c->lat_reg) return c->lat_old;   /* 15000010 */
        return c->i[n];
    case 2: return c->m[n];
    case 3: return c->l[n];
    case 4: return c->b[n];
    case 5: return c->r[1][n];
    case 6:
        switch (n) {
        case 0: return c->faddr;
        case 1: return c->daddr;
        case 3: return c->pc;
        case 4: return top_pc(c);
        case 5: return c->pcsp;
        case 6: return c->lsp ? c->lstk_addr[c->lsp - 1] | ((uint32_t)c->lstk_term[c->lsp - 1] << 27) : 0xFFFFFFFF;
        case 7: return c->curlcntr;
        case 8: return c->lcntr;
        case 9: return (uint32_t)c->cycles;
        case 10: return (uint32_t)(c->cycles >> 32);
        /* PX is 64 bit (PX2 = 63..32, PX1 = 31..0); a 48-bit memory word sits in 63..16;
         * PX <-> dreg moves the upper 40 bits (PGR fig. 2-2): with 32-bit dregs that is PX2 */
        case 11: return (uint32_t)(c->px >> 32);
        case 12: return (uint32_t)c->px;
        case 13: return (uint32_t)(c->px >> 32);
        case 14: return c->tperiod;
        case 15: return c->tcount;
        }
        return 0;
    case 7:
    default:
        switch (n) {
        case 0: return c->ustat[0];
        case 1: return c->ustat[1];
        case 2: return c->mode1;
        case 3: return c->mmask;
        case 4: return c->mode2;
        case 5: return c->flags;
        case 6: return read_astat(c, 0);
        case 7: return read_astat(c, 1);
        case 8: return c->stky[0];
        case 9: return c->stky[1];
        case 10: return c->irptl;
        case 11: return c->imask;
        case 12: return c->imaskp;
        case 13: return c->lirptl;
        case 14: return c->ustat[2];
        case 15: return c->ustat[3];
        }
    }
    return 0;
}

SH_FAST void sharc_set_ureg(SharcCore *c, int code, uint32_t v)
{
    int g = (code >> 4) & 7, n = code & 15;
    switch (g) {
    case 0: c->r[0][n] = v; return;
    case 1: c->i[n] = v; return;
    case 2: c->m[n] = v; return;
    case 3: c->l[n] = v; return;
    case 4: c->b[n] = v; c->i[n] = v; return;  /* writing B also loads I */
    case 5: c->r[1][n] = v; return;
    case 6:
        switch (n) {
        case 0: c->faddr = v; return;
        case 1: c->daddr = v; return;
        case 4:
            if (c->pcsp) c->pcstk[c->pcsp - 1] = v;
            return;
        case 5: c->pcsp = v > 30 ? 30 : v; return;
        case 6:
            /* the termination code comes back too (read: addr | term << 27): the CCES
             * interrupt dispatcher saves LADDR/CURLCNTR, POPs the loop stack and restores with
             * PUSH LOOP + CURLCNTR = + LADDR = (0x130a02); losing the term turned an
             * interrupted LCE loop into an EQ loop (the scope FFT overran its buffer) */
            if (c->lsp) {
                c->lstk_addr[c->lsp - 1] = v & 0x00FFFFFF;
                c->lend = v & 0x00FFFFFF;
                c->lstk_term[c->lsp - 1] = (v >> 27) & 0x1F;
                arith_update(c);
            }
            return;
        case 7: c->curlcntr = v; return;
        case 8: c->lcntr = v; return;
        case 11: c->px = (uint64_t)v << 32; return;
        case 12: c->px = (c->px & 0xFFFFFFFF00000000ull) | v; return;
        case 13: c->px = (c->px & 0xFFFFFFFFull) | ((uint64_t)v << 32); return;
        case 14: c->tperiod = v; return;
        case 15: c->tcount = v; return;
        }
        return;
    case 7:
    default:
        switch (n) {
        case 0: c->ustat[0] = v; return;
        case 1: c->ustat[1] = v; return;
        case 2: write_mode1(c, v); return;
        case 3: c->mmask = v; return;
        case 4: c->mode2 = v; c->irq_dirty = true; return;
        case 5:
            /* FLAGS pin model (open705 2026-12-08; off unless the host sets flags_pins). [D] SHARC programming reference
             * rev 2.4 p.A-12/A-13: the FLGx bits "indicate the state of the FLAGx pins", and "programs cannot change the
             * output selects of the FLAGS register and provide a new value in the same instruction. Instead, programs must
             * use two write instructions - the first to change the output select ..., the second to provide the new value"
             * (also p.4-89). So: the value bit of an input flag is its pin level (flags_ext); a flag that becomes an output
             * in this write starts at the level its pin had (the bit the register held), the written value is ignored; only
             * a flag that was an output before the write takes the written value. Seen on the radio 2026-12-08: our
             * `BIT SET FLAGS FLG1O` (read-modify-write, FLG1 = the pin = high through R332) left HSK1 high for good. */
            if (c->flags_pins) {
                uint32_t oe_old = (c->flags >> 1) & 0x55555555u, oe_new = (v >> 1) & 0x55555555u;
                v = (v & 0xAAAAAAAAu) | (v & oe_old & oe_new) | (c->flags & oe_new & ~oe_old) | (c->flags_ext & ~oe_new & 0x55555555u);
            }
            c->flags = v; if (c->flags_wr) c->flags_wr(c->opaque, v); return;
        case 6: c->astat[0] = v; return;
        case 7: c->astat[1] = v; return;
        case 8: c->stky[0] = v; return;
        case 9: c->stky[1] = v; return;
        case 10: c->irptl = v; c->irq_dirty = true; return;
        case 11: c->imask = v; c->irq_dirty = true; fpi_gate(c); return;
        case 12: c->imaskp = v; c->irq_dirty = true; return;
        case 13: c->lirptl = v; c->irq_dirty = true; return;
        case 14: c->ustat[2] = v; return;
        case 15: c->ustat[3] = v; return;
        }
    }
}

/* complementary register for SIMD implicit PEy transfers, or -1 */
SH_FAST static int ureg_comp(int code)
{
    int g = code >> 4, n = code & 15;
    if (g == 0) return 0x50 | n;
    if (g == 5) return n;           /* S -> R */
    if (g == 6) {
        if (n == 12) return 0x6D;   /* PX1 <-> PX2 */
        if (n == 13) return 0x6C;
        return -1;
    }
    if (g == 7) {
        switch (n) {
        case 0: return 0x71;
        case 1: return 0x70;
        case 6: return 0x77;
        case 7: return 0x76;
        case 8: return 0x79;
        case 9: return 0x78;
        case 14: return 0x7F;
        case 15: return 0x7E;
        }
    }
    return -1;
}

SH_FAST static inline bool simd(SharcCore *c)
{
    return (c->mode1 & M1_PEYEN) != 0;
}

/* ======================================================================= */
/* conditions                                                               */
/* ======================================================================= */

SH_FAST static bool flag_in(SharcCore *c, int n)
{
    /* FLAGS register: FLGn value at bit 2n (n = 0..3), as in the 2136x/214xx FLAGS layout */
    return BIT(c->flags, 2 * n) != 0;
}

SH_FAST static inline SH_AI_CC bool cond_pe_v(SharcCore *c, uint32_t a, int cond, bool do_term)
{
    bool lt = (a & AS_AF) ? ((a & AS_AN) && !(a & AS_AZ))
                          : (((a & AS_AN) != 0) != (((a & AS_AV) != 0) && !(c->mode1 & M1_ALUSAT)));
    bool le = (a & AS_AZ) || ((a & AS_AF) ? (a & AS_AN) != 0
                          : (((a & AS_AN) != 0) != (((a & AS_AV) != 0) && !(c->mode1 & M1_ALUSAT))));
    bool r;
    switch (cond & 15) {
    case 0: r = a & AS_AZ; break;
    case 1: r = lt; break;
    case 2: r = le; break;
    case 3: r = a & AS_AC; break;
    case 4: r = a & AS_AV; break;
    case 5: r = a & AS_MV; break;
    case 6: r = a & AS_MN; break;
    case 7: r = a & AS_SV; break;
    case 8: r = a & AS_SZ; break;
    case 9: case 10: case 11: case 12: r = flag_in(c, (cond & 15) - 9); break;
    case 13: r = a & AS_BTF; break;
    case 14: r = c->bff_wp >= 32; break;   /* SF on 214xx */
    case 15:
        /* COND 01111 = NOT LCE, TERM 01111 = LCE; 11111 = TRUE / FOREVER */
        if (cond == 15) {
            return do_term ? (c->curlcntr == 1) : (c->curlcntr != 1);
        }
        return !do_term;
    default: r = false;
    }
    return (cond & 16) ? !r : r;
}

SH_FAST static bool cond_pe(SharcCore *c, int cond, int pe, bool do_term)
{
    return cond_pe_v(c, c->astat[pe], cond, do_term);
}

SH_FAST static inline bool cond_x(SharcCore *c, int cond)
{
    return cond == 31 || cond_pe(c, cond, 0, false);
}

/* branch condition: both PEs in SIMD */
SH_FAST static inline SH_AI_CC bool cond_branch(SharcCore *c, int cond)
{
    if (cond == 31) return true;
    bool r = cond_pe(c, cond, 0, false);
    if (simd(c) && cond != 15 && cond != 9 && cond != 10 && cond != 11 && cond != 12) {
        r = r && cond_pe(c, cond, 1, false);
    }
    return r;
}

/* ======================================================================= */
/* DAG                                                                      */
/* ======================================================================= */

SH_FAST static inline uint32_t bitrev32(uint32_t x)
{
    x = ((x >> 1) & 0x55555555u) | ((x & 0x55555555u) << 1);
    x = ((x >> 2) & 0x33333333u) | ((x & 0x33333333u) << 2);
    x = ((x >> 4) & 0x0F0F0F0Fu) | ((x & 0x0F0F0F0Fu) << 4);
    x = ((x >> 8) & 0x00FF00FFu) | ((x & 0x00FF00FFu) << 8);
    return (x >> 16) | (x << 16);
}

SH_FAST static uint32_t circ_add(SharcCore *c, int ii, uint32_t base_i, int32_t mod)
{
    uint32_t ni = base_i + (uint32_t)mod;
    uint32_t L = c->l[ii];
    if (L && (c->mode1 & M1_CBUFEN)) {
        uint32_t B = c->b[ii];
        bool wrap = false;
        if (mod >= 0) {
            while (ni >= B + L && ni - L >= B) { ni -= L; wrap = true; }
        } else {
            while (ni < B) { ni += L; wrap = true; }
        }
        if (wrap) {
            if (ii == 7) { c->stky[0] |= ST_CB7S; sharc_core_raise(c, SH_INT_CB7); }
            if (ii == 15) { c->stky[0] |= ST_CB15S; sharc_core_raise(c, SH_INT_CB15); }
        }
    }
    return ni;
}

/* post-modify: returns the address used, updates I */
SH_FAST static uint32_t dag_post(SharcCore *c, int ii, int32_t mod)
{
    uint32_t a = c->i[ii];
    c->i[ii] = circ_add(c, ii, a, mod);
    if ((ii == 0 && (c->mode1 & M1_BR0)) || (ii == 8 && (c->mode1 & M1_BR8))) {
        a = bitrev32(a);
    }
    return a;
}

SH_FAST static inline uint32_t dag_pre(SharcCore *c, int ii, int32_t mod)
{
    return c->i[ii] + (uint32_t)mod;
}

/* ======================================================================= */
/* memory <-> register transfers (incl. SIMD implicit PEy)                  */
/* ======================================================================= */

/* k offset for PEy implicit access */
SH_FAST static int simd_k(uint32_t addr)
{
    return addr_class(addr) == AC_SW ? 2 : 1;
}

/* long-word accesses move a register pair: the data registers R/S (PGR table 2-3) and the DAG
 * registers I/M/L/B (table 6-1: x0/x1, x2/x3, ..., x14/x15) */
SH_FAST static inline bool lw_has_neighbour(int code)
{
    int g = (code >> 4) & 7;
    return g <= 5;
}

/* SYSCTL.IMDWx: a core normal-word data access to a block with its IMDW bit set is an extended-
 * precision (40-bit) access to the three-column location, left-justified in bits 47..8; stores
 * zero-fill bits 7..0, loads drop them (PGR "Normal Word (40-Bit) Accesses", 7 "Extended-Precision
 * Normal Word Addressing"). The register's 8 extension bits are not modelled (zero). DMA is not
 * affected: ADI's boot kernel sets IMDW0 and then DMAs 32-bit words into the IVT. */
SH_FAST static inline bool nw40(SharcCore *c, uint32_t a)
{
    return addr_class(a) == AC_NW && ((c->imdw >> (((a - SHARC_NW_BASE) >> 17) & 3)) & 1);
}

SH_FAST static __attribute__((noinline, cold)) uint32_t nw40_read(SharcCore *c, uint32_t a)
{
    return (uint32_t)(sharc_mem_read48(c, a) >> 16);
}

SH_FAST static __attribute__((noinline, cold)) void nw40_write(SharcCore *c, uint32_t a, uint32_t v)
{
    sharc_mem_write48(c, a, (uint64_t)v << 16);
}

/* a core (not DMA) 32-bit data access */
SH_FAST static inline uint32_t core_read32(SharcCore *c, uint32_t a)
{
    if (__builtin_expect(c->imdw != 0, 0) && nw40(c, a)) return nw40_read(c, a);
    return sharc_mem_read32(c, a);
}

SH_FAST static inline void core_write32(SharcCore *c, uint32_t a, uint32_t v)
{
    if (__builtin_expect(c->imdw != 0, 0) && nw40(c, a)) { nw40_write(c, a, v); return; }
    sharc_mem_write32(c, a, v);
}

/* Anomaly 15000005 (NR004019I p.4): "If PM or DM accesses are used to load to the LCNTR, CURLCNTR
 * or LADDR loop registers from either internal memory or from a memory-mapped I/O register, the
 * write to the loop register may fail when a DMA transfer to/from the same block occurs in the
 * same cycle." Model: the DMA moves its words at IOP events, between instructions, at core cycle
 * t (sharc_dma_read32 / _write32 record t per block); the instruction that starts at t shares that
 * cycle. A load of LCNTR / CURLCNTR / LADDR from a block that DMA accessed in the load's cycle
 * reads the memory but does not write the register (it keeps its value). From an IOP register
 * (no block) it fails when any DMA access happened in that cycle [G]. The workaround (load a data
 * register first) never fails. One fixed outcome for "may fail" [G]. */
SH_FAST static __attribute__((noinline, cold)) bool a5_fail(SharcCore *c, uint32_t addr)
{
    int b = mem_block(addr);
    bool f = b >= 0 ? c->dma_cyc[b] == c->cycles : addr < SHARC_IOP_END && c->dma_cyc_any == c->cycles;
    if (f) c->anom_cnt[0]++;
    return f;
}

static bool a23_kill(SharcCore *c, uint32_t addr);

/* ureg = MEM(addr); handles PX 48-bit and LW pairs. lw: forced long word */
SH_FAST static void ureg_load(SharcCore *c, int code, uint32_t addr, bool lw)
{
    if (__builtin_expect(c->a23_dm, 0) && a23_kill(c, addr)) return;   /* anomaly 15000023 */
    if (__builtin_expect((unsigned)code - 0x66u < 3u, 0)) {     /* LADDR, CURLCNTR, LCNTR */
        uint32_t v = (lw || addr_class(addr) == AC_LW) ? (uint32_t)mem_read64(c, addr) : core_read32(c, addr);
        if (!a5_fail(c, addr)) sharc_set_ureg(c, code, v);
        return;
    }
    if (code == 0x6B) {             /* PX */
        if (addr_class(addr) == AC_NW && !lw) {
            c->px = sharc_mem_read48(c, addr) << 16;
        } else if (lw || addr_class(addr) == AC_LW) {
            c->px = mem_read64(c, addr);
        } else {
            c->px = (uint64_t)sharc_mem_read32(c, addr) << 32;
        }
        return;
    }
    if (lw || addr_class(addr) == AC_LW) {
        uint64_t v = mem_read64(c, addr);
        if (lw_has_neighbour(code)) {
            sharc_set_ureg(c, code, (uint32_t)v);
            sharc_set_ureg(c, code ^ 1, (uint32_t)(v >> 32));
        } else {
            sharc_set_ureg(c, code, (uint32_t)v);
        }
        return;
    }
    sharc_set_ureg(c, code, core_read32(c, addr));
}

SH_FAST static void ureg_store_val(SharcCore *c, int code, uint32_t addr, bool lw, uint32_t val, uint32_t val2)
{
    if (__builtin_expect(c->a23_dm, 0) && a23_kill(c, addr)) return;   /* anomaly 15000023 */
    if (code == 0x6B) {
        if (addr_class(addr) == AC_NW && !lw) {
            sharc_mem_write48(c, addr, c->px >> 16);
        } else if (lw || addr_class(addr) == AC_LW) {
            mem_write64(c, addr, c->px);
        } else {
            sharc_mem_write32(c, addr, (uint32_t)(c->px >> 32));
        }
        return;
    }
    if (lw || addr_class(addr) == AC_LW) {
        mem_write64(c, addr, val | ((uint64_t)val2 << 32));
        return;
    }
    if (addr_class(addr) == AC_SW) {
        sharc_mem_write16(c, addr, val);
        return;
    }
    core_write32(c, addr, val);
}

/* LW stores of a data register store the even/odd pair: (even, odd) = (low, high) word */
SH_FAST static void lw_pair(SharcCore *c, int code, uint32_t *lo, uint32_t *hi)
{
    if (lw_has_neighbour(code)) {
        *lo = sharc_get_ureg(c, code);          /* explicit register -> even word */
        *hi = sharc_get_ureg(c, code ^ 1);      /* its neighbour -> odd word */
    } else {
        *lo = sharc_get_ureg(c, code);
        *hi = 0;
    }
}

/*
 * A generic conditional ureg <-> memory move with SIMD. `addr` is the PEx address.
 * sv: store values sampled before the compute (sv_lo/sv_hi: LW pair). bc: broadcast load (k = 0).
 */
typedef struct {
    int code;
    bool write;      /* register -> memory */
    bool lw;
    uint32_t sv[2], sv_lo[2], sv_hi[2];
} MoveCtx;

SH_FAST static void move_sample(SharcCore *c, MoveCtx *mv)
{
    if (!mv->write) return;
    mv->sv[0] = sharc_get_ureg(c, mv->code);
    if (mv->lw) {
        lw_pair(c, mv->code, &mv->sv_lo[0], &mv->sv_hi[0]);
    }
    if (simd(c)) {
        int cc = ureg_comp(mv->code);
        if (cc >= 0) {
            mv->sv[1] = sharc_get_ureg(c, cc);
        }
    }
}

SH_FAST static void move_do(SharcCore *c, MoveCtx *mv, uint32_t addr, bool cx, bool cy, bool bcast)
{
    int cc = ureg_comp(mv->code);
    bool y = simd(c) && cc >= 0 && cy;
    if (mv->write) {
        bool lw = mv->lw || addr_class(addr) == AC_LW;
        if (lw && !mv->lw) {
            /* LW-space address without (LW): pair not sampled before the compute (rare) */
            lw_pair(c, mv->code, &mv->sv_lo[0], &mv->sv_hi[0]);
        }
        if (cx) ureg_store_val(c, mv->code, addr, mv->lw, lw ? mv->sv_lo[0] : mv->sv[0], mv->sv_hi[0]);
        if (y && !lw) ureg_store_val(c, cc, addr + simd_k(addr), false, mv->sv[1], mv->sv_hi[1]);
    } else {
        if (y && !mv->lw) {
            uint32_t ya = bcast ? addr : addr + simd_k(addr);
            uint32_t yv = core_read32(c, ya);
            if (cx) ureg_load(c, mv->code, addr, mv->lw);
            if (!(__builtin_expect(c->a23_dm, 0) && a23_kill(c, ya))) sharc_set_ureg(c, cc, yv);
        } else if (cx) {
            ureg_load(c, mv->code, addr, mv->lw);
        }
        if (!simd(c) && bcast && cx && (mv->code >> 4) == 0) {
            /* broadcast load also writes the complementary register in SISD? only in SIMD */
        }
    }
}

/* ======================================================================= */
/* compute units                                                            */
/* ======================================================================= */

typedef union { float f; uint32_t u; int32_t s; } FU;

static inline float u2f(uint32_t u) { FU x; x.u = u; return x.f; }
static inline uint32_t f2u(float f) { FU x; x.f = f; return x.u; }

/* a float input that needs no special handling: finite and not denormal (zero is fine) */
SH_FAST static inline bool f_plain_in(uint32_t u)
{
    uint32_t e = u & 0x7F800000;
    return e != 0x7F800000 && (e != 0 || (u & 0x7FFFFFFF) == 0);
}

/* denormal inputs are treated as zero */
SH_FAST static inline uint32_t fz_in(uint32_t u)
{
    if ((u & 0x7F800000) == 0) return u & 0x80000000;
    return u;
}

#define ALU_FLAGS (AS_AZ | AS_AV | AS_AN | AS_AC | AS_AS | AS_AI | AS_AF)
#define MUL_FLAGS (AS_MN | AS_MV | AS_MU | AS_MI)

typedef struct {
    SharcCore *c;
    int pe;
    uint32_t *R;
    uint32_t *astat;
    uint32_t *stky;
} PE;

/* Arithmetic exception interrupts (PGR table B-2, 3-42 / 3-43 tables 3-10 / 3-11): FIXI (ALU /
 * multiplier fixed-point overflow: AOS, MOS), FLTOI (float overflow: AVS, MVS), FLTUI (float
 * underflow: AUS, MUS), FLTII (float invalid: AIS, MIS), from either PE. A computation latches
 * the interrupt when it sets its sticky bit from 0 to 1: the sticky bit stays set and "ISRs must
 * clear their interrupt's corresponding sticky bit so the processor can detect a reoccurrence"
 * (PGR A-21). A program's own write to STKYx/y raises nothing. The IRPTL bit is latched at the
 * instruction that sets the sticky bit and taken at the next boundary like the core's other
 * interrupts (the hardware's extra cycle, PGR 3-42 "two cycles after", is not modelled). The test
 * is only on the paths that set a sticky bit (the exception paths), the edge itself is cold. */
SH_FAST static __attribute__((noinline, cold)) void stky_edge(SharcCore *c, uint32_t nb)
{
    if (nb & (ST_AOS | ST_MOS)) sharc_core_raise(c, SH_INT_FIXI);
    if (nb & (ST_AVS | ST_MVS)) sharc_core_raise(c, SH_INT_FLTOI);
    if (nb & (ST_AUS | ST_MUS)) sharc_core_raise(c, SH_INT_FLTUI);
    if (nb & (ST_AIS | ST_MIS)) sharc_core_raise(c, SH_INT_FLTII);
}

SH_FAST static inline __attribute__((always_inline)) void stky_set(PE *p, uint32_t b)
{
    if (__builtin_expect(!(*p->stky & b), 0)) stky_edge(p->c, b);
    *p->stky |= b;
}

SH_FAST static inline __attribute__((always_inline)) void alu_fix_flags(PE *p, uint32_t r, bool av, bool ac)
{
    uint32_t a = *p->astat & ~ALU_FLAGS;
    if (r == 0) a |= AS_AZ;
    if (r & 0x80000000) a |= AS_AN;
    if (av) { a |= AS_AV; stky_set(p, ST_AOS); }
    if (ac) a |= AS_AC;
    *p->astat = a;
}

SH_FAST static inline __attribute__((always_inline)) uint32_t alu_sat(PE *p, uint32_t r, bool av, uint32_t x)
{
    if (av && (p->c->mode1 & M1_ALUSAT)) {
        /* overflow direction from operand sign: result sign is wrong */
        return (r & 0x80000000) ? 0x7FFFFFFF : 0x80000000;
    }
    (void)x;
    return r;
}

SH_FAST static inline __attribute__((always_inline)) void cacc_shift(PE *p, bool gt)
{
    uint32_t a = *p->astat;
    uint32_t cacc = (a >> 24) & 0xFF;
    cacc = (cacc >> 1) | (gt ? 0x80 : 0);
    *p->astat = (a & 0x00FFFFFF) | (cacc << 24);
}

SH_FAST static inline __attribute__((always_inline)) uint32_t f_result(PE *p, float f, uint32_t extra_flags)
{
    uint32_t u = f2u(f);
    uint32_t a = *p->astat & ~ALU_FLAGS;
    a |= AS_AF | extra_flags;
    if ((u & 0x7F800000) == 0x7F800000) {
        if (u & 0x007FFFFF) {
            a |= AS_AI; stky_set(p, ST_AIS);
            u = 0xFFFFFFFF;
        } else {
            a |= AS_AV; stky_set(p, ST_AVS);
        }
    } else if ((u & 0x7F800000) == 0) {
        if (u & 0x007FFFFF) { stky_set(p, ST_AUS); }
        u &= 0x80000000;    /* flush denormals; zero keeps sign */
        a |= AS_AZ;
    }
    if ((u & 0x80000000) && u != 0xFFFFFFFF) a |= AS_AN;
    if ((u & 0x7FFFFFFF) == 0) { a |= AS_AZ; }
    *p->astat = a;
    return u;
}

/* any NaN input: result all ones, AI/AIS (PGR ch. 11, every two-operand float ALU op) */
SH_FAST static bool f_nan(uint32_t x)
{
    return (x & 0x7F800000) == 0x7F800000 && (x & 0x7FFFFF);
}

SH_FAST static inline __attribute__((always_inline)) bool f_nan_out(PE *p, uint32_t *rn, bool nan)
{
    if (!nan) return false;
    *p->astat = (*p->astat & ~ALU_FLAGS) | AS_AF | AS_AI;
    stky_set(p, ST_AIS);
    *rn = 0xFFFFFFFF;
    return true;
}

SH_FAST static inline __attribute__((always_inline)) bool f_invalid_in(PE *p, uint32_t x, uint32_t y)
{
    bool nan = ((x & 0x7F800000) == 0x7F800000 && (x & 0x7FFFFF)) ||
               ((y & 0x7F800000) == 0x7F800000 && (y & 0x7FFFFF));
    if (nan) {
        uint32_t a = (*p->astat & ~ALU_FLAGS) | AS_AF | AS_AI;
        *p->astat = a;
        stky_set(p, ST_AIS);
    }
    return nan;
}

SH_FAST static inline __attribute__((always_inline)) void alu_op_i(PE *p, int op, int rn, int rx, int ry, uint32_t X, uint32_t Y)
{
    SharcCore *c = p->c;
    uint32_t *R = p->R;
    uint32_t r;
    uint64_t t;
    bool av, ac;
    uint32_t cin = (*p->astat & AS_AC) ? 1 : 0;
    (void)rx; (void)ry;

    switch (op) {
    case 0x01: /* Rn = Rx + Ry */
        t = (uint64_t)X + Y; r = (uint32_t)t;
        av = (~(X ^ Y) & (X ^ r)) >> 31; ac = t >> 32;
        R[rn] = alu_sat(p, r, av, X); alu_fix_flags(p, R[rn], av, ac); return;
    case 0x02: /* Rn = Rx - Ry */
        t = (uint64_t)X + (uint32_t)~Y + 1; r = (uint32_t)t;
        av = ((X ^ Y) & (X ^ r)) >> 31; ac = t >> 32;
        R[rn] = alu_sat(p, r, av, X); alu_fix_flags(p, R[rn], av, ac); return;
    case 0x05: /* Rx + Ry + CI */
        t = (uint64_t)X + Y + cin; r = (uint32_t)t;
        av = (~(X ^ Y) & (X ^ r)) >> 31; ac = t >> 32;
        R[rn] = alu_sat(p, r, av, X); alu_fix_flags(p, R[rn], av, ac); return;
    case 0x06: /* Rx - Ry + CI - 1 */
        t = (uint64_t)X + (uint32_t)~Y + cin; r = (uint32_t)t;
        av = ((X ^ Y) & (X ^ r)) >> 31; ac = t >> 32;
        R[rn] = alu_sat(p, r, av, X); alu_fix_flags(p, R[rn], av, ac); return;
    case 0x09: /* (Rx + Ry)/2 */
        r = (uint32_t)(((int64_t)(int32_t)X + (int32_t)Y) >> 1);
        R[rn] = r; alu_fix_flags(p, r, false, false); return;
    case 0x0A: { /* COMP */
        int32_t a = X, b = Y;
        uint32_t f = *p->astat & ~ALU_FLAGS;
        if (a == b) f |= AS_AZ;
        if (a < b) f |= AS_AN;
        *p->astat = f;
        cacc_shift(p, a > b);
        return;
    }
    case 0x0B: { /* COMPU */
        uint32_t f = *p->astat & ~ALU_FLAGS;
        if (X == Y) f |= AS_AZ;
        if (X < Y) f |= AS_AN;
        *p->astat = f;
        cacc_shift(p, X > Y);
        return;
    }
    case 0x25: /* Rx + CI */
        t = (uint64_t)X + cin; r = t; av = (~X & r) >> 31; ac = t >> 32;
        R[rn] = alu_sat(p, r, av, X); alu_fix_flags(p, R[rn], av, ac); return;
    case 0x26: /* Rx + CI - 1 */
        t = (uint64_t)X + cin + 0xFFFFFFFFu; r = t; av = (X & ~r) >> 31; ac = t >> 32;
        R[rn] = alu_sat(p, r, av, X); alu_fix_flags(p, R[rn], av, ac); return;
    case 0x29: /* Rx + 1 */
        t = (uint64_t)X + 1; r = t; av = (~X & r) >> 31; ac = t >> 32;
        R[rn] = alu_sat(p, r, av, X); alu_fix_flags(p, R[rn], av, ac); return;
    case 0x2A: /* Rx - 1 */
        t = (uint64_t)X + 0xFFFFFFFFu; r = t; av = (X & ~r) >> 31; ac = t >> 32;
        R[rn] = alu_sat(p, r, av, X); alu_fix_flags(p, R[rn], av, ac); return;
    case 0x22: /* -Rx */
        r = -X; av = X == 0x80000000; ac = X == 0;
        R[rn] = alu_sat(p, r, av, X); alu_fix_flags(p, R[rn], av, ac); return;
    case 0x30: { /* ABS */
        bool neg = X >> 31;
        r = neg ? -X : X; av = X == 0x80000000;
        if (av && (c->mode1 & M1_ALUSAT)) r = 0x7FFFFFFF;
        R[rn] = r; alu_fix_flags(p, r, av, false);
        if (neg) *p->astat |= AS_AS;
        return;
    }
    case 0x21: R[rn] = X; alu_fix_flags(p, X, false, false); return;
    case 0x40: R[rn] = X & Y; alu_fix_flags(p, R[rn], false, false); return;
    case 0x41: R[rn] = X | Y; alu_fix_flags(p, R[rn], false, false); return;
    case 0x42: R[rn] = X ^ Y; alu_fix_flags(p, R[rn], false, false); return;
    case 0x43: R[rn] = ~X; alu_fix_flags(p, R[rn], false, false); return;
    case 0x61: r = (int32_t)X < (int32_t)Y ? X : Y; R[rn] = r; alu_fix_flags(p, r, false, false); return;
    case 0x62: r = (int32_t)X > (int32_t)Y ? X : Y; R[rn] = r; alu_fix_flags(p, r, false, false); return;
    case 0x63: { /* CLIP Rx BY Ry */
        int32_t a = X, b = Y;
        if (b < 0) b = -b;
        if (a > b) a = b; else if (a < -b) a = -b;
        R[rn] = a; alu_fix_flags(p, a, false, false); return;
    }
    }

    /* floating point ALU */
    if ((op == 0x81 || op == 0x82) && f_plain_in(X) && f_plain_in(Y)) {
        uint32_t u = f2u(op == 0x81 ? u2f(X) + u2f(Y) : u2f(X) - u2f(Y));
        uint32_t e = (u >> 23) & 0xFF;
        if (__builtin_expect(e != 0 && e != 0xFF, 1)) {
            *p->astat = (*p->astat & ~ALU_FLAGS) | AS_AF | ((u >> 31) ? AS_AN : 0);
            R[rn] = u;
            return;
        }
    }
    uint32_t fx = fz_in(X), fy = fz_in(Y);
    float a = u2f(fx), b = u2f(fy);
    switch (op) {
    case 0x81: if (f_invalid_in(p, fx, fy)) { R[rn] = 0xFFFFFFFF; return; } R[rn] = f_result(p, a + b, 0); return;
    case 0x82: if (f_invalid_in(p, fx, fy)) { R[rn] = 0xFFFFFFFF; return; } R[rn] = f_result(p, a - b, 0); return;
    case 0x91: if (f_nan_out(p, &R[rn], f_nan(fx) || f_nan(fy))) return;
               R[rn] = f_result(p, fabsf(a + b), 0); return;
    case 0x92: if (f_nan_out(p, &R[rn], f_nan(fx) || f_nan(fy))) return;
               R[rn] = f_result(p, fabsf(a - b), 0); return;
    case 0x89: if (f_nan_out(p, &R[rn], f_nan(fx) || f_nan(fy))) return;
               R[rn] = f_result(p, (a + b) * 0.5f, 0); return;
    case 0x8A: {
        uint32_t f = (*p->astat & ~ALU_FLAGS) | AS_AF;
        if (a == b) f |= AS_AZ;
        if (a < b) f |= AS_AN;
        if (isnan(a) || isnan(b)) { f |= AS_AI; stky_set(p, ST_AIS); }
        *p->astat = f;
        cacc_shift(p, a > b);
        return;
    }
    case 0xA2: if (f_nan_out(p, &R[rn], f_nan(fx))) return;
               R[rn] = f_result(p, -a, 0); return;
    case 0xB0: if (f_nan_out(p, &R[rn], f_nan(fx))) return;
               R[rn] = f_result(p, fabsf(a), (fx >> 31) ? AS_AS : 0); return;
    case 0xA1: if (f_nan_out(p, &R[rn], f_nan(fx))) return;
               R[rn] = f_result(p, a, 0); return;
    case 0xA5: if (f_nan_out(p, &R[rn], f_nan(fx))) return;
               R[rn] = f_result(p, a, 0); return; /* RND: 40 -> 32 bits (we keep 32) */
    case 0xBD: if (f_nan_out(p, &R[rn], f_nan(fx))) return;
               R[rn] = f_result(p, ldexpf(a, (int32_t)Y), 0);  /* SCALB Fx BY Ry */
               /* scaled below the denormal range (the host gives 0): an underflow too (PGR 11-34) */
               if (!(R[rn] & 0x7FFFFFFF) && (fx & 0x7FFFFFFF)) stky_set(p, ST_AUS);
               return;
    case 0xAD: { /* MANT */
        uint32_t m = ((fx & 0x7F800000) ? 0x800000 : 0) | (fx & 0x7FFFFF);
        r = m << 8;
        R[rn] = r; alu_fix_flags(p, r, false, false);
        *p->astat |= AS_AF;
        if (fx >> 31) *p->astat |= AS_AS;
        return;
    }
    case 0xC1: { /* LOGB (PGR 11-35): inf -> +inf / 0x7FFFFFFF (sat), zero -> -inf / 0x80000000 */
        int e = (fx >> 23) & 0xFF;
        bool sat = c->mode1 & M1_ALUSAT;
        if (f_nan_out(p, &R[rn], f_nan(fx))) return;
        if (e == 0) r = sat ? 0x80000000 : 0xFF800000;
        else if (e == 255) r = sat ? 0x7FFFFFFF : 0x7F800000;
        else r = e - 127;
        R[rn] = r;
        alu_fix_flags(p, r, e == 0 || e == 255, false);
        *p->astat |= AS_AF;
        if (e == 0 || e == 255) stky_set(p, ST_AVS);
        return;
    }
    case 0xC9: case 0xCD: case 0xD9: case 0xDD: { /* FIX / TRUNC [by Ry] (PGR 11-36) */
        /* FIX rounds to nearest, or toward -inf with MODE1.TRUNC; TRUNC always toward zero;
         * NaN -> all ones; overflow/inf -> 0x7FFFFFFF/0x80000000 with ALUSAT, all ones without */
        bool sat = c->mode1 & M1_ALUSAT;
        uint32_t f = (*p->astat & ~ALU_FLAGS) | AS_AF;
        if (f_nan(fx)) {
            R[rn] = 0xFFFFFFFF; *p->astat = f | AS_AI | AS_AN; stky_set(p, ST_AIS); return;
        }
        double v = a;
        if (op & 0x10) v = ldexp(v, (int32_t)Y);
        double d;
        if (op & 4) d = trunc(v);
        else if (c->mode1 & M1_TRUNC) d = floor(v);
        else d = nearbyint(v);
        bool ov = isinf(v) || d >= 2147483648.0 || d < -2147483648.0;
        if (ov) {
            r = sat ? (v < 0 ? 0x80000000 : 0x7FFFFFFF) : 0xFFFFFFFF;
            f |= AS_AV;
            stky_set(p, ST_AVS);
            if (!sat) { f |= AS_AI; stky_set(p, ST_AIS); }
        } else {
            r = (uint32_t)(int32_t)d;
            if (v != 0 && fabs(v) < 1.0) stky_set(p, ST_AUS);
        }
        if (r == 0) f |= AS_AZ;
        if (r >> 31) f |= AS_AN;
        *p->astat = f;
        R[rn] = r;
        return;
    }
    case 0xCA: R[rn] = f_result(p, (float)(int32_t)X, 0); return;            /* FLOAT Rx */
    case 0xDA: R[rn] = f_result(p, ldexpf((float)(int32_t)X, (int32_t)Y), 0); return;
    case 0xC4: { /* RECIPS: 8-bit seed from the ROM table (PGR 11-41) */
        uint32_t f = (*p->astat & ~ALU_FLAGS) | AS_AF;
        if (f_nan_out(p, &R[rn], f_nan(fx))) return;
        if ((fx & 0x7FFFFFFF) == 0) {
            R[rn] = (fx & 0x80000000) | 0x7F800000;
            *p->astat = f | AS_AV; stky_set(p, ST_AVS);
            return;
        }
        int e = (int)((fx >> 23) & 0xFF) - 127;
        int re = -e - 1;
        uint32_t m = sharc_recips_seed[(fx & 0x7FFFFF) >> 16];
        if (re > 125 || re < -126) { re = -127; m = 0; }
        r = (fx & 0x80000000) | ((uint32_t)((re + 127) & 0xFF) << 23) | m;
        if (fx >> 31) f |= AS_AN;
        if ((r & 0x7FFFFFFF) == 0) { f |= AS_AZ; stky_set(p, ST_AUS); }
        *p->astat = f;
        R[rn] = r;
        return;
    }
    case 0xC5: { /* RSQRTS: 4-bit seed (PGR 11-43) */
        uint32_t f = (*p->astat & ~ALU_FLAGS) | AS_AF;
        if (f_nan(fx) || fx > 0x80000000) {
            R[rn] = 0xFFFFFFFF; *p->astat = f | AS_AI; stky_set(p, ST_AIS); return;
        }
        if ((fx & 0x7FFFFFFF) == 0) {
            R[rn] = (fx & 0x80000000) | 0x7F800000;
            *p->astat = f | AS_AV | ((fx >> 31) ? AS_AN : 0); stky_set(p, ST_AVS);
            return;
        }
        if (fx == 0x7F800000) { R[rn] = 0; *p->astat = f | AS_AZ; return; }
        int e = (int)((fx >> 23) & 0xFF) - 127;
        int re = -(e >> 1) - 1;
        uint32_t m = sharc_rsqrts_seed[(fx & 0xFFFFFF) >> 17];
        r = ((uint32_t)((re + 127) & 0xFF) << 23) | m;
        *p->astat = f;
        R[rn] = r;
        return;
    }
    case 0xE0: if (f_nan_out(p, &R[rn], f_nan(fx) || f_nan(fy))) return;
               R[rn] = f_result(p, u2f((fx & 0x7FFFFFFF) | (fy & 0x80000000)), 0); return;
    case 0xE1: if (f_nan_out(p, &R[rn], f_nan(fx) || f_nan(fy))) return;
               R[rn] = f_result(p, a < b ? a : b, 0); return;
    case 0xE2: if (f_nan_out(p, &R[rn], f_nan(fx) || f_nan(fy))) return;
               R[rn] = f_result(p, a > b ? a : b, 0); return;
    case 0xE3: { if (f_nan_out(p, &R[rn], f_nan(fx) || f_nan(fy))) return;
                 float lim = fabsf(b); float v = a > lim ? lim : (a < -lim ? -lim : a);
                 R[rn] = f_result(p, v, 0); return; }
    }
    unimpl(c, op, "ALU op");
}

SH_FAST static void alu_op(PE *p, int op, int rn, int rx, int ry, uint32_t X, uint32_t Y)
{
    alu_op_i(p, op, rn, rx, ry, X, Y);
}

/* dual add/subtract: Ra = Rx + Ry, Rs = Rx - Ry */
SH_FAST static inline __attribute__((always_inline)) void alu_dual_i(PE *p, bool flt, int ra, int rs, uint32_t X, uint32_t Y)
{
    if (flt) {
        float a = u2f(fz_in(X)), b = u2f(fz_in(Y));
        uint32_t s1 = f_result(p, a + b, 0);
        uint32_t f1 = *p->astat;
        uint32_t s2 = f_result(p, a - b, 0);
        *p->astat |= f1 & (AS_AV | AS_AI | AS_AZ | AS_AN);   /* flags of either result */
        p->R[ra] = s1; p->R[rs] = s2;
    } else {
        uint64_t t = (uint64_t)X + Y; uint32_t r1 = t;
        bool av1 = (~(X ^ Y) & (X ^ r1)) >> 31, ac1 = t >> 32;
        uint64_t t2 = (uint64_t)X + (uint32_t)~Y + 1; uint32_t r2 = t2;
        bool av2 = ((X ^ Y) & (X ^ r2)) >> 31, ac2 = t2 >> 32;
        r1 = alu_sat(p, r1, av1, X); r2 = alu_sat(p, r2, av2, X);
        alu_fix_flags(p, r2, av1 || av2, ac1 || ac2);
        if (r1 == 0 || r2 == 0) *p->astat |= AS_AZ;
        if ((r1 | r2) >> 31) *p->astat |= AS_AN;
        p->R[ra] = r1; p->R[rs] = r2;
    }
}

SH_FAST static void alu_dual(PE *p, bool flt, int ra, int rs, uint32_t X, uint32_t Y)
{
    alu_dual_i(p, flt, ra, rs, X, Y);
}

/* ---- multiplier ---------------------------------------------------------- */

typedef __int128 i128;

SH_FAST static inline i128 mr_get(SharcCore *c, int pe, bool b)
{
    uint64_t lo = b ? c->mrb[pe] : c->mrf[pe];
    int16_t hi = (int16_t)(b ? c->mrb2[pe] : c->mrf2[pe]);
    return ((i128)hi << 64) | lo;
}

SH_FAST static inline void mr_set(SharcCore *c, int pe, bool b, i128 v)
{
    uint64_t lo = (uint64_t)v;
    uint16_t hi = (uint16_t)(uint64_t)(v >> 64);
    if (b) { c->mrb[pe] = lo; c->mrb2[pe] = hi; }
    else { c->mrf[pe] = lo; c->mrf2[pe] = hi; }
}

SH_FAST static inline __attribute__((always_inline)) void mul_flags(PE *p, bool neg, bool ov, bool un)
{
    uint32_t a = *p->astat & ~MUL_FLAGS;
    if (neg) a |= AS_MN;
    if (ov) { a |= AS_MV; stky_set(p, ST_MOS); }
    if (un) a |= AS_MU;                 /* MUS: no effect for fixed-point (PGR 11) */
    *p->astat = a;
}

/* MV / MU of a fixed-point result v (the full value, before it is placed): MV if it does not fit
 * the format of the inputs (fractional: MR1 = bits 63..32, integer: MR0), MU if a fractional
 * result is non-zero but below the MR1 LSB. The PGR quotes 33/32 upper bits for fractional
 * results; its own MU definition and the integer counts (49/48) give 17/16, used here. */
SH_FAST static void mul_ovun(i128 v, bool frac, bool sgn, bool *ov, bool *un)
{
    if (frac) {
        int64_t hi = (int64_t)(v >> 32);
        *ov = sgn ? hi != (int64_t)(int32_t)hi : ((uint64_t)hi > 0xFFFFFFFFull || v < 0);
        *un = ((uint32_t)v != 0) && (hi == 0 || (sgn && hi == -1));
    } else {
        *ov = sgn ? v != (i128)(int32_t)(uint32_t)v : (v < 0 || v > (i128)0xFFFFFFFFu);
        *un = false;
    }
}

/* result of an MR value read into a register: fractional -> MR1 (bits 63..32), integer -> MR0 */
SH_FAST static inline __attribute__((always_inline)) uint32_t mr_to_reg(PE *p, i128 v, bool frac, bool sgn, bool rnd)
{
    bool ov, un = false;
    uint32_t out;
    if (frac) {
        if (rnd) v += (i128)0x80000000;
        int64_t hi = (int64_t)(v >> 32);
        if (sgn) ov = hi != (int64_t)(int32_t)hi; else ov = (uint64_t)hi > 0xFFFFFFFFull || v < 0;
        out = (uint32_t)hi;
        un = ((uint32_t)v != 0) && (hi == 0 || hi == -1);
    } else {
        if (sgn) ov = v != (i128)(int32_t)(uint32_t)v; else ov = v < 0 || v > (i128)0xFFFFFFFFu;
        out = (uint32_t)v;
    }
    mul_flags(p, out >> 31, ov, un);
    return out;
}

SH_FAST static inline __attribute__((always_inline)) void mul_op_i(PE *p, int op, int rn, uint32_t X, uint32_t Y)
{
    SharcCore *c = p->c;
    int pe = p->pe;
    int hi2 = op >> 6;
    if (op == 0x30) { /* Fn = Fx * Fy */
        if (f_plain_in(X) && f_plain_in(Y)) {
            uint32_t u = f2u(u2f(X) * u2f(Y));
            uint32_t e = (u >> 23) & 0xFF;
            if (__builtin_expect(e != 0 && e != 0xFF, 1)) {
                *p->astat = (*p->astat & ~MUL_FLAGS) | ((u >> 31) ? AS_MN : 0);
                p->R[rn] = u;
                return;
            }
        }
        uint32_t fx = fz_in(X), fy = fz_in(Y);
        float r = u2f(fx) * u2f(fy);
        uint32_t u = f2u(r);
        uint32_t a = *p->astat & ~MUL_FLAGS;
        if ((u & 0x7F800000) == 0x7F800000) {
            if (u & 0x7FFFFF) { a |= AS_MI; stky_set(p, ST_MIS); u = 0xFFFFFFFF; }
            else { a |= AS_MV; stky_set(p, ST_MVS); }
        } else if ((u & 0x7F800000) == 0) {
            /* a denormal result, or one the host rounded to zero from non-zero inputs (the exact
             * product is below the normal range, flushed to zero; PGR 11-57 "Fn = Fx * Fy": "MU: set
             * if the unbiased exponent of the result is less than -126") */
            if ((u & 0x7FFFFF) || ((fx & 0x7FFFFFFF) && (fy & 0x7FFFFFFF))) { a |= AS_MU; stky_set(p, ST_MUS); }
            u &= 0x80000000;
        }
        if (u >> 31) a |= AS_MN;
        *p->astat = a;
        p->R[rn] = u;
        return;
    }
    if (hi2 == 0) {
        bool frac = BIT(op, 3), dstb = BIT(op, 1), dmr = BIT(op, 2);
        switch (op >> 4) {
        case 0: { /* SAT: 0000 f d d x */
            bool srcb = dstb;
            bool sgn = BIT(op, 0);
            i128 v = mr_get(c, pe, srcb);
            i128 r;
            if (frac) {
                i128 mx = sgn ? (((i128)1 << 63) - 1) : (((i128)1 << 64) - 1);
                i128 mn = sgn ? -((i128)1 << 63) : 0;
                r = v > mx ? mx : (v < mn ? mn : v);
            } else {
                i128 mx = sgn ? 0x7FFFFFFF : 0xFFFFFFFFll;
                i128 mn = sgn ? -(i128)0x80000000ll : 0;
                r = v > mx ? mx : (v < mn ? mn : v);
            }
            /* SAT: MV cleared, MU from the result (PGR 11, "Rn = SAT MRF") */
            bool ov_, un_;
            mul_ovun(r, frac, sgn, &ov_, &un_);
            if (dmr) {
                mr_set(c, pe, dstb, r);
                mul_flags(p, r < 0, false, un_);
            } else {
                p->R[rn] = frac ? (uint32_t)((uint64_t)r >> 32) : (uint32_t)r;
                mul_flags(p, p->R[rn] >> 31, false, un_);
            }
            return;
        }
        case 1:
            if (op == 0x14) { mr_set(c, pe, false, 0); mul_flags(p, false, false, false); return; }
            if (op == 0x16) { mr_set(c, pe, true, 0); mul_flags(p, false, false, false); return; }
            if (BIT(op, 3)) { /* RND 0001 1 d d x */
                i128 v = mr_get(c, pe, dstb);
                i128 r = (v + (i128)0x80000000) & ~(i128)0xFFFFFFFF;
                /* RND: MN, MV, MU from the result, MOS with MV (PGR 11, "Rn = RND MRF") */
                bool ov_, un_;
                mul_ovun(r, true, BIT(op, 0), &ov_, &un_);
                if (dmr) { mr_set(c, pe, dstb, r); mul_flags(p, r < 0, ov_, un_); }
                else { p->R[rn] = (uint32_t)(r >> 32); mul_flags(p, p->R[rn] >> 31, ov_, un_); }
                return;
            }
            break;
        }
        unimpl(c, op, "MUL op");
        return;
    }
    /* 01/10/11 yx f dd r */
    bool ys = BIT(op, 5), xs = BIT(op, 4), frac = BIT(op, 3), rnd = BIT(op, 0);
    int d = (op >> 1) & 3;
    i128 xv = xs ? (i128)(int32_t)X : (i128)X;
    i128 yv = ys ? (i128)(int32_t)Y : (i128)Y;
    i128 prod = xv * yv;
    /* fractional: 1.31 x 1.31 = 2.62 needs the left shift to 1.63; 0.32 x 1.31 (mixed) and
     * 0.32 x 0.32 already have one or no sign bit (the program relies on USF: x/240 at 0x12af3b) */
    if (frac && xs && ys) prod <<= 1;
    i128 res;
    bool tob;
    if (hi2 == 1) {
        if (d == 0) { /* Rn = Rx*Ry */
            p->R[rn] = mr_to_reg(p, prod, frac, xs || ys, rnd);
            return;
        }
        tob = d == 3;
        res = prod;
    } else {
        bool srcb = (d & 1);
        i128 acc = mr_get(c, pe, srcb);
        res = hi2 == 2 ? acc + prod : acc - prod;
        if (d < 2) { /* Rn = MRx +/- */
            p->R[rn] = mr_to_reg(p, res, frac, xs || ys, rnd);
            return;
        }
        tob = d == 3;
    }
    if (rnd && frac) res = (res + (i128)0x80000000) & ~(i128)0xFFFFFFFF;
    /* wrap to 80 bits */
    res = (res << 48) >> 48;
    mr_set(c, pe, tob, res);
    {
        /* an MR destination gets the same MV / MU as an Rn one (PGR 11: from the result) */
        bool ov_, un_;
        mul_ovun(res, frac, xs || ys, &ov_, &un_);
        mul_flags(p, res < 0, ov_, un_);
    }
}

SH_FAST static void mul_op(PE *p, int op, int rn, uint32_t X, uint32_t Y)
{
    mul_op_i(p, op, rn, X, Y);
}

/* ---- shifter --------------------------------------------------------------- */

SH_FAST static inline __attribute__((always_inline)) void sh_flags(PE *p, uint32_t r, bool sv, bool ss)
{
    uint32_t a = *p->astat & ~(AS_SV | AS_SZ | AS_SS);
    if (r == 0) a |= AS_SZ;
    if (sv) a |= AS_SV;
    if (ss) a |= AS_SS;
    *p->astat = a;
}

SH_FAST static inline __attribute__((always_inline)) void shift_op_i(PE *p, int op6, int rn, uint32_t X, uint32_t Y, bool imm)
{
    SharcCore *c = p->c;
    uint32_t *R = p->R;
    /* PGR 11-58..: shift counts and bit positions are the 32-bit two's-complement value of Ry,
     * or the 8-bit immediate (signed for shifts/rotates, 0..255 for bit positions) */
    int32_t sh = imm ? (int8_t)(Y & 0xFF) : (int32_t)Y;
    int bit = Y & 0x3F, len = (Y >> 6) & 0x3F;
    uint32_t r;
    bool sv = false;
    switch (op6) {
    case 0x00: case 0x08: /* [Rn OR] LSHIFT; SV = shifted left by more than 0 */
        if (sh >= 0) { r = sh >= 32 ? 0 : X << sh; sv = sh > 0; }
        else r = sh <= -32 ? 0 : X >> -sh;
        if (op6 == 0x08) r |= R[rn];
        R[rn] = r; sh_flags(p, r, sv, false); return;
    case 0x01: case 0x09: /* [Rn OR] ASHIFT */
        if (sh >= 0) { r = sh >= 32 ? 0 : X << sh; sv = sh > 0; }
        else r = sh <= -32 ? (uint32_t)((int32_t)X >> 31) : (uint32_t)((int32_t)X >> -sh);
        if (op6 == 0x09) r |= R[rn];
        R[rn] = r; sh_flags(p, r, sv, false); return;
    case 0x02: { /* ROT */
        int s = (int)((uint32_t)sh & 31);      /* rotate modulo 32, negative = right */
        r = s ? (X << s) | (X >> (32 - s)) : X;
        R[rn] = r; sh_flags(p, r, false, false); return;
    }
    case 0x30: case 0x31: case 0x32: case 0x33: { /* BSET BCLR BTGL BTST */
        int32_t b = imm ? (int32_t)(Y & 0xFF) : (int32_t)Y;
        if (b < 0 || b >= 32) { sh_flags(p, op6 == 0x33 ? 0 : X, true, false); if (op6 != 0x33) R[rn] = X; else *p->astat |= AS_SZ; return; }
        uint32_t m = 1u << b;
        if (op6 == 0x30) r = X | m;
        else if (op6 == 0x31) r = X & ~m;
        else if (op6 == 0x32) r = X ^ m;
        else { sh_flags(p, X & m, false, false); return; }
        R[rn] = r; sh_flags(p, r, false, false); return;
    }
    case 0x10: case 0x12: { /* FEXT [SE] */
        sv = bit + len > 32;               /* PGR: field past the left edge, also for len 0 */
        if (len == 0) { r = 0; }
        else {
            uint64_t v = (uint64_t)X >> (bit >= 32 ? 32 : bit);
            if (bit >= 32) v = 0;
            uint64_t m = len >= 64 ? ~0ull : ((1ull << len) - 1);
            v &= m;
            if (op6 == 0x12 && len < 32 && (v >> (len - 1)) & 1) v |= ~m;
            r = (uint32_t)v;
            sv = bit + len > 32;
        }
        R[rn] = r; sh_flags(p, r, sv, false); return;
    }
    case 0x11: case 0x13: case 0x19: case 0x1B: { /* [Rn OR] FDEP [SE] */
        uint64_t m = len >= 32 ? 0xFFFFFFFFull : ((1ull << len) - 1);
        uint64_t f = X & m;
        if ((op6 & 2) && len && len < 32 && ((f >> (len - 1)) & 1)) f |= ~m & 0xFFFFFFFFull;
        uint64_t v = bit >= 32 ? 0 : (f << bit);
        uint64_t mm = bit >= 32 ? 0 : (((op6 & 2) ? 0xFFFFFFFFull : m) << bit);
        sv = bit + len > 32;
        (void)mm;
        if (op6 & 8) r = R[rn] | (uint32_t)v;
        else r = (uint32_t)v;
        R[rn] = r; sh_flags(p, r, sv, false); return;
    }
    case 0x20: case 0x21: { /* EXP / EXP (EX) */
        int32_t s = X;
        int n = 0;
        if (s < 0) { uint32_t t = ~X; while (n < 32 && !(t & 0x80000000)) { t <<= 1; n++; } }
        else { uint32_t t = X; while (n < 32 && !(t & 0x80000000)) { t <<= 1; n++; } }
        r = (uint32_t)(-(n - 1));
        if (n == 32) r = (uint32_t)-31;
        R[rn] = r; sh_flags(p, r, false, X >> 31); return;
    }
    case 0x22: { int n = 0; uint32_t t = X; while (n < 32 && !(t & 0x80000000)) { t <<= 1; n++; }
                 R[rn] = n; sh_flags(p, n, n == 32, false); return; }
    case 0x23: { int n = 0; uint32_t t = X; while (n < 32 && (t & 0x80000000)) { t <<= 1; n++; }
                 R[rn] = n; sh_flags(p, n, n == 32, false); return; }
    case 0x24: { /* FPACK: 32-bit float -> 16-bit float in bits 15..0 */
        uint32_t s = X >> 31; int e = ((X >> 23) & 0xFF) - 127; uint32_t m = X & 0x7FFFFF;
        uint32_t out;
        if (((X >> 23) & 0xFF) == 0) out = s << 15;
        else if (e > 15) { out = (s << 15) | 0x7FFF; sv = true; }
        else if (e >= -14) out = (s << 15) | ((uint32_t)(e + 15) << 11) | (m >> 12);
        else if (e >= -25) out = (s << 15) | ((0x800000 | m) >> (12 + (-14 - e) + 1));
        else out = s << 15;
        R[rn] = out; sh_flags(p, out, sv, false); return;
    }
    case 0x25: { /* FUNPACK */
        uint32_t s = (X >> 15) & 1, e = (X >> 11) & 0xF, m = X & 0x7FF;
        uint32_t out;
        if (e == 0) { if (m == 0) out = s << 31;
                      else { int ee = -14; while (!(m & 0x800)) { m <<= 1; ee--; } m &= 0x7FF; ee++;
                             out = (s << 31) | ((uint32_t)(ee - 1 + 127) << 23) | (m << 12); } }
        else out = (s << 31) | ((e - 15 + 127) << 23) | (m << 12);
        R[rn] = out; sh_flags(p, out, false, false); return;
    }
    case 0x1F: { /* BFFWRP = Rn | data7 */
        int v = Y & 0x7F;
        c->bff_wp = v > 64 ? 64 : v;
        return;
    }
    case 0x1C: /* Rn = BFFWRP */
        R[rn] = c->bff_wp; sh_flags(p, c->bff_wp, false, false); return;
    case 0x1D: { /* BITDEP Rx BY Ry|<bitlen12>: append len bits of Rx into the FIFO */
        int l = Y & 0x3F; if (l > 32) l = 32;
        uint64_t f = ((uint64_t)c->bitfifo_hi << 32) | c->bitfifo;
        uint64_t bits = l ? (X & (l == 32 ? 0xFFFFFFFFu : ((1u << l) - 1))) : 0;
        int wp = c->bff_wp;
        if (wp + l > 64) { sv = true; }
        else if (l) f |= bits << (64 - wp - l);
        c->bff_wp = wp + l > 64 ? 64 : wp + l;
        c->bitfifo = f; c->bitfifo_hi = f >> 32;
        sh_flags(p, 1, sv, false); return;
    }
    case 0x14: case 0x16: { /* BITEXT Rx|<bitlen12> [(NU)] */
        int l = Y & 0x3F; if (l > 32) l = 32;
        uint64_t f = ((uint64_t)c->bitfifo_hi << 32) | c->bitfifo;
        uint32_t out = l ? (uint32_t)(f >> (64 - l)) : 0;
        if (op6 == 0x14) {
            f = l >= 64 ? 0 : f << l;
            c->bff_wp = c->bff_wp > l ? c->bff_wp - l : 0;
        }
        c->bitfifo = f; c->bitfifo_hi = f >> 32;
        R[rn] = out; sh_flags(p, out, false, false); return;
    }
    }
    unimpl(c, op6, "SHIFT op");
}

SH_FAST static void shift_op(PE *p, int op6, int rn, uint32_t X, uint32_t Y, bool imm)
{
    shift_op_i(p, op6, rn, X, Y, imm);
}

/* ---- compute units for register-cached translated blocks --------------------------------
 * Integer ALU / shifter / fixed-point multiplier ops are inlined whole (the opcode is a constant
 * there); float ops inline only their common case (plain inputs, normal result) and hand the
 * rest to the out-of-line unit through a value-passing cold call, so the exact same code decides
 * every special case and the block's locals never have their address taken. */
#ifndef RC_FAST
#define RC_FAST 1       /* 0: every float op of a register-cached block through the cold call */
#endif
typedef struct { uint32_t r, r2, astat, stky; } PEOut;

SH_FAST static __attribute__((noinline, cold)) PEOut alu_op_cold(SharcCore *c, int pe, int op, int rn, int rx,
                                                        int ry, uint32_t X, uint32_t Y, uint32_t rnv,
                                                        uint32_t as, uint32_t st)
{
    uint32_t R[16] = { 0 };
    R[rn] = rnv;
    PE p = { c, pe, R, &as, &st };
    alu_op(&p, op, rn, rx, ry, X, Y);
    return (PEOut){ R[rn], 0, as, st };
}

SH_FAST static __attribute__((noinline, cold)) PEOut mul_op_cold(SharcCore *c, int pe, int op, int rn, uint32_t X,
                                                        uint32_t Y, uint32_t rnv, uint32_t as, uint32_t st)
{
    uint32_t R[16] = { 0 };
    R[rn] = rnv;
    PE p = { c, pe, R, &as, &st };
    mul_op(&p, op, rn, X, Y);
    return (PEOut){ R[rn], 0, as, st };
}

SH_FAST static __attribute__((noinline, cold)) PEOut alu_dual_cold(SharcCore *c, int pe, bool flt, int ra, int rs,
                                                          uint32_t X, uint32_t Y, uint32_t rav, uint32_t rsv,
                                                          uint32_t as, uint32_t st)
{
    uint32_t R[16] = { 0 };
    R[ra] = rav; R[rs] = rsv;
    PE p = { c, pe, R, &as, &st };
    alu_dual(&p, flt, ra, rs, X, Y);
    return (PEOut){ R[ra], R[rs], as, st };
}

SH_FAST static inline __attribute__((always_inline)) void alu_op_v(PE *p, int op, int rn, int rx, int ry,
                                                           uint32_t X, uint32_t Y)
{
    if (op != 0x81 && op != 0x82) { alu_op_i(p, op, rn, rx, ry, X, Y); return; }   /* only add / subtract split */
    if ((op == 0x81 || op == 0x82) && RC_FAST && f_plain_in(X) && f_plain_in(Y)) {
        uint32_t u = f2u(op == 0x81 ? u2f(X) + u2f(Y) : u2f(X) - u2f(Y));
        /* the same predicate as the inputs' (f_plain_in): a result checked here and used as an input
         * of a later template is not tested again (the compiler folds the repeated test) */
        /* normal or zero result (f_result: no sticky flag, AZ for +-0) */
        if (__builtin_expect(f_plain_in(u), 1)) {
            *p->astat = (*p->astat & ~ALU_FLAGS) | AS_AF | ((u >> 31) ? AS_AN : 0) |
                        ((u & 0x7FFFFFFF) ? 0 : AS_AZ);
            p->R[rn] = u;
            return;
        }
    }
    PEOut o = alu_op_cold(p->c, p->pe, op, rn, rx, ry, X, Y, p->R[rn], *p->astat, *p->stky);
    p->R[rn] = o.r; *p->astat = o.astat; *p->stky = o.stky;
}

SH_FAST static inline __attribute__((always_inline)) void mul_op_v(PE *p, int op, int rn, uint32_t X, uint32_t Y)
{
    if (op != 0x30) { mul_op_i(p, op, rn, X, Y); return; }
    if (RC_FAST && f_plain_in(X) && f_plain_in(Y)) {
        uint32_t u = f2u(u2f(X) * u2f(Y));
        /* normal, or +-0 from a zero input (a zero from two non-zero inputs underflowed: MU) */
        if (__builtin_expect(f_plain_in(u), 1) &&
            ((u & 0x7F800000) || !(X & 0x7FFFFFFF) || !(Y & 0x7FFFFFFF))) {
            *p->astat = (*p->astat & ~MUL_FLAGS) | ((u >> 31) ? AS_MN : 0);
            p->R[rn] = u;
            return;
        }
    }
    PEOut o = mul_op_cold(p->c, p->pe, op, rn, X, Y, p->R[rn], *p->astat, *p->stky);
    p->R[rn] = o.r; *p->astat = o.astat; *p->stky = o.stky;
}

SH_FAST static inline __attribute__((always_inline)) void alu_dual_v(PE *p, bool flt, int ra, int rs, uint32_t X,
                                                             uint32_t Y)
{
    if (!flt) { alu_dual_i(p, flt, ra, rs, X, Y); return; }
    if (RC_FAST && f_plain_in(X) && f_plain_in(Y)) {
        uint32_t u1 = f2u(u2f(X) + u2f(Y)), u2 = f2u(u2f(X) - u2f(Y));
        if (__builtin_expect(f_plain_in(u1) && f_plain_in(u2), 1)) {
            /* both results normal or zero: AF, AN / AZ from either (f_result twice, merged) */
            *p->astat = (*p->astat & ~ALU_FLAGS) | AS_AF | (((u1 | u2) >> 31) ? AS_AN : 0) |
                        ((u1 & 0x7FFFFFFF) && (u2 & 0x7FFFFFFF) ? 0 : AS_AZ);
            p->R[ra] = u1; p->R[rs] = u2;
            return;
        }
    }
    PEOut o = alu_dual_cold(p->c, p->pe, flt, ra, rs, X, Y, p->R[ra], p->R[rs], *p->astat, *p->stky);
    p->R[ra] = o.r; p->R[rs] = o.r2; *p->astat = o.astat; *p->stky = o.stky;
}

/* ---- compute field dispatch ------------------------------------------------ */

/* one compute field on a processing element; the PE's register file and ASTAT / STKY words can
 * be locals (register-cached translated blocks), the MR registers stay in the core */
SH_FAST static inline __attribute__((always_inline)) void compute_pe_p(const PE *pp, uint32_t cf, bool inl)
{
    SharcCore *c = pp->c;
    int pe = pp->pe;
    PE p = *pp;
    uint32_t *R = pp->R;
    if (cf & 0x400000) {
        int multiop = (cf >> 16) & 0x3F;
        int fm = (cf >> 12) & 15, fa = (cf >> 8) & 15;
        int fxm = (cf >> 6) & 3, fym = ((cf >> 4) & 3) + 4;
        int fxa = ((cf >> 2) & 3) + 8, fya = (cf & 3) + 12;
        uint32_t Xm = R[fxm], Ym = R[fym], Xa = R[fxa], Ya = R[fya];
        if (multiop == 0x00 || multiop == 0x01) {
            /* MR <-> Rn: bits 15..12 MR reg (0..2 F, 4..6 B), bits 11..8 Rn */
            int ai = (cf >> 12) & 15, rk = (cf >> 8) & 15;
            bool b = ai & 4;
            i128 v = mr_get(c, pe, b);
            int part = ai & 3;
            *p.astat &= ~MUL_FLAGS;     /* MR <-> Rn transfers clear MN, MV, MU, MI (PGR table 3-5) */
            if (multiop == 0x00) { /* Rn = MRxx */
                if (part == 0) R[rk] = (uint32_t)v;
                else if (part == 1) R[rk] = (uint32_t)(v >> 32);
                else R[rk] = (uint32_t)(int32_t)(int16_t)(uint16_t)(uint64_t)(v >> 64);
            } else {
                uint64_t lo = b ? c->mrb[pe] : c->mrf[pe];
                uint16_t hi = b ? c->mrb2[pe] : c->mrf2[pe];
                if (part == 0) lo = (lo & 0xFFFFFFFF00000000ull) | R[rk];
                else if (part == 1) lo = (lo & 0xFFFFFFFFull) | ((uint64_t)R[rk] << 32);
                else hi = R[rk];
                if (b) { c->mrb[pe] = lo; c->mrb2[pe] = hi; } else { c->mrf[pe] = lo; c->mrf2[pe] = hi; }
            }
            return;
        }
        if (multiop >= 0x20) {
            int fs = (cf >> 16) & 15;
            bool flt = multiop >= 0x30;
            if (flt) (inl ? mul_op_v(&p, 0x30, fm, Xm, Ym) : mul_op(&p, 0x30, fm, Xm, Ym));
            else (inl ? mul_op_v(&p, 0x79 /* Rm = Rxm*Rym (SSFR) */, fm, Xm, Ym) : mul_op(&p, 0x79 /* Rm = Rxm*Rym (SSFR) */, fm, Xm, Ym));
            (inl ? alu_dual_v(&p, flt, fa, fs, Xa, Ya) : alu_dual(&p, flt, fa, fs, Xa, Ya));
            return;
        }
        /* multiplier part */
        int aluop;
        switch (multiop & 3) {
        case 0: aluop = 0x01; break;   /* + */
        case 1: aluop = 0x02; break;   /* - */
        case 2: aluop = 0x09; break;   /* avg */
        default: aluop = -1; break;
        }
        if (multiop >= 0x18) {
            /* float multiply + ALU */
            (inl ? mul_op_v(&p, 0x30, fm, Xm, Ym) : mul_op(&p, 0x30, fm, Xm, Ym));
            switch (multiop) {
            case 0x18: (inl ? alu_op_v(&p, 0x81, fa, 0, 0, Xa, Ya) : alu_op(&p, 0x81, fa, 0, 0, Xa, Ya)); break;
            case 0x19: (inl ? alu_op_v(&p, 0x82, fa, 0, 0, Xa, Ya) : alu_op(&p, 0x82, fa, 0, 0, Xa, Ya)); break;
            case 0x1A: (inl ? alu_op_v(&p, 0xDA, fa, 0, 0, Xa, Ya) : alu_op(&p, 0xDA, fa, 0, 0, Xa, Ya)); break;
            case 0x1B: (inl ? alu_op_v(&p, 0xD9, fa, 0, 0, Xa, Ya) : alu_op(&p, 0xD9, fa, 0, 0, Xa, Ya)); break;
            case 0x1C: (inl ? alu_op_v(&p, 0x89, fa, 0, 0, Xa, Ya) : alu_op(&p, 0x89, fa, 0, 0, Xa, Ya)); break;
            case 0x1D: (inl ? alu_op_v(&p, 0xB0, fa, 0, 0, Xa, Ya) : alu_op(&p, 0xB0, fa, 0, 0, Xa, Ya)); break;
            case 0x1E: (inl ? alu_op_v(&p, 0xE2, fa, 0, 0, Xa, Ya) : alu_op(&p, 0xE2, fa, 0, 0, Xa, Ya)); break;
            case 0x1F: (inl ? alu_op_v(&p, 0xE1, fa, 0, 0, Xa, Ya) : alu_op(&p, 0xE1, fa, 0, 0, Xa, Ya)); break;
            }
            return;
        }
        if (aluop < 0) { unimpl(c, cf, "multifunction"); return; }
        switch (multiop >> 2) {
        case 1: (inl ? mul_op_v(&p, 0x79, fm, Xm, Ym) : mul_op(&p, 0x79, fm, Xm, Ym)); break;   /* Rm = Rxm*Rym (SSFR) */
        case 2: (inl ? mul_op_v(&p, 0xBC, fm, Xm, Ym) : mul_op(&p, 0xBC, fm, Xm, Ym)); break;   /* MRF = MRF + (SSF) */
        case 3: (inl ? mul_op_v(&p, 0xB9, fm, Xm, Ym) : mul_op(&p, 0xB9, fm, Xm, Ym)); break;   /* Rm = MRF + (SSFR) */
        case 4: (inl ? mul_op_v(&p, 0xFC, fm, Xm, Ym) : mul_op(&p, 0xFC, fm, Xm, Ym)); break;   /* MRF = MRF - (SSF) */
        case 5: (inl ? mul_op_v(&p, 0xF9, fm, Xm, Ym) : mul_op(&p, 0xF9, fm, Xm, Ym)); break;   /* Rm = MRF - (SSFR) */
        default: unimpl(c, cf, "multifunction"); return;
        }
        (inl ? alu_op_v(&p, aluop, fa, 0, 0, Xa, Ya) : alu_op(&p, aluop, fa, 0, 0, Xa, Ya));
        return;
    }
    int cu = (cf >> 20) & 3;
    int op = (cf >> 12) & 0xFF;
    int rn = (cf >> 8) & 15, rx = (cf >> 4) & 15, ry = cf & 15;
    switch (cu) {
    case 0:
        (inl ? alu_op_v(&p, op, rn, rx, ry, R[rx], R[ry]) : alu_op(&p, op, rn, rx, ry, R[rx], R[ry]));
        return;
    case 1:
        (inl ? mul_op_v(&p, op, rn, R[rx], R[ry]) : mul_op(&p, op, rn, R[rx], R[ry]));
        return;
    case 2:
        (inl ? shift_op_i(&p, op >> 2, rn, R[rx], R[ry], false) : shift_op(&p, op >> 2, rn, R[rx], R[ry], false));
        return;
    default:
        return; /* CU = 11: VISA "no compute" marker */
    }
}

SH_FAST static void compute_pe(SharcCore *c, int pe, uint32_t cf)
{
    PE p = { c, pe, c->r[pe], &c->astat[pe], &c->stky[pe] };
    compute_pe_p(&p, cf, false);
}

/* dual add/sub single function has Rs in bits 15..12 and Ra in 11..8: fix dispatch above */
SH_FAST static void compute_dispatch(SharcCore *c, uint32_t cf, bool cx, bool cy)
{
    if (cf == 0) return;
    if (!(cf & 0x400000) && ((cf >> 20) & 3) == 0) {
        int hi = (cf >> 16) & 0xF;
        int op = (cf >> 12) & 0xFF;
        if (hi == 7 || hi == 15) {
            /* dual add/sub: 0 00 x111 Rs Ra Rx Ry with bit 19 = float */
            bool flt = BIT(cf, 19);
            int rs = (cf >> 12) & 15, ra = (cf >> 8) & 15, rx = (cf >> 4) & 15, ry = cf & 15;
            for (int pe = 0; pe < 2; pe++) {
                if (pe == 0 ? !cx : !(cy && simd(c))) continue;
                PE p = { c, pe, c->r[pe], &c->astat[pe], &c->stky[pe] };
                alu_dual(&p, flt, ra, rs, c->r[pe][rx], c->r[pe][ry]);
            }
            (void)op;
            return;
        }
    }
    if (cx) compute_pe(c, 0, cf);
    if (cy && simd(c)) compute_pe(c, 1, cf);
}

/* Type 6 shift immediate */
SH_FAST static void shift_imm(SharcCore *c, uint64_t op, bool cx, bool cy)
{
    uint32_t data = ((op >> 8) & 0xFF) | (((op >> 27) & 0xF) << 8);
    int sop = (op >> 16) & 0x3F;
    int rn = (op >> 4) & 15, rx = op & 15;
    uint32_t Y;
    if ((sop >= 0x10 && sop <= 0x1B) || sop == 0x1D || sop == 0x14 || sop == 0x16) {
        Y = data;                    /* bit6:len6 or bitlen12 */
    } else {
        Y = data & 0xFF;             /* data8 (signed shifts) */
    }
    for (int pe = 0; pe < 2; pe++) {
        if (pe == 0 ? !cx : !(cy && simd(c))) continue;
        PE p = { c, pe, c->r[pe], &c->astat[pe], &c->stky[pe] };
        shift_op(&p, sop, rn, c->r[pe][rx], Y, true);
    }
}

/* VISA type 2c short compute -> 23-bit compute field */
SH_FAST static uint32_t short_compute(uint32_t sc)
{
    int op = (sc >> 8) & 15, n = (sc >> 4) & 15, x = sc & 15;
    uint32_t aop, cu = 0;
    uint32_t rn = n, rx = n, ry = x;
    switch (op) {
    case 0x0: aop = 0x01; break;
    case 0x1: aop = 0x02; break;
    case 0x2: aop = 0x21; rx = x; break;
    case 0x3: aop = 0x0A; break;
    case 0x4: aop = 0x43; rx = x; break;
    case 0x5: aop = 0x29; rx = x; break;
    case 0x6: aop = 0x2A; rx = x; break;
    case 0x7: aop = 0x70; cu = 1; break;   /* Rn = Rn * Rx (SSI) */
    case 0x8: aop = 0x81; break;
    case 0x9: aop = 0x82; break;
    case 0xA: aop = 0xCA; rx = x; break;
    case 0xB: aop = 0x8A; break;
    case 0xC: aop = 0x40; break;
    case 0xD: aop = 0x41; break;
    case 0xE: aop = 0x42; break;
    default:  aop = 0x30; cu = 1; break;   /* Fn = Fn * Fx */
    }
    return (cu << 20) | (aop << 12) | (rn << 8) | (rx << 4) | ry;
}

/* ======================================================================= */
/* sequencer helpers                                                        */
/* ======================================================================= */

SH_FAST static SH_AI_BR void do_branch(SharcCore *c, uint32_t target, bool delayed, bool call, bool la, bool ci)
{
    if (la && c->lsp) {
        pop_loop(c);
        pop_pc(c);
    }
    if (ci) {
        /* clear the current interrupt's IMASKP bit and pop status if it was pushed */
        uint64_t ptr = int_ptr_bits(c);
        for (int n = 0; n < SH_NUM_INT; n++) {
            if (ptr & (1ull << n)) {
                int_set(c, 2, n, false);
                if (c->int_pushed_sts[n]) { c->int_pushed_sts[n] = 0; if (!delayed) pop_sts(c); }   /* 15000002 */
                break;
            }
        }
    }
    if (delayed) {
        uint32_t s1 = c->npc;
        uint32_t s2 = next_insn(c, s1);
        uint32_t ret = next_insn(c, s2);
        if (call) push_pc(c, ret);
        c->db_target = target;
        c->db_slots = 2;
    } else {
        if (call) push_pc(c, c->npc);
        c->npc = target;
        c->cycles += 2;
    }
}

/* Anomaly 15000002 (all revisions, NR004019I p.3): RTI (DB) and JUMP (CI) (DB) leaving an IRQx or
 * core timer ISR (the only interrupts that push ASTATx, ASTATy and MODE1, ibid.) may fail to pop
 * the status stack. The anomaly list does not say what is left; the model takes one fixed outcome:
 * the pop does not happen, so ASTATx / ASTATy / MODE1 keep the ISR's values and the entry stays on
 * the status stack (SSEM clear; repeated, it overflows: SSOV / SOVFI). Without (DB) the pop works. */
SH_FAST static void do_rti(SharcCore *c, bool delayed)
{
    uint32_t t = pop_pc(c);
    uint64_t ptr = int_ptr_bits(c);
    for (int n = 0; n < SH_NUM_INT; n++) {
        if (ptr & (1ull << n)) {
            int_set(c, 2, n, false);
            if (c->int_pushed_sts[n]) { c->int_pushed_sts[n] = 0; if (!delayed) pop_sts(c); }
            break;
        }
    }
    if (delayed) { c->db_target = t; c->db_slots = 2; }
    else { c->npc = t; c->cycles += 2; }
}

/* ======================================================================= */
/* instruction execution                                                    */
/* ======================================================================= */

static int32_t m_val(SharcCore *c, int idx) { return (int32_t)c->m[idx]; }
static void dag_latch(SharcCore *c, int id, uint32_t v);
static void a23_arm(SharcCore *c, uint32_t slot);

SH_FAST static void exec(SharcCore *c, uint64_t op, int len, bool visa)
{
    uint32_t top3 = (op >> 45) & 7;
    uint32_t cf = op & 0x7FFFFF;
    bool nocomp = visa && ((op >> 16) & 0x7F) == 0x3F && len == 2;
    if (nocomp) cf = 0;

    switch (top3) {
    case 1: { /* Type 1: compute, DM(Ia,Mb) <-> dreg, PM(Ic,Md) <-> dreg */
        int dmd = BIT(op, 44), dmi = BITS(op, 43, 41), dmm = BITS(op, 40, 38), pmd = BIT(op, 37);
        int dmr = BITS(op, 36, 33), pmi = BITS(op, 32, 30) + 8, pmm = BITS(op, 29, 27) + 8;
        int pmr = BITS(op, 26, 23);
        MoveCtx dm = { dmr, (bool)dmd, false, {0}, {0}, {0} };
        MoveCtx pm = { pmr, (bool)pmd, false, {0}, {0}, {0} };
        move_sample(c, &dm);
        move_sample(c, &pm);
        compute_dispatch(c, cf, true, true);
        uint32_t da = dag_post(c, dmi, m_val(c, dmm));
        uint32_t pa = dag_post(c, pmi, m_val(c, pmm));
        move_do(c, &dm, da, true, true, dmi == 1 && (c->mode1 & M1_BDCST1));
        move_do(c, &pm, pa, true, true, pmi == 9 && (c->mode1 & M1_BDCST9));
        return;
    }
    case 2: { /* Type 3: cond compute, ureg <-> DM|PM (Ia,Mb) / (Mb,Ia) */
        int u = BIT(op, 44), ii = BITS(op, 43, 41), mm = BITS(op, 40, 38);
        int cond = BITS(op, 37, 33), g = BIT(op, 32), d = BIT(op, 31), lw = BIT(op, 30);
        int ureg = BITS(op, 29, 23);
        if (g) { ii += 8; mm += 8; }
        bool cx = cond_x(c, cond), cy = cond == 31 || cond_pe(c, cond, 1, false);
        MoveCtx mv = { ureg, (bool)d, (bool)lw, {0}, {0}, {0} };
        move_sample(c, &mv);
        compute_dispatch(c, cf, cx, cy);
        if (!cx && !(simd(c) && cy)) return;
        uint32_t a = u ? dag_post(c, ii, m_val(c, mm)) : dag_pre(c, ii, m_val(c, mm));
        move_do(c, &mv, a, cx, cy, (ii == 1 && (c->mode1 & M1_BDCST1)) || (ii == 9 && (c->mode1 & M1_BDCST9)));
        return;
    }
    case 3:
        if (!BIT(op, 44)) { /* Type 4: cond compute, dreg <-> DM|PM(Ia, data6) */
            int ii = BITS(op, 43, 41), g = BIT(op, 40), d = BIT(op, 39), u = BIT(op, 38);
            int cond = BITS(op, 37, 33);
            int32_t data = sext(BITS(op, 32, 27), 6);
            int dreg = BITS(op, 26, 23);
            if (g) ii += 8;
            bool cx = cond_x(c, cond), cy = cond == 31 || cond_pe(c, cond, 1, false);
            MoveCtx mv = { dreg, (bool)d, false, {0}, {0}, {0} };
            move_sample(c, &mv);
            compute_dispatch(c, cf, cx, cy);
            if (!cx && !(simd(c) && cy)) return;
            uint32_t a = u ? dag_post(c, ii, data) : dag_pre(c, ii, data);
            move_do(c, &mv, a, cx, cy, false);
            return;
        }
        if (!BIT(op, 43)) { /* Type 5: ureg = ureg */
            int src = (BITS(op, 42, 38) << 2) | BITS(op, 32, 31);
            int dst = BITS(op, 29, 23);
            int cond = BITS(op, 37, 33);
            bool cx = cond_x(c, cond), cy = cond == 31 || cond_pe(c, cond, 1, false);
            uint32_t v = sharc_get_ureg(c, src);
            uint64_t pxv = c->px;
            int cs = ureg_comp(src), cd = ureg_comp(dst);
            uint32_t vy = cs >= 0 ? sharc_get_ureg(c, cs) : 0;
            compute_dispatch(c, cf, cx, cy);
            if (cx) {
                if (src == 0x6B && dst == 0x6B) c->px = pxv;
                else sharc_set_ureg(c, dst, v);
            }
            if (simd(c) && cy && cd >= 0) sharc_set_ureg(c, cd, cs >= 0 ? vy : v);
            return;
        } else { /* Type 5: dreg <-> cdreg swap */
            int cdr = BITS(op, 41, 38), dr = BITS(op, 26, 23);
            int cond = BITS(op, 37, 33);
            bool cx = cond_x(c, cond), cy = cond == 31 || cond_pe(c, cond, 1, false);
            uint32_t a = c->r[0][dr], b = c->r[1][cdr];
            uint32_t ya = c->r[1][dr], yb = c->r[0][cdr];
            compute_dispatch(c, cf, cx, cy);
            /* No implicit complementary swap in SIMD mode [C by the program]: ADI's cfft in
             * the 3.06 image (0x1310a1, PEYEN set) does "R1 <-> S5" and then uses R5 as the
             * output base; an implicit S1 <-> R5 would zero it and the bit-reverse stage would
             * write the spectrum over the IOP (SPCTLx), stopping every SPORT. */
            if (cx) c->r[0][dr] = b;
            if (simd(c) ? cy : cx) c->r[1][cdr] = a;
            (void)ya; (void)yb; (void)cy;
            return;
        }
    case 4:
        if (!BIT(op, 44)) { /* Type 6: shift imm + dreg <-> DM|PM */
            int ii = BITS(op, 43, 41), mm = BITS(op, 40, 38), cond = BITS(op, 37, 33);
            int g = BIT(op, 32), d = BIT(op, 31), dreg = BITS(op, 26, 23);
            if (g) { ii += 8; mm += 8; }
            bool cx = cond_x(c, cond), cy = cond == 31 || cond_pe(c, cond, 1, false);
            MoveCtx mv = { dreg, (bool)d, false, {0}, {0}, {0} };
            move_sample(c, &mv);
            shift_imm(c, op, cx, cy);
            if (!cx && !(simd(c) && cy)) return;
            uint32_t a = dag_post(c, ii, m_val(c, mm));
            move_do(c, &mv, a, cx, cy, false);
            return;
        }
        if (visa && BIT(op, 36)) { /* Type 3c (16 bit): dreg <-> DM(Ia, Mb) */
            int dmi = BITS(op, 43, 41), dmm = BITS(op, 40, 38), d = BIT(op, 37), dreg = BITS(op, 35, 32);
            MoveCtx mv = { dreg, (bool)d, false, {0}, {0}, {0} };
            move_sample(c, &mv);
            uint32_t a = dag_post(c, dmi, m_val(c, dmm));
            move_do(c, &mv, a, true, true, dmi == 1 && (c->mode1 & M1_BDCST1));
            return;
        }
        if (visa && BITS(op, 36, 34) == 2) { /* Type 15b: ureg <-> DM|PM(data7, Ia) */
            int ii = BITS(op, 43, 41), d = BIT(op, 40), lw = BIT(op, 39), g = BIT(op, 37);
            int ureg = BITS(op, 29, 23);
            int32_t data = sext(BITS(op, 22, 16), 7);
            if (g) ii += 8;
            MoveCtx mv = { ureg, (bool)d, (bool)lw, {0}, {0}, {0} };
            move_sample(c, &mv);
            move_do(c, &mv, dag_pre(c, ii, data), true, true, false);
            return;
        }
        { /* Type 16a / 16b: DM|PM(Ia, Mb) = data */
            int ii = BITS(op, 43, 41), mm = BITS(op, 40, 38), g = BIT(op, 37);
            uint32_t data;
            if (visa && BITS(op, 36, 34) == 1) data = (uint32_t)sext(BITS(op, 31, 16), 16);
            else data = (uint32_t)op;
            if (g) { ii += 8; mm += 8; }
            uint32_t a = dag_post(c, ii, m_val(c, mm));
            if (!(__builtin_expect(c->a23_dm, 0) && a23_kill(c, a))) core_write32(c, a, data);
            if (simd(c) && !(__builtin_expect(c->a23_dm, 0) && a23_kill(c, a + simd_k(a))))
                core_write32(c, a + simd_k(a), data);
            return;
        }
    case 5: { /* Type 15a: ureg <-> DM|PM(data32, Ia) */
        int g = BIT(op, 44), ii = BITS(op, 43, 41), d = BIT(op, 40), lw = BIT(op, 39);
        int ureg = BITS(op, 38, 32);
        if (g) ii += 8;
        MoveCtx mv = { ureg, (bool)d, (bool)lw, {0}, {0}, {0} };
        move_sample(c, &mv);
        move_do(c, &mv, dag_pre(c, ii, (int32_t)(uint32_t)op), true, true, false);
        return;
    }
    case 6:
        if (visa && !BIT(op, 44)) { /* Type 2c short compute */
            compute_dispatch(c, short_compute(BITS(op, 43, 32)), true, true);
            return;
        }
        /* fallthrough: type 10a (ISA only) */
        /* fall through */
    case 7: { /* Type 10a: IF cond JUMP (Md,Ic)|(PC,rel6), ELSE compute, DM(Ia,Mb) <-> dreg */
        int d = BIT(op, 44), dmi = BITS(op, 43, 41), dmm = BITS(op, 40, 38), cond = BITS(op, 37, 33);
        int dreg = BITS(op, 26, 23);
        if (cond_branch(c, cond)) {
            uint32_t t;
            if (top3 == 6) t = c->i[BITS(op, 32, 30) + 8] + c->m[BITS(op, 29, 27) + 8];
            else t = c->pc + sext(BITS(op, 32, 27), 6);
            do_branch(c, t, false, false, false, false);
            return;
        }
        bool cx = !cond_pe(c, cond, 0, false), cy = !cond_pe(c, cond, 1, false);
        MoveCtx mv = { dreg, (bool)d, false, {0}, {0}, {0} };
        move_sample(c, &mv);
        compute_dispatch(c, cf, cx, cy);
        uint32_t a = dag_post(c, dmi, m_val(c, dmm));
        move_do(c, &mv, a, cx, cy, false);
        return;
    }
    case 0:
    default:
        break;
    }

    /* top3 == 000 */
    uint32_t sub = (op >> 40) & 0x1F;
    if (sub >= 0x10 && sub <= 0x13) { /* Type 14: ureg <-> DM|PM(addr32) */
        int g = BIT(op, 41), d = BIT(op, 40), lw = BIT(op, 39), ureg = BITS(op, 38, 32);
        uint32_t a = (uint32_t)op;
        (void)g;
        MoveCtx mv = { ureg, (bool)d, (bool)lw, {0}, {0}, {0} };
        move_sample(c, &mv);
        move_do(c, &mv, a, true, true, false);
        return;
    }
    switch (sub) {
    case 0x00:
        if (BIT(op, 39)) { /* IDLE */
            c->idle = true;
            return;
        }
        if (BIT(op, 38)) { /* EMUIDLE */
            return;
        }
        return; /* NOP */
    case 0x01: { /* Type 2a/2b */
        if (visa && BIT(op, 39)) { /* 2b: compute at bits 38..16 */
            compute_dispatch(c, BITS(op, 38, 16), true, true);
            return;
        }
        int cond = BITS(op, 37, 33);
        bool cx = cond_x(c, cond), cy = cond == 31 || cond_pe(c, cond, 1, false);
        compute_dispatch(c, cf, cx, cy);
        return;
    }
    case 0x02: { /* Type 6a without memory move: cond shift imm */
        int cond = BITS(op, 37, 33);
        bool cx = cond_x(c, cond), cy = cond == 31 || cond_pe(c, cond, 1, false);
        shift_imm(c, op, cx, cy);
        return;
    }
    case 0x04: { /* Type 7: cond compute, MODIFY(Ia,Mb) / Id = MODIFY(Is, Mb) */
        int g = BIT(op, 38), cond = BITS(op, 37, 33);
        int is = BITS(op, 32, 30), mm = BITS(op, 29, 27), idis = BITS(op, 26, 24);
        if (g) { is += 8; mm += 8; }
        int id = (is & 8) | ((is ^ idis) & 7);
        bool cx = cond_x(c, cond), cy = cond == 31 || cond_pe(c, cond, 1, false);
        compute_dispatch(c, cf, cx, cy);
        if (cx) {
            uint32_t v = circ_add(c, is, c->i[is], m_val(c, mm));
            if (id != is) dag_latch(c, id, v); else c->i[id] = v;
        }
        return;
    }
    case 0x06: case 0x07: { /* Type 8: cond JUMP/CALL addr24 | (PC, rel24) */
        int b = BIT(op, 39), a = BIT(op, 38), cond = BITS(op, 37, 33), j = BIT(op, 26), ci = BIT(op, 24);
        if (!cond_branch(c, cond)) return;
        uint32_t t = sub == 0x06 ? BITS(op, 23, 0) : c->pc + sext(BITS(op, 23, 0), 24);
        do_branch(c, t, j, b, a, ci);
        return;
    }
    case 0x08: case 0x09: { /* Type 9: cond JUMP/CALL (Md,Ic)|(PC,rel6) [, compute | ELSE compute] */
        int b = BIT(op, 39), a = BIT(op, 38), cond = BITS(op, 37, 33), j = BIT(op, 26);
        int e = visa && len == 2 ? 0 : BIT(op, 25), ci = BIT(op, 24);
        uint32_t t;
        if (sub == 0x08) t = c->i[BITS(op, 32, 30) + 8] + c->m[BITS(op, 29, 27) + 8];
        else t = c->pc + sext(BITS(op, 32, 27), 6);
        bool taken = cond_branch(c, cond);
        if (e) {
            bool cx = !cond_pe(c, cond, 0, false), cy = !cond_pe(c, cond, 1, false);
            if (cond == 31) cx = cy = false;
            compute_dispatch(c, cf, cx, cy);
        } else {
            bool cx = cond_x(c, cond), cy = cond == 31 || cond_pe(c, cond, 1, false);
            compute_dispatch(c, cf, cx, cy);
        }
        if (taken) {
            do_branch(c, t, j, b, a, ci);
            if (sub == 0x08 && j && visa) a23_arm(c, c->pc + len);      /* anomaly 15000023 */
        }
        return;
    }
    case 0x0A: case 0x0B: { /* Type 11: cond RTS/RTI [(DB)] [(LR)], compute/ELSE compute */
        int cond, j, e, lr;
        if (visa && BIT(op, 39) && len == 1) {
            j = BIT(op, 38); cond = BITS(op, 37, 33); lr = BIT(op, 32); e = 0; cf = 0;
        } else {
            cond = BITS(op, 37, 33); j = BIT(op, 26); e = BIT(op, 25); lr = BIT(op, 24);
        }
        (void)lr;
        bool taken = cond_branch(c, cond);
        if (cf) {
            bool cx, cy;
            if (e) { cx = !cond_pe(c, cond, 0, false); cy = !cond_pe(c, cond, 1, false); if (cond == 31) cx = cy = false; }
            else { cx = cond_x(c, cond); cy = cond == 31 || cond_pe(c, cond, 1, false); }
            compute_dispatch(c, cf, cx, cy);
        }
        if (!taken) return;
        if (sub == 0x0A) {
            uint32_t t = pop_pc(c);
            if (j) { c->db_target = t; c->db_slots = 2; }
            else { c->npc = t; c->cycles += 2; }
        } else {
            do_rti(c, j);
        }
        return;
    }
    case 0x0C: case 0x0D: { /* Type 12: LCNTR = data16|ureg, DO addr UNTIL LCE */
        uint32_t cnt = sub == 0x0C ? BITS(op, 39, 24) : sharc_get_ureg(c, BITS(op, 38, 32));
        uint32_t end = c->pc + sext(BITS(op, 23, 0), 24);
        c->lcntr = cnt;
        /* LCNTR = 0: the loop runs 2^32 times (PGR 4, "A value of zero in LCNTR causes a loop to
         * execute 2^32 times"): CURLCNTR counts down through 0xFFFFFFFF to 1 */
        push_pc(c, c->npc);
        push_loop(c, end, 15);
        return;
    }
    case 0x0E: { /* Type 13: DO addr UNTIL term */
        int term = BITS(op, 37, 33);
        uint32_t end = c->pc + sext(BITS(op, 23, 0), 24);
        push_pc(c, c->npc);
        push_loop(c, end, term);
        return;
    }
    case 0x0F: { /* Type 17: ureg = data32 | data16 */
        int ureg = BITS(op, 38, 32);
        uint32_t data;
        if (visa && BIT(op, 39)) data = (uint32_t)sext(BITS(op, 31, 16), 16);
        else data = (uint32_t)op;
        int cc = ureg_comp(ureg);
        if (ureg == 0x6B) { c->px = (uint64_t)data << 32; return; }
        sharc_set_ureg(c, ureg, data);
        if (simd(c) && cc >= 0) sharc_set_ureg(c, cc, data);
        return;
    }
    case 0x14: { /* Type 18: BIT op sreg data32 */
        int bop = BITS(op, 39, 37), sreg = 0x70 | BITS(op, 35, 32);
        uint32_t data = (uint32_t)op;
        uint32_t v = sharc_get_ureg(c, sreg);
        bool sm = simd(c);
        int cs = sm ? ureg_comp(sreg) : -1;
        uint32_t vy = cs >= 0 ? sharc_get_ureg(c, cs) : v;
        switch (bop) {
        case 0: sharc_set_ureg(c, sreg, v | data); if (cs >= 0) sharc_set_ureg(c, cs, vy | data); break;
        case 1: sharc_set_ureg(c, sreg, v & ~data); if (cs >= 0) sharc_set_ureg(c, cs, vy & ~data); break;
        case 2: sharc_set_ureg(c, sreg, v ^ data); if (cs >= 0) sharc_set_ureg(c, cs, vy ^ data); break;
        case 4:
            if ((v & data) == data) c->astat[0] |= AS_BTF; else c->astat[0] &= ~AS_BTF;
            if (sm) { if ((vy & data) == data) c->astat[1] |= AS_BTF; else c->astat[1] &= ~AS_BTF; }
            break;
        case 5:
            if (v == data) c->astat[0] |= AS_BTF; else c->astat[0] &= ~AS_BTF;
            if (sm) { if (vy == data) c->astat[1] |= AS_BTF; else c->astat[1] &= ~AS_BTF; }
            break;
        default:
            unimpl(c, op, "BIT op");
        }
        return;
    }
    case 0x16: { /* Type 19: MODIFY(Ia, data32) / BITREV */
        int br = BIT(op, 39), g = BIT(op, 38), idis = BITS(op, 37, 35), is = BITS(op, 34, 32);
        if (g) is += 8;
        int id = (is & 8) | ((is ^ idis) & 7);
        int32_t data = (int32_t)(uint32_t)op;
        if (br && id != is) dag_latch(c, id, bitrev32(c->i[is] + data));   /* 15000010, x_t19e */
        else if (br) c->i[id] = bitrev32(c->i[is] + data);
        else c->i[id] = circ_add(c, is, c->i[is], data);
        return;
    }
    case 0x17: { /* Type 20: push/pop stacks */
        if (BIT(op, 39)) { push_loop(c, c->lsp < 6 ? 0 : 0, 0); }
        if (BIT(op, 38)) { pop_loop(c); }
        if (BIT(op, 37)) push_sts(c);
        if (BIT(op, 36)) pop_sts(c);
        if (BIT(op, 35)) push_pc(c, 0);
        if (BIT(op, 34)) pop_pc(c);
        if (BIT(op, 33)) sharc_core_flush_dcache(c);
        return;
    }
    case 0x18: { /* Type 25a: CJUMP addr|(PC,rel) (DB): R2 = I6, I6 = I7, jump */
        uint32_t t = BIT(op, 38) ? c->pc + sext(BITS(op, 23, 0), 24) : BITS(op, 23, 0);
        c->r[0][2] = c->i[6];
        c->i[6] = c->i[7];
        do_branch(c, t, true, false, false, false);
        return;
    }
    case 0x19: { /* RFRAME: I7 = I6, I6 = DM(0, I6) */
        uint32_t i6 = c->i[6];
        c->i[7] = i6;
        if (__builtin_expect(c->a23_dm, 0) && a23_kill(c, i6)) return;    /* anomaly 15000023 */
        c->i[6] = core_read32(c, i6);
        return;
    }
    default:
        break;
    }
    unimpl(c, op, visa ? "VISA instruction" : "instruction");
    c->last_bad_pc = c->pc;
}

/* ======================================================================= */
/* interrupts, timer, main loop                                             */
/* ======================================================================= */

SH_FAST static void timer_tick(SharcCore *c, uint64_t n)
{
    if (!(c->mode2 & M2_TIMEN) || n == 0) return;
    while (n) {
        if (c->tcount > n) { c->tcount -= n; return; }
        n -= c->tcount ? c->tcount : 1;
        c->tcount = c->tperiod ? c->tperiod : 1;
        sharc_core_raise(c, SH_INT_TMZHI);
        sharc_core_raise(c, SH_INT_TMZLI);
        if (c->tmr_expired) c->tmr_expired(c->opaque);   /* TMREXP pin (sharc_iop.c) */
        if (!c->tperiod) return;
    }
}

SH_FAST static bool service_interrupt(SharcCore *c)
{
    if (!irq_maybe(c)) return false;
    uint64_t pend = int_latch_bits(c) & int_mask_bits(c);
    if (!pend) return false;
    int n = __builtin_ctzll(pend);
    if (n > 1 && !(c->mode1 & M1_IRPTEN)) {
        return false;
    }
    uint64_t ptr = int_ptr_bits(c);
    if (n > 1 && ptr) {
        if (!(c->mode1 & M1_NESTM)) return false;
        if ((ptr & ((2ull << n) - 1)) != 0) return false;  /* equal or higher in service */
    }
    if (n == SH_INT_RSTI) {
        c->idle = false;
    }
    /* SYSCTL IIVT = 0 (open705 2026-12-08): the vector is in the internal ROM 0x80000 + 4n, not in the program's table at
     * 0x8C000. The ROM's content is not known [G]; modelled as a vector that only returns (RTI): the latch is cleared and no
     * instruction of the program's handler runs. The first such interrupt is reported once. */
    if (c->ivt_rom && n != SH_INT_RSTI) {
        if (!c->ivt_rom_ints++)
            fprintf(stderr, "sharc: interrupt %d taken with SYSCTL IIVT = 0: vector in the internal ROM, the program's handler "
                    "does not run (pc %06x)\n", n, c->pc);
        int_set(c, 0, n, false);
        if (n == SH_INT_TMZHI) int_set(c, 0, SH_INT_TMZLI, false);
        if (n == SH_INT_TMZLI) int_set(c, 0, SH_INT_TMZHI, false);
        c->idle = false;
        return true;
    }
    /* vector */
    push_pc(c, c->pc);
    int_set(c, 0, n, false);
    if (n == SH_INT_IRQ0 || n == SH_INT_IRQ1 || n == SH_INT_IRQ2 || n == SH_INT_TMZHI || n == SH_INT_TMZLI) {
        push_sts(c);
        c->int_pushed_sts[n] = 1;
    } else {
        c->int_pushed_sts[n] = 0;
    }
    /* the timer sets both latches; servicing one clears the other too */
    if (n == SH_INT_TMZHI) int_set(c, 0, SH_INT_TMZLI, false);
    if (n == SH_INT_TMZLI) int_set(c, 0, SH_INT_TMZHI, false);
    if (c->mode1 & M1_NESTM || n <= 1) {
        int_set(c, 2, n, true);
    } else {
        int_set(c, 2, n, true);
    }
    c->pc = SHARC_IVT_RAM + 4 * n;
    c->idle = false;
    c->cycles += 3;
    return true;
}

/* ---- decode into entries --------------------------------------------------- */

SH_FAST static inline __attribute__((always_inline)) uint32_t x_generic(SharcCore *c, const SharcDec *d)
{
    exec(c, d->op, d->len, d->visa);
    return c->npc;
}

/* ---- predecoded handlers ------------------------------------------------------
 * One handler per instruction form, fields extracted once at decode time. Each one does exactly
 * what the corresponding case of exec() does (exec stays the reference and the fallback for
 * rare forms); the compute field is predecoded into d->cfn (NULL = no compute). */

typedef void (*SharcCfn)(SharcCore *c, int pe, const SharcDec *d);

#define D_CFN(d)    ((SharcCfn)(d)->cfn)

SH_FAST static inline void do_compute(SharcCore *c, const SharcDec *d, bool cx, bool cy)
{
    SharcCfn f = D_CFN(d);
    if (!f) return;
    if (cx) f(c, 0, d);
    if (cy && simd(c)) f(c, 1, d);
}

SH_FAST static inline bool cond0(SharcCore *c, int cond)
{
    return cond == 31 || cond_pe(c, cond, 0, false);
}

/* PEy condition, only meaningful (and only evaluated) in SIMD */
SH_FAST static inline bool cond1(SharcCore *c, int cond)
{
    return simd(c) && (cond == 31 || cond_pe(c, cond, 1, false));
}

#define MKPE(pe) PE p = { c, (pe), c->r[(pe)], &c->astat[(pe)], &c->stky[(pe)] }

SH_FAST static void cfn_generic(SharcCore *c, int pe, const SharcDec *d)
{
    compute_pe(c, pe, d->cf);
}

SH_FAST static void cfn_dual(SharcCore *c, int pe, const SharcDec *d)
{
    MKPE(pe);
    alu_dual(&p, BIT(d->cf, 19), d->crn, d->cop & 15, c->r[pe][d->crx], c->r[pe][d->cry]);
}

SH_FAST static void cfn_alu(SharcCore *c, int pe, const SharcDec *d)
{
    MKPE(pe);
    alu_op(&p, d->cop, d->crn, d->crx, d->cry, c->r[pe][d->crx], c->r[pe][d->cry]);
}

SH_FAST static void cfn_mul(SharcCore *c, int pe, const SharcDec *d)
{
    MKPE(pe);
    mul_op(&p, d->cop, d->crn, c->r[pe][d->crx], c->r[pe][d->cry]);
}

SH_FAST static void cfn_shift(SharcCore *c, int pe, const SharcDec *d)
{
    MKPE(pe);
    shift_op(&p, d->cop >> 2, d->crn, c->r[pe][d->crx], c->r[pe][d->cry], false);
}

/* specialisations: the generic unit function inlined with a constant op */
#define CFN_ALU(OP) \
    SH_FAST static void __attribute__((flatten)) cfn_alu_##OP(SharcCore *c, int pe, const SharcDec *d) \
    { MKPE(pe); alu_op(&p, 0x##OP, d->crn, d->crx, d->cry, c->r[pe][d->crx], c->r[pe][d->cry]); }
CFN_ALU(01) CFN_ALU(02) CFN_ALU(0A) CFN_ALU(21) CFN_ALU(29) CFN_ALU(2A) CFN_ALU(40) CFN_ALU(41)
CFN_ALU(42) CFN_ALU(43) CFN_ALU(81) CFN_ALU(82) CFN_ALU(8A) CFN_ALU(A1) CFN_ALU(CA) CFN_ALU(10)
CFN_ALU(22) CFN_ALU(25) CFN_ALU(26) CFN_ALU(C1) CFN_ALU(89) CFN_ALU(B0) CFN_ALU(05) CFN_ALU(06)

SH_FAST static void __attribute__((flatten)) cfn_fmul(SharcCore *c, int pe, const SharcDec *d)
{
    MKPE(pe);
    mul_op(&p, 0x30, d->crn, c->r[pe][d->crx], c->r[pe][d->cry]);
}

/* multifunction Fm = Fxm * Fym, Fa = Fxa +|- Fya (multiop 0x18 / 0x19) */
SH_FAST static void __attribute__((flatten)) cfn_mf18(SharcCore *c, int pe, const SharcDec *d)
{
    MKPE(pe);
    uint32_t *R = c->r[pe], cf = d->cf;
    uint32_t Xm = R[(cf >> 6) & 3], Ym = R[((cf >> 4) & 3) + 4], Xa = R[((cf >> 2) & 3) + 8], Ya = R[(cf & 3) + 12];
    mul_op(&p, 0x30, (cf >> 12) & 15, Xm, Ym);
    alu_op(&p, 0x81, (cf >> 8) & 15, 0, 0, Xa, Ya);
}

SH_FAST static void __attribute__((flatten)) cfn_mf19(SharcCore *c, int pe, const SharcDec *d)
{
    MKPE(pe);
    uint32_t *R = c->r[pe], cf = d->cf;
    uint32_t Xm = R[(cf >> 6) & 3], Ym = R[((cf >> 4) & 3) + 4], Xa = R[((cf >> 2) & 3) + 8], Ya = R[(cf & 3) + 12];
    mul_op(&p, 0x30, (cf >> 12) & 15, Xm, Ym);
    alu_op(&p, 0x82, (cf >> 8) & 15, 0, 0, Xa, Ya);
}

/* predecode a compute field */
SH_FAST static void dec_compute(SharcDec *d, uint32_t cf)
{
    d->cf = cf;
    d->cfn = NULL;
    if (cf == 0) return;
    if (cf & 0x400000) {
        int multiop = (cf >> 16) & 0x3F;
        d->cfn = multiop == 0x18 ? (void *)cfn_mf18 : multiop == 0x19 ? (void *)cfn_mf19 : (void *)cfn_generic;
        return;
    }
    int cu = (cf >> 20) & 3, op = (cf >> 12) & 0xFF;
    d->cop = op;
    d->crn = (cf >> 8) & 15;
    d->crx = (cf >> 4) & 15;
    d->cry = cf & 15;
    switch (cu) {
    case 0: {
        int hi = (cf >> 16) & 0xF;
        if (hi == 7 || hi == 15) { d->cfn = (void *)cfn_dual; return; }
        switch (op) {
#define C(OP) case 0x##OP: d->cfn = (void *)cfn_alu_##OP; return;
        C(01) C(02) C(0A) C(21) C(29) C(2A) C(40) C(41) C(42) C(43) C(81) C(82) C(8A) C(A1) C(CA) C(10)
        C(22) C(25) C(26) C(C1) C(89) C(B0) C(05) C(06)
#undef C
        default: d->cfn = (void *)cfn_alu; return;
        }
    }
    case 1: d->cfn = op == 0x30 ? (void *)cfn_fmul : (void *)cfn_mul; return;
    case 2: d->cfn = (void *)cfn_shift; return;
    default: d->cfn = NULL; return;      /* CU = 11: VISA "no compute" */
    }
}

/* ---- fast memory paths (exactly sharc_mem_read32/write32 for normal-word addresses) ---- */

SH_FAST static inline bool is_nw(uint32_t a)
{
    return a - SHARC_NW_BASE < SHARC_SW_BASE - SHARC_NW_BASE;
}

SH_FAST static inline SH_AI_NW uint32_t nw_read(SharcCore *c, uint32_t a)
{
    /* shorts 2a (low half), 2a + 1 (high half): one little-endian 32-bit load on the host */
    uint32_t v;
    if (__builtin_expect(c->imdw != 0, 0) && nw40(c, a)) return nw40_read(c, a);
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    memcpy(&v, nw_ptr(c, a), 4);
#else
    uint16_t *p = nw_ptr(c, a);
    v = p[0] | ((uint32_t)p[1] << 16);
#endif
    return v;
}

#define SH_COLD __attribute__((noinline, cold))

SH_FAST static SH_COLD void nw_write_watch(SharcCore *c, uint32_t a, uint32_t v)
{
    sharc_mem_write32(c, a, v);         /* debug watch active: the logging path */
}

SH_FAST static SH_COLD void nw_inval_cold(SharcCore *c, uint32_t a)
{
    dcache_inval_nw(c, a);
}

SH_FAST static inline SH_AI_NW void nw_write(SharcCore *c, uint32_t a, uint32_t v)
{
    if (__builtin_expect(c->imdw != 0, 0) && nw40(c, a)) {
        nw40_write(c, a, v);
        return;
    }
    if (__builtin_expect(sharc_watch_hi != 0, 0)) {
        nw_write_watch(c, a, v);
        return;
    }
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    memcpy(nw_ptr(c, a), &v, 4);
#else
    uint16_t *p = nw_ptr(c, a);
    p[0] = v;
    p[1] = v >> 16;
#endif
    /* parcels 2o, 2o + 1 (blocks are contiguous); entries reading them start at 2o - 2.. */
    uint32_t o2 = 2 * (a - SHARC_NW_BASE);
    if (__builtin_expect(o2 >= 2 && !c->codemap[(o2 - 2) >> 6] && !c->codemap[(o2 + 1) >> 6], 1)) return;
    nw_inval_cold(c, a);
}

/* nw_read / nw_write in a translated block: its entry guards hold c->imdw == 0 (IMDW changes only
 * at a run's start, imdw_pend) and sharc_watch_hi == 0 (set between runs only), so the 40-bit and
 * watch paths are not needed */
SH_FAST static inline __attribute__((always_inline)) uint32_t rc_nw_read(SharcCore *c, uint32_t a)
{
    uint32_t v;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    memcpy(&v, nw_ptr(c, a), 4);
#else
    uint16_t *p = nw_ptr(c, a);
    v = p[0] | ((uint32_t)p[1] << 16);
#endif
    return v;
}

SH_FAST static inline __attribute__((always_inline)) void rc_nw_write(SharcCore *c, uint32_t a, uint32_t v)
{
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    memcpy(nw_ptr(c, a), &v, 4);
#else
    uint16_t *p = nw_ptr(c, a);
    p[0] = v;
    p[1] = v >> 16;
#endif
    uint32_t o2 = 2 * (a - SHARC_NW_BASE);
    if (__builtin_expect(o2 >= 2 && !c->codemap[(o2 - 2) >> 6] && !c->codemap[(o2 + 1) >> 6], 1)) return;
    nw_inval_cold(c, a);
}

/* byte offset of a ureg that is plain storage (R, I, M, L, S: get/set have no side effects),
 * else 0 (R0 sits at offset 0 and is encoded as 0xFFFF, see REGP) */
SH_FAST static uint16_t plain_off(int code)
{
    int g = (code >> 4) & 7, n = code & 15;
    size_t o;
    switch (g) {
    case 0: o = offsetof(SharcCore, r[0][0]) + 4 * n; break;
    case 1: o = offsetof(SharcCore, i[0]) + 4 * n; break;
    case 2: o = offsetof(SharcCore, m[0]) + 4 * n; break;
    case 3: o = offsetof(SharcCore, l[0]) + 4 * n; break;
    case 5: o = offsetof(SharcCore, r[1][0]) + 4 * n; break;
    default: return 0;
    }
    return o == 0 ? 0xFFFF : (uint16_t)o;
}

#define REGP(c, off) ((uint32_t *)((char *)(c) + ((off) == 0xFFFF ? 0 : (off))))

/* not SIMD, not LW: plain register <-> memory (else the generic move) */
SH_FAST static SH_COLD void move_p_slow(SharcCore *c, int code, bool wr, uint32_t a)
{
    MoveCtx mv = { code, wr, false, {0}, {0}, {0} };
    move_sample(c, &mv);
    move_do(c, &mv, a, true, true, false);
}

SH_FAST static inline SH_AI_MV void move_p(SharcCore *c, int code, bool wr, uint32_t a, uint32_t *reg)
{
    if (__builtin_expect(is_nw(a), 1)) {
        if (wr) nw_write(c, a, *reg);
        else *reg = nw_read(c, a);
        return;
    }
    move_p_slow(c, code, wr, a);
}

/* not SIMD, not LW: R register <-> memory (else the generic move) */
SH_FAST static SH_COLD void move_r_slow(SharcCore *c, int code, bool wr, uint32_t a, uint32_t sv)
{
    if (wr) {
        MoveCtx mv = { code, true, false, { sv, 0 }, { 0 }, { 0 } };
        move_do(c, &mv, a, true, false, false);
    } else {
        ureg_load(c, code, a, false);
    }
}

SH_FAST static inline SH_AI_MV void move_r(SharcCore *c, int code, bool wr, uint32_t a, uint32_t sv)
{
    if (__builtin_expect(is_nw(a), 1)) {
        if (wr) nw_write(c, a, sv);
        else c->r[0][code & 15] = nw_read(c, a);
        return;
    }
    move_r_slow(c, code, wr, a, sv);
}

SH_FAST static SH_COLD uint32_t dag_post_cold(SharcCore *c, int ii, int32_t mod)
{
    return dag_post(c, ii, mod);
}

SH_FAST static inline uint32_t dag_post_i(SharcCore *c, int ii, int32_t mod)
{
    if (!c->l[ii] && !(c->mode1 & (M1_BR0 | M1_BR8))) {
        uint32_t a = c->i[ii];
        c->i[ii] = a + (uint32_t)mod;
        return a;
    }
    return dag_post_cold(c, ii, mod);
}

/* ---- type 1 ---- */
SH_FAST static inline __attribute__((always_inline)) uint32_t x_t1(SharcCore *c, const SharcDec *d)
{
    uint64_t op = d->op;
    int dmd = BIT(op, 44), dmi = BITS(op, 43, 41), dmm = BITS(op, 40, 38), pmd = BIT(op, 37);
    int dmr = BITS(op, 36, 33), pmi = BITS(op, 32, 30) + 8, pmm = BITS(op, 29, 27) + 8;
    int pmr = BITS(op, 26, 23);
    MoveCtx dm = { dmr, (bool)dmd, false, {0}, {0}, {0} };
    MoveCtx pm = { pmr, (bool)pmd, false, {0}, {0}, {0} };
    move_sample(c, &dm);
    move_sample(c, &pm);
    do_compute(c, d, true, true);
    uint32_t da = dag_post(c, dmi, m_val(c, dmm));
    uint32_t pa = dag_post(c, pmi, m_val(c, pmm));
    move_do(c, &dm, da, true, true, dmi == 1 && (c->mode1 & M1_BDCST1));
    move_do(c, &pm, pa, true, true, pmi == 9 && (c->mode1 & M1_BDCST9));
    return d->next;
}

/* ---- type 3: f = u, ii, mm, cond, d, lw, ureg ---- */
SH_FAST static inline __attribute__((always_inline)) uint32_t x_t3(SharcCore *c, const SharcDec *d)
{
    int u = d->f[0], ii = d->f[1], mm = d->f[2], cond = d->f[3];
    bool cx = cond0(c, cond), cy = cond1(c, cond);
    MoveCtx mv = { d->f[6], (bool)d->f[4], (bool)d->f[5], {0}, {0}, {0} };
    move_sample(c, &mv);
    do_compute(c, d, cx, cy);
    if (!cx && !cy) return d->next;
    uint32_t a = u ? dag_post(c, ii, m_val(c, mm)) : dag_pre(c, ii, m_val(c, mm));
    move_do(c, &mv, a, cx, cy, (ii == 1 && (c->mode1 & M1_BDCST1)) || (ii == 9 && (c->mode1 & M1_BDCST9)));
    return d->next;
}

SH_FAST static SH_COLD uint32_t x_t3_cold(SharcCore *c, const SharcDec *d)
{
    return x_t3(c, d);
}

/* type 3 with an R register, no LW */
SH_FAST static inline __attribute__((always_inline)) uint32_t x_t3r(SharcCore *c, const SharcDec *d)
{
    if (__builtin_expect(simd(c), 0)) { x_t3_cold(c, d); return d->next; }
    int ii = d->f[1], cond = d->f[3], code = d->f[6];
    bool cx = cond0(c, cond);
    uint32_t sv = c->r[0][code & 15];
    SharcCfn f = D_CFN(d);
    if (f && cx) f(c, 0, d);
    if (!cx) return d->next;
    int32_t mod = (int32_t)c->m[d->f[2]];
    uint32_t a = d->f[0] ? dag_post_i(c, ii, mod) : c->i[ii] + (uint32_t)mod;
    move_r(c, code, d->f[4], a, sv);
    return d->next;
}

/* type 3 with another plain register (I, M, L, S), no LW */
SH_FAST static inline __attribute__((always_inline)) uint32_t x_t3p(SharcCore *c, const SharcDec *d)
{
    if (__builtin_expect(simd(c), 0)) { x_t3_cold(c, d); return d->next; }
    int ii = d->f[1], cond = d->f[3], code = d->f[6];
    bool cx = cond0(c, cond);
    uint32_t *reg = REGP(c, d->roff);
    uint32_t sv = *reg;
    SharcCfn f = D_CFN(d);
    if (f && cx) f(c, 0, d);
    if (!cx) return d->next;
    int32_t mod = (int32_t)c->m[d->f[2]];
    uint32_t a = d->f[0] ? dag_post_i(c, ii, mod) : c->i[ii] + (uint32_t)mod;
    if (d->f[4]) {
        if (is_nw(a)) { nw_write(c, a, sv); return d->next; }
        MoveCtx mv = { code, true, false, { sv, 0 }, { 0 }, { 0 } };
        move_do(c, &mv, a, true, false, false);
    } else {
        if (is_nw(a)) { *reg = nw_read(c, a); return d->next; }
        ureg_load(c, code, a, false);
    }
    return d->next;
}

/* ---- type 4: f = ii, d, u, cond, dreg; imm = data6 ---- */
SH_FAST static inline __attribute__((always_inline)) uint32_t x_t4(SharcCore *c, const SharcDec *d)
{
    int ii = d->f[0], u = d->f[2], cond = d->f[3];
    bool cx = cond0(c, cond), cy = cond1(c, cond);
    MoveCtx mv = { d->f[4], (bool)d->f[1], false, {0}, {0}, {0} };
    move_sample(c, &mv);
    do_compute(c, d, cx, cy);
    if (!cx && !cy) return d->next;
    uint32_t a = u ? dag_post(c, ii, d->imm) : dag_pre(c, ii, d->imm);
    move_do(c, &mv, a, cx, cy, false);
    return d->next;
}

SH_FAST static SH_COLD uint32_t x_t4_cold(SharcCore *c, const SharcDec *d)
{
    return x_t4(c, d);
}

SH_FAST static inline __attribute__((always_inline)) uint32_t x_t4r(SharcCore *c, const SharcDec *d)
{
    if (__builtin_expect(simd(c), 0)) { x_t4_cold(c, d); return d->next; }
    int ii = d->f[0], cond = d->f[3], code = d->f[4];
    bool cx = cond0(c, cond);
    uint32_t sv = c->r[0][code];
    SharcCfn f = D_CFN(d);
    if (f && cx) f(c, 0, d);
    if (!cx) return d->next;
    uint32_t a = d->f[2] ? dag_post_i(c, ii, d->imm) : c->i[ii] + (uint32_t)d->imm;
    move_r(c, code, d->f[1], a, sv);
    return d->next;
}

/* ---- type 5 ureg = ureg: f = cond; imm = src | dst << 8 ---- */
SH_FAST static inline __attribute__((always_inline)) uint32_t x_t5(SharcCore *c, const SharcDec *d)
{
    int src = d->imm & 0xFF, dst = (d->imm >> 8) & 0xFF, cond = d->f[0];
    bool cx = cond0(c, cond), cy = cond1(c, cond);
    uint32_t v = sharc_get_ureg(c, src);
    uint64_t pxv = c->px;
    int cs = ureg_comp(src), cd = ureg_comp(dst);
    uint32_t vy = cs >= 0 ? sharc_get_ureg(c, cs) : 0;
    do_compute(c, d, cx, cy);
    if (cx) {
        if (src == 0x6B && dst == 0x6B) c->px = pxv;
        else sharc_set_ureg(c, dst, v);
    }
    if (simd(c) && cy && cd >= 0) sharc_set_ureg(c, cd, cs >= 0 ? vy : v);
    return d->next;
}

SH_FAST static SH_COLD uint32_t x_t5_cold(SharcCore *c, const SharcDec *d)
{
    return x_t5(c, d);
}

SH_FAST static inline __attribute__((always_inline)) uint32_t x_t5p(SharcCore *c, const SharcDec *d)
{
    if (__builtin_expect(simd(c), 0)) { x_t5_cold(c, d); return d->next; }
    int cond = d->f[0];
    bool cx = cond0(c, cond);
    uint32_t v = *REGP(c, d->roff);
    SharcCfn f = D_CFN(d);
    if (f && cx) f(c, 0, d);
    if (cx) *REGP(c, d->roff2) = v;
    return d->next;
}

/* ---- type 6 shift imm + move ---- */
SH_FAST static inline __attribute__((always_inline)) uint32_t x_t6(SharcCore *c, const SharcDec *d)
{
    uint64_t op = d->op;
    int ii = BITS(op, 43, 41), mm = BITS(op, 40, 38), cond = BITS(op, 37, 33);
    int g = BIT(op, 32), dd = BIT(op, 31), dreg = BITS(op, 26, 23);
    if (g) { ii += 8; mm += 8; }
    bool cx = cond_x(c, cond), cy = cond == 31 || cond_pe(c, cond, 1, false);
    MoveCtx mv = { dreg, (bool)dd, false, {0}, {0}, {0} };
    move_sample(c, &mv);
    shift_imm(c, op, cx, cy);
    if (!cx && !(simd(c) && cy)) return d->next;
    uint32_t a = dag_post(c, ii, m_val(c, mm));
    move_do(c, &mv, a, cx, cy, false);
    return d->next;
}

/* ---- type 3c: f = dmi, dmm, d, dreg ---- */
SH_FAST static inline __attribute__((always_inline)) uint32_t x_t3c(SharcCore *c, const SharcDec *d)
{
    int dmi = d->f[0], code = d->f[3];
    if (!simd(c)) {
        uint32_t a = dag_post_i(c, dmi, (int32_t)c->m[d->f[1]]);
        move_r(c, code, d->f[2], a, c->r[0][code]);
        return d->next;
    }
    MoveCtx mv = { code, (bool)d->f[2], false, {0}, {0}, {0} };
    move_sample(c, &mv);
    uint32_t a = dag_post(c, dmi, m_val(c, d->f[1]));
    move_do(c, &mv, a, true, true, dmi == 1 && (c->mode1 & M1_BDCST1));
    return d->next;
}

/* ---- type 15b: f = ii, d, lw, ureg; imm = data7 ---- */
SH_FAST static inline __attribute__((always_inline)) uint32_t x_t15b(SharcCore *c, const SharcDec *d)
{
    MoveCtx mv = { d->f[3], (bool)d->f[1], (bool)d->f[2], {0}, {0}, {0} };
    move_sample(c, &mv);
    move_do(c, &mv, dag_pre(c, d->f[0], d->imm), true, true, false);
    return d->next;
}

SH_FAST static SH_COLD uint32_t x_t15b_cold(SharcCore *c, const SharcDec *d)
{
    return x_t15b(c, d);
}

SH_FAST static inline __attribute__((always_inline)) uint32_t x_t15p(SharcCore *c, const SharcDec *d)
{
    if (__builtin_expect(simd(c), 0)) { x_t15b_cold(c, d); return d->next; }
    move_p(c, d->f[3], d->f[1], c->i[d->f[0]] + (uint32_t)d->imm, REGP(c, d->roff));
    return d->next;
}

/* ---- type 15a: f = ii, d, lw, ureg; imm = data32 ---- */
#define x_t15a x_t15b

/* ---- type 16a/b: f = ii, mm; imm = data ---- */
SH_FAST static inline __attribute__((always_inline)) uint32_t x_t16(SharcCore *c, const SharcDec *d)
{
    uint32_t a = dag_post(c, d->f[0], m_val(c, d->f[1]));
    uint32_t data = (uint32_t)d->imm;
    if (is_nw(a)) nw_write(c, a, data);         /* the normal-word fast path (as move_p) */
    else core_write32(c, a, data);
    if (simd(c)) core_write32(c, a + simd_k(a), data);
    return d->next;
}

/* ---- type 2c short compute / 2b / 2a (cond = f[0]) ---- */
SH_FAST static inline __attribute__((always_inline)) uint32_t x_comp(SharcCore *c, const SharcDec *d)
{
    do_compute(c, d, true, true);
    return d->next;
}

SH_FAST static inline __attribute__((always_inline)) uint32_t x_t2a(SharcCore *c, const SharcDec *d)
{
    int cond = d->f[0];
    do_compute(c, d, cond0(c, cond), cond1(c, cond));
    return d->next;
}

/* ---- type 14: ureg <-> DM|PM(addr32): f = d, lw, ureg; imm = addr ---- */
SH_FAST static inline __attribute__((always_inline)) uint32_t x_t14(SharcCore *c, const SharcDec *d)
{
    MoveCtx mv = { d->f[2], (bool)d->f[0], (bool)d->f[1], {0}, {0}, {0} };
    move_sample(c, &mv);
    move_do(c, &mv, (uint32_t)d->imm, true, true, false);
    return d->next;
}

SH_FAST static SH_COLD uint32_t x_t14_cold(SharcCore *c, const SharcDec *d)
{
    return x_t14(c, d);
}

SH_FAST static inline __attribute__((always_inline)) uint32_t x_t14p(SharcCore *c, const SharcDec *d)
{
    if (__builtin_expect(simd(c), 0)) { x_t14_cold(c, d); return d->next; }
    move_p(c, d->f[2], d->f[0], (uint32_t)d->imm, REGP(c, d->roff));
    return d->next;
}

SH_FAST static inline __attribute__((always_inline)) uint32_t x_nop(SharcCore *c, const SharcDec *d)
{
    (void)c; (void)d;
    return d->next;
}

/* ---- type 8: f = b, a, cond, j, ci; imm = target ---- */
SH_FAST static inline __attribute__((always_inline)) uint32_t x_t8(SharcCore *c, const SharcDec *d)
{
    if (!cond_branch(c, d->f[2])) return c->npc;
    do_branch(c, (uint32_t)d->imm, d->f[3], d->f[0], d->f[1], d->f[4]);
    return c->npc;
}

/* ---- type 9: f = b, a, cond, j, e, ci, sub ---- */
SH_FAST static inline __attribute__((always_inline)) uint32_t x_t9(SharcCore *c, const SharcDec *d)
{
    uint64_t op = d->op;
    int cond = d->f[2];
    uint32_t t;
    if (d->f[6] == 0x08) t = c->i[BITS(op, 32, 30) + 8] + c->m[BITS(op, 29, 27) + 8];
    else t = (uint32_t)d->imm;
    bool taken = cond_branch(c, cond);
    if (d->f[4]) {
        bool cx = !cond_pe(c, cond, 0, false), cy = !cond_pe(c, cond, 1, false);
        if (cond == 31) cx = cy = false;
        do_compute(c, d, cx, cy);
    } else {
        bool cx = cond_x(c, cond), cy = cond == 31 || cond_pe(c, cond, 1, false);
        do_compute(c, d, cx, cy);
    }
    if (taken) {
        do_branch(c, t, d->f[3], d->f[0], d->f[1], d->f[5]);
        /* anomaly 15000023: a VISA indirect (DAG2) delayed branch */
        if (__builtin_expect(d->visa && d->f[6] == 0x08 && d->f[3], 0)) {
            uint32_t si_ = d->next - DEC_BASE;                       /* the first slot */
            if (c->imdw || si_ >= DEC_N || c->dec[si_].gen != c->dec_gen || c->dec[si_].pxm)
                a23_arm(c, d->next);
        }
    }
    return c->npc;
}

/* ---- type 11 RTS/RTI: f = cond, j, e, sub ---- */
SH_FAST static inline __attribute__((always_inline)) uint32_t x_t11(SharcCore *c, const SharcDec *d)
{
    int cond = d->f[0], j = d->f[1], e = d->f[2];
    bool taken = cond_branch(c, cond);
    if (d->cf) {
        bool cx, cy;
        if (e) { cx = !cond_pe(c, cond, 0, false); cy = !cond_pe(c, cond, 1, false); if (cond == 31) cx = cy = false; }
        else { cx = cond_x(c, cond); cy = cond == 31 || cond_pe(c, cond, 1, false); }
        do_compute(c, d, cx, cy);
    }
    if (!taken) return c->npc;
    if (d->f[3] == 0x0A) {
        uint32_t t = pop_pc(c);
        if (j) { c->db_target = t; c->db_slots = 2; }
        else { c->npc = t; c->cycles += 2; }
    } else {
        do_rti(c, j);
    }
    return c->npc;
}

/* ---- type 17: ureg = data: f = ureg; imm = data ---- */
SH_FAST static inline __attribute__((always_inline)) uint32_t x_t17(SharcCore *c, const SharcDec *d)
{
    int ureg = d->f[0];
    uint32_t data = (uint32_t)d->imm;
    int cc = ureg_comp(ureg);
    if (ureg == 0x6B) { c->px = (uint64_t)data << 32; return d->next; }
    sharc_set_ureg(c, ureg, data);
    if (simd(c) && cc >= 0) sharc_set_ureg(c, cc, data);
    return d->next;
}

SH_FAST static SH_COLD uint32_t x_t17_cold(SharcCore *c, const SharcDec *d)
{
    return x_t17(c, d);
}

/* R register = data, not SIMD */
SH_FAST static inline __attribute__((always_inline)) uint32_t x_t17r(SharcCore *c, const SharcDec *d)
{
    if (__builtin_expect(simd(c), 0)) { x_t17_cold(c, d); return d->next; }
    c->r[0][d->f[0]] = (uint32_t)d->imm;
    return d->next;
}

/* ---- type 19: f = br, is, id; imm = data ---- */
SH_FAST static inline __attribute__((always_inline)) uint32_t x_t19(SharcCore *c, const SharcDec *d)
{
    int is = d->f[1], id = d->f[2];
    if (d->f[0]) c->i[id] = bitrev32(c->i[is] + d->imm);
    else c->i[id] = circ_add(c, is, c->i[is], d->imm);
    return d->next;
}

/* ---- type 7: f = cond, is, mm, id ---- */
SH_FAST static inline __attribute__((always_inline)) uint32_t x_t7(SharcCore *c, const SharcDec *d)
{
    int cond = d->f[0], is = d->f[1];
    bool cx = cond0(c, cond), cy = cond1(c, cond);
    do_compute(c, d, cx, cy);
    if (cx) {
        uint32_t v = circ_add(c, is, c->i[is], m_val(c, d->f[2]));
        c->i[d->f[3]] = v;
    }
    return d->next;
}

/* Anomaly 15000010 (all revisions, NR004019I p.5): after "Ia = MODIFY|BITREV (Ib, Mx)" with Ia != Ib,
 * "INSTR3: <memory load | register load> = Ia" stores INSTR1's Ia. Modelled for the register form,
 * type 7 Ia = MODIFY(Ib, Mc) (the anomaly's Mx) and the enhanced BITREV (x_t19e, only type 19 has
 * one), not for the type 19 immediate MODIFY: Icom's
 * program, which works on the radio's silicon, does "I4 = MODIFY(I6, imm); R = I4" (type 19 + a
 * type 5 transfer, VISA) about 1600 times per 60 M cycles and its version replies depend on the new
 * value; with the anomaly applied there they come out wrong. Ia as an address or DAG operand is
 * forwarded (the anomaly names transfers only). Model: the result is latched (I[Ia] keeps its old
 * value meanwhile) and irq_dirty takes the run loop / a translated block to sharc_core_step, which
 * writes Ia and runs the next instruction through exec() with ureg reads of Ia (sharc_get_ureg:
 * stores and register transfers) returning the old value. An interrupt taken first just writes Ia.
 * Ia == Ib keeps the plain handler. */
SH_FAST static SH_COLD void dag_latch(SharcCore *c, int id, uint32_t v)
{
    c->lat_reg = (uint8_t)id;
    c->lat_val = v;
    c->lat_old = c->i[id];
    c->lat_pend = true;
    c->irq_dirty = true;
}

SH_FAST static SH_COLD uint32_t x_t7e(SharcCore *c, const SharcDec *d)
{
    int cond = d->f[0], is = d->f[1];
    bool cx = cond0(c, cond), cy = cond1(c, cond);
    do_compute(c, d, cx, cy);
    if (cx) dag_latch(c, d->f[3], circ_add(c, is, c->i[is], m_val(c, d->f[2])));
    return d->next;
}

/* the anomaly's BITREV: the enhanced bit-reverse exists only as type 19 "Ia = BITREV(Ib, data32)"
 * (PGR 6-14 "Enhanced Bit-Reverse Instruction", type 19a), so that is the form the list names; it
 * latches like x_t7e (Ia != Ib). */
SH_FAST static SH_COLD uint32_t x_t19e(SharcCore *c, const SharcDec *d)
{
    dag_latch(c, d->f[2], bitrev32(c->i[d->f[1]] + d->imm));
    return d->next;
}


/* ---- type 25a CJUMP: imm = target ---- */
SH_FAST static inline __attribute__((always_inline)) uint32_t x_cjump(SharcCore *c, const SharcDec *d)
{
    c->r[0][2] = c->i[6];
    c->i[6] = c->i[7];
    do_branch(c, (uint32_t)d->imm, true, false, false, false);
    return c->npc;
}

SH_FAST static inline __attribute__((always_inline)) uint32_t x_rframe(SharcCore *c, const SharcDec *d)
{
    (void)d;
    uint32_t i6 = c->i[6];
    c->i[7] = i6;
    c->i[6] = is_nw(i6) ? nw_read(c, i6) : core_read32(c, i6);
    return d->next;
}

/* ---- type 6a: cond shift imm, no move ---- */
SH_FAST static inline __attribute__((always_inline)) uint32_t x_t6a(SharcCore *c, const SharcDec *d)
{
    int cond = BITS(d->op, 37, 33);
    bool cx = cond_x(c, cond), cy = cond == 31 || cond_pe(c, cond, 1, false);
    shift_imm(c, d->op, cx, cy);
    return d->next;
}

/* choose the handler and predecode the fields (mirrors exec's decode) */
SH_FAST static void dec_select(SharcDec *d, uint32_t pc)
{
    uint64_t op = d->op;
    bool visa = d->visa;
    int len = d->len;
    uint32_t top3 = (op >> 45) & 7;
    uint32_t cf = op & 0x7FFFFF;
    if (visa && ((op >> 16) & 0x7F) == 0x3F && len == 2) cf = 0;
    d->fn = x_generic;
    switch (top3) {
    case 1:
        dec_compute(d, cf);
        d->fn = x_t1;
        return;
    case 2: {
        int u = BIT(op, 44), ii = BITS(op, 43, 41), mm = BITS(op, 40, 38);
        int cond = BITS(op, 37, 33), g = BIT(op, 32), dd = BIT(op, 31), lw = BIT(op, 30);
        int ureg = BITS(op, 29, 23);
        if (g) { ii += 8; mm += 8; }
        d->f[0] = u; d->f[1] = ii; d->f[2] = mm; d->f[3] = cond; d->f[4] = dd; d->f[5] = lw; d->f[6] = ureg;
        dec_compute(d, cf);
        d->roff = plain_off(ureg);
        d->fn = lw ? x_t3 : (ureg >> 4) == 0 ? x_t3r : d->roff ? x_t3p : x_t3;
        return;
    }
    case 3:
        if (!BIT(op, 44)) {
            int ii = BITS(op, 43, 41), g = BIT(op, 40), dd = BIT(op, 39), u = BIT(op, 38);
            if (g) ii += 8;
            d->f[0] = ii; d->f[1] = dd; d->f[2] = u; d->f[3] = BITS(op, 37, 33); d->f[4] = BITS(op, 26, 23);
            d->imm = sext(BITS(op, 32, 27), 6);
            dec_compute(d, cf);
            d->fn = x_t4r;
            return;
        }
        if (!BIT(op, 43)) {
            int src = (BITS(op, 42, 38) << 2) | BITS(op, 32, 31);
            int dst = BITS(op, 29, 23);
            d->f[0] = BITS(op, 37, 33);
            d->imm = src | (dst << 8);
            dec_compute(d, cf);
            d->roff = plain_off(src);
            d->roff2 = plain_off(dst);
            d->fn = d->roff && d->roff2 ? x_t5p : x_t5;
            return;
        }
        return;                         /* type 5 swap: generic */
    case 4:
        if (!BIT(op, 44)) {
            d->fn = x_t6;
            return;
        }
        if (visa && BIT(op, 36)) {
            d->f[0] = BITS(op, 43, 41); d->f[1] = BITS(op, 40, 38); d->f[2] = BIT(op, 37); d->f[3] = BITS(op, 35, 32);
            d->fn = x_t3c;
            return;
        }
        if (visa && BITS(op, 36, 34) == 2) {
            int ii = BITS(op, 43, 41);
            if (BIT(op, 37)) ii += 8;
            d->f[0] = ii; d->f[1] = BIT(op, 40); d->f[2] = BIT(op, 39); d->f[3] = BITS(op, 29, 23);
            d->imm = sext(BITS(op, 22, 16), 7);
            d->roff = plain_off(d->f[3]);
            d->fn = !d->f[2] && d->roff ? x_t15p : x_t15b;
            return;
        }
        {
            int ii = BITS(op, 43, 41), mm = BITS(op, 40, 38);
            if (BIT(op, 37)) { ii += 8; mm += 8; }
            d->f[0] = ii; d->f[1] = mm;
            if (visa && BITS(op, 36, 34) == 1) d->imm = sext(BITS(op, 31, 16), 16);
            else d->imm = (int32_t)(uint32_t)op;
            d->fn = x_t16;
            return;
        }
    case 5: {
        int ii = BITS(op, 43, 41);
        if (BIT(op, 44)) ii += 8;
        d->f[0] = ii; d->f[1] = BIT(op, 40); d->f[2] = BIT(op, 39); d->f[3] = BITS(op, 38, 32);
        d->imm = (int32_t)(uint32_t)op;
        d->roff = plain_off(d->f[3]);
        d->fn = !d->f[2] && d->roff ? x_t15p : x_t15a;
        return;
    }
    case 6:
        if (visa && !BIT(op, 44)) {
            dec_compute(d, short_compute(BITS(op, 43, 32)));
            d->fn = x_comp;
            return;
        }
        return;                         /* type 10: generic */
    case 7:
        return;
    default:
        break;
    }
    uint32_t sub = (op >> 40) & 0x1F;
    if (sub >= 0x10 && sub <= 0x13) {
        d->f[0] = BIT(op, 40); d->f[1] = BIT(op, 39); d->f[2] = BITS(op, 38, 32);
        d->imm = (int32_t)(uint32_t)op;
        d->roff = plain_off(d->f[2]);
        d->fn = !d->f[1] && d->roff ? x_t14p : x_t14;
        return;
    }
    switch (sub) {
    case 0x00:
        if (!BIT(op, 39)) d->fn = x_nop;      /* NOP / EMUIDLE (IDLE: generic) */
        return;
    case 0x01:
        if (visa && BIT(op, 39)) {
            dec_compute(d, BITS(op, 38, 16));
            d->fn = x_comp;
            return;
        }
        d->f[0] = BITS(op, 37, 33);
        dec_compute(d, cf);
        d->fn = x_t2a;
        return;
    case 0x02:
        d->fn = x_t6a;
        return;
    case 0x04: {
        int g = BIT(op, 38);
        int is = BITS(op, 32, 30), mm = BITS(op, 29, 27), idis = BITS(op, 26, 24);
        if (g) { is += 8; mm += 8; }
        d->f[0] = BITS(op, 37, 33); d->f[1] = is; d->f[2] = mm; d->f[3] = (is & 8) | ((is ^ idis) & 7);
        dec_compute(d, cf);
        d->fn = idis ? x_t7e : x_t7;          /* Ia != Ib: anomaly 15000010 */
        return;
    }
    case 0x06: case 0x07:
        d->f[0] = BIT(op, 39); d->f[1] = BIT(op, 38); d->f[2] = BITS(op, 37, 33); d->f[3] = BIT(op, 26);
        d->f[4] = BIT(op, 24);
        d->imm = sub == 0x06 ? (int32_t)BITS(op, 23, 0) : (int32_t)(pc + sext(BITS(op, 23, 0), 24));
        d->fn = x_t8;
        return;
    case 0x08: case 0x09:
        d->f[0] = BIT(op, 39); d->f[1] = BIT(op, 38); d->f[2] = BITS(op, 37, 33); d->f[3] = BIT(op, 26);
        d->f[4] = visa && len == 2 ? 0 : BIT(op, 25); d->f[5] = BIT(op, 24); d->f[6] = sub;
        d->imm = (int32_t)(pc + sext(BITS(op, 32, 27), 6));
        dec_compute(d, cf);
        d->fn = x_t9;
        return;
    case 0x0A: case 0x0B:
        if (visa && BIT(op, 39) && len == 1) {
            d->f[1] = BIT(op, 38); d->f[0] = BITS(op, 37, 33); d->f[2] = 0; cf = 0;
        } else {
            d->f[0] = BITS(op, 37, 33); d->f[1] = BIT(op, 26); d->f[2] = BIT(op, 25);
        }
        d->f[3] = sub;
        dec_compute(d, cf);
        d->fn = x_t11;
        return;
    case 0x0F: {
        int ureg = BITS(op, 38, 32);
        d->f[0] = ureg;
        if (visa && BIT(op, 39)) d->imm = sext(BITS(op, 31, 16), 16);
        else d->imm = (int32_t)(uint32_t)op;
        d->fn = (ureg >> 4) == 0 ? x_t17r : x_t17;
        return;
    }
    case 0x16: {
        int g = BIT(op, 38), idis = BITS(op, 37, 35), is = BITS(op, 34, 32);
        if (g) is += 8;
        d->f[0] = BIT(op, 39); d->f[1] = is; d->f[2] = (is & 8) | ((is ^ idis) & 7);
        d->imm = (int32_t)(uint32_t)op;
        /* anomaly 15000010: Ia = BITREV(Ib, data32), Ia != Ib, latches (x_t19e); Ia = MODIFY(Ib,
         * data32) does not (see x_t7e) */
        d->fn = BIT(op, 39) && idis ? x_t19e : x_t19;
        return;
    }
    case 0x18:
        d->imm = (int32_t)(BIT(op, 38) ? pc + sext(BITS(op, 23, 0), 24) : BITS(op, 23, 0));
        d->fn = x_cjump;
        return;
    case 0x19:
        d->fn = x_rframe;
        return;
    default:
        return;
    }
}


/* handler numbers for the threaded dispatch (order = HLIST) */
#define HLIST(X) X(generic) X(t1) X(t3) X(t3r) X(t3p) X(t4) X(t4r) X(t5) X(t5p) X(t6) X(t3c) X(t15b) X(t15p) X(t16) X(comp) X(t2a) X(t14) X(t14p) X(nop) X(t8) X(t9) X(t11) X(t17) X(t17r) X(t19) X(t7) X(cjump) X(rframe) X(t6a) X(t7e) X(t19e)
enum { HID_none_ = 0,
#define HIDN(n) HID_##n,
    HLIST(HIDN)
#undef HIDN
};
#define XTAB(n) x_##n,
static const SharcXfn x_tab[] = { HLIST(XTAB) };
#undef XTAB

SH_FAST static uint8_t hid_of(SharcXfn f)
{
    for (unsigned k = 0; k < sizeof(x_tab) / sizeof(x_tab[0]); k++) {
        if (x_tab[k] == f) return k + 1;
    }
    return 1;   /* generic */
}

SH_FAST static void dec_build(SharcCore *c, uint32_t pc, SharcDec *d)
{
    int len;
    uint64_t op = sharc_fetch(c, pc, &len);
    memset(d, 0, sizeof(*d));
    d->op = op;
    d->len = len;
    d->visa = is_visa_pc(pc);
    d->next = pc + len;
    dec_select(d, pc);
    d->hid = hid_of((SharcXfn)d->fn);
    d->pxm = d->hid == HID_generic || (d->hid == HID_t3 && d->f[6] == 0x6B) ||
             (d->hid == HID_t14 && d->f[2] == 0x6B) || (d->hid == HID_t15b && d->f[3] == 0x6B);
    if (__builtin_expect(c->a24_on | c->a24_lazy, 0) && d->visa && pc + 2 < SHARC_EXT_BASE) {
        /* anomaly 15000024 statistics: did the fetch see stale words? */
        for (int q = 0; q < len; q++) {
            if (a24_parcel(c, pc + q - SHARC_SW_BASE) != c->blk[0][pc + q - SHARC_SW_BASE]) {
                c->anom_cnt[2]++;
                break;
            }
        }
    }
}

/* the first VISA decode from a chunk: its words become the fetcher's committed view */
SH_FAST static __attribute__((noinline, cold)) void a24_mark(SharcCore *c, uint32_t o)
{
    struct SharcA24 *A = a24_get(c);
    uint32_t ch[2] = { o >> 6, (o + 2) >> 6 };
    for (int k = 0; k < 2; k++) {
        if (c->codemap_real[ch[k]] & CM_VISA) continue;
        memcpy(&A->shadow[ch[k] << 6], &c->blk[0][ch[k] << 6], 64 * sizeof(uint16_t));
        c->codemap_real[ch[k]] |= CM_VISA;
    }
}

static SharcDec dec_scratch;

SH_FAST static const SharcDec *dec_fill(SharcCore *c, uint32_t pc, SharcDec *d)
{
    if (c->dec_nlist >= (1u << 22)) {
        /* re-decodes (self-modified stubs) grow the list: start over */
        sharc_core_flush_dcache(c);
    }
    if (__builtin_expect(c->a24_lazy, 0) && mem_block(pc) != c->a24_lb) {
        a24_full_start(c);              /* anomaly 15000024: the core left the lazily tracked block */
    }
    dec_build(c, pc, d);
    d->gen = c->dec_gen;
    d->aot = aot_lookup_verify(c, pc);
    if (c->dec_nlist == c->dec_caplist) {
        c->dec_caplist = c->dec_caplist ? 2 * c->dec_caplist : 65536;
        c->dec_list = realloc(c->dec_list, c->dec_caplist * sizeof(uint32_t));
    }
    c->dec_list[c->dec_nlist++] = (uint32_t)(d - c->dec);
    /* mark the parcels this entry was decoded from */
    uint32_t o;
    if (pc >= SHARC_SW_BASE) {
        o = pc - SHARC_SW_BASE;
    } else {
        uint32_t w = pc - SHARC_NW_BASE;
        o = ((w >> 17) & 3) * SHARC_BLK_SHORTS + (w & 0x1FFFF) * 3;
    }
    if (o + 2 < SHARC_NBLK * SHARC_BLK_SHORTS) {
        uint8_t *cm = c->codemap_real;
        cm[o >> 6] |= CM_CODE;
        cm[(o + 2) >> 6] |= CM_CODE;
        if (pc >= SHARC_SW_BASE && !(cm[o >> 6] & cm[(o + 2) >> 6] & CM_VISA)) a24_mark(c, o);
        if (__builtin_expect(c->codemap != cm, 0)) {   /* the 15000024 tracking map */
            c->codemap[o >> 6] |= CM_CODE;
            c->codemap[(o + 2) >> 6] |= CM_CODE;
        }
    }
    return d;
}

SH_FAST static inline const SharcDec *dec_get(SharcCore *c, uint32_t pc)
{
    uint32_t idx = pc - DEC_BASE;
    if (__builtin_expect(idx < DEC_N, 1)) {
        SharcDec *d = &c->dec[idx];
        if (__builtin_expect(d->gen == c->dec_gen, 1)) {
            return d;
        }
        return dec_fill(c, pc, d);
    }
    dec_build(c, pc, &dec_scratch);    /* code outside internal memory: not cached */
    return &dec_scratch;
}

/* loop-end test after the instruction at c->pc (d) */
SH_FAST static inline void loop_end(SharcCore *c, const SharcDec *d)
{
    int term = c->lstk_term[c->lsp - 1];
    bool done;
    if (term == 15) {
        done = c->curlcntr == 1;
        if (!done) c->curlcntr--;
    } else if (c->arith_loops && term != 31) {
        unsigned h = (c->ast_hp - 4) & 3;       /* after the instruction three before this one */
        done = cond_pe_v(c, c->ast_hist[0][h], term, true);
        if (simd(c)) done = done && cond_pe_v(c, c->ast_hist[1][h], term, true);
    } else {
        done = cond_pe(c, term, 0, true);
        if (simd(c) && term < 31) done = done && cond_pe(c, term, 1, true);
    }
    if (done) {
        pop_loop(c);
        pop_pc(c);
    } else if (c->npc == d->next && !c->db_slots) {
        c->npc = top_pc(c);
    }
}

SH_FAST static bool getenv_aot_off(void)
{
    static int v = -1;
    if (v < 0) {
        v = getenv("SHARC_AOT_OFF") != NULL;    /* A/B: the same binary without the blocks */
    }
    return v;
}

/* ---- ahead-of-time translated blocks -----------------------------------------------------
 * sharc_aot.inc (generated by sharc_core_aot_gen from a profile, `sharc_run --aot-gen`) holds hot
 * straight-line blocks of the program as C: each instruction is the interpreter's own handler
 * called with a static const decoded entry, so the compiler folds every field and the compute
 * call, and there is no dispatch between the instructions. AOT_STEP keeps exactly the run loop's
 * per-instruction rules (loop end, delay slots, interrupt/idle/budget exits), so a block is
 * bit-exact with the interpreter (tools/sharc/ref_check.sh). A block is used only when the words
 * it was generated from are in memory (checked when its first instruction is decoded); a write
 * into a block disables it (aot_kill). Without the file (or with SHARC_NO_AOT) nothing changes.
 */
typedef struct {
    uint64_t end, ni;
    int stop;
} AotCtx;
typedef uint32_t (*AotFn)(SharcCore *c, AotCtx *x);
typedef struct {
    uint32_t head, last_end;        /* covers [head, last_end) */
    uint16_t n;                     /* instructions (the entry needs n + 4 cycles of budget) */
    AotFn fn;
    const uint32_t *pcs;
    const uint64_t *ops;
} AotBlock;

/* circ_add() for a register-cached block: I0..6 / I8..14 only (no sticky bit, no interrupt) */
SH_FAST static inline __attribute__((always_inline)) uint32_t rc_circ(SharcCore *c, int ii, uint32_t base, int32_t mod)
{
    uint32_t ni = base + (uint32_t)mod;
    uint32_t L = c->l[ii];
    if (__builtin_expect(L != 0, 0) && (c->mode1 & M1_CBUFEN)) {
        uint32_t B = c->b[ii];
        if (mod >= 0) {
            while (ni >= B + L && ni - L >= B) ni -= L;
        } else {
            while (ni < B) ni += L;
        }
    }
    return ni;
}

/* rc_circ for I7 / I15 (regions): a wrap sets CB7S / CB15S in the region's STKYx and latches the
 * CB7I / CB15I interrupt, as circ_add does; the region leaves after the instruction when that
 * made the core irq_dirty (the interpreter takes the interrupt at that boundary) */
SH_FAST static inline __attribute__((always_inline)) uint32_t rc_circ_cb(SharcCore *c, int ii, uint32_t base,
                                                                 int32_t mod, uint32_t *st)
{
    uint32_t ni = base + (uint32_t)mod;
    uint32_t L = c->l[ii];
    if (__builtin_expect(L != 0, 0) && (c->mode1 & M1_CBUFEN)) {
        uint32_t B = c->b[ii];
        bool wrap = false;
        if (mod >= 0) {
            while (ni >= B + L && ni - L >= B) { ni -= L; wrap = true; }
        } else {
            while (ni < B) { ni += L; wrap = true; }
        }
        if (wrap) {
            if (ii == 7) { *st |= ST_CB7S; sharc_core_raise(c, SH_INT_CB7); }
            if (ii == 15) { *st |= ST_CB15S; sharc_core_raise(c, SH_INT_CB15); }
        }
    }
    return ni;
}

/* loop_end() after the last instruction of a register-cached block (SISD, no delay slot, the
 * instruction went on to its next address), with the block's ASTATx and STKYx (the stack pops set
 * LSEM / PCEM and clear PCFL in it): true = back to the top */
SH_FAST static inline bool rc_loop_end(SharcCore *c, uint32_t as, uint32_t *st)
{
    int term = c->lstk_term[c->lsp - 1];
    bool done;
    if (term == 15) {
        done = c->curlcntr == 1;
        if (!done) c->curlcntr--;
    } else {
        done = cond_pe_v(c, as, term, true);
    }
    if (done) {
        c->stky[0] = *st;
        pop_loop(c);
        pop_pc(c);
        *st = c->stky[0];
    }
    return !done;
}

/* rc_loop_end for a SIMD block: the termination condition holds on both PEs (loop_end) */
SH_FAST static inline bool rc_loop_end_y(SharcCore *c, uint32_t as, uint32_t asy, uint32_t *st)
{
    int term = c->lstk_term[c->lsp - 1];
    bool done;
    if (term == 15) {
        done = c->curlcntr == 1;
        if (!done) c->curlcntr--;
    } else {
        done = cond_pe_v(c, as, term, true);
        if (term < 31) done = done && cond_pe_v(c, asy, term, true);
    }
    if (done) {
        c->stky[0] = *st;
        pop_loop(c);
        pop_pc(c);
        *st = c->stky[0];
    }
    return !done;
}

/* IDLE has just executed at the PC before `npc`: count its delay slot and remember the next slot
 * as fetched (see idle_slot_ok); returns the PC to wait at */
SH_FAST static SH_COLD uint32_t idle_in_slots(SharcCore *c, int had_db, uint32_t npc)
{
    if (had_db) {
        if (--c->db_slots == 0) {
            return c->db_target;
        }
        int l;
        c->idle_slot_op = sharc_fetch(c, npc, &l);
        c->idle_slot_len = l;
        c->idle_slot_pc = npc;
        c->idle_slot_ok = true;
    }
    return npc;
}

SH_FAST static SH_COLD uint32_t aot_loop_end(SharcCore *c, const SharcDec *d, uint32_t npc)
{
    c->npc = npc;
    loop_end(c, d);
    return c->npc;
}

/* Translated blocks inline the handlers of their non-template steps. SHARC_AOT_OOL_H calls them
 * out of line instead (one copy of each handler, a direct call): that cut the generated code from
 * 893 to 758 KB at 75 % coverage but cost 4-5 % DSP run cpu in QEMU (2026-11-23, load 9). */
/* out-of-line copies of the handlers (one each): steps of cold handler blocks call them */
#define XODEF(n) SH_FAST static __attribute__((noinline, unused)) uint32_t xo_x_##n(SharcCore *c, const SharcDec *d) \
    { return x_##n(c, d); }
HLIST(XODEF)
#undef XODEF
#ifndef SHARC_AOT_OOL_H
#define AOT_H(H) H
#else
#define AOT_H(H) xo_##H
#endif

/* a "plain" step: the handler reads neither c->pc nor c->npc. c->cycles is written first: a move
 * to an IOP register reads it (sharc_iop.c iop_now: event times), and a block entered or not
 * (budget) must not change those times (thread mode: runs are cut at host-timed points) */
#define AOT_STEP(I, PC, NX, H, D) do { \
        c->cycles = cyc; \
        npc = AOT_H(H)(c, &(D)); \
        cyc++; \
        if (__builtin_expect((PC) == c->lend, 0)) npc = aot_loop_end(c, &(D), npc); \
        if (__builtin_expect(npc != (NX) || c->irq_dirty || c->aot_killed, 0)) { \
            ni_ = (I) + 1; goto aot_exit; \
        } \
    } while (0)
#define AOT_STEPD(I, PC, NX, H, D) do { \
        int hd_ = c->db_slots; \
        c->cycles = cyc; \
        npc = AOT_H(H)(c, &(D)); \
        cyc++; \
        if (__builtin_expect((PC) == c->lend, 0)) npc = aot_loop_end(c, &(D), npc); \
        if (hd_ && --c->db_slots == 0) npc = c->db_target; \
        if (__builtin_expect(npc != (NX) || c->irq_dirty || c->aot_killed, 0)) { \
            ni_ = (I) + 1; goto aot_exit; \
        } \
    } while (0)
#define AOT_STEPXD(I, PC, NX, H, D) do { \
        int hd_ = c->db_slots; \
        c->cycles = cyc; \
        c->pc = (PC); \
        c->npc = (NX); \
        npc = AOT_H(H)(c, &(D)); \
        cyc = c->cycles + 1; \
        if (__builtin_expect(c->idle, 0)) { x->stop = 1; ni_ = (I) + 1; goto aot_exit; } \
        if (__builtin_expect((PC) == c->lend, 0)) npc = aot_loop_end(c, &(D), npc); \
        if (hd_ && --c->db_slots == 0) npc = c->db_target; \
        if (__builtin_expect(npc != (NX) || c->irq_dirty || c->halted || c->aot_killed, 0)) { \
            ni_ = (I) + 1; goto aot_exit; \
        } \
    } while (0)
/* a step whose handler may look at the core's PC / cycle counter or change them (branches,
 * generic ureg moves, exec) */
#define AOT_STEPX(I, PC, NX, H, D) do { \
        c->cycles = cyc; \
        c->pc = (PC); \
        c->npc = (NX); \
        npc = AOT_H(H)(c, &(D)); \
        cyc = c->cycles + 1; \
        if (__builtin_expect(c->idle, 0)) { x->stop = 1; ni_ = (I) + 1; goto aot_exit; } \
        if (__builtin_expect((PC) == c->lend, 0)) npc = aot_loop_end(c, &(D), npc); \
        if (__builtin_expect(npc != (NX) || c->irq_dirty || c->halted || c->aot_killed, 0)) { \
            ni_ = (I) + 1; goto aot_exit; \
        } \
    } while (0)

#if defined(__has_include) && !defined(SHARC_NO_AOT)
#if __has_include("sharc_aot.inc")
#include "sharc_aot.inc"
#define SHARC_HAVE_AOT 1
#endif
#endif
#ifndef SHARC_HAVE_AOT
static const AotBlock aot_blocks[1];
#define AOT_NBLOCKS 0
#endif

/* the block whose range holds pc, or -1 (blocks are sorted and disjoint) */
SH_FAST static int aot_find(uint32_t pc)
{
    int lo = 0, hi = (int)AOT_NBLOCKS - 1;
    while (lo <= hi) {
        int m = (lo + hi) / 2;
        if (pc < aot_blocks[m].head) hi = m - 1;
        else if (pc >= aot_blocks[m].last_end) lo = m + 1;
        else return m;
    }
    return -1;
}

/* decode time: the block starting at pc, if memory holds the words it was made from */
SH_FAST static uint16_t aot_lookup_verify(SharcCore *c, uint32_t pc)
{
    int b = aot_find(pc);
    if (b < 0 || aot_blocks[b].head != pc || c->fpi_noaot || getenv_aot_off()) {
        return 0;
    }
    if (__builtin_expect(c->a24_on, 0)) {
        c->a24->refused = true;         /* stepping while the VISA write FIFO is tracked */
        return 0;
    }
    const AotBlock *k = &aot_blocks[b];
    for (unsigned i = 0; i < k->n; i++) {
        int len;
        if (sharc_fetch(c, k->pcs[i], &len) != k->ops[i]) {
            return 0;
        }
    }
    return (uint16_t)(b + 1);
}

/* a write hit pc: disable the block holding it (re-verified when its head is decoded again) */
SH_FAST static void aot_kill(SharcCore *c, uint32_t pc)
{
    int b = aot_find(pc);
    if (b >= 0) {
        SharcDec *h = &c->dec[aot_blocks[b].head - DEC_BASE];
        h->aot = 0;
        h->hid = 0;
        h->gen = 0;
        c->aot_killed = true;           /* a running block must stop after this write */
    }
}

/* ---- the generator (offline tool, called by sharc_run --aot-gen) ---- */
#define XNAME(n) "x_" #n,
static const char *const x_names[] = { HLIST(XNAME) };
#undef XNAME

SH_FAST static const char *cfn_name(void *f)
{
#define CN(n) if (f == (void *)n) return #n;
    CN(cfn_generic) CN(cfn_dual) CN(cfn_alu) CN(cfn_mul) CN(cfn_shift) CN(cfn_fmul) CN(cfn_mf18)
    CN(cfn_mf19)
#define CA(OP) CN(cfn_alu_##OP)
    CA(01) CA(02) CA(0A) CA(21) CA(29) CA(2A) CA(40) CA(41) CA(42) CA(43) CA(81) CA(82) CA(8A)
    CA(A1) CA(CA) CA(10) CA(22) CA(25) CA(26) CA(C1) CA(89) CA(B0) CA(05) CA(06)
#undef CA
#undef CN
    return NULL;
}

/* set by the region emitter: I7/I15 circular updates in line (rc_circ_cb) instead of a guard;
 * rc_cb_used: the instruction just emitted has one (it may raise CB7I / CB15I) */
static bool rc_cb_ok, rc_cb_used;

SH_FAST static void rc_circ_text(char *out, int dst, int ii, const char *base, const char *mod)
{
    if (rc_cb_ok && (ii & 7) == 7) {
        sprintf(out, "I[%d] = rc_circ_cb(c, %d, %s, %s, &st);", dst, ii, base, mod);
        rc_cb_used = true;
    } else {
        sprintf(out, "I[%d] = rc_circ(c, %d, %s, %s);", dst, ii, base, mod);
    }
}

SH_FAST static bool is_djump(const SharcDec *d)
{
    return !strcmp(x_names[d->hid - 1], "x_t8") && d->f[3] && !d->f[0] && !d->f[1] && !d->f[4];
}

SH_FAST static bool hid_branchy(int hid)
{
    const char *n = x_names[hid - 1];
    return !strcmp(n, "x_generic") || !strcmp(n, "x_t8") || !strcmp(n, "x_t9") ||
           !strcmp(n, "x_t11") || !strcmp(n, "x_cjump");
}

/* handlers that only touch registers, DAGs, flags and memory (no PC, PC stack, cycle counter or
 * arbitrary ureg); everything else gets AOT_STEPX */
SH_FAST static bool hid_plain(int hid)
{
    static const char *const plain[] = { "x_t1", "x_t3r", "x_t3p", "x_t4", "x_t4r", "x_t5p", "x_t6",
        "x_t3c", "x_t15p", "x_t16", "x_comp", "x_t2a", "x_t14p", "x_nop", "x_t17r", "x_t19", "x_t7",
        "x_rframe", "x_t6a", "x_t7e", "x_t19e" };
    for (unsigned k = 0; k < sizeof(plain) / sizeof(plain[0]); k++) {
        if (!strcmp(x_names[hid - 1], plain[k])) return true;
    }
    return false;
}

SH_FAST static int cmp_desc_u64pair(const void *a, const void *b)
{
    const uint64_t *x = a, *y = b;     /* [0] = count, [1] = pc */
    return x[0] < y[0] ? 1 : x[0] > y[0] ? -1 : 0;
}

/* ---- register-cached translation (sharc_core_aot_gen, aot_r_* functions) ----------------
 * The guest R0-R15, the used I / M registers, ASTATx and STKYx live in locals for the whole
 * block; computes run the interpreter's own compute code (compute_pe_p, alu_dual) on a PE whose
 * register file and flag words are those locals, so after inlining the compiler keeps them in
 * host registers and every flag rule is the interpreter's. Memory moves check their address
 * before anything of the instruction is committed and hand the instruction to the interpreter
 * when it is not normal-word memory. Forms without a template run as handler steps with the
 * locals written back around them. Block guards (checked at entry, else the handler version
 * aot_f_* runs): the block's mode (SISD, or SIMD below), no circular buffer on the modified I
 * registers, no delay slot, no watch, the loop end outside the block.
 *
 * SIMD versions (rc_simd; a block that the profile saw mostly with MODE1.PEYEN set): PEy's S
 * registers, ASTATy and STKYy are locals too (S[], asy, sty, the PE py), and every template does
 * what the interpreter does for both PEs (PGR "SIMD mode", tables 4-40..4-44):
 * - the condition is evaluated on each PE (cx from ASTATx, cy from ASTATy), before the compute;
 *   the compute runs on PEx if cx and on PEy if cy;
 * - a memory move of a register with a complement (R n <-> S n) moves the complement at the
 *   implicit address ea + k (k = 1 for normal words) if cy; a load through I1 / I9 with
 *   MODE1.BDCST1 / BDCST9 reads PEy's word at ea (broadcast); I / M / L registers have no
 *   complement and move on PEx only; the DAG is updated when either PE moves;
 * - ureg = ureg writes the complement of the destination with the complement of the source (or
 *   the source itself when it has none); ureg = data writes the complement as well;
 * - branches and DO loop terminations need the condition on both PEs (except TRUE / LCE / the
 *   FLAG inputs for branches and FOREVER for loops, as cond_branch / loop_end).
 * Bit reverse (MODE1.BR0 / BR8) needs no guard: a post-modify access through I0 / I8 uses the
 * bit-reversed address (dag_post), the other templates do not depend on it. */

/* set while a SIMD version is emitted (and while its block is scanned) */
static bool rc_simd;

/* the next instruction of the block (NULL after the last): an enhanced MODIFY / BITREV with Ia != Ib
 * (type 7, x_t7e, anomaly 15000010) runs in line only when that instruction cannot read Ia as
 * transfer data (a ureg source), so the immediate write equals the latch (the guards keep loop ends out of the block but its last
 * instruction); otherwise it is a handler step, which latches and leaves the block */
static const SharcDec *rc_next_d;

SH_FAST static bool rc_reads_i(const SharcDec *nd, int ia)
{
    const char *m = x_names[nd->hid - 1];
    if (!strcmp(m, "x_nop") || !strcmp(m, "x_comp") || !strcmp(m, "x_t2a") || !strcmp(m, "x_t17r") ||
        !strcmp(m, "x_t17"))
        return false;                               /* computes on R / S, immediate loads */
    if (!strcmp(m, "x_t3r") || !strcmp(m, "x_t4r") || !strcmp(m, "x_t7") || !strcmp(m, "x_t7e") ||
        !strcmp(m, "x_t19e") ||
        !strcmp(m, "x_t19"))
        return false;                               /* I only as address / DAG operand, R data */
    if (!strcmp(m, "x_t3p"))                        /* f[4] = store, f[6] = the moved ureg */
        return nd->f[4] && nd->f[6] == (0x10 | ia);
    return true;
}

SH_FAST static int rc_reg(int code, bool write, char *buf, uint32_t *imask, uint32_t *mmask)
{
    int g = (code >> 4) & 7, n = code & 15;
    switch (g) {
    case 0: sprintf(buf, "R[%d]", n); return 1;
    case 1: sprintf(buf, "I[%d]", n); *imask |= 1u << n; return 1;
    case 2: sprintf(buf, "M[%d]", n); *mmask |= 1u << n; return 1;
    case 3: if (write) return 0; sprintf(buf, "c->l[%d]", n); return 1;
    case 5: if (rc_simd) sprintf(buf, "S[%d]", n); else sprintf(buf, "c->r[1][%d]", n); return 1;
    default: return 0;
    }
}

/* the complementary register of a plain register in a SIMD version (ureg_comp: R n <-> S n; I, M
 * and L have none) */
SH_FAST static bool rc_comp(int code, char *buf)
{
    int g = (code >> 4) & 7, n = code & 15;
    if (!rc_simd) return false;
    if (g == 0) { sprintf(buf, "S[%d]", n); return true; }
    if (g == 5) { sprintf(buf, "R[%d]", n); return true; }
    return false;
}

SH_FAST static void rc_cond(int cond, char *buf)
{
    if (cond == 31) strcpy(buf, "1");
    else sprintf(buf, "cond_pe_v(c, as, %d, false)", cond);
}

/* PEy's condition (SIMD versions) */
SH_FAST static void rc_condy(int cond, char *buf)
{
    if (cond == 31) strcpy(buf, "1");
    else sprintf(buf, "cond_pe_v(c, asy, %d, false)", cond);
}

/* a branch condition (cond_branch): in SIMD both PEs, except TRUE, NOT LCE and the FLAG inputs */
SH_FAST static void rc_condb(int cond, char *buf)
{
    if (!rc_simd || cond == 31 || cond == 15 || (cond >= 9 && cond <= 12)) rc_cond(cond, buf);
    else sprintf(buf, "(cond_pe_v(c, as, %d, false) && cond_pe_v(c, asy, %d, false))", cond, cond);
}

/* the compute on PE `pe` ("p" = PEx, "py" = PEy) */
SH_FAST static void rc_compute_pe(FILE *f, uint32_t cf, const char *ind, const char *pe)
{
    if (!cf) return;
    if (!(cf & 0x400000) && ((cf >> 20) & 3) == 0 && (((cf >> 16) & 0xF) == 7 || ((cf >> 16) & 0xF) == 15)) {
        fprintf(f, "%salu_dual_v(&%s, %d, %u, %u, %s[%u], %s[%u]);\n", ind, pe, (int)BIT(cf, 19), (cf >> 8) & 15,
                (cf >> 12) & 15, pe[1] ? "S" : "R", (cf >> 4) & 15, pe[1] ? "S" : "R", cf & 15);
        return;
    }
    fprintf(f, "%scompute_pe_p(&%s, 0x%x, true);\n", ind, pe, cf);
}

SH_FAST static void rc_compute(FILE *f, uint32_t cf, const char *ind)
{
    rc_compute_pe(f, cf, ind, "p");
}

/* the compute of a conditional instruction: PEx's under cx, in SIMD PEy's under cy */
SH_FAST static void rc_compute_xy(FILE *f, uint32_t cf, const char *ind)
{
    if (!f || !cf) return;
    if (!rc_simd) {
        rc_compute(f, cf, ind);
        return;
    }
    char in2[32];
    snprintf(in2, sizeof(in2), "%s    ", ind);
    fprintf(f, "%sif (cx) {\n", ind);
    rc_compute_pe(f, cf, in2, "p");
    fprintf(f, "%s}\n%sif (cy) {\n", ind, ind);
    rc_compute_pe(f, cf, in2, "py");
    fprintf(f, "%s}\n", ind);
}

/* the template for one instruction, or 0 (handler step). k = index, last = last in the block */
SH_FAST static int rc_emit_insn(FILE *f, const SharcDec *d, uint32_t pc, int k, bool last, uint32_t *imask,
                        uint32_t *mmask, uint32_t *modmask, bool dry)
{
    const char *n = x_names[d->hid - 1];
    char reg[32], cnd[64], cndy[64];
    FILE *o = dry ? NULL : f;
#define P(...) do { if (o) fprintf(o, __VA_ARGS__); } while (0)
    if (!strcmp(n, "x_t7e")) {
        if (!rc_next_d || rc_reads_i(rc_next_d, d->f[3])) return 0;
        n = "x_t7";
    }
    if (!strcmp(n, "x_t19e")) {                     /* Ia = BITREV(Ib, data32): as x_t7e */
        if (!rc_next_d || rc_reads_i(rc_next_d, d->f[2])) return 0;
        n = "x_t19";
    }
    if (!strcmp(n, "x_nop")) {
        P("    cyc++;\n");
        return 1;
    }
    if (!strcmp(n, "x_comp") || !strcmp(n, "x_t2a")) {
        if (!strcmp(n, "x_t2a")) rc_cond(d->f[0], cnd); else strcpy(cnd, "1");
        if (!rc_simd) {
            P("    if (%s) {\n", cnd);
            if (o) rc_compute(o, d->cf, "        ");
            P("    }\n    cyc++;\n");
            return 1;
        }
        if (!strcmp(n, "x_t2a")) rc_condy(d->f[0], cndy); else strcpy(cndy, "1");
        /* both conditions before either compute (a shifter op can move the bit FIFO: SF) */
        P("    {\n        bool cx = %s;\n        bool cy = %s;\n        (void)cy;\n", cnd, cndy);
        rc_compute_xy(o, d->cf, "        ");
        P("    }\n    cyc++;\n");
        return 1;
    }
    if (!strcmp(n, "x_rframe")) {                   /* RFRAME: I7 = I6, I6 = DM(0, I6) */
        *imask |= (1u << 6) | (1u << 7);
        P("    {\n        uint32_t a = I[6];\n"
          "        if (__builtin_expect(!is_nw(a), 0)) { ni_ = %d; npc = 0x%x; goto rc_bail; }\n"
          "        I[7] = a;\n        I[6] = rc_nw_read(c, a);\n        cyc++;\n    }\n", k, pc);
        return 1;
    }
    if (!strcmp(n, "x_t17r")) {
        P("    R[%d] = 0x%xu;\n", d->f[0], (uint32_t)d->imm);
        if (rc_simd) P("    S[%d] = 0x%xu;\n", d->f[0], (uint32_t)d->imm);
        P("    cyc++;\n");
        return 1;
    }
    if (!strcmp(n, "x_t3r") || !strcmp(n, "x_t3p") || !strcmp(n, "x_t4r") || !strcmp(n, "x_t3c") ||
        !strcmp(n, "x_t15p") || !strcmp(n, "x_t14p")) {
        int ii = -1, wr, code, post = 0, cond = 31;
        char addr[96], mod[48], comp[32];
        const char *bdc = NULL;                     /* broadcast load: MODE1 bit */
        uint32_t cf = 0;
        if (!strcmp(n, "x_t3r") || !strcmp(n, "x_t3p")) {
            ii = d->f[1]; wr = d->f[4]; code = d->f[6]; cond = d->f[3]; cf = d->cf;
            sprintf(mod, "M[%d]", d->f[2]); *mmask |= 1u << d->f[2];
            post = d->f[0];
            if (post) sprintf(addr, "I[%d]", ii); else sprintf(addr, "I[%d] + M[%d]", ii, d->f[2]);
            if (ii == 1) bdc = "M1_BDCST1";
            if (ii == 9) bdc = "M1_BDCST9";
        } else if (!strcmp(n, "x_t4r")) {
            ii = d->f[0]; wr = d->f[1]; code = d->f[4]; cond = d->f[3]; cf = d->cf;
            sprintf(mod, "(uint32_t)%d", d->imm);
            post = d->f[2];
            if (post) sprintf(addr, "I[%d]", ii); else sprintf(addr, "I[%d] + (uint32_t)%d", ii, d->imm);
        } else if (!strcmp(n, "x_t3c")) {
            ii = d->f[0]; wr = d->f[2]; code = d->f[3];
            sprintf(mod, "M[%d]", d->f[1]); *mmask |= 1u << d->f[1];
            post = 1;
            sprintf(addr, "I[%d]", ii);
            if (ii == 1) bdc = "M1_BDCST1";
        } else if (!strcmp(n, "x_t15p")) {
            ii = d->f[0]; wr = d->f[1]; code = d->f[3];
            sprintf(addr, "I[%d] + (uint32_t)%d", ii, d->imm);
            mod[0] = 0;
        } else {                                    /* t14p: absolute address */
            uint32_t a = (uint32_t)d->imm;
            if (a - SHARC_NW_BASE >= SHARC_SW_BASE - SHARC_NW_BASE) return 0;
            wr = d->f[0]; code = d->f[2];
            sprintf(addr, "0x%xu", a);
            mod[0] = 0;
        }
        if (!rc_reg(code, !wr, reg, imask, mmask)) return 0;
        bool hy = rc_comp(code, comp);              /* SIMD: PEy moves the complement */
        if (ii >= 0) *imask |= 1u << ii;
        if (post && (ii & 7) == 7) *modmask |= 1u << ii;    /* I7/I15 wraps interrupt: decline */
        rc_cond(cond, cnd);
        P("    {\n        bool cx = %s;\n", cnd);
        if (rc_simd) {
            rc_condy(cond, cndy);
            P("        bool cy = %s;\n", cndy);
        }
        if (wr) P("        uint32_t sv = %s;\n", reg);
        if (wr && hy) P("        uint32_t svy = %s;\n", comp);
        P("        uint32_t a = %s;\n", addr);
        /* post-modify through I0 / I8: the access uses the bit-reversed address with BR0 / BR8 */
        const char *ea = "a";
        if (post && (ii == 0 || ii == 8)) {
            P("        uint32_t ea = (c->mode1 & %s) ? bitrev32(a) : a;\n", ii == 0 ? "M1_BR0" : "M1_BR8");
            ea = "ea";
        }
        P("        if (%s) {\n", rc_simd ? "cx || cy" : "cx");
        if (hy)
            P("            if (__builtin_expect(!is_nw(%s) || !is_nw(%s + 1u), 0)) { ni_ = %d; npc = 0x%x; goto rc_bail; }\n",
              ea, ea, k, pc);
        else
            P("            if (__builtin_expect(!is_nw(%s), 0)) { ni_ = %d; npc = 0x%x; goto rc_bail; }\n", ea, k, pc);
        rc_compute_xy(o, cf, "            ");
        if (post) {
            char mt[96], ct[192];
            snprintf(mt, sizeof(mt), "(int32_t)(%s)", mod);
            rc_circ_text(ct, ii, ii, "a", mt);
            P("            %s\n", ct);
        }
        const char *gx = rc_simd ? "if (cx) " : "";
        if (wr) {
            P("            %src_nw_write(c, %s, sv);\n", gx, ea);
            if (hy) P("            if (cy) rc_nw_write(c, %s + 1u, svy);\n", ea);
        } else {
            P("            %s%s = rc_nw_read(c, %s);\n", gx, reg, ea);
            if (hy && bdc && !wr)
                P("            if (cy) %s = rc_nw_read(c, (c->mode1 & %s) ? %s : %s + 1u);\n", comp, bdc, ea, ea);
            else if (hy)
                P("            if (cy) %s = rc_nw_read(c, %s + 1u);\n", comp, ea);
        }
        P("        }\n        cyc++;\n");
        if (wr) P("        if (__builtin_expect(c->aot_killed, 0)) { ni_ = %d; npc = 0x%x; goto rc_out; }\n",
                  k + 1, d->next);
        P("    }\n");
        return 1;
    }
    if (!strcmp(n, "x_t5p")) {
        char src[32], dst[32], cs[32], cd[32];
        int s_ = d->imm & 0xFF, t_ = (d->imm >> 8) & 0xFF;
        if (!rc_reg(s_, false, src, imask, mmask) || !rc_reg(t_, true, dst, imask, mmask)) return 0;
        rc_cond(d->f[0], cnd);
        if (!rc_simd) {
            P("    {\n        bool cx = %s;\n        uint32_t v = %s;\n        if (cx) {\n", cnd, src);
            if (o) rc_compute(o, d->cf, "            ");
            P("            %s = v;\n        }\n        cyc++;\n    }\n", dst);
            return 1;
        }
        bool hs = rc_comp(s_, cs), hd = rc_comp(t_, cd);
        rc_condy(d->f[0], cndy);
        P("    {\n        bool cx = %s;\n        bool cy = %s;\n        (void)cy;\n        uint32_t v = %s;\n", cnd, cndy, src);
        if (hd && hs) P("        uint32_t vy = %s;\n", cs);
        rc_compute_xy(o, d->cf, "        ");
        P("        if (cx) %s = v;\n", dst);
        if (hd) P("        if (cy) %s = %s;\n", cd, hs ? "vy" : "v");
        P("        cyc++;\n    }\n");
        return 1;
    }
    if (!strcmp(n, "x_t7")) {
        rc_cond(d->f[0], cnd);
        *imask |= (1u << d->f[1]) | (1u << d->f[3]); *mmask |= 1u << d->f[2];
        if ((d->f[1] & 7) == 7) *modmask |= 1u << d->f[1];
        char bt[16], mt[32], ct[192];
        snprintf(bt, sizeof(bt), "I[%d]", d->f[1]);
        snprintf(mt, sizeof(mt), "(int32_t)M[%d]", d->f[2]);
        rc_circ_text(ct, d->f[3], d->f[1], bt, mt);
        if (!rc_simd) {
            P("    if (%s) {\n", cnd);
            if (o) rc_compute(o, d->cf, "        ");
            P("        %s\n    }\n    cyc++;\n", ct);
            return 1;
        }
        rc_condy(d->f[0], cndy);
        P("    {\n        bool cx = %s;\n        bool cy = %s;\n        (void)cy;\n", cnd, cndy);
        rc_compute_xy(o, d->cf, "        ");
        P("        if (cx) { %s }\n    }\n    cyc++;\n", ct);
        return 1;
    }
    if (!strcmp(n, "x_t19")) {
        *imask |= (1u << d->f[1]) | (1u << d->f[2]);
        if (d->f[0]) P("    I[%d] = bitrev32(I[%d] + (uint32_t)%d);\n    cyc++;\n", d->f[2], d->f[1], d->imm);
        else {
            if ((d->f[1] & 7) == 7) *modmask |= 1u << d->f[1];
            char bt[16], mt[32], ct[192];
            snprintf(bt, sizeof(bt), "I[%d]", d->f[1]);
            snprintf(mt, sizeof(mt), "%d", d->imm);
            rc_circ_text(ct, d->f[2], d->f[1], bt, mt);
            P("    %s\n    cyc++;\n", ct);
        }
        return 1;
    }
    if (is_djump(d) && !last) {
        rc_condb(d->f[2], cnd);
        P("    db_tk_ = %s;\n    cyc++;\n", cnd);       /* the slots follow; no extra cycles */
        return 1;
    }
    if (!strcmp(n, "x_t8") && last && !d->f[0] && !d->f[1] && !d->f[3] && !d->f[4]) {
        rc_condb(d->f[2], cnd);
        P("    if (%s) { npc = 0x%x; cyc += 3; } else { npc = 0x%x; cyc++; }\n", cnd, (uint32_t)d->imm, d->next);
        return 1;
    }
    return 0;
#undef P
}

/* emit aot_r_<pc> for the block, or return false when no instruction has a template */

/* ---- register traffic: a translated function copies only the R registers it can touch ---- */
/* The R registers a compute word names (a superset: every field that can select one). Compute
 * (compute_pe_p) reads and writes no others: single function Rn, Rx, Ry; multifunction Rxm, Rym,
 * Rxa, Rya, Rm, Ra, and Rs (bits 19..16, the dual add/subtract's second result). */
SH_FAST static uint32_t cf_rmask(uint32_t cf)
{
    if (cf & 0x400000) {
        return (1u << ((cf >> 6) & 3)) | (1u << (((cf >> 4) & 3) + 4)) | (1u << (((cf >> 2) & 3) + 8)) |
               (1u << ((cf & 3) + 12)) | (1u << ((cf >> 12) & 15)) | (1u << ((cf >> 8) & 15)) |
               (1u << ((cf >> 16) & 15));
    }
    if (((cf >> 20) & 3) == 3) return 0;
    return (1u << ((cf >> 8) & 15)) | (1u << ((cf >> 4) & 15)) | (1u << (cf & 15));
}

/* the registers of one PE a generated function's text touches: X[k] (X = R for PEx, S for PEy),
 * compute_pe_p(&pe, cf), alu_dual_v(&pe, flt, fa, fs, ..) with pe = p / py; anything else that is
 * handed the PE or the array counts as all 16 */
SH_FAST static uint32_t rc_text_mask(const char *t, const char *arr, const char *pe)
{
    uint32_t m = 0;
    size_t al = strlen(arr), pl = strlen(pe);
    char cp[32], dv[32];
    snprintf(cp, sizeof(cp), "compute_pe_p(%s, 0x", pe);
    snprintf(dv, sizeof(dv), "alu_dual_v(%s, ", pe);
    for (const char *q = t; (q = strstr(q, arr)); q += al) {
        if (q > t && (isalnum((unsigned char)q[-1]) || q[-1] == '_' || q[-1] == '>' || q[-1] == '.')) continue;
        char *e;
        long k = strtol(q + al, &e, 10);
        if (e == q + al || *e != ']' || k < 0 || k > 16) return 0xFFFF;
        if (k == 16) continue;          /* the declaration uint32_t R[16] / S[16] */
        m |= 1u << k;
    }
    for (const char *q = t; (q = strstr(q, pe)); q += pl) {
        if (isalnum((unsigned char)q[pl]) || q[pl] == '_') continue;
        const char *b = q;
        if (b > t && b[-1] == '(') b--;
        while (b > t && (isalnum((unsigned char)b[-1]) || b[-1] == '_')) b--;
        if (!strncmp(b, cp, strlen(cp))) {
            m |= cf_rmask((uint32_t)strtoul(b + strlen(cp), NULL, 16));
        } else if (!strncmp(b, dv, strlen(dv))) {
            int flt, fa, fs;
            if (sscanf(b + strlen(dv), "%d, %d, %d,", &flt, &fa, &fs) != 3 || fa < 0 || fa > 15 || fs < 0 || fs > 15)
                return 0xFFFF;
            m |= (1u << fa) | (1u << fs);
        } else {
            return 0xFFFF;
        }
    }
    return m;
}

/* t with every full-array copy ld / sv replaced by copies of the registers in m (malloc'd) */
SH_FAST static char *rc_narrow(const char *t, const char *ld, const char *sv, const char *arr, int pe, uint32_t m)
{
    char lds[512], svs[512];
    int lo = 0, so = 0;
    lds[0] = svs[0] = 0;
    if (m == 0xFFFF) {
        strcpy(lds, ld);
        strcpy(svs, sv);
    } else {
        for (int k = 0; k < 16; k++) {
            if (!(m & (1u << k))) continue;
            lo += sprintf(lds + lo, "%s%s[%d] = c->r[%d][%d];", lo ? " " : "", arr, k, pe, k);
            so += sprintf(svs + so, "%sc->r[%d][%d] = %s[%d];", so ? " " : "", pe, k, arr, k);
        }
        if (!lo) { strcpy(lds, "(void)0;"); strcpy(svs, "(void)0;"); }
    }
    char *out = NULL;
    size_t on = 0;
    FILE *f = open_memstream(&out, &on);
    for (const char *q = t;;) {
        const char *a = strstr(q, ld), *b = strstr(q, sv);
        const char *n = a && (!b || a < b) ? a : b;
        if (!n) { fputs(q, f); break; }
        fwrite(q, 1, n - q, f);
        fputs(n == a ? lds : svs, f);
        q = n + (n == a ? strlen(ld) : strlen(sv));
    }
    fclose(f);
    return out;
}

/* write a generated function, its full-array R (and S) copies narrowed to the registers it touches */
SH_FAST static void rc_flush_masked(FILE *f, const char *t)
{
    bool full = getenv("SHARC_AOT_FULLREGS") != NULL;
    uint32_t mr = full ? 0xFFFF : rc_text_mask(t, "R[", "&p");
    uint32_t ms = full ? 0xFFFF : rc_text_mask(t, "S[", "&py");
    char *a = rc_narrow(t, "memcpy(R, c->r[0], sizeof(R));", "memcpy(c->r[0], R, sizeof(R));", "R", 0, mr);
    char *b = rc_narrow(a, "memcpy(S, c->r[1], sizeof(S));", "memcpy(c->r[1], S, sizeof(S));", "S", 1, ms);
    fputs(b, f);
    free(a);
    free(b);
}

/* the mode part of a version's entry guard (true = decline): a SISD version needs PEYEN clear, a
 * SIMD one PEYEN set. SHARC_AOT_BRGUARD=1 also declines with BR0 / BR8 (the old guard). */
SH_FAST static const char *rc_mode_guard(bool simd)
{
    bool br = getenv("SHARC_AOT_BRGUARD") != NULL;
    if (simd) return br ? "(!(c->mode1 & M1_PEYEN) || (c->mode1 & (M1_BR0 | M1_BR8)))" : "!(c->mode1 & M1_PEYEN)";
    return br ? "(c->mode1 & (M1_PEYEN | M1_BR0 | M1_BR8))" : "(c->mode1 & M1_PEYEN)";
}

/* set while a direct region is emitted: its "locals" are the core's own fields (macros), with no
 * load / write-back */
static bool rc_direct;

/* the locals of a version and their load / write-back (S, ASTATy, STKYy only in SIMD) */
SH_FAST static void rc_locals(FILE *f, bool simd)
{
    if (rc_direct) {
        fprintf(f, "#define R (c->r[0])\n#define I (c->i)\n#define M (c->m)\n#define as (c->astat[0])\n"
                   "#define st (c->stky[0])\n    PE p = { c, 0, R, &as, &st };\n");
        if (simd) fprintf(f, "#define S (c->r[1])\n#define asy (c->astat[1])\n#define sty (c->stky[1])\n"
                             "    PE py = { c, 1, S, &asy, &sty };\n    (void)py;\n");
        return;
    }
    fprintf(f, "    uint32_t R[16], I[16], M[16], as, st;\n    PE p = { c, 0, R, &as, &st };\n");
    if (simd) fprintf(f, "    uint32_t S[16], asy, sty;\n    PE py = { c, 1, S, &asy, &sty };\n    (void)py;\n");
}

SH_FAST static void rc_locals_end(FILE *f, bool simd)
{
    if (!rc_direct) return;
    fprintf(f, "#undef R\n#undef I\n#undef M\n#undef as\n#undef st\n");
    if (simd) fprintf(f, "#undef S\n#undef asy\n#undef sty\n");
}

SH_FAST static void rc_ldst(char *load, char *store, uint32_t imask, uint32_t mmask, bool simd)
{
    int lo = 0, so = 0;
    if (rc_direct) {
        strcpy(load, "    (void)0;");
        strcpy(store, "    (void)0;");
        return;
    }
    lo += sprintf(load + lo, "    memcpy(R, c->r[0], sizeof(R)); as = c->astat[0]; st = c->stky[0];");
    so += sprintf(store + so, "    memcpy(c->r[0], R, sizeof(R)); c->astat[0] = as; c->stky[0] = st;");
    if (simd) {
        lo += sprintf(load + lo, " memcpy(S, c->r[1], sizeof(S)); asy = c->astat[1]; sty = c->stky[1];");
        so += sprintf(store + so, " memcpy(c->r[1], S, sizeof(S)); c->astat[1] = asy; c->stky[1] = sty;");
    }
    for (int k = 0; k < 16; k++) {
        if (imask & (1u << k)) { lo += sprintf(load + lo, " I[%d] = c->i[%d];", k, k); so += sprintf(store + so, " c->i[%d] = I[%d];", k, k); }
        if (mmask & (1u << k)) { lo += sprintf(load + lo, " M[%d] = c->m[%d];", k, k); so += sprintf(store + so, " c->m[%d] = M[%d];", k, k); }
    }
}

/* the DO loop end after a block's last template */
SH_FAST static const char *rc_loop_end_call(bool simd)
{
    return simd ? "rc_loop_end_y(c, as, asy, &st)" : "rc_loop_end(c, as, &st)";
}

static bool rc_emit_block(FILE *f, SharcCore *c, uint32_t head, const uint32_t *pcs, int n);
SH_FAST static bool rc_emit_block_m(FILE *f, SharcCore *c, uint32_t head, const uint32_t *pcs, int n, bool simd)
{
    char *b = NULL;
    size_t bn = 0;
    FILE *m = open_memstream(&b, &bn);
    rc_simd = simd;
    bool r = rc_emit_block(m, c, head, pcs, n);
    rc_simd = false;
    fclose(m);
    rc_flush_masked(f, b);
    free(b);
    return r;
}

/* per-block version (SHARC_AOT_NOREGION), in the mode rc_simd */
SH_FAST static bool rc_emit_block(FILE *f, SharcCore *c, uint32_t head, const uint32_t *pcs, int n)
{
    uint32_t imask = 0, mmask = 0, modmask = 0;
    int nrc = 0;
    bool rc[256];
    for (int i = 0; i < n; i++) {
        const SharcDec *d = dec_get(c, pcs[i]);
        rc_next_d = i + 1 < n ? dec_get(c, pcs[i + 1]) : NULL;
        rc[i] = rc_emit_insn(NULL, d, pcs[i], i, i == n - 1, &imask, &mmask, &modmask, true);
        nrc += rc[i];
    }
    if (nrc * 2 < n) return false;                /* mostly handler steps: keep the handler block */
    if (n >= 3 && is_djump(dec_get(c, pcs[n - 3]))) return false;   /* delayed jump: regions only */
    uint32_t end = dec_get(c, pcs[n - 1])->next;
    bool pure = true;
    for (int i = 0; i < n; i++) pure &= rc[i];
    /* a loop end at the last instruction is handled in the block (a template there tests it
     * itself, a handler step through AOT_STEP); one at an earlier instruction declines */
    bool last_br = rc[n - 1] && !strcmp(x_names[dec_get(c, pcs[n - 1])->hid - 1], "x_t8");
    uint32_t lend_hi = last_br ? end : pcs[n - 1];
    fprintf(f, "\nstatic __attribute__((unused)) uint32_t aot_r_%06x(SharcCore *c, AotCtx *x)\n{\n", head);
    fprintf(f, "    uint32_t npc = 0x%x;\n    unsigned ni_ = 0;\n    uint64_t cyc;\n", head);
    rc_locals(f, rc_simd);
    for (int i = 0; i < n; i++) {
        if (rc[i]) continue;
        const SharcDec *d = dec_get(c, pcs[i]);
        const char *cn = d->cfn ? cfn_name(d->cfn) : NULL;
        fprintf(f, "    static const SharcDec d%d = { .fn = %s, .op = 0x%012llxull, .next = 0x%x, "
                   ".cf = 0x%x, .imm = %d, .cfn = %s%s, .len = %u, .visa = %u, .cop = 0x%x, "
                   ".crn = %u, .crx = %u, .cry = %u, .f = { %u, %u, %u, %u, %u, %u, %u, %u }, "
                   ".roff = %u, .roff2 = %u, .hid = %u };\n",
                i, x_names[d->hid - 1], (unsigned long long)d->op, d->next, d->cf, d->imm,
                cn ? "(void *)" : "", cn ? cn : "NULL", d->len, d->visa, d->cop, d->crn, d->crx,
                d->cry, d->f[0], d->f[1], d->f[2], d->f[3], d->f[4], d->f[5], d->f[6], d->f[7],
                d->roff, d->roff2, d->hid);
    }
    fprintf(f, "    (void)p; (void)I; (void)M;\n    if (0) { goto rc_bail; goto rc_out; goto aot_exit; goto rc_top; goto aot_entry; }\n");
    fprintf(f, "aot_entry:\n");
    fprintf(f, "    if (%s || c->db_slots || sharc_watch_hi || c->imdw ||\n"
               "        (c->lend >= 0x%x && c->lend < 0x%x)", rc_mode_guard(rc_simd), head, lend_hi);
    if (modmask) {
        fprintf(f, " ||\n        ((c->mode1 & M1_CBUFEN) && (0");
        for (int k = 0; k < 16; k++) if (modmask & (1u << k)) fprintf(f, " | c->l[%d]", k);
        fprintf(f, "))");
    }
    fprintf(f, ") {\n        return aot_f_%06x(c, x);\n    }\n    cyc = c->cycles;\n", head);
    char load[2048], store[2048];
    rc_ldst(load, store, imask, mmask, rc_simd);
    fprintf(f, "%s\nrc_top:\n", load);
    bool inrc = true;
    for (int i = 0; i < n; i++) {
        const SharcDec *d = dec_get(c, pcs[i]);
        fprintf(f, "    /* %06x %s */\n", pcs[i], x_names[d->hid - 1]);
        if (rc[i]) {
            if (!inrc) { fprintf(f, "%s\n", load); inrc = true; }
            rc_next_d = i + 1 < n ? dec_get(c, pcs[i + 1]) : NULL;
            rc_emit_insn(f, d, pcs[i], i, i == n - 1, &imask, &mmask, &modmask, false);
        } else {
            if (inrc) { fprintf(f, "%s\n", store); inrc = false; }
            fprintf(f, "    %s(%d, 0x%x, 0x%x, %s, d%d);\n", hid_plain(d->hid) ? "AOT_STEP" : "AOT_STEPX",
                    i, pcs[i], d->next, x_names[d->hid - 1], i);
            /* the templates after it do not test the loop end: leave if it moved there */
            if (i < n - 1)
                fprintf(f, "    if (__builtin_expect(c->lend >= 0x%x && c->lend < 0x%x, 0)) { ni_ = %d; goto aot_exit; }\n",
                        d->next, lend_hi, i + 1);
            if (i == n - 1) fprintf(f, "    (void)0;\n");
        }
        /* the branch template sets npc itself */
        if (rc[i] && strcmp(x_names[d->hid - 1], "x_t8")) fprintf(f, "    npc = 0x%x;\n", d->next);
    }
    if (rc[n - 1] && !last_br)
        fprintf(f, "    if (__builtin_expect(c->lend == 0x%x, 0) && %s) npc = top_pc(c);\n",
                pcs[n - 1], rc_loop_end_call(rc_simd));
    /* go round when the run loop would come straight back here */
    fprintf(f, "    ni_ = %d;\n", n);
    fprintf(f, "    if (npc == 0x%x && !c->irq_dirty && !c->halted && !c->db_slots && !c->aot_killed &&\n"
               "        cyc + %d + 4 < x->end && c->dec[0x%x - DEC_BASE].aot) {\n"
               "        x->ni += %d;\n", head, n, head, n);
    if (pure) fprintf(f, "        goto rc_top;\n    }\n");
    else fprintf(f, "%s        c->cycles = cyc;\n        goto aot_entry;\n    }\n", inrc ? store : "");
    if (inrc) fprintf(f, "    goto rc_out;\n"); else fprintf(f, "    goto aot_exit;\n");
    fprintf(f, "rc_bail:\n    if (!ni_) x->stop = 2;      /* nothing done: interpret the head */\n"
               "rc_out:\n%s\naot_exit:\n    c->cycles = cyc;\n    x->ni += ni_;\n    return npc;\n}\n", store);
    return true;
}

#ifdef SHARC_AOT_BLKSTAT
/* per translated block: entries, instructions (a profiling build of sharc_run) */
static uint64_t aot_bs[AOT_NBLOCKS + 1][2];
void sharc_core_aot_blkstat(FILE *f);
SH_FAST void sharc_core_aot_blkstat(FILE *f)
{
    for (unsigned b = 0; b < AOT_NBLOCKS; b++) {
        if (aot_bs[b][0]) fprintf(f, "BLK %06x n %d entries %llu insns %llu\n", aot_blocks[b].head, aot_blocks[b].n,
                                  (unsigned long long)aot_bs[b][0], (unsigned long long)aot_bs[b][1]);
    }
}
#endif

/* ---- regions: the register-cached blocks of a loop nest in one function ----------------------
 * Blocks whose code lies close together (gap <= RC_GAP parcels/words) are emitted into one
 * function aot_g_<id> with the locals loaded once at entry. At the end of a block the next PC is
 * looked up among the members' heads: a member is entered directly (its guards and the budget
 * checked, the locals kept), anything else leaves through the common write-back. Each member's
 * table entry is a small wrapper aot_r_<head> that checks its guards (else its handler block)
 * and enters the region at its label. The run loop's "interpret the head" decline (x->stop = 2)
 * applies only in the entry block. */
#define RC_GAP 0x40
#define RC_MAX_INSNS 400
#define RC_MAX_MEMBERS 32
#define RC_MEMBERS_CAP 256      /* generator: SHARC_AOT_RCGAP / _RCINSNS / _RCMEMB override the three */

typedef struct {
    uint32_t head, end;
    int n;
    const uint32_t *pcs;
    bool rc[256];
    uint32_t imask, mmask, modmask;
    bool pure, last_br;
    int dj;                             /* index of a delayed jump (its slots end the block), -1 */
    uint32_t lend_hi;
    bool simd;                          /* the SIMD version (rc_simd) */
} RcBlk;

SH_FAST static bool rc_block_scan(SharcCore *c, RcBlk *b)
{
    int nrc = 0;
    b->imask = b->mmask = b->modmask = 0;
    rc_simd = b->simd;
    for (int i = 0; i < b->n; i++) {
        const SharcDec *d = dec_get(c, b->pcs[i]);
        rc_next_d = i + 1 < b->n ? dec_get(c, b->pcs[i + 1]) : NULL;
        b->rc[i] = rc_emit_insn(NULL, d, b->pcs[i], i, i == b->n - 1, &b->imask, &b->mmask, &b->modmask, true);
        nrc += b->rc[i];
    }
    rc_simd = false;
    if (!getenv("SHARC_AOT_CB7GUARD")) b->modmask &= ~((1u << 7) | (1u << 15));
    b->end = dec_get(c, b->pcs[b->n - 1])->next;
    b->pure = nrc == b->n;
    b->last_br = b->rc[b->n - 1] && !strcmp(x_names[dec_get(c, b->pcs[b->n - 1])->hid - 1], "x_t8");
    b->lend_hi = b->last_br ? b->end : b->pcs[b->n - 1];
    b->dj = -1;
    if (b->n >= 3 && is_djump(dec_get(c, b->pcs[b->n - 3]))) {
        /* the slots must be templates (no handler step sees a pending branch); no loop end in it */
        if (!b->rc[b->n - 3] || !b->rc[b->n - 2] || !b->rc[b->n - 1]) return false;
        /* a memory template in a slot may hand its instruction to the interpreter (or stop after
         * a write into code): the region publishes the pending branch to the core first
         * (g_jb / g_jo, rc_emit_region). SHARC_AOT_DJMEMOLD=1: slots of computes / moves / DAG
         * ops only (as before) */
        for (int i = b->n - 2; getenv("SHARC_AOT_DJMEMOLD") && i < b->n; i++) {
            const char *sn = x_names[dec_get(c, b->pcs[i])->hid - 1];
            if (!strncmp(sn, "x_t3", 4) || !strcmp(sn, "x_t4r") || !strcmp(sn, "x_t15p") || !strcmp(sn, "x_t14p"))
                return false;
        }
        b->dj = b->n - 3;
        b->lend_hi = b->end;
    }
    return nrc * 2 >= b->n;
}

SH_FAST static void rc_emit_guard(FILE *f, const RcBlk *b)
{
    fprintf(f, "%s || c->db_slots || sharc_watch_hi || c->imdw || "
               "(c->lend >= 0x%x && c->lend < 0x%x)", rc_mode_guard(b->simd), b->head, b->lend_hi);
    if (b->modmask) {
        fprintf(f, " || ((c->mode1 & M1_CBUFEN) && (0");
        for (int k = 0; k < 16; k++) if (b->modmask & (1u << k)) fprintf(f, " | c->l[%d]", k);
        fprintf(f, "))");
    }
}

/* the guard without the loop end */
SH_FAST static void rc_emit_guard_mode(FILE *f, const RcBlk *b)
{
    fprintf(f, "%s || c->db_slots || sharc_watch_hi || c->imdw", rc_mode_guard(b->simd));
    if (b->modmask) {
        fprintf(f, " || ((c->mode1 & M1_CBUFEN) && (0");
        for (int k = 0; k < 16; k++) if (b->modmask & (1u << k)) fprintf(f, " | c->l[%d]", k);
        fprintf(f, "))");
    }
}

/* Direct or register-cached: a region's locals cost a load of every register it uses at each
 * entry and a write-back at each exit; a direct region works on the core's fields (one memory
 * access per use). The cold ISR / frame code is entered often for few instructions (direct is
 * cheaper), the hot DSP loops run long per entry (locals). Default: direct, except the regions whose
 * first block's head is listed in the file $SHARC_AOT_LOCALS (one hex PC per line, '#' comments;
 * tools/sharc/aot_locals.txt, chosen from per-region perf samples of QEMU runs).
 * SHARC_AOT_DIRECT=all | none | id,id,.. (region numbers) overrides it (experiments). */
SH_FAST static bool rc_direct_pick(int id, uint32_t head)
{
    const char *e = getenv("SHARC_AOT_DIRECT");
    if (!e) {
        static uint32_t loc[1024];
        static int nloc = -1;
        if (nloc < 0) {
            nloc = 0;
            const char *fn = getenv("SHARC_AOT_LOCALS");
            FILE *lf = fn ? fopen(fn, "r") : NULL;
            char ln[256];
            while (lf && fgets(ln, sizeof(ln), lf) && nloc < 1024) {
                char *q;
                unsigned long v = strtoul(ln, &q, 16);
                if (q != ln) loc[nloc++] = (uint32_t)v;
            }
            if (fn && !lf) fprintf(stderr, "aot: cannot read %s\n", fn);
            if (lf) fclose(lf);
        }
        for (int k = 0; k < nloc; k++) if (loc[k] == head) return false;
        return true;
    }
    if (!strcmp(e, "none")) return false;
    if (!strcmp(e, "all")) return true;
    for (const char *q = e; *q;) {
        char *n;
        long v = strtol(q, &n, 10);
        if (n == q) break;
        if (v == id) return true;
        q = *n ? n + 1 : n;
    }
    return false;
}

/* a member that can be entered in the delay slots of a branch (c->db_slots == 2: its first two
 * instructions are the slots): both are templates and neither is a branch */
SH_FAST static bool rc_slots_ok(SharcCore *c, const RcBlk *b)
{
    if (!getenv("SHARC_AOT_SLOTS")) return false;     /* measured slower in dv (2026-11-24): off */
    if (b->n < 2 || !b->rc[0] || !b->rc[1] || b->dj == 0 || b->dj == 1) return false;
    for (int i = 0; i < 2; i++) {
        const SharcDec *d = dec_get(c, b->pcs[i]);
        if (hid_branchy(d->hid) || is_djump(d)) return false;
    }
    return true;
}

/* s with every "goto rc_bail;" / "goto rc_out;" sent to the labels bl / ol */
SH_FAST static void rc_put_relabel(FILE *f, const char *s, const char *bl, const char *ol)
{
    for (;;) {
        const char *a = strstr(s, "goto rc_bail;"), *b = strstr(s, "goto rc_out;");
        const char *n = a && (!b || a < b) ? a : b;
        if (!n) { fputs(s, f); return; }
        fwrite(s, 1, n - s, f);
        fprintf(f, "goto %s;", n == a ? bl : ol);
        s = n + (n == a ? strlen("goto rc_bail;") : strlen("goto rc_out;"));
    }
}

/* g<k>_slots: member k entered with the two delay slots of a branch pending (c->db_slots == 2,
 * from its wrapper or after a member that ended in a delayed RTS / RTI / JUMP handler step). As
 * the run loop: the two instructions (no loop end there: guard), c->db_slots counted down after
 * each, then the branch target; no interrupt is taken in the slots. A template that hands its
 * instruction to the interpreter (rc_bail) or stops after a write into code leaves c->db_slots
 * as the interpreter would have it there. */
SH_FAST static void rc_emit_slots(FILE *f, SharcCore *c, const RcBlk *bl, int nb, int k, bool simd)
{
    const RcBlk *b = &bl[k];
    fprintf(f, "g%d_slots:\n    if (", k);
    rc_emit_guard_mode(f, b);
    fprintf(f, " ||\n        (c->lend >= 0x%x && c->lend <= 0x%x) || cyc + 2 + 4 >= x->end || !c->dec[0x%x - DEC_BASE].aot) {\n"
               "        npc = 0x%x;\n        if (entry == %d) x->stop = 2;      /* from the wrapper: interpret */\n"
               "        goto rc_out;\n    }\n", b->head, b->pcs[1], b->head, b->head, nb + k);
    fprintf(f, "    cb = %d;\n    ni_ = 0;\n    npc = 0x%x;\n", nb + k, b->head);
    for (int i = 0; i < 2; i++) {
        const SharcDec *d = dec_get(c, b->pcs[i]);
        char *t = NULL;
        size_t tn = 0;
        FILE *m = open_memstream(&t, &tn);
        uint32_t im = 0, mm = 0, md = 0;
        rc_cb_ok = !getenv("SHARC_AOT_CB7GUARD");
        rc_cb_used = false;
        rc_simd = simd;
        rc_next_d = i + 1 < b->n ? dec_get(c, b->pcs[i + 1]) : NULL;
        rc_emit_insn(m, d, b->pcs[i], i, i == b->n - 1, &im, &mm, &md, false);
        rc_simd = false;
        rc_cb_ok = rc_cb_used = false;
        fclose(m);
        char lb[32], lo[32];
        snprintf(lb, sizeof(lb), "g%d_sb%d", k, i);
        snprintf(lo, sizeof(lo), "g%d_so%d", k, i);
        fprintf(f, "    /* %06x %s (delay slot %d) */\n", b->pcs[i], x_names[d->hid - 1], i + 1);
        rc_put_relabel(f, t, lb, lo);
        free(t);
        fprintf(f, "    npc = 0x%x;\n", d->next);
        if (i == 0) fprintf(f, "    c->db_slots = 1;\n");
    }
    fprintf(f, "    c->db_slots = 0;\n    npc = c->db_target;\n    x->ni += 2;\n    ni_ = 0;\n"
               "    if (c->irq_dirty || c->halted || c->aot_killed) goto rc_out;\n    switch (npc) {\n");
    for (int j = 0; j < nb; j++) fprintf(f, "    case 0x%x: goto g%d_lite;\n", bl[j].head, j);
    fprintf(f, "    default: goto rc_out;\n    }\n");
    fprintf(f, "g%d_sb0:\n    goto rc_bail;\n"
               "g%d_so0:\n    c->db_slots = 1;\n    goto rc_out;\n"
               "g%d_sb1:\n    goto rc_bail;\n"
               "g%d_so1:\n    c->db_slots = 0;\n    npc = c->db_target;\n    goto rc_out;\n", k, k, k, k);
}

SH_FAST static void rc_emit_region(FILE *f, SharcCore *c, int id, RcBlk *bl, int nb)
{
    uint32_t imask = 0, mmask = 0;
    bool simd = bl[0].simd;                 /* every member has the same mode */
    for (int k = 0; k < nb; k++) { imask |= bl[k].imask; mmask |= bl[k].mmask; }
    char load[2048], store[2048];
    rc_ldst(load, store, imask, mmask, simd);
    fprintf(f, "\n/* region %d: %d blocks %06x..%06x%s%s */\n", id, nb, bl[0].head, bl[nb - 1].end, simd ? ", SIMD" : "",
            rc_direct ? ", direct" : "");
    fprintf(f, "SH_FAST static uint32_t aot_g_%d(SharcCore *c, AotCtx *x, int entry)\n{\n", id);
    fprintf(f, "    uint32_t npc = 0;\n    unsigned ni_ = 0;\n    int cb = entry;\n    bool db_tk_ = false;\n    uint64_t cyc = c->cycles;\n");
    rc_locals(f, simd);
    for (int k = 0; k < nb; k++) {
        for (int i = 0; i < bl[k].n; i++) {
            if (bl[k].rc[i]) continue;
            const SharcDec *d = dec_get(c, bl[k].pcs[i]);
            const char *cn = d->cfn ? cfn_name(d->cfn) : NULL;
            fprintf(f, "    static const SharcDec d%d_%d = { .fn = %s, .op = 0x%012llxull, .next = 0x%x, "
                       ".cf = 0x%x, .imm = %d, .cfn = %s%s, .len = %u, .visa = %u, .cop = 0x%x, "
                       ".crn = %u, .crx = %u, .cry = %u, .f = { %u, %u, %u, %u, %u, %u, %u, %u }, "
                       ".roff = %u, .roff2 = %u, .hid = %u };\n",
                    k, i, x_names[d->hid - 1], (unsigned long long)d->op, d->next, d->cf, d->imm,
                    cn ? "(void *)" : "", cn ? cn : "NULL", d->len, d->visa, d->cop, d->crn, d->crx,
                    d->cry, d->f[0], d->f[1], d->f[2], d->f[3], d->f[4], d->f[5], d->f[6], d->f[7],
                    d->roff, d->roff2, d->hid);
        }
    }
    fprintf(f, "    (void)p; (void)I; (void)M; (void)cb; (void)db_tk_;\n    if (0) { goto rc_bail; goto rc_out; goto aot_exit; }\n");
    for (int k = 0; k < nb; k++) fprintf(f, "    if (0) goto g%d_check;\n    if (0) goto g%d_lite;\n", k, k);
    bool slot_ok[RC_MEMBERS_CAP];
    for (int k = 0; k < nb; k++) {
        slot_ok[k] = rc_slots_ok(c, &bl[k]);
        if (slot_ok[k])
            fprintf(f, "    if (0) { goto g%d_slots; goto g%d_sb0; goto g%d_so0; goto g%d_sb1; goto g%d_so1; }\n", k, k, k, k, k);
        if (bl[k].dj >= 0)
            fprintf(f, "    if (0) { goto g%d_jb1; goto g%d_jo1; goto g%d_jb2; goto g%d_jo2; }\n", k, k, k, k);
    }
    fprintf(f, "%s\n    switch (entry) {\n", load);
    for (int k = 0; k < nb; k++) fprintf(f, "    case %d: goto g%d_top;\n", k, k);
    for (int k = 0; k < nb; k++) if (slot_ok[k]) fprintf(f, "    case %d: goto g%d_slots;\n", nb + k, k);
    fprintf(f, "    default: npc = 0x%x; goto rc_out;\n    }\n", bl[0].head);
    for (int k = 0; k < nb; k++) {
        RcBlk *b = &bl[k];
        int n = b->n;
        /* entered from another member: guards, budget, still valid */
        /* g_check: all guards (after a member with handler steps, which may change the mode,
         * the delay slots or CBUFEN / L); g_lite: after a member of templates only, which change
         * none of those (and IMDW / the watch change only between runs): the loop end, the
         * budget and the block's validity */
        fprintf(f, "g%d_check:\n    if (", k);
        rc_emit_guard_mode(f, b);
        fprintf(f, ") {\n        npc = 0x%x;\n        goto rc_out;\n    }\n", b->head);
        fprintf(f, "g%d_lite:\n    if ((c->lend >= 0x%x && c->lend < 0x%x) ||\n"
                   "        cyc + %d + 4 >= x->end || !c->dec[0x%x - DEC_BASE].aot) {\n"
                   "        npc = 0x%x;\n        goto rc_out;\n    }\n", k, b->head, b->lend_hi, n, b->head, b->head);
        fprintf(f, "g%d_top:\n    cb = %d;\n    ni_ = 0;\n    npc = 0x%x;\n", k, k, b->head);
        bool inrc = true;
        for (int i = 0; i < n; i++) {
            const SharcDec *d = dec_get(c, b->pcs[i]);
            fprintf(f, "    /* %06x %s */\n", b->pcs[i], x_names[d->hid - 1]);
            bool cbx = false;
            if (b->rc[i]) {
                if (!inrc) { fprintf(f, "%s\n", load); inrc = true; }
                uint32_t im = 0, mm = 0, md = 0;
                rc_cb_ok = !getenv("SHARC_AOT_CB7GUARD");
                rc_cb_used = false;
                rc_simd = simd;
                rc_next_d = i + 1 < n ? dec_get(c, b->pcs[i + 1]) : NULL;
                if (b->dj >= 0 && i > b->dj) {
                    /* a delay slot of the block's JUMP (DB): its exits go through g_jb / g_jo */
                    char *t = NULL;
                    size_t tn = 0;
                    FILE *m = open_memstream(&t, &tn);
                    rc_emit_insn(m, d, b->pcs[i], i, i == n - 1, &im, &mm, &md, false);
                    fclose(m);
                    char lb[32], lo[32];
                    snprintf(lb, sizeof(lb), "g%d_jb%d", k, i - b->dj);
                    snprintf(lo, sizeof(lo), "g%d_jo%d", k, i - b->dj);
                    rc_put_relabel(f, t, lb, lo);
                    free(t);
                } else {
                    rc_emit_insn(f, d, b->pcs[i], i, i == n - 1, &im, &mm, &md, false);
                }
                rc_simd = false;
                cbx = rc_cb_used;
                rc_cb_ok = rc_cb_used = false;
            } else {
                if (inrc) { fprintf(f, "%s\n", store); inrc = false; }
                fprintf(f, "    %s(%d, 0x%x, 0x%x, %s, d%d_%d);\n", hid_plain(d->hid) ? "AOT_STEP" : "AOT_STEPX",
                        i, b->pcs[i], d->next, x_names[d->hid - 1], k, i);
                if (i < n - 1)
                    fprintf(f, "    if (__builtin_expect(c->lend >= 0x%x && c->lend < 0x%x, 0)) { ni_ = %d; goto aot_exit; }\n",
                            d->next, b->lend_hi, i + 1);
                if (i == n - 1) fprintf(f, "    (void)0;\n");
            }
            if (b->rc[i] && strcmp(x_names[d->hid - 1], "x_t8")) fprintf(f, "    npc = 0x%x;\n", d->next);
            /* a CB7I / CB15I raised by this instruction is taken at the next boundary (the last
             * instruction's goes through the block end: loop end first, then the irq_dirty exit) */
            if (cbx && i < n - 1 && !(b->dj >= 0 && i > b->dj))     /* not in delay slots */
                fprintf(f, "    if (__builtin_expect(c->irq_dirty, 0)) { ni_ = %d; goto rc_out; }\n", i + 1);
        }
        if (b->dj >= 0)
            fprintf(f, "    if (db_tk_) npc = 0x%x;\n", (uint32_t)dec_get(c, b->pcs[b->dj])->imm);
        else if (b->rc[n - 1] && !b->last_br)
            fprintf(f, "    if (__builtin_expect(c->lend == 0x%x, 0) && %s) npc = top_pc(c);\n",
                    b->pcs[n - 1], rc_loop_end_call(simd));
        fprintf(f, "    x->ni += %d;\n    ni_ = 0;\n", n);
        if (!inrc) {
            /* ended in a handler step: the locals are stale. A delayed branch (RTS (DB) ..) leaves
             * its two slots pending: a member starting there runs them (g_slots) */
            fprintf(f, "    if (c->irq_dirty || c->halted || c->aot_killed) goto aot_exit;\n");
            /* the step went on to its next address (else it left), so the slots start at the
             * block's end */
            fprintf(f, "    if (c->db_slots) {\n");
            for (int j = 0; j < nb; j++) {
                if (!slot_ok[j] || bl[j].head != b->end) continue;
                fprintf(f, "        if (c->db_slots == 2) {\n%s\n            goto g%d_slots;\n        }\n", load, j);
                break;
            }
            fprintf(f, "        goto aot_exit;\n    }\n%s\n", load);
        } else {
            fprintf(f, "    if (c->irq_dirty || c->halted || c->db_slots || c->aot_killed) goto rc_out;\n");
        }
        fprintf(f, "    switch (npc) {\n");
        for (int j = 0; j < nb; j++) {
            if (j == k && b->pure) {
                /* the block's own top again: nothing in it can change its guards */
                fprintf(f, "    case 0x%x: if (cyc + %d + 4 < x->end && c->dec[0x%x - DEC_BASE].aot) goto g%d_top; goto rc_out;\n",
                        b->head, n, b->head, k);
            } else {
                fprintf(f, "    case 0x%x: goto g%d_%s;\n", bl[j].head, j, b->pure ? "lite" : "check");
            }
        }
        fprintf(f, "    default: goto rc_out;\n    }\n");
        if (b->dj >= 0) {
            /* a slot handed to the interpreter (jb: not executed) or stopped after a write into
             * code (jo: executed): the pending branch as the interpreter keeps it there */
            uint32_t t = (uint32_t)dec_get(c, b->pcs[b->dj])->imm;
            fprintf(f, "g%d_jb1:\n    if (db_tk_) { c->db_target = 0x%x; c->db_slots = 2; }\n    goto rc_bail;\n"
                       "g%d_jo1:\n    if (db_tk_) { c->db_target = 0x%x; c->db_slots = 1; }\n    goto rc_out;\n"
                       "g%d_jb2:\n    if (db_tk_) { c->db_target = 0x%x; c->db_slots = 1; }\n    goto rc_bail;\n"
                       "g%d_jo2:\n    if (db_tk_) npc = 0x%x;\n    goto rc_out;\n", k, t, k, t, k, t, k, t);
        }
        if (slot_ok[k]) rc_emit_slots(f, c, bl, nb, k, simd);
    }
    fprintf(f, "rc_bail:\n    if (!ni_ && cb == entry) x->stop = 2;      /* nothing of the entry block: interpret its head */\n"
               "rc_out:\n%s\naot_exit:\n    c->cycles = cyc;\n    x->ni += ni_;\n    return npc;\n}\n", store);
    rc_locals_end(f, simd);
    /* the members' entries */
    for (int k = 0; k < nb; k++) {
        /* entered in delay slots (the head follows a delayed branch): the interpreter runs the
         * slots and goes to the branch target; the handler copy would cost its full entry for
         * one or two steps. SHARC_AOT_DBFALLBACK=1 keeps the handler copy for them. */
        if (getenv("SHARC_AOT_DBFALLBACK"))
            fprintf(f, "SH_FAST static __attribute__((unused)) uint32_t aot_r_%06x(SharcCore *c, AotCtx *x)\n{\n    if (", bl[k].head);
        else if (slot_ok[k])
            /* both slots pending: the region runs them (g_slots checks its guards) */
            fprintf(f, "SH_FAST static __attribute__((unused)) uint32_t aot_r_%06x(SharcCore *c, AotCtx *x)\n{\n"
                       "    if (__builtin_expect(c->db_slots != 0, 0)) {\n"
                       "        if (c->db_slots == 2) return aot_g_%d(c, x, %d);\n"
                       "        x->stop = 2;\n        return 0x%x;\n    }\n    if (",
                    bl[k].head, id, nb + k, bl[k].head);
        else
            fprintf(f, "SH_FAST static __attribute__((unused)) uint32_t aot_r_%06x(SharcCore *c, AotCtx *x)\n{\n"
                       "    if (__builtin_expect(c->db_slots != 0, 0)) {\n        x->stop = 2;\n        return 0x%x;\n    }\n    if (",
                    bl[k].head, bl[k].head);
        rc_emit_guard(f, &bl[k]);
        if (getenv("SHARC_AOT_FALLBACK") && !strcmp(getenv("SHARC_AOT_FALLBACK"), "interp"))
            /* no handler copy: the run loop interprets the head (and decides again next time) */
            fprintf(f, ") {\n        x->stop = 2;\n        return 0x%x;\n    }\n    return aot_g_%d(c, x, %d);\n}\n",
                    bl[k].head, id, k);
        else
            fprintf(f, ") {\n        return aot_f_%06x(c, x);\n    }\n    return aot_g_%d(c, x, %d);\n}\n",
                    bl[k].head, id, k);
    }
}

/*
 * Write sharc_aot.inc: blocks over the hottest PCs covering `cover` of the executions in prof[]
 * (per-PC counts, index = PC). A block starts at a hot PC and extends over the following
 * instructions while they are hot with the same count (no join or split in between), up to and
 * including a branch-type instruction, at most `maxlen` instructions.
 */
SH_FAST int sharc_core_aot_gen(SharcCore *c, const uint32_t *prof, double cover, int maxlen, FILE *f)
{
    uint64_t total = 0;
    unsigned np = 0;
    for (uint32_t pc = 0; pc < 0x200000; pc++) {
        if (prof[pc]) { total += prof[pc]; np++; }
    }
    uint64_t (*v)[2] = calloc(np, sizeof(*v));
    unsigned k = 0;
    for (uint32_t pc = 0; pc < 0x200000; pc++) {
        if (prof[pc]) { v[k][0] = prof[pc]; v[k][1] = pc; k++; }
    }
    qsort(v, np, sizeof(*v), cmp_desc_u64pair);
    uint8_t *hot = calloc(0x200000, 1), *used = calloc(0x200000, 1), *split = calloc(0x200000, 1);
    /* SHARC_AOT_RCCOVER=c (< cover): register-cached regions only for the blocks whose head is in
     * the hottest c of the executions; the colder blocks get handler versions only. With
     * SHARC_AOT_OOLF=1 those cold handler blocks call one out-of-line copy of each handler
     * (xo_x_*: small code per step) instead of inlining it */
    uint8_t *hotrc = calloc(0x200000, 1);
    double rccover = getenv("SHARC_AOT_RCCOVER") ? atof(getenv("SHARC_AOT_RCCOVER")) : cover;
    bool oolf_on = getenv("SHARC_AOT_OOLF") && atoi(getenv("SHARC_AOT_OOLF"));
    uint64_t acc = 0;
    for (k = 0; k < np && acc < cover * total; k++) {
        hot[v[k][1]] = 1;
        if (acc < rccover * total) hotrc[v[k][1]] = 1;
        acc += v[k][0];
    }
    free(v);
    /* A delayed branch or call (DB) returns, or goes on, behind its two delay slots: that PC
     * gets a head of its own, or the return lands inside the slots' block and runs interpreted
     * up to the next head (the profile count does not change there). Done for every branch-type
     * instruction, delayed or not; an extra head only splits a straight line.
     * SHARC_AOT_NODBSPLIT=1 turns it off. */
    if (!getenv("SHARC_AOT_NODBSPLIT")) {
        for (uint32_t pc = DEC_BASE; pc < 0x200000; pc++) {
            if (!hot[pc]) continue;
            const SharcDec *d = dec_get(c, pc);
            if (!hid_branchy(d->hid) || d->next >= 0x200000) continue;
            uint32_t s2 = dec_get(c, d->next)->next;
            if (s2 >= 0x200000) continue;
            uint32_t r = dec_get(c, s2)->next;
            if (r < 0x200000) split[r] = 1;
        }
    }
    fprintf(f, "/* generated by sharc_core_aot_gen (sharc_run --aot-gen): %.1f %% of the profile's "
               "executions; do not edit */\n", 100.0 * acc / (total ? total : 1));
    uint32_t heads[65536];
    static bool rcflag[65536], bsimd[65536];
    static uint32_t pcpool[1 << 18], blkoff[65536];
    unsigned pcpool_n = 0, nreg = 0;
    unsigned nrcb = 0, nsimd = 0;
    /* a block's register-cached version runs in the mode the profile saw at its head most often
     * (c->prof_simd: the executions with PEYEN set); the other mode runs its handler copy.
     * SHARC_AOT_NOSIMD=1: SISD versions only (as before the SIMD templates). */
    bool use_simd = c->prof_simd && !getenv("SHARC_AOT_NOSIMD");
    bool regions = !getenv("SHARC_AOT_NOREGION");
    /* SHARC_AOT_MINLEN=N: no block shorter than N instructions (entering one costs about as much
     * as interpreting it) */
    int minlen = getenv("SHARC_AOT_MINLEN") ? atoi(getenv("SHARC_AOT_MINLEN")) : 0;
    unsigned nb = 0, ninsn = 0;
    for (uint32_t pc = DEC_BASE; pc < 0x200000 && nb < 65535; pc++) {
        if (!hot[pc] || used[pc]) continue;
        uint32_t pcs[256];
        int n = 0;
        uint32_t cur = pc;
        for (;;) {
            const SharcDec *d = dec_get(c, cur);
            pcs[n++] = cur;
            used[cur] = 1;
            if (is_djump(d) && n + 2 <= maxlen) {
                /* JUMP (DB): its two delay slots run before it takes effect; they end the block */
                const SharcDec *s1 = dec_get(c, d->next);
                const SharcDec *s2 = s1->next < 0x200000 ? dec_get(c, s1->next) : NULL;
                if (d->next < 0x200000 && s2 && !hid_branchy(s1->hid) && !hid_branchy(s2->hid)) {
                    pcs[n++] = d->next;
                    pcs[n++] = s1->next;
                }
                break;
            }
            if (hid_branchy(d->hid) || n >= maxlen) break;
            uint32_t nx = d->next;
            if (nx >= 0x200000 || !hot[nx] || used[nx] || prof[nx] != prof[cur] || split[nx]) break;
            cur = nx;
        }
        if (n < minlen) {
            continue;
        }
        bool oolf = oolf_on && !hotrc[pc];
        /* function */
        fprintf(f, "\nSH_FAST static __attribute__((noinline, unused)) uint32_t aot_f_%06x(SharcCore *c, AotCtx *x)\n{\n    uint32_t npc;\n"
                   "    unsigned ni_;\n    uint64_t cyc = c->cycles;\naot_top:\n", pc);
        for (int i = 0; i < n; i++) {
            const SharcDec *d = dec_get(c, pcs[i]);
            const char *cn = d->cfn ? cfn_name(d->cfn) : NULL;
            if (d->cfn && !cn) {
                fprintf(stderr, "aot: unnamed compute function at %06x\n", pcs[i]);
                return -1;
            }
            fprintf(f, "    static const SharcDec d%d = { .fn = %s, .op = 0x%012llxull, .next = 0x%x, "
                       ".cf = 0x%x, .imm = %d, .cfn = %s%s, .len = %u, .visa = %u, .cop = 0x%x, "
                       ".crn = %u, .crx = %u, .cry = %u, .f = { %u, %u, %u, %u, %u, %u, %u, %u }, "
                       ".roff = %u, .roff2 = %u, .hid = %u };\n",
                    i, x_names[d->hid - 1], (unsigned long long)d->op, d->next, d->cf, d->imm,
                    cn ? "(void *)" : "", cn ? cn : "NULL", d->len, d->visa, d->cop, d->crn, d->crx,
                    d->cry, d->f[0], d->f[1], d->f[2], d->f[3], d->f[4], d->f[5], d->f[6], d->f[7],
                    d->roff, d->roff2, d->hid);
        }
        /* in delay slots (entered with c->db_slots set): the first two steps count them down */
        fprintf(f, "    if (__builtin_expect(c->db_slots != 0, 0)) {\n");
        for (int i = 0; i < n && i < 2; i++) {
            const SharcDec *d = dec_get(c, pcs[i]);
            fprintf(f, "        %s(%d, 0x%x, 0x%x, %s%s, d%d);\n", hid_plain(d->hid) ? "AOT_STEPD" : "AOT_STEPXD",
                    i, pcs[i], d->next, oolf ? "xo_" : "", x_names[d->hid - 1], i);
        }
        fprintf(f, "        if (%d <= 2) { ni_ = %d; goto aot_exit; }\n        goto s2;\n    }\n",
                n, n < 2 ? n : 2);
        for (int i = 0; i < n; i++) {
            const SharcDec *d = dec_get(c, pcs[i]);
            bool slot = (i >= 1 && is_djump(dec_get(c, pcs[i - 1]))) ||
                        (i >= 2 && is_djump(dec_get(c, pcs[i - 2])));
            if (i == 2) fprintf(f, "s2:\n");
            fprintf(f, "    %s(%d, 0x%x, 0x%x, %s%s, d%d);\n",
                    slot ? (hid_plain(d->hid) ? "AOT_STEPD" : "AOT_STEPXD") : (hid_plain(d->hid) ? "AOT_STEP" : "AOT_STEPX"),
                    i, pcs[i], d->next, oolf ? "xo_" : "", x_names[d->hid - 1], i);
        }
        if (n <= 2) fprintf(f, "s2: (void)0;\n");
        /* back to its own head (a loop-back branch, a DO loop end): go round inside the block when
         * the run loop would enter it again right away (no interrupt / idle / delay slot / halt,
         * budget, still valid) */
        fprintf(f, "    ni_ = %d;\naot_exit:\n"
                   "    if (npc == 0x%x && !x->stop && !c->irq_dirty && !c->db_slots && !c->halted &&\n"
                   "        cyc + %d + 4 < x->end && c->dec[0x%x - DEC_BASE].aot) {\n"
                   "        x->ni += ni_;\n        goto aot_top;\n    }\n"
                   "    c->cycles = cyc;\n    x->ni += ni_;\n    return npc;\n}\n", n, pc, n, pc);
        fprintf(f, "static const uint32_t __attribute__((unused)) aot_pcs_%06x[] = {", pc);
        for (int i = 0; i < n; i++) fprintf(f, "%s0x%x", i ? ", " : " ", pcs[i]);
        fprintf(f, " };\nstatic const uint64_t __attribute__((unused)) aot_ops_%06x[] = {", pc);
        for (int i = 0; i < n; i++) fprintf(f, "%s0x%012llxull", i ? ", " : " ",
                                             (unsigned long long)dec_get(c, pcs[i])->op);
        fprintf(f, " };\n");
        bsimd[nb] = use_simd && (uint64_t)c->prof_simd[pc] * 2 > prof[pc];
        if (!regions) {
            rcflag[nb] = rc_emit_block_m(f, c, pc, pcs, n, bsimd[nb]);
        } else {
            blkoff[nb] = pcpool_n;              /* emitted as regions after all handler blocks */
            if (pcpool_n + n <= sizeof(pcpool) / sizeof(pcpool[0])) {
                memcpy(pcpool + pcpool_n, pcs, n * sizeof(uint32_t));
                pcpool_n += n;
            }
            rcflag[nb] = false;
        }
        nrcb += rcflag[nb];
        if (getenv("SHARC_AOT_SIMDSTAT") && c->prof_simd)
            fprintf(stderr, "simdstat %06x n %d count %u simd %u\n", pc, n, prof[pc], c->prof_simd[pc]);
        nsimd += bsimd[nb];
        heads[nb++] = pc | ((uint32_t)n << 24);
        ninsn += n;
        (void)heads;
    }
    /* SHARC_AOT_RC=lo:hi: register-cached versions only for blocks lo..hi-1 (bisecting); "0:0" none */
    if (regions) {
        static RcBlk rb[RC_MEMBERS_CAP];
        unsigned memb[RC_MEMBERS_CAP];
        unsigned rc_gap = getenv("SHARC_AOT_RCGAP") ? strtoul(getenv("SHARC_AOT_RCGAP"), NULL, 0) : RC_GAP;
        int rc_maxi = getenv("SHARC_AOT_RCINSNS") ? atoi(getenv("SHARC_AOT_RCINSNS")) : RC_MAX_INSNS;
        int rc_maxm = getenv("SHARC_AOT_RCMEMB") ? atoi(getenv("SHARC_AOT_RCMEMB")) : RC_MAX_MEMBERS;
        if (rc_maxm > RC_MEMBERS_CAP) rc_maxm = RC_MEMBERS_CAP;
        int nm = 0, ins = 0;
        for (unsigned b = 0; b <= nb; b++) {
            static RcBlk cand;
            bool ok = false;
            if (b < nb && blkoff[b] + (heads[b] >> 24) <= pcpool_n) {
                cand.head = heads[b] & 0xFFFFFF;
                cand.n = heads[b] >> 24;
                cand.pcs = pcpool + blkoff[b];
                cand.simd = bsimd[b];
                ok = hotrc[cand.head] && rc_block_scan(c, &cand);
            }
            bool join = ok && nm && nm < rc_maxm && ins + cand.n <= rc_maxi &&
                        is_visa_pc(cand.head) == is_visa_pc(rb[nm - 1].head) && cand.simd == rb[nm - 1].simd &&
                        cand.head >= rb[nm - 1].end && cand.head - rb[nm - 1].end <= rc_gap;
            if (nm && !join) {
                {
                    char *rbuf = NULL;
                    size_t rbn = 0;
                    FILE *rm = open_memstream(&rbuf, &rbn);
                    rc_direct = rc_direct_pick(nreg, rb[0].head);
                    rc_emit_region(rm, c, nreg++, rb, nm);
                    rc_direct = false;
                    fclose(rm);
                    rc_flush_masked(f, rbuf);
                    free(rbuf);
                }
                for (int i = 0; i < nm; i++) rcflag[memb[i]] = true;
                nrcb += nm;
                nm = 0;
                ins = 0;
            }
            if (ok) {
                rb[nm] = cand;
                memb[nm++] = b;
                ins += cand.n;
            }
        }
    }
    unsigned rc_lo = 0, rc_hi = ~0u;
    if (getenv("SHARC_AOT_RC")) sscanf(getenv("SHARC_AOT_RC"), "%u:%u", &rc_lo, &rc_hi);
    /* SHARC_AOT_RCONLY=1: only register-cached blocks go in the table. A handler-only block
     * (aot_f) costs its entry and guard but saves little over the interpreter's dispatch. */
    bool rconly = getenv("SHARC_AOT_RCONLY") && atoi(getenv("SHARC_AOT_RCONLY"));
    unsigned nout = 0;
    fprintf(f, "\nstatic const AotBlock aot_blocks[] = {\n");
    for (unsigned b = 0; b < nb; b++) {
        uint32_t pc = heads[b] & 0xFFFFFF;
        int n = heads[b] >> 24;
        bool rcb = rcflag[b] && b >= rc_lo && b < rc_hi;
        if (rconly && !rcb) continue;
        nout++;
        const uint32_t *pcs_unused = NULL;
        (void)pcs_unused;
        /* last_end: the end of the last instruction */
        uint32_t last = pc;
        for (int i = 1; i < n; i++) last = dec_get(c, last)->next;
        fprintf(f, "    { 0x%x, 0x%x, %d, aot_%c_%06x, aot_pcs_%06x, aot_ops_%06x },\n", pc,
                dec_get(c, last)->next, n, rcb ? 'r' : 'f', pc, pc, pc);
    }
    fprintf(f, "};\n#define AOT_NBLOCKS %u\n", nout);
    free(hot);
    free(used);
    free(split);
    free(hotrc);
    fprintf(stderr, "aot: %u blocks (%u register-cached, %u regions, %u SIMD), %u instructions, %.1f %% of the executions\n",
            nb, nrcb, nreg, nsimd, ninsn, 100.0 * acc / (total ? total : 1));
    return (int)nb;
}

/* dev report: the profile's executions outside the translated blocks, by handler and compute
 * function (what the interpreter spends its time on); sharc_run --tailmix */
SH_FAST void sharc_core_tail_mix(SharcCore *c, const uint32_t *prof, FILE *f)
{
    uint64_t tot = 0, out = 0, byh[64] = { 0 }, bycf[64] = { 0 };
    const char *cfn_names[64] = { 0 };
    int ncf = 0;
    for (uint32_t pc = DEC_BASE; pc < 0x200000; pc++) {
        if (!prof[pc]) continue;
        tot += prof[pc];
        if (aot_find(pc) >= 0) continue;
        const SharcDec *d = dec_get(c, pc);
        out += prof[pc];
        byh[d->hid & 63] += prof[pc];
        const char *cn = d->cfn ? cfn_name(d->cfn) : "none";
        if (!cn) cn = "?";
        int k;
        for (k = 0; k < ncf && strcmp(cfn_names[k], cn); k++) {
        }
        if (k == ncf && ncf < 63) cfn_names[ncf++] = cn;
        bycf[k] += prof[pc];
    }
    fprintf(f, "TAIL %.1f %% of the executions outside the blocks\n", 100.0 * out / (tot ? tot : 1));
    for (int h = 1; h < 64; h++) {
        if (byh[h] * 200 > out) fprintf(f, "TAIL hid %-10s %5.1f %%\n", x_names[h - 1], 100.0 * byh[h] / out);
    }
    for (int k = 0; k < ncf; k++) {
        if (bycf[k] * 200 > out) fprintf(f, "TAIL cfn %-12s %5.1f %%\n", cfn_names[k], 100.0 * bycf[k] / out);
    }
}

/* -DSHARC_IPROF (a profiling build): per PC, the executions outside the translated blocks, in four
 * arrays of 0x200000 counts (fast path, refused for budget, declined by the block, slow path),
 * written at exit to $SHARC_IPROF_OUT */
#ifdef SHARC_IPROF
static uint32_t *iprof_a;
SH_FAST static void iprof_dump(void)
{
    const char *fn = getenv("SHARC_IPROF_OUT");
    FILE *f = fn ? fopen(fn, "wb") : NULL;
    if (f) {
        fwrite(iprof_a, 4, 4 * 0x200000, f);
        fclose(f);
    }
}
SH_FAST static SH_COLD void iprof_init(void)
{
    iprof_a = calloc(4 * 0x200000, 4);
    atexit(iprof_dump);
}
#define IPROF_HIT(k, p) do { \
        if (!iprof_a) iprof_init(); \
        if ((p) < 0x200000) iprof_a[(k) * 0x200000 + (p)]++; \
    } while (0)
#else
#define IPROF_HIT(k, p) ((void)0)
#endif

static int acc_scan(SharcCore *c, uint32_t pc, SharcAccess *out, int max, uint32_t *pm);
static bool a23_prepare(SharcCore *c);

/* anomaly 15000024, full tracking (a24_on). Before an instruction: the blocks with two idle cycles
 * drain (a24_drain, before its fetch); its fetch block and its data accesses (access decoder) are
 * accesses in its first cycle (a24_pre); its further cycles (stalls, interrupt entry) access its
 * fetch block (a24_post), which also leaves full tracking when it is no longer needed */
SH_FAST static __attribute__((noinline, cold)) void a24_drain(SharcCore *c)
{
    struct SharcA24 *A = c->a24;
    uint64_t now = c->cycles;
    for (int b = 0; b < SHARC_NBLK; b++) {
        if (A->fix[b]) {
            /* pushed in a translated region, which left right after that instruction */
            A->fix[b] = false;
            A->last_acc[b] = now ? now - 1 : 0;
        }
        a24_idle(c, b, now);
    }
}

SH_FAST static __attribute__((noinline, cold)) void a24_pre(SharcCore *c)
{
    struct SharcA24 *A = c->a24;
    uint64_t now = c->cycles;
    int f = mem_block(c->pc);
    if (f >= 0) A->last_acc[f] = now;
    SharcAccess a[8];
    int n = acc_scan(c, c->pc, a, 8, NULL);
    for (int k = 0; k < n; k++) {
        if (a[k].lo & 0x80000000u) continue;                /* IOP register */
        int b = a[k].lo >> 18;
        if (b < SHARC_NBLK) A->last_acc[b] = now;
    }
}

SH_FAST static __attribute__((noinline, cold)) void a24_post(SharcCore *c, uint64_t t0, uint32_t pc0)
{
    struct SharcA24 *A = c->a24;
    int f = mem_block(pc0);
    if (c->cycles > t0 + 1 && f >= 0 && !A->fix[f]) A->last_acc[f] = c->cycles - 1;
    unsigned m = a24_code_blocks(A);
    int g = mem_block(c->pc);
    if (m && g >= 0 && m == (1u << g) && !c->idle && !c->halted) {
        a24_drain(c);                   /* the next instruction's drain, then is g still the only one? */
        m = a24_code_blocks(A);
        if (m == (1u << g)) {
            a24_lazy_start(c, g);       /* the core runs in g: no stepping */
            return;
        }
    }
    if (!m) a24_stop(c);
}

SH_FAST static inline void core_step(SharcCore *c)
{
    if (c->halted) return;
    if (__builtin_expect(c->imdw_pend, 0)) {
        c->imdw = c->imdw_next;
        c->imdw_pend = false;
    }
    if (c->idle) {
        if (__builtin_expect(c->a24_lazy, 0)) a24_full_start(c);   /* 15000024: no fetches */
        if (!sharc_core_irq_pending(c)) {
            c->cycles++;
            timer_tick(c, 1);
            return;
        }
        c->idle = false;
        /* return after IDLE: continue after the IDLE instruction */
    }
    if (c->db_slots == 0 && service_interrupt(c)) {
        if (__builtin_expect(c->lat_pend, 0)) {    /* anomaly 15000010: written at the branch */
            c->lat_pend = false;
            c->i[c->lat_reg] = c->lat_val;
        }
        return;
    }
    bool a23 = false;
    if (__builtin_expect(c->a23_pend, 0)) {         /* the first slot after a 15000023 branch */
        c->a23_pend = false;
        a23 = a23_prepare(c);
    }
    const SharcDec *d = dec_get(c, c->pc);
    if (__builtin_expect(c->a24_on, 0)) a24_pre(c);
    c->npc = d->next;
    bool lat = c->lat_pend;
    if (__builtin_expect(lat, 0)) {
        c->lat_pend = false;
        c->i[c->lat_reg] = c->lat_val;
        c->lat_data = true;
    }
    IPROF_HIT(3, c->pc);
    if (c->prof && c->pc < 0x200000) {
        c->prof[c->pc]++;
        if (c->prof_simd && simd(c)) c->prof_simd[c->pc]++;
    }
    int had_db = c->db_slots;
    if (__builtin_expect(c->idle_slot_ok, 0)) {
        c->idle_slot_ok = false;
        if (c->idle_slot_pc == c->pc) {
            c->npc = is_visa_pc(c->pc) ? c->pc + c->idle_slot_len : c->pc + 1;
            exec(c, c->idle_slot_op, c->idle_slot_len, is_visa_pc(c->pc));
        } else {
            d->fn(c, d);
        }
    } else if (__builtin_expect(lat | a23, 0)) {
        /* lat: ureg reads go through sharc_get_ureg; a23: the moves test a23_kill */
        c->a23_dm = a23;
        exec(c, d->op, d->len, d->visa);
        c->a23_dm = false;
    } else {
        d->fn(c, d);
    }
    if (__builtin_expect(lat, 0)) c->lat_data = false;
    c->insns++;
    c->cycles++;
    timer_tick(c, 1);
    if (__builtin_expect(c->arith_loops != 0, 0)) {
        c->ast_hist[0][c->ast_hp & 3] = c->astat[0];
        c->ast_hist[1][c->ast_hp & 3] = c->astat[1];
        c->ast_hp++;
    }
    if (c->idle) {
        c->pc = idle_in_slots(c, had_db, c->npc);
        return;
    }
    if (c->lsp && c->pc == c->lstk_addr[c->lsp - 1]) {
        loop_end(c, d);
    }
    if (had_db) {
        if (--c->db_slots == 0) {
            c->npc = c->db_target;
        }
    }
    c->pc = c->npc;
}

SH_FAST void sharc_core_step(SharcCore *c)
{
    uint64_t t0 = c->cycles;
    uint32_t pc0 = c->pc;
    if (__builtin_expect(c->a24_on, 0)) a24_drain(c);
    core_step(c);
    if (__builtin_expect(c->a24_on, 0)) a24_post(c, t0, pc0);
}

/* would service_interrupt() take an interrupt now? (its tests, without side effects) */
SH_FAST static inline bool irq_ready(SharcCore *c)
{
    if (__builtin_expect(!irq_maybe(c), 1)) return false;
    uint64_t pend = int_latch_bits(c) & int_mask_bits(c);
    if (!pend) return false;
    int n = __builtin_ctzll(pend);
    if (n > 1 && !(c->mode1 & M1_IRPTEN)) return false;
    uint64_t ptr = int_ptr_bits(c);
    if (n > 1 && ptr) {
        if (!(c->mode1 & M1_NESTM)) return false;
        if ((ptr & ((2ull << n) - 1)) != 0) return false;
    }
    return true;
}

SH_FAST uint64_t sharc_core_run(SharcCore *c, uint64_t n)
{
    uint64_t start = c->cycles;
    uint64_t end = start + n;
    c->stop_req = false;
    /* stop_req: a peripheral scheduled an event inside this slice (sharc_iop.c sets it with
     * irq_dirty, so the fast path leaves at the next instruction boundary) */
    while (c->cycles < end && !c->halted && !c->stop_req) {
        if (c->idle) {
            if (__builtin_expect(c->a24_lazy, 0)) a24_full_start(c);   /* 15000024: no fetches */
            if (!sharc_core_irq_pending(c)) {
                /* skip to the end of the slice, keeping the timer exact */
                uint64_t left = end - c->cycles;
                if ((c->mode2 & M2_TIMEN) && c->tcount <= left) {
                    c->cycles += c->tcount;
                    timer_tick(c, c->tcount);
                    continue;
                }
                c->cycles = end;
                timer_tick(c, left);
                break;
            }
            sharc_core_step(c);
            continue;
        }
        int had_db = c->db_slots;
        if (__builtin_expect(c->irq_dirty, 0)) {
            /* something an interrupt or the slow path depends on changed: test once; it stays
             * dirty while an interrupt is ready (it may wait for the delay slots) or while the
             * timer / profiling need the step */
            bool rdy = irq_ready(c);
            bool slow = c->lat_pend || c->a23_pend || c->a24_on;     /* anomalies 15000010 / 23 / 24 */
            if (!rdy && !c->prof && !(c->mode2 & M2_TIMEN) && !c->arith_loops && !slow) {
                c->irq_dirty = false;
            } else if (c->prof || (c->mode2 & M2_TIMEN) || c->arith_loops || !had_db || slow) {
                /* lat_pend: the instruction after a latching MODIFY / BITREV (anomaly 15000010) */
                sharc_core_step(c);
                continue;
            }
        }
        /* fast path: sharc_core_step without an interrupt to take and with the timer off. The
         * PC stays in a register (handlers return the next PC, c->npc for branches; c->pc is
         * stored for them but never loaded back), so the fetch of the next entry does not wait
         * for a store-to-load round trip. Leaves for the checks above when idle/halted/dirty. */
        if (__builtin_expect(c->imdw_pend, 0)) {
            c->imdw = c->imdw_next;
            c->imdw_pend = false;
        }
        uint32_t pc = c->pc, npc;
        uint64_t ni = 0;
        /* c->cycles stays exact at every instruction: the IOP's register accesses read it
         * (iop_now: event times), also from plain moves. (Keeping it in a register for those,
         * 2026-11-23, gave nothing measurable and made the IOP's event times depend on where
         * the run had last been entered.) */
        const SharcDec *d;
#define XLAB(n) &&H_##n,
        static void *const lab[] = { &&H_decode, HLIST(XLAB) };
#undef XLAB
        /* threaded code: every handler has its own copy of the dispatch below, so each indirect
         * jump is predicted from its own site */
#define DISPATCH() do { \
            uint32_t idx_ = pc - DEC_BASE; \
            d = __builtin_expect(idx_ < DEC_N, 1) ? &c->dec[idx_] : dec_get(c, pc); \
            if (d->aot) goto H_aot; \
            c->pc = pc; \
            IPROF_HIT(0, pc); \
            goto *lab[d->hid]; \
        } while (0)
        /* IDL: the handler can execute IDLE (only exec, i.e. the generic handler, sets c->idle) */
#define NEXT(IDL) do { \
            ni++; \
            c->cycles++; \
            if ((IDL) && __builtin_expect(c->idle, 0)) { pc = idle_in_slots(c, had_db, npc); goto out; } \
            if (__builtin_expect(pc == c->lend, 0)) { \
                c->npc = npc; \
                loop_end(c, d); \
                npc = c->npc; \
            } \
            if (had_db && --c->db_slots == 0) npc = c->db_target; \
            pc = npc; \
            if (__builtin_expect(c->cycles >= end || c->halted || c->irq_dirty, 0)) goto out; \
            had_db = c->db_slots; \
            DISPATCH(); \
        } while (0)
        DISPATCH();
        /* hid 0: not decoded (or invalidated by a write): decode in place and go on */
    H_decode:
        d = dec_fill(c, pc, &c->dec[pc - DEC_BASE]);
        if (__builtin_expect(c->a24_on, 0)) goto out;     /* anomaly 15000024: full tracking steps */
        if (d->aot) goto H_aot;
        goto *lab[d->hid];
        /* a translated block: runs until it leaves its straight line (or an exit condition) */
    H_aot: {
            const AotBlock *ab_ = &aot_blocks[d->aot - 1];
            if (__builtin_expect(c->cycles + ab_->n + 4 >= end, 0)) {
                c->aot_short++;
                IPROF_HIT(1, pc);
                c->pc = pc;
                goto *lab[d->hid];          /* short of budget: interpret */
            }
            AotCtx x_ = { end, 0, 0 };
            c->aot_killed = false;
            c->aot_run = true;
            pc = ab_->fn(c, &x_);
            c->aot_run = false;
            ni += x_.ni;
            if (__builtin_expect(x_.stop == 2, 0)) {
                c->pc = pc;
                IPROF_HIT(2, pc);
                goto *lab[d->hid];          /* the block declined (its guards): interpret */
            }
            c->aot_entries++;
            c->aot_insns += x_.ni;
#ifdef SHARC_AOT_BLKSTAT
            aot_bs[d->aot - 1][0]++;
            aot_bs[d->aot - 1][1] += x_.ni;
#endif
            if (x_.stop || c->cycles >= end || c->halted || c->irq_dirty) goto out;
            had_db = c->db_slots;
            DISPATCH();
        }
        /* c->npc is only read by the branch handlers (and exec) */
#define XCASE(n) H_##n: npc = (XNPC_##n, x_##n(c, d)); NEXT(x_##n == x_generic);
#define XNPC_generic c->npc = d->next
#define XNPC_t8 c->npc = d->next
#define XNPC_t9 c->npc = d->next
#define XNPC_t11 c->npc = d->next
#define XNPC_cjump c->npc = d->next
#define XNPC_t1 (void)0
#define XNPC_t3 (void)0
#define XNPC_t3r (void)0
#define XNPC_t3p (void)0
#define XNPC_t4 (void)0
#define XNPC_t4r (void)0
#define XNPC_t5 (void)0
#define XNPC_t5p (void)0
#define XNPC_t6 (void)0
#define XNPC_t3c (void)0
#define XNPC_t15b (void)0
#define XNPC_t15p (void)0
#define XNPC_t16 (void)0
#define XNPC_comp (void)0
#define XNPC_t2a (void)0
#define XNPC_t14 (void)0
#define XNPC_t14p (void)0
#define XNPC_nop (void)0
#define XNPC_t17 (void)0
#define XNPC_t17r (void)0
#define XNPC_t19 (void)0
#define XNPC_t7 (void)0
#define XNPC_rframe (void)0
#define XNPC_t6a (void)0
#define XNPC_t7e (void)0
#define XNPC_t19e (void)0
        HLIST(XCASE)
#undef XCASE
#undef NEXT
#undef DISPATCH
    out:
        c->pc = pc;
        c->insns += ni;
    }
    return c->cycles - start;
}

/* ======================================================================= */
/* debugger: second run loop + effective addresses (sharc_core.h)          */
/* ======================================================================= */

/* the global short-word range [lo, hi) a data access of `width` bits at core address a touches
 * (IOP registers: [a, a + 1) | 1 << 31); 0/0 for addresses without memory */
SH_FAST static void acc_norm(uint8_t imdw, uint32_t a, int width, uint32_t *lo, uint32_t *hi)
{
    uint32_t o;
    switch (addr_class(a)) {
    case AC_IOP:
        *lo = a | 0x80000000u;
        *hi = *lo + 1;
        return;
    case AC_LW:
        o = a - SHARC_LW_BASE;
        *lo = ((o >> 16) & 3) * SHARC_BLK_SHORTS + (o & 0xFFFF) * 4;
        *hi = *lo + 4;
        return;
    case AC_NW:
        o = a - SHARC_NW_BASE;
        if (width == 48 || (width == 32 && ((imdw >> ((o >> 17) & 3)) & 1))) {
            *lo = ((o >> 17) & 3) * SHARC_BLK_SHORTS + (o & 0x1FFFF) * 3;
            *hi = *lo + 3;
        } else if (width == 64) {
            *lo = ((o >> 17) & 3) * SHARC_BLK_SHORTS + (o & 0x1FFFE) * 2;
            *hi = *lo + 4;
        } else {
            *lo = ((o >> 17) & 3) * SHARC_BLK_SHORTS + (o & 0x1FFFF) * 2;
            *hi = *lo + 2;
        }
        return;
    case AC_SW:
        *lo = a - SHARC_SW_BASE;
        *hi = *lo + 1;
        return;
    default:
        *lo = *hi = 0;
    }
}

SH_FAST void sharc_watch_norm(SharcWatch *w)
{
    uint32_t lo, hi, lo2, hi2, n = w->len ? w->len : 1;
    acc_norm(0, w->addr, 32, &lo, &hi);
    acc_norm(0, w->addr + n - 1, 32, &lo2, &hi2);
    w->lo = lo;
    w->hi = hi2 > lo ? hi2 : hi;
}

typedef struct {
    SharcAccess *a;
    int n, max;
    SharcCore *c;
    bool cur_pm;            /* the moves added now go over the PM bus (DAG2 / G = 1) */
    uint32_t *pm;           /* bit k: access k is a PM bus access (optional) */
} AccList;

SH_FAST static void acc_add(AccList *l, uint32_t addr, int width, int rw)
{
    if (l->n >= l->max) return;
    SharcAccess *x = &l->a[l->n];
    acc_norm(l->c->imdw, addr, width, &x->lo, &x->hi);
    if (x->lo == x->hi) return;
    x->addr = addr;
    x->rw = rw;
    if (l->cur_pm && l->pm) *l->pm |= 1u << l->n;
    l->n++;
}

/* a ureg <-> memory move as move_do() makes it (cx / cy: the PEs that transfer) */
SH_FAST static void acc_move(AccList *l, int code, bool write, bool lw, uint32_t addr, bool cx, bool cy,
                     bool bcast)
{
    SharcCore *c = l->c;
    int rw = write ? SHARC_WP_W : SHARC_WP_R;
    bool lwx = lw || addr_class(addr) == AC_LW;
    int w = code == 0x6B ? (lwx ? 64 : 48) : (lwx ? 64 : 32);
    int cc = ureg_comp(code);
    bool y = simd(c) && cc >= 0 && cy;
    if (code == 0x6B && addr_class(addr) != AC_NW && !lwx) w = 32;
    if (cx) acc_add(l, addr, w, rw);
    if (y && !lwx) {
        uint32_t ya = (!write && bcast) ? addr : addr + simd_k(addr);
        acc_add(l, ya, 32, rw);
    }
}

SH_FAST static inline uint32_t acc_post(SharcCore *c, int ii)
{
    uint32_t a = c->i[ii];
    if ((ii == 0 && (c->mode1 & M1_BR0)) || (ii == 8 && (c->mode1 & M1_BR8))) a = bitrev32(a);
    return a;
}

/* the decode of exec(), addresses only, without side effects; *pm (if given): bit k = access k
 * goes over the PM bus (DAG2 / G = 1) */
SH_FAST static int acc_scan(SharcCore *c, uint32_t pc, SharcAccess *out, int max, uint32_t *pm)
{
    int len;
    if (pm) *pm = 0;
    uint64_t op = sharc_fetch(c, pc, &len);
    bool visa = is_visa_pc(pc);
    uint32_t top3 = (op >> 45) & 7;
    AccList l = { out, 0, max, c, false, pm };

    switch (top3) {
    case 1: { /* type 1 */
        int dmd = BIT(op, 44), dmi = BITS(op, 43, 41), pmd = BIT(op, 37);
        int dmr = BITS(op, 36, 33), pmi = BITS(op, 32, 30) + 8, pmr = BITS(op, 26, 23);
        acc_move(&l, dmr, dmd, false, acc_post(c, dmi), true, true, dmi == 1 && (c->mode1 & M1_BDCST1));
        l.cur_pm = true;
        acc_move(&l, pmr, pmd, false, acc_post(c, pmi), true, true, pmi == 9 && (c->mode1 & M1_BDCST9));
        return l.n;
    }
    case 2: { /* type 3 */
        int u = BIT(op, 44), ii = BITS(op, 43, 41), mm = BITS(op, 40, 38);
        int cond = BITS(op, 37, 33), g = BIT(op, 32), d = BIT(op, 31), lw = BIT(op, 30);
        int ureg = BITS(op, 29, 23);
        if (g) { ii += 8; mm += 8; }
        bool cx = cond_x(c, cond), cy = cond == 31 || cond_pe(c, cond, 1, false);
        if (!cx && !(simd(c) && cy)) return 0;
        uint32_t a = u ? acc_post(c, ii) : c->i[ii] + c->m[mm];
        l.cur_pm = g;
        acc_move(&l, ureg, d, lw, a, cx, cy, (ii == 1 && (c->mode1 & M1_BDCST1)) ||
                 (ii == 9 && (c->mode1 & M1_BDCST9)));
        return l.n;
    }
    case 3:
        if (!BIT(op, 44)) { /* type 4 */
            int ii = BITS(op, 43, 41), g = BIT(op, 40), d = BIT(op, 39), u = BIT(op, 38);
            int cond = BITS(op, 37, 33);
            int32_t data = sext(BITS(op, 32, 27), 6);
            if (g) ii += 8;
            bool cx = cond_x(c, cond), cy = cond == 31 || cond_pe(c, cond, 1, false);
            if (!cx && !(simd(c) && cy)) return 0;
            l.cur_pm = g;
            acc_move(&l, BITS(op, 26, 23), d, false, u ? acc_post(c, ii) : c->i[ii] + data,
                     cx, cy, false);
        }
        return l.n;
    case 4:
        if (!BIT(op, 44)) { /* type 6 */
            int ii = BITS(op, 43, 41), cond = BITS(op, 37, 33);
            int g = BIT(op, 32), d = BIT(op, 31);
            if (g) ii += 8;
            bool cx = cond_x(c, cond), cy = cond == 31 || cond_pe(c, cond, 1, false);
            if (!cx && !(simd(c) && cy)) return 0;
            l.cur_pm = g;
            acc_move(&l, BITS(op, 26, 23), d, false, acc_post(c, ii), cx, cy, false);
            return l.n;
        }
        if (visa && BIT(op, 36)) { /* type 3c */
            int dmi = BITS(op, 43, 41);
            acc_move(&l, BITS(op, 35, 32), BIT(op, 37), false, acc_post(c, dmi), true, true,
                     dmi == 1 && (c->mode1 & M1_BDCST1));
            return l.n;
        }
        if (visa && BITS(op, 36, 34) == 2) { /* type 15b */
            int ii = BITS(op, 43, 41) + (BIT(op, 37) ? 8 : 0);
            l.cur_pm = BIT(op, 37);
            acc_move(&l, BITS(op, 29, 23), BIT(op, 40), BIT(op, 39),
                     c->i[ii] + sext(BITS(op, 22, 16), 7), true, true, false);
            return l.n;
        }
        { /* type 16 */
            int ii = BITS(op, 43, 41) + (BIT(op, 37) ? 8 : 0);
            l.cur_pm = BIT(op, 37);
            uint32_t a = acc_post(c, ii);
            acc_add(&l, a, 32, SHARC_WP_W);
            if (simd(c)) acc_add(&l, a + simd_k(a), 32, SHARC_WP_W);
            return l.n;
        }
    case 5: { /* type 15a */
        int ii = BITS(op, 43, 41) + (BIT(op, 44) ? 8 : 0);
        l.cur_pm = BIT(op, 44);
        acc_move(&l, BITS(op, 38, 32), BIT(op, 40), BIT(op, 39), c->i[ii] + (uint32_t)op,
                 true, true, false);
        return l.n;
    }
    case 6:
        if (visa && !BIT(op, 44)) return 0;     /* type 2c */
        /* fall through: type 10a */
    case 7: {
        int cond = BITS(op, 37, 33);
        if (cond_branch(c, cond)) return 0;
        bool cx = !cond_pe(c, cond, 0, false), cy = !cond_pe(c, cond, 1, false);
        acc_move(&l, BITS(op, 26, 23), BIT(op, 44), false, acc_post(c, BITS(op, 43, 41)),
                 cx, cy, false);
        return l.n;
    }
    default:
        break;
    }
    uint32_t sub = (op >> 40) & 0x1F;
    if (sub >= 0x10 && sub <= 0x13) { /* type 14 */
        l.cur_pm = BIT(op, 41);
        acc_move(&l, BITS(op, 38, 32), BIT(op, 40), BIT(op, 39), (uint32_t)op, true, true, false);
    } else if (sub == 0x19) { /* RFRAME */
        acc_add(&l, c->i[6], 32, SHARC_WP_R);
    }
    return l.n;
}

SH_FAST int sharc_core_accesses(SharcCore *c, SharcAccess *out, int max)
{
    return acc_scan(c, c->pc, out, max, NULL);
}

/* ---- anomaly 15000023 (NR004019I p.13) ------------------------------------------------------
 * "When in VISA mode, three-column accesses over the DM bus may not work as expected when
 * immediately following an indirect delayed branch instruction that uses DAG2 registers" (JUMP /
 * CALL (Md, Ic) (DB)): a 40-bit access with the block's SYSCTL.IMDW bit set (scenario 1), a 48-bit
 * PX access whatever IMDW (scenario 2), RFRAME's I6 = DM(0, I6) with IMDW (scenario 3); not IOP or
 * external accesses, not PC-relative branches, not the second slot. Whether it fails "depends
 * upon the relationship between the target address of the indirect branch ... and the address of
 * the three-column data access", which the list does not give, nor what a failed access does.
 * Model, one fixed outcome [G]: when such a branch is taken, every three-column DM-bus access of
 * the first slot fails, a load leaving its register unchanged and a store leaving memory
 * unchanged; PM-bus accesses (workaround 4), the second slot (workaround 1) and the not-taken
 * branch are unaffected. Mechanism: the branch (x_t9 / exec) arms a23_pend when the slot can make
 * such an access (IMDW set, or a PX move form); the run loop / a translated block then steps, and
 * sharc_core_step runs the slot through exec() with a23_dm set, the failing accesses (from the
 * access decoder, with the bus) refused in the move paths (ureg_load / ureg_store_val / RFRAME /
 * type 16). Icom's returns are "JUMP (M14, I12) (DB); RFRAME; NOP" with IMDW clear [C]. */

SH_FAST static __attribute__((noinline, cold)) void a23_arm(SharcCore *c, uint32_t slot)
{
    /* without IMDW only a PX move to normal-word memory is three-column (x_t9 tested the cached
     * decode of the slot; it may not have been decoded yet) */
    if (!c->imdw && !dec_get(c, slot)->pxm) return;
    c->a23_pend = true;
    c->irq_dirty = true;
}

#define A23_MAX 6



/* the slot at c->pc: its three-column DM-bus accesses (true: some) */
SH_FAST static __attribute__((noinline, cold)) bool a23_prepare(SharcCore *c)
{
    SharcAccess a[A23_MAX];
    uint32_t pm;
    int n = acc_scan(c, c->pc, a, A23_MAX, &pm);
    c->a23_n = 0;
    for (int k = 0; k < n; k++) {
        if (!((pm >> k) & 1) && a[k].hi - a[k].lo == 3) c->a23_addr[c->a23_n++] = a[k].addr;
    }
    return c->a23_n != 0;
}

/* a move of the slot at core address addr: does it fail? */
SH_FAST static __attribute__((noinline, cold)) bool a23_kill(SharcCore *c, uint32_t addr)
{
    for (int k = 0; k < c->a23_n; k++) {
        if (c->a23_addr[k] == addr) {
            c->anom_cnt[1]++;
            return true;
        }
    }
    return false;
}

SH_FAST static int watch_hit(SharcCore *c, SharcDbg *g)
{
    SharcAccess a[6];
    int n = sharc_core_accesses(c, a, 6);
    for (int k = 0; k < n; k++) {
        for (int w = 0; w < g->nwp; w++) {
            const SharcWatch *x = &g->wp[w];
            if ((x->rw & a[k].rw) && a[k].lo < x->hi && x->lo < a[k].hi) {
                g->hit_addr = a[k].addr;
                g->hit_rw = a[k].rw;
                g->hit_wp = w;
                return 1;
            }
        }
    }
    return 0;
}

SH_FAST uint64_t sharc_core_run_dbg(SharcCore *c, uint64_t n, SharcDbg *g)
{
    uint64_t start = c->cycles, end = start + n;
    c->stop_req = false;
    g->reason = SHARC_DBG_NONE;
    while (c->cycles < end && !c->halted && !c->stop_req) {
        if (c->idle && c->a24_lazy) a24_full_start(c);    /* anomaly 15000024: no fetches */
        if (c->idle && !sharc_core_irq_pending(c)) {
            /* as sharc_core_run: skip to the end of the slice, the timer exact */
            uint64_t left = end - c->cycles;
            if ((c->mode2 & M2_TIMEN) && c->tcount <= left) {
                c->cycles += c->tcount;
                timer_tick(c, c->tcount);
                continue;
            }
            c->cycles = end;
            timer_tick(c, left);
            break;
        }
        /* does the step execute the instruction at c->pc (or take an interrupt first)? */
        bool runs = !(c->db_slots == 0 && irq_ready(c));
        bool watched = false;
        if (runs) {
            if (!(g->skip && c->pc == g->skip_pc)) {
                for (int k = 0; k < g->nbp; k++) {
                    if (g->bp[k] == c->pc) {
                        g->reason = SHARC_DBG_BP;
                        g->hit_pc = c->pc;
                        return c->cycles - start;
                    }
                }
            }
            if (g->nwp && watch_hit(c, g)) {
                watched = true;
                g->hit_pc = c->pc;
            }
        }
        uint64_t in0 = c->insns;
        sharc_core_step(c);
        if (c->insns != in0) {
            g->skip = false;
            if (watched) {
                g->reason = SHARC_DBG_WATCH;
                break;
            }
            if (g->step && --g->step == 0) {
                g->reason = SHARC_DBG_STEP;
                break;
            }
        }
    }
    return c->cycles - start;
}

SH_FAST void sharc_core_init(SharcCore *c)
{
    memset(c, 0, sizeof(*c));
    c->blk[0] = calloc((size_t)SHARC_NBLK * SHARC_BLK_SHORTS, sizeof(uint16_t));
    for (int k = 1; k < SHARC_NBLK; k++) {
        c->blk[k] = c->blk[0] + (size_t)k * SHARC_BLK_SHORTS;
    }
    c->dec = calloc(DEC_N, sizeof(SharcDec));
    c->dec_gen = 1;
    c->lend = 0xFFFFFFFF;
    c->codemap = calloc(CODEMAP_N, 1);
    for (uint32_t k = 0; k < CODEMAP_N; k++) {
        if (!sh_ram_short(k << 6)) c->codemap[k] = CM_NORAM;     /* chunks never straddle */
    }
    c->codemap_real = c->codemap;
    for (int k = 0; k < SHARC_NBLK; k++) c->dma_cyc[k] = UINT64_MAX;
    c->dma_cyc_any = UINT64_MAX;
}

SH_FAST void sharc_core_free(SharcCore *c)
{
    free(c->blk[0]);
    for (int k = 0; k < SHARC_NBLK; k++) {
        c->blk[k] = NULL;
    }
    free(c->dec);
    c->dec = NULL;
    free(c->dec_list);
    c->dec_list = NULL;
    c->dec_nlist = c->dec_caplist = 0;
    free(c->codemap_real);
    c->codemap = c->codemap_real = NULL;
    if (c->a24) {
        free(c->a24->shadow);
        free(c->a24);
        c->a24 = NULL;
    }
    c->a24_on = c->a24_lazy = false;
}

SH_FAST void sharc_core_reset(SharcCore *c, uint32_t start_pc)
{
    memset(c->r, 0, sizeof(c->r));
    memset(c->r_alt, 0, sizeof(c->r_alt));
    c->mode1 = 0;
    c->mode2 = 0x42000000;     /* processor id bits */
    c->mmask = 0x00200000;     /* PEYEN cleared on status push */
    c->astat[0] = c->astat[1] = 0;
    c->stky[0] = ST_PCEM | ST_SSEM | ST_LSEM;
    c->stky[1] = 0;
    c->irptl = c->imask = c->imaskp = c->lirptl = 0;
    c->imask = 0x3;
    c->fpi_noaot = false;
    c->lat_pend = false;
    c->a23_pend = c->a23_dm = false;
    if (c->a24_on || c->a24_lazy) a24_stop(c);
    for (int k = 0; k < SHARC_NBLK; k++) c->dma_cyc[k] = UINT64_MAX;
    c->dma_cyc_any = UINT64_MAX;
    c->irq_dirty = true;
    c->pcsp = c->lsp = c->ssp = 0;
    c->lend = 0xFFFFFFFF;
    c->curlcntr = 0xFFFFFFFF;
    c->db_slots = 0;
    c->idle = false;
    c->idle_slot_ok = false;
    c->imdw = 0;
    c->arith_loops = 0;
    c->ast_hp = 0;
    c->imdw_pend = false;
    c->halted = false;
    c->bff_wp = 0;
    c->pc = start_pc;
    sharc_core_flush_dcache(c);
}

/* ======================================================================= */
/* boot stream (ADI 2147x boot kernel block format, as used by IC-705 r1)   */
/* ======================================================================= */

static int boot_blocks_i(SharcCore *c, const uint32_t *w, unsigned n, uint32_t *entry);

/* a loader, not the core or DMA: its writes are committed at once (anomaly 15000024) */
SH_FAST int sharc_boot_blocks(SharcCore *c, const uint32_t *w, unsigned n, uint32_t *entry)
{
    c->ext_write = true;
    int r = boot_blocks_i(c, w, n, entry);
    c->ext_write = false;
    return r;
}

SH_FAST static int boot_blocks_i(SharcCore *c, const uint32_t *w, unsigned n, uint32_t *entry)
{
    unsigned p = 0;
    int blocks = 0;
    /* kernel: 256 x 48-bit words at 0x8C000 (384 u32, little-endian packed) */
    if (n < 384) return -1;
    for (unsigned k = 0; k < 256; k++) {
        uint64_t v;
        unsigned bitpos = k * 48, wi = bitpos / 32, sh = bitpos % 32;
        v = ((uint64_t)w[wi] >> sh) | ((uint64_t)w[wi + 1] << (32 - sh));
        if (sh > 16 && wi + 2 < n) v |= (uint64_t)w[wi + 2] << (64 - sh);
        sharc_mem_write48(c, 0x8C000 + k, v & 0xFFFFFFFFFFFFull);
    }
    p = 384;
    while (p + 3 <= n) {
        uint32_t tag = w[p], cnt = w[p + 1], addr = w[p + 2];
        p += 3;
        blocks++;
        switch (tag & 0xFF) {
        case 0: /* FINAL_INIT: 256 x 48-bit into 0x8C000 */
            if (p + 384 > n) return -2;
            for (unsigned k = 0; k < 256; k++) {
                unsigned bitpos = k * 48, wi = p + bitpos / 32, sh = bitpos % 32;
                uint64_t v = ((uint64_t)w[wi] >> sh) | ((uint64_t)w[wi + 1] << (32 - sh));
                if (sh > 16) v |= (uint64_t)w[wi + 2] << (64 - sh);
                sharc_mem_write48(c, 0x8C000 + k, v & 0xFFFFFFFFFFFFull);
            }
            p += 384;
            /* The end state of ADI's kernel (run for real with RZA1H_SHARC_BOOT=rom): PX = the
             * header's ADDRESS << 16 | COUNT >> 16 (PUSH STS), I8 = 0x8C030 (the SPI vector its
             * own final DMA code occupied) and that slot restored to PX. The kernel gets there
             * with a self-patching two-instruction DO loop over RSTI: the loader's RSTI word
             * (DM(I4,M5)=R9, PM(I12,M13)=R11, with SYSCTL.IMDW0 set) restores SYSCTL and writes
             * PM(0,I8)=PX over itself, and the loop's extra pass runs that. Then 0x8C005 JUMPs to
             * the C runtime start. Here the slot is written directly and the core starts at
             * 0x8C005; the RSTI word keeps the loader's version (the real kernel leaves
             * PM(0,I8)=PX there). */
            sharc_mem_write48(c, SHARC_IVT_RAM + 0x30, ((uint64_t)addr << 16) & 0xFFFFFFFFFFFFull);
            c->px = (((uint64_t)addr << 16) & 0xFFFFFFFFFFFFull) << 16;
            c->i[8] = SHARC_IVT_RAM + 0x30;
            if (entry) *entry = SHARC_IVT_RAM + 4 * SH_INT_RSTI + 1;
            sharc_core_flush_dcache(c);
            return blocks;
        case 1: /* ZERO_LDATA (width by address space) */
            for (uint32_t k = 0; k < cnt; k++) {
                if (addr_class(addr) == AC_SW) sharc_mem_write16(c, addr + k, 0);
                else sharc_mem_write32(c, addr + k, 0);
            }
            break;
        case 2: /* ZERO_L48 */
            for (uint32_t k = 0; k < cnt; k++) sharc_mem_write48(c, addr + k, 0);
            break;
        case 3: /* INIT_L16 */
            for (uint32_t k = 0; k < cnt; k++) {
                uint32_t v = w[p + k / 2];
                sharc_mem_write16(c, addr + k, (k & 1) ? v >> 16 : v & 0xFFFF);
            }
            p += (cnt + 1) / 2;
            break;
        case 4: /* INIT_L32 */
            for (uint32_t k = 0; k < cnt; k++) {
                if (addr_class(addr) == AC_SW) sharc_mem_write16(c, addr + k, w[p + k]);
                else sharc_mem_write32(c, addr + k, w[p + k]);
            }
            p += cnt;
            break;
        case 5: { /* INIT_L48 */
            unsigned nw = 3 * ((cnt + 1) / 2);
            for (uint32_t k = 0; k < cnt; k++) {
                unsigned bitpos = k * 48, wi = p + bitpos / 32, sh = bitpos % 32;
                uint64_t v = ((uint64_t)w[wi] >> sh) | ((uint64_t)w[wi + 1] << (32 - sh));
                if (sh > 16) v |= (uint64_t)w[wi + 2] << (64 - sh);
                sharc_mem_write48(c, addr + k, v & 0xFFFFFFFFFFFFull);
            }
            p += nw;
            break;
        }
        default:
            return -3;
        }
    }
    return -4;
}
