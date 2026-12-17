/* open705 bootloader - single step without hardware debug: decode the instruction at pc, put temporary
 * undefined-instruction breakpoints on every possible successor (sequential and/or branch target,
 * conditions are not evaluated), run, restore. ARM and Thumb/Thumb-2. Works for code in RAM only.
 * (arm-none-eabi-gdb does its own software single-stepping for A-profile targets and only sends
 * `c` + Z0; this is used by the `s` packet of other clients and by the console `step`.) */
#include "mon.h"

static uint32_t reg_arm(int n) { return n == 15 ? dbg.pc + 8 : n == 14 ? dbg.lr : n == 13 ? dbg.sp : dbg.r[n]; }
static uint32_t reg_thm(int n) { return n == 15 ? dbg.pc + 4 : n == 14 ? dbg.lr : n == 13 ? dbg.sp : dbg.r[n]; }
static int32_t sext(uint32_t v, int bits) { return (int32_t)(v << (32 - bits)) >> (32 - bits); }
static int popc(uint32_t v) { int n = 0; for (; v; v &= v - 1) n++; return n; }
static int rdw(uint32_t a, uint32_t *v) { return mon_mem_read(a, v, 4, 1); }

struct succ { uint32_t addr[2]; uint8_t thumb[2]; int n; };
static void add(struct succ *s, uint32_t a, int thumb)
{
    a &= thumb ? ~1u : ~3u;
    for (int i = 0; i < s->n; i++) if (s->addr[i] == a) return;
    if (s->n < 2) { s->addr[s->n] = a; s->thumb[s->n] = (uint8_t)thumb; s->n++; }
}

static uint32_t arm_shift(uint32_t v, int type, uint32_t amt, int carry)
{
    switch (type) {
    case 0: return amt >= 32 ? 0 : v << amt;
    case 1: return amt >= 32 ? 0 : v >> amt;
    case 2: return (uint32_t)((int32_t)v >> (amt >= 32 ? 31 : amt));
    default: if (!amt) return ((uint32_t)carry << 31) | (v >> 1);              /* RRX */
             amt &= 31; return amt ? (v >> amt) | (v << (32 - amt)) : v;
    }
}

