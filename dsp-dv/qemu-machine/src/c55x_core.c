/*
 * TMS320C55x v3.x CPU interpreter (TMS320C5517, IC-705 DV-DSP IC602).
 *
 * Programmer's model per TI SWPU073E / SWPU067E (see c55x_core.h and
 * docs/research/c55x_core.md). Section references [CPU] = SWPU073E, [MN] = SWPU067E.
 *
 * Structure: decode cache (c55x_dec.c) -> packet (1 instruction or a parallel pair) ->
 * c55x_exec.inc (one case per Table 6-1 row). The pipeline is protected ([CPU] 1.7.2), so
 * sequential instructions behave as if executed one after the other; a parallel pair reads its
 * operands before either instruction writes (the second instruction runs on a copy of the
 * register file taken before the first, and the changed bits are merged, see exec_pair()).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
/* Speed: QEMU builds with -ftrivial-auto-var-init=zero and -fstack-protector-strong. In the
 * interpreter they zero the per-packet copies (C55Regs of a parallel pair, C55Insn outside the
 * decode cache, XCtx...) and guard every frame with an array: the standalone RX benchmark ran
 * 14.4 s with them against 10.1 s without (round 7). Before any #include, so that the whole
 * translation unit has the same options (inlining). Same in c55x_dec.c / c55x_periph.c.
 * The core alone is built at -O3 (-7 % host cycles on the RX benchmark, 2026-11-24 speed round);
 * an optimize pragma with -O3 resets the level's flags, so QEMU's semantic ones (-fwrapv,
 * -fno-strict-aliasing) are restated. -fzero-call-used-regs: C55_FAST (c55x_core.h). */
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#pragma GCC optimize("O3", "no-strict-aliasing", "wrapv", "no-stack-protector", "trivial-auto-var-init=uninitialized")
#endif
#include <stdlib.h>
#include <string.h>
#include "c55x_core.h"

#define M40B   0xFFFFFFFFFFull
#define SX40(v) ((int64_t)((uint64_t)(v) << 24) >> 24)
#define SX32(v) ((int64_t)(int32_t)(uint32_t)(v))
#define SX16(v) ((int32_t)(int16_t)(uint16_t)(v))
#define SX17(v) ((int32_t)((uint32_t)(v) << 15) >> 15)

typedef C55Core CPU;
#define AGR(c) ((c)->ag ? (c)->ag : &(c)->r)

/* ======================================================================================
 * register file helpers
 * ==================================================================================== */

/* FSSS/FDDD selectors: 0-3 AC0-3, 4-7 T0-3, 8-15 AR0-7 */
static inline bool is_ac(int r) { return r < 4; }

static inline uint16_t ar16(CPU *c, int n) { return (uint16_t)c->r.xar[n]; }
static inline void set_ar16(CPU *c, int n, uint16_t v) { c->r.xar[n] = (c->r.xar[n] & 0x7F0000u) | v; }
static inline uint16_t cdp16(CPU *c) { return (uint16_t)c->r.xcdp; }
static inline void set_cdp16(CPU *c, uint16_t v) { c->r.xcdp = (c->r.xcdp & 0x7F0000u) | v; }

static inline uint16_t sp16(CPU *c) { return (uint16_t)c->r.xsp; }
static inline uint16_t ssp16(CPU *c) { return (uint16_t)c->r.xssp; }
static inline void set_sp16(CPU *c, uint16_t v) { c->r.xsp = (c->r.xsp & 0x7F0000u) | v; c->sp_init = true; }
static inline void set_ssp16(CPU *c, uint16_t v) { c->r.xssp = (c->r.xssp & 0x7F0000u) | v; c->ssp_init = true; }
C55_FAST static inline void set_sph(CPU *c, uint16_t v)
{
    uint32_t h = (uint32_t)(v & 0x7F) << 16;
    c->r.xsp = h | (c->r.xsp & 0xFFFF);
    c->r.xssp = h | (c->r.xssp & 0xFFFF);
}

/* 16-bit view of a FSSS register (ACx -> bits 15..0) */
C55_FAST static inline uint16_t reg16(CPU *c, int r)
{
    if (r < 4) return (uint16_t)c->r.ac[r];
    if (r < 8) return c->r.t[r - 4];
    return ar16(c, r - 8);
}

C55_FAST static inline void set_reg16(CPU *c, int r, uint16_t v)
{
    if (r < 4) c->r.ac[r] = (uint64_t)SX40(0) | v;     /* callers use set_ac for ACs */
    else if (r < 8) c->r.t[r - 4] = v;
    else set_ar16(c, r - 8, v);
}

static inline int64_t acv(CPU *c, int n) { return SX40(c->r.ac[n]); }
static inline void set_acraw(CPU *c, int n, int64_t v) { c->r.ac[n] = (uint64_t)v & M40B; }

/* ======================================================================================
 * memory
 * ==================================================================================== */

static uint16_t mmr_read(CPU *c, uint32_t a);
static void mmr_write(CPU *c, uint32_t a, uint16_t v);

/* a decode at byte pc reads bytes pc..pc+7 (the decoder looks at 8: instruction, Smem
 * extension, qualifier); a packet at pc depends on the decodes at pc and pc + len1 (len1 <= 8):
 * bytes pc..pc+15 */
#define C55_DEC_SPAN    8
#define C55_PKT_SPAN    16
#define C55_BLK_SHIFT   5

#define C55_SDC_N 256                   /* soft-dual split cache (sd_split) */
struct C55SdEnt {
    uint8_t key[24];
    bool valid;
    C55Insn a, b;
};

C55_FAST void c55_invalidate(C55Core *c, uint32_t w)
{
    uint32_t b = w * 2;
    if (b >= C55_RAM_WORDS * 2) {
        return;
    }
    uint32_t lo = b >= C55_PKT_SPAN - 1 ? b - (C55_PKT_SPAN - 1) : 0;
    if (!c->codeblk[lo >> C55_BLK_SHIFT] && !c->codeblk[(b + 1) >> C55_BLK_SHIFT]) {
        return;                 /* no decode cached around here: a data write */
    }
    for (uint32_t i = lo; i <= b + 1; i++) {
        c->pkt[i] = 0;
    }
    lo = b >= C55_DEC_SPAN - 1 ? b - (C55_DEC_SPAN - 1) : 0;
    for (uint32_t i = lo; i <= b + 1; i++) {
        c->dvalid[i] = 0;
    }
}

/* repeated-pass skip: a RAM word is about to change while a pass is tracked (first change of
 * the word in this pass: keep its old value) */
C55_FAST static inline void sk_log(C55Core *c, uint32_t a)
{
    if (!c->sk_track || c->sk_stamp[a] == c->sk_gen) {
        return;
    }
    c->sk_stamp[a] = c->sk_gen;
    if (c->sk_wn >= C55_SK_LOG) {
        c->sk_track = false;
        return;
    }
    c->sk_wa[c->sk_wn] = a;
    c->sk_wv[c->sk_wn++] = c->ram[a];
}

C55_FAST void c55_flush_dcache(C55Core *c)
{
    memset(c->dvalid, 0, C55_RAM_WORDS * 2);
    memset(c->pkt, 0, C55_RAM_WORDS * 2 * sizeof(uint16_t));
    memset(c->codeblk, 0, (C55_RAM_WORDS * 2) >> C55_BLK_SHIFT);
}

C55_FAST uint16_t c55_dread(C55Core *c, uint32_t a)
{
    a &= 0x7FFFFF;
    if (a < C55_MMR_END) {
        return mmr_read(c, a);
    }
#ifdef C55_PCHIST
    {
        /* debug builds: C55_RWATCH=lo-hi (word addresses): log reads there, the first 4 per pc */
        static long lo = -2, hi;
        static uint32_t seen_pc[256], seen_n[256];
        if (lo == -2) {
            const char *e = getenv("C55_RWATCH");
            char *q;
            lo = e ? strtol(e, &q, 16) : -1;
            hi = e && *q == '-' ? strtol(q + 1, NULL, 16) : lo;
        }
        if ((long)a >= lo && (long)a <= hi && c->log) {
            unsigned h = c->last_pc & 255;
            if (seen_pc[h] != c->last_pc) { seen_pc[h] = c->last_pc; seen_n[h] = 0; }
            if (seen_n[h]++ < 4) {
                char m[96];
                snprintf(m, sizeof(m), "rwatch %06x -> %04x pc %06x insn %llu", a,
                         a < C55_RAM_WORDS ? c->ram[a] : 0, c->last_pc, (unsigned long long)c->insns);
                c->log(c->opaque, m);
            }
        }
    }
#endif
    if (a < C55_RAM_WORDS) {
        return c->ram[a];
    }
    if (a >= C55_ROM_WBASE && !(c->r.st3 & ST3_MPNMC)) {
        return c->rom ? c->rom[a - C55_ROM_WBASE] : 0;
    }
    c->sk_track = false;                    /* EMIF: outside the core */
    return c->ext_rd ? c->ext_rd(c->opaque, a) : 0;
}