static void arm_succ(struct succ *s)
{
    uint32_t pc = dbg.pc, i, t = 0;
    int have = 0, th = 0, c = (dbg.cpsr >> 29) & 1;
    if (rdw(pc, &i)) { add(s, pc + 4, 0); return; }
    if ((i >> 28) == 0xF) {
        if ((i & 0xFE000000u) == 0xFA000000u) { add(s, pc + 8 + (uint32_t)(sext(i & 0xFFFFFF, 24) << 2) + ((i >> 23) & 2), 1); return; }
        add(s, pc + 4, 0); return;
    }
    if ((i & 0x0E000000u) == 0x0A000000u) { t = pc + 8 + (uint32_t)(sext(i & 0xFFFFFF, 24) << 2); have = 1; }
    else if ((i & 0x0FFFFFD0u) == 0x012FFF10u) { t = reg_arm(i & 15); th = t & 1; have = 1; }
    else if ((i & 0x0C000000u) == 0 && ((i >> 12) & 15) == 15 && (((i >> 21) & 15) < 8 || ((i >> 21) & 15) > 11)
             && !((i & 0x02000090u) == 0x00000090u)) {
        uint32_t op2, rn = reg_arm((i >> 16) & 15);
        if (i & 0x02000000u) { uint32_t r = ((i >> 8) & 15) * 2; op2 = i & 0xFF; op2 = r ? (op2 >> r) | (op2 << (32 - r)) : op2; }
        else {
            uint32_t amt = (i & 0x10) ? (reg_arm((i >> 8) & 15) & 0xFF) : ((i >> 7) & 31);
            int type = (i >> 5) & 3;
            if (!(i & 0x10) && !amt && (type == 1 || type == 2)) amt = 32;
            op2 = ((i & 0x10) && !amt) ? reg_arm(i & 15) : arm_shift(reg_arm(i & 15), type, amt, c);
        }
        switch ((i >> 21) & 15) {
        case 0: t = rn & op2; break;        case 1: t = rn ^ op2; break;
        case 2: t = rn - op2; break;        case 3: t = op2 - rn; break;
        case 4: t = rn + op2; break;        case 5: t = rn + op2 + (uint32_t)c; break;
        case 6: t = rn - op2 - (uint32_t)!c; break; case 7: t = op2 - rn - (uint32_t)!c; break;
        case 12: t = rn | op2; break;       case 13: t = op2; break;
        case 14: t = rn & ~op2; break;      default: t = ~op2; break;
        }
        th = t & 1; have = 1;
    }
    else if ((i & 0x0C500000u) == 0x04100000u && ((i >> 12) & 15) == 15) {                   /* ldr pc, ... */
        uint32_t off, a = reg_arm((i >> 16) & 15);
        if (i & 0x02000000u) off = arm_shift(reg_arm(i & 15), (i >> 5) & 3, (i >> 7) & 31, c); else off = i & 0xFFF;
        if (i & 0x01000000u) a = (i & 0x00800000u) ? a + off : a - off;
        if (!rdw(a, &t)) { th = t & 1; have = 1; }
    }
    else if ((i & 0x0E108000u) == 0x08108000u) {                                              /* ldm ..., {.. pc} */
        uint32_t n = (uint32_t)popc(i & 0xFFFF), a = reg_arm((i >> 16) & 15);
        switch ((i >> 23) & 3) { case 1: a += 4 * (n - 1); break; case 3: a += 4 * n; break; case 0: break; default: a -= 4; }
        if (!rdw(a, &t)) { th = t & 1; have = 1; }
    }
    if (have) add(s, t, th);
    if (!have || (i >> 28) != 0xE) add(s, pc + 4, 0);
}