C55_FAST void c55_dwrite(C55Core *c, uint32_t a, uint16_t v)
{
    a &= 0x7FFFFF;
    if (c->suppress_wr) {
        return;
    }
    if (a < C55_MMR_END) {
        c->sk_track = false;
        mmr_write(c, a, v);
        return;
    }
#ifdef C55_PCHIST
    {
        /* debug builds: C55_WATCH=word address: log every write there */
        static long w = -2;
        if (w == -2) { const char *e = getenv("C55_WATCH"); w = e ? strtol(e, NULL, 16) : -1; }
        if ((long)a == w && c->log) {
            char m[96];
            snprintf(m, sizeof(m), "watch %06x = %04x pc %06x insn %llu", a, v, c->last_pc, (unsigned long long)c->insns);
            c->log(c->opaque, m);
            /* C55_WATCHHALT=pc: stop after a write there by the packet at pc */
            const char *h = getenv("C55_WATCHHALT");
            if (h && strtoul(h, NULL, 16) == c->last_pc) {
                snprintf(c->errbuf, sizeof(c->errbuf), "watch halt");
                c->halted = true;
            }
        }
    }
#endif
    if (a < C55_RAM_WORDS) {
        if (c->wb_on && c->wb_n < 16) {
            c->wb_a[c->wb_n] = a;
            c->wb_v[c->wb_n++] = v;
            return;
        }
        if (c->ram[a] != v) {
            sk_log(c, a);
            c->ram[a] = v;
            c55_invalidate(c, a);
        }
        return;
    }
    if (a >= C55_ROM_WBASE && !(c->r.st3 & ST3_MPNMC)) {
        return;
    }
    c->sk_track = false;
    if (c->ext_wr) {
        c->ext_wr(c->opaque, a, v);
    }
}

/* the interpreter's data accesses: on-chip RAM inline (the same as c55_dread / c55_dwrite
 * there), everything else (MMRs, ROM, EMIF, the pair write buffer, XCCPART) through them */
C55_FAST static inline uint16_t dread(CPU *c, uint32_t a)
{
#ifndef C55_PCHIST
    a &= 0x7FFFFF;
    if (a - C55_MMR_END < C55_RAM_WORDS - C55_MMR_END) {
        return c->ram[a];
    }
#endif
    return c55_dread(c, a);
}

C55_FAST static inline void dwrite(CPU *c, uint32_t a, uint16_t v)
{
#ifndef C55_PCHIST
    a &= 0x7FFFFF;
    if (a - C55_MMR_END < C55_RAM_WORDS - C55_MMR_END && !c->suppress_wr && !c->wb_on) {
        if (c->ram[a] != v) {
            sk_log(c, a);
            c->ram[a] = v;
            c55_invalidate(c, a);
        }
        return;
    }
#endif
    c55_dwrite(c, a, v);
}

C55_FAST uint8_t c55_pfetch8(C55Core *c, uint32_t b)
{
    b &= 0xFFFFFF;
    uint16_t w = c55_dread(c, b >> 1);
    return (b & 1) ? (uint8_t)w : (uint8_t)(w >> 8);
}

C55_FAST static inline uint16_t ioread(CPU *c, uint16_t a)
{
    if (c->sk_track && !(c->io_pure && c->io_pure(c->opaque, a))) {
        c->sk_track = false;
    }
    return c->io_rd ? c->io_rd(c->opaque, a) : 0;
}

C55_FAST static inline void iowrite(CPU *c, uint16_t a, uint16_t v)
{
    c->sk_track = false;
    if (c->io_wr && !c->suppress_wr) {
        c->io_wr(c->opaque, a, v);
    }
}

/* ---- memory-mapped CPU registers ([CPU] Table 2-2) ---------------------------------- */
C55_FAST static uint16_t mmr_read(CPU *c, uint32_t a)
{
    C55Regs *r = &c->r;
    switch (a) {
    case 0x00: return r->ier0;
    case 0x01: return r->ifr0;
    case 0x02: case 0x06: return r->st0;
    case 0x03: case 0x07: return r->st1;
    case 0x04: case 0x1D: return r->st3;
    case 0x08: return (uint16_t)r->ac[0];
    case 0x09: return (uint16_t)(r->ac[0] >> 16);
    case 0x0A: return (uint16_t)((r->ac[0] >> 32) & 0xFF);
    case 0x0B: return (uint16_t)r->ac[1];
    case 0x0C: return (uint16_t)(r->ac[1] >> 16);
    case 0x0D: return (uint16_t)((r->ac[1] >> 32) & 0xFF);
    case 0x0E: case 0x23: return r->t[3];
    case 0x0F: return r->trn0;
    case 0x10: case 0x11: case 0x12: case 0x13: case 0x14: case 0x15: case 0x16: case 0x17:
        return ar16(c, a - 0x10);
    case 0x18: case 0x4D: return sp16(c);
    case 0x19: return r->bk03;
    case 0x1A: return r->brc0;
    case 0x1B: case 0x3D: return (uint16_t)r->rsa0;
    case 0x1C: case 0x3F: return (uint16_t)r->rea0;
    case 0x20: case 0x21: case 0x22: return r->t[a - 0x20];
    case 0x24: return (uint16_t)r->ac[2];
    case 0x25: return (uint16_t)(r->ac[2] >> 16);
    case 0x26: return (uint16_t)((r->ac[2] >> 32) & 0xFF);
    case 0x27: return cdp16(c);
    case 0x28: return (uint16_t)r->ac[3];
    case 0x29: return (uint16_t)(r->ac[3] >> 16);
    case 0x2A: return (uint16_t)((r->ac[3] >> 32) & 0xFF);
    case 0x2B: return (uint16_t)(r->xdp >> 16);
    case 0x2E: return (uint16_t)r->xdp;
    case 0x2F: return r->pdp;
    case 0x30: return r->bk47;
    case 0x31: return r->bkc;
    case 0x32: case 0x33: case 0x34: case 0x35: case 0x36: return r->bsa[a - 0x32];
    case 0x37: return r->bios37;
    case 0x38: return r->trn1;
    case 0x39: return r->brc1;
    case 0x3A: return r->brs1;
    case 0x3B: return r->csr;
    case 0x3C: return (uint16_t)(r->rsa0 >> 16);
    case 0x3E: return (uint16_t)(r->rea0 >> 16);
    case 0x40: return (uint16_t)(r->rsa1 >> 16);
    case 0x41: return (uint16_t)r->rsa1;
    case 0x42: return (uint16_t)(r->rea1 >> 16);
    case 0x43: return (uint16_t)r->rea1;
    case 0x44: return r->rptc;
    case 0x45: return r->ier1;
    case 0x46: return r->ifr1;
    case 0x47: return r->dbier0;
    case 0x48: return r->dbier1;
    case 0x49: return r->ivpd;
    case 0x4A: return r->ivph;
    case 0x4B: return r->st2;
    case 0x4C: return ssp16(c);
    case 0x4E: return (uint16_t)(r->xsp >> 16);
    case 0x4F: return (uint16_t)(r->xcdp >> 16);
    default: return 0;      /* reserved */
    }
}

/* protected-address writes (C54x aliases 0x06, 0x07, 0x1D): highlighted bits keep their value
 * ([CPU] Figure 2-16 note) */
#define ST0_PROT (ST0_ACOV2 | ST0_ACOV3 | ST0_TC1)
#define ST1_PROT (ST1_M40 | ST1_C54CM)
#define ST3_PROT (ST3_CAFRZ | ST3_CAEN | ST3_CACLR | ST3_HINT | ST3_CBERR | ST3_SATA)

C55_FAST static void set_st1(CPU *c, uint16_t v)
{
    uint16_t old = c->r.st1;
    c->r.st1 = v;
    if (((old ^ v) & ST1_XF) && c->xf_changed) {
        c->sk_track = false;
        c->xf_changed(c->opaque, (v & ST1_XF) != 0);
    }
}