static void thumb_succ(struct succ *s)
{
    uint32_t pc = dbg.pc, t = 0, w;
    uint16_t h1 = 0, h2 = 0;
    int have = 0, th = 1, cond = 0, wide;
    int in_it = (dbg.cpsr & 0x0600FC00u) != 0;
    if (mon_mem_read(pc, &h1, 2, 1)) { add(s, pc + 2, 1); return; }
    wide = (h1 & 0xF800u) >= 0xE800u;
    if (wide) mon_mem_read(pc + 2, &h2, 2, 1);
    if (!wide) {
        if ((h1 & 0xF000u) == 0xD000u && ((h1 >> 8) & 15) < 14) { t = pc + 4 + (uint32_t)(sext(h1 & 0xFF, 8) << 1); have = cond = 1; }
        else if ((h1 & 0xF800u) == 0xE000u) { t = pc + 4 + (uint32_t)(sext(h1 & 0x7FF, 11) << 1); have = 1; }
        else if ((h1 & 0xFF00u) == 0x4700u) { t = reg_thm((h1 >> 3) & 15); th = t & 1; have = 1; }
        else if ((h1 & 0xFF00u) == 0xBD00u) { if (!rdw(dbg.sp + 4u * (uint32_t)popc(h1 & 0xFF), &t)) { th = t & 1; have = 1; } }
        else if ((h1 & 0xF500u) == 0xB100u) { t = pc + 4 + (((h1 >> 3) & 0x40u) | ((h1 >> 2) & 0x3Eu)); have = cond = 1; }
        else if ((h1 & 0xFF87u) == 0x4687u) { t = reg_thm((h1 >> 3) & 15); have = 1; }
        else if ((h1 & 0xFF87u) == 0x4487u) { t = pc + 4 + reg_thm((h1 >> 3) & 15); have = 1; }
    } else if ((h1 & 0xF800u) == 0xF000u && (h2 & 0x8000u)) {
        uint32_t S = (h1 >> 10) & 1, J1 = (h2 >> 13) & 1, J2 = (h2 >> 11) & 1;
        uint32_t imm25 = (S << 24) | ((!(J1 ^ S)) << 23) | ((!(J2 ^ S)) << 22) | ((h1 & 0x3FFu) << 12) | ((h2 & 0x7FFu) << 1);
        if ((h2 & 0xD000u) == 0xD000u || (h2 & 0xD000u) == 0x9000u) { t = pc + 4 + (uint32_t)sext(imm25, 25); have = 1; }
        else if ((h2 & 0xD000u) == 0xC000u) { t = ((pc + 4) & ~3u) + (uint32_t)sext(imm25 & ~3u, 25); th = 0; have = 1; }
        else if (((h1 >> 6) & 15) < 14) {
            uint32_t imm21 = (S << 20) | (J2 << 19) | (J1 << 18) | ((h1 & 0x3Fu) << 12) | ((h2 & 0x7FFu) << 1);
            t = pc + 4 + (uint32_t)sext(imm21, 21); have = cond = 1;
        }
    } else if ((h1 & 0xFFF0u) == 0xE8D0u && (h2 & 0xFFE0u) == 0xF000u) {                      /* tbb / tbh */
        uint32_t base = reg_thm(h1 & 15), idx = reg_thm(h2 & 15);
        uint16_t e = 0; uint8_t b = 0;
        if (h2 & 0x10) { if (!mon_mem_read(base + 2 * idx, &e, 2, 1)) { t = pc + 4 + 2u * e; have = 1; } }
        else if (!mon_mem_read(base + idx, &b, 1, 1)) { t = pc + 4 + 2u * b; have = 1; }
    } else if (h1 == 0xE8BDu && (h2 & 0x8000u)) {                                             /* pop.w {.. pc} */
        if (!rdw(dbg.sp + 4u * (uint32_t)(popc(h2) - 1), &t)) { th = t & 1; have = 1; }
    } else if (h1 == 0xF85Du && h2 == 0xFB04u) {                                              /* ldr pc, [sp], #4 */
        if (!rdw(dbg.sp, &t)) { th = t & 1; have = 1; }
    } else if ((h1 & 0xFF7Fu) == 0xF85Fu && (h2 & 0xF000u) == 0xF000u) {                      /* ldr pc, [pc, #imm] */
        w = ((pc + 4) & ~3u); w = (h1 & 0x80) ? w + (h2 & 0xFFFu) : w - (h2 & 0xFFFu);
        if (!rdw(w, &t)) { th = t & 1; have = 1; }
    }
    if (have) add(s, t, th);
    if (!have || cond || in_it) add(s, pc + (wide ? 4u : 2u), 1);
}

int mon_step(void)
{
    struct succ s;
    uint32_t save[2] = { 0, 0 };
    int k, ok[2] = { 0, 0 };
    s.n = 0;
    if (dbg.cpsr & 0x20u) thumb_succ(&s); else arm_succ(&s);
    for (int i = 0; i < s.n; i++) {
        uint32_t bp = s.thumb[i] ? BKPT_THUMB : BKPT_ARM, len = s.thumb[i] ? 2 : 4;
        if (s.addr[i] == (uint32_t)user_return) { ok[i] = 2; continue; }       /* return into the monitor: stops anyway */
        if (mon_mem_read(s.addr[i], &save[i], len, 1) == 0 && mon_mem_write(s.addr[i], &bp, len, 1) == 0) ok[i] = 1;
    }
    if (s.n && !ok[0] && !(s.n > 1 && ok[1])) return -1;         /* successors not writable (flash/XIP): refuse */
    k = mon_run();
    for (int i = 0; i < s.n; i++) if (ok[i] == 1) mon_mem_write(s.addr[i], &save[i], s.thumb[i] ? 2 : 4, 1);
    icache_flush();
    if (k == EXC_UNDEF) for (int i = 0; i < s.n; i++) if (ok[i] && dbg.pc == s.addr[i]) return 0;      /* step done */
    return k;
}