C55_FAST static void mmr_write(CPU *c, uint32_t a, uint16_t v)
{
    C55Regs *r = &c->r;
    switch (a) {
    case 0x00: r->ier0 = v & 0xFFFC; break;
    case 0x01: r->ifr0 &= ~(v & 0xFFFC); break;    /* write 1 to clear ([CPU] 2.7.1) */
    case 0x02: r->st0 = v; break;
    case 0x06: r->st0 = (r->st0 & ST0_PROT) | (v & ~ST0_PROT); break;
    case 0x03: set_st1(c, v); break;
    case 0x07: set_st1(c, (r->st1 & ST1_PROT) | (v & ~ST1_PROT)); break;
    case 0x04: r->st3 = (v & ~0x0F00) | 0x0C00; break;
    case 0x1D: r->st3 = (((r->st3 & ST3_PROT) | (v & ~ST3_PROT)) & ~0x0F00) | 0x0C00; break;
    case 0x08: r->ac[0] = (r->ac[0] & ~0xFFFFull) | v; break;
    case 0x09: r->ac[0] = (r->ac[0] & ~0xFFFF0000ull) | ((uint64_t)v << 16); break;
    case 0x0A: r->ac[0] = (r->ac[0] & 0xFFFFFFFFull) | ((uint64_t)(v & 0xFF) << 32); break;
    case 0x0B: r->ac[1] = (r->ac[1] & ~0xFFFFull) | v; break;
    case 0x0C: r->ac[1] = (r->ac[1] & ~0xFFFF0000ull) | ((uint64_t)v << 16); break;
    case 0x0D: r->ac[1] = (r->ac[1] & 0xFFFFFFFFull) | ((uint64_t)(v & 0xFF) << 32); break;
    case 0x0E: case 0x23: r->t[3] = v; break;
    case 0x0F: r->trn0 = v; break;
    case 0x10: case 0x11: case 0x12: case 0x13: case 0x14: case 0x15: case 0x16: case 0x17:
        set_ar16(c, a - 0x10, v); break;
    case 0x18: case 0x4D: set_sp16(c, v); break;
    case 0x19: r->bk03 = v; break;
    case 0x1A: r->brc0 = v; break;
    case 0x1B: case 0x3D: r->rsa0 = (r->rsa0 & 0xFF0000) | v; break;
    case 0x1C: case 0x3F: r->rea0 = (r->rea0 & 0xFF0000) | v; break;
    case 0x20: case 0x21: case 0x22: r->t[a - 0x20] = v; break;
    case 0x24: r->ac[2] = (r->ac[2] & ~0xFFFFull) | v; break;
    case 0x25: r->ac[2] = (r->ac[2] & ~0xFFFF0000ull) | ((uint64_t)v << 16); break;
    case 0x26: r->ac[2] = (r->ac[2] & 0xFFFFFFFFull) | ((uint64_t)(v & 0xFF) << 32); break;
    case 0x27: set_cdp16(c, v); break;
    case 0x28: r->ac[3] = (r->ac[3] & ~0xFFFFull) | v; break;
    case 0x29: r->ac[3] = (r->ac[3] & ~0xFFFF0000ull) | ((uint64_t)v << 16); break;
    case 0x2A: r->ac[3] = (r->ac[3] & 0xFFFFFFFFull) | ((uint64_t)(v & 0xFF) << 32); break;
    case 0x2B: r->xdp = ((uint32_t)(v & 0x7F) << 16) | (r->xdp & 0xFFFF); break;
    case 0x2E: r->xdp = (r->xdp & 0x7F0000) | v; break;
    case 0x2F: r->pdp = v & 0x1FF; break;
    case 0x30: r->bk47 = v; break;
    case 0x31: r->bkc = v; break;
    case 0x32: case 0x33: case 0x34: case 0x35: case 0x36: r->bsa[a - 0x32] = v; break;
    case 0x37: r->bios37 = v; break;
    case 0x38: r->trn1 = v; break;
    case 0x39: r->brc1 = v; r->brs1 = v; break;     /* [CPU] Table 2-2 note 3 */
    case 0x3A: r->brs1 = v; break;
    case 0x3B: r->csr = v; break;
    case 0x3C: r->rsa0 = ((uint32_t)(v & 0xFF) << 16) | (r->rsa0 & 0xFFFF); break;
    case 0x3E: r->rea0 = ((uint32_t)(v & 0xFF) << 16) | (r->rea0 & 0xFFFF); break;
    case 0x40: r->rsa1 = ((uint32_t)(v & 0xFF) << 16) | (r->rsa1 & 0xFFFF); break;
    case 0x41: r->rsa1 = (r->rsa1 & 0xFF0000) | v; break;
    case 0x42: r->rea1 = ((uint32_t)(v & 0xFF) << 16) | (r->rea1 & 0xFFFF); break;
    case 0x43: r->rea1 = (r->rea1 & 0xFF0000) | v; break;
    case 0x44: r->rptc = v; break;
    case 0x45: r->ier1 = v & 0x07FF; break;
    case 0x46: r->ifr1 &= ~(v & 0x07FF); break;
    case 0x47: r->dbier0 = v & 0xFFFC; break;
    case 0x48: r->dbier1 = v & 0x07FF; break;
    case 0x49: r->ivpd = v; break;
    case 0x4A: r->ivph = v; break;
    case 0x4B: r->st2 = (v & ~0x6200) | 0x6000; break;
    case 0x4C: set_ssp16(c, v); break;
    case 0x4E: set_sph(c, v); break;
    case 0x4F: r->xcdp = ((uint32_t)(v & 0x7F) << 16) | (r->xcdp & 0xFFFF); break;
    default: break;
    }
}

/* ======================================================================================
 * addressing ([CPU] chapter 6, [MN] Table 6-2)
 * ==================================================================================== */

typedef struct {
    uint32_t a;     /* 23-bit word address, or 16-bit I/O address */
    bool io;        /* I/O space */
    bool mmr;       /* forced MMR page (mmap) */
} EA;

/* BSA / BK for a pointer: n = 0..7 ARn, 8 = CDP */
C55_FAST static inline bool circ_on(CPU *c, int n, const C55Insn *d)
{
    if (d->q_lr) return false;
    if (d->q_cr) return true;
    return n == 8 ? (AGR(c)->st2 & ST2_CDPLC) != 0 : (AGR(c)->st2 >> n) & 1;
}

C55_FAST static inline uint16_t circ_bk(CPU *c, int n)
{
    if (AGR(c)->st1 & ST1_C54CM) return AGR(c)->bk03;    /* C54x compatible: BK03 for all ARs */
    return n == 8 ? AGR(c)->bkc : n < 4 ? AGR(c)->bk03 : AGR(c)->bk47;
}

C55_FAST static inline uint16_t circ_bsa(CPU *c, int n)
{
    return n == 8 ? AGR(c)->bsa[4] : AGR(c)->bsa[n >> 1];
}

/* step a 16-bit pointer index circularly ([CPU] 6.10.2: buffer of BK words starting on an
 * N-bit boundary, 2^N > BK) */
C55_FAST static uint16_t circ_step(uint16_t p, int32_t step, uint16_t bk)
{
    if (bk == 0) {
        return (uint16_t)(p + step);
    }
    uint32_t nb = 1;
    while (nb <= bk) nb <<= 1;
    uint16_t base = p & ~(nb - 1);
    int32_t off = (p & (nb - 1)) + step;
    while (off >= bk) off -= bk;
    while (off < 0) off += bk;
    return (uint16_t)(base | off);
}

/* pointer modifications made by the address generators (kept by XCCPART-false, see run loop) */
C55_FAST static inline void ea_ptr(CPU *c, int n, uint32_t v)
{
    if (n == 8) c->r.xcdp = v & 0x7FFFFF;
    else c->r.xar[n] = v & 0x7FFFFF;
    c->ea_mod |= 1u << n;
    if (c->ag) {
        /* in a pair after an AD-phase instruction: the next operand of this instruction
         * (Xmem then Ymem, Smem then Cmem on the same pointer) sees the modification, as in
         * a lone instruction (checker pair mode, round 7) */
        if (n == 8) c->ag->xcdp = v & 0x7FFFFF;
        else c->ag->xar[n] = v & 0x7FFFFF;
    }
}

/* index register of the T0/AR0 modes: T0, or AR0 with C54CM = 1 ([CPU] Table 6-3: "If C54CM = 1:
 * XARn = XARn + XAR0"; the 16-bit AR0 sign extended to 23 bits) */
C55_FAST static inline int32_t idx0(CPU *c)
{
    return (AGR(c)->st1 & ST1_C54CM) ? (int16_t)(uint16_t)AGR(c)->xar[0] : (int16_t)AGR(c)->t[0];
}

/* address generation for pointer n (0..7 XARn, 8 XCDP): off = offset not stored, pre / post =
 * stored modifications.
 * Linear: 23-bit arithmetic on XARn / XCDP ([CPU] 2.6.1: revision 3.0 "All arithmetic
 * operations for data address generation are based on 23-bit arithmetic", Table 6-3
 * "sign extended to 23 bits ... generated on 23-bit width"; a wrap past 7F FFFFh is not
 * supported, modelled as modulo 2^23).
 * Circular ([CPU] 6.10.2, Figure 6-14): the 16-bit ARn is modified inside the buffer
 * (ARnH unchanged) and the address is the 23-bit sum ARnH:ARn + BSAxx. */
C55_FAST static uint32_t agen(CPU *c, const C55Insn *d, int n, int32_t off, int32_t pre, int32_t post)
{
    uint32_t x = n == 8 ? AGR(c)->xcdp : AGR(c)->xar[n];
    if (circ_on(c, n, d)) {
        uint16_t bk = circ_bk(c, n);
        uint16_t v = (uint16_t)x;
        if (pre) v = circ_step(v, pre, bk);
        uint16_t a16 = off ? circ_step(v, off, bk) : v;
        uint32_t a = (((x & 0x7F0000u) | a16) + circ_bsa(c, n)) & 0x7FFFFF;
        if (post) v = circ_step(v, post, bk);
        if (pre || post) ea_ptr(c, n, (x & 0x7F0000u) | v);
        return a;
    }
    uint32_t nx = (x + (uint32_t)pre) & 0x7FFFFF;
    uint32_t a = (nx + (uint32_t)off) & 0x7FFFFF;
    if (pre || post) ea_ptr(c, n, nx + (uint32_t)post);
    return a;
}

C55_FAST static uint16_t bitrev_add(uint16_t a, uint16_t b, bool sub)
{
    /* reverse-carry addition ([CPU] 6.4.1 *(ARn +/- T0B)) on the 16-bit ARn [G: the width of the
     * reverse carry propagation is not given; ARnH unchanged] */
    uint16_t ra = 0, rb = 0;
    for (int i = 0; i < 16; i++) {
        ra |= ((a >> i) & 1) << (15 - i);
        rb |= ((b >> i) & 1) << (15 - i);
    }
    uint16_t rs = sub ? (uint16_t)(ra - rb) : (uint16_t)(ra + rb);
    uint16_t r = 0;
    for (int i = 0; i < 16; i++) {
        r |= ((rs >> i) & 1) << (15 - i);
    }
    return r;
}

/* *(ARn +/- T0B/AR0B): circular pointer: "BSAxx is added to ARn, but ARn is not modified"
 * ([CPU] Table 6-3 note) */
C55_FAST static uint32_t agen_bitrev(CPU *c, const C55Insn *d, int n, bool sub)
{
    uint32_t x = AGR(c)->xar[n];
    if (circ_on(c, n, d)) {
        return (x + circ_bsa(c, n)) & 0x7FFFFF;
    }
    uint16_t idx = (AGR(c)->st1 & ST1_C54CM) ? (uint16_t)AGR(c)->xar[0] : AGR(c)->t[0];
    ea_ptr(c, n, (x & 0x7F0000u) | bitrev_add((uint16_t)x, idx, sub));
    return x;
}

/* Smem effective address with pointer side effects */
static uint32_t xy_ea(CPU *c, const C55Insn *d, int n, int mod, int lmem);
C55_FAST static EA smem_ea(CPU *c, const C55Insn *d, int lmem)
{
    EA e = {0, false, false};
    uint8_t a = d->smem;
    bool port = d->q_port != 0;
    if (d->sd) {
        /* soft-dual sub-instruction: the operand is the header's Xmem / Ymem */
        e.a = d->sd == 1 ? xy_ea(c, d, d->xar, d->xmod, lmem) : xy_ea(c, d, d->yar, d->ymod, lmem);
        return e;
    }
    if (!(a & 1)) {
        /* direct addressing stays on the 16 LSBs ([CPU] 2.6.1 exceptions, 6.3) */
        uint32_t off = a >> 1;
        if (port) {
            e.io = true;
            e.a = ((uint32_t)c->r.pdp << 7) | off;      /* PDP direct ([CPU] 6.3.4) */
        } else if (d->q_mmap) {
            e.a = off;
            e.mmr = true;
        } else if (AGR(c)->st1 & ST1_CPL) {
            e.a = (AGR(c)->xsp & 0x7F0000) | (uint16_t)((uint16_t)AGR(c)->xsp + off);
        } else {
            e.a = (AGR(c)->xdp & 0x7F0000) | (uint16_t)((uint16_t)AGR(c)->xdp + off);
        }
        return e;
    }
    int p = a >> 5;
    int lm = lmem ? 2 : 1;
    if ((a & 0x1F) == 0x11) {
        switch (p) {
        case 0: e.a = (AGR(c)->xdp & 0x7F0000) | (d->ext & 0xFFFF); break;    /* *abs16(#k16) */
        case 1: e.a = d->ext & 0x7FFFFF; break;                             /* *(#k23) */
        case 2: e.a = d->ext & 0xFFFF; e.io = true; break;                  /* port(#k16) */
        case 3: e.a = agen(c, d, 8, 0, 0, 0); break;                        /* *CDP */
        case 4: e.a = agen(c, d, 8, 0, 0, lm); break;                       /* *CDP+ */
        case 5: e.a = agen(c, d, 8, 0, 0, -lm); break;                      /* *CDP- */
        case 6: e.a = agen(c, d, 8, (int16_t)d->ext, 0, 0); break;          /* *CDP(#K16) */
        case 7: e.a = agen(c, d, 8, 0, (int16_t)d->ext, 0); break;          /* *+CDP(#K16) */
        }
        if (port && !e.io) {
            e.io = true;
            e.a &= 0xFFFF;
        }
        return e;
    }
    int n = p;              /* ARn */
    if (!(a & 0x10)) {
        switch ((a >> 1) & 7) {
        case 0: e.a = agen(c, d, n, 0, 0, 0); break;                        /* *ARn */
        case 1: e.a = agen(c, d, n, 0, 0, lm); break;                       /* *ARn+ */
        case 2: e.a = agen(c, d, n, 0, 0, -lm); break;                      /* *ARn- */
        case 3: e.a = agen(c, d, n, 0, 0, idx0(c)); break;                  /* *(ARn+T0) */
        case 4: e.a = agen(c, d, n, 0, 0, -idx0(c)); break;                 /* *(ARn-T0) */
        case 5: e.a = agen(c, d, n, idx0(c), 0, 0); break;                  /* *ARn(T0) */
        case 6: e.a = agen(c, d, n, (int16_t)d->ext, 0, 0); break;          /* *ARn(#K16) */
        case 7: e.a = agen(c, d, n, 0, (int16_t)d->ext, 0); break;          /* *+ARn(#K16) */
        }
    } else if (AGR(c)->st2 & ST2_ARMS) {
        e.a = agen(c, d, n, (a >> 1) & 7, 0, 0);                            /* *ARn(short(#k)) */
    } else {
        int32_t t1 = (int16_t)AGR(c)->t[1];
        switch ((a >> 1) & 7) {
        case 1: e.a = agen(c, d, n, 0, 0, t1); break;                       /* *(ARn+T1) */
        case 2: e.a = agen(c, d, n, 0, 0, -t1); break;                      /* *(ARn-T1) */
        case 3: e.a = agen(c, d, n, t1, 0, 0); break;                       /* *ARn(T1) */
        case 4: e.a = agen(c, d, n, 0, lm, 0); break;                       /* *+ARn */
        case 5: e.a = agen(c, d, n, 0, -lm, 0); break;                      /* *-ARn */
        case 6: e.a = agen_bitrev(c, d, n, false); break;                   /* *(ARn+T0B) */
        case 7: e.a = agen_bitrev(c, d, n, true); break;                    /* *(ARn-T0B) */
        default: e.a = agen(c, d, n, 0, 0, 0); break;
        }
    }
    if (port) {
        /* I/O space accesses stay on 16 bits ([CPU] 2.6.1 exceptions) */
        e.io = true;
        e.a &= 0xFFFF;
    }
    return e;
}

/* Xmem / Ymem ([MN] Table 6-2 MMM, [CPU] Table 6-6) */
C55_FAST static uint32_t xy_ea(CPU *c, const C55Insn *d, int n, int mod, int lmem)
{
    n &= 7;
    int lm = lmem ? 2 : 1;
    int32_t t1 = (int16_t)AGR(c)->t[1];
    switch (mod) {
    case 1: return agen(c, d, n, 0, 0, lm);
    case 2: return agen(c, d, n, 0, 0, -lm);
    case 3: return agen(c, d, n, 0, 0, idx0(c));
    case 4: return agen(c, d, n, 0, 0, t1);
    case 5: return agen(c, d, n, 0, 0, -idx0(c));
    case 6: return agen(c, d, n, 0, 0, -t1);
    case 7: return agen(c, d, n, idx0(c), 0, 0);
    default: return agen(c, d, n, 0, 0, 0);
    }
}

/* Cmem ([MN] Table 6-2 mm, [CPU] Table 6-9): *CDP, *CDP+, *CDP-, *(CDP+T0) (AR0 with C54CM = 1) */
C55_FAST static uint32_t cmem_ea(CPU *c, const C55Insn *d, int lmem)
{
    int lm = lmem ? 2 : 1;
    switch (d->cmem) {
    case 1: return agen(c, d, 8, 0, 0, lm);
    case 2: return agen(c, d, 8, 0, 0, -lm);
    case 3: return agen(c, d, 8, 0, 0, idx0(c));
    default: return agen(c, d, 8, 0, 0, 0);
    }
}


C55_FAST static inline uint16_t ea_read(CPU *c, EA e)
{
    return e.io ? ioread(c, (uint16_t)e.a) : dread(c, e.a);
}

C55_FAST static inline void ea_write(CPU *c, EA e, uint16_t v)
{
    if (e.io) iowrite(c, (uint16_t)e.a, v);
    else dwrite(c, e.a, v);
}

/* long word: MSW at the address, LSW at address ^ 1 ([CPU] 3.3.3) */
C55_FAST static inline uint32_t lread(CPU *c, uint32_t a)
{
    return ((uint32_t)dread(c, a) << 16) | dread(c, a ^ 1);
}

C55_FAST static inline void lwrite(CPU *c, uint32_t a, uint32_t v)
{
    dwrite(c, a, (uint16_t)(v >> 16));
    dwrite(c, a ^ 1, (uint16_t)v);
}

/* ======================================================================================
 * D-unit / A-unit arithmetic
 * ==================================================================================== */

static inline bool m40(CPU *c) { return (c->r.st1 & ST1_M40) != 0; }
static inline bool sxmd(CPU *c) { return (c->r.st1 & ST1_SXMD) != 0; }

C55_FAST static inline void set_acov(CPU *c, int n)
{
    static const uint16_t b[4] = { ST0_ACOV0, ST0_ACOV1, ST0_ACOV2, ST0_ACOV3 };
    c->r.st0 |= b[n];
}

C55_FAST static inline void set_carry(CPU *c, bool v)
{
    if (v) c->r.st0 |= ST0_CARRY; else c->r.st0 &= ~ST0_CARRY;
}

static inline bool carry(CPU *c) { return (c->r.st0 & ST0_CARRY) != 0; }

/* overflow check + saturation of a D-unit result (exact value v) into ACn;
 * m40l: M40 locally forced (the "40" keyword) */
C55_FAST static void ac_store(CPU *c, int n, int64_t v, bool m40l)
{
    bool w40 = m40l || m40(c);
    int64_t lo = w40 ? -(1ll << 39) : -(1ll << 31);
    int64_t hi = w40 ? (1ll << 39) - 1 : (1ll << 31) - 1;
    if (v < lo || v > hi) {
        set_acov(c, n);
        if (c->r.st1 & ST1_SATD) {
            v = v < lo ? lo : hi;
        }
    }
    set_acraw(c, n, v);
}

/* sign/zero extension of a 16-bit operand to 40 bits per SXMD / uns() */
C55_FAST static inline int64_t ext16(CPU *c, uint16_t v, bool uns)
{
    return (!uns && sxmd(c)) ? (int64_t)(int16_t)v : (int64_t)v;
}

/* exact sum (operands may exceed 40 bits after an unchecked C54CM intermediary shift);
 * overflow / saturation per M40 and SATD on the exact value */
C55_FAST static void ac_store128(CPU *c, int n, __int128 r)
{
    bool w40 = m40(c);
    __int128 lo = w40 ? -((__int128)1 << 39) : -((__int128)1 << 31);
    __int128 hi = w40 ? ((__int128)1 << 39) - 1 : ((__int128)1 << 31) - 1;
    if (r < lo || r > hi) {
        set_acov(c, n);
        if (c->r.st1 & ST1_SATD) r = r < lo ? lo : hi;
    }
    set_acraw(c, n, (int64_t)(uint64_t)r);
}

/* D-unit addition a + b with CARRY (bit 31 or 39) and overflow; stores ACn */
C55_FAST static void dadd(CPU *c, int n, __int128 a, __int128 b, bool upd_carry)
{
    __int128 r = a + b;
    if (upd_carry) {
        bool w40 = m40(c);
        uint64_t m = w40 ? M40B : 0xFFFFFFFFull;
        uint64_t s = ((uint64_t)a & m) + ((uint64_t)b & m);
        set_carry(c, (s >> (w40 ? 40 : 32)) & 1);
    }
    ac_store128(c, n, r);
}

C55_FAST static void dsub(CPU *c, int n, __int128 a, __int128 b, bool upd_carry)
{
    __int128 r = a - b;
    if (upd_carry) {
        bool w40 = m40(c);
        uint64_t m = w40 ? M40B : 0xFFFFFFFFull;
        set_carry(c, ((uint64_t)a & m) >= ((uint64_t)b & m));    /* CARRY = no borrow */
    }
    ac_store128(c, n, r);
}

/* A-unit 16-bit result with SATA ([CPU] 2.10.4.8) */
C55_FAST static uint16_t asat(CPU *c, int32_t v)
{
    if (c->r.st3 & ST3_SATA) {
        if (v > 32767) return 0x7FFF;
        if (v < -32768) return 0x8000;
    }
    return (uint16_t)v;
}

/* ---- multiplier ([MN] 1.3.4 FRCT, 1.3.10 SMUL; [CPU] 2.10.4.9) ----
 * Inputs are 17-bit values already extended by the caller:
 *   ac17(): ACx(32-16) ([MN] MPY/MAC/MAS ACx forms: "ACx(32-16)");
 *   ms(): Smem / Tx / K / Cmem of the single-MAC forms, sign extended to 17 bits (uns: zero);
 *   mx(): Xmem / Ymem / Cmem of the dual forms: zero extended with uns, else sign extended
 *         according to SXMD. */
static inline int64_t ac17(CPU *c, int n) { return SX17((uint32_t)(c->r.ac[n] >> 16)); }
static inline int64_t ms16(uint16_t v, bool u) { return u ? (int64_t)v : (int64_t)(int16_t)v; }
C55_FAST static inline int64_t mx16(CPU *c, uint16_t v, bool u)
{
    return (u || !sxmd(c)) ? (int64_t)v : (int64_t)(int16_t)v;
}

/* 17 x 17 product, doubled with FRCT; SMUL = FRCT = SATD = 1: 18000h x 18000h -> 00 7FFF FFFFh
 * ([MN] 1.3.10) */
C55_FAST static int64_t mul(CPU *c, int64_t x, int64_t y)
{
    int64_t p = x * y;
    if (c->r.st1 & ST1_FRCT) {
        p *= 2;
        if ((c->r.st3 & ST3_SMUL) && (c->r.st1 & ST1_SATD) && x == -0x8000 && y == -0x8000) {
            p = 0x7FFFFFFF;
        }
    }
    return p;
}

/* rounding addition per RDM ([MN] 1.3.7): RDM = 0 adds 2^15; RDM = 1 rounds to the nearest
 * (ties to even). The caller clears bits 15-0. */
C55_FAST static int64_t rnd_add(CPU *c, int64_t v)
{
    if (c->r.st2 & ST2_RDM) {
        int64_t lo = v & 0xFFFF;
        if (lo > 0x8000 || (lo == 0x8000 && (v & 0x10000))) v += 0x8000;
        return v;
    }
    return v + 0x8000;
}

C55_FAST static int64_t rnd40(CPU *c, int64_t v)
{
    return rnd_add(c, v) & ~0xFFFFll;
}

C55_FAST static inline bool fits(int64_t v, bool w40)
{
    return w40 ? (v >= -(1ll << 39) && v < (1ll << 39)) : (v >= -(1ll << 31) && v < (1ll << 31));
}

C55_FAST static inline int64_t satv(int64_t v, bool w40)
{
    int64_t lo = w40 ? -(1ll << 39) : -(1ll << 31);
    int64_t hi = w40 ? (1ll << 39) - 1 : (1ll << 31) - 1;
    return v < lo ? lo : v > hi ? hi : v;
}

/* D-unit result into ACn ([MN] 1.3.1/1.3.6/1.3.7/1.3.9): optional rounding (RDM), overflow
 * detection at bit 31 (M40 = 0: the result does not fit a signed 32-bit value) or bit 39 ->
 * ACOVn, SATD saturation, then the 16 LSBs are cleared when rounded. */
C55_FAST static void dstore_x(CPU *c, int n, int64_t v, bool w40, bool rnd, bool force_sat, bool keep_low)
{
    if (rnd) v = rnd_add(c, v);
    if (!fits(v, w40)) {
        set_acov(c, n);
        if (force_sat || (c->r.st1 & ST1_SATD)) v = satv(v, w40);
    }
    if (rnd && !keep_low) v &= ~0xFFFFll;
    set_acraw(c, n, v);
}

C55_FAST static inline void dstore(CPU *c, int n, int64_t v, bool w40, bool rnd)
{
    dstore_x(c, n, v, w40, rnd, false, false);
}

/* multiply-accumulate result: acc + p (or acc - p); g = "40" keyword (M40 locally set) */
C55_FAST static void mac_store(CPU *c, int n, int64_t acc, int64_t p, int sub, bool rnd, bool g)
{
    dstore(c, n, sub ? acc - p : acc + p, g || m40(c), rnd);
}

/* D-unit signed shift ([MN] 1.3.6.1): with M40 = 0 the shifter input guard bits are replaced
 * by bit 31 (SXMD = 1) or 0 (SXMD = 0); with M40 = 1 the 40-bit input is sign extended per SXMD
 * (SXMD = 0: "the shifted value is zero extended", [CPU] 2.10.2.11). Exact result. */
C55_FAST static __int128 sshift(int64_t v, int n, bool w40, bool sx)
{
    int64_t inp;
    if (w40) inp = sx ? SX40(v) : (int64_t)((uint64_t)v & M40B);
    else inp = sx ? SX32(v) : (int64_t)((uint64_t)v & 0xFFFFFFFFull);
    if (n > 0) return (__int128)inp << (n > 64 ? 64 : n);
    if (n < 0) return inp >> (-n > 63 ? 63 : -n);
    return inp;
}

C55_FAST static inline bool fits128(__int128 v, bool w40)
{
    return w40 ? (v >= -((__int128)1 << 39) && v < ((__int128)1 << 39))
               : (v >= -((__int128)1 << 31) && v < ((__int128)1 << 31));
}

/* intermediary signed shift of an ADD/SUB/MOV operand ("equivalent to the signed shift
 * instruction"): overflow detection on ACOV[acn] and SATD saturation after the shift ([MN]
 * 1.3.6.1 "After shifting, unless otherwise noted"); C54CM = 1: "performed as if M40 is locally
 * set to 1 and no overflow detection, report, and saturation is done after the shifting".
 * Returns the exact result (saturated when SATD saturates). */
C55_FAST static __int128 shift_stage(CPU *c, int64_t v, int n, int acn)
{
    if (c->r.st1 & ST1_C54CM) {
        return sshift(v, n, true, sxmd(c));
    }
    bool w = m40(c);
    __int128 r = sshift(v, n, w, sxmd(c));
    if (!fits128(r, w)) {
        set_acov(c, acn);
        if (c->r.st1 & ST1_SATD) {
            return r < 0 ? (w ? -(1ll << 39) : -(1ll << 31)) : (w ? (1ll << 39) - 1 : (1ll << 31) - 1);
        }
    }
    return r;
}

/* shift count from Tx ([MN] SFTS ACx, Tx): C54CM = 0: saturated to -32..+31 (report: ACOV of
 * the SFTS/SFTSC destination, -1 = none); C54CM = 1: the 6 LSBs, -32..-17 taken modulo 16 */
C55_FAST static int tcount(CPU *c, uint16_t t, int report)
{
    if (c->r.st1 & ST1_C54CM) {
        int v = (int)((t & 0x3F) ^ 0x20) - 0x20;
        return v < -16 ? v + 16 : v;
    }
    int v = (int16_t)t;
    if (v < -32 || v > 31) {
        if (report >= 0) set_acov(c, report);
        v = v < -32 ? -32 : 31;
    }
    return v;
}

/* accumulator compared with 0 ([CPU] M40: bits 31..0 or 39..0; C54CM = 1 -> 40 bits) */
C55_FAST static inline int64_t ac_cmpval(CPU *c, int n)
{
    if (m40(c) || (c->r.st1 & ST1_C54CM)) return acv(c, n);
    return SX32(c->r.ac[n]);
}

/* ======================================================================================
 * conditions ([MN] Table 6-2 CCCCCCC, Table 1-3)
 * ==================================================================================== */

C55_FAST static bool cond_eval(CPU *c, uint8_t cc)
{
    uint16_t st0 = c->r.st0;
    bool tc1 = (st0 & ST0_TC1) != 0, tc2 = (st0 & ST0_TC2) != 0;
    int grp = cc >> 4;
    int r = cc & 0xF;
    if (grp < 6) {
        int64_t v;
        if (is_ac(r)) v = ac_cmpval(c, r);
        else v = (int16_t)reg16(c, r);
        switch (grp) {
        case 0: return v == 0;
        case 1: return v != 0;
        case 2: return v < 0;
        case 3: return v <= 0;
        case 4: return v > 0;
        default: return v >= 0;
        }
    }
    if (grp == 6) {
        if (r < 4) {
            static const uint16_t b[4] = { ST0_ACOV0, ST0_ACOV1, ST0_ACOV2, ST0_ACOV3 };
            bool ov = (st0 & b[r]) != 0;
            c->r.st0 &= ~b[r];      /* tested overflow flags are cleared ([CPU] 2.10.1.1) */
            return ov;
        }
        switch (r) {
        case 4: return tc1;
        case 5: return tc2;
        case 6: return carry(c);
        case 8: return tc1 && tc2;
        case 9: return tc1 && !tc2;
        case 10: return !tc1 && tc2;
        case 11: return !tc1 && !tc2;
        default: return false;
        }
    }
    if (r < 4) {
        static const uint16_t b[4] = { ST0_ACOV0, ST0_ACOV1, ST0_ACOV2, ST0_ACOV3 };
        bool ov = (st0 & b[r]) != 0;
        c->r.st0 &= ~b[r];
        return !ov;
    }
    switch (r) {
    case 4: return !tc1;
    case 5: return !tc2;
    case 6: return !carry(c);
    case 8: return tc1 || tc2;
    case 9: return tc1 || !tc2;
    case 10: return !tc1 || tc2;
    case 11: return !tc1 || !tc2;
    case 12: return tc1 != tc2;
    case 13: return tc1 != !tc2;
    case 14: return !tc1 != tc2;
    case 15: return !tc1 != !tc2;
    default: return false;
    }
}

/* RELOP cc: 00 ==, 01 <, 10 >=, 11 != */
C55_FAST static bool relop(int op, int64_t a, int64_t b)
{
    switch (op) {
    case 0: return a == b;
    case 1: return a < b;
    case 2: return a >= b;
    default: return a != b;
    }
}

C55_FAST static inline void set_tc(CPU *c, int which, bool v)
{
    uint16_t m = which ? ST0_TC2 : ST0_TC1;
    if (v) c->r.st0 |= m; else c->r.st0 &= ~m;
}

C55_FAST static inline bool get_tc(CPU *c, int which)
{
    return (c->r.st0 & (which ? ST0_TC2 : ST0_TC1)) != 0;
}

/* ======================================================================================
 * stacks, calls, interrupts ([CPU] chapter 4, 5)
 * ==================================================================================== */

C55_FAST static inline void dpush(CPU *c, uint16_t v)
{
    uint16_t sp = (uint16_t)(sp16(c) - 1);
    c->r.xsp = (c->r.xsp & 0x7F0000) | sp;
    dwrite(c, c->r.xsp, v);
    if (c->stack_mode == 2) {
        uint16_t ssp = (uint16_t)(ssp16(c) - 1);
        c->r.xssp = (c->r.xssp & 0x7F0000) | ssp;
    }
}

C55_FAST static inline uint16_t dpop(CPU *c)
{
    uint16_t v = dread(c, c->r.xsp);
    c->r.xsp = (c->r.xsp & 0x7F0000) | (uint16_t)(sp16(c) + 1);
    if (c->stack_mode == 2) {
        c->r.xssp = (c->r.xssp & 0x7F0000) | (uint16_t)(ssp16(c) + 1);
    }
    return v;
}

/* push to both stacks in parallel (system stack value s, data stack value d) */
C55_FAST static inline void push2(CPU *c, uint16_t s, uint16_t d)
{
    if (c->stack_mode == 2) {
        /* 32-bit stack: SP and SSP move together; system part at SSP, data part at SP */
        uint16_t sp = (uint16_t)(sp16(c) - 1), ssp = (uint16_t)(ssp16(c) - 1);
        c->r.xsp = (c->r.xsp & 0x7F0000) | sp;
        c->r.xssp = (c->r.xssp & 0x7F0000) | ssp;
        dwrite(c, c->r.xssp, s);
        dwrite(c, c->r.xsp, d);
        return;
    }
    uint16_t sp = (uint16_t)(sp16(c) - 1), ssp = (uint16_t)(ssp16(c) - 1);
    c->r.xsp = (c->r.xsp & 0x7F0000) | sp;
    c->r.xssp = (c->r.xssp & 0x7F0000) | ssp;
    dwrite(c, c->r.xssp, s);
    dwrite(c, c->r.xsp, d);
}

C55_FAST static inline void pop2(CPU *c, uint16_t *s, uint16_t *d)
{
    *s = dread(c, c->r.xssp);
    *d = dread(c, c->r.xsp);
    c->r.xsp = (c->r.xsp & 0x7F0000) | (uint16_t)(sp16(c) + 1);
    c->r.xssp = (c->r.xssp & 0x7F0000) | (uint16_t)(ssp16(c) + 1);
}

/* loop context bits ([CPU] 2.4 CFCT): bit 7 single-repeat active, bit 6 conditional
 * single-repeat active, 3-0 block-repeat state (we keep the level). A repeat single is
 * interruptible ([MN] RPT / RPTCC / RPTADD / RPTSUB: "The repeat single mechanism triggered by
 * this instruction is interruptible"; the ISR saves RPTC itself): the interrupt is taken between
 * two iterations, the return address is the repeated packet and RETI resumes the repeat from
 * CFCT. The RPTCC condition is kept in a small shadow stack (TI does not say where the
 * hardware holds it) [G]. */
C55_FAST static uint8_t loop_ctx(CPU *c)
{
    uint8_t v = (uint8_t)(c->brlev & 3) | (c->rpt_active ? 0x80 : 0) |
                (c->rpt_active && c->rptcc ? 0x40 : 0);
    if (c->rpt_active && c->rptcc) {
        c->rptcc_save[c->rptcc_sp++ & 15] = c->rptcc_cond;
    }
    return v;
}

C55_FAST static void set_loop_ctx(CPU *c, uint8_t v)
{
    c->brlev = v & 3;
    if (c->brlev) c->r.st1 |= ST1_BRAF; else c->r.st1 &= ~ST1_BRAF;
    c->rpt_active = (v & 0x80) != 0;
    c->rptcc = (v & 0x40) != 0;
    if (c->rpt_active) {
        c->rpt_pc = c->pc;
        if (c->rptcc) {
            c->rptcc_cond = c->rptcc_save[--c->rptcc_sp & 15];
        }
    }
}

C55_FAST static void do_call(CPU *c, uint32_t target, uint32_t ret)
{
    if (c->stack_mode == 0) {
        /* fast return: RETA/CFCT to the stacks, then RETA = return address ([CPU] 4.4.1) */
        push2(c, (uint16_t)(((uint16_t)c->r.cfct << 8) | ((c->r.reta >> 16) & 0xFF)), (uint16_t)c->r.reta);
        c->r.reta = ret & 0xFFFFFF;
        c->r.cfct = loop_ctx(c);
    } else {
        push2(c, (uint16_t)(((uint16_t)loop_ctx(c) << 8) | ((ret >> 16) & 0xFF)), (uint16_t)ret);
    }
    c->brlev = 0;
    c->r.st1 &= ~ST1_BRAF;
    c->pc = target & 0xFFFFFF;
}

C55_FAST static void do_ret(CPU *c)
{
    uint16_t s, d;
    if (c->stack_mode == 0) {
        c->pc = c->r.reta;
        set_loop_ctx(c, c->r.cfct);
        pop2(c, &s, &d);
        c->r.reta = ((uint32_t)(s & 0xFF) << 16) | d;
        c->r.cfct = s >> 8;
    } else {
        pop2(c, &s, &d);
        c->pc = ((uint32_t)(s & 0xFF) << 16) | d;
        set_loop_ctx(c, s >> 8);
    }
}

C55_FAST static void take_irq(CPU *c, int n, uint32_t ret)
{
    /* [CPU] 4.4.2 / 4.4.4: ST0/DBSTAT and ST1/ST2 to the stacks, then return address */
    c->sk_track = false;
    push2(c, c->r.st0, c->r.st2);
    push2(c, c->r.dbstat, c->r.st1);
    if (c->stack_mode == 0) {
        push2(c, (uint16_t)(((uint16_t)c->r.cfct << 8) | ((c->r.reta >> 16) & 0xFF)), (uint16_t)c->r.reta);
        c->r.reta = ret & 0xFFFFFF;
        c->r.cfct = loop_ctx(c);
    } else {
        push2(c, (uint16_t)(((uint16_t)loop_ctx(c) << 8) | ((ret >> 16) & 0xFF)), (uint16_t)ret);
    }
    c->brlev = 0;
    c->r.st1 &= ~ST1_BRAF;
    c->r.st1 |= ST1_INTM;
    c->r.st2 |= ST2_DBGM;
    c->r.st2 &= ~ST2_EALLOW;
    uint16_t ivp = (n >= 16 && n <= 23) ? c->r.ivph : c->r.ivpd;
    uint32_t va = ((uint32_t)ivp << 8) + (uint32_t)n * 8;
    c->pc = ((uint32_t)c55_pfetch8(c, va + 1) << 16) | ((uint32_t)c55_pfetch8(c, va + 2) << 8) |
            c55_pfetch8(c, va + 3);
    c->idle = false;
    c->rpt_active = false;
    c->cycles += 8;
}

C55_FAST static void do_reti(CPU *c)
{
    uint16_t s, d;
    if (c->stack_mode == 0) {
        c->pc = c->r.reta;
        set_loop_ctx(c, c->r.cfct);
        pop2(c, &s, &d);
        c->r.reta = ((uint32_t)(s & 0xFF) << 16) | d;
        c->r.cfct = s >> 8;
    } else {
        pop2(c, &s, &d);
        c->pc = ((uint32_t)(s & 0xFF) << 16) | d;
        set_loop_ctx(c, s >> 8);
    }
    pop2(c, &s, &d);
    c->r.dbstat = s;
    set_st1(c, d);
    pop2(c, &s, &d);
    c->r.st0 = s;
    c->r.st2 = (d & ~0x6200) | 0x6000;
    if (c->brlev) c->r.st1 |= ST1_BRAF; else c->r.st1 &= ~ST1_BRAF;
}

C55_FAST void c55_core_irq(C55Core *c, int n)
{
    if (n == 1) c->nmi_pending = true;
    else if (n >= 2 && n < 16) c->r.ifr0 |= 1u << n;
    else if (n >= 16 && n <= 26) c->r.ifr1 |= 1u << (n - 16);
}

C55_FAST bool c55_core_irq_pending(const C55Core *c)
{
    return (c->r.ifr0 & c->r.ier0) || (c->r.ifr1 & c->r.ier1);
}

/* highest-priority enabled pending maskable interrupt ([TRM] Table 1-35 priorities) */
C55_FAST static int irq_select(CPU *c)
{
    static const uint8_t prio[] = { 24, 2, 16, 3, 4, 5, 17, 6, 7, 8, 18, 9, 19, 10, 11, 12, 13, 20, 21, 14, 15, 22, 23, 25, 26 };
    uint32_t p = ((uint32_t)(c->r.ifr0 & c->r.ier0)) | ((uint32_t)(c->r.ifr1 & c->r.ier1) << 16);
    if (!p) return -1;
    for (unsigned i = 0; i < sizeof(prio); i++) {
        if (p & (1u << prio[i])) return prio[i];
    }
    return -1;
}

C55_FAST static void irq_ack(CPU *c, int n)
{
    if (n < 16) c->r.ifr0 &= ~(1u << n);
    else c->r.ifr1 &= ~(1u << (n - 16));
}

/* ======================================================================================
 * init / reset
 * ==================================================================================== */

C55_FAST void c55_core_init(C55Core *c)
{
    memset(c, 0, sizeof(*c));
    c->ev_at = UINT64_MAX;
    c->ram = calloc(C55_RAM_WORDS, sizeof(uint16_t));
    c->dcache = calloc(C55_RAM_WORDS * 2, sizeof(C55Insn));
    c->dvalid = calloc(C55_RAM_WORDS * 2, 1);
    c->pkt = calloc(C55_RAM_WORDS * 2, sizeof(uint16_t));
    c->codeblk = calloc((C55_RAM_WORDS * 2) >> C55_BLK_SHIFT, 1);
    c->sk_stamp = calloc(C55_RAM_WORDS, sizeof(uint32_t));
    c->sdc = calloc(C55_SDC_N, sizeof(*c->sdc));
    c->sk_gen = 1;
    const char *e = getenv("C55_SKIP");
    c->sk_off = e && !strcmp(e, "0");
}

C55_FAST void c55_core_free(C55Core *c)
{
    free(c->ram);
    free(c->dcache);
    free(c->dvalid);
    free(c->pkt);
    free(c->codeblk);
    free(c->sk_stamp);
    c->sk_stamp = NULL;
    free(c->sdc);
    c->sdc = NULL;
    c->ram = NULL;
    c->dcache = NULL;
    c->dvalid = NULL;
    c->pkt = NULL;
    c->codeblk = NULL;
}

C55_FAST void c55_core_reset(C55Core *c, int32_t start_pc, int stack_mode)
{
    C55Regs *r = &c->r;
    memset(r, 0, sizeof(*r));
    r->st0 = ST0_TC1 | ST0_TC2 | ST0_CARRY;
    r->st1 = ST1_XF | ST1_INTM | ST1_SXMD | ST1_C54CM;
    r->st2 = 0x6000 | ST2_DBGM;
    r->st3 = ST3_HINT | 0x0C00;
    r->ivpd = 0xFFFF;
    r->ivph = 0xFFFF;
    c->idle = false;
    c->clkoff = false;
    c->nmi_pending = false;
    c->halted = false;
    c->rpt_active = false;
    c->brlev = 0;
    c->xcc_skip = 0;
    c->xccpart_false = false;
    c->sp_init = c->ssp_init = false;
    c55_flush_dcache(c);
    if (start_pc >= 0) {
        c->pc = (uint32_t)start_pc & 0xFFFFFF;
        c->stack_mode = stack_mode;
    } else {
        uint32_t va = 0xFFFF00;
        uint8_t b0 = c55_pfetch8(c, va);
        c->stack_mode = (b0 >> 4) & 3;
        c->pc = ((uint32_t)c55_pfetch8(c, va + 1) << 16) | ((uint32_t)c55_pfetch8(c, va + 2) << 8) |
                c55_pfetch8(c, va + 3);
    }
    if (c->xf_changed) c->xf_changed(c->opaque, true);
}

/* ======================================================================================
 * fetch / decode cache
 * ==================================================================================== */

C55_FAST static const C55Insn *fetch(CPU *c, uint32_t pc)
{
    static C55Insn tmp;
    uint8_t b[8];
    if (pc < C55_RAM_WORDS * 2 - 8) {
        if (c->dvalid[pc]) {
            return &c->dcache[pc];
        }
        for (int i = 0; i < 8; i++) b[i] = c55_pfetch8(c, pc + i);
        C55Insn *d = &c->dcache[pc];
        c55_decode(b, 8, d);
        c->dvalid[pc] = 1;
        c->codeblk[pc >> C55_BLK_SHIFT] = 1;
        return d;
    }
    for (int i = 0; i < 8; i++) b[i] = c55_pfetch8(c, pc + i);
    c55_decode(b, 8, &tmp);
    return &tmp;
}

/* ======================================================================================
 * execution
 * ==================================================================================== */

typedef struct {
    uint32_t next;      /* PC of the next packet (sequential) */
    bool branched;      /* PC changed by the packet */
    uint32_t target;
    int cyc;            /* extra cycles */
    bool xcc_part;      /* XCCPART false: execute-phase suppressed (address updates still done) */
} XCtx;

static void exec_one(CPU *c, const C55Insn *d, XCtx *x);

/* soft-dual headers are split into their two instructions at each execution (two decodes);
 * the split depends only on the header's fields below, so it is kept in a small cache keyed
 * by them (direct-mapped by the header's address, checked by content; struct C55SdEnt) */
C55_FAST static inline void sd_key(const C55Insn *d, uint8_t k[24])
{
    memcpy(k, d->sdA, 8);
    memcpy(k + 8, d->sdB, 8);
    k[16] = d->sdform;
    k[17] = d->xar;
    k[18] = d->xmod;
    k[19] = d->yar;
    k[20] = d->ymod;
    k[21] = d->q_mmap;
    k[22] = d->q_cr;
    k[23] = d->q_lr;
}

C55_FAST static void sd_split(CPU *c, const C55Insn *d, const C55Insn **pa, const C55Insn **pb,
                              C55Insn *ta, C55Insn *tb)
{
    uint8_t k[24];
    sd_key(d, k);
    struct C55SdEnt *e = NULL;
    if (c->sdc) {
        e = &c->sdc[((uint32_t)((uintptr_t)d >> 3) * 2654435761u) >> 24];
        if (e->valid && !memcmp(e->key, k, sizeof(k))) {
            *pa = &e->a;
            *pb = &e->b;
            return;
        }
    }
    c55_softdual_split(d, ta, tb);
    ta->q_mmap = tb->q_mmap = d->q_mmap;
    ta->q_cr = tb->q_cr = d->q_cr;
    ta->q_lr = tb->q_lr = d->q_lr;
    if (e) {
        memcpy(e->key, k, sizeof(k));
        e->a = *ta;
        e->b = *tb;
        e->valid = true;
    }
    *pa = ta;
    *pb = tb;
}
static void exec_pair(CPU *c, const C55Insn *d1, const C55Insn *d2, XCtx *x);

#include "c55x_exec.inc"

/* instructions that do all their work in the address (AD) phase ([CPU] 1.7.1 Figure 1-7: "AD:
 * ... Perform operations that use the A-unit ALU, e.g. arithmetic using AADD, swapping A-unit
 * registers with SWAP, writing constants to A-unit registers (BKxx, BSAxx, BRCx, CSR)";
 * Table 1-4: "AMOV #k23, XARx: XARx is initialized ... in the AD phase", "AADD #k, ARx ... in
 * the AD phase", "AADD #K8, SP: SP is read and modified in the AD phase"; [MN] AMAR / AADD /
 * AMOV / ASUB MAR forms: "The operation is performed in the address phase of the pipeline").
 * SWAP of accumulators (SWAP AC0,AC2 / AC1,AC3, SWAPP AC0,AC2) is an X-phase D-unit operation
 * ([MN] SWAP pages / instruction summary: SWAP ACx, ACy pipeline X, DU_SWAP; the AR / T swaps
 * pipeline AD, AU_SWAP) */
C55_FAST static inline bool is_adphase(const C55Insn *d)
{
    uint16_t op = d->op;
    if (op >= I_AADD_029 && op <= I_ASUB_046) return true;      /* 0x14 MAR group */
    /* MOV k7, DPH / k9, PDP / k12, BK03..BRC1 / k16, DP..SP: [MN] Table 4-1 Pipe = AD
     * (AU_LOAD, "a dedicated datapath independent of the A-unit ALU"; the instruction page:
     * "The operation is performed in the address phase of the pipeline"). Added in round 7:
     * the checker's pair mode found MOV k12, BRC1 || MOV BRC1, AR2 reading the old BRC1. */
    if (op >= I_MOV_047 && op <= I_MOV_054) return true;
    if (op >= I_MOV_157 && op <= I_MOV_165) return true;
    switch (op) {
    case I_SWAP_138: {
        uint32_t k = d->k & 0x3F;
        return k != 0x00 && k != 0x01 && k != 0x10;
    }
    case I_AADD_105: case I_AMOV_156: case I_AMAR_248: case I_AMAR_372:
        return true;
    default:
        return false;
    }
}

/* parallel pair: both read the register file as it was before the pair ([CPU] 1.7.2 note),
 * except that the results of an AD-phase instruction (is_adphase) are visible to the register
 * reads of the other one, which happen in the R / X phase ([CPU] Table 1-4: "MOV ARx, ACx: ARx
 * ... is read in the X phase"); the other one's address generation, also in the AD phase,
 * still uses the registers from before the packet (c->ag). Evidence [C]: Icom's 0x3305d
 * `MOV XAR3, dbl(*SP(#0x1c)) || AADD #2, AR3` (soft-dual form 2) stores &struct.field2 that
 * 0x33073 reloads as the output pointer of 0x3ab5b; with the old pre-state reading it stored
 * &struct, 0x3ab5b wrote the field count over field 0, and the encoder later used the
 * uninitialized field 2 (harmonic count) as a loop bound and overwrote memory (DV TX crash).
 * Memory: data reads happen in the R phase, writes in the W phase ([CPU] Fig. 1-7), and
 * "the pipeline-protection mechanism cannot prevent pipeline conflicts between two
 * instructions that are executed in parallel" ([CPU] 1.7.2 note): a read of one instruction
 * sees the memory before the other's write, so data-RAM writes are held (wb_*) and committed
 * after both instructions, the first's before the second's. */
C55_FAST static void exec_pair_regs(CPU *c, const C55Insn *d1, const C55Insn *d2, XCtx *x)
{
    bool ad1 = is_adphase(d1), ad2 = is_adphase(d2);
    if (ad1 != ad2) {
        const C55Insn *m = ad1 ? d1 : d2, *o = ad1 ? d2 : d1;
        C55Regs pre = c->r;
        exec_one(c, m, x);
        C55Regs *sv = c->ag;
        c->ag = &pre;
        exec_one(c, o, x);
        c->ag = sv;
        return;
    }
    /* the register file in 16-byte vectors (copies and the merge are bitwise, so the grouping
     * does not matter) */
    typedef uint64_t __attribute__((vector_size(16), may_alias, aligned(8))) v2u;
    _Static_assert(sizeof(C55Regs) % 16 == 0, "C55Regs handled in 16-byte vectors");
    enum { NV = sizeof(C55Regs) / 16 };
    C55Regs pre = c->r, after1;
    exec_one(c, d1, x);
    v2u *r = (v2u *)&c->r, *a1 = (v2u *)&after1;
    const v2u *p0 = (const v2u *)&pre;
    for (int i = 0; i < NV; i++) {
        a1[i] = r[i];
        r[i] = p0[i];
    }
    exec_one(c, d2, x);
    /* merge: bits changed by the second instruction win, else the first's result (bitwise, so
     * word by word is the same as byte by byte) */
    for (int i = 0; i < NV; i++) {
        v2u ch2 = r[i] ^ p0[i];
        r[i] = a1[i] ^ ((a1[i] ^ r[i]) & ch2);
    }
}

C55_FAST static void exec_pair(CPU *c, const C55Insn *d1, const C55Insn *d2, XCtx *x)
{
    bool outer = !c->wb_on;
    if (outer) {
        c->wb_on = true;
        c->wb_n = 0;
    }
    exec_pair_regs(c, d1, d2, x);
    if (outer) {
        c->wb_on = false;
        for (unsigned i = 0; i < c->wb_n; i++) {
            uint32_t a = c->wb_a[i];
            if (c->ram[a] != c->wb_v[i]) {
                sk_log(c, a);
                c->ram[a] = c->wb_v[i];
                c55_invalidate(c, a);
            }
        }
        c->wb_n = 0;
    }
}

#include "c55x_run.inc"
